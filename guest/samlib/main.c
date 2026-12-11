/* Self-hosted SAM client. Buffers returned by this DLL have one heap allocation per public result. */
#define SAMR_CLIENT_ONLY
#include <mime/win32/winbase.h>
#include <mime/win32/rpc.h>
#include "services/samr.h"

#define SAMAPI DECLSPEC_EXPORT
#define BAD_PARAMETER ((LONG)0xC000000D)
#define NO_MEMORY ((LONG)0xC0000017)

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, PVOID reserved) { return TRUE; }
void *WINAPI MIDL_user_allocate(size_t size) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size ? size : 1); }
void WINAPI MIDL_user_free(void *memory) { HeapFree(GetProcessHeap(), 0, memory); }
void WINAPI SAMPR_HANDLE_rundown(void *handle) { }

static handle_t bind_local(const WCHAR *name)
{
    WCHAR computer[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD chars = RTL_NUMBER_OF(computer);
    while (name && *name == L'\\')
        name++;
    if (name && *name && _wcsicmp(name, L".") && _wcsicmp(name, L"localhost") &&
        (!GetComputerNameW(computer, &chars) || _wcsicmp(name, computer)))
        RpcRaiseException(RPC_S_SERVER_UNAVAILABLE);
    handle_t binding = nullptr;
    RPC_WSTR string = nullptr;
    RPC_STATUS status = RpcStringBindingComposeW(nullptr, (RPC_WSTR)L"ncalrpc", nullptr,
                                                 (RPC_WSTR)L"samss lpc", nullptr, &string);
    if (!status)
        status = RpcBindingFromStringBindingW(string, &binding);
    RpcStringFreeW(&string);
    if (!status)
        status = RpcBindingSetAuthInfoW(binding, nullptr, RPC_C_AUTHN_LEVEL_CONNECT,
                                         RPC_C_AUTHN_WINNT, nullptr, RPC_C_AUTHZ_NONE);
    if (status) {
        if (binding)
            RpcBindingFree(&binding);
        RpcRaiseException(status);
    }
    return binding;
}

handle_t WINAPI PSAMPR_SERVER_NAME_bind(PSAMPR_SERVER_NAME name) { return bind_local(name); }
handle_t WINAPI PSAMPR_SERVER_NAME_STRING_bind(PSAMPR_SERVER_NAME_STRING name) { return bind_local(name); }
void WINAPI PSAMPR_SERVER_NAME_unbind(PSAMPR_SERVER_NAME name, handle_t binding) { RpcBindingFree(&binding); }
void WINAPI PSAMPR_SERVER_NAME_STRING_unbind(PSAMPR_SERVER_NAME_STRING name, handle_t binding) { RpcBindingFree(&binding); }

static LONG rpc_status(ULONG status)
{
    if (status == RPC_S_ACCESS_DENIED)
        return (LONG)0xC0000022;
    if (status == RPC_S_SERVER_UNAVAILABLE)
        return (LONG)0xC0020017;
    return status & 0x80000000u ? (LONG)status : (LONG)(0xC0020000u | (status & 0xFFFF));
}

#define SAM_CALL(expression) \
    __try { return (expression); } \
    __except (EXCEPTION_EXECUTE_HANDLER) { return rpc_status(__exception_code()); }

SAMAPI LONG WINAPI SamConnect(UNICODE_STRING *server, HANDLE *handle, DWORD access, PVOID attributes)
{
    if (!handle || !attributes)
        return BAD_PARAMETER;
    *handle = nullptr;
    WCHAR name[260] = {};
    if (server && server->Length) {
        if (!server->Buffer || (server->Length & 1) || server->Length > server->MaximumLength ||
            server->Length >= sizeof(name))
            return BAD_PARAMETER;
        memcpy(name, server->Buffer, server->Length);
    }
    SAM_CALL(samr_SamrConnect2(name, handle, access));
}

SAMAPI LONG WINAPI SamCloseHandle(HANDLE handle)
{
    if (!handle)
        return (LONG)0xC0000008;
    SAM_CALL(samr_SamrCloseHandle(&handle));
}

SAMAPI LONG WINAPI SamFreeMemory(PVOID buffer) { MIDL_user_free(buffer); return 0; }

SAMAPI LONG WINAPI SamOpenDomain(HANDLE server, DWORD access, PVOID sid, HANDLE *domain)
{
    if (!server || !sid || !domain)
        return BAD_PARAMETER;
    *domain = nullptr;
    SAM_CALL(samr_SamrOpenDomain(server, access, sid, domain));
}

SAMAPI LONG WINAPI SamOpenUser(HANDLE domain, DWORD access, DWORD rid, HANDLE *user)
{
    if (!domain || !user)
        return BAD_PARAMETER;
    *user = nullptr;
    SAM_CALL(samr_SamrOpenUser(domain, access, rid, user));
}

SAMAPI LONG WINAPI SamOpenAlias(HANDLE domain, DWORD access, DWORD rid, HANDLE *alias)
{
    if (!domain || !alias)
        return BAD_PARAMETER;
    *alias = nullptr;
    SAM_CALL(samr_SamrOpenAlias(domain, access, rid, alias));
}

SAMAPI LONG WINAPI SamOpenGroup(HANDLE domain, DWORD access, DWORD rid, HANDLE *group)
{
    if (!domain || !group)
        return BAD_PARAMETER;
    *group = nullptr;
    SAM_CALL(samr_SamrOpenGroup(domain, access, rid, group));
}

SAMAPI LONG WINAPI SamGetGroupsForUser(HANDLE user, GROUP_MEMBERSHIP **members, DWORD *count)
{
    if (!user || !members || !count)
        return BAD_PARAMETER;
    *members = nullptr;
    *count = 0;
    SAMPR_GET_GROUPS_BUFFER *out = nullptr;
    LONG status;
    __try { status = samr_SamrGetGroupsForUser(user, &out); }
    __except (EXCEPTION_EXECUTE_HANDLER) { status = rpc_status(__exception_code()); }
    if (status >= 0 && out) {
        *count = out->MembershipCount;
        *members = out->Groups;
    } else if (out) {
        MIDL_user_free(out->Groups);
    }
    MIDL_user_free(out);
    return status;
}

SAMAPI LONG WINAPI SamGetAliasMembership(HANDLE domain, DWORD count, PVOID *sids, DWORD *found, DWORD **rids)
{
    if (!domain || !found || !rids || count > 1024 || (count && !sids))
        return BAD_PARAMETER;
    *found = 0;
    *rids = nullptr;
    SAMPR_PSID_ARRAY input = {count, (SAMPR_SID_INFORMATION *)sids};
    SAMPR_ULONG_ARRAY output = {};
    LONG status;
    __try { status = samr_SamrGetAliasMembership(domain, &input, &output); }
    __except (EXCEPTION_EXECUTE_HANDLER) { status = rpc_status(__exception_code()); }
    if (status >= 0) {
        *found = output.Count;
        *rids = output.Element;
    } else {
        MIDL_user_free(output.Element);
    }
    return status;
}

SAMAPI LONG WINAPI SamRidToSid(HANDLE domain, DWORD rid, PVOID *sid)
{
    if (!domain || !sid)
        return BAD_PARAMETER;
    *sid = nullptr;
    SAM_CALL(samr_SamrRidToSid(domain, rid, (RPC_SID **)sid));
}

SAMAPI LONG WINAPI SamCreateAliasInDomain(HANDLE domain, RPC_UNICODE_STRING *name, DWORD access,
                                         HANDLE *alias, DWORD *rid)
{
    if (!domain || !name || !alias || !rid)
        return BAD_PARAMETER;
    *alias = nullptr;
    *rid = 0;
    SAM_CALL(samr_SamrCreateAliasInDomain(domain, name, access, alias, rid));
}

SAMAPI LONG WINAPI SamDeleteAlias(HANDLE alias) { SAM_CALL(samr_SamrDeleteAlias(&alias)); }
SAMAPI LONG WINAPI SamAddMemberToAlias(HANDLE alias, PVOID sid) { SAM_CALL(samr_SamrAddMemberToAlias(alias, sid)); }
SAMAPI LONG WINAPI SamRemoveMemberFromAlias(HANDLE alias, PVOID sid) { SAM_CALL(samr_SamrRemoveMemberFromAlias(alias, sid)); }
