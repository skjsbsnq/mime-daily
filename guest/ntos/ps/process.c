/* processes: object type, system process, client ids and termination. */
#include "../ntos.h"
#include "../se/se.h"

POBJECT_TYPE PsProcessTypeObject;
POBJECT_TYPE PsThreadTypeObject;
PEPROCESS PsInitialSystemProcess;
PEPROCESS PsIdleProcess;
LIST_ENTRY PsActiveProcessHead;

static PVOID *g_cid_table;
static ULONG g_cid_capacity;
/* sharded real locks: threads are looked up by id without the kernel lock on many cpus at once. */
#define CID_LOCK_SHARDS 16
#define CID_SHARD_WORDS 16 /* 16 * 64 = 1024 slots/shard -> 16384 total ids. */
static struct {
    volatile LONG lock;
    ULONG64 free_bits[CID_SHARD_WORDS]; /* 1 = free slot. */
} g_cid_locks[CID_LOCK_SHARDS] __attribute__((aligned(64)));
static volatile ULONG g_cid_next_shard;
static USHORT g_next_asid = 1;
static ULONG64 g_system_root;


NTSTATUS PspAllocateId(PVOID object, PHANDLE id)
{
    ULONG start_shard = __atomic_fetch_add(&g_cid_next_shard, 1, __ATOMIC_RELAXED) & (CID_LOCK_SHARDS - 1);
    for (ULONG s = 0; s < CID_LOCK_SHARDS; s++) {
        ULONG shard = (start_shard + s) & (CID_LOCK_SHARDS - 1);
        volatile LONG *lock = &g_cid_locks[shard].lock;
        ULONG64 state = KiAcquireRawLock(lock);
        ULONG64 *bits = g_cid_locks[shard].free_bits;
        for (ULONG w = 0; w < CID_SHARD_WORDS; w++) {
            ULONG64 mask = bits[w];
            if (!mask)
                continue;
            ULONG bit = (ULONG)__builtin_ctzll(mask);
            ULONG i = ((w * 64u + bit) * CID_LOCK_SHARDS) + shard;
            if (i >= g_cid_capacity)
                break;
            bits[w] = mask & ~(1ull << bit);
            g_cid_table[i] = object;
            KiReleaseRawLock(lock, state);
            *id = (HANDLE)(ULONG_PTR)(i * 4);
            return STATUS_SUCCESS;
        }
        KiReleaseRawLock(lock, state);
    }
    return STATUS_INSUFFICIENT_RESOURCES;
}

void PspFreeId(HANDLE id)
{
    ULONG i = (ULONG)((ULONG_PTR)id / 4);
    if (i < 2 || i >= g_cid_capacity)
        return;
    ULONG shard = i & (CID_LOCK_SHARDS - 1);
    ULONG slot = i / CID_LOCK_SHARDS;
    volatile LONG *lock = &g_cid_locks[shard].lock;
    ULONG64 state = KiAcquireRawLock(lock);
    g_cid_table[i] = nullptr;
    g_cid_locks[shard].free_bits[slot >> 6] |= 1ull << (slot & 63u);
    KiReleaseRawLock(lock, state);
}

static PVOID lookup_cid(HANDLE id, POBJECT_TYPE type)
{
    ULONG i = (ULONG)((ULONG_PTR)id / 4);
    if (i >= g_cid_capacity)
        return nullptr;
    PVOID object = nullptr;
    volatile LONG *lock = &g_cid_locks[i & (CID_LOCK_SHARDS - 1)].lock;
    ULONG64 state = KiAcquireRawLock(lock);
    if (g_cid_table[i] && OBJECT_TO_HEADER(g_cid_table[i])->Type == type) {
        /* an object on its way out is still listed until its end frees the id, and is no longer to be referenced. */
        OBJECT_HEADER *h = OBJECT_TO_HEADER(g_cid_table[i]);
        LONG_PTR count = __atomic_load_n(&h->PointerCount, __ATOMIC_RELAXED);
        while (count > 0 &&
               !__atomic_compare_exchange_n(&h->PointerCount, &count, count + 1, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            ;
        if (count > 0)
            object = g_cid_table[i];
    }
    KiReleaseRawLock(lock, state);
    return object;
}

PEPROCESS PspLookupProcess(HANDLE pid)
{
    return lookup_cid(pid, PsProcessTypeObject);
}

PETHREAD PspLookupThread(HANDLE tid)
{
    return lookup_cid(tid, PsThreadTypeObject);
}

NTSTATUS NTAPI PsLookupProcessByProcessId(HANDLE id, PEPROCESS *process)
{
    *process = PspLookupProcess(id);
    return *process ? STATUS_SUCCESS : STATUS_INVALID_CID;
}

NTSTATUS NTAPI PsLookupThreadByThreadId(HANDLE id, PETHREAD *thread)
{
    *thread = PspLookupThread(id);
    return *thread ? STATUS_SUCCESS : STATUS_INVALID_CID;
}

/* user mode callers need the asked rights in the handle. the caller's pseudo handles have them all. */
NTSTATUS PsReferenceProcessHandle(HANDLE handle, ACCESS_MASK access, PEPROCESS *process)
{
    ACCESS_MASK granted = 0;
    KPROCESSOR_MODE mode = KeGetPreviousMode();
    NTSTATUS status = ObReferenceHandle(handle, PsProcessTypeObject, mode, (PVOID *)process, &granted);
    if (NT_SUCCESS(status) && mode == UserMode && (granted & access) != access) {
        ObDereferenceObject(*process);
        *process = nullptr;
        status = STATUS_ACCESS_DENIED;
    }
    return status;
}

NTSTATUS PsReferenceThreadHandle(HANDLE handle, ACCESS_MASK access, PETHREAD *thread)
{
    ACCESS_MASK granted = 0;
    KPROCESSOR_MODE mode = KeGetPreviousMode();
    NTSTATUS status = ObReferenceHandle(handle, PsThreadTypeObject, mode, (PVOID *)thread, &granted);
    if (NT_SUCCESS(status) && mode == UserMode && (granted & access) != access) {
        ObDereferenceObject(*thread);
        *thread = nullptr;
        status = STATUS_ACCESS_DENIED;
    }
    return status;
}

PEPROCESS NTAPI PsGetCurrentProcess(void)
{
    return PsCurrentProcess();
}

PETHREAD NTAPI PsGetCurrentThread(void)
{
    return PsCurrentThread();
}

HANDLE NTAPI PsGetCurrentProcessId(void)
{
    return PsCurrentProcess()->UniqueProcessId;
}

HANDLE NTAPI PsGetCurrentThreadId(void)
{
    return PsCurrentThread()->Cid.UniqueThread;
}

HANDLE NTAPI PsGetProcessId(PEPROCESS process)
{
    return process->UniqueProcessId;
}

PVOID NTAPI PsGetProcessWin32Process(PEPROCESS process)
{
    return process->Win32Process;
}

NTSTATUS NTAPI PsSetProcessWin32Process(PEPROCESS process, PVOID win32, PVOID old_win32)
{
    process->Win32Process = win32;
    return STATUS_SUCCESS;
}

PVOID NTAPI PsGetProcessPeb(PEPROCESS process)
{
    return process->Peb;
}

NTSTATUS NTAPI PsGetProcessExitStatus(PEPROCESS process)
{
    return process->ExitStatusReady ? process->ExitStatus : STATUS_PENDING;
}

void NTAPI MmSetProcessCallbackTable(PEPROCESS process, PVOID table)
{
    process->KernelCallbackTable = table;
}

/* the base priority of the threads of each priority class. */
static const SCHAR g_class_base[] = {8, 4, 8, 13, 24, 6, 10};

static void process_delete(PVOID object)
{
    PEPROCESS process = object;
    MimeSessionUserProgramGone(process);
    DbgkProcessDelete(process);
    MmFreeAddressSpaceRoot(&process->AddressSpace);
    if (process->MmLockedRanges)
        ExFreePool(process->MmLockedRanges);
    PSECTION image = __atomic_exchange_n(&process->ImageSection, nullptr, __ATOMIC_ACQ_REL);
    if (image)
        ObDereferenceObject(image);
    if (process->UniqueProcessId)
        PspFreeId(process->UniqueProcessId);
    SepFreeProcessToken(process);
    ULONG64 s = KiAcquireDispatcherLock();
    if (process->ActiveProcessLinks.Flink)
        RemoveEntryList(&process->ActiveProcessLinks);
    KiReleaseDispatcherLock(s);
}

NTSTATUS PspCreateProcessObject(PEPROCESS parent, PEPROCESS *out)
{
    PEPROCESS process;
    NTSTATUS status = ObCreateObject(PsProcessTypeObject, nullptr, KernelMode, sizeof(EPROCESS), (PVOID *)&process);
    if (!NT_SUCCESS(status))
        return status;
    memset(process, 0, sizeof(*process));
    ExInitializeRundownProtection(&process->ExitRundown);
    process->Pcb.Header.Type = ProcessObject;
    process->Pcb.Header.Size = sizeof(KPROCESS) / 8;
    InitializeListHead(&process->Pcb.Header.WaitListHead);
    InitializeListHead(&process->Pcb.ThreadListHead);
    InitializeListHead(&process->ThreadListHead);
    process->Pcb.BasePriority = 8;
    process->PriorityClass = PROCESS_PRIORITY_CLASS_NORMAL;
    process->ShutdownLevel = MX_SHUTDOWN_LEVEL_DEFAULT;
    KeInitializeEvent(&process->ExitEvent, NotificationEvent, FALSE);

    status = ObInitializeHandleTable(&process->HandleTable);
    if (NT_SUCCESS(status)) {
        process->AddressSpace.Asid = g_next_asid++;
        if (g_next_asid == 0)
            g_next_asid = 1;
        status = MmCreateAddressSpace(&process->AddressSpace);
    }
    if (NT_SUCCESS(status))
        status = PspAllocateId(process, &process->UniqueProcessId);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(process);
        return status;
    }
    /* a child inherits its parent's affinity, and its priority class when that is idle or below normal. */
    if (parent) {
        process->Pcb.Affinity = parent->Pcb.Affinity;
        if (parent->PriorityClass == PROCESS_PRIORITY_CLASS_IDLE ||
            parent->PriorityClass == PROCESS_PRIORITY_CLASS_BELOW_NORMAL) {
            process->PriorityClass = parent->PriorityClass;
            process->Pcb.BasePriority = g_class_base[process->PriorityClass];
        }
    }
    process->Pcb.Asid = process->AddressSpace.Asid;
    process->Pcb.PageDirectory = process->AddressSpace.Root;
    process->Pcb.DirectoryTableBase = MiDirectoryTableBase(&process->AddressSpace);
    process->InheritedFromUniqueProcessId = parent ? parent->UniqueProcessId : 0;
    static volatile LONG64 made;
    process->SequenceNumber = (ULONG64)__atomic_add_fetch(&made, 1, __ATOMIC_RELAXED);
    process->CreateTime = KiQueryTickSystemTime();
    ULONG64 s = KiAcquireDispatcherLock();
    InsertTailList(&PsActiveProcessHead, &process->ActiveProcessLinks);
    KiReleaseDispatcherLock(s);
    *out = process;
    return STATUS_SUCCESS;
}

/* runs on the last exiting thread of the process. */
void PspProcessExit(PEPROCESS process)
{
    ExWaitForRundownProtectionRelease(&process->ExitRundown);
    KiLogPrintf("process %u (%s) exited with status %08x", (ULONG)(ULONG_PTR)process->UniqueProcessId,
                process->ImageFileName, process->ExitStatus);
    process->ExitStatusReady = TRUE;
    PspJobProcessExit(process);
    ExReleaseTimerResolution(process);
    PsWin32ProcessCallout(process, FALSE);
    PspNotifyProcess(process, FALSE);
    ObKillProcessHandles(process);
    ExAlpcProcessExit(process);
    /* leave the address space before tearing it down. */
    KiCurrentThread()->ApcStateProcess = &PsInitialSystemProcess->Pcb;
    KiSwitchAddressSpace(&PsInitialSystemProcess->Pcb);
    MmDeleteAddressSpace(&process->AddressSpace);
    /* the program's file is no longer mapped once it has exited, even while handles keep the process. */
    PSECTION image = __atomic_exchange_n(&process->ImageSection, nullptr, __ATOMIC_ACQ_REL);
    if (image)
        ObDereferenceObject(image);
    process->Exited = TRUE;
    process->ExitTime = KiQueryTickSystemTime();
    ConsoleProcessExit(process);
    MimeSessionProcessExited(process);
    ULONG64 s = KiAcquireDispatcherLock();
    process->Pcb.Header.SignalState = 1;
    KiSignalWaiters(&process->Pcb.Header, 0);
    KiReleaseDispatcherLock(s);
    KeSetEvent(&process->ExitEvent, 0, FALSE);
}

NTSTATUS PspTerminateProcess(PEPROCESS process, NTSTATUS status)
{
    ULONG64 s = KiAcquireDispatcherLock();
    if (!process->Terminating) {
        process->Terminating = TRUE;
        process->ExitStatus = status;
    }
    for (PLIST_ENTRY e = process->ThreadListHead.Flink; e != &process->ThreadListHead; e = e->Flink) {
        PETHREAD t = CONTAINING_RECORD(e, ETHREAD, ThreadListEntry);
        if (!t->Tcb.Terminating) {
            t->Tcb.Terminating = TRUE;
            t->ExitStatus = status;
        }
        if (t->Tcb.State == Waiting && t->Tcb.WaitMode == UserMode)
            KiUnwaitThread(&t->Tcb, STATUS_THREAD_IS_TERMINATING);
        else if (t->Tcb.State == Initialized)
            KiReadyThread(&t->Tcb);
        else if (t->Tcb.State == Running)
            KiInterruptThread(&t->Tcb);
    }
    KiReleaseDispatcherLock(s);
    return STATUS_SUCCESS;
}

/* ends every thread of the process but the caller's, which ExitProcess does before the libraries are told. */
static void PspTerminateOtherThreads(PEPROCESS process, NTSTATUS status)
{
    PETHREAD self = PsGetCurrentThread();
    ULONG64 s = KiAcquireDispatcherLock();
    if (!process->Terminating) {
        process->Terminating = TRUE;
        process->ExitStatus = status;
    }
    for (PLIST_ENTRY e = process->ThreadListHead.Flink; e != &process->ThreadListHead; e = e->Flink) {
        PETHREAD t = CONTAINING_RECORD(e, ETHREAD, ThreadListEntry);
        if (t == self)
            continue;
        if (!t->Tcb.Terminating) {
            t->Tcb.Terminating = TRUE;
            t->ExitStatus = status;
        }
        if (t->Tcb.State == Waiting && t->Tcb.WaitMode == UserMode)
            KiUnwaitThread(&t->Tcb, STATUS_THREAD_IS_TERMINATING);
        else if (t->Tcb.State == Initialized)
            KiReadyThread(&t->Tcb);
        else if (t->Tcb.State == Running)
            KiInterruptThread(&t->Tcb);
    }
    KiReleaseDispatcherLock(s);
}

NTSTATUS NTAPI NtTerminateProcess(HANDLE handle, NTSTATUS exit_status)
{
    PEPROCESS process;
    /* no handle means the threads of the calling process other than the caller. */
    if (!handle) {
        PEPROCESS current = PsCurrentProcess();
        if (current->SystemProcess)
            return STATUS_ACCESS_DENIED;
        PspTerminateOtherThreads(current, exit_status);
        return STATUS_SUCCESS;
    }
    NTSTATUS status = PsReferenceProcessHandle(handle, PROCESS_TERMINATE, &process);
    if (!NT_SUCCESS(status))
        return status;
    if (process->SystemProcess) {
        ObDereferenceObject(process);
        return STATUS_ACCESS_DENIED;
    }
    BOOLEAN self = process == PsCurrentProcess();
    PspTerminateProcess(process, exit_status);
    ObDereferenceObject(process);
    if (self)
        PspExitThread(exit_status);
    return STATUS_SUCCESS;
}

/* the image's device path, as SeLocateProcessImageName keeps it: \Device\HarddiskVolumeN then the path. bytes, no nul. */
ULONG PsGetDeviceImagePath(PEPROCESS process, PWCHAR out, ULONG capacity)
{
    const WCHAR *path = process->ImagePath.Buffer;
    ULONG n = process->ImagePath.Length, prefix = 0;
    if (n >= 2 * sizeof(WCHAR) && path[1] == L':') {
        WCHAR letter = path[0] & ~0x20;
        ULONG host = letter == L'C' ? MIME_FS_VOLUME_SYSTEM
                     : letter >= MIME_FS_DRIVE_FIRST && letter <= MIME_FS_DRIVE_LAST ? MIME_FS_VOLUME_DRIVE + letter - L'A'
                                                                                     : MIME_FS_VOLUME_HOST;
        WCHAR volume[40];
        prefix = MimeFsVolumeDeviceName(host, volume, RTL_NUMBER_OF(volume)) * sizeof(WCHAR);
        if (prefix > capacity)
            return 0;
        memcpy(out, volume, prefix);
        path += 2;
        n -= 2 * sizeof(WCHAR);
    }
    if (prefix + n > capacity)
        n = capacity - prefix;
    memcpy((PUCHAR)out + prefix, path, n);
    return prefix + n;
}

/*
 * the right each class needs, as NtQueryInformationProcess asks ObReferenceObjectByHandle for it: most need only the
 * limited query right, a few the full one, some also memory or handle rights.
 */
static ACCESS_MASK query_rights(PROCESSINFOCLASS klass)
{
    switch ((ULONG)klass) {
    case 7: case 14: case 19: case 23: case 30: case 31: case 32: case 44: case 49: case 54: case 55: case 59:
    case 72: case 73: case 87: case 96:
        return PROCESS_QUERY_INFORMATION;
    case 10: case 34:
        return PROCESS_QUERY_INFORMATION | PROCESS_VM_READ;
    case 28: case 58:
        return PROCESS_QUERY_INFORMATION | PROCESS_DUP_HANDLE;
    case 84:
        return PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_VM_OPERATION;
    default:
        return PROCESS_QUERY_LIMITED_INFORMATION;
    }
}

/* full query or set rights imply the limited ones. */
static ACCESS_MASK imply_process_access(ACCESS_MASK granted)
{
    if ((granted & PROCESS_QUERY_INFORMATION) || (granted & (PROCESS_VM_OPERATION | PROCESS_VM_WRITE)) ==
                                                     (PROCESS_VM_OPERATION | PROCESS_VM_WRITE))
        granted |= PROCESS_QUERY_LIMITED_INFORMATION;
    if (granted & PROCESS_SET_INFORMATION)
        granted |= PROCESS_SET_LIMITED_INFORMATION;
    return granted;
}

/* the same for a thread, and suspend implies resume. */
static ACCESS_MASK imply_thread_access(ACCESS_MASK granted)
{
    if (granted & THREAD_QUERY_INFORMATION)
        granted |= THREAD_QUERY_LIMITED_INFORMATION;
    if (granted & THREAD_SET_INFORMATION)
        granted |= THREAD_SET_LIMITED_INFORMATION;
    if (granted & THREAD_SUSPEND_RESUME)
        granted |= THREAD_RESUME;
    return granted;
}

/* ProcessHandleTable: an array of 32-bit handle values. */
static NTSTATUS query_handle_table(PEPROCESS process, PVOID info, ULONG length, ULONG *size)
{
    PHANDLE_TABLE table = &process->HandleTable;
    ULONG64 state = ObLockHandleTable(table);
    ULONG capacity = table->Capacity;
    ObUnlockHandleTable(table, state);
    PULONG values = ExAllocatePool2(POOL_FLAG_PAGED, (SIZE_T)(capacity ? capacity : 1) * sizeof(ULONG), KI_TAG('P', 's', 'H', 'T'));
    if (!values)
        return STATUS_INSUFFICIENT_RESOURCES;
    ULONG count = 0;
    state = ObLockHandleTable(table);
    for (ULONG i = 0; i < table->Capacity && i < capacity; i++)
        if (table->Entries[i].Object)
            values[count++] = (i + 1) * 4;
    ObUnlockHandleTable(table, state);
    *size = count * sizeof(ULONG);
    NTSTATUS status = length < *size ? STATUS_INFO_LENGTH_MISMATCH : KiCopyToUser(info, values, *size);
    ExFreePool(values);
    return status;
}

/* the sum of the times of its threads. */
static void process_times(PEPROCESS process, ULONG64 *times)
{
    ULONG64 kernel = 0, user = 0;
    ULONG64 s = KiAcquireDispatcherLock();
    for (PLIST_ENTRY e = process->ThreadListHead.Flink; e != &process->ThreadListHead; e = e->Flink) {
        PETHREAD t = CONTAINING_RECORD(e, ETHREAD, ThreadListEntry);
        kernel += t->Tcb.KernelTime;
        user += t->Tcb.UserTime;
    }
    KiReleaseDispatcherLock(s);
    times[0] = process->CreateTime;
    times[1] = process->Exited ? process->ExitTime : 0;
    times[2] = kernel;
    times[3] = user;
}

#define ProcessDeviceMap 23
#ifndef FILE_DEVICE_CD_ROM
#define FILE_DEVICE_CD_ROM 0x00000002
#endif
#ifndef FILE_REMOVABLE_MEDIA
#define FILE_REMOVABLE_MEDIA 0x00000001
#endif

/*
 * like ObQueryDeviceMapInformation: a bit for each drive letter the dos device directory has, and its type, a
 * DOSDEVICE_DRIVE value, from the device the link leads to.
 */
static void query_device_map(PULONG drives, PUCHAR types)
{
    *drives = 0;
    memset(types, 0, 32);
    for (ULONG i = 0; i < 26; i++) {
        WCHAR path[] = L"\\GLOBAL??\\X:";
        path[10] = (WCHAR)(L'A' + i);
        UNICODE_STRING name;
        RtlInitUnicodeString(&name, path);
        PVOID link;
        if (!NT_SUCCESS(ObLookupObjectName(&name, nullptr, OBJ_OPENLINK | OBJ_CASE_INSENSITIVE, ObSymbolicLinkType,
                                           KernelMode, nullptr, &link)))
            continue;
        ObDereferenceObject(link);
        PDEVICE_OBJECT device;
        if (!NT_SUCCESS(ObLookupObjectName(&name, nullptr, OBJ_CASE_INSENSITIVE, IoDeviceObjectType, KernelMode, nullptr,
                                           (PVOID *)&device)))
            continue;
        *drives |= 1u << i;
        types[i] = 3; /* DOSDEVICE_DRIVE_FIXED */
        if (device->DeviceType == FILE_DEVICE_CD_ROM)
            types[i] = 5;
        else if (device->Characteristics & FILE_REMOTE_DEVICE)
            types[i] = 4;
        else if (device->Characteristics & FILE_REMOVABLE_MEDIA)
            types[i] = 2;
        ObDereferenceObject(device);
    }
}

/* reads the process parameters' bytes at an offset in the process, the 64-bit block even for wow64. */
static NTSTATUS read_parameters(PEPROCESS process, ULONG offset, PVOID out, ULONG size)
{
    if (!process->Peb)
        return STATUS_PROCESS_IS_TERMINATING;
    PKPROCESS saved;
    KeStackAttachProcess(&process->Pcb, &saved);
    ULONG_PTR parameters = 0;
    NTSTATUS status = KiCopyFromUser(&parameters, (PUCHAR)process->Peb + 0x20, sizeof(parameters));
    if (NT_SUCCESS(status))
        status = parameters ? KiCopyFromUser(out, (PUCHAR)parameters + offset, size) : STATUS_UNSUCCESSFUL;
    KeUnstackDetachProcess(&saved);
    return status;
}

/* a string of the process parameters, at most capacity bytes, read from the process. */
static NTSTATUS read_parameter_string(PEPROCESS process, ULONG offset, PWCHAR out, ULONG capacity, PULONG bytes)
{
    UNICODE_STRING s;
    NTSTATUS status = read_parameters(process, offset, &s, sizeof(s));
    if (!NT_SUCCESS(status))
        return status;
    *bytes = s.Length;
    if (s.Length > capacity)
        return STATUS_BUFFER_OVERFLOW;
    PKPROCESS saved;
    KeStackAttachProcess(&process->Pcb, &saved);
    status = s.Length ? KiCopyFromUser(out, s.Buffer, s.Length) : STATUS_SUCCESS;
    KeUnstackDetachProcess(&saved);
    return status;
}

/*
 * ProcessCommandLineInformation, ProcessWindowInformation, ProcessUptimeInformation and
 * ProcessSecurityDomainInformation, as windows answers them; FALSE for any other class.
 */
static BOOLEAN query_more(PEPROCESS process, ULONG klass, PVOID info, ULONG length, PULONG returned, NTSTATUS *result)
{
    enum { TEXT_BYTES = 0x8000 };
    if (klass != 50 && klass != 60 && klass != 88 && klass != 92)
        return FALSE;
    PWCHAR text = nullptr;
    if (klass == 50 || klass == 60) {
        text = ExAllocatePool2(POOL_FLAG_NON_PAGED, TEXT_BYTES + sizeof(WCHAR), KI_TAG('P', 's', 'P', 'a'));
        if (!text) {
            *result = STATUS_INSUFFICIENT_RESOURCES;
            return TRUE;
        }
    }
    ULONG size = 0;
    NTSTATUS status;
    switch (klass) {
    case 60: { /* a UNICODE_STRING and its text after it, its buffer pointing there. */
        ULONG bytes = 0;
        status = read_parameter_string(process, 0x70, text, TEXT_BYTES, &bytes);
        size = sizeof(UNICODE_STRING) + bytes + sizeof(WCHAR);
        if (NT_SUCCESS(status) && length < size)
            status = STATUS_INFO_LENGTH_MISMATCH;
        if (NT_SUCCESS(status)) {
            text[bytes / sizeof(WCHAR)] = 0;
            UNICODE_STRING us = {(USHORT)bytes, (USHORT)(bytes + sizeof(WCHAR)), (PWSTR)((PUCHAR)info + sizeof(UNICODE_STRING))};
            status = KiCopyToUser(info, &us, sizeof(us));
            if (NT_SUCCESS(status))
                status = KiCopyToUser((PUCHAR)info + sizeof(us), text, bytes + sizeof(WCHAR));
        }
        break;
    }
    case 50: { /* the window flags, the title's length and the title, which only user mode may ask for. */
        if (KeGetPreviousMode() != UserMode) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        ULONG flags = 0;
        status = read_parameters(process, 0xA4, &flags, sizeof(flags));
        ULONG bytes = 0;
        if (NT_SUCCESS(status))
            status = read_parameter_string(process, 0xB0, text, TEXT_BYTES, &bytes);
        size = 6 + bytes;
        if (NT_SUCCESS(status) && length < size)
            status = STATUS_INFO_LENGTH_MISMATCH;
        if (NT_SUCCESS(status)) {
            UCHAR head[6];
            *(PULONG)head = flags;
            *(PUSHORT)(head + 4) = (USHORT)bytes;
            status = KiCopyToUser(info, head, sizeof(head));
            if (NT_SUCCESS(status) && bytes)
                status = KiCopyToUser((PUCHAR)info + 6, text, bytes);
        }
        break;
    }
    case 88: { /* PROCESS_UPTIME_INFORMATION, cut to the buffer. */
        ULONG64 u[7] = {};
        LARGE_INTEGER system_time;
        KeQuerySystemTime(&system_time);
        ULONG64 now = KeQueryInterruptTime(), system = (ULONG64)system_time.QuadPart;
        u[0] = now;
        u[1] = now;
        u[2] = process->Exited ? now - (system - process->ExitTime) : 0;
        u[3] = (process->Exited ? process->ExitTime : system) - process->CreateTime;
        u[4] = u[3];
        u[5] = 0;
        u[6] = process->Exited ? 0x200 : 0; /* Terminated */
        size = length < sizeof(u) ? length : sizeof(u);
        status = KiCopyToUser(info, u, size);
        break;
    }
    case 92: { /* the security domain, one for each process. */
        if (length != sizeof(ULONG64)) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        ULONG64 domain = 0x100000000ull | (ULONG64)(ULONG_PTR)process->UniqueProcessId;
        size = sizeof(domain);
        status = KiCopyToUser(info, &domain, size);
        break;
    }
    }
    if (text)
        ExFreePool(text);
    if (returned && (NT_SUCCESS(status) || status == STATUS_INFO_LENGTH_MISMATCH))
        KiCopyToUser(returned, &size, sizeof(size));
    *result = status;
    return TRUE;
}

NTSTATUS NTAPI NtQueryInformationProcess(HANDLE handle, PROCESSINFOCLASS klass, PVOID info, ULONG length,
                                         PULONG returned)
{
    ULONG alignment = sizeof(ULONG);
    switch ((ULONG)klass) {
    case 18:
    case 61:
    case 70:
    case 74:
    case 87:
        alignment = 1;
        break;
    case 47:
        alignment = 2;
        break;
    case 65:
    case 92:
    case 94:
    case 115:
        alignment = 8;
        break;
    default:
        break;
    }
    NTSTATUS status = KiProbeQueryBuffer(info, length, alignment, TRUE);
    if (NT_SUCCESS(status))
        status = KiProbeReturnLength(returned);
    if (!NT_SUCCESS(status))
        return status;
    /* like windows, these two check the length before the handle. */
    if ((ULONG)klass == ProcessDeviceMap) {
        /* PROCESS_DEVICEMAP_INFORMATION, or the _EX form whose flags may only ask for the luid device map. */
        if (length != 36 && length != 48)
            return STATUS_INFO_LENGTH_MISMATCH;
        if (length == 48) {
            ULONG flags;
            status = KiCopyFromUser(&flags, (PUCHAR)info + 40, sizeof(flags));
            if (!NT_SUCCESS(status))
                return status;
            if (flags & ~1u)
                return STATUS_INVALID_PARAMETER;
        }
    } else if ((ULONG)klass == ProcessImageInformation && length != sizeof(SECTION_IMAGE_INFORMATION)) {
        return STATUS_INFO_LENGTH_MISMATCH;
    }
    PEPROCESS process;
    status = PsReferenceProcessHandle(handle, query_rights(klass), &process);
    if (!NT_SUCCESS(status))
        return status;
    if (query_more(process, (ULONG)klass, info, length, returned, &status)) {
        ObDereferenceObject(process);
        return status;
    }
    union {
        PROCESS_BASIC_INFORMATION basic;
        ULONG_PTR ptr;
        ULONG u32[2];
        ULONG64 times[4];
        UCHAR bytes[1040];
    } out;
    ULONG size = 0;
    memset(&out, 0, sizeof(out));
    switch ((ULONG)klass) {
    case ProcessBasicInformation: {
        typedef struct {
            SIZE_T Size;
            PROCESS_BASIC_INFORMATION BasicInfo;
            ULONG Flags;
        } PROCESS_EXTENDED_BASIC_INFORMATION_K;
        PROCESS_BASIC_INFORMATION basic = {};
        basic.ExitStatus = process->ExitStatusReady ? process->ExitStatus : STATUS_PENDING;
        basic.PebBaseAddress = process->Peb;
        basic.AffinityMask = KiProcessAffinity(&process->Pcb);
        basic.BasePriority = process->Pcb.BasePriority;
        basic.UniqueProcessId = (ULONG_PTR)process->UniqueProcessId;
        basic.InheritedFromUniqueProcessId = (ULONG_PTR)process->InheritedFromUniqueProcessId;
        if (length == sizeof(PROCESS_EXTENDED_BASIC_INFORMATION_K)) {
            PROCESS_EXTENDED_BASIC_INFORMATION_K *ext = (PROCESS_EXTENDED_BASIC_INFORMATION_K *)out.bytes;
            ext->Size = sizeof(*ext);
            ext->BasicInfo = basic;
            ext->Flags = (process->Wow64Peb ? 0x2u : 0u) | (process->ExitStatusReady ? 0x4u : 0u);
            size = sizeof(*ext);
        } else if (length == sizeof(basic) || length < sizeof(basic)) {
            out.basic = basic;
            size = sizeof(basic);
        } else {
            size = sizeof(basic);
            if (returned) {
                if (KeGetPreviousMode() == UserMode)
                    KiCopyToUser(returned, &size, sizeof(size));
                else
                    *returned = size;
            }
            ObDereferenceObject(process);
            return STATUS_INFO_LENGTH_MISMATCH;
        }
        break;
    }
    case ProcessIoCounters:
        for (int i = 0; i < 6; i++) {
            ULONG64 v = (ULONG64)__atomic_load_n(&process->IoCounts[i], __ATOMIC_RELAXED);
            memcpy(out.bytes + i * sizeof(v), &v, sizeof(v));
        }
        size = 48;
        break;
    case ProcessDeviceMap: {
        ULONG drives;
        UCHAR types[32];
        query_device_map(&drives, types);
        status = KiCopyToUser(info, &drives, sizeof(drives));
        if (NT_SUCCESS(status))
            status = KiCopyToUser((PUCHAR)info + 4, types, sizeof(types));
        if (NT_SUCCESS(status) && returned)
            KiCopyToUser(returned, &length, sizeof(length));
        ObDereferenceObject(process);
        return status;
    }
    case ProcessImageInformation:
        if (!process->ImageSection) {
            status = STATUS_PROCESS_IS_TERMINATING;
            break;
        }
        MmGetSectionImageInformation(process->ImageSection, (SECTION_IMAGE_INFORMATION *)out.bytes);
        size = sizeof(SECTION_IMAGE_INFORMATION);
        break;
    case MX_PROCESS_SHUTDOWN_PARAMETERS:
        out.u32[0] = process->ShutdownLevel;
        out.u32[1] = process->ShutdownFlags & MX_SHUTDOWN_NORETRY;
        size = sizeof(MX_SHUTDOWN_PARAMETERS);
        break;
    case ProcessPriorityClass:
        out.bytes[0] = process->Foreground;
        out.bytes[1] = process->PriorityClass;
        size = sizeof(PROCESS_PRIORITY_CLASS);
        break;
    case ProcessPriorityBoost:
        out.u32[0] = process->DisableBoost;
        size = sizeof(ULONG);
        break;
    case ProcessTimes:
        process_times(process, out.times);
        size = sizeof(out.times);
        break;
    case ProcessQuotaLimits: {
        /* default working set limits, which bind nothing here. */
        ULONG64 *quota = (ULONG64 *)out.bytes;
        quota[2] = 200 * PAGE_SIZE;
        quota[3] = 1345 * PAGE_SIZE;
        *(PULONG)(out.bytes + 0x50) = 0xA;
        size = length >= 0x58 ? 0x58 : 0x30;
        break;
    }
    case ProcessVmCounters:
        size = MmQueryVmCounters(process, out.bytes, length);
        break;
    case ProcessDebugPort:
        /* windows tells only whether there is one. */
        out.ptr = process->DebugPort ? ~(ULONG_PTR)0 : 0;
        size = sizeof(ULONG_PTR);
        break;
    case ProcessHandleCount:
        /* the count alone, or with the peak after it: dbghelp asks for the four bytes, and a dump with handles failed. */
        out.u32[0] = out.u32[1] = (ULONG)process->HandleTable.Count;
        size = length == 4 ? 4 : 8;
        break;
    case ProcessWow64Information:
        /* the 32-bit peb of a wow64 process, else 0. */
        out.ptr = (ULONG_PTR)process->Wow64Peb;
        size = sizeof(ULONG_PTR);
        break;
    case ProcessDebugObjectHandle: {
        /* a handle of the debug object, or a null handle and no port, as windows answers without a debugger. */
        HANDLE none = nullptr;
        size = sizeof(HANDLE);
        status = length != size ? STATUS_INFO_LENGTH_MISMATCH : STATUS_PORT_NOT_SET;
        PVOID port = status == STATUS_PORT_NOT_SET ? process->DebugPort : nullptr;
        if (port && NT_SUCCESS(ObOpenObjectByPointer(port, 0, nullptr, 0x1F000F, DbgkDebugObjectType,
                                                     KeGetPreviousMode(), &none)))
            status = STATUS_SUCCESS;
        if (status == STATUS_PORT_NOT_SET || status == STATUS_SUCCESS) {
            if (KeGetPreviousMode() != UserMode)
                *(PHANDLE)info = none;
            else if (!NT_SUCCESS(KiCopyToUser(info, &none, size)))
                status = STATUS_ACCESS_VIOLATION;
        }
        if (returned) {
            if (KeGetPreviousMode() == UserMode)
                KiCopyToUser(returned, &size, sizeof(size));
            else
                *returned = size;
        }
        ObDereferenceObject(process);
        return status;
    }
    case ProcessDebugFlags:
        out.u32[0] = process->NoDebugInherit ? 0 : 1;
        size = sizeof(ULONG);
        break;
    case ProcessDefaultHardErrorMode:
        out.u32[0] = process->DefaultHardErrorMode;
        size = sizeof(ULONG);
        break;
    case ProcessExecuteFlags:
        /* permanent DEP, with the dispatch and sehop defaults of a 64-bit process. */
        out.u32[0] = 0x39;
        size = sizeof(ULONG);
        break;
    case ProcessProtectionInformation:
        size = 1;
        break;
    case ProcessSessionInformation:
        out.u32[0] = process->SessionId;
        size = sizeof(ULONG);
        break;
    case ProcessCookie:
        out.u32[0] = SharedUserData->Cookie ^ (ULONG)(ULONG_PTR)process->UniqueProcessId * 0x9E3779B1u;
        size = sizeof(ULONG);
        break;
    case ProcessMitigationPolicy:
        status = PspQueryMitigationPolicy(process, info, length, returned);
        ObDereferenceObject(process);
        return status;
    case ProcessHandleTable:
        status = query_handle_table(process, info, length, &size);
        if (returned)
            KiCopyToUser(returned, &size, sizeof(size));
        ObDereferenceObject(process);
        return status;
    case ProcessImageFileName:
    case ProcessImageFileNameWin32: {
        UNICODE_STRING *us = (UNICODE_STRING *)out.bytes;
        PUCHAR text = out.bytes + sizeof(UNICODE_STRING);
        ULONG capacity = sizeof(out.bytes) - sizeof(UNICODE_STRING) - sizeof(WCHAR);
        /* ProcessImageFileName gives the device path, the win32 class the drive path. */
        ULONG n = (ULONG)klass == ProcessImageFileName ? PsGetDeviceImagePath(process, (PWCHAR)text, capacity)
                  : process->ImagePath.Length <= capacity ? process->ImagePath.Length : capacity;
        if ((ULONG)klass != ProcessImageFileName)
            memcpy(text, process->ImagePath.Buffer, n);
        us->Length = (USHORT)n;
        us->MaximumLength = (USHORT)(n + 2);
        us->Buffer = (PWSTR)((PUCHAR)info + sizeof(UNICODE_STRING));
        size = sizeof(UNICODE_STRING) + n + 2;
        break;
    }
    default:
        status = STATUS_INVALID_INFO_CLASS;
        break;
    }
    if (NT_SUCCESS(status)) {
        if (length < size)
            status = STATUS_INFO_LENGTH_MISMATCH;
        else if (KeGetPreviousMode() == UserMode)
            status = KiCopyToUser(info, &out, size);
        else
            memcpy(info, &out, size);
        if (returned) {
            if (KeGetPreviousMode() == UserMode)
                KiCopyToUser(returned, &size, sizeof(size));
            else
                *returned = size;
        }
    }
    ObDereferenceObject(process);
    return status;
}

/* a realtime class needs the increase priority privilege. */
static NTSTATUS set_priority_class(PEPROCESS process, UCHAR klass)
{
    if (klass >= RTL_NUMBER_OF(g_class_base))
        return STATUS_INVALID_PARAMETER;
    if (klass == PROCESS_PRIORITY_CLASS_REALTIME && process->PriorityClass != klass &&
        !SepSinglePrivilegeCheck(SE_INC_BASE_PRIORITY_PRIVILEGE, KeGetPreviousMode()))
        return STATUS_PRIVILEGE_NOT_HELD;
    process->PriorityClass = klass;
    KiSetBasePriorityProcess(&process->Pcb, g_class_base[klass]);
    return STATUS_SUCCESS;
}

static void set_process_affinity(PEPROCESS process, ULONG64 mask)
{
    KiSetAffinityProcess(&process->Pcb, mask);
    if (process->Peb && process == PsCurrentProcess())
        process->Peb->ActiveProcessAffinityMask = mask;
}

/*
 * ProcessInstrumentationCallback, like windows: the callback alone or PROCESS_INSTRUMENTATION_CALLBACK_INFORMATION
 * with version and reserved zero. another process than the caller's needs the debug privilege. a null callback turns
 * it off.
 */
static NTSTATUS set_instrumentation_callback(HANDLE handle, PVOID info, ULONG length)
{
    if (length != 8 && length != 16)
        return STATUS_INFO_LENGTH_MISMATCH;
    ULONG64 in[2] = {};
    NTSTATUS status = KiCopyFromUser(length == 8 ? &in[1] : in, info, length);
    if (!NT_SUCCESS(status))
        return status;
    if (in[0] >> 32)
        return STATUS_INVALID_PARAMETER;
    if ((ULONG)in[0])
        return (NTSTATUS)0xC0000058L; /* STATUS_UNKNOWN_REVISION */
    if ((LONG64)(in[1] << 16) >> 16 != (LONG64)in[1])
        return STATUS_INVALID_PARAMETER;
    PEPROCESS process;
    status = PsReferenceProcessHandle(handle, PROCESS_SET_INFORMATION, &process);
    if (!NT_SUCCESS(status))
        return status;
    if (process != PsCurrentProcess() && !SeThreadHasPrivilege(SE_DEBUG_PRIVILEGE))
        status = STATUS_PRIVILEGE_NOT_HELD;
    else
        process->InstrumentationCallback = (PVOID)in[1];
    ObDereferenceObject(process);
    return status;
}

NTSTATUS NTAPI NtSetInformationProcess(HANDLE handle, PROCESSINFOCLASS klass, PVOID info, ULONG length)
{
    if (klass == ProcessAccessToken)
        return SepSetProcessAccessToken(handle, info, length);
    if ((ULONG)klass == 40) /* ProcessInstrumentationCallback */
        return set_instrumentation_callback(handle, info, length);
    if (klass == ProcessMitigationPolicy)
        return PspSetMitigationPolicy(handle, info, length);
    ULONG expected = 0;
    switch ((ULONG)klass) {
    case ProcessBasePriority:
    case ProcessPriorityBoost:
    case ProcessDefaultHardErrorMode:
    case ProcessDebugFlags:
    case MX_PROCESS_PRIORITY_CLASS_EX:
        expected = sizeof(ULONG);
        break;
    case ProcessPriorityClass:
        expected = sizeof(PROCESS_PRIORITY_CLASS);
        break;
    case ProcessAffinityMask:
        expected = sizeof(ULONG64);
        break;
    case MX_PROCESS_SHUTDOWN_PARAMETERS:
        expected = sizeof(MX_SHUTDOWN_PARAMETERS);
        break;
    default:
        break;
    }
    ULONG64 value = 0;
    if (expected) {
        if (length != expected)
            return STATUS_INFO_LENGTH_MISMATCH;
        if (!NT_SUCCESS(KiCopyFromUser(&value, info, expected)))
            return STATUS_ACCESS_VIOLATION;
    }
    PEPROCESS process;
    NTSTATUS status = PsReferenceProcessHandle(handle, PROCESS_SET_INFORMATION, &process);
    if (!NT_SUCCESS(status))
        return status;
    switch ((ULONG)klass) {
    case ProcessBasePriority: {
        /* the top bit asks for a bigger working set, which means nothing here. */
        LONG base = (LONG)(ULONG)value & 0x7FFFFFFF;
        if (base < 1 || base > 31)
            status = STATUS_INVALID_PARAMETER;
        else if (base > process->Pcb.BasePriority && !SepSinglePrivilegeCheck(SE_INC_BASE_PRIORITY_PRIVILEGE, KeGetPreviousMode()))
            status = STATUS_PRIVILEGE_NOT_HELD;
        else
            KiSetBasePriorityProcess(&process->Pcb, base);
        break;
    }
    case ProcessPriorityClass:
        status = set_priority_class(process, (UCHAR)(value >> 8));
        break;
    case MX_PROCESS_PRIORITY_CLASS_EX: {
        ULONG flags = (ULONG)value & 0xFFFF;
        if (!flags || (flags & ~(ULONG)(PROCESS_PRIORITY_CLASS_EX_FOREGROUND | PROCESS_PRIORITY_CLASS_EX_CLASS)))
            status = STATUS_INVALID_PARAMETER;
        else if (flags & PROCESS_PRIORITY_CLASS_EX_CLASS)
            status = set_priority_class(process, (UCHAR)(value >> 16));
        if (NT_SUCCESS(status) && (flags & PROCESS_PRIORITY_CLASS_EX_FOREGROUND))
            process->Foreground = (UCHAR)(value >> 24) != 0;
        break;
    }
    case ProcessAffinityMask: {
        ULONG64 mask = value;
        if (!mask || (mask & ~KiAllProcessors()))
            status = STATUS_INVALID_PARAMETER;
        else
            set_process_affinity(process, mask);
        break;
    }
    case ProcessPriorityBoost:
        process->DisableBoost = (ULONG)value != 0;
        break;
    case ProcessDebugFlags:
        /* PROCESS_DEBUG_INHERIT is the one flag, measured on windows 11 26300. */
        if ((ULONG)value & ~1u)
            status = STATUS_INVALID_PARAMETER;
        else
            process->NoDebugInherit = !((ULONG)value & 1);
        break;
    case ProcessDefaultHardErrorMode:
        /* the bits a job forces on its processes cannot be cleared. */
        process->DefaultHardErrorMode = (ULONG)value | PspJobForcedErrorMode(process);
        break;
    case ProcessWorkingSetWatch:
        /* page faults are not recorded, so there is nothing to start. */
        status = STATUS_INVALID_INFO_CLASS;
        break;
    case MX_PROCESS_SHUTDOWN_PARAMETERS:
        /* any level is taken. SHUTDOWN_NORETRY is the only flag. */
        if ((ULONG)(value >> 32) & ~(ULONG)MX_SHUTDOWN_NORETRY) {
            status = MX_STATUS_BAD_SHUTDOWN_FLAGS;
        } else {
            process->ShutdownLevel = (ULONG)value;
            process->ShutdownFlags = (ULONG)(value >> 32);
        }
        break;
    default:
        break;
    }
    ObDereferenceObject(process);
    return status;
}

static ACCESS_MASK map_process_access(ACCESS_MASK access)
{
    if (access & (MAXIMUM_ALLOWED | GENERIC_ALL))
        return PROCESS_ALL_ACCESS;
    ACCESS_MASK mapped = access & PROCESS_ALL_ACCESS;
    if (access & GENERIC_READ)
        mapped |= READ_CONTROL | PROCESS_VM_READ | PROCESS_QUERY_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION;
    if (access & GENERIC_WRITE)
        mapped |= READ_CONTROL | PROCESS_CREATE_PROCESS | PROCESS_CREATE_THREAD | PROCESS_VM_OPERATION |
                  PROCESS_VM_WRITE | PROCESS_DUP_HANDLE | PROCESS_TERMINATE | PROCESS_SET_QUOTA |
                  PROCESS_SET_INFORMATION | PROCESS_SUSPEND_RESUME;
    if (access & GENERIC_EXECUTE)
        mapped |= READ_CONTROL | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE;
    return mapped;
}

static ACCESS_MASK map_thread_access(ACCESS_MASK access)
{
    if (access & (MAXIMUM_ALLOWED | GENERIC_ALL))
        return THREAD_ALL_ACCESS;
    ACCESS_MASK mapped = access & THREAD_ALL_ACCESS;
    if (access & GENERIC_READ)
        mapped |= READ_CONTROL | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION;
    if (access & GENERIC_WRITE)
        mapped |= READ_CONTROL | THREAD_SUSPEND_RESUME | THREAD_SET_CONTEXT | THREAD_SET_INFORMATION |
                  THREAD_SET_LIMITED_INFORMATION | THREAD_SET_THREAD_TOKEN | THREAD_TERMINATE;
    if (access & GENERIC_EXECUTE)
        mapped |= READ_CONTROL | SYNCHRONIZE | THREAD_QUERY_LIMITED_INFORMATION | THREAD_TERMINATE;
    return mapped;
}

/* of the attributes, only handle inheritance matters. */
static NTSTATUS open_attributes(POBJECT_ATTRIBUTES attributes, PCLIENT_ID cid, CLIENT_ID *id, ULONG *handle_attributes)
{
    /*
     * like PsOpenProcess and PsOpenThread: the attributes are read without looking at their length, only the
     * name, which must be absent since these are found by id, and the handle attributes.
     */
    OBJECT_ATTRIBUTES oa;
    *handle_attributes = 0;
    if (!attributes || !NT_SUCCESS(KiCopyFromUser(&oa, attributes, sizeof(oa))))
        return STATUS_ACCESS_VIOLATION;
    if (oa.ObjectName)
        return STATUS_INVALID_PARAMETER_MIX;
    *handle_attributes = oa.Attributes & OBJ_INHERIT;
    if (!cid || !NT_SUCCESS(KiCopyFromUser(id, cid, sizeof(*id))))
        return STATUS_INVALID_PARAMETER_MIX;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI NtOpenProcess(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PCLIENT_ID cid)
{
    CLIENT_ID id;
    ULONG handle_attributes;
    NTSTATUS status = open_attributes(attributes, cid, &id, &handle_attributes);
    if (!NT_SUCCESS(status))
        return status;
    PEPROCESS process = PspLookupProcess(id.UniqueProcess);
    if (!process)
        return STATUS_INVALID_CID;
    if (id.UniqueThread && (HANDLE)(ULONG_PTR)id.UniqueThread != nullptr) {
        /* a thread id must belong to the process asked for. */
        PETHREAD thread = PspLookupThread(id.UniqueThread);
        if (!thread || (PEPROCESS)thread->Tcb.Process != process) {
            if (thread)
                ObDereferenceObject(thread);
            ObDereferenceObject(process);
            return STATUS_INVALID_CID;
        }
        ObDereferenceObject(thread);
    }
    /* the debug privilege opens any process, otherwise the process's descriptor decides. */
    ACCESS_MASK granted = access;
    if (!SeThreadHasPrivilege(SE_DEBUG_PRIVILEGE))
        status = ObCheckOpenAccess(process, access, UserMode, &granted);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(process);
        return status;
    }
    HANDLE h;
    status = ObInsertObject(process, map_process_access(granted), handle_attributes, &h);
    if (NT_SUCCESS(status))
        status = ObStoreHandle(handle, h);
    return status;
}

NTSTATUS NTAPI NtOpenThread(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PCLIENT_ID cid)
{
    CLIENT_ID id;
    ULONG handle_attributes;
    NTSTATUS status = open_attributes(attributes, cid, &id, &handle_attributes);
    if (!NT_SUCCESS(status))
        return status;
    if (!id.UniqueThread)
        return STATUS_INVALID_CID;
    PETHREAD thread = PspLookupThread(id.UniqueThread);
    if (!thread)
        return STATUS_INVALID_CID;
    if (id.UniqueProcess && (HANDLE)(ULONG_PTR)id.UniqueProcess != ((PEPROCESS)thread->Tcb.Process)->UniqueProcessId) {
        ObDereferenceObject(thread);
        return STATUS_INVALID_CID;
    }
    ACCESS_MASK granted = access;
    if (!SeThreadHasPrivilege(SE_DEBUG_PRIVILEGE))
        status = ObCheckOpenAccess(thread, access, UserMode, &granted);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(thread);
        return status;
    }
    HANDLE h;
    status = ObInsertObject(thread, map_thread_access(granted), handle_attributes, &h);
    if (NT_SUCCESS(status))
        status = ObStoreHandle(handle, h);
    return status;
}

static PVOID process_wait_object(PVOID object)
{
    return &((PEPROCESS)object)->Pcb.Header;
}

static PVOID thread_wait_object(PVOID object)
{
    return &((PETHREAD)object)->Tcb.Header;
}

void PspThreadDelete(PVOID object);

void PsInitialize(void)
{
    InitializeListHead(&PsActiveProcessHead);
    g_cid_capacity = 65536 / 4;
    g_cid_table = ExAllocatePool2(POOL_FLAG_NON_PAGED, g_cid_capacity * sizeof(PVOID), KI_TAG('P', 's', 'C', 'i'));
    for (ULONG shard = 0; shard < CID_LOCK_SHARDS; shard++) {
        for (ULONG w = 0; w < CID_SHARD_WORDS; w++)
            g_cid_locks[shard].free_bits[w] = ~0ull;
    }
    /* reserve index 0 (null) and index 1 (system id = 4). */
    g_cid_locks[0].free_bits[0] &= ~1ull;
    g_cid_locks[1].free_bits[0] &= ~1ull;

    OBJECT_TYPE_INITIALIZER init = {};
    init.ValidAccessMask = PROCESS_ALL_ACCESS;
    init.DeleteProcedure = process_delete;
    init.ImplyAccess = imply_process_access;
    init.WaitObject = process_wait_object;
    ObSetGenericMapping(&init, 0x20410, 0x20BEA, 0x121001, 0x1FFFFF);
    PsProcessTypeObject = ObCreateObjectType(L"Process", &init);
    init.ImplyAccess = imply_thread_access;
    init.ValidAccessMask = THREAD_ALL_ACCESS;
    init.DeleteProcedure = PspThreadDelete;
    init.WaitObject = thread_wait_object;
    ObSetGenericMapping(&init, 0x20048, 0x20437, 0x121800, 0x1FFFFF);
    PsThreadTypeObject = ObCreateObjectType(L"Thread", &init);
    PspInitializeJobs();

    /* the system process owns kernel handles and system threads. */
    PEPROCESS system;
    ObCreateObject(PsProcessTypeObject, nullptr, KernelMode, sizeof(EPROCESS), (PVOID *)&system);
    memset(system, 0, sizeof(*system));
    ExInitializeRundownProtection(&system->ExitRundown);
    system->Pcb.Header.Type = ProcessObject;
    InitializeListHead(&system->Pcb.Header.WaitListHead);
    InitializeListHead(&system->Pcb.ThreadListHead);
    InitializeListHead(&system->ThreadListHead);
    ObInitializeHandleTable(&system->HandleTable);
    system->SystemProcess = TRUE;
    system->Pcb.BasePriority = 8;
    system->PriorityClass = PROCESS_PRIORITY_CLASS_NORMAL;
    system->UniqueProcessId = (HANDLE)4;
    /* the system process is as old as the boot. */
    system->CreateTime = HalBootInfo->boot_filetime;
    g_cid_table[1] = system;
    memcpy(system->ImageFileName, "System", 7);
    g_system_root = MiCreateSystemRoot();
    system->Pcb.DirectoryTableBase = g_system_root;
    /* the user half of the system root is the system process's own, where drivers map views as on windows. */
    ExInitializeFastMutex(&system->AddressSpace.Lock);
    system->AddressSpace.RootPhys = g_system_root;
    system->AddressSpace.Root = HalPhysmap(g_system_root);
    KeInitializeEvent(&system->ExitEvent, NotificationEvent, FALSE);
    InsertTailList(&PsActiveProcessHead, &system->ActiveProcessLinks);
    PsInitialSystemProcess = system;
    PsIdleProcess = system;
    KiSwitchAddressSpace(&system->Pcb);

    PsInitializeIdleThread();
}
