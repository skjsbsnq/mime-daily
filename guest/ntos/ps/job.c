/*
 * job objects: a set of processes, their limits and the completion port told about them. a process joins its
 * creator's job unless it breaks away, and leaves it when it exits. closing the last handle of a job with
 * JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE ends every process in it.
 *
 * jobs nest as on windows 8 and later: assigning a process already in a job to another job makes the second a
 * child of the first, if it has no parent, process or child yet, and the process stays in the first. a process is
 * in its job and every job above it, and each job counts, notifies, ends and limits the processes below it.
 * enforced: kill on close, the breakaway flags, the active process limit, the process and job commit limits, the
 * error mode die on unhandled exception forces, the private global atom table and the ui restrictions, which win32k
 * reads with MimeProcessUiLimits. time limits, affinity and priority are only recorded. a process over the active
 * limit is not created or assigned, with STATUS_QUOTA_EXCEEDED, and like windows the port is told the limit was hit
 * and the refused process left.
 */
#include "../ntos.h"

#define JOB_OBJECT_ASSIGN_PROCESS 0x0001
#define JOB_OBJECT_SET_ATTRIBUTES 0x0002
#define JOB_OBJECT_QUERY 0x0004
#define JOB_OBJECT_TERMINATE 0x0008
#define JOB_OBJECT_ALL_ACCESS (STANDARD_RIGHTS_REQUIRED | SYNCHRONIZE | 0x3F)

#define JOB_OBJECT_LIMIT_ACTIVE_PROCESS 0x00000008
#define JOB_OBJECT_LIMIT_PROCESS_MEMORY 0x00000100
#define JOB_OBJECT_LIMIT_JOB_MEMORY 0x00000200
#define JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION 0x00000400
#define JOB_OBJECT_LIMIT_VALID 0x00007FFF
#define JOB_OBJECT_UILIMIT_VALID 0x000000FF
#define JOB_OBJECT_UILIMIT_GLOBALATOMS 0x00000020
#define JOB_OBJECT_UILIMIT_HANDLES 0x00000001
#define SEM_NOGPFAULTERRORBOX 0x0002
#define JOB_OBJECT_LIMIT_BREAKAWAY_OK 0x00000800
#define JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK 0x00001000
#define JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE 0x00002000

#define JOB_OBJECT_MSG_ACTIVE_PROCESS_LIMIT 3
#define JOB_OBJECT_MSG_ACTIVE_PROCESS_ZERO 4
#define JOB_OBJECT_MSG_PROCESS_MEMORY_LIMIT 9
#define JOB_OBJECT_MSG_JOB_MEMORY_LIMIT 10
#define JOB_OBJECT_MSG_NEW_PROCESS 6
#define JOB_OBJECT_MSG_EXIT_PROCESS 7
#define JOB_OBJECT_MSG_ABNORMAL_EXIT_PROCESS 8

enum {
    JobObjectBasicAccountingInformation = 1,
    JobObjectBasicLimitInformation = 2,
    JobObjectBasicProcessIdList = 3,
    JobObjectBasicUIRestrictions = 4,
    JobObjectAssociateCompletionPortInformation = 7,
    JobObjectBasicAndIoAccountingInformation = 8,
    JobObjectExtendedLimitInformation = 9,
};

typedef struct JOB_BASIC_ACCOUNTING {
    LARGE_INTEGER TotalUserTime, TotalKernelTime, ThisPeriodTotalUserTime, ThisPeriodTotalKernelTime;
    ULONG TotalPageFaultCount, TotalProcesses, ActiveProcesses, TotalTerminatedProcesses;
} JOB_BASIC_ACCOUNTING;

typedef struct JOB_BASIC_LIMIT {
    LARGE_INTEGER PerProcessUserTimeLimit, PerJobUserTimeLimit;
    ULONG LimitFlags;
    SIZE_T MinimumWorkingSetSize, MaximumWorkingSetSize;
    ULONG ActiveProcessLimit;
    ULONG_PTR Affinity;
    ULONG PriorityClass, SchedulingClass;
} JOB_BASIC_LIMIT;

typedef struct JOB_IO_COUNTERS {
    ULONGLONG ReadOperationCount, WriteOperationCount, OtherOperationCount;
    ULONGLONG ReadTransferCount, WriteTransferCount, OtherTransferCount;
} JOB_IO_COUNTERS;

typedef struct JOB_EXTENDED_LIMIT {
    JOB_BASIC_LIMIT BasicLimitInformation;
    JOB_IO_COUNTERS IoInfo;
    SIZE_T ProcessMemoryLimit, JobMemoryLimit, PeakProcessMemoryUsed, PeakJobMemoryUsed;
} JOB_EXTENDED_LIMIT;

typedef struct JOB_COMPLETION_PORT {
    PVOID CompletionKey;
    HANDLE CompletionPort;
} JOB_COMPLETION_PORT;

typedef struct JOB_PROPERTY {
    struct JOB_PROPERTY *Next;
    ULONG_PTR Key;
    PVOID Value;
} JOB_PROPERTY;

typedef struct EJOB {
    KEVENT Event; /* only end of job time would signal it, and that never comes. */
    LIST_ENTRY Processes;   /* processes directly in this job, not in the jobs below. */
    LIST_ENTRY Children;
    LIST_ENTRY Siblings;    /* link in the parent's Children. */
    struct EJOB *Parent;    /* referenced. */
    ULONG Active, Total, Terminated; /* include the jobs below. */
    JOB_EXTENDED_LIMIT Limits;
    ULONG UiRestrictions;
    PVOID Port; /* referenced io completion object. */
    PVOID Key;
    LONG64 CommitPages;        /* commit of every process in it and below, for the job memory limit. */
    LONG64 PeakCommitPages;
    SIZE_T PeakProcessCommit;  /* in bytes. */
    ULONG SessionId;
    JOB_PROPERTY *Properties;
    PVOID Atoms;               /* private global atom table, made on first use. */
} EJOB;

POBJECT_TYPE PsJobType;

/* one lock for the job tree, its lists and counts, which change rarely. */
static KSPIN_LOCK g_lock;


static void post(EJOB *job, ULONG message, PEPROCESS process)
{
    if (job->Port)
        IopQueueCompletion(job->Port, job->Key, process ? process->UniqueProcessId : nullptr, STATUS_SUCCESS, message);
}

/* the JOB_OBJECT_UILIMIT_* bits of the process's job and every job above it. */
ULONG NTAPI MimeProcessUiLimits(PEPROCESS process)
{
    ULONG limits = 0;
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    for (EJOB *job = process->Job; job; job = job->Parent)
        limits |= job->UiRestrictions;
    KeReleaseSpinLock(&g_lock, irql);
    return limits;
}

/* a job with JOB_OBJECT_UILIMIT_HANDLES keeps its processes off user handles owned outside the job. */
BOOLEAN NTAPI MimeProcessMayUseUserHandles(PEPROCESS user, PEPROCESS owner)
{
    BOOLEAN allowed = TRUE;
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    for (EJOB *job = user->Job; job && allowed; job = job->Parent) {
        if (!(job->UiRestrictions & JOB_OBJECT_UILIMIT_HANDLES))
            continue;
        allowed = FALSE;
        for (EJOB *other = owner->Job; other && !allowed; other = other->Parent)
            allowed = other == job;
    }
    KeReleaseSpinLock(&g_lock, irql);
    return allowed;
}

#define JOB_CHAIN_MAX 16

/* this job and its ancestors, at most JOB_CHAIN_MAX. call with the lock held. */
static ULONG chain_of(EJOB *job, EJOB **chain)
{
    ULONG n = 0;
    for (; job && n < JOB_CHAIN_MAX; job = job->Parent)
        chain[n++] = job;
    return n;
}

/* die on unhandled exception forces SEM_NOGPFAULTERRORBOX. */
ULONG PspJobForcedErrorMode(PEPROCESS process)
{
    ULONG bits = 0;
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    for (EJOB *job = process->Job; job; job = job->Parent)
        if (job->Limits.BasicLimitInformation.LimitFlags & JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION)
            bits |= SEM_NOGPFAULTERRORBOX;
    KeReleaseSpinLock(&g_lock, irql);
    return bits;
}

/* the atom table slot of the nearest job with private global atoms, or NULL for the session's table. */
PVOID *PspJobAtomTableSlot(PEPROCESS process)
{
    PVOID *slot = nullptr;
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    for (EJOB *job = process->Job; job; job = job->Parent) {
        if (job->UiRestrictions & JOB_OBJECT_UILIMIT_GLOBALATOMS) {
            slot = &job->Atoms;
            break;
        }
    }
    KeReleaseSpinLock(&g_lock, irql);
    return slot;
}

/*
 * charges pages of new commit on top of held_pages. a process or job memory limit on any of its jobs refuses it and,
 * like windows, tells the port. otherwise every job of the process is charged.
 */
BOOLEAN PspJobChargeCommit(PEPROCESS process, SIZE_T held_pages, SIZE_T pages)
{
    EJOB *chain[JOB_CHAIN_MAX];
    EJOB *refused = nullptr;
    ULONG message = 0, n = 0;
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    n = chain_of(process->Job, chain);
    for (ULONG i = 0; i < n && !refused; i++) {
        ULONG flags = chain[i]->Limits.BasicLimitInformation.LimitFlags;
        if ((flags & JOB_OBJECT_LIMIT_PROCESS_MEMORY) &&
            (held_pages + pages) * PAGE_SIZE > chain[i]->Limits.ProcessMemoryLimit) {
            refused = chain[i];
            message = JOB_OBJECT_MSG_PROCESS_MEMORY_LIMIT;
        } else if ((flags & JOB_OBJECT_LIMIT_JOB_MEMORY) &&
                   (SIZE_T)(chain[i]->CommitPages + (LONG64)pages) * PAGE_SIZE > chain[i]->Limits.JobMemoryLimit) {
            refused = chain[i];
            message = JOB_OBJECT_MSG_JOB_MEMORY_LIMIT;
        }
    }
    if (!refused) {
        for (ULONG i = 0; i < n; i++) {
            chain[i]->CommitPages += (LONG64)pages;
            if (chain[i]->CommitPages > chain[i]->PeakCommitPages)
                chain[i]->PeakCommitPages = chain[i]->CommitPages;
            if ((held_pages + pages) * PAGE_SIZE > chain[i]->PeakProcessCommit)
                chain[i]->PeakProcessCommit = (held_pages + pages) * PAGE_SIZE;
        }
    }
    KeReleaseSpinLock(&g_lock, irql);
    if (refused)
        post(refused, message, process);
    return refused == nullptr;
}

void PspJobReturnCommit(PEPROCESS process, SIZE_T pages)
{
    EJOB *chain[JOB_CHAIN_MAX];
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    ULONG n = chain_of(process->Job, chain);
    for (ULONG i = 0; i < n; i++)
        chain[i]->CommitPages -= (LONG64)pages < chain[i]->CommitPages ? (LONG64)pages : chain[i]->CommitPages;
    KeReleaseSpinLock(&g_lock, irql);
}

/* user mode callers need the handle to grant access. */
static NTSTATUS reference_job(HANDLE handle, ACCESS_MASK access, EJOB **job)
{
    ACCESS_MASK granted = 0;
    KPROCESSOR_MODE mode = KeGetPreviousMode();
    NTSTATUS status = ObReferenceHandle(handle, PsJobType, mode, (PVOID *)job, &granted);
    if (NT_SUCCESS(status) && mode == UserMode && (granted & access) != access) {
        ObDereferenceObject(*job);
        /* callers release *job when done, so a refused job must not be left there. */
        *job = nullptr;
        status = STATUS_ACCESS_DENIED;
    }
    return status;
}

/* references every process of the job and the jobs below. call with the lock held. */
static void collect(EJOB *job, PEPROCESS *out, ULONG *n, ULONG max)
{
    for (PLIST_ENTRY e = job->Processes.Flink; e != &job->Processes && *n < max; e = e->Flink) {
        PEPROCESS p = CONTAINING_RECORD(e, EPROCESS, JobLinks);
        ObReferenceObject(p);
        out[(*n)++] = p;
    }
    for (PLIST_ENTRY e = job->Children.Flink; e != &job->Children; e = e->Flink)
        collect(CONTAINING_RECORD(e, EJOB, Siblings), out, n, max);
}

static ULONG snapshot(EJOB *job, PEPROCESS *out, ULONG max)
{
    ULONG n = 0;
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    collect(job, out, &n, max);
    KeReleaseSpinLock(&g_lock, irql);
    return n;
}

static void terminate_all(EJOB *job, NTSTATUS status)
{
    PEPROCESS processes[256];
    ULONG n = snapshot(job, processes, 256);
    for (ULONG i = 0; i < n; i++) {
        if (processes[i] != PsCurrentProcess())
            PspTerminateProcess(processes[i], status);
        /* only processes the job ended count, not those that exited on their own. */
        __atomic_add_fetch(&job->Terminated, 1, __ATOMIC_RELAXED);
        ObDereferenceObject(processes[i]);
    }
}

static void job_close(PEPROCESS process, PVOID object, ULONG handle_count)
{
    EJOB *job = object;
    if (handle_count == 1 && (job->Limits.BasicLimitInformation.LimitFlags & JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE))
        terminate_all(job, STATUS_SUCCESS);
}

static void job_delete(PVOID object)
{
    EJOB *job = object;
    while (job->Properties) {
        JOB_PROPERTY *item = job->Properties;
        job->Properties = item->Next;
        ObDereferenceObject(item->Value);
        ExFreePool(item);
    }
    if (job->Parent) {
        KIRQL irql;
        KeAcquireSpinLock(&g_lock, &irql);
        RemoveEntryList(&job->Siblings);
        KeReleaseSpinLock(&g_lock, irql);
        ObDereferenceObject(job->Parent);
    }
    if (job->Port)
        ObDereferenceObject(job->Port);
    if (job->Atoms)
        ExpFreeAtomTable(job->Atoms);
}

void PspInitializeJobs(void)
{
    KeInitializeSpinLock(&g_lock);
    OBJECT_TYPE_INITIALIZER init = {};
    init.Waitable = TRUE;
    init.ValidAccessMask = JOB_OBJECT_ALL_ACCESS;
    init.CloseProcedure = job_close;
    init.DeleteProcedure = job_delete;
    ObSetGenericMapping(&init, 0x20004, 0x2000B, 0x120000, 0x1F003F);
    PsJobType = ObCreateObjectType(L"Job", &init);
}

/*
 * a process already in a job may only go into a job below its own, or into an empty job that then becomes a child of
 * its own. anything else, the same job included, is STATUS_ACCESS_DENIED. every job the process newly enters counts
 * it, so a job at its process limit refuses it.
 */
static NTSTATUS join(EJOB *job, PEPROCESS process)
{
    EJOB *chain[JOB_CHAIN_MAX];
    ULONG entered = 0;
    BOOLEAN adopted = FALSE;
    NTSTATUS status = STATUS_SUCCESS;
    EJOB *refused = nullptr;
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    EJOB *old = process->Job;
    if (old == job) {
        status = STATUS_ACCESS_DENIED;
    } else {
        ULONG all = chain_of(job, chain);
        if (old) {
            ULONG at = 0;
            while (at < all && chain[at] != old)
                at++;
            if (at < all) {
                entered = at;
            } else if (!job->Parent && !job->Active && IsListEmpty(&job->Children) && all == 1) {
                /* the job becomes a child of the process's job. */
                entered = 1;
                adopted = TRUE;
            } else {
                status = STATUS_ACCESS_DENIED;
            }
        } else {
            entered = all;
        }
        for (ULONG i = 0; NT_SUCCESS(status) && i < entered; i++) {
            if ((chain[i]->Limits.BasicLimitInformation.LimitFlags & JOB_OBJECT_LIMIT_ACTIVE_PROCESS) &&
                chain[i]->Active >= chain[i]->Limits.BasicLimitInformation.ActiveProcessLimit) {
                status = STATUS_QUOTA_EXCEEDED;
                refused = chain[i];
            }
        }
        if (NT_SUCCESS(status)) {
            if (adopted) {
                ObReferenceObject(old);
                job->Parent = old;
                InsertTailList(&old->Children, &job->Siblings);
            }
            for (ULONG i = 0; i < entered; i++) {
                chain[i]->Active++;
                chain[i]->Total++;
                chain[i]->CommitPages += (LONG64)process->AddressSpace.CommitCharge;
                if (chain[i]->CommitPages > chain[i]->PeakCommitPages)
                    chain[i]->PeakCommitPages = chain[i]->CommitPages;
            }
            ObReferenceObject(job);
            if (old)
                RemoveEntryList(&process->JobLinks);
            InsertTailList(&job->Processes, &process->JobLinks);
            process->Job = job;
        }
    }
    KeReleaseSpinLock(&g_lock, irql);
    if (refused)
        post(refused, JOB_OBJECT_MSG_ACTIVE_PROCESS_LIMIT, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    if (old)
        ObDereferenceObject(old);
    process->DefaultHardErrorMode |= PspJobForcedErrorMode(process);
    for (ULONG i = 0; i < entered; i++)
        post(chain[i], JOB_OBJECT_MSG_NEW_PROCESS, process);
    return STATUS_SUCCESS;
}

/*
 * a new process joins its creator's job unless it may break away and asks to, or must. if the job is at its limit,
 * the port sees the process join and leave.
 */
NTSTATUS PspInheritJob(PEPROCESS process, PEPROCESS parent, ULONG flags)
{
    EJOB *job = parent ? parent->Job : nullptr;
    if (!job)
        return STATUS_SUCCESS;
    ULONG limits = job->Limits.BasicLimitInformation.LimitFlags;
    if (limits & JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK)
        return STATUS_SUCCESS;
    if (flags & PROCESS_CREATE_FLAGS_BREAKAWAY) {
        /* a breakaway the job does not allow fails the creation, the process is not quietly kept. */
        if (limits & JOB_OBJECT_LIMIT_BREAKAWAY_OK)
            return STATUS_SUCCESS;
        return STATUS_ACCESS_DENIED;
    }
    NTSTATUS status = join(job, process);
    if (!NT_SUCCESS(status))
        post(job, JOB_OBJECT_MSG_ABNORMAL_EXIT_PROCESS, process);
    return status;
}

/* the new process goes in the last job of the list, and every listed job must accept it. */
NTSTATUS PspReferenceJobForCreation(const HANDLE *list, ULONG count, struct EJOB **out)
{
    EJOB *job = nullptr;
    for (ULONG i = 0; i < count; i++) {
        EJOB *next;
        NTSTATUS status = reference_job(list[i], JOB_OBJECT_ASSIGN_PROCESS, &next);
        if (job)
            ObDereferenceObject(job);
        if (!NT_SUCCESS(status))
            return status;
        job = next;
    }
    *out = (struct EJOB *)job;
    return STATUS_SUCCESS;
}

NTSTATUS PspAssignNewProcessToJob(struct EJOB *job, PEPROCESS process)
{
    NTSTATUS status = join((EJOB *)job, process);
    if (!NT_SUCCESS(status))
        post((EJOB *)job, JOB_OBJECT_MSG_ABNORMAL_EXIT_PROCESS, process);
    return status;
}

/* called when the last thread of a process exits: its job and every job above count it out. */
void PspJobProcessExit(PEPROCESS process)
{
    EJOB *chain[JOB_CHAIN_MAX];
    BOOLEAN emptied[JOB_CHAIN_MAX];
    ULONG n = 0;
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    EJOB *leaf = process->Job;
    if (leaf) {
        n = chain_of(leaf, chain);
        SIZE_T held = process->AddressSpace.CommitCharge, peak = process->AddressSpace.PeakCommitCharge * PAGE_SIZE;
        for (ULONG i = 0; i < n; i++) {
            emptied[i] = --chain[i]->Active == 0;
            chain[i]->CommitPages -= (LONG64)held < chain[i]->CommitPages ? (LONG64)held : chain[i]->CommitPages;
            if (peak > chain[i]->PeakProcessCommit)
                chain[i]->PeakProcessCommit = peak;
        }
        RemoveEntryList(&process->JobLinks);
        process->Job = nullptr;
    }
    KeReleaseSpinLock(&g_lock, irql);
    if (!leaf)
        return;
    BOOLEAN abnormal = ((ULONG)process->ExitStatus & 0xC0000000u) == 0xC0000000u;
    for (ULONG i = 0; i < n; i++) {
        post(chain[i], abnormal ? JOB_OBJECT_MSG_ABNORMAL_EXIT_PROCESS : JOB_OBJECT_MSG_EXIT_PROCESS, process);
        if (emptied[i])
            post(chain[i], JOB_OBJECT_MSG_ACTIVE_PROCESS_ZERO, nullptr);
    }
    ObDereferenceObject(leaf);
}

static void init_job(EJOB *job)
{
    memset(job, 0, sizeof(*job));
    KeInitializeEvent(&job->Event, NotificationEvent, FALSE);
    InitializeListHead(&job->Processes);
    InitializeListHead(&job->Children);
}

NTSTATUS NTAPI NtCreateJobObject(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING name;
    NTSTATUS status = ObCaptureObjectAttributes(attributes, &oa, &name);
    if (!NT_SUCCESS(status))
        return status;
    EJOB *job;
    status = ObCreateObject(PsJobType, attributes ? &oa : nullptr, KeGetPreviousMode(), sizeof(*job), (PVOID *)&job);
    if (NT_SUCCESS(status)) {
        init_job(job);
        job->SessionId = PsCurrentProcess()->SessionId;
        HANDLE h;
        status = ObInsertObjectNamed(job, attributes ? &oa : nullptr, access, KeGetPreviousMode(), &h);
        if (NT_SUCCESS(status)) {
            NTSTATUS st = ObStoreHandle(handle, h);
            if (!NT_SUCCESS(st))
                status = st;
        }
    }
    KiFreeCapturedString(&name);
    return status;
}

NTSTATUS NTAPI NtOpenJobObject(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING name;
    NTSTATUS status = ObCaptureObjectAttributes(attributes, &oa, &name);
    if (!NT_SUCCESS(status))
        return status;
    HANDLE h;
    status = ObOpenObjectByName(&oa, PsJobType, KeGetPreviousMode(), nullptr, access, nullptr, &h);
    if (NT_SUCCESS(status))
        status = ObStoreHandle(handle, h);
    KiFreeCapturedString(&name);
    return status;
}

NTSTATUS NTAPI PsAssignProcessToJobObject(PVOID object, PEPROCESS process, ULONG flags)
{
    if (flags || !object || !process || OBJECT_TO_HEADER(object)->Type != PsJobType)
        return STATUS_INVALID_PARAMETER;
    if (process->SystemProcess)
        return STATUS_ACCESS_DENIED;
    NTSTATUS status = PsAcquireProcessExitSynchronization(process);
    if (!NT_SUCCESS(status))
        return status;
    status = process->Terminating ? STATUS_PROCESS_IS_TERMINATING : join(object, process);
    PsReleaseProcessExitSynchronization(process);
    return status;
}

NTSTATUS NTAPI NtAssignProcessToJobObject(HANDLE job_handle, HANDLE process_handle)
{
    EJOB *job;
    NTSTATUS status = reference_job(job_handle, JOB_OBJECT_ASSIGN_PROCESS, &job);
    if (!NT_SUCCESS(status))
        return status;
    PEPROCESS process;
    status = PsReferenceProcessHandle(process_handle, PROCESS_SET_QUOTA | PROCESS_TERMINATE, &process);
    if (NT_SUCCESS(status)) {
        if (process->Terminating || process->SystemProcess)
            status = STATUS_PROCESS_IS_TERMINATING;
        else
            status = PsAssignProcessToJobObject(job, process, 0);
        ObDereferenceObject(process);
    }
    ObDereferenceObject(job);
    return status;
}

NTSTATUS NTAPI NtIsProcessInJob(HANDLE process_handle, HANDLE job_handle)
{
    PEPROCESS process;
    NTSTATUS status = PsReferenceProcessHandle(process_handle, PROCESS_QUERY_LIMITED_INFORMATION, &process);
    if (!NT_SUCCESS(status))
        return status;
    EJOB *job = nullptr;
    if (job_handle)
        status = reference_job(job_handle, JOB_OBJECT_QUERY, &job);
    if (NT_SUCCESS(status)) {
        /* the process is in the job if it is its own job or one above it. */
        BOOLEAN in = FALSE;
        KIRQL irql;
        KeAcquireSpinLock(&g_lock, &irql);
        for (EJOB *j = process->Job; j; j = j->Parent)
            if (!job || j == job)
                in = TRUE;
        KeReleaseSpinLock(&g_lock, irql);
        status = in ? STATUS_PROCESS_IN_JOB : STATUS_PROCESS_NOT_IN_JOB;
    }
    if (job)
        ObDereferenceObject(job);
    ObDereferenceObject(process);
    return status;
}

NTSTATUS NTAPI NtTerminateJobObject(HANDLE job_handle, NTSTATUS exit_status)
{
    EJOB *job;
    NTSTATUS status = reference_job(job_handle, JOB_OBJECT_TERMINATE, &job);
    if (!NT_SUCCESS(status))
        return status;
    terminate_all(job, exit_status);
    BOOLEAN self = PsCurrentProcess()->Job == job;
    ObDereferenceObject(job);
    if (self) {
        PspTerminateProcess(PsCurrentProcess(), exit_status);
        PspExitThread(exit_status);
    }
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI NtSetInformationJobObject(HANDLE job_handle, ULONG klass, PVOID info, ULONG length)
{
    EJOB *job;
    NTSTATUS status = reference_job(job_handle, JOB_OBJECT_SET_ATTRIBUTES, &job);
    if (!NT_SUCCESS(status))
        return status;
    union {
        JOB_BASIC_LIMIT basic;
        JOB_EXTENDED_LIMIT extended;
        JOB_COMPLETION_PORT port;
        ULONG ui;
    } in;
    ULONG want;
    switch (klass) {
    case JobObjectBasicLimitInformation: want = sizeof(in.basic); break;
    case JobObjectExtendedLimitInformation: want = sizeof(in.extended); break;
    case JobObjectAssociateCompletionPortInformation: want = sizeof(in.port); break;
    case JobObjectBasicUIRestrictions: want = sizeof(in.ui); break;
    default:
        /* cpu rates, notification limits and the like are accepted but not enforced. */
        ObDereferenceObject(job);
        return STATUS_SUCCESS;
    }
    if (length < want)
        status = STATUS_INFO_LENGTH_MISMATCH;
    else
        status = KiCopyFromUser(&in, info, want);
    if (NT_SUCCESS(status)) {
        switch (klass) {
        case JobObjectBasicLimitInformation:
            if (in.basic.LimitFlags & ~JOB_OBJECT_LIMIT_VALID)
                status = STATUS_INVALID_PARAMETER;
            else
                job->Limits.BasicLimitInformation = in.basic;
            break;
        case JobObjectExtendedLimitInformation:
            if (in.extended.BasicLimitInformation.LimitFlags & ~JOB_OBJECT_LIMIT_VALID) {
                status = STATUS_INVALID_PARAMETER;
                break;
            }
            job->Limits.BasicLimitInformation = in.extended.BasicLimitInformation;
            job->Limits.ProcessMemoryLimit = in.extended.ProcessMemoryLimit;
            job->Limits.JobMemoryLimit = in.extended.JobMemoryLimit;
            break;
        case JobObjectAssociateCompletionPortInformation: {
            PVOID port;
            if (job->Port) {
                status = STATUS_INVALID_PARAMETER;
                break;
            }
            status = ObReferenceHandleFor(in.port.CompletionPort, 0x2 /* IO_COMPLETION_MODIFY_STATE */,
                                          IoCompletionObjectType, KeGetPreviousMode(), &port);
            if (NT_SUCCESS(status)) {
                job->Port = port;
                job->Key = in.port.CompletionKey;
                /* like windows, announce the processes already in the job. */
                PEPROCESS processes[256];
                ULONG n = snapshot(job, processes, 256);
                for (ULONG i = 0; i < n; i++) {
                    post(job, JOB_OBJECT_MSG_NEW_PROCESS, processes[i]);
                    ObDereferenceObject(processes[i]);
                }
            }
            break;
        }
        case JobObjectBasicUIRestrictions:
            if (in.ui & ~JOB_OBJECT_UILIMIT_VALID)
                status = STATUS_INVALID_PARAMETER;
            else
                job->UiRestrictions = in.ui;
            break;
        }
        /* die on unhandled exception also applies to processes already in the job. */
        if (NT_SUCCESS(status) && (klass == JobObjectBasicLimitInformation || klass == JobObjectExtendedLimitInformation) &&
            (job->Limits.BasicLimitInformation.LimitFlags & JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION)) {
            PEPROCESS members[256];
            ULONG n = snapshot(job, members, 256);
            for (ULONG i = 0; i < n; i++) {
                members[i]->DefaultHardErrorMode |= SEM_NOGPFAULTERRORBOX;
                ObDereferenceObject(members[i]);
            }
        }
    }
    ObDereferenceObject(job);
    return status;
}

NTSTATUS NTAPI NtQueryInformationJobObject(HANDLE job_handle, ULONG klass, PVOID info, ULONG length,
                                           PULONG returned)
{
    EJOB *job = nullptr;
    NTSTATUS status;
    if (job_handle) {
        status = reference_job(job_handle, JOB_OBJECT_QUERY, &job);
    } else {
        /* a NULL handle means the calling process's job. */
        job = PsCurrentProcess()->Job;
        status = job ? STATUS_SUCCESS : STATUS_ACCESS_DENIED;
        if (job)
            ObReferenceObject(job);
    }
    if (!NT_SUCCESS(status))
        return status;
    JOB_BASIC_ACCOUNTING accounting = {};
    accounting.TotalProcesses = job->Total;
    accounting.ActiveProcesses = job->Active;
    accounting.TotalTerminatedProcesses = job->Terminated;
    union {
        JOB_BASIC_ACCOUNTING accounting;
        JOB_BASIC_LIMIT basic;
        JOB_EXTENDED_LIMIT extended;
        struct {
            JOB_BASIC_ACCOUNTING basic;
            JOB_IO_COUNTERS io;
        } both;
        ULONG ui;
        struct {
            ULONG Assigned, Listed;
            ULONG_PTR Ids[256];
        } ids;
    } out;
    memset(&out, 0, sizeof(out));
    ULONG size = 0;
    switch (klass) {
    case JobObjectBasicAccountingInformation:
        out.accounting = accounting;
        size = sizeof(out.accounting);
        break;
    case JobObjectBasicAndIoAccountingInformation:
        out.both.basic = accounting;
        size = sizeof(out.both);
        break;
    case JobObjectBasicLimitInformation:
        out.basic = job->Limits.BasicLimitInformation;
        size = sizeof(out.basic);
        break;
    case JobObjectExtendedLimitInformation:
        out.extended = job->Limits;
        out.extended.PeakProcessMemoryUsed = job->PeakProcessCommit;
        out.extended.PeakJobMemoryUsed = (SIZE_T)job->PeakCommitPages * PAGE_SIZE;
        size = sizeof(out.extended);
        break;
    case JobObjectBasicUIRestrictions:
        out.ui = job->UiRestrictions;
        size = sizeof(out.ui);
        break;
    case JobObjectBasicProcessIdList: {
        PEPROCESS processes[256];
        ULONG n = snapshot(job, processes, 256);
        ULONG room = length >= 8 ? (length - 8) / sizeof(ULONG_PTR) : 0;
        out.ids.Assigned = n;
        out.ids.Listed = n < room ? n : room;
        for (ULONG i = 0; i < n; i++) {
            out.ids.Ids[i] = (ULONG_PTR)processes[i]->UniqueProcessId;
            ObDereferenceObject(processes[i]);
        }
        size = 8 + out.ids.Listed * sizeof(ULONG_PTR);
        if (out.ids.Listed < n && length >= 8) {
            status = KiCopyToUser(info, &out, size);
            if (NT_SUCCESS(status) && returned)
                status = KiCopyToUser(returned, &size, sizeof(size));
            ObDereferenceObject(job);
            return NT_SUCCESS(status) ? STATUS_MORE_ENTRIES : status;
        }
        break;
    }
    default:
        ObDereferenceObject(job);
        return STATUS_INVALID_INFO_CLASS;
    }
    ObDereferenceObject(job);
    if (length < size)
        return STATUS_INFO_LENGTH_MISMATCH;
    status = KiCopyToUser(info, &out, size);
    if (NT_SUCCESS(status) && returned)
        status = KiCopyToUser(returned, &size, sizeof(size));
    return status;
}

ULONG NTAPI PsGetJobSessionId(PVOID object)
{
    EJOB *job = object;
    return job->SessionId <= 0xfffffffdu ? job->SessionId : ~0u;
}

PVOID NTAPI PsGetJobProperty(PVOID object, ULONG_PTR key)
{
    if (!object || OBJECT_TO_HEADER(object)->Type != PsJobType)
        return nullptr;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
    PVOID value = nullptr;
    for (EJOB *job = object; job && !value; job = job->Parent)
        for (JOB_PROPERTY *p = job->Properties; p; p = p->Next)
            if (p->Key == key) {
                value = p->Value;
                ObReferenceObject(value);
                break;
            }
    KeReleaseSpinLock(&g_lock, irql);
    return value;
}

NTSTATUS NTAPI PsSetJobProperty(PVOID object, ULONG_PTR key, PVOID value)
{
    if (!object || OBJECT_TO_HEADER(object)->Type != PsJobType)
        return STATUS_INVALID_PARAMETER;
    EJOB *job = object;
    JOB_PROPERTY *new_item = nullptr;
    if (value) {
        new_item = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*new_item), KI_TAG('J', 'b', 'P', 'r'));
        if (!new_item)
            return STATUS_INSUFFICIENT_RESOURCES;
        new_item->Key = key;
        new_item->Value = value;
    }
    NTSTATUS status = STATUS_SUCCESS;
    JOB_PROPERTY *removed = nullptr;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
    JOB_PROPERTY **link = &job->Properties;
    while (*link && (*link)->Key != key)
        link = &(*link)->Next;
    if (!value) {
        removed = *link;
        if (removed)
            *link = removed->Next;
    } else if (*link) {
        status = STATUS_OBJECT_NAME_COLLISION;
    } else {
        ObReferenceObject(value);
        *link = new_item;
        new_item = nullptr;
    }
    KeReleaseSpinLock(&g_lock, irql);
    if (removed) {
        ObDereferenceObject(removed->Value);
        ExFreePool(removed);
    }
    if (new_item)
        ExFreePool(new_item);
    return status;
}
