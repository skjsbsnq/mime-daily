/* backup and restore: the database files of an instance copied out and back, the external backup calls that read them
   in pieces, and the information about the instance that a backup program asks for. */
#include "ese.h"
#include "api.h"

#define LOCK() EnterCriticalSection(&g_ese_lock)
#define UNLOCK() LeaveCriticalSection(&g_ese_lock)

typedef struct BFILE {
    struct BFILE *next;
    HANDLE file;
    INSTANCE *inst;
    ULONG64 id;
} BFILE;

static BFILE *g_files;
static ULONG64 g_next_file_id = 1;

static INSTANCE *backup_instance(JET_INSTANCE handle, JET_ERR *err)
{
    INSTANCE *inst = handle && handle != JET_instanceNil ? ese_instance(handle) : nullptr;
    if (!inst) {
        for (INSTANCE *i = g_instances; i; i = i->next)
            if (i->legacy)
                inst = i;
    }
    if (!inst) {
        *err = handle && handle != JET_instanceNil ? JET_errInvalidInstance : JET_errNotInitialized;
        return nullptr;
    }
    if (!inst->initialized) {
        *err = JET_errNotInitialized;
        return nullptr;
    }
    *err = JET_errSuccess;
    return inst;
}

static const WCHAR *file_name(const WCHAR *path)
{
    if (path[0] && path[1] == L':')
        path += 2;
    const WCHAR *name = path;
    for (; *path; path++)
        if (*path == L'\\' || *path == L'/')
            name = path + 1;
    return name;
}

/* The flat backup still contains the database files under their own names.
 * The sidecar is little-endian, fixed-width UTF-16 on both guest ABIs. */
#define BACKUP_INDEX L"mime-backup.v1"
#define MAX_BACKUP_FILES 65535
typedef struct {
    WCHAR path[MAX_PATH];
    ULONG crc;
} BACKUP_ENTRY;

typedef struct {
    BYTE magic[8];
    ULONG count, crc;
    BACKUP_ENTRY entries[];
} BACKUP_INDEX_DATA;

typedef struct {
    WCHAR target[MAX_PATH];
    ESE_FILE staged, previous;
    BOOL replace;
} TRANSFER;

static ULONG index_size(ULONG count)
{
    return sizeof(BACKUP_INDEX_DATA) + count * sizeof(BACKUP_ENTRY);
}

static BOOL join_path(WCHAR *out, LPCWSTR dir, LPCWSTR name)
{
    ULONG n = lstrlenW(dir);
    if (!n || n >= MAX_PATH)
        return FALSE;
    BOOL slash = dir[n - 1] != L'\\' && dir[n - 1] != L'/';
    if (n + slash + lstrlenW(name) >= MAX_PATH)
        return FALSE;
    lstrcpyW(out, dir);
    if (slash)
        out[n++] = L'\\';
    lstrcpyW(out + n, name);
    return TRUE;
}

static BOOL absolute_path(LPCWSTR path)
{
    /* Do not resolve drive-relative paths, device names, alternate streams or
     * traversal from a backup against the restoring process's environment. */
    if (!((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) ||
        path[1] != L':' || path[2] != L'\\' || !*file_name(path))
        return FALSE;
    for (LPCWSTR p = path + 3; *p; p++)
        if (*p < 32 || *p == L':' || *p == L'/' || *p == L'?' || *p == L'*' ||
            ((*p == L'.' || *p == L' ') && (!p[1] || p[1] == L'\\')))
            return FALSE;
    WCHAR full[MAX_PATH];
    DWORD n = GetFullPathNameW(path, MAX_PATH, full, nullptr);
    return n && n < MAX_PATH && !lstrcmpiW(path, full);
}

static JET_ERR validate_database(LPCWSTR path)
{
    DB *db = ese_alloc(sizeof(*db));
    if (!db)
        return JET_errOutOfMemory;
    JET_ERR err = ese_load_db(db, path);
    ese_free_db(db);
    return err;
}

/* Publish only after the whole set and all rollback copies have been flushed.
 * A failed rollback must leave its recovery copy on disk. */
static JET_ERR finish_transfer(TRANSFER *files, ULONG count, JET_ERR err)
{
    ULONG done = 0;
    while (!err && done < count) {
        TRANSFER *f = &files[done];
        err = ese_publish(&f->staged, f->target, f->replace);
        if (!err)
            done++;
    }
    for (ULONG i = count; i; i--) {
        TRANSFER *f = &files[i - 1];
        if (i > done) {
            BOOL removed = ese_discard(&f->staged);
            if (!ese_discard(&f->previous) || !removed)
                err = JET_errRollbackError;
        } else if (err) {
            if (!ese_undo_file(&f->staged, &f->previous))
                err = JET_errRollbackError;
        } else {
            ese_discard(&f->previous);
        }
    }
    ese_free(files);
    return err;
}

/* Old backups have no inventory. Only an explicit destination is meaningful.
 * Recognize non-.edb candidates by header magic, then parse the entire copy.
 * A damaged .edb must not silently disappear from a mixed backup. */
static JET_ERR scan_directory(LPCWSTR dir, BACKUP_INDEX_DATA **legacy)
{
    WCHAR path[MAX_PATH];
    if (!join_path(path, dir, L"*"))
        return JET_errInvalidPath;
    WIN32_FIND_DATAW find;
    HANDLE listing = FindFirstFileW(path, &find);
    if (listing == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? JET_errSuccess : JET_errFileAccessDenied;
    JET_ERR err = JET_errSuccess;
    ULONG capacity = 0;
    do {
        if (find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;
        if (!legacy) {
            err = JET_errBackupDirectoryNotEmpty;
            break;
        }
        if (!join_path(path, dir, find.cFileName)) {
            err = JET_errInvalidPath;
            break;
        }
        LPCWSTR ext = wcsrchr(find.cFileName, L'.');
        if (!ext || lstrcmpiW(ext, L".edb")) {
            HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                err = JET_errFileAccessDenied;
                break;
            }
            DWORD head[2], got;
            BOOL ok = ReadFile(h, head, sizeof(head), &got, nullptr);
            if (!CloseHandle(h) || !ok) {
                err = JET_errDiskIO;
                break;
            }
            if (got != sizeof(head) || head[1] != 0x89abcdef)
                continue;
        }
        if (!capacity || (*legacy)->count == capacity) {
            if (capacity == MAX_BACKUP_FILES) {
                err = JET_errInvalidBackup;
                break;
            }
            capacity = capacity ? capacity * 2 + 1 : 1;
            BACKUP_INDEX_DATA *next = ese_realloc(*legacy, index_size(capacity));
            if (!next) {
                err = JET_errOutOfMemory;
                break;
            }
            *legacy = next;
        }
        lstrcpyW((*legacy)->entries[(*legacy)->count++].path, find.cFileName);
    } while (FindNextFileW(listing, &find));
    if (!err && GetLastError() != ERROR_NO_MORE_FILES)
        err = JET_errDiskIO;
    FindClose(listing);
    return err;
}

static JET_ERR backup_instance_files(INSTANCE *inst, LPCWSTR dir, JET_GRBIT grbit)
{
    if (!dir || !*dir)
        return JET_errBackupDirectoryNotEmpty;
    if (grbit & ~(0x1 | 0x2 | 0x4 | 0x10 | 0x20 | 0x40))
        return JET_errInvalidGrbit;
    WCHAR full_dir[MAX_PATH], index_path[MAX_PATH];
    DWORD n = GetFullPathNameW(dir, MAX_PATH, full_dir, nullptr);
    if (!n || n >= MAX_PATH)
        return JET_errInvalidPath;
    dir = full_dir;
    DWORD attributes = GetFileAttributesW(dir);
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
        !join_path(index_path, dir, BACKUP_INDEX))
        return JET_errInvalidPath;
    JET_ERR err = scan_directory(dir, nullptr);
    if (err)
        return err;
    ULONG count = 0;
    for (DB *db = inst->dbs; db; db = db->next) {
        LPCWSTR name = file_name(db->path);
        if (!absolute_path(db->path) || ++count > MAX_BACKUP_FILES)
            return JET_errInvalidPath;
        if (!lstrcmpiW(name, BACKUP_INDEX))
            return JET_errBackupDirectoryNotEmpty;
        for (DB *other = db->next; other; other = other->next)
            if (!lstrcmpiW(name, file_name(other->path)))
                return JET_errBackupDirectoryNotEmpty;
    }
    if (!count)
        return JET_errNoBackup;
    BACKUP_INDEX_DATA *index = ese_alloc(index_size(count));
    TRANSFER *files = ese_alloc((count + 1) * sizeof(*files));
    if (!index || !files) {
        ese_free(index);
        ese_free(files);
        return JET_errOutOfMemory;
    }
    /* Before staging database files, prevent a concurrent restore from
     * interpreting an incomplete backup as a legacy directory. */
    ESE_FILE pending = {};
    const char incomplete[] = "MIME backup incomplete";
    err = ese_stage_data(&pending, index_path, incomplete, sizeof(incomplete));
    if (!err)
        err = ese_publish(&pending, index_path, FALSE);

    memcpy(index->magic, "MIMEBAK1", 8);
    index->count = count;
    ULONG i = 0;
    for (DB *db = inst->dbs; db && !err; db = db->next, i++) {
        BACKUP_ENTRY *entry = &index->entries[i];
        TRANSFER *f = &files[i];
        lstrcpyW(entry->path, db->path);
        if (!join_path(f->target, dir, file_name(db->path))) {
            err = JET_errInvalidPath;
            break;
        }
        err = ese_save_db(db, FALSE);
        if (!err)
            err = ese_stage_copy(&f->staged, f->target, db->path, FALSE, &entry->crc);
        if (!err)
            err = validate_database(f->staged.path);
    }
    /* Replacing the incomplete marker is the final publication step. */
    if (!err) {
        TRANSFER *manifest = &files[count];
        lstrcpyW(manifest->target, index_path);
        manifest->replace = TRUE;
        index->crc = RtlComputeCrc32(0, (BYTE *)index->entries, count * sizeof(BACKUP_ENTRY));
        err = ese_stage_data(&manifest->staged, index_path, index, index_size(count));
    }
    ese_free(index);
    err = finish_transfer(files, count + 1, err);
    if (err && err != JET_errRollbackError && !ese_discard(&pending))
        return JET_errRollbackError;
    return err;
}

static JET_ERR backup_instance_impl(JET_INSTANCE handle, LPCWSTR dir, JET_GRBIT grbit)
{
    JET_ERR err;
    LOCK();
    INSTANCE *inst = backup_instance(handle, &err);
    if (inst) {
        if (inst->backup_active)
            err = JET_errBackupInProgress;
        else if (inst->params.values[JET_paramCircularLog] && !(grbit & 0x4) && FALSE)
            err = JET_errInvalidBackupSequence;
        else
            err = backup_instance_files(inst, dir, grbit);
    }
    UNLOCK();
    return err;
}

JET_ERR WINAPI JetBackupInstanceW(JET_INSTANCE inst, LPCWSTR dir, JET_GRBIT grbit, void *status)
{
    return backup_instance_impl(inst, dir, grbit);
}

JET_ERR WINAPI JetBackupInstanceA(JET_INSTANCE inst, LPCSTR dir, JET_GRBIT grbit, void *status)
{
    WCHAR w[MAX_PATH];
    if (dir && !MultiByteToWideChar(CP_ACP, 0, dir, -1, w, MAX_PATH))
        return JET_errInvalidPath;
    return backup_instance_impl(inst, dir ? w : nullptr, grbit);
}

JET_ERR WINAPI JetBackupInstance(JET_INSTANCE inst, LPCSTR dir, JET_GRBIT grbit, void *status)
{
    return JetBackupInstanceA(inst, dir, grbit, status);
}

JET_ERR WINAPI JetBackupW(LPCWSTR dir, JET_GRBIT grbit, void *status)
{
    return backup_instance_impl(0, dir, grbit);
}

JET_ERR WINAPI JetBackupA(LPCSTR dir, JET_GRBIT grbit, void *status)
{
    return JetBackupInstanceA(0, dir, grbit, status);
}

JET_ERR WINAPI JetBackup(LPCSTR dir, JET_GRBIT grbit, void *status)
{
    return JetBackupInstanceA(0, dir, grbit, status);
}

static JET_ERR read_index(LPCWSTR path, BACKUP_INDEX_DATA **out)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? JET_errFileNotFound : JET_errFileAccessDenied;
    JET_ERR err = JET_errSuccess;
    LARGE_INTEGER size;
    BACKUP_INDEX_DATA *index = nullptr;
    DWORD got;
    if (!GetFileSizeEx(h, &size))
        err = JET_errDiskIO;
    else if (size.QuadPart < index_size(1) || size.QuadPart > index_size(MAX_BACKUP_FILES))
        err = JET_errInvalidBackup;
    else if (!(index = ese_alloc(size.LowPart)))
        err = JET_errOutOfMemory;
    else if (!ReadFile(h, index, size.LowPart, &got, nullptr) || got != size.LowPart)
        err = JET_errDiskIO;
    else if (memcmp(index->magic, "MIMEBAK1", 8) || index->count > MAX_BACKUP_FILES ||
             got != index_size(index->count) ||
             index->crc != RtlComputeCrc32(0, (BYTE *)index->entries, index->count * sizeof(BACKUP_ENTRY)))
        err = JET_errInvalidBackup;
    if (!CloseHandle(h) && !err)
        err = JET_errFileClose;
    if (err)
        ese_free(index);
    else
        *out = index;
    return err;
}

static JET_ERR restore_files(LPCWSTR source, LPCWSTR dest)
{
    WCHAR from[MAX_PATH], dir[MAX_PATH], source_dir[MAX_PATH], index_path[MAX_PATH];
    DWORD length = GetFullPathNameW(source, MAX_PATH, source_dir, nullptr);
    if (!length || length >= MAX_PATH)
        return JET_errInvalidPath;
    source = source_dir;
    DWORD attr = GetFileAttributesW(source);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY))
        return JET_errFileNotFound;
    if (!join_path(index_path, source, BACKUP_INDEX))
        return JET_errInvalidPath;
    BOOL original = !dest || !*dest;
    BACKUP_INDEX_DATA *index = nullptr;
    JET_ERR err = read_index(index_path, &index);
    BOOL legacy = err == JET_errFileNotFound;
    if (legacy) {
        if (original)
            return JET_errInvalidBackup;
        err = scan_directory(source, &index);
        /* A writer may have published the marker during enumeration. */
        if (!err && (GetFileAttributesW(index_path) != INVALID_FILE_ATTRIBUTES ||
                     GetLastError() != ERROR_FILE_NOT_FOUND))
            err = JET_errInvalidBackup;
    }
    if (err || !index) {
        ese_free(index);
        return err ? err : JET_errFileNotFound;
    }
    BOOL created = FALSE;
    if (!original) {
        DWORD n = GetFullPathNameW(dest, MAX_PATH, dir, nullptr);
        if (!n || n >= MAX_PATH) {
            ese_free(index);
            return JET_errInvalidPath;
        }
        attr = GetFileAttributesW(dir);
        if (attr == INVALID_FILE_ATTRIBUTES)
            created = CreateDirectoryW(dir, nullptr);
        if (!created && (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY))) {
            ese_free(index);
            return JET_errFileAccessDenied;
        }
    }
    ULONG count = index->count;
    TRANSFER *files = ese_alloc(count * sizeof(*files));
    if (!files)
        err = JET_errOutOfMemory;
    for (ULONG i = 0; i < count && !err; i++) {
        TRANSFER *f = &files[i];
        BACKUP_ENTRY *entry = &index->entries[i];
        if (entry->path[MAX_PATH - 1] || (!legacy && !absolute_path(entry->path))) {
            err = JET_errInvalidBackup;
            break;
        }
        LPCWSTR name = file_name(entry->path);
        if (!*name || !lstrcmpiW(name, BACKUP_INDEX) || (legacy && name != entry->path)) {
            err = JET_errInvalidBackup;
            break;
        }
        for (ULONG j = 0; j < i; j++)
            if (!lstrcmpiW(name, file_name(index->entries[j].path)))
                err = JET_errInvalidBackup;
        if (err)
            break;
        if (!join_path(from, source, name) || (!original && !join_path(f->target, dir, name))) {
            err = JET_errInvalidPath;
            break;
        }
        if (original)
            lstrcpyW(f->target, entry->path);
        if (!lstrcmpiW(from, f->target)) {
            err = JET_errInvalidPath;
            break;
        }
        for (INSTANCE *inst = g_instances; inst; inst = inst->next)
            for (DB *db = inst->dbs; db; db = db->next)
                if (!lstrcmpiW(db->path, f->target))
                    err = JET_errDatabaseInUse;
        if (err)
            break;
        err = ese_recover_db(f->target);
        if (err)
            break;
        ULONG crc;
        err = ese_stage_copy(&f->staged, f->target, from, FALSE, &crc);
        if (!err && !legacy && crc != entry->crc)
            err = JET_errDatabaseCorrupted;
        if (!err)
            err = validate_database(f->staged.path);
        if (err)
            break;
        attr = GetFileAttributesW(f->target);
        if (attr == INVALID_FILE_ATTRIBUTES) {
            if (GetLastError() != ERROR_FILE_NOT_FOUND)
                err = JET_errFileAccessDenied;
        } else if (attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_REPARSE_POINT)) {
            err = JET_errFileAccessDenied;
        } else {
            /* A conflicting non-database is never a restore target. */
            err = ese_stage_copy(&f->previous, f->target, f->target, TRUE, nullptr);
            if (!err)
                err = validate_database(f->previous.path);
            f->replace = TRUE;
        }
    }
    ese_free(index);
    if (files)
        err = finish_transfer(files, count, err);
    if (created && err)
        RemoveDirectoryW(dir);
    return err;
}

static JET_ERR restore_impl(JET_INSTANCE handle, LPCWSTR source, LPCWSTR dest)
{
    JET_ERR err;
    LOCK();
    INSTANCE *inst = nullptr;
    if (handle) {
        inst = ese_instance(handle);
        if (!inst)
            err = JET_errInvalidInstance;
        else if (inst->initialized)
            err = JET_errAlreadyInitialized;
        else
            err = JET_errSuccess;
    } else {
        err = JET_errSuccess;
        for (INSTANCE *i = g_instances; i; i = i->next)
            if (i->initialized)
                err = JET_errAlreadyInitialized;
    }
    if (!err && (!source || !*source))
        err = JET_errInvalidParameter;
    if (!err)
        err = restore_files(source, dest);
    UNLOCK();
    return err;
}

JET_ERR WINAPI JetRestoreInstanceW(JET_INSTANCE inst, LPCWSTR source, LPCWSTR dest, void *status)
{
    return restore_impl(inst, source, dest);
}

JET_ERR WINAPI JetRestoreInstanceA(JET_INSTANCE inst, LPCSTR source, LPCSTR dest, void *status)
{
    WCHAR a[MAX_PATH], b[MAX_PATH];
    if ((source && !MultiByteToWideChar(CP_ACP, 0, source, -1, a, MAX_PATH)) ||
        (dest && !MultiByteToWideChar(CP_ACP, 0, dest, -1, b, MAX_PATH)))
        return JET_errInvalidPath;
    return restore_impl(inst, source ? a : nullptr, dest ? b : nullptr);
}

JET_ERR WINAPI JetRestoreInstance(JET_INSTANCE inst, LPCSTR source, LPCSTR dest, void *status)
{
    return JetRestoreInstanceA(inst, source, dest, status);
}

JET_ERR WINAPI JetRestoreW(LPCWSTR source, void *status)
{
    return restore_impl(0, source, nullptr);
}

JET_ERR WINAPI JetRestoreA(LPCSTR source, void *status)
{
    return JetRestoreInstanceA(0, source, nullptr, status);
}

JET_ERR WINAPI JetRestore(LPCSTR source, void *status)
{
    return JetRestoreInstanceA(0, source, nullptr, status);
}

JET_ERR WINAPI JetRestore2W(LPCWSTR source, LPCWSTR dest, void *status)
{
    return restore_impl(0, source, dest);
}

JET_ERR WINAPI JetRestore2A(LPCSTR source, LPCSTR dest, void *status)
{
    return JetRestoreInstanceA(0, source, dest, status);
}

JET_ERR WINAPI JetRestore2(LPCSTR source, LPCSTR dest, void *status)
{
    return JetRestoreInstanceA(0, source, dest, status);
}

/* ------------------------------------------------------------------ external backup */

JET_ERR WINAPI JetBeginExternalBackupInstance(JET_INSTANCE handle, JET_GRBIT grbit)
{
    JET_ERR err;
    LOCK();
    INSTANCE *inst = backup_instance(handle, &err);
    if (inst) {
        if (grbit & ~(0x1 | 0x2 | 0x4))
            err = JET_errInvalidGrbit;
        else if (inst->backup_active)
            err = JET_errBackupInProgress;
        else
            inst->backup_active = TRUE;
    }
    UNLOCK();
    return err;
}

JET_ERR WINAPI JetBeginExternalBackup(JET_GRBIT grbit)
{
    return JetBeginExternalBackupInstance(0, grbit);
}

JET_ERR WINAPI JetEndExternalBackupInstance2(JET_INSTANCE handle, JET_GRBIT grbit)
{
    JET_ERR err;
    LOCK();
    INSTANCE *inst = backup_instance(handle, &err);
    if (inst) {
        if (!inst->backup_active)
            err = JET_errNoBackup;
        else {
            inst->backup_active = FALSE;
            for (BFILE **link = &g_files; *link;) {
                BFILE *f = *link;
                if (f->inst == inst) {
                    *link = f->next;
                    CloseHandle(f->file);
                    ese_free(f);
                } else {
                    link = &f->next;
                }
            }
        }
    }
    UNLOCK();
    return err;
}

JET_ERR WINAPI JetEndExternalBackupInstance(JET_INSTANCE handle)
{
    return JetEndExternalBackupInstance2(handle, 0);
}

JET_ERR WINAPI JetEndExternalBackup(void)
{
    return JetEndExternalBackupInstance2(0, 0);
}

static JET_ERR double_string_out(const WCHAR *names, ULONG chars, void *out, ULONG cb, ULONG *actual, BOOL wide)
{
    ULONG need = wide ? chars * sizeof(WCHAR) : 0;
    if (!wide) {
        int n = WideCharToMultiByte(CP_ACP, 0, names, (int)chars, nullptr, 0, nullptr, nullptr);
        if (n <= 0)
            return JET_errInvalidBufferSize;
        need = (ULONG)n;
    }
    if (actual)
        *actual = need;
    if (!out || (!cb && actual))
        return actual ? JET_errSuccess : JET_errInvalidParameter;
    /* A partial multi-string can look like a complete backup inventory. */
    if (cb < need)
        return JET_errBufferTooSmall;
    if (wide)
        memcpy(out, names, need);
    else if (WideCharToMultiByte(CP_ACP, 0, names, (int)chars, out, (int)need, nullptr, nullptr) != (int)need)
        return JET_errInvalidBufferSize;
    return JET_errSuccess;
}

static JET_ERR attach_info(JET_INSTANCE handle, void *out, ULONG cb, ULONG *actual, BOOL wide)
{
    JET_ERR err;
    LOCK();
    INSTANCE *inst = backup_instance(handle, &err);
    if (inst) {
        if (!inst->backup_active)
            err = JET_errNoBackup;
        else {
            ULONG64 chars = 1;
            for (DB *db = inst->dbs; db; db = db->next)
                chars += lstrlenW(db->path) + 1;
            WCHAR *names = chars <= 0x7fffffff ? ese_alloc((SIZE_T)chars * sizeof(WCHAR)) : nullptr;
            if (!names) {
                err = JET_errOutOfMemory;
            } else {
                WCHAR *p = names;
                for (DB *db = inst->dbs; db; db = db->next) {
                    lstrcpyW(p, db->path);
                    p += lstrlenW(p) + 1;
                }
                *p = 0;
                err = double_string_out(names, (ULONG)chars, out, cb, actual, wide);
                ese_free(names);
            }
        }
    }
    UNLOCK();
    return err;
}

JET_ERR WINAPI JetGetAttachInfoInstanceW(JET_INSTANCE inst, WCHAR *out, ULONG cb, ULONG *actual)
{
    return attach_info(inst, out, cb, actual, TRUE);
}

JET_ERR WINAPI JetGetAttachInfoInstanceA(JET_INSTANCE inst, char *out, ULONG cb, ULONG *actual)
{
    return attach_info(inst, out, cb, actual, FALSE);
}

JET_ERR WINAPI JetGetAttachInfoInstance(JET_INSTANCE inst, char *out, ULONG cb, ULONG *actual)
{
    return attach_info(inst, out, cb, actual, FALSE);
}

JET_ERR WINAPI JetGetAttachInfoW(WCHAR *out, ULONG cb, ULONG *actual)
{
    return attach_info(0, out, cb, actual, TRUE);
}

JET_ERR WINAPI JetGetAttachInfoA(char *out, ULONG cb, ULONG *actual)
{
    return attach_info(0, out, cb, actual, FALSE);
}

JET_ERR WINAPI JetGetAttachInfo(char *out, ULONG cb, ULONG *actual)
{
    return attach_info(0, out, cb, actual, FALSE);
}

static JET_ERR log_info(JET_INSTANCE handle, void *out, ULONG cb, ULONG *actual, BOOL wide)
{
    JET_ERR err;
    LOCK();
    INSTANCE *inst = backup_instance(handle, &err);
    if (inst) {
        if (!inst->backup_active)
            err = JET_errNoBackup;
        else {
            const WCHAR names[1] = {0};
            err = double_string_out(names, 1, out, cb, actual, wide);
        }
    }
    UNLOCK();
    return err;
}

JET_ERR WINAPI JetGetLogInfoInstanceW(JET_INSTANCE inst, WCHAR *out, ULONG cb, ULONG *actual)
{
    return log_info(inst, out, cb, actual, TRUE);
}

JET_ERR WINAPI JetGetLogInfoInstanceA(JET_INSTANCE inst, char *out, ULONG cb, ULONG *actual)
{
    return log_info(inst, out, cb, actual, FALSE);
}

JET_ERR WINAPI JetGetLogInfoInstance(JET_INSTANCE inst, char *out, ULONG cb, ULONG *actual)
{
    return log_info(inst, out, cb, actual, FALSE);
}

JET_ERR WINAPI JetGetLogInfoInstance2W(JET_INSTANCE inst, WCHAR *out, ULONG cb, ULONG *actual, void *info)
{
    return log_info(inst, out, cb, actual, TRUE);
}

JET_ERR WINAPI JetGetLogInfoInstance2A(JET_INSTANCE inst, char *out, ULONG cb, ULONG *actual, void *info)
{
    return log_info(inst, out, cb, actual, FALSE);
}

JET_ERR WINAPI JetGetLogInfoInstance2(JET_INSTANCE inst, char *out, ULONG cb, ULONG *actual, void *info)
{
    return log_info(inst, out, cb, actual, FALSE);
}

JET_ERR WINAPI JetGetLogInfoW(WCHAR *out, ULONG cb, ULONG *actual)
{
    return log_info(0, out, cb, actual, TRUE);
}

JET_ERR WINAPI JetGetLogInfoA(char *out, ULONG cb, ULONG *actual)
{
    return log_info(0, out, cb, actual, FALSE);
}

JET_ERR WINAPI JetGetLogInfo(char *out, ULONG cb, ULONG *actual)
{
    return log_info(0, out, cb, actual, FALSE);
}

JET_ERR WINAPI JetGetTruncateLogInfoInstanceW(JET_INSTANCE inst, WCHAR *out, ULONG cb, ULONG *actual)
{
    return log_info(inst, out, cb, actual, TRUE);
}

JET_ERR WINAPI JetGetTruncateLogInfoInstanceA(JET_INSTANCE inst, char *out, ULONG cb, ULONG *actual)
{
    return log_info(inst, out, cb, actual, FALSE);
}

JET_ERR WINAPI JetGetTruncateLogInfoInstance(JET_INSTANCE inst, char *out, ULONG cb, ULONG *actual)
{
    return log_info(inst, out, cb, actual, FALSE);
}

static JET_ERR open_file(JET_INSTANCE handle, LPCWSTR path, JET_HANDLE *out, ULONG *low, ULONG *high)
{
    JET_ERR err;
    LOCK();
    INSTANCE *inst = backup_instance(handle, &err);
    if (inst) {
        if (!inst->backup_active)
            err = JET_errNoBackup;
        else if (!path || !out)
            err = JET_errInvalidParameter;
        else {
            WCHAR full[MAX_PATH];
            DWORD n = GetFullPathNameW(path, MAX_PATH, full, nullptr);
            DB *found = nullptr;
            if (n && n < MAX_PATH) {
                for (DB *db = inst->dbs; db; db = db->next)
                    if (!lstrcmpiW(db->path, full))
                        found = db;
            }
            err = found ? ese_save_db(found, FALSE) : JET_errDatabaseNotFound;
            if (err == JET_errSuccess) {
                HANDLE h = CreateFileW(found->path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                LARGE_INTEGER size;
                BFILE *f;
                if (h == INVALID_HANDLE_VALUE) {
                    err = JET_errFileAccessDenied;
                } else if (!GetFileSizeEx(h, &size)) {
                    CloseHandle(h);
                    err = JET_errDiskIO;
                } else if (!(f = ese_alloc(sizeof(*f)))) {
                    CloseHandle(h);
                    err = JET_errOutOfMemory;
                } else {
                    f->file = h;
                    f->inst = inst;
                    f->id = g_next_file_id++;
                    f->next = g_files;
                    g_files = f;
                    if (low)
                        *low = size.LowPart;
                    if (high)
                        *high = size.HighPart;
                    *out = (JET_HANDLE)f;
                }
            }
        }
    }
    UNLOCK();
    return err;
}

JET_ERR WINAPI JetOpenFileInstanceW(JET_INSTANCE inst, LPCWSTR path, JET_HANDLE *out, ULONG *low, ULONG *high)
{
    return open_file(inst, path, out, low, high);
}

JET_ERR WINAPI JetOpenFileInstanceA(JET_INSTANCE inst, LPCSTR path, JET_HANDLE *out, ULONG *low, ULONG *high)
{
    WCHAR w[MAX_PATH];
    api_wide(path, w, MAX_PATH);
    return open_file(inst, path ? w : nullptr, out, low, high);
}

JET_ERR WINAPI JetOpenFileInstance(JET_INSTANCE inst, LPCSTR path, JET_HANDLE *out, ULONG *low, ULONG *high)
{
    return JetOpenFileInstanceA(inst, path, out, low, high);
}

JET_ERR WINAPI JetOpenFileW(LPCWSTR path, JET_HANDLE *out, ULONG *low, ULONG *high)
{
    return open_file(0, path, out, low, high);
}

JET_ERR WINAPI JetOpenFileA(LPCSTR path, JET_HANDLE *out, ULONG *low, ULONG *high)
{
    return JetOpenFileInstanceA(0, path, out, low, high);
}

JET_ERR WINAPI JetOpenFile(LPCSTR path, JET_HANDLE *out, ULONG *low, ULONG *high)
{
    return JetOpenFileInstanceA(0, path, out, low, high);
}

static BFILE *find_file(JET_HANDLE handle)
{
    for (BFILE *f = g_files; f; f = f->next)
        if ((JET_HANDLE)f == handle)
            return f;
    return nullptr;
}

JET_ERR WINAPI JetReadFileInstance(JET_INSTANCE handle, JET_HANDLE file, void *buffer, ULONG cb, ULONG *actual)
{
    JET_ERR err;
    LOCK();
    INSTANCE *inst = backup_instance(handle, &err);
    if (inst) {
        BFILE *f = find_file(file);
        if (!inst->backup_active)
            err = JET_errNoBackup;
        else if (!f || f->inst != inst)
            err = JET_errInvalidParameter;
        else if (!buffer)
            err = JET_errInvalidParameter;
        else {
            DWORD got = 0;
            if (!ReadFile(f->file, buffer, cb, &got, nullptr))
                err = JET_errDiskIO;
            else if (actual)
                *actual = got;
            if (!err && got < cb)
                err = JET_errSuccess;
        }
    }
    UNLOCK();
    return err;
}

JET_ERR WINAPI JetReadFile(JET_HANDLE file, void *buffer, ULONG cb, ULONG *actual)
{
    return JetReadFileInstance(0, file, buffer, cb, actual);
}

JET_ERR WINAPI JetCloseFileInstance(JET_INSTANCE handle, JET_HANDLE file)
{
    JET_ERR err;
    LOCK();
    INSTANCE *inst = backup_instance(handle, &err);
    if (inst) {
        BFILE *f = find_file(file);
        if (!f || f->inst != inst)
            err = JET_errInvalidParameter;
        else {
            for (BFILE **link = &g_files; *link; link = &(*link)->next)
                if (*link == f) {
                    *link = f->next;
                    break;
                }
            CloseHandle(f->file);
            ese_free(f);
        }
    }
    UNLOCK();
    return err;
}

JET_ERR WINAPI JetCloseFile(JET_HANDLE file)
{
    return JetCloseFileInstance(0, file);
}

JET_ERR WINAPI JetTruncateLogInstance(JET_INSTANCE handle)
{
    JET_ERR err;
    LOCK();
    INSTANCE *inst = backup_instance(handle, &err);
    if (inst && !inst->backup_active)
        err = JET_errNoBackup;
    UNLOCK();
    return err;
}

JET_ERR WINAPI JetTruncateLog(void)
{
    return JetTruncateLogInstance(0);
}

/* ------------------------------------------------------------------ the instances there are */

static JET_ERR instance_info(ULONG *count, void **out, BOOL wide)
{
    if (!count || !out)
        return JET_errInvalidParameter;
    LOCK();
    ULONG n = 0;
    for (INSTANCE *inst = g_instances; inst; inst = inst->next)
        if (inst->initialized)
            n++;
    SIZE_T per = wide ? sizeof(WCHAR) : 1;
    BYTE *block = ese_alloc(n * sizeof(JET_INSTANCE_INFO) + 1);
    JET_INSTANCE_INFO *infos = (JET_INSTANCE_INFO *)block;
    ULONG i = 0;
    for (INSTANCE *inst = g_instances; inst; inst = inst->next) {
        if (!inst->initialized)
            continue;
        JET_INSTANCE_INFO *info = &infos[i++];
        info->hInstanceId = (JET_INSTANCE)inst;
        SIZE_T len = lstrlenW(inst->name) + 1;
        void *name = HeapAlloc(GetProcessHeap(), 0, len * per);
        if (wide)
            lstrcpyW(name, inst->name);
        else
            api_ansi_out(inst->name, name, (ULONG)len);
        info->szInstanceName = name;
        ULONG dbs = 0;
        for (DB *db = inst->dbs; db; db = db->next)
            dbs++;
        info->cDatabases = dbs;
        info->szDatabaseFileName = HeapAlloc(GetProcessHeap(), 0, (dbs + 1) * sizeof(void *));
        info->szDatabaseDisplayName = HeapAlloc(GetProcessHeap(), 0, (dbs + 1) * sizeof(void *));
        info->szDatabaseSLVFileName = HeapAlloc(GetProcessHeap(), 0, (dbs + 1) * sizeof(void *));
        ULONG k = 0;
        for (DB *db = inst->dbs; db; db = db->next, k++) {
            SIZE_T plen = lstrlenW(db->path) + 1;
            void *path = HeapAlloc(GetProcessHeap(), 0, plen * per);
            if (wide)
                lstrcpyW(path, db->path);
            else
                api_ansi_out(db->path, path, (ULONG)plen);
            info->szDatabaseFileName[k] = path;
            info->szDatabaseDisplayName[k] = nullptr;
            info->szDatabaseSLVFileName[k] = nullptr;
        }
    }
    UNLOCK();
    *count = n;
    *out = infos;
    return JET_errSuccess;
}

JET_ERR WINAPI JetGetInstanceInfoW(ULONG *count, void **out)
{
    return instance_info(count, out, TRUE);
}

JET_ERR WINAPI JetGetInstanceInfoA(ULONG *count, void **out)
{
    return instance_info(count, out, FALSE);
}

JET_ERR WINAPI JetGetInstanceInfo(ULONG *count, void **out)
{
    return instance_info(count, out, FALSE);
}

JET_ERR WINAPI JetGetInstanceMiscInfo(JET_INSTANCE handle, void *out, ULONG cb, ULONG level)
{
    JET_ERR err;
    LOCK();
    backup_instance(handle, &err);
    UNLOCK();
    if (err)
        return err;
    if (!out)
        return JET_errInvalidParameter;
    return JET_errInvalidParameter;
}
