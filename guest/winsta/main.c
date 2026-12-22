#include <mime/harderror.h>
#include <mime/nt.h>
#include <mime/ntrtl.h>
#include <mime/session_token.h>
#include <mime/win32/winbase.h>

#define WINSTA DECLSPEC_EXPORT

#define ERROR_NO_TOKEN 1008L
#define ERROR_PRIVILEGE_NOT_HELD 1314L
#define ERROR_CTX_WINSTATION_NOT_FOUND 7022L

#define LOGONID_CURRENT ((ULONG)-1)
#define WINSTATION_USER_TOKEN 14u
#define WINSTATION_NAME_CHARS 32
#define WINSTATION_ACTIVE 0
#define WINSTATION_DISCONNECTED 4
#define SERVER_MAGIC 0x57534554 /* 'WSET'. */

typedef struct SERVER {
    DWORD Magic;
} SERVER;

typedef struct _SESSIONIDW {
    ULONG SessionId;
    WCHAR WinStationName[WINSTATION_NAME_CHARS + 1];
    ULONG State;
} SESSIONIDW;

typedef struct _WINSTATIONUSERTOKEN {
  HANDLE ProcessId;
  HANDLE ThreadId;
  HANDLE UserToken;
} WINSTATIONUSERTOKEN;

static_assert(sizeof(SESSIONIDW) == 76, "SESSIONIDW layout");
static_assert(sizeof(WINSTATIONUSERTOKEN) == 3 * sizeof(HANDLE),
              "WINSTATIONUSERTOKEN layout");

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    return TRUE;
}

static BOOL valid_server(HANDLE server)
{
    return server == nullptr || (server != INVALID_HANDLE_VALUE && ((SERVER *)server)->Magic == SERVER_MAGIC);
}

static ULONG console_session(void)
{
  ULONG active = WTSGetActiveConsoleSessionId();
  if (active && active != 0xFFFFFFFFu) {
    return active;
  }
  return NtCurrentPeb()->SessionId;
}

/* the console uses the active console session ID; services use session 0. */
static BOOL describe(ULONG id, PCWSTR *name, ULONG *state)
{
    if (id == 0) {
        *name = L"Services";
        *state = WINSTATION_DISCONNECTED;
        return TRUE;
    }
    ULONG console = console_session();
    if (console && id == console) {
        *name = L"Console";
        *state = WINSTATION_ACTIVE;
        return TRUE;
    }
    return FALSE;
}

WINSTA HANDLE WINAPI WinStationOpenServerW(PWSTR name)
{
    /* only this machine has sessions. */
    if (name && *name) {
        WCHAR local[MAX_COMPUTERNAME_LENGTH + 1];
        DWORD n = RTL_NUMBER_OF(local);
        if (!GetComputerNameW(local, &n) || _wcsicmp(local, name)) {
            SetLastError(ERROR_NOT_SUPPORTED);
            return nullptr;
        }
    }
    SERVER *server = LocalAlloc(LMEM_FIXED, sizeof(*server));
    if (!server)
        return nullptr;
    server->Magic = SERVER_MAGIC;
    return server;
}

WINSTA BOOLEAN WINAPI WinStationCloseServer(HANDLE server)
{
    if (!server || server == INVALID_HANDLE_VALUE || ((SERVER *)server)->Magic != SERVER_MAGIC) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    ((SERVER *)server)->Magic = 0;
    LocalFree(server);
    return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationFreeMemory(PVOID memory)
{
    if (memory)
        LocalFree(memory);
    return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationEnumerateW(HANDLE server, SESSIONIDW **sessions, ULONG *count)
{
    if (!valid_server(server) || !sessions || !count) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    ULONG ids[2] = {0, console_session()};
    ULONG n = ids[1] && ids[1] != ids[0] ? 2 : 1;
    SESSIONIDW *out = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, n * sizeof(*out));
    if (!out)
        return FALSE;
    for (ULONG i = 0; i < n; i++) {
        PCWSTR name;
        describe(ids[i], &name, &out[i].State);
        out[i].SessionId = ids[i];
        wcscpy(out[i].WinStationName, name);
    }
    *sessions = out;
    *count = n;
    return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationNameFromLogonIdW(HANDLE server, ULONG id, PWSTR name)
{
    PCWSTR text;
    ULONG state;
    if (!valid_server(server) || !name) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (!describe(id, &text, &state)) {
        SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
        return FALSE;
    }
    wcscpy(name, text);
    return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationNameFromLogonIdA(HANDLE server, ULONG id, PSTR name)
{
    WCHAR wide[WINSTATION_NAME_CHARS + 1];
    if (!name || !WinStationNameFromLogonIdW(server, id, wide))
        return FALSE;
    WideCharToMultiByte(CP_ACP, 0, wide, -1, name, WINSTATION_NAME_CHARS + 1, nullptr, nullptr);
    return TRUE;
}

WINSTA BOOLEAN WINAPI LogonIdFromWinStationNameW(HANDLE server, PCWSTR name, PULONG id)
{
    if (!valid_server(server) || !name || !id) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    ULONG ids[2] = {0, console_session()};
    for (int i = 0; i < 2; i++) {
        PCWSTR text;
        ULONG state;
        if (describe(ids[i], &text, &state) && !_wcsicmp(text, name)) {
            *id = ids[i];
            return TRUE;
        }
    }
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
}

WINSTA BOOLEAN WINAPI LogonIdFromWinStationNameA(HANDLE server, PCSTR name, PULONG id)
{
    WCHAR wide[WINSTATION_NAME_CHARS + 1];
    if (!name || !MultiByteToWideChar(CP_ACP, 0, name, -1, wide, RTL_NUMBER_OF(wide))) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return LogonIdFromWinStationNameW(server, wide, id);
}

/* no session is a remote one. */
WINSTA BOOLEAN WINAPI WinStationIsCurrentSessionRemoteable(PBOOLEAN remoteable)
{
    if (!remoteable) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *remoteable = FALSE;
    return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationIsSessionRemoteable(HANDLE server, ULONG id, PBOOLEAN remoteable)
{
    PCWSTR name;
    ULONG state;
    if (!valid_server(server) || !remoteable) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (!describe(id, &name, &state)) {
        SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
        return FALSE;
    }
    *remoteable = FALSE;
    return TRUE;
}

/* the user of the console is logged on; nobody is on the services' session. */
WINSTA BOOLEAN WINAPI WinStationGetLoggedOnCount(HANDLE server, PULONG count)
{
    if (!valid_server(server) || !count) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *count = console_session() ? 1 : 0;
    return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationVerify(HANDLE server, ULONG id)
{
    PCWSTR name;
    ULONG state;
    return valid_server(server) && describe(id, &name, &state);
}

static BOOLEAN query_user_token(ULONG id, PVOID info, ULONG length,
                                PULONG returned)
{
  if (!info || !returned || length < sizeof(WINSTATIONUSERTOKEN)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (!caller_is_tcb()) {
    SetLastError(ERROR_PRIVILEGE_NOT_HELD);
    return FALSE;
  }
  WINSTATIONUSERTOKEN *ut = (WINSTATIONUSERTOKEN *)info;
  HANDLE found = session_logon_token(id);
  if (!found) {
    SetLastError(ERROR_NO_TOKEN);
    return FALSE;
  }
  HANDLE out = found;
  ULONG_PTR target_pid = (ULONG_PTR)ut->ProcessId;
  if (target_pid && target_pid != (ULONG_PTR)GetCurrentProcessId()) {
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, nullptr, 0, nullptr, nullptr);
    CLIENT_ID cid = {(HANDLE)target_pid, nullptr};
    HANDLE target = nullptr;
    NTSTATUS status = NtOpenProcess(&target, PROCESS_DUP_HANDLE, &oa, &cid);
    if (NT_SUCCESS(status)) {
      status = NtDuplicateObject(NtCurrentProcess(), found, target, &out, 0, 0,
                                 DUPLICATE_SAME_ACCESS);
      NtClose(target);
    }
    NtClose(found);
    if (!NT_SUCCESS(status)) {
      SetLastError(RtlNtStatusToDosError(status));
      return FALSE;
    }
  }
  ut->UserToken = out;
  *returned = sizeof(WINSTATIONUSERTOKEN);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationQueryInformationW(
  HANDLE server, ULONG id, ULONG klass, PVOID info, ULONG length,
  PULONG returned)
{
  if (returned)
    *returned = 0;
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (id == LOGONID_CURRENT) {
    id = NtCurrentPeb()->SessionId;
  }
  if (klass == WINSTATION_USER_TOKEN) {
    return query_user_token(id, info, length, returned);
  }
  SetLastError(ERROR_NOT_SUPPORTED);
  return FALSE;
}

/*
 * measured on windows 11, in both widths: only capability 1 can be asked, the redirection of the session's
 * devices to a remote client, which a local session answers with 0 and a last error of 0. any other gives
 * ERROR_INVALID_PARAMETER and a zero.
 */
WINSTA BOOLEAN WINAPI WinStationGetCurrentSessionCapabilities(ULONG capability, PULONG value)
{
    *value = 0;
    if (capability != 1) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    SetLastError(ERROR_SUCCESS);
    return TRUE;
}

/* an event a program wants set when its session connects, disconnects or changes its user. */
typedef struct NOTIFICATION {
    struct NOTIFICATION *Next;
    HANDLE Event;
    ULONG Mask;
} NOTIFICATION;

static SRWLOCK g_notifications_lock = SRWLOCK_INIT;
static NOTIFICATION *g_notifications;

/*
 * the registration is kept and named by a cookie, any mask is taken, and a call without an event fails and leaves the
 * last error alone. the session of a mime machine stays connected to its console with one user, so nothing sets the
 * events.
 */
WINSTA BOOLEAN WINAPI WinStationRegisterCurrentSessionNotificationEvent(HANDLE event, ULONG mask, PULONG_PTR cookie)
{
    if (!event)
        return FALSE;
    NOTIFICATION *n = HeapAlloc(GetProcessHeap(), 0, sizeof(*n));
    if (!n) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    n->Event = event;
    n->Mask = mask;
    AcquireSRWLockExclusive(&g_notifications_lock);
    n->Next = g_notifications;
    g_notifications = n;
    ReleaseSRWLockExclusive(&g_notifications_lock);
    *cookie = (ULONG_PTR)n;
    return TRUE;
}

/* windows fails fast on a cookie it did not give, here that is an error. */
WINSTA BOOLEAN WINAPI WinStationUnRegisterNotificationEvent(ULONG_PTR cookie)
{
    NOTIFICATION *found = nullptr;
    AcquireSRWLockExclusive(&g_notifications_lock);
    for (NOTIFICATION **p = &g_notifications; *p; p = &(*p)->Next) {
        if ((ULONG_PTR)*p == cookie) {
            found = *p;
            *p = found->Next;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_notifications_lock);
    if (!found) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    HeapFree(GetProcessHeap(), 0, found);
    return TRUE;
}

typedef int(WINAPI *PFN_MESSAGEBOX_TIMEOUT_W)(
  PVOID owner, PCWSTR text, PCWSTR caption, UINT style, WORD language,
  DWORD timeout);

typedef BOOL(WINAPI *PFN_CREATE_PROCESS_AS_USER_W)(
  HANDLE token, LPCWSTR app, LPWSTR cmd, LPSECURITY_ATTRIBUTES proc_sa,
  LPSECURITY_ATTRIBUTES thread_sa, BOOL inherit, DWORD flags, LPVOID env,
  LPCWSTR dir, LPSTARTUPINFOW si, LPPROCESS_INFORMATION pi);

typedef struct SESSION_MESSAGE {
  HMODULE Self;
  HMODULE User32;
  PFN_MESSAGEBOX_TIMEOUT_W MsgBox;
  PWSTR Title;
  PWSTR Text;
  ULONG Style;
  DWORD Timeout;
} SESSION_MESSAGE;

static DWORD WINAPI send_message_thread(PVOID parameter)
{
  SESSION_MESSAGE *msg = (SESSION_MESSAGE *)parameter;
  HMODULE self = msg->Self;
  HMODULE user32 = msg->User32;
  msg->MsgBox(nullptr, msg->Text, msg->Title, msg->Style, 0, msg->Timeout);
  LocalFree(msg);
  FreeLibrary(user32);
  FreeLibraryAndExitThread(self, 0);
}

static BOOL launch_helper(
  ULONG id, STARTUPINFOW *si, PROCESS_INFORMATION *pi)
{
#ifdef _WIN64
  static const WCHAR image[] = L"C:\\Windows\\System32\\harderror.exe";
#else
  static const WCHAR image[] = L"C:\\Windows\\Sysnative\\harderror.exe";
#endif
  static const WCHAR cwd[] = L"C:\\Windows\\System32";
  DWORD flags = DETACHED_PROCESS | CREATE_BREAKAWAY_FROM_JOB;

  if (NtCurrentPeb()->SessionId != id) {
    HANDLE token = session_logon_token(id);
    if (token) {
      HMODULE mod = GetModuleHandleW(L"kernelbase.dll");
      HMODULE advapi = nullptr;
      PFN_CREATE_PROCESS_AS_USER_W create_as_user = mod
        ? (PFN_CREATE_PROCESS_AS_USER_W)GetProcAddress(
            mod, "CreateProcessAsUserW")
        : nullptr;
      if (!create_as_user) {
        advapi = LoadLibraryW(L"advapi32.dll");
        if (advapi) {
          create_as_user = (PFN_CREATE_PROCESS_AS_USER_W)GetProcAddress(
            advapi, "CreateProcessAsUserW");
        }
      }
      BOOL ok = FALSE;
      if (create_as_user) {
        ok = create_as_user(
          token, image, nullptr, nullptr, nullptr, FALSE, flags, nullptr, cwd,
          si, pi);
        if (!ok && GetLastError() == ERROR_ACCESS_DENIED) {
          ok = create_as_user(
            token, image, nullptr, nullptr, nullptr, FALSE, DETACHED_PROCESS,
            nullptr, cwd, si, pi);
        }
      }
      if (advapi) {
        FreeLibrary(advapi);
      }
      NtClose(token);
      if (ok) {
        return TRUE;
      }
    }
  }

  BOOL ok = CreateProcessW(
    image, nullptr, nullptr, nullptr, FALSE, flags, nullptr, cwd, si, pi);
  if (!ok && GetLastError() == ERROR_ACCESS_DENIED) {
    ok = CreateProcessW(
      image, nullptr, nullptr, nullptr, FALSE, DETACHED_PROCESS, nullptr, cwd,
      si, pi);
  }
  return ok;
}

static BOOL send_message_out_of_proc(
  ULONG id, PCWSTR title, ULONG title_bytes, PCWSTR text, ULONG text_bytes,
  ULONG style, DWORD timeout_ms, PULONG response, BOOLEAN do_not_wait,
  BOOL *spawned)
{
  *spawned = FALSE;
  ULONGLONG total =
    (ULONGLONG)sizeof(MIME_HARD_ERROR) + title_bytes + text_bytes;
  if (total > 0xFFFFull) {
    return FALSE;
  }

  MIME_HARD_ERROR *req = (MIME_HARD_ERROR *)LocalAlloc(LPTR, (SIZE_T)total);
  if (!req) {
    return FALSE;
  }
  req->Size = (ULONG)total;
  req->Status = (NTSTATUS)0x40000018L;
  req->Option = MIME_HARD_ERROR_OPTION_WTS;
  req->Count = 4;
  req->StringMask = 3;
  req->ProcessId = GetCurrentProcessId();
  req->ThreadId = GetCurrentThreadId();
  req->ImageName = (ULONG)sizeof(MIME_HARD_ERROR);
  req->ImageNameLength = 0;
  req->Parameters[0] = (ULONG64)sizeof(MIME_HARD_ERROR);
  req->StringLength[0] = text_bytes;
  req->Parameters[1] = (ULONG64)(sizeof(MIME_HARD_ERROR) + text_bytes);
  req->StringLength[1] = title_bytes;
  req->Parameters[2] = style;
  req->Parameters[3] = timeout_ms;
  UCHAR *payload = (UCHAR *)(req + 1);
  if (text_bytes) {
    memcpy(payload, text, text_bytes);
  }
  if (title_bytes) {
    memcpy(payload + text_bytes, title, title_bytes);
  }

  WCHAR desktop[] = L"winsta0\\default";
  STARTUPINFOW si = {};
  si.cb = sizeof(si);
  si.lpDesktop = desktop;
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = 1;
  si.cbReserved2 = (WORD)total;
  si.lpReserved2 = (LPBYTE)req;

  PROCESS_INFORMATION pi = {};
  BOOL ok = launch_helper(id, &si, &pi);
  LocalFree(req);
  if (!ok) {
    return FALSE;
  }
  *spawned = TRUE;
  CloseHandle(pi.hThread);
  if (do_not_wait) {
    CloseHandle(pi.hProcess);
    *response = 32001u;
    return TRUE;
  }
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 0;
  BOOL got = GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  if (!got || !code) {
    SetLastError(ERROR_GEN_FAILURE);
    return FALSE;
  }
  *response = code;
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationSendMessageW(
  HANDLE server, ULONG id, PCWSTR title, ULONG title_bytes, PCWSTR text,
  ULONG text_bytes, ULONG style, ULONG timeout, PULONG response,
  BOOLEAN do_not_wait)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!response || (title_bytes && !title) || (text_bytes && !text) ||
      (title_bytes & 1u) || (text_bytes & 1u) ||
      (ULONGLONG)title_bytes + text_bytes + sizeof(SESSION_MESSAGE) + 4u >
        0x7FFFFFFFull) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (timeout > (0xFFFFFFFFu - 1u) / 1000u) {
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
  }
  if (id == LOGONID_CURRENT) {
    id = NtCurrentPeb()->SessionId;
  }
  PCWSTR station_name;
  ULONG station_state;
  if (!describe(id, &station_name, &station_state) ||
      station_state != WINSTATION_ACTIVE) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }

  DWORD timeout_ms = timeout ? timeout * 1000u : 0xFFFFFFFFu;
  BOOL spawned = FALSE;
  BOOL helper_ok = send_message_out_of_proc(
    id, title, title_bytes, text, text_bytes, style, timeout_ms, response,
    do_not_wait, &spawned);
  if (spawned) {
    return helper_ok ? TRUE : FALSE;
  }

  HMODULE user32 = LoadLibraryW(L"user32.dll");
  if (!user32) {
    return FALSE;
  }
  PFN_MESSAGEBOX_TIMEOUT_W msgbox =
    (PFN_MESSAGEBOX_TIMEOUT_W)GetProcAddress(user32, "MessageBoxTimeoutW");
  if (!msgbox) {
    DWORD err = GetLastError();
    FreeLibrary(user32);
    SetLastError(err);
    return FALSE;
  }

  SIZE_T bytes =
    sizeof(SESSION_MESSAGE) + (SIZE_T)title_bytes + (SIZE_T)text_bytes + 4u;
  SESSION_MESSAGE *msg = (SESSION_MESSAGE *)LocalAlloc(LPTR, bytes);
  if (!msg) {
    DWORD err = GetLastError();
    FreeLibrary(user32);
    SetLastError(err);
    return FALSE;
  }
  msg->Title = (PWSTR)(msg + 1);
  msg->Text = msg->Title + title_bytes / sizeof(WCHAR) + 1;
  if (title_bytes) {
    memcpy(msg->Title, title, title_bytes);
  }
  if (text_bytes) {
    memcpy(msg->Text, text, text_bytes);
  }
  /* strip MB_SERVICE_NOTIFICATION | MB_DEFAULT_DESKTOP_ONLY and force topmost. */
  msg->Style = (style & ~0x00220000u) | 0x00040000u;
  msg->Timeout = timeout_ms;
  msg->User32 = user32;
  msg->MsgBox = msgbox;

  if (!do_not_wait) {
    int result =
      msgbox(nullptr, msg->Text, msg->Title, msg->Style, 0, msg->Timeout);
    DWORD err = result ? ERROR_SUCCESS : GetLastError();
    LocalFree(msg);
    FreeLibrary(user32);
    if (!result) {
      SetLastError(err);
      return FALSE;
    }
    *response = (ULONG)result;
    return TRUE;
  }

  if (!GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
        (LPCWSTR)send_message_thread, &msg->Self)) {
    DWORD err = GetLastError();
    LocalFree(msg);
    FreeLibrary(user32);
    SetLastError(err);
    return FALSE;
  }
  HANDLE thread =
    CreateThread(nullptr, 0, send_message_thread, msg, 0, nullptr);
  if (!thread) {
    DWORD err = GetLastError();
    FreeLibrary(msg->Self);
    LocalFree(msg);
    FreeLibrary(user32);
    SetLastError(err);
    return FALSE;
  }
  CloseHandle(thread);
  *response = 32001u;
  return TRUE;
}

static PWSTR ansi_to_wide_bytes(PCSTR src, ULONG bytes, ULONG *out_bytes)
{
  *out_bytes = 0;
  if (!bytes) {
    PWSTR empty = (PWSTR)LocalAlloc(LPTR, sizeof(WCHAR));
    return empty;
  }
  int chars = MultiByteToWideChar(CP_ACP, 0, src, (int)bytes, nullptr, 0);
  if (chars <= 0) {
    return nullptr;
  }
  PWSTR dst = (PWSTR)LocalAlloc(LPTR, ((SIZE_T)chars + 1u) * sizeof(WCHAR));
  if (!dst) {
    return nullptr;
  }
  int written = MultiByteToWideChar(CP_ACP, 0, src, (int)bytes, dst, chars);
  if (written <= 0) {
    DWORD err = GetLastError();
    LocalFree(dst);
    SetLastError(err);
    return nullptr;
  }
  *out_bytes = (ULONG)written * (ULONG)sizeof(WCHAR);
  return dst;
}

WINSTA BOOLEAN WINAPI WinStationSendMessageA(
  HANDLE server, ULONG id, PCSTR title, ULONG title_bytes, PCSTR text,
  ULONG text_bytes, ULONG style, ULONG timeout, PULONG response,
  BOOLEAN do_not_wait)
{
  if (!response || (title_bytes && !title) || (text_bytes && !text)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  ULONG wtitle_bytes = 0, wtext_bytes = 0;
  PWSTR wtitle = ansi_to_wide_bytes(title, title_bytes, &wtitle_bytes);
  if (!wtitle) {
    return FALSE;
  }
  PWSTR wtext = ansi_to_wide_bytes(text, text_bytes, &wtext_bytes);
  if (!wtext) {
    DWORD err = GetLastError();
    LocalFree(wtitle);
    SetLastError(err);
    return FALSE;
  }
  BOOLEAN ok = WinStationSendMessageW(
    server, id, wtitle, wtitle_bytes, wtext, wtext_bytes, style, timeout,
    response, do_not_wait);
  DWORD err = ok ? ERROR_SUCCESS : GetLastError();
  LocalFree(wtitle);
  LocalFree(wtext);
  if (!ok) {
    SetLastError(err);
  }
  return ok;
}

/* everything else the library exports needs a terminal server. */
BOOLEAN WINAPI WinStationUnsupported(void)
{
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}
