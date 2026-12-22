/*
 * Network List Service (netprofm) ServiceMain, SCM control handler, iphlpapi change
 * monitor, COM class object registration, and local authenticated named pipe server.
 */
#include "netprofmsvc.h"

WINADVAPI BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(LPCWSTR text, DWORD revision,
                                                                           PSECURITY_DESCRIPTOR *sd, PULONG size);

static SERVICE_STATUS_HANDLE g_handle;
static SERVICE_STATUS g_status;
static HANDLE g_stop;
static DWORD g_cookie;

static HANDLE g_hint_notify;
static HANDLE g_if_notify;
static HANDLE g_route_notify;
static HANDLE g_addr_notify;
static HANDLE g_pipe_thread;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(instance);
    return TRUE;
}

static HRESULT STDMETHODCALLTYPE factory_qi(IClassFactory *self, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IClassFactory)) {
        *out = self;
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE factory_addref(IClassFactory *self)
{
    (void)self;
    return 2;
}

static ULONG STDMETHODCALLTYPE factory_release(IClassFactory *self)
{
    (void)self;
    return 1;
}

static HRESULT STDMETHODCALLTYPE factory_create(IClassFactory *self, IUnknown *outer, REFIID iid, void **out)
{
    (void)self;
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    return NpManagerCreate(iid, out);
}

static HRESULT STDMETHODCALLTYPE factory_lock(IClassFactory *self, BOOL lock)
{
    (void)self;
    (void)lock;
    return S_OK;
}

static const IClassFactoryVtbl g_factory_vtbl = {
    factory_qi, factory_addref, factory_release, factory_create, factory_lock,
};
static IClassFactory g_factory = {&g_factory_vtbl};

/* ------------------------------------------------------------------ iphlpapi change monitor */

static void NETIOAPI_API_ on_hint_change(PVOID ctx, NL_NETWORK_CONNECTIVITY_HINT hint)
{
    (void)ctx;
    (void)hint;
    NpStateNotifyChange(TRUE);
}

static void NETIOAPI_API_ on_if_change(PVOID ctx, PMIB_IPINTERFACE_ROW row, MIB_NOTIFICATION_TYPE type)
{
    (void)ctx;
    (void)row;
    if (type != MibInitialNotification)
        NpStateNotifyChange(TRUE);
}

static void NETIOAPI_API_ on_route_change(PVOID ctx, PMIB_IPFORWARD_ROW2 row, MIB_NOTIFICATION_TYPE type)
{
    (void)ctx;
    (void)row;
    if (type != MibInitialNotification)
        NpStateNotifyChange(TRUE);
}

static void NETIOAPI_API_ on_addr_change(PVOID ctx, PMIB_UNICASTIPADDRESS_ROW row, MIB_NOTIFICATION_TYPE type)
{
    (void)ctx;
    (void)row;
    if (type != MibInitialNotification)
        NpStateNotifyChange(TRUE);
}

static void start_net_monitors(void)
{
    NotifyNetworkConnectivityHintChange(on_hint_change, nullptr, FALSE, &g_hint_notify);
    NotifyIpInterfaceChange(AF_UNSPEC, on_if_change, nullptr, FALSE, &g_if_notify);
    NotifyRouteChange2(AF_UNSPEC, on_route_change, nullptr, FALSE, &g_route_notify);
    NotifyUnicastIpAddressChange(AF_UNSPEC, on_addr_change, nullptr, FALSE, &g_addr_notify);
}

static void stop_net_monitors(void)
{
    if (g_hint_notify) {
        CancelMibChangeNotify2(g_hint_notify);
        g_hint_notify = nullptr;
    }
    if (g_if_notify) {
        CancelMibChangeNotify2(g_if_notify);
        g_if_notify = nullptr;
    }
    if (g_route_notify) {
        CancelMibChangeNotify2(g_route_notify);
        g_route_notify = nullptr;
    }
    if (g_addr_notify) {
        CancelMibChangeNotify2(g_addr_notify);
        g_addr_notify = nullptr;
    }
}

/* ------------------------------------------------------------------ Named Pipe IPC Server */

static BOOL read_exact(HANDLE pipe, void *buf, DWORD need)
{
    BYTE *p = (BYTE *)buf;
    DWORD done = 0;
    while (done < need) {
        DWORD got = 0;
        if (!ReadFile(pipe, p + done, need - done, &got, nullptr) || !got)
            return FALSE;
        done += got;
    }
    return TRUE;
}

static BOOL write_exact(HANDLE pipe, const void *buf, DWORD need)
{
    const BYTE *p = (const BYTE *)buf;
    DWORD done = 0;
    while (done < need) {
        DWORD put = 0;
        if (!WriteFile(pipe, p + done, need - done, &put, nullptr) || !put)
            return FALSE;
        done += put;
    }
    return TRUE;
}

static DWORD WINAPI client_worker(LPVOID arg)
{
    HANDLE pipe = (HANDLE)arg;
    MIME_NLM_REQ *req = LocalAlloc(LMEM_FIXED, sizeof(*req));
    MIME_NLM_RESP *resp = LocalAlloc(LMEM_FIXED, sizeof(*resp));
    if (req && resp) {
        while (read_exact(pipe, req, sizeof(*req))) {
            memset(resp, 0, sizeof(*resp));
            resp->magic = MIME_NLM_WIRE_MAGIC;
            resp->version = MIME_NLM_WIRE_VERSION;
            if (!MimeNlmValidateReq(req, sizeof(*req))) {
                resp->hr = E_INVALIDARG;
            } else {
                switch (req->op) {
                case MIME_NLM_OP_QUERY_SNAPSHOT:
                    NpBuildSnapshot(resp, FALSE);
                    break;
                case MIME_NLM_OP_REFRESH:
                    NpStateNotifyChange(TRUE);
                    NpBuildSnapshot(resp, TRUE);
                    break;
                case MIME_NLM_OP_SET_NAME:
                case MIME_NLM_OP_SET_DESC:
                case MIME_NLM_OP_SET_CATEGORY: {
                    HRESULT hr = NpSetProfileProperty(pipe, req->op, &req->target_id, req->param, req->text);
                    if (SUCCEEDED(hr))
                        NpBuildSnapshot(resp, FALSE);
                    else
                        resp->hr = hr;
                    break;
                }
                case MIME_NLM_OP_WAIT_CHANGE:
                    NpWaitForChange(req->generation, req->param, resp);
                    break;
                default:
                    resp->hr = E_INVALIDARG;
                    break;
                }
            }
            if (!write_exact(pipe, resp, sizeof(*resp)))
                break;
            FlushFileBuffers(pipe);
        }
    }
    if (req)
        LocalFree(req);
    if (resp)
        LocalFree(resp);
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    return 0;
}

static HANDLE create_pipe_instance(SECURITY_ATTRIBUTES *sa)
{
    return CreateNamedPipeW(MIME_NLM_PIPE_NAME_W, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, PIPE_UNLIMITED_INSTANCES,
                            sizeof(MIME_NLM_RESP), sizeof(MIME_NLM_REQ), 5000, sa);
}

static DWORD WINAPI pipe_server_thread(LPVOID arg)
{
    (void)arg;
    PSECURITY_DESCRIPTOR sd = nullptr;
    ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GRGW;;;WD)(A;;GRGW;;;AC)", 1, &sd, nullptr);
    SECURITY_ATTRIBUTES sa = {sizeof(sa), sd, FALSE};
    SECURITY_ATTRIBUTES *psa = sd ? &sa : nullptr;

    HANDLE ov_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov_event) {
        if (sd)
            LocalFree(sd);
        return 0;
    }

    HANDLE pipe = create_pipe_instance(psa);
    while (WaitForSingleObject(g_stop, 0) != WAIT_OBJECT_0) {
        if (pipe == INVALID_HANDLE_VALUE) {
            Sleep(25);
            pipe = create_pipe_instance(psa);
            continue;
        }
        ResetEvent(ov_event);
        OVERLAPPED ov = {};
        ov.hEvent = ov_event;
        BOOL connected = ConnectNamedPipe(pipe, &ov);
        if (!connected) {
            DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            } else if (err == ERROR_IO_PENDING) {
                HANDLE waits[2] = {ov_event, g_stop};
                DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0) {
                    DWORD dummy = 0;
                    connected = GetOverlappedResult(pipe, &ov, &dummy, FALSE);
                } else {
                    CancelIo(pipe);
                    CloseHandle(pipe);
                    pipe = INVALID_HANDLE_VALUE;
                    break;
                }
            }
        }
        /* Pre-create the next listening instance immediately so clients never hit a 0-instance gap. */
        HANDLE next_pipe = (WaitForSingleObject(g_stop, 0) != WAIT_OBJECT_0) ? create_pipe_instance(psa) : INVALID_HANDLE_VALUE;
        if (!connected) {
            CloseHandle(pipe);
            pipe = next_pipe;
            continue;
        }
        HANDLE worker = CreateThread(nullptr, 0, client_worker, pipe, 0, nullptr);
        if (worker) {
            CloseHandle(worker);
        } else {
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
        }
        pipe = next_pipe;
    }

    if (pipe != INVALID_HANDLE_VALUE)
        CloseHandle(pipe);
    CloseHandle(ov_event);
    if (sd)
        LocalFree(sd);
    return 0;
}

/* ------------------------------------------------------------------ Service Control & Main */

static void set_state(DWORD state)
{
    g_status.dwCurrentState = state;
    g_status.dwControlsAccepted =
        state == SERVICE_RUNNING ? (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_PARAMCHANGE | SERVICE_ACCEPT_NETBINDCHANGE) : 0;
    g_status.dwCheckPoint = state == SERVICE_START_PENDING || state == SERVICE_STOP_PENDING ? 1 : 0;
    g_status.dwWaitHint = g_status.dwCheckPoint ? 60000 : 0;
    if (g_handle)
        SetServiceStatus(g_handle, &g_status);
}

static DWORD WINAPI control(DWORD code, DWORD type, void *data, void *context)
{
    (void)type;
    (void)data;
    (void)context;
    switch (code) {
    case SERVICE_CONTROL_STOP:
        if (g_status.dwCurrentState == SERVICE_RUNNING) {
            set_state(SERVICE_STOP_PENDING);
            NpStateShutdown();
            SetEvent(g_stop);
        }
        return NO_ERROR;
    case SERVICE_CONTROL_PARAMCHANGE:
    case SERVICE_CONTROL_NETBINDADD:
    case SERVICE_CONTROL_NETBINDREMOVE:
    case SERVICE_CONTROL_NETBINDENABLE:
    case SERVICE_CONTROL_NETBINDDISABLE:
        NpStateNotifyChange(TRUE);
        return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
        return NO_ERROR;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

static void fail(HRESULT hr)
{
    g_status.dwWin32ExitCode = ERROR_SERVICE_SPECIFIC_ERROR;
    g_status.dwServiceSpecificExitCode = (DWORD)hr;
    set_state(SERVICE_STOPPED);
}

DECLSPEC_EXPORT void WINAPI ServiceMain(DWORD argc, LPWSTR *argv)
{
    (void)argc;
    (void)argv;
    memset(&g_status, 0, sizeof(g_status));
    g_status.dwServiceType = SERVICE_WIN32_SHARE_PROCESS;
    g_handle = RegisterServiceCtrlHandlerExW(L"netprofm", control, nullptr);
    if (!g_handle)
        return;
    set_state(SERVICE_START_PENDING);
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HRESULT hr = g_stop ? CoInitializeEx(nullptr, COINIT_MULTITHREADED) : HRESULT_FROM_WIN32(GetLastError());
    if (FAILED(hr)) {
        if (g_stop) {
            CloseHandle(g_stop);
            g_stop = nullptr;
        }
        fail(hr);
        return;
    }

    NpStateInit(g_stop);
    start_net_monitors();
    g_pipe_thread = CreateThread(nullptr, 0, pipe_server_thread, nullptr, 0, nullptr);

    hr = CoRegisterClassObject(&CLSID_NetworkListManagerService, (IUnknown *)&g_factory, CLSCTX_LOCAL_SERVER,
                               REGCLS_MULTIPLEUSE, &g_cookie);
    if (FAILED(hr)) {
        NpStateShutdown();
        SetEvent(g_stop);
        if (g_pipe_thread) {
            WaitForSingleObject(g_pipe_thread, 5000);
            CloseHandle(g_pipe_thread);
            g_pipe_thread = nullptr;
        }
        stop_net_monitors();
        CoUninitialize();
        CloseHandle(g_stop);
        g_stop = nullptr;
        fail(hr);
        return;
    }

    set_state(SERVICE_RUNNING);
    WaitForSingleObject(g_stop, INFINITE);

    CoRevokeClassObject(g_cookie);
    NpDisconnectObjects();
    NpStateShutdown();
    if (g_pipe_thread) {
        WaitForSingleObject(g_pipe_thread, 5000);
        CloseHandle(g_pipe_thread);
        g_pipe_thread = nullptr;
    }
    stop_net_monitors();
    CoUninitialize();
    set_state(SERVICE_STOPPED);
    CloseHandle(g_stop);
    g_stop = nullptr;
}

DECLSPEC_EXPORT void WINAPI SvchostPushServiceGlobalsEx(void *globals)
{
    (void)globals;
}
