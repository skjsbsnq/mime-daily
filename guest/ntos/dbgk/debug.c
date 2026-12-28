/*
 * user mode debugging, as Dbgk of ntoskrnl 26300 has it. a debug object holds the events of the processes whose
 * debug port it is: the thread an event comes from waits, with the other threads of its process frozen, until the
 * debugger continues it with NtDebugContinue. NtWaitForDebugEvent hands out the oldest event not yet read, as a
 * DBGUI_WAIT_STATE_CHANGE with handles opened in the debugger. the first thread of a process tells its creation and
 * ntdll's mapping, NtMapViewOfSection and NtUnmapViewOfSection of an image tell the libraries, exceptions go to the
 * debugger before the program's handlers and again when none took them, threads and the process tell their end.
 * NtDebugActiveProcess queues the creation, threads and libraries of a process that runs already, events nobody
 * waits for.
 */
#include "../ntos.h"

#define DEBUG_READ_EVENT 0x0001
#define DEBUG_PROCESS_ASSIGN 0x0002
#define DEBUG_SET_INFORMATION 0x0004
#define DEBUG_KILL_ON_CLOSE 0x1

#define DBG_CONTINUE_ ((NTSTATUS)0x00010002L)
#define DBG_EXCEPTION_HANDLED_ ((NTSTATUS)0x00010001L)
#define DBG_EXCEPTION_NOT_HANDLED_ ((NTSTATUS)0x80010001L)
#define DBG_REPLY_LATER_ ((NTSTATUS)0x40010001L)
#define DBG_TERMINATE_THREAD_ ((NTSTATUS)0x40010003L)
#define DBG_TERMINATE_PROCESS_ ((NTSTATUS)0x40010004L)
#define STATUS_SINGLE_STEP_ ((NTSTATUS)0x80000004L)

enum {
    DbgCreateThreadStateChange = 2,
    DbgCreateProcessStateChange,
    DbgExitThreadStateChange,
    DbgExitProcessStateChange,
    DbgExceptionStateChange,
    DbgBreakpointStateChange,
    DbgSingleStepStateChange,
    DbgLoadDllStateChange,
    DbgUnloadDllStateChange,
};

/* DBGUI_WAIT_STATE_CHANGE: the state, the client id, then the state's information. */
#define WAIT_STATE_SIZE 0xB8
#define WAIT_STATE_INFO 0x18

/* the event was handed out, nobody waits for it, its thread stopped waiting, the debugger went away. */
#define EVENT_READ 0x1
#define EVENT_NOWAIT 0x2
#define EVENT_ABANDONED 0x4

typedef struct DEBUG_EVENT_ENTRY {
    LIST_ENTRY Link;
    ULONG Flags;
    ULONG State;
    KEVENT Done;
    NTSTATUS Status;
    PEPROCESS Process;
    PETHREAD Thread;
    PFILE_OBJECT File; /* the image of a creation or a library, opened in the debugger as it reads the event. */
    UCHAR Info[WAIT_STATE_SIZE - WAIT_STATE_INFO];
} DEBUG_EVENT_ENTRY;

typedef struct DEBUG_OBJECT {
    KEVENT EventsPresent;
    FAST_MUTEX Lock;
    LIST_ENTRY Events;
    ULONG Flags;
    BOOLEAN Deleting;
} DEBUG_OBJECT;

static FAST_MUTEX g_port_lock;
const ULONG DbgkObjectSize = sizeof(DEBUG_OBJECT);

void DbgkInitialize(void)
{
    ExInitializeFastMutex(&g_port_lock);
}

void DbgkInitializeObject(PVOID body, ULONG flags)
{
    DEBUG_OBJECT *debug = body;
    KeInitializeEvent(&debug->EventsPresent, NotificationEvent, FALSE);
    ExInitializeFastMutex(&debug->Lock);
    InitializeListHead(&debug->Events);
    debug->Flags = flags;
}

/* the debug port of a process, referenced, or none. */
static DEBUG_OBJECT *port_of(PEPROCESS process)
{
    ExAcquireFastMutex(&g_port_lock);
    DEBUG_OBJECT *debug = process->DebugPort;
    if (debug)
        ObReferenceObject(debug);
    ExReleaseFastMutex(&g_port_lock);
    return debug;
}

static void free_entry(DEBUG_EVENT_ENTRY *e)
{
    if (e->File)
        ObDereferenceObject(e->File);
    ObDereferenceObject(e->Thread);
    ObDereferenceObject(e->Process);
    ExFreePool(e);
}

/* the waiting thread goes on with the status, or an event nobody waits for is let go. */
static void complete(DEBUG_EVENT_ENTRY *e, NTSTATUS status)
{
    if (e->Flags & (EVENT_NOWAIT | EVENT_ABANDONED)) {
        free_entry(e);
        return;
    }
    e->Status = status;
    KeSetEvent(&e->Done, 0, FALSE);
}

static DEBUG_EVENT_ENTRY *new_entry(ULONG state, PEPROCESS process, PETHREAD thread, ULONG flags)
{
    DEBUG_EVENT_ENTRY *e = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*e), KI_TAG('D', 'b', 'g', 'E'));
    if (!e)
        return nullptr;
    memset(e, 0, sizeof(*e));
    e->State = state;
    e->Flags = flags;
    KeInitializeEvent(&e->Done, NotificationEvent, FALSE);
    ObReferenceObject(process);
    ObReferenceObject(thread);
    e->Process = process;
    e->Thread = thread;
    return e;
}

static void queue(DEBUG_OBJECT *debug, DEBUG_EVENT_ENTRY *e)
{
    InsertTailList(&debug->Events, &e->Link);
    KeSetEvent(&debug->EventsPresent, 0, FALSE);
}

/*
 * DbgkpSendApiMessage: the event goes to the port of the current process and the thread waits for the debugger's
 * answer, the other threads frozen meanwhile. no port, or a debugger that went away, answers not handled. a thread
 * being ended stops waiting, unless the event tells its own end.
 */
static NTSTATUS send_event(DEBUG_EVENT_ENTRY *e, BOOLEAN freeze)
{
    PEPROCESS process = e->Process;
    DEBUG_OBJECT *debug = port_of(process);
    if (!debug) {
        free_entry(e);
        return DBG_EXCEPTION_NOT_HANDLED_;
    }
    BOOLEAN ending = e->State == DbgExitThreadStateChange || e->State == DbgExitProcessStateChange;
    if (freeze)
        PspFreezeOtherThreads(process, TRUE);
    ExAcquireFastMutex(&debug->Lock);
    if (debug->Deleting) {
        ExReleaseFastMutex(&debug->Lock);
        if (freeze)
            PspFreezeOtherThreads(process, FALSE);
        free_entry(e);
        ObDereferenceObject(debug);
        return DBG_EXCEPTION_NOT_HANDLED_;
    }
    queue(debug, e);
    ExReleaseFastMutex(&debug->Lock);
    NTSTATUS status;
    BOOLEAN free_by_sender = TRUE;
    for (;;) {
        LARGE_INTEGER poll = {.QuadPart = -100 * 10000};
        if (KeWaitForSingleObject(&e->Done, Executive, KernelMode, FALSE, &poll) == STATUS_SUCCESS) {
            status = e->Status;
            break;
        }
        if (ending || !e->Thread->Tcb.Terminating)
            continue;
        ExAcquireFastMutex(&debug->Lock);
        BOOLEAN done = KeReadStateEvent(&e->Done) != 0;
        status = done ? e->Status : DBG_EXCEPTION_NOT_HANDLED_;
        if (!done) {
            if (e->Flags & EVENT_READ) {
                /* The debugger will free this entry on continue or detach. */
                e->Flags |= EVENT_ABANDONED;
                free_by_sender = FALSE;
            } else {
                RemoveEntryList(&e->Link);
            }
        }
        ExReleaseFastMutex(&debug->Lock);
        break;
    }
    if (freeze)
        PspFreezeOtherThreads(process, FALSE);
    if (free_by_sender)
        free_entry(e);
    ObDereferenceObject(debug);
    return status;
}

static BOOLEAN reported(void)
{
    PETHREAD thread = PsCurrentThread();
    PEPROCESS process = PsCurrentProcess();
    return process->DebugPort && !thread->HideFromDebugger && !thread->SystemThread;
}

/* the symbol table numbers of an image's file header, which the debug information fields carry. */
static void debug_info(PVOID base, ULONG *offset, ULONG *size)
{
    *offset = *size = 0;
    IMAGE_DOS_HEADER dos;
    if (!NT_SUCCESS(KiCopyFromUser(&dos, base, sizeof(dos))) || dos.e_magic != IMAGE_DOS_SIGNATURE)
        return;
    IMAGE_FILE_HEADER header;
    if (NT_SUCCESS(KiCopyFromUser(&header, (PUCHAR)base + dos.e_lfanew + 4, sizeof(header)))) {
        *offset = header.PointerToSymbolTable;
        *size = header.NumberOfSymbols;
    }
}

static void put_ptr(UCHAR *info, ULONG at, ULONG_PTR value)
{
    memcpy(info + at, &value, sizeof(value));
}

static void put_u32(UCHAR *info, ULONG at, ULONG value)
{
    memcpy(info + at, &value, sizeof(value));
}

/* DBGKM_LOAD_DLL without its file handle: the base, the debug information and where the name is in the process. */
static void load_dll_info(DEBUG_EVENT_ENTRY *e, PVOID base, PVOID name_pointer)
{
    ULONG offset, size;
    debug_info(base, &offset, &size);
    put_ptr(e->Info, 8, (ULONG_PTR)base);
    put_u32(e->Info, 0x10, offset);
    put_u32(e->Info, 0x14, size);
    put_ptr(e->Info, 0x18, (ULONG_PTR)name_pointer);
}

/* DBGKM_CREATE_PROCESS without its handles. */
static void create_process_info(DEBUG_EVENT_ENTRY *e, PEPROCESS process, PETHREAD thread)
{
    ULONG offset, size;
    debug_info(process->SectionBaseAddress, &offset, &size);
    put_ptr(e->Info, 0x20, (ULONG_PTR)process->SectionBaseAddress);
    put_u32(e->Info, 0x28, offset);
    put_u32(e->Info, 0x2C, size);
    put_ptr(e->Info, 0x38, (ULONG_PTR)thread->Win32StartAddress);
    if (process->ImageSection && process->ImageSection->File) {
        e->File = process->ImageSection->File;
        ObReferenceObject(e->File);
    }
}

static PFILE_OBJECT file_of_view(PVOID base)
{
    PMMADDRESS_SPACE as = &PsCurrentProcess()->AddressSpace;
    PFILE_OBJECT file = nullptr;
    MiLockAddressSpace(as);
    PMMVAD vad = MiFindVad(as, (ULONG_PTR)base);
    if (vad && vad->Type == MiVadImage && vad->Section && vad->Section->File) {
        file = vad->Section->File;
        ObReferenceObject(file);
    }
    MiUnlockAddressSpace(as);
    return file;
}

/* where the kernel mapped the 32-bit ntdll, the view of its section. */
static PVOID wow64_ntdll(PEPROCESS process)
{
    if (!PspWow64NtdllSection)
        return nullptr;
    ULONG_PTR bases[2] = {PspWow64NtdllSection->RelocBase, (ULONG_PTR)PspWow64NtdllSection->Image.ImageBase};
    PMMADDRESS_SPACE as = &process->AddressSpace;
    PVOID found = nullptr;
    MiLockAddressSpace(as);
    for (ULONG i = 0; i < 2 && !found; i++) {
        PMMVAD vad = bases[i] ? MiFindVad(as, bases[i]) : nullptr;
        if (vad && vad->Section == PspWow64NtdllSection)
            found = (PVOID)vad->StartVa;
    }
    MiUnlockAddressSpace(as);
    return found;
}

/*
 * DbgkCreateThread: the first thread of a debugged process tells its creation and the view of ntdll the kernel made,
 * the others their start.
 */
void DbgkCreateThread(void)
{
    if (!reported())
        return;
    PETHREAD thread = PsCurrentThread();
    PEPROCESS process = PsCurrentProcess();
    if (!__atomic_exchange_n(&process->DebugCreateReported, TRUE, __ATOMIC_ACQ_REL)) {
        DEBUG_EVENT_ENTRY *e = new_entry(DbgCreateProcessStateChange, process, thread, 0);
        if (!e)
            return;
        create_process_info(e, process, thread);
        send_event(e, TRUE);
        if (process->NtdllBase && (e = new_entry(DbgLoadDllStateChange, process, thread, 0))) {
            e->File = file_of_view(process->NtdllBase);
            load_dll_info(e, process->NtdllBase, &((PNT_TIB)thread->Tcb.Teb)->ArbitraryUserPointer);
            send_event(e, TRUE);
        }
        /* a 32-bit program also has the 32-bit ntdll the kernel mapped, as DbgkCreateThread tells it. */
        PVOID ntdll32 = PspIsWow64Process(process) ? wow64_ntdll(process) : nullptr;
        if (ntdll32 && (e = new_entry(DbgLoadDllStateChange, process, thread, 0))) {
            e->File = file_of_view(ntdll32);
            load_dll_info(e, ntdll32, &((PNT_TIB)thread->Tcb.Teb)->ArbitraryUserPointer);
            send_event(e, TRUE);
        }
        return;
    }
    DEBUG_EVENT_ENTRY *e = new_entry(DbgCreateThreadStateChange, process, thread, 0);
    if (!e)
        return;
    put_ptr(e->Info, 0x10, (ULONG_PTR)thread->Win32StartAddress);
    send_event(e, TRUE);
}

void DbgkExitThread(NTSTATUS status, BOOLEAN last)
{
    if (!reported())
        return;
    PEPROCESS process = PsCurrentProcess();
    DEBUG_EVENT_ENTRY *e = new_entry(last ? DbgExitProcessStateChange : DbgExitThreadStateChange, process,
                                     PsCurrentThread(), 0);
    if (!e)
        return;
    put_u32(e->Info, 0, (ULONG)(last && process->Terminating ? process->ExitStatus : status));
    send_event(e, !last);
}

/* DbgkMapViewOfSection: an image view the process made of itself, its name where ntdll keeps it in the teb. */
void DbgkMapViewOfSection(PVOID base)
{
    if (!reported())
        return;
    PETHREAD thread = PsCurrentThread();
    DEBUG_EVENT_ENTRY *e = new_entry(DbgLoadDllStateChange, PsCurrentProcess(), thread, 0);
    if (!e)
        return;
    e->File = file_of_view(base);
    load_dll_info(e, base, &((PNT_TIB)thread->Tcb.Teb)->ArbitraryUserPointer);
    send_event(e, TRUE);
}

void DbgkUnMapViewOfSection(PVOID base)
{
    if (!reported())
        return;
    DEBUG_EVENT_ENTRY *e = new_entry(DbgUnloadDllStateChange, PsCurrentProcess(), PsCurrentThread(), 0);
    if (!e)
        return;
    put_ptr(e->Info, 0, (ULONG_PTR)base);
    send_event(e, TRUE);
}

/*
 * DbgkForwardException: the exception goes to the debugger first, and again as a second chance when no handler of
 * the program took it. TRUE when the debugger handled it.
 */
BOOLEAN DbgkForwardException(PEXCEPTION_RECORD record, BOOLEAN second_chance)
{
    if (!reported())
        return FALSE;
    /* DbgkpConvertKernelToUserStateChange: the wx86 codes of 32-bit code stay exceptions, wow64 tells them apart. */
    ULONG state = record->ExceptionCode == STATUS_BREAKPOINT     ? DbgBreakpointStateChange
                  : record->ExceptionCode == STATUS_SINGLE_STEP_ ? DbgSingleStepStateChange
                                                                 : DbgExceptionStateChange;
    DEBUG_EVENT_ENTRY *e = new_entry(state, PsCurrentProcess(), PsCurrentThread(), 0);
    if (!e)
        return FALSE;
    memcpy(e->Info, record, sizeof(EXCEPTION_RECORD));
    put_u32(e->Info, sizeof(EXCEPTION_RECORD), !second_chance);
    NTSTATUS status = send_event(e, TRUE);
    return status == DBG_CONTINUE_ || status == DBG_EXCEPTION_HANDLED_;
}

/* ------------------------------------------------------------------ attaching */

static void set_being_debugged(PEPROCESS process, BOOLEAN on)
{
    if (!process->Peb)
        return;
    UCHAR value = on;
    PKPROCESS saved;
    KeStackAttachProcess(&process->Pcb, &saved);
    KiCopyToUser((PUCHAR)process->Peb + 2, &value, 1);
    if (process->Wow64Peb)
        KiCopyToUser((PUCHAR)process->Wow64Peb + 2, &value, 1);
    KeUnstackDetachProcess(&saved);
}

/* the port of a process, which takes a reference of the object. fails if it has one already. */
static NTSTATUS set_port(PEPROCESS process, DEBUG_OBJECT *debug)
{
    ExAcquireFastMutex(&g_port_lock);
    NTSTATUS status = STATUS_SUCCESS;
    if (process->DebugPort)
        status = STATUS_PORT_ALREADY_SET;
    else if (debug->Deleting)
        status = STATUS_DEBUGGER_INACTIVE;
    else {
        ObReferenceObject(debug);
        process->DebugPort = debug;
    }
    ExReleaseFastMutex(&g_port_lock);
    return status;
}

/* the debug object a creation names: the process starts debugged. */
NTSTATUS DbgkSetProcessDebugObject(PEPROCESS process, HANDLE handle, BOOLEAN no_inherit)
{
    DEBUG_OBJECT *debug;
    NTSTATUS status = ObReferenceHandleFor(handle, DEBUG_PROCESS_ASSIGN, DbgkDebugObjectType, KeGetPreviousMode(), &debug);
    if (!NT_SUCCESS(status))
        return status;
    status = set_port(process, debug);
    ObDereferenceObject(debug);
    if (NT_SUCCESS(status)) {
        process->NoDebugInherit = no_inherit;
        set_being_debugged(process, TRUE);
    }
    return status;
}

/* a child of a process debugged with DEBUG_PROCESS is debugged by the same debugger. */
void DbgkInheritDebugPort(PEPROCESS process, PEPROCESS parent)
{
    if (process->DebugPort || !parent || parent->NoDebugInherit)
        return;
    DEBUG_OBJECT *debug = port_of(parent);
    if (!debug)
        return;
    if (NT_SUCCESS(set_port(process, debug)))
        set_being_debugged(process, TRUE);
    ObDereferenceObject(debug);
}

void DbgkProcessDelete(PEPROCESS process)
{
    DEBUG_OBJECT *debug = __atomic_exchange_n((DEBUG_OBJECT **)&process->DebugPort, nullptr, __ATOMIC_ACQ_REL);
    if (debug)
        ObDereferenceObject(debug);
}

/*
 * DbgkpPostFakeProcessCreateMessages: the creation of a running process, a thread event for each other thread and a
 * library event for each module of its loader list, none of them waited for.
 */
static void post_attach_events(DEBUG_OBJECT *debug, PEPROCESS process)
{
    PETHREAD threads[256];
    ULONG count = 0;
    ULONG64 s = KiAcquireDispatcherLock();
    for (PLIST_ENTRY l = process->ThreadListHead.Flink; l != &process->ThreadListHead && count < RTL_NUMBER_OF(threads);
         l = l->Flink) {
        PETHREAD t = CONTAINING_RECORD(l, ETHREAD, ThreadListEntry);
        if (t->Tcb.Terminating || t->SystemThread || t->HideFromDebugger)
            continue;
        ObReferenceObject(t);
        threads[count++] = t;
    }
    KiReleaseDispatcherLock(s);
    if (!count)
        return;
    ExAcquireFastMutex(&debug->Lock);
    DEBUG_EVENT_ENTRY *e = new_entry(DbgCreateProcessStateChange, process, threads[0], EVENT_NOWAIT);
    if (e) {
        create_process_info(e, process, threads[0]);
        queue(debug, e);
    }
    for (ULONG i = 1; i < count; i++)
        if ((e = new_entry(DbgCreateThreadStateChange, process, threads[i], EVENT_NOWAIT))) {
            put_ptr(e->Info, 0x10, (ULONG_PTR)threads[i]->Win32StartAddress);
            queue(debug, e);
        }
    ExReleaseFastMutex(&debug->Lock);
    /* the modules of the loader's list, the image itself left out, read in the process. */
    enum { MODULES = 512 };
    typedef struct {
        PVOID Base;
        PFILE_OBJECT File;
        UCHAR Info[0x20];
    } MODULE;
    MODULE *list = ExAllocatePool2(POOL_FLAG_NON_PAGED, MODULES * sizeof(MODULE), KI_TAG('D', 'b', 'g', 'M'));
    if (!list) {
        for (ULONG i = 0; i < count; i++)
            ObDereferenceObject(threads[i]);
        return;
    }
    PKPROCESS saved;
    KeStackAttachProcess(&process->Pcb, &saved);
    ULONG modules = 0;
    ULONG_PTR ldr = 0;
    if (process->Peb && NT_SUCCESS(KiCopyFromUser(&ldr, (PUCHAR)process->Peb + 0x18, sizeof(ldr))) && ldr) {
        ULONG_PTR head = ldr + 0x10, link = 0;
        KiCopyFromUser(&link, (PVOID)head, sizeof(link));
        for (ULONG n = 0; link && link != head && n < MODULES; n++) {
            ULONG_PTR base = 0;
            if (!NT_SUCCESS(KiCopyFromUser(&base, (PVOID)(link + 0x30), sizeof(base))))
                break;
            if (base && base != (ULONG_PTR)process->SectionBaseAddress)
                list[modules++].Base = (PVOID)base;
            if (!NT_SUCCESS(KiCopyFromUser(&link, (PVOID)link, sizeof(link))))
                break;
        }
    }
    /* and those of the 32-bit loader of a 32-bit program, as DbgkpPostFakeModuleMessages walks both. */
    ULONG ldr32 = 0;
    if (process->Wow64Peb && NT_SUCCESS(KiCopyFromUser(&ldr32, (PUCHAR)process->Wow64Peb + 0xC, sizeof(ldr32))) && ldr32) {
        ULONG head = ldr32 + 0xC, link = 0;
        KiCopyFromUser(&link, (PVOID)(ULONG_PTR)head, sizeof(link));
        for (ULONG n = 0; link && link != head && modules < MODULES && n < MODULES; n++) {
            ULONG base = 0;
            if (!NT_SUCCESS(KiCopyFromUser(&base, (PVOID)(ULONG_PTR)(link + 0x18), sizeof(base))))
                break;
            if (base && base != (ULONG_PTR)process->SectionBaseAddress)
                list[modules++].Base = (PVOID)(ULONG_PTR)base;
            if (!NT_SUCCESS(KiCopyFromUser(&link, (PVOID)(ULONG_PTR)link, sizeof(link))))
                break;
        }
    }
    PMMADDRESS_SPACE as = &process->AddressSpace;
    MiLockAddressSpace(as);
    for (ULONG i = 0; i < modules; i++) {
        PMMVAD vad = MiFindVad(as, (ULONG_PTR)list[i].Base);
        list[i].File = vad && vad->Type == MiVadImage && vad->Section ? vad->Section->File : nullptr;
        if (list[i].File)
            ObReferenceObject(list[i].File);
    }
    MiUnlockAddressSpace(as);
    for (ULONG i = 0; i < modules; i++) {
        DEBUG_EVENT_ENTRY probe = {};
        load_dll_info(&probe, list[i].Base, nullptr);
        memcpy(list[i].Info, probe.Info, sizeof(list[i].Info));
    }
    KeUnstackDetachProcess(&saved);
    ExAcquireFastMutex(&debug->Lock);
    for (ULONG i = 0; i < modules; i++) {
        e = new_entry(DbgLoadDllStateChange, process, threads[0], EVENT_NOWAIT);
        if (!e) {
            if (list[i].File)
                ObDereferenceObject(list[i].File);
            continue;
        }
        memcpy(e->Info, list[i].Info, sizeof(list[i].Info));
        e->File = list[i].File;
        queue(debug, e);
    }
    ExReleaseFastMutex(&debug->Lock);
    ExFreePool(list);
    for (ULONG i = 0; i < count; i++)
        ObDereferenceObject(threads[i]);
}

NTSTATUS NTAPI NtDebugActiveProcess(HANDLE process_handle, HANDLE debug_handle)
{
    PEPROCESS process;
    NTSTATUS status = PsReferenceProcessHandle(process_handle, PROCESS_SUSPEND_RESUME, &process);
    if (!NT_SUCCESS(status))
        return status;
    DEBUG_OBJECT *debug;
    status = ObReferenceHandleFor(debug_handle, DEBUG_PROCESS_ASSIGN, DbgkDebugObjectType, KeGetPreviousMode(), &debug);
    if (NT_SUCCESS(status)) {
        if (process == PsCurrentProcess() || process->SystemProcess || process == PsInitialSystemProcess)
            status = STATUS_ACCESS_DENIED;
        else if (process->Terminating)
            status = STATUS_PROCESS_IS_TERMINATING;
        else
            status = set_port(process, debug);
        if (NT_SUCCESS(status)) {
            process->DebugCreateReported = TRUE;
            post_attach_events(debug, process);
            set_being_debugged(process, TRUE);
        }
        ObDereferenceObject(debug);
    }
    ObDereferenceObject(process);
    return status;
}

/* the events of one process, or of every process when none is named, are done with: their threads go on. */
static void release_events(DEBUG_OBJECT *debug, PEPROCESS process, NTSTATUS status)
{
    ExAcquireFastMutex(&debug->Lock);
    for (PLIST_ENTRY l = debug->Events.Flink; l != &debug->Events;) {
        DEBUG_EVENT_ENTRY *e = CONTAINING_RECORD(l, DEBUG_EVENT_ENTRY, Link);
        l = l->Flink;
        if (process && e->Process != process)
            continue;
        RemoveEntryList(&e->Link);
        complete(e, status);
    }
    if (IsListEmpty(&debug->Events))
        KeClearEvent(&debug->EventsPresent);
    ExReleaseFastMutex(&debug->Lock);
}

NTSTATUS NTAPI NtRemoveProcessDebug(HANDLE process_handle, HANDLE debug_handle)
{
    PEPROCESS process;
    NTSTATUS status = PsReferenceProcessHandle(process_handle, PROCESS_SUSPEND_RESUME, &process);
    if (!NT_SUCCESS(status))
        return status;
    DEBUG_OBJECT *debug;
    status = ObReferenceHandleFor(debug_handle, DEBUG_PROCESS_ASSIGN, DbgkDebugObjectType, KeGetPreviousMode(), &debug);
    if (NT_SUCCESS(status)) {
        ExAcquireFastMutex(&g_port_lock);
        BOOLEAN ours = process->DebugPort == debug;
        if (ours)
            process->DebugPort = nullptr;
        ExReleaseFastMutex(&g_port_lock);
        if (ours) {
            release_events(debug, process, DBG_CONTINUE_);
            set_being_debugged(process, FALSE);
            ObDereferenceObject(debug);
        } else {
            status = STATUS_PORT_NOT_SET;
        }
        ObDereferenceObject(debug);
    }
    ObDereferenceObject(process);
    return status;
}

/* ------------------------------------------------------------------ the object */

/*
 * DbgkpCloseObject: when the last handle of the debugger goes, its processes are no longer debugged, ended if it asked
 * for that, and the threads that wait go on.
 */
void DbgkCloseObject(PEPROCESS owner, PVOID object, ULONG handle_count)
{
    if (handle_count != 1)
        return;
    DEBUG_OBJECT *debug = object;
    ExAcquireFastMutex(&debug->Lock);
    debug->Deleting = TRUE;
    ExReleaseFastMutex(&debug->Lock);
    PEPROCESS processes[256];
    ULONG count = 0;
    ExAcquireFastMutex(&g_port_lock);
    ULONG64 s = KiAcquireDispatcherLock();
    for (PLIST_ENTRY l = PsActiveProcessHead.Flink; l != &PsActiveProcessHead && count < RTL_NUMBER_OF(processes);
         l = l->Flink) {
        PEPROCESS p = CONTAINING_RECORD(l, EPROCESS, ActiveProcessLinks);
        /* A process already being deleted releases its own port in DbgkProcessDelete. */
        if (__atomic_load_n(&p->DebugPort, __ATOMIC_ACQUIRE) != debug || !ObReferenceObjectSafe(p))
            continue;
        p->DebugPort = nullptr;
        processes[count++] = p;
    }
    KiReleaseDispatcherLock(s);
    ExReleaseFastMutex(&g_port_lock);
    for (ULONG i = 0; i < count; i++) {
        if (debug->Flags & DEBUG_KILL_ON_CLOSE)
            PspTerminateProcess(processes[i], STATUS_DEBUGGER_INACTIVE);
        else
            set_being_debugged(processes[i], FALSE);
        ObDereferenceObject(processes[i]);
        /* the reference the port held. */
        ObDereferenceObject(debug);
    }
    release_events(debug, nullptr, STATUS_DEBUGGER_INACTIVE);
}

NTSTATUS NTAPI NtSetInformationDebugObject(HANDLE handle, ULONG klass, PVOID info, ULONG length, PULONG returned)
{
    if (klass != 1)
        return STATUS_INVALID_PARAMETER;
    if (returned) {
        ULONG need = sizeof(ULONG);
        if (!NT_SUCCESS(KiCopyToUser(returned, &need, sizeof(need))))
            return STATUS_ACCESS_VIOLATION;
    }
    if (length != sizeof(ULONG))
        return STATUS_INFO_LENGTH_MISMATCH;
    ULONG flags;
    if (!NT_SUCCESS(KiCopyFromUser(&flags, info, sizeof(flags))))
        return STATUS_ACCESS_VIOLATION;
    if (flags & ~DEBUG_KILL_ON_CLOSE)
        return STATUS_INVALID_PARAMETER;
    DEBUG_OBJECT *debug;
    NTSTATUS status = ObReferenceHandleFor(handle, DEBUG_SET_INFORMATION, DbgkDebugObjectType, KeGetPreviousMode(), &debug);
    if (!NT_SUCCESS(status))
        return status;
    debug->Flags = flags;
    ObDereferenceObject(debug);
    return STATUS_SUCCESS;
}

/* DbgkpOpenHandles: the handles the state carries, made in the debugger as it reads the event. */
static void open_handles(DEBUG_EVENT_ENTRY *e, UCHAR *state)
{
    UCHAR *info = state + WAIT_STATE_INFO;
    HANDLE h;
    switch (e->State) {
    case DbgCreateProcessStateChange:
        if (NT_SUCCESS(ObOpenObjectByPointer(e->Process, 0, nullptr, PROCESS_ALL_ACCESS, PsProcessTypeObject, UserMode, &h)))
            put_ptr(info, 0, (ULONG_PTR)h);
        if (NT_SUCCESS(ObOpenObjectByPointer(e->Thread, 0, nullptr, THREAD_ALL_ACCESS, PsThreadTypeObject, UserMode, &h)))
            put_ptr(info, 8, (ULONG_PTR)h);
        if (e->File && NT_SUCCESS(ObOpenObjectByPointer(e->File, 0, nullptr, GENERIC_READ | SYNCHRONIZE,
                                                        IoFileObjectTypeObject, UserMode, &h)))
            put_ptr(info, 0x18, (ULONG_PTR)h);
        break;
    case DbgCreateThreadStateChange:
        if (NT_SUCCESS(ObOpenObjectByPointer(e->Thread, 0, nullptr, THREAD_ALL_ACCESS, PsThreadTypeObject, UserMode, &h)))
            put_ptr(info, 0, (ULONG_PTR)h);
        break;
    case DbgLoadDllStateChange:
        if (e->File && NT_SUCCESS(ObOpenObjectByPointer(e->File, 0, nullptr, GENERIC_READ | SYNCHRONIZE,
                                                        IoFileObjectTypeObject, UserMode, &h)))
            put_ptr(info, 0, (ULONG_PTR)h);
        break;
    }
}

NTSTATUS NTAPI NtWaitForDebugEvent(HANDLE handle, BOOLEAN alertable, PLARGE_INTEGER timeout, PVOID state)
{
    LARGE_INTEGER t;
    if (timeout && !NT_SUCCESS(KiCopyFromUser(&t, timeout, sizeof(t))))
        return STATUS_ACCESS_VIOLATION;
    DEBUG_OBJECT *debug;
    NTSTATUS status = ObReferenceHandleFor(handle, DEBUG_READ_EVENT, DbgkDebugObjectType, KeGetPreviousMode(), &debug);
    if (!NT_SUCCESS(status))
        return status;
    /* a relative timeout counts from the call, not from each wake. */
    if (timeout && t.QuadPart < 0) {
        LARGE_INTEGER now;
        KeQuerySystemTime(&now);
        t.QuadPart = now.QuadPart - t.QuadPart;
    }
    for (;;) {
        ExAcquireFastMutex(&debug->Lock);
        DEBUG_EVENT_ENTRY *found = nullptr;
        for (PLIST_ENTRY l = debug->Events.Flink; l != &debug->Events; l = l->Flink) {
            DEBUG_EVENT_ENTRY *e = CONTAINING_RECORD(l, DEBUG_EVENT_ENTRY, Link);
            if (!(e->Flags & EVENT_READ)) {
                found = e;
                break;
            }
        }
        if (found) {
            UCHAR out[WAIT_STATE_SIZE] = {};
            put_u32(out, 0, found->State);
            put_ptr(out, 8, (ULONG_PTR)found->Process->UniqueProcessId);
            put_ptr(out, 0x10, (ULONG_PTR)found->Thread->Cid.UniqueThread);
            memcpy(out + WAIT_STATE_INFO, found->Info, sizeof(found->Info));
            open_handles(found, out);
            found->Flags |= EVENT_READ;
            ExReleaseFastMutex(&debug->Lock);
            status = KiCopyToUser(state, out, sizeof(out));
            break;
        }
        if (debug->Deleting) {
            ExReleaseFastMutex(&debug->Lock);
            status = STATUS_DEBUGGER_INACTIVE;
            break;
        }
        KeClearEvent(&debug->EventsPresent);
        ExReleaseFastMutex(&debug->Lock);
        status = KeWaitForSingleObject(&debug->EventsPresent, Executive, KeGetPreviousMode(), alertable,
                                       timeout ? &t : nullptr);
        if (status != STATUS_SUCCESS)
            break;
    }
    ObDereferenceObject(debug);
    return status;
}

NTSTATUS NTAPI NtDebugContinue(HANDLE handle, PCLIENT_ID client, NTSTATUS continue_status)
{
    CLIENT_ID id;
    if (!NT_SUCCESS(KiCopyFromUser(&id, client, sizeof(id))))
        return STATUS_ACCESS_VIOLATION;
    if (continue_status != DBG_CONTINUE_ && continue_status != DBG_EXCEPTION_HANDLED_ &&
        continue_status != DBG_EXCEPTION_NOT_HANDLED_ && continue_status != DBG_REPLY_LATER_ &&
        continue_status != DBG_TERMINATE_THREAD_ && continue_status != DBG_TERMINATE_PROCESS_)
        return STATUS_INVALID_PARAMETER;
    DEBUG_OBJECT *debug;
    NTSTATUS status = ObReferenceHandleFor(handle, DEBUG_READ_EVENT, DbgkDebugObjectType, KeGetPreviousMode(), &debug);
    if (!NT_SUCCESS(status))
        return status;
    status = STATUS_INVALID_PARAMETER;
    ExAcquireFastMutex(&debug->Lock);
    for (PLIST_ENTRY l = debug->Events.Flink; l != &debug->Events; l = l->Flink) {
        DEBUG_EVENT_ENTRY *e = CONTAINING_RECORD(l, DEBUG_EVENT_ENTRY, Link);
        if (!(e->Flags & EVENT_READ) || e->Process->UniqueProcessId != id.UniqueProcess ||
            e->Thread->Cid.UniqueThread != id.UniqueThread)
            continue;
        RemoveEntryList(&e->Link);
        if (continue_status == DBG_REPLY_LATER_) {
            /* asked again later: the event goes back to the end of the queue unread. */
            e->Flags &= ~EVENT_READ;
            queue(debug, e);
        } else {
            complete(e, continue_status);
        }
        status = STATUS_SUCCESS;
        break;
    }
    ExReleaseFastMutex(&debug->Lock);
    ObDereferenceObject(debug);
    return status;
}
