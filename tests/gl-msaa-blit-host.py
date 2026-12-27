"""Exercise production guest-to-host blit resolve geometry without a VM or GPU.

The extracted blit() code is compiled with Vulkan recording stubs so it fails if
a multisampled resolve ignores the destination rectangle offset or cannot scale
through the temporary source-format image.
"""
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[1]
gpu = (root / 'host/linux/gpu.c').read_text()
images = gpu.index('static bool blit_images(')
start = gpu.index('static bool blit(Channel *c, const MimeGpuBlit *b)')
end = gpu.index('/* ---------------------------------------------------------------- execution */')
blit = gpu[images:gpu.index('\n}', images) + 2] + '\n' + gpu[start:end]

prefix = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include <mime/gpu.h>
static unsigned failures;
static void check(bool pass, const char *name)
{
    printf("%s %s\n", pass ? "PASS" : "FAIL", name);
    failures += !pass;
}
// This fixture exercises the original color resolve path.
static const bool g_wave4_formats = false;
#define can_blit(...) (abort(), false)
#define valid_rectangle(...) (abort(), false)
#define depth_blit(...) (abort(), false)
#define MIME_MIN(a, b) ((a) < (b) ? (a) : (b))
#define MIME_MAX(a, b) ((a) > (b) ? (a) : (b))
enum { TEXTURE_2D = 2, TEXTURE_3D = 3 };
enum { WRITE_TRANSFER = 1u << 2 };
typedef struct ImageState {
    VkImage image;
    VkImageLayout layout;
    VkPipelineStageFlags2 write_stage;
    VkAccessFlags2 write_access;
    VkPipelineStageFlags2 read_stages;
    VkImageAspectFlags aspect;
} ImageState;
typedef struct {
    uint32_t width, height, levels, samples, type;
    uint32_t format, mtl_format, base_level, base_layer;
    VkImageAspectFlags aspect;
    VkImage image;
    ImageState *img;
} Texture;
typedef struct { uint32_t writes; } Channel;
typedef struct { uint32_t count; bool transitioned; } ImageBarrierBatch;
static Texture src_tex, dst_tex, tmp_tex;
static ImageState src_img, dst_img, tmp_img;
static unsigned makes, layouts, barriers, frees, copies, resolves, blits;
static uint32_t made_w, made_h;
static VkImageResolve got_resolve;
static VkImageBlit got_blit;
static VkFilter got_filter;
static const MimeGpuBlit *last_blit;
static void end_rendering(Channel *c) { (void)c; }
static void use_surface(Channel *c, uint32_t id, bool surface) { (void)c; (void)id; (void)surface; }
static void barrier(Channel *c) { (void)c; ++barriers; }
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
    if (list->count) { ++barriers; list->count = 0; }
}
static void transition_image(Channel *c, ImageState *img, VkImageLayout dst,
                             VkPipelineStageFlags2 stage, VkAccessFlags2 access, bool discard)
{
    (void)c; (void)stage; (void)access; (void)discard;
    if (img) { img->layout = dst; img->write_stage = 0; img->write_access = 0; img->read_stages = 0; }
    ++layouts;
}
static VkCommandBuffer cbuf(Channel *c) { (void)c; return VK_NULL_HANDLE; }
static Texture *texture_of(Channel *c, uint32_t id, bool surface, bool depth)
{
    (void)c; (void)surface; (void)depth;
    return id == 1 ? &src_tex : id == 2 ? &dst_tex : nullptr;
}
static bool texture_make(Texture *t, uint32_t type, uint32_t mtl_format, uint32_t w, uint32_t h, uint32_t depth,
                         uint32_t levels, uint32_t samples, bool target)
{
    (void)type; (void)depth; (void)levels; (void)samples; (void)target;
    ++makes; made_w = w; made_h = h;
    memset(t, 0, sizeof(*t));
    memset(&tmp_img, 0, sizeof(tmp_img));
    t->width = w; t->height = h; t->levels = 1; t->samples = 1; t->mtl_format = mtl_format;
    t->aspect = VK_IMAGE_ASPECT_COLOR_BIT; t->image = (VkImage)(uintptr_t)0x99;
    tmp_img.image = t->image; tmp_img.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    tmp_img.aspect = t->aspect; t->img = &tmp_img;
    return true;
}
static void texture_init_layout(Channel *c, Texture *t) { (void)c; (void)t; ++layouts; }
static void texture_free(Channel *c, Texture *t) { (void)c; (void)t; ++frees; }
static void VKAPI_CALL rec_copy(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl,
                                uint32_t n, const VkImageCopy *r)
{ (void)cb; (void)s; (void)sl; (void)d; (void)dl; (void)n; (void)r; ++copies; }
static void VKAPI_CALL rec_resolve(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl,
                                   uint32_t n, const VkImageResolve *r)
{ (void)cb; (void)s; (void)sl; (void)d; (void)dl; (void)n; got_resolve = r[0]; ++resolves; }
static void VKAPI_CALL rec_blit(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl,
                                uint32_t n, const VkImageBlit *r, VkFilter f)
{ (void)cb; (void)s; (void)sl; (void)d; (void)dl; (void)n; got_blit = r[0]; got_filter = f; ++blits; }
static struct { struct {
    PFN_vkCmdCopyImage vkCmdCopyImage;
    PFN_vkCmdResolveImage vkCmdResolveImage;
    PFN_vkCmdBlitImage vkCmdBlitImage;
} fn; } g_vk = {{rec_copy, rec_resolve, rec_blit}};
static void reset(Texture *a, Texture *b, MimeGpuBlit *dest)
{
    memset(&src_tex, 0, sizeof(src_tex)); memset(&dst_tex, 0, sizeof(dst_tex)); memset(&tmp_tex, 0, sizeof(tmp_tex));
    memset(&src_img, 0, sizeof(src_img)); memset(&dst_img, 0, sizeof(dst_img)); memset(&tmp_img, 0, sizeof(tmp_img));
    memset(&got_resolve, 0, sizeof(got_resolve)); memset(&got_blit, 0, sizeof(got_blit));
    makes = layouts = barriers = frees = copies = resolves = blits = 0;
    made_w = made_h = 0; got_filter = VK_FILTER_MAX_ENUM; last_blit = nullptr;
    src_img.image = (VkImage)(uintptr_t)0x11; src_img.layout = VK_IMAGE_LAYOUT_GENERAL;
    src_img.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    dst_img.image = (VkImage)(uintptr_t)0x22; dst_img.layout = VK_IMAGE_LAYOUT_GENERAL;
    dst_img.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    *a = (Texture){.width = 2560, .height = 1440, .levels = 1, .samples = 2, .format = VK_FORMAT_B8G8R8A8_UNORM,
                   .mtl_format = 80, .aspect = VK_IMAGE_ASPECT_COLOR_BIT, .image = (VkImage)(uintptr_t)0x11,
                   .img = &src_img};
    *b = (Texture){.width = 2560, .height = 1600, .levels = 1, .samples = 1, .format = VK_FORMAT_B8G8R8A8_UNORM,
                   .mtl_format = 80, .aspect = VK_IMAGE_ASPECT_COLOR_BIT, .image = (VkImage)(uintptr_t)0x22,
                   .img = &dst_img};
    *dest = (MimeGpuBlit){.src = {.id = 1}, .dst = {.id = 2}, .src_x0 = 0, .src_y0 = 0, .src_x1 = 2560,
                          .src_y1 = 1440, .dst_x0 = 0, .dst_y0 = 0, .dst_x1 = 2560, .dst_y1 = 1600,
                          .mask = MIME_GPU_CLEAR_COLOR, .linear = 0};
}
'''

cases = r'''
int main(void)
{
    Channel c = {0};
    MimeGpuBlit b;
    reset(&src_tex, &dst_tex, &b);
    b.dst_y0 = 80; b.dst_y1 = 1520;
    blit(&c, &b);
    check(resolves == 1 && blits == 0 && copies == 0 &&
          got_resolve.srcOffset.y == 0 && got_resolve.dstOffset.y == 80 && got_resolve.extent.width == 2560 &&
          got_resolve.extent.height == 1440 && (c.writes & WRITE_TRANSFER),
          "multisample resolve honors a non-zero destination rectangle offset");
    reset(&src_tex, &dst_tex, &b);
    b.linear = 1;
    blit(&c, &b);
    check(resolves == 1 && blits == 1 && copies == 0 && makes == 1 && layouts == 2 && frees == 1 &&
          made_w == 2560 && made_h == 1440 && got_resolve.dstOffset.y == 0 && got_resolve.extent.height == 1440 &&
          got_blit.srcOffsets[1].y == 1440 && got_blit.dstOffsets[1].y == 1600 && got_filter == VK_FILTER_LINEAR &&
          barriers >= 1 && (c.writes & WRITE_TRANSFER),
          "multisample resolve stretches through a temporary source-format image with linear filtering");
    reset(&src_tex, &dst_tex, &b);
    b.dst_y0 = 80; b.dst_y1 = 1520; b.linear = 0;
    dst_tex.format = VK_FORMAT_R8G8B8A8_UNORM;
    blit(&c, &b);
    check(resolves == 1 && blits == 1 && makes == 1 && got_blit.dstOffsets[0].y == 80 &&
          got_blit.dstOffsets[1].y == 1520 && got_filter == VK_FILTER_NEAREST,
          "format conversion resolves to a temporary image and keeps destination offset and nearest filter");
    return failures != 0;
}
'''


with tempfile.TemporaryDirectory(prefix='mime-msaa-blit-') as tmp:
    src = Path(tmp) / 'test.c'
    exe = Path(tmp) / 'test'
    src.write_text(prefix + blit + cases)
    subprocess.run(['clang', '-std=gnu23', '-I', str(root / 'include'), '-I', str(root / 'third_party/khronos'),
                    '-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', str(src), '-o', str(exe)],
                   check=True)
    sys.exit(subprocess.run([exe], timeout=8).returncode)
