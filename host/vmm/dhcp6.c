/* A live NetworkManager DHCP6Config. Only the active device's complete
 * address lease is eligible. Runtime files and assigned addresses alone
 * do not distinguish old leases, static addresses and SLAAC. */
#include "vmm.h"
#include <mime/dhcp6.h>
#if defined(__linux__) && defined(MIME_HAVE_SDBUS)
#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>
#include <time.h>

#define NM "org.freedesktop.NetworkManager"
#define NM_PATH "/org/freedesktop/NetworkManager"

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static unsigned parse_bytes(const char *s, uint8_t *bytes, unsigned limit)
{
    unsigned length = 0;
    while (*s && length < limit) {
        int a = hex_digit(*s++);
        if (a < 0 || !*s) return 0;
        int b = hex_digit(*s++);
        if (b < 0) return 0;
        bytes[length++] = (uint8_t)((a << 4) | b);
        if (!*s) return length;
        if (*s++ != ':' || !*s) return 0;
    }
    return 0;
}

static bool number(const char *s, uint32_t *out)
{
    if (*s < '0' || *s > '9') return false;
    char *end;
    errno = 0;
    unsigned long long value = strtoull(s, &end, !strncmp(s, "0x", 2) ? 16 : 10);
    if (*end || errno || value > UINT32_MAX) return false;
    *out = (uint32_t)value;
    return true;
}

static uint32_t lease_options(sd_bus_message *msg, MimeDhcp6Lease *l, uint64_t observed)
{
    if (sd_bus_message_enter_container(msg, 'a', "{sv}") <= 0)
        return MIME_DHCP6_INVALID;
    unsigned seen = 0;
    int r;
    while ((r = sd_bus_message_enter_container(msg, 'e', "sv")) > 0) {
        const char *key, *value;
        if (sd_bus_message_read(msg, "s", &key) <= 0)
            return MIME_DHCP6_INVALID;
        static const char *const keys[] = {"dhcp6_client_id", "dhcp6_server_id", "iaid", "ip6_address",
                                           "life_starts", "preferred_life", "max_life", "renew", "rebind",
                                           "dhcp6_server_unicast"};
        unsigned i = 0;
        while (i < sizeof(keys)/sizeof(*keys) && strcmp(key, keys[i]))
            ++i;
        if (i == sizeof(keys)/sizeof(*keys)) {
            if (sd_bus_message_skip(msg, "v") <= 0)
                return MIME_DHCP6_INVALID;
        } else {
            if (seen & (1u << i) || sd_bus_message_enter_container(msg, 'v', "s") <= 0 ||
                sd_bus_message_read(msg, "s", &value) <= 0)
                return MIME_DHCP6_INVALID;
            seen |= 1u << i;
            if (i < 2) {
                uint8_t *duid = i ? l->server : l->client;
                unsigned n = parse_bytes(value, duid, MIME_DHCP6_DUID_MAX);
                if (n < 3 || !(duid[0] | duid[1])) return MIME_DHCP6_INVALID;
                if (i) l->server_size = n;
                else l->client_size = n;
            } else if (i == 3 || i == 9) {
                struct in6_addr addr;
                if (inet_pton(AF_INET6, value, &addr) != 1 || IN6_IS_ADDR_UNSPECIFIED(&addr) ||
                    IN6_IS_ADDR_LOOPBACK(&addr) || IN6_IS_ADDR_MULTICAST(&addr) ||
                    (i == 3 && IN6_IS_ADDR_LINKLOCAL(&addr)))
                    return MIME_DHCP6_INVALID;
                memcpy(i == 3 ? l->address : l->server_address, &addr, sizeof(addr));
            } else {
                uint32_t *field = i == 2 ? &l->iaid : i == 4 ? &l->acquired : i == 5 ? &l->preferred :
                                  i == 6 ? &l->valid : i == 7 ? &l->renew : &l->rebind;
                if (!number(value, field)) return MIME_DHCP6_INVALID;
            }
            if (sd_bus_message_exit_container(msg) < 0) return MIME_DHCP6_INVALID;
        }
        if (sd_bus_message_exit_container(msg) < 0) return MIME_DHCP6_INVALID;
    }
    if (r < 0 || l->preferred > l->valid || (l->renew && l->rebind && l->renew > l->rebind))
        return MIME_DHCP6_INVALID;
    if ((seen & 0x1ff) != 0x1ff || !l->acquired || observed < l->acquired || observed - l->acquired >= l->valid)
        return MIME_DHCP6_NO_LEASE;
    return MIME_DHCP6_LEASE;
}

static pthread_mutex_t cache_lock = PTHREAD_MUTEX_INITIALIZER;
static MimeDhcp6Snapshot current;
static uint64_t refresh_at, expires_at;
static bool refreshing;

static uint64_t monotonic_us(void)
{
    struct timespec stamp;
    clock_gettime(CLOCK_MONOTONIC, &stamp);
    return (uint64_t)stamp.tv_sec * 1000000 + stamp.tv_nsec / 1000;
}

static int set_timeout(sd_bus *bus, uint64_t deadline)
{
    uint64_t now = monotonic_us();
    return now >= deadline ? -ETIMEDOUT : sd_bus_set_method_call_timeout(bus, deadline - now);
}

static uint32_t bus_error(int error)
{
    return error == -ETIMEDOUT ? MIME_DHCP6_TIMEOUT : error == -EBADMSG ? MIME_DHCP6_INVALID : MIME_DHCP6_UNAVAILABLE;
}

static uint32_t device_lease(sd_bus *bus, const char *owner, const struct if_nameindex *iface, uint64_t deadline,
                             uint64_t observed, MimeDhcp6Lease *lease)
{
    sd_bus_error detail = SD_BUS_ERROR_NULL;
    sd_bus_message *dev = NULL, *prop = NULL, *options = NULL;
    const char *device, *path;
    char *hw = NULL;
    uint32_t state, result = MIME_DHCP6_INVALID;
    int error = set_timeout(bus, deadline);
    if (!error)
        error = sd_bus_call_method(bus, owner, NM_PATH, NM, "GetDeviceByIpIface", &detail, &dev, "s", iface->if_name);
    if (sd_bus_error_has_name(&detail, NM ".UnknownDevice")) {
        result = MIME_DHCP6_NO_LEASE;
        goto done;
    }
    if (error < 0 || sd_bus_message_read(dev, "o", &device) <= 0)
        goto done;
    if ((error = set_timeout(bus, deadline)) < 0 ||
        (error = sd_bus_get_property_trivial(bus, owner, device, NM ".Device", "State", NULL, 'u', &state)) < 0)
        goto done;
    if (state != 100) {
        result = MIME_DHCP6_NO_LEASE;
        goto done;
    }
    if ((error = set_timeout(bus, deadline)) < 0 ||
        (error = sd_bus_get_property(bus, owner, device, NM ".Device", "Dhcp6Config", NULL, &prop, "o")) < 0 ||
        sd_bus_message_read(prop, "o", &path) <= 0)
        goto done;
    if (!strcmp(path, "/")) {
        result = MIME_DHCP6_NO_LEASE;
        goto done;
    }
    if ((error = set_timeout(bus, deadline)) < 0 ||
        (error = sd_bus_get_property_string(bus, owner, device, NM ".Device", "HwAddress", NULL, &hw)) < 0 ||
        parse_bytes(hw, lease->mac, sizeof(lease->mac)) != sizeof(lease->mac))
        goto done;
    if ((error = set_timeout(bus, deadline)) < 0 ||
        (error = sd_bus_get_property(bus, owner, path, NM ".DHCP6Config", "Options", NULL, &options, "a{sv}")) < 0)
        goto done;
    result = lease_options(options, lease, observed);
    if (if_nametoindex(iface->if_name) != iface->if_index)
        result = MIME_DHCP6_RETRY;
done:
    free(hw);
    sd_bus_error_free(&detail);
    sd_bus_message_unref(options);
    sd_bus_message_unref(prop);
    sd_bus_message_unref(dev);
    return error < 0 && result == MIME_DHCP6_INVALID ? bus_error(error) : result;
}

static bool lease_property(const char *name, bool config)
{
    return config ? !strcmp(name, "Options") :
                    !strcmp(name, "Dhcp6Config") || !strcmp(name, "HwAddress") || !strcmp(name, "State");
}

static int changed(sd_bus_message *msg, void *data, sd_bus_error *error)
{
    bool *dirty = data;
    if (sd_bus_message_is_signal(msg, NM, "DeviceAdded") || sd_bus_message_is_signal(msg, NM, "DeviceRemoved")) {
        *dirty = true;
        return 0;
    }
    if (!sd_bus_message_is_signal(msg, "org.freedesktop.DBus.Properties", "PropertiesChanged"))
        return 0;
    const char *iface, *property;
    if (sd_bus_message_read(msg, "s", &iface) <= 0)
        return 0;
    bool config = !strcmp(iface, NM ".DHCP6Config");
    if (!config && strcmp(iface, NM ".Device"))
        return 0;
    int r = sd_bus_message_enter_container(msg, 'a', "{sv}");
    if (r <= 0)
        goto malformed;
    while ((r = sd_bus_message_enter_container(msg, 'e', "sv")) > 0) {
        if (sd_bus_message_read(msg, "s", &property) <= 0)
            goto malformed;
        if (lease_property(property, config))
            goto malformed;
        if (sd_bus_message_skip(msg, "v") <= 0 || sd_bus_message_exit_container(msg) < 0)
            goto malformed;
    }
    if (r < 0 || sd_bus_message_exit_container(msg) < 0 || sd_bus_message_enter_container(msg, 'a', "s") <= 0)
        goto malformed;
    while ((r = sd_bus_message_read(msg, "s", &property)) > 0)
        if (lease_property(property, config))
            goto malformed;
    if (r >= 0)
        return 0;
malformed:
    *dirty = true;
    return 0;
}

static void capture(MimeDhcp6Snapshot *snapshot)
{
    uint64_t deadline = monotonic_us() + 250000;
    sd_bus *bus = NULL;
    sd_bus_message *name = NULL, *barrier = NULL;
    sd_bus_slot *signals = NULL;
    struct if_nameindex *interfaces = NULL;
    const char *owner;
    bool dirty = false;
    int error = sd_bus_open_system(&bus);
    if (error < 0 || (error = set_timeout(bus, deadline)) < 0 ||
        (error = sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                    "GetNameOwner", NULL, &name, "s", NM)) < 0 ||
        sd_bus_message_read(name, "s", &owner) <= 0)
        goto done;
    char match[256];
    snprintf(match, sizeof(match), "type='signal',sender='%s',path_namespace='/org/freedesktop/NetworkManager'", owner);
    if ((error = set_timeout(bus, deadline)) < 0 ||
        (error = sd_bus_add_match(bus, &signals, match, changed, &dirty)) < 0)
        goto done;
    interfaces = if_nameindex();
    time_t observed = time(NULL);
    if (!interfaces || observed < 0)
        goto done;
    snapshot->observed = (uint64_t)observed;
    snapshot->missing_result = MIME_DHCP6_NO_LEASE;
    for (struct if_nameindex *iface = interfaces; iface->if_index; iface++) {
        if (!strcmp(iface->if_name, "lo"))
            continue;
        if (snapshot->count == MIME_DHCP6_MAX_INTERFACES) {
            snapshot->missing_result = MIME_DHCP6_LIMIT;
            break;
        }
        MimeDhcp6Lease *lease = &snapshot->leases[snapshot->count++];
        lease->index = iface->if_index;
        lease->result = device_lease(bus, owner, iface, deadline - 40000, snapshot->observed, lease);
    }
    /* The final reply from the same owner orders its preceding signals.
     * Discard observations if a relevant object changed during capture. */
    if ((error = set_timeout(bus, deadline)) >= 0)
        error = sd_bus_call_method(bus, owner, NM_PATH, "org.freedesktop.DBus.Peer", "Ping", NULL, &barrier, "");
    for (unsigned i = 0; error >= 0 && !dirty && i < 256; i++) {
        error = sd_bus_process(bus, NULL);
        if (!error)
            break;
    }
    if (error > 0)
        dirty = true;
    if (dirty || error < 0) {
        snapshot->count = 0;
        snapshot->missing_result = dirty ? MIME_DHCP6_RETRY : bus_error(error);
    }
done:
    if (error < 0 && !snapshot->observed)
        snapshot->missing_result = bus_error(error);
    if (interfaces)
        if_freenameindex(interfaces);
    sd_bus_slot_unref(signals);
    sd_bus_message_unref(barrier);
    sd_bus_message_unref(name);
    sd_bus_unref(bus);
}

static void *refresh(void *unused)
{
    MimeDhcp6Snapshot snapshot = {.version = MIME_DHCP6_VERSION, .missing_result = MIME_DHCP6_UNAVAILABLE};
    capture(&snapshot);
    pthread_mutex_lock(&cache_lock);
    snapshot.generation = current.generation + 1;
    current = snapshot;
    uint64_t now = monotonic_us();
    refresh_at = now + 1000000;
    expires_at = now + 2500000;
    refreshing = false;
    pthread_mutex_unlock(&cache_lock);
    return NULL;
}
#endif

uint64_t mime_net_dhcp6(MimeVm *vm, uint64_t pa, uint64_t size, uint64_t reserved, uint64_t *value)
{
    *value = 0;
    if (size != sizeof(MimeDhcp6Snapshot) || reserved)
        return MIME_HC_STATUS_INVALID;
#if defined(__linux__) && defined(MIME_HAVE_SDBUS)
    MimeDhcp6Snapshot *dst = mime_vm_phys(vm, pa, sizeof(*dst));
    if (!dst)
        return MIME_HC_STATUS_INVALID;
    if (mime_net_offline())
        return MIME_HC_STATUS_UNSUPPORTED;
    pthread_mutex_lock(&cache_lock);
    uint64_t now = monotonic_us();
    if (!refreshing && now >= refresh_at) {
        pthread_t worker;
        refreshing = pthread_create(&worker, NULL, refresh, NULL) == 0;
        if (refreshing)
            pthread_detach(worker);
        else
            refresh_at = now + 1000000;
    }
    if (now < expires_at) {
        *dst = current;
        time_t wall = time(NULL);
        for (unsigned i = 0; i < dst->count; i++) {
            MimeDhcp6Lease *lease = &dst->leases[i];
            if (lease->result == MIME_DHCP6_LEASE &&
                (wall < 0 || (uint64_t)wall < lease->acquired || (uint64_t)wall - lease->acquired >= lease->valid))
                lease->result = MIME_DHCP6_NO_LEASE;
        }
    } else {
        memset(dst, 0, sizeof(*dst));
        dst->version = MIME_DHCP6_VERSION;
        dst->missing_result = refreshing ? MIME_DHCP6_RETRY : MIME_DHCP6_UNAVAILABLE;
    }
    pthread_mutex_unlock(&cache_lock);
    *value = sizeof(*dst);
    return MIME_HC_STATUS_OK;
#else
    return MIME_HC_STATUS_UNSUPPORTED;
#endif
}
