#include <mime/win32/winbase.h>

static unsigned failures;

static void out(const char *s) {
    DWORD n = 0, written;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &written, nullptr);
}

static void check(ULONG_PTR value, BOOL valid, const char *label) {
    HKEY result = nullptr;
    LONG error = RegOpenKeyExW((HKEY)value, L"SOFTWARE", 0, KEY_READ, &result);
    BOOL pass = valid ? error == ERROR_SUCCESS : error == ERROR_INVALID_HANDLE;
    out(pass ? "PASS " : "FAIL ");
    out(label);
    out("\r\n");
    if (!pass)
        failures++;
    if (!error)
        RegCloseKey(result);
}

void mainCRTStartup(void) {
    check((ULONG_PTR)0x80000002u, TRUE, "zero-extended HKLM");
    check((ULONG_PTR)(LONG_PTR)(LONG)0x80000002u, TRUE, "sign-extended HKLM");
#ifdef _WIN64
    check((ULONG_PTR)0x1234567880000002ull, FALSE, "invalid upper bits rejected");
#endif
    out(failures ? "REGISTRY REGRESSION FAIL\r\n" : "REGISTRY REGRESSION PASS\r\n");
    ExitProcess(failures ? 1 : 0);
}
