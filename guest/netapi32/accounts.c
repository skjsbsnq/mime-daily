/*
 * users, groups and shares. the machine is a workstation whose only account is the logged on user, with no writable
 * account database and no server service: reads answer for that account, writes are refused, and a domain controller
 * lookup finds no such domain.
 */
#include <mime/nt.h>
#include <mime/win32/winbase.h>

#define NETAPI DECLSPEC_EXPORT

typedef DWORD NET_API_STATUS;
typedef LPCWSTR LMCSTR;

#define NERR_Success 0
#define NERR_ServerNotStarted 2114
#define NERR_UserNotFound 2221
#define NERR_GroupNotFound 2220
#define MAX_PREFERRED_LENGTH ((DWORD)-1)
#define ERROR_NO_SUCH_DOMAIN_CODE 1355

NETAPI NET_API_STATUS WINAPI NetApiBufferAllocate(DWORD size, LPVOID *buffer);
NETAPI NET_API_STATUS WINAPI NetApiBufferFree(LPVOID buffer);

/* the groups that programs made, in aliases.c. */
DWORD AliasNames(PWSTR **names);
DWORD AliasStockCount(void);
PCWSTR AliasStockName(DWORD index);
PCWSTR AliasStockComment(DWORD index);
void AliasFreeNames(PWSTR *names, DWORD count);
PWSTR AliasComment(PCWSTR name);
DWORD AliasMemberSids(PCWSTR name, BYTE ***sids);
void AliasFreeSids(BYTE **sids, DWORD count);
DWORD AliasMemberName(const BYTE *sid, PWSTR name, DWORD chars, DWORD *use);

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

static BOOL user_name(WCHAR *name, DWORD size)
{
    typedef BOOL (WINAPI *GET_USER_NAME)(LPWSTR, LPDWORD);
    HMODULE advapi = LoadLibraryW(L"advapi32.dll");
    GET_USER_NAME get = advapi ? (GET_USER_NAME)GetProcAddress(advapi, "GetUserNameW") : nullptr;
    BOOL ok = get && get(name, &size);
    if (advapi)
        FreeLibrary(advapi);
    return ok;
}

static BOOL logged_on_user(LMCSTR user)
{
    WCHAR name[257];
    return user && user_name(name, RTL_NUMBER_OF(name)) && !_wcsicmp(user, name);
}

typedef struct NAME_ENTRY {
    PCWSTR Name;
    PCWSTR Comment;
    DWORD Attributes;
} NAME_ENTRY;

/* the buffer holds the fixed parts, then their strings. */
static NET_API_STATUS name_list(const NAME_ENTRY *entries, DWORD count, DWORD level, BOOL with_comment_or_attribute,
                                LPBYTE *buffer, DWORD *returned, DWORD *total)
{
    SIZE_T entry_size = level ? 2 * sizeof(PVOID) : sizeof(PVOID);
    SIZE_T bytes = entry_size * count;
    for (DWORD i = 0; i < count; i++) {
        bytes += (wcslen(entries[i].Name) + 1) * sizeof(WCHAR);
        if (level && with_comment_or_attribute && entries[i].Comment)
            bytes += (wcslen(entries[i].Comment) + 1) * sizeof(WCHAR);
    }
    BYTE *memory;
    NET_API_STATUS status = NetApiBufferAllocate((DWORD)bytes, (LPVOID *)&memory);
    if (status)
        return status;
    BYTE *strings = memory + entry_size * count;
    for (DWORD i = 0; i < count; i++) {
        PVOID *fields = (PVOID *)(memory + entry_size * i);
        SIZE_T length = (wcslen(entries[i].Name) + 1) * sizeof(WCHAR);
        memcpy(strings, entries[i].Name, length);
        fields[0] = strings;
        strings += length;
        if (level) {
            if (with_comment_or_attribute && entries[i].Comment) {
                length = (wcslen(entries[i].Comment) + 1) * sizeof(WCHAR);
                memcpy(strings, entries[i].Comment, length);
                fields[1] = strings;
                strings += length;
            } else if (!with_comment_or_attribute)
                *(DWORD *)&fields[1] = entries[i].Attributes;
        }
    }
    *buffer = memory;
    *returned = *total = count;
    return NERR_Success;
}

/* the aliases of the account database, which are the two the account belongs to. */
static const NAME_ENTRY local_groups[] = {
    {L"Administrators", L"Administrators have complete and unrestricted access to the computer/domain", 0},
    {L"Users", L"Users are prevented from making accidental or intentional system-wide changes and can run most applications", 0}};

NETAPI NET_API_STATUS WINAPI NetUserGetLocalGroups(LMCSTR server, LMCSTR user, DWORD level, DWORD flags,
                                                    LPBYTE *buffer, DWORD preferred, LPDWORD entries, LPDWORD total)
{
    if (!buffer || !entries || !total || !user)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    *entries = *total = 0;
    if (level > 1)
        return ERROR_INVALID_LEVEL;
    if (!local_server(server))
        return ERROR_BAD_NETPATH;
    if (!logged_on_user(user))
        return NERR_UserNotFound;
    return name_list(local_groups, RTL_NUMBER_OF(local_groups), level, TRUE, buffer, entries, total);
}

/* the account has no global groups but None, which every local account has. */
NETAPI NET_API_STATUS WINAPI NetUserGetGroups(LMCSTR server, LMCSTR user, DWORD level, LPBYTE *buffer, DWORD preferred,
                                              LPDWORD entries, LPDWORD total)
{
    if (!buffer || !entries || !total || !user)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    *entries = *total = 0;
    if (level > 1)
        return ERROR_INVALID_LEVEL;
    if (!local_server(server))
        return ERROR_BAD_NETPATH;
    if (!logged_on_user(user))
        return NERR_UserNotFound;
    /* 7 is SE_GROUP_MANDATORY | SE_GROUP_ENABLED_BY_DEFAULT | SE_GROUP_ENABLED. */
    static const NAME_ENTRY groups[] = {{L"None", nullptr, 7}};
    return name_list(groups, RTL_NUMBER_OF(groups), level, FALSE, buffer, entries, total);
}

/* the account database is read only. */
static NET_API_STATUS refuse(LMCSTR server)
{
    return local_server(server) ? ERROR_NOT_SUPPORTED : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetUserAdd(LMCSTR server, DWORD level, LPBYTE buffer, LPDWORD parameter)
{
    if (!buffer)
        return ERROR_INVALID_PARAMETER;
    if (level < 1 || level > 4)
        return ERROR_INVALID_LEVEL;
    return refuse(server);
}

NETAPI NET_API_STATUS WINAPI NetUserDel(LMCSTR server, LMCSTR user)
{
    return user ? refuse(server) : ERROR_INVALID_PARAMETER;
}

NETAPI NET_API_STATUS WINAPI NetUserSetInfo(LMCSTR server, LMCSTR user, DWORD level, LPBYTE buffer, LPDWORD parameter)
{
    if (!user || !buffer)
        return ERROR_INVALID_PARAMETER;
    return refuse(server);
}

NETAPI NET_API_STATUS WINAPI NetGroupAddUser(LMCSTR server, LMCSTR group, LMCSTR user)
{
    return group && user ? refuse(server) : ERROR_INVALID_PARAMETER;
}

NETAPI NET_API_STATUS WINAPI NetGroupDelUser(LMCSTR server, LMCSTR group, LMCSTR user)
{
    return group && user ? refuse(server) : ERROR_INVALID_PARAMETER;
}

/* the server service is not running, so there are no shares to read, change or end. */
NETAPI NET_API_STATUS WINAPI NetShareDel(LMCSTR server, LMCSTR share, DWORD reserved)
{
    if (!share)
        return ERROR_INVALID_PARAMETER;
    return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetShareSetInfo(LMCSTR server, LMCSTR share, DWORD level, LPBYTE buffer, LPDWORD parameter)
{
    if (!share || !buffer)
        return ERROR_INVALID_PARAMETER;
    return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetShareGetInfo(LMCSTR server, LMCSTR share, DWORD level, LPBYTE *buffer)
{
    if (!share || !buffer)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    return local_server(server) ? NERR_ServerNotStarted : ERROR_BAD_NETPATH;
}

/* a workgroup machine has no domain, and so no controller of one. */
NETAPI DWORD WINAPI DsGetDcNameW(LMCSTR computer, LMCSTR domain, GUID *guid, LMCSTR site, ULONG flags, PVOID *info)
{
    if (!info)
        return ERROR_INVALID_PARAMETER;
    *info = nullptr;
    if (computer && *computer && !local_server(computer))
        return ERROR_BAD_NETPATH;
    return ERROR_NO_SUCH_DOMAIN_CODE;
}

NETAPI NET_API_STATUS WINAPI NetLocalGroupEnum(LMCSTR server, DWORD level, LPBYTE *buffer, DWORD preferred,
                                               LPDWORD entries, LPDWORD total, PDWORD_PTR resume)
{
    if (!buffer || !entries || !total)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    *entries = *total = 0;
    if (level > 1)
        return ERROR_INVALID_LEVEL;
    if (!local_server(server))
        return ERROR_BAD_NETPATH;
    /* the groups of the machine, then the ones programs made. */
    PWSTR *made;
    DWORD made_count = AliasNames(&made), stock_count = AliasStockCount();
    DWORD first = RTL_NUMBER_OF(local_groups), made_first = first + stock_count, count = made_first + made_count;
    NAME_ENTRY *list = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, count * sizeof(NAME_ENTRY));
    if (!list) {
        AliasFreeNames(made, made_count);
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    memcpy(list, local_groups, sizeof(local_groups));
    for (DWORD i = 0; i < stock_count; i++) {
        list[first + i].Name = AliasStockName(i);
        list[first + i].Comment = AliasStockComment(i);
    }
    for (DWORD i = 0; i < made_count; i++) {
        list[made_first + i].Name = made[i];
        list[made_first + i].Comment = AliasComment(made[i]);
    }
    NET_API_STATUS status = name_list(list, count, level, TRUE, buffer, entries, total);
    for (DWORD i = 0; i < made_count; i++)
        LocalFree((PVOID)list[made_first + i].Comment);
    LocalFree(list);
    AliasFreeNames(made, made_count);
    return status;
}

/* the policy of the accounts, which is the default of a client. */
typedef struct USER_MODALS_0 {
    DWORD MinPasswordLength, MaxPasswordAge, MinPasswordAge, ForceLogoff, PasswordHistoryLength;
} USER_MODALS_0;

typedef struct USER_MODALS_3 {
    DWORD LockoutDuration, LockoutObservationWindow, LockoutThreshold;
} USER_MODALS_3;

NETAPI NET_API_STATUS WINAPI NetUserModalsGet(LMCSTR server, DWORD level, LPBYTE *buffer)
{
    if (!buffer)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    if (!local_server(server))
        return ERROR_BAD_NETPATH;
    switch (level) {
    case 0: {
        USER_MODALS_0 *info;
        NET_API_STATUS status = NetApiBufferAllocate(sizeof(*info), (LPVOID *)&info);
        if (status)
            return status;
        /* no minimum length, passwords last 42 days, there is no history and no forced logoff. */
        *info = (USER_MODALS_0){0, 42 * 24 * 3600, 0, 0xFFFFFFFF, 0};
        *buffer = (LPBYTE)info;
        return NERR_Success;
    }
    case 3: {
        USER_MODALS_3 *info;
        NET_API_STATUS status = NetApiBufferAllocate(sizeof(*info), (LPVOID *)&info);
        if (status)
            return status;
        *info = (USER_MODALS_3){30 * 60, 30 * 60, 0};
        *buffer = (LPBYTE)info;
        return NERR_Success;
    }
    case 1:
    case 2:
    case 1001:
    case 1002:
    case 1003:
    case 1004:
    case 1005:
    case 1006:
    case 1007:
    case 1008:
    case 1009:
    case 1010:
    case 1011:
        return ERROR_NOT_SUPPORTED;
    default:
        return ERROR_INVALID_LEVEL;
    }
}

NETAPI NET_API_STATUS WINAPI NetUserModalsSet(LMCSTR server, DWORD level, LPBYTE buffer, LPDWORD parameter)
{
    if (parameter)
        *parameter = 0;
    if (!buffer)
        return ERROR_INVALID_PARAMETER;
    return refuse(server);
}

NETAPI NET_API_STATUS WINAPI NetUserSetGroups(LMCSTR server, LMCSTR user, DWORD level, LPBYTE buffer, DWORD count)
{
    if (!user || (!buffer && count))
        return ERROR_INVALID_PARAMETER;
    if (level != 0 && level != 1)
        return ERROR_INVALID_LEVEL;
    return refuse(server);
}

/* the only global group is None, and the account is in it. */
NETAPI NET_API_STATUS WINAPI NetGroupGetUsers(LMCSTR server, LMCSTR group, DWORD level, LPBYTE *buffer, DWORD preferred,
                                              LPDWORD entries, LPDWORD total, PDWORD_PTR resume)
{
    if (!buffer || !entries || !total || !group)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    *entries = *total = 0;
    if (level > 1)
        return ERROR_INVALID_LEVEL;
    if (!local_server(server))
        return ERROR_BAD_NETPATH;
    WCHAR name[257];
    if (_wcsicmp(group, L"None"))
        return NERR_GroupNotFound;
    if (!user_name(name, RTL_NUMBER_OF(name)))
        return NERR_UserNotFound;
    /* 7 is SE_GROUP_MANDATORY | SE_GROUP_ENABLED_BY_DEFAULT | SE_GROUP_ENABLED. */
    NAME_ENTRY member = {name, nullptr, 7};
    return name_list(&member, 1, level, FALSE, buffer, entries, total);
}

#define ERROR_NO_SUCH_ALIAS_ 1376
#define SidTypeUser_ 1
#define SidTypeWellKnownGroup_ 5

typedef struct MEMBER {
    const BYTE *Sid;
    DWORD Usage;
    WCHAR Name[300];
} MEMBER;

NETAPI NET_API_STATUS WINAPI NetUserGetInfo(LPCWSTR server, LPCWSTR user, DWORD level, LPBYTE *buffer);

/* administrators are the account, and users are whoever is signed in, as they are on a workstation. */
NETAPI NET_API_STATUS WINAPI NetLocalGroupGetMembers(LMCSTR server, LMCSTR group, DWORD level, LPBYTE *buffer,
                                                     DWORD preferred, LPDWORD entries, LPDWORD total, PDWORD_PTR resume)
{
    if (!buffer || !entries || !total || !group)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    *entries = *total = 0;
    if (level > 3)
        return ERROR_INVALID_LEVEL;
    if (!local_server(server))
        return ERROR_BAD_NETPATH;
    static const BYTE interactive[] = {1, 1, 0, 0, 0, 0, 0, 5, 4, 0, 0, 0};
    static const BYTE authenticated[] = {1, 1, 0, 0, 0, 0, 0, 5, 11, 0, 0, 0};
    MEMBER *members = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, 3 * sizeof(MEMBER));
    DWORD count = 0;
    LPBYTE info = nullptr;
    BYTE **made = nullptr;
    if (!members)
        return ERROR_NOT_ENOUGH_MEMORY;
    BOOL users = !_wcsicmp(group, L"Users");
    if (users) {
        members[0] = (MEMBER){interactive, SidTypeWellKnownGroup_, L"NT AUTHORITY\\INTERACTIVE"};
        members[1] = (MEMBER){authenticated, SidTypeWellKnownGroup_, L"NT AUTHORITY\\Authenticated Users"};
        count = 2;
    }
    /* the account made at setup is in Administrators and in Users, as windows puts it. */
    if (users || !_wcsicmp(group, L"Administrators")) {
        WCHAR computer[MAX_COMPUTERNAME_LENGTH + 1], user[257];
        DWORD n = RTL_NUMBER_OF(computer);
        if (!GetComputerNameW(computer, &n) || !user_name(user, RTL_NUMBER_OF(user))) {
            LocalFree(members);
            return NERR_UserNotFound;
        }
        NET_API_STATUS status = NetUserGetInfo(nullptr, user, 23, &info);
        if (status) {
            LocalFree(members);
            return status;
        }
        /* the sid of level 23 is its last field. */
        members[count].Sid = *(const BYTE **)(info + 3 * sizeof(PVOID) + sizeof(PVOID));
        members[count].Usage = SidTypeUser_;
        _snwprintf(members[count].Name, RTL_NUMBER_OF(members[count].Name), L"%ls\\%ls", computer, user);
        count++;
    } else {
        /* a group a program made keeps the sids of its members. */
        DWORD found = AliasMemberSids(group, &made);
        if (found == (DWORD)-1) {
            LocalFree(members);
            return ERROR_NO_SUCH_ALIAS_;
        }
        LocalFree(members);
        members = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, (found ? found : 1) * sizeof(MEMBER));
        if (!members) {
            AliasFreeSids(made, found);
            return ERROR_NOT_ENOUGH_MEMORY;
        }
        for (DWORD i = 0; i < found; i++) {
            members[i].Sid = made[i];
            AliasMemberName(made[i], members[i].Name, RTL_NUMBER_OF(members[i].Name), &members[i].Usage);
        }
        count = found;
    }
    SIZE_T fixed = level == 0 ? sizeof(PVOID) : level == 3 ? sizeof(PVOID) : 3 * sizeof(PVOID);
    SIZE_T bytes = fixed * count;
    for (DWORD i = 0; i < count; i++)
        bytes += 8 + 4 * members[i].Sid[1] + 8 + (wcslen(members[i].Name) + 1) * sizeof(WCHAR);
    BYTE *memory;
    NET_API_STATUS status = NetApiBufferAllocate((DWORD)bytes, (LPVOID *)&memory);
    if (status) {
        NetApiBufferFree(info);
        AliasFreeSids(made, count);
        LocalFree(members);
        return status;
    }
    memset(memory, 0, bytes);
    BYTE *tail = memory + fixed * count;
    for (DWORD i = 0; i < count; i++) {
        PVOID *fields = (PVOID *)(memory + fixed * i);
        SIZE_T sid_bytes = 8 + 4 * members[i].Sid[1], name_bytes = (wcslen(members[i].Name) + 1) * sizeof(WCHAR);
        BYTE *sid = (BYTE *)(((ULONG_PTR)tail + 7) & ~(ULONG_PTR)7);
        memcpy(sid, members[i].Sid, sid_bytes);
        WCHAR *name = (WCHAR *)(sid + sid_bytes);
        memcpy(name, members[i].Name, name_bytes);
        tail = (BYTE *)name + name_bytes;
        if (level == 3) {
            fields[0] = name;
        } else {
            fields[0] = sid;
            if (level) {
                *(DWORD *)&fields[1] = members[i].Usage;
                fields[2] = name;
            }
        }
    }
    NetApiBufferFree(info);
    AliasFreeSids(made, count);
    LocalFree(members);
    *buffer = memory;
    *entries = *total = count;
    return NERR_Success;
}

/* the account database is read only, whichever the account. */
NETAPI NET_API_STATUS WINAPI NetUserChangePassword(LMCSTR domain, LMCSTR user, LMCSTR old_password, LMCSTR new_password)
{
    if (!old_password || !new_password)
        return ERROR_INVALID_PARAMETER;
    return refuse(domain);
}

#define NERR_DCNotFound 2453

/* a machine outside a domain has no controller of one to find, which is what asking for the local one answers too. */
NETAPI NET_API_STATUS WINAPI NetGetDCName(LMCSTR server, LMCSTR domain, LPBYTE *buffer)
{
    if (!buffer)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    if (server && *server && !local_server(server))
        return ERROR_BAD_NETPATH;
    return NERR_DCNotFound;
}

NETAPI DWORD WINAPI DsGetDcNameA(LPCSTR computer, LPCSTR domain, GUID *guid, LPCSTR site, ULONG flags, PVOID *info)
{
    if (!info)
        return ERROR_INVALID_PARAMETER;
    *info = nullptr;
    WCHAR wide[MAX_COMPUTERNAME_LENGTH + 3] = {};
    if (computer && *computer &&
        !MultiByteToWideChar(CP_ACP, 0, computer, -1, wide, RTL_NUMBER_OF(wide)))
        return ERROR_BAD_NETPATH;
    return DsGetDcNameW(computer && *computer ? wide : nullptr, nullptr, guid, nullptr, flags, info);
}

#define RPC_S_SERVER_UNAVAILABLE_ 1722

/* there is no distributed file system service to ask about its namespaces. */
NETAPI NET_API_STATUS WINAPI NetDfsEnum(LPWSTR name, DWORD level, DWORD preferred, LPBYTE *buffer, LPDWORD entries,
                                        LPDWORD resume)
{
    if (!name || !buffer || !entries)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    *entries = 0;
    if (level < 1 || (level > 4 && level != 200 && level != 300))
        return ERROR_INVALID_LEVEL;
    return local_server(name) ? RPC_S_SERVER_UNAVAILABLE_ : ERROR_BAD_NETPATH;
}

#define ERROR_NO_SITENAME_ 1919
#define ERROR_NO_LOGON_SERVERS_ 1311
#define NERR_NetlogonNotStarted_ 2455
#define STATUS_NO_LOGON_SERVERS_ ((NTSTATUS)0xC000005E)
#define STATUS_NO_SUCH_DOMAIN_ ((NTSTATUS)0xC00000DF)
#define STATUS_BAD_NETWORK_PATH_ ((NTSTATUS)0xC00000BE)

static BOOL ansi_to_wide_opt(LPCSTR src, WCHAR *dst, DWORD dst_chars,
                             LPCWSTR *out)
{
  if (!src || !*src) {
    *out = nullptr;
    return TRUE;
  }
  if (!MultiByteToWideChar(CP_ACP, 0, src, -1, dst, (int)dst_chars))
    return FALSE;
  *out = dst;
  return TRUE;
}

static BOOL parse_ipv4_cidr(LPCWSTR s)
{
  DWORD octets[4] = {};
  const WCHAR *p = s;
  for (int i = 0; i < 4; i++) {
    if (*p < L'0' || *p > L'9')
      return FALSE;
    DWORD val = 0;
    int digits = 0;
    while (*p >= L'0' && *p <= L'9') {
      val = val * 10 + (DWORD)(*p - L'0');
      if (val > 255 || ++digits > 3)
        return FALSE;
      p++;
    }
    octets[i] = val;
    if (i < 3) {
      if (*p != L'.')
        return FALSE;
      p++;
    }
  }
  if (*p != L'/')
    return FALSE;
  p++;
  if (*p < L'0' || *p > L'9')
    return FALSE;
  DWORD bits = 0;
  int digits = 0;
  while (*p >= L'0' && *p <= L'9') {
    bits = bits * 10 + (DWORD)(*p - L'0');
    if (bits > 32 || ++digits > 2)
      return FALSE;
    p++;
  }
  if (*p != 0 || bits == 0)
    return FALSE;

  DWORD addr = (octets[0] << 24) | (octets[1] << 16) |
               (octets[2] << 8) | octets[3];
  DWORD host_mask = bits == 32 ? 0 : (0xFFFFFFFFu >> bits);
  return (addr & host_mask) == 0;
}

static BOOL parse_ipv6_cidr(LPCWSTR s)
{
  const WCHAR *slash = wcschr(s, L'/');
  if (!slash || slash == s)
    return FALSE;

  const WCHAR *bp = slash + 1;
  if (*bp < L'0' || *bp > L'9')
    return FALSE;
  DWORD bits = 0;
  int digits = 0;
  while (*bp >= L'0' && *bp <= L'9') {
    bits = bits * 10 + (DWORD)(*bp - L'0');
    if (bits > 128 || ++digits > 3)
      return FALSE;
    bp++;
  }
  if (*bp != 0 || bits == 0)
    return FALSE;

  WORD groups[8] = {};
  int count = 0;
  int compress = -1;
  const WCHAR *p = s;

  if (p[0] == L':' && p[1] == L':') {
    compress = 0;
    p += 2;
  }

  while (p < slash) {
    if (count >= 8)
      return FALSE;
    if (*p == L':') {
      if (compress >= 0)
        return FALSE;
      compress = count;
      p++;
      continue;
    }
    DWORD val = 0;
    int hex = 0;
    while (p < slash && *p != L':') {
      WCHAR c = *p++;
      DWORD d;
      if (c >= L'0' && c <= L'9')
        d = (DWORD)(c - L'0');
      else if (c >= L'a' && c <= L'f')
        d = (DWORD)(c - L'a' + 10);
      else if (c >= L'A' && c <= L'F')
        d = (DWORD)(c - L'A' + 10);
      else
        return FALSE;
      val = (val << 4) | d;
      if (++hex > 4)
        return FALSE;
    }
    if (!hex)
      return FALSE;
    groups[count++] = (WORD)val;
    if (p < slash && *p == L':') {
      p++;
      if (p == slash)
        return FALSE;
    }
  }

  if (compress >= 0) {
    int zeros = 8 - count;
    if (zeros < 0)
      return FALSE;
    for (int i = count - 1; i >= compress; i--)
      groups[i + zeros] = groups[i];
    for (int i = 0; i < zeros; i++)
      groups[compress + i] = 0;
  }
  else if (count != 8) {
    return FALSE;
  }

  for (int i = 0; i < 8; i++) {
    DWORD group_start = (DWORD)i * 16;
    if (bits <= group_start) {
      if (groups[i] != 0)
        return FALSE;
    }
    else if (bits < group_start + 16) {
      DWORD keep = bits - group_start;
      WORD host_mask = (WORD)(0xFFFFu >> keep);
      if ((groups[i] & host_mask) != 0)
        return FALSE;
    }
  }

  return TRUE;
}

NETAPI DWORD WINAPI DsValidateSubnetNameW(LPCWSTR subnet_name)
{
  if (!subnet_name || !*subnet_name)
    return ERROR_INVALID_NAME;
  if (wcschr(subnet_name, L':'))
    return parse_ipv6_cidr(subnet_name) ? ERROR_SUCCESS : ERROR_INVALID_NAME;
  return parse_ipv4_cidr(subnet_name) ? ERROR_SUCCESS : ERROR_INVALID_NAME;
}

NETAPI DWORD WINAPI DsValidateSubnetNameA(LPCSTR subnet_name)
{
  if (!subnet_name || !*subnet_name)
    return ERROR_INVALID_NAME;
  WCHAR wide[128];
  if (!MultiByteToWideChar(CP_ACP, 0, subnet_name, -1,
                           wide, RTL_NUMBER_OF(wide)))
    return ERROR_INVALID_NAME;
  return DsValidateSubnetNameW(wide);
}

NETAPI DWORD WINAPI DsGetSiteNameW(LPCWSTR computer, LPWSTR *site_name)
{
  if (!site_name)
    return ERROR_INVALID_PARAMETER;
  *site_name = nullptr;
  if (computer && *computer && !local_server(computer))
    return ERROR_BAD_NETPATH;
  return ERROR_NO_SITENAME_;
}

NETAPI DWORD WINAPI DsGetSiteNameA(LPCSTR computer, LPSTR *site_name)
{
  if (!site_name)
    return ERROR_INVALID_PARAMETER;
  *site_name = nullptr;
  WCHAR wide[MAX_COMPUTERNAME_LENGTH + 3];
  LPCWSTR wcomp = nullptr;
  if (!ansi_to_wide_opt(computer, wide, RTL_NUMBER_OF(wide), &wcomp))
    return ERROR_BAD_NETPATH;
  LPWSTR wsite = nullptr;
  return DsGetSiteNameW(wcomp, &wsite);
}

NETAPI DWORD WINAPI DsAddressToSiteNamesW(
  LPCWSTR computer, DWORD entry_count, PVOID socket_addresses,
  LPWSTR **site_names)
{
  if (!site_names || !entry_count || !socket_addresses)
    return ERROR_INVALID_PARAMETER;
  *site_names = nullptr;
  if (computer && *computer && !local_server(computer))
    return ERROR_BAD_NETPATH;
  return ERROR_NO_SUCH_DOMAIN_CODE;
}

NETAPI DWORD WINAPI DsAddressToSiteNamesA(
  LPCSTR computer, DWORD entry_count, PVOID socket_addresses,
  LPSTR **site_names)
{
  if (!site_names || !entry_count || !socket_addresses)
    return ERROR_INVALID_PARAMETER;
  *site_names = nullptr;
  WCHAR wide[MAX_COMPUTERNAME_LENGTH + 3];
  LPCWSTR wcomp = nullptr;
  if (!ansi_to_wide_opt(computer, wide, RTL_NUMBER_OF(wide), &wcomp))
    return ERROR_BAD_NETPATH;
  LPWSTR *wsites = nullptr;
  return DsAddressToSiteNamesW(wcomp, entry_count, socket_addresses, &wsites);
}

NETAPI DWORD WINAPI DsAddressToSiteNamesExW(
  LPCWSTR computer, DWORD entry_count, PVOID socket_addresses,
  LPWSTR **site_names, LPWSTR **subnet_names)
{
  if (site_names)
    *site_names = nullptr;
  if (subnet_names)
    *subnet_names = nullptr;
  if (!site_names || !subnet_names || !entry_count || !socket_addresses)
    return ERROR_INVALID_PARAMETER;
  if (computer && *computer && !local_server(computer))
    return ERROR_BAD_NETPATH;
  return ERROR_NO_SUCH_DOMAIN_CODE;
}

NETAPI DWORD WINAPI DsAddressToSiteNamesExA(
  LPCSTR computer, DWORD entry_count, PVOID socket_addresses,
  LPSTR **site_names, LPSTR **subnet_names)
{
  if (site_names)
    *site_names = nullptr;
  if (subnet_names)
    *subnet_names = nullptr;
  if (!site_names || !subnet_names || !entry_count || !socket_addresses)
    return ERROR_INVALID_PARAMETER;
  WCHAR wide[MAX_COMPUTERNAME_LENGTH + 3];
  LPCWSTR wcomp = nullptr;
  if (!ansi_to_wide_opt(computer, wide, RTL_NUMBER_OF(wide), &wcomp))
    return ERROR_BAD_NETPATH;
  LPWSTR *wsites = nullptr;
  LPWSTR *wsubs = nullptr;
  return DsAddressToSiteNamesExW(wcomp, entry_count, socket_addresses,
                                 &wsites, &wsubs);
}

NETAPI DWORD WINAPI DsDeregisterDnsHostRecordsW(
  LPWSTR server, LPWSTR dns_domain, GUID *domain_guid, GUID *dsa_guid,
  LPWSTR dns_host)
{
  if (!dns_domain || !dns_host)
    return ERROR_INVALID_PARAMETER;
  if (server && *server && !local_server(server))
    return ERROR_BAD_NETPATH;
  return ERROR_NO_SUCH_DOMAIN_CODE;
}

NETAPI DWORD WINAPI DsDeregisterDnsHostRecordsA(
  LPSTR server, LPSTR dns_domain, GUID *domain_guid, GUID *dsa_guid,
  LPSTR dns_host)
{
  if (!dns_domain || !dns_host)
    return ERROR_INVALID_PARAMETER;
  WCHAR wide[MAX_COMPUTERNAME_LENGTH + 3];
  LPCWSTR wserv = nullptr;
  if (!ansi_to_wide_opt(server, wide, RTL_NUMBER_OF(wide), &wserv))
    return ERROR_BAD_NETPATH;
  if (wserv && !local_server(wserv))
    return ERROR_BAD_NETPATH;
  return ERROR_NO_SUCH_DOMAIN_CODE;
}

NETAPI DWORD WINAPI DsEnumerateDomainTrustsW(
  LPWSTR server, ULONG flags, PVOID *domains, PULONG domain_count)
{
  if (domains)
    *domains = nullptr;
  if (domain_count)
    *domain_count = 0;
  if (!domains || !domain_count)
    return ERROR_INVALID_PARAMETER;
  if (server && *server && !local_server(server))
    return ERROR_BAD_NETPATH;
  return ERROR_NO_SUCH_DOMAIN_CODE;
}

NETAPI DWORD WINAPI DsEnumerateDomainTrustsA(
  LPSTR server, ULONG flags, PVOID *domains, PULONG domain_count)
{
  if (domains)
    *domains = nullptr;
  if (domain_count)
    *domain_count = 0;
  if (!domains || !domain_count)
    return ERROR_INVALID_PARAMETER;
  WCHAR wide[MAX_COMPUTERNAME_LENGTH + 3];
  LPCWSTR wserv = nullptr;
  if (!ansi_to_wide_opt(server, wide, RTL_NUMBER_OF(wide), &wserv))
    return ERROR_BAD_NETPATH;
  if (wserv && !local_server(wserv))
    return ERROR_BAD_NETPATH;
  return ERROR_NO_SUCH_DOMAIN_CODE;
}

NETAPI DWORD WINAPI DsGetDcNameWithAccountW(
  LPCWSTR computer, LPCWSTR account, ULONG allow_bits, LPCWSTR domain,
  GUID *guid, LPCWSTR site, ULONG flags, PVOID *info)
{
  if (!info)
    return ERROR_INVALID_PARAMETER;
  *info = nullptr;
  if (computer && *computer && !local_server(computer))
    return ERROR_BAD_NETPATH;
  return ERROR_NO_SUCH_DOMAIN_CODE;
}

NETAPI DWORD WINAPI DsGetDcNameWithAccountA(
  LPCSTR computer, LPCSTR account, ULONG allow_bits, LPCSTR domain,
  GUID *guid, LPCSTR site, ULONG flags, PVOID *info)
{
  if (!info)
    return ERROR_INVALID_PARAMETER;
  *info = nullptr;
  WCHAR wide[MAX_COMPUTERNAME_LENGTH + 3];
  LPCWSTR wcomp = nullptr;
  if (!ansi_to_wide_opt(computer, wide, RTL_NUMBER_OF(wide), &wcomp))
    return ERROR_BAD_NETPATH;
  return DsGetDcNameWithAccountW(wcomp, nullptr, allow_bits, nullptr,
                                 guid, nullptr, flags, info);
}

typedef struct DS_DC_ENUM_CTX {
  DWORD Magic;
  ULONG OptionFlags;
  ULONG DcFlags;
} DS_DC_ENUM_CTX;

#define DS_DC_ENUM_MAGIC 0x4443454Eu

NETAPI DWORD WINAPI DsGetDcOpenW(
  LPCWSTR dns_name, ULONG option_flags, LPCWSTR site_name, GUID *domain_guid,
  LPCWSTR dns_forest, ULONG dc_flags, PHANDLE ret_ctx)
{
  if (!ret_ctx || !dns_name || !*dns_name)
    return ERROR_INVALID_PARAMETER;
  *ret_ctx = nullptr;

  DS_DC_ENUM_CTX *ctx = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, sizeof(*ctx));
  if (!ctx)
    return ERROR_NOT_ENOUGH_MEMORY;

  ctx->Magic = DS_DC_ENUM_MAGIC;
  ctx->OptionFlags = option_flags;
  ctx->DcFlags = dc_flags;
  *ret_ctx = (HANDLE)ctx;
  return ERROR_SUCCESS;
}

NETAPI DWORD WINAPI DsGetDcOpenA(
  LPCSTR dns_name, ULONG option_flags, LPCSTR site_name, GUID *domain_guid,
  LPCSTR dns_forest, ULONG dc_flags, PHANDLE ret_ctx)
{
  if (!ret_ctx || !dns_name || !*dns_name)
    return ERROR_INVALID_PARAMETER;
  WCHAR wide[260];
  if (!MultiByteToWideChar(CP_ACP, 0, dns_name, -1,
                           wide, RTL_NUMBER_OF(wide)))
    return ERROR_INVALID_PARAMETER;
  return DsGetDcOpenW(wide, option_flags, nullptr, domain_guid, nullptr,
                      dc_flags, ret_ctx);
}

NETAPI DWORD WINAPI DsGetDcNextW(
  HANDLE ctx, PULONG sock_count, PVOID *sock_addrs, LPWSTR *dns_host_name)
{
  if (sock_count)
    *sock_count = 0;
  if (sock_addrs)
    *sock_addrs = nullptr;
  if (dns_host_name)
    *dns_host_name = nullptr;

  DS_DC_ENUM_CTX *dc = (DS_DC_ENUM_CTX *)ctx;
  if (!dc || dc->Magic != DS_DC_ENUM_MAGIC)
    return ERROR_INVALID_HANDLE;
  return ERROR_NO_MORE_ITEMS;
}

NETAPI DWORD WINAPI DsGetDcNextA(
  HANDLE ctx, PULONG sock_count, PVOID *sock_addrs, LPSTR *dns_host_name)
{
  if (sock_count)
    *sock_count = 0;
  if (sock_addrs)
    *sock_addrs = nullptr;
  if (dns_host_name)
    *dns_host_name = nullptr;

  DS_DC_ENUM_CTX *dc = (DS_DC_ENUM_CTX *)ctx;
  if (!dc || dc->Magic != DS_DC_ENUM_MAGIC)
    return ERROR_INVALID_HANDLE;
  return ERROR_NO_MORE_ITEMS;
}

NETAPI void WINAPI DsGetDcCloseW(HANDLE ctx)
{
  DS_DC_ENUM_CTX *dc = (DS_DC_ENUM_CTX *)ctx;
  if (dc && dc->Magic == DS_DC_ENUM_MAGIC) {
    dc->Magic = 0;
    LocalFree(dc);
  }
}

NETAPI DWORD WINAPI DsGetDcSiteCoverageW(
  LPCWSTR server, PULONG entry_count, LPWSTR **site_names)
{
  if (entry_count)
    *entry_count = 0;
  if (site_names)
    *site_names = nullptr;
  if (!entry_count || !site_names)
    return ERROR_INVALID_PARAMETER;
  if (server && *server && !local_server(server))
    return ERROR_BAD_NETPATH;
  return ERROR_NO_SUCH_DOMAIN_CODE;
}

NETAPI DWORD WINAPI DsGetDcSiteCoverageA(
  LPCSTR server, PULONG entry_count, LPSTR **site_names)
{
  if (entry_count)
    *entry_count = 0;
  if (site_names)
    *site_names = nullptr;
  if (!entry_count || !site_names)
    return ERROR_INVALID_PARAMETER;
  WCHAR wide[MAX_COMPUTERNAME_LENGTH + 3];
  LPCWSTR wserv = nullptr;
  if (!ansi_to_wide_opt(server, wide, RTL_NUMBER_OF(wide), &wserv))
    return ERROR_BAD_NETPATH;
  if (wserv && !local_server(wserv))
    return ERROR_BAD_NETPATH;
  return ERROR_NO_SUCH_DOMAIN_CODE;
}

NETAPI DWORD WINAPI DsGetForestTrustInformationW(
  LPCWSTR server, LPCWSTR trusted_domain, DWORD flags,
  PVOID *forest_trust_info)
{
  if (!forest_trust_info)
    return ERROR_INVALID_PARAMETER;
  *forest_trust_info = nullptr;
  if (server && *server && !local_server(server))
    return ERROR_BAD_NETPATH;
  return ERROR_NO_SUCH_DOMAIN_CODE;
}

typedef struct FTINFO_ENTRY_NODE {
  LIST_ENTRY Links;
  ULONG Size;
  ULONG RecordType;
  ULONG Flags;
  LARGE_INTEGER Time;
  ULONG DataLen;
  BYTE Data[];
} FTINFO_ENTRY_NODE;

typedef struct FTINFO_CONTEXT {
  LIST_ENTRY List;
  ULONG TotalSize;
  ULONG Flags;
  ULONG RecordCount;
} FTINFO_CONTEXT;

typedef struct LSA_FT_RECORD {
  ULONG Flags;
  ULONG ForestTrustType;
  LARGE_INTEGER Time;
  union {
    struct {
      USHORT Length;
      USHORT MaximumLength;
      PWSTR Buffer;
    } TopLevelName;
    struct {
      ULONG Length;
      PUCHAR Buffer;
    } Data;
  } ForestTrustData;
} LSA_FT_RECORD;

typedef struct LSA_FT_INFO {
  ULONG RecordCount;
  LSA_FT_RECORD **Entries;
} LSA_FT_INFO;

NETAPI void WINAPI NetpInitFtinfoContext(PVOID context)
{
  FTINFO_CONTEXT *ctx = (FTINFO_CONTEXT *)context;
  if (!ctx)
    return;
  ctx->List.Flink = &ctx->List;
  ctx->List.Blink = &ctx->List;
  ctx->TotalSize = 0;
  ctx->Flags = 0;
  ctx->RecordCount = 0;
}

NETAPI void WINAPI NetpCleanFtinfoContext(PVOID context)
{
  FTINFO_CONTEXT *ctx = (FTINFO_CONTEXT *)context;
  if (!ctx)
    return;
  while (ctx->List.Flink && ctx->List.Flink != &ctx->List) {
    LIST_ENTRY *entry = ctx->List.Flink;
    ctx->List.Flink = entry->Flink;
    if (entry->Flink)
      entry->Flink->Blink = &ctx->List;
    FTINFO_ENTRY_NODE *node = (FTINFO_ENTRY_NODE *)entry;
    if (ctx->RecordCount)
      ctx->RecordCount--;
    if (ctx->TotalSize >= node->Size)
      ctx->TotalSize -= node->Size;
    LocalFree(node);
  }
  ctx->TotalSize = 0;
  ctx->RecordCount = 0;
}

NETAPI PVOID WINAPI NetpCopyFtinfoContext(PVOID context)
{
  FTINFO_CONTEXT *ctx = (FTINFO_CONTEXT *)context;
  if (!ctx)
    return nullptr;

  ULONG count = ctx->RecordCount;
  SIZE_T hdr_size = sizeof(LSA_FT_INFO) + count * sizeof(LSA_FT_RECORD *);
  SIZE_T total = hdr_size + count * sizeof(LSA_FT_RECORD) + ctx->TotalSize;
  BYTE *buf = nullptr;
  if (NetApiBufferAllocate((DWORD)total, (LPVOID *)&buf) != NERR_Success)
    return nullptr;

  memset(buf, 0, total);
  LSA_FT_INFO *info = (LSA_FT_INFO *)buf;
  info->RecordCount = count;
  info->Entries = count ? (LSA_FT_RECORD **)(info + 1) : nullptr;

  BYTE *cursor = buf + hdr_size;
  ULONG idx = 0;
  for (LIST_ENTRY *e = ctx->List.Flink; e && e != &ctx->List && idx < count;
       e = e->Flink) {
    FTINFO_ENTRY_NODE *node = (FTINFO_ENTRY_NODE *)e;
    LSA_FT_RECORD *rec = (LSA_FT_RECORD *)cursor;
    cursor += sizeof(LSA_FT_RECORD);
    rec->Flags = node->Flags;
    rec->ForestTrustType = node->RecordType;
    rec->Time = node->Time;
    if (node->DataLen) {
      memcpy(cursor, node->Data, node->DataLen);
      rec->ForestTrustData.Data.Length = node->DataLen;
      rec->ForestTrustData.Data.Buffer = cursor;
      cursor += node->DataLen;
    }
    info->Entries[idx++] = rec;
  }

  return info;
}

NETAPI BOOLEAN WINAPI NetpAllocFtinfoEntry(
  PVOID context, ULONG record_type, PVOID data1, PVOID data2, PVOID data3,
  ULONG data_len, PVOID data_buf)
{
  FTINFO_CONTEXT *ctx = (FTINFO_CONTEXT *)context;
  if (!ctx || record_type > 4)
    return FALSE;

  ULONG payload = 0;
  const BYTE *src = nullptr;
  if (record_type == 3 && data_buf && data_len) {
    payload = data_len;
    src = (const BYTE *)data_buf;
  }
  else if (data1) {
    const UNICODE_STRING *us = (const UNICODE_STRING *)data1;
    if (us->Buffer && us->Length) {
      payload = us->Length;
      src = (const BYTE *)us->Buffer;
    }
  }

  FTINFO_ENTRY_NODE *node = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT,
                                       sizeof(*node) + payload);
  if (!node)
    return FALSE;

  node->Size = payload;
  node->RecordType = record_type;
  node->DataLen = payload;
  if (payload && src)
    memcpy(node->Data, src, payload);

  LIST_ENTRY *tail = ctx->List.Blink ? ctx->List.Blink : &ctx->List;
  node->Links.Flink = &ctx->List;
  node->Links.Blink = tail;
  tail->Flink = &node->Links;
  ctx->List.Blink = &node->Links;
  ctx->TotalSize += payload;
  ctx->RecordCount++;
  return TRUE;
}

NETAPI BOOLEAN WINAPI NetpAddTlnFtinfoEntry(PVOID context, PVOID tln_name)
{
  if (!context || !tln_name)
    return FALSE;
  return NetpAllocFtinfoEntry(context, 0, tln_name, nullptr, nullptr, 0,
                              nullptr);
}

NETAPI NTSTATUS WINAPI NetpMergeFtinfo(
  PVOID domain_name, PVOID new_ftinfo, PVOID old_ftinfo, PVOID *merged_ftinfo)
{
  if (!merged_ftinfo)
    return STATUS_INVALID_PARAMETER;
  *merged_ftinfo = nullptr;

  LSA_FT_INFO *src = (LSA_FT_INFO *)(new_ftinfo ? new_ftinfo : old_ftinfo);
  if (!src) {
    LSA_FT_INFO *empty = nullptr;
    if (NetApiBufferAllocate(sizeof(*empty), (LPVOID *)&empty) != NERR_Success)
      return STATUS_NO_MEMORY;
    empty->RecordCount = 0;
    empty->Entries = nullptr;
    *merged_ftinfo = empty;
    return STATUS_SUCCESS;
  }

  FTINFO_CONTEXT ctx;
  NetpInitFtinfoContext(&ctx);
  for (ULONG i = 0; i < src->RecordCount; i++) {
    LSA_FT_RECORD *r = src->Entries ? src->Entries[i] : nullptr;
    if (!r)
      continue;
    NetpAllocFtinfoEntry(&ctx, r->ForestTrustType,
                         &r->ForestTrustData.TopLevelName, nullptr, nullptr,
                         r->ForestTrustData.Data.Length,
                         r->ForestTrustData.Data.Buffer);
  }

  PVOID out = NetpCopyFtinfoContext(&ctx);
  NetpCleanFtinfoContext(&ctx);
  if (!out)
    return STATUS_NO_MEMORY;

  *merged_ftinfo = out;
  return STATUS_SUCCESS;
}

NETAPI DWORD WINAPI DsMergeForestTrustInformationW(
  LPCWSTR domain_name, PVOID new_ftinfo, PVOID old_ftinfo,
  PVOID *merged_ftinfo)
{
  if (!domain_name || !merged_ftinfo)
    return ERROR_INVALID_PARAMETER;
  UNICODE_STRING us;
  RtlInitUnicodeString(&us, domain_name);
  NTSTATUS st = NetpMergeFtinfo(&us, new_ftinfo, old_ftinfo, merged_ftinfo);
  return NT_SUCCESS(st) ? ERROR_SUCCESS : RtlNtStatusToDosError(st);
}

NETAPI NET_API_STATUS WINAPI NetGetAnyDCName(
  LPCWSTR server, LPCWSTR domain, LPBYTE *buffer)
{
  if (!buffer)
    return ERROR_INVALID_PARAMETER;
  *buffer = nullptr;
  if (server && *server && !local_server(server))
    return ERROR_BAD_NETPATH;
  return NERR_DCNotFound;
}

NETAPI NTSTATUS WINAPI NetEnumerateTrustedDomains(
  LPWSTR server, LPWSTR *domain_names)
{
  if (!domain_names)
    return STATUS_INVALID_PARAMETER;
  *domain_names = nullptr;
  if (server && *server && !local_server(server))
    return STATUS_BAD_NETWORK_PATH_;

  LPWSTR empty = nullptr;
  if (NetApiBufferAllocate(2 * sizeof(WCHAR), (LPVOID *)&empty) != NERR_Success)
    return STATUS_NO_MEMORY;
  empty[0] = 0;
  empty[1] = 0;
  *domain_names = empty;
  return STATUS_SUCCESS;
}

NETAPI NET_API_STATUS WINAPI NetLogonGetTimeServiceParentDomain(
  LPWSTR server, LPWSTR *domain_name, PBOOLEAN pdc_same_site)
{
  if (domain_name)
    *domain_name = nullptr;
  if (pdc_same_site)
    *pdc_same_site = FALSE;
  if (!domain_name || !pdc_same_site)
    return ERROR_INVALID_PARAMETER;
  if (server && *server && !local_server(server))
    return ERROR_BAD_NETPATH;
  return ERROR_NO_SUCH_DOMAIN_CODE;
}

static LONG g_netlogon_service_bits;

NETAPI NTSTATUS WINAPI NetLogonSetServiceBits(
  LPWSTR server, DWORD bits_of_interest, DWORD bits)
{
  if (server && *server && !local_server(server))
    return STATUS_BAD_NETWORK_PATH_;

  LONG cur, next;
  do {
    cur = g_netlogon_service_bits;
    next = (cur & ~(LONG)bits_of_interest) | (LONG)(bits & bits_of_interest);
  } while (InterlockedCompareExchange(&g_netlogon_service_bits, next, cur) !=
           cur);

  return STATUS_SUCCESS;
}

NETAPI NET_API_STATUS WINAPI I_BrowserSetNetlogonState(
  LPWSTR server, LPWSTR domain, LPWSTR emulated_server, DWORD role)
{
  if (!domain)
    return ERROR_INVALID_PARAMETER;
  if (server && *server && !local_server(server))
    return ERROR_BAD_NETPATH;
  return NERR_Success;
}

NETAPI NTSTATUS WINAPI I_DsUpdateReadOnlyServerDnsRecords(
  LPWSTR server, LPWSTR computer_name, PVOID auth, PVOID return_auth,
  DWORD site_count, PVOID site_names, PVOID records)
{
  if (!computer_name)
    return STATUS_INVALID_PARAMETER;
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetAccountDeltas(
  LPWSTR primary, LPWSTR computer, PVOID auth, PVOID return_auth,
  PVOID current_version, ULONG preferred_max, PVOID buffer, PULONG entries,
  PULONG total, PVOID next_version, PVOID flags, PVOID reserved)
{
  if (entries)
    *entries = 0;
  if (total)
    *total = 0;
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetAccountSync(
  LPWSTR primary, LPWSTR computer, PVOID auth, PVOID return_auth,
  ULONG reference, PVOID preferred_max, PVOID buffer, PULONG entries,
  PULONG total, PVOID next_ref, PVOID flags, PVOID reserved)
{
  if (entries)
    *entries = 0;
  if (total)
    *total = 0;
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetChainSetClientAttributes(
  LPWSTR primary, LPWSTR computer, PVOID auth, PVOID return_auth,
  DWORD flags, PVOID client_attrs, PVOID reserved1, PVOID reserved2,
  PVOID reserved3)
{
  (void)primary;
  (void)flags;
  (void)reserved1;
  (void)reserved2;
  (void)reserved3;
  if (!computer || !auth || !return_auth || !client_attrs) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetChainSetClientAttributes2(
  LPWSTR primary, LPWSTR computer, PVOID auth, PVOID return_auth,
  DWORD flags, PVOID client_attrs, PVOID reserved1, PVOID reserved2,
  PVOID reserved3)
{
  (void)primary;
  (void)flags;
  (void)reserved1;
  (void)reserved2;
  (void)reserved3;
  if (!computer || !auth || !return_auth || !client_attrs) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetDatabaseDeltas(
  LPWSTR primary, LPWSTR computer, PVOID auth, PVOID return_auth,
  DWORD db_id, PVOID serial_num, PVOID delta_buf, DWORD preferred_max)
{
  (void)primary;
  (void)db_id;
  (void)preferred_max;
  if (!computer || !auth || !return_auth || !serial_num || !delta_buf) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetDatabaseRedo(
  LPWSTR primary, LPWSTR computer, PVOID auth, PVOID return_auth,
  PBYTE change_log_entry, DWORD entry_size, PVOID delta_buf)
{
  (void)primary;
  if (!computer || !auth || !return_auth ||
      (entry_size > 0 && !change_log_entry) || !delta_buf) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetDatabaseSync(
  LPWSTR primary, LPWSTR computer, PVOID auth, PVOID return_auth,
  DWORD db_id, PULONG sync_ctx, PVOID delta_buf, DWORD preferred_max)
{
  (void)primary;
  (void)db_id;
  (void)preferred_max;
  if (!computer || !auth || !return_auth || !sync_ctx || !delta_buf) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetDatabaseSync2(
  LPWSTR primary, LPWSTR computer, PVOID auth, PVOID return_auth,
  DWORD db_id, DWORD restart_state, PULONG sync_ctx, PVOID delta_buf,
  DWORD preferred_max)
{
  (void)primary;
  (void)db_id;
  (void)restart_state;
  (void)preferred_max;
  if (!computer || !auth || !return_auth || !sync_ctx || !delta_buf) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NET_API_STATUS WINAPI I_NetGetDCList(
  LPWSTR server, LPWSTR trusted_domain, PULONG dc_count, PVOID *dc_list)
{
  if (dc_count)
    *dc_count = 0;
  if (dc_list)
    *dc_list = nullptr;
  if (!trusted_domain || !dc_count || !dc_list)
    return ERROR_INVALID_PARAMETER;
  return NERR_DCNotFound;
}

NETAPI NTSTATUS WINAPI I_NetGetForestTrustInformation(
  LPWSTR server, LPWSTR computer, PVOID auth, PVOID return_auth,
  DWORD flags, PVOID *forest_trust_info)
{
  if (forest_trust_info)
    *forest_trust_info = nullptr;
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NET_API_STATUS WINAPI I_NetLogonControl(
  LPCWSTR server, DWORD function_code, DWORD query_level, LPBYTE *buffer)
{
  if (buffer)
    *buffer = nullptr;
  if (!buffer)
    return ERROR_INVALID_PARAMETER;
  if (server && *server && !local_server(server))
    return ERROR_BAD_NETPATH;
  return NERR_NetlogonNotStarted_;
}

NETAPI NET_API_STATUS WINAPI I_NetLogonControl2(
  LPCWSTR server, DWORD function_code, DWORD query_level, LPBYTE data,
  LPBYTE *buffer)
{
  if (buffer)
    *buffer = nullptr;
  if (!buffer)
    return ERROR_INVALID_PARAMETER;
  if (server && *server && !local_server(server))
    return ERROR_BAD_NETPATH;
  return NERR_NetlogonNotStarted_;
}

NETAPI NTSTATUS WINAPI I_NetLogonGetDomainInfo(
  LPWSTR server, LPWSTR workstation, PVOID auth, PVOID return_auth,
  DWORD level, PVOID query_info, PVOID *domain_info)
{
  if (domain_info)
    *domain_info = nullptr;
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetLogonSamLogoff(
  LPWSTR logon_server, LPWSTR computer, PVOID auth, PVOID return_auth,
  DWORD logon_level, PVOID logon_info)
{
  (void)logon_server;
  (void)auth;
  (void)return_auth;
  (void)logon_level;
  if (!computer || !logon_info) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetLogonSamLogon(
  LPWSTR logon_server, LPWSTR computer, PVOID auth, PVOID return_auth,
  DWORD logon_level, PVOID logon_info, DWORD validation_level,
  PVOID *validation_info, PBOOLEAN authoritative)
{
  if (validation_info)
    *validation_info = nullptr;
  if (authoritative)
    *authoritative = FALSE;
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetLogonSamLogonEx(
  LPWSTR logon_server, LPWSTR computer, DWORD logon_level, PVOID logon_info,
  DWORD validation_level, PVOID *validation_info, PBOOLEAN authoritative,
  PULONG extra_flags, PVOID reserved1, PVOID reserved2)
{
  if (validation_info)
    *validation_info = nullptr;
  if (authoritative)
    *authoritative = FALSE;
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetLogonSamLogonWithFlags(
  LPWSTR logon_server, LPWSTR computer, PVOID auth, PVOID return_auth,
  DWORD logon_level, PVOID logon_info, DWORD validation_level,
  PVOID *validation_info, PBOOLEAN authoritative, PULONG extra_flags)
{
  if (validation_info)
    *validation_info = nullptr;
  if (authoritative)
    *authoritative = FALSE;
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetLogonSendToSam(
  LPWSTR primary, LPWSTR computer, PVOID auth, PVOID return_auth,
  PBYTE opaque_buf, DWORD opaque_size)
{
  (void)primary;
  if (!computer || !auth || !return_auth ||
      (opaque_size > 0 && !opaque_buf)) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NET_API_STATUS WINAPI I_NetLogonUasLogoff(
  LPCWSTR server, LPCWSTR user, PVOID *info)
{
  if (info)
    *info = nullptr;
  if (!user || !info)
    return ERROR_INVALID_PARAMETER;
  return NERR_NetlogonNotStarted_;
}

NETAPI NET_API_STATUS WINAPI I_NetLogonUasLogon(
  LPCWSTR server, LPCWSTR user, PVOID *info)
{
  if (info)
    *info = nullptr;
  if (!user || !info)
    return ERROR_INVALID_PARAMETER;
  return NERR_NetlogonNotStarted_;
}

NETAPI NTSTATUS WINAPI I_NetServerAuthenticate(
  LPWSTR primary, LPWSTR account, DWORD account_type, LPWSTR computer,
  PVOID client_cred, PVOID server_cred)
{
  (void)primary;
  (void)account_type;
  if (!account || !computer || !client_cred || !server_cred) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetServerAuthenticate2(
  LPWSTR primary, LPWSTR account, DWORD account_type, LPWSTR computer,
  PVOID client_cred, PVOID server_cred, PULONG negotiate_flags)
{
  (void)primary;
  (void)account_type;
  if (!account || !computer || !client_cred || !server_cred ||
      !negotiate_flags) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetServerAuthenticate3(
  LPWSTR primary, LPWSTR account, DWORD account_type, LPWSTR computer,
  PVOID client_cred, PVOID server_cred, PULONG negotiate_flags,
  PULONG account_rid)
{
  if (account_rid)
    *account_rid = 0;
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetServerAuthenticateKerberos(
  LPWSTR primary, LPWSTR account, DWORD account_type, LPWSTR computer,
  PULONG negotiate_flags, PULONG account_rid)
{
  if (account_rid)
    *account_rid = 0;
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetServerGetTrustInfo(
  LPWSTR trusted_dc, LPWSTR account, DWORD account_type, LPWSTR computer,
  PVOID auth, PVOID return_auth, PVOID new_pw, PVOID old_pw,
  PVOID *trust_info)
{
  if (trust_info)
    *trust_info = nullptr;
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetServerPasswordGet(
  LPWSTR primary, LPWSTR account, DWORD account_type, LPWSTR computer,
  PVOID auth, PVOID return_auth, PVOID encrypted_pw)
{
  (void)primary;
  (void)account_type;
  if (!account || !computer || !auth || !return_auth || !encrypted_pw) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetServerPasswordSet(
  LPWSTR primary, LPWSTR account, DWORD account_type, LPWSTR computer,
  PVOID auth, PVOID return_auth, PVOID new_pw)
{
  (void)primary;
  (void)account_type;
  if (!account || !computer || !auth || !return_auth || !new_pw) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetServerPasswordSet2(
  LPWSTR primary, LPWSTR account, DWORD account_type, LPWSTR computer,
  PVOID auth, PVOID return_auth, PVOID clear_pw)
{
  (void)primary;
  (void)account_type;
  if (!account || !computer || !auth || !return_auth || !clear_pw) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetServerReqChallenge(
  LPWSTR primary, LPWSTR computer, PVOID client_challenge,
  PVOID server_challenge)
{
  (void)primary;
  if (!computer || !client_challenge || !server_challenge) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetServerTrustPasswordsGet(
  LPWSTR trusted_dc, LPWSTR account, DWORD account_type, LPWSTR computer,
  PVOID auth, PVOID return_auth, PVOID new_pw, PVOID old_pw)
{
  (void)trusted_dc;
  (void)account_type;
  if (!account || !computer || !auth || !return_auth || !new_pw || !old_pw) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetlogonComputeClientDigest(
  LPWSTR server, LPWSTR domain, PBYTE message, ULONG message_size,
  PBYTE new_digest, PBYTE old_digest)
{
  (void)server;
  (void)domain;
  (void)old_digest;
  if ((message_size > 0 && !message) || !new_digest) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_NO_LOGON_SERVERS_;
}

NETAPI NTSTATUS WINAPI I_NetlogonComputeServerDigest(
  LPWSTR server, DWORD rid, PBYTE message, ULONG message_size,
  PBYTE new_digest, PBYTE old_digest)
{
  (void)server;
  (void)rid;
  (void)old_digest;
  if ((message_size > 0 && !message) || !new_digest) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_NO_LOGON_SERVERS_;
}

#define MAX_NL_BINDINGS 16

typedef struct NL_BINDING_ENTRY {
  BOOL Used;
  WCHAR Server[260];
  PVOID Handle;
} NL_BINDING_ENTRY;

static SRWLOCK g_nl_binding_lock = SRWLOCK_INIT;
static NL_BINDING_ENTRY g_nl_bindings[MAX_NL_BINDINGS];

NETAPI NTSTATUS WINAPI NlBindingAddServerToCache(LPWSTR server, PVOID handle)
{
  if (!server || !*server)
    return STATUS_INVALID_PARAMETER;

  AcquireSRWLockExclusive(&g_nl_binding_lock);
  int free_idx = -1;
  for (int i = 0; i < MAX_NL_BINDINGS; i++) {
    if (g_nl_bindings[i].Used) {
      if (!_wcsicmp(g_nl_bindings[i].Server, server)) {
        g_nl_bindings[i].Handle = handle;
        ReleaseSRWLockExclusive(&g_nl_binding_lock);
        return STATUS_SUCCESS;
      }
    }
    else if (free_idx < 0) {
      free_idx = i;
    }
  }
  if (free_idx < 0) {
    ReleaseSRWLockExclusive(&g_nl_binding_lock);
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  SIZE_T len = wcslen(server);
  if (len >= RTL_NUMBER_OF(g_nl_bindings[free_idx].Server)) {
    ReleaseSRWLockExclusive(&g_nl_binding_lock);
    return STATUS_NAME_TOO_LONG;
  }
  memcpy(g_nl_bindings[free_idx].Server, server, (len + 1) * sizeof(WCHAR));
  g_nl_bindings[free_idx].Handle = handle;
  g_nl_bindings[free_idx].Used = TRUE;
  ReleaseSRWLockExclusive(&g_nl_binding_lock);
  return STATUS_SUCCESS;
}

NETAPI NTSTATUS WINAPI NlBindingRemoveServerFromCache(
  LPWSTR server, PVOID handle)
{
  if (!server || !*server)
    return STATUS_INVALID_PARAMETER;

  AcquireSRWLockExclusive(&g_nl_binding_lock);
  for (int i = 0; i < MAX_NL_BINDINGS; i++) {
    if (g_nl_bindings[i].Used && !_wcsicmp(g_nl_bindings[i].Server, server)) {
      g_nl_bindings[i].Used = FALSE;
      g_nl_bindings[i].Server[0] = 0;
      g_nl_bindings[i].Handle = nullptr;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_nl_binding_lock);
  return STATUS_SUCCESS;
}

NETAPI NTSTATUS WINAPI NlBindingSetAuthInfo(
  LPWSTR server, PVOID binding, PVOID spn, DWORD auth_level, DWORD auth_svc)
{
  if (!binding)
    return STATUS_INVALID_PARAMETER;
  return STATUS_SUCCESS;
}
