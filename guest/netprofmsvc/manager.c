/*
 * Network List Service (netprofmsvc.dll):
 * - Real adapter, address, gateway, route, and NCSI HTTP active probing for IPv4 & IPv6.
 * - Persistent network profile metadata in HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion\NetworkList\Profiles.
 * - Private COM service objects (CLSID_NetworkListManagerService) and local authenticated IPC backend for netprofm.dll.
 */
#include "netprofmsvc.h"
#include <mime/win32/objidl.h>

#define NCSI_REG_PATH    L"SYSTEM\\CurrentControlSet\\Services\\NlaSvc\\Parameters\\Internet"
#define PROFILES_REG_KEY L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\NetworkList\\Profiles"

#define PROBE_CACHE_TTL_MS 30000ULL

WINADVAPI BOOL WINAPI ImpersonateNamedPipeClient(HANDLE pipe);
WINADVAPI BOOL WINAPI RevertToSelf(void);
WINADVAPI BOOL WINAPI OpenThreadToken(HANDLE thread, DWORD access, BOOL as_self, PHANDLE token);
WINADVAPI BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(LPCWSTR text, DWORD revision,
                                                                           PSECURITY_DESCRIPTOR *sd, PULONG size);
WINADVAPI BOOL WINAPI AccessCheck(PSECURITY_DESCRIPTOR sd, HANDLE token, DWORD desired, PVOID mapping, PVOID privileges,
                                  LPDWORD privileges_length, LPDWORD granted, LPBOOL status);

#define TOKEN_QUERY_ 0x0008u

/* ------------------------------------------------------------------ NCSI configuration & active probe */

typedef struct NCSI_CONFIG {
    DWORD enable_probing;
    DWORD timeout_ms;
    DWORD port_v4;
    DWORD port_v6;
    char host_v4[128];
    char path_v4[128];
    char content_v4[128];
    char host_v6[128];
    char path_v6[128];
    char content_v6[128];
    uint64_t hash;
} NCSI_CONFIG;

static uint64_t fnv1a_bytes(uint64_t h, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t fnv1a_str(uint64_t h, const char *s)
{
    return fnv1a_bytes(h, s, strlen(s) + 1);
}

static void reg_read_str_a(HKEY key, const WCHAR *name, char *out, size_t cap, const char *def)
{
    WCHAR wide[128];
    DWORD type = 0, size = sizeof(wide);
    if (key && RegQueryValueExW(key, name, nullptr, &type, (BYTE *)wide, &size) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ) && size >= sizeof(WCHAR)) {
        wide[RTL_NUMBER_OF(wide) - 1] = 0;
        int n = WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, (int)cap, nullptr, nullptr);
        if (n > 1)
            return;
    }
    size_t len = strlen(def);
    if (len >= cap)
        len = cap - 1;
    memcpy(out, def, len);
    out[len] = 0;
}

static DWORD reg_read_dword(HKEY key, const WCHAR *name, DWORD def)
{
    DWORD type = 0, val = def, size = sizeof(val);
    if (key && RegQueryValueExW(key, name, nullptr, &type, (BYTE *)&val, &size) == ERROR_SUCCESS &&
        type == REG_DWORD && size == sizeof(val))
        return val;
    return def;
}

static void read_ncsi_config(NCSI_CONFIG *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, NCSI_REG_PATH, 0, KEY_READ, &key) != ERROR_SUCCESS)
        key = nullptr;

    cfg->enable_probing = reg_read_dword(key, L"EnableActiveProbing", 1);
    cfg->timeout_ms = reg_read_dword(key, L"ActiveWebProbeTimeoutMs", 1500);
    if (cfg->timeout_ms < 100)
        cfg->timeout_ms = 100;
    if (cfg->timeout_ms > 5000)
        cfg->timeout_ms = 5000;
    cfg->port_v4 = reg_read_dword(key, L"ActiveWebProbePort", 80);
    cfg->port_v6 = reg_read_dword(key, L"ActiveWebProbePortV6", 80);
    if (!cfg->port_v4 || cfg->port_v4 > 65535)
        cfg->port_v4 = 80;
    if (!cfg->port_v6 || cfg->port_v6 > 65535)
        cfg->port_v6 = 80;

    reg_read_str_a(key, L"ActiveWebProbeHost", cfg->host_v4, sizeof(cfg->host_v4), "www.msftconnecttest.com");
    reg_read_str_a(key, L"ActiveWebProbePath", cfg->path_v4, sizeof(cfg->path_v4), "connecttest.txt");
    reg_read_str_a(key, L"ActiveWebProbeContent", cfg->content_v4, sizeof(cfg->content_v4), "Microsoft Connect Test");

    reg_read_str_a(key, L"ActiveWebProbeHostV6", cfg->host_v6, sizeof(cfg->host_v6), "ipv6.msftconnecttest.com");
    reg_read_str_a(key, L"ActiveWebProbePathV6", cfg->path_v6, sizeof(cfg->path_v6), "connecttest.txt");
    reg_read_str_a(key, L"ActiveWebProbeContentV6", cfg->content_v6, sizeof(cfg->content_v6), "Microsoft Connect Test");

    if (key)
        RegCloseKey(key);

    uint64_t h = 14695981039346656037ULL;
    h = fnv1a_bytes(h, &cfg->enable_probing, sizeof(cfg->enable_probing));
    h = fnv1a_bytes(h, &cfg->timeout_ms, sizeof(cfg->timeout_ms));
    h = fnv1a_bytes(h, &cfg->port_v4, sizeof(cfg->port_v4));
    h = fnv1a_bytes(h, &cfg->port_v6, sizeof(cfg->port_v6));
    h = fnv1a_str(h, cfg->host_v4);
    h = fnv1a_str(h, cfg->path_v4);
    h = fnv1a_str(h, cfg->content_v4);
    h = fnv1a_str(h, cfg->host_v6);
    h = fnv1a_str(h, cfg->path_v6);
    h = fnv1a_str(h, cfg->content_v6);
    cfg->hash = h;
}

static SRWLOCK g_wsa_lock = SRWLOCK_INIT;
static BOOL g_wsa_started;

static BOOL ensure_winsock(void)
{
    AcquireSRWLockExclusive(&g_wsa_lock);
    if (!g_wsa_started) {
        WSADATA wd;
        g_wsa_started = (WSAStartup(MAKEWORD(2, 2), &wd) == 0);
    }
    BOOL ok = g_wsa_started;
    ReleaseSRWLockExclusive(&g_wsa_lock);
    return ok;
}

static int wait_sock_ready(SOCKET s, BOOL for_write, ULONGLONG deadline, HANDLE stop_event)
{
    for (;;) {
        if (stop_event && WaitForSingleObject(stop_event, 0) == WAIT_OBJECT_0)
            return -1;
        ULONGLONG now = GetTickCount64();
        if (now >= deadline)
            return 0;
        ULONGLONG left = deadline - now;
        if (left > 100)
            left = 100;
        fd_set set, err_set;
        FD_ZERO(&set);
        FD_ZERO(&err_set);
        FD_SET(s, &set);
        FD_SET(s, &err_set);
        TIMEVAL tv = {0, (long)(left * 1000)};
        int r = for_write ? select(0, nullptr, &set, &err_set, &tv) : select(0, &set, nullptr, &err_set, &tv);
        if (r > 0)
            return FD_ISSET(s, &err_set) ? -1 : 1;
        if (r < 0)
            return -1;
    }
}

/*
 * Performs a real, bounded HTTP NCSI probe over AF_INET or AF_INET6.
 * Never fabricates internet reachability on failure, timeout, or content mismatch.
 */
static uint32_t run_http_probe(int family, const char *host, DWORD port, const char *path, const char *expected,
                               DWORD timeout_ms, HANDLE stop_event)
{
    if (!host || !*host || !ensure_winsock())
        return MIME_NLM_PROBE_UNREACHABLE;

    char port_str[16];
    _snprintf(port_str, sizeof(port_str), "%lu", (unsigned long)port);
    port_str[sizeof(port_str) - 1] = 0;

    ADDRINFOA hints = {};
    hints.ai_family = family;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    ADDRINFOA *res = nullptr;
    if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res)
        return MIME_NLM_PROBE_UNREACHABLE;

    uint32_t outcome = MIME_NLM_PROBE_UNREACHABLE;
    ULONGLONG deadline = GetTickCount64() + timeout_ms;

    for (ADDRINFOA *ai = res; ai; ai = ai->ai_next) {
        if (ai->ai_family != family)
            continue;
        if (GetTickCount64() >= deadline)
            break;
        SOCKET s = socket(ai->ai_family, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET)
            continue;
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);

        int rc = connect(s, ai->ai_addr, (int)ai->ai_addrlen);
        if (rc != 0) {
            int err = WSAGetLastError();
            if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS) {
                closesocket(s);
                continue;
            }
            if (wait_sock_ready(s, TRUE, deadline, stop_event) <= 0) {
                closesocket(s);
                continue;
            }
            int so_err = 0, so_len = sizeof(so_err);
            if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&so_err, &so_len) != 0 || so_err != 0) {
                closesocket(s);
                continue;
            }
        }

        const char *slash = (path && path[0] == '/') ? "" : "/";
        char req[512];
        int req_len = _snprintf(req, sizeof(req),
                                "GET %s%s HTTP/1.1\r\nHost: %s\r\nUser-Agent: Microsoft NCSI\r\nConnection: close\r\n\r\n",
                                slash, path ? path : "", host);
        if (req_len <= 0 || req_len >= (int)sizeof(req)) {
            closesocket(s);
            continue;
        }

        int sent = 0;
        BOOL send_ok = TRUE;
        while (sent < req_len) {
            if (wait_sock_ready(s, TRUE, deadline, stop_event) <= 0) {
                send_ok = FALSE;
                break;
            }
            int n = send(s, req + sent, req_len - sent, 0);
            if (n < 0) {
                if (WSAGetLastError() == WSAEWOULDBLOCK)
                    continue;
                send_ok = FALSE;
                break;
            }
            if (n == 0) {
                send_ok = FALSE;
                break;
            }
            sent += n;
        }
        if (!send_ok) {
            closesocket(s);
            continue;
        }

        char buf[2048];
        int got = 0;
        while (got < (int)sizeof(buf) - 1) {
            int r = wait_sock_ready(s, FALSE, deadline, stop_event);
            if (r <= 0)
                break;
            int n = recv(s, buf + got, (int)sizeof(buf) - 1 - got, 0);
            if (n == 0)
                break;
            if (n < 0) {
                if (WSAGetLastError() == WSAEWOULDBLOCK)
                    continue;
                break;
            }
            got += n;
            buf[got] = 0;
            char *hdr_end = strstr(buf, "\r\n\r\n");
            if (hdr_end && expected && strstr(hdr_end + 4, expected))
                break;
        }
        closesocket(s);

        if (got >= 12 && !strncmp(buf, "HTTP/1.", 7)) {
            buf[got] = 0;
            char *sp = strchr(buf, ' ');
            int code = 0;
            if (sp) {
                while (*sp == ' ')
                    sp++;
                while (*sp >= '0' && *sp <= '9') {
                    code = code * 10 + (*sp - '0');
                    sp++;
                }
            }
            char *body = strstr(buf, "\r\n\r\n");
            if (code == 200 && body && (!expected || !*expected || strstr(body + 4, expected))) {
                outcome = MIME_NLM_PROBE_INTERNET;
                break;
            }
            outcome = MIME_NLM_PROBE_CAPTIVE;
            break;
        }
    }

    freeaddrinfo(res);
    return outcome;
}

/* ------------------------------------------------------------------ GUID & Profile Registry Helpers */

static void guid_to_wire(const GUID *g, MIME_NLM_GUID *w)
{
    w->Data1 = g->Data1;
    w->Data2 = g->Data2;
    w->Data3 = g->Data3;
    memcpy(w->Data4, g->Data4, 8);
}

static BOOL guid_is_zero(const GUID *g)
{
    const BYTE *b = (const BYTE *)g;
    for (int i = 0; i < 16; i++)
        if (b[i])
            return FALSE;
    return TRUE;
}

static BOOL wire_guid_equal(const MIME_NLM_GUID *a, const MIME_NLM_GUID *b)
{
    return memcmp(a, b, sizeof(*a)) == 0;
}

static void format_wire_guid(const MIME_NLM_GUID *g, WCHAR out[48])
{
    _snwprintf(out, 48, L"{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", (unsigned)g->Data1, (unsigned)g->Data2,
               (unsigned)g->Data3, g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3], g->Data4[4], g->Data4[5],
               g->Data4[6], g->Data4[7]);
    out[47] = 0;
}

static int hex_val(WCHAR c)
{
    if (c >= L'0' && c <= L'9')
        return c - L'0';
    if (c >= L'a' && c <= L'f')
        return c - L'a' + 10;
    if (c >= L'A' && c <= L'F')
        return c - L'A' + 10;
    return -1;
}

static BOOL parse_wire_guid(const WCHAR *s, MIME_NLM_GUID *g)
{
    static const BYTE order[16] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
    if (!s || *s++ != L'{')
        return FALSE;
    BYTE *bytes = (BYTE *)g;
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) {
            if (*s++ != L'-')
                return FALSE;
        }
        int hi = hex_val(s[0]), lo = hi < 0 ? -1 : hex_val(s[1]);
        if (lo < 0)
            return FALSE;
        bytes[order[i]] = (BYTE)((hi << 4) | lo);
        s += 2;
    }
    return *s == L'}' && s[1] == 0;
}

static void copy_u16(uint16_t dst[MIME_NLM_STR_MAX], const WCHAR *src)
{
    size_t i = 0;
    if (src) {
        for (; i < MIME_NLM_STR_MAX - 1 && src[i]; i++)
            dst[i] = (uint16_t)src[i];
    }
    dst[i] = 0;
}

static void load_or_create_profile(const MIME_NLM_GUID *net_id, BOOL has_gateway, ULONG index_1based,
                                   BOOL newly_connected, MIME_NLM_WIRE_NET *net)
{
    WCHAR gstr[48], path[160];
    format_wire_guid(net_id, gstr);
    _snwprintf(path, RTL_NUMBER_OF(path), L"%ls\\%ls", PROFILES_REG_KEY, gstr);
    path[RTL_NUMBER_OF(path) - 1] = 0;

    FILETIME now_ft;
    GetSystemTimeAsFileTime(&now_ft);

    WCHAR def_name[64];
    if (has_gateway) {
        if (index_1based > 1)
            _snwprintf(def_name, RTL_NUMBER_OF(def_name), L"Network %lu", (unsigned long)index_1based);
        else
            wcscpy(def_name, L"Network");
    } else {
        wcscpy(def_name, L"Unidentified network");
    }
    def_name[RTL_NUMBER_OF(def_name) - 1] = 0;

    copy_u16(net->name, def_name);
    copy_u16(net->description, def_name);
    net->category = MIME_NLM_CAT_PUBLIC;
    net->created_low = now_ft.dwLowDateTime;
    net->created_high = now_ft.dwHighDateTime;
    net->connected_low = now_ft.dwLowDateTime;
    net->connected_high = now_ft.dwHighDateTime;

    HKEY key = nullptr;
    DWORD disp = 0;
    BOOL writable = FALSE;
    if (!newly_connected && RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &key) == ERROR_SUCCESS) {
        disp = REG_OPENED_EXISTING_KEY;
    } else if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, path, 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &key, &disp) ==
               ERROR_SUCCESS) {
        writable = TRUE;
    } else if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return;
    }

    WCHAR buf[MIME_NLM_STR_MAX];
    DWORD type = 0, sz = sizeof(buf);
    if (RegQueryValueExW(key, L"ProfileName", nullptr, &type, (BYTE *)buf, &sz) == ERROR_SUCCESS && type == REG_SZ &&
        sz >= sizeof(WCHAR)) {
        buf[MIME_NLM_STR_MAX - 1] = 0;
        if (buf[0])
            copy_u16(net->name, buf);
    } else if (disp == REG_CREATED_NEW_KEY) {
        RegSetValueExW(key, L"ProfileName", 0, REG_SZ, (const BYTE *)def_name, (DWORD)(wcslen(def_name) + 1) * sizeof(WCHAR));
    }

    sz = sizeof(buf);
    if (RegQueryValueExW(key, L"Description", nullptr, &type, (BYTE *)buf, &sz) == ERROR_SUCCESS && type == REG_SZ &&
        sz >= sizeof(WCHAR)) {
        buf[MIME_NLM_STR_MAX - 1] = 0;
        if (buf[0])
            copy_u16(net->description, buf);
    } else if (disp == REG_CREATED_NEW_KEY) {
        RegSetValueExW(key, L"Description", 0, REG_SZ, (const BYTE *)def_name, (DWORD)(wcslen(def_name) + 1) * sizeof(WCHAR));
    }

    DWORD cat = MIME_NLM_CAT_PUBLIC;
    sz = sizeof(cat);
    if (RegQueryValueExW(key, L"Category", nullptr, &type, (BYTE *)&cat, &sz) == ERROR_SUCCESS && type == REG_DWORD &&
        cat <= MIME_NLM_CAT_DOMAIN_AUTHENTICATED) {
        net->category = cat;
    } else if (disp == REG_CREATED_NEW_KEY) {
        RegSetValueExW(key, L"Category", 0, REG_DWORD, (const BYTE *)&cat, sizeof(cat));
    }

    DWORD ft_vals[2];
    BOOL need_created_write = FALSE;
    sz = sizeof(ft_vals);
    if (RegQueryValueExW(key, L"MimeCreatedFileTime", nullptr, &type, (BYTE *)ft_vals, &sz) == ERROR_SUCCESS &&
        type == REG_BINARY && sz == sizeof(ft_vals)) {
        net->created_low = ft_vals[0];
        net->created_high = ft_vals[1];
    } else {
        need_created_write = TRUE;
    }

    BOOL need_connected_write = newly_connected;
    if (!newly_connected) {
        sz = sizeof(ft_vals);
        if (RegQueryValueExW(key, L"MimeConnectedFileTime", nullptr, &type, (BYTE *)ft_vals, &sz) == ERROR_SUCCESS &&
            type == REG_BINARY && sz == sizeof(ft_vals)) {
            net->connected_low = ft_vals[0];
            net->connected_high = ft_vals[1];
        } else {
            need_connected_write = TRUE;
        }
    }

    if ((need_created_write || need_connected_write) && !writable) {
        HKEY wkey = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ | KEY_WRITE, &wkey) == ERROR_SUCCESS) {
            RegCloseKey(key);
            key = wkey;
            writable = TRUE;
        }
    }
    if (writable) {
        ft_vals[0] = now_ft.dwLowDateTime;
        ft_vals[1] = now_ft.dwHighDateTime;
        if (need_created_write)
            RegSetValueExW(key, L"MimeCreatedFileTime", 0, REG_BINARY, (const BYTE *)ft_vals, sizeof(ft_vals));
        if (need_connected_write)
            RegSetValueExW(key, L"MimeConnectedFileTime", 0, REG_BINARY, (const BYTE *)ft_vals, sizeof(ft_vals));
    }

    RegCloseKey(key);
}

static void append_disconnected_profiles(MIME_NLM_RESP *resp)
{
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, PROFILES_REG_KEY, 0, KEY_READ, &root) != ERROR_SUCCESS)
        return;

    for (DWORD i = 0; resp->net_count < MIME_NLM_MAX_NETS; i++) {
        WCHAR sub[64];
        DWORD sub_len = RTL_NUMBER_OF(sub);
        if (RegEnumKeyExW(root, i, sub, &sub_len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
            break;
        MIME_NLM_GUID id;
        if (!parse_wire_guid(sub, &id))
            continue;

        BOOL present = FALSE;
        for (uint32_t j = 0; j < resp->net_count; j++) {
            if (wire_guid_equal(&resp->nets[j].network_id, &id)) {
                present = TRUE;
                break;
            }
        }
        if (present)
            continue;

        HKEY key = nullptr;
        if (RegOpenKeyExW(root, sub, 0, KEY_READ, &key) != ERROR_SUCCESS)
            continue;

        MIME_NLM_WIRE_NET *net = &resp->nets[resp->net_count];
        memset(net, 0, sizeof(*net));
        net->network_id = id;
        net->connectivity = MIME_NLM_CONN_DISCONNECTED;
        net->domain_type = MIME_NLM_DOMAIN_NONE;
        net->connected = 0;
        copy_u16(net->name, L"Network");
        copy_u16(net->description, L"Network");

        WCHAR buf[MIME_NLM_STR_MAX];
        DWORD type = 0, sz = sizeof(buf);
        if (RegQueryValueExW(key, L"ProfileName", nullptr, &type, (BYTE *)buf, &sz) == ERROR_SUCCESS &&
            type == REG_SZ && sz >= sizeof(WCHAR)) {
            buf[MIME_NLM_STR_MAX - 1] = 0;
            if (buf[0])
                copy_u16(net->name, buf);
        }
        sz = sizeof(buf);
        if (RegQueryValueExW(key, L"Description", nullptr, &type, (BYTE *)buf, &sz) == ERROR_SUCCESS &&
            type == REG_SZ && sz >= sizeof(WCHAR)) {
            buf[MIME_NLM_STR_MAX - 1] = 0;
            if (buf[0])
                copy_u16(net->description, buf);
        }
        DWORD cat = MIME_NLM_CAT_PUBLIC;
        sz = sizeof(cat);
        if (RegQueryValueExW(key, L"Category", nullptr, &type, (BYTE *)&cat, &sz) == ERROR_SUCCESS &&
            type == REG_DWORD && cat <= MIME_NLM_CAT_DOMAIN_AUTHENTICATED)
            net->category = cat;

        DWORD ft_vals[2];
        sz = sizeof(ft_vals);
        if (RegQueryValueExW(key, L"MimeCreatedFileTime", nullptr, &type, (BYTE *)ft_vals, &sz) == ERROR_SUCCESS &&
            type == REG_BINARY && sz == sizeof(ft_vals)) {
            net->created_low = ft_vals[0];
            net->created_high = ft_vals[1];
        }
        sz = sizeof(ft_vals);
        if (RegQueryValueExW(key, L"MimeConnectedFileTime", nullptr, &type, (BYTE *)ft_vals, &sz) == ERROR_SUCCESS &&
            type == REG_BINARY && sz == sizeof(ft_vals)) {
            net->connected_low = ft_vals[0];
            net->connected_high = ft_vals[1];
        }

        RegCloseKey(key);
        resp->net_count++;
    }

    RegCloseKey(root);
}

/* ------------------------------------------------------------------ Shared Service State & Snapshots */

static SRWLOCK g_state_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_state_cv = CONDITION_VARIABLE_INIT;
static HANDLE g_stop_event;
static uint64_t g_generation = 1;
static uint64_t g_last_snap_hash;
static uint64_t g_probe_topo_hash;
static uint64_t g_probe_cfg_hash;
static ULONGLONG g_probe_tick;
static uint32_t g_probe_v4 = MIME_NLM_PROBE_NONE;
static uint32_t g_probe_v6 = MIME_NLM_PROBE_NONE;
static MIME_NLM_GUID g_connected_nets[MIME_NLM_MAX_NETS];
static uint32_t g_connected_net_count;
static BOOL g_shutting_down;

typedef struct ADAPTER_RAW {
    GUID adapter_guid;
    GUID network_guid;
    GUID conn_guid;
    ULONG if_index;
    MIME_NLM_IF_INPUT in;
} ADAPTER_RAW;

static BOOL is_ipv4_apipa(const BYTE *ip4)
{
    return ip4[0] == 169 && ip4[1] == 254;
}

static BOOL is_ipv4_loopback(const BYTE *ip4)
{
    return ip4[0] == 127 || (ip4[0] == 0 && ip4[1] == 0 && ip4[2] == 0 && ip4[3] == 0);
}

static BOOL is_ipv6_unspec_or_loopback(const BYTE *ip6)
{
    int nz = 0;
    for (int i = 0; i < 15; i++)
        nz |= ip6[i];
    return !nz && (ip6[15] == 0 || ip6[15] == 1);
}

static BOOL is_ipv6_linklocal(const BYTE *ip6)
{
    return ip6[0] == 0xFE && (ip6[1] & 0xC0) == 0x80;
}

static HRESULT scan_raw_adapters(ADAPTER_RAW *out, ULONG max_out, ULONG *count, uint64_t *topo_hash)
{
    *count = 0;
    uint64_t h = 14695981039346656037ULL;

    ULONG size = 16384, error = ERROR_SUCCESS;
    IP_ADAPTER_ADDRESSES *list = nullptr;
    for (int i = 0; i < 4; i++) {
        list = LocalAlloc(LMEM_FIXED, size);
        if (!list)
            return E_OUTOFMEMORY;
        error = GetAdaptersAddresses(AF_UNSPEC,
                                     GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                                         GAA_FLAG_SKIP_DNS_SERVER,
                                     nullptr, list, &size);
        if (error != ERROR_BUFFER_OVERFLOW)
            break;
        LocalFree(list);
        list = nullptr;
    }
    if (error == ERROR_NO_DATA) {
        LocalFree(list);
        *topo_hash = h;
        return S_OK;
    }
    if (error != ERROR_SUCCESS) {
        LocalFree(list);
        return HRESULT_FROM_WIN32(error);
    }

    PMIB_IPFORWARD_TABLE2 routes = nullptr;
    if (GetIpForwardTable2(AF_UNSPEC, &routes) != NO_ERROR)
        routes = nullptr;

    ULONG n = 0;
    for (const IP_ADAPTER_ADDRESSES *a = list; a && n < max_out; a = a->Next) {
        if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || a->OperStatus != IfOperStatusUp)
            continue;
        GUID ag;
        if (ConvertInterfaceLuidToGuid(&a->Luid, &ag) != NO_ERROR)
            continue;

        ADAPTER_RAW r;
        memset(&r, 0, sizeof(r));
        r.adapter_guid = ag;
        r.if_index = a->IfIndex;
        r.conn_guid = ag;
        r.conn_guid.Data1 ^= 0x4D494D45u;
        r.network_guid = guid_is_zero(&a->NetworkGuid) ? ag : a->NetworkGuid;
        if (guid_is_zero(&a->NetworkGuid))
            r.network_guid.Data1 ^= 0x50524F46u;

        r.in.up = 1;
        r.in.loopback = 0;

        for (const IP_ADAPTER_UNICAST_ADDRESS_LH *u = a->FirstUnicastAddress; u; u = u->Next) {
            if (!u->Address.lpSockaddr)
                continue;
            if (u->Address.lpSockaddr->sa_family == AF_INET) {
                const BYTE *b = (const BYTE *)&((const SOCKADDR_IN *)u->Address.lpSockaddr)->sin_addr;
                if (is_ipv4_loopback(b))
                    continue;
                if (is_ipv4_apipa(b))
                    r.in.has_v4_apipa = 1;
                else
                    r.in.has_v4_global = 1;
                h = fnv1a_bytes(h, b, 4);
            } else if (u->Address.lpSockaddr->sa_family == AF_INET6) {
                const BYTE *b = ((const SOCKADDR_IN6 *)u->Address.lpSockaddr)->sin6_addr.u.Byte;
                if (is_ipv6_unspec_or_loopback(b))
                    continue;
                if (is_ipv6_linklocal(b))
                    r.in.has_v6_linklocal = 1;
                else
                    r.in.has_v6_global = 1;
                h = fnv1a_bytes(h, b, 16);
            }
        }

        for (const IP_ADAPTER_GATEWAY_ADDRESS_LH *g = a->FirstGatewayAddress; g; g = g->Next) {
            if (!g->Address.lpSockaddr)
                continue;
            if (g->Address.lpSockaddr->sa_family == AF_INET)
                r.in.has_v4_default_route = 1;
            else if (g->Address.lpSockaddr->sa_family == AF_INET6)
                r.in.has_v6_default_route = 1;
        }

        if (routes) {
            for (ULONG ri = 0; ri < routes->NumEntries; ri++) {
                const MIB_IPFORWARD_ROW2 *row = &routes->Table[ri];
                if (row->InterfaceIndex != a->IfIndex && row->InterfaceLuid.Value != a->Luid.Value)
                    continue;
                if (row->DestinationPrefix.PrefixLength != 0)
                    continue;
                if (row->DestinationPrefix.Prefix.si_family == AF_INET)
                    r.in.has_v4_default_route = 1;
                else if (row->DestinationPrefix.Prefix.si_family == AF_INET6)
                    r.in.has_v6_default_route = 1;
            }
        }

        if (!r.in.has_v4_global && !r.in.has_v4_apipa && !r.in.has_v6_global && !r.in.has_v6_linklocal)
            continue;

        h = fnv1a_bytes(h, &r.adapter_guid, sizeof(r.adapter_guid));
        h = fnv1a_bytes(h, &r.in, offsetof(MIME_NLM_IF_INPUT, v4_probe));
        out[n++] = r;
    }

    if (routes)
        FreeMibTable(routes);
    LocalFree(list);
    *count = n;
    *topo_hash = h;
    return S_OK;
}

static uint64_t hash_snapshot(const MIME_NLM_RESP *r)
{
    uint64_t h = 14695981039346656037ULL;
    h = fnv1a_bytes(h, &r->machine_connectivity, sizeof(r->machine_connectivity));
    h = fnv1a_bytes(h, &r->machine_cost, sizeof(r->machine_cost));
    h = fnv1a_bytes(h, &r->net_count, sizeof(r->net_count));
    h = fnv1a_bytes(h, &r->conn_count, sizeof(r->conn_count));
    for (uint32_t i = 0; i < r->net_count; i++) {
        h = fnv1a_bytes(h, &r->nets[i].network_id, sizeof(MIME_NLM_GUID));
        h = fnv1a_bytes(h, &r->nets[i].connectivity, sizeof(uint32_t));
        h = fnv1a_bytes(h, &r->nets[i].category, sizeof(uint32_t));
        h = fnv1a_bytes(h, &r->nets[i].connected, sizeof(uint32_t));
        h = fnv1a_bytes(h, r->nets[i].name, sizeof(r->nets[i].name));
        h = fnv1a_bytes(h, r->nets[i].description, sizeof(r->nets[i].description));
    }
    for (uint32_t i = 0; i < r->conn_count; i++) {
        h = fnv1a_bytes(h, &r->conns[i], sizeof(MIME_NLM_WIRE_CONN));
    }
    return h;
}

BOOL NpBuildSnapshot(MIME_NLM_RESP *resp, BOOL force_probe)
{
    memset(resp, 0, sizeof(*resp));
    resp->magic = MIME_NLM_WIRE_MAGIC;
    resp->version = MIME_NLM_WIRE_VERSION;
    resp->hr = S_OK;

    ADAPTER_RAW raw[MIME_NLM_MAX_CONNS];
    ULONG raw_count = 0;
    uint64_t topo_hash = 0;
    HRESULT hr = scan_raw_adapters(raw, MIME_NLM_MAX_CONNS, &raw_count, &topo_hash);
    if (FAILED(hr)) {
        resp->hr = hr;
        return TRUE;
    }

    BOOL need_v4_probe = FALSE, need_v6_probe = FALSE;
    for (ULONG i = 0; i < raw_count; i++) {
        if (raw[i].in.has_v4_global && raw[i].in.has_v4_default_route)
            need_v4_probe = TRUE;
        if (raw[i].in.has_v6_global && raw[i].in.has_v6_default_route)
            need_v6_probe = TRUE;
    }

    NCSI_CONFIG cfg;
    read_ncsi_config(&cfg);

    uint32_t v4_probe = MIME_NLM_PROBE_NONE;
    uint32_t v6_probe = MIME_NLM_PROBE_NONE;

    if (need_v4_probe || need_v6_probe) {
        if (!cfg.enable_probing) {
            v4_probe = need_v4_probe ? MIME_NLM_PROBE_DISABLED : MIME_NLM_PROBE_NONE;
            v6_probe = need_v6_probe ? MIME_NLM_PROBE_DISABLED : MIME_NLM_PROBE_NONE;
        } else {
            BOOL cache_valid = FALSE;
            ULONGLONG now = GetTickCount64();
            AcquireSRWLockShared(&g_state_lock);
            if (!force_probe && g_probe_tick && (now - g_probe_tick) < PROBE_CACHE_TTL_MS &&
                g_probe_topo_hash == topo_hash && g_probe_cfg_hash == cfg.hash) {
                v4_probe = g_probe_v4;
                v6_probe = g_probe_v6;
                cache_valid = TRUE;
            }
            ReleaseSRWLockShared(&g_state_lock);

            if (!cache_valid) {
                v4_probe = need_v4_probe
                               ? run_http_probe(AF_INET, cfg.host_v4, cfg.port_v4, cfg.path_v4, cfg.content_v4,
                                                cfg.timeout_ms, g_stop_event)
                               : MIME_NLM_PROBE_NONE;
                v6_probe = need_v6_probe
                               ? run_http_probe(AF_INET6, cfg.host_v6, cfg.port_v6, cfg.path_v6, cfg.content_v6,
                                                cfg.timeout_ms, g_stop_event)
                               : MIME_NLM_PROBE_NONE;

                AcquireSRWLockExclusive(&g_state_lock);
                g_probe_topo_hash = topo_hash;
                g_probe_cfg_hash = cfg.hash;
                g_probe_tick = GetTickCount64();
                g_probe_v4 = v4_probe;
                g_probe_v6 = v6_probe;
                ReleaseSRWLockExclusive(&g_state_lock);
            }
        }
    }

    MIME_NLM_GUID prev_connected[MIME_NLM_MAX_NETS];
    uint32_t prev_connected_count = 0;
    AcquireSRWLockShared(&g_state_lock);
    prev_connected_count = g_connected_net_count;
    if (prev_connected_count)
        memcpy(prev_connected, g_connected_nets, prev_connected_count * sizeof(prev_connected[0]));
    ReleaseSRWLockShared(&g_state_lock);

    uint32_t all_conns[MIME_NLM_MAX_CONNS];
    ULONG named_count = 0;
    for (ULONG i = 0; i < raw_count && resp->conn_count < MIME_NLM_MAX_CONNS; i++) {
        raw[i].in.v4_probe = v4_probe;
        raw[i].in.v6_probe = v6_probe;
        uint32_t conn = MimeNlmClassifyInterface(&raw[i].in);
        if (!conn)
            continue;

        MIME_NLM_WIRE_CONN *c = &resp->conns[resp->conn_count];
        guid_to_wire(&raw[i].conn_guid, &c->connection_id);
        guid_to_wire(&raw[i].adapter_guid, &c->adapter_id);
        guid_to_wire(&raw[i].network_guid, &c->network_id);
        c->connectivity = conn;
        c->domain_type = MIME_NLM_DOMAIN_NONE;
        c->cost = MIME_NLM_COST_UNRESTRICTED;
        c->connected = 1;
        c->v4_probe = v4_probe;
        c->v6_probe = v6_probe;
        all_conns[resp->conn_count] = conn;
        resp->conn_count++;

        /* Find or add corresponding network profile entry. */
        uint32_t net_idx = resp->net_count;
        for (uint32_t j = 0; j < resp->net_count; j++) {
            if (wire_guid_equal(&resp->nets[j].network_id, &c->network_id)) {
                net_idx = j;
                break;
            }
        }
        if (net_idx == resp->net_count && resp->net_count < MIME_NLM_MAX_NETS) {
            MIME_NLM_WIRE_NET *net = &resp->nets[resp->net_count++];
            memset(net, 0, sizeof(*net));
            net->network_id = c->network_id;
            net->connectivity = conn;
            net->domain_type = MIME_NLM_DOMAIN_NONE;
            net->connected = 1;
            net->v4_probe = v4_probe;
            net->v6_probe = v6_probe;
            BOOL has_gw = raw[i].in.has_v4_default_route || raw[i].in.has_v6_default_route;
            if (has_gw)
                named_count++;
            BOOL was_connected = FALSE;
            for (uint32_t k = 0; k < prev_connected_count; k++) {
                if (wire_guid_equal(&prev_connected[k], &net->network_id)) {
                    was_connected = TRUE;
                    break;
                }
            }
            load_or_create_profile(&net->network_id, has_gw, named_count, !was_connected, net);
        } else if (net_idx < resp->net_count) {
            uint32_t pair[2] = {resp->nets[net_idx].connectivity, conn};
            resp->nets[net_idx].connectivity = MimeNlmAggregateConnectivity(pair, 2);
        }
    }

    uint32_t connected_count = resp->net_count;
    append_disconnected_profiles(resp);

    resp->machine_connectivity = MimeNlmAggregateConnectivity(all_conns, resp->conn_count);
    resp->machine_cost = resp->machine_connectivity ? MIME_NLM_COST_UNRESTRICTED : MIME_NLM_COST_UNKNOWN;

    uint64_t sh = hash_snapshot(resp);
    AcquireSRWLockExclusive(&g_state_lock);
    g_connected_net_count = connected_count;
    for (uint32_t i = 0; i < connected_count; i++)
        g_connected_nets[i] = resp->nets[i].network_id;
    if (g_last_snap_hash && g_last_snap_hash != sh) {
        g_generation++;
        WakeAllConditionVariable(&g_state_cv);
    }
    g_last_snap_hash = sh;
    resp->generation = g_generation;
    ReleaseSRWLockExclusive(&g_state_lock);

    return TRUE;
}

void NpStateInit(HANDLE stop_event)
{
    AcquireSRWLockExclusive(&g_state_lock);
    g_stop_event = stop_event;
    g_shutting_down = FALSE;
    g_probe_tick = 0;
    g_connected_net_count = 0;
    ReleaseSRWLockExclusive(&g_state_lock);
}

void NpStateShutdown(void)
{
    AcquireSRWLockExclusive(&g_state_lock);
    g_shutting_down = TRUE;
    g_generation++;
    WakeAllConditionVariable(&g_state_cv);
    ReleaseSRWLockExclusive(&g_state_lock);
}

void NpStateNotifyChange(BOOL force_probe)
{
    AcquireSRWLockExclusive(&g_state_lock);
    if (force_probe)
        g_probe_tick = 0;
    g_generation++;
    WakeAllConditionVariable(&g_state_cv);
    ReleaseSRWLockExclusive(&g_state_lock);
}

BOOL NpWaitForChange(uint64_t since_gen, uint32_t timeout_ms, MIME_NLM_RESP *resp)
{
    if (timeout_ms > 5000)
        timeout_ms = 5000;
    ULONGLONG deadline = GetTickCount64() + timeout_ms;
    BOOL changed = FALSE;

    AcquireSRWLockExclusive(&g_state_lock);
    while (!g_shutting_down && g_generation <= since_gen) {
        ULONGLONG now = GetTickCount64();
        if (now >= deadline)
            break;
        SleepConditionVariableSRW(&g_state_cv, &g_state_lock, (DWORD)(deadline - now), 0);
    }
    changed = !g_shutting_down && g_generation > since_gen;
    BOOL stopping = g_shutting_down;
    ReleaseSRWLockExclusive(&g_state_lock);

    if (stopping) {
        memset(resp, 0, sizeof(*resp));
        resp->magic = MIME_NLM_WIRE_MAGIC;
        resp->version = MIME_NLM_WIRE_VERSION;
        resp->hr = HRESULT_FROM_WIN32(ERROR_SHUTDOWN_IN_PROGRESS);
        return TRUE;
    }

    NpBuildSnapshot(resp, FALSE);
    resp->changed = (changed || resp->generation > since_gen) ? 1u : 0u;
    return TRUE;
}

static BOOL caller_is_admin(HANDLE pipe)
{
    static const DWORD mapping[4] = {0x20001, 0x20002, 0x20004, 0xF0007};
    if (!ImpersonateNamedPipeClient(pipe))
        return FALSE;
    HANDLE token = nullptr;
    BOOL ok = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY_, TRUE, &token);
    RevertToSelf();
    if (!ok || !token)
        return FALSE;

    PSECURITY_DESCRIPTOR sd = nullptr;
    BOOL allowed = FALSE;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(L"O:SYG:SYD:(A;;GA;;;SY)(A;;GA;;;BA)", 1, &sd, nullptr) &&
        sd) {
        BYTE privs[64];
        DWORD priv_len = sizeof(privs), granted = 0;
        BOOL status = FALSE;
        if (AccessCheck(sd, token, 0x0002, (PVOID)mapping, privs, &priv_len, &granted, &status) && status)
            allowed = TRUE;
        LocalFree(sd);
    }
    CloseHandle(token);
    return allowed;
}

HRESULT NpSetProfileProperty(HANDLE pipe, uint32_t op, const MIME_NLM_GUID *network_id, uint32_t param,
                             const uint16_t *text)
{
    if (!caller_is_admin(pipe))
        return E_ACCESSDENIED;

    WCHAR gstr[48], path[160];
    format_wire_guid(network_id, gstr);
    _snwprintf(path, RTL_NUMBER_OF(path), L"%ls\\%ls", PROFILES_REG_KEY, gstr);
    path[RTL_NUMBER_OF(path) - 1] = 0;

    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, path, 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &key, nullptr) !=
        ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

    HRESULT hr = S_OK;
    if (op == MIME_NLM_OP_SET_NAME || op == MIME_NLM_OP_SET_DESC) {
        if (!text || !text[0]) {
            hr = E_INVALIDARG;
        } else {
            WCHAR safe[MIME_NLM_STR_MAX];
            size_t len = 0;
            for (; len < MIME_NLM_STR_MAX - 1 && text[len]; len++)
                safe[len] = (WCHAR)text[len];
            safe[len] = 0;
            const WCHAR *val_name = (op == MIME_NLM_OP_SET_NAME) ? L"ProfileName" : L"Description";
            LSTATUS st = RegSetValueExW(key, val_name, 0, REG_SZ, (const BYTE *)safe,
                                        (DWORD)(len + 1) * sizeof(WCHAR));
            if (st != ERROR_SUCCESS)
                hr = HRESULT_FROM_WIN32(st);
        }
    } else if (op == MIME_NLM_OP_SET_CATEGORY) {
        if (param > MIME_NLM_CAT_DOMAIN_AUTHENTICATED) {
            hr = E_INVALIDARG;
        } else {
            DWORD cat = param;
            LSTATUS st = RegSetValueExW(key, L"Category", 0, REG_DWORD, (const BYTE *)&cat, sizeof(cat));
            if (st != ERROR_SUCCESS)
                hr = HRESULT_FROM_WIN32(st);
        }
    } else {
        hr = E_INVALIDARG;
    }

    RegCloseKey(key);
    if (SUCCEEDED(hr))
        NpStateNotifyChange(FALSE);
    return hr;
}

/* ------------------------------------------------------------------ Private COM Objects (f059409f/93b87d1b) */

enum {
    MANAGER_ENUM_NETWORK_INTERFACES = 5,
    MANAGER_IS_CONNECTED_TO_INTERNET = 15,
    MANAGER_IS_CONNECTED = 16,
    MANAGER_GET_CONNECTIVITY = 17,
    MANAGER_GET_COST = 18,
    MANAGER_ENUM_NETWORK_INTERFACES_EX = 29,
    MANAGER_METHODS = 34,
};
enum { INTERFACE_GET_INTERFACE_GUID = 4, INTERFACE_GET_STATE = 7, INTERFACE_GET_COST = 8, INTERFACE_METHODS = 10 };
enum { ENUM_NEXT = 3, ENUM_SKIP, ENUM_RESET, ENUM_CLONE, ENUM_METHODS };

typedef struct NP_INTERFACE_INFO {
    GUID Guid;
    ULONG State;
    ULONG Cost;
} NP_INTERFACE_INFO;

typedef struct NP_OBJECT NP_OBJECT;
typedef struct NP_MANAGER NP_MANAGER;
typedef struct NP_CONN_POINT NP_CONN_POINT;

struct NP_OBJECT {
    const void *const *Table;
    LIST_ENTRY Links;
    LONG Refs;
    const GUID *Iid;
    void (*Destroy)(NP_OBJECT *);
};

typedef struct NP_INTERFACE {
    NP_OBJECT Object;
    NP_INTERFACE_INFO Info;
} NP_INTERFACE;

typedef struct NP_ENUM {
    NP_OBJECT Object;
    ULONG At, Count;
    NP_INTERFACE_INFO Items[];
} NP_ENUM;

static SRWLOCK g_lock = SRWLOCK_INIT;
static LIST_ENTRY g_objects = {&g_objects, &g_objects};

static void *object_new(SIZE_T size, const void *const *table, const GUID *iid)
{
    NP_OBJECT *o = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, size);
    if (!o)
        return nullptr;
    o->Table = table;
    o->Refs = 1;
    o->Iid = iid;
    AcquireSRWLockExclusive(&g_lock);
    InsertTailList(&g_objects, &o->Links);
    ReleaseSRWLockExclusive(&g_lock);
    return o;
}

static HRESULT STDMETHODCALLTYPE object_qi(NP_OBJECT *o, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    if (!IsEqualGUID(iid, &IID_IUnknown) && !IsEqualGUID(iid, o->Iid)) {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&o->Refs);
    *out = o;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE object_addref(NP_OBJECT *o)
{
    return (ULONG)InterlockedIncrement(&o->Refs);
}

static ULONG STDMETHODCALLTYPE object_release(NP_OBJECT *o)
{
    AcquireSRWLockExclusive(&g_lock);
    LONG refs = InterlockedDecrement(&o->Refs);
    if (!refs)
        RemoveEntryList(&o->Links);
    ReleaseSRWLockExclusive(&g_lock);
    if (!refs) {
        if (o->Destroy)
            o->Destroy(o);
        LocalFree(o);
    }
    return (ULONG)refs;
}

void NpDisconnectObjects(void)
{
    for (;;) {
        NP_OBJECT *o = nullptr;
        AcquireSRWLockExclusive(&g_lock);
        if (!IsListEmpty(&g_objects)) {
            o = CONTAINING_RECORD(g_objects.Flink, NP_OBJECT, Links);
            RemoveEntryList(&o->Links);
            InitializeListHead(&o->Links);
            InterlockedIncrement(&o->Refs);
        }
        ReleaseSRWLockExclusive(&g_lock);
        if (!o)
            return;
        CoDisconnectObject((IUnknown *)o, 0);
        object_release(o);
    }
}

static HRESULT STDMETHODCALLTYPE not_implemented(void *self)
{
    (void)self;
    return E_NOTIMPL;
}

static HRESULT take_interfaces(NP_INTERFACE_INFO **out, ULONG *count)
{
    *out = nullptr;
    *count = 0;
    MIME_NLM_RESP *snap = LocalAlloc(LMEM_FIXED, sizeof(*snap));
    if (!snap)
        return E_OUTOFMEMORY;
    NpBuildSnapshot(snap, FALSE);
    if (FAILED(snap->hr)) {
        HRESULT hr = snap->hr;
        LocalFree(snap);
        return hr;
    }
    NP_INTERFACE_INFO *items =
        LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, (snap->conn_count ? snap->conn_count : 1) * sizeof(*items));
    if (!items) {
        LocalFree(snap);
        return E_OUTOFMEMORY;
    }
    for (uint32_t i = 0; i < snap->conn_count; i++) {
        memcpy(&items[i].Guid, &snap->conns[i].adapter_id, sizeof(GUID));
        items[i].State = MimeNlmToNpState(snap->conns[i].connectivity);
        items[i].Cost = snap->conns[i].cost;
    }
    *out = items;
    *count = snap->conn_count;
    LocalFree(snap);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE interface_guid(NP_INTERFACE *i, GUID *out)
{
    if (!out)
        return E_POINTER;
    *out = i->Info.Guid;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE interface_state(NP_INTERFACE *i, ULONG *out)
{
    if (!out)
        return E_POINTER;
    *out = i->Info.State;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE interface_cost(NP_INTERFACE *i, ULONG *out)
{
    if (!out)
        return E_POINTER;
    *out = i->Info.Cost;
    return S_OK;
}

static const void *const g_interface_table[INTERFACE_METHODS] = {
    object_qi,
    object_addref,
    object_release,
    not_implemented,
    [INTERFACE_GET_INTERFACE_GUID] = interface_guid,
    not_implemented,
    not_implemented,
    [INTERFACE_GET_STATE] = interface_state,
    [INTERFACE_GET_COST] = interface_cost,
    not_implemented,
};

static const void *const g_enum_table[ENUM_METHODS];

static NP_ENUM *enum_new(const NP_INTERFACE_INFO *items, ULONG count, ULONG at)
{
    NP_ENUM *e = object_new(sizeof(*e) + count * sizeof(*items), g_enum_table, &IID_IEnumNetworkInterfacePrivate);
    if (!e)
        return nullptr;
    e->Count = count;
    e->At = at;
    if (count)
        memcpy(e->Items, items, count * sizeof(*items));
    return e;
}

static HRESULT STDMETHODCALLTYPE enum_next(NP_ENUM *e, ULONG count, NP_INTERFACE **out, ULONG *fetched)
{
    if (!out || (!fetched && count != 1))
        return E_POINTER;
    ULONG done = 0;
    HRESULT hr = S_OK;
    AcquireSRWLockExclusive(&g_lock);
    ULONG at = e->At;
    ULONG available = e->Count - at < count ? e->Count - at : count;
    e->At += available;
    ReleaseSRWLockExclusive(&g_lock);
    for (; done < available; done++) {
        NP_INTERFACE *i = object_new(sizeof(*i), g_interface_table, &IID_INetworkInterfacePrivate);
        if (!i) {
            hr = E_OUTOFMEMORY;
            break;
        }
        i->Info = e->Items[at + done];
        out[done] = i;
    }
    if (FAILED(hr)) {
        while (done)
            object_release(&out[--done]->Object);
    }
    if (fetched)
        *fetched = done;
    return FAILED(hr) ? hr : done == count ? S_OK : S_FALSE;
}

static HRESULT STDMETHODCALLTYPE enum_skip(NP_ENUM *e, ULONG count)
{
    AcquireSRWLockExclusive(&g_lock);
    ULONG available = e->Count - e->At < count ? e->Count - e->At : count;
    e->At += available;
    ReleaseSRWLockExclusive(&g_lock);
    return available == count ? S_OK : S_FALSE;
}

static HRESULT STDMETHODCALLTYPE enum_reset(NP_ENUM *e)
{
    AcquireSRWLockExclusive(&g_lock);
    e->At = 0;
    ReleaseSRWLockExclusive(&g_lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE enum_clone(NP_ENUM *e, NP_ENUM **out)
{
    if (!out)
        return E_POINTER;
    *out = enum_new(e->Items, e->Count, e->At);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static const void *const g_enum_table[ENUM_METHODS] = {
    object_qi, object_addref, object_release, enum_next, enum_skip, enum_reset, enum_clone,
};

static HRESULT STDMETHODCALLTYPE manager_enum_ex(NP_OBJECT *m, int kind, NP_ENUM **out)
{
    (void)m;
    (void)kind;
    if (!out)
        return E_POINTER;
    *out = nullptr;
    NP_INTERFACE_INFO *items;
    ULONG count;
    HRESULT hr = take_interfaces(&items, &count);
    if (FAILED(hr))
        return hr;
    *out = enum_new(items, count, 0);
    LocalFree(items);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE manager_enum(NP_OBJECT *m, NP_ENUM **out)
{
    return manager_enum_ex(m, 0, out);
}

static HRESULT machine_state(ULONG *state)
{
    NP_INTERFACE_INFO *items;
    ULONG count;
    *state = 0;
    HRESULT hr = take_interfaces(&items, &count);
    if (FAILED(hr))
        return hr;
    for (ULONG i = 0; i < count; i++)
        *state |= items[i].State;
    if (*state & NP_STATE_IPV4_INTERNET)
        *state &= ~NP_STATE_IPV4_LOCAL;
    if (*state & NP_STATE_IPV6_INTERNET)
        *state &= ~NP_STATE_IPV6_LOCAL;
    LocalFree(items);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE manager_connected_to_internet(NP_OBJECT *m, VARIANT_BOOL *out)
{
    (void)m;
    if (!out)
        return E_POINTER;
    ULONG state;
    HRESULT hr = machine_state(&state);
    *out = state & (NP_STATE_IPV4_INTERNET | NP_STATE_IPV6_INTERNET) ? VARIANT_TRUE : VARIANT_FALSE;
    return hr;
}

static HRESULT STDMETHODCALLTYPE manager_connected(NP_OBJECT *m, VARIANT_BOOL *out)
{
    (void)m;
    if (!out)
        return E_POINTER;
    ULONG state;
    HRESULT hr = machine_state(&state);
    *out = state ? VARIANT_TRUE : VARIANT_FALSE;
    return hr;
}

static HRESULT STDMETHODCALLTYPE manager_connectivity(NP_OBJECT *m, ULONG *out)
{
    (void)m;
    if (!out)
        return E_POINTER;
    return machine_state(out);
}

static HRESULT STDMETHODCALLTYPE manager_cost(NP_OBJECT *m, ULONG *out)
{
    (void)m;
    if (!out)
        return E_POINTER;
    ULONG state = 0;
    HRESULT hr = machine_state(&state);
    *out = (SUCCEEDED(hr) && state) ? NP_COST_UNRESTRICTED : MIME_NLM_COST_UNKNOWN;
    return hr;
}

#define NP_CP_COUNT 6

typedef struct NP_SINK_NODE {
  LIST_ENTRY Link;
  IUnknown *Sink;
  DWORD Cookie;
} NP_SINK_NODE;

struct NP_CONN_POINT {
  NP_OBJECT Object;
  NP_MANAGER *Manager;
  GUID EventIid;
  LIST_ENTRY Sinks;
  DWORD NextCookie;
};

struct NP_MANAGER {
  NP_OBJECT Object;
  const void *const *CpcTable;
  NP_CONN_POINT *Points[NP_CP_COUNT];
};

typedef struct NP_ENUM_CPS {
  NP_OBJECT Object;
  ULONG At;
  ULONG Count;
  NP_CONN_POINT *Items[NP_CP_COUNT];
} NP_ENUM_CPS;

typedef struct NP_ENUM_CONNS {
  NP_OBJECT Object;
  ULONG At;
  ULONG Count;
  CONNECTDATA Items[];
} NP_ENUM_CONNS;

static const GUID *const g_cp_iids[NP_CP_COUNT] = {
  &IID_INotifyNetworkListManagerEventsPrivate,
  &IID_INotifyNetworkEventsPrivate,
  &IID_INotifyNetworkSignatureEventsPrivate,
  &IID_INotifyNetworkInterfaceEventsPrivate,
  &IID_INotifyNetworkGlobalCostEventsPrivate,
  &IID_INotifyNetworkGlobalStateEventsPrivate,
};

static const void *const g_cpc_table[5];
static const void *const g_cp_table[8];
static const void *const g_enum_cps_table[7];
static const void *const g_enum_conns_table[7];

static void enum_conns_destroy(NP_OBJECT *o) {
  NP_ENUM_CONNS *e = (NP_ENUM_CONNS *)o;
  for (ULONG i = 0; i < e->Count; i++) {
    if (e->Items[i].pUnk)
      e->Items[i].pUnk->lpVtbl->Release(e->Items[i].pUnk);
  }
}

static NP_ENUM_CONNS *enum_conns_new(const CONNECTDATA *items, ULONG count,
                                     ULONG at) {
  NP_ENUM_CONNS *e = object_new(sizeof(*e) + count * sizeof(*items),
                                g_enum_conns_table, &IID_IEnumConnections);
  if (!e)
    return nullptr;
  e->Object.Destroy = enum_conns_destroy;
  e->At = at;
  e->Count = count;
  for (ULONG i = 0; i < count; i++) {
    e->Items[i] = items[i];
    if (e->Items[i].pUnk)
      e->Items[i].pUnk->lpVtbl->AddRef(e->Items[i].pUnk);
  }
  return e;
}

static HRESULT STDMETHODCALLTYPE enum_conns_next(NP_ENUM_CONNS *e, ULONG count,
                                                 CONNECTDATA *out,
                                                 ULONG *fetched) {
  if (!out || (!fetched && count != 1))
    return E_POINTER;
  AcquireSRWLockExclusive(&g_lock);
  ULONG at = e->At;
  ULONG avail = e->Count - at < count ? e->Count - at : count;
  e->At += avail;
  ReleaseSRWLockExclusive(&g_lock);
  for (ULONG i = 0; i < avail; i++) {
    out[i] = e->Items[at + i];
    if (out[i].pUnk)
      out[i].pUnk->lpVtbl->AddRef(out[i].pUnk);
  }
  if (fetched)
    *fetched = avail;
  return avail == count ? S_OK : S_FALSE;
}

static HRESULT STDMETHODCALLTYPE enum_conns_skip(NP_ENUM_CONNS *e,
                                                 ULONG count) {
  AcquireSRWLockExclusive(&g_lock);
  ULONG avail = e->Count - e->At < count ? e->Count - e->At : count;
  e->At += avail;
  ReleaseSRWLockExclusive(&g_lock);
  return avail == count ? S_OK : S_FALSE;
}

static HRESULT STDMETHODCALLTYPE enum_conns_reset(NP_ENUM_CONNS *e) {
  AcquireSRWLockExclusive(&g_lock);
  e->At = 0;
  ReleaseSRWLockExclusive(&g_lock);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE enum_conns_clone(NP_ENUM_CONNS *e,
                                                  IEnumConnections **out) {
  if (!out)
    return E_POINTER;
  *out = (IEnumConnections *)enum_conns_new(e->Items, e->Count, e->At);
  return *out ? S_OK : E_OUTOFMEMORY;
}

static const void *const g_enum_conns_table[7] = {
  object_qi,        object_addref,    object_release,  enum_conns_next,
  enum_conns_skip,  enum_conns_reset, enum_conns_clone,
};

static void cp_destroy(NP_OBJECT *o) {
  NP_CONN_POINT *cp = (NP_CONN_POINT *)o;
  LIST_ENTRY dead;
  InitializeListHead(&dead);
  AcquireSRWLockExclusive(&g_lock);
  while (!IsListEmpty(&cp->Sinks)) {
    LIST_ENTRY *e = RemoveHeadList(&cp->Sinks);
    InsertTailList(&dead, e);
  }
  ReleaseSRWLockExclusive(&g_lock);
  while (!IsListEmpty(&dead)) {
    NP_SINK_NODE *n = CONTAINING_RECORD(RemoveHeadList(&dead), NP_SINK_NODE,
                                        Link);
    if (n->Sink)
      n->Sink->lpVtbl->Release(n->Sink);
    LocalFree(n);
  }
}

static HRESULT STDMETHODCALLTYPE cp_get_interface(NP_CONN_POINT *cp,
                                                  GUID *out) {
  if (!out)
    return E_POINTER;
  *out = cp->EventIid;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE
cp_get_container(NP_CONN_POINT *cp, IConnectionPointContainer **out) {
  if (!out)
    return E_POINTER;
  *out = nullptr;
  AcquireSRWLockExclusive(&g_lock);
  NP_MANAGER *m = cp->Manager;
  if (m && InterlockedIncrement(&m->Object.Refs) > 1) {
    *out = (IConnectionPointContainer *)&m->CpcTable;
  }
  else {
    if (m)
      InterlockedDecrement(&m->Object.Refs);
    m = nullptr;
  }
  ReleaseSRWLockExclusive(&g_lock);
  return m ? S_OK : HRESULT_FROM_WIN32(ERROR_NOT_READY);
}

static HRESULT set_proxy_blanket(IUnknown *proxy)
{
  HRESULT hr = CoSetProxyBlanket(
    proxy, 0xFFFFFFFFu, 0u, (OLECHAR *)(LONG_PTR)-1, 0u, 3u, nullptr, 0x20u);
  return hr == E_NOINTERFACE ? S_OK : hr;
}

static HRESULT STDMETHODCALLTYPE cp_advise(NP_CONN_POINT *cp, IUnknown *unk,
                                           DWORD *cookie)
{
  if (!cookie)
    return E_POINTER;
  *cookie = 0;
  if (!unk)
    return E_INVALIDARG;
  HRESULT imp = CoImpersonateClient();
  BOOL impersonated = (imp == S_OK);
  if (FAILED(imp) && imp != (HRESULT)0x80010117L)
    return imp;
  set_proxy_blanket(unk);
  void *sink = nullptr;
  HRESULT hr = unk->lpVtbl->QueryInterface(unk, &cp->EventIid, &sink);
  if (hr == E_NOINTERFACE)
    hr = CONNECT_E_CANNOTCONNECT;
  if (SUCCEEDED(hr))
    set_proxy_blanket((IUnknown *)sink);
  if (impersonated)
    CoRevertToSelf();
  if (FAILED(hr))
    return hr;
  NP_SINK_NODE *node = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, sizeof(*node));
  if (!node) {
    ((IUnknown *)sink)->lpVtbl->Release((IUnknown *)sink);
    return E_OUTOFMEMORY;
  }
  node->Sink = (IUnknown *)sink;
  AcquireSRWLockExclusive(&g_lock);
  for (;;) {
    DWORD c = cp->NextCookie++;
    if (c == 0 || c == (DWORD)-1)
      continue;
    node->Cookie = c;
    break;
  }
  InsertTailList(&cp->Sinks, &node->Link);
  ReleaseSRWLockExclusive(&g_lock);
  *cookie = node->Cookie;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cp_unadvise(NP_CONN_POINT *cp, DWORD cookie) {
  NP_SINK_NODE *found = nullptr;
  AcquireSRWLockExclusive(&g_lock);
  for (LIST_ENTRY *e = cp->Sinks.Flink; e != &cp->Sinks; e = e->Flink) {
    NP_SINK_NODE *n = CONTAINING_RECORD(e, NP_SINK_NODE, Link);
    if (n->Cookie == cookie) {
      RemoveEntryList(&n->Link);
      found = n;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_lock);
  if (!found)
    return (HRESULT)0x80070490L;
  if (found->Sink)
    found->Sink->lpVtbl->Release(found->Sink);
  LocalFree(found);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cp_enum_connections(NP_CONN_POINT *cp,
                                                     IEnumConnections **out) {
  if (!out)
    return E_POINTER;
  *out = nullptr;
  AcquireSRWLockExclusive(&g_lock);
  ULONG count = 0;
  for (LIST_ENTRY *e = cp->Sinks.Flink; e != &cp->Sinks; e = e->Flink)
    count++;
  CONNECTDATA *items = count ? LocalAlloc(LMEM_FIXED, count * sizeof(*items))
                             : nullptr;
  if (count && !items) {
    ReleaseSRWLockExclusive(&g_lock);
    return E_OUTOFMEMORY;
  }
  ULONG n = 0;
  for (LIST_ENTRY *e = cp->Sinks.Flink; e != &cp->Sinks; e = e->Flink) {
    NP_SINK_NODE *node = CONTAINING_RECORD(e, NP_SINK_NODE, Link);
    items[n].pUnk = node->Sink;
    items[n].dwCookie = node->Cookie;
    if (items[n].pUnk)
      items[n].pUnk->lpVtbl->AddRef(items[n].pUnk);
    n++;
  }
  ReleaseSRWLockExclusive(&g_lock);
  NP_ENUM_CONNS *en = enum_conns_new(items, n, 0);
  for (ULONG i = 0; i < n; i++) {
    if (items[i].pUnk)
      items[i].pUnk->lpVtbl->Release(items[i].pUnk);
  }
  if (items)
    LocalFree(items);
  if (!en)
    return E_OUTOFMEMORY;
  *out = (IEnumConnections *)en;
  return S_OK;
}

static const void *const g_cp_table[8] = {
  object_qi,       object_addref,  object_release,      cp_get_interface,
  cp_get_container, cp_advise,     cp_unadvise,         cp_enum_connections,
};

static void enum_cps_destroy(NP_OBJECT *o) {
  NP_ENUM_CPS *e = (NP_ENUM_CPS *)o;
  for (ULONG i = 0; i < e->Count; i++) {
    if (e->Items[i])
      object_release(&e->Items[i]->Object);
  }
}

static NP_ENUM_CPS *enum_cps_new(NP_CONN_POINT *const *items, ULONG count,
                                 ULONG at) {
  NP_ENUM_CPS *e =
      object_new(sizeof(*e), g_enum_cps_table, &IID_IEnumConnectionPoints);
  if (!e)
    return nullptr;
  e->Object.Destroy = enum_cps_destroy;
  e->At = at;
  e->Count = count;
  for (ULONG i = 0; i < count; i++) {
    e->Items[i] = items[i];
    object_addref(&items[i]->Object);
  }
  return e;
}

static HRESULT STDMETHODCALLTYPE enum_cps_next(NP_ENUM_CPS *e, ULONG count,
                                               IConnectionPoint **out,
                                               ULONG *fetched) {
  if (!out || (!fetched && count != 1))
    return E_POINTER;
  AcquireSRWLockExclusive(&g_lock);
  ULONG at = e->At;
  ULONG avail = e->Count - at < count ? e->Count - at : count;
  e->At += avail;
  ReleaseSRWLockExclusive(&g_lock);
  for (ULONG i = 0; i < avail; i++) {
    object_addref(&e->Items[at + i]->Object);
    out[i] = (IConnectionPoint *)e->Items[at + i];
  }
  if (fetched)
    *fetched = avail;
  return avail == count ? S_OK : S_FALSE;
}

static HRESULT STDMETHODCALLTYPE enum_cps_skip(NP_ENUM_CPS *e, ULONG count) {
  AcquireSRWLockExclusive(&g_lock);
  ULONG avail = e->Count - e->At < count ? e->Count - e->At : count;
  e->At += avail;
  ReleaseSRWLockExclusive(&g_lock);
  return avail == count ? S_OK : S_FALSE;
}

static HRESULT STDMETHODCALLTYPE enum_cps_reset(NP_ENUM_CPS *e) {
  AcquireSRWLockExclusive(&g_lock);
  e->At = 0;
  ReleaseSRWLockExclusive(&g_lock);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE enum_cps_clone(NP_ENUM_CPS *e,
                                                IEnumConnectionPoints **out) {
  if (!out)
    return E_POINTER;
  *out = (IEnumConnectionPoints *)enum_cps_new(e->Items, e->Count, e->At);
  return *out ? S_OK : E_OUTOFMEMORY;
}

static const void *const g_enum_cps_table[7] = {
  object_qi,      object_addref,  object_release, enum_cps_next,
  enum_cps_skip,  enum_cps_reset, enum_cps_clone,
};

static HRESULT STDMETHODCALLTYPE manager_qi(NP_MANAGER *m, REFIID iid,
                                            void **out) {
  if (!out)
    return E_POINTER;
  if (IsEqualGUID(iid, &IID_IUnknown) ||
      IsEqualGUID(iid, &IID_INetworkListManagerPrivate)) {
    InterlockedIncrement(&m->Object.Refs);
    *out = &m->Object;
    return S_OK;
  }
  if (IsEqualGUID(iid, &IID_IConnectionPointContainer)) {
    InterlockedIncrement(&m->Object.Refs);
    *out = &m->CpcTable;
    return S_OK;
  }
  *out = nullptr;
  return E_NOINTERFACE;
}

static HRESULT STDMETHODCALLTYPE cpc_qi(void *self, REFIID iid, void **out) {
  return manager_qi(CONTAINING_RECORD(self, NP_MANAGER, CpcTable), iid, out);
}

static ULONG STDMETHODCALLTYPE cpc_addref(void *self) {
  return object_addref(&CONTAINING_RECORD(self, NP_MANAGER, CpcTable)->Object);
}

static ULONG STDMETHODCALLTYPE cpc_release(void *self) {
  return object_release(&CONTAINING_RECORD(self, NP_MANAGER, CpcTable)->Object);
}

static HRESULT STDMETHODCALLTYPE
cpc_enum_points(void *self, IEnumConnectionPoints **out) {
  if (!out)
    return E_POINTER;
  NP_MANAGER *m = CONTAINING_RECORD(self, NP_MANAGER, CpcTable);
  *out = (IEnumConnectionPoints *)enum_cps_new(m->Points, NP_CP_COUNT, 0);
  return *out ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE cpc_find_point(void *self, REFIID iid,
                                                IConnectionPoint **out) {
  if (!out)
    return E_POINTER;
  *out = nullptr;
  NP_MANAGER *m = CONTAINING_RECORD(self, NP_MANAGER, CpcTable);
  for (ULONG i = 0; i < NP_CP_COUNT; i++) {
    if (IsEqualGUID(iid, &m->Points[i]->EventIid)) {
      object_addref(&m->Points[i]->Object);
      *out = (IConnectionPoint *)m->Points[i];
      return S_OK;
    }
  }
  return CONNECT_E_NOCONNECTION;
}

static const void *const g_cpc_table[5] = {
  cpc_qi, cpc_addref, cpc_release, cpc_enum_points, cpc_find_point,
};

static void manager_destroy(NP_OBJECT *o) {
  NP_MANAGER *m = (NP_MANAGER *)o;
  NP_CONN_POINT *points[NP_CP_COUNT];
  AcquireSRWLockExclusive(&g_lock);
  for (ULONG i = 0; i < NP_CP_COUNT; i++) {
    points[i] = m->Points[i];
    if (points[i])
      points[i]->Manager = nullptr;
    m->Points[i] = nullptr;
  }
  ReleaseSRWLockExclusive(&g_lock);
  for (ULONG i = 0; i < NP_CP_COUNT; i++) {
    if (points[i])
      object_release(&points[i]->Object);
  }
}

static const void *const g_manager_table[MANAGER_METHODS] = {
    manager_qi,      object_addref,   object_release,  not_implemented, not_implemented,
    [MANAGER_ENUM_NETWORK_INTERFACES] = manager_enum,
    not_implemented, not_implemented, not_implemented, not_implemented, not_implemented,
    not_implemented, not_implemented, not_implemented, not_implemented,
    [MANAGER_IS_CONNECTED_TO_INTERNET] = manager_connected_to_internet,
    [MANAGER_IS_CONNECTED] = manager_connected,
    [MANAGER_GET_CONNECTIVITY] = manager_connectivity,
    [MANAGER_GET_COST] = manager_cost,
    not_implemented, not_implemented, not_implemented, not_implemented, not_implemented,
    not_implemented, not_implemented, not_implemented, not_implemented, not_implemented,
    [MANAGER_ENUM_NETWORK_INTERFACES_EX] = manager_enum_ex,
    not_implemented, not_implemented, not_implemented, not_implemented,
};

HRESULT NpManagerCreate(REFIID iid, void **out) {
  if (!IsEqualGUID(iid, &IID_IUnknown) &&
      !IsEqualGUID(iid, &IID_INetworkListManagerPrivate) &&
      !IsEqualGUID(iid, &IID_IConnectionPointContainer)) {
    return E_NOINTERFACE;
  }
  NP_MANAGER *m =
      object_new(sizeof(*m), g_manager_table, &IID_INetworkListManagerPrivate);
  if (!m)
    return E_OUTOFMEMORY;
  m->Object.Destroy = manager_destroy;
  m->CpcTable = g_cpc_table;
  for (ULONG i = 0; i < NP_CP_COUNT; i++) {
    NP_CONN_POINT *cp =
        object_new(sizeof(*cp), g_cp_table, &IID_IConnectionPoint);
    if (!cp) {
      object_release(&m->Object);
      return E_OUTOFMEMORY;
    }
    cp->Object.Destroy = cp_destroy;
    cp->Manager = m;
    cp->EventIid = *g_cp_iids[i];
    InitializeListHead(&cp->Sinks);
    cp->NextCookie = 1;
    m->Points[i] = cp;
  }
  if (IsEqualGUID(iid, &IID_IConnectionPointContainer))
    *out = &m->CpcTable;
  else
    *out = &m->Object;
  return S_OK;
}
