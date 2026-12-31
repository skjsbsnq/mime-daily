/* Multi-database snapshot commits. No target moves until all images, undo
 * copies and directory journals are flushed. The last rename is the commit
 * point. Its file ID distinguishes an interrupted commit from an interrupted
 * cleanup. Keep the on-disk record identical for x86 and x64. */
#include "ese.h"

typedef struct {
    ESE_FILE original, image, undo, journal;
    WCHAR journal_temp[MAX_PATH];
} MEMBER;

typedef struct {
    BYTE magic[8];
    ULONG count, crc;
    MEMBER members[];
} COMMIT_LOG;

typedef struct {
    HANDLE handle;
    ESE_FILE temp;
} WRITER;

#define MAX_MEMBERS 65535
static_assert(sizeof(ESE_FILE) == 544 && sizeof(MEMBER) == 2696 && sizeof(COMMIT_LOG) == 16);

static DWORD log_size(ULONG count)
{
    return sizeof(COMMIT_LOG) + count * sizeof(MEMBER);
}

/* Serialize publication and recovery across guest processes. A dead writer
 * abandons its mutex. No process-specific state is needed to replay the log. */
static HANDLE enter_commit(void)
{
    HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\Mime.Esent.Commit.v1");
    if (mutex) {
        DWORD wait = WaitForSingleObject(mutex, INFINITE);
        if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED)
            return mutex;
        CloseHandle(mutex);
    }
    return nullptr;
}

void ese_unlock_snapshot(HANDLE mutex)
{
    ReleaseMutex(mutex);
    CloseHandle(mutex);
}

static BOOL journal_name(LPCWSTR path, WCHAR *name, BOOL alternate)
{
    LPCWSTR leaf = wcsrchr(path, L'\\');
    if (!leaf || !leaf[1])
        return FALSE;
    ULONG n = (ULONG)(leaf + 1 - path);
    if (n + 3 >= MAX_PATH)
        return FALSE;
    memcpy(name, path, n * sizeof(WCHAR));
    LPCWSTR marker = alternate ? L"~mime-tx.b1" : L"~mime-tx.v1";
    if (n + lstrlenW(marker) >= MAX_PATH)
        marker = alternate ? L"~mb" : L"~mt";
    lstrcpyW(name + n, marker);
    return TRUE;
}

static BOOL identity(LPCWSTR path, FILE_ID_INFO *id)
{
    HANDLE h = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    BOOL ok = GetFileInformationByHandleEx(h, FileIdInfo, id, sizeof(*id));
    return CloseHandle(h) && ok;
}

static BOOL same_id(const FILE_ID_INFO *a, const FILE_ID_INFO *b)
{
    return !memcmp(a, b, sizeof(*a));
}

/* A directory can already be in use again when another directory still
 * holds our journal. Never remove a later file that reused a staging name. */
static BOOL absent(LPCWSTR path)
{
    if (!path[0])
        return TRUE;
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES)
        return FALSE;
    DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

static BOOL discard_if_present(ESE_FILE file)
{
    FILE_ID_INFO current;
    if (absent(file.path))
        return TRUE;
    if (!identity(file.path, &current))
        return FALSE;
    return !same_id(&file.id, &current) || ese_discard(&file);
}

static BOOL cleanup(COMMIT_LOG *log)
{
    BOOL ok = TRUE;
    for (ULONG i = 0; i < log->count; i++) {
        MEMBER *m = &log->members[i];
        ok &= discard_if_present(m->image);
        ok &= discard_if_present(m->undo);
    }
    /* Keep the unpublished journals as evidence of a partial prepare until
     * every image and undo copy has been retired. Release directories last. */
    if (!ok)
        return FALSE;
    for (ULONG i = 0; i < log->count; i++) {
        MEMBER *m = &log->members[i];
        if (m->journal_temp[0]) {
            ESE_FILE temp = m->journal;
            lstrcpyW(temp.path, m->journal_temp);
            ok &= discard_if_present(temp);
        }
    }
    if (ok)
        for (ULONG i = log->count; i; i--)
            ok &= discard_if_present(log->members[i - 1].journal);
    return ok;
}

/* Before all journals are published, no target has moved. Once all images
 * and undo copies are gone there is no replay left to perform. In either
 * case a directory without our journal may have received new commits. */
static BOOL cleanup_only(const COMMIT_LOG *log)
{
    BOOL retired = TRUE;
    for (ULONG i = 0; i < log->count; i++) {
        const MEMBER *m = &log->members[i];
        FILE_ID_INFO id;
        if (m->journal_temp[0] && identity(m->journal_temp, &id) && same_id(&id, &m->journal.id))
            return TRUE;
        if (!absent(m->image.path) || !absent(m->undo.path))
            retired = FALSE;
    }
    return retired;
}

static BOOL valid_sibling(LPCWSTR path, LPCWSTR target)
{
    if (path[MAX_PATH - 1])
        return FALSE;
    LPCWSTR leaf = wcsrchr(path, L'\\');
    LPCWSTR base = wcsrchr(target, L'\\');
    return leaf && base && leaf[1] == L'~' && leaf - path == base - target &&
           !memcmp(path, target, (SIZE_T)(leaf + 1 - path) * sizeof(WCHAR)) && lstrcmpiW(path, target);
}

static JET_ERR recover_set(COMMIT_LOG *log, LPCWSTR path, const FILE_ID_INFO *id)
{
    BOOL owned = FALSE;
    for (ULONG i = 0; i < log->count; i++) {
        MEMBER *m = &log->members[i];
        WCHAR name[MAX_PATH];
        LPCWSTR target = m->original.path;
        if (target[MAX_PATH - 1] || !journal_name(target, name, FALSE) || !valid_sibling(m->image.path, target) ||
            (i + 1 < log->count && !valid_sibling(m->undo.path, target)) ||
            (i + 1 == log->count && m->undo.path[0]))
            return JET_errLogFileCorrupt;
        if (m->journal.path[0]) {
            if (m->journal.path[MAX_PATH - 1] || !valid_sibling(m->journal_temp, target))
                return JET_errLogFileCorrupt;
            if (lstrcmpiW(name, m->journal.path))
                journal_name(target, name, TRUE);
            if (lstrcmpiW(name, m->journal.path))
                return JET_errLogFileCorrupt;
            if (!lstrcmpiW(path, name) && same_id(id, &m->journal.id))
                owned = TRUE;
        } else if (m->journal_temp[0]) {
            return JET_errLogFileCorrupt;
        }
    }
    if (!owned)
        return JET_errLogFileCorrupt;
    if (cleanup_only(log))
        return cleanup(log) ? JET_errSuccess : JET_errRollbackError;

    FILE_ID_INFO current;
    MEMBER *last = &log->members[log->count - 1];
    if (!identity(last->original.path, &current))
        return JET_errRollbackError;
    BOOL committed = same_id(&current, &last->image.id);
    /* An already restored target carries the undo copy's identity. Check
     * every target before making changes. Never replace an unrelated file. */
    for (ULONG i = 0; i < log->count; i++) {
        MEMBER *m = &log->members[i];
        if (!identity(m->original.path, &current))
            return JET_errRollbackError;
        if (same_id(&current, &m->image.id)) {
            if (!committed && (!identity(m->undo.path, &current) || !same_id(&current, &m->undo.id)))
                return JET_errRollbackError;
        } else if (committed || (!same_id(&current, &m->original.id) && !same_id(&current, &m->undo.id))) {
            return JET_errRollbackError;
        }
    }
    if (!committed) {
        for (ULONG i = log->count - 1; i; i--) {
            MEMBER *m = &log->members[i - 1];
            if (!identity(m->original.path, &current))
                return JET_errRollbackError;
            if (same_id(&current, &m->original.id) || same_id(&current, &m->undo.id))
                continue;
            ESE_FILE published = m->original, undo = m->undo;
            published.id = m->image.id;
            if (!ese_undo_file(&published, &undo))
                return JET_errRollbackError;
        }
    }
    return cleanup(log) ? JET_errSuccess : JET_errRollbackError;
}

static JET_ERR recover_locked(LPCWSTR name)
{
    HANDLE h = CreateFileW(name, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? JET_errSuccess : JET_errFileAccessDenied;
    LARGE_INTEGER size;
    FILE_ID_INFO id;
    COMMIT_LOG *log = nullptr;
    DWORD got;
    JET_ERR err = JET_errSuccess;
    BYTE magic[8];
    if (!GetFileSizeEx(h, &size) || !GetFileInformationByHandleEx(h, FileIdInfo, &id, sizeof(id)))
        err = JET_errDiskIO;
    else if (!ReadFile(h, magic, sizeof(magic), &got, nullptr))
        err = JET_errDiskIO;
    else if (got != sizeof(magic) || memcmp(magic, "MIMETXN1", sizeof(magic))) {
        /* An unrelated file may have the same name. Never claim it. */
        CloseHandle(h);
        return JET_errSuccess;
    } else if (size.QuadPart < log_size(2) || size.QuadPart > log_size(MAX_MEMBERS))
        err = JET_errLogFileCorrupt;
    else if (!(log = ese_alloc(size.LowPart)))
        err = JET_errOutOfMemory;
    else if (!ReadFile(h, (BYTE *)log + sizeof(magic), size.LowPart - sizeof(magic), &got, nullptr) ||
             got != size.LowPart - sizeof(magic))
        err = JET_errDiskIO;
    else if (log->count > MAX_MEMBERS || log_size(log->count) != size.LowPart ||
             log->crc != RtlComputeCrc32(0, (BYTE *)log->members, size.LowPart - sizeof(*log)))
        err = JET_errLogFileCorrupt;
    if (!CloseHandle(h) && !err)
        err = JET_errFileClose;
    if (!err)
        err = recover_set(log, name, &id);
    ese_free(log);
    return err;
}

static JET_ERR recover_directory(LPCWSTR path, BOOL alternate)
{
    WCHAR name[MAX_PATH];
    if (!journal_name(path, name, alternate))
        return JET_errSuccess;
    DWORD attr = GetFileAttributesW(name);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? JET_errSuccess : JET_errFileAccessDenied;
    }
    if (attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
        return JET_errSuccess;
    return recover_locked(name);
}

static JET_ERR recover_path_locked(LPCWSTR path)
{
    JET_ERR err = recover_directory(path, FALSE);
    return err ? err : recover_directory(path, TRUE);
}

/* Even a process that already has this database attached must check for
 * another writer's interrupted commit. Keep the mutex until the caller
 * opens the snapshot or atomically publishes its replacement. */
JET_ERR ese_lock_snapshot(LPCWSTR path, HANDLE *mutex)
{
    *mutex = enter_commit();
    if (!*mutex)
        return JET_errDatabaseInUse;
    JET_ERR err = recover_path_locked(path);
    if (err) {
        ese_unlock_snapshot(*mutex);
        *mutex = nullptr;
    }
    return err;
}

JET_ERR ese_recover_db(LPCWSTR path)
{
    HANDLE mutex;
    JET_ERR err = ese_lock_snapshot(path, &mutex);
    if (!err)
        ese_unlock_snapshot(mutex);
    return err;
}

/* One copy per directory, including when the databases span volumes.
 * Reserve all journal identities before writing any of the copies. */
static JET_ERR prepare_logs(COMMIT_LOG *log, WRITER *writers)
{
    for (ULONG i = 0; i < log->count; i++) {
        MEMBER *m = &log->members[i];
        WCHAR name[MAX_PATH];
        if (!journal_name(m->original.path, name, FALSE))
            return JET_errInvalidPath;
        if (GetFileAttributesW(name) != INVALID_FILE_ATTRIBUTES)
            journal_name(m->original.path, name, TRUE);
        BOOL seen = FALSE;
        for (ULONG j = 0; j < i; j++)
            if (!lstrcmpiW(log->members[j].journal.path, name))
                seen = TRUE;
        if (seen)
            continue;
        JET_ERR err = ese_reserve_file(&writers[i].temp, name, &writers[i].handle);
        if (err)
            return err;
        m->journal.id = writers[i].temp.id;
        lstrcpyW(m->journal_temp, writers[i].temp.path);
        lstrcpyW(m->journal.path, name);
    }
    DWORD bytes = log_size(log->count);
    log->crc = RtlComputeCrc32(0, (BYTE *)log->members, bytes - sizeof(*log));
    for (ULONG i = 0; i < log->count; i++) {
        WRITER *w = &writers[i];
        if (!w->handle)
            continue;
        JET_ERR err = ese_finish_data(&w->temp, w->handle, log, bytes);
        w->handle = nullptr;
        if (!err)
            err = ese_publish(&w->temp, log->members[i].journal.path, FALSE);
        if (err)
            return err;
    }
    return JET_errSuccess;
}

JET_ERR ese_commit_set(SESSION *writer, DB **dbs, ULONG count)
{
    if (count < 2 || count > MAX_MEMBERS)
        return JET_errInvalidParameter;
    COMMIT_LOG *log = ese_alloc(log_size(count));
    WRITER *writers = ese_alloc(count * sizeof(*writers));
    if (!log || !writers) {
        ese_free(log);
        ese_free(writers);
        return JET_errOutOfMemory;
    }
    memcpy(log->magic, "MIMETXN1", 8);
    log->count = count;
    HANDLE mutex = enter_commit();
    JET_ERR err = mutex ? JET_errSuccess : JET_errDatabaseInUse;
    for (ULONG i = 0; i < count && !err; i++) {
        MEMBER *m = &log->members[i];
        LPCWSTR path = dbs[i]->path;
        err = recover_path_locked(path);
        if (err)
            break;
        lstrcpyW(m->original.path, path);
        if (!identity(path, &m->original.id))
            err = JET_errFileAccessDenied;
        if (!err && i + 1 < count)
            err = ese_stage_copy(&m->undo, path, path, TRUE, nullptr);
        if (!err)
            err = ese_stage_db(dbs[i], writer, &m->image);
    }
    if (!err)
        err = prepare_logs(log, writers);
    ULONG done = 0;
    while (done < count && !err) {
        MEMBER *m = &log->members[done];
        FILE_ID_INFO current;
        ESE_FILE image = m->image;
        if (!identity(m->original.path, &current) || !same_id(&current, &m->original.id))
            err = JET_errWriteConflict;
        else
            err = ese_publish(&image, m->original.path, TRUE);
        if (!err)
            done++;
    }
    BOOL retain_undo = FALSE;
    if (err && done) {
        while (done) {
            MEMBER *m = &log->members[--done];
            ESE_FILE published = m->original, undo = m->undo;
            published.id = m->image.id;
            if (!ese_undo_file(&published, &undo)) {
                retain_undo = TRUE;
                err = JET_errRollbackError;
                break;
            }
        }
    }
    for (ULONG i = 0; i < count; i++) {
        if (writers[i].handle)
            CloseHandle(writers[i].handle);
    }
    /* A failed reversal needs its undo copies. A cleanup error after the
     * commit point is retried by the next opener or writer. */
    if (!retain_undo)
        cleanup(log);
    for (ULONG i = 0; i < count; i++)
        dbs[i]->dirty = !!err;
    if (mutex)
        ese_unlock_snapshot(mutex);
    ese_free(writers);
    ese_free(log);
    return err;
}
