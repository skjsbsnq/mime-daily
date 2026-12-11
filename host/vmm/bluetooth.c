#include "vmm.h"
#include <mime/bluetooth.h>

#if defined(__linux__) && defined(MIME_HAVE_SDBUS)
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>
#include <time.h>

#define BLUEZ "org.bluez"
#define ADAPTER BLUEZ ".Adapter1"
#define DEVICE BLUEZ ".Device1"
#define MANAGER BLUEZ ".AgentManager1"
#define AGENT BLUEZ ".Agent1"
#define AGENT_PATH "/org/mime/BluetoothAgent"
#define BUS_TIMEOUT 250000u
#define PAIR_SECONDS 60u
#define OBJECT_PATH_SIZE 96u

#define BT_OK MIME_HC_STATUS_OK
#define BT_INVALID MIME_HC_STATUS_INVALID
#define BT_MISSING MIME_HC_STATUS_NOT_FOUND
#define BT_DENIED MIME_HC_STATUS_ACCESS_DENIED
#define BT_IO MIME_HC_STATUS_IO_ERROR
#define BT_UNSUPPORTED MIME_HC_STATUS_UNSUPPORTED
#define BT_BUSY MIME_HC_STATUS_BUSY
#define BT_TIMEOUT MIME_HC_STATUS_TIMEOUT

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + (uint64_t)ts.tv_nsec / 1000;
}

static uint32_t bus_status(int rc, const sd_bus_error *error)
{
    if (rc >= 0)
        return BT_OK;
    if (sd_bus_error_has_name(error, SD_BUS_ERROR_SERVICE_UNKNOWN) ||
        sd_bus_error_has_name(error, SD_BUS_ERROR_NAME_HAS_NO_OWNER))
        return BT_UNSUPPORTED;
    if (sd_bus_error_has_name(error, SD_BUS_ERROR_UNKNOWN_OBJECT) ||
        sd_bus_error_has_name(error, BLUEZ ".Error.DoesNotExist"))
        return BT_MISSING;
    if (sd_bus_error_has_name(error, BLUEZ ".Error.NotReady"))
        return MIME_BT_RADIO_GONE;
    if (sd_bus_error_has_name(error, BLUEZ ".Error.NotConnected"))
        return MIME_BT_NOT_CONNECTED;
    if (sd_bus_error_has_name(error, BLUEZ ".Error.Canceled") ||
        sd_bus_error_has_name(error, BLUEZ ".Error.AuthenticationCanceled"))
        return MIME_BT_CANCELLED;
    if (rc == -ETIMEDOUT || sd_bus_error_has_name(error, BLUEZ ".Error.AuthenticationTimeout"))
        return BT_TIMEOUT;
    if (rc == -EPERM || rc == -EACCES || sd_bus_error_has_name(error, BLUEZ ".Error.Rejected") ||
        sd_bus_error_has_name(error, BLUEZ ".Error.AuthenticationRejected") ||
        sd_bus_error_has_name(error, BLUEZ ".Error.AuthenticationFailed") ||
        sd_bus_error_has_name(error, BLUEZ ".Error.NotAuthorized"))
        return BT_DENIED;
    if (rc == -EBUSY || sd_bus_error_has_name(error, BLUEZ ".Error.InProgress"))
        return BT_BUSY;
    if (rc == -ENOMEM)
        return MIME_HC_STATUS_NO_MEMORY;
    if (sd_bus_error_has_name(error, BLUEZ ".Error.AlreadyExists"))
        return MIME_HC_STATUS_EXISTS;
    if (rc == -ENOENT || rc == -ECONNREFUSED || rc == -ENOTSUP ||
        sd_bus_error_has_name(error, BLUEZ ".Error.NotSupported"))
        return BT_UNSUPPORTED;
    return BT_IO;
}

static int open_bus(sd_bus **bus)
{
    int rc = sd_bus_open_system(bus);
    if (rc >= 0)
        rc = sd_bus_set_method_call_timeout(*bus, BUS_TIMEOUT);
    return rc;
}

typedef struct {
    MimeBtDevice record;
    char path[OBJECT_PATH_SIZE], adapter[OBJECT_PATH_SIZE];
    bool powered;
} BluezDevice;

typedef struct {
    BluezDevice radios[MIME_BT_MAX_RADIOS], devices[MIME_BT_MAX_DEVICES];
    unsigned radio_count, device_count;
    char owner[64];
} BluezObjects;

static uint64_t parse_address(const char *str)
{
    uint64_t result = 0;
    if (strlen(str) != 17)
        return 0;
    for (unsigned i = 0; i < 6; i++) {
        if (i && *str++ != ':')
            return 0;
        for (unsigned j = 0; j < 2; j++, str++) {
            unsigned c = (unsigned char)*str;
            unsigned digit = c >= '0' && c <= '9' ? c - '0' : (c | 32u) - 'a' + 10;
            if (digit > 15)
                return 0;
            result = (result << 4) | digit;
        }
    }
    return result;
}

static void copy_name(char *dst, const char *src)
{
    size_t size = strlen(src);
    if (size >= sizeof(((MimeBtDevice *)0)->name)) {
        size = sizeof(((MimeBtDevice *)0)->name) - 1;
        while (((unsigned char)src[size] & 0xc0) == 0x80)
            size--;
    }
    memcpy(dst, src, size);
    dst[size] = 0;
}

static int read_properties(sd_bus_message *msg, BluezDevice *item)
{
    int rc = sd_bus_message_enter_container(msg, 'a', "{sv}");
    if (rc <= 0)
        return rc ? rc : -EBADMSG;
    const char *key, *alias = nullptr, *name = nullptr;
    while ((rc = sd_bus_message_enter_container(msg, 'e', "sv")) > 0) {
        const char *type;
        if ((rc = sd_bus_message_read(msg, "s", &key)) <= 0 ||
            (rc = sd_bus_message_peek_type(msg, nullptr, &type)) <= 0)
            return rc ? rc : -EBADMSG;
        if (!strcmp(type, "s") && (!strcmp(key, "Address") || !strcmp(key, "Alias") || !strcmp(key, "Name"))) {
            const char *value;
            rc = sd_bus_message_read(msg, "v", "s", &value);
            if (rc > 0) {
                if (!strcmp(key, "Address"))
                    item->record.address = parse_address(value);
                else if (!strcmp(key, "Alias"))
                    alias = value;
                else
                    name = value;
            }
        } else if (!strcmp(type, "o") && !strcmp(key, "Adapter")) {
            const char *path;
            rc = sd_bus_message_read(msg, "v", "o", &path);
            if (rc > 0 && strlen(path) < sizeof(item->adapter))
                strcpy(item->adapter, path);
        } else if (!strcmp(type, "u") && !strcmp(key, "Class")) {
            rc = sd_bus_message_read(msg, "v", "u", &item->record.device_class);
            item->record.fields |= 2;
        } else if (!strcmp(type, "b")) {
            int yes;
            rc = sd_bus_message_read(msg, "v", "b", &yes);
            if (rc > 0 && yes) {
                if (!strcmp(key, "Paired"))
                    item->record.fields |= 8 | 16;
                else if (!strcmp(key, "Bonded"))
                    item->record.fields |= 16;
                else if (!strcmp(key, "Connected"))
                    item->record.fields |= 32;
                else if (!strcmp(key, "Powered"))
                    item->powered = true;
            }
        } else
            rc = sd_bus_message_skip(msg, "v");
        if (rc <= 0)
            return rc ? rc : -EBADMSG;
        if ((rc = sd_bus_message_exit_container(msg)) < 0)
            return rc;
    }
    if (rc < 0)
        return rc;
    if (alias || name) {
        copy_name(item->record.name, alias ? alias : name);
        item->record.fields |= 4;
    }
    item->record.fields |= 1;
    return sd_bus_message_exit_container(msg);
}

static int read_objects(sd_bus_message *msg, BluezObjects *objects)
{
    const char *owner = sd_bus_message_get_sender(msg);
    if (!owner || *owner != ':' || strlen(owner) >= sizeof(objects->owner))
        return -EBADMSG;
    strcpy(objects->owner, owner);
    int rc = sd_bus_message_enter_container(msg, 'a', "{oa{sa{sv}}}");
    if (rc <= 0)
        return rc ? rc : -EBADMSG;
    while ((rc = sd_bus_message_enter_container(msg, 'e', "oa{sa{sv}}")) > 0) {
        const char *path, *iface;
        if ((rc = sd_bus_message_read(msg, "o", &path)) <= 0 ||
            (rc = sd_bus_message_enter_container(msg, 'a', "{sa{sv}}")) <= 0)
            return rc ? rc : -EBADMSG;
        while ((rc = sd_bus_message_enter_container(msg, 'e', "sa{sv}")) > 0) {
            if ((rc = sd_bus_message_read(msg, "s", &iface)) <= 0)
                return rc ? rc : -EBADMSG;
            bool radio = !strcmp(iface, ADAPTER);
            if ((!radio && strcmp(iface, DEVICE)) || strlen(path) >= OBJECT_PATH_SIZE) {
                if ((rc = sd_bus_message_skip(msg, "a{sv}")) < 0)
                    return rc;
            } else {
                BluezDevice item = {};
                if ((rc = read_properties(msg, &item)) < 0)
                    return rc;
                if (item.record.address && (radio || *item.adapter)) {
                    unsigned *count = radio ? &objects->radio_count : &objects->device_count;
                    if (*count == (radio ? MIME_BT_MAX_RADIOS : MIME_BT_MAX_DEVICES))
                        return -EOVERFLOW;
                    strcpy(item.path, path);
                    (radio ? objects->radios : objects->devices)[(*count)++] = item;
                }
            }
            if ((rc = sd_bus_message_exit_container(msg)) < 0)
                return rc;
        }
        if (rc < 0 || (rc = sd_bus_message_exit_container(msg)) < 0 ||
            (rc = sd_bus_message_exit_container(msg)) < 0)
            return rc;
    }
    return rc;
}

static uint32_t query_objects(sd_bus *bus, BluezObjects *objects)
{
    sd_bus_message *call = nullptr, *reply = nullptr;
    sd_bus_error error = SD_BUS_ERROR_NULL;
    int rc = sd_bus_message_new_method_call(bus, &call, BLUEZ, "/", "org.freedesktop.DBus.ObjectManager",
                                           "GetManagedObjects");
    /* Passive enumeration must not start the host Bluetooth daemon. */
    if (rc >= 0)
        rc = sd_bus_message_set_auto_start(call, 0);
    if (rc >= 0)
        rc = sd_bus_call(bus, call, BUS_TIMEOUT, &error, &reply);
    uint32_t status = bus_status(rc, &error);
    if (!status) {
        memset(objects, 0, sizeof(*objects));
        rc = read_objects(reply, objects);
        if (rc < 0)
            status = rc == -EOVERFLOW ? MIME_BT_OVERFLOW : BT_IO;
    }
    sd_bus_message_unref(call);
    sd_bus_message_unref(reply);
    sd_bus_error_free(&error);
    return status;
}

static pthread_mutex_t snapshot_lock = PTHREAD_MUTEX_INITIALIZER;
static BluezObjects snapshot;
static uint64_t snapshot_generation, snapshot_until;
static uint32_t snapshot_status;

static const BluezDevice *find_radio(const BluezObjects *objects, uint64_t address, const char *path)
{
    for (unsigned i = 0; i < objects->radio_count; i++) {
        const BluezDevice *item = &objects->radios[i];
        if ((address && item->record.address == address) || (path && !strcmp(item->path, path)))
            return item;
    }
    return nullptr;
}

static uint32_t list_objects(unsigned op, MimeBtList *list)
{
    if (list->adapter > MIME_BT_ADDRESS_MASK || (!list->generation && list->offset))
        return BT_INVALID;
    if (pthread_mutex_trylock(&snapshot_lock))
        return MIME_BT_RETRY;
    if (!list->generation && now_us() >= snapshot_until) {
        sd_bus *bus = nullptr;
        int rc = open_bus(&bus);
        snapshot_status = rc < 0 ? bus_status(rc, nullptr) : query_objects(bus, &snapshot);
        sd_bus_unref(bus);
        if (++snapshot_generation == 0)
            ++snapshot_generation;
        snapshot_until = now_us() + 500000;
    }
    uint32_t status = list->generation && list->generation != snapshot_generation ? MIME_BT_RETRY : snapshot_status;
    if (!status) {
        const BluezDevice *radio = find_radio(&snapshot, list->adapter, nullptr);
        if (list->adapter && !radio)
            status = MIME_BT_RADIO_GONE;
        else {
            list->generation = snapshot_generation;
            list->count = list->total = 0;
            bool radios = op == MIME_BT_LIST_RADIOS;
            unsigned n = radios ? snapshot.radio_count : snapshot.device_count;
            for (unsigned i = 0; i < n; i++) {
                const BluezDevice *item = &(radios ? snapshot.radios : snapshot.devices)[i];
                if (radio && (radios ? radio != item : strcmp(item->adapter, radio->path) != 0))
                    continue;
                if (!radios && !radio && !find_radio(&snapshot, 0, item->adapter))
                    continue;
                if (list->total++ >= list->offset && list->count < MIME_BT_PAGE_RECORDS)
                    list->devices[list->count++] = item->record;
            }
        }
    }
    pthread_mutex_unlock(&snapshot_lock);
    return status;
}

/* Each operation gets its own D-Bus connection. BlueZ releases discovery and
 * cancels bonding owned by that sender when the connection goes away. */
static pthread_mutex_t job_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t job_changed = PTHREAD_COND_INITIALIZER;
static struct {
    MimeVm *vm;
    MimeBtControl control;
    uint64_t until;
    bool running, cancelled, awaiting_reply, answered, report;
} job;
static uint64_t next_job;

typedef struct {
    sd_bus *bus;
    sd_bus_message *pending;
    const BluezDevice *device;
    const char *owner;
    uint64_t deadline, challenge;
    uint32_t status;
    bool done, cancelled;
} BluezOperation;

static bool from_bluez(BluezOperation *op, sd_bus_message *msg)
{
    const char *sender = sd_bus_message_get_sender(msg);
    return sender && !strcmp(sender, op->owner);
}

static int agent_prompt(sd_bus_message *msg, void *userdata, sd_bus_error *error)
{
    BluezOperation *op = userdata;
    const char *method = sd_bus_message_get_member(msg), *path;
    if (!from_bluez(op, msg))
        return sd_bus_error_set_const(error, SD_BUS_ERROR_ACCESS_DENIED, "Unexpected agent caller");
    if (!strcmp(method, "Release") || !strcmp(method, "Cancel")) {
        op->cancelled = true;
        pthread_mutex_lock(&job_lock);
        job.awaiting_reply = job.report = false;
        pthread_mutex_unlock(&job_lock);
        return sd_bus_reply_method_return(msg, "");
    }
    if (!strcmp(method, "AuthorizeService") || !strcmp(method, "RequestAuthorization"))
        return sd_bus_error_set_const(error, BLUEZ ".Error.Rejected", "Authorization is outside this pairing request");
    if (sd_bus_message_read(msg, "o", &path) <= 0 || strcmp(path, op->device->path))
        return sd_bus_error_set_const(error, BLUEZ ".Error.Rejected", "Unexpected pairing device");
    uint32_t kind, value = 0;
    if (!strcmp(method, "RequestPinCode"))
        kind = MIME_BT_PIN;
    else if (!strcmp(method, "RequestPasskey"))
        kind = MIME_BT_PASSKEY;
    else if (!strcmp(method, "RequestConfirmation") || !strcmp(method, "DisplayPasskey")) {
        if (sd_bus_message_read(msg, "u", &value) <= 0 || value > 999999)
            return sd_bus_error_set_const(error, BLUEZ ".Error.Rejected", "Invalid passkey");
        kind = !strcmp(method, "RequestConfirmation") ? MIME_BT_CONFIRM : MIME_BT_DISPLAY;
    } else
        return sd_bus_error_set_const(error, BLUEZ ".Error.Rejected", "Unsupported pairing method");
    pthread_mutex_lock(&job_lock);
    bool denied = job.cancelled || op->cancelled || op->pending;
    bool repeated_display = kind == MIME_BT_DISPLAY && job.control.method == kind && job.control.value == value;
    if (!denied && !repeated_display) {
        job.control.challenge = ++op->challenge;
        job.control.method = kind;
        job.control.value = value;
        job.control.device = op->device->record;
        job.awaiting_reply = kind != MIME_BT_DISPLAY;
        job.answered = false;
        job.report = true;
        if (job.awaiting_reply)
            op->pending = sd_bus_message_ref(msg);
    }
    pthread_mutex_unlock(&job_lock);
    if (denied)
        return sd_bus_error_set_const(error, BLUEZ ".Error.Rejected", "Pairing challenge unavailable");
    return kind == MIME_BT_DISPLAY ? sd_bus_reply_method_return(msg, "") : 1;
}

static const sd_bus_vtable agent_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Release", "", "", agent_prompt, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Cancel", "", "", agent_prompt, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestPinCode", "o", "s", agent_prompt, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestPasskey", "o", "u", agent_prompt, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestConfirmation", "ou", "", agent_prompt, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("DisplayPasskey", "ouq", "", agent_prompt, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("DisplayPinCode", "os", "", agent_prompt, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RequestAuthorization", "o", "", agent_prompt, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AuthorizeService", "os", "", agent_prompt, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

static int method_done(sd_bus_message *msg, void *userdata, sd_bus_error *error)
{
    BluezOperation *op = userdata;
    const sd_bus_error *reply = sd_bus_message_get_error(msg);
    op->status = reply ? bus_status(-sd_bus_message_get_errno(msg), reply) : BT_OK;
    op->done = true;
    return 1;
}

static void answer_prompt(BluezOperation *op, const MimeBtControl *answer)
{
    if (!answer->accept)
        sd_bus_reply_method_errorf(op->pending, BLUEZ ".Error.Rejected", "Rejected by the pairing caller");
    else if (answer->method == MIME_BT_PIN) {
        char pin[17] = {};
        memcpy(pin, answer->pin, answer->pin_length);
        sd_bus_reply_method_return(op->pending, "s", pin);
    } else if (answer->method == MIME_BT_PASSKEY)
        sd_bus_reply_method_return(op->pending, "u", answer->value);
    else
        sd_bus_reply_method_return(op->pending, "");
    op->pending = sd_bus_message_unref(op->pending);
}

static uint32_t run_method(BluezOperation *op, const char *path, const char *iface, const char *method, unsigned seconds)
{
    sd_bus_slot *slot = nullptr;
    sd_bus_message *call = nullptr;
    int rc = sd_bus_message_new_method_call(op->bus, &call, op->owner, path, iface, method);
    pthread_mutex_lock(&job_lock);
    bool cancelled_before_send = job.cancelled || op->cancelled;
    if (rc >= 0 && !cancelled_before_send)
        rc = sd_bus_call_async(op->bus, &slot, call, method_done, op, (uint64_t)seconds * 1000000);
    pthread_mutex_unlock(&job_lock);
    sd_bus_message_unref(call);
    if (cancelled_before_send)
        return MIME_BT_CANCELLED;
    if (rc < 0)
        return bus_status(rc, nullptr);
    op->done = false;
    while (!op->done) {
        pthread_mutex_lock(&job_lock);
        bool cancelled = job.cancelled;
        bool expired = now_us() >= op->deadline;
        if (!cancelled && !op->cancelled && !expired && op->pending && job.answered) {
            answer_prompt(op, &job.control);
            job.answered = false;
            memset(job.control.pin, 0, sizeof(job.control.pin));
        }
        pthread_mutex_unlock(&job_lock);
        if (cancelled || op->cancelled || expired) {
            op->status = cancelled || op->cancelled ? MIME_BT_CANCELLED : BT_TIMEOUT;
            break;
        }
        rc = sd_bus_process(op->bus, nullptr);
        if (!rc)
            rc = sd_bus_wait(op->bus, 50000);
        if (rc < 0) {
            op->status = bus_status(rc, nullptr);
            break;
        }
    }
    sd_bus_slot_unref(slot);
    return op->status;
}

static uint32_t inquire(BluezOperation *op, const BluezDevice *radio, unsigned seconds)
{
    uint32_t status = run_method(op, radio->path, ADAPTER, "StartDiscovery", 1);
    if (status)
        return status == BT_MISSING ? MIME_BT_RADIO_GONE : status;
    uint64_t until = now_us() + (uint64_t)seconds * 1000000;
    while (now_us() < until) {
        pthread_mutex_lock(&job_lock);
        bool cancelled = job.cancelled;
        pthread_mutex_unlock(&job_lock);
        if (cancelled)
            return MIME_BT_CANCELLED;
        int rc = sd_bus_process(op->bus, nullptr);
        if (!rc)
            rc = sd_bus_wait(op->bus, 100000);
        if (rc < 0)
            return bus_status(rc, nullptr);
    }
    status = run_method(op, radio->path, ADAPTER, "StopDiscovery", 1);
    return status == BT_MISSING ? MIME_BT_RADIO_GONE : status;
}

static uint32_t operate(const MimeBtControl *request, sd_bus *bus, BluezObjects *objects, uint64_t deadline)
{
    uint32_t status = query_objects(bus, objects);
    if (status)
        return status == BT_UNSUPPORTED && request->adapter ? MIME_BT_RADIO_GONE : status;
    if (!objects->radio_count)
        return MIME_BT_RADIO_GONE;
    const BluezDevice *radio = request->adapter ? find_radio(objects, request->adapter, nullptr) : nullptr;
    if (request->adapter && !radio)
        return MIME_BT_RADIO_GONE;
    BluezOperation operation = {.bus = bus, .owner = objects->owner, .deadline = deadline};
    if (request->op == MIME_BT_INQUIRY) {
        /* One inquiry belongs to one adapter and one BlueZ sender. */
        if (!radio || !radio->powered)
            return MIME_BT_RADIO_GONE;
        return inquire(&operation, radio, request->seconds);
    }
    const BluezDevice *selected_radio = nullptr;
    for (unsigned i = 0; i < objects->device_count; i++) {
        const BluezDevice *device = &objects->devices[i];
        const BluezDevice *owner = find_radio(objects, 0, device->adapter);
        if (device->record.address != request->address || !owner || (radio && owner != radio))
            continue;
        if (operation.device)
            return BT_INVALID; /* the address is ambiguous without a radio handle */
        operation.device = device;
        selected_radio = owner;
    }
    if (!operation.device)
        return BT_MISSING;
    if (!selected_radio->powered)
        return MIME_BT_RADIO_GONE;
    if (request->op == MIME_BT_DISCONNECT)
        return run_method(&operation, operation.device->path, DEVICE, "Disconnect", 2);
    if (operation.device->record.fields & 8)
        return MIME_HC_STATUS_EXISTS;
    pthread_mutex_lock(&job_lock);
    job.control.adapter = selected_radio->record.address;
    pthread_mutex_unlock(&job_lock);
    sd_bus_slot *agent = nullptr;
    sd_bus_error error = SD_BUS_ERROR_NULL;
    int rc = sd_bus_add_object_vtable(bus, &agent, AGENT_PATH, AGENT, agent_vtable, &operation);
    if (rc >= 0)
        rc = sd_bus_call_method(bus, operation.owner, "/org/bluez", MANAGER, "RegisterAgent", &error, nullptr,
                                "os", AGENT_PATH, "KeyboardDisplay");
    status = bus_status(rc, &error);
    sd_bus_error_free(&error);
    if (!status)
        status = run_method(&operation, operation.device->path, DEVICE, "Pair", PAIR_SECONDS);
    if (operation.pending) {
        sd_bus_reply_method_errorf(operation.pending, BLUEZ ".Error.Canceled", "Pairing ended");
        sd_bus_message_unref(operation.pending);
    }
    /* Closing this private connection also unregisters the agent. */
    sd_bus_slot_unref(agent);
    return status;
}

static void *run_job(void *unused)
{
    pthread_mutex_lock(&job_lock);
    MimeBtControl request = job.control;
    uint64_t deadline = job.until;
    bool cancelled = job.cancelled;
    pthread_mutex_unlock(&job_lock);
    uint32_t status = MIME_BT_CANCELLED;
    if (!cancelled) {
        BluezObjects *objects = malloc(sizeof(*objects));
        sd_bus *bus = nullptr;
        int rc = objects ? open_bus(&bus) : -ENOMEM;
        status = rc < 0 ? bus_status(rc, nullptr) : operate(&request, bus, objects, deadline);
        sd_bus_close_unref(bus);
        free(objects);
        pthread_mutex_lock(&snapshot_lock);
        snapshot_until = 0;
        pthread_mutex_unlock(&snapshot_lock);
    }
    pthread_mutex_lock(&job_lock);
    job.control.status = job.cancelled ? MIME_BT_CANCELLED : status;
    if (job.control.status || job.control.method != MIME_BT_DISPLAY)
        job.report = false;
    job.awaiting_reply = job.answered = false;
    memset(job.control.pin, 0, sizeof(job.control.pin));
    job.running = false;
    if (job.cancelled)
        job.vm = nullptr;
    pthread_cond_broadcast(&job_changed);
    pthread_mutex_unlock(&job_lock);
    return nullptr;
}

static uint32_t start_job(MimeVm *vm, MimeBtControl *request)
{
    if (request->job || request->adapter > MIME_BT_ADDRESS_MASK || request->address > MIME_BT_ADDRESS_MASK ||
        (request->op == MIME_BT_INQUIRY ? (!request->adapter || request->address || !request->seconds ||
         request->seconds > 62) : (!request->address || request->seconds)))
        return BT_INVALID;
    if (job.running || (job.vm && now_us() < job.until))
        return BT_BUSY;
    uint64_t id = ++next_job;
    if (!id)
        id = ++next_job;
    job.vm = vm;
    job.control = (MimeBtControl){.op = request->op, .adapter = request->adapter, .address = request->address,
                                 .seconds = request->seconds, .job = id};
    job.running = true;
    job.cancelled = job.awaiting_reply = job.answered = job.report = false;
    unsigned seconds = request->op == MIME_BT_INQUIRY ? request->seconds + 3 : PAIR_SECONDS + 2;
    job.until = now_us() + (uint64_t)seconds * 1000000;
    pthread_t thread;
    if (pthread_create(&thread, nullptr, run_job, nullptr)) {
        job.running = false;
        job.vm = nullptr;
        return BT_IO;
    }
    pthread_detach(thread);
    request->job = id;
    return BT_OK;
}

static uint32_t control(MimeVm *vm, MimeBtControl *request)
{
    uint32_t status = BT_OK;
    pthread_mutex_lock(&job_lock);
    if (request->op <= MIME_BT_DISCONNECT)
        status = start_job(vm, request);
    else if (!request->job || job.vm != vm || request->job != job.control.job || job.cancelled)
        status = BT_MISSING;
    else if (request->op == MIME_BT_POLL) {
        request->state = job.report ? MIME_BT_PROMPT : job.running ? MIME_BT_RUNNING : MIME_BT_COMPLETE;
        request->status = job.control.status;
        if (job.report) {
            request->adapter = job.control.adapter;
            request->challenge = job.control.challenge;
            request->method = job.control.method;
            request->value = job.control.value;
            request->device = job.control.device;
            job.report = false;
        }
    } else if (request->op == MIME_BT_REPLY) {
        if (!job.running || !job.awaiting_reply || job.report || !request->challenge ||
            request->challenge != job.control.challenge || request->method != job.control.method ||
            request->method == MIME_BT_DISPLAY || request->accept > MIME_BT_ACCEPT || request->pin_length > 16 ||
            (request->accept && ((request->method == MIME_BT_PIN && !request->pin_length) ||
             (request->method == MIME_BT_PASSKEY && request->value > 999999) ||
             (request->method == MIME_BT_CONFIRM && request->value != job.control.value))))
            status = BT_INVALID;
        else {
            for (unsigned i = 0; request->accept && request->method == MIME_BT_PIN && i < request->pin_length; i++)
                if (request->pin[i] < 0x20 || request->pin[i] > 0x7e) {
                    pthread_mutex_unlock(&job_lock);
                    return BT_INVALID;
                }
            job.awaiting_reply = false;
            job.control.accept = request->accept;
            job.control.value = request->value;
            job.control.pin_length = request->pin_length;
            memcpy(job.control.pin, request->pin, sizeof(request->pin));
            job.answered = true;
        }
    } else
        status = BT_INVALID;
    pthread_mutex_unlock(&job_lock);
    return status;
}

static uint32_t cancel_job(MimeVm *vm, uint64_t id)
{
    pthread_mutex_lock(&job_lock);
    uint32_t status = BT_MISSING;
    if (id && job.vm == vm && job.control.job == id) {
        job.cancelled = true;
        if (!job.running)
            job.vm = nullptr;
        status = BT_OK;
    }
    pthread_mutex_unlock(&job_lock);
    return status;
}

void mime_bluetooth_close(MimeVm *vm)
{
    pthread_mutex_lock(&job_lock);
    if (job.vm == vm) {
        uint64_t id = job.control.job;
        job.cancelled = true;
        while (job.running && job.vm == vm && job.control.job == id)
            pthread_cond_wait(&job_changed, &job_lock);
        if (job.vm == vm && job.control.job == id)
            job.vm = nullptr;
    }
    pthread_mutex_unlock(&job_lock);
}

uint64_t mime_bluetooth(MimeVm *vm, uint64_t op, uint64_t pa, uint64_t size)
{
    const char *enabled = getenv("MIME_BLUETOOTH_HARDWARE");
    if (!enabled || strcmp(enabled, "1"))
        return BT_UNSUPPORTED;
    if (op <= MIME_BT_LIST_DEVICES && size == sizeof(MimeBtList)) {
        MimeBtList *shared = mime_vm_phys(vm, pa, size);
        if (!shared)
            return BT_INVALID;
        MimeBtList list = {.adapter = shared->adapter, .generation = shared->generation, .offset = shared->offset};
        uint32_t status = list_objects((unsigned)op, &list);
        if (!status)
            memcpy(shared, &list, sizeof(list));
        return status;
    }
    if (op == MIME_BT_CLOSE && !size)
        return cancel_job(vm, pa);
    if (op >= MIME_BT_INQUIRY && op < MIME_BT_CLOSE && size == sizeof(MimeBtControl)) {
        MimeBtControl *shared = mime_vm_phys(vm, pa, size);
        if (!shared)
            return BT_INVALID;
        MimeBtControl request;
        memcpy(&request, shared, sizeof(request));
        if (request.op != op)
            return BT_INVALID;
        uint32_t status = control(vm, &request);
        if (!status)
            memcpy(shared, &request, sizeof(request));
        return status;
    }
    return BT_INVALID;
}
#else
uint64_t mime_bluetooth(MimeVm *vm, uint64_t op, uint64_t pa, uint64_t size)
{
    return MIME_HC_STATUS_UNSUPPORTED;
}
void mime_bluetooth_close(MimeVm *vm) {}
#endif
