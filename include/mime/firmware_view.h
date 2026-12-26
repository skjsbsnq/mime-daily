/* Private readers for the existing little-endian firmware snapshot. */
#ifndef MIME_FIRMWARE_VIEW_H
#define MIME_FIRMWARE_VIEW_H

#include <mime/abi.h>

#define MIME_FW_TABLES_MAX 64u
#define MIME_FW_TABLE_MAX 0x40000u
#define MIME_EDID_MAX 512u
#define MIME_EDID_BLOCK 128u

static inline bool mime_firmware_in_ram(const MimeBootInfo *boot)
{
    if (!boot || boot->ram_base != MIME_RAM_BASE || boot->ram_size > UINT64_MAX - boot->ram_base ||
        boot->firmware_phys < boot->ram_base || boot->firmware_phys % alignof(MimeFirmware) ||
        boot->firmware_size < sizeof(MimeFirmware) || boot->firmware_size > MIME_FIRMWARE_MAX)
        return false;
    uint64_t offset = boot->firmware_phys - boot->ram_base;
    return offset <= boot->ram_size && boot->firmware_size <= boot->ram_size - offset;
}

static inline bool mime_fw_span(uint32_t offset, uint32_t length, uint32_t floor, uint64_t size)
{
    return offset >= floor && offset <= size && length <= size - offset;
}

/* The caller has already bounded both half-open spans by MIME_FIRMWARE_MAX. */
static inline bool mime_fw_overlap(uint32_t a, uint32_t n, uint32_t b, uint32_t m)
{
    return n && m && a < b + m && b < a + n;
}

static inline bool mime_firmware_valid(const MimeFirmware *fw, uint64_t size)
{
    if (!fw || (uintptr_t)fw % alignof(MimeFirmware) || size < sizeof(*fw) || size > MIME_FIRMWARE_MAX ||
        fw->magic != MIME_FIRMWARE_MAGIC ||
        fw->count > MIME_FW_TABLES_MAX || fw->count > (size - sizeof(*fw)) / sizeof(MimeFirmwareTable))
        return false;
    /* Only the used directory belongs to the header, including in legacy snapshots. */
    uint32_t floor = (uint32_t)(sizeof(*fw) + fw->count * sizeof(MimeFirmwareTable));
    if (fw->smbios_length && (fw->smbios_length < sizeof(MimeFirmwareSmbios) ||
                              !mime_fw_span(fw->smbios_offset, fw->smbios_length, floor, size)))
        return false;
    if (fw->edid_length && !mime_fw_span(fw->edid_offset, fw->edid_length, floor, size))
        return false;
    if (mime_fw_overlap(fw->edid_offset, fw->edid_length, fw->smbios_offset, fw->smbios_length))
        return false;
    for (uint32_t i = 0; i < fw->count; i++) {
        const MimeFirmwareTable *t = &fw->tables[i];
        if (!t->length || t->length > MIME_FW_TABLE_MAX || !mime_fw_span(t->offset, t->length, floor, size) ||
            mime_fw_overlap(t->offset, t->length, fw->smbios_offset, fw->smbios_length) ||
            mime_fw_overlap(t->offset, t->length, fw->edid_offset, fw->edid_length))
            return false;
        for (uint32_t j = 0; j < i; j++)
            if (mime_fw_overlap(t->offset, t->length, fw->tables[j].offset, fw->tables[j].length))
                return false;
    }
    return true;
}

static inline bool mime_fw_checksum(const uint8_t *data, uint32_t length)
{
    uint8_t sum = 0;
    for (uint32_t i = 0; i < length; i++)
        sum += data[i];
    return sum == 0;
}

/* HDMI Forum EEODB must be the first data block of the first CTA extension.
 * Its extended tag and count must both precede the DTDs and checksum. */
static inline bool mime_edid_override(const uint8_t *cta)
{
    return cta[0] == 2 && cta[1] >= 3 && cta[2] >= 7 && cta[2] <= 127 &&
           cta[4] == 0xe2 && cta[5] == 0x78 && cta[6] != 0;
}

static inline uint32_t mime_edid_prefix(const uint8_t *raw, uint32_t length)
{
    static const uint8_t head[8] = {0, 255, 255, 255, 255, 255, 255, 0};
    if (!raw || length < MIME_EDID_BLOCK || __builtin_memcmp(raw, head, sizeof(head)) ||
        !mime_fw_checksum(raw, MIME_EDID_BLOCK))
        return 0;
    uint32_t blocks = 1, want = 1u + raw[126];
    while (blocks < want && blocks < MIME_EDID_MAX / MIME_EDID_BLOCK && blocks < length / MIME_EDID_BLOCK) {
        const uint8_t *ext = raw + blocks * MIME_EDID_BLOCK;
        if (!ext[0] || !mime_fw_checksum(ext, MIME_EDID_BLOCK))
            break;
        if (blocks == 1 && raw[126] == 1 && mime_edid_override(ext))
            want = 1u + ext[6];
        blocks++;
    }
    return blocks * MIME_EDID_BLOCK;
}

/* Normalize only a private copy. Adjust the checksum by the exact count
 * reduction, and only after verifying every block we will keep. */
static inline uint32_t mime_edid_normalize(uint8_t *raw, uint32_t length)
{
    uint32_t keep = mime_edid_prefix(raw, length);
    if (!keep)
        return 0;
    uint8_t extensions = (uint8_t)(keep / MIME_EDID_BLOCK - 1);
    uint8_t *cta = raw + MIME_EDID_BLOCK;
    if (extensions && raw[126] == 1 && mime_edid_override(cta) && cta[6] > extensions) {
        cta[127] += cta[6] - extensions;
        cta[6] = extensions;
    }
    if (raw[126] > extensions) {
        raw[127] += raw[126] - extensions;
        raw[126] = extensions;
    }
    return keep;
}

/* A malformed optional panel does not invalidate unrelated tables. The
 * envelope was checked before publication. A legacy base can name absent blocks. */
static inline uint32_t mime_firmware_edid_size(const MimeFirmware *fw)
{
    if (!fw || !fw->edid_length || fw->edid_length > MIME_EDID_MAX || fw->edid_length % MIME_EDID_BLOCK)
        return 0;
    return mime_edid_prefix((const uint8_t *)fw + fw->edid_offset, fw->edid_length);
}

#define MIME_MCFG_SIGNATURE 0x4746434du
#define MIME_PCI_ECAMS 32u

typedef struct MimeEcamRange {
    uint64_t base;       /* bus zero, even when first is nonzero */
    uint64_t start, end; /* mapped bytes, end exclusive */
    uint16_t segment;
    uint8_t first, last;
} MimeEcamRange;

#ifdef __x86_64__
static inline bool mime_ecam_available(const MimeBootInfo *boot, const MimeEcamRange *r,
                                       const MimeEcamRange *ranges, uint32_t count)
{
    if (boot->rom_phys != MIME_ROM_BASE || boot->rom_size > UINT64_MAX - MIME_ROM_BASE - (MIME_PAGE_SIZE - 1) ||
        boot->ram_base != MIME_RAM_BASE || boot->ram_size > UINT64_MAX - MIME_RAM_BASE)
        return false;
    uint64_t rom_end = MIME_ROM_BASE + ((boot->rom_size + MIME_PAGE_SIZE - 1) & ~(MIME_PAGE_SIZE - 1));
    /* The first reservation includes low memory, the second includes the local
     * APIC. The file mapping window extends to the physical address ceiling. */
    if (r->start < rom_end || (r->start < 0x100000000ull && r->end > 0xfec00000ull) ||
        (r->start < MIME_RAM_BASE + boot->ram_size && r->end > MIME_RAM_BASE) || r->end > MIME_WINDOW_BASE)
        return false;
    for (uint32_t i = 0; i < count; i++) {
        const MimeEcamRange *p = &ranges[i];
        if ((r->start < p->end && p->start < r->end) ||
            (r->segment == p->segment && r->first <= p->last && p->first <= r->last))
            return false;
    }
    return true;
}

/* Both walkers append in directory order. Descriptor padding is not ACPI data.
 * All multi-byte MCFG fields can be unaligned. */
static inline uint32_t mime_mcfg_append(const MimeBootInfo *boot, uint32_t signature, const uint8_t *table,
                                        uint32_t size, MimeEcamRange *ranges, uint32_t count)
{
    if (!table || signature != MIME_MCFG_SIGNATURE || size < 44 || __builtin_memcmp(table, "MCFG", 4))
        return count;
    uint32_t length;
    __builtin_memcpy(&length, table + 4, sizeof(length));
    if (length < 44 || length > size || (length - 44) % 16 || !mime_fw_checksum(table, length))
        return count;
    for (uint32_t at = 44; at < length && count < MIME_PCI_ECAMS; at += 16) {
        const uint8_t *entry = table + at;
        MimeEcamRange r = {.first = entry[10], .last = entry[11]};
        __builtin_memcpy(&r.base, entry, sizeof(r.base));
        __builtin_memcpy(&r.segment, entry + 8, sizeof(r.segment));
        uint64_t limit = ((uint64_t)r.last + 1) << 20;
        if (r.first > r.last || (r.base & 0xfffff) || r.base > UINT64_MAX - limit)
            continue;
        r.start = r.base + ((uint64_t)r.first << 20);
        r.end = r.base + limit;
        if (mime_ecam_available(boot, &r, ranges, count))
            ranges[count++] = r;
    }
    return count;
}
#endif

#endif
