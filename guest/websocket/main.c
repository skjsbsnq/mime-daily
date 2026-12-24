#include <mime/nt.h>
#include <mime/win32/winbase.h>
#include <rtl.h>

#define WS_MAGIC 0x5753434Bu
#define WS_MAX_SEND_QUEUE 16u
#define WS_MAX_HDRS 16u
#define WS_MAX_FRAME_BUF 65536u

typedef enum WS_ACTION {
  WS_ACTION_NO_ACTION = 0,
  WS_ACTION_SEND_TO_NETWORK = 1,
  WS_ACTION_INDICATE_SEND_COMPLETE = 2,
  WS_ACTION_RECEIVE_FROM_NETWORK = 3,
  WS_ACTION_INDICATE_RECEIVE_COMPLETE = 4
} WS_ACTION;

typedef enum WS_BUFFER_TYPE {
  WS_UTF8_MESSAGE_BUFFER_TYPE = 0x80000000u,
  WS_UTF8_FRAGMENT_BUFFER_TYPE = 0x80000001u,
  WS_BINARY_MESSAGE_BUFFER_TYPE = 0x80000002u,
  WS_BINARY_FRAGMENT_BUFFER_TYPE = 0x80000003u,
  WS_CLOSE_BUFFER_TYPE = 0x80000004u,
  WS_PING_PONG_BUFFER_TYPE = 0x80000005u,
  WS_UNSOLICITED_PONG_BUFFER_TYPE = 0x80000006u
} WS_BUFFER_TYPE;

typedef struct WS_PROPERTY {
  ULONG Type;
  PVOID pvValue;
  ULONG ulValueSize;
} WS_PROPERTY;

typedef struct WS_HTTP_HEADER {
  PCHAR pcName;
  ULONG ulNameLength;
  PCHAR pcValue;
  ULONG ulValueLength;
} WS_HTTP_HEADER;

typedef union WS_BUFFER {
  struct {
    PBYTE pbBuffer;
    ULONG ulBufferLength;
  } Data;
  struct {
    PBYTE pbReason;
    ULONG ulReasonLength;
    USHORT usStatus;
  } CloseStatus;
} WS_BUFFER;

typedef struct WS_SEND_ITEM {
  BOOL Active;
  BOOL SentToNet;
  WS_BUFFER_TYPE BufType;
  PVOID Context;
  BYTE *WireBuf;
  ULONG WireLen;
} WS_SEND_ITEM;

typedef struct WS_CLIENT_OBJ {
  DWORD Magic;
  SRWLOCK Lock;
  BOOL Aborted;
  BOOL HandshakeDone;
  ULONG RecvBufSize;
  ULONG SendBufSize;
  ULONG DisableMasking;
  CHAR ClientKeyB64[32];
  CHAR ExpectedAcceptB64[32];
  CHAR Subprotocol[128];
  WS_HTTP_HEADER ReqHeaders[6];
  CHAR ReqHeaderBuf[512];
  WS_SEND_ITEM SendQueue[WS_MAX_SEND_QUEUE];
  ULONG SendHead;
  ULONG SendCount;
  BOOL RecvPending;
  BOOL RecvNetPending;
  PVOID RecvContext;
  BYTE *RecvWireBuf;
  ULONG RecvWireCap;
  ULONG RecvWireLen;
  WS_BUFFER_TYPE RecvOutType;
  BYTE *RecvOutBuf;
  ULONG RecvOutLen;
} WS_CLIENT_OBJ;

static const CHAR g_b64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static ULONG ws_b64_encode(const BYTE *in, ULONG len, CHAR *out) {
  ULONG i = 0;
  ULONG o = 0;
  while (i < len) {
    ULONG a = in[i++];
    ULONG b = i < len ? in[i++] : 0;
    ULONG c = i < len ? in[i++] : 0;
    ULONG v = (a << 16) | (b << 8) | c;
    out[o++] = g_b64[(v >> 18) & 0x3Fu];
    out[o++] = g_b64[(v >> 12) & 0x3Fu];
    out[o++] = (i > len + 1u) ? '=' : g_b64[(v >> 6) & 0x3Fu];
    out[o++] = (i > len) ? '=' : g_b64[v & 0x3Fu];
  }
  if (len % 3u == 1u) {
    out[o - 2u] = '=';
    out[o - 1u] = '=';
  }
  else if (len % 3u == 2u) {
    out[o - 1u] = '=';
  }
  out[o] = 0;
  return o;
}

static UINT32 ws_rol32(UINT32 v, UINT32 bits) {
  return (v << bits) | (v >> (32u - bits));
}

static void ws_sha1(const BYTE *data, ULONG len, BYTE out[20]) {
  UINT32 h0 = 0x67452301u;
  UINT32 h1 = 0xEFCDAB89u;
  UINT32 h2 = 0x98BADCFEu;
  UINT32 h3 = 0x10325476u;
  UINT32 h4 = 0xC3D2E1F0u;

  BYTE blk[128];
  memset(blk, 0, sizeof(blk));
  ULONG pos = 0;
  while (pos + 64u <= len) {
    UINT32 w[80];
    for (int i = 0; i < 16; i++) {
      const BYTE *p = data + pos + i * 4;
      w[i] = ((UINT32)p[0] << 24) | ((UINT32)p[1] << 16) |
             ((UINT32)p[2] << 8) | (UINT32)p[3];
    }
    for (int i = 16; i < 80; i++) {
      w[i] = ws_rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1u);
    }
    UINT32 a = h0, b = h1, c = h2, d = h3, e = h4;
    for (int i = 0; i < 80; i++) {
      UINT32 f, k;
      if (i < 20) {
        f = (b & c) | ((~b) & d);
        k = 0x5A827999u;
      }
      else if (i < 40) {
        f = b ^ c ^ d;
        k = 0x6ED9EBA1u;
      }
      else if (i < 60) {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8F1BBCDCu;
      }
      else {
        f = b ^ c ^ d;
        k = 0xCA62C1D6u;
      }
      UINT32 t = ws_rol32(a, 5u) + f + e + k + w[i];
      e = d;
      d = c;
      c = ws_rol32(b, 30u);
      b = a;
      a = t;
    }
    h0 += a;
    h1 += b;
    h2 += c;
    h3 += d;
    h4 += e;
    pos += 64u;
  }

  ULONG rem = len - pos;
  memcpy(blk, data + pos, rem);
  blk[rem] = 0x80u;
  ULONG total_blks = (rem + 9u <= 64u) ? 1u : 2u;
  UINT64 bit_len = (UINT64)len * 8u;
  ULONG end = total_blks * 64u;
  for (int i = 0; i < 8; i++) {
    blk[end - 1u - i] = (BYTE)(bit_len >> (i * 8));
  }

  for (ULONG bidx = 0; bidx < total_blks; bidx++) {
    UINT32 w[80];
    const BYTE *base = blk + bidx * 64u;
    for (int i = 0; i < 16; i++) {
      const BYTE *p = base + i * 4;
      w[i] = ((UINT32)p[0] << 24) | ((UINT32)p[1] << 16) |
             ((UINT32)p[2] << 8) | (UINT32)p[3];
    }
    for (int i = 16; i < 80; i++) {
      w[i] = ws_rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1u);
    }
    UINT32 a = h0, b = h1, c = h2, d = h3, e = h4;
    for (int i = 0; i < 80; i++) {
      UINT32 f, k;
      if (i < 20) {
        f = (b & c) | ((~b) & d);
        k = 0x5A827999u;
      }
      else if (i < 40) {
        f = b ^ c ^ d;
        k = 0x6ED9EBA1u;
      }
      else if (i < 60) {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8F1BBCDCu;
      }
      else {
        f = b ^ c ^ d;
        k = 0xCA62C1D6u;
      }
      UINT32 t = ws_rol32(a, 5u) + f + e + k + w[i];
      e = d;
      d = c;
      c = ws_rol32(b, 30u);
      b = a;
      a = t;
    }
    h0 += a;
    h1 += b;
    h2 += c;
    h3 += d;
    h4 += e;
  }

  UINT32 hs[5] = { h0, h1, h2, h3, h4 };
  for (int i = 0; i < 5; i++) {
    out[i * 4 + 0] = (BYTE)(hs[i] >> 24);
    out[i * 4 + 1] = (BYTE)(hs[i] >> 16);
    out[i * 4 + 2] = (BYTE)(hs[i] >> 8);
    out[i * 4 + 3] = (BYTE)(hs[i]);
  }
}

static BOOL ws_ieq_n(const CHAR *a, ULONG alen, const CHAR *b) {
  ULONG blen = 0;
  while (b[blen]) {
    blen++;
  }
  if (alen != blen) {
    return FALSE;
  }
  for (ULONG i = 0; i < alen; i++) {
    CHAR ca = a[i];
    CHAR cb = b[i];
    if (ca >= 'A' && ca <= 'Z') {
      ca = (CHAR)(ca + ('a' - 'A'));
    }
    if (cb >= 'A' && cb <= 'Z') {
      cb = (CHAR)(cb + ('a' - 'A'));
    }
    if (ca != cb) {
      return FALSE;
    }
  }
  return TRUE;
}

static WS_CLIENT_OBJ *ws_valid(HANDLE h) {
  if (!h) {
    return NULL;
  }
  WS_CLIENT_OBJ *obj = (WS_CLIENT_OBJ *)h;
  if (obj->Magic != WS_MAGIC) {
    return NULL;
  }
  return obj;
}

__declspec(dllexport) HRESULT WINAPI WebSocketCreateClientHandle(
    const WS_PROPERTY *properties, ULONG property_count, HANDLE *out_handle) {
  if (!out_handle) {
    return (HRESULT)0x80070057u;
  }
  *out_handle = NULL;

  WS_CLIENT_OBJ *obj = (WS_CLIENT_OBJ *)HeapAlloc(
      GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(WS_CLIENT_OBJ));
  if (!obj) {
    return (HRESULT)0x8007000Eu;
  }

  obj->Magic = WS_MAGIC;
  InitializeSRWLock(&obj->Lock);
  obj->RecvBufSize = 4096u;
  obj->SendBufSize = 4096u;

  for (ULONG i = 0; i < property_count && properties; i++) {
    if (properties[i].Type == 0 && properties[i].pvValue &&
        properties[i].ulValueSize == sizeof(ULONG)) {
      obj->RecvBufSize = *(const ULONG *)properties[i].pvValue;
    }
    else if (properties[i].Type == 1u && properties[i].pvValue &&
             properties[i].ulValueSize == sizeof(ULONG)) {
      obj->SendBufSize = *(const ULONG *)properties[i].pvValue;
    }
    else if (properties[i].Type == 2u && properties[i].pvValue &&
             properties[i].ulValueSize == sizeof(ULONG)) {
      obj->DisableMasking = *(const ULONG *)properties[i].pvValue;
    }
  }

  *out_handle = (HANDLE)obj;
  return S_OK;
}

__declspec(dllexport) HRESULT WINAPI WebSocketBeginClientHandshake(
    HANDLE handle, const PSTR *subprotocols, ULONG subprotocol_count,
    const PSTR *extensions, ULONG extension_count,
    const WS_HTTP_HEADER *initial_headers, ULONG initial_header_count,
    WS_HTTP_HEADER **additional_headers, ULONG *additional_header_count) {
  (void)extensions;
  (void)extension_count;
  (void)initial_headers;
  (void)initial_header_count;

  WS_CLIENT_OBJ *obj = ws_valid(handle);
  if (!obj || !additional_headers || !additional_header_count) {
    return (HRESULT)0x80070057u;
  }

  BYTE nonce[16];
  UINT64 tick = GetTickCount64() ^
      ((UINT64)(ULONG_PTR)obj * 0x9E3779B97F4A7C15ULL);
  for (int i = 0; i < 16; i++) {
    tick = tick * 6364136223846793005ULL + 1442695040888963407ULL;
    nonce[i] = (BYTE)(tick >> 56);
  }

  AcquireSRWLockExclusive(&obj->Lock);
  ULONG klen = ws_b64_encode(nonce, 16u, obj->ClientKeyB64);

  static const CHAR guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
  CHAR concat[96];
  memcpy(concat, obj->ClientKeyB64, klen);
  memcpy(concat + klen, guid, 36u);
  BYTE sha[20];
  ws_sha1((const BYTE *)concat, klen + 36u, sha);
  ws_b64_encode(sha, 20u, obj->ExpectedAcceptB64);

  ULONG hcnt = 0;
  obj->ReqHeaders[hcnt].pcName = "Connection";
  obj->ReqHeaders[hcnt].ulNameLength = 10u;
  obj->ReqHeaders[hcnt].pcValue = "Upgrade";
  obj->ReqHeaders[hcnt].ulValueLength = 7u;
  hcnt++;

  obj->ReqHeaders[hcnt].pcName = "Upgrade";
  obj->ReqHeaders[hcnt].ulNameLength = 7u;
  obj->ReqHeaders[hcnt].pcValue = "websocket";
  obj->ReqHeaders[hcnt].ulValueLength = 9u;
  hcnt++;

  obj->ReqHeaders[hcnt].pcName = "Sec-WebSocket-Version";
  obj->ReqHeaders[hcnt].ulNameLength = 21u;
  obj->ReqHeaders[hcnt].pcValue = "13";
  obj->ReqHeaders[hcnt].ulValueLength = 2u;
  hcnt++;

  obj->ReqHeaders[hcnt].pcName = "Sec-WebSocket-Key";
  obj->ReqHeaders[hcnt].ulNameLength = 17u;
  obj->ReqHeaders[hcnt].pcValue = obj->ClientKeyB64;
  obj->ReqHeaders[hcnt].ulValueLength = klen;
  hcnt++;

  if (subprotocols && subprotocol_count > 0 && subprotocols[0]) {
    ULONG pos = 0;
    for (ULONG i = 0;
         i < subprotocol_count && pos + 2u < sizeof(obj->Subprotocol);
         i++) {
      if (i > 0 && pos + 2u < sizeof(obj->Subprotocol)) {
        obj->Subprotocol[pos++] = ',';
        obj->Subprotocol[pos++] = ' ';
      }
      const CHAR *s = subprotocols[i];
      while (s && *s && pos + 1u < sizeof(obj->Subprotocol)) {
        obj->Subprotocol[pos++] = *s++;
      }
    }
    obj->Subprotocol[pos] = 0;
    obj->ReqHeaders[hcnt].pcName = "Sec-WebSocket-Protocol";
    obj->ReqHeaders[hcnt].ulNameLength = 22u;
    obj->ReqHeaders[hcnt].pcValue = obj->Subprotocol;
    obj->ReqHeaders[hcnt].ulValueLength = pos;
    hcnt++;
  }

  *additional_headers = obj->ReqHeaders;
  *additional_header_count = hcnt;
  ReleaseSRWLockExclusive(&obj->Lock);
  return S_OK;
}

__declspec(dllexport) HRESULT WINAPI WebSocketEndClientHandshake(
    HANDLE handle, const WS_HTTP_HEADER *response_headers,
    ULONG response_header_count, ULONG *selected_extensions,
    ULONG *selected_extension_count, ULONG *selected_subprotocol) {
  (void)selected_extensions;

  WS_CLIENT_OBJ *obj = ws_valid(handle);
  if (!obj || !response_headers || response_header_count == 0) {
    return (HRESULT)0x80070057u;
  }

  BOOL got_upgrade = FALSE;
  BOOL got_conn = FALSE;
  BOOL got_accept = FALSE;

  AcquireSRWLockExclusive(&obj->Lock);
  ULONG expected_len = 0;
  while (obj->ExpectedAcceptB64[expected_len]) {
    expected_len++;
  }

  for (ULONG i = 0; i < response_header_count; i++) {
    const WS_HTTP_HEADER *h = &response_headers[i];
    if (!h->pcName || !h->pcValue) {
      continue;
    }
    if (ws_ieq_n(h->pcName, h->ulNameLength, "Upgrade") &&
        ws_ieq_n(h->pcValue, h->ulValueLength, "websocket")) {
      got_upgrade = TRUE;
    }
    else if (ws_ieq_n(h->pcName, h->ulNameLength, "Connection") &&
             ws_ieq_n(h->pcValue, h->ulValueLength, "Upgrade")) {
      got_conn = TRUE;
    }
    else if (ws_ieq_n(h->pcName, h->ulNameLength, "Sec-WebSocket-Accept")) {
      if (h->ulValueLength == expected_len &&
          memcmp(h->pcValue, obj->ExpectedAcceptB64, expected_len) == 0) {
        got_accept = TRUE;
      }
    }
  }

  if (!got_upgrade || !got_conn || !got_accept) {
    ReleaseSRWLockExclusive(&obj->Lock);
    return (HRESULT)0x80000018u;
  }

  obj->HandshakeDone = TRUE;
  if (selected_extension_count) {
    *selected_extension_count = 0;
  }
  if (selected_subprotocol) {
    *selected_subprotocol = 0;
  }
  ReleaseSRWLockExclusive(&obj->Lock);
  return S_OK;
}

__declspec(dllexport) HRESULT WINAPI WebSocketSend(
    HANDLE handle, WS_BUFFER_TYPE buf_type, const WS_BUFFER *buffer,
    PVOID context) {
  WS_CLIENT_OBJ *obj = ws_valid(handle);
  if (!obj) {
    return (HRESULT)0x80070057u;
  }

  AcquireSRWLockExclusive(&obj->Lock);
  if (obj->Aborted) {
    ReleaseSRWLockExclusive(&obj->Lock);
    return (HRESULT)0x80004004u;
  }
  if (obj->SendCount >= WS_MAX_SEND_QUEUE) {
    ReleaseSRWLockExclusive(&obj->Lock);
    return (HRESULT)0x8000000Eu;
  }

  BYTE opcode = 0x82u;
  const BYTE *payload = NULL;
  ULONG plen = 0;
  BYTE close_payload[128];

  if (buf_type == WS_UTF8_MESSAGE_BUFFER_TYPE) {
    opcode = 0x81u;
  }
  else if (buf_type == WS_UTF8_FRAGMENT_BUFFER_TYPE) {
    opcode = 0x01u;
  }
  else if (buf_type == WS_BINARY_MESSAGE_BUFFER_TYPE) {
    opcode = 0x82u;
  }
  else if (buf_type == WS_BINARY_FRAGMENT_BUFFER_TYPE) {
    opcode = 0x02u;
  }
  else if (buf_type == WS_CLOSE_BUFFER_TYPE) {
    opcode = 0x88u;
  }
  else if (buf_type == WS_PING_PONG_BUFFER_TYPE ||
           buf_type == WS_UNSOLICITED_PONG_BUFFER_TYPE) {
    opcode = 0x8Au;
  }

  if (buf_type == WS_CLOSE_BUFFER_TYPE && buffer) {
    USHORT st = buffer->CloseStatus.usStatus;
    close_payload[0] = (BYTE)(st >> 8);
    close_payload[1] = (BYTE)(st & 0xFFu);
    ULONG rlen = buffer->CloseStatus.ulReasonLength;
    if (rlen > 123u) {
      rlen = 123u;
    }
    if (rlen > 0 && buffer->CloseStatus.pbReason) {
      memcpy(close_payload + 2u, buffer->CloseStatus.pbReason, rlen);
    }
    payload = close_payload;
    plen = 2u + rlen;
  }
  else if (buffer) {
    payload = buffer->Data.pbBuffer;
    plen = buffer->Data.ulBufferLength;
  }

  ULONG hdr_len = 2u + (plen >= 126u ? (plen <= 65535u ? 2u : 8u) : 0u);
  BOOL masked = (obj->DisableMasking == 0);
  if (masked) {
    hdr_len += 4u;
  }

  BYTE *wire = (BYTE *)HeapAlloc(GetProcessHeap(), 0, hdr_len + plen);
  if (!wire) {
    ReleaseSRWLockExclusive(&obj->Lock);
    return (HRESULT)0x8007000Eu;
  }

  ULONG pos = 0;
  wire[pos++] = opcode;
  BYTE mask_bit = masked ? 0x80u : 0u;
  if (plen < 126u) {
    wire[pos++] = (BYTE)(mask_bit | plen);
  }
  else if (plen <= 65535u) {
    wire[pos++] = (BYTE)(mask_bit | 126u);
    wire[pos++] = (BYTE)(plen >> 8);
    wire[pos++] = (BYTE)(plen & 0xFFu);
  }
  else {
    wire[pos++] = (BYTE)(mask_bit | 127u);
    wire[pos++] = 0;
    wire[pos++] = 0;
    wire[pos++] = 0;
    wire[pos++] = 0;
    wire[pos++] = (BYTE)(plen >> 24);
    wire[pos++] = (BYTE)(plen >> 16);
    wire[pos++] = (BYTE)(plen >> 8);
    wire[pos++] = (BYTE)(plen);
  }

  BYTE mkey[4] = { 0x37u, 0xFAu, 0x21u, 0x3Du };
  if (masked) {
    UINT32 t = (UINT32)GetTickCount64() ^ (UINT32)(ULONG_PTR)wire;
    mkey[0] = (BYTE)(t);
    mkey[1] = (BYTE)(t >> 8);
    mkey[2] = (BYTE)(t >> 16);
    mkey[3] = (BYTE)(t >> 24);
    memcpy(wire + pos, mkey, 4u);
    pos += 4u;
  }

  for (ULONG i = 0; i < plen && payload; i++) {
    wire[pos + i] = masked ? (BYTE)(payload[i] ^ mkey[i & 3u]) : payload[i];
  }

  ULONG slot = (obj->SendHead + obj->SendCount) % WS_MAX_SEND_QUEUE;
  obj->SendQueue[slot].Active = TRUE;
  obj->SendQueue[slot].SentToNet = FALSE;
  obj->SendQueue[slot].BufType = buf_type;
  obj->SendQueue[slot].Context = context;
  obj->SendQueue[slot].WireBuf = wire;
  obj->SendQueue[slot].WireLen = hdr_len + plen;
  obj->SendCount++;
  ReleaseSRWLockExclusive(&obj->Lock);
  return S_OK;
}

__declspec(dllexport) HRESULT WINAPI WebSocketReceive(
    HANDLE handle, const WS_BUFFER *buffer, PVOID context) {
  (void)buffer;

  WS_CLIENT_OBJ *obj = ws_valid(handle);
  if (!obj) {
    return (HRESULT)0x80070057u;
  }

  AcquireSRWLockExclusive(&obj->Lock);
  if (obj->Aborted) {
    ReleaseSRWLockExclusive(&obj->Lock);
    return (HRESULT)0x80004004u;
  }
  if (!obj->RecvWireBuf) {
    ULONG cap = obj->RecvBufSize >= 1024u ? obj->RecvBufSize : 4096u;
    obj->RecvWireBuf = (BYTE *)HeapAlloc(GetProcessHeap(), 0, cap);
    if (!obj->RecvWireBuf) {
      ReleaseSRWLockExclusive(&obj->Lock);
      return (HRESULT)0x8007000Eu;
    }
    obj->RecvWireCap = cap;
  }
  obj->RecvPending = TRUE;
  obj->RecvNetPending = TRUE;
  obj->RecvContext = context;
  obj->RecvWireLen = 0;
  ReleaseSRWLockExclusive(&obj->Lock);
  return S_OK;
}

__declspec(dllexport) HRESULT WINAPI WebSocketGetAction(
    HANDLE handle, ULONG action_queue, WS_BUFFER *data_buffers,
    ULONG *data_buffer_count, WS_ACTION *action, WS_BUFFER_TYPE *buf_type,
    PVOID *application_context, PVOID *action_context) {
  WS_CLIENT_OBJ *obj = ws_valid(handle);
  if (!obj || !data_buffer_count || !action || !buf_type || !action_context) {
    return (HRESULT)0x80070057u;
  }

  *action = WS_ACTION_NO_ACTION;
  *buf_type = WS_BINARY_MESSAGE_BUFFER_TYPE;
  *action_context = NULL;
  if (application_context) {
    *application_context = NULL;
  }

  AcquireSRWLockExclusive(&obj->Lock);
  if ((action_queue & 1u) && obj->SendCount > 0) {
    WS_SEND_ITEM *item = &obj->SendQueue[obj->SendHead];
    if (!item->SentToNet) {
      if (data_buffers && *data_buffer_count >= 1u) {
        data_buffers[0].Data.pbBuffer = item->WireBuf;
        data_buffers[0].Data.ulBufferLength = item->WireLen;
        *data_buffer_count = 1u;
      }
      else {
        *data_buffer_count = 0;
      }
      *action = WS_ACTION_SEND_TO_NETWORK;
      *buf_type = item->BufType;
      *action_context = (PVOID)(ULONG_PTR)1u;
      ReleaseSRWLockExclusive(&obj->Lock);
      return S_OK;
    }
    *data_buffer_count = 0;
    *action = WS_ACTION_INDICATE_SEND_COMPLETE;
    *buf_type = item->BufType;
    if (application_context) {
      *application_context = item->Context;
    }
    *action_context = (PVOID)(ULONG_PTR)2u;
    ReleaseSRWLockExclusive(&obj->Lock);
    return S_OK;
  }

  if ((action_queue & 2u) && obj->RecvPending) {
    if (obj->RecvNetPending) {
      if (data_buffers && *data_buffer_count >= 1u) {
        data_buffers[0].Data.pbBuffer = obj->RecvWireBuf;
        data_buffers[0].Data.ulBufferLength = obj->RecvWireCap;
        *data_buffer_count = 1u;
      }
      else {
        *data_buffer_count = 0;
      }
      *action = WS_ACTION_RECEIVE_FROM_NETWORK;
      *action_context = (PVOID)(ULONG_PTR)3u;
      ReleaseSRWLockExclusive(&obj->Lock);
      return S_OK;
    }
    if (data_buffers && *data_buffer_count >= 1u) {
      data_buffers[0].Data.pbBuffer = obj->RecvOutBuf;
      data_buffers[0].Data.ulBufferLength = obj->RecvOutLen;
      *data_buffer_count = 1u;
    }
    else {
      *data_buffer_count = 0;
    }
    *action = WS_ACTION_INDICATE_RECEIVE_COMPLETE;
    *buf_type = obj->RecvOutType;
    if (application_context) {
      *application_context = obj->RecvContext;
    }
    *action_context = (PVOID)(ULONG_PTR)4u;
    ReleaseSRWLockExclusive(&obj->Lock);
    return S_OK;
  }

  *data_buffer_count = 0;
  ReleaseSRWLockExclusive(&obj->Lock);
  return S_OK;
}

__declspec(dllexport) void WINAPI WebSocketCompleteAction(
    HANDLE handle, PVOID action_context, ULONG bytes_transferred) {
  WS_CLIENT_OBJ *obj = ws_valid(handle);
  if (!obj) {
    return;
  }

  ULONG kind = (ULONG)(ULONG_PTR)action_context;
  AcquireSRWLockExclusive(&obj->Lock);
  if (kind == 1u && obj->SendCount > 0) {
    obj->SendQueue[obj->SendHead].SentToNet = TRUE;
  }
  else if (kind == 2u && obj->SendCount > 0) {
    WS_SEND_ITEM *item = &obj->SendQueue[obj->SendHead];
    if (item->WireBuf) {
      HeapFree(GetProcessHeap(), 0, item->WireBuf);
      item->WireBuf = NULL;
    }
    item->Active = FALSE;
    obj->SendHead = (obj->SendHead + 1u) % WS_MAX_SEND_QUEUE;
    obj->SendCount--;
  }
  else if (kind == 3u && obj->RecvPending) {
    obj->RecvNetPending = FALSE;
    obj->RecvWireLen = bytes_transferred;
    if (bytes_transferred >= 2u && obj->RecvWireBuf) {
      BYTE op = obj->RecvWireBuf[0] & 0x0Fu;
      BOOL fin = (obj->RecvWireBuf[0] & 0x80u) != 0;
      ULONG plen = obj->RecvWireBuf[1] & 0x7Fu;
      ULONG off = 2u;
      if (plen == 126u && bytes_transferred >= 4u) {
        plen = ((ULONG)obj->RecvWireBuf[2] << 8) | obj->RecvWireBuf[3];
        off = 4u;
      }
      if (off + plen > bytes_transferred) {
        plen = bytes_transferred - off;
      }
      obj->RecvOutBuf = obj->RecvWireBuf + off;
      obj->RecvOutLen = plen;
      if (op == 1u) {
        obj->RecvOutType = fin ? WS_UTF8_MESSAGE_BUFFER_TYPE
                               : WS_UTF8_FRAGMENT_BUFFER_TYPE;
      }
      else if (op == 8u) {
        obj->RecvOutType = WS_CLOSE_BUFFER_TYPE;
      }
      else {
        obj->RecvOutType = fin ? WS_BINARY_MESSAGE_BUFFER_TYPE
                               : WS_BINARY_FRAGMENT_BUFFER_TYPE;
      }
    }
    else {
      obj->RecvOutBuf = obj->RecvWireBuf;
      obj->RecvOutLen = 0;
      obj->RecvOutType = WS_CLOSE_BUFFER_TYPE;
    }
  }
  else if (kind == 4u) {
    obj->RecvPending = FALSE;
  }
  ReleaseSRWLockExclusive(&obj->Lock);
}

__declspec(dllexport) void WINAPI WebSocketAbortHandle(HANDLE handle) {
  WS_CLIENT_OBJ *obj = ws_valid(handle);
  if (!obj) {
    return;
  }

  AcquireSRWLockExclusive(&obj->Lock);
  obj->Aborted = TRUE;
  obj->RecvPending = FALSE;
  ReleaseSRWLockExclusive(&obj->Lock);
}

__declspec(dllexport) void WINAPI WebSocketDeleteHandle(HANDLE handle) {
  WS_CLIENT_OBJ *obj = ws_valid(handle);
  if (!obj) {
    return;
  }

  for (ULONG i = 0; i < WS_MAX_SEND_QUEUE; i++) {
    if (obj->SendQueue[i].WireBuf) {
      HeapFree(GetProcessHeap(), 0, obj->SendQueue[i].WireBuf);
    }
  }
  if (obj->RecvWireBuf) {
    HeapFree(GetProcessHeap(), 0, obj->RecvWireBuf);
  }
  obj->Magic = 0;
  HeapFree(GetProcessHeap(), 0, obj);
}

__declspec(dllexport) HRESULT WINAPI WebSocketGetGlobalProperty(
    ULONG type, PVOID value, ULONG *size) {
  if (!value || !size || *size < sizeof(ULONG)) {
    return (HRESULT)0x80070057u;
  }

  if (type == 0) {
    *(ULONG *)value = 13u;
    *size = sizeof(ULONG);
    return S_OK;
  }
  if (type == 1u) {
    *(ULONG *)value = 30000u;
    *size = sizeof(ULONG);
    return S_OK;
  }
  return (HRESULT)0x80070057u;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(instance);
  }
  return TRUE;
}
