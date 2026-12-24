#include <mime/harderror.h>
#include <mime/nt.h>
#include <mime/ntrtl.h>
#include <mime/ntrtlsec.h>
#include <mime/session_token.h>
#include <mime/win32/winbase.h>

#define WINSTA DECLSPEC_EXPORT

#define ERROR_NO_TOKEN 1008L
#define ERROR_PRIVILEGE_NOT_HELD 1314L
#define ERROR_CTX_WINSTATION_NOT_FOUND 7022L
#define ERROR_CTX_WINSTATION_ALREADY_EXISTS 7023L
#define ERROR_CTX_WINSTATION_BUSY 7024L
#define ERROR_CTX_BAD_VIDEO_MODE 7025L
#define ERROR_CTX_NOT_CONSOLE 7038L
#define ERROR_CTX_SHADOW_INVALID 7049L
#define ERROR_CTX_SHADOW_DISABLED 7051L
#define ERROR_CTX_SHADOW_NOT_RUNNING 7056L
#define ERROR_CTX_LICENSE_NOT_AVAILABLE 7008L
#define ERROR_CTX_NO_OUTBUF 7002L
#define ERROR_NO_DATA 232L
#define ERROR_NOT_FOUND 1168L

#define LOGONID_CURRENT ((ULONG)-1)
#define WINSTATION_CONFIG 1u
#define WINSTATION_CLIENT 6u
#define WINSTATION_INFORMATION 8u
#define WINSTATION_USER_TOKEN 14u
#define WINSTATION_LOCKED_STATE 28u
#define WINSTATION_REMOTE_ADDRESS 29u
#define WINSTATION_NAME_CHARS 32
#define WINSTATION_ACTIVE 0
#define WINSTATION_DISCONNECTED 4
#define SERVER_MAGIC 0x57534554u
#define LICENSE_SERVER_MAGIC 0x4C535256u
#define TRANSPORT_MAGIC 0x54524E53u
#define VIRTUAL_CHAN_MAGIC 0x5643484Eu
#define BEEP_HANDLE_MAGIC 0x42454550u
#define PROCESS_QUERY_LIMITED_INFO_ 0x1000u

#define POLICY_ID_DEFAULT 1u
#define POLICY_ID_PER_DEVICE 2u
#define POLICY_ID_PER_USER 4u

#define PROP_TYPE_ULONG 1u
#define PROP_TYPE_STRING 2u
#define PROP_TYPE_BINARY 3u
#define PROP_TYPE_GUID 4u

typedef struct WINSTATIONINFORMATIONW_RAW {
  ULONG ConnectState;
  WCHAR WinStationName[33];
  ULONG LogonId;
  LARGE_INTEGER ConnectTime;
  LARGE_INTEGER DisconnectTime;
  LARGE_INTEGER LastInputTime;
  LARGE_INTEGER LogonTime;
  BYTE Status[1096];
  WCHAR Domain[18];
  WCHAR UserName[21];
  LARGE_INTEGER CurrentTime;
} WINSTATIONINFORMATIONW_RAW;

typedef struct TS_ALL_PROCESSES_INFO_RAW {
  PVOID pTsProcessInfo;
  DWORD SizeOfSid;
  PVOID pSid;
} TS_ALL_PROCESSES_INFO_RAW;

typedef struct TS_SESSION_INFO_EX_RAW {
  ULONG ExecEnvId;
  ULONG State;
  ULONG SessionId;
  PWSTR SessionName;
  PWSTR HostName;
  PWSTR UserName;
  PWSTR DomainName;
  PWSTR FarmName;
} TS_SESSION_INFO_EX_RAW;

typedef struct SESSION_HWND_NOTIFY {
  struct SESSION_HWND_NOTIFY *Next;
  HANDLE Server;
  PVOID Hwnd;
  ULONG Flags;
  ULONG SessionId;
  BOOLEAN IsConsole;
} SESSION_HWND_NOTIFY;

typedef struct _SESSIONIDA {
  ULONG SessionId;
  CHAR WinStationName[WINSTATION_NAME_CHARS + 1];
  ULONG State;
} SESSIONIDA;

typedef struct _SESSIONIDW {
  ULONG SessionId;
  WCHAR WinStationName[WINSTATION_NAME_CHARS + 1];
  ULONG State;
} SESSIONIDW;

typedef struct _SESSIONIDW_EX {
  ULONG SessionId;
  ULONG State;
  ULONG ExecEnvId;
  UCHAR IsRemote;
  UCHAR Pad[3];
  GUID SessionGuid;
  WCHAR WinStationName[WINSTATION_NAME_CHARS + 1];
  UCHAR Extra[0x3F4];
} SESSIONIDW_EX;

typedef struct _TS_ALL_SESSIONS_W {
  ULONG SessionId;
  ULONG State;
  WCHAR SessionName[32];
  ULONG Reserved;
  ULONG LogonId;
  UCHAR Rest[0x158 - 0x50];
} TS_ALL_SESSIONS_W;

typedef struct _WINSTATIONINFORMATIONA_RAW {
  ULONG ConnectState;
  CHAR WinStationName[33];
  UCHAR Pad0[3];
  ULONG LogonId;
  LARGE_INTEGER ConnectTime;
  LARGE_INTEGER DisconnectTime;
  LARGE_INTEGER LastInputTime;
  LARGE_INTEGER LogonTime;
  BYTE Status[1096];
  CHAR Domain[18];
  CHAR UserName[21];
  UCHAR Pad1[5];
  LARGE_INTEGER CurrentTime;
} WINSTATIONINFORMATIONA_RAW;

typedef struct _WINSTATIONUSERTOKEN {
  HANDLE ProcessId;
  HANDLE ThreadId;
  HANDLE UserToken;
} WINSTATIONUSERTOKEN;

typedef struct _LSPOLICY_INFO_W {
  ULONG Version;
  PWSTR PolicyName;
  PWSTR PolicyDescription;
} LSPOLICY_INFO_W;

typedef struct _LSPOLICY_INFO_A {
  ULONG Version;
  PSTR PolicyName;
  PSTR PolicyDescription;
} LSPOLICY_INFO_A;

typedef struct _LICENSING_SERVER {
  DWORD Magic;
  ULONG ActivePolicy;
  ULONG LoadedMask;
  ULONG PolicyStatus;
} LICENSING_SERVER;

typedef struct _LICENSE_ENTRY {
  struct _LICENSE_ENTRY *Next;
  ULONG Size;
  ULONG Active;
  BYTE Data[1];
} LICENSE_ENTRY;

typedef struct _INET_CONNECTOR_INFO_W {
  ULONG Size;
  ULONG Enabled;
  ULONG Flags;
  ULONG ActiveConnections;
  WCHAR ServerName[MAX_COMPUTERNAME_LENGTH + 1];
} INET_CONNECTOR_INFO_W;

typedef struct _INET_CONNECTOR_INFO_A {
  ULONG Size;
  ULONG Enabled;
  ULONG Flags;
  ULONG ActiveConnections;
  CHAR ServerName[MAX_COMPUTERNAME_LENGTH + 1];
} INET_CONNECTOR_INFO_A;

typedef struct _SESSION_INFO_BLOB {
  struct _SESSION_INFO_BLOB *Next;
  ULONG Class;
  ULONG Length;
  BYTE Data[1];
} SESSION_INFO_BLOB;

typedef struct _SESSION_STATE {
  BOOLEAN Named;
  WCHAR Name[WINSTATION_NAME_CHARS + 1];
  ULONG LastNotifType;
  ULONG LastNotifState;
  ULONG64 LastNotifTime;
  ULONG LastNotifFlags;
  ULONG LastUiType;
  ULONG LastUiResult;
  WCHAR InitialApp[260];
  WCHAR InitialDir[260];
  BOOLEAN Locked;
  BOOLEAN ShadowActive;
  SESSION_INFO_BLOB *Blobs;
} SESSION_STATE;

typedef struct _PROPERTY_VALUE_RAW {
  ULONG Type;
  union {
    ULONG ULongValue;
    PWSTR StringValue;
    struct {
      PBYTE Data;
      ULONG Size;
    } BinaryValue;
    GUID GuidValue;
  } Value;
} PROPERTY_VALUE_RAW;

typedef struct _USER_CERTS_RAW {
  ULONG HasCerts;
  ULONG Size;
  PBYTE Data;
} USER_CERTS_RAW;

typedef struct _USER_CREDS_RAW {
  ULONG Flags;
  ULONG Reserved;
  ULONG Size;
  PBYTE Data;
} USER_CREDS_RAW;

typedef struct _TS_COUNTER_RAW {
  ULONG CounterId;
  ULONG Result;
  LARGE_INTEGER Value;
} TS_COUNTER_RAW;

typedef struct _GLASS_SESSION_ENTRY {
  struct _GLASS_SESSION_ENTRY *Next;
  ULONG SessionId;
  ULONG Flags;
  WCHAR Desktop[128];
} GLASS_SESSION_ENTRY;

typedef struct _TRANSPORT_HANDLE {
  DWORD Magic;
  ULONG SessionId;
  ULONG Kind;
} TRANSPORT_HANDLE;

static_assert(sizeof(SESSIONIDA) == 0x2C, "SESSIONIDA layout");
static_assert(sizeof(SESSIONIDW) == 76, "SESSIONIDW layout");
static_assert(sizeof(SESSIONIDW_EX) == 0x458, "SESSIONIDW_EX layout");
static_assert(sizeof(TS_ALL_SESSIONS_W) == 0x158, "TS_ALL_SESSIONS_W layout");
static_assert(sizeof(WINSTATIONUSERTOKEN) == 3 * sizeof(HANDLE),
              "WINSTATIONUSERTOKEN layout");

static SRWLOCK g_hwnd_notify_lock = SRWLOCK_INIT;
static SESSION_HWND_NOTIFY *g_hwnd_notifies;
static LONG g_child_sessions_enabled;
static HANDLE g_sys_event;

static SRWLOCK g_session_lock = SRWLOCK_INIT;
static SESSION_STATE g_sessions[2];
static ULONG g_pool_count;
static BOOLEAN g_logged_on_completed;
static BOOLEAN g_services_switched;
static BOOLEAN g_autologon_set;
static WCHAR g_redirect_status[256];
static ULONG g_redirect_status_flags;
static ULONG g_redirect_last_error;
static WCHAR g_redirect_last_msg[256];
static BYTE g_nw_admin_data[256];
static ULONG g_nw_admin_len;
static GLASS_SESSION_ENTRY *g_glass_sessions;
static ULONG g_next_glass_id = 100u;
static BOOLEAN g_shutdown_started;
static ULONG g_shutdown_flags;
static HANDLE g_shutdown_event;

static SRWLOCK g_license_lock = SRWLOCK_INIT;
static ULONG g_active_policy = POLICY_ID_DEFAULT;
static ULONG g_loaded_policies =
  (1u << POLICY_ID_DEFAULT) | (1u << POLICY_ID_PER_DEVICE) |
  (1u << POLICY_ID_PER_USER);
static BOOLEAN g_has_aad_info;
static WCHAR g_aad_tenant[128];
static WCHAR g_aad_device[128];
static ULONG g_aad_flags;
static BOOLEAN g_inet_connector_enabled;
static ULONG g_inet_connector_flags;
static LICENSE_ENTRY *g_licenses;

typedef struct SERVER {
  DWORD Magic;
} SERVER;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
  return TRUE;
}

static BOOL valid_server(HANDLE server)
{
  return server == nullptr ||
         (server != INVALID_HANDLE_VALUE &&
          ((SERVER *)server)->Magic == SERVER_MAGIC);
}

static BOOL valid_license_handle(HANDLE handle)
{
  return handle == nullptr ||
         (handle != INVALID_HANDLE_VALUE &&
          ((LICENSING_SERVER *)handle)->Magic == LICENSE_SERVER_MAGIC);
}

static ULONG console_session(void)
{
  ULONG active = WTSGetActiveConsoleSessionId();
  if (active && active != 0xFFFFFFFFu) {
    return active;
  }
  return NtCurrentPeb()->SessionId;
}

static ULONG resolve_session_id(ULONG id)
{
  if (id == LOGONID_CURRENT) {
    return NtCurrentPeb()->SessionId;
  }
  return id;
}

static int session_index(ULONG id)
{
  if (id == 0) {
    return 0;
  }
  ULONG console = console_session();
  if (console && id == console) {
    return 1;
  }
  return -1;
}

static BOOL describe(ULONG id, PCWSTR *name, ULONG *state)
{
  int idx = session_index(id);
  if (idx < 0) {
    return FALSE;
  }
  AcquireSRWLockShared(&g_session_lock);
  if (g_sessions[idx].Named) {
    *name = g_sessions[idx].Name;
  }
  else {
    *name = idx == 0 ? L"Services" : L"Console";
  }
  ReleaseSRWLockShared(&g_session_lock);
  *state = idx == 0 ? WINSTATION_DISCONNECTED : WINSTATION_ACTIVE;
  return TRUE;
}

static BOOL is_local_machine_name_w(PCWSTR name)
{
  if (!name || !*name) {
    return TRUE;
  }
  WCHAR local[MAX_COMPUTERNAME_LENGTH + 1];
  DWORD n = RTL_NUMBER_OF(local);
  if (!GetComputerNameW(local, &n)) {
    return FALSE;
  }
  return _wcsicmp(local, name) == 0;
}

static PWSTR dup_local_wstr(PCWSTR src)
{
  SIZE_T len = src ? wcslen(src) : 0;
  PWSTR dst = (PWSTR)LocalAlloc(LPTR, (len + 1u) * sizeof(WCHAR));
  if (dst && src && len) {
    memcpy(dst, src, len * sizeof(WCHAR));
  }
  return dst;
}

static PSTR dup_local_astr_from_w(PCWSTR src)
{
  if (!src || !*src) {
    return (PSTR)LocalAlloc(LPTR, 1);
  }
  int bytes = WideCharToMultiByte(
    CP_ACP, 0, src, -1, nullptr, 0, nullptr, nullptr);
  if (bytes <= 0) {
    return nullptr;
  }
  PSTR dst = (PSTR)LocalAlloc(LPTR, (SIZE_T)bytes);
  if (!dst) {
    return nullptr;
  }
  if (WideCharToMultiByte(
        CP_ACP, 0, src, -1, dst, bytes, nullptr, nullptr) <= 0) {
    LocalFree(dst);
    return nullptr;
  }
  return dst;
}

static void copy_wstr_bounded(PWSTR dst, ULONG dst_chars, PCWSTR src)
{
  if (!dst || !dst_chars) {
    return;
  }
  if (!src) {
    dst[0] = 0;
    return;
  }
  ULONG i = 0;
  while (src[i] && i + 1u < dst_chars) {
    dst[i] = src[i];
    i++;
  }
  dst[i] = 0;
}

static ULONG64 current_system_time64(void)
{
  struct {
    LARGE_INTEGER BootTime;
    LARGE_INTEGER CurrentTime;
    BYTE Rest[32];
  } tod = {};
  if (NT_SUCCESS(NtQuerySystemInformation(
        SystemTimeOfDayInformation, &tod, sizeof(tod), nullptr))) {
    return (ULONG64)tod.CurrentTime.QuadPart;
  }
  return 0;
}

static HRESULT hr_from_win32(DWORD err)
{
  if (err == ERROR_SUCCESS) {
    return S_OK;
  }
  return (HRESULT)(0x80070000u | (err & 0xFFFFu));
}

static BOOLEAN query_stored_blob(
  ULONG id, ULONG klass, PVOID info, ULONG length, PULONG returned)
{
  int idx = session_index(id);
  if (idx < 0 || !returned) {
    return FALSE;
  }
  BOOLEAN found = FALSE;
  AcquireSRWLockShared(&g_session_lock);
  for (SESSION_INFO_BLOB *b = g_sessions[idx].Blobs; b; b = b->Next) {
    if (b->Class == klass) {
      *returned = b->Length;
      if (!info || length < b->Length) {
        ReleaseSRWLockShared(&g_session_lock);
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
      }
      memcpy(info, b->Data, b->Length);
      found = TRUE;
      break;
    }
  }
  ReleaseSRWLockShared(&g_session_lock);
  return found;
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

WINSTA BOOLEAN WINAPI WinStationVerify(
  ULONG session_id, PCWSTR user, PCWSTR domain, PCWSTR password, ULONG flags,
  PULONG result)
{
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  if (result) {
    *result = 0;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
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

static BOOLEAN query_station_info(
  ULONG id, PVOID info, ULONG length, PULONG returned)
{
  if (!info || !returned || length < sizeof(WINSTATIONINFORMATIONW_RAW)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  WINSTATIONINFORMATIONW_RAW *out = (WINSTATIONINFORMATIONW_RAW *)info;
  memset(out, 0, sizeof(*out));
  out->ConnectState = state;
  out->LogonId = id;
  wcscpy(out->WinStationName, name);

  DWORD comp_len = RTL_NUMBER_OF(out->Domain);
  GetComputerNameW(out->Domain, &comp_len);
  if (id != 0) {
    WCHAR env_user[64] = {};
    if (GetEnvironmentVariableW(
          L"USERNAME", env_user, RTL_NUMBER_OF(env_user))) {
      ULONG ulen = 0;
      while (env_user[ulen] && ulen + 1 < RTL_NUMBER_OF(out->UserName)) {
        out->UserName[ulen] = env_user[ulen];
        ulen++;
      }
      out->UserName[ulen] = 0;
    }
  }

  struct {
    LARGE_INTEGER BootTime;
    LARGE_INTEGER CurrentTime;
    BYTE Rest[32];
  } tod = {};
  if (NT_SUCCESS(NtQuerySystemInformation(
        SystemTimeOfDayInformation, &tod, sizeof(tod), nullptr))) {
    out->CurrentTime = tod.CurrentTime;
    if (id != 0) {
      out->LogonTime = tod.BootTime;
      out->ConnectTime = tod.BootTime;
      out->LastInputTime = tod.CurrentTime;
    }
  }

  *returned = sizeof(*out);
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
  id = resolve_session_id(id);
  if (klass == WINSTATION_USER_TOKEN) {
    return query_user_token(id, info, length, returned);
  }
  if (klass == WINSTATION_INFORMATION) {
    return query_station_info(id, info, length, returned);
  }
  if (klass == WINSTATION_LOCKED_STATE) {
    int idx = session_index(id);
    if (idx < 0) {
      SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
      return FALSE;
    }
    if (!info || !returned || length < sizeof(ULONG)) {
      SetLastError(ERROR_INVALID_PARAMETER);
      return FALSE;
    }
    AcquireSRWLockShared(&g_session_lock);
    *(PULONG)info = g_sessions[idx].Locked ? 1u : 0u;
    ReleaseSRWLockShared(&g_session_lock);
    *returned = sizeof(ULONG);
    return TRUE;
  }
  if (klass == WINSTATION_REMOTE_ADDRESS) {
    if (!info || !returned || length < 24) {
      SetLastError(ERROR_INVALID_PARAMETER);
      return FALSE;
    }
    memset(info, 0, 24);
    *returned = 24;
    return TRUE;
  }
  if (query_stored_blob(id, klass, info, length, returned)) {
    return TRUE;
  }
  if (GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
    return FALSE;
  }
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  if (klass == WINSTATION_CLIENT || klass == WINSTATION_CONFIG) {
    if (!info || !returned || !length) {
      SetLastError(ERROR_INVALID_PARAMETER);
      return FALSE;
    }
    memset(info, 0, length);
    *returned = length;
    return TRUE;
  }
  SetLastError(ERROR_NOT_FOUND);
  return FALSE;
}

WINSTA BOOLEAN WINAPI WinStationQueryInformationA(
  HANDLE server, ULONG id, ULONG klass, PVOID info, ULONG length,
  PULONG returned)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (klass == WINSTATION_INFORMATION) {
    if (!info || !returned || length < sizeof(WINSTATIONINFORMATIONA_RAW)) {
      SetLastError(ERROR_INVALID_PARAMETER);
      return FALSE;
    }
    WINSTATIONINFORMATIONW_RAW wide = {};
    ULONG wret = 0;
    if (!WinStationQueryInformationW(
          server, id, klass, &wide, sizeof(wide), &wret)) {
      return FALSE;
    }
    WINSTATIONINFORMATIONA_RAW *out = (WINSTATIONINFORMATIONA_RAW *)info;
    memset(out, 0, sizeof(*out));
    out->ConnectState = wide.ConnectState;
    out->LogonId = wide.LogonId;
    out->ConnectTime = wide.ConnectTime;
    out->DisconnectTime = wide.DisconnectTime;
    out->LastInputTime = wide.LastInputTime;
    out->LogonTime = wide.LogonTime;
    memcpy(out->Status, wide.Status, sizeof(out->Status));
    out->CurrentTime = wide.CurrentTime;
    WideCharToMultiByte(
      CP_ACP, 0, wide.WinStationName, -1, out->WinStationName,
      sizeof(out->WinStationName), nullptr, nullptr);
    WideCharToMultiByte(
      CP_ACP, 0, wide.Domain, -1, out->Domain, sizeof(out->Domain), nullptr,
      nullptr);
    WideCharToMultiByte(
      CP_ACP, 0, wide.UserName, -1, out->UserName, sizeof(out->UserName),
      nullptr, nullptr);
    *returned = sizeof(*out);
    return TRUE;
  }
  return WinStationQueryInformationW(
    server, id, klass, info, length, returned);
}

WINSTA BOOLEAN WINAPI WinStationQueryCurrentSessionInformation(
  ULONG klass, PVOID info, ULONG length, PULONG returned)
{
  return WinStationQueryInformationW(
    nullptr, LOGONID_CURRENT, klass, info, length, returned);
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

static BOOL check_hwnd_valid(PVOID hwnd)
{
  if (!hwnd) {
    return FALSE;
  }
  HMODULE u32 = GetModuleHandleW(L"user32.dll");
  if (!u32) {
    return TRUE;
  }
  typedef BOOL(WINAPI *PFN_IS_WINDOW)(PVOID);
  PFN_IS_WINDOW fn = (PFN_IS_WINDOW)(void *)GetProcAddress(u32, "IsWindow");
  return fn ? fn(hwnd) : TRUE;
}

WINSTA HANDLE WINAPI WinStationOpenServerA(PSTR name)
{
  if (!name || !*name) {
    return WinStationOpenServerW(nullptr);
  }
  WCHAR wide[MAX_COMPUTERNAME_LENGTH + 1];
  if (!MultiByteToWideChar(CP_ACP, 0, name, -1, wide, RTL_NUMBER_OF(wide))) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }
  return WinStationOpenServerW(wide);
}

WINSTA HANDLE WINAPI WinStationOpenServerExW(PWSTR name)
{
  return WinStationOpenServerW(name);
}

WINSTA HANDLE WINAPI WinStationOpenServerExA(PSTR name)
{
  return WinStationOpenServerA(name);
}

WINSTA BOOLEAN WINAPI WinStationActiveSessionExists(PBOOLEAN exists)
{
  if (!exists) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *exists = console_session() ? TRUE : FALSE;
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationEnableChildSessions(BOOLEAN enable)
{
  InterlockedExchange(&g_child_sessions_enabled, enable ? 1 : 0);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationIsChildSessionsEnabled(PBOOLEAN enabled)
{
  if (!enabled) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *enabled = InterlockedCompareExchange(&g_child_sessions_enabled, 0, 0)
               ? TRUE
               : FALSE;
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationGetChildSessionId(PULONG session_id)
{
  if (!session_id) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *session_id = 0;
  SetLastError(ERROR_NOT_FOUND);
  return FALSE;
}

WINSTA BOOLEAN WINAPI WinStationEnumerateProcesses(HANDLE server, PVOID *buffer)
{
  if (!valid_server(server) || !buffer) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *buffer = nullptr;

  ULONG size = 65536;
  for (int tries = 0; tries < 8; tries++) {
    PVOID mem = LocalAlloc(LMEM_FIXED, size);
    if (!mem) {
      SetLastError(ERROR_NOT_ENOUGH_MEMORY);
      return FALSE;
    }
    ULONG needed = 0;
    NTSTATUS st = NtQuerySystemInformation(
      SystemProcessInformation, mem, size, &needed);
    if (NT_SUCCESS(st)) {
      *buffer = mem;
      return TRUE;
    }
    LocalFree(mem);
    if (st != STATUS_INFO_LENGTH_MISMATCH) {
      SetLastError(RtlNtStatusToDosError(st));
      return FALSE;
    }
    size = needed > size ? needed + 16384 : size * 2;
  }
  SetLastError(ERROR_NOT_ENOUGH_MEMORY);
  return FALSE;
}

WINSTA BOOLEAN WINAPI WinStationGetAllProcesses(
  HANDLE server, ULONG level, PULONG count, PVOID *processes)
{
  if (!valid_server(server) || level != 0 || !count || !processes) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *count = 0;
  *processes = nullptr;

  PVOID raw = nullptr;
  if (!WinStationEnumerateProcesses(server, &raw)) {
    return FALSE;
  }

  ULONG n = 0;
  for (BYTE *p = (BYTE *)raw; ;) {
    n++;
    ULONG next = *(const ULONG *)p;
    if (!next) {
      break;
    }
    p += next;
  }

  TS_ALL_PROCESSES_INFO_RAW *arr =
    LocalAlloc(LPTR, (n ? n : 1) * sizeof(*arr));
  if (!arr) {
    LocalFree(raw);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }

  ULONG i = 0;
  for (BYTE *p = (BYTE *)raw; i < n; i++) {
    arr[i].pTsProcessInfo = p;
    ULONG next = *(const ULONG *)p;
    if (!next) {
      break;
    }
    p += next;
  }

  *count = n;
  *processes = arr;
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationFreeGAPMemory(
  ULONG level, PVOID buffer, ULONG count)
{
  if (buffer) {
    TS_ALL_PROCESSES_INFO_RAW *arr = (TS_ALL_PROCESSES_INFO_RAW *)buffer;
    if (count && arr[0].pTsProcessInfo) {
      LocalFree(arr[0].pTsProcessInfo);
    }
    LocalFree(buffer);
  }
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationGetAllSessionsEx(
  HANDLE server, ULONG level, PVOID *sessions, PULONG count)
{
  if (!valid_server(server) || level != 1 || !sessions || !count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *sessions = nullptr;
  *count = 0;

  ULONG ids[2] = {0, console_session()};
  ULONG n = ids[1] && ids[1] != ids[0] ? 2 : 1;

  WCHAR domain[64] = {};
  DWORD dlen = RTL_NUMBER_OF(domain);
  GetComputerNameW(domain, &dlen);

  WCHAR user[64] = {};
  GetEnvironmentVariableW(L"USERNAME", user, RTL_NUMBER_OF(user));

  SIZE_T extra = n * (64 + 64 + 64) * sizeof(WCHAR);
  TS_SESSION_INFO_EX_RAW *out = LocalAlloc(LPTR, n * sizeof(*out) + extra);
  if (!out) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }

  PWSTR text = (PWSTR)(out + n);
  for (ULONG i = 0; i < n; i++) {
    PCWSTR st_name = nullptr;
    ULONG st = 0;
    describe(ids[i], &st_name, &st);
    out[i].ExecEnvId = 0;
    out[i].State = st;
    out[i].SessionId = ids[i];
    out[i].SessionName = text;
    wcscpy(text, st_name);
    text += wcslen(text) + 1;
    out[i].DomainName = text;
    wcscpy(text, domain);
    text += wcslen(text) + 1;
    out[i].UserName = text;
    wcscpy(text, ids[i] ? user : L"");
    text += wcslen(text) + 1;
  }

  *sessions = out;
  *count = n;
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationFreeEXECENVDATAEX(PVOID buffer, ULONG count)
{
  if (buffer) {
    LocalFree(buffer);
  }
  return TRUE;
}

static BOOLEAN register_hwnd_notify_ex(
  HANDLE server, PVOID hwnd, ULONG flags, BOOLEAN is_console, PVOID *context)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!check_hwnd_valid(hwnd) || flags > 1) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  SESSION_HWND_NOTIFY *entry = HeapAlloc(GetProcessHeap(), 0, sizeof(*entry));
  if (!entry) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  entry->Server = server;
  entry->Hwnd = hwnd;
  entry->Flags = flags;
  entry->SessionId = flags ? LOGONID_CURRENT : NtCurrentPeb()->SessionId;
  entry->IsConsole = is_console;

  AcquireSRWLockExclusive(&g_hwnd_notify_lock);
  entry->Next = g_hwnd_notifies;
  g_hwnd_notifies = entry;
  ReleaseSRWLockExclusive(&g_hwnd_notify_lock);
  if (context) {
    *context = entry;
  }
  return TRUE;
}

static BOOLEAN unregister_hwnd_notify_ex(
  HANDLE server, PVOID hwnd_or_ctx, BOOLEAN is_console)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!hwnd_or_ctx) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  SESSION_HWND_NOTIFY *removed = nullptr;
  AcquireSRWLockExclusive(&g_hwnd_notify_lock);
  for (SESSION_HWND_NOTIFY **p = &g_hwnd_notifies; *p; p = &(*p)->Next) {
    BOOLEAN match = ((*p)->Hwnd == hwnd_or_ctx || (PVOID)(*p) == hwnd_or_ctx);
    if (match && (*p)->Server == server && (*p)->IsConsole == is_console) {
      removed = *p;
      *p = removed->Next;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_hwnd_notify_lock);

  if (removed) {
    HeapFree(GetProcessHeap(), 0, removed);
  }
  return TRUE;
}

static BOOLEAN register_hwnd_notify(HANDLE server, PVOID hwnd, ULONG flags)
{
  return register_hwnd_notify_ex(server, hwnd, flags, FALSE, nullptr);
}

static BOOLEAN unregister_hwnd_notify(HANDLE server, PVOID hwnd)
{
  return unregister_hwnd_notify_ex(server, hwnd, FALSE);
}

WINSTA BOOLEAN WINAPI WinStationRegisterSessionNotification(
  HANDLE server, PVOID hwnd, ULONG flags)
{
  return register_hwnd_notify(server, hwnd, flags);
}

WINSTA BOOLEAN WINAPI WinStationUnRegisterSessionNotification(
  HANDLE server, PVOID hwnd)
{
  return unregister_hwnd_notify(server, hwnd);
}

WINSTA BOOLEAN WINAPI WTSRegisterSessionNotificationEx(
  HANDLE server, PVOID hwnd, ULONG flags)
{
  return register_hwnd_notify(server, hwnd, flags);
}

WINSTA BOOLEAN WINAPI WTSUnRegisterSessionNotificationEx(
  HANDLE server, PVOID hwnd)
{
  return unregister_hwnd_notify(server, hwnd);
}

WINSTA BOOLEAN WINAPI WinStationTerminateProcess(
  HANDLE server, ULONG pid, ULONG exit_code)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  HANDLE proc = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
  if (!proc) {
    return FALSE;
  }
  BOOL ok = TerminateProcess(proc, exit_code);
  DWORD err = ok ? ERROR_SUCCESS : GetLastError();
  CloseHandle(proc);
  if (!ok) {
    SetLastError(err);
    return FALSE;
  }
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationConnectW(
  HANDLE server, ULONG logon_id, ULONG target_logon_id, PWSTR password,
  BOOLEAN wait)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(logon_id, &name, &state) ||
      !describe(target_logon_id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_ACCESS_DENIED);
  return FALSE;
}

WINSTA BOOLEAN WINAPI WinStationDisconnect(
  HANDLE server, ULONG logon_id, BOOLEAN wait)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (logon_id == LOGONID_CURRENT) {
    logon_id = NtCurrentPeb()->SessionId;
  }
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(logon_id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_ACCESS_DENIED);
  return FALSE;
}

WINSTA BOOLEAN WINAPI WinStationReset(
  HANDLE server, ULONG logon_id, BOOLEAN wait)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (logon_id == LOGONID_CURRENT) {
    logon_id = NtCurrentPeb()->SessionId;
  }
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(logon_id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_ACCESS_DENIED);
  return FALSE;
}

WINSTA BOOLEAN WINAPI WinStationShutdownSystem(HANDLE server, ULONG flags)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!caller_is_tcb()) {
    SetLastError(ERROR_PRIVILEGE_NOT_HELD);
    return FALSE;
  }
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationWaitSystemEvent(
  HANDLE server, ULONG mask, PULONG flags)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!flags) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *flags = 0;
  if (mask == 0 || (mask & 1u)) {
    if (g_sys_event) {
      SetEvent(g_sys_event);
    }
    return TRUE;
  }
  if (!g_sys_event) {
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (ev && InterlockedCompareExchangePointer(&g_sys_event, ev, nullptr)) {
      CloseHandle(ev);
    }
  }
  if (g_sys_event) {
    WaitForSingleObject(g_sys_event, INFINITE);
  }
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationGetDeviceId(
  HANDLE server, ULONG session_id, PVOID buffer, ULONG size)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!buffer || size < sizeof(WCHAR)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (session_id == LOGONID_CURRENT) {
    session_id = NtCurrentPeb()->SessionId;
  }
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(session_id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  *(PWSTR)buffer = 0;
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationQuerySessionVirtualIP(
  HANDLE server, ULONG session_id, ULONG family, PVOID ip)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!ip) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (session_id == LOGONID_CURRENT) {
    session_id = NtCurrentPeb()->SessionId;
  }
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(session_id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_NO_DATA);
  return FALSE;
}

WINSTA HRESULT WINAPI WinStationSetRenderHint(
  PULONG64 hint_id, PVOID hwnd, ULONG hint_type, ULONG data_size,
  const BYTE *data)
{
  BOOLEAN remoteable = FALSE;
  if (!WinStationIsSessionRemoteable(nullptr, LOGONID_CURRENT, &remoteable) ||
      !remoteable) {
    return S_OK;
  }
  if (!hint_id) {
    return E_INVALIDARG;
  }
  return S_OK;
}

WINSTA BOOLEAN WINAPI WinStationShadow(
  HANDLE server, PWSTR target_server, ULONG target_session, UCHAR hot_key,
  USHORT modifiers)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  SetLastError(ERROR_CTX_SHADOW_DISABLED);
  return FALSE;
}

WINSTA BOOLEAN WINAPI WinStationShadowStop(
  HANDLE server, ULONG session_id, BOOLEAN wait)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  SetLastError(ERROR_CTX_SHADOW_NOT_RUNNING);
  return FALSE;
}

WINSTA HANDLE WINAPI WinStationVirtualOpenEx(
  HANDLE server, ULONG session_id, PSTR virtual_name, ULONG flags)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return nullptr;
  }
  if (!virtual_name || !*virtual_name) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }
  SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
  return nullptr;
}

WINSTA HANDLE WINAPI ServerLicensingOpenW(PCWSTR server_name)
{
  if (!is_local_machine_name_w(server_name)) {
    SetLastError(ERROR_NOT_FOUND);
    return nullptr;
  }
  LICENSING_SERVER *ls = (LICENSING_SERVER *)LocalAlloc(LPTR, sizeof(*ls));
  if (!ls) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return nullptr;
  }
  AcquireSRWLockShared(&g_license_lock);
  ls->Magic = LICENSE_SERVER_MAGIC;
  ls->ActivePolicy = g_active_policy;
  ls->LoadedMask = g_loaded_policies;
  ls->PolicyStatus = ERROR_SUCCESS;
  ReleaseSRWLockShared(&g_license_lock);
  SetLastError(ERROR_SUCCESS);
  return (HANDLE)ls;
}

WINSTA HANDLE WINAPI ServerLicensingOpenA(PCSTR server_name)
{
  if (!server_name || !*server_name) {
    return ServerLicensingOpenW(nullptr);
  }
  WCHAR wide[MAX_COMPUTERNAME_LENGTH + 1];
  if (!MultiByteToWideChar(
        CP_ACP, 0, server_name, -1, wide, RTL_NUMBER_OF(wide))) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }
  return ServerLicensingOpenW(wide);
}

WINSTA VOID WINAPI ServerLicensingClose(HANDLE handle)
{
  if (!handle) {
    return;
  }
  if (handle == INVALID_HANDLE_VALUE ||
      ((LICENSING_SERVER *)handle)->Magic != LICENSE_SERVER_MAGIC) {
    SetLastError(ERROR_INVALID_HANDLE);
    return;
  }
  ((LICENSING_SERVER *)handle)->Magic = 0;
  LocalFree(handle);
}

static BOOL known_policy_id(ULONG policy_id)
{
  return policy_id == POLICY_ID_DEFAULT ||
         policy_id == POLICY_ID_PER_DEVICE ||
         policy_id == POLICY_ID_PER_USER;
}

WINSTA BOOLEAN WINAPI ServerLicensingLoadPolicy(HANDLE handle, ULONG policy_id)
{
  if (!valid_license_handle(handle)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!known_policy_id(policy_id)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_license_lock);
  g_loaded_policies |= (1u << policy_id);
  if (handle) {
    ((LICENSING_SERVER *)handle)->LoadedMask = g_loaded_policies;
  }
  ReleaseSRWLockExclusive(&g_license_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI ServerLicensingUnloadPolicy(
  HANDLE handle, ULONG policy_id)
{
  if (!valid_license_handle(handle)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!known_policy_id(policy_id)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_license_lock);
  g_loaded_policies &= ~(1u << policy_id);
  if (g_active_policy == policy_id) {
    g_active_policy = 0;
  }
  if (handle) {
    LICENSING_SERVER *ls = (LICENSING_SERVER *)handle;
    ls->LoadedMask = g_loaded_policies;
    ls->ActivePolicy = g_active_policy;
  }
  ReleaseSRWLockExclusive(&g_license_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA ULONG WINAPI ServerLicensingSetPolicy(
  HANDLE handle, ULONG policy_id, PULONG new_status)
{
  if (!valid_license_handle(handle)) {
    return ERROR_INVALID_HANDLE;
  }
  if (!new_status || !known_policy_id(policy_id)) {
    if (new_status) {
      *new_status = ERROR_INVALID_PARAMETER;
    }
    return ERROR_INVALID_PARAMETER;
  }
  AcquireSRWLockExclusive(&g_license_lock);
  g_loaded_policies |= (1u << policy_id);
  g_active_policy = policy_id;
  if (handle) {
    LICENSING_SERVER *ls = (LICENSING_SERVER *)handle;
    ls->LoadedMask = g_loaded_policies;
    ls->ActivePolicy = policy_id;
    ls->PolicyStatus = ERROR_SUCCESS;
  }
  ReleaseSRWLockExclusive(&g_license_lock);
  *new_status = ERROR_SUCCESS;
  return ERROR_SUCCESS;
}

WINSTA BOOLEAN WINAPI ServerLicensingGetPolicy(
  HANDLE handle, PULONG policy_id)
{
  if (!valid_license_handle(handle)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!policy_id) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_license_lock);
  *policy_id = g_active_policy;
  ReleaseSRWLockShared(&g_license_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

static void policy_strings_w(
  ULONG policy_id, PCWSTR *name, PCWSTR *desc)
{
  switch (policy_id) {
    case POLICY_ID_PER_DEVICE:
      *name = L"Per Device";
      *desc = L"Remote Desktop Services Per Device licensing policy";
      break;
    case POLICY_ID_PER_USER:
      *name = L"Per User";
      *desc = L"Remote Desktop Services Per User licensing policy";
      break;
    default:
      *name = L"Default";
      *desc = L"Windows local desktop session licensing policy";
      break;
  }
}

WINSTA BOOLEAN WINAPI ServerLicensingGetPolicyInformationW(
  HANDLE handle, ULONG policy_id, PULONG version, PVOID *policy_info)
{
  if (!valid_license_handle(handle)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!version || !policy_info || !known_policy_id(policy_id)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *policy_info = nullptr;
  if (*version > 1u || *version == 0) {
    *version = 1u;
  }
  PCWSTR pname = nullptr;
  PCWSTR pdesc = nullptr;
  policy_strings_w(policy_id, &pname, &pdesc);
  LSPOLICY_INFO_W *info = (LSPOLICY_INFO_W *)LocalAlloc(LPTR, sizeof(*info));
  if (!info) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  info->Version = 1u;
  info->PolicyName = dup_local_wstr(pname);
  info->PolicyDescription = dup_local_wstr(pdesc);
  if (!info->PolicyName || !info->PolicyDescription) {
    if (info->PolicyName) {
      LocalFree(info->PolicyName);
    }
    if (info->PolicyDescription) {
      LocalFree(info->PolicyDescription);
    }
    LocalFree(info);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  *policy_info = info;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI ServerLicensingGetPolicyInformationA(
  HANDLE handle, ULONG policy_id, PULONG version, PVOID *policy_info)
{
  if (!valid_license_handle(handle)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!version || !policy_info || !known_policy_id(policy_id)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *policy_info = nullptr;
  if (*version > 1u || *version == 0) {
    *version = 1u;
  }
  PCWSTR pname = nullptr;
  PCWSTR pdesc = nullptr;
  policy_strings_w(policy_id, &pname, &pdesc);
  LSPOLICY_INFO_A *info = (LSPOLICY_INFO_A *)LocalAlloc(LPTR, sizeof(*info));
  if (!info) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  info->Version = 1u;
  info->PolicyName = dup_local_astr_from_w(pname);
  info->PolicyDescription = dup_local_astr_from_w(pdesc);
  if (!info->PolicyName || !info->PolicyDescription) {
    if (info->PolicyName) {
      LocalFree(info->PolicyName);
    }
    if (info->PolicyDescription) {
      LocalFree(info->PolicyDescription);
    }
    LocalFree(info);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  *policy_info = info;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA VOID WINAPI ServerLicensingFreePolicyInformation(PVOID *policy_info)
{
  if (!policy_info || !*policy_info) {
    return;
  }
  LSPOLICY_INFO_W *info = (LSPOLICY_INFO_W *)(*policy_info);
  if (info->Version == 1u) {
    if (info->PolicyName) {
      LocalFree(info->PolicyName);
    }
    if (info->PolicyDescription) {
      LocalFree(info->PolicyDescription);
    }
    LocalFree(info);
    *policy_info = nullptr;
  }
}

WINSTA BOOLEAN WINAPI ServerLicensingGetAvailablePolicyIds(
  HANDLE handle, PULONG *policy_ids, PULONG count)
{
  if (!valid_license_handle(handle)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!policy_ids || !count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *policy_ids = nullptr;
  *count = 0;

  ULONG ids[3] = {POLICY_ID_DEFAULT, POLICY_ID_PER_DEVICE, POLICY_ID_PER_USER};
  ULONG n = 0;
  ULONG out_ids[3];
  AcquireSRWLockShared(&g_license_lock);
  for (ULONG i = 0; i < 3; i++) {
    if (g_loaded_policies & (1u << ids[i])) {
      out_ids[n++] = ids[i];
    }
  }
  ReleaseSRWLockShared(&g_license_lock);

  PULONG arr = (PULONG)LocalAlloc(LPTR, (n ? n : 1u) * sizeof(ULONG));
  if (!arr) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  if (n) {
    memcpy(arr, out_ids, n * sizeof(ULONG));
  }
  *policy_ids = arr;
  *count = n;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI ServerLicensingDeactivateCurrentPolicy(HANDLE handle)
{
  if (!valid_license_handle(handle)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_license_lock);
  g_active_policy = 0;
  if (handle) {
    ((LICENSING_SERVER *)handle)->ActivePolicy = 0;
  }
  ReleaseSRWLockExclusive(&g_license_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA HRESULT WINAPI ServerLicensingGetAadInfo(
  HANDLE handle, PWSTR *tenant, PWSTR *device, PULONG flags)
{
  if (tenant) {
    *tenant = nullptr;
  }
  if (device) {
    *device = nullptr;
  }
  if (flags) {
    *flags = 0;
  }
  if (!valid_license_handle(handle)) {
    return hr_from_win32(ERROR_INVALID_HANDLE);
  }
  AcquireSRWLockShared(&g_license_lock);
  if (!g_has_aad_info) {
    ReleaseSRWLockShared(&g_license_lock);
    return hr_from_win32(ERROR_NOT_FOUND);
  }
  PWSTR t = tenant ? dup_local_wstr(g_aad_tenant) : nullptr;
  PWSTR d = device ? dup_local_wstr(g_aad_device) : nullptr;
  ULONG f = g_aad_flags;
  ReleaseSRWLockShared(&g_license_lock);
  if ((tenant && !t) || (device && !d)) {
    if (t) {
      LocalFree(t);
    }
    if (d) {
      LocalFree(d);
    }
    return E_OUTOFMEMORY;
  }
  if (tenant) {
    *tenant = t;
  }
  if (device) {
    *device = d;
  }
  if (flags) {
    *flags = f;
  }
  return S_OK;
}

WINSTA HRESULT WINAPI ServerLicensingSetAadInfo(
  HANDLE handle, PCWSTR tenant, PCWSTR device, ULONG flags)
{
  if (!valid_license_handle(handle)) {
    return hr_from_win32(ERROR_INVALID_HANDLE);
  }
  if (!tenant && !device) {
    return E_INVALIDARG;
  }
  AcquireSRWLockExclusive(&g_license_lock);
  copy_wstr_bounded(g_aad_tenant, RTL_NUMBER_OF(g_aad_tenant), tenant);
  copy_wstr_bounded(g_aad_device, RTL_NUMBER_OF(g_aad_device), device);
  g_aad_flags = flags;
  g_has_aad_info = TRUE;
  ReleaseSRWLockExclusive(&g_license_lock);
  return S_OK;
}

WINSTA BOOLEAN WINAPI ServerGetInternetConnectorStatus(
  HANDLE server, PBOOLEAN enabled, PULONG flags)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!enabled) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_license_lock);
  *enabled = g_inet_connector_enabled;
  if (flags) {
    *flags = g_inet_connector_flags;
  }
  ReleaseSRWLockShared(&g_license_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI ServerSetInternetConnectorStatus(
  HANDLE server, BOOLEAN enabled, ULONG flags)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_license_lock);
  g_inet_connector_enabled = enabled ? TRUE : FALSE;
  g_inet_connector_flags = flags;
  ReleaseSRWLockExclusive(&g_license_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI ServerQueryInetConnectorInformationW(
  HANDLE server, PVOID info, ULONG length, PULONG returned)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!returned) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *returned = sizeof(INET_CONNECTOR_INFO_W);
  if (!info || length < sizeof(INET_CONNECTOR_INFO_W)) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  INET_CONNECTOR_INFO_W *out = (INET_CONNECTOR_INFO_W *)info;
  memset(out, 0, sizeof(*out));
  out->Size = sizeof(*out);
  AcquireSRWLockShared(&g_license_lock);
  out->Enabled = g_inet_connector_enabled ? 1u : 0u;
  out->Flags = g_inet_connector_flags;
  ReleaseSRWLockShared(&g_license_lock);
  DWORD n = RTL_NUMBER_OF(out->ServerName);
  GetComputerNameW(out->ServerName, &n);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI ServerQueryInetConnectorInformationA(
  HANDLE server, PVOID info, ULONG length, PULONG returned)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!returned) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *returned = sizeof(INET_CONNECTOR_INFO_A);
  if (!info || length < sizeof(INET_CONNECTOR_INFO_A)) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  INET_CONNECTOR_INFO_W wide = {};
  ULONG wret = 0;
  if (!ServerQueryInetConnectorInformationW(
        server, &wide, sizeof(wide), &wret)) {
    return FALSE;
  }
  INET_CONNECTOR_INFO_A *out = (INET_CONNECTOR_INFO_A *)info;
  memset(out, 0, sizeof(*out));
  out->Size = sizeof(*out);
  out->Enabled = wide.Enabled;
  out->Flags = wide.Flags;
  out->ActiveConnections = wide.ActiveConnections;
  WideCharToMultiByte(
    CP_ACP, 0, wide.ServerName, -1, out->ServerName, sizeof(out->ServerName),
    nullptr, nullptr);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}


WINSTA BOOLEAN WINAPI WinStationEnumerateA(
  HANDLE server, PVOID *sessions, PULONG count)
{
  if (!valid_server(server) || !sessions || !count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *sessions = nullptr;
  *count = 0;

  SESSIONIDW *wide = nullptr;
  ULONG n = 0;
  if (!WinStationEnumerateW(server, &wide, &n)) {
    return FALSE;
  }
  SESSIONIDA *out = (SESSIONIDA *)LocalAlloc(LPTR, (n ? n : 1u) * sizeof(*out));
  if (!out) {
    LocalFree(wide);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  for (ULONG i = 0; i < n; i++) {
    out[i].SessionId = wide[i].SessionId;
    out[i].State = wide[i].State;
    WideCharToMultiByte(
      CP_ACP, 0, wide[i].WinStationName, -1, out[i].WinStationName,
      sizeof(out[i].WinStationName), nullptr, nullptr);
  }
  LocalFree(wide);
  *sessions = out;
  *count = n;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationEnumerateExW(
  HANDLE server, PVOID *sessions, PULONG count)
{
  if (!valid_server(server) || !sessions || !count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *sessions = nullptr;
  *count = 0;

  ULONG ids[2] = {0, console_session()};
  ULONG n = ids[1] && ids[1] != ids[0] ? 2u : 1u;
  SESSIONIDW_EX *out = (SESSIONIDW_EX *)LocalAlloc(LPTR, n * sizeof(*out));
  if (!out) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  for (ULONG i = 0; i < n; i++) {
    PCWSTR name = nullptr;
    ULONG state = 0;
    describe(ids[i], &name, &state);
    out[i].SessionId = ids[i];
    out[i].State = state;
    out[i].ExecEnvId = 0;
    out[i].IsRemote = 0;
    copy_wstr_bounded(
      out[i].WinStationName, RTL_NUMBER_OF(out[i].WinStationName), name);
  }
  *sessions = out;
  *count = n;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationEnumerate_IndexedW(
  HANDLE server, PULONG entries, PVOID sessions, PULONG size, PULONG index)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!entries || !size || !index) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  ULONG ids[2] = {0, console_session()};
  ULONG total = ids[1] && ids[1] != ids[0] ? 2u : 1u;
  ULONG start = *index;
  if (start >= total) {
    *entries = 0;
    *size = 0;
    SetLastError(ERROR_NO_MORE_ITEMS);
    return FALSE;
  }
  ULONG rem = total - start;
  ULONG max_fit = sessions ? (*size / (ULONG)sizeof(SESSIONIDW)) : 0;
  if (!sessions || max_fit == 0) {
    *entries = 0;
    *size = rem * (ULONG)sizeof(SESSIONIDW);
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  ULONG copy_n = rem < max_fit ? rem : max_fit;
  SESSIONIDW *out = (SESSIONIDW *)sessions;
  for (ULONG i = 0; i < copy_n; i++) {
    PCWSTR name = nullptr;
    ULONG state = 0;
    describe(ids[start + i], &name, &state);
    memset(&out[i], 0, sizeof(out[i]));
    out[i].SessionId = ids[start + i];
    out[i].State = state;
    copy_wstr_bounded(
      out[i].WinStationName, RTL_NUMBER_OF(out[i].WinStationName), name);
  }
  *entries = copy_n;
  *size = copy_n * (ULONG)sizeof(SESSIONIDW);
  *index = start + copy_n;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationEnumerate_IndexedA(
  HANDLE server, PULONG entries, PVOID sessions, PULONG size, PULONG index)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!entries || !size || !index) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  ULONG ids[2] = {0, console_session()};
  ULONG total = ids[1] && ids[1] != ids[0] ? 2u : 1u;
  ULONG start = *index;
  if (start >= total) {
    *entries = 0;
    *size = 0;
    SetLastError(ERROR_NO_MORE_ITEMS);
    return FALSE;
  }
  ULONG rem = total - start;
  ULONG max_fit = sessions ? (*size / (ULONG)sizeof(SESSIONIDA)) : 0;
  if (!sessions || max_fit == 0) {
    *entries = 0;
    *size = rem * (ULONG)sizeof(SESSIONIDA);
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  ULONG copy_n = rem < max_fit ? rem : max_fit;
  SESSIONIDA *out = (SESSIONIDA *)sessions;
  for (ULONG i = 0; i < copy_n; i++) {
    PCWSTR name = nullptr;
    ULONG state = 0;
    describe(ids[start + i], &name, &state);
    memset(&out[i], 0, sizeof(out[i]));
    out[i].SessionId = ids[start + i];
    out[i].State = state;
    WideCharToMultiByte(
      CP_ACP, 0, name, -1, out[i].WinStationName,
      sizeof(out[i].WinStationName), nullptr, nullptr);
  }
  *entries = copy_n;
  *size = copy_n * (ULONG)sizeof(SESSIONIDA);
  *index = start + copy_n;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationEnumerateContainerSessions(
  PVOID *sessions, PULONG count)
{
  if (!sessions || !count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *sessions = nullptr;
  *count = 0;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationGetAllSessionsW(
  HANDLE server, ULONG level, PVOID *sessions, PULONG count)
{
  if (!valid_server(server) || level != 0 || !sessions || !count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *sessions = nullptr;
  *count = 0;

  ULONG ids[2] = {0, console_session()};
  ULONG n = ids[1] && ids[1] != ids[0] ? 2u : 1u;
  TS_ALL_SESSIONS_W *out =
    (TS_ALL_SESSIONS_W *)LocalAlloc(LPTR, n * sizeof(*out));
  if (!out) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  for (ULONG i = 0; i < n; i++) {
    PCWSTR name = nullptr;
    ULONG state = 0;
    describe(ids[i], &name, &state);
    out[i].SessionId = ids[i];
    out[i].State = state;
    out[i].LogonId = ids[i];
    copy_wstr_bounded(
      out[i].SessionName, RTL_NUMBER_OF(out[i].SessionName), name);
  }
  *sessions = out;
  *count = n;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

static BOOL get_token_user_sid(
  HANDLE token, PBYTE buf, ULONG buf_len, PSID *sid)
{
  ULONG needed = 0;
  if (!NT_SUCCESS(NtQueryInformationToken(
        token, TOKEN_USER_CLASS, buf, buf_len, &needed))) {
    return FALSE;
  }
  struct {
    PSID Sid;
    ULONG Attributes;
  } *tu = (void *)buf;
  if (!tu->Sid || !RtlValidSid(tu->Sid)) {
    return FALSE;
  }
  *sid = tu->Sid;
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationGetAllUserSessions(
  HANDLE server, PSID user_sid, PVOID *sessions, PULONG count)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!user_sid || !RtlValidSid(user_sid) || !sessions || !count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *sessions = nullptr;
  *count = 0;

  ULONG cid = console_session();
  if (!cid) {
    SetLastError(ERROR_SUCCESS);
    return TRUE;
  }

  HANDLE tok = session_logon_token(cid);
  if (!tok) {
    NTSTATUS st = NtOpenProcessToken(NtCurrentProcess(), TOKEN_QUERY_, &tok);
    if (!NT_SUCCESS(st)) {
      SetLastError(ERROR_SUCCESS);
      return TRUE;
    }
  }
  BYTE raw[128] = {};
  PSID tok_sid = nullptr;
  BOOL match =
    get_token_user_sid(tok, raw, sizeof(raw), &tok_sid) &&
    RtlEqualSid(tok_sid, user_sid);
  NtClose(tok);

  if (!match) {
    SetLastError(ERROR_SUCCESS);
    return TRUE;
  }

  PULONG ids = (PULONG)LocalAlloc(LPTR, sizeof(ULONG));
  if (!ids) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  ids[0] = cid;
  *sessions = ids;
  *count = 1u;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationGetSessionIds(
  HANDLE server, PULONG session_ids, PULONG count)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!session_ids || !count || *count == 0) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  ULONG cap = *count;
  memset(session_ids, 0, cap * sizeof(ULONG));
  ULONG ids[2] = {0, console_session()};
  ULONG total = ids[1] && ids[1] != ids[0] ? 2u : 1u;
  ULONG copy_n = total < cap ? total : cap;
  for (ULONG i = 0; i < copy_n; i++) {
    session_ids[i] = ids[i];
  }
  *count = copy_n;
  if (cap < total) {
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationGetParentSessionId(
  ULONG session_id, PULONG parent_id)
{
  if (!parent_id) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *parent_id = 0;
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_NOT_FOUND);
  return FALSE;
}

WINSTA BOOLEAN WINAPI WinStationGetCurrentSessionTerminalName(PWSTR name)
{
  if (!name) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  ULONG id = NtCurrentPeb()->SessionId;
  PCWSTR text = nullptr;
  ULONG state = 0;
  if (!describe(id, &text, &state)) {
    text = L"Console";
  }
  copy_wstr_bounded(name, WINSTATION_NAME_CHARS + 1u, text);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationGetInitialApplication(
  ULONG session_id, PWSTR app, ULONG app_chars, PWSTR dir, ULONG dir_chars)
{
  ULONG id = resolve_session_id(session_id);
  int idx = session_index(id);
  if (idx < 0) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  if ((app_chars && !app) || (dir_chars && !dir)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_session_lock);
  if (app && app_chars) {
    copy_wstr_bounded(app, app_chars, g_sessions[idx].InitialApp);
  }
  if (dir && dir_chars) {
    copy_wstr_bounded(dir, dir_chars, g_sessions[idx].InitialDir);
  }
  ReleaseSRWLockShared(&g_session_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationGetLanAdapterNameW(
  HANDLE server, ULONG lana_id, ULONG protocol, ULONG length,
  PWSTR *adapter_name, PULONG returned)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!adapter_name || !returned) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *adapter_name = nullptr;
  *returned = 0;
  PCWSTR label = lana_id == 0
    ? L"All network adapters configured with this protocol"
    : L"Local Area Connection";
  PWSTR copy = dup_local_wstr(label);
  if (!copy) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  *adapter_name = copy;
  *returned = (ULONG)((wcslen(copy) + 1u) * sizeof(WCHAR));
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationGetLanAdapterNameA(
  HANDLE server, ULONG lana_id, ULONG protocol, ULONG length,
  PSTR *adapter_name, PULONG returned)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!adapter_name || !returned) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *adapter_name = nullptr;
  *returned = 0;
  PWSTR wide = nullptr;
  ULONG wlen = 0;
  if (!WinStationGetLanAdapterNameW(
        server, lana_id, protocol, length, &wide, &wlen)) {
    return FALSE;
  }
  PSTR ansi = dup_local_astr_from_w(wide);
  LocalFree(wide);
  if (!ansi) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  *adapter_name = ansi;
  *returned = (ULONG)(strlen(ansi) + 1u);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationGetProcessSid(
  HANDLE server, ULONG pid, FILETIME start_time, PBYTE sid_buf,
  PULONG sid_size)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!sid_size) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  OBJECT_ATTRIBUTES oa;
  InitializeObjectAttributes(&oa, nullptr, 0, nullptr, nullptr);
  CLIENT_ID cid = {(HANDLE)(ULONG_PTR)pid, nullptr};
  HANDLE proc = nullptr;
  NTSTATUS st = NtOpenProcess(&proc, PROCESS_QUERY_LIMITED_INFO_, &oa, &cid);
  if (!NT_SUCCESS(st)) {
    SetLastError(RtlNtStatusToDosError(st));
    return FALSE;
  }
  HANDLE tok = nullptr;
  st = NtOpenProcessToken(proc, TOKEN_QUERY_, &tok);
  NtClose(proc);
  if (!NT_SUCCESS(st)) {
    SetLastError(RtlNtStatusToDosError(st));
    return FALSE;
  }

  BYTE raw[128] = {};
  PSID sid = nullptr;
  BOOL ok = get_token_user_sid(tok, raw, sizeof(raw), &sid);
  NtClose(tok);
  if (!ok) {
    SetLastError(ERROR_NO_TOKEN);
    return FALSE;
  }

  ULONG len = RtlLengthSid(sid);
  if (!sid_buf || *sid_size < len) {
    *sid_size = len;
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  memcpy(sid_buf, sid, len);
  *sid_size = len;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationGetMachinePolicy(HANDLE server, PVOID policy)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!policy) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  memset(policy, 0, sizeof(ULONG));
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationGetSpecialSessionFlags(
  ULONG session_id, PULONG flags)
{
  if (!flags) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *flags = 0;
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  AcquireSRWLockShared(&g_session_lock);
  if (id == 0 && g_services_switched) {
    *flags = 1u;
  }
  ReleaseSRWLockShared(&g_session_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationGetTermSrvCountersValue(
  HANDLE server, ULONG count, PVOID counters)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (count && !counters) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  ULONG active = console_session() ? 1u : 0u;
  ULONG total = active ? 2u : 1u;
  TS_COUNTER_RAW *arr = (TS_COUNTER_RAW *)counters;
  for (ULONG i = 0; i < count; i++) {
    arr[i].Result = ERROR_SUCCESS;
    switch (arr[i].CounterId) {
      case 1u:
        arr[i].Value.QuadPart = (LONGLONG)total;
        break;
      case 2u:
        arr[i].Value.QuadPart = (LONGLONG)active;
        break;
      case 3u:
        arr[i].Value.QuadPart = (LONGLONG)(total - active);
        break;
      case 4u:
        AcquireSRWLockShared(&g_session_lock);
        arr[i].Value.QuadPart = (LONGLONG)g_pool_count;
        ReleaseSRWLockShared(&g_session_lock);
        break;
      default:
        arr[i].Value.QuadPart = 0;
        break;
    }
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA HRESULT WINAPI WinStationGetUserProfile(
  HANDLE server, PWSTR *user_name, PWSTR *domain_name, PWSTR *profile_path)
{
  if (user_name) {
    *user_name = nullptr;
  }
  if (domain_name) {
    *domain_name = nullptr;
  }
  if (profile_path) {
    *profile_path = nullptr;
  }
  if (!valid_server(server)) {
    return hr_from_win32(ERROR_INVALID_HANDLE);
  }
  if (!user_name || !domain_name || !profile_path) {
    return E_INVALIDARG;
  }
  WCHAR user[128] = {};
  WCHAR domain[128] = {};
  WCHAR profile[260] = {};
  GetEnvironmentVariableW(L"USERNAME", user, RTL_NUMBER_OF(user));
  if (!GetEnvironmentVariableW(L"USERDOMAIN", domain, RTL_NUMBER_OF(domain))) {
    DWORD n = RTL_NUMBER_OF(domain);
    GetComputerNameW(domain, &n);
  }
  GetEnvironmentVariableW(L"USERPROFILE", profile, RTL_NUMBER_OF(profile));

  PWSTR u = dup_local_wstr(user);
  PWSTR d = dup_local_wstr(domain);
  PWSTR p = dup_local_wstr(profile);
  if (!u || !d || !p) {
    if (u) {
      LocalFree(u);
    }
    if (d) {
      LocalFree(d);
    }
    if (p) {
      LocalFree(p);
    }
    return E_OUTOFMEMORY;
  }
  *user_name = u;
  *domain_name = d;
  *profile_path = p;
  return S_OK;
}

WINSTA ULONG WINAPI WinStationGetUserCredentials(PVOID *credentials)
{
  if (!credentials) {
    return ERROR_INVALID_PARAMETER;
  }
  *credentials = nullptr;
  return ERROR_NOT_FOUND;
}

WINSTA BOOLEAN WINAPI WinStationGetUserCertificates(PVOID *certificates)
{
  if (!certificates) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *certificates = nullptr;
  SetLastError(ERROR_NOT_FOUND);
  return FALSE;
}

WINSTA BOOLEAN WINAPI WinStationFreeUserCertificates(PVOID certificates)
{
  if (certificates) {
    USER_CERTS_RAW *c = (USER_CERTS_RAW *)certificates;
    if (c->Data) {
      LocalFree(c->Data);
    }
    LocalFree(c);
  }
  return TRUE;
}

WINSTA ULONG WINAPI WinStationFreeUserCredentials(PVOID credentials)
{
  if (!credentials) {
    return ERROR_INVALID_PARAMETER;
  }
  USER_CREDS_RAW *c = (USER_CREDS_RAW *)credentials;
  if (c->Data) {
    volatile BYTE *p = (volatile BYTE *)c->Data;
    for (ULONG i = 0; i < c->Size; i++) {
      p[i] = 0;
    }
    LocalFree(c->Data);
  }
  LocalFree(c);
  return ERROR_SUCCESS;
}

WINSTA BOOLEAN WINAPI WinStationFreeUserSessionInfo(PVOID info, ULONG count)
{
  if (!info) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  LocalFree(info);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationFreePropertyValue(PVOID prop_value)
{
  if (!prop_value) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  PROPERTY_VALUE_RAW *pv = (PROPERTY_VALUE_RAW *)prop_value;
  if (pv->Type == PROP_TYPE_STRING && pv->Value.StringValue) {
    LocalFree(pv->Value.StringValue);
  }
  else if (pv->Type == PROP_TYPE_BINARY && pv->Value.BinaryValue.Data) {
    LocalFree(pv->Value.BinaryValue.Data);
  }
  LocalFree(pv);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationGetConnectionProperty(
  ULONG session_id, const GUID *prop_id, PVOID *prop_value)
{
  if (!prop_id || !prop_value) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *prop_value = nullptr;
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_NOT_FOUND);
  return FALSE;
}

WINSTA BOOLEAN WINAPI WinStationGetCurrentSessionConnectionProperty(
  const GUID *prop_id, PVOID *prop_value)
{
  return WinStationGetConnectionProperty(LOGONID_CURRENT, prop_id, prop_value);
}

WINSTA HRESULT WINAPI WinStationGetRedirectAuthInfo(
  ULONG session_id, PVOID auth_type, PVOID data, PULONG data_len, PVOID extra,
  PULONG flags)
{
  if (data_len) {
    *data_len = 0;
  }
  if (flags) {
    *flags = 0;
  }
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    return hr_from_win32(ERROR_CTX_WINSTATION_NOT_FOUND);
  }
  AcquireSRWLockShared(&g_session_lock);
  ULONG err = g_redirect_last_error;
  ULONG st_flags = g_redirect_status_flags;
  ReleaseSRWLockShared(&g_session_lock);
  if (flags) {
    *flags = st_flags;
  }
  return hr_from_win32(err ? err : ERROR_NOT_FOUND);
}

WINSTA HRESULT WINAPI WinStationGetRestrictedLogonInfo(
  ULONG session_id, PVOID *info)
{
  if (!info) {
    return E_INVALIDARG;
  }
  *info = nullptr;
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    return hr_from_win32(ERROR_CTX_WINSTATION_NOT_FOUND);
  }
  return hr_from_win32(ERROR_NOT_FOUND);
}

WINSTA BOOLEAN WINAPI WinStationQueryAllowConcurrentConnections(void)
{
  SetLastError(ERROR_SUCCESS);
  return FALSE;
}

WINSTA BOOLEAN WINAPI WinStationQueryEnforcementCore(
  HANDLE server, const GUID *policy_guid, ULONG info_class, PVOID buffer,
  ULONG buffer_size, PULONG returned)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!buffer || !returned) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (info_class != 0 && info_class != 1u) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (buffer_size < sizeof(ULONG)) {
    *returned = sizeof(ULONG);
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  *(PULONG)buffer = 1u;
  *returned = sizeof(ULONG);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationQueryLicense(
  HANDLE server, PVOID license, ULONG length)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!license || !length) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_license_lock);
  LICENSE_ENTRY *e = g_licenses;
  if (!e) {
    ReleaseSRWLockShared(&g_license_lock);
    memset(license, 0, length);
    SetLastError(ERROR_SUCCESS);
    return TRUE;
  }
  ULONG copy_n = e->Size < length ? e->Size : length;
  memcpy(license, e->Data, copy_n);
  if (copy_n < length) {
    memset((BYTE *)license + copy_n, 0, length - copy_n);
  }
  ReleaseSRWLockShared(&g_license_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationQueryLogonCredentialsW(PVOID credentials)
{
  if (!credentials) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_session_lock);
  BOOLEAN has_auto = g_autologon_set;
  ReleaseSRWLockShared(&g_session_lock);
  if (!has_auto) {
    SetLastError(ERROR_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_NO_DATA);
  return FALSE;
}

WINSTA BOOLEAN WINAPI WinStationQueryUpdateRequired(
  HANDLE server, PBOOLEAN required)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!required) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *required = FALSE;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA HRESULT WINAPI WinStationIsBoundToCacheTerminal(PBOOLEAN bound)
{
  if (!bound) {
    return E_INVALIDARG;
  }
  *bound = FALSE;
  return S_OK;
}

WINSTA BOOLEAN WINAPI WinStationIsHelpAssistantSession(
  HANDLE server, ULONG session_id)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_SUCCESS);
  return FALSE;
}

WINSTA ULONG WINAPI WinStationIsSessionPermitted(void)
{
  return ERROR_SUCCESS;
}


WINSTA BOOLEAN WINAPI WinStationConnectA(
  HANDLE server, ULONG logon_id, ULONG target_logon_id, PSTR password,
  BOOLEAN wait)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  WCHAR wpass[256] = {};
  PWSTR wp = nullptr;
  if (password) {
    if (!MultiByteToWideChar(
          CP_ACP, 0, password, -1, wpass, RTL_NUMBER_OF(wpass))) {
      SetLastError(ERROR_INVALID_PARAMETER);
      return FALSE;
    }
    wp = wpass;
  }
  return WinStationConnectW(server, logon_id, target_logon_id, wp, wait);
}

WINSTA BOOLEAN WINAPI WinStationConnectAndLockDesktop(
  HANDLE server, ULONG session_id)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  ULONG id = resolve_session_id(session_id);
  int idx = session_index(id);
  if (idx < 0) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_session_lock);
  g_sessions[idx].Locked = TRUE;
  ReleaseSRWLockExclusive(&g_session_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationConnectCallback(
  HANDLE server, ULONG logon_id, ULONG target_id, PVOID callback,
  PVOID context)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(resolve_session_id(logon_id), &name, &state) ||
      !describe(resolve_session_id(target_id), &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_ACCESS_DENIED);
  return FALSE;
}

WINSTA BOOLEAN WINAPI WinStationConnectEx(HANDLE server, PVOID connect_info)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!connect_info) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  SetLastError(ERROR_ACCESS_DENIED);
  return FALSE;
}

WINSTA BOOLEAN WINAPI WinStationAutoReconnect(ULONG session_id)
{
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  if (state != WINSTATION_ACTIVE) {
    SetLastError(ERROR_CTX_WINSTATION_BUSY);
    return FALSE;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA LONG WINAPI WinStationBroadcastSystemMessage(
  HANDLE server, BOOLEAN send_all, ULONG session_id, ULONG timeout,
  ULONG flags, PULONG recipients, ULONG msg, WPARAM wparam, LPARAM lparam,
  PLONG response)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return 0;
  }
  if (!send_all) {
    ULONG id = resolve_session_id(session_id);
    PCWSTR name = nullptr;
    ULONG state = 0;
    if (!describe(id, &name, &state)) {
      SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
      return 0;
    }
  }
  LONG res = 1;
  HMODULE u32 = GetModuleHandleW(L"user32.dll");
  if (u32) {
    typedef LONG(WINAPI *PFN_BSMW)(DWORD, LPDWORD, UINT, WPARAM, LPARAM);
    PFN_BSMW fn =
      (PFN_BSMW)(void *)GetProcAddress(u32, "BroadcastSystemMessageW");
    if (fn) {
      DWORD rec = recipients ? *recipients : 0x00000008u;
      res = fn(flags, &rec, msg, wparam, lparam);
      if (recipients) {
        *recipients = rec;
      }
    }
  }
  if (response) {
    *response = res;
  }
  return res;
}

WINSTA BOOLEAN WINAPI WinStationCheckAccess(
  HANDLE server, ULONG session_id, ULONG desired_access)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationCheckLoopBack(
  HANDLE server, ULONG session_id, PCWSTR target_name, PBOOLEAN loopback)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!loopback) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  *loopback = is_local_machine_name_w(target_name) ? TRUE : FALSE;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA HRESULT WINAPI WinStationConsumeCacheSession(void)
{
  return hr_from_win32(ERROR_NOT_FOUND);
}

static HRESULT create_session_transport(
  ULONG session_id, ULONG kind, PHANDLE transport)
{
  if (!transport) {
    return E_INVALIDARG;
  }
  *transport = nullptr;
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    return hr_from_win32(ERROR_CTX_WINSTATION_NOT_FOUND);
  }
  if (kind == 2u &&
      !InterlockedCompareExchange(&g_child_sessions_enabled, 0, 0)) {
    return hr_from_win32(ERROR_ACCESS_DENIED);
  }
  HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!ev) {
    return hr_from_win32(GetLastError());
  }
  *transport = ev;
  return S_OK;
}

WINSTA HRESULT WINAPI WinStationCreateAgentSessionTransport(
  ULONG session_id, PHANDLE transport)
{
  return create_session_transport(session_id, 1u, transport);
}

WINSTA HRESULT WINAPI WinStationCreateChildSessionTransport(
  ULONG session_id, PHANDLE transport)
{
  return create_session_transport(session_id, 2u, transport);
}

WINSTA BOOLEAN WINAPI WinStationEnumerateLicenses(
  HANDLE server, PVOID *licenses, PULONG count)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!licenses || !count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *licenses = nullptr;
  *count = 0;

  AcquireSRWLockShared(&g_license_lock);
  ULONG n = 0;
  SIZE_T total = 0;
  for (LICENSE_ENTRY *e = g_licenses; e; e = e->Next) {
    n++;
    total += e->Size;
  }
  if (n == 0) {
    ReleaseSRWLockShared(&g_license_lock);
    SetLastError(ERROR_SUCCESS);
    return TRUE;
  }
  BYTE *buf = (BYTE *)LocalAlloc(LPTR, total ? total : 1u);
  if (!buf) {
    ReleaseSRWLockShared(&g_license_lock);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  SIZE_T off = 0;
  for (LICENSE_ENTRY *e = g_licenses; e; e = e->Next) {
    memcpy(buf + off, e->Data, e->Size);
    off += e->Size;
  }
  ReleaseSRWLockShared(&g_license_lock);
  *licenses = buf;
  *count = n;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationGenerateLicense(
  HANDLE server, PVOID request, PVOID license, PULONG size)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!request || !size) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (!license || *size < 16u) {
    *size = 16u;
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  memset(license, 0, 16u);
  *(PULONG)license = 1u;
  *size = 16u;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationInstallLicense(
  HANDLE server, PVOID license, ULONG size)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!license || !size || size > 65536u) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  LICENSE_ENTRY *e =
    (LICENSE_ENTRY *)HeapAlloc(GetProcessHeap(), 0, sizeof(*e) + size);
  if (!e) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  e->Size = size;
  e->Active = 0;
  memcpy(e->Data, license, size);

  AcquireSRWLockExclusive(&g_license_lock);
  e->Next = g_licenses;
  g_licenses = e;
  ReleaseSRWLockExclusive(&g_license_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationRemoveLicense(
  HANDLE server, PVOID license, ULONG size)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!license || !size) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  LICENSE_ENTRY *removed = nullptr;
  AcquireSRWLockExclusive(&g_license_lock);
  for (LICENSE_ENTRY **p = &g_licenses; *p; p = &(*p)->Next) {
    if ((*p)->Size == size && memcmp((*p)->Data, license, size) == 0) {
      removed = *p;
      *p = removed->Next;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_license_lock);
  if (!removed) {
    SetLastError(ERROR_NOT_FOUND);
    return FALSE;
  }
  HeapFree(GetProcessHeap(), 0, removed);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationActivateLicense(
  HANDLE server, PVOID license, ULONG size, PULONG status)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!license || !size) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  BOOLEAN found = FALSE;
  AcquireSRWLockExclusive(&g_license_lock);
  for (LICENSE_ENTRY *e = g_licenses; e; e = e->Next) {
    if (e->Size == size && memcmp(e->Data, license, size) == 0) {
      e->Active = 1u;
      found = TRUE;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_license_lock);
  if (status) {
    *status = found ? ERROR_SUCCESS : ERROR_NOT_FOUND;
  }
  if (!found) {
    SetLastError(ERROR_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA HRESULT WINAPI WinStationNegotiateSession(
  HANDLE server, ULONG session_id, ULONG flags, PVOID in_buf, ULONG in_len,
  PVOID out_buf)
{
  if (!valid_server(server)) {
    return hr_from_win32(ERROR_INVALID_HANDLE);
  }
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    return hr_from_win32(ERROR_CTX_WINSTATION_NOT_FOUND);
  }
  if (in_len && !in_buf) {
    return E_INVALIDARG;
  }
  return S_OK;
}

WINSTA BOOLEAN WINAPI WinStationNtsdDebug(
  HANDLE server, ULONG session_id, ULONG pid, ULONG debug_port, PVOID context)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  if (!caller_is_tcb()) {
    SetLastError(ERROR_PRIVILEGE_NOT_HELD);
    return FALSE;
  }
  SetLastError(ERROR_ACCESS_DENIED);
  return FALSE;
}

WINSTA BOOLEAN WINAPI WinStationPreCreateGlassReplacementSessionEx(
  PCWSTR desktop, ULONG flags, PULONG session_id, PHANDLE token)
{
  if (!session_id) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *session_id = 0;
  if (token) {
    *token = nullptr;
  }
  GLASS_SESSION_ENTRY *e =
    (GLASS_SESSION_ENTRY *)HeapAlloc(GetProcessHeap(), 0, sizeof(*e));
  if (!e) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_session_lock);
  e->SessionId = g_next_glass_id++;
  e->Flags = flags;
  copy_wstr_bounded(
    e->Desktop, RTL_NUMBER_OF(e->Desktop),
    desktop && *desktop ? desktop : L"WinSta0\\Default");
  e->Next = g_glass_sessions;
  g_glass_sessions = e;
  ReleaseSRWLockExclusive(&g_session_lock);
  *session_id = e->SessionId;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationPreCreateGlassReplacementSession(
  PCWSTR desktop, PULONG session_id, PHANDLE token)
{
  return WinStationPreCreateGlassReplacementSessionEx(
    desktop, 0, session_id, token);
}

WINSTA BOOLEAN WINAPI WinStationTerminateGlassReplacementSession(
  ULONG session_id)
{
  GLASS_SESSION_ENTRY *removed = nullptr;
  AcquireSRWLockExclusive(&g_session_lock);
  for (GLASS_SESSION_ENTRY **p = &g_glass_sessions; *p; p = &(*p)->Next) {
    if ((*p)->SessionId == session_id) {
      removed = *p;
      *p = removed->Next;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_session_lock);
  if (!removed) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  HeapFree(GetProcessHeap(), 0, removed);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationRcmShadow2(
  HANDLE server, ULONG session_id, ULONG target_session, ULONG level,
  ULONG permission, PVOID result)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(resolve_session_id(session_id), &name, &state) ||
      !describe(resolve_session_id(target_session), &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_CTX_SHADOW_DISABLED);
  return FALSE;
}

WINSTA BOOLEAN WINAPI WinStationShadowAccessCheck(
  ULONG session_id, ULONG access_mask)
{
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_CTX_SHADOW_DISABLED);
  return FALSE;
}

WINSTA BOOLEAN WINAPI WinStationShadowStop2(void)
{
  ULONG id = NtCurrentPeb()->SessionId;
  int idx = session_index(id);
  if (idx < 0) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_session_lock);
  BOOLEAN was_active = g_sessions[idx].ShadowActive;
  g_sessions[idx].ShadowActive = FALSE;
  ReleaseSRWLockExclusive(&g_session_lock);
  if (!was_active) {
    SetLastError(ERROR_CTX_SHADOW_NOT_RUNNING);
    return FALSE;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA HRESULT WINAPI WinStationRedirectErrorMessage(
  ULONG error_code, PCWSTR message)
{
  AcquireSRWLockExclusive(&g_session_lock);
  g_redirect_last_error = error_code;
  copy_wstr_bounded(
    g_redirect_last_msg, RTL_NUMBER_OF(g_redirect_last_msg), message);
  ReleaseSRWLockExclusive(&g_session_lock);
  return S_OK;
}

WINSTA HRESULT WINAPI WinStationRedirectLogonBeginPainting(void)
{
  return S_OK;
}

WINSTA HRESULT WINAPI WinStationRedirectLogonError(
  NTSTATUS status, NTSTATUS substatus, PCWSTR caption, PCWSTR message,
  ULONG type, PULONG response)
{
  AcquireSRWLockExclusive(&g_session_lock);
  g_redirect_last_error = RtlNtStatusToDosError(status);
  copy_wstr_bounded(
    g_redirect_last_msg, RTL_NUMBER_OF(g_redirect_last_msg), message);
  ReleaseSRWLockExclusive(&g_session_lock);
  if (response) {
    *response = 1u;
  }
  return S_OK;
}

WINSTA HRESULT WINAPI WinStationRedirectLogonMessage(
  PCWSTR caption, PCWSTR message, ULONG type, PULONG response)
{
  AcquireSRWLockExclusive(&g_session_lock);
  copy_wstr_bounded(
    g_redirect_last_msg, RTL_NUMBER_OF(g_redirect_last_msg), message);
  ReleaseSRWLockExclusive(&g_session_lock);
  if (response) {
    *response = 1u;
  }
  return S_OK;
}

WINSTA HRESULT WINAPI WinStationRedirectLogonStatus(
  PCWSTR status_text, ULONG flags)
{
  AcquireSRWLockExclusive(&g_session_lock);
  copy_wstr_bounded(
    g_redirect_status, RTL_NUMBER_OF(g_redirect_status), status_text);
  g_redirect_status_flags = flags;
  ReleaseSRWLockExclusive(&g_session_lock);
  return S_OK;
}

WINSTA BOOLEAN WINAPI WinStationRedirectShellExecute(
  ULONG session_id, PCWSTR command, ULONG flags)
{
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  if (!command || !*command) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  SetLastError(ERROR_ACCESS_DENIED);
  return FALSE;
}

WINSTA BOOLEAN WINAPI WinStationRegisterConsoleNotification(
  HANDLE server, PVOID hwnd, ULONG flags)
{
  return register_hwnd_notify_ex(server, hwnd, flags, TRUE, nullptr);
}

WINSTA BOOLEAN WINAPI WinStationRegisterConsoleNotificationEx(
  HANDLE server, PVOID hwnd, ULONG flags, PVOID *context)
{
  return register_hwnd_notify_ex(server, hwnd, flags, TRUE, context);
}

WINSTA BOOLEAN WINAPI WinStationRegisterConsoleNotificationEx2(
  HANDLE server, PVOID hwnd, ULONG flags, PVOID *context)
{
  return register_hwnd_notify_ex(server, hwnd, flags, TRUE, context);
}

WINSTA BOOLEAN WINAPI WinStationFreeConsoleNotification(
  HANDLE server, PVOID hwnd_or_ctx)
{
  return unregister_hwnd_notify_ex(server, hwnd_or_ctx, TRUE);
}

WINSTA BOOLEAN WINAPI WinStationUnRegisterConsoleNotification(
  HANDLE server, PVOID hwnd)
{
  return unregister_hwnd_notify_ex(server, hwnd, TRUE);
}

WINSTA BOOLEAN WINAPI WinStationRegisterNotificationEvent(
  HANDLE server, HANDLE event, ULONG mask, PULONG_PTR cookie)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!cookie) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  return WinStationRegisterCurrentSessionNotificationEvent(
    event, mask, cookie);
}

WINSTA BOOLEAN WINAPI WinStationRegisterSessionNotificationEx(
  HANDLE server, PVOID hwnd, ULONG flags, PVOID *context)
{
  return register_hwnd_notify_ex(server, hwnd, flags, FALSE, context);
}

WINSTA BOOLEAN WINAPI WinStationFreeSessionNotification(
  HANDLE server, PVOID hwnd_or_ctx)
{
  return unregister_hwnd_notify_ex(server, hwnd_or_ctx, FALSE);
}

WINSTA BOOLEAN WINAPI WinStationRenameW(
  HANDLE server, PCWSTR old_name, PCWSTR new_name)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!old_name || !*old_name || !new_name || !*new_name) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (wcslen(new_name) > WINSTATION_NAME_CHARS) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  ULONG id = 0;
  if (!LogonIdFromWinStationNameW(server, old_name, &id)) {
    return FALSE;
  }
  ULONG existing = 0;
  if (LogonIdFromWinStationNameW(server, new_name, &existing) &&
      existing != id) {
    SetLastError(ERROR_CTX_WINSTATION_ALREADY_EXISTS);
    return FALSE;
  }
  int idx = session_index(id);
  if (idx < 0) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_session_lock);
  copy_wstr_bounded(
    g_sessions[idx].Name, RTL_NUMBER_OF(g_sessions[idx].Name), new_name);
  g_sessions[idx].Named = TRUE;
  ReleaseSRWLockExclusive(&g_session_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationRenameA(
  HANDLE server, PCSTR old_name, PCSTR new_name)
{
  if (!old_name || !new_name) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WCHAR wold[WINSTATION_NAME_CHARS + 1];
  WCHAR wnew[WINSTATION_NAME_CHARS + 1];
  if (!MultiByteToWideChar(
        CP_ACP, 0, old_name, -1, wold, RTL_NUMBER_OF(wold)) ||
      !MultiByteToWideChar(
        CP_ACP, 0, new_name, -1, wnew, RTL_NUMBER_OF(wnew))) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  return WinStationRenameW(server, wold, wnew);
}

WINSTA BOOLEAN WINAPI WinStationReportLoggedOnCompleted(void)
{
  AcquireSRWLockExclusive(&g_session_lock);
  g_logged_on_completed = TRUE;
  ReleaseSRWLockExclusive(&g_session_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA HRESULT WINAPI WinStationReportUIResult(
  ULONG session_id, ULONG ui_type, ULONG result)
{
  ULONG id = resolve_session_id(session_id);
  int idx = session_index(id);
  if (idx < 0) {
    return hr_from_win32(ERROR_CTX_WINSTATION_NOT_FOUND);
  }
  AcquireSRWLockExclusive(&g_session_lock);
  g_sessions[idx].LastUiType = ui_type;
  g_sessions[idx].LastUiResult = result;
  ReleaseSRWLockExclusive(&g_session_lock);
  return S_OK;
}

WINSTA BOOLEAN WINAPI WinStationRevertFromServicesSession(void)
{
  AcquireSRWLockExclusive(&g_session_lock);
  g_services_switched = FALSE;
  ReleaseSRWLockExclusive(&g_session_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationSwitchToServicesSession(void)
{
  AcquireSRWLockExclusive(&g_session_lock);
  g_services_switched = TRUE;
  ReleaseSRWLockExclusive(&g_session_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

static BOOL allowed_window_msg(ULONG msg)
{
  return msg == 0x001Au || msg == 0x001Bu || msg == 0x0100u ||
         msg == 0x0101u || msg == 0x0218u || msg == 0x0219u ||
         msg == 0x0319u;
}

WINSTA BOOLEAN WINAPI WinStationSendWindowMessage(
  HANDLE server, ULONG session_id, ULONG flags, PVOID hwnd, ULONG msg,
  WPARAM wparam, LPARAM lparam, PLONG response)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  if (!allowed_window_msg(msg)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  LONG res = 0;
  HMODULE u32 = GetModuleHandleW(L"user32.dll");
  if (u32 && hwnd) {
    typedef LRESULT(WINAPI *PFN_SEND_MSG_W)(PVOID, UINT, WPARAM, LPARAM);
    PFN_SEND_MSG_W fn =
      (PFN_SEND_MSG_W)(void *)GetProcAddress(u32, "SendMessageW");
    if (fn) {
      res = (LONG)fn(hwnd, msg, wparam, lparam);
    }
  }
  if (response) {
    *response = res;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationServerPing(HANDLE server)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationSetAutologonPassword(
  PCWSTR password, ULONG length)
{
  if (length && !password) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_session_lock);
  g_autologon_set = (password && length) ? TRUE : FALSE;
  ReleaseSRWLockExclusive(&g_session_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationSetInformationW(
  HANDLE server, ULONG id, ULONG klass, PVOID info, ULONG length)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!info || !length || length > 65536u) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  id = resolve_session_id(id);
  int idx = session_index(id);
  if (idx < 0) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  if (klass == WINSTATION_LOCKED_STATE && length >= sizeof(ULONG)) {
    AcquireSRWLockExclusive(&g_session_lock);
    g_sessions[idx].Locked = (*(PULONG)info) ? TRUE : FALSE;
    ReleaseSRWLockExclusive(&g_session_lock);
    SetLastError(ERROR_SUCCESS);
    return TRUE;
  }
  SESSION_INFO_BLOB *blob =
    (SESSION_INFO_BLOB *)HeapAlloc(GetProcessHeap(), 0, sizeof(*blob) + length);
  if (!blob) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  blob->Class = klass;
  blob->Length = length;
  memcpy(blob->Data, info, length);

  SESSION_INFO_BLOB *old = nullptr;
  AcquireSRWLockExclusive(&g_session_lock);
  for (SESSION_INFO_BLOB **p = &g_sessions[idx].Blobs; *p; p = &(*p)->Next) {
    if ((*p)->Class == klass) {
      old = *p;
      *p = old->Next;
      break;
    }
  }
  blob->Next = g_sessions[idx].Blobs;
  g_sessions[idx].Blobs = blob;
  ReleaseSRWLockExclusive(&g_session_lock);
  if (old) {
    HeapFree(GetProcessHeap(), 0, old);
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationSetInformationA(
  HANDLE server, ULONG id, ULONG klass, PVOID info, ULONG length)
{
  return WinStationSetInformationW(server, id, klass, info, length);
}

WINSTA BOOLEAN WINAPI WinStationSetLastWinlogonNotification(
  ULONG session_id, ULONG notif_type, ULONG state)
{
  ULONG id = resolve_session_id(session_id);
  int idx = session_index(id);
  if (idx < 0) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  ULONG64 now = current_system_time64();
  AcquireSRWLockExclusive(&g_session_lock);
  g_sessions[idx].LastNotifType = notif_type;
  g_sessions[idx].LastNotifState = state;
  g_sessions[idx].LastNotifTime = now;
  ReleaseSRWLockExclusive(&g_session_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationGetLastWinlogonNotification(
  ULONG session_id, PULONG notif_type, PULONG state, PULONG64 timestamp,
  PULONG flags)
{
  ULONG id = resolve_session_id(session_id);
  int idx = session_index(id);
  if (idx < 0) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  AcquireSRWLockShared(&g_session_lock);
  if (notif_type) {
    *notif_type = g_sessions[idx].LastNotifType;
  }
  if (state) {
    *state = g_sessions[idx].LastNotifState;
  }
  if (timestamp) {
    *timestamp = g_sessions[idx].LastNotifTime;
  }
  if (flags) {
    *flags = g_sessions[idx].LastNotifFlags;
  }
  ReleaseSRWLockShared(&g_session_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI WinStationSetPoolCount(
  HANDLE server, ULONG pool_id, ULONG count)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_session_lock);
  g_pool_count = count;
  ReleaseSRWLockExclusive(&g_session_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA HRESULT WINAPI WinStationSystemShutdownStarted(ULONG flags)
{
  AcquireSRWLockExclusive(&g_session_lock);
  g_shutdown_started = TRUE;
  g_shutdown_flags = flags;
  HANDLE ev = g_shutdown_event;
  ReleaseSRWLockExclusive(&g_session_lock);
  if (ev) {
    SetEvent(ev);
  }
  return S_OK;
}

WINSTA ULONG WINAPI WinStationSystemShutdownWait(
  HANDLE server, ULONG timeout_ms)
{
  if (!valid_server(server)) {
    return ERROR_INVALID_HANDLE;
  }
  AcquireSRWLockExclusive(&g_session_lock);
  if (g_shutdown_started) {
    ULONG flags = g_shutdown_flags;
    ReleaseSRWLockExclusive(&g_session_lock);
    return (flags & 0x80000000u) ? ERROR_ACCESS_DENIED : ERROR_SUCCESS;
  }
  if (!g_shutdown_event) {
    g_shutdown_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  }
  HANDLE ev = g_shutdown_event;
  ReleaseSRWLockExclusive(&g_session_lock);
  if (!ev) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }
  DWORD wait = WaitForSingleObject(ev, timeout_ms);
  return wait == WAIT_OBJECT_0 ? ERROR_SUCCESS : ERROR_TIMEOUT;
}

WINSTA ULONG WINAPI WinStationUserLoginAccessCheck(
  HANDLE token, ULONG session_id, PBOOLEAN allowed, PULONG reason)
{
  if (allowed) {
    *allowed = FALSE;
  }
  if (reason) {
    *reason = 0;
  }
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    return ERROR_CTX_WINSTATION_NOT_FOUND;
  }
  if (allowed) {
    *allowed = TRUE;
  }
  return ERROR_SUCCESS;
}

WINSTA HANDLE WINAPI WinStationVirtualOpen(
  HANDLE server, ULONG session_id, PSTR virtual_name)
{
  return WinStationVirtualOpenEx(server, session_id, virtual_name, 0);
}


WINSTA BOOLEAN WINAPI RemoteAssistancePrepareSystemRestore(HANDLE server)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI _NWLogonQueryAdmin(
  HANDLE server, PVOID buffer, PULONG size)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!size) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_session_lock);
  ULONG len = g_nw_admin_len;
  if (!len) {
    ReleaseSRWLockShared(&g_session_lock);
    *size = 0;
    SetLastError(ERROR_NOT_FOUND);
    return FALSE;
  }
  if (!buffer || *size < len) {
    ReleaseSRWLockShared(&g_session_lock);
    *size = len;
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  memcpy(buffer, g_nw_admin_data, len);
  *size = len;
  ReleaseSRWLockShared(&g_session_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI _NWLogonSetAdmin(
  HANDLE server, PVOID buffer, ULONG size)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if ((size && !buffer) || size > sizeof(g_nw_admin_data)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_session_lock);
  if (size) {
    memcpy(g_nw_admin_data, buffer, size);
  }
  g_nw_admin_len = size;
  ReleaseSRWLockExclusive(&g_session_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI _WinStationAnnoyancePopup(
  HANDLE server, ULONG session_id)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA HANDLE WINAPI _WinStationBeepOpen(
  HANDLE server, ULONG session_id, PHANDLE beep_handle)
{
  if (beep_handle) {
    *beep_handle = nullptr;
  }
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return nullptr;
  }
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return nullptr;
  }
  HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!ev) {
    return nullptr;
  }
  if (beep_handle) {
    *beep_handle = ev;
  }
  SetLastError(ERROR_SUCCESS);
  return ev;
}

WINSTA BOOLEAN WINAPI _WinStationBreakPoint(
  HANDLE server, ULONG session_id, ULONG flags)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  if (!caller_is_tcb()) {
    SetLastError(ERROR_PRIVILEGE_NOT_HELD);
    return FALSE;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI _WinStationCallback(
  HANDLE server, ULONG session_id, PCWSTR phone_number)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  if (!phone_number) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  SetLastError(ERROR_CTX_NOT_CONSOLE);
  return FALSE;
}

WINSTA BOOLEAN WINAPI _WinStationCheckForApplicationName(
  HANDLE server, ULONG session_id, PCWSTR app, PVOID p4, PVOID p5, PVOID p6,
  PVOID p7, PVOID p8, PVOID p9, PVOID p10, PVOID p11, PVOID p12)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  ULONG id = resolve_session_id(session_id);
  int idx = session_index(id);
  if (idx < 0) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  if (!app || !*app) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_session_lock);
  BOOLEAN match =
    g_sessions[idx].InitialApp[0] != 0 &&
    _wcsicmp(g_sessions[idx].InitialApp, app) == 0;
  ReleaseSRWLockShared(&g_session_lock);
  SetLastError(match ? ERROR_SUCCESS : ERROR_NOT_FOUND);
  return match;
}

WINSTA BOOLEAN WINAPI _WinStationFUSCanRemoteUserDisconnect(
  ULONG target_session, ULONG caller_session, PBOOLEAN can_disconnect)
{
  if (!can_disconnect) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *can_disconnect = FALSE;
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(resolve_session_id(target_session), &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI _WinStationGetApplicationInfo(
  HANDLE server, ULONG session_id, PVOID info, PULONG length)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!length) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  ULONG id = resolve_session_id(session_id);
  int idx = session_index(id);
  if (idx < 0) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  AcquireSRWLockShared(&g_session_lock);
  ULONG bytes =
    (ULONG)((wcslen(g_sessions[idx].InitialApp) + 1u) * sizeof(WCHAR));
  if (!info || *length < bytes) {
    ReleaseSRWLockShared(&g_session_lock);
    *length = bytes;
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  memcpy(info, g_sessions[idx].InitialApp, bytes);
  *length = bytes;
  ReleaseSRWLockShared(&g_session_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI _WinStationNotifyDisconnectPipe(void)
{
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI _WinStationNotifyLogoff(void)
{
  AcquireSRWLockExclusive(&g_session_lock);
  g_logged_on_completed = FALSE;
  ReleaseSRWLockExclusive(&g_session_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI _WinStationNotifyLogon(
  BOOLEAN success, HANDLE token, PCWSTR domain, PCWSTR user, PCWSTR password,
  ULONG flags, PVOID profile, ULONG profile_len)
{
  AcquireSRWLockExclusive(&g_session_lock);
  g_logged_on_completed = success ? TRUE : FALSE;
  ReleaseSRWLockExclusive(&g_session_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI _WinStationNotifyNewSession(
  HANDLE server, ULONG session_id)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI _WinStationOpenSessionDirectory(
  HANDLE server, PWSTR name)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (name && !*name) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI _WinStationReInitializeSecurity(HANDLE server)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI _WinStationReadRegistry(ULONG flags)
{
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI _WinStationSessionInitialized(void)
{
  AcquireSRWLockShared(&g_session_lock);
  BOOLEAN done = g_logged_on_completed;
  ReleaseSRWLockShared(&g_session_lock);
  SetLastError(ERROR_SUCCESS);
  return done || console_session() != 0;
}

WINSTA BOOLEAN WINAPI _WinStationShadowTarget(
  HANDLE server, ULONG session_id, PVOID p3, PVOID p4, PVOID p5, PVOID p6,
  PVOID p7, PVOID p8, PVOID p9, PVOID p10)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_CTX_SHADOW_DISABLED);
  return FALSE;
}

WINSTA ULONG WINAPI _WinStationShadowTarget2(
  HANDLE server, ULONG session_id, PVOID p3, PVOID p4, PVOID p5, PVOID p6,
  PVOID p7, PVOID p8, PVOID p9, PVOID p10, PVOID p11, PVOID p12)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return ERROR_INVALID_HANDLE;
  }
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return ERROR_CTX_WINSTATION_NOT_FOUND;
  }
  SetLastError(ERROR_CTX_SHADOW_DISABLED);
  return ERROR_CTX_SHADOW_DISABLED;
}

WINSTA BOOLEAN WINAPI _WinStationShadowTargetSetup(
  HANDLE server, ULONG session_id)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI _WinStationUpdateClientCachedCredentials(
  HANDLE server, ULONG session_id, PCWSTR domain, PCWSTR user,
  PCWSTR password, ULONG flags, PVOID extra)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI _WinStationUpdateSettings(
  HANDLE server, ULONG flags, ULONG reserved)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI _WinStationUpdateUserConfig(HANDLE server)
{
  if (!valid_server(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI _WinStationWaitForConnect(void)
{
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

WINSTA BOOLEAN WINAPI _WinStationWaitForConnectEx(
  ULONG session_id, PVOID info, ULONG info_len, PULONG out_flags)
{
  ULONG id = resolve_session_id(session_id);
  PCWSTR name = nullptr;
  ULONG state = 0;
  if (!describe(id, &name, &state)) {
    SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
    return FALSE;
  }
  if (out_flags) {
    *out_flags = 0;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}
