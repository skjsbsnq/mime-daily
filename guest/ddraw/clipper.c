/*
 * IDirectDrawClipper: clips to a window's client area or to a list of
 * rectangles. each mime window is a host window, so its visible region is
 * its client area.
 */
#include "ddraw_private.h"

static const IDirectDrawClipperVtbl clipper_vtbl;

DDCLIP *DdClipFromIface(void *iface)
{
    if (!iface || *(const void **)iface != &clipper_vtbl)
        return nullptr;
    DDCLIP *c = CONTAINING_RECORD(iface, DDCLIP, iface);
    return c->magic == CLIP_MAGIC ? c : nullptr;
}

/* clippers from DirectDrawCreateClipper belong to no object and live on their own. */
static LIST_ENTRY g_loose = {&g_loose, &g_loose};

HRESULT DdCreateClipper(DDRAW *dd, DWORD flags, DDCLIP **out, BOOL initialized)
{
    *out = nullptr;
    if (flags)
        return DDERR_INVALIDPARAMS;
    DDCLIP *c = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*c));
    if (!c)
        return DDERR_OUTOFMEMORY;
    c->iface.lpVtbl = &clipper_vtbl;
    c->ref = 1;
    c->magic = CLIP_MAGIC;
    c->dd = dd;
    c->initialized = initialized;
    InsertTailList(dd ? &dd->clippers : &g_loose, &c->links);
    *out = c;
    return DD_OK;
}

void DdClipKill(DDCLIP *c)
{
    RemoveEntryList(&c->links);
    InsertTailList(&g_loose, &c->links);
    c->dd = nullptr;
}

static BOOL region_extent(DWORD count, SIZE_T *size)
{
    const SIZE_T header = sizeof(RGNDATAHEADER), rect = sizeof(RECT);
    if (count > (~(DWORD)0 - (DWORD)header) / (DWORD)rect ||
        (SIZE_T)count > (SIZE_MAX - header) / rect)
        return FALSE;
    *size = header + (SIZE_T)count * rect;
    return TRUE;
}

static RGNDATA *make_region(const RECT *rects, DWORD count)
{
    SIZE_T size;
    if (!region_extent(count, &size))
        return nullptr;
    RGNDATA *r = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
    if (!r)
        return nullptr;
    r->rdh.dwSize = sizeof(RGNDATAHEADER);
    r->rdh.iType = RDH_RECTANGLES;
    r->rdh.nCount = count;
    r->rdh.nRgnSize = (DWORD)(size - sizeof(RGNDATAHEADER));
    SetRectEmpty(&r->rdh.rcBound);
    if (count)
        memcpy(r->Buffer, rects, size - sizeof(RGNDATAHEADER));
    for (DWORD i = 0; i < count; i++)
        UnionRect(&r->rdh.rcBound, &r->rdh.rcBound, &rects[i]);
    return r;
}

/* client area in screen coordinates, FALSE when minimized. */
static BOOL window_rect(HWND window, RECT *rect)
{
    if (!IsWindow(window) || IsIconic(window) || !GetClientRect(window, rect))
        return FALSE;
    MapWindowPoints(window, nullptr, (POINT *)rect, 2);
    return TRUE;
}

/* cuts each rectangle to the bounds and drops empty ones. the header's bounds stay. */
static void clip_to(RGNDATA *r, const RECT *bounds)
{
    if (!bounds)
        return;
    RECT inside;
    if (IntersectRect(&inside, &r->rdh.rcBound, bounds) && EqualRect(&inside, &r->rdh.rcBound))
        return;
    RECT *rects = (RECT *)r->Buffer;
    DWORD count = r->rdh.nRgnSize / sizeof(RECT);
    if (count > r->rdh.nCount)
        count = r->rdh.nCount;
    DWORD n = 0;
    for (DWORD i = 0; i < count; i++)
        if (IntersectRect(&rects[n], &rects[i], bounds))
            n++;
    r->rdh.nCount = n;
}

RGNDATA *DdClipRegion(DDCLIP *c, const RECT *bounds)
{
    RGNDATA *r = nullptr;
    if (c->window) {
        RECT rect;
        if (!window_rect(c->window, &rect))
            return make_region(nullptr, 0);
        r = make_region(&rect, 1);
    } else if (c->list) {
        SIZE_T size;
        if (!region_extent(c->list->rdh.nCount, &size))
            return nullptr;
        r = HeapAlloc(GetProcessHeap(), 0, size);
        if (r)
            memcpy(r, c->list, size);
    }
    if (r)
        clip_to(r, bounds);
    return r;
}

static HRESULT STDMETHODCALLTYPE clipper_query(IDirectDrawClipper *This, REFIID riid, void **out)
{
    DDCLIP *c = DdClipFromIface(This);
    if (!c || !riid || !out)
        return DDERR_INVALIDPARAMS;
    *out = nullptr;
    if (!IsEqualGUID(riid, &IID_IUnknown) && !IsEqualGUID(riid, &IID_IDirectDrawClipper))
        return E_NOINTERFACE;
    DdEnter();
    c->ref++;
    *out = This;
    return DdLeave(DD_OK);
}

static ULONG STDMETHODCALLTYPE clipper_add_ref(IDirectDrawClipper *This)
{
    DDCLIP *c = DdClipFromIface(This);
    if (!c)
        return 0;
    DdEnter();
    ULONG ref = (ULONG)++c->ref;
    DdLeave(DD_OK);
    return ref;
}

static ULONG STDMETHODCALLTYPE clipper_release(IDirectDrawClipper *This)
{
    DDCLIP *c = DdClipFromIface(This);
    if (!c)
        return 0;
    DdEnter();
    ULONG ref = (ULONG)--c->ref;
    if (ref) {
        DdLeave(DD_OK);
        return ref;
    }
    void *owner = c->owner;
    RemoveEntryList(&c->links);
    HeapFree(GetProcessHeap(), 0, c->list);
    c->magic = 0;
    HeapFree(GetProcessHeap(), 0, c);
    DdLeave(DD_OK);
    if (owner)
        ((IUnknown *)owner)->lpVtbl->Release(owner);
    return 0;
}

static DDCLIP *enter(IDirectDrawClipper *This, HRESULT *hr)
{
    DDCLIP *c = DdClipFromIface(This);
    if (!c) {
        *hr = DDERR_INVALIDPARAMS;
        return nullptr;
    }
    DdEnter();
    if (!c->initialized) {
        *hr = DdLeave(DDERR_NOTINITIALIZED);
        return nullptr;
    }
    *hr = DD_OK;
    return c;
}

static HRESULT STDMETHODCALLTYPE clipper_get_clip_list(IDirectDrawClipper *This, LPRECT rect, LPRGNDATA data,
                                                       LPDWORD size)
{
    HRESULT hr;
    DDCLIP *c = enter(This, &hr);
    if (!c)
        return hr;
    if (!size)
        return DdLeave(DDERR_INVALIDPARAMS);
    if (!c->window && !c->list)
        return DdLeave(DDERR_NOCLIPLIST);
    RGNDATA *r = DdClipRegion(c, nullptr);
    if (!r)
        return DdLeave(DDERR_GENERIC);
    SIZE_T needed;
    if (!region_extent(r->rdh.nCount, &needed)) {
        HeapFree(GetProcessHeap(), 0, r);
        return DdLeave(DDERR_GENERIC);
    }
    if (!data) {
        *size = (DWORD)needed;
    } else if (*size < sizeof(RGNDATAHEADER) || (SIZE_T)*size < needed) {
        *size = (DWORD)needed;
        hr = DDERR_REGIONTOOSMALL;
    } else {
        memcpy(data, r, needed);
        clip_to(data, rect);
    }
    HeapFree(GetProcessHeap(), 0, r);
    return DdLeave(hr);
}

static HRESULT STDMETHODCALLTYPE clipper_get_hwnd(IDirectDrawClipper *This, HWND *window)
{
    HRESULT hr;
    DDCLIP *c = enter(This, &hr);
    if (!c)
        return hr;
    if (!window)
        return DdLeave(DDERR_INVALIDPARAMS);
    *window = c->window;
    return DdLeave(DD_OK);
}

/* a clipper from CoCreateInstance joins the object it is initialized with, without referencing it. */
static HRESULT STDMETHODCALLTYPE clipper_initialize(IDirectDrawClipper *This, LPDIRECTDRAW ddraw, DWORD flags)
{
    DDCLIP *c = DdClipFromIface(This);
    if (!c)
        return DDERR_INVALIDPARAMS;
    DdEnter();
    if (c->initialized)
        return DdLeave(DDERR_ALREADYINITIALIZED);
    if (flags)
        return DdLeave(DDERR_INVALIDPARAMS);
    DDRAW *dd = DdFromIface(ddraw);
    if (dd) {
        RemoveEntryList(&c->links);
        InsertTailList(&dd->clippers, &c->links);
        c->dd = dd;
    }
    c->initialized = TRUE;
    return DdLeave(DD_OK);
}

static HRESULT STDMETHODCALLTYPE clipper_is_clip_list_changed(IDirectDrawClipper *This, BOOL *changed)
{
    HRESULT hr;
    DDCLIP *c = enter(This, &hr);
    if (!c)
        return hr;
    if (!changed)
        return DdLeave(DDERR_INVALIDPARAMS);
    *changed = TRUE;
    return DdLeave(DD_OK);
}

/* clippers of the first IDirectDraw take any header, later ones want rectangles. */
static HRESULT STDMETHODCALLTYPE clipper_set_clip_list(IDirectDrawClipper *This, LPRGNDATA data, DWORD flags)
{
    HRESULT hr;
    DDCLIP *c = enter(This, &hr);
    if (!c)
        return hr;
    if (flags)
        return DdLeave(DDERR_INVALIDPARAMS);
    if (data && (!data->rdh.nCount ||
                 (c->version != DDV1 && (data->rdh.dwSize < sizeof(RGNDATAHEADER) || data->rdh.iType != RDH_RECTANGLES))))
        return DdLeave(DDERR_INVALIDCLIPLIST);
    if (c->window)
        return DdLeave(DDERR_CLIPPERISUSINGHWND);
    RGNDATA *copy = nullptr;
    if (data) {
        SIZE_T size;
        if (!region_extent(data->rdh.nCount, &size) ||
            (SIZE_T)data->rdh.nRgnSize < size - sizeof(RGNDATAHEADER))
            return DdLeave(DDERR_INVALIDCLIPLIST);
        copy = HeapAlloc(GetProcessHeap(), 0, size);
        if (!copy)
            return DdLeave(DDERR_OUTOFMEMORY);
        memcpy(copy, data, size);
        copy->rdh.nRgnSize = (DWORD)(size - sizeof(RGNDATAHEADER));
    }
    HeapFree(GetProcessHeap(), 0, c->list);
    c->list = copy;
    return DdLeave(DD_OK);
}

static HRESULT STDMETHODCALLTYPE clipper_set_hwnd(IDirectDrawClipper *This, DWORD flags, HWND window)
{
    HRESULT hr;
    DDCLIP *c = enter(This, &hr);
    if (!c)
        return hr;
    if (flags || (window && !IsWindow(window)))
        return DdLeave(DDERR_INVALIDPARAMS);
    c->window = window;
    return DdLeave(DD_OK);
}

static const IDirectDrawClipperVtbl clipper_vtbl = {
    clipper_query,      clipper_add_ref,     clipper_release,
    clipper_get_clip_list, clipper_get_hwnd, clipper_initialize,
    clipper_is_clip_list_changed, clipper_set_clip_list, clipper_set_hwnd,
};
