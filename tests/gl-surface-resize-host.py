"""Exercise production WGL resize ordering and Vulkan render geometry without a VM or GPU."""
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[1]
gpu = (root / 'host/linux/gpu.c').read_text()
area = gpu[gpu.index('/* Texture view dimensions') if '/* Texture view dimensions' in gpu
           else gpu.index('/* begins rendering with the guest') : gpu.index('static VkFormat format_of(')]
wgl = (root / 'guest/opengl32/wgl.c').read_text()
refresh = wgl[wgl.index('void gl_surface_refresh('):wgl.index('/* ---------------------------------------------------------------- contexts */')]
fbo = (root / 'guest/opengl32/fbo.c').read_text()
blit = fbo[fbo.index('GLAPI void APIENTRY glBlitFramebuffer('):fbo.index('static void invalidate_framebuffer(')]

common = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mime/gpu.h>
static unsigned failures;
static void check(bool pass, const char *name)
{
    printf("%s %s\n", pass ? "PASS" : "FAIL", name);
    failures += !pass;
}
'''

host_prefix = r'''
#include <vulkan/vulkan.h>
#define MIME_MIN(a, b) ((a) < (b) ? (a) : (b))
#define MIME_MAX(a, b) ((a) > (b) ? (a) : (b))
#define ATTACHMENTS (MIME_GPU_MAX_COLORS + 2)
enum { LOAD_LOAD = 1, LOAD_CLEAR = 2, DIRTY_ALL = 0x3ff };
enum { WRITE_COLOR = 1u << 0, WRITE_DEPTH = 1u << 1, WRITE_ALL = 1u << 6 };
typedef struct ImageState {
    VkImage image;
    VkImageLayout layout;
    VkPipelineStageFlags2 write_stage;
    VkAccessFlags2 write_access;
    VkPipelineStageFlags2 read_stages;
    VkImageAspectFlags aspect;
    uint32_t width, height, depth, levels, layers;
} ImageState;
typedef struct { uint32_t width, height, levels, base_level; ImageState *img; } Texture;
typedef struct { uint32_t count; bool transitioned; } ImageBarrierBatch;
typedef struct {
    unsigned id;
    MimeGpuPass pass;
    Texture textures[4];
    VkExtent2D render_extent;
    bool pass_live, rendering, wrote, warned_render_extent;
    uint32_t writes;
    VkFormat pass_depth, pass_stencil;
    struct { uint32_t dirty; VkPipeline bound; } st;
} Channel;
static ImageState states[4];
static VkExtent2D actual;
static unsigned starts, ends;
static void VKAPI_CALL record_begin(VkCommandBuffer cb, const VkRenderingInfo *info)
{
    (void)cb;
    actual = info->renderArea.extent;
    ++starts;
}
static void VKAPI_CALL record_end(VkCommandBuffer cb) { (void)cb; ++ends; }
static struct { struct {
    PFN_vkCmdBeginRendering vkCmdBeginRendering;
    PFN_vkCmdEndRendering vkCmdEndRendering;
} fn; } g_vk = {{record_begin, record_end}};
static VkCommandBuffer cbuf(Channel *c) { (void)c; return VK_NULL_HANDLE; }
static void mime_warn(const char *fmt, ...) { (void)fmt; }
static void use_surface(Channel *c, uint32_t id, bool is_surface) { (void)c; (void)id; (void)is_surface; }
static void barrier(Channel *c) { (void)c; }
static void pass_barrier(Channel *c) { (void)c; }
static void scopes_resume(Channel *c) { (void)c; }
static void scopes_suspend(Channel *c) { (void)c; }
static void push_image_barrier(Channel *c, ImageBarrierBatch *list, ImageState *img,
                               VkImageLayout dst, VkPipelineStageFlags2 stage,
                               VkAccessFlags2 access, bool discard)
{
    (void)c; (void)stage; (void)access; (void)discard;
    if (!img) return;
    img->layout = dst;
    list->count++;
}
static void flush_image_barriers(Channel *c, ImageBarrierBatch *list)
{
    (void)c;
    list->count = 0;
}
static Texture *texture_of(Channel *c, uint32_t id, bool surface, bool depth)
{
    (void)surface;
    if (id < 4 && c->textures[id].levels) {
        ImageState *s = &states[id];
        memset(s, 0, sizeof(*s));
        s->width = c->textures[id].width;
        s->height = c->textures[id].height;
        s->levels = c->textures[id].levels;
        s->layers = 1;
        s->depth = 1;
        s->image = (VkImage)(uintptr_t)(id + 1);
        s->layout = VK_IMAGE_LAYOUT_GENERAL;
        s->aspect = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        c->textures[id].img = s;
        return &c->textures[id];
    }
    return nullptr;
}
static VkImageView attachment_view(const Texture *t, uint32_t level, uint32_t slice)
{
    (void)level; (void)slice;
    return (VkImageView)(uintptr_t)t;
}
static MimeGpuAttachment *pass_att(Channel *c, int i)
{
    return i < MIME_GPU_MAX_COLORS ? &c->pass.color[i] : i == MIME_GPU_MAX_COLORS ? &c->pass.depth : &c->pass.stencil;
}
static VkAttachmentLoadOp load_op(uint8_t load)
{
    return load == LOAD_CLEAR ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
}
'''
host_cases = r'''
static bool size_is(unsigned w, unsigned h) { return actual.width == w && actual.height == h; }
int main(void)
{
    Channel c = {.pass_live = true, .pass = {.width = 1280, .height = 720,
                 .color = {{.id = 1, .surface = 1, .load = LOAD_CLEAR}}}};
    c.textures[1] = (Texture){640, 360, 1, 0};
    end_rendering(&c);
    check(starts == 1 && ends == 1 && size_is(640, 360),
          "a deferred clear on replaced storage stays within its new height");
    c.textures[1] = (Texture){1280, 720, 1, 0};
    check(begin_rendering(&c) && size_is(1280, 720), "reopening on larger storage keeps the original requested area");
    end_rendering(&c);
    c.pass.color[0].surface = 0;
    c.pass.color[0].level = 1;
    c.textures[1] = (Texture){1280, 720, 3, 2};
    check(begin_rendering(&c) && size_is(640, 360), "render area uses the selected mip relative to a texture view");
    end_rendering(&c);
    c.pass.color[0].level = 0;
    c.pass.color[0].resolve = 2;
    c.textures[2] = (Texture){1000, 500, 1, 0};
    c.pass_depth = VK_FORMAT_D32_SFLOAT;
    c.pass.depth.id = 3;
    c.textures[3] = (Texture){800, 600, 1, 0};
    check(begin_rendering(&c) && size_is(800, 500), "render area fits both resolve storage and depth attachment");
    end_rendering(&c);
    c.pass.color[0].id = c.pass.depth.id = 0;
    check(begin_rendering(&c) && size_is(1280, 720), "an attachmentless pass preserves the requested area");
#ifdef CHECK_SCISSOR
    VkExtent2D extent = {640, 360};
    MimeGpuRect scissor = {.x = -8, .y = 350, .width = 88, .height = 140};
    VkRect2D clipped = bounded_scissor(extent, &scissor);
    check(clipped.offset.x == 0 && clipped.offset.y == 350 && clipped.extent.width == 80 &&
          clipped.extent.height == 10, "draw and clear scissors use the bounded render extent");
    scissor.y = 360;
    clipped = bounded_scissor(extent, &scissor);
    check(!clipped.extent.width && !clipped.extent.height, "a scissor wholly outside the attachment is empty");
#endif
    return failures != 0;
}
'''

wgl_prefix = r'''
typedef bool BOOL;
typedef uint32_t ULONG;
typedef uintptr_t ULONG_PTR;
typedef void *HDC;
typedef int32_t GLint;
typedef uint32_t GLbitfield, GLenum;
#define TRUE true
#define FALSE false
// The default color path emits the surface transfer directly.
#define gl_wave4_formats() false
#define blit_planes(...) abort()
#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_DEPTH_BUFFER_BIT 0x0100
#define GL_STENCIL_BUFFER_BIT 0x0400
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_INVALID_COLOR (1u << 0)
#define GL_INVALID_DEPTH (1u << 1)
#define GL_INVALID_STENCIL (1u << 2)
#define GL_LINEAR 0x2601
#define GL_NEAREST 0x2600
#define GLAPI
#define APIENTRY
#define GL_CONTEXT_OR_RETURN() GlContext *ctx = &context

#define MIME_GPU_SURFACE_FULLSCREEN 0x1
typedef struct {
    uintptr_t Window;
    ULONG HostWindow, Width, Height, Stamp, Order;
    int32_t X, Y;
    struct { int32_t left, top, right, bottom; } Visible;
    ULONG Flags;
} MIME_GPU_SURFACE;
typedef struct {
    uintptr_t hwnd;
    bool configured, memory, sync;
    unsigned id, depth_format, stencil_format;
    uint8_t invalidated;
    MIME_GPU_SURFACE info;
} GlSurface;
typedef struct {
    GlSurface *surface;
    HDC dc;
    bool pending_clear, pass_open;
    unsigned read_fbo, draw_fbo;
    struct { bool skip; } st;
} GlContext;
typedef struct { MimeGpuAttachment color[MIME_GPU_MAX_COLORS], depth; } GlTarget;
static GlContext context;
static GlSurface surface;
static struct { GlContext *owner; } GlDev = {&context};
static MIME_GPU_SURFACE measured;
static MimeGpuSurfaceConfig config;
static MimeGpuBlit transfer;
static BOOL mewgenics;
static BOOL current_image_is_mewgenics(void) { return mewgenics; }
static uint32_t cleared_height, resolved_height;
static uint32_t events[16], count, locks, queries;
static bool surface_info(HDC dc, MIME_GPU_SURFACE *info)
{
    (void)dc;
    ++queries;
    *info = measured;
    return true;
}
static void gl_device_lock(void) { ++locks; }
static void gl_device_unlock(void) { if (!locks) abort(); --locks; }
static void gl_flush_clears(GlContext *ctx)
{
    if (ctx->pending_clear) {
        events[count++] = MIME_GPU_CLEAR;
        cleared_height = ctx->surface->info.Height;
        ctx->pending_clear = false;
        ctx->pass_open = true;
    }
}
static void gl_end_pass(GlContext *ctx)
{
    if (ctx->pass_open) {
        events[count++] = MIME_GPU_PASS_END;
        ctx->pass_open = false;
    }
}
static void gl_take_channel(GlContext *ctx) { GlDev.owner = ctx; }
typedef struct { int dummy; } GlAttachment;
typedef struct GlFramebuffer {
    GLenum draw_buffers[MIME_GPU_MAX_COLORS];
    GlAttachment color[MIME_GPU_MAX_COLORS], depth, stencil;
} GlFramebuffer;
static GlFramebuffer *gl_framebuffer(GlContext *ctx, unsigned name) { (void)ctx; (void)name; return nullptr; }
static BOOL consume_invalid(GlContext *ctx, const GlAttachment *a, uint8_t bit)
{ (void)ctx; (void)a; (void)bit; return FALSE; }
static void *gl_emit(uint32_t op, uint32_t size)
{
    if (!locks || count >= 16) abort();
    events[count++] = op;
    if (op == MIME_GPU_SURFACE_CONFIG && size == sizeof(config)) return &config;
    if (op == MIME_GPU_BLIT && size == sizeof(transfer)) return &transfer;
    abort();
}
static void gl_resolve_target(GlContext *ctx, BOOL draw, GlTarget *t, const void **owner, uint32_t *serial)
{
    unsigned fbo = draw ? ctx->draw_fbo : ctx->read_fbo;
    *t = (GlTarget){.color = {{.id = fbo ? fbo : ctx->surface->id, .surface = !fbo}}};
    *owner = nullptr;
    *serial = 0;
    if (draw) resolved_height = ctx->surface->info.Height;
}
static BOOL gl_read_source(GlContext *ctx, MimeGpuAttachment *a, uint32_t *fmt, uint32_t *w, uint32_t *h)
{
    *a = (MimeGpuAttachment){.id = ctx->read_fbo};
    *fmt = 80;
    *w = 1280;
    *h = 720;
    return true;
}
'''
wgl_cases = r'''
static void reset(void)
{
    surface = (GlSurface){.hwnd = 7, .id = 3, .configured = true,
                         .info = {.Window = 7, .HostWindow = 5, .Width = 1280, .Height = 720,
                                  .Visible = {0, 0, 1280, 720}}};
    measured = surface.info;
    context = (GlContext){.surface = &surface, .dc = &surface, .read_fbo = 4};
    count = queries = cleared_height = resolved_height = 0;
    mewgenics = false;
}
int main(void)
{
    reset();
    context.pending_clear = true;
    measured.Width = 640;
    measured.Height = 360;
    gl_surface_refresh(&surface, &surface);
    check(count == 3 && events[0] == MIME_GPU_CLEAR && events[1] == MIME_GPU_PASS_END &&
          events[2] == MIME_GPU_SURFACE_CONFIG && cleared_height == 720 && config.height == 360 && !locks,
          "resize drains the pending clear before replacing its storage");
    reset();
    context.pending_clear = true;
    measured.X = 8;
    gl_surface_refresh(&surface, &surface);
    check(count == 1 && events[0] == MIME_GPU_SURFACE_CONFIG && context.pending_clear && config.x == 8 && !locks,
          "placement-only changes do not end a render pass");
    reset();
    measured.Width = 2560;
    measured.Height = 1600;
    glBlitFramebuffer(0, 0, 1280, 720, 0, 0, 2560, 1600, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    check(count == 2 && events[0] == MIME_GPU_SURFACE_CONFIG && events[1] == MIME_GPU_BLIT &&
          config.height == 1600 && resolved_height == 1600 && transfer.dst.id == 3 && !locks,
          "first blit after growth resolves framebuffer zero against the new surface");
    reset();
    context.draw_fbo = 9;
    measured.Height = 1600;
    glBlitFramebuffer(0, 0, 1280, 720, 0, 0, 1280, 720, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    check(count == 1 && !queries && events[0] == MIME_GPU_BLIT && transfer.dst.id == 9 && !locks,
          "an offscreen-only blit does not query or resize the window");
    reset();
    surface.info = (MIME_GPU_SURFACE){.Window = 7, .HostWindow = 5, .Width = 2560, .Height = 1600,
                                      .Flags = MIME_GPU_SURFACE_FULLSCREEN};
    measured = surface.info;
    mewgenics = true;
    glBlitFramebuffer(0, 0, 2560, 1440, 0, 80, 2560, 1520, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    check(count == 1 && events[0] == MIME_GPU_BLIT && transfer.dst_x0 == 0 && transfer.dst_y0 == 0 &&
          transfer.dst_x1 == 2560 && transfer.dst_y1 == 1600 && transfer.linear && !locks,
          "fullscreen Mewgenics centered 16:9 blit stretches over the 16:10 surface with filtering");
    reset();
    surface.info = (MIME_GPU_SURFACE){.Window = 7, .HostWindow = 5, .Width = 2560, .Height = 1600};
    measured = surface.info;
    mewgenics = true;
    glBlitFramebuffer(0, 0, 2560, 1440, 0, 80, 2560, 1520, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    check(count == 1 && events[0] == MIME_GPU_BLIT && transfer.dst_y0 == 80 && transfer.dst_y1 == 1520 &&
          !transfer.linear && !locks,
          "a non-fullscreen Mewgenics window keeps its centered destination rectangle");
    reset();
    surface.info = (MIME_GPU_SURFACE){.Window = 7, .HostWindow = 5, .Width = 2560, .Height = 1600,
                                      .Flags = MIME_GPU_SURFACE_FULLSCREEN};
    measured = surface.info;
    mewgenics = false;
    glBlitFramebuffer(0, 0, 2560, 1440, 0, 80, 2560, 1520, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    check(count == 1 && events[0] == MIME_GPU_BLIT && transfer.dst_y0 == 80 && transfer.dst_y1 == 1520 &&
          !transfer.linear && !locks,
          "another fullscreen program keeps its centered destination rectangle");
    return failures != 0;
}
'''

with tempfile.TemporaryDirectory(prefix='mime-gl-resize-') as tmp:
    results = []
    for name, body in [('host', host_prefix + area + host_cases),
                       ('guest', wgl_prefix + refresh + blit + wgl_cases)]:
        src = Path(tmp) / (name + '.c')
        exe = src.with_suffix('')
        feature = '#define CHECK_SCISSOR\n' if name == 'host' and 'static VkRect2D bounded_scissor(' in area else ''
        src.write_text(feature + common + body)
        subprocess.run(['clang', '-std=gnu23', '-I', str(root / 'include'), '-I', str(root / 'third_party/khronos'),
                        '-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                        str(src), '-o', str(exe)], check=True)
        results.append(subprocess.run([exe], timeout=8).returncode)
    sys.exit(any(results))
