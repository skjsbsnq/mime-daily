/*
 * HTTP/2 client framing (RFC 7540) and HPACK header compression (RFC 7541) over ALPN-negotiated "h2" TLS connections.
 */
#include "wininet_private.h"

#define H2_FRAME_DATA 0x0
#define H2_FRAME_HEADERS 0x1
#define H2_FRAME_PRIORITY 0x2
#define H2_FRAME_RST_STREAM 0x3
#define H2_FRAME_SETTINGS 0x4
#define H2_FRAME_PUSH_PROMISE 0x5
#define H2_FRAME_PING 0x6
#define H2_FRAME_GOAWAY 0x7
#define H2_FRAME_WINDOW_UPDATE 0x8
#define H2_FRAME_CONTINUATION 0x9

#define H2_FLAG_END_STREAM 0x1
#define H2_FLAG_ACK 0x1
#define H2_FLAG_END_HEADERS 0x4
#define H2_FLAG_PADDED 0x8
#define H2_FLAG_PRIORITY 0x20

#define H2_SETTING_HEADER_TABLE_SIZE 0x1
#define H2_SETTING_ENABLE_PUSH 0x2
#define H2_SETTING_INITIAL_WINDOW_SIZE 0x4
#define H2_SETTING_MAX_FRAME_SIZE 0x5

#define H2_CLIENT_WINDOW (1024 * 1024)
#define H2_WINDOW_UPDATE_THRESHOLD 32768
#define H2_DEFAULT_TABLE_SIZE 4096
#define H2_MAX_HEADER_BLOCK (256 * 1024)
#define H2_MAX_RECV_FRAME (256 * 1024)

/* ------------------------------------------------------------------ RFC 7541 static table (1..61) */

typedef struct {
    const char *Name;
    const char *Value;
} H2_STATIC_ENTRY;

static const H2_STATIC_ENTRY StaticTable[61] = {
    {":authority", ""},
    {":method", "GET"},
    {":method", "POST"},
    {":path", "/"},
    {":path", "/index.html"},
    {":scheme", "http"},
    {":scheme", "https"},
    {":status", "200"},
    {":status", "204"},
    {":status", "206"},
    {":status", "304"},
    {":status", "400"},
    {":status", "404"},
    {":status", "500"},
    {"accept-charset", ""},
    {"accept-encoding", "gzip, deflate"},
    {"accept-language", ""},
    {"accept-ranges", ""},
    {"accept", ""},
    {"access-control-allow-origin", ""},
    {"age", ""},
    {"allow", ""},
    {"authorization", ""},
    {"cache-control", ""},
    {"content-disposition", ""},
    {"content-encoding", ""},
    {"content-language", ""},
    {"content-length", ""},
    {"content-location", ""},
    {"content-range", ""},
    {"content-type", ""},
    {"cookie", ""},
    {"date", ""},
    {"etag", ""},
    {"expect", ""},
    {"expires", ""},
    {"from", ""},
    {"host", ""},
    {"if-match", ""},
    {"if-modified-since", ""},
    {"if-none-match", ""},
    {"if-range", ""},
    {"if-unmodified-since", ""},
    {"last-modified", ""},
    {"link", ""},
    {"location", ""},
    {"max-forwards", ""},
    {"proxy-authenticate", ""},
    {"proxy-authorization", ""},
    {"range", ""},
    {"referer", ""},
    {"refresh", ""},
    {"retry-after", ""},
    {"server", ""},
    {"set-cookie", ""},
    {"strict-transport-security", ""},
    {"transfer-encoding", ""},
    {"user-agent", ""},
    {"vary", ""},
    {"via", ""},
    {"www-authenticate", ""},
};

/* ------------------------------------------------------------------ RFC 7541 Appendix B canonical Huffman decoder */

static const BYTE HuffmanBits[257] = {
    13, 23, 28, 28, 28, 28, 28, 28, 28, 24, 30, 28, 28, 30, 28, 28,
    28, 28, 28, 28, 28, 28, 30, 28, 28, 28, 28, 28, 28, 28, 28, 28,
    6,  10, 10, 12, 13, 6,  8,  11, 10, 10, 8,  11, 8,  6,  6,  6,
    5,  5,  5,  6,  6,  6,  6,  6,  6,  6,  7,  8,  15, 6,  12, 10,
    13, 6,  7,  7,  7,  7,  7,  7,  7,  7,  7,  7,  7,  7,  7,  7,
    7,  7,  7,  7,  7,  7,  7,  7,  8,  7,  8,  13, 19, 13, 14, 6,
    15, 5,  6,  5,  6,  5,  6,  6,  6,  5,  7,  7,  6,  6,  6,  5,
    6,  7,  6,  5,  5,  6,  7,  7,  7,  7,  7,  15, 11, 14, 13, 28,
    20, 22, 20, 20, 22, 22, 22, 23, 22, 23, 23, 23, 23, 23, 24, 23,
    24, 24, 22, 23, 24, 23, 23, 23, 23, 21, 22, 23, 22, 23, 23, 24,
    22, 21, 20, 22, 22, 23, 23, 21, 23, 22, 22, 24, 21, 22, 23, 23,
    21, 21, 22, 21, 23, 22, 23, 23, 20, 22, 22, 22, 23, 22, 22, 23,
    26, 26, 20, 19, 22, 23, 22, 25, 26, 26, 26, 27, 27, 26, 24, 25,
    19, 21, 26, 27, 27, 26, 27, 24,
    21, 21, 26, 26, 28, 27, 27, 27,
    20, 24, 20, 21, 22, 21, 21, 23,
    22, 22, 25, 25, 24, 24, 26, 23,
    26, 27, 26, 26, 27, 27, 27, 27,
    27, 28, 27, 27, 27, 27, 27, 26,
    30,
};

static INIT_ONCE HuffmanOnce = INIT_ONCE_STATIC_INIT;
static UINT32 HuffmanFirstCode[31];
static UINT16 HuffmanCount[31];
static UINT16 HuffmanOffset[31];
static UINT16 HuffmanSymbols[257];

static BOOL CALLBACK InitHuffman(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    for (int s = 0; s < 257; s++)
        HuffmanCount[HuffmanBits[s]]++;
    UINT16 off = 0;
    UINT32 code = 0;
    for (int len = 1; len <= 30; len++) {
        HuffmanOffset[len] = off;
        HuffmanFirstCode[len] = code;
        UINT16 idx = off;
        for (int s = 0; s < 257; s++)
            if (HuffmanBits[s] == len)
                HuffmanSymbols[idx++] = (UINT16)s;
        off += HuffmanCount[len];
        code = (code + HuffmanCount[len]) << 1;
    }
    return TRUE;
}

static BOOL HuffmanDecode(const BYTE *src, DWORD src_len, char **out, DWORD *out_len)
{
    InitOnceExecuteOnce(&HuffmanOnce, InitHuffman, nullptr, nullptr);
    DWORD cap = src_len * 2 + 16;
    char *buf = InetAlloc(cap);
    if (!buf)
        return FALSE;
    DWORD len = 0;
    UINT32 code = 0;
    int bits = 0;
    for (DWORD i = 0; i < src_len; i++) {
        for (int b = 7; b >= 0; b--) {
            code = (code << 1) | ((src[i] >> b) & 1);
            bits++;
            if (bits > 30) {
                InetFree(buf);
                return FALSE;
            }
            if (HuffmanCount[bits] && code >= HuffmanFirstCode[bits] &&
                code - HuffmanFirstCode[bits] < HuffmanCount[bits]) {
                UINT16 sym = HuffmanSymbols[HuffmanOffset[bits] + (code - HuffmanFirstCode[bits])];
                if (sym == 256) {
                    InetFree(buf);
                    return FALSE;
                }
                if (len + 2 > cap) {
                    cap *= 2;
                    char *grown = InetRealloc(buf, cap);
                    if (!grown) {
                        InetFree(buf);
                        return FALSE;
                    }
                    buf = grown;
                }
                buf[len++] = (char)sym;
                code = 0;
                bits = 0;
            }
        }
    }
    if (bits > 7 || (bits > 0 && code != ((1u << bits) - 1u))) {
        InetFree(buf);
        return FALSE;
    }
    buf[len] = 0;
    *out = buf;
    *out_len = len;
    return TRUE;
}

/* ------------------------------------------------------------------ HPACK dynamic table */

typedef struct {
    char *Name;
    DWORD NameLen;
    char *Value;
    DWORD ValueLen;
} H2_DYN_ENTRY;

struct INET_HPACK {
    H2_DYN_ENTRY *Entries;
    DWORD Count;
    DWORD Capacity;
    DWORD Size;
    DWORD MaxSize;
    DWORD HardLimit;
};

static struct INET_HPACK *HpackCreate(void)
{
    struct INET_HPACK *h = InetAllocZero(sizeof(*h));
    if (!h)
        return nullptr;
    h->MaxSize = H2_DEFAULT_TABLE_SIZE;
    h->HardLimit = H2_DEFAULT_TABLE_SIZE;
    return h;
}

static void HpackEvict(struct INET_HPACK *h)
{
    while (h->Count && h->Size > h->MaxSize) {
        H2_DYN_ENTRY *last = &h->Entries[h->Count - 1];
        h->Size -= last->NameLen + last->ValueLen + 32;
        InetFree(last->Name);
        InetFree(last->Value);
        h->Count--;
    }
}

static BOOL HpackInsert(struct INET_HPACK *h, const char *name, DWORD name_len, const char *value, DWORD value_len)
{
    DWORD entry_size = name_len + value_len + 32;
    if (entry_size > h->MaxSize) {
        while (h->Count) {
            H2_DYN_ENTRY *last = &h->Entries[h->Count - 1];
            InetFree(last->Name);
            InetFree(last->Value);
            h->Count--;
        }
        h->Size = 0;
        return TRUE;
    }
    while (h->Count && h->Size + entry_size > h->MaxSize) {
        H2_DYN_ENTRY *last = &h->Entries[h->Count - 1];
        h->Size -= last->NameLen + last->ValueLen + 32;
        InetFree(last->Name);
        InetFree(last->Value);
        h->Count--;
    }
    if (h->Count == h->Capacity) {
        DWORD cap = h->Capacity ? h->Capacity * 2 : 32;
        H2_DYN_ENTRY *grown = InetRealloc(h->Entries, cap * sizeof(*grown));
        if (!grown)
            return FALSE;
        h->Entries = grown;
        h->Capacity = cap;
    }
    char *n = InetDuplicateA(name, name_len);
    char *v = InetDuplicateA(value, value_len);
    if (!n || !v) {
        InetFree(n);
        InetFree(v);
        return FALSE;
    }
    if (h->Count)
        memmove(&h->Entries[1], &h->Entries[0], h->Count * sizeof(h->Entries[0]));
    h->Entries[0].Name = n;
    h->Entries[0].NameLen = name_len;
    h->Entries[0].Value = v;
    h->Entries[0].ValueLen = value_len;
    h->Count++;
    h->Size += entry_size;
    return TRUE;
}

static BOOL HpackLookup(const struct INET_HPACK *h, DWORD index, const char **name, DWORD *name_len,
                        const char **value, DWORD *value_len)
{
    if (!index)
        return FALSE;
    if (index <= 61) {
        *name = StaticTable[index - 1].Name;
        *name_len = (DWORD)strlen(*name);
        if (value) {
            *value = StaticTable[index - 1].Value;
            *value_len = (DWORD)strlen(*value);
        }
        return TRUE;
    }
    DWORD dyn = index - 62;
    if (dyn >= h->Count)
        return FALSE;
    *name = h->Entries[dyn].Name;
    *name_len = h->Entries[dyn].NameLen;
    if (value) {
        *value = h->Entries[dyn].Value;
        *value_len = h->Entries[dyn].ValueLen;
    }
    return TRUE;
}

void InetH2Close(INET_CONN *conn)
{
    if (!conn || !conn->H2Dec)
        return;
    struct INET_HPACK *h = conn->H2Dec;
    for (DWORD i = 0; i < h->Count; i++) {
        InetFree(h->Entries[i].Name);
        InetFree(h->Entries[i].Value);
    }
    InetFree(h->Entries);
    InetFree(h);
    conn->H2Dec = nullptr;
}

/* ------------------------------------------------------------------ HPACK varint & string coding */

typedef struct {
    BYTE *Data;
    DWORD Len;
    DWORD Cap;
    BOOL Failed;
} H2_BUF;

static void H2BufPut(H2_BUF *b, const void *data, DWORD len)
{
    if (b->Failed || !len)
        return;
    if (b->Len + len > b->Cap) {
        DWORD cap = b->Cap ? b->Cap * 2 : 512;
        while (cap < b->Len + len)
            cap *= 2;
        BYTE *grown = InetRealloc(b->Data, cap);
        if (!grown) {
            b->Failed = TRUE;
            return;
        }
        b->Data = grown;
        b->Cap = cap;
    }
    memcpy(b->Data + b->Len, data, len);
    b->Len += len;
}

static void H2BufPutByte(H2_BUF *b, BYTE v)
{
    H2BufPut(b, &v, 1);
}

static void HpackEncodeInt(H2_BUF *b, BYTE prefix_mask, BYTE prefix_bits, DWORD value)
{
    DWORD max_prefix = (1u << prefix_bits) - 1u;
    if (value < max_prefix) {
        H2BufPutByte(b, (BYTE)(prefix_mask | value));
        return;
    }
    H2BufPutByte(b, (BYTE)(prefix_mask | max_prefix));
    value -= max_prefix;
    while (value >= 128) {
        H2BufPutByte(b, (BYTE)((value & 0x7F) | 0x80));
        value >>= 7;
    }
    H2BufPutByte(b, (BYTE)value);
}

static void HpackEncodeString(H2_BUF *b, const char *s, DWORD len)
{
    HpackEncodeInt(b, 0x00, 7, len);
    H2BufPut(b, s, len);
}

static void HpackEncodeHeader(H2_BUF *b, const char *name, DWORD name_len, const char *value, DWORD value_len)
{
    /* check static table for exact or name-only match */
    DWORD name_idx = 0;
    for (DWORD i = 0; i < 61; i++) {
        if (strlen(StaticTable[i].Name) == name_len && !memcmp(StaticTable[i].Name, name, name_len)) {
            if (strlen(StaticTable[i].Value) == value_len && !memcmp(StaticTable[i].Value, value, value_len)) {
                HpackEncodeInt(b, 0x80, 7, i + 1);
                return;
            }
            if (!name_idx)
                name_idx = i + 1;
        }
    }
    if (name_idx) {
        HpackEncodeInt(b, 0x00, 4, name_idx);
        HpackEncodeString(b, value, value_len);
    } else {
        H2BufPutByte(b, 0x00);
        HpackEncodeString(b, name, name_len);
        HpackEncodeString(b, value, value_len);
    }
}

static BOOL HpackDecodeInt(const BYTE *src, DWORD len, DWORD *pos, BYTE prefix_bits, DWORD *out)
{
    if (*pos >= len)
        return FALSE;
    DWORD max_prefix = (1u << prefix_bits) - 1u;
    DWORD val = src[(*pos)++] & max_prefix;
    if (val < max_prefix) {
        *out = val;
        return TRUE;
    }
    DWORD shift = 0;
    while (*pos < len) {
        BYTE b = src[(*pos)++];
        if (shift > 28)
            return FALSE;
        val += (DWORD)(b & 0x7F) << shift;
        if (!(b & 0x80)) {
            *out = val;
            return TRUE;
        }
        shift += 7;
    }
    return FALSE;
}

static BOOL HpackDecodeString(const BYTE *src, DWORD len, DWORD *pos, char **out, DWORD *out_len)
{
    if (*pos >= len)
        return FALSE;
    BOOL huff = (src[*pos] & 0x80) != 0;
    DWORD slen = 0;
    if (!HpackDecodeInt(src, len, pos, 7, &slen) || slen > len - *pos)
        return FALSE;
    const BYTE *raw = src + *pos;
    *pos += slen;
    if (huff)
        return HuffmanDecode(raw, slen, out, out_len);
    char *copy = InetDuplicateA((const char *)raw, slen);
    if (!copy)
        return FALSE;
    *out = copy;
    *out_len = slen;
    return TRUE;
}

/* ------------------------------------------------------------------ HTTP/2 low-level frame I/O */

static DWORD ReadExact(INET_CONN *conn, BYTE *dst, DWORD count, DWORD timeout)
{
    DWORD got = 0;
    while (got < count) {
        DWORD avail = InetConnBuffered(conn);
        if (avail) {
            DWORD take = avail > count - got ? count - got : avail;
            memcpy(dst + got, conn->Buffer + conn->Start, take);
            conn->Start += take;
            got += take;
            continue;
        }
        if (conn->Eof)
            return ERROR_INTERNET_CONNECTION_RESET;
        DWORD error = InetConnFill(conn, timeout);
        if (error)
            return error;
    }
    return ERROR_SUCCESS;
}

static DWORD WriteFrame(INET_CONN *conn, BYTE type, BYTE flags, DWORD stream_id, const void *payload, DWORD length,
                        DWORD timeout)
{
    BYTE hdr[9];
    hdr[0] = (BYTE)((length >> 16) & 0xFF);
    hdr[1] = (BYTE)((length >> 8) & 0xFF);
    hdr[2] = (BYTE)(length & 0xFF);
    hdr[3] = type;
    hdr[4] = flags;
    hdr[5] = (BYTE)((stream_id >> 24) & 0x7F);
    hdr[6] = (BYTE)((stream_id >> 16) & 0xFF);
    hdr[7] = (BYTE)((stream_id >> 8) & 0xFF);
    hdr[8] = (BYTE)(stream_id & 0xFF);
    if (!length)
        return InetConnSend(conn, hdr, sizeof(hdr), timeout);
    if (length <= 16384) {
        BYTE *pkt = InetAlloc(sizeof(hdr) + length);
        if (!pkt)
            return ERROR_NOT_ENOUGH_MEMORY;
        memcpy(pkt, hdr, sizeof(hdr));
        memcpy(pkt + sizeof(hdr), payload, length);
        DWORD error = InetConnSend(conn, pkt, sizeof(hdr) + length, timeout);
        InetFree(pkt);
        return error;
    }
    DWORD error = InetConnSend(conn, hdr, sizeof(hdr), timeout);
    if (!error)
        error = InetConnSend(conn, payload, length, timeout);
    return error;
}

static DWORD SendWindowUpdate(INET_CONN *conn, DWORD stream_id, DWORD increment, DWORD timeout)
{
    BYTE payload[4] = {
        (BYTE)((increment >> 24) & 0x7F),
        (BYTE)((increment >> 16) & 0xFF),
        (BYTE)((increment >> 8) & 0xFF),
        (BYTE)(increment & 0xFF),
    };
    return WriteFrame(conn, H2_FRAME_WINDOW_UPDATE, 0, stream_id, payload, sizeof(payload), timeout);
}

static DWORD EnsurePreface(INET_CONN *conn, DWORD timeout)
{
    if (conn->H2PrefaceSent)
        return ERROR_SUCCESS;
    if (!conn->H2Dec && !(conn->H2Dec = HpackCreate()))
        return ERROR_NOT_ENOUGH_MEMORY;
    static const char preface[] = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";
    /* SETTINGS: ENABLE_PUSH=0, INITIAL_WINDOW_SIZE=H2_CLIENT_WINDOW, MAX_FRAME_SIZE=16384 */
    BYTE settings[18] = {
        0x00, H2_SETTING_ENABLE_PUSH, 0, 0, 0, 0,
        0x00, H2_SETTING_INITIAL_WINDOW_SIZE,
        (BYTE)(H2_CLIENT_WINDOW >> 24), (BYTE)(H2_CLIENT_WINDOW >> 16),
        (BYTE)(H2_CLIENT_WINDOW >> 8), (BYTE)H2_CLIENT_WINDOW,
        0x00, H2_SETTING_MAX_FRAME_SIZE, 0, 0, 0x40, 0x00,
    };
    DWORD error = InetConnSend(conn, preface, sizeof(preface) - 1, timeout);
    if (!error)
        error = WriteFrame(conn, H2_FRAME_SETTINGS, 0, 0, settings, sizeof(settings), timeout);
    if (!error)
        error = SendWindowUpdate(conn, 0, H2_CLIENT_WINDOW - 65535, timeout);
    if (!error)
        conn->H2PrefaceSent = TRUE;
    return error;
}

typedef struct {
    DWORD Length;
    BYTE Type;
    BYTE Flags;
    DWORD StreamId;
    BYTE *Payload;
} H2_FRAME;

static DWORD ReadFrame(INET_CONN *conn, H2_FRAME *f, DWORD timeout)
{
    memset(f, 0, sizeof(*f));
    BYTE hdr[9];
    DWORD error = ReadExact(conn, hdr, sizeof(hdr), timeout);
    if (error)
        return error;
    f->Length = ((DWORD)hdr[0] << 16) | ((DWORD)hdr[1] << 8) | hdr[2];
    f->Type = hdr[3];
    f->Flags = hdr[4];
    f->StreamId = (((DWORD)hdr[5] & 0x7F) << 24) | ((DWORD)hdr[6] << 16) | ((DWORD)hdr[7] << 8) | hdr[8];
    if (f->Length > H2_MAX_RECV_FRAME)
        return ERROR_HTTP_INVALID_SERVER_RESPONSE;
    if (f->Length) {
        f->Payload = InetAlloc(f->Length);
        if (!f->Payload)
            return ERROR_NOT_ENOUGH_MEMORY;
        error = ReadExact(conn, f->Payload, f->Length, timeout);
        if (error) {
            InetFree(f->Payload);
            f->Payload = nullptr;
            return error;
        }
    }
    return ERROR_SUCCESS;
}

static DWORD HandleControlFrame(INET_OBJECT *request, INET_CONN *conn, const H2_FRAME *f, DWORD timeout)
{
    if (f->Type == H2_FRAME_SETTINGS) {
        if (f->Flags & H2_FLAG_ACK)
            return ERROR_SUCCESS;
        if (f->Length % 6 != 0)
            return ERROR_HTTP_INVALID_SERVER_RESPONSE;
        for (DWORD i = 0; i < f->Length; i += 6) {
            WORD id = (WORD)(((WORD)f->Payload[i] << 8) | f->Payload[i + 1]);
            DWORD val = ((DWORD)f->Payload[i + 2] << 24) | ((DWORD)f->Payload[i + 3] << 16) |
                        ((DWORD)f->Payload[i + 4] << 8) | f->Payload[i + 5];
            if (id == H2_SETTING_MAX_FRAME_SIZE && val >= 16384 && val <= 0xFFFFFF) {
                conn->H2PeerMaxFrameSize = val;
            } else if (id == H2_SETTING_INITIAL_WINDOW_SIZE && val <= 0x7FFFFFFF) {
                LONGLONG window = (LONGLONG)conn->H2SendStreamWindow + val - conn->H2PeerInitialWindow;
                if (window < -0x7FFFFFFF || window > 0x7FFFFFFF)
                    return ERROR_HTTP_INVALID_SERVER_RESPONSE;
                conn->H2PeerInitialWindow = val;
                conn->H2SendStreamWindow = (LONG)window;
            }
        }
        return WriteFrame(conn, H2_FRAME_SETTINGS, H2_FLAG_ACK, 0, nullptr, 0, timeout);
    }
    if (f->Type == H2_FRAME_PING) {
        if (!(f->Flags & H2_FLAG_ACK) && f->Length == 8)
            return WriteFrame(conn, H2_FRAME_PING, H2_FLAG_ACK, 0, f->Payload, 8, timeout);
        return ERROR_SUCCESS;
    }
    if (f->Type == H2_FRAME_WINDOW_UPDATE && f->Length == 4) {
        DWORD inc = (((DWORD)f->Payload[0] & 0x7F) << 24) | ((DWORD)f->Payload[1] << 16) |
                    ((DWORD)f->Payload[2] << 8) | f->Payload[3];
        if (!inc)
            return ERROR_HTTP_INVALID_SERVER_RESPONSE;
        if (f->StreamId && (!request || f->StreamId != request->H2StreamId))
            return ERROR_SUCCESS;
        LONG *window = f->StreamId ? &conn->H2SendStreamWindow : &conn->H2SendConnWindow;
        if (*window > 0x7FFFFFFF - (LONG)inc)
            return ERROR_HTTP_INVALID_SERVER_RESPONSE;
        *window += (LONG)inc;
        return ERROR_SUCCESS;
    }
    if (f->Type == H2_FRAME_GOAWAY && f->Length >= 8) {
        conn->H2GoAway = TRUE;
        DWORD last_id = (((DWORD)f->Payload[0] & 0x7F) << 24) | ((DWORD)f->Payload[1] << 16) |
                        ((DWORD)f->Payload[2] << 8) | f->Payload[3];
        if (request && request->H2StreamId > last_id)
            return ERROR_INTERNET_CONNECTION_RESET;
        return ERROR_SUCCESS;
    }
    if (f->Type == H2_FRAME_RST_STREAM) {
        if (request && f->StreamId == request->H2StreamId)
            return ERROR_INTERNET_CONNECTION_RESET;
        return ERROR_SUCCESS;
    }
    return ERROR_SUCCESS;
}

/* ------------------------------------------------------------------ sending request & data */

static BOOL SkipRequestHeader(const char *name)
{
    return !lstrcmpiA(name, "Host") || !lstrcmpiA(name, "Connection") || !lstrcmpiA(name, "Keep-Alive") ||
           !lstrcmpiA(name, "Proxy-Connection") || !lstrcmpiA(name, "Transfer-Encoding") || !lstrcmpiA(name, "Upgrade");
}

static DWORD BuildRequestHeaderBlock(INET_OBJECT *request, H2_BUF *block)
{
    char *verb = InetNarrow(request->Verb, -1);
    char *host = InetNarrow(request->Host, -1);
    if (!verb || !host) {
        InetFree(verb);
        InetFree(host);
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    /* :authority */
    char authority[INTERNET_MAX_HOST_NAME_LENGTH + 16];
    BOOL default_port = (request->Secure && request->HostPort == 443) || (!request->Secure && request->HostPort == 80);
    if (default_port)
        wsprintfA(authority, "%s", host);
    else
        wsprintfA(authority, "%s:%u", host, request->HostPort);

    /* :path (percent-encode spaces just like PutTarget) */
    H2_BUF path_buf = {0};
    LPCWSTR obj = request->Object && *request->Object ? request->Object : L"/";
    for (LPCWSTR p = obj; *p; p++) {
        if (*p == ' ') {
            H2BufPut(&path_buf, "%20", 3);
        } else if (*p < 0x80) {
            H2BufPutByte(&path_buf, (BYTE)*p);
        } else {
            char utf8[4];
            int n = WideCharToMultiByte(CP_UTF8, 0, p, 1, utf8, sizeof(utf8), nullptr, nullptr);
            for (int i = 0; i < n; i++) {
                static const char hex[] = "0123456789ABCDEF";
                char esc[3] = {'%', hex[(BYTE)utf8[i] >> 4], hex[(BYTE)utf8[i] & 0xF]};
                H2BufPut(&path_buf, esc, 3);
            }
        }
    }
    if (!path_buf.Len)
        H2BufPutByte(&path_buf, '/');
    H2BufPutByte(&path_buf, 0);

    HpackEncodeHeader(block, ":method", 7, verb, (DWORD)strlen(verb));
    HpackEncodeHeader(block, ":scheme", 7, request->Secure ? "https" : "http", request->Secure ? 5 : 4);
    HpackEncodeHeader(block, ":authority", 10, authority, (DWORD)strlen(authority));
    if (!path_buf.Failed)
        HpackEncodeHeader(block, ":path", 5, (const char *)path_buf.Data, path_buf.Len - 1);

    AcquireSRWLockShared(&request->Lock);
    for (DWORD i = 0; i < request->Request.Count; i++) {
        const char *name = request->Request.Items[i].Name;
        const char *val = request->Request.Items[i].Value;
        if (!name || !*name || SkipRequestHeader(name))
            continue;
        DWORD nlen = (DWORD)strlen(name);
        char *lower = InetAlloc(nlen + 1);
        if (!lower) {
            block->Failed = TRUE;
            break;
        }
        for (DWORD j = 0; j < nlen; j++) {
            char c = name[j];
            lower[j] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
        }
        lower[nlen] = 0;
        HpackEncodeHeader(block, lower, nlen, val ? val : "", val ? (DWORD)strlen(val) : 0);
        InetFree(lower);
    }
    ReleaseSRWLockShared(&request->Lock);

    InetFree(path_buf.Data);
    InetFree(verb);
    InetFree(host);
    return (block->Failed || path_buf.Failed) ? ERROR_NOT_ENOUGH_MEMORY : ERROR_SUCCESS;
}

static DWORD ReadResponseFrame(INET_OBJECT *request, DWORD timeout, BOOL sending);

/* Hand large early responses to the normal streaming reader instead of buffering without bound. */
static BOOL UploadStopped(const INET_OBJECT *request)
{
    return request->H2EndStream || request->H2DataEnd >= H2_CLIENT_WINDOW;
}

DWORD InetH2WriteData(INET_OBJECT *request, const void *data, DWORD size, BOOL end_stream, DWORD timeout)
{
    INET_CONN *conn = request->Conn;
    if (!conn || !request->H2StreamId)
        return ERROR_INTERNET_CONNECTION_ABORTED;
    if (UploadStopped(request))
        return size ? ERROR_INTERNET_INCORRECT_HANDLE_STATE : ERROR_SUCCESS;
    const BYTE *p = data;
    DWORD left = size;
    if (!left)
        return end_stream ? WriteFrame(conn, H2_FRAME_DATA, H2_FLAG_END_STREAM, request->H2StreamId, nullptr, 0, timeout)
                          : ERROR_SUCCESS;
    while (left) {
        while (conn->H2SendConnWindow <= 0 || conn->H2SendStreamWindow <= 0) {
            DWORD error = ReadResponseFrame(request, timeout, TRUE);
            if (error)
                return error;
            if (UploadStopped(request)) {
                /* The request body is incomplete. Drain the response without pooling this connection. */
                conn->H2GoAway = TRUE;
                return ERROR_SUCCESS;
            }
        }
        DWORD chunk = left;
        DWORD max_frame = conn->H2PeerMaxFrameSize ? conn->H2PeerMaxFrameSize : 16384;
        if (chunk > max_frame)
            chunk = max_frame;
        if ((LONG)chunk > conn->H2SendConnWindow)
            chunk = (DWORD)conn->H2SendConnWindow;
        if ((LONG)chunk > conn->H2SendStreamWindow)
            chunk = (DWORD)conn->H2SendStreamWindow;
        BYTE flags = (end_stream && chunk == left) ? H2_FLAG_END_STREAM : 0;
        DWORD error = WriteFrame(conn, H2_FRAME_DATA, flags, request->H2StreamId, p, chunk, timeout);
        if (error)
            return error;
        conn->H2SendConnWindow -= (LONG)chunk;
        conn->H2SendStreamWindow -= (LONG)chunk;
        request->Written += chunk;
        p += chunk;
        left -= chunk;
    }
    return ERROR_SUCCESS;
}

DWORD InetH2SendRequest(INET_OBJECT *request, DWORD timeout)
{
    INET_CONN *conn = request->Conn;
    DWORD error = EnsurePreface(conn, timeout);
    if (error)
        return error;
    if (!conn->H2NextStreamId)
        conn->H2NextStreamId = 1;
    DWORD stream_id = conn->H2NextStreamId;
    conn->H2NextStreamId += 2;
    request->H2StreamId = stream_id;
    request->Written = 0;
    request->ProtocolUsed = HTTP_PROTOCOL_FLAG_HTTP2;
    conn->H2SendStreamWindow = (LONG)conn->H2PeerInitialWindow;
    conn->H2RecvStreamConsumed = 0;

    H2_BUF block = {0};
    error = BuildRequestHeaderBlock(request, &block);
    if (error) {
        InetFree(block.Data);
        return error;
    }
    BOOL has_body = request->OptionalLength > 0 || request->SendEx;
    DWORD max_frame = conn->H2PeerMaxFrameSize ? conn->H2PeerMaxFrameSize : 16384;
    DWORD off = 0;
    while (off < block.Len || off == 0) {
        DWORD chunk = block.Len - off;
        if (chunk > max_frame)
            chunk = max_frame;
        BYTE type = off == 0 ? H2_FRAME_HEADERS : H2_FRAME_CONTINUATION;
        BYTE flags = 0;
        if (off == 0 && !has_body)
            flags |= H2_FLAG_END_STREAM;
        if (off + chunk >= block.Len)
            flags |= H2_FLAG_END_HEADERS;
        error = WriteFrame(conn, type, flags, stream_id, block.Data + off, chunk, timeout);
        if (error) {
            InetFree(block.Data);
            return error;
        }
        off += chunk;
        if (off >= block.Len)
            break;
    }
    InetFree(block.Data);
    if (request->OptionalLength) {
        error = InetH2WriteData(request, request->Optional, request->OptionalLength, !request->SendEx, timeout);
        if (error)
            return error;
    }
    return ERROR_SUCCESS;
}

/* ------------------------------------------------------------------ receiving response headers & body */

static BOOL AppendH2Data(INET_OBJECT *request, const BYTE *data, DWORD len)
{
    if (!len)
        return TRUE;
    if (request->H2DataStart == request->H2DataEnd)
        request->H2DataStart = request->H2DataEnd = 0;
    if (request->H2DataSize - request->H2DataEnd < len) {
        if (request->H2DataStart) {
            DWORD cur = request->H2DataEnd - request->H2DataStart;
            memmove(request->H2Data, request->H2Data + request->H2DataStart, cur);
            request->H2DataStart = 0;
            request->H2DataEnd = cur;
        }
        if (request->H2DataSize - request->H2DataEnd < len) {
            DWORD cap = request->H2DataSize ? request->H2DataSize * 2 : 16384;
            while (cap - request->H2DataEnd < len)
                cap *= 2;
            BYTE *grown = InetRealloc(request->H2Data, cap);
            if (!grown)
                return FALSE;
            request->H2Data = grown;
            request->H2DataSize = cap;
        }
    }
    memcpy(request->H2Data + request->H2DataEnd, data, len);
    request->H2DataEnd += len;
    return TRUE;
}

static DWORD DecodeHeaderBlock(INET_OBJECT *request, INET_CONN *conn, const BYTE *block, DWORD block_len, BOOL trailer)
{
    struct INET_HPACK *h = conn->H2Dec;
    if (!h)
        return ERROR_HTTP_INVALID_SERVER_RESPONSE;
    DWORD pos = 0;
    DWORD status_code = 0;
    BOOL have_status = FALSE;
    while (pos < block_len) {
        BYTE first = block[pos];
        char *name_owned = nullptr, *val_owned = nullptr;
        const char *name = nullptr, *val = nullptr;
        DWORD name_len = 0, val_len = 0;
        BOOL index_it = FALSE;

        if (first & 0x80) {
            /* Indexed Header Field */
            DWORD idx = 0;
            if (!HpackDecodeInt(block, block_len, &pos, 7, &idx) ||
                !HpackLookup(h, idx, &name, &name_len, &val, &val_len))
                return ERROR_HTTP_INVALID_SERVER_RESPONSE;
        } else if ((first & 0xE0) == 0x20) {
            /* Dynamic Table Size Update */
            DWORD new_max = 0;
            if (!HpackDecodeInt(block, block_len, &pos, 5, &new_max) || new_max > h->HardLimit)
                return ERROR_HTTP_INVALID_SERVER_RESPONSE;
            h->MaxSize = new_max;
            HpackEvict(h);
            continue;
        } else {
            BYTE pbits;
            if (first & 0x40) {
                pbits = 6;
                index_it = TRUE;
            } else {
                pbits = 4;
            }
            DWORD idx = 0;
            if (!HpackDecodeInt(block, block_len, &pos, pbits, &idx))
                return ERROR_HTTP_INVALID_SERVER_RESPONSE;
            if (idx) {
                if (!HpackLookup(h, idx, &name, &name_len, nullptr, nullptr))
                    return ERROR_HTTP_INVALID_SERVER_RESPONSE;
                /* copy name because HpackInsert might evict it if from dynamic table */
                name_owned = InetDuplicateA(name, name_len);
                if (!name_owned)
                    return ERROR_NOT_ENOUGH_MEMORY;
                name = name_owned;
            } else {
                if (!HpackDecodeString(block, block_len, &pos, &name_owned, &name_len))
                    return ERROR_HTTP_INVALID_SERVER_RESPONSE;
                name = name_owned;
            }
            if (!HpackDecodeString(block, block_len, &pos, &val_owned, &val_len)) {
                InetFree(name_owned);
                return ERROR_HTTP_INVALID_SERVER_RESPONSE;
            }
            val = val_owned;
            if (index_it && !HpackInsert(h, name, name_len, val, val_len)) {
                InetFree(name_owned);
                InetFree(val_owned);
                return ERROR_NOT_ENOUGH_MEMORY;
            }
        }

        if (!trailer) {
            if (name_len == 7 && !memcmp(name, ":status", 7)) {
                if (val_len == 3 && val[0] >= '0' && val[0] <= '9' && val[1] >= '0' && val[1] <= '9' &&
                    val[2] >= '0' && val[2] <= '9') {
                    status_code = (DWORD)((val[0] - '0') * 100 + (val[1] - '0') * 10 + (val[2] - '0'));
                    have_status = TRUE;
                }
            } else if (name_len && name[0] != ':') {
                AcquireSRWLockExclusive(&request->Lock);
                BOOL ok = InetHeadersAppend(&request->Response, name, name_len, val, val_len);
                ReleaseSRWLockExclusive(&request->Lock);
                if (!ok) {
                    InetFree(name_owned);
                    InetFree(val_owned);
                    return ERROR_NOT_ENOUGH_MEMORY;
                }
            }
        }
        InetFree(name_owned);
        InetFree(val_owned);
    }
    if (!trailer) {
        if (!have_status)
            return ERROR_HTTP_INVALID_SERVER_RESPONSE;
        char line[32];
        wsprintfA(line, "HTTP/2.0 %u", status_code);
        char *text = InetDuplicateA("", 0);
        char *version = InetDuplicateA("HTTP/2.0", 8);
        char *status = InetDuplicateA(line, (DWORD)strlen(line));
        if (!text || !version || !status) {
            InetFree(text);
            InetFree(version);
            InetFree(status);
            return ERROR_NOT_ENOUGH_MEMORY;
        }
        AcquireSRWLockExclusive(&request->Lock);
        request->StatusCode = status_code;
        request->StatusText = text;
        request->VersionText = version;
        request->StatusLine = status;
        request->ProtocolUsed = HTTP_PROTOCOL_FLAG_HTTP2;
        ReleaseSRWLockExclusive(&request->Lock);
    }
    return ERROR_SUCCESS;
}

static DWORD ExtractHeaderBlockPayload(const H2_FRAME *f, const BYTE **out, DWORD *out_len)
{
    DWORD off = 0, pad = 0;
    if (f->Flags & H2_FLAG_PADDED) {
        if (f->Length < 1)
            return ERROR_HTTP_INVALID_SERVER_RESPONSE;
        pad = f->Payload[off++];
    }
    if (f->Flags & H2_FLAG_PRIORITY) {
        if (f->Length < off + 5)
            return ERROR_HTTP_INVALID_SERVER_RESPONSE;
        off += 5;
    }
    if (off + pad > f->Length)
        return ERROR_HTTP_INVALID_SERVER_RESPONSE;
    *out = f->Length ? f->Payload + off : nullptr;
    *out_len = f->Length - off - pad;
    return ERROR_SUCCESS;
}

/* A window wait and a response read share stream state, including the HPACK decoder. */
static DWORD ReadResponseFrame(INET_OBJECT *request, DWORD timeout, BOOL sending)
{
    INET_CONN *conn = request->Conn;
    H2_FRAME f;
    DWORD error = ReadFrame(conn, &f, timeout);
    if (error)
        return error;
    if (f.StreamId == request->H2StreamId) {
        if (f.Type == H2_FRAME_HEADERS) {
            BOOL trailer = request->StatusLine != nullptr;
            if (sending && !trailer)
                InetNotify(request, INTERNET_STATUS_RECEIVING_RESPONSE, nullptr, 0);
            H2_BUF hblock = {0};
            const BYTE *frag = nullptr;
            DWORD frag_len = 0;
            error = ExtractHeaderBlockPayload(&f, &frag, &frag_len);
            if (!error)
                H2BufPut(&hblock, frag, frag_len);
            BOOL end_headers = (f.Flags & H2_FLAG_END_HEADERS) != 0;
            BOOL end_stream = (f.Flags & H2_FLAG_END_STREAM) != 0;
            InetFree(f.Payload);
            while (!error && !end_headers) {
                H2_FRAME cont;
                error = ReadFrame(conn, &cont, timeout);
                if (error)
                    break;
                if (cont.Type != H2_FRAME_CONTINUATION || cont.StreamId != request->H2StreamId ||
                    hblock.Len + cont.Length > H2_MAX_HEADER_BLOCK) {
                    InetFree(cont.Payload);
                    error = ERROR_HTTP_INVALID_SERVER_RESPONSE;
                    break;
                }
                H2BufPut(&hblock, cont.Payload, cont.Length);
                end_headers = (cont.Flags & H2_FLAG_END_HEADERS) != 0;
                InetFree(cont.Payload);
            }
            if (!error && hblock.Failed)
                error = ERROR_NOT_ENOUGH_MEMORY;
            if (!error)
                error = DecodeHeaderBlock(request, conn, hblock.Data, hblock.Len, trailer);
            DWORD total = hblock.Len;
            InetFree(hblock.Data);
            if (error)
                return error;
            if (end_stream)
                request->H2EndStream = TRUE;
            if (trailer)
                return ERROR_SUCCESS;
            InetNotify(request, INTERNET_STATUS_RESPONSE_RECEIVED, &total, sizeof(total));
            InetEtwResponseReceived(request);
            DWORD code = request->StatusCode;
            if (sending && code >= 100 && code < 200 && code != 101) {
                if (end_stream)
                    return ERROR_HTTP_INVALID_SERVER_RESPONSE;
                InetNotify(request, INTERNET_STATUS_INTERMEDIATE_RESPONSE, &code, sizeof(code));
                AcquireSRWLockExclusive(&request->Lock);
                InetHeadersClear(&request->Response);
                InetFree(request->StatusLine);
                InetFree(request->StatusText);
                InetFree(request->VersionText);
                request->StatusLine = request->StatusText = request->VersionText = nullptr;
                request->StatusCode = 0;
                ReleaseSRWLockExclusive(&request->Lock);
            }
            return ERROR_SUCCESS;
        }
        if (f.Type == H2_FRAME_DATA) {
            if (!request->StatusLine) {
                InetFree(f.Payload);
                return ERROR_HTTP_INVALID_SERVER_RESPONSE;
            }
            DWORD off = 0, pad = 0;
            if (f.Flags & H2_FLAG_PADDED) {
                if (f.Length < 1) {
                    InetFree(f.Payload);
                    return ERROR_HTTP_INVALID_SERVER_RESPONSE;
                }
                pad = f.Payload[off++];
            }
            if (off + pad > f.Length) {
                InetFree(f.Payload);
                return ERROR_HTTP_INVALID_SERVER_RESPONSE;
            }
            DWORD data_len = f.Length - off - pad;
            BOOL ok = !data_len || AppendH2Data(request, f.Payload + off, data_len);
            DWORD wire_len = f.Length;
            BOOL end_stream = (f.Flags & H2_FLAG_END_STREAM) != 0;
            InetFree(f.Payload);
            if (!ok)
                return ERROR_NOT_ENOUGH_MEMORY;
            if (end_stream) {
                request->H2EndStream = TRUE;
                /* An unfinished upload retires this connection. No more credit is needed. */
                if (sending)
                    return ERROR_SUCCESS;
            }
            if (wire_len) {
                conn->H2RecvConnConsumed += wire_len;
                if (conn->H2RecvConnConsumed >= H2_WINDOW_UPDATE_THRESHOLD) {
                    DWORD inc = conn->H2RecvConnConsumed;
                    conn->H2RecvConnConsumed = 0;
                    if ((error = SendWindowUpdate(conn, 0, inc, timeout)))
                        return error;
                }
                if (!end_stream) {
                    conn->H2RecvStreamConsumed += wire_len;
                    if (conn->H2RecvStreamConsumed >= H2_WINDOW_UPDATE_THRESHOLD) {
                        DWORD inc = conn->H2RecvStreamConsumed;
                        conn->H2RecvStreamConsumed = 0;
                        if ((error = SendWindowUpdate(conn, request->H2StreamId, inc, timeout)))
                            return error;
                    }
                }
            }
            return ERROR_SUCCESS;
        }
    }
    error = HandleControlFrame(request, conn, &f, timeout);
    InetFree(f.Payload);
    return error;
}

DWORD InetH2ReadHead(INET_OBJECT *request, DWORD timeout)
{
    if (!request->Conn || !request->H2StreamId)
        return ERROR_INTERNET_CONNECTION_ABORTED;
    if (request->StatusLine)
        return ERROR_SUCCESS;
    InetNotify(request, INTERNET_STATUS_RECEIVING_RESPONSE, nullptr, 0);
    while (!request->StatusLine) {
        DWORD error = ReadResponseFrame(request, timeout, FALSE);
        if (error)
            return error;
    }
    return ERROR_SUCCESS;
}

DWORD InetH2Available(INET_OBJECT *request, BOOL wait, DWORD *available, DWORD timeout)
{
    *available = 0;
    while (TRUE) {
        DWORD buffered = request->H2DataEnd - request->H2DataStart;
        if (buffered) {
            *available = buffered;
            return ERROR_SUCCESS;
        }
        if (request->H2EndStream) {
            request->BodyDone = TRUE;
            return ERROR_SUCCESS;
        }
        INET_CONN *conn = request->Conn;
        if (!conn)
            return ERROR_INTERNET_CONNECTION_ABORTED;
        if (!wait && !InetConnBuffered(conn))
            return ERROR_SUCCESS;
        DWORD error = ReadResponseFrame(request, timeout, FALSE);
        if (error)
            return error;
    }
}

DWORD InetH2Consume(INET_OBJECT *request, BYTE *buffer, DWORD size)
{
    DWORD count = request->H2DataEnd - request->H2DataStart;
    if (count > size)
        count = size;
    if (count) {
        memcpy(buffer, request->H2Data + request->H2DataStart, count);
        request->H2DataStart += count;
    }
    if (request->H2DataStart == request->H2DataEnd && request->H2EndStream)
        request->BodyDone = TRUE;
    return count;
}
