#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>

typedef void(CALLBACK *WINEVENTPROC)(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);

DECLSPEC_IMPORT HWINEVENTHOOK WINAPI SetWinEventHook(DWORD, DWORD, HMODULE, WINEVENTPROC, DWORD, DWORD, DWORD);
DECLSPEC_IMPORT BOOL WINAPI UnhookWinEvent(HWINEVENTHOOK);
DECLSPEC_IMPORT BOOL WINAPI IsWinEventHookInstalled(DWORD);

static unsigned failures;

static void check(BOOL ok, const char *name)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, name, lstrlenA(name), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static volatile LONG events;
static HWINEVENTHOOK seen_hook;
static DWORD seen_event, seen_thread, seen_time;
static HWND seen_hwnd;
static LONG seen_object, seen_child;

static void CALLBACK on_event(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG object, LONG child, DWORD thread,
                              DWORD time)
{
    seen_hook = hook;
    seen_event = event;
    seen_hwnd = hwnd;
    seen_object = object;
    seen_child = child;
    seen_thread = thread;
    seen_time = time;
    InterlockedIncrement(&events);
}

static void pump_once(void)
{
    MSG msg;
    PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE);
}

static HANDLE g_ready, g_go, g_done;
static DWORD g_worker_tid;
static HWINEVENTHOOK g_worker_hook;

static DWORD WINAPI worker(void *unused)
{
    (void)unused;
    g_worker_tid = GetCurrentThreadId();
    g_worker_hook = SetWinEventHook(0x8000, 0x8005, nullptr, on_event, 0, 0, 0);
    SetEvent(g_ready);
    WaitForSingleObject(g_go, 5000);
    for (int i = 0; i < 100 && !events; i++) {
        pump_once();
        if (!events)
            Sleep(10);
    }
    if (g_worker_hook)
        UnhookWinEvent(g_worker_hook);
    SetEvent(g_done);
    return 0;
}

void mainCRTStartup(void)
{
    check(!SetWinEventHook(0x8000, 0x8005, nullptr, nullptr, 0, 0, 0) &&
              GetLastError() == ERROR_INVALID_FILTER_PROC, "missing callback is rejected");
    check(!SetWinEventHook(0x8005, 0x8000, nullptr, on_event, 0, 0, 0) &&
              GetLastError() == ERROR_INVALID_HOOK_FILTER, "inverted event range is rejected");
    check(!SetWinEventHook(0x8000, 0x8005, nullptr, on_event, 0, 0, 0x10) &&
              GetLastError() == ERROR_INVALID_FLAGS, "unknown hook flags are rejected");
    check(!SetWinEventHook(0x8000, 0x8005, nullptr, on_event, 0, 0, 4) &&
              GetLastError() == ERROR_HOOK_NEEDS_HMOD, "in-context hook needs a module");

    HWINEVENTHOOK hook = SetWinEventHook(0x8000, 0x8005, nullptr, on_event, 0, 0, 0);
    check(hook != nullptr, "install WinEvent hook");
    check(IsWinEventHookInstalled(0x8002), "installed hook covers its range");
    check(!IsWinEventHookInstalled(0x8006), "installed hook excludes events beyond its range");
    DWORD caller_tid = GetCurrentThreadId();
    NotifyWinEvent(0x8002, nullptr, 2, 3);
    pump_once();
    check(events == 1 && seen_event == 0x8002 && seen_hook == hook && seen_hwnd == nullptr && seen_object == 2 &&
              seen_child == 3 && seen_thread == caller_tid && seen_time != 0,
          "WinEvent callback receives event and source fields");
    check(UnhookWinEvent(hook), "unhook WinEvent");
    check(!IsWinEventHookInstalled(0x8002), "unhooked range is not installed");
    check(!UnhookWinEvent((HWINEVENTHOOK)(ULONG_PTR)0x1234) && GetLastError() == ERROR_INVALID_HANDLE,
          "unknown WinEvent hook is rejected");

    events = 0;
    HWINEVENTHOOK skip = SetWinEventHook(0x8000, 0x8005, nullptr, on_event, 0, 0, 2);
    check(skip != nullptr, "install skip-own-process hook");
    NotifyWinEvent(0x8003, nullptr, 4, 5);
    pump_once();
    check(events == 0, "skip-own-process suppresses local events");
    if (skip)
        UnhookWinEvent(skip);

    events = 0;
    g_ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_go = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE thread = CreateThread(nullptr, 0, worker, nullptr, 0, nullptr);
    check(g_ready && g_go && g_done && thread && WaitForSingleObject(g_ready, 5000) == WAIT_OBJECT_0,
          "worker installs WinEvent hook");
    if (thread) {
        if (g_worker_hook) {
            NotifyWinEvent(0x8004, nullptr, 6, 7);
            SetEvent(g_go);
            check(WaitForSingleObject(g_done, 5000) == WAIT_OBJECT_0 && events == 1 && seen_event == 0x8004 &&
                      seen_object == 6 && seen_child == 7 && seen_thread == caller_tid,
                  "WinEvent crosses to the thread that installed the hook");
        } else {
            SetEvent(g_go);
            check(FALSE, "worker installed WinEvent hook");
        }
        WaitForSingleObject(thread, 5000);
        CloseHandle(thread);
    }
    if (g_ready)
        CloseHandle(g_ready);
    if (g_go)
        CloseHandle(g_go);
    if (g_done)
        CloseHandle(g_done);

    check(!failures, "U1 WINEVENT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
