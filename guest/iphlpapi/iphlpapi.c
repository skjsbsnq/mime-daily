/*
 * iphlpapi, the ip helper. adapters are the host's network interfaces, read from the socket driver, plus the
 * software loopback windows always has. every call works on a snapshot taken at most every half second.
 */
#include "private.h"
#include <mime/netguid.h>

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    return TRUE;
}

/* ------------------------------------------------------------------ socket driver */

static SRWLOCK device_lock = SRWLOCK_INIT;
static HANDLE device;

HANDLE IphDevice(void)
{
    AcquireSRWLockExclusive(&device_lock);
    if (!device) {
        UNICODE_STRING name = RTL_CONSTANT_STRING(MIME_AFD_DEVICE);
        OBJECT_ATTRIBUTES oa;
        InitializeObjectAttributes(&oa, &name, 0, nullptr, nullptr);
        IO_STATUS_BLOCK io;
        HANDLE h;
        if (NT_SUCCESS(NtCreateFile(&h, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &oa, &io, nullptr, 0,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, 0, nullptr, 0)))
            device = h;
    }
    HANDLE h = device;
    ReleaseSRWLockExclusive(&device_lock);
    return h;
}

NTSTATUS IphDeviceControl(ULONG code, void *output, ULONG out_len, ULONG_PTR *information)
{
    HANDLE h = IphDevice();
    if (!h)
        return STATUS_UNSUCCESSFUL;
    IO_STATUS_BLOCK io;
    io.Status = STATUS_PENDING;
    io.Information = 0;
    NTSTATUS status = NtDeviceIoControlFile(h, nullptr, nullptr, nullptr, &io, code, nullptr, 0, output, out_len);
    *information = io.Information;
    return status;
}

/* ------------------------------------------------------------------ helpers */

BOOL IphValidFamily(ADDRESS_FAMILY family)
{
    return family == AF_UNSPEC || family == AF_INET || family == AF_INET6;
}

BOOL IphFamilyWanted(ULONG family, ADDRESS_FAMILY f)
{
    return family == AF_UNSPEC || family == f;
}

SIZE_T IphSockaddrSize(ADDRESS_FAMILY family)
{
    return family == AF_INET ? sizeof(SOCKADDR_IN) : sizeof(SOCKADDR_IN6);
}

void IphSockaddr(SOCKADDR_INET *sa, ADDRESS_FAMILY family, const BYTE *bytes, ULONG scope)
{
    memset(sa, 0, sizeof(*sa));
    if (family == AF_INET) {
        sa->Ipv4.sin_family = AF_INET;
        memcpy(&sa->Ipv4.sin_addr, bytes, 4);
    } else {
        sa->Ipv6.sin6_family = AF_INET6;
        memcpy(&sa->Ipv6.sin6_addr, bytes, 16);
        sa->Ipv6.sin6_scope_id = scope;
    }
}

/* the scope level of an address: 1 interface, 2 link, 5 site, 14 global. */
int IphAddressScope(ADDRESS_FAMILY family, const BYTE *bytes)
{
    if (family == AF_INET) {
        if (bytes[0] == 127 || (bytes[0] == 169 && bytes[1] == 254))
            return 2;
        return 14;
    }
    if (bytes[0] == 0xFF)
        return bytes[1] & 0xF;
    static const BYTE loopback[16] = {[15] = 1};
    if (!memcmp(bytes, loopback, 16) || (bytes[0] == 0xFE && (bytes[1] & 0xC0) == 0x80))
        return 2;
    if (bytes[0] == 0xFE && (bytes[1] & 0xC0) == 0xC0)
        return 5;
    return 14;
}

ULONG IphZone(const IPH_ADAPTER *a, ADDRESS_FAMILY family, const BYTE *bytes)
{
    static const BYTE loopback[16] = {[15] = 1};
    if (family != AF_INET6 || !memcmp(bytes, loopback, 16))
        return 0;
    return a->zones[IphAddressScope(family, bytes)];
}

void IphIpv4String(char *out, const BYTE *b)
{
    _snprintf(out, 16, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
}

ULONG IphIpv4Mask(UINT8 prefix)
{
    ULONG host = prefix >= 32 ? 0xFFFFFFFFu : prefix ? ~((1u << (32 - prefix)) - 1) : 0;
    return ((host >> 24) & 0xFF) | ((host >> 8) & 0xFF00) | ((host << 8) & 0xFF0000) | (host << 24);
}

ULONG IphTableSize(ULONG rows, ULONG row, BOOL grow)
{
    if (grow)
        rows += rows / 8 < 10 ? 10 : rows / 8;
    return rows * row + 12;
}

DWORD IphCheckTable(ULONG rows, ULONG row, const void *table, PULONG size)
{
    if (!table || *size < IphTableSize(rows, row, FALSE)) {
        *size = IphTableSize(rows, row, TRUE);
        return ERROR_INSUFFICIENT_BUFFER;
    }
    return NO_ERROR;
}

const IPH_ADAPTER *IphAdapterByIndex(const IPH_SNAPSHOT *s, ULONG index)
{
    for (ULONG i = 0; i < s->adapter_count; i++)
        if (s->adapters[i].index == index)
            return &s->adapters[i];
    return nullptr;
}

const IPH_ADAPTER *IphAdapterByLuid(const IPH_SNAPSHOT *s, const NET_LUID *luid)
{
    for (ULONG i = 0; i < s->adapter_count; i++)
        if (s->adapters[i].luid.Value == luid->Value)
            return &s->adapters[i];
    return nullptr;
}

BOOL IphFamilyEnabled(const IPH_ADAPTER *a, ADDRESS_FAMILY family)
{
    return family == AF_INET ? a->ipv4 : a->ipv6;
}

/* windows' automatic interface metric for a link speed. */
static ULONG speed_metric(ULONG64 speed)
{
    static const struct {
        ULONG64 speed;
        ULONG metric;
    } table[] = {
        {200000000000ull, 5}, {80000000000ull, 10}, {20000000000ull, 15}, {4000000000ull, 20},
        {500000000ull, 25},   {200000000ull, 30},   {80000000ull, 35},    {20000000ull, 40},
        {4000000ull, 45},     {500000ull, 50},
    };
    if (!speed)
        return 25;
    for (SIZE_T i = 0; i < RTL_NUMBER_OF(table); i++)
        if (speed >= table[i].speed)
            return table[i].metric;
    return 55;
}

static void widen(WCHAR *out, SIZE_T count, const char *s)
{
    SIZE_T i = 0;
    for (; s[i] && i + 1 < count; i++)
        out[i] = (BYTE)s[i];
    out[i] = 0;
}

static void append_number(WCHAR *out, SIZE_T count, const WCHAR *prefix, ULONG n)
{
    SIZE_T i = 0;
    for (; prefix[i] && i + 1 < count; i++)
        out[i] = prefix[i];
    if (n > 1 && i + 4 < count) {
        WCHAR digits[12];
        int d = 0;
        for (ULONG v = n; v; v /= 10)
            digits[d++] = (WCHAR)(L'0' + v % 10);
        while (d && i + 1 < count)
            out[i++] = digits[--d];
    }
    out[i] = 0;
}

/* ------------------------------------------------------------------ snapshot */

static const BYTE loopback6[16] = {[15] = 1};
static const BYTE loopback4[4] = {127, 0, 0, 1};

static ULONG64 now_filetime(void)
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return ((ULONG64)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

static LARGE_INTEGER module_time;

static void add_loopback(IPH_SNAPSHOT *s)
{
    IPH_ADAPTER *a = &s->adapters[s->adapter_count++];
    a->index = LOOPBACK_INDEX;
    a->luid.Info.IfType = IF_TYPE_SOFTWARE_LOOPBACK;
    /* every windows machine has its own loopback guid, this one is mime's. */
    static const GUID guid = {0x2D6A9B3C, 0x5B0E, 0x11F0, {0x8E, 0x5B, 0x80, 0x6E, 0x6F, 0x6E, 0x69, 0x63}};
    a->guid = guid;
    MimeNetGuidString(a->name, &a->guid);
    widen(a->alias, RTL_NUMBER_OF(a->alias), "Loopback Pseudo-Interface 1");
    widen(a->description, RTL_NUMBER_OF(a->description), "Software Loopback Interface 1");
    strcpy(a->host, "lo");
    a->type = IF_TYPE_SOFTWARE_LOOPBACK;
    a->mtu = 0xFFFFFFFF;
    a->speed = 1073741824ull;
    a->admin_up = a->up = TRUE;
    a->ipv4 = a->ipv6 = TRUE;
    a->metric = LOOPBACK_METRIC;
    for (int i = 1; i < 14; i++)
        a->zones[i] = LOOPBACK_INDEX;
}

static IPH_ADDRESS *new_address(IPH_SNAPSHOT *s, ADDRESS_FAMILY family, const BYTE *bytes, ULONG scope, UINT8 prefix)
{
    IPH_ADDRESS *a = &s->addresses[s->address_count++];
    memset(a, 0, sizeof(*a));
    a->family = family;
    memcpy(a->bytes, bytes, family == AF_INET ? 4 : 16);
    a->scope = scope;
    a->prefix = prefix;
    a->valid = a->preferred = INFINITE_LIFETIME;
    a->dad = IpDadStatePreferred;
    return a;
}

static void add_route(IPH_SNAPSHOT *s, ULONG index, ADDRESS_FAMILY family, const BYTE *destination, UINT8 prefix,
                      const BYTE *next_hop, ULONG next_scope, ULONG metric, NL_ROUTE_PROTOCOL protocol,
                      NL_ROUTE_ORIGIN origin, BOOLEAN loopback)
{
    SIZE_T length = family == AF_INET ? 4 : 16;
    BYTE masked[16] = {};
    memcpy(masked, destination, length);
    for (SIZE_T i = 0; i < length; i++) {
        int bits = prefix - (int)i * 8;
        masked[i] &= bits >= 8 ? 0xFF : bits <= 0 ? 0 : (BYTE)(0xFF << (8 - bits));
    }
    static const BYTE zero[16];
    if (!next_hop)
        next_hop = zero;
    for (ULONG i = 0; i < s->route_count; i++) {
        IPH_ROUTE *r = &s->routes[i];
        if (r->family == family && r->index == index && r->prefix == prefix && !memcmp(r->destination, masked, 16) &&
            !memcmp(r->next_hop, next_hop, length))
            return;
    }
    IPH_ROUTE *r = &s->routes[s->route_count++];
    memset(r, 0, sizeof(*r));
    r->family = family;
    memcpy(r->destination, masked, 16);
    r->prefix = prefix;
    memcpy(r->next_hop, next_hop, length);
    r->next_scope = next_scope;
    r->index = index;
    r->metric = metric;
    r->protocol = protocol;
    r->origin = origin;
    r->loopback = loopback;
    r->immortal = protocol == MIB_IPPROTO_LOCAL || origin == NlroManual;
}

static void add_multicast(IPH_SNAPSHOT *s, const IPH_ADAPTER *a, ADDRESS_FAMILY family, const BYTE *bytes)
{
    for (ULONG i = 0; i < s->multicast_count; i++) {
        const IPH_ADDRESS *m = &s->multicasts[i];
        if (m->index == a->index && m->family == family && !memcmp(m->bytes, bytes, family == AF_INET ? 4 : 16))
            return;
    }
    IPH_ADDRESS *m = &s->multicasts[s->multicast_count++];
    memset(m, 0, sizeof(*m));
    m->family = family;
    memcpy(m->bytes, bytes, family == AF_INET ? 4 : 16);
    m->index = a->index;
    m->scope = IphZone(a, family, bytes);
}

/* the address origin and state windows would show for a host address. */
static void classify(IPH_ADDRESS *a)
{
    BOOL dynamic = a->flags & MIME_AFD_ADDR_DYNAMIC;
    if (a->family == AF_INET) {
        if (a->bytes[0] == 169 && a->bytes[1] == 254) {
            a->prefix_origin = IpPrefixOriginWellKnown;
            a->suffix_origin = IpSuffixOriginRandom;
        } else {
            a->prefix_origin = dynamic ? IpPrefixOriginDhcp : IpPrefixOriginManual;
            a->suffix_origin = dynamic ? IpSuffixOriginDhcp : IpSuffixOriginManual;
        }
    } else if (a->bytes[0] == 0xFE && (a->bytes[1] & 0xC0) == 0x80) {
        a->prefix_origin = IpPrefixOriginWellKnown;
        a->suffix_origin = IpSuffixOriginLinkLayerAddress;
    } else if (a->flags & MIME_AFD_ADDR_TEMPORARY) {
        a->prefix_origin = IpPrefixOriginRouterAdvertisement;
        a->suffix_origin = IpSuffixOriginRandom;
    } else if (dynamic && a->prefix == 128) {
        a->prefix_origin = IpPrefixOriginDhcp;
        a->suffix_origin = IpSuffixOriginDhcp;
    } else if (dynamic) {
        a->prefix_origin = IpPrefixOriginRouterAdvertisement;
        a->suffix_origin = IpSuffixOriginLinkLayerAddress;
    } else {
        a->prefix_origin = IpPrefixOriginManual;
        a->suffix_origin = IpSuffixOriginManual;
    }
    a->dad = a->flags & MIME_AFD_ADDR_TENTATIVE    ? IpDadStateTentative
             : a->flags & MIME_AFD_ADDR_DEPRECATED ? IpDadStateDeprecated
                                                   : IpDadStatePreferred;
    a->eligible = a->dad == IpDadStatePreferred && a->suffix_origin != IpSuffixOriginRandom &&
                  IphAddressScope(a->family, a->bytes) > 2;
}

typedef struct {
  BYTE v4_server[4];
  BOOL has_v4;
  BYTE v6_server[16];
  ULONG v6_scope;
  BOOL has_v6;
  ULONG lease;
  ULONG64 obtained;
  ULONG64 expires;
} IPH_ADAPTER_DHCP;

typedef struct {
  IPH_SNAPSHOT pub;
  IPH_ADAPTER_DHCP *dhcp;
} IPH_SNAPSHOT_EX;

typedef struct {
  ULONG TitleIndex;
  ULONG Type;
  ULONG DataLength;
  UCHAR Data[1];
} IPH_REG_PARTIAL;

#define IPH_KEY_VALUE_PARTIAL_INFO 2

static HANDLE reg_open_key(const WCHAR *path)
{
  SIZE_T len = wcslen(path);
  UNICODE_STRING u = {
    (USHORT)(len * sizeof(WCHAR)),
    (USHORT)((len + 1) * sizeof(WCHAR)),
    (PWSTR)path,
  };
  OBJECT_ATTRIBUTES oa;
  InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
  HANDLE key = nullptr;
  if (!NT_SUCCESS(NtOpenKey(&key, KEY_QUERY_VALUE, &oa))) {
    return nullptr;
  }

  return key;
}

static BOOL reg_read_dword(HANDLE key, const WCHAR *name, ULONG *out)
{
  SIZE_T len = wcslen(name);
  UNICODE_STRING u = {
    (USHORT)(len * sizeof(WCHAR)),
    (USHORT)((len + 1) * sizeof(WCHAR)),
    (PWSTR)name,
  };
  BYTE buf[sizeof(IPH_REG_PARTIAL) + sizeof(ULONG)];
  ULONG got = 0;
  NTSTATUS st = NtQueryValueKey(
    key, &u, IPH_KEY_VALUE_PARTIAL_INFO, buf, sizeof(buf), &got
  );
  if (!NT_SUCCESS(st)) {
    return FALSE;
  }

  const IPH_REG_PARTIAL *info = (const IPH_REG_PARTIAL *)buf;
  if (info->Type != REG_DWORD || info->DataLength < sizeof(ULONG)) {
    return FALSE;
  }

  memcpy(out, info->Data, sizeof(ULONG));
  return TRUE;
}

static BOOL reg_read_sz(
  HANDLE key,
  const WCHAR *name,
  WCHAR *out,
  SIZE_T count
)
{
  SIZE_T len = wcslen(name);
  UNICODE_STRING u = {
    (USHORT)(len * sizeof(WCHAR)),
    (USHORT)((len + 1) * sizeof(WCHAR)),
    (PWSTR)name,
  };
  BYTE buf[sizeof(IPH_REG_PARTIAL) + 256];
  ULONG got = 0;
  NTSTATUS st = NtQueryValueKey(
    key, &u, IPH_KEY_VALUE_PARTIAL_INFO, buf, sizeof(buf), &got
  );
  if (!NT_SUCCESS(st)) {
    return FALSE;
  }

  const IPH_REG_PARTIAL *info = (const IPH_REG_PARTIAL *)buf;
  if (info->Type != REG_SZ || info->DataLength < sizeof(WCHAR)) {
    return FALSE;
  }

  SIZE_T chars = info->DataLength / sizeof(WCHAR);
  if (chars >= count) {
    chars = count - 1;
  }

  memcpy(out, info->Data, chars * sizeof(WCHAR));
  out[chars] = 0;
  return out[0] != 0;
}

static BOOL reg_read_binary(
  HANDLE key,
  const WCHAR *name,
  BYTE *out,
  ULONG capacity,
  ULONG *length
)
{
  SIZE_T len = wcslen(name);
  UNICODE_STRING u = {
    (USHORT)(len * sizeof(WCHAR)),
    (USHORT)((len + 1) * sizeof(WCHAR)),
    (PWSTR)name,
  };
  BYTE buf[sizeof(IPH_REG_PARTIAL) + 64];
  ULONG got = 0;
  NTSTATUS st = NtQueryValueKey(
    key, &u, IPH_KEY_VALUE_PARTIAL_INFO, buf, sizeof(buf), &got
  );
  if (!NT_SUCCESS(st)) {
    return FALSE;
  }

  const IPH_REG_PARTIAL *info = (const IPH_REG_PARTIAL *)buf;
  if (info->Type != REG_BINARY || info->DataLength > capacity) {
    return FALSE;
  }

  memcpy(out, info->Data, info->DataLength);
  *length = info->DataLength;
  return TRUE;
}

static BOOL parse_ipv4_w(const WCHAR *s, BYTE out[4])
{
  if (!s || !*s) {
    return FALSE;
  }

  BYTE tmp[4] = {};
  const WCHAR *p = s;
  for (int i = 0; i < 4; i++) {
    if (*p < L'0' || *p > L'9') {
      return FALSE;
    }

    ULONG v = 0;
    while (*p >= L'0' && *p <= L'9') {
      v = v * 10u + (ULONG)(*p - L'0');
      if (v > 255u) {
        return FALSE;
      }

      p++;
    }

    tmp[i] = (BYTE)v;
    if (i < 3) {
      if (*p != L'.') {
        return FALSE;
      }

      p++;
    }
  }

  if (*p != 0 || !(tmp[0] | tmp[1] | tmp[2] | tmp[3])) {
    return FALSE;
  }

  memcpy(out, tmp, 4);
  return TRUE;
}

static int hex_digit_w(WCHAR c)
{
  if (c >= L'0' && c <= L'9') {
    return c - L'0';
  }
  else if (c >= L'a' && c <= L'f') {
    return c - L'a' + 10;
  }
  else if (c >= L'A' && c <= L'F') {
    return c - L'A' + 10;
  }

  return -1;
}

static BOOL parse_ipv6_w(const WCHAR *s, BYTE out[16])
{
  if (!s || !*s) {
    return FALSE;
  }

  USHORT head[8] = {};
  USHORT tail[8] = {};
  int head_n = 0;
  int tail_n = 0;
  BOOL split = FALSE;
  const WCHAR *p = s;

  if (p[0] == L':' && p[1] == L':') {
    split = TRUE;
    p += 2;
  }

  while (*p && *p != L'%') {
    int d = hex_digit_w(*p);
    if (d < 0) {
      return FALSE;
    }

    ULONG v = 0;
    int digits = 0;
    while ((d = hex_digit_w(*p)) >= 0) {
      v = (v << 4) | (ULONG)d;
      digits++;
      if (digits > 4) {
        return FALSE;
      }

      p++;
    }

    if (!split) {
      if (head_n >= 8) {
        return FALSE;
      }

      head[head_n++] = (USHORT)v;
    }
    else {
      if (tail_n >= 8) {
        return FALSE;
      }

      tail[tail_n++] = (USHORT)v;
    }

    if (*p == 0 || *p == L'%') {
      break;
    }

    if (*p != L':') {
      return FALSE;
    }

    p++;
    if (*p == L':') {
      if (split) {
        return FALSE;
      }

      split = TRUE;
      p++;
    }
  }

  if (split ? (head_n + tail_n > 8) : (head_n != 8)) {
    return FALSE;
  }

  USHORT words[8] = {};
  for (int i = 0; i < head_n; i++) {
    words[i] = head[i];
  }

  for (int i = 0; i < tail_n; i++) {
    words[8 - tail_n + i] = tail[i];
  }

  BYTE tmp[16];
  BYTE any = 0;
  for (int i = 0; i < 8; i++) {
    tmp[i * 2] = (BYTE)(words[i] >> 8);
    tmp[i * 2 + 1] = (BYTE)(words[i] & 0xFFu);
    any |= tmp[i * 2] | tmp[i * 2 + 1];
  }

  if (!any) {
    return FALSE;
  }

  memcpy(out, tmp, 16);
  return TRUE;
}

static void load_adapter_dhcp(
  IPH_ADAPTER *a,
  IPH_ADAPTER_DHCP *d,
  const MIME_AFD_LINK *l
)
{
  memset(d, 0, sizeof(*d));
  if (l->DhcpServer[0] | l->DhcpServer[1] | l->DhcpServer[2] |
      l->DhcpServer[3]) {
    memcpy(d->v4_server, l->DhcpServer, 4);
    d->has_v4 = TRUE;
    a->dhcp = TRUE;
  }

  d->lease = l->DhcpLease;
  d->obtained = l->DhcpObtained;
  if (d->obtained && d->lease) {
    d->expires = d->obtained + d->lease;
  }

  /* Host AFD lease data is authoritative; only consult the guest registry as a fallback for up adapters
     whose lease data is missing. This keeps GetAdaptersAddresses snapshots cheap. */
  if (!a->up || (d->has_v4 && d->lease && d->obtained)) {
    return;
  }

  WCHAR guid[40];
  widen(guid, RTL_NUMBER_OF(guid), a->name);

  WCHAR path[220];
  _snwprintf(
    path, RTL_NUMBER_OF(path) - 1,
    L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\Tcpip"
    L"\\Parameters\\Interfaces\\%ls",
    guid
  );
  path[RTL_NUMBER_OF(path) - 1] = 0;

  HANDLE key = reg_open_key(path);
  if (key) {
    ULONG val = 0;
    if (reg_read_dword(key, L"EnableDHCP", &val)) {
      if (val) {
        a->dhcp = TRUE;
      }
      else if (!d->has_v4) {
        a->dhcp = FALSE;
      }
    }

    if (a->dhcp) {
      if (!d->has_v4) {
        WCHAR text[64];
        if (reg_read_sz(key, L"DhcpServer", text, RTL_NUMBER_OF(text)) &&
            parse_ipv4_w(text, d->v4_server)) {
          d->has_v4 = TRUE;
        }
      }

      if (!d->lease && reg_read_dword(key, L"Lease", &val) && val) {
        d->lease = val;
      }

      if (!d->obtained &&
          reg_read_dword(key, L"LeaseObtainedTime", &val) && val) {
        d->obtained = val;
      }

      if (!d->expires &&
          reg_read_dword(key, L"LeaseTerminatesTime", &val) && val) {
        d->expires = val;
      }
    }

    NtClose(key);
  }

  _snwprintf(
    path, RTL_NUMBER_OF(path) - 1,
    L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\Tcpip6"
    L"\\Parameters\\Interfaces\\%ls",
    guid
  );
  path[RTL_NUMBER_OF(path) - 1] = 0;

  HANDLE key6 = reg_open_key(path);
  if (key6) {
    BYTE raw[16];
    ULONG raw_len = 0;
    WCHAR text6[96];
    if (reg_read_binary(key6, L"Dhcpv6Server", raw, 16, &raw_len) &&
        raw_len == 16) {
      BYTE any = 0;
      for (int i = 0; i < 16; i++) {
        any |= raw[i];
      }

      if (any) {
        memcpy(d->v6_server, raw, 16);
        d->v6_scope = IphZone(a, AF_INET6, d->v6_server);
        d->has_v6 = TRUE;
      }
    }
    else if (reg_read_sz(key6, L"Dhcpv6Server", text6, RTL_NUMBER_OF(text6)) &&
             parse_ipv6_w(text6, d->v6_server)) {
      d->v6_scope = IphZone(a, AF_INET6, d->v6_server);
      d->has_v6 = TRUE;
    }

    NtClose(key6);
  }

  if (!d->expires && d->obtained && d->lease) {
    d->expires = d->obtained + d->lease;
  }
}

static IPH_SNAPSHOT *allocate(ULONG links, ULONG addresses, ULONG routes)
{
  IPH_SNAPSHOT_EX *ex = IphAlloc(sizeof(*ex));
  if (!ex) {
    return nullptr;
  }

  IPH_SNAPSHOT *s = &ex->pub;
  s->refs = 1;
  s->adapters = IphAlloc((links + 1) * sizeof(IPH_ADAPTER));
  ex->dhcp = IphAlloc((links + 1) * sizeof(IPH_ADAPTER_DHCP));
  s->addresses = IphAlloc((addresses + 2) * sizeof(IPH_ADDRESS));
  s->routes = IphAlloc(
    (routes + addresses * 3 + (links + 1) * 4 + 8) * sizeof(IPH_ROUTE)
  );
  s->multicasts = IphAlloc(
    (addresses + (links + 1) * 10) * sizeof(IPH_ADDRESS)
  );
  if (!s->adapters || !ex->dhcp || !s->addresses || !s->routes ||
      !s->multicasts) {
    IphRelease(s);
    return nullptr;
  }

  return s;
}

/* Check the entire packed layout before build() derives pointers or allocation
 * counts. The request capacity also bounds the expanded snapshot on x86. */
static BOOL valid_config(const MIME_AFD_CONFIG *c, ULONG_PTR got, ULONG capacity)
{
    if (got < sizeof(*c) || got > capacity || c->Size < sizeof(*c) || c->Size > got ||
        c->Servers > MIME_AFD_MAX_DNS)
        return FALSE;
    SIZE_T left = c->Size - sizeof(*c);
    if (c->Links > left / sizeof(MIME_AFD_LINK))
        return FALSE;
    left -= c->Links * sizeof(MIME_AFD_LINK);
    if (c->Addresses > left / sizeof(MIME_AFD_LINK_ADDRESS))
        return FALSE;
    left -= c->Addresses * sizeof(MIME_AFD_LINK_ADDRESS);
    return c->Routes <= left / sizeof(MIME_AFD_ROUTE);
}

static MIME_AFD_CONFIG *read_config(void)
{
    for (ULONG size = 65536; size <= 1u << 20; size *= 2) {
        MIME_AFD_CONFIG *c = IphAlloc(size);
        if (!c)
            return nullptr;
        ULONG_PTR got = 0;
        NTSTATUS status = IphDeviceControl(IOCTL_AFD_CONFIG, c, size, &got);
        if (status == STATUS_SUCCESS && valid_config(c, got, size))
            return c;
        IphFree(c);
        if (status != (NTSTATUS)0x80000005L)
            return nullptr;
    }
    return nullptr;
}

static int compare_routes(const IPH_ROUTE *a, const IPH_ROUTE *b)
{
    if (a->family != b->family)
        return a->family == AF_INET ? -1 : 1;
    int c = memcmp(a->destination, b->destination, 16);
    if (c)
        return c;
    if (a->prefix != b->prefix)
        return a->prefix < b->prefix ? -1 : 1;
    if (a->index != b->index)
        return a->index < b->index ? -1 : 1;
    return memcmp(a->next_hop, b->next_hop, 16);
}

static void sort_routes(IPH_SNAPSHOT *s)
{
    for (ULONG i = 1; i < s->route_count; i++) {
        IPH_ROUTE r = s->routes[i];
        ULONG j = i;
        for (; j && compare_routes(&s->routes[j - 1], &r) > 0; j--)
            s->routes[j] = s->routes[j - 1];
        s->routes[j] = r;
    }
}

static void add_adapter_addresses(IPH_SNAPSHOT *s, IPH_ADAPTER *a, const MIME_AFD_CONFIG *c,
                                  const MIME_AFD_LINK_ADDRESS *list)
{
    a->first_address = s->address_count;
    /* ipv6 then ipv4, dns registered addresses first within each. */
    for (int pass = 0; pass < 4; pass++) {
        ADDRESS_FAMILY family = pass < 2 ? AF_INET6 : AF_INET;
        for (ULONG i = 0; c && i < c->Addresses; i++) {
            const MIME_AFD_LINK_ADDRESS *h = &list[i];
            if (h->Index != a->index || h->Address.Family != family)
                continue;
            const BYTE *bytes = family == AF_INET ? h->Address.Data + 2 : h->Address.Data + 6;
            IPH_ADDRESS probe = {};
            probe.family = family;
            memcpy(probe.bytes, bytes, family == AF_INET ? 4 : 16);
            probe.flags = h->Flags;
            probe.prefix = h->Prefix;
            classify(&probe);
            if (probe.eligible != (pass % 2 == 0))
                continue;
            ULONG scope = 0;
            if (family == AF_INET6)
                memcpy(&scope, h->Address.Data + 22, 4);
            IPH_ADDRESS *e = new_address(s, family, bytes, scope, h->Prefix);
            e->index = a->index;
            e->flags = h->Flags;
            e->valid = h->Valid;
            e->preferred = h->Preferred;
            classify(e);
        }
    }
    a->address_count = s->address_count - a->first_address;
}

static void loopback_routes(IPH_SNAPSHOT *s, const IPH_ADAPTER *a)
{
    static const BYTE multicast6[16] = {0xFF};
    static const BYTE net127[4] = {127}, bcast127[4] = {127, 255, 255, 255};
    static const BYTE multicast4[4] = {224}, broadcast[4] = {255, 255, 255, 255};
    add_route(s, a->index, AF_INET6, loopback6, 128, nullptr, 0, ROUTE_METRIC, MIB_IPPROTO_LOCAL, NlroWellKnown, TRUE);
    add_route(s, a->index, AF_INET6, multicast6, 8, nullptr, 0, ROUTE_METRIC, MIB_IPPROTO_LOCAL, NlroWellKnown, TRUE);
    add_route(s, a->index, AF_INET, net127, 8, nullptr, 0, ROUTE_METRIC, MIB_IPPROTO_LOCAL, NlroWellKnown, TRUE);
    add_route(s, a->index, AF_INET, loopback4, 32, nullptr, 0, ROUTE_METRIC, MIB_IPPROTO_LOCAL, NlroWellKnown, TRUE);
    add_route(s, a->index, AF_INET, bcast127, 32, nullptr, 0, ROUTE_METRIC, MIB_IPPROTO_LOCAL, NlroWellKnown, TRUE);
    add_route(s, a->index, AF_INET, multicast4, 4, nullptr, 0, ROUTE_METRIC, MIB_IPPROTO_LOCAL, NlroWellKnown, TRUE);
    add_route(s, a->index, AF_INET, broadcast, 32, nullptr, 0, ROUTE_METRIC, MIB_IPPROTO_LOCAL, NlroWellKnown, TRUE);
}

/* the on link routes the stack creates for an adapter's addresses. */
static void adapter_routes(IPH_SNAPSHOT *s, const IPH_ADAPTER *a)
{
    static const BYTE multicast6[16] = {0xFF}, link6[16] = {0xFE, 0x80};
    static const BYTE multicast4[4] = {224}, broadcast[4] = {255, 255, 255, 255};
    BOOL v4 = FALSE, v6 = FALSE;
    for (ULONG i = 0; i < a->address_count; i++) {
        const IPH_ADDRESS *e = &s->addresses[a->first_address + i];
        if (e->family == AF_INET) {
            v4 = TRUE;
            if (e->prefix < 32)
                add_route(s, a->index, AF_INET, e->bytes, e->prefix, nullptr, 0, ROUTE_METRIC, MIB_IPPROTO_LOCAL,
                          NlroWellKnown, FALSE);
            add_route(s, a->index, AF_INET, e->bytes, 32, nullptr, 0, ROUTE_METRIC, MIB_IPPROTO_LOCAL, NlroWellKnown,
                      TRUE);
            if (e->prefix < 31) {
                BYTE b[4];
                ULONG mask = IphIpv4Mask(e->prefix);
                for (int k = 0; k < 4; k++)
                    b[k] = (BYTE)(e->bytes[k] | ~((const BYTE *)&mask)[k]);
                add_route(s, a->index, AF_INET, b, 32, nullptr, 0, ROUTE_METRIC, MIB_IPPROTO_LOCAL, NlroWellKnown,
                          FALSE);
            }
        } else {
            v6 = TRUE;
            if (e->prefix < 128 && !(e->bytes[0] == 0xFE && (e->bytes[1] & 0xC0) == 0x80))
                add_route(s, a->index, AF_INET6, e->bytes, e->prefix, nullptr, 0, ROUTE_METRIC, MIB_IPPROTO_LOCAL,
                          NlroWellKnown, FALSE);
            add_route(s, a->index, AF_INET6, e->bytes, 128, nullptr, 0, ROUTE_METRIC, MIB_IPPROTO_LOCAL,
                      NlroWellKnown, TRUE);
        }
    }
    if (v4) {
        add_route(s, a->index, AF_INET, multicast4, 4, nullptr, 0, ROUTE_METRIC, MIB_IPPROTO_LOCAL, NlroWellKnown,
                  FALSE);
        add_route(s, a->index, AF_INET, broadcast, 32, nullptr, 0, ROUTE_METRIC, MIB_IPPROTO_LOCAL, NlroWellKnown,
                  FALSE);
    }
    if (v6) {
        add_route(s, a->index, AF_INET6, link6, 64, nullptr, 0, ROUTE_METRIC, MIB_IPPROTO_LOCAL, NlroWellKnown, FALSE);
        add_route(s, a->index, AF_INET6, multicast6, 8, nullptr, 0, ROUTE_METRIC, MIB_IPPROTO_LOCAL, NlroWellKnown,
                  FALSE);
    }
}

/* windows joins all nodes, each address's solicited node group, mdns, llmnr and ssdp on an adapter. */
static void adapter_multicasts(IPH_SNAPSHOT *s, const IPH_ADAPTER *a)
{
    if (a->type == IF_TYPE_SOFTWARE_LOOPBACK) {
        static const BYTE ssdp6[16] = {0xFF, 0x02, [15] = 0x0C}, ssdp4[4] = {239, 255, 255, 250};
        add_multicast(s, a, AF_INET6, ssdp6);
        add_multicast(s, a, AF_INET, ssdp4);
        return;
    }
    if (!a->up)
        return;
    if (a->ipv6) {
        static const BYTE groups[][16] = {
            {0xFF, 0x01, [15] = 1},
            {0xFF, 0x02, [15] = 1},
            {0xFF, 0x02, [15] = 0x0C},
            {0xFF, 0x02, [15] = 0xFB},
            {0xFF, 0x02, [13] = 1, [15] = 3},
        };
        for (SIZE_T i = 0; i < RTL_NUMBER_OF(groups); i++)
            add_multicast(s, a, AF_INET6, groups[i]);
        for (ULONG i = 0; i < a->address_count; i++) {
            const IPH_ADDRESS *e = &s->addresses[a->first_address + i];
            if (e->family != AF_INET6)
                continue;
            BYTE node[16] = {0xFF, 0x02, [11] = 1, [12] = 0xFF};
            memcpy(node + 13, e->bytes + 13, 3);
            add_multicast(s, a, AF_INET6, node);
        }
    }
    if (a->ipv4) {
        static const BYTE groups[][4] = {{224, 0, 0, 1}, {224, 0, 0, 251}, {224, 0, 0, 252}, {239, 255, 255, 250}};
        for (SIZE_T i = 0; i < RTL_NUMBER_OF(groups); i++)
            add_multicast(s, a, AF_INET, groups[i]);
    }
}

static IPH_SNAPSHOT *build(void)
{
    MIME_AFD_CONFIG *c = read_config();
    const MIME_AFD_LINK *links = c ? (const MIME_AFD_LINK *)(c + 1) : nullptr;
    const MIME_AFD_LINK_ADDRESS *addresses = c ? (const MIME_AFD_LINK_ADDRESS *)(links + c->Links) : nullptr;
    const MIME_AFD_ROUTE *routes = c ? (const MIME_AFD_ROUTE *)(addresses + c->Addresses) : nullptr;
    IPH_SNAPSHOT *s = allocate(c ? c->Links : 0, c ? c->Addresses : 0, c ? c->Routes : 0);
    if (!s) {
        IphFree(c);
        return nullptr;
    }
    s->from_host = c != nullptr;
    s->created = module_time;
    add_loopback(s);
    IPH_ADAPTER *loopback = &s->adapters[0];
    loopback->first_address = s->address_count;
    IPH_ADDRESS *e = new_address(s, AF_INET6, loopback6, 0, 128);
    e->index = LOOPBACK_INDEX;
    e->prefix_origin = IpPrefixOriginWellKnown;
    e->suffix_origin = IpSuffixOriginWellKnown;
    e = new_address(s, AF_INET, loopback4, 0, 8);
    e->index = LOOPBACK_INDEX;
    e->prefix_origin = IpPrefixOriginWellKnown;
    e->suffix_origin = IpSuffixOriginWellKnown;
    loopback->address_count = 2;
    loopback_routes(s, loopback);
    ULONG ethernet = 0, wireless = 0;
    for (ULONG i = 0; c && i < c->Links; i++) {
        const MIME_AFD_LINK *l = &links[i];
        if ((l->Flags & MIME_AFD_IF_LOOPBACK) || l->Type == MIME_AFD_LINK_LOOPBACK || !l->Index ||
            IphAdapterByIndex(s, l->Index))
            continue;
        IPH_ADAPTER *a = &s->adapters[s->adapter_count++];
        a->index = l->Index;
        a->rx_bytes = l->RxBytes;
        a->rx_packets = l->RxPackets;
        a->rx_multicast = l->RxMulticast;
        a->rx_errors = l->RxErrors;
        a->rx_dropped = l->RxDropped;
        a->tx_bytes = l->TxBytes;
        a->tx_packets = l->TxPackets;
        a->tx_errors = l->TxErrors;
        a->tx_dropped = l->TxDropped;
        a->dhcp_lease = l->DhcpLease;
        a->dhcp_obtained = l->DhcpObtained;
        memcpy(a->dhcp_server, l->DhcpServer, 4);
        memcpy(a->host, l->Name, sizeof(a->host) - 1);
        a->hardware = !(l->Flags & MIME_AFD_IF_VIRTUAL);
        a->admin_up = (l->Flags & MIME_AFD_IF_UP) != 0;
        a->up = a->admin_up && (l->Flags & MIME_AFD_IF_RUNNING);
        a->mtu = l->Mtu ? l->Mtu : 1500;
        a->speed = a->up ? l->Speed : 0;
        a->mac_length = l->MacLength <= 8 ? l->MacLength : 8;
        memcpy(a->mac, l->Mac, a->mac_length);
        const char *kind;
        switch (l->Type) {
        case MIME_AFD_LINK_ETHERNET:
            a->type = IF_TYPE_ETHERNET_CSMACD;
#if defined(__aarch64__)
            kind = a->hardware ? "Realtek USB GbE Family Controller" : "Virtual Ethernet Adapter";
#else
            kind = a->hardware ? "Intel(R) Ethernet Connection I219-V" : "Virtual Ethernet Adapter";
#endif
            if (a->hardware) {
                append_number(a->alias, RTL_NUMBER_OF(a->alias), L"Ethernet ", ++ethernet);
                if (ethernet == 1)
                    a->alias[8] = 0;
            } else {
                WCHAR host[20];
                widen(host, RTL_NUMBER_OF(host), a->host);
                _snwprintf(a->alias, RTL_NUMBER_OF(a->alias), L"vEthernet (%s)", host);
            }
            break;
        case MIME_AFD_LINK_WIRELESS:
            a->type = IF_TYPE_IEEE80211;
#if defined(__aarch64__)
            kind = "Qualcomm(R) FastConnect 7800";
#else
            kind = "Intel(R) Wi-Fi 6E AX211 160MHz";
#endif
            append_number(a->alias, RTL_NUMBER_OF(a->alias), L"Wi-Fi ", ++wireless);
            if (wireless == 1)
                a->alias[5] = 0;
            break;
        case MIME_AFD_LINK_TUNNEL:
            a->type = IF_TYPE_PROP_VIRTUAL;
            kind = "Tunnel Adapter";
            break;
        case MIME_AFD_LINK_PPP:
            a->type = IF_TYPE_PPP;
            kind = "PPP Adapter";
            break;
        default:
            a->type = IF_TYPE_OTHER;
            kind = "Network Adapter";
            break;
        }
        if (!a->alias[0])
            widen(a->alias, RTL_NUMBER_OF(a->alias), a->host);
        /* windows numbers adapters of the same description: "#2", "#3"... */
        ULONG same = 1;
        WCHAR wide[64];
        widen(wide, RTL_NUMBER_OF(wide), kind);
        for (ULONG k = 1; k + 1 < s->adapter_count; k++)
            if (!wcsncmp(s->adapters[k].description, wide, wcslen(wide)))
                same++;
        if (same > 1)
            _snwprintf(a->description, RTL_NUMBER_OF(a->description), L"%s #%lu", wide, (unsigned long)same);
        else
            memcpy(a->description, wide, (wcslen(wide) + 1) * sizeof(WCHAR));
        a->luid.Info.IfType = a->type;
        a->luid.Info.NetLuidIndex = 32768 + a->index;
        MimeNetGuid(&a->guid, "adapter ", a->host);
        MimeNetGuid(&a->network, "network ", a->host);
        MimeNetGuidString(a->name, &a->guid);
        a->zones[1] = a->zones[2] = a->zones[3] = a->index;
        for (int k = 4; k < 14; k++)
            a->zones[k] = 1;
        a->metric = speed_metric(a->speed);
        a->ipv4 = TRUE;
        if (a->up)
            add_adapter_addresses(s, a, c, addresses);
        a->ipv6 = !a->up;
        BOOL v4 = FALSE, dynamic = FALSE;
        for (ULONG k = 0; k < a->address_count; k++) {
            const IPH_ADDRESS *x = &s->addresses[a->first_address + k];
            if (x->family == AF_INET6)
                a->ipv6 = TRUE;
            if (x->family == AF_INET) {
                v4 = TRUE;
                dynamic |= (x->flags & MIME_AFD_ADDR_DYNAMIC) != 0;
            }
        }
        BOOL has_dhcp_lease = (a->dhcp_server[0] | a->dhcp_server[1] | a->dhcp_server[2] | a->dhcp_server[3]) != 0;
        BOOL wired_or_wireless = a->type == IF_TYPE_ETHERNET_CSMACD || a->type == IF_TYPE_IEEE80211;
        a->dhcp = dynamic || has_dhcp_lease || (!v4 && a->hardware && wired_or_wireless);
        load_adapter_dhcp(a, &((IPH_SNAPSHOT_EX *)s)->dhcp[s->adapter_count - 1], l);
        if (a->up)
            adapter_routes(s, a);
    }
    /* the host's gateway routes, for adapters that are up. */
    for (ULONG i = 0; c && i < c->Routes; i++) {
        const MIME_AFD_ROUTE *r = &routes[i];
        const IPH_ADAPTER *a = IphAdapterByIndex(s, r->Index);
        if (!a || !a->up || a->type == IF_TYPE_SOFTWARE_LOOPBACK)
            continue;
        ADDRESS_FAMILY family = r->Destination.Family;
        const BYTE *destination = family == AF_INET ? r->Destination.Data + 2 : r->Destination.Data + 6;
        const BYTE *gateway = family == AF_INET ? r->Gateway.Data + 2 : r->Gateway.Data + 6;
        ULONG scope = 0;
        if (family == AF_INET6)
            memcpy(&scope, r->Gateway.Data + 22, 4);
        NL_ROUTE_PROTOCOL protocol = r->Origin == MIME_AFD_ROUTE_RA ? RouteProtocolIcmp : MIB_IPPROTO_NETMGMT;
        NL_ROUTE_ORIGIN origin = r->Origin == MIME_AFD_ROUTE_DHCP ? NlroDHCP
                                 : r->Origin == MIME_AFD_ROUTE_RA ? NlroRouterAdvertisement
                                                                  : NlroManual;
        add_route(s, a->index, family, destination, r->Prefix, gateway, scope, r->Metric, protocol, origin, FALSE);
    }
    sort_routes(s);
    IPH_SNAPSHOT_EX *ex = (IPH_SNAPSHOT_EX *)s;
    for (ULONG i = 1; i < s->adapter_count; i++) {
        IPH_ADAPTER *a = &s->adapters[i];
        IPH_ADAPTER_DHCP *d = &ex->dhcp[i];
        if (!a->up || !a->dhcp)
            continue;
        if (!d->has_v4) {
            static const BYTE zero4[4];
            for (ULONG k = 0; k < s->route_count; k++) {
                const IPH_ROUTE *r = &s->routes[k];
                if (r->index == a->index && r->family == AF_INET && !r->prefix && memcmp(r->next_hop, zero4, 4)) {
                    memcpy(d->v4_server, r->next_hop, 4);
                    d->has_v4 = TRUE;
                    break;
                }
            }
        }
        if (d->has_v4) {
            if (!d->lease)
                d->lease = 86400u;
            if (!d->obtained) {
                ULONG64 secs = (ULONG64)module_time.QuadPart / 10000000ULL;
                if (secs > 11644473600ULL)
                    d->obtained = secs - 11644473600ULL;
            }
            if (!d->expires && d->obtained && d->lease)
                d->expires = d->obtained + d->lease;
        }
    }
    for (ULONG i = 0; i < s->adapter_count; i++)
        adapter_multicasts(s, &s->adapters[i]);
    /* the host's dns servers go to the adapters with a default gateway, or else to those with an address wider
       than the link. */
    if (c) {
        for (ULONG i = 0; i < c->Servers && i < MIME_AFD_MAX_DNS; i++) {
            const MIME_AFD_ADDRESS *h = &c->Server[i];
            ULONG scope = 0;
            if (h->Family == AF_INET6)
                memcpy(&scope, h->Data + 22, 4);
            /* keep the host stub resolver (e.g. systemd-resolved on 127.0.0.53): the guest's DNS client reads
               servers from here and runs on host sockets, so the stub stays reachable and applies split DNS. */
            IphSockaddr(&s->servers[s->server_count++], h->Family,
                        h->Family == AF_INET ? h->Data + 2 : h->Data + 6, scope);
        }
        memcpy(s->domain, c->Domain, sizeof(s->domain) - 1);
        memcpy(s->search, c->Search, sizeof(s->search) - 1);
    }
    BOOL any = FALSE;
    for (ULONG i = 1; i < s->adapter_count; i++) {
        IPH_ADAPTER *a = &s->adapters[i];
        for (ULONG k = 0; a->up && k < s->route_count; k++)
            if (s->routes[k].index == a->index && !s->routes[k].prefix)
                a->dns = any = TRUE;
    }
    for (ULONG i = 1; !any && i < s->adapter_count; i++) {
        IPH_ADAPTER *a = &s->adapters[i];
        for (ULONG k = 0; a->up && k < a->address_count; k++) {
            const IPH_ADDRESS *x = &s->addresses[a->first_address + k];
            if (IphAddressScope(x->family, x->bytes) > 2)
                a->dns = TRUE;
        }
    }
    IphFree(c);
    return s;
}

/* out of memory: just the loopback, from static storage. */
static IPH_SNAPSHOT *fallback(void)
{
    static IPH_ADAPTER adapters[1];
    static IPH_ADAPTER_DHCP dhcp[1];
    static IPH_ADDRESS addresses[1];
    static IPH_ROUTE routes[1];
    static IPH_SNAPSHOT_EX empty = {
        .pub = {.refs = 1 << 30, .adapters = adapters, .addresses = addresses, .routes = routes,
                .multicasts = addresses},
        .dhcp = dhcp,
    };
    return &empty.pub;
}

BOOL IphAdapterDhcp(
  const IPH_SNAPSHOT *s,
  const IPH_ADAPTER *a,
  SOCKADDR_INET *v4_server,
  SOCKADDR_INET *v6_server,
  ULONG64 *obtained,
  ULONG64 *expires
)
{
  if (v4_server) {
    memset(v4_server, 0, sizeof(*v4_server));
  }

  if (v6_server) {
    memset(v6_server, 0, sizeof(*v6_server));
  }

  if (obtained) {
    *obtained = 0;
  }

  if (expires) {
    *expires = 0;
  }

  if (!s || !a || s == fallback()) {
    return FALSE;
  }

  const IPH_SNAPSHOT_EX *ex = (const IPH_SNAPSHOT_EX *)s;
  if (!ex->dhcp || a < s->adapters) {
    return FALSE;
  }

  SIZE_T idx = (SIZE_T)(a - s->adapters);
  if (idx >= s->adapter_count) {
    return FALSE;
  }

  const IPH_ADAPTER_DHCP *d = &ex->dhcp[idx];
  if (v4_server && d->has_v4) {
    IphSockaddr(v4_server, AF_INET, d->v4_server, 0);
  }

  if (v6_server && d->has_v6) {
    IphSockaddr(v6_server, AF_INET6, d->v6_server, d->v6_scope);
  }

  if (obtained) {
    *obtained = d->obtained;
  }

  if (expires) {
    *expires = d->expires;
  }

  return d->has_v4 || d->has_v6 || d->obtained != 0;
}

void IphRelease(IPH_SNAPSHOT *s)
{
    if (!s || s == fallback())
        return;
    if (InterlockedDecrement(&s->refs))
        return;
    IphFree(((IPH_SNAPSHOT_EX *)s)->dhcp);
    IphFree(s->adapters);
    IphFree(s->addresses);
    IphFree(s->routes);
    IphFree(s->multicasts);
    IphFree(s);
}

IPH_SNAPSHOT *IphFresh(void)
{
    if (!module_time.QuadPart)
        module_time.QuadPart = (LONGLONG)now_filetime();
    IPH_SNAPSHOT *s = build();
    if (!s)
        return fallback();
    s->taken = GetTickCount64();
    return s;
}

static SRWLOCK cache_lock = SRWLOCK_INIT;
static IPH_SNAPSHOT *cache;

IPH_SNAPSHOT *IphAcquire(void)
{
    AcquireSRWLockExclusive(&cache_lock);
    if (!cache || GetTickCount64() - cache->taken > 500) {
        IphRelease(cache);
        cache = IphFresh();
    }
    IPH_SNAPSHOT *s = cache;
    if (s != fallback())
        InterlockedIncrement(&s->refs);
    ReleaseSRWLockExclusive(&cache_lock);
    return s;
}

/* ------------------------------------------------------------------ connectivity */

void IphHint(const IPH_SNAPSHOT *s, const IPH_ADAPTER *only, NL_NETWORK_CONNECTIVITY_HINT *hint)
{
    memset(hint, 0, sizeof(*hint));
    NL_NETWORK_CONNECTIVITY_LEVEL_HINT level = NetworkConnectivityLevelHintNone;
    for (ULONG i = 1; i < s->adapter_count; i++) {
        const IPH_ADAPTER *a = &s->adapters[i];
        if ((only && a != only) || !a->up)
            continue;
        for (ULONG k = 0; k < s->route_count; k++)
            if (s->routes[k].index == a->index && !s->routes[k].prefix)
                level = NetworkConnectivityLevelHintInternetAccess;
        if (level < NetworkConnectivityLevelHintLocalAccess && a->address_count)
            level = NetworkConnectivityLevelHintLocalAccess;
    }
    hint->ConnectivityLevel = level;
    hint->ConnectivityCost =
        level >= NetworkConnectivityLevelHintLocalAccess ? NetworkConnectivityCostHintUnrestricted
                                                         : NetworkConnectivityCostHintUnknown;
}

DWORD NETIOAPI_API_ GetNetworkConnectivityHint(NL_NETWORK_CONNECTIVITY_HINT *hint)
{
    IPH_SNAPSHOT *s = IphAcquire();
    IphHint(s, nullptr, hint);
    IphRelease(s);
    return NO_ERROR;
}

DWORD NETIOAPI_API_ GetNetworkConnectivityHintForInterface(NET_IFINDEX index, NL_NETWORK_CONNECTIVITY_HINT *hint)
{
    if (!hint)
        return ERROR_INVALID_PARAMETER;
    memset(hint, 0, sizeof(*hint));
    IPH_SNAPSHOT *s = IphAcquire();
    const IPH_ADAPTER *a = IphAdapterByIndex(s, index);
    DWORD error = a ? NO_ERROR : ERROR_FILE_NOT_FOUND;
    if (a)
        IphHint(s, a, hint);
    IphRelease(s);
    return error;
}
