#include <mime/ddk.h>
#include "rtl.h"
#include "journal.h"

NTKERNELAPI NTSTATUS NTAPI MimeJournalRandom(PVOID buffer, ULONG length);
NTSTATUS MimeClfsSyncVolume(HANDLE handle);
NTSTATUS MimeClfsOpenBacking(PHANDLE handle, POBJECT_ATTRIBUTES attributes, PIO_STATUS_BLOCK io, ULONG disposition);
#define TM_STREAM 0x314d544bu

#define STATUS_LOG_READ_CONTEXT_INVALID ((NTSTATUS)0xC01A0007L)
#define STATUS_LOG_BLOCKS_EXHAUSTED ((NTSTATUS)0xC01A0006L)
#define STATUS_LOG_RESTART_INVALID ((NTSTATUS)0xC01A0008L)
#define STATUS_LOG_BLOCK_INVALID ((NTSTATUS)0xC01A000AL)
#define STATUS_LOG_READ_MODE_INVALID ((NTSTATUS)0xC01A000BL)
#define STATUS_LOG_NO_RESTART ((NTSTATUS)0x401A000CL)
#define STATUS_LOG_METADATA_CORRUPT ((NTSTATUS)0xC01A000DL)
#define STATUS_LOG_RESERVATION_INVALID ((NTSTATUS)0xC01A0010L)
#define STATUS_LOG_CONTAINER_LIMIT_EXCEEDED ((NTSTATUS)0xC01A0012L)
#define STATUS_LOG_START_OF_LOG ((NTSTATUS)0xC01A0013L)
#define STATUS_LOG_POLICY_ALREADY_INSTALLED ((NTSTATUS)0xC01A0014L)
#define STATUS_LOG_POLICY_INVALID ((NTSTATUS)0xC01A0016L)
#define STATUS_LOG_RECORDS_RESERVED_INVALID ((NTSTATUS)0xC01A001AL)
#define STATUS_LOG_SPACE_RESERVED_INVALID ((NTSTATUS)0xC01A001BL)
#define STATUS_LOG_TAIL_INVALID ((NTSTATUS)0xC01A001CL)
#define STATUS_LOG_FULL ((NTSTATUS)0xC01A001DL)
#define STATUS_LOG_NOT_ENOUGH_CONTAINERS ((NTSTATUS)0xC01A0023L)
#define STATUS_LOG_STATE_INVALID ((NTSTATUS)0xC01A002BL)

NTKERNELAPI NTSTATUS NTAPI ZwSetInformationFile(HANDLE handle, PIO_STATUS_BLOCK iosb, PVOID info, ULONG length,
                                                FILE_INFORMATION_CLASS klass);
NTKERNELAPI NTSTATUS NTAPI ZwFlushBuffersFile(HANDLE handle, PIO_STATUS_BLOCK iosb);

#define CLFS_TAG 'sflC'

/* ------------------------------------------------------------------ log sequence numbers */

/* a container in the high half, below it the offset of a block in sectors of 512 bytes and the record in that block. */
typedef struct _CLFS_LSN {
    ULONGLONG Value;
} CLFS_LSN, *PCLFS_LSN;

#define LSN_INVALID 0xFFFFFFFF00000000ull
#define LSN_RECORD_MASK 0x1FFu
#define LSN_BLOCK_MASK 0xFFFFFE00u


static inline ULONG lsn_container(ULONGLONG lsn)
{
    return (ULONG)(lsn >> 32);
}

static inline ULONG lsn_offset(ULONGLONG lsn)
{
    return (ULONG)lsn & LSN_BLOCK_MASK;
}

static inline ULONG lsn_record(ULONGLONG lsn)
{
    return (ULONG)lsn & LSN_RECORD_MASK;
}

static inline ULONGLONG lsn_block(ULONGLONG lsn)
{
    return lsn & ~(ULONGLONG)LSN_RECORD_MASK;
}

static inline ULONGLONG lsn_make(ULONG container, ULONG offset)
{
    return ((ULONGLONG)container << 32) | offset;
}

/* ------------------------------------------------------------------ the format on disk */

/*
 * mime's own format, not the one of Windows. the base file holds the description of the log twice, in two slots
 * written in turn, so the one a crash tears leaves the other. each container starts with a sector that names its log.
 * the rest holds blocks: a header, then records at eight byte boundaries, the whole padded to a sector. a block never
 * crosses its container.
 */
#define SECTOR 512u
#define BASE_SIGNATURE 0x424C464D      /* "MFLB" */
#define CONTAINER_SIGNATURE 0x434C464D /* "MFLC" */
#define BLOCK_SIGNATURE 0x4B4C464D     /* "MFLK" */
#define FORMAT_VERSION 1
#define BASE_SLOT_SIZE 0x40000u
#define MAX_CONTAINERS 1023u
#define CONTAINER_UNUSED 0xFFFFFFFFu
#define FIRST_BLOCK SECTOR
#define BLOCK_RECORDS_MAX 0x1FFu

typedef struct BASE_RECORD {
    ULONG Signature;
    ULONG Version;
    ULONG Length;
    ULONG Checksum;
    ULONGLONG Sequence;
    GUID Identity;
    ULONGLONG ContainerSize;
    ULONG ContainerCount;
    ULONG Reserved;
    ULONGLONG BaseLsn;
    ULONGLONG RestartLsn;
    /* where the search for the end of the log starts, and the serial number the block there has. */
    ULONGLONG Checkpoint;
    ULONGLONG CheckpointSequence;
} BASE_RECORD;

/* follows the record once per container, each padded to eight bytes. */
typedef struct BASE_CONTAINER {
    ULONG LogicalId;
    USHORT NameLength;
    USHORT Reserved;
} BASE_CONTAINER;

typedef struct CONTAINER_HEADER {
    ULONG Signature;
    ULONG Version;
    GUID Identity;
    ULONGLONG ContainerSize;
} CONTAINER_HEADER;

typedef struct BLOCK_HEADER {
    ULONG Signature;
    ULONG Checksum;
    ULONGLONG Lsn;
    ULONGLONG Sequence;
    ULONG Length;
    ULONG Records;
    GUID Identity;
    ULONGLONG Reserved[2];
} BLOCK_HEADER;
MIME_STATIC_ASSERT(sizeof(BLOCK_HEADER) == 64, "BLOCK_HEADER");

#define CLFS_RECORD_DATA 1
#define CLFS_RECORD_RESTART 2

typedef struct RECORD_HEADER {
    ULONGLONG Lsn;
    ULONGLONG UndoNext;
    ULONGLONG Previous;
    ULONG Length;
    ULONG DataLength;
    UCHAR Type;
    UCHAR Reserved[7];
} RECORD_HEADER;
MIME_STATIC_ASSERT(sizeof(RECORD_HEADER) == 40, "RECORD_HEADER");

static ULONG crc32(ULONG crc, const void *data, SIZE_T size)
{
    const UCHAR *bytes = data;
    crc = ~crc;
    while (size--) {
        crc ^= *bytes++;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

/* ------------------------------------------------------------------ files */

static void *clfs_alloc(SIZE_T size)
{
    return ExAllocatePool2(POOL_FLAG_PAGED, size ? size : 1, CLFS_TAG);
}

static void clfs_free(void *p)
{
    if (p)
        ExFreePoolWithTag(p, CLFS_TAG);
}

static NTSTATUS file_open(PUNICODE_STRING name, ULONG disposition, HANDLE *file, BOOLEAN *created)
{
    OBJECT_ATTRIBUTES attributes;
    IO_STATUS_BLOCK iosb = {};
    InitializeObjectAttributes(&attributes, name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, nullptr, nullptr);
    NTSTATUS status = MimeClfsOpenBacking(file, &attributes, &iosb, disposition);
    if (NT_SUCCESS(status)) {
        BOOLEAN is_new = iosb.Information == FILE_CREATED;
        if (created)
            *created = is_new;
        if (is_new) {
            status = MimeClfsSyncVolume(*file);
            if (!NT_SUCCESS(status)) {
                ZwClose(*file);
                *file = nullptr;
            }
        }
    }
    return status;
}

static NTSTATUS file_read(HANDLE file, ULONGLONG offset, void *buffer, ULONG length)
{
    IO_STATUS_BLOCK iosb = {};
    LARGE_INTEGER at;
    at.QuadPart = (LONGLONG)offset;
    NTSTATUS status = ZwReadFile(file, nullptr, nullptr, nullptr, &iosb, buffer, length, &at, nullptr);
    if (NT_SUCCESS(status) && iosb.Information != length)
        status = STATUS_END_OF_FILE;
    return status;
}

static NTSTATUS file_write(HANDLE file, ULONGLONG offset, const void *buffer, ULONG length)
{
    IO_STATUS_BLOCK iosb = {};
    LARGE_INTEGER at;
    at.QuadPart = (LONGLONG)offset;
    NTSTATUS status = ZwWriteFile(file, nullptr, nullptr, nullptr, &iosb, (PVOID)buffer, length, &at, nullptr);
    return NT_SUCCESS(status) && iosb.Information != length ? STATUS_IO_DEVICE_ERROR : status;
}

static NTSTATUS file_flush(HANDLE file)
{
    IO_STATUS_BLOCK iosb = {};
    return ZwFlushBuffersFile(file, &iosb);
}

static NTSTATUS file_size(HANDLE file, ULONGLONG *size)
{
    IO_STATUS_BLOCK iosb = {};
    FILE_STANDARD_INFORMATION info = {};
    NTSTATUS status = ZwQueryInformationFile(file, &iosb, &info, sizeof(info), FileStandardInformation);
    if (NT_SUCCESS(status))
        *size = (ULONGLONG)info.EndOfFile.QuadPart;
    return status;
}

static NTSTATUS file_set_size(HANDLE file, ULONGLONG size)
{
    IO_STATUS_BLOCK iosb = {};
    FILE_END_OF_FILE_INFORMATION info;
    info.EndOfFile.QuadPart = (LONGLONG)size;
    return ZwSetInformationFile(file, &iosb, &info, sizeof(info), FileEndOfFileInformation);
}

static NTSTATUS file_delete(HANDLE file)
{
    IO_STATUS_BLOCK iosb = {};
    FILE_DISPOSITION_INFORMATION info = {};
    info.DeleteFile = TRUE;
    return ZwSetInformationFile(file, &iosb, &info, sizeof(info), FileDispositionInformation);
}

/* ------------------------------------------------------------------ the log in memory */

typedef struct CONTAINER {
    HANDLE File;
    ULONG LogicalId;
    BOOLEAN Dirty;
    UNICODE_STRING Name;
} CONTAINER;

#define CLFS_POLICY_COUNT 10

typedef struct _CLFS_MGMT_POLICY {
    ULONG Version;
    ULONG LengthInBytes;
    ULONG PolicyFlags;
    ULONG PolicyType;
    union {
        struct {
            ULONG First;
            ULONG Second;
        } Numbers;
        struct {
            USHORT LengthInBytes;
            WCHAR String[1];
        } Text;
    } Parameters;
} CLFS_MGMT_POLICY, *PCLFS_MGMT_POLICY;
MIME_STATIC_ASSERT(sizeof(CLFS_MGMT_POLICY) == 24, "CLFS_MGMT_POLICY");

typedef struct LOG {
    LIST_ENTRY Link;
    LONG References;
    SHARE_ACCESS Share;
    ERESOURCE Lock;
    UNICODE_STRING Name;
    HANDLE Base;
    BOOLEAN Deleted;
    ULONG StreamType;
    NTSTATUS WriteError;
    GUID Identity;
    ULONGLONG MetaSequence;
    ULONGLONG ContainerSize;
    ULONG ContainerCount;
    ULONG ContainerCapacity;
    CONTAINER *Containers;
    ULONGLONG BaseLsn;
    ULONGLONG RestartLsn;
    /* everything below is in its container for good, with the serial number the block there has or will have. */
    ULONGLONG FlushedLsn;
    ULONGLONG FlushedSequence;
    /* where the next block starts, or where the open one does. */
    ULONGLONG NextBlock;
    ULONGLONG NextSequence;
    /* the block records are appended to until it is full or flushed. */
    UCHAR *Block;
    ULONG BlockCapacity;
    ULONG BlockLimit;
    ULONG BlockUsed;
    ULONG BlockRecords;
    BOOLEAN BlockOpen;
    /* the bytes the marshalling areas hold back for records they announced. */
    LONGLONG Reserved;
    LIST_ENTRY Clients;
    CLFS_MGMT_POLICY *Policies[CLFS_POLICY_COUNT];
} LOG;

#define CCB_SIGNATURE 0xC1FDF009

typedef struct CCB {
    ULONG Signature;
    LOG *Log;
    HANDLE Handle;
    BOOLEAN CanRead, CanWrite, CanDelete;
} CCB;

static LIST_ENTRY g_logs;
static ERESOURCE g_lock;
static LONG g_initialized;
static PDEVICE_OBJECT g_device;

static void clfs_initialize(void)
{
    LONG expected = 0;
    if (!__atomic_compare_exchange_n(&g_initialized, &expected, 1, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&g_initialized, __ATOMIC_ACQUIRE) != 2) {}
        return;
    }
    InitializeListHead(&g_logs);
    ExInitializeResourceLite(&g_lock);
    __atomic_store_n(&g_initialized, 2, __ATOMIC_RELEASE);
}

static void log_lock(LOG *log)
{
    KeEnterCriticalRegion();
    ExAcquireResourceExclusiveLite(&log->Lock, TRUE);
}

static void log_unlock(LOG *log)
{
    ExReleaseResourceLite(&log->Lock);
    KeLeaveCriticalRegion();
}

static CONTAINER *container_by_id(LOG *log, ULONG id)
{
    for (ULONG i = 0; i < log->ContainerCount; i++)
        if (log->Containers[i].LogicalId == id)
            return &log->Containers[i];
    return nullptr;
}

/*
 * where blocks end in a container. an lsn has 32 bits for the offset, so the last sector of a container of 4 GB stays
 * empty and the end of a block is always an offset an lsn can hold.
 */
static ULONGLONG container_end(const LOG *log)
{
    return log->ContainerSize > LSN_BLOCK_MASK ? LSN_BLOCK_MASK : log->ContainerSize;
}

/* a container nothing live is in: never written, or wholly below the base of the log. */
static BOOLEAN container_is_free(const LOG *log, const CONTAINER *c)
{
    return c->LogicalId == CONTAINER_UNUSED || c->LogicalId < lsn_container(log->BaseLsn);
}

static ULONGLONG log_last_lsn(const LOG *log)
{
    return log->BlockOpen ? log->NextBlock | log->BlockRecords : log->NextBlock;
}

/* the bytes records can still take: the rest of the container being written and every free one. */
static LONGLONG log_available(LOG *log)
{
    LONGLONG available = 0;
    if (container_by_id(log, lsn_container(log->NextBlock))) {
        available = (LONGLONG)container_end(log) - lsn_offset(log->NextBlock);
        if (log->BlockOpen)
            available -= log->BlockUsed;
    }
    for (ULONG i = 0; i < log->ContainerCount; i++)
        if (container_is_free(log, &log->Containers[i]))
            available += (LONGLONG)container_end(log) - FIRST_BLOCK;
    return available;
}

/* ------------------------------------------------------------------ the base file */

static ULONG base_record_size(const LOG *log)
{
    ULONG size = sizeof(BASE_RECORD);
    for (ULONG i = 0; i < log->ContainerCount; i++)
        size += (sizeof(BASE_CONTAINER) + log->Containers[i].Name.Length + 7) & ~7u;
    return size;
}

static NTSTATUS base_write(LOG *log)
{
    if (log->MetaSequence == ~(ULONGLONG)0)
        return STATUS_INTEGER_OVERFLOW;
    ULONG size = base_record_size(log);
    ULONG padded = (size + SECTOR - 1) & ~(SECTOR - 1);
    if (padded > BASE_SLOT_SIZE)
        return STATUS_LOG_CONTAINER_LIMIT_EXCEEDED;
    BASE_RECORD *record = clfs_alloc(padded);
    if (!record)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (!NT_SUCCESS(log->WriteError)) {
        clfs_free(record);
        return log->WriteError;
    }
    record->Reserved = log->StreamType;
    record->Signature = BASE_SIGNATURE;
    record->Version = FORMAT_VERSION;
    record->Length = size;
    record->Sequence = log->MetaSequence + 1;
    record->Identity = log->Identity;
    record->ContainerSize = log->ContainerSize;
    record->ContainerCount = log->ContainerCount;
    record->BaseLsn = log->BaseLsn;
    record->RestartLsn = log->RestartLsn;
    record->Checkpoint = log->FlushedLsn;
    record->CheckpointSequence = log->FlushedSequence;
    UCHAR *at = (UCHAR *)(record + 1);
    for (ULONG i = 0; i < log->ContainerCount; i++) {
        const CONTAINER *c = &log->Containers[i];
        BASE_CONTAINER *entry = (BASE_CONTAINER *)at;
        entry->LogicalId = c->LogicalId;
        entry->NameLength = c->Name.Length;
        memcpy(entry + 1, c->Name.Buffer, c->Name.Length);
        at += (sizeof(*entry) + c->Name.Length + 7) & ~7u;
    }
    record->Checksum = crc32(0, record, size);
    NTSTATUS status = file_write(log->Base, (record->Sequence & 1) * BASE_SLOT_SIZE, record, padded);
    if (NT_SUCCESS(status))
        status = file_flush(log->Base);
    if (NT_SUCCESS(status))
        log->MetaSequence = record->Sequence;
    else
        log->WriteError = status;
    clfs_free(record);
    return status;
}

/* one slot, when it holds a whole record that checks out. */
static NTSTATUS base_read_slot(HANDLE file, ULONG slot, BASE_RECORD **out)
{
    BASE_RECORD head;
    ULONGLONG offset = (ULONGLONG)slot * BASE_SLOT_SIZE;
    *out = nullptr;
    NTSTATUS status = file_read(file, offset, &head, sizeof(head));
    if (status == STATUS_END_OF_FILE)
        return STATUS_SUCCESS;
    if (!NT_SUCCESS(status))
        return status;
    if (head.Signature != BASE_SIGNATURE || head.Version != FORMAT_VERSION || head.Length < sizeof(head) ||
        head.Length > BASE_SLOT_SIZE || head.ContainerCount > MAX_CONTAINERS || (head.Sequence & 1) != slot)
        return STATUS_SUCCESS;
    BASE_RECORD *record = clfs_alloc(head.Length);
    if (!record)
        return STATUS_INSUFFICIENT_RESOURCES;
    status = file_read(file, offset, record, head.Length);
    if (NT_SUCCESS(status) && !memcmp(&head, record, sizeof(head))) {
        record->Checksum = 0;
        if (crc32(0, record, head.Length) == head.Checksum) {
            *out = record;
            return STATUS_SUCCESS;
        }
    }
    clfs_free(record);
    return status == STATUS_END_OF_FILE ? STATUS_SUCCESS : status;
}

static void log_free_containers(LOG *log)
{
    for (ULONG i = 0; i < log->ContainerCount; i++) {
        if (log->Containers[i].File)
            ZwClose(log->Containers[i].File);
        clfs_free(log->Containers[i].Name.Buffer);
    }
    clfs_free(log->Containers);
    log->Containers = nullptr;
    log->ContainerCount = log->ContainerCapacity = 0;
}

static NTSTATUS log_reserve_containers(LOG *log, ULONG count)
{
    if (count <= log->ContainerCapacity)
        return STATUS_SUCCESS;
    ULONG capacity = log->ContainerCapacity ? log->ContainerCapacity * 2 : 8;
    if (capacity < count)
        capacity = count;
    CONTAINER *grown = clfs_alloc(capacity * sizeof(*grown));
    if (!grown)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (log->ContainerCount)
        memcpy(grown, log->Containers, log->ContainerCount * sizeof(*grown));
    clfs_free(log->Containers);
    log->Containers = grown;
    log->ContainerCapacity = capacity;
    return STATUS_SUCCESS;
}

static NTSTATUS base_load(LOG *log, const BASE_RECORD *record)
{
    /* the sizes a log is made with, and a place a block can start at. */
    if (record->Reserved != log->StreamType || record->ContainerSize > 0x100000000ull || (record->ContainerSize & 0x7FFFF) ||
        (record->ContainerCount && !record->ContainerSize) || lsn_record(record->Checkpoint) ||
        lsn_offset(record->Checkpoint) < FIRST_BLOCK)
        return STATUS_LOG_METADATA_CORRUPT;
    log->MetaSequence = record->Sequence;
    log->Identity = record->Identity;
    log->ContainerSize = record->ContainerSize;
    log->BaseLsn = record->BaseLsn;
    log->RestartLsn = record->RestartLsn;
    log->FlushedLsn = log->NextBlock = record->Checkpoint;
    log->FlushedSequence = log->NextSequence = record->CheckpointSequence;
    NTSTATUS status = log_reserve_containers(log, record->ContainerCount);
    if (!NT_SUCCESS(status))
        return status;
    const UCHAR *at = (const UCHAR *)(record + 1), *end = (const UCHAR *)record + record->Length;
    for (ULONG i = 0; i < record->ContainerCount; i++) {
        const BASE_CONTAINER *entry = (const BASE_CONTAINER *)at;
        if (at > end || (SIZE_T)(end - at) < sizeof(*entry) ||
            (SIZE_T)(end - at) < sizeof(*entry) + entry->NameLength || (entry->NameLength & 1))
            return STATUS_LOG_METADATA_CORRUPT;
        CONTAINER *c = &log->Containers[log->ContainerCount];
        c->Name.Buffer = clfs_alloc(entry->NameLength + sizeof(WCHAR));
        if (!c->Name.Buffer)
            return STATUS_INSUFFICIENT_RESOURCES;
        memcpy(c->Name.Buffer, entry + 1, entry->NameLength);
        c->Name.Length = entry->NameLength;
        if (log->StreamType == TM_STREAM) {
            /* A TM container is a sibling of its own base file. A disk record
             * cannot redirect recovery or later writes to a different path. */
            ULONG n = log->Name.Length / sizeof(WCHAR);
            UNICODE_STRING prefix = {log->Name.Length, log->Name.Length, c->Name.Buffer};
            BOOLEAN valid = c->Name.Length == log->Name.Length + 9 * sizeof(WCHAR) &&
                            RtlEqualUnicodeString(&prefix, &log->Name, TRUE) && c->Name.Buffer[n] == L'.';
            for (ULONG k = 1; valid && k <= 8; ++k) {
                WCHAR ch = c->Name.Buffer[n + k];
                valid = (ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'f');
            }
            if (!valid) {
                clfs_free(c->Name.Buffer);
                return STATUS_LOG_METADATA_CORRUPT;
            }
        }
        c->Name.MaximumLength = (USHORT)(entry->NameLength + sizeof(WCHAR));
        c->LogicalId = entry->LogicalId;
        if (c->LogicalId != CONTAINER_UNUSED && container_by_id(log, c->LogicalId)) {
            clfs_free(c->Name.Buffer);
            return STATUS_LOG_METADATA_CORRUPT;
        }
        log->ContainerCount++;
        status = file_open(&c->Name, FILE_OPEN, &c->File, nullptr);
        if (!NT_SUCCESS(status))
            return status;
        CONTAINER_HEADER header;
        ULONGLONG size;
        status = file_read(c->File, 0, &header, sizeof(header));
        if (NT_SUCCESS(status))
            status = file_size(c->File, &size);
        if (!NT_SUCCESS(status))
            return status;
        /* Tail repair can be interrupted between truncation and restoring the sparse size. */
        BOOLEAN trimmed = log->StreamType == TM_STREAM && c->LogicalId == lsn_container(log->NextBlock) &&
                          size >= lsn_offset(log->NextBlock) && !(size & (SECTOR - 1)) &&
                          size < log->ContainerSize;
        if (size != log->ContainerSize && (trimmed || (size == FIRST_BLOCK && container_is_free(log, c))) &&
            header.Signature == CONTAINER_SIGNATURE && header.Version == FORMAT_VERSION &&
            header.ContainerSize == log->ContainerSize && !memcmp(&header.Identity, &log->Identity, sizeof(GUID))) {
            status = file_set_size(c->File, log->ContainerSize);
            if (!NT_SUCCESS(status))
                return status;
            size = log->ContainerSize;
        }
        if (size != log->ContainerSize || header.Signature != CONTAINER_SIGNATURE ||
            header.Version != FORMAT_VERSION || header.ContainerSize != size ||
            memcmp(&header.Identity, &log->Identity, sizeof(GUID)))
            return STATUS_LOG_METADATA_CORRUPT;
        ULONG span = (sizeof(*entry) + entry->NameLength + 7) & ~7u;
        if (span > (SIZE_T)(end - at))
            return STATUS_LOG_METADATA_CORRUPT;
        at += span;
    }
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ blocks */

static BOOLEAN block_is_valid(const LOG *log, const BLOCK_HEADER *header, ULONGLONG lsn, ULONGLONG room)
{
    return header->Signature == BLOCK_SIGNATURE && header->Lsn == lsn && header->Length >= sizeof(*header) &&
           header->Length <= room && header->Records && header->Records <= BLOCK_RECORDS_MAX &&
           (log->StreamType != TM_STREAM ||
            (header->Records == 1 && header->Length <= sizeof(*header) + sizeof(RECORD_HEADER) + CLFS_JOURNAL_MAX_RECORD)) &&
           !memcmp(&header->Identity, &log->Identity, sizeof(GUID));
}

/* a block a container holds, in memory of the caller's allocator, checked whole. */
static NTSTATUS block_read(LOG *log, ULONGLONG lsn, void *(*allocate)(void *, SIZE_T), void (*release)(void *, void *),
                           void *context, UCHAR **out, ULONG *length)
{
    CONTAINER *c = container_by_id(log, lsn_container(lsn));
    ULONG offset = lsn_offset(lsn);
    if (!c || offset < FIRST_BLOCK || (ULONGLONG)offset + SECTOR > container_end(log))
        return STATUS_LOG_BLOCK_INVALID;
    UCHAR sector[SECTOR];
    NTSTATUS status = file_read(c->File, offset, sector, sizeof(sector));
    if (!NT_SUCCESS(status))
        return status == STATUS_END_OF_FILE ? STATUS_LOG_BLOCK_INVALID : status;
    BLOCK_HEADER *header = (BLOCK_HEADER *)sector;
    if (!block_is_valid(log, header, lsn, container_end(log) - offset))
        return STATUS_LOG_BLOCK_INVALID;
    ULONG size = header->Length;
    UCHAR *block = allocate(context, size);
    if (!block)
        return STATUS_INSUFFICIENT_RESOURCES;
    memcpy(block, sector, size < SECTOR ? size : SECTOR);
    if (size > SECTOR)
        status = file_read(c->File, (ULONGLONG)offset + SECTOR, block + SECTOR, size - SECTOR);
    if (NT_SUCCESS(status)) {
        header = (BLOCK_HEADER *)block;
        ULONG checksum = header->Checksum;
        header->Checksum = 0;
        if (crc32(0, block, size) != checksum)
            status = STATUS_LOG_BLOCK_INVALID;
        header->Checksum = checksum;
    } else if (status == STATUS_END_OF_FILE) {
        status = STATUS_LOG_BLOCK_INVALID;
    }
    if (!NT_SUCCESS(status)) {
        release(context, block);
        return status;
    }
    *out = block;
    *length = size;
    return STATUS_SUCCESS;
}

/* the record with an index in a block, nullptr when the block has none or is not sound there. */
static RECORD_HEADER *block_record(UCHAR *block, ULONG length, ULONG index)
{
    const BLOCK_HEADER *header = (const BLOCK_HEADER *)block;
    ULONG at = sizeof(*header);
    for (ULONG i = 0; i < header->Records; i++) {
        if (at > length || length - at < sizeof(RECORD_HEADER))
            return nullptr;
        RECORD_HEADER *record = (RECORD_HEADER *)(block + at);
        if (record->Length < sizeof(*record) || record->Length > length - at ||
            record->DataLength > record->Length - sizeof(*record))
            return nullptr;
        if (i == index)
            return record;
        at += (record->Length + 7) & ~7u;
    }
    return nullptr;
}

static void *pool_allocate(void *context, SIZE_T size)
{
    (void)context;
    return clfs_alloc(size);
}

static void pool_release(void *context, void *p)
{
    (void)context;
    clfs_free(p);
}

/* writes the open block where it belongs and starts the next one after it. */
static NTSTATUS block_close(LOG *log)
{
    if (!NT_SUCCESS(log->WriteError))
        return log->WriteError;
    if (!log->BlockOpen)
        return STATUS_SUCCESS;
    CONTAINER *c = container_by_id(log, lsn_container(log->NextBlock));
    if (!c)
        return STATUS_LOG_STATE_INVALID;
    ULONG padded = (log->BlockUsed + SECTOR - 1) & ~(SECTOR - 1);
    BLOCK_HEADER *header = (BLOCK_HEADER *)log->Block;
    memset(header, 0, sizeof(*header));
    header->Signature = BLOCK_SIGNATURE;
    header->Lsn = log->NextBlock;
    header->Sequence = log->NextSequence;
    header->Length = log->BlockUsed;
    header->Records = log->BlockRecords;
    header->Identity = log->Identity;
    header->Checksum = crc32(0, log->Block, log->BlockUsed);
    memset(log->Block + log->BlockUsed, 0, padded - log->BlockUsed);
    NTSTATUS status = file_write(c->File, lsn_offset(log->NextBlock), log->Block, padded);
    if (!NT_SUCCESS(status))
        return log->WriteError = status;
    c->Dirty = TRUE;
    log->NextSequence++;
    log->NextBlock = lsn_make(lsn_container(log->NextBlock), lsn_offset(log->NextBlock) + padded);
    log->BlockOpen = FALSE;
    return STATUS_SUCCESS;
}

/* everything appended so far reaches the disk. */
static NTSTATUS log_flush(LOG *log)
{
    NTSTATUS status = block_close(log);
    if (!NT_SUCCESS(status))
        return status;
    for (ULONG i = 0; i < log->ContainerCount; i++) {
        CONTAINER *c = &log->Containers[i];
        if (!c->Dirty)
            continue;
        status = file_flush(c->File);
        if (!NT_SUCCESS(status))
            return log->WriteError = status;
        c->Dirty = FALSE;
    }
    if (log->FlushedSequence == log->NextSequence)
        return STATUS_SUCCESS;
    log->FlushedLsn = log->NextBlock;
    log->FlushedSequence = log->NextSequence;
    status = base_write(log);
    if (!NT_SUCCESS(status))
        log->WriteError = status;
    return status;
}

/*
 * the log goes on in a free container, which becomes the next one in the order of the log. the base file says so
 * before anything is written there, and a log with no free container is full.
 */
static NTSTATUS log_next_container(LOG *log)
{
    CONTAINER *next = nullptr;
    for (ULONG i = 0; i < log->ContainerCount; i++) {
        CONTAINER *c = &log->Containers[i];
        if (!container_is_free(log, c))
            continue;
        if (!next || (next->LogicalId != CONTAINER_UNUSED && (c->LogicalId == CONTAINER_UNUSED ||
                                                               c->LogicalId < next->LogicalId)))
            next = c;
    }
    if (!next)
        return STATUS_LOG_FULL;
    NTSTATUS status = log_flush(log);
    if (!NT_SUCCESS(status))
        return status;
    ULONG previous = next->LogicalId;
    ULONGLONG position = log->NextBlock;
    if (lsn_container(position) >= CONTAINER_UNUSED - 1)
        return STATUS_LOG_FULL;
    if (previous != CONTAINER_UNUSED) {
        /* Previous contents are strictly below the durable base. Clear the reusable region
         * before publishing its new logical id. Retain the identity sector throughout. */
        status = file_set_size(next->File, FIRST_BLOCK);
        if (NT_SUCCESS(status))
            status = file_set_size(next->File, log->ContainerSize);
        if (NT_SUCCESS(status))
            status = file_flush(next->File);
        if (!NT_SUCCESS(status))
            return log->WriteError = status;
    }
    next->LogicalId = lsn_container(position) + 1;
    log->NextBlock = log->FlushedLsn = lsn_make(next->LogicalId, FIRST_BLOCK);
    status = base_write(log);
    if (!NT_SUCCESS(status)) {
        next->LogicalId = previous;
        log->NextBlock = log->FlushedLsn = position;
    }
    return status;
}

/* a block is opened for a first record of the given size, in a buffer as large as the area that appends asks. */
static NTSTATUS block_open(LOG *log, ULONG capacity, ULONG first)
{
    ULONGLONG whole = ((ULONGLONG)first + SECTOR - 1) & ~(ULONGLONG)(SECTOR - 1);
    if (!log->ContainerCount)
        return STATUS_LOG_FULL;
    if (FIRST_BLOCK + whole > container_end(log))
        return STATUS_BUFFER_TOO_SMALL;
    if (!container_by_id(log, lsn_container(log->NextBlock)) ||
        lsn_offset(log->NextBlock) + whole > container_end(log)) {
        NTSTATUS status = log_next_container(log);
        if (!NT_SUCCESS(status))
            return status;
    }
    ULONGLONG room = container_end(log) - lsn_offset(log->NextBlock);
    ULONG limit = capacity < room ? capacity : (ULONG)room;
    if (limit > log->BlockCapacity) {
        UCHAR *block = clfs_alloc(limit);
        if (!block)
            return STATUS_INSUFFICIENT_RESOURCES;
        clfs_free(log->Block);
        log->Block = block;
        log->BlockCapacity = limit;
    }
    log->BlockLimit = limit;
    log->BlockUsed = sizeof(BLOCK_HEADER);
    log->BlockRecords = 0;
    log->BlockOpen = TRUE;
    return STATUS_SUCCESS;
}

typedef struct _CLFS_WRITE_ENTRY {
    PVOID Buffer;
    ULONG ByteLength;
} CLFS_WRITE_ENTRY, *PCLFS_WRITE_ENTRY;

/* one record of the entries, each padded to the alignment, in the open block or a new one. */
static NTSTATUS log_append(LOG *log, ULONG capacity, const CLFS_WRITE_ENTRY *entries, ULONG count, ULONG alignment,
                           ULONG payload, UCHAR type, ULONGLONG undo_next, ULONGLONG previous, ULONGLONG *lsn)
{
    if (!NT_SUCCESS(log->WriteError))
        return log->WriteError;
    ULONG size = (ULONG)sizeof(RECORD_HEADER) + payload;
    ULONG padded = (size + 7) & ~7u;
    if (log->BlockOpen && (log->BlockRecords >= BLOCK_RECORDS_MAX || padded > log->BlockLimit - log->BlockUsed)) {
        NTSTATUS status = block_close(log);
        if (!NT_SUCCESS(status))
            return status;
    }
    if (!log->BlockOpen) {
        NTSTATUS status = block_open(log, capacity, (ULONG)sizeof(BLOCK_HEADER) + padded);
        if (!NT_SUCCESS(status))
            return status;
    }
    RECORD_HEADER *record = (RECORD_HEADER *)(log->Block + log->BlockUsed);
    memset(record, 0, sizeof(*record));
    record->Lsn = log->NextBlock | log->BlockRecords;
    record->UndoNext = undo_next;
    record->Previous = previous;
    record->Length = size;
    record->DataLength = payload;
    record->Type = type;
    UCHAR *at = (UCHAR *)(record + 1);
    for (ULONG i = 0; i < count; i++) {
        ULONG length = entries[i].ByteLength;
        ULONG aligned = (ULONG)(((ULONGLONG)length + alignment - 1) / alignment * alignment);
        if (length)
            memcpy(at, entries[i].Buffer, length);
        memset(at + length, 0, aligned - length);
        at += aligned;
    }
    memset(at, 0, padded - size);
    log->BlockUsed += padded;
    log->BlockRecords++;
    *lsn = record->Lsn;
    return STATUS_SUCCESS;
}

/*
 * the end of a log that was not closed in order: blocks are followed from the last position the base file knows for
 * as long as each is the one expected there, by its place, its serial number and its checksum. where a container has
 * no further block the search goes on in the one after it.
 */
static NTSTATUS unused_tail(LOG *log, ULONGLONG at)
{
    CONTAINER *c = container_by_id(log, lsn_container(at));
    if (!c)
        return log->ContainerCount ? STATUS_LOG_METADATA_CORRUPT : STATUS_SUCCESS;
    if (lsn_offset(at) == container_end(log))
        return STATUS_SUCCESS;
    if ((ULONGLONG)lsn_offset(at) + SECTOR > container_end(log))
        return STATUS_LOG_METADATA_CORRUPT;
    UCHAR sector[SECTOR], zero[SECTOR] = {};
    NTSTATUS status = file_read(c->File, lsn_offset(at), sector, sizeof(sector));
    if (!NT_SUCCESS(status))
        return status;
    if (!memcmp(sector, zero, sizeof(sector)))
        return STATUS_SUCCESS;
    /* Unrecognizable bytes cannot authorize a truncate. */
    return STATUS_LOG_BLOCK_INVALID;
}

static NTSTATUS replay_journal(LOG *log, CLFS_JOURNAL_VISITOR visit, PVOID context);

static NTSTATUS trim_journal_tail(LOG *log, ULONGLONG at)
{
    CONTAINER *c = container_by_id(log, lsn_container(at));
    if (!c || lsn_offset(at) < FIRST_BLOCK || lsn_offset(at) >= container_end(log))
        return STATUS_LOG_METADATA_CORRUPT;
    NTSTATUS status = file_set_size(c->File, lsn_offset(at));
    if (NT_SUCCESS(status))
        status = file_set_size(c->File, log->ContainerSize);
    if (NT_SUCCESS(status))
        status = file_flush(c->File);
    return status;
}

static NTSTATUS log_recover(LOG *log)
{
    ULONGLONG at = log->NextBlock, sequence = log->NextSequence;
    /* TM never writes restart records. A non-invalid restart LSN in its base
     * is a durable instruction to finish discarding the failed append. */
    if (log->StreamType == TM_STREAM && log->RestartLsn != LSN_INVALID) {
        if (log->RestartLsn != at)
            return STATUS_LOG_METADATA_CORRUPT;
        NTSTATUS status = replay_journal(log, nullptr, nullptr);
        if (NT_SUCCESS(status))
            status = trim_journal_tail(log, at);
        if (NT_SUCCESS(status)) {
            log->RestartLsn = LSN_INVALID;
            status = base_write(log);
        }
        return status;
    }
    for (;;) {
        UCHAR *block = nullptr;
        ULONG length = 0;
        NTSTATUS status = block_read(log, at, pool_allocate, pool_release, nullptr, &block, &length);
        if (NT_SUCCESS(status) && ((BLOCK_HEADER *)block)->Sequence != sequence) {
            clfs_free(block);
            if (log->StreamType == TM_STREAM)
                return STATUS_LOG_BLOCK_INVALID;
            status = STATUS_LOG_BLOCK_INVALID;
        }
        if (status == STATUS_LOG_BLOCK_INVALID) {
            status = unused_tail(log, at);
            if (status == STATUS_LOG_BLOCK_INVALID && log->StreamType == TM_STREAM) {
                /* A torn append may only be discarded beyond the checksummed checkpoint.
                 * Verify the complete prefix, including any valid block recovered after it. */
                log->NextBlock = at;
                log->NextSequence = sequence;
                status = replay_journal(log, nullptr, nullptr);
                if (!NT_SUCCESS(status))
                    return status;
                status = trim_journal_tail(log, at);
                if (!NT_SUCCESS(status))
                    return status;
                break;
            }
            if (!NT_SUCCESS(status))
                return status;
            ULONGLONG after = lsn_make(lsn_container(at) + 1, FIRST_BLOCK);
            if (lsn_offset(at) == FIRST_BLOCK || !container_by_id(log, lsn_container(after)))
                break;
            at = after;
            continue;
        }
        if (!NT_SUCCESS(status))
            return status;
        const BLOCK_HEADER *header = (const BLOCK_HEADER *)block;
        for (ULONG i = 0; i < header->Records; i++) {
            const RECORD_HEADER *record = block_record(block, length, i);
            if (!record || record->Lsn != (at | i) ||
                (record->Type != CLFS_RECORD_DATA && record->Type != CLFS_RECORD_RESTART)) {
                clfs_free(block);
                return STATUS_LOG_BLOCK_INVALID;
            }
            if (record->Type == CLFS_RECORD_RESTART)
                log->RestartLsn = record->Lsn;
        }
        clfs_free(block);
        at = lsn_make(lsn_container(at), lsn_offset(at) + ((length + SECTOR - 1) & ~(SECTOR - 1)));
        sequence++;
    }
    log->NextBlock = log->FlushedLsn = at;
    log->NextSequence = log->FlushedSequence = sequence;
    return STATUS_SUCCESS;
}

static void log_destroy(LOG *log)
{
    log_free_containers(log);
    if (log->Base)
        ZwClose(log->Base);
    for (ULONG i = 0; i < CLFS_POLICY_COUNT; i++)
        clfs_free(log->Policies[i]);
    clfs_free(log->Block);
    clfs_free(log->Name.Buffer);
    ExDeleteResourceLite(&log->Lock);
    clfs_free(log);
}

static NTSTATUS load_metadata(LOG *log)
{
    NTSTATUS status;
    BASE_RECORD *first = nullptr, *second = nullptr;
    status = base_read_slot(log->Base, 0, &first);
    if (NT_SUCCESS(status))
        status = base_read_slot(log->Base, 1, &second);
    if (NT_SUCCESS(status) && first && second &&
        (memcmp(&first->Identity, &second->Identity, sizeof(GUID)) || first->Reserved != second->Reserved))
        status = STATUS_LOG_METADATA_CORRUPT;
    BASE_RECORD *record = first && (!second || first->Sequence > second->Sequence) ? first : second;
    if (NT_SUCCESS(status))
        status = record ? base_load(log, record) : STATUS_LOG_METADATA_CORRUPT;
    clfs_free(first);
    clfs_free(second);
    if (NT_SUCCESS(status))
        status = log_recover(log);
    return status;
}

/* opens or creates the log of a base file. the caller holds the lock of the list. */
static NTSTATUS log_open(PUNICODE_STRING name, ULONG disposition, ULONG stream, LOG **out, BOOLEAN *created)
{
    LOG *log = clfs_alloc(sizeof(*log));
    if (!log)
        return STATUS_INSUFFICIENT_RESOURCES;
    log->StreamType = stream;
    ExInitializeResourceLite(&log->Lock);
    InitializeListHead(&log->Clients);
    log->Name.Buffer = clfs_alloc(name->Length + sizeof(WCHAR));
    NTSTATUS status = log->Name.Buffer ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
    if (NT_SUCCESS(status)) {
        memcpy(log->Name.Buffer, name->Buffer, name->Length);
        log->Name.Length = name->Length;
        log->Name.MaximumLength = (USHORT)(name->Length + sizeof(WCHAR));
        status = file_open(&log->Name, disposition, &log->Base, created);
    }
    if (NT_SUCCESS(status) && *created) {
        status = MimeJournalRandom(&log->Identity, sizeof(log->Identity));
        log->BaseLsn = log->FlushedLsn = log->NextBlock = lsn_make(0, FIRST_BLOCK);
        log->RestartLsn = LSN_INVALID;
        if (NT_SUCCESS(status))
            status = base_write(log);
    } else if (NT_SUCCESS(status)) {
        status = load_metadata(log);
    }
    if (!NT_SUCCESS(status)) {
        log_destroy(log);
        return status;
    }
    *out = log;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ the device */

static NTSTATUS complete(PIRP irp, NTSTATUS status, ULONG_PTR information)
{
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = information;
    IofCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

static CCB *ccb_of(PFILE_OBJECT file)
{
    if (!file || !g_device || file->DeviceObject != g_device)
        return nullptr;
    CCB *ccb = file->FsContext2;
    return ccb && ccb->Signature == CCB_SIGNATURE ? ccb : nullptr;
}

/* the path of the base file of a log: its name, in the object namespace, with the extension of base files. */
static NTSTATUS base_file_name(PCUNICODE_STRING name, PUNICODE_STRING path)
{
    static const WCHAR prefix[] = L"\\??\\", extension[] = L".blf";
    BOOLEAN rooted = name->Length >= sizeof(WCHAR) && name->Buffer[0] == L'\\';
    ULONG length = name->Length + sizeof(extension) - sizeof(WCHAR) + (rooted ? 0 : sizeof(prefix) - sizeof(WCHAR));
    if (!name->Length || length + sizeof(WCHAR) > 0xFFFF)
        return STATUS_OBJECT_NAME_INVALID;
    for (ULONG i = 0; i < name->Length / sizeof(WCHAR); ++i)
        if (!name->Buffer[i])
            return STATUS_OBJECT_NAME_INVALID;
    if (!rooted && (name->Length < 3 * sizeof(WCHAR) || name->Buffer[1] != L':' || name->Buffer[2] != L'\\'))
        return STATUS_OBJECT_NAME_INVALID;
    path->Buffer = clfs_alloc(length + sizeof(WCHAR));
    if (!path->Buffer)
        return STATUS_INSUFFICIENT_RESOURCES;
    path->Length = 0;
    path->MaximumLength = (USHORT)(length + sizeof(WCHAR));
    if (!rooted)
        RtlAppendUnicodeToString(path, prefix);
    RtlAppendUnicodeStringToString(path, name);
    RtlAppendUnicodeToString(path, extension);
    return STATUS_SUCCESS;
}

static NTSTATUS clfs_create(PIRP irp, PIO_STACK_LOCATION stack)
{
    PFILE_OBJECT file = stack->FileObject;
    ULONG disposition = stack->Parameters.Create.Options >> 24;
    ACCESS_MASK access = stack->Parameters.Create.SecurityContext
                             ? stack->Parameters.Create.SecurityContext->DesiredAccess
                             : 0;
    /*
     * the files of a log are opened with the rights of the kernel, since nothing here opens a file with the rights
     * of its caller yet. a program would reach any directory through that, so only the kernel opens logs.
     */
    if (irp->RequestorMode != KernelMode || (stack->Flags & SL_FORCE_ACCESS_CHECK))
        return complete(irp, STATUS_ACCESS_DENIED, 0);
    if (file->RelatedFileObject || (stack->Parameters.Create.Options & FILE_DIRECTORY_FILE))
        return complete(irp, STATUS_INVALID_PARAMETER, 0);
    if (disposition != FILE_OPEN && disposition != FILE_CREATE && disposition != FILE_OPEN_IF)
        return complete(irp, STATUS_INVALID_PARAMETER, 0);
    UNICODE_STRING path;
    UNICODE_STRING requested = file->FileName;
    if (requested.Length >= 4 * sizeof(WCHAR) && requested.Buffer[0] == L'\\' && requested.Buffer[2] == L':') {
        ++requested.Buffer;
        requested.Length -= sizeof(WCHAR);
    }
    NTSTATUS status = base_file_name(&requested, &path);
    if (!NT_SUCCESS(status))
        return complete(irp, status, 0);
    CCB *ccb = clfs_alloc(sizeof(*ccb));
    if (!ccb) {
        clfs_free(path.Buffer);
        return complete(irp, STATUS_INSUFFICIENT_RESOURCES, 0);
    }
    LOG *log = nullptr;
    BOOLEAN created = FALSE;
    KeEnterCriticalRegion();
    ExAcquireResourceExclusiveLite(&g_lock, TRUE);
    for (PLIST_ENTRY e = g_logs.Flink; e != &g_logs; e = e->Flink) {
        LOG *known = CONTAINING_RECORD(e, LOG, Link);
        if (!known->Deleted && RtlEqualUnicodeString(&known->Name, &path, TRUE)) {
            log = known;
            break;
        }
    }
    if (log && disposition == FILE_CREATE) {
        status = STATUS_OBJECT_NAME_COLLISION;
    } else if (!log) {
        status = log_open(&path, disposition, 0, &log, &created);
        if (NT_SUCCESS(status))
            InsertTailList(&g_logs, &log->Link);
    }
    if (NT_SUCCESS(status)) {
        ACCESS_MASK desired = access;
        if (access & (GENERIC_READ | GENERIC_ALL | MAXIMUM_ALLOWED))
            desired |= FILE_READ_DATA;
        if (access & (GENERIC_WRITE | GENERIC_ALL | MAXIMUM_ALLOWED))
            desired |= FILE_WRITE_DATA;
        if (access & (GENERIC_ALL | MAXIMUM_ALLOWED))
            desired |= DELETE;
        status = IoCheckShareAccess(desired, stack->Parameters.Create.ShareAccess, file, &log->Share, TRUE);
        if (NT_SUCCESS(status))
            ++log->References;
    }
    ExReleaseResourceLite(&g_lock);
    KeLeaveCriticalRegion();
    clfs_free(path.Buffer);
    if (!NT_SUCCESS(status)) {
        clfs_free(ccb);
        return complete(irp, status, 0);
    }
    ccb->Signature = CCB_SIGNATURE;
    ccb->Log = log;
    ACCESS_MASK all = GENERIC_ALL | MAXIMUM_ALLOWED;
    ccb->CanRead = (access & (all | GENERIC_READ | FILE_READ_DATA | FILE_READ_ATTRIBUTES)) != 0;
    ccb->CanWrite = (access & (all | GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA)) != 0;
    ccb->CanDelete = (access & (all | DELETE)) != 0;
    file->FsContext = log;
    file->FsContext2 = ccb;
    return complete(irp, STATUS_SUCCESS, created ? FILE_CREATED : FILE_OPENED);
}

static void clfs_close(PFILE_OBJECT file)
{
    CCB *ccb = ccb_of(file);
    if (!ccb)
        return;
    LOG *log = ccb->Log;
    file->FsContext = file->FsContext2 = nullptr;
    ccb->Signature = 0;
    clfs_free(ccb);
    KeEnterCriticalRegion();
    ExAcquireResourceExclusiveLite(&g_lock, TRUE);
    IoRemoveShareAccess(file, &log->Share);
    BOOLEAN last = --log->References == 0;
    if (last)
        RemoveEntryList(&log->Link);
    ExReleaseResourceLite(&g_lock);
    KeLeaveCriticalRegion();
    if (!last)
        return;
    if (!log->Deleted && NT_SUCCESS(log_flush(log)))
        base_write(log);
    log_destroy(log);
}

static NTSTATUS NTAPI clfs_dispatch(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    switch (stack->MajorFunction) {
    case IRP_MJ_CREATE:
        return clfs_create(irp, stack);
    case IRP_MJ_CLEANUP: {
        CCB *ccb = ccb_of(stack->FileObject);
        if (ccb && !ccb->Log->Deleted) {
            log_lock(ccb->Log);
            NTSTATUS status = log_flush(ccb->Log);
            log_unlock(ccb->Log);
            return complete(irp, status, 0);
        }
        return complete(irp, STATUS_SUCCESS, 0);
    }
    case IRP_MJ_CLOSE:
        clfs_close(stack->FileObject);
        return complete(irp, STATUS_SUCCESS, 0);
    default:
        return complete(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    }
}

/* ------------------------------------------------------------------ log files */

/* splits a log name at the two colons that start the name of a stream. FALSE for a name with nothing before them. */
static BOOLEAN split_stream(PCUNICODE_STRING name, PUNICODE_STRING log, PUNICODE_STRING stream)
{
    ULONG count = name->Length / sizeof(WCHAR);
    *log = *name;
    stream->Buffer = nullptr;
    stream->Length = stream->MaximumLength = 0;
    for (ULONG i = 0; i + 1 < count; i++) {
        if (name->Buffer[i] != L':' || name->Buffer[i + 1] != L':')
            continue;
        log->Length = log->MaximumLength = (USHORT)(i * sizeof(WCHAR));
        stream->Buffer = name->Buffer + i + 2;
        stream->Length = stream->MaximumLength = (USHORT)((count - i - 2) * sizeof(WCHAR));
        break;
    }
    return log->Length != 0;
}

/*
 * a log is opened through the device the prefix LOG: names, as Windows does it, and the file object that results is
 * the log file object. the handle that keeps it stays with the object until ClfsCloseLogFileObject. logs of several
 * streams, named log::stream, are not there yet.
 */
NTSTATUS NTAPI ClfsCreateLogFile(PFILE_OBJECT *log_file, PUNICODE_STRING name, ACCESS_MASK access, ULONG share,
                                 PVOID security, ULONG disposition, ULONG options, ULONG attributes,
                                 ULONG log_options, PVOID context, ULONG context_size)
{
    static const WCHAR link[] = L"\\CLFS";
    if (!name || !name->Buffer || (name->Length & 1) || !log_file || (context != nullptr) != (context_size != 0))
        return STATUS_INVALID_PARAMETER;
    if (log_options & 0x40)
        return STATUS_NOT_SUPPORTED;
    ULONG flags = log_options;
    if (flags & 0x20)
        return STATUS_NOT_SUPPORTED;
    if ((flags & ~0x1000318u) || ((flags & 0x10) && (flags & 0x100)) ||
        ((flags & 0x100) && (!context || context_size < 0x18)))
        return STATUS_INVALID_PARAMETER;
    *log_file = nullptr;
    UNICODE_STRING log, stream, prefix, long_prefix, device;
    if (!split_stream(name, &log, &stream))
        return STATUS_OBJECT_NAME_INVALID;
    if (stream.Buffer || flags || context_size)
        return STATUS_NOT_SUPPORTED;
    RtlInitUnicodeString(&prefix, L"LOG:");
    RtlInitUnicodeString(&long_prefix, L"\\??\\LOG:");
    RtlInitUnicodeString(&device, L"\\CLFS");
    USHORT skip = RtlPrefixUnicodeString(&long_prefix, &log, TRUE) ? long_prefix.Length
                  : RtlPrefixUnicodeString(&prefix, &log, TRUE) ? prefix.Length
                                                                : 0;
    /* a name that starts at the device is opened as it is. any other is not the name of a log. */
    BOOLEAN direct = !skip && RtlPrefixUnicodeString(&device, &log, TRUE) &&
                     log.Length > device.Length && log.Buffer[device.Length / sizeof(WCHAR)] == L'\\';
    if (!skip && !direct)
        return STATUS_OBJECT_NAME_INVALID;
    clfs_initialize();
    UNICODE_STRING path;
    BOOLEAN separator = skip && log.Length > skip && log.Buffer[skip / sizeof(WCHAR)] != L'\\';
    ULONG length = (direct ? 0 : sizeof(link) - sizeof(WCHAR)) + log.Length - skip + separator * sizeof(WCHAR);
    if (length + sizeof(WCHAR) > 0xFFFF)
        return STATUS_OBJECT_NAME_INVALID;
    path.Buffer = clfs_alloc(length + sizeof(WCHAR));
    if (!path.Buffer)
        return STATUS_INSUFFICIENT_RESOURCES;
    path.Length = 0;
    path.MaximumLength = (USHORT)(length + sizeof(WCHAR));
    if (!direct)
        RtlAppendUnicodeToString(&path, link);
    if (separator)
        RtlAppendUnicodeToString(&path, L"\\");
    UNICODE_STRING rest = {(USHORT)(log.Length - skip), (USHORT)(log.Length - skip), log.Buffer + skip / sizeof(WCHAR)};
    RtlAppendUnicodeStringToString(&path, &rest);

    OBJECT_ATTRIBUTES object;
    IO_STATUS_BLOCK iosb = {};
    HANDLE handle = nullptr;
    InitializeObjectAttributes(&object, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, nullptr, security);
    NTSTATUS status = ZwCreateFile(&handle, access, &object, &iosb, nullptr, attributes | 0x180, share, disposition,
                                   options | FILE_NON_DIRECTORY_FILE | 0x8000, nullptr, 0);
    clfs_free(path.Buffer);
    if (!NT_SUCCESS(status))
        return status;
    PFILE_OBJECT file = nullptr;
    status = ObReferenceObjectByHandle(handle, access, nullptr, KernelMode, (PVOID *)&file, nullptr);
    if (!NT_SUCCESS(status)) {
        ZwClose(handle);
        return status;
    }
    ObfDereferenceObject(file);
    CCB *ccb = ccb_of(file);
    if (!ccb) {
        ZwClose(handle);
        return STATUS_OBJECT_NAME_INVALID;
    }
    ccb->Handle = handle;
    *log_file = file;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI ClfsCloseLogFileObject(PFILE_OBJECT log_file)
{
    CCB *ccb = ccb_of(log_file);
    if (!ccb)
        return STATUS_INVALID_PARAMETER;
    KeEnterCriticalRegion();
    HANDLE handle = __atomic_exchange_n(&ccb->Handle, nullptr, __ATOMIC_SEQ_CST);
    NTSTATUS status = STATUS_INVALID_HANDLE;
    if (handle) {
        LOG *log = ccb->Log;
        log_lock(log);
        status = log->Deleted ? STATUS_SUCCESS : log_flush(log);
        log_unlock(log);
        NTSTATUS closed = ZwClose(handle);
        if (NT_SUCCESS(status))
            status = closed;
    }
    KeLeaveCriticalRegion();
    return status;
}

/* the base file and the containers go away with their last handles. the log takes no further work. */
NTSTATUS NTAPI ClfsDeleteLogByPointer(PFILE_OBJECT log_file)
{
    if (!log_file)
        return STATUS_INVALID_PARAMETER;
    CCB *ccb = ccb_of(log_file);
    if (!ccb)
        return STATUS_INVALID_PARAMETER;
    if (!ccb->CanDelete)
        return STATUS_ACCESS_DENIED;
    LOG *log = ccb->Log;
    log_lock(log);
    NTSTATUS status = file_delete(log->Base);
    if (NT_SUCCESS(status)) {
        log->Deleted = TRUE;
        log->BlockOpen = FALSE;
        for (ULONG i = 0; i < log->ContainerCount; ++i) {
            NTSTATUS removed = file_delete(log->Containers[i].File);
            if (!NT_SUCCESS(removed) && NT_SUCCESS(status))
                status = removed;
        }
    }
    log_unlock(log);
    return status;
}

/* a container name is a path of its own, or one in the directory of the base file when it starts with %BLF%. */
static NTSTATUS container_path(const LOG *log, PCUNICODE_STRING name, PUNICODE_STRING path)
{
    static const WCHAR token[] = L"%BLF%", dos[] = L"\\??\\";
    UNICODE_STRING marker, rest = *name, front = {};
    RtlInitUnicodeString(&marker, token);
    if (RtlPrefixUnicodeString(&marker, name, TRUE)) {
        ULONG directory = log->Name.Length / sizeof(WCHAR);
        while (directory && log->Name.Buffer[directory - 1] != L'\\')
            directory--;
        front.Buffer = log->Name.Buffer;
        front.Length = front.MaximumLength = (USHORT)(directory * sizeof(WCHAR));
        rest.Buffer += marker.Length / sizeof(WCHAR);
        rest.Length -= marker.Length;
        while (rest.Length && rest.Buffer[0] == L'\\') {
            rest.Buffer++;
            rest.Length -= sizeof(WCHAR);
        }
    } else if (name->Length && name->Buffer[0] != L'\\') {
        RtlInitUnicodeString(&front, dos);
    }
    ULONG length = front.Length + rest.Length;
    if (!rest.Length || length + sizeof(WCHAR) > 0xFFFF)
        return STATUS_OBJECT_NAME_INVALID;
    path->Buffer = clfs_alloc(length + sizeof(WCHAR));
    if (!path->Buffer)
        return STATUS_INSUFFICIENT_RESOURCES;
    path->Length = 0;
    path->MaximumLength = (USHORT)(length + sizeof(WCHAR));
    RtlAppendUnicodeStringToString(path, &front);
    RtlAppendUnicodeStringToString(path, &rest);
    return STATUS_SUCCESS;
}

/*
 * the first container sets the size of all, rounded up to 512 KB and at most 4 GB. a later one may name no size, or
 * that size or a larger one, and is told the size it got, which is that of the first.
 */
static NTSTATUS log_add_container(LOG *log, PULONGLONG size, PCUNICODE_STRING name)
{
    if (log->Deleted || !NT_SUCCESS(log->WriteError))
        return STATUS_LOG_STATE_INVALID;
    ULONGLONG rounded = size ? (*size + 0x7FFFF) & ~0x7FFFFull : 0;
    ULONGLONG container_size = log->ContainerSize;
    if (container_size) {
        if (size && container_size > rounded)
            return STATUS_INVALID_PARAMETER;
    } else {
        if (!size || !*size || rounded > 0x100000000ull || rounded < *size)
            return STATUS_INVALID_PARAMETER;
        container_size = rounded;
    }
    if (log->ContainerCount >= MAX_CONTAINERS)
        return STATUS_LOG_CONTAINER_LIMIT_EXCEEDED;
    UNICODE_STRING path;
    NTSTATUS status = container_path(log, name, &path);
    if (!NT_SUCCESS(status))
        return status;
    for (ULONG i = 0; i < log->ContainerCount; i++) {
        if (RtlEqualUnicodeString(&log->Containers[i].Name, &path, TRUE)) {
            clfs_free(path.Buffer);
            return STATUS_OBJECT_NAME_COLLISION;
        }
    }
    status = log_reserve_containers(log, log->ContainerCount + 1);
    HANDLE file = nullptr;
    /* a container is a new file: Windows creates it and fails on a name that is taken, whatever the file is. */
    if (NT_SUCCESS(status))
        status = file_open(&path, FILE_CREATE, &file, nullptr);
    if (!NT_SUCCESS(status)) {
        clfs_free(path.Buffer);
        return status;
    }
    CONTAINER_HEADER header = {};
    UCHAR sector[SECTOR] = {};
    header.Signature = CONTAINER_SIGNATURE;
    header.Version = FORMAT_VERSION;
    header.Identity = log->Identity;
    header.ContainerSize = container_size;
    memcpy(sector, &header, sizeof(header));
    status = file_set_size(file, container_size);
    if (NT_SUCCESS(status))
        status = file_write(file, 0, sector, sizeof(sector));
    if (NT_SUCCESS(status))
        status = file_flush(file);
    if (NT_SUCCESS(status)) {
        ULONGLONG previous = log->ContainerSize;
        CONTAINER *c = &log->Containers[log->ContainerCount++];
        memset(c, 0, sizeof(*c));
        c->File = file;
        c->Name = path;
        /* the first container is the one the log starts in. */
        c->LogicalId = log->ContainerCount == 1 ? lsn_container(log->NextBlock) : CONTAINER_UNUSED;
        log->ContainerSize = container_size;
        status = base_write(log);
        if (!NT_SUCCESS(status)) {
            log->ContainerCount--;
            log->ContainerSize = previous;
        }
    }
    if (!NT_SUCCESS(status)) {
        if (NT_SUCCESS(log->WriteError))
            file_delete(file);
        ZwClose(file);
        clfs_free(path.Buffer);
        return status;
    }
    if (size)
        *size = container_size;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI ClfsAddLogContainer(PFILE_OBJECT log_file, PULONGLONG size, PUNICODE_STRING name)
{
    if (!log_file || !name)
        return STATUS_INVALID_PARAMETER;
    CCB *ccb = ccb_of(log_file);
    if (!ccb)
        return STATUS_INVALID_PARAMETER;
    if (!ccb->CanWrite)
        return STATUS_ACCESS_DENIED;
    log_lock(ccb->Log);
    NTSTATUS status = log_add_container(ccb->Log, size, name);
    log_unlock(ccb->Log);
    return status;
}

typedef struct _CLFS_INFORMATION {
    LONGLONG TotalAvailable;
    LONGLONG CurrentAvailable;
    LONGLONG TotalReservation;
    ULONGLONG BaseFileSize;
    ULONGLONG ContainerSize;
    ULONG TotalContainers;
    ULONG FreeContainers;
    ULONG TotalClients;
    ULONG Attributes;
    ULONG FlushThreshold;
    ULONG SectorSize;
    CLFS_LSN MinArchiveTailLsn;
    CLFS_LSN BaseLsn;
    CLFS_LSN LastFlushedLsn;
    CLFS_LSN LastLsn;
    CLFS_LSN RestartLsn;
    GUID Identity;
} CLFS_INFORMATION, *PCLFS_INFORMATION;
MIME_STATIC_ASSERT(sizeof(CLFS_INFORMATION) == 0x78, "CLFS_INFORMATION");

static NTSTATUS log_information(LOG *log, PCLFS_INFORMATION info)
{
    LONGLONG available = log_available(log) - log->Reserved;
    ULONGLONG base_size = 0;
    memset(info, 0, sizeof(*info));
    NTSTATUS status = log->Deleted ? STATUS_LOG_STATE_INVALID : file_size(log->Base, &base_size);
    if (!NT_SUCCESS(status))
        return status;
    info->TotalAvailable = (LONGLONG)(log->ContainerCount * log->ContainerSize);
    info->CurrentAvailable = available > 0 ? available : 0;
    info->TotalReservation = log->Reserved;
    info->BaseFileSize = base_size;
    info->ContainerSize = log->ContainerSize;
    info->TotalContainers = log->ContainerCount;
    for (ULONG i = 0; i < log->ContainerCount; i++)
        info->FreeContainers += container_is_free(log, &log->Containers[i]);
    info->TotalClients = 1;
    info->Attributes = FILE_ATTRIBUTE_NORMAL;
    info->SectorSize = SECTOR;
    info->MinArchiveTailLsn.Value = LSN_INVALID;
    info->BaseLsn.Value = log->BaseLsn;
    info->LastFlushedLsn.Value = log->FlushedLsn;
    info->LastLsn.Value = log_last_lsn(log);
    info->RestartLsn.Value = log->RestartLsn;
    info->Identity = log->Identity;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI ClfsGetLogFileInformation(PFILE_OBJECT log_file, PCLFS_INFORMATION info, PULONG size)
{
    if (!log_file || !size)
        return STATUS_INVALID_PARAMETER;
    if (!*size)
        return STATUS_INVALID_BUFFER_SIZE;
    if (!info)
        return STATUS_INVALID_USER_BUFFER;
    CCB *ccb = ccb_of(log_file);
    if (!ccb)
        return STATUS_INVALID_PARAMETER;
    if (!ccb->CanRead)
        return STATUS_ACCESS_DENIED;
    if (*size < sizeof(*info)) {
        *size = sizeof(*info);
        return STATUS_BUFFER_OVERFLOW;
    }
    log_lock(ccb->Log);
    NTSTATUS status = log_information(ccb->Log, info);
    log_unlock(ccb->Log);
    *size = sizeof(*info);
    return status;
}

/* ------------------------------------------------------------------ marshalling areas */

typedef PVOID(NTAPI *CLFS_ALLOCATE)(POOL_TYPE type, SIZE_T size, ULONG tag);
typedef void(NTAPI *CLFS_FREE)(PVOID buffer);

#define AREA_SIGNATURE 0xC1FDF00A
#define CURSOR_SIGNATURE 0xC1FDF011
#define NON_PAGED_POOL_NX 512

typedef struct AREA {
    ULONG Signature;
    ULONG Size;
    LONG References;
    PFILE_OBJECT File;
    LOG *Log;
    POOL_TYPE PoolType;
    CLFS_ALLOCATE Allocate;
    CLFS_FREE Free;
    /* the longest record, and the block that takes it with the overhead of Windows around it. */
    ULONG BufferSize;
    ULONG BlockSize;
    ULONG MaxWrite;
    ULONG MaxRead;
    LONG Readers;
    BOOLEAN Deleted;
    /* the log file object was opened to write. */
    BOOLEAN CanWrite;
    /* what the area holds back in the log: records it announced, and one block for a restart area. */
    ULONG ReservedRecords;
    LONGLONG ReservedBytes;
    LONGLONG RestartReserve;
} AREA;

typedef struct CURSOR {
    ULONG Signature;
    ULONG Size;
    AREA *Area;
    ULONG Mode;
    BOOLEAN Restart;
    BOOLEAN Failed;
    UCHAR *Block;
    ULONG BlockLength;
    /* the block was still open when it was copied: it may have more records by now. */
    BOOLEAN Partial;
    RECORD_HEADER *Record;
} CURSOR;

enum { CONTEXT_UNDO_NEXT = 1, CONTEXT_PREVIOUS = 2, CONTEXT_FORWARD = 3 };

static AREA *area_of(PVOID context)
{
    AREA *area = context;
    return area->Signature == AREA_SIGNATURE && area->Size == sizeof(*area) ? area : nullptr;
}

static void *area_allocate(void *context, SIZE_T size)
{
    AREA *area = context;
    return area->Allocate ? area->Allocate(area->PoolType, size, CLFS_TAG) : clfs_alloc(size);
}

static void area_release(void *context, void *p)
{
    AREA *area = context;
    if (!p)
        return;
    if (area->Free)
        area->Free(p);
    else
        clfs_free(p);
}

static void area_dereference(AREA *area)
{
    if (__atomic_sub_fetch(&area->References, 1, __ATOMIC_SEQ_CST))
        return;
    PFILE_OBJECT file = area->File;
    area->Signature = 0;
    clfs_free(area);
    ObfDereferenceObject(file);
}

/*
 * what a record of a size takes of a log on Windows: its header and that of a block, the two bytes each sector gives
 * up for its signature, rounded to sectors. reservations are counted in these. CalculateReservationForRecord of
 * CLFS 26300.
 */
static NTSTATUS record_reservation(const AREA *area, ULONGLONG size, ULONGLONG *reservation)
{
    ULONGLONG padded = (size + 7) & ~7ull;
    if (padded >= 0xFFFFFFFFFFFFFF68ull)
        return STATUS_INTEGER_OVERFLOW;
    ULONGLONG bytes = padded + 152;
    if (bytes >> 32)
        return STATUS_LOG_RESERVATION_INVALID;
    ULONG sectors = (ULONG)bytes / 510 + ((ULONG)bytes % 510 != 0);
    ULONGLONG with_fixups = bytes + ((2 * sectors + 7) & ~7u);
    ULONGLONG rounded = (with_fixups + SECTOR - 1) & ~(ULONGLONG)(SECTOR - 1);
    if (rounded >> 32 || rounded > area->BlockSize)
        return STATUS_LOG_RESERVATION_INVALID;
    *reservation = rounded;
    return STATUS_SUCCESS;
}

/* the bytes an announcement names: a negative one gives them up. */
static ULONGLONG reservation_size(LONGLONG size)
{
    return size > 0 ? (ULONGLONG)size : 0 - (ULONGLONG)size;
}

static NTSTATUS create_marshalling_area(PFILE_OBJECT log_file, POOL_TYPE pool_type, CLFS_ALLOCATE allocate,
                                        CLFS_FREE release, ULONG buffer_size, ULONG max_write, ULONG max_read,
                                        PVOID *context)
{
    if ((!max_read && !max_write) || !context)
        return STATUS_INVALID_PARAMETER;
    *context = nullptr;
    if ((allocate != nullptr) != (release != nullptr))
        return STATUS_INVALID_PARAMETER;
    if (buffer_size < SECTOR)
        return STATUS_BUFFER_TOO_SMALL;
    if (buffer_size & (SECTOR - 1))
        return STATUS_INVALID_USER_BUFFER;
    CCB *ccb = ccb_of(log_file);
    if (!ccb)
        return STATUS_INVALID_PARAMETER;
    if (!ccb->CanRead)
        return STATUS_ACCESS_DENIED;
    AREA *area = clfs_alloc(sizeof(*area));
    if (!area)
        return STATUS_INSUFFICIENT_RESOURCES;
    LOG *log = ccb->Log;
    /* the block of Windows for this buffer: 152 bytes of headers, the sector signatures, whole sectors. */
    ULONGLONG block = (ULONGLONG)buffer_size + 152;
    block = (block + SECTOR - 1) & ~(ULONGLONG)(SECTOR - 1);
    block = (ULONGLONG)buffer_size + 2 * ((block >> 9) + 76);
    block = (block + SECTOR - 1) & ~(ULONGLONG)(SECTOR - 1);
    NTSTATUS status = STATUS_SUCCESS;
    log_lock(log);
    if (log->Deleted)
        status = STATUS_LOG_STATE_INVALID;
    else if (!log->ContainerCount)
        status = STATUS_LOG_NOT_ENOUGH_CONTAINERS;
    else if (block + 40 > 0xFFFFFFFFull)
        status = STATUS_INVALID_BUFFER_SIZE;
    else if (pool_type != NonPagedPool && pool_type != PagedPool && pool_type != NON_PAGED_POOL_NX)
        status = STATUS_INVALID_PARAMETER;
    if (NT_SUCCESS(status)) {
        area->Signature = AREA_SIGNATURE;
        area->Size = sizeof(*area);
        area->References = 1;
        area->File = log_file;
        area->Log = log;
        area->PoolType = pool_type == NonPagedPool ? NON_PAGED_POOL_NX : pool_type;
        area->Allocate = allocate;
        area->Free = release;
        area->BufferSize = buffer_size;
        area->BlockSize = (ULONG)block;
        area->MaxWrite = max_write;
        area->MaxRead = max_read;
        area->CanWrite = ccb->CanWrite;
        /*
         * an area that writes holds room back so that a restart area always fits: the buffer, the 152 bytes of
         * headers and 983 more, in whole sectors. a full log gives none, nor does one that may not be written.
         */
        LONGLONG restart = (LONGLONG)(((ULONGLONG)buffer_size + 152 + 983 + SECTOR - 1) & ~(ULONGLONG)(SECTOR - 1));
        if (max_write && ccb->CanWrite && log_available(log) - log->Reserved >= restart) {
            area->RestartReserve = restart;
            log->Reserved += restart;
        }
        ObfReferenceObject(log_file);
    }
    log_unlock(log);
    if (!NT_SUCCESS(status)) {
        clfs_free(area);
        return status;
    }
    *context = area;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI ClfsCreateMarshallingArea(PFILE_OBJECT log_file, POOL_TYPE pool_type, CLFS_ALLOCATE allocate,
                                         CLFS_FREE release, ULONG buffer_size, ULONG max_write, ULONG max_read,
                                         PVOID *context)
{
    return create_marshalling_area(log_file, pool_type, allocate, release, buffer_size, max_write, max_read, context);
}

/* what the area appended is flushed and what it held back is given up. read contexts keep the area until they end. */
NTSTATUS NTAPI ClfsDeleteMarshallingArea(PVOID context)
{
    AREA *area = context ? area_of(context) : nullptr;
    if (!area)
        return STATUS_INVALID_PARAMETER;
    LOG *log = area->Log;
    log_lock(log);
    NTSTATUS status = STATUS_SUCCESS;
    BOOLEAN first = !area->Deleted;
    if (first) {
        area->Deleted = TRUE;
        if (!log->Deleted && area->MaxWrite)
            status = log_flush(log);
        log->Reserved -= area->ReservedBytes + area->RestartReserve;
        area->ReservedBytes = area->RestartReserve = 0;
        area->ReservedRecords = 0;
    }
    log_unlock(log);
    if (first)
        area_dereference(area);
    return status;
}

/*
 * appends one record of the entries and changes what the area holds back: a positive size announces a record to come,
 * a negative one gives an announcement up, and the sizes come back as the log counts them. flag 4 takes the record
 * out of what was announced, flags 1 and 2 close the block and flush it.
 */
NTSTATUS NTAPI ClfsReserveAndAppendLogAligned(PVOID context, PCLFS_WRITE_ENTRY entries, ULONG count, ULONG alignment,
                                              PCLFS_LSN undo_next, PCLFS_LSN previous, ULONG reserve_count,
                                              PLONGLONG reservations, ULONG flags, PCLFS_LSN lsn)
{
    if (!context || flags != (flags & 7))
        return STATUS_INVALID_PARAMETER;
    if (count && !entries)
        return STATUS_INVALID_USER_BUFFER;
    if (lsn)
        lsn->Value = 0;
    if (reserve_count && (!reservations || (flags & 4)))
        return STATUS_INVALID_PARAMETER;
    if (!alignment)
        return STATUS_INVALID_PARAMETER;
    AREA *area = area_of(context);
    if (!area)
        return STATUS_INVALID_PARAMETER;
    if (!area->MaxWrite)
        return STATUS_LOG_BLOCKS_EXHAUSTED;
    LOG *log = area->Log;
    NTSTATUS status = STATUS_SUCCESS;
    log_lock(log);
    if (log->Deleted || area->Deleted) {
        log_unlock(log);
        return STATUS_LOG_STATE_INVALID;
    }
    if (!area->CanWrite) {
        log_unlock(log);
        return STATUS_ACCESS_DENIED;
    }
    /* what the announcements change, in records and in bytes. */
    LONGLONG delta_bytes = 0;
    LONGLONG delta_records = 0;
    for (ULONG i = 0; i < reserve_count && NT_SUCCESS(status); i++) {
        LONGLONG size = reservations[i];
        ULONGLONG rounded = 0;
        if (!size)
            status = STATUS_INVALID_PARAMETER;
        else
            status = record_reservation(area, reservation_size(size), &rounded);
        if (!NT_SUCCESS(status))
            break;
        if (__builtin_add_overflow(delta_bytes, size > 0 ? (LONGLONG)rounded : -(LONGLONG)rounded, &delta_bytes)) {
            status = STATUS_INTEGER_OVERFLOW;
            break;
        }
        delta_records += size > 0 ? 1 : -1;
    }
    LONGLONG records = (LONGLONG)area->ReservedRecords + delta_records;
    LONGLONG bytes = 0;
    if (__builtin_add_overflow(area->ReservedBytes, delta_bytes, &bytes) || records > 0xffffffffLL)
        status = STATUS_INTEGER_OVERFLOW;
    if (NT_SUCCESS(status) && records < 0)
        status = STATUS_LOG_RECORDS_RESERVED_INVALID;
    if (NT_SUCCESS(status) && bytes < 0)
        status = STATUS_LOG_SPACE_RESERVED_INVALID;
    if (NT_SUCCESS(status) && (bytes < (LONGLONG)SECTOR * records || (bytes > 0 && !records)))
        status = STATUS_LOG_RESERVATION_INVALID;

    ULONGLONG payload = 0, taken = 0;
    for (ULONG i = 0; i < count && NT_SUCCESS(status); i++) {
        if (entries[i].ByteLength && !entries[i].Buffer)
            status = STATUS_INVALID_USER_BUFFER;
        payload += ((ULONGLONG)entries[i].ByteLength + alignment - 1) / alignment * alignment;
        if (payload > area->BufferSize)
            status = STATUS_BUFFER_TOO_SMALL;
    }
    if (NT_SUCCESS(status) && count && payload > area->BufferSize)
        status = STATUS_BUFFER_TOO_SMALL;
    if (NT_SUCCESS(status) && count) {
        status = record_reservation(area, payload, &taken);
        if (status == STATUS_LOG_RESERVATION_INVALID)
            status = STATUS_BUFFER_TOO_SMALL;
    }
    if (NT_SUCCESS(status) && count && (flags & 4)) {
        if (!records)
            status = STATUS_LOG_RECORDS_RESERVED_INVALID;
        else if ((LONGLONG)taken > bytes)
            status = STATUS_LOG_SPACE_RESERVED_INVALID;
        else if (bytes - (LONGLONG)taken < (LONGLONG)SECTOR * (records - 1) ||
                 (bytes - (LONGLONG)taken > 0 && records == 1))
            status = STATUS_LOG_RESERVATION_INVALID;
        if (NT_SUCCESS(status)) {
            records--;
            bytes -= (LONGLONG)taken;
            taken = 0;
        }
    }
    /* the log keeps room for all that is held back: a record that was not announced may not take it. */
    LONGLONG held = 0;
    if (NT_SUCCESS(status) && __builtin_add_overflow(log->Reserved - area->ReservedBytes, bytes, &held))
        status = STATUS_INTEGER_OVERFLOW;
    if (NT_SUCCESS(status) && (bytes > area->ReservedBytes || taken) && log_available(log) - (LONGLONG)taken < held)
        status = STATUS_LOG_FULL;
    ULONGLONG appended = 0;
    if (NT_SUCCESS(status) && count)
        status = log_append(log, area->BlockSize, entries, count, alignment, (ULONG)payload, CLFS_RECORD_DATA,
                            undo_next ? undo_next->Value : LSN_INVALID, previous ? previous->Value : LSN_INVALID,
                            &appended);
    if (NT_SUCCESS(status)) {
        log->Reserved += bytes - area->ReservedBytes;
        area->ReservedBytes = bytes;
        area->ReservedRecords = (ULONG)records;
        for (ULONG i = 0; i < reserve_count; i++) {
            ULONGLONG rounded = 0;
            LONGLONG size = reservations[i];
            record_reservation(area, reservation_size(size), &rounded);
            reservations[i] = size > 0 ? (LONGLONG)rounded : -(LONGLONG)rounded;
        }
        if (flags & 2)
            status = log_flush(log);
        else if (flags & 1)
            status = block_close(log);
    }
    log_unlock(log);
    if (lsn && count)
        lsn->Value = appended;
    return status;
}

NTSTATUS NTAPI ClfsReserveAndAppendLog(PVOID context, PCLFS_WRITE_ENTRY entries, ULONG count, PCLFS_LSN undo_next,
                                       PCLFS_LSN previous, ULONG reserve_count, PLONGLONG reservations, ULONG flags,
                                       PCLFS_LSN lsn)
{
    return ClfsReserveAndAppendLogAligned(context, entries, count, 1, undo_next, previous, reserve_count, reservations,
                                          flags, lsn);
}

/* a null lsn flushes all there is. what comes back is the first lsn that is not on disk yet. */
NTSTATUS NTAPI ClfsFlushToLsn(PVOID context, PCLFS_LSN flush, PCLFS_LSN last_flushed)
{
    if (!context || !flush)
        return STATUS_INVALID_PARAMETER;
    AREA *area = area_of(context);
    if (!area || flush->Value == LSN_INVALID)
        return STATUS_INVALID_PARAMETER;
    /* an area that does not write has nothing to flush, and is told the null lsn. */
    if (last_flushed)
        last_flushed->Value = area->MaxWrite ? LSN_INVALID : 0;
    if (!area->MaxWrite)
        return STATUS_SUCCESS;
    LOG *log = area->Log;
    NTSTATUS status = STATUS_SUCCESS;
    log_lock(log);
    if (log->Deleted || !NT_SUCCESS(log->WriteError))
        status = STATUS_LOG_STATE_INVALID;
    else if (flush->Value && flush->Value >= log_last_lsn(log))
        status = STATUS_LOG_TAIL_INVALID;
    else if (!flush->Value || flush->Value >= log->FlushedLsn)
        status = log_flush(log);
    if (NT_SUCCESS(status) && last_flushed)
        last_flushed->Value = log->FlushedLsn;
    log_unlock(log);
    return status;
}

/* ------------------------------------------------------------------ reading */

static void cursor_drop_block(CURSOR *cursor)
{
    area_release(cursor->Area, cursor->Block);
    cursor->Block = nullptr;
    cursor->Record = nullptr;
    cursor->BlockLength = 0;
    cursor->Partial = FALSE;
}

/* the block of an lsn in the cursor: a copy of the open block, or the block a container holds. */
static NTSTATUS cursor_load_block(CURSOR *cursor, ULONGLONG lsn)
{
    LOG *log = cursor->Area->Log;
    ULONGLONG start = lsn_block(lsn);
    if (cursor->Block && !cursor->Partial && ((BLOCK_HEADER *)cursor->Block)->Lsn == start)
        return STATUS_SUCCESS;
    cursor_drop_block(cursor);
    if (lsn == LSN_INVALID || lsn < log->BaseLsn)
        return STATUS_LOG_START_OF_LOG;
    if (lsn >= log_last_lsn(log))
        return STATUS_END_OF_FILE;
    if (log->BlockOpen && start == log->NextBlock) {
        UCHAR *copy = area_allocate(cursor->Area, log->BlockUsed);
        if (!copy)
            return STATUS_INSUFFICIENT_RESOURCES;
        memcpy(copy, log->Block, log->BlockUsed);
        BLOCK_HEADER *header = (BLOCK_HEADER *)copy;
        memset(header, 0, sizeof(*header));
        header->Signature = BLOCK_SIGNATURE;
        header->Lsn = start;
        header->Length = log->BlockUsed;
        header->Records = log->BlockRecords;
        cursor->Block = copy;
        cursor->BlockLength = log->BlockUsed;
        cursor->Partial = TRUE;
        return STATUS_SUCCESS;
    }
    return block_read(log, start, area_allocate, area_release, cursor->Area, &cursor->Block, &cursor->BlockLength);
}

/* the record of exactly this lsn. */
static NTSTATUS cursor_seek(CURSOR *cursor, ULONGLONG lsn)
{
    NTSTATUS status = cursor_load_block(cursor, lsn);
    if (!NT_SUCCESS(status))
        return status;
    cursor->Record = block_record(cursor->Block, cursor->BlockLength, lsn_record(lsn));
    if (!cursor->Record)
        return STATUS_NOT_FOUND;
    /* a record that names another place than its own would send a reader around in circles. */
    if (cursor->Record->Lsn != lsn) {
        cursor->Record = nullptr;
        return STATUS_LOG_BLOCK_INVALID;
    }
    return STATUS_SUCCESS;
}

/* the record after the current one in the order they were appended, over block and container ends. */
static NTSTATUS cursor_forward(CURSOR *cursor)
{
    LOG *log = cursor->Area->Log;
    ULONGLONG lsn = cursor->Record->Lsn;
    ULONG index = lsn_record(lsn) + 1;
    if (cursor->Partial) {
        NTSTATUS status = cursor_seek(cursor, lsn);
        if (!NT_SUCCESS(status))
            return status;
    }
    if (index < ((BLOCK_HEADER *)cursor->Block)->Records)
        return cursor_seek(cursor, lsn_block(lsn) | index);
    if (log->BlockOpen && lsn_block(lsn) == log->NextBlock)
        return STATUS_END_OF_FILE;
    ULONGLONG next = lsn_make(lsn_container(lsn),
                              lsn_offset(lsn) + ((cursor->BlockLength + SECTOR - 1) & ~(SECTOR - 1)));
    for (;;) {
        if (next > log->NextBlock || (next == log->NextBlock && !log->BlockOpen))
            return STATUS_END_OF_FILE;
        NTSTATUS status = cursor_seek(cursor, next);
        if (status != STATUS_LOG_BLOCK_INVALID || !NT_SUCCESS(unused_tail(log, next)) || lsn_offset(next) == FIRST_BLOCK ||
            lsn_container(next) >= lsn_container(log->NextBlock))
            return status;
        next = lsn_make(lsn_container(next) + 1, FIRST_BLOCK);
    }
}

static NTSTATUS cursor_create(AREA *area, ULONG mode, BOOLEAN restart, CURSOR **out)
{
    if (!area->MaxRead || area->Readers >= (LONG)area->MaxRead)
        return STATUS_LOG_BLOCKS_EXHAUSTED;
    CURSOR *cursor = clfs_alloc(sizeof(*cursor));
    if (!cursor)
        return STATUS_INSUFFICIENT_RESOURCES;
    cursor->Signature = CURSOR_SIGNATURE;
    cursor->Size = sizeof(*cursor);
    cursor->Area = area;
    cursor->Mode = mode;
    cursor->Restart = restart;
    area->Readers++;
    __atomic_add_fetch(&area->References, 1, __ATOMIC_SEQ_CST);
    *out = cursor;
    return STATUS_SUCCESS;
}

/* called with the log locked. the area may go with its last cursor, so the caller unlocks through the log it kept. */
static void cursor_destroy(CURSOR *cursor)
{
    AREA *area = cursor->Area;
    cursor_drop_block(cursor);
    cursor->Signature = 0;
    clfs_free(cursor);
    area->Readers--;
}

static CURSOR *cursor_of(PVOID context)
{
    CURSOR *cursor = context;
    return cursor->Signature == CURSOR_SIGNATURE && cursor->Size == sizeof(*cursor) ? cursor : nullptr;
}

static void record_out(const RECORD_HEADER *record, PVOID *buffer, PULONG size, PUCHAR type, PCLFS_LSN undo_next,
                       PCLFS_LSN previous)
{
    *type = record->Type;
    undo_next->Value = record->UndoNext;
    previous->Value = record->Previous;
    *size = record->DataLength;
    *buffer = (PVOID)(record + 1);
}

NTSTATUS NTAPI ClfsReadLogRecord(PVOID context, PCLFS_LSN first, ULONG mode, PVOID *buffer, PULONG size, PUCHAR type,
                                 PCLFS_LSN undo_next, PCLFS_LSN previous, PVOID *read_context)
{
    if (!context || !first || !type || !undo_next || !previous || !buffer || !size || !read_context)
        return STATUS_INVALID_PARAMETER;
    undo_next->Value = 0;
    previous->Value = 0;
    *buffer = nullptr;
    *size = 0;
    *type = 0;
    *read_context = nullptr;
    AREA *area = area_of(context);
    if (!area)
        return STATUS_INVALID_PARAMETER;
    LOG *log = area->Log;
    log_lock(log);
    NTSTATUS status = STATUS_SUCCESS;
    CURSOR *cursor = nullptr;
    if (log->Deleted || area->Deleted)
        status = STATUS_LOG_STATE_INVALID;
    else if ((first->Value & 0xFFFFFFFF) >= log->ContainerSize || mode < CONTEXT_UNDO_NEXT || mode > CONTEXT_FORWARD)
        status = STATUS_INVALID_PARAMETER;
    if (NT_SUCCESS(status))
        status = cursor_create(area, mode, FALSE, &cursor);
    if (NT_SUCCESS(status)) {
        status = cursor_seek(cursor, first->Value);
        if (NT_SUCCESS(status)) {
            record_out(cursor->Record, buffer, size, type, undo_next, previous);
            *read_context = cursor;
        } else {
            cursor_destroy(cursor);
            log_unlock(log);
            area_dereference(area);
            return status;
        }
    }
    log_unlock(log);
    return status;
}

/*
 * the next record of a read context that has one of the types asked for: along the undo chain, along the chain of
 * previous records, or forward. a chain may start over from an lsn the caller gives.
 */
NTSTATUS NTAPI ClfsReadNextLogRecord(PVOID read_context, PVOID *buffer, PULONG size, PUCHAR type, PCLFS_LSN user,
                                     PCLFS_LSN undo_next, PCLFS_LSN previous, PCLFS_LSN lsn)
{
    if (!read_context || !type || !undo_next || !previous || !lsn || !buffer || !size)
        return STATUS_INVALID_PARAMETER;
    undo_next->Value = 0;
    previous->Value = 0;
    lsn->Value = 0;
    *buffer = nullptr;
    *size = 0;
    if (user && user->Value == LSN_INVALID)
        return STATUS_INVALID_PARAMETER;
    UCHAR filter = *type ? *type : CLFS_RECORD_DATA;
    if (filter != (filter & 0x3F) || !(filter & 3))
        return STATUS_INVALID_PARAMETER;
    CURSOR *cursor = cursor_of(read_context);
    if (!cursor)
        return STATUS_INVALID_PARAMETER;
    if (user && (cursor->Restart || cursor->Mode == CONTEXT_FORWARD))
        return STATUS_INVALID_PARAMETER;
    LOG *log = cursor->Area->Log;
    log_lock(log);
    NTSTATUS status = STATUS_SUCCESS;
    if (log->Deleted)
        status = STATUS_LOG_STATE_INVALID;
    else if (cursor->Failed || !cursor->Record)
        status = STATUS_LOG_READ_CONTEXT_INVALID;
    else if (user && user->Value > cursor->Record->Lsn)
        status = STATUS_INVALID_PARAMETER;
    BOOLEAN given = user != nullptr;
    ULONGLONG origin = NT_SUCCESS(status) ? cursor->Record->Lsn : LSN_INVALID;
    while (NT_SUCCESS(status)) {
        if (cursor->Mode == CONTEXT_FORWARD) {
            status = cursor_forward(cursor);
        } else {
            ULONGLONG target = given ? user->Value
                               : cursor->Mode == CONTEXT_UNDO_NEXT ? cursor->Record->UndoNext
                                                                    : cursor->Record->Previous;
            /* a chain leads back in the log. one that does not would never end. */
            if (target == LSN_INVALID)
                status = STATUS_LOG_START_OF_LOG;
            else if (!given && target >= cursor->Record->Lsn)
                status = STATUS_LOG_BLOCK_INVALID;
            else
                status = cursor_seek(cursor, target);
            given = FALSE;
        }
        if (NT_SUCCESS(status) && (cursor->Record->Type & filter))
            break;
    }
    if (NT_SUCCESS(status)) {
        record_out(cursor->Record, buffer, size, type, undo_next, previous);
        lsn->Value = cursor->Record->Lsn;
    } else if (origin != LSN_INVALID) {
        /* at either end of the log the context stays where it was. after any other failure it is read no further. */
        if ((status != STATUS_END_OF_FILE && status != STATUS_LOG_START_OF_LOG) ||
            !NT_SUCCESS(cursor_seek(cursor, origin)))
            cursor->Failed = TRUE;
    }
    log_unlock(log);
    return status;
}

NTSTATUS NTAPI ClfsTerminateReadLog(PVOID read_context)
{
    CURSOR *cursor = read_context ? cursor_of(read_context) : nullptr;
    if (!cursor)
        return STATUS_INVALID_PARAMETER;
    AREA *area = cursor->Area;
    LOG *log = area->Log;
    log_lock(log);
    cursor_destroy(cursor);
    log_unlock(log);
    area_dereference(area);
    return STATUS_SUCCESS;
}

/* the restart area written last. a log that has none says so with a status that is not an error. */
NTSTATUS NTAPI ClfsReadRestartArea(PVOID context, PVOID *buffer, PULONG size, PCLFS_LSN lsn, PVOID *read_context)
{
    if (!context || !buffer || !size || !lsn || !read_context)
        return STATUS_INVALID_PARAMETER;
    *buffer = nullptr;
    *size = 0;
    *read_context = nullptr;
    lsn->Value = 0;
    AREA *area = area_of(context);
    if (!area)
        return STATUS_INVALID_PARAMETER;
    LOG *log = area->Log;
    log_lock(log);
    NTSTATUS status = STATUS_SUCCESS;
    CURSOR *cursor = nullptr;
    lsn->Value = LSN_INVALID;
    if (log->Deleted || area->Deleted)
        status = STATUS_LOG_STATE_INVALID;
    else if (log->RestartLsn == LSN_INVALID || log->RestartLsn < log->BaseLsn)
        status = STATUS_LOG_NO_RESTART;
    else
        status = cursor_create(area, CONTEXT_PREVIOUS, TRUE, &cursor);
    if (cursor) {
        status = cursor_seek(cursor, log->RestartLsn);
        if (NT_SUCCESS(status) && !(cursor->Record->Type & CLFS_RECORD_RESTART))
            status = STATUS_LOG_RESTART_INVALID;
        if (NT_SUCCESS(status)) {
            lsn->Value = cursor->Record->Lsn;
            *buffer = (PVOID)(cursor->Record + 1);
            *size = cursor->Record->DataLength;
            *read_context = cursor;
        } else {
            if (status == STATUS_LOG_START_OF_LOG)
                status = STATUS_LOG_NO_RESTART;
            cursor_destroy(cursor);
            log_unlock(log);
            area_dereference(area);
            return status;
        }
    }
    log_unlock(log);
    return status;
}

/*
 * a restart area is a record of its own type, chained to the one before it, and is on disk when the call returns.
 * with a base lsn the log starts there from now on, which frees the containers below it. flag 4 writes the area out
 * of what the marshalling area announced.
 */
NTSTATUS NTAPI ClfsWriteRestartArea(PVOID context, PVOID buffer, ULONG size, PCLFS_LSN base, ULONG flags,
                                    PULONG written, PCLFS_LSN next)
{
    if (!context || (flags & ~4u) || (base && base->Value == LSN_INVALID) || !size)
        return STATUS_INVALID_PARAMETER;
    if (!buffer)
        return STATUS_INVALID_USER_BUFFER;
    AREA *area = area_of(context);
    if (!area)
        return STATUS_INVALID_PARAMETER;
    if (!area->MaxWrite)
        return STATUS_LOG_BLOCKS_EXHAUSTED;
    LOG *log = area->Log;
    log_lock(log);
    NTSTATUS status = STATUS_SUCCESS;
    ULONGLONG taken = 0, lsn = 0;
    if (log->Deleted || area->Deleted)
        status = STATUS_LOG_STATE_INVALID;
    else if (!area->CanWrite)
        status = STATUS_ACCESS_DENIED;
    else if (size > area->BufferSize)
        status = STATUS_BUFFER_TOO_SMALL;
    else if (base && (base->Value < log->BaseLsn || base->Value > log_last_lsn(log)))
        status = STATUS_LOG_TAIL_INVALID;
    if (NT_SUCCESS(status)) {
        status = record_reservation(area, size, &taken);
        if (status == STATUS_LOG_RESERVATION_INVALID)
            status = STATUS_BUFFER_TOO_SMALL;
    }
    LONGLONG bytes = area->ReservedBytes;
    ULONG records = area->ReservedRecords;
    if (NT_SUCCESS(status) && (flags & 4)) {
        if (!records)
            status = STATUS_LOG_RECORDS_RESERVED_INVALID;
        else if ((LONGLONG)taken > bytes)
            status = STATUS_LOG_SPACE_RESERVED_INVALID;
        if (NT_SUCCESS(status)) {
            records--;
            bytes -= (LONGLONG)taken;
        }
    } else if (NT_SUCCESS(status) &&
               log_available(log) - (LONGLONG)taken < log->Reserved - area->RestartReserve) {
        /* the block the area keeps back for its restart area is what this record may take. */
        status = STATUS_LOG_FULL;
    }
    if (NT_SUCCESS(status)) {
        CLFS_WRITE_ENTRY entry = {buffer, size};
        status = log_append(log, area->BlockSize, &entry, 1, 1, size, CLFS_RECORD_RESTART, LSN_INVALID,
                            log->RestartLsn, &lsn);
    }
    if (NT_SUCCESS(status)) {
        log->Reserved += bytes - area->ReservedBytes;
        area->ReservedBytes = bytes;
        area->ReservedRecords = records;
        status = log_flush(log);
    }
    if (NT_SUCCESS(status)) {
        log->RestartLsn = lsn;
        if (base)
            log->BaseLsn = base->Value;
        status = base_write(log);
        if (!NT_SUCCESS(status))
            log->WriteError = status;
    }
    log_unlock(log);
    if (NT_SUCCESS(status)) {
        if (written)
            *written = size;
        if (next)
            next->Value = lsn;
    }
    return status;
}

/* ------------------------------------------------------------------ management */

typedef struct _CLFS_MGMT_CLIENT_REGISTRATION {
    ULONG Version;
    PVOID AdvanceTailCallback;
    PVOID AdvanceTailCallbackData;
    PVOID LogGrowthCompleteCallback;
    PVOID LogGrowthCompleteCallbackData;
    PVOID LogUnpinnedCallback;
    PVOID LogUnpinnedCallbackData;
} CLFS_MGMT_CLIENT_REGISTRATION, *PCLFS_MGMT_CLIENT_REGISTRATION;
MIME_STATIC_ASSERT(sizeof(CLFS_MGMT_CLIENT_REGISTRATION) == 56, "CLFS_MGMT_CLIENT_REGISTRATION");

#define CLIENT_SIGNATURE 0xC1FDF012

typedef struct CLIENT {
    ULONG Signature;
    LIST_ENTRY Link;
    PFILE_OBJECT File;
    LOG *Log;
    CLFS_MGMT_CLIENT_REGISTRATION Registration;
} CLIENT;

/*
 * a managed client and the policies of its log are kept as given. nothing acts on them yet: the log does not grow or
 * shrink by itself, and the callbacks of a client are not called.
 */
NTSTATUS NTAPI ClfsMgmtRegisterManagedClient(PFILE_OBJECT log_file, PCLFS_MGMT_CLIENT_REGISTRATION registration,
                                             PVOID *cookie)
{
    if (!log_file || !registration || !cookie)
        return STATUS_INVALID_PARAMETER;
    CCB *ccb = ccb_of(log_file);
    if (!ccb)
        return STATUS_INVALID_PARAMETER;
    if (registration->Version != 1)
        return STATUS_NOT_SUPPORTED;
    CLIENT *client = clfs_alloc(sizeof(*client));
    if (!client)
        return STATUS_INSUFFICIENT_RESOURCES;
    client->Signature = CLIENT_SIGNATURE;
    client->File = log_file;
    client->Log = ccb->Log;
    client->Registration = *registration;
    ObfReferenceObject(log_file);
    log_lock(ccb->Log);
    InsertTailList(&ccb->Log->Clients, &client->Link);
    log_unlock(ccb->Log);
    *cookie = client;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI ClfsMgmtDeregisterManagedClient(PVOID cookie)
{
    CLIENT *client = cookie;
    if (!client || client->Signature != CLIENT_SIGNATURE)
        return STATUS_INVALID_PARAMETER;
    LOG *log = client->Log;
    PFILE_OBJECT file = client->File;
    log_lock(log);
    RemoveEntryList(&client->Link);
    /* the policies belong to the managed log, which is there for as long as a client is. */
    if (IsListEmpty(&log->Clients)) {
        for (ULONG i = 0; i < CLFS_POLICY_COUNT; i++) {
            clfs_free(log->Policies[i]);
            log->Policies[i] = nullptr;
        }
    }
    log_unlock(log);
    client->Signature = 0;
    clfs_free(client);
    ObfDereferenceObject(file);
    return STATUS_SUCCESS;
}

enum {
    POLICY_MAXIMUM_SIZE,
    POLICY_MINIMUM_SIZE,
    POLICY_NEW_CONTAINER_SIZE,
    POLICY_GROWTH_RATE,
    POLICY_LOG_TAIL,
    POLICY_AUTO_SHRINK,
    POLICY_AUTO_GROW,
    POLICY_NEW_CONTAINER_PREFIX,
    POLICY_NEW_CONTAINER_SUFFIX,
    POLICY_NEW_CONTAINER_EXTENSION,
};

/* CClfsManagedLog::ValidatePolicy of CLFS 26300. */
static NTSTATUS policy_validate(const CLFS_MGMT_POLICY *policy)
{
    ULONG first = policy->Parameters.Numbers.First, second = policy->Parameters.Numbers.Second;
    BOOLEAN invalid = FALSE;
    switch (policy->PolicyType) {
    case POLICY_MAXIMUM_SIZE:
    case POLICY_MINIMUM_SIZE:
        invalid = first < 2;
        break;
    case POLICY_GROWTH_RATE:
    case POLICY_LOG_TAIL:
        invalid = first && second;
        break;
    case POLICY_AUTO_SHRINK:
        invalid = first >= 100;
        break;
    case POLICY_AUTO_GROW:
        invalid = first > 1;
        break;
    case POLICY_NEW_CONTAINER_PREFIX:
    case POLICY_NEW_CONTAINER_EXTENSION:
        invalid = (first & 1) != 0;
        break;
    default:
        break;
    }
    return invalid ? STATUS_LOG_POLICY_INVALID : STATUS_SUCCESS;
}

NTSTATUS NTAPI ClfsMgmtInstallPolicy(PFILE_OBJECT log_file, PCLFS_MGMT_POLICY policy, ULONG length)
{
    if (!log_file)
        return STATUS_INVALID_PARAMETER_1;
    if (!policy)
        return STATUS_INVALID_PARAMETER_2;
    if (length < sizeof(*policy))
        return STATUS_INVALID_PARAMETER_3;
    CCB *ccb = ccb_of(log_file);
    if (!ccb)
        return STATUS_INVALID_PARAMETER_1;
    LOG *log = ccb->Log;
    log_lock(log);
    NTSTATUS status = STATUS_SUCCESS;
    ULONG type = policy->PolicyType, size = sizeof(*policy);
    if (IsListEmpty(&log->Clients))
        status = STATUS_NOT_FOUND;
    else if (policy->Version != 1)
        status = STATUS_INVALID_PARAMETER;
    else if (policy->PolicyFlags & 2)
        status = STATUS_NOT_SUPPORTED;
    else if ((policy->PolicyFlags & ~1u) || policy->LengthInBytes < sizeof(*policy) || type >= CLFS_POLICY_COUNT)
        status = STATUS_INVALID_PARAMETER;
    else if (log->Policies[type] && !(policy->PolicyFlags & 1))
        status = STATUS_LOG_POLICY_ALREADY_INSTALLED;
    if (NT_SUCCESS(status)) {
        if (type == POLICY_NEW_CONTAINER_PREFIX || type == POLICY_NEW_CONTAINER_EXTENSION)
            size = policy->Parameters.Text.LengthInBytes + 18;
        if (size > length)
            status = STATUS_INVALID_PARAMETER;
    }
    if (NT_SUCCESS(status)) {
        CLFS_MGMT_POLICY *copy = clfs_alloc(size < sizeof(*copy) ? sizeof(*copy) : size);
        if (!copy) {
            status = STATUS_INSUFFICIENT_RESOURCES;
        } else {
            memcpy(copy, policy, size);
            copy->LengthInBytes = size;
            status = policy_validate(copy);
            if (NT_SUCCESS(status)) {
                clfs_free(log->Policies[type]);
                log->Policies[type] = copy;
            } else {
                clfs_free(copy);
            }
        }
    }
    log_unlock(log);
    return status;
}

/* ------------------------------------------------------------------ the driver */

NTSTATUS NTAPI ClfsDllInitialize(PUNICODE_STRING registry)
{
    (void)registry;
    clfs_initialize();
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI ClfsDllUnload(void)
{
    return STATUS_SUCCESS;
}

/* the device of the logs, and the name LOG: that leads to it, as DriverEntry of CLFS 26300 makes them. */
NTSTATUS NTAPI ClfsDriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    (void)registry;
    clfs_initialize();
    if (!driver)
        return STATUS_INVALID_PARAMETER;
    if (g_device)
        return STATUS_IMAGE_ALREADY_LOADED;
    UNICODE_STRING name, link;
    PDEVICE_OBJECT device = nullptr;
    RtlInitUnicodeString(&name, L"\\clfs");
    RtlInitUnicodeString(&link, L"\\GLOBAL??\\LOG:");
    NTSTATUS status = IoCreateDevice(driver, 0, &name, FILE_DEVICE_DISK_FILE_SYSTEM, 0, FALSE, &device);
    if (!NT_SUCCESS(status))
        return status;
    driver->MajorFunction[IRP_MJ_CREATE] = clfs_dispatch;
    driver->MajorFunction[IRP_MJ_CLEANUP] = clfs_dispatch;
    driver->MajorFunction[IRP_MJ_CLOSE] = clfs_dispatch;
    status = IoCreateSymbolicLink(&link, &name);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(device);
        return status;
    }
    g_device = device;
    device->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

/* Private TM stream. Exclusive underlying file handles fence writers across reopen and replay. */
NTSTATUS NTAPI MimeClfsOpenJournal(PCUNICODE_STRING name, BOOLEAN create, GUID *identity, PVOID *journal)
{
    if (!name || !name->Buffer || !name->Length || (name->Length & 1) || !identity || !journal)
        return STATUS_INVALID_PARAMETER;
    UNICODE_STRING path;
    NTSTATUS status = base_file_name(name, &path);
    if (!NT_SUCCESS(status))
        return status;
    BOOLEAN created;
    LOG *log;
    status = log_open(&path, create ? FILE_OPEN_IF : FILE_OPEN, TM_STREAM, &log, &created);
    clfs_free(path.Buffer);
    if (NT_SUCCESS(status)) {
        /* A previous process can lose its flush acknowledgement. Stabilize what we
         * just scanned before treating any recovered decision as durable. */
        for (ULONG i = 0; NT_SUCCESS(status) && i < log->ContainerCount; ++i)
            status = file_flush(log->Containers[i].File);
        if (NT_SUCCESS(status))
            status = file_flush(log->Base);
        if (!NT_SUCCESS(status)) {
            log_destroy(log);
            return status;
        }
        *identity = log->Identity;
        *journal = log;
    }
    return status;
}

static NTSTATUS journal_grow(LOG *log)
{
    static const WCHAR suffix[] = L".00000000";
    ULONG length = log->Name.Length + sizeof(suffix);
    if (length > 0xfffe)
        return STATUS_NAME_TOO_LONG;
    UNICODE_STRING path = {length - sizeof(WCHAR), length, clfs_alloc(length)};
    if (!path.Buffer)
        return STATUS_INSUFFICIENT_RESOURCES;
    memcpy(path.Buffer, log->Name.Buffer, log->Name.Length);
    PWSTR tail = path.Buffer + log->Name.Length / sizeof(WCHAR);
    memcpy(tail, suffix, sizeof(suffix));
    ULONG id;
    NTSTATUS entropy = MimeJournalRandom(&id, sizeof(id));
    if (!NT_SUCCESS(entropy)) {
        clfs_free(path.Buffer);
        return entropy;
    }
    for (unsigned i = 8; i; --i, id >>= 4)
        tail[i] = L"0123456789abcdef"[id & 15];
    ULONGLONG capacity = 8 * 1024 * 1024;
    NTSTATUS status = log_add_container(log, &capacity, &path);
    clfs_free(path.Buffer);
    return status;
}

NTSTATUS NTAPI MimeClfsAppendJournal(PVOID stream, const void *data, ULONG size, PULONGLONG lsn,
                                    PBOOLEAN recovery_required)
{
    LOG *log = stream;
    *recovery_required = FALSE;
    if (!size || size > CLFS_JOURNAL_MAX_RECORD || !data)
        return STATUS_INVALID_PARAMETER;
    ULONG capacity = (size + sizeof(RECORD_HEADER) + sizeof(BLOCK_HEADER) + SECTOR - 1) & ~(SECTOR - 1);
    CLFS_WRITE_ENTRY entry = {(PVOID)data, size};
    log_lock(log);
    NTSTATUS status = log->WriteError;
    if (NT_SUCCESS(status) && log_available(log) < capacity)
        status = journal_grow(log);
    if (NT_SUCCESS(status))
        status = log_append(log, capacity, &entry, 1, 1, size, CLFS_RECORD_DATA, LSN_INVALID, LSN_INVALID, lsn);
    if (NT_SUCCESS(status)) {
        status = log_flush(log);
        *recovery_required = !NT_SUCCESS(status);
    }
    if (!NT_SUCCESS(log->WriteError))
        *recovery_required = TRUE;
    log_unlock(log);
    return status;
}

static NTSTATUS replay_journal(LOG *log, CLFS_JOURNAL_VISITOR visit, PVOID context)
{
    ULONGLONG at = FIRST_BLOCK, seq = 0;
    NTSTATUS status = STATUS_SUCCESS;
    while (at < log->NextBlock) {
        UCHAR *block;
        ULONG length;
        status = block_read(log, at, pool_allocate, pool_release, nullptr, &block, &length);
        if (status == STATUS_LOG_BLOCK_INVALID && lsn_container(at) < lsn_container(log->NextBlock) &&
            NT_SUCCESS(unused_tail(log, at))) {
            status = STATUS_SUCCESS;
            at = lsn_make(lsn_container(at) + 1, FIRST_BLOCK);
            continue;
        }
        if (!NT_SUCCESS(status))
            break;
        BLOCK_HEADER *head = (BLOCK_HEADER *)block;
        RECORD_HEADER *record = block_record(block, length, 0);
        if (!record || head->Sequence != seq || head->Records != 1 || record->Lsn != at ||
            record->Type != CLFS_RECORD_DATA)
            status = STATUS_LOG_BLOCK_INVALID;
        else if (visit)
            status = visit(context, record + 1, record->DataLength, at);
        clfs_free(block);
        if (!NT_SUCCESS(status))
            break;
        ++seq;
        at += (length + (ULONGLONG)SECTOR - 1) & ~(ULONGLONG)(SECTOR - 1);
    }
    if (NT_SUCCESS(status) && (seq != log->NextSequence || at != log->NextBlock))
        status = STATUS_LOG_METADATA_CORRUPT;
    return status;
}

NTSTATUS NTAPI MimeClfsReplayJournal(PVOID stream, CLFS_JOURNAL_VISITOR visit, PVOID context)
{
    LOG *log = stream;
    log_lock(log);
    NTSTATUS status = replay_journal(log, visit, context);
    log_unlock(log);
    return status;
}

/* The caller verified the exact last, unacknowledged record with replay under
 * the manager's writer lock. Checkpoint its predecessor before removing bytes. */
NTSTATUS MimeClfsDiscardJournalTail(PVOID stream, ULONGLONG lsn, ULONGLONG sequence)
{
    LOG *log = stream;
    log_lock(log);
    NTSTATUS status = STATUS_LOG_STATE_INVALID;
    if (lsn < log->NextBlock && sequence + 1 == log->NextSequence &&
        lsn_container(lsn) == lsn_container(log->NextBlock)) {
        log->NextBlock = log->FlushedLsn = lsn;
        log->NextSequence = log->FlushedSequence = sequence;
        log->RestartLsn = lsn;
        status = base_write(log);
        if (NT_SUCCESS(status))
            status = trim_journal_tail(log, lsn);
        if (NT_SUCCESS(status)) {
            log->RestartLsn = LSN_INVALID;
            status = base_write(log);
        }
        if (!NT_SUCCESS(status))
            log->WriteError = status;
    }
    log_unlock(log);
    return status;
}

void NTAPI MimeClfsCloseJournal(PVOID journal)
{
    log_destroy(journal);
}

/* Keep the exclusive base handle throughout. All backing I/O is synchronous. Flush even
 * containers whose failed write never set Dirty, then discard the speculative memory tail. */
NTSTATUS MimeClfsRecoverJournal(PVOID journal)
{
    LOG *log = journal;
    log_lock(log);
    NTSTATUS status = file_flush(log->Base);
    for (ULONG i = 0; NT_SUCCESS(status) && i < log->ContainerCount; ++i)
        status = file_flush(log->Containers[i].File);
    if (NT_SUCCESS(status)) {
        GUID identity = log->Identity;
        log_free_containers(log);
        log->BlockOpen = FALSE;
        log->WriteError = STATUS_SUCCESS;
        status = load_metadata(log);
        if (NT_SUCCESS(status) && memcmp(&log->Identity, &identity, sizeof(identity)))
            status = STATUS_LOG_METADATA_CORRUPT;
        for (ULONG i = 0; NT_SUCCESS(status) && i < log->ContainerCount; ++i)
            status = file_flush(log->Containers[i].File);
    }
    if (!NT_SUCCESS(status))
        log->WriteError = status;
    log_unlock(log);
    return status;
}
