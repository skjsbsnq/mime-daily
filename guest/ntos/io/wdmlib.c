#include "../ntos.h"

/* remove locks, cancel safe queues and share access, the small libraries of the i/o manager drivers build on. */
static KSPIN_LOCK g_cancel_lock;

void NTAPI IoAcquireCancelSpinLock(PKIRQL irql)
{
    *irql = KeAcquireSpinLockRaiseToDpc(&g_cancel_lock);
}

void NTAPI IoReleaseCancelSpinLock(KIRQL irql)
{
    KeReleaseSpinLock(&g_cancel_lock, irql);
}

BOOLEAN NTAPI IoCancelIrp(PIRP irp)
{
    KIRQL irql;
    IoAcquireCancelSpinLock(&irql);
    __atomic_store_n(&irp->Cancel, TRUE, __ATOMIC_RELEASE);
    PDRIVER_CANCEL routine = __atomic_exchange_n(&irp->CancelRoutine, nullptr, __ATOMIC_ACQ_REL);
    if (!routine) {
        IoReleaseCancelSpinLock(irql);
        return FALSE;
    }
    irp->CancelIrql = irql;
    PDEVICE_OBJECT device = irp->CurrentLocation <= irp->StackCount ? IoGetCurrentIrpStackLocation(irp)->DeviceObject : nullptr;
    routine(device, irp);
    return TRUE;
}

#define REMLOCK_SIZE 32
#define REMLOCK_DBG_SIZE 120
#define STATUS_DELETE_PENDING_ ((NTSTATUS)0xC0000056L)
#define STATUS_SHARING_VIOLATION_ ((NTSTATUS)0xC0000043L)
#define FILE_READ_DATA_ 0x0001
#define FILE_WRITE_DATA_ 0x0002
#define FILE_APPEND_DATA_ 0x0004
#define FILE_EXECUTE_ 0x0020
#define DELETE_ 0x00010000
#define FILE_SHARE_READ_ 1
#define FILE_SHARE_WRITE_ 2
#define FILE_SHARE_DELETE_ 4

/* the checked size also carries a holder list, which only a checked build of a driver reads. */
void NTAPI IoInitializeRemoveLockEx(PIO_REMOVE_LOCK lock, ULONG tag, ULONG minutes, ULONG high_watermark, ULONG size)
{
    if (!lock || (size != REMLOCK_SIZE && size != REMLOCK_DBG_SIZE))
        return;
    if (size == REMLOCK_DBG_SIZE) {
        IO_REMOVE_LOCK_DBG_BLOCK *dbg = (IO_REMOVE_LOCK_DBG_BLOCK *)(lock + 1);
        memset(dbg, 0, sizeof(*dbg));
        dbg->Signature = 0x434F4C52; /* 'RLOC' */
        dbg->HighWatermark = high_watermark;
        dbg->MaxLockedTicks = 600000000LL * minutes;
        dbg->AllocateTag = tag ? tag : 0x72704D50;
    }
    lock->Common.Removed = FALSE;
    lock->Common.IoCount = 1;
    KeInitializeEvent(&lock->Common.RemoveEvent, SynchronizationEvent, FALSE);
}

NTSTATUS NTAPI IoAcquireRemoveLockEx(PIO_REMOVE_LOCK lock, PVOID tag, PCSTR file, ULONG line, ULONG size)
{
    __atomic_add_fetch(&lock->Common.IoCount, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&lock->Common.Removed, __ATOMIC_SEQ_CST)) {
        if (__atomic_sub_fetch(&lock->Common.IoCount, 1, __ATOMIC_SEQ_CST) == 0)
            KeSetEvent(&lock->Common.RemoveEvent, IO_NO_INCREMENT, FALSE);
        return STATUS_DELETE_PENDING_;
    }
    return STATUS_SUCCESS;
}

void NTAPI IoReleaseRemoveLockEx(PIO_REMOVE_LOCK lock, PVOID tag, ULONG size)
{
    if (__atomic_sub_fetch(&lock->Common.IoCount, 1, __ATOMIC_SEQ_CST) == 0)
        KeSetEvent(&lock->Common.RemoveEvent, IO_NO_INCREMENT, FALSE);
}

/* the caller's own hold and the one the lock started with go, then the others are waited for. */
void NTAPI IoReleaseRemoveLockAndWaitEx(PIO_REMOVE_LOCK lock, PVOID tag, ULONG size)
{
    __atomic_store_n(&lock->Common.Removed, TRUE, __ATOMIC_SEQ_CST);
    __atomic_sub_fetch(&lock->Common.IoCount, 1, __ATOMIC_SEQ_CST);
    if (__atomic_sub_fetch(&lock->Common.IoCount, 1, __ATOMIC_SEQ_CST) > 0)
        KeWaitForSingleObject(&lock->Common.RemoveEvent, Executive, KernelMode, FALSE, nullptr);
}

/* ---------------------------------------------------------------- cancel safe queues */

NTSTATUS NTAPI IoCsqInitialize(PIO_CSQ csq, PIO_CSQ_INSERT_IRP insert, PIO_CSQ_REMOVE_IRP remove,
                               PIO_CSQ_PEEK_NEXT_IRP peek, PIO_CSQ_ACQUIRE_LOCK acquire, PIO_CSQ_RELEASE_LOCK release,
                               PIO_CSQ_COMPLETE_CANCELED_IRP complete)
{
    *csq = (IO_CSQ){IO_TYPE_CSQ, insert, remove, peek, acquire, release, complete, nullptr};
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI IoCsqInitializeEx(PIO_CSQ csq, PIO_CSQ_INSERT_IRP_EX insert, PIO_CSQ_REMOVE_IRP remove,
                                 PIO_CSQ_PEEK_NEXT_IRP peek, PIO_CSQ_ACQUIRE_LOCK acquire,
                                 PIO_CSQ_RELEASE_LOCK release, PIO_CSQ_COMPLETE_CANCELED_IRP complete)
{
    *csq = (IO_CSQ){IO_TYPE_CSQ_EX, (PIO_CSQ_INSERT_IRP)(PVOID)insert, remove, peek, acquire, release, complete, nullptr};
    return STATUS_SUCCESS;
}

/* IopCsqCancelRoutine: entered with the cancel lock, which goes first; the queue's own lock guards the removal. */
static void NTAPI csq_cancel(PDEVICE_OBJECT device, PIRP irp)
{
    IoReleaseCancelSpinLock(irp->CancelIrql);
    PVOID owner = irp->Tail.Overlay.DriverContext[3];
    if (!owner)
        return;
    PIO_CSQ_IRP_CONTEXT context = nullptr;
    PIO_CSQ csq;
    if (*(PULONG)owner == IO_TYPE_CSQ_IRP_CONTEXT) {
        context = owner;
        csq = context->Csq;
    } else if (*(PULONG)owner == IO_TYPE_CSQ || *(PULONG)owner == IO_TYPE_CSQ_EX) {
        csq = owner;
    } else {
        return;
    }
    KIRQL irql = 0;
    csq->CsqAcquireLock(csq, &irql);
    csq->CsqRemoveIrp(csq, irp);
    if (context)
        context->Irp = nullptr;
    irp->Tail.Overlay.DriverContext[3] = nullptr;
    csq->CsqReleaseLock(csq, irql);
    csq->CsqCompleteCanceledIrp(csq, irp);
}

NTSTATUS NTAPI IoCsqInsertIrpEx(PIO_CSQ csq, PIRP irp, PIO_CSQ_IRP_CONTEXT context, PVOID insert_context)
{
    NTSTATUS status = STATUS_SUCCESS;
    if (context) {
        irp->Tail.Overlay.DriverContext[3] = context;
        context->Irp = irp;
        context->Csq = csq;
        context->Type = IO_TYPE_CSQ_IRP_CONTEXT;
    } else {
        irp->Tail.Overlay.DriverContext[3] = csq;
    }
    KIRQL irql = 0;
    csq->CsqAcquireLock(csq, &irql);
    if (csq->Type == IO_TYPE_CSQ_EX) {
        status = ((PIO_CSQ_INSERT_IRP_EX)(PVOID)csq->CsqInsertIrp)(csq, irp, insert_context);
        if (!NT_SUCCESS(status)) {
            if (context)
                context->Irp = nullptr;
            irp->Tail.Overlay.DriverContext[3] = nullptr;
            csq->CsqReleaseLock(csq, irql);
            return status;
        }
    } else {
        csq->CsqInsertIrp(csq, irp);
    }
    IoMarkIrpPending(irp);
    __atomic_store_n(&irp->CancelRoutine, csq_cancel, __ATOMIC_RELEASE);
    if (!__atomic_load_n(&irp->Cancel, __ATOMIC_ACQUIRE) || !__atomic_exchange_n(&irp->CancelRoutine, nullptr, __ATOMIC_ACQ_REL)) {
        csq->CsqReleaseLock(csq, irql);
        return status;
    }
    /* cancelled while it went in, and the cancel routine will not run: taken out and completed here. */
    csq->CsqRemoveIrp(csq, irp);
    if (context)
        context->Irp = nullptr;
    irp->Tail.Overlay.DriverContext[3] = nullptr;
    csq->CsqReleaseLock(csq, irql);
    csq->CsqCompleteCanceledIrp(csq, irp);
    return status;
}

void NTAPI IoCsqInsertIrp(PIO_CSQ csq, PIRP irp, PIO_CSQ_IRP_CONTEXT context)
{
    IoCsqInsertIrpEx(csq, irp, context, nullptr);
}

/* the next irp the driver's peek gives whose cancel routine is still set, which this takes. */
PIRP NTAPI IoCsqRemoveNextIrp(PIO_CSQ csq, PVOID peek_context)
{
    KIRQL irql = 0;
    csq->CsqAcquireLock(csq, &irql);
    PIRP irp = nullptr;
    for (;;) {
        irp = csq->CsqPeekNextIrp(csq, irp, peek_context);
        if (!irp)
            break;
        if (__atomic_exchange_n(&irp->CancelRoutine, nullptr, __ATOMIC_ACQ_REL))
            break;
    }
    if (irp) {
        csq->CsqRemoveIrp(csq, irp);
        PIO_CSQ_IRP_CONTEXT context = irp->Tail.Overlay.DriverContext[3];
        if (context && context->Type == IO_TYPE_CSQ_IRP_CONTEXT)
            context->Irp = nullptr;
        irp->Tail.Overlay.DriverContext[3] = nullptr;
    }
    csq->CsqReleaseLock(csq, irql);
    return irp;
}

PIRP NTAPI IoCsqRemoveIrp(PIO_CSQ csq, PIO_CSQ_IRP_CONTEXT context)
{
    KIRQL irql = 0;
    csq->CsqAcquireLock(csq, &irql);
    PIRP irp = context->Irp;
    if (!irp || context->Csq != csq || !__atomic_exchange_n(&irp->CancelRoutine, nullptr, __ATOMIC_ACQ_REL)) {
        csq->CsqReleaseLock(csq, irql);
        return nullptr;
    }
    csq->CsqRemoveIrp(csq, irp);
    context->Irp = nullptr;
    irp->Tail.Overlay.DriverContext[3] = nullptr;
    csq->CsqReleaseLock(csq, irql);
    return irp;
}

/* ---------------------------------------------------------------- share access */

static void file_access(ACCESS_MASK desired, ULONG shared, PFILE_OBJECT file)
{
    file->ReadAccess = (desired & (FILE_EXECUTE_ | FILE_READ_DATA_)) != 0;
    file->WriteAccess = (desired & (FILE_WRITE_DATA_ | FILE_APPEND_DATA_)) != 0;
    file->DeleteAccess = (desired & DELETE_) != 0;
    if (file->ReadAccess || file->WriteAccess || file->DeleteAccess) {
        file->SharedRead = (shared & FILE_SHARE_READ_) != 0;
        file->SharedWrite = (shared & FILE_SHARE_WRITE_) != 0;
        file->SharedDelete = (shared & FILE_SHARE_DELETE_) != 0;
    }
}

static BOOLEAN has_access(PFILE_OBJECT file)
{
    return file->ReadAccess || file->WriteAccess || file->DeleteAccess;
}

static void add_share(PFILE_OBJECT file, PSHARE_ACCESS share)
{
    share->OpenCount++;
    share->Readers += file->ReadAccess;
    share->Writers += file->WriteAccess;
    share->Deleters += file->DeleteAccess;
    share->SharedRead += file->SharedRead;
    share->SharedWrite += file->SharedWrite;
    share->SharedDelete += file->SharedDelete;
}

/* a file opened only for attributes takes no part. */
NTSTATUS NTAPI IoCheckShareAccess(ACCESS_MASK desired, ULONG shared, PFILE_OBJECT file, PSHARE_ACCESS share,
                                    BOOLEAN update)
{
    file_access(desired, shared, file);
    if (!has_access(file))
        return STATUS_SUCCESS;
    if ((file->ReadAccess && share->SharedRead < share->OpenCount) ||
        (file->WriteAccess && share->SharedWrite < share->OpenCount) ||
        (file->DeleteAccess && share->SharedDelete < share->OpenCount) || (share->Readers && !file->SharedRead) ||
        (share->Writers && !file->SharedWrite) || (share->Deleters && !file->SharedDelete))
        return STATUS_SHARING_VIOLATION_;
    if (update)
        add_share(file, share);
    return STATUS_SUCCESS;
}


void NTAPI IoSetShareAccess(ACCESS_MASK desired, ULONG shared, PFILE_OBJECT file, PSHARE_ACCESS share)
{
    file_access(desired, shared, file);
    memset(share, 0, sizeof(*share));
    if (has_access(file))
        add_share(file, share);
}


void NTAPI IoUpdateShareAccess(PFILE_OBJECT file, PSHARE_ACCESS share)
{
    if (has_access(file))
        add_share(file, share);
}

void NTAPI IoRemoveShareAccess(PFILE_OBJECT file, PSHARE_ACCESS share)
{
    if (!has_access(file))
        return;
    share->OpenCount--;
    share->Readers -= file->ReadAccess;
    share->Writers -= file->WriteAccess;
    share->Deleters -= file->DeleteAccess;
    share->SharedRead -= file->SharedRead;
    share->SharedWrite -= file->SharedWrite;
    share->SharedDelete -= file->SharedDelete;
}
