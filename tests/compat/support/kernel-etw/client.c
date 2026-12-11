#include <mime/win32/winbase.h>
#include <mime/win32/winsvc.h>
#include <mime/ntapi.h>
#include <mime/etwkm.h>
#include "../batch9/etw-layout.h"
#include "contract.h"

DECLSPEC_IMPORT ULONG WINAPI StartTraceW(ULONGLONG *, PCWSTR, EVENT_TRACE_PROPERTIES_ *);
DECLSPEC_IMPORT ULONG WINAPI ControlTraceW(ULONGLONG, PCWSTR, EVENT_TRACE_PROPERTIES_ *, ULONG);
DECLSPEC_IMPORT ULONG WINAPI EnableTraceEx2(ULONGLONG, const GUID *, ULONG, UCHAR, ULONGLONG, ULONGLONG, ULONG, void *);
DECLSPEC_IMPORT ULONGLONG WINAPI OpenTraceW(EVENT_TRACE_LOGFILEW_ *);
DECLSPEC_IMPORT ULONG WINAPI ProcessTrace(ULONGLONG *, ULONG, FILETIME *, FILETIME *);
DECLSPEC_IMPORT ULONG WINAPI CloseTrace(ULONGLONG);

DECLSPEC_IMPORT ULONG WINAPI EventRegister(const GUID *, PVOID, PVOID, ULONGLONG *);
DECLSPEC_IMPORT ULONG WINAPI EventUnregister(ULONGLONG);
DECLSPEC_IMPORT ULONG WINAPI EventWriteTransfer(ULONGLONG, const void *, const GUID *, const GUID *, ULONG, const void *);

#define USER_MARKER 0xe721c052u

typedef struct {
    EVENT_TRACE_PROPERTIES_ Props;
    WCHAR Name[128], File[260];
} PROPS;

typedef struct {
    ULONG Version, Property, Flags;
    GUID Source;
    const void *Filters;
    ULONG Count;
} ENABLE_PARAMS;

static unsigned failures, received, user_received;
static BOOL bad_record;

static void check(BOOL pass, const char *name)
{
    DWORD written;
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(output, pass ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(output, name, lstrlenA(name), &written, nullptr);
    WriteFile(output, "\r\n", 2, &written, nullptr);
    failures += !pass;
}

static void init_properties(PROPS *p, PCWSTR path)
{
    *p = (PROPS){.Props = {
        .Wnode = {.BufferSize = sizeof(*p), .Flags = 0x20000},
        .BufferSize = 4, .LogFileMode = path ? 0x101 : 0x100,
        .LoggerNameOffset = offsetof(PROPS, Name),
    }};
    if (path) {
        p->Props.LogFileNameOffset = offsetof(PROPS, File);
        lstrcpynW(p->File, path, ARRAYSIZE(p->File));
    }
}

static ULONG enable(ULONGLONG logger, ULONG control, USHORT id)
{
    ETWS_EVENT_ID_FILTER ids = {.In = TRUE, .Count = 1, .Ids = {id}};
    struct { ULONGLONG Ptr; ULONG Size, Type; } filter = {
        (ULONG_PTR)&ids, offsetof(ETWS_EVENT_ID_FILTER, Ids) + sizeof(USHORT), 0x80000200u,
    };
    ENABLE_PARAMS params = {.Version = 2, .Property = 0x10, .Filters = &filter, .Count = 1};
    return EnableTraceEx2(logger, &test_provider, control, 4, 4, 1, 0, &params);
}

static BOOL command(HANDLE device, ULONG code, ETW_TEST_RESULT *out)
{
    DWORD bytes = 0;
    *out = (ETW_TEST_RESULT){};
    return DeviceIoControl(device, ETW_TEST_IOCTL, &code, sizeof(code), out, sizeof(*out), &bytes, nullptr) &&
           bytes == sizeof(*out);
}

static BOOL await_callback(HANDLE device, ULONG flag)
{
    for (unsigned i = 0; i < 200; i++) {
        ETW_TEST_RESULT result;
        if (!command(device, TEST_QUERY, &result))
            return FALSE;
        if (result.Callbacks & flag)
            return TRUE;
        Sleep(10);
    }
    return FALSE;
}

static BOOL write_user_event(void)
{
    ULONGLONG handle;
    if (EventRegister(&test_provider, nullptr, nullptr, &handle))
        return FALSE;
    ULONG marker = USER_MARKER;
    struct {
        USHORT Id;
        UCHAR Version, Channel, Level, Opcode;
        USHORT Task;
        ULONGLONG Keyword;
    } descriptor = {.Id = 31, .Level = 4, .Keyword = 5};
    struct { ULONGLONG Ptr; ULONG Size, Reserved; } data = {(ULONG_PTR)&marker, sizeof(marker), 0};
    ULONG status = EventWriteTransfer(handle, &descriptor, &test_activity, nullptr, 1, &data);
    ULONG closed = EventUnregister(handle);
    return !status && !closed;
}

static void WINAPI receive(EVENT_RECORD_ *record)
{
    if (memcmp(&record->ProviderId, &test_provider, sizeof(GUID)) ||
        memcmp(&record->ActivityId, &test_activity, sizeof(GUID)) || record->Id != 31 ||
        record->ProcessId != GetCurrentProcessId() || record->UserDataLength != sizeof(ULONG) ||
        !record->UserData) {
        bad_record = TRUE;
        return;
    }
    ULONG marker = *(const ULONG *)record->UserData;
    if (marker == ETW_TEST_MARKER && record->Flags == 0x41) {
        const struct {
            USHORT Reserved, Type, Linkage, Size;
            ULONGLONG Address;
        } *extended = record->ExtendedData;
        if (record->ExtendedDataCount != 1 || !extended || extended->Type != 1 ||
            extended->Size != sizeof(GUID) || !extended->Address ||
            memcmp((const void *)(ULONG_PTR)extended->Address, &test_related, sizeof(GUID)))
            bad_record = TRUE;
        received++;
    } else if (marker == USER_MARKER && record->Flags == (sizeof(void *) == 8 ? 0x40 : 0x20))
        user_received++;
    else
        bad_record = TRUE;
}

static ULONGLONG open_trace(PCWSTR name, PCWSTR path)
{
    EVENT_TRACE_LOGFILEW_ log = {
        .LogFileName = (PWSTR)path, .LoggerName = (PWSTR)name,
        .ProcessTraceMode = 0x10000000u | (name ? 0x100 : 0),
        .EventCallback = receive,
    };
    return OpenTraceW(&log);
}

static void verify_records(ULONGLONG reader, unsigned expected, unsigned expected_user, const char *message)
{
    received = user_received = 0;
    bad_record = FALSE;
    BOOL ok = reader != (ULONGLONG)-1 && !ProcessTrace(&reader, 1, nullptr, nullptr);
    check(ok && !bad_record && received == expected && user_received == expected_user, message);
    if (reader != (ULONGLONG)-1)
        CloseTrace(reader);
}

static NTSTATUS private_control(ULONGLONG channel, ULONG code, ETWKM_CONNECTION *reply)
{
    ETWKM_REQUEST request = {.Channel = channel, .Control = code};
    request.Provider.Guid = test_activity; /* A spare provider for authorization probes. */
    return NtTraceControl(ETWKM_CONTROL, &request, sizeof(request), reply, reply ? sizeof(*reply) : 0, nullptr);
}

static BOOL cross_process(ULONGLONG channel)
{
    static const WCHAR digits[] = L"0123456789abcdef";
    WCHAR id[17] = {}, path[MAX_PATH], command_line[] = L"etwkm owner";
    for (unsigned i = 0; i < 16; ++i)
        id[15 - i] = digits[(channel >> (i * 4)) & 15];
    if (!SetEnvironmentVariableW(L"MIME_ETW_CONTRACT_CHANNEL", id))
        return FALSE;
    STARTUPINFOW startup = {.cb = sizeof(startup)};
    PROCESS_INFORMATION child;
    BOOL started = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path)) &&
                   CreateProcessW(path, command_line, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &child);
    SetEnvironmentVariableW(L"MIME_ETW_CONTRACT_CHANNEL", nullptr);
    if (!started)
        return FALSE;
    DWORD code = 1;
    BOOL completed = WaitForSingleObject(child.hProcess, 10000) == WAIT_OBJECT_0;
    if (completed)
        GetExitCodeProcess(child.hProcess, &code);
    else
        TerminateProcess(child.hProcess, 1);
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    return completed && code == 0;
}

void mainCRTStartup(void)
{
    WCHAR id[17];
    if (wcsstr(GetCommandLineW(), L" owner") && GetEnvironmentVariableW(L"MIME_ETW_CONTRACT_CHANNEL", id, 17) == 16) {
        ULONGLONG channel = 0;
        for (unsigned i = 0; i < 16; ++i)
            channel = (channel << 4) | (id[i] <= L'9' ? id[i] - L'0' : id[i] - L'a' + 10);
        ExitProcess(private_control(channel, ETWKM_STOP, nullptr) != STATUS_ACCESS_DENIED);
    }
    if (wcsstr(GetCommandLineW(), L" deny")) {
        ETWKM_CONNECTION reply;
        ExitProcess(private_control(0, ETWKM_ENABLE, &reply) != STATUS_ACCESS_DENIED);
    }

    ETWKM_CONNECTION probe = {};
    BOOL connected = NT_SUCCESS(private_control(0, ETWKM_ENABLE, &probe));
    check(connected && cross_process(probe.Channel), "another controller process cannot stop a kernel channel");
    if (connected) {
        check(NT_SUCCESS(private_control(probe.Channel, ETWKM_STOP, nullptr)), "owner closes channel after denial");
        NtUnmapViewOfSection(NtCurrentProcess(), (void *)(ULONG_PTR)probe.View);
    }

    WCHAR temp[MAX_PATH], path[MAX_PATH];
    if (!GetTempPathW(ARRAYSIZE(temp), temp) || !GetTempFileNameW(temp, L"etw", 0, path)) {
        check(FALSE, "temporary ETL path");
        ExitProcess(1);
    }
    PROPS p;
    init_properties(&p, path);
    ULONGLONG trace = 0, exclude = 0;
    ULONGLONG live = (ULONGLONG)-1, filtered = (ULONGLONG)-1;
    SC_HANDLE manager = nullptr, service = nullptr;
    BOOL running = FALSE;
    HANDLE device = INVALID_HANDLE_VALUE;

    ULONG error = StartTraceW(&trace, L"MimeKernelEtwContract", &p.Props);
    check(!error, "start mixed file and realtime session");
    if (error)
        goto cleanup;
    init_properties(&p, nullptr);
    error = StartTraceW(&exclude, L"MimeKernelEtwExcluded", &p.Props);
    check(!error, "start independent realtime session");
    if (error)
        goto cleanup;
    live = open_trace(L"MimeKernelEtwContract", nullptr);
    filtered = open_trace(L"MimeKernelEtwExcluded", nullptr);
    check(!enable(trace, 1, 31) && !enable(exclude, 1, 33), "enable provider before driver registration");

    manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE);
    if (manager)
        service = CreateServiceW(manager, L"MimeKernelEtwContract", nullptr, SERVICE_ALL_ACCESS,
                                 SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL,
                                 L"\\SystemRoot\\System32\\drivers\\MimeKernelEtwContract.sys",
                                 nullptr, nullptr, nullptr, nullptr, nullptr);
    running = service && StartServiceW(service, 0, nullptr);
    check(running, "load an ETW provider using public kernel imports");
    if (!running)
        goto cleanup;
    device = CreateFileW(L"\\\\.\\MimeKernelEtwContract", GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                         OPEN_EXISTING, 0, nullptr);
    check(device != INVALID_HANDLE_VALUE, "open kernel producer");
    if (device == INVALID_HANDLE_VALUE)
        goto cleanup;

    check(await_callback(device, SEEN_ENABLE), "registration observes existing enable");
    check(!enable(trace, 2, 31) && await_callback(device, SEEN_CAPTURE), "capture callback");
    check(await_callback(device, SEEN_SELF_REMOVED), "callback can unregister its own provider");
    ETW_TEST_RESULT result;
    check(command(device, TEST_WRITE, &result) && result.Accepted == 1 && result.Rejected == 5 &&
          result.BoundsChecked == 3, "filter and payload bounds");
    init_properties(&p, nullptr);
    check(!ControlTraceW(trace, nullptr, &p.Props, 3), "flush kernel records to ETL");
    verify_records(open_trace(nullptr, path), 1, 0, "ETL can be read after flush");
    check(command(device, TEST_WRITE, &result) && result.Accepted, "write another event for stop");
    check(write_user_event(), "publish a user event to the same trace");
    check(!enable(trace, 0, 31) && !enable(exclude, 0, 33) &&
          await_callback(device, SEEN_DISABLE), "disable callback");
    check(command(device, TEST_WRITE, &result) && !result.Accepted, "disabled write is a no-op");
    check(command(device, TEST_REMOVE, &result) && result.StaleRejected, "unregister rejects stale handle");

cleanup:
    init_properties(&p, nullptr);
    if (trace) {
        BOOL stopped = !ControlTraceW(trace, nullptr, &p.Props, 1);
        check(stopped, "stop and persist the final batch");
        if (stopped && !failures) {
            verify_records(live, 2, 1, "controller realtime stream receives kernel and user events");
            live = (ULONGLONG)-1;
            verify_records(open_trace(nullptr, path), 2, 1, "ETL contains all kernel and user events exactly once");
        }
    }
    init_properties(&p, nullptr);
    if (exclude) {
        BOOL stopped = !ControlTraceW(exclude, nullptr, &p.Props, 1);
        check(stopped, "stop independent session");
        if (stopped && filtered != (ULONGLONG)-1) {
            verify_records(filtered, 0, 0, "independent session event-ID filter keeps records out");
            filtered = (ULONGLONG)-1;
        }
    }
    if (live != (ULONGLONG)-1)
        CloseTrace(live);
    if (filtered != (ULONGLONG)-1)
        CloseTrace(filtered);
    if (device != INVALID_HANDLE_VALUE)
        CloseHandle(device);
    if (running) {
        SERVICE_STATUS status;
        check(ControlService(service, SERVICE_CONTROL_STOP, &status), "unload provider driver");
    }
    if (service) {
        DeleteService(service);
        CloseServiceHandle(service);
    }
    if (manager)
        CloseServiceHandle(manager);
    DeleteFileW(path);
    ExitProcess(failures != 0);
}
