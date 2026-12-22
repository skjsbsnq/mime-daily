/*
 * the event trace consumers that open a log by options, and the isolation functions of sechost.dll. the consumers that
 * open a log by its record are in sechost_trace.c. containers that isolate a process need app container profiles, which
 * the machine does not have.
 */
#include "advapi32_private.h"

#define INVALID_PROCESSTRACE_HANDLE_ ((ULONGLONG)-1)

/* the start of EVENT_TRACE_LOGFILE: the file and session names, then the mode of the log. */
typedef struct TRACE_LOGFILEW_START {
    PWSTR LogFileName;
    PWSTR LoggerName;
    LONGLONG CurrentTime;
    ULONG BuffersRead;
    ULONG LogFileMode;
} TRACE_LOGFILEW_START;

typedef struct TRACE_LOGFILEA_START {
    PSTR LogFileName;
    PSTR LoggerName;
    LONGLONG CurrentTime;
    ULONG BuffersRead;
    ULONG LogFileMode;
} TRACE_LOGFILEA_START;

static ULONGLONG trace_failed(DWORD error)
{
    SetLastError(error);
    return INVALID_PROCESSTRACE_HANDLE_;
}

/* a log file must exist to be opened; reading its format is beyond this machine. */
static ULONGLONG open_trace_file(PCWSTR name)
{
    if (!name)
        return trace_failed(ERROR_INVALID_PARAMETER);
    HANDLE file = CreateFileW(name, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return trace_failed(GetLastError());
    CloseHandle(file);
    return trace_failed(ERROR_NOT_SUPPORTED);
}

static void *sechost_trace_proc(PCSTR name, void *self)
{
  HMODULE mod = GetModuleHandleW(L"sechost.dll");
  if (!mod) {
    mod = LoadLibraryW(L"sechost.dll");
  }
  if (!mod) {
    return nullptr;
  }
  void *fn = (void *)GetProcAddress(mod, name);
  if (!fn || fn == self) {
    return nullptr;
  }
  return fn;
}

ADVAPI ULONGLONG WINAPI OpenTraceFromFile(
  PCWSTR name, PVOID options, PVOID header)
{
  typedef ULONGLONG(WINAPI *OPEN_TRACE_FROM_FILE)(PCWSTR, PVOID, PVOID);
  OPEN_TRACE_FROM_FILE fn = (OPEN_TRACE_FROM_FILE)sechost_trace_proc(
    "OpenTraceFromFile", (void *)OpenTraceFromFile);
  if (fn) {
    return fn(name, options, header);
  }
  (void)header;
  if (!options) {
    return trace_failed(ERROR_INVALID_PARAMETER);
  }
  return open_trace_file(name);
}

ADVAPI ULONGLONG WINAPI OpenTraceFromBufferStream(
  PVOID options, PVOID callback, PVOID context)
{
  typedef ULONGLONG(WINAPI *OPEN_TRACE_FROM_STREAM)(PVOID, PVOID, PVOID);
  OPEN_TRACE_FROM_STREAM fn = (OPEN_TRACE_FROM_STREAM)sechost_trace_proc(
    "OpenTraceFromBufferStream", (void *)OpenTraceFromBufferStream);
  if (fn) {
    return fn(options, callback, context);
  }
  (void)context;
  if (!options || !callback) {
    return trace_failed(ERROR_INVALID_PARAMETER);
  }
  return trace_failed(ERROR_NOT_SUPPORTED);
}

ADVAPI ULONGLONG WINAPI OpenTraceFromRealTimeLoggerWithAllocationOptions(
  PCWSTR name, PVOID options, ULONG_PTR a3, ULONG_PTR a4, PVOID header)
{
  typedef ULONGLONG(WINAPI *OPEN_TRACE_RT_ALLOC)(
    PCWSTR, PVOID, ULONG_PTR, ULONG_PTR, PVOID);
  OPEN_TRACE_RT_ALLOC fn = (OPEN_TRACE_RT_ALLOC)sechost_trace_proc(
    "OpenTraceFromRealTimeLoggerWithAllocationOptions",
    (void *)OpenTraceFromRealTimeLoggerWithAllocationOptions);
  if (fn) {
    return fn(name, options, a3, a4, header);
  }
  (void)a3;
  (void)a4;
  (void)header;
  if (!name) {
    return trace_failed(ERROR_INVALID_NAME);
  }
  if (!options) {
    return trace_failed(ERROR_INVALID_PARAMETER);
  }
  return trace_failed(ERROR_NOT_SUPPORTED);
}

ADVAPI ULONGLONG WINAPI OpenTraceFromRealTimeLogger(
  PCWSTR name, PVOID options, PVOID header)
{
  typedef ULONGLONG(WINAPI *OPEN_TRACE_RT)(PCWSTR, PVOID, PVOID);
  OPEN_TRACE_RT fn = (OPEN_TRACE_RT)sechost_trace_proc(
    "OpenTraceFromRealTimeLogger", (void *)OpenTraceFromRealTimeLogger);
  if (fn) {
    return fn(name, options, header);
  }
  return OpenTraceFromRealTimeLoggerWithAllocationOptions(
    name, options, 0, 0, header);
}

/* ------------------------------------------------------------------ isolation containers */

/* what an isolation container holds that is allocated: its name and the sids it grants. */
typedef struct ISOLATION_CONTAINER_ {
    PWSTR Name;
    DWORD Reserved;
    DWORD Kind;
    PVOID Policy;
    SID_AND_ATTRIBUTES *Sids;
    DWORD SidCount;
} ISOLATION_CONTAINER_;

ADVAPI NTSTATUS WINAPI FreeContainer(ISOLATION_CONTAINER_ *container)
{
    if (container->Name) {
        RtlFreeHeap(NtCurrentPeb()->ProcessHeap, 0, container->Name);
        container->Name = nullptr;
    }
    for (DWORD i = 0; container->Sids && i < container->SidCount; i++)
        if (container->Sids[i].Sid)
            RtlFreeHeap(NtCurrentPeb()->ProcessHeap, 0, container->Sids[i].Sid);
    if (container->Sids)
        RtlFreeHeap(NtCurrentPeb()->ProcessHeap, 0, container->Sids);
    container->Sids = nullptr;
    container->SidCount = 0;
    return STATUS_SUCCESS;
}

/* the manifests of the containers name app container profiles, and profiles are not available. */
ADVAPI BOOL WINAPI CreateIsolationContainer(PCWSTR a1, PCWSTR a2, PCWSTR container, PVOID options)
{
    (void)a1;
    (void)a2;
    (void)options;
    SetLastError(container && *container ? ERROR_NOT_SUPPORTED : ERROR_INVALID_PARAMETER);
    return FALSE;
}

ADVAPI BOOL WINAPI DeleteIsolationContainer(PCWSTR a1, PCWSTR a2, PCWSTR container)
{
    (void)a1;
    (void)a2;
    SetLastError(container && *container ? ERROR_NOT_SUPPORTED : ERROR_INVALID_PARAMETER);
    return FALSE;
}

ADVAPI BOOL WINAPI CreateIsolatedProcess(PCWSTR a1, PCWSTR a2, PCWSTR container, PCWSTR command_line, PVOID options,
                                         PVOID process_options, PVOID process_information)
{
    (void)a1;
    (void)a2;
    (void)command_line;
    (void)options;
    (void)process_options;
    (void)process_information;
    SetLastError(container && *container ? ERROR_NOT_SUPPORTED : ERROR_INVALID_PARAMETER);
    return FALSE;
}

/* the policies that come with the container manifest are read by a parser that is not here. */
ADVAPI NTSTATUS WINAPI GetEmbeddedContainerIsolationPolicy(PUNICODE_STRING manifest, PVOID container)
{
    (void)container;
    if (!manifest || !manifest->Buffer || !manifest->Length)
        return STATUS_INVALID_PARAMETER;
    return STATUS_NOT_SUPPORTED;
}

ADVAPI NTSTATUS WINAPI GetEmbeddedImageMitigationPolicy(PUNICODE_STRING manifest, PVOID options, PVOID filter, int *found)
{
    (void)options;
    (void)filter;
    if (!manifest)
        return STATUS_INVALID_PARAMETER;
    if (!manifest->Buffer || !manifest->Length) {
        *found = 0;
        return STATUS_SUCCESS;
    }
    return STATUS_NOT_SUPPORTED;
}
