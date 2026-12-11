#include "compress.h"

/* Public kernel compression APIs for LZNT1, XPRESS and XPRESS Huffman. */
#define FORMAT_LZNT1 2
#define FORMAT_LAST 4

typedef struct {
    RTLP_COMPRESS Compress;
    RTLP_DECOMPRESS Decompress;
    ULONG Workspace[2][2];
} FORMAT;

static const FORMAT formats[FORMAT_LAST + 1] = {
    [2] = {RtlpCompressLznt1, RtlpDecompressLznt1, {{65568, 4096}, {32, 4096}}},
    [3] = {RtlpCompressXpress, RtlpDecompressXpress, {{61223, 0}, {393223, 0}}},
    [4] = {RtlpCompressXpressHuff, RtlpDecompressXpressHuff, {{166495, 5161}, {1415999, 5161}}},
};

static NTSTATUS format_of(USHORT format_and_engine, const FORMAT **format)
{
    UCHAR f = (UCHAR)format_and_engine;
    if (f < FORMAT_LZNT1)
        return STATUS_INVALID_PARAMETER;
    if (f > FORMAT_LAST)
        return STATUS_UNSUPPORTED_COMPRESSION_;
    *format = &formats[f];
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI RtlGetCompressionWorkSpaceSize(USHORT format_and_engine, PULONG buffer_size, PULONG fragment_size)
{
    const FORMAT *format;
    NTSTATUS status = format_of(format_and_engine, &format);
    if (!NT_SUCCESS(status))
        return status;
    USHORT engine = format_and_engine & 0xFF00;
    if (engine && engine != COMPRESSION_ENGINE_MAXIMUM_)
        return STATUS_NOT_SUPPORTED;
    if (!buffer_size || !fragment_size)
        return STATUS_INVALID_PARAMETER;
    *buffer_size = format->Workspace[engine != 0][0];
    *fragment_size = format->Workspace[engine != 0][1];
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI RtlCompressBuffer(USHORT format_and_engine, PUCHAR in, ULONG in_size, PUCHAR out, ULONG out_size,
                                 ULONG chunk_size, PULONG final, PVOID workspace)
{
    const FORMAT *format;
    NTSTATUS status = format_of(format_and_engine, &format);
    if (!NT_SUCCESS(status))
        return status;
    if (!workspace || !final || !in || !out)
        return STATUS_INVALID_PARAMETER;
    return format->Compress(format_and_engine & 0xFF00, in, in_size, out, out_size, final, workspace);
}

NTSTATUS NTAPI RtlDecompressBufferEx2(USHORT format_and_engine, PUCHAR out, ULONG out_size, PUCHAR in, ULONG in_size,
                                      ULONG chunk_size, PULONG final, PVOID workspace)
{
    const FORMAT *format;
    NTSTATUS status = format_of(format_and_engine, &format);
    if (!NT_SUCCESS(status))
        return status;
    if (!final || !in || !out)
        return STATUS_INVALID_PARAMETER;
    return format->Decompress(out, out_size, in, in_size, final, workspace);
}

NTSTATUS NTAPI RtlDecompressBufferEx(USHORT format_and_engine, PUCHAR out, ULONG out_size, PUCHAR in, ULONG in_size,
                                     PULONG final, PVOID workspace)
{
    return RtlDecompressBufferEx2(format_and_engine, out, out_size, in, in_size, 0, final, workspace);
}

NTSTATUS NTAPI RtlDecompressBuffer(USHORT format_and_engine, PUCHAR out, ULONG out_size, PUCHAR in, ULONG in_size,
                                   PULONG final)
{
    return RtlDecompressBufferEx2(format_and_engine, out, out_size, in, in_size, 0, final, nullptr);
}

/* lznt1: chunks of 4096 bytes, each behind a header of its size, its signature 3 and whether it is compressed. */
#define LZNT1_CHUNK 4096
#define LZNT1_STORED_HEADER 0x3FFF
#define LZNT1_HASH_SIZE 4096

static USHORT read16(const UCHAR *p)
{
    return (USHORT)(p[0] | p[1] << 8);
}

static void write16(UCHAR *p, USHORT v)
{
    p[0] = (UCHAR)v;
    p[1] = (UCHAR)(v >> 8);
}

/* the bits of a copy token given to the displacement at a position in the chunk: 4 at first, up to 12. */
static ULONG lznt1_displacement_bits(ULONG position)
{
    ULONG bits = 4;
    while ((1u << bits) < position)
        bits++;
    return bits;
}

static ULONG lznt1_hash(const UCHAR *p)
{
    return ((p[0] << 8) ^ (p[1] << 4) ^ p[2]) & (LZNT1_HASH_SIZE - 1);
}

/* the longest earlier match within the reach of the position; the standard engine follows hash chains. */
static ULONG lznt1_match(const UCHAR *chunk, ULONG position, ULONG size, USHORT *head, USHORT *prev, ULONG *offset)
{
    ULONG bits = lznt1_displacement_bits(position);
    ULONG reach = 1u << bits, longest_allowed = (1u << (16 - bits)) + 2;
    ULONG left = size - position, limit = left < longest_allowed ? left : longest_allowed;
    ULONG best = 0;
    if (limit < 3)
        return 0;
    const UCHAR *here = chunk + position;
    if (head) {
        ULONG candidate = head[lznt1_hash(here)];
        for (int depth = 0; candidate && depth < 16; depth++) {
            ULONG at = candidate - 1;
            if (position - at > reach)
                break;
            ULONG n = 0;
            while (n < limit && chunk[at + n] == here[n])
                n++;
            if (n > best) {
                best = n;
                *offset = position - at;
                if (n == limit)
                    break;
            }
            candidate = prev[at];
        }
    } else {
        ULONG first = position > reach ? position - reach : 0;
        for (ULONG at = position; at-- > first;) {
            ULONG n = 0;
            while (n < limit && chunk[at + n] == here[n])
                n++;
            if (n > best) {
                best = n;
                *offset = position - at;
                if (n == limit)
                    break;
            }
        }
    }
    return best >= 3 ? best : 0;
}

static void lznt1_insert(const UCHAR *chunk, ULONG position, ULONG size, USHORT *head, USHORT *prev)
{
    if (!head || position + 3 > size)
        return;
    ULONG h = lznt1_hash(chunk + position);
    prev[position] = head[h];
    head[h] = (USHORT)(position + 1);
}

/* one chunk: compressed if that fits in fewer bytes than storing it, stored otherwise. */
static NTSTATUS lznt1_compress_chunk(const UCHAR *chunk, ULONG size, UCHAR *out, UCHAR *out_end, ULONG *written,
                                     USHORT *head, USHORT *prev)
{
    BOOLEAN zeros = TRUE;
    for (ULONG i = 0; i < size && zeros; i++)
        zeros = !chunk[i];
    if (head)
        memset(head, 0, LZNT1_HASH_SIZE * sizeof(USHORT));
    if (out_end - out < 2)
        return STATUS_BUFFER_TOO_SMALL;
    UCHAR *limit = out_end - out > LZNT1_CHUNK + 1 ? out + LZNT1_CHUNK + 1 : out_end;
    UCHAR *p = out + 2;
    ULONG position = 0;
    BOOLEAN fits = TRUE;
    while (position < size && fits) {
        if (p >= limit) {
            fits = FALSE;
            break;
        }
        UCHAR *flags = p++;
        *flags = 0;
        for (int bit = 0; bit < 8 && position < size; bit++) {
            ULONG offset = 0, length = lznt1_match(chunk, position, size, head, prev, &offset);
            if (length) {
                if (limit - p < 2) {
                    fits = FALSE;
                    break;
                }
                ULONG bits = lznt1_displacement_bits(position);
                write16(p, (USHORT)((offset - 1) << (16 - bits) | (length - 3)));
                p += 2;
                *flags |= (UCHAR)(1 << bit);
                for (ULONG i = 0; i < length; i++)
                    lznt1_insert(chunk, position + i, size, head, prev);
                position += length;
            } else {
                if (p == limit) {
                    fits = FALSE;
                    break;
                }
                *p++ = chunk[position];
                lznt1_insert(chunk, position, size, head, prev);
                position++;
            }
        }
    }
    if (fits) {
        ULONG total = (ULONG)(p - out);
        write16(out, (USHORT)(0xB000 | (total - 3)));
        *written = total;
    } else {
        if ((SIZE_T)(out_end - out) < size + 2)
            return STATUS_BUFFER_TOO_SMALL;
        write16(out, (USHORT)(0x3000 | (size + 2 - 3)));
        memmove(out + 2, chunk, size);
        *written = size + 2;
    }
    return zeros ? STATUS_BUFFER_ALL_ZEROS_ : STATUS_SUCCESS;
}

/* the terminating zero header is written when there is room for it and not counted. */
NTSTATUS RtlpCompressLznt1(USHORT engine, const UCHAR *in, ULONG in_size, UCHAR *out, ULONG out_size, ULONG *final,
                           PVOID workspace)
{
    USHORT *head = nullptr, *prev = nullptr;
    if (!engine) {
        head = workspace;
        prev = head + LZNT1_HASH_SIZE;
    } else if (engine != COMPRESSION_ENGINE_MAXIMUM_) {
        return STATUS_NOT_SUPPORTED;
    }
    UCHAR *p = out, *end = out + out_size;
    BOOLEAN zeros = TRUE;
    for (SIZE_T at = 0; at < in_size; at += LZNT1_CHUNK) {
        ULONG size = in_size - at < LZNT1_CHUNK ? in_size - at : LZNT1_CHUNK, written = 0;
        NTSTATUS status = lznt1_compress_chunk(in + at, size, p, end, &written, head, prev);
        if (!NT_SUCCESS(status))
            return status;
        zeros = zeros && status == STATUS_BUFFER_ALL_ZEROS_;
        p += written;
    }
    if (end - p >= 2)
        write16(p, 0);
    *final = (ULONG)(p - out);
    return zeros ? STATUS_BUFFER_ALL_ZEROS_ : STATUS_SUCCESS;
}

/* one compressed chunk into the output from its start; it stops at the end of the output, a copy across it fails. */
static NTSTATUS lznt1_decompress_chunk(UCHAR *out, UCHAR *out_end, const UCHAR *in, const UCHAR *in_end,
                                       ULONG *produced)
{
    UCHAR *p = out;
    while (in < in_end) {
        UCHAR flags = *in++;
        for (int bit = 0; bit < 8 && in < in_end; bit++, flags >>= 1) {
            if (p == out_end)
                return STATUS_BAD_COMPRESSION_BUFFER_;
            if (!(flags & 1)) {
                *p++ = *in++;
                continue;
            }
            if (in_end - in < 2)
                return STATUS_BAD_COMPRESSION_BUFFER_;
            ULONG token = read16(in), position = (ULONG)(p - out);
            in += 2;
            ULONG bits = lznt1_displacement_bits(position);
            ULONG displacement = (token >> (16 - bits)) + 1, length = (token & ((1u << (16 - bits)) - 1)) + 3;
            if (displacement > position || length > (ULONG)(out_end - p))
                return STATUS_BAD_COMPRESSION_BUFFER_;
            for (ULONG i = 0; i < length; i++, p++)
                *p = p[-(LONG_PTR)displacement];
        }
    }
    *produced = (ULONG)(p - out);
    return STATUS_SUCCESS;
}

/*
 * a chunk that comes out short of 4096 bytes is followed by zeros when another chunk comes after it. a chunk that
 * fails leaves the size of the one before it as the final size.
 */
NTSTATUS RtlpDecompressLznt1(UCHAR *out, ULONG out_size, const UCHAR *in, ULONG in_size, ULONG *final,
                             PVOID workspace)
{
    UCHAR *p = out, *end = out + out_size;
    const UCHAR *in_end = in + in_size;
    if (in_size < 2)
        return STATUS_BAD_COMPRESSION_BUFFER_;
    USHORT header = read16(in);
    ULONG produced = 0;
    *final = 0;
    if (!header)
        return STATUS_SUCCESS;
    for (;;) {
        if ((header & 0x7000) != 0x3000)
            return STATUS_BAD_COMPRESSION_BUFFER_;
        ULONG total = (header & 0xFFF) + 3;
        if (total > (ULONG)(in_end - in))
            return STATUS_BAD_COMPRESSION_BUFFER_;
        if (!(header & 0x8000)) {
            produced = total - 2;
            if (produced > (ULONG)(end - p))
                produced = (ULONG)(end - p);
            memmove(p, in + 2, produced);
        } else {
            UCHAR *chunk_end = end - p > LZNT1_CHUNK ? p + LZNT1_CHUNK : end;
            NTSTATUS status = lznt1_decompress_chunk(p, chunk_end, in + 2, in + total, &produced);
            if (!NT_SUCCESS(status)) {
                *final = (ULONG)(p - out);
                return status;
            }
        }
        in += total;
        p += produced;
        if (in_end - in == 1)
            return STATUS_BAD_COMPRESSION_BUFFER_;
        if (p == end || in == in_end || !(header = read16(in)))
            break;
        if (produced < LZNT1_CHUNK) {
            ULONG pad = LZNT1_CHUNK - produced;
            if (pad > (ULONG)(end - p))
                pad = (ULONG)(end - p);
            memset(p, 0, pad);
            p += pad;
            if (p == end)
                break;
        }
    }
    *final = (ULONG)(p - out);
    return STATUS_SUCCESS;
}
