/*
 * the policy interface of the lsa over ncalrpc:[LSARPC_ENDPOINT], which sechost speaks for the credentials of the
 * credential manager, served by cred.c, and clients querying for the names, the numbers and the descriptions of
 * privileges; windows serves it from lsass, mime from the manager, see lsalookup.c. answers measured on windows. a
 * procedure that is not served says which one a program called.
 */
#include "services.h"
#include <mime/win32/rpc.h>
#include "services/lsarpc.h"

#define LSAR_POLICY_MAGIC 0x5250534c /* "LSPR" */
#define STATUS_INVALID_HANDLE_ 0xC0000008
#define STATUS_NO_MEMORY_ 0xC0000017
#define STATUS_NOT_IMPLEMENTED_ 0xC0000002
#define STATUS_NO_SUCH_PRIVILEGE_ 0xC0000060
#define STATUS_INVALID_PARAMETER_ 0xC000000D

typedef struct LSAR_POLICY {
    struct LSAR_POLICY *Next;
    DWORD Magic;
    DWORD Access, Pid;
    DWORD Session;
    ULONGLONG Logon;
    BYTE Sid[68];
} LSAR_POLICY;
static LSAR_POLICY *g_policies;
static SRWLOCK g_policy_lock = SRWLOCK_INIT;

/* the privileges of windows 11, whose numbers are fixed. the descriptions are the english ones of the image. */
static const struct {
    DWORD Value;
    const WCHAR *Name, *Display;
} g_privileges[] = {
    {2, L"SeCreateTokenPrivilege", L"Create a token object"},
    {3, L"SeAssignPrimaryTokenPrivilege", L"Replace a process level token"},
    {4, L"SeLockMemoryPrivilege", L"Lock pages in memory"},
    {5, L"SeIncreaseQuotaPrivilege", L"Adjust memory quotas for a process"},
    {6, L"SeMachineAccountPrivilege", L"Add workstations to domain"},
    {7, L"SeTcbPrivilege", L"Act as part of the operating system"},
    {8, L"SeSecurityPrivilege", L"Manage auditing and security log"},
    {9, L"SeTakeOwnershipPrivilege", L"Take ownership of files or other objects"},
    {10, L"SeLoadDriverPrivilege", L"Load and unload device drivers"},
    {11, L"SeSystemProfilePrivilege", L"Profile system performance"},
    {12, L"SeSystemtimePrivilege", L"Change the system time"},
    {13, L"SeProfileSingleProcessPrivilege", L"Profile single process"},
    {14, L"SeIncreaseBasePriorityPrivilege", L"Increase scheduling priority"},
    {15, L"SeCreatePagefilePrivilege", L"Create a pagefile"},
    {16, L"SeCreatePermanentPrivilege", L"Create permanent shared objects"},
    {17, L"SeBackupPrivilege", L"Back up files and directories"},
    {18, L"SeRestorePrivilege", L"Restore files and directories"},
    {19, L"SeShutdownPrivilege", L"Shut down the system"},
    {20, L"SeDebugPrivilege", L"Debug programs"},
    {21, L"SeAuditPrivilege", L"Generate security audits"},
    {22, L"SeSystemEnvironmentPrivilege", L"Modify firmware environment values"},
    {23, L"SeChangeNotifyPrivilege", L"Bypass traverse checking"},
    {24, L"SeRemoteShutdownPrivilege", L"Force shutdown from a remote system"},
    {25, L"SeUndockPrivilege", L"Remove computer from docking station"},
    {26, L"SeSyncAgentPrivilege", L"Synchronize directory service data"},
    {27, L"SeEnableDelegationPrivilege", L"Enable computer and user accounts to be trusted for delegation"},
    {28, L"SeManageVolumePrivilege", L"Perform volume maintenance tasks"},
    {29, L"SeImpersonatePrivilege", L"Impersonate a client after authentication"},
    {30, L"SeCreateGlobalPrivilege", L"Create global objects"},
    {31, L"SeTrustedCredManAccessPrivilege", L"Access Credential Manager as a trusted caller"},
    {32, L"SeRelabelPrivilege", L"Modify an object label"},
    {33, L"SeIncreaseWorkingSetPrivilege", L"Increase a process working set"},
    {34, L"SeTimeZonePrivilege", L"Change the time zone"},
    {35, L"SeCreateSymbolicLinkPrivilege", L"Create symbolic links"},
    {36, L"SeDelegateSessionUserImpersonatePrivilege", L"Obtain an impersonation token for another user in the same session"},
};

static LSAR_POLICY *policy_of(LSAR_HANDLE handle)
{
    LSAR_POLICY *p = g_policies;
    while (p && p != handle)
        p = p->Next;
    return p && SecurityRpcSameCaller(p->Sid, p->Pid, p->Logon, p->Session) ? p : nullptr;
}

static void policy_free(void *handle)
{
    LSAR_POLICY **at = &g_policies;
    while (*at && *at != handle)
        at = &(*at)->Next;
    LSAR_POLICY *policy = *at;
    if (policy) {
        *at = policy->Next;
        SvcFree(policy);
    }
}

void WINAPI LSAR_HANDLE_rundown(void *handle)
{
    AcquireSRWLockExclusive(&g_policy_lock);
    policy_free(handle);
    ReleaseSRWLockExclusive(&g_policy_lock);
}

static PSECURITY_DESCRIPTOR g_policy_sd;
static GENERIC_MAPPING g_policy_mapping = {0x20001, 0x207F8, 0x20800, 0xF0FFF};

long WINAPI lsarpc_LsarOpenPolicy2_s(LSAPR_SERVER_NAME SystemName, LSAPR_OBJECT_ATTRIBUTES *ObjectAttributes,
                                     unsigned long DesiredAccess, LSAR_HANDLE *PolicyHandle)
{
    *PolicyHandle = nullptr;
    if (!SecurityRpcLocalName(SystemName))
        return (long)0xC00000DF;
    DWORD pid = 0, granted = 0;
    if (SecurityRpcCaller(nullptr, &pid) ||
        AccessCheckClient(SCM_RPC_CALLER, g_policy_sd, DesiredAccess, &g_policy_mapping, &granted, L"LSA Policy"))
        return (long)0xC0000022;
    LSAR_POLICY *p = SvcAllocZero(sizeof(*p));
    if (!p)
        return (long)STATUS_NO_MEMORY_;
    if (SecurityRpcIdentity(p->Sid, &pid, &p->Logon, &p->Session)) {
        SvcFree(p);
        return (long)0xC0000022;
    }
    p->Magic = LSAR_POLICY_MAGIC;
    p->Access = granted;
    p->Pid = pid;
    p->Next = g_policies;
    g_policies = p;
    *PolicyHandle = p;
    return 0;
}

static BOOL policy_string(RPC_UNICODE_STRING *out, const WCHAR *text)
{
    size_t n = text ? wcslen(text) : 0;
    out->Length = (unsigned short)(n * sizeof(WCHAR));
    out->MaximumLength = (unsigned short)((n + (n ? 1 : 0)) * sizeof(WCHAR));
    out->Buffer = nullptr;
    if (!n)
        return TRUE;
    out->Buffer = MIDL_user_allocate(out->MaximumLength);
    if (!out->Buffer)
        return FALSE;
    memcpy(out->Buffer, text, out->MaximumLength);
    return TRUE;
}

/*
 * what a workgroup machine answers, measured on windows: its account domain is the computer and its sid, the
 * primary and dns domains are WORKGROUP with no sid, and the server is a primary one.
 */
static long query_policy(LSAR_HANDLE handle, POLICY_INFORMATION_CLASS klass, LSAPR_POLICY_INFORMATION **out)
{
    *out = nullptr;
    LSAR_POLICY *policy = policy_of(handle);
    if (!policy)
        return (long)STATUS_INVALID_HANDLE_;
    if (!(policy->Access & 1))
        return (long)0xC0000022;
    if (klass != PolicyPrimaryDomainInformation && klass != PolicyAccountDomainInformation &&
        klass != PolicyLsaServerRoleInformation && klass != PolicyDnsDomainInformation &&
        klass != PolicyDnsDomainInformationInt && klass != PolicyLocalAccountDomainInformation)
        return (long)STATUS_INVALID_PARAMETER_;
    LSAPR_POLICY_INFORMATION *info = MIDL_user_allocate(sizeof(*info));
    if (!info)
        return (long)STATUS_NO_MEMORY_;
    memset(info, 0, sizeof(*info));
    *out = info;
    WCHAR computer[MAX_COMPUTERNAME_LENGTH + 1], user[64];
    DWORD chars = RTL_NUMBER_OF(computer);
    if (!GetComputerNameW(computer, &chars))
        computer[0] = 0;
    BYTE sid[68];
    BOOL ok = TRUE;
    switch (klass) {
    case PolicyAccountDomainInformation:
    case PolicyLocalAccountDomainInformation: {
        LSAPR_POLICY_ACCOUNT_DOM_INFO *a = klass == PolicyAccountDomainInformation ? &info->PolicyAccountDomainInfo
                                                                                    : &info->PolicyLocalAccountDomainInfo;
        ok = policy_string(&a->DomainName, computer);
        if (ok && LsaMachineUser(sid, user)) {
            sid[1]--;
            DWORD size = 8 + sid[1] * sizeof(DWORD);
            a->DomainSid = MIDL_user_allocate(size);
            ok = a->DomainSid != nullptr;
            if (ok)
                memcpy(a->DomainSid, sid, size);
        } else
            ok = FALSE;
        break;
    }
    case PolicyPrimaryDomainInformation:
        ok = policy_string(&info->PolicyPrimaryDomainInfo.Name, L"WORKGROUP");
        break;
    case PolicyLsaServerRoleInformation:
        info->PolicyServerRoleInfo.LsaServerRole = PolicyServerRolePrimary;
        break;
    default: {
        LSAPR_POLICY_DNS_DOMAIN_INFO *d = klass == PolicyDnsDomainInformation ? &info->PolicyDnsDomainInfo
                                                                               : &info->PolicyDnsDomainInfoInt;
        ok = policy_string(&d->Name, L"WORKGROUP");
        break;
    }
    }
    return ok ? 0 : (long)STATUS_NO_MEMORY_;
}

long WINAPI lsarpc_LsarQueryInformationPolicy_s(LSAR_HANDLE PolicyHandle, POLICY_INFORMATION_CLASS InformationClass,
                                                LSAPR_POLICY_INFORMATION **PolicyInformation)
{
    return query_policy(PolicyHandle, InformationClass, PolicyInformation);
}

long WINAPI lsarpc_LsarQueryInformationPolicy2_s(LSAR_HANDLE PolicyHandle, POLICY_INFORMATION_CLASS InformationClass,
                                                 LSAPR_POLICY_INFORMATION **PolicyInformation)
{
    return query_policy(PolicyHandle, InformationClass, PolicyInformation);
}

long WINAPI lsarpc_LsarClose_s(LSAR_HANDLE *ObjectHandle)
{
    if (!policy_of(*ObjectHandle))
        return (long)STATUS_INVALID_HANDLE_;
    policy_free(*ObjectHandle);
    *ObjectHandle = nullptr;
    return 0;
}

/* a name as a program gave it: its length counts, no terminator is promised. */
static BOOL same_name(const RPC_UNICODE_STRING *given, const WCHAR *name)
{
    size_t n = wcslen(name);
    return given->Buffer && given->Length == n * sizeof(WCHAR) && !_wcsnicmp(given->Buffer, name, n);
}

static RPC_UNICODE_STRING *new_string(const WCHAR *text)
{
    size_t n = wcslen(text);
    RPC_UNICODE_STRING *out = MIDL_user_allocate(sizeof(*out));
    WCHAR *buffer = out ? MIDL_user_allocate((n + 1) * sizeof(WCHAR)) : nullptr;
    if (!buffer) {
        MIDL_user_free(out);
        return nullptr;
    }
    memcpy(buffer, text, (n + 1) * sizeof(WCHAR));
    out->Length = (unsigned short)(n * sizeof(WCHAR));
    out->MaximumLength = (unsigned short)((n + 1) * sizeof(WCHAR));
    out->Buffer = buffer;
    return out;
}

long WINAPI lsarpc_LsarLookupPrivilegeValue_s(LSAR_HANDLE PolicyHandle, RPC_UNICODE_STRING *Name, RPC_LUID *Value)
{
    Value->LowPart = 0;
    Value->HighPart = 0;
    LSAR_POLICY *policy = policy_of(PolicyHandle);
    if (!policy)
        return (long)STATUS_INVALID_HANDLE_;
    if (!(policy->Access & 0x800))
        return (long)0xC0000022;
    for (size_t i = 0; i < RTL_NUMBER_OF(g_privileges); i++)
        if (same_name(Name, g_privileges[i].Name)) {
            Value->LowPart = g_privileges[i].Value;
            return 0;
        }
    return (long)STATUS_NO_SUCH_PRIVILEGE_;
}

long WINAPI lsarpc_LsarLookupPrivilegeName_s(LSAR_HANDLE PolicyHandle, RPC_LUID *Value, RPC_UNICODE_STRING **Name)
{
    *Name = nullptr;
    LSAR_POLICY *policy = policy_of(PolicyHandle);
    if (!policy)
        return (long)STATUS_INVALID_HANDLE_;
    if (!(policy->Access & 0x800))
        return (long)0xC0000022;
    for (size_t i = 0; i < RTL_NUMBER_OF(g_privileges); i++)
        if (!Value->HighPart && Value->LowPart == g_privileges[i].Value) {
            *Name = new_string(g_privileges[i].Name);
            return *Name ? 0 : (long)STATUS_NO_MEMORY_;
        }
    return (long)STATUS_NO_SUCH_PRIVILEGE_;
}

long WINAPI lsarpc_LsarLookupPrivilegeDisplayName_s(LSAR_HANDLE PolicyHandle, RPC_UNICODE_STRING *Name,
                                                    short ClientLanguage, short ClientSystemDefaultLanguage,
                                                    RPC_UNICODE_STRING **DisplayName, unsigned short *LanguageReturned)
{
    *DisplayName = nullptr;
    *LanguageReturned = 0;
    LSAR_POLICY *policy = policy_of(PolicyHandle);
    if (!policy)
        return (long)STATUS_INVALID_HANDLE_;
    if (!(policy->Access & 0x800))
        return (long)0xC0000022;
    for (size_t i = 0; i < RTL_NUMBER_OF(g_privileges); i++)
        if (same_name(Name, g_privileges[i].Name)) {
            *DisplayName = new_string(g_privileges[i].Display);
            *LanguageReturned = 0x0409;
            return *DisplayName ? 0 : (long)STATUS_NO_MEMORY_;
        }
    return (long)STATUS_NO_SUCH_PRIVILEGE_;
}

/* Credential wire methods are implemented against the existing credential store in cred_rpc.c. */

long WINAPI lsarpc_Opnum94_s(handle_t h) { return (long)0xC00000BB; }

#define X(number)                                                          \
    long WINAPI lsarpc_Opnum##number##_s(handle_t h)                       \
    {                                                                      \
        return (long)STATUS_NOT_IMPLEMENTED_;                              \
    }
#define UNSERVED \
    X(1) X(2) X(3) X(4) X(5) X(6) X(8) X(9) X(10) X(11) X(12) \
    X(13) X(14) X(15) X(16) X(17) X(18) X(19) X(20) X(21) X(22) X(23) X(24) \
    X(25) X(26) X(27) X(28) X(29) X(30) X(34) X(35) X(36) X(37) X(38) X(39) \
    X(40) X(41) X(42) X(43) X(45) X(47) X(48) X(49) X(50) X(51) X(52) \
    X(53) X(54) X(55) X(56) X(57) X(58) X(59) \
    X(67) X(68) X(70) X(71) X(72) X(73) X(74) X(75) X(76) \
    X(77) X(78) X(79) X(80) X(81) X(83) X(84) X(85) X(86) X(87) X(88) \
    X(89) X(90) X(91) X(92) X(93) X(95) X(96) X(97) X(98) X(99) X(100) \
    X(101) X(102) X(103) X(104) X(105) X(106) X(107) X(108) X(109) X(110) X(111) X(112) \
    X(113) X(114) X(115) X(116) X(117) X(118) X(119) X(120) X(121) X(122) X(123) X(124) \
    X(125) X(126) X(127) X(128) X(129) X(130) X(131) X(132) X(133) X(134) X(135)
UNSERVED
#undef X

static RPC_STATUS RPC_ENTRY allow_local(RPC_IF_HANDLE interface, void *context)
{
    return SecurityRpcAuthorize(interface, context);
}

static BOOL policy_dispatch(PRPC_MESSAGE message)
{
    AcquireSRWLockExclusive(&g_policy_lock);
    __try {
        NdrServerCall2(message);
    } __finally {
        RpcRevertToSelf();
        ReleaseSRWLockExclusive(&g_policy_lock);
    }
    return TRUE;
}

void LsaPolicyStart(void)
{
    PSECURITY_DESCRIPTOR endpoint_sd = SecurityRpcEndpointSd();
    if (!endpoint_sd)
        return;
    lsarpc_hook = policy_dispatch;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"O:SYG:SYD:(A;;0x20801;;;AU)(A;;0xF0FFF;;;BA)(A;;0xF0FFF;;;SY)S:(ML;;NW;;;ME)", 1,
            &g_policy_sd, nullptr))
        return;
    RPC_STATUS status = RpcServerUseProtseqEpW((RPC_WSTR)L"ncalrpc", RPC_C_PROTSEQ_MAX_REQS_DEFAULT,
                                               (RPC_WSTR)L"LSARPC_ENDPOINT", endpoint_sd);
    if (!status)
        status = I_RpcMimeRegisterLocalInterface(lsarpc_s_ifspec, L"LSARPC_ENDPOINT", SCM_MAX_MESSAGE, allow_local);
    if (status)
        SvcLog("lsarpc: the rpc server did not start: %u", status);
}

handle_t WINAPI LSAPR_SERVER_NAME_bind(LSAPR_SERVER_NAME name) { return nullptr; }
void WINAPI LSAPR_SERVER_NAME_unbind(LSAPR_SERVER_NAME name, handle_t binding) { }
