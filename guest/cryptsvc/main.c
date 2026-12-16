#include "cryptsvc_private.h"
#include "../lib/localrpc/listener.h"

WINBASEAPI BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(LPCWSTR text, DWORD revision,
                                                                            PSECURITY_DESCRIPTOR *sd, PULONG size);

static SERVICE_STATUS_HANDLE g_handle;
static SERVICE_STATUS g_status;
static HANDLE g_stop_event;
static BOOL g_rpc_registered;
static BOOL g_catdb_registered;
static BOOL g_catdb_ep_registered;

#define ACCEPTED_CONTROLS (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN)

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    return TRUE;
}

static DWORD update_status(void)
{
    if (!g_handle)
        return ERROR_INVALID_HANDLE;
    return SetServiceStatus(g_handle, &g_status) ? ERROR_SUCCESS : GetLastError();
}

static DWORD WINAPI control_handler(DWORD control, DWORD event_type, LPVOID event_data, LPVOID context)
{
    switch (control) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
        if (g_status.dwCurrentState != SERVICE_STOP_PENDING) {
            g_status.dwCurrentState = SERVICE_STOP_PENDING;
            g_status.dwCheckPoint = 1;
            g_status.dwWaitHint = 30000;
            update_status();
            SetEvent(g_stop_event);
        }
        return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
        update_status();
        return NO_ERROR;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

static RPC_STATUS start_rpc(void)
{
    RPC_STATUS status = local_rpc_listen(L"keysvc", L"D:(A;;GA;;;SY)(A;;GA;;;NS)(A;;0x12019b;;;AU)");
    if (!status) {
        status = I_RpcMimeRegisterLocalInterface(keysvc_s_ifspec, L"keysvc", 1048576, local_rpc_authorize);
        if (!status)
            g_rpc_registered = TRUE;
    }
    if (!status) {
        status = I_RpcMimeRegisterLocalInterface(catdb_s_ifspec, L"keysvc", 1048576, local_rpc_authorize);
        if (!status)
            g_catdb_registered = TRUE;
    }
    if (!status) {
        RPC_BINDING_VECTOR *bindings = nullptr;
        if (RpcServerInqBindings(&bindings) == RPC_S_OK && bindings) {
            if (RpcEpRegisterW(catdb_s_ifspec, bindings, nullptr, (RPC_WSTR)L"Catalog Database Service") == RPC_S_OK)
                g_catdb_ep_registered = TRUE;
            RpcBindingVectorFree(&bindings);
        }
    }
    return status;
}

/* the stop event fired: the interface goes, then the service is down. */
static void stopped(DWORD error)
{
    if (g_catdb_ep_registered) {
        RPC_BINDING_VECTOR *bindings = nullptr;
        if (RpcServerInqBindings(&bindings) == RPC_S_OK && bindings) {
            RpcEpUnregister(catdb_s_ifspec, bindings, nullptr);
            RpcBindingVectorFree(&bindings);
        }
        g_catdb_ep_registered = FALSE;
    }
    if (g_catdb_registered) {
        RpcServerUnregisterIfEx(catdb_s_ifspec, nullptr, 1);
        g_catdb_registered = FALSE;
    }
    if (g_rpc_registered) {
        RpcServerUnregisterIfEx(keysvc_s_ifspec, nullptr, 1);
        g_rpc_registered = FALSE;
    }
    CatDbCleanup();
    if (g_stop_event)
        CloseHandle(g_stop_event);
    g_stop_event = nullptr;
    g_status.dwWin32ExitCode = error;
    g_status.dwControlsAccepted = 0;
    g_status.dwCurrentState = SERVICE_STOPPED;
    g_status.dwCheckPoint = 0;
    g_status.dwWaitHint = 0;
    update_status();
}

void WINAPI CryptServiceMain(DWORD argc, LPWSTR *argv)
{
    memset(&g_status, 0, sizeof(g_status));
    g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_status.dwCurrentState = SERVICE_START_PENDING;
    g_status.dwCheckPoint = 1;
    g_status.dwWaitHint = 30000;
    g_handle = RegisterServiceCtrlHandlerExW(L"CryptSvc", control_handler, nullptr);
    if (!g_handle)
        return;
    update_status();
    g_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stop_event) {
        stopped(GetLastError());
        return;
    }
    DWORD error = start_rpc();
    if (error) {
        stopped(error);
        return;
    }
    g_status.dwCurrentState = SERVICE_RUNNING;
    g_status.dwControlsAccepted = ACCEPTED_CONTROLS;
    g_status.dwCheckPoint = 0;
    g_status.dwWaitHint = 0;
    error = update_status();
    if (!error)
        WaitForSingleObject(g_stop_event, INFINITE);
    stopped(error);
}
