#ifndef MIME_LOCALRPC_CLIENT_H
#define MIME_LOCALRPC_CLIENT_H
#include <mime/win32/rpc.h>
#include <mime/win32/winsvc.h>

static DWORD local_service_pid(const WCHAR *name, DWORD *pid)
{
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!manager)
        return GetLastError();
    SC_HANDLE service = OpenServiceW(manager, name, SERVICE_QUERY_STATUS);
    DWORD error = service ? 0 : GetLastError();
    ULONGLONG until = GetTickCount64() + 30000;
    BOOL started = FALSE;
    while (!error) {
        SERVICE_STATUS_PROCESS status;
        DWORD bytes;
        if (!QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, (BYTE *)&status, sizeof(status), &bytes)) {
            error = GetLastError();
            break;
        }
        if (status.dwCurrentState == SERVICE_RUNNING && status.dwProcessId) {
            *pid = status.dwProcessId;
            break;
        }
        if (status.dwCurrentState == SERVICE_STOPPED && !started) {
            SC_HANDLE start = OpenServiceW(manager, name, SERVICE_START);
            error = start && StartServiceW(start, 0, nullptr) ? 0 : GetLastError();
            if (start)
                CloseServiceHandle(start);
            if (error == ERROR_SERVICE_ALREADY_RUNNING)
                error = 0;
            started = TRUE;
        } else if (status.dwCurrentState != SERVICE_START_PENDING) {
            error = status.dwWin32ExitCode ? status.dwWin32ExitCode : ERROR_SERVICE_NOT_ACTIVE;
        } else if (GetTickCount64() >= until) {
            error = ERROR_SERVICE_REQUEST_TIMEOUT;
        } else {
            Sleep(25);
        }
    }
    if (service)
        CloseServiceHandle(service);
    CloseServiceHandle(manager);
    return error;
}

static RPC_STATUS local_rpc_bind(RPC_IF_HANDLE iface, const WCHAR *service, const WCHAR *endpoint, handle_t *binding)
{
    RPC_WSTR text = nullptr;
    *binding = nullptr;
    DWORD pid = 0;
    RPC_STATUS error = local_service_pid(service, &pid);
    if (error)
        return error;
    error = RpcStringBindingComposeW(nullptr, (RPC_WSTR)L"ncalrpc", nullptr,
                                     (RPC_WSTR)endpoint, nullptr, &text);
    if (!error)
        error = RpcBindingFromStringBindingW(text, binding);
    if (text)
        RpcStringFreeW(&text);
    if (!error)
        error = RpcBindingSetOption(*binding, MIME_RPC_OPT_SERVER_PID, pid);
    if (!error)
        error = RpcBindingSetOption(*binding, RPC_C_OPT_UNIQUE_BINDING, TRUE);
    if (!error && !endpoint)
        error = RpcEpResolveBinding(*binding, iface);
    if (error && *binding)
        RpcBindingFree(binding);
    return error;
}
#endif
