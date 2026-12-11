#include <mime/win32/winbase.h>
#include <mime/win32/rpc.h>

static unsigned failures;
static void code(ULONG value)
{
    char text[] = "RPC EXCEPTION 0x00000000\r\n";
    for (DWORD i = 0; i < 8; i++)
        text[16 + i] = "0123456789abcdef"[(value >> (28 - 4 * i)) & 15];
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, sizeof(text) - 1, &written, nullptr);
}
static void check(BOOL ok, const char *name)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, name, lstrlenA(name), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
}
void *WINAPI MIDL_user_allocate(size_t size) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size ? size : 1); }
void WINAPI MIDL_user_free(void *memory) { HeapFree(GetProcessHeap(), 0, memory); }
static ULONG auth_level = RPC_C_AUTHN_LEVEL_PKT_PRIVACY;
static handle_t bind_endpoint(const WCHAR *endpoint)
{
    RPC_WSTR text = nullptr;
    handle_t binding = nullptr;
    RPC_STATUS status = RpcStringBindingComposeW(nullptr, (RPC_WSTR)L"ncalrpc", nullptr,
                                                 (RPC_WSTR)endpoint, nullptr, &text);
    if (!status)
        status = RpcBindingFromStringBindingW(text, &binding);
    RpcStringFreeW(&text);
    if (!status && auth_level)
        status = RpcBindingSetAuthInfoW(binding, nullptr, auth_level, RPC_C_AUTHN_WINNT, nullptr, RPC_C_AUTHZ_NONE);
    if (status) {
        if (binding)
            RpcBindingFree(&binding);
        RpcRaiseException(status);
    }
    return binding;
}
DECLSPEC_IMPORT BOOL WINAPI OpenProcessToken(HANDLE, DWORD, HANDLE *);
DECLSPEC_IMPORT BOOL WINAPI GetTokenInformation(HANDLE, DWORD, PVOID, DWORD, DWORD *);
DECLSPEC_IMPORT BOOL WINAPI OpenThreadToken(HANDLE, DWORD, BOOL, HANDLE *);
DECLSPEC_IMPORT BOOL WINAPI ImpersonateLoggedOnUser(HANDLE);
DECLSPEC_IMPORT BOOL WINAPI RevertToSelf(void);
DECLSPEC_IMPORT BOOL WINAPI CreateRestrictedToken(HANDLE, DWORD, DWORD, PVOID, DWORD, PVOID, DWORD, PVOID, HANDLE *);

static void no_impersonation(void)
{
    HANDLE token = nullptr;
    check(!OpenThreadToken(GetCurrentThread(), 8, TRUE, &token) && GetLastError() == 1008,
          "RPC completion leaves the client without an impersonation token");
    if (token)
        CloseHandle(token);
}
