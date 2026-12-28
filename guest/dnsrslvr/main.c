#include "../dnsapi/dns_private.h"
#include <mime/afd.h>
#include <mime/netguid.h>
#include <mime/win32/winsock2.h>
#include <mime/win32/winsvc.h>
#include <mime/win32/rpc.h>
#include "dnsrslvr/dnsrslvr.h"

WINBASEAPI BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(
  LPCWSTR text, DWORD revision, PSECURITY_DESCRIPTOR *sd, PULONG size);
WINBASEAPI BOOL WINAPI OpenThreadToken(
  HANDLE thread, DWORD access, BOOL as_self, PHANDLE token);
WINBASEAPI BOOL WINAPI AccessCheck(
  PSECURITY_DESCRIPTOR sd, HANDLE token, DWORD desired, PVOID mapping,
  PVOID privileges, LPDWORD privileges_length, LPDWORD granted, LPBOOL status);

#define TOKEN_QUERY 0x0008
#define GLOBALS_REGISTER_STOP 24
#define ACCEPTED_CONTROLS \
  (SERVICE_ACCEPT_PARAMCHANGE | SERVICE_ACCEPT_NETBINDCHANGE | \
   SERVICE_ACCEPT_POWEREVENT)

typedef DWORD (WINAPI *REGISTER_STOP)(
  HANDLE *wait, const WCHAR *service, HANDLE event, void *callback,
  void *context, DWORD flags);

static void **g_globals;
static SERVICE_STATUS_HANDLE g_handle;
static SERVICE_STATUS g_status;
static PSECURITY_DESCRIPTOR g_access;
static HANDLE g_stop_event;
static HANDLE g_stop_wait;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
  (void)instance;
  (void)reason;
  (void)reserved;
  return TRUE;
}

void WINAPI SvchostPushServiceGlobals(void **globals)
{
  g_globals = globals;
}

void *WINAPI MIDL_user_allocate(size_t size)
{
  return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size ? size : 1);
}

void WINAPI MIDL_user_free(void *p)
{
  if (p) {
    HeapFree(GetProcessHeap(), 0, p);
  }
}

static DWORD WINAPI control_handler(
  DWORD control, DWORD event_type, LPVOID event_data, LPVOID context)
{
  (void)event_type;
  (void)event_data;
  (void)context;
  switch (control) {
    case SERVICE_CONTROL_PARAMCHANGE:
    case SERVICE_CONTROL_NETBINDADD:
    case SERVICE_CONTROL_NETBINDREMOVE:
    case SERVICE_CONTROL_NETBINDENABLE:
    case SERVICE_CONTROL_NETBINDDISABLE:
      DnsCacheInvalidateConfig(TRUE);
      SetServiceStatus(g_handle, &g_status);
      return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
    case SERVICE_CONTROL_POWEREVENT:
      SetServiceStatus(g_handle, &g_status);
      return NO_ERROR;
    default:
      return ERROR_CALL_NOT_IMPLEMENTED;
  }
}

static RPC_STATUS RPC_ENTRY lpc_only(RPC_IF_HANDLE interface, void *context)
{
  (void)interface;
  RPC_WSTR binding = nullptr;
  RPC_WSTR protseq = nullptr;
  BOOL lpc =
    RpcBindingToStringBindingW(context, &binding) == RPC_S_OK &&
    RpcStringBindingParseW(
      binding, nullptr, &protseq, nullptr, nullptr, nullptr) == RPC_S_OK &&
    protseq &&
    CompareStringW(
      0x409, NORM_IGNORECASE, (const WCHAR *)protseq, -1, L"ncalrpc", -1) ==
      CSTR_EQUAL;
  if (protseq) {
    RpcStringFreeW(&protseq);
  }
  if (binding) {
    RpcStringFreeW(&binding);
  }
  return lpc ? RPC_S_OK : ERROR_ACCESS_DENIED;
}

static BOOL caller_may(DWORD desired)
{
  static const DWORD mapping[4] = {0x20013, 0x20033, 0x20013, 0x20133};
  if (!g_access || RpcImpersonateClient(nullptr) != RPC_S_OK) {
    return FALSE;
  }
  HANDLE token = nullptr;
  BOOL ok = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token);
  RpcRevertToSelf();
  if (!ok) {
    return FALSE;
  }
  BYTE privileges[20];
  DWORD length = sizeof(privileges);
  DWORD granted = 0;
  BOOL allowed = FALSE;
  ok = AccessCheck(
    g_access, token, desired, (PVOID)mapping, privileges, &length, &granted,
    &allowed);
  CloseHandle(token);
  return ok && allowed;
}

/* --- NDR helpers --- */

typedef struct NDR_READER {
  const BYTE *buf;
  DWORD len;
  DWORD pos;
  BOOL err;
} NDR_READER;

typedef struct NDR_WRITER {
  BYTE *buf;
  DWORD len;
  DWORD cap;
  DWORD next_ref;
  BOOL err;
} NDR_WRITER;

static void ndr_r_align(NDR_READER *r, DWORD align)
{
  DWORD rem = r->pos & (align - 1);
  if (rem) {
    DWORD pad = align - rem;
    if (pad > r->len - r->pos) {
      r->err = TRUE;
      return;
    }
    r->pos += pad;
  }
}

static DWORD ndr_r_u32(NDR_READER *r)
{
  ndr_r_align(r, 4);
  if (r->err || r->len - r->pos < 4) {
    r->err = TRUE;
    return 0;
  }
  DWORD v = 0;
  memcpy(&v, r->buf + r->pos, 4);
  r->pos += 4;
  return v;
}

static WORD ndr_r_u16(NDR_READER *r)
{
  ndr_r_align(r, 2);
  if (r->err || r->len - r->pos < 2) {
    r->err = TRUE;
    return 0;
  }
  WORD v = 0;
  memcpy(&v, r->buf + r->pos, 2);
  r->pos += 2;
  return v;
}

static ULONGLONG ndr_r_u64(NDR_READER *r)
{
  ndr_r_align(r, 8);
  if (r->err || r->len - r->pos < 8) {
    r->err = TRUE;
    return 0;
  }
  ULONGLONG v = 0;
  memcpy(&v, r->buf + r->pos, 8);
  r->pos += 8;
  return v;
}

static WCHAR *ndr_r_up_wstring(NDR_READER *r)
{
  DWORD ref = ndr_r_u32(r);
  if (r->err || !ref) {
    return nullptr;
  }
  DWORD max_count = ndr_r_u32(r);
  DWORD offset = ndr_r_u32(r);
  DWORD actual = ndr_r_u32(r);
  (void)max_count;
  (void)offset;
  if (r->err || actual > 4096 || r->len - r->pos < actual * sizeof(WCHAR)) {
    r->err = TRUE;
    return nullptr;
  }
  WCHAR *out = DnsAllocate((actual + 1) * sizeof(WCHAR));
  if (!out) {
    r->err = TRUE;
    return nullptr;
  }
  if (actual) {
    memcpy(out, r->buf + r->pos, actual * sizeof(WCHAR));
    r->pos += actual * sizeof(WCHAR);
  }
  out[actual] = 0;
  return out;
}

static BOOL ndr_w_reserve(NDR_WRITER *w, DWORD add)
{
  if (w->err) {
    return FALSE;
  }
  if (w->len + add <= w->cap) {
    return TRUE;
  }
  DWORD next_cap = w->cap ? w->cap * 2 : 512;
  while (next_cap < w->len + add) {
    if (next_cap > (16u << 20)) {
      w->err = TRUE;
      return FALSE;
    }
    next_cap *= 2;
  }
  BYTE *next = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, next_cap);
  if (!next) {
    w->err = TRUE;
    return FALSE;
  }
  if (w->buf) {
    memcpy(next, w->buf, w->len);
    HeapFree(GetProcessHeap(), 0, w->buf);
  }
  w->buf = next;
  w->cap = next_cap;
  return TRUE;
}

static void ndr_w_free(NDR_WRITER *w)
{
  if (w->buf) {
    HeapFree(GetProcessHeap(), 0, w->buf);
    w->buf = nullptr;
  }
  w->len = 0;
  w->cap = 0;
}

static DWORD ndr_w_ref(NDR_WRITER *w)
{
  DWORD ref = w->next_ref;
  w->next_ref += 4;
  return ref;
}

static void ndr_w_align(NDR_WRITER *w, DWORD align)
{
  DWORD rem = w->len & (align - 1);
  if (rem) {
    DWORD pad = align - rem;
    if (!ndr_w_reserve(w, pad)) {
      return;
    }
    memset(w->buf + w->len, 0, pad);
    w->len += pad;
  }
}

static void ndr_w_bytes(NDR_WRITER *w, const void *src, DWORD count)
{
  if (!count || !ndr_w_reserve(w, count)) {
    return;
  }
  memcpy(w->buf + w->len, src, count);
  w->len += count;
}

static void ndr_w_zeros(NDR_WRITER *w, DWORD count)
{
  if (!count || !ndr_w_reserve(w, count)) {
    return;
  }
  memset(w->buf + w->len, 0, count);
  w->len += count;
}

static void ndr_w_u16(NDR_WRITER *w, WORD v)
{
  ndr_w_align(w, 2);
  ndr_w_bytes(w, &v, 2);
}

static void ndr_w_u32(NDR_WRITER *w, DWORD v)
{
  ndr_w_align(w, 4);
  ndr_w_bytes(w, &v, 4);
}

static void ndr_w_u64(NDR_WRITER *w, ULONGLONG v)
{
  ndr_w_align(w, 8);
  ndr_w_bytes(w, &v, 8);
}

static void ndr_w_wstring_utf8(NDR_WRITER *w, const char *utf8)
{
  const char *s = utf8 ? utf8 : "";
  int chars = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
  if (chars <= 0) {
    chars = 1;
  }
  WCHAR *wide = DnsAllocate((SIZE_T)chars * sizeof(WCHAR));
  if (!wide) {
    w->err = TRUE;
    return;
  }
  if (MultiByteToWideChar(CP_UTF8, 0, s, -1, wide, chars) <= 0) {
    wide[0] = 0;
    chars = 1;
  }
  ndr_w_u32(w, (DWORD)chars);
  ndr_w_u32(w, 0);
  ndr_w_u32(w, (DWORD)chars);
  ndr_w_bytes(w, wide, (DWORD)chars * sizeof(WCHAR));
  DnsRelease(wide);
}

static WORD rr_data_length(const DNS_RR *rr)
{
  switch (rr->type) {
    case DNS_TYPE_A:
      return 4;
    case DNS_TYPE_AAAA:
      return 16;
    case DNS_TYPE_NS:
    case DNS_TYPE_CNAME:
    case DNS_TYPE_PTR:
    case DNS_TYPE_MD:
    case DNS_TYPE_MF:
    case DNS_TYPE_MB:
    case DNS_TYPE_MG:
    case DNS_TYPE_MR:
    case DNS_TYPE_DNAME:
      return (WORD)sizeof(DNS_PTR_DATA);
    case DNS_TYPE_MX:
    case DNS_TYPE_AFSDB:
      return (WORD)sizeof(DNS_MX_DATA);
    case DNS_TYPE_SOA:
      return (WORD)sizeof(DNS_SOA_DATA);
    case DNS_TYPE_SRV:
      return (WORD)sizeof(DNS_SRV_DATA);
    case DNS_TYPE_HINFO:
    case DNS_TYPE_TXT:
      return (WORD)(offsetof(DNS_TXT_DATA, pStringArray) +
                    rr->count * sizeof(PVOID));
    default:
      return (WORD)(sizeof(DWORD) + rr->count);
  }
}

/* dnsapi checks the pointer and data flags before accepting RPC records. */
#define DNS_RPC_NESTED_DATA 0x1000
#define DNS_RPC_OWNER_NAME 0x2000
#define DNS_RPC_VARIABLE_DATA 0x4000

static void ndr_w_rr(NDR_WRITER *w, const DNS_RR *rr)
{
  DWORD flags = (rr->section & 3u) | ((DWORD)DnsCharSetUnicode << 3);
  if (rr->name)
    flags |= DNS_RPC_OWNER_NAME;
  if (rr->host || rr->admin)
    flags |= DNS_RPC_NESTED_DATA;
  if (rr->type == DNS_TYPE_TXT || rr->type == DNS_TYPE_HINFO)
    flags |= DNS_RPC_NESTED_DATA | DNS_RPC_VARIABLE_DATA;
  else if (rr->raw)
    flags |= DNS_RPC_VARIABLE_DATA;

  ndr_w_align(w, 8);
  ndr_w_u32(w, rr->next ? ndr_w_ref(w) : 0);
  ndr_w_u32(w, rr->name ? ndr_w_ref(w) : 0);
  ndr_w_u16(w, rr->type);
  ndr_w_u16(w, rr_data_length(rr));
  ndr_w_u32(w, flags);
  ndr_w_u32(w, rr->ttl);
  ndr_w_u32(w, 0);

  ndr_w_u16(w, rr->type);
  switch (rr->type) {
    case DNS_TYPE_A:
      ndr_w_align(w, 4);
      ndr_w_bytes(w, rr->ip, 4);
      break;
    case DNS_TYPE_AAAA:
      ndr_w_align(w, 8);
      ndr_w_bytes(w, rr->ip, 16);
      break;
    case DNS_TYPE_NS:
    case DNS_TYPE_CNAME:
    case DNS_TYPE_PTR:
    case DNS_TYPE_MD:
    case DNS_TYPE_MF:
    case DNS_TYPE_MB:
    case DNS_TYPE_MG:
    case DNS_TYPE_MR:
    case DNS_TYPE_DNAME:
      ndr_w_u32(w, rr->host ? ndr_w_ref(w) : 0);
      break;
    case DNS_TYPE_MX:
    case DNS_TYPE_AFSDB:
      ndr_w_u32(w, rr->host ? ndr_w_ref(w) : 0);
      ndr_w_u16(w, rr->preference);
      ndr_w_u16(w, 0);
      break;
    case DNS_TYPE_SOA:
      ndr_w_u32(w, rr->host ? ndr_w_ref(w) : 0);
      ndr_w_u32(w, rr->admin ? ndr_w_ref(w) : 0);
      for (int i = 0; i < 5; i++) {
        ndr_w_u32(w, rr->soa[i]);
      }
      break;
    case DNS_TYPE_SRV:
      ndr_w_u32(w, rr->host ? ndr_w_ref(w) : 0);
      ndr_w_u16(w, rr->preference);
      ndr_w_u16(w, rr->weight);
      ndr_w_u16(w, rr->port);
      ndr_w_u16(w, 0);
      break;
    default:
      ndr_w_u32(w, ndr_w_ref(w));
      break;
  }

  if (rr->next) {
    ndr_w_rr(w, rr->next);
  }
  if (rr->name) {
    ndr_w_wstring_utf8(w, rr->name);
  }

  switch (rr->type) {
    case DNS_TYPE_NS:
    case DNS_TYPE_CNAME:
    case DNS_TYPE_PTR:
    case DNS_TYPE_MD:
    case DNS_TYPE_MF:
    case DNS_TYPE_MB:
    case DNS_TYPE_MG:
    case DNS_TYPE_MR:
    case DNS_TYPE_DNAME:
    case DNS_TYPE_MX:
    case DNS_TYPE_AFSDB:
    case DNS_TYPE_SRV:
      if (rr->host) {
        ndr_w_wstring_utf8(w, rr->host);
      }
      break;
    case DNS_TYPE_SOA:
      if (rr->host) {
        ndr_w_wstring_utf8(w, rr->host);
      }
      if (rr->admin) {
        ndr_w_wstring_utf8(w, rr->admin);
      }
      break;
    case DNS_TYPE_HINFO:
    case DNS_TYPE_TXT:
      ndr_w_u32(w, rr->count);
      ndr_w_u32(w, rr->count);
      for (DWORD i = 0; i < rr->count; i++) {
        ndr_w_u32(w, (rr->strings && rr->strings[i]) ? ndr_w_ref(w) : 0);
      }
      for (DWORD i = 0; i < rr->count; i++) {
        if (rr->strings && rr->strings[i]) {
          ndr_w_wstring_utf8(w, rr->strings[i]);
        }
      }
      break;
    case DNS_TYPE_A:
    case DNS_TYPE_AAAA:
      break;
    default:
      ndr_w_u32(w, rr->count);
      ndr_w_u32(w, rr->count);
      if (rr->count && rr->raw) {
        ndr_w_bytes(w, rr->raw, rr->count);
      }
      break;
  }
}

static int ndr_send_reply(PRPC_MESSAGE m, NDR_WRITER *w)
{
  if (w->err) {
    ndr_w_free(w);
    RpcRaiseException(RPC_S_OUT_OF_MEMORY);
  }
  m->BufferLength = w->len;
  RPC_STATUS status = I_RpcGetBuffer(m);
  if (status != RPC_S_OK) {
    ndr_w_free(w);
    RpcRaiseException(status);
  }
  if (w->len) {
    memcpy(m->Buffer, w->buf, w->len);
  }
  ndr_w_free(w);
  return 1;
}

/* --- RPC hook opnums --- */

/* NDR32 puts the socket address after the server version and type. */
typedef struct {
  DWORD Version;
  DWORD Reserved[3];
  DWORD Type;
  BYTE Address[32];
  DWORD Pad;
} DNS_QUERY_SERVER_WIRE;

static int ndr_r_servers(NDR_READER *r, DNS_SERVER *servers)
{
  DWORD count = ndr_r_u32(r);
  DWORD ref = ndr_r_u32(r);
  if (!ref) {
    if (count) {
      r->err = TRUE;
    }
    return 0;
  }
  DWORD size = ndr_r_u32(r);
  ndr_r_align(r, 8);
  if (r->err || !count || count != size ||
      count > (r->len - r->pos) / sizeof(DNS_QUERY_SERVER_WIRE)) {
    r->err = TRUE;
    return 0;
  }

  int used = 0;
  for (DWORD i = 0; i < count && used < DNS_MAX_SERVERS; i++) {
    DNS_QUERY_SERVER_WIRE entry;
    memcpy(&entry, r->buf + r->pos + i * sizeof(entry), sizeof(entry));
    if (entry.Version != 1 || entry.Type != 1) {
      continue;
    }
    DNS_SERVER *server = &servers[used];
    memcpy(server->address, entry.Address, sizeof(entry.Address));
    SOCKADDR_IN *a = (SOCKADDR_IN *)server->address;
    if (a->sin_family != AF_INET && a->sin_family != AF_INET6) {
      continue;
    }
    server->length = a->sin_family == AF_INET ? sizeof(*a)
                                              : sizeof(SOCKADDR_IN6);
    if (!a->sin_port) {
      a->sin_port = htons(53);
    }
    used++;
  }
  r->pos += count * sizeof(DNS_QUERY_SERVER_WIRE);
  if (!used) {
    r->err = TRUE;
  }
  return used;
}

static void ndr_w_endpoint(NDR_WRITER *w, const DNS_ENDPOINT *endpoint)
{
  ndr_w_bytes(w, endpoint->address, sizeof(endpoint->address));
  ndr_w_u32(w, endpoint->length);
  ndr_w_zeros(w, 28);
}

static void ndr_w_message(NDR_WRITER *w, const DNS_ANSWER *answer)
{
  const BYTE *packet = answer->message;
  DWORD length = answer->message_length;
  if (!packet || length < 12 || length > 65535) {
    ndr_w_u32(w, 0);
    return;
  }

  /* The conformant byte count precedes the fixed part of RPC_MSG_BUF. */
  ndr_w_u32(w, ndr_w_ref(w));
  ndr_w_u32(w, length);
  ndr_w_endpoint(w, &answer->transport.remote);
  ndr_w_zeros(w, 8);
  ndr_w_endpoint(w, &answer->transport.local);
  ndr_w_u32(w, length);
  BYTE flags[7] = {answer->transport.tcp != FALSE};
  ndr_w_bytes(w, flags, sizeof(flags));
  ndr_w_u32(w, 0xffffffffu);
  ndr_w_u16(w, (WORD)length);

  /* Windows returns the four DNS section counts in host byte order. */
  ndr_w_bytes(w, packet, 4);
  for (int i = 4; i < 12; i += 2)
    ndr_w_u16(w, (WORD)((packet[i] << 8) | packet[i + 1]));
  ndr_w_bytes(w, packet + 12, length - 12);
}

static int hook_resolver_query(PRPC_MESSAGE m)
{
  NDR_READER r = {m->Buffer, m->BufferLength, 0, FALSE};
  WCHAR *wide_name = ndr_r_up_wstring(&r);
  WORD type = ndr_r_u16(&r);
  DWORD flags = ndr_r_u32(&r);
  DWORD flags2 = ndr_r_u32(&r);
  DWORD if_index = ndr_r_u32(&r);
  DNS_SERVER servers[DNS_MAX_SERVERS] = {};
  int count = ndr_r_servers(&r, servers);
  (void)flags2;
  (void)if_index;

  if (!count) {
    ndr_r_u32(&r);
  }
  ULONGLONG flags64 = ndr_r_u64(&r);

  DNS_ANSWER answer;
  memset(&answer, 0, sizeof(answer));
  DNS_STATUS status = ERROR_INVALID_PARAMETER;

  if (!r.err && wide_name && *wide_name) {
    int n = WideCharToMultiByte(
      CP_UTF8, 0, wide_name, -1, nullptr, 0, nullptr, nullptr);
    char *utf8 = n > 0 ? DnsAllocate((SIZE_T)n) : nullptr;
    if (!utf8) {
      status = ERROR_NOT_ENOUGH_MEMORY;
    }
    else {
      WideCharToMultiByte(CP_UTF8, 0, wide_name, -1, utf8, n, nullptr, nullptr);
      status = DnsLookup(
        utf8, type, flags | flags64, servers, count, nullptr, &answer);
      DnsRelease(utf8);
    }
  }
  if (wide_name) {
    DnsRelease(wide_name);
  }

  NDR_WRITER w = {.next_ref = 0x00020000u};
  ndr_w_u64(&w, flags64);
  if (answer.records) {
    ndr_w_u32(&w, ndr_w_ref(&w));
    ndr_w_rr(&w, answer.records);
  }
  else {
    ndr_w_u32(&w, 0);
  }
  ndr_w_align(&w, 4);
  ndr_w_zeros(&w, 8);
  ndr_w_u64(&w, 0);
  ndr_w_message(&w, &answer);
  ndr_w_u32(&w, (DWORD)status);
  DnsAnswerFree(&answer);
  return ndr_send_reply(m, &w);
}

static int hook_simple_op(PRPC_MESSAGE m)
{
  NDR_READER r = {m->Buffer, m->BufferLength, 0, FALSE};
  DWORD op = ndr_r_u32(&r);
  DWORD flags = ndr_r_u32(&r);
  WCHAR *adapter = ndr_r_up_wstring(&r);
  (void)flags;
  if (adapter) {
    DnsRelease(adapter);
  }

  DWORD status = ERROR_SUCCESS;
  if (r.err) {
    status = ERROR_INVALID_PARAMETER;
  }
  else if (!caller_may(op == 3 ? 1u : 0x20u)) {
    status = ERROR_ACCESS_DENIED;
  }
  else if (op == 1) {
    DnsCacheFlush(nullptr);
  }

  NDR_WRITER w = {.next_ref = 0x00020000u};
  ndr_w_u32(&w, status);
  return ndr_send_reply(m, &w);
}

static int hook_get_proxy_info(PRPC_MESSAGE m)
{
  NDR_WRITER w = {.next_ref = 0x00020000u};
  /* param 2 & 3: DNS_PROXY_INFORMATION { version=1, type=DIRECT, name=NULL } */
  ndr_w_u32(&w, 1);
  ndr_w_u32(&w, 0);
  ndr_w_u32(&w, 0);
  ndr_w_u32(&w, 1);
  ndr_w_u32(&w, 0);
  ndr_w_u32(&w, 0);
  ndr_w_u32(&w, 0);
  ndr_w_u32(&w, 0);
  ndr_w_u32(&w, ERROR_SUCCESS);
  return ndr_send_reply(m, &w);
}

typedef struct CACHE_KEY {
  char *name;
  WORD type;
} CACHE_KEY;

typedef struct CACHE_KEYS {
  CACHE_KEY *items;
  DWORD count;
  DWORD cap;
} CACHE_KEYS;

static void collect_cache_key(const char *name, WORD type, void *context)
{
  CACHE_KEYS *k = context;
  if (k->count >= 4096) {
    return;
  }
  if (k->count == k->cap) {
    DWORD next_cap = k->cap ? k->cap * 2 : 64;
    CACHE_KEY *next = HeapAlloc(
      GetProcessHeap(), HEAP_ZERO_MEMORY, next_cap * sizeof(CACHE_KEY));
    if (!next) {
      return;
    }
    if (k->items) {
      memcpy(next, k->items, k->count * sizeof(CACHE_KEY));
      HeapFree(GetProcessHeap(), 0, k->items);
    }
    k->items = next;
    k->cap = next_cap;
  }
  char *dup = DnsDuplicate(name);
  if (!dup) {
    return;
  }
  k->items[k->count].name = dup;
  k->items[k->count].type = type;
  k->count++;
}

static int hook_read_cache_records(PRPC_MESSAGE m)
{
  NDR_WRITER w = {.next_ref = 0x00020000u};
  if (!caller_may(2)) {
    ndr_w_u32(&w, 0);
    ndr_w_u32(&w, ERROR_ACCESS_DENIED);
    return ndr_send_reply(m, &w);
  }

  CACHE_KEYS keys = {};
  DnsCacheCheckNetworkChange();
  DnsCacheList(collect_cache_key, &keys);

  DNS_RR *head = nullptr;
  DNS_RR **tail = &head;
  for (DWORD i = 0; i < keys.count; i++) {
    DNS_ANSWER ans;
    memset(&ans, 0, sizeof(ans));
    if (DnsLookup(
          keys.items[i].name, keys.items[i].type, DNS_QUERY_NO_WIRE_QUERY,
          nullptr, 0, nullptr, &ans) == 0 && ans.records) {
      *tail = ans.records;
      while (*tail) {
        tail = &(*tail)->next;
      }
      ans.records = nullptr;
    }
    DnsAnswerFree(&ans);
    DnsRelease(keys.items[i].name);
  }
  if (keys.items) {
    HeapFree(GetProcessHeap(), 0, keys.items);
  }

  if (head) {
    ndr_w_u32(&w, ndr_w_ref(&w));
    ndr_w_rr(&w, head);
    DnsRrFree(head);
  }
  else {
    ndr_w_u32(&w, 0);
  }
  ndr_w_u32(&w, ERROR_SUCCESS);
  return ndr_send_reply(m, &w);
}

typedef struct {
  ULONG64 Luid;
  ULONG TunnelType;
  ULONG OperStatus;
  ULONG Ipv4Enabled;
  ULONG Ipv6Enabled;
  ULONG IfType;
  ULONG ZoneIndices[16];
  ULONG Pad;
} DNS_ADAPTER_QUERY_WIRE;

typedef struct {
  BYTE MaxSa[32];
  DWORD SockaddrLength;
  BYTE Reserved[28];
} DNS_ADDR_WIRE;

MIME_STATIC_ASSERT(sizeof(DNS_ADAPTER_QUERY_WIRE) == 96, "adapter query wire");
MIME_STATIC_ASSERT(sizeof(DNS_ADDR_WIRE) == 64, "dns addr wire");

typedef struct {
  char *suffix;
  char *search;
  const DNS_ADDR_WIRE *servers;
  DWORD server_count;
  DWORD ddns_enabled;
  DWORD register_suffix;
} ADAPTER_REPLY_ITEM;

static MIME_AFD_CONFIG *afd_read_config(void)
{
  static const WCHAR device[] = MIME_AFD_DEVICE;
  UNICODE_STRING name = {
    sizeof(device) - sizeof(WCHAR), sizeof(device), (PWSTR)device
  };
  OBJECT_ATTRIBUTES oa;
  InitializeObjectAttributes(&oa, &name, 0, nullptr, nullptr);
  IO_STATUS_BLOCK io;
  HANDLE afd = nullptr;
  if (!NT_SUCCESS(NtCreateFile(
        &afd, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &oa, &io, nullptr,
        0, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
        FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0))) {
    return nullptr;
  }
  MIME_AFD_CONFIG *config = nullptr;
  for (ULONG size = 65536; size <= (1u << 20) && !config; size *= 2) {
    MIME_AFD_CONFIG *c =
      HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
    if (!c)
      break;
    NTSTATUS status = NtDeviceIoControlFile(
      afd, nullptr, nullptr, nullptr, &io, IOCTL_AFD_CONFIG, nullptr, 0, c,
      size);
    if (NT_SUCCESS(status) && io.Information >= sizeof(*c) &&
        c->Size <= io.Information) {
      config = c;
    }
    else {
      HeapFree(GetProcessHeap(), 0, c);
      if (status != (NTSTATUS)0x80000005L)
        break;
    }
  }
  NtClose(afd);
  return config;
}

static const MIME_AFD_LINK *afd_links(const MIME_AFD_CONFIG *c)
{
  return (const MIME_AFD_LINK *)(c + 1);
}

static const MIME_AFD_LINK_ADDRESS *afd_addrs(const MIME_AFD_CONFIG *c)
{
  return (const MIME_AFD_LINK_ADDRESS *)(afd_links(c) + c->Links);
}

static const MIME_AFD_ROUTE *afd_routes(const MIME_AFD_CONFIG *c)
{
  return (const MIME_AFD_ROUTE *)(afd_addrs(c) + c->Addresses);
}

static BOOL afd_link_up(const MIME_AFD_CONFIG *c, ULONG index)
{
  for (ULONG i = 0; i < c->Links; i++) {
    const MIME_AFD_LINK *l = &afd_links(c)[i];
    if (l->Index == index) {
      return (l->Flags & MIME_AFD_IF_UP) &&
        (l->Flags & MIME_AFD_IF_RUNNING) &&
        !(l->Flags & MIME_AFD_IF_LOOPBACK);
    }
  }
  return FALSE;
}

static BOOL afd_has_default_route(const MIME_AFD_CONFIG *c, ULONG index)
{
  for (ULONG i = 0; i < c->Routes; i++) {
    if (afd_routes(c)[i].Index == index && !afd_routes(c)[i].Prefix)
      return TRUE;
  }
  return FALSE;
}

static BOOL afd_has_wide_addr(const MIME_AFD_CONFIG *c, ULONG index)
{
  for (ULONG i = 0; i < c->Addresses; i++) {
    const MIME_AFD_LINK_ADDRESS *a = &afd_addrs(c)[i];
    if (a->Index != index)
      continue;
    const BYTE *b = a->Address.Family == 2
      ? a->Address.Data + 2
      : a->Address.Data + 6;
    if (a->Address.Family == 2
        ? !(b[0] == 169 && b[1] == 254)
        : !(b[0] == 0xFE && (b[1] & 0xC0) == 0x80)) {
      return TRUE;
    }
  }
  return FALSE;
}

static BOOL afd_carries_dns(const MIME_AFD_CONFIG *c, ULONG index)
{
  if (!afd_link_up(c, index))
    return FALSE;
  if (afd_has_default_route(c, index))
    return TRUE;
  for (ULONG i = 0; i < c->Links; i++) {
    if (afd_link_up(c, afd_links(c)[i].Index) &&
        afd_has_default_route(c, afd_links(c)[i].Index)) {
      return FALSE;
    }
  }
  return afd_has_wide_addr(c, index);
}

static ULONG afd_link_of_luid(ULONG64 luid)
{
  ULONG number = (ULONG)(luid >> 24) & 0xFFFFFFu;
  return number >= 32768u ? number - 32768u : 0u;
}

static char *afd_suffix(const MIME_AFD_CONFIG *c)
{
  const char *from = c->Domain[0] ? c->Domain : c->Search;
  SIZE_T max_len = c->Domain[0] ? sizeof(c->Domain) : sizeof(c->Search);
  SIZE_T n = 0;
  while (n < max_len && from[n] && from[n] != ' ' && from[n] != ',' &&
         from[n] != '\t') {
    n++;
  }
  if (!n)
    return nullptr;
  char *out = DnsAllocate(n + 1);
  if (out) {
    memcpy(out, from, n);
    out[n] = 0;
  }
  return out;
}

static char *afd_search_csv(const MIME_AFD_CONFIG *c)
{
  SIZE_T raw_len = strnlen(c->Search, sizeof(c->Search));
  if (!raw_len)
    return nullptr;
  char *out = DnsAllocate(raw_len + 1);
  if (!out)
    return nullptr;
  SIZE_T pos = 0;
  BOOL need_sep = FALSE;
  for (SIZE_T i = 0; i < raw_len; i++) {
    char ch = c->Search[i];
    if (ch == ' ' || ch == '\t' || ch == ',' || ch == ';') {
      if (pos)
        need_sep = TRUE;
      continue;
    }
    if (need_sep) {
      out[pos++] = ',';
      need_sep = FALSE;
    }
    out[pos++] = ch;
  }
  out[pos] = 0;
  if (!pos) {
    DnsRelease(out);
    return nullptr;
  }
  return out;
}

static void afd_put_addr(DNS_ADDR_WIRE *dst, ULONG family, const BYTE *bytes,
                         ULONG scope)
{
  memset(dst, 0, sizeof(*dst));
  dst->MaxSa[0] = (BYTE)family;
  if (family == 2u) {
    memcpy(dst->MaxSa + 4, bytes, 4);
    dst->SockaddrLength = 16u;
  }
  else {
    memcpy(dst->MaxSa + 8, bytes, 16);
    memcpy(dst->MaxSa + 24, &scope, 4);
    dst->SockaddrLength = 28u;
  }
}

static DWORD afd_servers(const MIME_AFD_CONFIG *c, WORD family,
                         DNS_ADDR_WIRE *servers)
{
  DWORD count = 0;
  for (ULONG i = 0; i < c->Servers && i < MIME_AFD_MAX_DNS; i++) {
    const MIME_AFD_ADDRESS *a = &c->Server[i];
    if (family && a->Family != family)
      continue;
    if (a->Family == 2u) {
      afd_put_addr(&servers[count++], 2u, a->Data + 2, 0);
    }
    else if (a->Family == 23u) {
      ULONG scope;
      memcpy(&scope, a->Data + 22, sizeof(scope));
      afd_put_addr(&servers[count++], 23u, a->Data + 6, scope);
    }
  }
  return count;
}

static void ndr_w_servers(NDR_WRITER *w, const DNS_ADDR_WIRE *servers,
                          DWORD count)
{
  ndr_w_u32(w, count);
  ndr_w_u32(w, count);
  ndr_w_u32(w, count);
  ndr_w_zeros(w, 24);
  ndr_w_bytes(w, servers, count * sizeof(*servers));
}

/* NDR32 reserves a DWORD for each ignored list link. */
typedef struct {
  DWORD Links[2];
  DWORD Domain;
  DWORD HostName;
  DWORD SearchList;
  DWORD Settings[7];
  DWORD AdapterCount;
  DWORD MaxAdapterCount;
  DWORD Reserved[2];
  GUID Network;
} DNS_NETWORK_WIRE;

typedef struct {
  DWORD Name;
  DWORD Suffix;
  DWORD SearchList;
  DWORD SupplementalSearchList;
  DWORD LocalAddresses;
  DWORD Servers;
  DWORD IfIndex;
  DWORD Settings[12];
  GUID Network;
  DWORD Reserved[6];
} DNS_NETWORK_ADAPTER_WIRE;

MIME_STATIC_ASSERT(sizeof(DNS_NETWORK_WIRE) == 80, "dns network wire");
MIME_STATIC_ASSERT(sizeof(DNS_NETWORK_ADAPTER_WIRE) == 116, "dns adapter wire");

static void ndr_w_network(NDR_WRITER *w, const MIME_AFD_CONFIG *cfg)
{
  DNS_ADDR_WIRE servers[MIME_AFD_MAX_DNS];
  DWORD count = cfg ? afd_servers(cfg, 0, servers) : 0;
  const MIME_AFD_LINK **links = nullptr;
  DWORD adapters = 0;
  if (count) {
    links = DnsAllocate(cfg->Links * sizeof(*links));
    if (!links) {
      w->err = TRUE;
      return;
    }
    for (ULONG i = 0; i < cfg->Links; i++) {
      const MIME_AFD_LINK *link = &afd_links(cfg)[i];
      if (afd_carries_dns(cfg, link->Index))
        links[adapters++] = link;
    }
  }

  char host[256], domain[256];
  DWORD size = sizeof(domain);
  DnsHostName(host, sizeof(host));
  if (!GetComputerNameExA(ComputerNameDnsDomain, domain, &size))
    domain[0] = 0;
  char *suffix = adapters ? afd_suffix(cfg) : nullptr;
  ndr_w_u32(w, ndr_w_ref(w));
  ndr_w_u32(w, adapters);
  DNS_NETWORK_WIRE network = {
    .Domain = domain[0] ? ndr_w_ref(w) : 0,
    .HostName = ndr_w_ref(w),
    .AdapterCount = adapters,
    .MaxAdapterCount = adapters
  };
  ndr_w_bytes(w, &network, sizeof(network));
  for (DWORD i = 0; i < adapters; i++) {
    DNS_NETWORK_ADAPTER_WIRE adapter = {
      .Name = ndr_w_ref(w),
      .Suffix = suffix ? ndr_w_ref(w) : 0,
      .Servers = ndr_w_ref(w),
      .IfIndex = links[i]->Index
    };
    ndr_w_bytes(w, &adapter, sizeof(adapter));
  }

  /* All fixed adapter records precede the strings and address arrays. */
  if (domain[0])
    ndr_w_wstring_utf8(w, domain);
  ndr_w_wstring_utf8(w, host);
  for (DWORD i = 0; i < adapters; i++) {
    GUID guid;
    char name[39];
    MimeNetGuid(&guid, "adapter ", links[i]->Name);
    MimeNetGuidString(name, &guid);
    ndr_w_wstring_utf8(w, name);
    if (suffix)
      ndr_w_wstring_utf8(w, suffix);
    ndr_w_servers(w, servers, count);
  }
  DnsRelease(suffix);
  DnsRelease(links);
}

static int hook_get_config(PRPC_MESSAGE m)
{
  NDR_WRITER w = {.next_ref = 0x00020000u};
  MIME_AFD_CONFIG *cfg = afd_read_config();
  ndr_w_network(&w, cfg);
  if (cfg)
    HeapFree(GetProcessHeap(), 0, cfg);

  ndr_w_u32(&w, ndr_w_ref(&w));
  DWORD globals[107];
  memset(globals, 0, sizeof(globals));
  globals[4] = 86400;
  globals[5] = 900;
  globals[6] = 1;
  globals[7] = 1;
  ndr_w_bytes(&w, globals, sizeof(globals));
  return ndr_send_reply(m, &w);
}

static int hook_get_adapters_info(PRPC_MESSAGE m)
{
  NDR_READER r = {m->Buffer, m->BufferLength, 0, FALSE};
  WORD family = ndr_r_u16(&r);
  ULONGLONG flags = ndr_r_u64(&r);
  DWORD count = ndr_r_u32(&r);
  DWORD max_count = ndr_r_u32(&r);
  (void)max_count;
  if (r.err || count > 512u) {
    NDR_WRITER errw = {.next_ref = 0x00020000u};
    ndr_w_u32(&errw, 0);
    ndr_w_u32(&errw, ERROR_INVALID_PARAMETER);
    return ndr_send_reply(m, &errw);
  }
  if (!count) {
    NDR_WRITER emptyw = {.next_ref = 0x00020000u};
    ndr_w_u32(&emptyw, 0);
    ndr_w_u32(&emptyw, ERROR_SUCCESS);
    return ndr_send_reply(m, &emptyw);
  }
  const SIZE_T wire_elem = offsetof(DNS_ADAPTER_QUERY_WIRE, Pad);
  const SIZE_T wire_need =
    (SIZE_T)(count - 1) * sizeof(DNS_ADAPTER_QUERY_WIRE) + wire_elem;
  if (r.len - r.pos < wire_need) {
    NDR_WRITER errw = {.next_ref = 0x00020000u};
    ndr_w_u32(&errw, 0);
    ndr_w_u32(&errw, ERROR_INVALID_PARAMETER);
    return ndr_send_reply(m, &errw);
  }

  ADAPTER_REPLY_ITEM *items = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, count * sizeof(ADAPTER_REPLY_ITEM));
  if (!items) {
    NDR_WRITER oomw = {.next_ref = 0x00020000u};
    ndr_w_u32(&oomw, 0);
    ndr_w_u32(&oomw, ERROR_NOT_ENOUGH_MEMORY);
    return ndr_send_reply(m, &oomw);
  }

  MIME_AFD_CONFIG *cfg = afd_read_config();
  DNS_ADDR_WIRE servers[MIME_AFD_MAX_DNS], loopback[3];
  DWORD server_count = cfg ? afd_servers(cfg, family, servers) : 0;
  for (DWORD i = 0; i < count; i++) {
    DNS_ADAPTER_QUERY_WIRE q = {};
    memcpy(&q, r.buf + r.pos + (SIZE_T)i * sizeof(q), wire_elem);
    items[i].ddns_enabled = (q.Ipv4Enabled || q.Ipv6Enabled) ? 1u : 0u;
    ULONG link = afd_link_of_luid(q.Luid);
    if (!link) {
      if ((q.Luid >> 48) == 24u && q.Ipv6Enabled && !(flags & 0x8ull) &&
          family != 2u) {
        BYTE ip6[16] = {0xFE, 0xC0, 0, 0, 0, 0, 0xFF, 0xFF};
        for (BYTE k = 0; k < 3; k++) {
          ip6[15] = (BYTE)(k + 1);
          afd_put_addr(&loopback[k], 23u, ip6, 1u);
        }
        items[i].servers = loopback;
        items[i].server_count = 3u;
      }
      continue;
    }
    if (!cfg || !afd_carries_dns(cfg, link))
      continue;
    items[i].suffix = afd_suffix(cfg);
    if (flags & 0x8ull)
      continue;
    items[i].search = afd_search_csv(cfg);
    items[i].servers = servers;
    items[i].server_count = server_count;
  }
  if (cfg)
    HeapFree(GetProcessHeap(), 0, cfg);

  NDR_WRITER w = {.next_ref = 0x00020000u};
  ndr_w_u32(&w, ndr_w_ref(&w));
  ndr_w_u32(&w, count);
  for (DWORD i = 0; i < count; i++) {
    ndr_w_u32(&w, items[i].suffix ? ndr_w_ref(&w) : 0u);
    ndr_w_u32(&w, items[i].search ? ndr_w_ref(&w) : 0u);
    ndr_w_u32(&w, items[i].server_count ? ndr_w_ref(&w) : 0u);
    ndr_w_u32(&w, items[i].ddns_enabled);
    ndr_w_u32(&w, items[i].register_suffix);
  }
  for (DWORD i = 0; i < count; i++) {
    if (items[i].suffix)
      ndr_w_wstring_utf8(&w, items[i].suffix);
    if (items[i].search)
      ndr_w_wstring_utf8(&w, items[i].search);
    if (items[i].server_count)
      ndr_w_servers(&w, items[i].servers, items[i].server_count);
    if (items[i].suffix)
      DnsRelease(items[i].suffix);
    if (items[i].search)
      DnsRelease(items[i].search);
  }
  HeapFree(GetProcessHeap(), 0, items);
  ndr_w_u32(&w, ERROR_SUCCESS);
  return ndr_send_reply(m, &w);
}

static int dns_rpc_hook(PRPC_MESSAGE m)
{
  switch (m->ProcNum) {
    case 1:
      return hook_get_config(m);
    case 4:
      return hook_resolver_query(m);
    case 10:
      return hook_simple_op(m);
    case 11:
      return hook_get_proxy_info(m);
    case 23:
      return hook_get_adapters_info(m);
    case 31:
      return hook_read_cache_records(m);
    default:
      return 0;
  }
}

/* ------------------------------------------------------------------ windows' resolver interface */

typedef struct {
  DNS_RPC_CACHE_ENTRY *head;
  DNS_RPC_CACHE_ENTRY **tail;
  DWORD count;
  DWORD limit;
  BOOL failed;
} TABLE;

static void add_entry(const char *name, WORD type, void *context)
{
  TABLE *t = context;
  if (t->failed || t->count >= t->limit) {
    return;
  }
  int n = MultiByteToWideChar(CP_UTF8, 0, name, -1, nullptr, 0);
  DNS_RPC_CACHE_ENTRY *e = n > 0 ? MIDL_user_allocate(sizeof(*e)) : nullptr;
  WCHAR *wide = e ? MIDL_user_allocate((SIZE_T)n * sizeof(WCHAR)) : nullptr;
  if (!wide) {
    MIDL_user_free(e);
    t->failed = TRUE;
    return;
  }
  MultiByteToWideChar(CP_UTF8, 0, name, -1, wide, n);
  e->pszName = (unsigned short *)wide;
  e->wType = type;
  *t->tail = e;
  t->tail = &e->pNext;
  t->count++;
}

long WINAPI resolver_R_ReadCache_s(
  handle_t binding, long long flags, DNS_RPC_CACHE_ENTRY **table)
{
  (void)binding;
  *table = nullptr;
  if (!caller_may(2)) {
    return ERROR_ACCESS_DENIED;
  }
  DnsCacheCheckNetworkChange();
  TABLE t = {nullptr, &t.head, 0, (flags & 1) ? 0xFFFFFFFFu : 15000u, FALSE};
  DnsCacheList(add_entry, &t);
  if (t.failed) {
    while (t.head) {
      DNS_RPC_CACHE_ENTRY *next = t.head->pNext;
      MIDL_user_free(t.head->pszName);
      MIDL_user_free(t.head);
      t.head = next;
    }
    return ERROR_NOT_ENOUGH_MEMORY;
  }
  *table = t.head;
  return 0;
}

long WINAPI resolver_R_ResolverFlushCache_s(handle_t binding)
{
  (void)binding;
  if (!caller_may(0x20)) {
    return ERROR_ACCESS_DENIED;
  }
  DnsCacheFlush(nullptr);
  return 0;
}

long WINAPI resolver_R_ResolverFlushCacheEntry_s(
  handle_t binding, unsigned short *name)
{
  (void)binding;
  if (!name) {
    return ERROR_INVALID_PARAMETER;
  }
  if (!caller_may(0x20)) {
    return ERROR_ACCESS_DENIED;
  }
  int n = WideCharToMultiByte(
    CP_UTF8, 0, (const WCHAR *)name, -1, nullptr, 0, nullptr, nullptr);
  char *utf8 = n > 0 ? DnsAllocate((SIZE_T)n) : nullptr;
  if (!utf8) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }
  WideCharToMultiByte(
    CP_UTF8, 0, (const WCHAR *)name, -1, utf8, n, nullptr, nullptr);
  SIZE_T length = strlen(utf8);
  if (length > 1 && utf8[length - 1] == '.') {
    utf8[length - 1] = 0;
  }
  DnsCacheFlush(utf8);
  DnsRelease(utf8);
  return 0;
}

#define NOT_SERVED(name) \
  long WINAPI resolver_##name##_s(handle_t binding) \
  { \
    (void)binding; \
    return ERROR_CALL_NOT_IMPLEMENTED; \
  }

NOT_SERVED(R_ResolverGetConfig)
NOT_SERVED(R_ResolverQuery)
NOT_SERVED(R_DnsRegisterLocal)
NOT_SERVED(R_DnsDeRegisterLocal)
NOT_SERVED(R_DnsStartMulticastQuery)
NOT_SERVED(R_DnsGetMulticastData)
NOT_SERVED(R_DnsStopMulticastQuery)
NOT_SERVED(R_ResolverSimpleOp)
NOT_SERVED(R_DnsGetProxyInformation)
NOT_SERVED(R_DnsGetPolicyTableInfo)
NOT_SERVED(R_DnsSetConnectionPolicyInfo)
NOT_SERVED(R_DnsDeleteConnectionPolicyInfo)
NOT_SERVED(R_DnsGetSettings)
NOT_SERVED(R_DnsGetSettingsImpersonated)
NOT_SERVED(R_DnsSetSettings)
NOT_SERVED(R_DnsSetSettingsImpersonated)
NOT_SERVED(R_DnsGetInterfaceSettings)
NOT_SERVED(R_DnsGetInterfaceSettingsImpersonated)
NOT_SERVED(R_DnsSetInterfaceSettings)
NOT_SERVED(R_DnsSetInterfaceSettingsImpersonated)
NOT_SERVED(R_DnsGetAdaptersInfo)
NOT_SERVED(R_DnsSetNrptRules)
NOT_SERVED(R_DnsSetWellKnownServerProperty)
NOT_SERVED(R_DnsDeleteWellKnownServer)
NOT_SERVED(R_DnsGetWellKnownServerProperty)
NOT_SERVED(R_DnsGetWellKnownServers)
NOT_SERVED(R_DnsDeleteSettings)
NOT_SERVED(R_DnsGetDdrInfo)
NOT_SERVED(R_ReadCacheRecords)
NOT_SERVED(R_DnsGetNetworkServers)
NOT_SERVED(R_DnsZtNotifyDnscache)
NOT_SERVED(R_DnsGetZtFilterIds)
NOT_SERVED(R_DnsGetZtConfig)
NOT_SERVED(R_DnsGetZtTrustedServers)
NOT_SERVED(R_DnsGetZtRules)
NOT_SERVED(R_DnsGetZtClientCertConfig)
NOT_SERVED(R_DnsGetZtTrustedCa)
NOT_SERVED(R_DnsGetZtSettings)
NOT_SERVED(R_DnsUpdate)

/* ------------------------------------------------------------------ mime's lookups */

long WINAPI mimeresolver_MimeResolverLookup_s(
  handle_t binding, char *name, unsigned short type, long long options,
  byte *buffer, unsigned long size, unsigned long *needed)
{
  (void)binding;
  *needed = 0;
  if (!name)
    return ERROR_INVALID_PARAMETER;
  DNS_ANSWER answer;
  DNS_STATUS status = DnsLookup(
    name, type, (ULONGLONG)options, nullptr, 0, nullptr, &answer);
  DWORD packed = DnsRrPack(answer.records, buffer, size);
  DnsAnswerFree(&answer);
  *needed = packed;
  return packed > size ? ERROR_MORE_DATA : status;
}

/* ------------------------------------------------------------------ the service */

/* Rpc_Initialize: the endpoint's descriptor has no list, so it lets everyone in; the interfaces want privacy. */
static RPC_STATUS start_rpc(void)
{
  static BYTE open_sd[20] = {1, 0, 0x04, 0x80};
  RPC_STATUS status = RpcServerUseProtseqEpW(
    (RPC_WSTR)L"ncalrpc", RPC_C_PROTSEQ_MAX_REQS_DEFAULT,
    (RPC_WSTR)L"DNSResolver", open_sd);
  if (status == RPC_S_DUPLICATE_ENDPOINT) {
    status = RPC_S_OK;
  }
  const unsigned flags =
    RPC_IF_AUTOLISTEN | RPC_IF_ALLOW_SECURE_ONLY | RPC_IF_ALLOW_LOCAL_ONLY;
  resolver_hook = dns_rpc_hook;
  if (!status) {
    status = RpcServerRegisterIf3(
      resolver_s_ifspec, nullptr, nullptr, flags, 1234, (unsigned)-1,
      lpc_only, open_sd);
  }
  if (!status) {
    status = RpcServerRegisterIf3(
      mimeresolver_s_ifspec, nullptr, nullptr, flags, 1234, (unsigned)-1,
      lpc_only, open_sd);
  }
  return status;
}

static void report_stopped(DWORD error)
{
  g_status.dwCurrentState = SERVICE_STOPPED;
  g_status.dwControlsAccepted = 0;
  g_status.dwWin32ExitCode = error;
  g_status.dwCheckPoint = 0;
  g_status.dwWaitHint = 0;
  SetServiceStatus(g_handle, &g_status);
}

static void WINAPI stopped(void *context, BOOLEAN timed_out)
{
  (void)context;
  (void)timed_out;
  RpcServerUnregisterIf(mimeresolver_s_ifspec, nullptr, 1);
  RpcServerUnregisterIf(resolver_s_ifspec, nullptr, 1);
  report_stopped(0);
}

void WINAPI ServiceMain(DWORD argc, LPWSTR *argv)
{
  (void)argc;
  (void)argv;
  memset(&g_status, 0, sizeof(g_status));
  g_status.dwServiceType = SERVICE_WIN32_SHARE_PROCESS;
  g_status.dwCurrentState = SERVICE_START_PENDING;
  g_status.dwCheckPoint = 1;
  g_status.dwWaitHint = 5000;
  g_handle = RegisterServiceCtrlHandlerExW(
    L"Dnscache", control_handler, nullptr);
  if (!g_handle) {
    return;
  }
  SetServiceStatus(g_handle, &g_status);
  ConvertStringSecurityDescriptorToSecurityDescriptorW(
    L"O:BAG:BAD:(A;;GA;;;LS)(A;;GRGW;;;BA)(A;;GRGW;;;PU)"
    L"(A;;GRGW;;;NS)(A;;GRGW;;;NO)",
    1, &g_access, nullptr);
  DnsCacheEnabled = TRUE;
  g_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  DWORD status = g_stop_event ? start_rpc() : GetLastError();
  if (!status) {
    status = g_globals
      ? ((REGISTER_STOP)g_globals[GLOBALS_REGISTER_STOP])(
          &g_stop_wait, L"Dnscache", g_stop_event, (void *)stopped, nullptr,
          WT_EXECUTEONLYONCE)
      : ERROR_INVALID_DATA;
  }
  if (status) {
    report_stopped(status);
    return;
  }
  g_status.dwCurrentState = SERVICE_RUNNING;
  g_status.dwControlsAccepted = ACCEPTED_CONTROLS;
  g_status.dwCheckPoint = 0;
  g_status.dwWaitHint = 0;
  SetServiceStatus(g_handle, &g_status);
}
