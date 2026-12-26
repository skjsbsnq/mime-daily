/*
 * framebuffers, renderbuffers and render passes.
 *
 * GL has no passes: one starts when a draw or clear reaches a target and lasts until the target changes or something
 * must run outside it, like a copy or a readback. a clear issued before anything is drawn becomes the pass's load
 * action, which costs nothing; a clear in the middle of a pass draws through the scissor.
 */
#include "opengl32.h"

GlFramebuffer *gl_framebuffer(GlContext *ctx, GLuint name)
{
    void *f = gl_name_get(&ctx->fbos, name);
    return f == GL_RESERVED ? nullptr : f;
}

GlRenderbuffer *gl_renderbuffer(GlContext *ctx, GLuint name)
{
    void *r = gl_name_get(&ctx->shared->renderbuffers, name);
    return r == GL_RESERVED ? nullptr : r;
}

/* the context whose state the host holds; another one starts from nothing. */
void gl_take_channel(GlContext *ctx)
{
    if (GlDev.owner == ctx)
        return;
    GlContext *old = GlDev.owner;
    if (old) {
        old->pass_open = FALSE;
        old->dirty = DIRTY_ALL;
        gl_invalidate_bindings(old);
    }
    GlDev.owner = ctx;
    ctx->pass_open = FALSE;
    ctx->dirty = DIRTY_ALL;
    gl_invalidate_bindings(ctx);
}

/* ---------------------------------------------------------------- renderbuffers */

GLAPI void APIENTRY glGenRenderbuffers(GLsizei n, GLuint *names)
{
    GL_CONTEXT_OR_RETURN();
    for (GLsizei i = 0; i < n; i++)
        names[i] = gl_name_new(&ctx->shared->renderbuffers);
}

GLAPI void APIENTRY glBindRenderbuffer(GLenum target, GLuint name)
{
    GL_CONTEXT_OR_RETURN();
    if (name && !gl_renderbuffer(ctx, name)) {
        GlRenderbuffer *r = gl_alloc(sizeof(GlRenderbuffer));
        if (!r)
            return;
        r->name = name;
        gl_name_set(&ctx->shared->renderbuffers, name, r);
    }
    ctx->renderbuffer = name;
}

GLAPI void APIENTRY glDeleteRenderbuffers(GLsizei n, const GLuint *names)
{
    GL_CONTEXT_OR_RETURN();
    for (GLsizei i = 0; i < n; i++) {
        void *o = gl_name_get(&ctx->shared->renderbuffers, names[i]);
        if (!o)
            continue;
        if (o != GL_RESERVED) {
            GlRenderbuffer *r = o;
            if (r->id) {
                gl_device_lock();
                MimeGpuObject *d = gl_emit(MIME_GPU_TEXTURE_DESTROY, sizeof(MimeGpuObject));
                d->id = r->id;
                gl_device_unlock();
                gl_free_id(ID_TEXTURE, r->id);
            }
            gl_free(r);
        }
        gl_name_set(&ctx->shared->renderbuffers, names[i], nullptr);
        if (ctx->renderbuffer == names[i])
            ctx->renderbuffer = 0;
    }
}

GLAPI GLboolean APIENTRY glIsRenderbuffer(GLuint name)
{
    GL_CONTEXT_OR_RETURN(GL_FALSE);
    return gl_renderbuffer(ctx, name) ? GL_TRUE : GL_FALSE;
}

GLAPI void APIENTRY glRenderbufferStorageMultisample(GLenum target, GLsizei samples, GLenum internal, GLsizei w,
                                                     GLsizei h)
{
    GL_CONTEXT_OR_RETURN();
    GlRenderbuffer *r = gl_renderbuffer(ctx, ctx->renderbuffer);
    if (!r) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    uint32_t swizzle;
    BOOL compressed;
    uint32_t mtl = gl_mtl_format(internal, GL_RGBA, GL_UNSIGNED_BYTE, &swizzle, &compressed);
    if (!mtl || compressed) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    uint32_t s = samples <= 1 ? 1 : samples <= 2 ? 2 : 4;
    if (r->id && (!gl_wave4_formats() || r->internal_format == internal) && r->mtl_format == mtl && r->width == (uint32_t)w && r->height == (uint32_t)h && r->samples == s)
        return;
    gl_device_lock();
    if (r->id) {
        MimeGpuObject *d = gl_emit(MIME_GPU_TEXTURE_DESTROY, sizeof(MimeGpuObject));
        d->id = r->id;
    } else {
        r->id = gl_new_id(ID_TEXTURE);
    }
    MimeGpuTextureCreate *c = gl_emit(MIME_GPU_TEXTURE_CREATE, sizeof(MimeGpuTextureCreate));
    c->swizzle = 0x05040302;
    c->id = r->id;
    c->type = s > 1 ? 4 : 2;
    c->format = mtl;
    c->width = (uint32_t)w ? (uint32_t)w : 1;
    c->height = (uint32_t)h ? (uint32_t)h : 1;
    c->depth = c->levels = 1;
    c->samples = s;
    c->usage = MIME_GPU_USAGE_TARGET | MIME_GPU_USAGE_SAMPLED;
    gl_device_unlock();
    r->internal_format = internal;
    r->mtl_format = mtl;
    r->width = (uint32_t)w;
    r->height = (uint32_t)h;
    r->samples = s;
    r->invalidated = 0;
    if (ctx->target_owner)
        ctx->target_serial = ~0u;
}

GLAPI void APIENTRY glRenderbufferStorage(GLenum target, GLenum internal, GLsizei w, GLsizei h)
{
    glRenderbufferStorageMultisample(target, 0, internal, w, h);
}

GLAPI void APIENTRY glGetRenderbufferParameteriv(GLenum target, GLenum pname, GLint *params)
{
    GL_CONTEXT_OR_RETURN();
    GlRenderbuffer *r = gl_renderbuffer(ctx, ctx->renderbuffer);
    if (!r) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    switch (pname) {
    case GL_RENDERBUFFER_WIDTH:
        *params = (GLint)r->width;
        break;
    case GL_RENDERBUFFER_HEIGHT:
        *params = (GLint)r->height;
        break;
    case GL_RENDERBUFFER_INTERNAL_FORMAT:
        *params = (GLint)r->internal_format;
        break;
    case GL_RENDERBUFFER_SAMPLES:
        *params = r->samples > 1 ? (GLint)r->samples : 0;
        break;
    case GL_RENDERBUFFER_RED_SIZE:
        *params = gl_wave4_formats() ? gl_format_size(r->internal_format, GL_TEXTURE_RED_SIZE) : 8;
        break;
    case GL_RENDERBUFFER_GREEN_SIZE:
        *params = gl_wave4_formats() ? gl_format_size(r->internal_format, GL_TEXTURE_GREEN_SIZE) : 8;
        break;
    case GL_RENDERBUFFER_BLUE_SIZE:
        *params = gl_wave4_formats() ? gl_format_size(r->internal_format, GL_TEXTURE_BLUE_SIZE) : 8;
        break;
    case GL_RENDERBUFFER_ALPHA_SIZE:
        *params = gl_wave4_formats() ? gl_format_size(r->internal_format, GL_TEXTURE_ALPHA_SIZE) : 8;
        break;
    case GL_RENDERBUFFER_DEPTH_SIZE:
        *params = gl_wave4_formats() ? gl_format_size(r->internal_format, GL_TEXTURE_DEPTH_SIZE) : 8;
        break;
    case GL_RENDERBUFFER_STENCIL_SIZE:
        *params = gl_wave4_formats() ? gl_format_size(r->internal_format, GL_TEXTURE_STENCIL_SIZE) : 8;
        break;
    default:
        if (gl_wave4_formats())
            gl_error(ctx, GL_INVALID_ENUM);
        else
            *params = 8;
        break;
    }
}

/* ---------------------------------------------------------------- framebuffers */

GLAPI void APIENTRY glGenFramebuffers(GLsizei n, GLuint *names)
{
    GL_CONTEXT_OR_RETURN();
    for (GLsizei i = 0; i < n; i++)
        names[i] = gl_name_new(&ctx->fbos);
}

static GlFramebuffer *make(GlContext *ctx, GLuint name)
{
    GlFramebuffer *f = gl_framebuffer(ctx, name);
    if (f)
        return f;
    f = gl_alloc(sizeof(GlFramebuffer));
    if (!f)
        return nullptr;
    f->name = name;
    f->draw_buffers[0] = GL_COLOR_ATTACHMENT0;
    f->read_buffer = GL_COLOR_ATTACHMENT0;
    gl_name_set(&ctx->fbos, name, f);
    return f;
}

GLAPI void APIENTRY glBindFramebuffer(GLenum target, GLuint name)
{
    GL_CONTEXT_OR_RETURN();
    if (name && !make(ctx, name)) {
        gl_error(ctx, GL_OUT_OF_MEMORY);
        return;
    }
    if (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER) {
        if (ctx->draw_fbo != name) {
            ctx->draw_fbo = name;
            ctx->dirty |= DIRTY_TARGET | DIRTY_SCISSOR | DIRTY_VIEWPORT;
        }
    }
    if (target == GL_FRAMEBUFFER || target == GL_READ_FRAMEBUFFER)
        ctx->read_fbo = name;
}

GLAPI void APIENTRY glDeleteFramebuffers(GLsizei n, const GLuint *names)
{
    GL_CONTEXT_OR_RETURN();
    for (GLsizei i = 0; i < n; i++) {
        void *o = gl_name_get(&ctx->fbos, names[i]);
        if (!o)
            continue;
        if (o != GL_RESERVED) {
            if (ctx->target_owner == o || ctx->pending_clear.owner == o) {
                gl_device_lock();
                gl_flush_clears(ctx);
                if (ctx->target_owner == o) {
                    gl_end_pass(ctx);
                    ctx->target_owner = nullptr;
                }
                gl_device_unlock();
            }
            gl_free(o);
        }
        gl_name_set(&ctx->fbos, names[i], nullptr);
        if (ctx->draw_fbo == names[i])
            ctx->draw_fbo = 0;
        if (ctx->read_fbo == names[i])
            ctx->read_fbo = 0;
    }
    ctx->dirty |= DIRTY_TARGET;
}

GLAPI GLboolean APIENTRY glIsFramebuffer(GLuint name)
{
    GL_CONTEXT_OR_RETURN(GL_FALSE);
    return gl_framebuffer(ctx, name) ? GL_TRUE : GL_FALSE;
}

static GlFramebuffer *bound_fb(GlContext *ctx, GLenum target)
{
    GLuint name = target == GL_READ_FRAMEBUFFER ? ctx->read_fbo : ctx->draw_fbo;
    return name ? gl_framebuffer(ctx, name) : nullptr;
}

static GlAttachment *attachment(GlFramebuffer *f, GLenum point, GlAttachment **second)
{
    *second = nullptr;
    if (point >= GL_COLOR_ATTACHMENT0 && point < GL_COLOR_ATTACHMENT0 + MIME_GPU_MAX_COLORS)
        return &f->color[point - GL_COLOR_ATTACHMENT0];
    if (point == GL_DEPTH_ATTACHMENT)
        return &f->depth;
    if (point == GL_STENCIL_ATTACHMENT)
        return &f->stencil;
    if (point == GL_DEPTH_STENCIL_ATTACHMENT) {
        *second = &f->stencil;
        return &f->depth;
    }
    return nullptr;
}

static void set_attachment(GlContext *ctx, GLenum target, GLenum point, int type, GLuint name, GLint level,
                           GLint layer)
{
    GlFramebuffer *f = bound_fb(ctx, target);
    GlAttachment *second;
    GlAttachment *a = f ? attachment(f, point, &second) : nullptr;
    if (!a) {
        gl_error(ctx, f ? GL_INVALID_ENUM : GL_INVALID_OPERATION);
        return;
    }
    GlAttachment v = {name ? type : ATTACH_NONE, name, level, layer};
    *a = v;
    if (second)
        *second = v;
    f->serial++;
    ctx->dirty |= DIRTY_TARGET;
}

GLAPI void APIENTRY glFramebufferTexture2D(GLenum target, GLenum point, GLenum textarget, GLuint texture, GLint level)
{
    GL_CONTEXT_OR_RETURN();
    GLint layer = textarget >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && textarget <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z
                      ? (GLint)(textarget - GL_TEXTURE_CUBE_MAP_POSITIVE_X)
                      : 0;
    set_attachment(ctx, target, point, ATTACH_TEXTURE, texture, level, layer);
}

GLAPI void APIENTRY glFramebufferTexture(GLenum target, GLenum point, GLuint texture, GLint level)
{
    GL_CONTEXT_OR_RETURN();
    set_attachment(ctx, target, point, ATTACH_TEXTURE, texture, level, 0);
}

GLAPI void APIENTRY glFramebufferTexture1D(GLenum target, GLenum point, GLenum textarget, GLuint texture, GLint level)
{
    GL_CONTEXT_OR_RETURN();
    set_attachment(ctx, target, point, ATTACH_TEXTURE, texture, level, 0);
}

GLAPI void APIENTRY glFramebufferTexture3D(GLenum target, GLenum point, GLenum textarget, GLuint texture, GLint level,
                                           GLint zoffset)
{
    GL_CONTEXT_OR_RETURN();
    set_attachment(ctx, target, point, ATTACH_TEXTURE, texture, level, zoffset);
}

GLAPI void APIENTRY glFramebufferTextureLayer(GLenum target, GLenum point, GLuint texture, GLint level, GLint layer)
{
    GL_CONTEXT_OR_RETURN();
    set_attachment(ctx, target, point, ATTACH_TEXTURE, texture, level, layer);
}

GLAPI void APIENTRY glFramebufferRenderbuffer(GLenum target, GLenum point, GLenum rbtarget, GLuint rb)
{
    GL_CONTEXT_OR_RETURN();
    set_attachment(ctx, target, point, ATTACH_RENDERBUFFER, rb, 0, 0);
}

/* fills a pass attachment from a framebuffer attachment; FALSE when it has no image. */
static BOOL resolve_attachment(GlContext *ctx, const GlAttachment *a, MimeGpuAttachment *out, uint16_t *format,
                               uint32_t *w, uint32_t *h, uint32_t *samples)
{
    memset(out, 0, sizeof(*out));
    if (a->type == ATTACH_TEXTURE) {
        GlTexture *t = gl_texture(ctx, a->name);
        if (!t || !t->id || (uint32_t)a->level >= 32)
            return FALSE;
        if (gl_wave4_formats()) {
            if ((uint32_t)a->level >= t->levels)
                return FALSE;
            GlTextureExtent extent = gl_texture_extent(t, a->level);
            uint32_t layers = t->target == GL_TEXTURE_1D_ARRAY ? extent.height : extent.depth;
            if ((uint32_t)a->layer >= layers)
                return FALSE;
        }
        out->id = t->id;
        out->level = (uint32_t)a->level;
        out->slice = (uint32_t)a->layer;
        *format = (uint16_t)t->mtl_format;
        *w = t->width >> a->level ? t->width >> a->level : 1;
        *h = t->height >> a->level ? t->height >> a->level : 1;
        if (t->target == GL_TEXTURE_1D_ARRAY && gl_wave4_formats())
            *h = 1;
        *samples = t->samples ? t->samples : 1;
        return TRUE;
    }
    if (a->type == ATTACH_RENDERBUFFER) {
        GlRenderbuffer *r = gl_renderbuffer(ctx, a->name);
        if (!r || !r->id)
            return FALSE;
        out->id = r->id;
        *format = (uint16_t)r->mtl_format;
        *w = r->width;
        *h = r->height;
        *samples = r->samples;
        return TRUE;
    }
    return FALSE;
}

/* the attachments draws or reads go to, with their formats and the smallest size. */
void gl_resolve_target(GlContext *ctx, BOOL draw, GlTarget *t, const void **owner, uint32_t *serial)
{
    memset(t, 0, sizeof(*t));
    GLuint name = draw ? ctx->draw_fbo : ctx->read_fbo;
    GlFramebuffer *f = name ? gl_framebuffer(ctx, name) : nullptr;
    if (!f) {
        GlSurface *s = ctx->surface;
        *owner = s;
        *serial = 0;
        if (!s)
            return;
        t->color[0].id = s->id;
        t->color[0].surface = 1;
        t->color_format[0] = 80;
        if (s->depth_format) {
            t->depth.id = s->id;
            t->depth.surface = 1;
            t->depth_format = (uint16_t)s->depth_format;
        }
        if (s->stencil_format) {
            t->stencil.id = s->id;
            t->stencil.surface = 1;
            t->stencil_format = (uint16_t)s->stencil_format;
        }
        t->width = s->info.Width ? s->info.Width : 1;
        t->height = s->info.Height ? s->info.Height : 1;
        t->samples = 1;
        t->valid = TRUE;
        return;
    }
    *owner = f;
    *serial = f->serial;
    uint32_t w = 0xFFFFFFFF, h = 0xFFFFFFFF, samples = 1;
    BOOL any = FALSE;
    for (int i = 0; i < MIME_GPU_MAX_COLORS; i++) {
        GLenum db = f->draw_buffers[i];
        if (db < GL_COLOR_ATTACHMENT0 || db >= GL_COLOR_ATTACHMENT0 + MIME_GPU_MAX_COLORS)
            continue;
        uint32_t aw, ah, as;
        if (resolve_attachment(ctx, &f->color[db - GL_COLOR_ATTACHMENT0], &t->color[i], &t->color_format[i], &aw, &ah,
                               &as)) {
            w = aw < w ? aw : w;
            h = ah < h ? ah : h;
            samples = as;
            any = TRUE;
        }
    }
    uint32_t aw, ah, as;
    if (resolve_attachment(ctx, &f->depth, &t->depth, &t->depth_format, &aw, &ah, &as)) {
        if (!gl_format_is_depth(t->depth_format) || t->depth_format == MTL_S8) {
            memset(&t->depth, 0, sizeof(t->depth));
            t->depth_format = 0;
        } else {
            w = aw < w ? aw : w;
            h = ah < h ? ah : h;
            samples = as;
            any = TRUE;
        }
    }
    if (resolve_attachment(ctx, &f->stencil, &t->stencil, &t->stencil_format, &aw, &ah, &as)) {
        if (!gl_format_has_stencil(t->stencil_format)) {
            memset(&t->stencil, 0, sizeof(t->stencil));
            t->stencil_format = 0;
        } else {
            w = aw < w ? aw : w;
            h = ah < h ? ah : h;
            samples = as;
            any = TRUE;
        }
    }
    t->width = any ? w : 1;
    t->height = any ? h : 1;
    t->samples = samples;
    t->valid = any;
}

GLAPI GLenum APIENTRY glCheckFramebufferStatus(GLenum target)
{
    GL_CONTEXT_OR_RETURN(0);
    GlFramebuffer *f = bound_fb(ctx, target);
    if (!f)
        return GL_FRAMEBUFFER_COMPLETE;
    GlTarget t;
    const void *owner;
    uint32_t serial;
    gl_resolve_target(ctx, target != GL_READ_FRAMEBUFFER, &t, &owner, &serial);
    BOOL attached = FALSE;
    for (int i = 0; i < MIME_GPU_MAX_COLORS; i++)
        attached |= f->color[i].type != ATTACH_NONE;
    attached |= f->depth.type != ATTACH_NONE || f->stencil.type != ATTACH_NONE;
    if (!attached)
        return GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT;
    return t.valid ? GL_FRAMEBUFFER_COMPLETE : GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
}

static GLint component(GLenum format, GLenum point, GLenum pname)
{
  switch (pname) {
    case GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE:
      return gl_format_size(format, GL_TEXTURE_RED_SIZE);
    case GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE:
      return gl_format_size(format, GL_TEXTURE_GREEN_SIZE);
    case GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE:
      return gl_format_size(format, GL_TEXTURE_BLUE_SIZE);
    case GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE:
      return gl_format_size(format, GL_TEXTURE_ALPHA_SIZE);
    case GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE:
      return gl_format_size(format, GL_TEXTURE_DEPTH_SIZE);
    case GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE:
      return gl_format_size(format, GL_TEXTURE_STENCIL_SIZE);
    default:
      if (point == GL_STENCIL_ATTACHMENT)
        return GL_UNSIGNED_INT;
      return gl_format_size(format, point == GL_DEPTH_ATTACHMENT ?
                                      GL_TEXTURE_DEPTH_TYPE :
                                      GL_TEXTURE_RED_TYPE);
  }
}

static GLenum attachment_format(GlContext *ctx, const GlAttachment *a)
{
  if (a->type == ATTACH_TEXTURE) {
    GlTexture *t = gl_texture(ctx, a->name);
    return t ? t->internal_format : 0;
  }
  GlRenderbuffer *r = gl_renderbuffer(ctx, a->name);
  return r ? r->internal_format : 0;
}

GLAPI void APIENTRY glGetFramebufferAttachmentParameteriv(GLenum target, GLenum point, GLenum pname, GLint *params)
{
    GL_CONTEXT_OR_RETURN();
    GlFramebuffer *f = bound_fb(ctx, target);
    if (!f) {
        /* the default framebuffer. */
        switch (pname) {
        case GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE:
            *params = GL_FRAMEBUFFER_DEFAULT;
            break;
        case GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE:
        case GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE:
        case GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE:
            *params = 8;
            break;
        case GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE:
            *params = ctx->pfd.cAlphaBits;
            break;
        case GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE:
            *params = ctx->pfd.cDepthBits;
            break;
        case GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE:
            *params = ctx->pfd.cStencilBits;
            break;
        case GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING:
            *params = GL_LINEAR;
            break;
        default:
            *params = 0;
            break;
        }
        return;
    }
    GlAttachment *second;
    GlAttachment *a = attachment(f, point, &second);
    if (!a) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    switch (pname) {
    case GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE:
        *params = a->type == ATTACH_TEXTURE ? GL_TEXTURE : a->type == ATTACH_RENDERBUFFER ? GL_RENDERBUFFER : GL_NONE;
        break;
    case GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME:
        *params = (GLint)a->name;
        break;
    case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL:
        *params = a->level;
        break;
    case GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LAYER:
        *params = a->layer;
        break;
    case GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING:
        if (gl_wave4_formats() && a->type) {
            GLenum internal = attachment_format(ctx, a);
            *params = internal == GL_SRGB8 || internal == GL_SRGB8_ALPHA8 ||
                      internal == GL_SRGB || internal == GL_SRGB_ALPHA ? GL_SRGB : GL_LINEAR;
        } else {
            *params = GL_LINEAR;
        }
        break;
    case GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE:
    case GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE:
    case GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE:
    case GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE:
    case GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE:
    case GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE:
    case GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE:
        *params = a->type ? (gl_wave4_formats() ? component(attachment_format(ctx, a), point, pname) : 8) : 0;
        break;
    default:
        *params = !gl_wave4_formats() && a->type ? 8 : 0;
        break;
    }
}

GLAPI void APIENTRY glDrawBuffers(GLsizei n, const GLenum *bufs)
{
    GL_CONTEXT_OR_RETURN();
    GlFramebuffer *f = ctx->draw_fbo ? gl_framebuffer(ctx, ctx->draw_fbo) : nullptr;
    if (!f) {
        if (n >= 1)
            ctx->draw_buffer = bufs[0];
        return;
    }
    for (int i = 0; i < MIME_GPU_MAX_COLORS; i++)
        f->draw_buffers[i] = i < n ? bufs[i] : GL_NONE;
    f->serial++;
    ctx->dirty |= DIRTY_TARGET;
}

GLAPI void APIENTRY glDrawBuffer(GLenum buf)
{
    GL_CONTEXT_OR_RETURN();
    GlFramebuffer *f = ctx->draw_fbo ? gl_framebuffer(ctx, ctx->draw_fbo) : nullptr;
    if (f)
        glDrawBuffers(1, &buf);
    else
        ctx->draw_buffer = buf;
}

GLAPI void APIENTRY glReadBuffer(GLenum buf)
{
    GL_CONTEXT_OR_RETURN();
    GlFramebuffer *f = ctx->read_fbo ? gl_framebuffer(ctx, ctx->read_fbo) : nullptr;
    if (f)
        f->read_buffer = buf;
    else
        ctx->read_buffer = buf;
}

BOOL gl_read_source(GlContext *ctx, MimeGpuAttachment *a, uint32_t *format, uint32_t *width, uint32_t *height)
{
    memset(a, 0, sizeof(*a));
    GlFramebuffer *f = ctx->read_fbo ? gl_framebuffer(ctx, ctx->read_fbo) : nullptr;
    if (!f) {
        GlSurface *s = ctx->surface;
        if (!s)
            return FALSE;
        a->id = s->id;
        a->surface = 1;
        *format = 80;
        *width = s->info.Width;
        *height = s->info.Height;
        return TRUE;
    }
    GLenum rb = f->read_buffer;
    if (rb < GL_COLOR_ATTACHMENT0 || rb >= GL_COLOR_ATTACHMENT0 + MIME_GPU_MAX_COLORS)
        return FALSE;
    uint16_t fmt;
    uint32_t samples;
    if (!resolve_attachment(ctx, &f->color[rb - GL_COLOR_ATTACHMENT0], a, &fmt, width, height, &samples))
        return FALSE;
    *format = fmt;
    return TRUE;
}

/*
 * the buffer depth or stencil reads come from, the read framebuffer's or the window's, and the format a copy of it
 * gives: only the depth or the stencil part of a combined format. flags is what the copy names.
 */
BOOL gl_read_depth_source(GlContext *ctx, BOOL stencil, MimeGpuAttachment *a, uint32_t *format, uint32_t *flags,
                          uint32_t *width, uint32_t *height)
{
    memset(a, 0, sizeof(*a));
    GlFramebuffer *f = ctx->read_fbo ? gl_framebuffer(ctx, ctx->read_fbo) : nullptr;
    uint32_t mtl;
    if (!f) {
        GlSurface *s = ctx->surface;
        if (!s || !(stencil ? s->stencil_format : s->depth_format))
            return FALSE;
        a->id = s->id;
        a->surface = gl_wave4_formats();
        mtl = stencil ? s->stencil_format : s->depth_format;
        *flags = MIME_GPU_COPY_SURFACE_DEPTH;
        *width = s->info.Width;
        *height = s->info.Height;
    } else {
        uint16_t fmt;
        uint32_t samples;
        if (!resolve_attachment(ctx, stencil ? &f->stencil : &f->depth, a, &fmt, width, height, &samples) ||
            samples > 1)
            return FALSE;
        mtl = fmt;
        *flags = MIME_GPU_COPY_TEXTURE;
    }
    if (stencil) {
        if (!gl_format_has_stencil(mtl))
            return FALSE;
        if (mtl != MTL_S8)
            *flags |= MIME_GPU_COPY_STENCIL;
        mtl = MTL_S8;
    } else if (!gl_format_is_depth(mtl) || mtl == MTL_S8) {
        return FALSE;
    } else if (!gl_wave4_formats() && mtl == MTL_D32F_S8) {
        mtl = MTL_D32F;
    }
    *format = mtl;
    return TRUE;
}

/* ---------------------------------------------------------------- passes */

void gl_end_pass(GlContext *ctx)
{
    if (!ctx->pass_open || GlDev.owner != ctx)
        return;
    gl_emit(MIME_GPU_PASS_END, sizeof(MimeGpuCmd));
    ctx->pass_open = FALSE;
}

/* the surface must match the window before a frame starts drawing to it. */
static void check_surface(GlContext *ctx)
{
    if (!ctx->draw_fbo && ctx->surface && ctx->dc)
        gl_surface_refresh(ctx->surface, ctx->dc);
}

static void mark_invalid(GlContext *ctx, const GlAttachment *a, uint8_t bit)
{
  if (a->type == ATTACH_TEXTURE) {
    GlTexture *t = gl_texture(ctx, a->name);
    if (!t || !t->id)
      return;
    if (t->invalidated &&
        (t->invalidated_level != a->level || t->invalidated_layer != a->layer))
      t->invalidated = bit;
    else
      t->invalidated |= bit;
    t->invalidated_level = a->level;
    t->invalidated_layer = a->layer;
    t->invalidated_serial = GlDev.image_write_serial;
  }
  else if (a->type == ATTACH_RENDERBUFFER) {
    GlRenderbuffer *r = gl_renderbuffer(ctx, a->name);
    if (!r || !r->id)
      return;
    r->invalidated |= bit;
    r->invalidated_serial = GlDev.image_write_serial;
  }
}

static BOOL consume_invalid(GlContext *ctx, const GlAttachment *a, uint8_t bit)
{
  if (a->type == ATTACH_TEXTURE) {
    GlTexture *t = gl_texture(ctx, a->name);
    if (!t || !(t->invalidated & bit))
      return FALSE;
    if (t->invalidated_level != a->level || t->invalidated_layer != a->layer)
      return FALSE;
    BOOL valid = t->invalidated_serial == GlDev.image_write_serial;
    t->invalidated &= ~bit;
    return valid;
  }
  if (a->type == ATTACH_RENDERBUFFER) {
    GlRenderbuffer *r = gl_renderbuffer(ctx, a->name);
    if (!r || !(r->invalidated & bit))
      return FALSE;
    BOOL valid = r->invalidated_serial == GlDev.image_write_serial;
    r->invalidated &= ~bit;
    return valid;
  }
  return FALSE;
}

static uint32_t attachment_id(GlContext *ctx, const GlAttachment *a)
{
    if (a->type == ATTACH_TEXTURE) {
        GlTexture *t = gl_texture(ctx, a->name);
        return t ? t->id : 0;
    }
    if (a->type == ATTACH_RENDERBUFFER) {
        GlRenderbuffer *r = gl_renderbuffer(ctx, a->name);
        return r ? r->id : 0;
    }
    return 0;
}

static void begin(GlContext *ctx, const GlTarget *t, const void *owner,
                  BOOL surface, BOOL clear_pending)
{
    GlSurface *s = surface ? (GlSurface *)owner : nullptr;
    GlFramebuffer *f = !surface ? (GlFramebuffer *)owner : nullptr;
    BOOL check_f = f && (!clear_pending || f->serial == ctx->pending_clear.serial);
    MimeGpuPass *p = gl_emit(MIME_GPU_PASS_BEGIN, sizeof(MimeGpuPass));
    p->width = t->width;
    p->height = t->height;
    GLbitfield mask = clear_pending ? ctx->pending_clear.mask : 0;
    for (int i = 0; i < MIME_GPU_MAX_COLORS; i++) {
        if (!t->color[i].id)
            continue;
        BOOL invalid = FALSE;
        if (s) {
            invalid = (s->invalidated & GL_INVALID_COLOR) != 0;
            s->invalidated &= ~GL_INVALID_COLOR;
        }
        else if (check_f) {
            GLenum db = f->draw_buffers[i];
            if (db >= GL_COLOR_ATTACHMENT0 &&
                db < GL_COLOR_ATTACHMENT0 + MIME_GPU_MAX_COLORS)
              invalid = consume_invalid(ctx,
                                        &f->color[db - GL_COLOR_ATTACHMENT0],
                                        GL_INVALID_COLOR);
        }
        else if (f && clear_pending && (mask & GL_COLOR_BUFFER_BIT)) {
            for (int j = 0; j < MIME_GPU_MAX_COLORS; j++) {
                if (attachment_id(ctx, &f->color[j]) == t->color[i].id)
                    consume_invalid(ctx, &f->color[j], GL_INVALID_COLOR);
            }
        }
        p->color[i] = t->color[i];
        p->color[i].load = (mask & GL_COLOR_BUFFER_BIT) ? 2 : invalid ? 0 : 1;
        p->color[i].store = 1;
        memcpy(p->clear_color[i], ctx->pending_clear.color, sizeof(p->clear_color[i]));
    }
    if (t->depth.id) {
        BOOL invalid = FALSE;
        if (s) {
            invalid = (s->invalidated & GL_INVALID_DEPTH) != 0;
            s->invalidated &= ~GL_INVALID_DEPTH;
        }
        else if (check_f) {
            invalid = consume_invalid(ctx, &f->depth, GL_INVALID_DEPTH);
        }
        else if (f && clear_pending && (mask & GL_DEPTH_BUFFER_BIT) &&
                 attachment_id(ctx, &f->depth) == t->depth.id) {
            consume_invalid(ctx, &f->depth, GL_INVALID_DEPTH);
        }
        p->depth = t->depth;
        p->depth.load = (mask & GL_DEPTH_BUFFER_BIT) ? 2 : invalid ? 0 : 1;
        p->depth.store = 1;
    }
    if (t->stencil.id) {
        BOOL invalid = FALSE;
        if (s) {
            invalid = (s->invalidated & GL_INVALID_STENCIL) != 0;
            s->invalidated &= ~GL_INVALID_STENCIL;
        }
        else if (check_f) {
            invalid = consume_invalid(ctx, &f->stencil, GL_INVALID_STENCIL);
        }
        else if (f && clear_pending && (mask & GL_STENCIL_BUFFER_BIT) &&
                 attachment_id(ctx, &f->stencil) == t->stencil.id) {
            consume_invalid(ctx, &f->stencil, GL_INVALID_STENCIL);
        }
        p->stencil = t->stencil;
        p->stencil.load = (mask & GL_STENCIL_BUFFER_BIT) ? 2 : invalid ? 0 : 1;
        p->stencil.store = 1;
    }
    p->clear_depth = ctx->pending_clear.depth;
    p->clear_stencil = (uint32_t)ctx->pending_clear.stencil;
    ctx->pass_open = TRUE;
    ctx->dirty |= DIRTY_TARGET | DIRTY_VIEWPORT | DIRTY_SCISSOR;
}

/* opens a pass on the draw target, using a pending clear of it as the load action. */
void gl_begin_pass(GlContext *ctx)
{
    gl_take_channel(ctx);
    /* A clear of another target has to run before a draw can read it. */
    BOOL open = ctx->pass_open && !ctx->pending_clear.mask;
    if (open && !GlDev.attachments_dirty) {
      if (ctx->draw_fbo) {
        GlFramebuffer *f = gl_framebuffer(ctx, ctx->draw_fbo);
        if (f && f == ctx->target_owner && f->serial == ctx->target_serial)
          return;
      }
      else if (ctx->surface == ctx->target_owner) {
        return;
      }
    }

    const void *owner;
    uint32_t serial;
    GlTarget t;
    if (!ctx->pass_open)
        check_surface(ctx);
    gl_resolve_target(ctx, TRUE, &t, &owner, &serial);
    GlDev.attachments_dirty = FALSE;
    if (open && owner == ctx->target_owner && serial == ctx->target_serial &&
        !memcmp(&t, &ctx->target, sizeof(t)))
        return;
    gl_end_pass(ctx);
    BOOL pending = ctx->pending_clear.mask && ctx->pending_clear.owner == owner &&
                   ctx->pending_clear.serial == serial && !memcmp(&ctx->pending_clear.target, &t, sizeof(t));
    if (ctx->pending_clear.mask && !pending) {
        gl_flush_clears(ctx);
        gl_end_pass(ctx);
    }
    if (!ctx->target.depth_format != !t.depth_format ||
        !ctx->target.stencil_format != !t.stencil_format)
      ctx->dirty |= DIRTY_DEPTH;
    ctx->target = t;
    ctx->target_owner = owner;
    ctx->target_serial = serial;
    if (!t.valid)
        return;
    begin(ctx, &t, owner, !ctx->draw_fbo, pending);
    if (pending) {
        ctx->pending_clear.mask = 0;
        ctx->pending_clear.owner = nullptr;
    }
}

/* runs a clear still waiting for its pass, on the target it was made for. */
void gl_flush_clears(GlContext *ctx)
{
    if (!ctx->pending_clear.mask)
        return;
    gl_take_channel(ctx);
    if (ctx->pass_open)
        gl_end_pass(ctx);
    GlTarget t = ctx->pending_clear.target;
    if (t.valid) {
        const void *owner = ctx->pending_clear.owner;
        if (!ctx->target.depth_format != !t.depth_format ||
            !ctx->target.stencil_format != !t.stencil_format)
          ctx->dirty |= DIRTY_DEPTH;
        begin(ctx, &t, owner, ctx->pending_clear.surface, TRUE);
        GlDev.attachments_dirty = TRUE;
        ctx->target = t;
        ctx->target_owner = owner;
        ctx->target_serial = ctx->pending_clear.serial;
    }
    ctx->pending_clear.mask = 0;
    ctx->pending_clear.owner = nullptr;
}

static BOOL scissor_covers(GlContext *ctx, const GlTarget *t)
{
    return !ctx->scissor_test || (ctx->scissor[0] <= 0 && ctx->scissor[1] <= 0 &&
                                  (int64_t)ctx->scissor[0] + ctx->scissor[2] >= t->width &&
                                  (int64_t)ctx->scissor[1] + ctx->scissor[3] >= t->height);
}

GLAPI void APIENTRY glClear(GLbitfield mask)
{
    GL_CONTEXT_OR_RETURN();
    if (mask & ~(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT | GL_ACCUM_BUFFER_BIT)) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (ctx->st.skip)
        return;
    gl_device_lock();
    gl_take_channel(ctx);
    GlTarget t;
    const void *owner;
    uint32_t serial;
    if (!ctx->pass_open)
        check_surface(ctx);
    gl_resolve_target(ctx, TRUE, &t, &owner, &serial);
    BOOL full_color = ctx->color_mask[0] && ctx->color_mask[1] && ctx->color_mask[2] && ctx->color_mask[3];
    BOOL foldable = scissor_covers(ctx, &t) && (!(mask & GL_COLOR_BUFFER_BIT) || full_color) &&
                    (!(mask & GL_DEPTH_BUFFER_BIT) || ctx->depth_mask) &&
                    (!(mask & GL_STENCIL_BUFFER_BIT) || (ctx->stencil_write_mask[0] & 0xFF) == 0xFF);
    GLbitfield incoming = mask & (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    if (!incoming) {
        gl_device_unlock();
        return;
    }
    BOOL same_target = owner == ctx->target_owner && serial == ctx->target_serial &&
                       !memcmp(&ctx->target, &t, sizeof(t));
    if (foldable && !(ctx->pass_open && same_target)) {
        /* nothing drawn yet: the next pass starts cleared. */
        BOOL pending = ctx->pending_clear.mask && ctx->pending_clear.owner == owner &&
                       ctx->pending_clear.serial == serial &&
                       !memcmp(&ctx->pending_clear.target, &t, sizeof(t));
        if (!pending)
            gl_flush_clears(ctx);
        if (incoming & GL_COLOR_BUFFER_BIT)
            memcpy(ctx->pending_clear.color, ctx->clear_color, sizeof(ctx->clear_color));
        if (incoming & GL_DEPTH_BUFFER_BIT)
            ctx->pending_clear.depth = (GLfloat)ctx->clear_depth;
        if (incoming & GL_STENCIL_BUFFER_BIT)
            ctx->pending_clear.stencil = ctx->clear_stencil;
        ctx->pending_clear.mask |= incoming;
        ctx->pending_clear.owner = owner;
        ctx->pending_clear.surface = !ctx->draw_fbo;
        ctx->pending_clear.serial = serial;
        ctx->pending_clear.target = t;
        gl_device_unlock();
        return;
    }
    gl_begin_pass(ctx);
    if (ctx->pass_open) {
        if (ctx->dirty & DIRTY_SCISSOR) {
            MimeGpuRect *r = gl_emit(MIME_GPU_SET_SCISSOR, sizeof(MimeGpuRect));
            if (ctx->scissor_test) {
                r->x = ctx->scissor[0];
                r->y = ctx->scissor[1];
                r->width = (uint32_t)ctx->scissor[2];
                r->height = (uint32_t)ctx->scissor[3];
            } else {
                r->width = t.width;
                r->height = t.height;
            }
            gl_stage_emit_viewports(ctx, DIRTY_SCISSOR);
            ctx->dirty &= ~DIRTY_SCISSOR;
        }
        MimeGpuClear *c = gl_emit(MIME_GPU_CLEAR, sizeof(MimeGpuClear));
        c->mask = ((mask & GL_COLOR_BUFFER_BIT) ? MIME_GPU_CLEAR_COLOR : 0) |
                  ((mask & GL_DEPTH_BUFFER_BIT) && ctx->depth_mask ? MIME_GPU_CLEAR_DEPTH : 0) |
                  ((mask & GL_STENCIL_BUFFER_BIT) ? MIME_GPU_CLEAR_STENCIL : 0);
        c->color_mask = (ctx->color_mask[0] ? 8u : 0) | (ctx->color_mask[1] ? 4u : 0) | (ctx->color_mask[2] ? 2u : 0) |
                        (ctx->color_mask[3] ? 1u : 0);
        memcpy(c->color, ctx->clear_color, sizeof(c->color));
        c->depth = (float)ctx->clear_depth;
        c->stencil = (uint32_t)ctx->clear_stencil;
        c->stencil_write_mask = ctx->stencil_write_mask[0];
    }
    gl_device_unlock();
}

void APIENTRY glClearNamedFramebufferiv(GLuint framebuffer, GLenum buffer, GLint drawbuffer, const GLint *value);
void APIENTRY glClearNamedFramebufferuiv(GLuint framebuffer, GLenum buffer, GLint drawbuffer, const GLuint *value);
void APIENTRY glClearNamedFramebufferfv(GLuint framebuffer, GLenum buffer, GLint drawbuffer, const GLfloat *value);
void APIENTRY glClearNamedFramebufferfi(GLuint framebuffer, GLenum buffer, GLint drawbuffer, GLfloat depth, GLint stencil);

/* a clear of one buffer of the draw framebuffer: the named forms leave the other draw buffers out. */
GLAPI void APIENTRY glClearBufferiv(GLenum buffer, GLint index, const GLint *value)
{
    GL_CONTEXT_OR_RETURN();
    glClearNamedFramebufferiv(ctx->draw_fbo, buffer, index, value);
}

GLAPI void APIENTRY glClearBufferuiv(GLenum buffer, GLint index, const GLuint *value)
{
    GL_CONTEXT_OR_RETURN();
    glClearNamedFramebufferuiv(ctx->draw_fbo, buffer, index, value);
}

GLAPI void APIENTRY glClearBufferfv(GLenum buffer, GLint index, const GLfloat *value)
{
    GL_CONTEXT_OR_RETURN();
    glClearNamedFramebufferfv(ctx->draw_fbo, buffer, index, value);
}

GLAPI void APIENTRY glClearBufferfi(GLenum buffer, GLint index, GLfloat depth, GLint stencil)
{
    GL_CONTEXT_OR_RETURN();
    glClearNamedFramebufferfi(ctx->draw_fbo, buffer, index, depth, stencil);
}

/* ---------------------------------------------------------------- blits */

/* Mewgenics keeps a fixed 16:9 canvas on a 16:10 monitor and presents it with glBlitFramebuffer from its
 * offscreen target to the default framebuffer. stretch that final destination rectangle over the whole surface
 * so no rows stay black above and below it; only the default target of a fullscreen Mewgenics window is. */
static BOOL current_image_is_mewgenics(void)
{
    static int cached; /* 0 unknown, 1 no, 2 yes. */
    int v = __atomic_load_n(&cached, __ATOMIC_ACQUIRE);
    if (!v) {
        BOOL match = FALSE;
        PPEB peb = NtCurrentPeb();
        PRTL_USER_PROCESS_PARAMETERS pp = peb ? peb->ProcessParameters : nullptr;
        static const WCHAR name[] = L"mewgenics.exe";
        ULONG needed = (ULONG)((sizeof(name) / sizeof(name[0]) - 1) * sizeof(WCHAR));
        if (pp && pp->ImagePathName.Buffer && pp->ImagePathName.Length >= needed) {
            ULONG chars = pp->ImagePathName.Length / sizeof(WCHAR);
            const WCHAR *start = pp->ImagePathName.Buffer, *end = start + chars, *base = end;
            while (base > start && base[-1] != L'\\' && base[-1] != L'/')
                base--;
            if ((SIZE_T)(end - base) == sizeof(name) / sizeof(name[0]) - 1) {
                match = TRUE;
                for (SIZE_T i = 0; i < (SIZE_T)(end - base); i++) {
                    WCHAR ch = base[i];
                    if (ch >= L'A' && ch <= L'Z')
                        ch += L'a' - L'A';
                    if (ch != name[i]) {
                        match = FALSE;
                        break;
                    }
                }
            }
        }
        v = match ? 2 : 1;
        __atomic_store_n(&cached, v, __ATOMIC_RELEASE);
    }
    return v == 2;
}

/* The distances are bounded by UINT32_MAX, including reversed INT_MIN
 * to INT_MAX rectangles. Their product plus half the divisor fits uint64_t. */
static int64_t scaled(uint64_t pixels, uint64_t from, uint64_t to)
{
    return (int64_t)((pixels * to + from / 2) / from);
}

static int64_t scaled_floor(uint64_t pixels, uint64_t from, uint64_t to)
{
    return (int64_t)((pixels * to) / from);
}

static BOOL clip_axis(GLint *s0, GLint *s1, GLint *d0, GLint *d1,
                      uint32_t size, int64_t low, int64_t high)
{
    int64_t a = *s0, b = *s1, c = *d0, d = *d1;
    if (c > d) {
        a = *s1;
        b = *s0;
        c = *d1;
        d = *d0;
    }
    if (a == b || c == d || low >= high || c >= high || d <= low)
        return FALSE;
    int64_t way = a < b ? 1 : -1;
    int64_t from = (b - a) * way, to = d - c;
    if (c < low) {
        a += way * scaled_floor(low - c, to, from);
        c = low;
    }
    if (d > high) {
        b -= way * scaled_floor(d - high, to, from);
        d = high;
    }
    if ((b - a) * way <= 0) {
        /* A fractional one-pixel destination intersection can round both
         * source endpoints to the same texel. Keep one source texel so the
         * host still applies the original scaled operation to that pixel. */
        if (way > 0) {
            if (a >= (int64_t)size)
                a = size - 1;
            b = a + 1;
        } else {
            if (a <= 0)
                a = 1;
            b = a - 1;
        }
    }
    int64_t first = way > 0 ? -a : a - size;
    int64_t last = way > 0 ? b - size : -b;
    if (first >= (b - a) * way || last >= (b - a) * way)
        return FALSE;
    if (first > 0) {
        a += way * first;
        c += scaled(first, from, to);
    }
    if (last > 0) {
        b -= way * last;
        d -= scaled(last, from, to);
    }
    if (c >= d || (b - a) * way <= 0)
        return FALSE;
    *s0 = (GLint)a;
    *s1 = (GLint)b;
    *d0 = (GLint)c;
    *d1 = (GLint)d;
    return TRUE;
}

static BOOL blit_complete(GlContext *ctx, GlFramebuffer *f, GlTarget *target)
{
    if (!f)
        return target->valid;
    uint32_t samples = 0;
    for (unsigned i = 0; i < MIME_GPU_MAX_COLORS + 2; i++) {
        const GlAttachment *a = i < MIME_GPU_MAX_COLORS ? &f->color[i] :
                                i == MIME_GPU_MAX_COLORS ? &f->depth : &f->stencil;
        if (!a->type)
            continue;
        MimeGpuAttachment image;
        uint32_t w, h, n;
        uint16_t format;
        if (!resolve_attachment(ctx, a, &image, &format, &w, &h, &n) || !w || !h ||
            (samples && samples != n) ||
            (i < MIME_GPU_MAX_COLORS && gl_format_is_depth(format)) ||
            (i == MIME_GPU_MAX_COLORS && !target->depth.id) ||
            (i > MIME_GPU_MAX_COLORS && !target->stencil.id))
            return FALSE;
        samples = n;
    }
    target->samples = samples;
    return samples != 0;
}

/* Texture views can also expose the signed and unsigned integer siblings. */
static int integer_color(uint32_t format)
{
    switch (format) {
    case 13: case 23: case 33: case 53: case 63: case 73: case 91: case 103: case 113: case 123:
        return 1;
    case 14: case 24: case 34: case 54: case 64: case 74: case 104: case 114: case 124:
        return -1;
    default:
        return 0;
    }
}

static BOOL same_length(GLint a, GLint b, GLint c, GLint d)
{
    int64_t s = (int64_t)b - a, t = (int64_t)d - c;
    return s == t || s == -t;
}

static void blit_planes(GlContext *ctx, MimeGpuBlit rect, GLbitfield mask, GLenum filter, BOOL stretch)
{
    GlTarget src, dst;
    const void *owner;
    uint32_t serial;
    gl_resolve_target(ctx, FALSE, &src, &owner, &serial);
    gl_resolve_target(ctx, TRUE, &dst, &owner, &serial);
    GlFramebuffer *read = ctx->read_fbo ? gl_framebuffer(ctx, ctx->read_fbo) : nullptr;
    GlFramebuffer *draw = ctx->draw_fbo ? gl_framebuffer(ctx, ctx->draw_fbo) : nullptr;
    if (mask & ~(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (filter != GL_NEAREST && filter != GL_LINEAR) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if ((ctx->read_fbo && !read) || (ctx->draw_fbo && !draw) ||
        !blit_complete(ctx, read, &src) || !blit_complete(ctx, draw, &dst)) {
        gl_error(ctx, GL_INVALID_FRAMEBUFFER_OPERATION);
        return;
    }
    BOOL depth = (mask & GL_DEPTH_BUFFER_BIT) && src.depth.id && dst.depth.id;
    BOOL stencil = (mask & GL_STENCIL_BUFFER_BIT) && src.stencil.id && dst.stencil.id;
    BOOL same_size = same_length(rect.src_x0, rect.src_x1, rect.dst_x0, rect.dst_x1) &&
                     same_length(rect.src_y0, rect.src_y1, rect.dst_y0, rect.dst_y1);
    if ((filter != GL_NEAREST && (mask & (GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT))) ||
        (depth && !gl_same_depth(src.depth_format, dst.depth_format)) ||
        (dst.samples > 1 && src.samples != dst.samples) ||
        (src.samples > 1 && !same_size && !stretch) ||
        (src.samples > 1 && dst.samples == 1 && (depth || stencil) &&
         !gl_host_has(MIME_GPU_FEATURE_DS_RESOLVE))) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }

    /* A fallback to float backing must not erase a logical precision mismatch. */
    if (depth && read && draw) {
        GLenum a = attachment_format(ctx, &read->depth);
        GLenum b = attachment_format(ctx, &draw->depth);
        if (gl_format_size(a, GL_TEXTURE_DEPTH_SIZE) != gl_format_size(b, GL_TEXTURE_DEPTH_SIZE) ||
            gl_format_size(a, GL_TEXTURE_DEPTH_TYPE) != gl_format_size(b, GL_TEXTURE_DEPTH_TYPE)) {
            gl_error(ctx, GL_INVALID_OPERATION);
            return;
        }
    }

    MimeGpuAttachment color = {};
    uint32_t rf = 0, rw = 0, rh = 0;
    BOOL have_color = (mask & GL_COLOR_BUFFER_BIT) && (read || ctx->read_buffer != GL_NONE) &&
                      (draw || ctx->draw_buffer != GL_NONE) && gl_read_source(ctx, &color, &rf, &rw, &rh);
    if (have_color) {
        for (unsigned i = 0; i < MIME_GPU_MAX_COLORS; i++) {
            if (dst.color[i].id &&
                (integer_color(rf) != integer_color(dst.color_format[i]) ||
                 (integer_color(rf) && filter == GL_LINEAR) ||
                 (dst.samples > 1 && rf != dst.color_format[i]))) {
                gl_error(ctx, GL_INVALID_OPERATION);
                return;
            }
        }
    }

    /* Only coalesce identical pairs of subresources, including the surface
     * selector. A separate S8 attachment has its own extent and invalidation. */
    BOOL both = depth && stencil && !memcmp(&src.depth, &src.stencil, sizeof(src.depth)) &&
                !memcmp(&dst.depth, &dst.stencil, sizeof(dst.depth));
    int64_t low[2] = {}, high[2] = {dst.width, dst.height};
    if (ctx->scissor_test) {
        for (int i = 0; i < 2; i++) {
            int64_t end = (int64_t)ctx->scissor[i] + ctx->scissor[i + 2];
            if (ctx->scissor[i] > low[i]) low[i] = ctx->scissor[i];
            if (end < high[i]) high[i] = end;
        }
    }
    MimeGpuBlit plans[MIME_GPU_MAX_COLORS + 2];
    unsigned count = 0;
    for (unsigned i = 0; i < MIME_GPU_MAX_COLORS + 2; i++) {
        MimeGpuBlit b = rect;
        uint32_t w = rw, h = rh;
        if (i < MIME_GPU_MAX_COLORS) {
            if (!have_color || !dst.color[i].id)
                continue;
            b.src = color;
            b.dst = dst.color[i];
            b.mask = MIME_GPU_CLEAR_COLOR;
            b.linear = filter == GL_LINEAR || stretch;
        } else {
            BOOL st = i != MIME_GPU_MAX_COLORS;
            if (st ? !stencil || both : !depth)
                continue;
            b.src = st ? src.stencil : src.depth;
            b.dst = st ? dst.stencil : dst.depth;
            b.mask = st ? MIME_GPU_CLEAR_STENCIL : MIME_GPU_CLEAR_DEPTH;
            if (both)
                b.mask |= MIME_GPU_CLEAR_STENCIL;
            w = src.width;
            h = src.height;
            if (read) {
                uint16_t fmt;
                uint32_t samples;
                if (!resolve_attachment(ctx, st ? &read->stencil : &read->depth,
                                        &b.src, &fmt, &w, &h, &samples))
                    return;
            }
        }
        if (!clip_axis(&b.src_x0, &b.src_x1, &b.dst_x0, &b.dst_x1, w, low[0], high[0]) ||
            !clip_axis(&b.src_y0, &b.src_y1, &b.dst_y0, &b.dst_y1, h, low[1], high[1]))
            continue;
        if (dst.samples > 1 && (b.src_x1 < b.src_x0 || b.src_y1 < b.src_y0 ||
            (b.mask & MIME_GPU_CLEAR_DEPTH && src.depth_format != dst.depth_format) ||
            (b.mask & MIME_GPU_CLEAR_STENCIL && src.stencil_format != dst.stencil_format))) {
            gl_error(ctx, GL_INVALID_OPERATION);
            return;
        }
        plans[count++] = b;
    }
    for (unsigned i = 0; i < count; i++) {
        MimeGpuBlit *cmd = gl_emit(MIME_GPU_BLIT, sizeof(*cmd));
        plans[i].cmd = cmd->cmd;
        *cmd = plans[i];
        uint32_t bits = plans[i].mask;
        if (!draw) {
            if (bits & MIME_GPU_CLEAR_COLOR) ctx->surface->invalidated &= ~GL_INVALID_COLOR;
            if (bits & MIME_GPU_CLEAR_DEPTH) ctx->surface->invalidated &= ~GL_INVALID_DEPTH;
            if (bits & MIME_GPU_CLEAR_STENCIL) ctx->surface->invalidated &= ~GL_INVALID_STENCIL;
        } else {
            if (bits & MIME_GPU_CLEAR_DEPTH) consume_invalid(ctx, &draw->depth, GL_INVALID_DEPTH);
            if (bits & MIME_GPU_CLEAR_STENCIL) consume_invalid(ctx, &draw->stencil, GL_INVALID_STENCIL);
            if (bits & MIME_GPU_CLEAR_COLOR)
                for (unsigned j = 0; j < MIME_GPU_MAX_COLORS; j++) {
                    GLenum db = draw->draw_buffers[j];
                    if (db >= GL_COLOR_ATTACHMENT0 && db < GL_COLOR_ATTACHMENT0 + MIME_GPU_MAX_COLORS &&
                        !memcmp(&plans[i].dst, &dst.color[j], sizeof(plans[i].dst)))
                        consume_invalid(ctx, &draw->color[db - GL_COLOR_ATTACHMENT0], GL_INVALID_COLOR);
                }
        }
    }
}

GLAPI void APIENTRY glBlitFramebuffer(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1,
                                      GLint dy1, GLbitfield mask, GLenum filter)
{
    GL_CONTEXT_OR_RETURN();
    if (ctx->st.skip)
        return;
    gl_device_lock();
    gl_take_channel(ctx);
    gl_flush_clears(ctx);
    gl_end_pass(ctx);
    if ((!ctx->read_fbo || !ctx->draw_fbo) && ctx->surface && ctx->dc)
        gl_surface_refresh(ctx->surface, ctx->dc);
    BOOL stretch = FALSE;
    if ((!gl_wave4_formats() || mask == GL_COLOR_BUFFER_BIT) && !ctx->draw_fbo && ctx->surface && !ctx->surface->memory &&
        (ctx->surface->info.Flags & MIME_GPU_SURFACE_FULLSCREEN) && current_image_is_mewgenics()) {
        ULONG sw = ctx->surface->info.Width, sh = ctx->surface->info.Height;
        int64_t dw = (int64_t)dx1 - dx0, dh = (int64_t)dy1 - dy0;
        int64_t ratio = dw * 9 - dh * 16;
        if (dx0 == 0 && dx1 > 0 && (ULONG)dx1 == sw && dy0 >= 0 && dy1 > dy0 && (ULONG)dy1 <= sh &&
            (ULONG)dh < sh && ratio >= -32 && ratio <= 32) {
            stretch = TRUE;
            dy0 = 0;
            dy1 = (GLint)sh;
        }
    }
    if (gl_wave4_formats()) {
        MimeGpuBlit rect = {
            .src_x0 = sx0, .src_x1 = sx1, .src_y0 = sy0, .src_y1 = sy1,
            .dst_x0 = dx0, .dst_x1 = dx1, .dst_y0 = dy0, .dst_y1 = dy1
        };
        blit_planes(ctx, rect, mask, filter, stretch);
        gl_device_unlock();
        return;
    }
    GlTarget src, dst;
    const void *so, *dow;
    uint32_t ss, ds;
    gl_resolve_target(ctx, FALSE, &src, &so, &ss);
    gl_resolve_target(ctx, TRUE, &dst, &dow, &ds);
    MimeGpuAttachment read;
    uint32_t rf, rw, rh;
    if (!gl_read_source(ctx, &read, &rf, &rw, &rh) && (mask & GL_COLOR_BUFFER_BIT)) {
        gl_device_unlock();
        return;
    }
    if (mask & GL_COLOR_BUFFER_BIT) {
        if (!ctx->draw_fbo && ctx->surface) {
            ctx->surface->invalidated &= ~GL_INVALID_COLOR;
        }
        else if (ctx->draw_fbo) {
            GlFramebuffer *f = gl_framebuffer(ctx, ctx->draw_fbo);
            for (int i = 0; f && i < MIME_GPU_MAX_COLORS; i++) {
                GLenum db = f->draw_buffers[i];
                if (dst.color[i].id && db >= GL_COLOR_ATTACHMENT0 &&
                    db < GL_COLOR_ATTACHMENT0 + MIME_GPU_MAX_COLORS)
                  consume_invalid(ctx, &f->color[db - GL_COLOR_ATTACHMENT0],
                                  GL_INVALID_COLOR);
            }
        }
        for (int i = 0; i < MIME_GPU_MAX_COLORS; i++) {
            if (!dst.color[i].id)
                continue;
            MimeGpuBlit *b = gl_emit(MIME_GPU_BLIT, sizeof(MimeGpuBlit));
            b->src = read;
            b->dst = dst.color[i];
            b->src_x0 = sx0;
            b->src_y0 = sy0;
            b->src_x1 = sx1;
            b->src_y1 = sy1;
            b->dst_x0 = dx0;
            b->dst_y0 = dy0;
            b->dst_x1 = dx1;
            b->dst_y1 = dy1;
            b->mask = MIME_GPU_CLEAR_COLOR;
            b->linear = filter == GL_LINEAR || stretch;
        }
    }
    if ((mask & (GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) && src.depth.id && dst.depth.id) {
        if (!ctx->draw_fbo && ctx->surface) {
            if (mask & GL_DEPTH_BUFFER_BIT)
              ctx->surface->invalidated &= ~GL_INVALID_DEPTH;
            if (mask & GL_STENCIL_BUFFER_BIT)
              ctx->surface->invalidated &= ~GL_INVALID_STENCIL;
        }
        else if (ctx->draw_fbo) {
            GlFramebuffer *f = gl_framebuffer(ctx, ctx->draw_fbo);
            if (f && (mask & GL_DEPTH_BUFFER_BIT))
              consume_invalid(ctx, &f->depth, GL_INVALID_DEPTH);
            if (f && (mask & GL_STENCIL_BUFFER_BIT))
              consume_invalid(ctx, &f->stencil, GL_INVALID_STENCIL);
        }
        MimeGpuBlit *b = gl_emit(MIME_GPU_BLIT, sizeof(MimeGpuBlit));
        b->src = src.depth;
        b->dst = dst.depth;
        b->src_x0 = sx0;
        b->src_y0 = sy0;
        b->src_x1 = sx1;
        b->src_y1 = sy1;
        b->dst_x0 = dx0;
        b->dst_y0 = dy0;
        b->dst_x1 = dx1;
        b->dst_y1 = dy1;
        b->mask = MIME_GPU_CLEAR_DEPTH;
    }
    gl_device_unlock();
}

static void invalidate_framebuffer(GlContext *ctx, GLenum target, GLsizei n,
                                   const GLenum *attachments)
{
  if (target != GL_FRAMEBUFFER && target != GL_DRAW_FRAMEBUFFER &&
      target != GL_READ_FRAMEBUFFER) {
    gl_error(ctx, GL_INVALID_ENUM);
    return;
  }
  if (n < 0 || (n > 0 && !attachments)) {
    gl_error(ctx, GL_INVALID_VALUE);
    return;
  }
  if (!n)
    return;

  GlFramebuffer *f = bound_fb(ctx, target);
  for (GLsizei i = 0; i < n; i++) {
    GLenum a = attachments[i];
    if (f) {
      BOOL color = a >= GL_COLOR_ATTACHMENT0 &&
                   a < GL_COLOR_ATTACHMENT0 + MIME_GPU_MAX_COLORS;
      BOOL ds = a == GL_DEPTH_ATTACHMENT || a == GL_STENCIL_ATTACHMENT ||
                a == GL_DEPTH_STENCIL_ATTACHMENT;
      if (!color && !ds) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
      }
    }
    else {
      BOOL ok = a == GL_COLOR || a == GL_DEPTH || a == GL_STENCIL ||
                a == GL_FRONT_LEFT || a == GL_BACK_LEFT ||
                a == GL_FRONT_RIGHT || a == GL_BACK_RIGHT ||
                a == GL_FRONT || a == GL_BACK;
      if (!ok) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
      }
    }
  }

  const void *owner = f ? (const void *)f : (const void *)ctx->surface;
  if (!owner)
    return;

  if (!f) {
    uint8_t bits = 0;
    for (GLsizei i = 0; i < n; i++) {
      switch (attachments[i]) {
        case GL_DEPTH:
          bits |= GL_INVALID_DEPTH;
          break;
        case GL_STENCIL:
          bits |= GL_INVALID_STENCIL;
          break;
        case GL_FRONT_RIGHT:
        case GL_BACK_RIGHT:
          break;
        default:
          bits |= GL_INVALID_COLOR;
          break;
      }
    }
    if (!bits)
      return;
    if (ctx->pass_open && ctx->target_owner == owner) {
      gl_device_lock();
      gl_end_pass(ctx);
      gl_device_unlock();
    }
    ctx->surface->invalidated |= bits;
    if (ctx->pending_clear.mask && ctx->pending_clear.owner == owner) {
      if (bits & GL_INVALID_COLOR)
        ctx->pending_clear.mask &= ~GL_COLOR_BUFFER_BIT;
      if (bits & GL_INVALID_DEPTH)
        ctx->pending_clear.mask &= ~GL_DEPTH_BUFFER_BIT;
      if (bits & GL_INVALID_STENCIL)
        ctx->pending_clear.mask &= ~GL_STENCIL_BUFFER_BIT;
      if (!ctx->pending_clear.mask)
        ctx->pending_clear.owner = nullptr;
    }
    return;
  }

  if (ctx->pass_open && ctx->target_owner == owner) {
    gl_device_lock();
    gl_end_pass(ctx);
    gl_device_unlock();
  }

  uint32_t color_mask = 0;
  uint8_t ds_bits = 0;
  for (GLsizei i = 0; i < n; i++) {
    GLenum a = attachments[i];
    if (a >= GL_COLOR_ATTACHMENT0 &&
        a < GL_COLOR_ATTACHMENT0 + MIME_GPU_MAX_COLORS) {
      uint32_t idx = (uint32_t)(a - GL_COLOR_ATTACHMENT0);
      mark_invalid(ctx, &f->color[idx], GL_INVALID_COLOR);
      color_mask |= 1u << idx;
    }
    else if (a == GL_DEPTH_ATTACHMENT) {
      mark_invalid(ctx, &f->depth, GL_INVALID_DEPTH);
      ds_bits |= GL_INVALID_DEPTH;
    }
    else if (a == GL_STENCIL_ATTACHMENT) {
      mark_invalid(ctx, &f->stencil, GL_INVALID_STENCIL);
      ds_bits |= GL_INVALID_STENCIL;
    }
    else if (a == GL_DEPTH_STENCIL_ATTACHMENT) {
      mark_invalid(ctx, &f->depth, GL_INVALID_DEPTH);
      mark_invalid(ctx, &f->stencil, GL_INVALID_STENCIL);
      ds_bits |= GL_INVALID_DEPTH | GL_INVALID_STENCIL;
    }
  }

  if (ctx->pending_clear.mask && ctx->pending_clear.owner == f) {
    if (ds_bits & GL_INVALID_DEPTH)
      ctx->pending_clear.mask &= ~GL_DEPTH_BUFFER_BIT;
    if (ds_bits & GL_INVALID_STENCIL)
      ctx->pending_clear.mask &= ~GL_STENCIL_BUFFER_BIT;
    if ((ctx->pending_clear.mask & GL_COLOR_BUFFER_BIT) && color_mask) {
      BOOL all = TRUE;
      for (int i = 0; i < MIME_GPU_MAX_COLORS; i++) {
        if (!ctx->pending_clear.target.color[i].id)
          continue;
        GLenum db = f->draw_buffers[i];
        if (db < GL_COLOR_ATTACHMENT0 ||
            db >= GL_COLOR_ATTACHMENT0 + MIME_GPU_MAX_COLORS ||
            !(color_mask & (1u << (db - GL_COLOR_ATTACHMENT0))))
          all = FALSE;
      }
      if (all)
        ctx->pending_clear.mask &= ~GL_COLOR_BUFFER_BIT;
    }
    if (!ctx->pending_clear.mask)
      ctx->pending_clear.owner = nullptr;
  }
}

GLAPI void APIENTRY glInvalidateFramebuffer(GLenum target, GLsizei n,
                                            const GLenum *attachments)
{
  GL_CONTEXT_OR_RETURN();
  invalidate_framebuffer(ctx, target, n, attachments);
}

GLAPI void APIENTRY glDiscardFramebufferEXT(GLenum target, GLsizei n,
                                            const GLenum *attachments)
{
  GL_CONTEXT_OR_RETURN();
  invalidate_framebuffer(ctx, target, n, attachments);
}
