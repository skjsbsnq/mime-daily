#include "opengl32.h"

typedef struct GlQuery {
    GLenum target;
    GLuint64 value;
    uint64_t timer_fence;
    uint64_t result_fence; /* First fence after the non-timer END record. */
    BOOL ready;
    BOOL host;       /* counted by the gpu. */
    BOOL pending;    /* ended, the result is not read yet. */
    uint32_t id;     /* the host's number for it. */
    uint32_t type;   /* MIME_GPU_QUERY_*. */
    GLuint stream;
    GlMem mem;       /* the result and its flag. */
} GlQuery;

enum { SLOT_SAMPLES, SLOT_ANY, SLOT_CONSERVATIVE, SLOT_PRIMITIVES, SLOT_WRITTEN, SLOT_OVERFLOW, SLOT_ALL_OVERFLOW, SLOT_TIME };

GLuint64 gl_timestamp(void)
{
    LARGE_INTEGER counter, frequency;
    if (!NT_SUCCESS(NtQueryPerformanceCounter(&counter, &frequency)) || frequency.QuadPart <= 0)
        return 0;
    return (GLuint64)(counter.QuadPart / frequency.QuadPart) * 1000000000ull +
           (GLuint64)(counter.QuadPart % frequency.QuadPart) * 1000000000ull / frequency.QuadPart;
}

/* the slot of a query target in the active table and the host's type of it, or -1. */
static int slot_of(GLenum target, uint32_t *type)
{
    switch (target) {
    case GL_SAMPLES_PASSED:
        *type = MIME_GPU_QUERY_SAMPLES;
        return SLOT_SAMPLES;
    case GL_ANY_SAMPLES_PASSED:
        *type = MIME_GPU_QUERY_ANY_SAMPLES;
        return SLOT_ANY;
    case GL_ANY_SAMPLES_PASSED_CONSERVATIVE:
        *type = MIME_GPU_QUERY_ANY_SAMPLES;
        return SLOT_CONSERVATIVE;
    case GL_PRIMITIVES_GENERATED:
        *type = MIME_GPU_QUERY_PRIMITIVES;
        return SLOT_PRIMITIVES;
    case GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN:
        *type = MIME_GPU_QUERY_WRITTEN;
        return SLOT_WRITTEN;
    case GL_TRANSFORM_FEEDBACK_STREAM_OVERFLOW:
        *type = MIME_GPU_QUERY_OVERFLOW;
        return SLOT_OVERFLOW;
    case GL_TRANSFORM_FEEDBACK_OVERFLOW:
        *type = MIME_GPU_QUERY_OVERFLOW;
        return SLOT_ALL_OVERFLOW;
    default:
        return -1;
    }
}

static BOOL host_target_ok(GLenum target)
{
    uint32_t type;
    if (slot_of(target, &type) < 0)
        return FALSE;
    return type <= MIME_GPU_QUERY_ANY_SAMPLES ? gl_host_has(MIME_GPU_FEATURE_QUERY) : gl_host_has(MIME_GPU_FEATURE_FEEDBACK);
}

BOOL gl_query_target_known(GLenum target)
{
    return target == GL_TIMESTAMP || target == GL_TIME_ELAPSED || host_target_ok(target);
}

/* The device lock keeps END, its result address and the covering fence
 * together even when another context submits immediately after unlock. */
static void end_host(GlQuery *q)
{
    MimeGpuQuery *c = gl_emit(MIME_GPU_QUERY_END, sizeof(*c));
    c->id = q->id;
    c->type = q->type;
    c->result = gl_mem(&q->mem);
    q->result_fence = gl_batch_fence();
    q->pending = TRUE;
}

/* Called with the device lock held. Close active queries so retirement
 * can track both the covering fence and the host's result publication. */
static void retire_host(GlQuery *q)
{
    if (!q->pending && !q->ready)
        end_host(q);
    if (q->pending && !q->result_fence) {
        /* No recorded coverage. Keep the synchronous fallback. */
        q->result_fence = gl_fence();
        gl_wait(q->result_fence);
    }
    gl_heap_free_query(&q->mem, q->result_fence, q->id);
    q->id = 0;
}

static void release_query(GlQuery *q)
{
    gl_device_lock();
    if (q->id)
        retire_host(q);
    else
        gl_heap_free(&q->mem, q->timer_fence);
    gl_device_unlock();
    gl_free(q);
}

void gl_queries_destroy(GlContext *ctx)
{
    for (GLuint i = 0; i < ctx->queries.count; i++)
        if (ctx->queries.items[i] != GL_RESERVED && ctx->queries.items[i])
            release_query(ctx->queries.items[i]);
    gl_free(ctx->queries.items);
}

static GlQuery *query(GlContext *ctx, GLuint name, GLenum target)
{
    void *object = gl_name_get(&ctx->queries, name);
    if (!object) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return nullptr;
    }
    if (object == GL_RESERVED) {
        object = gl_alloc(sizeof(GlQuery));
        if (!object) {
            gl_error(ctx, GL_OUT_OF_MEMORY);
            return nullptr;
        }
        ((GlQuery *)object)->target = target;
        gl_name_set(&ctx->queries, name, object);
    }
    GlQuery *result = object;
    if (result->target != target) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return nullptr;
    }
    return result;
}

GLAPI void APIENTRY glGenQueries(GLsizei count, GLuint *names)
{
    GL_CONTEXT_OR_RETURN();
    if (count < 0 || (count && !names)) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    for (GLsizei i = 0; i < count; i++) {
        names[i] = gl_name_new(&ctx->queries);
        if (!names[i])
            gl_error(ctx, GL_OUT_OF_MEMORY);
    }
}

GLAPI void APIENTRY glDeleteQueries(GLsizei count, const GLuint *names)
{
    GL_CONTEXT_OR_RETURN();
    if (count < 0 || (count && !names)) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    for (GLsizei i = 0; i < count; i++) {
        void *object = gl_name_get(&ctx->queries, names[i]);
        if (!object)
            continue;
        if (ctx->elapsed_query == names[i])
            ctx->elapsed_query = 0;
        for (int s = 0; s < 8; s++)
            for (int k = 0; k < 4; k++)
                if (ctx->st.active_query[s][k] == names[i])
                    ctx->st.active_query[s][k] = 0;
        if (ctx->st.condition == names[i])
            ctx->st.condition = 0, ctx->st.skip = FALSE;
        if (object != GL_RESERVED)
            release_query(object);
        gl_name_set(&ctx->queries, names[i], nullptr);
    }
}

GLAPI GLboolean APIENTRY glIsQuery(GLuint name)
{
    GL_CONTEXT_OR_RETURN(GL_FALSE);
    void *object = gl_name_get(&ctx->queries, name);
    return object && object != GL_RESERVED && ((GlQuery *)object)->target;
}

GLAPI void APIENTRY glCreateQueries(GLenum target, GLsizei count, GLuint *names)
{
    GL_CONTEXT_OR_RETURN();
    if (count < 0) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!gl_query_target_known(target)) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    glGenQueries(count, names);
    for (GLsizei i = 0; i < count && names; i++)
        query(ctx, names[i], target);
}

static GLuint64 nanoseconds(uint64_t ticks)
{
  ticks &= GlDev.hdr->timer_mask;
  if (GlDev.hdr->timer_period == 1)
    return ticks;
  return (GLuint64)((GLdouble)ticks * GlDev.hdr->timer_period);
}

GLuint64 gl_device_time(GlContext *ctx)
{
  if (!gl_host_has(MIME_GPU_FEATURE_TIMER))
    return gl_timestamp();

  /* Sample the device clock as soon as the host sees the command. */
  gl_device_lock();
  gl_flush_clears(ctx);
  gl_emit(MIME_GPU_CLOCK, sizeof(MimeGpuCmd));
  gl_publish();
  while (__atomic_load_n(&GlDev.hdr->get, __ATOMIC_ACQUIRE) < GlDev.put &&
         !GlDev.hdr->lost)
    NtYieldExecution();
  GLuint64 time = nanoseconds(GlDev.hdr->clock_ticks);
  gl_device_unlock();
  return time;
}

static BOOL timer_mark(GlContext *ctx, GlQuery *q, BOOL start)
{
  /* Reusing a name need not wait for an earlier result to be written. */
  if (!q->mem.ptr || (q->pending && !gl_fence_done(q->timer_fence))) {
    GlMem mem;
    if (!gl_heap_alloc(32, &mem)) {
      gl_error(ctx, GL_OUT_OF_MEMORY);
      return FALSE;
    }
    gl_heap_free(&q->mem, q->timer_fence);
    q->mem = mem;
  }
  gl_device_lock();
  gl_flush_clears(ctx);
  uint64_t *words = (uint64_t *)q->mem.ptr;
  __atomic_store_n(&words[start ? 3 : 1], 0, __ATOMIC_RELEASE);
  MimeGpuQuery *m = gl_emit(MIME_GPU_TIMESTAMP, sizeof(*m));
  m->result = gl_mem(&q->mem);
  if (start)
    m->result.offset += 16;
  q->timer_fence = gl_batch_fence();
  q->host = TRUE;
  q->ready = FALSE;
  q->pending = !start;
  gl_device_unlock();
  return TRUE;
}

GLAPI void APIENTRY glQueryCounter(GLuint name, GLenum target)
{
    GL_CONTEXT_OR_RETURN();
    if (target != GL_TIMESTAMP) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    GlQuery *object = query(ctx, name, target);
    if (!object)
        return;
    if (gl_host_has(MIME_GPU_FEATURE_TIMER)) {
      timer_mark(ctx, object, FALSE);
      return;
    }
    glFinish();
    object->value = gl_timestamp();
    object->ready = TRUE;
}

static void begin_host(GlContext *ctx, GlQuery *q, int slot, GLuint stream, GLuint name)
{
    /* A new begin must not clear a flag the host can still write.
     * Allocate first so a failure leaves the old result intact. */
    GlMem mem = {};
    BOOL replace = q->pending && !gl_query_reusable(q->result_fence, q->mem.block, q->mem.offset);
    if ((!q->mem.ptr || replace) && !gl_heap_alloc(256, &mem)) {
        gl_error(ctx, GL_OUT_OF_MEMORY);
        return;
    }
    gl_device_lock();
    if (replace)
        retire_host(q);
    if (mem.ptr)
        q->mem = mem;
    if (!q->id)
        q->id = gl_new_id(ID_QUERY);
    q->host = TRUE;
    q->stream = stream;
    q->ready = FALSE;
    q->pending = FALSE;
    q->result_fence = 0;
    __atomic_store_n(&((uint64_t *)q->mem.ptr)[1], 0, __ATOMIC_RELEASE);
    MimeGpuQuery *c = gl_emit(MIME_GPU_QUERY_BEGIN, sizeof(MimeGpuQuery));
    c->id = q->id;
    c->type = q->type;
    c->stream = stream;
    gl_device_unlock();
    ctx->st.active_query[slot][stream] = name;
}

static void begin_query(GlContext *ctx, GLenum target, GLuint index, GLuint name)
{
    uint32_t type;
    int slot = slot_of(target, &type);
    if (target == GL_TIME_ELAPSED) {
        if (index || ctx->elapsed_query || !name) {
            gl_error(ctx, !name || index ? GL_INVALID_OPERATION : GL_INVALID_OPERATION);
            return;
        }
        GlQuery *object = query(ctx, name, target);
        if (!object)
            return;
        if (gl_host_has(MIME_GPU_FEATURE_TIMER)) {
          if (!timer_mark(ctx, object, TRUE))
            return;
        }
        else {
          glFinish();
          object->value = gl_timestamp();
          object->ready = FALSE;
        }
        ctx->elapsed_query = name;
        return;
    }
    if (!host_target_ok(target)) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    GLuint streams = type >= MIME_GPU_QUERY_PRIMITIVES ? 1 : 1;
    if (index >= streams) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (!name || ctx->st.active_query[slot][index]) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    GlQuery *q = query(ctx, name, target);
    if (!q)
        return;
    q->type = type;
    begin_host(ctx, q, slot, index, name);
}

GLAPI void APIENTRY glBeginQuery(GLenum target, GLuint name)
{
    GL_CONTEXT_OR_RETURN();
    begin_query(ctx, target, 0, name);
}

GLAPI void APIENTRY glBeginQueryIndexed(GLenum target, GLuint index, GLuint name)
{
    GL_CONTEXT_OR_RETURN();
    begin_query(ctx, target, index, name);
}

static void end_query(GlContext *ctx, GLenum target, GLuint index)
{
    uint32_t type;
    int slot = slot_of(target, &type);
    if (target == GL_TIME_ELAPSED) {
        if (!ctx->elapsed_query) {
            gl_error(ctx, GL_INVALID_OPERATION);
            return;
        }
        GlQuery *object = query(ctx, ctx->elapsed_query, target);
        if (object->timer_fence)
          timer_mark(ctx, object, FALSE);
        else {
          glFinish();
          object->value = gl_timestamp() - object->value;
          object->ready = TRUE;
        }
        ctx->elapsed_query = 0;
        return;
    }
    if (!host_target_ok(target)) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (index >= 1) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    GLuint name = ctx->st.active_query[slot][index];
    GlQuery *q = name ? gl_name_get(&ctx->queries, name) : nullptr;
    if (!q || q == GL_RESERVED) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    gl_device_lock();
    end_host(q);
    ctx->st.active_query[slot][index] = 0;
    gl_device_unlock();
}

GLAPI void APIENTRY glEndQuery(GLenum target)
{
    GL_CONTEXT_OR_RETURN();
    end_query(ctx, target, 0);
}

GLAPI void APIENTRY glEndQueryIndexed(GLenum target, GLuint index)
{
    GL_CONTEXT_OR_RETURN();
    end_query(ctx, target, index);
}

static void query_iv(GlContext *ctx, GLenum target, GLuint index, GLenum pname, GLint *value)
{
    if (!value)
        return;
    uint32_t type;
    int slot = slot_of(target, &type);
    if (target != GL_TIMESTAMP && target != GL_TIME_ELAPSED && !host_target_ok(target)) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (index >= 1) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (pname == GL_QUERY_COUNTER_BITS &&
        (target == GL_TIMESTAMP || target == GL_TIME_ELAPSED) &&
        gl_host_has(MIME_GPU_FEATURE_TIMER))
      *value = GlDev.hdr->timer_bits;
    else if (pname == GL_QUERY_COUNTER_BITS)
        *value = target == GL_SAMPLES_PASSED || target == GL_ANY_SAMPLES_PASSED ||
                         target == GL_ANY_SAMPLES_PASSED_CONSERVATIVE
                     ? 32
                 : slot >= 0 ? 64
                             : 64;
    else if (pname == GL_CURRENT_QUERY && target == GL_TIME_ELAPSED)
        *value = ctx->elapsed_query;
    else if (pname == GL_CURRENT_QUERY && slot >= 0)
        *value = (GLint)ctx->st.active_query[slot][index];
    else if (pname == GL_CURRENT_QUERY)
        *value = 0;
    else
        gl_error(ctx, GL_INVALID_ENUM);
}

GLAPI void APIENTRY glGetQueryiv(GLenum target, GLenum pname, GLint *value)
{
    GL_CONTEXT_OR_RETURN();
    query_iv(ctx, target, 0, pname, value);
}

GLAPI void APIENTRY glGetQueryIndexediv(GLenum target, GLuint index, GLenum pname, GLint *value)
{
    GL_CONTEXT_OR_RETURN();
    query_iv(ctx, target, index, pname, value);
}

/* looks at the flag the host sets, waiting for it when the caller asks for the result. */
static BOOL host_ready(GlQuery *q, BOOL wait)
{
    volatile uint64_t *r = (volatile uint64_t *)q->mem.ptr;
    if (!r)
        return TRUE;
    if (__atomic_load_n(&r[1], __ATOMIC_ACQUIRE))
        return TRUE;
    if (q->timer_fence) {
      gl_device_lock();
      if (q->timer_fence > GlDev.fence)
        gl_fence();
      if (!wait)
        gl_publish();
      gl_device_unlock();
      if (!wait)
        return FALSE;
      gl_wait(q->timer_fence);
      return TRUE;
    }
    if (!wait) {
        gl_device_lock();
        gl_publish();
        gl_device_unlock();
        return FALSE;
    }
    uint64_t fence = gl_fence();
    gl_wait(fence);
    if (!gl_fence_done(fence))
        return FALSE;
    /* A blocking read may still be waiting for the host's result writer. */
    while (GlDev.open && !__atomic_load_n(&GlDev.hdr->lost, __ATOMIC_ACQUIRE)) {
        if (__atomic_load_n(&r[1], __ATOMIC_ACQUIRE))
            return TRUE;
        NtYieldExecution();
    }
    return FALSE;
}

static BOOL query_value(GlContext *ctx, GlQuery *q, GLenum pname, GLuint64 *value)
{
    if (pname == GL_QUERY_RESULT_AVAILABLE || pname == GL_QUERY_RESULT_NO_WAIT) {
        BOOL ready = q->host ? (q->ready || host_ready(q, FALSE)) : q->ready;
        if (pname == GL_QUERY_RESULT_AVAILABLE) {
            *value = ready;
            return TRUE;
        }
        if (!ready) {
            return FALSE;
        }
    } else if (pname != GL_QUERY_RESULT) {
        gl_error(ctx, GL_INVALID_ENUM);
        return FALSE;
    }
    if (q->host && !q->ready) {
        if (!host_ready(q, TRUE)) {
            *value = 0;
            return TRUE;
        }
        const uint64_t *words = (const uint64_t *)q->mem.ptr;
        uint64_t ticks = words[0];
        if (q->target == GL_TIME_ELAPSED)
          ticks -= words[2];
        q->value = q->timer_fence ? nanoseconds(ticks) : ticks;
        q->ready = TRUE;
        q->pending = FALSE;
    }
    *value = q->value;
    return TRUE;
}

static BOOL result(GlContext *ctx, GLuint name, GLenum pname, GLuint64 *value)
{
    GlQuery *object = gl_name_get(&ctx->queries, name);
    BOOL running = object && object != GL_RESERVED && object->host && !object->pending && !object->ready;
    if (!object || (void *)object == GL_RESERVED || ctx->elapsed_query == name || running || !object->target) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return FALSE;
    }
    return query_value(ctx, object, pname, value);
}

GLAPI void APIENTRY glGetQueryObjectui64v(GLuint name, GLenum pname, GLuint64 *value)
{
    GL_CONTEXT_OR_RETURN();
    if (value)
        result(ctx, name, pname, value);
}

GLAPI void APIENTRY glGetQueryObjecti64v(GLuint name, GLenum pname, GLint64 *value)
{
    GL_CONTEXT_OR_RETURN();
    GLuint64 number;
    if (value && result(ctx, name, pname, &number))
        *value = number > INT64_MAX ? INT64_MAX : (GLint64)number;
}

GLAPI void APIENTRY glGetQueryObjectuiv(GLuint name, GLenum pname, GLuint *value)
{
    GL_CONTEXT_OR_RETURN();
    GLuint64 number;
    if (value && result(ctx, name, pname, &number))
        *value = number > 0xffffffffu ? 0xffffffffu : (GLuint)number;
}

GLAPI void APIENTRY glGetQueryObjectiv(GLuint name, GLenum pname, GLint *value)
{
    GL_CONTEXT_OR_RETURN();
    GLuint64 number;
    if (value && result(ctx, name, pname, &number))
        *value = number > 0x7fffffffu ? 0x7fffffff : (GLint)number;
}

/* ---------------------------------------------------------------- conditional rendering */

GLAPI void APIENTRY glBeginConditionalRender(GLuint name, GLenum mode)
{
    GL_CONTEXT_OR_RETURN();
    BOOL inverted = mode >= GL_QUERY_WAIT_INVERTED && mode <= GL_QUERY_BY_REGION_NO_WAIT_INVERTED;
    BOOL no_wait = mode == GL_QUERY_NO_WAIT || mode == GL_QUERY_BY_REGION_NO_WAIT ||
                   mode == GL_QUERY_NO_WAIT_INVERTED || mode == GL_QUERY_BY_REGION_NO_WAIT_INVERTED;
    if (!(mode >= GL_QUERY_WAIT && mode <= GL_QUERY_BY_REGION_NO_WAIT) && !inverted) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    GlQuery *q = gl_name_get(&ctx->queries, name);
    if (ctx->st.condition || !q || q == GL_RESERVED || !q->host || q->type > MIME_GPU_QUERY_ANY_SAMPLES ||
        (!q->pending && !q->ready)) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    GLuint64 value = 1;
    BOOL known = TRUE;
    if (no_wait && !q->ready && !host_ready(q, FALSE))
        known = FALSE;
    else if (!query_value(ctx, q, GL_QUERY_RESULT, &value))
        known = FALSE;
    ctx->st.condition = name;
    ctx->st.condition_mode = mode;
    /* a result that is not there yet, asked for without waiting, lets the drawing happen. */
    ctx->st.skip = known && ((value == 0) != inverted);
}

GLAPI void APIENTRY glEndConditionalRender(void)
{
    GL_CONTEXT_OR_RETURN();
    if (!ctx->st.condition) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    ctx->st.condition = 0;
    ctx->st.skip = FALSE;
}

/* a query object of the target for a name that has none, as glCreateQueries makes it. */
BOOL gl_query_create(GlContext *ctx, GLuint name, GLenum target)
{
    return query(ctx, name, target) != nullptr;
}
