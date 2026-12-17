#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/winerror.h>

static unsigned failures;

static void check(BOOL ok, const char *name)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, name, lstrlenA(name), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

typedef void (WINAPI *REFRESH_PROC)(void);
typedef BOOL (WINAPI *SHOULD_PROC)(void);
typedef BOOL (WINAPI *ALLOW_PROC)(HWND, BOOL);
typedef int (WINAPI *PREFERRED_PROC)(int);

void mainCRTStartup(void)
{
    HMODULE uxtheme = LoadLibraryW(L"uxtheme.dll");
    check(uxtheme != nullptr, "uxtheme.dll loads");
    if (!uxtheme)
        ExitProcess(1);
    check(GetProcAddress(uxtheme, "OpenThemeData") != nullptr, "named theme export still resolves");

    REFRESH_PROC refresh = (REFRESH_PROC)GetProcAddress(uxtheme, (LPCSTR)(ULONG_PTR)104);
    SHOULD_PROC should_dark = (SHOULD_PROC)GetProcAddress(uxtheme, (LPCSTR)(ULONG_PTR)132);
    ALLOW_PROC allow_dark = (ALLOW_PROC)GetProcAddress(uxtheme, (LPCSTR)(ULONG_PTR)133);
    PREFERRED_PROC preferred = (PREFERRED_PROC)GetProcAddress(uxtheme, (LPCSTR)(ULONG_PTR)135);
    check(refresh && should_dark && allow_dark && preferred,
          "uxtheme exports ordinal-only dark mode entry points 104/132/133/135");
    if (!refresh || !should_dark || !allow_dark || !preferred)
        ExitProcess(1);

    int original = preferred(2);
    check(should_dark() != FALSE, "forced dark preferred mode reports apps should use dark mode");
    check(preferred(3) == 2, "SetPreferredAppMode returns the previous mode");
    check(should_dark() == FALSE, "forced light preferred mode reports apps should use light mode");
    preferred(original);
    refresh();

    WNDCLASSW cls = {0};
    cls.lpfnWndProc = window_proc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"UxthemeDarkModeContract";
    RegisterClassW(&cls);
    HWND window = CreateWindowExW(0, cls.lpszClassName, L"dark mode contract", WS_OVERLAPPED, 0, 0, 100, 100,
                                  nullptr, nullptr, cls.hInstance, nullptr);
    check(window != nullptr, "contract window is created");
    if (window) {
        check(allow_dark(window, TRUE) != FALSE, "AllowDarkModeForWindow accepts a window");
        check(allow_dark(window, FALSE) != FALSE, "AllowDarkModeForWindow clears a window");
        DestroyWindow(window);
    }
    SetLastError(0);
    check(allow_dark(nullptr, TRUE) == FALSE && GetLastError() == (DWORD)E_HANDLE,
          "AllowDarkModeForWindow rejects an invalid window");

    check(!failures, "UXTHEME DARK MODE CONTRACT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
