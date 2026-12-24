/*
 * lan manager functions for a standalone machine.
 *
 * mime has no network stack, so there is no server service sharing folders
 * and no remote machine to reach. the machine is in the default workgroup,
 * as Windows setup leaves it.
 */
#include <mime/nt.h>
#include <mime/ntrtl.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winsvc.h>

DECLSPEC_IMPORT BOOL WINAPI GetUserNameW(LPWSTR buffer, LPDWORD size);
DECLSPEC_IMPORT BOOL WINAPI GetFileSecurityW(
  LPCWSTR file_name, DWORD requested_info, PVOID sd, DWORD length,
  LPDWORD length_needed);
DECLSPEC_IMPORT BOOL WINAPI SetFileSecurityW(
  LPCWSTR file_name, DWORD sec_info, PVOID sd);

#define NETAPI DECLSPEC_EXPORT

typedef DWORD NET_API_STATUS;
typedef WCHAR *LMSTR;
typedef const WCHAR *LMCSTR;

#define NERR_Success 0
#define NERR_ServerNotStarted 2114
#define MAX_PREFERRED_LENGTH ((DWORD)-1)

typedef enum _NETSETUP_JOIN_STATUS {
    NetSetupUnknownStatus,
    NetSetupUnjoined,
    NetSetupWorkgroupName,
    NetSetupDomainName,
} NETSETUP_JOIN_STATUS, *PNETSETUP_JOIN_STATUS;

NETAPI NET_API_STATUS WINAPI NetApiBufferAllocate(DWORD size, LPVOID *buffer)
{
    if (!buffer)
        return ERROR_INVALID_PARAMETER;
    *buffer = LocalAlloc(LMEM_FIXED, size);
    return *buffer ? NERR_Success : ERROR_NOT_ENOUGH_MEMORY;
}

NETAPI NET_API_STATUS WINAPI NetApiBufferFree(LPVOID buffer)
{
    if (buffer)
        LocalFree(buffer);
    return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetApiBufferReallocate(LPVOID old, DWORD size, LPVOID *buffer)
{
    if (!buffer)
        return ERROR_INVALID_PARAMETER;
    if (!size) {
        NetApiBufferFree(old);
        *buffer = nullptr;
        return NERR_Success;
    }
    LPVOID p = old ? LocalReAlloc(old, size, LMEM_MOVEABLE) : LocalAlloc(LMEM_FIXED, size);
    if (!p)
        return ERROR_NOT_ENOUGH_MEMORY;
    *buffer = p;
    return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetApiBufferSize(LPVOID buffer, LPDWORD size)
{
    if (!buffer || !size)
        return ERROR_INVALID_PARAMETER;
    *size = (DWORD)LocalSize(buffer);
    return NERR_Success;
}

static BOOL local_server(LMCSTR server)
{
    if (!server || !*server)
        return TRUE;
    while (*server == L'\\')
        server++;
    WCHAR computer[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD n = RTL_NUMBER_OF(computer);
    return !_wcsicmp(server, L".") || !_wcsicmp(server, L"localhost") ||
           (GetComputerNameW(computer, &n) && !_wcsicmp(server, computer));
}

/* the workstation calls live in wkscli.dll, which netapi32 loads at the first of them, as Windows does. */
static HMODULE g_wkscli;

static FARPROC wkscli_function(const char *name, DWORD *error)
{
    *error = NERR_Success;
    HMODULE module = g_wkscli;
    if (!module) {
        module = LoadLibraryExW(L"wkscli.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) {
            *error = GetLastError();
            return nullptr;
        }
        if (InterlockedCompareExchangePointer((PVOID volatile *)&g_wkscli, module, nullptr))
            FreeLibrary(module);
        module = g_wkscli;
    }
    FARPROC function = GetProcAddress(module, name);
    if (!function)
        *error = GetLastError();
    return function;
}

NETAPI NET_API_STATUS WINAPI NetGetJoinInformation(LPCWSTR server, LPWSTR *name, PNETSETUP_JOIN_STATUS type)
{
    DWORD error;
    NET_API_STATUS(WINAPI * function)(LPCWSTR, LPWSTR *, PNETSETUP_JOIN_STATUS) =
        (void *)wkscli_function("NetGetJoinInformation", &error);
    return function ? function(server, name, type) : error;
}

NETAPI NET_API_STATUS WINAPI NetWkstaGetInfo(LMSTR server, DWORD level, LPBYTE *buffer)
{
    DWORD error;
    NET_API_STATUS(WINAPI * function)(LMSTR, DWORD, LPBYTE *) = (void *)wkscli_function("NetWkstaGetInfo", &error);
    return function ? function(server, level, buffer) : error;
}

NETAPI NET_API_STATUS WINAPI NetWkstaUserGetInfo(LMSTR reserved, DWORD level, LPBYTE *buffer)
{
    DWORD error;
    NET_API_STATUS(WINAPI * function)(LMSTR, DWORD, LPBYTE *) = (void *)wkscli_function("NetWkstaUserGetInfo", &error);
    return function ? function(reserved, level, buffer) : error;
}

/* the server service is not running, and other machines cannot be reached. */
NETAPI NET_API_STATUS WINAPI NetShareEnum(LMSTR server, DWORD level, LPBYTE *buffer, DWORD max_length,
                                          LPDWORD read, LPDWORD total, LPDWORD resume)
{
    if (level != 0 && level != 1 && level != 2 && level != 502 && level != 503)
        return ERROR_INVALID_LEVEL;
    if (!buffer || !read || !total)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    *read = 0;
    *total = 0;
    return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

/* the server service answers for the machine, and it is not running. */
NETAPI NET_API_STATUS WINAPI NetServerGetInfo(LMSTR server, DWORD level, LPBYTE *buffer)
{
    switch (level) {
    case 100:
    case 101:
    case 102:
    case 402:
    case 403:
    case 502:
    case 503:
    case 599:
    case 1005:
    case 1010:
    case 1016:
    case 1017:
    case 1018:
    case 1107:
    case 1501:
    case 1502:
    case 1503:
    case 1506:
    case 1509:
    case 1510:
    case 1511:
    case 1512:
    case 1513:
    case 1514:
    case 1515:
    case 1516:
    case 1518:
    case 1523:
    case 1528:
    case 1529:
    case 1530:
    case 1533:
    case 1534:
    case 1535:
    case 1536:
    case 1538:
    case 1539:
    case 1540:
    case 1541:
    case 1542:
    case 1543:
    case 1544:
    case 1545:
    case 1546:
    case 1547:
    case 1548:
    case 1549:
    case 1550:
    case 1552:
    case 1553:
    case 1554:
    case 1555:
    case 1556:
        break;
    default:
        return ERROR_INVALID_LEVEL;
    }
    if (!buffer)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetShareAdd(LMSTR server, DWORD level, LPBYTE buffer, LPDWORD parameter)
{
    if (parameter)
        *parameter = 0;
    if (level != 2 && level != 502 && level != 503)
        return ERROR_INVALID_LEVEL;
    if (!buffer)
        return ERROR_INVALID_PARAMETER;
    return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

/*
 * the server and workstation services that these calls belong to are not running. the answers are the ones of a
 * machine that has no connection, session, open remote file or share, and of a computer that is not the primary
 * domain controller of a domain, which the groups belong to.
 */
#define NERR_UseNotFound 2250
#define NERR_DeviceNotShared 2311
#define NERR_ClientNameNotFound 2312
#define NERR_FileIdNotFound 2314
#define NERR_NotPrimary 2226

NETAPI NET_API_STATUS WINAPI NetUseEnum(LMSTR server, DWORD level, LPBYTE *buffer, DWORD max_length, LPDWORD read,
                                        LPDWORD total, LPDWORD resume)
{
    if (level > 2)
        return ERROR_INVALID_LEVEL;
    if (!buffer || !read || !total)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    *read = 0;
    *total = 0;
    return local_server(server) ? NERR_Success : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetUseGetInfo(LMSTR server, LMSTR name, DWORD level, LPBYTE *buffer)
{
    if (level > 2)
        return ERROR_INVALID_LEVEL;
    if (!name || !buffer)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    return local_server(server) ? NERR_UseNotFound : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetShareCheck(LMSTR server, LMSTR device, LPDWORD type)
{
    if (!device || !type)
        return ERROR_INVALID_PARAMETER;
    *type = 0;
    return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetSessionEnum(LMSTR server, LMSTR client, LMSTR user, DWORD level, LPBYTE *buffer,
                                            DWORD max_length, LPDWORD read, LPDWORD total, LPDWORD resume)
{
    if (level != 0 && level != 1 && level != 2 && level != 10 && level != 502)
        return ERROR_INVALID_LEVEL;
    if (!buffer || !read || !total)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    *read = 0;
    *total = 0;
    return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetSessionGetInfo(LMSTR server, LMSTR client, LMSTR user, DWORD level, LPBYTE *buffer)
{
    if (level != 0 && level != 1 && level != 2 && level != 10 && level != 502)
        return ERROR_INVALID_LEVEL;
    if (!client || !user || !buffer)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetSessionDel(LMSTR server, LMSTR client, LMSTR user)
{
    return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetFileEnum(LMSTR server, LMSTR base, LMSTR user, DWORD level, LPBYTE *buffer,
                                         DWORD max_length, LPDWORD read, LPDWORD total, ULONG_PTR *resume)
{
    if (level != 2 && level != 3)
        return ERROR_INVALID_LEVEL;
    if (!buffer || !read || !total)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    *read = 0;
    *total = 0;
    return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetFileGetInfo(LMSTR server, DWORD id, DWORD level, LPBYTE *buffer)
{
    if (level != 2 && level != 3)
        return ERROR_INVALID_LEVEL;
    if (!buffer)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetFileClose(LMSTR server, DWORD id)
{
    return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetConnectionEnum(LMSTR server, LMSTR qualifier, DWORD level, LPBYTE *buffer,
                                               DWORD max_length, LPDWORD read, LPDWORD total, LPDWORD resume)
{
    if (level != 0 && level != 1)
        return ERROR_INVALID_LEVEL;
    if (!qualifier || !buffer || !read || !total)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    *read = 0;
    *total = 0;
    return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetGroupEnum(LPCWSTR server, DWORD level, LPBYTE *buffer, DWORD max_length, LPDWORD read,
                                          LPDWORD total, ULONG_PTR *resume)
{
    if (level != 0 && level != 1 && level != 2 && level != 3)
        return ERROR_INVALID_LEVEL;
    if (!buffer || !read || !total)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    *read = 0;
    *total = 0;
    return local_server(server) ? NERR_NotPrimary : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetGroupGetInfo(LPCWSTR server, LPCWSTR group, DWORD level, LPBYTE *buffer)
{
    if (level != 0 && level != 1 && level != 2 && level != 3)
        return ERROR_INVALID_LEVEL;
    if (!group || !buffer)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    return local_server(server) ? NERR_NotPrimary : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetGroupAdd(LPCWSTR server, DWORD level, LPBYTE buffer, LPDWORD parameter)
{
    if (parameter)
        *parameter = 0;
    if (level != 0 && level != 1 && level != 2)
        return ERROR_INVALID_LEVEL;
    if (!buffer)
        return ERROR_INVALID_PARAMETER;
    return local_server(server) ? NERR_NotPrimary : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetGroupDel(LPCWSTR server, LPCWSTR group)
{
    if (!group)
        return ERROR_INVALID_PARAMETER;
    return local_server(server) ? NERR_NotPrimary : ERROR_BAD_NETPATH;
}

/*
 * the validation of a password against the account policy of the machine, which windows asks the security accounts
 * manager for. a standalone machine's policy is the default of a client: no minimum length, no complexity rule, no
 * history, no lockout, and passwords last 42 days.
 */
#define NERR_PasswordExpired 2242
#define NERR_PasswordHistConflict 2244
#define NERR_PasswordTooShort 2245
#define NERR_PasswordTooRecent 2246
#define NERR_PasswordTooLong 2202
#define NERR_PasswordNotComplexEnough 2203
#define NERR_PasswordMustChange 2701
#define NERR_AccountLockedOut 2702

#define NET_VALIDATE_PASSWORD_LAST_SET 0x1
#define NET_VALIDATE_BAD_PASSWORD_TIME 0x2
#define NET_VALIDATE_LOCKOUT_TIME 0x4
#define NET_VALIDATE_BAD_PASSWORD_COUNT 0x8
#define NET_VALIDATE_PASSWORD_HISTORY_LENGTH 0x10
#define NET_VALIDATE_PASSWORD_HISTORY 0x20

#define POLICY_MIN_LENGTH 0
#define POLICY_COMPLEX FALSE
#define POLICY_MAX_AGE_100NS (42LL * 24 * 3600 * 10000000LL)
#define POLICY_MIN_AGE_100NS 0LL
#define POLICY_LOCKOUT_THRESHOLD 0
#define PASSWORD_LENGTH_LIMIT 256

typedef struct PW_HASH {
    ULONG Length;
    LPBYTE Hash;
} PW_HASH;

typedef struct PW_PERSISTED {
    ULONG PresentFields;
    FILETIME PasswordLastSet, BadPasswordTime, LockoutTime;
    ULONG BadPasswordCount;
    ULONG PasswordHistoryLength;
    PW_HASH *PasswordHistory;
} PW_PERSISTED;

typedef struct PW_AUTH {
    PW_PERSISTED Persisted;
    BOOLEAN PasswordMatched;
} PW_AUTH;

typedef struct PW_CHANGE {
    PW_PERSISTED Persisted;
    LPWSTR ClearPassword;
    LPWSTR UserAccountName;
    PW_HASH HashedPassword;
    BOOLEAN PasswordMatch;
} PW_CHANGE;

typedef struct PW_RESET {
    PW_PERSISTED Persisted;
    LPWSTR ClearPassword;
    LPWSTR UserAccountName;
    PW_HASH HashedPassword;
    BOOLEAN PasswordMustChangeAtNextLogon;
    BOOLEAN ClearLockout;
} PW_RESET;

typedef struct PW_OUTPUT {
    PW_PERSISTED Persisted;
    NET_API_STATUS ValidationStatus;
} PW_OUTPUT;

static LONGLONG file_time_value(FILETIME t)
{
    return (LONGLONG)t.dwHighDateTime << 32 | t.dwLowDateTime;
}

/* the classes of characters a complex password draws on: upper, lower, digit and the rest. */
static int character_classes(const WCHAR *p)
{
    int upper = 0, lower = 0, digit = 0, other = 0;
    for (; *p; p++) {
        if (*p >= 'A' && *p <= 'Z')
            upper = 1;
        else if (*p >= 'a' && *p <= 'z')
            lower = 1;
        else if (*p >= '0' && *p <= '9')
            digit = 1;
        else
            other = 1;
    }
    return upper + lower + digit + other;
}

static BOOL contains_name(const WCHAR *password, const WCHAR *name)
{
    if (!name || wcslen(name) < 3)
        return FALSE;
    SIZE_T n = wcslen(name);
    for (const WCHAR *p = password; *p; p++)
        if (!_wcsnicmp(p, name, n))
            return TRUE;
    return FALSE;
}

static NET_API_STATUS check_new_password(const WCHAR *password, const WCHAR *account)
{
    SIZE_T length = password ? wcslen(password) : 0;
    if (length > PASSWORD_LENGTH_LIMIT)
        return NERR_PasswordTooLong;
    if (length < POLICY_MIN_LENGTH)
        return NERR_PasswordTooShort;
    if (POLICY_COMPLEX && (length < 6 || character_classes(password) < 3 || contains_name(password, account)))
        return NERR_PasswordNotComplexEnough;
    return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetValidatePasswordPolicy(LPCWSTR server, LPVOID qualifier, int type, LPVOID input, LPVOID *output)
{
    if (!output)
        return ERROR_INVALID_PARAMETER;
    *output = nullptr;
    if (qualifier || type < 1 || type > 3 || !input)
        return ERROR_INVALID_PARAMETER;
    if (!local_server(server))
        return ERROR_BAD_NETPATH;
    PW_OUTPUT *out = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, sizeof(PW_OUTPUT));
    if (!out)
        return ERROR_NOT_ENOUGH_MEMORY;
    PW_PERSISTED *fields = (PW_PERSISTED *)input;
    out->Persisted = *fields;
    out->Persisted.PasswordHistory = nullptr;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    ULONG present = fields->PresentFields;
    NET_API_STATUS status = NERR_Success;
    /* an account is locked out until the lockout time passes, and a password that is too old must change. */
    BOOL locked = (present & NET_VALIDATE_LOCKOUT_TIME) && file_time_value(fields->LockoutTime) && POLICY_LOCKOUT_THRESHOLD &&
                  fields->BadPasswordCount >= POLICY_LOCKOUT_THRESHOLD;
    BOOL expired = (present & NET_VALIDATE_PASSWORD_LAST_SET) && file_time_value(fields->PasswordLastSet) &&
                   file_time_value(now) - file_time_value(fields->PasswordLastSet) > POLICY_MAX_AGE_100NS;
    if (type == 1) {
        PW_AUTH *auth = (PW_AUTH *)input;
        if (locked) {
            status = NERR_AccountLockedOut;
        } else if (!auth->PasswordMatched) {
            out->Persisted.BadPasswordCount = fields->BadPasswordCount + 1;
            out->Persisted.BadPasswordTime = now;
            out->Persisted.PresentFields |= NET_VALIDATE_BAD_PASSWORD_TIME | NET_VALIDATE_BAD_PASSWORD_COUNT;
            if (POLICY_LOCKOUT_THRESHOLD && out->Persisted.BadPasswordCount >= POLICY_LOCKOUT_THRESHOLD) {
                out->Persisted.LockoutTime = now;
                out->Persisted.PresentFields |= NET_VALIDATE_LOCKOUT_TIME;
            }
        } else if (expired) {
            status = NERR_PasswordMustChange;
        } else {
            out->Persisted.BadPasswordCount = 0;
            out->Persisted.PresentFields |= NET_VALIDATE_BAD_PASSWORD_COUNT;
        }
    } else if (type == 2) {
        PW_CHANGE *change = (PW_CHANGE *)input;
        if (locked) {
            status = NERR_AccountLockedOut;
        } else if (!change->PasswordMatch) {
            out->Persisted.BadPasswordCount = fields->BadPasswordCount + 1;
            out->Persisted.BadPasswordTime = now;
            out->Persisted.PresentFields |= NET_VALIDATE_BAD_PASSWORD_TIME | NET_VALIDATE_BAD_PASSWORD_COUNT;
            status = ERROR_INVALID_PASSWORD;
        } else if ((present & NET_VALIDATE_PASSWORD_LAST_SET) && file_time_value(fields->PasswordLastSet) &&
                   file_time_value(now) - file_time_value(fields->PasswordLastSet) < POLICY_MIN_AGE_100NS) {
            status = NERR_PasswordTooRecent;
        } else {
            status = check_new_password(change->ClearPassword, change->UserAccountName);
        }
        if (status == NERR_Success) {
            out->Persisted.PasswordLastSet = now;
            out->Persisted.BadPasswordCount = 0;
            out->Persisted.PresentFields |= NET_VALIDATE_PASSWORD_LAST_SET | NET_VALIDATE_BAD_PASSWORD_COUNT;
        }
    } else {
        PW_RESET *reset = (PW_RESET *)input;
        status = check_new_password(reset->ClearPassword, reset->UserAccountName);
        if (status == NERR_Success) {
            out->Persisted.PasswordLastSet = now;
            out->Persisted.PresentFields |= NET_VALIDATE_PASSWORD_LAST_SET;
            if (reset->ClearLockout) {
                memset(&out->Persisted.LockoutTime, 0, sizeof(FILETIME));
                out->Persisted.BadPasswordCount = 0;
                out->Persisted.PresentFields |= NET_VALIDATE_LOCKOUT_TIME | NET_VALIDATE_BAD_PASSWORD_COUNT;
            }
            if (reset->PasswordMustChangeAtNextLogon)
                memset(&out->Persisted.PasswordLastSet, 0, sizeof(FILETIME));
        }
    }
    out->ValidationStatus = status;
    *output = out;
    return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetValidatePasswordPolicyFree(LPVOID *output)
{
  if (!output)
    return ERROR_INVALID_PARAMETER;
  if (*output && LocalFree(*output))
    return ERROR_INVALID_PARAMETER;
  *output = nullptr;
  return NERR_Success;
}

#define NERR_BufTooSmall_ 2123
#define NERR_ServiceNotInstalled_ 2184
#define NERR_InvalidWorkgroupName_ 2691
#define NERR_SetupNotJoined_ 2692
#define NERR_SetupAlreadyJoined_ 2691
#define NERR_NameNotFound_ 2273
#define NERR_AlreadyExists_ 2276
#define NERR_NoRoom_ 2105
#define NERR_WkstaNotStarted_ 2138
#define NERR_NotLocalDomain_ 2320
#define ERROR_NO_SUCH_DOMAIN_ 1355

#define SUPPORTS_REMOTE_ADMIN_PROTOCOL_ 0x00000002u
#define SUPPORTS_RPC_ 0x00000004u
#define SUPPORTS_SAM_PROTOCOL_ 0x00000008u
#define SUPPORTS_UNICODE_ 0x00000010u
#define SUPPORTS_LOCAL_ 0x00000020u

NETAPI NET_API_STATUS WINAPI NetapipBufferAllocate(DWORD size, LPVOID *buffer)
{
  return NetApiBufferAllocate(size, buffer);
}

static BOOL is_illegal_net_char(WCHAR c)
{
  return c < 0x20 || wcschr(L"\"/\\[]:|<>+=;,?*", c) != nullptr;
}

NETAPI BOOL WINAPI NetpIsUncComputerNameValid(LPCWSTR computer_name)
{
  if (!computer_name || computer_name[0] != L'\\' || computer_name[1] != L'\\')
    return FALSE;

  const WCHAR *name = computer_name + 2;
  SIZE_T len = wcslen(name);
  if (!len || len > 255)
    return FALSE;

  for (SIZE_T i = 0; i < len; i++) {
    if (is_illegal_net_char(name[i]))
      return FALSE;
  }
  return TRUE;
}

NETAPI NET_API_STATUS WINAPI NetpIsRemote(
  LPWSTR computer_name, LPDWORD local_or_remote, LPWSTR canonical_name,
  DWORD max_name_len, DWORD flags)
{
  if (!local_or_remote)
    return ERROR_INVALID_PARAMETER;

  WCHAR local_comp[MAX_COMPUTERNAME_LENGTH + 1];
  DWORD comp_len = RTL_NUMBER_OF(local_comp);
  if (!GetComputerNameW(local_comp, &comp_len)) {
    local_comp[0] = L'P';
    local_comp[1] = L'C';
    local_comp[2] = 0;
  }

  const WCHAR *target = local_comp;
  BOOL is_local = TRUE;

  if (computer_name && *computer_name) {
    const WCHAR *p = computer_name;
    if (p[0] == L'\\' && p[1] == L'\\')
      p += 2;
    else if (p[0] == L'\\')
      return ERROR_INVALID_NAME;

    if (!*p)
      return ERROR_INVALID_NAME;
    for (const WCHAR *q = p; *q; q++) {
      if (is_illegal_net_char(*q))
        return ERROR_INVALID_NAME;
    }

    is_local = local_server(computer_name);
    target = is_local ? local_comp : p;
  }

  *local_or_remote = is_local ? 0 : 1;

  if (canonical_name) {
    BOOL no_prefix = (flags & 1) != 0;
    SIZE_T needed = wcslen(target) + (no_prefix ? 1 : 3);
    if (max_name_len < needed)
      return NERR_BufTooSmall_;
    if (no_prefix)
      _snwprintf(canonical_name, max_name_len, L"%ls", target);
    else
      _snwprintf(canonical_name, max_name_len, L"\\\\%ls", target);
  }

  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetRemoteComputerSupports(
  LPCWSTR unc_server, DWORD options_wanted, LPDWORD options_supported)
{
  if (!options_wanted || !options_supported)
    return ERROR_INVALID_PARAMETER;
  *options_supported = 0;
  if (!local_server(unc_server))
    return ERROR_BAD_NETPATH;

  DWORD mask = SUPPORTS_REMOTE_ADMIN_PROTOCOL_ | SUPPORTS_RPC_ |
               SUPPORTS_SAM_PROTOCOL_ | SUPPORTS_UNICODE_ | SUPPORTS_LOCAL_;
  *options_supported = options_wanted & mask;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetpwNameValidate(
  LPCWSTR name, DWORD name_type, DWORD flags)
{
  if (!name || name_type < 1 || name_type > 13)
    return ERROR_INVALID_PARAMETER;

  SIZE_T len = wcslen(name);
  if (name_type == 2 || name_type == 12)
    return len <= 256 ? NERR_Success : ERROR_INVALID_NAME;

  if (!len)
    return ERROR_INVALID_NAME;

  SIZE_T max_len = 256;
  switch (name_type) {
  case 4:
  case 6:
  case 8:
  case 10:
  case 11:
  case 13:
    max_len = 255;
    break;
  case 9:
    max_len = 80;
    break;
  default:
    max_len = 256;
    break;
  }

  if (len > max_len)
    return ERROR_INVALID_NAME;

  BOOL has_non_dot_space = FALSE;
  for (SIZE_T i = 0; i < len; i++) {
    WCHAR c = name[i];
    if (c < 0x20)
      return ERROR_INVALID_NAME;
    if (name_type != 7 && wcschr(L"\"/\\[]:|<>+=;,?*", c)) {
      if (!(name_type == 11 && c == L'*' && i == len - 1))
        return ERROR_INVALID_NAME;
    }
    if (c != L'.' && c != L' ')
      has_non_dot_space = TRUE;
  }

  return has_non_dot_space ? NERR_Success : ERROR_INVALID_NAME;
}

NETAPI NET_API_STATUS WINAPI NetpwNameCanonicalize(
  LPCWSTR name, LPWSTR outbuf, DWORD outbuf_len, DWORD name_type, DWORD flags)
{
  if (!name || !outbuf)
    return ERROR_INVALID_PARAMETER;

  NET_API_STATUS st = NetpwNameValidate(name, name_type, flags);
  if (st != NERR_Success)
    return st;

  SIZE_T len = wcslen(name);
  SIZE_T bytes = (len + 1) * sizeof(WCHAR);
  if (outbuf_len < bytes)
    return NERR_BufTooSmall_;

  BOOL upper = (flags & 1) == 0 && name_type != 2 && name_type != 12 &&
               name_type != 1;
  for (SIZE_T i = 0; i < len; i++) {
    WCHAR c = name[i];
    if (upper && c >= L'a' && c <= L'z')
      c = (WCHAR)(c - L'a' + L'A');
    outbuf[i] = c;
  }
  outbuf[len] = 0;
  return NERR_Success;
}

NETAPI LONG WINAPI NetpwNameCompare(
  LPCWSTR name1, LPCWSTR name2, DWORD name_type, DWORD flags)
{
  if (!name1 || !name2)
    return name1 == name2 ? 0 : (name1 ? 1 : -1);
  if (name_type == 2 || name_type == 12)
    return wcscmp(name1, name2);
  return _wcsicmp(name1, name2);
}

#define ITYPE_UNC_ 0x1000u
#define ITYPE_UNC_COMPNAME_ 0x1010u
#define ITYPE_UNC_SYS_PIPE_ 0x1040u
#define ITYPE_UNC_SYS_MAILSLOT_ 0x1050u
#define ITYPE_PATH_ABSND_ 0x2004u
#define ITYPE_PATH_ABSD_ 0x2006u
#define ITYPE_PATH_RELND_ 0x2008u
#define ITYPE_PATH_RELD_ 0x200au
#define ITYPE_DEVICE_DISK_ 0x4010u
#define ITYPE_DEVICE_LPT_ 0x4020u
#define ITYPE_DEVICE_COM_ 0x4030u
#define ITYPE_DEVICE_NUL_ 0x4080u

NETAPI NET_API_STATUS WINAPI NetpwPathType(
  LPCWSTR path_name, LPDWORD path_type, DWORD flags)
{
  if (!path_name || !path_type || !*path_name)
    return ERROR_INVALID_PARAMETER;

  SIZE_T len = wcslen(path_name);
  if ((path_name[0] == L'\\' || path_name[0] == L'/') &&
      (path_name[1] == L'\\' || path_name[1] == L'/')) {
    const WCHAR *p = path_name + 2;
    if (!*p || *p == L'\\' || *p == L'/')
      return ERROR_INVALID_NAME;
    const WCHAR *sep = p;
    while (*sep && *sep != L'\\' && *sep != L'/')
      sep++;
    if (!*sep) {
      *path_type = ITYPE_UNC_COMPNAME_;
      return NERR_Success;
    }
    const WCHAR *share = sep + 1;
    if (!_wcsnicmp(share, L"PIPE", 4) &&
        (share[4] == 0 || share[4] == L'\\' || share[4] == L'/'))
      *path_type = ITYPE_UNC_SYS_PIPE_;
    else if (!_wcsnicmp(share, L"MAILSLOT", 8) &&
             (share[8] == 0 || share[8] == L'\\' || share[8] == L'/'))
      *path_type = ITYPE_UNC_SYS_MAILSLOT_;
    else
      *path_type = ITYPE_UNC_;
    return NERR_Success;
  }

  BOOL has_drive = len >= 2 &&
                   ((path_name[0] >= L'A' && path_name[0] <= L'Z') ||
                    (path_name[0] >= L'a' && path_name[0] <= L'z')) &&
                   path_name[1] == L':';
  if (has_drive) {
    if (len == 2)
      *path_type = ITYPE_DEVICE_DISK_;
    else if (path_name[2] == L'\\' || path_name[2] == L'/')
      *path_type = ITYPE_PATH_ABSD_;
    else
      *path_type = ITYPE_PATH_RELD_;
    return NERR_Success;
  }

  if (!_wcsicmp(path_name, L"NUL")) {
    *path_type = ITYPE_DEVICE_NUL_;
    return NERR_Success;
  }
  if (!_wcsnicmp(path_name, L"LPT", 3) && len == 4 &&
      path_name[3] >= L'1' && path_name[3] <= L'9') {
    *path_type = ITYPE_DEVICE_LPT_;
    return NERR_Success;
  }
  if (!_wcsnicmp(path_name, L"COM", 3) && len == 4 &&
      path_name[3] >= L'1' && path_name[3] <= L'9') {
    *path_type = ITYPE_DEVICE_COM_;
    return NERR_Success;
  }

  if (path_name[0] == L'\\' || path_name[0] == L'/')
    *path_type = ITYPE_PATH_ABSND_;
  else
    *path_type = ITYPE_PATH_RELND_;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetpwPathCanonicalize(
  LPCWSTR path_name, LPWSTR outbuf, DWORD outbuf_len, LPCWSTR prefix,
  LPDWORD path_type, DWORD flags)
{
  if (!path_name || !outbuf || !path_type)
    return ERROR_INVALID_PARAMETER;

  WCHAR work[520];
  SIZE_T pos = 0;

  if (prefix && *prefix && path_name[0] != L'\\' && path_name[0] != L'/' &&
      !(path_name[0] && path_name[1] == L':')) {
    SIZE_T plen = wcslen(prefix);
    if (plen + 2 >= RTL_NUMBER_OF(work))
      return ERROR_INVALID_NAME;
    for (SIZE_T i = 0; i < plen; i++)
      work[pos++] = prefix[i] == L'/' ? L'\\' : prefix[i];
    if (pos && work[pos - 1] != L'\\')
      work[pos++] = L'\\';
  }

  SIZE_T nlen = wcslen(path_name);
  if (pos + nlen + 1 >= RTL_NUMBER_OF(work))
    return ERROR_INVALID_NAME;
  for (SIZE_T i = 0; i < nlen; i++)
    work[pos++] = path_name[i] == L'/' ? L'\\' : path_name[i];
  work[pos] = 0;

  DWORD type = 0;
  NET_API_STATUS st = NetpwPathType(work, &type, flags);
  if (st != NERR_Success)
    return st;

  SIZE_T bytes = (pos + 1) * sizeof(WCHAR);
  if (outbuf_len < bytes)
    return NERR_BufTooSmall_;

  memcpy(outbuf, work, bytes);
  *path_type = type;
  return NERR_Success;
}

NETAPI LONG WINAPI NetpwPathCompare(
  LPCWSTR path1, LPCWSTR path2, DWORD path_type, DWORD flags)
{
  if (!path1 || !path2)
    return path1 == path2 ? 0 : (path1 ? 1 : -1);

  WCHAR b1[520], b2[520];
  DWORD t1 = 0, t2 = 0;
  if (NetpwPathCanonicalize(path1, b1, sizeof(b1), nullptr, &t1, flags) !=
          NERR_Success ||
      NetpwPathCanonicalize(path2, b2, sizeof(b2), nullptr, &t2, flags) !=
          NERR_Success)
    return _wcsicmp(path1, path2);

  return _wcsicmp(b1, b2);
}

typedef struct TIME_OF_DAY_INFO_ {
  DWORD tod_elapsedt;
  DWORD tod_msecs;
  DWORD tod_hours;
  DWORD tod_mins;
  DWORD tod_secs;
  DWORD tod_hunds;
  LONG tod_timezone;
  DWORD tod_tinterval;
  DWORD tod_day;
  DWORD tod_month;
  DWORD tod_year;
  DWORD tod_weekday;
} TIME_OF_DAY_INFO_;

NETAPI NET_API_STATUS WINAPI NetRemoteTOD(
  LPCWSTR unc_server, LPBYTE *buffer_ptr)
{
  if (!buffer_ptr)
    return ERROR_INVALID_PARAMETER;
  *buffer_ptr = nullptr;
  if (!local_server(unc_server))
    return ERROR_BAD_NETPATH;

  TIME_OF_DAY_INFO_ *tod = nullptr;
  NET_API_STATUS st = NetApiBufferAllocate(sizeof(*tod), (LPVOID *)&tod);
  if (st != NERR_Success)
    return st;

  SYSTEMTIME stime;
  GetSystemTime(&stime);
  FILETIME ft;
  GetSystemTimeAsFileTime(&ft);
  ULONGLONG ticks = ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
  ULONGLONG unix_sec = 0;
  if (ticks >= 116444736000000000ULL)
    unix_sec = (ticks - 116444736000000000ULL) / 10000000ULL;

  TIME_ZONE_INFORMATION tzi;
  memset(&tzi, 0, sizeof(tzi));
  DWORD tz_state = GetTimeZoneInformation(&tzi);
  LONG tz_bias = tzi.Bias;
  if (tz_state == TIME_ZONE_ID_DAYLIGHT)
    tz_bias += tzi.DaylightBias;
  else if (tz_state == TIME_ZONE_ID_STANDARD)
    tz_bias += tzi.StandardBias;

  *tod = (TIME_OF_DAY_INFO_){
    .tod_elapsedt = (DWORD)unix_sec,
    .tod_msecs = GetTickCount(),
    .tod_hours = stime.wHour,
    .tod_mins = stime.wMinute,
    .tod_secs = stime.wSecond,
    .tod_hunds = stime.wMilliseconds / 10,
    .tod_timezone = tz_bias,
    .tod_tinterval = 310,
    .tod_day = stime.wDay,
    .tod_month = stime.wMonth,
    .tod_year = stime.wYear,
    .tod_weekday = stime.wDayOfWeek,
  };

  *buffer_ptr = (LPBYTE)tod;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetServerDiskEnum(
  LMSTR server, DWORD level, LPBYTE *bufptr, DWORD pref_max_len,
  LPDWORD entries_read, LPDWORD total_entries, LPDWORD resume_handle)
{
  if (level != 0)
    return ERROR_INVALID_LEVEL;
  if (!bufptr || !entries_read || !total_entries)
    return ERROR_INVALID_PARAMETER;
  *bufptr = nullptr;
  *entries_read = 0;
  *total_entries = 0;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;

  DWORD mask = GetLogicalDrives();
  WCHAR drives[26];
  DWORD count = 0;
  for (DWORD i = 0; i < 26; i++) {
    if (!(mask & (1u << i)))
      continue;
    WCHAR root[4] = {(WCHAR)(L'A' + i), L':', L'\\', 0};
    UINT dtype = GetDriveTypeW(root);
    if (dtype == DRIVE_FIXED || dtype == DRIVE_REMOVABLE ||
        dtype == DRIVE_CDROM || dtype == DRIVE_RAMDISK)
      drives[count++] = (WCHAR)(L'A' + i);
  }

  SIZE_T chars = count * 3 + 1;
  LPWSTR out = nullptr;
  NET_API_STATUS st = NetApiBufferAllocate((DWORD)(chars * sizeof(WCHAR)),
                                           (LPVOID *)&out);
  if (st != NERR_Success)
    return st;

  LPWSTR cur = out;
  for (DWORD i = 0; i < count; i++) {
    *cur++ = drives[i];
    *cur++ = L':';
    *cur++ = 0;
  }
  *cur = 0;

  *bufptr = (LPBYTE)out;
  *entries_read = count;
  *total_entries = count;
  if (resume_handle)
    *resume_handle = 0;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetServerSetInfo(
  LMSTR server, DWORD level, LPBYTE buf, LPDWORD parm_err)
{
  if (parm_err)
    *parm_err = 0;
  if (!buf)
    return ERROR_INVALID_PARAMETER;
  return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetServerEnum(
  LMCSTR server, DWORD level, LPBYTE *bufptr, DWORD pref_max_len,
  LPDWORD entries_read, LPDWORD total_entries, DWORD server_type,
  LMCSTR domain, LPDWORD resume_handle)
{
  if (level != 100 && level != 101)
    return ERROR_INVALID_LEVEL;
  if (!bufptr || !entries_read || !total_entries)
    return ERROR_INVALID_PARAMETER;
  *bufptr = nullptr;
  *entries_read = 0;
  *total_entries = 0;
  return local_server(server) ? NERR_Success : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetServerEnumEx(
  LMCSTR server, DWORD level, LPBYTE *bufptr, DWORD pref_max_len,
  LPDWORD entries_read, LPDWORD total_entries, DWORD server_type,
  LMCSTR domain, LMCSTR first_name_to_return)
{
  if (level != 100 && level != 101)
    return ERROR_INVALID_LEVEL;
  if (!bufptr || !entries_read || !total_entries)
    return ERROR_INVALID_PARAMETER;
  *bufptr = nullptr;
  *entries_read = 0;
  *total_entries = 0;
  return local_server(server) ? NERR_Success : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI RxNetServerEnum(
  LMCSTR server, LMCSTR transport, DWORD level, LPBYTE *bufptr,
  DWORD pref_max_len, LPDWORD entries_read, LPDWORD total_entries,
  DWORD server_type, LMCSTR domain, LPDWORD resume_handle)
{
  return NetServerEnum(server, level, bufptr, pref_max_len, entries_read,
                       total_entries, server_type, domain, resume_handle);
}

NETAPI NET_API_STATUS WINAPI NetServerAliasAdd(
  LMSTR server, DWORD level, LPBYTE buf)
{
  if (level != 0)
    return ERROR_INVALID_LEVEL;
  if (!buf)
    return ERROR_INVALID_PARAMETER;
  return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetServerAliasDel(
  LMSTR server, DWORD level, LPBYTE buf)
{
  if (level != 0)
    return ERROR_INVALID_LEVEL;
  if (!buf)
    return ERROR_INVALID_PARAMETER;
  return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetServerAliasEnum(
  LMSTR server, DWORD level, LPBYTE *bufptr, DWORD pref_max_len,
  LPDWORD entries_read, LPDWORD total_entries, LPDWORD resume_handle)
{
  if (level != 0)
    return ERROR_INVALID_LEVEL;
  if (!bufptr || !entries_read || !total_entries)
    return ERROR_INVALID_PARAMETER;
  *bufptr = nullptr;
  *entries_read = 0;
  *total_entries = 0;
  return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetServerComputerNameAdd(
  LMSTR server, LMSTR emulated_domain, LMSTR emulated_server)
{
  if (!emulated_server || !*emulated_server)
    return ERROR_INVALID_PARAMETER;
  return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetServerComputerNameDel(
  LMSTR server, LMSTR emulated_server)
{
  if (!emulated_server || !*emulated_server)
    return ERROR_INVALID_PARAMETER;
  return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetServerTransportAdd(
  LMSTR server, DWORD level, LPBYTE bufptr)
{
  if (level != 0)
    return ERROR_INVALID_LEVEL;
  if (!bufptr)
    return ERROR_INVALID_PARAMETER;
  return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetServerTransportAddEx(
  LMSTR server, DWORD level, LPBYTE bufptr)
{
  if (level > 3)
    return ERROR_INVALID_LEVEL;
  if (!bufptr)
    return ERROR_INVALID_PARAMETER;
  return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetServerTransportDel(
  LMSTR server, DWORD level, LPBYTE bufptr)
{
  if (level > 1)
    return ERROR_INVALID_LEVEL;
  if (!bufptr)
    return ERROR_INVALID_PARAMETER;
  return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetServerTransportEnum(
  LMSTR server, DWORD level, LPBYTE *bufptr, DWORD pref_max_len,
  LPDWORD entries_read, LPDWORD total_entries, LPDWORD resume_handle)
{
  if (level > 3)
    return ERROR_INVALID_LEVEL;
  if (!bufptr || !entries_read || !total_entries)
    return ERROR_INVALID_PARAMETER;
  *bufptr = nullptr;
  *entries_read = 0;
  *total_entries = 0;
  return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

static LONG g_srv_service_bits;

NETAPI NET_API_STATUS WINAPI I_NetServerSetServiceBits(
  LMSTR server, LMSTR transport, DWORD service_bits, DWORD update_immediately)
{
  if (!local_server(server))
    return ERROR_BAD_NETPATH;
  InterlockedExchange(&g_srv_service_bits, (LONG)service_bits);
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI I_NetServerSetServiceBitsEx(
  LMSTR server, LMSTR emulated_server, LMSTR transport,
  DWORD service_bits_of_interest, DWORD service_bits, DWORD update_immediately)
{
  if (!local_server(server))
    return ERROR_BAD_NETPATH;
  LONG cur, next;
  do {
    cur = g_srv_service_bits;
    next = (cur & ~(LONG)service_bits_of_interest) |
           (LONG)(service_bits & service_bits_of_interest);
  } while (InterlockedCompareExchange(&g_srv_service_bits, next, cur) != cur);
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetShareDelEx(
  LMSTR server, DWORD level, LPBYTE buf)
{
  if (level != 0 && level != 1 && level != 2 && level != 502 && level != 503)
    return ERROR_INVALID_LEVEL;
  if (!buf)
    return ERROR_INVALID_PARAMETER;
  return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetShareDelSticky(
  LMSTR server, LMSTR netname, DWORD reserved)
{
  if (!netname || reserved)
    return ERROR_INVALID_PARAMETER;
  return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetShareEnumSticky(
  LMSTR server, DWORD level, LPBYTE *bufptr, DWORD pref_max_len,
  LPDWORD entries_read, LPDWORD total_entries, LPDWORD resume_handle)
{
  if (level != 0 && level != 1 && level != 2 && level != 502 && level != 503)
    return ERROR_INVALID_LEVEL;
  if (!bufptr || !entries_read || !total_entries)
    return ERROR_INVALID_PARAMETER;
  *bufptr = nullptr;
  *entries_read = 0;
  *total_entries = 0;
  return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

typedef struct WKSTA_USER_INFO_0_ {
  LMSTR wkui0_username;
} WKSTA_USER_INFO_0_;

typedef struct WKSTA_USER_INFO_1_ {
  LMSTR wkui1_username;
  LMSTR wkui1_logon_domain;
  LMSTR wkui1_oth_domains;
  LMSTR wkui1_logon_server;
} WKSTA_USER_INFO_1_;

NETAPI NET_API_STATUS WINAPI NetWkstaUserEnum(
  LMSTR server, DWORD level, LPBYTE *bufptr, DWORD pref_max_len,
  LPDWORD entries_read, LPDWORD total_entries, LPDWORD resume_handle)
{
  if (level > 1)
    return ERROR_INVALID_LEVEL;
  if (!bufptr || !entries_read || !total_entries)
    return ERROR_INVALID_PARAMETER;
  *bufptr = nullptr;
  *entries_read = 0;
  *total_entries = 0;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;

  WCHAR user[257] = {};
  DWORD ulen = RTL_NUMBER_OF(user);
  if (!GetUserNameW(user, &ulen))
    wcscpy(user, L"User");

  WCHAR comp[MAX_COMPUTERNAME_LENGTH + 1] = {};
  DWORD clen = RTL_NUMBER_OF(comp);
  if (!GetComputerNameW(comp, &clen))
    wcscpy(comp, L"WORKSTATION");

  WCHAR logon_srv[MAX_COMPUTERNAME_LENGTH + 4];
  _snwprintf(logon_srv, RTL_NUMBER_OF(logon_srv), L"\\\\%ls", comp);

  SIZE_T fixed = level == 0 ? sizeof(WKSTA_USER_INFO_0_)
                            : sizeof(WKSTA_USER_INFO_1_);
  SIZE_T ubytes = (wcslen(user) + 1) * sizeof(WCHAR);
  SIZE_T cbytes = (wcslen(comp) + 1) * sizeof(WCHAR);
  SIZE_T sbytes = (wcslen(logon_srv) + 1) * sizeof(WCHAR);
  SIZE_T total = fixed + ubytes +
                 (level == 1 ? cbytes + sizeof(WCHAR) + sbytes : 0);

  BYTE *out = nullptr;
  NET_API_STATUS st = NetApiBufferAllocate((DWORD)total, (LPVOID *)&out);
  if (st != NERR_Success)
    return st;

  BYTE *cur = out + fixed;
  LPWSTR ustr = (LPWSTR)cur;
  memcpy(ustr, user, ubytes);
  cur += ubytes;

  if (level == 0) {
    ((WKSTA_USER_INFO_0_ *)out)->wkui0_username = ustr;
  }
  else {
    LPWSTR cstr = (LPWSTR)cur;
    memcpy(cstr, comp, cbytes);
    cur += cbytes;
    LPWSTR empty = (LPWSTR)cur;
    *empty = 0;
    cur += sizeof(WCHAR);
    LPWSTR sstr = (LPWSTR)cur;
    memcpy(sstr, logon_srv, sbytes);
    *(WKSTA_USER_INFO_1_ *)out = (WKSTA_USER_INFO_1_){
      .wkui1_username = ustr,
      .wkui1_logon_domain = cstr,
      .wkui1_oth_domains = empty,
      .wkui1_logon_server = sstr,
    };
  }

  *bufptr = out;
  *entries_read = 1;
  *total_entries = 1;
  if (resume_handle)
    *resume_handle = 0;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetWkstaUserSetInfo(
  LMSTR reserved, DWORD level, LPBYTE buf, LPDWORD parm_err)
{
  if (parm_err)
    *parm_err = 0;
  if (reserved || !buf)
    return ERROR_INVALID_PARAMETER;
  if (level != 1 && level != 1101)
    return ERROR_INVALID_LEVEL;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetWkstaSetInfo(
  LMSTR server, DWORD level, LPBYTE buffer, LPDWORD parm_err)
{
  if (parm_err)
    *parm_err = 0;
  if (!buffer)
    return ERROR_INVALID_PARAMETER;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;
  return ERROR_ACCESS_DENIED;
}

NETAPI NET_API_STATUS WINAPI NetWkstaTransportAdd(
  LMSTR server, DWORD level, LPBYTE buf, LPDWORD parm_err)
{
  if (parm_err)
    *parm_err = 0;
  if (level != 0)
    return ERROR_INVALID_LEVEL;
  if (!buf)
    return ERROR_INVALID_PARAMETER;
  return local_server(server) ? ERROR_ACCESS_DENIED : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetWkstaTransportDel(
  LMSTR server, LMSTR transport_name, DWORD ucond)
{
  if (!transport_name || !*transport_name)
    return ERROR_INVALID_PARAMETER;
  return local_server(server) ? NERR_NameNotFound_ : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetWkstaTransportEnum(
  LMSTR server, DWORD level, LPBYTE *bufptr, DWORD pref_max_len,
  LPDWORD entries_read, LPDWORD total_entries, LPDWORD resume_handle)
{
  if (level != 0)
    return ERROR_INVALID_LEVEL;
  if (!bufptr || !entries_read || !total_entries)
    return ERROR_INVALID_PARAMETER;
  *bufptr = nullptr;
  *entries_read = 0;
  *total_entries = 0;
  return local_server(server) ? NERR_Success : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetUseAdd(
  LMSTR server, DWORD level, LPBYTE buf, LPDWORD parm_err)
{
  if (parm_err)
    *parm_err = 0;
  if (level > 3)
    return ERROR_INVALID_LEVEL;
  if (!buf)
    return ERROR_INVALID_PARAMETER;
  return local_server(server) ? ERROR_BAD_NETPATH : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetUseDel(
  LMSTR server, LMSTR use_name, DWORD force_cond)
{
  if (!use_name || !*use_name)
    return ERROR_INVALID_PARAMETER;
  return local_server(server) ? NERR_UseNotFound : ERROR_BAD_NETPATH;
}

#define MAX_ALT_NAMES 16

static SRWLOCK g_alt_name_lock = SRWLOCK_INIT;
static WCHAR g_alt_names[MAX_ALT_NAMES][260];
static BOOL g_alt_used[MAX_ALT_NAMES];

NETAPI NET_API_STATUS WINAPI NetAddAlternateComputerName(
  LPCWSTR server, LPCWSTR alternate_name, LPCWSTR domain_account,
  LPCWSTR domain_password, ULONG reserved)
{
  if (!alternate_name || !*alternate_name || reserved)
    return ERROR_INVALID_PARAMETER;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;

  SIZE_T len = wcslen(alternate_name);
  if (len >= RTL_NUMBER_OF(g_alt_names[0]))
    return ERROR_INVALID_PARAMETER;

  AcquireSRWLockExclusive(&g_alt_name_lock);
  int slot = -1;
  for (int i = 0; i < MAX_ALT_NAMES; i++) {
    if (g_alt_used[i]) {
      if (!_wcsicmp(g_alt_names[i], alternate_name)) {
        ReleaseSRWLockExclusive(&g_alt_name_lock);
        return ERROR_ALREADY_EXISTS;
      }
    }
    else if (slot < 0) {
      slot = i;
    }
  }
  if (slot < 0) {
    ReleaseSRWLockExclusive(&g_alt_name_lock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }
  memcpy(g_alt_names[slot], alternate_name, (len + 1) * sizeof(WCHAR));
  g_alt_used[slot] = TRUE;
  ReleaseSRWLockExclusive(&g_alt_name_lock);
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetRemoveAlternateComputerName(
  LPCWSTR server, LPCWSTR alternate_name, LPCWSTR domain_account,
  LPCWSTR domain_password, ULONG reserved)
{
  if (!alternate_name || !*alternate_name || reserved)
    return ERROR_INVALID_PARAMETER;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;

  AcquireSRWLockExclusive(&g_alt_name_lock);
  for (int i = 0; i < MAX_ALT_NAMES; i++) {
    if (g_alt_used[i] && !_wcsicmp(g_alt_names[i], alternate_name)) {
      g_alt_used[i] = FALSE;
      g_alt_names[i][0] = 0;
      ReleaseSRWLockExclusive(&g_alt_name_lock);
      return NERR_Success;
    }
  }
  ReleaseSRWLockExclusive(&g_alt_name_lock);
  return ERROR_NOT_FOUND;
}

NETAPI NET_API_STATUS WINAPI NetSetPrimaryComputerName(
  LPCWSTR server, LPCWSTR primary_name, LPCWSTR domain_account,
  LPCWSTR domain_password, ULONG reserved)
{
  if (!primary_name || !*primary_name || reserved)
    return ERROR_INVALID_PARAMETER;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;
  return ERROR_ACCESS_DENIED;
}

NETAPI NET_API_STATUS WINAPI NetEnumerateComputerNames(
  LPCWSTR server, DWORD name_type, ULONG reserved, PDWORD entry_count,
  LPWSTR **computer_names)
{
  if (entry_count)
    *entry_count = 0;
  if (computer_names)
    *computer_names = nullptr;
  if (!entry_count || !computer_names || reserved || name_type > 2)
    return ERROR_INVALID_PARAMETER;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;

  WCHAR primary[260] = {};
  DWORD plen = RTL_NUMBER_OF(primary);
  if (!GetComputerNameExW(ComputerNameDnsFullyQualified, primary, &plen)) {
    plen = RTL_NUMBER_OF(primary);
    if (!GetComputerNameW(primary, &plen))
      wcscpy(primary, L"WORKSTATION");
  }

  BOOL include_primary = (name_type == 0 || name_type == 2);
  BOOL include_alt = (name_type == 1 || name_type == 2);

  AcquireSRWLockShared(&g_alt_name_lock);
  DWORD count = include_primary ? 1 : 0;
  SIZE_T str_bytes = include_primary ? (wcslen(primary) + 1) * sizeof(WCHAR)
                                     : 0;
  if (include_alt) {
    for (int i = 0; i < MAX_ALT_NAMES; i++) {
      if (g_alt_used[i]) {
        count++;
        str_bytes += (wcslen(g_alt_names[i]) + 1) * sizeof(WCHAR);
      }
    }
  }

  if (!count) {
    ReleaseSRWLockShared(&g_alt_name_lock);
    return NERR_Success;
  }

  SIZE_T ptr_bytes = count * sizeof(LPWSTR);
  BYTE *out = nullptr;
  NET_API_STATUS st = NetApiBufferAllocate((DWORD)(ptr_bytes + str_bytes),
                                           (LPVOID *)&out);
  if (st != NERR_Success) {
    ReleaseSRWLockShared(&g_alt_name_lock);
    return st;
  }

  LPWSTR *ptrs = (LPWSTR *)out;
  BYTE *cur = out + ptr_bytes;
  DWORD idx = 0;
  if (include_primary) {
    SIZE_T n = (wcslen(primary) + 1) * sizeof(WCHAR);
    memcpy(cur, primary, n);
    ptrs[idx++] = (LPWSTR)cur;
    cur += n;
  }
  if (include_alt) {
    for (int i = 0; i < MAX_ALT_NAMES; i++) {
      if (g_alt_used[i]) {
        SIZE_T n = (wcslen(g_alt_names[i]) + 1) * sizeof(WCHAR);
        memcpy(cur, g_alt_names[i], n);
        ptrs[idx++] = (LPWSTR)cur;
        cur += n;
      }
    }
  }
  ReleaseSRWLockShared(&g_alt_name_lock);

  *entry_count = count;
  *computer_names = ptrs;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetRenameMachineInDomain(
  LPCWSTR server, LPCWSTR new_machine_name, LPCWSTR account, LPCWSTR password,
  DWORD rename_options)
{
  if (!new_machine_name || !*new_machine_name)
    return ERROR_INVALID_PARAMETER;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;
  return NERR_SetupNotJoined_;
}

NETAPI NET_API_STATUS WINAPI NetJoinDomain(
  LPCWSTR server, LPCWSTR domain, LPCWSTR account_ou, LPCWSTR account,
  LPCWSTR password, DWORD join_options)
{
  if (!domain || !*domain)
    return ERROR_INVALID_PARAMETER;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;
  return ERROR_NO_SUCH_DOMAIN_;
}

NETAPI NET_API_STATUS WINAPI NetUnjoinDomain(
  LPCWSTR server, LPCWSTR account, LPCWSTR password, DWORD unjoin_options)
{
  if (!local_server(server))
    return ERROR_BAD_NETPATH;
  return NERR_SetupNotJoined_;
}

NETAPI NET_API_STATUS WINAPI NetGetJoinableOUs(
  LPCWSTR server, LPCWSTR domain, LPCWSTR account, LPCWSTR password,
  DWORD *ou_count, LPWSTR **ous)
{
  if (ou_count)
    *ou_count = 0;
  if (ous)
    *ous = nullptr;
  if (!domain || !*domain || !ou_count || !ous)
    return ERROR_INVALID_PARAMETER;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;
  return ERROR_NO_SUCH_DOMAIN_;
}

NETAPI NET_API_STATUS WINAPI NetValidateName(
  LPCWSTR server, LPCWSTR name, LPCWSTR account, LPCWSTR password,
  DWORD name_type)
{
  if (!name || !*name)
    return ERROR_INVALID_PARAMETER;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;

  switch (name_type) {
  case 1:
  case 5:
    return NetpwNameValidate(name, 4, 0);
  case 2:
    return NetpwNameValidate(name, 13, 0);
  case 3:
    return ERROR_NO_SUCH_DOMAIN_;
  case 4:
    return NetpwNameValidate(name, 6, 0);
  default:
    return ERROR_INVALID_PARAMETER;
  }
}

NETAPI NET_API_STATUS WINAPI NetProvisionComputerAccount(
  LPCWSTR domain, LPCWSTR machine_name, LPCWSTR machine_account_ou,
  LPCWSTR dc_name, DWORD options, PBYTE *provision_bin_data,
  DWORD *provision_bin_data_size, LPWSTR *provision_text_data)
{
  if (provision_bin_data)
    *provision_bin_data = nullptr;
  if (provision_bin_data_size)
    *provision_bin_data_size = 0;
  if (provision_text_data)
    *provision_text_data = nullptr;
  if (!domain || !*domain || !machine_name || !*machine_name)
    return ERROR_INVALID_PARAMETER;
  return ERROR_NO_SUCH_DOMAIN_;
}

NETAPI NET_API_STATUS WINAPI NetRequestOfflineDomainJoin(
  BYTE *provision_bin_data, DWORD provision_bin_data_size, DWORD options,
  LPCWSTR windows_path)
{
  if (!provision_bin_data || !provision_bin_data_size)
    return ERROR_INVALID_PARAMETER;
  return ERROR_INVALID_DATA;
}

NETAPI NET_API_STATUS WINAPI NetCreateProvisioningPackage(
  PVOID provisioning_params, PBYTE *package_bin_data,
  DWORD *package_bin_data_size, LPWSTR *package_text_data)
{
  if (package_bin_data)
    *package_bin_data = nullptr;
  if (package_bin_data_size)
    *package_bin_data_size = 0;
  if (package_text_data)
    *package_text_data = nullptr;
  if (!provisioning_params)
    return ERROR_INVALID_PARAMETER;
  return ERROR_NO_SUCH_DOMAIN_;
}

NETAPI NET_API_STATUS WINAPI NetRequestProvisioningPackageInstall(
  BYTE *package_bin_data, DWORD package_bin_data_size, DWORD options,
  LPCWSTR windows_path, PVOID reserved)
{
  if (!package_bin_data || !package_bin_data_size || reserved)
    return ERROR_INVALID_PARAMETER;
  return ERROR_INVALID_DATA;
}

NETAPI NET_API_STATUS WINAPI NetRegisterDomainNameChangeNotification(
  PHANDLE notification_event_handle)
{
  if (!notification_event_handle)
    return ERROR_INVALID_PARAMETER;
  *notification_event_handle = nullptr;

  HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!ev)
    return GetLastError();

  *notification_event_handle = ev;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetUnregisterDomainNameChangeNotification(
  HANDLE notification_event_handle)
{
  if (!notification_event_handle ||
      notification_event_handle == INVALID_HANDLE_VALUE)
    return ERROR_INVALID_HANDLE;
  return CloseHandle(notification_event_handle) ? NERR_Success
                                                : GetLastError();
}

typedef struct LM_SERVICE_INFO_0 {
  LPWSTR svci0_name;
} LM_SERVICE_INFO_0;

typedef struct LM_SERVICE_INFO_1 {
  LPWSTR svci1_name;
  DWORD svci1_status;
  DWORD svci1_code;
  DWORD svci1_pid;
} LM_SERVICE_INFO_1;

typedef struct LM_SERVICE_INFO_2 {
  LPWSTR svci2_name;
  DWORD svci2_status;
  DWORD svci2_code;
  DWORD svci2_pid;
  LPWSTR svci2_text;
  DWORD svci2_specific_error;
  LPWSTR svci2_display_name;
} LM_SERVICE_INFO_2;

static DWORD scm_state_to_lm_status(DWORD state, DWORD controls)
{
  DWORD out = 0;
  switch (state) {
  case SERVICE_RUNNING:
    out = 0x03;
    break;
  case SERVICE_START_PENDING:
    out = 0x01;
    break;
  case SERVICE_STOP_PENDING:
    out = 0x02;
    break;
  case SERVICE_PAUSED:
    out = 0x03 | 0x0C;
    break;
  case SERVICE_PAUSE_PENDING:
    out = 0x03 | 0x08;
    break;
  case SERVICE_CONTINUE_PENDING:
    out = 0x03 | 0x04;
    break;
  default:
    out = 0x00;
    break;
  }
  if (controls & SERVICE_ACCEPT_STOP)
    out |= 0x10;
  if (controls & SERVICE_ACCEPT_PAUSE_CONTINUE)
    out |= 0x20;
  return out;
}

static NET_API_STATUS build_lm_service_info(
  LPCWSTR name, LPCWSTR display, const SERVICE_STATUS *ss, DWORD level,
  LPBYTE *bufptr)
{
  SIZE_T fixed = level == 0 ? sizeof(LM_SERVICE_INFO_0)
               : level == 1 ? sizeof(LM_SERVICE_INFO_1)
                            : sizeof(LM_SERVICE_INFO_2);
  SIZE_T nbytes = (wcslen(name) + 1) * sizeof(WCHAR);
  SIZE_T dbytes = (display ? (wcslen(display) + 1) : 1) * sizeof(WCHAR);
  SIZE_T total = fixed + nbytes + (level == 2 ? sizeof(WCHAR) + dbytes : 0);

  BYTE *out = nullptr;
  NET_API_STATUS st = NetApiBufferAllocate((DWORD)total, (LPVOID *)&out);
  if (st != NERR_Success)
    return st;

  memset(out, 0, total);
  BYTE *cur = out + fixed;
  LPWSTR nstr = (LPWSTR)cur;
  memcpy(nstr, name, nbytes);
  cur += nbytes;

  DWORD lm_status = scm_state_to_lm_status(ss->dwCurrentState,
                                           ss->dwControlsAccepted);
  if (level == 0) {
    ((LM_SERVICE_INFO_0 *)out)->svci0_name = nstr;
  }
  else if (level == 1) {
    *(LM_SERVICE_INFO_1 *)out = (LM_SERVICE_INFO_1){
      .svci1_name = nstr,
      .svci1_status = lm_status,
      .svci1_code = ss->dwWin32ExitCode,
      .svci1_pid = 0,
    };
  }
  else {
    LPWSTR empty = (LPWSTR)cur;
    *empty = 0;
    cur += sizeof(WCHAR);
    LPWSTR dstr = (LPWSTR)cur;
    if (display)
      memcpy(dstr, display, dbytes);
    else
      *dstr = 0;
    *(LM_SERVICE_INFO_2 *)out = (LM_SERVICE_INFO_2){
      .svci2_name = nstr,
      .svci2_status = lm_status,
      .svci2_code = ss->dwWin32ExitCode,
      .svci2_pid = 0,
      .svci2_text = empty,
      .svci2_specific_error = ss->dwServiceSpecificExitCode,
      .svci2_display_name = dstr,
    };
  }

  *bufptr = out;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetServiceGetInfo(
  LPCWSTR server, LPCWSTR service, DWORD level, LPBYTE *bufptr)
{
  if (level > 2)
    return ERROR_INVALID_LEVEL;
  if (!service || !*service || !bufptr)
    return ERROR_INVALID_PARAMETER;
  *bufptr = nullptr;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;

  SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!scm)
    return GetLastError();

  SC_HANDLE svc = OpenServiceW(scm, service, SERVICE_QUERY_STATUS);
  if (!svc) {
    DWORD err = GetLastError();
    CloseServiceHandle(scm);
    return err == ERROR_SERVICE_DOES_NOT_EXIST ? NERR_ServiceNotInstalled_
                                               : err;
  }

  SERVICE_STATUS ss;
  memset(&ss, 0, sizeof(ss));
  BOOL ok = QueryServiceStatus(svc, &ss);
  DWORD err = ok ? NERR_Success : GetLastError();
  CloseServiceHandle(svc);
  CloseServiceHandle(scm);

  if (!ok)
    return err;
  return build_lm_service_info(service, service, &ss, level, bufptr);
}

NETAPI NET_API_STATUS WINAPI NetServiceEnum(
  LPCWSTR server, DWORD level, LPBYTE *bufptr, DWORD pref_max_len,
  LPDWORD entries_read, LPDWORD total_entries, LPDWORD resume_handle)
{
  if (level > 2)
    return ERROR_INVALID_LEVEL;
  if (!bufptr || !entries_read || !total_entries)
    return ERROR_INVALID_PARAMETER;
  *bufptr = nullptr;
  *entries_read = 0;
  *total_entries = 0;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;

  SC_HANDLE scm = OpenSCManagerW(
    nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE);
  if (!scm)
    return GetLastError();

  DWORD needed = 0, count = 0, rh = 0;
  EnumServicesStatusW(scm, SERVICE_WIN32, SERVICE_ACTIVE, nullptr, 0,
                      &needed, &count, &rh);
  if (!needed) {
    CloseServiceHandle(scm);
    return NERR_Success;
  }

  ENUM_SERVICE_STATUSW *raw = LocalAlloc(LMEM_FIXED, needed);
  if (!raw) {
    CloseServiceHandle(scm);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  rh = 0;
  if (!EnumServicesStatusW(scm, SERVICE_WIN32, SERVICE_ACTIVE, raw, needed,
                           &needed, &count, &rh)) {
    DWORD err = GetLastError();
    LocalFree(raw);
    CloseServiceHandle(scm);
    return err;
  }
  CloseServiceHandle(scm);

  if (!count) {
    LocalFree(raw);
    return NERR_Success;
  }

  SIZE_T fixed = level == 0 ? sizeof(LM_SERVICE_INFO_0)
               : level == 1 ? sizeof(LM_SERVICE_INFO_1)
                            : sizeof(LM_SERVICE_INFO_2);
  SIZE_T total_bytes = fixed * count;
  for (DWORD i = 0; i < count; i++) {
    total_bytes += (wcslen(raw[i].lpServiceName) + 1) * sizeof(WCHAR);
    if (level == 2) {
      total_bytes += sizeof(WCHAR);
      total_bytes += (wcslen(raw[i].lpDisplayName) + 1) * sizeof(WCHAR);
    }
  }

  BYTE *out = nullptr;
  NET_API_STATUS st = NetApiBufferAllocate((DWORD)total_bytes, (LPVOID *)&out);
  if (st != NERR_Success) {
    LocalFree(raw);
    return st;
  }

  memset(out, 0, total_bytes);
  BYTE *cur = out + fixed * count;
  for (DWORD i = 0; i < count; i++) {
    SIZE_T nlen = (wcslen(raw[i].lpServiceName) + 1) * sizeof(WCHAR);
    LPWSTR nstr = (LPWSTR)cur;
    memcpy(nstr, raw[i].lpServiceName, nlen);
    cur += nlen;

    DWORD lm_st = scm_state_to_lm_status(raw[i].ServiceStatus.dwCurrentState,
      raw[i].ServiceStatus.dwControlsAccepted);
    if (level == 0) {
      ((LM_SERVICE_INFO_0 *)out)[i].svci0_name = nstr;
    }
    else if (level == 1) {
      ((LM_SERVICE_INFO_1 *)out)[i] = (LM_SERVICE_INFO_1){
        .svci1_name = nstr,
        .svci1_status = lm_st,
        .svci1_code = raw[i].ServiceStatus.dwWin32ExitCode,
        .svci1_pid = 0,
      };
    }
    else {
      LPWSTR empty = (LPWSTR)cur;
      *empty = 0;
      cur += sizeof(WCHAR);
      SIZE_T dlen = (wcslen(raw[i].lpDisplayName) + 1) * sizeof(WCHAR);
      LPWSTR dstr = (LPWSTR)cur;
      memcpy(dstr, raw[i].lpDisplayName, dlen);
      cur += dlen;
      ((LM_SERVICE_INFO_2 *)out)[i] = (LM_SERVICE_INFO_2){
        .svci2_name = nstr,
        .svci2_status = lm_st,
        .svci2_code = raw[i].ServiceStatus.dwWin32ExitCode,
        .svci2_pid = 0,
        .svci2_text = empty,
        .svci2_specific_error = raw[i].ServiceStatus.dwServiceSpecificExitCode,
        .svci2_display_name = dstr,
      };
    }
  }

  LocalFree(raw);
  *bufptr = out;
  *entries_read = count;
  *total_entries = count;
  if (resume_handle)
    *resume_handle = 0;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetServiceControl(
  LPCWSTR server, LPCWSTR service, DWORD opcode, DWORD arg, LPBYTE *bufptr)
{
  if (!service || !*service || !bufptr)
    return ERROR_INVALID_PARAMETER;
  *bufptr = nullptr;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;

  DWORD access = SERVICE_QUERY_STATUS;
  DWORD scm_ctrl = SERVICE_CONTROL_INTERROGATE;
  switch (opcode) {
  case 1:
    access |= SERVICE_INTERROGATE;
    scm_ctrl = SERVICE_CONTROL_INTERROGATE;
    break;
  case 2:
    access |= SERVICE_PAUSE_CONTINUE;
    scm_ctrl = SERVICE_CONTROL_PAUSE;
    break;
  case 3:
    access |= SERVICE_PAUSE_CONTINUE;
    scm_ctrl = SERVICE_CONTROL_CONTINUE;
    break;
  case 4:
    access |= SERVICE_STOP;
    scm_ctrl = SERVICE_CONTROL_STOP;
    break;
  default:
    return ERROR_INVALID_PARAMETER;
  }

  SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!scm)
    return GetLastError();

  SC_HANDLE svc = OpenServiceW(scm, service, access);
  if (!svc) {
    DWORD err = GetLastError();
    CloseServiceHandle(scm);
    return err == ERROR_SERVICE_DOES_NOT_EXIST ? NERR_ServiceNotInstalled_
                                               : err;
  }

  SERVICE_STATUS ss;
  memset(&ss, 0, sizeof(ss));
  BOOL ok = ControlService(svc, scm_ctrl, &ss);
  DWORD err = ok ? NERR_Success : GetLastError();
  CloseServiceHandle(svc);
  CloseServiceHandle(scm);

  if (!ok)
    return err;
  return build_lm_service_info(service, service, &ss, 2, bufptr);
}

NETAPI NET_API_STATUS WINAPI NetServiceInstall(
  LPCWSTR server, LPCWSTR service, DWORD argc, LPCWSTR argv[], LPBYTE *bufptr)
{
  if (!service || !*service || !bufptr)
    return ERROR_INVALID_PARAMETER;
  *bufptr = nullptr;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;

  SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!scm)
    return GetLastError();

  SC_HANDLE svc = OpenServiceW(scm, service,
                               SERVICE_START | SERVICE_QUERY_STATUS);
  if (!svc) {
    DWORD err = GetLastError();
    CloseServiceHandle(scm);
    return err == ERROR_SERVICE_DOES_NOT_EXIST ? NERR_ServiceNotInstalled_
                                               : err;
  }

  BOOL ok = StartServiceW(svc, argc, argv);
  DWORD err = ok ? NERR_Success : GetLastError();
  SERVICE_STATUS ss;
  memset(&ss, 0, sizeof(ss));
  if (ok)
    QueryServiceStatus(svc, &ss);
  CloseServiceHandle(svc);
  CloseServiceHandle(scm);

  if (!ok)
    return err;
  return build_lm_service_info(service, service, &ss, 2, bufptr);
}

#define MAX_MSG_NAMES 32

typedef struct MSG_INFO_0_ {
  LPWSTR msgi0_name;
} MSG_INFO_0_;

typedef struct MSG_INFO_1_ {
  LPWSTR msgi1_name;
  DWORD msgi1_forward_flag;
  LPWSTR msgi1_forward;
} MSG_INFO_1_;

static SRWLOCK g_msg_lock = SRWLOCK_INIT;
static WCHAR g_msg_names[MAX_MSG_NAMES][64];
static BOOL g_msg_used[MAX_MSG_NAMES];

NETAPI NET_API_STATUS WINAPI NetMessageNameAdd(
  LPCWSTR server, LPCWSTR msgname)
{
  if (!msgname || !*msgname)
    return ERROR_INVALID_PARAMETER;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;
  SIZE_T len = wcslen(msgname);
  if (len >= RTL_NUMBER_OF(g_msg_names[0]))
    return ERROR_INVALID_NAME;

  AcquireSRWLockExclusive(&g_msg_lock);
  int slot = -1;
  for (int i = 0; i < MAX_MSG_NAMES; i++) {
    if (g_msg_used[i]) {
      if (!_wcsicmp(g_msg_names[i], msgname)) {
        ReleaseSRWLockExclusive(&g_msg_lock);
        return NERR_AlreadyExists_;
      }
    }
    else if (slot < 0) {
      slot = i;
    }
  }
  if (slot < 0) {
    ReleaseSRWLockExclusive(&g_msg_lock);
    return NERR_NoRoom_;
  }
  memcpy(g_msg_names[slot], msgname, (len + 1) * sizeof(WCHAR));
  g_msg_used[slot] = TRUE;
  ReleaseSRWLockExclusive(&g_msg_lock);
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetMessageNameDel(
  LPCWSTR server, LPCWSTR msgname)
{
  if (!msgname || !*msgname)
    return ERROR_INVALID_PARAMETER;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;

  AcquireSRWLockExclusive(&g_msg_lock);
  for (int i = 0; i < MAX_MSG_NAMES; i++) {
    if (g_msg_used[i] && !_wcsicmp(g_msg_names[i], msgname)) {
      g_msg_used[i] = FALSE;
      g_msg_names[i][0] = 0;
      ReleaseSRWLockExclusive(&g_msg_lock);
      return NERR_Success;
    }
  }
  ReleaseSRWLockExclusive(&g_msg_lock);
  return NERR_NameNotFound_;
}

NETAPI NET_API_STATUS WINAPI NetMessageNameEnum(
  LPCWSTR server, DWORD level, LPBYTE *bufptr, DWORD pref_max_len,
  LPDWORD entries_read, LPDWORD total_entries, LPDWORD resume_handle)
{
  if (level > 1)
    return ERROR_INVALID_LEVEL;
  if (!bufptr || !entries_read || !total_entries)
    return ERROR_INVALID_PARAMETER;
  *bufptr = nullptr;
  *entries_read = 0;
  *total_entries = 0;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;

  AcquireSRWLockShared(&g_msg_lock);
  DWORD count = 0;
  SIZE_T str_bytes = 0;
  for (int i = 0; i < MAX_MSG_NAMES; i++) {
    if (g_msg_used[i]) {
      count++;
      str_bytes += (wcslen(g_msg_names[i]) + 1) * sizeof(WCHAR);
    }
  }
  if (!count) {
    ReleaseSRWLockShared(&g_msg_lock);
    return NERR_Success;
  }

  SIZE_T fixed = level == 0 ? sizeof(MSG_INFO_0_) : sizeof(MSG_INFO_1_);
  BYTE *out = nullptr;
  NET_API_STATUS st = NetApiBufferAllocate((DWORD)(fixed * count + str_bytes),
                                           (LPVOID *)&out);
  if (st != NERR_Success) {
    ReleaseSRWLockShared(&g_msg_lock);
    return st;
  }
  memset(out, 0, fixed * count + str_bytes);

  BYTE *cur = out + fixed * count;
  DWORD idx = 0;
  for (int i = 0; i < MAX_MSG_NAMES; i++) {
    if (g_msg_used[i]) {
      SIZE_T n = (wcslen(g_msg_names[i]) + 1) * sizeof(WCHAR);
      memcpy(cur, g_msg_names[i], n);
      if (level == 0) {
        ((MSG_INFO_0_ *)out)[idx++].msgi0_name = (LPWSTR)cur;
      }
      else {
        ((MSG_INFO_1_ *)out)[idx++] = (MSG_INFO_1_){
          .msgi1_name = (LPWSTR)cur,
          .msgi1_forward_flag = 0,
          .msgi1_forward = nullptr,
        };
      }
      cur += n;
    }
  }
  ReleaseSRWLockShared(&g_msg_lock);

  *bufptr = out;
  *entries_read = count;
  *total_entries = count;
  if (resume_handle)
    *resume_handle = 0;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetMessageNameGetInfo(
  LPCWSTR server, LPCWSTR msgname, DWORD level, LPBYTE *bufptr)
{
  if (level > 1)
    return ERROR_INVALID_LEVEL;
  if (!msgname || !*msgname || !bufptr)
    return ERROR_INVALID_PARAMETER;
  *bufptr = nullptr;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;

  AcquireSRWLockShared(&g_msg_lock);
  for (int i = 0; i < MAX_MSG_NAMES; i++) {
    if (g_msg_used[i] && !_wcsicmp(g_msg_names[i], msgname)) {
      SIZE_T fixed = level == 0 ? sizeof(MSG_INFO_0_) : sizeof(MSG_INFO_1_);
      SIZE_T n = (wcslen(g_msg_names[i]) + 1) * sizeof(WCHAR);
      BYTE *out = nullptr;
      NET_API_STATUS st = NetApiBufferAllocate((DWORD)(fixed + n),
                                               (LPVOID *)&out);
      if (st != NERR_Success) {
        ReleaseSRWLockShared(&g_msg_lock);
        return st;
      }
      memset(out, 0, fixed + n);
      LPWSTR str = (LPWSTR)(out + fixed);
      memcpy(str, g_msg_names[i], n);
      if (level == 0)
        ((MSG_INFO_0_ *)out)->msgi0_name = str;
      else
        ((MSG_INFO_1_ *)out)->msgi1_name = str;
      ReleaseSRWLockShared(&g_msg_lock);
      *bufptr = out;
      return NERR_Success;
    }
  }
  ReleaseSRWLockShared(&g_msg_lock);
  return NERR_NameNotFound_;
}

NETAPI NET_API_STATUS WINAPI NetMessageBufferSend(
  LPCWSTR server, LPCWSTR msgname, LPCWSTR fromname, LPBYTE buf, DWORD buflen)
{
  if (!msgname || !*msgname || (!buf && buflen))
    return ERROR_INVALID_PARAMETER;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;
  return ERROR_NOT_SUPPORTED;
}

typedef struct STAT_WORKSTATION_0_ {
  LARGE_INTEGER StatisticsStartTime;
  LARGE_INTEGER BytesReceived;
  LARGE_INTEGER SmbsReceived;
  LARGE_INTEGER PagingReadBytesRequested;
  LARGE_INTEGER NonPagingReadBytesRequested;
  LARGE_INTEGER CacheReadBytesRequested;
  LARGE_INTEGER NetworkReadBytesRequested;
  LARGE_INTEGER BytesTransmitted;
  LARGE_INTEGER SmbsTransmitted;
  LARGE_INTEGER PagingWriteBytesRequested;
  LARGE_INTEGER NonPagingWriteBytesRequested;
  LARGE_INTEGER CacheWriteBytesRequested;
  LARGE_INTEGER NetworkWriteBytesRequested;
  DWORD InitiallyFailedOperations;
  DWORD FailedCompletionOperations;
  DWORD ReadOperations;
  DWORD RandomReadOperations;
  DWORD ReadSmbs;
  DWORD LargeReadSmbs;
  DWORD SmallReadSmbs;
  DWORD WriteOperations;
  DWORD RandomWriteOperations;
  DWORD WriteSmbs;
  DWORD LargeWriteSmbs;
  DWORD SmallWriteSmbs;
  DWORD RawReadsDenied;
  DWORD RawWritesDenied;
  DWORD NetworkErrors;
  DWORD Sessions;
  DWORD FailedSessions;
  DWORD Reconnects;
  DWORD CoreConnects;
  DWORD Lanman20Connects;
  DWORD Lanman21Connects;
  DWORD LanmanNtConnects;
  DWORD ServerDisconnects;
  DWORD HungSessions;
  DWORD UseCount;
  DWORD FailedUseCount;
  DWORD CurrentCommands;
} STAT_WORKSTATION_0_;

NETAPI NET_API_STATUS WINAPI NetStatisticsGet(
  LMSTR server, LMSTR service, DWORD level, DWORD options, LPBYTE *bufptr)
{
  if (!service || !bufptr)
    return ERROR_INVALID_PARAMETER;
  *bufptr = nullptr;
  if (level != 0)
    return ERROR_INVALID_LEVEL;
  if (options != 0)
    return ERROR_INVALID_PARAMETER;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;

  if (!_wcsicmp(service, L"LanmanWorkstation") ||
      !_wcsicmp(service, L"Workstation")) {
    STAT_WORKSTATION_0_ *st_buf = nullptr;
    NET_API_STATUS st = NetApiBufferAllocate(sizeof(*st_buf),
                                             (LPVOID *)&st_buf);
    if (st != NERR_Success)
      return st;
    memset(st_buf, 0, sizeof(*st_buf));
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULONGLONG now = ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    ULONGLONG up_100ns = GetTickCount64() * 10000ULL;
    st_buf->StatisticsStartTime.QuadPart =
      (LONGLONG)(now > up_100ns ? now - up_100ns : now);
    *bufptr = (LPBYTE)st_buf;
    return NERR_Success;
  }

  if (!_wcsicmp(service, L"LanmanServer") || !_wcsicmp(service, L"Server"))
    return NERR_ServerNotStarted;

  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetConfigGet(
  LPCWSTR server, LPCWSTR component, LPCWSTR parameter, LPBYTE *bufptr)
{
  if (bufptr)
    *bufptr = nullptr;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetConfigGetAll(
  LPCWSTR server, LPCWSTR component, LPBYTE *bufptr)
{
  if (bufptr)
    *bufptr = nullptr;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetConfigSet(
  LPCWSTR server, LPCWSTR reserved1, LPCWSTR component, DWORD level,
  DWORD reserved2, LPBYTE buf, DWORD reserved3)
{
  (void)server;
  (void)reserved1;
  (void)level;
  (void)reserved2;
  (void)reserved3;
  if (!component || !buf) {
    return ERROR_INVALID_PARAMETER;
  }
  return ERROR_NOT_SUPPORTED;
}

typedef struct NET_CONFIG_HANDLE_ {
  DWORD Magic;
  HKEY Key;
} NET_CONFIG_HANDLE_;

#define NET_CONFIG_MAGIC 0x4E434647u

NETAPI NET_API_STATUS WINAPI NetpOpenConfigData(
  PVOID *config_handle, LPWSTR unc_server, LPWSTR section_name)
{
  if (!config_handle || !section_name || !*section_name)
    return ERROR_INVALID_PARAMETER;
  *config_handle = nullptr;
  if (!local_server(unc_server))
    return ERROR_BAD_NETPATH;

  WCHAR path[384];
  _snwprintf(path, RTL_NUMBER_OF(path),
             L"SYSTEM\\CurrentControlSet\\Services\\%ls\\Parameters",
             section_name);

  HKEY key = nullptr;
  LONG err = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &key);
  if (err != ERROR_SUCCESS)
    return (NET_API_STATUS)err;

  NET_CONFIG_HANDLE_ *h = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, sizeof(*h));
  if (!h) {
    RegCloseKey(key);
    return ERROR_NOT_ENOUGH_MEMORY;
  }
  h->Magic = NET_CONFIG_MAGIC;
  h->Key = key;
  *config_handle = h;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetpCloseConfigData(PVOID config_handle)
{
  NET_CONFIG_HANDLE_ *h = (NET_CONFIG_HANDLE_ *)config_handle;
  if (!h || h->Magic != NET_CONFIG_MAGIC)
    return ERROR_INVALID_PARAMETER;
  h->Magic = 0;
  if (h->Key)
    RegCloseKey(h->Key);
  LocalFree(h);
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetpGetConfigValue(
  PVOID config_handle, LPWSTR keyword, LPWSTR *value_buffer)
{
  if (!value_buffer)
    return ERROR_INVALID_PARAMETER;
  *value_buffer = nullptr;
  NET_CONFIG_HANDLE_ *h = (NET_CONFIG_HANDLE_ *)config_handle;
  if (!h || h->Magic != NET_CONFIG_MAGIC || !keyword)
    return ERROR_INVALID_PARAMETER;

  DWORD type = 0, size = 0;
  LONG err = RegQueryValueExW(h->Key, keyword, nullptr, &type, nullptr, &size);
  if (err != ERROR_SUCCESS)
    return (NET_API_STATUS)err;
  if (type != REG_SZ && type != REG_EXPAND_SZ)
    return ERROR_INVALID_DATA;

  LPWSTR out = nullptr;
  NET_API_STATUS st = NetApiBufferAllocate(size + sizeof(WCHAR),
                                           (LPVOID *)&out);
  if (st != NERR_Success)
    return st;
  memset(out, 0, size + sizeof(WCHAR));
  err = RegQueryValueExW(h->Key, keyword, nullptr, &type, (LPBYTE)out, &size);
  if (err != ERROR_SUCCESS) {
    NetApiBufferFree(out);
    return (NET_API_STATUS)err;
  }
  *value_buffer = out;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetpGetConfigDword(
  PVOID config_handle, LPWSTR keyword, DWORD default_value, LPDWORD value)
{
  if (!value)
    return ERROR_INVALID_PARAMETER;
  *value = default_value;
  NET_CONFIG_HANDLE_ *h = (NET_CONFIG_HANDLE_ *)config_handle;
  if (!h || h->Magic != NET_CONFIG_MAGIC || !keyword)
    return ERROR_INVALID_PARAMETER;

  DWORD type = 0, data = 0, size = sizeof(data);
  LONG err = RegQueryValueExW(h->Key, keyword, nullptr, &type, (LPBYTE)&data,
                              &size);
  if (err != ERROR_SUCCESS)
    return NERR_Success;
  if (type != REG_DWORD)
    return ERROR_INVALID_DATA;

  *value = data;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetpGetConfigBool(
  PVOID config_handle, LPWSTR keyword, BOOL default_value, LPBOOL value)
{
  if (!value)
    return ERROR_INVALID_PARAMETER;
  *value = default_value;
  DWORD dval = default_value ? 1 : 0;
  NET_API_STATUS st = NetpGetConfigDword(config_handle, keyword, dval, &dval);
  if (st != NERR_Success)
    return st;
  *value = dval != 0;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetpGetConfigTStrArray(
  PVOID config_handle, LPWSTR keyword, LPWSTR *value_buffer)
{
  if (!value_buffer)
    return ERROR_INVALID_PARAMETER;
  *value_buffer = nullptr;
  NET_CONFIG_HANDLE_ *h = (NET_CONFIG_HANDLE_ *)config_handle;
  if (!h || h->Magic != NET_CONFIG_MAGIC || !keyword)
    return ERROR_INVALID_PARAMETER;

  DWORD type = 0, size = 0;
  LONG err = RegQueryValueExW(h->Key, keyword, nullptr, &type, nullptr, &size);
  if (err != ERROR_SUCCESS)
    return (NET_API_STATUS)err;
  if (type != REG_MULTI_SZ)
    return ERROR_INVALID_DATA;

  LPWSTR out = nullptr;
  NET_API_STATUS st = NetApiBufferAllocate(size + 2 * sizeof(WCHAR),
                                           (LPVOID *)&out);
  if (st != NERR_Success)
    return st;
  memset(out, 0, size + 2 * sizeof(WCHAR));
  err = RegQueryValueExW(h->Key, keyword, nullptr, &type, (LPBYTE)out, &size);
  if (err != ERROR_SUCCESS) {
    NetApiBufferFree(out);
    return (NET_API_STATUS)err;
  }
  *value_buffer = out;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetpGetFileSecurity(
  LPWSTR file_name, DWORD requested_info, PVOID *buf, LPDWORD buf_size)
{
  if (buf)
    *buf = nullptr;
  if (buf_size)
    *buf_size = 0;
  if (!file_name || !buf || !buf_size)
    return ERROR_INVALID_PARAMETER;

  DWORD needed = 0;
  if (!GetFileSecurityW(file_name, requested_info, nullptr, 0, &needed)) {
    DWORD err = GetLastError();
    if (err != ERROR_INSUFFICIENT_BUFFER)
      return err;
  }

  PVOID sd = nullptr;
  NET_API_STATUS st = NetApiBufferAllocate(needed ? needed : 1, &sd);
  if (st != NERR_Success)
    return st;

  if (!GetFileSecurityW(file_name, requested_info, sd, needed, &needed)) {
    DWORD err = GetLastError();
    NetApiBufferFree(sd);
    return err;
  }

  *buf = sd;
  *buf_size = needed;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetpSetFileSecurity(
  LPWSTR file_name, DWORD sec_info, PVOID sd)
{
  if (!file_name || !sd)
    return ERROR_INVALID_PARAMETER;
  return SetFileSecurityW(file_name, sec_info, sd) ? NERR_Success
                                                   : GetLastError();
}

NETAPI void WINAPI NetpAssertFailed(
  LPSTR failed_assertion, LPSTR file_name, DWORD line_number, LPSTR message)
{
  (void)file_name;
  (void)line_number;
  if (message && *message) {
    OutputDebugStringA(message);
  }
  else if (failed_assertion && *failed_assertion) {
    OutputDebugStringA(failed_assertion);
  }
}

NETAPI void __cdecl NetpDbgPrint(LPCSTR format, ...)
{
  if (format && *format) {
    OutputDebugStringA(format);
  }
}

NETAPI void WINAPI NetpHexDump(LPBYTE start_address, DWORD length)
{
  static const CHAR hex[] = "0123456789abcdef";
  if (!start_address || length == 0) {
    return;
  }
  CHAR line[64];
  DWORD n = length > 16u ? 16u : length;
  DWORD pos = 0;
  for (DWORD i = 0; i < n; i++) {
    line[pos++] = hex[(start_address[i] >> 4) & 0xFu];
    line[pos++] = hex[start_address[i] & 0xFu];
    line[pos++] = ' ';
  }
  line[pos] = 0;
  OutputDebugStringA(line);
}

NETAPI NET_API_STATUS __cdecl RxRemoteApi(
  DWORD api_number, LPCWSTR unc_server, LPCSTR parm_desc, LPCSTR data_desc16,
  LPCSTR data_desc32, LPCSTR data_desc_smb, LPCSTR aux_desc16,
  LPCSTR aux_desc32, LPCSTR aux_desc_smb, DWORD flags, ...)
{
  if (!unc_server || !NetpIsUncComputerNameValid(unc_server))
    return 2351;
  return ERROR_NOT_SUPPORTED;
}

static BOOL dav_append(WCHAR *out, DWORD cap, DWORD *pos, LPCWSTR s, DWORD n)
{
    for (DWORD i = 0; i < n; i++) {
        if (out && *pos < cap)
            out[*pos] = s[i];
        (*pos)++;
    }
    return TRUE;
}

static BOOL dav_eq_ni(LPCWSTR a, LPCWSTR b, DWORD n)
{
    for (DWORD i = 0; i < n; i++) {
        WCHAR ca = a[i], cb = b[i];
        if (ca >= L'A' && ca <= L'Z')
            ca += 32;
        if (cb >= L'A' && cb <= L'Z')
            cb += 32;
        if (ca != cb)
            return FALSE;
    }
    return TRUE;
}

NETAPI DWORD WINAPI DavGetHTTPFromUNCPath(LPCWSTR unc, LPWSTR http, LPDWORD size)
{
    if (!unc || !size)
        return ERROR_INVALID_PARAMETER;
    if (unc[0] != L'\\' || unc[1] != L'\\' || !unc[2] || unc[2] == L'\\')
        return ERROR_INVALID_PARAMETER;
    LPCWSTR p = unc + 2;
    LPCWSTR slash = p;
    while (*slash && *slash != L'\\')
        slash++;
    /* split server[@SSL][@port] */
    LPCWSTR host_end = slash;
    BOOL ssl = FALSE;
    LPCWSTR port = nullptr;
    DWORD port_len = 0;
    BOOL has_at = FALSE;
    for (LPCWSTR q = p; q < slash; q++) {
        if (*q == L'@') {
            if (!has_at)
                host_end = q;
            has_at = TRUE;
            LPCWSTR tok = q + 1;
            LPCWSTR tok_end = tok;
            while (tok_end < slash && *tok_end != L'@')
                tok_end++;
            DWORD tlen = (DWORD)(tok_end - tok);
            if (tlen == 3 && dav_eq_ni(tok, L"ssl", 3)) {
                ssl = TRUE;
            } else if (tlen > 0) {
                BOOL digits = TRUE;
                for (DWORD i = 0; i < tlen; i++)
                    if (tok[i] < L'0' || tok[i] > L'9')
                        digits = FALSE;
                if (digits) {
                    port = tok;
                    port_len = tlen;
                }
            }
            q = tok_end - 1;
        }
    }
    if (host_end == p)
        return ERROR_INVALID_PARAMETER;
    LPCWSTR rest = *slash ? slash + 1 : slash;
    BOOL is_dav_root = FALSE;
    if (dav_eq_ni(rest, L"davwwwroot", 10) && (rest[10] == 0 || rest[10] == L'\\')) {
        is_dav_root = TRUE;
        rest += 10;
        if (*rest == L'\\')
            rest++;
    }
    if (!has_at && !is_dav_root)
        return ERROR_INVALID_PARAMETER;

    DWORD cap = http ? *size : 0;
    DWORD pos = 0;
    LPCWSTR scheme = ssl ? L"https://" : L"http://";
    dav_append(http, cap, &pos, scheme, ssl ? 8 : 7);
    dav_append(http, cap, &pos, p, (DWORD)(host_end - p));
    if (port_len) {
        dav_append(http, cap, &pos, L":", 1);
        dav_append(http, cap, &pos, port, port_len);
    }
    if (*rest) {
        dav_append(http, cap, &pos, L"/", 1);
        for (LPCWSTR r = rest; *r; r++) {
            WCHAR ch = (*r == L'\\') ? L'/' : *r;
            dav_append(http, cap, &pos, &ch, 1);
        }
    }
    WCHAR nul = 0;
    dav_append(http, cap, &pos, &nul, 1);
    if (!http || *size < pos) {
        *size = pos;
        return ERROR_INSUFFICIENT_BUFFER;
    }
    *size = pos;
    return ERROR_SUCCESS;
}

NETAPI DWORD WINAPI DavGetUNCFromHTTPPath(LPCWSTR url, LPWSTR unc, LPDWORD size)
{
    if (!url || !size)
        return ERROR_INVALID_PARAMETER;
    BOOL ssl = FALSE;
    LPCWSTR p = url;
    if (dav_eq_ni(p, L"https://", 8)) {
        ssl = TRUE;
        p += 8;
    } else if (dav_eq_ni(p, L"http://", 7)) {
        p += 7;
    } else {
        return ERROR_INVALID_PARAMETER;
    }
    LPCWSTR slash = p;
    while (*slash && *slash != L'/')
        slash++;
    LPCWSTR colon = nullptr;
    for (LPCWSTR q = p; q < slash; q++)
        if (*q == L':')
            colon = q;
    LPCWSTR host_end = colon ? colon : slash;
    if (host_end == p)
        return ERROR_INVALID_PARAMETER;

    DWORD cap = unc ? *size : 0;
    DWORD pos = 0;
    dav_append(unc, cap, &pos, L"\\\\", 2);
    dav_append(unc, cap, &pos, p, (DWORD)(host_end - p));
    if (ssl)
        dav_append(unc, cap, &pos, L"@SSL", 4);
    if (colon && colon + 1 < slash) {
        dav_append(unc, cap, &pos, L"@", 1);
        dav_append(unc, cap, &pos, colon + 1, (DWORD)(slash - (colon + 1)));
    }
    dav_append(unc, cap, &pos, L"\\DavWWWRoot", 11);
    for (LPCWSTR r = slash; *r; r++) {
        WCHAR ch = (*r == L'/') ? L'\\' : *r;
        dav_append(unc, cap, &pos, &ch, 1);
    }
    WCHAR nul = 0;
    dav_append(unc, cap, &pos, &nul, 1);
    if (!unc || *size < pos) {
        *size = pos;
        return ERROR_INSUFFICIENT_BUFFER;
    }
    *size = pos;
    return ERROR_SUCCESS;
}
