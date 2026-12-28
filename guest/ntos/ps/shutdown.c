/*
 * session and machine shutdown. on windows winlogon starts it, csrss walks the processes from the highest shutdown
 * level down and has winsrv tell the windows of each, then the console handlers of what is left, before services
 * and the kernel finish. here the kernel does it all on one system thread, with a worker thread per process of a
 * level. the window manager's part is a callout.
 */
#include "../ntos.h"
#include "../cm/cm.h"
#include "../se/se.h"

#define CTRL_LOGOFF_EVENT 5
#define CTRL_SHUTDOWN_EVENT 6
#define MAX_BATCH 16
#define MAX_WAIT 5
/* the exit code csrss gives a process whose windows were told. */
#define STATUS_DBG_TERMINATE_PROCESS ((NTSTATUS)0x40010004L)
#define SHUTDOWN_PRIVILEGE 19

/* per process shutdown state: 0 not yet, 1 taken in a batch. */
#define PS_SHUTDOWN_TAKEN 1

typedef struct SHUTDOWN_SETTINGS {
    ULONG HungAppTimeout;
    ULONG WaitToKillTimeout;
    ULONG QuickTimeout;
    ULONG TerminateTimeout;
    ULONG ServiceTimeout; /* WaitToKillServiceTimeout. */
    BOOLEAN AutoEndTasks;
    BOOLEAN AllowBlocking;
} SHUTDOWN_SETTINGS;

/* Events and results belong to one generation, even after a bounded
 * wait returns and a new shutdown starts. */
typedef struct SHUTDOWN_REQUEST {
    LONG References;
    ULONG Generation;
    BOOLEAN Pending;
    BOOLEAN NotifyHost;
    BOOLEAN Replaced;
    BOOLEAN Refused;
    ULONG Flags;
    ULONG Reason;
    ULONG_PTR Requester;     /* the process that asked, for the log. */
    CHAR RequesterName[16];
    ULONG Control;
    ULONG64 DelayMs;
    ULONG LimitMs; /* limit for the whole shutdown, 0 for none. */
    NTSTATUS Result;
    KEVENT Cancel;   /* the request was aborted. */
    KEVENT Expire;   /* time ran out: everything left ends now. */
    KEVENT Finished; /* the thread is done. */
    SHUTDOWN_SETTINGS Settings;
    ULONG64 Deadline; /* milliseconds of interrupt time, 0 for none. */
} SHUTDOWN_REQUEST;

static struct {
    FAST_MUTEX Lock;
    BOOLEAN Ready;
    BOOLEAN Stopping;
    BOOLEAN NotifyDrainHost;
    ULONG Generation;
    SHUTDOWN_REQUEST *Current;
    /* The replacing caller retains the old request across the wait, even
     * after finish clears Current. Only that caller may launch its successor. */
    SHUTDOWN_REQUEST *Replacing;
    ULONG NextFlags;
} g;

static void retain_request(SHUTDOWN_REQUEST *r)
{
    __atomic_add_fetch(&r->References, 1, __ATOMIC_RELAXED);
}

static void release_request(SHUTDOWN_REQUEST *r)
{
    if (__atomic_sub_fetch(&r->References, 1, __ATOMIC_ACQ_REL) == 0)
        ExFreePool(r);
}

typedef struct BATCH {
    SHUTDOWN_REQUEST *Request;
    LONG References;
    LONG Pending;
    KEVENT Done;
} BATCH;

typedef struct WORKER {
    BATCH *Batch;
    PEPROCESS Process;
} WORKER;

static ULONG64 now_ms(void)
{
    return KeQueryInterruptTime() / 10000;
}

void PsShutdownInitialize(void)
{
    ExInitializeFastMutex(&g.Lock);
    g.Ready = TRUE;
}

/* ------------------------------------------------------------------ settings */

/* the timeout keys hold either a string or a dword. */
static ULONG read_number(PCWSTR key, PCWSTR name, ULONG fallback)
{
    UCHAR data[64];
    ULONG type = 0, length = sizeof(data) - sizeof(WCHAR);
    memset(data, 0, sizeof(data));
    if (!NT_SUCCESS(CmQueryValue(key, name, &type, data, &length)))
        return fallback;
    if (type == REG_DWORD && length >= sizeof(ULONG))
        return *(PULONG)data;
    if (type == REG_SZ || type == REG_EXPAND_SZ) {
        UNICODE_STRING text;
        ULONG value;
        RtlInitUnicodeString(&text, (PCWSTR)data);
        if (NT_SUCCESS(RtlUnicodeStringToInteger(&text, 10, &value)))
            return value;
    }
    return fallback;
}

#define KEY_DESKTOP_FORMAT L"\\REGISTRY\\USER\\S-1-5-21-%u-%u-%u-1001\\Control Panel\\Desktop"
#define KEY_CONTROL L"\\REGISTRY\\MACHINE\\SYSTEM\\CurrentControlSet\\Control"
#define KEY_POLICY L"\\REGISTRY\\MACHINE\\Software\\Policies\\Microsoft\\Windows\\System"
#define SERVICE_TIMEOUT_CAP 30000

/* read when a shutdown starts, with a default for each missing value. */
static void load_settings(SHUTDOWN_SETTINGS *s)
{
    WCHAR desktop[128];
    _snwprintf(desktop, RTL_NUMBER_OF(desktop) - 1, KEY_DESKTOP_FORMAT, HalBootInfo->user_sid[0],
               HalBootInfo->user_sid[1], HalBootInfo->user_sid[2]);
    desktop[RTL_NUMBER_OF(desktop) - 1] = 0;

    s->HungAppTimeout = read_number(desktop, L"HungAppTimeout", 5000);
    s->WaitToKillTimeout = read_number(desktop, L"WaitToKillAppTimeout", 20000);
    s->AutoEndTasks = read_number(desktop, L"AutoEndTasks", 0) != 0;
    s->QuickTimeout = read_number(desktop, L"CriticalAppShutdownTimeout", 500);
    if (!s->QuickTimeout)
        s->QuickTimeout = 500;

    s->TerminateTimeout = read_number(KEY_CONTROL, L"ProcessTerminateTimeout", 500);
    s->ServiceTimeout = read_number(KEY_CONTROL, L"WaitToKillServiceTimeout", 20000);
    if (s->ServiceTimeout > SERVICE_TIMEOUT_CAP)
        s->ServiceTimeout = SERVICE_TIMEOUT_CAP;
    s->AllowBlocking = read_number(KEY_POLICY, L"AllowBlockingAppsAtShutdown", 0) != 0;
}

/* ------------------------------------------------------------------ waiting */

static NTSTATUS wait_objects(PVOID *objects, ULONG count, ULONG64 timeout_ms)
{
    LARGE_INTEGER t;
    KWAIT_BLOCK blocks[MAX_WAIT];
    if (count > MAX_WAIT)
        return STATUS_INVALID_PARAMETER;
    t.QuadPart = -(LONGLONG)(timeout_ms * 10000);
    return KeWaitForMultipleObjects(count, objects, WaitAny, Executive, KernelMode, FALSE,
                                    timeout_ms == ~0ull ? nullptr : &t, blocks);
}

/* clips a wait to the shutdown's own limit. */
static ULONG64 allowed(SHUTDOWN_REQUEST *r, ULONG64 wanted)
{
    if (!r->Deadline)
        return wanted;
    ULONG64 now = now_ms();
    ULONG64 left = r->Deadline > now ? r->Deadline - now : 0;
    return left < wanted ? left : wanted;
}

/* ------------------------------------------------------------------ one process */

static void kill_process(SHUTDOWN_REQUEST *r, PEPROCESS process, NTSTATUS status)
{
    KiLogPrintf("shutdown: ending process %u (%s) level %x", (ULONG)(ULONG_PTR)process->UniqueProcessId,
                process->ImageFileName, process->ShutdownLevel);
    PspTerminateProcess(process, status);
    if (process->Exited)
        return;
    /* windows waits ProcessTerminateTimeout for it and goes on whatever happens. */
    PVOID objects[2] = {&process->Pcb, &r->Cancel};
    wait_objects(objects, 1, allowed(r, r->Settings.TerminateTimeout));
    if (!process->Exited)
        KiLogPrintf("shutdown: process %u (%s) is still there after %u ms", (ULONG)(ULONG_PTR)process->UniqueProcessId,
                    process->ImageFileName, r->Settings.TerminateTimeout);
}

/* extra time for the service control manager on top of its service timeout: services are asked to prepare first. */
#define SERVICE_PREPARE_ALLOWANCE_MS 10000
#define HANDLER_EXIT_GRACE_MS 1000

/*
 * a process with no window, or whose windows did not end it, gets its console handler run on a new thread. that
 * thread exiting with the event as its code means the handler took the event, and the process is then ended here.
 * a process with no handler, or that does not end in time, is ended at once.
 */
static void ctrl_shutdown(SHUTDOWN_REQUEST *r, PEPROCESS process)
{
    ULONG event = (r->Flags & MX_EWX_MACHINE) ? CTRL_SHUTDOWN_EVENT : CTRL_LOGOFF_EVENT;
    PETHREAD handler = nullptr;
    PVOID routine = process->ConsoleCtrlRoutine;
    if (!routine || !NT_SUCCESS(PspCreateUserThread(process, routine, (PVOID)(ULONG_PTR)event, FALSE, 0, 0, &handler))) {
        kill_process(r, process, STATUS_CONTROL_C_EXIT);
        return;
    }

    ULONG64 wait = r->Settings.WaitToKillTimeout;
    if ((r->Flags & EWX_QUICKRESOLVE) && r->Settings.QuickTimeout < wait)
        wait = r->Settings.QuickTimeout;
    if (process->ServiceController)
        wait = (ULONG64)r->Settings.ServiceTimeout + SERVICE_PREPARE_ALLOWANCE_MS;

    enum { PROCESS_ENDED, HANDLER_ENDED };
    PVOID objects[4] = {&process->Pcb, &handler->Tcb, &r->Cancel, &r->Expire};
    NTSTATUS woken = wait_objects(objects, 4, allowed(r, wait));
    if (woken == STATUS_WAIT_0 + PROCESS_ENDED) {
        ObDereferenceObject(handler);
        return;
    }
    if (woken == STATUS_WAIT_0 + HANDLER_ENDED) {
        if ((ULONG)handler->ExitStatus == event) {
            ObDereferenceObject(handler);
            PspTerminateProcess(process, STATUS_CONTROL_C_EXIT);
            return;
        }
        /* the handler ended without taking the event: the program may still be leaving by itself. */
        PVOID leaving[1] = {&process->Pcb};
        wait_objects(leaving, 1, allowed(r, HANDLER_EXIT_GRACE_MS));
    }
    ObDereferenceObject(handler);
    if (!process->Exited)
        kill_process(r, process, STATUS_CONTROL_C_EXIT);
}

static void leave_batch(BATCH *batch)
{
    if (__atomic_sub_fetch(&batch->References, 1, __ATOMIC_ACQ_REL) == 0) {
        release_request(batch->Request);
        ExFreePool(batch);
    }
}

static void finish_one(BATCH *batch)
{
    if (__atomic_sub_fetch(&batch->Pending, 1, __ATOMIC_ACQ_REL) == 0)
        KeSetEvent(&batch->Done, 0, FALSE);
}

static void NTAPI process_worker(PVOID context)
{
    WORKER *w = context;
    PEPROCESS process = w->Process;
    BATCH *batch = w->Batch;
    SHUTDOWN_REQUEST *r = batch->Request;
    MX_SHUTDOWN_CONTEXT ctx = {};
    ctx.Flags = r->Flags;
    ctx.HungTimeout = r->Settings.HungAppTimeout;
    ctx.KillTimeout = r->Settings.WaitToKillTimeout;
    ctx.QuickTimeout = r->Settings.QuickTimeout;
    ctx.AutoEndTasks = r->Settings.AutoEndTasks;
    ctx.AllowBlocking = r->Settings.AllowBlocking;
    ctx.Cancel = &r->Cancel;
    ctx.Expire = &r->Expire;
    ctx.Deadline = r->Deadline;
    ULONG result = KeReadStateEvent(&r->Finished) ? MX_SHUTDOWN_PROCESS_CANCEL
                                                  : PsWin32ShutdownProcess(process, &ctx);
    KiLogPrintf("shutdown: process %u (%s) level %x windows answered %u", (ULONG)(ULONG_PTR)process->UniqueProcessId,
                process->ImageFileName, process->ShutdownLevel, result);
    if (!process->Exited && !KeReadStateEvent(&r->Finished)) {
        if (result == MX_SHUTDOWN_PROCESS_PASS)
            ctrl_shutdown(r, process);
        else if (result == MX_SHUTDOWN_PROCESS_DONE)
            kill_process(r, process, STATUS_DBG_TERMINATE_PROCESS);
        else if (result == MX_SHUTDOWN_PROCESS_CANCEL) {
            ExAcquireFastMutex(&g.Lock);
            if (g.Current == r && !r->Replaced) {
                r->Refused = TRUE;
                KeSetEvent(&r->Cancel, 0, FALSE);
            }
            ExReleaseFastMutex(&g.Lock);
        }
    }
    ObDereferenceObject(process);
    ExFreePool(w);
    finish_one(batch);
    leave_batch(batch);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ------------------------------------------------------------------ levels */

/* session 0 processes, the services, take part only in a machine shutdown, not a logoff. */
static BOOLEAN takes_part(SHUTDOWN_REQUEST *r, PEPROCESS p)
{
    return p->SessionId != 0 || (r->Flags & MX_EWX_MACHINE);
}

/* takes the processes of the highest level not yet taken, and marks them. */
static ULONG take_batch(SHUTDOWN_REQUEST *r, PEPROCESS *out)
{
    ULONG count = 0, level = 0;
    ULONG64 s = KiAcquireDispatcherLock();
    for (PLIST_ENTRY e = PsActiveProcessHead.Flink; e != &PsActiveProcessHead; e = e->Flink) {
        PEPROCESS p = CONTAINING_RECORD(e, EPROCESS, ActiveProcessLinks);
        if (p->SystemProcess || p->Terminating || p->Exited || p->ShutdownState || !takes_part(r, p))
            continue;
        if (!count || p->ShutdownLevel > level)
            level = p->ShutdownLevel;
        count++;
    }
    count = 0;
    for (PLIST_ENTRY e = PsActiveProcessHead.Flink; e != &PsActiveProcessHead && count < MAX_BATCH; e = e->Flink) {
        PEPROCESS p = CONTAINING_RECORD(e, EPROCESS, ActiveProcessLinks);
        if (p->SystemProcess || p->Terminating || p->Exited || p->ShutdownState || p->ShutdownLevel != level ||
            !takes_part(r, p))
            continue;
        p->ShutdownState = PS_SHUTDOWN_TAKEN;
        ObReferenceObject(p);
        out[count++] = p;
    }
    KiReleaseDispatcherLock(s);
    return count;
}

static NTSTATUS run_batch(SHUTDOWN_REQUEST *r, PEPROCESS *processes, ULONG count)
{
    BATCH *batch = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*batch), KI_TAG('S', 'h', 'B', 't'));
    if (!batch)
        return STATUS_INSUFFICIENT_RESOURCES;
    retain_request(r);
    batch->Request = r;
    batch->References = 1;
    batch->Pending = (LONG)count;
    KeInitializeEvent(&batch->Done, NotificationEvent, FALSE);
    for (ULONG i = 0; i < count; i++) {
        WORKER *w = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*w), KI_TAG('S', 'h', 'W', 'k'));
        if (w) {
            w->Batch = batch;
            w->Process = processes[i];
            ObReferenceObject(w->Process);
            __atomic_add_fetch(&batch->References, 1, __ATOMIC_RELAXED);
            if (NT_SUCCESS(PsCreateSystemThread(nullptr, 0, nullptr, nullptr, nullptr, process_worker, w)))
                continue;
            leave_batch(batch);
            ObDereferenceObject(w->Process);
            ExFreePool(w);
        }
        PspTerminateProcess(processes[i], STATUS_CONTROL_C_EXIT);
        finish_one(batch);
    }

    NTSTATUS status = STATUS_SUCCESS;
    PVOID objects[] = {&batch->Done, &r->Expire};
    /* Only a zero limit permits an unbounded wait. Keep an already
     * signalled expiry in the wait set. */
    if (wait_objects(objects, 2, allowed(r, ~0ull)) != STATUS_WAIT_0) {
        KeSetEvent(&r->Expire, 0, FALSE);
        if (wait_objects(objects, 1, 10000) != STATUS_WAIT_0) {
            for (ULONG i = 0; i < count; i++)
                if (!processes[i]->Exited)
                    PspTerminateProcess(processes[i], STATUS_SYSTEM_SHUTDOWN);
            if (wait_objects(objects, 1, 10000) != STATUS_WAIT_0)
                status = STATUS_DEVICE_BUSY;
        }
    }
    leave_batch(batch);
    return status;
}

static void NTAPI limit_thread(PVOID context)
{
    SHUTDOWN_REQUEST *r = context;
    PVOID objects[] = {&r->Finished};
    if (wait_objects(objects, 1, allowed(r, r->LimitMs)) == STATUS_TIMEOUT) {
        KiLogPrintf("shutdown: request %u reached its %u ms limit", r->Generation, r->LimitMs);
        KeSetEvent(&r->Expire, 0, FALSE);
    }
    release_request(r);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* processes still alive are to be asked again. */
static void reset_taken(void)
{
    ULONG64 s = KiAcquireDispatcherLock();
    for (PLIST_ENTRY e = PsActiveProcessHead.Flink; e != &PsActiveProcessHead; e = e->Flink)
        CONTAINING_RECORD(e, EPROCESS, ActiveProcessLinks)->ShutdownState = 0;
    KiReleaseDispatcherLock(s);
}

static NTSTATUS user_phase(SHUTDOWN_REQUEST *r)
{
    PEPROCESS batch[MAX_BATCH];
    if (r->Control & MX_SHUTDOWN_IMMEDIATE)
        return KeReadStateEvent(&r->Cancel) ? STATUS_CANCELLED : STATUS_SUCCESS;
    ULONG count;
    while (!KeReadStateEvent(&r->Cancel)) {
        count = take_batch(r, batch);
        if (!count)
            return STATUS_SUCCESS;
        NTSTATUS status = run_batch(r, batch, count);
        /* take_batch owns the references used for timeout enumeration. */
        for (ULONG i = 0; i < count; i++)
            ObDereferenceObject(batch[i]);
        if (!NT_SUCCESS(status))
            return status;
    }
    return STATUS_CANCELLED;
}

/* ------------------------------------------------------------------ the machine */

/* Services may still be releasing files after the notification phase. This fits
 * inside the normal host's extra 30-second shutdown margin. */
#define PROCESS_EXIT_DRAIN_MS 20000u
#define PROCESS_EXIT_SHORT_DRAIN_MS 5000u
#define PROCESS_EXIT_POLL_MS 50u

/* ends what is left and waits for handles and mappings to be released. */
static NTSTATUS end_everything(ULONG timeout_ms)
{
    ULONG64 start = now_ms();
    for (;;) {
        PEPROCESS wait_for = nullptr;
        ULONG64 s = KiAcquireDispatcherLock();
        for (PLIST_ENTRY e = PsActiveProcessHead.Flink; e != &PsActiveProcessHead; e = e->Flink) {
            PEPROCESS p = CONTAINING_RECORD(e, EPROCESS, ActiveProcessLinks);
            /* A direct NtShutdownSystem caller is still running the drain. */
            if (p->SystemProcess || p->Exited || p == PsCurrentProcess())
                continue;
            if (!p->Terminating)
                PspTerminateProcess(p, STATUS_SYSTEM_SHUTDOWN);
            if (!wait_for) {
                wait_for = p;
                ObReferenceObject(p);
            }
        }
        KiReleaseDispatcherLock(s);
        /* Rescan after every wait, even at the deadline: a process may have just exited. */
        ULONG64 elapsed = now_ms() - start;
        if (!wait_for) {
            KiLogPrintf("shutdown: process cleanup completed after %u ms", (ULONG)elapsed);
            return STATUS_SUCCESS;
        }
        if (elapsed >= timeout_ms) {
            if (wait_for->Exited) {
                ObDereferenceObject(wait_for);
                continue;
            }
            KiLogPrintf("shutdown: still waiting for process %u (%.15s) after %u ms",
                        (ULONG)(ULONG_PTR)wait_for->UniqueProcessId, wait_for->ImageFileName, (ULONG)elapsed);
            ObDereferenceObject(wait_for);
            return STATUS_DEVICE_BUSY;
        }
        ULONG slice = timeout_ms - (ULONG)elapsed;
        if (slice > PROCESS_EXIT_POLL_MS)
            slice = PROCESS_EXIT_POLL_MS;
        LARGE_INTEGER t = {.QuadPart = -(LONGLONG)slice * 10000};
        KeWaitForSingleObject(&wait_for->Pcb, Executive, KernelMode, FALSE, &t);
        ObDereferenceObject(wait_for);
    }
}

static NTSTATUS drain_files(void)
{
    NTSTATUS mapped = MmFlushAllMappedFiles();
    NTSTATUS buffered = FsWbFlushAll();
    return NT_SUCCESS(mapped) ? buffered : mapped;
}

static void report_host_failure(NTSTATUS status)
{
    HalHypercallUnlocked(MIME_HC_BOOT_DRIVER, 4, (ULONG)status, 0, 0, 0, 0, nullptr);
}

static NTSTATUS stop_machine(ULONG action, BOOLEAN short_drain, SHUTDOWN_REQUEST *request)
{
    BOOLEAN direct_force = !request && short_drain;
    ExAcquireFastMutex(&g.Lock);
    if (g.Stopping) {
        if (direct_force)
            g.NotifyDrainHost = TRUE;
        ExReleaseFastMutex(&g.Lock);
        return STATUS_SHUTDOWN_IN_PROGRESS;
    }
    if (request && request->Replaced) {
        ExReleaseFastMutex(&g.Lock);
        return STATUS_CANCELLED;
    }
    /* A machine drain owns all outstanding host stops. A direct drain
     * can also take over between the old thread finishing and the new
     * caller reacquiring the lock. */
    SHUTDOWN_REQUEST *owner = g.Replacing ? g.Replacing : g.Current;
    g.NotifyDrainHost = owner && owner->NotifyHost;
    if (owner)
        owner->NotifyHost = FALSE;
    g.Replacing = nullptr;
    if (direct_force && g.Current) {
        /* A direct forced request now owns the outcome of the machine
         * drain. The previous worker cannot retry it or report it twice. */
        g.Current->Replaced = TRUE;
        KeSetEvent(&g.Current->Cancel, 0, FALSE);
        KeSetEvent(&g.Current->Expire, 0, FALSE);
    }
    g.Stopping = TRUE;
    ULONG64 by[2] = {};
    ULONG control = 0;
    if (g.Current) {
        control = g.Current->Control;
        memcpy(by, g.Current->RequesterName, sizeof(by));
    }
    ExReleaseFastMutex(&g.Lock);
    KiLogPrintf("shutting down, action %u", action);

    /* Check retained writes before tearing down the remaining processes.
       Drain again after their handles and mappings have been released. */
    NTSTATUS status = drain_files();
    if (NT_SUCCESS(status))
        status = end_everything(short_drain ? PROCESS_EXIT_SHORT_DRAIN_MS : PROCESS_EXIT_DRAIN_MS);
    if (NT_SUCCESS(status)) {
        if (!(control & MX_SHUTDOWN_IMMEDIATE))
            TmShutdownSystem();
        status = drain_files();
    }
    if (NT_SUCCESS(status))
        status = CmpJournalShutdown();
    if (NT_SUCCESS(status))
        status = MimeFsHostStatus(HalHypercallUnlocked(MIME_HC_FS_SYNC, MIME_FS_VOLUME_SYSTEM,
                                                        0, 0, 0, 0, 0, nullptr), FALSE);
    if (!NT_SUCCESS(status)) {
        KiLogPrintf("shutdown: action %u stopped with status %08x", action, status);
        reset_taken();
        ExAcquireFastMutex(&g.Lock);
        /* The session reports a direct forced call's return value. */
        if (g.NotifyDrainHost && !direct_force)
            report_host_failure(status);
        g.NotifyDrainHost = FALSE;
        g.Stopping = FALSE;
        ExReleaseFastMutex(&g.Lock);
        return status;
    }
    /* the host starts the machine again after a restart, and names the program that asked. */
    HalHypercall(MIME_HC_HALT, 0, action == ShutdownReboot, by[0], by[1], 0, 0, nullptr);
    for (;;)
        KiPause();
}

NTSTATUS PsShutdownSystem(ULONG action, BOOLEAN short_drain)
{
    return stop_machine(action, short_drain, nullptr);
}

static void finish(SHUTDOWN_REQUEST *r, NTSTATUS status)
{
    if (!NT_SUCCESS(status))
        reset_taken();
    ExAcquireFastMutex(&g.Lock);
    if (r->NotifyHost && !r->Replaced && !NT_SUCCESS(status))
        report_host_failure(status);
    r->Pending = FALSE;
    r->Result = status;
    KeSetEvent(&r->Finished, 0, FALSE);
    g.Current = nullptr;
    ExReleaseFastMutex(&g.Lock);
    release_request(r);
}

static NTSTATUS execute_request(SHUTDOWN_REQUEST *r)
{
    if (r->DelayMs) {
        PVOID objects[] = {&r->Cancel};
        NTSTATUS waited = wait_objects(objects, 1, r->DelayMs);
        ExAcquireFastMutex(&g.Lock);
        r->Pending = FALSE;
        ExReleaseFastMutex(&g.Lock);
        if (waited != STATUS_TIMEOUT || KeReadStateEvent(&r->Cancel))
            return STATUS_CANCELLED;
    }
    load_settings(&r->Settings);
    KiLogPrintf("shutdown: flags %08x reason %08x from process %u (%.15s), hung %u wait to kill %u", r->Flags, r->Reason,
                (ULONG)r->Requester, r->RequesterName, r->Settings.HungAppTimeout, r->Settings.WaitToKillTimeout);
    if (r->LimitMs) {
        retain_request(r);
        NTSTATUS status = PsCreateSystemThread(nullptr, 0, nullptr, nullptr, nullptr, limit_thread, r);
        if (!NT_SUCCESS(status)) {
            release_request(r);
            return status;
        }
    }
    NTSTATUS status = user_phase(r);
    ExAcquireFastMutex(&g.Lock);
    BOOLEAN retry = status == STATUS_CANCELLED && r->Refused && !r->Replaced &&
                    (r->Control & MX_SHUTDOWN_RETRY_FORCED) && !g.Stopping;
    if (retry) {
        KeClearEvent(&r->Cancel);
        r->Refused = FALSE;
        r->Flags |= EWX_FORCE;
    }
    ExReleaseFastMutex(&g.Lock);
    if (retry) {
        reset_taken();
        status = user_phase(r);
    }
    if (NT_SUCCESS(status) && (r->Flags & MX_EWX_MACHINE)) {
        ULONG action = (r->Flags & EWX_REBOOT) ? ShutdownReboot :
                       (r->Flags & (EWX_POWEROFF | EWX_HYBRID_SHUTDOWN)) ? ShutdownPowerOff : ShutdownNoReboot;
        status = stop_machine(action, (r->Control & MX_SHUTDOWN_IMMEDIATE) != 0, r);
    }
    if (NT_SUCCESS(status) && (r->Control & MX_SHUTDOWN_IMMEDIATE))
        status = end_everything(PROCESS_EXIT_SHORT_DRAIN_MS);
    return status;
}

static void NTAPI shutdown_thread(PVOID context)
{
    SHUTDOWN_REQUEST *r = context;
    NTSTATUS status = execute_request(r);
    finish(r, status);
    PsTerminateSystemThread(status);
}

/* ------------------------------------------------------------------ requests */

/* a shutdown can be aborted during its countdown, not once programs are being told. */
NTSTATUS MimeShutdownAbort(void)
{
    ExAcquireFastMutex(&g.Lock);
    SHUTDOWN_REQUEST *r = g.Current;
    BOOLEAN active = r && r->Pending && !g.Stopping;
    if (active) {
        retain_request(r);
        r->Pending = FALSE;
        KeSetEvent(&r->Cancel, 0, FALSE);
    }
    ExReleaseFastMutex(&g.Lock);
    if (active) {
        /* the next request finds nothing left of this one. */
        PVOID done[1] = {&r->Finished};
        wait_objects(done, 1, 5000);
        release_request(r);
    }
    return active ? STATUS_SUCCESS : STATUS_NOT_FOUND;
}

/*
 * a second request while one runs does nothing if it asks for no more than the first, as windows answers 259 then.
 * it ends the first and starts over if it adds shutdown, reboot or force, and is busy if it is a logoff during a
 * shutdown. strict requests, from InitiateSystemShutdownEx, fail instead of joining.
 */
NTSTATUS MimeShutdownStart(ULONG flags, ULONG reason, ULONG delay_seconds, ULONG control, ULONG limit_ms,
                           BOOLEAN strict, BOOLEAN wait)
{
    if (!g.Ready)
        return STATUS_NOT_IMPLEMENTED;
    if (flags & (EWX_REBOOT | EWX_POWEROFF | EWX_HYBRID_SHUTDOWN))
        flags |= EWX_SHUTDOWN;
    BOOLEAN host = !wait && limit_ms && reason == MX_SHUTDOWN_REASON_HOST;
    BOOLEAN notify = host;
    ExAcquireFastMutex(&g.Lock);
    if (g.Stopping) {
        if (host)
            g.NotifyDrainHost = TRUE;
        ExReleaseFastMutex(&g.Lock);
        return STATUS_SHUTDOWN_IN_PROGRESS;
    }
    SHUTDOWN_REQUEST *r = g.Replacing ? g.Replacing : g.Current;
    if (r) {
        ULONG active_flags = g.Replacing ? g.NextFlags : r->Flags;
        NTSTATUS answer = STATUS_RETRY;
        if (strict)
            answer = STATUS_SHUTDOWN_IN_PROGRESS;
        else if (!(flags & EWX_SHUTDOWN) && (active_flags & EWX_SHUTDOWN))
            answer = STATUS_DEVICE_BUSY;
        else if (!(flags & ~active_flags & (EWX_SHUTDOWN | EWX_REBOOT | EWX_FORCE)))
            answer = STATUS_SUCCESS;
        /* A cancelled worker left after a timeout or direct force has no
         * successor to join. A live handoff accepts compatible joins only. */
        if (r->Replaced && !g.Replacing && !strict)
            answer = STATUS_RETRY;
        if (answer != STATUS_RETRY || r->Replaced) {
            if (host && answer == STATUS_SUCCESS)
                r->NotifyHost = TRUE;
            ExReleaseFastMutex(&g.Lock);
            return answer;
        }
        /* it asks for more than the running one: that one ends and this one replaces it. */
        retain_request(r);
        g.Replacing = r;
        g.NextFlags = flags;
        r->NotifyHost |= host;
        r->Replaced = TRUE;
        KeSetEvent(&r->Cancel, 0, FALSE);
        ExReleaseFastMutex(&g.Lock);
        PVOID done[1] = {&r->Finished};
        wait_objects(done, 1, 30000);
        ExAcquireFastMutex(&g.Lock);
        if (g.Replacing != r) {
            /* A direct drain took the notification and owns its result. */
            ExReleaseFastMutex(&g.Lock);
            release_request(r);
            return STATUS_SHUTDOWN_IN_PROGRESS;
        }
        g.Replacing = nullptr;
        notify = r->NotifyHost;
        r->NotifyHost = FALSE;
        if (g.Current == r) {
            /* The old thread has not finished within the replacement wait. */
            if (notify && !host)
                report_host_failure(STATUS_RETRY);
            ExReleaseFastMutex(&g.Lock);
            release_request(r);
            return STATUS_RETRY;
        }
        release_request(r);
    }
    r = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*r), KI_TAG('S', 'h', 'R', 'q'));
    if (!r) {
        /* The session already reports immediate errors to a host submitter. */
        if (notify && !host)
            report_host_failure(STATUS_INSUFFICIENT_RESOURCES);
        ExReleaseFastMutex(&g.Lock);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    r->References = 1; /* shutdown_thread */
    r->Generation = ++g.Generation;
    r->NotifyHost = notify;
    r->Pending = delay_seconds != 0;
    r->Flags = flags;
    r->Reason = reason;
    PEPROCESS requester = PsGetCurrentProcess();
    r->Requester = (ULONG_PTR)requester->UniqueProcessId;
    memcpy(r->RequesterName, requester->ImageFileName, sizeof(r->RequesterName));
    r->Control = control;
    r->DelayMs = (ULONG64)delay_seconds * 1000;
    r->LimitMs = limit_ms;
    r->Deadline = limit_ms ? now_ms() + r->DelayMs + limit_ms : 0;
    r->Result = STATUS_PENDING;
    KeInitializeEvent(&r->Cancel, NotificationEvent, FALSE);
    KeInitializeEvent(&r->Expire, NotificationEvent, FALSE);
    KeInitializeEvent(&r->Finished, NotificationEvent, FALSE);
    g.Current = r;
    NTSTATUS status = PsCreateSystemThread(nullptr, 0, nullptr, nullptr, nullptr, shutdown_thread, r);
    if (!NT_SUCCESS(status)) {
        g.Current = nullptr;
        if (notify && !host)
            report_host_failure(status);
    } else if (wait)
        retain_request(r);
    ExReleaseFastMutex(&g.Lock);
    if (!NT_SUCCESS(status))
        release_request(r);
    if (!NT_SUCCESS(status) || !wait)
        return status;
    PVOID done[1] = {&r->Finished};
    /* a user mode wait, so the caller can be ended by the shutdown too. */
    NTSTATUS waited = KeWaitForMultipleObjects(1, done, WaitAny, UserRequest, UserMode, FALSE, nullptr, nullptr);
    status = waited == STATUS_WAIT_0 ? r->Result : waited;
    release_request(r);
    return status;
}

/* ------------------------------------------------------------------ services */

BOOLEAN NTAPI MimeCurrentHasPrivilege(ULONG privilege)
{
    return SepSinglePrivilegeCheck(privilege, UserMode);
}

ULONG NTAPI MimeProcessShutdownFlags(PEPROCESS process)
{
    return process->ShutdownFlags;
}

NTSTATUS NTAPI NtShutdownSystem(SHUTDOWN_ACTION action)
{
    if ((ULONG)action > ShutdownPowerOff)
        return STATUS_INVALID_PARAMETER;
    if (!SepSinglePrivilegeCheck(SHUTDOWN_PRIVILEGE, KeGetPreviousMode()))
        return STATUS_PRIVILEGE_NOT_HELD;
    return PsShutdownSystem((ULONG)action, FALSE);
}

/*
 * sleep, hibernate or shutdown. it needs the shutdown privilege. there is no sleep or hibernate state here, so an
 * allowed request is refused as not supported, a guess at what a machine without those states answers.
 */
NTSTATUS NTAPI NtInitiatePowerAction(ULONG action, ULONG lightest_state, ULONG flags, BOOLEAN asynchronous)
{
    if (action > 8 || lightest_state > 7)
        return STATUS_INVALID_PARAMETER;
    if (!SepSinglePrivilegeCheck(SHUTDOWN_PRIVILEGE, KeGetPreviousMode()))
        return STATUS_PRIVILEGE_NOT_HELD;
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS NTAPI NtSetSystemInformation(SYSTEM_INFORMATION_CLASS klass, PVOID info, ULONG length)
{
    enum { SystemErrorPortInformation = 114 };
    if ((ULONG)klass == SystemErrorPortInformation)
        return ExpSetErrorPort(info, length);
    if (klass == SystemProcessorMicrocodeUpdateInformation) {
        if (!SepSinglePrivilegeCheck(SE_LOAD_DRIVER_PRIVILEGE, KeGetPreviousMode()))
            return STATUS_PRIVILEGE_NOT_HELD;
        /* The HAL exposes the revision supplied by the host. Updates are owned by the host. */
        return STATUS_NOT_SUPPORTED;
    }
    if ((ULONG)klass == SystemMimePoolInformation) {
        ULONG operation;
        if (length != sizeof(operation) || !NT_SUCCESS(KiCopyFromUser(&operation, info, sizeof(operation))))
            return STATUS_INFO_LENGTH_MISMATCH;
        return MiSpecialPoolSelfTest(operation);
    }
    if ((ULONG)klass != MX_SYSTEM_SHUTDOWN_REQUEST)
        return STATUS_INVALID_INFO_CLASS;
    MX_SHUTDOWN_REQUEST request;
    if (length != sizeof(request))
        return STATUS_INFO_LENGTH_MISMATCH;
    if (!NT_SUCCESS(KiCopyFromUser(&request, info, sizeof(request))))
        return STATUS_ACCESS_VIOLATION;
    if (!SepSinglePrivilegeCheck(SHUTDOWN_PRIVILEGE, KeGetPreviousMode()))
        return STATUS_PRIVILEGE_NOT_HELD;
    if (request.Control & MX_SHUTDOWN_ABORT)
        return MimeShutdownAbort();
    if (request.Flags & ~(ULONG)MX_EWX_VALID)
        return STATUS_INVALID_PARAMETER;
    return MimeShutdownStart(request.Flags, request.Reason, request.Delay, request.Control & ~MX_SHUTDOWN_ABORT, 0, TRUE,
                             FALSE);
}
