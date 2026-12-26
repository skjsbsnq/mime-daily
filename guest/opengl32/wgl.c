/*
 * wgl: pixel formats, contexts and presenting windows.
 *
 * a window's default framebuffer is a surface: a back buffer the host keeps and copies to a layer over the window's
 * client area at each swap. the surface follows the window's size and position, checked when a frame starts and when
 * it is presented.
 */
#include "opengl32.h"
#include "dlist.h"

#include <mime/pixelformat.h>

#ifndef ERROR_DC_NOT_FOUND
#define ERROR_DC_NOT_FOUND 1425L
#endif

#define MAX_FRAMES_IN_FLIGHT 2

/* the highest version a context has. */
#define GL_MAX_MAJOR 4
#define GL_MAX_MINOR 5

static GlSurface *g_surfaces;

static int dc_pixel_format(HDC dc)
{
    DWORD v = 0;
    if (!NtGdiGetDCDword(dc, MIME_DCDW_PIXELFORMAT, &v))
        return 0;
    return (int)v;
}

static void set_last_error(DWORD error)
{
    NtCurrentTeb()->LastErrorValue = error;
}

/* ---------------------------------------------------------------- pixel formats */

GLAPI int WINAPI wglDescribePixelFormat(HDC dc, int format, UINT size, PIXELFORMATDESCRIPTOR *pfd)
{
    if (!pfd)
        return MIME_PIXEL_FORMAT_COUNT;
    if (format < 1 || format > MIME_PIXEL_FORMAT_COUNT || size < sizeof(PIXELFORMATDESCRIPTOR)) {
        set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    MimeDescribePixelFormat(format, pfd);
    return MIME_PIXEL_FORMAT_COUNT;
}

GLAPI int WINAPI wglChoosePixelFormat(HDC dc, const PIXELFORMATDESCRIPTOR *want)
{
    if (!want) {
        set_last_error(ERROR_INVALID_PARAMETER);
        return 0;
    }
    return MimeChoosePixelFormat(want);
}

GLAPI int WINAPI wglGetPixelFormat(HDC dc)
{
    return dc_pixel_format(dc);
}

GLAPI BOOL WINAPI wglSetPixelFormat(HDC dc, int format, const PIXELFORMATDESCRIPTOR *pfd)
{
    if (format < 1 || format > MIME_PIXEL_FORMAT_COUNT) {
        set_last_error(ERROR_INVALID_PIXEL_FORMAT);
        return FALSE;
    }
    return NtGdiSetPixelFormat(dc, format);
}

static BOOL gpu_format(int format)
{
    return format >= 1 && format <= MIME_PIXEL_FORMAT_COUNT &&
           !(MimePixelFormats[format - 1].Flags & PFD_GENERIC_FORMAT);
}

static int attrib_of(int format, int attrib, BOOL *ok)
{
    PIXELFORMATDESCRIPTOR p;
    MimeDescribePixelFormat(format, &p);
    *ok = TRUE;
    switch (attrib) {
    case WGL_NUMBER_PIXEL_FORMATS_ARB:
        return MIME_PIXEL_FORMAT_COUNT;
    case WGL_DRAW_TO_WINDOW_ARB:
        return !!(p.dwFlags & PFD_DRAW_TO_WINDOW);
    case WGL_DRAW_TO_BITMAP_ARB:
        return !!(p.dwFlags & PFD_DRAW_TO_BITMAP);
    case WGL_ACCELERATION_ARB:
        return (p.dwFlags & PFD_GENERIC_FORMAT) ? WGL_NO_ACCELERATION_ARB : WGL_FULL_ACCELERATION_ARB;
    case WGL_SWAP_METHOD_ARB:
        return WGL_SWAP_COPY_ARB;
    case WGL_SUPPORT_GDI_ARB:
        return !!(p.dwFlags & PFD_SUPPORT_GDI);
    case WGL_SUPPORT_OPENGL_ARB:
        return !!(p.dwFlags & PFD_SUPPORT_OPENGL);
    case WGL_DOUBLE_BUFFER_ARB:
        return !!(p.dwFlags & PFD_DOUBLEBUFFER);
    case WGL_STEREO_ARB:
        return 0;
    case WGL_PIXEL_TYPE_ARB:
        return p.iPixelType == PFD_TYPE_RGBA ? WGL_TYPE_RGBA_ARB : WGL_TYPE_COLORINDEX_ARB;
    case WGL_COLOR_BITS_ARB:
        return p.cColorBits;
    case WGL_RED_BITS_ARB:
        return p.cRedBits;
    case WGL_RED_SHIFT_ARB:
        return p.cRedShift;
    case WGL_GREEN_BITS_ARB:
        return p.cGreenBits;
    case WGL_GREEN_SHIFT_ARB:
        return p.cGreenShift;
    case WGL_BLUE_BITS_ARB:
        return p.cBlueBits;
    case WGL_BLUE_SHIFT_ARB:
        return p.cBlueShift;
    case WGL_ALPHA_BITS_ARB:
        return p.cAlphaBits;
    case WGL_ALPHA_SHIFT_ARB:
        return p.cAlphaShift;
    case WGL_ACCUM_BITS_ARB:
        return p.cAccumBits;
    case WGL_ACCUM_RED_BITS_ARB:
        return p.cAccumRedBits;
    case WGL_ACCUM_GREEN_BITS_ARB:
        return p.cAccumGreenBits;
    case WGL_ACCUM_BLUE_BITS_ARB:
        return p.cAccumBlueBits;
    case WGL_ACCUM_ALPHA_BITS_ARB:
        return p.cAccumAlphaBits;
    case WGL_NEED_PALETTE_ARB:
        return !!(p.dwFlags & PFD_NEED_PALETTE);
    case WGL_NEED_SYSTEM_PALETTE_ARB:
        return !!(p.dwFlags & PFD_NEED_SYSTEM_PALETTE);
    case WGL_SWAP_LAYER_BUFFERS_ARB:
        return !!(p.dwFlags & PFD_SWAP_LAYER_BUFFERS);
    /* the extension says the main plane always shares them, and is never transparent. */
    case WGL_SHARE_DEPTH_ARB:
    case WGL_SHARE_STENCIL_ARB:
    case WGL_SHARE_ACCUM_ARB:
        return 1;
    case WGL_TRANSPARENT_ARB:
    case WGL_TRANSPARENT_RED_VALUE_ARB:
    case WGL_TRANSPARENT_GREEN_VALUE_ARB:
    case WGL_TRANSPARENT_BLUE_VALUE_ARB:
    case WGL_TRANSPARENT_ALPHA_VALUE_ARB:
    case WGL_TRANSPARENT_INDEX_VALUE_ARB:
        return 0;
    case WGL_DEPTH_BITS_ARB:
        return p.cDepthBits;
    case WGL_STENCIL_BITS_ARB:
        return p.cStencilBits;
    case WGL_AUX_BUFFERS_ARB:
    case WGL_SAMPLE_BUFFERS_ARB:
    case WGL_SAMPLES_ARB:
    case WGL_NUMBER_OVERLAYS_ARB:
    case WGL_NUMBER_UNDERLAYS_ARB:
        return 0;
    case WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB:
        return gpu_format(format);
    default:
        *ok = FALSE;
        return 0;
    }
}

GLAPI BOOL WINAPI wglGetPixelFormatAttribivARB(HDC dc, int format, int layer, UINT count, const int *attribs,
                                                int *values)
{
    if ((format < 1 || format > MIME_PIXEL_FORMAT_COUNT) && !(count == 1 && attribs[0] == WGL_NUMBER_PIXEL_FORMATS_ARB)) {
        set_last_error(ERROR_INVALID_PIXEL_FORMAT);
        return FALSE;
    }
    for (UINT i = 0; i < count; i++) {
        BOOL ok;
        values[i] = attrib_of(format < 1 ? 1 : format, attribs[i], &ok);
        if (!ok) {
            set_last_error(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
    }
    return TRUE;
}

GLAPI BOOL WINAPI wglGetPixelFormatAttribfvARB(HDC dc, int format, int layer, UINT count, const int *attribs,
                                                FLOAT *values)
{
    int tmp[64];
    if (count > 64 || !wglGetPixelFormatAttribivARB(dc, format, layer, count, attribs, tmp))
        return FALSE;
    for (UINT i = 0; i < count; i++)
        values[i] = (FLOAT)tmp[i];
    return TRUE;
}

/* the formats meeting every integer requirement, the closest first. */
GLAPI BOOL WINAPI wglChoosePixelFormatARB(HDC dc, const int *iattribs, const FLOAT *fattribs, UINT max, int *formats,
                                           UINT *count)
{
    int scores[MIME_PIXEL_FORMAT_COUNT + 1];
    int found[MIME_PIXEL_FORMAT_COUNT];
    UINT n = 0;
    for (int f = 1; f <= MIME_PIXEL_FORMAT_COUNT; f++) {
        BOOL match = TRUE;
        int score = 0;
        for (const int *a = iattribs; a && a[0] && match; a += 2) {
            BOOL ok;
            int v = attrib_of(f, a[0], &ok);
            if (!ok)
                continue;
            switch (a[0]) {
            case WGL_COLOR_BITS_ARB:
            case WGL_RED_BITS_ARB:
            case WGL_GREEN_BITS_ARB:
            case WGL_BLUE_BITS_ARB:
            case WGL_ALPHA_BITS_ARB:
            case WGL_DEPTH_BITS_ARB:
            case WGL_STENCIL_BITS_ARB:
            case WGL_ACCUM_BITS_ARB:
            case WGL_ACCUM_RED_BITS_ARB:
            case WGL_ACCUM_GREEN_BITS_ARB:
            case WGL_ACCUM_BLUE_BITS_ARB:
            case WGL_ACCUM_ALPHA_BITS_ARB:
            case WGL_SAMPLES_ARB:
            case WGL_SAMPLE_BUFFERS_ARB:
            case WGL_AUX_BUFFERS_ARB:
                if (v < a[1])
                    match = FALSE;
                score += v - a[1];
                break;
            case WGL_SWAP_METHOD_ARB:
                break;
            default:
                if (v != a[1])
                    match = FALSE;
                break;
            }
        }
        if (match) {
            scores[f] = score;
            UINT i = n++;
            while (i > 0 && scores[found[i - 1]] > score) {
                found[i] = found[i - 1];
                i--;
            }
            found[i] = f;
        }
    }
    for (UINT i = 0; i < n && i < max; i++)
        formats[i] = found[i];
    *count = n < max ? n : max;
    return TRUE;
}

/* ---------------------------------------------------------------- surfaces */

static void format_buffers(int pixel_format, uint32_t *depth, uint32_t *stencil)
{
    PIXELFORMATDESCRIPTOR p;
    uint32_t swizzle;
    BOOL compressed;
    *depth = *stencil = 0;
    if (pixel_format < 1 || pixel_format > MIME_PIXEL_FORMAT_COUNT)
        return;
    MimeDescribePixelFormat(pixel_format, &p);
    if (p.cDepthBits && p.cStencilBits)
        *depth = *stencil = gl_mtl_format(GL_DEPTH24_STENCIL8, 0, 0, &swizzle, &compressed);
    else if (p.cDepthBits)
        *depth = gl_mtl_format(GL_DEPTH_COMPONENT24, 0, 0, &swizzle, &compressed);
    else if (p.cStencilBits)
        *stencil = MTL_S8;
}

static BOOL dc_bitmap(HDC dc, DIBSECTION *d)
{
    HANDLE bitmap = NtGdiGetDCObject(dc, OBJ_BITMAP);
    memset(d, 0, sizeof(*d));
    return bitmap && NtGdiExtGetObjectW(bitmap, sizeof(*d), d) >= (int)sizeof(BITMAP);
}

/* a memory dc has a surface of its own that no window shows, of the size of the bitmap selected in it. */
static BOOL surface_info(HDC dc, MIME_GPU_SURFACE *info)
{
    if (NtGdiMimeGpuGetSurface(dc, info))
        return TRUE;
    DIBSECTION d;
    if (!dc_bitmap(dc, &d))
        return FALSE;
    memset(info, 0, sizeof(*info));
    info->Width = (ULONG)d.dsBm.bmWidth;
    info->Height = (ULONG)(d.dsBm.bmHeight < 0 ? -d.dsBm.bmHeight : d.dsBm.bmHeight);
    return TRUE;
}

GlSurface *gl_surface_for(HDC dc, int pixel_format)
{
    MIME_GPU_SURFACE info;
    if (!surface_info(dc, &info))
        return nullptr;
    HDC memory = info.Window ? nullptr : dc;
    gl_device_lock();
    GlSurface *s = g_surfaces;
    while (s && (s->hwnd != info.Window || s->memory != memory))
        s = s->next;
    if (!s) {
        s = gl_alloc(sizeof(GlSurface));
        if (s) {
            s->hwnd = info.Window;
            s->memory = memory;
            s->id = gl_new_id(ID_SURFACE);
            s->sync = TRUE;
            format_buffers(pixel_format, &s->depth_format, &s->stencil_format);
            s->next = g_surfaces;
            g_surfaces = s;
        }
    }
    gl_device_unlock();
    if (s)
        gl_surface_refresh(s, dc);
    return s;
}

/* sends the window's current region to the host when it changed. */
void gl_surface_refresh(GlSurface *s, HDC dc)
{
    MIME_GPU_SURFACE info;
    if (!surface_info(dc, &info) || info.Window != s->hwnd)
        return;
    ULONG stamp = info.Stamp;
    info.Stamp = 0;
    gl_device_lock();
    if (s->configured && !memcmp(&info, &s->info, sizeof(info))) {
        gl_device_unlock();
        return;
    }
    GlContext *owner = GlDev.owner;
    if (owner && owner->surface == s && (s->info.Width != info.Width || s->info.Height != info.Height)) {
        /* Finish work targeting the old image before its surface ID names new storage. */
        gl_flush_clears(owner);
        gl_end_pass(owner);
    }
    s->info = info;
    s->configured = TRUE;
    MimeGpuSurfaceConfig *c = gl_emit(MIME_GPU_SURFACE_CONFIG, sizeof(MimeGpuSurfaceConfig));
    c->id = s->id;
    c->window_id = info.HostWindow;
    c->x = info.X;
    c->y = info.Y;
    c->width = info.Width ? info.Width : 1;
    c->height = info.Height ? info.Height : 1;
    c->color_format = 80; /* MTLPixelFormatBGRA8Unorm */
    c->depth_format = (uint16_t)s->depth_format;
    c->stencil_format = (uint16_t)s->stencil_format;
    c->sync = (uint16_t)s->sync;
    c->samples = 1;
    c->source = (uint32_t)(ULONG_PTR)info.Window;
    c->order = info.Order;
    c->visible[0] = info.Visible.left;
    c->visible[1] = info.Visible.top;
    c->visible[2] = info.Visible.right;
    c->visible[3] = info.Visible.bottom;
    c->stamp = stamp;
    gl_device_unlock();
}

/* ---------------------------------------------------------------- contexts */

static HGLRC create_context(HDC dc, GlContext *share, int major, int minor, int profile)
{
    int format = dc_pixel_format(dc);
    if (!format) {
        set_last_error(ERROR_INVALID_PIXEL_FORMAT);
        return nullptr;
    }
    if (!gl_device_open()) {
        set_last_error(ERROR_NOT_SUPPORTED);
        return nullptr;
    }
    GlContext *ctx = gl_alloc(sizeof(GlContext));
    if (!ctx)
        return nullptr;
    if (share) {
        ctx->shared = share->shared;
        __atomic_fetch_add(&ctx->shared->refs, 1, __ATOMIC_ACQ_REL);
    } else {
        ctx->shared = gl_alloc(sizeof(GlShared));
        ctx->shared->refs = 1;
    }
    ctx->pixel_format = format;
    MimeDescribePixelFormat(format, &ctx->pfd);
    ctx->software = !gpu_format(format);
    /* Microsoft's software renderer has OpenGL 1.1 and no profiles. */
    if (ctx->software) {
        major = 1;
        minor = 1;
        profile = WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB;
    }
    ctx->major = major;
    ctx->minor = minor;
    ctx->profile = profile;
    gl_context_init(ctx);
    return (HGLRC)ctx;
}

GLAPI HGLRC WINAPI wglCreateContext(HDC dc)
{
    return create_context(dc, nullptr, GL_MAX_MAJOR, GL_MAX_MINOR, WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB);
}

GLAPI HGLRC WINAPI wglCreateLayerContext(HDC dc, int layer)
{
    if (layer) {
        set_last_error(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    return wglCreateContext(dc);
}

GLAPI HGLRC WINAPI wglCreateContextAttribsARB(HDC dc, HGLRC share, const int *attribs)
{
    int major = 1, minor = 0, profile = WGL_CONTEXT_CORE_PROFILE_BIT_ARB, flags = 0, reset = WGL_NO_RESET_NOTIFICATION_ARB;
    for (const int *a = attribs; a && a[0]; a += 2) {
        switch (a[0]) {
        case WGL_CONTEXT_MAJOR_VERSION_ARB:
            major = a[1];
            break;
        case WGL_CONTEXT_MINOR_VERSION_ARB:
            minor = a[1];
            break;
        case WGL_CONTEXT_PROFILE_MASK_ARB:
            profile = a[1];
            break;
        case WGL_CONTEXT_FLAGS_ARB:
            flags = a[1];
            break;
        case WGL_CONTEXT_RESET_NOTIFICATION_STRATEGY_ARB:
            reset = a[1];
            break;
        default:
            break;
        }
    }
    int format = dc_pixel_format(dc);
    BOOL generic = format && !gpu_format(format);
    if (generic ? (major > 1 || (major == 1 && minor > 1)) : (major > GL_MAX_MAJOR || (major == GL_MAX_MAJOR && minor > GL_MAX_MINOR))) {
        set_last_error(ERROR_INVALID_VERSION_ARB);
        return nullptr;
    }
    /* below 3.2 there are no profiles: the context is compatible, and a driver gives it the highest version it has. */
    if (major < 3 || (major == 3 && minor < 2)) {
        profile = WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB;
        major = GL_MAX_MAJOR;
        minor = GL_MAX_MINOR;
    }
    if ((flags & ~(WGL_CONTEXT_DEBUG_BIT_ARB | WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB | WGL_CONTEXT_ROBUST_ACCESS_BIT_ARB)) ||
        (reset != WGL_NO_RESET_NOTIFICATION_ARB && reset != WGL_LOSE_CONTEXT_ON_RESET_ARB)) {
        set_last_error(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    HGLRC rc = create_context(dc, (GlContext *)share, major, minor, profile);
    GlContext *created = (GlContext *)rc;
    if (created) {
        created->flags = ((flags & WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB) ? GL_CONTEXT_FLAG_FORWARD_COMPATIBLE_BIT : 0) |
                         ((flags & WGL_CONTEXT_DEBUG_BIT_ARB) ? GL_CONTEXT_FLAG_DEBUG_BIT : 0) |
                         ((flags & WGL_CONTEXT_ROBUST_ACCESS_BIT_ARB) ? GL_CONTEXT_FLAG_ROBUST_ACCESS_BIT : 0);
        created->reset_strategy = reset == WGL_LOSE_CONTEXT_ON_RESET_ARB ? GL_LOSE_CONTEXT_ON_RESET : GL_NO_RESET_NOTIFICATION;
        if (flags & WGL_CONTEXT_DEBUG_BIT_ARB)
          gl_ff_capability(created, GL_DEBUG_OUTPUT, TRUE);
    }
    return rc;
}

static void release_current(void)
{
    GlContext *ctx = gl_current();
    if (!ctx)
        return;
    gl_device_lock();
    gl_flush_clears(ctx);
    gl_end_pass(ctx);
    MimeGpuCmd *f = gl_emit(MIME_GPU_FLUSH, sizeof(MimeGpuCmd));
    (void)f;
    gl_publish();
    gl_device_unlock();
    ctx->thread = 0;
    NtCurrentTeb()->glCurrentRC = nullptr;
}

GLAPI BOOL WINAPI wglMakeCurrent(HDC dc, HGLRC rc)
{
    GlContext *ctx = (GlContext *)rc;
    DWORD self = (DWORD)(ULONG_PTR)NtCurrentTeb()->ClientId.UniqueThread;
    if (ctx && ctx->thread && ctx->thread != self) {
        set_last_error(ERROR_BUSY);
        return FALSE;
    }
    if (gl_current() == ctx && (!ctx || ctx->dc == dc))
        return TRUE;
    release_current();
    if (!ctx)
        return TRUE;
    int format = dc_pixel_format(dc);
    if (format != ctx->pixel_format) {
        set_last_error(ERROR_INVALID_PIXEL_FORMAT);
        return FALSE;
    }
    GlSurface *s = gl_surface_for(dc, format);
    if (!s) {
        set_last_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    ctx->dc = dc;
    ctx->surface = s;
    ctx->thread = self;
    ctx->dirty = DIRTY_ALL;
    ctx->pass_open = FALSE;
    gl_invalidate_bindings(ctx);
    if (!ctx->made_current) {
        ctx->made_current = TRUE;
        ctx->viewport[2] = ctx->scissor[2] = (GLint)s->info.Width;
        ctx->viewport[3] = ctx->scissor[3] = (GLint)s->info.Height;
    }
    NtCurrentTeb()->glCurrentRC = ctx;
    return TRUE;
}

GLAPI BOOL WINAPI wglMakeContextCurrentARB(HDC draw, HDC read, HGLRC rc)
{
    return wglMakeCurrent(draw, rc);
}

GLAPI HGLRC WINAPI wglGetCurrentContext(void)
{
    return (HGLRC)gl_current();
}

GLAPI HDC WINAPI wglGetCurrentDC(void)
{
    GlContext *ctx = gl_current();
    return ctx ? ctx->dc : nullptr;
}

GLAPI HDC WINAPI wglGetCurrentReadDCARB(void)
{
    return wglGetCurrentDC();
}

GLAPI BOOL WINAPI wglDeleteContext(HGLRC rc)
{
    GlContext *ctx = (GlContext *)rc;
    if (!ctx) {
        set_last_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if (gl_current() == ctx)
        release_current();
    else if (ctx->thread) {
        set_last_error(ERROR_BUSY);
        return FALSE;
    }
    /* the share group's objects stay with the other contexts; their memory is kept for now. */
    if (__atomic_sub_fetch(&ctx->shared->refs, 1, __ATOMIC_ACQ_REL) == 0)
        gl_dl_shared_destroy(ctx->shared);
    gl_dl_destroy(ctx);
    gl_queries_destroy(ctx);
    gl_stage_context_destroy(ctx);
    gl_pipeline_context_destroy(ctx);
    gl_ff_destroy(ctx);
    gl_debug_destroy(ctx);
    /* the host keeps the state of the last context that sent commands, which the next one must not look at. */
    gl_device_lock();
    if (GlDev.owner == ctx)
        GlDev.owner = nullptr;
    gl_device_unlock();
    gl_free(ctx);
    return TRUE;
}

GLAPI BOOL WINAPI wglShareLists(HGLRC a, HGLRC b)
{
    GlContext *src = (GlContext *)a, *dst = (GlContext *)b;
    if (!src || !dst) {
        set_last_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if (dst->shared == src->shared)
        return TRUE;
    __atomic_fetch_sub(&dst->shared->refs, 1, __ATOMIC_ACQ_REL);
    dst->shared = src->shared;
    __atomic_fetch_add(&dst->shared->refs, 1, __ATOMIC_ACQ_REL);
    return TRUE;
}

GLAPI BOOL WINAPI wglCopyContext(HGLRC src, HGLRC dst, UINT mask)
{
    set_last_error(ERROR_NOT_SUPPORTED);
    return FALSE;
}

/* ---------------------------------------------------------------- presenting */

/*
 * what was drawn for a memory dc goes to the bits of its bitmap, where the program and gdi read it. a format without
 * alpha leaves the fourth byte of a pixel zero, as the masks of windows' renderer do.
 */
void gl_surface_to_bitmap(GlContext *ctx)
{
    DIBSECTION d;
    if (!dc_bitmap(ctx->dc, &d) || !d.dsBm.bmBits || (d.dsBm.bmBitsPixel != 32 && d.dsBm.bmBitsPixel != 24))
        return;
    BOOL wide = d.dsBm.bmBitsPixel == 32;
    uint32_t w = (uint32_t)d.dsBm.bmWidth, h = (uint32_t)d.dsBm.bmHeight, stride = (uint32_t)d.dsBm.bmWidthBytes;
    uint8_t *bits = d.dsBm.bmBits;
    GLuint read_fbo = ctx->read_fbo, pixel_pack = ctx->pixel_pack;
    GLint alignment = ctx->pack_alignment, row_length = ctx->pack_row_length, skip_rows = ctx->pack_skip_rows,
          skip_pixels = ctx->pack_skip_pixels;
    ctx->read_fbo = 0;
    ctx->pixel_pack = 0;
    ctx->pack_alignment = 4;
    ctx->pack_row_length = ctx->pack_skip_rows = ctx->pack_skip_pixels = 0;
    gl_device_lock();
    gl_flush_clears(ctx);
    gl_device_unlock();
    gl_read_pixels_into(ctx, 0, 0, (GLsizei)w, (GLsizei)h, wide ? GL_BGRA : GL_BGR, GL_UNSIGNED_BYTE, bits);
    ctx->read_fbo = read_fbo;
    ctx->pixel_pack = pixel_pack;
    ctx->pack_alignment = alignment;
    ctx->pack_row_length = row_length;
    ctx->pack_skip_rows = skip_rows;
    ctx->pack_skip_pixels = skip_pixels;
    if (wide && !ctx->pfd.cAlphaBits)
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++)
                bits[(uint64_t)y * stride + x * 4 + 3] = 0;
    /* the first row of the surface is the lowest, and the first of a top down bitmap the highest. */
    if (d.dsBmih.biHeight < 0)
        for (uint32_t y = 0; y < h / 2; y++) {
            uint8_t *a = bits + (uint64_t)y * stride, *b = bits + (uint64_t)(h - 1 - y) * stride;
            for (uint32_t x = 0; x < stride; x++) {
                uint8_t t = a[x];
                a[x] = b[x];
                b[x] = t;
            }
        }
}

GLAPI BOOL WINAPI wglSwapBuffers(HDC dc)
{
    GlContext *ctx = gl_current();
    GlSurface *s = nullptr;
    if (ctx && ctx->dc == dc)
      s = ctx->surface;
    else {
      int format = dc_pixel_format(dc);
      if (format)
        s = gl_surface_for(dc, format);
    }
    if (!s)
        return FALSE;
    if (s->memory) {
        if (ctx && ctx->surface == s)
            gl_surface_to_bitmap(ctx);
        return TRUE;
    }
    gl_device_lock();
    if (ctx) {
        gl_flush_clears(ctx);
        gl_end_pass(ctx);
    }
    MimeGpuObject *p = gl_emit(MIME_GPU_PRESENT, sizeof(MimeGpuObject));
    p->id = s->id;
    uint64_t fence = gl_fence();
    gl_publish();
    s->frames[s->frame_index++ % 3] = fence;
    uint64_t wait = s->frame_index > MAX_FRAMES_IN_FLIGHT ? s->frames[(s->frame_index - 1 - MAX_FRAMES_IN_FLIGHT) % 3] : 0;
    gl_device_unlock();
    if (wait)
        gl_wait(wait);
    gl_surface_refresh(s, dc);
    return TRUE;
}

GLAPI BOOL WINAPI wglSwapLayerBuffers(HDC dc, UINT planes)
{
    return wglSwapBuffers(dc);
}

GLAPI BOOL WINAPI wglSwapIntervalEXT(int interval)
{
    GlContext *ctx = gl_current();
    if (!ctx || !ctx->surface)
        return FALSE;
    ctx->swap_interval = interval;
    BOOL sync = interval != 0;
    if (ctx->surface->sync != sync) {
        ctx->surface->sync = sync;
        ctx->surface->configured = FALSE;
        gl_surface_refresh(ctx->surface, ctx->dc);
    }
    return TRUE;
}

GLAPI int WINAPI wglGetSwapIntervalEXT(void)
{
    GlContext *ctx = gl_current();
    return ctx ? ctx->swap_interval : 0;
}

/* ---------------------------------------------------------------- extensions */

static constexpr char g_wgl_extensions[] = "WGL_ARB_extensions_string WGL_EXT_extensions_string WGL_ARB_pixel_format "
                                       "WGL_ARB_create_context WGL_ARB_create_context_profile WGL_EXT_swap_control "
                                       "WGL_ARB_make_current_read WGL_ARB_create_context_robustness";

GLAPI const char *WINAPI wglGetExtensionsStringARB(HDC dc)
{
  DWORD dummy = 0;
  if (!dc || !NtGdiGetDCDword(dc, 0, &dummy)) {
    set_last_error(ERROR_DC_NOT_FOUND);
    return nullptr;
  }

  return g_wgl_extensions;
}

GLAPI const char *WINAPI wglGetExtensionsStringEXT(void)
{
  if (!gl_current()) {
    set_last_error(ERROR_INVALID_FUNCTION);
    return nullptr;
  }

  return g_wgl_extensions;
}

GLAPI PROC WINAPI wglGetProcAddress(LPCSTR name)
{
    if (!name)
        return nullptr;
    ULONG lo = 0, hi = GlProcCount;
    while (lo < hi) {
        ULONG mid = (lo + hi) / 2;
        int c = strcmp(name, GlProcs[mid].Name);
        if (!c)
            return (PROC)(ULONG_PTR)GlProcs[mid].Function;
        if (c < 0)
            hi = mid;
        else
            lo = mid + 1;
    }
    return nullptr;
}

GLAPI BOOL WINAPI wglUseFontBitmapsA(HDC dc, DWORD first, DWORD count, DWORD list_base)
{
    GlContext *ctx = gl_current();
    return ctx && gl_dl_font_bitmaps(ctx, dc, first, count, list_base);
}

GLAPI BOOL WINAPI wglUseFontBitmapsW(HDC dc, DWORD first, DWORD count, DWORD list_base)
{
    return wglUseFontBitmapsA(dc, first, count, list_base);
}

GLAPI BOOL WINAPI wglUseFontOutlinesA(HDC dc, DWORD first, DWORD count,
                                       DWORD list_base, FLOAT deviation,
                                       FLOAT extrusion, int format,
                                       LPGLYPHMETRICSFLOAT metrics)
{
  GlContext *ctx = gl_current();
  if (!ctx) {
    set_last_error(ERROR_INVALID_FUNCTION);
    return FALSE;
  }

  if (!gl_dl_font_outlines(ctx, dc, first, count, list_base, deviation,
                           extrusion, format, metrics, TRUE)) {
    set_last_error(dc ? ERROR_INVALID_PARAMETER : ERROR_INVALID_HANDLE);
    return FALSE;
  }

  return TRUE;
}

GLAPI BOOL WINAPI wglUseFontOutlinesW(HDC dc, DWORD first, DWORD count,
                                       DWORD list_base, FLOAT deviation,
                                       FLOAT extrusion, int format,
                                       LPGLYPHMETRICSFLOAT metrics)
{
  GlContext *ctx = gl_current();
  if (!ctx) {
    set_last_error(ERROR_INVALID_FUNCTION);
    return FALSE;
  }

  if (!gl_dl_font_outlines(ctx, dc, first, count, list_base, deviation,
                           extrusion, format, metrics, FALSE)) {
    set_last_error(dc ? ERROR_INVALID_PARAMETER : ERROR_INVALID_HANDLE);
    return FALSE;
  }

  return TRUE;
}

static BOOL validate_layer_plane(HDC dc, int format, int layer)
{
  DWORD dummy = 0;
  if (!dc || !NtGdiGetDCDword(dc, 0, &dummy)) {
    set_last_error(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  if (format < 1 || format > MIME_PIXEL_FORMAT_COUNT) {
    set_last_error(ERROR_INVALID_PIXEL_FORMAT);
    return FALSE;
  }

  PIXELFORMATDESCRIPTOR pfd;
  MimeDescribePixelFormat(format, &pfd);
  int overlays = pfd.bReserved & 0x0F;
  int underlays = (pfd.bReserved >> 4) & 0x0F;
  if (layer == 0 || layer > overlays || layer < -underlays) {
    set_last_error(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  return TRUE;
}

static BOOL validate_dc_layer(HDC dc, int layer)
{
  DWORD fmt = 0;
  if (!dc || !NtGdiGetDCDword(dc, MIME_DCDW_PIXELFORMAT, &fmt)) {
    set_last_error(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  if (fmt < 1 || fmt > (DWORD)MIME_PIXEL_FORMAT_COUNT) {
    set_last_error(ERROR_INVALID_PIXEL_FORMAT);
    return FALSE;
  }

  PIXELFORMATDESCRIPTOR pfd;
  MimeDescribePixelFormat((int)fmt, &pfd);
  int overlays = pfd.bReserved & 0x0F;
  int underlays = (pfd.bReserved >> 4) & 0x0F;
  if (layer == 0 || layer > overlays || layer < -underlays) {
    set_last_error(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  return TRUE;
}

GLAPI BOOL WINAPI wglDescribeLayerPlane(HDC dc, int format, int layer,
                                        UINT size,
                                        LPLAYERPLANEDESCRIPTOR desc)
{
  if (!desc || size < sizeof(LAYERPLANEDESCRIPTOR)) {
    set_last_error(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (!validate_layer_plane(dc, format, layer))
    return FALSE;

  memset(desc, 0, sizeof(LAYERPLANEDESCRIPTOR));
  desc->nSize = sizeof(LAYERPLANEDESCRIPTOR);
  desc->nVersion = 1;
  return TRUE;
}

GLAPI int WINAPI wglSetLayerPaletteEntries(HDC dc, int layer, int start,
                                           int count, const COLORREF *entries)
{
  if (start < 0 || count < 0 || (count > 0 && !entries)) {
    set_last_error(ERROR_INVALID_PARAMETER);
    return 0;
  }

  if (!validate_dc_layer(dc, layer))
    return 0;

  return 0;
}

GLAPI int WINAPI wglGetLayerPaletteEntries(HDC dc, int layer, int start,
                                           int count, COLORREF *entries)
{
  if (start < 0 || count < 0 || (count > 0 && !entries)) {
    set_last_error(ERROR_INVALID_PARAMETER);
    return 0;
  }

  if (!validate_dc_layer(dc, layer))
    return 0;

  return 0;
}

GLAPI BOOL WINAPI wglRealizeLayerPalette(HDC dc, int layer, BOOL realize)
{
  (void)realize;
  if (!validate_dc_layer(dc, layer))
    return FALSE;

  return TRUE;
}
