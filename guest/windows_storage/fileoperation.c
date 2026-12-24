/*
 * IFileOperation queues work for PerformOperations and notifies progress sinks in order. it uses the SHFileOperation
 * tree helpers without a progress dialog or recycle bin.
 */
#include "windows_storage_private.h"
#include <mime/win32/oleidl.h>
#include <mime/win32/shobjidl_ui.h>

typedef struct _WS_SHQUERYRBINFO {
  DWORD cbSize;
  LONGLONG i64Size;
  LONGLONG i64NumItems;
} WS_SHQUERYRBINFO;

SHSTDAPI HRESULT WINAPI SHQueryRecycleBinW(
  LPCWSTR root, WS_SHQUERYRBINFO *info);
SHSTDAPI HRESULT WINAPI SHGetNameFromIDList(
  PCIDLIST_ABSOLUTE pidl, SIGDN sigdn, PWSTR *name);

static const GUID BHID_DataObject_ws = {
  0xb8c0bd9f, 0xed24, 0x455c, {0x83, 0xe6, 0xd5, 0x39, 0x0c, 0x4f, 0xe8, 0xc4}};

#define MAX_SINKS 8

static void *HeapAllocBytes(SIZE_T size)
{
    return HeapAlloc(GetProcessHeap(), 0, size);
}

static void *HeapAllocZero(SIZE_T size)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
}

static void HeapFreeBlock(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

static LPWSTR Duplicate(LPCWSTR text)
{
    SIZE_T bytes = (wcslen(text) + 1) * sizeof(WCHAR);
    LPWSTR copy = HeapAllocBytes(bytes);
    if (copy)
        memcpy(copy, text, bytes);
    return copy;
}

/* the trees, over SHFileOperation. */

/* a double terminated list of one name. */
static BOOL one_name(WCHAR *out, SIZE_T chars, LPCWSTR path)
{
    SIZE_T n = wcslen(path);
    if (n + 2 > chars)
        return FALSE;
    memcpy(out, path, n * sizeof(WCHAR));
    out[n] = out[n + 1] = 0;
    return TRUE;
}

static DWORD delete_tree(LPCWSTR path)
{
    DWORD attributes = GetFileAttributesW(path);
    if (attributes == INVALID_FILE_ATTRIBUTES)
        return GetLastError();
    if (attributes & FILE_ATTRIBUTE_READONLY)
        SetFileAttributesW(path, attributes & ~FILE_ATTRIBUTE_READONLY);
    if (!(attributes & FILE_ATTRIBUTE_DIRECTORY))
        return DeleteFileW(path) ? ERROR_SUCCESS : GetLastError();
    WCHAR from[MAX_PATH * 4];
    if (!one_name(from, RTL_NUMBER_OF(from), path))
        return ERROR_FILENAME_EXCED_RANGE;
    SHFILEOPSTRUCTW op = {nullptr, FO_DELETE, from, nullptr, FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI};
    return (DWORD)SHFileOperationW(&op);
}

static DWORD copy_tree(LPCWSTR source, LPCWSTR target, BOOL replace)
{
    DWORD attributes = GetFileAttributesW(source);
    if (attributes == INVALID_FILE_ATTRIBUTES)
        return GetLastError();
    if (!(attributes & FILE_ATTRIBUTE_DIRECTORY))
        return CopyFileW(source, target, !replace) ? ERROR_SUCCESS : GetLastError();
    WCHAR from[MAX_PATH * 4], to[MAX_PATH * 4];
    if (!one_name(from, RTL_NUMBER_OF(from), source) || !one_name(to, RTL_NUMBER_OF(to), target))
        return ERROR_FILENAME_EXCED_RANGE;
    SHFILEOPSTRUCTW op = {nullptr, FO_COPY, from, to, FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI};
    return (DWORD)SHFileOperationW(&op);
}

static DWORD move_tree(LPCWSTR source, LPCWSTR target, BOOL replace)
{
    if (MoveFileExW(source, target, replace ? MOVEFILE_REPLACE_EXISTING : 0))
        return ERROR_SUCCESS;
    DWORD error = GetLastError();
    if (error != ERROR_NOT_SAME_DEVICE)
        return error;
    error = copy_tree(source, target, replace);
    return error ? error : delete_tree(source);
}
#define LONG_PATH (MAX_PATH * 4)

#ifndef E_ABORT
#define E_ABORT ((HRESULT)0x80004004L)
#endif

typedef enum _OP_KIND {
    OP_RENAME,
    OP_MOVE,
    OP_COPY,
    OP_DELETE,
    OP_NEW,
} OP_KIND;

typedef struct _FO_OP {
    OP_KIND Kind;
    IShellItem *Item;   /* the source, or for a new item the folder that gets it. */
    IShellItem *Folder; /* the destination folder of a move or a copy. */
    LPWSTR Name;        /* the new name, NULL to keep the source's. */
    LPWSTR Template;
    DWORD Attributes;
    IFileOperationProgressSink *Sink;
} FO_OP;

typedef struct _FILE_OPERATION {
    IFileOperation Interface;
    LONG Refs;
    DWORD Flags;
    HWND Owner;
    LPWSTR Message;
    IFileOperationProgressSink *Sinks[MAX_SINKS];
    DWORD Cookies[MAX_SINKS];
    DWORD NextCookie;
    FO_OP *Ops;
    ULONG Count, Capacity;
    BOOL Aborted;
    BOOL Running;
} FILE_OPERATION;

static FILE_OPERATION *from_interface(IFileOperation *This)
{
    return (FILE_OPERATION *)This;
}

static HRESULT STDMETHODCALLTYPE fo_query_interface(IFileOperation *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (!IsEqualIID(riid, &IID_IUnknown) && !IsEqualIID(riid, &IID_IFileOperation))
        return E_NOINTERFACE;
    *object = This;
    InterlockedIncrement(&from_interface(This)->Refs);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE fo_add_ref(IFileOperation *This)
{
    return (ULONG)InterlockedIncrement(&from_interface(This)->Refs);
}

static void free_op(FO_OP *op)
{
    if (op->Item)
        op->Item->lpVtbl->Release(op->Item);
    if (op->Folder)
        op->Folder->lpVtbl->Release(op->Folder);
    if (op->Sink)
        op->Sink->lpVtbl->Release(op->Sink);
    HeapFreeBlock(op->Name);
    HeapFreeBlock(op->Template);
}

static ULONG STDMETHODCALLTYPE fo_release(IFileOperation *This)
{
    FILE_OPERATION *f = from_interface(This);
    ULONG refs = (ULONG)InterlockedDecrement(&f->Refs);
    if (refs)
        return refs;
    for (ULONG i = 0; i < f->Count; i++)
        free_op(&f->Ops[i]);
    for (int i = 0; i < MAX_SINKS; i++)
        if (f->Sinks[i])
            f->Sinks[i]->lpVtbl->Release(f->Sinks[i]);
    HeapFreeBlock(f->Ops);
    HeapFreeBlock(f->Message);
    HeapFreeBlock(f);
    return 0;
}

/* notify sinks in registration order, then the per-call sink. */
static HRESULT STDMETHODCALLTYPE fo_advise(IFileOperation *This, IFileOperationProgressSink *sink, DWORD *cookie)
{
    FILE_OPERATION *f = from_interface(This);
    if (!sink || !cookie)
        return E_INVALIDARG;
    for (int i = 0; i < MAX_SINKS; i++) {
        if (f->Sinks[i])
            continue;
        sink->lpVtbl->AddRef(sink);
        f->Sinks[i] = sink;
        f->Cookies[i] = *cookie = ++f->NextCookie;
        return S_OK;
    }
    return E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE fo_unadvise(IFileOperation *This, DWORD cookie)
{
    FILE_OPERATION *f = from_interface(This);
    for (int i = 0; i < MAX_SINKS; i++) {
        if (f->Sinks[i] && f->Cookies[i] == cookie) {
            f->Sinks[i]->lpVtbl->Release(f->Sinks[i]);
            f->Sinks[i] = nullptr;
            return S_OK;
        }
    }
    return E_INVALIDARG;
}

static HRESULT STDMETHODCALLTYPE fo_set_flags(IFileOperation *This, DWORD flags)
{
    from_interface(This)->Flags = flags;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE fo_set_message(IFileOperation *This, LPCWSTR message)
{
    FILE_OPERATION *f = from_interface(This);
    LPWSTR copy = message ? Duplicate(message) : nullptr;
    if (message && !copy)
        return E_OUTOFMEMORY;
    HeapFreeBlock(f->Message);
    f->Message = copy;
    return S_OK;
}

/* there is no progress dialog to hand an object to. */
static HRESULT STDMETHODCALLTYPE fo_set_dialog(IFileOperation *This, IOperationsProgressDialog *dialog)
{
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE fo_set_properties(IFileOperation *This, IPropertyChangeArray *properties)
{
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE fo_set_owner(IFileOperation *This, HWND owner)
{
    from_interface(This)->Owner = owner;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE fo_apply_properties(IFileOperation *This, IShellItem *item)
{
    return item ? S_OK : E_INVALIDARG;
}

static HRESULT STDMETHODCALLTYPE fo_apply_properties_items(IFileOperation *This, IUnknown *items)
{
    return items ? S_OK : E_INVALIDARG;
}

/* queues an operation, which keeps its own references. */
static HRESULT queue(FILE_OPERATION *f, OP_KIND kind, IShellItem *item, IShellItem *folder, LPCWSTR name,
                     LPCWSTR template_name, DWORD attributes, IFileOperationProgressSink *sink)
{
    if (f->Running)
        return E_UNEXPECTED;
    if (f->Count == f->Capacity) {
        ULONG capacity = f->Capacity ? f->Capacity * 2 : 4;
        FO_OP *ops = HeapAllocBytes(capacity * sizeof(*ops));
        if (!ops)
            return E_OUTOFMEMORY;
        if (f->Count)
            memcpy(ops, f->Ops, f->Count * sizeof(*ops));
        HeapFreeBlock(f->Ops);
        f->Ops = ops;
        f->Capacity = capacity;
    }
    FO_OP op = {kind, item, folder, nullptr, nullptr, attributes, sink};
    if (name && !(op.Name = Duplicate(name)))
        return E_OUTOFMEMORY;
    if (template_name && !(op.Template = Duplicate(template_name))) {
        HeapFreeBlock(op.Name);
        return E_OUTOFMEMORY;
    }
    if (item)
        item->lpVtbl->AddRef(item);
    if (folder)
        folder->lpVtbl->AddRef(folder);
    if (sink)
        sink->lpVtbl->AddRef(sink);
    f->Ops[f->Count++] = op;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE fo_rename_item(IFileOperation *This, IShellItem *item, LPCWSTR name,
                                                IFileOperationProgressSink *sink)
{
    if (!item || !name || !name[0])
        return E_INVALIDARG;
    return queue(from_interface(This), OP_RENAME, item, nullptr, name, nullptr, 0, sink);
}

static HRESULT STDMETHODCALLTYPE fo_move_item(IFileOperation *This, IShellItem *item, IShellItem *folder,
                                              LPCWSTR name, IFileOperationProgressSink *sink)
{
    if (!item || !folder)
        return E_INVALIDARG;
    return queue(from_interface(This), OP_MOVE, item, folder, name, nullptr, 0, sink);
}

static HRESULT STDMETHODCALLTYPE fo_copy_item(IFileOperation *This, IShellItem *item, IShellItem *folder,
                                              LPCWSTR name, IFileOperationProgressSink *sink)
{
    if (!item || !folder)
        return E_INVALIDARG;
    return queue(from_interface(This), OP_COPY, item, folder, name, nullptr, 0, sink);
}

static HRESULT STDMETHODCALLTYPE fo_delete_item(IFileOperation *This, IShellItem *item,
                                                IFileOperationProgressSink *sink)
{
    if (!item)
        return E_INVALIDARG;
    return queue(from_interface(This), OP_DELETE, item, nullptr, nullptr, nullptr, 0, sink);
}

static HRESULT STDMETHODCALLTYPE fo_new_item(IFileOperation *This, IShellItem *folder, DWORD attributes, LPCWSTR name,
                                             LPCWSTR template_name, IFileOperationProgressSink *sink)
{
    if (!folder || !name || !name[0])
        return E_INVALIDARG;
    return queue(from_interface(This), OP_NEW, folder, nullptr, name, template_name, attributes, sink);
}

/* queue arrays item by item through the single-item method. */
static HRESULT queue_each(FILE_OPERATION *f, IUnknown *items, OP_KIND kind, IShellItem *folder, LPCWSTR name)
{
    if (!items)
        return E_INVALIDARG;
    IShellItemArray *array;
    if (FAILED(items->lpVtbl->QueryInterface(items, &IID_IShellItemArray, (void **)&array))) {
        IShellItem *item;
        if (FAILED(items->lpVtbl->QueryInterface(items, &IID_IShellItem, (void **)&item)))
            return E_NOINTERFACE;
        HRESULT hr = queue(f, kind, item, folder, name, nullptr, 0, nullptr);
        item->lpVtbl->Release(item);
        return hr;
    }
    DWORD count = 0;
    HRESULT hr = array->lpVtbl->GetCount(array, &count);
    for (DWORD i = 0; SUCCEEDED(hr) && i < count; i++) {
        IShellItem *item;
        hr = array->lpVtbl->GetItemAt(array, i, &item);
        if (FAILED(hr))
            break;
        hr = queue(f, kind, item, folder, name, nullptr, 0, nullptr);
        item->lpVtbl->Release(item);
    }
    array->lpVtbl->Release(array);
    return hr;
}

static HRESULT STDMETHODCALLTYPE fo_rename_items(IFileOperation *This, IUnknown *items, LPCWSTR name)
{
    if (!name || !name[0])
        return E_INVALIDARG;
    return queue_each(from_interface(This), items, OP_RENAME, nullptr, name);
}

static HRESULT STDMETHODCALLTYPE fo_move_items(IFileOperation *This, IUnknown *items, IShellItem *folder)
{
    return folder ? queue_each(from_interface(This), items, OP_MOVE, folder, nullptr) : E_INVALIDARG;
}

static HRESULT STDMETHODCALLTYPE fo_copy_items(IFileOperation *This, IUnknown *items, IShellItem *folder)
{
    return folder ? queue_each(from_interface(This), items, OP_COPY, folder, nullptr) : E_INVALIDARG;
}

static HRESULT STDMETHODCALLTYPE fo_delete_items(IFileOperation *This, IUnknown *items)
{
    return queue_each(from_interface(This), items, OP_DELETE, nullptr, nullptr);
}

/* performing. */

static HRESULT path_of(IShellItem *item, WCHAR *path)
{
    LPWSTR text = nullptr;
    HRESULT hr = item->lpVtbl->GetDisplayName(item, SIGDN_FILESYSPATH, &text);
    if (FAILED(hr))
        return hr;
    if (wcslen(text) >= LONG_PATH) {
        HeapFreeBlock(text);
        return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
    }
    wcscpy(path, text);
    HeapFreeBlock(text);
    return S_OK;
}

static HRESULT error_hr(DWORD error)
{
    return error ? HRESULT_FROM_WIN32(error) : S_OK;
}

static LPCWSTR base_name(LPCWSTR path)
{
    LPCWSTR slash = wcsrchr(path, L'\\');
    return slash ? slash + 1 : path;
}

/* choose an unused copy name such as "name (2).ext" or "name (3).ext". */
static BOOL unique_path(WCHAR *path)
{
    WCHAR base[LONG_PATH];
    wcscpy(base, path);
    LPWSTR dot = wcsrchr(base, L'.');
    LPWSTR slash = wcsrchr(base, L'\\');
    WCHAR extension[MAX_PATH] = L"";
    if (dot && (!slash || dot > slash)) {
        wcscpy(extension, dot);
        *dot = 0;
    }
    for (int i = 2; i < 1000; i++) {
        if (wcslen(base) + wcslen(extension) + 8 >= LONG_PATH)
            return FALSE;
        _snwprintf(path, LONG_PATH, L"%ls (%d)%ls", base, i, extension);
        path[LONG_PATH - 1] = 0;
        if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
            return TRUE;
    }
    return FALSE;
}

/* combine the destination folder with the supplied name or source name. */
static HRESULT target_path(const FO_OP *op, WCHAR *source, WCHAR *target)
{
    WCHAR folder[LONG_PATH];
    HRESULT hr = path_of(op->Folder, folder);
    if (FAILED(hr))
        return hr;
    LPCWSTR name = op->Name && op->Name[0] ? op->Name : base_name(source);
    SIZE_T length = wcslen(folder);
    if (length + wcslen(name) + 2 >= LONG_PATH)
        return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
    wcscpy(target, folder);
    if (length && target[length - 1] != L'\\')
        target[length++] = L'\\';
    wcscpy(target + length, name);
    return S_OK;
}

static IShellItem *item_of(LPCWSTR path)
{
    IShellItem *item = nullptr;
    if (FAILED(SHCreateItemFromParsingName(path, nullptr, &IID_IShellItem, (void **)&item)))
        return nullptr;
    return item;
}

typedef struct _TELL {
    IFileOperationProgressSink *List[MAX_SINKS + 1];
    int Count;
} TELL;

static void gather(FILE_OPERATION *f, const FO_OP *op, TELL *t)
{
    t->Count = 0;
    for (int i = 0; i < MAX_SINKS; i++) {
        if (f->Sinks[i]) {
            f->Sinks[i]->lpVtbl->AddRef(f->Sinks[i]);
            t->List[t->Count++] = f->Sinks[i];
        }
    }
    if (op && op->Sink) {
        op->Sink->lpVtbl->AddRef(op->Sink);
        t->List[t->Count++] = op->Sink;
    }
}

static void gather_release(TELL *t)
{
    for (int i = 0; i < t->Count; i++)
        t->List[i]->lpVtbl->Release(t->List[i]);
    t->Count = 0;
}

/* stop at the first failed Pre callback; E_NOTIMPL is not a refusal. */
static HRESULT pre_result(HRESULT hr)
{
    return hr == E_NOTIMPL ? S_OK : hr;
}

static HRESULT run_one(FILE_OPERATION *f, FO_OP *op)
{
    TELL tell;
    gather(f, op, &tell);
    HRESULT hr = S_OK, result = S_OK;
    WCHAR source[LONG_PATH], target[LONG_PATH];
    IShellItem *created = nullptr;
    BOOL replace = (f->Flags & FOF_NOCONFIRMATION) != 0;
    DWORD tsf = (f->Flags & FOF_RENAMEONCOLLISION) ? TSF_RENAME_EXIST : (replace ? TSF_OVERWRITE_EXIST : 0);
    if (f->Flags & FOF_NOCOPYSECURITYATTRIBS)
        tsf |= TSF_NO_SECURITY;

    switch (op->Kind) {
    case OP_RENAME:
    case OP_MOVE:
    case OP_COPY:
    case OP_DELETE:
        hr = path_of(op->Item, source);
        break;
    case OP_NEW:
        hr = path_of(op->Item, target);
        break;
    }
    for (int i = 0; SUCCEEDED(hr) && i < tell.Count; i++) {
        IFileOperationProgressSink *s = tell.List[i];
        switch (op->Kind) {
        case OP_RENAME:
            hr = pre_result(s->lpVtbl->PreRenameItem(s, tsf, op->Item, op->Name));
            break;
        case OP_MOVE:
            hr = pre_result(s->lpVtbl->PreMoveItem(s, tsf, op->Item, op->Folder, op->Name));
            break;
        case OP_COPY:
            hr = pre_result(s->lpVtbl->PreCopyItem(s, tsf, op->Item, op->Folder, op->Name));
            break;
        case OP_DELETE:
            hr = pre_result(s->lpVtbl->PreDeleteItem(s, tsf, op->Item));
            break;
        case OP_NEW:
            hr = pre_result(s->lpVtbl->PreNewItem(s, tsf, op->Item, op->Name));
            break;
        }
    }
    if (FAILED(hr)) {
        /* a sink refusal counts as user cancellation. */
        gather_release(&tell);
        f->Aborted = TRUE;
        return hr;
    }

    DWORD error = ERROR_SUCCESS;
    LPCWSTR new_name = op->Name;
    switch (op->Kind) {
    case OP_RENAME: {
        WCHAR folder[LONG_PATH];
        wcscpy(folder, source);
        LPWSTR slash = wcsrchr(folder, L'\\');
        if (slash)
            slash[1] = 0;
        if (wcslen(folder) + wcslen(op->Name) >= LONG_PATH) {
            error = ERROR_FILENAME_EXCED_RANGE;
            break;
        }
        wcscpy(target, folder);
        wcscat(target, op->Name);
        if (_wcsicmp(source, target) && GetFileAttributesW(target) != INVALID_FILE_ATTRIBUTES)
            error = ERROR_ALREADY_EXISTS;
        else
            error = MoveFileW(source, target) ? ERROR_SUCCESS : GetLastError();
        break;
    }
    case OP_MOVE:
    case OP_COPY:
        hr = target_path(op, source, target);
        if (FAILED(hr)) {
            error = HRESULT_CODE(hr);
            break;
        }
        if (GetFileAttributesW(source) == INVALID_FILE_ATTRIBUTES) {
            error = GetLastError();
            break;
        }
        if (!_wcsicmp(source, target)) {
            /* copying onto itself may choose a new name; moving onto itself is a no-op. */
            if (op->Kind == OP_MOVE)
                break;
            if (!(f->Flags & FOF_RENAMEONCOLLISION)) {
                error = ERROR_ALREADY_EXISTS;
                break;
            }
        }
        if (GetFileAttributesW(target) != INVALID_FILE_ATTRIBUTES) {
            if (f->Flags & FOF_RENAMEONCOLLISION) {
                if (!unique_path(target))
                    error = ERROR_ALREADY_EXISTS;
            } else if (!replace) {
                error = ERROR_ALREADY_EXISTS;
            }
        }
        if (!error)
            error = op->Kind == OP_MOVE ? move_tree(source, target, replace) : copy_tree(source, target, replace);
        break;
    case OP_DELETE:
        error = delete_tree(source);
        break;
    case OP_NEW: {
        SIZE_T length = wcslen(target);
        if (length + wcslen(new_name) + 2 >= LONG_PATH) {
            error = ERROR_FILENAME_EXCED_RANGE;
            break;
        }
        if (length && target[length - 1] != L'\\')
            target[length++] = L'\\';
        wcscpy(target + length, new_name);
        if (GetFileAttributesW(target) != INVALID_FILE_ATTRIBUTES) {
            error = ERROR_ALREADY_EXISTS;
        } else if (op->Attributes & FILE_ATTRIBUTE_DIRECTORY) {
            error = CreateDirectoryW(target, nullptr) ? ERROR_SUCCESS : GetLastError();
        } else {
            DWORD attributes = op->Attributes & ~FILE_ATTRIBUTE_DIRECTORY;
            HANDLE file = CreateFileW(target, GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                      attributes ? attributes : FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
                error = GetLastError();
            else
                CloseHandle(file);
        }
        break;
    }
    }
    result = error_hr(error);
    if (!error && op->Kind != OP_DELETE)
        created = item_of(target);

    for (int i = 0; i < tell.Count; i++) {
        IFileOperationProgressSink *s = tell.List[i];
        switch (op->Kind) {
        case OP_RENAME:
            s->lpVtbl->PostRenameItem(s, tsf, op->Item, op->Name, result, created);
            break;
        case OP_MOVE:
            s->lpVtbl->PostMoveItem(s, tsf, op->Item, op->Folder, op->Name, result, created);
            break;
        case OP_COPY:
            s->lpVtbl->PostCopyItem(s, tsf, op->Item, op->Folder, op->Name, result, created);
            break;
        case OP_DELETE:
            s->lpVtbl->PostDeleteItem(s, tsf, op->Item, result, nullptr);
            break;
        case OP_NEW:
            s->lpVtbl->PostNewItem(s, tsf, op->Item, op->Name, op->Template, op->Attributes, result, created);
            break;
        }
    }
    if (created)
        created->lpVtbl->Release(created);
    gather_release(&tell);
    return result;
}

/*
 * run in queue order between StartOperations and FinishOperations. report per-operation errors to sinks;
 * PerformOperations fails only if it cannot run. FOFX_EARLYFAILURE stops at the first failed operation, which is
 * passed to FinishOperations.
 */
static HRESULT STDMETHODCALLTYPE fo_perform(IFileOperation *This)
{
    FILE_OPERATION *f = from_interface(This);
    if (f->Running)
        return E_UNEXPECTED;
    f->Running = TRUE;
    f->Aborted = FALSE;
    FO_OP *ops = f->Ops;
    ULONG count = f->Count;
    f->Ops = nullptr;
    f->Count = f->Capacity = 0;
    This->lpVtbl->AddRef(This);
    TELL tell;
    gather(f, nullptr, &tell);
    for (int i = 0; i < tell.Count; i++)
        tell.List[i]->lpVtbl->StartOperations(tell.List[i]);
    HRESULT first = S_OK;
    for (ULONG i = 0; i < count; i++) {
        HRESULT hr = first != S_OK && (f->Flags & FOFX_EARLYFAILURE) ? E_ABORT : run_one(f, &ops[i]);
        if (FAILED(hr) && first == S_OK)
            first = hr;
        if (hr == E_ABORT)
            f->Aborted = TRUE;
        for (int k = 0; k < tell.Count; k++)
            tell.List[k]->lpVtbl->UpdateProgress(tell.List[k], count, i + 1);
    }
    for (int i = 0; i < tell.Count; i++)
        tell.List[i]->lpVtbl->FinishOperations(tell.List[i], first);
    gather_release(&tell);
    for (ULONG i = 0; i < count; i++)
        free_op(&ops[i]);
    HeapFreeBlock(ops);
    f->Running = FALSE;
    This->lpVtbl->Release(This);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE fo_get_aborted(IFileOperation *This, BOOL *aborted)
{
    if (!aborted)
        return E_INVALIDARG;
    *aborted = from_interface(This)->Aborted;
    return S_OK;
}

static const IFileOperationVtbl g_operation_vtbl = {
    fo_query_interface, fo_add_ref,    fo_release,         fo_advise,      fo_unadvise,
    fo_set_flags,       fo_set_message, fo_set_dialog,      fo_set_properties, fo_set_owner,
    fo_apply_properties, fo_apply_properties_items, fo_rename_item, fo_rename_items, fo_move_item,
    fo_move_items,      fo_copy_item,  fo_copy_items,      fo_delete_item, fo_delete_items,
    fo_new_item,        fo_perform,    fo_get_aborted,
};

HRESULT FileOperationCreate(IUnknown *outer, REFIID riid, void **object)
{
    if (outer)
        return CLASS_E_NOAGGREGATION;
    FILE_OPERATION *f = HeapAllocZero(sizeof(*f));
    if (!f)
        return E_OUTOFMEMORY;
    f->Interface.lpVtbl = &g_operation_vtbl;
    f->Refs = 1;
    HRESULT hr = fo_query_interface(&f->Interface, riid, object);
    fo_release(&f->Interface);
    return hr;
}

/* Path, file, volume and recycle bin helpers. */
DECLSPEC_EXPORT BOOL WINAPI Win32RemoveDirectory(PCWSTR path)
{
  if (!path || !path[0]) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  BOOL ok = RemoveDirectoryW(path);
  if (ok) {
    SHChangeNotify(0x00000010L, 0x0005, path, nullptr);
  }
  return ok;
}

DECLSPEC_EXPORT HRESULT WINAPI GetFindDataForPath(
  PCWSTR path, DWORD flags, WIN32_FIND_DATAW *fd)
{
  if (!path || !path[0] || !fd) {
    return E_INVALIDARG;
  }
  memset(fd, 0, sizeof(*fd));
  HANDLE h = FindFirstFileW(path, fd);
  if (h == INVALID_HANDLE_VALUE) {
    return HRESULT_FROM_WIN32(GetLastError());
  }
  FindClose(h);
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI GetFindDataFromFileInformationByHandle(
  HANDLE file, PCWSTR name, WIN32_FIND_DATAW *fd)
{
  if (!file || file == INVALID_HANDLE_VALUE || !fd) {
    return E_INVALIDARG;
  }
  memset(fd, 0, sizeof(*fd));
  BY_HANDLE_FILE_INFORMATION info;
  if (!GetFileInformationByHandle(file, &info)) {
    return HRESULT_FROM_WIN32(GetLastError());
  }
  fd->dwFileAttributes = info.dwFileAttributes;
  fd->ftCreationTime = info.ftCreationTime;
  fd->ftLastAccessTime = info.ftLastAccessTime;
  fd->ftLastWriteTime = info.ftLastWriteTime;
  fd->nFileSizeHigh = info.nFileSizeHigh;
  fd->nFileSizeLow = info.nFileSizeLow;
  if (name) {
    lstrcpynW(fd->cFileName, PathFindFileNameW(name), MAX_PATH);
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI GetFileSizeOnDisk(PCWSTR path, ULONGLONG *size)
{
  if (!size) {
    return E_POINTER;
  }
  *size = 0;
  if (!path || !path[0]) {
    return E_INVALIDARG;
  }
  DWORD high = 0;
  DWORD low = GetCompressedFileSizeW(path, &high);
  if (low == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) {
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &data)) {
      return HRESULT_FROM_WIN32(GetLastError());
    }
    *size = ((ULONGLONG)data.nFileSizeHigh << 32) | data.nFileSizeLow;
    return S_OK;
  }
  *size = ((ULONGLONG)high << 32) | low;
  return S_OK;
}

DECLSPEC_EXPORT DWORD WINAPI SHGetCompressedFileSizeW(PCWSTR path, DWORD *high)
{
  return GetCompressedFileSizeW(path, high);
}

DECLSPEC_EXPORT UINT WINAPI CountFiles(PCWSTR dir)
{
  if (!dir || !dir[0]) {
    return 0;
  }
  WCHAR pat[MAX_PATH];
  if (!PathCombineW(pat, dir, L"*")) {
    return 0;
  }
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW(pat, &fd);
  if (h == INVALID_HANDLE_VALUE) {
    return 0;
  }
  UINT n = 0;
  do {
    if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
      n++;
    }
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  return n;
}

DECLSPEC_EXPORT HRESULT WINAPI GetFileDescription(
  PCWSTR path, PWSTR buf, UINT cch)
{
  if (!buf || !cch) {
    return E_INVALIDARG;
  }
  buf[0] = 0;
  if (!path || !path[0]) {
    return E_INVALIDARG;
  }
  SHFILEINFOW sfi;
  memset(&sfi, 0, sizeof(sfi));
  if (SHGetFileInfoW(path, 0, &sfi, sizeof(sfi), SHGFI_TYPENAME) &&
      sfi.szTypeName[0]) {
    lstrcpynW(buf, sfi.szTypeName, (int)cch);
    return S_OK;
  }
  lstrcpynW(buf, PathFindFileNameW(path), (int)cch);
  return S_OK;
}

DECLSPEC_EXPORT BOOL WINAPI PathIsBinaryExe(PCWSTR path)
{
  if (!path || !path[0]) {
    return FALSE;
  }
  PCWSTR ext = PathFindExtensionW(path);
  return ext && (_wcsicmp(ext, L".exe") == 0 || _wcsicmp(ext, L".com") == 0 ||
                 _wcsicmp(ext, L".scr") == 0);
}

DECLSPEC_EXPORT BOOL WINAPI PathIsExeStub(PCWSTR path)
{
  if (!path || !path[0]) {
    return FALSE;
  }
  PCWSTR ext = PathFindExtensionW(path);
  return ext && (_wcsicmp(ext, L".exe") == 0 || _wcsicmp(ext, L".bat") == 0 ||
                 _wcsicmp(ext, L".cmd") == 0 || _wcsicmp(ext, L".com") == 0 ||
                 _wcsicmp(ext, L".pif") == 0 || _wcsicmp(ext, L".scr") == 0);
}

DECLSPEC_EXPORT BOOL WINAPI PathIsLnk(PCWSTR path)
{
  if (!path || !path[0]) {
    return FALSE;
  }
  PCWSTR ext = PathFindExtensionW(path);
  return ext && _wcsicmp(ext, L".lnk") == 0;
}

DECLSPEC_EXPORT BOOL WINAPI PathIsShortcut(PCWSTR path, DWORD flags)
{
  if (!path || !path[0]) {
    return FALSE;
  }
  PCWSTR ext = PathFindExtensionW(path);
  return ext && (_wcsicmp(ext, L".lnk") == 0 || _wcsicmp(ext, L".url") == 0 ||
                 _wcsicmp(ext, L".pif") == 0);
}

DECLSPEC_EXPORT BOOL WINAPI PathIsShortcutToProgram(PCWSTR path)
{
  if (!PathIsLnk(path)) {
    return FALSE;
  }
  IShellLinkW *link = nullptr;
  if (FAILED(LinkCreate(nullptr, &IID_IShellLinkW, (void **)&link))) {
    return FALSE;
  }
  BOOL res = FALSE;
  IPersistFile *pf = nullptr;
  if (SUCCEEDED(link->lpVtbl->QueryInterface(
        link, &IID_IPersistFile, (void **)&pf)) &&
      pf) {
    if (SUCCEEDED(pf->lpVtbl->Load(pf, path, STGM_READ))) {
      WCHAR target[MAX_PATH] = {0};
      if (SUCCEEDED(
            link->lpVtbl->GetPath(link, target, MAX_PATH, nullptr, 0))) {
        res = PathIsExeStub(target);
      }
    }
    pf->lpVtbl->Release(pf);
  }
  link->lpVtbl->Release(link);
  return res;
}

DECLSPEC_EXPORT BOOL WINAPI PathIsSystemDrive(PCWSTR path)
{
  if (!path || !path[0] || path[1] != L':') {
    return FALSE;
  }
  WCHAR win[MAX_PATH];
  if (!GetWindowsDirectoryW(win, MAX_PATH)) {
    return FALSE;
  }
  WCHAR a = path[0];
  WCHAR b = win[0];
  if (a >= L'a' && a <= L'z') {
    a = (WCHAR)(a - (L'a' - L'A'));
  }
  if (b >= L'a' && b <= L'z') {
    b = (WCHAR)(b - (L'a' - L'A'));
  }
  return a == b;
}

DECLSPEC_EXPORT BOOL WINAPI PathIsTemporaryW(PCWSTR path)
{
  if (!path || !path[0]) {
    return FALSE;
  }
  WCHAR temp[MAX_PATH];
  DWORD n = GetTempPathW(MAX_PATH, temp);
  if (!n || n >= MAX_PATH) {
    return FALSE;
  }
  return _wcsnicmp(path, temp, n) == 0;
}

DECLSPEC_EXPORT BOOL WINAPI PathIsTemporaryA(PCSTR path)
{
  if (!path || !path[0]) {
    return FALSE;
  }
  WCHAR wide[MAX_PATH];
  if (!MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH)) {
    return FALSE;
  }
  return PathIsTemporaryW(wide);
}

DECLSPEC_EXPORT BOOL WINAPI PathIsWild(PCWSTR path)
{
  if (!path) {
    return FALSE;
  }
  return wcschr(path, L'*') != nullptr || wcschr(path, L'?') != nullptr;
}

DECLSPEC_EXPORT BOOL WINAPI PathIsOneOf(
  PCWSTR path, const PCWSTR *list, UINT count)
{
  if (!path || !list) {
    return FALSE;
  }
  for (UINT i = 0; i < count; i++) {
    if (list[i] && _wcsicmp(path, list[i]) == 0) {
      return TRUE;
    }
  }
  return FALSE;
}

DECLSPEC_EXPORT BOOL WINAPI PathIsEqualOrSubFolder(PCWSTR parent, PCWSTR sub)
{
  if (!parent || !sub || !parent[0] || !sub[0]) {
    return FALSE;
  }
  SIZE_T plen = wcslen(parent);
  while (plen > 0 && parent[plen - 1] == L'\\') {
    plen--;
  }
  if (!plen) {
    return FALSE;
  }
  if (_wcsnicmp(parent, sub, plen) != 0) {
    return FALSE;
  }
  return sub[plen] == 0 || sub[plen] == L'\\';
}

DECLSPEC_EXPORT HRESULT WINAPI PathIsEqualOrSubFolderOfKnownFolders(
  PCWSTR path, const KNOWNFOLDERID *const *kfs, UINT count, BOOL *out)
{
  if (!out) {
    return E_POINTER;
  }
  *out = FALSE;
  if (!path || !kfs) {
    return E_INVALIDARG;
  }
  for (UINT i = 0; i < count; i++) {
    if (!kfs[i]) {
      continue;
    }
    PWSTR kf_path = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(kfs[i], 0, nullptr, &kf_path)) &&
        kf_path) {
      BOOL match = PathIsEqualOrSubFolder(kf_path, path);
      CoTaskMemFree(kf_path);
      if (match) {
        *out = TRUE;
        return S_OK;
      }
    }
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI STORAGE_PathIsEqualOrSubFolderOfKnownFolders(
  PCWSTR path, const KNOWNFOLDERID *const *kfs, UINT count, BOOL *out)
{
  return PathIsEqualOrSubFolderOfKnownFolders(path, kfs, count, out);
}

DECLSPEC_EXPORT BOOL WINAPI PathFileExistsForUniqueName(PCWSTR path)
{
  return path && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

DECLSPEC_EXPORT HRESULT WINAPI PathGetMountPointFromPath(
  PCWSTR path, PWSTR mount, UINT cch)
{
  if (!path || !mount || !cch) {
    return E_INVALIDARG;
  }
  if (GetVolumePathNameW(path, mount, cch)) {
    return S_OK;
  }
  lstrcpynW(mount, path, (int)cch);
  PathStripToRootW(mount);
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI PathGetPathDisplayName(
  PCWSTR path, PWSTR display, UINT cch)
{
  if (!path || !display || !cch) {
    return E_INVALIDARG;
  }
  lstrcpynW(display, PathFindFileNameW(path), (int)cch);
  return S_OK;
}

DECLSPEC_EXPORT void WINAPI PathQualifyDef(
  PWSTR path, UINT cch, PCWSTR def_dir, DWORD flags)
{
  if (!path || !path[0] || !cch) {
    return;
  }
  WCHAR full[MAX_PATH];
  if (def_dir && def_dir[0] && PathIsRelativeW(path)) {
    if (PathCombineW(full, def_dir, path)) {
      lstrcpynW(path, full, (int)cch);
    }
  }
  else {
    DWORD n = GetFullPathNameW(path, MAX_PATH, full, nullptr);
    if (n && n < MAX_PATH) {
      lstrcpynW(path, full, (int)cch);
    }
  }
}

DECLSPEC_EXPORT HRESULT WINAPI PathSeperateArgs(
  PCWSTR input, PWSTR path_out, UINT cch_path, PWSTR *args_out)
{
  if (args_out) {
    *args_out = nullptr;
  }
  if (!input || !path_out || !cch_path) {
    return E_INVALIDARG;
  }
  PCWSTR args = PathGetArgsW(input);
  SIZE_T len = (SIZE_T)(args - input);
  while (len > 0 && (input[len - 1] == L' ' || input[len - 1] == L'\t')) {
    len--;
  }
  if (len >= cch_path) {
    len = cch_path - 1;
  }
  memcpy(path_out, input, len * sizeof(WCHAR));
  path_out[len] = 0;
  PathUnquoteSpacesW(path_out);
  if (args_out) {
    *args_out = (PWSTR)args;
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI PathComposeWithArgs(PWSTR path, PCWSTR args)
{
  if (!path) {
    return E_INVALIDARG;
  }
  PathQuoteSpacesW(path);
  if (args && args[0]) {
    SIZE_T cur = wcslen(path);
    if (cur + 1 + wcslen(args) < MAX_PATH) {
      path[cur] = L' ';
      wcscpy(path + cur + 1, args);
    }
  }
  return S_OK;
}

DECLSPEC_EXPORT BOOL WINAPI App_IsLFNAware(PCWSTR path)
{
  return path != nullptr && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

DECLSPEC_EXPORT BOOL WINAPI Window_IsLFNAware(HWND hwnd)
{
  return hwnd != nullptr && IsWindow(hwnd);
}

DECLSPEC_EXPORT void WINAPI HideExtension(PWSTR path)
{
  if (!path) {
    return;
  }
  PWSTR ext = PathFindExtensionW(path);
  if (ext && ext[0]) {
    *ext = 0;
  }
}

DECLSPEC_EXPORT HRESULT WINAPI GetVolumeGUIDFromVolumeName(
  PCWSTR vol, PWSTR guid, UINT cch)
{
  if (!vol || !guid || !cch) {
    return E_INVALIDARG;
  }
  typedef BOOL(WINAPI *GET_VOL_NAME)(LPCWSTR, LPWSTR, DWORD);
  HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
  GET_VOL_NAME fn =
    k32 ? (GET_VOL_NAME)(void *)GetProcAddress(
            k32, "GetVolumeNameForVolumeMountPointW")
        : nullptr;
  if (fn && fn(vol, guid, cch)) {
    return S_OK;
  }
  return HRESULT_FROM_WIN32(GetLastError() ? GetLastError() : ERROR_NOT_FOUND);
}

DECLSPEC_EXPORT HRESULT WINAPI GetVolumeMountPath(
  PCWSTR path, PWSTR mount, UINT cch)
{
  return PathGetMountPointFromPath(path, mount, cch);
}

DECLSPEC_EXPORT HRESULT WINAPI RebaseOnDriveLetter(PWSTR path, UINT cch)
{
  if (!path || !cch) {
    return E_INVALIDARG;
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI RebaseOnVolumeID(PWSTR path, UINT cch)
{
  if (!path || !cch) {
    return E_INVALIDARG;
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI ResolveShortNameCollisions(
  PCWSTR dir, PCWSTR name, DWORD flags)
{
  return (dir && name) ? S_OK : E_INVALIDARG;
}

DECLSPEC_EXPORT HRESULT WINAPI CreateLocalizationDesktopIni(
  PCWSTR dir, PCWSTR res_str)
{
  if (!dir || !res_str) {
    return E_INVALIDARG;
  }
  WCHAR ini[MAX_PATH];
  if (!PathCombineW(ini, dir, L"desktop.ini")) {
    return E_INVALIDARG;
  }
  if (!WritePrivateProfileStringW(
        L".ShellClassInfo", L"LocalizedResourceName", res_str, ini)) {
    return HRESULT_FROM_WIN32(GetLastError());
  }
  return S_OK;
}

/* Recycle Bin helpers. */
DECLSPEC_EXPORT BOOL WINAPI AllowRecycleBinOnVolume(PCWSTR vol)
{
  if (!vol || !vol[0]) {
    return FALSE;
  }
  return GetDriveTypeW(vol) == DRIVE_FIXED;
}

DECLSPEC_EXPORT HRESULT WINAPI EnsureRecycleBinLocation(PCWSTR path)
{
  if (!path || !path[0]) {
    return E_INVALIDARG;
  }
  if (CreateDirectoryW(path, nullptr) ||
      GetLastError() == ERROR_ALREADY_EXISTS) {
    return S_OK;
  }
  return HRESULT_FROM_WIN32(GetLastError());
}

DECLSPEC_EXPORT HRESULT WINAPI GetDefaultMaxCapacity(
  PCWSTR vol, ULONGLONG *max_bytes)
{
  if (!max_bytes) {
    return E_POINTER;
  }
  *max_bytes = 0;
  ULARGE_INTEGER total = {0};
  if (vol && GetDiskFreeSpaceExW(vol, nullptr, &total, nullptr)) {
    *max_bytes = total.QuadPart / 10;
    return S_OK;
  }
  *max_bytes = 1024ULL * 1024ULL * 1024ULL;
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI GetRecycleBinKey(
  PCWSTR vol, REGSAM sam, BOOL create, DWORD reserved, HKEY *phkey)
{
  if (!phkey) {
    return E_POINTER;
  }
  *phkey = nullptr;
  LPCWSTR sub =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\BitBucket";
  LONG err = create
               ? RegCreateKeyExW(
                   HKEY_CURRENT_USER, sub, 0, nullptr, 0, sam, nullptr, phkey,
                   nullptr)
               : RegOpenKeyExW(HKEY_CURRENT_USER, sub, 0, sam, phkey);
  return err == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32((DWORD)err);
}

DECLSPEC_EXPORT HRESULT WINAPI GetRecycleBinLocation(
  PCWSTR vol, PWSTR out_path, UINT cch)
{
  if (!vol || !out_path || !cch) {
    return E_INVALIDARG;
  }
  WCHAR root[MAX_PATH];
  lstrcpynW(root, vol, MAX_PATH);
  PathStripToRootW(root);
  WCHAR combined[MAX_PATH];
  if (!PathCombineW(combined, root, L"$Recycle.Bin")) {
    return E_INVALIDARG;
  }
  lstrcpynW(out_path, combined, (int)cch);
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI GetRecreatableRecycleBinLocation(
  PCWSTR vol, PWSTR out_path, UINT cch, void *sid, BOOL create, DWORD flags)
{
  HRESULT hr = GetRecycleBinLocation(vol, out_path, cch);
  if (SUCCEEDED(hr) && create) {
    EnsureRecycleBinLocation(out_path);
  }
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI GetRecycleBinPath(
  PCWSTR vol, PWSTR out_path, UINT cch)
{
  return GetRecycleBinLocation(vol, out_path, cch);
}

DECLSPEC_EXPORT BOOL WINAPI IsRecycleBinIconEmpty(void)
{
  WS_SHQUERYRBINFO info;
  memset(&info, 0, sizeof(info));
  info.cbSize = sizeof(info);
  if (SUCCEEDED(SHQueryRecycleBinW(nullptr, &info))) {
    return info.i64NumItems == 0;
  }
  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI IsRecycleBinKnownFolder(
  REFKNOWNFOLDERID kfid, DWORD flags)
{
  return kfid && IsEqualGUID(kfid, &FOLDERID_RecycleBinFolder);
}

DECLSPEC_EXPORT HRESULT WINAPI UpdateRecycleBinIcon(BOOL empty)
{
  (void)empty;
  SHChangeNotify(0x00002000L, 0, nullptr, nullptr);
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SHUpdateRecycleBinIconEx(DWORD flags)
{
  return UpdateRecycleBinIcon(IsRecycleBinIconEmpty());
}

DECLSPEC_EXPORT HRESULT WINAPI InitDeletedItem(
  void *item, PCWSTR orig_path, const FILETIME *del_time)
{
  if (!item) {
    return E_INVALIDARG;
  }
  (void)orig_path;
  (void)del_time;
  return S_OK;
}

DECLSPEC_EXPORT void WINAPI UnInitDeletedItem(void *item)
{
  if (item) {
    memset(item, 0, sizeof(void *));
  }
}

/* KnownFolder, PIDL, ShellFolder & Exec helpers. */
DECLSPEC_EXPORT HRESULT WINAPI SHKnownFolderFromCSIDL(
  int csidl, KNOWNFOLDERID *rfid)
{
  if (!rfid) {
    return E_INVALIDARG;
  }
  switch (csidl & ~CSIDL_FLAG_MASK) {
    case CSIDL_DESKTOP:
    case CSIDL_DESKTOPDIRECTORY:
      *rfid = FOLDERID_Desktop;
      return S_OK;
    case CSIDL_PERSONAL:
      *rfid = FOLDERID_Documents;
      return S_OK;
    case CSIDL_APPDATA:
      *rfid = FOLDERID_RoamingAppData;
      return S_OK;
    case CSIDL_LOCAL_APPDATA:
      *rfid = FOLDERID_LocalAppData;
      return S_OK;
    case CSIDL_COMMON_APPDATA:
      *rfid = FOLDERID_ProgramData;
      return S_OK;
    case CSIDL_WINDOWS:
      *rfid = FOLDERID_Windows;
      return S_OK;
    case CSIDL_SYSTEM:
      *rfid = FOLDERID_System;
      return S_OK;
    case CSIDL_PROGRAM_FILES:
      *rfid = FOLDERID_ProgramFiles;
      return S_OK;
    case CSIDL_PROGRAM_FILESX86:
      *rfid = FOLDERID_ProgramFilesX86;
      return S_OK;
    case CSIDL_PROFILE:
      *rfid = FOLDERID_Profile;
      return S_OK;
    case CSIDL_MYPICTURES:
      *rfid = FOLDERID_Pictures;
      return S_OK;
    case CSIDL_MYMUSIC:
      *rfid = FOLDERID_Music;
      return S_OK;
    case CSIDL_MYVIDEO:
      *rfid = FOLDERID_Videos;
      return S_OK;
    case CSIDL_BITBUCKET:
      *rfid = FOLDERID_RecycleBinFolder;
      return S_OK;
    default:
      return E_INVALIDARG;
  }
}

DECLSPEC_EXPORT HRESULT WINAPI SHKnownFolderToCSIDL(
  REFKNOWNFOLDERID rfid, int *csidl)
{
  if (!rfid || !csidl) {
    return E_INVALIDARG;
  }
  if (IsEqualGUID(rfid, &FOLDERID_Desktop)) {
    *csidl = CSIDL_DESKTOPDIRECTORY;
  }
  else if (IsEqualGUID(rfid, &FOLDERID_Documents)) {
    *csidl = CSIDL_PERSONAL;
  }
  else if (IsEqualGUID(rfid, &FOLDERID_RoamingAppData)) {
    *csidl = CSIDL_APPDATA;
  }
  else if (IsEqualGUID(rfid, &FOLDERID_LocalAppData)) {
    *csidl = CSIDL_LOCAL_APPDATA;
  }
  else if (IsEqualGUID(rfid, &FOLDERID_ProgramData)) {
    *csidl = CSIDL_COMMON_APPDATA;
  }
  else if (IsEqualGUID(rfid, &FOLDERID_Windows)) {
    *csidl = CSIDL_WINDOWS;
  }
  else if (IsEqualGUID(rfid, &FOLDERID_System)) {
    *csidl = CSIDL_SYSTEM;
  }
  else if (IsEqualGUID(rfid, &FOLDERID_ProgramFiles)) {
    *csidl = CSIDL_PROGRAM_FILES;
  }
  else if (IsEqualGUID(rfid, &FOLDERID_Profile)) {
    *csidl = CSIDL_PROFILE;
  }
  else if (IsEqualGUID(rfid, &FOLDERID_Pictures)) {
    *csidl = CSIDL_MYPICTURES;
  }
  else if (IsEqualGUID(rfid, &FOLDERID_Music)) {
    *csidl = CSIDL_MYMUSIC;
  }
  else if (IsEqualGUID(rfid, &FOLDERID_Videos)) {
    *csidl = CSIDL_MYVIDEO;
  }
  else if (IsEqualGUID(rfid, &FOLDERID_RecycleBinFolder)) {
    *csidl = CSIDL_BITBUCKET;
  }
  else {
    return E_INVALIDARG;
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SHPrepareKnownFoldersCommon(void)
{
  PWSTR path = nullptr;
  if (SUCCEEDED(
        SHGetKnownFolderPath(&FOLDERID_ProgramData, 0, nullptr, &path)) &&
      path) {
    CoTaskMemFree(path);
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SHPrepareKnownFoldersUser(void)
{
  PWSTR path = nullptr;
  if (SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_Desktop, 0, nullptr, &path)) &&
      path) {
    CoTaskMemFree(path);
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SHGetKnownFolderIDList_Internal(
  REFKNOWNFOLDERID rfid, DWORD flags, HANDLE token, PIDLIST_ABSOLUTE *ppidl)
{
  return SHGetKnownFolderIDList(rfid, flags, token, ppidl);
}

DECLSPEC_EXPORT BOOL WINAPI IsUnderKnownFolder(
  REFKNOWNFOLDERID rfid, PCWSTR path, DWORD flags)
{
  if (!rfid || !path) {
    return FALSE;
  }
  PWSTR kf = nullptr;
  if (FAILED(SHGetKnownFolderPath(rfid, flags, nullptr, &kf)) || !kf) {
    return FALSE;
  }
  BOOL match = PathIsEqualOrSubFolder(kf, path);
  CoTaskMemFree(kf);
  return match;
}

DECLSPEC_EXPORT BOOL WINAPI ItemIsSystemDrive(IShellItem *item)
{
  if (!item) {
    return FALSE;
  }
  PWSTR path = nullptr;
  if (FAILED(item->lpVtbl->GetDisplayName(item, SIGDN_FILESYSPATH, &path)) ||
      !path) {
    return FALSE;
  }
  BOOL res = PathIsSystemDrive(path);
  CoTaskMemFree(path);
  return res;
}

DECLSPEC_EXPORT HRESULT WINAPI ILCreateFromPathEx(
  PCWSTR path, IUnknown *reserved, DWORD flags, IBindCtx *bc,
  PIDLIST_ABSOLUTE *ppidl)
{
  if (!ppidl) {
    return E_POINTER;
  }
  *ppidl = nullptr;
  if (!path) {
    return E_INVALIDARG;
  }
  return SHParseDisplayName(path, bc, ppidl, 0, nullptr);
}

DECLSPEC_EXPORT BOOL WINAPI ILGetDisplayName(
  PCIDLIST_ABSOLUTE pidl, PWSTR out_name)
{
  if (!pidl || !out_name) {
    return FALSE;
  }
  if (SHGetPathFromIDListW(pidl, out_name)) {
    return TRUE;
  }
  PWSTR name = nullptr;
  if (SUCCEEDED(SHGetNameFromIDList(pidl, SIGDN_NORMALDISPLAY, &name)) &&
      name) {
    lstrcpynW(out_name, name, MAX_PATH);
    CoTaskMemFree(name);
    return TRUE;
  }
  return FALSE;
}

DECLSPEC_EXPORT BOOL WINAPI ILGetDisplayNameEx(
  IShellFolder *psf, PCIDLIST_ABSOLUTE pidl, PWSTR out_name, int type)
{
  if (!pidl || !out_name) {
    return FALSE;
  }
  SIGDN sigdn = SIGDN_NORMALDISPLAY;
  if (type == 1) {
    sigdn = SIGDN_FILESYSPATH;
  }
  else if (type == 2) {
    sigdn = SIGDN_PARENTRELATIVEFORADDRESSBAR;
  }
  PWSTR name = nullptr;
  if (SUCCEEDED(SHGetNameFromIDList(pidl, sigdn, &name)) && name) {
    lstrcpynW(out_name, name, MAX_PATH);
    CoTaskMemFree(name);
    return TRUE;
  }
  return ILGetDisplayName(pidl, out_name);
}

DECLSPEC_EXPORT BOOL WINAPI ILIsParentByPath(
  PCIDLIST_ABSOLUTE parent, PCIDLIST_ABSOLUTE child, BOOL immediate)
{
  WCHAR p1[MAX_PATH];
  WCHAR p2[MAX_PATH];
  if (!SHGetPathFromIDListW(parent, p1) || !SHGetPathFromIDListW(child, p2)) {
    return ILIsParent(parent, child, immediate);
  }
  if (!PathIsEqualOrSubFolder(p1, p2) || _wcsicmp(p1, p2) == 0) {
    return FALSE;
  }
  if (!immediate) {
    return TRUE;
  }
  SIZE_T plen = wcslen(p1);
  while (plen > 0 && p1[plen - 1] == L'\\') {
    plen--;
  }
  PCWSTR rest = p2 + plen;
  if (*rest == L'\\') {
    rest++;
  }
  return wcschr(rest, L'\\') == nullptr;
}

DECLSPEC_EXPORT UINT WINAPI ILStreamSize(PCUIDLIST_RELATIVE pidl)
{
  UINT sz = ILGetSize(pidl);
  return sz ? sz + sizeof(USHORT) : sizeof(USHORT);
}

DECLSPEC_EXPORT BOOL WINAPI IsValidIDList(PCUIDLIST_RELATIVE pidl)
{
  if (!pidl) {
    return FALSE;
  }
  const BYTE *p = (const BYTE *)pidl;
  UINT total = 0;
  while (*(const USHORT *)p) {
    USHORT cb = *(const USHORT *)p;
    if (cb < sizeof(USHORT) || total + cb > 0x10000) {
      return FALSE;
    }
    p += cb;
    total += cb;
  }
  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI IsValidIDListObject(IUnknown *unk)
{
  if (!unk) {
    return FALSE;
  }
  PIDLIST_ABSOLUTE pidl = nullptr;
  if (FAILED(SHGetIDListFromObject(unk, &pidl)) || !pidl) {
    return FALSE;
  }
  BOOL valid = IsValidIDList(pidl);
  ILFree(pidl);
  return valid;
}

DECLSPEC_EXPORT PIDLIST_ABSOLUTE WINAPI HIDA_ILClone(HGLOBAL hida, UINT index)
{
  if (!hida) {
    return nullptr;
  }
  const BYTE *base = (const BYTE *)GlobalLock(hida);
  if (!base) {
    return nullptr;
  }
  const UINT *hdr = (const UINT *)base;
  PIDLIST_ABSOLUTE res = nullptr;
  if (index < hdr[0]) {
    PCIDLIST_ABSOLUTE folder = (PCIDLIST_ABSOLUTE)(base + hdr[1]);
    PCUIDLIST_RELATIVE item = (PCUIDLIST_RELATIVE)(base + hdr[2 + index]);
    res = ILCombine(folder, item);
  }
  GlobalUnlock(hida);
  return res;
}

DECLSPEC_EXPORT HRESULT WINAPI SHGetPathFromIDListAlloc(
  PCIDLIST_ABSOLUTE pidl, PWSTR *out_path, DWORD flags)
{
  if (!out_path) {
    return E_POINTER;
  }
  *out_path = nullptr;
  if (!pidl) {
    return E_INVALIDARG;
  }
  WCHAR buf[MAX_PATH];
  if (!SHGetPathFromIDListW(pidl, buf)) {
    return E_FAIL;
  }
  SIZE_T bytes = (wcslen(buf) + 1) * sizeof(WCHAR);
  *out_path = CoTaskMemAlloc(bytes);
  if (!*out_path) {
    return E_OUTOFMEMORY;
  }
  memcpy(*out_path, buf, bytes);
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SHGetLocalizedNameAlloc(
  PCWSTR path, PWSTR *res_module, int *res_id)
{
  if (!res_module || !res_id) {
    return E_POINTER;
  }
  *res_module = nullptr;
  *res_id = 0;
  if (!path) {
    return E_INVALIDARG;
  }
  typedef HRESULT(WINAPI *GET_LOC_FN)(PCWSTR, PWSTR, UINT, int *);
  HMODULE sh = GetModuleHandleW(L"shell32.dll");
  GET_LOC_FN fn =
    sh ? (GET_LOC_FN)(void *)GetProcAddress(sh, "SHGetLocalizedName") : nullptr;
  if (!fn) {
    return E_FAIL;
  }
  WCHAR buf[MAX_PATH];
  HRESULT hr = fn(path, buf, MAX_PATH, res_id);
  if (FAILED(hr)) {
    return hr;
  }
  SIZE_T bytes = (wcslen(buf) + 1) * sizeof(WCHAR);
  *res_module = CoTaskMemAlloc(bytes);
  if (!*res_module) {
    return E_OUTOFMEMORY;
  }
  memcpy(*res_module, buf, bytes);
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SHGetUIObjectOf(
  PCIDLIST_ABSOLUTE pidl, HWND hwnd, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!pidl || !riid) {
    return E_INVALIDARG;
  }
  IShellFolder *parent = nullptr;
  PCUITEMID_CHILD child = nullptr;
  HRESULT hr = SHBindToParent(
    pidl, &IID_IShellFolder, (void **)&parent, &child);
  if (FAILED(hr)) {
    return hr;
  }
  hr = parent->lpVtbl->GetUIObjectOf(
    parent, hwnd, 1, &child, riid, nullptr, ppv);
  parent->lpVtbl->Release(parent);
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI SHGetUIObjectOfItem(
  IShellFolder *psf, PCUITEMID_CHILD pidl, HWND hwnd, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!psf || !pidl || !riid) {
    return E_INVALIDARG;
  }
  return psf->lpVtbl->GetUIObjectOf(psf, hwnd, 1, &pidl, riid, nullptr, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI SHBindToObjectByName(
  PCWSTR name, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!name || !riid) {
    return E_INVALIDARG;
  }
  PIDLIST_ABSOLUTE pidl = nullptr;
  HRESULT hr = SHParseDisplayName(name, nullptr, &pidl, 0, nullptr);
  if (FAILED(hr)) {
    return hr;
  }
  IShellFolder *desktop = nullptr;
  hr = SHGetDesktopFolder(&desktop);
  if (SUCCEEDED(hr) && desktop) {
    hr = desktop->lpVtbl->BindToObject(desktop, pidl, nullptr, riid, ppv);
    desktop->lpVtbl->Release(desktop);
  }
  ILFree(pidl);
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI SHBindToObjectWithMode(
  PCIDLIST_ABSOLUTE pidl, DWORD mode, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!pidl || !riid) {
    return E_INVALIDARG;
  }
  IShellFolder *desktop = nullptr;
  HRESULT hr = SHGetDesktopFolder(&desktop);
  if (FAILED(hr)) {
    return hr;
  }
  hr = desktop->lpVtbl->BindToObject(desktop, pidl, nullptr, riid, ppv);
  desktop->lpVtbl->Release(desktop);
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI SHBindWithFolder2Shim(
  IShellFolder *psf, PCUIDLIST_RELATIVE pidl, IBindCtx *bc,
  IShellFolder2 **ppsf2)
{
  if (!ppsf2) {
    return E_POINTER;
  }
  *ppsf2 = nullptr;
  if (!psf) {
    return E_INVALIDARG;
  }
  if (!pidl || !pidl->mkid.cb) {
    return psf->lpVtbl->QueryInterface(psf, &IID_IShellFolder2, (void **)ppsf2);
  }
  return psf->lpVtbl->BindToObject(
    psf, pidl, bc, &IID_IShellFolder2, (void **)ppsf2);
}

DECLSPEC_EXPORT HRESULT WINAPI SHCreateItemWithParentAndChildId(
  IShellFolder *psf, PCUITEMID_CHILD pidl, REFIID riid, void **ppv)
{
  return SHCreateItemWithParent(nullptr, psf, pidl, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI SHCreateShellItemArrayWithFolderParent(
  IShellFolder *psf, UINT cidl, PCUITEMID_CHILD *apidl,
  IShellItemArray **pparray)
{
  return SHCreateShellItemArray(nullptr, psf, cidl, apidl, pparray);
}

DECLSPEC_EXPORT HRESULT WINAPI SHCreateDataObjectFromShellItemsOrFolder(
  IShellItemArray *items, IShellFolder *psf, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!riid) {
    return E_INVALIDARG;
  }
  if (items) {
    return items->lpVtbl->BindToHandler(
      items, nullptr, &BHID_DataObject_ws, riid, ppv);
  }
  return E_INVALIDARG;
}

DECLSPEC_EXPORT HRESULT WINAPI SHCreateStdEnumFmtEtcEx(
  UINT count, const FORMATETC *fmts, IDataObject *data, IEnumFORMATETC **out)
{
  return SHCreateStdEnumFmtEtc(count, fmts, out);
}

DECLSPEC_EXPORT HRESULT WINAPI SHQueryShellFolderValue(
  const CLSID *clsid, PCWSTR value_name)
{
  if (!clsid || !value_name) {
    return E_INVALIDARG;
  }
  WCHAR cls[64];
  if (StringFromGUID2(clsid, cls, RTL_NUMBER_OF(cls)) <= 0) {
    return E_FAIL;
  }
  WCHAR key[128];
  _snwprintf(key, RTL_NUMBER_OF(key), L"CLSID\\%ls\\ShellFolder", cls);
  DWORD val = 0;
  DWORD sz = sizeof(val);
  LONG err = RegGetValueW(
    HKEY_CLASSES_ROOT, key, value_name, RRF_RT_REG_DWORD, nullptr, &val, &sz);
  return err == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32((DWORD)err);
}

DECLSPEC_EXPORT UINT WINAPI SHGetAssocKeys(
  IUnknown *assoc, HKEY *keys, UINT max_keys)
{
  if (!assoc || !keys || !max_keys) {
    return 0;
  }
  HKEY hk = nullptr;
  if (RegOpenKeyExW(
        HKEY_CLASSES_ROOT, L"*", 0, KEY_QUERY_VALUE, &hk) == ERROR_SUCCESS) {
    keys[0] = hk;
    return 1;
  }
  return 0;
}

DECLSPEC_EXPORT UINT WINAPI SHGetAssocKeysForIDList(
  PCIDLIST_ABSOLUTE pidl, HKEY *keys, UINT max_keys)
{
  if (!pidl || !keys || !max_keys) {
    return 0;
  }
  WCHAR path[MAX_PATH];
  if (SHGetPathFromIDListW(pidl, path)) {
    PCWSTR ext = PathFindExtensionW(path);
    HKEY hk = nullptr;
    if (ext && ext[0] &&
        RegOpenKeyExW(HKEY_CLASSES_ROOT, ext, 0, KEY_QUERY_VALUE, &hk) ==
          ERROR_SUCCESS) {
      keys[0] = hk;
      return 1;
    }
  }
  return 0;
}

DECLSPEC_EXPORT HRESULT WINAPI AssocCreateListForClasses(
  const void *classes, ULONG count, REFIID riid, void **ppv)
{
  typedef HRESULT(WINAPI *ASSOC_FOR_CLASSES)(
    const void *, ULONG, REFIID, void **);
  HMODULE sh = GetModuleHandleW(L"shell32.dll");
  ASSOC_FOR_CLASSES fn =
    sh ? (ASSOC_FOR_CLASSES)(void *)GetProcAddress(sh, "AssocCreateForClasses")
       : nullptr;
  return fn ? fn(classes, count, riid, ppv) : E_FAIL;
}

DECLSPEC_EXPORT HRESULT WINAPI AssocGetPropListForExt(
  PCWSTR ext, DWORD prop_list, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!ext || !riid) {
    return E_INVALIDARG;
  }
  return E_NOINTERFACE;
}

DECLSPEC_EXPORT HRESULT WINAPI SHCreateAssocHandler(
  DWORD flags, PCWSTR ext, PCWSTR app, void **out)
{
  if (!out) {
    return E_POINTER;
  }
  *out = nullptr;
  return E_FAIL;
}

DECLSPEC_EXPORT HRESULT WINAPI SHFileOperationEx(
  HWND hwnd, UINT func, PCWSTR from, PCWSTR to, DWORD flags,
  IUnknown *progress, DWORD extra)
{
  SHFILEOPSTRUCTW op;
  memset(&op, 0, sizeof(op));
  op.hwnd = hwnd;
  op.wFunc = func;
  op.pFrom = from;
  op.pTo = to;
  op.fFlags = (WORD)flags;
  int err = SHFileOperationW(&op);
  return err == 0 ? S_OK : HRESULT_FROM_WIN32((DWORD)err);
}

DECLSPEC_EXPORT int WINAPI SHFileOperationWithAdditionalFlags(
  SHFILEOPSTRUCTW *op, DWORD extra_flags, BOOL unused)
{
  if (!op) {
    return ERROR_INVALID_PARAMETER;
  }
  return SHFileOperationW(op);
}

DECLSPEC_EXPORT HRESULT WINAPI TransferDelete(
  IShellItem *item, DWORD flags, HWND hwnd)
{
  if (!item) {
    return E_INVALIDARG;
  }
  IFileOperation *fo = nullptr;
  HRESULT hr = FileOperationCreate(nullptr, &IID_IFileOperation, (void **)&fo);
  if (FAILED(hr)) {
    return hr;
  }
  fo->lpVtbl->SetOwnerWindow(fo, hwnd);
  fo->lpVtbl->SetOperationFlags(fo, flags);
  hr = fo->lpVtbl->DeleteItem(fo, item, nullptr);
  if (SUCCEEDED(hr)) {
    hr = fo->lpVtbl->PerformOperations(fo);
  }
  fo->lpVtbl->Release(fo);
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI DeleteItemsInDataObject(
  HWND hwnd, DWORD flags, IUnknown *site, IDataObject *data)
{
  if (!data) {
    return E_INVALIDARG;
  }
  IFileOperation *fo = nullptr;
  HRESULT hr = FileOperationCreate(nullptr, &IID_IFileOperation, (void **)&fo);
  if (FAILED(hr)) {
    return hr;
  }
  fo->lpVtbl->SetOwnerWindow(fo, hwnd);
  fo->lpVtbl->SetOperationFlags(fo, flags);
  hr = fo->lpVtbl->DeleteItems(fo, (IUnknown *)data);
  if (SUCCEEDED(hr)) {
    hr = fo->lpVtbl->PerformOperations(fo);
  }
  fo->lpVtbl->Release(fo);
  return hr;
}

DECLSPEC_EXPORT BOOL WINAPI DragQueryInfo(HDROP drop, void *info)
{
  if (!drop || !info) {
    return FALSE;
  }
  return DragQueryFileW(drop, 0xFFFFFFFFu, nullptr, 0) > 0;
}

DECLSPEC_EXPORT HRESULT WINAPI ICI2ICIX(
  const void *ici, void *icix, void *buf)
{
  if (!ici || !icix) {
    return E_INVALIDARG;
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI ICIX2SEI(const void *icix, void *sei)
{
  if (!icix || !sei) {
    return E_INVALIDARG;
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI ShellExecCmdLine(
  HWND hwnd, PCWSTR cmdline, PCWSTR start_dir, int show_cmd, PCWSTR verb,
  DWORD flags)
{
  if (!cmdline || !cmdline[0]) {
    return E_INVALIDARG;
  }
  WCHAR file[MAX_PATH];
  PWSTR args = nullptr;
  HRESULT hr = PathSeperateArgs(cmdline, file, MAX_PATH, &args);
  if (FAILED(hr)) {
    return hr;
  }
  SHELLEXECUTEINFOW sei;
  memset(&sei, 0, sizeof(sei));
  sei.cbSize = sizeof(sei);
  sei.fMask = SEE_MASK_FLAG_NO_UI;
  sei.hwnd = hwnd;
  sei.lpVerb = verb;
  sei.lpFile = file;
  sei.lpParameters = (args && args[0]) ? args : nullptr;
  sei.lpDirectory = start_dir;
  sei.nShow = show_cmd;
  return ShellExecuteExW(&sei) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
}

DECLSPEC_EXPORT HRESULT WINAPI ShellExecCmdLineWithSite(
  IUnknown *site, HWND hwnd, PCWSTR cmdline, PCWSTR start_dir, int show_cmd,
  PCWSTR verb, DWORD flags)
{
  return ShellExecCmdLine(hwnd, cmdline, start_dir, show_cmd, verb, flags);
}

DECLSPEC_EXPORT HRESULT WINAPI ShellExecPidl(
  HWND hwnd, PCWSTR verb, PCIDLIST_ABSOLUTE pidl, PCWSTR args, int show_cmd,
  DWORD flags)
{
  if (!pidl) {
    return E_INVALIDARG;
  }
  SHELLEXECUTEINFOW sei;
  memset(&sei, 0, sizeof(sei));
  sei.cbSize = sizeof(sei);
  sei.fMask = SEE_MASK_IDLIST | SEE_MASK_FLAG_NO_UI;
  sei.hwnd = hwnd;
  sei.lpVerb = verb;
  sei.lpIDList = (void *)pidl;
  sei.lpParameters = args;
  sei.nShow = show_cmd;
  return ShellExecuteExW(&sei) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
}

DECLSPEC_EXPORT HRESULT WINAPI InvokeFolderPidl(
  PCIDLIST_ABSOLUTE pidl, int show_cmd)
{
  return ShellExecPidl(nullptr, L"open", pidl, nullptr, show_cmd, 0);
}

DECLSPEC_EXPORT HRESULT WINAPI SHNetConnectionDialog(
  HWND hwnd, PCWSTR remote, DWORD type)
{
  if (remote && remote[0] &&
      GetFileAttributesW(remote) != INVALID_FILE_ATTRIBUTES) {
    return S_OK;
  }
  return HRESULT_FROM_WIN32(ERROR_CANCELLED);
}

DECLSPEC_EXPORT BOOL WINAPI SHFindComputer(
  PCIDLIST_ABSOLUTE root, PCIDLIST_ABSOLUTE saved)
{
  if (root) {
    WCHAR path[MAX_PATH];
    if (SHGetPathFromIDListW(root, path)) {
      ShellExecuteW(nullptr, L"find", path, nullptr, nullptr, SW_SHOWNORMAL);
    }
  }
  return TRUE;
}

DECLSPEC_EXPORT HRESULT WINAPI SHLaunchSearch(
  HWND hwnd, PCWSTR query, DWORD flags)
{
  if (query && query[0]) {
    ShellExecuteW(hwnd, L"find", query, nullptr, nullptr, SW_SHOWNORMAL);
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SHSimulateDropOnClsid(
  REFCLSID clsid, IUnknown *site, IDataObject *data, DWORD key_state)
{
  if (!clsid || !data) {
    return E_INVALIDARG;
  }
  return S_OK;
}

DECLSPEC_EXPORT int WINAPI SHSysErrorMessageBox(
  HWND hwnd, PCWSTR title, UINT id_tmpl, DWORD err, PCWSTR param, UINT flags)
{
  WCHAR msg[512] = {0};
  if (!FormatMessageW(
        FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
        err, 0, msg, RTL_NUMBER_OF(msg), nullptr)) {
    _snwprintf(msg, RTL_NUMBER_OF(msg), L"Error %lu", (unsigned long)err);
  }
  return MessageBoxW(hwnd, msg, title ? title : L"Error", flags);
}

DECLSPEC_EXPORT BOOL WINAPI SHTrackPopupMenu(
  HMENU menu, UINT flags, int x, int y, int reserved, HWND hwnd,
  const RECT *rect)
{
  return TrackPopupMenu(menu, flags, x, y, reserved, hwnd, rect);
}

DECLSPEC_EXPORT WORD WINAPI ArrangeWindows(
  HWND parent, UINT flags, const RECT *rect, UINT count, const HWND *windows)
{
  typedef WORD(WINAPI *TILE_FN)(HWND, UINT, const RECT *, UINT, const HWND *);
  HMODULE u32 = GetModuleHandleW(L"user32.dll");
  TILE_FN fn =
    u32 ? (TILE_FN)(void *)GetProcAddress(u32, "TileWindows") : nullptr;
  return fn ? fn(parent, flags, rect, count, windows) : 0;
}

DECLSPEC_EXPORT HRESULT WINAPI GoModal(HWND hwnd, IUnknown *site, BOOL modal)
{
  if (hwnd) {
    EnableWindow(hwnd, !modal);
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI FilterOnAttributes(
  IShellItemArray *items, SFGAOF mask, IShellItemArray **out)
{
  if (!out) {
    return E_POINTER;
  }
  *out = nullptr;
  if (!items) {
    return E_INVALIDARG;
  }
  *out = items;
  items->lpVtbl->AddRef(items);
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI EnumShellItemsFromUnknown(
  IUnknown *unk, IEnumShellItems **out)
{
  if (!out) {
    return E_POINTER;
  }
  *out = nullptr;
  if (!unk) {
    return E_INVALIDARG;
  }
  IShellItemArray *arr = nullptr;
  if (SUCCEEDED(unk->lpVtbl->QueryInterface(
        unk, &IID_IShellItemArray, (void **)&arr)) &&
      arr) {
    HRESULT hr = arr->lpVtbl->EnumItems(arr, out);
    arr->lpVtbl->Release(arr);
    return hr;
  }
  return E_NOINTERFACE;
}

DECLSPEC_EXPORT HRESULT WINAPI EnumShellItemsFromEnumFullIdList(
  IUnknown *enum_idlist, IEnumShellItems **out)
{
  if (!out) {
    return E_POINTER;
  }
  *out = nullptr;
  return E_NOINTERFACE;
}

DECLSPEC_EXPORT HRESULT WINAPI CreateItemArrayFromObjectArray(
  IObjectArray *obj_arr, DWORD flags, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!obj_arr || !riid) {
    return E_INVALIDARG;
  }
  UINT count = 0;
  HRESULT hr = obj_arr->lpVtbl->GetCount(obj_arr, &count);
  if (FAILED(hr)) {
    return hr;
  }
  if (!count) {
    return SHCreateShellItemArrayFromIDLists(
      0, nullptr, (IShellItemArray **)ppv);
  }
  PIDLIST_ABSOLUTE *pidls =
    HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, count * sizeof(*pidls));
  if (!pidls) {
    return E_OUTOFMEMORY;
  }
  UINT got = 0;
  for (UINT i = 0; i < count; i++) {
    IUnknown *item = nullptr;
    if (SUCCEEDED(obj_arr->lpVtbl->GetAt(
          obj_arr, i, &IID_IUnknown, (void **)&item)) &&
        item) {
      PIDLIST_ABSOLUTE pidl = nullptr;
      if (SUCCEEDED(SHGetIDListFromObject(item, &pidl)) && pidl) {
        pidls[got++] = pidl;
      }
      item->lpVtbl->Release(item);
    }
  }
  IShellItemArray *arr = nullptr;
  hr = SHCreateShellItemArrayFromIDLists(
    got, (PCIDLIST_ABSOLUTE *)pidls, &arr);
  for (UINT i = 0; i < got; i++) {
    ILFree(pidls[i]);
  }
  HeapFree(GetProcessHeap(), 0, pidls);
  if (SUCCEEDED(hr) && arr) {
    hr = arr->lpVtbl->QueryInterface(arr, riid, ppv);
    arr->lpVtbl->Release(arr);
  }
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI CreateInfoTipFromItem(
  IShellFolder *psf, PCUITEMID_CHILD pidl, PCWSTR extra, REFIID riid,
  void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  return E_NOINTERFACE;
}

DECLSPEC_EXPORT HRESULT WINAPI GetShellItemsAsTextHGLOBAL(
  IShellItemArray *items, DWORD flags, HGLOBAL *out)
{
  if (!out) {
    return E_POINTER;
  }
  *out = nullptr;
  if (!items) {
    return E_INVALIDARG;
  }
  DWORD count = 0;
  items->lpVtbl->GetCount(items, &count);
  if (!count) {
    return E_FAIL;
  }
  IShellItem *first = nullptr;
  HRESULT hr = items->lpVtbl->GetItemAt(items, 0, &first);
  if (FAILED(hr) || !first) {
    return hr;
  }
  PWSTR path = nullptr;
  hr = first->lpVtbl->GetDisplayName(first, SIGDN_FILESYSPATH, &path);
  first->lpVtbl->Release(first);
  if (FAILED(hr) || !path) {
    return hr;
  }
  SIZE_T bytes = (wcslen(path) + 1) * sizeof(WCHAR);
  HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes);
  if (hg) {
    void *dst = GlobalLock(hg);
    if (dst) {
      memcpy(dst, path, bytes);
      GlobalUnlock(hg);
    }
    *out = hg;
    hr = S_OK;
  }
  else {
    hr = E_OUTOFMEMORY;
  }
  CoTaskMemFree(path);
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI GetSelectionFromSite(
  IUnknown *site, IShellItemArray **items)
{
  if (!items) {
    return E_POINTER;
  }
  *items = nullptr;
  return E_FAIL;
}

DECLSPEC_EXPORT DWORD WINAPI GetSelectionStateFromItemArray(
  IShellItemArray *items)
{
  if (!items) {
    return 0;
  }
  DWORD count = 0;
  items->lpVtbl->GetCount(items, &count);
  return count;
}

DECLSPEC_EXPORT HRESULT WINAPI IUnknown_GetFolderTargetIDList(
  IUnknown *unk, PIDLIST_ABSOLUTE *ppidl)
{
  if (!ppidl) {
    return E_POINTER;
  }
  *ppidl = nullptr;
  if (!unk) {
    return E_INVALIDARG;
  }
  return SHGetIDListFromObject(unk, ppidl);
}

DECLSPEC_EXPORT HRESULT WINAPI IUnknown_ResolveItem(
  IUnknown *unk, HWND hwnd, DWORD flags)
{
  return unk ? S_OK : E_INVALIDARG;
}

DECLSPEC_EXPORT HRESULT WINAPI GetTargetFromMergedFolderIDList(
  PCIDLIST_ABSOLUTE pidl, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!pidl || !riid) {
    return E_INVALIDARG;
  }
  return SHCreateItemFromIDList(pidl, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI GetTargetItemFromMergedFolderIDList(
  PCIDLIST_ABSOLUTE pidl, DWORD flags, REFIID riid, void **ppv)
{
  return GetTargetFromMergedFolderIDList(pidl, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI GetTargetItemFromMergedFolderItem(
  IShellItem *item, DWORD flags, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!item || !riid) {
    return E_INVALIDARG;
  }
  return item->lpVtbl->QueryInterface(item, riid, ppv);
}

DECLSPEC_EXPORT BOOL WINAPI GetShellClassInfo(
  PCWSTR dir, PCWSTR key, PWSTR buf, UINT cch)
{
  if (!dir || !key || !buf || !cch) {
    return FALSE;
  }
  buf[0] = 0;
  WCHAR ini[MAX_PATH];
  if (!PathCombineW(ini, dir, L"desktop.ini")) {
    return FALSE;
  }
  return GetPrivateProfileStringW(L".ShellClassInfo", key, L"", buf, cch, ini) >
         0;
}

DECLSPEC_EXPORT BOOL WINAPI GetShellClassInfoInfoTip(
  PCWSTR dir, PWSTR buf, UINT cch)
{
  return GetShellClassInfo(dir, L"InfoTip", buf, cch);
}

DECLSPEC_EXPORT HRESULT WINAPI GetFolderString(
  PCWSTR dir, PCWSTR section, PCWSTR key, PWSTR buf, UINT cch)
{
  if (!dir || !section || !key || !buf || !cch) {
    return E_INVALIDARG;
  }
  WCHAR ini[MAX_PATH];
  if (!PathCombineW(ini, dir, L"desktop.ini")) {
    return E_INVALIDARG;
  }
  DWORD n = GetPrivateProfileStringW(section, key, L"", buf, cch, ini);
  return n > 0 ? S_OK : HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

DECLSPEC_EXPORT HRESULT WINAPI GetFolderType(
  IShellFolder *psf, PCIDLIST_ABSOLUTE pidl, GUID *ftid, DWORD flags)
{
  if (!ftid) {
    return E_INVALIDARG;
  }
  static const GUID ftid_generic = {
    0x5c4f28b5, 0xf869, 0x4e84,
    {0x8e, 0x60, 0xf1, 0x1d, 0xb9, 0x7c, 0x5c, 0xc7}};
  *ftid = ftid_generic;
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI GetCachedIniForFolder(
  PCWSTR dir, DWORD mode, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  return E_NOINTERFACE;
}

DECLSPEC_EXPORT void WINAPI CPrivateProfileCache_Save(void)
{
  WritePrivateProfileStringW(nullptr, nullptr, nullptr, nullptr);
}

DECLSPEC_EXPORT HRESULT WINAPI ParsePrinterName(
  PCWSTR name, PIDLIST_ABSOLUTE *ppidl)
{
  if (!ppidl) {
    return E_POINTER;
  }
  *ppidl = nullptr;
  return E_FAIL;
}

DECLSPEC_EXPORT HRESULT WINAPI ParsePrinterNameEx(
  PCWSTR name, PIDLIST_ABSOLUTE *ppidl, BOOL create, DWORD flags,
  IUnknown *reserved)
{
  return ParsePrinterName(name, ppidl);
}

DECLSPEC_EXPORT HRESULT WINAPI GetUserChoiceForUrl(
  PCWSTR scheme, PWSTR buf, UINT cch)
{
  if (!scheme || !buf || !cch) {
    return E_INVALIDARG;
  }
  buf[0] = 0;
  WCHAR key[256];
  _snwprintf(
    key, RTL_NUMBER_OF(key),
    L"Software\\Microsoft\\Windows\\Shell\\Associations\\UrlAssociations\\"
    L"%ls\\UserChoice",
    scheme);
  DWORD bytes = cch * sizeof(WCHAR);
  LONG err = RegGetValueW(
    HKEY_CURRENT_USER, key, L"ProgId", RRF_RT_REG_SZ, nullptr, buf, &bytes);
  return err == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32((DWORD)err);
}
