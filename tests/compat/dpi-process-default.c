#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>

static HANDLE ready, release_worker, done;
static HWND worker_window, existing;
static volatile LONG tracking, notifications, watchdog;
static unsigned failures;

static void report(BOOL ok, const char *text)
{
    DWORD count = 0, written;
    while (text[count]) count++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &written, 0);
    WriteFile(GetStdHandle((DWORD)-11), text, count, &written, 0);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &written, 0);
    failures += !ok;
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (tracking && (hwnd == worker_window || hwnd == existing) &&
                    (msg == WM_WINDOWPOSCHANGING || msg == WM_WINDOWPOSCHANGED ||
                     msg == WM_DISPLAYCHANGE || msg == WM_DPICHANGED))
        InterlockedIncrement(&notifications);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI worker(void *unused)
{
    worker_window = CreateWindowExW(0, L"MimeDpiProcessDefault", L"Hidden worker", WS_OVERLAPPEDWINDOW,
                                    40, 60, 200, 120, 0, 0, GetModuleHandleW(0), 0);
    SetEvent(ready);
    /* Bound the old deadlock: after 1.5 seconds, pump its synchronous refresh. */
    if (WaitForSingleObject(release_worker, 1500) == WAIT_TIMEOUT) {
        watchdog = 1;
        while (WaitForSingleObject(release_worker, 0) == WAIT_TIMEOUT) {
            MSG msg;
            while (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
            Sleep(1);
        }
    }
    MSG msg;
    while (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
    DestroyWindow(worker_window);
    SetEvent(done);
    return 0;
}

void mainCRTStartup(void)
{
    HINSTANCE instance = GetModuleHandleW(0);
    WNDCLASSW cls = {.lpfnWndProc = window_proc, .hInstance = instance,
                    .lpszClassName = L"MimeDpiProcessDefault"};
    if (!RegisterClassW(&cls)) ExitProcess(2);
    ready = CreateEventW(0, TRUE, FALSE, 0);
    release_worker = CreateEventW(0, TRUE, FALSE, 0);
    done = CreateEventW(0, TRUE, FALSE, 0);
    HANDLE thread = CreateThread(0, 0, worker, 0, 0, 0);
    if (!thread || WaitForSingleObject(ready, 5000) != WAIT_OBJECT_0 || !worker_window) ExitProcess(2);
    existing = CreateWindowExW(0, cls.lpszClassName, L"Existing window", WS_OVERLAPPEDWINDOW,
                                    100, 100, 240, 160, 0, 0, instance, 0);
    DPI_AWARENESS_CONTEXT original = GetThreadDpiAwarenessContext();
    DPI_AWARENESS_CONTEXT old_window = GetWindowDpiAwarenessContext(existing);
    DPI_AWARENESS_CONTEXT old_worker = GetWindowDpiAwarenessContext(worker_window);
    UINT old_dpi = GetDpiForWindow(existing);
    RECT before, after;
    GetWindowRect(existing, &before);
    tracking = 1;
    ULONGLONG begin = GetTickCount64();
    BOOL changed = SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ULONGLONG elapsed = GetTickCount64() - begin;
    report(changed, "unset process default can be selected");
    report(elapsed < 500 && !watchdog, "process default does not wait for another window thread");
    report(AreDpiAwarenessContextsEqual(GetWindowDpiAwarenessContext(existing), old_window) &&
           AreDpiAwarenessContextsEqual(GetWindowDpiAwarenessContext(worker_window), old_worker),
           "existing windows retain their creation contexts");
    report(GetDpiForWindow(existing) == old_dpi, "existing window DPI is retained");
    HWND future = CreateWindowExW(0, cls.lpszClassName, L"New default", WS_OVERLAPPEDWINDOW,
                                  100, 100, 240, 160, 0, 0, instance, 0);
    report(AreDpiAwarenessContextsEqual(GetWindowDpiAwarenessContext(future), DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2),
           "new windows inherit the process default");
    SetThreadDpiAwarenessContext(original);
    GetWindowRect(existing, &after);
    report(before.left == after.left && before.top == after.top && before.right == after.right &&
           before.bottom == after.bottom, "existing geometry is retained in the same coordinate context");
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
    HWND system = CreateWindowExW(0, cls.lpszClassName, L"Thread override", WS_OVERLAPPEDWINDOW,
                                  100, 100, 240, 160, 0, 0, instance, 0);
    report(AreDpiAwarenessContextsEqual(GetWindowDpiAwarenessContext(system), DPI_AWARENESS_CONTEXT_SYSTEM_AWARE),
           "explicit thread override controls new window awareness");
    SetLastError(0);
    report(!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE) && GetLastError() == ERROR_ACCESS_DENIED,
           "process default remains a one-time choice");
    MSG msg;
    while (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
    SetEvent(release_worker);
    report(WaitForSingleObject(done, 5000) == WAIT_OBJECT_0, "worker exits normally");
    report(!notifications, "process default does not synthesize window refresh notifications");
    tracking = 0;
    DestroyWindow(future);
    DestroyWindow(system);
    DestroyWindow(existing);
    CloseHandle(thread); CloseHandle(ready); CloseHandle(release_worker); CloseHandle(done);
    UnregisterClassW(cls.lpszClassName, instance);
    report(!failures, "DPI PROCESS DEFAULT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
