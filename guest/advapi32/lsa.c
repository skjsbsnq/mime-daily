/*
 * lsa lookups: names to sids and back, their domains, and the policy naming this machine's domain. there is no
 * lsass: the answers are those of LookupAccountSid and LookupAccountName, in the lsa structures. windows has these
 * in sechost.dll, which forwards them to lsass.
 */
#include "advapi32_private.h"

#define LSA_ACCOUNT_SIGNATURE 0x4C534141 /* "LSAA" */

#define LSA_TRUST_SIGNATURE 0x4C534154 /* "LSAT" */

#define LSA_SECRET_MAGIC 0x4C534543u

#define STATUS_OBJECT_NAME_COLLISION ((NTSTATUS)0xC0000035L)

#define STATUS_NO_SUCH_PRIVILEGE ((NTSTATUS)0xC0000060L)

#define STATUS_NO_MORE_ENTRIES ((NTSTATUS)0x8000001AL)

#define LSA_MAX_SYSACCESS 32

#define LSA_MAX_CAPS 16


#define STATUS_NONE_MAPPED_ ((NTSTATUS)0xC0000073L)
#define STATUS_RPC_SERVER_UNAVAILABLE_ ((NTSTATUS)0xC0020017L)

typedef UNICODE_STRING LSA_UNICODE_STRING, *PLSA_UNICODE_STRING;
typedef PVOID LSA_HANDLE, *PLSA_HANDLE;

typedef struct _LSA_OBJECT_ATTRIBUTES {
    ULONG Length;
    HANDLE RootDirectory;
    PLSA_UNICODE_STRING ObjectName;
    ULONG Attributes;
    PVOID SecurityDescriptor;
    PVOID SecurityQualityOfService;
} LSA_OBJECT_ATTRIBUTES, *PLSA_OBJECT_ATTRIBUTES;

typedef struct _LSA_TRUST_INFORMATION {
    LSA_UNICODE_STRING Name;
    PSID Sid;
} LSA_TRUST_INFORMATION;

typedef struct _LSA_REFERENCED_DOMAIN_LIST {
    ULONG Entries;
    LSA_TRUST_INFORMATION *Domains;
} LSA_REFERENCED_DOMAIN_LIST;

typedef struct _LSA_TRANSLATED_SID2 {
    SID_NAME_USE Use;
    PSID Sid;
    LONG DomainIndex;
    ULONG Flags;
} LSA_TRANSLATED_SID2;

typedef struct _LSA_TRANSLATED_NAME {
    SID_NAME_USE Use;
    LSA_UNICODE_STRING Name;
    LONG DomainIndex;
} LSA_TRANSLATED_NAME;

/* the policy information classes answered here. */
#define POLICY_PRIMARY_DOMAIN_INFORMATION 3
#define POLICY_ACCOUNT_DOMAIN_INFORMATION 5
#define POLICY_LSA_SERVER_ROLE_INFORMATION 6
#define POLICY_DNS_DOMAIN_INFORMATION 12
#define POLICY_DNS_DOMAIN_INFORMATION_INT 13

/* policy handle specific rights. */
#define POLICY_VIEW_LOCAL_INFORMATION 0x1
#define POLICY_VIEW_AUDIT_INFORMATION 0x2
#define POLICY_GET_PRIVATE_INFORMATION 0x4
#define POLICY_LOOKUP_NAMES 0x800

typedef struct POLICY_OBJECT {
    ULONG Signature;
    ACCESS_MASK Access;
} POLICY_OBJECT;

#define POLICY_SIGNATURE 0x4C534150 /* "LSAP" */

ADVAPI BOOL WINAPI CheckTokenMembership(HANDLE token, PSID sid, PBOOL member);
ADVAPI BOOL WINAPI GetUserNameW(LPWSTR buffer, LPDWORD size);
ADVAPI BOOL WINAPI LookupPrivilegeDisplayNameW(LPCWSTR system, LPCWSTR name, LPWSTR display, LPDWORD size, LPDWORD language);
ADVAPI BOOL WINAPI LookupAccountNameA(LPCSTR system, LPCSTR account, PSID sid, LPDWORD sid_size, LPSTR domain,
                                      LPDWORD domain_size, PSID_NAME_USE use);
ADVAPI BOOL WINAPI LookupAccountSidA(LPCSTR system, PSID sid, LPSTR name, LPDWORD name_size, LPSTR domain,
                                     LPDWORD domain_size, PSID_NAME_USE use);

/* ------------------------------------------------------------------ handles and memory */

/* lsa results are freed with LsaFreeMemory and come from the process heap. */

typedef struct LSA_SECRET_NODE {
  struct LSA_SECRET_NODE *Next;
  ULONG Magic;
  PWSTR Name;
  PBYTE Current;
  USHORT CurrentLen;
  LARGE_INTEGER CurrentTime;
  PBYTE Old;
  USHORT OldLen;
  LARGE_INTEGER OldTime;
}

LSA_SECRET_NODE;

static LSA_SECRET_NODE *g_lsa_secrets;

typedef struct LSA_TRANSLATED_SID_V1 {
  SID_NAME_USE Use;
  ULONG RelativeId;
  LONG DomainIndex;
}

LSA_TRANSLATED_SID_V1;

typedef struct POLICY_PRIVILEGE_DEF_RAW {
  LSA_UNICODE_STRING Name;
  LUID LocalValue;
}

POLICY_PRIVILEGE_DEF_RAW;

typedef struct LSA_QUOTA_LIMITS_RAW {
  SIZE_T PagedPoolLimit;
  SIZE_T NonPagedPoolLimit;
  SIZE_T MinimumWorkingSetSize;
  SIZE_T MaximumWorkingSetSize;
  SIZE_T PagefileLimit;
  LARGE_INTEGER TimeLimit;
}

LSA_QUOTA_LIMITS_RAW;

typedef struct LSA_ACCOUNT_RECORD {
  struct LSA_ACCOUNT_RECORD *Next;
  BYTE Sid[SECURITY_MAX_SID_SIZE];
  DWORD SidLen;
  ULONG SystemAccess;
  LSA_QUOTA_LIMITS_RAW Quotas;
  ULONG PrivCount;
  LUID_AND_ATTRIBUTES Privs[48];
}

LSA_ACCOUNT_RECORD;

typedef struct LSA_ACCOUNT_HANDLE {
  ULONG Signature;
  ACCESS_MASK Access;
  LSA_ACCOUNT_RECORD *Record;
}

LSA_ACCOUNT_HANDLE;

typedef struct LSA_TRUST_RECORD {
  struct LSA_TRUST_RECORD *Next;
  WCHAR Name[128];
  WCHAR FlatName[64];
  BYTE Sid[SECURITY_MAX_SID_SIZE];
  DWORD SidLen;
  ULONG TrustDirection;
  ULONG TrustType;
  ULONG TrustAttributes;
  ULONG PosixOffset;
}

LSA_TRUST_RECORD;

typedef struct LSA_TRUST_HANDLE {
  ULONG Signature;
  ACCESS_MASK Access;
  LSA_TRUST_RECORD *Record;
}

LSA_TRUST_HANDLE;

typedef struct LSA_TRUST_INFO_EX_RAW {
  LSA_UNICODE_STRING Name;
  LSA_UNICODE_STRING FlatName;
  PSID Sid;
  ULONG TrustDirection;
  ULONG TrustType;
  ULONG TrustAttributes;
}

LSA_TRUST_INFO_EX_RAW;

typedef struct LSA_KERB_TICKET_INFO_RAW {
  ULONG AuthenticationOptions;
  LARGE_INTEGER MaxServiceTicketAge;
  LARGE_INTEGER MaxTicketAge;
  LARGE_INTEGER MaxRenewAge;
  LARGE_INTEGER MaxClockSkew;
  LARGE_INTEGER Reserved;
}

LSA_KERB_TICKET_INFO_RAW;

typedef struct LSA_SYSACCESS_ENTRY {
  BYTE Sid[SECURITY_MAX_SID_SIZE];
  DWORD SidLen;
  ULONG Access;
  BOOL Active;
}

LSA_SYSACCESS_ENTRY;

static SRWLOCK g_lsa_state_lock = SRWLOCK_INIT;
static SRWLOCK g_lsa_secret_lock = SRWLOCK_INIT;
static LSA_KERB_TICKET_INFO_RAW g_lsa_kerb_info = {0, {{0, 10}}, {{0, 10}}, {{0, 168}}, {{0, 5}}, {{0, 0}}};

static LSA_ACCOUNT_RECORD *g_lsa_accounts = nullptr;

static LSA_TRUST_RECORD *g_lsa_trusts = nullptr;

static BOOLEAN g_lsa_arso_enabled = FALSE;

static LSA_SYSACCESS_ENTRY g_lsa_sysaccess[LSA_MAX_SYSACCESS];

typedef struct LSA_CAP_STORAGE {
  BYTE Sid[SECURITY_MAX_SID_SIZE];
  DWORD SidLen;
  BOOL Active;
}

LSA_CAP_STORAGE;

static LSA_CAP_STORAGE g_lsa_caps[LSA_MAX_CAPS];

typedef struct LSA_SYSACCESS_IN_RAW {
  PSID Sid;
  ULONG Access;
}

LSA_SYSACCESS_IN_RAW;

static PWSTR dup_lsa_name(const LSA_UNICODE_STRING *u);

static LSA_SECRET_NODE *find_secret_by_name_locked(PCWSTR name);

static LSA_SECRET_NODE *find_secret_by_handle_locked(LSA_HANDLE h);

static PLSA_UNICODE_STRING dup_secret_bytes(const BYTE *data, USHORT len);

static LARGE_INTEGER lsa_now_time(void);

static PUNICODE_STRING alloc_lsa_ustr(PCWSTR text);

ADVAPI NTSTATUS WINAPI LsaGetUserName( PUNICODE_STRING *user_name, PUNICODE_STRING *domain_name);

static LSA_ACCOUNT_HANDLE *account_of(LSA_HANDLE h);

static LSA_TRUST_HANDLE *trust_of(LSA_HANDLE h);

static BOOL lsa_valid_any_handle(LSA_HANDLE h);

static LSA_ACCOUNT_RECORD *find_account_locked(PSID sid);

static LSA_TRUST_RECORD *find_trust_by_sid_locked(PSID sid);

static LSA_TRUST_RECORD *find_trust_by_name_locked(PLSA_UNICODE_STRING name);

ADVAPI NTSTATUS WINAPI LsaOpenPolicySce( PLSA_UNICODE_STRING system, PLSA_OBJECT_ATTRIBUTES attributes, ACCESS_MASK access, PLSA_HANDLE handle);

ADVAPI NTSTATUS WINAPI LsaLookupNames( LSA_HANDLE handle, ULONG count, PLSA_UNICODE_STRING names, LSA_REFERENCED_DOMAIN_LIST **domains, LSA_TRANSLATED_SID_V1 **sids);

ADVAPI NTSTATUS WINAPI LsaLookupPrivilegeValue( LSA_HANDLE handle, PLSA_UNICODE_STRING name, PLUID luid);

ADVAPI NTSTATUS WINAPI LsaLookupPrivilegeName( LSA_HANDLE handle, PLUID luid, PLSA_UNICODE_STRING *name);

ADVAPI NTSTATUS WINAPI LsaLookupPrivilegeDisplayName( LSA_HANDLE handle, PLSA_UNICODE_STRING name, PLSA_UNICODE_STRING *display_name, PSHORT language);

ADVAPI NTSTATUS WINAPI LsaEnumeratePrivileges( LSA_HANDLE handle, PULONG enum_ctx, PVOID *buffer, ULONG max_len, PULONG count);

ADVAPI NTSTATUS WINAPI LsaManageSidNameMapping( ULONG operation, PVOID input, PVOID *output);

ADVAPI NTSTATUS WINAPI LsaCreateAccount( LSA_HANDLE policy, PSID sid, ACCESS_MASK access, PLSA_HANDLE acct_handle);

ADVAPI NTSTATUS WINAPI LsaOpenAccount( LSA_HANDLE policy, PSID sid, ACCESS_MASK access, PLSA_HANDLE acct_handle);

ADVAPI NTSTATUS WINAPI LsaEnumerateAccounts( LSA_HANDLE policy, PULONG enum_ctx, PVOID *buffer, ULONG max_len, PULONG count);

ADVAPI NTSTATUS WINAPI LsaAddPrivilegesToAccount( LSA_HANDLE acct_handle, PPRIVILEGE_SET privs);

ADVAPI NTSTATUS WINAPI LsaRemovePrivilegesFromAccount( LSA_HANDLE acct_handle, BOOLEAN all_privs, PPRIVILEGE_SET privs);

ADVAPI NTSTATUS WINAPI LsaEnumeratePrivilegesOfAccount( LSA_HANDLE acct_handle, PPRIVILEGE_SET *privs);

ADVAPI NTSTATUS WINAPI LsaGetSystemAccessAccount( LSA_HANDLE acct_handle, PULONG access);

ADVAPI NTSTATUS WINAPI LsaSetSystemAccessAccount( LSA_HANDLE acct_handle, ULONG access);

ADVAPI NTSTATUS WINAPI LsaGetQuotasForAccount( LSA_HANDLE acct_handle, LSA_QUOTA_LIMITS_RAW *quotas);

ADVAPI NTSTATUS WINAPI LsaSetQuotasForAccount( LSA_HANDLE acct_handle, const LSA_QUOTA_LIMITS_RAW *quotas);

static void copy_lsa_ustr_to_buf( const LSA_UNICODE_STRING *src, WCHAR *dst, SIZE_T cap);

ADVAPI NTSTATUS WINAPI LsaCreateTrustedDomain( LSA_HANDLE policy, const LSA_TRUST_INFORMATION *trust_info, ACCESS_MASK access, PLSA_HANDLE trust_handle);

ADVAPI NTSTATUS WINAPI LsaCreateTrustedDomainEx( LSA_HANDLE policy, const LSA_TRUST_INFO_EX_RAW *trust_info, PVOID auth_info, ACCESS_MASK access, PLSA_HANDLE trust_handle);

ADVAPI NTSTATUS WINAPI LsaOpenTrustedDomain( LSA_HANDLE policy, PSID sid, ACCESS_MASK access, PLSA_HANDLE trust_handle);

ADVAPI NTSTATUS WINAPI LsaOpenTrustedDomainByName( LSA_HANDLE policy, PLSA_UNICODE_STRING name, ACCESS_MASK access, PLSA_HANDLE trust_handle);

ADVAPI NTSTATUS WINAPI LsaDeleteTrustedDomain(LSA_HANDLE policy, PSID sid);

ADVAPI NTSTATUS WINAPI LsaEnumerateTrustedDomainsEx( LSA_HANDLE policy, PULONG enum_ctx, PVOID *buffer, ULONG max_len, PULONG count);

static NTSTATUS query_trust_info_rec( const LSA_TRUST_RECORD *rec, ULONG info_class, PVOID *buffer);

static NTSTATUS set_trust_info_rec( LSA_TRUST_RECORD *rec, ULONG info_class, PVOID buffer);

ADVAPI NTSTATUS WINAPI LsaQueryInfoTrustedDomain( LSA_HANDLE trust_handle, ULONG info_class, PVOID *buffer);

ADVAPI NTSTATUS WINAPI LsaSetInformationTrustedDomain( LSA_HANDLE trust_handle, ULONG info_class, PVOID buffer);

ADVAPI NTSTATUS WINAPI LsaQueryTrustedDomainInfo( LSA_HANDLE policy, PSID sid, ULONG info_class, PVOID *buffer);

ADVAPI NTSTATUS WINAPI LsaSetTrustedDomainInformation( LSA_HANDLE policy, PSID sid, ULONG info_class, PVOID buffer);

ADVAPI NTSTATUS WINAPI LsaQueryTrustedDomainInfoByName( LSA_HANDLE policy, PLSA_UNICODE_STRING name, ULONG info_class, PVOID *buffer);

ADVAPI NTSTATUS WINAPI LsaSetTrustedDomainInfoByName( LSA_HANDLE policy, PLSA_UNICODE_STRING name, ULONG info_class, PVOID buffer);

ADVAPI NTSTATUS WINAPI LsaQueryForestTrustInformation( LSA_HANDLE policy, PLSA_UNICODE_STRING name, PVOID *ft_info);

ADVAPI NTSTATUS WINAPI LsaQueryForestTrustInformation2( LSA_HANDLE policy, PLSA_UNICODE_STRING name, ULONG type, PVOID *ft_info);

ADVAPI NTSTATUS WINAPI LsaSetForestTrustInformation( LSA_HANDLE policy, PLSA_UNICODE_STRING name, PVOID ft_info, BOOLEAN check_only, PVOID *collisions);

ADVAPI NTSTATUS WINAPI LsaSetForestTrustInformation2( LSA_HANDLE policy, PLSA_UNICODE_STRING name, ULONG type, PVOID ft_info, BOOLEAN check_only, PVOID *collisions);

ADVAPI NTSTATUS WINAPI LsaQueryDomainInformationPolicy( LSA_HANDLE policy, ULONG info_class, PVOID *buffer);

ADVAPI NTSTATUS WINAPI LsaSetDomainInformationPolicy( LSA_HANDLE policy, ULONG info_class, PVOID buffer);

ADVAPI NTSTATUS WINAPI LsaQuerySecurityObject( LSA_HANDLE obj, SECURITY_INFORMATION info, PSECURITY_DESCRIPTOR *sd);

ADVAPI NTSTATUS WINAPI LsaSetSecurityObject( LSA_HANDLE obj, SECURITY_INFORMATION info, PSECURITY_DESCRIPTOR sd);

ADVAPI NTSTATUS WINAPI LsaClearAuditLog(LSA_HANDLE policy);

ADVAPI NTSTATUS WINAPI LsaQueryCAPs( PSID *cap_ids, ULONG cap_id_count, PVOID *caps, PULONG cap_count);

ADVAPI NTSTATUS WINAPI LsaSetCAPs(PVOID caps, ULONG cap_count, ULONG flags);

ADVAPI NTSTATUS WINAPI LsaGetAppliedCAPIDs( PLSA_UNICODE_STRING system, PSID **cap_ids, PULONG count);

ADVAPI NTSTATUS WINAPI LsaGetRemoteUserName( PLSA_UNICODE_STRING system, PUNICODE_STRING *user, PUNICODE_STRING *domain);

ADVAPI NTSTATUS WINAPI LsaConfigureAutoLogonCredentials(void);

ADVAPI NTSTATUS WINAPI LsaDisableUserArso(PSID user_sid);

ADVAPI NTSTATUS WINAPI LsaEnableUserArso(PSID user_sid);

ADVAPI NTSTATUS WINAPI LsaIsUserArsoAllowed(PBOOLEAN allowed);

ADVAPI NTSTATUS WINAPI LsaIsUserArsoEnabled(PSID user_sid, PBOOLEAN enabled);

ADVAPI NTSTATUS WINAPI LsaGetDeviceRegistrationInfo(PVOID *info);

ADVAPI NTSTATUS WINAPI LsaInvokeTrustScanner( LSA_HANDLE policy, PVOID p2, PVOID p3, PVOID p4);

ADVAPI NTSTATUS WINAPI LsaProfileDeleted(PSID user_sid);

ADVAPI NTSTATUS WINAPI LsaPurgeLocalSystemAccessTable(void);

ADVAPI NTSTATUS WINAPI LsaQueryLocalSystemAccess(PSID sid, PULONG access);

ADVAPI NTSTATUS WINAPI LsaQueryLocalSystemAccessAll(PVOID *list);

ADVAPI NTSTATUS WINAPI LsaSetLocalSystemAccess(const LSA_SYSACCESS_IN_RAW *in);

ADVAPI NTSTATUS WINAPI LsaValidateProcUniqueLuid(PLUID luid);

static PVOID lsa_alloc(SIZE_T size)
{
    return AdvAllocZero(size);
}

static POLICY_OBJECT *policy_of(LSA_HANDLE handle)
{
    POLICY_OBJECT *p = handle;
    return p && p->Signature == POLICY_SIGNATURE ? p : nullptr;
}

static BOOL is_administrator(void)
{
    BYTE storage[SECURITY_MAX_SID_SIZE];
    BOOL member = FALSE;
    AdvMakeSid(storage, 5, 2, 32, 544);
    return CheckTokenMembership(nullptr, (PSID)storage, &member) && member;
}

ADVAPI NTSTATUS WINAPI LsaOpenPolicy(PLSA_UNICODE_STRING system, PLSA_OBJECT_ATTRIBUTES attributes, ACCESS_MASK access,
                                     PLSA_HANDLE handle)
{
    if (!handle)
        return STATUS_INVALID_PARAMETER;
    *handle = nullptr;
    if (!attributes)
        return STATUS_INVALID_PARAMETER;
    if (system && system->Buffer && system->Length) {
        WCHAR name[260];
        ULONG chars = system->Length / sizeof(WCHAR);
        if (chars >= RTL_NUMBER_OF(name))
            return STATUS_RPC_SERVER_UNAVAILABLE_;
        memcpy(name, system->Buffer, chars * sizeof(WCHAR));
        name[chars] = 0;
        if (!AdvIsLocalSystem(name))
            return STATUS_RPC_SERVER_UNAVAILABLE_;
    }
    /* viewing local information and looking up names is open to all, the rest needs an administrator. */
    static const ACCESS_MASK policy_rights = 0x000007FF, everyone = POLICY_VIEW_LOCAL_INFORMATION | POLICY_LOOKUP_NAMES;
    static const ACCESS_MASK generic_write = 0x10000000 | 0x40000000; /* GENERIC_ALL, GENERIC_WRITE */
    if (((access & policy_rights & ~everyone) || (access & generic_write)) && !is_administrator())
        return STATUS_ACCESS_DENIED;
    POLICY_OBJECT *p = lsa_alloc(sizeof(*p));
    if (!p)
        return STATUS_NO_MEMORY;
    p->Signature = POLICY_SIGNATURE;
    p->Access = access;
    *handle = p;
    return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaClose(LSA_HANDLE handle)
{
    if (!handle)
        return STATUS_INVALID_HANDLE;
    ULONG sig = *(const ULONG *)handle;
    if (sig != POLICY_SIGNATURE && sig != LSA_ACCOUNT_SIGNATURE &&
        sig != LSA_TRUST_SIGNATURE)
        return STATUS_INVALID_HANDLE;
    *(ULONG *)handle = 0;
    AdvFree(handle);
    return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaFreeMemory(PVOID buffer)
{
    AdvFree(buffer);
    return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaLookupOpenLocalPolicy(PLSA_OBJECT_ATTRIBUTES attributes, ACCESS_MASK access, PLSA_HANDLE handle)
{
    return LsaOpenPolicy(nullptr, attributes, access, handle);
}

ADVAPI NTSTATUS WINAPI LsaLookupClose(LSA_HANDLE handle)
{
    return LsaClose(handle);
}

ADVAPI NTSTATUS WINAPI LsaLookupFreeMemory(PVOID buffer)
{
    return LsaFreeMemory(buffer);
}

/* ------------------------------------------------------------------ lookup domains */

#define MAX_DOMAINS 64

typedef struct DOMAINS {
    ULONG Count;
    struct {
        WCHAR Name[256];
        BYTE Sid[SECURITY_MAX_SID_SIZE];
        BOOL HasSid;
    } Entry[MAX_DOMAINS];
} DOMAINS;

/* an account's domain is its sid minus the last sub authority; a domain's own sid is itself. */
static BOOL domain_sid(const SID *sid, SID_NAME_USE use, BYTE *out)
{
    DWORD length = AdvSidLength(sid);
    memcpy(out, sid, length);
    if (use == SidTypeDomain)
        return TRUE;
    SID *domain = (SID *)out;
    if (!domain->SubAuthorityCount)
        return FALSE;
    domain->SubAuthorityCount--;
    return TRUE;
}

/* the domain's index in the list, added when new; -1 for accounts without one, like everyone or local. */
static LONG domain_index(DOMAINS *list, const WCHAR *name, const SID *sid, SID_NAME_USE use)
{
    if (!name[0])
        return -1;
    for (ULONG i = 0; i < list->Count; i++)
        if (!_wcsicmp(list->Entry[i].Name, name))
            return (LONG)i;
    if (list->Count == MAX_DOMAINS)
        return -1;
    ULONG i = list->Count++;
    SIZE_T n = wcslen(name);
    if (n >= RTL_NUMBER_OF(list->Entry[i].Name))
        n = RTL_NUMBER_OF(list->Entry[i].Name) - 1;
    memcpy(list->Entry[i].Name, name, n * sizeof(WCHAR));
    list->Entry[i].Name[n] = 0;
    list->Entry[i].HasSid = sid && domain_sid(sid, use, list->Entry[i].Sid);
    return (LONG)i;
}

static SIZE_T align4(SIZE_T n)
{
    return (n + 3) & ~(SIZE_T)3;
}

/* the list as lsa returns it: entries, then each domain's name and sid, in one block. */
static LSA_REFERENCED_DOMAIN_LIST *build_domains(const DOMAINS *list)
{
    SIZE_T size = sizeof(LSA_REFERENCED_DOMAIN_LIST) + list->Count * sizeof(LSA_TRUST_INFORMATION);
    for (ULONG i = 0; i < list->Count; i++) {
        size += align4(wcslen(list->Entry[i].Name) * sizeof(WCHAR));
        if (list->Entry[i].HasSid)
            size += align4(AdvSidLength((const SID *)list->Entry[i].Sid));
    }
    LSA_REFERENCED_DOMAIN_LIST *out = lsa_alloc(size);
    if (!out)
        return nullptr;
    out->Entries = list->Count;
    out->Domains = (LSA_TRUST_INFORMATION *)(out + 1);
    BYTE *at = (BYTE *)(out->Domains + list->Count);
    for (ULONG i = 0; i < list->Count; i++) {
        SIZE_T bytes = wcslen(list->Entry[i].Name) * sizeof(WCHAR);
        memcpy(at, list->Entry[i].Name, bytes);
        out->Domains[i].Name.Buffer = (PWSTR)at;
        out->Domains[i].Name.Length = out->Domains[i].Name.MaximumLength = (USHORT)bytes;
        at += align4(bytes);
        if (list->Entry[i].HasSid) {
            DWORD length = AdvSidLength((const SID *)list->Entry[i].Sid);
            memcpy(at, list->Entry[i].Sid, length);
            out->Domains[i].Sid = at;
            at += align4(length);
        }
    }
    return out;
}

/* ------------------------------------------------------------------ names to sids */

static NTSTATUS lookup_names(LSA_HANDLE handle, ULONG count, PLSA_UNICODE_STRING names,
                             LSA_REFERENCED_DOMAIN_LIST **domains_out, LSA_TRANSLATED_SID2 **sids_out)
{
    if (!domains_out || !sids_out)
        return STATUS_INVALID_PARAMETER;
    *domains_out = nullptr;
    *sids_out = nullptr;
    if (!policy_of(handle))
        return STATUS_INVALID_HANDLE;
    if (!count || !names)
        return STATUS_INVALID_PARAMETER;
    if (count > 0x10000)
        return STATUS_INVALID_PARAMETER;
    DOMAINS *list = AdvAllocZero(sizeof(*list));
    BYTE (*found)[SECURITY_MAX_SID_SIZE] = AdvAllocZero((SIZE_T)count * SECURITY_MAX_SID_SIZE);
    LSA_TRANSLATED_SID2 *temp = AdvAllocZero((SIZE_T)count * sizeof(*temp));
    if (!list || !found || !temp) {
        AdvFree(list);
        AdvFree(found);
        AdvFree(temp);
        return STATUS_NO_MEMORY;
    }
    ULONG mapped = 0;
    SIZE_T sid_bytes = 0;
    for (ULONG i = 0; i < count; i++) {
        temp[i].Use = SidTypeUnknown;
        temp[i].DomainIndex = -1;
        WCHAR name[300];
        ULONG chars = names[i].Length / sizeof(WCHAR);
        if (!names[i].Buffer || !chars || chars >= RTL_NUMBER_OF(name))
            continue;
        memcpy(name, names[i].Buffer, chars * sizeof(WCHAR));
        name[chars] = 0;
        WCHAR domain[256];
        DWORD sid_size = SECURITY_MAX_SID_SIZE, domain_size = RTL_NUMBER_OF(domain);
        SID_NAME_USE use;
        if (!LookupAccountNameW(nullptr, name, found[i], &sid_size, domain, &domain_size, &use))
            continue;
        temp[i].Use = use;
        temp[i].DomainIndex = domain_index(list, domain, (const SID *)found[i], use);
        temp[i].Sid = found[i];
        sid_bytes += align4(sid_size);
        mapped++;
    }
    NTSTATUS status = mapped == count ? STATUS_SUCCESS : mapped ? STATUS_SOME_NOT_MAPPED : STATUS_NONE_MAPPED_;
    LSA_REFERENCED_DOMAIN_LIST *referenced = build_domains(list);
    LSA_TRANSLATED_SID2 *sids = lsa_alloc((SIZE_T)count * sizeof(*sids) + sid_bytes);
    if (!referenced || !sids) {
        AdvFree(referenced);
        AdvFree(sids);
        status = STATUS_NO_MEMORY;
    } else {
        BYTE *at = (BYTE *)(sids + count);
        for (ULONG i = 0; i < count; i++) {
            sids[i] = temp[i];
            if (temp[i].Sid) {
                DWORD length = AdvSidLength((const SID *)found[i]);
                memcpy(at, found[i], length);
                sids[i].Sid = at;
                at += align4(length);
            }
        }
        *domains_out = referenced;
        *sids_out = sids;
    }
    AdvFree(list);
    AdvFree(found);
    AdvFree(temp);
    return status;
}

ADVAPI NTSTATUS WINAPI LsaLookupNames2(LSA_HANDLE handle, ULONG flags, ULONG count, PLSA_UNICODE_STRING names,
                                       LSA_REFERENCED_DOMAIN_LIST **domains, LSA_TRANSLATED_SID2 **sids)
{
    (void)flags;
    return lookup_names(handle, count, names, domains, sids);
}

ADVAPI NTSTATUS WINAPI LsaLookupTranslateNames(LSA_HANDLE handle, ULONG flags, ULONG count, PLSA_UNICODE_STRING names,
                                               LSA_REFERENCED_DOMAIN_LIST **domains, LSA_TRANSLATED_SID2 **sids)
{
    (void)flags;
    return lookup_names(handle, count, names, domains, sids);
}

/* ------------------------------------------------------------------ sids to names */

static NTSTATUS lookup_sids(LSA_HANDLE handle, ULONG count, PSID *sids, LSA_REFERENCED_DOMAIN_LIST **domains_out,
                            LSA_TRANSLATED_NAME **names_out)
{
    if (!domains_out || !names_out)
        return STATUS_INVALID_PARAMETER;
    *domains_out = nullptr;
    *names_out = nullptr;
    if (!policy_of(handle))
        return STATUS_INVALID_HANDLE;
    if (!count || !sids || count > 0x10000)
        return STATUS_INVALID_PARAMETER;
    DOMAINS *list = AdvAllocZero(sizeof(*list));
    WCHAR (*texts)[256] = AdvAllocZero((SIZE_T)count * sizeof(*texts));
    LSA_TRANSLATED_NAME *temp = AdvAllocZero((SIZE_T)count * sizeof(*temp));
    if (!list || !texts || !temp) {
        AdvFree(list);
        AdvFree(texts);
        AdvFree(temp);
        return STATUS_NO_MEMORY;
    }
    ULONG mapped = 0;
    SIZE_T text_bytes = 0;
    for (ULONG i = 0; i < count; i++) {
        temp[i].Use = SidTypeUnknown;
        temp[i].DomainIndex = -1;
        if (!sids[i] || !AdvSidValid(sids[i]))
            continue;
        WCHAR domain[256];
        DWORD name_size = RTL_NUMBER_OF(texts[i]), domain_size = RTL_NUMBER_OF(domain);
        SID_NAME_USE use;
        if (!LookupAccountSidW(nullptr, sids[i], texts[i], &name_size, domain, &domain_size, &use))
            continue;
        temp[i].Use = use;
        temp[i].DomainIndex = domain_index(list, domain, sids[i], use);
        text_bytes += align4(wcslen(texts[i]) * sizeof(WCHAR));
        mapped++;
    }
    NTSTATUS status = mapped == count ? STATUS_SUCCESS : mapped ? STATUS_SOME_NOT_MAPPED : STATUS_NONE_MAPPED_;
    LSA_REFERENCED_DOMAIN_LIST *referenced = build_domains(list);
    LSA_TRANSLATED_NAME *names = lsa_alloc((SIZE_T)count * sizeof(*names) + text_bytes);
    if (!referenced || !names) {
        AdvFree(referenced);
        AdvFree(names);
        status = STATUS_NO_MEMORY;
    } else {
        BYTE *at = (BYTE *)(names + count);
        for (ULONG i = 0; i < count; i++) {
            names[i] = temp[i];
            if (temp[i].Use != SidTypeUnknown) {
                SIZE_T bytes = wcslen(texts[i]) * sizeof(WCHAR);
                memcpy(at, texts[i], bytes);
                names[i].Name.Buffer = (PWSTR)at;
                names[i].Name.Length = names[i].Name.MaximumLength = (USHORT)bytes;
                at += align4(bytes);
            }
        }
        *domains_out = referenced;
        *names_out = names;
    }
    AdvFree(list);
    AdvFree(texts);
    AdvFree(temp);
    return status;
}

ADVAPI NTSTATUS WINAPI LsaLookupSids(LSA_HANDLE handle, ULONG count, PSID *sids, LSA_REFERENCED_DOMAIN_LIST **domains,
                                     LSA_TRANSLATED_NAME **names)
{
    return lookup_sids(handle, count, sids, domains, names);
}

ADVAPI NTSTATUS WINAPI LsaLookupSids2(LSA_HANDLE handle, ULONG options, ULONG count, PSID *sids,
                                      LSA_REFERENCED_DOMAIN_LIST **domains, LSA_TRANSLATED_NAME **names)
{
    (void)options;
    return lookup_sids(handle, count, sids, domains, names);
}

ADVAPI NTSTATUS WINAPI LsaLookupTranslateSids(LSA_HANDLE handle, ULONG count, PSID *sids,
                                              LSA_REFERENCED_DOMAIN_LIST **domains, LSA_TRANSLATED_NAME **names)
{
    return lookup_sids(handle, count, sids, domains, names);
}

/* ------------------------------------------------------------------ policy information */

typedef struct POLICY_ACCOUNT_DOMAIN_INFO {
    LSA_UNICODE_STRING DomainName;
    PSID DomainSid;
} POLICY_ACCOUNT_DOMAIN_INFO;

typedef struct POLICY_DNS_DOMAIN_INFO {
    LSA_UNICODE_STRING Name;
    LSA_UNICODE_STRING DnsDomainName;
    LSA_UNICODE_STRING DnsForestName;
    GUID DomainGuid;
    PSID Sid;
} POLICY_DNS_DOMAIN_INFO;

/* places a string after a structure, in the block holding both. */
static void put_string(LSA_UNICODE_STRING *s, BYTE **at, const WCHAR *text)
{
    SIZE_T bytes = wcslen(text) * sizeof(WCHAR);
    memcpy(*at, text, bytes);
    s->Buffer = (PWSTR)*at;
    s->Length = s->MaximumLength = (USHORT)bytes;
    *at += align4(bytes + sizeof(WCHAR));
}

ADVAPI NTSTATUS WINAPI LsaQueryInformationPolicy(LSA_HANDLE handle, ULONG klass, PVOID *buffer)
{
    POLICY_OBJECT *p = policy_of(handle);
    if (!p)
        return STATUS_INVALID_HANDLE;
    if (!buffer)
        return STATUS_INVALID_PARAMETER;
    *buffer = nullptr;
    WCHAR computer[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD chars = RTL_NUMBER_OF(computer);
    BYTE machine[SECURITY_MAX_SID_SIZE];
    switch (klass) {
    case POLICY_ACCOUNT_DOMAIN_INFORMATION: {
        /* the machine is the domain of its own accounts. */
        if (!(p->Access & (POLICY_VIEW_LOCAL_INFORMATION | 0x10000000 | 0x80000000)))
            return STATUS_ACCESS_DENIED;
        if (!GetComputerNameW(computer, &chars) || !AdvMachineSid(machine))
            return STATUS_UNSUCCESSFUL;
        SIZE_T size = sizeof(POLICY_ACCOUNT_DOMAIN_INFO) + align4((chars + 1) * sizeof(WCHAR)) + AdvSidLength((SID *)machine);
        POLICY_ACCOUNT_DOMAIN_INFO *info = lsa_alloc(size);
        if (!info)
            return STATUS_NO_MEMORY;
        BYTE *at = (BYTE *)(info + 1);
        put_string(&info->DomainName, &at, computer);
        memcpy(at, machine, AdvSidLength((SID *)machine));
        info->DomainSid = at;
        *buffer = info;
        return STATUS_SUCCESS;
    }
    case POLICY_PRIMARY_DOMAIN_INFORMATION: {
        /* a machine outside a domain is in a workgroup, which has no sid. */
        if (!(p->Access & (POLICY_VIEW_LOCAL_INFORMATION | 0x10000000 | 0x80000000)))
            return STATUS_ACCESS_DENIED;
        POLICY_ACCOUNT_DOMAIN_INFO *info = lsa_alloc(sizeof(*info) + 32);
        if (!info)
            return STATUS_NO_MEMORY;
        BYTE *at = (BYTE *)(info + 1);
        put_string(&info->DomainName, &at, L"WORKGROUP");
        *buffer = info;
        return STATUS_SUCCESS;
    }
    case POLICY_DNS_DOMAIN_INFORMATION:
    case POLICY_DNS_DOMAIN_INFORMATION_INT: {
        if (!(p->Access & (POLICY_VIEW_LOCAL_INFORMATION | 0x10000000 | 0x80000000)))
            return STATUS_ACCESS_DENIED;
        POLICY_DNS_DOMAIN_INFO *info = lsa_alloc(sizeof(*info) + 32);
        if (!info)
            return STATUS_NO_MEMORY;
        BYTE *at = (BYTE *)(info + 1);
        put_string(&info->Name, &at, L"WORKGROUP");
        *buffer = info;
        return STATUS_SUCCESS;
    }
    case POLICY_LSA_SERVER_ROLE_INFORMATION: {
        ULONG *role = lsa_alloc(sizeof(ULONG));
        if (!role)
            return STATUS_NO_MEMORY;
        *role = 3; /* PolicyServerRolePrimary */
        *buffer = role;
        return STATUS_SUCCESS;
    }
    default:
        /* the audit, quota, trust and other classes need the policy database. */
        return klass >= 1 && klass <= 14 ? STATUS_ACCESS_DENIED : STATUS_INVALID_PARAMETER;
    }
}

ADVAPI NTSTATUS WINAPI LsaSetInformationPolicy(LSA_HANDLE handle, ULONG klass, PVOID buffer)
{
    (void)klass;
    (void)buffer;
    return policy_of(handle) ? STATUS_ACCESS_DENIED : STATUS_INVALID_HANDLE;
}

/* the domain this machine's lookups answer for, as the lookup handle gives it. */
ADVAPI NTSTATUS WINAPI LsaLookupGetDomainInfo(LSA_HANDLE handle, ULONG klass, PVOID *info)
{
    return LsaQueryInformationPolicy(handle, klass, info);
}

/* ------------------------------------------------------------------ local account lookups */

ADVAPI BOOL WINAPI LookupAccountNameLocalW(LPCWSTR account, PSID sid, LPDWORD sid_size, LPWSTR domain,
                                           LPDWORD domain_size, PSID_NAME_USE use)
{
    return LookupAccountNameW(nullptr, account, sid, sid_size, domain, domain_size, use);
}

ADVAPI BOOL WINAPI LookupAccountNameLocalA(LPCSTR account, PSID sid, LPDWORD sid_size, LPSTR domain,
                                           LPDWORD domain_size, PSID_NAME_USE use)
{
    return LookupAccountNameA(nullptr, account, sid, sid_size, domain, domain_size, use);
}

ADVAPI BOOL WINAPI LookupAccountSidLocalW(PSID sid, LPWSTR name, LPDWORD name_size, LPWSTR domain,
                                          LPDWORD domain_size, PSID_NAME_USE use)
{
    return LookupAccountSidW(nullptr, sid, name, name_size, domain, domain_size, use);
}

ADVAPI BOOL WINAPI LookupAccountSidLocalA(PSID sid, LPSTR name, LPDWORD name_size, LPSTR domain,
                                          LPDWORD domain_size, PSID_NAME_USE use)
{
    return LookupAccountSidA(nullptr, sid, name, name_size, domain, domain_size, use);
}

/* ------------------------------------------------------------------ rights and secrets: no policy database */

/*
 * the rights of an account are kept in one key of the registry, a subkey per sid with the names of its privileges and
 * logon rights. an account that holds none has no subkey, which is how the policy tells it is unknown.
 */
#define POLICY_CREATE_ACCOUNT 0x10
#define RIGHTS_KEY L"SYSTEM\\CurrentControlSet\\Control\\Lsa\\Rights"
#define STATUS_NO_SUCH_PRIVILEGE_ ((NTSTATUS)0xC0000060L)

typedef struct LSA_ENUMERATION_INFORMATION_ {
    PSID Sid;
} LSA_ENUMERATION_INFORMATION_;

ADVAPI BOOL WINAPI LookupPrivilegeValueW(LPCWSTR system, LPCWSTR name, PLUID luid);
ADVAPI BOOL WINAPI LookupPrivilegeNameW(LPCWSTR system, PLUID luid, LPWSTR name, LPDWORD size);

static const PCWSTR g_logon_rights[] = {
    L"SeInteractiveLogonRight", L"SeNetworkLogonRight", L"SeBatchLogonRight", L"SeServiceLogonRight",
    L"SeDenyInteractiveLogonRight", L"SeDenyNetworkLogonRight", L"SeDenyBatchLogonRight", L"SeDenyServiceLogonRight",
    L"SeRemoteInteractiveLogonRight", L"SeDenyRemoteInteractiveLogonRight",
};

static BOOL has_access(POLICY_OBJECT *policy, ACCESS_MASK needed)
{
    /* GENERIC_ALL and MAXIMUM_ALLOWED. */
    return (policy->Access & (0x10000000 | 0x02000000)) || (policy->Access & needed) == needed;
}

/* the name of a right as the system spells it, or nothing when the system has no such right. */
static BOOL canonical_right(const LSA_UNICODE_STRING *right, WCHAR *out, DWORD chars)
{
    WCHAR name[96];
    if (!right || !right->Buffer || !right->Length || right->Length / sizeof(WCHAR) >= RTL_NUMBER_OF(name))
        return FALSE;
    memcpy(name, right->Buffer, right->Length);
    name[right->Length / sizeof(WCHAR)] = 0;
    for (DWORD i = 0; i < RTL_NUMBER_OF(g_logon_rights); i++) {
        if (!_wcsicmp(name, g_logon_rights[i]) && wcslen(g_logon_rights[i]) < chars) {
            wcscpy(out, g_logon_rights[i]);
            return TRUE;
        }
    }
    LUID luid;
    DWORD size = chars;
    return LookupPrivilegeValueW(nullptr, name, &luid) && LookupPrivilegeNameW(nullptr, &luid, out, &size);
}

static BOOL rights_key(PSID sid, BOOL create, HKEY *key)
{
    LPWSTR text;
    WCHAR path[300];
    if (!ConvertSidToStringSidW(sid, &text))
        return FALSE;
    _snwprintf(path, RTL_NUMBER_OF(path), RIGHTS_KEY L"\\%ls", text);
    AdvFree(text);
    if (create)
        return !RegCreateKeyExW(HKEY_LOCAL_MACHINE, path, 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, key, nullptr);
    return !RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_ALL_ACCESS, key);
}

/* the rights of an open account as a multi string with room for one more name. */
static PWSTR read_rights(HKEY key)
{
    DWORD size = 0, type;
    if (RegQueryValueExW(key, L"Rights", nullptr, &type, nullptr, &size) || type != REG_MULTI_SZ)
        size = 0;
    PWSTR list = AdvAllocZero(size + 256 * sizeof(WCHAR));
    if (list && size)
        RegQueryValueExW(key, L"Rights", nullptr, &type, (BYTE *)list, &size);
    return list;
}

static BOOL holds_right(PCWSTR list, PCWSTR right)
{
    for (; *list; list += wcslen(list) + 1)
        if (!_wcsicmp(list, right))
            return TRUE;
    return FALSE;
}

static SIZE_T rights_chars(PCWSTR list)
{
    SIZE_T n = 0;
    for (; list[n]; n += wcslen(list + n) + 1)
        ;
    return n;
}

ADVAPI NTSTATUS WINAPI LsaEnumerateAccountRights(LSA_HANDLE handle, PSID account, PLSA_UNICODE_STRING *rights, PULONG count)
{
    POLICY_OBJECT *policy = policy_of(handle);
    if (!policy)
        return STATUS_INVALID_HANDLE;
    if (!account || !rights || !count)
        return STATUS_INVALID_PARAMETER;
    *rights = nullptr;
    *count = 0;
    if (!has_access(policy, POLICY_LOOKUP_NAMES))
        return STATUS_ACCESS_DENIED;
    HKEY key;
    /* an account with no rights is unknown to the policy. */
    if (!rights_key(account, FALSE, &key))
        return STATUS_OBJECT_NAME_NOT_FOUND;
    PWSTR list = read_rights(key);
    RegCloseKey(key);
    if (!list)
        return STATUS_NO_MEMORY;
    ULONG n = 0;
    SIZE_T bytes = 0;
    for (PCWSTR at = list; *at; at += wcslen(at) + 1) {
        n++;
        bytes += sizeof(LSA_UNICODE_STRING) + (wcslen(at) + 1) * sizeof(WCHAR);
    }
    if (!n) {
        AdvFree(list);
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    LSA_UNICODE_STRING *out = lsa_alloc(bytes);
    if (!out) {
        AdvFree(list);
        return STATUS_NO_MEMORY;
    }
    WCHAR *text = (WCHAR *)(out + n);
    ULONG i = 0;
    for (PCWSTR at = list; *at; at += wcslen(at) + 1, i++) {
        SIZE_T length = wcslen(at);
        memcpy(text, at, (length + 1) * sizeof(WCHAR));
        out[i].Length = (USHORT)(length * sizeof(WCHAR));
        out[i].MaximumLength = (USHORT)((length + 1) * sizeof(WCHAR));
        out[i].Buffer = text;
        text += length + 1;
    }
    AdvFree(list);
    *rights = out;
    *count = n;
    return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaEnumerateAccountsWithUserRight(LSA_HANDLE handle, PLSA_UNICODE_STRING right, PVOID *buffer,
                                                         PULONG count)
{
    POLICY_OBJECT *policy = policy_of(handle);
    if (!policy)
        return STATUS_INVALID_HANDLE;
    if (!buffer || !count)
        return STATUS_INVALID_PARAMETER;
    *buffer = nullptr;
    *count = 0;
    if (!has_access(policy, POLICY_LOOKUP_NAMES | POLICY_VIEW_LOCAL_INFORMATION))
        return STATUS_ACCESS_DENIED;
    WCHAR wanted[96];
    if (right && !canonical_right(right, wanted, RTL_NUMBER_OF(wanted)))
        return STATUS_NO_SUCH_PRIVILEGE_;
    if (!right)
        return STATUS_INVALID_PARAMETER;
    HKEY root;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, RIGHTS_KEY, 0, KEY_READ, &root))
        return STATUS_NO_MORE_ENTRIES;
    DWORD capacity = 0, found = 0;
    PSID *sids = nullptr;
    for (DWORD i = 0;; i++) {
        WCHAR name[200];
        DWORD n = RTL_NUMBER_OF(name);
        if (RegEnumKeyExW(root, i, name, &n, nullptr, nullptr, nullptr, nullptr))
            break;
        HKEY key;
        if (RegOpenKeyExW(root, name, 0, KEY_READ, &key))
            continue;
        PWSTR list = read_rights(key);
        RegCloseKey(key);
        PSID sid = nullptr;
        if (list && holds_right(list, wanted) && ConvertStringSidToSidW(name, &sid)) {
            if (found == capacity) {
                PSID *bigger = AdvAllocZero((capacity ? capacity * 2 : 8) * sizeof(PSID));
                if (bigger && sids)
                    memcpy(bigger, sids, found * sizeof(PSID));
                AdvFree(sids);
                sids = bigger;
                capacity = capacity ? capacity * 2 : 8;
            }
            if (sids)
                sids[found++] = sid;
            else
                LocalFree(sid);
        }
        AdvFree(list);
    }
    RegCloseKey(root);
    if (!found) {
        AdvFree(sids);
        return STATUS_NO_MORE_ENTRIES;
    }
    SIZE_T bytes = found * sizeof(LSA_ENUMERATION_INFORMATION_);
    for (DWORD i = 0; i < found; i++)
        bytes += 8 + 4 * (SIZE_T)((BYTE *)sids[i])[1];
    LSA_ENUMERATION_INFORMATION_ *out = lsa_alloc(bytes);
    NTSTATUS status = out ? STATUS_SUCCESS : STATUS_NO_MEMORY;
    BYTE *at = (BYTE *)(out + found);
    for (DWORD i = 0; out && i < found; i++) {
        SIZE_T length = 8 + 4 * (SIZE_T)((BYTE *)sids[i])[1];
        memcpy(at, sids[i], length);
        out[i].Sid = at;
        at += length;
    }
    for (DWORD i = 0; i < found; i++)
        LocalFree(sids[i]);
    AdvFree(sids);
    if (out) {
        *buffer = out;
        *count = found;
    }
    return status;
}

/* a machine outside any domain trusts none. */
ADVAPI NTSTATUS WINAPI LsaEnumerateTrustedDomains(LSA_HANDLE handle, PULONG context, PVOID *buffer, ULONG maximum,
                                                  PULONG count)
{
    if (!policy_of(handle))
        return STATUS_INVALID_HANDLE;
    if (!buffer)
        return STATUS_INVALID_PARAMETER;
    *buffer = nullptr;
    if (count)
        *count = 0;
    return STATUS_NO_MORE_ENTRIES;
}

ADVAPI NTSTATUS WINAPI LsaAddAccountRights(LSA_HANDLE handle, PSID account, PLSA_UNICODE_STRING rights, ULONG count)
{
    POLICY_OBJECT *policy = policy_of(handle);
    if (!policy)
        return STATUS_INVALID_HANDLE;
    if (!account || (count && !rights))
        return STATUS_INVALID_PARAMETER;
    if (!has_access(policy, POLICY_CREATE_ACCOUNT | POLICY_LOOKUP_NAMES))
        return STATUS_ACCESS_DENIED;
    /* every name is checked before the account changes. */
    WCHAR (*names)[96] = AdvAllocZero((count ? count : 1) * sizeof(*names));
    if (!names)
        return STATUS_NO_MEMORY;
    for (ULONG i = 0; i < count; i++) {
        if (!canonical_right(&rights[i], names[i], RTL_NUMBER_OF(names[i]))) {
            AdvFree(names);
            return STATUS_NO_SUCH_PRIVILEGE_;
        }
    }
    HKEY key;
    if (!rights_key(account, TRUE, &key)) {
        AdvFree(names);
        return STATUS_INVALID_PARAMETER;
    }
    PWSTR list = read_rights(key);
    SIZE_T used = list ? rights_chars(list) : 0;
    SIZE_T room = list ? used + 1 + count * 96 + 2 : 0;
    PWSTR next = list ? AdvAllocZero(room * sizeof(WCHAR)) : nullptr;
    if (!next) {
        AdvFree(list);
        AdvFree(names);
        RegCloseKey(key);
        return STATUS_NO_MEMORY;
    }
    memcpy(next, list, used * sizeof(WCHAR));
    for (ULONG i = 0; i < count; i++) {
        if (holds_right(next, names[i]))
            continue;
        SIZE_T at = rights_chars(next), length = wcslen(names[i]);
        memcpy(next + at, names[i], (length + 1) * sizeof(WCHAR));
        next[at + length + 1] = 0;
    }
    SIZE_T chars = rights_chars(next) + 1;
    if (chars == 1)
        chars = 2;
    RegSetValueExW(key, L"Rights", 0, REG_MULTI_SZ, (const BYTE *)next, (DWORD)(chars * sizeof(WCHAR)));
    RegCloseKey(key);
    AdvFree(next);
    AdvFree(list);
    AdvFree(names);
    return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaRemoveAccountRights(LSA_HANDLE handle, PSID account, BOOLEAN all, PLSA_UNICODE_STRING rights,
                                              ULONG count)
{
    POLICY_OBJECT *policy = policy_of(handle);
    if (!policy)
        return STATUS_INVALID_HANDLE;
    if (!account || (!all && count && !rights))
        return STATUS_INVALID_PARAMETER;
    if (!has_access(policy, POLICY_LOOKUP_NAMES))
        return STATUS_ACCESS_DENIED;
    HKEY key;
    if (!rights_key(account, FALSE, &key))
        return STATUS_OBJECT_NAME_NOT_FOUND;
    PWSTR list = read_rights(key);
    if (!list) {
        RegCloseKey(key);
        return STATUS_NO_MEMORY;
    }
    NTSTATUS status = STATUS_SUCCESS;
    PWSTR next = AdvAllocZero((rights_chars(list) + 4) * sizeof(WCHAR));
    if (!next) {
        status = STATUS_NO_MEMORY;
    } else if (!all) {
        memcpy(next, list, (rights_chars(list) + 1) * sizeof(WCHAR));
        for (ULONG i = 0; i < count && !status; i++) {
            WCHAR name[96];
            if (!canonical_right(&rights[i], name, RTL_NUMBER_OF(name)) || !holds_right(next, name)) {
                status = STATUS_NO_SUCH_PRIVILEGE_;
                break;
            }
            PWSTR out = next;
            for (PWSTR at = next; *at;) {
                SIZE_T n = wcslen(at) + 1;
                PWSTR following = at + n;
                if (_wcsicmp(at, name)) {
                    memmove(out, at, n * sizeof(WCHAR));
                    out += n;
                }
                at = following;
            }
            *out = 0;
            out[1] = 0;
        }
    }
    if (!status) {
        if (all || !*next) {
            LPWSTR text;
            WCHAR path[300];
            RegCloseKey(key);
            key = nullptr;
            if (ConvertSidToStringSidW(account, &text)) {
                _snwprintf(path, RTL_NUMBER_OF(path), RIGHTS_KEY L"\\%ls", text);
                AdvFree(text);
                RegDeleteKeyW(HKEY_LOCAL_MACHINE, path);
            }
        } else {
            RegSetValueExW(key, L"Rights", 0, REG_MULTI_SZ, (const BYTE *)next, (DWORD)((rights_chars(next) + 1) * sizeof(WCHAR)));
        }
    }
    if (key)
        RegCloseKey(key);
    AdvFree(next);
    AdvFree(list);
    return status;
}

ADVAPI NTSTATUS WINAPI LsaCreateSecret(
  LSA_HANDLE handle, PLSA_UNICODE_STRING name, ACCESS_MASK access,
  PLSA_HANDLE secret)
{
  (void)access;
  if (!secret) {
    return STATUS_INVALID_PARAMETER;
  }
  *secret = nullptr;
  if (!policy_of(handle)) {
    return STATUS_INVALID_HANDLE;
  }
  PWSTR key = dup_lsa_name(name);
  if (!key) {
    return STATUS_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockExclusive(&g_lsa_secret_lock);
  if (find_secret_by_name_locked(key)) {
    RtlReleaseSRWLockExclusive(&g_lsa_secret_lock);
    AdvFree(key);
    return STATUS_OBJECT_NAME_COLLISION;
  }
  LSA_SECRET_NODE *node = AdvAlloc(sizeof(*node));
  if (!node) {
    RtlReleaseSRWLockExclusive(&g_lsa_secret_lock);
    AdvFree(key);
    return STATUS_NO_MEMORY;
  }
  memset(node, 0, sizeof(*node));
  node->Magic = LSA_SECRET_MAGIC;
  node->Name = key;
  node->Next = g_lsa_secrets;
  g_lsa_secrets = node;
  RtlReleaseSRWLockExclusive(&g_lsa_secret_lock);

  *secret = (LSA_HANDLE)node;
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaOpenSecret(
  LSA_HANDLE handle, PLSA_UNICODE_STRING name, ACCESS_MASK access,
  PLSA_HANDLE secret)
{
  (void)access;
  if (!secret) {
    return STATUS_INVALID_PARAMETER;
  }
  *secret = nullptr;
  if (!policy_of(handle)) {
    return STATUS_INVALID_HANDLE;
  }
  PWSTR key = dup_lsa_name(name);
  if (!key) {
    return STATUS_INVALID_PARAMETER;
  }

  RtlAcquireSRWLockShared(&g_lsa_secret_lock);
  LSA_SECRET_NODE *node = find_secret_by_name_locked(key);
  RtlReleaseSRWLockShared(&g_lsa_secret_lock);
  AdvFree(key);

  if (!node) {
    return STATUS_OBJECT_NAME_NOT_FOUND;
  }
  *secret = (LSA_HANDLE)node;
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaQuerySecret(
  LSA_HANDLE secret, PLSA_UNICODE_STRING *current, PLARGE_INTEGER current_time,
  PLSA_UNICODE_STRING *old, PLARGE_INTEGER old_time)
{
  if (current) {
    *current = nullptr;
  }
  if (old) {
    *old = nullptr;
  }

  RtlAcquireSRWLockShared(&g_lsa_secret_lock);
  LSA_SECRET_NODE *node = find_secret_by_handle_locked(secret);
  if (!node) {
    RtlReleaseSRWLockShared(&g_lsa_secret_lock);
    return STATUS_INVALID_HANDLE;
  }
  if (current) {
    *current = dup_secret_bytes(node->Current, node->CurrentLen);
  }
  if (current_time) {
    *current_time = node->CurrentTime;
  }
  if (old) {
    *old = dup_secret_bytes(node->Old, node->OldLen);
  }
  if (old_time) {
    *old_time = node->OldTime;
  }
  RtlReleaseSRWLockShared(&g_lsa_secret_lock);
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaSetSecret(
  LSA_HANDLE secret, PLSA_UNICODE_STRING current, PLSA_UNICODE_STRING old)
{
  RtlAcquireSRWLockExclusive(&g_lsa_secret_lock);
  LSA_SECRET_NODE *node = find_secret_by_handle_locked(secret);
  if (!node) {
    RtlReleaseSRWLockExclusive(&g_lsa_secret_lock);
    return STATUS_INVALID_HANDLE;
  }

  LARGE_INTEGER now = lsa_now_time();
  if (old && old->Buffer && old->Length) {
    PBYTE copy = AdvAlloc(old->Length);
    if (!copy) {
      RtlReleaseSRWLockExclusive(&g_lsa_secret_lock);
      return STATUS_NO_MEMORY;
    }
    memcpy(copy, old->Buffer, old->Length);
    AdvFree(node->Old);
    node->Old = copy;
    node->OldLen = old->Length;
    node->OldTime = now;
  }
  else {
    AdvFree(node->Old);
    node->Old = node->Current;
    node->OldLen = node->CurrentLen;
    node->OldTime = node->CurrentTime;
    node->Current = nullptr;
    node->CurrentLen = 0;
  }

  if (current && current->Buffer && current->Length) {
    PBYTE copy = AdvAlloc(current->Length);
    if (!copy) {
      RtlReleaseSRWLockExclusive(&g_lsa_secret_lock);
      return STATUS_NO_MEMORY;
    }
    memcpy(copy, current->Buffer, current->Length);
    AdvFree(node->Current);
    node->Current = copy;
    node->CurrentLen = current->Length;
  }
  else {
    AdvFree(node->Current);
    node->Current = nullptr;
    node->CurrentLen = 0;
  }
  node->CurrentTime = now;
  RtlReleaseSRWLockExclusive(&g_lsa_secret_lock);
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaDelete(LSA_HANDLE object)
{
  LSA_SECRET_NODE *removed = nullptr;
  RtlAcquireSRWLockExclusive(&g_lsa_secret_lock);
  for (LSA_SECRET_NODE **p = &g_lsa_secrets; *p; p = &(*p)->Next) {
    if ((LSA_HANDLE)*p == object && (*p)->Magic == LSA_SECRET_MAGIC) {
      removed = *p;
      *p = removed->Next;
      break;
    }
  }
  RtlReleaseSRWLockExclusive(&g_lsa_secret_lock);

  if (!removed) {
    return STATUS_INVALID_HANDLE;
  }
  removed->Magic = 0;
  AdvFree(removed->Name);
  AdvFree(removed->Current);
  AdvFree(removed->Old);
  AdvFree(removed);
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaStorePrivateData(
  LSA_HANDLE handle, PLSA_UNICODE_STRING key, PLSA_UNICODE_STRING data)
{
  if (!policy_of(handle)) {
    return STATUS_INVALID_HANDLE;
  }
  LSA_HANDLE sec = nullptr;
  NTSTATUS st = LsaOpenSecret(handle, key, 0, &sec);
  if (st == STATUS_OBJECT_NAME_NOT_FOUND) {
    if (!data) {
      return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    st = LsaCreateSecret(handle, key, 0, &sec);
  }
  if (!NT_SUCCESS(st)) {
    return st;
  }
  if (!data) {
    return LsaDelete(sec);
  }
  return LsaSetSecret(sec, data, nullptr);
}

ADVAPI NTSTATUS WINAPI LsaRetrievePrivateData(
  LSA_HANDLE handle, PLSA_UNICODE_STRING key, PLSA_UNICODE_STRING *data)
{
  if (data) {
    *data = nullptr;
  }
  if (!policy_of(handle)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!data) {
    return STATUS_INVALID_PARAMETER;
  }
  LSA_HANDLE sec = nullptr;
  NTSTATUS st = LsaOpenSecret(handle, key, 0, &sec);
  if (!NT_SUCCESS(st)) {
    return st;
  }
  return LsaQuerySecret(sec, data, nullptr, nullptr, nullptr);
}

/* ------------------------------------------------------------------ the internal client lookups of sechost */

#define LSA_LOOKUP_WKSTA 1

static ULONG mapped_names(ULONG count, const LSA_TRANSLATED_SID2 *sids)
{
    ULONG mapped = 0;
    for (ULONG i = 0; sids && i < count; i++)
        if (sids[i].Use != SidTypeUnknown && sids[i].Use != SidTypeInvalid)
            mapped++;
    return mapped;
}

static ULONG mapped_sids(ULONG count, const LSA_TRANSLATED_NAME *names)
{
    ULONG mapped = 0;
    for (ULONG i = 0; names && i < count; i++)
        if (names[i].Use != SidTypeUnknown && names[i].Use != SidTypeInvalid)
            mapped++;
    return mapped;
}

/* what LsaLookupNames2 calls; mapped gets how many names were translated and version the revision of the call. */
ADVAPI NTSTATUS WINAPI LsaICLookupNames(LSA_HANDLE handle, ULONG flags, ULONG count, PLSA_UNICODE_STRING names,
                                        LSA_REFERENCED_DOMAIN_LIST **domains, LSA_TRANSLATED_SID2 **sids, ULONG level,
                                        BOOLEAN options, ULONG *mapped, ULONG *version)
{
    (void)options;
    if (!domains || !sids || !mapped)
        return STATUS_INVALID_PARAMETER;
    if (version)
        *version = 2;
    *mapped = 0;
    if (level != LSA_LOOKUP_WKSTA)
        return STATUS_NOT_SUPPORTED;
    NTSTATUS status = LsaLookupNames2(handle, flags, count, names, domains, sids);
    if (NT_SUCCESS(status) || status == STATUS_SOME_NOT_MAPPED)
        *mapped = mapped_names(count, *sids);
    return status;
}

ADVAPI NTSTATUS WINAPI LsaICLookupSids(LSA_HANDLE handle, ULONG count, PSID *sids,
                                       LSA_REFERENCED_DOMAIN_LIST **domains, LSA_TRANSLATED_NAME **names, ULONG level,
                                       ULONG options, ULONG *mapped, ULONG *version)
{
    if (!domains || !names || !mapped)
        return STATUS_INVALID_PARAMETER;
    if (version)
        *version = 2;
    *mapped = 0;
    if (level != LSA_LOOKUP_WKSTA)
        return STATUS_NOT_SUPPORTED;
    NTSTATUS status = LsaLookupSids2(handle, options, count, sids, domains, names);
    if (NT_SUCCESS(status) || status == STATUS_SOME_NOT_MAPPED)
        *mapped = mapped_sids(count, *names);
    return status;
}

/* a lookup at a named server with credentials: the credentials mean nothing to this machine and no other is reachable. */
static NTSTATUS creds_server(PCWSTR server)
{
    if (!server)
        return STATUS_INVALID_PARAMETER;
    return AdvIsLocalSystem(server) ? STATUS_SUCCESS : STATUS_RPC_SERVER_UNAVAILABLE_;
}

ADVAPI NTSTATUS WINAPI LsaICLookupNamesWithCreds(PCWSTR server, PCWSTR user, ULONG user_type, ULONG flags,
                                                 PVOID credentials, ULONG authn_service, ULONG count,
                                                 PLSA_UNICODE_STRING names, LSA_REFERENCED_DOMAIN_LIST **domains,
                                                 LSA_TRANSLATED_SID2 **sids, ULONG level, ULONG *mapped)
{
    (void)user;
    (void)user_type;
    (void)credentials;
    (void)authn_service;
    if (!server || !domains || !sids || !mapped)
        return STATUS_INVALID_PARAMETER;
    *domains = nullptr;
    *sids = nullptr;
    *mapped = 0;
    NTSTATUS status = creds_server(server);
    if (!NT_SUCCESS(status))
        return status;
    LSA_OBJECT_ATTRIBUTES attributes = {sizeof(attributes)};
    LSA_HANDLE policy;
    status = LsaOpenPolicy(nullptr, &attributes, POLICY_LOOKUP_NAMES, &policy);
    if (!NT_SUCCESS(status))
        return status;
    ULONG version;
    status = LsaICLookupNames(policy, flags, count, names, domains, sids, level, 0, mapped, &version);
    LsaClose(policy);
    return status;
}

ADVAPI NTSTATUS WINAPI LsaICLookupSidsWithCreds(PCWSTR server, PCWSTR user, ULONG user_type, ULONG flags,
                                                PVOID credentials, ULONG authn_service, ULONG count, PSID *sids,
                                                LSA_REFERENCED_DOMAIN_LIST **domains, LSA_TRANSLATED_NAME **names,
                                                ULONG level, ULONG *mapped)
{
    (void)user;
    (void)user_type;
    (void)credentials;
    (void)authn_service;
    if (!server || !domains || !names || !mapped)
        return STATUS_INVALID_PARAMETER;
    *domains = nullptr;
    *names = nullptr;
    *mapped = 0;
    NTSTATUS status = creds_server(server);
    if (!NT_SUCCESS(status))
        return status;
    LSA_OBJECT_ATTRIBUTES attributes = {sizeof(attributes)};
    LSA_HANDLE policy;
    status = LsaOpenPolicy(nullptr, &attributes, POLICY_LOOKUP_NAMES, &policy);
    if (!NT_SUCCESS(status))
        return status;
    ULONG version;
    status = LsaICLookupSids(policy, count, sids, domains, names, level, flags, mapped, &version);
    LsaClose(policy);
    return status;
}

/* opening a policy by server name and credentials. only the machine itself answers. */
ADVAPI NTSTATUS WINAPI LsaIOpenPolicyWithCreds(PCWSTR server, PCWSTR user, ULONG user_type, PLSA_OBJECT_ATTRIBUTES attributes,
                                               ACCESS_MASK access, PLSA_HANDLE handle)
{
    (void)user;
    (void)user_type;
    if (!handle)
        return STATUS_INVALID_PARAMETER;
    *handle = nullptr;
    if (!attributes || !server)
        return STATUS_INVALID_PARAMETER;
    NTSTATUS status = creds_server(server);
    if (!NT_SUCCESS(status))
        return status;
    return LsaOpenPolicy(nullptr, attributes, access, handle);
}

/* the kinds of account lsass tells apart: this machine has the local ones. */
#define LSA_LOCAL_USER_ACCOUNT 1

ADVAPI NTSTATUS WINAPI LsaLookupUserAccountType(PSID sid, ULONG *type)
{
    if (!type)
        return STATUS_INVALID_PARAMETER;
    *type = 0;
    BYTE own[SECURITY_MAX_SID_SIZE], machine[SECURITY_MAX_SID_SIZE];
    if (!sid) {
        if (!AdvCurrentUserSid(own))
            return STATUS_UNSUCCESSFUL;
        sid = (PSID)own;
    }
    if (!AdvSidValid(sid))
        return STATUS_INVALID_SID;
    const SID *user = sid;
    const SID *domain = AdvMachineSid(machine) ? (const SID *)machine : nullptr;
    if (!domain || user->SubAuthorityCount != domain->SubAuthorityCount + 1 ||
        memcmp(&user->IdentifierAuthority, &domain->IdentifierAuthority, sizeof(user->IdentifierAuthority)) ||
        memcmp(user->SubAuthority, domain->SubAuthority, 4 * domain->SubAuthorityCount))
        return STATUS_NONE_MAPPED_;
    *type = LSA_LOCAL_USER_ACCOUNT;
    return STATUS_SUCCESS;
}

/* mappings of capability sids to names are kept by lsass, which this machine does not have. */
ADVAPI NTSTATUS WINAPI LsaLookupManageSidNameMapping(
  ULONG operation, PVOID input, PVOID *output)
{
  if (!input || !output || operation > 2) {
    return STATUS_INVALID_PARAMETER;
  }
  PULONG out = AdvAlloc(sizeof(ULONG));
  if (!out) {
    return STATUS_NO_MEMORY;
  }
  *out = 0;
  *output = out;
  return STATUS_SUCCESS;
}

/* ---- B8 upstream additions ---- */

static PWSTR dup_lsa_name(const LSA_UNICODE_STRING *u)
{
  if (!u || !u->Buffer || !u->Length || (u->Length & 1u)) {
    return nullptr;
  }
  SIZE_T chars = u->Length / sizeof(WCHAR);
  PWSTR out = AdvAlloc((chars + 1) * sizeof(WCHAR));
  if (!out) {
    return nullptr;
  }
  memcpy(out, u->Buffer, chars * sizeof(WCHAR));
  out[chars] = 0;
  return out;
}

static LSA_SECRET_NODE *find_secret_by_name_locked(PCWSTR name)
{
  for (LSA_SECRET_NODE *cur = g_lsa_secrets; cur; cur = cur->Next) {
    if (!_wcsicmp(cur->Name, name)) {
      return cur;
    }
  }
  return nullptr;
}

static LSA_SECRET_NODE *find_secret_by_handle_locked(LSA_HANDLE h)
{
  for (LSA_SECRET_NODE *cur = g_lsa_secrets; cur; cur = cur->Next) {
    if ((LSA_HANDLE)cur == h && cur->Magic == LSA_SECRET_MAGIC) {
      return cur;
    }
  }
  return nullptr;
}

static PLSA_UNICODE_STRING dup_secret_bytes(const BYTE *data, USHORT len)
{
  if (!data) {
    return nullptr;
  }
  PLSA_UNICODE_STRING out = AdvAlloc(sizeof(*out) + len + sizeof(WCHAR));
  if (!out) {
    return nullptr;
  }
  BYTE *dst = (BYTE *)(out + 1);
  if (len) {
    memcpy(dst, data, len);
  }
  dst[len] = 0;
  dst[len + 1] = 0;
  out->Length = len;
  out->MaximumLength = len;
  out->Buffer = (PWSTR)dst;
  return out;
}

static LARGE_INTEGER lsa_now_time(void)
{
  FILETIME ft = {};
  GetSystemTimeAsFileTime(&ft);
  LARGE_INTEGER li;
  li.LowPart = ft.dwLowDateTime;
  li.HighPart = (LONG)ft.dwHighDateTime;
  return li;
}

static PUNICODE_STRING alloc_lsa_ustr(PCWSTR text)
{
  SIZE_T chars = wcslen(text);
  SIZE_T bytes = chars * sizeof(WCHAR);
  PUNICODE_STRING out =
    AdvAlloc(sizeof(UNICODE_STRING) + bytes + sizeof(WCHAR));
  if (!out) {
    return nullptr;
  }
  PWSTR dst = (PWSTR)(out + 1);
  memcpy(dst, text, bytes + sizeof(WCHAR));
  out->Length = (USHORT)bytes;
  out->MaximumLength = (USHORT)(bytes + sizeof(WCHAR));
  out->Buffer = dst;
  return out;
}

ADVAPI NTSTATUS WINAPI LsaGetUserName(
  PUNICODE_STRING *user_name, PUNICODE_STRING *domain_name)
{
  if (!user_name) {
    return STATUS_INVALID_PARAMETER;
  }
  *user_name = nullptr;
  if (domain_name) {
    *domain_name = nullptr;
  }

  WCHAR user[256] = {};
  DWORD ulen = RTL_NUMBER_OF(user);
  if (!GetUserNameW(user, &ulen)) {
    return STATUS_UNSUCCESSFUL;
  }

  PUNICODE_STRING u = alloc_lsa_ustr(user);
  if (!u) {
    return STATUS_NO_MEMORY;
  }

  if (domain_name) {
    WCHAR comp[256] = {};
    DWORD clen = RTL_NUMBER_OF(comp);
    if (!GetComputerNameW(comp, &clen)) {
      wcscpy(comp, L"WORKGROUP");
    }
    PUNICODE_STRING d = alloc_lsa_ustr(comp);
    if (!d) {
      LsaFreeMemory(u);
      return STATUS_NO_MEMORY;
    }
    *domain_name = d;
  }

  *user_name = u;
  return STATUS_SUCCESS;
}

static LSA_ACCOUNT_HANDLE *account_of(LSA_HANDLE h)
{
  LSA_ACCOUNT_HANDLE *a = h;
  return a && a->Signature == LSA_ACCOUNT_SIGNATURE ? a : nullptr;
}

static LSA_TRUST_HANDLE *trust_of(LSA_HANDLE h)
{
  LSA_TRUST_HANDLE *t = h;
  return t && t->Signature == LSA_TRUST_SIGNATURE ? t : nullptr;
}

static BOOL lsa_valid_any_handle(LSA_HANDLE h)
{
  return policy_of(h) || account_of(h) || trust_of(h);
}

static LSA_ACCOUNT_RECORD *find_account_locked(PSID sid)
{
  if (!sid || !AdvSidValid(sid)) {
    return nullptr;
  }
  for (LSA_ACCOUNT_RECORD *r = g_lsa_accounts; r; r = r->Next) {
    if (AdvSidEqual((const SID *)r->Sid, sid)) {
      return r;
    }
  }
  return nullptr;
}

static LSA_TRUST_RECORD *find_trust_by_sid_locked(PSID sid)
{
  if (!sid || !AdvSidValid(sid)) {
    return nullptr;
  }
  for (LSA_TRUST_RECORD *r = g_lsa_trusts; r; r = r->Next) {
    if (r->SidLen && AdvSidEqual((const SID *)r->Sid, sid)) {
      return r;
    }
  }
  return nullptr;
}

static LSA_TRUST_RECORD *find_trust_by_name_locked(PLSA_UNICODE_STRING name)
{
  if (!name || !name->Buffer || !name->Length) {
    return nullptr;
  }
  WCHAR buf[128];
  ULONG chars = name->Length / sizeof(WCHAR);
  if (chars >= RTL_NUMBER_OF(buf)) {
    return nullptr;
  }
  memcpy(buf, name->Buffer, chars * sizeof(WCHAR));
  buf[chars] = 0;
  for (LSA_TRUST_RECORD *r = g_lsa_trusts; r; r = r->Next) {
    if (!_wcsicmp(r->Name, buf) || !_wcsicmp(r->FlatName, buf)) {
      return r;
    }
  }
  return nullptr;
}

ADVAPI NTSTATUS WINAPI LsaOpenPolicySce(
  PLSA_UNICODE_STRING system, PLSA_OBJECT_ATTRIBUTES attributes,
  ACCESS_MASK access, PLSA_HANDLE handle)
{
  return LsaOpenPolicy(system, attributes, access, handle);
}

ADVAPI NTSTATUS WINAPI LsaLookupNames(
  LSA_HANDLE handle, ULONG count, PLSA_UNICODE_STRING names,
  LSA_REFERENCED_DOMAIN_LIST **domains, LSA_TRANSLATED_SID_V1 **sids)
{
  if (!domains || !sids) {
    return STATUS_INVALID_PARAMETER;
  }
  *domains = nullptr;
  *sids = nullptr;

  LSA_TRANSLATED_SID2 *sids2 = nullptr;
  NTSTATUS st = LsaLookupNames2(handle, 0, count, names, domains, &sids2);
  if (!NT_SUCCESS(st) && st != STATUS_SOME_NOT_MAPPED &&
      st != STATUS_NONE_MAPPED_) {
    return st;
  }

  LSA_TRANSLATED_SID_V1 *out = lsa_alloc((SIZE_T)count * sizeof(*out));
  if (!out) {
    LsaFreeMemory(*domains);
    LsaFreeMemory(sids2);
    *domains = nullptr;
    return STATUS_NO_MEMORY;
  }
  for (ULONG i = 0; i < count; i++) {
    out[i].Use = sids2[i].Use;
    out[i].DomainIndex = sids2[i].DomainIndex;
    out[i].RelativeId = 0;
    if (sids2[i].Sid && AdvSidValid(sids2[i].Sid)) {
      const SID *s = (const SID *)sids2[i].Sid;
      if (s->SubAuthorityCount > 0) {
        out[i].RelativeId = s->SubAuthority[s->SubAuthorityCount - 1];
      }
    }
  }
  LsaFreeMemory(sids2);
  *sids = out;
  return st;
}

ADVAPI NTSTATUS WINAPI LsaLookupPrivilegeValue(
  LSA_HANDLE handle, PLSA_UNICODE_STRING name, PLUID luid)
{
  if (!policy_of(handle)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!name || !name->Buffer || !luid) {
    return STATUS_INVALID_PARAMETER;
  }
  WCHAR buf[128];
  ULONG chars = name->Length / sizeof(WCHAR);
  if (!chars || chars >= RTL_NUMBER_OF(buf)) {
    return STATUS_NO_SUCH_PRIVILEGE;
  }
  memcpy(buf, name->Buffer, chars * sizeof(WCHAR));
  buf[chars] = 0;
  if (!LookupPrivilegeValueW(nullptr, buf, luid)) {
    return STATUS_NO_SUCH_PRIVILEGE;
  }
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaLookupPrivilegeName(
  LSA_HANDLE handle, PLUID luid, PLSA_UNICODE_STRING *name)
{
  if (!policy_of(handle)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!luid || !name) {
    return STATUS_INVALID_PARAMETER;
  }
  *name = nullptr;
  WCHAR buf[128];
  DWORD len = RTL_NUMBER_OF(buf);
  if (!LookupPrivilegeNameW(nullptr, luid, buf, &len)) {
    return STATUS_NO_SUCH_PRIVILEGE;
  }
  PUNICODE_STRING out = alloc_lsa_ustr(buf);
  if (!out) {
    return STATUS_NO_MEMORY;
  }
  *name = out;
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaLookupPrivilegeDisplayName(
  LSA_HANDLE handle, PLSA_UNICODE_STRING name,
  PLSA_UNICODE_STRING *display_name, PSHORT language)
{
  if (!policy_of(handle)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!name || !name->Buffer || !display_name) {
    return STATUS_INVALID_PARAMETER;
  }
  *display_name = nullptr;
  WCHAR nbuf[128], dbuf[260];
  ULONG chars = name->Length / sizeof(WCHAR);
  if (!chars || chars >= RTL_NUMBER_OF(nbuf)) {
    return STATUS_NO_SUCH_PRIVILEGE;
  }
  memcpy(nbuf, name->Buffer, chars * sizeof(WCHAR));
  nbuf[chars] = 0;
  DWORD dlen = RTL_NUMBER_OF(dbuf), lang = 0;
  if (!LookupPrivilegeDisplayNameW(nullptr, nbuf, dbuf, &dlen, &lang)) {
    return STATUS_NO_SUCH_PRIVILEGE;
  }
  PUNICODE_STRING out = alloc_lsa_ustr(dbuf);
  if (!out) {
    return STATUS_NO_MEMORY;
  }
  if (language) {
    *language = (SHORT)lang;
  }
  *display_name = out;
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaEnumeratePrivileges(
  LSA_HANDLE handle, PULONG enum_ctx, PVOID *buffer, ULONG max_len,
  PULONG count)
{
  (void)max_len;
  if (!policy_of(handle)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!enum_ctx || !buffer || !count) {
    return STATUS_INVALID_PARAMETER;
  }
  *buffer = nullptr;
  *count = 0;

  if (*enum_ctx >= 36) {
    return STATUS_NO_MORE_ENTRIES;
  }

  WCHAR names[36][64];
  LUID luids[36];
  ULONG found = 0;
  SIZE_T str_bytes = 0;
  ULONG start = *enum_ctx < 2 ? 2 : *enum_ctx;
  for (ULONG id = start; id <= 35 && found < 36; id++) {
    LUID l = {id, 0};
    DWORD nlen = RTL_NUMBER_OF(names[found]);
    if (LookupPrivilegeNameW(nullptr, &l, names[found], &nlen)) {
      luids[found] = l;
      str_bytes += align4((wcslen(names[found]) + 1) * sizeof(WCHAR));
      found++;
    }
  }
  *enum_ctx = 36;
  if (!found) {
    return STATUS_NO_MORE_ENTRIES;
  }
  POLICY_PRIVILEGE_DEF_RAW *out =
    lsa_alloc(found * sizeof(*out) + str_bytes);
  if (!out) {
    return STATUS_NO_MEMORY;
  }
  BYTE *at = (BYTE *)(out + found);
  for (ULONG i = 0; i < found; i++) {
    put_string(&out[i].Name, &at, names[i]);
    out[i].LocalValue = luids[i];
  }
  *buffer = out;
  *count = found;
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaManageSidNameMapping(
  ULONG operation, PVOID input, PVOID *output)
{
  return LsaLookupManageSidNameMapping(operation, input, output);
}

ADVAPI NTSTATUS WINAPI LsaCreateAccount(
  LSA_HANDLE policy, PSID sid, ACCESS_MASK access, PLSA_HANDLE acct_handle)
{
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!sid || !AdvSidValid(sid) || !acct_handle) {
    return STATUS_INVALID_PARAMETER;
  }
  *acct_handle = nullptr;

  AcquireSRWLockExclusive(&g_lsa_state_lock);
  if (find_account_locked(sid)) {
    ReleaseSRWLockExclusive(&g_lsa_state_lock);
    return STATUS_OBJECT_NAME_COLLISION;
  }
  LSA_ACCOUNT_RECORD *rec = AdvAllocZero(sizeof(*rec));
  LSA_ACCOUNT_HANDLE *h = AdvAllocZero(sizeof(*h));
  if (!rec || !h) {
    ReleaseSRWLockExclusive(&g_lsa_state_lock);
    AdvFree(rec);
    AdvFree(h);
    return STATUS_NO_MEMORY;
  }
  rec->SidLen = AdvSidLength(sid);
  memcpy(rec->Sid, sid, rec->SidLen);
  rec->Next = g_lsa_accounts;
  g_lsa_accounts = rec;

  h->Signature = LSA_ACCOUNT_SIGNATURE;
  h->Access = access;
  h->Record = rec;
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  *acct_handle = h;
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaOpenAccount(
  LSA_HANDLE policy, PSID sid, ACCESS_MASK access, PLSA_HANDLE acct_handle)
{
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!sid || !AdvSidValid(sid) || !acct_handle) {
    return STATUS_INVALID_PARAMETER;
  }
  *acct_handle = nullptr;

  AcquireSRWLockExclusive(&g_lsa_state_lock);
  LSA_ACCOUNT_RECORD *rec = find_account_locked(sid);
  if (!rec) {
    ReleaseSRWLockExclusive(&g_lsa_state_lock);
    return STATUS_OBJECT_NAME_NOT_FOUND;
  }
  LSA_ACCOUNT_HANDLE *h = AdvAllocZero(sizeof(*h));
  if (!h) {
    ReleaseSRWLockExclusive(&g_lsa_state_lock);
    return STATUS_NO_MEMORY;
  }
  h->Signature = LSA_ACCOUNT_SIGNATURE;
  h->Access = access;
  h->Record = rec;
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  *acct_handle = h;
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaEnumerateAccounts(
  LSA_HANDLE policy, PULONG enum_ctx, PVOID *buffer, ULONG max_len,
  PULONG count)
{
  (void)max_len;
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!enum_ctx || !buffer || !count) {
    return STATUS_INVALID_PARAMETER;
  }
  *buffer = nullptr;
  *count = 0;

  AcquireSRWLockShared(&g_lsa_state_lock);
  ULONG total = 0;
  SIZE_T sid_bytes = 0;
  for (LSA_ACCOUNT_RECORD *r = g_lsa_accounts; r; r = r->Next) {
    if (total >= *enum_ctx) {
      sid_bytes += align4(r->SidLen);
    }
    total++;
  }
  if (*enum_ctx >= total) {
    ReleaseSRWLockShared(&g_lsa_state_lock);
    return STATUS_NO_MORE_ENTRIES;
  }
  ULONG n = total - *enum_ctx;
  PSID *out = lsa_alloc(n * sizeof(PSID) + sid_bytes);
  if (!out) {
    ReleaseSRWLockShared(&g_lsa_state_lock);
    return STATUS_NO_MEMORY;
  }
  BYTE *at = (BYTE *)(out + n);
  ULONG idx = 0, out_i = 0;
  for (LSA_ACCOUNT_RECORD *r = g_lsa_accounts; r; r = r->Next, idx++) {
    if (idx < *enum_ctx) {
      continue;
    }
    memcpy(at, r->Sid, r->SidLen);
    out[out_i++] = at;
    at += align4(r->SidLen);
  }
  *enum_ctx = total;
  ReleaseSRWLockShared(&g_lsa_state_lock);
  *buffer = out;
  *count = out_i;
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaAddPrivilegesToAccount(
  LSA_HANDLE acct_handle, PPRIVILEGE_SET privs)
{
  LSA_ACCOUNT_HANDLE *h = account_of(acct_handle);
  if (!h) {
    return STATUS_INVALID_HANDLE;
  }
  if (!privs) {
    return STATUS_INVALID_PARAMETER;
  }
  AcquireSRWLockExclusive(&g_lsa_state_lock);
  LSA_ACCOUNT_RECORD *rec = h->Record;
  for (DWORD i = 0; i < privs->PrivilegeCount; i++) {
    BOOL exists = FALSE;
    for (ULONG j = 0; j < rec->PrivCount; j++) {
      if (rec->Privs[j].Luid.LowPart == privs->Privilege[i].Luid.LowPart &&
          rec->Privs[j].Luid.HighPart == privs->Privilege[i].Luid.HighPart) {
        rec->Privs[j].Attributes = privs->Privilege[i].Attributes;
        exists = TRUE;
        break;
      }
    }
    if (!exists && rec->PrivCount < RTL_NUMBER_OF(rec->Privs)) {
      rec->Privs[rec->PrivCount++] = privs->Privilege[i];
    }
  }
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaRemovePrivilegesFromAccount(
  LSA_HANDLE acct_handle, BOOLEAN all_privs, PPRIVILEGE_SET privs)
{
  LSA_ACCOUNT_HANDLE *h = account_of(acct_handle);
  if (!h) {
    return STATUS_INVALID_HANDLE;
  }
  if (!all_privs && !privs) {
    return STATUS_INVALID_PARAMETER;
  }
  AcquireSRWLockExclusive(&g_lsa_state_lock);
  LSA_ACCOUNT_RECORD *rec = h->Record;
  if (all_privs) {
    rec->PrivCount = 0;
  }
  else {
    for (DWORD i = 0; i < privs->PrivilegeCount; i++) {
      for (ULONG j = 0; j < rec->PrivCount; j++) {
        if (rec->Privs[j].Luid.LowPart == privs->Privilege[i].Luid.LowPart &&
            rec->Privs[j].Luid.HighPart == privs->Privilege[i].Luid.HighPart) {
          rec->Privs[j] = rec->Privs[--rec->PrivCount];
          break;
        }
      }
    }
  }
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaEnumeratePrivilegesOfAccount(
  LSA_HANDLE acct_handle, PPRIVILEGE_SET *privs)
{
  LSA_ACCOUNT_HANDLE *h = account_of(acct_handle);
  if (!h) {
    return STATUS_INVALID_HANDLE;
  }
  if (!privs) {
    return STATUS_INVALID_PARAMETER;
  }
  *privs = nullptr;
  AcquireSRWLockShared(&g_lsa_state_lock);
  LSA_ACCOUNT_RECORD *rec = h->Record;
  SIZE_T sz = FIELD_OFFSET(PRIVILEGE_SET, Privilege) +
              (rec->PrivCount ? rec->PrivCount : 1) *
                sizeof(LUID_AND_ATTRIBUTES);
  PPRIVILEGE_SET out = lsa_alloc(sz);
  if (!out) {
    ReleaseSRWLockShared(&g_lsa_state_lock);
    return STATUS_NO_MEMORY;
  }
  out->PrivilegeCount = rec->PrivCount;
  out->Control = 0;
  for (ULONG i = 0; i < rec->PrivCount; i++) {
    out->Privilege[i] = rec->Privs[i];
  }
  ReleaseSRWLockShared(&g_lsa_state_lock);
  *privs = out;
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaGetSystemAccessAccount(
  LSA_HANDLE acct_handle, PULONG access)
{
  LSA_ACCOUNT_HANDLE *h = account_of(acct_handle);
  if (!h) {
    return STATUS_INVALID_HANDLE;
  }
  if (!access) {
    return STATUS_INVALID_PARAMETER;
  }
  AcquireSRWLockShared(&g_lsa_state_lock);
  *access = h->Record->SystemAccess;
  ReleaseSRWLockShared(&g_lsa_state_lock);
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaSetSystemAccessAccount(
  LSA_HANDLE acct_handle, ULONG access)
{
  LSA_ACCOUNT_HANDLE *h = account_of(acct_handle);
  if (!h) {
    return STATUS_INVALID_HANDLE;
  }
  AcquireSRWLockExclusive(&g_lsa_state_lock);
  h->Record->SystemAccess = access;
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaGetQuotasForAccount(
  LSA_HANDLE acct_handle, LSA_QUOTA_LIMITS_RAW *quotas)
{
  LSA_ACCOUNT_HANDLE *h = account_of(acct_handle);
  if (!h) {
    return STATUS_INVALID_HANDLE;
  }
  if (!quotas) {
    return STATUS_INVALID_PARAMETER;
  }
  AcquireSRWLockShared(&g_lsa_state_lock);
  *quotas = h->Record->Quotas;
  ReleaseSRWLockShared(&g_lsa_state_lock);
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaSetQuotasForAccount(
  LSA_HANDLE acct_handle, const LSA_QUOTA_LIMITS_RAW *quotas)
{
  LSA_ACCOUNT_HANDLE *h = account_of(acct_handle);
  if (!h) {
    return STATUS_INVALID_HANDLE;
  }
  if (!quotas) {
    return STATUS_INVALID_PARAMETER;
  }
  AcquireSRWLockExclusive(&g_lsa_state_lock);
  h->Record->Quotas = *quotas;
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  return STATUS_SUCCESS;
}

static void copy_lsa_ustr_to_buf(
  const LSA_UNICODE_STRING *src, WCHAR *dst, SIZE_T cap)
{
  if (!src || !src->Buffer || !src->Length) {
    dst[0] = 0;
    return;
  }
  SIZE_T chars = src->Length / sizeof(WCHAR);
  if (chars >= cap) {
    chars = cap - 1;
  }
  memcpy(dst, src->Buffer, chars * sizeof(WCHAR));
  dst[chars] = 0;
}

ADVAPI NTSTATUS WINAPI LsaCreateTrustedDomain(
  LSA_HANDLE policy, const LSA_TRUST_INFORMATION *trust_info,
  ACCESS_MASK access, PLSA_HANDLE trust_handle)
{
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!trust_info || !trust_handle || !trust_info->Sid ||
      !AdvSidValid(trust_info->Sid)) {
    return STATUS_INVALID_PARAMETER;
  }
  *trust_handle = nullptr;

  AcquireSRWLockExclusive(&g_lsa_state_lock);
  if (find_trust_by_sid_locked(trust_info->Sid)) {
    ReleaseSRWLockExclusive(&g_lsa_state_lock);
    return STATUS_OBJECT_NAME_COLLISION;
  }
  LSA_TRUST_RECORD *rec = AdvAllocZero(sizeof(*rec));
  LSA_TRUST_HANDLE *h = AdvAllocZero(sizeof(*h));
  if (!rec || !h) {
    ReleaseSRWLockExclusive(&g_lsa_state_lock);
    AdvFree(rec);
    AdvFree(h);
    return STATUS_NO_MEMORY;
  }
  copy_lsa_ustr_to_buf(&trust_info->Name, rec->Name, RTL_NUMBER_OF(rec->Name));
  copy_lsa_ustr_to_buf(
    &trust_info->Name, rec->FlatName, RTL_NUMBER_OF(rec->FlatName));
  rec->SidLen = AdvSidLength(trust_info->Sid);
  memcpy(rec->Sid, trust_info->Sid, rec->SidLen);
  rec->TrustDirection = 3;
  rec->TrustType = 2;
  rec->Next = g_lsa_trusts;
  g_lsa_trusts = rec;

  h->Signature = LSA_TRUST_SIGNATURE;
  h->Access = access;
  h->Record = rec;
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  *trust_handle = h;
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaCreateTrustedDomainEx(
  LSA_HANDLE policy, const LSA_TRUST_INFO_EX_RAW *trust_info, PVOID auth_info,
  ACCESS_MASK access, PLSA_HANDLE trust_handle)
{
  (void)auth_info;
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!trust_info || !trust_handle) {
    return STATUS_INVALID_PARAMETER;
  }
  *trust_handle = nullptr;

  AcquireSRWLockExclusive(&g_lsa_state_lock);
  if ((trust_info->Sid && find_trust_by_sid_locked(trust_info->Sid)) ||
      find_trust_by_name_locked((PLSA_UNICODE_STRING)&trust_info->Name)) {
    ReleaseSRWLockExclusive(&g_lsa_state_lock);
    return STATUS_OBJECT_NAME_COLLISION;
  }
  LSA_TRUST_RECORD *rec = AdvAllocZero(sizeof(*rec));
  LSA_TRUST_HANDLE *h = AdvAllocZero(sizeof(*h));
  if (!rec || !h) {
    ReleaseSRWLockExclusive(&g_lsa_state_lock);
    AdvFree(rec);
    AdvFree(h);
    return STATUS_NO_MEMORY;
  }
  copy_lsa_ustr_to_buf(&trust_info->Name, rec->Name, RTL_NUMBER_OF(rec->Name));
  copy_lsa_ustr_to_buf(
    &trust_info->FlatName, rec->FlatName, RTL_NUMBER_OF(rec->FlatName));
  if (trust_info->Sid && AdvSidValid(trust_info->Sid)) {
    rec->SidLen = AdvSidLength(trust_info->Sid);
    memcpy(rec->Sid, trust_info->Sid, rec->SidLen);
  }
  rec->TrustDirection = trust_info->TrustDirection;
  rec->TrustType = trust_info->TrustType;
  rec->TrustAttributes = trust_info->TrustAttributes;
  rec->Next = g_lsa_trusts;
  g_lsa_trusts = rec;

  h->Signature = LSA_TRUST_SIGNATURE;
  h->Access = access;
  h->Record = rec;
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  *trust_handle = h;
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaOpenTrustedDomain(
  LSA_HANDLE policy, PSID sid, ACCESS_MASK access, PLSA_HANDLE trust_handle)
{
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!sid || !AdvSidValid(sid) || !trust_handle) {
    return STATUS_INVALID_PARAMETER;
  }
  *trust_handle = nullptr;
  AcquireSRWLockShared(&g_lsa_state_lock);
  LSA_TRUST_RECORD *rec = find_trust_by_sid_locked(sid);
  if (!rec) {
    ReleaseSRWLockShared(&g_lsa_state_lock);
    return STATUS_OBJECT_NAME_NOT_FOUND;
  }
  LSA_TRUST_HANDLE *h = AdvAllocZero(sizeof(*h));
  if (!h) {
    ReleaseSRWLockShared(&g_lsa_state_lock);
    return STATUS_NO_MEMORY;
  }
  h->Signature = LSA_TRUST_SIGNATURE;
  h->Access = access;
  h->Record = rec;
  ReleaseSRWLockShared(&g_lsa_state_lock);
  *trust_handle = h;
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaOpenTrustedDomainByName(
  LSA_HANDLE policy, PLSA_UNICODE_STRING name, ACCESS_MASK access,
  PLSA_HANDLE trust_handle)
{
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!name || !trust_handle) {
    return STATUS_INVALID_PARAMETER;
  }
  *trust_handle = nullptr;
  AcquireSRWLockShared(&g_lsa_state_lock);
  LSA_TRUST_RECORD *rec = find_trust_by_name_locked(name);
  if (!rec) {
    ReleaseSRWLockShared(&g_lsa_state_lock);
    return STATUS_OBJECT_NAME_NOT_FOUND;
  }
  LSA_TRUST_HANDLE *h = AdvAllocZero(sizeof(*h));
  if (!h) {
    ReleaseSRWLockShared(&g_lsa_state_lock);
    return STATUS_NO_MEMORY;
  }
  h->Signature = LSA_TRUST_SIGNATURE;
  h->Access = access;
  h->Record = rec;
  ReleaseSRWLockShared(&g_lsa_state_lock);
  *trust_handle = h;
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaDeleteTrustedDomain(LSA_HANDLE policy, PSID sid)
{
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!sid || !AdvSidValid(sid)) {
    return STATUS_INVALID_PARAMETER;
  }
  AcquireSRWLockExclusive(&g_lsa_state_lock);
  LSA_TRUST_RECORD **link = &g_lsa_trusts;
  while (*link && !((*link)->SidLen &&
                    AdvSidEqual((const SID *)(*link)->Sid, sid))) {
    link = &(*link)->Next;
  }
  LSA_TRUST_RECORD *rm = *link;
  if (rm) {
    *link = rm->Next;
  }
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  if (!rm) {
    return STATUS_OBJECT_NAME_NOT_FOUND;
  }
  AdvFree(rm);
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaEnumerateTrustedDomainsEx(
  LSA_HANDLE policy, PULONG enum_ctx, PVOID *buffer, ULONG max_len,
  PULONG count)
{
  (void)max_len;
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!enum_ctx || !buffer || !count) {
    return STATUS_INVALID_PARAMETER;
  }
  *buffer = nullptr;
  *count = 0;

  AcquireSRWLockShared(&g_lsa_state_lock);
  ULONG total = 0;
  SIZE_T extra = 0;
  for (LSA_TRUST_RECORD *r = g_lsa_trusts; r; r = r->Next) {
    if (total >= *enum_ctx) {
      extra += align4((wcslen(r->Name) + 1) * sizeof(WCHAR));
      extra += align4((wcslen(r->FlatName) + 1) * sizeof(WCHAR));
      extra += align4(r->SidLen);
    }
    total++;
  }
  if (*enum_ctx >= total) {
    ReleaseSRWLockShared(&g_lsa_state_lock);
    return STATUS_NO_MORE_ENTRIES;
  }
  ULONG n = total - *enum_ctx;
  LSA_TRUST_INFO_EX_RAW *out = lsa_alloc(n * sizeof(*out) + extra);
  if (!out) {
    ReleaseSRWLockShared(&g_lsa_state_lock);
    return STATUS_NO_MEMORY;
  }
  BYTE *at = (BYTE *)(out + n);
  ULONG idx = 0, out_i = 0;
  for (LSA_TRUST_RECORD *r = g_lsa_trusts; r; r = r->Next, idx++) {
    if (idx < *enum_ctx) {
      continue;
    }
    put_string(&out[out_i].Name, &at, r->Name);
    put_string(&out[out_i].FlatName, &at, r->FlatName);
    if (r->SidLen) {
      memcpy(at, r->Sid, r->SidLen);
      out[out_i].Sid = at;
      at += align4(r->SidLen);
    }
    out[out_i].TrustDirection = r->TrustDirection;
    out[out_i].TrustType = r->TrustType;
    out[out_i].TrustAttributes = r->TrustAttributes;
    out_i++;
  }
  *enum_ctx = total;
  ReleaseSRWLockShared(&g_lsa_state_lock);
  *buffer = out;
  *count = out_i;
  return STATUS_SUCCESS;
}

static NTSTATUS query_trust_info_rec(
  const LSA_TRUST_RECORD *rec, ULONG info_class, PVOID *buffer)
{
  *buffer = nullptr;
  if (info_class == 1) {
    SIZE_T sz = sizeof(LSA_UNICODE_STRING) +
                align4((wcslen(rec->Name) + 1) * sizeof(WCHAR));
    LSA_UNICODE_STRING *u = lsa_alloc(sz);
    if (!u) {
      return STATUS_NO_MEMORY;
    }
    BYTE *at = (BYTE *)(u + 1);
    put_string(u, &at, rec->Name);
    *buffer = u;
    return STATUS_SUCCESS;
  }
  if (info_class == 3) {
    PULONG p = lsa_alloc(sizeof(ULONG));
    if (!p) {
      return STATUS_NO_MEMORY;
    }
    *p = rec->PosixOffset;
    *buffer = p;
    return STATUS_SUCCESS;
  }
  if (info_class == 6) {
    SIZE_T sz = sizeof(LSA_TRUST_INFO_EX_RAW) +
                align4((wcslen(rec->Name) + 1) * sizeof(WCHAR)) +
                align4((wcslen(rec->FlatName) + 1) * sizeof(WCHAR)) +
                align4(rec->SidLen);
    LSA_TRUST_INFO_EX_RAW *out = lsa_alloc(sz);
    if (!out) {
      return STATUS_NO_MEMORY;
    }
    BYTE *at = (BYTE *)(out + 1);
    put_string(&out->Name, &at, rec->Name);
    put_string(&out->FlatName, &at, rec->FlatName);
    if (rec->SidLen) {
      memcpy(at, rec->Sid, rec->SidLen);
      out->Sid = at;
    }
    out->TrustDirection = rec->TrustDirection;
    out->TrustType = rec->TrustType;
    out->TrustAttributes = rec->TrustAttributes;
    *buffer = out;
    return STATUS_SUCCESS;
  }
  return STATUS_INVALID_INFO_CLASS;
}

static NTSTATUS set_trust_info_rec(
  LSA_TRUST_RECORD *rec, ULONG info_class, PVOID buffer)
{
  if (!buffer) {
    return STATUS_INVALID_PARAMETER;
  }
  if (info_class == 3) {
    rec->PosixOffset = *(const ULONG *)buffer;
    return STATUS_SUCCESS;
  }
  if (info_class == 6) {
    const LSA_TRUST_INFO_EX_RAW *in = (const LSA_TRUST_INFO_EX_RAW *)buffer;
    rec->TrustDirection = in->TrustDirection;
    rec->TrustType = in->TrustType;
    rec->TrustAttributes = in->TrustAttributes;
    return STATUS_SUCCESS;
  }
  return STATUS_INVALID_INFO_CLASS;
}

ADVAPI NTSTATUS WINAPI LsaQueryInfoTrustedDomain(
  LSA_HANDLE trust_handle, ULONG info_class, PVOID *buffer)
{
  LSA_TRUST_HANDLE *h = trust_of(trust_handle);
  if (!h) {
    return STATUS_INVALID_HANDLE;
  }
  if (!buffer) {
    return STATUS_INVALID_PARAMETER;
  }
  AcquireSRWLockShared(&g_lsa_state_lock);
  NTSTATUS st = query_trust_info_rec(h->Record, info_class, buffer);
  ReleaseSRWLockShared(&g_lsa_state_lock);
  return st;
}

ADVAPI NTSTATUS WINAPI LsaSetInformationTrustedDomain(
  LSA_HANDLE trust_handle, ULONG info_class, PVOID buffer)
{
  LSA_TRUST_HANDLE *h = trust_of(trust_handle);
  if (!h) {
    return STATUS_INVALID_HANDLE;
  }
  AcquireSRWLockExclusive(&g_lsa_state_lock);
  NTSTATUS st = set_trust_info_rec(h->Record, info_class, buffer);
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  return st;
}

ADVAPI NTSTATUS WINAPI LsaQueryTrustedDomainInfo(
  LSA_HANDLE policy, PSID sid, ULONG info_class, PVOID *buffer)
{
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!sid || !buffer) {
    return STATUS_INVALID_PARAMETER;
  }
  AcquireSRWLockShared(&g_lsa_state_lock);
  LSA_TRUST_RECORD *rec = find_trust_by_sid_locked(sid);
  NTSTATUS st = rec ? query_trust_info_rec(rec, info_class, buffer)
                    : STATUS_OBJECT_NAME_NOT_FOUND;
  ReleaseSRWLockShared(&g_lsa_state_lock);
  return st;
}

ADVAPI NTSTATUS WINAPI LsaSetTrustedDomainInformation(
  LSA_HANDLE policy, PSID sid, ULONG info_class, PVOID buffer)
{
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!sid || !buffer) {
    return STATUS_INVALID_PARAMETER;
  }
  AcquireSRWLockExclusive(&g_lsa_state_lock);
  LSA_TRUST_RECORD *rec = find_trust_by_sid_locked(sid);
  NTSTATUS st = rec ? set_trust_info_rec(rec, info_class, buffer)
                    : STATUS_OBJECT_NAME_NOT_FOUND;
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  return st;
}

ADVAPI NTSTATUS WINAPI LsaQueryTrustedDomainInfoByName(
  LSA_HANDLE policy, PLSA_UNICODE_STRING name, ULONG info_class, PVOID *buffer)
{
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!name || !buffer) {
    return STATUS_INVALID_PARAMETER;
  }
  AcquireSRWLockShared(&g_lsa_state_lock);
  LSA_TRUST_RECORD *rec = find_trust_by_name_locked(name);
  NTSTATUS st = rec ? query_trust_info_rec(rec, info_class, buffer)
                    : STATUS_OBJECT_NAME_NOT_FOUND;
  ReleaseSRWLockShared(&g_lsa_state_lock);
  return st;
}

ADVAPI NTSTATUS WINAPI LsaSetTrustedDomainInfoByName(
  LSA_HANDLE policy, PLSA_UNICODE_STRING name, ULONG info_class, PVOID buffer)
{
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!name || !buffer) {
    return STATUS_INVALID_PARAMETER;
  }
  AcquireSRWLockExclusive(&g_lsa_state_lock);
  LSA_TRUST_RECORD *rec = find_trust_by_name_locked(name);
  NTSTATUS st = rec ? set_trust_info_rec(rec, info_class, buffer)
                    : STATUS_OBJECT_NAME_NOT_FOUND;
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  return st;
}

ADVAPI NTSTATUS WINAPI LsaQueryForestTrustInformation(
  LSA_HANDLE policy, PLSA_UNICODE_STRING name, PVOID *ft_info)
{
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!name || !ft_info) {
    return STATUS_INVALID_PARAMETER;
  }
  *ft_info = nullptr;
  AcquireSRWLockShared(&g_lsa_state_lock);
  BOOL found = find_trust_by_name_locked(name) != nullptr;
  ReleaseSRWLockShared(&g_lsa_state_lock);
  return found ? STATUS_NOT_FOUND : STATUS_OBJECT_NAME_NOT_FOUND;
}

ADVAPI NTSTATUS WINAPI LsaQueryForestTrustInformation2(
  LSA_HANDLE policy, PLSA_UNICODE_STRING name, ULONG type, PVOID *ft_info)
{
  (void)type;
  return LsaQueryForestTrustInformation(policy, name, ft_info);
}

ADVAPI NTSTATUS WINAPI LsaSetForestTrustInformation(
  LSA_HANDLE policy, PLSA_UNICODE_STRING name, PVOID ft_info,
  BOOLEAN check_only, PVOID *collisions)
{
  (void)check_only;
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!name || !ft_info) {
    return STATUS_INVALID_PARAMETER;
  }
  if (collisions) {
    *collisions = nullptr;
  }
  AcquireSRWLockShared(&g_lsa_state_lock);
  BOOL found = find_trust_by_name_locked(name) != nullptr;
  ReleaseSRWLockShared(&g_lsa_state_lock);
  return found ? STATUS_SUCCESS : STATUS_OBJECT_NAME_NOT_FOUND;
}

ADVAPI NTSTATUS WINAPI LsaSetForestTrustInformation2(
  LSA_HANDLE policy, PLSA_UNICODE_STRING name, ULONG type, PVOID ft_info,
  BOOLEAN check_only, PVOID *collisions)
{
  (void)type;
  return LsaSetForestTrustInformation(
    policy, name, ft_info, check_only, collisions);
}

ADVAPI NTSTATUS WINAPI LsaQueryDomainInformationPolicy(
  LSA_HANDLE policy, ULONG info_class, PVOID *buffer)
{
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!buffer) {
    return STATUS_INVALID_PARAMETER;
  }
  *buffer = nullptr;
  if (info_class == 3) {
    LSA_KERB_TICKET_INFO_RAW *out = lsa_alloc(sizeof(*out));
    if (!out) {
      return STATUS_NO_MEMORY;
    }
    AcquireSRWLockShared(&g_lsa_state_lock);
    *out = g_lsa_kerb_info;
    ReleaseSRWLockShared(&g_lsa_state_lock);
    *buffer = out;
    return STATUS_SUCCESS;
  }
  if (info_class == 2) {
    return STATUS_OBJECT_NAME_NOT_FOUND;
  }
  return STATUS_INVALID_INFO_CLASS;
}

ADVAPI NTSTATUS WINAPI LsaSetDomainInformationPolicy(
  LSA_HANDLE policy, ULONG info_class, PVOID buffer)
{
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!buffer) {
    return STATUS_INVALID_PARAMETER;
  }
  if (info_class == 3) {
    AcquireSRWLockExclusive(&g_lsa_state_lock);
    g_lsa_kerb_info = *(const LSA_KERB_TICKET_INFO_RAW *)buffer;
    ReleaseSRWLockExclusive(&g_lsa_state_lock);
    return STATUS_SUCCESS;
  }
  return STATUS_INVALID_INFO_CLASS;
}

ADVAPI NTSTATUS WINAPI LsaQuerySecurityObject(
  LSA_HANDLE obj, SECURITY_INFORMATION info, PSECURITY_DESCRIPTOR *sd)
{
  if (!lsa_valid_any_handle(obj)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!sd) {
    return STATUS_INVALID_PARAMETER;
  }
  *sd = nullptr;

  BYTE admin_sid[SECURITY_MAX_SID_SIZE];
  AdvMakeSid(admin_sid, 5, 2, 32, 544);
  SECURITY_DESCRIPTOR abs_sd;
  InitializeSecurityDescriptor(&abs_sd, SECURITY_DESCRIPTOR_REVISION);
  if (info & OWNER_SECURITY_INFORMATION) {
    SetSecurityDescriptorOwner(&abs_sd, admin_sid, FALSE);
  }
  if (info & GROUP_SECURITY_INFORMATION) {
    SetSecurityDescriptorGroup(&abs_sd, admin_sid, FALSE);
  }
  if (info & DACL_SECURITY_INFORMATION) {
    SetSecurityDescriptorDacl(&abs_sd, TRUE, nullptr, FALSE);
  }
  DWORD len = 0;
  MakeSelfRelativeSD(&abs_sd, nullptr, &len);
  if (!len) {
    return STATUS_UNSUCCESSFUL;
  }
  PSECURITY_DESCRIPTOR out = lsa_alloc(len);
  if (!out) {
    return STATUS_NO_MEMORY;
  }
  if (!MakeSelfRelativeSD(&abs_sd, out, &len)) {
    AdvFree(out);
    return STATUS_UNSUCCESSFUL;
  }
  *sd = out;
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaSetSecurityObject(
  LSA_HANDLE obj, SECURITY_INFORMATION info, PSECURITY_DESCRIPTOR sd)
{
  (void)info;
  if (!lsa_valid_any_handle(obj)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!sd) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaClearAuditLog(LSA_HANDLE policy)
{
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  if (!is_administrator()) {
    return STATUS_ACCESS_DENIED;
  }
  AcquireSRWLockExclusive(&g_lsa_state_lock);
  g_lsa_kerb_info.Reserved.QuadPart++;
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaQueryCAPs(
  PSID *cap_ids, ULONG cap_id_count, PVOID *caps, PULONG cap_count)
{
  if (!caps || !cap_count || (cap_id_count && !cap_ids)) {
    return STATUS_INVALID_PARAMETER;
  }
  *caps = nullptr;
  *cap_count = 0;
  AcquireSRWLockShared(&g_lsa_state_lock);
  ULONG matched = 0;
  for (DWORD i = 0; i < LSA_MAX_CAPS; i++) {
    if (!g_lsa_caps[i].Active) {
      continue;
    }
    if (!cap_id_count) {
      matched++;
    }
    else {
      for (ULONG j = 0; j < cap_id_count; j++) {
        if (cap_ids[j] &&
            AdvSidEqual((const SID *)g_lsa_caps[i].Sid, cap_ids[j])) {
          matched++;
          break;
        }
      }
    }
  }
  ReleaseSRWLockShared(&g_lsa_state_lock);
  *cap_count = matched;
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaSetCAPs(PVOID caps, ULONG cap_count, ULONG flags)
{
  (void)flags;
  if (cap_count && !caps) {
    return STATUS_INVALID_PARAMETER;
  }
  if (!is_administrator()) {
    return STATUS_ACCESS_DENIED;
  }
  AcquireSRWLockExclusive(&g_lsa_state_lock);
  if (!cap_count) {
    memset(g_lsa_caps, 0, sizeof(g_lsa_caps));
  }
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaGetAppliedCAPIDs(
  PLSA_UNICODE_STRING system, PSID **cap_ids, PULONG count)
{
  if (!cap_ids || !count) {
    return STATUS_INVALID_PARAMETER;
  }
  *cap_ids = nullptr;
  *count = 0;
  if (system && system->Buffer && system->Length) {
    WCHAR name[260];
    copy_lsa_ustr_to_buf(system, name, RTL_NUMBER_OF(name));
    if (!AdvIsLocalSystem(name)) {
      return STATUS_RPC_SERVER_UNAVAILABLE_;
    }
  }
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaGetRemoteUserName(
  PLSA_UNICODE_STRING system, PUNICODE_STRING *user, PUNICODE_STRING *domain)
{
  if (system && system->Buffer && system->Length) {
    WCHAR name[260];
    copy_lsa_ustr_to_buf(system, name, RTL_NUMBER_OF(name));
    if (!AdvIsLocalSystem(name)) {
      return STATUS_RPC_SERVER_UNAVAILABLE_;
    }
  }
  return LsaGetUserName(user, domain);
}

ADVAPI NTSTATUS WINAPI LsaConfigureAutoLogonCredentials(void)
{
  if (!is_administrator()) {
    return STATUS_ACCESS_DENIED;
  }
  HKEY key = nullptr;
  if (RegOpenKeyExW(
        HKEY_LOCAL_MACHINE,
        L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", 0,
        KEY_READ, &key) == ERROR_SUCCESS) {
    RegCloseKey(key);
  }
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaDisableUserArso(PSID user_sid)
{
  if (user_sid && !AdvSidValid(user_sid)) {
    return STATUS_INVALID_SID;
  }
  AcquireSRWLockExclusive(&g_lsa_state_lock);
  g_lsa_arso_enabled = FALSE;
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaEnableUserArso(PSID user_sid)
{
  if (user_sid && !AdvSidValid(user_sid)) {
    return STATUS_INVALID_SID;
  }
  AcquireSRWLockExclusive(&g_lsa_state_lock);
  g_lsa_arso_enabled = TRUE;
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaIsUserArsoAllowed(PBOOLEAN allowed)
{
  if (!allowed) {
    return STATUS_INVALID_PARAMETER;
  }
  *allowed = TRUE;
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaIsUserArsoEnabled(PSID user_sid, PBOOLEAN enabled)
{
  if (!enabled) {
    return STATUS_INVALID_PARAMETER;
  }
  if (user_sid && !AdvSidValid(user_sid)) {
    return STATUS_INVALID_SID;
  }
  AcquireSRWLockShared(&g_lsa_state_lock);
  *enabled = g_lsa_arso_enabled;
  ReleaseSRWLockShared(&g_lsa_state_lock);
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaGetDeviceRegistrationInfo(PVOID *info)
{
  if (!info) {
    return STATUS_INVALID_PARAMETER;
  }
  *info = nullptr;
  return STATUS_NOT_FOUND;
}

ADVAPI NTSTATUS WINAPI LsaInvokeTrustScanner(
  LSA_HANDLE policy, PVOID p2, PVOID p3, PVOID p4)
{
  (void)p2;
  (void)p3;
  (void)p4;
  if (!policy_of(policy)) {
    return STATUS_INVALID_HANDLE;
  }
  AcquireSRWLockShared(&g_lsa_state_lock);
  ULONG count = 0;
  for (LSA_TRUST_RECORD *r = g_lsa_trusts; r; r = r->Next) {
    count++;
  }
  ReleaseSRWLockShared(&g_lsa_state_lock);
  return count ? STATUS_SUCCESS : STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaProfileDeleted(PSID user_sid)
{
  if (!user_sid || !AdvSidValid(user_sid)) {
    return STATUS_INVALID_SID;
  }
  AcquireSRWLockExclusive(&g_lsa_state_lock);
  g_lsa_arso_enabled = FALSE;
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaPurgeLocalSystemAccessTable(void)
{
  AcquireSRWLockExclusive(&g_lsa_state_lock);
  memset(g_lsa_sysaccess, 0, sizeof(g_lsa_sysaccess));
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaQueryLocalSystemAccess(PSID sid, PULONG access)
{
  if (!sid || !AdvSidValid(sid) || !access) {
    return STATUS_INVALID_PARAMETER;
  }
  *access = 0;
  AcquireSRWLockShared(&g_lsa_state_lock);
  BOOL found = FALSE;
  for (DWORD i = 0; i < LSA_MAX_SYSACCESS; i++) {
    if (g_lsa_sysaccess[i].Active &&
        AdvSidEqual((const SID *)g_lsa_sysaccess[i].Sid, sid)) {
      *access = g_lsa_sysaccess[i].Access;
      found = TRUE;
      break;
    }
  }
  ReleaseSRWLockShared(&g_lsa_state_lock);
  return found ? STATUS_SUCCESS : STATUS_OBJECT_NAME_NOT_FOUND;
}

ADVAPI NTSTATUS WINAPI LsaQueryLocalSystemAccessAll(PVOID *list)
{
  if (!list) {
    return STATUS_INVALID_PARAMETER;
  }
  *list = nullptr;
  PULONG out = lsa_alloc(sizeof(ULONG));
  if (!out) {
    return STATUS_NO_MEMORY;
  }
  AcquireSRWLockShared(&g_lsa_state_lock);
  ULONG n = 0;
  for (DWORD i = 0; i < LSA_MAX_SYSACCESS; i++) {
    if (g_lsa_sysaccess[i].Active) {
      n++;
    }
  }
  ReleaseSRWLockShared(&g_lsa_state_lock);
  *out = n;
  *list = out;
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaSetLocalSystemAccess(const LSA_SYSACCESS_IN_RAW *in)
{
  if (!in || !in->Sid || !AdvSidValid(in->Sid)) {
    return STATUS_INVALID_PARAMETER;
  }
  AcquireSRWLockExclusive(&g_lsa_state_lock);
  DWORD free_slot = LSA_MAX_SYSACCESS;
  for (DWORD i = 0; i < LSA_MAX_SYSACCESS; i++) {
    if (g_lsa_sysaccess[i].Active &&
        AdvSidEqual((const SID *)g_lsa_sysaccess[i].Sid, in->Sid)) {
      g_lsa_sysaccess[i].Access = in->Access;
      ReleaseSRWLockExclusive(&g_lsa_state_lock);
      return STATUS_SUCCESS;
    }
    if (!g_lsa_sysaccess[i].Active && free_slot == LSA_MAX_SYSACCESS) {
      free_slot = i;
    }
  }
  if (free_slot == LSA_MAX_SYSACCESS) {
    ReleaseSRWLockExclusive(&g_lsa_state_lock);
    return STATUS_NO_MEMORY;
  }
  g_lsa_sysaccess[free_slot].SidLen = AdvSidLength(in->Sid);
  memcpy(
    g_lsa_sysaccess[free_slot].Sid, in->Sid,
    g_lsa_sysaccess[free_slot].SidLen);
  g_lsa_sysaccess[free_slot].Access = in->Access;
  g_lsa_sysaccess[free_slot].Active = TRUE;
  ReleaseSRWLockExclusive(&g_lsa_state_lock);
  return STATUS_SUCCESS;
}

ADVAPI NTSTATUS WINAPI LsaValidateProcUniqueLuid(PLUID luid)
{
  if (!luid || (!luid->LowPart && !luid->HighPart)) {
    return STATUS_INVALID_PARAMETER;
  }
  return STATUS_SUCCESS;
}

