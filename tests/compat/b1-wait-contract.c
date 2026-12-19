/* B1 wait regression: KiSignalWaiters predecessor chain, duplicate waits, fine timers, SMP IPIs. */
#include <mime/ntapi.h>
#include <mime/win32/winbase.h>
#include <mime/win32/mmsystem.h>

static unsigned failures;
static void check(BOOL ok, const char *s)
{
    DWORD n;
    HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(o, ok ? "PASS " : "FAIL ", 5, &n, 0);
    WriteFile(o, s, lstrlenA(s), &n, 0);
    WriteFile(o, "\r\n", 2, &n, 0);
    failures += !ok;
}

static HANDLE g_event, g_event2;
static DWORD WINAPI wait_all_dup(void *unused)
{
    (void)unused;
    HANDLE h[2];
    DuplicateHandle(GetCurrentProcess(), g_event, GetCurrentProcess(), &h[1], 0, FALSE, DUPLICATE_SAME_ACCESS);
    h[0] = g_event;
    DWORD r = WaitForMultipleObjects(2, h, TRUE, 5000);
    CloseHandle(h[1]);
    return r == WAIT_OBJECT_0 ? 0 : r + 1;
}
static DWORD WINAPI wait_any_one(void *unused)
{
    (void)unused;
    return WaitForSingleObject(g_event, 5000) == WAIT_OBJECT_0 ? 0 : 1;
}
static DWORD WINAPI wait_all_pair(void *unused)
{
    (void)unused;
    HANDLE h[2] = {g_event2, g_event};
    return WaitForMultipleObjects(2, h, TRUE, 5000) == WAIT_OBJECT_0 ? 0 : 1;
}

static void test_signal_predecessor(void)
{
    g_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    check(g_event != nullptr, "create manual reset event");
    HANDLE a = CreateThread(nullptr, 0, wait_all_dup, nullptr, 0, nullptr);
    HANDLE b = CreateThread(nullptr, 0, wait_any_one, nullptr, 0, nullptr);
    Sleep(60);
    SetEvent(g_event);
    DWORD wa = WaitForSingleObject(a, 3000), wb = WaitForSingleObject(b, 3000);
    DWORD ca = 0, cb = 0;
    GetExitCodeThread(a, &ca);
    GetExitCodeThread(b, &cb);
    check(wa == WAIT_OBJECT_0 && wb == WAIT_OBJECT_0 && ca == 0 && cb == 0,
          "duplicate WaitAll and WaitAny wake together");
    CloseHandle(a);
    CloseHandle(b);
    CloseHandle(g_event);

    g_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_event2 = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE c = CreateThread(nullptr, 0, wait_all_pair, nullptr, 0, nullptr);
    HANDLE d = CreateThread(nullptr, 0, wait_any_one, nullptr, 0, nullptr);
    Sleep(60);
    SetEvent(g_event);
    check(WaitForSingleObject(d, 3000) == WAIT_OBJECT_0, "WaitAny behind unsatisfied WaitAll wakes");
    check(WaitForSingleObject(c, 30) == WAIT_TIMEOUT, "unsatisfied WaitAll remains blocked");
    SetEvent(g_event2);
    check(WaitForSingleObject(c, 3000) == WAIT_OBJECT_0, "WaitAll wakes when second object signals");
    DWORD cc = 0, cd = 0;
    GetExitCodeThread(c, &cc);
    GetExitCodeThread(d, &cd);
    check(cc == 0 && cd == 0, "both wait results succeed");
    CloseHandle(c);
    CloseHandle(d);
    CloseHandle(g_event);
    CloseHandle(g_event2);
}

static void test_fine_timers(void)
{
    ULONG lo = 0, hi = 0, cur = 0;
    check(timeBeginPeriod(1) == 0 && NtQueryTimerResolution(&lo, &hi, &cur) == 0 && cur <= 10000,
          "one millisecond timer resolution requested");
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    LARGE_INTEGER freq, q0, q1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&q0);
    for (int i = 0; i < 10; i++)
        check(WaitForSingleObject(ev, 1) == WAIT_TIMEOUT, "relative 1ms wait times out");
    QueryPerformanceCounter(&q1);
    ULONGLONG elapsed = (ULONGLONG)((q1.QuadPart - q0.QuadPart) * 1000 / freq.QuadPart);
    ULONGLONG start;
    check(elapsed >= 5 && elapsed < 400, "fine resolution relative waits stay near interval");
    LARGE_INTEGER abs;
    GetSystemTimeAsFileTime((LPFILETIME)&abs);
    abs.QuadPart += 60 * 10000ll;
    start = GetTickCount64();
    NTSTATUS st = NtWaitForSingleObject(ev, FALSE, &abs);
    elapsed = GetTickCount64() - start;
    check(st == STATUS_TIMEOUT && elapsed >= 20 && elapsed < 400, "absolute deadline wait completes once");
    LARGE_INTEGER past;
    GetSystemTimeAsFileTime((LPFILETIME)&past);
    past.QuadPart -= 500 * 10000ll;
    start = GetTickCount64();
    st = NtWaitForSingleObject(ev, FALSE, &past);
    elapsed = GetTickCount64() - start;
    check(st == STATUS_TIMEOUT && elapsed < 100, "past absolute deadline returns immediately");
    LARGE_INTEGER rel = {.QuadPart = -60 * 10000ll};
    start = GetTickCount64();
    st = NtWaitForSingleObject(ev, FALSE, &rel);
    elapsed = GetTickCount64() - start;
    check(st == STATUS_TIMEOUT && elapsed >= 20 && elapsed < 400, "relative fine resolution wait completes once");
    CloseHandle(ev);
    timeEndPeriod(1);
}

static volatile LONG g_smp_stop, g_smp_done;
static DWORD WINAPI smp_worker(void *arg)
{
    volatile DWORD *p = arg;
    for (int i = 0; i < 5000 && !g_smp_stop; i++) {
        *p = (DWORD)i;
        if ((i & 63) == 0)
            Sleep(0);
    }
    InterlockedIncrement(&g_smp_done);
    return 0;
}

static void test_smp_ipi(void)
{
    DWORD count = GetActiveProcessorCount(0);
    if (count < 2)
        count = 2;
    if (count > 4)
        count = 4;
    HANDLE threads[4];
    volatile DWORD *pages[4];
    for (DWORD i = 0; i < count; i++) {
        pages[i] = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        check(pages[i] != nullptr, "allocate worker page");
        threads[i] = CreateThread(nullptr, 0, smp_worker, (void *)pages[i], 0, nullptr);
    }
    for (int round = 0; round < 100; round++) {
        void *p = VirtualAlloc(nullptr, 65536, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (p) {
            DWORD old;
            VirtualProtect(p, 65536, PAGE_READONLY, &old);
            VirtualProtect(p, 65536, PAGE_READWRITE, &old);
            VirtualFree(p, 0, MEM_RELEASE);
        }
    }
    g_smp_stop = 1;
    BOOL joined = TRUE;
    for (DWORD i = 0; i < count; i++) {
        if (WaitForSingleObject(threads[i], 5000) != WAIT_OBJECT_0)
            joined = FALSE;
        CloseHandle(threads[i]);
        if (pages[i]) VirtualFree((void *)pages[i], 0, MEM_RELEASE);
    }
    check(joined && g_smp_done == (LONG)count, "SMP workers survive repeated TLB shootdowns");
}

void mainCRTStartup(void)
{
    test_signal_predecessor();
    test_fine_timers();
    test_smp_ipi();
    check(failures == 0, "REGRESSION PASS b1-wait-contract");
    ExitProcess(failures != 0);
}
