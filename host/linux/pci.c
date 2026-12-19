#include "../vmm/vmm.h"
#include "../vmm/pci.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PCI_DEVICES "/sys/bus/pci/devices"

static unsigned long read_hex(const char *device, const char *name)
{
    char path[512], text[32] = "";
    snprintf(path, sizeof(path), PCI_DEVICES "/%s/%s", device, name);
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;
    if (!fgets(text, sizeof(text), f))
        text[0] = 0;
    fclose(f);
    return strtoul(text, nullptr, 16);
}

typedef struct GpuPciEntry {
    uint16_t domain;
    uint8_t bus;
    uint8_t devfn;
    MimeBootGpu gpu;
} GpuPciEntry;

static int gpu_entry_cmp(const void *a, const void *b)
{
    const GpuPciEntry *x = a, *y = b;
    if (x->domain != y->domain)
        return (int)x->domain - (int)y->domain;
    if (x->bus != y->bus)
        return (int)x->bus - (int)y->bus;
    return (int)x->devfn - (int)y->devfn;
}

/* the subsystem, revision and place of each gpu, from the display controllers with its vendor and device in turn. */
void mime_host_gpu_pci(MimeBootGpu *gpus, uint32_t count)
{
    DIR *dir = opendir(PCI_DEVICES);
    if (!dir)
        return;
    GpuPciEntry found[16];
    uint32_t found_count = 0;
    struct dirent *e;
    while ((e = readdir(dir))) {
        unsigned domain, bus, slot, function;
        if (sscanf(e->d_name, "%x:%x:%x.%x", &domain, &bus, &slot, &function) != 4 || domain > 0xFFFFu || bus > 255u ||
            slot > 31u || function > 7u || read_hex(e->d_name, "class") >> 16 != 0x03)
            continue;
        uint32_t vendor = (uint32_t)read_hex(e->d_name, "vendor");
        if (!vendor || vendor == 0xFFFFu)
            continue;
        if (found_count >= MIME_ARRAY_COUNT(found))
            continue;
        found[found_count++] = (GpuPciEntry){
            .domain = (uint16_t)domain,
            .bus = (uint8_t)bus,
            .devfn = (uint8_t)(slot << 3 | function),
            .gpu = {
                .vendor = vendor,
                .device = (uint32_t)read_hex(e->d_name, "device"),
                .subsystem = (uint32_t)(read_hex(e->d_name, "subsystem_device") << 16 |
                                        read_hex(e->d_name, "subsystem_vendor")),
                .revision = (uint32_t)read_hex(e->d_name, "revision"),
                .bus = bus,
                .slot = slot << 3 | function,
            },
        };
    }
    closedir(dir);
    if (found_count > 1)
        qsort(found, found_count, sizeof(found[0]), gpu_entry_cmp);
    bool taken[MIME_BOOT_GPUS] = {};
    for (uint32_t n = 0; n < found_count; n++) {
        const MimeBootGpu *src = &found[n].gpu;
        for (uint32_t i = 0; i < count && i < MIME_BOOT_GPUS; i++) {
            if (taken[i] || gpus[i].vendor != src->vendor || gpus[i].device != src->device)
                continue;
            taken[i] = true;
            gpus[i].subsystem = src->subsystem;
            gpus[i].revision = src->revision;
            gpus[i].bus = src->bus;
            gpus[i].slot = src->slot;
            break;
        }
    }
}

static bool parse_address(const char *name, unsigned *domain, unsigned *bus, unsigned *devfn)
{
    unsigned slot, function;
    if (sscanf(name, "%x:%x:%x.%x", domain, bus, &slot, &function) != 4 || *domain > 0xFFFFu || *bus > 255 ||
        slot > 31 || function > 7)
        return false;
    *devfn = slot << 3 | function;
    return true;
}

/* the directory a function's sysfs entry sits in is the bridge above it, or a pciDDDD:BB host bridge. */
static uint16_t parent_of(const char *name, unsigned expected_domain)
{
    char path[512], target[512];
    snprintf(path, sizeof(path), PCI_DEVICES "/%s", name);
    ssize_t length = readlink(path, target, sizeof(target) - 1);
    if (length <= 0)
        return MIME_PCI_ROOT;
    target[length] = 0;
    char *last = strrchr(target, '/');
    if (!last)
        return MIME_PCI_ROOT;
    *last = 0;
    const char *above = strrchr(target, '/');
    above = above ? above + 1 : target;
    unsigned domain, bus, devfn;
    return parse_address(above, &domain, &bus, &devfn) && domain == expected_domain
               ? (uint16_t)(bus << 8 | devfn)
               : MIME_PCI_ROOT;
}

/* root reads the whole space, a user the 64 bytes of the header. */
static uint32_t read_config(const char *name, uint8_t *out)
{
    char path[512];
    snprintf(path, sizeof(path), PCI_DEVICES "/%s/config", name);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    size_t total = 0;
    while (total < MIME_PCI_CONFIG) {
        ssize_t got = pread(fd, out + total, MIME_PCI_CONFIG - total, (off_t)total);
        if (got <= 0)
            break;
        total += (size_t)got;
    }
    close(fd);
    return (uint32_t)total;
}

/* an unassigned bar keeps its size in sysfs, from 0 to its size less one. */
static void read_sizes(const char *name, uint64_t sizes[7])
{
    char path[512], line[160];
    snprintf(path, sizeof(path), PCI_DEVICES "/%s/resource", name);
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    for (int i = 0; i < 7 && fgets(line, sizeof(line), f); i++) {
        unsigned long long start, end, flags;
        if (sscanf(line, "%llx %llx %llx", &start, &end, &flags) == 3 && end > start)
            sizes[i] = end - start + 1;
    }
    fclose(f);
}

static bool read_attr(const char *device, const char *attr, char *buf, size_t cap)
{
    char path[512];
    snprintf(path, sizeof(path), PCI_DEVICES "/%s/%s", device, attr);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    bool ok = fgets(buf, (int)cap, f) != nullptr;
    fclose(f);
    return ok;
}

static uint8_t parse_link_speed(const char *text)
{
    if (!text || !text[0])
        return 0;
    if (strstr(text, "64.0"))
        return 6;
    if (strstr(text, "32.0"))
        return 5;
    if (strstr(text, "16.0"))
        return 4;
    if (strstr(text, "8.0"))
        return 3;
    if (strstr(text, "5.0"))
        return 2;
    if (strstr(text, "2.5"))
        return 1;
    return 0;
}

static uint8_t read_link_width(const char *device, const char *attr)
{
    char text[32] = "";
    if (!read_attr(device, attr, text, sizeof(text)))
        return 0;
    unsigned long w = strtoul(text, nullptr, 10);
    if (w == 1 || w == 2 || w == 4 || w == 8 || w == 12 || w == 16 || w == 32)
        return (uint8_t)w;
    return 0;
}

static void put16(uint8_t *p, uint16_t v)
{
    memcpy(p, &v, sizeof(v));
}

static void put32(uint8_t *p, uint32_t v)
{
    memcpy(p, &v, sizeof(v));
}

static uint32_t ext_cap_hdr(uint16_t id, uint8_t ver, uint16_t next)
{
    return (uint32_t)id | ((uint32_t)(ver & 0xFu) << 16) | ((uint32_t)(next & 0xFFCu) << 20);
}

static uint64_t pci_dsn(uint16_t domain, uint8_t bus, uint8_t devfn, const uint8_t *cfg)
{
    uint64_t h = 0xCBF29CE484222325ull;
    uint8_t key[16] = {
        (uint8_t)domain, (uint8_t)(domain >> 8), bus, devfn,
        cfg[0x00], cfg[0x01], cfg[0x02], cfg[0x03],
        cfg[0x08], cfg[0x09], cfg[0x0A], cfg[0x0B],
        cfg[0x2C], cfg[0x2D], cfg[0x2E], cfg[0x2F],
    };
    for (size_t i = 0; i < sizeof(key); i++) {
        h ^= key[i];
        h *= 0x100000001B3ull;
    }
    h ^= h >> 33;
    h *= 0xFF51AFD7ED558CCDull;
    h ^= h >> 33;

    uint32_t hi = ((uint32_t)(h >> 32) & 0xFCFFFF00u) | 0xFFu;
    uint32_t lo = ((uint32_t)h & 0x00FFFFFFu) | 0xFE000000u;
    if ((hi & 0xFFFFFF00u) == 0)
        hi |= 0x00100000u;
    if ((lo & 0x00FFFFFFu) == 0)
        lo |= 0x00000001u;
    return ((uint64_t)hi << 32) | lo;
}

static bool has_std_cap(const uint8_t *cfg, uint8_t id)
{
    if (!(cfg[0x06] & 0x10))
        return false;
    uint32_t at = cfg[0x34] & 0xFCu;
    for (int n = 0; n < 48 && at >= 0x40; n++, at = cfg[at + 1] & 0xFCu)
        if (cfg[at] == id)
            return true;
    return false;
}

static bool find_msix_bar(const uint8_t *cfg, const uint64_t sizes[7], uint8_t *bir, uint32_t *table_off,
                          uint32_t *pba_off, uint16_t *entries)
{
    if ((cfg[0x0E] & 0x7Fu) != 0)
        return false;
    uint8_t cls = cfg[0x0B];
    uint8_t sub = cfg[0x0A];
    uint8_t prog = cfg[0x09];
    uint16_t count = 0;
    if (cls == 0x01 && sub == 0x08) {
        count = 16;
    } else if (cls == 0x02 || cls == 0x03 || (cls == 0x0C && sub == 0x03 && prog == 0x30)) {
        count = 8;
    } else {
        return false;
    }
    for (uint32_t i = 0; i < 6; i++) {
        uint32_t bar;
        memcpy(&bar, cfg + 0x10 + 4 * i, sizeof(bar));
        bool is_io = (bar & 1u) != 0;
        bool is_64 = !is_io && (bar & 6u) == 4u;
        if (!is_io && sizes[i] >= 0x1000u) {
            *bir = (uint8_t)i;
            if (sizes[i] >= 0x4000u) {
                *table_off = 0x2000u;
                *pba_off = 0x3000u;
            } else if (sizes[i] >= 0x2000u) {
                *table_off = 0x1000u;
                *pba_off = 0x1800u;
            } else {
                *table_off = 0x0800u;
                *pba_off = 0x0C00u;
            }
            *entries = count;
            return true;
        }
        if (is_64)
            i++;
    }
    return false;
}

static void synthesize_ext_caps(MimePciHostFunction *f)
{
    uint8_t hdr = f->config[0x0E] & 0x7Fu;
    if (hdr > 1)
        return;
    uint32_t existing;
    memcpy(&existing, f->config + 0x100, sizeof(existing));
    if (existing != 0)
        return;

    bool is_bridge = hdr == 1;
    uint16_t dsn_next = is_bridge ? 0x160u : 0x000u;

    /* AER extended capability at 0x100 chaining to DSN at 0x150. */
    put32(f->config + 0x100, ext_cap_hdr(0x0001u, 2u, 0x150u));
    put32(f->config + 0x10C, 0x00062030u);
    put32(f->config + 0x114, 0x00002000u);
    put32(f->config + 0x118, 0x000000A0u);

    /* Device Serial Number extended capability at 0x150. */
    uint64_t dsn = pci_dsn(f->domain, f->bus, f->devfn, f->config);
    put32(f->config + 0x150, ext_cap_hdr(0x0003u, 1u, dsn_next));
    put32(f->config + 0x154, (uint32_t)dsn);
    put32(f->config + 0x158, (uint32_t)(dsn >> 32));

    /* ACS extended capability at 0x160 for root and switch ports. */
    if (is_bridge) {
        put32(f->config + 0x160, ext_cap_hdr(0x000Du, 1u, 0x000u));
        put16(f->config + 0x164, 0x001Fu);
        put16(f->config + 0x166, 0x0000u);
    }
}

/* Reconstruct standard and extended PCIe caps when sysfs is truncated or a user reads the header alone. */
static void synthesize_host_caps(const char *name, MimePciHostFunction *f)
{
    if (f->length >= MIME_PCI_CONFIG)
        return;
    if (f->length >= 256) {
        if (has_std_cap(f->config, 0x10)) {
            synthesize_ext_caps(f);
            f->length = MIME_PCI_CONFIG;
        }
        return;
    }
    if (!(f->config[0x06] & 0x10))
        return;
    uint8_t hdr = f->config[0x0E] & 0x7Fu;
    if (hdr > 1)
        return;
    uint8_t cls = f->config[0x0B];
    uint8_t sub = f->config[0x0A];
    bool is_root = f->parent == MIME_PCI_ROOT;

    char text[64] = "";
    uint8_t max_spd = read_attr(name, "max_link_speed", text, sizeof(text)) ? parse_link_speed(text) : 0;
    uint8_t cur_spd = read_attr(name, "current_link_speed", text, sizeof(text)) ? parse_link_speed(text) : 0;
    uint8_t max_w = read_link_width(name, "max_link_width");
    uint8_t cur_w = read_link_width(name, "current_link_width");

    if (!max_spd)
        max_spd = (cls == 0x03 || (cls == 0x01 && sub == 0x08)) ? 3u : 2u;
    if (!cur_spd)
        cur_spd = max_spd;
    if (!max_w)
        max_w = cls == 0x03 ? 16u : (cls == 0x01 && sub == 0x08) ? 4u : 1u;
    if (!cur_w)
        cur_w = max_w;

    uint8_t bir = 0;
    uint32_t table_off = 0, pba_off = 0;
    uint16_t msix_entries = 0;
    bool add_msix = find_msix_bar(f->config, f->sizes, &bir, &table_off, &pba_off, &msix_entries);

    f->config[0x34] = 0x40;

    /* Power Management capability at 0x40. */
    f->config[0x40] = 0x01;
    f->config[0x41] = 0x50;
    put16(f->config + 0x42, 0x0003u);
    put16(f->config + 0x44, 0x0008u);

    /* MSI 64-bit capability at 0x50. */
    f->config[0x50] = 0x05;
    f->config[0x51] = 0x70;
    put16(f->config + 0x52, 0x0080u);

    /* PCI Express v2 capability at 0x70. */
    uint16_t port_type = 0;
    if (hdr == 1)
        port_type = is_root ? 4u : 6u;
    else
        port_type = is_root ? 9u : 0u;
    f->config[0x70] = 0x10;
    f->config[0x71] = add_msix ? 0xB0u : 0x00u;
    put16(f->config + 0x72, (uint16_t)(0x0002u | (port_type << 4)));
    put32(f->config + 0x74, 0x00008001u);
    put16(f->config + 0x78, 0x2010u);
    put32(f->config + 0x94, 0x00000010u);
    if (port_type != 9u) {
        uint32_t lcap = (uint32_t)max_spd | ((uint32_t)max_w << 4);
        uint16_t lsta = (uint16_t)(cur_spd | ((uint16_t)cur_w << 4));
        uint32_t lcap2 = max_spd <= 7u ? (((1u << max_spd) - 1u) << 1) : 0x7Eu;
        put32(f->config + 0x7C, lcap);
        put16(f->config + 0x82, lsta);
        put32(f->config + 0x9C, lcap2);
        put16(f->config + 0xA0, (uint16_t)(cur_spd & 0xFu));
    }

    /* MSI-X capability at 0xB0 for eligible endpoints. */
    if (add_msix) {
        f->config[0xB0] = 0x11;
        f->config[0xB1] = 0x00;
        put16(f->config + 0xB2, (uint16_t)(msix_entries - 1u));
        put32(f->config + 0xB4, (table_off & ~7u) | (bir & 7u));
        put32(f->config + 0xB8, (pba_off & ~7u) | (bir & 7u));
    }

    synthesize_ext_caps(f);
    f->length = MIME_PCI_CONFIG;
}

static int by_address(const void *a, const void *b)
{
    const MimePciHostFunction *x = a, *y = b;
    if (x->domain != y->domain)
        return (int)x->domain - (int)y->domain;
    return (x->bus << 8 | x->devfn) - (y->bus << 8 | y->devfn);
}

bool mime_pci_capture(MimePciCapture **out, size_t *size)
{
    DIR *dir = opendir(PCI_DEVICES);
    MimePciCapture *capture = dir ? calloc(1, sizeof(*capture)) : nullptr;
    uint32_t room = 0;
    struct dirent *e;
    while (capture && (e = readdir(dir))) {
        unsigned domain, bus, devfn;
        char path[512];
        if (!parse_address(e->d_name, &domain, &bus, &devfn))
            continue;
        /* a virtual function answers no configuration cycle, its vendor reads all ones. */
        snprintf(path, sizeof(path), PCI_DEVICES "/%s/physfn", e->d_name);
        if (access(path, F_OK) == 0)
            continue;
        if (capture->count == room) {
            room = room ? room * 2 : 32;
            MimePciCapture *grown = realloc(capture, sizeof(*capture) + room * sizeof(MimePciHostFunction));
            if (!grown) {
                free(capture);
                capture = nullptr;
                break;
            }
            capture = grown;
        }
        MimePciHostFunction *f = &capture->functions[capture->count];
        memset(f, 0, sizeof(*f));
        f->domain = (uint16_t)domain;
        f->bus = (uint8_t)bus;
        f->devfn = (uint8_t)devfn;
        f->parent = parent_of(e->d_name, domain);
        f->length = read_config(e->d_name, f->config);
        if (f->length < 64)
            continue;
        read_sizes(e->d_name, f->sizes);
        synthesize_host_caps(e->d_name, f);
        capture->count++;
    }
    if (dir)
        closedir(dir);
    if (!capture || !capture->count) {
        free(capture);
        mime_error("cannot read this machine's pci devices from " PCI_DEVICES ", so the machine does not start");
        return false;
    }
    capture->magic = MIME_PCI_MAGIC;
    qsort(capture->functions, capture->count, sizeof(MimePciHostFunction), by_address);
    *out = capture;
    *size = sizeof(*capture) + capture->count * sizeof(MimePciHostFunction);
    return true;
}
