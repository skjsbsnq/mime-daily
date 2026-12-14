#include <mime/win32/winbase.h>

#define WORKERS 16
#define EXCL_ITERS 400
#define RW_ITERS 250
#define CV_ROUNDS 40

static SRWLOCK g_excl = SRWLOCK_INIT;
static HANDLE g_go;
static LONG g_excl_total;
static LONG g_excl_inside;
static LONG g_excl_fail;

static DWORD WINAPI excl_worker(PVOID context)
{
    ULONG id = (ULONG)(ULONG_PTR)context;
    WaitForSingleObject(g_go, INFINITE);
    for (ULONG i = 0; i < EXCL_ITERS; ++i) {
        if ((i & 7) == 0 && TryAcquireSRWLockExclusive(&g_excl)) {
            /* acquired via try */
        } else {
            AcquireSRWLockExclusive(&g_excl);
        }
        if (InterlockedIncrement(&g_excl_inside) != 1)
            InterlockedIncrement(&g_excl_fail);
        if (((i + id) & 31) == 0)
            SwitchToThread();
        g_excl_total++;
        InterlockedDecrement(&g_excl_inside);
        ReleaseSRWLockExclusive(&g_excl);
    }
    return 0;
}

static SRWLOCK g_rw = SRWLOCK_INIT;
static LONG g_rw_readers;
static LONG g_rw_writers;
static LONG g_rw_fail;
static LONG g_rw_writes;

static DWORD WINAPI rw_worker(PVOID context)
{
    ULONG id = (ULONG)(ULONG_PTR)context;
    BOOL writer = (id < 4);
    WaitForSingleObject(g_go, INFINITE);
    for (ULONG i = 0; i < RW_ITERS; ++i) {
        if (writer) {
            AcquireSRWLockExclusive(&g_rw);
            LONG w = InterlockedIncrement(&g_rw_writers);
            LONG r = InterlockedCompareExchange(&g_rw_readers, 0, 0);
            if (w != 1 || r != 0)
                InterlockedIncrement(&g_rw_fail);
            if ((i & 15) == 0)
                SwitchToThread();
            g_rw_writes++;
            InterlockedDecrement(&g_rw_writers);
            ReleaseSRWLockExclusive(&g_rw);
        } else {
            if ((i & 7) == 0 && TryAcquireSRWLockShared(&g_rw)) {
                /* acquired via try */
            } else {
                AcquireSRWLockShared(&g_rw);
            }
            InterlockedIncrement(&g_rw_readers);
            if (InterlockedCompareExchange(&g_rw_writers, 0, 0) != 0)
                InterlockedIncrement(&g_rw_fail);
            if (((i + id) & 31) == 0)
                SwitchToThread();
            InterlockedDecrement(&g_rw_readers);
            ReleaseSRWLockShared(&g_rw);
        }
    }
    return 0;
}

static SRWLOCK g_cv_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_cv_work = CONDITION_VARIABLE_INIT;
static CONDITION_VARIABLE g_cv_done = CONDITION_VARIABLE_INIT;
static ULONG g_cv_gen;
static ULONG g_cv_pending;
static BOOL g_cv_stop;
static LONG g_cv_jobs_done;

static DWORD WINAPI cv_worker(PVOID context)
{
    ULONG id = (ULONG)(ULONG_PTR)context;
    ULONG seen = 0;
    AcquireSRWLockExclusive(&g_cv_lock);
    for (;;) {
        while (!g_cv_stop && g_cv_gen == seen) {
            if (!SleepConditionVariableSRW(&g_cv_work, &g_cv_lock, INFINITE, 0)) {
                ReleaseSRWLockExclusive(&g_cv_lock);
                return 1;
            }
        }
        if (g_cv_stop) {
            ReleaseSRWLockExclusive(&g_cv_lock);
            return 0;
        }
        seen = g_cv_gen;
        InterlockedIncrement(&g_cv_jobs_done);
        if ((seen + id) % 7 == 0)
            SwitchToThread();
        if (--g_cv_pending == 0)
            WakeConditionVariable(&g_cv_done);
    }
}

static SRWLOCK g_term_lock = SRWLOCK_INIT;
static HANDLE g_term_ready;
static LONG g_term_acquired;

static DWORD WINAPI term_waiter(PVOID context)
{
    BOOL mark = context != nullptr;
    if (mark)
        SetEvent(g_term_ready);
    AcquireSRWLockExclusive(&g_term_lock);
    InterlockedIncrement(&g_term_acquired);
    ReleaseSRWLockExclusive(&g_term_lock);
    return 0;
}

static BOOL join_all(HANDLE threads[], ULONG count)
{
    if (WaitForMultipleObjects(count, threads, TRUE, 30000) != WAIT_OBJECT_0)
        return FALSE;
    for (ULONG i = 0; i < count; ++i) {
        DWORD code = 1;
        if (!GetExitCodeThread(threads[i], &code) || code || !CloseHandle(threads[i]))
            return FALSE;
    }
    return TRUE;
}

void mainCRTStartup(void)
{
    HANDLE threads[WORKERS];
    g_go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_go)
        ExitProcess(1);

    /* 1. Contended exclusive SRWLock handoff across 16 threads. */
    for (ULONG i = 0; i < WORKERS; ++i)
        if (!(threads[i] = CreateThread(nullptr, 0, excl_worker, (PVOID)(ULONG_PTR)i, 0, nullptr)))
            ExitProcess(2);
    SetEvent(g_go);
    if (!join_all(threads, WORKERS) || g_excl_fail || g_excl_total != WORKERS * EXCL_ITERS)
        ExitProcess(3);

    /* 2. Mixed shared readers + exclusive writers across 16 threads. */
    ResetEvent(g_go);
    for (ULONG i = 0; i < WORKERS; ++i)
        if (!(threads[i] = CreateThread(nullptr, 0, rw_worker, (PVOID)(ULONG_PTR)i, 0, nullptr)))
            ExitProcess(4);
    SetEvent(g_go);
    if (!join_all(threads, WORKERS) || g_rw_fail || g_rw_writes != 4 * RW_ITERS)
        ExitProcess(5);

    /* 3. 16-worker ConditionVariable + SRWLock WakeAllConditionVariable rounds. */
    for (ULONG i = 0; i < WORKERS; ++i)
        if (!(threads[i] = CreateThread(nullptr, 0, cv_worker, (PVOID)(ULONG_PTR)i, 0, nullptr)))
            ExitProcess(6);
    AcquireSRWLockExclusive(&g_cv_lock);
    for (ULONG r = 1; r <= CV_ROUNDS; ++r) {
        g_cv_pending = WORKERS;
        g_cv_gen = r;
        WakeAllConditionVariable(&g_cv_work);
        while (g_cv_pending > 0) {
            if (!SleepConditionVariableSRW(&g_cv_done, &g_cv_lock, 10000, 0))
                ExitProcess(7);
        }
    }
    g_cv_stop = TRUE;
    WakeAllConditionVariable(&g_cv_work);
    ReleaseSRWLockExclusive(&g_cv_lock);
    if (!join_all(threads, WORKERS) || g_cv_jobs_done != WORKERS * CV_ROUNDS)
        ExitProcess(8);

    /* 4. Surviving waiter still wakes if a parked peer is terminated. */
    g_term_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_term_ready)
        ExitProcess(9);
    AcquireSRWLockExclusive(&g_term_lock);
    HANDLE victim = CreateThread(nullptr, 0, term_waiter, (PVOID)1, 0, nullptr);
    HANDLE survivor = CreateThread(nullptr, 0, term_waiter, nullptr, 0, nullptr);
    if (!victim || !survivor)
        ExitProcess(10);
    WaitForSingleObject(g_term_ready, 5000);
    Sleep(30);
    if (!TerminateThread(victim, 99))
        ExitProcess(11);
    WaitForSingleObject(victim, 5000);
    CloseHandle(victim);
    ReleaseSRWLockExclusive(&g_term_lock);
    if (WaitForSingleObject(survivor, 10000) != WAIT_OBJECT_0 || g_term_acquired != 1)
        ExitProcess(12);
    CloseHandle(survivor);
    CloseHandle(g_term_ready);
    CloseHandle(g_go);

    DWORD count;
    const char msg[] = "REGRESSION PASS srw-condvar-herd\n";
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), msg, sizeof(msg) - 1, &count, nullptr);
    ExitProcess(0);
}
