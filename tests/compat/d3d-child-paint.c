#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>

static BOOL invalidate_again;
static BOOL use_begin_paint;
static BOOL destroy_during_paint;
static unsigned failures;

static void check(BOOL ok, const char *name)
{
    DWORD written;
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(output, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(output, name, lstrlenA(name), &written, nullptr);
    WriteFile(output, "\r\n", 2, &written, nullptr);
    failures += !ok;
}

static LRESULT CALLBACK surface_proc(HWND window, UINT message, WPARAM param, LPARAM data)
{
    if (message != WM_PAINT)
        return DefWindowProcW(window, message, param, data);
    if (use_begin_paint) {
        PAINTSTRUCT paint;
        BeginPaint(window, &paint);
        EndPaint(window, &paint);
    }
    if (invalidate_again)
        InvalidateRect(window, nullptr, FALSE);
    if (destroy_during_paint)
        DestroyWindow(window);
    return 0;
}

static BOOL dispatch_paint(HWND window)
{
    MSG message;
    if (!PeekMessageW(&message, window, WM_PAINT, WM_PAINT, PM_REMOVE))
        return FALSE;
    DispatchMessageW(&message);
    return TRUE;
}

void mainCRTStartup(void)
{
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW surface = {.lpfnWndProc = surface_proc, .hInstance = instance, .lpszClassName = L"Intermediate D3D Window"};
    check(RegisterClassW(&surface) != 0, "register surface");
    surface.lpszClassName = L"Unrelated Test Surface";
    check(RegisterClassW(&surface) != 0, "register unrelated surface");
    HWND parent = CreateWindowExW(0, L"STATIC", L"Paint", WS_POPUP | WS_VISIBLE, 20, 20, 240, 160,
                                  nullptr, nullptr, instance, nullptr);
    DWORD style = WS_VISIBLE | WS_CHILD;
    DWORD ex_style = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TRANSPARENT | WS_EX_LAYERED;
    HWND child = CreateWindowExW(ex_style, L"Intermediate D3D Window", L"", style, 0, 0, 70, 70,
                                 parent, nullptr, instance, nullptr);
    HWND ordinary = CreateWindowExW(ex_style, surface.lpszClassName, L"", style, 80, 0, 70, 70,
                                    parent, nullptr, instance, nullptr);
    HWND non_layered = CreateWindowExW(ex_style & ~WS_EX_LAYERED, L"Intermediate D3D Window", L"", style,
                                       160, 0, 70, 70, parent, nullptr, instance, nullptr);
    check(parent && child && ordinary && non_layered, "create windows");
    if (failures)
        ExitProcess(1);
    ValidateRect(ordinary, nullptr);
    ValidateRect(non_layered, nullptr);
    InvalidateRect(child, nullptr, FALSE);
    MSG message;
    check(PeekMessageW(&message, child, WM_PAINT, WM_PAINT, PM_NOREMOVE) && GetUpdateRect(child, nullptr, FALSE),
          "non-removing peek preserves update");
    check(dispatch_paint(child), "deliver first paint");
    check(dispatch_paint(child), "allow a second paint for the same region");
    check(!GetUpdateRect(child, nullptr, FALSE) && !dispatch_paint(child), "no idle repaint loop");
    InvalidateRect(child, nullptr, FALSE);
    check(dispatch_paint(child), "deliver paint after the loop stopped");
    check(PeekMessageW(&message, child, WM_PAINT, WM_PAINT, PM_REMOVE), "retrieve retry before a new invalidation");
    InvalidateRect(child, nullptr, FALSE);
    DispatchMessageW(&message);
    check(GetUpdateRect(child, nullptr, FALSE), "keep a new update when an older retry is dispatched");
    ValidateRect(child, nullptr);
    check(PostMessageW(child, WM_PAINT, 0, 0) && dispatch_paint(child) && !GetUpdateRect(child, nullptr, FALSE),
          "deliver posted WM_PAINT independently of a client update");
    InvalidateRect(child, nullptr, FALSE);
    invalidate_again = TRUE;
    check(dispatch_paint(child) && GetUpdateRect(child, nullptr, FALSE), "preserve invalidation during dispatch");
    use_begin_paint = TRUE;
    check(dispatch_paint(child) && GetUpdateRect(child, nullptr, FALSE), "preserve invalidation after BeginPaint");
    invalidate_again = FALSE;
    check(dispatch_paint(child) && !GetUpdateRect(child, nullptr, FALSE), "consume fresh update");
    use_begin_paint = FALSE;
    InvalidateRect(ordinary, nullptr, FALSE);
    check(dispatch_paint(ordinary) && dispatch_paint(ordinary) && GetUpdateRect(ordinary, nullptr, FALSE),
          "same styles on an unrelated class keep the update");
    InvalidateRect(non_layered, nullptr, FALSE);
    check(dispatch_paint(non_layered) && dispatch_paint(non_layered) && GetUpdateRect(non_layered, nullptr, FALSE),
          "non-layered child keeps its update");
    InvalidateRect(child, nullptr, FALSE);
    destroy_during_paint = TRUE;
    check(dispatch_paint(child) && !IsWindow(child), "destroying a helper during paint is safe");
    DestroyWindow(parent);
    check(!failures, "REGRESSION PASS");
    ExitProcess(!!failures);
}
