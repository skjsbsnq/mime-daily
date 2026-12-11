/* Security RPC shares the kernel-attested local caller and the existing account backends. */
#include "services.h"
#include <mime/win32/rpc.h>

PSECURITY_DESCRIPTOR SecurityRpcEndpointSd(void)
{
    static PSECURITY_DESCRIPTOR descriptor;
    if (!descriptor)
        ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"O:SYG:SYD:P(A;;0x1F01FF;;;SY)(A;;0x12019B;;;WD)(A;;0x12019B;;;AC)S:(ML;;NW;;;LW)", 1, &descriptor, nullptr);
    return descriptor;
}

DWORD SecurityRpcCaller(HANDLE *token, DWORD *pid)
{
    if (token)
        *token = nullptr;
    unsigned int transport;
    ULONG_PTR id = 0;
    if (I_RpcBindingInqTransportType(nullptr, &transport) || transport != TRANSPORT_TYPE_LPC ||
        RpcBindingInqOption(I_RpcGetCurrentCallHandle(), MIME_RPC_OPT_LOCAL_WRITER, &id) || !id)
        return ERROR_ACCESS_DENIED;
    if (pid)
        *pid = id;
    if (!token)
        return ERROR_SUCCESS;
    if (RpcImpersonateClient(nullptr) != RPC_S_OK)
        return ERROR_ACCESS_DENIED;
    BOOL ok = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, token);
    DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    if (RpcRevertToSelf() != RPC_S_OK) {
        if (*token)
            CloseHandle(*token);
        *token = nullptr;
        return ERROR_ACCESS_DENIED;
    }
    return error;
}

RPC_STATUS RPC_ENTRY SecurityRpcAuthorize(RPC_IF_HANDLE interface, void *context)
{
    (void)interface;
    ULONG_PTR protection;
    if (RpcBindingInqOption(context, MIME_RPC_OPT_LOCAL_PROTECTION, &protection))
        return RPC_S_ACCESS_DENIED;
    HANDLE token = nullptr;
    DWORD error = SecurityRpcCaller(&token, nullptr);
    if (!error) {
        static const BYTE anonymous_sid[] = {1, 1, 0, 0, 0, 0, 0, 5, 7, 0, 0, 0};
        BYTE user[256];
        DWORD needed;
        if (!GetTokenInformation(token, TokenUser, user, sizeof(user), &needed) ||
            EqualSid(*(PSID *)user, (PSID)anonymous_sid))
            error = ERROR_ACCESS_DENIED;
    }
    if (token)
        CloseHandle(token);
    if (error)
        SvcLog("security-rpc: caller token denied: %lu", error);
    return error ? RPC_S_ACCESS_DENIED : RPC_S_OK;
}

DWORD SecurityRpcIdentity(BYTE sid[68], DWORD *pid, ULONGLONG *logon, DWORD *session)
{
    HANDLE token = nullptr;
    DWORD error = SecurityRpcCaller(&token, pid), needed = 0;
    BYTE user[256];
    if (!error && !GetTokenInformation(token, TokenUser, user, sizeof(user), &needed))
        error = GetLastError();
    if (!error) {
        const BYTE *value = *(const BYTE *const *)user;
        if (!value || value[0] != 1 || value[1] > 15)
            error = ERROR_ACCESS_DENIED;
        else
            memcpy(sid, value, 8 + value[1] * sizeof(DWORD));
    }
    BYTE statistics[64];
    if (!error && (!GetTokenInformation(token, 10, statistics, sizeof(statistics), &needed) ||
                   !GetTokenInformation(token, 12, session, sizeof(*session), &needed)))
        error = GetLastError();
    if (!error)
        memcpy(logon, statistics + 8, sizeof(*logon));
    if (token)
        CloseHandle(token);
    return error;
}

BOOL SecurityRpcSameCaller(const BYTE sid[68], DWORD pid, ULONGLONG logon, DWORD session)
{
    BYTE current[68];
    DWORD actual = 0, actual_session = 0;
    ULONGLONG actual_logon = 0;
    return !SecurityRpcIdentity(current, &actual, &actual_logon, &actual_session) && actual == pid &&
           actual_logon == logon && actual_session == session && current[1] == sid[1] &&
           !memcmp(current, sid, 8 + current[1] * sizeof(DWORD));
}

BOOL SecurityRpcLocalName(const WCHAR *name)
{
    while (name && *name == L'\\')
        name++;
    if (!name || !*name || !_wcsicmp(name, L".") || !_wcsicmp(name, L"localhost"))
        return TRUE;
    WCHAR computer[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD chars = RTL_NUMBER_OF(computer);
    return GetComputerNameW(computer, &chars) && !_wcsicmp(name, computer);
}

/* Same ProfileList identity as the existing account and LSA implementations; never a fallback account. */
BOOL LsaMachineUser(BYTE sid[68], WCHAR name[64])
{
    HKEY list;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList", 0,
                      KEY_READ, &list))
        return FALSE;
    BOOL found = FALSE;
    WCHAR key[96], path[MAX_PATH];
    for (DWORD i = 0; !found; i++) {
        DWORD chars = RTL_NUMBER_OF(key);
        if (RegEnumKeyExW(list, i, key, &chars, nullptr, nullptr, nullptr, nullptr))
            break;
        if (wcsncmp(key, L"S-1-5-21-", 9))
            continue;
        DWORD size = 68;
        if (RegGetValueW(list, key, L"Sid", RRF_RT_REG_BINARY, nullptr, sid, &size) || size < 12 || sid[0] != 1 ||
            sid[1] < 2 || sid[1] > 15 || size < 8 + sid[1] * sizeof(DWORD))
            continue;
        size = sizeof(path) - sizeof(WCHAR);
        if (RegGetValueW(list, key, L"ProfileImagePath", RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND,
                         nullptr, path, &size))
            continue;
        path[size / sizeof(WCHAR)] = 0;
        const WCHAR *leaf = wcsrchr(path, L'\\');
        leaf = leaf ? leaf + 1 : path;
        if (!*leaf || wcslen(leaf) >= 64)
            continue;
        wcscpy(name, leaf);
        found = TRUE;
    }
    RegCloseKey(list);
    return found;
}
