#include "firmware.h"
#include "identity.h"
#include "mime_host.h"

#include <mime/firmware_view.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FIRMWARE_DMI_MAX 0x8000

static bool firmware_path(const MimePaths *paths, char *out, size_t size)
{
    mime_path_join(out, size, paths->state, "firmware.bin");
    return out[0] != 0;
}

static uint8_t *firmware_alloc(void)
{
    uint8_t *blob = aligned_alloc(0x1000, MIME_FIRMWARE_MAX);
    if (blob)
        memset(blob, 0, MIME_FIRMWARE_MAX);
    return blob;
}

/* sysfs can return several short reads. Snapshot files additionally require
 * an exact byte count and EOF at the size reported by fstat. */
static ssize_t read_bytes(int fd, uint8_t *out, size_t cap)
{
    size_t total = 0;
    while (total < cap) {
        ssize_t n = read(fd, out + total, cap - total);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return n < 0 && !total ? -1 : (ssize_t)total;
        total += (size_t)n;
    }
    return (ssize_t)total;
}

#ifdef __linux__

#include <dirent.h>

static bool read_path(const char *path, uint8_t *out, size_t cap, size_t *length)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    ssize_t total = read_bytes(fd, out, cap);
    close(fd);
    if (total <= 0)
        return false;
    *length = (size_t)total;
    return true;
}

/* the smbios entry point carries the version windows puts in the provider's header; the dmi table follows it. */
static void take_smbios(MimeFirmware *f, uint8_t *blob, size_t cap, size_t *at)
{
    uint8_t point[0x20];
    size_t point_length = 0;
    if (!read_path("/sys/firmware/dmi/tables/smbios_entry_point", point, sizeof(point), &point_length) ||
        point_length < 0x18)
        return;
    size_t length = 0;
    if (*at + sizeof(MimeFirmwareSmbios) >= cap)
        return;
    uint8_t *header = blob + *at;
    if (!read_path("/sys/firmware/dmi/tables/DMI", header + sizeof(MimeFirmwareSmbios),
                   MIME_MIN(cap - *at - sizeof(MimeFirmwareSmbios), FIRMWARE_DMI_MAX), &length))
        return;
    /* the 64-bit entry point has its length where the 32-bit one has the major version. */
    bool sm3 = memcmp(point, "_SM3_", 5) == 0;
    header[1] = point[sm3 ? 7 : 6];
    header[2] = point[sm3 ? 8 : 7];
    memcpy(header + 4, &(uint32_t){(uint32_t)length}, sizeof(uint32_t));
    f->smbios_offset = (uint32_t)*at;
    f->smbios_length = (uint32_t)(sizeof(MimeFirmwareSmbios) + length);
    *at += f->smbios_length;
}

/* the edid of a panel of this machine, which names the monitor of the guest as the host's. */
static void take_edid(MimeFirmware *f, uint8_t *blob, size_t cap, size_t *at)
{
    if (*at > cap || cap - *at < MIME_EDID_BLOCK)
        return;
    DIR *dir = opendir("/sys/class/drm");
    if (!dir)
        return;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (strncmp(entry->d_name, "card", 4) != 0 || !strchr(entry->d_name, '-'))
            continue;
        char path[320];
        snprintf(path, sizeof(path), "/sys/class/drm/%s/edid", entry->d_name);
        uint8_t raw[MIME_EDID_MAX] = {};
        size_t room = MIME_MIN(cap - *at, sizeof(raw)), length = 0;
        if (!read_path(path, raw, room - room % MIME_EDID_BLOCK, &length))
            continue;
        uint32_t keep = mime_edid_normalize(raw, (uint32_t)length);
        if (!keep)
            continue;
        memcpy(blob + *at, raw, keep);
        f->edid_offset = (uint32_t)*at;
        f->edid_length = keep;
        *at += keep;
        break;
    }
    closedir(dir);
}

/* the kernel numbers the tables that share a signature, SSDT1 to SSDT10 here: by signature, then by number. */
static int table_order(const void *a, const void *b)
{
    const char *x = a, *y = b;
    int order = strncmp(x, y, 4);
    return order ? order : atoi(x + 4) - atoi(y + 4);
}

static void take_acpi(MimeFirmware *f, uint8_t *blob, size_t cap, size_t *at, size_t tables_at)
{
    MimeFirmwareTable *tables = (MimeFirmwareTable *)(blob + tables_at);
    DIR *dir = opendir("/sys/firmware/acpi/tables");
    if (!dir)
        return;
    char names[MIME_FW_TABLES_MAX][8];
    uint32_t count = 0;
    struct dirent *entry;
    while (count < MIME_FW_TABLES_MAX && (entry = readdir(dir))) {
        size_t n = strlen(entry->d_name);
        if (n < 4 || n > 6 || strspn(entry->d_name + 4, "0123456789") != n - 4)
            continue;
        strcpy(names[count++], entry->d_name);
    }
    closedir(dir);
    qsort(names, count, sizeof(names[0]), table_order);
    for (uint32_t i = 0; i < count; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/sys/firmware/acpi/tables/%s", names[i]);
        size_t length = 0;
        if (*at + 4 >= cap || *at + MIME_FW_TABLE_MAX > cap)
            break;
        if (!read_path(path, blob + *at, MIME_MIN(cap - *at, MIME_FW_TABLE_MAX), &length))
            continue;
        memcpy(&tables[f->count].signature, names[i], sizeof(uint32_t));
        tables[f->count].offset = (uint32_t)*at;
        tables[f->count].length = (uint32_t)length;
        f->count++;
        *at += length;
    }
}


bool mime_firmware_build(MimeFirmware **out, size_t *size)
{
    uint8_t *blob = firmware_alloc();
    if (!blob) {
        mime_error("cannot reserve memory for this machine's firmware");
        return false;
    }
    MimeFirmware *f = (MimeFirmware *)blob;
    f->magic = MIME_FIRMWARE_MAGIC;
    /* the table array is walked before its count is known, so it sits at the front. */
    size_t tables_at = sizeof(MimeFirmware);
    size_t at = tables_at + MIME_FW_TABLES_MAX * sizeof(MimeFirmwareTable);
    take_acpi(f, blob, MIME_FIRMWARE_MAX, &at, tables_at);
    take_smbios(f, blob, MIME_FIRMWARE_MAX, &at);
    take_edid(f, blob, MIME_FIRMWARE_MAX, &at);
    /* the guest has no tables but this machine's, so there is no machine without them. a panel may have no edid. */
    const char *missing = !f->count           ? "acpi tables from /sys/firmware/acpi/tables"
                          : !f->smbios_length ? "smbios from /sys/firmware/dmi/tables"
                                              : nullptr;
    if (missing) {
        free(blob);
        mime_error("cannot read this machine's %s, so the machine does not start", missing);
        return false;
    }
    *out = f;
    *size = at;
    return true;
}

#else

bool mime_firmware_build(MimeFirmware **out, size_t *size)
{
    (void)out;
    (void)size;
    return false;
}

#endif

static bool meta_path(const MimePaths *paths, char *out, size_t size)
{
    mime_path_join(out, size, paths->state, "hw-capture.ini");
    return out[0] != 0;
}

static bool pci_blob_path(const MimePaths *paths, char *out, size_t size)
{
    mime_path_join(out, size, paths->state, "pci.bin");
    return out[0] != 0;
}

bool mime_firmware_require_strict(void)
{
    const char *v = getenv("MIME_REQUIRE_HW_CAPTURE");
    return v && (strcmp(v, "1") == 0 || strcmp(v, "true") == 0 || strcmp(v, "yes") == 0);
}

static void current_fingerprint(char *out, size_t size)
{
    const MimeHardwareProfile *hw = mime_hardware_profile();
    snprintf(out, size, "vendor=%s\nproduct=%s\nbios_vendor=%s\nbios_version=%s\nbios_date=%s\ncpu=%s\n",
             hw && hw->manufacturer ? hw->manufacturer : "", hw && hw->product ? hw->product : "",
             hw && hw->bios_vendor ? hw->bios_vendor : "", hw && hw->bios_version ? hw->bios_version : "",
             hw && hw->bios_date ? hw->bios_date : "", hw && hw->cpu_name ? hw->cpu_name : "");
}

bool mime_firmware_save_meta(const MimePaths *paths)
{
    char path[MIME_PATH_MAX], text[512];
    if (!meta_path(paths, path, sizeof(path)))
        return false;
    current_fingerprint(text, sizeof(text));
    size_t len = strlen(text);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    bool ok = fd >= 0 && write(fd, text, len) == (ssize_t)len;
    if (fd >= 0)
        close(fd);
    if (!ok)
        unlink(path);
    return ok;
}

/* true when hw-capture.ini is absent (legacy single-run file) or matches the current host DMI fingerprint. */
static bool meta_matches_or_absent(const MimePaths *paths, bool require_meta)
{
    char path[MIME_PATH_MAX], expected[512], actual[512];
    if (!meta_path(paths, path, sizeof(path)))
        return !require_meta;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return !require_meta;
    ssize_t got = read(fd, actual, sizeof(actual) - 1);
    close(fd);
    if (got <= 0)
        return false;
    actual[got] = 0;
    current_fingerprint(expected, sizeof(expected));
    return strcmp(actual, expected) == 0;
}

bool mime_firmware_snapshot_valid(const MimePaths *paths)
{
    char fw[MIME_PATH_MAX], pci[MIME_PATH_MAX];
    if (!firmware_path(paths, fw, sizeof(fw)) || !pci_blob_path(paths, pci, sizeof(pci)))
        return false;
    if (access(fw, R_OK) != 0 || access(pci, R_OK) != 0)
        return false;
    return meta_matches_or_absent(paths, false);
}

/* the firmware mime up read as root, handed to the machine, which runs as the user. */
bool mime_firmware_load(const MimePaths *paths, MimeFirmware **out, size_t *size)
{
    if (!meta_matches_or_absent(paths, false)) {
        mime_warn("firmware: ignoring stale hw snapshot from a different host or BIOS version");
        return false;
    }
    char path[MIME_PATH_MAX];
    int fd = firmware_path(paths, path, sizeof(path)) ? open(path, O_RDONLY | O_CLOEXEC) : -1;
    if (fd < 0)
        return false;
    struct stat st;
    if (fstat(fd, &st) || st.st_size < (off_t)sizeof(MimeFirmware) || (uint64_t)st.st_size > MIME_FIRMWARE_MAX) {
        close(fd);
        return false;
    }
    size_t length = (size_t)st.st_size;
    uint8_t *blob = firmware_alloc(), extra;
    bool complete = blob && read_bytes(fd, blob, length) == (ssize_t)length && read_bytes(fd, &extra, 1) == 0;
    close(fd);
    if (complete && mime_firmware_valid((const MimeFirmware *)blob, length)) {
        *out = (MimeFirmware *)blob;
        *size = length;
        return true;
    }
    free(blob);
    return false;
}

bool mime_firmware_save(const MimePaths *paths, const MimeFirmware *firmware, size_t size)
{
    char path[MIME_PATH_MAX];
    int fd = firmware_path(paths, path, sizeof(path)) ? open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600) : -1;
    bool saved = fd >= 0 && write(fd, firmware, size) == (ssize_t)size;
    if (fd >= 0)
        close(fd);
    if (!saved) {
        mime_error("cannot write this machine's firmware to %s", path);
        unlink(path);
    }
    return saved;
}
