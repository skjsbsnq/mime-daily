/*
 * the shell's drag and drop helpers: a source's drag image, the window showing it over a target, SHDoDragDrop and
 * SHCreateStdEnumFmtEtc.
 *
 * the image goes into the data object in the two Windows formats. "DragImageBits" is a header with the size, hot
 * spot, bitmap handle and color key, then 32 bit premultiplied pixels bottom row first. "DragContext" is 16 bytes
 * whose second word says the bits are there. the target helper shows them in a layered window that follows the
 * pointer. when the host takes a drag over, ole32 reads the same formats to give the compositor the image.
 */
#include "shell32_private.h"
#include <mime/win32/shobjidl_ui.h>
#include <mime/win32/oleidl.h>

#ifndef CLR_NONE
#define CLR_NONE 0xFFFFFFFFL
#endif

typedef struct _IMAGE_BITS {
    LONG Width, Height;
    LONG OffsetX, OffsetY;
    DWORD Bitmap;   /* the handle the image came from, unused. */
    COLORREF Key;
    DWORD Pixels[1]; /* bottom row first, premultiplied. */
} IMAGE_BITS;

#define IMAGE_HEADER 24

/* shell32 does not import ole32, which programs using the helpers have loaded already. */
static FARPROC ole_proc(const char *name)
{
    HMODULE ole = LoadLibraryW(L"ole32.dll");
    return ole ? GetProcAddress(ole, name) : nullptr;
}

static void release_medium(STGMEDIUM *medium)
{
    typedef void(WINAPI * RELEASE)(STGMEDIUM *);
    RELEASE release = (RELEASE)(void *)ole_proc("ReleaseStgMedium");
    if (release)
        release(medium);
}

static HRESULT make_stream(IStream **stream)
{
    typedef HRESULT(WINAPI * CREATE)(HGLOBAL, BOOL, IStream **);
    CREATE create = (CREATE)(void *)ole_proc("CreateStreamOnHGlobal");
    return create ? create(nullptr, TRUE, stream) : E_NOTIMPL;
}

static UINT register_format(UINT *cache, LPCWSTR name)
{
    if (!*cache)
        *cache = RegisterClipboardFormatW(name);
    return *cache;
}

static UINT image_format(void)
{
    static UINT format;
    return register_format(&format, L"DragImageBits");
}

static UINT context_format(void)
{
    static UINT format;
    return register_format(&format, L"DragContext");
}

static UINT flags_format(void)
{
    static UINT format;
    return register_format(&format, L"DragSourceHelperFlags");
}

static UINT window_format(void)
{
    static UINT format;
    return register_format(&format, L"DragWindow");
}

static UINT layered_format(void)
{
    static UINT format;
    return register_format(&format, L"DragIsShowingLayered");
}

/* a DWORD in its own data object format, which the source reads to see what the helper shows. */
static void set_dword(IDataObject *data, UINT format, DWORD value)
{
    if (!data || !format)
        return;
    HGLOBAL global = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    DWORD *p = global ? GlobalLock(global) : nullptr;
    if (!p) {
        if (global)
            GlobalFree(global);
        return;
    }
    *p = value;
    GlobalUnlock(global);
    FORMATETC fetc = {(CLIPFORMAT)format, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium = {};
    medium.tymed = TYMED_HGLOBAL;
    medium.hGlobal = global;
    if (FAILED(data->lpVtbl->SetData(data, &fetc, &medium, TRUE)))
        GlobalFree(global);
}

/*
 * a pixel with no alpha but some color gets full alpha, and pixels within 5 of the color key on every channel go
 * clear. an image over 300 pixels either way fades from its hot spot to its far edges. then alpha is cut to three
 * quarters and the colors premultiplied, like the Windows default. the rounding is a guess.
 */
static IMAGE_BITS *bits_from_bitmap(HBITMAP bitmap, SIZE size, POINT offset, COLORREF key)
{
    BITMAP info;
    if (!bitmap || !GetObjectW(bitmap, sizeof(info), &info) || info.bmWidth <= 0 || info.bmHeight <= 0)
        return nullptr;
    LONG width = info.bmWidth, height = info.bmHeight;
    SIZE_T count = (SIZE_T)width * height;
    IMAGE_BITS *bits = ShAlloc(sizeof(IMAGE_BITS) + count * 4);
    if (!bits)
        return nullptr;
    bits->Width = width;
    bits->Height = height;
    bits->OffsetX = offset.x;
    bits->OffsetY = offset.y;
    bits->Bitmap = 0;
    bits->Key = key;
    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = height;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    HDC dc = GetDC(nullptr);
    int lines = GetDIBits(dc, bitmap, 0, (UINT)height, bits->Pixels, &bmi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    if (lines != height) {
        ShFree(bits);
        return nullptr;
    }
    (void)size;
    LONG max_x = offset.x > width - offset.x ? offset.x : width - offset.x;
    LONG max_y = offset.y > height - offset.y ? offset.y : height - offset.y;
    BOOL fade = (width > 300 || height > 300) && max_x > 0 && max_y > 0;
    for (LONG row = 0; row < height; row++) {
        LONG top_row = height - 1 - row;
        for (LONG x = 0; x < width; x++) {
            DWORD *pixel = &bits->Pixels[(SIZE_T)row * width + x];
            DWORD p = *pixel;
            if (!(p >> 24) && p)
                p |= 0xFF000000u;
            if (key != CLR_NONE) {
                LONG b = (LONG)(p & 0xFF), g = (LONG)((p >> 8) & 0xFF), r = (LONG)((p >> 16) & 0xFF);
                if (b - (LONG)GetBValue(key) >= -5 && b - (LONG)GetBValue(key) <= 5 &&
                    g - (LONG)GetGValue(key) >= -5 && g - (LONG)GetGValue(key) <= 5 &&
                    r - (LONG)GetRValue(key) >= -5 && r - (LONG)GetRValue(key) <= 5)
                    p = 0;
            }
            if (fade && (p >> 24)) {
                LONG dx = x - offset.x, dy = top_row + 1 - offset.y;
                if (dx < 0)
                    dx = -dx;
                if (dy < 0)
                    dy = -dy;
                LONG64 kx = 100000 - 100000LL * dx / max_x, ky = 100000 - 100000LL * dy / max_y;
                LONG64 a = kx * ky * (p >> 24) / 10000000000LL;
                a = a < 0 ? 0 : a > 255 ? 255 : a;
                p = (p & 0x00FFFFFFu) | (DWORD)a << 24;
            }
            DWORD a = (p >> 24) * 3 >> 2;
            DWORD r = (((p >> 16) & 0xFF) * a + 255) >> 8, g = (((p >> 8) & 0xFF) * a + 255) >> 8,
                  b = ((p & 0xFF) * a + 255) >> 8;
            *pixel = a << 24 | r << 16 | g << 8 | b;
        }
    }
    return bits;
}

/* the object keeps what it takes, the helper frees the rest. */
static HRESULT give_image(IDataObject *data, IMAGE_BITS *bits, DWORD flags)
{
    SIZE_T size = IMAGE_HEADER + (SIZE_T)bits->Width * bits->Height * 4;
    HGLOBAL global = GlobalAlloc(GHND, size);
    BYTE *p = global ? GlobalLock(global) : nullptr;
    if (!p) {
        if (global)
            GlobalFree(global);
        ShFree(bits);
        return E_OUTOFMEMORY;
    }
    memcpy(p, bits, size);
    GlobalUnlock(global);
    ShFree(bits);
    FORMATETC format = {(CLIPFORMAT)image_format(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium = {};
    medium.tymed = TYMED_HGLOBAL;
    medium.hGlobal = global;
    HRESULT hr = data->lpVtbl->SetData(data, &format, &medium, TRUE);
    if (FAILED(hr)) {
        release_medium(&medium);
        return hr;
    }
    /* the context says whether the layered image is in the object. */
    IStream *stream;
    hr = make_stream(&stream);
    if (FAILED(hr))
        return hr;
    DWORD context[4] = {0, 1, 0, 0};
    hr = stream->lpVtbl->Write(stream, context, sizeof(context), nullptr);
    if (SUCCEEDED(hr)) {
        LARGE_INTEGER zero = {};
        stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_SET, nullptr);
        format.cfFormat = (CLIPFORMAT)context_format();
        format.tymed = TYMED_ISTREAM;
        STGMEDIUM stream_medium = {};
        stream_medium.tymed = TYMED_ISTREAM;
        stream_medium.pstm = stream;
        hr = data->lpVtbl->SetData(data, &format, &stream_medium, TRUE);
        if (FAILED(hr))
            release_medium(&stream_medium);
        stream = nullptr;
    }
    if (stream)
        stream->lpVtbl->Release(stream);
    if (SUCCEEDED(hr) && flags)
        set_dword(data, flags_format(), flags);
    return hr;
}

/* returns a copy, or the object's error when it has no image. */
static HRESULT take_image(IDataObject *data, IMAGE_BITS **out)
{
    *out = nullptr;
    FORMATETC format = {(CLIPFORMAT)context_format(), nullptr, DVASPECT_CONTENT, -1, TYMED_ISTREAM};
    STGMEDIUM medium = {};
    HRESULT hr = data->lpVtbl->GetData(data, &format, &medium);
    if (FAILED(hr))
        return hr;
    DWORD context[4] = {};
    BOOL has_bits = FALSE;
    hr = E_FAIL;
    if (medium.tymed == TYMED_ISTREAM && medium.pstm) {
        LARGE_INTEGER zero = {};
        medium.pstm->lpVtbl->Seek(medium.pstm, zero, STREAM_SEEK_SET, nullptr);
        ULONG read = 0;
        if (SUCCEEDED(medium.pstm->lpVtbl->Read(medium.pstm, context, sizeof(context), &read)) && read == sizeof(context)) {
            has_bits = context[1] != 0;
            hr = S_OK;
        }
        medium.pstm->lpVtbl->Seek(medium.pstm, zero, STREAM_SEEK_SET, nullptr);
    }
    release_medium(&medium);
    if (FAILED(hr))
        return hr;
    format.cfFormat = (CLIPFORMAT)image_format();
    format.tymed = TYMED_HGLOBAL;
    memset(&medium, 0, sizeof(medium));
    hr = data->lpVtbl->GetData(data, &format, &medium);
    if (FAILED(hr))
        return hr;
    hr = E_FAIL;
    if (medium.tymed == TYMED_HGLOBAL && medium.hGlobal) {
        SIZE_T size = GlobalSize(medium.hGlobal);
        const IMAGE_BITS *p = GlobalLock(medium.hGlobal);
        if (p && size >= IMAGE_HEADER && p->Width > 0 && p->Height > 0 && p->Width <= 16384 && p->Height <= 16384) {
            SIZE_T bytes = (SIZE_T)p->Width * p->Height * 4;
            IMAGE_BITS *copy = has_bits && size >= IMAGE_HEADER + bytes ? ShAlloc(IMAGE_HEADER + bytes) : nullptr;
            if (copy) {
                memcpy(copy, p, IMAGE_HEADER + bytes);
                *out = copy;
                hr = S_OK;
            }
        }
        if (p)
            GlobalUnlock(medium.hGlobal);
    }
    release_medium(&medium);
    return hr;
}

/* ------------------------------------------------------------------ image window */

static const WCHAR g_image_class[] = L"SysDragImage";

static LRESULT CALLBACK image_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    /* the image never takes the mouse: whatever is under it is the target. */
    if (message == WM_NCHITTEST)
        return HTTRANSPARENT;
    return DefWindowProcW(window, message, wparam, lparam);
}

static BOOL register_image_class(void)
{
    static BOOL done;
    if (done)
        return TRUE;
    WNDCLASSW c = {0};
    c.lpfnWndProc = image_proc;
    c.hInstance = GetModuleHandleW(nullptr);
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.lpszClassName = g_image_class;
    if (!RegisterClassW(&c) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return FALSE;
    done = TRUE;
    return TRUE;
}

/*
 * a layered topmost window that is never activated, owned by the target's window so the host shows it as that
 * window's popup. the class and styles match the shell's, except for activation.
 */
static HWND make_image_window(const IMAGE_BITS *bits, POINT at, HWND owner)
{
    if (!register_image_class())
        return nullptr;
    HWND window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
                                  g_image_class, L"Drag", WS_POPUP, at.x, at.y, bits->Width, bits->Height, owner, nullptr,
                                  GetModuleHandleW(nullptr), nullptr);
    if (!window)
        return nullptr;
    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = bits->Width;
    bmi.bmiHeader.biHeight = bits->Height;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    void *pixels = nullptr;
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP dib = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &pixels, nullptr, 0);
    BOOL ok = FALSE;
    if (dib && pixels) {
        memcpy(pixels, bits->Pixels, (SIZE_T)bits->Width * bits->Height * 4);
        HGDIOBJ old = SelectObject(dc, dib);
        SIZE size = {bits->Width, bits->Height};
        POINT source = {0, 0};
        BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        ok = UpdateLayeredWindow(window, screen, &at, &size, dc, &source, 0, &blend, ULW_ALPHA);
        SelectObject(dc, old);
    }
    if (dib)
        DeleteObject(dib);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    if (!ok) {
        DestroyWindow(window);
        return nullptr;
    }
    return window;
}

/* ------------------------------------------------------------------ the helper object */

typedef struct _HELPER {
    IDragSourceHelper2 Source;
    IDropTargetHelper Target;
    LONG Refs;
    DWORD Flags;
    /* what the target side shows. */
    IMAGE_BITS *Image;
    HWND Window;
    BOOL Hidden;
    POINT Offset;
    IDataObject *Data; /* the object the window was announced in, not referenced. */
} HELPER;

static HELPER *from_source(IDragSourceHelper2 *This)
{
    return CONTAINING_RECORD(This, HELPER, Source);
}

static HELPER *from_target(IDropTargetHelper *This)
{
    return CONTAINING_RECORD(This, HELPER, Target);
}

/* the data object is told nothing is shown any more. */
static void hide_image(HELPER *h)
{
    if (h->Window)
        DestroyWindow(h->Window);
    h->Window = nullptr;
    ShFree(h->Image);
    h->Image = nullptr;
    h->Data = nullptr;
}

static HRESULT STDMETHODCALLTYPE helper_query_interface(HELPER *h, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDragSourceHelper) ||
        IsEqualIID(riid, &IID_IDragSourceHelper2))
        *object = &h->Source;
    else if (IsEqualIID(riid, &IID_IDropTargetHelper))
        *object = &h->Target;
    else
        return E_NOINTERFACE;
    InterlockedIncrement(&h->Refs);
    return S_OK;
}

static ULONG helper_release(HELPER *h)
{
    LONG refs = InterlockedDecrement(&h->Refs);
    if (!refs) {
        hide_image(h);
        ShFree(h);
    }
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE src_query_interface(IDragSourceHelper2 *This, REFIID riid, void **object)
{
    return helper_query_interface(from_source(This), riid, object);
}

static ULONG STDMETHODCALLTYPE src_add_ref(IDragSourceHelper2 *This)
{
    return (ULONG)InterlockedIncrement(&from_source(This)->Refs);
}

static ULONG STDMETHODCALLTYPE src_release(IDragSourceHelper2 *This)
{
    return helper_release(from_source(This));
}

static HRESULT STDMETHODCALLTYPE src_from_bitmap(IDragSourceHelper2 *This, LPSHDRAGIMAGE image, IDataObject *data)
{
    if (!image || !data)
        return E_INVALIDARG;
    HELPER *h = from_source(This);
    IMAGE_BITS *bits = bits_from_bitmap(image->hbmpDragImage, image->sizeDragImage, image->ptOffset, image->crColorKey);
    /* the helper owns the bitmap from now on, used or not. */
    if (image->hbmpDragImage)
        DeleteObject(image->hbmpDragImage);
    if (!bits)
        return E_FAIL;
    return give_image(data, bits, h->Flags);
}

static UINT drag_image_message(void)
{
    static UINT message;
    if (!message)
        message = RegisterWindowMessageW(L"ShellGetDragImage");
    return message;
}

/*
 * the window is asked to fill an SHDRAGIMAGE with ShellGetDragImage. one that does not gets a snapshot of itself, up
 * to 400 pixels each way so a full screen window gets no image. that is a guess: Windows draws the data object's
 * item icons and names instead.
 */
static HRESULT STDMETHODCALLTYPE src_from_window(IDragSourceHelper2 *This, HWND window, POINT *point, IDataObject *data)
{
    if (!data)
        return E_INVALIDARG;
    HELPER *h = from_source(This);
    if (window) {
        SHDRAGIMAGE asked;
        memset(&asked, 0, sizeof(asked));
        if (SendMessageW(window, drag_image_message(), 0, (LPARAM)&asked) && asked.hbmpDragImage) {
            IMAGE_BITS *bits = bits_from_bitmap(asked.hbmpDragImage, asked.sizeDragImage, asked.ptOffset, asked.crColorKey);
            DeleteObject(asked.hbmpDragImage);
            if (bits)
                give_image(data, bits, h->Flags);
            return S_OK;
        }
    }
    RECT r;
    if (!window || !point || !GetWindowRect(window, &r) || r.right <= r.left || r.bottom <= r.top)
        return S_OK;
    LONG width = r.right - r.left, height = r.bottom - r.top;
    if (width > 400 || height > 400)
        return S_OK;
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, width, height);
    ReleaseDC(nullptr, screen);
    if (!bitmap) {
        DeleteDC(dc);
        return S_OK;
    }
    HGDIOBJ old = SelectObject(dc, bitmap);
    PrintWindow(window, dc, 0);
    SelectObject(dc, old);
    DeleteDC(dc);
    SIZE size = {width, height};
    IMAGE_BITS *bits = bits_from_bitmap(bitmap, size, *point, CLR_NONE);
    DeleteObject(bitmap);
    if (bits)
        give_image(data, bits, h->Flags);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE src_set_flags(IDragSourceHelper2 *This, DWORD flags)
{
    from_source(This)->Flags = flags;
    return S_OK;
}

static const IDragSourceHelper2Vtbl g_source_vtbl = {
    src_query_interface, src_add_ref, src_release, src_from_bitmap, src_from_window, src_set_flags,
};

static HRESULT STDMETHODCALLTYPE tgt_query_interface(IDropTargetHelper *This, REFIID riid, void **object)
{
    return helper_query_interface(from_target(This), riid, object);
}

static ULONG STDMETHODCALLTYPE tgt_add_ref(IDropTargetHelper *This)
{
    return (ULONG)InterlockedIncrement(&from_target(This)->Refs);
}

static ULONG STDMETHODCALLTYPE tgt_release(IDropTargetHelper *This)
{
    return helper_release(from_target(This));
}

static void place_image(HELPER *h, const POINT *point)
{
    if (!h->Window || !point)
        return;
    SetWindowPos(h->Window, HWND_TOPMOST, point->x - h->Offset.x, point->y - h->Offset.y, 0, 0,
                 SWP_NOSIZE | SWP_NOACTIVATE | (h->Hidden ? 0 : SWP_SHOWWINDOW));
}

/*
 * the target's window, else the window under the pointer if the process owns it, else the active one.
 */
static HWND owner_of(HWND target, const POINT *point)
{
    HWND root = target ? GetAncestor(target, GA_ROOT) : nullptr;
    if (!root) {
        HWND under = WindowFromPoint(*point);
        root = under ? GetAncestor(under, GA_ROOT) : nullptr;
        if (root && GetWindowThreadProcessId(root, nullptr) != GetCurrentThreadId())
            root = nullptr;
    }
    return root ? root : GetActiveWindow();
}

static HRESULT STDMETHODCALLTYPE tgt_drag_enter(IDropTargetHelper *This, HWND target, IDataObject *data, POINT *point,
                                                DWORD effect)
{
    HELPER *h = from_target(This);
    if (!point)
        return E_INVALIDARG;
    hide_image(h);
    if (!data)
        return S_OK;
    /* an object with no image returns its error, and nothing is shown. */
    HRESULT hr = take_image(data, &h->Image);
    if (FAILED(hr))
        return hr;
    h->Offset = (POINT){h->Image->OffsetX, h->Image->OffsetY};
    h->Window = make_image_window(h->Image, (POINT){point->x - h->Offset.x, point->y - h->Offset.y},
                                  owner_of(target, point));
    h->Hidden = FALSE;
    if (!h->Window) {
        ShFree(h->Image);
        h->Image = nullptr;
        return E_FAIL;
    }
    ShowWindow(h->Window, SW_SHOWNOACTIVATE);
    h->Data = data;
    set_dword(data, layered_format(), 1);
    set_dword(data, window_format(), (DWORD)(ULONG_PTR)h->Window);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE tgt_drag_leave(IDropTargetHelper *This)
{
    HELPER *h = from_target(This);
    IDataObject *data = h->Data;
    hide_image(h);
    set_dword(data, layered_format(), 0);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE tgt_drag_over(IDropTargetHelper *This, POINT *point, DWORD effect)
{
    if (!point)
        return E_INVALIDARG;
    place_image(from_target(This), point);
    return S_OK;
}

/* like Windows, a drop ends the image as DragLeave does. */
static HRESULT STDMETHODCALLTYPE tgt_drop(IDropTargetHelper *This, IDataObject *data, POINT *point, DWORD effect)
{
    return tgt_drag_leave(This);
}

static HRESULT STDMETHODCALLTYPE tgt_show(IDropTargetHelper *This, BOOL show)
{
    HELPER *h = from_target(This);
    h->Hidden = !show;
    if (h->Window)
        ShowWindow(h->Window, show ? SW_SHOWNOACTIVATE : SW_HIDE);
    return S_OK;
}

static const IDropTargetHelperVtbl g_target_vtbl = {
    tgt_query_interface, tgt_add_ref, tgt_release, tgt_drag_enter, tgt_drag_leave, tgt_drag_over, tgt_drop, tgt_show,
};

/* ------------------------------------------------------------------ the class */

static HRESULT STDMETHODCALLTYPE factory_query_interface(IClassFactory *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (!IsEqualIID(riid, &IID_IUnknown) && !IsEqualIID(riid, &IID_IClassFactory))
        return E_NOINTERFACE;
    *object = This;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE factory_add_ref(IClassFactory *This)
{
    return 2;
}

static ULONG STDMETHODCALLTYPE factory_release(IClassFactory *This)
{
    return 1;
}

static HRESULT STDMETHODCALLTYPE factory_create_instance(IClassFactory *This, IUnknown *outer, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    HELPER *h = ShAllocZero(sizeof(*h));
    if (!h)
        return E_OUTOFMEMORY;
    h->Source.lpVtbl = &g_source_vtbl;
    h->Target.lpVtbl = &g_target_vtbl;
    h->Refs = 1;
    HRESULT hr = helper_query_interface(h, riid, object);
    helper_release(h);
    return hr;
}

static HRESULT STDMETHODCALLTYPE factory_lock_server(IClassFactory *This, BOOL lock)
{
    return S_OK;
}

static const IClassFactoryVtbl g_factory_vtbl = {
    factory_query_interface, factory_add_ref, factory_release, factory_create_instance, factory_lock_server,
};
static IClassFactory g_factory = {&g_factory_vtbl};

/* the class factory of the drag and drop helper, for DllGetClassObject. */
HRESULT ShDragDropClassObject(REFCLSID clsid, REFIID riid, void **object)
{
    if (!IsEqualCLSID(clsid, &CLSID_DragDropHelper))
        return CLASS_E_CLASSNOTAVAILABLE;
    return g_factory.lpVtbl->QueryInterface(&g_factory, riid, object);
}

/* ------------------------------------------------------------------ SHDoDragDrop */

typedef struct _DEFAULT_SOURCE {
    IDropSource Interface;
    LONG Refs;
} DEFAULT_SOURCE;

static HRESULT STDMETHODCALLTYPE ds_query_interface(IDropSource *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (!IsEqualIID(riid, &IID_IUnknown) && !IsEqualIID(riid, &IID_IDropSource))
        return E_NOINTERFACE;
    *object = This;
    InterlockedIncrement(&((DEFAULT_SOURCE *)This)->Refs);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE ds_add_ref(IDropSource *This)
{
    return (ULONG)InterlockedIncrement(&((DEFAULT_SOURCE *)This)->Refs);
}

static ULONG STDMETHODCALLTYPE ds_release(IDropSource *This)
{
    LONG refs = InterlockedDecrement(&((DEFAULT_SOURCE *)This)->Refs);
    if (!refs)
        ShFree(This);
    return (ULONG)refs;
}

/* escape cancels, releasing the buttons drops. */
static HRESULT STDMETHODCALLTYPE ds_query_continue(IDropSource *This, BOOL escape, DWORD keys)
{
    if (escape)
        return DRAGDROP_S_CANCEL;
    if (!(keys & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON)))
        return DRAGDROP_S_DROP;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ds_give_feedback(IDropSource *This, DWORD effect)
{
    return DRAGDROP_S_USEDEFAULTCURSORS;
}

static const IDropSourceVtbl g_default_source_vtbl = {
    ds_query_interface, ds_add_ref, ds_release, ds_query_continue, ds_give_feedback,
};

typedef HRESULT(WINAPI *DO_DRAG_DROP)(IDataObject *, IDropSource *, DWORD, DWORD *);

/* uses the default source when none is given. */
SHSTDAPI HRESULT WINAPI SHDoDragDrop(HWND window, IDataObject *data, IDropSource *source, DWORD effects,
                                     DWORD *effect)
{
    DWORD dummy;
    if (!data)
        return E_INVALIDARG;
    if (!effect)
        effect = &dummy;
    HMODULE ole = LoadLibraryW(L"ole32.dll");
    DO_DRAG_DROP drag = ole ? (DO_DRAG_DROP)(void *)GetProcAddress(ole, "DoDragDrop") : nullptr;
    if (!drag)
        return E_NOTIMPL;
    DEFAULT_SOURCE *own = nullptr;
    if (!source) {
        own = ShAllocZero(sizeof(*own));
        if (!own)
            return E_OUTOFMEMORY;
        own->Interface.lpVtbl = &g_default_source_vtbl;
        own->Refs = 1;
        source = &own->Interface;
    }
    HRESULT hr = drag(data, source, effects, effect);
    if (own)
        source->lpVtbl->Release(source);
    return hr;
}

/* ------------------------------------------------------------------ SHCreateStdEnumFmtEtc */

typedef struct _FORMAT_ENUM {
    IEnumFORMATETC Interface;
    LONG Refs;
    ULONG Count, Next;
    FORMATETC Formats[1];
} FORMAT_ENUM;

static const IEnumFORMATETCVtbl g_enum_vtbl;

static HRESULT enum_create(const FORMATETC *formats, ULONG count, ULONG next, IEnumFORMATETC **out)
{
    FORMAT_ENUM *e = ShAllocZero(sizeof(*e) + (count ? count - 1 : 0) * sizeof(FORMATETC));
    if (!e)
        return E_OUTOFMEMORY;
    e->Interface.lpVtbl = &g_enum_vtbl;
    e->Refs = 1;
    e->Count = count;
    e->Next = next;
    if (count)
        memcpy(e->Formats, formats, count * sizeof(FORMATETC));
    /* the target device of a format is not kept. */
    for (ULONG i = 0; i < count; i++)
        e->Formats[i].ptd = nullptr;
    *out = &e->Interface;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE enum_query_interface(IEnumFORMATETC *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (!IsEqualIID(riid, &IID_IUnknown) && !IsEqualIID(riid, &IID_IEnumFORMATETC))
        return E_NOINTERFACE;
    *object = This;
    InterlockedIncrement(&((FORMAT_ENUM *)This)->Refs);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE enum_add_ref(IEnumFORMATETC *This)
{
    return (ULONG)InterlockedIncrement(&((FORMAT_ENUM *)This)->Refs);
}

static ULONG STDMETHODCALLTYPE enum_release(IEnumFORMATETC *This)
{
    LONG refs = InterlockedDecrement(&((FORMAT_ENUM *)This)->Refs);
    if (!refs)
        ShFree(This);
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE enum_next(IEnumFORMATETC *This, ULONG count, FORMATETC *items, ULONG *fetched)
{
    FORMAT_ENUM *e = (FORMAT_ENUM *)This;
    ULONG n = 0;
    if (!items || (!fetched && count != 1))
        return E_INVALIDARG;
    while (n < count && e->Next < e->Count)
        items[n++] = e->Formats[e->Next++];
    if (fetched)
        *fetched = n;
    return n == count ? S_OK : S_FALSE;
}

static HRESULT STDMETHODCALLTYPE enum_skip(IEnumFORMATETC *This, ULONG count)
{
    FORMAT_ENUM *e = (FORMAT_ENUM *)This;
    e->Next += count;
    if (e->Next > e->Count) {
        e->Next = e->Count;
        return S_FALSE;
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE enum_reset(IEnumFORMATETC *This)
{
    ((FORMAT_ENUM *)This)->Next = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE enum_clone(IEnumFORMATETC *This, IEnumFORMATETC **out)
{
    FORMAT_ENUM *e = (FORMAT_ENUM *)This;
    if (!out)
        return E_POINTER;
    return enum_create(e->Formats, e->Count, e->Next, out);
}

static const IEnumFORMATETCVtbl g_enum_vtbl = {
    enum_query_interface, enum_add_ref, enum_release, enum_next, enum_skip, enum_reset, enum_clone,
};

SHSTDAPI HRESULT WINAPI SHCreateStdEnumFmtEtc(UINT count, const FORMATETC formats[], IEnumFORMATETC **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (count && !formats)
        return E_INVALIDARG;
    return enum_create(formats, count, 0, out);
}

SHSTDAPI UINT WINAPI DragQueryFileAorW(
  HDROP drop, UINT index, PVOID file, UINT chars, BOOL unicode, BOOL shorten)
{
  if (unicode) {
    UINT n = DragQueryFileW(drop, index, (LPWSTR)file, chars);
    if (shorten && file && n > 0 && index != 0xFFFFFFFFu) {
      WCHAR tmp[MAX_PATH];
      DWORD sn = GetShortPathNameW((LPWSTR)file, tmp, MAX_PATH);
      if (sn && sn < chars) {
        memcpy(file, tmp, (sn + 1) * sizeof(WCHAR));
        return sn;
      }
    }
    return n;
  }

  UINT n = DragQueryFileA(drop, index, (LPSTR)file, chars);
  if (shorten && file && n > 0 && index != 0xFFFFFFFFu) {
    CHAR tmp[MAX_PATH];
    DWORD sn = GetShortPathNameA((LPSTR)file, tmp, MAX_PATH);
    if (sn && sn < chars) {
      memcpy(file, tmp, sn + 1);
      return sn;
    }
  }
  return n;
}

typedef struct _DAD_STATE {
  SRWLOCK Lock;
  struct _IMAGELIST *ImageList;
  HWND Target;
  POINT Hotspot;
  POINT Pos;
  BOOL Active;
  BOOL Visible;
} DAD_STATE;

static DAD_STATE g_dad = {SRWLOCK_INIT};

typedef BOOL(WINAPI *IL_BEGIN_DRAG)(struct _IMAGELIST *, int, int, int);
typedef void(WINAPI *IL_END_DRAG)(void);
typedef BOOL(WINAPI *IL_DRAG_ENTER)(HWND, int, int);
typedef BOOL(WINAPI *IL_DRAG_LEAVE)(HWND);
typedef BOOL(WINAPI *IL_DRAG_MOVE)(int, int);
typedef BOOL(WINAPI *IL_DRAG_SHOW)(BOOL);

static FARPROC comctl_proc(const char *name)
{
  HMODULE mod = LoadLibraryW(L"comctl32.dll");
  return mod ? GetProcAddress(mod, name) : nullptr;
}

SHSTDAPI BOOL WINAPI DAD_SetDragImage(
  struct _IMAGELIST *him, POINT *ppt_offset)
{
  AcquireSRWLockExclusive(&g_dad.Lock);
  g_dad.ImageList = him;
  if (ppt_offset) {
    g_dad.Hotspot = *ppt_offset;
  }
  else {
    g_dad.Hotspot.x = 0;
    g_dad.Hotspot.y = 0;
  }
  ReleaseSRWLockExclusive(&g_dad.Lock);

  if (him) {
    IL_BEGIN_DRAG fn =
      (IL_BEGIN_DRAG)(void *)comctl_proc("ImageList_BeginDrag");
    if (fn) {
      return fn(him, 0, g_dad.Hotspot.x, g_dad.Hotspot.y);
    }
  }
  else {
    IL_END_DRAG fn = (IL_END_DRAG)(void *)comctl_proc("ImageList_EndDrag");
    if (fn) {
      fn();
    }
  }
  return TRUE;
}

SHSTDAPI BOOL WINAPI DAD_DragEnterEx2(
  HWND target, const POINT pt, IDataObject *data)
{
  AcquireSRWLockExclusive(&g_dad.Lock);
  g_dad.Target = target;
  g_dad.Pos = pt;
  g_dad.Active = TRUE;
  g_dad.Visible = TRUE;
  ReleaseSRWLockExclusive(&g_dad.Lock);

  IL_DRAG_ENTER fn =
    (IL_DRAG_ENTER)(void *)comctl_proc("ImageList_DragEnter");
  if (fn) {
    return fn(target, pt.x, pt.y);
  }
  return TRUE;
}

SHSTDAPI BOOL WINAPI DAD_DragEnterEx(HWND target, const POINT pt)
{
  return DAD_DragEnterEx2(target, pt, nullptr);
}

SHSTDAPI BOOL WINAPI DAD_DragMove(POINT pt)
{
  AcquireSRWLockExclusive(&g_dad.Lock);
  g_dad.Pos = pt;
  ReleaseSRWLockExclusive(&g_dad.Lock);

  IL_DRAG_MOVE fn = (IL_DRAG_MOVE)(void *)comctl_proc("ImageList_DragMove");
  if (fn) {
    return fn(pt.x, pt.y);
  }
  return TRUE;
}

SHSTDAPI BOOL WINAPI DAD_DragLeave(void)
{
  AcquireSRWLockExclusive(&g_dad.Lock);
  HWND target = g_dad.Target;
  g_dad.Target = nullptr;
  g_dad.Active = FALSE;
  g_dad.Visible = FALSE;
  ReleaseSRWLockExclusive(&g_dad.Lock);

  IL_DRAG_LEAVE fn =
    (IL_DRAG_LEAVE)(void *)comctl_proc("ImageList_DragLeave");
  if (fn) {
    return fn(target);
  }
  return TRUE;
}

SHSTDAPI BOOL WINAPI DAD_ShowDragImage(BOOL show)
{
  AcquireSRWLockExclusive(&g_dad.Lock);
  g_dad.Visible = show;
  ReleaseSRWLockExclusive(&g_dad.Lock);

  IL_DRAG_SHOW fn =
    (IL_DRAG_SHOW)(void *)comctl_proc("ImageList_DragShowNolock");
  if (fn) {
    return fn(show);
  }
  return TRUE;
}

typedef struct _AUTO_SCROLL_DATA {
  int NextSample;
  DWORD LastScroll;
  BOOL Full;
  POINT Samples[3];
  DWORD Times[3];
} AUTO_SCROLL_DATA;

SHSTDAPI BOOL WINAPI DAD_AutoScroll(
  HWND hwnd, AUTO_SCROLL_DATA *pad, const POINT *ppt_now)
{
  if (!hwnd || !pad || !ppt_now) {
    return FALSE;
  }

  DWORD now = GetTickCount();
  int idx = pad->NextSample % 3;
  pad->Samples[idx] = *ppt_now;
  pad->Times[idx] = now;
  pad->NextSample = (idx + 1) % 3;
  if (pad->NextSample == 0) {
    pad->Full = TRUE;
  }

  RECT rc;
  if (!GetClientRect(hwnd, &rc)) {
    return FALSE;
  }

  int margin = GetSystemMetrics(SM_CXVSCROLL);
  if (margin < 16) {
    margin = 16;
  }

  BOOL scrolled = FALSE;
  if (ppt_now->y < rc.top + margin) {
    SendMessageW(hwnd, WM_VSCROLL, SB_LINEUP, 0);
    scrolled = TRUE;
  }
  else if (ppt_now->y > rc.bottom - margin) {
    SendMessageW(hwnd, WM_VSCROLL, SB_LINEDOWN, 0);
    scrolled = TRUE;
  }

  if (ppt_now->x < rc.left + margin) {
    SendMessageW(hwnd, WM_HSCROLL, SB_LINELEFT, 0);
    scrolled = TRUE;
  }
  else if (ppt_now->x > rc.right - margin) {
    SendMessageW(hwnd, WM_HSCROLL, SB_LINERIGHT, 0);
    scrolled = TRUE;
  }

  if (scrolled) {
    pad->LastScroll = now;
  }
  return scrolled;
}

typedef struct _CIDL_EXTRA_ENTRY {
  FORMATETC Format;
  STGMEDIUM Medium;
} CIDL_EXTRA_ENTRY;

typedef struct _CIDL_DATA {
  IDataObject Interface;
  LONG Refs;
  PIDLIST_ABSOLUTE Folder;
  UINT Count;
  PITEMID_CHILD *Items;
  IDataObject *Inner;
  CIDL_EXTRA_ENTRY *Extras;
  UINT ExtraCount;
  UINT ExtraCap;
} CIDL_DATA;

static UINT cida_format(void)
{
  static UINT fmt;
  return register_format(&fmt, L"Shell IDList Array");
}

static HGLOBAL cidl_build_hida(const CIDL_DATA *d)
{
  UINT folder_sz = d->Folder ? ILGetSize(d->Folder) : 2;
  SIZE_T hdr_sz = sizeof(UINT) + (SIZE_T)(d->Count + 1) * sizeof(UINT);
  SIZE_T total = hdr_sz + folder_sz;
  for (UINT i = 0; i < d->Count; i++) {
    total += d->Items[i] ? ILGetSize(d->Items[i]) : 2;
  }

  HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, total);
  if (!hg) {
    return nullptr;
  }

  BYTE *base = (BYTE *)GlobalLock(hg);
  if (!base) {
    GlobalFree(hg);
    return nullptr;
  }

  UINT *hdr = (UINT *)base;
  hdr[0] = d->Count;
  SIZE_T off = hdr_sz;
  hdr[1] = (UINT)off;
  if (d->Folder) {
    memcpy(base + off, d->Folder, folder_sz);
  }
  off += folder_sz;

  for (UINT i = 0; i < d->Count; i++) {
    UINT sz = d->Items[i] ? ILGetSize(d->Items[i]) : 2;
    hdr[2 + i] = (UINT)off;
    if (d->Items[i]) {
      memcpy(base + off, d->Items[i], sz);
    }
    off += sz;
  }

  GlobalUnlock(hg);
  return hg;
}

static HGLOBAL cidl_build_hdrop(const CIDL_DATA *d)
{
  SIZE_T chars = 1;
  for (UINT i = 0; i < d->Count; i++) {
    PIDLIST_ABSOLUTE full = ILCombine(d->Folder, d->Items[i]);
    WCHAR path[MAX_PATH];
    if (full && ShPathFromIdList(full, path, MAX_PATH)) {
      chars += wcslen(path) + 1;
    }
    ILFree(full);
  }

  if (chars <= 1) {
    return nullptr;
  }

  typedef struct _SH_DROPFILES {
    DWORD pFiles;
    POINT pt;
    BOOL fNC;
    BOOL fWide;
  } SH_DROPFILES;

  SIZE_T total = sizeof(SH_DROPFILES) + chars * sizeof(WCHAR);
  HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, total);
  if (!hg) {
    return nullptr;
  }

  BYTE *base = (BYTE *)GlobalLock(hg);
  if (!base) {
    GlobalFree(hg);
    return nullptr;
  }

  SH_DROPFILES *df = (SH_DROPFILES *)base;
  df->pFiles = sizeof(SH_DROPFILES);
  df->fWide = TRUE;
  WCHAR *dst = (WCHAR *)(base + sizeof(SH_DROPFILES));

  for (UINT i = 0; i < d->Count; i++) {
    PIDLIST_ABSOLUTE full = ILCombine(d->Folder, d->Items[i]);
    WCHAR path[MAX_PATH];
    if (full && ShPathFromIdList(full, path, MAX_PATH)) {
      SIZE_T len = wcslen(path) + 1;
      memcpy(dst, path, len * sizeof(WCHAR));
      dst += len;
    }
    ILFree(full);
  }
  *dst = 0;

  GlobalUnlock(hg);
  return hg;
}

static HRESULT STDMETHODCALLTYPE cidl_qi(
  IDataObject *This, REFIID riid, void **object)
{
  if (!object) {
    return E_POINTER;
  }
  *object = nullptr;
  if (!IsEqualIID(riid, &IID_IUnknown) && !IsEqualIID(riid, &IID_IDataObject)) {
    return E_NOINTERFACE;
  }
  *object = This;
  InterlockedIncrement(&((CIDL_DATA *)This)->Refs);
  return S_OK;
}

static ULONG STDMETHODCALLTYPE cidl_addref(IDataObject *This)
{
  return (ULONG)InterlockedIncrement(&((CIDL_DATA *)This)->Refs);
}

static ULONG STDMETHODCALLTYPE cidl_release(IDataObject *This)
{
  CIDL_DATA *d = (CIDL_DATA *)This;
  LONG refs = InterlockedDecrement(&d->Refs);
  if (!refs) {
    ILFree(d->Folder);
    for (UINT i = 0; i < d->Count; i++) {
      ILFree(d->Items[i]);
    }
    ShFree(d->Items);
    if (d->Inner) {
      d->Inner->lpVtbl->Release(d->Inner);
    }
    for (UINT i = 0; i < d->ExtraCount; i++) {
      release_medium(&d->Extras[i].Medium);
    }
    ShFree(d->Extras);
    ShFree(d);
  }
  return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE cidl_getdata(
  IDataObject *This, FORMATETC *fmt, STGMEDIUM *med)
{
  CIDL_DATA *d = (CIDL_DATA *)This;
  if (!fmt || !med) {
    return E_INVALIDARG;
  }
  memset(med, 0, sizeof(*med));

  for (UINT i = 0; i < d->ExtraCount; i++) {
    if (d->Extras[i].Format.cfFormat == fmt->cfFormat &&
        (d->Extras[i].Format.tymed & fmt->tymed)) {
      if (d->Extras[i].Medium.tymed == TYMED_HGLOBAL &&
          d->Extras[i].Medium.hGlobal) {
        SIZE_T sz = GlobalSize(d->Extras[i].Medium.hGlobal);
        HGLOBAL copy = GlobalAlloc(GMEM_MOVEABLE, sz);
        if (!copy) {
          return E_OUTOFMEMORY;
        }
        void *src = GlobalLock(d->Extras[i].Medium.hGlobal);
        void *dst = GlobalLock(copy);
        if (src && dst) {
          memcpy(dst, src, sz);
        }
        GlobalUnlock(copy);
        GlobalUnlock(d->Extras[i].Medium.hGlobal);
        med->tymed = TYMED_HGLOBAL;
        med->hGlobal = copy;
        return S_OK;
      }
    }
  }

  if (fmt->cfFormat == cida_format() && (fmt->tymed & TYMED_HGLOBAL)) {
    HGLOBAL hg = cidl_build_hida(d);
    if (!hg) {
      return E_OUTOFMEMORY;
    }
    med->tymed = TYMED_HGLOBAL;
    med->hGlobal = hg;
    return S_OK;
  }

  if (fmt->cfFormat == CF_HDROP && (fmt->tymed & TYMED_HGLOBAL)) {
    HGLOBAL hg = cidl_build_hdrop(d);
    if (!hg) {
      return DV_E_FORMATETC;
    }
    med->tymed = TYMED_HGLOBAL;
    med->hGlobal = hg;
    return S_OK;
  }

  if (d->Inner) {
    return d->Inner->lpVtbl->GetData(d->Inner, fmt, med);
  }
  return DV_E_FORMATETC;
}

static HRESULT STDMETHODCALLTYPE cidl_getdatahere(
  IDataObject *This, FORMATETC *fmt, STGMEDIUM *med)
{
  return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE cidl_querygetdata(
  IDataObject *This, FORMATETC *fmt)
{
  CIDL_DATA *d = (CIDL_DATA *)This;
  if (!fmt) {
    return E_INVALIDARG;
  }
  for (UINT i = 0; i < d->ExtraCount; i++) {
    if (d->Extras[i].Format.cfFormat == fmt->cfFormat &&
        (d->Extras[i].Format.tymed & fmt->tymed)) {
      return S_OK;
    }
  }
  if ((fmt->cfFormat == cida_format() || fmt->cfFormat == CF_HDROP) &&
      (fmt->tymed & TYMED_HGLOBAL)) {
    return S_OK;
  }
  if (d->Inner) {
    return d->Inner->lpVtbl->QueryGetData(d->Inner, fmt);
  }
  return DV_E_FORMATETC;
}

static HRESULT STDMETHODCALLTYPE cidl_canonical(
  IDataObject *This, FORMATETC *in_fmt, FORMATETC *out_fmt)
{
  if (!out_fmt) {
    return E_POINTER;
  }
  out_fmt->ptd = nullptr;
  return DATA_S_SAMEFORMATETC;
}

static HRESULT STDMETHODCALLTYPE cidl_setdata(
  IDataObject *This, FORMATETC *fmt, STGMEDIUM *med, BOOL release)
{
  CIDL_DATA *d = (CIDL_DATA *)This;
  if (!fmt || !med) {
    return E_INVALIDARG;
  }
  if (med->tymed != TYMED_HGLOBAL) {
    return DV_E_TYMED;
  }

  HGLOBAL stored = nullptr;
  if (release) {
    stored = med->hGlobal;
  }
  else if (med->hGlobal) {
    SIZE_T sz = GlobalSize(med->hGlobal);
    stored = GlobalAlloc(GMEM_MOVEABLE, sz);
    if (!stored) {
      return E_OUTOFMEMORY;
    }
    void *src = GlobalLock(med->hGlobal);
    void *dst = GlobalLock(stored);
    if (src && dst) {
      memcpy(dst, src, sz);
    }
    GlobalUnlock(stored);
    GlobalUnlock(med->hGlobal);
  }

  for (UINT i = 0; i < d->ExtraCount; i++) {
    if (d->Extras[i].Format.cfFormat == fmt->cfFormat) {
      release_medium(&d->Extras[i].Medium);
      d->Extras[i].Format = *fmt;
      d->Extras[i].Format.ptd = nullptr;
      memset(&d->Extras[i].Medium, 0, sizeof(STGMEDIUM));
      d->Extras[i].Medium.tymed = TYMED_HGLOBAL;
      d->Extras[i].Medium.hGlobal = stored;
      return S_OK;
    }
  }

  if (d->ExtraCount == d->ExtraCap) {
    UINT ncap = d->ExtraCap ? d->ExtraCap * 2 : 4;
    CIDL_EXTRA_ENTRY *arr = ShAllocZero(ncap * sizeof(*arr));
    if (!arr) {
      if (stored && !release) {
        GlobalFree(stored);
      }
      return E_OUTOFMEMORY;
    }
    if (d->Extras) {
      memcpy(arr, d->Extras, d->ExtraCount * sizeof(*arr));
      ShFree(d->Extras);
    }
    d->Extras = arr;
    d->ExtraCap = ncap;
  }

  CIDL_EXTRA_ENTRY *e = &d->Extras[d->ExtraCount++];
  e->Format = *fmt;
  e->Format.ptd = nullptr;
  e->Medium.tymed = TYMED_HGLOBAL;
  e->Medium.hGlobal = stored;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cidl_enumfmt(
  IDataObject *This, DWORD dir, IEnumFORMATETC **out)
{
  (void)This;
  if (!out) {
    return E_POINTER;
  }
  *out = nullptr;
  if (dir != DATADIR_GET) {
    return E_NOTIMPL;
  }

  FORMATETC base_fmts[2] = {
    {(CLIPFORMAT)cida_format(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
    {CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
  };
  return SHCreateStdEnumFmtEtc(2, base_fmts, out);
}

static HRESULT STDMETHODCALLTYPE cidl_dadvise(
  IDataObject *This, FORMATETC *fmt, DWORD advf, IAdviseSink *sink, DWORD *conn)
{
  return OLE_E_ADVISENOTSUPPORTED;
}

static HRESULT STDMETHODCALLTYPE cidl_dunadvise(IDataObject *This, DWORD conn)
{
  return OLE_E_ADVISENOTSUPPORTED;
}

static HRESULT STDMETHODCALLTYPE cidl_enumadvise(
  IDataObject *This, IEnumSTATDATA **out)
{
  return OLE_E_ADVISENOTSUPPORTED;
}

static const IDataObjectVtbl g_cidl_vtbl = {
  cidl_qi,
  cidl_addref,
  cidl_release,
  cidl_getdata,
  cidl_getdatahere,
  cidl_querygetdata,
  cidl_canonical,
  cidl_setdata,
  cidl_enumfmt,
  cidl_dadvise,
  cidl_dunadvise,
  cidl_enumadvise,
};

SHSTDAPI HRESULT WINAPI SHCreateDataObject(
  PCIDLIST_ABSOLUTE pidl_folder, UINT cidl, const PCUITEMID_CHILD *apidl,
  IDataObject *inner, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!riid || (cidl && !apidl)) {
    return E_INVALIDARG;
  }

  CIDL_DATA *d = ShAllocZero(sizeof(*d));
  if (!d) {
    return E_OUTOFMEMORY;
  }

  d->Interface.lpVtbl = &g_cidl_vtbl;
  d->Refs = 1;
  if (pidl_folder) {
    d->Folder = ILClone(pidl_folder);
  }
  if (cidl) {
    d->Items = ShAllocZero(cidl * sizeof(PITEMID_CHILD));
    if (!d->Items) {
      cidl_release(&d->Interface);
      return E_OUTOFMEMORY;
    }
    d->Count = cidl;
    for (UINT i = 0; i < cidl; i++) {
      d->Items[i] = ILCloneFirst(apidl[i]);
    }
  }
  if (inner) {
    d->Inner = inner;
    inner->lpVtbl->AddRef(inner);
  }

  HRESULT hr = cidl_qi(&d->Interface, riid, ppv);
  cidl_release(&d->Interface);
  return hr;
}

SHSTDAPI HRESULT WINAPI CIDLData_CreateFromIDArray(
  PCIDLIST_ABSOLUTE pidl_folder, UINT cidl, PCUITEMID_CHILD *apidl,
  IDataObject **out)
{
  return SHCreateDataObject(
    pidl_folder, cidl, apidl, nullptr, &IID_IDataObject, (void **)out);
}

SHSTDAPI HRESULT WINAPI SHGetItemFromDataObject(
  IDataObject *data, DWORD flags, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!data || !riid) {
    return E_INVALIDARG;
  }

  IShellItemArray *arr = nullptr;
  HRESULT hr = SHCreateShellItemArrayFromDataObject(
    data, &IID_IShellItemArray, (void **)&arr);
  if (FAILED(hr)) {
    return hr;
  }

  DWORD count = 0;
  arr->lpVtbl->GetCount(arr, &count);
  if (count == 0 || ((flags & 0x0001u) && count != 1)) {
    arr->lpVtbl->Release(arr);
    return E_FAIL;
  }

  IShellItem *item = nullptr;
  hr = arr->lpVtbl->GetItemAt(arr, 0, &item);
  arr->lpVtbl->Release(arr);
  if (FAILED(hr)) {
    return hr;
  }

  hr = item->lpVtbl->QueryInterface(item, riid, ppv);
  item->lpVtbl->Release(item);
  return hr;
}

SHSTDAPI HRESULT WINAPI SHGetAttributesFromDataObject(
  IDataObject *data, DWORD mask, DWORD *attrs, UINT *items_out)
{
  if (attrs) {
    *attrs = 0;
  }
  if (items_out) {
    *items_out = 0;
  }
  if (!data) {
    return E_INVALIDARG;
  }

  IShellItemArray *arr = nullptr;
  HRESULT hr = SHCreateShellItemArrayFromDataObject(
    data, &IID_IShellItemArray, (void **)&arr);
  if (FAILED(hr)) {
    return hr;
  }

  DWORD count = 0;
  arr->lpVtbl->GetCount(arr, &count);
  if (items_out) {
    *items_out = count;
  }

  if (attrs && count > 0) {
    SFGAOF res = 0;
    hr = arr->lpVtbl->GetAttributes(arr, SIATTRIBFLAGS_AND, mask, &res);
    *attrs = res;
  }

  arr->lpVtbl->Release(arr);
  return hr;
}
