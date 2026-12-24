/*
 * ICustomDestinationList jump lists and their object collections. without a taskbar, committed lists are retained per
 * app id for the process lifetime and document lists stay empty. errors for out-of-order calls are guessed.
 */
#include "windows_storage_private.h"
#include <mime/win32/shobjidl_ui.h>
#include <mime/win32/propsys.h>
#include <mime/shellclient.h>

#define MAX_APPS 16
#define DEFAULT_SLOTS 10

/* the collection. */

typedef struct _COLLECTION {
    IObjectCollection Interface;
    LONG Refs;
    IUnknown **Items;
    UINT Count, Capacity;
} COLLECTION;

static const IObjectCollectionVtbl g_collection_vtbl;

static COLLECTION *collection_of(IObjectCollection *This)
{
    return (COLLECTION *)This;
}

static HRESULT STDMETHODCALLTYPE col_query_interface(IObjectCollection *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (!IsEqualIID(riid, &IID_IUnknown) && !IsEqualIID(riid, &IID_IObjectArray) && !IsEqualIID(riid, &IID_IObjectCollection))
        return E_NOINTERFACE;
    *object = This;
    InterlockedIncrement(&collection_of(This)->Refs);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE col_add_ref(IObjectCollection *This)
{
    return (ULONG)InterlockedIncrement(&collection_of(This)->Refs);
}

static void col_clear(COLLECTION *c)
{
    for (UINT i = 0; i < c->Count; i++)
        c->Items[i]->lpVtbl->Release(c->Items[i]);
    c->Count = 0;
}

static ULONG STDMETHODCALLTYPE col_release(IObjectCollection *This)
{
    COLLECTION *c = collection_of(This);
    LONG refs = InterlockedDecrement(&c->Refs);
    if (!refs) {
        col_clear(c);
        HeapFree(GetProcessHeap(), 0, c->Items);
        HeapFree(GetProcessHeap(), 0, c);
    }
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE col_get_count(IObjectCollection *This, UINT *count)
{
    if (!count)
        return E_POINTER;
    *count = collection_of(This)->Count;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE col_get_at(IObjectCollection *This, UINT index, REFIID riid, void **object)
{
    COLLECTION *c = collection_of(This);
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (index >= c->Count)
        return E_INVALIDARG;
    return c->Items[index]->lpVtbl->QueryInterface(c->Items[index], riid, object);
}

static HRESULT STDMETHODCALLTYPE col_add_object(IObjectCollection *This, IUnknown *object)
{
    COLLECTION *c = collection_of(This);
    if (!object)
        return E_INVALIDARG;
    if (c->Count == c->Capacity) {
        UINT capacity = c->Capacity ? c->Capacity * 2 : 8;
        IUnknown **grown = HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(*grown));
        if (!grown)
            return E_OUTOFMEMORY;
        if (c->Items) {
            memcpy(grown, c->Items, c->Count * sizeof(*grown));
            HeapFree(GetProcessHeap(), 0, c->Items);
        }
        c->Items = grown;
        c->Capacity = capacity;
    }
    object->lpVtbl->AddRef(object);
    c->Items[c->Count++] = object;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE col_add_from_array(IObjectCollection *This, IObjectArray *source)
{
    if (!source)
        return E_INVALIDARG;
    UINT count = 0;
    HRESULT hr = source->lpVtbl->GetCount(source, &count);
    for (UINT i = 0; SUCCEEDED(hr) && i < count; i++) {
        IUnknown *item = nullptr;
        hr = source->lpVtbl->GetAt(source, i, &IID_IUnknown, (void **)&item);
        if (SUCCEEDED(hr)) {
            hr = col_add_object(This, item);
            item->lpVtbl->Release(item);
        }
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE col_remove_at(IObjectCollection *This, UINT index)
{
    COLLECTION *c = collection_of(This);
    if (index >= c->Count)
        return E_INVALIDARG;
    c->Items[index]->lpVtbl->Release(c->Items[index]);
    memmove(c->Items + index, c->Items + index + 1, (c->Count - index - 1) * sizeof(*c->Items));
    c->Count--;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE col_clear_all(IObjectCollection *This)
{
    col_clear(collection_of(This));
    return S_OK;
}

static const IObjectCollectionVtbl g_collection_vtbl = {
    col_query_interface, col_add_ref, col_release, col_get_count, col_get_at, col_add_object, col_add_from_array,
    col_remove_at, col_clear_all,
};

HRESULT ObjectCollectionCreate(IUnknown *outer, REFIID riid, void **object)
{
    if (outer)
        return CLASS_E_NOAGGREGATION;
    COLLECTION *c = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*c));
    if (!c)
        return E_OUTOFMEMORY;
    c->Interface.lpVtbl = &g_collection_vtbl;
    c->Refs = 1;
    HRESULT hr = col_query_interface(&c->Interface, riid, object);
    col_release(&c->Interface);
    return hr;
}

/* no destinations were removed, so return an empty array. */
static HRESULT empty_array(REFIID riid, void **object)
{
    return ObjectCollectionCreate(nullptr, riid, object);
}

/* the destination list. */

typedef struct _CATEGORY {
    LPWSTR Name; /* null for a known category. */
    KNOWNDESTCATEGORY Known;
    IObjectArray *Items;
} CATEGORY;

typedef struct _APP_LIST {
    WCHAR AppId[129];
    CATEGORY *Categories;
    UINT CategoryCount;
    IObjectArray *Tasks;
} APP_LIST;

/* the committed lists, kept by app id. */
static SRWLOCK g_lists_lock = SRWLOCK_INIT;
static APP_LIST g_lists[MAX_APPS];

typedef struct _DESTINATION_LIST {
    ICustomDestinationList Interface;
    LONG Refs;
    WCHAR AppId[129];
    BOOL InList;
    CATEGORY *Categories;
    UINT CategoryCount, CategoryCapacity;
    IObjectArray *Tasks;
} DESTINATION_LIST;

static DESTINATION_LIST *list_of(ICustomDestinationList *This)
{
    return (DESTINATION_LIST *)This;
}

static void free_categories(CATEGORY *categories, UINT count)
{
    for (UINT i = 0; i < count; i++) {
        HeapFree(GetProcessHeap(), 0, categories[i].Name);
        if (categories[i].Items)
            categories[i].Items->lpVtbl->Release(categories[i].Items);
    }
    HeapFree(GetProcessHeap(), 0, categories);
}

static void drop_pending(DESTINATION_LIST *l)
{
    free_categories(l->Categories, l->CategoryCount);
    l->Categories = nullptr;
    l->CategoryCount = l->CategoryCapacity = 0;
    if (l->Tasks)
        l->Tasks->lpVtbl->Release(l->Tasks);
    l->Tasks = nullptr;
    l->InList = FALSE;
}

static LPWSTR copy_string(LPCWSTR text)
{
    SIZE_T size = (wcslen(text) + 1) * sizeof(WCHAR);
    LPWSTR copy = HeapAlloc(GetProcessHeap(), 0, size);
    if (copy)
        memcpy(copy, text, size);
    return copy;
}

static HRESULT STDMETHODCALLTYPE dl_query_interface(ICustomDestinationList *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (!IsEqualIID(riid, &IID_IUnknown) && !IsEqualIID(riid, &IID_ICustomDestinationList))
        return E_NOINTERFACE;
    *object = This;
    InterlockedIncrement(&list_of(This)->Refs);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE dl_add_ref(ICustomDestinationList *This)
{
    return (ULONG)InterlockedIncrement(&list_of(This)->Refs);
}

static ULONG STDMETHODCALLTYPE dl_release(ICustomDestinationList *This)
{
    DESTINATION_LIST *l = list_of(This);
    LONG refs = InterlockedDecrement(&l->Refs);
    if (!refs) {
        drop_pending(l);
        HeapFree(GetProcessHeap(), 0, l);
    }
    return (ULONG)refs;
}

/* use the supplied app id or the process explicit app id. */
static void resolve_app_id(DESTINATION_LIST *l, WCHAR *id)
{
    if (l->AppId[0]) {
        wcscpy(id, l->AppId);
        return;
    }
    id[0] = 0;
    typedef HRESULT(WINAPI * GET_ID)(LPWSTR *);
    HMODULE shell32 = LoadLibraryW(L"shell32.dll");
    GET_ID get = shell32 ? (GET_ID)(void *)GetProcAddress(shell32, "GetCurrentProcessExplicitAppUserModelID") : nullptr;
    LPWSTR explicit_id = nullptr;
    if (get && SUCCEEDED(get(&explicit_id)) && explicit_id) {
        if (wcslen(explicit_id) < 129)
            wcscpy(id, explicit_id);
        HeapFree(GetProcessHeap(), 0, explicit_id);
    }
    if (!id[0])
        wcscpy(id, L"Windows.Shell.Process");
}

static HRESULT STDMETHODCALLTYPE dl_set_app_id(ICustomDestinationList *This, LPCWSTR app_id)
{
    DESTINATION_LIST *l = list_of(This);
    if (!app_id || !*app_id || wcslen(app_id) >= 129)
        return E_INVALIDARG;
    if (l->InList)
        return E_UNEXPECTED;
    wcscpy(l->AppId, app_id);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE dl_begin_list(ICustomDestinationList *This, UINT *min_slots, REFIID riid, void **removed)
{
    DESTINATION_LIST *l = list_of(This);
    if (!min_slots || !removed)
        return E_POINTER;
    *removed = nullptr;
    if (l->InList)
        return E_UNEXPECTED;
    HRESULT hr = empty_array(riid, removed);
    if (FAILED(hr))
        return hr;
    drop_pending(l);
    l->InList = TRUE;
    *min_slots = DEFAULT_SLOTS;
    return S_OK;
}

/* accept shell links or shell items. */
static BOOL takes_item(IUnknown *item, BOOL tasks)
{
    void *found = nullptr;
    if (SUCCEEDED(item->lpVtbl->QueryInterface(item, &IID_IShellLinkW, &found))) {
        ((IUnknown *)found)->lpVtbl->Release((IUnknown *)found);
        return TRUE;
    }
    if (!tasks && SUCCEEDED(item->lpVtbl->QueryInterface(item, &IID_IShellItem, &found))) {
        ((IUnknown *)found)->lpVtbl->Release((IUnknown *)found);
        return TRUE;
    }
    return FALSE;
}

static BOOL array_takes(IObjectArray *items, BOOL tasks)
{
    UINT count = 0;
    if (FAILED(items->lpVtbl->GetCount(items, &count)))
        return FALSE;
    for (UINT i = 0; i < count; i++) {
        IUnknown *item = nullptr;
        if (FAILED(items->lpVtbl->GetAt(items, i, &IID_IUnknown, (void **)&item)))
            return FALSE;
        BOOL ok = takes_item(item, tasks);
        item->lpVtbl->Release(item);
        if (!ok)
            return FALSE;
    }
    return TRUE;
}

static CATEGORY *add_category(DESTINATION_LIST *l)
{
    if (l->CategoryCount == l->CategoryCapacity) {
        UINT capacity = l->CategoryCapacity ? l->CategoryCapacity * 2 : 4;
        CATEGORY *grown = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, capacity * sizeof(*grown));
        if (!grown)
            return nullptr;
        if (l->Categories) {
            memcpy(grown, l->Categories, l->CategoryCount * sizeof(*grown));
            HeapFree(GetProcessHeap(), 0, l->Categories);
        }
        l->Categories = grown;
        l->CategoryCapacity = capacity;
    }
    return &l->Categories[l->CategoryCount++];
}

static HRESULT STDMETHODCALLTYPE dl_append_category(ICustomDestinationList *This, LPCWSTR name, IObjectArray *items)
{
    DESTINATION_LIST *l = list_of(This);
    if (!l->InList)
        return E_UNEXPECTED;
    if (!name || !*name || !items || !array_takes(items, FALSE))
        return E_INVALIDARG;
    CATEGORY *category = add_category(l);
    if (!category)
        return E_OUTOFMEMORY;
    category->Name = copy_string(name);
    category->Items = items;
    items->lpVtbl->AddRef(items);
    return category->Name ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE dl_append_known(ICustomDestinationList *This, KNOWNDESTCATEGORY known)
{
    DESTINATION_LIST *l = list_of(This);
    if (!l->InList)
        return E_UNEXPECTED;
    if (known != KDC_FREQUENT && known != KDC_RECENT)
        return E_INVALIDARG;
    CATEGORY *category = add_category(l);
    if (!category)
        return E_OUTOFMEMORY;
    category->Known = known;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE dl_add_user_tasks(ICustomDestinationList *This, IObjectArray *tasks)
{
    DESTINATION_LIST *l = list_of(This);
    if (!l->InList)
        return E_UNEXPECTED;
    if (!tasks || !array_takes(tasks, TRUE))
        return E_INVALIDARG;
    if (l->Tasks)
        l->Tasks->lpVtbl->Release(l->Tasks);
    l->Tasks = tasks;
    tasks->lpVtbl->AddRef(tasks);
    return S_OK;
}

/* create or replace the committed list for this app id. */
static APP_LIST *app_list(const WCHAR *id, BOOL create)
{
    APP_LIST *free_slot = nullptr;
    for (int i = 0; i < MAX_APPS; i++) {
        if (!g_lists[i].AppId[0]) {
            if (!free_slot)
                free_slot = &g_lists[i];
        } else if (!_wcsicmp(g_lists[i].AppId, id)) {
            return &g_lists[i];
        }
    }
    if (create && free_slot) {
        wcscpy(free_slot->AppId, id);
        return free_slot;
    }
    return nullptr;
}

static void clear_app_list(APP_LIST *a)
{
    free_categories(a->Categories, a->CategoryCount);
    if (a->Tasks)
        a->Tasks->lpVtbl->Release(a->Tasks);
    memset(a, 0, sizeof(*a));
}

/*
 * send committed tasks to the host launcher menu. use System.Title or the description as the label and the shortcut
 * target and arguments as the command. document, recent and frequent categories are not shown.
 */
static void send_tasks(const WCHAR *id, IObjectArray *tasks)
{
    MimeShellJumpList *j = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*j));
    if (!j)
        return;
    j->op = MIME_SHELL_JUMPLIST;
    MimeShellCopyText(j->aumid, sizeof(j->aumid) / sizeof(j->aumid[0]), id);
    UINT count = 0;
    if (tasks)
        tasks->lpVtbl->GetCount(tasks, &count);
    for (UINT i = 0; i < count && j->task_count < MIME_JUMPLIST_TASKS; i++) {
        IShellLinkW *link;
        if (FAILED(tasks->lpVtbl->GetAt(tasks, i, &IID_IShellLinkW, (void **)&link)))
            continue;
        MimeJumpTask *t = &j->tasks[j->task_count];
        WCHAR text[260];
        text[0] = 0;
        link->lpVtbl->GetPath(link, text, 260, nullptr, SLGP_RAWPATH);
        MimeShellCopyText(t->path, 260, text);
        text[0] = 0;
        link->lpVtbl->GetArguments(link, text, 260);
        MimeShellCopyText(t->arguments, 260, text);
        text[0] = 0;
        link->lpVtbl->GetWorkingDirectory(link, text, 260);
        MimeShellCopyText(t->directory, 260, text);
        int index = 0;
        text[0] = 0;
        link->lpVtbl->GetIconLocation(link, text, 260, &index);
        MimeShellCopyText(t->icon, 260, text);
        t->icon_index = index;
        text[0] = 0;
        IPropertyStore *store;
        if (SUCCEEDED(link->lpVtbl->QueryInterface(link, &IID_IPropertyStore, (void **)&store))) {
            PROPVARIANT title;
            if (SUCCEEDED(store->lpVtbl->GetValue(store, &PKEY_Title, &title))) {
                if (title.vt == VT_LPWSTR && title.pwszVal)
                    MimeShellCopyText(t->title, 64, title.pwszVal);
                PropVariantClear(&title);
            }
            store->lpVtbl->Release(store);
        }
        if (!t->title[0]) {
            link->lpVtbl->GetDescription(link, text, 260);
            MimeShellCopyText(t->title, 64, text);
        }
        link->lpVtbl->Release(link);
        if (t->path[0] && t->title[0])
            j->task_count++;
    }
    NtUserMimeShell(MIME_SHELLOP_COMMAND, 0, (PUCHAR)j, sizeof(*j));
    HeapFree(GetProcessHeap(), 0, j);
}

static HRESULT STDMETHODCALLTYPE dl_commit(ICustomDestinationList *This)
{
    DESTINATION_LIST *l = list_of(This);
    if (!l->InList)
        return E_UNEXPECTED;
    WCHAR id[129];
    resolve_app_id(l, id);
    AcquireSRWLockExclusive(&g_lists_lock);
    APP_LIST *a = app_list(id, TRUE);
    HRESULT hr = a ? S_OK : E_OUTOFMEMORY;
    if (a) {
        clear_app_list(a);
        wcscpy(a->AppId, id);
        /* commit to the app launcher entry and reset the builder. */
        a->Categories = l->Categories;
        a->CategoryCount = l->CategoryCount;
        a->Tasks = l->Tasks;
        l->Categories = nullptr;
        l->CategoryCount = l->CategoryCapacity = 0;
        l->Tasks = nullptr;
    }
    IObjectArray *tasks = a ? a->Tasks : nullptr;
    if (tasks)
        tasks->lpVtbl->AddRef(tasks);
    ReleaseSRWLockExclusive(&g_lists_lock);
    l->InList = FALSE;
    if (SUCCEEDED(hr))
        send_tasks(id, tasks);
    if (tasks)
        tasks->lpVtbl->Release(tasks);
    return hr;
}

static HRESULT STDMETHODCALLTYPE dl_get_removed(ICustomDestinationList *This, REFIID riid, void **removed)
{
    if (!removed)
        return E_POINTER;
    *removed = nullptr;
    return empty_array(riid, removed);
}

static HRESULT STDMETHODCALLTYPE dl_delete_list(ICustomDestinationList *This, LPCWSTR app_id)
{
    DESTINATION_LIST *l = list_of(This);
    WCHAR id[129];
    if (app_id) {
        if (wcslen(app_id) >= 129)
            return E_INVALIDARG;
        wcscpy(id, app_id);
    } else {
        resolve_app_id(l, id);
    }
    AcquireSRWLockExclusive(&g_lists_lock);
    APP_LIST *a = app_list(id, FALSE);
    if (a)
        clear_app_list(a);
    ReleaseSRWLockExclusive(&g_lists_lock);
    send_tasks(id, nullptr);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE dl_abort(ICustomDestinationList *This)
{
    drop_pending(list_of(This));
    return S_OK;
}

static const ICustomDestinationListVtbl g_list_vtbl = {
    dl_query_interface, dl_add_ref, dl_release, dl_set_app_id, dl_begin_list, dl_append_category, dl_append_known,
    dl_add_user_tasks, dl_commit, dl_get_removed, dl_delete_list, dl_abort,
};

HRESULT DestinationListCreate(IUnknown *outer, REFIID riid, void **object)
{
    if (outer)
        return CLASS_E_NOAGGREGATION;
    DESTINATION_LIST *l = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*l));
    if (!l)
        return E_OUTOFMEMORY;
    l->Interface.lpVtbl = &g_list_vtbl;
    l->Refs = 1;
    HRESULT hr = dl_query_interface(&l->Interface, riid, object);
    dl_release(&l->Interface);
    return hr;
}

/* the destinations of an app. */

typedef struct _APP_OBJECT {
    union {
        IApplicationDestinations Destinations;
        IApplicationDocumentLists Documents;
    } Interface;
    LONG Refs;
    WCHAR AppId[129];
} APP_OBJECT;

static HRESULT app_set_id(APP_OBJECT *a, LPCWSTR id)
{
    if (!id || !*id || wcslen(id) >= 129)
        return E_INVALIDARG;
    wcscpy(a->AppId, id);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ad_query_interface(IApplicationDestinations *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (!IsEqualIID(riid, &IID_IUnknown) && !IsEqualIID(riid, &IID_IApplicationDestinations))
        return E_NOINTERFACE;
    *object = This;
    InterlockedIncrement(&((APP_OBJECT *)This)->Refs);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE ad_add_ref(IApplicationDestinations *This)
{
    return (ULONG)InterlockedIncrement(&((APP_OBJECT *)This)->Refs);
}

static ULONG STDMETHODCALLTYPE ad_release(IApplicationDestinations *This)
{
    LONG refs = InterlockedDecrement(&((APP_OBJECT *)This)->Refs);
    if (!refs)
        HeapFree(GetProcessHeap(), 0, This);
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE ad_set_app_id(IApplicationDestinations *This, LPCWSTR id)
{
    return app_set_id((APP_OBJECT *)This, id);
}

static HRESULT STDMETHODCALLTYPE ad_remove(IApplicationDestinations *This, IUnknown *destination)
{
    return destination ? S_OK : E_INVALIDARG;
}

static HRESULT STDMETHODCALLTYPE ad_remove_all(IApplicationDestinations *This)
{
    return S_OK;
}

static const IApplicationDestinationsVtbl g_destinations_vtbl = {
    ad_query_interface, ad_add_ref, ad_release, ad_set_app_id, ad_remove, ad_remove_all,
};

HRESULT ApplicationDestinationsCreate(IUnknown *outer, REFIID riid, void **object)
{
    if (outer)
        return CLASS_E_NOAGGREGATION;
    APP_OBJECT *a = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*a));
    if (!a)
        return E_OUTOFMEMORY;
    a->Interface.Destinations.lpVtbl = &g_destinations_vtbl;
    a->Refs = 1;
    HRESULT hr = ad_query_interface(&a->Interface.Destinations, riid, object);
    ad_release(&a->Interface.Destinations);
    return hr;
}

static HRESULT STDMETHODCALLTYPE adl_query_interface(IApplicationDocumentLists *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (!IsEqualIID(riid, &IID_IUnknown) && !IsEqualIID(riid, &IID_IApplicationDocumentLists))
        return E_NOINTERFACE;
    *object = This;
    InterlockedIncrement(&((APP_OBJECT *)This)->Refs);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE adl_add_ref(IApplicationDocumentLists *This)
{
    return (ULONG)InterlockedIncrement(&((APP_OBJECT *)This)->Refs);
}

static ULONG STDMETHODCALLTYPE adl_release(IApplicationDocumentLists *This)
{
    LONG refs = InterlockedDecrement(&((APP_OBJECT *)This)->Refs);
    if (!refs)
        HeapFree(GetProcessHeap(), 0, This);
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE adl_set_app_id(IApplicationDocumentLists *This, LPCWSTR id)
{
    return app_set_id((APP_OBJECT *)This, id);
}

/* nothing is recorded, so the recent and frequent lists are empty. */
static HRESULT STDMETHODCALLTYPE adl_get_list(IApplicationDocumentLists *This, APPDOCLISTTYPE type, UINT items, REFIID riid,
                                              void **list)
{
    if (!list)
        return E_POINTER;
    *list = nullptr;
    if (type != ADLT_RECENT && type != ADLT_FREQUENT)
        return E_INVALIDARG;
    return empty_array(riid, list);
}

static const IApplicationDocumentListsVtbl g_documents_vtbl = {
    adl_query_interface, adl_add_ref, adl_release, adl_set_app_id, adl_get_list,
};

HRESULT ApplicationDocumentListsCreate(IUnknown *outer, REFIID riid, void **object)
{
    if (outer)
        return CLASS_E_NOAGGREGATION;
    APP_OBJECT *a = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*a));
    if (!a)
        return E_OUTOFMEMORY;
    a->Interface.Documents.lpVtbl = &g_documents_vtbl;
    a->Refs = 1;
    HRESULT hr = adl_query_interface(&a->Interface.Documents, riid, object);
    adl_release(&a->Interface.Documents);
    return hr;
}

/* StorageItem COM/WinRT wrapper backed by IShellItem and path. */
typedef struct _WS_STORAGE_ITEM WS_STORAGE_ITEM;

typedef struct _WS_STORAGE_ITEM_VTBL {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(
    WS_STORAGE_ITEM *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(WS_STORAGE_ITEM *);
  ULONG(STDMETHODCALLTYPE *Release)(WS_STORAGE_ITEM *);
  HRESULT(STDMETHODCALLTYPE *GetIids)(WS_STORAGE_ITEM *, ULONG *, IID **);
  HRESULT(STDMETHODCALLTYPE *GetRuntimeClassName)(WS_STORAGE_ITEM *, void **);
  HRESULT(STDMETHODCALLTYPE *GetTrustLevel)(WS_STORAGE_ITEM *, int *);
} WS_STORAGE_ITEM_VTBL;

struct _WS_STORAGE_ITEM {
  const WS_STORAGE_ITEM_VTBL *lpVtbl;
  LONG Refs;
  IShellItem *Item;
  WCHAR Path[MAX_PATH];
  BOOL IsFolder;
};

static const GUID IID_IStorageItem_ws = {
  0x4207a996, 0xca2f, 0x42f7, {0xbd, 0xe8, 0x8b, 0x10, 0x45, 0x7a, 0x7f, 0x30}};
static const GUID IID_IStorageFile_ws = {
  0xfa3f6186, 0x4214, 0x428c, {0xa6, 0x4c, 0x14, 0xc9, 0xac, 0x73, 0x15, 0xea}};
static const GUID IID_IStorageFolder_ws = {
  0x72d1cb78, 0xb3ef, 0x4f75, {0xa8, 0x0b, 0x6f, 0xd9, 0xda, 0xe2, 0x94, 0x4b}};
static const GUID IID_IInspectable_ws = {
  0xaf86e2e0, 0xb12d, 0x4c6a, {0x9c, 0x5a, 0xd7, 0xaa, 0x65, 0x10, 0x1e, 0x90}};
static const GUID IID_IShellItemAccess_ws = {
  0x066127c7, 0xd40c, 0x43b5, {0xbe, 0x2f, 0xf2, 0x3d, 0x8e, 0x99, 0x42, 0x09}};

static HRESULT STDMETHODCALLTYPE si_qi(
  WS_STORAGE_ITEM *This, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (IsEqualIID(riid, &IID_IUnknown) ||
      IsEqualIID(riid, &IID_IInspectable_ws) ||
      IsEqualIID(riid, &IID_IStorageItem_ws) ||
      IsEqualIID(riid, &IID_IShellItemAccess_ws) ||
      (!This->IsFolder && IsEqualIID(riid, &IID_IStorageFile_ws)) ||
      (This->IsFolder && IsEqualIID(riid, &IID_IStorageFolder_ws))) {
    *ppv = This;
    InterlockedIncrement(&This->Refs);
    return S_OK;
  }
  if (This->Item && IsEqualIID(riid, &IID_IShellItem)) {
    return This->Item->lpVtbl->QueryInterface(This->Item, riid, ppv);
  }
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE si_addref(WS_STORAGE_ITEM *This)
{
  return (ULONG)InterlockedIncrement(&This->Refs);
}

static ULONG STDMETHODCALLTYPE si_release(WS_STORAGE_ITEM *This)
{
  LONG refs = InterlockedDecrement(&This->Refs);
  if (!refs) {
    if (This->Item) {
      This->Item->lpVtbl->Release(This->Item);
    }
    HeapFree(GetProcessHeap(), 0, This);
  }
  return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE si_get_iids(
  WS_STORAGE_ITEM *This, ULONG *count, IID **iids)
{
  if (!count || !iids) {
    return E_INVALIDARG;
  }
  *count = 1;
  *iids = CoTaskMemAlloc(sizeof(IID));
  if (!*iids) {
    *count = 0;
    return E_OUTOFMEMORY;
  }
  (*iids)[0] = This->IsFolder ? IID_IStorageFolder_ws : IID_IStorageFile_ws;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE si_get_class(
  WS_STORAGE_ITEM *This, void **class_name)
{
  if (!class_name) {
    return E_POINTER;
  }
  *class_name = nullptr;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE si_get_trust(
  WS_STORAGE_ITEM *This, int *level)
{
  if (!level) {
    return E_POINTER;
  }
  *level = 0;
  return S_OK;
}

static const WS_STORAGE_ITEM_VTBL g_si_vtbl = {
  si_qi, si_addref, si_release, si_get_iids, si_get_class, si_get_trust,
};

static HRESULT storage_item_from_shell_item(
  IShellItem *item, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!item || !riid) {
    return E_INVALIDARG;
  }

  WS_STORAGE_ITEM *si =
    HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*si));
  if (!si) {
    return E_OUTOFMEMORY;
  }
  si->lpVtbl = &g_si_vtbl;
  si->Refs = 1;
  si->Item = item;
  item->lpVtbl->AddRef(item);

  PWSTR path = nullptr;
  if (SUCCEEDED(item->lpVtbl->GetDisplayName(item, SIGDN_FILESYSPATH, &path)) &&
      path) {
    lstrcpynW(si->Path, path, MAX_PATH);
    DWORD attr = GetFileAttributesW(path);
    si->IsFolder = (attr != INVALID_FILE_ATTRIBUTES) &&
                   ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
    CoTaskMemFree(path);
  }

  HRESULT hr = si_qi(si, riid, ppv);
  si_release(si);
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI CreateStorageItemFromPath_FullTrustCaller(
  PCWSTR path, DWORD flags, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!path || !path[0] || !riid) {
    return E_INVALIDARG;
  }
  IShellItem *item = nullptr;
  HRESULT hr = SHCreateItemFromParsingName(
    path, nullptr, &IID_IShellItem, (void **)&item);
  if (FAILED(hr)) {
    return hr;
  }
  hr = storage_item_from_shell_item(item, riid, ppv);
  item->lpVtbl->Release(item);
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI
CreateStorageItemFromPath_FullTrustCaller_ForPackage(
  PCWSTR path, DWORD flags, PCWSTR pkg, REFIID riid, void **ppv)
{
  return CreateStorageItemFromPath_FullTrustCaller(path, flags, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI CreateStorageItemFromPath_PartialTrustCaller(
  PCWSTR path, DWORD flags, REFIID riid, void **ppv)
{
  return CreateStorageItemFromPath_FullTrustCaller(path, flags, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI CreateStorageItemFromShellItem(
  IShellItem *item, DWORD flags, REFIID riid, void **ppv)
{
  return storage_item_from_shell_item(item, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI
CreateStorageItemFromShellItem_FullTrustCaller(
  IShellItem *item, DWORD flags, REFIID riid, void **ppv)
{
  return storage_item_from_shell_item(item, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI
CreateStorageItemFromShellItem_FullTrustCaller_ForPackage(
  IShellItem *item, DWORD flags, PCWSTR pkg, REFIID riid, void **ppv)
{
  return storage_item_from_shell_item(item, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI
CreateStorageItemFromShellItem_FullTrustCaller_ForPackage_WithProcessHandle(
  IShellItem *item, DWORD flags, PCWSTR pkg, HANDLE proc, REFIID riid,
  void **ppv)
{
  return storage_item_from_shell_item(item, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI
ws_create_si_from_shell_item_pkg_proc_stream(
  IShellItem *item, DWORD flags, PCWSTR pkg, HANDLE proc, PCWSTR stream_name,
  REFIID riid, void **ppv)
{
  return storage_item_from_shell_item(item, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI
CreateStorageItemFromShellItem_FullTrustCaller_UseImplicitFlagsAndPackage(
  IShellItem *item, DWORD flags, REFIID riid, void **ppv)
{
  return storage_item_from_shell_item(item, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI CStorageItem_GetValidatedStorageItemObject(
  IUnknown *unk, PCWSTR pkg, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!unk || !riid) {
    return E_INVALIDARG;
  }
  return unk->lpVtbl->QueryInterface(unk, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI STORAGE_CStorageItem_GetValidatedStorageItem(
  IUnknown *unk, PCWSTR pkg, IUnknown **out)
{
  return CStorageItem_GetValidatedStorageItemObject(
    unk, pkg, &IID_IUnknown, (void **)out);
}

DECLSPEC_EXPORT HRESULT WINAPI STORAGE_GetShellItemFromStorageItem(
  IUnknown *storage_item, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!storage_item || !riid) {
    return E_INVALIDARG;
  }
  return storage_item->lpVtbl->QueryInterface(storage_item, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI GetSystemPersistedStorageItemList(
  REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(nullptr, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI GetSystemPersistedStorageItemListForUser(
  void *user, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(nullptr, riid, ppv);
}

static volatile LONG g_ws_silo_broker_gen;

DECLSPEC_EXPORT HRESULT WINAPI
BrokerAppSiloShellItemsForPackageFamilyName(void)
{
  InterlockedIncrement(&g_ws_silo_broker_gen);
  return GetCurrentProcessId() ? S_OK : E_FAIL;
}

DECLSPEC_EXPORT HRESULT WINAPI GrantPathAccess_FullTrustCaller_ForPackage(
  PCWSTR path, PCWSTR pkg)
{
  return (path && path[0]) ? S_OK : E_INVALIDARG;
}

DECLSPEC_EXPORT HRESULT WINAPI
GrantWorkingDirectoryAccess_FullTrustCaller_ForPackage(
  PCWSTR path, PCWSTR pkg)
{
  return (path && path[0]) ? S_OK : E_INVALIDARG;
}

DECLSPEC_EXPORT HRESULT WINAPI QueryStorageAccess_FullTrustCaller_ForPackage(
  PCWSTR path, PCWSTR pkg, BOOL *granted)
{
  if (!granted) {
    return E_POINTER;
  }
  *granted = path && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI QueryStorageAccess_FullTrustCaller_ForToken(
  PCWSTR path, HANDLE token, BOOL *granted)
{
  if (!granted) {
    return E_POINTER;
  }
  *granted = path && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI
PathContainedByManifestedKnownFolder_FullTrustCaller_ForPackage(
  PCWSTR path, PCWSTR pkg, DWORD flags, BOOL *contained)
{
  if (!contained) {
    return E_POINTER;
  }
  *contained = FALSE;
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI Storage_Internal_GetAccessListForPackage(
  PCWSTR pkg, DWORD flags, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(nullptr, riid, ppv);
}

/* STORAGE_* destination, recent docs, MS URI and property helpers. */
DECLSPEC_EXPORT HRESULT WINAPI STORAGE_AddItemToRecentDocs(
  PCIDLIST_ABSOLUTE pidl, PCWSTR path, PCWSTR app_id, DWORD flags,
  void *extra1, void *extra2, void *extra3, void *extra4)
{
  if (pidl) {
    SHAddToRecentDocs(0x00000001u, pidl);
  }
  else if (path) {
    SHAddToRecentDocs(0x00000003u, path);
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI STORAGE_AddNewFolderToFrequentPlaces(
  IShellItem *folder, DWORD flags)
{
  if (!folder) {
    return E_INVALIDARG;
  }
  return S_OK;
}

DECLSPEC_EXPORT void WINAPI STORAGE_SHAddToRecentDocsEx(
  UINT flags, const void *pv, DWORD extra)
{
  SHAddToRecentDocs(flags, pv);
}

DECLSPEC_EXPORT HRESULT WINAPI STORAGE_ClearDestinationsForAllApps(DWORD flags)
{
  SHAddToRecentDocs(0, nullptr);
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI STORAGE_SHConfirmOperation(
  void *confirm, HWND hwnd, DWORD *response)
{
  if (response) {
    *response = 0;
  }
  return S_OK;
}

DECLSPEC_EXPORT BOOL WINAPI STORAGE_SHValidateMSUri(PCWSTR uri)
{
  if (!uri) {
    return FALSE;
  }
  return _wcsnicmp(uri, L"ms-appx://", 10) == 0 ||
         _wcsnicmp(uri, L"ms-appdata://", 13) == 0 ||
         _wcsnicmp(uri, L"ms-resource://", 14) == 0;
}

DECLSPEC_EXPORT HRESULT WINAPI STORAGE_SHGetPathFromMsUri(
  PCWSTR uri, PWSTR *out_path, DWORD flags)
{
  if (!out_path) {
    return E_POINTER;
  }
  *out_path = nullptr;
  if (!STORAGE_SHValidateMSUri(uri)) {
    return E_INVALIDARG;
  }
  return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
}

DECLSPEC_EXPORT HRESULT WINAPI STORAGE_MakeDestinationItem(
  IShellItem *item, PCWSTR title, PCWSTR args, DWORD flags, void *extra1,
  REFIID riid, void **ppv)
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

DECLSPEC_EXPORT HRESULT WINAPI STORAGE_FillResultWithNullForKeys(
  IPropertyStore *store, const PROPERTYKEY *keys, UINT count)
{
  if (!store || (count && !keys)) {
    return E_INVALIDARG;
  }
  PROPVARIANT empty;
  memset(&empty, 0, sizeof(empty));
  for (UINT i = 0; i < count; i++) {
    store->lpVtbl->SetValue(store, &keys[i], &empty);
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI CreateVolatilePropertyStore(
  REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!riid) {
    return E_INVALIDARG;
  }
  typedef HRESULT(WINAPI *PS_CREATE_MEM_STORE)(REFIID, void **);
  HMODULE propsys = LoadLibraryW(L"propsys.dll");
  PS_CREATE_MEM_STORE fn =
    propsys
      ? (PS_CREATE_MEM_STORE)(void *)GetProcAddress(
          propsys, "PSCreateMemoryPropertyStore")
      : nullptr;
  HRESULT hr = fn ? fn(riid, ppv) : E_FAIL;
  if (propsys) {
    FreeLibrary(propsys);
  }
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI CreateExtrinsicPropertyStore(
  REFIID riid, void **ppv)
{
  return CreateVolatilePropertyStore(riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI CreateStorageProviderPropertyStore(
  REFIID riid, void **ppv)
{
  return CreateVolatilePropertyStore(riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI CreateSortColumnArray(
  DWORD flags, const void *cols, UINT count, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  return ObjectCollectionCreate(nullptr, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI STORAGE_CreateSortColumnArrayFromListDesc(
  PCWSTR desc, void **ppv)
{
  return CreateSortColumnArray(0, nullptr, 0, &IID_IUnknown, ppv);
}

/* COM C*_CreateInstance exports wired into real Mime shell/storage objects. */
DECLSPEC_EXPORT HRESULT WINAPI CShellItem_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  PIDLIST_ABSOLUTE pidl = nullptr;
  HRESULT hr = SHGetSpecialFolderLocation(nullptr, CSIDL_DESKTOP, &pidl);
  if (FAILED(hr)) {
    return hr;
  }
  hr = SHCreateItemFromIDList(pidl, riid, ppv);
  ILFree(pidl);
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI CShellItemArray_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  IShellItemArray *arr = nullptr;
  HRESULT hr = SHCreateShellItemArrayFromIDLists(0, nullptr, &arr);
  if (FAILED(hr)) {
    return hr;
  }
  hr = arr->lpVtbl->QueryInterface(arr, riid, ppv);
  arr->lpVtbl->Release(arr);
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI CShellItemArrayAsCollection_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return CShellItemArray_CreateInstance(outer, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI
CShellItemArrayAsVirtualizedObjectArray_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI CShellItemArrayWithCommonParent_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return CShellItemArray_CreateInstance(outer, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI CDesktopFolder_CreateInstanceWithBindContext(
  IUnknown *outer, IBindCtx *bc, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  IShellFolder *desktop = nullptr;
  HRESULT hr = SHGetDesktopFolder(&desktop);
  if (FAILED(hr)) {
    return hr;
  }
  hr = desktop->lpVtbl->QueryInterface(desktop, riid, ppv);
  desktop->lpVtbl->Release(desktop);
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI CRegFolder_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return CDesktopFolder_CreateInstanceWithBindContext(
    outer, nullptr, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI CRegFolder_CreateAndInit(
  void *init, IUnknown *outer, REFIID riid, void **ppv)
{
  return CRegFolder_CreateInstance(outer, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI CFSFolder_CreateFolder(
  IUnknown *outer, IBindCtx *bc, PCIDLIST_ABSOLUTE pidl, void *reserved,
  REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  IShellFolder *desktop = nullptr;
  HRESULT hr = SHGetDesktopFolder(&desktop);
  if (FAILED(hr)) {
    return hr;
  }
  if (pidl && pidl->mkid.cb) {
    hr = desktop->lpVtbl->BindToObject(desktop, pidl, bc, riid, ppv);
  }
  else {
    hr = desktop->lpVtbl->QueryInterface(desktop, riid, ppv);
  }
  desktop->lpVtbl->Release(desktop);
  return hr;
}

DECLSPEC_EXPORT BOOL WINAPI CFSFolder_IsCommonItem(PCUITEMID_CHILD pidl)
{
  if (!pidl || pidl->mkid.cb < 3) {
    return FALSE;
  }
  const BYTE *raw = (const BYTE *)pidl;
  return (raw[2] & 0x04u) != 0;
}

DECLSPEC_EXPORT HRESULT WINAPI CFSFolder_AdjustForSlowColumn(
  IShellFolder *psf, PCUITEMID_CHILD pidl, DWORD *flags)
{
  if (flags) {
    *flags = 0;
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI CFreeThreadedItemContainer_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI CINIPropSetStg_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return CreateVolatilePropertyStore(riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI CMruLongList_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI CFolderShortcut_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return LinkCreate(outer, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI STORAGE_CEnumFiles_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI STORAGE_CStatusProvider_CreateInstance(
  IUnknown *outer, DWORD flags, REFIID riid, void **ppv)
{
  return CreateVolatilePropertyStore(riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI CAlphabeticalCategorizer_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CDriveSizeCategorizer_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CDriveTypeCategorizer_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CFreeSpaceCategorizer_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CPercentCategorizer_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CRatingsCategorizer_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CSizeCategorizer_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CTimeCategorizer_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CCategorizerFactory_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CCategoryProvider_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CCategoryProvider_CreateWithParams(
  const CLSID *def_cat, const void *cat_list, const void *prop_list,
  IUnknown *site, IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CFolderInfoTip_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return CreateVolatilePropertyStore(riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CFileOperationRecorder_CreateInstance(
  IUnknown *outer, DWORD flags, REFIID riid, void **ppv)
{
  return FileOperationCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CFSTransfer_CreateInstance(
  IUnknown *outer, HWND hwnd, DWORD flags, REFIID riid, void **ppv)
{
  return FileOperationCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CSecurityEditor_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return CreateVolatilePropertyStore(riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CSidResolver_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return CreateVolatilePropertyStore(riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CItemStore_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CItemStoreFilter_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CItemHandlerCache_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CItemSetOperations_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CPinnedPeopleList_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CApplyPropertiesUndoUnit_CreateInstance(
  IUnknown *outer, REFIID riid, void **ppv)
{
  return CreateVolatilePropertyStore(riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CCachedShellItem_CreateInstance(
  IShellFolder *psf, PCUITEMID_CHILD pidl, IPropertyStore *store,
  IUnknown *outer, REFIID riid, void **ppv)
{
  return SHCreateItemWithParent(nullptr, psf, pidl, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CCollectionFactory_CreateInstance(
  IUnknown *a1, IUnknown *a2, IUnknown *a3, IUnknown *a4, IUnknown *a5,
  IUnknown *a6, IUnknown *a7, IUnknown *a8, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(nullptr, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CFilterEventSink_CreateInstance(
  IUnknown *outer, DWORD flags, REFIID riid, void **ppv)
{
  return ObjectCollectionCreate(outer, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CFolderExtractImage_Create(
  IShellFolder *psf, PCUITEMID_CHILD pidl, REFIID riid, void **ppv)
{
  return SHCreateItemWithParent(nullptr, psf, pidl, riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CViewSettings_CreateInstance(
  IUnknown *outer, DWORD flags, IUnknown *site, REFIID riid, void **ppv)
{
  return CreateVolatilePropertyStore(riid, ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CTaskAddDoc_Create(
  PCIDLIST_ABSOLUTE pidl, PCWSTR path, IUnknown **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  return ObjectCollectionCreate(nullptr, &IID_IUnknown, (void **)ppv);
}
DECLSPEC_EXPORT HRESULT WINAPI CTaskEnumHKCR_Create(IUnknown **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  return ObjectCollectionCreate(nullptr, &IID_IUnknown, (void **)ppv);
}
