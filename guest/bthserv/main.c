#include "bthserv_private.h"
#include "../lib/localrpc/listener.h"


static SERVICE_STATUS_HANDLE g_handle;
static SERVICE_STATUS g_status;
static BOOL g_rpc_registered, g_gatt_registered, g_control_registered;
static HANDLE g_stop_event;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    return TRUE;
}

static void update_status(void)
{
    if (g_handle)
        SetServiceStatus(g_handle, &g_status);
}

static RPC_STATUS start_rpc(void)
{
    RPC_STATUS status = local_rpc_listen(L"BthServ", L"D:(A;;GA;;;SY)(A;;GA;;;LS)(A;;0x12019b;;;AU)");
    if (!status) {
        status = I_RpcMimeRegisterLocalInterface(BthServ_s_ifspec, L"BthServ", 1048576, local_rpc_authorize);
        if (!status)
            g_rpc_registered = TRUE;
    }
    if (!status) {
        status = I_RpcMimeRegisterLocalInterface(BthGatt_s_ifspec, L"BthServ", 1048576, local_rpc_authorize);
        if (!status)
            g_gatt_registered = TRUE;
    }
    if (!status)
        status = local_rpc_publish(BthServ_s_ifspec, L"BthServ", TRUE);
    if (!status) {
        status = BthStartBluetoothControl();
        g_control_registered = !status;
    }
    return status;
}

static void stop_rpc(void)
{
    if (g_control_registered) {
        BthStopBluetoothControl();
        g_control_registered = FALSE;
    }
    if (!g_rpc_registered)
        return;
    local_rpc_publish(BthServ_s_ifspec, L"BthServ", FALSE);
    if (g_gatt_registered) {
        RpcServerUnregisterIfEx(BthGatt_s_ifspec, nullptr, 1);
        g_gatt_registered = FALSE;
    }
    RpcServerUnregisterIfEx(BthServ_s_ifspec, nullptr, 1);
    g_rpc_registered = FALSE;
}

static void stopped(DWORD error)
{
    stop_rpc();
    if (g_stop_event)
        CloseHandle(g_stop_event);
    g_stop_event = nullptr;
    g_status.dwControlsAccepted = 0;
    g_status.dwCurrentState = SERVICE_STOPPED;
    g_status.dwWin32ExitCode = error;
    g_status.dwCheckPoint = 0;
    g_status.dwWaitHint = 0;
    update_status();
}

static DWORD WINAPI control_handler(DWORD control, DWORD event_type, LPVOID event_data, LPVOID context)
{
    switch (control) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
        g_status.dwCurrentState = SERVICE_STOP_PENDING;
        update_status();
        SetEvent(g_stop_event);
        return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
        update_status();
        return NO_ERROR;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

/* as on windows the entry stays until the service is told to stop, so the host keeps the library that long. */
void WINAPI ServiceMain(DWORD argc, LPWSTR *argv)
{
    memset(&g_status, 0, sizeof(g_status));
    g_status.dwServiceType = SERVICE_WIN32_SHARE_PROCESS;
    g_status.dwCurrentState = SERVICE_START_PENDING;
    g_handle = RegisterServiceCtrlHandlerExW(L"bthserv", control_handler, nullptr);
    if (!g_handle)
        return;
    update_status();
    g_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    RPC_STATUS status = g_stop_event ? start_rpc() : GetLastError();
    if (status) {
        stopped(status);
        return;
    }
    g_status.dwCurrentState = SERVICE_RUNNING;
    g_status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    update_status();
    WaitForSingleObject(g_stop_event, INFINITE);
    stopped(NO_ERROR);
}
