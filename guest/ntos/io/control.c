#include "../ntos.h"

/* The dispatch call, pending completion, and cancellation callback can all own a
   control at once. Only after the last callback returns may we unpin or copy out. */
typedef struct {
    WORK_QUEUE_ITEM Work;
    LIST_ENTRY Links;
    LONG References;
    BOOLEAN Returned, Completed, Cancelled, Cancelling, Finishing, Pending, Synchronous;
    ULONG Method;
    SIZE_T Charge;
    IO_USER_REQUEST *User;
    PDEVICE_OBJECT Device;
    IOP_STACK_REFERENCE *Stack;
    PIRP Irp;
    PMDL Mdl;
    PVOID System;
    PFILE_OBJECT File;
    PETHREAD Thread;
    PEPROCESS Process;
    PVOID Iosb;
    NTSTATUS Status;
    KEVENT Done;
} CONTROL;

static LIST_ENTRY g_controls = {&g_controls, &g_controls};
static KSPIN_LOCK g_lock;
static SIZE_T g_bytes;
static ULONG g_count;

static void put(CONTROL *c)
{
    if (!__atomic_sub_fetch(&c->References, 1, __ATOMIC_ACQ_REL))
        ExFreePool(c);
}

static void free_buffers(CONTROL *c)
{
    if (c->Mdl) {
        if (c->Mdl->MdlFlags & MDL_PAGES_LOCKED)
            MmUnlockPages(c->Mdl);
        IoFreeMdl(c->Mdl);
    }
    if (c->System)
        ExFreePool(c->System);
    if (c->Irp)
        IoFreeIrp(c->Irp);
    IopDropDeviceStack(c->Stack);
    ObDereferenceObject(c->Device);
}

/* User copies, APCs, and resource release run on the issuer or a passive worker. */
static void NTAPI finish(PVOID context)
{
    CONTROL *c = context;
    IO_USER_REQUEST *user = c->User;
    NTSTATUS status = c->Irp->IoStatus.Status;
    ULONG_PTR bytes = c->Irp->IoStatus.Information;
    if (bytes > user->Length)
        bytes = user->Length;
    if (!NT_ERROR(status) && c->Method == METHOD_BUFFERED && bytes) {
        NTSTATUS copied = IopCopyToRequester(user, user->Buffer, c->System, bytes);
        if (!NT_SUCCESS(copied)) {
            bytes = 0;
            status = copied;
        }
    }
    free_buffers(c);
    user->Immediate = !c->Pending;
    IopCompleteUserRequest(user, status, bytes);
    c->Status = status;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
    RemoveEntryList(&c->Links);
    g_count--;
    g_bytes -= c->Charge;
    KeReleaseSpinLock(&g_lock, irql);
    KeSetEvent(&c->Done, IO_NO_INCREMENT, FALSE);
    put(c);
}

/* Called under g_lock. Transfer the list reference to exactly one finisher. */
static BOOLEAN claim(CONTROL *c)
{
    if (!c->Returned || !c->Completed || c->Cancelling || c->Finishing)
        return FALSE;
    c->Finishing = TRUE;
    return TRUE;
}

static NTSTATUS NTAPI completed(PDEVICE_OBJECT device, PIRP irp, PVOID context)
{
    CONTROL *c = context;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
    c->Completed = TRUE;
    BOOLEAN ready = claim(c);
    KeReleaseSpinLock(&g_lock, irql);
    if (ready)
        ExQueueWorkItem(&c->Work, 1);
    return (NTSTATUS)0xc0000016L; /* STATUS_MORE_PROCESSING_REQUIRED */
}

static BOOLEAN user_range(PVOID p, ULONG length)
{
    ULONG_PTR at = (ULONG_PTR)p;
    return !length || (at && at < MmUserProbeAddress && length <= MmUserProbeAddress - at);
}

NTSTATUS IopSubmitUserControl(PFILE_OBJECT file, UCHAR major, HANDLE event, PVOID apc, PVOID context,
                              PIO_STATUS_BLOCK iosb, ULONG code, PVOID input, ULONG in_len, PVOID output, ULONG out_len)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !user_range(input, in_len) || !user_range(output, out_len))
        return STATUS_ACCESS_VIOLATION;
    ULONG method = code & 3;
    SIZE_T charge = method == METHOD_BUFFERED ? (in_len > out_len ? in_len : out_len) :
                    method == METHOD_NEITHER ? 0 : (SIZE_T)in_len + out_len;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
    if (g_count >= 1024 || charge > (64u << 20) - g_bytes) {
        KeReleaseSpinLock(&g_lock, irql);
        return STATUS_QUOTA_EXCEEDED;
    }
    g_bytes += charge;
    g_count++;
    KeReleaseSpinLock(&g_lock, irql);
    NTSTATUS status = STATUS_INSUFFICIENT_RESOURCES;
    CONTROL *c = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*c), KI_TAG('I','o','U','c'));
    if (!c)
        goto fail;
    c->Device = IoGetAttachedDeviceReference(file->DeviceObject);
    if (c->Device->StackSize <= 0 || c->Device->StackSize >= 126)
        goto fail;
    status = IopHoldDeviceStack(file->DeviceObject, c->Device, &c->Stack);
    if (!NT_SUCCESS(status))
        goto fail;
    status = STATUS_INSUFFICIENT_RESOURCES;
    c->Irp = IopAllocateRequestIrp(c->Device->StackSize + 1);
    if (!c->Irp)
        goto fail;
    ULONG pool = method == METHOD_BUFFERED ? (ULONG)charge : method == METHOD_NEITHER ? 0 : in_len;
    if (pool) {
        c->System = ExAllocatePool2(POOL_FLAG_NON_PAGED, pool, KI_TAG('I','o','U','b'));
        if (!c->System)
            goto fail;
        if (in_len) {
            status = KiCopyFromUser(c->System, input, in_len);
            if (!NT_SUCCESS(status))
                goto fail;
        }
    }
    if ((method == METHOD_IN_DIRECT || method == METHOD_OUT_DIRECT) && out_len) {
        c->Mdl = IoAllocateMdl(output, out_len, FALSE, FALSE, nullptr);
        if (!c->Mdl) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            goto fail;
        }
        status = MiProbeAndLockMdl(c->Mdl, UserMode, method == METHOD_IN_DIRECT ? IoReadAccess : IoWriteAccess);
        if (!NT_SUCCESS(status))
            goto fail;
    }
    IO_USER_REQUEST *user = IopNewUserRequest(file, event, apc, context, iosb, output, out_len, &status);
    if (!user)
        goto fail;
    BOOLEAN wait = user->Waiter;
    user->Waiter = FALSE; /* the issuer holds the separate CONTROL event */
    c->References = 2; /* issuer and list */
    c->Charge = charge;
    c->User = user;
    c->File = file;
    c->Thread = user->Thread;
    c->Process = user->Process;
    c->Iosb = iosb;
    c->Method = method;
    c->Synchronous = wait;
    c->Work.Routine = finish;
    c->Work.Parameter = c;
    KeInitializeEvent(&c->Done, NotificationEvent, FALSE);
    PIRP irp = c->Irp;
    irp->RequestorMode = UserMode;
    irp->Flags = (wait ? IRP_SYNCHRONOUS_API : 0) | (pool ? IRP_BUFFERED_IO : 0) |
                 (method == METHOD_BUFFERED && out_len ? IRP_INPUT_OPERATION : 0);
    irp->AssociatedIrp.SystemBuffer = c->System;
    irp->MdlAddress = c->Mdl;
    irp->UserBuffer = method == METHOD_BUFFERED || method == METHOD_NEITHER ? output : nullptr;
    irp->Tail.Overlay.OriginalFileObject = file;
    irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
    IopSetFinalCompletion(IoGetNextIrpStackLocation(irp), completed, c);
    irp->CurrentLocation--;
    irp->Tail.Overlay.CurrentStackLocation--;
    PIO_STACK_LOCATION stack = IoGetNextIrpStackLocation(irp);
    stack->MajorFunction = major;
    stack->FileObject = file;
    stack->Parameters.DeviceIoControl.IoControlCode = code;
    stack->Parameters.DeviceIoControl.InputBufferLength = in_len;
    stack->Parameters.DeviceIoControl.OutputBufferLength = out_len;
    if (method == METHOD_NEITHER)
        stack->Parameters.DeviceIoControl.Type3InputBuffer = input;
    irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
    InsertTailList(&g_controls, &c->Links);
    KeReleaseSpinLock(&g_lock, irql);
    status = IofCallDriver(c->Device, irp);
    irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
    c->Returned = TRUE;
    /* An upper completion may pause a synchronously returned request. Only the
       private completion frame owns the transfer back from the device stack. */
    c->Pending = status == STATUS_PENDING || !c->Completed;
    if (c->Pending)
        status = STATUS_PENDING;
    BOOLEAN ready = claim(c);
    KeReleaseSpinLock(&g_lock, irql);
    if (ready)
        finish(c);
    if (wait || status != STATUS_PENDING) {
        if (KeWaitForSingleObject(&c->Done, UserRequest, UserMode, FALSE, nullptr) != STATUS_WAIT_0) {
            IopCancelUserControls(file, c->Process, c->Thread, c->Iosb, FALSE, FALSE);
            KeWaitForSingleObject(&c->Done, Executive, KernelMode, FALSE, nullptr);
        }
        status = c->Status;
    }
    put(c);
    return status;

fail:
    if (c) {
        free_buffers(c);
        ExFreePool(c);
    }
    irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
    g_bytes -= charge;
    g_count--;
    KeReleaseSpinLock(&g_lock, irql);
    return status;
}

NTSTATUS IopCancelUserControls(PFILE_OBJECT file, PEPROCESS process, PETHREAD thread, PVOID iosb,
                               BOOLEAN synchronous, BOOLEAN drain)
{
    NTSTATUS status = STATUS_NOT_FOUND;
    for (;;) {
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
        CONTROL *target = nullptr;
        BOOLEAN cancel = FALSE;
        for (PLIST_ENTRY e = g_controls.Flink; e != &g_controls; e = e->Flink) {
            CONTROL *c = CONTAINING_RECORD(e, CONTROL, Links);
            if ((file && c->File != file) || (thread && c->Thread != thread) ||
                (process && c->Process != process) || (synchronous && !c->Synchronous) ||
                (iosb && ((ULONG_PTR)iosb >> 1) != ((ULONG_PTR)c->Iosb >> 1)))
                continue;
            cancel = !c->Completed && !c->Cancelled;
            if (cancel || drain) {
                if (cancel)
                    c->Cancelled = c->Cancelling = TRUE;
                __atomic_add_fetch(&c->References, 1, __ATOMIC_RELAXED);
                target = c;
                break;
            }
        }
        KeReleaseSpinLock(&g_lock, irql);
        if (!target)
            break;
        if (cancel) {
            IoCancelIrp(target->Irp);
            irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
            target->Cancelling = FALSE;
            BOOLEAN ready = claim(target);
            KeReleaseSpinLock(&g_lock, irql);
            if (ready)
                ExQueueWorkItem(&target->Work, 1);
        }
        if (drain)
            KeWaitForSingleObject(&target->Done, Executive, KernelMode, FALSE, nullptr);
        put(target);
        status = STATUS_SUCCESS;
    }
    return status;
}
