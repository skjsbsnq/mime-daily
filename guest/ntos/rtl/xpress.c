#include "compress.h"

/*
 * the two xpress formats of [MS-XCA]. plain xpress: 32 bit flag words, a clear bit a literal byte, a set bit a 16 bit
 * copy token of a 13 bit offset and 3 bit length, longer lengths in a nibble, a byte, then 16 or 32 bits. xpress
 * huffman: blocks of 64 KB of output, each a table of 512 code lengths and a stream of 16 bit words read high bit
 * first, the length bytes of copies between the words.
 */
#define XPRESS_WINDOW 8192
#define XPRESS_HASH_BITS 12
#define HUFF_BLOCK 65536
#define HUFF_SYMBOLS 512
#define HUFF_MAX_BITS 15
#define HUFF_FAST_BITS 10
#define HUFF_HASH_BITS 12

static ULONG read32(const UCHAR *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (ULONG)p[3] << 24;
}

static void write32(UCHAR *p, ULONG v)
{
    p[0] = (UCHAR)v;
    p[1] = (UCHAR)(v >> 8);
    p[2] = (UCHAR)(v >> 16);
    p[3] = (UCHAR)(v >> 24);
}

static ULONG hash3(const UCHAR *p, ULONG bits)
{
    return ((p[0] | p[1] << 8 | p[2] << 16) * 2654435761u) >> (32 - bits);
}

/*
 * the match finder of both formats: the last position of each hash, and for each position the distance back to the
 * one before it with the same hash, a window and a chain depth per engine.
 */
typedef struct {
    ULONG *Head;
    USHORT *Prev;
    ULONG PrevMask;
    ULONG HashBits;
    ULONG Window;
    ULONG Depth;
    ULONG Base;
} MATCHER;

static void matcher_reset(MATCHER *m, ULONG base)
{
    memset(m->Head, 0, sizeof(ULONG) << m->HashBits);
    m->Base = base;
}

static void matcher_insert(MATCHER *m, const UCHAR *in, ULONG position, ULONG end)
{
    if (end - position < 3)
        return;
    ULONG h = hash3(in + position, m->HashBits), last = m->Head[h];
    m->Prev[position & m->PrevMask] = last && position + 1 - last <= m->Window ? (USHORT)(position + 1 - last) : 0;
    m->Head[h] = position + 1;
}

static ULONG matcher_find(MATCHER *m, const UCHAR *in, ULONG position, ULONG end, ULONG longest, ULONG *offset)
{
    ULONG limit = end - position < longest ? end - position : longest, best = 0;
    if (limit < 3)
        return 0;
    const UCHAR *here = in + position;
    ULONG candidate = m->Head[hash3(here, m->HashBits)];
    for (ULONG depth = 0; candidate && depth < m->Depth; depth++) {
        ULONG at = candidate - 1;
        if (at < m->Base || position - at > m->Window || at >= position)
            break;
        if (in[at + best] == here[best]) {
            ULONG n = 0;
            while (n < limit && in[at + n] == here[n])
                n++;
            if (n > best) {
                best = n;
                *offset = position - at;
                if (n == limit)
                    break;
            }
        }
        ULONG back = m->Prev[at & m->PrevMask];
        candidate = back ? candidate - back : 0;
    }
    return best >= 3 ? best : 0;
}

NTSTATUS RtlpCompressXpress(USHORT engine, const UCHAR *in, ULONG in_size, UCHAR *out, ULONG out_size, ULONG *final,
                            PVOID workspace)
{
    if (engine && engine != COMPRESSION_ENGINE_MAXIMUM_)
        return STATUS_NOT_SUPPORTED;
    MATCHER m = {.Head = workspace, .PrevMask = XPRESS_WINDOW - 1, .HashBits = XPRESS_HASH_BITS,
                 .Window = XPRESS_WINDOW, .Depth = engine ? 256 : 8};
    m.Prev = (USHORT *)(m.Head + (1u << XPRESS_HASH_BITS));
    matcher_reset(&m, 0);
    if (out_size < 64 || in_size < 8)
        return STATUS_BUFFER_TOO_SMALL;
    UCHAR *p = out, *end = out + out_size, *flags_at = p, *nibble = nullptr;
    ULONG flags = 0, count = 0;
    p += 4;
    for (ULONG position = 0; position < in_size;) {
        if (count == 32) {
            write32(flags_at, flags);
            if (end - p < 4)
                return STATUS_BUFFER_TOO_SMALL;
            flags_at = p;
            p += 4;
            count = 0;
            flags = 0;
        }
        ULONG offset = 0, length = matcher_find(&m, in, position, in_size, ~0u, &offset);
        count++;
        if (!length) {
            if (p >= end)
                return STATUS_BUFFER_TOO_SMALL;
            *p++ = in[position];
            flags <<= 1;
            matcher_insert(&m, in, position++, in_size);
            continue;
        }
        flags = flags << 1 | 1;
        ULONG extra = length - 3;
        if (end - p < 2)
            return STATUS_BUFFER_TOO_SMALL;
        p[0] = (UCHAR)((offset - 1) << 3 | (extra < 7 ? extra : 7));
        p[1] = (UCHAR)((offset - 1) >> 5);
        p += 2;
        if (extra >= 7) {
            ULONG rest = extra - 7;
            if (nibble) {
                *nibble |= (UCHAR)((rest < 15 ? rest : 15) << 4);
                nibble = nullptr;
            } else {
                if (p >= end)
                    return STATUS_BUFFER_TOO_SMALL;
                nibble = p;
                *p++ = (UCHAR)(rest < 15 ? rest : 15);
            }
            if (rest >= 15) {
                rest -= 15;
                if (p >= end)
                    return STATUS_BUFFER_TOO_SMALL;
                if (rest < 255) {
                    *p++ = (UCHAR)rest;
                } else {
                    *p++ = 255;
                    if (extra < 0x10000) {
                        if (end - p < 2)
                            return STATUS_BUFFER_TOO_SMALL;
                        p[0] = (UCHAR)extra;
                        p[1] = (UCHAR)(extra >> 8);
                        p += 2;
                    } else {
                        if (end - p < 6)
                            return STATUS_BUFFER_TOO_SMALL;
                        p[0] = p[1] = 0;
                        write32(p + 2, extra);
                        p += 6;
                    }
                }
            }
        }
        for (ULONG i = 0; i < length; i++)
            matcher_insert(&m, in, position + i, in_size);
        position += length;
    }
    /* the bits left over say copy, and a copy with no input left ends the data. */
    if (count == 32) {
        write32(flags_at, flags);
        if (end - p < 4)
            return STATUS_BUFFER_TOO_SMALL;
        flags_at = p;
        p += 4;
        count = 0;
    }
    if (p >= end)
        return STATUS_BUFFER_TOO_SMALL;
    write32(flags_at, count ? flags << (32 - count) | ((1u << (32 - count)) - 1) : 0xFFFFFFFF);
    /* windows never answers fewer than 8 bytes. */
    while (p - out < 8)
        *p++ = 0;
    *final = (ULONG)(p - out);
    return STATUS_SUCCESS;
}

NTSTATUS RtlpDecompressXpress(UCHAR *out, ULONG out_size, const UCHAR *in, ULONG in_size, ULONG *final,
                              PVOID workspace)
{
    if (in_size < 5)
        return STATUS_BAD_COMPRESSION_BUFFER_;
    const UCHAR *in_end = in + in_size, *nibble = nullptr;
    UCHAR *p = out, *end = out + out_size;
    ULONG flags = 0, count = 0;
    for (;;) {
        if (!count) {
            if (in_end - in < 4)
                return STATUS_BAD_COMPRESSION_BUFFER_;
            flags = read32(in);
            in += 4;
            count = 32;
        }
        BOOLEAN copy = flags >> 31;
        flags <<= 1;
        count--;
        if (!copy) {
            if (in >= in_end || p >= end)
                return STATUS_BAD_COMPRESSION_BUFFER_;
            *p++ = *in++;
            continue;
        }
        if (in == in_end)
            break;
        if (in_end - in < 2) {
            if (p < end)
                return STATUS_BAD_COMPRESSION_BUFFER_;
            break;
        }
        ULONG token = in[0] | in[1] << 8;
        in += 2;
        ULONG offset = (token >> 3) + 1, length = token & 7;
        if (length == 7) {
            if (nibble) {
                length = *nibble >> 4;
                nibble = nullptr;
            } else {
                if (in >= in_end)
                    return STATUS_BAD_COMPRESSION_BUFFER_;
                nibble = in++;
                length = *nibble & 15;
            }
            if (length == 15) {
                if (in >= in_end)
                    return STATUS_BAD_COMPRESSION_BUFFER_;
                length = *in++;
                if (length == 255) {
                    if (in_end - in < 2)
                        return STATUS_BAD_COMPRESSION_BUFFER_;
                    length = in[0] | in[1] << 8;
                    in += 2;
                    if (!length) {
                        if (in_end - in < 4)
                            return STATUS_BAD_COMPRESSION_BUFFER_;
                        length = read32(in);
                        in += 4;
                    }
                    if (length < 22 || length + 3 < length)
                        return STATUS_BAD_COMPRESSION_BUFFER_;
                    length -= 22;
                }
                length += 15;
            }
            length += 7;
        }
        length += 3;
        if ((ULONG)(p - out) < offset || length > (ULONG)(end - p))
            return STATUS_BAD_COMPRESSION_BUFFER_;
        for (ULONG i = 0; i < length; i++, p++)
            *p = p[-(LONG_PTR)offset];
    }
    *final = (ULONG)(p - out);
    return STATUS_SUCCESS;
}

/* the decoding table: codes of up to 10 bits looked up at once, longer ones found by length. */
typedef struct {
    USHORT Fast[1 << HUFF_FAST_BITS];
    USHORT Sorted[HUFF_SYMBOLS];
    USHORT First[HUFF_MAX_BITS + 2];
    USHORT Count[HUFF_MAX_BITS + 1];
    USHORT Index[HUFF_MAX_BITS + 1];
} HUFF_DECODER;

static BOOLEAN huff_build_decoder(HUFF_DECODER *d, const UCHAR *table)
{
    UCHAR lengths[HUFF_SYMBOLS];
    memset(d->Count, 0, sizeof(d->Count));
    for (int i = 0; i < HUFF_SYMBOLS; i++) {
        lengths[i] = (UCHAR)(i & 1 ? table[i / 2] >> 4 : table[i / 2] & 15);
        d->Count[lengths[i]]++;
    }
    d->Count[0] = 0;
    LONG room = 1;
    ULONG code = 0, index = 0;
    for (int bits = 1; bits <= HUFF_MAX_BITS; bits++) {
        room = room * 2 - d->Count[bits];
        if (room < 0)
            return FALSE;
        d->First[bits] = (USHORT)code;
        d->Index[bits] = (USHORT)index;
        code = (code + d->Count[bits]) << 1;
        index += d->Count[bits];
    }
    if (!index)
        return FALSE;
    USHORT next[HUFF_MAX_BITS + 1];
    memcpy(next, d->Index, sizeof(next));
    for (int i = 0; i < HUFF_SYMBOLS; i++)
        if (lengths[i])
            d->Sorted[next[lengths[i]]++] = (USHORT)i;
    memset(d->Fast, 0, sizeof(d->Fast));
    for (int bits = 1; bits <= HUFF_FAST_BITS; bits++)
        for (ULONG k = 0; k < d->Count[bits]; k++) {
            ULONG c = d->First[bits] + k, symbol = d->Sorted[d->Index[bits] + k];
            ULONG from = c << (HUFF_FAST_BITS - bits), to = (c + 1) << (HUFF_FAST_BITS - bits);
            for (ULONG e = from; e < to; e++)
                d->Fast[e] = (USHORT)(symbol << 4 | bits);
        }
    return TRUE;
}

/* the next symbol from the top 15 bits, its length in the low four bits; zero when no code matches. */
static ULONG huff_decode(const HUFF_DECODER *d, ULONG bits15)
{
    ULONG fast = d->Fast[bits15 >> (HUFF_MAX_BITS - HUFF_FAST_BITS)];
    if (fast)
        return fast;
    for (int bits = HUFF_FAST_BITS + 1; bits <= HUFF_MAX_BITS; bits++) {
        ULONG code = bits15 >> (HUFF_MAX_BITS - bits);
        if (code - d->First[bits] < d->Count[bits])
            return (ULONG)d->Sorted[d->Index[bits] + code - d->First[bits]] << 4 | bits;
    }
    return 0;
}

typedef struct {
    const UCHAR *In, *End;
    ULONG Bits;
    LONG Extra;
    BOOLEAN Short;
} HUFF_READER;

static void huff_consume(HUFF_READER *r, ULONG n)
{
    if (!n)
        return;
    r->Bits <<= n;
    r->Extra -= (LONG)n;
    if (r->Extra < 0) {
        if (r->End - r->In < 2) {
            r->Short = TRUE;
            return;
        }
        r->Bits |= (ULONG)(r->In[0] | r->In[1] << 8) << -r->Extra;
        r->In += 2;
        r->Extra += 16;
    }
}

NTSTATUS RtlpDecompressXpressHuff(UCHAR *out, ULONG out_size, const UCHAR *in, ULONG in_size, ULONG *final,
                                  PVOID workspace)
{
    if (!workspace)
        return STATUS_INVALID_USER_BUFFER;
    static_assert(sizeof(HUFF_DECODER) + 8 <= 5161);
    HUFF_DECODER *d = (HUFF_DECODER *)(((ULONG_PTR)workspace + 7) & ~(ULONG_PTR)7);
    HUFF_READER r = {.In = in, .End = in + in_size};
    UCHAR *p = out, *end = out + out_size;
    for (;;) {
        if (r.End - r.In < 260) {
            if (p != end)
                return STATUS_BAD_COMPRESSION_BUFFER_;
            break;
        }
        if (!huff_build_decoder(d, r.In))
            return STATUS_BAD_COMPRESSION_BUFFER_;
        r.In += 256;
        r.Bits = (ULONG)(r.In[0] | r.In[1] << 8) << 16 | (r.In[2] | r.In[3] << 8);
        r.In += 4;
        r.Extra = 16;
        UCHAR *block_end = end - p > HUFF_BLOCK ? p + HUFF_BLOCK : end;
        while (p < block_end) {
            ULONG entry = huff_decode(d, r.Bits >> 17);
            if (!entry)
                return STATUS_BAD_COMPRESSION_BUFFER_;
            huff_consume(&r, entry & 15);
            if (r.Short)
                return STATUS_BAD_COMPRESSION_BUFFER_;
            ULONG symbol = entry >> 4;
            if (symbol < 256) {
                *p++ = (UCHAR)symbol;
                continue;
            }
            symbol -= 256;
            ULONG length = symbol & 15, offset_bits = symbol >> 4;
            if (length == 15) {
                if (r.In >= r.End)
                    return STATUS_BAD_COMPRESSION_BUFFER_;
                length = *r.In++;
                if (length == 255) {
                    if (r.End - r.In < 2)
                        return STATUS_BAD_COMPRESSION_BUFFER_;
                    length = r.In[0] | r.In[1] << 8;
                    r.In += 2;
                    if (!length) {
                        if (r.End - r.In < 4)
                            return STATUS_BAD_COMPRESSION_BUFFER_;
                        length = read32(r.In);
                        r.In += 4;
                    }
                    if (length < 15 || length > 0xffffffffu - 3)
                        return STATUS_BAD_COMPRESSION_BUFFER_;
                    length -= 15;
                }
                length += 15;
            }
            length += 3;
            ULONG offset = (offset_bits ? r.Bits >> (32 - offset_bits) : 0) + (1u << offset_bits);
            huff_consume(&r, offset_bits);
            if (r.Short || (ULONG)(p - out) < offset || length > (ULONG)(block_end - p))
                return STATUS_BAD_COMPRESSION_BUFFER_;
            for (ULONG i = 0; i < length; i++, p++)
                *p = p[-(LONG_PTR)offset];
        }
    }
    *final = (ULONG)(p - out);
    return STATUS_SUCCESS;
}

/*
 * code lengths of at most 15 bits from the frequencies: huffman's two queues over the symbols sorted by frequency,
 * the frequencies flattened and the codes rebuilt while any comes out longer.
 */
typedef struct {
    ULONG Weight[2 * HUFF_SYMBOLS];
    USHORT Parent[2 * HUFF_SYMBOLS];
    USHORT Leaves[HUFF_SYMBOLS];
    UCHAR Depth[2 * HUFF_SYMBOLS];
} HUFF_BUILDER;

static void huff_lengths(HUFF_BUILDER *b, ULONG *freq, UCHAR *lengths)
{
    memset(lengths, 0, HUFF_SYMBOLS);
    for (;;) {
        ULONG n = 0;
        for (ULONG s = 0; s < HUFF_SYMBOLS; s++)
            if (freq[s]) {
                ULONG i = n++;
                while (i && freq[b->Leaves[i - 1]] > freq[s]) {
                    b->Leaves[i] = b->Leaves[i - 1];
                    i--;
                }
                b->Leaves[i] = (USHORT)s;
            }
        if (n == 1) {
            lengths[b->Leaves[0]] = 1;
            return;
        }
        for (ULONG i = 0; i < n; i++)
            b->Weight[i] = freq[b->Leaves[i]];
        ULONG leaf = 0, node = n, made = n;
        for (ULONG k = 0; k < n - 1; k++) {
            ULONG pick[2];
            for (int j = 0; j < 2; j++) {
                if (leaf < n && (node >= made || b->Weight[leaf] <= b->Weight[node]))
                    pick[j] = leaf++;
                else
                    pick[j] = node++;
            }
            b->Weight[made] = b->Weight[pick[0]] + b->Weight[pick[1]];
            b->Parent[pick[0]] = b->Parent[pick[1]] = (USHORT)made;
            made++;
        }
        b->Depth[made - 1] = 0;
        ULONG longest = 0;
        for (ULONG i = made - 1; i-- > 0;) {
            b->Depth[i] = b->Depth[b->Parent[i]] + 1;
            if (i < n && b->Depth[i] > longest)
                longest = b->Depth[i];
        }
        if (longest <= HUFF_MAX_BITS) {
            for (ULONG i = 0; i < n; i++)
                lengths[b->Leaves[i]] = b->Depth[i];
            return;
        }
        for (ULONG s = 0; s < HUFF_SYMBOLS; s++)
            if (freq[s])
                freq[s] = (freq[s] >> 1) | 1;
    }
}

static void huff_codes(const UCHAR *lengths, USHORT *codes)
{
    USHORT count[HUFF_MAX_BITS + 1] = {0}, next[HUFF_MAX_BITS + 2];
    for (int i = 0; i < HUFF_SYMBOLS; i++)
        count[lengths[i]]++;
    count[0] = 0;
    ULONG code = 0;
    for (int bits = 1; bits <= HUFF_MAX_BITS; bits++) {
        next[bits] = (USHORT)code;
        code = (code + count[bits]) << 1;
    }
    for (int i = 0; i < HUFF_SYMBOLS; i++)
        if (lengths[i])
            codes[i] = next[lengths[i]]++;
}

/*
 * the words are placed as the decoder reads them: two at the start of a block, then one each time fewer than 16 of
 * its bits are left, so a word's place is taken as soon as the bits written reach past the word before it.
 */
typedef struct {
    UCHAR *Out, *End;
    UCHAR *Slots[4];
    ULONG Slotted;
    ULONG Words;
    ULONG64 Written;
    ULONG Pending;
    ULONG PendingBits;
    BOOLEAN Full;
} HUFF_WRITER;

static void huff_slots(HUFF_WRITER *w)
{
    ULONG64 need = w->Written <= 16 ? 1 : (w->Written + 15) / 16;
    while (w->Words <= need) {
        if (w->End - w->Out < 2) {
            w->Full = TRUE;
            return;
        }
        if (w->Slotted == RTL_NUMBER_OF(w->Slots)) {
            w->Full = TRUE;
            return;
        }
        w->Slots[w->Slotted++] = w->Out;
        w->Out += 2;
        w->Words++;
    }
}

static void huff_put_word(HUFF_WRITER *w, ULONG word)
{
    if (!w->Slotted) {
        w->Full = TRUE;
        return;
    }
    UCHAR *slot = w->Slots[0];
    slot[0] = (UCHAR)word;
    slot[1] = (UCHAR)(word >> 8);
    w->Slotted--;
    memmove(w->Slots, w->Slots + 1, w->Slotted * sizeof(UCHAR *));
}

static void huff_bits(HUFF_WRITER *w, ULONG value, ULONG n)
{
    if (!n || w->Full)
        return;
    w->Pending = w->Pending << n | value;
    w->PendingBits += n;
    w->Written += n;
    huff_slots(w);
    while (w->PendingBits >= 16 && !w->Full) {
        w->PendingBits -= 16;
        huff_put_word(w, w->Pending >> w->PendingBits);
        w->Pending &= (1u << w->PendingBits) - 1;
    }
}

static void huff_byte(HUFF_WRITER *w, UCHAR b)
{
    if (w->Full || w->Out >= w->End) {
        w->Full = TRUE;
        return;
    }
    *w->Out++ = b;
}

static void huff_begin(HUFF_WRITER *w)
{
    w->Slotted = 0;
    w->Words = 0;
    w->Written = 0;
    w->Pending = 0;
    w->PendingBits = 0;
    huff_slots(w);
}

static void huff_end(HUFF_WRITER *w)
{
    if (w->PendingBits)
        huff_put_word(w, w->Pending << (16 - w->PendingBits));
    while (w->Slotted && !w->Full)
        huff_put_word(w, 0);
}

typedef struct {
    ULONG Head[1 << HUFF_HASH_BITS];
    USHORT Prev[HUFF_BLOCK];
} HUFF_MATCH_SPACE;

typedef struct {
    HUFF_MATCH_SPACE Match;
    HUFF_BUILDER Builder;
    ULONG Freq[HUFF_SYMBOLS];
    UCHAR Lengths[HUFF_SYMBOLS];
    USHORT Codes[HUFF_SYMBOLS];
} HUFF_COMPRESSOR;

static ULONG huff_bit_length(ULONG v)
{
    ULONG n = 0;
    while (v >>= 1)
        n++;
    return n;
}

/*
 * one pass over a block: counting the symbols when there is no writer, writing them with one. copies stay within the
 * block, so both passes find the same ones.
 */
static void huff_pass(HUFF_COMPRESSOR *c, MATCHER *m, const UCHAR *in, ULONG start, ULONG end, HUFF_WRITER *w)
{
    matcher_reset(m, start);
    for (ULONG position = start; position < end && !(w && w->Full);) {
        ULONG offset = 0, length = matcher_find(m, in, position, end, ~0u, &offset);
        if (!length) {
            if (w)
                huff_bits(w, c->Codes[in[position]], c->Lengths[in[position]]);
            else
                c->Freq[in[position]]++;
            matcher_insert(m, in, position++, end);
            continue;
        }
        ULONG extra = length - 3, offset_bits = huff_bit_length(offset);
        ULONG symbol = 256 + (offset_bits << 4) + (extra < 15 ? extra : 15);
        if (!w) {
            c->Freq[symbol]++;
        } else {
            huff_bits(w, c->Codes[symbol], c->Lengths[symbol]);
            if (extra >= 15) {
                if (extra - 15 < 255) {
                    huff_byte(w, (UCHAR)(extra - 15));
                } else {
                    huff_byte(w, 255);
                    if (extra < 0x10000) {
                        huff_byte(w, (UCHAR)extra);
                        huff_byte(w, (UCHAR)(extra >> 8));
                    } else {
                        huff_byte(w, 0);
                        huff_byte(w, 0);
                        for (int i = 0; i < 4; i++)
                            huff_byte(w, (UCHAR)(extra >> (8 * i)));
                    }
                }
            }
            huff_bits(w, offset - (1u << offset_bits), offset_bits);
        }
        for (ULONG i = 0; i < length; i++)
            matcher_insert(m, in, position + i, end);
        position += length;
    }
}

NTSTATUS RtlpCompressXpressHuff(USHORT engine, const UCHAR *in, ULONG in_size, UCHAR *out, ULONG out_size,
                                ULONG *final, PVOID workspace)
{
    if (engine && engine != COMPRESSION_ENGINE_MAXIMUM_)
        return STATUS_NOT_SUPPORTED;
    HUFF_COMPRESSOR *c = (HUFF_COMPRESSOR *)(((ULONG_PTR)workspace + 7) & ~(ULONG_PTR)7);
    static_assert(sizeof(HUFF_COMPRESSOR) + 8 <= 166495);
    MATCHER m = {.Head = c->Match.Head, .Prev = c->Match.Prev, .PrevMask = HUFF_BLOCK - 1,
                 .HashBits = HUFF_HASH_BITS, .Window = HUFF_BLOCK - 1, .Depth = engine ? 512 : 16};
    HUFF_WRITER w = {.Out = out, .End = out + out_size};
    ULONG start = 0;
    do {
        ULONG end = in_size - start > HUFF_BLOCK ? start + HUFF_BLOCK : in_size;
        BOOLEAN last = end == in_size;
        memset(c->Freq, 0, sizeof(c->Freq));
        huff_pass(c, &m, in, start, end, nullptr);
        if (last)
            c->Freq[256]++;
        /* a lone symbol gets a partner, so the code is complete. */
        ULONG used = 0;
        for (ULONG s = 0; s < HUFF_SYMBOLS; s++)
            used += c->Freq[s] != 0;
        if (used < 2)
            c->Freq[c->Freq[0] ? 1 : 0]++;
        huff_lengths(&c->Builder, c->Freq, c->Lengths);
        huff_codes(c->Lengths, c->Codes);
        if (w.End - w.Out < 256)
            return STATUS_BUFFER_TOO_SMALL;
        for (int i = 0; i < 256; i++)
            w.Out[i] = (UCHAR)(c->Lengths[2 * i] | c->Lengths[2 * i + 1] << 4);
        w.Out += 256;
        huff_begin(&w);
        huff_pass(c, &m, in, start, end, &w);
        if (last)
            huff_bits(&w, c->Codes[256], c->Lengths[256]);
        huff_end(&w);
        if (w.Full)
            return STATUS_BUFFER_TOO_SMALL;
        start = end;
    } while (start < in_size);
    *final = (ULONG)(w.Out - out);
    return STATUS_SUCCESS;
}
