#include <mime/win32/winbase.h>
#include <mime/win32/mmsystem.h>
extern int __cdecl _snprintf(char *, size_t, const char *, ...);
static unsigned failures, apcs;
static void check(BOOL ok, const char *s)
{
    DWORD n; HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(o, ok ? "PASS " : "FAIL ", 5, &n, 0);
    WriteFile(o, s, lstrlenA(s), &n, 0); WriteFile(o, "\r\n", 2, &n, 0); failures += !ok;
}
static VOID CALLBACK apc(ULONG_PTR value) { if (value == 42) apcs++; }
void mainCRTStartup(void)
{
    LARGE_INTEGER hz, a, b;
    QueryPerformanceFrequency(&hz);
    LONGLONG samples[64];
    for (unsigned i = 0; i < 64; i++) {
        QueryPerformanceCounter(&a); Sleep(1); QueryPerformanceCounter(&b);
        samples[i] = (b.QuadPart - a.QuadPart) * 1000000 / hz.QuadPart;
        check(samples[i] >= 500, "Sleep(1) does not complete immediately");
    }
    for (unsigned i = 1; i < 64; i++) for (unsigned k = i; k && samples[k] < samples[k-1]; k--) {
        LONGLONG v = samples[k]; samples[k] = samples[k-1]; samples[k-1] = v;
    }
    char line[160]; int len = _snprintf(line, sizeof(line), "METRIC Sleep1 p50_us=%lld p95_us=%lld p99_us=%lld\r\n", samples[31], samples[60], samples[63]);
    DWORD n; WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, len, &n, 0);
    check(timeBeginPeriod(1) == 0 && timeBeginPeriod(1) == 0, "nested timer resolution requests");
    ULONG lo, hi, current;
    check(NtQueryTimerResolution(&lo, &hi, &current) == 0 && current <= 10000, "requested resolution reported");
    check(timeEndPeriod(1) == 0, "first resolution release");
    check(NtQueryTimerResolution(&lo, &hi, &current) == 0 && current <= 10000, "nested request retained");
    check(timeEndPeriod(1) == 0, "second resolution release");
    HANDLE event = CreateEventW(0, TRUE, FALSE, 0);
    check(event && WaitForSingleObject(event, 0) == WAIT_TIMEOUT, "zero timeout remains immediate");
    QueryPerformanceCounter(&a); DWORD r = WaitForSingleObject(event, 5); QueryPerformanceCounter(&b);
    check(r == WAIT_TIMEOUT && (b.QuadPart-a.QuadPart)*1000/hz.QuadPart >= 4, "finite object timeout retained");
    SetEvent(event); check(WaitForSingleObject(event, INFINITE) == WAIT_OBJECT_0, "signaled object wakes infinite wait");
    check(QueueUserAPC(apc, GetCurrentThread(), 42) != 0, "queue alertable APC");
    check(SleepEx(5000, TRUE) == WAIT_IO_COMPLETION && apcs == 1, "alertable sleep delivers APC exactly once");
    CloseHandle(event);
    if (!failures) check(TRUE, "REGRESSION PASS game-timer-contract");
    ExitProcess(failures != 0);
}
