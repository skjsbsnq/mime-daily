#define LSARPC_CLIENT_ONLY
#include "batch16-rpc-test.h"
#include "../../gen/services/lsarpc.h"

handle_t WINAPI LSAPR_SERVER_NAME_bind(LSAPR_SERVER_NAME name) { return bind_endpoint(L"LSARPC_ENDPOINT"); }
void WINAPI LSAPR_SERVER_NAME_unbind(LSAPR_SERVER_NAME name, handle_t binding) { RpcBindingFree(&binding); }
void WINAPI LSAR_HANDLE_rundown(void *handle) { }
DECLSPEC_IMPORT BOOL WINAPI CredReadW(PCWSTR, DWORD, DWORD, PVOID *);
DECLSPEC_IMPORT BOOL WINAPI CredWriteW(PVOID, DWORD);
DECLSPEC_IMPORT BOOL WINAPI CredDeleteW(PCWSTR, DWORD, DWORD);
DECLSPEC_IMPORT void WINAPI CredFree(PVOID);
DECLSPEC_IMPORT LONG WINAPI SystemFunction040(PVOID, ULONG, ULONG);
DECLSPEC_IMPORT LONG WINAPI SystemFunction041(PVOID, ULONG, ULONG);

static void free_credential(LSAPR_ENCRYPTED_CREDENTIAL *c)
{
    if (!c) return;
    MIDL_user_free(c->TargetName); MIDL_user_free(c->Comment);
    MIDL_user_free(c->CredentialBlob); MIDL_user_free(c->TargetAlias); MIDL_user_free(c->UserName);
    for (DWORD i = 0; i < c->AttributeCount; i++) {
        MIDL_user_free(c->Attributes[i].Keyword); MIDL_user_free(c->Attributes[i].Value);
    }
    MIDL_user_free(c->Attributes); MIDL_user_free(c);
}
static void run(void)
{
    LSAPR_OBJECT_ATTRIBUTES attributes = {};
    LSAR_HANDLE policy = nullptr, lookup = nullptr;
    auth_level = RPC_C_AUTHN_LEVEL_CONNECT;
    check(!lsarpc_LsarOpenPolicy2(nullptr, &attributes, 1, &policy) && policy,
          "connect-level local binding can open LSA policy");
    if (policy)
        lsarpc_LsarClose(&policy);
    auth_level = RPC_C_AUTHN_LEVEL_PKT_PRIVACY;
    check(!lsarpc_LsarOpenPolicy2(nullptr, &attributes, 1, &policy), "open policy with view-local-information right");
    LSAPR_POLICY_INFORMATION *info = nullptr;
    check(!lsarpc_LsarQueryInformationPolicy2(policy, PolicyAccountDomainInformation, &info) && info &&
          info->PolicyAccountDomainInfo.DomainSid && info->PolicyAccountDomainInfo.DomainName.Length,
          "query real account domain SID and computer name over LSA wire");
    if (info) {
        MIDL_user_free(info->PolicyAccountDomainInfo.DomainName.Buffer);
        MIDL_user_free(info->PolicyAccountDomainInfo.DomainSid); MIDL_user_free(info);
    }
    WCHAR privilege_name[] = L"SeSecurityPrivilege";
    RPC_UNICODE_STRING name = {sizeof(privilege_name)-2, sizeof(privilege_name), privilege_name};
    RPC_LUID value = {0xCCCC, 0xCCCC};
    check((ULONG)lsarpc_LsarLookupPrivilegeValue(policy, &name, &value) == 0xC0000022 &&
          !value.LowPart && !value.HighPart, "view-only policy denies privilege lookup and clears output");
    check(!lsarpc_LsarOpenPolicy2(nullptr, &attributes, 0x800, &lookup), "open policy for privilege lookup");
    check(!lsarpc_LsarLookupPrivilegeValue(lookup, &name, &value) && value.LowPart == 8 && !value.HighPart,
          "privilege name resolves to the real security privilege LUID");
    RPC_UNICODE_STRING *returned = nullptr;
    check(!lsarpc_LsarLookupPrivilegeName(lookup, &value, &returned) && returned && returned->Length == name.Length,
          "privilege LUID resolves through a separately allocated wire string");
    if (returned) { MIDL_user_free(returned->Buffer); MIDL_user_free(returned); }
    info = nullptr;
    check((ULONG)lsarpc_LsarQueryInformationPolicy2(lookup, PolicyAccountDomainInformation, &info) == 0xC0000022 && !info,
          "lookup-only handle cannot view policy information");
    lsarpc_LsarClose(&lookup); lsarpc_LsarClose(&policy);
    policy = nullptr;
    check((ULONG)lsarpc_LsarOpenPolicy2(L"\\\\Batch16RemoteInvalid", &attributes, 1, &policy) == 0xC00000DF && !policy,
          "remote system name is not treated as the local account database");
    BYTE plain[16] = {'B','1','6','-','s','e','c','r','e','t'};
    BYTE sealed[16]; memcpy(sealed, plain, sizeof(plain));
    check(SystemFunction040(sealed, sizeof(sealed), 2) >= 0, "seal credential for the caller logon");
    LSAPR_ENCRYPTED_CREDENTIAL credential = {};
    credential.Type = 1; credential.TargetName = L"Batch16.WireCredential"; credential.UserName = L"Batch16User";
    credential.Persist = 2; credential.CredentialBlobSize = sizeof(sealed); credential.CredentialBlob = sealed;
    credential.ClearCredentialBlobSize = sizeof(plain);
    auth_level = RPC_C_AUTHN_LEVEL_CONNECT;
    BOOL connect_denied = FALSE;
    __try { connect_denied = (ULONG)lsarpc_CredrWrite(nullptr, &credential, 0) == 0xC0000022; }
    __except (EXCEPTION_EXECUTE_HANDLER) { connect_denied = __exception_code() == RPC_S_ACCESS_DENIED; }
    check(connect_denied, "connect-level local binding cannot write credential secrets");
    auth_level = RPC_C_AUTHN_LEVEL_PKT_PRIVACY;
    check(!lsarpc_CredrWrite(nullptr, &credential, 0), "credential RPC writes encrypted wire data to the existing store");
    LSAPR_ENCRYPTED_CREDENTIAL *public_result = nullptr;
    check(CredReadW(credential.TargetName, 1, 0, (PVOID *)&public_result) && public_result &&
          public_result->CredentialBlobSize == sizeof(plain) &&
          !memcmp(public_result->CredentialBlob, plain, sizeof(plain)),
          "public CredRead sees the same persistent credential without a second store");
    CredFree(public_result);
    LSAPR_ENCRYPTED_CREDENTIAL *wire = nullptr;
    check(!lsarpc_CredrRead(nullptr, credential.TargetName, 1, 0, &wire) && wire &&
          wire->ClearCredentialBlobSize == sizeof(plain), "read credential over the LSA NDR wire");
    if (wire) {
        check(SystemFunction041(wire->CredentialBlob, wire->CredentialBlobSize, 2) >= 0 &&
              !memcmp(wire->CredentialBlob, plain, sizeof(plain)), "wire secret decrypts only for the same logon");
        free_credential(wire);
    }
    DWORD maximum[7] = {};
    check(!lsarpc_CredrGetSessionTypes(nullptr, 7, maximum) && maximum[1] == 3,
          "credential capabilities use the existing policy backend");
    check(!lsarpc_CredrDelete(nullptr, credential.TargetName, 1, 0), "RPC deletes the persistent test credential");
    public_result = nullptr;
    check(!CredReadW(credential.TargetName, 1, 0, (PVOID *)&public_result) && GetLastError() == 1168,
          "public backend confirms credential deletion");
    auth_level = RPC_C_AUTHN_LEVEL_PKT_INTEGRITY;
    BOOL rejected = FALSE;
    __try { rejected = (ULONG)lsarpc_CredrWrite(nullptr, &credential, 0) == 0xC0000022; }
    __except (EXCEPTION_EXECUTE_HANDLER) { rejected = __exception_code() == RPC_S_ACCESS_DENIED; }
    check(rejected, "credential RPC rejects integrity-only bindings without privacy");
    public_result = nullptr;
    check(!CredReadW(credential.TargetName, 1, 0, (PVOID *)&public_result) && GetLastError() == 1168,
          "denied credential write leaves the store unchanged");
    if (public_result) {
        CredFree(public_result);
        CredDeleteW(credential.TargetName, 1, 0);
    }
    no_impersonation();
}
void mainCRTStartup(void)
{
    __try { run(); }
    __except (EXCEPTION_EXECUTE_HANDLER) { code(__exception_code()); check(FALSE, "unexpected LSA RPC exception"); }
    check(!failures, "BATCH16 LSA REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
