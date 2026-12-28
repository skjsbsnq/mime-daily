/*
 * write-back of small writes on the host backed volumes. appending a log record in a few tiny writes would cost a
 * host trip each, so a handle buffers contiguous writes and sends them together: when the buffer is full, when the
 * handle is flushed, closed or reads, when anything else looks at the file, such as another handle reading it, its
 * size, a directory listing or an open by name, when a write does not continue the buffer, at shutdown, and otherwise
 * ten milliseconds after the write. handles opened for write through or unbuffered i/o never buffer.
 *
 * the guest sees what a file system with its own cache would show: every way to see a file's data or size first
 * flushes the handles buffering for it. host programs see the file at most ten milliseconds late, and a crash of the
 * machine process loses at most that much.
 */
#include "../ntos.h"

#define WB_SIZE (64 * 1024)
#define WB_MAX_WRITE (16 * 1024)
#define WB_MAX_BUFFERS 48
#define WB_TICK_MS 10
#define WB_IDLE_TICKS 3 /* a buffer clean for this many ticks is freed. */
#define WB_BUCKETS 64

static FAST_MUTEX g_lock;
/* Writeback pins buffers under g_lock. Name publication never needs it.
 * Readers taking both locks take g_lock first and drop the name lock
 * before issuing host I/O. */
static FAST_MUTEX g_name_lock;
static LIST_ENTRY g_kept; /* buffers held by handles. */
static ULONG g_buffers;
/* Only the periodic worker starts a pass. Under g_lock, this is the last
 * unvisited entry of that pass, even if a close removes it while we yield. */
static PLIST_ENTRY g_tick_end;
/* per file bucket, buffers with unflushed data: read without the lock to see whether a file has any. */
static volatile LONG g_pending[WB_BUCKETS];
static volatile LONG g_dirty;
/* Track each mapped file by volume and file ID, including opens through a different name. */
typedef struct FS_WB_MAPPING {
    LIST_ENTRY Links;
    ULONG Volume;
    ULONG64 FileId;
    LONG Count;
    LONG ImageCount;
} FS_WB_MAPPING;
static LIST_ENTRY g_mapped_files[WB_BUCKETS];
static volatile LONG g_mapped_total;
static KEVENT g_wake;
static volatile LONG g_worker;
static BOOLEAN g_ready;

static ULONG bucket(ULONG volume, ULONG64 file_id)
{
    return (ULONG)(((file_id * 0x9E3779B97F4A7C15ull) >> 58) ^ volume) % WB_BUCKETS;
}

static void mark_dirty(FS_WB *wb)
{
    __atomic_add_fetch(&g_pending[bucket(wb->Volume, wb->FileId)], 1, __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&g_dirty, 1, __ATOMIC_SEQ_CST);
}

static void mark_clean(FS_WB *wb)
{
    __atomic_sub_fetch(&g_pending[bucket(wb->Volume, wb->FileId)], 1, __ATOMIC_SEQ_CST);
    __atomic_sub_fetch(&g_dirty, 1, __ATOMIC_SEQ_CST);
}

/* g_lock pins this exact buffer through the synchronous host call, including the completion update. */
static NTSTATUS flush_locked(FS_WB *wb)
{
    if (!wb->Length)
        return STATUS_SUCCESS;
    ULONG64 got = 0;
    ULONG sent = wb->Length;
    ULONG64 hs = HalHypercallUnlocked(MIME_HC_FS_WRITE, wb->Host, wb->Start, HalPhysicalOf(wb->Buffer), sent, 0, 0, &got);
    NTSTATUS status = MimeFsHostStatus(hs, FALSE);
    if (NT_SUCCESS(status)) {
        if (got == sent) {
            wb->Length = 0;
            mark_clean(wb);
        } else if (got < sent) {
            if (got) {
                wb->Start += got;
                wb->Length -= (ULONG)got;
                memmove(wb->Buffer, wb->Buffer + got, wb->Length);
            }
            status = STATUS_DISK_FULL;
        } else {
            status = STATUS_DATA_ERROR;
        }
    }
    if (!NT_SUCCESS(status) && status != wb->Failed)
        KiLogPrintf("fs: writeback of file %llu at %llu has %u bytes pending: %08x",
                    wb->FileId, wb->Start, wb->Length, status);
    wb->Failed = status;
    return status;
}

static void release_buffer(FS_WB *wb)
{
    if (g_tick_end == &wb->Links)
        g_tick_end = wb->Links.Blink == &g_kept ? nullptr : wb->Links.Blink;
    RemoveEntryList(&wb->Links);
    MmFreeContiguousPages(wb->Buffer, WB_SIZE);
    wb->Buffer = nullptr;
    wb->Kept = FALSE;
    g_buffers--;
    if (wb->ClosedOwner) {
        HalHypercallUnlocked(MIME_HC_FS_CLOSE, wb->Host, 0, 0, 0, 0, 0, nullptr);
        if (wb->ClosedName.Buffer)
            ExFreePool(wb->ClosedName.Buffer);
        ExFreePool(wb->ClosedOwner);
    }
}

/* the same file, or one below the directory. names are volume relative and start with a backslash. */
static BOOLEAN name_matches(PCUNICODE_STRING name, PCUNICODE_STRING path, BOOLEAN directory)
{
    if (!name || !name->Length)
        return FALSE;
    if (!directory)
        return RtlEqualUnicodeString(name, path, TRUE);
    ULONG dir_chars = path->Length / sizeof(WCHAR);
    while (dir_chars && path->Buffer[dir_chars - 1] == '\\')
        dir_chars--;
    if (!dir_chars)
        return TRUE;
    if (name->Length / sizeof(WCHAR) <= dir_chars || name->Buffer[dir_chars] != '\\')
        return FALSE;
    UNICODE_STRING head = {(USHORT)(dir_chars * sizeof(WCHAR)), (USHORT)(dir_chars * sizeof(WCHAR)), name->Buffer};
    UNICODE_STRING dir = {head.Length, head.Length, path->Buffer};
    return RtlEqualUnicodeString(&head, &dir, TRUE);
}

/* Rotate at most the buffers present at entry. A write retains the lock
 * through suffix accounting. Never keep a cursor across the handoff. */
static BOOLEAN tick(void)
{
    ExAcquireFastMutex(&g_lock);
    g_tick_end = IsListEmpty(&g_kept) ? nullptr : g_kept.Blink;
    while (g_tick_end) {
        PLIST_ENTRY entry = RemoveHeadList(&g_kept);
        if (entry == g_tick_end)
            g_tick_end = nullptr;
        InsertTailList(&g_kept, entry);
        FS_WB *wb = CONTAINING_RECORD(entry, FS_WB, Links);
        if (wb->Length) {
            if (!NT_SUCCESS(wb->Failed) && ++wb->Idle < 100)
                continue;
            flush_locked(wb);
            wb->Idle = 0;
        } else {
            if (++wb->Idle < WB_IDLE_TICKS)
                continue;
            release_buffer(wb); /* May close the host handle and free its owner. */
        }
        BOOLEAN waiters = __atomic_load_n(&g_lock.Count, __ATOMIC_RELAXED) < 0;
        ExReleaseFastMutex(&g_lock);
        if (waiters) {
            LARGE_INTEGER zero = {};
            KeDelayExecutionThread(KernelMode, FALSE, &zero);
        }
        ExAcquireFastMutex(&g_lock);
    }
    BOOLEAN empty = IsListEmpty(&g_kept);
    ExReleaseFastMutex(&g_lock);
    return empty;
}

static void NTAPI worker(PVOID context)
{
    for (;;) {
        KeWaitForSingleObject(&g_wake, Executive, KernelMode, FALSE, nullptr);
        do {
            LARGE_INTEGER interval = {.QuadPart = -(LONGLONG)WB_TICK_MS * 10000};
            KeDelayExecutionThread(KernelMode, FALSE, &interval);
        } while (!tick());
    }
}

void FsWbInitialize(void)
{
    ExInitializeFastMutex(&g_lock);
    ExInitializeFastMutex(&g_name_lock);
    InitializeListHead(&g_kept);
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_mapped_files); i++)
        InitializeListHead(&g_mapped_files[i]);
    KeInitializeEvent(&g_wake, SynchronizationEvent, FALSE);
    g_ready = TRUE;
}

void FsWbOpen(FS_WB *wb, ULONG volume, ULONG64 file_id, ULONG64 host, PCUNICODE_STRING name)
{
    memset(wb, 0, sizeof(*wb));
    wb->Volume = volume;
    wb->FileId = file_id;
    wb->Host = host;
    wb->Name = name;
}

/* g_lock protects the buckets and both counts. */
static FS_WB_MAPPING *find_mapping(ULONG volume, ULONG64 file_id, PLIST_ENTRY head)
{
    for (PLIST_ENTRY e = head->Flink; e != head; e = e->Flink) {
        FS_WB_MAPPING *mapping = CONTAINING_RECORD(e, FS_WB_MAPPING, Links);
        if (mapping->Volume == volume && mapping->FileId == file_id)
            return mapping;
    }
    return nullptr;
}

BOOLEAN FsWbPinMapping(ULONG volume, ULONG64 file_id, BOOLEAN image)
{
    PLIST_ENTRY head = &g_mapped_files[bucket(volume, file_id)];
    ExAcquireFastMutex(&g_lock);
    FS_WB_MAPPING *mapping = find_mapping(volume, file_id, head);
    if (!mapping) {
        mapping = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*mapping), KI_TAG('F', 's', 'W', 'm'));
        if (!mapping) {
            ExReleaseFastMutex(&g_lock);
            return FALSE;
        }
        mapping->Volume = volume;
        mapping->FileId = file_id;
        mapping->Count = 0;
        mapping->ImageCount = 0;
        InsertHeadList(head, &mapping->Links);
    }
    mapping->Count++;
    if (image)
        mapping->ImageCount++;
    __atomic_add_fetch(&g_mapped_total, 1, __ATOMIC_SEQ_CST);
    ExReleaseFastMutex(&g_lock);
    return TRUE;
}

void FsWbUnpinMapping(ULONG volume, ULONG64 file_id, BOOLEAN image)
{
    ExAcquireFastMutex(&g_lock);
    FS_WB_MAPPING *mapping = find_mapping(volume, file_id, &g_mapped_files[bucket(volume, file_id)]);
    if (mapping) {
        if (image)
            mapping->ImageCount--;
        if (--mapping->Count == 0) {
            RemoveEntryList(&mapping->Links);
            ExFreePool(mapping);
        }
        __atomic_sub_fetch(&g_mapped_total, 1, __ATOMIC_SEQ_CST);
    }
    ExReleaseFastMutex(&g_lock);
}

BOOLEAN FsWbIsImageMapped(ULONG volume, ULONG64 file_id)
{
    if (!__atomic_load_n(&g_mapped_total, __ATOMIC_SEQ_CST))
        return FALSE;
    ExAcquireFastMutex(&g_lock);
    FS_WB_MAPPING *mapping = find_mapping(volume, file_id, &g_mapped_files[bucket(volume, file_id)]);
    BOOLEAN mapped = mapping && mapping->ImageCount > 0;
    ExReleaseFastMutex(&g_lock);
    return mapped;
}

BOOLEAN FsWbAnyMapped(void)
{
    return __atomic_load_n(&g_mapped_total, __ATOMIC_SEQ_CST) != 0;
}

static BOOLEAN mapped_locked(ULONG volume, ULONG64 file_id)
{
    return find_mapping(volume, file_id, &g_mapped_files[bucket(volume, file_id)]) != nullptr;
}

BOOLEAN FsWbIsMapped(ULONG volume, ULONG64 file_id)
{
    if (!__atomic_load_n(&g_mapped_total, __ATOMIC_SEQ_CST))
        return FALSE;
    ExAcquireFastMutex(&g_lock);
    BOOLEAN mapped = mapped_locked(volume, file_id);
    ExReleaseFastMutex(&g_lock);
    return mapped;
}

BOOLEAN FsWbWrite(FS_WB *wb, ULONG64 offset, const void *data, ULONG length, NTSTATUS *status)
{
    *status = STATUS_SUCCESS;
    if (!g_ready || !length || length > WB_MAX_WRITE || !wb->Host)
        return FALSE;
    /* a view or a window reads the host's pages and must see the write when it returns. what this handle
       buffered before the first one was made was flushed then. */
    if (FsWbIsMapped(wb->Volume, wb->FileId))
        return FALSE;
    if (!__atomic_load_n(&g_worker, __ATOMIC_ACQUIRE)) {
        LONG idle = 0;
        if (__atomic_compare_exchange_n(&g_worker, &idle, 1, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            if (!NT_SUCCESS(PsCreateSystemThread(nullptr, 0, nullptr, nullptr, nullptr, worker, nullptr))) {
                __atomic_store_n(&g_worker, 0, __ATOMIC_RELEASE);
                return FALSE;
            }
            __atomic_store_n(&g_worker, 2, __ATOMIC_RELEASE);
        }
    }
    if (__atomic_load_n(&g_worker, __ATOMIC_ACQUIRE) != 2)
        return FALSE;
    ExAcquireFastMutex(&g_lock);
    /* a window made during this write is counted before it flushes the buffers, which is why this check comes here. */
    if (mapped_locked(wb->Volume, wb->FileId)) {
        ExReleaseFastMutex(&g_lock);
        return FALSE;
    }
    if (!NT_SUCCESS(wb->Failed)) {
        /* Preserve the failed batch until a successful retry. */
        *status = wb->Failed;
        ExReleaseFastMutex(&g_lock);
        return TRUE;
    }
    /* data other handles buffered for the file is older than this write and must not land after it. */
    if (__atomic_load_n(&g_pending[bucket(wb->Volume, wb->FileId)], __ATOMIC_SEQ_CST) > (wb->Length ? 1 : 0)) {
        for (PLIST_ENTRY e = g_kept.Flink; e != &g_kept; e = e->Flink) {
            FS_WB *other = CONTAINING_RECORD(e, FS_WB, Links);
            if (other != wb && other->Length && other->Volume == wb->Volume && other->FileId == wb->FileId) {
                *status = flush_locked(other);
                if (!NT_SUCCESS(*status)) {
                    ExReleaseFastMutex(&g_lock);
                    return TRUE;
                }
            }
        }
    }
    wb->Idle = 0;
    if (wb->Length) {
        ULONG64 end = wb->Start + wb->Length;
        if (offset >= wb->Start && offset <= end && offset + length - wb->Start <= WB_SIZE) {
            /* inside the buffer or right after it. */
            memcpy(wb->Buffer + (offset - wb->Start), data, length);
            if (offset + length > end)
                wb->Length = (ULONG)(offset + length - wb->Start);
            ExReleaseFastMutex(&g_lock);
            return TRUE;
        }
        *status = flush_locked(wb);
        if (!NT_SUCCESS(*status)) {
            ExReleaseFastMutex(&g_lock);
            return TRUE;
        }
    }
    if (!wb->Buffer) {
        if (g_buffers >= WB_MAX_BUFFERS) {
            ExReleaseFastMutex(&g_lock);
            return FALSE;
        }
        wb->Buffer = MmAllocateContiguousPages(WB_SIZE);
        if (!wb->Buffer) {
            ExReleaseFastMutex(&g_lock);
            return FALSE;
        }
        wb->Kept = TRUE;
        BOOLEAN first = IsListEmpty(&g_kept);
        InsertTailList(&g_kept, &wb->Links);
        g_buffers++;
        if (first)
            KeSetEvent(&g_wake, IO_NO_INCREMENT, FALSE);
    }
    wb->Start = offset;
    memcpy(wb->Buffer, data, length);
    wb->Length = length;
    mark_dirty(wb);
    ExReleaseFastMutex(&g_lock);
    return TRUE;
}

ULONG64 FsWbPendingEnd(FS_WB *wb)
{
    if (!wb->Kept)
        return 0;
    ExAcquireFastMutex(&g_lock);
    ULONG64 end = wb->Length ? wb->Start + wb->Length : 0;
    ExReleaseFastMutex(&g_lock);
    return end;
}

NTSTATUS FsWbSyncOthers(FS_WB *wb)
{
    if (!wb->Host || __atomic_load_n(&g_pending[bucket(wb->Volume, wb->FileId)], __ATOMIC_SEQ_CST) <= (wb->Length ? 1 : 0))
        return STATUS_SUCCESS;
    NTSTATUS status = STATUS_SUCCESS;
    ExAcquireFastMutex(&g_lock);
    for (PLIST_ENTRY e = g_kept.Flink; e != &g_kept; e = e->Flink) {
        FS_WB *other = CONTAINING_RECORD(e, FS_WB, Links);
        if (other != wb && other->Length && other->Volume == wb->Volume && other->FileId == wb->FileId)
            if (!NT_SUCCESS(status = flush_locked(other)))
                break;
    }
    ExReleaseFastMutex(&g_lock);
    return status;
}

static NTSTATUS sync_file_locked(ULONG volume, ULONG64 file_id, ULONG64 offset, ULONG64 end, PULONG_PTR written)
{
    for (PLIST_ENTRY e = g_kept.Flink; e != &g_kept; e = e->Flink) {
        FS_WB *other = CONTAINING_RECORD(e, FS_WB, Links);
        ULONG length = other->Length;
        if (length && other->Volume == volume && other->FileId == file_id &&
            other->Start < end && offset < other->Start + length) {
            /* Keep a buffered run together so a short write can retain its suffix. */
            NTSTATUS status = flush_locked(other);
            if (written)
                *written += length - other->Length;
            if (!NT_SUCCESS(status))
                return status;
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS FsWbFlushRange(ULONG volume, ULONG64 file_id, ULONG64 offset, ULONG64 length, PULONG_PTR written)
{
    if (!length || !__atomic_load_n(&g_pending[bucket(volume, file_id)], __ATOMIC_SEQ_CST))
        return STATUS_SUCCESS;
    ExAcquireFastMutex(&g_lock);
    NTSTATUS status = sync_file_locked(volume, file_id, offset, offset + length, written);
    ExReleaseFastMutex(&g_lock);
    return status;
}

NTSTATUS FsWbSync(FS_WB *wb)
{
    return wb->Host ? FsWbFlushRange(wb->Volume, wb->FileId, 0, ~0ull, nullptr) : STATUS_SUCCESS;
}

/* Exclude a new buffered write or a section pin between draining the file and changing its extent. */
NTSTATUS FsWbSetSize(FS_WB *wb, ULONG64 size, BOOLEAN allocation)
{
    if (!wb->Host || size > 0x7fffffffffffffffULL)
        return STATUS_INVALID_PARAMETER;
    ExAcquireFastMutex(&g_lock);
    NTSTATUS status = sync_file_locked(wb->Volume, wb->FileId, 0, ~0ull, nullptr);
    BOOLEAN mapped = mapped_locked(wb->Volume, wb->FileId);
    BOOLEAN truncate = TRUE;
    if (NT_SUCCESS(status) && (mapped || allocation)) {
        MimeFsInfo *info = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*info), KI_TAG('F','s','S','z'));
        if (!info)
            status = STATUS_INSUFFICIENT_RESOURCES;
        else {
            status = MimeFsHostStatus(HalHypercallUnlocked(MIME_HC_FS_QUERY, wb->Host, HalPhysicalOf(info),
                                                           0, 0, 0, 0, nullptr), FALSE);
            if (NT_SUCCESS(status) && size < info->size && mapped)
                status = (NTSTATUS)0xC0000243L; /* STATUS_USER_MAPPED_FILE */
            if (NT_SUCCESS(status) && allocation && size >= info->size) {
                truncate = FALSE;
                if (size > info->allocation_size) {
                    ULONG64 hs = HalHypercallUnlocked(MIME_HC_FS_SPARSE, wb->Host, MIME_FS_RESERVE_ALLOCATION,
                                                      0, size, 0, 0, nullptr);
                    status = hs == MIME_HC_STATUS_UNSUPPORTED ? STATUS_NOT_SUPPORTED : MimeFsHostStatus(hs, FALSE);
                } else if (size < info->allocation_size && (info->allocation_size - size) >= PAGE_SIZE)
                    status = STATUS_NOT_SUPPORTED;
            }
            ExFreePool(info);
        }
    }
    if (NT_SUCCESS(status) && truncate) {
        FsCacheInvalidate(wb->Volume, wb->FileId);
        status = MimeFsHostStatus(HalHypercallUnlocked(MIME_HC_FS_SET_SIZE, wb->Host, size, 0, 0, 0, 0, nullptr), FALSE);
    }
    ExReleaseFastMutex(&g_lock);
    return status;
}

/* Keep new buffered writes out from the drain through host zeroing. */
NTSTATUS FsWbZeroRange(FS_WB *wb, ULONG64 op, ULONG64 start, ULONG64 end, PULONG64 zeroed)
{
    ExAcquireFastMutex(&g_lock);
    NTSTATUS status = sync_file_locked(wb->Volume, wb->FileId, 0, ~0ull, nullptr);
    if (NT_SUCCESS(status)) {
        FsCacheInvalidate(wb->Volume, wb->FileId);
        status = MimeFsHostStatus(HalHypercallUnlocked(MIME_HC_FS_SPARSE, wb->Host, op, start, end, 0, 0, zeroed),
                                  FALSE);
    }
    ExReleaseFastMutex(&g_lock);
    return status;
}

NTSTATUS FsWbSyncPath(ULONG volume, PCUNICODE_STRING path, BOOLEAN directory)
{
    if (!__atomic_load_n(&g_dirty, __ATOMIC_SEQ_CST))
        return STATUS_SUCCESS;
    NTSTATUS status = STATUS_SUCCESS;
    ExAcquireFastMutex(&g_lock);
    for (PLIST_ENTRY e = g_kept.Flink; e != &g_kept; e = e->Flink) {
        FS_WB *wb = CONTAINING_RECORD(e, FS_WB, Links);
        if (!wb->Length || wb->Volume != volume)
            continue;
        FsWbNameLock();
        BOOLEAN match = name_matches(wb->Name, path, directory);
        FsWbNameUnlock();
        if (match && !NT_SUCCESS(status = flush_locked(wb)))
            break;
    }
    ExReleaseFastMutex(&g_lock);
    return status;
}

void FsWbNameLock(void)
{
    ExAcquireFastMutex(&g_name_lock);
}

void FsWbNameUnlock(void)
{
    ExReleaseFastMutex(&g_name_lock);
}

/* A final close can transfer its FCB and host handle to the flusher until retry succeeds. */
BOOLEAN FsWbFinishClose(FS_WB *wb, PVOID owner, PUNICODE_STRING closing_name)
{
    /* A worker clearing Kept can still be inspecting ClosedOwner. Wait
     * for it to leave g_lock before allowing the caller to free the FCB. */
    if (!g_ready)
        return FALSE;
    BOOLEAN retained = FALSE;
    ExAcquireFastMutex(&g_lock);
    if (wb->Kept) {
        if (NT_SUCCESS(flush_locked(wb)))
            release_buffer(wb);
        else if (owner) {
            wb->ClosedName = *closing_name;
            *closing_name = (UNICODE_STRING){};
            wb->Name = &wb->ClosedName;
            wb->ClosedOwner = owner;
            retained = TRUE;
        }
    }
    ExReleaseFastMutex(&g_lock);
    return retained;
}

void FsWbClose(FS_WB *wb)
{
    FsWbFinishClose(wb, nullptr, nullptr);
}

static NTSTATUS flush_all(ULONG volume, BOOLEAN every)
{
    if (!g_ready)
        return STATUS_SUCCESS;
    NTSTATUS status = STATUS_SUCCESS;
    ExAcquireFastMutex(&g_lock);
    for (PLIST_ENTRY e = g_kept.Flink; e != &g_kept; e = e->Flink) {
        FS_WB *wb = CONTAINING_RECORD(e, FS_WB, Links);
        if (every || wb->Volume == volume) {
            NTSTATUS one = flush_locked(wb);
            if (!NT_SUCCESS(one))
                status = one;
        }
    }
    ExReleaseFastMutex(&g_lock);
    return status;
}

NTSTATUS FsWbFlushAll(void)
{
    return flush_all(0, TRUE);
}

NTSTATUS FsWbFlushVolume(ULONG volume)
{
    return flush_all(volume, FALSE);
}

NTSTATUS NTAPI CcWaitForCurrentLazyWriterActivity(void)
{
    return flush_all(0, TRUE);
}
