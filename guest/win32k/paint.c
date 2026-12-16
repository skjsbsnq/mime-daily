/*
 * window device contexts, the paint cycle and presentation of top level
 * window surfaces to the host display.
 */
#include "win32k.h"

/* host channel. */

/* hypercall buffers: physically contiguous pages, serialized by the user lock. */
static MimeWinConfig *g_config;
static MimeWinPresent *g_present;
static MimeWinIcon *g_icon;
static MimeCursorImage *g_cursor_image;
static PUCHAR g_icon_pixels;
static SIZE_T g_icon_capacity;

static BOOLEAN host_buffers(void)
{
    if (!g_config) {
        PUCHAR page = MmAllocateContiguousPages(2 * 4096);
        if (!page)
            return FALSE;
        g_config = (MimeWinConfig *)page;
        g_present = (MimeWinPresent *)(page + 4096);
        g_icon = (MimeWinIcon *)(page + 4096 + sizeof(*g_present));
        g_cursor_image = (MimeCursorImage *)(g_icon + 1);
    }
    return TRUE;
}

static ULONG window_id(WND *w)
{
    return (ULONG)(ULONG_PTR)WndHandle(w);
}

static ULONG64 hypercall(ULONG64 nr, ULONG64 a1)
{
    return HalMimeHypercall(nr, a1, 0, 0, 0, 0, 0, nullptr);
}

void HostWindowCreate(WND *w)
{
    ScreenSerial++;
    hypercall(MIME_HC_WIN_CREATE, window_id(w));
}

void HostWindowDestroy(WND *w)
{
    ScreenSerial++;
    hypercall(MIME_HC_WIN_DESTROY, window_id(w));
}

static MimeRect mime_rect(const RECT *r)
{
    return (MimeRect){r->left, r->top, r->right, r->bottom};
}

/*
 * maximized windows have no rounded corners. otherwise use DWMWA_WINDOW_CORNER_PREFERENCE or the frame default.
 * dwmapi stores the preference plus one in a window property.
 */
static uint32_t corner_radius(WND *w, const FRAME_METRICS *m)
{
    if ((w->Style & WS_MAXIMIZE) || (w->Class && w->Class->Fnid==MIME_FNID_MENU))
        return 0;
    switch ((ULONG_PTR)PropGetData(w, PropAtom(L"DwmCorner"))) {
    case 1 + 1: /* DWMWCP_DONOTROUND */
        return 0;
    case 2 + 1: /* DWMWCP_ROUND */
        return (uint32_t)W32MulDiv(8, (LONG)WndGetDpi(w), 96);
    case 3 + 1: /* DWMWCP_ROUNDSMALL */
        return (uint32_t)W32MulDiv(4, (LONG)WndGetDpi(w), 96);
    }
    return (uint32_t)m->CornerRadius;
}

static void host_icon(WND *w)
{
    HICON handles[] = {w->Icon, w->IconSmall, w->Class ? w->Class->Icon : nullptr,
                       w->Class ? w->Class->IconSmall : nullptr};
    SURFACE *surface = nullptr;
    HICON icon = nullptr;
    for (ULONG i = 0; i < RTL_NUMBER_OF(handles); i++) {
        surface = CursorIconImage(handles[i]);
        if (surface) {
            icon = handles[i];
            break;
        }
    }
    if (icon == w->HostIcon)
        return;
    MimeWinIcon *data = g_icon;
    memset(data, 0, sizeof(*data));
    data->window_id = window_id(w);
    if (surface) {
        SIZE_T size = (SIZE_T)surface->Width * surface->Height * 4;
        if (size > g_icon_capacity) {
            PHYSICAL_ADDRESS highest;
            highest.QuadPart = -1;
            PUCHAR pixels = MmAllocateContiguousMemory(size, highest);
            if (!pixels)
                return;
            if (g_icon_pixels)
                MmFreeContiguousMemory(g_icon_pixels);
            g_icon_pixels = pixels;
            g_icon_capacity = size;
        }
        data->width = (ULONG)surface->Width;
        data->height = (ULONG)surface->Height;
        data->stride = data->width * 4;
        for (LONG y = 0; y < surface->Height; y++)
            memcpy(g_icon_pixels + (SIZE_T)y * data->stride, surface->Bits + (SIZE_T)y * surface->Stride,
                   data->stride);
        data->pixels_phys = (ULONG64)MmGetPhysicalAddress(g_icon_pixels).QuadPart;
    }
    if (hypercall(MIME_HC_WIN_ICON, (ULONG64)MmGetPhysicalAddress(data).QuadPart) == MIME_HC_STATUS_OK)
        w->HostIcon = icon;
}

/* visible and mouse-sensitive bounds relative to the window. */
static void host_rects(WND *w, const FRAME_METRICS *m, RECT *visible, RECT *input)
{
    FrameGetVisibleRect(w, visible);
    *input = *visible;
    /* sizable frames receive mouse input over the invisible resize border, like DWM frames. */
    if ((w->Style & WS_THICKFRAME) && !(w->Style & (WS_MAXIMIZE | WS_MINIMIZE)) && m->VisibleInset)
        *input = (RECT){0, 0, w->WindowRect.right - w->WindowRect.left, w->WindowRect.bottom - w->WindowRect.top};
}

/* a window relative rectangle in physical pixels, the window's own when it is not stretched. */
static void host_pixels(const WND *w, RECT *r)
{
    r->left = WndToPhysical(w, r->left);
    r->top = WndToPhysical(w, r->top);
    r->right = WndToPhysical(w, r->right);
    r->bottom = WndToPhysical(w, r->bottom);
}

/* host bounds include the visible window and its resize border, in physical pixels. */
void HostPart(WND *w, RECT *part)
{
    FRAME_METRICS m;
    RECT visible, input;
    FrameGetMetrics(w->Style, w->ExStyle, WndFrameDpi(w), &m);
    host_rects(w, &m, &visible, &input);
    if (visible.right <= visible.left || visible.bottom <= visible.top)
        visible = (RECT){0, 0, w->WindowRect.right - w->WindowRect.left, w->WindowRect.bottom - w->WindowRect.top};
    *part = visible;
    if (input.right > input.left && input.bottom > input.top) {
        part->left = W32Min(part->left, input.left);
        part->top = W32Min(part->top, input.top);
        part->right = W32Max(part->right, input.right);
        part->bottom = W32Max(part->bottom, input.bottom);
    }
    host_pixels(w, part);
}

/* the 1 pixel border the compositor draws over the visible frame, 0xAARRGGBB, 0 for none. */
ULONG HostBorderColor(WND *w)
{
    FRAME_METRICS m;
    FrameGetMetrics(w->Style, w->ExStyle, WndFrameDpi(w), &m);
    if (!m.Border || (w->Style & WS_MAXIMIZE) || FrameClientOnly(w))
        return 0;
    BOOLEAN dark = PropGetData(w, PropAtom(L"DwmDarkMode")) != nullptr;
    ULONG color, themed;
    COLORREF frame = MetricsSysColor(COLOR_WINDOWFRAME);
    if (MetricsHighContrast())
        color = 0xFF000000u | ((frame & 0xFF) << 16) | (frame & 0xFF00) | ((frame >> 16) & 0xFF);
    else if (FrameBorderColor(dark, (w->Flags & WNDF_ACTIVE_FRAME) != 0, &themed))
        color = themed;
    else
        color = dark ? ((w->Flags & WNDF_ACTIVE_FRAME) ? 0x664C4C4Cu : 0x404C4C4Cu)
                     : ((w->Flags & WNDF_ACTIVE_FRAME) ? 0x3b000000u : 0x26000000u);
    ULONG_PTR v = (ULONG_PTR)PropGetData(w, PropAtom(L"DwmBorderColor"));
    if (v) {
        ULONG custom = (ULONG)(v - 1);
        if (custom == 0xFFFFFFFEu)
            color = 0;
        else if (custom != 0xFFFFFFFFu)
            color = 0xFF000000u | ((custom & 0xFF) << 16) | (custom & 0xFF00) | ((custom >> 16) & 0xFF);
    }
    return color;
}

void HostConfigure(WND *w, BOOLEAN activate)
{
    ScreenSerial++;
    if (!(w->Flags & WNDF_HOST_WINDOW) || !host_buffers())
        return;
    if (activate)
        w->Flags |= WNDF_ACTIVATE_PENDING;
    if (w->Flags & WNDF_HOST_MOVING)
        return;
    /* a layered window shows up once it has attributes or contents from UpdateLayeredWindow, unless constant alpha is zero. */
    BOOLEAN layer_visible = !(w->ExStyle & WS_EX_LAYERED) ||
                            (w->LayerFlags && ((w->LayerFlags & MIME_LAYER_UPDATE) ||
                                               !(w->LayerFlags & LWA_ALPHA) || w->LayerAlpha != 0));
    BOOLEAN ready = WndIsVisible(w) && !(w->ExStyle & 0x80000000u) && layer_visible;
    BOOLEAN visible = ready && ((w->Flags & WNDF_PRESENTED) || (w->Style & WS_MINIMIZE));
    MimeWinConfig *c = g_config;
    memset(c, 0, offsetof(MimeWinConfig, title));
    c->window_id = window_id(w);
    c->state_request = w->HostStateRequest;
    if (visible)
        c->flags |= MIME_WIN_VISIBLE;
    else if (ready && !(w->Flags & WNDF_PRESENTED) && !(w->Style & WS_MINIMIZE))
        c->flags |= MIME_WIN_PREPARE;
    if (w->ExStyle & WS_EX_TOPMOST)
        c->flags |= MIME_WIN_TOPMOST;
    if (w->Style & WS_MINIMIZE)
        c->flags |= MIME_WIN_MINIMIZED;
    if (w->Style & WS_MAXIMIZE)
        c->flags |= MIME_WIN_MAXIMIZED;
    if (w->Style & WS_THICKFRAME)
        c->flags |= MIME_WIN_RESIZABLE;
    if (w->Style & WS_MINIMIZEBOX)
        c->flags |= MIME_WIN_MINIMIZABLE;
    if (w->Style & WS_MAXIMIZEBOX)
        c->flags |= MIME_WIN_MAXIMIZABLE;
    if ((w->ExStyle & WS_EX_APPWINDOW) || (!w->Owner && !(w->ExStyle & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE))))
        c->flags |= MIME_WIN_APPWINDOW;
    /*
     * a thin border, as on Godot fullscreen windows, does not imply a title bar. Chromium/Electron fullscreen windows
     * strip WS_CAPTION and WS_THICKFRAME while keeping WS_MAXIMIZEBOX on an overlapped window; custom-frame windows
     * such as FL Studio use WS_POPUP with WS_MAXIMIZEBOX (and/or WS_MAXIMIZE) and fill the work area, which is the
     * monitor on a host that tells of no bar.
     */
    BOOLEAN custom_chrome = (w->Style & (WS_POPUP | WS_MAXIMIZEBOX)) == (WS_POPUP | WS_MAXIMIZEBOX);
    BOOLEAN fullscreen = (w->Flags & WNDF_FULLSCREEN) ||
                         ((w->Style & WS_CAPTION) != WS_CAPTION && !custom_chrome &&
                          !(w->Style & (WS_THICKFRAME | WS_MINIMIZE | WS_MAXIMIZE)) && WndCoversMonitor(w));
    if (fullscreen)
        c->flags |= MIME_WIN_FULLSCREEN;
    if (visible && (w->Flags & WNDF_ACTIVATE_PENDING)) {
        c->flags |= MIME_WIN_ACTIVATE;
        w->Flags &= ~WNDF_ACTIVATE_PENDING;
    }
    if (FrameHasCaption(w->Style, w->ExStyle) || (w->Class && (w->Class->Style & CS_DROPSHADOW)) ||
        (w->Style & (WS_THICKFRAME | WS_DLGFRAME | WS_BORDER)))
        c->flags |= MIME_WIN_SHADOW;
    FRAME_METRICS m;
    FrameGetMetrics(w->Style, w->ExStyle, WndFrameDpi(w), &m);
    BOOLEAN has_caption = FrameHasCaption(w->Style, w->ExStyle) &&
                          w->ClientRect.top - w->WindowRect.top > m.Border;
    if (w->ExStyle & (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW)) {
        if (!has_caption)
            c->flags |= MIME_WIN_TOOL;
    }
    if (w->ExStyle & WS_EX_NOACTIVATE)
        c->flags |= MIME_WIN_NOACTIVATE;
    if (w->ExStyle & WS_EX_TRANSPARENT)
        c->flags |= MIME_WIN_NOINPUT;
    if ((w->Style & WS_POPUP) && !has_caption && !(w->Style & WS_THICKFRAME))
        c->flags |= MIME_WIN_BARE;
    RECT physical;
    WndPhysicalRect(w, &physical);
    c->rect = mime_rect(&physical);
    RECT vis, input;
    host_rects(w, &m, &vis, &input);
    host_pixels(w, &vis);
    host_pixels(w, &input);
    c->visible = mime_rect(&vis);
    c->input = mime_rect(&input);
    c->corner_radius = (uint32_t)WndToPhysical(w, (LONG)corner_radius(w, &m));
    if (w->Flags & WNDF_ACTIVE_FRAME)
        c->flags |= MIME_WIN_ACTIVE;
    c->border_color = HostBorderColor(w);
    if (fullscreen) {
        c->corner_radius = 0;
        c->border_color = 0;
        c->flags &= ~MIME_WIN_SHADOW;
    }
    RECT drag[MIME_WIN_MAX_DRAG_RECTS];
    c->drag_count = FrameGetDragRects(w, drag, MIME_WIN_MAX_DRAG_RECTS);
    for (ULONG i = 0; i < c->drag_count; i++) {
        host_pixels(w, &drag[i]);
        c->drag[i] = mime_rect(&drag[i]);
    }
    c->owner_id = w->Owner ? window_id(w->Owner) : w->HostOwner ? window_id(w->HostOwner) : 0;
    c->dpi = WndHostDpi(w);
    /* the surface of a window that is not per monitor aware is drawn at the dpi of its awareness and stretched by the host. */
    if (w->Awareness < DPI_AWARE_PER_MONITOR && c->dpi != DpiScaleOf(w->Awareness))
        c->surface_dpi = DpiScaleOf(w->Awareness);
    /* constrain compositor resizing to application limits; apply a maximum only if one was set. */
    if ((w->Style & WS_THICKFRAME) && !(w->Style & WS_MINIMIZE)) {
        UINT dpi = WndGetDpi(w);
        POINT min = w->MinTrack.x ? w->MinTrack : (POINT){MetricsGetFor(SM_CXMINTRACK, dpi, w->Awareness),
                                                          MetricsGetFor(SM_CYMINTRACK, dpi, w->Awareness)};
        POINT max = w->MaxTrack;
        min = (POINT){WndToPhysical(w, min.x), WndToPhysical(w, min.y)};
        max = (POINT){WndToPhysical(w, max.x), WndToPhysical(w, max.y)};
        c->min_width = min.x;
        c->min_height = min.y;
        if (w->MaxTrack.x && w->MaxTrack.x < MetricsGetFor(SM_CXMAXTRACK, dpi, w->Awareness))
            c->max_width = max.x;
        if (w->MaxTrack.y && w->MaxTrack.y < MetricsGetFor(SM_CYMAXTRACK, dpi, w->Awareness))
            c->max_height = max.y;
    }
    if (w->Thread && w->Thread->Process) {
        W32PROCESS *process = w->Thread->Process;
        c->process_id = (ULONG)(ULONG_PTR)process->Pid;
        c->image_chars = process->ImageChars;
        memcpy(c->image_path, process->ImagePath, process->ImageChars * sizeof(WCHAR));
        c->image_path[process->ImageChars] = 0;
    }
    ULONG n = w->TextLength < 255 ? w->TextLength : 255;
    if (n)
        memcpy(c->title, w->Text, n * sizeof(WCHAR));
    c->title[n] = 0;
    c->title_chars = n;
    hypercall(MIME_HC_WIN_CONFIG, (ULONG64)MmGetPhysicalAddress(c).QuadPart);
    if ((c->flags & (MIME_WIN_VISIBLE | MIME_WIN_APPWINDOW)) == (MIME_WIN_VISIBLE | MIME_WIN_APPWINDOW))
        host_icon(w);
    else
        w->HostIcon = nullptr;
}

/* the compositor takes over the button during a move or resize; release it in the guest. */
BOOLEAN HostMoveSize(WND *w, ULONG edge)
{
    if (!(w->Flags & WNDF_HOST_WINDOW) || !host_buffers())
        return FALSE;
    if (HalMimeHypercall(MIME_HC_WIN_MOVESIZE, window_id(w), edge, 0, 0, 0, 0, nullptr) != MIME_HC_STATUS_OK)
        return FALSE;
    InputReleaseLeftButton();
    return TRUE;
}

static BOOLEAN host_present(WND *w, const RECT *dirty)
{
    /*
     * windows without a redirection bitmap show application-composed contents, never their GDI surface, unless
     * dcomp.dll composes them on the cpu into that surface for want of a gpu.
     */
    if ((w->ExStyle & WS_EX_NOREDIRECTIONBITMAP) && !PropGetData(w, MIME_PROP_COMPOSITION))
        return FALSE;
    SURFACE *s = LayerPrepare(w, dirty);
    if (!s || !host_buffers())
        return FALSE;
    MimeWinPresent *p = g_present;
    p->window_id = window_id(w);
    p->width = (uint32_t)s->Width;
    p->height = (uint32_t)s->Height;
    p->stride = (uint32_t)s->Stride;
    p->surface_phys = (uint64_t)MmGetPhysicalAddress(s->Bits).QuadPart;
    p->dirty = mime_rect(dirty);
    return hypercall(MIME_HC_WIN_PRESENT, (ULONG64)MmGetPhysicalAddress(p).QuadPart) == MIME_HC_STATUS_OK;
}

BOOLEAN HostPresent(WND *w, const RECT *dirty)
{
    ScreenSerial++;
    return host_present(w, dirty);
}

static BOOLEAN opaque_pixels(const UCHAR *pixels, LONG_PTR pitch, ULONG width, ULONG height)
{
    for (ULONG y = 0; y < height; y++) {
        const ULONG *row = (const ULONG *)(pixels + (LONG_PTR)y * pitch);
        for (ULONG x = 0; x < width; x++)
            if ((row[x] >> 24) != 255)
                return FALSE;
    }
    return TRUE;
}

/* Take the snapshot under the USER lock. */
static BOOLEAN opaque_target(WND *w, MIME_OPAQUE_PRESENT *snapshot, RECT *client)
{
    if (!w || !w->Thread || w->Thread->Process != W32GetProcess() || !(w->Flags & WNDF_HOST_WINDOW) ||
        (w->Flags & (WNDF_DESTROYING | WNDF_PRESENTS)) || !WndIsVisible(w) || w->FirstChild ||
        (w->Style & (WS_CHILD | WS_MINIMIZE)) || (w->ExStyle & (WS_EX_LAYERED | WS_EX_NOREDIRECTIONBITMAP |
        WS_EX_TRANSPARENT | WS_EX_LAYOUTRTL)) || w->Shape || w->LayerFlags)
        return FALSE;
    SURFACE *dst = w->Surface;
    if (!dst || !dst->Bits || dst->Bpp != 32)
        return FALSE;
    RECT physical = w->ClientRect;
    DpiRectConvert(&physical, w->Awareness, DPI_PHYSICAL);
    LONG index = MonitorFromRectIndex(&physical, FALSE);
    MIME_MONITOR_INFO monitor;
    if (index < 0 || !MonitorGet(index, &monitor) || (monitor.Flags & MIME_MONITORINFOF_HDR) ||
        physical.left < monitor.Rect.left || physical.top < monitor.Rect.top ||
        physical.right > monitor.Rect.right || physical.bottom > monitor.Rect.bottom)
        return FALSE;
    RECT r = w->ClientRect;
    RectOffset(&r, -w->WindowRect.left, -w->WindowRect.top);
    if (r.left < 0 || r.top < 0 || r.right > dst->Width || r.bottom > dst->Height || RectEmpty(&r))
        return FALSE;
    FrameSurfaceAlpha(w);
    if (!(dst->Flags & SURF_DEVICE))
        return FALSE;
    *snapshot = (MIME_OPAQUE_PRESENT){WndVisSerial, MonitorGeneration(), (ULONG)(r.right - r.left),
                                      (ULONG)(r.bottom - r.top), 0};
    *client = r;
    return TRUE;
}

static BOOLEAN opaque_current(const MIME_OPAQUE_PRESENT *req, const MIME_OPAQUE_PRESENT *current)
{
    return req->WindowGeneration == current->WindowGeneration && req->MonitorGeneration == current->MonitorGeneration &&
           req->Width == current->Width && req->Height == current->Height;
}

/* Placement and submission share the USER lock. The captured staging source
 * stays stable if the client changes its memory while this call runs. */
static NTSTATUS present_opaque(WND *w, MIME_OPAQUE_PRESENT *prepare, const MIME_OPAQUE_PRESENT *req,
                              const UCHAR *pixels, LONG_PTR pitch)
{
    MIME_OPAQUE_PRESENT current;
    RECT r;
    if (!opaque_target(w, &current, &r))
        return STATUS_NOT_SUPPORTED;
    if (prepare)
        return MimeCopyToUser(prepare, &current, sizeof(current));
    if (!opaque_current(req, &current))
        return STATUS_RETRY;
    SURFACE *dst = w->Surface;
    if (!pixels) {
        SURFACE *src = SurfaceLookup((HBITMAP)(ULONG_PTR)req->Bitmap);
        if (!src || !src->Bits || src->Bpp != 32 || src->Header.OwnerPid != PsGetCurrentProcessId() ||
            !(src->Flags & SURF_OWNS_BITS) || (src->Flags & (SURF_USER_BITS | SURF_FOREIGN)) || src->Window ||
            src == dst || (ULONG)src->Width != current.Width || (ULONG)src->Height != current.Height ||
            !opaque_pixels(src->Bits, src->Stride, current.Width, current.Height))
            return STATUS_NOT_SUPPORTED;
        pixels = src->Bits;
        pitch = src->Stride;
    }
    /* Save every pixel that the client copy or frame bleed can change. */
    RECT saved = r;
    FrameBleedBounds(w, &saved);
    RECT bounds = {0, 0, dst->Width, dst->Height};
    if (!RectIntersect(&saved, &saved, &bounds))
        return STATUS_NOT_SUPPORTED;
    SIZE_T row_bytes = (SIZE_T)(saved.right - saved.left) * 4;
    PUCHAR backup = ExAllocatePool2(POOL_FLAG_PAGED | POOL_FLAG_UNINITIALIZED,
                                   row_bytes * (saved.bottom - saved.top), W32_TAG('P','r','B','k'));
    if (!backup)
        return STATUS_NO_MEMORY;
    PUCHAR origin = dst->Bits + (LONG_PTR)saved.top * dst->Stride + (SIZE_T)saved.left * 4;
    for (LONG y = 0; y < saved.bottom - saved.top; y++)
        memcpy(backup + y * row_bytes, origin + (LONG_PTR)y * dst->Stride, row_bytes);
    for (ULONG y = 0; y < current.Height; y++)
        memcpy(dst->Bits + (LONG_PTR)(y + r.top) * dst->Stride + r.left * 4,
               pixels + (LONG_PTR)y * pitch, (SIZE_T)current.Width * 4);
    FrameBleed(w, &r);
    BOOLEAN accepted = host_present(w, &r);
    if (!accepted)
        for (LONG y = 0; y < saved.bottom - saved.top; y++)
            memcpy(origin + (LONG_PTR)y * dst->Stride, backup + y * row_bytes, row_bytes);
    ExFreePool(backup);
    if (!accepted)
        return STATUS_IO_DEVICE_ERROR;
    ScreenSerial++;
    if (!(w->Flags & WNDF_PRESENTED)) {
        w->Flags |= WNDF_PRESENTED;
        HostConfigure(w, FALSE);
    }
    return STATUS_SUCCESS;
}

BOOLEAN PaintPresentOpaque(WND *w, MIME_OPAQUE_PRESENT *user, BOOLEAN prepare)
{
    MIME_OPAQUE_PRESENT req;
    if (!user || (!prepare && !NT_SUCCESS(MimeCopyFromUser(&req, user, sizeof(req)))))
        return FALSE;
    return NT_SUCCESS(present_opaque(w, prepare ? user : nullptr, &req, nullptr, 0));
}

NTSTATUS PaintPresentOpaqueBits(HWND hwnd, const MIME_OPAQUE_BITS *user)
{
    MIME_OPAQUE_BITS req;
    NTSTATUS status = MimeCopyFromUser(&req, user, sizeof(req));
    if (!NT_SUCCESS(status))
        return status;
    if (!req.Target.Width || !req.Target.Height || req.Target.Width > 16384 || req.Target.Height > 16384)
        return STATUS_INVALID_PARAMETER;
    SIZE_T row = (SIZE_T)req.Target.Width * 4;
    SIZE_T bytes = row * req.Target.Height;
    ULONG64 span = (ULONG64)req.Pitch * (req.Target.Height - 1) + row;
    if (bytes > 256u * 1024 * 1024 || req.Pitch < row || !req.Pixels || req.Pixels > ~0ull - span)
        return STATUS_INVALID_PARAMETER;
    MIME_OPAQUE_PRESENT current;
    RECT client;
    UserEnter();
    BOOLEAN eligible = opaque_target(WndLookup(hwnd), &current, &client);
    UserLeave();
    if (!eligible)
        return STATUS_NOT_SUPPORTED;
    if (!opaque_current(&req.Target, &current))
        return STATUS_RETRY;
    PUCHAR pixels = ExAllocatePool2(POOL_FLAG_PAGED, bytes, W32_TAG('P','r','B','i'));
    if (!pixels)
        return STATUS_NO_MEMORY;
    if (req.Pitch == row) {
        status = MimeCopyFromUser(pixels, (const void *)(ULONG_PTR)req.Pixels, bytes);
    } else {
        for (ULONG y = 0; y < req.Target.Height; y++) {
            ULONG64 at = req.Pixels + (ULONG64)y * req.Pitch;
            status = MimeCopyFromUser(pixels + y * row, (const void *)(ULONG_PTR)at, row);
            if (!NT_SUCCESS(status))
                break;
        }
    }
    if (NT_SUCCESS(status)) {
        if (opaque_pixels(pixels, row, req.Target.Width, req.Target.Height)) {
            UserEnter();
            status = present_opaque(WndLookup(hwnd), nullptr, &req.Target, pixels, row);
            UserLeave();
        } else {
            status = STATUS_NOT_SUPPORTED;
        }
    }
    ExFreePool(pixels);
    return status;
}

BOOLEAN InputCursorHidden;

/* what the host shows: a MIME_CURSOR_*, or the cursor of a program with the top bit set. */
static ULONG g_host_cursor = ~0u;
static PUCHAR g_cursor_pixels;
static ULONG g_cursor_capacity;

static void cursor_hidden(BOOLEAN hidden);

/*
 * WM_SETCURSOR goes to the parent before the child and both set a cursor. the host has the last one alone, or the
 * pointer would blink between the two at each move.
 */
static PETHREAD g_cursor_hold;
static ULONG g_cursor_pending = ~0u;

BOOLEAN HostHoldCursor(void)
{
    if (g_cursor_hold)
        return FALSE;
    g_cursor_hold = PsGetCurrentThread();
    g_cursor_pending = ~0u;
    return TRUE;
}

void HostReleaseCursor(PETHREAD thread)
{
    if (g_cursor_hold != thread)
        return;
    g_cursor_hold = nullptr;
    ULONG pending = g_cursor_pending;
    g_cursor_pending = ~0u;
    if (pending == ~0u)
        return;
    if (!(pending & 0x80000000u))
        HostSetCursor(pending);
    else if (!HostSetCursorImage((HCURSOR)(ULONG_PTR)(pending & 0x7FFFFFFFu)))
        HostSetCursor(MIME_CURSOR_ARROW);
}

static BOOLEAN cursor_held(void)
{
    return g_cursor_hold && g_cursor_hold == PsGetCurrentThread();
}

void HostForgetCursor(HCURSOR cursor)
{
    ULONG key = 0x80000000u | (ULONG)(ULONG_PTR)cursor;
    if (g_host_cursor == key)
        g_host_cursor = ~0u;
    if (g_cursor_pending == key)
        g_cursor_pending = MIME_CURSOR_ARROW;
}

/* shows the image of a cursor a program made, which CaptureCursorShown was told of. false when the host cannot. */
BOOLEAN HostSetCursorImage(HCURSOR cursor)
{
    ULONG key = 0x80000000u | (ULONG)(ULONG_PTR)cursor;
    MIME_CAPTURE_SHAPE shape;
    if (!cursor_held() && key == g_host_cursor)
        return TRUE;
    if (!host_buffers() || !CaptureShownImage(nullptr, 0, &shape) || !shape.Size)
        return FALSE;
    if (cursor_held()) {
        g_cursor_pending = key;
        return TRUE;
    }
    if (shape.Size > g_cursor_capacity) {
        PHYSICAL_ADDRESS highest;
        highest.QuadPart = -1;
        PUCHAR pixels = MmAllocateContiguousMemory(shape.Size, highest);
        if (!pixels)
            return FALSE;
        if (g_cursor_pixels)
            MmFreeContiguousMemory(g_cursor_pixels);
        g_cursor_pixels = pixels;
        g_cursor_capacity = shape.Size;
    }
    CaptureShownImage(g_cursor_pixels, g_cursor_capacity, &shape);
    LONG hx = W32Max(shape.HotspotX, 0), hy = W32Max(shape.HotspotY, 0);
    MimeCursorImage *image = g_cursor_image;
    *image = (MimeCursorImage){shape.Width, shape.Height, shape.Pitch, (ULONG)W32Min(hx, (LONG)shape.Width - 1),
                               (ULONG)W32Min(hy, (LONG)shape.Height - 1), W32SystemDpi(),
                               (ULONG64)MmGetPhysicalAddress(g_cursor_pixels).QuadPart};
    if (hypercall(MIME_HC_WIN_CURSOR_IMAGE, (ULONG64)MmGetPhysicalAddress(image).QuadPart) != MIME_HC_STATUS_OK)
        return FALSE;
    g_host_cursor = key;
    cursor_hidden(FALSE);
    return TRUE;
}

void HostSetCursor(ULONG cursor)
{
    if (cursor_held()) {
        g_cursor_pending = cursor;
        return;
    }
    if (cursor == g_host_cursor)
        return;
    g_host_cursor = cursor;
    CaptureCursorKind(cursor);
    hypercall(MIME_HC_WIN_CURSOR, cursor);
    cursor_hidden(cursor == MIME_CURSOR_HIDDEN);
}

static void cursor_hidden(BOOLEAN hidden)
{
    if (hidden != InputCursorHidden) {
        InputCursorHidden = hidden;
        if (hidden)
            InputUpdatePointer();
        else
            InputCursorShown();
    }
}

void HostBeep(UINT type)
{
    hypercall(MIME_HC_BEEP, type);
}

BOOL NTAPI NtUserMessageBeep(UINT type)
{
    HostBeep(type);
    return TRUE;
}

/* presentation. */

void PaintPresent(WND *top)
{
    SURFACE *s = top ? top->Surface : nullptr;
    if (!s || !(top->Flags & WNDF_HOST_WINDOW) || RectEmpty(&s->Dirty))
        return;
    if (!WndIsVisible(top) || (top->Style & WS_MINIMIZE))
        return;
    /* draw a pending frame before the first present. */
    if (!(top->Flags & WNDF_PRESENTED) && (top->Flags & WNDF_FRAME_DIRTY) && !(top->LayerFlags & MIME_LAYER_UPDATE))
        return;
    RECT dirty = s->Dirty;
    SurfaceSetDirty(s, &(RECT){0, 0, 0, 0});
    /* the border only changes when the program painted against the client edge. */
    RECT client = top->ClientRect;
    RectOffset(&client, -top->WindowRect.left, -top->WindowRect.top);
    if (dirty.left <= client.left || dirty.right >= client.right || dirty.top <= client.top ||
        dirty.bottom >= client.bottom)
        FrameBleed(top, &dirty);
    if (ScreenHeldCount)
        ScreenHeldFlush(top);
    HostPresent(top, &dirty);
    if (!(top->Flags & WNDF_PRESENTED)) {
        top->Flags |= WNDF_PRESENTED;
        HostConfigure(top, FALSE);
    }
}

/* UserEnter serializes this queue with drawing, resize, and thread/window teardown. */
void SurfaceSetDirty(SURFACE *s, const RECT *dirty)
{
    *(RECT *)&s->Dirty = *dirty;
    WND *w = s->Window;
    BOOLEAN waits = w && w->Thread && !RectEmpty(dirty);
    if (waits && !s->Waits.Flink) {
        InsertTailList(&w->Thread->Presents, &s->Waits);
    } else if (!waits && s->Waits.Flink) {
        RemoveEntryList(&s->Waits);
        s->Waits.Flink = s->Waits.Blink = nullptr;
    }
}

void PaintFlushThread(W32THREAD *t)
{
    if (IsListEmpty(&t->Presents))
        return;
    /* Try each initial surface once, retaining hidden/deferred surfaces for a later flush. */
    LIST_ENTRY now = t->Presents;
    now.Flink->Blink = &now;
    now.Blink->Flink = &now;
    InitializeListHead(&t->Presents);
    while (!IsListEmpty(&now)) {
        SURFACE *s = CONTAINING_RECORD(RemoveHeadList(&now), SURFACE, Waits);
        InsertTailList(&t->Presents, &s->Waits);
        PaintPresent(s->Window);
    }
}

/* a surface may still be selected by window DCs when its window is resized or destroyed. */
void PaintRetireSurface(SURFACE *s)
{
    if (!s)
        return;
    SurfaceSetDirty(s, &(RECT){0, 0, 0, 0});
    s->Window = nullptr;
    if (s->Header.SelectCount)
        s->Flags |= SURF_RETIRED;
    else
        SurfaceDestroy(s);
}

/* window dcs. */

/* A retained DC can outlive a top-level backing surface after a resize. */
static void window_dc_surface(DC *dc, SURFACE *surface)
{
    if (dc->Surface == surface)
        return;
    SURFACE *old = dc->Surface;
    if (dc->DefaultBitmap) {
        SurfaceDestroy(dc->DefaultBitmap);
        dc->DefaultBitmap = nullptr;
    } else if (old && old->Header.SelectCount && --old->Header.SelectCount == 0 && (old->Flags & SURF_RETIRED)) {
        SurfaceDestroy(old);
    }
    dc->Surface = nullptr;
    DcSetSurface(dc, surface);
    if (surface)
        surface->Header.SelectCount++;
}

static HDC configure_window_dc(DC *dc, WND *w, HRGN clip, ULONG flags)
{
    DcSetWindow(dc, w);
    if (w && w != WndDesktop()) {
        dc->Dpi = WndGetDpi(w);
        dc->Awareness = w->Awareness;
    }
    WND *top = w ? WndTopLevel(w) : nullptr;
    SURFACE *s = top && top != WndDesktop() ? top->Surface : nullptr;
    dc->VisSerial = 0;
    dc->VisSurface = nullptr;
    dc->VisFlags = flags;
    if (!top || top == WndDesktop()) {
        /* screen and desktop DCs use virtual screen coordinates and are composed on read. */
        BOOLEAN virtual_screen = DpiVirtual(dc->Awareness);
        POINT origin;
        SURFACE *screen = virtual_screen ? ScreenVirtualSurface(dc->Awareness, &origin) : ScreenSurface();
        if (screen) {
            if (!virtual_screen)
                origin = ScreenOrigin();
            window_dc_surface(dc, screen);
            dc->Origin = (POINT){-origin.x, -origin.y};
            if (virtual_screen)
                ScreenVirtualVisibleRegion(dc->Awareness, &dc->VisRgn);
            else
                ScreenVisibleRegion(&dc->VisRgn);
            return (HDC)dc->Header.Handle;
        }
    }
    if (!s) {
        /* hidden windows and the desktop get a DC that measures without drawing. */
        if (!dc->DefaultBitmap) {
            window_dc_surface(dc, nullptr);
            dc->DefaultBitmap = SurfaceCreate(1, 1, 32, 0);
        }
        if (!dc->DefaultBitmap)
            return nullptr;
        DcSetSurface(dc, dc->DefaultBitmap);
        RgnClear(&dc->VisRgn);
        return (HDC)dc->Header.Handle;
    }
    window_dc_surface(dc, s);
    BOOLEAN client = !(flags & DCX_WINDOW);
    const RECT *origin = client ? &w->ClientRect : &w->WindowRect;
    dc->Origin = (POINT){origin->left - top->WindowRect.left, origin->top - top->WindowRect.top};
    dc->MirrorWidth = origin->right - origin->left;
    WndComputeVisRgn(w, client, flags, &dc->VisRgn);
    if (clip && (flags & (DCX_INTERSECTRGN | DCX_EXCLUDERGN))) {
        GDI_REGION *r = (GDI_REGION *)GdiLookup(clip, GDI_TYPE_REGION);
        if (r) {
            REGION tmp;
            RgnInit(&tmp);
            RgnCopy(&tmp, &r->Region);
            RgnOffset(&tmp, -top->WindowRect.left, -top->WindowRect.top);
            RgnCombine(&dc->VisRgn, &dc->VisRgn, &tmp, (flags & DCX_INTERSECTRGN) ? RGN_AND : RGN_DIFF);
            RgnFree(&tmp);
        }
    } else if (clip == (HRGN)1 && (flags & DCX_INTERSECTRGN)) {
        /* WM_NCPAINT passes 1 for the whole window. */
    }
    if (flags & DCX_INTERSECTUPDATE) {
        REGION upd;
        RgnInit(&upd);
        RgnCopy(&upd, &w->Update);
        RgnOffset(&upd, -top->WindowRect.left, -top->WindowRect.top);
        RgnCombine(&dc->VisRgn, &dc->VisRgn, &upd, RGN_AND);
        RgnFree(&upd);
    }
    if (!clip && !(flags & (DCX_INTERSECTRGN | DCX_EXCLUDERGN | DCX_INTERSECTUPDATE))) {
        dc->VisSerial = WndVisSerial;
        dc->VisSurface = s;
        dc->VisFlags = flags;
    }
    return (HDC)dc->Header.Handle;
}

HDC PaintGetDC(WND *w, HRGN clip, ULONG flags)
{
    BOOLEAN own = w && w != WndDesktop() && w->Class && (w->Class->Style & CS_OWNDC) &&
                  !(flags & (DCX_CACHE | DCX_WINDOW));
    DC *dc = own ? w->OwnDC : nullptr;
    BOOLEAN created = dc == nullptr;
    if (!dc) {
        dc = DcCreate(DC_WINDOW | DC_CACHE);
        if (!dc)
            return nullptr;
        if (own)
            w->OwnDC = dc;
    }
    HDC result = configure_window_dc(dc, w, clip, flags);
    if (!result && created)
        DcFree(dc);
    return result;
}

void PaintRefreshDC(DC *dc)
{
    WND *w = dc->Window;
    if (w && w->OwnDC == dc && !(dc->Flags & DC_PAINT)) {
        WND *top = WndTopLevel(w);
        SURFACE *s = top && top != WndDesktop() ? top->Surface : nullptr;
        if (s && dc->VisSerial == WndVisSerial && dc->VisSurface == s && dc->Surface == s &&
            dc->VisFlags == DCX_USESTYLE && dc->Awareness == w->Awareness && dc->Dpi == WndGetDpi(w))
            return;
        configure_window_dc(dc, w, nullptr, DCX_USESTYLE);
    }
}

/* a monitor DC exposes the screen through its display rectangle, with the monitor corner at DC origin 0, 0. */
HDC PaintGetMonitorDC(ULONG index)
{
    MIME_MONITOR_INFO m;
    SURFACE *screen = ScreenSurface();
    RECT visible;
    if (!screen || !MonitorGet(index, &m) || !ScreenMonitorRect(index, &visible))
        return nullptr;
    DC *dc = DcCreate(DC_WINDOW | DC_CACHE);
    if (!dc)
        return nullptr;
    /* a program that is not per monitor aware has the monitor in its own pixels. */
    if (DpiVirtual(dc->Awareness)) {
        POINT origin;
        RECT monitors[MIME_USER_MAX_MONITORS];
        SURFACE *virtual_screen = ScreenVirtualSurface(dc->Awareness, &origin);
        ULONG count = DpiVirtualMonitors(dc->Awareness, monitors);
        if (virtual_screen && index < count) {
            visible = monitors[index];
            RectOffset(&visible, -origin.x, -origin.y);
            screen = virtual_screen;
        }
    }
    DcSetWindow(dc, WndDesktop());
    dc->Dpi = dc->Awareness == DPI_AWARE_UNAWARE ? 96 : m.Dpi ? m.Dpi : 96;
    dc->OfMonitor = TRUE;
    dc->Monitor = index;
    DcSetSurface(dc, screen);
    screen->Header.SelectCount++;
    dc->Origin = (POINT){visible.left, visible.top};
    RgnSetRect(&dc->VisRgn, &visible);
    return (HDC)dc->Header.Handle;
}

void PaintReleaseDC(DC *dc)
{
    if (dc->Window && dc->Window->OwnDC == dc) {
        dc->Flags &= ~DC_PAINT;
        PaintRefreshDC(dc);
        return;
    }
    SURFACE *s = dc->DefaultBitmap ? nullptr : dc->Surface;
    WND *top = dc->Window ? WndTopLevel(dc->Window) : nullptr;
    DcFree(dc);
    if (s && s->Header.SelectCount && --s->Header.SelectCount == 0 && (s->Flags & SURF_RETIRED))
        SurfaceDestroy(s);
    (void)top;
}

/*
 * measured on windows 11: the dcs a program gets for a window laid out from the right are mirrored, with the
 * alignment of their text reversed as DC::dwSetLayout does. win32k draws the frame itself and keeps its own dcs plain.
 */
static HDC app_dc(WND *w, HDC hdc)
{
    DC *dc = hdc && (w->ExStyle & WS_EX_LAYOUTRTL) ? DcLookup(hdc) : nullptr;
    if (dc && !(dc->State.Layout & LAYOUT_RTL)) {
        dc->State.Layout |= LAYOUT_RTL;
        dc->State.TextAlign ^= TA_RIGHT;
    }
    return hdc;
}

HDC NTAPI NtUserGetDCEx(HWND hwnd, HRGN clip, ULONG flags)
{
    UserEnter();
    WND *w = hwnd ? WndLookup(hwnd) : WndDesktop();
    HDC dc = w ? app_dc(w, PaintGetDC(w, clip, flags)) : nullptr;
    UserLeave();
    return dc;
}

HDC NTAPI NtUserGetDC(HWND hwnd)
{
    return NtUserGetDCEx(hwnd, nullptr, DCX_USESTYLE);
}

HDC NTAPI NtUserGetWindowDC(HWND hwnd)
{
    return NtUserGetDCEx(hwnd, nullptr, DCX_WINDOW | DCX_USESTYLE);
}

/*
 * xxxSendNCPaint: WM_NCPAINT is given 1 when all of the window is to be drawn, otherwise a region of the screen, its
 * update region with the part of the frame, which is deleted after. measured on windows 11.
 */
void PaintSendNcPaint(WND *w)
{
    HRGN rgn = (HRGN)1;
    if (!RgnIsEmpty(&w->FrameUpdate)) {
        REGION part, left;
        RgnInit(&part);
        RgnInit(&left);
        RgnCopy(&part, &w->FrameUpdate);
        RgnOffset(&part, w->WindowRect.left, w->WindowRect.top);
        RgnCombine(&part, &part, &w->Update, RGN_OR);
        RgnCombineRect(&part, &part, &w->WindowRect, RGN_AND);
        RgnSetRect(&left, &w->WindowRect);
        RgnCombine(&left, &left, &part, RGN_DIFF);
        GDI_REGION *r = !RgnIsEmpty(&left) ? GdiCreateRegion() : nullptr;
        if (r) {
            RgnCopy(&r->Region, &part);
            rgn = (HRGN)r->Header.Handle;
        }
        RgnFree(&left);
        RgnFree(&part);
        RgnClear(&w->FrameUpdate);
    }
    MsgSend(w, WM_NCPAINT, (WPARAM)rgn, 0);
    GDI_OBJECT *o = rgn != (HRGN)1 ? GdiLookup(rgn, GDI_TYPE_REGION) : nullptr;
    if (o)
        GdiDeleteObject(o);
}

int NTAPI NtUserReleaseDC(HWND hwnd, HDC hdc)
{
    UserEnter();
    DC *dc = DcLookup(hdc);
    int ok = 0;
    if (dc && (dc->Flags & DC_WINDOW) && !(dc->Flags & DC_PAINT)) {
        BOOLEAN drew = (dc->Flags & DC_DREW) != 0;
        dc->Flags &= ~DC_DREW;
        WND *top = dc->Window ? WndTopLevel(dc->Window) : nullptr;
        PaintReleaseDC(dc);
        if (drew && top) {
            /*
             * present drawing outside the paint cycle from any thread. draw a pending frame even if the thread never
             * pumps messages.
             */
            if (!(top->Flags & WNDF_PRESENTED) && (top->Flags & WNDF_FRAME_DIRTY) && top->Thread == W32GetThread()) {
                UserReference(&top->Header);
                top->Flags &= ~WNDF_FRAME_DIRTY;
                PaintSendNcPaint(top);
                BOOLEAN gone = top->Header.Destroyed;
                UserDereference(&top->Header);
                if (gone)
                    top = nullptr;
            }
            if (top && !(top->Thread == W32GetThread() && top->Thread->UpdatingTop == top))
                PaintPresent(top);
        }
        ok = 1;
    }
    UserLeave();
    (void)hwnd;
    return ok;
}

/* the paint cycle. */

/* Draw a newly exposed background/frame synchronously without consuming WM_PAINT. */
void PaintSync(WND *w)
{
    if(!w || w->Header.Destroyed || (w->Flags&WNDF_DESTROYING)) return;
    if(w->Thread!=W32GetThread()) { MsgSendEvent(w,WM_SYNCPAINT,0,0);return; }
    UserReference(&w->Header);
    if(w->Flags&WNDF_FRAME_DIRTY) {w->Flags&=~WNDF_FRAME_DIRTY;PaintSendNcPaint(w);}
    if(!w->Header.Destroyed && (w->Flags&WNDF_ERASE_PENDING) && !RgnIsEmpty(&w->Update)) {
        HDC hdc=app_dc(w,PaintGetDC(w,nullptr,DCX_INTERSECTUPDATE|DCX_USESTYLE));
        if(hdc) {
            w->Flags&=~WNDF_ERASE_PENDING;
            if(MsgSend(w,WM_ERASEBKGND,(WPARAM)hdc,0)) w->Flags&=~WNDF_NEEDS_ERASE;
            DC *dc=DcLookup(hdc);if(dc) PaintReleaseDC(dc);
        }
    }
    UserDereference(&w->Header);
}

HDC PaintBegin(WND *w, PAINTSTRUCT *ps)
{
    memset(ps, 0, sizeof(*ps));
    UserReference(&w->Header);
    w->SyncPaint=FALSE;
    if (w->Flags & WNDF_FRAME_DIRTY) {
        w->Flags &= ~WNDF_FRAME_DIRTY;
        PaintSendNcPaint(w);
    }
    if (w->Header.Destroyed) {
        UserDereference(&w->Header);
        return nullptr;
    }
    RECT box = {0, 0, 0, 0};
    if (!RgnIsEmpty(&w->Update)) {
        box = w->Update.Extents;
        RectOffset(&box, -w->ClientRect.left, -w->ClientRect.top);
    }
    if (w->ExStyle & WS_EX_LAYOUTRTL) {
        LONG width = w->ClientRect.right - w->ClientRect.left;
        box = (RECT){width - box.right, box.top, width - box.left, box.bottom};
        if (box.left >= box.right)
            box = (RECT){0, 0, 0, 0};
    }
    HDC hdc = app_dc(w, PaintGetDC(w, nullptr, DCX_INTERSECTUPDATE | DCX_USESTYLE));
    BOOLEAN erase = (w->Flags & WNDF_ERASE_PENDING) != 0;
    WndValidate(w, nullptr);
    DC *dc = (DC *)GdiLookup(hdc, GDI_TYPE_DC);
    if (dc)
        dc->Flags |= DC_PAINT;
    ps->hdc = hdc;
    ps->rcPaint = box;
    ps->fErase = TRUE;
    if (erase && hdc) {
        LRESULT r = MsgSend(w, WM_ERASEBKGND, (WPARAM)hdc, 0);
        ps->fErase = r == 0;
    } else {
        ps->fErase = FALSE;
    }
    UserDereference(&w->Header);
    return hdc;
}

void PaintEnd(WND *w, const PAINTSTRUCT *ps)
{
    DC *dc = DcLookup(ps->hdc);
    WND *top = WndTopLevel(w);
    if (dc && (dc->Flags & DC_PAINT) && dc->Window == w)
        PaintReleaseDC(dc);
    /* children still waiting for paint will complete the picture before the next present. */
    if (top && top->Thread == W32GetThread() && top->Thread->UpdatingTop != top &&
        !WndFindNeedsPaint(top->Thread, WndHandle(top)))
        PaintPresent(top);
}

HDC NTAPI NtUserBeginPaint(HWND hwnd, PAINTSTRUCT *user_ps)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    HDC hdc = nullptr;
    if (w && w->Thread == W32GetThread()) {
        PAINTSTRUCT ps;
        hdc = PaintBegin(w, &ps);
        if (hdc && !NT_SUCCESS(MimeCopyToUser(user_ps, &ps, sizeof(ps)))) {
            DC *dc = DcLookup(hdc);
            if (dc)
                PaintReleaseDC(dc);
            hdc = nullptr;
        }
    }
    UserLeave();
    return hdc;
}

BOOL NTAPI NtUserEndPaint(HWND hwnd, const PAINTSTRUCT *user_ps)
{
    PAINTSTRUCT ps;
    if (!NT_SUCCESS(MimeCopyFromUser(&ps, user_ps, sizeof(ps))))
        return FALSE;
    UserEnter();
    WND *w = WndLookup(hwnd);
    if (w)
        PaintEnd(w, &ps);
    UserLeave();
    return TRUE;
}

/* invalidation services. */

static void client_rect_to_screen(WND *w, RECT *r)
{
    RectOffset(r, w->ClientRect.left, w->ClientRect.top);
}

static void update_now(WND *w, BOOLEAN children)
{
    W32THREAD *t = W32GetThread();
    WND *top = WndTopLevel(w);
    WND *prev_updating = t->UpdatingTop;
    if (top && top->Thread == t)
        t->UpdatingTop = top;
    for (int guard = 0; guard < 256; guard++) {
        WND *p = WndFindNeedsPaint(t, WndHandle(w));
        if (!p || (!children && p != w))
            break;
        UserReference(&p->Header);
        if (RgnIsEmpty(&p->Update) && !(p->Flags & WNDF_INTERNAL_PAINT)) {
            /* only the frame is dirty. */
            p->Flags &= ~WNDF_FRAME_DIRTY;
            PaintSendNcPaint(p);
        } else {
            p->Flags &= ~WNDF_INTERNAL_PAINT;
            MsgSend(p, WM_PAINT, 0, 0);
            /* force validation to prevent an endless paint loop. */
            if (!p->Header.Destroyed && !RgnIsEmpty(&p->Update))
                WndValidate(p, nullptr);
        }
        UserDereference(&p->Header);
    }
    t->UpdatingTop = prev_updating;
    top = WndTopLevel(w);
    if (top && top->Thread == t && t->UpdatingTop != top)
        PaintPresent(top);
}

BOOL NTAPI NtUserRedrawWindow(HWND hwnd, const RECT *user_rect, HRGN region, UINT flags)
{
    RECT rect;
    BOOLEAN have_rect = FALSE;
    if (user_rect) {
        if (!NT_SUCCESS(MimeCopyFromUser(&rect, user_rect, sizeof(rect))))
            return FALSE;
        have_rect = TRUE;
    }
    UserEnter();
    WND *w = hwnd ? WndLookup(hwnd) : nullptr;
    if (!hwnd) {
        WND *desktop = WndDesktop();
        for (WND *c = desktop ? desktop->FirstChild : nullptr; c; c = c->Next)
            if (c->Style & WS_VISIBLE)
                WndInvalidateRegion(c, nullptr, (flags | RDW_ALLCHILDREN | RDW_FRAME) & ~(RDW_UPDATENOW | RDW_ERASENOW));
        UserLeave();
        return TRUE;
    }
    if (!w) {
        UserLeave();
        return FALSE;
    }
    REGION rgn;
    RgnInit(&rgn);
    BOOLEAN whole = FALSE;
    if (region) {
        GDI_REGION *r = (GDI_REGION *)GdiLookup(region, GDI_TYPE_REGION);
        if (r) {
            RgnCopy(&rgn, &r->Region);
            RgnOffset(&rgn, w->ClientRect.left, w->ClientRect.top);
        }
    } else if (have_rect) {
        client_rect_to_screen(w, &rect);
        RgnSetRect(&rgn, &rect);
    } else {
        whole = TRUE;
    }
    if (flags & (RDW_INVALIDATE | RDW_VALIDATE | RDW_INTERNALPAINT | RDW_NOINTERNALPAINT)) {
        if (whole && !(flags & RDW_FRAME)) {
            RECT c = w->ClientRect;
            RgnSetRect(&rgn, &c);
            whole = FALSE;
        }
        WndInvalidateRegion(w, whole ? nullptr : &rgn, flags);
    }
    RgnFree(&rgn);
    if ((flags & (RDW_UPDATENOW | RDW_ERASENOW)) && w->Thread == W32GetThread())
        update_now(w, (flags & RDW_ALLCHILDREN) != 0 || !(flags & RDW_NOCHILDREN));
    UserLeave();
    return TRUE;
}

BOOL NTAPI NtUserInvalidateRect(HWND hwnd, const RECT *rect, BOOL erase)
{
    return NtUserRedrawWindow(hwnd, rect, nullptr, RDW_INVALIDATE | (erase ? RDW_ERASE : 0));
}

BOOL NTAPI NtUserValidateRect(HWND hwnd, const RECT *rect)
{
    return NtUserRedrawWindow(hwnd, rect, nullptr, RDW_VALIDATE | RDW_NOCHILDREN);
}

static void erase_update(WND *w)
{
    if (!(w->Flags & WNDF_ERASE_PENDING) || w->Thread != W32GetThread())
        return;
    HDC hdc = app_dc(w, PaintGetDC(w, nullptr, DCX_INTERSECTUPDATE | DCX_USESTYLE));
    w->Flags &= ~WNDF_ERASE_PENDING;
    if (hdc) {
        MsgSend(w, WM_ERASEBKGND, (WPARAM)hdc, 0);
        DC *dc = DcLookup(hdc);
        if (dc)
            PaintReleaseDC(dc);
    }
}

BOOL NTAPI NtUserGetUpdateRect(HWND hwnd, LPRECT user_rect, BOOL erase)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    BOOL nonempty = FALSE;
    if (w) {
        RECT box = {0, 0, 0, 0};
        if (!RgnIsEmpty(&w->Update)) {
            box = w->Update.Extents;
            RectOffset(&box, -w->ClientRect.left, -w->ClientRect.top);
            nonempty = TRUE;
        }
        if (user_rect)
            MimeCopyToUser(user_rect, &box, sizeof(box));
        if (erase && nonempty)
            erase_update(w);
    }
    UserLeave();
    return nonempty;
}

int NTAPI NtUserGetUpdateRgn(HWND hwnd, HRGN region, BOOL erase)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    GDI_REGION *r = (GDI_REGION *)GdiLookup(region, GDI_TYPE_REGION);
    int kind = ERROR;
    if (w && r && RgnCopy(&r->Region, &w->Update)) {
        RgnOffset(&r->Region, -w->ClientRect.left, -w->ClientRect.top);
        kind = RgnComplexity(&r->Region);
        if (erase && kind != NULLREGION)
            erase_update(w);
    }
    UserLeave();
    return kind;
}

/*
 * _ExcludeUpdateRgn: what the window waits to paint leaves the clip of the dc, and the kind of what is left to draw in
 * comes back.
 */
int NTAPI NtUserExcludeUpdateRgn(HDC hdc, HWND hwnd)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    DC *dc = DcLookup(hdc);
    int kind = ERROR;
    if (!w) {
        W32SetLastError(ERROR_INVALID_WINDOW_HANDLE);
    } else if (dc) {
        if (!RgnIsEmpty(&w->Update)) {
            const WND *of = dc->Window ? dc->Window : w;
            REGION waits;
            RgnInit(&waits);
            RgnCopy(&waits, &w->Update);
            RgnOffset(&waits, -of->ClientRect.left, -of->ClientRect.top);
            DcSelectClip(dc, &waits, RGN_DIFF);
            RgnFree(&waits);
        }
        REGION clip;
        RgnInit(&clip);
        kind = DcGetClip(dc, &clip) ? RgnComplexity(&clip) : NULLREGION;
        RgnFree(&clip);
    }
    UserLeave();
    return kind;
}
