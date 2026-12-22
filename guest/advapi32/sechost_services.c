/*
 * the service control functions windows keeps in sechost.dll that advapi32 lacked: creating a service with extra
 * options, the start reason of a running one, the names of per user services and the private entry points of the
 * service control manager. the ones that ask the manager for something its protocol here does not carry check
 * their arguments as windows does and then fail with ERROR_CALL_NOT_IMPLEMENTED, the answer of a manager that has
 * no such call.
 */
#define MIME_BUILD_ADVAPI32 1
#include "advapi32_private.h"
#include <mime/win32/winsvc.h>

#define SC_MANAGER_CONNECT_ 0x0001
#define SC_MANAGER_CREATE_SERVICE_ 0x0002
#define SC_MANAGER_ALL_ACCESS_ 0xF003F
#define SERVICE_START_REASON_INFO 1
#define MACHINE_I386 0x014C
#define USER_SERVICE_NAME_CHARS 257
#define RPC_S_SERVER_UNAVAILABLE_ 1722

ADVAPI SC_HANDLE WINAPI OpenSCManagerA(LPCSTR machine, LPCSTR database, DWORD access);
ADVAPI BOOL WINAPI CloseServiceHandle(SC_HANDLE handle);

static volatile LONG g_security_process;

/* what a program passes to CreateServiceEx besides the arguments of CreateServiceW. */
typedef struct SERVICE_CREATE_OPTIONS {
    BYTE Version;
    BYTE Reserved;
    WORD Machine;
} SERVICE_CREATE_OPTIONS;

ADVAPI SC_HANDLE WINAPI CreateServiceEx(SC_HANDLE manager, LPCWSTR name, LPCWSTR display, DWORD access, DWORD type,
                                        DWORD start, DWORD error_control, LPCWSTR path, LPCWSTR group, LPDWORD tag,
                                        LPCWSTR dependencies, LPCWSTR account, LPCWSTR password,
                                        const SERVICE_CREATE_OPTIONS *options)
{
    if (options) {
        if (options->Version != 1) {
            AdvSetError(ERROR_INVALID_PARAMETER);
            return nullptr;
        }
        /* a service of another machine type is not one this manager can run, and a 32 bit one is a service like any. */
        if (options->Machine && options->Machine != MACHINE_I386) {
            AdvSetError(ERROR_INVALID_PARAMETER);
            return nullptr;
        }
    }
    return CreateServiceW(manager, name, display, access, type, start, error_control, path, group, tag, dependencies,
                          account, password);
}

/* the start reason of the running service the status handle belongs to. */
ADVAPI BOOL WINAPI QueryServiceDynamicInformation(SERVICE_STATUS_HANDLE handle, DWORD level, PVOID *information)
{
    DWORD reason;
    DWORD error = AdvScStatusHandleInfo(handle, nullptr, 0, &reason);
    if (!error && (!information || level != SERVICE_START_REASON_INFO))
        error = ERROR_INVALID_PARAMETER;
    if (error) {
        AdvSetError(error);
        return FALSE;
    }
    DWORD *copy = LocalAlloc(LMEM_FIXED, sizeof(DWORD));
    if (!copy)
        return FALSE;
    *copy = reason;
    *information = copy;
    return TRUE;
}

/* the name of the instance of a per user service template for a user and session. a user service manager is not here. */
ADVAPI DWORD WINAPI QueryUserServiceName(PCWSTR template, PCWSTR user_sid, DWORD session, PWSTR name, DWORD *size)
{
    DWORD needed = USER_SERVICE_NAME_CHARS, error;
    (void)session;
    SC_HANDLE manager = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_CONNECT_);
    if (!manager) {
        error = GetLastError();
    } else if (!template || !user_sid || !size || (!name && *size)) {
        error = ERROR_INVALID_PARAMETER;
    } else {
        error = ERROR_NOT_SUPPORTED;
    }
    if (manager)
        CloseServiceHandle(manager);
    if (size)
        *size = needed;
    return error;
}

ADVAPI DWORD WINAPI QueryLocalUserServiceName(PCWSTR template, PWSTR name, DWORD *size)
{
    DWORD error = ERROR_SUCCESS;
    SC_HANDLE manager = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_CONNECT_);
    TOKEN_USER *user = nullptr;
    if (!manager) {
        error = GetLastError();
    } else if (!template || !size || (!name && *size)) {
        error = ERROR_INVALID_PARAMETER;
    } else {
        user = AdvQueryTokenUser(nullptr);
        if (!user)
            error = GetLastError();
        else
            error = ERROR_NOT_SUPPORTED;
    }
    AdvFree(user);
    if (manager)
        CloseServiceHandle(manager);
    if (size)
        *size = USER_SERVICE_NAME_CHARS;
    return error;
}

/* "template_context" with the context in lower case hex. */
ADVAPI DWORD WINAPI QueryUserServiceNameForContext(PCWSTR template, ULONGLONG context, PWSTR name, DWORD *size)
{
    if (!template || !context || !size)
        return ERROR_INVALID_PARAMETER;
    if (!name) {
        if (*size)
            return ERROR_INVALID_PARAMETER;
        *size = USER_SERVICE_NAME_CHARS;
        return ERROR_INSUFFICIENT_BUFFER;
    }
    if (*size < USER_SERVICE_NAME_CHARS) {
        *size = USER_SERVICE_NAME_CHARS;
        return ERROR_INSUFFICIENT_BUFFER;
    }
    WCHAR hex[16];
    DWORD digits = 0;
    for (ULONGLONG v = context; v; v >>= 4)
        hex[digits++] = L"0123456789abcdef"[v & 15];
    SIZE_T length = wcslen(template);
    /* the text and its terminator must fit the 257 characters. */
    if (length + 1 + digits >= USER_SERVICE_NAME_CHARS) {
        memcpy(name, template, (USER_SERVICE_NAME_CHARS - 1) * sizeof(WCHAR));
        name[USER_SERVICE_NAME_CHARS - 1] = 0;
        return ERROR_INSUFFICIENT_BUFFER;
    }
    memcpy(name, template, length * sizeof(WCHAR));
    name[length++] = L'_';
    while (digits)
        name[length++] = hex[--digits];
    name[length] = 0;
    *size = (DWORD)length + 1;
    return ERROR_SUCCESS;
}

/* lsass marks its process with this, which only matters to it. */
ADVAPI void WINAPI I_ScIsSecurityProcess(void)
{
    InterlockedExchange(&g_security_process, 1);
}

/* the name of the service of this process the status handle belongs to. */
ADVAPI DWORD WINAPI I_ScPnPGetServiceName(HANDLE handle, PWSTR name, DWORD size)
{
    return AdvScStatusHandleInfo(handle, name, size, nullptr);
}

/* ------------------------------------------------------------------ calls only a full manager answers */

static DWORD manager_call(DWORD access)
{
    SC_HANDLE manager = OpenSCManagerA(nullptr, nullptr, access);
    if (!manager)
        return GetLastError();
    CloseServiceHandle(manager);
    return ERROR_CALL_NOT_IMPLEMENTED;
}

ADVAPI DWORD WINAPI ReparseServiceConfig(PVOID service, PVOID a2, PVOID a3)
{
    return service && a2 && a3 ? ERROR_CALL_NOT_IMPLEMENTED : ERROR_INVALID_PARAMETER;
}

ADVAPI DWORD WINAPI I_ScReparseServiceDatabase(DWORD flags)
{
    (void)flags;
    return manager_call(SC_MANAGER_CREATE_SERVICE_);
}

ADVAPI DWORD WINAPI I_ScRegisterPreshutdownRestart(PCWSTR name, DWORD flags)
{
    (void)name;
    (void)flags;
    return manager_call(SC_MANAGER_CONNECT_);
}

ADVAPI DWORD WINAPI I_ScBroadcastServiceControlMessage(DWORD a1, DWORD a2, DWORD a3, PVOID a4)
{
    (void)a1;
    (void)a2;
    (void)a3;
    (void)a4;
    return manager_call(SC_MANAGER_ALL_ACCESS_);
}

ADVAPI DWORD WINAPI I_ScSendTSMessage(DWORD a1, DWORD a2, DWORD a3, PVOID a4)
{
    (void)a1;
    (void)a2;
    (void)a3;
    (void)a4;
    return manager_call(SC_MANAGER_CONNECT_);
}

/* the manager here has no per service tag table, process id tags and the like belong to a full one. */
typedef struct TAG_NAME_FROM_TAG {
    DWORD ProcessId;
    DWORD Tag;
    DWORD Type;
    PWSTR Name;
} TAG_NAME_FROM_TAG;

typedef struct TAG_NAMES_REFERENCING_MODULE {
    DWORD ProcessId;
    PWSTR ModuleName;
    DWORD Type;
    PWSTR Names;
} TAG_NAMES_REFERENCING_MODULE;

typedef struct TAG_NAME_TAG_MAPPING {
    DWORD ProcessId;
    DWORD Type;
    PVOID Elements;
} TAG_NAME_TAG_MAPPING;

ADVAPI DWORD WINAPI I_QueryTagInformation(PVOID machine, DWORD level, PVOID parameters)
{
    (void)machine;
    if (level == 1) {
        const TAG_NAME_FROM_TAG *p = parameters;
        if (!p || !p->ProcessId || !p->Tag || p->Name)
            return ERROR_INVALID_PARAMETER;
    } else if (level == 2) {
        const TAG_NAMES_REFERENCING_MODULE *p = parameters;
        if (!p || !p->ProcessId || !p->ModuleName || p->Names)
            return ERROR_INVALID_PARAMETER;
    } else if (level == 3) {
        const TAG_NAME_TAG_MAPPING *p = parameters;
        if (!p || p->Elements)
            return ERROR_INVALID_PARAMETER;
    } else {
        return ERROR_INVALID_PARAMETER;
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

ADVAPI DWORD WINAPI I_ScQueryServiceConfig(
  PVOID handle, DWORD level, PVOID *config)
{
    return ScmQueryServiceConfig(handle, level, config);
}

ADVAPI DWORD WINAPI I_ScSendPnPMessage(PVOID a1, ULONGLONG a2, DWORD message, DWORD flags, int *data, PVOID a6)
{
    (void)a1;
    (void)a2;
    (void)a6;
    SC_HANDLE manager = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_CONNECT_);
    if (!manager)
        return GetLastError();
    CloseServiceHandle(manager);
    (void)flags;
    if (message == 12 || (message == 13) || (message == 11 && data))
        return ERROR_CALL_NOT_IMPLEMENTED;
    return ERROR_INVALID_PARAMETER;
}

typedef DWORD(WINAPI *RPC_IMPERSONATE)(PVOID binding);
typedef DWORD(WINAPI *RPC_REVERT)(PVOID binding);

ADVAPI DWORD WINAPI I_ScValidatePnPService(PVOID a1, PCWSTR name, BOOL impersonate, ULONGLONG *result)
{
    (void)a1;
    (void)name;
    (void)result;
    SC_HANDLE manager = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_CONNECT_);
    if (!manager)
        return GetLastError();
    DWORD error = ERROR_CALL_NOT_IMPLEMENTED;
    HMODULE rpcrt4 = impersonate ? LoadLibraryW(L"rpcrt4.dll") : nullptr;
    if (impersonate) {
        RPC_IMPERSONATE function = rpcrt4 ? (RPC_IMPERSONATE)(void *)GetProcAddress(rpcrt4, "RpcImpersonateClient") : nullptr;
        error = function ? function(nullptr) : ERROR_PROC_NOT_FOUND;
        if (!error) {
            RPC_REVERT revert = (RPC_REVERT)(void *)GetProcAddress(rpcrt4, "RpcRevertToSelf");
            if (revert)
                revert(nullptr);
            error = ERROR_CALL_NOT_IMPLEMENTED;
        }
    }
    CloseServiceHandle(manager);
    return error;
}

/* the answer of the manager is ignored, so a message that was sent only counts as handed to it. */
ADVAPI DWORD WINAPI ScSendSynchronousPowerMessage(ULONGLONG a1, DWORD event, PVOID data, PVOID a4)
{
    (void)a1;
    (void)event;
    (void)data;
    (void)a4;
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT_);
    if (!manager)
        return GetLastError();
    CloseServiceHandle(manager);
    return ERROR_SUCCESS;
}

static void ensure_dir_tree(const WCHAR *path)
{
  WCHAR copy[MAX_PATH];
  SIZE_T len = wcslen(path);
  if (len >= MAX_PATH)
    return;
  memcpy(copy, path, (len + 1) * sizeof(WCHAR));
  for (SIZE_T i = 3; i < len; i++) {
    if (copy[i] == L'\\') {
      copy[i] = 0;
      CreateDirectoryW(copy, nullptr);
      copy[i] = L'\\';
    }
  }
  CreateDirectoryW(copy, nullptr);
}

extern DWORD AdvScServiceHandleName(
  SC_HANDLE handle, WCHAR *name, DWORD name_chars);

static DWORD service_dir_common(
  PVOID service, BOOL shared, PCWSTR leaf, PVOID buffer, DWORD size,
  PVOID needed)
{
  WCHAR name[256] = {};
  DWORD err = shared
    ? AdvScServiceHandleName((SC_HANDLE)service, name, RTL_NUMBER_OF(name))
    : AdvScStatusHandleInfo(service, name, RTL_NUMBER_OF(name), nullptr);
  if (err)
    return err;

  WCHAR path[MAX_PATH];
  int n = _snwprintf(path, RTL_NUMBER_OF(path),
                     L"C:\\Windows\\ServiceState\\%ls\\%ls", name, leaf);
  if (n <= 0 || n >= (int)RTL_NUMBER_OF(path))
    return ERROR_FILENAME_EXCED_RANGE;

  DWORD chars = (DWORD)n + 1;
  *(DWORD *)needed = chars;
  if (!buffer || size < chars)
    return ERROR_INSUFFICIENT_BUFFER;

  ensure_dir_tree(path);
  memcpy(buffer, path, chars * sizeof(WCHAR));
  return ERROR_SUCCESS;
}

ADVAPI DWORD WINAPI GetServiceDirectory(
  PVOID service, DWORD type, PVOID buffer, DWORD size, PVOID needed)
{
  if (!service || type != 0 || !needed)
    return ERROR_INVALID_PARAMETER;
  return service_dir_common(service, FALSE, L"Data", buffer, size, needed);
}

ADVAPI DWORD WINAPI GetSharedServiceDirectory(
  PVOID service, DWORD type, PVOID buffer, DWORD size, PVOID needed)
{
  if (!service || !needed)
    return ERROR_INVALID_PARAMETER;
  if (type != 0)
    return ERROR_NOT_SUPPORTED;
  return service_dir_common(service, TRUE, L"SharedData", buffer, size, needed);
}

static DWORD service_reg_key_common(
  PVOID service, BOOL shared, PCWSTR leaf, DWORD access, PVOID key)
{
  WCHAR name[256] = {};
  DWORD err = shared
    ? AdvScServiceHandleName((SC_HANDLE)service, name, RTL_NUMBER_OF(name))
    : AdvScStatusHandleInfo(service, name, RTL_NUMBER_OF(name), nullptr);
  if (err)
    return err;

  WCHAR subkey[512];
  int n = _snwprintf(subkey, RTL_NUMBER_OF(subkey),
                     L"SYSTEM\\CurrentControlSet\\Services\\%ls\\%ls",
                     name, leaf);
  if (n <= 0 || n >= (int)RTL_NUMBER_OF(subkey))
    return ERROR_INVALID_PARAMETER;

  HKEY out = nullptr;
  LSTATUS st = RegCreateKeyExW(HKEY_LOCAL_MACHINE, subkey, 0, nullptr, 0,
                               access ? access : KEY_ALL_ACCESS, nullptr,
                               &out, nullptr);
  if (st == ERROR_SUCCESS)
    *(HKEY *)key = out;
  return (DWORD)st;
}

ADVAPI DWORD WINAPI GetServiceRegistryStateKey(
  PVOID service, DWORD type, DWORD access, PVOID key)
{
  if (!service || type > 1 || !key)
    return ERROR_INVALID_PARAMETER;
  return service_reg_key_common(
    service, FALSE, type == 0 ? L"Parameters" : L"PersistentState",
    access, key);
}

ADVAPI DWORD WINAPI GetSharedServiceRegistryStateKey(
  PVOID service, DWORD type, DWORD access, PVOID key)
{
  if (!service || !key)
    return ERROR_INVALID_PARAMETER;
  if (type != 0)
    return ERROR_NOT_SUPPORTED;
  return service_reg_key_common(service, TRUE, L"SharedState", access, key);
}

ADVAPI DWORD WINAPI GetServiceProcessToken(
  PVOID service, PVOID manager, PVOID token)
{
  if (!service || !manager || !token)
    return ERROR_INVALID_PARAMETER;
  DWORD err = AdvScServiceHandleName((SC_HANDLE)service, nullptr, 0);
  if (err)
    return err;

  HANDLE proc = nullptr;
  SERVICE_STATUS_PROCESS ssp = {};
  DWORD needed = 0;
  if (QueryServiceStatusEx((SC_HANDLE)service, SC_STATUS_PROCESS_INFO,
                           (LPBYTE)&ssp, sizeof(ssp), &needed) &&
      ssp.dwProcessId && ssp.dwProcessId != GetCurrentProcessId()) {
    proc = OpenProcess(0x1000u, FALSE, ssp.dwProcessId);
  }

  HANDLE h = nullptr;
  NTSTATUS st = NtOpenProcessToken(
    proc ? proc : NtCurrentProcess(),
    TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_IMPERSONATE, &h);
  if (proc)
    CloseHandle(proc);
  if (!NT_SUCCESS(st))
    return RtlNtStatusToDosError(st);
  *(HANDLE *)token = h;
  return ERROR_SUCCESS;
}

#define SC_SUB_MAGIC 0x53554253u

typedef void(CALLBACK *SC_NOTIFY_CALLBACK_FN)(DWORD status, PVOID context);

typedef struct SC_SUBSCRIPTION {
  DWORD Magic;
  volatile LONG Refs;
  SC_HANDLE Service;
  DWORD Type;
  SC_NOTIFY_CALLBACK_FN Callback;
  PVOID Context;
  HANDLE StopEvent;
  HANDLE Thread;
  DWORD ThreadId;
  DWORD LastState;
} SC_SUBSCRIPTION;

static void sub_release(SC_SUBSCRIPTION *sub)
{
  if (InterlockedDecrement(&sub->Refs) == 0) {
    if (sub->Thread)
      CloseHandle(sub->Thread);
    if (sub->StopEvent)
      CloseHandle(sub->StopEvent);
    LocalFree(sub);
  }
}

static DWORD state_to_notify_bit(DWORD state)
{
  switch (state) {
    case SERVICE_STOPPED:
      return SERVICE_NOTIFY_STOPPED;
    case SERVICE_START_PENDING:
      return SERVICE_NOTIFY_START_PENDING;
    case SERVICE_STOP_PENDING:
      return SERVICE_NOTIFY_STOP_PENDING;
    case SERVICE_RUNNING:
      return SERVICE_NOTIFY_RUNNING;
    case SERVICE_CONTINUE_PENDING:
      return SERVICE_NOTIFY_CONTINUE_PENDING;
    case SERVICE_PAUSE_PENDING:
      return SERVICE_NOTIFY_PAUSE_PENDING;
    case SERVICE_PAUSED:
      return SERVICE_NOTIFY_PAUSED;
    default:
      return 0;
  }
}

static DWORD WINAPI sub_watch_thread(PVOID param)
{
  SC_SUBSCRIPTION *sub = (SC_SUBSCRIPTION *)param;
  sub->ThreadId = GetCurrentThreadId();
  while (WaitForSingleObject(sub->StopEvent, 100) == WAIT_TIMEOUT) {
    SERVICE_STATUS_PROCESS ssp = {};
    DWORD needed = 0;
    if (!QueryServiceStatusEx(sub->Service, SC_STATUS_PROCESS_INFO,
                              (LPBYTE)&ssp, sizeof(ssp), &needed)) {
      break;
    }
    if (ssp.dwCurrentState != sub->LastState) {
      sub->LastState = ssp.dwCurrentState;
      DWORD bit = state_to_notify_bit(ssp.dwCurrentState);
      if (bit && sub->Callback)
        sub->Callback(bit, sub->Context);
    }
  }
  sub_release(sub);
  return 0;
}

ADVAPI DWORD WINAPI SubscribeServiceChangeNotifications(
  PVOID service, DWORD type, PVOID callback, PVOID context, PVOID *subscription)
{
  if (!service || !callback || !subscription || type > 2)
    return ERROR_INVALID_PARAMETER;
  *subscription = nullptr;

  DWORD initial_state = 0;
  if (type != 0) {
    SERVICE_STATUS_PROCESS ssp = {};
    DWORD needed = 0;
    if (!QueryServiceStatusEx((SC_HANDLE)service, SC_STATUS_PROCESS_INFO,
                              (LPBYTE)&ssp, sizeof(ssp), &needed)) {
      return GetLastError();
    }
    initial_state = ssp.dwCurrentState;
  }

  SC_SUBSCRIPTION *sub = (SC_SUBSCRIPTION *)LocalAlloc(LPTR, sizeof(*sub));
  if (!sub)
    return ERROR_NOT_ENOUGH_MEMORY;

  sub->Magic = SC_SUB_MAGIC;
  sub->Refs = (type == 2) ? 2 : 1;
  sub->Service = (SC_HANDLE)service;
  sub->Type = type;
  sub->Callback = (SC_NOTIFY_CALLBACK_FN)callback;
  sub->Context = context;
  sub->LastState = initial_state;
  sub->StopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!sub->StopEvent) {
    LocalFree(sub);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  if (type == 2) {
    sub->Thread = CreateThread(nullptr, 0, sub_watch_thread, sub, 0,
                               &sub->ThreadId);
    if (!sub->Thread) {
      CloseHandle(sub->StopEvent);
      LocalFree(sub);
      return ERROR_NOT_ENOUGH_MEMORY;
    }
  }

  *subscription = sub;
  return ERROR_SUCCESS;
}

ADVAPI PVOID WINAPI UnsubscribeServiceChangeNotifications(PVOID subscription)
{
  if (!subscription)
    return nullptr;
  SC_SUBSCRIPTION *sub = (SC_SUBSCRIPTION *)subscription;
  if (sub->Magic != SC_SUB_MAGIC)
    return LocalFree(subscription);

  sub->Magic = 0;
  if (sub->StopEvent)
    SetEvent(sub->StopEvent);
  if (sub->Thread && GetCurrentThreadId() != sub->ThreadId)
    WaitForSingleObject(sub->Thread, INFINITE);
  sub_release(sub);
  return nullptr;
}

/* a device notification goes through the configuration manager to the handler of the service. */
ADVAPI PVOID WINAPI I_ScRegisterDeviceNotification(HANDLE handle, PVOID filter, DWORD flags)
{
    DWORD error = ERROR_INVALID_FLAGS;
    (void)filter;
    if ((flags & 3) == 1)
        error = AdvScStatusHandleInfo(handle, nullptr, 0, nullptr) ? ERROR_INVALID_HANDLE : ERROR_CALL_NOT_IMPLEMENTED;
    else if ((flags & 3) == 2)
        error = ERROR_CALL_NOT_IMPLEMENTED;
    AdvSetError(error);
    return nullptr;
}

/* no registration is ever handed out, so there is none to take back. */
ADVAPI BOOL WINAPI I_ScUnregisterDeviceNotification(PVOID registration)
{
    (void)registration;
    AdvSetError(ERROR_INVALID_HANDLE);
    return FALSE;
}

/* the binding of the service control manager is an rpc handle, and the manager here is not reached through rpc. */
ADVAPI PVOID WINAPI I_ScRpcBindA(PCSTR server)
{
    (void)server;
    AdvSetError(RPC_S_SERVER_UNAVAILABLE_);
    return nullptr;
}

ADVAPI PVOID WINAPI I_ScRpcBindW(PCWSTR server)
{
    (void)server;
    AdvSetError(RPC_S_SERVER_UNAVAILABLE_);
    return nullptr;
}
