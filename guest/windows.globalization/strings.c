#include "windows_globalization_private.h"

/* IVectorView<String> over strings that never change, with its IIterable. */
typedef struct STRINGS {
    WRT_AGILE Object;
    HSTRING *Items;
    UINT32 Count;
} STRINGS;

static STRINGS *strings_of(void *iface)
{
    return (STRINGS *)((WRT_IFACE *)iface)->Owner;
}

static HRESULT STDMETHODCALLTYPE get_at(void *This, UINT32 index, HSTRING *out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    STRINGS *s = strings_of(This);
    return index < s->Count ? WindowsDuplicateString(s->Items[index], out) : E_BOUNDS;
}

static HRESULT STDMETHODCALLTYPE get_size(void *This, UINT32 *out)
{
    if (!out)
        return E_POINTER;
    *out = strings_of(This)->Count;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE index_of(void *This, HSTRING value, UINT32 *index, BOOLEAN *found)
{
    if (!index || !found)
        return E_POINTER;
    STRINGS *s = strings_of(This);
    *index = 0;
    *found = FALSE;
    for (UINT32 i = 0; i < s->Count && !*found; i++) {
        INT32 order = 1;
        if (SUCCEEDED(WindowsCompareStringOrdinal(s->Items[i], value, &order)) && !order) {
            *index = i;
            *found = TRUE;
        }
    }
    return S_OK;
}

/* measured on windows 11: a start at the size gives nothing, one past it is out of bounds. */
static HRESULT STDMETHODCALLTYPE get_many(void *This, UINT32 start, UINT32 capacity, HSTRING *items, UINT32 *actual)
{
    if (!actual || (capacity && !items))
        return E_POINTER;
    STRINGS *s = strings_of(This);
    *actual = 0;
    HRESULT hr = start <= s->Count ? S_OK : E_BOUNDS;
    for (UINT32 i = start; SUCCEEDED(hr) && i < s->Count && *actual < capacity; i++) {
        hr = WindowsDuplicateString(s->Items[i], &items[*actual]);
        if (SUCCEEDED(hr))
            (*actual)++;
    }
    return hr;
}

/* ------------------------------------------------------------------ iteration */

typedef struct ITERATOR {
    WRT_AGILE Object;
    STRINGS *View;
    UINT32 Index;
} ITERATOR;

static ITERATOR *iterator_of(void *iface)
{
    return (ITERATOR *)((WRT_IFACE *)iface)->Owner;
}

static HRESULT STDMETHODCALLTYPE iterator_current(void *This, HSTRING *out)
{
    if (!out)
        return E_POINTER;
    ITERATOR *it = iterator_of(This);
    *out = nullptr;
    return it->Index < it->View->Count ? WindowsDuplicateString(it->View->Items[it->Index], out) : E_BOUNDS;
}

static HRESULT STDMETHODCALLTYPE iterator_has(void *This, BOOLEAN *out)
{
    if (!out)
        return E_POINTER;
    ITERATOR *it = iterator_of(This);
    *out = it->Index < it->View->Count;
    return S_OK;
}

/* measured on windows 11: the move from the last item succeeds, a move at the end is out of bounds. */
static HRESULT STDMETHODCALLTYPE iterator_next(void *This, BOOLEAN *out)
{
    if (!out)
        return E_POINTER;
    ITERATOR *it = iterator_of(This);
    *out = FALSE;
    if (it->Index >= it->View->Count)
        return E_BOUNDS;
    it->Index++;
    *out = it->Index < it->View->Count;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE iterator_many(void *This, UINT32 capacity, HSTRING *items, UINT32 *actual)
{
    if (!actual || (capacity && !items))
        return E_POINTER;
    ITERATOR *it = iterator_of(This);
    UINT32 n = 0;
    HRESULT hr = S_OK;
    while (n < capacity && it->Index < it->View->Count && SUCCEEDED(hr)) {
        hr = WindowsDuplicateString(it->View->Items[it->Index], &items[n]);
        if (SUCCEEDED(hr)) {
            n++;
            it->Index++;
        }
    }
    *actual = n;
    return hr;
}

static const void *const g_iterator_vtbl[] = {WRT_SLOTS_INSPECTABLE, iterator_current, iterator_has, iterator_next,
                                              iterator_many};

static void iterator_destroy(WRT_OBJECT *object)
{
    ITERATOR *it = (ITERATOR *)object;
    WrtAgileRelease(&it->View->Object.Base.Ifaces[0]);
    HeapFree(GetProcessHeap(), 0, it);
}

static const WRT_CLASS g_iterator_class = {L"Windows.Foundation.Collections.IIterator`1<String>",
                                           2,
                                           {&IID_IIterator_String, &IID_IWeakReferenceSource},
                                           0,
                                           iterator_destroy};

static HRESULT STDMETHODCALLTYPE first(void *This, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    ITERATOR *it = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*it));
    if (!it)
        return E_OUTOFMEMORY;
    WrtAgileAddRef((WRT_IFACE *)This);
    it->View = strings_of(This);
    const void *vtables[] = {g_iterator_vtbl, &WrtWeakSourceVtbl};
    WrtAgileInit(&it->Object, &g_iterator_class, vtables);
    *out = WrtAgileIface(&it->Object);
    return S_OK;
}

static const void *const g_view_vtbl[] = {WRT_SLOTS_INSPECTABLE, get_at, get_size, index_of, get_many};
static const void *const g_iterable_vtbl[] = {WRT_SLOTS_INSPECTABLE, first};

static void strings_destroy(WRT_OBJECT *object)
{
    STRINGS *s = (STRINGS *)object;
    for (UINT32 i = 0; i < s->Count; i++)
        WindowsDeleteString(s->Items[i]);
    HeapFree(GetProcessHeap(), 0, s->Items);
    HeapFree(GetProcessHeap(), 0, s);
}

/* measured on windows 11: the view lists IWeakReferenceSource between the collection and its iterable. */
static const WRT_CLASS g_view_class = {L"Windows.Foundation.Collections.IVectorView`1<String>",
                                       3,
                                       {&IID_IVectorView_String, &IID_IWeakReferenceSource, &IID_IIterable_String},
                                       0,
                                       strings_destroy};

HRESULT StringsView(const WCHAR *const *items, UINT32 count, void **out)
{
    *out = nullptr;
    STRINGS *s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));
    if (!s)
        return E_OUTOFMEMORY;
    const void *vtables[] = {g_view_vtbl, &WrtWeakSourceVtbl, g_iterable_vtbl};
    WrtAgileInit(&s->Object, &g_view_class, vtables);
    HRESULT hr = S_OK;
    if (count && !(s->Items = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, count * sizeof(HSTRING))))
        hr = E_OUTOFMEMORY;
    for (UINT32 i = 0; i < count && SUCCEEDED(hr); i++) {
        hr = WindowsCreateString(items[i], (UINT32)wcslen(items[i]), &s->Items[i]);
        if (SUCCEEDED(hr))
            s->Count++;
    }
    if (FAILED(hr)) {
        WrtAgileRelease(&s->Object.Base.Ifaces[0]);
        return hr;
    }
    *out = WrtAgileIface(&s->Object);
    return S_OK;
}
