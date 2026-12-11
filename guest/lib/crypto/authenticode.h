#ifndef MIME_CRYPTO_AUTHENTICODE_H
#define MIME_CRYPTO_AUTHENTICODE_H
#include <stdint.h>

/* PE Authenticode spans for a file with contiguous, nonoverlapping raw
 * sections. Headers and the overlay before the certificates are included. */
typedef struct {
    uint32_t begin, end;
} MimePeHashSpan;

static inline bool mime_pe_hash_spans(uint32_t checksum, uint32_t directory, uint32_t certificates,
                                      MimePeHashSpan out[3])
{
    if (checksum > directory || directory - checksum < 4 ||
        directory > certificates || certificates - directory < 8)
        return false;
    out[0] = (MimePeHashSpan){0, checksum};
    out[1] = (MimePeHashSpan){checksum + 4, directory};
    out[2] = (MimePeHashSpan){directory + 8, certificates};
    return true;
}

static inline uint32_t mime_pe_read_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* This is the section ordering used by WinTrust's subject reader. The
 * caller has already bounded the section table against SizeOfHeaders. */
static inline bool mime_pe_contiguous_sections(const uint8_t *table, uint32_t count,
                                              uint32_t headers, uint32_t certificates)
{
    MimePeHashSpan sorted[96];
    if (!count || count > 96 || headers > certificates)
        return false;
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *section = table + i * 40;
        uint32_t size = mime_pe_read_u32(section + 16), offset = mime_pe_read_u32(section + 20);
        if (!size)
            continue;
        if (offset < headers || offset > certificates || size > certificates - offset)
            return false;
        uint32_t at = n++;
        while (at && sorted[at - 1].begin > offset) {
            sorted[at] = sorted[at - 1];
            at--;
        }
        sorted[at] = (MimePeHashSpan){offset, offset + size};
    }
    uint32_t end = headers;
    for (uint32_t i = 0; i < n; i++) {
        if (sorted[i].begin != end)
            return false;
        end = sorted[i].end;
    }
    return true;
}
#endif
