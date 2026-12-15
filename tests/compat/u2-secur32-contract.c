/* U2 secur32: extended context attributes, call-target data and GetUserNameEx formats. */
#include <mime/win32/winbase.h>
#include <mime/win32/sspi.h>

typedef SECURITY_STATUS(SEC_ENTRY *SECI_TARGET_FN)(PVOID address, ULONG length, PCWSTR target, PBOOL allocated);
typedef SECURITY_STATUS(SEC_ENTRY *SECI_IP_FN)(PVOID address, SIZE_T length, PBOOL allocated);
typedef SECURITY_STATUS(SEC_ENTRY *SECI_FLAGS_FN)(ULONG flags, PBOOL allocated);
typedef void(SEC_ENTRY *SECI_FREE_FN)(void);
typedef SECURITY_STATUS(SEC_ENTRY *QUERY_EX_FN)(PCtxtHandle context, ULONG attribute, void *buffer, ULONG size);

static unsigned failures;

static void check(BOOL ok, const char *name)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, name, lstrlenA(name), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static BOOL has_backslash(const WCHAR *text)
{
    for (; *text; text++)
        if (*text == L'\\')
            return TRUE;
    return FALSE;
}

void mainCRTStartup(void)
{
    HMODULE secur32 = LoadLibraryW(L"secur32.dll");
    check(secur32 != nullptr, "load secur32.dll");

    QUERY_EX_FN query_ex_w = secur32 ? (void *)GetProcAddress(secur32, "QueryContextAttributesExW") : nullptr;
    QUERY_EX_FN query_ex_a = secur32 ? (void *)GetProcAddress(secur32, "QueryContextAttributesExA") : nullptr;
    SECI_TARGET_FN set_target = secur32 ? (void *)GetProcAddress(secur32, "SeciAllocateAndSetCallTarget") : nullptr;
    SECI_IP_FN set_ip = secur32 ? (void *)GetProcAddress(secur32, "SeciAllocateAndSetIPAddress") : nullptr;
    SECI_FLAGS_FN set_flags = secur32 ? (void *)GetProcAddress(secur32, "SeciAllocateAndSetCallFlags") : nullptr;
    SECI_FREE_FN free_context = secur32 ? (void *)GetProcAddress(secur32, "SeciFreeCallContext") : nullptr;
    check(query_ex_w && query_ex_a, "QueryContextAttributesExW/A exports resolve");
    check(set_target && set_ip, "Seci call target and IP exports resolve");
    check(set_flags && free_context, "existing Seci call context exports resolve");

    void *info = nullptr;
    check(query_ex_w && query_ex_w(nullptr, SECPKG_ATTR_PACKAGE_INFO, &info, sizeof(info)) == SEC_E_INVALID_HANDLE,
          "QueryContextAttributesExW rejects a missing context");
    check(query_ex_a && query_ex_a(nullptr, SECPKG_ATTR_PACKAGE_INFO, &info, sizeof(info)) == SEC_E_INVALID_HANDLE,
          "QueryContextAttributesExA rejects a missing context");

    if (set_target) {
        BOOL allocated = TRUE;
        check(set_target(nullptr, 0, nullptr, &allocated) == SEC_E_INVALID_PARAMETER,
              "call target requires an address or a name");
        check(set_target(nullptr, 0, L"localhost", &allocated) == SEC_E_OK,
              "call target accepts a target name alone");
        if (free_context)
            free_context();
        UCHAR oversized[33] = {};
        allocated = TRUE;
        check(set_target(oversized, sizeof(oversized), nullptr, &allocated) == SEC_E_INSUFFICIENT_MEMORY,
              "call target rejects more than 32 address bytes");
        UCHAR address[4] = {127, 0, 0, 1};
        allocated = FALSE;
        check(set_target(address, sizeof(address), L"localhost", &allocated) == SEC_E_OK,
              "call target accepts a peer address and host");
        if (set_ip)
            check(set_ip(address, sizeof(address), &allocated) == SEC_E_OK,
                  "SeciAllocateAndSetIPAddress delegates with the buffer length");
        if (set_flags)
            check(set_flags(0x1234, &allocated) == SEC_E_OK, "call flags remain available");
        if (free_context) {
            free_context();
            free_context();
        }
    }

    WCHAR full[330];
    ULONG size = (sizeof(full) / sizeof(full[0]));
    BOOL ok = GetUserNameExW(NameSamCompatible, full, &size);
    check(ok && size > 0 && size < (sizeof(full) / sizeof(full[0])) && full[size] == 0 && has_backslash(full),
          "GetUserNameExW returns the SAM-compatible name");
    WCHAR account[330];
    size = (sizeof(account) / sizeof(account[0]));
    ok = GetUserNameExW((EXTENDED_NAME_FORMAT)(NameSamCompatible | 0x10000), account, &size);
    check(ok && size > 0 && account[size - 1] == 0 && !has_backslash(account),
          "0x10000 returns the account without the domain and counts its terminator");
    size = (sizeof(full) / sizeof(full[0]));
    ok = GetUserNameExW((EXTENDED_NAME_FORMAT)0x1234, full, &size);
    check(!ok && GetLastError() == 1332, "unknown name format reports ERROR_NONE_MAPPED");
    size = (sizeof(full) / sizeof(full[0]));
    ok = GetUserNameExW(NameUserPrincipal, full, &size);
    check(!ok && GetLastError() == 1332, "directory name format reports ERROR_NONE_MAPPED");

    if (secur32)
        FreeLibrary(secur32);
    check(!failures, "U2 SECUR32 REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
