#include "fsrtl.h"

/*
 * contexts filters hang on a stream, on a file and on a file object. a stream keeps its list in the advanced header
 * of the file system's fcb, guarded by the header's lock of its version; a file and a file object keep theirs in a
 * block windows allocates on first use, a push lock and the list, with the one context reserved for a file after.
 */
#define PER_FILE_TAG KI_TAG('F', 'S', 'f', 'c')
#define FILE_OBJECT_TAG KI_TAG('F', 'O', 'C', 'X')
#define EXTENSION_TAG KI_TAG('I', 'o', 'F', 'E')
#define EXTENSION_SIZE 0x60
#define EXTENSION_FILTER_CONTEXT 4 /* the pointer of the extension that holds the file object's contexts. */

typedef struct _CONTEXT_BLOCK {
    EX_PUSH_LOCK Lock;
    ULONG_PTR Spare;
    LIST_ENTRY List;
    PFSRTL_PER_FILE_CONTEXT Reserved; /* per file blocks only. */
} CONTEXT_BLOCK;
MIME_FIELD_AT(CONTEXT_BLOCK, List, 0x10);
MIME_FIELD_AT(CONTEXT_BLOCK, Reserved, 0x20);

static void block_lock(CONTEXT_BLOCK *b, BOOLEAN exclusive)
{
    KeEnterCriticalRegion();
    if (exclusive)
        ExfAcquirePushLockExclusive(&b->Lock);
    else
        ExfAcquirePushLockShared(&b->Lock);
}

static void block_unlock(CONTEXT_BLOCK *b, BOOLEAN exclusive)
{
    if (exclusive)
        ExfReleasePushLockExclusive(&b->Lock);
    else
        ExfReleasePushLockShared(&b->Lock);
    KeLeaveCriticalRegion();
}

/*
 * the first entry of the list that matches: both ids when the instance is given, the owner alone when only it is,
 * and the first of all when neither is.
 */
static PLIST_ENTRY find(PLIST_ENTRY head, PVOID owner, PVOID instance)
{
    for (PLIST_ENTRY e = head->Flink; e != head; e = e->Flink) {
        PFSRTL_PER_STREAM_CONTEXT c = CONTAINING_RECORD(e, FSRTL_PER_STREAM_CONTEXT, Links);
        if (instance ? c->OwnerId == owner && c->InstanceId == instance : !owner || c->OwnerId == owner)
            return e;
    }
    return nullptr;
}

/* the stream's lock by the version of its header: the push lock from version 1, the fast mutex before. */
static void stream_lock(PFSRTL_ADVANCED_FCB_HEADER h, BOOLEAN exclusive)
{
    if (h->Version >= FSRTL_FCB_HEADER_V1) {
        KeEnterCriticalRegion();
        if (exclusive)
            ExfAcquirePushLockExclusive(&h->PushLock);
        else
            ExfAcquirePushLockShared(&h->PushLock);
    } else {
        ExAcquireFastMutex(h->FastMutex);
    }
}

static void stream_unlock(PFSRTL_ADVANCED_FCB_HEADER h, BOOLEAN exclusive)
{
    if (h->Version >= FSRTL_FCB_HEADER_V1) {
        if (exclusive)
            ExfReleasePushLockExclusive(&h->PushLock);
        else
            ExfReleasePushLockShared(&h->PushLock);
        KeLeaveCriticalRegion();
    } else {
        ExReleaseFastMutex(h->FastMutex);
    }
}

NTSTATUS NTAPI FsRtlInsertPerStreamContext(PFSRTL_ADVANCED_FCB_HEADER header, PFSRTL_PER_STREAM_CONTEXT context)
{
    if (!header || !(header->Flags2 & FSRTL_FLAG2_SUPPORTS_FILTER_CONTEXTS))
        return STATUS_INVALID_DEVICE_REQUEST;
    stream_lock(header, TRUE);
    InsertHeadList(&header->FilterContexts, &context->Links);
    stream_unlock(header, TRUE);
    return STATUS_SUCCESS;
}

PFSRTL_PER_STREAM_CONTEXT NTAPI FsRtlLookupPerStreamContextInternal(PFSRTL_ADVANCED_FCB_HEADER header, PVOID owner,
                                                                    PVOID instance)
{
    if (!header || !(header->Flags2 & FSRTL_FLAG2_SUPPORTS_FILTER_CONTEXTS))
        return nullptr;
    stream_lock(header, FALSE);
    PLIST_ENTRY e = find(&header->FilterContexts, owner, instance);
    stream_unlock(header, FALSE);
    return e ? CONTAINING_RECORD(e, FSRTL_PER_STREAM_CONTEXT, Links) : nullptr;
}

PFSRTL_PER_STREAM_CONTEXT NTAPI FsRtlRemovePerStreamContext(PFSRTL_ADVANCED_FCB_HEADER header, PVOID owner,
                                                            PVOID instance)
{
    if (!header || !(header->Flags2 & FSRTL_FLAG2_SUPPORTS_FILTER_CONTEXTS))
        return nullptr;
    stream_lock(header, TRUE);
    PLIST_ENTRY e = find(&header->FilterContexts, owner, instance);
    if (e)
        RemoveEntryList(e);
    stream_unlock(header, TRUE);
    return e ? CONTAINING_RECORD(e, FSRTL_PER_STREAM_CONTEXT, Links) : nullptr;
}

/* the file system tears its stream down: every context left is handed to its free routine, without the lock. */
void NTAPI FsRtlTeardownPerStreamContexts(PFSRTL_ADVANCED_FCB_HEADER header)
{
    if (header->Version >= 5 && header->ReservedContext) {
        PFSRTL_PER_STREAM_CONTEXT reserved = header->ReservedContext;
        reserved->FreeCallback(reserved);
        header->ReservedContext = nullptr;
    }
    if (IsListEmpty(&header->FilterContexts))
        return;
    stream_lock(header, TRUE);
    while (!IsListEmpty(&header->FilterContexts)) {
        PLIST_ENTRY e = RemoveHeadList(&header->FilterContexts);
        stream_unlock(header, TRUE);
        PFSRTL_PER_STREAM_CONTEXT c = CONTAINING_RECORD(e, FSRTL_PER_STREAM_CONTEXT, Links);
        c->FreeCallback(c);
        stream_lock(header, TRUE);
    }
    stream_unlock(header, TRUE);
}

static CONTEXT_BLOCK *new_block(ULONG tag)
{
    CONTEXT_BLOCK *b = ExAllocatePool2(POOL_FLAG_NON_PAGED | POOL_FLAG_UNINITIALIZED, sizeof(*b), tag);
    if (!b)
        return nullptr;
    b->Lock.Value = 0;
    b->Spare = 0;
    InitializeListHead(&b->List);
    b->Reserved = nullptr;
    return b;
}

static NTSTATUS insert_per_file(CONTEXT_BLOCK *volatile *pointer, PFSRTL_PER_FILE_CONTEXT context, BOOLEAN reserve)
{
    if (!pointer)
        return STATUS_INVALID_DEVICE_REQUEST;
    CONTEXT_BLOCK *b = __atomic_load_n((CONTEXT_BLOCK **)pointer, __ATOMIC_ACQUIRE);
    if (!b) {
        CONTEXT_BLOCK *fresh = new_block(PER_FILE_TAG);
        if (!fresh)
            return STATUS_INSUFFICIENT_RESOURCES;
        BOOLEAN inserted = FALSE;
        if (!reserve) {
            InsertHeadList(&fresh->List, &context->Links);
            inserted = TRUE;
        }
        CONTEXT_BLOCK *expected = nullptr;
        if (__atomic_compare_exchange_n(pointer, &expected, fresh, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            b = fresh;
            if (inserted)
                return STATUS_SUCCESS;
        } else {
            ExFreePoolWithTag(fresh, PER_FILE_TAG);
            b = expected;
        }
    }
    block_lock(b, TRUE);
    if (reserve) {
        if (b->Reserved) {
            block_unlock(b, TRUE);
            return STATUS_OBJECT_NAME_COLLISION;
        }
        b->Reserved = context;
    } else {
        InsertHeadList(&b->List, &context->Links);
    }
    block_unlock(b, TRUE);
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI FsRtlInsertPerFileContextWithReserve(PVOID *pointer, PFSRTL_PER_FILE_CONTEXT context, BOOLEAN reserve)
{
    return insert_per_file((CONTEXT_BLOCK *volatile *)pointer, context, reserve);
}

NTSTATUS NTAPI FsRtlInsertPerFileContext(PVOID *pointer, PFSRTL_PER_FILE_CONTEXT context)
{
    return insert_per_file((CONTEXT_BLOCK *volatile *)pointer, context, FALSE);
}

PFSRTL_PER_FILE_CONTEXT NTAPI FsRtlLookupPerFileContext(PVOID *pointer, PVOID owner, PVOID instance)
{
    CONTEXT_BLOCK *b = __atomic_load_n((CONTEXT_BLOCK **)pointer, __ATOMIC_ACQUIRE);
    if (!b)
        return nullptr;
    block_lock(b, FALSE);
    PFSRTL_PER_FILE_CONTEXT reserved = b->Reserved;
    if (reserved && reserved->OwnerId == owner && (!instance || reserved->InstanceId == instance)) {
        block_unlock(b, FALSE);
        return reserved;
    }
    PLIST_ENTRY e = find(&b->List, owner, instance);
    block_unlock(b, FALSE);
    return e ? CONTAINING_RECORD(e, FSRTL_PER_FILE_CONTEXT, Links) : nullptr;
}

PFSRTL_PER_FILE_CONTEXT NTAPI FsRtlRemovePerFileContext(PVOID *pointer, PVOID owner, PVOID instance)
{
    CONTEXT_BLOCK *b = __atomic_load_n((CONTEXT_BLOCK **)pointer, __ATOMIC_ACQUIRE);
    if (!b)
        return nullptr;
    block_lock(b, TRUE);
    PLIST_ENTRY e = find(&b->List, owner, instance);
    if (e)
        RemoveEntryList(e);
    block_unlock(b, TRUE);
    return e ? CONTAINING_RECORD(e, FSRTL_PER_FILE_CONTEXT, Links) : nullptr;
}

PFSRTL_PER_FILE_CONTEXT NTAPI FsRtlRemovePerFileContextWithReserve(PVOID *pointer, PVOID owner, PVOID instance)
{
    CONTEXT_BLOCK *b = __atomic_load_n((CONTEXT_BLOCK **)pointer, __ATOMIC_ACQUIRE);
    if (!b)
        return nullptr;
    block_lock(b, TRUE);
    PFSRTL_PER_FILE_CONTEXT found = b->Reserved;
    if (found && found->OwnerId == owner && (!instance || found->InstanceId == instance)) {
        b->Reserved = nullptr;
    } else {
        PLIST_ENTRY e = find(&b->List, owner, instance);
        found = e ? CONTAINING_RECORD(e, FSRTL_PER_FILE_CONTEXT, Links) : nullptr;
        if (e)
            RemoveEntryList(e);
    }
    block_unlock(b, TRUE);
    return found;
}

void NTAPI FsRtlTeardownPerFileContexts(PVOID *pointer)
{
    CONTEXT_BLOCK *b = __atomic_exchange_n((CONTEXT_BLOCK **)pointer, nullptr, __ATOMIC_ACQ_REL);
    if (!b)
        return;
    if (b->Reserved) {
        b->Reserved->FreeCallback(b->Reserved);
        b->Reserved = nullptr;
    }
    if (!IsListEmpty(&b->List)) {
        block_lock(b, TRUE);
        while (!IsListEmpty(&b->List)) {
            PLIST_ENTRY e = RemoveHeadList(&b->List);
            block_unlock(b, TRUE);
            PFSRTL_PER_FILE_CONTEXT c = CONTAINING_RECORD(e, FSRTL_PER_FILE_CONTEXT, Links);
            c->FreeCallback(c);
            block_lock(b, TRUE);
        }
        block_unlock(b, TRUE);
    }
    ExFreePoolWithTag(b, PER_FILE_TAG);
}

/*
 * a file object's contexts hang on its extension, the block windows allocates for a file object on first need, at
 * the pointer IoGetFileObjectFilterContext reads.
 */
PVOID *FsRtlpFileObjectExtension(PFILE_OBJECT file, BOOLEAN create)
{
    PVOID *extension = __atomic_load_n(&file->FileObjectExtension, __ATOMIC_ACQUIRE);
    if (extension || !create)
        return extension;
    PVOID *fresh = ExAllocatePool2(POOL_FLAG_NON_PAGED, EXTENSION_SIZE, EXTENSION_TAG);
    if (!fresh)
        return nullptr;
    PVOID expected = nullptr;
    if (__atomic_compare_exchange_n(&file->FileObjectExtension, &expected, fresh, FALSE, __ATOMIC_ACQ_REL,
                                    __ATOMIC_ACQUIRE))
        return fresh;
    ExFreePoolWithTag(fresh, EXTENSION_TAG);
    return expected;
}

/* the extension goes with the file object; the shadow file information in it was the i/o manager's to free. */
void FsRtlpFreeFileObjectExtension(PFILE_OBJECT file)
{
    PVOID *extension = __atomic_load_n(&file->FileObjectExtension, __ATOMIC_ACQUIRE);
    if (!extension)
        return;
    CONTEXT_BLOCK *block = extension[EXTENSION_FILTER_CONTEXT];
    if (block) {
        while (!IsListEmpty(&block->List)) {
            PLIST_ENTRY link = RemoveHeadList(&block->List);
            InitializeListHead(link);
        }
        ExFreePoolWithTag(block, FILE_OBJECT_TAG);
    }
    file->FileObjectExtension = nullptr;
    ExFreePoolWithTag(extension, EXTENSION_TAG);
}

static CONTEXT_BLOCK *file_object_block(PFILE_OBJECT file)
{
    PVOID *extension = file ? __atomic_load_n(&file->FileObjectExtension, __ATOMIC_ACQUIRE) : nullptr;
    return extension ? __atomic_load_n((CONTEXT_BLOCK **)&extension[EXTENSION_FILTER_CONTEXT], __ATOMIC_ACQUIRE)
                     : nullptr;
}

NTSTATUS NTAPI FsRtlInsertPerFileObjectContext(PFILE_OBJECT file, PFSRTL_PER_FILEOBJECT_CONTEXT context)
{
    if (!file)
        return STATUS_INVALID_PARAMETER;
    PVOID *extension = FsRtlpFileObjectExtension(file, TRUE);
    if (!extension)
        return STATUS_INSUFFICIENT_RESOURCES;
    CONTEXT_BLOCK *b = file_object_block(file);
    if (!b) {
        CONTEXT_BLOCK *fresh = new_block(FILE_OBJECT_TAG);
        if (!fresh)
            return STATUS_INSUFFICIENT_RESOURCES;
        CONTEXT_BLOCK *expected = nullptr;
        if (__atomic_compare_exchange_n((CONTEXT_BLOCK **)&extension[EXTENSION_FILTER_CONTEXT], &expected, fresh,
                                        FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            b = fresh;
        } else {
            ExFreePoolWithTag(fresh, FILE_OBJECT_TAG);
            b = expected;
        }
    }
    block_lock(b, TRUE);
    InsertHeadList(&b->List, &context->Links);
    block_unlock(b, TRUE);
    return STATUS_SUCCESS;
}

PFSRTL_PER_FILEOBJECT_CONTEXT NTAPI FsRtlLookupPerFileObjectContext(PFILE_OBJECT file, PVOID owner, PVOID instance)
{
    CONTEXT_BLOCK *b = file_object_block(file);
    if (!b)
        return nullptr;
    block_lock(b, FALSE);
    PLIST_ENTRY e = find(&b->List, owner, instance);
    block_unlock(b, FALSE);
    return e ? CONTAINING_RECORD(e, FSRTL_PER_FILEOBJECT_CONTEXT, Links) : nullptr;
}

PFSRTL_PER_FILEOBJECT_CONTEXT NTAPI FsRtlRemovePerFileObjectContext(PFILE_OBJECT file, PVOID owner, PVOID instance)
{
    CONTEXT_BLOCK *b = file_object_block(file);
    if (!b)
        return nullptr;
    block_lock(b, TRUE);
    PLIST_ENTRY e = find(&b->List, owner, instance);
    if (e)
        RemoveEntryList(e);
    block_unlock(b, TRUE);
    return e ? CONTAINING_RECORD(e, FSRTL_PER_FILEOBJECT_CONTEXT, Links) : nullptr;
}
