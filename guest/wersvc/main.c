/*
 * WerSvc.dll: windows error reporting, as the service answers the crash reports of faultrep. it listens on
 * \WindowsErrorReportingServicePort, names it to the kernel through SystemErrorPortInformation and sets
 * \KernelObjects\SystemErrorPortReady, which ntdll waits on before it connects. a report of a crash, the message
 * 0x20000000 of ReportExceptionInternal, starts WerFault.exe -u -p <pid> -s <shared memory> as the user of the process
 * that crashed, and the answer carries a handle of WerFault that faultrep waits on, as CWerService::SvcReportCrash
 * gives it.
 */
#include <mime/nt.h>
#include <mime/ntapi.h>
#include <mime/ntrtlsec.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winsvc.h>

WINBASEAPI BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(LPCWSTR text, DWORD revision,
                                                                            PSECURITY_DESCRIPTOR *sd, PULONG size);
WINBASEAPI BOOL WINAPI OpenProcessToken(HANDLE process, DWORD access, PHANDLE token);
WINBASEAPI BOOL WINAPI DuplicateTokenEx(HANDLE token, DWORD access, LPSECURITY_ATTRIBUTES attributes, DWORD level,
                                        DWORD type, PHANDLE out);

typedef struct {
    ULONG Flags;
    ULONG QosLength, ImpersonationLevel;
    UCHAR TrackingMode, EffectiveOnly;
    SIZE_T MaxMessageLength, MemoryBandwidth, MaxPoolUsage, MaxSectionSize, MaxViewSize, MaxTotalSectionSize;
    ULONG DupObjectTypes;
#ifdef _WIN64
    ULONG Reserved;
#endif
} ALPC_PORT_ATTRIBUTES;

typedef struct {
    USHORT DataLength, TotalLength;
    USHORT Type, DataInfoOffset;
    CLIENT_ID ClientId;
    ULONG MessageId;
    union {
        SIZE_T ClientViewSize;
        ULONG CallbackId;
    };
} PORT_MESSAGE;

typedef struct {
    ULONG Allocated, Valid;
    PVOID PortContext, MessageContext;
    ULONG Sequence, MessageId, CallbackId, Reserved;
} CONTEXT_ATTRIBUTES;

NTSYSAPI NTSTATUS NTAPI NtOpenEvent(PHANDLE event, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes);
NTSYSAPI NTSTATUS NTAPI RtlAdjustPrivilege(ULONG privilege, BOOLEAN enable, BOOLEAN thread, PBOOLEAN old);

#define LPC_REQUEST 1
#define LPC_PORT_CLOSED 5
#define LPC_CLIENT_DIED 6
#define LPC_EXCEPTION 7
#define LPC_KERNELMODE_MESSAGE 0x8000
#define DBGKM_ERROR_REPORT_API 7
#define LPC_CONNECTION_REQUEST 10
#define ALPC_MESSAGE_CONTEXT_ATTRIBUTE 0x20000000
#define SYSTEM_ERROR_PORT_INFORMATION 114
#define TOKEN_ACCESS (0x0001 | 0x0002 | 0x0008)
#define SE_ASSIGNPRIMARYTOKEN_PRIVILEGE_ 3
#define SE_INCREASE_QUOTA_PRIVILEGE_ 5
#define SE_TCB_PRIVILEGE_ 7
#define SE_DEBUG_PRIVILEGE_ 20
#define SE_IMPERSONATE_PRIVILEGE_ 29
#define IMPERSONATION_LEVEL 2
#define TOKEN_PRIMARY 1
#define TOKEN_USER 1
#define TOKEN_SESSION_ID 12
#define TOKEN_INTEGRITY_LEVEL 25
#define TOKEN_IS_APP_CONTAINER 29
#define SECURITY_MANDATORY_MEDIUM_RID_ 0x2000

/* the message of the port: the header, then the kind, the status, and what the kind carries. */
#define WER_MESSAGE_SIZE 0x578
#define WER_KIND 0x28
#define WER_STATUS 0x2C
#define WER_REPLY_HANDLE 0x30
#define WER_SHARED_MEMORY 0x38
#define WER_REPORT_CRASH 0x20000000
#define WER_CRASH_REPORTED 0x20000002
#define WER_CRASH_FAILED 0x20000004

#define GLOBALS_REGISTER_STOP 24
typedef DWORD(WINAPI *REGISTER_STOP)(HANDLE *wait, const WCHAR *service, HANDLE event, void *callback, void *context,
                                     DWORD flags);

static void **g_globals;
static SERVICE_STATUS_HANDLE g_handle;
static SERVICE_STATUS g_status;
static HANDLE g_port, g_ready, g_stop_event, g_stop_wait;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    return TRUE;
}

void WINAPI SvchostPushServiceGlobals(void **globals)
{
    g_globals = globals;
}

static DWORD WINAPI control_handler(DWORD control, DWORD event_type, LPVOID event_data, LPVOID context)
{
    if (control == SERVICE_CONTROL_INTERROGATE)
        return NO_ERROR;
    if (control != SERVICE_CONTROL_STOP && control != SERVICE_CONTROL_SHUTDOWN)
        return ERROR_CALL_NOT_IMPLEMENTED;
    g_status.dwCurrentState = SERVICE_STOP_PENDING;
    g_status.dwControlsAccepted = 0;
    SetServiceStatus(g_handle, &g_status);
    SetEvent(g_stop_event);
    return NO_ERROR;
}

/*
 * WerFault.exe -u -p <pid> -s <section> as the user of the process, in its session, with the shared memory of faultrep
 * inherited at the value the command line names. returns WerFault's handle duplicated into the process.
 */
static BOOL low_rights(HANDLE token)
{
    ULONG app = 0, n;
    if (NT_SUCCESS(NtQueryInformationToken(token, TOKEN_IS_APP_CONTAINER, &app, sizeof(app), &n)) && app)
        return TRUE;
    PSID label[2 + SECURITY_MAX_SID_SIZE / sizeof(PSID)];
    if (!NT_SUCCESS(NtQueryInformationToken(token, TOKEN_INTEGRITY_LEVEL, label, sizeof(label), &n)))
        return FALSE;
    return *RtlSubAuthoritySid(label[0], *RtlSubAuthorityCountSid(label[0]) - 1) < SECURITY_MANDATORY_MEDIUM_RID_;
}

/* a service's virtual account, S-1-5-80 to S-1-5-111. */
static BOOL virtual_account(HANDLE token)
{
    PSID user[2 + SECURITY_MAX_SID_SIZE / sizeof(PSID)];
    ULONG n;
    if (!NT_SUCCESS(NtQueryInformationToken(token, TOKEN_USER, user, sizeof(user), &n)))
        return FALSE;
    static const UCHAR nt_authority[6] = {0, 0, 0, 0, 0, 5};
    return *RtlSubAuthorityCountSid(user[0]) && !memcmp(RtlIdentifierAuthoritySid(user[0]), nt_authority, 6) &&
           *RtlSubAuthoritySid(user[0], 0) - 80 <= 31;
}

/*
 * as WerpInitiateCrashReporting of faultrep: the crash of an app container or of a token below medium integrity
 * gets the token of its session's user, and keeps its own when the session has none.
 */
static void user_token_for(HANDLE *token)
{
    ULONG session = 0, n;
    if (!low_rights(*token) || virtual_account(*token) ||
        !NT_SUCCESS(NtQueryInformationToken(*token, TOKEN_SESSION_ID, &session, sizeof(session), &n)) || !session)
        return;
    HMODULE wts = LoadLibraryExW(L"wtsapi32.dll", nullptr, 0x800);
    BOOL(WINAPI * query)(ULONG, PHANDLE) = wts ? (void *)GetProcAddress(wts, "WTSQueryUserToken") : nullptr;
    HANDLE user = nullptr;
    if (query && query(session, &user)) {
        CloseHandle(*token);
        *token = user;
    }
    if (wts)
        FreeLibrary(wts);
}

static NTSTATUS start_werfault(HANDLE client, HANDLE inherited, HANDLE *werfault, HANDLE *ours)
{
    HANDLE token = nullptr, primary = nullptr;
    NTSTATUS status = STATUS_ACCESS_DENIED;
    BOOL opened = OpenProcessToken(client, TOKEN_ACCESS, &token);
    if (opened)
        user_token_for(&token);
    if (opened &&
        DuplicateTokenEx(token, MAXIMUM_ALLOWED, nullptr, IMPERSONATION_LEVEL, TOKEN_PRIMARY, &primary)) {
        WCHAR system[MAX_PATH], image[MAX_PATH + 16], line[MAX_PATH + 96];
        /* a 32-bit program's crash goes to the WerFault of SysWOW64. */
        BOOL wow64 = FALSE;
        IsWow64Process(client, &wow64);
        UINT n = wow64 ? GetSystemWow64DirectoryW(system, MAX_PATH) : GetSystemDirectoryW(system, MAX_PATH);
        if (!n || n >= MAX_PATH)
            wcscpy(system, wow64 ? L"C:\\Windows\\SysWOW64" : L"C:\\Windows\\system32");
        _snwprintf(image, RTL_NUMBER_OF(image), L"%ls\\WerFault.exe", system);
        _snwprintf(line, RTL_NUMBER_OF(line), L"%ls -u -p %lu -s %lu", image, GetProcessId(client),
                   (ULONG)(ULONG_PTR)inherited);
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        LPPROC_THREAD_ATTRIBUTE_LIST list = HeapAlloc(GetProcessHeap(), 0, size);
        STARTUPINFOEXW si = {};
        si.StartupInfo.cb = sizeof(si);
        si.StartupInfo.lpDesktop = (LPWSTR)L"winsta0\\default";
        if (list && InitializeProcThreadAttributeList(list, 1, 0, &size) &&
            UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &inherited, sizeof(inherited), nullptr,
                                      nullptr))
            si.lpAttributeList = list;
    LPVOID env = nullptr;
    HMODULE userenv = LoadLibraryExW(L"userenv.dll", nullptr, 0x800);
    BOOL(WINAPI * create_env)(LPVOID *, HANDLE, BOOL) =
      userenv ? (void *)GetProcAddress(userenv, "CreateEnvironmentBlock")
              : nullptr;
    BOOL(WINAPI * destroy_env)(LPVOID) =
      userenv ? (void *)GetProcAddress(userenv, "DestroyEnvironmentBlock")
              : nullptr;
    BOOL have_env =
      create_env && destroy_env && create_env(&env, primary, FALSE);
    DWORD flags =
      (si.lpAttributeList ? EXTENDED_STARTUPINFO_PRESENT : 0) |
      (have_env ? CREATE_UNICODE_ENVIRONMENT : 0);
    PROCESS_INFORMATION pi;
    if (CreateProcessAsUserW(primary, image, line, nullptr, nullptr, TRUE,
                             flags, have_env ? env : nullptr, system,
                             &si.StartupInfo, &pi)) {
      CloseHandle(pi.hThread);
      status =
        !werfault || DuplicateHandle(GetCurrentProcess(), pi.hProcess, client,
                                     werfault, SYNCHRONIZE, FALSE, 0)
          ? STATUS_SUCCESS
          : STATUS_INVALID_HANDLE;
      if (ours)
        *ours = pi.hProcess;
      else
        CloseHandle(pi.hProcess);
    }
    else {
      status = STATUS_UNSUCCESSFUL;
    }
    if (have_env)
      destroy_env(env);
    if (userenv)
      FreeLibrary(userenv);
        if (si.lpAttributeList)
            DeleteProcThreadAttributeList(list);
        HeapFree(GetProcessHeap(), 0, list);
    }
    if (primary)
        CloseHandle(primary);
    if (token)
        CloseHandle(token);
    return status;
}

/* a crash faultrep reports: its shared memory is the one WerFault gets. */
static NTSTATUS report_crash(HANDLE client, HANDLE section, HANDLE *werfault)
{
    HANDLE inherited;
    if (!DuplicateHandle(client, section, GetCurrentProcess(), &inherited, 0, TRUE, DUPLICATE_SAME_ACCESS))
        return STATUS_INVALID_HANDLE;
    NTSTATUS status = start_werfault(client, inherited, werfault, nullptr);
    CloseHandle(inherited);
    return status;
}

/*
 * CWerService::ReportCrashKernelMsg: an exception the kernel reports, a fast fail or one no handler took. the service
 * makes the shared memory faultrep would have made, the size, the process and the thread, and waits for WerFault.
 */
#define SHARED_SIZE 0xF8
#define SHARED_EXCEPTION_RECORD 0x10
#define SHARED_EXCEPTION_SIZE 0x98
#define SHARED_RESULT 0xB0
#define SHARED_FLAGS 0xEC
#define SHARED_FLAG_KERNEL_CRASH 0x80000000u
#define KERNEL_MSG_EXCEPTION 0x30

static void report_kernel_crash(PORT_MESSAGE *request)
{
  DWORD pid = (DWORD)(ULONG_PTR)request->ClientId.UniqueProcess;
  HANDLE client = OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
  if (!client)
    return;
  SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, TRUE};
  HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa,
                                      PAGE_READWRITE, 0, SHARED_SIZE, nullptr);
  PULONG view =
    section ? MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, SHARED_SIZE)
            : nullptr;
  if (view) {
    memset(view, 0, SHARED_SIZE);
    view[0] = SHARED_SIZE;
    view[1] = pid;
    view[2] = (ULONG)(ULONG_PTR)request->ClientId.UniqueThread;
    if (request->TotalLength >= KERNEL_MSG_EXCEPTION + SHARED_EXCEPTION_SIZE) {
      memcpy((PUCHAR)view + SHARED_EXCEPTION_RECORD,
             (const UCHAR *)request + KERNEL_MSG_EXCEPTION,
             SHARED_EXCEPTION_SIZE);
      view[SHARED_FLAGS / 4] |= SHARED_FLAG_KERNEL_CRASH;
    }
    view[SHARED_RESULT / 4] = 0x80004005u;
    UnmapViewOfFile(view);
    HANDLE werfault = nullptr;
    if (NT_SUCCESS(start_werfault(client, section, nullptr, &werfault)) &&
        werfault) {
      WaitForSingleObject(werfault, 60000);
      CloseHandle(werfault);
    }
  }
  if (section)
    CloseHandle(section);
  CloseHandle(client);
}

static void answer(PORT_MESSAGE *request, SIZE_T length)
{
    UCHAR reply[WER_MESSAGE_SIZE] = {};
    memcpy(reply, request, length < sizeof(reply) ? length : sizeof(reply));
    PORT_MESSAGE *r = (PORT_MESSAGE *)reply;
    if (length < WER_REPLY_HANDLE + sizeof(HANDLE) || request->TotalLength > length ||
        request->TotalLength < WER_REPLY_HANDLE + sizeof(HANDLE))
        return;
    ULONG kind = *(PULONG)((PUCHAR)request + WER_KIND);
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    HANDLE werfault = nullptr;
    if (kind == WER_REPORT_CRASH && request->TotalLength >= WER_SHARED_MEMORY + sizeof(HANDLE)) {
        HANDLE client = OpenProcess(PROCESS_ALL_ACCESS, FALSE, (DWORD)(ULONG_PTR)request->ClientId.UniqueProcess);
        status = client ? report_crash(client, *(HANDLE *)((PUCHAR)request + WER_SHARED_MEMORY), &werfault)
                        : STATUS_ACCESS_DENIED;
        if (client)
            CloseHandle(client);
    }
    *(PULONG)(reply + WER_KIND) = NT_SUCCESS(status) ? WER_CRASH_REPORTED : WER_CRASH_FAILED;
    *(PULONG)(reply + WER_STATUS) = NT_SUCCESS(status) ? 0 : (ULONG)status;
    *(HANDLE *)(reply + WER_REPLY_HANDLE) = werfault;
    r->TotalLength = request->TotalLength;
    r->DataLength = request->DataLength;
    NtAlpcSendWaitReceivePort(g_port, 0, r, nullptr, nullptr, nullptr, nullptr, nullptr);
}

static DWORD WINAPI listen_port(void *unused)
{
    static UCHAR buffer[WER_MESSAGE_SIZE + 0x100];
    for (;;) {
        PORT_MESSAGE *m = (PORT_MESSAGE *)buffer;
        SIZE_T length = sizeof(buffer);
        CONTEXT_ATTRIBUTES attributes = {ALPC_MESSAGE_CONTEXT_ATTRIBUTE};
        NTSTATUS status = NtAlpcSendWaitReceivePort(g_port, 0, nullptr, nullptr, m, &length, &attributes, nullptr);
        if (!NT_SUCCESS(status)) {
            if (status == STATUS_INVALID_HANDLE || status == STATUS_PORT_DISCONNECTED)
                return 0;
            continue;
        }
        switch (m->Type & 0xFF) {
        case LPC_CONNECTION_REQUEST: {
            HANDLE *slot = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(HANDLE));
            ALPC_PORT_ATTRIBUTES pa = {};
            pa.MaxMessageLength = WER_MESSAGE_SIZE;
            if (!slot || !NT_SUCCESS(NtAlpcAcceptConnectPort(slot, g_port, 0, nullptr, &pa, slot, m, nullptr, TRUE)))
                HeapFree(GetProcessHeap(), 0, slot);
            break;
        }
        case LPC_REQUEST:
            answer(m, m->TotalLength);
            break;
        case LPC_EXCEPTION:
            if (m->TotalLength >= WER_STATUS + sizeof(ULONG) && (m->Type & LPC_KERNELMODE_MESSAGE) && *(PULONG)((PUCHAR)m + WER_KIND) == DBGKM_ERROR_REPORT_API) {
                report_kernel_crash(m);
                *(PULONG)((PUCHAR)m + WER_STATUS) = 0x00010002; /* DBG_CONTINUE */
                NtAlpcSendWaitReceivePort(g_port, 0, m, nullptr, nullptr, nullptr, nullptr, nullptr);
            }
            break;
        case LPC_PORT_CLOSED:
        case LPC_CLIENT_DIED:
            if ((attributes.Valid & ALPC_MESSAGE_CONTEXT_ATTRIBUTE) && attributes.PortContext) {
                HANDLE *slot = attributes.PortContext;
                if (*slot)
                    NtClose(*slot);
                HeapFree(GetProcessHeap(), 0, slot);
            }
            break;
        }
    }
}

static DWORD start_port(void)
{
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GA;;;SY)(A;;0x1;;;WD)(A;;0x1;;;AC)", 1, &sd,
                                                              nullptr))
        return GetLastError();
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, L"\\WindowsErrorReportingServicePort");
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &name, 0, nullptr, sd);
    ALPC_PORT_ATTRIBUTES pa = {};
    pa.MaxMessageLength = WER_MESSAGE_SIZE;
    NTSTATUS status = NtAlpcCreatePort(&g_port, &oa, &pa);
    LocalFree(sd);
    if (!NT_SUCCESS(status))
        return RtlNtStatusToDosError(status);
    HANDLE thread = CreateThread(nullptr, 0, listen_port, nullptr, 0, nullptr);
    if (!thread)
        return GetLastError();
    CloseHandle(thread);
    return 0;
}

/*
 * CWerService::StaticDelayedStartWorkItem: once the service runs, the kernel learns the port and the clients waiting in
 * WaitForWerSvc may connect.
 */
static void announce_port(void)
{
    OBJECT_ATTRIBUTES oa;
    static const WCHAR port_name[] = L"\\WindowsErrorReportingServicePort";
    NTSTATUS status =
        NtSetSystemInformation((SYSTEM_INFORMATION_CLASS)SYSTEM_ERROR_PORT_INFORMATION, (PVOID)port_name, sizeof(port_name));
    UNICODE_STRING ready;
    RtlInitUnicodeString(&ready, L"\\KernelObjects\\SystemErrorPortReady");
    InitializeObjectAttributes(&oa, &ready, 0, nullptr, nullptr);
    if (NT_SUCCESS(status) && NT_SUCCESS(NtOpenEvent(&g_ready, EVENT_MODIFY_STATE, &oa)))
        SetEvent(g_ready);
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
    if (g_ready) {
        ResetEvent(g_ready);
        NtClose(g_ready);
        g_ready = nullptr;
    }
    if (g_port)
        NtClose(g_port);
    g_port = nullptr;
    report_stopped(0);
}

void WINAPI ServiceMain(DWORD argc, LPWSTR *argv)
{
    memset(&g_status, 0, sizeof(g_status));
    g_status.dwServiceType = SERVICE_WIN32_SHARE_PROCESS;
    g_status.dwCurrentState = SERVICE_START_PENDING;
    g_status.dwCheckPoint = 1;
    g_status.dwWaitHint = 5000;
    g_handle = RegisterServiceCtrlHandlerExW(L"WerSvc", control_handler, nullptr);
    if (!g_handle)
        return;
    SetServiceStatus(g_handle, &g_status);
    /* the service opens the processes that crash and starts WerFault with their tokens. */
    static const ULONG privileges[] = {SE_ASSIGNPRIMARYTOKEN_PRIVILEGE_, SE_INCREASE_QUOTA_PRIVILEGE_, SE_TCB_PRIVILEGE_,
                                       SE_DEBUG_PRIVILEGE_, SE_IMPERSONATE_PRIVILEGE_};
    for (ULONG i = 0; i < RTL_NUMBER_OF(privileges); i++) {
        BOOLEAN old;
        RtlAdjustPrivilege(privileges[i], TRUE, FALSE, &old);
    }
    g_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD error = g_stop_event ? start_port() : GetLastError();
    if (!error)
        error = g_globals ? ((REGISTER_STOP)g_globals[GLOBALS_REGISTER_STOP])(&g_stop_wait, L"WerSvc", g_stop_event,
                                                                              (void *)stopped, nullptr, WT_EXECUTEONLYONCE)
                          : ERROR_INVALID_DATA;
    if (error) {
        report_stopped(error);
        return;
    }
    g_status.dwCurrentState = SERVICE_RUNNING;
    g_status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    g_status.dwCheckPoint = 0;
    g_status.dwWaitHint = 0;
    SetServiceStatus(g_handle, &g_status);
    announce_port();
}
