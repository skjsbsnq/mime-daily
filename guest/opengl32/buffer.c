/*
 * buffer objects live in heap memory the gpu reads in place, so updating a buffer the gpu may still read moves it to
 * new memory instead of waiting. the old memory is reused once the gpu passed the last fence that read it.
 */
#include "opengl32.h"


GlBuffer *gl_buffer(GlContext *ctx, GLuint name)
{
    void *b = gl_name_get(&ctx->shared->buffers, name);
    return b == GL_RESERVED ? nullptr : b;
}

static GLuint *binding_of(GlContext *ctx, GLenum target)
{
    switch (target) {
    case GL_ARRAY_BUFFER:
        return &ctx->array_buffer;
    case GL_ELEMENT_ARRAY_BUFFER:
        return &ctx->vao->element_buffer;
    case GL_PIXEL_PACK_BUFFER:
        return &ctx->pixel_pack;
    case GL_PIXEL_UNPACK_BUFFER:
        return &ctx->pixel_unpack;
    case GL_COPY_READ_BUFFER:
        return &ctx->copy_read;
    case GL_COPY_WRITE_BUFFER:
        return &ctx->copy_write;
    case GL_UNIFORM_BUFFER:
        return &ctx->uniform_buffer;
    case GL_SHADER_STORAGE_BUFFER:
        return gl_host_has(MIME_GPU_FEATURE_COMPUTE) ? &ctx->storage_buffer : nullptr;
    case GL_ATOMIC_COUNTER_BUFFER:
        return gl_host_has(MIME_GPU_FEATURE_COMPUTE) ? &ctx->atomic_buffer : nullptr;
    case GL_TEXTURE_BUFFER:
        return gl_host_has(MIME_GPU_FEATURE_TEXEL_BUFFER) ? &ctx->texture_buffer : nullptr;
    case GL_DISPATCH_INDIRECT_BUFFER:
        return gl_host_has(MIME_GPU_FEATURE_COMPUTE) ? &ctx->dispatch_indirect_buffer : nullptr;
    case GL_DRAW_INDIRECT_BUFFER:
        return &ctx->draw_indirect_buffer;
    case GL_PARAMETER_BUFFER:
        return &ctx->parameter_buffer;
    case GL_TRANSFORM_FEEDBACK_BUFFER:
        return &ctx->st.xfb_buffer;
    default:
        return nullptr;
    }
}

GlBuffer *gl_bound_buffer(GlContext *ctx, GLenum target)
{
    GLuint *b = binding_of(ctx, target);
    return b ? gl_buffer(ctx, *b) : nullptr;
}

GLAPI void APIENTRY glGenBuffers(GLsizei n, GLuint *buffers)
{
    GL_CONTEXT_OR_RETURN();
    for (GLsizei i = 0; i < n; i++)
        buffers[i] = gl_name_new(&ctx->shared->buffers);
}

static GlBuffer *make(GlContext *ctx, GLuint name);

/* Cache promotion excludes small, dynamic and mapped buffers. Check the
 * current VAO directly, including separate bindings and fixed-function arrays. */
static BOOL vertex_source(const GlVertexArray *vao, GLuint name)
{
    if (vao->element_buffer == name)
        return TRUE;
    for (int i = 0; i < MIME_GPU_MAX_ATTRIBS; i++)
        if (vao->attribs[i].buffer == name || vao->bindings[i].buffer == name)
            return TRUE;
    for (int i = 0; i < FF_ARRAYS; i++)
        if (vao->legacy[i].buffer == name)
            return TRUE;
    return FALSE;
}

static void buffer_changed(GlContext *ctx, GlBuffer *b)
{
    /* Always invalidate the shared fence, even for a different context's VAO. */
    gl_buffer_changed(b);
    if (!(ctx->dirty & DIRTY_VERTEX) && vertex_source(ctx->vao, b->name))
        ctx->dirty |= DIRTY_VERTEX;
}

GLAPI void APIENTRY glCreateBuffers(GLsizei n, GLuint *buffers)
{
    GL_CONTEXT_OR_RETURN();
    if (n < 0) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    for (GLsizei i = 0; i < n; i++) {
        buffers[i] = gl_name_new(&ctx->shared->buffers);
        if (!make(ctx, buffers[i]))
            gl_error(ctx, GL_OUT_OF_MEMORY);
    }
}

static GlBuffer *make(GlContext *ctx, GLuint name)
{
    GlBuffer *b = gl_buffer(ctx, name);
    if (!b) {
        b = gl_alloc(sizeof(GlBuffer));
        if (!b)
            return nullptr;
        b->name = name;
        b->usage = GL_STATIC_DRAW;
        b->geometry = 0;
        gl_name_set(&ctx->shared->buffers, name, b);
    }
    return b;
}

/* One full resolve covers every staged buffer on the channel. */
void gl_buffer_resolve(GlBuffer *b, BOOL discard)
{
  if (!b->staged)
    return;

  gl_device_lock();
  if (b->staged > GlDev.resolved) {
    MimeGpuBufferRange *r = gl_emit(MIME_GPU_RESOLVE_STORAGE, sizeof(*r));
    if (discard) {
      r->mem = gl_mem(&b->mem);
      r->size = b->size;
    }
    GlDev.resolve_fence = gl_batch_fence();
    __atomic_store_n(&GlDev.resolved, GlDev.resolved + 1, __ATOMIC_RELEASE);
  }
  if (b->last_use < GlDev.resolve_fence)
    b->last_use = GlDev.resolve_fence;
  if (b->stage_fence < GlDev.resolve_fence)
    b->stage_fence = GlDev.resolve_fence;
  b->staged = 0;
  gl_device_unlock();
}

GLAPI void APIENTRY glDeleteBuffers(GLsizei n, const GLuint *buffers)
{
    GL_CONTEXT_OR_RETURN();
    for (GLsizei i = 0; i < n; i++) {
        GLuint name = buffers[i];
        void *o = gl_name_get(&ctx->shared->buffers, name);
        if (!o)
            continue;
        if (o != GL_RESERVED) {
            GlBuffer *b = o;
            gl_buffer_resolve(b, TRUE);
            gl_buffer_changed(b);
            gl_heap_free(&b->mem, b->last_use);
            gl_free(b);
        }
        gl_name_set(&ctx->shared->buffers, name, nullptr);
        if (ctx->array_buffer == name)
            ctx->array_buffer = 0;
        if (ctx->vao->element_buffer == name)
            ctx->vao->element_buffer = 0;
        if (ctx->pixel_pack == name)
          ctx->pixel_pack = 0;
        if (ctx->pixel_unpack == name)
          ctx->pixel_unpack = 0;
        if (ctx->uniform_buffer == name)
            ctx->uniform_buffer = 0;
        gl_xfb_buffer_deleted(ctx, name);
        if (ctx->storage_buffer == name)
            ctx->storage_buffer = 0;
        if (ctx->atomic_buffer == name)
            ctx->atomic_buffer = 0;
        if (ctx->texture_buffer == name)
            ctx->texture_buffer = 0;
        for (int i = 0; i < MIME_GPU_MAX_ATOMIC_BINDINGS; i++)
            if (ctx->atomic_bindings[i].name == name)
                memset(&ctx->atomic_bindings[i], 0, sizeof(ctx->atomic_bindings[i]));
        if (ctx->dispatch_indirect_buffer == name)
            ctx->dispatch_indirect_buffer = 0;
        if (ctx->draw_indirect_buffer == name)
            ctx->draw_indirect_buffer = 0;
        if (ctx->parameter_buffer == name)
            ctx->parameter_buffer = 0;
        for (int i = 0; i < MIME_GPU_MAX_UNIFORM_BLOCKS; i++)
            if (ctx->uniform_bindings[i].name == name)
                memset(&ctx->uniform_bindings[i], 0, sizeof(ctx->uniform_bindings[i]));
        for (int i = 0; i < MIME_GPU_MAX_STORAGE_BLOCKS; i++)
            if (ctx->storage_bindings[i].name == name)
                memset(&ctx->storage_bindings[i], 0, sizeof(ctx->storage_bindings[i]));
        for (int a = 0; a < MIME_GPU_MAX_ATTRIBS; a++)
            if (ctx->vao->attribs[a].buffer == name)
                ctx->vao->attribs[a].buffer = 0;
    }
    ctx->dirty |= DIRTY_VERTEX;
}

GLAPI GLboolean APIENTRY glIsBuffer(GLuint name)
{
    GL_CONTEXT_OR_RETURN(GL_FALSE);
    return gl_buffer(ctx, name) ? GL_TRUE : GL_FALSE;
}

GLAPI void APIENTRY glBindBuffer(GLenum target, GLuint name)
{
    GL_CONTEXT_OR_RETURN();
    GLuint *b = binding_of(ctx, target);
    if (!b) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (name && !make(ctx, name)) {
        gl_error(ctx, GL_OUT_OF_MEMORY);
        return;
    }
    *b = name;
    if (name && target == GL_PIXEL_PACK_BUFFER)
      gl_buffer_gpu_write(gl_buffer(ctx, name));
    if (target == GL_ELEMENT_ARRAY_BUFFER)
        ctx->dirty |= DIRTY_VERTEX;
}

/* the indexed binding of a target, with the generic binding it also sets, or NULL for a target that has none. */
static GlBufferBinding *indexed_binding(GlContext *ctx, GLenum target, GLuint index, GLuint **generic, GLuint *limit)
{
    switch (target) {
    case GL_UNIFORM_BUFFER:
        *generic = &ctx->uniform_buffer;
        *limit = MIME_GPU_MAX_UNIFORM_BLOCKS;
        return index < MIME_GPU_MAX_UNIFORM_BLOCKS ? &ctx->uniform_bindings[index] : nullptr;
    case GL_SHADER_STORAGE_BUFFER:
        if (!gl_host_has(MIME_GPU_FEATURE_COMPUTE))
            return nullptr;
        *generic = &ctx->storage_buffer;
        *limit = MIME_GPU_MAX_STORAGE_BLOCKS;
        return index < MIME_GPU_MAX_STORAGE_BLOCKS ? &ctx->storage_bindings[index] : nullptr;
    case GL_ATOMIC_COUNTER_BUFFER:
        if (!gl_host_has(MIME_GPU_FEATURE_COMPUTE))
            return nullptr;
        *generic = &ctx->atomic_buffer;
        *limit = MIME_GPU_MAX_ATOMIC_BINDINGS;
        return index < MIME_GPU_MAX_ATOMIC_BINDINGS ? &ctx->atomic_bindings[index] : nullptr;
    default:
        *limit = 0;
        return nullptr;
    }
}

static BOOL bind_indexed(GlContext *ctx, GLenum target, GLuint index, GLuint name, GLintptr offset, GLsizeiptr size,
                         BOOL whole)
{
    GLuint *generic = nullptr, limit = 0;
    GlBufferBinding *slot = indexed_binding(ctx, target, index, &generic, &limit);
    if (!slot) {
        gl_error(ctx, limit ? GL_INVALID_VALUE : GL_INVALID_ENUM);
        return FALSE;
    }
    if (!whole && name && (offset < 0 || size <= 0 || (offset & 255))) {
        gl_error(ctx, GL_INVALID_VALUE);
        return FALSE;
    }
    if (name && !make(ctx, name)) {
        gl_error(ctx, GL_OUT_OF_MEMORY);
        return FALSE;
    }
    *generic = name;
    if (whole)
        *slot = (GlBufferBinding){.name = name, .whole = TRUE};
    else
        *slot = (GlBufferBinding){name, name ? (uint64_t)offset : 0, name ? (uint64_t)size : 0, FALSE};
    return TRUE;
}

GLAPI void APIENTRY glBindBufferBase(GLenum target, GLuint index, GLuint name)
{
    GL_CONTEXT_OR_RETURN();
    if (target == GL_TRANSFORM_FEEDBACK_BUFFER) {
        gl_xfb_bind(ctx, index, name, 0, 0, TRUE);
        return;
    }
    bind_indexed(ctx, target, index, name, 0, 0, TRUE);
}

GLAPI void APIENTRY glBindBufferRange(GLenum target, GLuint index, GLuint name, GLintptr offset, GLsizeiptr size)
{
    GL_CONTEXT_OR_RETURN();
    if (target == GL_TRANSFORM_FEEDBACK_BUFFER) {
        if (name && size <= 0)
            gl_error(ctx, GL_INVALID_VALUE);
        else
            gl_xfb_bind(ctx, index, name, offset, size, FALSE);
        return;
    }
    bind_indexed(ctx, target, index, name, offset, size, FALSE);
}

GLAPI void APIENTRY glBindBuffersBase(GLenum target, GLuint first, GLsizei count, const GLuint *buffers)
{
    GL_CONTEXT_OR_RETURN();
    GLuint *generic, limit;
    if (!indexed_binding(ctx, target, 0, &generic, &limit)) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (count < 0 || first + (GLuint)count > limit) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    for (GLsizei i = 0; i < count; i++)
        if (!bind_indexed(ctx, target, first + (GLuint)i, buffers ? buffers[i] : 0, 0, 0, TRUE))
            return;
}

GLAPI void APIENTRY glBindBuffersRange(GLenum target, GLuint first, GLsizei count, const GLuint *buffers,
                                       const GLintptr *offsets, const GLsizeiptr *sizes)
{
    GL_CONTEXT_OR_RETURN();
    GLuint *generic, limit;
    if (!indexed_binding(ctx, target, 0, &generic, &limit)) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (count < 0 || first + (GLuint)count > limit) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    for (GLsizei i = 0; i < count; i++) {
        GLuint name = buffers ? buffers[i] : 0;
        if (name && (!offsets || !sizes)) {
            gl_error(ctx, GL_INVALID_VALUE);
            return;
        }
        if (!bind_indexed(ctx, target, first + (GLuint)i, name, name ? offsets[i] : 0, name ? sizes[i] : 0, FALSE))
            return;
    }
}

static BOOL in_use(GlBuffer *b)
{
  if (b->staged) {
    if (gl_buffer_staged(b))
      return TRUE;
    gl_device_lock();
    if (b->staged > GlDev.resolved) {
      gl_device_unlock();
      return TRUE;
    }
    if (b->staged) {
      if (b->last_use < GlDev.resolve_fence)
        b->last_use = GlDev.resolve_fence;
      if (b->stage_fence < GlDev.resolve_fence)
        b->stage_fence = GlDev.resolve_fence;
      b->staged = 0;
    }
    gl_device_unlock();
  }
  return b->last_use && !gl_fence_done(b->last_use);
}

void gl_buffer_wait(GlBuffer *b)
{
  gl_buffer_resolve(b, FALSE);
  if (!in_use(b))
    return;
  if (b->last_use > GlDev.fence)
    gl_fence();
  gl_wait(b->last_use);
}

void gl_buffer_read_ready(GlBuffer *b)
{
  if (b->gpu_write)
    gl_buffer_wait(b);
}

/* new storage of size, keeping the first keep bytes. */
static BOOL rename(GlBuffer *b, uint64_t size, uint64_t keep)
{
    GlMem mem;
    if (!gl_heap_alloc(size ? size : 1, &mem))
        return FALSE;
    gl_buffer_resolve(b, !keep);
    if (keep)
      gl_buffer_read_ready(b);
    if (keep && b->mem.ptr)
        memcpy(mem.ptr, b->mem.ptr, keep < size ? keep : size);
    gl_heap_free(&b->mem, b->last_use);
    b->mem = mem;
    b->size = size;
    b->last_use = 0;
    b->stage_fence = 0;
    return TRUE;
}

GLAPI void APIENTRY glBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage)
{
    GL_CONTEXT_OR_RETURN();
    GlBuffer *b = gl_bound_buffer(ctx, target);
    if (!b || size < 0 || b->immutable) {
        gl_error(ctx, b && !b->immutable ? GL_INVALID_VALUE : GL_INVALID_OPERATION);
        return;
    }
    b->usage = usage;
    if ((uint64_t)size != b->size || !b->mem.ptr || in_use(b)) {
        if (!rename(b, (uint64_t)size, 0)) {
            gl_error(ctx, GL_OUT_OF_MEMORY);
            return;
        }
    }
    if (data && size)
        gl_copy_bytes(b->mem.ptr, data, (SIZE_T)size, PIXEL_COPY, TRUE);
    buffer_changed(ctx, b);
}

#define STORAGE_FLAGS (GL_MAP_READ_BIT | GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT | \
                       GL_DYNAMIC_STORAGE_BIT | GL_CLIENT_STORAGE_BIT)

GLAPI void APIENTRY glBufferStorage(GLenum target, GLsizeiptr size, const void *data, GLbitfield flags)
{
    GL_CONTEXT_OR_RETURN();
    GlBuffer *b = gl_bound_buffer(ctx, target);
    if (!b || b->immutable) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (size <= 0 || (flags & ~STORAGE_FLAGS) || ((flags & GL_MAP_PERSISTENT_BIT) && !(flags & (GL_MAP_READ_BIT | GL_MAP_WRITE_BIT))) ||
        ((flags & GL_MAP_COHERENT_BIT) && !(flags & GL_MAP_PERSISTENT_BIT))) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!rename(b, (uint64_t)size, 0)) {
        gl_error(ctx, GL_OUT_OF_MEMORY);
        return;
    }
    if (data)
        gl_copy_bytes(b->mem.ptr, data, (SIZE_T)size, PIXEL_COPY, TRUE);
    b->usage = GL_STATIC_DRAW;
    b->immutable = TRUE;
    b->storage_flags = flags;
    buffer_changed(ctx, b);
}

static BOOL prepare_write(GlContext *ctx, GlBuffer *b, uint64_t size)
{
  if (!in_use(b))
    return TRUE;
  if (b->storage_flags & GL_MAP_PERSISTENT_BIT) {
    gl_buffer_wait(b);
    return TRUE;
  }
  if (rename(b, b->size, size == b->size ? 0 : b->size))
    return TRUE;
  gl_error(ctx, GL_OUT_OF_MEMORY);
  return FALSE;
}

GLAPI void APIENTRY glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void *data)
{
    GL_CONTEXT_OR_RETURN();
    GlBuffer *b = gl_bound_buffer(ctx, target);
    if (!b || offset < 0 || size < 0 || (uint64_t)offset + size > b->size) {
        gl_error(ctx, b ? GL_INVALID_VALUE : GL_INVALID_OPERATION);
        return;
    }
    if (b->immutable && !(b->storage_flags & GL_DYNAMIC_STORAGE_BIT)) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (!size || !data)
        return;
    if (!prepare_write(ctx, b, (uint64_t)size))
      return;
    gl_copy_bytes(b->mem.ptr + offset, data, (SIZE_T)size, PIXEL_COPY, TRUE);
    buffer_changed(ctx, b);
}

/* Reading a counter should leave the rest of the buffer on the GPU.
 * Resolve once if more reads follow without any intervening GPU work. */
static void read_range(GlBuffer *b, uint64_t offset, uint64_t size)
{
  if (gl_buffer_staged(b) && b->stage_fence != b->last_use &&
      size < b->size / 2) {
    gl_device_lock();
    if (b->staged > GlDev.resolved) {
      MimeGpuBufferRange *r = gl_emit(MIME_GPU_READ_STORAGE, sizeof(*r));
      r->mem = gl_mem(&b->mem);
      r->mem.offset += offset;
      r->size = size;
      uint64_t fence = gl_fence();
      b->last_use = b->stage_fence = fence;
      gl_device_unlock();
      gl_wait(fence);
      return;
    }
    gl_device_unlock();
  }
  gl_buffer_read_ready(b);
}

GLAPI void APIENTRY glGetBufferSubData(GLenum target, GLintptr offset,
                                        GLsizeiptr size, void *data)
{
  GL_CONTEXT_OR_RETURN();
  GlBuffer *b = gl_bound_buffer(ctx, target);
  if (!b || offset < 0 || size < 0 || (uint64_t)offset + size > b->size) {
    gl_error(ctx, b ? GL_INVALID_VALUE : GL_INVALID_OPERATION);
    return;
  }
  if (!size)
    return;
  read_range(b, offset, size);
  memcpy(data, b->mem.ptr + offset, (SIZE_T)size);
}

GLAPI void *APIENTRY glMapBufferRange(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access)
{
    GL_CONTEXT_OR_RETURN(nullptr);
    GlBuffer *b = gl_bound_buffer(ctx, target);
    if (!b || b->mapped || offset < 0 || length < 0 ||
        (uint64_t)offset + length > b->size) {
        gl_error(ctx, !b || b->mapped ? GL_INVALID_OPERATION : GL_INVALID_VALUE);
        return nullptr;
    }
    if (b->immutable) {
        GLbitfield need = access & (GL_MAP_READ_BIT | GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT);
        if ((need & ~b->storage_flags) || !(access & (GL_MAP_READ_BIT | GL_MAP_WRITE_BIT))) {
            gl_error(ctx, GL_INVALID_OPERATION);
            return nullptr;
        }
    }
    BOOL persistent = (access & GL_MAP_PERSISTENT_BIT) != 0;
    /* A staged copy can touch bytes outside the application's range. */
    if ((access & GL_MAP_UNSYNCHRONIZED_BIT) &&
        (b->staged || (b->stage_fence && !gl_fence_done(b->stage_fence))))
        gl_buffer_wait(b);

    if (!persistent && !(access & GL_MAP_UNSYNCHRONIZED_BIT) && in_use(b)) {
        uint64_t keep = (access & GL_MAP_INVALIDATE_BUFFER_BIT) ? 0 : b->size;
        if ((access & GL_MAP_READ_BIT) || b->immutable) {
            gl_buffer_wait(b);
        } else if (!rename(b, b->size, keep)) {
            gl_error(ctx, GL_OUT_OF_MEMORY);
            return nullptr;
        }
    }
    b->mapped = TRUE;
    b->map_access = access;
    b->map_offset = (uint64_t)offset;
    b->map_length = (uint64_t)length;
    buffer_changed(ctx, b);
    return b->mem.ptr + offset;
}

GLAPI void *APIENTRY glMapBuffer(GLenum target, GLenum access)
{
    GL_CONTEXT_OR_RETURN(nullptr);
    GlBuffer *b = gl_bound_buffer(ctx, target);
    if (!b) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return nullptr;
    }
    GLbitfield bits = access == GL_READ_ONLY ? GL_MAP_READ_BIT
                      : access == GL_WRITE_ONLY ? GL_MAP_WRITE_BIT
                                                : GL_MAP_READ_BIT | GL_MAP_WRITE_BIT;
    return glMapBufferRange(target, 0, (GLsizeiptr)b->size, bits);
}

GLAPI GLboolean APIENTRY glUnmapBuffer(GLenum target)
{
    GL_CONTEXT_OR_RETURN(GL_FALSE);
    GlBuffer *b = gl_bound_buffer(ctx, target);
    if (!b || !b->mapped) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return GL_FALSE;
    }
    b->mapped = FALSE;
    buffer_changed(ctx, b);
    return GL_TRUE;
}

void gl_buffer_flush_range(GlContext *ctx, GlBuffer *b, GLintptr offset,
                           GLsizeiptr length)
{
  if (!b->mapped || !(b->map_access & GL_MAP_FLUSH_EXPLICIT_BIT)) {
    gl_error(ctx, GL_INVALID_OPERATION);
    return;
  }

  if (offset < 0 || length < 0 ||
      (uint64_t)offset > b->map_length ||
      (uint64_t)length > b->map_length - (uint64_t)offset) {
    gl_error(ctx, GL_INVALID_VALUE);
    return;
  }

  if (!length)
    return;

  __atomic_thread_fence(__ATOMIC_RELEASE);
  buffer_changed(ctx, b);
}

GLAPI void APIENTRY glFlushMappedBufferRange(GLenum target, GLintptr offset,
                                             GLsizeiptr length)
{
  GL_CONTEXT_OR_RETURN();
  GLuint *slot = binding_of(ctx, target);
  if (!slot) {
    gl_error(ctx, GL_INVALID_ENUM);
    return;
  }

  GlBuffer *b = gl_buffer(ctx, *slot);
  if (!b) {
    gl_error(ctx, GL_INVALID_OPERATION);
    return;
  }

  gl_buffer_flush_range(ctx, b, offset, length);
}

GLAPI void APIENTRY glGetBufferParameteriv(GLenum target, GLenum pname, GLint *params)
{
    GL_CONTEXT_OR_RETURN();
    GlBuffer *b = gl_bound_buffer(ctx, target);
    if (!b) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    switch (pname) {
    case GL_BUFFER_SIZE:
        *params = (GLint)b->size;
        break;
    case GL_BUFFER_USAGE:
        *params = (GLint)b->usage;
        break;
    case GL_BUFFER_MAPPED:
        *params = b->mapped;
        break;
    case GL_BUFFER_ACCESS:
        *params = GL_READ_WRITE;
        break;
    case GL_BUFFER_ACCESS_FLAGS:
        *params = (GLint)b->map_access;
        break;
    case GL_BUFFER_IMMUTABLE_STORAGE:
        *params = b->immutable;
        break;
    case GL_BUFFER_STORAGE_FLAGS:
        *params = (GLint)b->storage_flags;
        break;
    case GL_BUFFER_MAP_OFFSET:
        *params = (GLint)b->map_offset;
        break;
    case GL_BUFFER_MAP_LENGTH:
        *params = (GLint)b->map_length;
        break;
    default:
        gl_error(ctx, GL_INVALID_ENUM);
        break;
    }
}

GLAPI void APIENTRY glGetBufferParameteri64v(GLenum target, GLenum pname, GLint64 *params)
{
    GLint v = 0;
    glGetBufferParameteriv(target, pname, &v);
    *params = v;
}

GLAPI void APIENTRY glGetBufferPointerv(GLenum target, GLenum pname, void **params)
{
    GL_CONTEXT_OR_RETURN();
    GlBuffer *b = gl_bound_buffer(ctx, target);
    *params = b && b->mapped ? b->mem.ptr + b->map_offset : nullptr;
}

GLAPI void APIENTRY glCopyBufferSubData(
  GLenum read_target, GLenum write_target, GLintptr read_offset,
  GLintptr write_offset, GLsizeiptr size
)
{
  GL_CONTEXT_OR_RETURN();
  GlBuffer *src = gl_bound_buffer(ctx, read_target);
  GlBuffer *dst = gl_bound_buffer(ctx, write_target);
  if (!src || !dst) {
    gl_error(ctx, GL_INVALID_OPERATION);
    return;
  }
  if (read_offset < 0 || write_offset < 0 || size < 0 ||
      (uint64_t)read_offset + size > src->size ||
      (uint64_t)write_offset + size > dst->size) {
    gl_error(ctx, GL_INVALID_VALUE);
    return;
  }
  if (!size)
    return;

  /* A large copy pays for two bus transfers unless the shader's output
   * can stay on the device. */
  BOOL local = gl_buffer_staged(src) && size >= (GLsizeiptr)(64u << 10) &&
               !dst->mapped &&
               !(dst->storage_flags & GL_MAP_PERSISTENT_BIT);
  if (src != dst && src->gpu_write && in_use(src) &&
      (local || size <= (1 << 20)) &&
      !((read_offset | write_offset | size) & 3)) {
    gl_device_lock();
    gl_flush_clears(ctx);
    if (local && src->staged <= GlDev.resolved)
      local = FALSE;
    MimeGpuBufferCopy *c = gl_emit(MIME_GPU_BUFFER_COPY, sizeof(*c));
    c->src = gl_mem(&src->mem);
    c->src.offset += read_offset;
    c->dst = gl_mem(&dst->mem);
    c->dst.offset += write_offset;
    c->size = (uint64_t)size;
    c->local = local;
    if (local)
      dst->staged = GlDev.resolved + 1;
    dst->last_use = src->last_use = gl_batch_fence();
    dst->gpu_write = TRUE;
    gl_device_unlock();
  }
  else {
    gl_buffer_read_ready(src);
    if (!prepare_write(ctx, dst, src == dst ? 0 : (uint64_t)size))
      return;
    memmove(dst->mem.ptr + write_offset, src->mem.ptr + read_offset,
            (SIZE_T)size);
  }
  gl_buffer_changed(dst);
  ctx->dirty |= DIRTY_VERTEX;
}

/* ---------------------------------------------------------------- clearing and invalidating */

typedef struct ClearFormat {
    GLenum internal;
    uint8_t components, bytes; /* of each component. */
} ClearFormat;

static const ClearFormat g_clear_formats[] = {
    {GL_R8, 1, 1},      {GL_R8UI, 1, 1},     {GL_R8I, 1, 1},      {GL_R16, 1, 2},      {GL_R16UI, 1, 2},
    {GL_R16I, 1, 2},    {GL_R32F, 1, 4},     {GL_R32UI, 1, 4},    {GL_R32I, 1, 4},     {GL_RG8, 2, 1},
    {GL_RG8UI, 2, 1},   {GL_RG8I, 2, 1},     {GL_RG16, 2, 2},     {GL_RG16UI, 2, 2},   {GL_RG16I, 2, 2},
    {GL_RG32F, 2, 4},   {GL_RG32UI, 2, 4},   {GL_RG32I, 2, 4},    {GL_RGB32F, 3, 4},   {GL_RGB32UI, 3, 4},
    {GL_RGB32I, 3, 4},  {GL_RGBA8, 4, 1},    {GL_RGBA8UI, 4, 1},  {GL_RGBA8I, 4, 1},   {GL_RGBA16, 4, 2},
    {GL_RGBA16UI, 4, 2}, {GL_RGBA16I, 4, 2}, {GL_RGBA32F, 4, 4}, {GL_RGBA32UI, 4, 4}, {GL_RGBA32I, 4, 4},
};

static uint32_t type_bytes_of(GLenum type)
{
    switch (type) {
    case GL_UNSIGNED_BYTE:
    case GL_BYTE:
        return 1;
    case GL_UNSIGNED_SHORT:
    case GL_SHORT:
        return 2;
    case GL_UNSIGNED_INT:
    case GL_INT:
    case GL_FLOAT:
        return 4;
    default:
        return 0;
    }
}

static uint32_t format_components(GLenum format)
{
    switch (format) {
    case GL_RED:
    case GL_RED_INTEGER:
        return 1;
    case GL_RG:
    case GL_RG_INTEGER:
        return 2;
    case GL_RGB:
    case GL_RGB_INTEGER:
        return 3;
    case GL_RGBA:
    case GL_RGBA_INTEGER:
        return 4;
    default:
        return 0;
    }
}

/*
 * the bytes of one element of the internal format from the value the call gives, whose components must have the size the
 * format stores them in. a value of fewer components than the format has fills the rest with zero, alpha with one.
 */
static BOOL clear_element(GLenum internal, GLenum format, GLenum type, const void *data, uint8_t *out, uint32_t *bytes)
{
    const ClearFormat *f = nullptr;
    for (size_t i = 0; i < sizeof(g_clear_formats) / sizeof(g_clear_formats[0]); i++)
        if (g_clear_formats[i].internal == internal)
            f = &g_clear_formats[i];
    if (!f)
        return FALSE;
    *bytes = (uint32_t)f->components * f->bytes;
    memset(out, 0, *bytes);
    if (!data)
        return TRUE;
    uint32_t have = format_components(format), size = type_bytes_of(type);
    if (!have || size != f->bytes)
        return FALSE;
    for (uint32_t c = 0; c < f->components; c++) {
        if (c < have)
            memcpy(out + c * f->bytes, (const uint8_t *)data + c * size, size);
        else if (c == 3 && (type == GL_FLOAT || f->bytes == 4)) {
            GLfloat one = 1.0f;
            GLuint integer_one = 1;
            if (type == GL_FLOAT)
                memcpy(out + c * 4, &one, 4);
            else
                memcpy(out + c * 4, &integer_one, 4);
        }
    }
    return TRUE;
}

GLAPI void APIENTRY glClearBufferSubData(GLenum target, GLenum internal, GLintptr offset, GLsizeiptr size, GLenum format,
                                         GLenum type, const void *data)
{
    GL_CONTEXT_OR_RETURN();
    GlBuffer *b = gl_bound_buffer(ctx, target);
    if (!b) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    uint8_t element[16];
    uint32_t bytes;
    if (!clear_element(internal, format, type, data, element, &bytes)) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (offset < 0 || size < 0 || (uint64_t)offset + size > b->size || (offset % bytes) || (size % bytes)) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (b->mapped && !(b->map_access & GL_MAP_PERSISTENT_BIT)) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (!size)
        return;
    /* the gpu may be reading or writing it: the fill waits, there is nothing to rename. */
    gl_buffer_wait(b);
    for (GLsizeiptr at = 0; at < size; at += bytes)
        memcpy(b->mem.ptr + offset + at, element, bytes);
    buffer_changed(ctx, b);
}

GLAPI void APIENTRY glClearBufferData(GLenum target, GLenum internal, GLenum format, GLenum type, const void *data)
{
    GL_CONTEXT_OR_RETURN();
    GlBuffer *b = gl_bound_buffer(ctx, target);
    if (!b) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    glClearBufferSubData(target, internal, 0, (GLsizeiptr)b->size, format, type, data);
}

GLAPI void APIENTRY glInvalidateBufferData(GLuint buffer)
{
    GL_CONTEXT_OR_RETURN();
    if (!gl_buffer(ctx, buffer))
        gl_error(ctx, GL_INVALID_VALUE);
}

GLAPI void APIENTRY glInvalidateBufferSubData(GLuint buffer, GLintptr offset, GLsizeiptr length)
{
    GL_CONTEXT_OR_RETURN();
    GlBuffer *b = gl_buffer(ctx, buffer);
    if (!b || offset < 0 || length < 0 || (uint64_t)(offset + length) > b->size)
        gl_error(ctx, GL_INVALID_VALUE);
}
