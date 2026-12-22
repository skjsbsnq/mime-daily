#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/uiautomationcore.h>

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
static DWORD seen_event, seen_thread, seen_time, callback_thread;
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
    callback_thread = GetCurrentThreadId();
    InterlockedIncrement(&events);
}

static void pump_once(void)
{
    MSG msg;
    PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE);
}

/* IsWinEventHookInstalled is a system-wide query.  Now that Explorer runs the
 * user's startup apps on boot, background programs may legitimately hook the
 * standard object events; use a private event range for lifecycle checks. */
enum { TEST_EVENT_MIN = 0x8200, TEST_EVENT_MAX = 0x8205 };

static HANDLE g_ready, g_go, g_done;
static DWORD g_worker_tid;
static HWINEVENTHOOK g_worker_hook;

static DWORD WINAPI worker(void *unused)
{
    (void)unused;
    g_worker_tid = GetCurrentThreadId();
    g_worker_hook = SetWinEventHook(TEST_EVENT_MIN, TEST_EVENT_MAX, nullptr, on_event, 0, 0, 0);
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

enum { BURST = 512, NAME_CHANGED = 0x800c };

static DWORD WINAPI stalled_listener(void *unused)
{
    (void)unused;
    /* Leave both the hook and the undelivered queue for thread teardown. */
    g_worker_hook = SetWinEventHook(0x8100, 0x8101, nullptr, on_event, 0, 0, 0);
    SetEvent(g_ready);
    WaitForSingleObject(g_go, 10000);
    return 0;
}

static void queue_isolation(void)
{
    events = 0;
    g_worker_hook = nullptr;
    HWINEVENTHOOK listener = SetWinEventHook(0x8101, 0x8101, nullptr, on_event, 0, 0, 0);
    HANDLE stalled = CreateThread(nullptr, 0, stalled_listener, nullptr, 0, nullptr);
    if (stalled && WaitForSingleObject(g_ready, 5000) == WAIT_OBJECT_0 && g_worker_hook) {
        for (int i = 0; i < 4096; i++)
            NotifyWinEvent(0x8100, nullptr, 0, i);
        NotifyWinEvent(0x8101, nullptr, 0, 1);
        pump_once();
        check(events == 1 && seen_hook == listener, "full owner queue does not starve other listeners");
        NotifyWinEvent(0x8101, nullptr, 0, 2);
    } else {
        check(FALSE, "start stalled listener");
    }
    check(UnhookWinEvent(listener), "unhook with delivery pending");
    SetEvent(g_go);
    if (stalled) {
        check(WaitForSingleObject(stalled, 5000) == WAIT_OBJECT_0, "stalled listener exits");
        CloseHandle(stalled);
    }
    pump_once();
    check(events == 1 && !IsWinEventHookInstalled(0x8101), "unhook and thread exit discard pending notifications");
}

static DWORD owner_tid, source_tid;
static LONG received, bad_fields;

static void CALLBACK remote_event(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG object, LONG child, DWORD tid,
                                  DWORD time)
{
    if (GetCurrentThreadId() != owner_tid || tid != source_tid || event != NAME_CHANGED || !hwnd)
        bad_fields++;
    if (received < BURST ? (object != 42 || child != received + 1) : child != 0)
        bad_fields++;
    received++;
}

static unsigned send_events(void)
{
    if (!IsWinEventHookInstalled(NAME_CHANGED) || IsWinEventHookInstalled(NAME_CHANGED + 1))
        return 2;
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
        return 3;
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"provider", WS_POPUP, 0, 0, 40, 40, nullptr, nullptr, nullptr, nullptr);
    IRawElementProviderSimple *provider = nullptr;
    if (!hwnd || FAILED(UiaHostProviderFromHwnd(hwnd, &provider)))
        return 4;
    for (int i = 1; i <= BURST; i++)
        NotifyWinEvent(NAME_CHANGED, hwnd, 42, i);
    VARIANT empty = {};
    HRESULT hr = UiaRaiseAutomationPropertyChangedEvent(provider, UIA_NamePropertyId, empty, empty);
    provider->lpVtbl->Release(provider);
    DestroyWindow(hwnd);
    CoUninitialize();
    return FAILED(hr) ? 5 : 0;
}

static void cross_process(void)
{
    static WCHAR exe[1024], command[1050] = L"\"";
    DWORD length = GetModuleFileNameW(nullptr, exe, RTL_NUMBER_OF(exe));
    if (!length || length >= RTL_NUMBER_OF(exe)) {
        check(FALSE, "resolve provider executable");
        return;
    }
    lstrcatW(command, exe);
    lstrcatW(command, L"\" --provider");
    owner_tid = GetCurrentThreadId();
    HWINEVENTHOOK hook = SetWinEventHook(NAME_CHANGED, NAME_CHANGED, nullptr, remote_event, 0, 0, 2);
    check(hook != nullptr, "install remote-only hook");
    STARTUPINFOW si = {.cb = sizeof(si)};
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(exe, command, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        source_tid = pi.dwThreadId;
        DWORD code = 1;
        check(WaitForSingleObject(pi.hProcess, 10000) == WAIT_OBJECT_0 && GetExitCodeProcess(pi.hProcess, &code) &&
                  !code, "child sees remote range and raises direct and UIA events");
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        pump_once();
        check(received == BURST + 1 && !bad_fields, "512 ordered direct events then UIA on owner thread from child");
    } else {
        check(FALSE, "start provider process");
    }
    check(UnhookWinEvent(hook) && !IsWinEventHookInstalled(NAME_CHANGED), "remove remote listener");
}

void mainCRTStartup(void)
{
    LPCWSTR cmd = GetCommandLineW();
    int len = lstrlenW(cmd);
    if (len >= 11 && !lstrcmpW(cmd + len - 11, L" --provider"))
        ExitProcess(send_events());
    check(!SetWinEventHook(0x8000, 0x8005, nullptr, nullptr, 0, 0, 0) &&
              GetLastError() == ERROR_INVALID_FILTER_PROC, "missing callback is rejected");
    check(!SetWinEventHook(0x8005, 0x8000, nullptr, on_event, 0, 0, 0) &&
              GetLastError() == ERROR_INVALID_HOOK_FILTER, "inverted event range is rejected");
    check(!SetWinEventHook(0x8000, 0x8005, nullptr, on_event, 0, 0, 0x10) &&
              GetLastError() == ERROR_INVALID_FLAGS, "unknown hook flags are rejected");
    check(!SetWinEventHook(0x8000, 0x8005, nullptr, on_event, 0, 0, 4) &&
              GetLastError() == ERROR_HOOK_NEEDS_HMOD, "in-context hook needs a module");

    HWINEVENTHOOK hook = SetWinEventHook(TEST_EVENT_MIN, TEST_EVENT_MAX, nullptr, on_event, 0, 0, 0);
    check(hook != nullptr, "install WinEvent hook");
    check(IsWinEventHookInstalled(TEST_EVENT_MIN + 2), "installed hook covers its range");
    check(!IsWinEventHookInstalled(TEST_EVENT_MAX + 1), "installed hook excludes events beyond its range");
    DWORD caller_tid = GetCurrentThreadId();
    NotifyWinEvent(TEST_EVENT_MIN + 2, nullptr, 2, 3);
    pump_once();
    check(events == 1 && seen_event == TEST_EVENT_MIN + 2 && seen_hook == hook && seen_hwnd == nullptr &&
              seen_object == 2 && seen_child == 3 && seen_thread == caller_tid && seen_time != 0,
          "WinEvent callback receives event and source fields");
    check(UnhookWinEvent(hook), "unhook WinEvent");
    check(!IsWinEventHookInstalled(TEST_EVENT_MIN + 2), "unhooked range is not installed");
    check(!UnhookWinEvent((HWINEVENTHOOK)(ULONG_PTR)0x1234) && GetLastError() == ERROR_INVALID_HANDLE,
          "unknown WinEvent hook is rejected");

    events = 0;
    HWINEVENTHOOK skip = SetWinEventHook(TEST_EVENT_MIN, TEST_EVENT_MAX, nullptr, on_event, 0, 0, 2);
    check(skip != nullptr, "install skip-own-process hook");
    NotifyWinEvent(TEST_EVENT_MIN + 3, nullptr, 4, 5);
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
            NotifyWinEvent(TEST_EVENT_MIN + 4, nullptr, 6, 7);
            SetEvent(g_go);
            check(WaitForSingleObject(g_done, 5000) == WAIT_OBJECT_0 && events == 1 &&
                      seen_event == TEST_EVENT_MIN + 4 && seen_object == 6 && seen_child == 7 &&
                      seen_thread == caller_tid && callback_thread == g_worker_tid,
                  "WinEvent crosses to the thread that installed the hook");
        } else {
            SetEvent(g_go);
            check(FALSE, "worker installed WinEvent hook");
        }
        WaitForSingleObject(thread, 5000);
        CloseHandle(thread);
    }
    if (g_ready && g_go)
        queue_isolation();
    if (g_ready)
        CloseHandle(g_ready);
    if (g_go)
        CloseHandle(g_go);
    if (g_done)
        CloseHandle(g_done);

    cross_process();
    check(!failures, "U1 WINEVENT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
