/*
 * local groups that programs make. the machine has two groups of its own, Administrators and Users, whose members are
 * fixed (accounts.c); the others are kept in the registry, each with its relative id, its comment and the sids of its
 * members, and the lookups of names and sids in advapi32 read the same key. a member of a group does not change the
 * token of a process: the groups of a logon are those it was made with.
 */
#include <mime/nt.h>
#include <mime/win32/winbase.h>

#define NETAPI DECLSPEC_EXPORT

typedef DWORD NET_API_STATUS;
typedef LPCWSTR LMCSTR;

#define NERR_Success 0
#define NERR_GroupNotFound 2220
#define NERR_SpeGroupOp 2234
#define ERROR_NO_SUCH_ALIAS_CODE 1376
#define ERROR_MEMBER_NOT_IN_ALIAS_CODE 1377
#define ERROR_MEMBER_IN_ALIAS_CODE 1378
#define ERROR_ALIAS_EXISTS_CODE 1379
#define ERROR_NONE_MAPPED_CODE 1332
#define ALIAS_KEY L"SYSTEM\\CurrentControlSet\\Control\\Lsa\\Aliases"
#define FIRST_ALIAS_RID 1100

NETAPI NET_API_STATUS WINAPI NetApiBufferAllocate(DWORD size, LPVOID *buffer);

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

static const struct {
    PCWSTR Name, Comment;
} g_builtin[] = {
    {L"Administrators", L"Administrators have complete and unrestricted access to the computer/domain"},
    {L"Users", L"Users are prevented from making accidental or intentional system-wide changes and can run most applications"},
};

BOOL AliasIsBuiltin(LMCSTR name)
{
    for (DWORD i = 0; name && i < RTL_NUMBER_OF(g_builtin); i++)
        if (!_wcsicmp(name, g_builtin[i].Name))
            return TRUE;
    return FALSE;
}

/* the other groups of every machine. they cannot be made or deleted, but programs add members to them. */
static const struct {
    PCWSTR Name, Comment;
} g_stock[] = {
    {L"Guests", L"Guests have the same access as members of the Users group by default, except for the Guest account which is further restricted"},
    {L"Power Users", L"Power Users are included for backwards compatibility and possess limited administrative powers"},
    {L"Backup Operators", L"Backup Operators can override security restrictions for the sole purpose of backing up or restoring files"},
    {L"Replicator", L"Supports file replication in a domain"},
    {L"Remote Desktop Users", L"Members in this group are granted the right to logon remotely"},
    {L"Network Configuration Operators", L"Members in this group can have some administrative privileges to manage configuration of networking features"},
    {L"Performance Monitor Users", L"Members of this group can access performance counter data locally and remotely"},
    {L"Performance Log Users", L"Members of this group may schedule logging of performance counters, enable trace providers, and collect event traces both locally and via remote access to this computer"},
    {L"Distributed COM Users", L"Members are allowed to launch, activate and use Distributed COM objects on this machine."},
    {L"IIS_IUSRS", L"Built-in group used by Internet Information Services."},
    {L"Cryptographic Operators", L"Members are authorized to perform cryptographic operations."},
    {L"Event Log Readers", L"Members of this group can read event logs from local machine"},
    {L"Access Control Assistance Operators", L"Members of this group can remotely query authorization attributes and permissions for resources on this computer."},
    {L"Remote Management Users", L"Members of this group can access WMI resources over management protocols (such as WS-Management via the Windows Remote Management service). This applies only to WMI namespaces that grant access to the user."},
    {L"Device Owners", L"Members of this group can change system-wide settings."},
    {L"Hyper-V Administrators", L"Members of this group have complete and unrestricted access to all features of Hyper-V."},
    {L"System Managed Accounts Group", L"Members of this group are managed by the system."},
    {L"User Mode Hardware Operators", L"Members of this group may operate hardware from user mode."},
    {L"OpenSSH Users", L"Members of this group may connect to this computer using SSH."},
    {L"Agent Users", L"Members of this group are non-human agentic users."},
};

static int stock_index(LMCSTR name)
{
    for (int i = 0; name && i < (int)RTL_NUMBER_OF(g_stock); i++)
        if (!_wcsicmp(name, g_stock[i].Name))
            return i;
    return -1;
}

DWORD AliasStockCount(void)
{
    return RTL_NUMBER_OF(g_stock);
}

PCWSTR AliasStockName(DWORD index)
{
    return g_stock[index].Name;
}

PCWSTR AliasStockComment(DWORD index)
{
    return g_stock[index].Comment;
}

/* ------------------------------------------------------------------ advapi32 by name */

typedef BOOL(WINAPI *LOOKUP_NAME)(LPCWSTR, LPCWSTR, PVOID, LPDWORD, LPWSTR, LPDWORD, PDWORD);
typedef BOOL(WINAPI *LOOKUP_SID)(LPCWSTR, PVOID, LPWSTR, LPDWORD, LPWSTR, LPDWORD, PDWORD);
typedef BOOL(WINAPI *SID_TO_STRING)(PVOID, LPWSTR *);
typedef BOOL(WINAPI *STRING_TO_SID)(LPCWSTR, PVOID *);

static struct {
    LOOKUP_NAME lookup_name;
    LOOKUP_SID lookup_sid;
    SID_TO_STRING to_string;
    STRING_TO_SID from_string;
} g_adv;

static BOOL adv_ready(void)
{
    if (!g_adv.from_string) {
        HMODULE adv = LoadLibraryW(L"advapi32.dll");
        if (!adv)
            return FALSE;
        g_adv.lookup_name = (LOOKUP_NAME)GetProcAddress(adv, "LookupAccountNameW");
        g_adv.lookup_sid = (LOOKUP_SID)GetProcAddress(adv, "LookupAccountSidW");
        g_adv.to_string = (SID_TO_STRING)GetProcAddress(adv, "ConvertSidToStringSidW");
        g_adv.from_string = (STRING_TO_SID)GetProcAddress(adv, "ConvertStringSidToSidW");
    }
    return g_adv.lookup_name && g_adv.lookup_sid && g_adv.to_string && g_adv.from_string;
}

/* ------------------------------------------------------------------ the key of a group */

static BOOL valid_name(LMCSTR name)
{
    SIZE_T n = name ? wcslen(name) : 0;
    if (!n || n > 256)
        return FALSE;
    BOOL plain = FALSE;
    for (const WCHAR *c = name; *c; c++) {
        if (*c < 32 || wcschr(L"\"/\\[]:|<>+=;,?*@", *c))
            return FALSE;
        plain |= *c != L'.' && *c != L' ';
    }
    return plain;
}

static LONG open_alias(LMCSTR name, BOOL create, REGSAM access, HKEY *key)
{
    WCHAR path[400];
    _snwprintf(path, RTL_NUMBER_OF(path), ALIAS_KEY L"\\%ls", name);
    if (create)
        return RegCreateKeyExW(HKEY_LOCAL_MACHINE, path, 0, nullptr, 0, access, nullptr, key, nullptr);
    return RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, access, key);
}

static BOOL alias_exists(LMCSTR name)
{
    HKEY key;
    if (!valid_name(name) || open_alias(name, FALSE, KEY_QUERY_VALUE, &key))
        return FALSE;
    RegCloseKey(key);
    return TRUE;
}

static DWORD allocate_rid(void)
{
    HKEY root;
    DWORD rid = FIRST_ALIAS_RID, size = sizeof(rid), type;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, ALIAS_KEY, 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &root, nullptr))
        return 0;
    if (RegQueryValueExW(root, L"NextRid", nullptr, &type, (BYTE *)&rid, &size) || type != REG_DWORD)
        rid = FIRST_ALIAS_RID;
    DWORD next = rid + 1;
    RegSetValueExW(root, L"NextRid", 0, REG_DWORD, (const BYTE *)&next, sizeof(next));
    RegCloseKey(root);
    return rid;
}

static PWSTR read_text(HKEY key, PCWSTR name)
{
    DWORD size = 0, type;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &size) || type != REG_SZ)
        return nullptr;
    PWSTR text = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, size + 2 * sizeof(WCHAR));
    if (text && RegQueryValueExW(key, name, nullptr, &type, (BYTE *)text, &size)) {
        LocalFree(text);
        text = nullptr;
    }
    return text;
}

/* the members as a multi string of sids in text. */
static PWSTR read_members(HKEY key)
{
    DWORD size = 0, type;
    if (RegQueryValueExW(key, L"Members", nullptr, &type, nullptr, &size) || type != REG_MULTI_SZ)
        size = 0;
    PWSTR list = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, size + 4 * sizeof(WCHAR));
    if (list && size)
        RegQueryValueExW(key, L"Members", nullptr, &type, (BYTE *)list, &size);
    return list;
}

static BOOL has_member(PCWSTR list, PCWSTR sid)
{
    for (; *list; list += wcslen(list) + 1)
        if (!_wcsicmp(list, sid))
            return TRUE;
    return FALSE;
}

static SIZE_T list_chars(PCWSTR list)
{
    SIZE_T n = 0;
    for (; list[n]; n += wcslen(list + n) + 1)
        ;
    return n;
}

static void write_members(HKEY key, PCWSTR list)
{
    SIZE_T chars = list_chars(list) + 1;
    if (chars == 1)
        chars = 2;
    RegSetValueExW(key, L"Members", 0, REG_MULTI_SZ, (const BYTE *)list, (DWORD)(chars * sizeof(WCHAR)));
}

/* ------------------------------------------------------------------ the calls */

typedef struct LOCALGROUP_INFO_1 {
    LPWSTR Name, Comment;
} LOCALGROUP_INFO_1;

NETAPI NET_API_STATUS WINAPI NetLocalGroupAdd(LMCSTR server, DWORD level, LPBYTE buffer, LPDWORD parameter)
{
    if (parameter)
        *parameter = 0;
    if (level != 0 && level != 1)
        return ERROR_INVALID_LEVEL;
    if (!buffer)
        return ERROR_INVALID_PARAMETER;
    if (!local_server(server))
        return ERROR_BAD_NETPATH;
    LOCALGROUP_INFO_1 *info = (LOCALGROUP_INFO_1 *)buffer;
    if (!valid_name(info->Name))
        return ERROR_INVALID_NAME;
    if (AliasIsBuiltin(info->Name) || stock_index(info->Name) >= 0 || alias_exists(info->Name))
        return ERROR_ALIAS_EXISTS_CODE;
    DWORD rid = allocate_rid();
    HKEY key;
    if (!rid || open_alias(info->Name, TRUE, KEY_ALL_ACCESS, &key))
        return ERROR_ACCESS_DENIED;
    RegSetValueExW(key, L"Rid", 0, REG_DWORD, (const BYTE *)&rid, sizeof(rid));
    PCWSTR comment = level == 1 && info->Comment ? info->Comment : L"";
    RegSetValueExW(key, L"Comment", 0, REG_SZ, (const BYTE *)comment, (DWORD)((wcslen(comment) + 1) * sizeof(WCHAR)));
    write_members(key, L"\0");
    RegCloseKey(key);
    return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetLocalGroupDel(LMCSTR server, LMCSTR group)
{
    if (!group)
        return ERROR_INVALID_PARAMETER;
    if (!local_server(server))
        return ERROR_BAD_NETPATH;
    if (AliasIsBuiltin(group) || stock_index(group) >= 0)
        return NERR_SpeGroupOp;
    if (!alias_exists(group))
        return NERR_GroupNotFound;
    WCHAR path[400];
    _snwprintf(path, RTL_NUMBER_OF(path), ALIAS_KEY L"\\%ls", group);
    return RegDeleteKeyW(HKEY_LOCAL_MACHINE, path) ? ERROR_ACCESS_DENIED : NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetLocalGroupGetInfo(LMCSTR server, LMCSTR group, DWORD level, LPBYTE *buffer)
{
    if (!buffer || !group)
        return ERROR_INVALID_PARAMETER;
    *buffer = nullptr;
    if (level != 0 && level != 1 && level != 1002)
        return ERROR_INVALID_LEVEL;
    if (!local_server(server))
        return ERROR_BAD_NETPATH;
    PWSTR comment = nullptr;
    PCWSTR name = nullptr;
    DWORD index;
    HKEY key;
    BOOL stock = FALSE;
    for (index = 0; index < RTL_NUMBER_OF(g_builtin) && _wcsicmp(group, g_builtin[index].Name); index++)
        ;
    if (index < RTL_NUMBER_OF(g_builtin)) {
        name = g_builtin[index].Name;
        comment = (PWSTR)g_builtin[index].Comment;
    } else if (stock_index(group) >= 0) {
        name = g_stock[stock_index(group)].Name;
        comment = (PWSTR)g_stock[stock_index(group)].Comment;
        stock = TRUE;
    } else if (valid_name(group) && !open_alias(group, FALSE, KEY_QUERY_VALUE, &key)) {
        comment = read_text(key, L"Comment");
        RegCloseKey(key);
        name = group;
    } else {
        return NERR_GroupNotFound;
    }
    SIZE_T name_bytes = (wcslen(name) + 1) * sizeof(WCHAR), comment_bytes = ((comment ? wcslen(comment) : 0) + 1) * sizeof(WCHAR);
    SIZE_T fixed = level == 0 || level == 1002 ? sizeof(PVOID) : 2 * sizeof(PVOID);
    BYTE *memory;
    NET_API_STATUS status = NetApiBufferAllocate((DWORD)(fixed + name_bytes + comment_bytes), (LPVOID *)&memory);
    if (status) {
        if (comment && !stock && comment != (PWSTR)g_builtin[0].Comment && comment != (PWSTR)g_builtin[1].Comment)
            LocalFree(comment);
        return status;
    }
    WCHAR *name_copy = (WCHAR *)(memory + fixed), *comment_copy = (WCHAR *)(memory + fixed + name_bytes);
    memcpy(name_copy, name, name_bytes);
    if (comment)
        memcpy(comment_copy, comment, comment_bytes);
    else
        *comment_copy = 0;
    PVOID *fields = (PVOID *)memory;
    if (level == 1002)
        fields[0] = comment_copy;
    else {
        fields[0] = name_copy;
        if (level == 1)
            fields[1] = comment_copy;
    }
    if (comment && !stock && comment != (PWSTR)g_builtin[0].Comment && comment != (PWSTR)g_builtin[1].Comment)
        LocalFree(comment);
    *buffer = memory;
    return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetLocalGroupSetInfo(LMCSTR server, LMCSTR group, DWORD level, LPBYTE buffer, LPDWORD parameter)
{
    if (parameter)
        *parameter = 0;
    if (!group || !buffer)
        return ERROR_INVALID_PARAMETER;
    if (level != 0 && level != 1 && level != 1002)
        return ERROR_INVALID_LEVEL;
    if (!local_server(server))
        return ERROR_BAD_NETPATH;
    if (AliasIsBuiltin(group) || stock_index(group) >= 0)
        return ERROR_ACCESS_DENIED;
    HKEY key;
    if (!valid_name(group) || open_alias(group, FALSE, KEY_ALL_ACCESS, &key))
        return NERR_GroupNotFound;
    NET_API_STATUS status = NERR_Success;
    if (level == 1 || level == 1002) {
        PCWSTR comment = level == 1 ? ((LOCALGROUP_INFO_1 *)buffer)->Comment : *(LPWSTR *)buffer;
        if (!comment)
            comment = L"";
        RegSetValueExW(key, L"Comment", 0, REG_SZ, (const BYTE *)comment, (DWORD)((wcslen(comment) + 1) * sizeof(WCHAR)));
    } else if (_wcsicmp(*(LPWSTR *)buffer, group)) {
        /* a group is renamed by its key, which the lookups find by the name. */
        status = ERROR_ACCESS_DENIED;
    }
    RegCloseKey(key);
    return status;
}

/* the sid of a member the caller gave, by its sid or by its name. */
static NET_API_STATUS member_sid(DWORD level, const BYTE *entry, WCHAR **text)
{
    if (!adv_ready())
        return ERROR_PROC_NOT_FOUND;
    BYTE storage[68];
    const BYTE *sid = nullptr;
    if (level == 3) {
        LPWSTR name = *(LPWSTR *)entry;
        DWORD sid_size = sizeof(storage), domain_size = 256, use;
        WCHAR domain[256];
        if (!name || !g_adv.lookup_name(nullptr, name, storage, &sid_size, domain, &domain_size, &use))
            return ERROR_NONE_MAPPED_CODE;
        sid = storage;
    } else {
        sid = *(const BYTE **)entry;
        if (!sid)
            return ERROR_INVALID_PARAMETER;
    }
    return g_adv.to_string((PVOID)sid, text) ? NERR_Success : ERROR_INVALID_PARAMETER;
}

typedef enum MEMBER_CHANGE { MEMBERS_ADD, MEMBERS_DELETE, MEMBERS_SET } MEMBER_CHANGE;

static NET_API_STATUS change_members(LMCSTR server, LMCSTR group, DWORD level, LPBYTE buffer, DWORD count, MEMBER_CHANGE change)
{
    if (!group || (!buffer && count))
        return ERROR_INVALID_PARAMETER;
    if (level > 3)
        return ERROR_INVALID_LEVEL;
    if (!local_server(server))
        return ERROR_BAD_NETPATH;
    if (AliasIsBuiltin(group))
        return ERROR_ACCESS_DENIED;
    HKEY key;
    if (!valid_name(group) || open_alias(group, stock_index(group) >= 0, KEY_ALL_ACCESS, &key))
        return ERROR_NO_SUCH_ALIAS_CODE;
    SIZE_T stride = level == 0 || level == 3 ? sizeof(PVOID) : level == 1 ? 3 * sizeof(PVOID) : 3 * sizeof(PVOID);
    PWSTR list = read_members(key);
    NET_API_STATUS status = list ? NERR_Success : ERROR_NOT_ENOUGH_MEMORY;
    /* the new list is built apart, so a change that fails halfway leaves the group as it was. */
    SIZE_T capacity = (list ? list_chars(list) : 0) + 4 + (SIZE_T)count * 80;
    PWSTR next = status ? nullptr : LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, capacity * sizeof(WCHAR));
    if (!status && !next)
        status = ERROR_NOT_ENOUGH_MEMORY;
    if (!status) {
        if (change != MEMBERS_SET)
            memcpy(next, list, (list_chars(list) + 1) * sizeof(WCHAR));
        for (DWORD i = 0; i < count && !status; i++) {
            WCHAR *text = nullptr;
            status = member_sid(level, buffer + i * stride, &text);
            if (status)
                break;
            BOOL present = has_member(next, text);
            if (change == MEMBERS_DELETE) {
                if (!present) {
                    status = ERROR_MEMBER_NOT_IN_ALIAS_CODE;
                } else {
                    PWSTR out = next;
                    for (PWSTR at = next; *at;) {
                        SIZE_T n = wcslen(at) + 1;
                        PWSTR following = at + n;
                        if (_wcsicmp(at, text)) {
                            memmove(out, at, n * sizeof(WCHAR));
                            out += n;
                        }
                        at = following;
                    }
                    *out = 0;
                    out[1] = 0;
                }
            } else if (present) {
                if (change == MEMBERS_ADD)
                    status = ERROR_MEMBER_IN_ALIAS_CODE;
            } else {
                SIZE_T used = list_chars(next);
                memcpy(next + used, text, (wcslen(text) + 1) * sizeof(WCHAR));
                next[used + wcslen(text) + 1] = 0;
            }
            LocalFree(text);
        }
        if (!status)
            write_members(key, next);
    }
    LocalFree(list);
    LocalFree(next);
    RegCloseKey(key);
    return status;
}

NETAPI NET_API_STATUS WINAPI NetLocalGroupAddMembers(LMCSTR server, LMCSTR group, DWORD level, LPBYTE buffer, DWORD count)
{
    if (!buffer)
        return ERROR_INVALID_PARAMETER;
    return change_members(server, group, level, buffer, count, MEMBERS_ADD);
}

NETAPI NET_API_STATUS WINAPI NetLocalGroupDelMembers(LMCSTR server, LMCSTR group, DWORD level, LPBYTE buffer, DWORD count)
{
    if (!buffer)
        return ERROR_INVALID_PARAMETER;
    return change_members(server, group, level, buffer, count, MEMBERS_DELETE);
}

NETAPI NET_API_STATUS WINAPI NetLocalGroupSetMembers(LMCSTR server, LMCSTR group, DWORD level, LPBYTE buffer, DWORD count)
{
    return change_members(server, group, level, buffer, count, MEMBERS_SET);
}

NETAPI NET_API_STATUS WINAPI NetLocalGroupAddMember(LMCSTR server, LMCSTR group, PVOID sid)
{
    if (!sid)
        return ERROR_INVALID_PARAMETER;
    return change_members(server, group, 0, (LPBYTE)&sid, 1, MEMBERS_ADD);
}

NETAPI NET_API_STATUS WINAPI NetLocalGroupDelMember(LMCSTR server, LMCSTR group, PVOID sid)
{
    if (!sid)
        return ERROR_INVALID_PARAMETER;
    return change_members(server, group, 0, (LPBYTE)&sid, 1, MEMBERS_DELETE);
}

/* the groups made here, by name; the count and the names are the caller's to free. */
DWORD AliasNames(PWSTR **names)
{
    *names = nullptr;
    HKEY root;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, ALIAS_KEY, 0, KEY_READ, &root))
        return 0;
    DWORD count = 0, longest;
    if (RegQueryInfoKeyW(root, nullptr, nullptr, nullptr, &count, &longest, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr) ||
        !count) {
        RegCloseKey(root);
        return 0;
    }
    PWSTR *list = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, count * sizeof(PWSTR));
    DWORD found = 0;
    for (DWORD i = 0; list && i < count; i++) {
        WCHAR name[260];
        DWORD n = RTL_NUMBER_OF(name);
        if (RegEnumKeyExW(root, i, name, &n, nullptr, nullptr, nullptr, nullptr))
            break;
        if (stock_index(name) >= 0)
            continue;
        list[found] = LocalAlloc(LMEM_FIXED, (n + 1) * sizeof(WCHAR));
        if (list[found])
            wcscpy(list[found++], name);
    }
    RegCloseKey(root);
    *names = list;
    return found;
}

void AliasFreeNames(PWSTR *names, DWORD count)
{
    for (DWORD i = 0; names && i < count; i++)
        LocalFree(names[i]);
    LocalFree(names);
}

PWSTR AliasComment(PCWSTR name)
{
    HKEY key;
    if (open_alias(name, FALSE, KEY_QUERY_VALUE, &key))
        return nullptr;
    PWSTR comment = read_text(key, L"Comment");
    RegCloseKey(key);
    return comment;
}

/* the sids of the members of a made group as binary sids in one block, or null when the group is not there. */
DWORD AliasMemberSids(PCWSTR name, BYTE ***sids)
{
    *sids = nullptr;
    HKEY key;
    BOOL stock = stock_index(name) >= 0;
    if (!valid_name(name) || !adv_ready())
        return (DWORD)-1;
    PWSTR list;
    if (open_alias(name, FALSE, KEY_QUERY_VALUE, &key)) {
        /* a stock group nobody was added to has no key yet. */
        if (!stock)
            return (DWORD)-1;
        list = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, 4 * sizeof(WCHAR));
    } else {
        list = read_members(key);
        RegCloseKey(key);
    }
    if (!list)
        return (DWORD)-1;
    DWORD count = 0;
    for (PCWSTR at = list; *at; at += wcslen(at) + 1)
        count++;
    BYTE **result = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, (count ? count : 1) * sizeof(BYTE *));
    DWORD found = 0;
    for (PCWSTR at = list; result && *at; at += wcslen(at) + 1) {
        PVOID sid;
        if (g_adv.from_string(at, &sid))
            result[found++] = sid;
    }
    LocalFree(list);
    *sids = result;
    return found;
}

void AliasFreeSids(BYTE **sids, DWORD count)
{
    for (DWORD i = 0; sids && i < count; i++)
        LocalFree(sids[i]);
    LocalFree(sids);
}

/* the name of a member as domain and account, or its sid in text when no account has it. */
DWORD AliasMemberName(const BYTE *sid, PWSTR name, DWORD chars, DWORD *use)
{
    if (!adv_ready())
        return 0;
    WCHAR account[260], domain[260];
    DWORD name_size = RTL_NUMBER_OF(account), domain_size = RTL_NUMBER_OF(domain);
    if (g_adv.lookup_sid(nullptr, (PVOID)sid, account, &name_size, domain, &domain_size, use))
        return (DWORD)_snwprintf(name, chars, domain[0] ? L"%ls\\%ls" : L"%.0ls%ls", domain, account);
    WCHAR *text;
    *use = 8;
    if (!g_adv.to_string((PVOID)sid, &text))
        return 0;
    DWORD n = (DWORD)_snwprintf(name, chars, L"%ls", text);
    LocalFree(text);
    return n;
}

#define RPC_S_SERVER_UNAVAILABLE_ 1722
#define APE_AT_ID_NOT_FOUND_ 3806

NETAPI NET_API_STATUS WINAPI I_NetDfsGetVersion(LPWSTR server, LPDWORD version)
{
  if (!version)
    return ERROR_INVALID_PARAMETER;
  *version = 0;
  return local_server(server) ? RPC_S_SERVER_UNAVAILABLE_ : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI I_NetDfsIsThisADomainName(LPWSTR domain_name)
{
  if (!domain_name || !*domain_name)
    return ERROR_INVALID_PARAMETER;
  return ERROR_NOT_FOUND;
}

NETAPI NET_API_STATUS WINAPI NetDfsAdd(
  LPWSTR dfs_entry_path, LPWSTR server_name, LPWSTR share_name,
  LPWSTR comment, DWORD flags)
{
  if (!dfs_entry_path || !server_name || !share_name)
    return ERROR_INVALID_PARAMETER;
  return RPC_S_SERVER_UNAVAILABLE_;
}

NETAPI NET_API_STATUS WINAPI NetDfsAddFtRoot(
  LPWSTR server_name, LPWSTR root_share, LPWSTR ft_dfs_name, LPWSTR comment,
  DWORD flags)
{
  if (!server_name || !root_share || !ft_dfs_name)
    return ERROR_INVALID_PARAMETER;
  return local_server(server_name) ? RPC_S_SERVER_UNAVAILABLE_
                                   : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetDfsAddRootTarget(
  LPWSTR dfs_path, LPWSTR target_path, ULONG major_version, LPWSTR comment,
  ULONG flags)
{
  if (!dfs_path)
    return ERROR_INVALID_PARAMETER;
  return RPC_S_SERVER_UNAVAILABLE_;
}

NETAPI NET_API_STATUS WINAPI NetDfsAddStdRoot(
  LPWSTR server_name, LPWSTR root_share, LPWSTR comment, DWORD flags)
{
  if (!server_name || !root_share)
    return ERROR_INVALID_PARAMETER;
  return local_server(server_name) ? RPC_S_SERVER_UNAVAILABLE_
                                   : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetDfsAddStdRootForced(
  LPWSTR server_name, LPWSTR root_share, LPWSTR comment, LPWSTR store)
{
  if (!server_name || !root_share || !store)
    return ERROR_INVALID_PARAMETER;
  return local_server(server_name) ? RPC_S_SERVER_UNAVAILABLE_
                                   : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetDfsGetClientInfo(
  LPWSTR dfs_entry_path, LPWSTR server_name, LPWSTR share_name, DWORD level,
  LPBYTE *buffer)
{
  if (!buffer || !dfs_entry_path)
    return ERROR_INVALID_PARAMETER;
  *buffer = nullptr;
  if (level < 1 || level > 4)
    return ERROR_INVALID_LEVEL;
  return ERROR_NOT_FOUND;
}

NETAPI NET_API_STATUS WINAPI NetDfsGetDcAddress(
  LPWSTR server_name, LPWSTR *dc_ip_address, PBOOLEAN is_root, PULONG timeout)
{
  if (dc_ip_address)
    *dc_ip_address = nullptr;
  if (is_root)
    *is_root = FALSE;
  if (timeout)
    *timeout = 0;
  if (!server_name || !dc_ip_address || !is_root || !timeout)
    return ERROR_INVALID_PARAMETER;
  return local_server(server_name) ? RPC_S_SERVER_UNAVAILABLE_
                                   : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetDfsGetFtContainerSecurity(
  LPWSTR domain_name, DWORD sec_info, PVOID *pp_sd,
  LPDWORD sd_length)
{
  if (pp_sd)
    *pp_sd = nullptr;
  if (sd_length)
    *sd_length = 0;
  if (!domain_name || !pp_sd || !sd_length)
    return ERROR_INVALID_PARAMETER;
  return RPC_S_SERVER_UNAVAILABLE_;
}

NETAPI NET_API_STATUS WINAPI NetDfsGetInfo(
  LPWSTR dfs_entry_path, LPWSTR server_name, LPWSTR share_name, DWORD level,
  LPBYTE *buffer)
{
  if (!buffer || !dfs_entry_path)
    return ERROR_INVALID_PARAMETER;
  *buffer = nullptr;
  if ((level < 1 || level > 9) && level != 50 && level != 100 && level != 150)
    return ERROR_INVALID_LEVEL;
  return RPC_S_SERVER_UNAVAILABLE_;
}

NETAPI NET_API_STATUS WINAPI NetDfsGetSecurity(
  LPWSTR dfs_entry_path, DWORD sec_info, PVOID *pp_sd,
  LPDWORD sd_length)
{
  if (pp_sd)
    *pp_sd = nullptr;
  if (sd_length)
    *sd_length = 0;
  if (!dfs_entry_path || !pp_sd || !sd_length)
    return ERROR_INVALID_PARAMETER;
  return RPC_S_SERVER_UNAVAILABLE_;
}

NETAPI NET_API_STATUS WINAPI NetDfsGetStdContainerSecurity(
  LPWSTR machine_name, DWORD sec_info, PVOID *pp_sd,
  LPDWORD sd_length)
{
  if (pp_sd)
    *pp_sd = nullptr;
  if (sd_length)
    *sd_length = 0;
  if (!machine_name || !pp_sd || !sd_length)
    return ERROR_INVALID_PARAMETER;
  return local_server(machine_name) ? RPC_S_SERVER_UNAVAILABLE_
                                    : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetDfsGetSupportedNamespaceVersion(
  DWORD origin, PWSTR name, PVOID *version_info)
{
  if (!version_info)
    return ERROR_INVALID_PARAMETER;
  *version_info = nullptr;
  if (origin > 2 || !name || !*name)
    return ERROR_INVALID_PARAMETER;
  return RPC_S_SERVER_UNAVAILABLE_;
}

NETAPI NET_API_STATUS WINAPI NetDfsManagerGetConfigInfo(
  LPWSTR server_name, LPWSTR local_volume_entry_path, GUID *id_local_volume,
  DWORD relation_info_size, PVOID relation_info, PVOID *config_info,
  LPDWORD flags)
{
  if (config_info)
    *config_info = nullptr;
  if (!server_name)
    return ERROR_INVALID_PARAMETER;
  return local_server(server_name) ? RPC_S_SERVER_UNAVAILABLE_
                                   : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetDfsManagerInitialize(
  LPWSTR server_name, DWORD flags)
{
  if (!server_name)
    return ERROR_INVALID_PARAMETER;
  return local_server(server_name) ? RPC_S_SERVER_UNAVAILABLE_
                                   : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetDfsManagerSendSiteInfo(
  LPWSTR server_name, LPWSTR site_name, PVOID site_info)
{
  if (!server_name)
    return ERROR_INVALID_PARAMETER;
  return local_server(server_name) ? RPC_S_SERVER_UNAVAILABLE_
                                   : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetDfsMove(
  LPWSTR old_dfs_entry_path, LPWSTR new_dfs_entry_path, ULONG flags)
{
  if (!old_dfs_entry_path || !new_dfs_entry_path)
    return ERROR_INVALID_PARAMETER;
  return RPC_S_SERVER_UNAVAILABLE_;
}

NETAPI NET_API_STATUS WINAPI NetDfsRemove(
  LPWSTR dfs_entry_path, LPWSTR server_name, LPWSTR share_name)
{
  if (!dfs_entry_path)
    return ERROR_INVALID_PARAMETER;
  return RPC_S_SERVER_UNAVAILABLE_;
}

NETAPI NET_API_STATUS WINAPI NetDfsRemoveFtRoot(
  LPWSTR server_name, LPWSTR root_share, LPWSTR ft_dfs_name, DWORD flags)
{
  if (!server_name || !root_share || !ft_dfs_name)
    return ERROR_INVALID_PARAMETER;
  return local_server(server_name) ? RPC_S_SERVER_UNAVAILABLE_
                                   : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetDfsRemoveFtRootForced(
  LPWSTR domain_name, LPWSTR server_name, LPWSTR root_share,
  LPWSTR ft_dfs_name, DWORD flags)
{
  if (!domain_name || !server_name || !root_share || !ft_dfs_name)
    return ERROR_INVALID_PARAMETER;
  return RPC_S_SERVER_UNAVAILABLE_;
}

NETAPI NET_API_STATUS WINAPI NetDfsRemoveRootTarget(
  LPWSTR dfs_path, LPWSTR target_path, ULONG flags)
{
  if (!dfs_path)
    return ERROR_INVALID_PARAMETER;
  return RPC_S_SERVER_UNAVAILABLE_;
}

NETAPI NET_API_STATUS WINAPI NetDfsRemoveStdRoot(
  LPWSTR server_name, LPWSTR root_share, DWORD flags)
{
  if (!server_name || !root_share)
    return ERROR_INVALID_PARAMETER;
  return local_server(server_name) ? RPC_S_SERVER_UNAVAILABLE_
                                   : ERROR_BAD_NETPATH;
}

NETAPI NET_API_STATUS WINAPI NetDfsRename(LPWSTR path, LPWSTR new_path)
{
  if (!path || !new_path)
    return ERROR_INVALID_PARAMETER;
  return RPC_S_SERVER_UNAVAILABLE_;
}

NETAPI NET_API_STATUS WINAPI NetDfsSetClientInfo(
  LPWSTR dfs_entry_path, LPWSTR server_name, LPWSTR share_name, DWORD level,
  LPBYTE buffer)
{
  if (!dfs_entry_path || !buffer)
    return ERROR_INVALID_PARAMETER;
  if (level != 101 && level != 102)
    return ERROR_INVALID_LEVEL;
  return ERROR_NOT_FOUND;
}

NETAPI NET_API_STATUS WINAPI NetDfsSetFtContainerSecurity(
  LPWSTR domain_name, DWORD sec_info, PVOID sd)
{
  if (!domain_name || !sd)
    return ERROR_INVALID_PARAMETER;
  return RPC_S_SERVER_UNAVAILABLE_;
}

NETAPI NET_API_STATUS WINAPI NetDfsSetInfo(
  LPWSTR dfs_entry_path, LPWSTR server_name, LPWSTR share_name, DWORD level,
  LPBYTE buffer)
{
  if (!dfs_entry_path || !buffer)
    return ERROR_INVALID_PARAMETER;
  if (level < 100 || level > 107)
    return ERROR_INVALID_LEVEL;
  return RPC_S_SERVER_UNAVAILABLE_;
}

NETAPI NET_API_STATUS WINAPI NetDfsSetSecurity(
  LPWSTR dfs_entry_path, DWORD sec_info, PVOID sd)
{
  if (!dfs_entry_path || !sd)
    return ERROR_INVALID_PARAMETER;
  return RPC_S_SERVER_UNAVAILABLE_;
}

NETAPI NET_API_STATUS WINAPI NetDfsSetStdContainerSecurity(
  LPWSTR machine_name, DWORD sec_info, PVOID sd)
{
  if (!machine_name || !sd)
    return ERROR_INVALID_PARAMETER;
  return local_server(machine_name) ? RPC_S_SERVER_UNAVAILABLE_
                                    : ERROR_BAD_NETPATH;
}

NETAPI DWORD WINAPI DavAddConnection(
  HANDLE *connection_handle, LPCWSTR remote_name, LPCWSTR user_name,
  LPCWSTR password, PBYTE client_cert, DWORD cert_size)
{
  if (connection_handle)
    *connection_handle = nullptr;
  if (!connection_handle || !remote_name || !*remote_name)
    return ERROR_INVALID_PARAMETER;
  return ERROR_BAD_NETPATH;
}

NETAPI DWORD WINAPI DavDeleteConnection(HANDLE connection_handle)
{
  if (!connection_handle || connection_handle == INVALID_HANDLE_VALUE)
    return ERROR_INVALID_HANDLE;
  return ERROR_SUCCESS;
}

NETAPI DWORD WINAPI DavFlushFile(HANDLE file_handle)
{
  if (!file_handle || file_handle == INVALID_HANDLE_VALUE)
    return ERROR_INVALID_HANDLE;
  return FlushFileBuffers(file_handle) ? ERROR_SUCCESS : GetLastError();
}

NETAPI DWORD WINAPI DavGetExtendedError(
  HANDLE file_handle, DWORD *ext_error, LPWSTR ext_error_string,
  DWORD *c_ch_size)
{
  if (!ext_error || !c_ch_size)
    return ERROR_INVALID_PARAMETER;
  *ext_error = 0;
  if (!ext_error_string || *c_ch_size < 1) {
    *c_ch_size = 1;
    return ERROR_INSUFFICIENT_BUFFER;
  }
  ext_error_string[0] = 0;
  *c_ch_size = 1;
  return ERROR_SUCCESS;
}

#define MAX_AT_JOBS 64

typedef struct AT_INFO_ {
  DWORD_PTR JobTime;
  DWORD DaysOfMonth;
  UCHAR DaysOfWeek;
  UCHAR Flags;
  LPWSTR Command;
} AT_INFO_;

typedef struct AT_ENUM_ {
  DWORD JobId;
  DWORD_PTR JobTime;
  DWORD DaysOfMonth;
  UCHAR DaysOfWeek;
  UCHAR Flags;
  LPWSTR Command;
} AT_ENUM_;

typedef struct AT_JOB_SLOT {
  BOOL Used;
  DWORD JobId;
  DWORD_PTR JobTime;
  DWORD DaysOfMonth;
  UCHAR DaysOfWeek;
  UCHAR Flags;
  WCHAR Command[260];
} AT_JOB_SLOT;

static SRWLOCK g_at_lock = SRWLOCK_INIT;
static AT_JOB_SLOT g_at_jobs[MAX_AT_JOBS];
static DWORD g_at_next_id = 1;

NETAPI NET_API_STATUS WINAPI NetScheduleJobAdd(
  LPCWSTR server, LPBYTE buffer, LPDWORD job_id)
{
  if (!buffer || !job_id)
    return ERROR_INVALID_PARAMETER;
  *job_id = 0;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;

  const AT_INFO_ *info = (const AT_INFO_ *)buffer;
  if (!info->Command || !*info->Command)
    return ERROR_INVALID_PARAMETER;
  SIZE_T cmd_len = wcslen(info->Command);
  if (cmd_len >= RTL_NUMBER_OF(g_at_jobs[0].Command))
    return ERROR_INVALID_PARAMETER;

  AcquireSRWLockExclusive(&g_at_lock);
  int slot = -1;
  for (int i = 0; i < MAX_AT_JOBS; i++) {
    if (!g_at_jobs[i].Used) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    ReleaseSRWLockExclusive(&g_at_lock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  DWORD id = g_at_next_id++;
  g_at_jobs[slot].Used = TRUE;
  g_at_jobs[slot].JobId = id;
  g_at_jobs[slot].JobTime = info->JobTime;
  g_at_jobs[slot].DaysOfMonth = info->DaysOfMonth;
  g_at_jobs[slot].DaysOfWeek = info->DaysOfWeek;
  g_at_jobs[slot].Flags = info->Flags;
  memcpy(g_at_jobs[slot].Command, info->Command, (cmd_len + 1) * sizeof(WCHAR));
  ReleaseSRWLockExclusive(&g_at_lock);

  *job_id = id;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetScheduleJobDel(
  LPCWSTR server, DWORD min_job_id, DWORD max_job_id)
{
  if (min_job_id > max_job_id)
    return ERROR_INVALID_PARAMETER;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;

  BOOL removed = FALSE;
  AcquireSRWLockExclusive(&g_at_lock);
  for (int i = 0; i < MAX_AT_JOBS; i++) {
    if (g_at_jobs[i].Used && g_at_jobs[i].JobId >= min_job_id &&
        g_at_jobs[i].JobId <= max_job_id) {
      g_at_jobs[i].Used = FALSE;
      g_at_jobs[i].Command[0] = 0;
      removed = TRUE;
    }
  }
  ReleaseSRWLockExclusive(&g_at_lock);

  return removed ? NERR_Success : APE_AT_ID_NOT_FOUND_;
}

NETAPI NET_API_STATUS WINAPI NetScheduleJobEnum(
  LPCWSTR server, LPBYTE *buffer, DWORD pref_max_len, LPDWORD entries_read,
  LPDWORD total_entries, LPDWORD resume_handle)
{
  if (!buffer || !entries_read || !total_entries)
    return ERROR_INVALID_PARAMETER;
  *buffer = nullptr;
  *entries_read = 0;
  *total_entries = 0;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;

  AcquireSRWLockShared(&g_at_lock);
  DWORD count = 0;
  SIZE_T str_bytes = 0;
  for (int i = 0; i < MAX_AT_JOBS; i++) {
    if (g_at_jobs[i].Used) {
      count++;
      str_bytes += (wcslen(g_at_jobs[i].Command) + 1) * sizeof(WCHAR);
    }
  }

  if (!count) {
    ReleaseSRWLockShared(&g_at_lock);
    return NERR_Success;
  }

  SIZE_T fixed = count * sizeof(AT_ENUM_);
  BYTE *out = nullptr;
  NET_API_STATUS st = NetApiBufferAllocate((DWORD)(fixed + str_bytes),
                                           (LPVOID *)&out);
  if (st != NERR_Success) {
    ReleaseSRWLockShared(&g_at_lock);
    return st;
  }

  AT_ENUM_ *arr = (AT_ENUM_ *)out;
  BYTE *cur = out + fixed;
  DWORD idx = 0;
  for (int i = 0; i < MAX_AT_JOBS; i++) {
    if (g_at_jobs[i].Used) {
      SIZE_T n = (wcslen(g_at_jobs[i].Command) + 1) * sizeof(WCHAR);
      memcpy(cur, g_at_jobs[i].Command, n);
      arr[idx++] = (AT_ENUM_){
        .JobId = g_at_jobs[i].JobId,
        .JobTime = g_at_jobs[i].JobTime,
        .DaysOfMonth = g_at_jobs[i].DaysOfMonth,
        .DaysOfWeek = g_at_jobs[i].DaysOfWeek,
        .Flags = g_at_jobs[i].Flags,
        .Command = (LPWSTR)cur,
      };
      cur += n;
    }
  }
  ReleaseSRWLockShared(&g_at_lock);

  *buffer = out;
  *entries_read = count;
  *total_entries = count;
  if (resume_handle)
    *resume_handle = 0;
  return NERR_Success;
}

NETAPI NET_API_STATUS WINAPI NetScheduleJobGetInfo(
  LPCWSTR server, DWORD job_id, LPBYTE *buffer)
{
  if (!buffer)
    return ERROR_INVALID_PARAMETER;
  *buffer = nullptr;
  if (!local_server(server))
    return ERROR_BAD_NETPATH;

  AcquireSRWLockShared(&g_at_lock);
  for (int i = 0; i < MAX_AT_JOBS; i++) {
    if (g_at_jobs[i].Used && g_at_jobs[i].JobId == job_id) {
      SIZE_T n = (wcslen(g_at_jobs[i].Command) + 1) * sizeof(WCHAR);
      BYTE *out = nullptr;
      NET_API_STATUS st = NetApiBufferAllocate((DWORD)(sizeof(AT_INFO_) + n),
                                               (LPVOID *)&out);
      if (st != NERR_Success) {
        ReleaseSRWLockShared(&g_at_lock);
        return st;
      }
      LPWSTR cmd = (LPWSTR)(out + sizeof(AT_INFO_));
      memcpy(cmd, g_at_jobs[i].Command, n);
      *(AT_INFO_ *)out = (AT_INFO_){
        .JobTime = g_at_jobs[i].JobTime,
        .DaysOfMonth = g_at_jobs[i].DaysOfMonth,
        .DaysOfWeek = g_at_jobs[i].DaysOfWeek,
        .Flags = g_at_jobs[i].Flags,
        .Command = cmd,
      };
      ReleaseSRWLockShared(&g_at_lock);
      *buffer = out;
      return NERR_Success;
    }
  }
  ReleaseSRWLockShared(&g_at_lock);
  return APE_AT_ID_NOT_FOUND_;
}

NETAPI NET_API_STATUS WINAPI NetReplExportDirAdd(
  LPCWSTR server, DWORD level, const LPBYTE buf, LPDWORD parm_err)
{
  if (parm_err)
    *parm_err = 0;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetReplExportDirDel(
  LPCWSTR server, LPCWSTR dirname)
{
  (void)server;
  if (!dirname || !*dirname) {
    return ERROR_INVALID_PARAMETER;
  }
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetReplExportDirEnum(
  LPCWSTR server, DWORD level, LPBYTE *bufptr, DWORD pref_max_len,
  LPDWORD entries_read, LPDWORD total_entries, LPDWORD resume_handle)
{
  if (bufptr)
    *bufptr = nullptr;
  if (entries_read)
    *entries_read = 0;
  if (total_entries)
    *total_entries = 0;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetReplExportDirGetInfo(
  LPCWSTR server, LPCWSTR dirname, DWORD level, LPBYTE *bufptr)
{
  if (bufptr)
    *bufptr = nullptr;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetReplExportDirLock(
  LPCWSTR server, LPCWSTR dirname)
{
  (void)server;
  if (!dirname || !*dirname) {
    return ERROR_INVALID_PARAMETER;
  }
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetReplExportDirSetInfo(
  LPCWSTR server, LPCWSTR dirname, DWORD level, const LPBYTE buf,
  LPDWORD parm_err)
{
  if (parm_err)
    *parm_err = 0;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetReplExportDirUnlock(
  LPCWSTR server, LPCWSTR dirname, DWORD unlock_force)
{
  (void)server;
  (void)unlock_force;
  if (!dirname || !*dirname) {
    return ERROR_INVALID_PARAMETER;
  }
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetReplGetInfo(
  LPCWSTR server, DWORD level, LPBYTE *bufptr)
{
  if (bufptr)
    *bufptr = nullptr;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetReplSetInfo(
  LPCWSTR server, DWORD level, const LPBYTE buf, LPDWORD parm_err)
{
  if (parm_err)
    *parm_err = 0;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetReplImportDirAdd(
  LPCWSTR server, DWORD level, const LPBYTE buf, LPDWORD parm_err)
{
  if (parm_err)
    *parm_err = 0;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetReplImportDirDel(
  LPCWSTR server, LPCWSTR dirname)
{
  (void)server;
  if (!dirname || !*dirname) {
    return ERROR_INVALID_PARAMETER;
  }
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetReplImportDirEnum(
  LPCWSTR server, DWORD level, LPBYTE *bufptr, DWORD pref_max_len,
  LPDWORD entries_read, LPDWORD total_entries, LPDWORD resume_handle)
{
  if (bufptr)
    *bufptr = nullptr;
  if (entries_read)
    *entries_read = 0;
  if (total_entries)
    *total_entries = 0;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetReplImportDirGetInfo(
  LPCWSTR server, LPCWSTR dirname, DWORD level, LPBYTE *bufptr)
{
  if (bufptr)
    *bufptr = nullptr;
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetReplImportDirLock(
  LPCWSTR server, LPCWSTR dirname)
{
  (void)server;
  if (!dirname || !*dirname) {
    return ERROR_INVALID_PARAMETER;
  }
  return ERROR_NOT_SUPPORTED;
}

NETAPI NET_API_STATUS WINAPI NetReplImportDirUnlock(
  LPCWSTR server, LPCWSTR dirname, DWORD unlock_force)
{
  (void)server;
  (void)unlock_force;
  if (!dirname || !*dirname) {
    return ERROR_INVALID_PARAMETER;
  }
  return ERROR_NOT_SUPPORTED;
}
