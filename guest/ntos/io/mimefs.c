/*
 * mimefs: file system driver for host backed volumes.
 * \Device\HarddiskVolume1 is C:, the host's drive_c directory, and
 * \Device\HarddiskVolume2 exposes the host root as Z:. the kernel, drivers
 * and dlls mime ships are not on the host: they are served read only from
 * the rom the host maps into the guest, without hypercalls.
 */
#include "../ntos.h"

#define STATUS_MEDIA_WRITE_PROTECTED ((NTSTATUS)0xC00000A2L)

#define MIMEFS_CHUNK (128 * 1024)
#define DIR_BATCH 64
#define STATUS_USER_MAPPED_FILE ((NTSTATUS)0xC0000243L)
#define STATUS_CANNOT_DELETE ((NTSTATUS)0xC0000121L)
#define STATUS_FILE_DELETED ((NTSTATUS)0xC0000123L)
#define STATUS_INVALID_VOLUME_LABEL ((NTSTATUS)0xC0000086L)

typedef struct MIMEFS_COUNTERS {
    ULONG64 Reads;
    ULONG64 ReadBytes;
    ULONG64 Writes;
    ULONG64 WriteBytes;
} MIMEFS_COUNTERS;

#define MIMEFS_MAX_CPUS 64

#ifndef FILE_DEVICE_CD_ROM
#define FILE_DEVICE_CD_ROM 0x00000002
#endif
#define FILE_REMOVABLE_MEDIA 0x00000001
#define FILE_READ_ONLY_DEVICE 0x00000002
#define FILE_READ_ONLY_VOLUME 0x00080000
#define FILE_SUPPORTS_SPARSE_FILES 0x00000040
#define FILE_ATTRIBUTE_SPARSE_FILE 0x00000200

typedef struct MIMEFS_VOLUME {
    ULONG HostVolume;
    ULONG DeviceNumber;
    ULONG PartitionNumber;
    ULONG Serial;
    BOOLEAN Raw; /* the disk device, \\.\PhysicalDrive0, which has the volume's drive behind it. */
    BOOLEAN Gone; /* a host drive that was unplugged, its letter taken away. */
    ULONG DriveFlags; /* MIME_FS_DRIVE_* of a host drive. */
    WCHAR Label[33]; /* ntfs takes 32 characters. */
    /* what the volume read and wrote, for each processor, as the statistics of the file system tell. */
    MIMEFS_COUNTERS Counters[MIMEFS_MAX_CPUS];
} MIMEFS_VOLUME;

static NTSTATUS volume_bytes(MIMEFS_VOLUME *vol, ULONGLONG *bytes);
static BOOLEAN stat_name(ULONG volume, const WCHAR *path, ULONG chars, MimeFsInfo *info);
static NTSTATUS stat_name_status(ULONG volume, const WCHAR *path, ULONG chars, MimeFsInfo *info);
static NTSTATUS volume_size(MIMEFS_VOLUME *vol, ULONG64 host, MimeFsVolumeInfo *out);

typedef struct MIMEFS_FCB {
    const MimeRomEntry *Rom; /* set for system files served from the rom. */
    ULONG64 Genuine;         /* host handle of microsoft's copy of a rom file, 0 when none is ready, see host/genuine.c. */
    ULONG64 GenuineSize;     /* its size, which reads and data sections of the rom file show instead of the rom's. */
    MIMEFS_CACHE *Cache;     /* read only opens of host files. */
    ULONG Volume;
    ULONG64 FileId;
    ULONG64 HostHandle;
    SECTION_OBJECT_POINTERS SectionPointers;
    FS_WB Wb;            /* small writes buffered for the host, see io/fswrite.c. */
    BOOLEAN Buffered;    /* not opened for write through or unbuffered i/o, so it may buffer. */
    BOOLEAN NoAccessTime; /* reads leave the access time alone. */
    LONGLONG LastTouch;   /* when a read last set the access time. */
    BOOLEAN StatOnly;    /* answers one query by name: no host handle, OpenInfo is the answer. */
    BOOLEAN Deferred;    /* opened for its attributes alone, without a host handle until one is needed, see ensure_host. */
    ULONG DeferredFlags; /* MIME_FS_OPEN_* of the open, for the host handle made later. */
    MimeFsInfo OpenInfo; /* what the host reported at open. */
    BOOLEAN OpenInfoWatched; /* OpenInfo answers queries while FsAttrUnchanged says so, see query. */
    LONG OpenInfoToken;
    LONGLONG OpenInfoTime;
    PFILE_OBJECT OpenFile;
    struct MIMEFS_FCB *NameNext; /* Lives through cleanup until the file object closes. */
    UNICODE_STRING PendingName;
    NTSTATUS JournalSyncError; /* Sticky for the replacement, including buffered writes. */
    BOOLEAN Directory;
    BOOLEAN Link;         /* opened as the symbolic link or junction itself, which has no data. */
    ACCESS_MASK Access;   /* what the handle was given. */
    BOOLEAN DeleteOnClose;
    BOOLEAN DotsDone;
    UCHAR DotIndex;
    BOOLEAN HostDone; /* directories list host entries, then rom children. */
    BOOLEAN BatchEof;
    BOOLEAN HostFiltered;
    ULONG DirIndex;
    ULONG RomIndex;
    BOOLEAN IsRoot;
    MimeFsDirEntry *Batch; /* host listing entries fetched together, starting at BatchFirst. */
    ULONG BatchFirst;
    ULONG BatchCount;
    UNICODE_STRING Pattern;
    WCHAR PatternBuffer[260];
    UCHAR Sharing;       /* SHARE_* of the open while it counts among the opens of the file, see share_open. */
    BOOLEAN ShareHeld;   /* the open is counted. */
} MIMEFS_FCB;

static NTSTATUS ensure_host(MIMEFS_FCB *fcb, PFILE_OBJECT file);

/*
 * the opens of each host file, as IoCheckShareAccess keeps them for a file: who reads, writes or may delete, and who
 * lets others do so. an open that would do what another forbids, or that forbids what another does, is
 * STATUS_SHARING_VIOLATION. an open that asks for attributes only does not count, yet it is a handle, and a file with
 * a handle open is not replaced by a rename.
 */
#ifndef FILE_ATTRIBUTE_TEMPORARY
#define FILE_ATTRIBUTE_TEMPORARY 0x00000100
#endif

#define SHARE_READS 0x01
#define SHARE_WRITES 0x02
#define SHARE_DELETES 0x04
#define SHARE_LETS_READ 0x08
#define SHARE_LETS_WRITE 0x10
#define SHARE_LETS_DELETE 0x20

typedef struct SHARE_FILE {
    struct SHARE_FILE *Next;
    ULONG Volume;
    ULONG64 FileId;
    MIMEFS_FCB *Names; /* Same identity, possibly opened through distinct hard links. */
    ULONG Handles; /* every open with a host handle. */
    ULONG Opens;   /* those that read, write or may delete. */
    ULONG Readers, Writers, Deleters;
    ULONG LetRead, LetWrite, LetDelete;
} SHARE_FILE;

#define SHARE_BUCKETS 256
static SHARE_FILE *g_share[SHARE_BUCKETS];
static FAST_MUTEX g_share_lock;
/* One rename or link at a time. Publication takes the name mutex before
 * g_share_lock. Neither is held over a host call. Joining opens and closes
 * use g_share_lock, so no FCB or share record needs pinning across the move. */
static FAST_MUTEX g_rename_lock;
static struct {
    PCUNICODE_STRING From, To;
    ULONG Volume;
    ULONG64 FileId;
    BOOLEAN Directory;
    BOOLEAN MultipleLinks;
} g_move;

static UCHAR share_bits(ACCESS_MASK access, ULONG share)
{
    UCHAR bits = 0;
    if (access & (FILE_READ_DATA | FILE_EXECUTE | GENERIC_READ | GENERIC_EXECUTE | GENERIC_ALL | MAXIMUM_ALLOWED))
        bits |= SHARE_READS;
    if (access & (FILE_WRITE_DATA | FILE_APPEND_DATA | GENERIC_WRITE | GENERIC_ALL | MAXIMUM_ALLOWED))
        bits |= SHARE_WRITES;
    if (access & (DELETE | GENERIC_ALL | MAXIMUM_ALLOWED))
        bits |= SHARE_DELETES;
    if (!bits)
        return 0;
    if (share & FILE_SHARE_READ)
        bits |= SHARE_LETS_READ;
    if (share & FILE_SHARE_WRITE)
        bits |= SHARE_LETS_WRITE;
    if (share & FILE_SHARE_DELETE)
        bits |= SHARE_LETS_DELETE;
    return bits;
}

static SHARE_FILE **share_slot(ULONG volume, ULONG64 file_id)
{
    SHARE_FILE **link = &g_share[(file_id * 0x9E3779B97F4A7C15ull >> 56) % SHARE_BUCKETS];
    while (*link && ((*link)->Volume != volume || (*link)->FileId != file_id))
        link = &(*link)->Next;
    return link;
}

static BOOLEAN share_allows(const SHARE_FILE *f, UCHAR bits)
{
    if (!f || !bits)
        return TRUE;
    if (((bits & SHARE_READS) && f->LetRead < f->Opens) || ((bits & SHARE_WRITES) && f->LetWrite < f->Opens) ||
        ((bits & SHARE_DELETES) && f->LetDelete < f->Opens))
        return FALSE;
    return !((f->Readers && !(bits & SHARE_LETS_READ)) || (f->Writers && !(bits & SHARE_LETS_WRITE)) ||
             (f->Deleters && !(bits & SHARE_LETS_DELETE)));
}

/* whether an open of the file may write it. */
static BOOLEAN share_writers(ULONG volume, ULONG64 file_id)
{
    ExAcquireFastMutex(&g_share_lock);
    SHARE_FILE *f = *share_slot(volume, file_id);
    BOOLEAN writers = f && f->Writers;
    ExReleaseFastMutex(&g_share_lock);
    return writers;
}

/* Under g_share_lock. A new open can join while the rename is on the host.
 * Reserve every replacement before publishing any of them. A hard link
 * reached by another name keeps that name. */
static NTSTATUS prepare_name(MIMEFS_FCB *open)
{
    if (!g_move.From || open->Volume != g_move.Volume)
        return STATUS_SUCCESS;
    UNICODE_STRING name = open->OpenFile->FileName;
    USHORT prefix = g_move.From->Length;
    if (name.Length < prefix)
        return STATUS_SUCCESS;
    if (name.Length == prefix) {
        if (open->FileId != g_move.FileId)
            return STATUS_SUCCESS;
    } else if (!g_move.Directory || name.Buffer[prefix / sizeof(WCHAR)] != L'\\') {
        return STATUS_SUCCESS;
    }
    UNICODE_STRING head = {prefix, prefix, name.Buffer};
    if (!RtlEqualUnicodeString(&head, g_move.From, !g_move.MultipleLinks))
        return STATUS_SUCCESS;
    ULONG suffix = name.Length - prefix;
    ULONG bytes = g_move.To->Length + suffix;
    if (bytes > sizeof(((MimeFsOpen *)nullptr)->path))
        return STATUS_NAME_TOO_LONG;
    PWCHAR buffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, bytes + sizeof(WCHAR), KI_TAG('I', 'o', 'F', 'n'));
    if (!buffer)
        return STATUS_INSUFFICIENT_RESOURCES;
    memcpy(buffer, g_move.To->Buffer, g_move.To->Length);
    if (suffix)
        memcpy((PUCHAR)buffer + g_move.To->Length, (PUCHAR)name.Buffer + prefix, suffix);
    buffer[bytes / sizeof(WCHAR)] = 0;
    open->PendingName = (UNICODE_STRING){(USHORT)bytes, (USHORT)(bytes + sizeof(WCHAR)), buffer};
    return STATUS_SUCCESS;
}

/* counts the open of the file, or refuses it. */
static NTSTATUS share_open(MIMEFS_FCB *fcb, UCHAR bits)
{
    NTSTATUS status = STATUS_SUCCESS;
    ExAcquireFastMutex(&g_share_lock);
    SHARE_FILE **link = share_slot(fcb->Volume, fcb->FileId), *f = *link;
    if (!share_allows(f, bits)) {
        status = STATUS_SHARING_VIOLATION;
    } else if (!f && !(f = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*f), KI_TAG('M', 'f', 'S', 'h')))) {
        status = STATUS_INSUFFICIENT_RESOURCES;
    } else {
        if (!*link) {
            memset(f, 0, sizeof(*f));
            f->Volume = fcb->Volume;
            f->FileId = fcb->FileId;
            *link = f;
        }
        status = prepare_name(fcb);
        if (!NT_SUCCESS(status)) {
            if (!f->Names) {
                *link = f->Next;
                ExFreePool(f);
            }
            ExReleaseFastMutex(&g_share_lock);
            return status;
        }
        fcb->NameNext = f->Names;
        f->Names = fcb;
        f->Handles++;
        if (bits) {
            f->Opens++;
            f->Readers += (bits & SHARE_READS) != 0;
            f->Writers += (bits & SHARE_WRITES) != 0;
            f->Deleters += (bits & SHARE_DELETES) != 0;
            f->LetRead += (bits & SHARE_LETS_READ) != 0;
            f->LetWrite += (bits & SHARE_LETS_WRITE) != 0;
            f->LetDelete += (bits & SHARE_LETS_DELETE) != 0;
        }
        fcb->Sharing = bits;
        fcb->ShareHeld = TRUE;
    }
    ExReleaseFastMutex(&g_share_lock);
    return status;
}

/* Cleanup releases share access. Sections can reference the file object
 * beyond cleanup, so keep its name registered until final close. */
static void share_close(MIMEFS_FCB *fcb, BOOLEAN final)
{
    if (!fcb->ShareHeld && (!final || !fcb->OpenFile))
        return;
    ExAcquireFastMutex(&g_share_lock);
    SHARE_FILE **link = share_slot(fcb->Volume, fcb->FileId), *f = *link;
    if (f && fcb->ShareHeld) {
        UCHAR bits = fcb->Sharing;
        f->Handles--;
        if (bits) {
            f->Opens--;
            f->Readers -= (bits & SHARE_READS) != 0;
            f->Writers -= (bits & SHARE_WRITES) != 0;
            f->Deleters -= (bits & SHARE_DELETES) != 0;
            f->LetRead -= (bits & SHARE_LETS_READ) != 0;
            f->LetWrite -= (bits & SHARE_LETS_WRITE) != 0;
            f->LetDelete -= (bits & SHARE_LETS_DELETE) != 0;
        }
    }
    if (f && final) {
        MIMEFS_FCB **slot = &f->Names;
        while (*slot && *slot != fcb)
            slot = &(*slot)->NameNext;
        if (*slot) {
            *slot = fcb->NameNext;
            fcb->NameNext = nullptr;
            ExFreePool(fcb->PendingName.Buffer);
            fcb->PendingName = (UNICODE_STRING){};
        }
        if (!f->Names) {
            *link = f->Next;
            ExFreePool(f);
        }
    }
    fcb->ShareHeld = FALSE;
    ExReleaseFastMutex(&g_share_lock);
}

/*
 * the open is of another host file now, as when a link takes the place of the file or directory it was made from. its
 * count follows it, or the count of the old file would stay for whichever file the host gives that id next.
 */
static void share_moved(MIMEFS_FCB *fcb, ULONG64 file_id)
{
    if (fcb->FileId == file_id)
        return;
    BOOLEAN held = fcb->ShareHeld;
    UCHAR bits = fcb->Sharing;
    share_close(fcb, TRUE);
    FsWbNameLock();
    fcb->FileId = file_id;
    FsWbNameUnlock();
    if (held)
        share_open(fcb, bits);
}

/* how many handles are open on the file. */
static ULONG share_handles(ULONG volume, ULONG64 file_id)
{
    ExAcquireFastMutex(&g_share_lock);
    SHARE_FILE *f = *share_slot(volume, file_id);
    ULONG handles = f ? f->Handles : 0;
    ExReleaseFastMutex(&g_share_lock);
    return handles;
}

static NTSTATUS host_status(ULONG64 hs, BOOLEAN path_missing)
{
    switch (hs) {
    case MIME_HC_STATUS_OK: return STATUS_SUCCESS;
    case MIME_HC_STATUS_NOT_FOUND: return path_missing ? STATUS_OBJECT_PATH_NOT_FOUND : STATUS_OBJECT_NAME_NOT_FOUND;
    case MIME_HC_STATUS_ACCESS_DENIED: return STATUS_ACCESS_DENIED;
    case MIME_HC_STATUS_EXISTS: return STATUS_OBJECT_NAME_COLLISION;
    case MIME_HC_STATUS_NOT_DIRECTORY: return STATUS_NOT_A_DIRECTORY;
    case MIME_HC_STATUS_IS_DIRECTORY: return STATUS_FILE_IS_A_DIRECTORY;
    case MIME_HC_STATUS_NO_MEMORY: return STATUS_INSUFFICIENT_RESOURCES;
    case MIME_HC_STATUS_NOT_EMPTY: return STATUS_DIRECTORY_NOT_EMPTY;
    case MIME_HC_STATUS_INVALID: return STATUS_INVALID_PARAMETER;
    case MIME_HC_STATUS_CROSS_DEVICE: return STATUS_NOT_SAME_DEVICE;
    case MIME_HC_STATUS_TOO_MANY_LINKS: return STATUS_TOO_MANY_LINKS;
    default: return STATUS_UNSUCCESSFUL;
    }
}

NTSTATUS MimeFsHostStatus(ULONG64 hs, BOOLEAN path_missing)
{
    return host_status(hs, path_missing);
}

static NTSTATUS complete(PIRP irp, NTSTATUS status, ULONG_PTR info)
{
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = info;
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    if (NT_SUCCESS(status) && info && (stack->MajorFunction == IRP_MJ_READ || stack->MajorFunction == IRP_MJ_WRITE) &&
        stack->DeviceObject) {
        MIMEFS_VOLUME *vol = stack->DeviceObject->DeviceExtension;
        MIMEFS_COUNTERS *counters = &vol->Counters[KeGetCurrentPrcb()->Number % MIMEFS_MAX_CPUS];
        if (stack->MajorFunction == IRP_MJ_READ) {
            counters->Reads++;
            counters->ReadBytes += info;
        } else {
            counters->Writes++;
            counters->WriteBytes += info;
        }
    }
    IofCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

static PDRIVER_OBJECT g_driver;
/* Identifies section pointers backed by MimeFS's existing caches. */
static UCHAR g_native_cache_map;

BOOLEAN MimeFsLockIdentity(PFILE_OBJECT file, PULONG volume, PULONG64 file_id)
{
    if (!IopIsMimeFs(file))
        return FALSE;
    MIMEFS_FCB *fcb = file->FsContext;
    if (!fcb || fcb->Directory || fcb->StatOnly)
        return FALSE;
    *volume = fcb->Rom ? ~0u : fcb->Volume;
    *file_id = fcb->Rom ? (ULONG64)(ULONG_PTR)fcb->Rom : fcb->FileId;
    return TRUE;
}

static WCHAR fold(WCHAR c)
{
    return c >= 'a' && c <= 'z' ? (WCHAR)(c - 32) : c;
}

#define KEY_FILE_SYSTEM L"\\REGISTRY\\MACHINE\\SYSTEM\\CurrentControlSet\\Control\\FileSystem"

/*
 * NtfsDisableLastAccessUpdate: with the value set, bit 0 decides whether reads set the access time. without it the
 * system manages the setting, and ntfs.sys of Windows 11 disables the updates on every volume of a client: the
 * default is 0x80000003, and the size threshold only matters on a server. writes set the access time either way.
 */
static BOOLEAN access_time_disabled(void)
{
    static volatile ULONG64 cached_gen;
    static volatile UCHAR cached_val = TRUE;
    ULONG64 gen = __atomic_load_n(&CmpWriteGeneration, __ATOMIC_ACQUIRE);
    if (gen && gen == __atomic_load_n(&cached_gen, __ATOMIC_ACQUIRE))
        return __atomic_load_n(&cached_val, __ATOMIC_RELAXED) != 0;
    ULONG type = 0, value = 0, length = sizeof(value);
    NTSTATUS status = CmQueryValueUnlessBusy(KEY_FILE_SYSTEM, L"NtfsDisableLastAccessUpdate", &type, &value, &length);
    if (status == STATUS_UNSUCCESSFUL)
        return TRUE;
    BOOLEAN disabled = TRUE;
    if (NT_SUCCESS(status) && type == 4 /* REG_DWORD */ && length >= sizeof(value))
        disabled = (value & 1) != 0;
    __atomic_store_n(&cached_val, disabled ? 1 : 0, __ATOMIC_RELAXED);
    __atomic_store_n(&cached_gen, gen, __ATOMIC_RELEASE);
    return disabled;
}

static void rom_info(const MimeRomEntry *rom, MimeFsInfo *info)
{
    memset(info, 0, sizeof(*info));
    /* a file microsoft's copy stands in for has that copy's size in reads and listings. */
    info->size = rom->genuine ? rom->genuine_size : rom->size;
    info->allocation_size = (info->size + PAGE_SIZE - 1) & ~(ULONG64)(PAGE_SIZE - 1);
    info->creation_time = info->access_time = info->write_time = info->change_time = HalRomFiletime();
    /* an ntfs file reference: sequence number 1, mft records after the reserved ones. */
    info->file_id = (1ull << 48) | (0x1000 + (ULONG64)(rom - HalRomEntry(0)));
    info->attributes = FILE_ATTRIBUTE_ARCHIVE;
    info->links = 1;
}

/* the length of the rom entry name when it is a direct child of dir, else 0. */
static ULONG rom_child(PCUNICODE_STRING dir, const MimeRomEntry *rom, WCHAR *name, ULONG capacity)
{
    ULONG dlen = dir->Length / sizeof(WCHAR);
    while (dlen && dir->Buffer[dlen - 1] == '\\')
        dlen--;
    ULONG plen = 0;
    while (plen < sizeof(rom->path) && rom->path[plen])
        plen++;
    if (plen <= dlen + 1 || rom->path[dlen] != '\\')
        return 0;
    for (ULONG i = 0; i < dlen; i++)
        if (fold((WCHAR)(UCHAR)rom->path[i]) != fold(dir->Buffer[i]))
            return 0;
    ULONG n = 0;
    for (ULONG i = dlen + 1; i < plen; i++) {
        if (rom->path[i] == '\\' || n == capacity)
            return 0;
        name[n++] = (WCHAR)(UCHAR)rom->path[i];
    }
    return n;
}

/* Built at driver initialization. Collisions only cause an extra ROM lookup. */
static ULONG g_rom_dirs[64];

static void index_rom_dirs(void)
{
    const MimeRomEntry *rom;
    for (ULONG i = 0; (rom = HalRomEntry(i)); i++) {
        ULONG h = 2166136261u, parent = 0;
        for (ULONG j = 0; j < sizeof(rom->path) && rom->path[j]; j++) {
            if (rom->path[j] == '\\')
                parent = h;
            h = (h ^ fold((UCHAR)rom->path[j])) * 16777619u;
        }
        g_rom_dirs[(parent >> 5) & 63] |= 1u << (parent & 31);
    }
}

static BOOLEAN rom_dir_has_children(PCUNICODE_STRING dir)
{
    ULONG n = dir->Length / sizeof(WCHAR), h = 2166136261u;
    while (n && dir->Buffer[n - 1] == '\\')
        n--;
    for (ULONG i = 0; i < n; i++)
        h = (h ^ fold(dir->Buffer[i])) * 16777619u;
    return (g_rom_dirs[(h >> 5) & 63] & (1u << (h & 31))) != 0;
}

/* host entries named like a rom file are stale copies, the rom wins. */
static BOOLEAN shadowed_by_rom(PCUNICODE_STRING dir, const WCHAR *name, ULONG chars)
{
    WCHAR path[128];
    ULONG dlen = dir->Length / sizeof(WCHAR);
    while (dlen && dir->Buffer[dlen - 1] == '\\')
        dlen--;
    if (dlen + 1 + chars > RTL_NUMBER_OF(path))
        return FALSE;
    memcpy(path, dir->Buffer, dlen * sizeof(WCHAR));
    path[dlen] = '\\';
    memcpy(path + dlen + 1, name, chars * sizeof(WCHAR));
    return HalRomFind(path, dlen + 1 + chars) != nullptr;
}

static NTSTATUS create_rom(PIRP irp, PFILE_OBJECT file, const MimeRomEntry *rom, ACCESS_MASK access, ULONG options,
                           ULONG disposition, PIO_SECURITY_CONTEXT security, BOOLEAN check)
{
    if (options & FILE_DIRECTORY_FILE)
        return complete(irp, STATUS_NOT_A_DIRECTORY, 0);
    if ((disposition != FILE_OPEN && disposition != FILE_OPEN_IF) || (file->Flags & FO_DELETE_ON_CLOSE) ||
        (access & (FILE_WRITE_DATA | FILE_APPEND_DATA | GENERIC_WRITE | GENERIC_ALL | DELETE)))
        return complete(irp, STATUS_ACCESS_DENIED, 0);
    if (check) {
        ACCESS_MASK granted;
        NTSTATUS status = MimeFsCheckRomOpen(access, options, &granted);
        if (!NT_SUCCESS(status)) {
            SeTraceDenial("rom file", &file->FileName, access, status);
            return complete(irp, status, 0);
        }
        security->GrantedAccess = granted;
        security->Checked = TRUE;
        file->ReadAccess = (granted & (FILE_READ_DATA | FILE_EXECUTE)) != 0;
    }
    MIMEFS_FCB *fcb = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(MIMEFS_FCB), KI_TAG('M', 'f', 'F', 'c'));
    if (!fcb)
        return complete(irp, STATUS_INSUFFICIENT_RESOURCES, 0);
    fcb->Rom = rom;
    file->FsContext = fcb;
    return complete(irp, STATUS_SUCCESS, FILE_OPENED);
}

/* the rom file behind a file object of this driver, for zero copy image sections. */
const MimeRomEntry *IoGetRomFile(PFILE_OBJECT file)
{
    if (!file->DeviceObject || file->DeviceObject->DriverObject != g_driver || !file->FsContext)
        return nullptr;
    return ((MIMEFS_FCB *)file->FsContext)->Rom;
}

/*
 * the host handle of microsoft's copy of a rom file, opened on the first read or data section that needs it, 0 for a
 * file the manifest does not list or when the host cannot open it. one open per file object at most: an open, a stat or an image load never asks for it. GenuineSize is
 * published before the handle, so a reader that sees the handle sees the size.
 */
static ULONG64 ensure_genuine(MIMEFS_FCB *fcb)
{
    ULONG64 handle = __atomic_load_n(&fcb->Genuine, __ATOMIC_ACQUIRE);
    if (handle)
        return handle;
    if (!fcb->Rom->genuine)
        return 0;
    MimeFsInfo *info = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*info), KI_TAG('M', 'f', 'G', 'i'));
    if (!info)
        return 0;
    ULONG64 opened = 0;
    ULONG64 hs = HalHypercallUnlocked(MIME_HC_GENUINE_OPEN, fcb->Rom->genuine - 1, HalPhysicalOf(info), 0, 0, 0, 0,
                                      &opened);
    ULONG64 size = info->size;
    ExFreePool(info);
    if (hs != MIME_HC_STATUS_OK || !opened)
        return 0;
    fcb->GenuineSize = size;
    ULONG64 expected = 0;
    if (!__atomic_compare_exchange_n(&fcb->Genuine, &expected, opened, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        /* another reader opened it first: keep theirs and close ours. */
        HalHypercallUnlocked(MIME_HC_FS_CLOSE, opened, 0, 0, 0, 0, 0, nullptr);
        return expected;
    }
    return opened;
}

/*
 * the pages backing a file for sections: the rom, or a window on the host's page cache, so a view and reads or writes
 * of the file see each other at once. a read-only file's window is shared by its readers; one for a handle opened
 * for writing, or for a writable view, belongs to the section. a file with a window in use buffers no writes, see
 * io/fswrite.c, and what it buffered is flushed before the window is made. *ref is released with IoReleaseFileWindow.
 */
typedef struct MIMEFS_WINDOW_REF {
    MIMEFS_CACHE *Cache; /* a shared window, held by the cache entry. */
    ULONG64 Private;     /* guest address of the section's private window. */
    ULONG Volume;
    ULONG64 FileId;
    BOOLEAN Image; /* the window of an image section. */
    BOOLEAN Genuine; /* a private window of a rom file's genuine host handle, released by unmapping alone. */
} MIMEFS_WINDOW_REF;

static NTSTATUS query(MIMEFS_FCB *fcb, MimeFsInfo *info);

BOOLEAN IoFileIdentity(PFILE_OBJECT file, PULONG volume, PULONG64 file_id)
{
    if (!file->DeviceObject || file->DeviceObject->DriverObject != g_driver || !file->FsContext)
        return FALSE;
    MIMEFS_FCB *fcb = file->FsContext;
    if (fcb->Rom || fcb->Directory || fcb->Link || fcb->StatOnly)
        return FALSE;
    *volume = fcb->Volume;
    *file_id = fcb->FileId;
    return TRUE;
}

static BOOLEAN get_file_window(PFILE_OBJECT file, BOOLEAN writable, ULONG64 minimum_size, BOOLEAN warm, BOOLEAN image,
                               PULONG64 pa, PULONG64 size, PVOID *ref)
{
    *ref = nullptr;
    if (!file->DeviceObject || file->DeviceObject->DriverObject != g_driver || !file->FsContext)
        return FALSE;
    MIMEFS_FCB *fcb = file->FsContext;
    if (fcb->Rom) {
        if (writable)
            return FALSE;
        /* a data section of a rom file microsoft's copy stands in for maps that copy, never mime's own bytes. */
        if (fcb->Rom->genuine) {
            ULONG64 genuine = ensure_genuine(fcb);
            MIMEFS_WINDOW_REF *r =
                genuine ? ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*r), KI_TAG('M', 'f', 'W', 'r')) : nullptr;
            ULONG64 window = 0;
            if (r && FsCacheMapPrivate(genuine, FALSE, &window)) {
                memset(r, 0, sizeof(*r));
                r->Private = window;
                r->Genuine = TRUE;
                *pa = window;
                *size = fcb->GenuineSize;
                *ref = r;
                return TRUE;
            }
            if (r)
                ExFreePool(r);
            return FALSE;
        }
        *pa = HalRomPhysical(fcb->Rom);
        *size = fcb->Rom->size;
        return TRUE;
    }
    if (fcb->Directory || fcb->StatOnly || (writable && !file->WriteAccess) || !NT_SUCCESS(ensure_host(fcb, file)))
        return FALSE;
    MIMEFS_WINDOW_REF *r = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*r), KI_TAG('M', 'f', 'W', 'r'));
    if (!r)
        return FALSE;
    memset(r, 0, sizeof(*r));
    r->Volume = fcb->Volume;
    r->FileId = fcb->FileId;
    r->Image = image;
    /* counted first so concurrent writes go to the host, then what was buffered is flushed. */
    if (!FsWbPinMapping(r->Volume, r->FileId, image)) {
        ExFreePool(r);
        return FALSE;
    }
    if (!NT_SUCCESS(FsWbSync(&fcb->Wb))) {
        FsWbUnpinMapping(r->Volume, r->FileId, image);
        ExFreePool(r);
        return FALSE;
    }
    BOOLEAN done = FALSE;
    if (!writable && fcb->Cache && FsCacheGetWindow(fcb->Cache, fcb->HostHandle, warm, pa, size)) {
        r->Cache = fcb->Cache;
        done = TRUE;
    }
    if (!done) {
        MimeFsInfo *info = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*info), KI_TAG('M', 'f', 'I', 'n'));
        if (info && NT_SUCCESS(query(fcb, info)) && (info->size || (writable && minimum_size))) {
            ULONG64 length = info->size;
            /* a section larger than the file extends the file. */
            if (writable && minimum_size > length) {
                FsCacheInvalidate(fcb->Volume, fcb->FileId);
                if (HalHypercallUnlocked(MIME_HC_FS_SET_SIZE, fcb->HostHandle, minimum_size, 0, 0, 0, 0, nullptr) == MIME_HC_STATUS_OK) {
                    length = minimum_size;
                    FsNotifyReport(fcb->Volume, &file->FileName, FILE_ACTION_MODIFIED,
                                   FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE);
                }
            }
            if (length >= minimum_size || !writable) {
                done = FsCacheMapPrivate(fcb->HostHandle, writable, pa);
                if (done) {
                    r->Private = *pa;
                    *size = length;
                }
            }
        }
        if (info)
            ExFreePool(info);
    }
    if (!done) {
        FsWbUnpinMapping(r->Volume, r->FileId, image);
        ExFreePool(r);
        return FALSE;
    }
    *ref = r;
    return TRUE;
}

BOOLEAN IoGetFileWindowEx(PFILE_OBJECT file, BOOLEAN writable, ULONG64 minimum_size, PULONG64 pa, PULONG64 size,
                          PVOID *ref)
{
    /* data sections and mapped files fault their pages in as they are read; eagerly prefaulting a whole large file
       (fonts are hundreds of megabytes) costs more than the few pages a parser touches. images still warm. */
    return get_file_window(file, writable, minimum_size, FALSE, FALSE, pa, size, ref);
}

BOOLEAN IoGetFileWindow(PFILE_OBJECT file, PULONG64 pa, PULONG64 size, PVOID *ref)
{
    return IoGetFileWindowEx(file, FALSE, 0, pa, size, ref);
}

BOOLEAN IoGetImageFileWindow(PFILE_OBJECT file, BOOLEAN warm, PULONG64 pa, PULONG64 size, PVOID *ref)
{
    *ref = nullptr;
    /* an image maps the code mime runs, while reads and data sections see the genuine copy of the file. */
    if (file->DeviceObject && file->DeviceObject->DriverObject == g_driver && file->FsContext &&
        ((MIMEFS_FCB *)file->FsContext)->Rom) {
        const MimeRomEntry *rom = ((MIMEFS_FCB *)file->FsContext)->Rom;
        *pa = HalRomPhysical(rom);
        *size = rom->size;
        return TRUE;
    }
    return get_file_window(file, FALSE, 0, warm, TRUE, pa, size, ref);
}

void IoReleaseFileWindow(PVOID ref)
{
    MIMEFS_WINDOW_REF *r = ref;
    if (!r)
        return;
    if (r->Cache)
        FsCacheClose(r->Cache);
    if (r->Private)
        FsCacheUnmapPrivate(r->Private);
    if (r->Genuine) {
        /* a genuine window of a rom file is not counted among the writable mappings of a host file. */
        ExFreePool(r);
        return;
    }
    FsWbUnpinMapping(r->Volume, r->FileId, r->Image);
    ExFreePool(r);
}

BOOLEAN NTAPI MimeMapReadOnlyFile(HANDLE handle, const void **data, SIZE_T *size, PVOID *ref)
{
    PFILE_OBJECT file = nullptr;
    if (!NT_SUCCESS(ObReferenceObjectByHandle(handle, FILE_READ_DATA, IoFileObjectTypeObject, KernelMode, (PVOID *)&file, nullptr)))
        return FALSE;
    ULONG64 pa = 0, len = 0;
    PVOID win_ref = nullptr;
    BOOLEAN ok = IoGetFileWindow(file, &pa, &len, &win_ref);
    ObDereferenceObject(file);
    if (!ok || !pa || !len || len > (SIZE_T)-1) {
        IoReleaseFileWindow(win_ref);
        return FALSE;
    }
    *data = HalPhysmap(pa);
    *size = (SIZE_T)len;
    *ref = win_ref;
    return TRUE;
}

void NTAPI MimeUnmapReadOnlyFile(PVOID ref)
{
    IoReleaseFileWindow(ref);
}

BOOLEAN IopIsMimeFs(PFILE_OBJECT file)
{
    return file->DeviceObject && file->DeviceObject->DriverObject == g_driver;
}

NTSTATUS MimeFsDirectoryVolume(PFILE_OBJECT file, PULONG volume, PULONG64 host_handle)
{
    if (!IopIsMimeFs(file) || !file->FsContext)
        return STATUS_INVALID_DEVICE_REQUEST;
    MIMEFS_FCB *fcb = file->FsContext;
    if (fcb->Rom || !fcb->Directory)
        return STATUS_INVALID_PARAMETER;
    if (host_handle) {
        NTSTATUS status = ensure_host(fcb, file);
        if (!NT_SUCCESS(status))
            return status;
    }
    *volume = fcb->Volume;
    if (host_handle)
        *host_handle = fcb->HostHandle;
    return STATUS_SUCCESS;
}

/* as long as the attribute cache would keep an answer of the host, see io/fsattr.c. */
#define OPEN_INFO_LIFE 5000000ll

/* a host handle for the file of a deferred open, by its name or its id: 0 when the file is gone. */
static ULONG64 open_deferred(MIMEFS_FCB *fcb, PFILE_OBJECT file, BOOLEAN by_id)
{
    MimeFsOpen *req = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(MimeFsOpen), KI_TAG('M', 'f', 'O', 'p'));
    if (!req)
        return 0;
    memset(req, 0, sizeof(*req));
    req->volume = fcb->Volume;
    req->flags = fcb->DeferredFlags;
    req->disposition = MIME_FS_DISP_OPEN;
    if (by_id) {
        req->flags |= MIME_FS_OPEN_BY_ID;
        memcpy(req->path, &fcb->FileId, sizeof(fcb->FileId));
        req->path_chars = sizeof(fcb->FileId) / sizeof(WCHAR);
    } else {
        FsWbNameLock();
        ULONG chars = file->FileName.Length / sizeof(WCHAR);
        if (chars <= RTL_NUMBER_OF(req->path))
            memcpy(req->path, file->FileName.Buffer, chars * sizeof(WCHAR));
        FsWbNameUnlock();
        if (chars > RTL_NUMBER_OF(req->path)) {
            ExFreePool(req);
            return 0;
        }
        req->path_chars = chars;
    }
    ULONG64 host = 0;
    if (HalHypercallUnlocked(MIME_HC_FS_OPEN, HalPhysicalOf(req), 0, 0, 0, 0, 0, nullptr) == MIME_HC_STATUS_OK) {
        host = req->handle_out;
        /* the name may be another file's by now: a rename or a delete since the open. */
        if (host && req->info_out.file_id != fcb->FileId) {
            HalHypercallUnlocked(MIME_HC_FS_CLOSE, host, 0, 0, 0, 0, 0, nullptr);
            host = 0;
        }
    }
    ExFreePool(req);
    return host;
}

/*
 * gives a deferred open its host handle, for anything but the attribute queries: by its name, else by its id when the
 * name has moved on. one host handle per file object at most.
 */
static NTSTATUS ensure_host(MIMEFS_FCB *fcb, PFILE_OBJECT file)
{
    if (!fcb || !fcb->Deferred || __atomic_load_n(&fcb->HostHandle, __ATOMIC_ACQUIRE))
        return STATUS_SUCCESS;
    ULONG64 host = open_deferred(fcb, file, FALSE);
    if (!host)
        host = open_deferred(fcb, file, TRUE);
    if (!host)
        return STATUS_FILE_DELETED;
    ULONG64 expected = 0;
    if (!__atomic_compare_exchange_n(&fcb->HostHandle, &expected, host, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        HalHypercallUnlocked(MIME_HC_FS_CLOSE, host, 0, 0, 0, 0, 0, nullptr);
        return STATUS_SUCCESS;
    }
    fcb->OpenInfoWatched = FALSE;
    if (!fcb->Directory && !fcb->Link)
        FsWbOpen(&fcb->Wb, fcb->Volume, fcb->FileId, host, &file->FileName);
    return STATUS_SUCCESS;
}

/* Attribute and directory queries can wait for the host while another
 * open publishes a new name. Keep a bounded private copy through the
 * lookup, without a pool allocation on cached attribute queries. */
typedef struct QUERY_PATH {
    UNICODE_STRING Name;
    WCHAR Text[RTL_NUMBER_OF(((MimeFsOpen *)nullptr)->path) + 1];
} QUERY_PATH;

static BOOLEAN copy_query_path(PFILE_OBJECT file, QUERY_PATH *path)
{
    FsWbNameLock();
    USHORT bytes = file->FileName.Length;
    if ((bytes & 1) || bytes > sizeof(path->Text) - sizeof(WCHAR)) {
        FsWbNameUnlock();
        return FALSE;
    }
    if (bytes)
        memcpy(path->Text, file->FileName.Buffer, bytes);
    FsWbNameUnlock();
    path->Text[bytes / sizeof(WCHAR)] = 0;
    path->Name = (UNICODE_STRING){bytes, (USHORT)sizeof(path->Text), path->Text};
    return TRUE;
}

/* the attributes of a deferred open, from its open while the name is unchanged, then by its name. */
static NTSTATUS query_deferred(MIMEFS_FCB *fcb, MimeFsInfo *info)
{
    QUERY_PATH path;
    if (!copy_query_path(fcb->OpenFile, &path))
        return STATUS_MORE_PROCESSING_REQUIRED;
    if (fcb->OpenInfoWatched) {
        if ((LONGLONG)KeQueryInterruptTime() - fcb->OpenInfoTime <= OPEN_INFO_LIFE && !share_writers(fcb->Volume, fcb->FileId) &&
            FsAttrUnchanged(fcb->Volume, &path.Name, fcb->OpenInfoToken)) {
            *info = fcb->OpenInfo;
            return STATUS_SUCCESS;
        }
        fcb->OpenInfoWatched = FALSE;
    }
    /* buffered writes of other handles count, as they do for a query with a handle. */
    ULONG_PTR drained = 0;
    NTSTATUS status = FsWbFlushRange(fcb->Volume, fcb->FileId, 0, ~0ull, &drained);
    if (!NT_SUCCESS(status))
        return status;
    BOOLEAN missing;
    if (!drained && FsAttrLookup(fcb->Volume, &path.Name, &missing, nullptr, info, nullptr, nullptr))
        return !missing && info->file_id == fcb->FileId ? STATUS_SUCCESS : STATUS_MORE_PROCESSING_REQUIRED;
    ULONG chars = path.Name.Length / sizeof(WCHAR);
    if (stat_name(fcb->Volume, path.Name.Buffer, chars, info) && info->file_id == fcb->FileId &&
        !(info->attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return STATUS_SUCCESS;
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS query(MIMEFS_FCB *fcb, MimeFsInfo *info)
{
    if (fcb->Rom) {
        rom_info(fcb->Rom, info);
        return STATUS_SUCCESS;
    }
    if (fcb->StatOnly) {
        *info = fcb->OpenInfo;
        return STATUS_SUCCESS;
    }
    if (fcb->Deferred && !__atomic_load_n(&fcb->HostHandle, __ATOMIC_ACQUIRE)) {
        NTSTATUS status = query_deferred(fcb, info);
        if (status != STATUS_MORE_PROCESSING_REQUIRED)
            return status;
        status = ensure_host(fcb, fcb->OpenFile);
        if (!NT_SUCCESS(status))
            return status;
    }
    /*
     * a handle that only reads, of a file nobody writes, in a watched directory, is answered from its open for a
     * while: every change the guest or a host program makes to the name is told to the attribute cache.
     */
    if (fcb->OpenInfoWatched) {
        QUERY_PATH path;
        if ((LONGLONG)KeQueryInterruptTime() - fcb->OpenInfoTime <= OPEN_INFO_LIFE && fcb->Cache &&
            !share_writers(fcb->Volume, fcb->FileId) && copy_query_path(fcb->OpenFile, &path) &&
            FsAttrUnchanged(fcb->Volume, &path.Name, fcb->OpenInfoToken)) {
            *info = fcb->OpenInfo;
            return STATUS_SUCCESS;
        }
        fcb->OpenInfoWatched = FALSE;
    }
    /*
     * other handles flush their buffers for the file first; this one's is counted in. what it holds is taken before
     * the host answers, as the flusher may send it meanwhile and the host's size then is the one it had before.
     */
    NTSTATUS synced = FsWbSyncOthers(&fcb->Wb);
    if (!NT_SUCCESS(synced))
        return synced;
    ULONG64 pending = FsWbPendingEnd(&fcb->Wb);
    NTSTATUS status = host_status(HalHypercallUnlocked(MIME_HC_FS_QUERY, fcb->HostHandle, HalPhysicalOf(info), 0, 0, 0, 0, nullptr), FALSE);
    if (NT_SUCCESS(status) && pending > info->size) {
        info->size = pending;
        if (info->allocation_size < info->size)
            info->allocation_size = (info->size + 4095) & ~4095ull;
    }
    return status;
}

#define KEY_POLICY_NTFS L"\\REGISTRY\\MACHINE\\SOFTWARE\\Policies\\Microsoft\\Windows\\FileSystems\\NTFS"
#define KEY_APP_MODEL_UNLOCK L"\\REGISTRY\\MACHINE\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\AppModelUnlock"

/* a class of symbolic links the system follows: the policy decides when it has a say, else the file system key. */
static BOOLEAN symlink_class_enabled(PCWSTR value, BOOLEAN fallback)
{
    static PCWSTR keys[] = {KEY_POLICY_NTFS, KEY_FILE_SYSTEM};
    for (ULONG i = 0; i < RTL_NUMBER_OF(keys); i++) {
        ULONG type, data, length = sizeof(data);
        if (NT_SUCCESS(CmQueryValueUnlessBusy(keys[i], value, &type, &data, &length)) && type == 4 /* REG_DWORD */ &&
            length >= sizeof(data))
            return data != 0;
    }
    return fallback;
}

/* with developer mode on a program may make symbolic links without the privilege to. */
static BOOLEAN developer_mode(void)
{
    ULONG type, data, length = sizeof(data);
    return NT_SUCCESS(CmQueryValueUnlessBusy(KEY_APP_MODEL_UNLOCK, L"AllowDevelopmentWithoutDevLicense", &type, &data,
                                             &length)) &&
           type == 4 && length >= sizeof(data) && data != 0;
}

static BOOLEAN names_start(const WCHAR *name, ULONG chars, PCWSTR prefix)
{
    ULONG n = (ULONG)wcslen(prefix);
    if (chars < n)
        return FALSE;
    for (ULONG i = 0; i < n; i++)
        if (fold(name[i]) != fold(prefix[i]))
            return FALSE;
    return TRUE;
}

#define LINK_NAME_LIMIT 1000

/*
 * a link was met on the way of an open. the file system answers with the whole name the open goes on with, in the file
 * object, and the object manager starts again at the root with it. an absolute target stands for itself and the rest of
 * the path follows it. a relative target is a path from the directory of the link, with . and .. taken out, on the device
 * of the volume, and a target that begins with a backslash is a path from the root of the volume.
 */
static NTSTATUS follow_link(MIMEFS_VOLUME *vol, PFILE_OBJECT file, const MimeFsOpen *req)
{
    ULONG tag = req->reparse_tag, sub_chars = req->reparse_substitute, prefix = req->reparse_prefix;
    const WCHAR *sub = req->path;
    ULONG name_chars = file->FileName.Length / sizeof(WCHAR);
    if (!sub_chars || prefix > name_chars || !prefix)
        return STATUS_OBJECT_PATH_NOT_FOUND;
    BOOLEAN relative = tag == IO_REPARSE_TAG_SYMLINK && (req->reparse_flags & SYMLINK_FLAG_RELATIVE);
    if (tag == IO_REPARSE_TAG_SYMLINK) {
        /* a link of a drive to a network path is another class of links than one to a drive. */
        BOOLEAN remote = !relative && (names_start(sub, sub_chars, L"\\??\\UNC\\") || names_start(sub, sub_chars, L"\\Device\\Mup"));
        if (remote ? !symlink_class_enabled(L"SymlinkLocalToRemoteEvaluation", TRUE)
                   : !symlink_class_enabled(L"SymlinkLocalToLocalEvaluation", TRUE))
            return STATUS_SYMLINK_CLASS_DISABLED;
    }
    const WCHAR *rest = file->FileName.Buffer + prefix;
    ULONG rest_chars = name_chars - prefix, n = 0;
    PWCHAR out = ExAllocatePool2(POOL_FLAG_NON_PAGED, (LINK_NAME_LIMIT + 2) * sizeof(WCHAR), KI_TAG('M', 'f', 'L', 'k'));
    if (!out)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (!relative) {
        if (sub_chars + rest_chars >= LINK_NAME_LIMIT)
            goto too_long;
        memcpy(out, sub, sub_chars * sizeof(WCHAR));
        n = sub_chars;
        /* the target of a link to a root ends with the backslash that the rest begins with. */
        if (n && out[n - 1] == '\\' && rest_chars && rest[0] == '\\')
            n--;
    } else {
        struct {
            const WCHAR *Text;
            ULONG Chars;
        } parts[128];
        ULONG count = 0;
        /* the directory of the link, unless the target is a path from the root. */
        if (sub[0] != '\\') {
            ULONG at = 0, end = prefix;
            while (end && file->FileName.Buffer[end - 1] == '\\')
                end--;
            while (end && file->FileName.Buffer[end - 1] != '\\')
                end--;
            while (at < end && count < RTL_NUMBER_OF(parts)) {
                while (at < end && file->FileName.Buffer[at] == '\\')
                    at++;
                ULONG start = at;
                while (at < end && file->FileName.Buffer[at] != '\\')
                    at++;
                if (at > start) {
                    parts[count].Text = file->FileName.Buffer + start;
                    parts[count++].Chars = at - start;
                }
            }
        }
        ULONG at = 0;
        while (at < sub_chars) {
            while (at < sub_chars && sub[at] == '\\')
                at++;
            ULONG start = at;
            while (at < sub_chars && sub[at] != '\\')
                at++;
            ULONG length = at - start;
            if (!length || (length == 1 && sub[start] == '.'))
                continue;
            if (length == 2 && sub[start] == '.' && sub[start + 1] == '.') {
                if (count)
                    count--;
                continue;
            }
            if (count == RTL_NUMBER_OF(parts))
                goto too_long;
            parts[count].Text = sub + start;
            parts[count++].Chars = length;
        }
        n = MimeFsVolumeDeviceName(vol->HostVolume, out, LINK_NAME_LIMIT);
        for (ULONG i = 0; i < count; i++) {
            if (n + 1 + parts[i].Chars >= LINK_NAME_LIMIT)
                goto too_long;
            out[n++] = '\\';
            memcpy(out + n, parts[i].Text, parts[i].Chars * sizeof(WCHAR));
            n += parts[i].Chars;
        }
        if (!count)
            out[n++] = '\\';
        if (n + rest_chars >= LINK_NAME_LIMIT)
            goto too_long;
        /* the root has its backslash already. */
        if (!count && rest_chars && rest[0] == '\\')
            n--;
    }
    memcpy(out + n, rest, rest_chars * sizeof(WCHAR));
    n += rest_chars;
    out[n] = 0;
    PWCHAR old = file->FileName.Buffer;
    FsWbNameLock();
    file->FileName.Buffer = out;
    file->FileName.Length = (USHORT)(n * sizeof(WCHAR));
    file->FileName.MaximumLength = (USHORT)((LINK_NAME_LIMIT + 2) * sizeof(WCHAR));
    FsWbNameUnlock();
    if (old)
        ExFreePool(old);
    return STATUS_REPARSE;
too_long:
    ExFreePool(out);
    return STATUS_NAME_TOO_LONG;
}

static NTSTATUS NTAPI mimefs_create(PDEVICE_OBJECT device, PIRP irp)
{
    MIMEFS_VOLUME *vol = device->DeviceExtension;
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    PFILE_OBJECT file = stack->FileObject;
    ULONG options = stack->Parameters.Create.Options & 0x00FFFFFF;
    ULONG disposition = stack->Parameters.Create.Options >> 24;
    PIO_SECURITY_CONTEXT security = stack->Parameters.Create.SecurityContext;
    ACCESS_MASK access = security ? security->DesiredAccess : 0;
    /* user mode programs are held to file descriptors, the kernel and drivers are not. */
    BOOLEAN check = (stack->Flags & SL_FORCE_ACCESS_CHECK) && security && SeAccessCheckRequired();

    ULONG chars = file->FileName.Length / sizeof(WCHAR);
    /* an open by id names the file by its 8 or 16 byte id, with or without the backslash that follows the device. */
    BOOLEAN by_id = (options & FILE_OPEN_BY_FILE_ID) != 0;
    const WCHAR *name = file->FileName.Buffer;
    if (by_id) {
        if (chars && name[0] == '\\' && (chars == 5 || chars == 9)) {
            name++;
            chars--;
        }
        if (disposition != FILE_OPEN || (chars != 4 && chars != 8))
            return complete(irp, STATUS_INVALID_PARAMETER, 0);
    }
    if (vol->Gone)
        return complete(irp, STATUS_DEVICE_NOT_READY, 0);
    /* the volume itself, opened as \\.\C:, has no name under the device: it answers the ioctls of the drive. */
    if (!chars) {
        if (disposition != FILE_OPEN && disposition != FILE_OPEN_IF)
            return complete(irp, STATUS_OBJECT_NAME_COLLISION, 0);
        file->FsContext = nullptr;
        return complete(irp, STATUS_SUCCESS, FILE_OPENED);
    }
    /* the parts under a disk, \Device\Harddisk0\Partition1, and \Device\Harddisk0\DR0, are the drive too. */
    if (vol->Raw && disposition == FILE_OPEN &&
        ((chars >= 9 && !_wcsnicmp(name, L"Partition", 9)) || (chars == 3 && !_wcsnicmp(name, L"DR0", 3)))) {
        file->FsContext = nullptr;
        return complete(irp, STATUS_SUCCESS, FILE_OPENED);
    }
    if (chars > RTL_NUMBER_OF(((MimeFsOpen *)nullptr)->path))
        return complete(irp, STATUS_NAME_TOO_LONG, 0);
    /* reject wildcards and the characters ntfs refuses. */
    for (ULONG i = 0; i < chars && !by_id; i++) {
        WCHAR c = file->FileName.Buffer[i];
        if (c == '*' || c == '?' || c == '<' || c == '>' || c == '|' || c == '"' || (c == ':' && i != 1))
            return complete(irp, STATUS_OBJECT_NAME_INVALID, 0);
    }
    if (vol->HostVolume == MIME_FS_VOLUME_SYSTEM && !by_id) {
        const MimeRomEntry *rom = HalRomFind(file->FileName.Buffer, chars);
        if (rom)
            return create_rom(irp, file, rom, access, options, disposition, security, check);
    }
    ULONG flags = by_id ? MIME_FS_OPEN_BY_ID : 0;
    if (access & (FILE_READ_DATA | GENERIC_READ | GENERIC_ALL | MAXIMUM_ALLOWED | FILE_EXECUTE | GENERIC_EXECUTE))
        flags |= MIME_FS_OPEN_READ;
    if (access & (FILE_WRITE_DATA | FILE_APPEND_DATA | GENERIC_WRITE | GENERIC_ALL))
        flags |= MIME_FS_OPEN_WRITE;
    if (options & FILE_DIRECTORY_FILE)
        flags |= MIME_FS_OPEN_DIRECTORY;
    if (options & FILE_NON_DIRECTORY_FILE)
        flags |= MIME_FS_OPEN_NON_DIRECTORY;
    if (options & FILE_OPEN_REPARSE_POINT)
        flags |= MIME_FS_OPEN_REPARSE_POINT;
    if (check)
        flags |= MIME_FS_OPEN_WANT_SD;
    if ((flags & MIME_FS_OPEN_READ) && access_time_disabled())
        flags |= MIME_FS_OPEN_NO_ACCESS_TIME;
    /* a query by name only needs the attributes: the host answers without making a handle. */
    BOOLEAN stat_only = (stack->Flags & SL_OPEN_STAT_ONLY) != 0 && disposition == FILE_OPEN && !by_id &&
                        !(flags & MIME_FS_OPEN_WRITE) && !(file->Flags & FO_DELETE_ON_CLOSE);
    if (stat_only)
        flags |= MIME_FS_OPEN_STAT_ONLY;
    /*
     * a handle for the attributes alone, the way stat is made, is answered without a host handle. the host is asked
     * for one only when the handle needs it, which saves its open and its close.
     */
    BOOLEAN deferred = !stat_only && disposition == FILE_OPEN && !by_id &&
                       !(access & ~(ACCESS_MASK)(FILE_READ_ATTRIBUTES | SYNCHRONIZE)) && !(options & FILE_DELETE_ON_CLOSE) &&
                       !(file->Flags & FO_DELETE_ON_CLOSE);
    if (deferred)
        flags |= MIME_FS_OPEN_STAT_ONLY;
    BOOLEAN overwrite = disposition == FILE_OVERWRITE || disposition == FILE_OVERWRITE_IF || disposition == FILE_SUPERSEDE;
    ULONG host_disposition;
    switch (disposition) {
    case FILE_SUPERSEDE: host_disposition = MIME_FS_DISP_SUPERSEDE; break;
    case FILE_CREATE: host_disposition = MIME_FS_DISP_CREATE; break;
    case FILE_OPEN_IF: host_disposition = MIME_FS_DISP_OPEN_IF; break;
    case FILE_OVERWRITE: host_disposition = MIME_FS_DISP_OVERWRITE; break;
    case FILE_OVERWRITE_IF: host_disposition = MIME_FS_DISP_OVERWRITE_IF; break;
    default: host_disposition = MIME_FS_DISP_OPEN; break;
    }
    /*
     * a name asked about lately is answered from io/fsattr.c without allocating MimeFsOpen. otherwise the host is
     * asked, and the answer is kept if the directory is watched for host changes.
     */
    BOOLEAN keep = FALSE, info_watched = FALSE;
    LONG keep_token = 0, info_token = 0;
    ULONG64 hs;
    ACCESS_MASK granted = access;
    BOOLEAN checked = FALSE;
    ULONG64 host = 0;
    ULONG action = FILE_OPENED;
    ULONG req_flags = flags;
    MimeFsInfo opened = {};
    BOOLEAN directory = FALSE;
    /* read before the host is asked, so a descriptor stored meanwhile outdates what is kept of the answer. */
    ULONG64 sd_epoch = MimeFsSecurityEpoch();
    /* a plain open of a name known to be missing fails the same way, and its answer is kept when it is missing. */
    if (disposition == FILE_OPEN && !by_id) {
        BOOLEAN missing, path_missing = FALSE;
        MimeFsInfo known;
        MIMEFS_STORED stored;
        UCHAR sd_buf[sizeof(((MimeFsOpen *)nullptr)->sd_data)];
        BOOLEAN want_sd = check && (stat_only || deferred);
        if (FsAttrLookup(vol->HostVolume, &file->FileName, &missing, (stat_only || deferred) ? &path_missing : nullptr,
                         &known, want_sd ? &stored : nullptr,
                         want_sd ? sd_buf : nullptr)) {
            if (missing)
                return complete(irp, host_status(MIME_HC_STATUS_NOT_FOUND, path_missing), 0);
            /* an open of the wrong kind is the host's to refuse. a checked one needs the stored descriptors known too. */
            BOOLEAN kind = (known.attributes & FILE_ATTRIBUTE_DIRECTORY) ? !(options & FILE_NON_DIRECTORY_FILE)
                                                                         : !(options & FILE_DIRECTORY_FILE);
            /* a reparse point needs the host to follow the link or open the link handle itself. */
            BOOLEAN reparse_ok =
                !(known.attributes & FILE_ATTRIBUTE_REPARSE_POINT) || (stat_only && (options & FILE_OPEN_REPARSE_POINT));
            if ((stat_only || deferred) && kind && reparse_ok && (!check || stored.Status == MIME_HC_STATUS_OK)) {
                BOOLEAN cache_ok = TRUE;
                if (check) {
                    NTSTATUS allowed = MimeFsCheckOpen(vol->HostVolume, 0, &file->FileName,
                                                       (known.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0, access, options,
                                                       disposition, FALSE, &stored, &granted);
                    if (allowed == STATUS_MORE_PROCESSING_REQUIRED) {
                        /* needs the parent directory from the host: fall through and open with a host handle. */
                        flags &= ~(ULONG)MIME_FS_OPEN_STAT_ONLY;
                        deferred = FALSE;
                        cache_ok = FALSE;
                    } else if (!NT_SUCCESS(allowed)) {
                        SeTraceDenial("file", &file->FileName, access, allowed);
                        return complete(irp, allowed, 0);
                    } else {
                        checked = TRUE;
                    }
                }
                if (cache_ok) {
                    opened = known;
                    directory = (opened.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                    req_flags = flags;
                    goto have_opened;
                }
            } else if (check && (stat_only || deferred) && kind && reparse_ok) {
                /* the answer of the host with what is stored replaces the one kept without it. */
                keep = FsAttrBegin(vol->HostVolume, &file->FileName, TRUE, &keep_token);
            }
        } else {
            keep = FsAttrBegin(vol->HostVolume, &file->FileName, stat_only || deferred, &keep_token);
        }
    }

    MimeFsOpen *req = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(MimeFsOpen), KI_TAG('M', 'f', 'O', 'p'));
    if (!req) {
        if (keep)
            FsAttrKeep(vol->HostVolume, &file->FileName, ATTR_KEEP_NOTHING, nullptr, keep_token, nullptr, 0);
        return complete(irp, STATUS_INSUFFICIENT_RESOURCES, 0);
    }
    memcpy(req->path, name, chars * sizeof(WCHAR));
    req->path_chars = chars;
    req->volume = vol->HostVolume;
    req->flags = flags;
    req->disposition = host_disposition;
    /* Obtain the handle first. The subsequent security, share and mapped-file checks
       and the truncation all use the same open file description. */
    if (overwrite) {
        req->disposition = disposition == FILE_OVERWRITE ? MIME_FS_DISP_OPEN : MIME_FS_DISP_OPEN_IF;
        req->flags |= MIME_FS_OPEN_WRITE;
    }
    /* taken before the host looks, so a change made meanwhile is seen. */
    info_watched = !by_id && !stat_only && !(req->flags & MIME_FS_OPEN_WRITE) &&
                   FsAttrWatched(vol->HostVolume, &file->FileName, &info_token);
reopen:
    hs = HalHypercallUnlocked(MIME_HC_FS_OPEN, HalPhysicalOf(req), 0, 0, 0, 0, 0, nullptr);
    if (keep) {
        BOOLEAN found = hs == MIME_HC_STATUS_OK && !req->handle_out;
        BOOLEAN missing = hs == MIME_HC_STATUS_NOT_FOUND && req->action_out == 0;
        MIMEFS_STORED stored = {req->sd_status, req->sd_length, req->sd_distance, req->sd_data};
        FsAttrKeep(vol->HostVolume, &file->FileName, found ? ATTR_KEEP_FILE : missing ? ATTR_KEEP_MISSING : ATTR_KEEP_NOTHING,
                   &req->info_out, keep_token, (req->flags & MIME_FS_OPEN_WANT_SD) ? &stored : nullptr, sd_epoch);
        keep = FALSE;
    }
    if (hs == MIME_HC_STATUS_REPARSE) {
        ULONG tag = req->reparse_tag;
        NTSTATUS status = follow_link(vol, file, req);
        ExFreePool(req);
        return complete(irp, status, status == STATUS_REPARSE ? tag : 0);
    }
    if (hs != MIME_HC_STATUS_OK) {
        NTSTATUS status = host_status(hs, req->action_out == 1);
        if (SeTraceAccess)
            KiLogPrintf("the host refused the open of '%wZ': status %llu, parent missing %u", &file->FileName, hs, req->action_out);
        ExFreePool(req);
        return complete(irp, status, 0);
    }
    /* a link opened as itself reads its target through the handle, so it gets one at once. */
    if (deferred && (req->flags & MIME_FS_OPEN_STAT_ONLY) && (req->info_out.attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        req->flags &= ~(ULONG)MIME_FS_OPEN_STAT_ONLY;
        deferred = FALSE;
        goto reopen;
    }
    host = req->handle_out;
    action = req->action_out;
    req_flags = req->flags;
    opened = req->info_out;
    directory = (opened.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (by_id) {
        /* the file object takes the name the host found the id at. */
        ULONG found = req->path_chars;
        PWCHAR text = ExAllocatePool2(POOL_FLAG_NON_PAGED, (found + 1) * sizeof(WCHAR), KI_TAG('I', 'o', 'F', 'n'));
        if (!text) {
            if (host)
                HalHypercallUnlocked(MIME_HC_FS_CLOSE, host, 0, 0, 0, 0, 0, nullptr);
            ExFreePool(req);
            return complete(irp, STATUS_INSUFFICIENT_RESOURCES, 0);
        }
        memcpy(text, req->path, found * sizeof(WCHAR));
        text[found] = 0;
        ExFreePool(file->FileName.Buffer);
        file->FileName.Buffer = text;
        file->FileName.Length = (USHORT)(found * sizeof(WCHAR));
        file->FileName.MaximumLength = (USHORT)((found + 1) * sizeof(WCHAR));
        chars = found;
    }

    if (check && (!checked || action == FILE_CREATED)) {
        MIMEFS_STORED known = {req->sd_status, req->sd_length, req->sd_distance, req->sd_data};
        NTSTATUS allowed = MimeFsCheckOpen(vol->HostVolume, host, &file->FileName, directory, access, options, disposition,
                                           action == FILE_CREATED, &known, &granted);
        if (allowed == STATUS_MORE_PROCESSING_REQUIRED && !host) {
            /* a query by name that needs the parent directory: reopen with a handle so the host can be asked more. */
            req->flags &= ~(ULONG)MIME_FS_OPEN_STAT_ONLY;
            deferred = FALSE;
            goto reopen;
        }
        if (!NT_SUCCESS(allowed)) {
            SeTraceDenial("file", &file->FileName, access, allowed);
            /* a file created by a refused open is not left behind. */
            if (host && action == FILE_CREATED)
                HalHypercallUnlocked(MIME_HC_FS_DELETE, host, 1, 0, 0, 0, 0, nullptr);
            if (host)
                HalHypercallUnlocked(MIME_HC_FS_CLOSE, host, 0, 0, 0, 0, 0, nullptr);
            ExFreePool(req);
            return complete(irp, allowed, 0);
        }
        checked = TRUE;
    }
    ExFreePool(req);

have_opened:
    /* Drain the file we actually resolved, including opens through a hard link or by ID.
       Overwrite drains under its share reservation in FsWbSetSize. */
    if (!directory && action == FILE_OPENED && !overwrite) {
        ULONG_PTR drained = 0;
        NTSTATUS synced = FsWbFlushRange(vol->HostVolume, opened.file_id, 0, ~0ull, &drained);
        if (NT_SUCCESS(synced) && drained) {
            info_watched = FALSE;
            FsAttrChanged(vol->HostVolume, file->FileName.Buffer, chars, FALSE);
            if (host) {
                MimeFsInfo *fresh = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*fresh), KI_TAG('M', 'f', 'I', 'n'));
                if (!fresh)
                    synced = STATUS_INSUFFICIENT_RESOURCES;
                else {
                    synced = host_status(HalHypercallUnlocked(MIME_HC_FS_QUERY, host, HalPhysicalOf(fresh), 0, 0, 0, 0,
                                                               nullptr), FALSE);
                    if (NT_SUCCESS(synced))
                        opened = *fresh;
                    ExFreePool(fresh);
                }
            } else {
                MimeFsInfo fresh;
                if (!stat_name(vol->HostVolume, file->FileName.Buffer, chars, &fresh) || fresh.file_id != opened.file_id)
                    synced = STATUS_OBJECT_NAME_NOT_FOUND;
                else
                    opened = fresh;
            }
        }
        if (!NT_SUCCESS(synced)) {
            if (host)
                HalHypercallUnlocked(MIME_HC_FS_CLOSE, host, 0, 0, 0, 0, 0, nullptr);
            return complete(irp, synced, 0);
        }
    }
    MIMEFS_FCB *fcb = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(MIMEFS_FCB), KI_TAG('M', 'f', 'F', 'c'));
    if (!fcb) {
        if (host)
            HalHypercallUnlocked(MIME_HC_FS_CLOSE, host, 0, 0, 0, 0, 0, nullptr);
        return complete(irp, STATUS_INSUFFICIENT_RESOURCES, 0);
    }
    if ((file->Flags & FO_DELETE_ON_CLOSE) && action == FILE_OPENED && !directory &&
        FsWbIsImageMapped(vol->HostVolume, opened.file_id)) {
        ExFreePool(fcb);
        if (host)
            HalHypercallUnlocked(MIME_HC_FS_CLOSE, host, 0, 0, 0, 0, 0, nullptr);
        return complete(irp, STATUS_CANNOT_DELETE, 0);
    }
    memset(fcb, 0, sizeof(*fcb));
    fcb->Volume = vol->HostVolume;
    fcb->FileId = opened.file_id;
    fcb->IsRoot = chars == 0 || (chars == 1 && file->FileName.Buffer[0] == '\\');
    /* the other opens of the file have their say once the descriptor has had its own, as on windows. */
    /* a deferred open counts as a handle too: a file with a handle open is not replaced by a rename. */
    fcb->Deferred = deferred && !host;
    if ((host && !(req_flags & MIME_FS_OPEN_STAT_ONLY)) || fcb->Deferred) {
        ACCESS_MASK share_access = access;
        if (overwrite && action == FILE_OPENED && !directory) {
            share_access |= FILE_WRITE_DATA; /* the host handle will truncate this file */
            if (disposition == FILE_SUPERSEDE)
                share_access |= DELETE;
        }
        /* Admission and rename publication share one lock. Recheck the resolved
         * name after the host open so a paused opener cannot register an old
         * spelling after its entry moved. */
        ExAcquireFastMutex(&g_rename_lock);
        NTSTATUS admission = STATUS_SUCCESS;
        if (!by_id && action == FILE_OPENED) {
            MimeFsInfo current;
            admission = stat_name_status(vol->HostVolume, file->FileName.Buffer, chars, &current);
            if (NT_SUCCESS(admission) && current.file_id != opened.file_id)
                admission = STATUS_FILE_DELETED;
        }
        if (!NT_SUCCESS(admission)) {
            ExReleaseFastMutex(&g_rename_lock);
            ExFreePool(fcb);
            if (host)
                HalHypercallUnlocked(MIME_HC_FS_CLOSE, host, 0, 0, 0, 0, 0, nullptr);
            return complete(irp, admission, 0);
        }
        fcb->OpenFile = file;
        NTSTATUS shared = share_open(fcb, share_bits(share_access, stack->Parameters.Create.ShareAccess));
        ExReleaseFastMutex(&g_rename_lock);
        if (!NT_SUCCESS(shared)) {
            ExFreePool(fcb);
            if (host)
                HalHypercallUnlocked(MIME_HC_FS_CLOSE, host, 0, 0, 0, 0, 0, nullptr);
            return complete(irp, shared, 0);
        }
    }
    fcb->HostHandle = host;
    fcb->StatOnly = (req_flags & MIME_FS_OPEN_STAT_ONLY) != 0 && !fcb->Deferred;
    if (fcb->Deferred) {
        fcb->DeferredFlags = req_flags & ~(ULONG)(MIME_FS_OPEN_STAT_ONLY | MIME_FS_OPEN_WANT_SD);
        fcb->OpenInfoWatched = info_watched;
        fcb->OpenInfoToken = info_token;
        fcb->OpenInfoTime = (LONGLONG)KeQueryInterruptTime();
    }
    fcb->OpenInfo = opened;
    fcb->Directory = directory;
    fcb->Link = (opened.attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 && host != 0;
    fcb->Access = granted;
    fcb->NoAccessTime = (req_flags & MIME_FS_OPEN_NO_ACCESS_TIME) != 0;
    fcb->Buffered = (req_flags & MIME_FS_OPEN_WRITE) && !(options & (FILE_WRITE_THROUGH | FILE_NO_INTERMEDIATE_BUFFERING));
    if (!fcb->Directory && !fcb->StatOnly && !fcb->Deferred && !fcb->Link)
        FsWbOpen(&fcb->Wb, vol->HostVolume, opened.file_id, host, &file->FileName);
    if (overwrite && action == FILE_OPENED && !directory) {
        ULONG kept = opened.attributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM);
        /* A completed rename can replace the original open buffer once
         * share_open has registered this file. */
        FsWbNameLock();
        ULONG current = file->FileName.Length / sizeof(WCHAR), leaf = current;
        while (leaf && file->FileName.Buffer[leaf - 1] != L'\\')
            leaf--;
        BOOLEAN dotted = leaf < current && file->FileName.Buffer[leaf] == '.';
        FsWbNameUnlock();
        NTSTATUS status = STATUS_ACCESS_DENIED;
        if (!fcb->Link && (!(kept & ~(ULONG)stack->Parameters.Create.FileAttributes) || dotted))
            status = FsWbSetSize(&fcb->Wb, 0, FALSE);
        if (!NT_SUCCESS(status)) {
            share_close(fcb, TRUE);
            HalHypercallUnlocked(MIME_HC_FS_CLOSE, host, 0, 0, 0, 0, 0, nullptr);
            ExFreePool(fcb);
            return complete(irp, status, 0);
        }
        action = disposition == FILE_SUPERSEDE ? FILE_SUPERSEDED : FILE_OVERWRITTEN;
        fcb->OpenInfo.size = opened.size = 0;
        fcb->OpenInfo.allocation_size = opened.allocation_size = 0;
    }
    if (!fcb->Directory && !fcb->StatOnly && !fcb->Deferred && !fcb->Link) {
        if (req_flags & MIME_FS_OPEN_WRITE || action != FILE_OPENED)
            FsCacheInvalidate(fcb->Volume, fcb->FileId);
        else
            fcb->Cache = FsCacheOpen(fcb->Volume, &opened);
        if (fcb->Cache && !(granted & (FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_ATTRIBUTES | FILE_WRITE_EA)) &&
            opened.links <= 1 && !(file->Flags & FO_DELETE_ON_CLOSE)) {
            fcb->OpenInfoWatched = info_watched;
            fcb->OpenInfoToken = info_token;
            fcb->OpenInfoTime = (LONGLONG)KeQueryInterruptTime();
        }
    }
    fcb->DeleteOnClose = (file->Flags & FO_DELETE_ON_CLOSE) != 0;
    if (action == FILE_CREATED) {
        NTSTATUS status = MimeFsAssignNewFile(vol->HostVolume, host, &file->FileName, fcb->Directory,
                                              security ? security->SecurityDescriptor : nullptr, KeGetPreviousMode());
        if (!NT_SUCCESS(status)) {
            if (SeTraceAccess)
                KiLogPrintf("the descriptor of '%wZ' cannot be kept: %08x", &file->FileName, status);
            /* a file the creator may not create that way is not left behind. */
            HalHypercallUnlocked(MIME_HC_FS_DELETE, host, 1, 0, 0, 0, 0, nullptr);
            HalHypercallUnlocked(MIME_HC_FS_CLOSE, host, 0, 0, 0, 0, 0, nullptr);
            FsCacheInvalidate(fcb->Volume, fcb->FileId);
            if (fcb->Cache)
                FsCacheClose(fcb->Cache);
            share_close(fcb, TRUE);
            ExFreePool(fcb);
            return complete(irp, status, 0);
        }
        /* the attributes a new file is made with, which windows keeps with the archive one. */
        ULONG made = stack->Parameters.Create.FileAttributes &
                     (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_TEMPORARY);
        MimeFsBasic *change = made ? ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*change), KI_TAG('M', 'f', 'B', 's')) : nullptr;
        if (change) {
            memset(change, 0, sizeof(*change));
            change->attributes = made | (fcb->Directory ? 0 : FILE_ATTRIBUTE_ARCHIVE);
            change->mask = MIME_FS_BASIC_READONLY;
            HalHypercallUnlocked(MIME_HC_FS_SET_BASIC, host, HalPhysicalOf(change), 0, 0, 0, 0, nullptr);
            ExFreePool(change);
        }
    }
    if (fcb->Directory)
        file->Flags |= FO_DIRECTORY_FILE;
    else if (!fcb->StatOnly && !fcb->Link) {
        fcb->SectionPointers.SharedCacheMap = &g_native_cache_map;
        file->SectionObjectPointer = &fcb->SectionPointers;
    }
    file->FsContext = fcb;
    if (checked) {
        /* the handle gets what the descriptor granted, and the file object agrees. */
        security->GrantedAccess = granted;
        security->Checked = TRUE;
        file->ReadAccess = (granted & (FILE_READ_DATA | FILE_EXECUTE)) != 0;
        file->WriteAccess = (granted & (FILE_WRITE_DATA | FILE_APPEND_DATA)) != 0;
        file->DeleteAccess = (granted & DELETE) != 0;
    }
    if (action == FILE_CREATED)
        FsNotifyReport(vol->HostVolume, &file->FileName, FILE_ACTION_ADDED,
                       fcb->Directory ? FILE_NOTIFY_CHANGE_DIR_NAME : FILE_NOTIFY_CHANGE_FILE_NAME);
    else if (action == FILE_OVERWRITTEN || action == FILE_SUPERSEDED)
        FsNotifyReport(vol->HostVolume, &file->FileName, FILE_ACTION_MODIFIED,
                       FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE);
    return complete(irp, STATUS_SUCCESS, action);
}

static NTSTATUS NTAPI mimefs_cleanup(PDEVICE_OBJECT device, PIRP irp)
{
    PFILE_OBJECT file = IoGetCurrentIrpStackLocation(irp)->FileObject;
    MIMEFS_FCB *fcb = file->FsContext;
    if (fcb && !fcb->Rom && fcb->Directory)
        FsNotifyCleanup(file);
    /* the last handle is closing: flush its buffer before anything can look at the file again. */
    NTSTATUS status = STATUS_SUCCESS;
    if (fcb && !fcb->Rom && !fcb->Directory)
        status = FsWbSync(&fcb->Wb);
    NTSTATUS durable = fcb ? __atomic_load_n(&fcb->JournalSyncError, __ATOMIC_ACQUIRE) : STATUS_SUCCESS;
    if (NT_SUCCESS(status) && !NT_SUCCESS(durable))
        status = durable;
    /* and the open no longer stands in the way of others. */
    if (fcb && !fcb->Rom)
        share_close(fcb, FALSE);
    return complete(irp, status, 0);
}

static NTSTATUS NTAPI mimefs_close(PDEVICE_OBJECT device, PIRP irp)
{
    PFILE_OBJECT file = IoGetCurrentIrpStackLocation(irp)->FileObject;
    MIMEFS_FCB *fcb = file->FsContext;
    NTSTATUS durable = fcb ? __atomic_load_n(&fcb->JournalSyncError, __ATOMIC_ACQUIRE) : STATUS_SUCCESS;
    file->SectionObjectPointer = nullptr;
    if (fcb && fcb->Rom) {
        if (fcb->Genuine)
            HalHypercallUnlocked(MIME_HC_FS_CLOSE, fcb->Genuine, 0, 0, 0, 0, 0, nullptr);
        ExFreePool(fcb);
        file->FsContext = nullptr;
    } else if (fcb) {
        share_close(fcb, TRUE);
        if (fcb->Cache)
            FsCacheClose(fcb->Cache);
        /* like ntfs, whose MmFlushImageSection fails while an image of the file is in use, a mapped image or a
           loaded driver outlives the delete asked of it: the file stays. */
        if (fcb->DeleteOnClose && !fcb->Directory && FsWbIsImageMapped(fcb->Volume, fcb->FileId))
            fcb->DeleteOnClose = FALSE;
        if (fcb->DeleteOnClose)
            FsCacheInvalidate(fcb->Volume, fcb->FileId);
        if (fcb->DeleteOnClose) {
            ULONG64 hs = HalHypercallUnlocked(MIME_HC_FS_DELETE, fcb->HostHandle, 1, 0, 0, 0, 0, nullptr);
            if (hs == MIME_HC_STATUS_OK)
                FsNotifyReport(fcb->Volume, &file->FileName, FILE_ACTION_REMOVED,
                               fcb->Directory ? FILE_NOTIFY_CHANGE_DIR_NAME : FILE_NOTIFY_CHANGE_FILE_NAME);
        }
        if (fcb->Batch)
            MmFreeContiguousPages(fcb->Batch, DIR_BATCH * sizeof(*fcb->Batch));
        file->FsContext = nullptr;
        if (!FsWbFinishClose(&fcb->Wb, fcb, &file->FileName)) {
            if (fcb->HostHandle)
                HalHypercallUnlocked(MIME_HC_FS_CLOSE, fcb->HostHandle, 0, 0, 0, 0, 0, nullptr);
            ExFreePool(fcb);
        }
    }
    return complete(irp, NT_SUCCESS(durable) ? STATUS_SUCCESS : durable, 0);
}

/* a read sets the access time of the file, at most once a second for a handle. */
static void touch_access(MIMEFS_FCB *fcb)
{
    if (fcb->NoAccessTime || !fcb->HostHandle)
        return;
    LARGE_INTEGER now;
    KeQuerySystemTime(&now);
    if (fcb->LastTouch && now.QuadPart - fcb->LastTouch < 10000000)
        return;
    fcb->LastTouch = now.QuadPart;
    MimeFsBasic *touch = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*touch), KI_TAG('M', 'f', 'B', 's'));
    if (!touch)
        return;
    memset(touch, 0, sizeof(*touch));
    touch->mask = MIME_FS_BASIC_TOUCH;
    HalHypercallUnlocked(MIME_HC_FS_SET_BASIC, fcb->HostHandle, HalPhysicalOf(touch), 0, 0, 0, 0, nullptr);
    ExFreePool(touch);
}

/* the offset of a write that goes to the end of the file, whatever that is when it happens. */
#define MIMEFS_WRITE_TO_END (~0ull)
/* the most one append puts in a single step. */
#define MIMEFS_APPEND_MAX (1024 * 1024)

/*
 * the host puts the data at the end of the file in one step, so writers that append never write over each other, and
 * says where it went. buffers held for the file go first, as the end they would move is not known yet.
 */
static NTSTATUS mimefs_append(PIRP irp, PIO_STACK_LOCATION stack, MIMEFS_FCB *fcb, const UCHAR *user, ULONG length)
{
    FsCacheInvalidate(fcb->Volume, fcb->FileId);
    NTSTATUS status = FsWbSync(&fcb->Wb);
    if (!NT_SUCCESS(status))
        return complete(irp, status, 0);
    ULONG capacity = length < MIMEFS_APPEND_MAX ? length : MIMEFS_APPEND_MAX;
    ULONG count_offset = (capacity + 7) & ~7u;
    PUCHAR bounce = ExAllocatePool2(POOL_FLAG_NON_PAGED, count_offset + sizeof(ULONG64), KI_TAG('M', 'f', 'B', 'n'));
    if (!bounce)
        return complete(irp, STATUS_INSUFFICIENT_RESOURCES, 0);
    ULONG64 bounce_pa = HalPhysicalOf(bounce);
    ULONG done = 0;
    ULONG64 end = 0;
    while (done < length) {
        ULONG n = length - done < MIMEFS_APPEND_MAX ? length - done : MIMEFS_APPEND_MAX;
        memcpy(bounce, user + done, n);
        ULONG64 start = 0;
        ULONG64 *written = (ULONG64 *)(bounce + count_offset);
        *written = ~0ull; /* a successful counted append must fill this field */
        ULONG64 hs = HalHypercallUnlocked(MIME_HC_FS_APPEND, fcb->HostHandle, 0, bounce_pa, n,
                                         HalPhysicalOf(written), 0, &start);
        if (hs != MIME_HC_STATUS_OK) {
            status = host_status(hs, FALSE);
            break;
        }
        if (*written > n) {
            status = STATUS_DATA_ERROR;
            break;
        }
        done += (ULONG)*written;
        if (*written)
            end = start <= 0x7fffffffffffffffULL - *written ? start + *written : ~0ull;
        if (*written < n) {
            status = STATUS_DISK_FULL;
            break;
        }
    }
    ExFreePool(bounce);
    if (done) {
        PFILE_OBJECT file = stack->FileObject;
        if ((file->Flags & FO_SYNCHRONOUS_IO) && end != ~0ull)
            file->CurrentByteOffset.QuadPart = (LONGLONG)end;
        FsNotifyReport(fcb->Volume, &file->FileName, FILE_ACTION_MODIFIED, FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE);
    }
    return complete(irp, status, done);
}

/* -------------------------------------------------- the first sectors of the drive */

/*
 * A virtual GPT disk view of the existing host-backed volume, not the host's physical partition table.
 * There is one data partition, with primary and backup GPT metadata outside its filesystem capacity.
 * No EFI/recovery/MSR partitions or host disk identities are invented. This is a read-only metadata view.
 */
#define GPT_ENTRIES 128
#define GPT_AREA (GPT_ENTRIES * 128)
#define GPT_FIRST 34ull
#define GPT_OVERHEAD ((GPT_FIRST + 33ull) * 512ull)

static const UCHAR gpt_basic[16] = {0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
                                  0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7};

static ULONG volume_disk_number(const MIMEFS_VOLUME *vol)
{
    return vol->HostVolume >= MIME_FS_VOLUME_DRIVE ? vol->HostVolume - MIME_FS_VOLUME_DRIVE : vol->HostVolume;
}

static ULONG volume_partition_number(const MIMEFS_VOLUME *vol)
{
    return vol->HostVolume >= MIME_FS_VOLUME_DRIVE ? 1 : vol->HostVolume + 1;
}

static void volume_numbers(MIMEFS_VOLUME *vol)
{
    vol->DeviceNumber = volume_disk_number(vol);
    vol->PartitionNumber = vol->Raw ? 0 : volume_partition_number(vol);
}

static void partition_guid(const MIMEFS_VOLUME *vol, PUCHAR out)
{
    /* Keep the existing C: partition fingerprint (legacy gpt_guid(..., 4)). Mount-manager volume GUIDs are
     * independent aliases; do not replace the partition GUID with the letter-derived volume name. */
    UCHAR index = (UCHAR)(4 + volume_disk_number(vol));
    memcpy(out, HalBootInfo->system_uuid, 16);
    out[0] ^= (UCHAR)(index * 0x5B);
    out[8] += index;
    out[6] = (UCHAR)((out[6] & 0x0F) | 0x40);
    out[8] = (UCHAR)((out[8] & 0x3F) | 0x80);
}

static NTSTATUS disk_bytes(MIMEFS_VOLUME *vol, ULONGLONG *bytes)
{
    NTSTATUS status = volume_bytes(vol, bytes);
    if (NT_SUCCESS(status)) {
        if (*bytes > INT64_MAX - GPT_OVERHEAD)
            return STATUS_INTEGER_OVERFLOW;
        *bytes += GPT_OVERHEAD;
    }
    return status;
}

static ULONG gpt_crc(const UCHAR *data, ULONG length)
{
    ULONG crc = 0xFFFFFFFF;
    for (ULONG i = 0; i < length; i++) {
        crc ^= data[i];
        for (ULONG bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

static void put32(UCHAR *at, ULONG value)
{
    memcpy(at, &value, sizeof(value));
}

static void put64(UCHAR *at, ULONG64 value)
{
    memcpy(at, &value, sizeof(value));
}

static void gpt_guid(const MIMEFS_VOLUME *vol, PUCHAR out)
{
    memcpy(out, HalBootInfo->system_uuid, 16);
    ULONG number = volume_disk_number(vol);
    for (ULONG i = 0; i < sizeof(number); i++)
        out[i] ^= (UCHAR)(number >> (i * 8));
    out[6] = (UCHAR)((out[6] & 0x0F) | 0x40);
    out[8] = (UCHAR)((out[8] & 0x3F) | 0x80);
}

static ULONGLONG gpt_attributes(const MIMEFS_VOLUME *vol)
{
    return (vol->DriveFlags & MIME_FS_DRIVE_READ_ONLY) ? 0x1000000000000000ull : 0;
}

/* PARTITION_INFORMATION_EX: padding and BOOLEAN fields are zero, not an invented ordinal at byte 4. */
static void partition_info(MIMEFS_VOLUME *vol, PUCHAR out, ULONGLONG bytes)
{
    memset(out, 0, 144);
    put32(out, 1);
    put64(out + 8, GPT_FIRST * 512);
    put64(out + 16, bytes);
    put32(out + 24, volume_partition_number(vol));
    memcpy(out + 32, gpt_basic, 16);
    partition_guid(vol, out + 48);
    put64(out + 64, gpt_attributes(vol));
    static const WCHAR name[] = L"Mime data volume";
    memcpy(out + 72, name, sizeof(name));
}

static void gpt_header(MIMEFS_VOLUME *vol, PUCHAR header, ULONG64 total, ULONG crc, BOOLEAN backup)
{
    memset(header, 0, 512);
    memcpy(header, "EFI PART", 8);
    put32(header + 8, 0x00010000);
    put32(header + 12, 92);
    put64(header + 24, backup ? total - 1 : 1);
    put64(header + 32, backup ? 1 : total - 1);
    put64(header + 40, GPT_FIRST);
    put64(header + 48, total - 34);
    gpt_guid(vol, header + 56);
    put64(header + 72, backup ? total - 33 : 2);
    put32(header + 80, GPT_ENTRIES);
    put32(header + 84, 128);
    put32(header + 88, crc);
    put32(header + 16, gpt_crc(header, 92));
}

static NTSTATUS disk_read(PIRP irp, PIO_STACK_LOCATION stack, MIMEFS_VOLUME *vol)
{
    ULONG length = stack->Parameters.Read.Length;
    ULONG64 offset = (ULONG64)stack->Parameters.Read.ByteOffset.QuadPart;
    ULONGLONG bytes;
    NTSTATUS status = disk_bytes(vol, &bytes);
    if (!NT_SUCCESS(status))
        return complete(irp, status, 0);
    if (offset >= bytes)
        return complete(irp, STATUS_END_OF_FILE, 0);
    if (length > bytes - offset)
        length = (ULONG)(bytes - offset);
    if (!length)
        return complete(irp, STATUS_SUCCESS, 0);

    ULONG64 total = bytes / 512;
    UCHAR *area = ExAllocatePool2(POOL_FLAG_NON_PAGED, 512 + 512 + GPT_AREA + 512, KI_TAG('D', 's', 'k', 'S'));
    if (!area)
        return complete(irp, STATUS_INSUFFICIENT_RESOURCES, 0);
    UCHAR *mbr = area, *header = area + 512, *entries = area + 1024;
    memset(area, 0, 512 + 512 + GPT_AREA + 512);

    /* the protective mbr covers the disk with a single type 0xee partition. */
    UCHAR *entry = mbr + 446;
    entry[1] = 0x00;
    entry[2] = 0x02;
    entry[3] = 0x00;
    entry[4] = 0xEE;
    entry[5] = 0xFF;
    entry[6] = 0xFF;
    entry[7] = 0xFF;
    put32(entry + 8, 1);
    put32(entry + 12, total - 1 > 0xFFFFFFFFull ? 0xFFFFFFFFu : (ULONG)(total - 1));
    mbr[510] = 0x55;
    mbr[511] = 0xAA;

    UCHAR *part = entries + (volume_partition_number(vol) - 1) * 128;
    memcpy(part, gpt_basic, 16);
    partition_guid(vol, part + 16);
    put64(part + 32, GPT_FIRST);
    put64(part + 40, total - 34);
    put64(part + 48, gpt_attributes(vol));
    static const WCHAR name[] = L"Mime data volume";
    memcpy(part + 56, name, sizeof(name));
    ULONG crc = gpt_crc(entries, GPT_AREA);
    gpt_header(vol, header, total, crc, FALSE);
    UCHAR *backup = entries + GPT_AREA;
    gpt_header(vol, backup, total, crc, TRUE);

    /* the answered part of the sector table, wherever the read lands in it. */
    struct {
        ULONG64 At;
        ULONG Length;
        PUCHAR Data;
    } parts[] = {{0, 512, mbr}, {512, 512, header}, {1024, GPT_AREA, entries},
                 {(total - 33) * 512, GPT_AREA, entries}, {(total - 1) * 512, 512, backup}};
    PUCHAR out = irp->UserBuffer;
    memset(out, 0, length);
    for (ULONG i = 0; i < RTL_NUMBER_OF(parts); i++) {
        ULONG64 from = parts[i].At, to = parts[i].At + parts[i].Length;
        if (offset + length <= from || offset >= to)
            continue;
        ULONG64 start = offset > from ? offset : from;
        ULONG64 end = offset + length < to ? offset + length : to;
        memcpy(out + (start - offset), parts[i].Data + (start - from), (SIZE_T)(end - start));
    }
    ExFreePool(area);
    return complete(irp, STATUS_SUCCESS, length);
}

static NTSTATUS NTAPI read_write(PDEVICE_OBJECT device, PIRP irp);

/* With an I/O-manager bounce the host reads into that physical buffer.
 * Other callers can supply arbitrary kernel buffers, so stage those reads. */
static NTSTATUS read_genuine(MIMEFS_FCB *fcb, ULONG64 offset, PUCHAR output, ULONG length,
                             BOOLEAN caller_bounce, PULONG read)
{
    *read = 0;
    ULONG64 handle = ensure_genuine(fcb);
    if (!handle)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (offset >= fcb->GenuineSize)
        return STATUS_END_OF_FILE;
    ULONG remaining = fcb->GenuineSize - offset < length ? (ULONG)(fcb->GenuineSize - offset) : length;
    ULONG capacity = remaining < MIMEFS_CHUNK ? remaining : MIMEFS_CHUNK;
    PUCHAR bounce = caller_bounce ? output :
        ExAllocatePool2(POOL_FLAG_NON_PAGED, capacity, KI_TAG('M', 'f', 'B', 'n'));
    if (!bounce)
        return STATUS_INSUFFICIENT_RESOURCES;
    ULONG64 physical = HalPhysicalOf(bounce);
    ULONG done = 0;
    NTSTATUS status = STATUS_SUCCESS;
    while (done < remaining) {
        ULONG count = remaining - done < capacity ? remaining - done : capacity;
        ULONG64 got = 0;
        ULONG64 hs = HalHypercallUnlocked(MIME_HC_FS_READ, handle, offset + done, physical, count, 0, 0, &got);
        if (hs != MIME_HC_STATUS_OK || got > count) {
            status = hs == MIME_HC_STATUS_OK ? STATUS_DATA_ERROR : host_status(hs, FALSE);
            break;
        }
        if (!caller_bounce && got)
            memcpy(output + done, bounce, got);
        done += (ULONG)got;
        if (got < count)
            break;
    }
    if (!caller_bounce)
        ExFreePool(bounce);
    *read = done;
    return NT_SUCCESS(status) && !done ? STATUS_END_OF_FILE : status;
}

/* The I/O manager holds the file and has checked byte-range locks. An
 * attached filter must still see the request through the normal dispatch. */
BOOLEAN MimeFsReadGenuineIntoBounce(PFILE_OBJECT file, ULONG64 offset, PUCHAR buffer, ULONG length,
                                    PIO_STATUS_BLOCK io)
{
    if (length > MIMEFS_CHUNK || MmVerifyPool || !IopIsMimeFs(file))
        return FALSE;
    MIMEFS_FCB *fcb = file->FsContext;
    if (!fcb || fcb->Directory || fcb->Link || !fcb->Rom || !fcb->Rom->genuine ||
        __atomic_load_n(&file->DeviceObject->AttachedDevice, __ATOMIC_ACQUIRE))
        return FALSE;
    ULONG read;
    io->Status = read_genuine(fcb, offset, buffer, length, TRUE, &read);
    io->Information = read;
    return TRUE;
}

/* a file with a section that copies it is read and written with what the views of the section hold, see mm/section.c. */
static NTSTATUS NTAPI mimefs_read_write(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    PFILE_OBJECT file = stack->FileObject;
    MIMEFS_FCB *fcb = file->FsContext;
    ULONG length = stack->Parameters.Read.Length;
    ULONG64 offset = (ULONG64)stack->Parameters.Read.ByteOffset.QuadPart;
    BOOLEAN write = stack->MajorFunction == IRP_MJ_WRITE;
    BOOLEAN append = write && offset == MIMEFS_WRITE_TO_END;
    if (write && fcb) {
        NTSTATUS error = __atomic_load_n(&fcb->JournalSyncError, __ATOMIC_ACQUIRE);
        if (!NT_SUCCESS(error))
            return complete(irp, error, 0);
    }
    FS_IO_RANGE range = {};
    if (append || (irp->RequestorMode == UserMode && !(irp->Flags & IRP_PAGING_IO))) {
        NTSTATUS checked = FsLocksBeginIo(&range, file, IoGetRequestorProcess(irp), write,
                                          offset, length, stack->Parameters.Read.Key, append);
        if (!NT_SUCCESS(checked))
            return complete(irp, checked, 0);
    }
    NTSTATUS status = STATUS_SUCCESS;
    if (length && !append && __atomic_load_n(&MmWriteBackSections, __ATOMIC_ACQUIRE) &&
        fcb && !fcb->Rom && !fcb->Directory && !fcb->Link)
        status = MmSyncMappedFile(fcb->Volume, fcb->FileId, offset, length);
    status = NT_SUCCESS(status) ? read_write(device, irp) : complete(irp, status, 0);
    FsLocksEndIo(&range);
    return status;
}

static NTSTATUS NTAPI read_write(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    MIMEFS_FCB *fcb = stack->FileObject->FsContext;
    BOOLEAN write = stack->MajorFunction == IRP_MJ_WRITE;
    if (!fcb) {
        MIMEFS_VOLUME *raw = device->DeviceExtension;
        if (!raw->Raw)
            return complete(irp, STATUS_INVALID_HANDLE, 0);
        if (write)
            return complete(irp, STATUS_MEDIA_WRITE_PROTECTED, 0);
        return disk_read(irp, stack, raw);
    }
    if (fcb->Directory)
        return complete(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    /* the link has no data. */
    if (fcb->Link)
        return complete(irp, write ? STATUS_ACCESS_DENIED : STATUS_END_OF_FILE, 0);
    ULONG length = stack->Parameters.Read.Length;
    ULONG64 offset = (ULONG64)stack->Parameters.Read.ByteOffset.QuadPart;
    PUCHAR user = irp->UserBuffer;
    if (!length)
        return complete(irp, STATUS_SUCCESS, 0);
    if (fcb->Rom) {
        if (write)
            return complete(irp, STATUS_ACCESS_DENIED, 0);
        /* microsoft's copy is open: reads of the file come from it, byte for byte, through the host handle. */
        if (fcb->Rom->genuine) {
            ULONG read;
            NTSTATUS status = read_genuine(fcb, offset, user, length, FALSE, &read);
            return complete(irp, status, read);
        }
        if (offset >= fcb->Rom->size)
            return complete(irp, STATUS_END_OF_FILE, 0);
        ULONG read = fcb->Rom->size - offset < length ? (ULONG)(fcb->Rom->size - offset) : length;
        memcpy(user, (const UCHAR *)HalPhysmap(HalRomPhysical(fcb->Rom)) + offset, read);
        return complete(irp, STATUS_SUCCESS, read);
    }
    if (write && offset == MIMEFS_WRITE_TO_END)
        return mimefs_append(irp, stack, fcb, user, length);
    if (write) {
        FsCacheInvalidate(fcb->Volume, fcb->FileId);
        NTSTATUS kept;
        if (fcb->Buffered && FsWbWrite(&fcb->Wb, offset, user, length, &kept)) {
            if (NT_SUCCESS(kept))
                FsNotifyReport(fcb->Volume, &stack->FileObject->FileName, FILE_ACTION_MODIFIED,
                               FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE);
            return complete(irp, kept, NT_SUCCESS(kept) ? length : 0);
        }
    }
    if (!write)
        touch_access(fcb);
    /* host reads and writes stay ordered with what handles buffered for the file. */
    NTSTATUS synced = FsWbSync(&fcb->Wb);
    if (!NT_SUCCESS(synced))
        return complete(irp, synced, 0);
    ULONG cached;
    if (!write && fcb->Cache && FsCacheRead(fcb->Cache, fcb->HostHandle, offset, user, length, &cached))
        return complete(irp, cached ? STATUS_SUCCESS : STATUS_END_OF_FILE, cached);
    /* The I/O manager already stages user reads in a nonpaged buffer.
     * Reuse it only for single transfers entirely in the linear RAM map.
     * Keep the normal IRP, range locks, cache, sync and completion paths. */
    ULONG64 host_handle = __atomic_load_n(&fcb->HostHandle, __ATOMIC_ACQUIRE);
    if (!write && host_handle && length <= MIMEFS_CHUNK && !MmVerifyPool &&
        (ULONG_PTR)user >= MIME_KVA_PHYSMAP) {
        ULONG64 pa = (ULONG_PTR)user - MIME_KVA_PHYSMAP;
        if (pa >= HalBootInfo->ram_base && length <= HalBootInfo->ram_size &&
            pa - HalBootInfo->ram_base <= HalBootInfo->ram_size - length) {
            ULONG64 got = 0;
            NTSTATUS st = host_status(HalHypercallUnlocked(MIME_HC_FS_READ, host_handle, offset,
                                                          pa, length, 0, 0, &got), FALSE);
            if (!NT_SUCCESS(st))
                return complete(irp, st, 0);
            if (got > length)
                return complete(irp, STATUS_DATA_ERROR, 0);
            return complete(irp, got ? STATUS_SUCCESS : STATUS_END_OF_FILE, got);
        }
    }
    ULONG capacity = length < MIMEFS_CHUNK ? length : MIMEFS_CHUNK;
    /* Append requests already took mimefs_append. Only shrink the
     * physical staging buffer here, never replay a completed host write. */
    PUCHAR bounce;
    for (;;) {
        bounce = ExAllocatePool2(POOL_FLAG_NON_PAGED | POOL_FLAG_UNINITIALIZED, capacity,
                                 KI_TAG('M', 'f', 'B', 'n'));
        if (bounce || capacity <= PAGE_SIZE)
            break;
        capacity = write && capacity > (32u << 10) ? (32u << 10) : PAGE_SIZE;
    }
    if (!bounce)
        return complete(irp, STATUS_INSUFFICIENT_RESOURCES, 0);
    ULONG64 bounce_pa = HalPhysicalOf(bounce);
    ULONG done = 0;
    NTSTATUS status = STATUS_SUCCESS;
    while (done < length) {
        ULONG n = length - done < capacity ? length - done : capacity;
        if (write)
            memcpy(bounce, user + done, n);
        ULONG64 got = 0;
        status = write ? MmWriteMappedFile(&fcb->Wb, offset + done, bounce, n, &got) :
                         host_status(HalHypercallUnlocked(MIME_HC_FS_READ, fcb->HostHandle, offset + done, bounce_pa,
                                                          n, 0, 0, &got), FALSE);
        if (!NT_SUCCESS(status))
            break;
        if (got > n) {
            status = STATUS_DATA_ERROR;
            break;
        }
        if (!write && got)
            memcpy(user + done, bounce, got);
        done += (ULONG)got;
        if (got < n) {
            if (write)
                status = STATUS_DISK_FULL;
            break;
        }
    }
    ExFreePool(bounce);
    if (NT_SUCCESS(status) && !write && done == 0)
        status = STATUS_END_OF_FILE;
    if (write && done)
        FsNotifyReport(fcb->Volume, &stack->FileObject->FileName, FILE_ACTION_MODIFIED,
                       FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE);
    return complete(irp, status, done);
}

static void fill_basic(const MimeFsInfo *i, PFILE_BASIC_INFORMATION b)
{
    b->CreationTime.QuadPart = (LONGLONG)i->creation_time;
    b->LastAccessTime.QuadPart = (LONGLONG)i->access_time;
    b->LastWriteTime.QuadPart = (LONGLONG)i->write_time;
    b->ChangeTime.QuadPart = (LONGLONG)i->change_time;
    b->FileAttributes = i->attributes ? i->attributes : FILE_ATTRIBUTE_NORMAL;
}

/* The caller already checked the handle's FILE_READ_ATTRIBUTES access. */
BOOLEAN MimeFsQueryRomBasic(PFILE_OBJECT file, PFILE_BASIC_INFORMATION basic)
{
    if (MmVerifyPool || !IopIsMimeFs(file) ||
        __atomic_load_n(&file->DeviceObject->AttachedDevice, __ATOMIC_ACQUIRE))
        return FALSE;
    MIMEFS_FCB *fcb = file->FsContext;
    if (!fcb || !fcb->Rom)
        return FALSE;
    MimeFsInfo info;
    rom_info(fcb->Rom, &info);
    memset(basic, 0, sizeof(*basic));
    fill_basic(&info, basic);
    return TRUE;
}

/*
 * every name of the file on its volume: the count first, then an entry for each name with the id of its directory, the
 * way ntfs gives them. what does not fit is counted in BytesNeeded, so the caller can ask again with room for all.
 */
static NTSTATUS query_links(PFILE_OBJECT file, MIMEFS_FCB *fcb, PUCHAR out, ULONG length, PULONG written)
{
    if (length < 32)
        return STATUS_INFO_LENGTH_MISMATCH;
    PFILE_LINKS_INFORMATION header = (PFILE_LINKS_INFORMATION)out;
    header->BytesNeeded = 8;
    header->EntriesReturned = 0;
    PUCHAR raw = nullptr;
    ULONG64 need = 0, capacity = 2048;
    /* a file the rom serves has one name, and no directory of its own to give an id for. */
    UCHAR rom_name[sizeof(MimeFsLinkName) + 520 * sizeof(WCHAR)];
    if (fcb->Rom) {
        ULONG chars = file->FileName.Length / sizeof(WCHAR), start = chars;
        while (start && file->FileName.Buffer[start - 1] != '\\')
            start--;
        chars -= start;
        if (chars > 255)
            return STATUS_OBJECT_NAME_INVALID;
        MimeFsLinkName *record = (MimeFsLinkName *)rom_name;
        record->size = (ULONG)((sizeof(*record) + chars * sizeof(WCHAR) + 7) & ~7ull);
        record->name_chars = chars;
        record->parent_id = 0;
        memcpy(record->name, file->FileName.Buffer + start, chars * sizeof(WCHAR));
        raw = rom_name;
        need = record->size;
    } else {
        for (int attempt = 0; attempt < 3; attempt++) {
            if (capacity > (ULONG64)HalBootInfo->ram_size)
                return STATUS_INSUFFICIENT_RESOURCES;
            raw = MmAllocateContiguousPages((SIZE_T)capacity);
            if (!raw)
                return STATUS_INSUFFICIENT_RESOURCES;
            ULONG64 hs = HalHypercallUnlocked(MIME_HC_FS_LINKS, fcb->HostHandle, HalPhysicalOf(raw), capacity, 0, 0, 0, &need);
            if (hs != MIME_HC_STATUS_OK) {
                MmFreeContiguousPages(raw, (SIZE_T)capacity);
                return host_status(hs, FALSE);
            }
            if (need <= capacity)
                break;
            MmFreeContiguousPages(raw, (SIZE_T)capacity);
            raw = nullptr;
            capacity = need;
        }
        if (!raw)
            return STATUS_UNSUCCESSFUL;
    }
    ULONG room = length - 8;
    PUCHAR cursor = out + 8;
    PFILE_LINK_ENTRY_INFORMATION last = nullptr;
    BOOLEAN overflow = FALSE;
    for (ULONG64 at = 0; at < need;) {
        const MimeFsLinkName *record = (const MimeFsLinkName *)(raw + at);
        ULONG size = (ULONG)((offsetof(FILE_LINK_ENTRY_INFORMATION, FileName) + record->name_chars * sizeof(WCHAR) + 7) & ~7ull);
        header->BytesNeeded += size;
        if (!overflow && room >= size) {
            PFILE_LINK_ENTRY_INFORMATION entry = (PFILE_LINK_ENTRY_INFORMATION)cursor;
            memset(entry, 0, size);
            entry->NextEntryOffset = size;
            entry->ParentFileId = (LONGLONG)record->parent_id;
            entry->FileNameLength = record->name_chars;
            memcpy(entry->FileName, record->name, record->name_chars * sizeof(WCHAR));
            last = entry;
            cursor += size;
            room -= size;
            header->EntriesReturned++;
        } else {
            overflow = TRUE;
        }
        at += record->size;
    }
    if (last)
        last->NextEntryOffset = 0;
    if (!fcb->Rom)
        MmFreeContiguousPages(raw, (SIZE_T)capacity);
    *written = (ULONG)(cursor - out);
    return overflow ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
}

/* Snapshot length and bytes together under the name mutex. Directory
 * opens and enumeration use only the private copy. */
static NTSTATUS snapshot_name(PFILE_OBJECT file, PUNICODE_STRING copy, PULONG volume, PULONG64 file_id)
{
    FsWbNameLock();
    MIMEFS_FCB *fcb = file->FsContext;
    *volume = fcb->Volume;
    *file_id = fcb->FileId;
    USHORT length = file->FileName.Length;
    if (length & (sizeof(WCHAR) - 1)) {
        FsWbNameUnlock();
        return STATUS_INVALID_PARAMETER;
    }
    if (length > 0xffffu - sizeof(WCHAR)) {
        FsWbNameUnlock();
        return STATUS_NAME_TOO_LONG;
    }
    PWCHAR text = ExAllocatePool2(POOL_FLAG_NON_PAGED, length + sizeof(WCHAR), KI_TAG('I', 'o', 'F', 'n'));
    if (text) {
        if (length)
            memcpy(text, file->FileName.Buffer, length);
        text[length / sizeof(WCHAR)] = 0;
        *copy = (UNICODE_STRING){length, (USHORT)(length + sizeof(WCHAR)), text};
    }
    FsWbNameUnlock();
    return text ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

typedef struct NAME_WALK {
    MimeFsOpen Open;
    WCHAR Pattern[256];
    MimeFsDirEntry Batch[DIR_BATCH];
} NAME_WALK;

/* Prefer exact spelling across the entire enumeration. Two entries can
 * differ only in case on a case-sensitive host. */
static NTSTATUS stored_leaf(NAME_WALK *walk, ULONG volume, PCWSTR dir, ULONG dir_chars,
                            PWCHAR leaf, ULONG chars, ULONG64 file_id)
{
    MimeFsOpen *req = &walk->Open;
    if (dir_chars > RTL_NUMBER_OF(req->path) || chars > RTL_NUMBER_OF(walk->Pattern))
        return STATUS_NAME_TOO_LONG;
    memset(req, 0, sizeof(*req));
    req->volume = volume;
    req->flags = MIME_FS_OPEN_READ | MIME_FS_OPEN_DIRECTORY | MIME_FS_OPEN_NO_ACCESS_TIME;
    req->disposition = MIME_FS_DISP_OPEN;
    req->path_chars = dir_chars;
    memcpy(req->path, dir, dir_chars * sizeof(WCHAR));
    ULONG64 hs = HalHypercallUnlocked(MIME_HC_FS_OPEN, HalPhysicalOf(req), 0, 0, 0, 0, 0, nullptr);
    if (hs != MIME_HC_STATUS_OK)
        return host_status(hs, TRUE);
    if (!req->handle_out)
        return STATUS_DATA_ERROR;

    USHORT bytes = (USHORT)(chars * sizeof(WCHAR));
    memcpy(walk->Pattern, leaf, bytes);
    UNICODE_STRING typed = {bytes, bytes, walk->Pattern};
    NTSTATUS status = STATUS_OBJECT_NAME_NOT_FOUND;
    for (ULONG64 index = 0;;) {
        ULONG64 got = 0;
        hs = HalHypercallUnlocked(MIME_HC_FS_READDIR, req->handle_out, index, HalPhysicalOf(walk->Batch),
                                  DIR_BATCH, HalPhysicalOf(walk->Pattern), chars, &got);
        if (hs != MIME_HC_STATUS_OK) {
            status = host_status(hs, FALSE);
            break;
        }
        if (got > DIR_BATCH || index + got > 0xffffffffu) {
            status = STATUS_DATA_ERROR;
            break;
        }
        for (ULONG i = 0; i < got; i++) {
            MimeFsDirEntry *entry = &walk->Batch[i];
            if (entry->name_chars > RTL_NUMBER_OF(entry->name)) {
                status = STATUS_DATA_ERROR;
                goto done;
            }
            if (entry->name_chars != chars || (file_id && entry->info.file_id != file_id))
                continue;
            UNICODE_STRING candidate = {bytes, bytes, (PWCHAR)entry->name};
            BOOLEAN exact = !memcmp(entry->name, walk->Pattern, bytes);
            if (exact || (status != STATUS_SUCCESS && RtlEqualUnicodeString(&typed, &candidate, TRUE))) {
                memcpy(leaf, entry->name, bytes);
                status = STATUS_SUCCESS;
                if (exact)
                    goto done;
            }
        }
        if (got < DIR_BATCH)
            break;
        index += got;
    }
done:
    HalHypercallUnlocked(MIME_HC_FS_CLOSE, req->handle_out, 0, 0, 0, 0, 0, nullptr);
    return status;
}

static NTSTATUS normalize_name(ULONG volume, ULONG64 file_id, const MimeRomEntry *rom, PUNICODE_STRING name)
{
    PWCHAR text = name->Buffer;
    ULONG chars = name->Length / sizeof(WCHAR);
    while (chars > 1 && text[chars - 1] == '\\')
        chars--;
    if (!chars || (chars == 1 && text[0] == '\\'))
        return STATUS_SUCCESS;
    if (rom) {
        if (chars > sizeof(rom->path) || (chars < sizeof(rom->path) && rom->path[chars]))
            return STATUS_OBJECT_NAME_NOT_FOUND;
        for (ULONG i = 0; i < chars; i++) {
            if (fold((UCHAR)rom->path[i]) != fold(text[i]))
                return STATUS_OBJECT_NAME_NOT_FOUND;
            text[i] = (UCHAR)rom->path[i];
        }
        return STATUS_SUCCESS;
    }
    if (text[0] != '\\')
        return STATUS_OBJECT_NAME_INVALID;

    NAME_WALK *walk = MmAllocateContiguousPages(sizeof(*walk));
    if (!walk)
        return STATUS_INSUFFICIENT_RESOURCES;
    /* Every sub-buffer, including the last batch entry, must fit in RAM. */
    ULONG64 pa = HalPhysicalOf(walk);
    NTSTATUS status = STATUS_DATA_ERROR;
    if (pa >= HalBootInfo->ram_base && sizeof(*walk) <= HalBootInfo->ram_size &&
        pa - HalBootInfo->ram_base <= HalBootInfo->ram_size - sizeof(*walk)) {
        for (ULONG at = 0; at < chars;) {
            ULONG dir = at;
            while (at < chars && text[at] == '\\')
                at++;
            ULONG first = at;
            while (at < chars && text[at] != '\\')
                at++;
            status = stored_leaf(walk, volume, text, dir ? dir : 1, text + first, at - first,
                                 at == chars ? file_id : 0);
            if (!NT_SUCCESS(status))
                break;
        }
    }
    MmFreeContiguousPages(walk, sizeof(*walk));
    return status;
}

static NTSTATUS query_name(PFILE_OBJECT file, MIMEFS_FCB *fcb, PFILE_NAME_INFORMATION out,
                           ULONG length, BOOLEAN normalized, PULONG written)
{
    const ULONG header = offsetof(FILE_NAME_INFORMATION, FileName);
    if (length < header)
        return STATUS_INFO_LENGTH_MISMATCH;
    UNICODE_STRING copy = {};
    ULONG volume;
    ULONG64 file_id;
    const MimeRomEntry *rom = fcb->Rom;
    NTSTATUS status = snapshot_name(file, &copy, &volume, &file_id);
    if (!NT_SUCCESS(status))
        return status;
    if (normalized)
        status = normalize_name(volume, file_id, rom, &copy);
    if (NT_SUCCESS(status)) {
        ULONG bytes = copy.Length ? copy.Length : sizeof(WCHAR);
        ULONG n = length - header < bytes ? length - header : bytes;
        out->FileNameLength = bytes;
        if (!copy.Length) {
            copy.Buffer[0] = '\\';
            if (n < sizeof(WCHAR))
                n = 0;
        }
        memcpy(out->FileName, copy.Buffer, n);
        *written = header + n;
        if (n < bytes)
            status = STATUS_BUFFER_OVERFLOW;
    }
    ExFreePool(copy.Buffer);
    return status;
}

static NTSTATUS NTAPI mimefs_query_info(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    PFILE_OBJECT file = stack->FileObject;
    MIMEFS_FCB *fcb = file->FsContext;
    if (!fcb)
        return complete(irp, STATUS_INVALID_HANDLE, 0);
    FILE_INFORMATION_CLASS klass = stack->Parameters.QueryFile.FileInformationClass;
    if (klass == FileNameInformation || (ULONG)klass == 48 /* FileNormalizedNameInformation */) {
        ULONG written = 0;
        NTSTATUS status = query_name(file, fcb, irp->UserBuffer, stack->Parameters.QueryFile.Length,
                                     klass != FileNameInformation, &written);
        return complete(irp, status, written);
    }
    if (!fcb->Rom && fcb->Deferred &&
        (klass == FileStatInformation || klass == FileStatLxInformation || klass == FileHardLinkInformation ||
          klass == FileStatBasicInformation)) {
        NTSTATUS status = ensure_host(fcb, file);
        if (!NT_SUCCESS(status))
            return complete(irp, status, 0);
    }
    MimeFsInfo *info = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(MimeFsInfo), KI_TAG('M', 'f', 'I', 'n'));
    if (!info)
        return complete(irp, STATUS_INSUFFICIENT_RESOURCES, 0);
    NTSTATUS qs = query(fcb, info);
    if (!NT_SUCCESS(qs)) {
        ExFreePool(info);
        return complete(irp, qs, 0);
    }
    ULONG length = stack->Parameters.QueryFile.Length;
    PUCHAR out = irp->UserBuffer;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG written = 0;
    switch (stack->Parameters.QueryFile.FileInformationClass) {
    case FileBasicInformation:
        if (length < sizeof(FILE_BASIC_INFORMATION)) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        fill_basic(info, (PFILE_BASIC_INFORMATION)out);
        written = sizeof(FILE_BASIC_INFORMATION);
        break;
    case FileStandardInformation: {
        if (length < sizeof(FILE_STANDARD_INFORMATION)) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        PFILE_STANDARD_INFORMATION s = (PFILE_STANDARD_INFORMATION)out;
        s->AllocationSize.QuadPart = (LONGLONG)info->allocation_size;
        s->EndOfFile.QuadPart = (LONGLONG)info->size;
        s->NumberOfLinks = info->links ? info->links : 1;
        s->DeletePending = fcb->DeleteOnClose;
        s->Directory = fcb->Directory;
        written = sizeof(FILE_STANDARD_INFORMATION);
        break;
    }
    case FileNetworkOpenInformation: {
        if (length < sizeof(FILE_NETWORK_OPEN_INFORMATION)) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        PFILE_NETWORK_OPEN_INFORMATION n = (PFILE_NETWORK_OPEN_INFORMATION)out;
        n->CreationTime.QuadPart = (LONGLONG)info->creation_time;
        n->LastAccessTime.QuadPart = (LONGLONG)info->access_time;
        n->LastWriteTime.QuadPart = (LONGLONG)info->write_time;
        n->ChangeTime.QuadPart = (LONGLONG)info->change_time;
        n->AllocationSize.QuadPart = (LONGLONG)info->allocation_size;
        n->EndOfFile.QuadPart = (LONGLONG)info->size;
        n->FileAttributes = info->attributes ? info->attributes : FILE_ATTRIBUTE_NORMAL;
        written = sizeof(FILE_NETWORK_OPEN_INFORMATION);
        break;
    }
    case FileInternalInformation:
        if (length < sizeof(FILE_INTERNAL_INFORMATION)) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        ((PFILE_INTERNAL_INFORMATION)out)->IndexNumber.QuadPart = (LONGLONG)info->file_id;
        written = sizeof(FILE_INTERNAL_INFORMATION);
        break;
    case FileAttributeTagInformation:
        if (length < sizeof(FILE_ATTRIBUTE_TAG_INFORMATION)) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        ((PFILE_ATTRIBUTE_TAG_INFORMATION)out)->FileAttributes = info->attributes;
        ((PFILE_ATTRIBUTE_TAG_INFORMATION)out)->ReparseTag =
            (info->attributes & FILE_ATTRIBUTE_REPARSE_POINT) ? info->reparse_tag : 0;
        written = sizeof(FILE_ATTRIBUTE_TAG_INFORMATION);
        break;
    case FileEaInformation:
        if (length < sizeof(ULONG)) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        *(PULONG)out = 0;
        written = sizeof(ULONG);
        break;
    case FileStandardLinkInformation: {
        if (length < sizeof(FILE_STANDARD_LINK_INFORMATION)) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        PFILE_STANDARD_LINK_INFORMATION l = (PFILE_STANDARD_LINK_INFORMATION)out;
        l->NumberOfAccessibleLinks = l->TotalNumberOfLinks = info->links ? info->links : 1;
        l->DeletePending = fcb->DeleteOnClose;
        l->Directory = fcb->Directory;
        written = sizeof(FILE_STANDARD_LINK_INFORMATION);
        break;
    }
    case FileIdInformation: {
        if (length < sizeof(FILE_ID_INFORMATION)) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        PFILE_ID_INFORMATION id = (PFILE_ID_INFORMATION)out;
        MIMEFS_VOLUME *vol = device->DeviceExtension;
        memset(id, 0, sizeof(*id));
        id->VolumeSerialNumber = vol->Serial;
        memcpy(id->FileId, &info->file_id, sizeof(info->file_id));
        written = sizeof(FILE_ID_INFORMATION);
        break;
    }
    case FileStatInformation:
    case FileStatLxInformation: {
        BOOLEAN lx = stack->Parameters.QueryFile.FileInformationClass == FileStatLxInformation;
        ULONG need = lx ? sizeof(FILE_STAT_LX_INFORMATION) : sizeof(FILE_STAT_INFORMATION);
        if (length < need) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        memset(out, 0, need);
        PFILE_STAT_INFORMATION st = (PFILE_STAT_INFORMATION)out;
        st->FileId.QuadPart = (LONGLONG)info->file_id;
        st->CreationTime.QuadPart = (LONGLONG)info->creation_time;
        st->LastAccessTime.QuadPart = (LONGLONG)info->access_time;
        st->LastWriteTime.QuadPart = (LONGLONG)info->write_time;
        st->ChangeTime.QuadPart = (LONGLONG)info->change_time;
        st->AllocationSize.QuadPart = (LONGLONG)info->allocation_size;
        st->EndOfFile.QuadPart = (LONGLONG)info->size;
        st->FileAttributes = info->attributes ? info->attributes : FILE_ATTRIBUTE_NORMAL;
        st->NumberOfLinks = info->links ? info->links : 1;
        st->ReparseTag = (info->attributes & FILE_ATTRIBUTE_REPARSE_POINT) ? info->reparse_tag : 0;
        st->EffectiveAccess = fcb->Rom ? 0x1200A9 /* read and execute. */
                                       : MimeFsMaximumAccess(fcb->Volume, fcb->HostHandle, &file->FileName, fcb->Directory);
        written = need;
        break;
    }
    case FileHardLinkInformation:
        status = query_links(file, fcb, out, length, &written);
        break;
    case FileAllInformation: {
        ULONG need = sizeof(FILE_BASIC_INFORMATION) + sizeof(FILE_STANDARD_INFORMATION) + sizeof(FILE_INTERNAL_INFORMATION) +
                     sizeof(ULONG) * 3 + sizeof(LARGE_INTEGER) + sizeof(ULONG) * 2 + sizeof(ULONG);
        if (length < need) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        memset(out, 0, need);
        fill_basic(info, (PFILE_BASIC_INFORMATION)out);
        PFILE_STANDARD_INFORMATION s = (PFILE_STANDARD_INFORMATION)(out + 40);
        s->AllocationSize.QuadPart = (LONGLONG)info->allocation_size;
        s->EndOfFile.QuadPart = (LONGLONG)info->size;
        s->NumberOfLinks = info->links ? info->links : 1;
        s->DeletePending = fcb->DeleteOnClose;
        s->Directory = fcb->Directory;
        ((PFILE_INTERNAL_INFORMATION)(out + 64))->IndexNumber.QuadPart = (LONGLONG)info->file_id;
        written = need;
        break;
    }
    case FileCaseSensitiveInformation:
    case FileKnownFolderInformation:
        if (length < sizeof(ULONG)) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        /* mimefs resolves names case insensitively and assigns no NTFS known-folder metadata. */
        *(PULONG)out = 0;
        written = sizeof(ULONG);
        break;
    case FileStorageReserveIdInformation:
        if (length < sizeof(ULONG)) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        written = length < 16 ? sizeof(ULONG) : 16;
        memset(out, 0, written); /* StorageReserveIdNone; no reserved-storage backend. */
        break;
    case FileCaseSensitiveInformationForceAccessCheck:
        status = STATUS_INVALID_PARAMETER;
        break;
    case FileStatBasicInformation: {
        if (length < sizeof(FILE_STAT_BASIC_INFORMATION)) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        PFILE_STAT_BASIC_INFORMATION st = (PFILE_STAT_BASIC_INFORMATION)out;
        MIMEFS_VOLUME *vol = device->DeviceExtension;
        memset(st, 0, sizeof(*st));
        st->FileId.QuadPart = (LONGLONG)info->file_id;
        st->CreationTime.QuadPart = (LONGLONG)info->creation_time;
        st->LastAccessTime.QuadPart = (LONGLONG)info->access_time;
        st->LastWriteTime.QuadPart = (LONGLONG)info->write_time;
        st->ChangeTime.QuadPart = (LONGLONG)info->change_time;
        st->AllocationSize.QuadPart = (LONGLONG)info->allocation_size;
        st->EndOfFile.QuadPart = (LONGLONG)info->size;
        st->FileAttributes = info->attributes ? info->attributes : FILE_ATTRIBUTE_NORMAL;
        st->ReparseTag = (info->attributes & FILE_ATTRIBUTE_REPARSE_POINT) ? info->reparse_tag : 0;
        st->NumberOfLinks = info->links ? info->links : 1;
        st->DeviceType = device->DeviceType == FILE_DEVICE_CD_ROM ? FILE_DEVICE_CD_ROM : FILE_DEVICE_DISK;
        st->DeviceCharacteristics = device->Characteristics;
        st->VolumeSerialNumber.QuadPart = vol->Serial;
        memcpy(st->FileId128, &info->file_id, sizeof(info->file_id));
        written = sizeof(*st);
        break;
    }
    default:
        status = STATUS_INVALID_INFO_CLASS;
        break;
    }
    ExFreePool(info);
    return complete(irp, status, written);
}

static PWCHAR name_in_directory(PFILE_OBJECT file, PFILE_OBJECT dir, const WCHAR *leaf, ULONG leaf_chars, PULONG chars);

/* Preserve lookup failures when testing whether a destination may be replaced. */
static NTSTATUS probe_name(MimeFsOpen *req, ULONG volume, const WCHAR *path, ULONG chars, MimeFsInfo *info)
{
    if (chars > RTL_NUMBER_OF(req->path))
        return STATUS_NAME_TOO_LONG;
    memset(req, 0, sizeof(*req));
    memcpy(req->path, path, chars * sizeof(WCHAR));
    req->path_chars = chars;
    req->volume = volume;
    req->flags = MIME_FS_OPEN_STAT_ONLY | MIME_FS_OPEN_REPARSE_POINT;
    req->disposition = MIME_FS_DISP_OPEN;
    ULONG64 hs = HalHypercallUnlocked(MIME_HC_FS_OPEN, HalPhysicalOf(req), 0, 0, 0, 0, 0, nullptr);
    NTSTATUS status = host_status(hs, req->action_out == 1);
    if (NT_SUCCESS(status) && req->handle_out)
        HalHypercallUnlocked(MIME_HC_FS_CLOSE, req->handle_out, 0, 0, 0, 0, 0, nullptr);
    if (NT_SUCCESS(status))
        *info = req->info_out;
    return status;
}

static NTSTATUS stat_name_status(ULONG volume, const WCHAR *path, ULONG chars, MimeFsInfo *info)
{
    MimeFsOpen *req = MmAllocateContiguousPages(sizeof(*req));
    if (!req)
        return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS status = probe_name(req, volume, path, chars, info);
    MmFreeContiguousPages(req, sizeof(*req));
    return status;
}

static BOOLEAN stat_name(ULONG volume, const WCHAR *path, ULONG chars, MimeFsInfo *info)
{
    return NT_SUCCESS(stat_name_status(volume, path, chars, info));
}

BOOLEAN MimeFsRegistryPrivatePath(ULONG volume, PCUNICODE_STRING path, BOOLEAN ancestor);

static NTSTATUS protect_registry_names(PFILE_OBJECT file, PFILE_OBJECT dir, ULONG volume, const WCHAR *leaf,
                                        ULONG leaf_chars, BOOLEAN directory)
{
    if (volume != MIME_FS_VOLUME_SYSTEM || KeGetPreviousMode() != UserMode || !SeAccessCheckRequired())
        return STATUS_SUCCESS;
    if (MimeFsRegistryPrivatePath(volume, &file->FileName, directory))
        return STATUS_ACCESS_DENIED;
    ULONG chars;
    PWCHAR text = name_in_directory(file, dir, leaf, leaf_chars, &chars);
    if (!text)
        return STATUS_INSUFFICIENT_RESOURCES;
    UNICODE_STRING target = {(USHORT)(chars * sizeof(WCHAR)), (USHORT)(chars * sizeof(WCHAR)), text};
    BOOLEAN blocked = MimeFsRegistryPrivatePath(volume, &target, directory);
    ExFreePool(text);
    return blocked ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
}

/* No FCB pointer is carried from preparation to publication. A close can
 * remove its own reservation while the host is working. */
static void finish_group(SHARE_FILE *f, BOOLEAN moved)
{
    for (MIMEFS_FCB *open = f->Names; open; open = open->NameNext) {
        if (!open->PendingName.Buffer)
            continue;
        if (moved) {
            UNICODE_STRING old = open->OpenFile->FileName;
            open->OpenFile->FileName = open->PendingName;
            open->PendingName = old;
            open->OpenInfoWatched = FALSE;
        }
        ExFreePool(open->PendingName.Buffer);
        open->PendingName = (UNICODE_STRING){};
    }
}

/* Directories can have descendants in any identity bucket. File moves
 * need only their own group. All reservations are discarded on failure. */
static void finish_names(BOOLEAN moved)
{
    if (g_move.Directory) {
        for (ULONG i = 0; i < SHARE_BUCKETS; i++)
            for (SHARE_FILE *f = g_share[i]; f; f = f->Next)
                if (f->Volume == g_move.Volume)
                    finish_group(f, moved);
    } else {
        SHARE_FILE *f = *share_slot(g_move.Volume, g_move.FileId);
        if (f)
            finish_group(f, moved);
    }
    g_move.From = g_move.To = nullptr;
}

static NTSTATUS prepare_group(SHARE_FILE *f)
{
    for (MIMEFS_FCB *open = f->Names; open; open = open->NameNext) {
        NTSTATUS status = prepare_name(open);
        if (!NT_SUCCESS(status))
            return status;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS prepare_names(MIMEFS_FCB *fcb, ULONG64 file_id, PCUNICODE_STRING from, PCUNICODE_STRING to,
                              BOOLEAN multiple_links)
{
    NTSTATUS status = STATUS_INVALID_HANDLE;
    ExAcquireFastMutex(&g_share_lock);
    SHARE_FILE *f = *share_slot(fcb->Volume, file_id);
    /* A referenced kernel file can outlive its last handle. Cleanup ends
     * sharing, but final close alone removes the name registration. */
    MIMEFS_FCB *registered = f ? f->Names : nullptr;
    while (registered && registered != fcb)
        registered = registered->NameNext;
    if (registered && fcb->FileId == file_id) {
        g_move.From = from;
        g_move.To = to;
        g_move.Volume = fcb->Volume;
        g_move.FileId = file_id;
        g_move.Directory = fcb->Directory;
        g_move.MultipleLinks = multiple_links;
        if (fcb->Directory) {
            status = STATUS_SUCCESS;
            for (ULONG i = 0; i < SHARE_BUCKETS && NT_SUCCESS(status); i++)
                for (SHARE_FILE *group = g_share[i]; group && NT_SUCCESS(status); group = group->Next)
                    if (group->Volume == fcb->Volume)
                        status = prepare_group(group);
        } else {
            status = prepare_group(f);
        }
        if (!NT_SUCCESS(status))
            finish_names(FALSE);
    }
    ExReleaseFastMutex(&g_share_lock);
    return status;
}

/*
 * moves the file into the directory the i/o manager opened for it. the leaf is the part of the new name after its
 * last backslash, and the file object takes its new name in the directory.
 */
static NTSTATUS rename_in_directory(PDEVICE_OBJECT device, PFILE_OBJECT file, MIMEFS_FCB *fcb, PIO_STACK_LOCATION stack,
                                    const UCHAR *in, ULONG length, PBOOLEAN moved)
{
    PFILE_OBJECT dir = stack->Parameters.SetFile.FileObject;
    MIMEFS_FCB *dfcb = dir ? dir->FsContext : nullptr;
    /* no directory is a new name in the file's own. */
    if (dir && (!dfcb || dir->DeviceObject != device))
        return STATUS_NOT_SAME_DEVICE;
    if (dir && (dfcb->Rom || !dfcb->Directory))
        return STATUS_NOT_A_DIRECTORY;
    if (length < 20 || (*(PULONG)(in + 16) & 1) || *(PULONG)(in + 16) > length - 20)
        return STATUS_INFO_LENGTH_MISMATCH;
    const WCHAR *name = (const WCHAR *)(in + 20);
    ULONG chars = *(PULONG)(in + 16) / sizeof(WCHAR), start = chars;
    while (start && name[start - 1] != '\\')
        start--;
    ULONG leaf = chars - start;
    if (!leaf || leaf > 255)
        return STATUS_OBJECT_NAME_INVALID;
    for (ULONG i = 0; i < leaf; i++) {
        WCHAR c = name[start + i];
        if (c < ' ' || c == '*' || c == '?' || c == '<' || c == '>' || c == '|' || c == '"' || c == ':')
            return STATUS_OBJECT_NAME_INVALID;
    }
    NTSTATUS allowed = protect_registry_names(file, dir, fcb->Volume, name + start, leaf, fcb->Directory);
    if (!NT_SUCCESS(allowed))
        return allowed;
    UNICODE_STRING from = {};
    ULONG volume;
    ULONG64 file_id;
    NTSTATUS status = snapshot_name(file, &from, &volume, &file_id);
    if (!NT_SUCCESS(status))
        return status;
    MimeFsOpen *probe = nullptr;
    ULONG chars_to = 0;
    PWCHAR full = name_in_directory(file, dir, name + start, leaf, &chars_to);
    if (!full || chars_to > RTL_NUMBER_OF(((MimeFsOpen *)nullptr)->path)) {
        status = full ? STATUS_NAME_TOO_LONG : STATUS_INSUFFICIENT_RESOURCES;
        goto done;
    }
    UNICODE_STRING to = {(USHORT)(chars_to * sizeof(WCHAR)), (USHORT)((chars_to + 1) * sizeof(WCHAR)), full};
    probe = MmAllocateContiguousPages(sizeof(*probe));
    if (!probe) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto done;
    }
    MimeFsInfo source, there;
    status = probe_name(probe, volume, from.Buffer, from.Length / sizeof(WCHAR), &source);
    if (!NT_SUCCESS(status))
        goto done;
    if (source.file_id != file_id) {
        status = STATUS_FILE_DELETED;
        goto done;
    }
    BOOLEAN multiple = !fcb->Directory && source.links > 1;
    status = probe_name(probe, volume, full, chars_to, &there);
    BOOLEAN same = NT_SUCCESS(status) && there.file_id == file_id;
    if (NT_SUCCESS(status)) {
        /* POSIX rename between existing hard links to one file is a no-op.
         * Keep case-only changes to a single directory entry possible. */
        if (there.file_id == file_id && (!RtlEqualUnicodeString(&from, &to, TRUE) ||
                                         RtlEqualUnicodeString(&from, &to, FALSE)))
            goto done;
        if (same && multiple) {
            /* A case-sensitive volume can hold both spellings as links.
             * Resolve the exact directory entries before treating this as
             * a case-only change to a single name. */
            memcpy(probe->path, full, to.Length);
            UNICODE_STRING stored = {to.Length, to.Length, probe->path};
            status = normalize_name(volume, file_id, nullptr, &stored);
            if (!NT_SUCCESS(status))
                goto done;
            UNICODE_STRING original = from;
            WCHAR original_text[RTL_NUMBER_OF(probe->path)];
            memcpy(original_text, from.Buffer, from.Length);
            original.Buffer = original_text;
            status = normalize_name(volume, file_id, nullptr, &original);
            if (!NT_SUCCESS(status) || !RtlEqualUnicodeString(&original, &stored, FALSE))
                goto done;
        }
        if (stack->Parameters.SetFile.ReplaceIfExists && there.file_id != file_id && share_handles(volume, there.file_id)) {
            status = STATUS_ACCESS_DENIED;
            goto done;
        }
    } else if (status != STATUS_OBJECT_NAME_NOT_FOUND) {
        goto done;
    }
    status = fcb->Directory ? FsWbSyncPath(volume, &from, TRUE) : FsWbSync(&fcb->Wb);
    if (!NT_SUCCESS(status))
        goto done;
    status = prepare_names(fcb, file_id, &from, &to, multiple);
    if (!NT_SUCCESS(status))
        goto done;

    /* The contiguous probe also carries the leaf across the host call. */
    memcpy(probe->path, name + start, leaf * sizeof(WCHAR));
    BOOLEAN private_target = MimeFsRegistryPrivatePath(volume, &to, FALSE);
    UNICODE_STRING journal = RTL_CONSTANT_STRING(L"registry.journal");
    UNICODE_STRING target_leaf = {(USHORT)(leaf * sizeof(WCHAR)), (USHORT)(leaf * sizeof(WCHAR)), full + chars_to - leaf};
    MimeFsSecurityChanged();
    ULONG64 hs = HalHypercallUnlocked(MIME_HC_FS_RENAME, fcb->HostHandle, dfcb ? dfcb->HostHandle : 0,
                                      HalPhysicalOf(probe->path), leaf,
                                      stack->Parameters.SetFile.ReplaceIfExists ? MIME_FS_RENAME_REPLACE : 0, 0, nullptr);
    status = host_status(hs, FALSE);
    MimeFsSecurityChanged();
    *moved = hs == MIME_HC_STATUS_OK;
    BOOLEAN journal_target = private_target && RtlEqualUnicodeString(&target_leaf, &journal, TRUE);
    if (*moved && private_target) {
        /* A successful replacement can have a deferred parent sync error.
         * Read it before the first possible buffered append. */
        hs = HalHypercallUnlocked(MIME_HC_FS_FLUSH, fcb->HostHandle, 0, 0, 0, 0, 0, nullptr);
        status = host_status(hs, FALSE);
        if (!NT_SUCCESS(status))
            __atomic_store_n(&fcb->JournalSyncError, status, __ATOMIC_RELEASE);
    } else if (!*moved && private_target && !journal_target && !same) {
        /* Legacy passport renames can report a parent error after movement.
         * Require both a new matching identity and loss of the source name.
         * Leave the original error intact even when the move is confirmed. */
        MimeFsInfo check;
        if (NT_SUCCESS(probe_name(probe, volume, full, chars_to, &check)) && check.file_id == file_id &&
            probe_name(probe, volume, from.Buffer, from.Length / sizeof(WCHAR), &check) == STATUS_OBJECT_NAME_NOT_FOUND)
            *moved = TRUE;
    }
    FsWbNameLock();
    ExAcquireFastMutex(&g_share_lock);
    finish_names(*moved);
    ExReleaseFastMutex(&g_share_lock);
    FsWbNameUnlock();
    if (*moved)
        FsNotifyRename(volume, &from, &to, fcb->Directory);
done:
    if (probe)
        MmFreeContiguousPages(probe, sizeof(*probe));
    ExFreePool(full);
    ExFreePool(from.Buffer);
    return status;
}

/* the volume relative name of a leaf in a directory, or in the directory of the file when none is given. */
static PWCHAR name_in_directory(PFILE_OBJECT file, PFILE_OBJECT dir, const WCHAR *leaf, ULONG leaf_chars, PULONG chars)
{
    PCUNICODE_STRING base = dir ? &dir->FileName : &file->FileName;
    ULONG n = base->Length / sizeof(WCHAR);
    if (!dir) {
        while (n && base->Buffer[n - 1] != '\\')
            n--;
    }
    while (n && base->Buffer[n - 1] == '\\')
        n--;
    PWCHAR full = ExAllocatePool2(POOL_FLAG_NON_PAGED, (n + 1 + leaf_chars + 1) * sizeof(WCHAR), KI_TAG('I', 'o', 'F', 'n'));
    if (!full)
        return nullptr;
    memcpy(full, base->Buffer, n * sizeof(WCHAR));
    full[n] = '\\';
    memcpy(full + n + 1, leaf, leaf_chars * sizeof(WCHAR));
    full[n + 1 + leaf_chars] = 0;
    *chars = n + 1 + leaf_chars;
    return full;
}

static BOOLEAN same_directory(PFILE_OBJECT file, PFILE_OBJECT dir)
{
    if (!dir)
        return TRUE;
    ULONG a = file->FileName.Length / sizeof(WCHAR), b = dir->FileName.Length / sizeof(WCHAR);
    while (a && file->FileName.Buffer[a - 1] != '\\')
        a--;
    while (a > 1 && file->FileName.Buffer[a - 1] == '\\')
        a--;
    while (b > 1 && dir->FileName.Buffer[b - 1] == '\\')
        b--;
    if (a != b)
        return FALSE;
    for (ULONG i = 0; i < a; i++) {
        if (fold(file->FileName.Buffer[i]) != fold(dir->FileName.Buffer[i]))
            return FALSE;
    }
    return TRUE;
}

/*
 * adds a name to the file, in the directory the i/o manager opened or in the file's own. a name that is already there
 * is an error unless it is to be replaced, and a file that is itself called that keeps its name either way. a file has
 * 1024 names at most, and it has one security descriptor, which every name shows.
 */
static NTSTATUS link_in_directory(PDEVICE_OBJECT device, PFILE_OBJECT file, MIMEFS_FCB *fcb, PIO_STACK_LOCATION stack,
                                  const UCHAR *in, ULONG length)
{
    BOOLEAN ex = stack->Parameters.SetFile.FileInformationClass == FileLinkInformationEx;
    ULONG flags = ex ? *(const ULONG *)in : (in[0] ? FILE_LINK_REPLACE_IF_EXISTS : 0);
    /* the bits that mean something to a file system that keeps storage reserves; no other is accepted. */
    if (flags & ~0x1FBu)
        return STATUS_NOT_SUPPORTED;
    if (fcb->Directory)
        return STATUS_FILE_IS_A_DIRECTORY;
    if (fcb->StatOnly)
        return STATUS_ACCESS_DENIED;
    /* the file's own descriptor has to allow writing its attributes, whatever the handle was opened for. */
    if ((stack->Flags & SL_LINK_CHECK_SOURCE) && !fcb->Rom) {
        NTSTATUS allowed = MimeFsCheckRight(fcb->Volume, fcb->HostHandle, &file->FileName, FALSE, FILE_WRITE_ATTRIBUTES);
        if (!NT_SUCCESS(allowed))
            return allowed;
    }
    PFILE_OBJECT dir = stack->Parameters.SetFile.FileObject;
    MIMEFS_FCB *dfcb = dir ? dir->FsContext : nullptr;
    if (dir && (!dfcb || dir->DeviceObject != device))
        return STATUS_NOT_SAME_DEVICE;
    if (dir && (dfcb->Rom || !dfcb->Directory))
        return STATUS_NOT_A_DIRECTORY;
    const WCHAR *name = (const WCHAR *)(in + 20);
    ULONG chars = *(const ULONG *)(in + 16) / sizeof(WCHAR), start = chars;
    while (start && name[start - 1] != '\\')
        start--;
    ULONG leaf = chars - start;
    BOOLEAN dots = TRUE;
    if (!leaf || leaf > 255)
        return STATUS_OBJECT_NAME_INVALID;
    for (ULONG i = 0; i < leaf; i++) {
        WCHAR c = name[start + i];
        if (c < ' ' || c == '*' || c == '?' || c == '<' || c == '>' || c == '|' || c == '"' || c == ':' || c == '/')
            return STATUS_OBJECT_NAME_INVALID;
        if (c != '.')
            dots = FALSE;
    }
    if (dots && leaf <= 2)
        return STATUS_OBJECT_NAME_INVALID;
    NTSTATUS allowed = protect_registry_names(file, dir, fcb->Volume, name + start, leaf, FALSE);
    if (!NT_SUCCESS(allowed))
        return allowed;
    if (fcb->DeleteOnClose)
        return STATUS_DELETE_PENDING;

    /* the file gives every name its descriptor: one that only follows the directory is written to it first. */
    if (!same_directory(file, dir)) {
        NTSTATUS pinned = MimeFsPinSecurity(fcb->Volume, fcb->HostHandle, &file->FileName);
        if (!NT_SUCCESS(pinned))
            return pinned;
    }
    PWCHAR text = ExAllocatePool2(POOL_FLAG_NON_PAGED, leaf * sizeof(WCHAR), KI_TAG('M', 'f', 'L', 'k'));
    if (!text)
        return STATUS_INSUFFICIENT_RESOURCES;
    memcpy(text, name + start, leaf * sizeof(WCHAR));
    NTSTATUS synced = FsWbSync(&fcb->Wb);
    if (!NT_SUCCESS(synced)) {
        ExFreePool(text);
        return synced;
    }
    ULONG64 host_flags = ((flags & FILE_LINK_REPLACE_IF_EXISTS) ? MIME_FS_LINK_REPLACE : 0) |
                         ((flags & FILE_LINK_IGNORE_READONLY_ATTRIBUTE) ? MIME_FS_LINK_IGNORE_READONLY : 0);
    ULONG64 hs = HalHypercallUnlocked(MIME_HC_FS_LINK, fcb->HostHandle, dfcb ? dfcb->HostHandle : 0, HalPhysicalOf(text),
                                      leaf, host_flags, 0, nullptr);
    NTSTATUS status = host_status(hs, FALSE);
    if (NT_SUCCESS(status)) {
        ULONG added_chars;
        PWCHAR added = name_in_directory(file, dir, text, leaf, &added_chars);
        MimeFsSecurityChanged();
        /* the other names of the file, and the one that was linked, have a count the programs have asked about. */
        FsAttrChanged(fcb->Volume, file->FileName.Buffer, file->FileName.Length / sizeof(WCHAR), FALSE);
        if (added) {
            UNICODE_STRING path = {(USHORT)(added_chars * sizeof(WCHAR)), (USHORT)((added_chars + 1) * sizeof(WCHAR)), added};
            FsNotifyReport(fcb->Volume, &path, FILE_ACTION_ADDED, FILE_NOTIFY_CHANGE_FILE_NAME);
            ExFreePool(added);
        }
    }
    ExFreePool(text);
    return status;
}

static NTSTATUS NTAPI mimefs_set_info(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    MIMEFS_FCB *fcb = stack->FileObject->FsContext;
    if (!fcb)
        return complete(irp, STATUS_INVALID_HANDLE, 0);
    PUCHAR in = irp->UserBuffer;
    ULONG length = stack->Parameters.SetFile.Length;
    if (fcb->Rom)
        return complete(irp, stack->Parameters.SetFile.FileInformationClass == FileBasicInformation ? STATUS_SUCCESS
                                                                                                  : STATUS_ACCESS_DENIED,
                        0);
    switch (stack->Parameters.SetFile.FileInformationClass) {
    case FileEndOfFileInformation:
    case FileAllocationInformation: {
        if (length < sizeof(LARGE_INTEGER))
            return complete(irp, STATUS_INFO_LENGTH_MISMATCH, 0);
        ULONG64 size = (ULONG64)((PFILE_END_OF_FILE_INFORMATION)in)->EndOfFile.QuadPart;
        NTSTATUS status = FsWbSetSize(&fcb->Wb, size,
                                      stack->Parameters.SetFile.FileInformationClass == FileAllocationInformation);
        if (NT_SUCCESS(status))
            FsNotifyReport(fcb->Volume, &stack->FileObject->FileName, FILE_ACTION_MODIFIED,
                           FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE);
        return complete(irp, status, 0);
    }
    case FileDispositionInformation:
    case FileDispositionInformationEx: {
        BOOLEAN ex = stack->Parameters.SetFile.FileInformationClass == FileDispositionInformationEx;
        if (length < (ex ? sizeof(ULONG) : 1))
            return complete(irp, STATUS_INFO_LENGTH_MISMATCH, 0);
        BOOLEAN remove = ex ? (*(PULONG)in & 1) != 0 : ((PFILE_DISPOSITION_INFORMATION)in)->DeleteFile;
        /* a directory with entries cannot be marked, the caller learns it now and not at the close. */
        if (remove && fcb->Directory && fcb->HostHandle &&
            HalHypercallUnlocked(MIME_HC_FS_DELETE, fcb->HostHandle, 1, 0, 0, 0, 0, nullptr) == MIME_HC_STATUS_NOT_EMPTY)
            return complete(irp, STATUS_DIRECTORY_NOT_EMPTY, 0);
        /* a file whose image is mapped, a loaded dll or a running program, stays. */
        if (remove && !fcb->Directory && FsWbIsImageMapped(fcb->Volume, fcb->FileId))
            return complete(irp, STATUS_CANNOT_DELETE, 0);
        if (!remove && fcb->Directory && fcb->HostHandle)
            HalHypercallUnlocked(MIME_HC_FS_DELETE, fcb->HostHandle, 0, 0, 0, 0, 0, nullptr);
        fcb->DeleteOnClose = remove;
        return complete(irp, STATUS_SUCCESS, 0);
    }
    case FileLinkInformation:
    case FileLinkInformationEx: {
        if (length < 24)
            return complete(irp, STATUS_INFO_LENGTH_MISMATCH, 0);
        ExAcquireFastMutex(&g_rename_lock);
        NTSTATUS status = link_in_directory(device, stack->FileObject, fcb, stack, in, length);
        ExReleaseFastMutex(&g_rename_lock);
        return complete(irp, status, 0);
    }
    case FileRenameInformation:
    case FileRenameInformationEx: {
        ExAcquireFastMutex(&g_rename_lock);
        BOOLEAN moved = FALSE;
        NTSTATUS status = rename_in_directory(device, stack->FileObject, fcb, stack, in, length, &moved);
        ExReleaseFastMutex(&g_rename_lock);
        /* retarget_file consumes Information internally. User IOSBs keep
         * their normal set-information layout and zero byte count. */
        return complete(irp, status, moved);
    }
    case FileBasicInformation: {
        if (length < sizeof(FILE_BASIC_INFORMATION))
            return complete(irp, STATUS_INFO_LENGTH_MISMATCH, 0);
        const FILE_BASIC_INFORMATION *basic = (const void *)in;
        /* a time below 0 is only -1, which keeps the time from updating, or -2, which lets it update again. */
        const LONGLONG given[4] = {basic->CreationTime.QuadPart, basic->LastAccessTime.QuadPart,
                                   basic->LastWriteTime.QuadPart, basic->ChangeTime.QuadPart};
        for (ULONG i = 0; i < 4; i++)
            if (given[i] < -2)
                return complete(irp, STATUS_INVALID_PARAMETER, 0);
        MimeFsBasic *change = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*change), KI_TAG('M', 'f', 'B', 's'));
        if (!change)
            return complete(irp, STATUS_INSUFFICIENT_RESOURCES, 0);
        memset(change, 0, sizeof(*change));
        /* a time of 0 is left as it is. one that is set stops updating for this handle, like -1. */
        if (given[0] > 0) {
            change->creation_time = (ULONG64)given[0];
            change->mask |= MIME_FS_BASIC_CREATION;
        }
        static const struct {
            ULONG Index, Mask, Time;
        } times[3] = {{1, MIME_FS_BASIC_ACCESS, MIME_FS_TIME_ACCESS},
                      {2, MIME_FS_BASIC_WRITE, MIME_FS_TIME_WRITE},
                      {3, MIME_FS_BASIC_CHANGE, MIME_FS_TIME_CHANGE}};
        ULONG64 *values[3] = {&change->access_time, &change->write_time, &change->change_time};
        for (ULONG i = 0; i < 3; i++) {
            LONGLONG value = given[times[i].Index];
            if (value > 0) {
                *values[i] = (ULONG64)value;
                change->mask |= times[i].Mask;
                change->freeze |= times[i].Time;
            } else if (value == -1) {
                change->freeze |= times[i].Time;
            } else if (value == -2) {
                change->thaw |= times[i].Time;
            }
        }
        if (basic->FileAttributes) {
            change->attributes = basic->FileAttributes;
            change->mask |= MIME_FS_BASIC_READONLY;
        }
        NTSTATUS status = STATUS_SUCCESS;
        if ((change->mask || change->freeze || change->thaw) && !fcb->StatOnly) {
            /* buffered writes of this file go first, or the host would stamp the file with them afterwards. */
            status = FsWbSync(&fcb->Wb);
            if (NT_SUCCESS(status))
                status = host_status(HalHypercallUnlocked(MIME_HC_FS_SET_BASIC, fcb->HostHandle, HalPhysicalOf(change), 0, 0, 0, 0,
                                                       nullptr), FALSE);
            if (NT_SUCCESS(status) && change->mask) {
                ULONG filter = FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_ATTRIBUTES;
                if (change->mask & MIME_FS_BASIC_ACCESS)
                    filter |= FILE_NOTIFY_CHANGE_LAST_ACCESS;
                if (change->mask & MIME_FS_BASIC_CREATION)
                    filter |= FILE_NOTIFY_CHANGE_CREATION;
                FsNotifyReport(fcb->Volume, &stack->FileObject->FileName, FILE_ACTION_MODIFIED, filter);
            }
        }
        ExFreePool(change);
        return complete(irp, status, 0);
    }
    default:
        return complete(irp, STATUS_INVALID_INFO_CLASS, 0);
    }
}

/* FsRtlIsNameInExpression semantics including the dos wildcards < > ". */
static BOOLEAN name_matches(const WCHAR *pat, ULONG plen, const WCHAR *name, ULONG nlen)
{
    ULONG p = 0, n = 0, star_p = (ULONG)-1, star_n = 0;
    while (n < nlen) {
        if (p < plen) {
            WCHAR c = pat[p];
            if (c == '*' || c == '<') {
                star_p = p++;
                star_n = n;
                continue;
            }
            if (c == '?' || c == '>' || (c == '"' && name[n] == '.') || towupper(c) == towupper(name[n])) {
                p++;
                n++;
                continue;
            }
        }
        if (star_p != (ULONG)-1) {
            p = star_p + 1;
            n = ++star_n;
            continue;
        }
        return FALSE;
    }
    while (p < plen && (pat[p] == '*' || pat[p] == '<' || pat[p] == '>' || pat[p] == '"' ||
                        (pat[p] == '.' && p + 1 < plen && (pat[p + 1] == '*' || pat[p + 1] == '<'))))
        p++;
    return p == plen;
}

static ULONG entry_size(FILE_INFORMATION_CLASS klass, ULONG name_bytes)
{
    ULONG base;
    switch (klass) {
    case FileDirectoryInformation: base = offsetof(FILE_DIRECTORY_INFORMATION, FileName); break;
    case FileFullDirectoryInformation: base = offsetof(FILE_FULL_DIR_INFORMATION, FileName); break;
    case FileIdFullDirectoryInformation: base = offsetof(FILE_ID_FULL_DIR_INFORMATION, FileName); break;
    case FileBothDirectoryInformation: base = offsetof(FILE_BOTH_DIR_INFORMATION, FileName); break;
    case FileIdBothDirectoryInformation: base = offsetof(FILE_ID_BOTH_DIR_INFORMATION, FileName); break;
    case FileNamesInformation: base = offsetof(FILE_NAMES_INFORMATION, FileName); break;
    default: return 0;
    }
    return base + name_bytes;
}

static void write_entry(PUCHAR out, FILE_INFORMATION_CLASS klass, const MimeFsInfo *info, const WCHAR *name,
                        ULONG name_bytes, ULONG index)
{
    memset(out, 0, entry_size(klass, 0));
    ULONG attrs = info->attributes ? info->attributes : FILE_ATTRIBUTE_NORMAL;
    if (klass == FileNamesInformation) {
        PFILE_NAMES_INFORMATION n = (PFILE_NAMES_INFORMATION)out;
        n->FileIndex = index;
        n->FileNameLength = name_bytes;
        memcpy(n->FileName, name, name_bytes);
        return;
    }
    PFILE_DIRECTORY_INFORMATION d = (PFILE_DIRECTORY_INFORMATION)out;
    d->FileIndex = index;
    d->CreationTime.QuadPart = (LONGLONG)info->creation_time;
    d->LastAccessTime.QuadPart = (LONGLONG)info->access_time;
    d->LastWriteTime.QuadPart = (LONGLONG)info->write_time;
    d->ChangeTime.QuadPart = (LONGLONG)info->change_time;
    d->EndOfFile.QuadPart = (LONGLONG)info->size;
    d->AllocationSize.QuadPart = (LONGLONG)info->allocation_size;
    d->FileAttributes = attrs;
    d->FileNameLength = name_bytes;
    /* the size of the extended attributes of a link is its tag, which FindFirstFile gives as dwReserved0. */
    ULONG tag = (attrs & FILE_ATTRIBUTE_REPARSE_POINT) ? info->reparse_tag : 0;
    switch (klass) {
    case FileDirectoryInformation:
        memcpy(d->FileName, name, name_bytes);
        break;
    case FileFullDirectoryInformation:
        ((PFILE_FULL_DIR_INFORMATION)out)->EaSize = tag;
        memcpy(((PFILE_FULL_DIR_INFORMATION)out)->FileName, name, name_bytes);
        break;
    case FileIdFullDirectoryInformation:
        ((PFILE_ID_FULL_DIR_INFORMATION)out)->EaSize = tag;
        ((PFILE_ID_FULL_DIR_INFORMATION)out)->FileId.QuadPart = (LONGLONG)info->file_id;
        memcpy(((PFILE_ID_FULL_DIR_INFORMATION)out)->FileName, name, name_bytes);
        break;
    case FileBothDirectoryInformation:
        ((PFILE_BOTH_DIR_INFORMATION)out)->EaSize = tag;
        memcpy(((PFILE_BOTH_DIR_INFORMATION)out)->FileName, name, name_bytes);
        break;
    case FileIdBothDirectoryInformation:
        ((PFILE_ID_BOTH_DIR_INFORMATION)out)->EaSize = tag;
        ((PFILE_ID_BOTH_DIR_INFORMATION)out)->FileId.QuadPart = (LONGLONG)info->file_id;
        memcpy(((PFILE_ID_BOTH_DIR_INFORMATION)out)->FileName, name, name_bytes);
        break;
    default:
        break;
    }
}

/* the host lists a directory several entries per call, instead of one call per entry. */
static NTSTATUS host_dir_entry(MIMEFS_FCB *fcb, ULONG index, MimeFsDirEntry *out)
{
    if (fcb->BatchEof && index == fcb->BatchFirst + fcb->BatchCount)
        return STATUS_NO_MORE_FILES;
    ULONG chars = 0;
    ULONG64 pattern = 0;
    if (!index && fcb->Pattern.Length && !(fcb->Pattern.Length == sizeof(WCHAR) && fcb->PatternBuffer[0] == '*')) {
        pattern = HalPhysicalOf(fcb->PatternBuffer);
        chars = fcb->Pattern.Length / sizeof(WCHAR);
        fcb->HostFiltered = TRUE;
    }
    if (!fcb->Batch)
        fcb->Batch = MmAllocateContiguousPages(DIR_BATCH * sizeof(*fcb->Batch));
    if (!fcb->Batch) {
        ULONG64 more = 0;
        ULONG64 hs = HalHypercallUnlocked(MIME_HC_FS_READDIR, fcb->HostHandle, index, HalPhysicalOf(out), 0, pattern, chars, &more);
        if (hs != MIME_HC_STATUS_OK)
            return host_status(hs, FALSE);
        if (more > 1 || (more && out->name_chars > RTL_NUMBER_OF(out->name)))
            return STATUS_DATA_ERROR;
        return more ? STATUS_SUCCESS : STATUS_NO_MORE_FILES;
    }
    if (index < fcb->BatchFirst || index - fcb->BatchFirst >= fcb->BatchCount) {
        ULONG64 got = 0;
        ULONG64 hs = HalHypercallUnlocked(MIME_HC_FS_READDIR, fcb->HostHandle, index, HalPhysicalOf(fcb->Batch), DIR_BATCH,
                                          pattern, chars, &got);
        fcb->BatchCount = 0;
        if (hs != MIME_HC_STATUS_OK)
            return host_status(hs, FALSE);
        if (got > DIR_BATCH)
            return STATUS_DATA_ERROR;
        if (!got)
            return STATUS_NO_MORE_FILES;
        fcb->BatchFirst = index;
        fcb->BatchCount = (ULONG)got;
        fcb->BatchEof = got < DIR_BATCH;
    }
    *out = fcb->Batch[index - fcb->BatchFirst];
    return out->name_chars <= RTL_NUMBER_OF(out->name) ? STATUS_SUCCESS : STATUS_DATA_ERROR;
}

static NTSTATUS NTAPI mimefs_directory(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    MIMEFS_FCB *fcb = stack->FileObject->FsContext;
    if (stack->MinorFunction != IRP_MN_QUERY_DIRECTORY)
        return complete(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    if (!fcb || !fcb->Directory)
        return complete(irp, STATUS_INVALID_PARAMETER, 0);
    FILE_INFORMATION_CLASS klass = stack->Parameters.QueryDirectory.FileInformationClass;
    if (!entry_size(klass, 0))
        return complete(irp, STATUS_INVALID_INFO_CLASS, 0);

    QUERY_PATH path;
    if (!copy_query_path(stack->FileObject, &path))
        return complete(irp, STATUS_NAME_TOO_LONG, 0);
    PCUNICODE_STRING dir = &path.Name;
    BOOLEAN first_query = fcb->Pattern.Buffer == nullptr;
    PUNICODE_STRING pattern = stack->Parameters.QueryDirectory.FileName;
    BOOLEAN changed = fcb->HostFiltered && pattern && pattern->Length &&
                      (pattern->Length != fcb->Pattern.Length || memcmp(pattern->Buffer, fcb->PatternBuffer, pattern->Length));
    if ((stack->Flags & SL_RESTART_SCAN) || first_query || changed) {
        fcb->DirIndex = 0;
        fcb->BatchEof = FALSE;
        fcb->HostFiltered = FALSE;
        fcb->BatchCount = 0; /* the host lists the directory again for index 0. */
        fcb->RomIndex = 0;
        fcb->HostDone = FALSE;
        fcb->DotIndex = 0;
        fcb->DotsDone = fcb->IsRoot;
        /* the listing's sizes come from the host: flush buffered writes for files of this directory first. */
        NTSTATUS synced = FsWbSyncPath(fcb->Volume, dir, TRUE);
        if (!NT_SUCCESS(synced))
            return complete(irp, synced, 0);
    }
    if (pattern && pattern->Length) {
        ULONG n = pattern->Length / sizeof(WCHAR);
        if (n > RTL_NUMBER_OF(fcb->PatternBuffer))
            n = RTL_NUMBER_OF(fcb->PatternBuffer);
        memcpy(fcb->PatternBuffer, pattern->Buffer, n * sizeof(WCHAR));
        fcb->Pattern.Buffer = fcb->PatternBuffer;
        fcb->Pattern.Length = (USHORT)(n * sizeof(WCHAR));
    } else if (first_query) {
        fcb->PatternBuffer[0] = '*';
        fcb->Pattern.Buffer = fcb->PatternBuffer;
        fcb->Pattern.Length = sizeof(WCHAR);
    }
    ULONG plen = fcb->Pattern.Length / sizeof(WCHAR);

    MimeFsDirEntry *de = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(MimeFsDirEntry), KI_TAG('M', 'f', 'D', 'e'));
    if (!de)
        return complete(irp, STATUS_INSUFFICIENT_RESOURCES, 0);
    BOOLEAN has_rom = fcb->Volume == MIME_FS_VOLUME_SYSTEM && rom_dir_has_children(dir);
    PUCHAR out = irp->UserBuffer;
    ULONG length = stack->Parameters.QueryDirectory.Length;
    ULONG used = 0, last = (ULONG)-1, count = 0;
    BOOLEAN single = (stack->Flags & SL_RETURN_SINGLE_ENTRY) != 0;
    NTSTATUS status = STATUS_SUCCESS;

    for (;;) {
        const WCHAR *name;
        ULONG name_chars;
        static const WCHAR dot[] = L"..";
        ULONG index;
        if (!fcb->DotsDone) {
            name = dot;
            name_chars = fcb->DotIndex + 1;
            index = fcb->DirIndex;
        } else if (!fcb->HostDone) {
            NTSTATUS entry = host_dir_entry(fcb, fcb->DirIndex, de);
            if (entry == STATUS_NO_MORE_FILES) {
                fcb->HostDone = TRUE;
                continue;
            }
            if (!NT_SUCCESS(entry)) {
                status = entry;
                break;
            }
            name = de->name;
            name_chars = de->name_chars;
            index = fcb->DirIndex;
        } else {
            if (!has_rom)
                break;
            const MimeRomEntry *rom = HalRomEntry(fcb->RomIndex);
            if (!rom)
                break;
            name_chars = rom_child(dir, rom, de->name, RTL_NUMBER_OF(de->name));
            if (!name_chars) {
                fcb->RomIndex++;
                continue;
            }
            rom_info(rom, &de->info);
            name = de->name;
            index = 0x80000000u | fcb->RomIndex;
        }
        if (!name_matches(fcb->Pattern.Buffer, plen, name, name_chars) ||
            (has_rom && fcb->DotsDone && !fcb->HostDone && shadowed_by_rom(dir, name, name_chars))) {
            if (!fcb->DotsDone) {
                if (++fcb->DotIndex == 2)
                    fcb->DotsDone = TRUE;
            } else if (!fcb->HostDone) {
                fcb->DirIndex++;
            } else {
                fcb->RomIndex++;
            }
            continue;
        }
        ULONG size = entry_size(klass, name_chars * sizeof(WCHAR));
        ULONG aligned = (used + 7) & ~7u;
        if (aligned + size > length) {
            if (count == 0)
                status = STATUS_BUFFER_OVERFLOW;
            break;
        }
        if (last != (ULONG)-1)
            *(PULONG)(out + last) = aligned - last;
        if (!fcb->DotsDone)
            HalHypercallUnlocked(MIME_HC_FS_QUERY, fcb->HostHandle, HalPhysicalOf(&de->info), 0, 0, 0, 0, nullptr);
        write_entry(out + aligned, klass, &de->info, name, name_chars * sizeof(WCHAR), index);
        last = aligned;
        used = aligned + size;
        count++;
        if (!fcb->DotsDone) {
            if (++fcb->DotIndex == 2)
                fcb->DotsDone = TRUE;
        } else if (!fcb->HostDone) {
            fcb->DirIndex++;
        } else {
            fcb->RomIndex++;
        }
        if (single)
            break;
    }
    ExFreePool(de);
    if (count == 0 && status == STATUS_SUCCESS)
        status = first_query ? STATUS_NO_SUCH_FILE : STATUS_NO_MORE_FILES;
    return complete(irp, status, used);
}

static NTSTATUS NTAPI mimefs_query_volume(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    MIMEFS_VOLUME *vol = device->DeviceExtension;
    PUCHAR out = irp->UserBuffer;
    ULONG length = stack->Parameters.QueryVolume.Length;
    switch (stack->Parameters.QueryVolume.FsInformationClass) {
    case FileFsDeviceInformation:
        if (length < sizeof(FILE_FS_DEVICE_INFORMATION))
            return complete(irp, STATUS_INFO_LENGTH_MISMATCH, 0);
        ((PFILE_FS_DEVICE_INFORMATION)out)->DeviceType = device->DeviceType == FILE_DEVICE_CD_ROM ? FILE_DEVICE_CD_ROM
                                                                                                  : FILE_DEVICE_DISK;
        ((PFILE_FS_DEVICE_INFORMATION)out)->Characteristics = device->Characteristics;
        return complete(irp, STATUS_SUCCESS, sizeof(FILE_FS_DEVICE_INFORMATION));
    case FileFsAttributeInformation: {
        /* FILE_FS_ATTRIBUTE_INFORMATION: flags, max component, name length, name. */
        static const WCHAR fs[] = L"NTFS";
        ULONG need = 12 + sizeof(fs) - sizeof(WCHAR);
        if (length < 12)
            return complete(irp, STATUS_INFO_LENGTH_MISMATCH, 0);
        ((PULONG)out)[0] = 0x00000003 | 0x00000004 | 0x00000002; /* case preserved, unicode names. */
        if (vol->DriveFlags & MIME_FS_DRIVE_READ_ONLY)
            ((PULONG)out)[0] |= FILE_READ_ONLY_VOLUME;
#if defined(__x86_64__)
        else
            ((PULONG)out)[0] |= FILE_SUPPORTS_SPARSE_FILES;
#endif
        ((PULONG)out)[1] = 255;
        ((PULONG)out)[2] = sizeof(fs) - sizeof(WCHAR);
        ULONG copy = length - 12 < sizeof(fs) - sizeof(WCHAR) ? length - 12 : (ULONG)(sizeof(fs) - sizeof(WCHAR));
        memcpy(out + 12, fs, copy);
        return complete(irp, copy == sizeof(fs) - sizeof(WCHAR) ? STATUS_SUCCESS : STATUS_BUFFER_OVERFLOW, 12 + copy);
        (void)need;
    }
    case FileFsVolumeInformation: {
        /* creation time, serial, label length, supports objects, label. */
        ULONG label_bytes = (ULONG)(wcslen(vol->Label) * sizeof(WCHAR));
        if (length < 18)
            return complete(irp, STATUS_INFO_LENGTH_MISMATCH, 0);
        memset(out, 0, 18);
        *(PULONG)(out + 8) = vol->Serial;
        *(PULONG)(out + 12) = label_bytes;
        ULONG copy = length - 18 < label_bytes ? length - 18 : label_bytes;
        memcpy(out + 18, vol->Label, copy);
        return complete(irp, copy == label_bytes ? STATUS_SUCCESS : STATUS_BUFFER_OVERFLOW, 18 + copy);
    }
    case FileFsSizeInformation:
    case FileFsFullSizeInformation:
    case FileFsFullSizeInformationEx: {
        FS_INFORMATION_CLASS klass = stack->Parameters.QueryVolume.FsInformationClass;
        ULONG need = klass == FileFsSizeInformation ? 24 : klass == FileFsFullSizeInformation ? 32
                                                                                                : sizeof(FILE_FS_FULL_SIZE_INFORMATION_EX);
        if (length < need)
            return complete(irp, STATUS_INFO_LENGTH_MISMATCH, 0);
        MimeFsVolumeInfo volume;
        MIMEFS_FCB *fcb = stack->FileObject ? stack->FileObject->FsContext : nullptr;
        /* the size is that of the host file system the file is on. */
        if (fcb && !fcb->Rom && !NT_SUCCESS(ensure_host(fcb, stack->FileObject)))
            fcb = nullptr;
        NTSTATUS status = volume_size(vol, fcb ? fcb->HostHandle : 0, &volume);
        if (!NT_SUCCESS(status))
            return complete(irp, status, 0);
        ULONG sectors = volume.bytes_per_unit / 512;
        if (klass == FileFsFullSizeInformationEx) {
            /* the units not in use are free, those the host keeps for root are the reserved ones. */
            PFILE_FS_FULL_SIZE_INFORMATION_EX ex = (PFILE_FS_FULL_SIZE_INFORMATION_EX)out;
            memset(ex, 0, sizeof(*ex));
            ex->ActualTotalAllocationUnits = ex->CallerTotalAllocationUnits = volume.total_units;
            ex->ActualAvailableAllocationUnits = ex->CallerAvailableAllocationUnits = volume.available_units;
            ex->UsedAllocationUnits = volume.total_units - volume.free_units;
            ex->TotalReservedAllocationUnits = volume.free_units - volume.available_units;
            ex->SectorsPerAllocationUnit = sectors;
            ex->BytesPerSector = 512;
            return complete(irp, STATUS_SUCCESS, need);
        }
        PLARGE_INTEGER v = (PLARGE_INTEGER)out;
        v[0].QuadPart = (LONGLONG)volume.total_units;
        if (need == 32) {
            v[1].QuadPart = (LONGLONG)volume.available_units;
            v[2].QuadPart = (LONGLONG)volume.free_units;
            ((PULONG)(out + 24))[0] = sectors;
            ((PULONG)(out + 24))[1] = 512;
        } else {
            v[1].QuadPart = (LONGLONG)volume.free_units;
            ((PULONG)(out + 16))[0] = sectors;
            ((PULONG)(out + 16))[1] = 512;
        }
        return complete(irp, STATUS_SUCCESS, need);
    }
    default:
        return complete(irp, STATUS_INVALID_INFO_CLASS, 0);
    }
}

/* a new label lasts as long as the machine runs: the host keeps no label of a volume to change. */
static NTSTATUS NTAPI mimefs_set_volume(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    MIMEFS_VOLUME *vol = device->DeviceExtension;
    PUCHAR in = irp->UserBuffer;
    ULONG length = stack->Parameters.QueryVolume.Length;
    if (stack->Parameters.QueryVolume.FsInformationClass != FileFsLabelInformation)
        return complete(irp, STATUS_INVALID_INFO_CLASS, 0);
    if (length < sizeof(ULONG))
        return complete(irp, STATUS_INFO_LENGTH_MISMATCH, 0);
    ULONG bytes = ((PFILE_FS_LABEL_INFORMATION)in)->VolumeLabelLength;
    if (bytes > length - FIELD_OFFSET(FILE_FS_LABEL_INFORMATION, VolumeLabel))
        return complete(irp, STATUS_INFO_LENGTH_MISMATCH, 0);
    ULONG chars = bytes / sizeof(WCHAR);
    if (chars >= RTL_NUMBER_OF(vol->Label))
        return complete(irp, STATUS_INVALID_VOLUME_LABEL, 0);
    memcpy(vol->Label, ((PFILE_FS_LABEL_INFORMATION)in)->VolumeLabel, chars * sizeof(WCHAR));
    vol->Label[chars] = 0;
    return complete(irp, STATUS_SUCCESS, 0);
}

/* the whole descriptor as a reference in the information, see IopGetFileSecurity. */
static NTSTATUS NTAPI mimefs_query_security(PDEVICE_OBJECT device, PIRP irp)
{
    PFILE_OBJECT file = IoGetCurrentIrpStackLocation(irp)->FileObject;
    MIMEFS_FCB *fcb = file->FsContext;
    MIMEFS_VOLUME *vol = device->DeviceExtension;
    if (!fcb)
        return complete(irp, STATUS_INVALID_HANDLE, 0);
    SD_BLOB *sd;
    NTSTATUS status = fcb->Rom ? MimeFsRomSecurity(&sd)
                               : MimeFsEffectiveSecurity(vol->HostVolume, fcb->HostHandle, &file->FileName, 0,
                                                         fcb->Directory, &sd);
    return complete(irp, status, NT_SUCCESS(status) ? (ULONG_PTR)sd : 0);
}

static NTSTATUS NTAPI mimefs_set_security(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    MIMEFS_FCB *fcb = stack->FileObject->FsContext;
    if (!fcb)
        return complete(irp, STATUS_INVALID_HANDLE, 0);
    /* the files the machine ships are read only. */
    if (fcb->Rom)
        return complete(irp, STATUS_ACCESS_DENIED, 0);
    return complete(irp, MimeFsStoreSecurity(fcb->HostHandle, stack->Parameters.Others.Argument1), 0);
}

/*
 * the storage ioctls a fingerprint of the machine reads: the device number, the descriptor of the nvme drive
 * the reference machine ships, its geometry and the extents of the volume. a volume has no bus of its own, so the
 * answers name the drive the way stornvme reports one.
 */
#define IOCTL_STORAGE_QUERY_PROPERTY 0x002D1400u
#define IOCTL_STORAGE_GET_DEVICE_NUMBER 0x002D1080u
#define IOCTL_STORAGE_CHECK_VERIFY 0x002D4800u
#define IOCTL_DISK_GET_DRIVE_GEOMETRY 0x00070000u
#define IOCTL_DISK_GET_DRIVE_LAYOUT_EX 0x00070050u
#define IOCTL_VOLUME_QUERY_VOLUME_NUMBER 0x0056001Cu
#define IOCTL_VOLUME_GET_GPT_ATTRIBUTES 0x00560038u
#define IOCTL_DISK_GET_DRIVE_GEOMETRY_EX 0x000700A0u
#define IOCTL_DISK_GET_LENGTH_INFO 0x0007405Cu
#define IOCTL_DISK_GET_PARTITION_INFO_EX 0x00070048u
#define IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS 0x00560000u

typedef struct MIMEFS_DEVICE_NUMBER {
    ULONG DeviceType;
    ULONG DeviceNumber;
    ULONG PartitionNumber;
} MIMEFS_DEVICE_NUMBER;

typedef struct MIMEFS_DEVICE_DESCRIPTOR {
    ULONG Version;
    ULONG Size;
    UCHAR DeviceType;
    UCHAR DeviceTypeModifier;
    BOOLEAN RemovableMedia;
    BOOLEAN CommandQueueing;
    ULONG VendorIdOffset;
    ULONG ProductIdOffset;
    ULONG ProductRevisionOffset;
    ULONG SerialNumberOffset;
    ULONG BusType;
    ULONG RawPropertiesLength;
    UCHAR RawDeviceProperties[1];
} MIMEFS_DEVICE_DESCRIPTOR;

typedef struct MIMEFS_ADAPTER_DESCRIPTOR {
    ULONG Version;
    ULONG Size;
    ULONG MaximumTransferLength;
    ULONG MaximumPhysicalPages;
    ULONG AlignmentMask;
    BOOLEAN AdapterUsesPio;
    BOOLEAN AdapterScansDown;
    BOOLEAN CommandQueueing;
    BOOLEAN AcceleratedTransfer;
    UCHAR BusType;
    USHORT BusMajorVersion;
    USHORT BusMinorVersion;
    UCHAR SrbType;
    UCHAR AddressType;
} MIMEFS_ADAPTER_DESCRIPTOR;

typedef struct MIMEFS_DISK_GEOMETRY {
    LONGLONG Cylinders;
    ULONG MediaType;
    ULONG TracksPerCylinder;
    ULONG SectorsPerTrack;
    ULONG BytesPerSector;
} MIMEFS_DISK_GEOMETRY;

/* the size of the host file system holding the file, the volume root when host is 0. */
static NTSTATUS volume_size(MIMEFS_VOLUME *vol, ULONG64 host, MimeFsVolumeInfo *out)
{
    MimeFsVolumeInfo *info = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*info), KI_TAG('F', 's', 'V', 'l'));
    if (!info)
        return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS status = host_status(HalHypercall(MIME_HC_FS_VOLUME_QUERY, vol->HostVolume, HalPhysicalOf(info), host, 0,
                                               0, 0, nullptr), FALSE);
    if (NT_SUCCESS(status) && (!info->bytes_per_unit || info->bytes_per_unit % 512 || info->total_units > INT64_MAX ||
                               info->available_units > info->free_units || info->free_units > info->total_units))
        status = STATUS_UNSUCCESSFUL;
    if (NT_SUCCESS(status))
        *out = *info;
    ExFreePool(info);
    return status;
}

static NTSTATUS volume_bytes(MIMEFS_VOLUME *vol, ULONGLONG *bytes)
{
    MimeFsVolumeInfo info;
    NTSTATUS status = volume_size(vol, 0, &info);
    if (NT_SUCCESS(status))
        *bytes = info.total_units * info.bytes_per_unit;
    return status;
}

/* a serial of the drive, from the uuid of the machine so it keeps. */
static void drive_serial(PUCHAR out)
{
    static const char hex[] = "0123456789abcdef";
    for (ULONG i = 0; i < 12; i++)
        out[i] = hex[HalBootInfo->system_uuid[i % 16] & 0xF];
    out[12] = 0;
}

static NTSTATUS storage_query(PIRP irp, PIO_STACK_LOCATION stack, MIMEFS_VOLUME *vol, ULONG length)
{
    /* only the standard queries of the device and the adapter are answered. */
    if (stack->Parameters.DeviceIoControl.InputBufferLength < 8)
        return complete(irp, STATUS_INFO_LENGTH_MISMATCH, 0);
    const ULONG *query = irp->AssociatedIrp.SystemBuffer;
    if (!query)
        return complete(irp, STATUS_INVALID_PARAMETER, 0);
    if (query[1] != 0)
        return complete(irp, STATUS_INVALID_PARAMETER, 0);
    if (query[0] == 1) {
        if (length < sizeof(MIMEFS_ADAPTER_DESCRIPTOR))
            return complete(irp, STATUS_BUFFER_TOO_SMALL, sizeof(MIMEFS_ADAPTER_DESCRIPTOR));
        MIMEFS_ADAPTER_DESCRIPTOR *adapter = (MIMEFS_ADAPTER_DESCRIPTOR *)irp->AssociatedIrp.SystemBuffer;
        memset(adapter, 0, sizeof(*adapter));
        adapter->Version = sizeof(*adapter);
        adapter->Size = sizeof(*adapter);
        adapter->MaximumTransferLength = 0x100000;
        adapter->MaximumPhysicalPages = 0x100000 / 4096;
        adapter->AlignmentMask = 3;
        adapter->AdapterScansDown = TRUE;
        adapter->CommandQueueing = TRUE;
        adapter->AcceleratedTransfer = TRUE;
        adapter->BusType = 0x11; /* Nvme */
        adapter->SrbType = 1;    /* Scsi request block. */
        return complete(irp, STATUS_SUCCESS, sizeof(*adapter));
    }
    if (query[0] != 0)
        return complete(irp, STATUS_INVALID_PARAMETER, 0);

    static const char vendor[] = "NVMe    ";
#if defined(__aarch64__)
    static const char product[] = "KBG40ZNS1T02 NVMe KIOXIA 1024GB";
#else
    static const char product[] = "SAMSUNG MZVL21T0HCLR-00BL2";
#endif
    static const char revision[] = "AGXA0101";
    char serial[16];
    drive_serial((PUCHAR)serial);
    ULONG need = sizeof(MIMEFS_DEVICE_DESCRIPTOR) + sizeof(vendor) + sizeof(product) + sizeof(revision) + sizeof(serial);
    if (length < need)
        return complete(irp, STATUS_BUFFER_TOO_SMALL, need);

    MIMEFS_DEVICE_DESCRIPTOR *desc = (MIMEFS_DEVICE_DESCRIPTOR *)irp->AssociatedIrp.SystemBuffer;
    memset(desc, 0, need);
    desc->Version = sizeof(*desc);
    desc->Size = need;
    desc->DeviceType = 0x07; /* disk */
    desc->RemovableMedia = FALSE;
    desc->CommandQueueing = TRUE;
    desc->BusType = 0x11; /* Nvme */
    ULONG at = sizeof(*desc);
    desc->VendorIdOffset = at;
    memcpy((PUCHAR)desc + at, vendor, sizeof(vendor));
    at += sizeof(vendor);
    desc->ProductIdOffset = at;
    memcpy((PUCHAR)desc + at, product, sizeof(product));
    at += sizeof(product);
    desc->ProductRevisionOffset = at;
    memcpy((PUCHAR)desc + at, revision, sizeof(revision));
    at += sizeof(revision);
    desc->SerialNumberOffset = at;
    memcpy((PUCHAR)desc + at, serial, sizeof(serial));
    at += sizeof(serial);
    (void)vol;
    return complete(irp, STATUS_SUCCESS, need);
}

static __attribute__((noinline)) NTSTATUS NTAPI mimefs_device_control_general(
    PIRP irp, PIO_STACK_LOCATION stack, MIMEFS_VOLUME *vol, ULONG length, ULONG code)
{
    BOOLEAN of_file = stack->FileObject && stack->FileObject->FileName.Length;
    /* A root-directory handle is also a file, while a kernel-built volume IRP can have no FileObject. */
    if (of_file)
        return complete(irp, STATUS_INVALID_PARAMETER, 0);
    if (vol->Gone)
        return complete(irp, STATUS_DEVICE_NOT_READY, 0);
    if (length && !irp->AssociatedIrp.SystemBuffer)
        return complete(irp, STATUS_INVALID_PARAMETER, 0);
    if ((vol->DriveFlags & MIME_FS_DRIVE_CDROM) &&
        (code == IOCTL_DISK_GET_DRIVE_LAYOUT_EX || code == IOCTL_DISK_GET_PARTITION_INFO_EX ||
         code == IOCTL_VOLUME_GET_GPT_ATTRIBUTES))
        return complete(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    switch (code) {
    case IOCTL_STORAGE_QUERY_PROPERTY:
        return storage_query(irp, stack, vol, length);
    case IOCTL_STORAGE_CHECK_VERIFY:
        return complete(irp, STATUS_SUCCESS, 0);
    case IOCTL_DISK_GET_LENGTH_INFO: {
        ULONGLONG bytes;
        NTSTATUS status = vol->Raw ? disk_bytes(vol, &bytes) : volume_bytes(vol, &bytes);
        if (!NT_SUCCESS(status))
            return complete(irp, status, 0);
        if (length < sizeof(bytes))
            return complete(irp, STATUS_BUFFER_TOO_SMALL, sizeof(bytes));
        *(ULONGLONG *)irp->AssociatedIrp.SystemBuffer = bytes;
        return complete(irp, STATUS_SUCCESS, sizeof(bytes));
    }
    case IOCTL_DISK_GET_PARTITION_INFO_EX:
    case IOCTL_DISK_GET_DRIVE_LAYOUT_EX: {
        BOOLEAN layout = code == IOCTL_DISK_GET_DRIVE_LAYOUT_EX;
        ULONG need = layout ? 192 : 144;
        if (length < need)
            return complete(irp, STATUS_BUFFER_TOO_SMALL, need);
        ULONGLONG bytes;
        NTSTATUS status = volume_bytes(vol, &bytes);
        if (!NT_SUCCESS(status))
            return complete(irp, status, 0);
        PUCHAR out = irp->AssociatedIrp.SystemBuffer;
        if (layout) {
            memset(out, 0, need);
            put32(out, 1); /* PARTITION_STYLE_GPT */
            put32(out + 4, 1);
            gpt_guid(vol, out + 8);
            put64(out + 24, GPT_FIRST * 512);
            put64(out + 32, bytes);
            put32(out + 40, GPT_ENTRIES);
            out += 48;
        }
        partition_info(vol, out, bytes);
        return complete(irp, STATUS_SUCCESS, need);
    }
    case IOCTL_DISK_GET_DRIVE_GEOMETRY:
    case IOCTL_DISK_GET_DRIVE_GEOMETRY_EX: {
        ULONGLONG bytes;
        NTSTATUS status = vol->Raw ? disk_bytes(vol, &bytes) : volume_bytes(vol, &bytes);
        if (!NT_SUCCESS(status))
            return complete(irp, status, 0);
        BOOLEAN ex = code == IOCTL_DISK_GET_DRIVE_GEOMETRY_EX;
        ULONG need = sizeof(MIMEFS_DISK_GEOMETRY) + (ex ? sizeof(LONGLONG) : 0);
        if (length < need)
            return complete(irp, STATUS_BUFFER_TOO_SMALL, need);
        MIMEFS_DISK_GEOMETRY *geometry = (MIMEFS_DISK_GEOMETRY *)irp->AssociatedIrp.SystemBuffer;
        memset(geometry, 0, need);
        geometry->MediaType = 12; /* fixed */
        geometry->TracksPerCylinder = 255;
        geometry->SectorsPerTrack = 63;
        geometry->BytesPerSector = 512;
        ULONGLONG sectors = bytes / 512;
        geometry->Cylinders = (LONGLONG)(sectors / (255ull * 63ull));
        if (ex)
            *(ULONGLONG *)((PUCHAR)geometry + sizeof(*geometry)) = bytes;
        return complete(irp, STATUS_SUCCESS, need);
    }
    case IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS: {
        /* VOLUME_DISK_EXTENTS with one DISK_EXTENT at byte 8 (also for WoW64). */
        struct {
            ULONG Count, Pad1, DiskNumber, Pad2;
            LONGLONG StartingOffset;
            ULONGLONG ExtentLength;
        } *out = irp->AssociatedIrp.SystemBuffer;
        if (length < sizeof(*out))
            return complete(irp, STATUS_BUFFER_TOO_SMALL, sizeof(*out));
        ULONGLONG bytes;
        NTSTATUS status = volume_bytes(vol, &bytes);
        if (!NT_SUCCESS(status))
            return complete(irp, status, 0);
        *out = (typeof(*out)){.Count = 1, .DiskNumber = volume_disk_number(vol),
                              .StartingOffset = GPT_FIRST * 512, .ExtentLength = bytes};
        return complete(irp, STATUS_SUCCESS, sizeof(*out));
    }
    case IOCTL_VOLUME_QUERY_VOLUME_NUMBER: {
        const ULONG need = sizeof(ULONG) + 8 * sizeof(WCHAR);
        if (length < need)
            return complete(irp, STATUS_BUFFER_TOO_SMALL, need);
        PUCHAR out = irp->AssociatedIrp.SystemBuffer;
        put32(out, volume_disk_number(vol));
        static const WCHAR manager[8] = {L'V', L'O', L'L', L'M', L'G', L'R', L' ', L' '};
        memcpy(out + sizeof(ULONG), manager, sizeof(manager));
        return complete(irp, STATUS_SUCCESS, need);
    }
    case IOCTL_VOLUME_GET_GPT_ATTRIBUTES:
        if (length < sizeof(ULONGLONG))
            return complete(irp, STATUS_BUFFER_TOO_SMALL, sizeof(ULONGLONG));
        put64(irp->AssociatedIrp.SystemBuffer, gpt_attributes(vol));
        return complete(irp, STATUS_SUCCESS, sizeof(ULONGLONG));
    default:
        return complete(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    }
}

static __attribute__((noinline)) NTSTATUS NTAPI mimefs_device_control_error(PIRP irp, NTSTATUS status, ULONG_PTR info)
{
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = info;
    IofCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

static NTSTATUS NTAPI mimefs_device_control(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    MIMEFS_VOLUME *vol = device->DeviceExtension;
    ULONG code = stack->Parameters.DeviceIoControl.IoControlCode;

    /*
     * Device-number queries are the hottest storage control path. Keep this branch independent of the much larger
     * metadata dispatcher so its register set, instruction footprint and completion path stay small.
     */
    if (__builtin_expect(code == IOCTL_STORAGE_GET_DEVICE_NUMBER, 1)) {
        ULONG length = stack->Parameters.DeviceIoControl.OutputBufferLength;
        if (__builtin_expect(stack->FileObject && stack->FileObject->FileName.Length, 0))
            return mimefs_device_control_error(irp, STATUS_INVALID_PARAMETER, 0);
        MIMEFS_DEVICE_NUMBER *number = (MIMEFS_DEVICE_NUMBER *)irp->AssociatedIrp.SystemBuffer;
        if (__builtin_expect((ULONG)vol->Gone | (length < sizeof(*number)) | (!number), 0)) {
            if (vol->Gone)
                return mimefs_device_control_error(irp, STATUS_DEVICE_NOT_READY, 0);
            if (length < sizeof(*number))
                return mimefs_device_control_error(irp, STATUS_BUFFER_TOO_SMALL, sizeof(*number));
            return mimefs_device_control_error(irp, STATUS_INVALID_PARAMETER, 0);
        }
        number->DeviceType = FILE_DEVICE_DISK;
        /* a host drive is a disk of its own with one partition. */
        number->DeviceNumber = vol->DeviceNumber;
        number->PartitionNumber = vol->PartitionNumber;
        irp->IoStatus.Status = STATUS_SUCCESS;
        irp->IoStatus.Information = sizeof(*number);
        IofCompleteRequest(irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }

    return mimefs_device_control_general(irp, stack, vol, stack->Parameters.DeviceIoControl.OutputBufferLength, code);
}

/*
 * the statistics of the file system, as ntfs gives them: one entry for each processor, each the common counters then
 * the counters of the file system, and padded to a multiple of 64 bytes. a buffer that cannot hold the first entry's
 * header is too small, and one that cannot hold every entry gets what fits with STATUS_BUFFER_OVERFLOW. the counters
 * of the user's files are the ones the volume keeps, and the ones of the metadata and of the file system itself stay
 * zero, as the volume has no such structures of its own.
 */
#define FSCTL_FILESYSTEM_GET_STATISTICS 0x00090060u
#define FSCTL_FILESYSTEM_GET_STATISTICS_EX 0x00090278u
#define FILESYSTEM_STATISTICS_TYPE_NTFS 1

typedef struct MIMEFS_STATISTICS {
    USHORT FileSystemType;
    USHORT Version;
    ULONG SizeOfCompleteStructure;
    ULONG UserFileReads;
    ULONG UserFileReadBytes;
    ULONG UserDiskReads;
    ULONG UserFileWrites;
    ULONG UserFileWriteBytes;
    ULONG UserDiskWrites;
    ULONG MetaDataReads;
    ULONG MetaDataReadBytes;
    ULONG MetaDataDiskReads;
    ULONG MetaDataWrites;
    ULONG MetaDataWriteBytes;
    ULONG MetaDataDiskWrites;
} MIMEFS_STATISTICS;

typedef struct MIMEFS_STATISTICS_EX {
    USHORT FileSystemType;
    USHORT Version;
    ULONG SizeOfCompleteStructure;
    ULONG64 UserFileReads;
    ULONG64 UserFileReadBytes;
    ULONG64 UserDiskReads;
    ULONG64 UserFileWrites;
    ULONG64 UserFileWriteBytes;
    ULONG64 UserDiskWrites;
    ULONG64 MetaDataReads;
    ULONG64 MetaDataReadBytes;
    ULONG64 MetaDataDiskReads;
    ULONG64 MetaDataWrites;
    ULONG64 MetaDataWriteBytes;
    ULONG64 MetaDataDiskWrites;
} MIMEFS_STATISTICS_EX;

/* the sizes of the counters of ntfs that follow: NTFS_STATISTICS, and NTFS_STATISTICS_EX with its wide counters. */
#define MIMEFS_NTFS_STATISTICS_SIZE 212
#define MIMEFS_NTFS_STATISTICS_EX_SIZE 408

static NTSTATUS fs_statistics(PIRP irp, MIMEFS_VOLUME *vol, ULONG length, BOOLEAN wide)
{
    ULONG header = wide ? sizeof(MIMEFS_STATISTICS_EX) : sizeof(MIMEFS_STATISTICS);
    ULONG stride = (header + (wide ? MIMEFS_NTFS_STATISTICS_EX_SIZE : MIMEFS_NTFS_STATISTICS_SIZE) + 63) & ~63u;
    ULONG count = KeNumberProcessors ? KeNumberProcessors : 1;
    if (count > MIMEFS_MAX_CPUS)
        count = MIMEFS_MAX_CPUS;
    ULONG total = stride * count;
    if (length < header)
        return complete(irp, STATUS_BUFFER_TOO_SMALL, 0);
    PUCHAR out = irp->UserBuffer;
    ULONG written = length < total ? length : total;
    memset(out, 0, written);
    for (ULONG cpu = 0; cpu < count; cpu++) {
        ULONG at = cpu * stride;
        if (at >= written)
            break;
        /* an entry is built whole and copied as far as the buffer goes. */
        UCHAR entry[sizeof(MIMEFS_STATISTICS_EX)] = {};
        const MIMEFS_COUNTERS *c = &vol->Counters[cpu];
        if (wide) {
            MIMEFS_STATISTICS_EX *e = (MIMEFS_STATISTICS_EX *)entry;
            e->FileSystemType = FILESYSTEM_STATISTICS_TYPE_NTFS;
            e->Version = 1;
            e->SizeOfCompleteStructure = stride;
            e->UserFileReads = e->UserDiskReads = c->Reads;
            e->UserFileReadBytes = c->ReadBytes;
            e->UserFileWrites = e->UserDiskWrites = c->Writes;
            e->UserFileWriteBytes = c->WriteBytes;
        } else {
            MIMEFS_STATISTICS *e = (MIMEFS_STATISTICS *)entry;
            e->FileSystemType = FILESYSTEM_STATISTICS_TYPE_NTFS;
            e->Version = 1;
            e->SizeOfCompleteStructure = stride;
            e->UserFileReads = e->UserDiskReads = (ULONG)c->Reads;
            e->UserFileReadBytes = (ULONG)c->ReadBytes;
            e->UserFileWrites = e->UserDiskWrites = (ULONG)c->Writes;
            e->UserFileWriteBytes = (ULONG)c->WriteBytes;
        }
        ULONG n = written - at < header ? written - at : header;
        memcpy(out + at, entry, n);
    }
    return complete(irp, written < total ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS, written);
}

/*
 * what a buffer of reparse data may hold, in the order that Windows tests it: the size, the tag, the lengths and the
 * way a symbolic link or a junction names its target.
 */
static NTSTATUS validate_reparse(const REPARSE_DATA_BUFFER *b, ULONG length)
{
    if (length < REPARSE_DATA_BUFFER_HEADER_SIZE || length > MAXIMUM_REPARSE_DATA_BUFFER_SIZE)
        return STATUS_IO_REPARSE_DATA_INVALID;
    ULONG tag = b->ReparseTag;
    if ((tag & 0x0FFF0000u) || tag <= 2 || (tag & 0xC0000000u) == 0x40000000u || tag == IO_REPARSE_TAG_GLOBAL_REPARSE ||
        (tag & 0x30000000u) == 0x30000000u)
        return STATUS_IO_REPARSE_TAG_INVALID;
    ULONG data = b->ReparseDataLength;
    BOOLEAN plain = data + REPARSE_DATA_BUFFER_HEADER_SIZE == length;
    if (!plain && data + REPARSE_GUID_DATA_BUFFER_HEADER_SIZE != length)
        return STATUS_IO_REPARSE_DATA_INVALID;
    if (!plain) {
        /* a buffer with a GUID: the tag of somebody else, and the GUID is not empty. */
        const UCHAR *guid = (const UCHAR *)b + 8;
        BOOLEAN empty = TRUE;
        for (ULONG i = 0; i < 16; i++)
            empty &= guid[i] == 0;
        if (tag == IO_REPARSE_TAG_MOUNT_POINT || tag == IO_REPARSE_TAG_SYMLINK || ((tag & 0x80000000u) == 0 && empty))
            return STATUS_IO_REPARSE_DATA_INVALID;
        return STATUS_SUCCESS;
    }
    if (!(tag & 0x80000000u))
        return STATUS_IO_REPARSE_DATA_INVALID;
    if (tag == IO_REPARSE_TAG_MOUNT_POINT) {
        if (data < 8)
            return STATUS_IO_REPARSE_DATA_INVALID;
        ULONG sub = b->MountPointReparseBuffer.SubstituteNameLength, print = b->MountPointReparseBuffer.PrintNameLength;
        if (b->MountPointReparseBuffer.SubstituteNameOffset != 0 || b->MountPointReparseBuffer.PrintNameOffset != sub + 2)
            return STATUS_IO_REPARSE_DATA_INVALID;
        return data == sub + print + 12 ? STATUS_SUCCESS : STATUS_IO_REPARSE_DATA_INVALID;
    }
    if (tag == IO_REPARSE_TAG_SYMLINK) {
        if (data < 12)
            return STATUS_IO_REPARSE_DATA_INVALID;
        ULONG so = b->SymbolicLinkReparseBuffer.SubstituteNameOffset, sl = b->SymbolicLinkReparseBuffer.SubstituteNameLength;
        ULONG po = b->SymbolicLinkReparseBuffer.PrintNameOffset, pl = b->SymbolicLinkReparseBuffer.PrintNameLength;
        if (so + sl > 0xFFFF || po + pl > 0xFFFF)
            return STATUS_INTEGER_OVERFLOW;
        if (length < po + pl + 20 || length < so + sl + 20 || !sl || !pl || (sl & 1) || (pl & 1) || (so & 1) || (po & 1))
            return STATUS_IO_REPARSE_DATA_INVALID;
    }
    return STATUS_SUCCESS;
}

static void reparse_changed(PFILE_OBJECT file, MIMEFS_FCB *fcb)
{
    MimeFsInfo *now = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*now), KI_TAG('M', 'f', 'I', 'n'));
    FsCacheInvalidate(fcb->Volume, fcb->FileId);
    if (now) {
        if (NT_SUCCESS(query(fcb, now))) {
            share_moved(fcb, now->file_id);
            fcb->OpenInfo = *now;
        }
        ExFreePool(now);
    }
    FsAttrChanged(fcb->Volume, file->FileName.Buffer, file->FileName.Length / sizeof(WCHAR), TRUE);
    FsNotifyReport(fcb->Volume, &file->FileName, FILE_ACTION_MODIFIED, FILE_NOTIFY_CHANGE_ATTRIBUTES);
}

static NTSTATUS reparse_host_status(ULONG64 hs)
{
    switch (hs) {
    case MIME_HC_STATUS_NOT_DIRECTORY: return STATUS_NOT_A_DIRECTORY;
    case MIME_HC_STATUS_NOT_EMPTY: return STATUS_DIRECTORY_NOT_EMPTY;
    case MIME_HC_STATUS_INVALID: return STATUS_IO_REPARSE_DATA_INVALID;
    case MIME_HC_STATUS_NOT_REPARSE: return STATUS_NOT_A_REPARSE_POINT;
    case MIME_HC_STATUS_TAG_MISMATCH: return STATUS_IO_REPARSE_TAG_MISMATCH;
    case MIME_HC_STATUS_UNSUPPORTED: return STATUS_NOT_SUPPORTED;
    default: return host_status(hs, FALSE);
    }
}

/* FSCTL_SET_REPARSE_POINT: the empty file or directory becomes a symbolic link or a junction. */
static NTSTATUS reparse_set(PIRP irp, PFILE_OBJECT file, MIMEFS_FCB *fcb, const REPARSE_DATA_BUFFER *b, ULONG length)
{
    if (KeGetPreviousMode() == UserMode && !(fcb->Access & (FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES)))
        return STATUS_ACCESS_DENIED;
    NTSTATUS status = validate_reparse(b, length);
    if (!NT_SUCCESS(status))
        return status;
    ULONG tag = b->ReparseTag;
    if (tag != IO_REPARSE_TAG_SYMLINK && tag != IO_REPARSE_TAG_MOUNT_POINT)
        return STATUS_NOT_SUPPORTED;
    if (tag == IO_REPARSE_TAG_SYMLINK && KeGetPreviousMode() == UserMode && !SeThreadHasPrivilege(35) && !developer_mode())
        return STATUS_PRIVILEGE_NOT_HELD;
    if (!fcb->HostHandle)
        return STATUS_INVALID_DEVICE_REQUEST;
    MimeFsReparse *r = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*r), KI_TAG('M', 'f', 'R', 'p'));
    if (!r)
        return STATUS_INSUFFICIENT_RESOURCES;
    memset(r, 0, sizeof(*r));
    r->tag = tag;
    r->directory = fcb->Directory;
    const UCHAR *base = (const UCHAR *)b;
    ULONG so, sl, po, pl, path;
    if (tag == IO_REPARSE_TAG_MOUNT_POINT) {
        so = b->MountPointReparseBuffer.SubstituteNameOffset;
        sl = b->MountPointReparseBuffer.SubstituteNameLength;
        po = b->MountPointReparseBuffer.PrintNameOffset;
        pl = b->MountPointReparseBuffer.PrintNameLength;
        path = 16;
    } else {
        so = b->SymbolicLinkReparseBuffer.SubstituteNameOffset;
        sl = b->SymbolicLinkReparseBuffer.SubstituteNameLength;
        po = b->SymbolicLinkReparseBuffer.PrintNameOffset;
        pl = b->SymbolicLinkReparseBuffer.PrintNameLength;
        r->flags = b->SymbolicLinkReparseBuffer.Flags & SYMLINK_FLAG_RELATIVE;
        path = 20;
    }
    if (path + so + sl > length || path + po + pl > length || (sl + pl) / sizeof(WCHAR) > MIME_REPARSE_MAX_NAME) {
        ExFreePool(r);
        return STATUS_IO_REPARSE_DATA_INVALID;
    }
    memcpy(r->names, base + path + so, sl);
    memcpy(r->names + sl / sizeof(WCHAR), base + path + po, pl);
    r->substitute_chars = sl / sizeof(WCHAR);
    r->print_chars = pl / sizeof(WCHAR);
    NTSTATUS synced = fcb->Directory ? FsWbSyncPath(fcb->Volume, &file->FileName, TRUE) : FsWbSync(&fcb->Wb);
    if (!NT_SUCCESS(synced)) {
        ExFreePool(r);
        return synced;
    }
    ULONG64 hs = HalHypercallUnlocked(MIME_HC_FS_SET_REPARSE, fcb->HostHandle, HalPhysicalOf(r), 0, 0, 0, 0, nullptr);
    ExFreePool(r);
    status = reparse_host_status(hs);
    if (NT_SUCCESS(status)) {
        fcb->Link = TRUE;
        reparse_changed(file, fcb);
    }
    return status;
}

/* FSCTL_GET_REPARSE_POINT: the data of the link, built the way the one that made it would have. */
static NTSTATUS reparse_get(PIRP irp, MIMEFS_FCB *fcb, ULONG out_length, PULONG written)
{
    if (!fcb->Link || !fcb->HostHandle)
        return STATUS_NOT_A_REPARSE_POINT;
    MimeFsReparse *r = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*r), KI_TAG('M', 'f', 'R', 'p'));
    if (!r)
        return STATUS_INSUFFICIENT_RESOURCES;
    ULONG64 hs = HalHypercallUnlocked(MIME_HC_FS_GET_REPARSE, fcb->HostHandle, HalPhysicalOf(r), 0, 0, 0, 0, nullptr);
    NTSTATUS status = reparse_host_status(hs);
    if (!NT_SUCCESS(status)) {
        ExFreePool(r);
        return status;
    }
    ULONG sl = r->substitute_chars * sizeof(WCHAR), pl = r->print_chars * sizeof(WCHAR);
    BOOLEAN junction = r->tag == IO_REPARSE_TAG_MOUNT_POINT;
    /* a symbolic link keeps the print name first, as CreateSymbolicLink writes it, a junction the substitute name. */
    ULONG header = junction ? 16 : 20, total = header + sl + pl + (junction ? 4 : 0);
    PUCHAR whole = ExAllocatePool2(POOL_FLAG_NON_PAGED, total, KI_TAG('M', 'f', 'R', 'q'));
    if (!whole) {
        ExFreePool(r);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    memset(whole, 0, total);
    REPARSE_DATA_BUFFER *b = (REPARSE_DATA_BUFFER *)whole;
    const WCHAR *sub = r->names, *print = r->names + r->substitute_chars;
    b->ReparseTag = r->tag;
    b->ReparseDataLength = (USHORT)(total - REPARSE_DATA_BUFFER_HEADER_SIZE);
    if (junction) {
        b->MountPointReparseBuffer.SubstituteNameOffset = 0;
        b->MountPointReparseBuffer.SubstituteNameLength = (USHORT)sl;
        b->MountPointReparseBuffer.PrintNameOffset = (USHORT)(sl + 2);
        b->MountPointReparseBuffer.PrintNameLength = (USHORT)pl;
        memcpy(whole + header, sub, sl);
        memcpy(whole + header + sl + 2, print, pl);
    } else {
        b->SymbolicLinkReparseBuffer.SubstituteNameOffset = (USHORT)pl;
        b->SymbolicLinkReparseBuffer.SubstituteNameLength = (USHORT)sl;
        b->SymbolicLinkReparseBuffer.PrintNameOffset = 0;
        b->SymbolicLinkReparseBuffer.PrintNameLength = (USHORT)pl;
        b->SymbolicLinkReparseBuffer.Flags = r->flags;
        memcpy(whole + header, print, pl);
        memcpy(whole + header + pl, sub, sl);
    }
    ExFreePool(r);
    if (out_length < REPARSE_DATA_BUFFER_HEADER_SIZE) {
        ExFreePool(whole);
        return STATUS_BUFFER_TOO_SMALL;
    }
    ULONG copy = out_length < total ? out_length : total;
    memcpy(irp->UserBuffer, whole, copy);
    ExFreePool(whole);
    *written = copy;
    return copy < total ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
}

/* FSCTL_DELETE_REPARSE_POINT: the empty file or directory that the link was made from is left. */
static NTSTATUS reparse_delete(PFILE_OBJECT file, MIMEFS_FCB *fcb, const REPARSE_DATA_BUFFER *b, ULONG length)
{
    if (KeGetPreviousMode() == UserMode && !(fcb->Access & (FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES)))
        return STATUS_ACCESS_DENIED;
    if (length < REPARSE_DATA_BUFFER_HEADER_SIZE)
        return STATUS_IO_REPARSE_DATA_INVALID;
    ULONG tag = b->ReparseTag;
    if (!(tag & 0x80000000u) && length < REPARSE_GUID_DATA_BUFFER_HEADER_SIZE)
        return STATUS_IO_REPARSE_DATA_INVALID;
    if (b->ReparseDataLength != 0)
        return STATUS_IO_REPARSE_DATA_INVALID;
    if (!fcb->Link || !fcb->HostHandle)
        return STATUS_NOT_A_REPARSE_POINT;
    ULONG64 hs = HalHypercallUnlocked(MIME_HC_FS_DELETE_REPARSE, fcb->HostHandle, tag, 0, 0, 0, 0, nullptr);
    NTSTATUS status = reparse_host_status(hs);
    if (NT_SUCCESS(status)) {
        fcb->Link = FALSE;
        reparse_changed(file, fcb);
    }
    return status;
}

/*
 * FSCTL_QUERY_USN_JOURNAL: the system volume is ntfs with its change journal active, as on any windows install. the
 * journal's identity comes from the volume serial, its next usn grows with what the volume wrote, and the record
 * versions are windows 11's. the buffer decides the version of the answer, the largest that fits.
 */
#define FSCTL_QUERY_USN_JOURNAL 0x000900F4u

typedef struct MIMEFS_USN_JOURNAL_DATA {
    ULONG64 UsnJournalID;
    LONG64 FirstUsn, NextUsn, LowestValidUsn, MaxUsn;
    ULONG64 MaximumSize, AllocationDelta;
    USHORT MinSupportedMajorVersion, MaxSupportedMajorVersion;
    ULONG Flags;
    ULONG64 RangeTrackChunkSize;
    LONG64 RangeTrackFileSizeThreshold;
} MIMEFS_USN_JOURNAL_DATA;

#define USN_JOURNAL_DATA_V0_SIZE 56
#define USN_JOURNAL_DATA_V1_SIZE 64

static NTSTATUS query_usn_journal(PIRP irp, MIMEFS_VOLUME *vol, ULONG length)
{
    if (vol->HostVolume != MIME_FS_VOLUME_SYSTEM)
        return complete(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    if (length < USN_JOURNAL_DATA_V0_SIZE)
        return complete(irp, STATUS_BUFFER_TOO_SMALL, 0);
    MIMEFS_USN_JOURNAL_DATA d = {};
    ULONG64 writes = 0;
    for (ULONG i = 0; i < MIMEFS_MAX_CPUS; i++)
        writes += vol->Counters[i].Writes;
    d.UsnJournalID = 0x01D7000000000000ull | vol->Serial;
    d.FirstUsn = 0;
    d.NextUsn = 0x10000000ll + (LONG64)writes * 0x60;
    d.LowestValidUsn = 0;
    d.MaxUsn = 0x7FFFFFFFFFFF0000ll;
    d.MaximumSize = 0x2000000;
    d.AllocationDelta = 0x800000;
    d.MinSupportedMajorVersion = 2;
    d.MaxSupportedMajorVersion = 4;
    ULONG size = length >= sizeof(d) ? sizeof(d) : length >= USN_JOURNAL_DATA_V1_SIZE ? USN_JOURNAL_DATA_V1_SIZE
                                                                                       : USN_JOURNAL_DATA_V0_SIZE;
    memcpy(irp->AssociatedIrp.SystemBuffer, &d, size);
    return complete(irp, STATUS_SUCCESS, size);
}

#define FSCTL_SET_SPARSE_ 0x000900C4

typedef struct FILE_ALLOCATED_RANGE_BUFFER {
    LARGE_INTEGER FileOffset;
    LARGE_INTEGER Length;
} FILE_ALLOCATED_RANGE_BUFFER;
#define FSCTL_SET_ZERO_DATA_ 0x000980C8
#define FSCTL_QUERY_ALLOCATED_RANGES_ 0x000940CF

static ULONG64 sparse_call(MIMEFS_FCB *fcb, ULONG64 op, ULONG64 start, ULONG64 end, PVOID out, ULONG64 capacity,
                           ULONG64 *count)
{
    return HalHypercallUnlocked(MIME_HC_FS_SPARSE, fcb->HostHandle, op, start, end, out ? HalPhysicalOf(out) : 0,
                                capacity, count);
}

/* the attributes of the file as the host keeps them now. */
static NTSTATUS current_attributes(MIMEFS_FCB *fcb, ULONG *attributes)
{
    MimeFsInfo *info = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*info), KI_TAG('M', 'f', 'S', 'p'));
    if (!info)
        return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS status = query(fcb, info);
    if (NT_SUCCESS(status))
        *attributes = info->attributes;
    ExFreePool(info);
    return status;
}

/* The host stores the sparse bit alongside its other file attributes. */
static NTSTATUS set_sparse(PIRP irp, PFILE_OBJECT file, MIMEFS_FCB *fcb, ULONG in_length)
{
    if (KeGetPreviousMode() == UserMode && !(fcb->Access & (FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES)))
        return STATUS_ACCESS_DENIED;
    if (fcb->Directory)
        return STATUS_INVALID_PARAMETER;
    if (fcb->Rom || fcb->StatOnly || !fcb->HostHandle)
        return STATUS_ACCESS_DENIED;
    BOOLEAN sparse = !in_length || *(const BOOLEAN *)irp->AssociatedIrp.SystemBuffer != FALSE;
    NTSTATUS status = FsWbSync(&fcb->Wb);
    if (!NT_SUCCESS(status))
        return status;
    status = host_status(sparse_call(fcb, sparse ? MIME_FS_SPARSE_MARK : MIME_FS_SPARSE_CLEAR, 0, 0,
                                     nullptr, 0, nullptr), FALSE);
    if (NT_SUCCESS(status))
        FsNotifyReport(fcb->Volume, &file->FileName, FILE_ACTION_MODIFIED, FILE_NOTIFY_CHANGE_ATTRIBUTES);
    return status;
}

/* FSCTL_SET_ZERO_DATA: zeroes up to the end of the file and no further; a sparse file gives back its whole pieces. */
static NTSTATUS set_zero_data(PIRP irp, PFILE_OBJECT file, MIMEFS_FCB *fcb, ULONG in_length)
{
    if (in_length < sizeof(LARGE_INTEGER) * 2)
        return STATUS_INVALID_PARAMETER;
    const LARGE_INTEGER *z = irp->AssociatedIrp.SystemBuffer;
    if (z[0].QuadPart < 0 || z[1].QuadPart < z[0].QuadPart)
        return STATUS_INVALID_PARAMETER;
    if (fcb->Directory || fcb->Link)
        return STATUS_INVALID_PARAMETER;
    if (fcb->Rom || fcb->StatOnly || !fcb->HostHandle)
        return STATUS_ACCESS_DENIED;
    ULONG attributes;
    NTSTATUS status = current_attributes(fcb, &attributes);
    if (!NT_SUCCESS(status))
        return status;
    ULONG64 op = attributes & FILE_ATTRIBUTE_SPARSE_FILE ? MIME_FS_SPARSE_PUNCH : MIME_FS_SPARSE_ZERO;
    status = MmZeroMappedFile(&fcb->Wb, op, (ULONG64)z[0].QuadPart, (ULONG64)z[1].QuadPart);
    if (NT_SUCCESS(status))
        FsNotifyReport(fcb->Volume, &file->FileName, FILE_ACTION_MODIFIED, FILE_NOTIFY_CHANGE_LAST_WRITE);
    return status;
}

/*
 * the ranges of a sparse file that hold data, in the pieces of 64 KiB ntfs allocates and cut at the end of the file; a
 * file that is not sparse is one range. the answer is within the asked range, and an output too small for all of them
 * is a partial one.
 */
static NTSTATUS sparse_ranges(MIMEFS_FCB *fcb, ULONG64 start, ULONG64 end, ULONG64 size, BOOLEAN sparse,
                              FILE_ALLOCATED_RANGE_BUFFER *out, ULONG room, ULONG *written)
{
    *written = 0;
    if (end > size)
        end = size;
    if (start >= end)
        return STATUS_SUCCESS;
    if (!sparse) {
        out[0].FileOffset.QuadPart = (LONGLONG)start;
        out[0].Length.QuadPart = (LONGLONG)(end - start);
        *written = 1;
        return STATUS_SUCCESS;
    }
    enum { BATCH = MIME_FS_SPARSE_BATCH };
    MimeFsRange *host = ExAllocatePool2(POOL_FLAG_NON_PAGED, BATCH * sizeof(MimeFsRange), KI_TAG('M', 'f', 'S', 'r'));
    if (!host)
        return STATUS_INSUFFICIENT_RESOURCES;
    ULONG64 unit = MIME_FS_SPARSE_UNIT, at = start & ~(unit - 1);
    ULONG n = 0;
    NTSTATUS status = STATUS_SUCCESS;
    LONGLONG open_start = -1, open_end = -1;
    while (at < end && NT_SUCCESS(status)) {
        ULONG64 count = 0;
        status = host_status(sparse_call(fcb, MIME_FS_SPARSE_RANGES, at, end, host, BATCH, &count), FALSE);
        if (!NT_SUCCESS(status) || !count)
            break;
        ULONG64 got = count < BATCH ? count : BATCH;
        for (ULONG64 i = 0; i < got; i++) {
            ULONG64 a = host[i].offset & ~(unit - 1), b = (host[i].offset + host[i].length + unit - 1) & ~(unit - 1);
            if (b > size)
                b = size;
            if (open_end >= 0 && (LONGLONG)a <= open_end) {
                if ((LONGLONG)b > open_end)
                    open_end = (LONGLONG)b;
                continue;
            }
            if (open_end >= 0) {
                ULONG64 s = (ULONG64)open_start < start ? start : (ULONG64)open_start;
                ULONG64 e = (ULONG64)open_end > end ? end : (ULONG64)open_end;
                if (s < e) {
                    if (n == room) {
                        status = STATUS_BUFFER_OVERFLOW;
                        break;
                    }
                    out[n].FileOffset.QuadPart = (LONGLONG)s;
                    out[n++].Length.QuadPart = (LONGLONG)(e - s);
                }
            }
            open_start = (LONGLONG)a;
            open_end = (LONGLONG)b;
        }
        ULONG64 next = host[got - 1].offset + host[got - 1].length;
        if (next <= at) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        at = next;
        if (count <= BATCH)
            break;
    }
    if (NT_SUCCESS(status) && open_end >= 0) {
        ULONG64 s = (ULONG64)open_start < start ? start : (ULONG64)open_start;
        ULONG64 e = (ULONG64)open_end > end ? end : (ULONG64)open_end;
        if (s < e) {
            if (n == room)
                status = STATUS_BUFFER_OVERFLOW;
            else {
                out[n].FileOffset.QuadPart = (LONGLONG)s;
                out[n++].Length.QuadPart = (LONGLONG)(e - s);
            }
        }
    }
    ExFreePool(host);
    *written = n;
    return status;
}

static NTSTATUS query_allocated_ranges(PIRP irp, MIMEFS_FCB *fcb, ULONG in_length, ULONG length)
{
    if (in_length < sizeof(FILE_ALLOCATED_RANGE_BUFFER))
        return complete(irp, STATUS_INVALID_PARAMETER, 0);
    FILE_ALLOCATED_RANGE_BUFFER *buffer = irp->AssociatedIrp.SystemBuffer;
    LONGLONG offset = buffer->FileOffset.QuadPart, span = buffer->Length.QuadPart;
    if (offset < 0 || span < 0 || (ULONG64)span > 0x7fffffffffffffffull - (ULONG64)offset)
        return complete(irp, STATUS_INVALID_PARAMETER, 0);
    if (length < sizeof(FILE_ALLOCATED_RANGE_BUFFER))
        return complete(irp, STATUS_BUFFER_TOO_SMALL, 0);
    if (fcb->Directory)
        return complete(irp, STATUS_INVALID_PARAMETER, 0);
    MimeFsInfo *info = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*info), KI_TAG('M', 'f', 'S', 'q'));
    if (!info)
        return complete(irp, STATUS_INSUFFICIENT_RESOURCES, 0);
    NTSTATUS status = query(fcb, info);
    if (!NT_SUCCESS(status)) {
        ExFreePool(info);
        return complete(irp, status, 0);
    }
    ULONG64 size = info->size;
    BOOLEAN sparse = (info->attributes & FILE_ATTRIBUTE_SPARSE_FILE) != 0 && !fcb->Rom;
    ExFreePool(info);
    if (sparse && fcb->HostHandle) {
        status = FsWbSync(&fcb->Wb);
        if (!NT_SUCCESS(status))
            return complete(irp, status, 0);
    }
    ULONG room = length / sizeof(FILE_ALLOCATED_RANGE_BUFFER), n = 0;
    status = sparse_ranges(fcb, (ULONG64)offset, (ULONG64)offset + (ULONG64)span, size, sparse, buffer, room, &n);
    return complete(irp, status, n * sizeof(*buffer));
}

static NTSTATUS NTAPI mimefs_fs_control(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    MIMEFS_VOLUME *vol = device->DeviceExtension;
    ULONG length = stack->Parameters.DeviceIoControl.OutputBufferLength;
    ULONG code = stack->Parameters.DeviceIoControl.IoControlCode;
    if (code == FSCTL_SET_SPARSE_ || code == FSCTL_SET_ZERO_DATA_ || code == FSCTL_QUERY_ALLOCATED_RANGES_) {
        PFILE_OBJECT file = stack->FileObject;
        MIMEFS_FCB *fcb = file->FsContext;
        if (!fcb)
            return complete(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
        ULONG input = stack->Parameters.DeviceIoControl.InputBufferLength;
        if (code == FSCTL_QUERY_ALLOCATED_RANGES_)
            return query_allocated_ranges(irp, fcb, input, length);
        if (code == FSCTL_SET_SPARSE_)
            return complete(irp, set_sparse(irp, file, fcb, input), 0);
        return complete(irp, set_zero_data(irp, file, fcb, input), 0);
    }
    if (code == FSCTL_SET_REPARSE_POINT || code == FSCTL_GET_REPARSE_POINT || code == FSCTL_DELETE_REPARSE_POINT) {
        PFILE_OBJECT file = stack->FileObject;
        MIMEFS_FCB *fcb = file->FsContext;
        if (!fcb)
            return complete(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
        if (fcb->Rom || fcb->StatOnly)
            return complete(irp, code == FSCTL_GET_REPARSE_POINT ? STATUS_NOT_A_REPARSE_POINT : STATUS_ACCESS_DENIED, 0);
        ULONG in_length = stack->Parameters.DeviceIoControl.InputBufferLength, written = 0;
        NTSTATUS status;
        if (code == FSCTL_SET_REPARSE_POINT)
            status = reparse_set(irp, file, fcb, irp->AssociatedIrp.SystemBuffer, in_length);
        else if (code == FSCTL_DELETE_REPARSE_POINT)
            status = reparse_delete(file, fcb, irp->AssociatedIrp.SystemBuffer, in_length);
        else
            status = reparse_get(irp, fcb, length, &written);
        return complete(irp, status, written);
    }
    switch (code) {
    case FSCTL_FILESYSTEM_GET_STATISTICS:
        return fs_statistics(irp, vol, length, FALSE);
    case FSCTL_FILESYSTEM_GET_STATISTICS_EX:
        return fs_statistics(irp, vol, length, TRUE);
    case FSCTL_QUERY_USN_JOURNAL:
        return query_usn_journal(irp, vol, length);
    default:
        return complete(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    }
}

static NTSTATUS flush_file_cache(MIMEFS_FCB *fcb, ULONG64 offset, ULONG64 length, PULONG_PTR written)
{
    if (!length || fcb->Directory || fcb->Link || fcb->StatOnly)
        return STATUS_SUCCESS;
    if (__atomic_load_n(&MmWriteBackSections, __ATOMIC_ACQUIRE)) {
        NTSTATUS status = MmFlushMappedFile(fcb->Volume, fcb->FileId, offset, length, written);
        if (!NT_SUCCESS(status))
            return status;
    }
    return FsWbFlushRange(fcb->Volume, fcb->FileId, offset, length, written);
}

void NTAPI CcFlushCache(PSECTION_OBJECT_POINTERS pointers, PLARGE_INTEGER offset, ULONG length, PIO_STATUS_BLOCK iosb)
{
    IO_STATUS_BLOCK io = {};
    if (offset && (offset->QuadPart < 0 ||
                   (length && length - 1 > 0x7fffffffffffffffULL - (ULONG64)offset->QuadPart))) {
        io.Status = STATUS_INVALID_PARAMETER;
    } else if (pointers && pointers->SharedCacheMap == &g_native_cache_map) {
        MIMEFS_FCB *fcb = CONTAINING_RECORD(pointers, MIMEFS_FCB, SectionPointers);
        io.Status = flush_file_cache(fcb, offset ? (ULONG64)offset->QuadPart : 0, offset ? length : ~0ull, &io.Information);
    } else if (pointers && pointers->SharedCacheMap) {
        io.Status = STATUS_NOT_SUPPORTED;
    }
    if (iosb)
        *iosb = io;
}

static NTSTATUS NTAPI mimefs_flush(PDEVICE_OBJECT device, PIRP irp)
{
    PFILE_OBJECT file = IoGetCurrentIrpStackLocation(irp)->FileObject;
    MIMEFS_FCB *fcb = file->FsContext;
    if (!fcb) {
        /* the volume itself: what every handle on it still buffers, then the host file system under it. */
        MIMEFS_VOLUME *vol = device->DeviceExtension;
        NTSTATUS kept = STATUS_SUCCESS;
        if (__atomic_load_n(&MmWriteBackSections, __ATOMIC_ACQUIRE))
            kept = MmFlushMappedVolume(vol->HostVolume);
        if (NT_SUCCESS(kept))
            kept = FsWbFlushVolume(vol->HostVolume);
        if (!NT_SUCCESS(kept))
            return complete(irp, kept, 0);
        return complete(irp, host_status(HalHypercallUnlocked(MIME_HC_FS_SYNC, vol->HostVolume, 0, 0, 0, 0, 0, nullptr),
                                         FALSE), 0);
    }
    if (fcb->Rom)
        return complete(irp, STATUS_SUCCESS, 0);
    NTSTATUS kept = flush_file_cache(fcb, 0, ~0ull, nullptr);
    if (!NT_SUCCESS(kept))
        return complete(irp, kept, 0);
    /* the host writes the file out, which takes milliseconds, so the kernel lock is not held meanwhile. */
    ULONG64 hs = HalHypercallUnlocked(MIME_HC_FS_FLUSH, fcb->HostHandle, 0, 0, 0, 0, 0, nullptr);
    NTSTATUS error = __atomic_load_n(&fcb->JournalSyncError, __ATOMIC_ACQUIRE);
    return complete(irp, NT_SUCCESS(error) ? host_status(hs, FALSE) : error, 0);
}

static NTSTATUS create_volume(PDRIVER_OBJECT driver, PCWSTR name, ULONG host_volume, PCSTR label, ULONG serial)
{
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, name);
    PDEVICE_OBJECT device;
    NTSTATUS status = IoCreateDevice(driver, sizeof(MIMEFS_VOLUME), &n, FILE_DEVICE_DISK_FILE_SYSTEM, 0, FALSE, &device);
    if (!NT_SUCCESS(status))
        return status;
    MIMEFS_VOLUME *vol = device->DeviceExtension;
    vol->HostVolume = host_volume;
    volume_numbers(vol);
    vol->Serial = serial;
    for (ULONG i = 0; label[i] && i + 1 < RTL_NUMBER_OF(vol->Label); i++)
        vol->Label[i] = (UCHAR)label[i];
    device->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

ULONG MimeFsVolumeDeviceName(ULONG host_volume, PWCHAR out, ULONG capacity)
{
    ULONG number = host_volume == MIME_FS_VOLUME_SYSTEM ? 1 : host_volume == MIME_FS_VOLUME_HOST ? 2
                                                                                                  : host_volume - MIME_FS_VOLUME_DRIVE;
    WCHAR name[40];
    int n = _snwprintf(name, RTL_NUMBER_OF(name), L"\\Device\\HarddiskVolume%u", number);
    if (n <= 0 || (ULONG)n >= capacity)
        return 0;
    memcpy(out, name, (ULONG)n * sizeof(WCHAR));
    out[n] = 0;
    return (ULONG)n;
}

/*
 * the volume of a host drive, made when its letter first comes. it is never deleted, since handles may still be open
 * on it: an unplugged drive is gone and answers no open until the host has it again.
 */
NTSTATUS MimeFsDriveVolume(const MimeFsDrive *drive, BOOLEAN gone, PDEVICE_OBJECT *out)
{
    WCHAR name[40];
    if (!MimeFsVolumeDeviceName(drive->volume, name, RTL_NUMBER_OF(name)))
        return STATUS_INVALID_PARAMETER;
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, name);
    PDEVICE_OBJECT device = *out;
    if (!device) {
        BOOLEAN cd = (drive->flags & MIME_FS_DRIVE_CDROM) != 0;
        ULONG characteristics = (drive->flags & (MIME_FS_DRIVE_REMOVABLE | MIME_FS_DRIVE_CDROM) ? FILE_REMOVABLE_MEDIA : 0) |
                                (cd ? FILE_READ_ONLY_DEVICE : 0);
        NTSTATUS status = IoCreateDevice(g_driver, sizeof(MIMEFS_VOLUME), &n,
                                         cd ? FILE_DEVICE_CD_ROM : FILE_DEVICE_DISK_FILE_SYSTEM, characteristics, FALSE,
                                         &device);
        if (!NT_SUCCESS(status))
            return status;
        device->Flags &= ~DO_DEVICE_INITIALIZING;
        *out = device;
    }
    MIMEFS_VOLUME *vol = device->DeviceExtension;
    vol->HostVolume = drive->volume;
    volume_numbers(vol);
    vol->Serial = drive->serial;
    vol->DriveFlags = drive->flags;
    char label[sizeof(drive->label) + 1] = {};
    memcpy(label, drive->label, sizeof(drive->label));
    ULONG written = 0;
    WCHAR wide[RTL_NUMBER_OF(vol->Label)] = {};
    if (NT_SUCCESS(RtlUTF8ToUnicodeN(wide, sizeof(wide) - sizeof(WCHAR), &written, label, (ULONG)strlen(label))))
        memcpy(vol->Label, wide, sizeof(wide));
    __atomic_store_n(&vol->Gone, gone, __ATOMIC_RELEASE);
    return STATUS_SUCCESS;
}

/* the disk the volume sits on, \\.\PhysicalDrive0: its ioctls and first sectors are the volume's drive. */
static NTSTATUS create_disk(PDRIVER_OBJECT driver, ULONG serial)
{
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, L"\\Device\\Harddisk0");
    PDEVICE_OBJECT device;
    NTSTATUS status = IoCreateDevice(driver, sizeof(MIMEFS_VOLUME), &n, FILE_DEVICE_DISK, 0, FALSE, &device);
    if (!NT_SUCCESS(status))
        return status;
    MIMEFS_VOLUME *vol = device->DeviceExtension;
    vol->HostVolume = MIME_FS_VOLUME_SYSTEM;
    vol->Serial = serial;
    vol->Raw = TRUE;
    volume_numbers(vol);
    device->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static PDRIVER_DISPATCH g_with_host[IRP_MJ_MAXIMUM_FUNCTION + 1];

/* the requests that need the host's handle of the file give a deferred open one first. */
static NTSTATUS NTAPI mimefs_with_host(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    MIMEFS_FCB *fcb = stack->FileObject ? stack->FileObject->FsContext : nullptr;
    if (fcb && !fcb->Rom && fcb->Deferred) {
        NTSTATUS status = ensure_host(fcb, stack->FileObject);
        if (!NT_SUCCESS(status))
            return complete(irp, status, 0);
    }
    return g_with_host[stack->MajorFunction](device, irp);
}

NTSTATUS MimeFsDriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    g_driver = driver;
    index_rom_dirs();
    ExInitializeFastMutex(&g_share_lock);
    ExInitializeFastMutex(&g_rename_lock);
    FsCacheInitialize();
    FsAttrInitialize();
    FsWbInitialize();
    FsNotifyInitialize();
    FsLocksInitialize();
    driver->MajorFunction[IRP_MJ_CREATE] = mimefs_create;
    driver->MajorFunction[IRP_MJ_CLEANUP] = mimefs_cleanup;
    driver->MajorFunction[IRP_MJ_CLOSE] = mimefs_close;
    driver->MajorFunction[IRP_MJ_READ] = mimefs_read_write;
    driver->MajorFunction[IRP_MJ_WRITE] = mimefs_read_write;
    driver->MajorFunction[IRP_MJ_QUERY_INFORMATION] = mimefs_query_info;
    driver->MajorFunction[IRP_MJ_SET_INFORMATION] = mimefs_set_info;
    driver->MajorFunction[IRP_MJ_DIRECTORY_CONTROL] = mimefs_directory;
    driver->MajorFunction[IRP_MJ_QUERY_VOLUME_INFORMATION] = mimefs_query_volume;
    driver->MajorFunction[IRP_MJ_SET_VOLUME_INFORMATION] = mimefs_set_volume;
    driver->MajorFunction[IRP_MJ_DEVICE_CONTROL] = mimefs_device_control;
    driver->MajorFunction[IRP_MJ_FILE_SYSTEM_CONTROL] = mimefs_fs_control;
    driver->MajorFunction[IRP_MJ_FLUSH_BUFFERS] = mimefs_flush;
    driver->MajorFunction[IRP_MJ_QUERY_SECURITY] = mimefs_query_security;
    driver->MajorFunction[IRP_MJ_SET_SECURITY] = mimefs_set_security;
    static const UCHAR needing[] = {IRP_MJ_READ, IRP_MJ_WRITE, IRP_MJ_SET_INFORMATION, IRP_MJ_DIRECTORY_CONTROL,
                                    IRP_MJ_SET_VOLUME_INFORMATION, IRP_MJ_DEVICE_CONTROL, IRP_MJ_FILE_SYSTEM_CONTROL,
                                    IRP_MJ_FLUSH_BUFFERS, IRP_MJ_QUERY_SECURITY, IRP_MJ_SET_SECURITY};
    for (ULONG i = 0; i < RTL_NUMBER_OF(needing); i++) {
        g_with_host[needing[i]] = driver->MajorFunction[needing[i]];
        driver->MajorFunction[needing[i]] = mimefs_with_host;
    }
    /* C: has no label, like a fresh install; Z: shows the name of the host volume. */
    ULONG serial = HalBootInfo->volume_serial;
    NTSTATUS status = create_volume(driver, L"\\Device\\HarddiskVolume1", MIME_FS_VOLUME_SYSTEM, "", serial);
    if (NT_SUCCESS(status))
        status = create_volume(driver, L"\\Device\\HarddiskVolume2", MIME_FS_VOLUME_HOST, HalBootInfo->host_volume_label,
                               serial * 2654435761u | 1);
    if (NT_SUCCESS(status))
        status = create_disk(driver, serial);
    return status;
}
