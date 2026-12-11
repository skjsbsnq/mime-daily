#include "services.h"
#include <mime/win32/rpc.h>
#include "services/samr.h"

#define SAM_MAGIC 0x524d4153 /* "SAMR" */
#define STATUS_INVALID_HANDLE_ 0xC0000008
#define STATUS_INVALID_PARAMETER_ 0xC000000D
#define STATUS_NO_MEMORY_ 0xC0000017
#define STATUS_INVALID_INFO_CLASS_ 0xC0000003
#define STATUS_NOT_IMPLEMENTED_ 0xC0000002
#define STATUS_ACCESS_DENIED_ 0xC0000022
#define STATUS_OBJECT_TYPE_MISMATCH_ 0xC0000024
#define STATUS_NO_SUCH_USER_ 0xC0000064
#define STATUS_NO_SUCH_GROUP_ 0xC0000066
#define STATUS_NO_SUCH_DOMAIN_ 0xC00000DF
#define STATUS_NO_SUCH_ALIAS_ 0xC0000151
#define STATUS_SOME_NOT_MAPPED_ 0x00000107
#define STATUS_NONE_MAPPED_ 0xC0000073
#define STATUS_USER_EXISTS_ 0xC0000063
#define STATUS_GROUP_EXISTS_ 0xC0000065
#define STATUS_SPECIAL_ACCOUNT_ 0xC0000124
#define STATUS_MEMBER_NOT_IN_ALIAS_ 0xC0000152
#define STATUS_MEMBER_IN_ALIAS_ 0xC0000153
#define STATUS_ALIAS_EXISTS_ 0xC0000154
#define FIRST_ALIAS_RID 1100
#define SID_USE_USER 1
#define SID_USE_GROUP 2
#define SID_USE_ALIAS 4
#define SID_USE_UNKNOWN 8
#define ALIAS_KEY L"SYSTEM\\CurrentControlSet\\Control\\Lsa\\Aliases"
#define DOMAIN_USERS_RID 513
#define USER_READ_GENERAL_ 0x0001
#define USER_READ_PREFERENCES_ 0x0002
/* SE_GROUP_MANDATORY | SE_GROUP_ENABLED_BY_DEFAULT | SE_GROUP_ENABLED, how windows gives every membership. */
#define MEMBERSHIP_ATTRIBUTES 7

typedef enum { SAM_SERVER, SAM_DOMAIN, SAM_ALIAS, SAM_GROUP, SAM_USER } SAM_KIND;

typedef struct SAM_OBJECT {
    struct SAM_OBJECT *Next;
    DWORD Magic;
    SAM_KIND Kind;
    BOOL Builtin;
    DWORD Rid;
    DWORD Access, Pid;
    DWORD Session;
    ULONGLONG Logon;
    BYTE OwnerSid[68];
} SAM_OBJECT;
static SAM_OBJECT *g_sam_objects;
static SRWLOCK g_sam_dispatch_lock = SRWLOCK_INIT;

/* Called under the dispatch lock; rundown takes the same lock. */
static void free_object(SAMPR_HANDLE handle)
{
    SAM_OBJECT **at = &g_sam_objects;
    while (*at && *at != handle)
        at = &(*at)->Next;
    SAM_OBJECT *object = *at;
    if (object) {
        *at = object->Next;
        object->Magic = 0;
        SvcFree(object);
    }
}

/*
 * the aliases of BUILTIN on windows 11, by relative id, with the names netapi32 keeps their members under, below
 * Control\Lsa\Aliases. the account domain has the machine's user, the group None every user is in and the aliases
 * programs made, with the relative id netapi32 gave them.
 */
static const struct {
    DWORD Rid;
    const WCHAR *Name, *Comment;
} g_builtin[] = {
    {544, L"Administrators",
     L"Administrators have complete and unrestricted access to the computer/domain"},
    {545, L"Users",
     L"Users are prevented from making accidental or intentional system-wide changes and can run most applications"},
    {546, L"Guests",
     L"Guests have the same access as members of the Users group by default, except for the Guest account which is further restricted"},
    {547, L"Power Users",
     L"Power Users are included for backwards compatibility and possess limited administrative powers"},
    {551, L"Backup Operators",
     L"Backup Operators can override security restrictions for the sole purpose of backing up or restoring files"},
    {552, L"Replicator",
     L"Supports file replication in a domain"},
    {555, L"Remote Desktop Users",
     L"Members in this group are granted the right to logon remotely"},
    {556, L"Network Configuration Operators",
     L"Members in this group can have some administrative privileges to manage configuration of networking features"},
    {558, L"Performance Monitor Users",
     L"Members of this group can access performance counter data locally and remotely"},
    {559, L"Performance Log Users",
     L"Members of this group may schedule logging of performance counters, enable trace providers, and collect event traces both locally and via remote access to this computer"},
    {562, L"Distributed COM Users",
     L"Members are allowed to launch, activate and use Distributed COM objects on this machine."},
    {568, L"IIS_IUSRS",
     L"Built-in group used by Internet Information Services."},
    {569, L"Cryptographic Operators",
     L"Members are authorized to perform cryptographic operations."},
    {573, L"Event Log Readers",
     L"Members of this group can read event logs from local machine"},
    {578, L"Hyper-V Administrators",
     L"Members of this group have complete and unrestricted access to all features of Hyper-V."},
    {579, L"Access Control Assistance Operators",
     L"Members of this group can remotely query authorization attributes and permissions for resources on this computer."},
    {580, L"Remote Management Users",
     L"Members of this group can access WMI resources over management protocols (such as WS-Management via the Windows Remote Management service). This applies only to WMI namespaces that grant access to the user."},
    {581, L"System Managed Accounts Group",
     L"Members of this group are managed by the system."},
    {583, L"Device Owners",
     L"Members of this group can change system-wide settings."},
    {584, L"User Mode Hardware Operators",
     L"Members of this group may operate hardware from user mode."},
    {585, L"OpenSSH Users",
     L"Members of this group may connect to this computer using SSH."},
    {586, L"Agent Users",
     L"Members of this group are non-human agentic users."},
};

static const BYTE g_builtin_sid[] = {1, 1, 0, 0, 0, 0, 0, 5, 32, 0, 0, 0};
static const BYTE g_interactive_sid[] = {1, 1, 0, 0, 0, 0, 0, 5, 4, 0, 0, 0};
static const BYTE g_authenticated_sid[] = {1, 1, 0, 0, 0, 0, 0, 5, 11, 0, 0, 0};

static SAM_OBJECT *object_of(SAMPR_HANDLE handle)
{
    SAM_OBJECT *o = g_sam_objects;
    while (o && o != handle)
        o = o->Next;
    return o && SecurityRpcSameCaller(o->OwnerSid, o->Pid, o->Logon, o->Session) ? o : nullptr;
}

static PSECURITY_DESCRIPTOR g_sam_sd[5];
static const DWORD g_sam_all[] = {0xF003F, 0xF07FF, 0xF001F, 0xF001F, 0xF07FF};
/* The default local policy grants read and execute so the implemented query methods work. */
static const DWORD g_sam_default_access[] = {0x20031, 0x20385, 0x2000C, 0x20011, 0x2031B};
/* These four masks are the protocol's GENERIC_* mappings for the five object types. */
static const DWORD g_sam_generic_read[] = {0x20010, 0x20084, 0x20004, 0x20010, 0x2031A};
static const DWORD g_sam_generic_write[] = {0x2000E, 0x2047A, 0x20013, 0x2000E, 0x20044};
static const DWORD g_sam_generic_execute[] = {0x20021, 0x20301, 0x20008, 0x20001, 0x20041};

static long new_object(SAM_KIND kind, BOOL builtin, DWORD rid, DWORD access, SAMPR_HANDLE *out)
{
    *out = nullptr;
    HANDLE caller = nullptr;
    DWORD pid = 0;
    if (SecurityRpcCaller(&caller, &pid))
        return (long)STATUS_ACCESS_DENIED_;
    DWORD rights = 0, length = sizeof(PRIVILEGE_SET);
    PRIVILEGE_SET privileges;
    GENERIC_MAPPING mapping = {g_sam_generic_read[kind], g_sam_generic_write[kind], g_sam_generic_execute[kind],
                               g_sam_all[kind]};
    MapGenericMask(&access, &mapping);
    BOOL allowed = FALSE;
    BOOL checked = AccessCheck(g_sam_sd[kind], caller, access, &mapping, &privileges, &length, &rights, &allowed);
    BYTE caller_user[256];
    DWORD caller_user_size = 0;
    BOOL have_identity = GetTokenInformation(caller, TokenUser, caller_user, sizeof(caller_user), &caller_user_size);
    const BYTE *caller_sid = have_identity ? *(const BYTE *const *)caller_user : nullptr;
    if (!have_identity || !caller_sid || caller_sid[0] != 1 || caller_sid[1] > 15) {
        CloseHandle(caller);
        return (long)STATUS_ACCESS_DENIED_;
    }
    BYTE owner_sid[68] = {};
    memcpy(owner_sid, caller_sid, 8 + caller_sid[1] * sizeof(DWORD));
    CloseHandle(caller);
    if (!checked || !allowed)
        return (long)STATUS_ACCESS_DENIED_;
    SAM_OBJECT *o = SvcAllocZero(sizeof(*o));
    if (!o)
        return (long)STATUS_NO_MEMORY_;
    o->Magic = SAM_MAGIC;
    o->Kind = kind;
    o->Builtin = builtin;
    o->Rid = rid;
    o->Access = rights;
    o->Pid = pid;
    memcpy(o->OwnerSid, owner_sid, 8 + owner_sid[1] * sizeof(DWORD));
    if (SecurityRpcIdentity(o->OwnerSid, &o->Pid, &o->Logon, &o->Session)) {
        SvcFree(o);
        return (long)STATUS_ACCESS_DENIED_;
    }
    o->Next = g_sam_objects;
    g_sam_objects = o;
    *out = o;
    return 0;
}

static DWORD sid_size(const BYTE *sid)
{
    return 8 + sid[1] * sizeof(DWORD);
}

/* the machine's user and the account domain, its sid without the last part. */
static BOOL account_domain(BYTE domain[68], DWORD *user_rid, WCHAR name[64])
{
    BYTE user[68];
    WCHAR scratch[64];
    if (!LsaMachineUser(user, name ? name : scratch))
        return FALSE;
    memcpy(domain, user, sid_size(user));
    domain[1]--;
    if (user_rid)
        memcpy(user_rid, user + 8 + domain[1] * sizeof(DWORD), sizeof(DWORD));
    return TRUE;
}

static BOOL same_sid(const BYTE *a, const BYTE *b)
{
    return a[1] == b[1] && !memcmp(a, b, sid_size(a));
}

/* the sid of a relative id of a domain. */
static void domain_sid(BOOL builtin, const BYTE *account, DWORD rid, BYTE out[68])
{
    const BYTE *base = builtin ? g_builtin_sid : account;
    memcpy(out, base, sid_size(base));
    memcpy(out + 8 + out[1] * sizeof(DWORD), &rid, sizeof(DWORD));
    out[1]++;
}

static const WCHAR *builtin_name(DWORD rid)
{
    for (size_t i = 0; i < RTL_NUMBER_OF(g_builtin); i++)
        if (g_builtin[i].Rid == rid)
            return g_builtin[i].Name;
    return nullptr;
}

/* the name of a group a program made in the account domain, from its relative id. */
static BOOL made_alias(DWORD rid, WCHAR name[257])
{
    HKEY root;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, ALIAS_KEY, 0, KEY_READ, &root))
        return FALSE;
    BOOL found = FALSE;
    for (DWORD i = 0; !found; i++) {
        DWORD chars = 257;
        if (RegEnumKeyExW(root, i, name, &chars, nullptr, nullptr, nullptr, nullptr))
            break;
        DWORD value = 0, size = sizeof(value);
        if (!RegGetValueW(root, name, L"Rid", RRF_RT_REG_DWORD, nullptr, &value, &size) && value == rid)
            found = TRUE;
    }
    RegCloseKey(root);
    return found;
}

typedef struct SID_LIST {
    BYTE (*Sids)[68];
    DWORD Count, Capacity;
} SID_LIST;

static BOOL list_add(SID_LIST *list, const BYTE *sid)
{
    if (list->Count == list->Capacity) {
        DWORD capacity = list->Capacity ? list->Capacity * 2 : 8;
        BYTE (*grown)[68] = SvcAllocZero(capacity * sizeof(*grown));
        if (!grown)
            return FALSE;
        if (list->Sids)
            memcpy(grown, list->Sids, list->Count * sizeof(*grown));
        SvcFree(list->Sids);
        list->Sids = grown;
        list->Capacity = capacity;
    }
    memcpy(list->Sids[list->Count++], sid, sid_size(sid));
    return TRUE;
}

/* the sids of the Members value of a group's key, as netapi32 writes it. */
static void registry_members(const WCHAR *name, SID_LIST *list)
{
    WCHAR path[400];
    _snwprintf(path, RTL_NUMBER_OF(path), ALIAS_KEY L"\\%ls", name);
    path[RTL_NUMBER_OF(path) - 1] = 0;
    DWORD size = 0;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, path, L"Members", RRF_RT_REG_MULTI_SZ, nullptr, nullptr, &size) || !size)
        return;
    WCHAR *text = SvcAllocZero(size + 2 * sizeof(WCHAR));
    if (!text)
        return;
    if (!RegGetValueW(HKEY_LOCAL_MACHINE, path, L"Members", RRF_RT_REG_MULTI_SZ, nullptr, text, &size)) {
        for (const WCHAR *at = text; *at; at += wcslen(at) + 1) {
            PSID sid;
            if (ConvertStringSidToSidW(at, &sid)) {
                if (((const BYTE *)sid)[0] == 1 && ((const BYTE *)sid)[1] <= 15)
                    list_add(list, sid);
                LocalFree(sid);
            }
        }
    }
    SvcFree(text);
}

/*
 * the members of an alias. Administrators and Users are the machine's own, with the user in both as windows puts the
 * account made at setup, and Users also INTERACTIVE and Authenticated Users; the others are the ones programs added.
 */
static BOOL alias_members(BOOL builtin, DWORD rid, SID_LIST *list)
{
    BYTE account[68], user[68];
    DWORD user_rid;
    BOOL has_user = account_domain(account, &user_rid, nullptr);
    if (has_user)
        domain_sid(FALSE, account, user_rid, user);
    if (builtin) {
        const WCHAR *name = builtin_name(rid);
        if (!name)
            return FALSE;
        if (rid == 545) {
            list_add(list, g_interactive_sid);
            list_add(list, g_authenticated_sid);
        }
        if ((rid == 544 || rid == 545) && has_user)
            list_add(list, user);
        if (rid != 544 && rid != 545)
            registry_members(name, list);
        return TRUE;
    }
    WCHAR name[257];
    if (!made_alias(rid, name))
        return FALSE;
    registry_members(name, list);
    return TRUE;
}

handle_t WINAPI PSAMPR_SERVER_NAME_bind(PSAMPR_SERVER_NAME name)
{
    return nullptr;
}

void WINAPI PSAMPR_SERVER_NAME_unbind(PSAMPR_SERVER_NAME name, handle_t binding)
{
}

handle_t WINAPI PSAMPR_SERVER_NAME_STRING_bind(PSAMPR_SERVER_NAME_STRING name)
{
    return nullptr;
}

void WINAPI PSAMPR_SERVER_NAME_STRING_unbind(PSAMPR_SERVER_NAME_STRING name, handle_t binding)
{
}

void WINAPI SAMPR_HANDLE_rundown(void *handle)
{
    AcquireSRWLockExclusive(&g_sam_dispatch_lock);
    free_object(handle);
    ReleaseSRWLockExclusive(&g_sam_dispatch_lock);
}

long WINAPI samr_SamrConnect_s(PSAMPR_SERVER_NAME ServerName, SAMPR_HANDLE *ServerHandle, unsigned long DesiredAccess)
{
    return new_object(SAM_SERVER, FALSE, 0, DesiredAccess, ServerHandle);
}

long WINAPI samr_SamrConnect2_s(PSAMPR_SERVER_NAME_STRING ServerName, SAMPR_HANDLE *ServerHandle,
                                unsigned long DesiredAccess)
{
    return new_object(SAM_SERVER, FALSE, 0, DesiredAccess, ServerHandle);
}

long WINAPI samr_SamrConnect4_s(PSAMPR_SERVER_NAME_STRING ServerName, SAMPR_HANDLE *ServerHandle,
                                unsigned long ClientRevision, unsigned long DesiredAccess)
{
    return new_object(SAM_SERVER, FALSE, 0, DesiredAccess, ServerHandle);
}

long WINAPI samr_SamrConnect5_s(PSAMPR_SERVER_NAME_STRING ServerName, unsigned long DesiredAccess,
                                unsigned long InVersion, SAMPR_REVISION_INFO *InRevisionInfo, unsigned long *OutVersion,
                                SAMPR_REVISION_INFO *OutRevisionInfo, SAMPR_HANDLE *ServerHandle)
{
    *OutVersion = 1;
    OutRevisionInfo->V1.Revision = 3;
    OutRevisionInfo->V1.SupportedFeatures = 0;
    return new_object(SAM_SERVER, FALSE, 0, DesiredAccess, ServerHandle);
}

long WINAPI samr_SamrCloseHandle_s(SAMPR_HANDLE *SamHandle)
{
    SAM_OBJECT *o = object_of(*SamHandle);
    if (!o)
        return (long)STATUS_INVALID_HANDLE_;
    free_object(o);
    *SamHandle = nullptr;
    return 0;
}

long WINAPI samr_SamrOpenDomain_s(SAMPR_HANDLE ServerHandle, unsigned long DesiredAccess, RPC_SID *DomainId,
                                  SAMPR_HANDLE *DomainHandle)
{
    SAM_OBJECT *authorized = object_of(ServerHandle);
    if (!authorized)
        return (long)STATUS_INVALID_HANDLE_;
    if ((authorized->Access & 0x20) != 0x20)
        return (long)STATUS_ACCESS_DENIED_;

    SAM_OBJECT *server = object_of(ServerHandle);
    if (!server)
        return (long)STATUS_INVALID_HANDLE_;
    if (server->Kind != SAM_SERVER)
        return (long)STATUS_OBJECT_TYPE_MISMATCH_;
    const BYTE *wanted = (const BYTE *)DomainId;
    if (!wanted || wanted[0] != 1 || wanted[1] > 15)
        return (long)STATUS_INVALID_PARAMETER_;
    if (same_sid(wanted, g_builtin_sid))
        return new_object(SAM_DOMAIN, TRUE, 0, DesiredAccess, DomainHandle);
    BYTE account[68];
    if (account_domain(account, nullptr, nullptr) && same_sid(wanted, account))
        return new_object(SAM_DOMAIN, FALSE, 0, DesiredAccess, DomainHandle);
    return (long)STATUS_NO_SUCH_DOMAIN_;
}

static SAM_OBJECT *domain_of(SAMPR_HANDLE handle, long *status)
{
    SAM_OBJECT *o = object_of(handle);
    *status = !o ? (long)STATUS_INVALID_HANDLE_ : o->Kind != SAM_DOMAIN ? (long)STATUS_OBJECT_TYPE_MISMATCH_ : 0;
    return *status ? nullptr : o;
}

long WINAPI samr_SamrOpenAlias_s(SAMPR_HANDLE DomainHandle, unsigned long DesiredAccess, unsigned long Id,
                                 SAMPR_HANDLE *Handle)
{
    SAM_OBJECT *authorized = object_of(DomainHandle);
    if (!authorized)
        return (long)STATUS_INVALID_HANDLE_;
    if ((authorized->Access & 0x200) != 0x200)
        return (long)STATUS_ACCESS_DENIED_;

    long status;
    SAM_OBJECT *domain = domain_of(DomainHandle, &status);
    if (!domain)
        return status;
    WCHAR name[257];
    if (domain->Builtin ? !builtin_name(Id) : !made_alias(Id, name))
        return (long)STATUS_NO_SUCH_ALIAS_;
    return new_object(SAM_ALIAS, domain->Builtin, Id, DesiredAccess, Handle);
}

long WINAPI samr_SamrOpenGroup_s(SAMPR_HANDLE DomainHandle, unsigned long DesiredAccess, unsigned long Id,
                                 SAMPR_HANDLE *Handle)
{
    SAM_OBJECT *authorized = object_of(DomainHandle);
    if (!authorized)
        return (long)STATUS_INVALID_HANDLE_;
    if ((authorized->Access & 0x200) != 0x200)
        return (long)STATUS_ACCESS_DENIED_;

    long status;
    SAM_OBJECT *domain = domain_of(DomainHandle, &status);
    if (!domain)
        return status;
    if (domain->Builtin || Id != DOMAIN_USERS_RID)
        return (long)STATUS_NO_SUCH_GROUP_;
    return new_object(SAM_GROUP, FALSE, Id, DesiredAccess, Handle);
}

long WINAPI samr_SamrOpenUser_s(SAMPR_HANDLE DomainHandle, unsigned long DesiredAccess, unsigned long Id,
                                SAMPR_HANDLE *Handle)
{
    SAM_OBJECT *authorized = object_of(DomainHandle);
    if (!authorized)
        return (long)STATUS_INVALID_HANDLE_;
    if ((authorized->Access & 0x200) != 0x200)
        return (long)STATUS_ACCESS_DENIED_;

    long status;
    SAM_OBJECT *domain = domain_of(DomainHandle, &status);
    if (!domain)
        return status;
    BYTE account[68];
    DWORD user_rid;
    if (domain->Builtin || !account_domain(account, &user_rid, nullptr) || Id != user_rid)
        return (long)STATUS_NO_SUCH_USER_;
    return new_object(SAM_USER, FALSE, Id, DesiredAccess, Handle);
}

static long copy_sids(const SID_LIST *list, SAMPR_PSID_ARRAY_OUT *out)
{
    out->Count = 0;
    out->Sids = nullptr;
    if (!list->Count)
        return 0;
    out->Sids = MIDL_user_allocate(list->Count * sizeof(*out->Sids));
    if (!out->Sids)
        return (long)STATUS_NO_MEMORY_;
    for (DWORD i = 0; i < list->Count; i++) {
        DWORD size = sid_size(list->Sids[i]);
        out->Sids[i].SidPointer = MIDL_user_allocate(size);
        if (!out->Sids[i].SidPointer)
            return (long)STATUS_NO_MEMORY_;
        memcpy(out->Sids[i].SidPointer, list->Sids[i], size);
        out->Count++;
    }
    return 0;
}

long WINAPI samr_SamrGetMembersInAlias_s(SAMPR_HANDLE AliasHandle, SAMPR_PSID_ARRAY_OUT *Members)
{
    if (Members) {
        Members->Count = 0;
        Members->Sids = nullptr;
    }
    if (!Members)
        return (long)STATUS_INVALID_PARAMETER_;
    SAM_OBJECT *authorized = object_of(AliasHandle);
    if (!authorized)
        return (long)STATUS_INVALID_HANDLE_;
    if ((authorized->Access & 0x4) != 0x4)
        return (long)STATUS_ACCESS_DENIED_;

    SAM_OBJECT *alias = object_of(AliasHandle);
    if (!alias)
        return (long)STATUS_INVALID_HANDLE_;
    if (alias->Kind != SAM_ALIAS)
        return (long)STATUS_OBJECT_TYPE_MISMATCH_;
    SID_LIST list = {};
    long status = alias_members(alias->Builtin, alias->Rid, &list) ? copy_sids(&list, Members)
                                                                   : (long)STATUS_NO_SUCH_ALIAS_;
    SvcFree(list.Sids);
    return status;
}

/* the aliases of a domain any of the sids is a member of, in the order of their relative ids. */
long WINAPI samr_SamrGetAliasMembership_s(SAMPR_HANDLE DomainHandle, SAMPR_PSID_ARRAY *SidArray,
                                          SAMPR_ULONG_ARRAY *Membership)
{
    SAM_OBJECT *authorized = object_of(DomainHandle);
    if (!authorized)
        return (long)STATUS_INVALID_HANDLE_;
    if ((authorized->Access & 0x80) != 0x80)
        return (long)STATUS_ACCESS_DENIED_;

    Membership->Count = 0;
    Membership->Element = nullptr;
    long status;
    SAM_OBJECT *domain = domain_of(DomainHandle, &status);
    if (!domain)
        return status;
    if (!SidArray || SidArray->Count > 1024 || (SidArray->Count && !SidArray->Sids))
        return (long)STATUS_INVALID_PARAMETER_;
    for (DWORD i = 0; i < SidArray->Count; i++) {
        const BYTE *sid = (const BYTE *)SidArray->Sids[i].SidPointer;
        if (!sid || sid[0] != 1 || sid[1] > 15)
            return (long)STATUS_INVALID_PARAMETER_;
    }
    DWORD capacity = RTL_NUMBER_OF(g_builtin), found = 0, count = 0;
    HKEY root = nullptr;
    if (!domain->Builtin && !RegOpenKeyExW(HKEY_LOCAL_MACHINE, ALIAS_KEY, 0, KEY_READ, &root)) {
        if (RegQueryInfoKeyW(root, nullptr, nullptr, nullptr, &capacity, nullptr, nullptr, nullptr,
                             nullptr, nullptr, nullptr, nullptr) || capacity > 0x10000) {
            RegCloseKey(root);
            return (long)STATUS_INVALID_PARAMETER_;
        }
    }
    DWORD *candidates = SvcAlloc((capacity ? capacity : 1) * sizeof(DWORD) * 2);
    if (!candidates) {
        if (root) RegCloseKey(root);
        return (long)STATUS_NO_MEMORY_;
    }
    DWORD *rids = candidates + capacity;
    if (domain->Builtin) {
        for (size_t i = 0; i < RTL_NUMBER_OF(g_builtin); i++)
            candidates[count++] = g_builtin[i].Rid;
    } else {
        if (root) {
            WCHAR name[257];
            for (DWORD i = 0; count < capacity; i++) {
                DWORD chars = RTL_NUMBER_OF(name), rid = 0, size = sizeof(rid);
                if (RegEnumKeyExW(root, i, name, &chars, nullptr, nullptr, nullptr, nullptr))
                    break;
                if (!RegGetValueW(root, name, L"Rid", RRF_RT_REG_DWORD, nullptr, &rid, &size))
                    candidates[count++] = rid;
            }
            RegCloseKey(root);
        }
        for (DWORD i = 1; i < count; i++)
            for (DWORD j = i; j && candidates[j - 1] > candidates[j]; j--) {
                DWORD t = candidates[j];
                candidates[j] = candidates[j - 1];
                candidates[j - 1] = t;
            }
    }
    for (DWORD c = 0; c < count; c++) {
        SID_LIST list = {};
        BOOL member = FALSE;
        if (alias_members(domain->Builtin, candidates[c], &list))
            for (DWORD s = 0; !member && s < SidArray->Count; s++) {
                const BYTE *sid = (const BYTE *)SidArray->Sids[s].SidPointer;
                for (DWORD m = 0; sid && !member && m < list.Count; m++)
                    member = same_sid(sid, list.Sids[m]);
            }
        SvcFree(list.Sids);
        if (member)
            rids[found++] = candidates[c];
    }
    if (!found) {
        SvcFree(candidates);
        return 0;
    }
    Membership->Element = MIDL_user_allocate(found * sizeof(DWORD));
    if (!Membership->Element) {
        SvcFree(candidates);
        return (long)STATUS_NO_MEMORY_;
    }
    memcpy(Membership->Element, rids, found * sizeof(DWORD));
    Membership->Count = found;
    SvcFree(candidates);
    return 0;
}

long WINAPI samr_SamrGetMembersInGroup_s(SAMPR_HANDLE GroupHandle, SAMPR_GET_MEMBERS_BUFFER **Members)
{
    SAM_OBJECT *authorized = object_of(GroupHandle);
    if (!authorized)
        return (long)STATUS_INVALID_HANDLE_;
    if ((authorized->Access & 0x10) != 0x10)
        return (long)STATUS_ACCESS_DENIED_;

    *Members = nullptr;
    SAM_OBJECT *group = object_of(GroupHandle);
    if (!group)
        return (long)STATUS_INVALID_HANDLE_;
    if (group->Kind != SAM_GROUP)
        return (long)STATUS_OBJECT_TYPE_MISMATCH_;
    SAMPR_GET_MEMBERS_BUFFER *out = MIDL_user_allocate(sizeof(*out));
    if (!out)
        return (long)STATUS_NO_MEMORY_;
    memset(out, 0, sizeof(*out));
    *Members = out;
    BYTE account[68];
    DWORD user_rid;
    if (account_domain(account, &user_rid, nullptr)) {
        out->Members = MIDL_user_allocate(sizeof(DWORD));
        out->Attributes = MIDL_user_allocate(sizeof(DWORD));
        if (!out->Members || !out->Attributes)
            return (long)STATUS_NO_MEMORY_;
        out->Members[0] = user_rid;
        out->Attributes[0] = MEMBERSHIP_ATTRIBUTES;
        out->MemberCount = 1;
    }
    return 0;
}

static BOOL copy_string(RPC_UNICODE_STRING *out, const WCHAR *text)
{
    size_t n = text ? wcslen(text) : 0;
    out->Length = out->MaximumLength = (unsigned short)(n * sizeof(WCHAR));
    out->Buffer = nullptr;
    if (!n)
        return TRUE;
    out->Buffer = MIDL_user_allocate(n * sizeof(WCHAR));
    if (!out->Buffer)
        return FALSE;
    memcpy(out->Buffer, text, n * sizeof(WCHAR));
    return TRUE;
}

long WINAPI samr_SamrQueryInformationUser_s(SAMPR_HANDLE UserHandle, USER_INFORMATION_CLASS UserInformationClass,
                                            SAMPR_USER_INFO_BUFFER **Buffer)
{
    *Buffer = nullptr;
    SAM_OBJECT *user = object_of(UserHandle);
    if (!user)
        return (long)STATUS_INVALID_HANDLE_;
    if (user->Kind != SAM_USER)
        return (long)STATUS_OBJECT_TYPE_MISMATCH_;
    /* the right a class needs is checked before whether it is answered: the preferences need USER_READ_PREFERENCES. */
    DWORD needed = UserInformationClass == 2 ? USER_READ_PREFERENCES_ : USER_READ_GENERAL_;
    if ((user->Access & needed) != needed)
        return (long)STATUS_ACCESS_DENIED_;
    if (UserInformationClass != UserGeneralInformation && UserInformationClass != UserNameInformation &&
        UserInformationClass != UserPrimaryGroupInformation)
        return (long)STATUS_INVALID_INFO_CLASS_;
    BYTE account[68];
    WCHAR name[64];
    if (!account_domain(account, nullptr, name))
        return (long)STATUS_NO_SUCH_USER_;
    SAMPR_USER_INFO_BUFFER *info = MIDL_user_allocate(sizeof(*info));
    if (!info)
        return (long)STATUS_NO_MEMORY_;
    memset(info, 0, sizeof(*info));
    *Buffer = info;
    BOOL ok = TRUE;
    switch (UserInformationClass) {
    case UserGeneralInformation:
        ok = copy_string(&info->General.UserName, name);
        info->General.PrimaryGroupId = DOMAIN_USERS_RID;
        break;
    case UserNameInformation:
        ok = copy_string(&info->Name.UserName, name);
        break;
    default:
        info->PrimaryGroup.PrimaryGroupId = DOMAIN_USERS_RID;
        break;
    }
    return ok ? 0 : (long)STATUS_NO_MEMORY_;
}

long WINAPI samr_SamrGetGroupsForUser_s(SAMPR_HANDLE UserHandle, SAMPR_GET_GROUPS_BUFFER **Groups)
{
    SAM_OBJECT *authorized = object_of(UserHandle);
    if (!authorized)
        return (long)STATUS_INVALID_HANDLE_;
    if ((authorized->Access & 0x100) != 0x100)
        return (long)STATUS_ACCESS_DENIED_;

    *Groups = nullptr;
    SAM_OBJECT *user = object_of(UserHandle);
    if (!user)
        return (long)STATUS_INVALID_HANDLE_;
    if (user->Kind != SAM_USER)
        return (long)STATUS_OBJECT_TYPE_MISMATCH_;
    SAMPR_GET_GROUPS_BUFFER *out = MIDL_user_allocate(sizeof(*out));
    if (!out)
        return (long)STATUS_NO_MEMORY_;
    memset(out, 0, sizeof(*out));
    *Groups = out;
    out->Groups = MIDL_user_allocate(sizeof(*out->Groups));
    if (!out->Groups)
        return (long)STATUS_NO_MEMORY_;
    out->Groups[0].RelativeId = DOMAIN_USERS_RID;
    out->Groups[0].Attributes = MEMBERSHIP_ATTRIBUTES;
    out->MembershipCount = 1;
    return 0;
}

/* any relative id of a domain, as windows does not look it up; the server has no domain to add it to. */
long WINAPI samr_SamrRidToSid_s(SAMPR_HANDLE ObjectHandle, unsigned long Rid, RPC_SID **Sid)
{
    SAM_OBJECT *authorized = object_of(ObjectHandle);
    if (!authorized)
        return (long)STATUS_INVALID_HANDLE_;
    if ((authorized->Access & 0x200) != 0x200)
        return (long)STATUS_ACCESS_DENIED_;

    *Sid = nullptr;
    SAM_OBJECT *o = object_of(ObjectHandle);
    if (!o)
        return (long)STATUS_INVALID_HANDLE_;
    if (o->Kind == SAM_SERVER)
        return (long)STATUS_INVALID_PARAMETER_;
    BYTE account[68], sid[68];
    if (!o->Builtin && !account_domain(account, nullptr, nullptr))
        return (long)STATUS_NO_SUCH_DOMAIN_;
    domain_sid(o->Builtin, account, Rid, sid);
    RPC_SID *out = MIDL_user_allocate(sid_size(sid));
    if (!out)
        return (long)STATUS_NO_MEMORY_;
    memcpy(out, sid, sid_size(sid));
    *Sid = out;
    return 0;
}

/* ------------------------------------------------------------------ names, enumeration and the aliases programs make */

static BOOL copy_name(RPC_UNICODE_STRING *out, const WCHAR *text);
LONG WINAPI RegRenameKey(HKEY key, LPCWSTR subkey, LPCWSTR name);

/* the characters netapi32 refuses in the name of a group too. */
static BOOL valid_alias_name(const WCHAR *name)
{
    size_t n = wcslen(name);
    if (!n || n > 256)
        return FALSE;
    for (const WCHAR *c = name; *c; c++)
        if (*c < 32 || wcschr(L"\"/\\[]:|<>+=;,?*@", *c))
            return FALSE;
    return TRUE;
}

/* a group a program made in the account domain, by name: its relative id, and its key's name as stored. */
static BOOL made_alias_named(const WCHAR *wanted, DWORD *rid, WCHAR stored[257])
{
    HKEY root;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, ALIAS_KEY, 0, KEY_READ, &root))
        return FALSE;
    BOOL found = FALSE;
    WCHAR name[257];
    for (DWORD i = 0; !found; i++) {
        DWORD chars = RTL_NUMBER_OF(name), value = 0, size = sizeof(value);
        if (RegEnumKeyExW(root, i, name, &chars, nullptr, nullptr, nullptr, nullptr))
            break;
        if (!_wcsicmp(name, wanted) && !RegGetValueW(root, name, L"Rid", RRF_RT_REG_DWORD, nullptr, &value, &size)) {
            found = TRUE;
            *rid = value;
            if (stored)
                wcscpy(stored, name);
        }
    }
    RegCloseKey(root);
    return found;
}

/* what a name is in a domain: an alias of BUILTIN, or in the machine's domain its user, None or a group made. */
static BOOL lookup_name(BOOL builtin, const WCHAR *name, DWORD *rid, DWORD *use)
{
    if (builtin) {
        for (size_t i = 0; i < RTL_NUMBER_OF(g_builtin); i++)
            if (!_wcsicmp(g_builtin[i].Name, name)) {
                *rid = g_builtin[i].Rid;
                *use = SID_USE_ALIAS;
                return TRUE;
            }
        return FALSE;
    }
    BYTE account[68];
    WCHAR user[64];
    DWORD user_rid;
    if (account_domain(account, &user_rid, user) && !_wcsicmp(user, name)) {
        *rid = user_rid;
        *use = SID_USE_USER;
        return TRUE;
    }
    if (!_wcsicmp(name, L"None")) {
        *rid = DOMAIN_USERS_RID;
        *use = SID_USE_GROUP;
        return TRUE;
    }
    if (made_alias_named(name, rid, nullptr)) {
        *use = SID_USE_ALIAS;
        return TRUE;
    }
    return FALSE;
}

/* the name of a relative id of a domain, with its kind. */
static BOOL lookup_rid(BOOL builtin, DWORD rid, WCHAR name[257], DWORD *use)
{
    if (builtin) {
        const WCHAR *found = builtin_name(rid);
        if (!found)
            return FALSE;
        wcscpy(name, found);
        *use = SID_USE_ALIAS;
        return TRUE;
    }
    BYTE account[68];
    WCHAR user[64];
    DWORD user_rid;
    if (account_domain(account, &user_rid, user) && rid == user_rid) {
        wcscpy(name, user);
        *use = SID_USE_USER;
        return TRUE;
    }
    if (rid == DOMAIN_USERS_RID) {
        wcscpy(name, L"None");
        *use = SID_USE_GROUP;
        return TRUE;
    }
    if (made_alias(rid, name)) {
        *use = SID_USE_ALIAS;
        return TRUE;
    }
    return FALSE;
}

static WCHAR *string_of(const RPC_UNICODE_STRING *in)
{
    if (!in || (in->Length & 1) || in->Length > in->MaximumLength || (in->Length && !in->Buffer))
        return nullptr;
    size_t n = in && in->Buffer ? in->Length / sizeof(WCHAR) : 0;
    WCHAR *text = SvcAllocZero((n + 1) * sizeof(WCHAR));
    if (text && n)
        memcpy(text, in->Buffer, n * sizeof(WCHAR));
    return text;
}

static BOOL copy_name(RPC_UNICODE_STRING *out, const WCHAR *text)
{
    size_t n = text ? wcslen(text) : 0;
    out->Length = out->MaximumLength = (unsigned short)(n * sizeof(WCHAR));
    out->Buffer = nullptr;
    if (!n)
        return TRUE;
    out->Buffer = MIDL_user_allocate(n * sizeof(WCHAR));
    if (!out->Buffer)
        return FALSE;
    memcpy(out->Buffer, text, n * sizeof(WCHAR));
    return TRUE;
}

long WINAPI samr_SamrLookupDomainInSamServer_s(SAMPR_HANDLE ServerHandle, RPC_UNICODE_STRING *Name, RPC_SID **DomainId)
{
    SAM_OBJECT *authorized = object_of(ServerHandle);
    if (!authorized)
        return (long)STATUS_INVALID_HANDLE_;
    if ((authorized->Access & 0x20) != 0x20)
        return (long)STATUS_ACCESS_DENIED_;

    *DomainId = nullptr;
    SAM_OBJECT *server = object_of(ServerHandle);
    if (!server)
        return (long)STATUS_INVALID_HANDLE_;
    if (server->Kind != SAM_SERVER)
        return (long)STATUS_OBJECT_TYPE_MISMATCH_;
    WCHAR *name = string_of(Name);
    if (!name)
        return (long)STATUS_NO_MEMORY_;
    WCHAR computer[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD chars = RTL_NUMBER_OF(computer);
    BYTE account[68];
    const BYTE *found = nullptr;
    if (!_wcsicmp(name, L"Builtin"))
        found = g_builtin_sid;
    else if (GetComputerNameW(computer, &chars) && !_wcsicmp(name, computer) && account_domain(account, nullptr, nullptr))
        found = account;
    SvcFree(name);
    if (!found)
        return (long)STATUS_NO_SUCH_DOMAIN_;
    RPC_SID *out = MIDL_user_allocate(sid_size(found));
    if (!out)
        return (long)STATUS_NO_MEMORY_;
    memcpy(out, found, sid_size(found));
    *DomainId = out;
    return 0;
}

typedef struct ENUM_ENTRY {
    DWORD Rid;
    WCHAR Name[257];
} ENUM_ENTRY;

static long give_enumeration(const ENUM_ENTRY *entries, DWORD count, unsigned long *context,
                             SAMPR_ENUMERATION_BUFFER **buffer, unsigned long *returned)
{
    DWORD start = *context < count ? *context : count;
    SAMPR_ENUMERATION_BUFFER *out = MIDL_user_allocate(sizeof(*out));
    if (!out)
        return (long)STATUS_NO_MEMORY_;
    memset(out, 0, sizeof(*out));
    *buffer = out;
    DWORD n = count - start;
    if (n) {
        out->Buffer = MIDL_user_allocate(n * sizeof(*out->Buffer));
        if (!out->Buffer)
            return (long)STATUS_NO_MEMORY_;
        memset(out->Buffer, 0, n * sizeof(*out->Buffer));
        for (DWORD i = 0; i < n; i++) {
            out->Buffer[i].RelativeId = entries[start + i].Rid;
            if (!copy_name(&out->Buffer[i].Name, entries[start + i].Name))
                return (long)STATUS_NO_MEMORY_;
            out->EntriesRead++;
        }
    }
    *returned = n;
    *context = count;
    return 0;
}

/* the machine's domain under the computer's name, then BUILTIN, all in one answer. */
long WINAPI samr_SamrEnumerateDomainsInSamServer_s(SAMPR_HANDLE ServerHandle, unsigned long *EnumerationContext,
                                                   SAMPR_ENUMERATION_BUFFER **Buffer,
                                                   unsigned long PreferedMaximumLength, unsigned long *CountReturned)
{
    SAM_OBJECT *authorized = object_of(ServerHandle);
    if (!authorized)
        return (long)STATUS_INVALID_HANDLE_;
    if ((authorized->Access & 0x10) != 0x10)
        return (long)STATUS_ACCESS_DENIED_;

    *Buffer = nullptr;
    *CountReturned = 0;
    SAM_OBJECT *server = object_of(ServerHandle);
    if (!server)
        return (long)STATUS_INVALID_HANDLE_;
    if (server->Kind != SAM_SERVER)
        return (long)STATUS_OBJECT_TYPE_MISMATCH_;
    ENUM_ENTRY entries[2] = {};
    DWORD chars = RTL_NUMBER_OF(entries[0].Name);
    GetComputerNameW(entries[0].Name, &chars);
    wcscpy(entries[1].Name, L"Builtin");
    return give_enumeration(entries, 2, EnumerationContext, Buffer, CountReturned);
}

/* the aliases of a domain in the order of their relative ids. */
long WINAPI samr_SamrEnumerateAliasesInDomain_s(SAMPR_HANDLE DomainHandle, unsigned long *EnumerationContext,
                                                SAMPR_ENUMERATION_BUFFER **Buffer, unsigned long PreferedMaximumLength,
                                                unsigned long *CountReturned)
{
    SAM_OBJECT *authorized = object_of(DomainHandle);
    if (!authorized)
        return (long)STATUS_INVALID_HANDLE_;
    if ((authorized->Access & 0x100) != 0x100)
        return (long)STATUS_ACCESS_DENIED_;

    *Buffer = nullptr;
    *CountReturned = 0;
    long status;
    SAM_OBJECT *domain = domain_of(DomainHandle, &status);
    if (!domain)
        return status;
    DWORD capacity = RTL_NUMBER_OF(g_builtin), count = 0;
    HKEY root = nullptr;
    if (!domain->Builtin && !RegOpenKeyExW(HKEY_LOCAL_MACHINE, ALIAS_KEY, 0, KEY_READ, &root)) {
        if (RegQueryInfoKeyW(root, nullptr, nullptr, nullptr, &capacity, nullptr, nullptr, nullptr,
                             nullptr, nullptr, nullptr, nullptr) || capacity > 0x10000) {
            RegCloseKey(root);
            return (long)STATUS_INVALID_PARAMETER_;
        }
    }
    ENUM_ENTRY *entries = SvcAllocZero(capacity * sizeof(*entries));
    if (!entries) {
        if (root) RegCloseKey(root);
        return (long)STATUS_NO_MEMORY_;
    }
    if (domain->Builtin) {
        for (size_t i = 0; i < RTL_NUMBER_OF(g_builtin); i++) {
            entries[count].Rid = g_builtin[i].Rid;
            wcscpy(entries[count++].Name, g_builtin[i].Name);
        }
    } else {
        if (root) {
            for (DWORD i = 0; count < capacity; i++) {
                DWORD chars = RTL_NUMBER_OF(entries[count].Name), rid = 0, size = sizeof(rid);
                if (RegEnumKeyExW(root, i, entries[count].Name, &chars, nullptr, nullptr, nullptr, nullptr))
                    break;
                if (!RegGetValueW(root, entries[count].Name, L"Rid", RRF_RT_REG_DWORD, nullptr, &rid, &size)) {
                    entries[count].Rid = rid;
                    count++;
                }
            }
            RegCloseKey(root);
        }
        for (DWORD i = 1; i < count; i++)
            for (DWORD j = i; j && entries[j - 1].Rid > entries[j].Rid; j--) {
                ENUM_ENTRY t = entries[j];
                entries[j] = entries[j - 1];
                entries[j - 1] = t;
            }
    }
    status = give_enumeration(entries, count, EnumerationContext, Buffer, CountReturned);
    SvcFree(entries);
    return status;
}

/* the names a domain knows give their relative ids and kinds, the others 0 and unknown. */
long WINAPI samr_SamrLookupNamesInDomain_s(SAMPR_HANDLE DomainHandle, unsigned long Count, RPC_UNICODE_STRING *Names,
                                           SAMPR_ULONG_ARRAY *RelativeIds, SAMPR_ULONG_ARRAY *Use)
{
    SAM_OBJECT *authorized = object_of(DomainHandle);
    if (!authorized)
        return (long)STATUS_INVALID_HANDLE_;
    if ((authorized->Access & 0x200) != 0x200)
        return (long)STATUS_ACCESS_DENIED_;

    RelativeIds->Count = Use->Count = 0;
    RelativeIds->Element = Use->Element = nullptr;
    long status;
    SAM_OBJECT *domain = domain_of(DomainHandle, &status);
    if (!domain)
        return status;
    if (Count > 1000)
        return (long)STATUS_INVALID_PARAMETER_;
    if (!Count)
        return 0;
    RelativeIds->Element = MIDL_user_allocate(Count * sizeof(DWORD));
    Use->Element = MIDL_user_allocate(Count * sizeof(DWORD));
    if (!RelativeIds->Element || !Use->Element)
        return (long)STATUS_NO_MEMORY_;
    RelativeIds->Count = Use->Count = Count;
    DWORD mapped = 0;
    for (DWORD i = 0; i < Count; i++) {
        WCHAR *name = string_of(&Names[i]);
        DWORD rid = 0, use = SID_USE_UNKNOWN;
        if (name && *name && lookup_name(domain->Builtin, name, &rid, &use))
            mapped++;
        else
            rid = 0, use = SID_USE_UNKNOWN;
        SvcFree(name);
        RelativeIds->Element[i] = rid;
        Use->Element[i] = use;
    }
    return mapped == Count ? 0 : mapped ? (long)STATUS_SOME_NOT_MAPPED_ : (long)STATUS_NONE_MAPPED_;
}

long WINAPI samr_SamrLookupIdsInDomain_s(SAMPR_HANDLE DomainHandle, unsigned long Count, unsigned long *RelativeIds,
                                         SAMPR_RETURNED_USTRING_ARRAY *Names, SAMPR_ULONG_ARRAY *Use)
{
    SAM_OBJECT *authorized = object_of(DomainHandle);
    if (!authorized)
        return (long)STATUS_INVALID_HANDLE_;
    if ((authorized->Access & 0x200) != 0x200)
        return (long)STATUS_ACCESS_DENIED_;

    Names->Count = Use->Count = 0;
    Names->Element = nullptr;
    Use->Element = nullptr;
    long status;
    SAM_OBJECT *domain = domain_of(DomainHandle, &status);
    if (!domain)
        return status;
    if (Count > 1000)
        return (long)STATUS_INVALID_PARAMETER_;
    if (!Count)
        return 0;
    Names->Element = MIDL_user_allocate(Count * sizeof(*Names->Element));
    Use->Element = MIDL_user_allocate(Count * sizeof(DWORD));
    if (!Names->Element || !Use->Element)
        return (long)STATUS_NO_MEMORY_;
    memset(Names->Element, 0, Count * sizeof(*Names->Element));
    Names->Count = Use->Count = Count;
    DWORD mapped = 0;
    for (DWORD i = 0; i < Count; i++) {
        WCHAR name[257];
        DWORD use = SID_USE_UNKNOWN;
        if (lookup_rid(domain->Builtin, RelativeIds[i], name, &use)) {
            if (!copy_name(&Names->Element[i], name))
                return (long)STATUS_NO_MEMORY_;
            mapped++;
        }
        Use->Element[i] = use;
    }
    return mapped == Count ? 0 : mapped ? (long)STATUS_SOME_NOT_MAPPED_ : (long)STATUS_NONE_MAPPED_;
}

/* the key of an alias: a stock one of BUILTIN by its name, made when first written, or one a program made. */
static LONG alias_key(const SAM_OBJECT *alias, BOOL create, REGSAM access, HKEY *key, WCHAR name[257])
{
    if (alias->Builtin) {
        wcscpy(name, builtin_name(alias->Rid));
    } else if (!made_alias(alias->Rid, name)) {
        return ERROR_FILE_NOT_FOUND;
    }
    WCHAR path[400];
    _snwprintf(path, RTL_NUMBER_OF(path), ALIAS_KEY L"\\%ls", name);
    path[RTL_NUMBER_OF(path) - 1] = 0;
    if (create)
        return RegCreateKeyExW(HKEY_LOCAL_MACHINE, path, 0, nullptr, 0, access, nullptr, key, nullptr);
    return RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, access, key);
}

static SAM_OBJECT *alias_of(SAMPR_HANDLE handle, long *status)
{
    SAM_OBJECT *o = object_of(handle);
    *status = !o ? (long)STATUS_INVALID_HANDLE_ : o->Kind != SAM_ALIAS ? (long)STATUS_OBJECT_TYPE_MISMATCH_ : 0;
    return *status ? nullptr : o;
}

/* the comment of an alias: what its key keeps, else the one of windows for a stock alias. */
static WCHAR *alias_comment(const SAM_OBJECT *alias)
{
    HKEY key;
    WCHAR name[257];
    WCHAR *text = nullptr;
    if (!alias_key(alias, FALSE, KEY_READ, &key, name)) {
        DWORD size = 0;
        if (!RegGetValueW(key, nullptr, L"Comment", RRF_RT_REG_SZ, nullptr, nullptr, &size) && size) {
            text = SvcAllocZero(size + sizeof(WCHAR));
            if (text && RegGetValueW(key, nullptr, L"Comment", RRF_RT_REG_SZ, nullptr, text, &size)) {
                SvcFree(text);
                text = nullptr;
            }
        }
        RegCloseKey(key);
    }
    if (!text && alias->Builtin) {
        for (size_t i = 0; i < RTL_NUMBER_OF(g_builtin); i++)
            if (g_builtin[i].Rid == alias->Rid) {
                size_t n = wcslen(g_builtin[i].Comment);
                text = SvcAllocZero((n + 1) * sizeof(WCHAR));
                if (text)
                    memcpy(text, g_builtin[i].Comment, n * sizeof(WCHAR));
            }
    }
    return text;
}

long WINAPI samr_SamrQueryInformationAlias_s(SAMPR_HANDLE AliasHandle, ALIAS_INFORMATION_CLASS AliasInformationClass,
                                             SAMPR_ALIAS_INFO_BUFFER **Buffer)
{
    if (!Buffer)
        return (long)STATUS_INVALID_PARAMETER_;
    *Buffer = nullptr;
    SAM_OBJECT *authorized = object_of(AliasHandle);
    if (!authorized)
        return (long)STATUS_INVALID_HANDLE_;
    if ((authorized->Access & 0x8) != 0x8)
        return (long)STATUS_ACCESS_DENIED_;

    long status;
    SAM_OBJECT *alias = alias_of(AliasHandle, &status);
    if (!alias)
        return status;
    if (AliasInformationClass < AliasGeneralInformation || AliasInformationClass > AliasAdminCommentInformation)
        return (long)STATUS_INVALID_INFO_CLASS_;
    WCHAR name[257];
    if (alias->Builtin)
        wcscpy(name, builtin_name(alias->Rid));
    else if (!made_alias(alias->Rid, name))
        return (long)STATUS_NO_SUCH_ALIAS_;
    SAMPR_ALIAS_INFO_BUFFER *info = MIDL_user_allocate(sizeof(*info));
    if (!info)
        return (long)STATUS_NO_MEMORY_;
    memset(info, 0, sizeof(*info));
    *Buffer = info;
    WCHAR *comment = alias_comment(alias);
    BOOL ok = TRUE;
    switch (AliasInformationClass) {
    case AliasGeneralInformation: {
        SID_LIST list = {};
        alias_members(alias->Builtin, alias->Rid, &list);
        info->General.MemberCount = list.Count;
        SvcFree(list.Sids);
        ok = copy_name(&info->General.Name, name) && copy_name(&info->General.AdminComment, comment);
        break;
    }
    case AliasNameInformation:
        ok = copy_name(&info->Name.Name, name);
        break;
    default:
        ok = copy_name(&info->AdminComment.AdminComment, comment);
        break;
    }
    SvcFree(comment);
    return ok ? 0 : (long)STATUS_NO_MEMORY_;
}

/* the comment of any alias may change, and the name of one a program made. */
long WINAPI samr_SamrSetInformationAlias_s(SAMPR_HANDLE AliasHandle, ALIAS_INFORMATION_CLASS AliasInformationClass,
                                           SAMPR_ALIAS_INFO_BUFFER *Buffer)
{
    if (!Buffer)
        return (long)STATUS_INVALID_PARAMETER_;
    SAM_OBJECT *authorized = object_of(AliasHandle);
    if (!authorized)
        return (long)STATUS_INVALID_HANDLE_;
    if ((authorized->Access & 0x10) != 0x10)
        return (long)STATUS_ACCESS_DENIED_;

    long status;
    SAM_OBJECT *alias = alias_of(AliasHandle, &status);
    if (!alias)
        return status;
    if (AliasInformationClass != AliasAdminCommentInformation && AliasInformationClass != AliasNameInformation)
        return (long)STATUS_INVALID_INFO_CLASS_;
    HKEY key;
    WCHAR name[257];
    if (alias_key(alias, alias->Builtin, KEY_ALL_ACCESS, &key, name))
        return (long)STATUS_NO_SUCH_ALIAS_;
    WCHAR *text = string_of(AliasInformationClass == AliasNameInformation ? &Buffer->Name.Name
                                                                           : &Buffer->AdminComment.AdminComment);
    LONG error = text ? ERROR_SUCCESS : ERROR_NOT_ENOUGH_MEMORY;
    if (!error && AliasInformationClass == AliasAdminCommentInformation) {
        error = RegSetValueExW(key, L"Comment", 0, REG_SZ, (const BYTE *)text, (DWORD)((wcslen(text) + 1) * sizeof(WCHAR)));
    } else if (!error) {
        DWORD rid, use;
        if (alias->Builtin)
            status = (long)STATUS_SPECIAL_ACCOUNT_;
        else if (!valid_alias_name(text))
            status = (long)STATUS_INVALID_PARAMETER_;
        else if (_wcsicmp(text, name) && lookup_name(FALSE, text, &rid, &use))
            status = (long)STATUS_ALIAS_EXISTS_;
        else
            error = RegRenameKey(key, nullptr, text);
    }
    RegCloseKey(key);
    SvcFree(text);
    if (status)
        return status;
    return error == ERROR_NOT_ENOUGH_MEMORY ? (long)STATUS_NO_MEMORY_ : error ? (long)STATUS_ACCESS_DENIED_ : 0;
}

/* a new group of the machine's domain, with the next relative id netapi32 also draws from. */
long WINAPI samr_SamrCreateAliasInDomain_s(SAMPR_HANDLE DomainHandle, RPC_UNICODE_STRING *AccountName,
                                           unsigned long DesiredAccess, SAMPR_HANDLE *AliasHandle,
                                           unsigned long *RelativeId)
{
    if (!AliasHandle || !RelativeId)
        return (long)STATUS_INVALID_PARAMETER_;
    *AliasHandle = nullptr;
    *RelativeId = 0;
    SAM_OBJECT *authorized = object_of(DomainHandle);
    if (!authorized)
        return (long)STATUS_INVALID_HANDLE_;
    if ((authorized->Access & 0x40) != 0x40)
        return (long)STATUS_ACCESS_DENIED_;

    long status;
    SAM_OBJECT *domain = domain_of(DomainHandle, &status);
    if (!domain)
        return status;
    if (domain->Builtin)
        return (long)STATUS_ACCESS_DENIED_;
    WCHAR *name = string_of(AccountName);
    if (!name)
        return (long)STATUS_NO_MEMORY_;
    DWORD rid = 0, use = 0;
    if (!valid_alias_name(name))
        status = (long)STATUS_INVALID_PARAMETER_;
    else if (lookup_name(FALSE, name, &rid, &use) || lookup_name(TRUE, name, &rid, &use))
        status = use == SID_USE_USER ? (long)STATUS_USER_EXISTS_
                 : use == SID_USE_GROUP ? (long)STATUS_GROUP_EXISTS_ : (long)STATUS_ALIAS_EXISTS_;
    HKEY root = nullptr, key = nullptr;
    if (!status && RegCreateKeyExW(HKEY_LOCAL_MACHINE, ALIAS_KEY, 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &root, nullptr))
        status = (long)STATUS_ACCESS_DENIED_;
    if (!status) {
        DWORD size = sizeof(rid), type;
        if (RegQueryValueExW(root, L"NextRid", nullptr, &type, (BYTE *)&rid, &size) || type != REG_DWORD)
            rid = FIRST_ALIAS_RID;
        if (rid < FIRST_ALIAS_RID || rid == 0xFFFFFFFFu)
            status = (long)STATUS_INVALID_PARAMETER_;
        DWORD next = rid + 1, disposition = 0;
        if (!status && RegCreateKeyExW(root, name, 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &key, &disposition)) {
            status = (long)STATUS_ACCESS_DENIED_;
        } else if (!status && disposition != 1) {
            RegCloseKey(key);
            status = (long)STATUS_ALIAS_EXISTS_;
        } else if (!status) {
            static const WCHAR empty[2] = {0, 0};
            if (RegSetValueExW(key, L"Rid", 0, REG_DWORD, (const BYTE *)&rid, sizeof(rid)) ||
                RegSetValueExW(key, L"Comment", 0, REG_SZ, (const BYTE *)empty, sizeof(WCHAR)) ||
                RegSetValueExW(key, L"Members", 0, REG_MULTI_SZ, (const BYTE *)empty, sizeof(empty)) ||
                RegSetValueExW(root, L"NextRid", 0, REG_DWORD, (const BYTE *)&next, sizeof(next)))
                status = (long)STATUS_ACCESS_DENIED_;
            RegCloseKey(key);
            if (!status)
                status = new_object(SAM_ALIAS, FALSE, rid, DesiredAccess, AliasHandle);
            if (status)
                RegDeleteTreeW(root, name);
        }
    }
    if (root)
        RegCloseKey(root);
    SvcFree(name);
    if (status)
        return status;
    *RelativeId = rid;
    return 0;
}

long WINAPI samr_SamrDeleteAlias_s(SAMPR_HANDLE *AliasHandle)
{
    SAM_OBJECT *authorized = object_of(*AliasHandle);
    if (!authorized)
        return (long)STATUS_INVALID_HANDLE_;
    if ((authorized->Access & 0x10000) != 0x10000)
        return (long)STATUS_ACCESS_DENIED_;

    long status;
    SAM_OBJECT *alias = alias_of(*AliasHandle, &status);
    if (!alias)
        return status;
    if (alias->Builtin)
        return (long)STATUS_SPECIAL_ACCOUNT_;
    WCHAR name[257], path[400];
    if (!made_alias(alias->Rid, name))
        return (long)STATUS_NO_SUCH_ALIAS_;
    _snwprintf(path, RTL_NUMBER_OF(path), ALIAS_KEY L"\\%ls", name);
    path[RTL_NUMBER_OF(path) - 1] = 0;
    if (RegDeleteTreeW(HKEY_LOCAL_MACHINE, path))
        return (long)STATUS_ACCESS_DENIED_;
    free_object(alias);
    *AliasHandle = nullptr;
    return 0;
}

/*
 * a member in or out of an alias's Members, as netapi32 writes it. Administrators and Users keep the members the
 * machine gives them, as netapi32 refuses to change them: the groups of a logon are those it was made with.
 */
static long change_member(SAMPR_HANDLE handle, RPC_SID *member, BOOL add)
{
    long status;
    SAM_OBJECT *alias = alias_of(handle, &status);
    if (!alias)
        return status;
    DWORD needed = add ? 1 : 2;
    if ((alias->Access & needed) != needed)
        return (long)STATUS_ACCESS_DENIED_;
    const BYTE *sid = (const BYTE *)member;
    if (!sid || sid[0] != 1 || sid[1] > 15)
        return (long)STATUS_INVALID_PARAMETER_;
    if (alias->Builtin && (alias->Rid == 544 || alias->Rid == 545))
        return (long)STATUS_ACCESS_DENIED_;
    SID_LIST list = {};
    if (!alias_members(alias->Builtin, alias->Rid, &list))
        return (long)STATUS_NO_SUCH_ALIAS_;
    DWORD at = list.Count;
    for (DWORD i = 0; i < list.Count; i++)
        if (same_sid(list.Sids[i], sid))
            at = i;
    if (add && at < list.Count)
        status = (long)STATUS_MEMBER_IN_ALIAS_;
    else if (!add && at == list.Count)
        status = (long)STATUS_MEMBER_NOT_IN_ALIAS_;
    else if (add && !list_add(&list, sid))
        status = (long)STATUS_NO_MEMORY_;
    else if (!add) {
        DWORD remaining = --list.Count - at;
        if (remaining)
            memmove(list.Sids[at], list.Sids[at + 1], remaining * sizeof(*list.Sids));
    }
    if (!status) {
        size_t chars = 1;
        WCHAR *text = SvcAllocZero((list.Count * 200 + 2) * sizeof(WCHAR));
        if (!text)
            status = (long)STATUS_NO_MEMORY_;
        for (DWORD i = 0; text && i < list.Count; i++) {
            WCHAR *one;
            if (ConvertSidToStringSidW(list.Sids[i], &one)) {
                wcscpy(text + chars - 1, one);
                chars += wcslen(one) + 1;
                LocalFree(one);
            } else
                status = (long)STATUS_INVALID_PARAMETER_;
        }
        HKEY key;
        WCHAR name[257];
        if (text && !status && alias_key(alias, TRUE, KEY_ALL_ACCESS, &key, name)) {
            status = (long)STATUS_ACCESS_DENIED_;
        } else if (text && !status) {
            DWORD size = (DWORD)((list.Count ? chars : 2) * sizeof(WCHAR));
            if (RegSetValueExW(key, L"Members", 0, REG_MULTI_SZ, (const BYTE *)text, size))
                status = (long)STATUS_ACCESS_DENIED_;
            RegCloseKey(key);
        }
        SvcFree(text);
    }
    SvcFree(list.Sids);
    return status;
}

long WINAPI samr_SamrAddMemberToAlias_s(SAMPR_HANDLE AliasHandle, RPC_SID *MemberId)
{
    return change_member(AliasHandle, MemberId, TRUE);
}

long WINAPI samr_SamrRemoveMemberFromAlias_s(SAMPR_HANDLE AliasHandle, RPC_SID *MemberId)
{
    return change_member(AliasHandle, MemberId, FALSE);
}

#define PLACE(n)                                                                                                      \
    long WINAPI samr_SamrPlace##n##_s(SAMPR_HANDLE h)                                                                 \
    {                                                                                                                  \
        return (long)STATUS_NOT_IMPLEMENTED_;                                                                          \
    }
PLACE(2) PLACE(3) PLACE(4) PLACE(8) PLACE(9) PLACE(10) PLACE(11) PLACE(12) PLACE(13) PLACE(20) PLACE(21) PLACE(22)
PLACE(23) PLACE(24) PLACE(26) PLACE(35) PLACE(37) PLACE(38) PLACE(40) PLACE(41) PLACE(42) PLACE(43) PLACE(44)
PLACE(45) PLACE(46) PLACE(47) PLACE(48) PLACE(49) PLACE(50) PLACE(51) PLACE(52) PLACE(53) PLACE(54) PLACE(55)
PLACE(56) PLACE(58) PLACE(59) PLACE(60) PLACE(61) PLACE(63)

static RPC_STATUS RPC_ENTRY allow_local(RPC_IF_HANDLE interface, void *context)
{
    return SecurityRpcAuthorize(interface, context);
}

/* Serializes shared account mutations and always restores the RPC identity, including NDR exceptions. */
static BOOL sam_dispatch(PRPC_MESSAGE message)
{
    if (RpcImpersonateClient(nullptr) != RPC_S_OK)
        RpcRaiseException(RPC_S_ACCESS_DENIED);
    AcquireSRWLockExclusive(&g_sam_dispatch_lock);
    __try {
        NdrServerCall2(message);
    } __finally {
        ReleaseSRWLockExclusive(&g_sam_dispatch_lock);
        RpcRevertToSelf();
    }
    return TRUE;
}

void SamStart(void)
{
    PSECURITY_DESCRIPTOR endpoint_sd = SecurityRpcEndpointSd();
    if (!endpoint_sd)
        return;
    for (DWORD kind = 0; kind < RTL_NUMBER_OF(g_sam_sd); kind++) {
        WCHAR text[256];
        _snwprintf(text, RTL_NUMBER_OF(text),
                   L"O:SYG:SYD:(A;;0x%08lX;;;AU)(A;;0x%08lX;;;BA)(A;;0x%08lX;;;SY)S:(ML;;NW;;;ME)",
                   g_sam_default_access[kind], g_sam_all[kind], g_sam_all[kind]);
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(text, 1, &g_sam_sd[kind], nullptr))
            return;
    }
    samr_hook = sam_dispatch;
    RPC_STATUS status = RpcServerUseProtseqEpW((RPC_WSTR)L"ncalrpc", RPC_C_PROTSEQ_MAX_REQS_DEFAULT,
                                               (RPC_WSTR)L"samss lpc", endpoint_sd);
    if (!status)
        status = I_RpcMimeRegisterLocalInterface(samr_s_ifspec, L"samss lpc", SCM_MAX_MESSAGE, allow_local);
    if (status)
        SvcLog("samr: the rpc server did not start: %u", status);
}
