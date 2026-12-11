#define SAMR_CLIENT_ONLY
#include "batch16-rpc-test.h"
#include "../../gen/services/samr.h"

handle_t WINAPI PSAMPR_SERVER_NAME_bind(PSAMPR_SERVER_NAME name) { return bind_endpoint(L"samss lpc"); }
handle_t WINAPI PSAMPR_SERVER_NAME_STRING_bind(PSAMPR_SERVER_NAME_STRING name) { return bind_endpoint(L"samss lpc"); }
void WINAPI PSAMPR_SERVER_NAME_unbind(PSAMPR_SERVER_NAME name, handle_t binding) { RpcBindingFree(&binding); }
void WINAPI PSAMPR_SERVER_NAME_STRING_unbind(PSAMPR_SERVER_NAME_STRING name, handle_t binding) { RpcBindingFree(&binding); }
void WINAPI SAMPR_HANDLE_rundown(void *handle) { }

static RPC_UNICODE_STRING string(WCHAR *text)
{
    return (RPC_UNICODE_STRING){(USHORT)(lstrlenW(text) * 2), (USHORT)(lstrlenW(text) * 2), text};
}
static void free_alias_info(SAMPR_ALIAS_INFO_BUFFER *info)
{
    if (info) {
        MIDL_user_free(info->General.Name.Buffer);
        MIDL_user_free(info->General.AdminComment.Buffer);
        MIDL_user_free(info);
    }
}
static void run(void)
{
    SAMPR_HANDLE server = nullptr, domain = nullptr, alias = nullptr, read = nullptr, builtin = nullptr;
    auth_level = RPC_C_AUTHN_LEVEL_PKT_INTEGRITY;
    check(!samr_SamrConnect2(nullptr, &server, 0x20) && server, "integrity-level local binding can query SAM");
    if (server)
        samr_SamrCloseHandle(&server);
    auth_level = RPC_C_AUTHN_LEVEL_PKT_PRIVACY;
    check(!samr_SamrConnect2(nullptr, &server, 0x30) && server, "authenticated SAM server connection");
    HANDLE token = nullptr;
    BYTE data[256], domain_sid[68];
    DWORD needed = 0;
    check(OpenProcessToken(GetCurrentProcess(), 8, &token) &&
          GetTokenInformation(token, 1, data, sizeof(data), &needed), "read caller account SID");
    BYTE *user = *(BYTE **)data;
    memcpy(domain_sid, user, 8 + user[1] * 4);
    domain_sid[1]--;
    CloseHandle(token);
    check(!samr_SamrOpenDomain(server, 0x3C0, (RPC_SID *)domain_sid, &domain), "open real local account domain");
    BYTE builtin_sid[] = {1,1,0,0,0,0,0,5,32,0,0,0};
    check(!samr_SamrOpenDomain(server, 0x200, (RPC_SID *)builtin_sid, &builtin), "open builtin domain");
    SAMPR_HANDLE builtin_alias = nullptr;
    check(!samr_SamrOpenAlias(builtin, 0xC, 544, &builtin_alias), "read builtin Administrators alias");
    SAMPR_PSID_ARRAY_OUT members = {};
    check(!samr_SamrGetMembersInAlias(builtin_alias, &members) && members.Count,
          "builtin member query uses ALIAS_LIST_MEMBERS");
    for (DWORD i = 0; i < members.Count; i++) MIDL_user_free(members.Sids[i].SidPointer);
    MIDL_user_free(members.Sids);
    check(!samr_SamrCloseHandle(&builtin_alias), "close builtin alias");
    WCHAR name[64] = L"Batch16.Alias.";
    WCHAR digits[9] = {};
    for (DWORD i = 0, pid = GetCurrentProcessId(); i < 8; i++)
        digits[i] = L"0123456789ABCDEF"[(pid >> (28 - 4 * i)) & 15];
    lstrcatW(name, digits);
    RPC_UNICODE_STRING account = string(name);
    DWORD rid = 0;
    check(!samr_SamrCreateAliasInDomain(domain, &account, 0xF001F, &alias, &rid) && alias && rid >= 1100,
          "create an alias in the shared persistent account backend");
    if (alias) {
        check(!samr_SamrOpenAlias(domain, 0xC, rid, &read), "open alias with exact read rights");
        SAMPR_ALIAS_INFO_BUFFER *info = nullptr;
        check(!samr_SamrQueryInformationAlias(read, AliasGeneralInformation, &info) && info &&
              info->General.Name.Length == account.Length, "read actual alias information");
        free_alias_info(info);
        check((ULONG)samr_SamrAddMemberToAlias(read, (RPC_SID *)user) == 0xC0000022,
              "a read handle cannot add members");
        SAMPR_ALIAS_INFO_BUFFER change = {};
        change.AdminComment.AdminComment = string(L"Batch16 persisted comment");
        check((ULONG)samr_SamrSetInformationAlias(read, AliasAdminCommentInformation, &change) == 0xC0000022,
              "a read handle cannot write account attributes");
        check(!samr_SamrSetInformationAlias(alias, AliasAdminCommentInformation, &change), "persist alias comment");
        check(!samr_SamrAddMemberToAlias(alias, (RPC_SID *)user), "persist alias member");
        check((ULONG)samr_SamrAddMemberToAlias(alias, (RPC_SID *)user) == 0xC0000153,
              "duplicate member reports STATUS_MEMBER_IN_ALIAS");
        members = (SAMPR_PSID_ARRAY_OUT){};
        check(!samr_SamrGetMembersInAlias(read, &members) && members.Count == 1,
              "independently opened handle reads persisted member");
        for (DWORD i = 0; i < members.Count; i++) MIDL_user_free(members.Sids[i].SidPointer);
        MIDL_user_free(members.Sids);
        check(!samr_SamrRemoveMemberFromAlias(alias, (RPC_SID *)user), "remove persisted alias member");
        check((ULONG)samr_SamrRemoveMemberFromAlias(alias, (RPC_SID *)user) == 0xC0000152,
              "missing member reports STATUS_MEMBER_NOT_IN_ALIAS");
        check(!samr_SamrCloseHandle(&read), "close read handle");
        check(!samr_SamrDeleteAlias(&alias) && !alias, "delete test alias and release its context");
        check((ULONG)samr_SamrOpenAlias(domain, 8, rid, &alias) == 0xC0000151,
              "deleted alias cannot be reopened");
    }
    SAMPR_HANDLE read_domain = nullptr;
    check(!samr_SamrOpenDomain(server, 0x200, (RPC_SID *)domain_sid, &read_domain), "open read-only domain");
    alias = nullptr;
    check((ULONG)samr_SamrCreateAliasInDomain(read_domain, &account, 8, &alias, &rid) == 0xC0000022,
          "read-only domain denies persistent account creation");
    samr_SamrCloseHandle(&read_domain);
    samr_SamrCloseHandle(&builtin);
    samr_SamrCloseHandle(&domain);
    samr_SamrCloseHandle(&server);

    /* A reduced token must not inherit the administrator's authorization through a pooled binding. */
    HANDLE base_token = nullptr, limited = nullptr;
    check(OpenProcessToken(GetCurrentProcess(), 0xF01FF, &base_token), "open administrator token for isolation matrix");
    BYTE ba_sid[] = {1,2,0,0,0,0,0,5,32,0,0,0,32,2,0,0};
    struct { PVOID Sid; DWORD Attributes; } disabled = {ba_sid, 0}, restricting = {user, 0};
    check(CreateRestrictedToken(base_token, 1, 1, &disabled, 0, nullptr, 1, &restricting, &limited),
          "create an actual restricted caller token");
    if (limited && ImpersonateLoggedOnUser(limited)) {
        SAMPR_HANDLE reduced_server = nullptr, reduced_domain = nullptr;
        BOOL denied = FALSE;
        __try { denied = (ULONG)samr_SamrConnect2(nullptr, &reduced_server, 0x3F) == 0xC0000022 && !reduced_server; }
        __except (EXCEPTION_EXECUTE_HANDLER) { denied = __exception_code() == RPC_S_ACCESS_DENIED; }
        check(denied,
              "restricted caller cannot reuse administrator connection privileges");
        RevertToSelf();
    } else check(FALSE, "impersonate restricted caller");
    if (limited) CloseHandle(limited);
    if (base_token) CloseHandle(base_token);
    auth_level = 0;
    BOOL rejected = FALSE;
    __try { rejected = (ULONG)samr_SamrConnect2(nullptr, &server, 0x20) == 0xC0000022; }
    __except (EXCEPTION_EXECUTE_HANDLER) { rejected = __exception_code() == RPC_S_ACCESS_DENIED; }
    check(rejected, "unauthenticated binding is rejected before dispatch");
    no_impersonation();
}
void mainCRTStartup(void)
{
    __try { run(); }
    __except (EXCEPTION_EXECUTE_HANDLER) { code(__exception_code()); check(FALSE, "unexpected SAMR exception"); }
    check(!failures, "BATCH16 SAMR REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
