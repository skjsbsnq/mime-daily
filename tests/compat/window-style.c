#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>

static unsigned failures, shown, positioned, activated, depth, max_depth;
static BOOL redraw_lock;
static HWND tracked;

static void report(BOOL ok, const char *name)
{
    DWORD written, n = 0;
    const char *prefix = ok ? "PASS " : "FAIL ";
    WriteFile(GetStdHandle((DWORD)-11), prefix, 5, &written, nullptr);
    while (name[n]) n++;
    WriteFile(GetStdHandle((DWORD)-11), name, n, &written, nullptr);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &written, nullptr);
    failures += !ok;
}

static LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (hwnd == tracked) {
        if (msg == WM_SHOWWINDOW) shown++;
        if (msg == WM_WINDOWPOSCHANGING || msg == WM_WINDOWPOSCHANGED) positioned++;
        if (msg == WM_ACTIVATE) activated++;
    }
    if (msg == WM_NCACTIVATE && redraw_lock) {
        depth++;
        if (depth > max_depth) max_depth = depth;
        /* Bound the failing implementation too: never exhaust either callback stack. */
        if (depth > 6) { depth--; return TRUE; }
        LONG style = GetWindowLongW(hwnd, GWL_STYLE);
        SetWindowLongW(hwnd, GWL_STYLE, style & ~WS_VISIBLE);
        LRESULT result = DefWindowProcW(hwnd, msg, wp, lp);
        SetWindowLongW(hwnd, GWL_STYLE, style);
        depth--;
        return result;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void mainCRTStartup(void)
{
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls = {.lpfnWndProc = proc, .hInstance = instance, .lpszClassName = L"MimeStyleRegression"};
    if (!RegisterClassW(&cls)) ExitProcess(2);
    HWND owner = CreateWindowExW(0, cls.lpszClassName, L"Style owner", WS_OVERLAPPEDWINDOW,
                                 80, 80, 320, 200, nullptr, nullptr, instance, nullptr);
    HWND popup = CreateWindowExW(0, cls.lpszClassName, L"Style popup", WS_POPUP,
                                 100, 100, 200, 120, owner, nullptr, instance, nullptr);
    if (!owner || !popup) ExitProcess(2);
    ShowWindow(owner, SW_SHOWNORMAL);
    ShowWindow(popup, SW_SHOWNA);
    tracked = popup;
    shown = positioned = activated = 0;
    HWND foreground = GetForegroundWindow();
    LONG style = GetWindowLongW(popup, GWL_STYLE);
    LONG old = SetWindowLongW(popup, GWL_STYLE, style & ~WS_VISIBLE);
    report(old == style && !(GetWindowLongW(popup, GWL_STYLE) & WS_VISIBLE), "style visibility clears and returns old style");
    SetWindowLongW(popup, GWL_STYLE, style);
    report((GetWindowLongW(popup, GWL_STYLE) & WS_VISIBLE) != 0, "style visibility restores");
    report(!shown && !positioned && !activated && GetForegroundWindow() == foreground,
           "style changes do not synthesize show, position or activation messages");
    redraw_lock = TRUE;
    SetForegroundWindow(popup);
    SetForegroundWindow(owner);
    report(max_depth <= 1, "nonclient redraw style lock does not recurse into activation");
    redraw_lock = FALSE;
    shown = positioned = activated = 0;
    ShowWindow(popup, SW_HIDE);
    report(!IsWindowVisible(popup) && shown == 1 && positioned >= 2, "ShowWindow still hides and sends notifications");
    shown = positioned = activated = 0;
    ShowWindow(popup, SW_SHOWNA);
    report(IsWindowVisible(popup) && shown == 1 && positioned >= 2 && !activated,
           "ShowWindow still shows without activation");
    DestroyWindow(popup);
    DestroyWindow(owner);
    UnregisterClassW(cls.lpszClassName, instance);
    report(!failures, "WINDOW STYLE REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
