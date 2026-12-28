/*
 * textures. a texture lives on the host in Metal's private storage once it has an image; uploads go through the stream
 * and a gpu copy. a texture gets more mip levels, when the application defines or asks for them, by copying into a new
 * host texture. sampling parameters become Metal sampler states shared by content.
 */
#include "opengl32.h"

void gl_unpack_row_la(uint8_t *dst, GLenum format, GLenum type, const uint8_t *src, uint32_t width);

/* unit slots by target. */
enum { SLOT_2D, SLOT_CUBE, SLOT_3D, SLOT_2D_ARRAY, SLOT_RECT, SLOT_1D, SLOT_2D_MS, SLOT_1D_ARRAY, SLOT_CUBE_ARRAY, SLOT_BUFFER, SLOT_COUNT };

enum {
    MTL_TEX_1D = 0,
    MTL_TEX_1D_ARRAY = 1,
    MTL_TEX_2D = 2,
    MTL_TEX_2D_ARRAY = 3,
    MTL_TEX_2D_MS = 4,
    MTL_TEX_CUBE = 5,
    MTL_TEX_CUBE_ARRAY = 6,
    MTL_TEX_3D = 7,
};

static int slot_of(GLenum target)
{
    switch (target) {
    case GL_TEXTURE_2D:
        return SLOT_2D;
    case GL_TEXTURE_CUBE_MAP:
        return SLOT_CUBE;
    case GL_TEXTURE_3D:
        return SLOT_3D;
    case GL_TEXTURE_2D_ARRAY:
        return SLOT_2D_ARRAY;
    case GL_TEXTURE_RECTANGLE:
        return SLOT_RECT;
    case GL_TEXTURE_1D:
        return SLOT_1D;
    case GL_TEXTURE_2D_MULTISAMPLE:
        return SLOT_2D_MS;
    case GL_TEXTURE_1D_ARRAY:
        return SLOT_1D_ARRAY;
    case GL_TEXTURE_CUBE_MAP_ARRAY:
        return gl_host_has(MIME_GPU_FEATURE_CUBE_ARRAY) ? SLOT_CUBE_ARRAY : -1;
    case GL_TEXTURE_BUFFER:
        return gl_host_has(MIME_GPU_FEATURE_TEXEL_BUFFER) ? SLOT_BUFFER : -1;
    default:
        return -1;
    }
}

static int proxy_slot(GLenum target)
{
    switch (target) {
    case GL_PROXY_TEXTURE_1D:
        return 0;
    case GL_PROXY_TEXTURE_2D:
        return 1;
    case GL_PROXY_TEXTURE_3D:
        return 2;
    case GL_PROXY_TEXTURE_CUBE_MAP:
        return 3;
    case GL_PROXY_TEXTURE_1D_ARRAY:
        return 4;
    case GL_PROXY_TEXTURE_2D_ARRAY:
        return 5;
    case GL_PROXY_TEXTURE_RECTANGLE:
        return 6;
    case GL_PROXY_TEXTURE_CUBE_MAP_ARRAY:
        return gl_host_has(MIME_GPU_FEATURE_CUBE_ARRAY) ? 7 : -1;
    case GL_PROXY_TEXTURE_2D_MULTISAMPLE:
        return 8;
    default:
        return -1;
    }
}

BOOL gl_is_proxy_target(GLenum target)
{
    return proxy_slot(target) >= 0;
}

static uint32_t mtl_type_of(GLenum target)
{
    switch (target) {
    case GL_TEXTURE_CUBE_MAP:
        return MTL_TEX_CUBE;
    case GL_TEXTURE_CUBE_MAP_ARRAY:
        return MTL_TEX_CUBE_ARRAY;
    case GL_TEXTURE_3D:
        return MTL_TEX_3D;
    case GL_TEXTURE_2D_ARRAY:
        return MTL_TEX_2D_ARRAY;
    case GL_TEXTURE_1D:
        return MTL_TEX_1D;
    case GL_TEXTURE_1D_ARRAY:
        return MTL_TEX_1D_ARRAY;
    case GL_TEXTURE_2D_MULTISAMPLE:
        return MTL_TEX_2D_MS;
    default:
        return MTL_TEX_2D;
    }
}

/* the unit slot a sampler type reads. */
static int slot_of_sampler(GLenum type)
{
    switch (type) {
    case GL_SAMPLER_CUBE:
    case GL_SAMPLER_CUBE_SHADOW:
    case GL_INT_SAMPLER_CUBE:
    case GL_UNSIGNED_INT_SAMPLER_CUBE:
        return SLOT_CUBE;
    case GL_SAMPLER_CUBE_MAP_ARRAY:
    case GL_SAMPLER_CUBE_MAP_ARRAY_SHADOW:
    case GL_INT_SAMPLER_CUBE_MAP_ARRAY:
    case GL_UNSIGNED_INT_SAMPLER_CUBE_MAP_ARRAY:
        return SLOT_CUBE_ARRAY;
    case GL_SAMPLER_3D:
    case GL_INT_SAMPLER_3D:
    case GL_UNSIGNED_INT_SAMPLER_3D:
        return SLOT_3D;
    case GL_SAMPLER_2D_ARRAY:
    case GL_SAMPLER_2D_ARRAY_SHADOW:
    case GL_INT_SAMPLER_2D_ARRAY:
    case GL_UNSIGNED_INT_SAMPLER_2D_ARRAY:
        return SLOT_2D_ARRAY;
    case GL_SAMPLER_2D_RECT:
    case GL_SAMPLER_2D_RECT_SHADOW:
        return SLOT_RECT;
    case GL_SAMPLER_1D:
    case GL_SAMPLER_1D_SHADOW:
        return SLOT_1D;
    case GL_SAMPLER_2D_MULTISAMPLE:
        return SLOT_2D_MS;
    case GL_SAMPLER_1D_ARRAY:
        return SLOT_1D_ARRAY;
    case GL_SAMPLER_BUFFER:
    case GL_INT_SAMPLER_BUFFER:
    case GL_UNSIGNED_INT_SAMPLER_BUFFER:
        return SLOT_BUFFER;
    default:
        return SLOT_2D;
    }
}

GlTexture *gl_texture(GlContext *ctx, GLuint name)
{
    void *t = gl_name_get(&ctx->shared->textures, name);
    return t == GL_RESERVED ? nullptr : t;
}

GlTexture *gl_unit_texture(GlContext *ctx, GLuint unit, GLenum sampler_type)
{
    if (unit >= 32)
        return nullptr;
    return gl_texture(ctx, ctx->units[unit][slot_of_sampler(sampler_type)]);
}

static GlTexture *bound(GlContext *ctx, GLenum target)
{
    if (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z)
        target = GL_TEXTURE_CUBE_MAP;
    int s = slot_of(target);
    return s < 0 ? nullptr : gl_texture(ctx, ctx->units[ctx->active_texture][s]);
}

/* the name bound to the target on the active unit, for the calls that bind a texture and put the old one back. */
GLuint *gl_texture_slot(GlContext *ctx, GLenum target)
{
    int s = slot_of(target);
    return s < 0 ? nullptr : &ctx->units[ctx->active_texture][s];
}

/* ---------------------------------------------------------------- formats */

/* Maximum size of a batch of layers or a strip of a large image. */
#define LAYERS_BYTES (64u << 20)

#define SWIZZLE(r, g, b, a) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16 | (uint32_t)(a) << 24)
enum { SW_ZERO, SW_ONE, SW_R, SW_G, SW_B, SW_A };

static int swizzle_component(GLenum value)
{
    switch (value) {
    case GL_ZERO: return SW_ZERO;
    case GL_ONE: return SW_ONE;
    case GL_RED: return SW_R;
    case GL_GREEN: return SW_G;
    case GL_BLUE: return SW_B;
    case GL_ALPHA: return SW_A;
    default: return -1;
    }
}

static uint32_t sampling_swizzle(const GlTexture *t)
{
    uint32_t base = t->swizzle ? t->swizzle : SWIZZLE(SW_R, SW_G, SW_B, SW_A);
    uint32_t result = 0;
    for (unsigned i = 0; i < 4; i++) {
        unsigned component = (unsigned)swizzle_component(t->component_swizzle[i]);
        if (component >= SW_R)
            component = (base >> ((component - SW_R) * 8)) & 255;
        result |= component << (i * 8);
    }
    return result;
}

uint32_t gl_texture_sampling_swizzle(const GlTexture *t)
{
    return sampling_swizzle(t);
}

uint32_t gl_mtl_type_of(GLenum target)
{
    return mtl_type_of(target);
}

uint32_t gl_mtl_format(GLenum internal, GLenum format, GLenum type, uint32_t *swizzle, BOOL *compressed)
{
    *swizzle = 0;
    *compressed = FALSE;
    BOOL f32 = type == GL_FLOAT, f16 = type == GL_HALF_FLOAT;
    switch (internal) {
    case 4:
    case GL_RGBA:
    case GL_BGRA:
    case GL_RGB:
    case 3:
        if (f32)
            return 125;
        if (f16)
            return 115;
        return (format == GL_BGRA && internal != GL_RGB && internal != 3) ? 80 : 70;
    case GL_RGBA8:
    case GL_RGB8:
    case GL_RGBA4:
    case GL_RGB5_A1:
    case GL_RGB565:
    case GL_RGB5:
    case GL_RGB4:
    case GL_RGBA2:
    case GL_R3_G3_B2:
        return format == GL_BGRA ? 80 : 70;
    case GL_BGRA8_EXT:
        return 80;
    case GL_SRGB8_ALPHA8:
    case GL_SRGB8:
    case GL_SRGB:
    case GL_SRGB_ALPHA:
        return 71;
    case GL_RGBA16F:
    case GL_RGB16F:
        return 115;
    case GL_RGBA32F:
    case GL_RGB32F:
        return 125;
    case GL_RGBA16:
    case GL_RGB16:
        return 110;
    case GL_RGB10_A2:
    case GL_RGB10:
        return 90;
    case GL_R11F_G11F_B10F:
        return 115;
    case GL_RED:
    case GL_R8:
        return f32 ? 55 : f16 ? 25 : 10;
    case GL_R16F:
        return 25;
    case GL_R32F:
        return 55;
    case GL_R16:
        return 20;
    case GL_RG:
    case GL_RG8:
        return f32 ? 105 : f16 ? 65 : 30;
    case GL_RG16F:
        return 65;
    case GL_RG32F:
        return 105;
    case GL_RG16:
        return 60;
    case 1:
    case GL_LUMINANCE:
    case GL_LUMINANCE8:
        *swizzle = SWIZZLE(SW_R, SW_R, SW_R, SW_ONE);
        return 10;
    case GL_ALPHA:
    case GL_ALPHA8:
        *swizzle = SWIZZLE(SW_ZERO, SW_ZERO, SW_ZERO, SW_R);
        return 10;
    case 2:
    case GL_LUMINANCE_ALPHA:
    case GL_LUMINANCE8_ALPHA8:
        *swizzle = SWIZZLE(SW_R, SW_R, SW_R, SW_G);
        return 30;
    case GL_INTENSITY:
    case GL_INTENSITY8:
        *swizzle = SWIZZLE(SW_R, SW_R, SW_R, SW_R);
        return 10;
    case GL_R32UI:
        return 53;
    case GL_RGBA8UI:
        return 73;
    case GL_DEPTH_COMPONENT16:
        return gl_wave4_formats() ? MTL_D16 : MTL_D32F;
    case GL_DEPTH_COMPONENT:
    case GL_DEPTH_COMPONENT24:
        return gl_host_has(MIME_GPU_FEATURE_DEPTH24) ? MTL_D24 : MTL_D32F;
    case GL_DEPTH_COMPONENT32:
    case GL_DEPTH_COMPONENT32F:
        return MTL_D32F;
    case GL_DEPTH_STENCIL:
    case GL_DEPTH24_STENCIL8:
        return gl_host_has(MIME_GPU_FEATURE_DEPTH24) ? MTL_D24_S8 : MTL_D32F_S8;
    case GL_DEPTH32F_STENCIL8:
        return MTL_D32F_S8;
    case GL_STENCIL_INDEX8:
        return MTL_S8;
    case GL_COMPRESSED_RGB_S3TC_DXT1_EXT:
    case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT:
        *compressed = TRUE;
        return 130;
    case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT:
        *compressed = TRUE;
        return 132;
    case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT:
        *compressed = TRUE;
        return 134;
    case GL_COMPRESSED_RGB:
    case GL_COMPRESSED_RGBA:
        return 70;
    default:
        return 0;
    }
}

static uint32_t block_bytes(uint32_t mtl)
{
    return mtl == 130 ? 8 : 16;
}

GlTextureExtent gl_texture_extent(const GlTexture *t, GLint level)
{
  if ((uint32_t)level >= 16)
    return (GlTextureExtent){0};

  uint32_t w = t->width >> level;
  uint32_t h = t->height >> level;
  uint32_t d = t->depth;
  if (t->target == GL_TEXTURE_1D_ARRAY)
    h = t->height;
  if (t->target == GL_TEXTURE_CUBE_MAP)
    d = 6;
  if (t->target == GL_TEXTURE_3D)
    d >>= level;
  return (GlTextureExtent){w ? w : 1, h ? h : 1, d ? d : 1};
}

static uint32_t full_levels(const GlTexture *t)
{
  uint32_t m = t->width;
  if (t->target != GL_TEXTURE_1D_ARRAY && t->height > m)
    m = t->height;
  if (t->target == GL_TEXTURE_3D && t->depth > m)
    m = t->depth;
  uint32_t n = 1;
  while (m > 1 && n < 16) {
    m >>= 1;
    n++;
  }
  return n;
}

/* ---------------------------------------------------------------- objects */

GLAPI void APIENTRY glGenTextures(GLsizei n, GLuint *textures)
{
    GL_CONTEXT_OR_RETURN();
    for (GLsizei i = 0; i < n; i++)
        textures[i] = gl_name_new(&ctx->shared->textures);
}

static GlTexture *make(GlContext *ctx, GLuint name, GLenum target)
{
    GlTexture *t = gl_texture(ctx, name);
    if (t)
        return t;
    t = gl_alloc(sizeof(GlTexture));
    if (!t)
        return nullptr;
    t->name = name;
    t->target = target;
    t->sampler.min_filter = target == GL_TEXTURE_RECTANGLE ? GL_LINEAR : GL_NEAREST_MIPMAP_LINEAR;
    t->sampler.mag_filter = GL_LINEAR;
    t->sampler.wrap_s = t->sampler.wrap_t = t->sampler.wrap_r =
        target == GL_TEXTURE_RECTANGLE ? GL_CLAMP_TO_EDGE : GL_REPEAT;
    t->sampler.min_lod = -1000;
    t->sampler.max_lod = 1000;
    t->sampler.compare_func = GL_LEQUAL;
    t->sampler.max_anisotropy = 1;
    t->max_level = 1000;
    t->component_swizzle[0] = GL_RED;
    t->component_swizzle[1] = GL_GREEN;
    t->component_swizzle[2] = GL_BLUE;
    t->component_swizzle[3] = GL_ALPHA;
    gl_name_set(&ctx->shared->textures, name, t);
    return t;
}

/* a texture object of the target for a name that has none, as glCreateTextures makes it. */
GlTexture *gl_texture_create(GlContext *ctx, GLuint name, GLenum target)
{
    return slot_of(target) < 0 ? nullptr : make(ctx, name, target);
}

GLAPI void APIENTRY glBindTexture(GLenum target, GLuint name)
{
    GL_CONTEXT_OR_RETURN();
    int s = slot_of(target);
    if (s < 0) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (name) {
        GlTexture *t = make(ctx, name, target);
        if (!t) {
            gl_error(ctx, GL_OUT_OF_MEMORY);
            return;
        }
        if (t->target != target) {
            gl_error(ctx, GL_INVALID_OPERATION);
            return;
        }
    }
    if (ctx->units[ctx->active_texture][s] != name) {
        ctx->units[ctx->active_texture][s] = name;
        ctx->dirty |= DIRTY_TEXTURES;
    }
}

GLAPI void APIENTRY glActiveTexture(GLenum texture)
{
    GL_CONTEXT_OR_RETURN();
    if (texture < GL_TEXTURE0 || texture >= GL_TEXTURE0 + 32) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    ctx->active_texture = texture - GL_TEXTURE0;
}

GLAPI GLboolean APIENTRY glIsTexture(GLuint name)
{
    GL_CONTEXT_OR_RETURN(GL_FALSE);
    return gl_texture(ctx, name) ? GL_TRUE : GL_FALSE;
}

static void destroy_host(GlTexture *t)
{
    if (!t->id)
        return;
    gl_device_lock();
    MimeGpuObject *o = gl_emit(MIME_GPU_TEXTURE_DESTROY, sizeof(MimeGpuObject));
    o->id = t->id;
    gl_device_unlock();
    gl_free_id(ID_TEXTURE, t->id);
    t->id = 0;
}

GLAPI void APIENTRY glDeleteTextures(GLsizei n, const GLuint *textures)
{
    GL_CONTEXT_OR_RETURN();
    for (GLsizei i = 0; i < n; i++) {
        GLuint name = textures[i];
        void *o = gl_name_get(&ctx->shared->textures, name);
        if (!o)
            continue;
        if (o != GL_RESERVED) {
            destroy_host(o);
            gl_free(o);
        }
        gl_name_set(&ctx->shared->textures, name, nullptr);
        for (int u = 0; u < 32; u++)
            for (int s = 0; s < SLOT_COUNT; s++)
                if (ctx->units[u][s] == name)
                    ctx->units[u][s] = 0;
    }
    ctx->dirty |= DIRTY_TEXTURES;
}

static void copy_level(const GlTexture *t, uint32_t dst, uint32_t level)
{
  GlTextureExtent size = gl_texture_extent(t, level);
  BOOL volume = t->target == GL_TEXTURE_3D;
  if (t->target == GL_TEXTURE_1D_ARRAY) {
    size.depth = size.height;
    size.height = 1;
  }

  if (gl_host_has(MIME_GPU_FEATURE_COMPUTE)) {
    MimeGpuCopyImage *c = gl_emit(MIME_GPU_COPY_IMAGE, sizeof(*c));
    c->src = t->id;
    c->dst = dst;
    c->src_level = c->dst_level = level;
    c->src_3d = c->dst_3d = volume;
    c->width = size.width;
    c->height = size.height;
    c->depth = size.depth;
    return;
  }

  uint32_t slices = volume ? 1 : size.depth;
  for (uint32_t s = 0; s < slices; s++) {
    MimeGpuBlit *b = gl_emit(MIME_GPU_BLIT, sizeof(*b));
    b->src.id = t->id;
    b->dst.id = dst;
    b->src.level = b->dst.level = level;
    b->src.slice = b->dst.slice = s;
    b->src_x1 = b->dst_x1 = (int32_t)size.width;
    b->src_y1 = b->dst_y1 = (int32_t)size.height;
    b->mask = MIME_GPU_CLEAR_COLOR;
  }
}

static void create_host(GlTexture *t, uint32_t levels)
{
    BOOL old = t->id != 0;
    uint32_t id = gl_new_id(ID_TEXTURE);
    gl_device_lock();
    MimeGpuTextureCreate *c = gl_emit(MIME_GPU_TEXTURE_CREATE, sizeof(MimeGpuTextureCreate));
    c->id = id;
    c->type = t->mtl_type;
    c->format = t->mtl_format;
    c->width = t->width;
    BOOL array1d = t->target == GL_TEXTURE_1D_ARRAY;
    c->height = array1d ? 1 : t->height;
    c->depth = array1d ? t->height : t->depth;
    c->levels = levels;
    c->samples = t->samples ? t->samples : 1;
    c->usage = MIME_GPU_USAGE_SAMPLED | (t->compressed ? 0 : MIME_GPU_USAGE_TARGET);
    c->swizzle = sampling_swizzle(t);
    if (old) {
      for (uint32_t l = 0; l < t->levels && l < levels; l++) {
        if (t->defined_levels & (1u << l))
          copy_level(t, id, l);
      }
    }
    gl_device_unlock();
    destroy_host(t);
    t->id = id;
    t->levels = levels;
    t->invalidated = 0;
}

/* Copy validation and definition must agree on whether the old ID survives. */
static BOOL replaces_backing(const GlTexture *t, GLint level, GLenum internal, uint32_t mtl,
                             uint32_t w, uint32_t h, uint32_t d)
{
    if (level)
        return !t->id || (uint32_t)level >= t->levels;
    return !t->id || t->mtl_format != mtl || t->internal_format != internal ||
           t->width != w || t->height != h || t->depth != d;
}

/* makes the host texture fit an image of level; returns FALSE on a bad size. */
static BOOL define(GlContext *ctx, GlTexture *t, GLint level, GLenum internal, GLenum format, GLenum type, uint32_t w,
                   uint32_t h, uint32_t d)
{
    if (level < 0 || level > 15)
        return FALSE;
    uint32_t swizzle;
    BOOL compressed;
    uint32_t mtl = gl_mtl_format(internal, format, type, &swizzle, &compressed);
    if (format && gl_pixel_transfer_error(mtl, format, type)) {
        gl_error(ctx, gl_pixel_transfer_error(mtl, format, type));
        return FALSE;
    }
    if (!mtl) {
        gl_log("unsupported internal format %#x", internal);
        mtl = 70;
    }
    uint32_t bw = level ? w << level : w, bh = level ? h << level : h, bd = level && t->target == GL_TEXTURE_3D ? d << level : d;
    if (t->target == GL_TEXTURE_1D_ARRAY)
        bh = h;
    if (t->target == GL_TEXTURE_1D)
        bh = 1;
    BOOL replace = replaces_backing(t, level, internal, mtl, w, h, d);
    if (replace && !level) {
        t->mtl_format = mtl;
        t->mtl_type = mtl_type_of(t->target);
        t->internal_format = internal;
        t->swizzle = swizzle;
        t->compressed = compressed;
        t->width = w ? w : 1;
        t->height = h ? h : 1;
        t->depth = d ? d : 1;
        t->defined_levels = 0;
        uint32_t levels = t->levels > 1 && t->id ? full_levels(t) : 1;
        destroy_host(t);
        create_host(t, levels);
    } else if (replace) {
        if (!t->id) {
            t->mtl_format = mtl;
            t->mtl_type = mtl_type_of(t->target);
            t->internal_format = internal;
            t->swizzle = swizzle;
            t->compressed = compressed;
            t->width = bw;
            t->height = bh;
            t->depth = bd;
        }
        create_host(t, full_levels(t));
    }
    t->defined_levels |= (uint16_t)(1u << level);
    t->sampler_id = 0;
    ctx->dirty |= DIRTY_TEXTURES;
    return TRUE;
}

static void proxy_limits(GLenum target, uint32_t *max_w, uint32_t *max_h, uint32_t *max_d, uint32_t *max_levels,
                         BOOL *shift_h, BOOL *shift_d)
{
    *max_w = 16384;
    *max_h = 16384;
    *max_d = 1;
    *max_levels = 15;
    *shift_h = TRUE;
    *shift_d = FALSE;
    switch (target) {
    case GL_PROXY_TEXTURE_1D:
        *max_h = 1;
        *shift_h = FALSE;
        break;
    case GL_PROXY_TEXTURE_1D_ARRAY:
        *max_h = 2048;
        *shift_h = FALSE;
        break;
    case GL_PROXY_TEXTURE_2D_ARRAY:
    case GL_PROXY_TEXTURE_CUBE_MAP_ARRAY:
        *max_d = 2048;
        break;
    case GL_PROXY_TEXTURE_3D:
        *max_w = *max_h = *max_d = 2048;
        *max_levels = 12;
        *shift_d = TRUE;
        break;
    case GL_PROXY_TEXTURE_RECTANGLE:
    case GL_PROXY_TEXTURE_2D_MULTISAMPLE:
        *max_levels = 1;
        *shift_h = FALSE;
        break;
    }
}

/* records capability metadata for proxy targets without reading pixels or allocating host storage. */
static void define_proxy(GlContext *ctx, GLenum target, GLint level, GLenum internal, GLenum format, GLenum type,
                         GLsizei w, GLsizei h, GLsizei d, GLsizei samples, GLint border, BOOL compressed_call)
{
    int slot = proxy_slot(target);
    if (slot < 0) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (level < 0 || level >= PROXY_LEVELS || w < 0 || h < 0 || d < 0 || samples < 1 || border < 0 || border > 1) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if ((target == GL_PROXY_TEXTURE_RECTANGLE || target == GL_PROXY_TEXTURE_2D_MULTISAMPLE) && level != 0) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    uint32_t swizzle;
    BOOL compressed = FALSE;
    uint32_t mtl = gl_mtl_format(internal, format, type, &swizzle, &compressed);
    if (format && gl_pixel_transfer_error(mtl, format, type)) {
        gl_error(ctx, gl_pixel_transfer_error(mtl, format, type));
        return;
    }
    if (compressed_call && !compressed) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    uint32_t max_w, max_h, max_d, max_levels;
    BOOL shift_h, shift_d;
    proxy_limits(target, &max_w, &max_h, &max_d, &max_levels, &shift_h, &shift_d);

    GlProxyLevel *p = &ctx->proxy[slot][level];
    BOOL ok = border == 0 && internal != 0 && w > 0 && h > 0 && d > 0 && (uint32_t)level < max_levels;
    if (ok && (((uint64_t)w << level) > max_w || ((uint64_t)h << (shift_h ? level : 0)) > max_h ||
               ((uint64_t)d << (shift_d ? level : 0)) > max_d))
        ok = FALSE;
    if (ok && (target == GL_PROXY_TEXTURE_CUBE_MAP || target == GL_PROXY_TEXTURE_CUBE_MAP_ARRAY) && w != h)
        ok = FALSE;
    if (ok && target == GL_PROXY_TEXTURE_CUBE_MAP_ARRAY && (d % 6) != 0)
        ok = FALSE;
    if (ok && target == GL_PROXY_TEXTURE_2D_MULTISAMPLE && samples > 4)
        ok = FALSE;
    if (!ok) {
        memset(p, 0, sizeof(*p));
        return;
    }
    p->defined = TRUE;
    p->internal_format = internal;
    p->width = (uint32_t)w;
    p->height = (uint32_t)h;
    p->depth = (uint32_t)d;
    p->samples = (uint32_t)samples;
    p->compressed = compressed;
}

/* ---------------------------------------------------------------- uploads */

enum PixelLayout { PIXEL_ROWS, PIXEL_LAYERS, PIXEL_BLOCKS };

typedef struct PixelData {
  GlBuffer *buffer;
  uint8_t *ptr;
  uint64_t stride, image, size;
} PixelData;

static BOOL pixel_data(GlContext *ctx, PixelData *data, const void *pixels,
                       BOOL pack, uint32_t w, uint32_t h, uint32_t d,
                       uint32_t bytes, enum PixelLayout layout)
{
  GLuint name = pack ? ctx->pixel_pack : ctx->pixel_unpack;
  GlBuffer *b = name ? gl_buffer(ctx, name) : nullptr;
  if (name && (!b || !b->mem.ptr ||
               (b->mapped && !(b->map_access & GL_MAP_PERSISTENT_BIT)))) {
    gl_error(ctx, GL_INVALID_OPERATION);
    return FALSE;
  }
  if (!b && !pixels)
    return FALSE;
  if (!bytes) {
    gl_error(ctx, GL_INVALID_ENUM);
    return FALSE;
  }

  if (!w || !h || !d || w > INT32_MAX || h > INT32_MAX || d > INT32_MAX) {
    gl_error(ctx, GL_INVALID_VALUE);
    return FALSE;
  }
  uint32_t length = w, align = 1, rows = h;
  uint64_t skip = 0, left = 0;
  if (layout != PIXEL_BLOCKS) {
    uint32_t row = pack ? ctx->pack_row_length : ctx->unpack_row_length;
    length = row ? row : w;
    align = pack ? ctx->pack_alignment : ctx->unpack_alignment;
    left = pack ? ctx->pack_skip_pixels : ctx->unpack_skip_pixels;
    skip = pack ? ctx->pack_skip_rows : ctx->unpack_skip_rows;
    if (layout == PIXEL_LAYERS) {
      uint32_t height = pack ? ctx->pack_image_height :
                               ctx->unpack_image_height;
      uint64_t images = pack ? ctx->pack_skip_images : ctx->unpack_skip_images;
      rows = height ? height : h;
      skip += images * rows;
    }
  }

  if (!align || align > 8 || (align & (align - 1)) || length > INT32_MAX ||
    rows > INT32_MAX || left > INT32_MAX || skip > INT64_MAX) {
    gl_error(ctx, GL_INVALID_VALUE);
    return FALSE;
  }
  uint64_t stride = ((uint64_t)length * bytes + align - 1) & -(uint64_t)align;
  uint64_t last = skip + (uint64_t)(d - 1) * rows + h - 1;
  uint64_t end = (left + w) * bytes;
  uint64_t offset = (ULONG_PTR)pixels;
  uint64_t limit = b ? b->size : (ULONG_PTR)-1;
  if (b && limit > (ULONG_PTR)-1 - (ULONG_PTR)b->mem.ptr)
    limit = (ULONG_PTR)-1 - (ULONG_PTR)b->mem.ptr;
  if (stride > UINT64_MAX / rows || offset > limit || end > limit - offset ||
      (last && stride > (limit - offset - end) / last)) {
    gl_error(ctx, GL_INVALID_OPERATION);
    return FALSE;
  }

  data->buffer = b;
  data->ptr = b ? b->mem.ptr + offset : (uint8_t *)pixels;
  data->ptr += skip * stride + left * bytes;
  data->stride = stride;
  data->image = rows * stride;
  data->size = last * stride + end;
  return TRUE;
}

static uint32_t transfer_limit(void)
{
  return gl_wave4_formats() ? LAYERS_BYTES : MIME_GPU_MAX_BLOCK_SIZE;
}

/* Packed client pixels use the same span for both aspect transfers. */
typedef struct PixelPart {
  uint32_t mtl, flags;
} PixelPart;

static unsigned pixel_parts(uint32_t mtl, GLenum format, BOOL pack, PixelPart parts[2])
{
  if (!gl_wave4_formats()) {
    if (pack && format == GL_DEPTH_STENCIL && mtl == MTL_D32F_S8) {
      parts[0] = (PixelPart){MTL_D32F, 0};
      parts[1] = (PixelPart){MTL_S8, MIME_GPU_COPY_STENCIL};
      return 2;
    }
    parts[0] = (PixelPart){mtl, 0};
    if (pack && mtl == MTL_D32F_S8) {
      if (format == GL_STENCIL_INDEX)
        parts[0] = (PixelPart){MTL_S8, MIME_GPU_COPY_STENCIL};
      else if (format == GL_DEPTH_COMPONENT)
        parts[0].mtl = MTL_D32F;
    }
    return 1;
  }
  unsigned count = 0;
  if (format != GL_STENCIL_INDEX)
    parts[count++] = (PixelPart){mtl, 0};
  if (format == GL_STENCIL_INDEX || format == GL_DEPTH_STENCIL)
    parts[count++] = (PixelPart){MTL_S8, mtl == MTL_S8 ? 0 : MIME_GPU_COPY_STENCIL};
  return count;
}

/* Vulkan accepts padded rows but needs a whole number of aligned texels. */
static BOOL pixel_copy(const PixelData *data, uint32_t texel, uint32_t row,
                       uint32_t rows, uint32_t depth, MimeGpuMem *mem)
{
  GlBuffer *b = data->buffer;
  if (!b || !gl_host_has(MIME_GPU_FEATURE_PIXEL_BUFFER))
    return FALSE;

  uint64_t offset = (ULONG_PTR)data->ptr - (ULONG_PTR)b->mem.ptr;
  uint32_t align = texel < 4 ? 4 : texel;
  if (!rows || !depth || !texel || offset % align || data->stride % texel || data->stride < row ||
      offset > b->size || data->image > UINT32_MAX || data->image / rows < data->stride ||
      data->image > (b->size - offset) / depth || data->image > transfer_limit() / depth)
    return FALSE;

  b->last_use = gl_batch_fence();
  *mem = gl_mem(&b->mem);
  mem->offset += offset;
  return TRUE;
}

/* everything recorded so far happens before the copies that follow. */
static void outside_pass(GlContext *ctx)
{
    gl_device_lock();
    gl_flush_clears(ctx);
    gl_end_pass(ctx);
    gl_device_unlock();
}

enum { MAX_COPY_STRIPS = 16 };

static void emit_copy(uint32_t op, MimeGpuTextureCopy copy)
{
  MimeGpuTextureCopy *cmd = gl_emit(op, sizeof(*cmd));
  copy.cmd = cmd->cmd;
  *cmd = copy;
}

/* On discrete GPUs the CPU can copy one strip while the GPU moves the
 * next. Keep strip offsets aligned even on single channel textures. */
static uint32_t strip_rows(uint32_t height, uint64_t bytes)
{
  if (bytes < (2u << 20) || height < 32 ||
      !gl_host_has(MIME_GPU_FEATURE_LOCAL_STORAGE))
    return height;
  uint32_t strips = bytes >= (16u << 20) ? MAX_COPY_STRIPS : 8;
  uint32_t rows = (height + strips - 1) / strips;
  return (rows + 3) & ~3u;
}

static void upload_rows(MimeGpuTextureCopy copy, uint8_t *dst,
                        const uint8_t *src, GlPixelOp op, uint32_t rows)
{
  uint32_t left = copy.height;
  while (left) {
    copy.height = left < rows ? left : rows;
    copy.image_bytes = copy.height * copy.row_bytes;
    gl_copy_bytes(dst, src, copy.image_bytes, op, TRUE);
    emit_copy(MIME_GPU_TEXTURE_UPLOAD, copy);
    left -= copy.height;
    if (left) {
      gl_emit(MIME_GPU_FLUSH, sizeof(MimeGpuCmd));
      gl_publish();
      copy.y += copy.height;
      copy.mem.offset += copy.image_bytes;
      src += copy.image_bytes;
      dst += copy.image_bytes;
    }
  }
}

static BOOL upload_batch(GlContext *ctx, GlTexture *t, GLint level,
                          uint32_t slice, int32_t x, int32_t y, int32_t z,
                          uint32_t w, uint32_t h, uint32_t d, GLenum format,
                          GLenum type, const PixelData *src, PixelPart part, BOOL compressed)
{
  uint32_t bpp = compressed ? block_bytes(part.mtl) :
                              gl_format_bytes(part.mtl);
  uint32_t row = (compressed ? (w + 3) / 4 : w) * bpp;
  uint32_t rows = compressed ? (h + 3) / 4 : h;
  uint64_t image = (uint64_t)row * rows;
  BOOL la = t->swizzle == SWIZZLE(SW_R, SW_R, SW_R, SW_G);
  GlPixelOp op = compressed ? PIXEL_COPY : gl_pixel_op(part.mtl, format, type);
  if (la && !compressed)
    op = format == GL_LUMINANCE_ALPHA && type == GL_UNSIGNED_BYTE ? PIXEL_COPY : PIXEL_CONVERT;

  gl_device_lock();
  outside_pass(ctx);
  MimeGpuTextureCopy copy = {
    .id = t->id, .surface = part.flags, .level = level, .slice = slice,
    .x = x, .y = y, .z = z, .width = w, .height = h, .depth = d
  };
  if (op == PIXEL_COPY && pixel_copy(src, bpp, row, rows, d, &copy.mem)) {
    copy.row_bytes = (uint32_t)src->stride;
    copy.image_bytes = (uint32_t)src->image;
  }
  else {
    if (src->buffer)
      gl_buffer_read_ready(src->buffer);
    GlMem upload;
    if (image > transfer_limit() / d ||
        !gl_stream_alloc(image * d, 256, &upload)) {
      gl_device_unlock();
      gl_error(ctx, GL_OUT_OF_MEMORY);
      return FALSE;
    }
    copy.mem = gl_mem(&upload);
    copy.row_bytes = row;
    copy.image_bytes = (uint32_t)image;
    if (op != PIXEL_CONVERT && src->stride == row && src->image == image) {
      uint32_t step = strip_rows(h, image);
      if (!compressed && d == 1 && step < h) {
        t->invalidated = 0;
        upload_rows(copy, upload.ptr, src->ptr, op, step);
        gl_device_unlock();
        return TRUE;
      }
      gl_copy_bytes(upload.ptr, src->ptr, (SIZE_T)(image * d), op, TRUE);
    }
    else {
      for (uint32_t k = 0; k < d; k++) {
        for (uint32_t r = 0; r < rows; r++) {
          uint8_t *dst = upload.ptr + k * image + (uint64_t)r * row;
          const uint8_t *at = src->ptr + k * src->image + r * src->stride;
          if (op != PIXEL_CONVERT)
            gl_copy_bytes(dst, at, row, op, TRUE);
          else if (la)
            gl_unpack_row_la(dst, format, type, at, w);
          else
            gl_unpack_row(part.mtl, dst, format, type, at, w);
        }
      }
    }
  }

  t->invalidated = 0;
  emit_copy(MIME_GPU_TEXTURE_UPLOAD, copy);
  gl_device_unlock();
  return TRUE;
}

static BOOL read_pixels(GlContext *ctx, PixelData *dst, uint32_t mtl,
            GLenum format, GLenum type, MimeGpuTextureCopy copy);

/* Keep complete layers together when possible. Split large single layers
 * on row boundaries, including the last partial compressed block. */
static BOOL transfer_pixels(GlContext *ctx, GlTexture *upload, const PixelData *data,
              PixelPart part, GLenum format, GLenum type,
              MimeGpuTextureCopy copy, BOOL volume)
{
  uint32_t unit = format ? 1 : 4;
  uint32_t bytes = format ? gl_format_bytes(part.mtl) : block_bytes(part.mtl);
  uint32_t limit = transfer_limit();
  uint64_t row = ((copy.width + unit - 1) / unit) * (uint64_t)bytes;
  if (!row || row > limit || !copy.height || !copy.depth || copy.height > INT32_MAX || copy.depth > INT32_MAX) {
    gl_error(ctx, GL_INVALID_VALUE);
    return FALSE;
  }
  uint32_t rows = (uint32_t)(limit / row);
  uint32_t step = rows * unit;
  if (!gl_wave4_formats() && step < copy.height) {
    gl_error(ctx, GL_OUT_OF_MEMORY);
    return FALSE;
  }
  uint32_t layers = copy.depth;
  if (layers > 1 && ((!(upload && volume) && !gl_host_has(MIME_GPU_FEATURE_PIXEL_BUFFER)) ||
                       (copy.height + unit - 1) / unit > rows / layers))
    layers = 1;
  for (uint32_t k = 0; k < copy.depth; k += layers) {
    for (uint32_t r = 0; r < copy.height; r += step) {
      PixelData at = *data;
      at.ptr += k * data->image + (r / unit) * data->stride;
      MimeGpuTextureCopy batch = copy;
      batch.y += r;
      batch.height = copy.height - r < step ? copy.height - r : step;
      batch.depth = layers;
      if (volume)
        batch.z += k;
      else
        batch.slice += k;
      if (batch.height != copy.height)
        at.image = ((batch.height + unit - 1) / unit) * at.stride;
      if (upload) {
        if (!upload_batch(ctx, upload, batch.level, batch.slice, batch.x, batch.y, batch.z,
                 batch.width, batch.height, batch.depth, format, type, &at, part, !format))
          return FALSE;
      } else if (!read_pixels(ctx, &at, part.mtl, format, type, batch)) {
        return FALSE;
      }
    }
  }
  return TRUE;
}

static void upload(GlContext *ctx, GlTexture *t, GLint level,
                   enum PixelLayout layout, int32_t x, int32_t y, int32_t z,
                   uint32_t w, uint32_t h, uint32_t d, GLenum format,
                   GLenum type, const void *pixels)
{
  GLenum error = gl_pixel_transfer_error(t->mtl_format, format, type);
  if (error) {
    gl_error(ctx, error);
    return;
  }
  BOOL volume = t->target == GL_TEXTURE_3D;
  uint32_t slice = volume ? 0 : z;
  if (!volume)
    z = 0;
  if (t->target == GL_TEXTURE_1D_ARRAY) {
    slice = y;
    d = h;
    y = 0;
    h = 1;
  }
  PixelData src;
  if (!w || !h || !d || !t->id ||
      !pixel_data(ctx, &src, pixels, FALSE, w, h, d,
                  gl_client_pixel_bytes(format, type), layout))
    return;
  PixelPart parts[2];
  unsigned count = pixel_parts(t->mtl_format, format, FALSE, parts);
  for (unsigned i = 0; i < count; i++) {
    MimeGpuTextureCopy copy = {
      .id = t->id, .surface = parts[i].flags, .level = level, .slice = slice,
      .x = x, .y = y, .z = z, .width = w, .height = h, .depth = d
    };
    if (!transfer_pixels(ctx, t, &src, parts[i], format, type, copy, volume))
      return;
  }
}

static void upload_compressed(GlContext *ctx, GlTexture *t, GLint level,
                              uint32_t slice, int32_t x, int32_t y, uint32_t z,
                              uint32_t w, uint32_t h, GLsizei size,
                              const void *data)
{
  uint32_t bx = (w + 3) / 4, by = (h + 3) / 4;
  uint32_t block = block_bytes(t->mtl_format);
  PixelData src;
  if (!t->id || !bx || !by || size <= 0 ||
      (uint64_t)size < (uint64_t)bx * by * block ||
      !pixel_data(ctx, &src, data, FALSE, bx, by, 1, block, PIXEL_BLOCKS))
    return;
  if (bx * 4 <= (t->width >> level))
    w = bx * 4;
  if (by * 4 <= (t->height >> level))
    h = by * 4;
  MimeGpuTextureCopy copy = {
    .id = t->id, .level = level, .slice = slice, .x = x, .y = y, .z = z,
    .width = w, .height = h, .depth = 1
  };
  transfer_pixels(ctx, t, &src, (PixelPart){t->mtl_format, 0}, 0, 0, copy, FALSE);
}

static BOOL face_of(GLenum target, uint32_t *slice)
{
    *slice = 0;
    if (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z) {
        *slice = target - GL_TEXTURE_CUBE_MAP_POSITIVE_X;
        return TRUE;
    }
    return FALSE;
}

/* builds a texture's mip chain on the host. */
static void generate_mipmaps(GlContext *ctx, GlTexture *t)
{
    uint32_t want = t->immutable_levels ? t->levels : full_levels(t);
    if (t->levels < want)
        create_host(t, want);
    t->defined_levels = (uint16_t)((1u << want) - 1);
    outside_pass(ctx);
    gl_device_lock();
    MimeGpuObject *o = gl_emit(MIME_GPU_TEXTURE_MIPMAPS, sizeof(MimeGpuObject));
    o->id = t->id;
    gl_device_unlock();
    t->sampler_id = 0;
    t->invalidated = 0;
}

GLAPI void APIENTRY glTexImage2D(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint border,
                                 GLenum format, GLenum type, const void *pixels)
{
    GL_CONTEXT_OR_RETURN();
    if (target == GL_PROXY_TEXTURE_2D || target == GL_PROXY_TEXTURE_1D_ARRAY ||
        target == GL_PROXY_TEXTURE_RECTANGLE || target == GL_PROXY_TEXTURE_CUBE_MAP) {
        define_proxy(ctx, target, level, (GLenum)internal, format, type, w, h, 1, 1, border, FALSE);
        return;
    }
    GlTexture *t = bound(ctx, target);
    if (!t || w < 0 || h < 0) {
        gl_error(ctx, t ? GL_INVALID_VALUE : GL_INVALID_OPERATION);
        return;
    }
    uint32_t slice;
    face_of(target, &slice);
    if (!define(ctx, t, level, (GLenum)internal, format, type, (uint32_t)w, (uint32_t)h, 1)) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (pixels || ctx->pixel_unpack)
        upload(ctx, t, level, PIXEL_ROWS, 0, 0, slice, w, h, 1,
               format, type, pixels);
    if (t->generate_mipmap && level == 0 && t->id && !t->compressed)
        generate_mipmaps(ctx, t);
}

GLAPI void APIENTRY glTexImage1D(GLenum target, GLint level, GLint internal, GLsizei w, GLint border, GLenum format,
                                 GLenum type, const void *pixels)
{
    GL_CONTEXT_OR_RETURN();
    if (target == GL_PROXY_TEXTURE_1D) {
        define_proxy(ctx, target, level, (GLenum)internal, format, type, w, 1, 1, 1, border, FALSE);
        return;
    }
    GlTexture *t = bound(ctx, target);
    if (!t || !define(ctx, t, level, (GLenum)internal, format, type, (uint32_t)w, 1, 1))
        return;
    if (pixels || ctx->pixel_unpack)
        upload(ctx, t, level, PIXEL_ROWS, 0, 0, 0, w, 1, 1,
               format, type, pixels);
}

GLAPI void APIENTRY glTexImage3D(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLsizei d,
                                 GLint border, GLenum format, GLenum type, const void *pixels)
{
    GL_CONTEXT_OR_RETURN();
    if (target == GL_PROXY_TEXTURE_3D || target == GL_PROXY_TEXTURE_2D_ARRAY ||
        target == GL_PROXY_TEXTURE_CUBE_MAP_ARRAY) {
        define_proxy(ctx, target, level, (GLenum)internal, format, type, w, h, d, 1, border, FALSE);
        return;
    }
    GlTexture *t = bound(ctx, target);
    if (w < 0 || h < 0 || d < 0 ||
        (t && t->target == GL_TEXTURE_CUBE_MAP_ARRAY && (d % 6 || w != h))) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!t || !define(ctx, t, level, (GLenum)internal, format, type, (uint32_t)w, (uint32_t)h, (uint32_t)d))
        return;
    if (!pixels && !ctx->pixel_unpack)
        return;
    upload(ctx, t, level, PIXEL_LAYERS, 0, 0, 0, w, h, d,
           format, type, pixels);
}

GLAPI void APIENTRY glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format,
                                    GLenum type, const void *pixels)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    if (!t || !t->id || x < 0 || y < 0 || w < 0 || h < 0) {
        gl_error(ctx, t ? GL_INVALID_VALUE : GL_INVALID_OPERATION);
        return;
    }
    uint32_t slice;
    face_of(target, &slice);
    upload(ctx, t, level, PIXEL_ROWS, x, y, slice, w, h, 1,
           format, type, pixels);
    if (t->generate_mipmap && level == 0 && !t->compressed)
        generate_mipmaps(ctx, t);
}

GLAPI void APIENTRY glTexSubImage1D(GLenum target, GLint level, GLint x, GLsizei w, GLenum format, GLenum type,
                                    const void *pixels)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    if (t && t->id)
        upload(ctx, t, level, PIXEL_ROWS, x, 0, 0, w, 1, 1,
               format, type, pixels);
}

GLAPI void APIENTRY glTexSubImage3D(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h,
                                    GLsizei d, GLenum format, GLenum type, const void *pixels)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    if (!t || !t->id)
        return;
    if (x < 0 || y < 0 || z < 0 || w < 0 || h < 0 || d < 0) {
      gl_error(ctx, GL_INVALID_VALUE);
      return;
    }
    upload(ctx, t, level, PIXEL_LAYERS, x, y, z, w, h, d,
           format, type, pixels);
}

GLAPI void APIENTRY glCompressedTexImage2D(GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h,
                                           GLint border, GLsizei size, const void *data)
{
    GL_CONTEXT_OR_RETURN();
    if (target == GL_PROXY_TEXTURE_2D || target == GL_PROXY_TEXTURE_1D_ARRAY ||
        target == GL_PROXY_TEXTURE_RECTANGLE || target == GL_PROXY_TEXTURE_CUBE_MAP) {
        define_proxy(ctx, target, level, internal, 0, 0, w, h, 1, 1, border, TRUE);
        return;
    }
    GlTexture *t = bound(ctx, target);
    if (!t || !define(ctx, t, level, internal, 0, 0, (uint32_t)w, (uint32_t)h, 1)) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    uint32_t slice;
    face_of(target, &slice);
    if (t->compressed)
        upload_compressed(ctx, t, level, slice, 0, 0, 0, (uint32_t)w, (uint32_t)h, size, data);
}

GLAPI void APIENTRY glCompressedTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h,
                                              GLenum format, GLsizei size, const void *data)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    uint32_t slice;
    face_of(target, &slice);
    if (t && t->compressed)
        upload_compressed(ctx, t, level, slice, x, y, 0, (uint32_t)w, (uint32_t)h, size, data);
}

GLAPI void APIENTRY glTexStorage1D(GLenum target, GLsizei levels, GLenum internal, GLsizei w)
{
    GL_CONTEXT_OR_RETURN();
    if (target != GL_TEXTURE_1D) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    GlTexture *t = bound(ctx, target);
    if (!t || t->immutable_levels) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (levels < 1 || w < 1) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    uint32_t swizzle;
    BOOL compressed;
    destroy_host(t);
    t->mtl_format = gl_mtl_format(internal, GL_RGBA, GL_UNSIGNED_BYTE, &swizzle, &compressed);
    if (!t->mtl_format)
        t->mtl_format = 70;
    t->mtl_type = MTL_TEX_1D;
    t->internal_format = internal;
    t->swizzle = swizzle;
    t->compressed = compressed;
    t->width = (uint32_t)w;
    t->height = t->depth = 1;
    create_host(t, (uint32_t)levels);
    t->defined_levels = (uint16_t)((1u << levels) - 1);
    t->immutable_levels = (uint32_t)levels;
    t->sampler_id = 0;
    ctx->dirty |= DIRTY_TEXTURES;
}

GLAPI void APIENTRY glTexStorage2D(GLenum target, GLsizei levels, GLenum internal, GLsizei w, GLsizei h)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    if (!t || levels < 1 || t->immutable_levels) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    uint32_t swizzle;
    BOOL compressed;
    destroy_host(t);
    t->mtl_format = gl_mtl_format(internal, GL_RGBA, GL_UNSIGNED_BYTE, &swizzle, &compressed);
    if (!t->mtl_format)
        t->mtl_format = 70;
    t->mtl_type = mtl_type_of(t->target);
    t->internal_format = internal;
    t->swizzle = swizzle;
    t->compressed = compressed;
    t->width = (uint32_t)w;
    t->height = (uint32_t)h;
    t->depth = t->target == GL_TEXTURE_CUBE_MAP ? 6 : 1;
    create_host(t, (uint32_t)levels);
    t->defined_levels = (uint16_t)((1u << levels) - 1);
    t->immutable_levels = (uint32_t)levels;
    t->sampler_id = 0;
    ctx->dirty |= DIRTY_TEXTURES;
}

GLAPI void APIENTRY glTexStorage3D(GLenum target, GLsizei levels, GLenum internal, GLsizei w, GLsizei h, GLsizei d)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    if (!t)
        return;
    if (t->immutable_levels) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (t->target == GL_TEXTURE_CUBE_MAP_ARRAY && (d % 6 || w != h)) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    uint32_t swizzle;
    BOOL compressed;
    destroy_host(t);
    t->mtl_format = gl_mtl_format(internal, GL_RGBA, GL_UNSIGNED_BYTE, &swizzle, &compressed);
    t->mtl_type = mtl_type_of(t->target);
    t->internal_format = internal;
    t->swizzle = swizzle;
    t->width = (uint32_t)w;
    t->height = (uint32_t)h;
    t->depth = (uint32_t)d;
    create_host(t, (uint32_t)levels);
    t->defined_levels = (uint16_t)((1u << levels) - 1);
    t->immutable_levels = (uint32_t)levels;
    ctx->dirty |= DIRTY_TEXTURES;
}

GLAPI void APIENTRY glTexImage2DMultisample(GLenum target, GLsizei samples, GLenum internal, GLsizei w, GLsizei h,
                                            GLboolean fixed)
{
    GL_CONTEXT_OR_RETURN();
    if (target == GL_PROXY_TEXTURE_2D_MULTISAMPLE) {
        define_proxy(ctx, target, 0, internal, 0, 0, w, h, 1, samples, 0, FALSE);
        return;
    }
    GlTexture *t = bound(ctx, target);
    if (!t)
        return;
    uint32_t swizzle;
    BOOL compressed;
    destroy_host(t);
    t->mtl_format = gl_mtl_format(internal, GL_RGBA, GL_UNSIGNED_BYTE, &swizzle, &compressed);
    t->mtl_type = MTL_TEX_2D_MS;
    t->internal_format = internal;
    t->width = (uint32_t)w;
    t->height = (uint32_t)h;
    t->depth = 1;
    t->samples = samples > 4 ? 4 : samples < 1 ? 1 : (uint32_t)samples;
    create_host(t, 1);
    t->defined_levels = 1;
}

GLAPI void APIENTRY glGenerateMipmap(GLenum target)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    if (!t || !t->id || t->compressed)
        return;
    generate_mipmaps(ctx, t);
}

/* A raw Vulkan plane copy cannot translate a fixed-point depth to float.
 * Convert in bounded strips using the same row paths as client transfers. */
static BOOL convert_depth(GlContext *ctx, GlTexture *t, GLint level, uint32_t slice,
                          GLint dx, GLint dy, MimeGpuAttachment src, uint32_t mtl,
                          GLint x, GLint y, uint32_t w, uint32_t h)
{
    if (w > LAYERS_BYTES / sizeof(float)) {
        gl_error(ctx, GL_INVALID_VALUE);
        return FALSE;
    }
    uint32_t stride = w * sizeof(float);
    uint32_t rows = LAYERS_BYTES / stride;
    if (rows > h)
        rows = h;
    GlMem mem;
    if (!gl_heap_alloc((uint64_t)rows * stride, &mem)) {
        gl_error(ctx, GL_OUT_OF_MEMORY);
        return FALSE;
    }
    BOOL ok = TRUE;
    for (uint32_t r = 0; ok && r < h; r += rows) {
        uint32_t n = h - r < rows ? h - r : rows;
        PixelData pixels = {nullptr, mem.ptr, stride, (uint64_t)n * stride, (uint64_t)n * stride};
        MimeGpuTextureCopy copy = {
            .id = src.id, .level = src.level, .slice = src.slice,
            .surface = src.surface ? MIME_GPU_COPY_SURFACE_DEPTH : MIME_GPU_COPY_TEXTURE,
            .x = x, .y = y + r, .width = w, .height = n, .depth = 1
        };
        ok = read_pixels(ctx, &pixels, mtl, GL_DEPTH_COMPONENT, GL_FLOAT, copy) &&
             upload_batch(ctx, t, level, slice, dx, dy + r, 0, w, n, 1, GL_DEPTH_COMPONENT,
                          GL_FLOAT, &pixels, (PixelPart){t->mtl_format, 0}, FALSE);
    }
    gl_heap_free(&mem, gl_batch_fence());
    return ok;
}

/* A nonzero internal format requests a new depth/stencil image. Keep the
 * source resolved under the device lock until the copy has been recorded. */
static void copy_from_framebuffer(GlContext *ctx, GlTexture *t, GLint level, uint32_t slice, GLint dx, GLint dy,
                                  GLint x, GLint y, GLsizei w, GLsizei h, GLenum internal, uint32_t dst_format)
{
    if (!gl_wave4_formats() && !gl_format_is_depth(dst_format)) {
        MimeGpuAttachment src;
        uint32_t format, sw, sh;
        if (!gl_read_source(ctx, &src, &format, &sw, &sh) || !t->id || w <= 0 || h <= 0)
            return;
        outside_pass(ctx);
        gl_device_lock();
        MimeGpuBlit *b = gl_emit(MIME_GPU_BLIT, sizeof(MimeGpuBlit));
        b->src = src;
        b->dst.id = t->id;
        b->dst.level = (uint32_t)level;
        b->dst.slice = slice;
        b->src_x0 = x;
        b->src_y0 = y;
        b->src_x1 = x + w;
        b->src_y1 = y + h;
        b->dst_x0 = dx;
        b->dst_y0 = dy;
        b->dst_x1 = dx + w;
        b->dst_y1 = dy + h;
        b->mask = MIME_GPU_CLEAR_COLOR;
        t->invalidated = 0;
        gl_device_unlock();
        return;
    }
    /* Check existing storage before changing the set of defined levels.
     * A new base image takes its size directly from the request. */
    if (!internal || (level && t->id)) {
        GlTextureExtent size = gl_texture_extent(t, level);
        uint32_t levels = internal && (uint32_t)level >= t->levels ? full_levels(t) : t->levels;
        if (dx < 0 || dy < 0 || w < 0 || h < 0 || (uint32_t)level >= levels ||
            (uint64_t)dx + w > size.width || (uint64_t)dy + h > size.height || slice >= size.depth) {
            gl_error(ctx, GL_INVALID_VALUE);
            return;
        }
    }
    if (!internal && (!t->id || !w || !h))
        return;
    gl_device_lock();
    gl_take_channel(ctx);
    outside_pass(ctx);
    if (!ctx->read_fbo && ctx->surface && ctx->dc)
        gl_surface_refresh(ctx->surface, ctx->dc);

    MimeGpuAttachment src;
    uint32_t mask = MIME_GPU_CLEAR_COLOR, fmt, sw, sh;
    BOOL depth = gl_format_is_depth(dst_format) && dst_format != MTL_S8;
    BOOL stencil = gl_format_has_stencil(dst_format);
    if (depth || stencil) {
        GLenum format = !depth ? GL_STENCIL_INDEX : stencil ? GL_DEPTH_STENCIL : GL_DEPTH_COMPONENT;
        uint32_t flags;
        if (!gl_read_depth_source(ctx, format, &src, &fmt, &flags, &sw, &sh)) {
            gl_error(ctx, GL_INVALID_OPERATION);
            goto done;
        }
        mask = (depth ? MIME_GPU_CLEAR_DEPTH : 0) | (stencil ? MIME_GPU_CLEAR_STENCIL : 0);
    } else if (!gl_read_source(ctx, &src, &fmt, &sw, &sh)) {
        goto done;
    }
    if (internal) {
        /* Replacing the backing of an attached source would invalidate src. */
        if (!src.surface && src.id == t->id && replaces_backing(t, level, internal, dst_format, w, h, 1)) {
            gl_error(ctx, GL_INVALID_OPERATION);
            goto done;
        }
        if (!define(ctx, t, level, internal, gl_wave4_formats() ? 0 : GL_RGBA, GL_UNSIGNED_BYTE, w, h, 1) ||
            !t->id || !w || !h)
            goto done;
    }
    int64_t right = (int64_t)x + w, top = (int64_t)y + h;
    if (right > sw) right = sw;
    if (top > sh) top = sh;
    if (right <= 0 || right <= x || top <= 0 || top <= y)
        goto done;
    if (x < 0) { dx -= x; x = 0; }
    if (y < 0) { dy -= y; y = 0; }
    w = (GLsizei)(right - x);
    h = (GLsizei)(top - y);
    if (depth && !gl_same_depth(fmt, t->mtl_format)) {
        if (!convert_depth(ctx, t, level, slice, dx, dy, src, fmt, x, y, w, h))
            goto done;
        mask &= ~MIME_GPU_CLEAR_DEPTH;
    }
    if (mask) {
        MimeGpuBlit *b = gl_emit(MIME_GPU_BLIT, sizeof(*b));
        b->src = src;
        b->dst = (MimeGpuAttachment){.id = t->id, .level = level, .slice = slice};
        b->src_x0 = x;
        b->src_y0 = y;
        b->src_x1 = x + w;
        b->src_y1 = y + h;
        b->dst_x0 = dx;
        b->dst_y0 = dy;
        b->dst_x1 = dx + w;
        b->dst_y1 = dy + h;
        b->mask = mask;
        b->linear = FALSE;
    }
    t->invalidated = 0;
done:
    gl_device_unlock();
}

GLAPI void APIENTRY glCopyTexImage2D(GLenum target, GLint level, GLenum internal, GLint x, GLint y, GLsizei w,
                                     GLsizei h, GLint border)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    if (!t)
        return;
    if ((uint32_t)level >= 16 || w < 0 || h < 0 ||
        (!t->id && ((uint32_t)w > (UINT32_MAX >> level) || (uint32_t)h > (UINT32_MAX >> level)))) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    uint32_t slice;
    face_of(target, &slice);
    GLenum layout = gl_wave4_formats() ? 0 : GL_RGBA;
    uint32_t swizzle;
    BOOL compressed;
    uint32_t mtl = gl_mtl_format(internal, layout, GL_UNSIGNED_BYTE, &swizzle, &compressed);
    if (level && t->id && mtl != t->mtl_format &&
        (gl_format_is_depth(mtl) || gl_format_is_depth(t->mtl_format))) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (gl_format_is_depth(mtl))
        copy_from_framebuffer(ctx, t, level, slice, 0, 0, x, y, w, h, internal, mtl);
    else if (define(ctx, t, level, internal, layout, GL_UNSIGNED_BYTE, w, h, 1))
        gl_texture_copy_sub(ctx, t, level, slice, 0, 0, x, y, w, h);
}

/* a region of the read framebuffer into a slice of a level of the texture. */
void gl_texture_copy_sub(GlContext *ctx, GlTexture *t, GLint level, uint32_t slice, GLint dx, GLint dy, GLint x, GLint y,
                         GLsizei w, GLsizei h)
{
    copy_from_framebuffer(ctx, t, level, slice, dx, dy, x, y, w, h, 0, t->mtl_format);
}

GLAPI void APIENTRY glCopyTexSubImage2D(GLenum target, GLint level, GLint dx, GLint dy, GLint x, GLint y, GLsizei w,
                                        GLsizei h)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    uint32_t slice;
    face_of(target, &slice);
    if (t)
        gl_texture_copy_sub(ctx, t, level, slice, dx, dy, x, y, w, h);
}

/* ---------------------------------------------------------------- parameters */

static void tex_parameter(GlContext *ctx, GlTexture *t, GLenum pname, const GLfloat *v)
{
    GlSamplerState *s = &t->sampler;
    switch (pname) {
    case GL_TEXTURE_MIN_FILTER:
        s->min_filter = (GLenum)v[0];
        break;
    case GL_TEXTURE_MAG_FILTER:
        s->mag_filter = (GLenum)v[0];
        break;
    case GL_TEXTURE_WRAP_S:
        s->wrap_s = (GLenum)v[0];
        break;
    case GL_TEXTURE_WRAP_T:
        s->wrap_t = (GLenum)v[0];
        break;
    case GL_TEXTURE_WRAP_R:
        s->wrap_r = (GLenum)v[0];
        break;
    case GL_TEXTURE_MIN_LOD:
        s->min_lod = v[0];
        break;
    case GL_TEXTURE_MAX_LOD:
        s->max_lod = v[0];
        break;
    case GL_TEXTURE_LOD_BIAS:
        s->lod_bias = v[0];
        break;
    case GL_TEXTURE_BASE_LEVEL:
        t->base_level = (GLint)v[0];
        break;
    case GL_TEXTURE_MAX_LEVEL:
        t->max_level = (GLint)v[0];
        break;
    case GL_TEXTURE_COMPARE_MODE:
        s->compare_mode = (GLenum)v[0];
        break;
    case GL_TEXTURE_COMPARE_FUNC:
        s->compare_func = (GLenum)v[0];
        break;
    case GL_TEXTURE_MAX_ANISOTROPY_EXT:
        s->max_anisotropy = v[0];
        break;
    case GL_TEXTURE_BORDER_COLOR:
        memcpy(s->border, v, sizeof(s->border));
        break;
    case GL_GENERATE_MIPMAP:
        t->generate_mipmap = v[0] != 0;
        break;
    case GL_DEPTH_TEXTURE_MODE:
    case GL_TEXTURE_PRIORITY:
        break;
    case GL_TEXTURE_SWIZZLE_R:
    case GL_TEXTURE_SWIZZLE_G:
    case GL_TEXTURE_SWIZZLE_B:
    case GL_TEXTURE_SWIZZLE_A:
    case GL_TEXTURE_SWIZZLE_RGBA: {
        unsigned first = pname == GL_TEXTURE_SWIZZLE_RGBA ? 0 : pname - GL_TEXTURE_SWIZZLE_R;
        unsigned count = pname == GL_TEXTURE_SWIZZLE_RGBA ? 4 : 1;
        for (unsigned i = 0; i < count; i++) {
            if (swizzle_component((GLenum)v[i]) < 0) {
                gl_error(ctx, GL_INVALID_ENUM);
                return;
            }
        }
        for (unsigned i = 0; i < count; i++)
            t->component_swizzle[first + i] = (GLenum)v[i];
        if (t->id) {
            gl_device_lock();
            MimeGpuTextureSwizzle *c = gl_emit(MIME_GPU_TEXTURE_SWIZZLE, sizeof(MimeGpuTextureSwizzle));
            c->id = t->id;
            c->swizzle = sampling_swizzle(t);
            gl_device_unlock();
        }
        break;
    }
    default:
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    t->sampler_id = 0;
    ctx->dirty |= DIRTY_TEXTURES;
}

GLAPI void APIENTRY glTexParameterf(GLenum target, GLenum pname, GLfloat param)
{
    GL_CONTEXT_OR_RETURN();
    if (pname == GL_TEXTURE_SWIZZLE_RGBA || pname == GL_TEXTURE_BORDER_COLOR) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    GlTexture *t = bound(ctx, target);
    GLfloat v[4] = {param};
    if (t)
        tex_parameter(ctx, t, pname, v);
    else
        gl_error(ctx, GL_INVALID_OPERATION);
}

GLAPI void APIENTRY glTexParameteri(GLenum target, GLenum pname, GLint param)
{
    glTexParameterf(target, pname, (GLfloat)param);
}

GLAPI void APIENTRY glTexParameterfv(GLenum target, GLenum pname, const GLfloat *params)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    GLfloat v[4] = {params[0]};
    if (pname == GL_TEXTURE_BORDER_COLOR || pname == GL_TEXTURE_SWIZZLE_RGBA)
        memcpy(v, params, sizeof(v));
    if (t)
        tex_parameter(ctx, t, pname, v);
}

GLAPI void APIENTRY glTexParameteriv(GLenum target, GLenum pname, const GLint *params)
{
    GLfloat v[4] = {(GLfloat)params[0]};
    if (pname == GL_TEXTURE_BORDER_COLOR)
        for (int i = 0; i < 4; i++)
            v[i] = (GLfloat)params[i] / 2147483647.0f;
    if (pname == GL_TEXTURE_SWIZZLE_RGBA)
        for (int i = 0; i < 4; i++)
            v[i] = (GLfloat)params[i];
    glTexParameterfv(target, pname, v);
}

static GLint sampler_integer(double value)
{
    if (value != value)
        return 0;
    if (value >= INT32_MAX)
        return INT32_MAX;
    if (value <= INT32_MIN)
        return INT32_MIN;
    return (GLint)(value + (value < 0 ? -0.5 : 0.5));
}

static int texture_sampler_value(const GlSamplerState *s, GLenum pname, GLfloat *v)
{
    switch (pname) {
    case GL_TEXTURE_MIN_FILTER: v[0] = (GLfloat)s->min_filter; return 1;
    case GL_TEXTURE_MAG_FILTER: v[0] = (GLfloat)s->mag_filter; return 1;
    case GL_TEXTURE_WRAP_S: v[0] = (GLfloat)s->wrap_s; return 1;
    case GL_TEXTURE_WRAP_T: v[0] = (GLfloat)s->wrap_t; return 1;
    case GL_TEXTURE_WRAP_R: v[0] = (GLfloat)s->wrap_r; return 1;
    case GL_TEXTURE_MIN_LOD: v[0] = s->min_lod; return 1;
    case GL_TEXTURE_MAX_LOD: v[0] = s->max_lod; return 1;
    case GL_TEXTURE_LOD_BIAS: v[0] = s->lod_bias; return 1;
    case GL_TEXTURE_COMPARE_MODE: v[0] = (GLfloat)(s->compare_mode ? s->compare_mode : GL_NONE); return 1;
    case GL_TEXTURE_COMPARE_FUNC: v[0] = (GLfloat)s->compare_func; return 1;
    case GL_TEXTURE_MAX_ANISOTROPY: v[0] = s->max_anisotropy; return 1;
    case GL_TEXTURE_BORDER_COLOR: memcpy(v, s->border, sizeof(s->border)); return 4;
    default: return 0;
    }
}

GLAPI void APIENTRY glGetTexParameteriv(GLenum target, GLenum pname, GLint *params)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    if (!t) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (gl_textureview_param(t, pname, params))
        return;
    switch (pname) {
    case GL_TEXTURE_SWIZZLE_R:
    case GL_TEXTURE_SWIZZLE_G:
    case GL_TEXTURE_SWIZZLE_B:
    case GL_TEXTURE_SWIZZLE_A:
        *params = (GLint)t->component_swizzle[pname - GL_TEXTURE_SWIZZLE_R];
        break;
    case GL_TEXTURE_SWIZZLE_RGBA:
        for (int i = 0; i < 4; i++)
            params[i] = (GLint)t->component_swizzle[i];
        break;
    case GL_TEXTURE_BASE_LEVEL:
        *params = t->base_level;
        break;
    case GL_TEXTURE_MAX_LEVEL:
        *params = t->max_level;
        break;
    case GL_GENERATE_MIPMAP:
        *params = t->generate_mipmap;
        break;
    default: {
        GLfloat v[4] = {};
        int count = texture_sampler_value(&t->sampler, pname, v);
        if (!count)
            *params = 0;
        for (int i = 0; i < count; i++)
            params[i] = sampler_integer(pname == GL_TEXTURE_BORDER_COLOR ? v[i] * 2147483647.0 : v[i]);
        break;
    }
    }
}

GLAPI void APIENTRY glGetTexParameterfv(GLenum target, GLenum pname, GLfloat *params)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    GLfloat f[4];
    int values = t ? texture_sampler_value(&t->sampler, pname, f) : 0;
    if (values) {
        memcpy(params, f, (SIZE_T)values * sizeof(*f));
        return;
    }
    GLint v[4] = {};
    glGetTexParameteriv(target, pname, v);
    int count = pname == GL_TEXTURE_SWIZZLE_RGBA ? 4 : 1;
    for (int i = 0; i < count; i++)
        params[i] = (GLfloat)v[i];
}

static GLint component_bits(GLenum internal, GLenum pname)
{
    int r = 0, g = 0, b = 0, a = 0, l = 0, i = 0, d = 0, s = 0;
    switch (internal) {
    case GL_DEPTH_COMPONENT16:
        d = 16;
        break;
    case GL_DEPTH_COMPONENT:
    case GL_DEPTH_COMPONENT24:
        d = 24;
        break;
    case GL_DEPTH_COMPONENT32:
    case GL_DEPTH_COMPONENT32F:
        d = 32;
        break;
    case GL_DEPTH_STENCIL:
    case GL_DEPTH24_STENCIL8:
        d = 24;
        s = 8;
        break;
    case GL_DEPTH32F_STENCIL8:
        d = 32;
        s = 8;
        break;
    case GL_STENCIL_INDEX8:
        s = 8;
        break;
    case 1:
    case GL_LUMINANCE:
    case GL_LUMINANCE8:
        l = 8;
        break;
    case GL_ALPHA:
    case GL_ALPHA8:
        a = 8;
        break;
    case 2:
    case GL_LUMINANCE_ALPHA:
    case GL_LUMINANCE8_ALPHA8:
        l = a = 8;
        break;
    case GL_INTENSITY:
    case GL_INTENSITY8:
        i = 8;
        break;
    case GL_RED:
    case GL_R8:
        r = 8;
        break;
    case GL_R16:
    case GL_R16F:
        r = 16;
        break;
    case GL_R32F:
    case GL_R32UI:
        r = 32;
        break;
    case GL_RG:
    case GL_RG8:
        r = g = 8;
        break;
    case GL_RG16:
    case GL_RG16F:
        r = g = 16;
        break;
    case GL_RG32F:
        r = g = 32;
        break;
    case 3:
    case GL_RGB:
    case GL_RGB8:
    case GL_SRGB:
    case GL_SRGB8:
    case GL_COMPRESSED_RGB:
    case GL_COMPRESSED_RGB_S3TC_DXT1_EXT:
        r = g = b = 8;
        break;
    case GL_RGB16:
    case GL_RGB16F:
        r = g = b = 16;
        break;
    case GL_RGB32F:
        r = g = b = 32;
        break;
    case GL_RGBA16:
    case GL_RGBA16F:
        r = g = b = a = 16;
        break;
    case GL_RGBA32F:
        r = g = b = a = 32;
        break;
    case GL_RGB10_A2:
        r = g = b = 10;
        a = 2;
        break;
    case GL_RGB10:
        r = g = b = 10;
        break;
    case GL_R11F_G11F_B10F:
        r = g = 11;
        b = 10;
        break;
    case GL_RGBA4:
        r = g = b = a = 4;
        break;
    case GL_RGB5_A1:
        r = g = b = 5;
        a = 1;
        break;
    case GL_RGB565:
        r = b = 5;
        g = 6;
        break;
    case GL_RGB5:
        r = g = b = 5;
        break;
    case GL_RGB4:
        r = g = b = 4;
        break;
    case GL_RGBA2:
        r = g = b = a = 2;
        break;
    case GL_R3_G3_B2:
        r = g = 3;
        b = 2;
        break;
    default:
        r = g = b = a = 8;
        break;
    }
    switch (pname) {
    case GL_TEXTURE_RED_SIZE: return r;
    case GL_TEXTURE_GREEN_SIZE: return g;
    case GL_TEXTURE_BLUE_SIZE: return b;
    case GL_TEXTURE_ALPHA_SIZE: return a;
    case GL_TEXTURE_LUMINANCE_SIZE: return l;
    case GL_TEXTURE_INTENSITY_SIZE: return i;
    case GL_TEXTURE_DEPTH_SIZE: return d;
    case GL_TEXTURE_STENCIL_SIZE: return s;
    default: return 8;
    }
}

static void query_level_param(BOOL defined, GLenum internal_format, uint32_t w, uint32_t h, uint32_t d,
                              uint32_t samples, BOOL compressed, BOOL is_proxy, GLenum pname, GLint *params)
{
    switch (pname) {
    case GL_TEXTURE_WIDTH:
        *params = defined ? (GLint)w : 0;
        break;
    case GL_TEXTURE_HEIGHT:
        *params = defined ? (GLint)h : 0;
        break;
    case GL_TEXTURE_DEPTH:
        *params = defined ? (GLint)d : 0;
        break;
    case GL_TEXTURE_INTERNAL_FORMAT:
        *params = defined ? (GLint)internal_format : (is_proxy ? 0 : GL_RGBA);
        break;
    case GL_TEXTURE_COMPRESSED:
        *params = defined ? compressed : 0;
        break;
    case GL_TEXTURE_SAMPLES:
        *params = defined ? (GLint)samples : 0;
        break;
    default:
        *params = !defined ? 0 : gl_wave4_formats() ? gl_format_size(internal_format, pname) :
                                                   component_bits(internal_format, pname);
        break;
    }
}

GLAPI void APIENTRY glGetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint *params)
{
    GL_CONTEXT_OR_RETURN();
    int ps = proxy_slot(target);
    if (ps >= 0) {
        if (level < 0 || level >= PROXY_LEVELS) {
            *params = 0;
            return;
        }
        const GlProxyLevel *p = &ctx->proxy[ps][level];
        query_level_param(p->defined, p->internal_format, p->width, p->height, p->depth, p->samples, p->compressed,
                          TRUE, pname, params);
        return;
    }
    GlTexture *t = bound(ctx, target);
    if (!t || level < 0 || level >= PROXY_LEVELS) {
        *params = 0;
        return;
    }
    BOOL defined = (t->defined_levels >> level) & 1;
    GlTextureExtent extent = gl_texture_extent(t, level);
    uint32_t w = extent.width, h = extent.height;
    uint32_t d = t->target == GL_TEXTURE_CUBE_MAP ? 1 : extent.depth;
    if (t->target == GL_TEXTURE_BUFFER && gl_texbuffer_param(ctx, t, pname, params))
        return;
    query_level_param(defined, t->internal_format, w, h, d, t->samples, t->compressed, FALSE, pname, params);
}

GLAPI void APIENTRY glGetTexLevelParameterfv(GLenum target, GLint level, GLenum pname, GLfloat *params)
{
    GLint v = 0;
    glGetTexLevelParameteriv(target, level, pname, &v);
    *params = (GLfloat)v;
}

/* ---------------------------------------------------------------- samplers */

static uint8_t address_mode(GLenum wrap)
{
    switch (wrap) {
    case GL_REPEAT:
        return 2;
    case GL_MIRRORED_REPEAT:
        return 3;
    case GL_CLAMP_TO_BORDER:
        return 5;
    case GL_MIRROR_CLAMP_TO_EDGE:
        return 1;
    default:
        return 0;
    }
}

static uint8_t compare_function(GLenum func)
{
    switch (func) {
    case GL_NEVER:
        return 0;
    case GL_LESS:
        return 1;
    case GL_EQUAL:
        return 2;
    case GL_LEQUAL:
        return 3;
    case GL_GREATER:
        return 4;
    case GL_NOTEQUAL:
        return 5;
    case GL_GEQUAL:
        return 6;
    default:
        return 7;
    }
}

uint32_t gl_sampler_state_id(const GlSamplerState *s, const GlTexture *t)
{
    MimeGpuSamplerCreate d;
    memset(&d, 0, sizeof(d));
    BOOL mips = t->levels > 1;
    switch (s->min_filter) {
    case GL_NEAREST:
        d.min_filter = 0;
        break;
    case GL_LINEAR:
        d.min_filter = 1;
        break;
    case GL_NEAREST_MIPMAP_NEAREST:
        d.min_filter = 0;
        d.mip_filter = mips ? 1 : 0;
        break;
    case GL_LINEAR_MIPMAP_NEAREST:
        d.min_filter = 1;
        d.mip_filter = mips ? 1 : 0;
        break;
    case GL_NEAREST_MIPMAP_LINEAR:
        d.min_filter = 0;
        d.mip_filter = mips ? 2 : 0;
        break;
    default:
        d.min_filter = 1;
        d.mip_filter = mips ? 2 : 0;
        break;
    }
    d.mag_filter = s->mag_filter == GL_NEAREST ? 0 : 1;
    d.address_s = address_mode(s->wrap_s);
    d.address_t = address_mode(s->wrap_t);
    d.address_r = address_mode(s->wrap_r);
    if (s->compare_mode == GL_COMPARE_REF_TO_TEXTURE)
        d.compare = compare_function(s->compare_func);
    d.border = s->border[3] == 0 ? 0 : s->border[0] > 0.5f ? 2 : 1;
    d.max_anisotropy = (uint8_t)(s->max_anisotropy < 1 ? 1 : s->max_anisotropy > 16 ? 16 : s->max_anisotropy);
    if (d.max_anisotropy > 1 && !d.mip_filter)
        d.max_anisotropy = 1;
    /* Even texelFetch needs a sampler compatible with the image view. */
    if (t->internal_format == GL_R32UI || t->internal_format == GL_RGBA8UI ||
        t->internal_format == GL_STENCIL_INDEX8) {
      d.integer = 1;
      d.min_filter = d.mag_filter = d.compare = 0;
      d.mip_filter = d.mip_filter != 0;
      d.max_anisotropy = 1;
    }
    d.lod_min = s->min_lod < t->base_level ? t->base_level : s->min_lod;
    if (d.lod_min < 0)
        d.lod_min = 0;
    d.lod_max = s->max_lod > t->max_level ? t->max_level : s->max_lod;
    if (d.lod_max < d.lod_min)
        d.lod_max = d.lod_min;
    BOOL created;
    uint32_t id = (uint32_t)gl_cache_lookup(ID_SAMPLER, (const uint8_t *)&d + sizeof(MimeGpuCmd),
                                            sizeof(d) - sizeof(MimeGpuCmd), &created);
    if (created) {
        gl_device_lock();
        MimeGpuSamplerCreate *c = gl_emit(MIME_GPU_SAMPLER_CREATE, sizeof(MimeGpuSamplerCreate));
        memcpy((uint8_t *)c + sizeof(MimeGpuCmd), (uint8_t *)&d + sizeof(MimeGpuCmd), sizeof(d) - sizeof(MimeGpuCmd));
        c->id = id;
        gl_device_unlock();
    }
    return id;
}

/* the host sampler state of a texture's parameters. */
uint32_t gl_texture_sampler(GlTexture *t)
{
    if (!t->sampler_id)
        t->sampler_id = gl_sampler_state_id(&t->sampler, t);
    return t->sampler_id;
}

GlTexture *gl_texture_bound(GlContext *ctx, GLenum target)
{
    return bound(ctx, target);
}

BOOL gl_texture_ready(GlContext *ctx, GlTexture *t)
{
    if (t && t->target == GL_TEXTURE_BUFFER)
        return gl_texbuffer_ready(ctx, t);
    return t && t->id && (t->defined_levels & 1);
}

/* a 1x1 black texture for samplers without a complete texture, as GL samples them. */
uint32_t gl_dummy_texture(GlContext *ctx)
{
    static uint32_t id;
    if (id)
        return id;
    id = gl_new_id(ID_TEXTURE);
    GlMem mem;
    gl_device_lock();
    if (!gl_stream_alloc(4, 256, &mem)) {
      gl_device_unlock();
      return id;
    }
    static const uint8_t black[4] = {0, 0, 0, 255};
    memcpy(mem.ptr, black, 4);
    MimeGpuTextureCreate *c = gl_emit(MIME_GPU_TEXTURE_CREATE, sizeof(MimeGpuTextureCreate));
    c->id = id;
    c->type = MTL_TEX_2D;
    c->format = 70;
    c->width = c->height = c->depth = c->levels = c->samples = 1;
    c->usage = MIME_GPU_USAGE_SAMPLED;
    c->swizzle = SWIZZLE(SW_R, SW_G, SW_B, SW_A);
    MimeGpuTextureCopy *u = gl_emit(MIME_GPU_TEXTURE_UPLOAD, sizeof(MimeGpuTextureCopy));
    u->id = id;
    u->width = u->height = u->depth = 1;
    u->mem = gl_mem(&mem);
    u->row_bytes = u->image_bytes = 4;
    gl_device_unlock();
    return id;
}

/* ---------------------------------------------------------------- readback */

static BOOL read_pixels(GlContext *ctx, PixelData *dst, uint32_t mtl,
                        GLenum format, GLenum type, MimeGpuTextureCopy copy)
{
  BOOL compressed = !format;
  GlPixelOp op = compressed ? PIXEL_COPY : gl_pixel_op(mtl, format, type);
  uint32_t bpp = compressed ? block_bytes(mtl) : gl_format_bytes(mtl);
  uint32_t columns = compressed ? (copy.width + 3) / 4 : copy.width;
  uint32_t rows = compressed ? (copy.height + 3) / 4 : copy.height;
  uint32_t row = columns * bpp;
  uint64_t image = (uint64_t)row * rows;
  uint64_t total = image * copy.depth;
  BOOL packed = row == dst->stride && image == dst->image;
  GlMem mem;

  gl_device_lock();
  outside_pass(ctx);
  GlBuffer *b = dst->buffer;
  BOOL direct = op == PIXEL_COPY &&
    pixel_copy(dst, bpp, row, rows, copy.depth, &copy.mem);
  if (b) {
    /* A copy buffer can stay in VRAM between a read and an upload.
     * A padded row would also replace pixels outside the rectangle. */
    if (direct && packed && total >= (64u << 10) &&
        !(total & 3) && !(b->storage_flags & GL_MAP_PERSISTENT_BIT) &&
        (b->usage == GL_STREAM_COPY || b->usage == GL_STATIC_COPY ||
         b->usage == GL_DYNAMIC_COPY) &&
        gl_host_has(MIME_GPU_FEATURE_LOCAL_STORAGE)) {
      copy.surface |= MIME_GPU_COPY_LOCAL;
      b->staged = GlDev.resolved + 1;
    }
    else {
      gl_buffer_resolve(b, FALSE);
    }
    gl_buffer_changed(b);
    ctx->dirty |= DIRTY_VERTEX;
  }

  if (direct) {
    b->gpu_write = TRUE;
    copy.row_bytes = (uint32_t)dst->stride;
    copy.image_bytes = (uint32_t)dst->image;
  }
  else {
    if (!gl_heap_alloc(total, &mem)) {
      gl_error(ctx, GL_OUT_OF_MEMORY);
      gl_device_unlock();
      return FALSE;
    }
    copy.mem = gl_mem(&mem);
    copy.row_bytes = row;
    copy.image_bytes = (uint32_t)image;
  }

  if (direct) {
    emit_copy(MIME_GPU_TEXTURE_READ, copy);
    gl_device_unlock();
    return TRUE;
  }

  uint64_t fence;
  uint32_t step = strip_rows(rows, image);
  if (op != PIXEL_CONVERT && packed && !compressed && copy.depth == 1 &&
      step < rows) {
    uint64_t fences[MAX_COPY_STRIPS];
    unsigned count = 0;
    for (uint32_t i = 0; i < rows; i += step) {
      copy.height = rows - i < step ? rows - i : step;
      copy.image_bytes = copy.height * row;
      emit_copy(MIME_GPU_TEXTURE_READ, copy);
      fences[count++] = gl_fence();
      copy.y += copy.height;
      copy.mem.offset += copy.image_bytes;
    }
    fence = fences[count - 1];
    gl_want(fence);
    gl_device_unlock();
    for (unsigned i = 0; i < count; i++) {
      gl_wait(fences[i]);
      uint32_t start = i * step;
      uint32_t n = rows - start < step ? rows - start : step;
      uint32_t offset = start * row;
      gl_copy_bytes(dst->ptr + offset, mem.ptr + offset, n * row, op, FALSE);
    }
    gl_heap_free(&mem, fence);
    return TRUE;
  }

  emit_copy(MIME_GPU_TEXTURE_READ, copy);
  fence = gl_fence();
  gl_device_unlock();
  gl_wait(fence);

  if (op != PIXEL_CONVERT && packed) {
    gl_copy_bytes(dst->ptr, mem.ptr, (SIZE_T)total, op, FALSE);
  }
  else {
    for (uint32_t k = 0; k < copy.depth; k++) {
      for (uint32_t r = 0; r < rows; r++) {
        const uint8_t *src = mem.ptr + k * image + (uint64_t)r * row;
        uint8_t *at = dst->ptr + k * dst->image + r * dst->stride;
        if (op != PIXEL_CONVERT)
          gl_copy_bytes(at, src, row, op, FALSE);
        else if (format == GL_DEPTH_STENCIL && mtl != MTL_S8)
          gl_pack_depth_row(mtl, src, type, at, copy.width);
        else
          gl_pack_row(mtl, src, format, type, at, copy.width);
      }
    }
  }
  gl_heap_free(&mem, fence);
  return TRUE;
}

BOOL gl_texture_read(GlContext *ctx, GlTexture *t, GLint level,
                     GLint x, GLint y, GLint z, GLsizei w, GLsizei h,
                     GLsizei d, GLenum format, GLenum type, GLsizei size,
                     void *pixels)
{
  if ((size < 0 && gl_wave4_formats()) || w < 0 || h < 0 || d < 0) {
    gl_error(ctx, GL_INVALID_VALUE);
    return FALSE;
  }
  if (!t->id || !w || !h || !d)
    return FALSE;

  uint32_t mtl = t->mtl_format;
  BOOL volume = t->target == GL_TEXTURE_3D;
  BOOL layers = volume || t->target == GL_TEXTURE_2D_ARRAY ||
                t->target == GL_TEXTURE_CUBE_MAP_ARRAY ||
                t->target == GL_TEXTURE_CUBE_MAP;
  if (t->target == GL_TEXTURE_1D_ARRAY) {
    z = y;
    d = h;
    y = 0;
    h = 1;
  }
  MimeGpuTextureCopy copy = {
    .id = t->id, .level = level, .x = x, .y = y,
    .width = w, .height = h, .depth = d
  };
  if (volume)
    copy.z = z;
  else
    copy.slice = z;

  PixelData dst;
  if (!format) {
    uint32_t cols = (w + 3u) / 4, rows = (h + 3u) / 4;
    if (!pixel_data(ctx, &dst, pixels, TRUE, cols, rows, d,
                    block_bytes(mtl), PIXEL_BLOCKS))
      return FALSE;
  }
  else {
    GLenum error = gl_pixel_transfer_error(mtl, format, type);
    if (!error && format == GL_DEPTH_STENCIL && (!gl_format_has_stencil(mtl) || mtl == MTL_S8))
      error = GL_INVALID_OPERATION;
    if (error) {
      gl_error(ctx, error);
      return FALSE;
    }
    if (!pixel_data(ctx, &dst, pixels, TRUE, w, h, d,
                    gl_client_pixel_bytes(format, type),
                    layers ? PIXEL_LAYERS : PIXEL_ROWS))
      return FALSE;
  }
  if (!dst.buffer && (size < 0 || dst.size > (uint64_t)size)) {
    gl_error(ctx, GL_INVALID_OPERATION);
    return FALSE;
  }

  PixelPart parts[2];
  unsigned count = pixel_parts(mtl, format, TRUE, parts);
  for (unsigned i = 0; i < count; i++) {
    copy.surface = parts[i].flags;
    if (!transfer_pixels(ctx, nullptr, &dst, parts[i], format, type, copy, volume))
      return FALSE;
  }
  return TRUE;
}

BOOL gl_read_pixels_into(GlContext *ctx, GLint x, GLint y, GLsizei w,
                         GLsizei h, GLenum format, GLenum type, void *pixels)
{
  MimeGpuAttachment src;
  uint32_t mtl, sw, sh, flags = MIME_GPU_COPY_TEXTURE;
  if (format == GL_DEPTH_COMPONENT || format == GL_STENCIL_INDEX || format == GL_DEPTH_STENCIL) {
    if (!gl_read_depth_source(ctx, format, &src, &mtl, &flags, &sw, &sh)) {
      gl_error(ctx, GL_INVALID_OPERATION);
      return TRUE;
    }
  }
  else if (!gl_read_source(ctx, &src, &mtl, &sw, &sh)) {
    return FALSE;
  }
  else if (src.surface) {
    flags = MIME_GPU_COPY_SURFACE;
  }
  GLenum error = gl_pixel_transfer_error(mtl, format, type);
  if (error) {
    gl_error(ctx, error);
    return TRUE;
  }

  GLint x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
  GLint x1 = (int64_t)x + w > sw ? (GLint)sw : x + w;
  GLint y1 = (int64_t)y + h > sh ? (GLint)sh : y + h;
  if (x1 <= x0 || y1 <= y0)
    return TRUE;

  PixelData dst;
  uint32_t bpp = gl_client_pixel_bytes(format, type);
  if (!pixel_data(ctx, &dst, pixels, TRUE, w, h, 1, bpp, PIXEL_ROWS))
    return TRUE;
  dst.ptr += (uint64_t)(y0 - y) * dst.stride + (uint64_t)(x0 - x) * bpp;
  dst.image = (y1 - y0) * dst.stride;
  MimeGpuTextureCopy copy = {
    .id = src.id, .surface = flags, .level = src.level, .slice = src.slice,
    .x = x0, .y = y0, .width = x1 - x0, .height = y1 - y0, .depth = 1
  };
  PixelPart parts[2];
  unsigned count = pixel_parts(mtl, format, TRUE, parts);
  for (unsigned i = 0; i < count; i++) {
    copy.surface = flags | parts[i].flags;
    if (!transfer_pixels(ctx, nullptr, &dst, parts[i], format, type, copy, FALSE))
      return FALSE;
  }
  return TRUE;
}

GLAPI void APIENTRY glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void *pixels)
{
    GL_CONTEXT_OR_RETURN();
    if (w < 0 || h < 0) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!gl_read_pixels_into(ctx, x, y, w, h, format, type, pixels))
        gl_error(ctx, GL_INVALID_FRAMEBUFFER_OPERATION);
}

GLAPI void APIENTRY glGetTexImage(GLenum target, GLint level, GLenum format,
                                  GLenum type, void *pixels)
{
  extern void APIENTRY glGetnTexImage(GLenum, GLint, GLenum, GLenum, GLsizei,
                                     void *);
  glGetnTexImage(target, level, format, type, 0x7fffffff, pixels);
}

/* ---------------------------------------------------------------- bindings and storage of OpenGL 4.4 and 4.5 */

void APIENTRY glTexSubImage3D(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d,
                              GLenum format, GLenum type, const void *pixels);

GLAPI void APIENTRY glBindTextures(GLuint first, GLsizei count, const GLuint *textures)
{
    GL_CONTEXT_OR_RETURN();
    if (count < 0 || first + (GLuint)count > 32) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    for (GLsizei i = 0; textures && i < count; i++)
        if (textures[i] && !gl_texture(ctx, textures[i])) {
            gl_error(ctx, GL_INVALID_OPERATION);
            return;
        }
    for (GLsizei i = 0; i < count; i++) {
        GLuint name = textures ? textures[i] : 0;
        GlTexture *t = gl_texture(ctx, name);
        GLuint *unit = ctx->units[first + (GLuint)i];
        if (!t) {
            for (int s = 0; s < SLOT_COUNT; s++)
                unit[s] = 0;
            continue;
        }
        int s = slot_of(t->target);
        if (s >= 0)
            unit[s] = name;
    }
    ctx->dirty |= DIRTY_TEXTURES;
}

GLAPI void APIENTRY glTexStorage2DMultisample(GLenum target, GLsizei samples, GLenum internal, GLsizei w, GLsizei h,
                                              GLboolean fixed)
{
    GL_CONTEXT_OR_RETURN();
    if (target != GL_TEXTURE_2D_MULTISAMPLE) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (w < 1 || h < 1 || samples < 1) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    GlTexture *t = bound(ctx, target);
    if (t && t->immutable_levels) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    glTexImage2DMultisample(target, samples, internal, w, h, fixed);
    if (t)
        t->immutable_levels = 1;
}

/*
 * fills a region of a level with one pixel through the upload path, with the pixel store of the call and the texture bound
 * on the way: the texture goes into the slot of its target on the active unit, and the old one is put back.
 */
GLAPI void APIENTRY glClearTexSubImage(GLuint texture, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h,
                                       GLsizei d, GLenum format, GLenum type, const void *data)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = gl_texture(ctx, texture);
    if (!t || !t->id || level < 0 || (uint32_t)level >= t->levels || t->compressed) {
        gl_error(ctx, !t || !t->id || t->compressed ? GL_INVALID_OPERATION : GL_INVALID_VALUE);
        return;
    }
    uint32_t pixel = gl_client_pixel_bytes(format, type);
    if (!pixel) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    uint32_t lw = t->width >> level ? t->width >> level : 1, lh = t->height >> level ? t->height >> level : 1;
    uint32_t ld = t->target == GL_TEXTURE_3D ? (t->depth >> level ? t->depth >> level : 1) : t->depth ? t->depth : 1;
    BOOL cube = t->target == GL_TEXTURE_CUBE_MAP;
    if (cube)
        ld = 6;
    if (x < 0 || y < 0 || z < 0 || w < 0 || h < 0 || d < 0 || (uint32_t)(x + w) > lw || (uint32_t)(y + h) > lh ||
        (uint32_t)(z + d) > ld) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!w || !h || !d)
        return;
    uint8_t *pixels = gl_alloc((SIZE_T)pixel * (SIZE_T)w * (SIZE_T)h);
    if (!pixels) {
        gl_error(ctx, GL_OUT_OF_MEMORY);
        return;
    }
    if (data)
        for (SIZE_T i = 0; i < (SIZE_T)w * (SIZE_T)h; i++)
            memcpy(pixels + i * pixel, data, pixel);

    int slot = slot_of(t->target);
    GLuint old = slot >= 0 ? ctx->units[ctx->active_texture][slot] : 0;
    GLuint old_unpack = ctx->pixel_unpack;
    GLint store[7] = {ctx->unpack_alignment, ctx->unpack_row_length, ctx->unpack_skip_rows, ctx->unpack_skip_pixels,
                      ctx->unpack_image_height, ctx->unpack_skip_images, 0};
    ctx->units[ctx->active_texture][slot] = texture;
    ctx->pixel_unpack = 0;
    ctx->unpack_alignment = 1;
    ctx->unpack_row_length = ctx->unpack_skip_rows = ctx->unpack_skip_pixels = 0;
    ctx->unpack_image_height = ctx->unpack_skip_images = 0;
    switch (t->target) {
    case GL_TEXTURE_1D:
        glTexSubImage1D(GL_TEXTURE_1D, level, x, w, format, type, pixels);
        break;
    case GL_TEXTURE_CUBE_MAP:
        for (GLint face = z; face < z + d; face++)
            glTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + (GLenum)face, level, x, y, w, h, format, type, pixels);
        break;
    case GL_TEXTURE_3D:
    case GL_TEXTURE_2D_ARRAY:
        /* the same pixels for every slice: one call for each, as an array's slices sit apart. */
        for (GLint slice = z; slice < z + d; slice++)
            glTexSubImage3D(t->target, level, x, y, slice, w, h, 1, format, type, pixels);
        break;
    default:
        glTexSubImage2D(t->target, level, x, y, w, h, format, type, pixels);
        break;
    }
    ctx->unpack_alignment = store[0];
    ctx->unpack_row_length = store[1];
    ctx->unpack_skip_rows = store[2];
    ctx->unpack_skip_pixels = store[3];
    ctx->unpack_image_height = store[4];
    ctx->unpack_skip_images = store[5];
    ctx->pixel_unpack = old_unpack;
    ctx->units[ctx->active_texture][slot] = old;
    gl_free(pixels);
}

GLAPI void APIENTRY glClearTexImage(GLuint texture, GLint level, GLenum format, GLenum type, const void *data)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = gl_texture(ctx, texture);
    if (!t || !t->id || level < 0 || (uint32_t)level >= t->levels) {
        gl_error(ctx, !t || !t->id ? GL_INVALID_OPERATION : GL_INVALID_VALUE);
        return;
    }
    GLsizei w = (GLsizei)(t->width >> level ? t->width >> level : 1);
    GLsizei h = (GLsizei)(t->height >> level ? t->height >> level : 1);
    GLsizei d = t->target == GL_TEXTURE_CUBE_MAP ? 6
                : t->target == GL_TEXTURE_3D     ? (GLsizei)(t->depth >> level ? t->depth >> level : 1)
                                                 : (GLsizei)t->depth;
    glClearTexSubImage(texture, level, 0, 0, 0, w, h, d, format, type, data);
}

/* ---------------------------------------------------------------- the rest of OpenGL 1.2 to 3.2 textures */

/* the blocks of a compressed image into a level, a slice or z plane at a time. */
static void compressed_image(GlContext *ctx, GlTexture *t, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h,
                             GLsizei d, GLsizei size, const void *data)
{
    uint32_t bx = ((uint32_t)w + 3) / 4, by = ((uint32_t)h + 3) / 4;
    uint32_t layer = bx * by * block_bytes(t->mtl_format);
    if (!d || (uint64_t)size < (uint64_t)layer * (uint64_t)d) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!data && !ctx->pixel_unpack)
        return;
    for (GLsizei k = 0; k < d; k++) {
        ULONG_PTR offset = (ULONG_PTR)data + (ULONG_PTR)k * layer;
        const uint8_t *src = (const uint8_t *)offset;
        if (t->target == GL_TEXTURE_3D)
            upload_compressed(ctx, t, level, 0, x, y, (uint32_t)(z + k), (uint32_t)w, (uint32_t)h, (GLsizei)layer, src);
        else
            upload_compressed(ctx, t, level, (uint32_t)(z + k), x, y, 0, (uint32_t)w, (uint32_t)h, (GLsizei)layer, src);
    }
}

GLAPI void APIENTRY glCompressedTexImage3D(GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h, GLsizei d,
                                           GLint border, GLsizei size, const void *data)
{
    GL_CONTEXT_OR_RETURN();
    if (target == GL_PROXY_TEXTURE_3D || target == GL_PROXY_TEXTURE_2D_ARRAY ||
        target == GL_PROXY_TEXTURE_CUBE_MAP_ARRAY) {
        define_proxy(ctx, target, level, internal, 0, 0, w, h, d, 1, border, TRUE);
        return;
    }
    GlTexture *t = bound(ctx, target);
    if (!t || w < 0 || h < 0 || d < 0 || border) {
        gl_error(ctx, t ? GL_INVALID_VALUE : GL_INVALID_OPERATION);
        return;
    }
    if (target != GL_TEXTURE_3D && target != GL_TEXTURE_2D_ARRAY && target != GL_TEXTURE_CUBE_MAP_ARRAY) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (!define(ctx, t, level, internal, 0, 0, (uint32_t)w, (uint32_t)h, (uint32_t)d) || !t->compressed) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    compressed_image(ctx, t, level, 0, 0, 0, w, h, d, size, data);
}

GLAPI void APIENTRY glCompressedTexSubImage3D(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h,
                                              GLsizei d, GLenum format, GLsizei size, const void *data)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    if (!t || !t->id) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (!t->compressed || w < 0 || h < 0 || d < 0 || x < 0 || y < 0 || z < 0) {
        gl_error(ctx, t->compressed ? GL_INVALID_VALUE : GL_INVALID_OPERATION);
        return;
    }
    compressed_image(ctx, t, level, x, y, z, w, h, d, size, data);
}

GLAPI void APIENTRY glCompressedTexImage1D(GLenum target, GLint level, GLenum internal, GLsizei w, GLint border,
                                           GLsizei size, const void *data)
{
    GL_CONTEXT_OR_RETURN();
    if (target == GL_PROXY_TEXTURE_1D) {
        define_proxy(ctx, target, level, internal, 0, 0, w, 1, 1, 1, border, TRUE);
        return;
    }
    GlTexture *t = bound(ctx, target);
    if (!t || target != GL_TEXTURE_1D || w < 0 || border) {
        gl_error(ctx, t && target == GL_TEXTURE_1D ? GL_INVALID_VALUE : GL_INVALID_ENUM);
        return;
    }
    if (!define(ctx, t, level, internal, 0, 0, (uint32_t)w, 1, 1) || !t->compressed) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    compressed_image(ctx, t, level, 0, 0, 0, w, 1, 1, size, data);
}

GLAPI void APIENTRY glCompressedTexSubImage1D(GLenum target, GLint level, GLint x, GLsizei w, GLenum format, GLsizei size,
                                              const void *data)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    if (!t || !t->id || target != GL_TEXTURE_1D || !t->compressed) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    compressed_image(ctx, t, level, x, 0, 0, w, 1, 1, size, data);
}

GLAPI void APIENTRY glGetCompressedTexImage(GLenum target, GLint level,
                                            void *image)
{
  extern void APIENTRY glGetnCompressedTexImage(GLenum, GLint, GLsizei, void *);
  glGetnCompressedTexImage(target, level, 0x7fffffff, image);
}

GLAPI void APIENTRY glCopyTexSubImage3D(GLenum target, GLint level, GLint dx, GLint dy, GLint dz, GLint x, GLint y, GLsizei w,
                                        GLsizei h)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    if (!t || !t->id) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (dx < 0 || dy < 0 || dz < 0 || w < 0 || h < 0 || (uint32_t)dz >= (t->target == GL_TEXTURE_3D ? t->depth >> level : t->depth)) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    gl_texture_copy_sub(ctx, t, level, (uint32_t)dz, dx, dy, x, y, w, h);
}

/* multisample array textures are not made by the hosts. */
GLAPI void APIENTRY glTexImage3DMultisample(GLenum target, GLsizei samples, GLenum internal, GLsizei w, GLsizei h, GLsizei d,
                                            GLboolean fixed)
{
    GL_CONTEXT_OR_RETURN();
    gl_error(ctx, GL_INVALID_ENUM);
}

GLAPI void APIENTRY glTexStorage3DMultisample(GLenum target, GLsizei samples, GLenum internal, GLsizei w, GLsizei h,
                                              GLsizei d, GLboolean fixed)
{
    GL_CONTEXT_OR_RETURN();
    gl_error(ctx, GL_INVALID_ENUM);
}

/* ---------------------------------------------------------------- integer texture parameters */

GLAPI void APIENTRY glTexParameterIiv(GLenum target, GLenum pname, const GLint *params)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    if (!t) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    GLfloat v[4] = {(GLfloat)params[0]};
    if (pname == GL_TEXTURE_BORDER_COLOR || pname == GL_TEXTURE_SWIZZLE_RGBA)
        for (int i = 0; i < 4; i++)
            v[i] = (GLfloat)params[i];
    tex_parameter(ctx, t, pname, v);
}

GLAPI void APIENTRY glTexParameterIuiv(GLenum target, GLenum pname, const GLuint *params)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    if (!t) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    GLfloat v[4] = {(GLfloat)params[0]};
    if (pname == GL_TEXTURE_BORDER_COLOR || pname == GL_TEXTURE_SWIZZLE_RGBA)
        for (int i = 0; i < 4; i++)
            v[i] = (GLfloat)params[i];
    tex_parameter(ctx, t, pname, v);
}

GLAPI void APIENTRY glGetTexParameterIiv(GLenum target, GLenum pname, GLint *params)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    if (t && pname == GL_TEXTURE_BORDER_COLOR) {
        for (int i = 0; i < 4; i++)
            params[i] = sampler_integer(t->sampler.border[i]);
        return;
    }
    glGetTexParameteriv(target, pname, params);
}

GLAPI void APIENTRY glGetTexParameterIuiv(GLenum target, GLenum pname, GLuint *params)
{
    GL_CONTEXT_OR_RETURN();
    GlTexture *t = bound(ctx, target);
    if (t && pname == GL_TEXTURE_BORDER_COLOR) {
        for (int i = 0; i < 4; i++)
            params[i] = !(t->sampler.border[i] > 0) ? 0 :
                        (double)t->sampler.border[i] >= UINT32_MAX ? UINT32_MAX : (GLuint)t->sampler.border[i];
        return;
    }
    GLint v[4] = {};
    glGetTexParameteriv(target, pname, v);
    int count = pname == GL_TEXTURE_SWIZZLE_RGBA ? 4 : 1;
    for (int i = 0; i < count; i++)
        params[i] = (GLuint)v[i];
}
