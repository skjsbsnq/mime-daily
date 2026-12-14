#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>

static HWND panel;
static unsigned layouts;

static LRESULT CALLBACK frame_proc(HWND window, UINT message, WPARAM param, LPARAM data)
{
    if (message == WM_SIZE && panel) {
        layouts++;
        MoveWindow(panel, 0, 0, LOWORD(data), HIWORD(data), TRUE);
    }
    return DefWindowProcW(window, message, param, data);
}

void mainCRTStartup(void)
{
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls = {.lpfnWndProc = frame_proc, .hInstance = instance, .lpszClassName = L"LayoutFrame"};
    BOOL ok = RegisterClassW(&cls) != 0;
    HWND frame = CreateWindowExW(0, cls.lpszClassName, L"Layout", WS_OVERLAPPEDWINDOW, 80, 80, 500, 320,
                                 nullptr, nullptr, instance, nullptr);
    panel = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 20, 20, frame, nullptr, instance, nullptr);
    ok &= frame && panel;
    ShowWindow(frame, SW_SHOWNOACTIVATE);
    RECT outer, inner;
    ok &= layouts == 1 && GetClientRect(frame, &outer) && GetClientRect(panel, &inner) &&
          inner.right == outer.right && inner.bottom == outer.bottom && inner.right > 20;
    ShowWindow(frame, SW_HIDE);
    ShowWindow(frame, SW_SHOWNOACTIVATE);
    ok &= layouts == 1;
    DestroyWindow(frame);
    const char *status = ok ? "REGRESSION PASS initial-window-layout\r\n" : "REGRESSION FAIL initial-window-layout\r\n";
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), status, lstrlenA(status), &written, nullptr);
    ExitProcess(!ok);
}
