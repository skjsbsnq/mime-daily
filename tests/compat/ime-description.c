#include <mime/win32/winbase.h>
#include <mime/win32/imm.h>

typedef UINT(WINAPI *DESCA)(HKL, LPSTR, UINT);
typedef UINT(WINAPI *DESCW)(HKL, LPWSTR, UINT);
static unsigned failures;
static void report(BOOL ok, const char *s)
{
    DWORD n = 0, w;
    while (s[n]) n++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &w, nullptr);
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, nullptr);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &w, nullptr);
    failures += !ok;
}
static void absent(DESCA a, DESCW w, HKL hkl)
{
    char aa[3] = {'x', 'y', 'z'};
    WCHAR ww[3] = {0x5151, 0x6262, 0x7373};
    report(a(hkl, nullptr, 0) == 0 && w(hkl, nullptr, 0) == 0,
           "no native IME: A/W length queries report unavailable");
    report(a(hkl, nullptr, 5) == 0 && w(hkl, nullptr, 5) == 0,
           "NULL query with nonzero capacity is safe");
    report(a(hkl, aa, 0) == 0 && aa[0] == 'x' && aa[1] == 'y' &&
           w(hkl, ww, 0) == 0 && ww[0] == 0x5151 && ww[1] == 0x6262,
           "zero capacity leaves output untouched");
    report(a(hkl, aa, 1) == 0 && aa[0] == 0 && aa[1] == 'y' && aa[2] == 'z' &&
           w(hkl, ww, 1) == 0 && ww[0] == 0 && ww[1] == 0x6262 && ww[2] == 0x7373,
           "one-unit capacity clears only one A/W terminator and returns no description");
    aa[0] = 'x'; ww[0] = 0x5151;
    report(a(hkl, aa, 3) == 0 && aa[0] == 0 && aa[1] == 'y' &&
           w(hkl, ww, 3) == 0 && ww[0] == 0 && ww[1] == 0x6262,
           "no fabricated name or successful description for absent native IME");
}
void mainCRTStartup(void)
{
    HMODULE module = LoadLibraryW(L"imm32.dll");
    DESCA a = (DESCA)GetProcAddress(module, "ImmGetDescriptionA");
    DESCW w = (DESCW)GetProcAddress(module, "ImmGetDescriptionW");
    report(a && w, "IMM32 ANSI and Unicode description exports available");
    if (!a || !w) ExitProcess(1);
    HKL layouts[8];
    int count = GetKeyboardLayoutList(8, layouts);
    report(count > 0 && count <= 8, "enumerate actual supported keyboard layouts");
    for (int i = 0; i < count && i < 8; i++) absent(a, w, layouts[i]);
    absent(a, w, GetKeyboardLayout(0));
    absent(a, w, nullptr);
    absent(a, w, (HKL)(ULONG_PTR)0xffffffff);
    FreeLibrary(module);
    report(!failures, "IME DESCRIPTION REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
