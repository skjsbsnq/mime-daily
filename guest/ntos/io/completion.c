/*
 * i/o completion ports: a queue of completion packets that threads
 * remove, and the association of file objects with a port.
 */
#include "../ntos.h"

POBJECT_TYPE IoCompletionObjectType;
static POBJECT_TYPE UserApcReserveObjectType;
static POBJECT_TYPE IoCompletionReserveObjectType;

typedef struct IO_COMPLETION_PACKET {
    LIST_ENTRY Links;
    PVOID KeyContext;
    PVOID ApcContext;
    IO_STATUS_BLOCK IoStatus;
    struct WAIT_PACKET *Owner;
    /* a mini packet of a driver: kept by the driver and handed back to this callback once taken. */
    void(NTAPI *MiniCallback)(PVOID packet, PVOID context);
    PVOID MiniContext;
} IO_COMPLETION_PACKET;

typedef struct MEMORY_RESERVE_OBJECT {
    ULONG Type;
    volatile LONG InUse;
    IO_COMPLETION_PACKET Packet;
} MEMORY_RESERVE_OBJECT;

/* the semaphore counts the queued packets. the lock guards the list, a real one: packets come and go without the kernel lock. */
typedef struct IO_COMPLETION {
    KSEMAPHORE Packets;
    volatile LONG Lock;
    LIST_ENTRY Queue;
    LONG Count;
    PVOID Factory;
} IO_COMPLETION;

/* what NtSetInformationFile(FileCompletionInformation) attaches to a file object. */
typedef struct IO_COMPLETION_CONTEXT {
    IO_COMPLETION *Port;
    PVOID Key;
} IO_COMPLETION_CONTEXT;

typedef struct FILE_IO_COMPLETION_INFORMATION {
    PVOID KeyContext;
    PVOID ApcContext;
    IO_STATUS_BLOCK IoStatusBlock;
} FILE_IO_COMPLETION_INFORMATION, *PFILE_IO_COMPLETION_INFORMATION;

#define IO_COMPLETION_QUERY_STATE 0x0001
#define IO_COMPLETION_MODIFY_STATE 0x0002
#define IO_COMPLETION_ALL_ACCESS (STANDARD_RIGHTS_REQUIRED | SYNCHRONIZE | 0x3)

#define CP_LOOKASIDE_DEPTH 16

typedef struct {
    IO_COMPLETION_PACKET *Head;
    ULONG Count;
} CP_LOOKASIDE;

static CP_LOOKASIDE g_cp_lookaside[MAXIMUM_PROCESSORS] __attribute__((aligned(64)));

static void packet_release(IO_COMPLETION_PACKET *p)
{
    if (p->MiniCallback) {
        p->MiniCallback(p, p->MiniContext);
        return;
    }
    if (!MmVerifyPool) {
        ULONG64 state = KiDisableInterrupts();
        CP_LOOKASIDE *la = &g_cp_lookaside[KeGetCurrentPrcb()->Number];
        if (la->Count < CP_LOOKASIDE_DEPTH) {
            p->Links.Flink = (PLIST_ENTRY)la->Head;
            la->Head = p;
            la->Count++;
            KiRestoreInterrupts(state);
            return;
        }
        KiRestoreInterrupts(state);
    }
    ExFreePool(p);
}

static void packet_taken(IO_COMPLETION_PACKET *p);

/* Dequeue and port teardown detach under the port lock, then retire the
 * owner without holding it. A cancellation may still name this port until
 * packet_taken clears the back pointer. */
static IO_COMPLETION_PACKET *take_packet(IO_COMPLETION *port, BOOLEAN teardown)
{
    IO_COMPLETION_PACKET *p = nullptr;
    ULONG64 state = KiAcquireRawLock(&port->Lock);
    if (!IsListEmpty(&port->Queue)) {
        p = CONTAINING_RECORD(RemoveHeadList(&port->Queue), IO_COMPLETION_PACKET, Links);
        p->Links.Flink = nullptr;
        /* Normal consumers waited for their permit. The delete routine
         * has no waiter and must retire the permit itself. */
        if (teardown) {
            ULONG64 dispatch = KiAcquireDispatcherLock();
            if (port->Packets.Header.SignalState > 0)
                port->Packets.Header.SignalState--;
            KiReleaseDispatcherLock(dispatch);
        }
        __atomic_sub_fetch(&port->Count, 1, __ATOMIC_RELEASE);
    }
    KiReleaseRawLock(&port->Lock, state);
    if (p)
        packet_taken(p);
    return p;
}

static void completion_delete(PVOID object)
{
    IO_COMPLETION_PACKET *p;
    while ((p = take_packet(object, TRUE)))
        packet_release(p);
}

void IopInitializeCompletion(void)
{
    OBJECT_TYPE_INITIALIZER init = {};
    init.ValidAccessMask = IO_COMPLETION_ALL_ACCESS;
    init.DeleteProcedure = completion_delete;
    ObSetGenericMapping(&init, 0x20001, 0x20002, 0x120000, 0x1F0003);
    IoCompletionObjectType = ObCreateObjectType(L"IoCompletion", &init);

    OBJECT_TYPE_INITIALIZER res_init = {};
    res_init.ValidAccessMask = IO_COMPLETION_ALL_ACCESS;
    ObSetGenericMapping(&res_init, 0x20001, 0x20002, 0x120000, 0x1F0003);
    UserApcReserveObjectType = ObCreateObjectType(L"UserApcReserve", &res_init);
    IoCompletionReserveObjectType = ObCreateObjectType(L"IoCompletionReserve", &res_init);
}

/* The publication owns p on success. Dequeue can release it as soon as
 * the port lock is dropped, so callers save their trace context first. */
static BOOLEAN publish_packet(IO_COMPLETION *port, IO_COMPLETION_PACKET *p, PVOID *factory)
{
    ULONG64 state = KiAcquireRawLock(&port->Lock);
    if (port->Count >= port->Packets.Limit) {
        KiReleaseRawLock(&port->Lock, state);
        return FALSE;
    }
    InsertTailList(&port->Queue, &p->Links);
    __atomic_add_fetch(&port->Count, 1, __ATOMIC_RELEASE);
    if (KeReleaseSemaphore(&port->Packets, IO_NO_INCREMENT, 1, FALSE) < 0) {
        RemoveEntryList(&p->Links);
        p->Links.Flink = nullptr;
        __atomic_sub_fetch(&port->Count, 1, __ATOMIC_RELEASE);
        KiReleaseRawLock(&port->Lock, state);
        return FALSE;
    }
    *factory = port->Factory ? ExWorkerFactoryPacketQueued(port->Factory) : nullptr;
    KiReleaseRawLock(&port->Lock, state);
    return TRUE;
}

/* Schedule the referenced factory after releasing both owner and port. */
static void packet_published(IO_COMPLETION *port, PVOID context, PVOID factory)
{
    if (factory)
        ExWorkerFactoryCheck(factory);
    if (KiTimelineOn) {
        char text[24];
        mime_format(text, sizeof(text), "port%llx", (ULONG64)(ULONG_PTR)port & 0xFFFFFFFFFFFull);
        KiTimelineNote(3, text, (ULONG64)(ULONG_PTR)context);
    }
}

static NTSTATUS insert_packet(IO_COMPLETION *port, IO_COMPLETION_PACKET *p)
{
    PVOID context = p->ApcContext, factory;
    if (!publish_packet(port, p, &factory)) {
        packet_release(p);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    packet_published(port, context, factory);
    return STATUS_SUCCESS;
}

static IO_COMPLETION_PACKET *new_packet(PVOID key, PVOID apc_context, NTSTATUS status, ULONG_PTR information)
{
    IO_COMPLETION_PACKET *p = nullptr;
    if (!MmVerifyPool) {
        ULONG64 state = KiDisableInterrupts();
        CP_LOOKASIDE *la = &g_cp_lookaside[KeGetCurrentPrcb()->Number];
        if (la->Head) {
            p = la->Head;
            la->Head = (IO_COMPLETION_PACKET *)p->Links.Flink;
            la->Count--;
        }
        KiRestoreInterrupts(state);
    }
    if (!p) {
        p = ExAllocatePool2(POOL_FLAG_NON_PAGED | POOL_FLAG_UNINITIALIZED, sizeof(*p), KI_TAG('I', 'o', 'C', 'p'));
        if (!p)
            return nullptr;
    }
    p->Owner = nullptr;
    p->Links.Flink = nullptr;
    p->Links.Blink = nullptr;
    p->KeyContext = key;
    p->ApcContext = apc_context;
    /* removal copies the full union, including the upper half on x64. */
    p->IoStatus.Pointer = (PVOID)(ULONG_PTR)(ULONG)status;
    p->IoStatus.Information = information;
    p->MiniCallback = nullptr;
    p->MiniContext = nullptr;
    return p;
}

static NTSTATUS queue_packet(IO_COMPLETION *port, PVOID key, PVOID apc_context, NTSTATUS status, ULONG_PTR information)
{
    IO_COMPLETION_PACKET *p = new_packet(key, apc_context, status, information);
    if (!p)
        return STATUS_INSUFFICIENT_RESOURCES;
    return insert_packet(port, p);
}

NTSTATUS IopQueueCompletion(PVOID port, PVOID key, PVOID apc_context, NTSTATUS status, ULONG_PTR information)
{
    return queue_packet(port, key, apc_context, status, information);
}

/*
 * posts the packet of a completed user request when the file is bound to a port, unless it succeeded synchronously
 * and the file set FILE_SKIP_COMPLETION_PORT_ON_SUCCESS.
 */
void IopPostCompletion(PFILE_OBJECT file, PVOID apc_context, NTSTATUS status, ULONG_PTR information, BOOLEAN synchronous)
{
    IO_COMPLETION_CONTEXT *ctx = file->CompletionContext;
    if (synchronous && NT_SUCCESS(status) && (file->Flags & FO_SKIP_COMPLETION_PORT) &&
        !(file->Flags & FO_SYNCHRONOUS_IO))
        return;
    if (ctx && apc_context)
        queue_packet(ctx->Port, ctx->Key, apc_context, status, information);
}

/* the file's own event, which FILE_SKIP_SET_EVENT_ON_HANDLE leaves alone. */
void IopSignalFile(PFILE_OBJECT file)
{
    if (!(file->Flags & FO_SKIP_SET_EVENT))
        KeSetEvent(&file->Event, IO_NO_INCREMENT, FALSE);
}

/* like windows, a file object can be bound to a port only once. */
NTSTATUS IopSetCompletion(PFILE_OBJECT file, HANDLE port_handle, PVOID key)
{
    IO_COMPLETION *port;
    NTSTATUS status = ObReferenceHandleFor(port_handle, IO_COMPLETION_MODIFY_STATE, IoCompletionObjectType, KeGetPreviousMode(), &port);
    if (!NT_SUCCESS(status))
        return status;
    IO_COMPLETION_CONTEXT *ctx = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*ctx), KI_TAG('I', 'o', 'C', 'c'));
    if (!ctx) {
        ObDereferenceObject(port);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    ctx->Port = port;
    ctx->Key = key;
    if (__atomic_compare_exchange_n(&file->CompletionContext, &(PVOID){nullptr}, ctx, FALSE, __ATOMIC_ACQ_REL,
                                    __ATOMIC_ACQUIRE))
        return STATUS_SUCCESS;
    ExFreePool(ctx);
    ObDereferenceObject(port);
    return STATUS_INVALID_PARAMETER;
}

void IopReleaseCompletion(PFILE_OBJECT file)
{
    IO_COMPLETION_CONTEXT *ctx = file->CompletionContext;
    if (!ctx)
        return;
    file->CompletionContext = nullptr;
    ObDereferenceObject(ctx->Port);
    ExFreePool(ctx);
}

NTSTATUS NTAPI NtCreateIoCompletion(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, ULONG concurrency)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING name;
    NTSTATUS status = ObCaptureObjectAttributes(attributes, &oa, &name);
    if (!NT_SUCCESS(status))
        return status;
    IO_COMPLETION *port;
    status = ObCreateObject(IoCompletionObjectType, attributes ? &oa : nullptr, KeGetPreviousMode(), sizeof(*port),
                            (PVOID *)&port);
    if (NT_SUCCESS(status)) {
        memset(port, 0, sizeof(*port));
        KeInitializeSemaphore(&port->Packets, 0, 0x7FFFFFFF);
        InitializeListHead(&port->Queue);
        HANDLE h;
        status = ObInsertObjectNamed(port, attributes ? &oa : nullptr, access ? access : IO_COMPLETION_ALL_ACCESS,
                                     KeGetPreviousMode(), &h);
        if (NT_SUCCESS(status))
            status = ObStoreHandle(handle, h);
    }
    KiFreeCapturedString(&name);
    return status;
}

NTSTATUS NTAPI NtOpenIoCompletion(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING name;
    NTSTATUS status = ObCaptureObjectAttributes(attributes, &oa, &name);
    if (!NT_SUCCESS(status))
        return status;
    HANDLE h;
    status = ObOpenObjectByName(&oa, IoCompletionObjectType, KeGetPreviousMode(), nullptr, access, nullptr, &h);
    if (NT_SUCCESS(status))
        status = ObStoreHandle(handle, h);
    KiFreeCapturedString(&name);
    return status;
}

NTSTATUS NTAPI NtSetIoCompletion(HANDLE handle, PVOID key, PVOID apc_context, NTSTATUS io_status, ULONG_PTR information)
{
    IO_COMPLETION *port;
    NTSTATUS status = ObReferenceHandleFor(handle, IO_COMPLETION_MODIFY_STATE, IoCompletionObjectType, KeGetPreviousMode(), &port);
    if (!NT_SUCCESS(status))
        return status;
    status = queue_packet(port, key, apc_context, io_status, information);
    ObDereferenceObject(port);
    return status;
}

static void NTAPI reserve_packet_free(PVOID packet, PVOID context)
{
    (void)packet;
    MEMORY_RESERVE_OBJECT *res = context;
    __atomic_store_n(&res->InUse, 0, __ATOMIC_RELEASE);
    ObDereferenceObject(res);
}

NTSTATUS NTAPI NtAllocateReserveObject(PHANDLE handle, POBJECT_ATTRIBUTES attributes, ULONG type)
{
    if (!handle || type > 1)
        return STATUS_INVALID_PARAMETER;
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING name;
    NTSTATUS status = ObCaptureObjectAttributes(attributes, &oa, &name);
    if (!NT_SUCCESS(status))
        return status;
    POBJECT_TYPE obj_type = type == 0 ? UserApcReserveObjectType : IoCompletionReserveObjectType;
    MEMORY_RESERVE_OBJECT *res;
    status = ObCreateObject(obj_type, attributes ? &oa : nullptr, KeGetPreviousMode(), sizeof(*res), (PVOID *)&res);
    if (NT_SUCCESS(status)) {
        memset(res, 0, sizeof(*res));
        res->Type = type;
        HANDLE h;
        status = ObInsertObjectNamed(res, attributes ? &oa : nullptr, IO_COMPLETION_ALL_ACCESS, KeGetPreviousMode(), &h);
        if (NT_SUCCESS(status))
            status = ObStoreHandle(handle, h);
    }
    KiFreeCapturedString(&name);
    return status;
}

NTSTATUS NTAPI NtSetIoCompletionEx(HANDLE handle, HANDLE reserve, PVOID key, PVOID apc_context, NTSTATUS io_status,
                                   ULONG_PTR information)
{
    KPROCESSOR_MODE mode = KeGetPreviousMode();
    IO_COMPLETION *port;
    NTSTATUS status = ObReferenceHandleFor(handle, IO_COMPLETION_MODIFY_STATE, IoCompletionObjectType, mode, &port);
    if (!NT_SUCCESS(status))
        return status;
    if (reserve) {
        MEMORY_RESERVE_OBJECT *res;
        status = ObReferenceHandle(reserve, IoCompletionReserveObjectType, mode, (PVOID *)&res, nullptr);
        if (!NT_SUCCESS(status)) {
            ObDereferenceObject(port);
            return status;
        }
        if (__atomic_exchange_n(&res->InUse, 1, __ATOMIC_ACQ_REL) == 0) {
            IO_COMPLETION_PACKET *p = &res->Packet;
            memset(p, 0, sizeof(*p));
            p->KeyContext = key;
            p->ApcContext = apc_context;
            p->IoStatus.Status = io_status;
            p->IoStatus.Information = information;
            p->MiniCallback = reserve_packet_free;
            p->MiniContext = res;
            status = insert_packet(port, p);
            ObDereferenceObject(port);
            return status;
        }
        ObDereferenceObject(res);
    }
    status = queue_packet(port, key, apc_context, io_status, information);
    ObDereferenceObject(port);
    return status;
}

/* the oldest packet of a port, whose semaphore the caller has waited for. */
BOOLEAN IopRemoveCompletionPacket(PVOID object, ULONG64 values[4])
{
    IO_COMPLETION_PACKET *p = take_packet(object, FALSE);
    if (!p)
        return FALSE;
    values[0] = (ULONG64)(ULONG_PTR)p->KeyContext;
    values[1] = (ULONG64)(ULONG_PTR)p->ApcContext;
    values[2] = (ULONG64)(ULONG_PTR)p->IoStatus.Pointer;
    values[3] = p->IoStatus.Information;
    packet_release(p);
    return TRUE;
}

/* waits in the caller's mode for up to count packets, into a kernel buffer. */
static NTSTATUS remove_from(IO_COMPLETION *port, FILE_IO_COMPLETION_INFORMATION *out, ULONG count,
                            PULONG removed, PLARGE_INTEGER timeout, BOOLEAN alertable)
{
    KPROCESSOR_MODE mode = KeGetPreviousMode();
    NTSTATUS status;
    *removed = 0;
    ULONG n = 0;
    LARGE_INTEGER absolute;
    timeout = KiWaitDeadline(timeout, &absolute);
    status = KeWaitForSingleObject(&port->Packets, UserRequest, mode, alertable, timeout);
    while (status == STATUS_SUCCESS) {
        ULONG64 values[4];
        if (!IopRemoveCompletionPacket(port, values)) {
            if (n)
                break;
            /* A canceled packet can leave a waiter with no item to return. */
            status = KeWaitForSingleObject(&port->Packets, UserRequest, mode, alertable, timeout);
            continue;
        }
        out[n].KeyContext = (PVOID)(ULONG_PTR)values[0];
        out[n].ApcContext = (PVOID)(ULONG_PTR)values[1];
        out[n].IoStatusBlock.Pointer = (PVOID)(ULONG_PTR)values[2];
        out[n].IoStatusBlock.Information = values[3];
        if (++n == count)
            break;
        /* after the first packet, take only the ones already queued. */
        LARGE_INTEGER zero = {};
        if (KeWaitForSingleObject(&port->Packets, UserRequest, mode, FALSE, &zero) != STATUS_SUCCESS)
            break;
    }
    *removed = n;
    return n ? STATUS_SUCCESS : status;
}

static NTSTATUS remove_packets(HANDLE handle, FILE_IO_COMPLETION_INFORMATION *out, ULONG count, PULONG removed,
                               PLARGE_INTEGER timeout, BOOLEAN alertable)
{
    IO_COMPLETION *port;
    *removed = 0;
    NTSTATUS status = ObReferenceHandleFor(handle, IO_COMPLETION_MODIFY_STATE, IoCompletionObjectType,
                                           KeGetPreviousMode(), &port);
    if (!NT_SUCCESS(status)) return status;
    status = remove_from(port, out, count, removed, timeout, alertable);
    ObDereferenceObject(port);
    return status;
}
NTSTATUS IopRemoveCompletionPackets(PVOID port, PVOID out, ULONG count, PULONG removed, PLARGE_INTEGER timeout)
{
    return remove_from(port, out, count, removed, timeout, FALSE);
}
LONG IopCompletionDepth(PVOID object)
{
    IO_COMPLETION *port = object;
    return __atomic_load_n(&port->Count, __ATOMIC_ACQUIRE);
}
void IopBindCompletionFactory(PVOID object, PVOID factory, BOOLEAN bind)
{
    IO_COMPLETION *port = object;
    ULONG64 state = KiAcquireRawLock(&port->Lock);
    if (bind) port->Factory = factory;
    else if (port->Factory == factory) port->Factory = nullptr;
    KiReleaseRawLock(&port->Lock, state);
}

static NTSTATUS capture_timeout(PLARGE_INTEGER user, PLARGE_INTEGER storage, PLARGE_INTEGER *out)
{
    *out = nullptr;
    if (!user)
        return STATUS_SUCCESS;
    NTSTATUS status = KiCopyFromUser(storage, user, sizeof(*storage));
    if (NT_SUCCESS(status))
        *out = storage;
    return status;
}

/* like ProbeForWrite: what is there is read and written back, so a bad pointer fails the call before it takes a packet. */
static NTSTATUS probe_output(PVOID address, SIZE_T length)
{
    UCHAR value[sizeof(IO_STATUS_BLOCK)];
    if (KeGetPreviousMode() != UserMode)
        return STATUS_SUCCESS;
    NTSTATUS status = KiCopyFromUser(value, address, length);
    return NT_SUCCESS(status) ? KiCopyToUser(address, value, length) : status;
}

NTSTATUS NTAPI NtRemoveIoCompletion(HANDLE handle, PVOID *key, PVOID *apc_context, PIO_STATUS_BLOCK iosb,
                                    PLARGE_INTEGER timeout)
{
    LARGE_INTEGER t, *pt;
    NTSTATUS status = probe_output(apc_context, sizeof(PVOID));
    if (NT_SUCCESS(status))
        status = probe_output(key, sizeof(PVOID));
    if (NT_SUCCESS(status))
        status = probe_output(iosb, sizeof(IO_STATUS_BLOCK));
    if (NT_SUCCESS(status))
        status = capture_timeout(timeout, &t, &pt);
    if (!NT_SUCCESS(status))
        return status;
    FILE_IO_COMPLETION_INFORMATION info;
    ULONG n;
    status = remove_packets(handle, &info, 1, &n, pt, FALSE);
    if (!n)
        return status;
    if (!NT_SUCCESS(KiCopyToUser(key, &info.KeyContext, sizeof(PVOID))) ||
        !NT_SUCCESS(KiCopyToUser(apc_context, &info.ApcContext, sizeof(PVOID))) ||
        !NT_SUCCESS(KiCopyToUser(iosb, &info.IoStatusBlock, sizeof(IO_STATUS_BLOCK))))
        return STATUS_ACCESS_VIOLATION;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI NtRemoveIoCompletionEx(HANDLE handle, PVOID info, ULONG count,
                                      PULONG removed, PLARGE_INTEGER timeout, BOOLEAN alertable)
{
    if (!count)
        return STATUS_INVALID_PARAMETER;
    if (count > 256)
        count = 256;
    LARGE_INTEGER t, *pt;
    NTSTATUS status = capture_timeout(timeout, &t, &pt);
    if (!NT_SUCCESS(status))
        return status;
    FILE_IO_COMPLETION_INFORMATION stack_buf[16];
    FILE_IO_COMPLETION_INFORMATION *buf =
        count <= RTL_NUMBER_OF(stack_buf)
            ? stack_buf
            : ExAllocatePool2(POOL_FLAG_NON_PAGED, count * sizeof(*buf), KI_TAG('I', 'o', 'C', 'r'));
    if (!buf)
        return STATUS_INSUFFICIENT_RESOURCES;
    ULONG n = 0;
    status = remove_packets(handle, buf, count, &n, pt, alertable);
    if (n && !NT_SUCCESS(KiCopyToUser(info, buf, n * sizeof(*buf))))
        status = STATUS_ACCESS_VIOLATION;
    if (buf != stack_buf)
        ExFreePool(buf);
    if (removed && !NT_SUCCESS(KiCopyToUser(removed, &n, sizeof(n))))
        status = STATUS_ACCESS_VIOLATION;
    return status;
}

typedef struct IO_COMPLETION_BASIC_INFORMATION {
    LONG Depth;
} IO_COMPLETION_BASIC_INFORMATION;

NTSTATUS NTAPI NtQueryIoCompletion(HANDLE handle, ULONG klass, PVOID info, ULONG length, PULONG returned)
{
    if (klass != 0)
        return STATUS_INVALID_INFO_CLASS;
    if (length < sizeof(IO_COMPLETION_BASIC_INFORMATION))
        return STATUS_INFO_LENGTH_MISMATCH;
    IO_COMPLETION *port;
    NTSTATUS status = ObReferenceHandleFor(handle, IO_COMPLETION_QUERY_STATE, IoCompletionObjectType, KeGetPreviousMode(), &port);
    if (!NT_SUCCESS(status))
        return status;
    IO_COMPLETION_BASIC_INFORMATION basic = {IopCompletionDepth(port)};
    ObDereferenceObject(port);
    status = KiCopyToUser(info, &basic, sizeof(basic));
    ULONG n = sizeof(basic);
    if (NT_SUCCESS(status) && returned)
        status = KiCopyToUser(returned, &n, sizeof(n));
    return status;
}

/* ------------------------------------------------------------ completion apcs */

static void NTAPI apc_free(PKAPC apc, PKNORMAL_ROUTINE *normal, PVOID *context, PVOID *arg1, PVOID *arg2)
{
    ExFreePool(apc);
}

/* a low bit on the apc routine marks a 32-bit status block: the mark moves to the iosb. */
void IopTakeIosb32(PVOID *apc_routine, PIO_STATUS_BLOCK *iosb)
{
    if (!((ULONG_PTR)*apc_routine & 1))
        return;
    *apc_routine = (PVOID)((ULONG_PTR)*apc_routine & ~(ULONG_PTR)1);
    if (*iosb)
        *iosb = (PIO_STATUS_BLOCK)((ULONG_PTR)*iosb | 1);
}

/* the status block bytes and their address, in the 32-bit layout when the iosb is marked. */
ULONG IopIosbImage(PIO_STATUS_BLOCK iosb, NTSTATUS status, ULONG_PTR information, PVOID *address, ULONG64 image[2])
{
    *address = (PVOID)((ULONG_PTR)iosb & ~(ULONG_PTR)1);
    if ((ULONG_PTR)iosb & 1) {
        image[0] = (ULONG)status | (ULONG64)(ULONG)information << 32;
        return 8;
    }
    IO_STATUS_BLOCK io = {.Status = status, .Information = information};
    memcpy(image, &io, sizeof(io));
    return sizeof(io);
}

void IopQueueCompletionApc(PETHREAD thread, PVOID routine, PVOID context, PIO_STATUS_BLOCK iosb)
{
    if (!routine)
        return;
    iosb = (PIO_STATUS_BLOCK)((ULONG_PTR)iosb & ~(ULONG_PTR)1);
    PKAPC apc = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(KAPC), KI_TAG('I', 'o', 'A', 'p'));
    if (!apc)
        return;
    KeInitializeApc(apc, &thread->Tcb, OriginalApcEnvironment, apc_free, nullptr, (PKNORMAL_ROUTINE)routine, UserMode,
                    context);
    if (!KeInsertQueueApc(apc, iosb, nullptr, IO_NO_INCREMENT))
        ExFreePool(apc);
}

/* ------------------------------------------------------------ wait completion packets */

/*
 * a packet ties the wait on an object to a port: once the object is signalled, a completion is queued to the port.
 * a system thread does the wait, and a packet has at most one wait pending.
 */
typedef struct WAIT_PACKET WAIT_PACKET;

typedef struct PACKET_WAIT {
    WAIT_PACKET *Packet;
    IO_COMPLETION *Port;
    PVOID Target;
    PDISPATCHER_HEADER TargetWait;
    IO_COMPLETION_PACKET *Completion;
    KEVENT Cancel;
} PACKET_WAIT;

struct WAIT_PACKET {
    volatile LONG Lock; /* Fast dequeue runs outside the kernel lock. */
    PACKET_WAIT *Active;
    IO_COMPLETION_PACKET *Queued;
    IO_COMPLETION *QueuedPort;
};

static POBJECT_TYPE WaitPacketObjectType;

/* Only the queued entry references the owner. Keeping a port reference
 * here would prevent the last port close from draining the queue. */
static void packet_taken(IO_COMPLETION_PACKET *p)
{
    WAIT_PACKET *owner = p->Owner;
    if (!owner)
        return;
    ULONG64 state = KiAcquireRawLock(&owner->Lock);
    owner->Queued = nullptr;
    owner->QueuedPort = nullptr;
    KiReleaseRawLock(&owner->Lock, state);
#ifdef __x86_64__
    if (KiCurrentThread()->FastService) {
        if (ObDereferenceObjectFast(owner))
            return;
        KiLeaveFastService(KiCurrentThread());
    }
#endif
    ObDereferenceObject(owner);
}

/* Lock order is owner, port, dispatcher. A waiter has already consumed
 * a permit for each entry at the front of the queue above SignalState.
 * Cancellation cannot withdraw a reserved entry or steal its permit. */
static BOOLEAN withdraw_packet(IO_COMPLETION *port, IO_COMPLETION_PACKET *p)
{
    BOOLEAN removed = FALSE;
    ULONG64 state = KiAcquireRawLock(&port->Lock);
    if (p->Links.Flink) {
        ULONG64 dispatch = KiAcquireDispatcherLock();
        LONG available = port->Packets.Header.SignalState;
        LONG reserved = available > 0 && available <= port->Count ? port->Count - available : -1;
        PLIST_ENTRY e = port->Queue.Flink;
        while (reserved > 0 && e != &port->Queue && e != &p->Links) {
            e = e->Flink;
            reserved--;
        }
        if (reserved == 0 && e != &port->Queue) {
            RemoveEntryList(&p->Links);
            p->Links.Flink = nullptr;
            __atomic_sub_fetch(&port->Count, 1, __ATOMIC_RELEASE);
            port->Packets.Header.SignalState--;
            removed = TRUE;
        }
        KiReleaseDispatcherLock(dispatch);
    }
    KiReleaseRawLock(&port->Lock, state);
    return removed;
}

static NTSTATUS cancel_wait(WAIT_PACKET *packet, BOOLEAN remove_signaled)
{
    IO_COMPLETION_PACKET *removed = nullptr;
    NTSTATUS status = STATUS_CANCELLED;
    ULONG64 state = KiAcquireRawLock(&packet->Lock);
    PACKET_WAIT *wait = packet->Active;
    if (wait) {
        packet->Active = nullptr;
        KeSetEvent(&wait->Cancel, IO_NO_INCREMENT, FALSE);
        status = STATUS_SUCCESS;
    } else if (packet->Queued) {
        status = STATUS_PENDING;
        if (remove_signaled && withdraw_packet(packet->QueuedPort, packet->Queued)) {
            removed = packet->Queued;
            packet->Queued = nullptr;
            packet->QueuedPort = nullptr;
            status = STATUS_SUCCESS;
        }
    }
    KiReleaseRawLock(&packet->Lock, state);
    if (removed) {
        packet_release(removed);
        ObDereferenceObject(packet);
    }
    return status;
}

static void packet_close(PEPROCESS process, PVOID object, ULONG handle_count)
{
    if (handle_count <= 1)
        cancel_wait(object, FALSE);
}

/* The association owns the preallocated entry until publication.
 * A canceled wait may finish after a new association is already active. */
static NTSTATUS finish_wait(PACKET_WAIT *wait, BOOLEAN signaled)
{
    WAIT_PACKET *packet = wait->Packet;
    IO_COMPLETION_PACKET *p = wait->Completion;
    PVOID context = p->ApcContext, factory = nullptr;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG64 state = KiAcquireRawLock(&packet->Lock);
    if (packet->Active == wait) {
        packet->Active = nullptr;
        if (signaled) {
            packet->Queued = p;
            packet->QueuedPort = wait->Port;
            p->Owner = packet;
            /* Transfer the association's owner reference to the queue. */
            if (publish_packet(wait->Port, p, &factory)) {
                p = nullptr;
            } else {
                packet->Queued = nullptr;
                packet->QueuedPort = nullptr;
                p->Owner = nullptr;
                status = STATUS_INSUFFICIENT_RESOURCES;
            }
        }
    }
    KiReleaseRawLock(&packet->Lock, state);
    if (p) {
        packet_release(p);
        ObDereferenceObject(packet);
    } else {
        packet_published(wait->Port, context, factory);
    }
    ObDereferenceObject(wait->Target);
    ObDereferenceObject(wait->Port);
    ExFreePool(wait);
    return status;
}

static void NTAPI packet_thread(PVOID context)
{
    PACKET_WAIT *wait = context;
    PVOID objects[2] = {&wait->Cancel, wait->TargetWait};
    KWAIT_BLOCK blocks[2];
    NTSTATUS status = KiWaitObjects(2, objects, WaitAny, Executive, KernelMode, FALSE, nullptr, blocks);
    finish_wait(wait, status == STATUS_WAIT_0 + 1 || status == STATUS_ABANDONED + 1);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

NTSTATUS NTAPI NtCreateWaitCompletionPacket(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING name;
    NTSTATUS status = ObCaptureObjectAttributes(attributes, &oa, &name);
    if (!NT_SUCCESS(status))
        return status;
    WAIT_PACKET *packet;
    status = ObCreateObject(WaitPacketObjectType, attributes ? &oa : nullptr, KeGetPreviousMode(), sizeof(*packet),
                            (PVOID *)&packet);
    if (NT_SUCCESS(status)) {
        memset(packet, 0, sizeof(*packet));
        HANDLE h;
        status = ObInsertObjectNamed(packet, attributes ? &oa : nullptr, access ? access : IO_COMPLETION_ALL_ACCESS,
                                     KeGetPreviousMode(), &h);
        if (NT_SUCCESS(status))
            status = ObStoreHandle(handle, h);
    }
    KiFreeCapturedString(&name);
    return status;
}

NTSTATUS NTAPI NtAssociateWaitCompletionPacket(HANDLE packet_handle, HANDLE port_handle, HANDLE target_handle, PVOID key,
                                               PVOID apc_context, NTSTATUS io_status, ULONG_PTR information,
                                               PBOOLEAN already_signaled)
{
    KPROCESSOR_MODE mode = KeGetPreviousMode();
    WAIT_PACKET *packet;
    IO_COMPLETION *port;
    PVOID target;
    NTSTATUS status = ObReferenceHandle(packet_handle, WaitPacketObjectType, mode, (PVOID *)&packet, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    status = ObReferenceHandleFor(port_handle, IO_COMPLETION_MODIFY_STATE, IoCompletionObjectType, mode, &port);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(packet);
        return status;
    }
    status = ObReferenceHandleFor(target_handle, SYNCHRONIZE, nullptr, mode, &target);
    PDISPATCHER_HEADER target_wait = NT_SUCCESS(status) ? ObGetWaitObject(target) : nullptr;
    if (NT_SUCCESS(status) && !target_wait) {
        ObDereferenceObject(target);
        status = STATUS_OBJECT_TYPE_MISMATCH;
    }
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(port);
        ObDereferenceObject(packet);
        return status;
    }
    if (already_signaled) {
        BOOLEAN no = FALSE;
        status = KiCopyToUser(already_signaled, &no, sizeof(no));
        if (!NT_SUCCESS(status))
            goto fail;
    }
    /* Reserve the association before consuming a signal. Both immediate
     * delivery and the worker use the same ownership transition. */
    PACKET_WAIT *wait = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*wait), KI_TAG('W', 'p', 'W', 't'));
    if (!wait) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto fail;
    }
    wait->Completion = new_packet(key, apc_context, io_status, information);
    if (!wait->Completion) {
        ExFreePool(wait);
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto fail;
    }
    wait->Packet = packet;
    wait->Port = port;
    wait->Target = target;
    wait->TargetWait = target_wait;
    KeInitializeEvent(&wait->Cancel, NotificationEvent, FALSE);
    ULONG64 state = KiAcquireRawLock(&packet->Lock);
    if (packet->Active || packet->Queued) {
        KiReleaseRawLock(&packet->Lock, state);
        packet_release(wait->Completion);
        ExFreePool(wait);
        status = STATUS_INVALID_PARAMETER_1;
        goto fail;
    }
    packet->Active = wait;
    KiReleaseRawLock(&packet->Lock, state);

    LARGE_INTEGER zero = {};
    PVOID now[2] = {&wait->Cancel, target_wait};
    KWAIT_BLOCK blocks[2];
    status = KiWaitObjects(2, now, WaitAny, Executive, KernelMode, FALSE, &zero, blocks);
    if (status == STATUS_WAIT_0 + 1 || status == STATUS_ABANDONED + 1) {
        if (already_signaled) {
            BOOLEAN yes = TRUE;
            status = KiCopyToUser(already_signaled, &yes, sizeof(yes));
        } else {
            status = STATUS_SUCCESS;
        }
        NTSTATUS posted = finish_wait(wait, NT_SUCCESS(status));
        return NT_SUCCESS(status) ? posted : status;
    }
    if (status == STATUS_TIMEOUT) {
        status = PsCreateSystemThread(nullptr, 0, nullptr, nullptr, nullptr, packet_thread, wait);
        if (NT_SUCCESS(status))
            return STATUS_SUCCESS;
    }
    finish_wait(wait, FALSE);
    return status;

fail:
    ObDereferenceObject(target);
    ObDereferenceObject(port);
    ObDereferenceObject(packet);
    return status;
}

/* A queued or already reserved completion remains pending until taken. */
NTSTATUS NTAPI NtCancelWaitCompletionPacket(HANDLE packet_handle, BOOLEAN remove_signaled)
{
    WAIT_PACKET *packet;
    NTSTATUS status = ObReferenceHandle(packet_handle, WaitPacketObjectType, KeGetPreviousMode(), (PVOID *)&packet, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    status = cancel_wait(packet, remove_signaled);
    ObDereferenceObject(packet);
    return status;
}

void IopInitializeWaitPackets(void)
{
    OBJECT_TYPE_INITIALIZER init = {};
    init.ValidAccessMask = IO_COMPLETION_ALL_ACCESS;
    init.CloseProcedure = packet_close;
    ObSetGenericMapping(&init, 0x20001, 0x20002, 0x120000, 0x1F0003);
    WaitPacketObjectType = ObCreateObjectType(L"WaitCompletionPacket", &init);
}
