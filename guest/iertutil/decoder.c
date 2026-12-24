/*
 * Windows.Foundation.WwwFormUrlDecoder: the fields of a query in their order, "+" read as a space and escapes as
 * utf-8, a name without "=" given an empty value. it is the IVectorView of its entries, and finds the first value
 * of a name.
 */
#include "iertutil_private.h"
#include <rtl.h>

typedef struct ENTRY {
    WRT_AGILE Object;
    HSTRING Name, Value;
} ENTRY;

typedef struct DECODER {
    WRT_AGILE Object;
    WRT_CLASS Class;
    IUnknown **Entries;
    UINT32 Count, Index;
} DECODER;

static HRESULT STDMETHODCALLTYPE entry_name(void *This, HSTRING *out)
{
    if (!out)
        return E_POINTER;
    return WindowsDuplicateString(((ENTRY *)((WRT_IFACE *)This)->Owner)->Name, out);
}

static HRESULT STDMETHODCALLTYPE entry_value(void *This, HSTRING *out)
{
    if (!out)
        return E_POINTER;
    return WindowsDuplicateString(((ENTRY *)((WRT_IFACE *)This)->Owner)->Value, out);
}

static const void *const g_entry_vtbl[] = {WRT_SLOTS_INSPECTABLE, entry_name, entry_value};

static void entry_destroy(WRT_OBJECT *object)
{
    ENTRY *e = (ENTRY *)object;
    WindowsDeleteString(e->Name);
    WindowsDeleteString(e->Value);
    HeapFree(GetProcessHeap(), 0, e);
}

static const WRT_CLASS g_entry_class = {L"Windows.Foundation.WwwFormUrlDecoderEntry", 1,
                                        {&IID_IWwwFormUrlDecoderEntry}, 0, entry_destroy};

static int hex_digit(WCHAR c)
{
    if (c >= L'0' && c <= L'9')
        return c - L'0';
    if (c >= L'a' && c <= L'f')
        return c - L'a' + 10;
    if (c >= L'A' && c <= L'F')
        return c - L'A' + 10;
    return -1;
}

static HRESULT decode(const WCHAR *text, SIZE_T length, HSTRING *out)
{
  WCHAR stack_res[256];
  BYTE stack_bytes[256];
  WCHAR *result = stack_res;
  BYTE *bytes = stack_bytes;

  if (length >= RTL_NUMBER_OF(stack_res)) {
    result = HeapAlloc(GetProcessHeap(), 0, (length + 1) * sizeof(WCHAR));
    bytes = HeapAlloc(GetProcessHeap(), 0, length + 1);
    if (!result || !bytes) {
      HeapFree(GetProcessHeap(), 0, result);
      HeapFree(GetProcessHeap(), 0, bytes);
      return E_OUTOFMEMORY;
    }
  }

  SIZE_T n = 0;
  for (SIZE_T i = 0; i < length;) {
    if (text[i] == L'+') {
      result[n++] = L' ';
      i++;
      continue;
    }
    SIZE_T count = 0;
    SIZE_T j = i;
    while (j + 2 < length && text[j] == L'%' &&
           hex_digit(text[j + 1]) >= 0 && hex_digit(text[j + 2]) >= 0) {
      bytes[count++] = (BYTE)(
          hex_digit(text[j + 1]) << 4 | hex_digit(text[j + 2]));
      j += 3;
    }
    int wide = count ? MultiByteToWideChar(
                         CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)bytes,
                         (int)count, result + n, (int)(length + 1 - n)
                       )
                     : 0;
    if (wide > 0) {
      n += (SIZE_T)wide;
      i = j;
    }
    else {
      result[n++] = text[i++];
    }
  }

  HRESULT hr = WindowsCreateString(result, (UINT32)n, out);
  if (result != stack_res) {
    HeapFree(GetProcessHeap(), 0, result);
    HeapFree(GetProcessHeap(), 0, bytes);
  }
  return hr;
}

static DECODER *decoder_of(void *iface)
{
    return (DECODER *)((WRT_IFACE *)iface)->Owner;
}

/* the value of the first field of that name; a name that is not there is an invalid argument. */
static HRESULT STDMETHODCALLTYPE decoder_first_value(void *This, HSTRING name, HSTRING *out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    DECODER *d = decoder_of(This);
    for (UINT32 i = 0; i < d->Count; i++) {
        ENTRY *e = (ENTRY *)((WRT_IFACE *)d->Entries[i])->Owner;
        INT32 order = 1;
        if (SUCCEEDED(WindowsCompareStringOrdinal(e->Name, name, &order)) && !order)
            return WindowsDuplicateString(e->Value, out);
    }
    return E_INVALIDARG;
}

static HRESULT STDMETHODCALLTYPE view_get_at(void *This, UINT32 index, IUnknown **out)
{
    if (!out)
        return E_POINTER;
    DECODER *d = decoder_of(This);
    *out = index < d->Count ? d->Entries[index] : nullptr;
    if (*out)
        (*out)->lpVtbl->AddRef(*out);
    return *out ? S_OK : E_BOUNDS_;
}

static HRESULT STDMETHODCALLTYPE view_get_size(void *This, UINT32 *out)
{
    if (!out)
        return E_POINTER;
    *out = decoder_of(This)->Count;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE view_index_of(void *This, IUnknown *value, UINT32 *index, BOOLEAN *found)
{
    if (!index || !found)
        return E_POINTER;
    DECODER *d = decoder_of(This);
    *index = 0;
    *found = FALSE;
    IUnknown *want = nullptr;
    if (value && SUCCEEDED(value->lpVtbl->QueryInterface(value, &IID_IUnknown, (void **)&want)))
        want->lpVtbl->Release(want);
    for (UINT32 i = 0; i < d->Count && !*found; i++)
        if (d->Entries[i] == want) {
            *index = i;
            *found = TRUE;
        }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE view_get_many(void *This, UINT32 start, UINT32 capacity, IUnknown **items,
                                               UINT32 *actual)
{
    if (!actual || (capacity && !items))
        return E_POINTER;
    DECODER *d = decoder_of(This);
    *actual = 0;
    if (start > d->Count)
        return E_BOUNDS_;
    for (UINT32 i = start; i < d->Count && *actual < capacity; i++) {
        items[*actual] = d->Entries[i];
        d->Entries[i]->lpVtbl->AddRef(d->Entries[i]);
        (*actual)++;
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE iterator_current(void *This, IUnknown **out)
{
    return view_get_at(This, decoder_of(This)->Index, out);
}

static HRESULT STDMETHODCALLTYPE iterator_has(void *This, BOOLEAN *out)
{
    if (!out)
        return E_POINTER;
    *out = decoder_of(This)->Index < decoder_of(This)->Count;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE iterator_next(void *This, BOOLEAN *out)
{
    if (!out)
        return E_POINTER;
    DECODER *d = decoder_of(This);
    if (d->Index < d->Count)
        d->Index++;
    *out = d->Index < d->Count;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE iterator_many(void *This, UINT32 capacity, IUnknown **items, UINT32 *actual)
{
    DECODER *d = decoder_of(This);
    HRESULT hr = view_get_many(This, d->Index, capacity, items, actual);
    if (SUCCEEDED(hr))
        d->Index += *actual;
    return hr;
}

static HRESULT copy_of(DECODER *d, BOOL iterator, void **out);

static HRESULT STDMETHODCALLTYPE view_first(void *This, void **out)
{
    if (!out)
        return E_POINTER;
    return copy_of(decoder_of(This), TRUE, out);
}

static const void *const g_decoder_vtbl[] = {WRT_SLOTS_INSPECTABLE, decoder_first_value};
static const void *const g_view_vtbl[] = {WRT_SLOTS_INSPECTABLE, view_get_at, view_get_size, view_index_of,
                                          view_get_many};
static const void *const g_iterable_vtbl[] = {WRT_SLOTS_INSPECTABLE, view_first};
static const void *const g_iterator_vtbl[] = {WRT_SLOTS_INSPECTABLE, iterator_current, iterator_has, iterator_next,
                                              iterator_many};

static void decoder_destroy(WRT_OBJECT *object)
{
    DECODER *d = (DECODER *)object;
    for (UINT32 i = 0; i < d->Count; i++)
        d->Entries[i]->lpVtbl->Release(d->Entries[i]);
    HeapFree(GetProcessHeap(), 0, d->Entries);
    HeapFree(GetProcessHeap(), 0, d);
}

static DECODER *decoder_alloc(BOOL iterator, UINT32 capacity)
{
    DECODER *d = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*d));
    if (!d)
        return nullptr;
    d->Entries = HeapAlloc(GetProcessHeap(), 0, (capacity ? capacity : 1) * sizeof(IUnknown *));
    if (!d->Entries) {
        HeapFree(GetProcessHeap(), 0, d);
        return nullptr;
    }
    if (iterator) {
        d->Class = (WRT_CLASS){L"Windows.Foundation.Collections.IIterator`1<Windows.Foundation."
                               L"IWwwFormUrlDecoderEntry>",
                               1, {&IID_IIterator_WwwFormUrlDecoderEntry}, 0, decoder_destroy};
        const void *vtables[] = {g_iterator_vtbl};
        WrtAgileInit(&d->Object, &d->Class, vtables);
    } else {
        d->Class = (WRT_CLASS){L"Windows.Foundation.WwwFormUrlDecoder",
                               3,
                               {&IID_IWwwFormUrlDecoderRuntimeClass, &IID_IVectorView_WwwFormUrlDecoderEntry,
                                &IID_IIterable_WwwFormUrlDecoderEntry},
                               0,
                               decoder_destroy};
        const void *vtables[] = {g_decoder_vtbl, g_view_vtbl, g_iterable_vtbl};
        WrtAgileInit(&d->Object, &d->Class, vtables);
    }
    return d;
}

static HRESULT copy_of(DECODER *d, BOOL iterator, void **out)
{
    DECODER *copy = decoder_alloc(iterator, d->Count);
    if (!copy)
        return E_OUTOFMEMORY;
    for (UINT32 i = 0; i < d->Count; i++) {
        copy->Entries[copy->Count++] = d->Entries[i];
        d->Entries[i]->lpVtbl->AddRef(d->Entries[i]);
    }
    *out = WrtAgileIface(&copy->Object);
    return S_OK;
}

HRESULT IeDecoderNew(const WCHAR *query, SIZE_T length, void **out)
{
    *out = nullptr;
    if (length && *query == L'?') {
        query++;
        length--;
    }
    UINT32 fields = 1;
    for (SIZE_T i = 0; i < length; i++)
        fields += query[i] == L'&';
    DECODER *d = decoder_alloc(FALSE, fields);
    if (!d)
        return E_OUTOFMEMORY;
    HRESULT hr = S_OK;
    for (SIZE_T start = 0; SUCCEEDED(hr) && start < length;) {
        SIZE_T end = start;
        while (end < length && query[end] != L'&')
            end++;
        if (end > start) {
            SIZE_T equals = start;
            while (equals < end && query[equals] != L'=')
                equals++;
            ENTRY *e = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*e));
            if (!e) {
                hr = E_OUTOFMEMORY;
                break;
            }
            const void *vtables[] = {g_entry_vtbl};
            WrtAgileInit(&e->Object, &g_entry_class, vtables);
            d->Entries[d->Count++] = (IUnknown *)WrtAgileIface(&e->Object);
            hr = decode(query + start, equals - start, &e->Name);
            if (SUCCEEDED(hr))
                hr = equals < end ? decode(query + equals + 1, end - equals - 1, &e->Value)
                                  : WindowsCreateString(L"", 0, &e->Value);
        }
        start = end + 1;
    }
    if (FAILED(hr)) {
        WrtAgileRelease((WRT_IFACE *)WrtAgileIface(&d->Object));
        return hr;
    }
    *out = WrtAgileIface(&d->Object);
    return S_OK;
}

/* ------------------------------------------------------------------ the factory */

static HRESULT STDMETHODCALLTYPE factory_activate(void *This, IInspectable **out)
{
    if (out)
        *out = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE factory_create(void *This, HSTRING query, void **out)
{
    if (!out)
        return E_POINTER;
    UINT32 length;
    const WCHAR *text = WindowsGetStringRawBuffer(query, &length);
    return IeDecoderNew(text, length, out);
}

static const void *const g_activate_vtbl[] = {WRT_SLOTS_INSPECTABLE, factory_activate};
static const void *const g_factory_vtbl[] = {WRT_SLOTS_INSPECTABLE, factory_create};

static void factory_destroy(WRT_OBJECT *object)
{
    HeapFree(GetProcessHeap(), 0, object);
}

static const WRT_CLASS g_factory = {
    nullptr, 2, {&IID_IActivationFactory, &IID_IWwwFormUrlDecoderRuntimeClassFactory}, 0, factory_destroy};

HRESULT IeDecoderFactory(IActivationFactory **out)
{
    WRT_AGILE *f = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*f));
    if (!f)
        return E_OUTOFMEMORY;
    const void *vtables[] = {g_activate_vtbl, g_factory_vtbl};
    WrtAgileInit(f, &g_factory, vtables);
    *out = (IActivationFactory *)WrtAgileIface(f);
    return S_OK;
}
