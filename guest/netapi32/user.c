/*
 * accounts and the machine's role. the only account is the logged on
 * user, a local administrator filtered by uac. the machine is a standalone
 * workgroup workstation, joined to no azure directory.
 */
#include <mime/nt.h>
#include <mime/ntrtl.h>
#include <mime/win32/winbase.h>

#define NETAPI DECLSPEC_EXPORT

typedef DWORD NET_API_STATUS;
typedef LPCWSTR LMCSTR;

#define NERR_Success 0
#define NERR_UserNotFound 2221
#define USER_PRIV_ADMIN 2
#define UF_SCRIPT 0x0001
#define UF_NORMAL_ACCOUNT 0x0200
#define UF_DONT_EXPIRE_PASSWD 0x10000
#define USER_MAXSTORAGE_UNLIMITED ((DWORD)-1)
#define TOKEN_QUERY 0x0008

NETAPI NET_API_STATUS WINAPI NetApiBufferAllocate(DWORD size, LPVOID *buffer);
NETAPI NET_API_STATUS WINAPI NetApiBufferFree(LPVOID buffer);

typedef BOOL(WINAPI *LOOKUP_ACCOUNT_SID)(LPCWSTR, PSID, LPWSTR, LPDWORD, LPWSTR, LPDWORD, PDWORD);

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

/* reads the sid and account name from the process token. */
static BOOL current_user(BYTE *sid, DWORD sid_size, WCHAR *name, DWORD name_size)
{
    HANDLE token;
    if (!NT_SUCCESS(NtOpenProcessToken(NtCurrentProcess(), TOKEN_QUERY, &token)))
        return FALSE;
    ULONG64 buffer[32];
    ULONG length;
    NTSTATUS status = NtQueryInformationToken(token, 1, buffer, sizeof(buffer), &length);
    NtClose(token);
    if (!NT_SUCCESS(status))
        return FALSE;
    const BYTE *s = (const BYTE *)buffer[0];
    DWORD n = 8 + 4 * s[1];
    if (n > sid_size)
        return FALSE;
    memcpy(sid, s, n);
    HMODULE advapi = LoadLibraryW(L"advapi32.dll");
    LOOKUP_ACCOUNT_SID lookup = advapi ? (LOOKUP_ACCOUNT_SID)GetProcAddress(advapi, "LookupAccountSidW") : nullptr;
    WCHAR domain[256];
    DWORD domain_size = RTL_NUMBER_OF(domain), use;
    BOOL ok = lookup && lookup(nullptr, (PSID)sid, name, &name_size, domain, &domain_size, &use);
    if (advapi)
        FreeLibrary(advapi);
    return ok;
}

typedef struct USER_INFO_1 {
    LPWSTR name, password;
    DWORD password_age, priv;
    LPWSTR home_dir, comment;
    DWORD flags;
    LPWSTR script_path;
} USER_INFO_1;

typedef struct USER_INFO_10 {
    LPWSTR name, comment, usr_comment, full_name;
} USER_INFO_10;

typedef struct USER_INFO_11 {
    LPWSTR name, comment, usr_comment, full_name;
    DWORD priv, auth_flags, password_age;
    LPWSTR home_dir, parms;
    DWORD last_logon, last_logoff, bad_pw_count, num_logons;
    LPWSTR logon_server;
    DWORD country_code;
    LPWSTR workstations;
    DWORD max_storage, units_per_week;
    PBYTE logon_hours;
    DWORD code_page;
} USER_INFO_11;

typedef struct USER_INFO_20 {
    LPWSTR name, full_name, comment;
    DWORD flags, user_id;
} USER_INFO_20;

typedef struct USER_INFO_23 {
    LPWSTR name, full_name, comment;
    DWORD flags;
    PSID sid;
} USER_INFO_23;

#define UNITS_PER_WEEK 168
#define USER_FLAGS (UF_SCRIPT | UF_NORMAL_ACCOUNT | UF_DONT_EXPIRE_PASSWD)

/* the logged on user is the only account; strings and the sid follow the fixed part. */
NETAPI NET_API_STATUS WINAPI NetUserGetInfo(LPCWSTR server, LPCWSTR user, DWORD level, LPBYTE *buffer)
{
    if (!buffer || !user)
        return ERROR_INVALID_PARAMETER;
    if (!local_server(server))
        return ERROR_BAD_NETPATH;
    SIZE_T fixed;
    switch (level) {
    case 0:
        fixed = sizeof(LPWSTR);
        break;
    case 1:
        fixed = sizeof(USER_INFO_1);
        break;
    case 10:
        fixed = sizeof(USER_INFO_10);
        break;
    case 11:
        fixed = sizeof(USER_INFO_11);
        break;
    case 20:
        fixed = sizeof(USER_INFO_20);
        break;
    case 23:
        fixed = sizeof(USER_INFO_23);
        break;
    default:
        return ERROR_INVALID_LEVEL;
    }
    BYTE sid[68];
    WCHAR name[256];
    if (!current_user(sid, sizeof(sid), name, RTL_NUMBER_OF(name)) || _wcsicmp(user, name))
        return NERR_UserNotFound;
    SIZE_T name_bytes = (wcslen(name) + 1) * sizeof(WCHAR), sid_bytes = 8 + 4 * sid[1];
    fixed = (fixed + 7) & ~(SIZE_T)7;
    SIZE_T size = fixed + name_bytes + sizeof(WCHAR) + sid_bytes + 8 + UNITS_PER_WEEK / 8;
    BYTE *out;
    NET_API_STATUS status = NetApiBufferAllocate((DWORD)size, (LPVOID *)&out);
    if (status)
        return status;
    memset(out, 0, size);
    LPWSTR text = (LPWSTR)(out + fixed), empty = (LPWSTR)((BYTE *)text + name_bytes);
    memcpy(text, name, name_bytes);
    PSID copy = (PSID)(((ULONG_PTR)(empty + 1) + 7) & ~(ULONG_PTR)7);
    memcpy(copy, sid, sid_bytes);
    PBYTE hours = (PBYTE)copy + sid_bytes;
    memset(hours, 0xFF, UNITS_PER_WEEK / 8);
    switch (level) {
    case 0:
        *(LPWSTR *)out = text;
        break;
    case 1:
        *(USER_INFO_1 *)out = (USER_INFO_1){text, nullptr, 0, USER_PRIV_ADMIN, empty, empty, USER_FLAGS, empty};
        break;
    case 10:
        *(USER_INFO_10 *)out = (USER_INFO_10){text, empty, empty, empty};
        break;
    case 11:
        *(USER_INFO_11 *)out = (USER_INFO_11){
            .name = text, .comment = empty, .usr_comment = empty, .full_name = empty, .priv = USER_PRIV_ADMIN,
            .home_dir = empty, .parms = empty, .logon_server = (LPWSTR)L"\\\\*", .workstations = empty,
            .max_storage = USER_MAXSTORAGE_UNLIMITED, .units_per_week = UNITS_PER_WEEK, .logon_hours = hours};
        break;
    case 20:
        *(USER_INFO_20 *)out = (USER_INFO_20){text, empty, empty, USER_FLAGS, ((DWORD *)(sid + 8))[sid[1] - 1]};
        break;
    case 23:
        *(USER_INFO_23 *)out = (USER_INFO_23){text, empty, empty, USER_FLAGS, copy};
        break;
    }
    *buffer = out;
    return NERR_Success;
}

#define FILTER_NORMAL_ACCOUNT 0x0002

/* the one account makes a list of one, since the fixed part of an entry is the same as the one of a single account. */
NETAPI NET_API_STATUS WINAPI NetUserEnum(LPCWSTR server, DWORD level, DWORD filter, LPBYTE *buffer, DWORD preferred,
                                         LPDWORD entries, LPDWORD total, PDWORD_PTR resume)
{
    if (!buffer || !entries || !total)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    *entries = *total = 0;
    if (!local_server(server))
        return ERROR_BAD_NETPATH;
    BYTE sid[68];
    WCHAR name[256];
    if (!current_user(sid, sizeof(sid), name, RTL_NUMBER_OF(name)))
        return NERR_UserNotFound;
    NET_API_STATUS status = NetUserGetInfo(server, name, level, buffer);
    if (status)
        return status;
    /* asking only for kinds of account the machine has none of leaves the list empty. */
    if (filter && !(filter & FILTER_NORMAL_ACCOUNT)) {
        NetApiBufferFree(*buffer);
        *buffer = nullptr;
        return NERR_Success;
    }
    *entries = *total = 1;
    return NERR_Success;
}

typedef enum {
    DsRole_RoleStandaloneWorkstation,
} DSROLE_MACHINE_ROLE;

typedef struct DSROLE_PRIMARY_DOMAIN_INFO_BASIC {
    DSROLE_MACHINE_ROLE MachineRole;
    ULONG Flags;
    LPWSTR DomainNameFlat;
    LPWSTR DomainNameDns;
    LPWSTR DomainForestName;
    GUID DomainGuid;
} DSROLE_PRIMARY_DOMAIN_INFO_BASIC;

#define DsRolePrimaryDomainInfoBasic 1
#define DsRoleUpgradeStatus 2
#define DsRoleOperationState 3

NETAPI DWORD WINAPI DsRoleGetPrimaryDomainInformation(LPCWSTR server, DWORD level, PBYTE *buffer)
{
    if (!buffer)
        return ERROR_INVALID_PARAMETER;
    if (!local_server(server))
        return ERROR_BAD_NETPATH;
    static const WCHAR workgroup[] = L"WORKGROUP";
    SIZE_T size;
    switch (level) {
    case DsRolePrimaryDomainInfoBasic:
        size = sizeof(DSROLE_PRIMARY_DOMAIN_INFO_BASIC) + sizeof(workgroup);
        break;
    case DsRoleUpgradeStatus:
        size = 2 * sizeof(DWORD);
        break;
    case DsRoleOperationState:
        size = sizeof(DWORD);
        break;
    default:
        return ERROR_INVALID_PARAMETER;
    }
    BYTE *out = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, size);
    if (!out)
        return ERROR_NOT_ENOUGH_MEMORY;
    if (level == DsRolePrimaryDomainInfoBasic) {
        DSROLE_PRIMARY_DOMAIN_INFO_BASIC *basic = (DSROLE_PRIMARY_DOMAIN_INFO_BASIC *)out;
        basic->MachineRole = DsRole_RoleStandaloneWorkstation;
        basic->DomainNameFlat = (LPWSTR)(basic + 1);
        memcpy(basic->DomainNameFlat, workgroup, sizeof(workgroup));
    }
    *buffer = out;
    return ERROR_SUCCESS;
}

NETAPI void WINAPI DsRoleFreeMemory(PVOID buffer)
{
    if (buffer)
        LocalFree(buffer);
}

/* a machine joined to no directory gets success and no information. */
NETAPI HRESULT WINAPI NetGetAadJoinInformation(LPCWSTR tenant, PVOID *info)
{
    if (!info)
        return E_INVALIDARG;
    *info = nullptr;
    return S_OK;
}

NETAPI void WINAPI NetFreeAadJoinInformation(PVOID info)
{
  if (info)
    LocalFree(info);
}

#define NERR_NotPrimary_ 2226
#define DOMAIN_GROUP_RID_USERS_ 513
#define MSA_INFO_NOT_SERVICE_ 1
#define MSA_INFO_GOOD_ 5
#define SERVICE_ACCOUNT_ADD_FLAG 1
#define STATUS_BAD_NETWORK_PATH_ ((NTSTATUS)0xC00000BE)

typedef struct NET_DISPLAY_USER_ {
  LPWSTR usri1_name;
  LPWSTR usri1_comment;
  DWORD usri1_flags;
  LPWSTR usri1_full_name;
  DWORD usri1_user_id;
  DWORD usri1_next_index;
} NET_DISPLAY_USER_;

typedef struct NET_DISPLAY_GROUP_ {
  LPWSTR grpi3_name;
  LPWSTR grpi3_comment;
  DWORD grpi3_group_id;
  DWORD grpi3_attributes;
  DWORD grpi3_next_index;
} NET_DISPLAY_GROUP_;

NETAPI NET_API_STATUS WINAPI NetQueryDisplayInformation(
  LPCWSTR server, DWORD level, DWORD index, DWORD entries_requested,
  DWORD pref_max_len, LPDWORD returned_count, PVOID *sorted_buffer)
{
  if (!returned_count || !sorted_buffer)
    return ERROR_INVALID_PARAMETER;

  *returned_count = 0;
  *sorted_buffer = nullptr;

  if (level < 1 || level > 3)
    return ERROR_INVALID_LEVEL;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;
  if (!entries_requested || index > 0)
    return NERR_Success;

  if (level == 1) {
    BYTE sid[68];
    WCHAR name[256];
    if (!current_user(sid, sizeof(sid), name, RTL_NUMBER_OF(name)))
      return NERR_Success;

    SIZE_T name_bytes = (wcslen(name) + 1) * sizeof(WCHAR);
    SIZE_T fixed = (sizeof(NET_DISPLAY_USER_) + 7) & ~(SIZE_T)7;
    SIZE_T size = fixed + name_bytes + sizeof(WCHAR);
    BYTE *out;
    NET_API_STATUS status = NetApiBufferAllocate((DWORD)size, (LPVOID *)&out);
    if (status)
      return status;

    memset(out, 0, size);
    LPWSTR text = (LPWSTR)(out + fixed);
    LPWSTR empty = (LPWSTR)((BYTE *)text + name_bytes);
    memcpy(text, name, name_bytes);

    DWORD rid = ((DWORD *)(sid + 8))[sid[1] - 1];
    *(NET_DISPLAY_USER_ *)out = (NET_DISPLAY_USER_){
      .usri1_name = text,
      .usri1_comment = empty,
      .usri1_flags = USER_FLAGS,
      .usri1_full_name = empty,
      .usri1_user_id = rid,
      .usri1_next_index = 1,
    };

    *returned_count = 1;
    *sorted_buffer = out;
    return NERR_Success;
  }

  if (level == 3) {
    static const WCHAR none_name[] = L"None";
    SIZE_T fixed = (sizeof(NET_DISPLAY_GROUP_) + 7) & ~(SIZE_T)7;
    SIZE_T size = fixed + sizeof(none_name) + sizeof(WCHAR);
    BYTE *out;
    NET_API_STATUS status = NetApiBufferAllocate((DWORD)size, (LPVOID *)&out);
    if (status)
      return status;

    memset(out, 0, size);
    LPWSTR text = (LPWSTR)(out + fixed);
    LPWSTR empty = (LPWSTR)((BYTE *)text + sizeof(none_name));
    memcpy(text, none_name, sizeof(none_name));

    *(NET_DISPLAY_GROUP_ *)out = (NET_DISPLAY_GROUP_){
      .grpi3_name = text,
      .grpi3_comment = empty,
      .grpi3_group_id = DOMAIN_GROUP_RID_USERS_,
      .grpi3_attributes = 7,
      .grpi3_next_index = 1,
    };

    *returned_count = 1;
    *sorted_buffer = out;
    return NERR_Success;
  }

  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetGetDisplayInformationIndex(
  LPCWSTR server, DWORD level, LPCWSTR prefix, LPDWORD index)
{
  if (!index)
    return ERROR_INVALID_PARAMETER;

  *index = 0;

  if (level < 1 || level > 3)
    return ERROR_INVALID_LEVEL;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;
  if (!prefix || !*prefix)
    return NERR_Success;

  if (level == 1) {
    BYTE sid[68];
    WCHAR name[256];
    if (current_user(sid, sizeof(sid), name, RTL_NUMBER_OF(name)) &&
        _wcsicmp(prefix, name) > 0)
      *index = 1;
  }
  else if (level == 3) {
    if (_wcsicmp(prefix, L"None") > 0)
      *index = 1;
  }

  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetGroupSetInfo(
  LPCWSTR server, LPCWSTR group, DWORD level, LPBYTE buf, LPDWORD parm_err)
{
  if (parm_err)
    *parm_err = 0;
  if (!group || !buf)
    return ERROR_INVALID_PARAMETER;
  if (level != 0 && level != 1 && level != 2 &&
      level != 1002 && level != 1005)
    return ERROR_INVALID_LEVEL;
  return local_server(server) ? NERR_NotPrimary_ : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetGroupSetUsers(
  LPCWSTR server, LPCWSTR group, DWORD level, LPBYTE buf, DWORD total_entries)
{
  if (!group || (!buf && total_entries))
    return ERROR_INVALID_PARAMETER;
  if (level != 0 && level != 1)
    return ERROR_INVALID_LEVEL;
  return local_server(server) ? NERR_NotPrimary_ : ERROR_BAD_NETPATH;
}

#define MAX_SERVICE_ACCOUNTS 16

typedef struct SERVICE_ACCOUNT_ENTRY {
  BOOL Used;
  WCHAR Name[256];
} SERVICE_ACCOUNT_ENTRY;

static SRWLOCK g_svc_acct_lock = SRWLOCK_INIT;
static SERVICE_ACCOUNT_ENTRY g_svc_accts[MAX_SERVICE_ACCOUNTS];

NETAPI NTSTATUS WINAPI NetAddServiceAccount(
  LPWSTR server, LPWSTR account_name, LPWSTR reserved, DWORD flags)
{
  if (!account_name || !*account_name || reserved)
    return STATUS_INVALID_PARAMETER;
  if (!local_server(server))
    return STATUS_BAD_NETWORK_PATH_;
  if (flags & ~SERVICE_ACCOUNT_ADD_FLAG)
    return STATUS_INVALID_PARAMETER;

  AcquireSRWLockExclusive(&g_svc_acct_lock);

  int free_idx = -1;
  for (int i = 0; i < MAX_SERVICE_ACCOUNTS; i++) {
    if (g_svc_accts[i].Used) {
      if (!_wcsicmp(g_svc_accts[i].Name, account_name)) {
        ReleaseSRWLockExclusive(&g_svc_acct_lock);
        return STATUS_SUCCESS;
      }
    }
    else if (free_idx < 0) {
      free_idx = i;
    }
  }

  if (free_idx < 0) {
    ReleaseSRWLockExclusive(&g_svc_acct_lock);
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  SIZE_T len = wcslen(account_name);
  if (len >= RTL_NUMBER_OF(g_svc_accts[free_idx].Name)) {
    ReleaseSRWLockExclusive(&g_svc_acct_lock);
    return STATUS_NAME_TOO_LONG;
  }

  memcpy(g_svc_accts[free_idx].Name, account_name, (len + 1) * sizeof(WCHAR));
  g_svc_accts[free_idx].Used = TRUE;

  ReleaseSRWLockExclusive(&g_svc_acct_lock);
  return STATUS_SUCCESS;
}

NETAPI NTSTATUS WINAPI NetRemoveServiceAccount(
  LPWSTR server, LPWSTR account_name, DWORD flags)
{
  if (!account_name || !*account_name)
    return STATUS_INVALID_PARAMETER;
  if (!local_server(server))
    return STATUS_BAD_NETWORK_PATH_;

  AcquireSRWLockExclusive(&g_svc_acct_lock);

  for (int i = 0; i < MAX_SERVICE_ACCOUNTS; i++) {
    if (g_svc_accts[i].Used && !_wcsicmp(g_svc_accts[i].Name, account_name)) {
      g_svc_accts[i].Used = FALSE;
      g_svc_accts[i].Name[0] = 0;
      ReleaseSRWLockExclusive(&g_svc_acct_lock);
      return STATUS_SUCCESS;
    }
  }

  ReleaseSRWLockExclusive(&g_svc_acct_lock);
  return STATUS_OBJECT_NAME_NOT_FOUND;
}

NETAPI NTSTATUS WINAPI NetQueryServiceAccount(
  LPWSTR server, LPWSTR account_name, DWORD info_level, PBYTE *buffer)
{
  if (!buffer)
    return STATUS_INVALID_PARAMETER;

  *buffer = nullptr;

  if (!account_name || !*account_name)
    return STATUS_INVALID_PARAMETER;
  if (info_level != 1)
    return STATUS_INVALID_INFO_CLASS;
  if (!local_server(server))
    return STATUS_BAD_NETWORK_PATH_;

  BOOL found = FALSE;
  AcquireSRWLockShared(&g_svc_acct_lock);
  for (int i = 0; i < MAX_SERVICE_ACCOUNTS; i++) {
    if (g_svc_accts[i].Used && !_wcsicmp(g_svc_accts[i].Name, account_name)) {
      found = TRUE;
      break;
    }
  }
  ReleaseSRWLockShared(&g_svc_acct_lock);

  DWORD *info = nullptr;
  if (NetApiBufferAllocate(2 * sizeof(DWORD), (LPVOID *)&info) != NERR_Success)
    return STATUS_NO_MEMORY;

  info[0] = found ? MSA_INFO_GOOD_ : MSA_INFO_NOT_SERVICE_;
  info[1] = 0;
  *buffer = (PBYTE)info;
  return STATUS_SUCCESS;
}

NETAPI NTSTATUS WINAPI NetIsServiceAccount(
  LPWSTR server, LPWSTR account_name, BOOL *is_service)
{
  if (!is_service)
    return STATUS_INVALID_PARAMETER;

  *is_service = FALSE;

  PBYTE info = nullptr;
  NTSTATUS st = NetQueryServiceAccount(server, account_name, 1, &info);
  if (NT_SUCCESS(st) && info) {
    *is_service = (*(DWORD *)info == MSA_INFO_GOOD_);
    NetApiBufferFree(info);
  }
  return st;
}

NETAPI NTSTATUS WINAPI NetIsServiceAccount2(
  LPWSTR server, LPWSTR account_name, BOOL *is_service, DWORD *flags)
{
  if (!is_service || !flags)
    return STATUS_INVALID_PARAMETER;

  *is_service = FALSE;
  *flags = 0;

  PBYTE info = nullptr;
  NTSTATUS st = NetQueryServiceAccount(server, account_name, 1, &info);
  if (NT_SUCCESS(st) && info) {
    *is_service = (*(DWORD *)info == MSA_INFO_GOOD_);
    *flags = ((DWORD *)info)[1];
    NetApiBufferFree(info);
  }
  return st;
}

NETAPI NTSTATUS WINAPI NetEnumerateServiceAccounts(
  LPWSTR server, DWORD flags, DWORD *accounts_count, LPWSTR **accounts)
{
  if (!accounts_count || !accounts)
    return STATUS_INVALID_PARAMETER;

  *accounts_count = 0;
  *accounts = nullptr;

  if (flags)
    return STATUS_INVALID_PARAMETER;
  if (!local_server(server))
    return STATUS_BAD_NETWORK_PATH_;

  AcquireSRWLockShared(&g_svc_acct_lock);

  DWORD count = 0;
  SIZE_T str_bytes = 0;
  for (int i = 0; i < MAX_SERVICE_ACCOUNTS; i++) {
    if (g_svc_accts[i].Used) {
      count++;
      str_bytes += (wcslen(g_svc_accts[i].Name) + 1) * sizeof(WCHAR);
    }
  }

  if (!count) {
    ReleaseSRWLockShared(&g_svc_acct_lock);
    return STATUS_SUCCESS;
  }

  SIZE_T ptr_bytes = count * sizeof(LPWSTR);
  BYTE *buf = nullptr;
  if (NetApiBufferAllocate((DWORD)(ptr_bytes + str_bytes), (LPVOID *)&buf) !=
      NERR_Success) {
    ReleaseSRWLockShared(&g_svc_acct_lock);
    return STATUS_NO_MEMORY;
  }

  LPWSTR *ptrs = (LPWSTR *)buf;
  BYTE *cur = buf + ptr_bytes;
  DWORD out_idx = 0;
  for (int i = 0; i < MAX_SERVICE_ACCOUNTS; i++) {
    if (g_svc_accts[i].Used) {
      SIZE_T n = (wcslen(g_svc_accts[i].Name) + 1) * sizeof(WCHAR);
      memcpy(cur, g_svc_accts[i].Name, n);
      ptrs[out_idx++] = (LPWSTR)cur;
      cur += n;
    }
  }

  ReleaseSRWLockShared(&g_svc_acct_lock);
  *accounts_count = count;
  *accounts = ptrs;
  return STATUS_SUCCESS;
}

NETAPI NET_API_STATUS WINAPI RxNetAccessAdd(
  LPCWSTR server, DWORD level, LPBYTE buf, LPDWORD parm_err)
{
  if (parm_err)
    *parm_err = 0;
  if (!buf)
    return ERROR_INVALID_PARAMETER;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI RxNetAccessDel(LPCWSTR server, LPCWSTR resource)
{
  if (!resource)
    return ERROR_INVALID_PARAMETER;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI RxNetAccessEnum(
  LPCWSTR server, LPCWSTR base_path, DWORD recursive, DWORD level,
  LPBYTE *bufptr, DWORD pref_max_len, LPDWORD entries_read,
  LPDWORD total_entries, LPDWORD resume_handle)
{
  if (bufptr)
    *bufptr = nullptr;
  if (entries_read)
    *entries_read = 0;
  if (total_entries)
    *total_entries = 0;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI RxNetAccessGetInfo(
  LPCWSTR server, LPCWSTR resource, DWORD level, LPBYTE *bufptr)
{
  if (bufptr)
    *bufptr = nullptr;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI RxNetAccessGetUserPerms(
  LPCWSTR server, LPCWSTR user_name, LPCWSTR resource, LPDWORD perms)
{
  if (perms)
    *perms = 0;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI RxNetAccessSetInfo(
  LPCWSTR server, LPCWSTR resource, DWORD level, LPBYTE buf, LPDWORD parm_err)
{
  if (parm_err)
    *parm_err = 0;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetAccessAdd(
  LPCWSTR server, DWORD level, LPBYTE buf, LPDWORD parm_err)
{
  return RxNetAccessAdd(server, level, buf, parm_err);
}

NETAPI NET_API_STATUS WINAPI NetAccessDel(LPCWSTR server, LPCWSTR resource)
{
  return RxNetAccessDel(server, resource);
}

NETAPI NET_API_STATUS WINAPI NetAccessEnum(
  LPCWSTR server, LPCWSTR base_path, DWORD recursive, DWORD level,
  LPBYTE *bufptr, DWORD pref_max_len, LPDWORD entries_read,
  LPDWORD total_entries, LPDWORD resume_handle)
{
  return RxNetAccessEnum(server, base_path, recursive, level, bufptr,
                         pref_max_len, entries_read, total_entries,
                         resume_handle);
}

NETAPI NET_API_STATUS WINAPI NetAccessGetInfo(
  LPCWSTR server, LPCWSTR resource, DWORD level, LPBYTE *bufptr)
{
  return RxNetAccessGetInfo(server, resource, level, bufptr);
}

NETAPI NET_API_STATUS WINAPI NetAccessGetUserPerms(
  LPCWSTR server, LPCWSTR user_name, LPCWSTR resource, LPDWORD perms)
{
  return RxNetAccessGetUserPerms(server, user_name, resource, perms);
}

NETAPI NET_API_STATUS WINAPI NetAccessSetInfo(
  LPCWSTR server, LPCWSTR resource, DWORD level, LPBYTE buf, LPDWORD parm_err)
{
  return RxNetAccessSetInfo(server, resource, level, buf, parm_err);
}

NETAPI NET_API_STATUS WINAPI RxNetUserPasswordSet(
  LPCWSTR server, LPCWSTR user, LPCWSTR old_pw, LPCWSTR new_pw)
{
  if (!user || !old_pw || !new_pw)
    return ERROR_INVALID_PARAMETER;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetAlertRaise(
  LPCWSTR alert_event_name, LPVOID buffer, DWORD buffer_size)
{
  if (!alert_event_name || !buffer)
    return ERROR_INVALID_PARAMETER;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetAlertRaiseEx(
  LPCWSTR alert_event_name, LPVOID variable_info, DWORD variable_info_size,
  LPCWSTR service_name)
{
  if (!alert_event_name || !service_name)
    return ERROR_INVALID_PARAMETER;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetAuditClear(
  LPCWSTR server, LPCWSTR backup_file, LPCWSTR service)
{
  (void)server;
  (void)backup_file;
  if (service && !*service) {
    return ERROR_INVALID_PARAMETER;
  }
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetAuditRead(
  LPCWSTR server, LPCWSTR service, PVOID audit_log_handle, DWORD offset,
  LPDWORD reserved1, DWORD reserved2, DWORD offset_flag, LPBYTE *bufptr,
  DWORD pref_max_len, LPDWORD bytes_read, LPDWORD total_available)
{
  if (bufptr)
    *bufptr = nullptr;
  if (bytes_read)
    *bytes_read = 0;
  if (total_available)
    *total_available = 0;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetAuditWrite(
  DWORD type, LPBYTE buf, DWORD num_bytes, LPCWSTR service, LPBYTE reserved)
{
  (void)type;
  (void)service;
  (void)reserved;
  if (num_bytes > 0 && !buf) {
    return ERROR_INVALID_PARAMETER;
  }
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetErrorLogClear(
  LPCWSTR server, LPCWSTR backup_file, LPBYTE reserved)
{
  (void)server;
  (void)reserved;
  if (backup_file && !*backup_file) {
    return ERROR_INVALID_PARAMETER;
  }
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetErrorLogRead(
  LPCWSTR server, LPWSTR reserved1, PVOID error_log_handle, DWORD offset,
  LPDWORD reserved2, DWORD reserved3, DWORD offset_flag, LPBYTE *bufptr,
  DWORD pref_max_size, LPDWORD bytes_returned, LPDWORD total_available)
{
  if (bufptr)
    *bufptr = nullptr;
  if (bytes_returned)
    *bytes_returned = 0;
  if (total_available)
    *total_available = 0;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetErrorLogWrite(
  LPBYTE reserved1, DWORD code, LPCWSTR component, LPBYTE buffer,
  DWORD num_bytes, LPBYTE msg_buf, DWORD str_count, LPBYTE reserved2)
{
  (void)reserved1;
  (void)code;
  (void)msg_buf;
  (void)str_count;
  (void)reserved2;
  if (!component || (num_bytes > 0 && !buffer)) {
    return ERROR_INVALID_PARAMETER;
  }
  return ERROR_NOT_SUPPORTED;
}
