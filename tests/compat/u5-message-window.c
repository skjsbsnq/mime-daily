#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>

static unsigned failures;
static HWND destroy_on_hide;

static void check(BOOL ok, const char *name)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, name, lstrlenA(name), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static LRESULT CALLBACK proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_WINDOWPOSCHANGING && w == destroy_on_hide && (((WINDOWPOS *)lp)->flags & SWP_HIDEWINDOW)) {
        destroy_on_hide = nullptr;
        DestroyWindow(w);
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

void mainCRTStartup(void)
{
    const WCHAR *cls = L"MimeU5MessageWindow";
    WNDCLASSW wc = {.lpfnWndProc = proc, .lpszClassName = cls, .hInstance = GetModuleHandleW(nullptr)};
    check(RegisterClassW(&wc) != 0, "register test class");
    HWND normal = CreateWindowExW(0, cls, L"normal", WS_POPUP, 0, 0, 32, 32, nullptr, nullptr, wc.hInstance, nullptr);
    HWND msg = CreateWindowExW(0, cls, L"msg", WS_POPUP, 0, 0, 32, 32, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    HWND desk = GetDesktopWindow();
    check(normal && msg && !IsWindowVisible(msg), "create desktop and message-only windows");
    check(FindWindowExW(HWND_MESSAGE, nullptr, cls, L"msg") == msg &&
          !FindWindowExW(HWND_MESSAGE, nullptr, cls, L"normal") && !FindWindowExW(desk, nullptr, cls, L"msg"),
          "explicit desktop and message searches are disjoint");
    check(GetWindow(normal, GW_HWNDPREV) != msg && GetWindow(msg, GW_HWNDNEXT) != normal &&
          GetWindow(desk, GW_CHILD) != msg, "message window is outside the desktop Z order");
    SetParent(normal, HWND_MESSAGE);
    check(FindWindowExW(HWND_MESSAGE, nullptr, cls, L"normal") == normal &&
          !FindWindowExW(desk, nullptr, cls, L"normal"), "move into the message-only list");
    SetParent(normal, nullptr);
    check(FindWindowExW(desk, nullptr, cls, L"normal") == normal &&
          !FindWindowExW(HWND_MESSAGE, nullptr, cls, L"normal") && GetWindow(normal, GW_HWNDNEXT) != msg,
          "restore desktop membership");
    ShowWindow(normal, SW_SHOWNOACTIVATE);
    destroy_on_hide = normal;
    check(!SetParent(normal, HWND_MESSAGE) && !IsWindow(normal), "destroy during SetParent hide callback");
    if (IsWindow(normal))
        DestroyWindow(normal);
    DestroyWindow(msg);
    check(!failures, "U5 MESSAGE WINDOW REGRESSION PASS");
    ExitProcess(!!failures);
}
