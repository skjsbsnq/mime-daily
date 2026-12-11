#define SSPIRPC_CLIENT_ONLY
#include "batch16-rpc-test.h"
#include "../../gen/services/sspirpc.h"
#include <mime/ntapi.h>
NTSYSCALLAPI NTSTATUS NTAPI NtDuplicateToken(HANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, BOOLEAN, ULONG, HANDLE *);


#include <mime/win32/winsvc.h>
NTSYSAPI NTSTATUS NTAPI RtlAcquirePrivilege(ULONG *, ULONG, ULONG, PVOID *);
NTSYSAPI void NTAPI RtlReleasePrivilege(PVOID);
static DWORD WINAPI service_control(DWORD c, DWORD e, PVOID d, PVOID x) { return 0; }
static void WINAPI system_probe(DWORD argc, WCHAR **argv)
{
    SERVICE_STATUS_HANDLE service = RegisterServiceCtrlHandlerExW(L"Batch16.Sspi.System", service_control, nullptr);
    SERVICE_STATUS status = {SERVICE_WIN32_OWN_PROCESS, SERVICE_RUNNING};
    SetServiceStatus(service, &status);
    DWORD failure = 1;
    __try {
        handle_t binding = bind_endpoint(L"lsasspirpc");
        SSPI_HANDLE context = nullptr;
        DWORD flags = 0, caps = 0, error = 0;
        SSPI_CLIENT_ID client = {GetCurrentProcessId(), GetCurrentThreadId()};
        SSPI_UNICODE_STRING name = {};
        long result = sspirpc_SspirConnectRpc(binding, "Batch16.System", 0, &flags, &caps, &context);
        if (!result) result = sspirpc_SspirGetUserName(context, &client, 2, &name, &error);
        BOOL named = !result && name.Buffer && name.Length == 38 && !memcmp(name.Buffer, L"NT AUTHORITY\\SYSTEM", name.Length);
        if (name.Buffer) OutputDebugStringW(name.Buffer);
        MIDL_user_free(name.Buffer);
        failure = named ? 2 : (result ? (DWORD)result : 100 + name.Length);
        HANDLE own = nullptr, other_session = nullptr;
        ULONG privilege = 7, session = 3;
        PVOID state = nullptr;
        NTSTATUS ts = RtlAcquirePrivilege(&privilege, 1, 0, &state);
        if (NT_SUCCESS(ts)) ts = NtOpenProcessToken(NtCurrentProcess(), 0xF01FF, &own);
        struct { ULONG Length, Level; BYTE Tracking, Effective; } qos = {12,2,0,0};
        OBJECT_ATTRIBUTES oa = {sizeof(oa), nullptr, nullptr, 0, nullptr, &qos};
        if (NT_SUCCESS(ts)) ts = NtDuplicateToken(own, 0xF01FF, &oa, FALSE, 2, &other_session);
        if (NT_SUCCESS(ts)) ts = NtSetInformationToken(other_session, 12, &session, sizeof(session));
        if (state) RtlReleasePrivilege(state);
        BOOL denied = FALSE;
        if (NT_SUCCESS(ts) && ImpersonateLoggedOnUser(other_session)) {
            __try {
                name = (SSPI_UNICODE_STRING){};
                result = sspirpc_SspirGetUserName(context, &client, 2, &name, &error);
                denied = (ULONG)result == 0xC0000008 && !name.Buffer;
                MIDL_user_free(name.Buffer);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                denied = __exception_code() == 6 || __exception_code() == RPC_S_ACCESS_DENIED;
            }
            RevertToSelf();
        }
        if (named) failure = !NT_SUCCESS(ts) ? (DWORD)ts : (denied ? 0 : 3);
        if (own) CloseHandle(own);
        if (other_session) CloseHandle(other_session);
        if (context) sspirpc_SspirDisconnectRpc(&context);
        RpcBindingFree(&binding);
    } __except (EXCEPTION_EXECUTE_HANDLER) { failure = __exception_code(); }
    status.dwCurrentState = SERVICE_STOPPED;
    status.dwWin32ExitCode = failure;
    SetServiceStatus(service, &status);
}
static void system_account_test(void)
{
    WCHAR path[1024], command[1100];
    GetModuleFileNameW(nullptr, path, RTL_NUMBER_OF(path));
    _snwprintf(command, RTL_NUMBER_OF(command), L"\"%ls\" --system-probe", path);
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    SC_HANDLE service = manager ? CreateServiceW(manager, L"Batch16.Sspi.System", nullptr,
        SERVICE_START | SERVICE_QUERY_STATUS | DELETE, SERVICE_WIN32_OWN_PROCESS,
        SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL, command, nullptr, nullptr, nullptr, L"LocalSystem", nullptr) : nullptr;
    BOOL started = service && StartServiceW(service, 0, nullptr);
    SERVICE_STATUS status = {};
    DWORD begin = GetTickCount();
    while (started && GetTickCount() - begin < 5000) {
        if (QueryServiceStatus(service, &status) && status.dwCurrentState == SERVICE_STOPPED) break;
        Sleep(20);
    }
    check(started && status.dwCurrentState == SERVICE_STOPPED && !status.dwWin32ExitCode,
          "LocalSystem SSP resolves its real name and denies cross-session context reuse");
    if (status.dwWin32ExitCode) code(status.dwWin32ExitCode);
    if (service) { DeleteService(service); CloseServiceHandle(service); }
    if (manager) CloseServiceHandle(manager);
}

void WINAPI SSPI_HANDLE_rundown(void *handle) { }
static void run(void)
{
    handle_t binding = bind_endpoint(L"lsasspirpc");
    SSPI_HANDLE context = nullptr;
    DWORD flags = 0xCC, caps = 0xCC;
    check(!sspirpc_SspirConnectRpc(binding, "Batch16", 0, &flags, &caps, &context) && context && !flags && !caps,
          "SSP connection negotiates only implemented capabilities");
    SSPI_CLIENT_ID client = {GetCurrentProcessId(), GetCurrentThreadId()};
    SSPI_UNICODE_STRING name = {};
    DWORD extended = 0;
    check(!sspirpc_SspirGetUserName(context, &client, 2, &name, &extended) && name.Buffer && name.Length && !extended,
          "SSP resolves the authenticated caller name over the wire");
    if (name.Buffer) {
        BOOL slash = FALSE;
        for (DWORD i = 0; i < name.Length / 2; i++) slash |= name.Buffer[i] == L'\\';
        check(slash, "SAM-compatible name includes the account domain");
        MIDL_user_free(name.Buffer);
    }
    client.UniqueProcess++;
    name = (SSPI_UNICODE_STRING){};
    check((ULONG)sspirpc_SspirGetUserName(context, &client, 2, &name, &extended) == 0xC0000022 && !name.Buffer && !name.Length,
          "forged client PID is denied with empty output");
    client.UniqueProcess--;
    check((ULONG)sspirpc_SspirGetUserName(context, &client, 0xDEAD, &name, &extended) == 0xC000000D &&
          !name.Buffer && extended == 87, "unsupported name format fails without a fabricated user");
    check(!sspirpc_SspirDisconnectRpc(&context) && !context, "disconnect releases the SSP context");
    RpcBindingFree(&binding);
    HANDLE base = nullptr, lowbox = nullptr, impersonation = nullptr;
    BYTE package[40] = {1,8,0,0,0,0,0,15,2};
    for (DWORD i = 1; i < 8; i++) ((DWORD *)(package + 8))[i] = 0xB0160000 + i;
    NTSTATUS status = NtOpenProcessToken(NtCurrentProcess(), 0xF01FF, &base);
    if (NT_SUCCESS(status)) status = NtCreateLowBoxToken(&lowbox, base, 0xF01FF, nullptr, package, 0, nullptr, 0, nullptr);
    struct { ULONG Length, Level; BYTE Tracking, Effective; } qos = {12,2,0,0};
    OBJECT_ATTRIBUTES oa = {sizeof(oa), nullptr, nullptr, 0, nullptr, &qos};
    if (NT_SUCCESS(status)) status = NtDuplicateToken(lowbox, 0xF01FF, &oa, FALSE, 2, &impersonation);
    check(NT_SUCCESS(status) && impersonation, "create a real low-integrity AppContainer caller");
    if (impersonation && ImpersonateLoggedOnUser(impersonation)) {
        BOOL ok = FALSE;
        __try {
            binding = bind_endpoint(L"lsasspirpc");
            context = nullptr;
            long result = sspirpc_SspirConnectRpc(binding, "Batch16.LowBox", 0, &flags, &caps, &context);
            if (!result) {
                name = (SSPI_UNICODE_STRING){};
                result = sspirpc_SspirGetUserName(context, &client, 2, &name, &extended);
                ok = !result && name.Buffer && name.Length;
                MIDL_user_free(name.Buffer);
                sspirpc_SspirDisconnectRpc(&context);
            }
            RpcBindingFree(&binding);
        } __except (EXCEPTION_EXECUTE_HANDLER) { code(__exception_code()); }
        RevertToSelf();
        check(ok, "AppContainer uses a low-integrity pipe and resolves only its authenticated user");
    } else check(FALSE, "impersonate AppContainer caller");
    if (impersonation) CloseHandle(impersonation);
    if (lowbox) CloseHandle(lowbox);
    if (base) CloseHandle(base);
    system_account_test();
    NTSTATUS anonymous = NtImpersonateAnonymousToken(NtCurrentThread());
    check(NT_SUCCESS(anonymous), "impersonate Anonymous Logon for the protected binding check");
    if (NT_SUCCESS(anonymous)) {
        BOOL denied = FALSE;
        binding = nullptr;
        __try {
            binding = bind_endpoint(L"lsasspirpc");
            denied = (ULONG)sspirpc_SspirConnectRpc(binding, "Batch16", 0, &flags, &caps, &context) == 0xC0000022;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            denied = __exception_code() == RPC_S_ACCESS_DENIED;
        }
        if (binding)
            RpcBindingFree(&binding);
        RevertToSelf();
        check(denied && !context, "protected SSP binding denies the actual anonymous caller");
    }
    auth_level = 0;
    binding = bind_endpoint(L"lsasspirpc");
    BOOL rejected = FALSE;
    __try { rejected = (ULONG)sspirpc_SspirConnectRpc(binding, "Batch16", 0, &flags, &caps, &context) == 0xC0000022; }
    __except (EXCEPTION_EXECUTE_HANDLER) { rejected = __exception_code() == RPC_S_ACCESS_DENIED; }
    check(rejected, "SSP rejects unauthenticated connections");
    RpcBindingFree(&binding);
    no_impersonation();
}
void mainCRTStartup(void)
{
    if (wcsstr(GetCommandLineW(), L"--system-probe")) {
        SERVICE_TABLE_ENTRYW table[] = {{L"Batch16.Sspi.System", system_probe}, {nullptr, nullptr}};
        StartServiceCtrlDispatcherW(table);
        ExitProcess(0);
    }
    __try { run(); }
    __except (EXCEPTION_EXECUTE_HANDLER) { code(__exception_code()); check(FALSE, "unexpected SSP RPC exception"); }
    check(!failures, "BATCH16 SSP REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
