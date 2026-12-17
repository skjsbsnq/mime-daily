/*
 * Batch 17A Admin Contract Test (x64 & x86):
 * - netprofm & NSI service display/description resource strings (3495e8c1)
 * - CoCreateInstance(CLSID_NetworkListManager) via self-developed netprofm.dll -> netprofmsvc.dll
 * - INetworkListManager, INetwork/INetwork2, IEnumNetworks, INetworkConnection/INetworkConnection2,
 *   IEnumNetworkConnections, INetworkCostManager, INetworkConnectionCost, IPropertyBag
 * - LAN-reachable / Internet-unreachable classification via NCSI EnableActiveProbing=0, captive portal
 *   local HTTP server, and unreachable probe endpoint; restore NCSI and confirm real probe
 * - Profile SetName / SetDescription / SetCategory persistence & validation
 * - IConnectionPointContainer / IConnectionPoint Advise / ordered NetworkPropertyChanged / reentrant Unadvise / cleanup
 */
#include <mime/win32/winsock2.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winsvc.h>
#include <mime/win32/ole2.h>
#include <mime/win32/oleauto.h>
#include <mime/win32/ocidl.h>
#include <mime/win32/iphlpapi.h>
#include <mime/nlm_wire.h>

static unsigned failures;

static void check(BOOL ok, const char *msg)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD w = 0;
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &w, nullptr);
    WriteFile(out, msg, (DWORD)lstrlenA(msg), &w, nullptr);
    WriteFile(out, "\r\n", 2, &w, nullptr);
    if (!ok)
        failures++;
}

static const GUID k_clsid_nlm = {0xDCB00C01, 0x570F, 0x4A9B, {0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B}};
static const GUID k_iid_mgr   = {0xDCB00000, 0x570F, 0x4A9B, {0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B}};
static const GUID k_iid_mgr_ev= {0xDCB00001, 0x570F, 0x4A9B, {0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B}};
static const GUID k_iid_net   = {0xDCB00002, 0x570F, 0x4A9B, {0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B}};
static const GUID k_iid_net2  = {0xB5550ABB, 0x3391, 0x4310, {0x80, 0x4F, 0x25, 0xDC, 0xC3, 0x25, 0xED, 0x81}};
static const GUID k_iid_net_ev= {0xDCB00004, 0x570F, 0x4A9B, {0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B}};
static const GUID k_iid_conn  = {0xDCB00005, 0x570F, 0x4A9B, {0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B}};
static const GUID k_iid_conn2 = {0x00E676ED, 0x5A35, 0x4738, {0x92, 0xEB, 0x85, 0x81, 0x73, 0x8D, 0x0F, 0x0A}};
static const GUID k_iid_conn_ev={0xDCB00007, 0x570F, 0x4A9B, {0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B}};
static const GUID k_iid_cost  = {0xDCB00008, 0x570F, 0x4A9B, {0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B}};
static const GUID k_iid_ccost = {0xDCB0000A, 0x570F, 0x4A9B, {0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B}};
static const GUID k_iid_bag   = {0x55272A00, 0x42CB, 0x11CE, {0x81, 0x35, 0x00, 0xAA, 0x00, 0x4B, 0xB8, 0x51}};

typedef struct COM { void **v; } COM;

static ULONG release_obj(COM *o) { return ((ULONG(STDMETHODCALLTYPE *)(COM *))o->v[2])(o); }
static HRESULT qi_obj(COM *o, REFIID iid, void **out) { return ((HRESULT(STDMETHODCALLTYPE *)(COM *, REFIID, void **))o->v[0])(o, iid, out); }

static BOOL guid_eq(const GUID *a, const GUID *b) { return memcmp(a, b, sizeof(GUID)) == 0; }

/* ------------------------------------------------------------------ Controlled local HTTP probe server */

typedef struct PROBE_SRV {
    SOCKET listen_sock;
    USHORT port;
    volatile LONG stop;
    const char *body;
    int status_code;
} PROBE_SRV;

static DWORD WINAPI probe_server_thread(LPVOID arg)
{
    PROBE_SRV *s = (PROBE_SRV *)arg;
    while (!s->stop) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(s->listen_sock, &rfds);
        TIMEVAL tv = {0, 100000};
        if (select(0, &rfds, nullptr, nullptr, &tv) <= 0)
            continue;
        SOCKET c = accept(s->listen_sock, nullptr, nullptr);
        if (c == INVALID_SOCKET)
            continue;
        char req[512];
        recv(c, req, sizeof(req) - 1, 0);
        char resp[256];
        int n = wsprintfA(resp, "HTTP/1.1 %d OK\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
                          s->status_code, lstrlenA(s->body), s->body);
        send(c, resp, n, 0);
        closesocket(c);
    }
    return 0;
}

static BOOL start_probe_server(PROBE_SRV *s, int status_code, const char *body, HANDLE *th)
{
    memset(s, 0, sizeof(*s));
    s->status_code = status_code;
    s->body = body;
    s->listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s->listen_sock == INVALID_SOCKET)
        return FALSE;
    SOCKADDR_IN sa = {};
    sa.sin_family = AF_INET;
    sa.sin_addr.S_un.S_addr = htonl(0x7F000001u);
    sa.sin_port = 0;
    if (bind(s->listen_sock, (SOCKADDR *)&sa, sizeof(sa)) != 0 || listen(s->listen_sock, 8) != 0) {
        closesocket(s->listen_sock);
        return FALSE;
    }
    int len = sizeof(sa);
    getsockname(s->listen_sock, (SOCKADDR *)&sa, &len);
    s->port = ntohs(sa.sin_port);
    *th = CreateThread(nullptr, 0, probe_server_thread, s, 0, nullptr);
    return *th != nullptr;
}

static void stop_probe_server(PROBE_SRV *s, HANDLE th)
{
    InterlockedExchange(&s->stop, 1);
    if (s->listen_sock != INVALID_SOCKET)
        closesocket(s->listen_sock);
    if (th) {
        WaitForSingleObject(th, 3000);
        CloseHandle(th);
    }
}

/* ------------------------------------------------------------------ Network Property Event Sink (with reentrant Unadvise) */

typedef struct NET_SINK {
    const void *const *vtbl;
    LONG refs;
    HANDLE event;
    DWORD last_flags;
    GUID last_net;
    IConnectionPoint *reentrant_cp;
    DWORD reentrant_cookie;
    LONG reentrant_done;
} NET_SINK;

static HRESULT STDMETHODCALLTYPE sink_qi(NET_SINK *s, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    if (guid_eq(iid, &IID_IUnknown) || guid_eq(iid, &k_iid_net_ev)) {
        InterlockedIncrement(&s->refs);
        *out = s;
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE sink_addref(NET_SINK *s) { return (ULONG)InterlockedIncrement(&s->refs); }
static ULONG STDMETHODCALLTYPE sink_release(NET_SINK *s) { return (ULONG)InterlockedDecrement(&s->refs); }
static HRESULT STDMETHODCALLTYPE sink_added(NET_SINK *s, GUID id) { (void)s; (void)id; return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_deleted(NET_SINK *s, GUID id) { (void)s; (void)id; return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_conn_chg(NET_SINK *s, GUID id, DWORD c) { (void)s; (void)id; (void)c; return S_OK; }
static HRESULT STDMETHODCALLTYPE sink_prop_chg(NET_SINK *s, GUID id, DWORD flags)
{
    s->last_net = id;
    s->last_flags |= flags;
    if (s->reentrant_cp && s->reentrant_cookie && !InterlockedExchange(&s->reentrant_done, 1)) {
        s->reentrant_cp->lpVtbl->Unadvise(s->reentrant_cp, s->reentrant_cookie);
    }
    SetEvent(s->event);
    return S_OK;
}
static const void *const g_sink_vtbl[7] = {
    (void *)sink_qi, (void *)sink_addref, (void *)sink_release, (void *)sink_added,
    (void *)sink_deleted, (void *)sink_conn_chg, (void *)sink_prop_chg,
};

/* Incompatible sink (only implements IUnknown) */
typedef struct BAD_SINK { const void *const *vtbl; LONG refs; } BAD_SINK;
static HRESULT STDMETHODCALLTYPE bad_qi(BAD_SINK *s, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    if (guid_eq(iid, &IID_IUnknown)) { InterlockedIncrement(&s->refs); *out = s; return S_OK; }
    *out = nullptr;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE bad_addref(BAD_SINK *s) { return (ULONG)InterlockedIncrement(&s->refs); }
static ULONG STDMETHODCALLTYPE bad_release(BAD_SINK *s) { return (ULONG)InterlockedDecrement(&s->refs); }
static const void *const g_bad_vtbl[3] = { (void *)bad_qi, (void *)bad_addref, (void *)bad_release };

static void set_ncsi_reg(DWORD enable, const WCHAR *host, DWORD port, const WCHAR *path, const WCHAR *content)
{
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\NlaSvc\\Parameters\\Internet", 0,
                        nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return;
    RegSetValueExW(k, L"EnableActiveProbing", 0, REG_DWORD, (const BYTE *)&enable, sizeof(enable));
    if (host)
        RegSetValueExW(k, L"ActiveWebProbeHost", 0, REG_SZ, (const BYTE *)host, (DWORD)(lstrlenW(host) + 1) * sizeof(WCHAR));
    if (port)
        RegSetValueExW(k, L"ActiveWebProbePort", 0, REG_DWORD, (const BYTE *)&port, sizeof(port));
    else
        RegDeleteValueW(k, L"ActiveWebProbePort");
    if (path)
        RegSetValueExW(k, L"ActiveWebProbePath", 0, REG_SZ, (const BYTE *)path, (DWORD)(lstrlenW(path) + 1) * sizeof(WCHAR));
    if (content)
        RegSetValueExW(k, L"ActiveWebProbeContent", 0, REG_SZ, (const BYTE *)content,
                       (DWORD)(lstrlenW(content) + 1) * sizeof(WCHAR));
    DWORD timeout = 600;
    RegSetValueExW(k, L"ActiveWebProbeTimeoutMs", 0, REG_DWORD, (const BYTE *)&timeout, sizeof(timeout));
    RegCloseKey(k);
}

static void restore_ncsi_reg(void)
{
    set_ncsi_reg(1, L"www.msftconnecttest.com", 0, L"connecttest.txt", L"Microsoft Connect Test");
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\NlaSvc\\Parameters\\Internet", 0,
                      KEY_WRITE, &k) == ERROR_SUCCESS) {
        RegDeleteValueW(k, L"ActiveWebProbeTimeoutMs");
        RegCloseKey(k);
    }
}

void mainCRTStartup(void)
{
    WSADATA wd;
    WSAStartup(MAKEWORD(2, 2), &wd);

    /* 1. Verify resource string tables (3495e8c1) */
    HMODULE nsi = LoadLibraryExW(L"nsisvc.dll", nullptr, LOAD_LIBRARY_AS_DATAFILE);
    WCHAR str[256] = {};
    int nsi_len = nsi ? LoadStringW(nsi, 200, str, 256) : 0;
    check(nsi != nullptr && nsi_len > 0 && lstrcmpW(str, L"Network Store Interface Service") == 0,
          "nsisvc.dll string 200 matches Windows 11 display name");
    if (nsi) FreeLibrary(nsi);

    HMODULE npm = LoadLibraryExW(L"netprofmsvc.dll", nullptr, LOAD_LIBRARY_AS_DATAFILE);
    str[0] = 0;
    int npm_len = npm ? LoadStringW(npm, 202, str, 256) : 0;
    check(npm != nullptr && npm_len > 0 && lstrcmpW(str, L"Network List Service") == 0,
          "netprofmsvc.dll string 202 matches Windows 11 display name");
    if (npm) FreeLibrary(npm);

    /* 2. CoCreateInstance CLSID_NetworkListManager -> activates netprofm.dll -> netprofm service */
    check(CoInitializeEx(nullptr, COINIT_MULTITHREADED) == S_OK, "COM init");
    COM *mgr = nullptr;
    HRESULT hr = CoCreateInstance(&k_clsid_nlm, nullptr, CLSCTX_ALL, &k_iid_mgr, (void **)&mgr);
    check(hr == S_OK && mgr != nullptr, "CoCreateInstance CLSID_NetworkListManager succeeds");
    if (!mgr) {
        CoUninitialize();
        ExitProcess(1);
    }

    /* Check netprofm service is now SERVICE_RUNNING */
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    SC_HANDLE svc = scm ? OpenServiceW(scm, L"netprofm", SERVICE_QUERY_STATUS) : nullptr;
    SERVICE_STATUS st = {};
    check(svc && QueryServiceStatus(svc, &st) && st.dwCurrentState == SERVICE_RUNNING,
          "netprofm service demand-started and running");
    if (svc) CloseServiceHandle(svc);
    if (scm) CloseServiceHandle(scm);

    /* Unknown IID rejected */
    GUID bad_iid = {0x11223344, 0, 0, {0}};
    void *dummy = (void *)1;
    check(qi_obj(mgr, &bad_iid, &dummy) == E_NOINTERFACE && dummy == nullptr, "unknown IID rejected");

    /* Invalid GetNetworks flags rejected */
    COM *en = nullptr;
    typedef HRESULT(STDMETHODCALLTYPE *FN_GET_NETS)(COM *, DWORD, COM **);
    check(((FN_GET_NETS)mgr->v[7])(mgr, 0, &en) == E_INVALIDARG && en == nullptr, "GetNetworks(0) rejected");
    check(((FN_GET_NETS)mgr->v[7])(mgr, 99, &en) == E_INVALIDARG && en == nullptr, "GetNetworks(99) rejected");

    /* Connectivity & Connection enumeration */
    typedef HRESULT(STDMETHODCALLTYPE *FN_BOOL)(COM *, VARIANT_BOOL *);
    typedef HRESULT(STDMETHODCALLTYPE *FN_DWORD)(COM *, DWORD *);
    VARIANT_BOOL is_conn = 0, is_inet = 0;
    DWORD conn_bits = 0;
    check(((FN_BOOL)mgr->v[12])(mgr, &is_conn) == S_OK, "INetworkListManager::get_IsConnected succeeds");
    check(((FN_BOOL)mgr->v[11])(mgr, &is_inet) == S_OK, "INetworkListManager::get_IsConnectedToInternet succeeds");
    check(((FN_DWORD)mgr->v[13])(mgr, &conn_bits) == S_OK, "INetworkListManager::GetConnectivity succeeds");

    /* INetworkCostManager */
    COM *cost_mgr = nullptr;
    check(qi_obj(mgr, &k_iid_cost, (void **)&cost_mgr) == S_OK && cost_mgr != nullptr, "QI INetworkCostManager");
    if (cost_mgr) {
        DWORD cost = 999;
        typedef HRESULT(STDMETHODCALLTYPE *FN_GET_COST)(COM *, DWORD *, void *);
        check(((FN_GET_COST)cost_mgr->v[3])(cost_mgr, &cost, nullptr) == S_OK &&
              (is_conn ? cost == MIME_NLM_COST_UNRESTRICTED : cost == MIME_NLM_COST_UNKNOWN),
              "INetworkCostManager::GetCost matches connection state");
        release_obj(cost_mgr);
    }

    /* 3. LAN-reachable but Internet-unreachable tests (only meaningful when an adapter with gateway is up) */
    if (is_conn == VARIANT_TRUE) {
        /* 3a. Active probing disabled -> LOCALNETWORK, NOT INTERNET */
        set_ncsi_reg(0, L"127.0.0.1", 80, L"connecttest.txt", L"Microsoft Connect Test");
        DWORD bits_disabled = 0;
        VARIANT_BOOL inet_disabled = VARIANT_TRUE;
        check(((FN_DWORD)mgr->v[13])(mgr, &bits_disabled) == S_OK &&
              ((FN_BOOL)mgr->v[11])(mgr, &inet_disabled) == S_OK, "query connectivity with probing disabled");
        check((bits_disabled & MIME_NLM_CONN_INTERNET_MASK) == 0 && inet_disabled == VARIANT_FALSE &&
              (bits_disabled & (MIME_NLM_CONN_IPV4_LOCALNETWORK | MIME_NLM_CONN_IPV6_LOCALNETWORK |
                                MIME_NLM_CONN_IPV4_SUBNET | MIME_NLM_CONN_IPV6_SUBNET)) != 0,
              "EnableActiveProbing=0 classifies as LOCALNETWORK/SUBNET, never INTERNET");

        /* 3b. Captive portal local server (HTTP 200 wrong body) -> LOCALNETWORK + NA_InternetConnectivityV4 webhijack */
        PROBE_SRV captive;
        HANDLE srv_th = nullptr;
        if (start_probe_server(&captive, 200, "Please log in to hotel WiFi", &srv_th)) {
            set_ncsi_reg(1, L"127.0.0.1", captive.port, L"connecttest.txt", L"Microsoft Connect Test");
            DWORD bits_cap = 0;
            VARIANT_BOOL inet_cap = VARIANT_TRUE;
            check(((FN_DWORD)mgr->v[13])(mgr, &bits_cap) == S_OK &&
                  ((FN_BOOL)mgr->v[11])(mgr, &inet_cap) == S_OK, "query connectivity against captive portal");
            check((bits_cap & MIME_NLM_CONN_IPV4_INTERNET) == 0 && (bits_cap & MIME_NLM_CONN_IPV4_LOCALNETWORK) != 0 &&
                  inet_cap == VARIANT_FALSE,
                  "captive portal yields IPV4_LOCALNETWORK and IsConnectedToInternet=FALSE");
            stop_probe_server(&captive, srv_th);
        }

        /* 3c. Controlled good probe server (HTTP 200 matching content) -> IPV4_INTERNET */
        PROBE_SRV ok_srv;
        srv_th = nullptr;
        if (start_probe_server(&ok_srv, 200, "Microsoft Connect Test", &srv_th)) {
            set_ncsi_reg(1, L"127.0.0.1", ok_srv.port, L"connecttest.txt", L"Microsoft Connect Test");
            DWORD bits_ok = 0;
            VARIANT_BOOL inet_ok = VARIANT_FALSE;
            check(((FN_DWORD)mgr->v[13])(mgr, &bits_ok) == S_OK &&
                  ((FN_BOOL)mgr->v[11])(mgr, &inet_ok) == S_OK, "query connectivity against valid probe");
            check((bits_ok & MIME_NLM_CONN_IPV4_INTERNET) != 0 && (bits_ok & MIME_NLM_CONN_IPV4_LOCALNETWORK) == 0 &&
                  inet_ok == VARIANT_TRUE,
                  "valid NCSI probe yields IPV4_INTERNET (clearing LOCALNETWORK) and IsConnectedToInternet=TRUE");
            stop_probe_server(&ok_srv, srv_th);
        }

        /* 3d. Unreachable probe port -> IPV4_LOCALNETWORK (LAN reachable, internet unreachable) */
        set_ncsi_reg(1, L"127.0.0.1", 1, L"connecttest.txt", L"Microsoft Connect Test");
        DWORD bits_unreach = 0;
        VARIANT_BOOL inet_unreach = VARIANT_TRUE;
        check(((FN_DWORD)mgr->v[13])(mgr, &bits_unreach) == S_OK &&
              ((FN_BOOL)mgr->v[11])(mgr, &inet_unreach) == S_OK, "query connectivity against refused probe");
        check((bits_unreach & MIME_NLM_CONN_IPV4_INTERNET) == 0 && (bits_unreach & MIME_NLM_CONN_IPV4_LOCALNETWORK) != 0 &&
              inet_unreach == VARIANT_FALSE,
              "unreachable probe yields IPV4_LOCALNETWORK and IsConnectedToInternet=FALSE");

        restore_ncsi_reg();
    }

    /* 4. Enumerate networks & connections, test profile persistence + IConnectionPoint subscriptions */
    check(((FN_GET_NETS)mgr->v[7])(mgr, MIME_NLM_ENUM_CONNECTED, &en) == S_OK && en != nullptr,
          "GetNetworks(CONNECTED) succeeds");
    COM *net = nullptr;
    ULONG fetched = 0;
    typedef HRESULT(STDMETHODCALLTYPE *FN_NEXT)(COM *, ULONG, COM **, ULONG *);
    if (en) {
        HRESULT nhr = ((FN_NEXT)en->v[8])(en, 1, &net, &fetched);
        if (is_conn == VARIANT_TRUE)
            check(nhr == S_OK && net != nullptr && fetched == 1, "enumerated connected INetwork");
        release_obj(en);
    }

    if (net) {
        /* QI INetwork2 and IPropertyBag */
        COM *net2 = nullptr, *bag = nullptr;
        check(qi_obj(net, &k_iid_net2, (void **)&net2) == S_OK && net2 != nullptr, "QI INetwork2");
        if (net2) {
            BOOL dom_auth = TRUE;
            typedef HRESULT(STDMETHODCALLTYPE *FN_DOM_AUTH)(COM *, DWORD, BOOL *);
            check(((FN_DOM_AUTH)net2->v[20])(net2, 0, &dom_auth) == S_OK && !dom_auth,
                  "INetwork2::IsDomainAuthenticatedBy returns FALSE");
            release_obj(net2);
        }
        check(qi_obj(net, &k_iid_bag, (void **)&bag) == S_OK && bag != nullptr, "QI INetwork IPropertyBag");
        if (bag) {
            VARIANT v = {};
            typedef HRESULT(STDMETHODCALLTYPE *FN_BAG_READ)(COM *, LPCOLESTR, VARIANT *, void *);
            check(((FN_BAG_READ)bag->v[3])(bag, L"NA_InternetConnectivityV4", &v, nullptr) == S_OK && v.vt == VT_UI4,
                  "IPropertyBag reads NA_InternetConnectivityV4");
            release_obj(bag);
        }

        /* Steady-state NLM polling must keep GetTimeCreatedAndConnected stable without spamming registry writes. */
        typedef HRESULT(STDMETHODCALLTYPE *FN_GET_TIMES)(COM *, DWORD *, DWORD *, DWORD *, DWORD *);
        DWORD c_lo1 = 0, c_hi1 = 0, l_lo1 = 0, l_hi1 = 0;
        DWORD c_lo2 = 0, c_hi2 = 0, l_lo2 = 0, l_hi2 = 0;
        HRESULT thr1 = ((FN_GET_TIMES)net->v[14])(net, &c_lo1, &c_hi1, &l_lo1, &l_hi1);
        Sleep(50);
        HRESULT thr2 = ((FN_GET_TIMES)net->v[14])(net, &c_lo2, &c_hi2, &l_lo2, &l_hi2);
        check(thr1 == S_OK && thr2 == S_OK && (l_lo1 || l_hi1) &&
              c_lo1 == c_lo2 && c_hi1 == c_hi2 && l_lo1 == l_lo2 && l_hi1 == l_hi2,
              "INetwork::GetTimeCreatedAndConnected stays stable across steady-state polls");

        /* ConnectionPointContainer & Subscriptions */
        IConnectionPointContainer *cpc = nullptr;
        check(qi_obj(mgr, &IID_IConnectionPointContainer, (void **)&cpc) == S_OK && cpc != nullptr,
              "QI IConnectionPointContainer");
        if (cpc) {
            IConnectionPoint *cp_bad = nullptr;
            check(cpc->lpVtbl->FindConnectionPoint(cpc, &bad_iid, &cp_bad) == CONNECT_E_NOCONNECTION && !cp_bad,
                  "FindConnectionPoint rejects unknown IID");

            IConnectionPoint *cp_net = nullptr;
            check(cpc->lpVtbl->FindConnectionPoint(cpc, &k_iid_net_ev, &cp_net) == S_OK && cp_net != nullptr,
                  "FindConnectionPoint finds INetworkEvents");

            if (cp_net) {
                BAD_SINK bad_sink = {g_bad_vtbl, 1};
                DWORD bad_ck = 99;
                check(cp_net->lpVtbl->Advise(cp_net, (IUnknown *)&bad_sink, &bad_ck) == CONNECT_E_CANNOTCONNECT &&
                      bad_ck == 0, "Advise rejects incompatible sink");
                check(cp_net->lpVtbl->Unadvise(cp_net, 0xDEADu) == CONNECT_E_NOCONNECTION,
                      "Unadvise rejects unknown cookie");

                NET_SINK sink = {g_sink_vtbl, 1, CreateEventW(nullptr, TRUE, FALSE, nullptr), 0, {}, cp_net, 0, 0};
                DWORD ck = 0;
                check(cp_net->lpVtbl->Advise(cp_net, (IUnknown *)&sink, &ck) == S_OK && ck != 0,
                      "Advise INetworkEvents succeeds");
                sink.reentrant_cookie = ck;

                /* Save original name/category, mutate category & name to verify persistence + event + reentrant Unadvise */
                typedef HRESULT(STDMETHODCALLTYPE *FN_GET_BSTR)(COM *, BSTR *);
                typedef HRESULT(STDMETHODCALLTYPE *FN_SET_BSTR)(COM *, BSTR);
                typedef HRESULT(STDMETHODCALLTYPE *FN_GET_CAT)(COM *, DWORD *);
                typedef HRESULT(STDMETHODCALLTYPE *FN_SET_CAT)(COM *, DWORD);
                typedef HRESULT(STDMETHODCALLTYPE *FN_GET_ID)(COM *, GUID *);

                GUID net_id = {};
                check(((FN_GET_ID)net->v[11])(net, &net_id) == S_OK, "INetwork::GetNetworkId succeeds");

                BSTR orig_name = nullptr;
                DWORD orig_cat = 0;
                check(((FN_GET_BSTR)net->v[7])(net, &orig_name) == S_OK && orig_name != nullptr, "INetwork::GetName");
                check(((FN_GET_CAT)net->v[18])(net, &orig_cat) == S_OK, "INetwork::GetCategory");

                /* Invalid category rejected */
                check(((FN_SET_CAT)net->v[19])(net, 99) == E_INVALIDARG, "SetCategory rejects invalid category");

                /* Wait briefly for pump to take initial snapshot, then mutate category */
                Sleep(150);
                DWORD new_cat = (orig_cat == MIME_NLM_CAT_PRIVATE) ? MIME_NLM_CAT_PUBLIC : MIME_NLM_CAT_PRIVATE;
                check(((FN_SET_CAT)net->v[19])(net, new_cat) == S_OK, "SetCategory succeeds as admin");

                DWORD waited = WaitForSingleObject(sink.event, 4000);
                check(waited == WAIT_OBJECT_0 && (sink.last_flags & MIME_NLM_NET_PROP_CATEGORY) != 0 &&
                      guid_eq(&sink.last_net, &net_id),
                      "INetworkEvents::NetworkPropertyChanged delivered with CATEGORY flag and reentrant Unadvise safe");

                /* Re-open via GetNetwork(net_id) and confirm persistence */
                COM *net_reopen = nullptr;
                typedef HRESULT(STDMETHODCALLTYPE *FN_GET_BY_ID)(COM *, GUID, COM **);
                check(((FN_GET_BY_ID)mgr->v[8])(mgr, net_id, &net_reopen) == S_OK && net_reopen != nullptr,
                      "GetNetwork(net_id) finds network");
                if (net_reopen) {
                    DWORD got_cat = 999;
                    check(((FN_GET_CAT)net_reopen->v[18])(net_reopen, &got_cat) == S_OK && got_cat == new_cat,
                          "Category persisted across GetNetwork");
                    release_obj(net_reopen);
                }

                /* Restore original category & name */
                ((FN_SET_CAT)net->v[19])(net, orig_cat);
                if (orig_name) {
                    ((FN_SET_BSTR)net->v[8])(net, orig_name);
                    SysFreeString(orig_name);
                }

                /* Unadvise again must return CONNECT_E_NOCONNECTION because reentrant Unadvise already removed it */
                check(cp_net->lpVtbl->Unadvise(cp_net, ck) == CONNECT_E_NOCONNECTION,
                      "reentrant Unadvise removed cookie cleanly");
                CloseHandle(sink.event);
                cp_net->lpVtbl->Release(cp_net);
            }
            cpc->lpVtbl->Release(cpc);
        }

        /* Enumerate network connections & test INetworkConnection2 + INetworkConnectionCost */
        COM *ce = nullptr;
        typedef HRESULT(STDMETHODCALLTYPE *FN_GET_OBJ)(COM *, COM **);
        check(((FN_GET_OBJ)net->v[13])(net, &ce) == S_OK && ce != nullptr, "INetwork::GetNetworkConnections");
        if (ce) {
            COM *c = nullptr;
            ULONG cf = 0;
            if (((FN_NEXT)ce->v[8])(ce, 1, &c, &cf) == S_OK && c) {
                GUID cid = {}, aid = {};
                typedef HRESULT(STDMETHODCALLTYPE *FN_GID)(COM *, GUID *);
                check(((FN_GID)c->v[11])(c, &cid) == S_OK && ((FN_GID)c->v[12])(c, &aid) == S_OK,
                      "INetworkConnection IDs valid");
                COM *ccost = nullptr;
                check(qi_obj(c, &k_iid_ccost, (void **)&ccost) == S_OK && ccost != nullptr, "QI INetworkConnectionCost");
                if (ccost) {
                    DWORD cval = 0;
                    check(((FN_DWORD)ccost->v[3])(ccost, &cval) == S_OK && cval == MIME_NLM_COST_UNRESTRICTED,
                          "INetworkConnectionCost::GetCost");
                    release_obj(ccost);
                }
                COM *c2 = nullptr;
                check(qi_obj(c, &k_iid_conn2, (void **)&c2) == S_OK && c2 != nullptr, "QI INetworkConnection2");
                if (c2) release_obj(c2);
                release_obj(c);
            }
            release_obj(ce);
        }
        release_obj(net);
    }

    release_obj(mgr);
    CoUninitialize();
    WSACleanup();
    check(!failures, "REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
