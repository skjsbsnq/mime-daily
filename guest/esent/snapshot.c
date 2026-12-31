/* Staging and rollback files live next to their target. All callers hold g_ese_lock. */
#include "ese.h"

static JET_ERR io_error(JET_ERR fallback)
{
    return GetLastError() == ERROR_DISK_FULL ? JET_errDiskFull : fallback;
}

static BOOL same_file(HANDLE h, const ESE_FILE *file)
{
    FILE_ID_INFO id;
    return GetFileInformationByHandleEx(h, FileIdInfo, &id, sizeof(id)) &&
           id.VolumeSerialNumber == file->id.VolumeSerialNumber &&
           !memcmp(&id.FileId, &file->id.FileId, sizeof(id.FileId));
}

static HANDLE open_owned(const ESE_FILE *file)
{
    HANDLE h = CreateFileW(file->path, DELETE | FILE_READ_ATTRIBUTES, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h != INVALID_HANDLE_VALUE && !same_file(h, file)) {
        CloseHandle(h);
        return INVALID_HANDLE_VALUE;
    }
    return h;
}

static BOOL remove_handle(HANDLE h)
{
    FILE_DISPOSITION_INFO info = {TRUE};
    return SetFileInformationByHandle(h, FileDispositionInfo, &info, sizeof(info));
}

BOOL ese_discard(ESE_FILE *file)
{
    if (!file->path[0])
        return TRUE;
    HANDLE h = open_owned(file);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    BOOL ok = remove_handle(h);
    if (ok)
        file->path[0] = 0;
    return CloseHandle(h) && ok;
}

static JET_ERR create_stage(ESE_FILE *file, LPCWSTR target, BOOL rollback, HANDLE *out)
{
    static ULONG serial;
    WCHAR name[MAX_PATH];
    WCHAR *leaf;
    DWORD n = GetFullPathNameW(target, MAX_PATH, name, &leaf);
    if (!n || n >= MAX_PATH || !leaf || !*leaf)
        return JET_errInvalidPath;
    /* Keep the directory, not the potentially MAX_PATH-sized base name. */
    ULONG room = MAX_PATH - 1 - (ULONG)(leaf - name);
    if (room < 3)
        return JET_errInvalidPath;
    ULONG digits = room >= 14 ? 8 : room - 1;
    for (ULONG attempt = 0; attempt < 64; attempt++) {
        ULONG id = GetCurrentProcessId() * 2654435761u + ++serial;
        leaf[0] = L'~';
        for (ULONG i = 0; i < digits; i++) {
            leaf[digits - i] = L"0123456789abcdef"[id & 15];
            id = (id >> 4) | (id << 28);
        }
        lstrcpyW(leaf + 1 + digits, room >= 14 ? (rollback ? L".jtx" : L".tmp") : L"");
        if (!lstrcmpiW(name, target))
            continue;
        HANDLE h = CreateFileW(name, GENERIC_WRITE | DELETE | FILE_READ_ATTRIBUTES, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            DWORD error = GetLastError();
            if (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS)
                continue;
            return io_error(JET_errFileAccessDenied);
        }
        if (!GetFileInformationByHandleEx(h, FileIdInfo, &file->id, sizeof(file->id))) {
            remove_handle(h);
            CloseHandle(h);
            return JET_errDiskIO;
        }
        lstrcpyW(file->path, name);
        *out = h;
        return JET_errSuccess;
    }
    return JET_errFileAccessDenied;
}

static JET_ERR write_chunk(HANDLE h, const void *data, DWORD size)
{
    DWORD written;
    if (!WriteFile(h, data, size, &written, nullptr))
        return io_error(JET_errDiskIO);
    return written == size ? JET_errSuccess : JET_errDiskIO;
}

static JET_ERR finish_stage(ESE_FILE *file, HANDLE h, JET_ERR err)
{
    if (!err && !FlushFileBuffers(h))
        err = io_error(JET_errDiskIO);
    if (!CloseHandle(h) && !err)
        err = JET_errFileClose;
    if (err && !ese_discard(file))
        return JET_errDiskIO;
    return err;
}

JET_ERR ese_reserve_file(ESE_FILE *file, LPCWSTR target, HANDLE *out)
{
    return create_stage(file, target, FALSE, out);
}

JET_ERR ese_finish_data(ESE_FILE *file, HANDLE h, const void *data, DWORD size)
{
    return finish_stage(file, h, write_chunk(h, data, size));
}

JET_ERR ese_stage_data(ESE_FILE *file, LPCWSTR target, const void *data, DWORD size)
{
    HANDLE h;
    JET_ERR err = ese_reserve_file(file, target, &h);
    return err ? err : ese_finish_data(file, h, data, size);
}

JET_ERR ese_stage_copy(ESE_FILE *file, LPCWSTR target, LPCWSTR source, BOOL rollback, ULONG *crc)
{
    HANDLE in = CreateFileW(source, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (in == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? JET_errFileNotFound : JET_errFileAccessDenied;
    HANDLE out;
    JET_ERR err = create_stage(file, target, rollback, &out);
    if (err) {
        CloseHandle(in);
        return err;
    }
    LARGE_INTEGER size;
    if (!GetFileSizeEx(in, &size))
        err = JET_errDiskIO;
    BYTE buffer[16384];
    ULONG sum = 0;
    while (!err && size.QuadPart > 0) {
        DWORD got, chunk = size.QuadPart > (LONGLONG)sizeof(buffer) ? sizeof(buffer) : (DWORD)size.QuadPart;
        if (!ReadFile(in, buffer, chunk, &got, nullptr) || got != chunk) {
            err = JET_errDiskIO;
            break;
        }
        if (crc)
            sum = RtlComputeCrc32(sum, buffer, got);
        err = write_chunk(out, buffer, got);
        size.QuadPart -= got;
    }
    if (!CloseHandle(in) && !err)
        err = JET_errFileClose;
    if (crc)
        *crc = sum;
    return finish_stage(file, out, err);
}

/* Use the rename operation directly. MoveFileEx may fall back to copy/delete
 * on unsupported filesystems. The writing handle has already been closed. */
JET_ERR ese_publish(ESE_FILE *file, LPCWSTR target, BOOL replace)
{
    HANDLE h = open_owned(file);
    if (h == INVALID_HANDLE_VALUE)
        return JET_errDiskIO;
    union {
        FILE_RENAME_INFO rename;
        BYTE bytes[sizeof(FILE_RENAME_INFO) + MAX_PATH * sizeof(WCHAR)];
    } info = {};
    info.rename.ReplaceIfExists = replace;
    info.rename.FileNameLength = (DWORD)lstrlenW(target) * sizeof(WCHAR);
    lstrcpyW(info.rename.FileName, target);
    JET_ERR err = JET_errSuccess;
    if (SetFileInformationByHandle(h, FileRenameInfo, &info, sizeof(info)))
        lstrcpyW(file->path, target);
    else
        err = io_error(JET_errDiskIO);
    CloseHandle(h);
    return err;
}

BOOL ese_undo_file(ESE_FILE *published, ESE_FILE *previous)
{
    if (!previous->path[0])
        return ese_discard(published);
    HANDLE h = open_owned(published);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    CloseHandle(h);
    /* On failure keep the only remaining copy of the original. */
    return !ese_publish(previous, published->path, TRUE);
}
