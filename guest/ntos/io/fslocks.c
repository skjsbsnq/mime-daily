#include "../ntos.h"

#define STATUS_INVALID_LOCK_RANGE ((NTSTATUS)0xC00001A1L)
#define STATUS_FILE_CLOSED ((NTSTATUS)0xC0000128L)
#define STATUS_FILE_LOCK_CONFLICT ((NTSTATUS)0xC0000054L)
#define STATUS_LOCK_NOT_GRANTED ((NTSTATUS)0xC0000055L)
#define STATUS_RANGE_NOT_LOCKED ((NTSTATUS)0xC000007EL)

typedef struct FS_RANGE_LOCK {
    struct FS_RANGE_LOCK *Next;
    PFILE_OBJECT File;
    PEPROCESS Process;
    ULONG Volume;
    ULONG64 FileId, Start, Length;
    ULONG Key;
    BOOLEAN Exclusive;
    IO_USER_REQUEST *Request;
} FS_RANGE_LOCK;

static FAST_MUTEX g_lock;
static FS_RANGE_LOCK *g_active, *g_pending;
static FS_IO_RANGE *g_io;

void FsLocksInitialize(void)
{
    ExInitializeFastMutex(&g_lock);
}

static BOOLEAN overlaps(const FS_RANGE_LOCK *a, const FS_RANGE_LOCK *b)
{
    if (a->Volume != b->Volume || a->FileId != b->FileId)
        return FALSE;
    if (a->Start < b->Start)
        return b->Start - a->Start < a->Length;
    if (b->Start < a->Start)
        return a->Start - b->Start < b->Length;
    return a->Length && b->Length;
}

static BOOLEAN same_owner(const FS_RANGE_LOCK *a, const FS_RANGE_LOCK *b)
{
    return a->File == b->File && a->Process == b->Process && a->Key == b->Key;
}

static BOOLEAN io_conflict(const FS_RANGE_LOCK *lock, const FS_IO_RANGE *io)
{
    if (!lock->Length || lock->Volume != io->Volume || lock->FileId != io->FileId)
        return FALSE;
    /* Host append determines the offset at the write, including concurrent host writers. */
    if (io->Append)
        return TRUE;
    FS_RANGE_LOCK range = {.File = io->File, .Process = io->Process, .Volume = io->Volume, .FileId = io->FileId,
                           .Start = io->Start, .Length = io->Length, .Key = io->Key};
    return overlaps(lock, &range) && (io->Write ? !lock->Exclusive || !same_owner(lock, &range) :
                                                lock->Exclusive && !same_owner(lock, &range));
}

static BOOLEAN conflict(const FS_RANGE_LOCK *wanted)
{
    for (FS_RANGE_LOCK *lock = g_active; lock; lock = lock->Next)
        if (overlaps(wanted, lock) && (wanted->Exclusive || (lock->Exclusive && !same_owner(wanted, lock))))
            return TRUE;
    for (FS_IO_RANGE *io = g_io; io; io = io->Next)
        if (io_conflict(wanted, io))
            return TRUE;
    return FALSE;
}

static BOOLEAN has_handle(PEPROCESS process, PFILE_OBJECT file)
{
    PHANDLE_TABLE table = &process->HandleTable;
    ULONG64 state = ObLockHandleTable(table);
    BOOLEAN found = FALSE;
    for (ULONG i = 0; i < table->Capacity; i++)
        if (table->Entries[i].Object == file) {
            found = TRUE;
            break;
        }
    ObUnlockHandleTable(table, state);
    return found;
}

/* queue completions until the lock protecting the ranges has been released. */
static void answered(PLIST_ENTRY ready, IO_USER_REQUEST *request, NTSTATUS status)
{
    request->Status = status;
    InsertTailList(ready, &request->Links);
}

static void finish(PLIST_ENTRY ready)
{
    while (!IsListEmpty(ready)) {
        IO_USER_REQUEST *request = CONTAINING_RECORD(RemoveHeadList(ready), IO_USER_REQUEST, Links);
        IopCompleteUserRequest(request, request->Status, 0);
    }
}

static void grant_waiters(PLIST_ENTRY ready)
{
    FS_RANGE_LOCK **link = &g_pending;
    while (*link) {
        FS_RANGE_LOCK *lock = *link;
        if (conflict(lock)) {
            link = &lock->Next;
            continue;
        }
        *link = lock->Next;
        answered(ready, lock->Request, STATUS_SUCCESS);
        lock->Request = nullptr;
        lock->Next = g_active;
        g_active = lock;
    }
}

static NTSTATUS capture_range(PFILE_OBJECT file, PLARGE_INTEGER offset, PLARGE_INTEGER length, ULONG key,
                               FS_RANGE_LOCK *range)
{
    LARGE_INTEGER start, size;
    NTSTATUS status = STATUS_SUCCESS;
    if (KeGetPreviousMode() == UserMode) {
        status = KiCopyFromUser(&start, offset, sizeof(start));
        if (NT_SUCCESS(status))
            status = KiCopyFromUser(&size, length, sizeof(size));
    } else {
        start = *offset;
        size = *length;
    }
    if (!NT_SUCCESS(status))
        return status;
    /* LockFileEx passes unsigned DWORD pairs, including whole-file lengths above INT64_MAX. */
    ULONG64 first = (ULONG64)start.QuadPart, count = (ULONG64)size.QuadPart;
    if (count && count - 1 > ~(ULONG64)0 - first)
        return STATUS_INVALID_LOCK_RANGE;
    if (!MimeFsLockIdentity(file, &range->Volume, &range->FileId))
        return STATUS_INVALID_DEVICE_REQUEST;
    range->File = file;
    range->Process = PsCurrentProcess();
    range->Start = first;
    range->Length = count;
    range->Key = key;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI NtLockFile(HANDLE handle, HANDLE event, PIO_APC_ROUTINE apc, PVOID context, PIO_STATUS_BLOCK iosb,
                           PLARGE_INTEGER offset, PLARGE_INTEGER length, ULONG key, BOOLEAN immediate, BOOLEAN exclusive)
{
    PVOID routine = (PVOID)apc;
    if (KeGetPreviousMode() == UserMode)
        IopTakeIosb32(&routine, &iosb);
    PFILE_OBJECT file;
    ACCESS_MASK access;
    NTSTATUS status = ObReferenceHandle(handle, IoFileObjectTypeObject, KeGetPreviousMode(), (PVOID *)&file, &access);
    if (!NT_SUCCESS(status))
        return status;
    FS_RANGE_LOCK *lock = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*lock), KI_TAG('F', 's', 'L', 'k'));
    if (!lock) {
        ObDereferenceObject(file);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    status = access & (FILE_READ_DATA | FILE_WRITE_DATA) ? capture_range(file, offset, length, key, lock) : STATUS_ACCESS_DENIED;
    /* like windows, the close of a file object never locked leaves its ranges alone. */
    if (NT_SUCCESS(status))
        file->LockOperation = TRUE;
    IO_USER_REQUEST *request = nullptr;
    if (NT_SUCCESS(status))
        request = IopNewUserRequest(file, event, routine, context, iosb, nullptr, 0, &status);
    if (!request) {
        ExFreePool(lock);
        ObDereferenceObject(file);
        return status;
    }
    if (!event)
        KeClearEvent(&file->Event);
    lock->Exclusive = exclusive;
    BOOLEAN waiter = request->Waiter, pending = FALSE;
    ExAcquireFastMutex(&g_lock);
    if (!has_handle(PsCurrentProcess(), file)) {
        status = STATUS_FILE_CLOSED;
    } else if (!conflict(lock)) {
        lock->Next = g_active;
        g_active = lock;
        lock = nullptr;
    } else if (immediate) {
        status = STATUS_LOCK_NOT_GRANTED;
    } else {
        ULONG64 image[2];
        PVOID address;
        ULONG bytes = IopIosbImage(iosb, STATUS_PENDING, 0, &address, image);
        status = IopCopyToRequester(request, address, image, bytes);
        if (NT_SUCCESS(status)) {
            lock->Request = request;
            FS_RANGE_LOCK **tail = &g_pending;
            while (*tail)
                tail = &(*tail)->Next;
            *tail = lock;
            lock = nullptr;
            pending = TRUE;
        }
    }
    ExReleaseFastMutex(&g_lock);
    if (lock)
        ExFreePool(lock);
    ObDereferenceObject(file);
    if (pending)
        return waiter ? IopPendUserRequest(request) : STATUS_PENDING;
    return IopImmediateUserRequest(request, status, 0);
}

NTSTATUS NTAPI NtUnlockFile(HANDLE handle, PIO_STATUS_BLOCK iosb, PLARGE_INTEGER offset, PLARGE_INTEGER length, ULONG key)
{
    PFILE_OBJECT file;
    NTSTATUS status = ObReferenceHandle(handle, IoFileObjectTypeObject, KeGetPreviousMode(), (PVOID *)&file, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    FS_RANGE_LOCK range = {};
    status = capture_range(file, offset, length, key, &range);
    LIST_ENTRY ready;
    InitializeListHead(&ready);
    if (NT_SUCCESS(status)) {
        ExAcquireFastMutex(&g_lock);
        FS_RANGE_LOCK **match = nullptr;
        for (FS_RANGE_LOCK **link = &g_active; *link; link = &(*link)->Next) {
            FS_RANGE_LOCK *lock = *link;
            if (same_owner(lock, &range) && lock->Start == range.Start && lock->Length == range.Length) {
                match = link;
                if (lock->Exclusive)
                    break;
            }
        }
        status = STATUS_RANGE_NOT_LOCKED;
        if (match) {
            FS_RANGE_LOCK *lock = *match;
            *match = lock->Next;
            ExFreePool(lock);
            status = STATUS_SUCCESS;
            grant_waiters(&ready);
        }
        ExReleaseFastMutex(&g_lock);
    }
    finish(&ready);
    ULONG64 image[2];
    PVOID address;
    ULONG bytes = IopIosbImage(iosb, status, 0, &address, image);
    NTSTATUS copied = KeGetPreviousMode() == UserMode ? KiCopyToUser(address, image, bytes) :
                                                       (memcpy(address, image, bytes), STATUS_SUCCESS);
    ObDereferenceObject(file);
    return NT_SUCCESS(copied) ? status : copied;
}

static NTSTATUS cancel(PFILE_OBJECT file, PEPROCESS process, PETHREAD thread, PVOID iosb, BOOLEAN synchronous)
{
    LIST_ENTRY ready;
    InitializeListHead(&ready);
    ExAcquireFastMutex(&g_lock);
    for (FS_RANGE_LOCK **link = &g_pending; *link;) {
        FS_RANGE_LOCK *lock = *link;
        if ((file && lock->File != file) || (process && lock->Process != process) ||
            (thread && lock->Request->Thread != thread) || (synchronous && !lock->Request->Waiter) ||
            (iosb && ((ULONG_PTR)lock->Request->Iosb >> 1) != ((ULONG_PTR)iosb >> 1))) {
            link = &lock->Next;
            continue;
        }
        *link = lock->Next;
        answered(&ready, lock->Request, STATUS_CANCELLED);
        ExFreePool(lock);
    }
    ExReleaseFastMutex(&g_lock);
    BOOLEAN found = !IsListEmpty(&ready);
    finish(&ready);
    return found ? STATUS_SUCCESS : STATUS_NOT_FOUND;
}

NTSTATUS FsLocksCancel(PFILE_OBJECT file, PETHREAD thread, PVOID iosb)
{
    return cancel(file, PsCurrentProcess(), thread, iosb, FALSE);
}

NTSTATUS FsLocksCancelThread(PETHREAD thread, PVOID iosb, BOOLEAN synchronous)
{
    return cancel(nullptr, nullptr, thread, iosb, synchronous);
}

void FsLocksCleanup(PFILE_OBJECT file, PEPROCESS process)
{
    /* a close looks for the process's other handles to the file, which in the system process's table are thousands. */
    if (!file->LockOperation || !IopIsMimeFs(file))
        return;
    LIST_ENTRY ready;
    InitializeListHead(&ready);
    ExAcquireFastMutex(&g_lock);
    if (has_handle(process, file)) {
        ExReleaseFastMutex(&g_lock);
        return;
    }
    for (FS_RANGE_LOCK **link = &g_active; *link;) {
        FS_RANGE_LOCK *lock = *link;
        if (lock->File != file || lock->Process != process) {
            link = &lock->Next;
            continue;
        }
        *link = lock->Next;
        ExFreePool(lock);
    }
    for (FS_RANGE_LOCK **link = &g_pending; *link;) {
        FS_RANGE_LOCK *lock = *link;
        if (lock->File != file || lock->Process != process) {
            link = &lock->Next;
            continue;
        }
        *link = lock->Next;
        answered(&ready, lock->Request, STATUS_CANCELLED);
        ExFreePool(lock);
    }
    grant_waiters(&ready);
    ExReleaseFastMutex(&g_lock);
    finish(&ready);
}

NTSTATUS FsLocksBeginIo(FS_IO_RANGE *range, PFILE_OBJECT file, PEPROCESS process, BOOLEAN write,
                         ULONG64 start, ULONG64 length, ULONG key, BOOLEAN append)
{
    *range = (FS_IO_RANGE){.File = file, .Process = process, .Start = start, .Length = length,
                           .Key = key, .Write = write, .Append = append};
    if (!length || !MimeFsLockIdentity(file, &range->Volume, &range->FileId))
        return STATUS_SUCCESS;
    if (!append && (start > 0x7fffffffffffffffULL || length - 1 > 0x7fffffffffffffffULL - start))
        return STATUS_INVALID_LOCK_RANGE;
    ExAcquireFastMutex(&g_lock);
    for (FS_RANGE_LOCK *lock = g_active; lock; lock = lock->Next) {
        if (io_conflict(lock, range)) {
            ExReleaseFastMutex(&g_lock);
            return STATUS_FILE_LOCK_CONFLICT;
        }
    }
    range->Held = TRUE;
    range->Next = g_io;
    g_io = range;
    ExReleaseFastMutex(&g_lock);
    return STATUS_SUCCESS;
}

void FsLocksEndIo(FS_IO_RANGE *range)
{
    if (!range->Held)
        return;
    LIST_ENTRY ready;
    InitializeListHead(&ready);
    ExAcquireFastMutex(&g_lock);
    FS_IO_RANGE **link = &g_io;
    while (*link != range)
        link = &(*link)->Next;
    *link = range->Next;
    if (g_pending)
        grant_waiters(&ready);
    ExReleaseFastMutex(&g_lock);
    finish(&ready);
}
