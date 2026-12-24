/*
 * file queues: copies, deletes and renames collected by a program or an inf, then committed together. a handler is
 * notified before and after each operation and may skip it or abort the commit. the default handler does everything
 * and stops where something is missing that it cannot prompt for.
 */
#include "setup_private.h"
#include "../lib/cabinet/cabinet.h"

FILE_QUEUE *SetupQueueOf(HSPFILEQ handle)
{
    FILE_QUEUE *q = handle;
    if (!q || handle == INVALID_HANDLE_VALUE || q->Magic != QUEUE_MAGIC) {
        SetLastError(ERROR_INVALID_HANDLE);
        return nullptr;
    }
    return q;
}

SETUPAPI HSPFILEQ WINAPI SetupOpenFileQueue(void)
{
    FILE_QUEUE *q = SetupAlloc(sizeof(*q));
    if (!q) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return INVALID_HANDLE_VALUE;
    }
    q->Magic = QUEUE_MAGIC;
    return q;
}

static void free_item(QUEUE_ITEM *item)
{
    SetupFree(item->SourceDirectory);
    SetupFree(item->SourceName);
    SetupFree(item->TargetDirectory);
    SetupFree(item->TargetName);
    SetupFree(item->Description);
    SetupFree(item->TagFile);
}

SETUPAPI BOOL WINAPI SetupCloseFileQueue(HSPFILEQ handle)
{
    FILE_QUEUE *q = SetupQueueOf(handle);
    if (!q)
        return FALSE;
    q->Magic = 0;
    for (ULONG i = 0; i < q->Count; i++)
        free_item(&q->Items[i]);
    SetupFree(q->Items);
    SetupFree(q);
    return TRUE;
}

BOOL SetupQueueAdd(FILE_QUEUE *queue, QUEUE_KIND kind, PCWSTR source_directory, PCWSTR source_name, PCWSTR target_directory,
                   PCWSTR target_name, PCWSTR description, PCWSTR tag_file, DWORD style)
{
    if (queue->Count == queue->Capacity) {
        ULONG wanted = queue->Capacity ? queue->Capacity * 2 : 32;
        QUEUE_ITEM *bigger = SetupAlloc(wanted * sizeof(QUEUE_ITEM));
        if (!bigger) {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return FALSE;
        }
        if (queue->Items) {
            memcpy(bigger, queue->Items, queue->Count * sizeof(QUEUE_ITEM));
            SetupFree(queue->Items);
        }
        queue->Items = bigger;
        queue->Capacity = wanted;
    }
    QUEUE_ITEM *item = &queue->Items[queue->Count];
    memset(item, 0, sizeof(*item));
    item->Kind = kind;
    item->SourceDirectory = SetupDuplicate(source_directory);
    item->SourceName = SetupDuplicate(source_name);
    item->TargetDirectory = SetupDuplicate(target_directory);
    item->TargetName = SetupDuplicate(target_name);
    item->Description = SetupDuplicate(description);
    item->TagFile = SetupDuplicate(tag_file);
    item->Style = style;
    queue->Count++;
    return TRUE;
}

SETUPAPI BOOL WINAPI SetupQueueCopyW(HSPFILEQ handle, PCWSTR source_root, PCWSTR source_path, PCWSTR source_file,
                                     PCWSTR description, PCWSTR tag_file, PCWSTR target_dir, PCWSTR target_file, DWORD style)
{
    FILE_QUEUE *q = SetupQueueOf(handle);
    if (!q)
        return FALSE;
    if (!source_root || !source_file || !target_dir) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    WCHAR directory[MAX_PATH];
    SIZE_T n = wcslen(source_root);
    if (n + (source_path ? wcslen(source_path) : 0) + 2 >= MAX_PATH) {
        SetLastError(ERROR_FILENAME_EXCED_RANGE);
        return FALSE;
    }
    wcscpy(directory, source_root);
    if (source_path && *source_path) {
        if (n && directory[n - 1] != '\\')
            wcscat(directory, L"\\");
        wcscat(directory, source_path[0] == '\\' ? source_path + 1 : source_path);
    }
    return SetupQueueAdd(q, QUEUE_COPY, directory, source_file, target_dir, target_file ? target_file : source_file,
                         description, tag_file, style);
}

SETUPAPI BOOL WINAPI SetupQueueCopyA(HSPFILEQ queue, PCSTR source_root, PCSTR source_path, PCSTR source_file,
                                     PCSTR description, PCSTR tag_file, PCSTR target_dir, PCSTR target_file, DWORD style)
{
    PWSTR parts[8] = {SetupToWide(source_root), SetupToWide(source_path), SetupToWide(source_file),
                      SetupToWide(description), SetupToWide(tag_file), SetupToWide(target_dir),
                      SetupToWide(target_file), nullptr};
    BOOL ok = SetupQueueCopyW(queue, parts[0], parts[1], parts[2], parts[3], parts[4], parts[5], parts[6], style);
    for (int i = 0; i < 7; i++)
        SetupFree(parts[i]);
    return ok;
}

SETUPAPI BOOL WINAPI SetupQueueDeleteW(HSPFILEQ handle, PCWSTR path, PCWSTR file)
{
    FILE_QUEUE *q = SetupQueueOf(handle);
    if (!q)
        return FALSE;
    if (!path) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return SetupQueueAdd(q, QUEUE_DELETE, nullptr, nullptr, path, file, nullptr, nullptr, 0);
}

SETUPAPI BOOL WINAPI SetupQueueDeleteA(HSPFILEQ queue, PCSTR path, PCSTR file)
{
    PWSTR a = SetupToWide(path), b = SetupToWide(file);
    BOOL ok = SetupQueueDeleteW(queue, a, b);
    SetupFree(a);
    SetupFree(b);
    return ok;
}

SETUPAPI BOOL WINAPI SetupQueueRenameW(HSPFILEQ handle, PCWSTR source_path, PCWSTR source_file, PCWSTR target_path,
                                       PCWSTR target_file)
{
    FILE_QUEUE *q = SetupQueueOf(handle);
    if (!q)
        return FALSE;
    if (!source_path || !source_file || !target_file) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return SetupQueueAdd(q, QUEUE_RENAME, source_path, source_file, target_path ? target_path : source_path, target_file,
                         nullptr, nullptr, 0);
}

SETUPAPI BOOL WINAPI SetupQueueRenameA(HSPFILEQ queue, PCSTR source_path, PCSTR source_file, PCSTR target_path,
                                       PCSTR target_file)
{
    PWSTR parts[4] = {SetupToWide(source_path), SetupToWide(source_file), SetupToWide(target_path), SetupToWide(target_file)};
    BOOL ok = SetupQueueRenameW(queue, parts[0], parts[1], parts[2], parts[3]);
    for (int i = 0; i < 4; i++)
        SetupFree(parts[i]);
    return ok;
}

/* ------------------------------------------------------------------ committing */

static void make_path(PWSTR out, SIZE_T chars, PCWSTR directory, PCWSTR name)
{
    SIZE_T n = directory ? wcslen(directory) : 0;
    if (n >= chars)
        n = chars - 1;
    if (directory)
        memcpy(out, directory, n * sizeof(WCHAR));
    if (n && out[n - 1] != '\\' && name && n + 1 < chars)
        out[n++] = '\\';
    out[n] = 0;
    if (name) {
        SIZE_T more = wcslen(name);
        if (n + more >= chars)
            more = chars - n - 1;
        memcpy(out + n, name, more * sizeof(WCHAR));
        out[n + more] = 0;
    }
}

static BOOL file_version(PCWSTR path, ULONGLONG *version)
{
    DWORD handle;
    DWORD size = GetFileVersionInfoSizeW(path, &handle);
    if (!size)
        return FALSE;
    BYTE *data = SetupAlloc(size);
    BOOL ok = FALSE;
    if (data && GetFileVersionInfoW(path, 0, size, data)) {
        VS_FIXEDFILEINFO *info;
        UINT length;
        if (VerQueryValueW(data, L"\\", (LPVOID *)&info, &length) && length >= sizeof(*info)) {
            *version = ((ULONGLONG)info->dwFileVersionMS << 32) | info->dwFileVersionLS;
            ok = TRUE;
        }
    }
    SetupFree(data);
    return ok;
}

static void make_directories(PWSTR path)
{
    for (PWSTR p = path + 3; *p; p++) {
        if (*p == '\\') {
            *p = 0;
            CreateDirectoryW(path, nullptr);
            *p = '\\';
        }
    }
}

/* whether the target already matches what the style wants: a skipped copy is not an error. */
static BOOL leave_target(const QUEUE_ITEM *item, PCWSTR source, PCWSTR target)
{
    BOOL exists = GetFileAttributesW(target) != INVALID_FILE_ATTRIBUTES;
    if (!exists)
        return (item->Style & SP_COPY_REPLACEONLY) != 0;
    if (item->Style & SP_COPY_NOOVERWRITE)
        return TRUE;
    if (item->Style & (SP_COPY_FORCE_NEWER | SP_COPY_NOSKIP))
        return FALSE;
    ULONGLONG from, to;
    BOOL have_from = file_version(source, &from), have_to = file_version(target, &to);
    if (item->Style & SP_COPY_NEWER_ONLY) {
        if (have_from && have_to)
            return from <= to;
        WIN32_FILE_ATTRIBUTE_DATA a, b;
        return GetFileAttributesExW(source, GetFileExInfoStandard, &a) && GetFileAttributesExW(target, GetFileExInfoStandard, &b) &&
               CompareFileTime(&a.ftLastWriteTime, &b.ftLastWriteTime) <= 0;
    }
    /* by default a target newer than the source is kept. */
    return have_from && have_to && to > from;
}

static DWORD copy_one(const QUEUE_ITEM *item, PCWSTR source, PCWSTR target)
{
    make_directories((PWSTR)target);
    SetFileAttributesW(target, FILE_ATTRIBUTE_NORMAL);
    if (CopyFileW(source, target, FALSE)) {
        if (item->Style & SP_COPY_DELETESOURCE)
            DeleteFileW(source);
        return ERROR_SUCCESS;
    }
    DWORD error = GetLastError();
    /* a running file can be renamed away so the copy takes its name. */
    if ((error == ERROR_SHARING_VIOLATION || error == ERROR_ACCESS_DENIED) && GetFileAttributesW(target) != INVALID_FILE_ATTRIBUTES) {
        WCHAR old[MAX_PATH + 16];
        SetupCopyText(old, target, MAX_PATH);
        _snwprintf(old + wcslen(old), 16, L".%08lx.old", (unsigned long)GetTickCount());
        if (MoveFileExW(target, old, 0) && CopyFileW(source, target, FALSE)) {
            if (item->Style & SP_COPY_DELETESOURCE)
                DeleteFileW(source);
            DeleteFileW(old);
            return ERROR_SUCCESS;
        }
        error = GetLastError();
    }
    return error;
}

/*
 * an ansi handler gets ansi paths in its notifications, a wide one wide paths.
 */
typedef struct HANDLER {
    PVOID Routine;
    PVOID Context;
    BOOL Ansi;
} HANDLER;

static UINT call_paths(const HANDLER *h, UINT note, PCWSTR target, PCWSTR source, UINT error, DWORD flags, UINT_PTR param2)
{
    if (!h->Routine)
        return FILEOP_DOIT;
    if (h->Ansi) {
        PSTR t = SetupToAnsi(target), s = SetupToAnsi(source);
        FILEPATHS_A paths = {t, s, error, flags};
        UINT r = ((PSP_FILE_CALLBACK_A)h->Routine)(h->Context, note, (UINT_PTR)&paths, param2);
        SetupFree(t);
        SetupFree(s);
        return r;
    }
    FILEPATHS_W paths = {target, source, error, flags};
    return ((PSP_FILE_CALLBACK_W)h->Routine)(h->Context, note, (UINT_PTR)&paths, param2);
}

static UINT call_plain(const HANDLER *h, UINT note, UINT_PTR param1, UINT_PTR param2)
{
    if (!h->Routine)
        return NO_ERROR;
    return h->Ansi ? ((PSP_FILE_CALLBACK_A)h->Routine)(h->Context, note, param1, param2)
                   : ((PSP_FILE_CALLBACK_W)h->Routine)(h->Context, note, param1, param2);
}

BOOL SetupCommit(FILE_QUEUE *queue, PSP_FILE_CALLBACK_W handler_w, PVOID context, BOOL ansi_handler, PVOID raw)
{
    HANDLER h = {raw, context, ansi_handler};
    if (!raw) {
        h.Routine = nullptr;
    }
    UINT_PTR counts[3] = {0, 0, 0};
    for (ULONG i = 0; i < queue->Count; i++)
        counts[queue->Items[i].Kind == QUEUE_DELETE ? 2 : queue->Items[i].Kind == QUEUE_RENAME ? 1 : 0]++;
    call_plain(&h, SPFILENOTIFY_STARTQUEUE, 0, 0);
    BOOL ok = TRUE;
    DWORD error = ERROR_SUCCESS;
    static const int order[3] = {QUEUE_DELETE, QUEUE_RENAME, QUEUE_COPY};
    for (int pass = 0; pass < 3 && ok; pass++) {
        UINT_PTR count = pass == 0 ? counts[2] : pass == 1 ? counts[1] : counts[0];
        if (!count)
            continue;
        UINT kind = pass == 0 ? FILEOP_DELETE : pass == 1 ? FILEOP_RENAME : FILEOP_COPY;
        call_plain(&h, SPFILENOTIFY_STARTSUBQUEUE, kind, count);
        for (ULONG i = 0; i < queue->Count && ok; i++) {
            QUEUE_ITEM *item = &queue->Items[i];
            if ((int)item->Kind != order[pass])
                continue;
            WCHAR source[MAX_PATH], target[MAX_PATH];
            make_path(target, MAX_PATH, item->TargetDirectory, item->TargetName);
            make_path(source, MAX_PATH, item->SourceDirectory, item->SourceName);
            if (item->Kind == QUEUE_DELETE) {
                UINT answer = call_paths(&h, SPFILENOTIFY_STARTDELETE, target, nullptr, 0, 0, 0);
                if (answer == FILEOP_ABORT) {
                    ok = FALSE;
                    error = ERROR_CANCELLED;
                } else if (answer == FILEOP_DOIT) {
                    DWORD result = ERROR_SUCCESS;
                    if (GetFileAttributesW(target) != INVALID_FILE_ATTRIBUTES) {
                        SetFileAttributesW(target, FILE_ATTRIBUTE_NORMAL);
                        if (!DeleteFileW(target))
                            result = GetLastError();
                    }
                    if (result)
                        call_paths(&h, SPFILENOTIFY_DELETEERROR, target, nullptr, result, 0, 0);
                    call_paths(&h, SPFILENOTIFY_ENDDELETE, target, nullptr, result, 0, 0);
                }
            } else if (item->Kind == QUEUE_RENAME) {
                UINT answer = call_paths(&h, SPFILENOTIFY_STARTRENAME, target, source, 0, 0, 0);
                if (answer == FILEOP_ABORT) {
                    ok = FALSE;
                    error = ERROR_CANCELLED;
                } else if (answer == FILEOP_DOIT) {
                    DWORD result = ERROR_SUCCESS;
                    if (GetFileAttributesW(source) != INVALID_FILE_ATTRIBUTES && !MoveFileExW(source, target, MOVEFILE_REPLACE_EXISTING))
                        result = GetLastError();
                    if (result)
                        call_paths(&h, SPFILENOTIFY_RENAMEERROR, target, source, result, 0, 0);
                    call_paths(&h, SPFILENOTIFY_ENDRENAME, target, source, result, 0, 0);
                }
            } else {
                UINT answer = call_paths(&h, SPFILENOTIFY_STARTCOPY, target, source, 0, 0, 0);
                if (answer == FILEOP_ABORT) {
                    ok = FALSE;
                    error = ERROR_CANCELLED;
                } else if (answer == FILEOP_DOIT) {
                    DWORD result = ERROR_SUCCESS;
                    if (GetFileAttributesW(source) == INVALID_FILE_ATTRIBUTES) {
                        result = GetLastError();
                        if (result != ERROR_FILE_NOT_FOUND && result != ERROR_PATH_NOT_FOUND)
                            result = ERROR_FILE_NOT_FOUND;
                    } else if (!leave_target(item, source, target)) {
                        result = copy_one(item, source, target);
                    }
                    if (result) {
                        /* the handler may answer a failure by skipping or aborting. */
                        WCHAR path[MAX_PATH];
                        wcscpy(path, source);
                        UINT answer2 = call_paths(&h, SPFILENOTIFY_COPYERROR, target, source, result, 0, (UINT_PTR)path);
                        if (answer2 != FILEOP_SKIP) {
                            ok = FALSE;
                            error = result;
                        }
                    }
                    call_paths(&h, SPFILENOTIFY_ENDCOPY, target, source, result, 0, 0);
                }
            }
        }
        call_plain(&h, SPFILENOTIFY_ENDSUBQUEUE, kind, 0);
    }
    call_plain(&h, SPFILENOTIFY_ENDQUEUE, ok, 0);
    if (!ok)
        SetLastError(error);
    return ok;
}

SETUPAPI BOOL WINAPI SetupCommitFileQueueW(HWND owner, HSPFILEQ handle, PSP_FILE_CALLBACK_W handler, PVOID context)
{
    FILE_QUEUE *q = SetupQueueOf(handle);
    if (!q)
        return FALSE;
    if (!handler) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return SetupCommit(q, handler, context, FALSE, handler);
}

SETUPAPI BOOL WINAPI SetupCommitFileQueueA(HWND owner, HSPFILEQ handle, PSP_FILE_CALLBACK_A handler, PVOID context)
{
    FILE_QUEUE *q = SetupQueueOf(handle);
    if (!q)
        return FALSE;
    if (!handler) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return SetupCommit(q, nullptr, context, TRUE, handler);
}

/* ------------------------------------------------------------------ the default handler */

typedef struct DEFAULT_CONTEXT {
    HWND Owner;
    HWND Progress;
    UINT Message;
} DEFAULT_CONTEXT;

SETUPAPI PVOID WINAPI SetupInitDefaultQueueCallback(HWND owner)
{
    return SetupInitDefaultQueueCallbackEx(owner, nullptr, 0, 0, nullptr);
}

SETUPAPI PVOID WINAPI SetupInitDefaultQueueCallbackEx(HWND owner, HWND progress, UINT message, DWORD reserved1, PVOID reserved2)
{
    DEFAULT_CONTEXT *c = SetupAlloc(sizeof(*c));
    if (c) {
        c->Owner = owner;
        c->Progress = progress;
        c->Message = message;
    }
    return c;
}

SETUPAPI VOID WINAPI SetupTermDefaultQueueCallback(PVOID context)
{
    SetupFree(context);
}

/* every operation is done, and whatever needs a person is refused. */
static UINT default_answer(UINT notification)
{
    switch (notification) {
    case SPFILENOTIFY_STARTDELETE:
    case SPFILENOTIFY_STARTRENAME:
    case SPFILENOTIFY_STARTCOPY:
        return FILEOP_DOIT;
    case SPFILENOTIFY_NEEDMEDIA:
        return FILEOP_SKIP;
    case SPFILENOTIFY_DELETEERROR:
    case SPFILENOTIFY_RENAMEERROR:
    case SPFILENOTIFY_COPYERROR:
        return FILEOP_ABORT;
    default:
        return NO_ERROR;
    }
}

SETUPAPI UINT WINAPI SetupDefaultQueueCallbackW(PVOID context, UINT notification, UINT_PTR param1, UINT_PTR param2)
{
    return default_answer(notification);
}

SETUPAPI UINT WINAPI SetupDefaultQueueCallbackA(PVOID context, UINT notification, UINT_PTR param1, UINT_PTR param2)
{
    return default_answer(notification);
}

/* ------------------------------------------------------------------ cabinets */

typedef struct EXTRACT {
    PVOID Handler;
    PVOID Context;
    BOOL Ansi;
    PCWSTR Cabinet;
    DWORD Error;
    BOOL Stopped;
    HANDLE File;
    WCHAR Target[MAX_PATH];
} EXTRACT;

static UINT call_handler(const EXTRACT *e, UINT note, UINT_PTR a, UINT_PTR b)
{
    return e->Ansi ? ((PSP_FILE_CALLBACK_A)e->Handler)(e->Context, note, a, b)
                   : ((PSP_FILE_CALLBACK_W)e->Handler)(e->Context, note, a, b);
}

typedef struct FILE_CONTEXT {
    HANDLE File;
    WCHAR Target[MAX_PATH];
    WORD Date, Time, Attributes;
} FILE_CONTEXT;

static void *cab_begin(void *state, const MIME_CAB_FILE *file)
{
    EXTRACT *e = state;
    if (e->Stopped)
        return nullptr;
    WCHAR name[MAX_PATH];
    UINT page = (file->Attributes & 0x80) ? CP_UTF8 : CP_ACP;
    MultiByteToWideChar(page, 0, file->Name, -1, name, MAX_PATH);
    UINT answer;
    FILE_CONTEXT *context = SetupAlloc(sizeof(*context));
    if (!context)
        return nullptr;
    if (e->Ansi) {
        FILE_IN_CABINET_INFO_A info;
        memset(&info, 0, sizeof(info));
        PSTR ansi = SetupToAnsi(name);
        info.NameInCabinet = ansi;
        info.FileSize = file->Size;
        info.DosDate = file->Date;
        info.DosTime = file->Time;
        info.DosAttribs = file->Attributes;
        PSTR cab = SetupToAnsi(e->Cabinet);
        answer = call_handler(e, SPFILENOTIFY_FILEINCABINET, (UINT_PTR)&info, (UINT_PTR)cab);
        MultiByteToWideChar(CP_ACP, 0, info.FullTargetName, -1, context->Target, MAX_PATH);
        SetupFree(ansi);
        SetupFree(cab);
    } else {
        FILE_IN_CABINET_INFO_W info;
        memset(&info, 0, sizeof(info));
        info.NameInCabinet = name;
        info.FileSize = file->Size;
        info.DosDate = file->Date;
        info.DosTime = file->Time;
        info.DosAttribs = file->Attributes;
        answer = call_handler(e, SPFILENOTIFY_FILEINCABINET, (UINT_PTR)&info, (UINT_PTR)e->Cabinet);
        wcscpy(context->Target, info.FullTargetName);
    }
    if (answer == FILEOP_ABORT) {
        e->Stopped = TRUE;
        e->Error = ERROR_CANCELLED;
        SetupFree(context);
        return nullptr;
    }
    if (answer != FILEOP_DOIT || !context->Target[0]) {
        SetupFree(context);
        return nullptr;
    }
    make_directories(context->Target);
    SetFileAttributesW(context->Target, FILE_ATTRIBUTE_NORMAL);
    context->File = CreateFileW(context->Target, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (context->File == INVALID_HANDLE_VALUE) {
        e->Error = GetLastError();
        e->Stopped = TRUE;
        SetupFree(context);
        return nullptr;
    }
    context->Date = file->Date;
    context->Time = file->Time;
    context->Attributes = file->Attributes;
    return context;
}

static int cab_write(void *state, void *file_context, const uint8_t *data, size_t length)
{
    EXTRACT *e = state;
    FILE_CONTEXT *c = file_context;
    DWORD done;
    if (!WriteFile(c->File, data, (DWORD)length, &done, nullptr) || done != length) {
        e->Error = GetLastError();
        e->Stopped = TRUE;
        return 1;
    }
    return 0;
}

static int cab_end(void *state, void *file_context, const MIME_CAB_FILE *file)
{
    EXTRACT *e = state;
    FILE_CONTEXT *c = file_context;
    FILETIME local, utc;
    if (DosDateTimeToFileTime(c->Date, c->Time, &local) && LocalFileTimeToFileTime(&local, &utc))
        SetFileTime(c->File, nullptr, nullptr, &utc);
    CloseHandle(c->File);
    DWORD attributes = c->Attributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ARCHIVE);
    if (attributes)
        SetFileAttributesW(c->Target, attributes);
    UINT answer;
    if (e->Ansi) {
        PSTR target = SetupToAnsi(c->Target), source = SetupToAnsi(e->Cabinet);
        FILEPATHS_A paths = {target, source, 0, 0};
        answer = call_handler(e, SPFILENOTIFY_FILEEXTRACTED, (UINT_PTR)&paths, 0);
        SetupFree(target);
        SetupFree(source);
    } else {
        FILEPATHS_W paths = {c->Target, e->Cabinet, 0, 0};
        answer = call_handler(e, SPFILENOTIFY_FILEEXTRACTED, (UINT_PTR)&paths, 0);
    }
    SetupFree(c);
    if (answer != NO_ERROR) {
        e->Error = answer;
        e->Stopped = TRUE;
        return 1;
    }
    return 0;
}

static BOOL iterate_cabinet(PCWSTR cabinet, PVOID handler, PVOID context, BOOL ansi)
{
    if (!cabinet || !handler) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    HANDLE file = CreateFileW(cabinet, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return FALSE;
    LARGE_INTEGER size;
    BYTE *data = nullptr;
    DWORD done = 0;
    if (!GetFileSizeEx(file, &size) || size.QuadPart > 0x7FFFFFFF || !(data = SetupAlloc((SIZE_T)size.QuadPart + 1)) ||
        !ReadFile(file, data, (DWORD)size.QuadPart, &done, nullptr) || done != size.QuadPart) {
        DWORD error = GetLastError();
        CloseHandle(file);
        SetupFree(data);
        SetLastError(error ? error : ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    CloseHandle(file);
    MIME_CAB *cab;
    int status = MimeCabOpen(&cab, data, (size_t)size.QuadPart, SetupAlloc, SetupFree);
    if (status != MIME_CAB_OK) {
        SetupFree(data);
        SetLastError(ERROR_INVALID_DATA);
        return FALSE;
    }
    EXTRACT e = {handler, context, ansi, cabinet, 0, FALSE, nullptr, L""};
    /* the cabinet notification: its path and the set it belongs to. */
    WCHAR path[MAX_PATH];
    wcscpy(path, cabinet);
    PWSTR slash = wcsrchr(path, '\\');
    PCWSTR name = slash ? slash + 1 : path;
    WCHAR directory[MAX_PATH];
    wcscpy(directory, path);
    if (slash)
        directory[slash - path + 1] = 0;
    else
        directory[0] = 0;
    uint16_t id, index, flags;
    MimeCabSet(cab, &id, &index, &flags);
    UINT answer;
    if (ansi) {
        PSTR a = SetupToAnsi(directory), b = SetupToAnsi(name);
        CABINET_INFO_A info = {a, b, "", id, index};
        answer = call_handler(&e, SPFILENOTIFY_CABINETINFO, (UINT_PTR)&info, 0);
        SetupFree(a);
        SetupFree(b);
    } else {
        CABINET_INFO_W info = {directory, name, L"", id, index};
        answer = call_handler(&e, SPFILENOTIFY_CABINETINFO, (UINT_PTR)&info, 0);
    }
    BOOL ok = answer == NO_ERROR;
    if (!ok)
        e.Error = answer;
    MIME_CAB_FILE_SINK sink = {cab_begin, cab_write, cab_end};
    if (ok) {
        status = MimeCabExtract(cab, &sink, &e);
        if (e.Stopped)
            ok = FALSE;
        else if (status == MIME_CAB_UNSUPPORTED) {
            ok = FALSE;
            e.Error = ERROR_NOT_SUPPORTED;
        } else if (status != MIME_CAB_OK) {
            ok = FALSE;
            e.Error = ERROR_INVALID_DATA;
        }
    }
    MimeCabClose(cab);
    SetupFree(data);
    if (!ok)
        SetLastError(e.Error ? e.Error : ERROR_CANCELLED);
    return ok;
}

SETUPAPI BOOL WINAPI SetupIterateCabinetW(PCWSTR cabinet, DWORD reserved, PSP_FILE_CALLBACK_W handler, PVOID context)
{
    return iterate_cabinet(cabinet, handler, context, FALSE);
}

SETUPAPI BOOL WINAPI SetupIterateCabinetA(PCSTR cabinet, DWORD reserved, PSP_FILE_CALLBACK_A handler, PVOID context)
{
    PWSTR wide = SetupToWide(cabinet);
    BOOL ok = wide ? iterate_cabinet(wide, handler, context, TRUE) : FALSE;
    SetupFree(wide);
    return ok;
}

/* --------------------------- queue queries, scan, indirect & prompts */

#define FILEOP_COPY_Q 0u
#define FILEOP_RENAME_Q 1u
#define FILEOP_DELETE_Q 2u
#define FILEOP_BACKUP_Q 3u

#define SPQ_SCAN_FILE_PRESENCE 0x00000001u
#define SPQ_SCAN_USE_CALLBACK 0x00000004u
#define SPQ_SCAN_USE_CALLBACKEX 0x00000008u
#define SPQ_SCAN_PRUNE_COPY_QUEUE 0x00000020u

#define DPROMPT_SUCCESS 0u
#define DPROMPT_CANCEL 1u
#define DPROMPT_SKIPFILE 2u

typedef struct _SP_FILE_COPY_PARAMS_W_EX {
  DWORD cbSize;
  HSPFILEQ QueueHandle;
  PCWSTR SourceRootPath;
  PCWSTR SourcePath;
  PCWSTR SourceFilename;
  PCWSTR SourceDescription;
  PCWSTR SourceTagfile;
  PCWSTR TargetDirectory;
  PCWSTR TargetFilename;
  DWORD CopyStyle;
  HINF LayoutInf;
  PCWSTR SecurityDescriptor;
} SP_FILE_COPY_PARAMS_W_EX;

typedef struct _SP_FILE_COPY_PARAMS_A_EX {
  DWORD cbSize;
  HSPFILEQ QueueHandle;
  PCSTR SourceRootPath;
  PCSTR SourcePath;
  PCSTR SourceFilename;
  PCSTR SourceDescription;
  PCSTR SourceTagfile;
  PCSTR TargetDirectory;
  PCSTR TargetFilename;
  DWORD CopyStyle;
  HINF LayoutInf;
  PCSTR SecurityDescriptor;
} SP_FILE_COPY_PARAMS_A_EX;

typedef struct _SP_BACKUP_QUEUE_PARAMS_W_EX {
  DWORD cbSize;
  WCHAR FullInfPath[MAX_PATH];
  INT FilenameOffset;
  WCHAR ReinstallInstance[MAX_PATH];
} SP_BACKUP_QUEUE_PARAMS_W_EX;

typedef struct _SP_BACKUP_QUEUE_PARAMS_A_EX {
  DWORD cbSize;
  CHAR FullInfPath[MAX_PATH];
  INT FilenameOffset;
  CHAR ReinstallInstance[MAX_PATH];
} SP_BACKUP_QUEUE_PARAMS_A_EX;

SETUPAPI BOOL WINAPI SetupCommitFileQueue(
  HWND owner,
  HSPFILEQ queue,
  PSP_FILE_CALLBACK_A handler,
  PVOID context
) {
  return SetupCommitFileQueueA(owner, queue, handler, context);
}

SETUPAPI UINT WINAPI SetupDefaultQueueCallback(
  PVOID context,
  UINT notification,
  UINT_PTR param1,
  UINT_PTR param2
) {
  return SetupDefaultQueueCallbackA(context, notification, param1, param2);
}

SETUPAPI BOOL WINAPI SetupGetFileQueueCount(
  HSPFILEQ queue,
  UINT subqueue,
  PUINT count
) {
  FILE_QUEUE *q = SetupQueueOf(queue);
  if (!q) {
    return FALSE;
  }

  if (!count) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  QUEUE_KIND wanted;
  if (subqueue == FILEOP_COPY_Q) {
    wanted = QUEUE_COPY;
  }
  else if (subqueue == FILEOP_RENAME_Q) {
    wanted = QUEUE_RENAME;
  }
  else if (subqueue == FILEOP_DELETE_Q) {
    wanted = QUEUE_DELETE;
  }
  else if (subqueue == FILEOP_BACKUP_Q) {
    *count = 0;
    return TRUE;
  }
  else {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  UINT total = 0;
  for (ULONG i = 0; i < q->Count; i++) {
    if (q->Items[i].Kind == wanted) {
      total++;
    }
  }

  *count = total;
  return TRUE;
}

SETUPAPI BOOL WINAPI SetupGetFileQueueFlags(HSPFILEQ queue, PDWORD flags)
{
  FILE_QUEUE *q = SetupQueueOf(queue);
  if (!q) {
    return FALSE;
  }

  if (!flags) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  *flags = q->Flags;
  return TRUE;
}

SETUPAPI BOOL WINAPI SetupSetFileQueueFlags(
  HSPFILEQ queue,
  DWORD mask,
  DWORD flags
) {
  FILE_QUEUE *q = SetupQueueOf(queue);
  if (!q) {
    return FALSE;
  }

  q->Flags = (q->Flags & ~mask) | (flags & mask);
  return TRUE;
}

SETUPAPI DWORD WINAPI pSetupGetQueueFlags(HSPFILEQ queue)
{
  FILE_QUEUE *q = SetupQueueOf(queue);
  return q ? q->Flags : 0;
}

SETUPAPI BOOL WINAPI pSetupSetQueueFlags(HSPFILEQ queue, DWORD flags)
{
  FILE_QUEUE *q = SetupQueueOf(queue);
  if (!q) {
    return FALSE;
  }

  q->Flags = flags;
  return TRUE;
}

SETUPAPI BOOL WINAPI SetupQueueCopyIndirectW(
  SP_FILE_COPY_PARAMS_W_EX *params
) {
  if (!params ||
      (params->cbSize != sizeof(SP_FILE_COPY_PARAMS_W_EX) &&
       params->cbSize != sizeof(SP_FILE_COPY_PARAMS_W_EX) - sizeof(PCWSTR))) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  return SetupQueueCopyW(
    params->QueueHandle,
    params->SourceRootPath,
    params->SourcePath,
    params->SourceFilename,
    params->SourceDescription,
    params->SourceTagfile,
    params->TargetDirectory,
    params->TargetFilename,
    params->CopyStyle
  );
}

SETUPAPI BOOL WINAPI SetupQueueCopyIndirectA(
  SP_FILE_COPY_PARAMS_A_EX *params
) {
  if (!params ||
      (params->cbSize != sizeof(SP_FILE_COPY_PARAMS_A_EX) &&
       params->cbSize != sizeof(SP_FILE_COPY_PARAMS_A_EX) - sizeof(PCSTR))) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  return SetupQueueCopyA(
    params->QueueHandle,
    params->SourceRootPath,
    params->SourcePath,
    params->SourceFilename,
    params->SourceDescription,
    params->SourceTagfile,
    params->TargetDirectory,
    params->TargetFilename,
    params->CopyStyle
  );
}

SETUPAPI BOOL WINAPI SetupQueueDefaultCopyW(
  HSPFILEQ queue,
  HINF inf,
  PCWSTR source_root,
  PCWSTR source_filename,
  PCWSTR target_filename,
  DWORD copy_style
) {
  if (!SetupQueueOf(queue) || !SetupInfOf(inf) || !source_filename) {
    if (GetLastError() == ERROR_SUCCESS) {
      SetLastError(ERROR_INVALID_PARAMETER);
    }

    return FALSE;
  }

  WCHAR target_dir[MAX_PATH] = {0};
  if (!SetupGetTargetPathW(
        inf, nullptr, nullptr, target_dir, RTL_NUMBER_OF(target_dir), nullptr
      )) {
    GetSystemDirectoryW(target_dir, RTL_NUMBER_OF(target_dir));
  }

  WCHAR src_sub[MAX_PATH] = {0};
  UINT src_id = 0;
  SetupGetSourceFileLocationW(
    inf, nullptr, source_filename, &src_id,
    src_sub, RTL_NUMBER_OF(src_sub), nullptr
  );

  return SetupQueueCopyW(
    queue, source_root, src_sub[0] ? src_sub : nullptr,
    source_filename, nullptr, nullptr,
    target_dir, target_filename ? target_filename : source_filename,
    copy_style
  );
}

SETUPAPI BOOL WINAPI SetupQueueDefaultCopyA(
  HSPFILEQ queue,
  HINF inf,
  PCSTR source_root,
  PCSTR source_filename,
  PCSTR target_filename,
  DWORD copy_style
) {
  WCHAR rbuf[260], sbuf[260], tbuf[260];
  PWSTR root_w = SetupAnsiToWideBuf(source_root, rbuf, RTL_NUMBER_OF(rbuf));
  PWSTR src_w = SetupAnsiToWideBuf(source_filename, sbuf, RTL_NUMBER_OF(sbuf));
  PWSTR dst_w = SetupAnsiToWideBuf(target_filename, tbuf, RTL_NUMBER_OF(tbuf));

  BOOL ok = SetupQueueDefaultCopyW(
    queue, inf, root_w, src_w, dst_w, copy_style
  );

  SetupFreeWideBuf(root_w, rbuf);
  SetupFreeWideBuf(src_w, sbuf);
  SetupFreeWideBuf(dst_w, tbuf);
  return ok;
}

static BOOL scan_queue_impl(
  HSPFILEQ queue,
  DWORD flags,
  HWND owner,
  PVOID callback,
  PVOID context,
  PDWORD result,
  BOOL ansi
) {
  (void)owner;
  FILE_QUEUE *q = SetupQueueOf(queue);
  if (!q) {
    return FALSE;
  }

  if (!result) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  DWORD existing = 0;
  DWORD total_copy = 0;

  for (ULONG i = 0; i < q->Count; i++) {
    QUEUE_ITEM *it = &q->Items[i];
    if (it->Kind != QUEUE_COPY) {
      continue;
    }

    total_copy++;
    WCHAR target[MAX_PATH * 2];
    if (it->TargetDirectory && it->TargetDirectory[0]) {
      _snwprintf(
        target, RTL_NUMBER_OF(target), L"%ls\\%ls",
        it->TargetDirectory, it->TargetName ? it->TargetName : it->SourceName
      );
    }
    else {
      SetupCopyText(
        target, it->TargetName ? it->TargetName : it->SourceName,
        RTL_NUMBER_OF(target)
      );
    }

    BOOL present = GetFileAttributesW(target) != INVALID_FILE_ATTRIBUTES;
    if (present) {
      existing++;
    }

    if (callback &&
        (flags & (SPQ_SCAN_USE_CALLBACK | SPQ_SCAN_USE_CALLBACKEX))) {
      UINT ret = NO_ERROR;
      if (flags & SPQ_SCAN_USE_CALLBACKEX) {
        if (ansi) {
          PSTR t_a = SetupToAnsi(target);
          FILEPATHS_A fp = {
              t_a, t_a, present ? NO_ERROR : ERROR_FILE_NOT_FOUND, 0};
          ret = ((PSP_FILE_CALLBACK_A)callback)(
            context, 0, (UINT_PTR)&fp, 0
          );
          SetupFree(t_a);
        }
        else {
          FILEPATHS_W fp = {
              target, target, present ? NO_ERROR : ERROR_FILE_NOT_FOUND, 0};
          ret = ((PSP_FILE_CALLBACK_W)callback)(
            context, 0, (UINT_PTR)&fp, 0
          );
        }
      }
      else {
        if (ansi) {
          PSTR t_a = SetupToAnsi(target);
          ret = ((PSP_FILE_CALLBACK_A)callback)(
            context, 0, (UINT_PTR)t_a, 0
          );
          SetupFree(t_a);
        }
        else {
          ret = ((PSP_FILE_CALLBACK_W)callback)(
            context, 0, (UINT_PTR)target, 0
          );
        }
      }

      if (ret != NO_ERROR) {
        SetLastError(ret);
        return FALSE;
      }
    }
  }

  if (flags & SPQ_SCAN_FILE_PRESENCE) {
    if (!total_copy || existing == total_copy) {
      *result = 1;
    }
    else if (existing > 0) {
      *result = 2;
    }
    else {
      *result = 0;
    }
  }
  else {
    *result = 0;
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupScanFileQueueW(
  HSPFILEQ queue,
  DWORD flags,
  HWND owner,
  PSP_FILE_CALLBACK_W callback,
  PVOID context,
  PDWORD result
) {
  return scan_queue_impl(queue, flags, owner, callback, context, result, FALSE);
}

SETUPAPI BOOL WINAPI SetupScanFileQueueA(
  HSPFILEQ queue,
  DWORD flags,
  HWND owner,
  PSP_FILE_CALLBACK_A callback,
  PVOID context,
  PDWORD result
) {
  return scan_queue_impl(queue, flags, owner, callback, context, result, TRUE);
}

SETUPAPI BOOL WINAPI SetupScanFileQueue(
  HSPFILEQ queue,
  DWORD flags,
  HWND owner,
  PSP_FILE_CALLBACK_A callback,
  PVOID context,
  PDWORD result
) {
  return SetupScanFileQueueA(queue, flags, owner, callback, context, result);
}

SETUPAPI BOOL WINAPI pSetupScanFileQueue(
  HSPFILEQ queue,
  DWORD flags,
  HWND owner,
  PSP_FILE_CALLBACK_W callback,
  PVOID context,
  PDWORD result,
  PVOID reserved1,
  PVOID reserved2,
  PVOID reserved3
) {
  (void)reserved1;
  (void)reserved2;
  (void)reserved3;
  return SetupScanFileQueueW(queue, flags, owner, callback, context, result);
}

SETUPAPI BOOL WINAPI SetupSetFileQueueAlternatePlatformW(
  HSPFILEQ queue,
  PVOID alt_platform,
  PCWSTR catalog_file
) {
  FILE_QUEUE *q = SetupQueueOf(queue);
  if (!q) {
    return FALSE;
  }

  (void)alt_platform;
  if (catalog_file) {
    SetupCopyText(
      q->AltPlatformRoot, catalog_file, RTL_NUMBER_OF(q->AltPlatformRoot)
    );
  }
  else {
    q->AltPlatformRoot[0] = 0;
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupSetFileQueueAlternatePlatformA(
  HSPFILEQ queue,
  PVOID alt_platform,
  PCSTR catalog_file
) {
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(catalog_file, buf, RTL_NUMBER_OF(buf));
  BOOL ok = SetupSetFileQueueAlternatePlatformW(queue, alt_platform, wide);
  SetupFreeWideBuf(wide, buf);
  return ok;
}

SETUPAPI BOOL WINAPI SetupPrepareQueueForRestoreW(
  HSPFILEQ queue,
  PCWSTR backup_path,
  DWORD flags
) {
  FILE_QUEUE *q = SetupQueueOf(queue);
  if (!q) {
    return FALSE;
  }

  if (!backup_path || !*backup_path) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  (void)flags;
  SetupCopyText(
    q->AltPlatformRoot, backup_path, RTL_NUMBER_OF(q->AltPlatformRoot)
  );
  return TRUE;
}

SETUPAPI BOOL WINAPI SetupPrepareQueueForRestoreA(
  HSPFILEQ queue,
  PCSTR backup_path,
  DWORD flags
) {
  WCHAR buf[260];
  PWSTR wide = SetupAnsiToWideBuf(backup_path, buf, RTL_NUMBER_OF(buf));
  BOOL ok = SetupPrepareQueueForRestoreW(queue, wide, flags);
  SetupFreeWideBuf(wide, buf);
  return ok;
}

SETUPAPI BOOL WINAPI SetupGetBackupInformationW(
  HSPFILEQ queue,
  SP_BACKUP_QUEUE_PARAMS_W_EX *params
) {
  FILE_QUEUE *q = SetupQueueOf(queue);
  if (!q) {
    return FALSE;
  }

  if (!params ||
      (params->cbSize != sizeof(SP_BACKUP_QUEUE_PARAMS_W_EX) &&
       params->cbSize !=
           sizeof(DWORD) + MAX_PATH * sizeof(WCHAR) + sizeof(INT))) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  SetupCopyText(
    params->FullInfPath, q->AltPlatformRoot, RTL_NUMBER_OF(params->FullInfPath)
  );
  PWSTR slash = wcsrchr(params->FullInfPath, L'\\');
  params->FilenameOffset = slash ? (INT)(slash - params->FullInfPath + 1) : 0;
  if (params->cbSize >= sizeof(SP_BACKUP_QUEUE_PARAMS_W_EX)) {
    params->ReinstallInstance[0] = 0;
  }

  return TRUE;
}

SETUPAPI BOOL WINAPI SetupGetBackupInformationA(
  HSPFILEQ queue,
  SP_BACKUP_QUEUE_PARAMS_A_EX *params
) {
  if (!params ||
      (params->cbSize != sizeof(SP_BACKUP_QUEUE_PARAMS_A_EX) &&
       params->cbSize != sizeof(DWORD) + MAX_PATH + sizeof(INT))) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  SP_BACKUP_QUEUE_PARAMS_W_EX wide = {0};
  wide.cbSize = sizeof(wide);
  if (!SetupGetBackupInformationW(queue, &wide)) {
    return FALSE;
  }

  WideCharToMultiByte(
    CP_ACP, 0, wide.FullInfPath, -1,
    params->FullInfPath, MAX_PATH, nullptr, nullptr
  );
  PSTR slash = strrchr(params->FullInfPath, '\\');
  params->FilenameOffset = slash ? (INT)(slash - params->FullInfPath + 1) : 0;
  if (params->cbSize >= sizeof(SP_BACKUP_QUEUE_PARAMS_A_EX)) {
    params->ReinstallInstance[0] = 0;
  }

  return TRUE;
}

SETUPAPI UINT WINAPI SetupPromptForDiskW(
  HWND owner,
  PCWSTR dialog_title,
  PCWSTR disk_name,
  PCWSTR path_to_source,
  PCWSTR file_sought,
  PCWSTR tag_file,
  DWORD disk_prompt_style,
  PWSTR path_buffer,
  DWORD path_buffer_size,
  PDWORD path_required_size
) {
  (void)owner;
  (void)dialog_title;
  (void)disk_name;
  (void)tag_file;
  (void)disk_prompt_style;

  if (!file_sought || !*file_sought) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return DPROMPT_CANCEL;
  }

  if (path_to_source && *path_to_source) {
    WCHAR full[MAX_PATH * 2];
    _snwprintf(
      full, RTL_NUMBER_OF(full), L"%ls\\%ls", path_to_source, file_sought
    );
    if (GetFileAttributesW(full) != INVALID_FILE_ATTRIBUTES) {
      DWORD need = (DWORD)wcslen(path_to_source) + 1;
      if (path_required_size) {
        *path_required_size = need;
      }

      if (path_buffer) {
        if (path_buffer_size < need) {
          SetLastError(ERROR_INSUFFICIENT_BUFFER);
          return DPROMPT_CANCEL;
        }

        memcpy(path_buffer, path_to_source, need * sizeof(WCHAR));
      }

      return DPROMPT_SUCCESS;
    }
  }

  SetLastError(ERROR_CANCELLED);
  return DPROMPT_CANCEL;
}

SETUPAPI UINT WINAPI SetupPromptForDiskA(
  HWND owner,
  PCSTR dialog_title,
  PCSTR disk_name,
  PCSTR path_to_source,
  PCSTR file_sought,
  PCSTR tag_file,
  DWORD disk_prompt_style,
  PSTR path_buffer,
  DWORD path_buffer_size,
  PDWORD path_required_size
) {
  WCHAR pbuf[260], fbuf[260];
  PWSTR path_w = SetupAnsiToWideBuf(path_to_source, pbuf, RTL_NUMBER_OF(pbuf));
  PWSTR file_w = SetupAnsiToWideBuf(file_sought, fbuf, RTL_NUMBER_OF(fbuf));
  WCHAR out_w[MAX_PATH] = {0};
  DWORD wreq = 0;

  UINT res = SetupPromptForDiskW(
    owner, nullptr, nullptr, path_w, file_w, nullptr,
    disk_prompt_style, out_w, RTL_NUMBER_OF(out_w), &wreq
  );
  SetupFreeWideBuf(path_w, pbuf);
  SetupFreeWideBuf(file_w, fbuf);
  (void)dialog_title;
  (void)disk_name;
  (void)tag_file;

  if (res == DPROMPT_SUCCESS) {
    int need = WideCharToMultiByte(
      CP_ACP, 0, out_w, -1, nullptr, 0, nullptr, nullptr
    );
    if (path_required_size) {
      *path_required_size = (DWORD)need;
    }

    if (path_buffer) {
      if (path_buffer_size < (DWORD)need) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return DPROMPT_CANCEL;
      }

      WideCharToMultiByte(
        CP_ACP, 0, out_w, -1, path_buffer, (int)path_buffer_size,
        nullptr, nullptr
      );
    }
  }

  return res;
}

SETUPAPI UINT WINAPI SetupCopyErrorW(
  HWND owner,
  PCWSTR title,
  PCWSTR disk_name,
  PCWSTR path_to_source,
  PCWSTR source_file,
  PCWSTR target_file,
  UINT win32_error,
  DWORD style,
  PWSTR path_buffer,
  DWORD path_buffer_size,
  PDWORD path_required_size
) {
  (void)owner;
  (void)title;
  (void)disk_name;
  (void)path_to_source;
  (void)source_file;
  (void)target_file;
  (void)style;
  (void)path_buffer;
  (void)path_buffer_size;
  (void)path_required_size;
  SetLastError(win32_error ? win32_error : ERROR_CANCELLED);
  return DPROMPT_CANCEL;
}

SETUPAPI UINT WINAPI SetupCopyErrorA(
  HWND owner,
  PCSTR title,
  PCSTR disk_name,
  PCSTR path_to_source,
  PCSTR source_file,
  PCSTR target_file,
  UINT win32_error,
  DWORD style,
  PSTR path_buffer,
  DWORD path_buffer_size,
  PDWORD path_required_size
) {
  (void)owner;
  (void)title;
  (void)disk_name;
  (void)path_to_source;
  (void)source_file;
  (void)target_file;
  (void)style;
  (void)path_buffer;
  (void)path_buffer_size;
  (void)path_required_size;
  SetLastError(win32_error ? win32_error : ERROR_CANCELLED);
  return DPROMPT_CANCEL;
}

SETUPAPI UINT WINAPI SetupDeleteErrorW(
  HWND owner,
  PCWSTR title,
  PCWSTR file,
  UINT win32_error,
  DWORD style
) {
  (void)owner;
  (void)title;
  (void)file;
  (void)style;
  SetLastError(win32_error ? win32_error : ERROR_CANCELLED);
  return DPROMPT_CANCEL;
}

SETUPAPI UINT WINAPI SetupDeleteErrorA(
  HWND owner,
  PCSTR title,
  PCSTR file,
  UINT win32_error,
  DWORD style
) {
  (void)owner;
  (void)title;
  (void)file;
  (void)style;
  SetLastError(win32_error ? win32_error : ERROR_CANCELLED);
  return DPROMPT_CANCEL;
}

SETUPAPI UINT WINAPI SetupRenameErrorW(
  HWND owner,
  PCWSTR title,
  PCWSTR source_file,
  PCWSTR target_file,
  UINT win32_error,
  DWORD style
) {
  (void)owner;
  (void)title;
  (void)source_file;
  (void)target_file;
  (void)style;
  SetLastError(win32_error ? win32_error : ERROR_CANCELLED);
  return DPROMPT_CANCEL;
}

SETUPAPI UINT WINAPI SetupRenameErrorA(
  HWND owner,
  PCSTR title,
  PCSTR source_file,
  PCSTR target_file,
  UINT win32_error,
  DWORD style
) {
  (void)owner;
  (void)title;
  (void)source_file;
  (void)target_file;
  (void)style;
  SetLastError(win32_error ? win32_error : ERROR_CANCELLED);
  return DPROMPT_CANCEL;
}

SETUPAPI UINT WINAPI SetupBackupErrorW(
  HWND owner,
  PCWSTR title,
  PCWSTR source_file,
  PCWSTR target_file,
  UINT win32_error,
  DWORD style
) {
  (void)owner;
  (void)title;
  (void)source_file;
  (void)target_file;
  (void)style;
  SetLastError(win32_error ? win32_error : ERROR_CANCELLED);
  return DPROMPT_CANCEL;
}

SETUPAPI UINT WINAPI SetupBackupErrorA(
  HWND owner,
  PCSTR title,
  PCSTR source_file,
  PCSTR target_file,
  UINT win32_error,
  DWORD style
) {
  (void)owner;
  (void)title;
  (void)source_file;
  (void)target_file;
  (void)style;
  SetLastError(win32_error ? win32_error : ERROR_CANCELLED);
  return DPROMPT_CANCEL;
}
