/* sync objects use the gpu channel's completion fences. */
#include "opengl32.h"

typedef struct GlSync {
    struct GlSync *next;
    GlShared *shared;
    uint64_t fence;
} GlSync;

static GlSync *syncs;

static GlSync **find_sync(GlContext *ctx, GLsync handle)
{
    GlSync **link = &syncs;
    while (*link) {
        if ((GLsync)*link == handle && (*link)->shared == ctx->shared)
            return link;
        link = &(*link)->next;
    }
    return link;
}

static BOOL sync_fence(GlContext *ctx, GLsync handle, uint64_t *fence)
{
    gl_device_lock();
    GlSync *sync = *find_sync(ctx, handle);
    if (sync)
        *fence = sync->fence;
    gl_device_unlock();
    if (!sync)
        gl_error(ctx, GL_INVALID_VALUE);
    return sync != nullptr;
}

GLAPI GLsync APIENTRY glFenceSync(GLenum condition, GLbitfield flags)
{
    GL_CONTEXT_OR_RETURN(nullptr);
    if (condition != GL_SYNC_GPU_COMMANDS_COMPLETE || flags) {
        gl_error(ctx, condition != GL_SYNC_GPU_COMMANDS_COMPLETE ? GL_INVALID_ENUM : GL_INVALID_VALUE);
        return nullptr;
    }
    GlSync *sync = gl_alloc(sizeof(*sync));
    if (!sync) {
        gl_error(ctx, GL_OUT_OF_MEMORY);
        return nullptr;
    }
    gl_device_lock();
    gl_flush_clears(ctx);
    sync->fence = gl_fence();
    sync->shared = ctx->shared;
    sync->next = syncs;
    syncs = sync;
    gl_device_unlock();
    return (GLsync)sync;
}

GLAPI GLboolean APIENTRY glIsSync(GLsync handle)
{
    GL_CONTEXT_OR_RETURN(GL_FALSE);
    gl_device_lock();
    BOOL exists = *find_sync(ctx, handle) != nullptr;
    gl_device_unlock();
    return exists;
}

GLAPI void APIENTRY glDeleteSync(GLsync handle)
{
    GL_CONTEXT_OR_RETURN();
    if (!handle)
        return;
    gl_device_lock();
    GlSync **link = find_sync(ctx, handle);
    GlSync *sync = *link;
    if (sync)
        *link = sync->next;
    gl_device_unlock();
    if (sync)
        gl_free(sync);
    else
        gl_error(ctx, GL_INVALID_VALUE);
}

GLAPI GLenum APIENTRY glClientWaitSync(GLsync handle, GLbitfield flags,
                                       GLuint64 timeout)
{
  GL_CONTEXT_OR_RETURN(GL_WAIT_FAILED);
  if (flags & ~GL_SYNC_FLUSH_COMMANDS_BIT) {
    gl_error(ctx, GL_INVALID_VALUE);
    return GL_WAIT_FAILED;
  }
  uint64_t fence;
  if (!sync_fence(ctx, handle, &fence))
    return GL_WAIT_FAILED;
  if (gl_fence_done(fence))
    return GL_ALREADY_SIGNALED;

  if (timeout)
    gl_want(fence);
  if (flags & GL_SYNC_FLUSH_COMMANDS_BIT) {
    gl_device_lock();
    gl_publish();
    gl_device_unlock();
  }
  if (!timeout)
    return gl_fence_done(fence) ? GL_CONDITION_SATISFIED : GL_TIMEOUT_EXPIRED;

  GLuint64 start = gl_timestamp();
  for (unsigned i = 0; i < 2048; i++) {
    if (gl_fence_done(fence))
      return GL_CONDITION_SATISFIED;
    if ((i & 31) == 31 && gl_timestamp() - start >= timeout)
      return GL_TIMEOUT_EXPIRED;
    YieldProcessor();
  }

  while (!gl_fence_done(fence)) {
    GLuint64 elapsed = gl_timestamp() - start;
    if (elapsed >= timeout)
      return GL_TIMEOUT_EXPIRED;
    GLuint64 left = timeout - elapsed;
    ULONG ticks = left >= 1000000000 ? 10000000 : (ULONG)((left + 99) / 100);
    NTSTATUS status = NtGdiMimeGpuWait(fence, ticks);
    if (!NT_SUCCESS(status) && status != STATUS_TIMEOUT)
      return GL_WAIT_FAILED;
  }
  return GL_CONDITION_SATISFIED;
}

GLAPI void APIENTRY glWaitSync(GLsync handle, GLbitfield flags, GLuint64 timeout)
{
  GL_CONTEXT_OR_RETURN();
  if (flags || timeout != GL_TIMEOUT_IGNORED) {
    gl_error(ctx, GL_INVALID_VALUE);
    return;
  }
  uint64_t fence;
  if (!sync_fence(ctx, handle, &fence) || gl_fence_done(fence))
    return;
  if (!gl_host_has(MIME_GPU_FEATURE_COMPUTE)) {
    gl_wait(fence);
    return;
  }

  /* Shared contexts submit to the same queue. Only the GPU waits. */
  gl_device_lock();
  gl_flush_clears(ctx);
  gl_emit(MIME_GPU_MEMORY_BARRIER, sizeof(MimeGpuCmd));
  gl_device_unlock();
}

GLAPI void APIENTRY glGetSynciv(GLsync handle, GLenum pname, GLsizei size, GLsizei *length, GLint *values)
{
    GL_CONTEXT_OR_RETURN();
    if (size < 0 || (size && !values)) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    uint64_t fence;
    if (!sync_fence(ctx, handle, &fence))
        return;
    GLint value;
    switch (pname) {
    case GL_OBJECT_TYPE: value = GL_SYNC_FENCE; break;
    case GL_SYNC_CONDITION: value = GL_SYNC_GPU_COMMANDS_COMPLETE; break;
    case GL_SYNC_STATUS: value = gl_fence_done(fence) ? GL_SIGNALED : GL_UNSIGNALED; break;
    case GL_SYNC_FLAGS: value = 0; break;
    default:
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (size)
        *values = value;
    if (length)
        *length = size ? 1 : 0;
}
