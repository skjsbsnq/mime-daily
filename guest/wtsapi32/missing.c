#include <mime/nt.h>
#include <mime/ntrtl.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winnls.h>
#include "wts_private.h"

#define WTSAPI DECLSPEC_EXPORT

#ifndef ERROR_NO_SUCH_LOGON_SESSION
#define ERROR_NO_SUCH_LOGON_SESSION 1312L
#endif
#ifndef ERROR_LOGON_FAILURE
#define ERROR_LOGON_FAILURE 1326L
#endif
#define ERROR_PRIVILEGE_NOT_HELD 1314L
#define ERROR_CTX_WINSTATION_NOT_FOUND 7022L
#define ERROR_CTX_SHADOW_DISABLED 7051L
#define ERROR_CTX_SHADOW_NOT_RUNNING 7056L
#define WTS_CURRENT_SESSION ((DWORD)-1)

typedef struct WTS_SESSION_INFOW_RAW {
  DWORD SessionId;
  LPWSTR pWinStationName;
  DWORD State;
} WTS_SESSION_INFOW_RAW;

typedef struct WTS_SESSION_INFOA_RAW {
  DWORD SessionId;
  LPSTR pWinStationName;
  DWORD State;
} WTS_SESSION_INFOA_RAW;

typedef struct WTS_SESSION_INFO_1W_RAW {
  DWORD ExecEnvId;
  DWORD State;
  DWORD SessionId;
  LPWSTR pSessionName;
  LPWSTR pHostName;
  LPWSTR pUserName;
  LPWSTR pDomainName;
  LPWSTR pFarmName;
} WTS_SESSION_INFO_1W_RAW;

typedef struct WTS_SESSION_INFO_1A_RAW {
  DWORD ExecEnvId;
  DWORD State;
  DWORD SessionId;
  LPSTR pSessionName;
  LPSTR pHostName;
  LPSTR pUserName;
  LPSTR pDomainName;
  LPSTR pFarmName;
} WTS_SESSION_INFO_1A_RAW;

typedef struct WTS_PROCESS_INFOW_RAW {
  DWORD SessionId;
  DWORD ProcessId;
  LPWSTR pProcessName;
  PSID pUserSid;
} WTS_PROCESS_INFOW_RAW;

typedef struct WTS_PROCESS_INFOA_RAW {
  DWORD SessionId;
  DWORD ProcessId;
  LPSTR pProcessName;
  PSID pUserSid;
} WTS_PROCESS_INFOA_RAW;

typedef struct WTS_PROCESS_INFO_EXW_RAW {
  DWORD SessionId;
  DWORD ProcessId;
  LPWSTR pProcessName;
  PSID pUserSid;
  DWORD NumberOfThreads;
  DWORD HandleCount;
  DWORD PagefileUsage;
  DWORD PeakPagefileUsage;
  DWORD WorkingSetSize;
  DWORD PeakWorkingSetSize;
  LARGE_INTEGER UserTime;
  LARGE_INTEGER KernelTime;
} WTS_PROCESS_INFO_EXW_RAW;

typedef struct WTS_PROCESS_INFO_EXA_RAW {
  DWORD SessionId;
  DWORD ProcessId;
  LPSTR pProcessName;
  PSID pUserSid;
  DWORD NumberOfThreads;
  DWORD HandleCount;
  DWORD PagefileUsage;
  DWORD PeakPagefileUsage;
  DWORD WorkingSetSize;
  DWORD PeakWorkingSetSize;
  LARGE_INTEGER UserTime;
  LARGE_INTEGER KernelTime;
} WTS_PROCESS_INFO_EXA_RAW;

typedef struct WTS_SERVER_INFOW_RAW {
  LPWSTR pServerName;
} WTS_SERVER_INFOW_RAW;

typedef struct WTS_SERVER_INFOA_RAW {
  LPSTR pServerName;
} WTS_SERVER_INFOA_RAW;

typedef struct WTSLISTENERNAMEW_RAW {
  WCHAR Name[33];
} WTSLISTENERNAMEW_RAW;

typedef struct WTSLISTENERNAMEA_RAW {
  CHAR Name[33];
} WTSLISTENERNAMEA_RAW;

typedef struct WTSLISTENERCONFIGW_RAW {
  ULONG version;
  ULONG fEnableListener;
  ULONG MaxConnectionCount;
  ULONG fPromptForPassword;
  ULONG fInheritColorDepth;
  ULONG ColorDepth;
  ULONG fInheritBrokenTimeoutSettings;
  ULONG BrokenTimeoutSettings;
  ULONG fDisablePrinterRedirection;
  ULONG fDisableDriveRedirection;
  ULONG fDisableComPortRedirection;
  ULONG fDisableLPTPortRedirection;
  ULONG fDisableClipboardRedirection;
  ULONG fDisableAudioRedirection;
  ULONG fDisablePNPRedirection;
  ULONG fDisableDefaultMainClientPrinter;
  ULONG LanAdapter;
  ULONG PortNumber;
  ULONG fInheritShadowSettings;
  ULONG ShadowSettings;
  ULONG TimeoutSettingsConnection;
  ULONG TimeoutSettingsDisconnection;
  ULONG TimeoutSettingsIdle;
  ULONG SecurityLayer;
  ULONG MinEncryptionLevel;
  ULONG UserAuthentication;
  WCHAR Comment[61];
  WCHAR LogonUserName[21];
  WCHAR LogonDomain[18];
  WCHAR WorkDirectory[261];
  WCHAR InitialProgram[261];
} WTSLISTENERCONFIGW_RAW;

typedef struct WTS_LISTENER_ENTRY {
  struct WTS_LISTENER_ENTRY *Next;
  WCHAR Name[33];
  WTSLISTENERCONFIGW_RAW Config;
  PBYTE SecDesc;
  DWORD SecDescSize;
} WTS_LISTENER_ENTRY;

typedef struct WTS_USER_CFG_ENTRY {
  struct WTS_USER_CFG_ENTRY *Next;
  WCHAR User[64];
  DWORD Class;
  PBYTE Data;
  DWORD Size;
} WTS_USER_CFG_ENTRY;

typedef struct WTS_CLOUD_HANDLE {
  struct WTS_CLOUD_HANDLE *Next;
  ULONG Magic;
  GUID ActivityId;
} WTS_CLOUD_HANDLE;

#define WTS_CLOUD_MAGIC 0x434C4155u

HANDLE WINAPI WTSOpenServerW(LPWSTR name);
void WINAPI WTSFreeMemory(PVOID memory);
BOOL WINAPI WTSQueryUserToken(ULONG id, PHANDLE token);
BOOL WINAPI WTSEnumerateSessionsW(
  HANDLE server, DWORD reserved, DWORD version,
  WTS_SESSION_INFOW_RAW **sessions, DWORD *count);
BOOL WINAPI WTSEnumerateProcessesW(
  HANDLE server, DWORD reserved, DWORD version,
  WTS_PROCESS_INFOW_RAW **processes, DWORD *count);
BOOL WINAPI WTSSendMessageW(
  HANDLE server, DWORD session, LPWSTR title, DWORD title_bytes, LPWSTR text,
  DWORD text_bytes, DWORD style, DWORD timeout, DWORD *response, BOOL wait);

static SRWLOCK g_wts_extra_lock = SRWLOCK_INIT;
static LONG g_wts_child_enabled;
static HANDLE g_wts_nowinlogon_token;
static HANDLE g_wts_sys_event;
static WTS_LISTENER_ENTRY *g_listeners;
static WTS_USER_CFG_ENTRY *g_user_cfgs;
static WTS_CLOUD_HANDLE *g_cloud_handles;

static LPWSTR wts_ansi_to_wide(LPCSTR src)
{
  if (!src) {
    return nullptr;
  }
  int chars = MultiByteToWideChar(CP_ACP, 0, src, -1, nullptr, 0);
  if (chars <= 0) {
    return nullptr;
  }
  LPWSTR out = LocalAlloc(LPTR, (SIZE_T)chars * sizeof(WCHAR));
  if (out) {
    MultiByteToWideChar(CP_ACP, 0, src, -1, out, chars);
  }
  return out;
}

static LPSTR wts_wide_to_ansi(LPCWSTR src, DWORD *out_bytes)
{
  if (!src) {
    src = L"";
  }
  int bytes = WideCharToMultiByte(
    CP_ACP, 0, src, -1, nullptr, 0, nullptr, nullptr);
  if (bytes <= 0) {
    return nullptr;
  }
  LPSTR out = LocalAlloc(LPTR, (SIZE_T)bytes);
  if (out) {
    WideCharToMultiByte(CP_ACP, 0, src, -1, out, bytes, nullptr, nullptr);
    if (out_bytes) {
      *out_bytes = (DWORD)bytes;
    }
  }
  return out;
}

static void wts_copy_w(PWSTR dst, SIZE_T cap, PCWSTR src)
{
  SIZE_T i = 0;
  for (; src && src[i] && i + 1 < cap; i++) {
    dst[i] = src[i];
  }
  dst[i] = 0;
}

static void wts_copy_a(PSTR dst, SIZE_T cap, PCWSTR src)
{
  if (!cap) {
    return;
  }
  if (!src) {
    dst[0] = 0;
    return;
  }
  WideCharToMultiByte(
    CP_ACP, 0, src, -1, dst, (int)cap, nullptr, nullptr);
  dst[cap - 1] = 0;
}

WTSAPI BOOL WINAPI QueryUserToken(ULONG id, PHANDLE token)
{
  return WTSQueryUserToken(id, token);
}

WTSAPI BOOL WINAPI IsInteractiveUserSession(ULONG session_id)
{
  ULONG active = WTSGetActiveConsoleSessionId();
  if (!active || active == 0xFFFFFFFFu) {
    active = NtCurrentPeb()->SessionId;
  }
  return session_id != 0 && session_id == active;
}

WTSAPI BOOL WINAPI QueryActiveSession(PULONG session_id)
{
  if (!session_id) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  ULONG active = WTSGetActiveConsoleSessionId();
  if (!active || active == 0xFFFFFFFFu) {
    active = NtCurrentPeb()->SessionId;
  }
  *session_id = active;
  return TRUE;
}

WTSAPI BOOL WINAPI RegisterUsertokenForNoWinlogon(HANDLE token)
{
  if (!token || token == INVALID_HANDLE_VALUE) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  InterlockedExchangePointer(&g_wts_nowinlogon_token, token);
  return TRUE;
}

WTSAPI BOOL WINAPI WTSActiveSessionExists(PBOOL exists)
{
  if (!exists) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  ULONG active = WTSGetActiveConsoleSessionId();
  if (!active || active == 0xFFFFFFFFu) {
    active = NtCurrentPeb()->SessionId;
  }
  *exists = active != 0;
  return TRUE;
}

WTSAPI BOOL WINAPI WTSEnableChildSessions(BOOL enable)
{
  InterlockedExchange(&g_wts_child_enabled, enable ? 1 : 0);
  return TRUE;
}

WTSAPI BOOL WINAPI WTSIsChildSessionsEnabled(PBOOL enabled)
{
  if (!enabled) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *enabled = InterlockedCompareExchange(&g_wts_child_enabled, 0, 0) != 0;
  return TRUE;
}

WTSAPI BOOL WINAPI WTSGetChildSessionId(PULONG session_id)
{
  if (!session_id) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *session_id = 0;
  SetLastError(ERROR_NOT_FOUND);
  return FALSE;
}







WTSAPI BOOL WINAPI WTSEnumerateServersW(
  LPWSTR domain, DWORD reserved, DWORD version, WTS_SERVER_INFOW_RAW **servers,
  DWORD *count)
{
  if (reserved || version != 1 || !servers || !count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WCHAR comp[MAX_COMPUTERNAME_LENGTH + 1] = {};
  DWORD chars = RTL_NUMBER_OF(comp);
  GetComputerNameW(comp, &chars);
  SIZE_T str_bytes = (wcslen(comp) + 1) * sizeof(WCHAR);
  WTS_SERVER_INFOW_RAW *out =
    LocalAlloc(LPTR, sizeof(*out) + str_bytes);
  if (!out) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  out->pServerName = (LPWSTR)(out + 1);
  memcpy(out->pServerName, comp, str_bytes);
  *servers = out;
  *count = 1;
  return TRUE;
}

WTSAPI BOOL WINAPI WTSEnumerateServersA(
  LPSTR domain, DWORD reserved, DWORD version, WTS_SERVER_INFOA_RAW **servers,
  DWORD *count)
{
  if (reserved || version != 1 || !servers || !count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WCHAR comp[MAX_COMPUTERNAME_LENGTH + 1] = {};
  DWORD chars = RTL_NUMBER_OF(comp);
  GetComputerNameW(comp, &chars);
  DWORD abytes = 0;
  LPSTR ansi = wts_wide_to_ansi(comp, &abytes);
  if (!ansi) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  WTS_SERVER_INFOA_RAW *out = LocalAlloc(LPTR, sizeof(*out) + abytes);
  if (!out) {
    LocalFree(ansi);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  out->pServerName = (LPSTR)(out + 1);
  memcpy(out->pServerName, ansi, abytes);
  LocalFree(ansi);
  *servers = out;
  *count = 1;
  return TRUE;
}



WTSAPI BOOL WINAPI WTSEnumerateSessionsExW(
  HANDLE server, DWORD *level, DWORD filter,
  WTS_SESSION_INFO_1W_RAW **sessions, DWORD *count)
{
  if (!level || *level != 1 || filter != 0 || !sessions || !count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WTS_SESSION_INFOW_RAW *base = nullptr;
  DWORD n = 0;
  if (!WTSEnumerateSessionsW(server, 0, 1, &base, &n)) {
    return FALSE;
  }

  WCHAR domain[64] = {};
  DWORD dlen = RTL_NUMBER_OF(domain);
  GetComputerNameW(domain, &dlen);

  WCHAR user[64] = {};
  GetEnvironmentVariableW(L"USERNAME", user, RTL_NUMBER_OF(user));

  SIZE_T str_bytes = n * (64 + 64 + 64) * sizeof(WCHAR);
  WTS_SESSION_INFO_1W_RAW *out = LocalAlloc(LPTR, n * sizeof(*out) + str_bytes);
  if (!out) {
    WTSFreeMemory(base);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }

  LPWSTR cur = (LPWSTR)(out + n);
  for (DWORD i = 0; i < n; i++) {
    out[i].ExecEnvId = 0;
    out[i].State = base[i].State;
    out[i].SessionId = base[i].SessionId;
    out[i].pSessionName = cur;
    wcscpy(cur, base[i].pWinStationName);
    cur += wcslen(cur) + 1;
    out[i].pDomainName = cur;
    wcscpy(cur, domain);
    cur += wcslen(cur) + 1;
    out[i].pUserName = cur;
    wcscpy(cur, base[i].SessionId ? user : L"");
    cur += wcslen(cur) + 1;
  }

  WTSFreeMemory(base);
  *sessions = out;
  *count = n;
  return TRUE;
}

WTSAPI BOOL WINAPI WTSEnumerateSessionsExA(
  HANDLE server, DWORD *level, DWORD filter,
  WTS_SESSION_INFO_1A_RAW **sessions, DWORD *count)
{
  if (!level || *level != 1 || filter != 0 || !sessions || !count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WTS_SESSION_INFO_1W_RAW *wide = nullptr;
  DWORD n = 0;
  DWORD lvl = 1;
  if (!WTSEnumerateSessionsExW(server, &lvl, filter, &wide, &n)) {
    return FALSE;
  }

  SIZE_T str_bytes = n * (64 + 64 + 64);
  WTS_SESSION_INFO_1A_RAW *out = LocalAlloc(LPTR, n * sizeof(*out) + str_bytes);
  if (!out) {
    LocalFree(wide);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }

  LPSTR cur = (LPSTR)(out + n);
  for (DWORD i = 0; i < n; i++) {
    out[i].ExecEnvId = wide[i].ExecEnvId;
    out[i].State = wide[i].State;
    out[i].SessionId = wide[i].SessionId;
    out[i].pSessionName = cur;
    wts_copy_a(cur, 64, wide[i].pSessionName);
    cur += strlen(cur) + 1;
    out[i].pDomainName = cur;
    wts_copy_a(cur, 64, wide[i].pDomainName);
    cur += strlen(cur) + 1;
    out[i].pUserName = cur;
    wts_copy_a(cur, 64, wide[i].pUserName);
    cur += strlen(cur) + 1;
  }

  LocalFree(wide);
  *sessions = out;
  *count = n;
  return TRUE;
}

WTSAPI BOOL WINAPI WTSEnumerateProcessesA(
  HANDLE server, DWORD reserved, DWORD version,
  WTS_PROCESS_INFOA_RAW **processes, DWORD *count)
{
  if (reserved || version != 1 || !processes || !count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WTS_PROCESS_INFOW_RAW *wide = nullptr;
  DWORD n = 0;
  if (!WTSEnumerateProcessesW(server, reserved, version, &wide, &n)) {
    return FALSE;
  }
  SIZE_T extra = 0;
  for (DWORD i = 0; i < n; i++) {
    int b = WideCharToMultiByte(
      CP_ACP, 0, wide[i].pProcessName, -1, nullptr, 0, nullptr, nullptr);
    extra += b > 0 ? (SIZE_T)b : 1;
  }
  WTS_PROCESS_INFOA_RAW *out = LocalAlloc(LPTR, n * sizeof(*out) + extra + 1);
  if (!out) {
    WTSFreeMemory(wide);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  LPSTR cur = (LPSTR)(out + n);
  for (DWORD i = 0; i < n; i++) {
    out[i].SessionId = wide[i].SessionId;
    out[i].ProcessId = wide[i].ProcessId;
    out[i].pProcessName = cur;
    int b = WideCharToMultiByte(
      CP_ACP, 0, wide[i].pProcessName, -1, cur, (int)extra, nullptr, nullptr);
    cur += b > 0 ? b : 1;
  }
  WTSFreeMemory(wide);
  *processes = out;
  *count = n;
  return TRUE;
}

WTSAPI BOOL WINAPI WTSEnumerateProcessesExW(
  HANDLE server, DWORD *level, DWORD session_id, LPWSTR *processes,
  DWORD *count)
{
  if (!level || (*level != 0 && *level != 1) || !processes || !count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  WTS_PROCESS_INFOW_RAW *base = nullptr;
  DWORD n = 0;
  if (!WTSEnumerateProcessesW(server, 0, 1, &base, &n)) {
    return FALSE;
  }

  DWORD kept = 0;
  SIZE_T names = 0;
  for (DWORD i = 0; i < n; i++) {
    if (session_id != (DWORD)-2 && base[i].SessionId != session_id) {
      continue;
    }
    kept++;
    names += (wcslen(base[i].pProcessName) + 1) * sizeof(WCHAR);
  }

  if (*level == 0) {
    WTS_PROCESS_INFOW_RAW *out =
      LocalAlloc(LPTR, kept * sizeof(*out) + names + sizeof(WCHAR));
    if (!out) {
      WTSFreeMemory(base);
      SetLastError(ERROR_NOT_ENOUGH_MEMORY);
      return FALSE;
    }
    LPWSTR cur = (LPWSTR)(out + kept);
    DWORD idx = 0;
    for (DWORD i = 0; i < n; i++) {
      if (session_id != (DWORD)-2 && base[i].SessionId != session_id) {
        continue;
      }
      out[idx].SessionId = base[i].SessionId;
      out[idx].ProcessId = base[i].ProcessId;
      out[idx].pProcessName = cur;
      wcscpy(cur, base[i].pProcessName);
      cur += wcslen(cur) + 1;
      idx++;
    }
    WTSFreeMemory(base);
    *processes = (LPWSTR)out;
    *count = kept;
    return TRUE;
  }

  WTS_PROCESS_INFO_EXW_RAW *out =
    LocalAlloc(LPTR, kept * sizeof(*out) + names + sizeof(WCHAR));
  if (!out) {
    WTSFreeMemory(base);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  LPWSTR cur = (LPWSTR)(out + kept);
  DWORD idx = 0;
  for (DWORD i = 0; i < n; i++) {
    if (session_id != (DWORD)-2 && base[i].SessionId != session_id) {
      continue;
    }
    out[idx].SessionId = base[i].SessionId;
    out[idx].ProcessId = base[i].ProcessId;
    out[idx].pProcessName = cur;
    out[idx].NumberOfThreads = 1;
    wcscpy(cur, base[i].pProcessName);
    cur += wcslen(cur) + 1;
    idx++;
  }
  WTSFreeMemory(base);
  *processes = (LPWSTR)out;
  *count = kept;
  return TRUE;
}

WTSAPI BOOL WINAPI WTSEnumerateProcessesExA(
  HANDLE server, DWORD *level, DWORD session_id, LPSTR *processes,
  DWORD *count)
{
  if (!level || (*level != 0 && *level != 1) || !processes || !count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  LPWSTR wide_raw = nullptr;
  DWORD n = 0;
  DWORD lvl = *level;
  if (!WTSEnumerateProcessesExW(server, &lvl, session_id, &wide_raw, &n)) {
    return FALSE;
  }

  if (lvl == 0) {
    WTS_PROCESS_INFOW_RAW *w = (WTS_PROCESS_INFOW_RAW *)wide_raw;
    WTS_PROCESS_INFOA_RAW *out =
      LocalAlloc(LPTR, n * sizeof(*out) + n * MAX_PATH + 1);
    if (!out) {
      LocalFree(wide_raw);
      SetLastError(ERROR_NOT_ENOUGH_MEMORY);
      return FALSE;
    }
    LPSTR cur = (LPSTR)(out + n);
    for (DWORD i = 0; i < n; i++) {
      out[i].SessionId = w[i].SessionId;
      out[i].ProcessId = w[i].ProcessId;
      out[i].pProcessName = cur;
      wts_copy_a(cur, MAX_PATH, w[i].pProcessName);
      cur += strlen(cur) + 1;
    }
    LocalFree(wide_raw);
    *processes = (LPSTR)out;
    *count = n;
    return TRUE;
  }

  WTS_PROCESS_INFO_EXW_RAW *w = (WTS_PROCESS_INFO_EXW_RAW *)wide_raw;
  WTS_PROCESS_INFO_EXA_RAW *out =
    LocalAlloc(LPTR, n * sizeof(*out) + n * MAX_PATH + 1);
  if (!out) {
    LocalFree(wide_raw);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  LPSTR cur = (LPSTR)(out + n);
  for (DWORD i = 0; i < n; i++) {
    out[i].SessionId = w[i].SessionId;
    out[i].ProcessId = w[i].ProcessId;
    out[i].pProcessName = cur;
    out[i].NumberOfThreads = w[i].NumberOfThreads;
    wts_copy_a(cur, MAX_PATH, w[i].pProcessName);
    cur += strlen(cur) + 1;
  }
  LocalFree(wide_raw);
  *processes = (LPSTR)out;
  *count = n;
  return TRUE;
}

WTSAPI BOOL WINAPI WTSFreeMemoryExW(
  DWORD type_class, PVOID memory, ULONG count)
{
  if (type_class > 2) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (memory) {
    LocalFree(memory);
  }
  return TRUE;
}

WTSAPI BOOL WINAPI WTSFreeMemoryExA(
  DWORD type_class, PVOID memory, ULONG count)
{
  return WTSFreeMemoryExW(type_class, memory, count);
}

WTSAPI BOOL WINAPI WTSTerminateProcess(
  HANDLE server, DWORD pid, DWORD exit_code)
{
  if (!MimeWtsServerValid(server)) {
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

WTSAPI BOOL WINAPI WTSSendMessageA(
  HANDLE server, DWORD session, LPSTR title, DWORD title_bytes, LPSTR text,
  DWORD text_bytes, DWORD style, DWORD timeout, DWORD *response, BOOL wait)
{
  if (!response || (title_bytes && !title) || (text_bytes && !text)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  int tw = title_bytes
             ? MultiByteToWideChar(
                 CP_ACP, 0, title, (int)title_bytes, nullptr, 0)
             : 0;
  int mw = text_bytes
             ? MultiByteToWideChar(
                 CP_ACP, 0, text, (int)text_bytes, nullptr, 0)
             : 0;
  LPWSTR wtitle = LocalAlloc(LPTR, ((SIZE_T)tw + 1) * sizeof(WCHAR));
  LPWSTR wtext = LocalAlloc(LPTR, ((SIZE_T)mw + 1) * sizeof(WCHAR));
  if (!wtitle || !wtext) {
    LocalFree(wtitle);
    LocalFree(wtext);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  if (tw > 0) {
    MultiByteToWideChar(CP_ACP, 0, title, (int)title_bytes, wtitle, tw);
  }
  if (mw > 0) {
    MultiByteToWideChar(CP_ACP, 0, text, (int)text_bytes, wtext, mw);
  }
  BOOL ok = WTSSendMessageW(
    server, session, wtitle, (DWORD)(tw * sizeof(WCHAR)), wtext,
    (DWORD)(mw * sizeof(WCHAR)), style, timeout, response, wait);
  DWORD err = ok ? ERROR_SUCCESS : GetLastError();
  LocalFree(wtitle);
  LocalFree(wtext);
  if (!ok) {
    SetLastError(err);
  }
  return ok;
}

WTSAPI BOOL WINAPI WTSConnectSessionW(
  ULONG logon_id, ULONG target_logon_id, PWSTR password, BOOL wait)
{
  if (!password) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  SetLastError(ERROR_ACCESS_DENIED);
  return FALSE;
}

WTSAPI BOOL WINAPI WTSConnectSessionA(
  ULONG logon_id, ULONG target_logon_id, PSTR password, BOOL wait)
{
  if (!password) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  SetLastError(ERROR_ACCESS_DENIED);
  return FALSE;
}

WTSAPI BOOL WINAPI WTSSetSessionInformationW(
  HANDLE server, DWORD session_id, DWORD info_class, LPWSTR buffer,
  DWORD buffer_bytes)
{
  if (!MimeWtsServerValid(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!buffer && buffer_bytes) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  SetLastError(ERROR_ACCESS_DENIED);
  return FALSE;
}

WTSAPI BOOL WINAPI WTSSetSessionInformationA(
  HANDLE server, DWORD session_id, DWORD info_class, LPSTR buffer,
  DWORD buffer_bytes)
{
  if (!MimeWtsServerValid(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!buffer && buffer_bytes) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  SetLastError(ERROR_ACCESS_DENIED);
  return FALSE;
}

static BOOL wts_has_privilege(ULONG luid_low)
{
  HANDLE token = nullptr;
  NTSTATUS st = NtOpenThreadToken(NtCurrentThread(), 0x0008u, TRUE, &token);
  if (!NT_SUCCESS(st)) {
    st = NtOpenProcessToken(NtCurrentProcess(), 0x0008u, &token);
  }
  if (!NT_SUCCESS(st)) {
    return FALSE;
  }
  struct {
    ULONG Count;
    struct {
      LUID Luid;
      ULONG Attributes;
    } Privs[32];
  } buf = {};
  ULONG ret = 0;
  st = NtQueryInformationToken(token, 3, &buf, sizeof(buf), &ret);
  NtClose(token);
  if (!NT_SUCCESS(st)) {
    return FALSE;
  }
  for (ULONG i = 0; i < buf.Count && i < 32; i++) {
    if (buf.Privs[i].Luid.HighPart == 0 &&
        buf.Privs[i].Luid.LowPart == luid_low &&
        (buf.Privs[i].Attributes & 2u)) {
      return TRUE;
    }
  }
  return FALSE;
}

WTSAPI BOOL WINAPI WTSShutdownSystem(HANDLE server, DWORD flags)
{
  if (!MimeWtsServerValid(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!wts_has_privilege(19) && !wts_has_privilege(7)) {
    SetLastError(ERROR_PRIVILEGE_NOT_HELD);
    return FALSE;
  }
  return TRUE;
}

WTSAPI BOOL WINAPI WTSStartRemoteControlSessionW(
  LPWSTR target_server, ULONG target_session, BYTE hotkey, USHORT modifiers)
{
  if (!hotkey) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  SetLastError(ERROR_CTX_SHADOW_DISABLED);
  return FALSE;
}

WTSAPI BOOL WINAPI WTSStartRemoteControlSessionA(
  LPSTR target_server, ULONG target_session, BYTE hotkey, USHORT modifiers)
{
  if (!hotkey) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  SetLastError(ERROR_CTX_SHADOW_DISABLED);
  return FALSE;
}

WTSAPI BOOL WINAPI WTSStopRemoteControlSession(ULONG logon_id)
{
  if (logon_id == 0) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  SetLastError(ERROR_CTX_SHADOW_NOT_RUNNING);
  return FALSE;
}

WTSAPI HRESULT WINAPI WTSSetRenderHint(
  UINT64 *hint_id, PVOID hwnd, DWORD hint_type, DWORD data_len,
  const BYTE *data)
{
  if (!hint_id || (data_len && !data)) {
    return E_INVALIDARG;
  }
  if (*hint_id == 0) {
    static LONG64 seq = 1;
    *hint_id = (UINT64)InterlockedIncrement64(&seq);
  }
  return S_OK;
}



static WTS_LISTENER_ENTRY *find_listener_locked(PCWSTR name)
{
  for (WTS_LISTENER_ENTRY *cur = g_listeners; cur; cur = cur->Next) {
    if (!_wcsicmp(cur->Name, name)) {
      return cur;
    }
  }
  return nullptr;
}

WTSAPI BOOL WINAPI WTSEnumerateListenersW(
  HANDLE server, PVOID reserved, DWORD reserved2,
  WTSLISTENERNAMEW_RAW *listeners, DWORD *count)
{
  if (!MimeWtsServerValid(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (reserved || reserved2 || !count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_wts_extra_lock);
  DWORD total = 1;
  for (WTS_LISTENER_ENTRY *cur = g_listeners; cur; cur = cur->Next) {
    total++;
  }
  if (!listeners || *count < total) {
    ReleaseSRWLockShared(&g_wts_extra_lock);
    *count = total;
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  DWORD idx = 0;
  wts_copy_w(listeners[idx++].Name, 33, L"Console");
  for (WTS_LISTENER_ENTRY *cur = g_listeners; cur && idx < total;
       cur = cur->Next) {
    wts_copy_w(listeners[idx++].Name, 33, cur->Name);
  }
  ReleaseSRWLockShared(&g_wts_extra_lock);
  *count = total;
  return TRUE;
}

WTSAPI BOOL WINAPI WTSEnumerateListenersA(
  HANDLE server, PVOID reserved, DWORD reserved2,
  WTSLISTENERNAMEA_RAW *listeners, DWORD *count)
{
  if (!MimeWtsServerValid(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (reserved || reserved2 || !count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_wts_extra_lock);
  DWORD total = 1;
  for (WTS_LISTENER_ENTRY *cur = g_listeners; cur; cur = cur->Next) {
    total++;
  }
  if (!listeners || *count < total) {
    ReleaseSRWLockShared(&g_wts_extra_lock);
    *count = total;
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  DWORD idx = 0;
  wts_copy_a(listeners[idx++].Name, 33, L"Console");
  for (WTS_LISTENER_ENTRY *cur = g_listeners; cur && idx < total;
       cur = cur->Next) {
    wts_copy_a(listeners[idx++].Name, 33, cur->Name);
  }
  ReleaseSRWLockShared(&g_wts_extra_lock);
  *count = total;
  return TRUE;
}

WTSAPI BOOL WINAPI WTSCreateListenerW(
  HANDLE server, PVOID reserved, DWORD reserved2, LPWSTR name,
  WTSLISTENERCONFIGW_RAW *config, DWORD flags)
{
  if (!MimeWtsServerValid(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (reserved || reserved2 || !name || !*name || !config) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_wts_extra_lock);
  WTS_LISTENER_ENTRY *entry = find_listener_locked(name);
  if (!entry) {
    entry = LocalAlloc(LPTR, sizeof(*entry));
    if (!entry) {
      ReleaseSRWLockExclusive(&g_wts_extra_lock);
      SetLastError(ERROR_NOT_ENOUGH_MEMORY);
      return FALSE;
    }
    wts_copy_w(entry->Name, 33, name);
    entry->Next = g_listeners;
    g_listeners = entry;
  }
  entry->Config = *config;
  ReleaseSRWLockExclusive(&g_wts_extra_lock);
  return TRUE;
}

WTSAPI BOOL WINAPI WTSCreateListenerA(
  HANDLE server, PVOID reserved, DWORD reserved2, LPSTR name, PVOID config,
  DWORD flags)
{
  if (!name || !config) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  LPWSTR wide = wts_ansi_to_wide(name);
  if (!wide) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  WTSLISTENERCONFIGW_RAW cfg = {};
  cfg.version = 1;
  cfg.fEnableListener = 1;
  BOOL ok = WTSCreateListenerW(server, reserved, reserved2, wide, &cfg, flags);
  DWORD err = GetLastError();
  LocalFree(wide);
  SetLastError(err);
  return ok;
}

WTSAPI BOOL WINAPI WTSQueryListenerConfigW(
  HANDLE server, PVOID reserved, DWORD reserved2, LPWSTR name,
  WTSLISTENERCONFIGW_RAW *config)
{
  if (!MimeWtsServerValid(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (reserved || reserved2 || !name || !config) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (!_wcsicmp(name, L"Console")) {
    memset(config, 0, sizeof(*config));
    config->version = 1;
    config->fEnableListener = 1;
    config->MaxConnectionCount = 1;
    return TRUE;
  }
  AcquireSRWLockShared(&g_wts_extra_lock);
  WTS_LISTENER_ENTRY *entry = find_listener_locked(name);
  if (entry) {
    *config = entry->Config;
  }
  ReleaseSRWLockShared(&g_wts_extra_lock);
  if (!entry) {
    SetLastError(ERROR_NOT_FOUND);
    return FALSE;
  }
  return TRUE;
}

WTSAPI BOOL WINAPI WTSQueryListenerConfigA(
  HANDLE server, PVOID reserved, DWORD reserved2, LPSTR name, PVOID config)
{
  if (!name || !config) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  LPWSTR wide = wts_ansi_to_wide(name);
  if (!wide) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  WTSLISTENERCONFIGW_RAW cfg = {};
  BOOL ok = WTSQueryListenerConfigW(server, reserved, reserved2, wide, &cfg);
  DWORD err = GetLastError();
  LocalFree(wide);
  if (!ok) {
    SetLastError(err);
    return FALSE;
  }
  memcpy(config, &cfg, 27 * sizeof(ULONG));
  return TRUE;
}

WTSAPI BOOL WINAPI WTSGetListenerSecurityW(
  HANDLE server, PVOID reserved, DWORD reserved2, LPWSTR name,
  DWORD si, PVOID sd, DWORD length, LPDWORD needed)
{
  if (!MimeWtsServerValid(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (reserved || reserved2 || !name || !needed) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_wts_extra_lock);
  WTS_LISTENER_ENTRY *entry = find_listener_locked(name);
  if (!entry && _wcsicmp(name, L"Console") != 0) {
    ReleaseSRWLockShared(&g_wts_extra_lock);
    SetLastError(ERROR_NOT_FOUND);
    return FALSE;
  }
  DWORD sz = entry ? entry->SecDescSize : 0;
  *needed = sz;
  if (sz && (!sd || length < sz)) {
    ReleaseSRWLockShared(&g_wts_extra_lock);
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }
  if (sz && entry && entry->SecDesc) {
    memcpy(sd, entry->SecDesc, sz);
  }
  ReleaseSRWLockShared(&g_wts_extra_lock);
  return TRUE;
}

WTSAPI BOOL WINAPI WTSGetListenerSecurityA(
  HANDLE server, PVOID reserved, DWORD reserved2, LPSTR name,
  DWORD si, PVOID sd, DWORD length, LPDWORD needed)
{
  LPWSTR wide = wts_ansi_to_wide(name);
  if (!wide) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  BOOL ok = WTSGetListenerSecurityW(
    server, reserved, reserved2, wide, si, sd, length, needed);
  DWORD err = GetLastError();
  LocalFree(wide);
  SetLastError(err);
  return ok;
}

WTSAPI BOOL WINAPI WTSSetListenerSecurityW(
  HANDLE server, PVOID reserved, DWORD reserved2, LPWSTR name,
  DWORD si, PVOID sd)
{
  if (!MimeWtsServerValid(server)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (reserved || reserved2 || !name || !sd) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockExclusive(&g_wts_extra_lock);
  WTS_LISTENER_ENTRY *entry = find_listener_locked(name);
  if (!entry && !_wcsicmp(name, L"Console")) {
    entry = LocalAlloc(LPTR, sizeof(*entry));
    if (entry) {
      wts_copy_w(entry->Name, 33, L"Console");
      entry->Next = g_listeners;
      g_listeners = entry;
    }
  }
  ReleaseSRWLockExclusive(&g_wts_extra_lock);
  if (!entry) {
    SetLastError(ERROR_NOT_FOUND);
    return FALSE;
  }
  return TRUE;
}

WTSAPI BOOL WINAPI WTSSetListenerSecurityA(
  HANDLE server, PVOID reserved, DWORD reserved2, LPSTR name,
  DWORD si, PVOID sd)
{
  LPWSTR wide = wts_ansi_to_wide(name);
  if (!wide) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  BOOL ok = WTSSetListenerSecurityW(
    server, reserved, reserved2, wide, si, sd);
  DWORD err = GetLastError();
  LocalFree(wide);
  SetLastError(err);
  return ok;
}

WTSAPI BOOL WINAPI WTSQueryUserConfigW(
  LPWSTR server, LPWSTR user, DWORD cfg_class, LPWSTR *buffer,
  DWORD *returned)
{
  if (!user || !buffer || !returned) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *buffer = nullptr;
  *returned = 0;

  AcquireSRWLockShared(&g_wts_extra_lock);
  for (WTS_USER_CFG_ENTRY *cur = g_user_cfgs; cur; cur = cur->Next) {
    if (!_wcsicmp(cur->User, user) && cur->Class == cfg_class) {
      PVOID copy = LocalAlloc(LMEM_FIXED, cur->Size ? cur->Size : 2);
      if (!copy) {
        ReleaseSRWLockShared(&g_wts_extra_lock);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
      }
      if (cur->Size) {
        memcpy(copy, cur->Data, cur->Size);
      }
      *buffer = (LPWSTR)copy;
      *returned = cur->Size;
      ReleaseSRWLockShared(&g_wts_extra_lock);
      return TRUE;
    }
  }
  ReleaseSRWLockShared(&g_wts_extra_lock);

  BOOL is_str = (cfg_class == 0 || cfg_class == 1 || cfg_class == 4 ||
                 cfg_class == 5 || cfg_class == 12 || cfg_class == 13 ||
                 cfg_class == 14);
  if (is_str) {
    LPWSTR empty = LocalAlloc(LPTR, sizeof(WCHAR));
    if (!empty) {
      SetLastError(ERROR_NOT_ENOUGH_MEMORY);
      return FALSE;
    }
    *buffer = empty;
    *returned = sizeof(WCHAR);
    return TRUE;
  }
  DWORD *val = LocalAlloc(LPTR, sizeof(DWORD));
  if (!val) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  *buffer = (LPWSTR)val;
  *returned = sizeof(DWORD);
  return TRUE;
}

WTSAPI BOOL WINAPI WTSQueryUserConfigA(
  LPSTR server, LPSTR user, DWORD cfg_class, LPSTR *buffer, DWORD *returned)
{
  if (!user || !buffer || !returned) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  LPWSTR wuser = wts_ansi_to_wide(user);
  LPWSTR wserver = server ? wts_ansi_to_wide(server) : nullptr;
  if (!wuser) {
    LocalFree(wserver);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  LPWSTR wbuf = nullptr;
  DWORD wlen = 0;
  BOOL ok = WTSQueryUserConfigW(wserver, wuser, cfg_class, &wbuf, &wlen);
  DWORD err = GetLastError();
  LocalFree(wuser);
  LocalFree(wserver);
  if (!ok) {
    SetLastError(err);
    return FALSE;
  }
  BOOL is_str = (cfg_class == 0 || cfg_class == 1 || cfg_class == 4 ||
                 cfg_class == 5 || cfg_class == 12 || cfg_class == 13 ||
                 cfg_class == 14);
  if (!is_str) {
    *buffer = (LPSTR)wbuf;
    *returned = wlen;
    return TRUE;
  }
  DWORD abytes = 0;
  LPSTR abuf = wts_wide_to_ansi(wbuf, &abytes);
  LocalFree(wbuf);
  if (!abuf) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  *buffer = abuf;
  *returned = abytes;
  return TRUE;
}

WTSAPI BOOL WINAPI WTSSetUserConfigW(
  LPWSTR server, LPWSTR user, DWORD cfg_class, LPWSTR buffer, DWORD length)
{
  if (!user || !buffer) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  PBYTE copy = LocalAlloc(LMEM_FIXED, length ? length : 2);
  if (!copy) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  if (length) {
    memcpy(copy, buffer, length);
  }
  AcquireSRWLockExclusive(&g_wts_extra_lock);
  WTS_USER_CFG_ENTRY *found = nullptr;
  for (WTS_USER_CFG_ENTRY *cur = g_user_cfgs; cur; cur = cur->Next) {
    if (!_wcsicmp(cur->User, user) && cur->Class == cfg_class) {
      found = cur;
      break;
    }
  }
  if (!found) {
    found = LocalAlloc(LPTR, sizeof(*found));
    if (!found) {
      ReleaseSRWLockExclusive(&g_wts_extra_lock);
      LocalFree(copy);
      SetLastError(ERROR_NOT_ENOUGH_MEMORY);
      return FALSE;
    }
    wts_copy_w(found->User, RTL_NUMBER_OF(found->User), user);
    found->Class = cfg_class;
    found->Next = g_user_cfgs;
    g_user_cfgs = found;
  }
  LocalFree(found->Data);
  found->Data = copy;
  found->Size = length;
  ReleaseSRWLockExclusive(&g_wts_extra_lock);
  return TRUE;
}

WTSAPI BOOL WINAPI WTSSetUserConfigA(
  LPSTR server, LPSTR user, DWORD cfg_class, LPSTR buffer, DWORD length)
{
  if (!user || !buffer) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  LPWSTR wuser = wts_ansi_to_wide(user);
  LPWSTR wserver = server ? wts_ansi_to_wide(server) : nullptr;
  if (!wuser) {
    LocalFree(wserver);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FALSE;
  }
  BOOL is_str = (cfg_class == 0 || cfg_class == 1 || cfg_class == 4 ||
                 cfg_class == 5 || cfg_class == 12 || cfg_class == 13 ||
                 cfg_class == 14);
  BOOL ok = FALSE;
  if (is_str) {
    LPWSTR wval = wts_ansi_to_wide(buffer);
    if (wval) {
      ok = WTSSetUserConfigW(
        wserver, wuser, cfg_class, wval,
        (DWORD)((wcslen(wval) + 1) * sizeof(WCHAR)));
      LocalFree(wval);
    }
  }
  else {
    ok = WTSSetUserConfigW(
      wserver, wuser, cfg_class, (LPWSTR)buffer, length);
  }
  DWORD err = GetLastError();
  LocalFree(wuser);
  LocalFree(wserver);
  SetLastError(err);
  return ok;
}

WTSAPI HANDLE WINAPI WTSVirtualChannelOpen(
  HANDLE server, DWORD session_id, LPSTR virtual_name)
{
  if (!MimeWtsServerValid(server)) {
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

WTSAPI HANDLE WINAPI WTSVirtualChannelOpenEx(
  DWORD session_id, LPSTR virtual_name, DWORD flags)
{
  if (!virtual_name || !*virtual_name) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }
  SetLastError(ERROR_CTX_WINSTATION_NOT_FOUND);
  return nullptr;
}

typedef struct WTS_VCHANNEL {
  struct WTS_VCHANNEL *Next;
  ULONG Magic;
  DWORD SessionId;
  CHAR Name[8];
} WTS_VCHANNEL;

#define WTS_VCHANNEL_MAGIC 0x57564348u

static WTS_VCHANNEL *g_vchannels;

static WTS_VCHANNEL *find_vchannel_locked(HANDLE h)
{
  for (WTS_VCHANNEL *cur = g_vchannels; cur; cur = cur->Next) {
    if ((HANDLE)cur == h && cur->Magic == WTS_VCHANNEL_MAGIC) {
      return cur;
    }
  }
  return nullptr;
}

WTSAPI BOOL WINAPI WTSVirtualChannelClose(HANDLE channel)
{
  WTS_VCHANNEL *removed = nullptr;
  AcquireSRWLockExclusive(&g_wts_extra_lock);
  for (WTS_VCHANNEL **p = &g_vchannels; *p; p = &(*p)->Next) {
    if ((HANDLE)*p == channel && (*p)->Magic == WTS_VCHANNEL_MAGIC) {
      removed = *p;
      *p = removed->Next;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_wts_extra_lock);
  if (!removed) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  removed->Magic = 0;
  LocalFree(removed);
  return TRUE;
}

WTSAPI BOOL WINAPI WTSVirtualChannelPurgeInput(HANDLE channel)
{
  AcquireSRWLockShared(&g_wts_extra_lock);
  BOOL ok = find_vchannel_locked(channel) != nullptr;
  ReleaseSRWLockShared(&g_wts_extra_lock);
  if (!ok) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  return TRUE;
}

WTSAPI BOOL WINAPI WTSVirtualChannelPurgeOutput(HANDLE channel)
{
  AcquireSRWLockShared(&g_wts_extra_lock);
  BOOL ok = find_vchannel_locked(channel) != nullptr;
  ReleaseSRWLockShared(&g_wts_extra_lock);
  if (!ok) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  return TRUE;
}

WTSAPI BOOL WINAPI WTSVirtualChannelQuery(
  HANDLE channel, DWORD info_class, PVOID *buffer, DWORD *returned)
{
  if (buffer) {
    *buffer = nullptr;
  }
  if (returned) {
    *returned = 0;
  }
  if (!buffer || !returned) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_wts_extra_lock);
  BOOL ok = find_vchannel_locked(channel) != nullptr;
  ReleaseSRWLockShared(&g_wts_extra_lock);
  if (!ok) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  SetLastError(ERROR_INVALID_PARAMETER);
  return FALSE;
}

WTSAPI BOOL WINAPI WTSVirtualChannelRead(
  HANDLE channel, ULONG timeout, PCHAR buffer, ULONG size, PULONG read_bytes)
{
  if (read_bytes) {
    *read_bytes = 0;
  }
  if (!read_bytes || (size && !buffer)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_wts_extra_lock);
  BOOL ok = find_vchannel_locked(channel) != nullptr;
  ReleaseSRWLockShared(&g_wts_extra_lock);
  if (!ok) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  return TRUE;
}

WTSAPI BOOL WINAPI WTSVirtualChannelWrite(
  HANDLE channel, PCHAR buffer, ULONG length, PULONG written)
{
  if (written) {
    *written = 0;
  }
  if (!written || (length && !buffer)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  AcquireSRWLockShared(&g_wts_extra_lock);
  BOOL ok = find_vchannel_locked(channel) != nullptr;
  ReleaseSRWLockShared(&g_wts_extra_lock);
  if (!ok) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  *written = length;
  return TRUE;
}

static bool cloud_handle_valid(HANDLE h)
{
  if (!h || h == INVALID_HANDLE_VALUE) {
    return false;
  }
  bool ok = false;
  AcquireSRWLockShared(&g_wts_extra_lock);
  for (WTS_CLOUD_HANDLE *cur = g_cloud_handles; cur; cur = cur->Next) {
    if ((HANDLE)cur == h && cur->Magic == WTS_CLOUD_MAGIC) {
      ok = true;
      break;
    }
  }
  ReleaseSRWLockShared(&g_wts_extra_lock);
  return ok;
}

WTSAPI HANDLE WINAPI WTSCloudAuthOpen(const GUID *activity_id)
{
  WTS_CLOUD_HANDLE *h = LocalAlloc(LPTR, sizeof(*h));
  if (!h) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return nullptr;
  }
  h->Magic = WTS_CLOUD_MAGIC;
  if (activity_id) {
    h->ActivityId = *activity_id;
  }
  AcquireSRWLockExclusive(&g_wts_extra_lock);
  h->Next = g_cloud_handles;
  g_cloud_handles = h;
  ReleaseSRWLockExclusive(&g_wts_extra_lock);
  return (HANDLE)h;
}

WTSAPI void WINAPI WTSCloudAuthClose(HANDLE handle)
{
  if (!handle || handle == INVALID_HANDLE_VALUE) {
    return;
  }
  WTS_CLOUD_HANDLE *removed = nullptr;
  AcquireSRWLockExclusive(&g_wts_extra_lock);
  for (WTS_CLOUD_HANDLE **p = &g_cloud_handles; *p; p = &(*p)->Next) {
    if ((HANDLE)*p == handle) {
      removed = *p;
      *p = removed->Next;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_wts_extra_lock);
  if (removed) {
    removed->Magic = 0;
    LocalFree(removed);
  }
}

WTSAPI BOOL WINAPI WTSCloudAuthGetServerNonce(HANDLE handle, PWSTR *nonce)
{
  if (!nonce) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *nonce = nullptr;
  if (!cloud_handle_valid(handle)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  SetLastError(ERROR_NO_SUCH_LOGON_SESSION);
  return FALSE;
}

WTSAPI BOOL WINAPI WTSCloudAuthConvertAssertionToSerializedUserCredential(
  HANDLE handle, PCSTR assertion, ULONG assertion_len, PCWSTR resource,
  PVOID *credential)
{
  if (credential) {
    *credential = nullptr;
  }
  if (!cloud_handle_valid(handle)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!assertion || !assertion_len || !credential) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  SetLastError(ERROR_NO_SUCH_LOGON_SESSION);
  return FALSE;
}

WTSAPI BOOL WINAPI WTSCloudAuthDuplicateSerializedUserCredential(
  PVOID src, PVOID *dst)
{
  if (!src || !dst) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *dst = nullptr;
  SetLastError(ERROR_INVALID_HANDLE);
  return FALSE;
}

WTSAPI BOOL WINAPI WTSCloudAuthNetworkLogonWithSerializedCredential(
  HANDLE handle, PVOID credential, PHANDLE token)
{
  if (token) {
    *token = nullptr;
  }
  if (!cloud_handle_valid(handle)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!credential || !token) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  SetLastError(ERROR_LOGON_FAILURE);
  return FALSE;
}
