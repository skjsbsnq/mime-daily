#include <mime/win32/iphlpapi.h>

/*
 * Independent x64/x86 PE regression. Link kernel32.lib + ws2_32.lib only; IPHLPAPI is loaded by name so this
 * also tests unsuffixed exports without depending on a regenerated x86 iphlpapi import library.
 * Uses only private loopback TCP sockets. No vendor DLL, Internet request, VM management or install step.
 * EStats/echo checks require honest unsupported failures; ICMP endpoints are real if the host permits ping sockets.
 */
static __typeof__(&GetTcp6Table) tcp6;
static __typeof__(&GetExtendedTcpTable) extended;
static __typeof__(&GetPerTcpConnectionEStats) get4;
static __typeof__(&GetPerTcp6ConnectionEStats) get6;
static __typeof__(&SetPerTcpConnectionEStats) set4;
static __typeof__(&SetPerTcp6ConnectionEStats) set6;
static __typeof__(&IcmpCreateFile) icmp_create;
static __typeof__(&IcmpCloseHandle) icmp_close;
static __typeof__(&IcmpSendEcho) icmp_send;
static unsigned failures;

MIME_STATIC_ASSERT(sizeof(MIB_TCP6ROW) == 52, "basic IPv6 row stride, both bitnesses");
MIME_FIELD_AT(MIB_TCP6ROW, dwState, 0);
MIME_FIELD_AT(MIB_TCP6ROW, dwLocalScopeId, 20);
MIME_FIELD_AT(MIB_TCP6ROW, dwRemoteScopeId, 44);
MIME_FIELD_AT(MIB_TCP6TABLE, table, 4);
MIME_STATIC_ASSERT(sizeof(TCP_ESTATS_DATA_RW_v0) == 1, "EStats RW uses BOOLEAN, not BOOL");

static void report(BOOL ok, const char *name)
{
    DWORD written, length = 0;
    const char *prefix = ok ? "PASS " : "FAIL ";
    WriteFile(GetStdHandle((DWORD)-11), prefix, 5, &written, nullptr);
    while (name[length]) length++;
    WriteFile(GetStdHandle((DWORD)-11), name, length, &written, nullptr);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &written, nullptr);
    failures += !ok;
}

static void fill(void *p, SIZE_T n, BYTE value)
{
    BYTE *bytes = p;
    for (SIZE_T i = 0; i < n; i++) bytes[i] = value;
}

static BOOL all_bytes(const void *p, SIZE_T n, BYTE value)
{
    const BYTE *bytes = p;
    for (SIZE_T i = 0; i < n; i++) if (bytes[i] != value) return FALSE;
    return TRUE;
}

static BOOL equal(const void *a, const void *b, SIZE_T n)
{
    const BYTE *aa = a, *bb = b;
    for (SIZE_T i = 0; i < n; i++) if (aa[i] != bb[i]) return FALSE;
    return TRUE;
}

static DWORD WINAPI watchdog(PVOID unused)
{
    Sleep(15000);
    report(FALSE, "network regression exceeded 15-second deadline");
    ExitProcess(2);
    return 2;
}

static BOOL load_api(void)
{
    HMODULE ip = LoadLibraryW(L"iphlpapi.dll");
    report(ip != nullptr, "load iphlpapi without vendor dependencies");
    if (!ip) return FALSE;
#define LOAD(variable, name) do { \
    variable = (__typeof__(variable))GetProcAddress(ip, name); \
    report(variable != nullptr, "unsuffixed export " name); \
} while (0)
    LOAD(tcp6, "GetTcp6Table");
    LOAD(extended, "GetExtendedTcpTable");
    LOAD(get4, "GetPerTcpConnectionEStats");
    LOAD(get6, "GetPerTcp6ConnectionEStats");
    LOAD(set4, "SetPerTcpConnectionEStats");
    LOAD(set6, "SetPerTcp6ConnectionEStats");
    LOAD(icmp_create, "IcmpCreateFile");
    LOAD(icmp_close, "IcmpCloseHandle");
    LOAD(icmp_send, "IcmpSendEcho");
#undef LOAD
    return tcp6 && extended && get4 && get6 && set4 && set6 && icmp_create && icmp_close && icmp_send;
}

typedef struct {
    SOCKET listener, client, accepted;
    SOCKADDR_INET listen_address, client_address, peer_address;
} CONNECTION;

static int address_size(ADDRESS_FAMILY family)
{
    return family == AF_INET6 ? sizeof(SOCKADDR_IN6) : sizeof(SOCKADDR_IN);
}

static void close_connection(CONNECTION *c)
{
    if (c->accepted != INVALID_SOCKET) closesocket(c->accepted);
    if (c->client != INVALID_SOCKET) closesocket(c->client);
    if (c->listener != INVALID_SOCKET) closesocket(c->listener);
}

static BOOL open_connection(CONNECTION *c, ADDRESS_FAMILY family, BOOL active)
{
    fill(c, sizeof(*c), 0);
    c->listener = c->client = c->accepted = INVALID_SOCKET;
    c->listen_address.si_family = family;
    if (family == AF_INET6)
        c->listen_address.Ipv6.sin6_addr.u.Byte[15] = 1;
    else
        c->listen_address.Ipv4.sin_addr.S_un.S_addr = htonl(INADDR_LOOPBACK);
    int length = address_size(family);
    c->listener = socket(family, SOCK_STREAM, IPPROTO_TCP);
    if (c->listener == INVALID_SOCKET ||
        bind(c->listener, (SOCKADDR *)&c->listen_address, length) || listen(c->listener, 2) ||
        getsockname(c->listener, (SOCKADDR *)&c->listen_address, &length))
        return FALSE;
    if (!active) return TRUE;
    c->client = socket(family, SOCK_STREAM, IPPROTO_TCP);
    if (c->client == INVALID_SOCKET || connect(c->client, (SOCKADDR *)&c->listen_address, length))
        return FALSE;
    c->accepted = accept(c->listener, nullptr, nullptr);
    if (c->accepted == INVALID_SOCKET) return FALSE;
    length = address_size(family);
    if (getsockname(c->client, (SOCKADDR *)&c->client_address, &length)) return FALSE;
    length = address_size(family);
    if (getpeername(c->client, (SOCKADDR *)&c->peer_address, &length)) return FALSE;
    /* A real exchange: a connection/table is not a fabricated success with zero network activity. */
    const char message[] = {'M', 'i', 'm', 'e'};
    char received[4];
    if (send(c->client, message, sizeof(message), 0) != sizeof(message)) return FALSE;
    int offset = 0;
    while (offset < sizeof(received)) {
        int n = recv(c->accepted, received + offset, sizeof(received) - offset, 0);
        if (n <= 0) return FALSE;
        offset += n;
    }
    return equal(message, received, sizeof(message));
}

static MIB_TCP6ROW row6(const SOCKADDR_INET *local, const SOCKADDR_INET *remote, DWORD state)
{
    MIB_TCP6ROW row = {};
    row.dwState = state;
    row.LocalAddr = local->Ipv6.sin6_addr;
    row.dwLocalScopeId = local->Ipv6.sin6_scope_id;
    row.dwLocalPort = local->Ipv6.sin6_port;
    if (remote) {
        row.RemoteAddr = remote->Ipv6.sin6_addr;
        row.dwRemoteScopeId = remote->Ipv6.sin6_scope_id;
        row.dwRemotePort = remote->Ipv6.sin6_port;
    }
    return row;
}

static int address_compare(const IN6_ADDR *a, const IN6_ADDR *b)
{
    for (unsigned i = 0; i < 16; i++)
        if (a->u.Byte[i] != b->u.Byte[i]) return a->u.Byte[i] < b->u.Byte[i] ? -1 : 1;
    return 0;
}

static int row_compare(const MIB_TCP6ROW *a, const MIB_TCP6ROW *b)
{
    int cmp = address_compare(&a->LocalAddr, &b->LocalAddr);
    if (cmp) return cmp;
    if (a->dwLocalScopeId != b->dwLocalScopeId) return a->dwLocalScopeId < b->dwLocalScopeId ? -1 : 1;
    USHORT ap = ntohs((USHORT)a->dwLocalPort), bp = ntohs((USHORT)b->dwLocalPort);
    if (ap != bp) return ap < bp ? -1 : 1;
    cmp = address_compare(&a->RemoteAddr, &b->RemoteAddr);
    if (cmp) return cmp;
    if (a->dwRemoteScopeId != b->dwRemoteScopeId) return a->dwRemoteScopeId < b->dwRemoteScopeId ? -1 : 1;
    ap = ntohs((USHORT)a->dwRemotePort); bp = ntohs((USHORT)b->dwRemotePort);
    return ap == bp ? 0 : ap < bp ? -1 : 1;
}

static BOOL contains(const MIB_TCP6TABLE *table, const MIB_TCP6ROW *wanted)
{
    for (DWORD i = 0; i < table->dwNumEntries; i++)
        if (equal(&table->table[i], wanted, sizeof(*wanted))) return TRUE;
    return FALSE;
}

static void table_test(CONNECTION *c, CONNECTION *spare)
{
    MIB_TCP6ROW listener = row6(&c->listen_address, nullptr, MIB_TCP_STATE_LISTEN);
    MIB_TCP6ROW extra = row6(&spare->listen_address, nullptr, MIB_TCP_STATE_LISTEN);
    MIB_TCP6ROW client = row6(&c->client_address, &c->peer_address, MIB_TCP_STATE_ESTAB);
    MIB_TCP6ROW server = row6(&c->listen_address, &c->client_address, MIB_TCP_STATE_ESTAB);
    alignas(8) BYTE short_buffer[256];
    fill(short_buffer, sizeof(short_buffer), 0xA5);
    report(tcp6((PMIB_TCP6TABLE)short_buffer, nullptr, TRUE) == ERROR_INVALID_PARAMETER &&
           all_bytes(short_buffer, sizeof(short_buffer), 0xA5), "NULL size is rejected without a buffer write");
    ULONG size = 3;
    report(tcp6((PMIB_TCP6TABLE)short_buffer, &size, TRUE) == ERROR_INSUFFICIENT_BUFFER && size >= 4 &&
           all_bytes(short_buffer, sizeof(short_buffer), 0xA5), "short header reports needed size and writes nothing");
    size = 4 + 4 * sizeof(MIB_TCP6ROW) - 1; /* Four private live rows make this unconditionally too small. */
    report(tcp6((PMIB_TCP6TABLE)short_buffer, &size, TRUE) == ERROR_INSUFFICIENT_BUFFER &&
           size >= 4 + 4 * sizeof(MIB_TCP6ROW) && all_bytes(short_buffer, sizeof(short_buffer), 0xA5),
           "one-byte-short private-row capacity is rejected atomically");
    for (int ordered = 0; ordered < 2; ordered++) {
        BOOL completed = FALSE;
        for (unsigned attempt = 0; attempt < 8 && !completed; attempt++) {
            size = 0xFFFFFFFFu; /* A NULL output remains a size query even when the input size is large. */
            ULONG error = tcp6(nullptr, &size, ordered);
            report(error == ERROR_INSUFFICIENT_BUFFER && size >= 4 && (size - 4) % sizeof(MIB_TCP6ROW) == 0,
                   "query returns header plus whole 52-byte rows");
            if (error != ERROR_INSUFFICIENT_BUFFER || size < 4 || size > 16 * 1024 * 1024) break;
            ULONG capacity = size;
            BYTE *allocation = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)capacity + 32);
            report(allocation != nullptr, "allocate exactly reported capacity with guard bytes");
            if (!allocation) break;
            fill(allocation, (SIZE_T)capacity + 32, 0xA5);
            PMIB_TCP6TABLE table = (PMIB_TCP6TABLE)(allocation + 16);
            error = tcp6(table, &size, ordered);
            report(all_bytes(allocation, 16, 0xA5) && all_bytes(allocation + 16 + capacity, 16, 0xA5),
                   "table never overwrites prefix/suffix guards");
            if (!error) {
                completed = TRUE;
                BOOL layout = table->dwNumEntries >= 4 && size <= capacity &&
                              size == 4 + table->dwNumEntries * sizeof(MIB_TCP6ROW);
                report(layout, "successful size/count use the basic IPv6 row layout");
                if (layout) {
                    report(contains(table, &listener) && contains(table, &extra) &&
                           contains(table, &client) && contains(table, &server),
                           "all private listeners and both established endpoints appear as real rows");
                    BOOL sorted = TRUE, ports = TRUE;
                    for (DWORD i = 0; i < table->dwNumEntries; i++) {
                        ports &= !(table->table[i].dwLocalPort >> 16) && !(table->table[i].dwRemotePort >> 16);
                        if (i && row_compare(&table->table[i - 1], &table->table[i]) > 0) sorted = FALSE;
                    }
                    report(ports, "ports occupy the low network-order USHORT only");
                    if (ordered) report(sorted, "sort is address/scope/numeric-port then remote endpoint");
                }
            } else if (error != ERROR_INSUFFICIENT_BUFFER) {
                report(FALSE, "enumeration failure is not an empty successful table");
                HeapFree(GetProcessHeap(), 0, allocation);
                break;
            }
            HeapFree(GetProcessHeap(), 0, allocation);
        }
        report(completed, ordered ? "ordered enumeration finishes within bounded retries" :
                                   "unordered enumeration finishes within bounded retries");
    }
    /* Compare the stable private client against the reused OWNER_PID enumeration path. */
    size = 0;
    ULONG error = extended(nullptr, &size, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0);
    report(error == ERROR_INSUFFICIENT_BUFFER && size >= 4, "existing extended IPv6 query still works");
    if (error == ERROR_INSUFFICIENT_BUFFER && size <= 16 * 1024 * 1024) {
        PMIB_TCP6TABLE_OWNER_PID table = HeapAlloc(GetProcessHeap(), 0, size);
        if (table) {
            error = extended(table, &size, TRUE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0);
            BOOL found = FALSE;
            if (!error) for (DWORD i = 0; i < table->dwNumEntries; i++) {
                MIB_TCP6ROW_OWNER_PID *r = &table->table[i];
                if (equal(r->ucLocalAddr, &client.LocalAddr, 16) && equal(r->ucRemoteAddr, &client.RemoteAddr, 16) &&
                    r->dwLocalScopeId == client.dwLocalScopeId && r->dwRemoteScopeId == client.dwRemoteScopeId &&
                    r->dwLocalPort == client.dwLocalPort && r->dwRemotePort == client.dwRemotePort &&
                    r->dwState == client.dwState && r->dwOwningPid == GetCurrentProcessId()) found = TRUE;
            }
            report(!error && found, "basic/OWNER_PID paths agree on the live client tuple and state");
            HeapFree(GetProcessHeap(), 0, table);
        } else report(FALSE, "allocate extended IPv6 table");
    }
}

static void estats_test(CONNECTION *v4, CONNECTION *v6)
{
    MIB_TCPROW r4 = {};
    r4.dwState = MIB_TCP_STATE_ESTAB;
    r4.dwLocalAddr = v4->client_address.Ipv4.sin_addr.S_un.S_addr;
    r4.dwLocalPort = v4->client_address.Ipv4.sin_port;
    r4.dwRemoteAddr = v4->peer_address.Ipv4.sin_addr.S_un.S_addr;
    r4.dwRemotePort = v4->peer_address.Ipv4.sin_port;
    MIB_TCP6ROW r6 = row6(&v6->client_address, &v6->peer_address, MIB_TCP_STATE_ESTAB);
    BYTE rw = 0xA5;
    for (unsigned type = 0; type < TcpConnectionEstatsMaximum; type++) {
        report(get4(&r4, (TCP_ESTATS_TYPE)type, nullptr, 0, 0, nullptr, 0, 0, nullptr, 0, 0) == ERROR_NOT_SUPPORTED &&
               get6(&r6, (TCP_ESTATS_TYPE)type, nullptr, 0, 0, nullptr, 0, 0, nullptr, 0, 0) == ERROR_NOT_SUPPORTED,
               "each EStats category reports unsupported, never successful zero statistics");
    }
    SetLastError(0x12345678);
    report(get4(&r4, TcpConnectionEstatsData, &rw, 0, 1, nullptr, 0, 0, nullptr, 0, 0) == ERROR_NOT_SUPPORTED &&
           rw == 0xA5 && GetLastError() == 0x12345678, "IPv4 EStats failure leaves RW data and LastError untouched");
    report(get6(&r6, TcpConnectionEstatsData, &rw, 0, 1, nullptr, 0, 0, nullptr, 0, 0) == ERROR_NOT_SUPPORTED &&
           rw == 0xA5, "IPv6 EStats failure does not pretend collection is disabled/enabled");
    report(get4(nullptr, TcpConnectionEstatsData, nullptr, 0, 0, nullptr, 0, 0, nullptr, 0, 0) == ERROR_INVALID_PARAMETER &&
           get6(nullptr, TcpConnectionEstatsData, nullptr, 0, 0, nullptr, 0, 0, nullptr, 0, 0) == ERROR_INVALID_PARAMETER,
           "EStats rejects NULL connection rows in both ABIs");
    report(get4(&r4, TcpConnectionEstatsMaximum, nullptr, 0, 0, nullptr, 0, 0, nullptr, 0, 0) == ERROR_INVALID_PARAMETER &&
           get6(&r6, (TCP_ESTATS_TYPE)-1, nullptr, 0, 0, nullptr, 0, 0, nullptr, 0, 0) == ERROR_INVALID_PARAMETER,
           "EStats rejects out-of-range categories");
    report(get4(&r4, TcpConnectionEstatsData, &rw, 1, 1, nullptr, 0, 0, nullptr, 0, 0) == ERROR_INVALID_PARAMETER &&
           get6(&r6, TcpConnectionEstatsData, nullptr, 0, 1, nullptr, 0, 0, nullptr, 0, 0) == ERROR_INVALID_PARAMETER,
           "EStats rejects nonzero versions and pointer/size mismatches");
    BYTE enable = 1;
    report(set4(&r4, TcpConnectionEstatsData, &enable, 0, 1, 0) == ERROR_NOT_SUPPORTED &&
           set6(&r6, TcpConnectionEstatsData, &enable, 0, 1, 0) == ERROR_NOT_SUPPORTED && enable == 1,
           "enabling EStats cannot succeed without real counter collection");
    enable = 0;
    report(set4(&r4, TcpConnectionEstatsData, &enable, 0, 1, 0) == ERROR_NOT_SUPPORTED &&
           set6(&r6, TcpConnectionEstatsData, &enable, 0, 1, 0) == ERROR_NOT_SUPPORTED,
           "disabling EStats does not claim a nonexistent control interface succeeded");
    report(set4(&r4, TcpConnectionEstatsData, &enable, 0, 1, 1) == ERROR_INVALID_PARAMETER &&
           set6(&r6, TcpConnectionEstatsData, &enable, 1, 1, 0) == ERROR_INVALID_PARAMETER &&
           set4(nullptr, TcpConnectionEstatsData, &enable, 0, 1, 0) == ERROR_INVALID_PARAMETER &&
           set6(&r6, TcpConnectionEstatsMaximum, &enable, 0, 1, 0) == ERROR_INVALID_PARAMETER &&
           set4(&r4, TcpConnectionEstatsData, nullptr, 0, 1, 0) == ERROR_INVALID_PARAMETER,
           "EStats setters validate offset/version/row/category/RW buffer");
}

static void icmp_test(void)
{
    BYTE reply[128];
    fill(reply, sizeof(reply), 0xA5);
    HANDLE unrelated = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    report(unrelated != nullptr, "create unrelated event for ICMP handle rejection test");
    for (unsigned i = 0; i < 16; i++) { /* Repeated calls also exercise x86 stdcall stack cleanup, including @0/@32. */
        SetLastError(0);
        HANDLE endpoint = icmp_create();
        DWORD open_error = GetLastError();
        if (endpoint == INVALID_HANDLE_VALUE) {
            report(open_error == ERROR_NOT_SUPPORTED || open_error == ERROR_ACCESS_DENIED,
                   "host without an available ping endpoint returns an explicit capability/permission error");
        } else {
            report(endpoint != nullptr, "ICMP open returns a real datagram endpoint, not a dummy event/file");
            report(icmp_send(endpoint, htonl(INADDR_LOOPBACK), nullptr, 0, nullptr, reply, sizeof(reply), 1) == 0 &&
                   GetLastError() == ERROR_NOT_SUPPORTED && all_bytes(reply, sizeof(reply), 0xA5),
                   "valid ICMP endpoint reports unsupported echo metadata, not an unsent timeout/success");
            report(icmp_send(endpoint, htonl(INADDR_LOOPBACK), nullptr, 0, nullptr, reply,
                             sizeof(ICMP_ECHO_REPLY32) + 8, 1) == 0 && GetLastError() == ERROR_NOT_SUPPORTED,
                   "exact ICMP reply32 capacity is accepted in both x64 and x86 ABIs");
            report(icmp_send(endpoint, htonl(INADDR_LOOPBACK), nullptr, 0, nullptr, reply,
                             sizeof(ICMP_ECHO_REPLY32) + 7, 1) == 0 && GetLastError() == IP_BUF_TOO_SMALL &&
                   all_bytes(reply, sizeof(reply), 0xA5), "ICMP reply requires the extra eight-byte error capacity");
            report(icmp_send(endpoint, htonl(INADDR_LOOPBACK), nullptr, 1, nullptr, reply, sizeof(reply), 1) == 0 &&
                   GetLastError() == ERROR_INVALID_PARAMETER, "ICMP rejects a missing nonempty request buffer");
            report(icmp_close(endpoint), "real ICMP endpoint closes successfully");
            report(!icmp_close(endpoint) && GetLastError() == ERROR_INVALID_HANDLE,
                   "closed ICMP endpoint cannot be closed twice");
        }
        SetLastError(0);
        report(!icmp_close(INVALID_HANDLE_VALUE) && GetLastError() == ERROR_INVALID_HANDLE,
               "ICMP close rejects invalid handles");
        SetLastError(0);
        report(icmp_send(nullptr, htonl(INADDR_LOOPBACK), nullptr, 0, nullptr, reply, sizeof(reply), 1) == 0 &&
               GetLastError() == ERROR_INVALID_HANDLE && all_bytes(reply, sizeof(reply), 0xA5),
               "ICMP failure preserves reply bytes and never fabricates a loopback echo");
    }
    if (unrelated) {
        report(!icmp_close(unrelated) && GetLastError() == ERROR_INVALID_HANDLE && SetEvent(unrelated) &&
               WaitForSingleObject(unrelated, 0) == WAIT_OBJECT_0,
               "ICMP close cannot destroy an unrelated live kernel handle");
        report(icmp_send(unrelated, htonl(INADDR_LOOPBACK), nullptr, 0, nullptr, reply, sizeof(reply), 1) == 0 &&
               GetLastError() == ERROR_INVALID_HANDLE && all_bytes(reply, sizeof(reply), 0xA5),
               "a live event is not accepted as an ICMP endpoint");
        report(CloseHandle(unrelated), "unrelated event still closes through the proper API");
    }
}

void mainCRTStartup(void)
{
    if (!load_api()) ExitProcess(1);
    HANDLE timer = CreateThread(nullptr, 0, watchdog, nullptr, 0, nullptr);
    report(timer != nullptr, "arm a finite watchdog for all network calls");
    if (!timer) ExitProcess(2);
    CloseHandle(timer);
    icmp_test();
    struct { DWORD count, guard; } minimal = {0xA5A5A5A5u, 0xA5A5A5A5u};
    ULONG minimal_size = sizeof(DWORD);
    ULONG minimal_error = tcp6((PMIB_TCP6TABLE)&minimal, &minimal_size, FALSE);
    report(minimal.guard == 0xA5A5A5A5u &&
           ((!minimal_error && !minimal.count && minimal_size == sizeof(DWORD)) ||
            (minimal_error == ERROR_INSUFFICIENT_BUFFER && minimal.count == 0xA5A5A5A5u && minimal_size > sizeof(DWORD))),
           "four-byte table succeeds only for a real empty snapshot; nonempty snapshot reports insufficient buffer");
    WSADATA data;
    int startup = WSAStartup(0x0202, &data);
    report(startup == 0, "initialize real Winsock for private loopback fixtures");
    if (!startup) {
        CONNECTION v4, v6, spare;
        BOOL ready4 = open_connection(&v4, AF_INET, TRUE);
        BOOL ready6 = open_connection(&v6, AF_INET6, TRUE);
        BOOL ready_spare = open_connection(&spare, AF_INET6, FALSE);
        report(ready4 && ready6 && ready_spare, "IPv4/IPv6 connections exchange bytes; extra IPv6 listener stays live");
        if (ready4 && ready6 && ready_spare) {
            table_test(&v6, &spare);
            estats_test(&v4, &v6);
        }
        close_connection(&spare);
        close_connection(&v6);
        close_connection(&v4);
        report(WSACleanup() == 0, "close only test sockets and balance WSAStartup");
    }
    report(!failures, "IPHLPAPI STARTUP REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
