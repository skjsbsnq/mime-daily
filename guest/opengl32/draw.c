/*
 * vertex arrays and draws.
 *
 * a draw sends only what changed since the last one: the pipeline, made of program, vertex formats, blending and
 * targets and deduplicated by content, then depth and stencil, rasterizer state, viewport, scissor, uniforms, textures
 * and vertex buffers. each attribute location has its own vertex buffer slot. buffer objects are bound in place;
 * client arrays, unaligned data and doubles are copied to the stream for the vertices the draw reads, and primitives
 * Metal lacks become indexed triangles or line strips.
 */
#include "opengl32.h"
#include "immediate.h"
#include "fixed.h"

void gl_invalidate_bindings(GlContext *ctx)
{
    memset(ctx->bound_tex, 0xFF, sizeof(ctx->bound_tex));
    memset(ctx->bound_vb, 0xFF, sizeof(ctx->bound_vb));
    memset(ctx->bound_ub, 0xFF, sizeof(ctx->bound_ub));
    memset(ctx->bound_ub_stages, 0, sizeof(ctx->bound_ub_stages));
    memset(&ctx->pipeline_desc, 0, sizeof(ctx->pipeline_desc));
    ctx->pipeline_id = 0;
    ctx->depth_id = 0;
    ctx->depth_sent_valid = FALSE;
    memset(ctx->image_sent, 0, sizeof(ctx->image_sent));
    ctx->uniforms_of = nullptr;
}

/* ---------------------------------------------------------------- vertex arrays */

static GlVertexArray *vao(GlContext *ctx, GLuint name)
{
    void *v = gl_name_get(&ctx->vaos, name);
    return v == GL_RESERVED ? nullptr : v;
}

GLAPI void APIENTRY glGenVertexArrays(GLsizei n, GLuint *arrays)
{
    GL_CONTEXT_OR_RETURN();
    for (GLsizei i = 0; i < n; i++)
        arrays[i] = gl_name_new(&ctx->vaos);
}

GLAPI void APIENTRY glBindVertexArray(GLuint name)
{
    GL_CONTEXT_OR_RETURN();
    GlVertexArray *v = &ctx->default_vao;
    if (name) {
        v = vao(ctx, name);
        if (!v) {
            if (!gl_name_get(&ctx->vaos, name)) {
                gl_error(ctx, GL_INVALID_OPERATION);
                return;
            }
            v = gl_alloc(sizeof(GlVertexArray));
            if (!v)
                return;
            v->name = name;
            gl_name_set(&ctx->vaos, name, v);
        }
    }
    if (ctx->vao != v) {
        ctx->vao = v;
        ctx->dirty |= DIRTY_VERTEX | DIRTY_PIPELINE;
    }
}

GLAPI void APIENTRY glDeleteVertexArrays(GLsizei n, const GLuint *arrays)
{
    GL_CONTEXT_OR_RETURN();
    for (GLsizei i = 0; i < n; i++) {
        void *o = gl_name_get(&ctx->vaos, arrays[i]);
        if (!o)
            continue;
        if (o == ctx->vao)
            glBindVertexArray(0);
        if (o != GL_RESERVED)
            gl_free(o);
        gl_name_set(&ctx->vaos, arrays[i], nullptr);
    }
}

GLAPI GLboolean APIENTRY glIsVertexArray(GLuint name)
{
    GL_CONTEXT_OR_RETURN(GL_FALSE);
    return vao(ctx, name) ? GL_TRUE : GL_FALSE;
}

static void attrib_pointer(GLuint index, GLint size, GLenum type, BOOL normalized, BOOL integer, GLsizei stride,
                           const void *pointer)
{
    GL_CONTEXT_OR_RETURN();
    if (index >= MIME_GPU_MAX_ATTRIBS || stride < 0 || ((size < 1 || size > 4) && size != GL_BGRA)) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (integer && size == GL_BGRA) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (integer && type != GL_BYTE && type != GL_UNSIGNED_BYTE && type != GL_SHORT &&
        type != GL_UNSIGNED_SHORT && type != GL_INT && type != GL_UNSIGNED_INT) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    GlVertexAttrib *a = &ctx->vao->attribs[index];
    a->size = size;
    a->type = type;
    a->normalized = normalized;
    a->integer = integer;
    a->is_long = FALSE;
    a->stride = stride;
    a->pointer = pointer;
    a->buffer = ctx->array_buffer;
    gl_vao_legacy_pointer(ctx->vao, index);
    ctx->dirty |= DIRTY_VERTEX | DIRTY_PIPELINE;
}

GLAPI void APIENTRY glVertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride,
                                          const void *pointer)
{
    attrib_pointer(index, size, type, normalized, FALSE, stride, pointer);
}

GLAPI void APIENTRY glVertexAttribIPointer(GLuint index, GLint size, GLenum type, GLsizei stride, const void *pointer)
{
    attrib_pointer(index, size, type, FALSE, TRUE, stride, pointer);
}

GLAPI void APIENTRY glVertexAttribLPointer(GLuint index, GLint size, GLenum type, GLsizei stride, const void *pointer)
{
    GL_CONTEXT_OR_RETURN();
    if (type != GL_DOUBLE) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    attrib_pointer(index, size, type, FALSE, FALSE, stride, pointer);
    if (index < MIME_GPU_MAX_ATTRIBS && size >= 1 && size <= 4)
        ctx->vao->attribs[index].is_long = TRUE;
}

GLAPI void APIENTRY glEnableVertexAttribArray(GLuint index)
{
    GL_CONTEXT_OR_RETURN();
    if (index >= MIME_GPU_MAX_ATTRIBS) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    ctx->vao->attribs[index].enabled = TRUE;
    ctx->dirty |= DIRTY_VERTEX | DIRTY_PIPELINE;
}

GLAPI void APIENTRY glDisableVertexAttribArray(GLuint index)
{
    GL_CONTEXT_OR_RETURN();
    if (index >= MIME_GPU_MAX_ATTRIBS) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    ctx->vao->attribs[index].enabled = FALSE;
    ctx->dirty |= DIRTY_VERTEX | DIRTY_PIPELINE;
}

GLAPI void APIENTRY glVertexAttribDivisor(GLuint index, GLuint divisor)
{
    GL_CONTEXT_OR_RETURN();
    if (index >= MIME_GPU_MAX_ATTRIBS) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    ctx->vao->attribs[index].divisor = divisor;
    gl_vao_legacy_divisor(ctx->vao, index);
    ctx->dirty |= DIRTY_VERTEX | DIRTY_PIPELINE;
}

static void generic(GLuint index, GLdouble x, GLdouble y, GLdouble z,
                    GLdouble w)
{
    GL_CONTEXT_OR_RETURN();
    if (index >= MIME_GPU_MAX_ATTRIBS) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    ctx->generic_type[index] = GL_FLOAT;
    ctx->generic[index][0] = x;
    ctx->generic[index][1] = y;
    ctx->generic[index][2] = z;
    ctx->generic[index][3] = w;
    ctx->dirty |= DIRTY_VERTEX;
}

GLAPI void APIENTRY glVertexAttrib1f(GLuint i, GLfloat x)
{
    generic(i, x, 0, 0, 1);
}

GLAPI void APIENTRY glVertexAttrib2f(GLuint i, GLfloat x, GLfloat y)
{
    generic(i, x, y, 0, 1);
}

GLAPI void APIENTRY glVertexAttrib3f(GLuint i, GLfloat x, GLfloat y, GLfloat z)
{
    generic(i, x, y, z, 1);
}

GLAPI void APIENTRY glVertexAttrib4f(GLuint i, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    generic(i, x, y, z, w);
}

GLAPI void APIENTRY glVertexAttrib1fv(GLuint i, const GLfloat *v)
{
    generic(i, v[0], 0, 0, 1);
}

GLAPI void APIENTRY glVertexAttrib2fv(GLuint i, const GLfloat *v)
{
    generic(i, v[0], v[1], 0, 1);
}

GLAPI void APIENTRY glVertexAttrib3fv(GLuint i, const GLfloat *v)
{
    generic(i, v[0], v[1], v[2], 1);
}

GLAPI void APIENTRY glVertexAttrib4fv(GLuint i, const GLfloat *v)
{
    generic(i, v[0], v[1], v[2], v[3]);
}

GLAPI void APIENTRY glVertexAttrib4Nub(GLuint i, GLubyte x, GLubyte y, GLubyte z, GLubyte w)
{
    generic(i, x / 255.0f, y / 255.0f, z / 255.0f, w / 255.0f);
}

static void generic_integer(GLuint index, GLenum type, GLuint x, GLuint y, GLuint z, GLuint w)
{
    GL_CONTEXT_OR_RETURN();
    if (index >= MIME_GPU_MAX_ATTRIBS) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    ctx->generic_type[index] = type;
    ctx->generic_integer[index][0] = x;
    ctx->generic_integer[index][1] = y;
    ctx->generic_integer[index][2] = z;
    ctx->generic_integer[index][3] = w;
    ctx->dirty |= DIRTY_VERTEX;
}

static double generic_component(const GlContext *ctx, GLuint index, unsigned int component)
{
    if (ctx->generic_type[index] == GL_INT)
        return (GLint)ctx->generic_integer[index][component];
    if (ctx->generic_type[index] == GL_UNSIGNED_INT)
        return ctx->generic_integer[index][component];
    return ctx->generic[index][component];
}

GLAPI void APIENTRY glVertexAttribI4i(GLuint i, GLint x, GLint y, GLint z, GLint w)
{
    generic_integer(i, GL_INT, (GLuint)x, (GLuint)y, (GLuint)z, (GLuint)w);
}

GLAPI void APIENTRY glVertexAttribI4ui(GLuint i, GLuint x, GLuint y, GLuint z, GLuint w)
{
    generic_integer(i, GL_UNSIGNED_INT, x, y, z, w);
}

GLAPI void APIENTRY glVertexAttribI4iv(GLuint i, const GLint *v)
{
    glVertexAttribI4i(i, v[0], v[1], v[2], v[3]);
}

GLAPI void APIENTRY glVertexAttribI4uiv(GLuint i, const GLuint *v)
{
    glVertexAttribI4ui(i, v[0], v[1], v[2], v[3]);
}

GLAPI void APIENTRY glVertexAttribL1d(GLuint i, GLdouble x)
{
    generic(i, x, 0, 0, 1);
}

GLAPI void APIENTRY glVertexAttribL2d(GLuint i, GLdouble x, GLdouble y)
{
    generic(i, x, y, 0, 1);
}

GLAPI void APIENTRY glVertexAttribL3d(GLuint i, GLdouble x, GLdouble y, GLdouble z)
{
    generic(i, x, y, z, 1);
}

GLAPI void APIENTRY glVertexAttribL4d(GLuint i, GLdouble x, GLdouble y, GLdouble z, GLdouble w)
{
    generic(i, x, y, z, w);
}

GLAPI void APIENTRY glVertexAttribL1dv(GLuint i, const GLdouble *v)
{
    glVertexAttribL1d(i, v[0]);
}

GLAPI void APIENTRY glVertexAttribL2dv(GLuint i, const GLdouble *v)
{
    glVertexAttribL2d(i, v[0], v[1]);
}

GLAPI void APIENTRY glVertexAttribL3dv(GLuint i, const GLdouble *v)
{
    glVertexAttribL3d(i, v[0], v[1], v[2]);
}

GLAPI void APIENTRY glVertexAttribL4dv(GLuint i, const GLdouble *v)
{
    glVertexAttribL4d(i, v[0], v[1], v[2], v[3]);
}

GLAPI void APIENTRY glGetVertexAttribiv(GLuint index, GLenum pname, GLint *params)
{
    GL_CONTEXT_OR_RETURN();
    if (index >= MIME_GPU_MAX_ATTRIBS) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    GlVertexAttrib *a = &ctx->vao->attribs[index];
    switch (pname) {
    case GL_VERTEX_ATTRIB_ARRAY_ENABLED:
        *params = a->enabled;
        break;
    case GL_VERTEX_ATTRIB_ARRAY_SIZE:
        *params = a->size ? a->size : 4;
        break;
    case GL_VERTEX_ATTRIB_ARRAY_STRIDE:
        *params = a->stride;
        break;
    case GL_VERTEX_ATTRIB_ARRAY_TYPE:
        *params = a->type ? (GLint)a->type : GL_FLOAT;
        break;
    case GL_VERTEX_ATTRIB_ARRAY_NORMALIZED:
        *params = a->normalized;
        break;
    case GL_VERTEX_ATTRIB_ARRAY_INTEGER:
        *params = a->integer;
        break;
    case GL_VERTEX_ATTRIB_ARRAY_LONG:
        *params = a->is_long;
        break;
    case GL_VERTEX_ATTRIB_ARRAY_DIVISOR:
        *params = (GLint)a->divisor;
        break;
    case GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING:
        *params = (GLint)a->buffer;
        break;
    case GL_VERTEX_ATTRIB_BINDING:
        *params = ctx->vao->attrib_binding[index] ? ctx->vao->attrib_binding[index] - 1 : (GLint)index;
        break;
    case GL_VERTEX_ATTRIB_RELATIVE_OFFSET:
        *params = ctx->vao->relative_offset[index];
        break;
    case GL_CURRENT_VERTEX_ATTRIB:
        for (int i = 0; i < 4; i++)
            params[i] = (GLint)generic_component(ctx, index, i);
        break;
    default:
        gl_error(ctx, GL_INVALID_ENUM);
        break;
    }
}

GLAPI void APIENTRY glGetVertexAttribfv(GLuint index, GLenum pname, GLfloat *params)
{
    GL_CONTEXT_OR_RETURN();
    if (pname == GL_CURRENT_VERTEX_ATTRIB && index < MIME_GPU_MAX_ATTRIBS) {
        for (unsigned int i = 0; i < 4; ++i)
            params[i] = (GLfloat)generic_component(ctx, index, i);
        return;
    }
    GLint v = 0;
    glGetVertexAttribiv(index, pname, &v);
    *params = (GLfloat)v;
}

GLAPI void APIENTRY glGetVertexAttribIiv(GLuint index, GLenum pname, GLint *params)
{
    GL_CONTEXT_OR_RETURN();
    if (index >= MIME_GPU_MAX_ATTRIBS) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (pname == GL_CURRENT_VERTEX_ATTRIB) {
        for (unsigned int i = 0; i < 4; ++i)
            params[i] = ctx->generic_type[index] == GL_UNSIGNED_INT ?
                (GLint)ctx->generic_integer[index][i] : (GLint)generic_component(ctx, index, i);
    } else {
        glGetVertexAttribiv(index, pname, params);
    }
}

GLAPI void APIENTRY glGetVertexAttribIuiv(GLuint index, GLenum pname, GLuint *params)
{
    GL_CONTEXT_OR_RETURN();
    if (index >= MIME_GPU_MAX_ATTRIBS) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (pname == GL_CURRENT_VERTEX_ATTRIB) {
        for (unsigned int i = 0; i < 4; ++i)
            params[i] = ctx->generic_type[index] == GL_INT ?
                (GLuint)(GLint)ctx->generic_integer[index][i] : (GLuint)generic_component(ctx, index, i);
    } else {
        GLint value = 0;
        glGetVertexAttribiv(index, pname, &value);
        *params = (GLuint)value;
    }
}

GLAPI void APIENTRY glGetVertexAttribLdv(GLuint index, GLenum pname, GLdouble *params)
{
    GL_CONTEXT_OR_RETURN();
    if (index >= MIME_GPU_MAX_ATTRIBS) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (pname == GL_CURRENT_VERTEX_ATTRIB) {
        for (unsigned int i = 0; i < 4; ++i)
            params[i] = generic_component(ctx, index, i);
    } else {
        GLint value = 0;
        glGetVertexAttribiv(index, pname, &value);
        *params = value;
    }
}

GLAPI void APIENTRY glGetVertexAttribPointerv(GLuint index, GLenum pname, void **pointer)
{
    GL_CONTEXT_OR_RETURN();
    *pointer = index < MIME_GPU_MAX_ATTRIBS ? (void *)ctx->vao->attribs[index].pointer : nullptr;
}

/* ---------------------------------------------------------------- formats */

static uint32_t type_bytes(GLenum type)
{
    switch (type) {
    case GL_BYTE:
    case GL_UNSIGNED_BYTE:
        return 1;
    case GL_SHORT:
    case GL_UNSIGNED_SHORT:
    case GL_HALF_FLOAT:
        return 2;
    case GL_DOUBLE:
        return 8;
    default:
        return 4;
    }
}

static uint32_t element_bytes(const GlVertexAttrib *a)
{
    if (a->type == GL_INT_2_10_10_10_REV || a->type == GL_UNSIGNED_INT_2_10_10_10_REV)
        return 4;
    return (a->size == GL_BGRA ? 4 : (uint32_t)a->size) * type_bytes(a->type);
}

/* the Metal vertex format of an attribute, after any copy. */
static uint8_t vertex_format(const GlVertexAttrib *a)
{
    int n = a->size == GL_BGRA ? 4 : a->size;
    BOOL norm = a->normalized && !a->integer;
    if (a->is_long)
        return (uint8_t)(120 + n - 1);
    switch (a->type) {
    case GL_FLOAT:
    case GL_DOUBLE:
        return (uint8_t)(28 + n - 1);
    case GL_HALF_FLOAT:
        return n == 1 ? 53 : (uint8_t)(25 + n - 2);
    case GL_UNSIGNED_BYTE:
        if (a->size == GL_BGRA)
            return 42;
        if (n == 1)
            return norm ? 47 : 45;
        return (uint8_t)((norm ? 7 : 1) + n - 2);
    case GL_BYTE:
        if (n == 1)
            return norm ? 48 : 46;
        return (uint8_t)((norm ? 10 : 4) + n - 2);
    case GL_UNSIGNED_SHORT:
        if (n == 1)
            return norm ? 51 : 49;
        return (uint8_t)((norm ? 19 : 13) + n - 2);
    case GL_SHORT:
        if (n == 1)
            return norm ? 52 : 50;
        return (uint8_t)((norm ? 22 : 16) + n - 2);
    case GL_INT:
        return (uint8_t)(32 + n - 1);
    case GL_UNSIGNED_INT:
        return (uint8_t)(36 + n - 1);
    case GL_INT_2_10_10_10_REV:
        return 40;
    case GL_UNSIGNED_INT_2_10_10_10_REV:
        return 41;
    default:
        return 31;
    }
}

/* ---------------------------------------------------------------- per draw state */

static uint8_t blend_factor(GLenum f)
{
    switch (f) {
    case GL_ZERO:
        return 0;
    case GL_ONE:
        return 1;
    case GL_SRC_COLOR:
        return 2;
    case GL_ONE_MINUS_SRC_COLOR:
        return 3;
    case GL_SRC_ALPHA:
        return 4;
    case GL_ONE_MINUS_SRC_ALPHA:
        return 5;
    case GL_DST_COLOR:
        return 6;
    case GL_ONE_MINUS_DST_COLOR:
        return 7;
    case GL_DST_ALPHA:
        return 8;
    case GL_ONE_MINUS_DST_ALPHA:
        return 9;
    case GL_SRC_ALPHA_SATURATE:
        return 10;
    case GL_CONSTANT_COLOR:
        return 11;
    case GL_ONE_MINUS_CONSTANT_COLOR:
        return 12;
    case GL_CONSTANT_ALPHA:
        return 13;
    case GL_ONE_MINUS_CONSTANT_ALPHA:
        return 14;
    case GL_SRC1_COLOR:
        return 15;
    case GL_ONE_MINUS_SRC1_COLOR:
        return 16;
    case GL_SRC1_ALPHA:
        return 17;
    case GL_ONE_MINUS_SRC1_ALPHA:
        return 18;
    default:
        return 1;
    }
}

static uint8_t blend_op(GLenum e)
{
    switch (e) {
    case GL_FUNC_SUBTRACT:
        return 1;
    case GL_FUNC_REVERSE_SUBTRACT:
        return 2;
    case GL_MIN:
        return 3;
    case GL_MAX:
        return 4;
    default:
        return 0;
    }
}

static uint8_t compare_op(GLenum f)
{
    switch (f) {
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

static uint8_t stencil_op(GLenum o)
{
    switch (o) {
    case GL_ZERO:
        return 1;
    case GL_REPLACE:
        return 2;
    case GL_INCR:
        return 3;
    case GL_DECR:
        return 4;
    case GL_INVERT:
        return 5;
    case GL_INCR_WRAP:
        return 6;
    case GL_DECR_WRAP:
        return 7;
    default:
        return 0;
    }
}

/* where an attribute's data comes from for this draw. */
typedef struct Source {
    BOOL copied, constant;
    MimeGpuMem mem;
    uint32_t stride;
    uint8_t format;
} Source;

/* copied vertex data starts at vertex rebase, so data bound in place is shifted by as many vertices. */
typedef struct DrawRange {
    uint32_t first, count; /* vertices the draw reads. */
    uint32_t instances, base_instance;
    uint32_t rebase, skip;
} DrawRange;

/* A shader that observes vertex numbers must see the original first and
 * base vertex. Leave space for the prefix, but never read it from the app. */
static void place_copies(const GlProgram *p, const GlVertexInput *in, DrawRange *r, GLint base)
{
    if ((!in->fixed && gl_reads_vertex_id(p)) || (int64_t)base - r->first < INT32_MIN)
        r->skip = r->first;
    else
        r->rebase = r->first;
}

/* Check before forming a pointer, also on 32-bit clients. */
static BOOL address_span(const void *ptr, uint64_t offset, uint64_t size)
{
    uint64_t room = UINTPTR_MAX - (uintptr_t)ptr;
    return offset <= room && (!size || size - 1 <= room - offset);
}

/*
 * integer data feeding a float input is converted to floats in the copy when the host cannot do it on the way: Metal
 * has no normalized 32-bit formats, Vulkan reads integer formats as integers and lacks three component 8 and 16-bit
 * ones on some devices.
 */
static BOOL widened(const GlVertexAttrib *a)
{
    if (a->integer)
        return FALSE;
    switch (a->type) {
    case GL_INT:
    case GL_UNSIGNED_INT:
        return TRUE;
    case GL_BYTE:
    case GL_UNSIGNED_BYTE:
    case GL_SHORT:
    case GL_UNSIGNED_SHORT:
        return a->size == 3 || (a->size != GL_BGRA && !a->normalized);
    default:
        return FALSE;
    }
}

static double widen(const uint8_t *p, GLenum type, BOOL normalized)
{
    switch (type) {
    case GL_BYTE: {
        int8_t v = (int8_t)*p;
        return normalized ? (2.0 * v + 1.0) / 255.0 : v;
    }
    case GL_UNSIGNED_BYTE:
        return normalized ? *p / 255.0 : *p;
    case GL_SHORT: {
        int16_t v;
        memcpy(&v, p, 2);
        return normalized ? (2.0 * v + 1.0) / 65535.0 : v;
    }
    case GL_UNSIGNED_SHORT: {
        uint16_t v;
        memcpy(&v, p, 2);
        return normalized ? v / 65535.0 : v;
    }
    case GL_INT: {
        int32_t v;
        memcpy(&v, p, 4);
        return normalized ? (2.0 * v + 1.0) / 4294967295.0 : v;
    }
    default: {
        uint32_t v;
        memcpy(&v, p, 4);
        return normalized ? v / 4294967295.0 : v;
    }
    }
}

/* copies count vertices starting at first into the stream, tightly packed and aligned. */
static BOOL copy_attrib(const GlVertexAttrib *a, const uint8_t *base, uint32_t first,
                        uint32_t count, uint32_t skip, Source *s)
{
    uint32_t elem = element_bytes(a);
    uint32_t src_stride = a->stride ? (uint32_t)a->stride : elem;
    BOOL dbl = (a->type == GL_DOUBLE && !a->is_long) || widened(a);
    uint32_t out_elem = dbl ? (uint32_t)a->size * 4 : elem;
    uint32_t stride = a->is_long ? (out_elem + 7) & ~7u : (out_elem + 3) & ~3u;
    GlMem mem;
    uint64_t room = (uint64_t)skip + (count ? count : 1);
    uint64_t bytes = count ? (uint64_t)(count - 1) * src_stride + elem : 0;
    if (!address_span(base, (uint64_t)first * src_stride, bytes) ||
        room * stride > MIME_GPU_MAX_BLOCK_SIZE || !gl_stream_alloc(room * stride, 16, &mem))
        return FALSE;
    const uint8_t *src = base + (uint64_t)first * src_stride;
    s->copied = TRUE;
    s->mem = gl_mem(&mem);
    mem.ptr += (uint64_t)skip * stride;
    s->stride = stride;
    if (!dbl && src_stride == elem && stride == elem) {
      memcpy(mem.ptr, src, (SIZE_T)count * elem);
      return TRUE;
    }

    for (uint32_t v = 0; v < count; v++) {
        uint8_t *d = mem.ptr + (uint64_t)v * stride;
        const uint8_t *p = src + (uint64_t)v * src_stride;
        if (a->type == GL_DOUBLE && !a->is_long) {
            for (int c = 0; c < a->size; c++) {
                double x;
                memcpy(&x, p + c * 8, 8);
                float f = (float)x;
                memcpy(d + c * 4, &f, 4);
            }
        } else if (dbl) {
            for (int c = 0; c < a->size; c++) {
                float f = (float)widen(p + c * type_bytes(a->type), a->type, a->normalized);
                memcpy(d + c * 4, &f, 4);
            }
        } else {
            memcpy(d, p, elem);
        }
    }
    if (widened(a))
        s->format = (uint8_t)(28 + a->size - 1);
    return TRUE;
}

/* Promote static data once it survives a batch without edits. */
static MimeGpuMem geometry(GlBuffer *b, uint64_t fence)
{
  MimeGpuMem mem = gl_mem(&b->mem);
  if (!b->gpu_write && !b->mapped && b->usage == GL_STATIC_DRAW &&
      !(b->storage_flags & GL_MAP_PERSISTENT_BIT) &&
      b->size >= 4096 && b->size <= MIME_GPU_MAX_GEOMETRY &&
      (GlDev.features & MIME_GPU_FEATURE_GEOMETRY_CACHE)) {
    if (!b->geometry)
      b->geometry = UINT32_MAX;
    else if (b->geometry == UINT32_MAX && b->last_use != fence) {
      if (++GlDev.next_geometry == UINT32_MAX)
        GlDev.next_geometry = 1;
      b->geometry = GlDev.next_geometry;

      MimeGpuBufferRange *cmd =
        gl_emit(MIME_GPU_CACHE_GEOMETRY, sizeof(*cmd));
      cmd->mem = mem;
      cmd->mem.cache_id = b->geometry;
      cmd->size = b->size;
    }
    if (b->geometry != UINT32_MAX)
      mem.cache_id = b->geometry;
  }
  b->last_use = fence;
  return mem;
}

static BOOL direct_attrib(const GlVertexAttrib *a)
{
  uint32_t mask = a->is_long ? 7 : 3;
  uint32_t stride = a->stride ? (uint32_t)a->stride : element_bytes(a);
  return a->buffer && !((ULONG_PTR)a->pointer & mask) && !(stride & mask) &&
         (a->type != GL_DOUBLE || a->is_long) && !widened(a);
}

static BOOL client_data(uint32_t slot, const void *src, uint64_t size,
                        MimeGpuMem *data)
{
  GlBuffer *buffer = gl_client_array(slot, src, size);
  if (buffer) {
    *data = geometry(buffer, gl_batch_fence());
    return TRUE;
  }

  GlMem mem;
  if (!gl_stream_alloc(size, 16, &mem))
    return FALSE;
  memcpy(mem.ptr, src, (SIZE_T)size);
  *data = gl_mem(&mem);
  return TRUE;
}

/* Interleaved attributes can share one copy of each vertex. */
static BOOL client_vertices(uint32_t slot, const GlVertexInput *in,
                            const DrawRange *r, Source *src, uint32_t *mask)
{
  const GlVertexAttrib *a = &in->attribs[slot];
  uint32_t width = element_bytes(a);
  uint32_t stride = a->stride ? (uint32_t)a->stride : width;
  if (a->divisor || a->is_long || !r->count || r->skip || a->type == GL_DOUBLE ||
      (stride & 3) || stride > 256 || stride < width || widened(a))
    return FALSE;

  uintptr_t lo = (uintptr_t)a->pointer;
  if (width > UINTPTR_MAX - lo)
    return FALSE;
  uintptr_t hi = lo + width;
  uint32_t shared = 0;
  if (stride > width) {
    for (uint32_t m = *mask; m; m &= m - 1) {
      uint32_t l = (uint32_t)__builtin_ctz(m);
      const GlVertexAttrib *b = &in->attribs[l];
      uintptr_t ptr = (uintptr_t)b->pointer;
      if (!b->enabled || b->buffer || !ptr || b->stride != a->stride ||
          b->divisor || b->is_long || b->type == GL_DOUBLE ||
          ((ptr ^ lo) & 3) || widened(b))
        continue;
      uintptr_t start = ptr < lo ? ptr : lo;
      if (element_bytes(b) > UINTPTR_MAX - ptr)
        continue;
      uintptr_t end = ptr + element_bytes(b);
      if (end < hi)
        end = hi;
      if (end - start > stride)
        continue;
      lo = start;
      hi = end;
      shared |= 1u << l;
    }
    if (!shared)
      return FALSE;
  }

  uint64_t size = (uint64_t)(r->count - 1) * stride + (hi - lo);
  if (!address_span((const void *)lo, (uint64_t)r->first * stride, size))
    return FALSE;
  const uint8_t *base = (const uint8_t *)lo + (uint64_t)r->first * stride;
  MimeGpuMem data;
  if (!client_data(slot, base, size, &data))
    return FALSE;

  *mask &= ~shared;
  for (uint32_t m = shared | (1u << slot); m; m &= m - 1) {
    uint32_t l = (uint32_t)__builtin_ctz(m);
    const GlVertexAttrib *b = &in->attribs[l];
    src[l] = (Source){TRUE, FALSE, data, stride, vertex_format(b)};
    src[l].mem.offset += (uintptr_t)b->pointer - lo;
  }
  return TRUE;
}

static BOOL constant_attrib(GlContext *ctx, const GlProgram *p,
                            const GlVertexInput *in, uint32_t slot, Source *s)
{
  s->constant = TRUE;
  s->format = 31;
  if (in->constants && (!in->constant_mask || (in->constant_mask >> slot & 1)))
    return client_data(slot, in->constants[slot], 16, &s->mem);

  for (uint32_t i = 0; i < p->attrib_count; ++i) {
    const GlAttrib *a = &p->attribs[i];
    if (slot - (uint32_t)a->location >= a->slots)
      continue;
    if (a->doubles) {
      s->format = (uint8_t)(119 + a->doubles);
      return client_data(slot, ctx->generic[slot], a->doubles * 8, &s->mem);
    }
    GLenum t = a->type;
    if (t == GL_INT || (t >= GL_INT_VEC2 && t <= GL_INT_VEC4))
      s->format = 35;
    else if (t == GL_UNSIGNED_INT ||
             (t >= GL_UNSIGNED_INT_VEC2 && t <= GL_UNSIGNED_INT_VEC4))
      s->format = 39;
    break;
  }

  union {
    GLint i[4];
    GLuint u[4];
    GLfloat f[4];
  } data;
  for (unsigned i = 0; i < 4; i++) {
    double value = generic_component(ctx, slot, i);
    if (s->format == 35)
      data.i[i] = ctx->generic_type[slot] == GL_UNSIGNED_INT ?
        (GLint)ctx->generic_integer[slot][i] : (GLint)value;
    else if (s->format == 39)
      data.u[i] = ctx->generic_type[slot] == GL_INT ?
        (GLuint)(GLint)ctx->generic_integer[slot][i] : (GLuint)value;
    else
      data.f[i] = (GLfloat)value;
  }
  return client_data(slot, &data, sizeof(data), &s->mem);
}

static BOOL setup_vertices(GlContext *ctx, GlProgram *p, const GlVertexInput *in, const DrawRange *r, Source *src)
{
    if (!in->mask)
        return TRUE;
    uint64_t batch = gl_batch_fence();
    for (uint32_t m = in->mask, l; m;) {
        l = (uint32_t)__builtin_ctz(m);
        m &= m - 1;
        const GlVertexAttrib *a = &in->attribs[l];
        Source *s = &src[l];
        *s = (Source){};
        if (!a->enabled) {
          if (!constant_attrib(ctx, p, in, l, s))
            return FALSE;
          continue;
        }
        s->format = vertex_format(a);
        uint32_t elem = element_bytes(a);
        uint32_t stride = a->stride ? (uint32_t)a->stride : elem;
        uint32_t first = a->divisor ? r->base_instance : r->first;
        uint32_t count = r->count;
        if (a->divisor)
            count = r->instances / a->divisor + (r->instances % a->divisor != 0);
        uint32_t skip = a->divisor ? r->base_instance : r->skip;
        if (count && count - 1 > UINT32_MAX - first)
            return FALSE;
        if (a->buffer) {
            GlBuffer *b = gl_buffer(ctx, a->buffer);
            if (!b || !b->mem.ptr)
                return FALSE;
            uint64_t offset = (uint64_t)(ULONG_PTR)a->pointer;
            if (offset > b->size)
                return FALSE;
            if (direct_attrib(a)) {
                s->mem = geometry(b, batch);
                s->mem.offset += offset;
                if (!a->divisor)
                    s->mem.offset += (uint64_t)r->rebase * stride;
                s->stride = stride;
                continue;
            }
            uint64_t end = count ? ((uint64_t)first + count - 1) * stride + elem : 0;
            if (end > b->size - offset ||
                !copy_attrib(a, b->mem.ptr + offset, first, count, skip, s))
                return FALSE;
            continue;
        }
        if (!a->pointer)
            return FALSE;
        if (client_vertices(l, in, r, src, &m))
          continue;
        if (!copy_attrib(a, a->pointer, first, count, skip, s))
            return FALSE;
    }
    return TRUE;
}

/* Resolve GPU writes before allocating any temporary vertex data.
 * Waiting can close the batch that owns those allocations. */
static BOOL prepare_copies(GlContext *ctx, const GlVertexInput *in)
{
  BOOL rebase = FALSE;
  for (uint32_t m = in->mask; m; m &= m - 1) {
    const GlVertexAttrib *a = &in->attribs[__builtin_ctz(m)];
    if (!a->enabled || direct_attrib(a))
      continue;
    if (a->buffer) {
      GlBuffer *b = gl_buffer(ctx, a->buffer);
      if (b)
        gl_buffer_read_ready(b);
    }
    if (!a->divisor)
      rebase = TRUE;
  }
  return rebase;
}

static BOOL target_matches_pipeline(const GlContext *ctx)
{
  const MimeGpuPipelineDesc *d = &ctx->pipeline_desc;
  const GlTarget *t = &ctx->target;
  uint32_t samples = t->samples ? t->samples : 1;
  if (d->depth_format != t->depth_format ||
      d->stencil_format != t->stencil_format ||
      d->samples != samples)
    return FALSE;
  for (int i = 0; i < MIME_GPU_MAX_COLORS; i++) {
    if (d->color[i].format != t->color_format[i])
      return FALSE;
  }
  return TRUE;
}

static BOOL same_program(const GlContext *ctx, const GlProgram *p,
                         const GlVertexInput *in)
{
  const MimeGpuPipelineDesc *d = &ctx->pipeline_desc;
  if (!ctx->pipeline_id || (ctx->dirty & DIRTY_PIPELINE) ||
      d->program != p->id || d->program_serial != p->serial ||
      d->provoking_last != in->provoking_last ||
      ctx->pipeline_mask != in->mask)
    return FALSE;
  if ((ctx->dirty & DIRTY_TARGET) && !target_matches_pipeline(ctx))
    return FALSE;
  return TRUE;
}

static BOOL same_pipeline(const GlContext *ctx, const GlProgram *p,
                          const GlVertexInput *in, const Source *src)
{
  if (!same_program(ctx, p, in))
    return FALSE;
  const MimeGpuPipelineDesc *d = &ctx->pipeline_desc;

  for (uint32_t m = in->mask; m; m &= m - 1) {
    uint32_t l = (uint32_t)__builtin_ctz(m);
    uint32_t divisor = src[l].constant ? 0 : in->attribs[l].divisor;
    if (d->attribs[l].format != src[l].format ||
        d->layouts[l].stride != src[l].stride ||
        d->layouts[l].instance_divisor != divisor)
      return FALSE;
  }

  return TRUE;
}

static void emit_pipeline(GlContext *ctx, GlProgram *p, const GlVertexInput *in, const Source *src)
{
    if (same_pipeline(ctx, p, in, src))
        return;

    MimeGpuPipelineDesc d;
    memset(&d, 0, sizeof(d));
    d.program = p->id;
    d.program_serial = p->serial;
    const GlTarget *t = &ctx->target;
    uint8_t logic = gl_logic_op(ctx);
    for (int i = 0; i < MIME_GPU_MAX_COLORS; i++) {
        MimeGpuColorTarget *c = &d.color[i];
        c->format = t->color_format[i];
        if (!c->format)
            continue;
        const GLboolean *m = gl_color_mask_at(ctx, (unsigned)i);
        c->write_mask = (uint8_t)((m[0] ? 8 : 0) | (m[1] ? 4 : 0) | (m[2] ? 2 : 0) | (m[3] ? 1 : 0));
        c->logic_op = logic;
        const GlBlend *blend = gl_blend_at(ctx, (unsigned)i);
        if (blend->enabled && !logic) {
            c->blend = 1;
            c->rgb_op = blend_op(blend->eq_rgb);
            c->alpha_op = blend_op(blend->eq_alpha);
            c->src_rgb = blend_factor(blend->src_rgb);
            c->dst_rgb = blend_factor(blend->dst_rgb);
            c->src_alpha = blend_factor(blend->src_alpha);
            c->dst_alpha = blend_factor(blend->dst_alpha);
        }
    }
    d.depth_format = t->depth_format;
    d.stencil_format = t->stencil_format;
    d.samples = t->samples ? t->samples : 1;
    d.topology = (uint16_t)gl_pipeline_topology(ctx, p);
    d.provoking_last = in->provoking_last;
    for (uint32_t m = in->mask; m; m &= m - 1) {
        uint32_t l = (uint32_t)__builtin_ctz(m);
        d.attribs[l].format = src[l].format;
        d.attribs[l].slot = (uint8_t)l;
        d.layouts[l].stride = src[l].constant ? 0 : src[l].stride;
        d.layouts[l].instance_divisor = src[l].constant ? 0 : in->attribs[l].divisor;
    }
    ctx->pipeline_mask = in->mask;
    if (ctx->pipeline_id && !memcmp(&d, &ctx->pipeline_desc, sizeof(d)))
        return;
    BOOL created;
    uint32_t id = (uint32_t)gl_cache_lookup(ID_PIPELINE, &d, sizeof(d), &created);
    if (created) {
        MimeGpuPipelineCreate *c = gl_emit(MIME_GPU_PIPELINE_CREATE, sizeof(MimeGpuPipelineCreate));
        c->id = id;
        c->desc = d;
    }
    ctx->pipeline_desc = d;
    if (id != ctx->pipeline_id) {
        MimeGpuObject *o = gl_emit(MIME_GPU_SET_PIPELINE, sizeof(MimeGpuObject));
        o->id = id;
        ctx->pipeline_id = id;
    }
}

static void emit_depth(GlContext *ctx)
{
    MimeGpuDepthStencilCreate d;
    memset(&d, 0, sizeof(d));
    BOOL depth = ctx->depth_test && ctx->target.depth_format;
    d.depth_func = depth ? compare_op(ctx->depth_func) : 7;
    d.depth_write = depth && ctx->depth_mask;
    d.stencil = ctx->stencil_test && ctx->target.stencil_format;
    if (d.stencil) {
        MimeGpuStencilFace *faces[2] = {&d.front, &d.back};
        for (int f = 0; f < 2; f++) {
            faces[f]->func = compare_op(ctx->stencil_func[f]);
            faces[f]->fail = stencil_op(ctx->stencil_fail[f]);
            faces[f]->depth_fail = stencil_op(ctx->stencil_zfail[f]);
            faces[f]->pass = stencil_op(ctx->stencil_zpass[f]);
            faces[f]->read_mask = (uint8_t)ctx->stencil_value_mask[f];
            faces[f]->write_mask = (uint8_t)ctx->stencil_write_mask[f];
        }
    }
    uint32_t front_ref = (uint32_t)ctx->stencil_ref[0];
    uint32_t back_ref = (uint32_t)ctx->stencil_ref[1];
    if (ctx->depth_sent_valid && ctx->depth_id == ctx->depth_sent_id &&
        front_ref == ctx->depth_sent_front_ref && back_ref == ctx->depth_sent_back_ref &&
        memcmp((uint8_t *)&d + sizeof(MimeGpuCmd), (uint8_t *)&ctx->depth_sent_key + sizeof(MimeGpuCmd),
               sizeof(d) - sizeof(MimeGpuCmd)) == 0)
        return;
    BOOL created;
    uint32_t id = (uint32_t)gl_cache_lookup(ID_DEPTH_STENCIL, (uint8_t *)&d + sizeof(MimeGpuCmd),
                                            sizeof(d) - sizeof(MimeGpuCmd), &created);
    if (created) {
        MimeGpuDepthStencilCreate *c = gl_emit(MIME_GPU_DEPTH_STENCIL_CREATE, sizeof(d));
        memcpy((uint8_t *)c + sizeof(MimeGpuCmd), (uint8_t *)&d + sizeof(MimeGpuCmd), sizeof(d) - sizeof(MimeGpuCmd));
        c->id = id;
    }
    MimeGpuSetDepthStencil *s = gl_emit(MIME_GPU_SET_DEPTH_STENCIL, sizeof(MimeGpuSetDepthStencil));
    s->id = id;
    s->front_ref = front_ref;
    s->back_ref = back_ref;
    ctx->depth_id = id;
    ctx->depth_sent_key = d;
    ctx->depth_sent_id = id;
    ctx->depth_sent_front_ref = front_ref;
    ctx->depth_sent_back_ref = back_ref;
    ctx->depth_sent_valid = TRUE;
}

static void emit_raster(GlContext *ctx)
{
    MimeGpuSetRaster *r = gl_emit(MIME_GPU_SET_RASTER, sizeof(MimeGpuSetRaster));
    r->cull = !ctx->cull_face ? 0 : ctx->cull_mode == GL_FRONT ? 1 : ctx->cull_mode == GL_BACK ? 2 : 0;
    /* rows are flipped on the way to Metal, which reverses the winding. */
    r->winding = ctx->front_face == GL_CCW ? 0 : 1;
    r->fill = ctx->polygon_mode == GL_POINT ? 2 : ctx->polygon_mode == GL_LINE ? 1 : 0;
    r->depth_clip = (!ctx->depth_clamp ? 1 : 0) | (ctx->st.rasterizer_discard ? 2 : 0);
    if (!ctx->ff.window_draw) {
        /* the rows are flipped by the viewport and the facing is the one in clip space. */
        if (ctx->clip_upper_left)
            r->winding ^= 1;
        r->zero_to_one = ctx->clip_zero_to_one;
        r->clip_mask = ctx->ff.clip_mask;
        r->line_width = ctx->line_width > 0.0f ? ctx->line_width : 1.0f;
    } else {
        r->line_width = 1.0f;
    }
    BOOL offset_on = ctx->polygon_mode == GL_POINT  ? ctx->polygon_offset_point
                     : ctx->polygon_mode == GL_LINE ? ctx->polygon_offset_line
                                                    : ctx->polygon_offset_fill;
    if (offset_on) {
        r->depth_bias = ctx->offset_units;
        r->slope_scale = ctx->offset_factor;
        r->bias_clamp = ctx->offset_clamp;
    }
}

static void emit_textures(GlContext *ctx, GlProgram *p)
{
    for (GlUniform *u = p->samplers; u; u = u->next) {
        for (GLint e = 0; e < u->size; e++) {
            GlTexture *t = gl_unit_texture(ctx, (GLuint)u->units[e], u->type);
            uint32_t id, sampler;
            if (gl_texture_ready(ctx, t)) {
                id = t->id;
                sampler = gl_unit_sampler(ctx, (GLuint)u->units[e], t);
            } else {
                id = gl_dummy_texture(ctx);
                static GlTexture plain;
                if (!plain.sampler.mag_filter) {
                    plain.sampler.min_filter = plain.sampler.mag_filter = GL_NEAREST;
                    plain.sampler.wrap_s = plain.sampler.wrap_t = plain.sampler.wrap_r = GL_CLAMP_TO_EDGE;
                    plain.sampler.max_lod = 1000;
                    plain.levels = 1;
                }
                sampler = gl_texture_sampler(&plain);
            }
            for (int s = 0; s < MIME_GPU_STAGES; s++) {
                if (u->texture[s] < 0)
                    continue;
                uint32_t index = (uint32_t)u->texture[s] + (uint32_t)e;
                if (index >= MIME_GPU_MAX_TEXTURES)
                    continue;
                if (ctx->bound_tex[s][index].id == id && ctx->bound_tex[s][index].sampler == sampler)
                    continue;
                MimeGpuSetTexture *c = gl_emit(MIME_GPU_SET_TEXTURE, sizeof(MimeGpuSetTexture));
                c->stage = (uint8_t)s;
                c->index = (uint8_t)index;
                c->id = id;
                c->sampler = sampler;
                ctx->bound_tex[s][index].id = id;
                ctx->bound_tex[s][index].sampler = sampler;
            }
        }
    }
}

static void emit_uniforms(GlContext *ctx, GlProgram *p)
{
  if (ctx->uniforms_of == p && ctx->uniforms_serial == p->serial &&
      !p->ublock_dirty)
    return;

  uint32_t n = p->ublock_size > 4096 ? 4096 : p->ublock_size;
  if (n) {
    MimeGpuSetUniforms *u = gl_emit(MIME_GPU_SET_UNIFORMS, sizeof(*u) + n);
    u->bytes = n;
    memcpy(u + 1, p->ublock, n);
  }

  p->ublock_dirty = FALSE;
  ctx->uniforms_of = p;
  ctx->uniforms_serial = p->serial;
}

static BOOL emit_blocks(GlContext *ctx, GlProgram *p)
{
  for (uint32_t i = 0; i < p->block_count; i++) {
    GlUniformBlock *block = &p->blocks[i];
    GlBufferBinding *binding = &ctx->uniform_bindings[block->binding];
    GlBuffer *buffer = gl_buffer(ctx, binding->name);
    if (!buffer || !buffer->mem.ptr || binding->offset > buffer->size ||
        block->bytes > buffer->size - binding->offset ||
        (!p->compute &&
         ((!binding->whole && block->bytes > binding->size) ||
          (buffer->mapped && !(buffer->map_access & GL_MAP_PERSISTENT_BIT))))) {
      if (p->compute)
        continue;
      gl_error(ctx, GL_INVALID_OPERATION);
      return FALSE;
    }

    buffer->last_use = gl_batch_fence();
    MimeGpuMem mem = gl_mem(&buffer->mem);
    mem.offset += binding->offset;
    MimeGpuSetUniformBuffer *last = &GlDev.blocks[i];
    if (last->stages == block->stages && last->mem.block == mem.block &&
        last->mem.offset == mem.offset)
      continue;

    MimeGpuSetUniformBuffer *cmd =
        gl_emit(MIME_GPU_SET_UNIFORM_BUFFER, sizeof(*cmd));
    cmd->slot = i;
    cmd->stages = block->stages;
    cmd->mem = mem;
    *last = *cmd;
  }
  return TRUE;
}

static BOOL check_vertices(GlContext *ctx, const GlVertexInput *in,
                           uint64_t fence)
{
  for (uint32_t m = in->mask; m; m &= m - 1) {
    uint32_t l = (uint32_t)__builtin_ctz(m);
    const GlVertexAttrib *a = &in->attribs[l];
    GlBuffer *b = gl_buffer(ctx, a->buffer);
    if (!b || !b->mem.ptr)
      return FALSE;
    MimeGpuMem mem = geometry(b, fence);
    mem.offset += (ULONG_PTR)a->pointer;
    if (memcmp(&ctx->bound_vb[l], &mem, sizeof(mem)))
      return FALSE;
  }
  __atomic_store_n(&GlDev.vertex_fence, fence, __ATOMIC_RELEASE);
  return TRUE;
}

FORCEINLINE BOOL reuse_vertices(GlContext *ctx, GlProgram *p,
                                const GlVertexInput *in)
{
  if (!same_program(ctx, p, in))
    return FALSE;
  if (!in->mask)
    return TRUE;
  if (!ctx->direct_vertices || (ctx->dirty & DIRTY_VERTEX) ||
      in->attribs != ctx->vao->attribs)
    return FALSE;

  /* The first draw in a batch marks each buffer in use until its fence. */
  uint64_t fence = gl_batch_fence();
  if (__atomic_load_n(&GlDev.vertex_fence, __ATOMIC_ACQUIRE) == fence)
    return TRUE;
  return check_vertices(ctx, in, fence);
}

static void prepare_state(GlContext *ctx, GlProgram *p,
                          const GlVertexInput *in, const Source *src)
{
  uint32_t dirty = ctx->dirty;
  if (src)
    emit_pipeline(ctx, p, in, src);
  if ((dirty & DIRTY_DEPTH) || !ctx->depth_id)
    emit_depth(ctx);
  if (dirty & DIRTY_RASTER)
    emit_raster(ctx);
  if (dirty & DIRTY_VIEWPORT) {
    MimeGpuSetViewport *v =
        gl_emit(MIME_GPU_SET_VIEWPORT, sizeof(MimeGpuSetViewport));
    v->x = (float)ctx->viewport[0];
    v->y = (float)ctx->viewport[1];
    v->width = (float)ctx->viewport[2];
    v->height = (float)ctx->viewport[3];
    if (ctx->clip_upper_left && !ctx->ff.window_draw && v->height > 0) {
      v->y += v->height;
      v->height = -v->height;
    }
    v->znear = (float)ctx->depth_range[0];
    v->zfar = (float)ctx->depth_range[1];
  }
  if (dirty & DIRTY_SCISSOR) {
    MimeGpuRect *r = gl_emit(MIME_GPU_SET_SCISSOR, sizeof(MimeGpuRect));
    if (ctx->scissor_test) {
      r->x = ctx->scissor[0];
      r->y = ctx->scissor[1];
      r->width = (uint32_t)ctx->scissor[2];
      r->height = (uint32_t)ctx->scissor[3];
    }
    else {
      r->width = ctx->target.width;
      r->height = ctx->target.height;
    }
  }
  if (dirty & (DIRTY_VIEWPORT | DIRTY_SCISSOR))
    gl_stage_emit_viewports(ctx, dirty);
  if (ctx->st.xfb && ctx->st.xfb->active)
    gl_xfb_prepare(ctx);
  if (dirty & DIRTY_BLEND_COLOR) {
    MimeGpuSetBlendColor *b =
        gl_emit(MIME_GPU_SET_BLEND_COLOR, sizeof(MimeGpuSetBlendColor));
    memcpy(b->rgba, ctx->blend_color, sizeof(b->rgba));
  }
  emit_uniforms(ctx, p);
  if (dirty & (DIRTY_TEXTURES | DIRTY_PIPELINE))
    emit_textures(ctx, p);
  if (p->storage_count || p->counter_buffer_count)
    gl_emit_storage(ctx, p);
  if (p->images)
    gl_emit_images(ctx, p);

  if (src) {
    __atomic_store_n(&GlDev.vertex_fence, 0, __ATOMIC_RELEASE);
    ctx->direct_vertices = in->attribs == ctx->vao->attribs;
    for (uint32_t m = in->mask; m; m &= m - 1) {
      uint32_t l = (uint32_t)__builtin_ctz(m);
      if (src[l].copied || src[l].constant)
        ctx->direct_vertices = FALSE;
      if (!memcmp(&ctx->bound_vb[l], &src[l].mem, sizeof(MimeGpuMem)))
        continue;

      MimeGpuSetVertexBuffer *v =
          gl_emit(MIME_GPU_SET_VERTEX_BUFFER, sizeof(*v));
      v->slot = l;
      v->mem = src[l].mem;
      ctx->bound_vb[l] = src[l].mem;
    }
  }
  ctx->dirty = 0;
}

FORCEINLINE BOOL prepare(GlContext *ctx, GlProgram *p, const GlVertexInput *in,
                         const Source *src)
{
  if (p->block_count && !emit_blocks(ctx, p))
    return FALSE;

  if (!(ctx->dirty & ~(DIRTY_UNIFORMS | DIRTY_TARGET)) && !src &&
      ctx->depth_id && !p->images && !p->storage_count &&
      !p->counter_buffer_count && !(ctx->st.xfb && ctx->st.xfb->active)) {
    emit_uniforms(ctx, p);
    ctx->dirty = 0;
    return TRUE;
  }
  prepare_state(ctx, p, in, src);
  return TRUE;
}

void gl_emit_compute_state(GlContext *ctx, GlProgram *p)
{
  emit_uniforms(ctx, p);
  emit_textures(ctx, p);
  emit_blocks(ctx, p);
}

/* ---------------------------------------------------------------- draws */

static uint32_t mtl_primitive(GLenum mode)
{
    if (mode > GL_POLYGON)
        return gl_primitive_of(mode);
    switch (mode) {
    case GL_POINTS:
        return 0;
    case GL_LINES:
        return 1;
    case GL_LINE_STRIP:
        return 2;
    case GL_TRIANGLE_STRIP:
    case GL_QUAD_STRIP:
        return 4;
    default:
        return 3;
    }
}

static uint32_t read_index(const void *indices, GLenum type, uint32_t i)
{
    switch (type) {
    case GL_UNSIGNED_BYTE:
        return ((const uint8_t *)indices)[i];
    case GL_UNSIGNED_SHORT: {
        uint16_t value;
        memcpy(&value, (const uint8_t *)indices + (SIZE_T)i * sizeof(value), sizeof(value));
        return value;
    }
    default: {
        uint32_t value;
        memcpy(&value, (const uint8_t *)indices + (SIZE_T)i * sizeof(value), sizeof(value));
        return value;
    }
    }
}

static BOOL needs_conversion(GLenum mode, GlIndexOrder order)
{
  switch (mode) {
    case GL_LINE_LOOP:
    case GL_TRIANGLE_FAN:
    case GL_POLYGON:
    case GL_QUADS:
    case GL_QUAD_STRIP:
      return TRUE;
    case GL_LINES:
    case GL_LINE_STRIP:
    case GL_TRIANGLES:
    case GL_TRIANGLE_STRIP:
      return order != INDEX_KEEP;
    default:
      return FALSE;
  }
}

static uint64_t converted_count(GLenum mode, BOOL last, uint64_t count,
                                uint32_t *primitive)
{
  *primitive = 3;
  switch (mode) {
    case GL_TRIANGLE_FAN:
    case GL_POLYGON:
    case GL_TRIANGLE_STRIP:
      return count >= 3 ? (count - 2) * 3 : 0;
    case GL_TRIANGLES:
      return count / 3 * 3;
    case GL_QUADS:
      return count / 4 * 6;
    case GL_QUAD_STRIP:
      return count >= 4 ? (count / 2 - 1) * 6 : 0;
    case GL_LINES:
      *primitive = 1;
      return count / 2 * 2;
    case GL_LINE_STRIP:
      *primitive = 1;
      return count >= 2 ? (count - 1) * 2 : 0;
    case GL_LINE_LOOP:
      *primitive = last ? 1 : 2;
      return count < 2 ? 0 : last ? count * 2 : count + 1;
    default:
      return 0;
  }
}

/* Put the provoking vertex first without changing the winding. The caller
 * reserves converted_count() entries for each separate run. */
static uint32_t write_primitive(GLenum mode, GlIndexOrder order, const void *indices,
                                GLenum type, uint32_t first, uint32_t count, uint32_t *d)
{
  BOOL last = order == INDEX_LAST;
#define IDX(i) (indices ? read_index(indices, type, (i)) : first + (i))
  uint32_t k = 0;
  switch (mode) {
    case GL_LINE_LOOP:
      if (!last) {
        for (uint32_t i = 0; i < count; i++)
          d[k++] = IDX(i);
        d[k++] = IDX(0);
        break;
      }
      for (uint32_t i = 0; i + 1 < count; i++) {
        d[k++] = IDX(i + 1);
        d[k++] = IDX(i);
      }
      d[k++] = IDX(0);
      d[k++] = IDX(count - 1);
      break;
    case GL_LINES:
    case GL_LINE_STRIP:
      for (uint32_t i = 0; i + 1 < count; i += mode == GL_LINES ? 2 : 1) {
        d[k++] = IDX(i + 1);
        d[k++] = IDX(i);
      }
      break;
    case GL_TRIANGLES:
      for (uint32_t i = 0; i + 2 < count; i += 3) {
        d[k++] = IDX(i + 2);
        d[k++] = IDX(i);
        d[k++] = IDX(i + 1);
      }
      break;
    case GL_TRIANGLE_STRIP:
      for (uint32_t i = 0; i + 2 < count; i++) {
        d[k++] = IDX(i + 2);
        d[k++] = IDX(i + (i & 1 ? 1 : 0));
        d[k++] = IDX(i + (i & 1 ? 0 : 1));
      }
      break;
    case GL_TRIANGLE_FAN:
    case GL_POLYGON:
      for (uint32_t i = 1; i + 1 < count; i++) {
        if (order == INDEX_FIRST) {
          d[k++] = IDX(i);
          d[k++] = IDX(i + 1);
          d[k++] = IDX(0);
        }
        else if (last) {
          d[k++] = IDX(i + 1);
          d[k++] = IDX(0);
          d[k++] = IDX(i);
        }
        else {
          d[k++] = IDX(0);
          d[k++] = IDX(i);
          d[k++] = IDX(i + 1);
        }
      }
      break;
    case GL_QUADS:
    case GL_QUAD_STRIP: {
      /* Both triangles of a quad must share its provoking vertex. */
      static const uint8_t quads[2][6] = {
        {0, 1, 2, 0, 2, 3}, {3, 0, 1, 3, 1, 2}
      };
      static const uint8_t strips[2][6] = {
        {0, 1, 3, 0, 3, 2}, {3, 0, 1, 3, 2, 0}
      };
      BOOL strip = mode == GL_QUAD_STRIP;
      const uint8_t *corners = strip ? strips[last] : quads[last];
      for (uint32_t q = 0; q + 3 < count; q += strip ? 2 : 4) {
        for (unsigned j = 0; j < 6; j++)
          d[k++] = IDX(q + corners[j]);
      }
      break;
    }
  }
#undef IDX
  return k;
}

static BOOL convert_primitive(GLenum mode, GlIndexOrder order,
                              const void *indices, GLenum type,
                              uint32_t first, uint32_t count, GlMem *out,
                              uint32_t *out_count, uint32_t *primitive)
{
  BOOL last = order == INDEX_LAST;
  uint64_t n = converted_count(mode, last, count, primitive);
  if (!n || n > UINT32_MAX || !gl_stream_alloc(n * 4, 16, out))
    return FALSE;
  *out_count = write_primitive(mode, order, indices, type, first, count, (uint32_t *)out->ptr);
  return TRUE;
}

FORCEINLINE GlProgram *begin_draw(GlContext *ctx, GlVertexInput *in,
                                  BOOL immediate, GLenum mode)
{
  GlProgram *p = ctx->current_program;
  if (ctx->st.skip)
    return nullptr;
  if (!p && ctx->st.pipeline && !immediate)
    p = gl_pipeline_resolve(ctx);
  if (!p && mode > GL_POLYGON) {
    gl_error(ctx, GL_INVALID_OPERATION);
    return nullptr;
  }

  in->constant_mask = 0;
  if (p) {
    /* The linker supplies the stage and vertex masks. */
    if (!gl_program_ready(p) || (immediate && !p->cg_attribs) ||
        !gl_draw_mode_fits(ctx, p, mode))
      return nullptr;
    in->attribs = ctx->vao->attribs;
    in->mask = p->attrib_mask;
    in->constants = nullptr;
    in->fixed = FALSE;
    if (p->cg_attribs)
      gl_cg_input(ctx, p, in);
  }
  else {
    p = gl_ff_begin_draw(ctx, in, immediate, mode);
    if (!p)
      return nullptr;
  }
  /* Quads need one provoking vertex for both triangles. Polygons
   * always take the first vertex. Other draws can use native selection,
   * also when nothing is flat: it moves the depth of a pixel by a bit, and
   * a pass over the same surface can be flat. */
  BOOL last = ctx->provoking_vertex == GL_LAST_VERTEX_CONVENTION;
  BOOL quad = mode == GL_QUADS || mode == GL_QUAD_STRIP;
  in->provoking_last = last && !quad && mode != GL_POLYGON &&
                       gl_host_has(MIME_GPU_FEATURE_PROVOKING_LAST);
  in->order = INDEX_KEEP;
  BOOL flat = in->fixed ? ctx->ff.shade_model == GL_FLAT : p->flat_inputs;
  if (flat && mode != GL_POLYGON && !in->provoking_last) {
    if (!p->stage.control_vertices && !p->stage.geometry_vertices) {
      if (last)
        in->order = INDEX_LAST;
      else if (mode == GL_TRIANGLE_FAN || mode == GL_QUAD_STRIP)
        in->order = INDEX_FIRST;
    }
  }
  if (ctx->cull_face && ctx->cull_mode == GL_FRONT_AND_BACK)
    return nullptr;
  gl_begin_pass(ctx);
  if (!ctx->pass_open)
    return nullptr;
  if (in->fixed)
    gl_ff_prepare(ctx, p);
  else if (p->cg_slots)
    gl_cg_prepare(ctx, p);
  return p;
}

static void draw_arrays(GLenum mode, GLint first, GLsizei count,
                        GLsizei instances, GLuint base_instance)
{
  GL_CONTEXT_OR_RETURN();
  if (first < 0 || count < 0 || instances < 0) {
    gl_error(ctx, GL_INVALID_VALUE);
    return;
  }
  if (!gl_draw_mode_valid(ctx, mode)) {
    gl_error(ctx, GL_INVALID_ENUM);
    return;
  }
  if (!count || !instances)
    return;
  if (gl_lines_wanted(ctx, mode)) {
    if ((uint32_t)(count - 1) > (uint32_t)(INT32_MAX - first) ||
        (uint64_t)count * sizeof(GlFfVertex) > UINTPTR_MAX) {
      gl_error(ctx, GL_INVALID_VALUE);
      return;
    }
    gl_lines_draw_arrays(ctx, mode, first, count);
    return;
  }
  gl_device_lock();
  GlVertexInput in;
  GlProgram *p = begin_draw(ctx, &in, FALSE, mode);
  if (!p) {
    gl_device_unlock();
    return;
  }
  DrawRange r = {(uint32_t)first, (uint32_t)count, (uint32_t)instances,
                 base_instance, 0, 0};
  BOOL bound = reuse_vertices(ctx, p, &in);
  BOOL copy = !bound && prepare_copies(ctx, &in);
  if (copy)
    place_copies(p, &in, &r, 0);
  Source src[MIME_GPU_MAX_ATTRIBS];
  if ((!bound && !setup_vertices(ctx, p, &in, &r, src)) ||
      !prepare(ctx, p, &in, bound ? nullptr : src)) {
    gl_device_unlock();
    return;
  }
  uint32_t start = r.first - r.rebase;
  if (needs_conversion(mode, in.order)) {
    GlMem idx;
    uint32_t n, prim;
    if (convert_primitive(mode, in.order, nullptr, 0, start, r.count, &idx, &n,
                          &prim)) {
      MimeGpuDrawIndexed *d =
          gl_emit(MIME_GPU_DRAW_INDEXED, sizeof(MimeGpuDrawIndexed));
      d->primitive = prim;
      d->count = n;
      d->index_type = 1;
      d->instances = r.instances;
      d->base_instance = base_instance;
      d->indices = gl_mem(&idx);
    }
  }
  else {
    MimeGpuDraw *d = gl_emit(MIME_GPU_DRAW, sizeof(MimeGpuDraw));
    d->primitive = mtl_primitive(mode);
    d->first = start;
    d->count = r.count;
    d->instances = r.instances;
    d->base_instance = base_instance;
  }
  gl_device_unlock();
}

GLAPI void APIENTRY glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    draw_arrays(mode, first, count, 1, 0);
}

GLAPI void APIENTRY glDrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei instances)
{
    draw_arrays(mode, first, count, instances, 0);
}

GLAPI void APIENTRY glDrawArraysInstancedBaseInstance(GLenum mode, GLint first, GLsizei count, GLsizei instances,
                                                      GLuint base_instance)
{
    draw_arrays(mode, first, count, instances, base_instance);
}

typedef struct DrawArraysCommand {
  GLuint count, instances, first, base_instance;
} DrawArraysCommand;

typedef struct DrawElementsCommand {
  GLuint count, instances, first_index;
  GLint base_vertex;
  GLuint base_instance;
} DrawElementsCommand;

typedef struct DrawList {
  const GLint *first, *base;
  const GLsizei *count;
  const void *const *indices;
  GlBuffer *commands, *parameter;
  uint64_t offset, parameter_offset;
  uint32_t stride;
} DrawList;

static BOOL upload_draws(GlMem *mem, const DrawList *list, uint32_t n,
                         uint32_t size, uint32_t stride)
{
  if (!gl_stream_alloc((uint64_t)n * stride, 16, mem))
    return FALSE;
  if (size) {
    DrawElementsCommand *cmd = (DrawElementsCommand *)mem->ptr;
    for (uint32_t i = 0; i < n; i++) {
      cmd[i].count = list->count[i];
      cmd[i].instances = 1;
      cmd[i].first_index = (uint32_t)(ULONG_PTR)list->indices[i] / size;
      cmd[i].base_vertex = list->base ? list->base[i] : 0;
      cmd[i].base_instance = 0;
    }
  }
  else {
    DrawArraysCommand *cmd = (DrawArraysCommand *)mem->ptr;
    for (uint32_t i = 0; i < n; i++)
      cmd[i] = (DrawArraysCommand){list->count[i], 1, list->first[i], 0};
  }
  return TRUE;
}

static MimeGpuMem draw_source(GlBuffer *b, uint64_t offset)
{
  b->last_use = gl_batch_fence();
  MimeGpuMem mem = gl_mem(&b->mem);
  mem.offset += offset;
  return mem;
}

/* Indirect draws use the same command layout in OpenGL and Vulkan.
 * Layouts that need client data still need per-draw vertex ranges. */
static BOOL draw_list(GlContext *ctx, GLenum mode, GLenum type, GLsizei n,
                      const DrawList *list)
{
  if (n <= 0 || !ctx->current_program ||
      !gl_host_has(MIME_GPU_FEATURE_INDIRECT) ||
      (uint32_t)n > GlDev.hdr->max_draws || !gl_draw_mode_valid(ctx, mode) ||
      needs_conversion(mode, INDEX_KEEP) ||
      (type && ctx->primitive_restart && !ctx->primitive_restart_fixed) ||
      (ctx->st.xfb && ctx->st.xfb->active))
    return FALSE;
  uint32_t stride = type ? sizeof(DrawElementsCommand) :
                           sizeof(DrawArraysCommand);
  if (list->commands) {
    if (list->stride < stride)
      return FALSE;
    stride = list->stride;
  }
  else if (n < 16 || (uint64_t)n * stride > MIME_GPU_MAX_BLOCK_SIZE) {
    return FALSE;
  }

  GlBuffer *eb = nullptr;
  uint32_t size = 0;
  if (type) {
    if (!ctx->vao->element_buffer || (type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_INT))
      return FALSE;
    /* The native path uses a fixed restart marker for strips. A 16-bit
     * draw with restart off needs the widening in draw_element_run. */
    if (type == GL_UNSIGNED_SHORT && !ctx->primitive_restart_fixed &&
        (mode == GL_LINE_STRIP || mode == GL_TRIANGLE_STRIP ||
         mode == GL_LINE_STRIP_ADJACENCY || mode == GL_TRIANGLE_STRIP_ADJACENCY))
      return FALSE;
    eb = gl_buffer(ctx, ctx->vao->element_buffer);
    if (!eb || !eb->mem.ptr)
      return FALSE;
    size = type == GL_UNSIGNED_SHORT ? 2 : 4;
  }
  if (!list->commands) {
    for (GLsizei i = 0; i < n; i++) {
      if (list->count[i] < 0 || (!eb && list->first[i] < 0))
        return FALSE;
      if (eb) {
        uint64_t off = (ULONG_PTR)list->indices[i];
        if ((off & (size - 1)) || off > eb->size ||
            (uint64_t)list->count[i] * size > eb->size - off)
          return FALSE;
      }
    }
  }

  gl_device_lock();
  GlVertexInput in;
  GlProgram *p = begin_draw(ctx, &in, FALSE, mode);
  if (!p)
    goto done;
  if (needs_conversion(mode, in.order))
    goto fallback;
  BOOL local = list->commands && gl_buffer_staged(list->commands) &&
               (!eb || !gl_buffer_staged(eb)) && !p->storage_count &&
               !p->block_count && !p->counter_buffer_count && !p->samplers &&
               !p->images;
  for (uint32_t m = in.mask; m; m &= m - 1) {
    const GlVertexAttrib *a = &in.attribs[__builtin_ctz(m)];
    if (!a->enabled || !direct_attrib(a) || a->divisor > 1)
      goto fallback;
    if (local) {
      GlBuffer *b = gl_buffer(ctx, a->buffer);
      if (!b || gl_buffer_staged(b))
        local = FALSE;
    }
  }

  DrawRange range = {.instances = 1};
  Source src[MIME_GPU_MAX_ATTRIBS];
  BOOL bound = reuse_vertices(ctx, p, &in);
  if ((!bound && !setup_vertices(ctx, p, &in, &range, src)) ||
      !prepare(ctx, p, &in, bound ? nullptr : src))
    goto done;

  GlMem upload;
  if (!list->commands && !upload_draws(&upload, list, n, size, stride))
    goto fallback;
  MimeGpuMem mem = {};
  if (eb)
    mem = geometry(eb, gl_batch_fence());

  MimeGpuDrawIndirect *d = gl_emit(MIME_GPU_DRAW_INDIRECT, sizeof(*d));
  d->primitive = mtl_primitive(mode);
  d->count = n;
  d->stride = stride;
  d->local = local;
  d->commands = list->commands ? draw_source(list->commands, list->offset)
                               : gl_mem(&upload);
  if (eb) {
    d->indices = mem;
    d->index_size = size;
    d->index_bytes = (uint32_t)eb->size;
  }
  if (list->parameter) {
    d->counted = TRUE;
    d->parameter = draw_source(list->parameter, list->parameter_offset);
  }

done:
  gl_device_unlock();
  return TRUE;
fallback:
  gl_device_unlock();
  return FALSE;
}

GLAPI void APIENTRY glMultiDrawArrays(GLenum mode, const GLint *first,
                                      const GLsizei *count, GLsizei n)
{
  GL_CONTEXT_OR_RETURN();
  DrawList list = {.first = first, .count = count};
  if (!draw_list(ctx, mode, 0, n, &list))
    for (GLsizei i = 0; i < n; i++)
      draw_arrays(mode, first[i], count[i], 1, 0);
}

static uint32_t index_size(GLenum type)
{
    return type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : 4;
}

/* Restart markers have already been removed, before applying base_vertex. */
static void draw_element_run(GlContext *ctx, GLenum mode, GLsizei count, GLenum type,
                             const void *indices, GLsizei instances, GLint base_vertex,
                             GLuint base_instance, GlBuffer *eb, const uint8_t *data)
{
  if (gl_lines_wanted(ctx, mode)) {
    if ((uint64_t)count * sizeof(GlFfVertex) > UINTPTR_MAX)
      return;
    if (eb)
      gl_buffer_read_ready(eb);
    for (GLsizei i = 0; i < count; i++) {
      int64_t v = (int64_t)read_index(data, type, (uint32_t)i) + base_vertex;
      if (v < 0 || v > INT32_MAX)
        return;
    }
    gl_lines_draw_elements(ctx, mode, count, type, indices, base_vertex);
    return;
  }
  GlVertexInput in;
  GlProgram *p = begin_draw(ctx, &in, FALSE, mode);
  if (!p)
    return;
  BOOL convert = needs_conversion(mode, in.order);
  /* A native 16-bit strip would consume 65535 as a restart even when
   * GL considers it a vertex. Widen it on the CPU path. */
  BOOL widen_strip = type == GL_UNSIGNED_SHORT && !convert && !ctx->primitive_restart_fixed &&
                     (mode == GL_LINE_STRIP || mode == GL_TRIANGLE_STRIP ||
                      mode == GL_LINE_STRIP_ADJACENCY || mode == GL_TRIANGLE_STRIP_ADJACENCY);
  BOOL stream = type == GL_UNSIGNED_BYTE || !eb || ((ULONG_PTR)indices & 3) || widen_strip;
  if (eb && (convert || stream))
    gl_buffer_read_ready(eb);

  DrawRange r = {.instances = (uint32_t)instances, .base_instance = base_instance};
  BOOL bound = reuse_vertices(ctx, p, &in);
  BOOL copy = !bound && prepare_copies(ctx, &in);
  if (copy) {
    if (eb)
      gl_buffer_read_ready(eb);
    uint32_t lo = 0xFFFFFFFF, hi = 0;
    for (GLsizei i = 0; i < count; i++) {
      uint32_t v = read_index(data, type, (uint32_t)i);
      lo = v < lo ? v : lo;
      hi = v > hi ? v : hi;
    }
    int64_t first = (int64_t)lo + base_vertex, last = (int64_t)hi + base_vertex;
    if (first < 0 || last > UINT32_MAX || last - first >= UINT32_MAX) {
      gl_error(ctx, GL_INVALID_OPERATION);
      return;
    }
    r.first = (uint32_t)first;
    r.count = hi - lo + 1;
    place_copies(p, &in, &r, base_vertex);
  }
  Source src[MIME_GPU_MAX_ATTRIBS];
  if ((!bound && !setup_vertices(ctx, p, &in, &r, src)) ||
      !prepare(ctx, p, &in, bound ? nullptr : src)) {
    return;
  }

  MimeGpuMem mem;
  uint32_t n = (uint32_t)count, itype, prim = mtl_primitive(mode);
  if (convert) {
    GlMem idx;
    if (!convert_primitive(mode, in.order, data, type, 0, (uint32_t)count, &idx,
                           &n, &prim)) {
      return;
    }
    mem = gl_mem(&idx);
    itype = 1;
  }
  else if (stream) {
    /* bytes become shorts; client indices go to the stream. */
    uint32_t size = type == GL_UNSIGNED_INT || widen_strip ? 4 : 2;
    GlMem idx;
    if (!gl_stream_alloc((uint64_t)count * size, 16, &idx)) {
      return;
    }
    if (widen_strip)
      for (GLsizei i = 0; i < count; i++)
        ((uint32_t *)idx.ptr)[i] = read_index(data, type, (uint32_t)i);
    else if (type == GL_UNSIGNED_BYTE)
      for (GLsizei i = 0; i < count; i++)
        ((uint16_t *)idx.ptr)[i] = data[i];
    else
      memcpy(idx.ptr, data, (SIZE_T)count * size);
    mem = gl_mem(&idx);
    itype = size == 4;
  }
  else {
    mem = geometry(eb, gl_batch_fence());
    mem.offset += (ULONG_PTR)indices;
    itype = type == GL_UNSIGNED_INT;
  }
  MimeGpuDrawIndexed *d =
      gl_emit(MIME_GPU_DRAW_INDEXED, sizeof(MimeGpuDrawIndexed));
  d->primitive = prim;
  d->count = n;
  d->index_type = itype;
  d->instances = r.instances;
  d->base_vertex = (int32_t)((int64_t)base_vertex - (int64_t)r.rebase);
  d->base_instance = base_instance;
  d->indices = mem;
}

static uint32_t restart_group(GLenum mode)
{
  switch (mode) {
  case GL_LINES: return 2;
  case GL_TRIANGLES: return 3;
  case GL_LINES_ADJACENCY: return 4;
  case GL_TRIANGLES_ADJACENCY: return 6;
  default: return 1;
  }
}

/* Collapse all restart runs into one indexed submission. Strips can retain
 * their topology by translating the guest marker to Vulkan's fixed marker.
 * Other modes trim incomplete runs before concatenation, and modes that need
 * conversion append each run's converted indices to the same list. */
static BOOL draw_restart_combined(GlContext *ctx, GLenum mode, GLsizei count, GLenum type,
                                  const void *indices, GLsizei instances, GLint base_vertex,
                                  GLuint base_instance, GlBuffer *eb, const uint8_t *data,
                                  uint32_t marker)
{
  (void)eb;
  (void)indices;
  uint32_t width = index_size(type);
  BOOL strip = mode == GL_LINE_STRIP || mode == GL_TRIANGLE_STRIP ||
               mode == GL_LINE_STRIP_ADJACENCY || mode == GL_TRIANGLE_STRIP_ADJACENCY;
  uint32_t out_width = width == 1 ? 2 : width;
  uint32_t host_marker = UINT32_MAX >> (32 - 8 * out_width);
  uint32_t runs = 0, total = 0, first = 0;
  BOOL ordinary_host_marker = FALSE;
  if (strip && marker != host_marker)
    for (uint32_t i = 0; i < (uint32_t)count; i++)
      if (read_index(data, type, i) == host_marker) {
        ordinary_host_marker = TRUE;
        break;
      }
  BOOL convert = needs_conversion(mode, INDEX_KEEP) || ordinary_host_marker;
  for (uint32_t i = 0; i <= (uint32_t)count; i++) {
    if (i < (uint32_t)count && read_index(data, type, i) != marker)
      continue;
    uint32_t n = i - first;
    if (strip && !convert) {
      if (n >= (mode == GL_LINE_STRIP_ADJACENCY || mode == GL_TRIANGLE_STRIP_ADJACENCY ? 4u : 2u)) {
        total += n + (runs != 0);
        runs++;
      }
    } else if (convert) {
      uint32_t primitive = 3;
      uint64_t out = converted_count(mode, FALSE, n, &primitive);
      if (out > UINT32_MAX - total)
        return FALSE;
      total += (uint32_t)out;
      if (out)
        runs++;
    } else {
      uint32_t keep = n - n % restart_group(mode);
      total += keep;
      if (keep)
        runs++;
    }
    first = i + 1;
  }
  if (!total || !runs)
    return TRUE;

  if (strip && !convert && marker != host_marker) {
    if (!ordinary_host_marker) {
      GLenum out_type = type;
      if (type == GL_UNSIGNED_BYTE)
        out_type = GL_UNSIGNED_SHORT;
      GlMem out;
      if (!gl_stream_alloc((uint64_t)count * out_width, 16, &out))
        return FALSE;
      for (uint32_t i = 0; i < (uint32_t)count; i++) {
        uint32_t value = read_index(data, type, i);
        if (value == marker)
          value = host_marker = UINT32_MAX >> (32 - 8 * out_width);
        if (out_width == 2)
          ((uint16_t *)out.ptr)[i] = (uint16_t)value;
        else
          ((uint32_t *)out.ptr)[i] = value;
      }
      draw_element_run(ctx, mode, count, out_type, nullptr, instances, base_vertex,
                       base_instance, nullptr, out.ptr);
      return TRUE;
    }
  }

  GlMem out;
  out_width = convert ? 4 : out_width;
  uint64_t bytes = (uint64_t)(convert ? total : total + (strip ? runs - 1 : 0)) * out_width;
  if (!gl_stream_alloc(bytes, 16, &out))
    return FALSE;
  uint32_t *converted = convert ? (uint32_t *)out.ptr : nullptr;
  uint32_t write = 0;
  first = 0;
  for (uint32_t i = 0; i <= (uint32_t)count; i++) {
    if (i < (uint32_t)count && read_index(data, type, i) != marker)
      continue;
    uint32_t n = i - first;
    if (strip && !convert) {
      uint32_t min = mode == GL_LINE_STRIP_ADJACENCY || mode == GL_TRIANGLE_STRIP_ADJACENCY ? 4u : 2u;
      if (n >= min) {
        if (write) {
          if (out_width == 2) ((uint16_t *)out.ptr)[write++] = 0xFFFFu;
          else ((uint32_t *)out.ptr)[write++] = UINT32_MAX;
        }
        for (uint32_t j = 0; j < n; j++) {
          uint32_t value = read_index(data, type, first + j);
          if (out_width == 2) ((uint16_t *)out.ptr)[write++] = (uint16_t)value;
          else ((uint32_t *)out.ptr)[write++] = value;
        }
      }
    } else if (convert) {
      uint32_t primitive = 3;
      if (n)
        write += write_primitive(mode, INDEX_KEEP, data + (SIZE_T)first * width, type, 0, n,
                                 converted + write);
      (void)primitive;
    } else {
      uint32_t keep = n - n % restart_group(mode);
      for (uint32_t j = 0; j < keep; j++) {
        uint32_t value = read_index(data, type, first + j);
        if (out_width == 2) ((uint16_t *)out.ptr)[write++] = (uint16_t)value;
        else ((uint32_t *)out.ptr)[write++] = value;
      }
    }
    first = i + 1;
  }
  GLenum out_mode = convert ? (mode == GL_LINE_LOOP || mode == GL_LINES || mode == GL_LINE_STRIP ? GL_LINES : GL_TRIANGLES) : mode;
  GLenum out_type = out_width == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT;
  draw_element_run(ctx, out_mode, (GLsizei)write, out_type, nullptr, instances,
                   base_vertex, base_instance, nullptr, out.ptr);
  return TRUE;
}

static void draw_elements(GLenum mode, GLsizei count, GLenum type,
                          const void *indices, GLsizei instances,
                          GLint base_vertex, GLuint base_instance)
{
  GL_CONTEXT_OR_RETURN();
  if (count < 0 || instances < 0) {
    gl_error(ctx, GL_INVALID_VALUE);
    return;
  }
  if (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT &&
      type != GL_UNSIGNED_INT) {
    gl_error(ctx, GL_INVALID_ENUM);
    return;
  }
  if (!gl_draw_mode_valid(ctx, mode)) {
    gl_error(ctx, GL_INVALID_ENUM);
    return;
  }
  if (!count || !instances)
    return;
  gl_device_lock();
  uint32_t size = index_size(type);
  uint64_t bytes = (uint64_t)count * size;
  GlBuffer *eb = nullptr;
  const uint8_t *data = indices;
  if (ctx->vao->element_buffer) {
    eb = gl_buffer(ctx, ctx->vao->element_buffer);
    uint64_t off = (ULONG_PTR)indices;
    if (!eb || !eb->mem.ptr || off > eb->size || bytes > eb->size - off ||
        !address_span(eb->mem.ptr, off, bytes))
      goto done;
    data = eb->mem.ptr + off;
  } else if (!data || !address_span(data, 0, bytes)) {
    goto done;
  }

  if (!(ctx->primitive_restart || ctx->primitive_restart_fixed)) {
    draw_element_run(ctx, mode, count, type, indices, instances, base_vertex, base_instance, eb, data);
  } else {
    /* Compare the raw index, before the base vertex is added. Fixed-index
     * restart has precedence when both capabilities are enabled. */
    BOOL fixed_restart = ctx->primitive_restart_fixed;
    uint32_t marker = fixed_restart ? (UINT32_MAX >> (32 - 8 * size)) : ctx->restart_index;
    BOOL strip = mode == GL_LINE_STRIP || mode == GL_TRIANGLE_STRIP ||
                 mode == GL_LINE_STRIP_ADJACENCY || mode == GL_TRIANGLE_STRIP_ADJACENCY;
    /* Vulkan's native restart marker is the all-ones value for the bound
     * index width. Keep fixed 16/32-bit strips bound and in one draw. */
    if (fixed_restart && strip && (type == GL_UNSIGNED_SHORT || type == GL_UNSIGNED_INT) &&
        !needs_conversion(mode, INDEX_KEEP)) {
      draw_element_run(ctx, mode, count, type, indices, instances, base_vertex, base_instance, eb, data);
      goto done;
    }
    if (eb)
      gl_buffer_read_ready(eb);
    if (draw_restart_combined(ctx, mode, count, type, indices, instances, base_vertex,
                              base_instance, eb, data, marker))
      goto done;
    uint32_t first = 0;
    for (uint32_t i = 0; i <= (uint32_t)count; i++) {
      if (i < (uint32_t)count && read_index(data, type, i) != marker)
        continue;
      if (i > first) {
        SIZE_T off = (SIZE_T)first * size;
        draw_element_run(ctx, mode, (GLsizei)(i - first), type,
                         (const void *)((ULONG_PTR)indices + off), instances,
                         base_vertex, base_instance, eb, data + off);
      }
      first = i + 1;
    }
  }
done:
  gl_device_unlock();
}

GLAPI void APIENTRY glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices)
{
    draw_elements(mode, count, type, indices, 1, 0, 0);
}

GLAPI void APIENTRY glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type,
                                        const void *indices)
{
    draw_elements(mode, count, type, indices, 1, 0, 0);
}

GLAPI void APIENTRY glDrawElementsInstanced(GLenum mode, GLsizei count, GLenum type, const void *indices,
                                            GLsizei instances)
{
    draw_elements(mode, count, type, indices, instances, 0, 0);
}

GLAPI void APIENTRY glDrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void *indices,
                                             GLint base_vertex)
{
    draw_elements(mode, count, type, indices, 1, base_vertex, 0);
}

GLAPI void APIENTRY glDrawRangeElementsBaseVertex(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type,
                                                  const void *indices, GLint base_vertex)
{
    draw_elements(mode, count, type, indices, 1, base_vertex, 0);
}

GLAPI void APIENTRY glDrawElementsInstancedBaseVertex(GLenum mode, GLsizei count, GLenum type, const void *indices,
                                                      GLsizei instances, GLint base_vertex)
{
    draw_elements(mode, count, type, indices, instances, base_vertex, 0);
}

GLAPI void APIENTRY glMultiDrawElements(GLenum mode, const GLsizei *count,
                                        GLenum type, const void *const *indices,
                                        GLsizei n)
{
  GL_CONTEXT_OR_RETURN();
  DrawList list = {.count = count, .indices = indices};
  if (!type || !draw_list(ctx, mode, type, n, &list))
    for (GLsizei i = 0; i < n; i++)
      draw_elements(mode, count[i], type, indices[i], 1, 0, 0);
}

GLAPI void APIENTRY glDrawElementsInstancedBaseInstance(GLenum mode, GLsizei count, GLenum type, const void *indices,
                                                        GLsizei instances, GLuint base_instance)
{
    draw_elements(mode, count, type, indices, instances, 0, base_instance);
}

GLAPI void APIENTRY glDrawElementsInstancedBaseVertexBaseInstance(GLenum mode, GLsizei count, GLenum type,
                                                                  const void *indices, GLsizei instances,
                                                                  GLint base_vertex, GLuint base_instance)
{
    draw_elements(mode, count, type, indices, instances, base_vertex, base_instance);
}

GLAPI void APIENTRY glMultiDrawElementsBaseVertex(
    GLenum mode, const GLsizei *count, GLenum type, const void *const *indices,
    GLsizei n, const GLint *base_vertex)
{
  GL_CONTEXT_OR_RETURN();
  DrawList list = {.count = count, .indices = indices, .base = base_vertex};
  if (!type || !draw_list(ctx, mode, type, n, &list))
    for (GLsizei i = 0; i < n; i++)
      draw_elements(mode, count[i], type, indices[i], 1, base_vertex[i], 0);
}

/* ---------------------------------------------------------------- indirect draws */

static uint32_t command_size(GLenum type)
{
  return type ? sizeof(DrawElementsCommand) : sizeof(DrawArraysCommand);
}

/* The first two words and instance range are common to both layouts. */
static BOOL command_range(GlContext *ctx, GLuint count, GLuint instances, GLuint base_instance)
{
  if (count > INT32_MAX || instances > INT32_MAX ||
      (instances && instances - 1 > UINT32_MAX - base_instance)) {
    gl_error(ctx, GL_INVALID_VALUE);
    return FALSE;
  }
  return count && instances;
}

static void draw_command(GlContext *ctx, GLenum mode, GLenum type, const uint8_t *at)
{
  if (type) {
    DrawElementsCommand c;
    memcpy(&c, at, sizeof(c));
    if (!command_range(ctx, c.count, c.instances, c.base_instance))
      return;
    GlBuffer *eb = gl_buffer(ctx, ctx->vao->element_buffer);
    uint64_t first = (uint64_t)c.first_index * index_size(type);
    uint64_t bytes = (uint64_t)c.count * index_size(type);
    if (!eb || !eb->mem.ptr || first > UINTPTR_MAX || first > eb->size ||
        bytes > eb->size - first || !address_span(eb->mem.ptr, first, bytes)) {
      gl_error(ctx, GL_INVALID_OPERATION);
      return;
    }
    draw_elements(mode, (GLsizei)c.count, type, (const void *)(ULONG_PTR)first,
                  (GLsizei)c.instances, c.base_vertex, c.base_instance);
  } else {
    DrawArraysCommand c;
    memcpy(&c, at, sizeof(c));
    if (!command_range(ctx, c.count, c.instances, c.base_instance))
      return;
    if (c.first > INT32_MAX || c.count - 1 > INT32_MAX - c.first) {
      gl_error(ctx, GL_INVALID_VALUE);
      return;
    }
    draw_arrays(mode, (GLint)c.first, (GLsizei)c.count, (GLsizei)c.instances, c.base_instance);
  }
}

static void indirect_draw(GlContext *ctx, GLenum mode, GLenum type,
                          GLintptr offset, GLsizei n, GLsizei stride,
                          BOOL counted, GLintptr parameter)
{
  BOOL client = !ctx->draw_indirect_buffer && !counted &&
                ctx->profile != WGL_CONTEXT_CORE_PROFILE_BIT_ARB;
  GlBuffer *b = client ? nullptr : gl_buffer(ctx, ctx->draw_indirect_buffer);
  GlBuffer *p = counted ? gl_buffer(ctx, ctx->parameter_buffer) : nullptr;
  GlBuffer *eb = type && ctx->vao->element_buffer ? gl_buffer(ctx, ctx->vao->element_buffer) : nullptr;
  if (!gl_draw_mode_valid(ctx, mode)) {
    gl_error(ctx, GL_INVALID_ENUM);
    return;
  }
  /* Client commands still use byte offsets into a real element buffer. */
  if ((client ? !offset : !b || !b->mem.ptr) || (counted && (!p || !p->mem.ptr)) ||
      (type && (!eb || !eb->mem.ptr))) {
    gl_error(ctx, GL_INVALID_OPERATION);
    return;
  }
  if ((!client && offset < 0) || (offset & 3) || stride < 0 || (stride & 3) || n < 0 ||
      (p && (parameter < 0 || (parameter & 3) || (uint64_t)parameter + 4 > p->size ||
             !address_span(p->mem.ptr, (uint64_t)parameter, 4)))) {
    gl_error(ctx, GL_INVALID_VALUE);
    return;
  }
  if (!n)
    return;

  uint32_t size = command_size(type);
  uint32_t step = stride ? (uint32_t)stride : size;
  uint64_t span = (uint64_t)(n - 1) * step + size;
  if (client) {
    /* A client address is unsigned, including the upper half of WOW64.
     * Check the entire command range before even reading command zero. */
    const uint8_t *base = (const uint8_t *)(uintptr_t)offset;
    /* Exclude the reserved ends of the Windows user address space. */
    uint64_t limit = sizeof(uintptr_t) == 8 ? (1ull << 47) : (1ull << 32);
    limit -= 0x10000;
    if ((uintptr_t)base < 0x10000 || (uintptr_t)base >= limit ||
        span > limit - (uintptr_t)base) {
      gl_error(ctx, GL_INVALID_VALUE);
      return;
    }
    for (GLsizei i = 0; i < n; i++)
      draw_command(ctx, mode, type, base + (SIZE_T)i * step);
    return;
  }

  uint64_t end = (uint64_t)offset + span;
  if (end <= b->size && (!p || gl_host_has(MIME_GPU_FEATURE_INDIRECT_COUNT))) {
    DrawList list = {
      .commands = b, .parameter = p, .stride = step,
      .offset = offset, .parameter_offset = parameter
    };
    if (draw_list(ctx, mode, type, n, &list))
      return;
  }

  /* Vulkan validates the maximum count. A shorter buffer can still fit
   * the actual count read from the OpenGL parameter buffer. */
  if (p) {
    gl_buffer_read_ready(p);
    GLuint actual;
    memcpy(&actual, p->mem.ptr + parameter, sizeof(actual));
    if (actual < (GLuint)n)
      n = (GLsizei)actual;
    if (!n)
      return;
    end = (uint64_t)offset + (uint64_t)(n - 1) * step + size;
  }
  if (end > b->size || !address_span(b->mem.ptr, 0, end)) {
    gl_error(ctx, GL_INVALID_OPERATION);
    return;
  }
  gl_buffer_read_ready(b);
  for (GLsizei i = 0; i < n; i++)
    draw_command(ctx, mode, type, b->mem.ptr + offset + (SIZE_T)i * step);
}

static void indirect_elements(GlContext *ctx, GLenum mode, GLenum type,
                              GLintptr offset, GLsizei n, GLsizei stride,
                              BOOL counted, GLintptr parameter)
{
  if (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT &&
      type != GL_UNSIGNED_INT) {
    gl_error(ctx, GL_INVALID_ENUM);
    return;
  }
  indirect_draw(ctx, mode, type, offset, n, stride, counted, parameter);
}

GLAPI void APIENTRY glDrawArraysIndirect(GLenum mode, const void *indirect)
{
  GL_CONTEXT_OR_RETURN();
  indirect_draw(ctx, mode, 0, (GLintptr)indirect, 1, 0, FALSE, 0);
}

GLAPI void APIENTRY glDrawElementsIndirect(GLenum mode, GLenum type,
                                          const void *indirect)
{
  GL_CONTEXT_OR_RETURN();
  indirect_elements(ctx, mode, type, (GLintptr)indirect, 1, 0, FALSE, 0);
}

GLAPI void APIENTRY glMultiDrawArraysIndirect(GLenum mode, const void *indirect,
                                              GLsizei count, GLsizei stride)
{
  GL_CONTEXT_OR_RETURN();
  indirect_draw(ctx, mode, 0, (GLintptr)indirect, count, stride, FALSE, 0);
}

GLAPI void APIENTRY glMultiDrawElementsIndirect(
    GLenum mode, GLenum type, const void *indirect, GLsizei count,
    GLsizei stride)
{
  GL_CONTEXT_OR_RETURN();
  indirect_elements(ctx, mode, type, (GLintptr)indirect, count, stride,
                    FALSE, 0);
}

GLAPI void APIENTRY glMultiDrawArraysIndirectCount(
    GLenum mode, const void *indirect, GLintptr drawcount, GLsizei maxdrawcount,
    GLsizei stride)
{
  GL_CONTEXT_OR_RETURN();
  indirect_draw(ctx, mode, 0, (GLintptr)indirect, maxdrawcount, stride, TRUE,
                drawcount);
}

GLAPI void APIENTRY glMultiDrawElementsIndirectCount(
    GLenum mode, GLenum type, const void *indirect, GLintptr drawcount,
    GLsizei maxdrawcount, GLsizei stride)
{
  GL_CONTEXT_OR_RETURN();
  indirect_elements(ctx, mode, type, (GLintptr)indirect, maxdrawcount, stride,
                    TRUE, drawcount);
}

/* draws the vertices a transform feedback captured, as many as its byte counters say. */
void gl_draw_feedback(GlContext *ctx, GLenum mode, uint32_t object, uint32_t buffer, uint32_t stride, GLsizei instances)
{
    gl_device_lock();
    GlVertexInput in;
    GlProgram *p = begin_draw(ctx, &in, FALSE, mode);
    if (!p) {
        gl_device_unlock();
        return;
    }
    DrawRange r = {.instances = (uint32_t)instances};
    Source src[MIME_GPU_MAX_ATTRIBS];
    /* the count is the host's to know, so nothing can be copied for it. */
    if (prepare_copies(ctx, &in) ||
        !setup_vertices(ctx, p, &in, &r, src) ||
        !prepare(ctx, p, &in, src)) {
        gl_device_unlock();
        return;
    }
    MimeGpuDrawXfb *d = gl_emit(MIME_GPU_DRAW_XFB, sizeof(MimeGpuDrawXfb));
    d->primitive = mtl_primitive(mode);
    d->object = object;
    d->buffer = buffer;
    d->stride = stride;
    d->instances = (uint32_t)instances;
    gl_device_unlock();
}

/* ---------------------------------------------------------------- glBegin and glEnd */

static const GlVertexAttrib g_no_attribs[MIME_GPU_MAX_ATTRIBS];

static void draw_vertices(GlContext *ctx, GLenum mode, const GlFfVertex *vertices,
                          uint32_t count, uint32_t varying, GlImmediateBatch *batch);

void gl_draw_immediate(GlContext *ctx)
{
    GlFixed *f = &ctx->ff;
    uint32_t count = f->vertex_count;
    f->vertex_count = 0;
    if (f->varying & FF_VERTEX_FAILED)
        return;
    if (gl_lines_wanted(ctx, f->begin_mode)) {
        gl_ff_settle(ctx);
        gl_lines_draw(ctx, f->begin_mode, f->vertices, count);
        return;
    }
    GlImmediateBatch *batch = gl_ff_batch(f);
    if (batch && (batch->split || count > SMALL_BLOCK || !count)) {
        gl_ff_settle(ctx);
        batch = nullptr;
    }
    draw_vertices(ctx, f->begin_mode, f->vertices, count, f->varying, batch);
}

/* the number of vertices that make whole primitives, and 0 when there are none. */
uint32_t gl_whole_primitives(GLenum mode, uint32_t count)
{
    uint32_t minimum = 1;
    switch (mode) {
    case GL_LINES:
        count &= ~1u;
        minimum = 2;
        break;
    case GL_LINE_STRIP:
    case GL_LINE_LOOP:
        minimum = 2;
        break;
    case GL_TRIANGLES:
        count -= count % 3;
        minimum = 3;
        break;
    case GL_TRIANGLE_STRIP:
    case GL_TRIANGLE_FAN:
    case GL_POLYGON:
        minimum = 3;
        break;
    case GL_QUADS:
        count &= ~3u;
        minimum = 4;
        break;
    case GL_QUAD_STRIP:
        count &= ~1u;
        minimum = 4;
        break;
    default:
        break;
    }
    return count < minimum ? 0 : count;
}

/*
 * the vertices of glBegin are laid out for the fixed function program: position, color, normal and texture coordinate at 0
 * to 3. a program that reads the built-in inputs has them at the locations they alias, and gets the others from the current
 * values.
 */
static uint32_t remap_stored(GlContext *ctx, GlProgram *p, Source *src)
{
    Source stored[4];
    memcpy(stored, src, sizeof(stored));
    memset(src, 0, sizeof(Source) * MIME_GPU_MAX_ATTRIBS);
    static const uint8_t location[4] = {0, 3, 2, 8};
    uint32_t mask = 0;
    for (int i = 0; i < 4; i++) {
      if (p->attrib_mask >> location[i] & 1) {
        src[location[i]] = stored[i];
        mask |= 1u << location[i];
      }
    }
    for (uint32_t m = p->attrib_mask, l; m; m &= m - 1) {
        l = (uint32_t)__builtin_ctz(m);
        if (mask >> l & 1)
            continue;
        GlMem mem;
        if (!gl_stream_alloc(16, 16, &mem))
            continue;
        GLfloat value[4];
        if (!gl_cg_current(ctx, l, value))
            for (int c = 0; c < 4; c++)
                value[c] = (GLfloat)ctx->generic[l][c];
        memcpy(mem.ptr, value, 16);
        mask |= 1u << l;
        src[l].constant = TRUE;
        src[l].mem = gl_mem(&mem);
        src[l].format = 31;
    }
    return mask;
}

/*
 * the draw of count vertices that are in memory the gpu reads: stride bytes apart, the position first and the color, normal
 * and texture coordinate at the offsets in at when they are stored, else the three vectors of constants. a batch of a display
 * list keeps the indices it needs for its primitives.
 */
static BOOL prepare_stored(GlContext *ctx, GlProgram *p, GlVertexInput *in,
                           const GlMem *mem, BOOL copied, uint32_t stride,
                           const uint32_t at[4], const GlMem *constants)
{
    Source src[MIME_GPU_MAX_ATTRIBS];
    memset(src, 0, sizeof(src));
    for (int l = 0; l < 4; l++) {
        src[l].format = 31;
        if (l && !at[l]) {
            src[l].constant = TRUE;
            src[l].mem = gl_mem(constants);
            src[l].mem.offset += (uint64_t)(l - 1) * 16;
            continue;
        }
        src[l].copied = copied;
        src[l].mem = gl_mem(mem);
        src[l].mem.offset += at[l];
        src[l].stride = stride;
    }
    in->attribs = g_no_attribs;
    in->mask = p->cg_attribs ? remap_stored(ctx, p, src) : 0xf;
    return prepare(ctx, p, in, src);
}

static void draw_stored(GlContext *ctx, GlProgram *p, GlVertexInput *in, GLenum mode, uint32_t count, const GlMem *mem,
                        BOOL copied, uint32_t stride, const uint32_t at[4], const GlMem *constants, GlDlBatch *batch)
{
    if (!prepare_stored(ctx, p, in, mem, copied, stride, at, constants))
        return;
    if (needs_conversion(mode, in->order)) {
        GlMem idx = {};
        uint32_t n = 0, prim = 0;
        BOOL ok;
        if (batch) {
            GlIndexOrder slot = in->order;
            if (!batch->idx[slot].size) {
                GlMem temporary;
                if (convert_primitive(mode, slot, nullptr, 0, 0, count,
                                      &temporary, &n, &prim) &&
                    gl_heap_alloc((uint64_t)n * 4, &batch->idx[slot])) {
                    memcpy(batch->idx[slot].ptr, temporary.ptr, (size_t)n * 4);
                    batch->idx_count[slot] = n;
                    batch->idx_prim[slot] = prim;
                }
            }
            ok = batch->idx[slot].size != 0;
            idx = batch->idx[slot];
            n = batch->idx_count[slot];
            prim = batch->idx_prim[slot];
        } else {
            ok = convert_primitive(mode, in->order, nullptr, 0, 0, count,
                                   &idx, &n, &prim);
        }
        if (ok) {
            MimeGpuDrawIndexed *d = gl_emit(MIME_GPU_DRAW_INDEXED, sizeof(MimeGpuDrawIndexed));
            d->primitive = prim;
            d->count = n;
            d->index_type = 1;
            d->instances = 1;
            d->indices = gl_mem(&idx);
        }
    } else {
        MimeGpuDraw *d = gl_emit(MIME_GPU_DRAW, sizeof(MimeGpuDraw));
        d->primitive = mtl_primitive(mode);
        d->first = 0;
        d->count = count;
        d->instances = 1;
    }
}

/*
 * a batch too large for a block of the heap is drawn in pieces that are. what stands alone is cut anywhere on a primitive,
 * strips go on from the last vertices of the piece before, an even number of them so the winding goes on too.
 */
static BOOL draw_in_pieces(GlContext *ctx, GLenum mode, const GlFfVertex *vertices, uint32_t count, uint32_t varying)
{
    uint32_t stride = 16 + 16 * (uint32_t)__builtin_popcount(varying & 7);
    uint32_t most = (32u << 20) / stride, overlap = 0;
    if (count <= most)
        return FALSE;
    switch (mode) {
    case GL_POINTS:
    case GL_LINES:
    case GL_TRIANGLES:
    case GL_QUADS:
        most -= most % 12;
        break;
    case GL_LINE_STRIP:
        overlap = 1;
        break;
    case GL_TRIANGLE_STRIP:
    case GL_QUAD_STRIP:
        most &= ~1u;
        overlap = 2;
        break;
    default:
        return FALSE;
    }
    for (uint32_t start = 0;;) {
        uint32_t n = count - start < most ? count - start : most;
        gl_draw_vertices(ctx, mode, vertices + start, n, varying);
        if (start + n >= count)
            break;
        start += n - overlap;
    }
    return TRUE;
}

/* Append a whole block, never a partial primitive. Native strips use the
 * host's fixed restart marker. Converted strips, loops and fans start the
 * same conversion as a standalone draw, including its provoking order. */
static void append_block(GlImmediateBatch *b, GLenum mode, const GlFfVertex *vertices,
                         uint32_t count, BOOL indexed)
{
    uint32_t first = b->parts ? b->ends[b->parts - 1] : 0;
    GlFfVertex *dst = (GlFfVertex *)b->vertices.ptr;
    memcpy(dst + first, vertices, count * sizeof(*vertices));
    b->ends[b->parts++] = (uint16_t)(first + count);
    if (!indexed) {
        b->emitted += count;
    } else {
        uint32_t *out = (uint32_t *)(dst + b->capacity) + b->emitted;
        if (b->parts > 1 && (mode == GL_LINE_STRIP || mode == GL_TRIANGLE_STRIP || mode == GL_LINE_LOOP) &&
            b->order == INDEX_KEEP) {
            *out++ = UINT32_MAX;
            b->emitted++;
        }
        if (needs_conversion(mode, b->order)) {
            b->emitted += write_primitive(mode, b->order, nullptr, 0, first, count, out);
        } else {
            for (uint32_t i = 0; i < count; i++)
                out[i] = first + i;
            b->emitted += count;
        }
    }
}

/* Reacquire the count from the actual ring tail under the device lock.
 * A draw is complete at glEnd. A getter that emits nothing cannot change
 * that prefix. Publication or any subsequent record makes it immutable. */
static uint32_t *tail_count(const GlImmediateBatch *b, BOOL indexed)
{
    uint32_t size = indexed ? sizeof(MimeGpuDrawIndexed) : sizeof(MimeGpuDraw);
    size = (size + 7) & ~7u;
    if (!GlDev.open || GlDev.hdr->lost || GlDev.put != b->put ||
        GlDev.fence != b->fence || b->put < size)
        return nullptr;
    uint64_t start = b->put - size;
    if (start < GlDev.published || start < GlDev.fenced)
        return nullptr;
    uint32_t pos = start % MIME_GPU_RING_SIZE;
    if (pos > MIME_GPU_RING_SIZE - size)
        return nullptr;
    MimeGpuCmd *cmd = (MimeGpuCmd *)(GlDev.ring + pos);
    if (cmd->size != size || cmd->op != (indexed ? MIME_GPU_DRAW_INDEXED : MIME_GPU_DRAW))
        return nullptr;
    return indexed ? &((MimeGpuDrawIndexed *)cmd)->count : &((MimeGpuDraw *)cmd)->count;
}

/* The device lock covers both the stream reservation and the command.
 * glEnd emits a complete draw even for the first block. A publish, fence,
 * query, pass break, context switch or intervening command freezes it.
 * Never retain a CPU draw that another entry point would need to flush. */
static BOOL join_block(GlContext *ctx, GlProgram *p, GlVertexInput *in, GLenum mode,
                       const GlFfVertex *vertices, uint32_t count, GlImmediateBatch *b)
{
    BOOL convert = needs_conversion(mode, in->order);
    BOOL indexed = convert || mode == GL_LINE_STRIP || mode == GL_TRIANGLE_STRIP;
    uint32_t capacity = count < 4 ? 8 : count * 2;
    uint32_t *draw_count = b->parts ? tail_count(b, indexed) : nullptr;
    if (draw_count && *draw_count == b->emitted && b->mode == mode &&
        GlDev.owner == ctx && !GlDev.attachments_dirty &&
        ctx->pass_open && !ctx->pending_clear.mask && !ctx->dirty &&
        !p->ublock_dirty && ctx->uniforms_of == p && ctx->uniforms_serial == p->serial &&
        b->order == in->order && same_program(ctx, p, in)) {
        uint32_t closed = b->ends[b->parts - 1];
        if (b->parts < FF_JOINED && count <= b->capacity - closed) {
            append_block(b, mode, vertices, count, indexed);
            *draw_count = b->emitted;
            return TRUE;
        }
        /* Grow only for actual runs of compatible blocks. */
        if (capacity < b->capacity * 2)
            capacity = b->capacity * 2;
        if (capacity > PIECE)
            capacity = PIECE;
    }
    gl_ff_settle(ctx);

    /* Store the current color, normal and texcoord with every vertex.
     * Three indices per vertex cover every conversion and strip separator. */
    uint32_t bytes = capacity * sizeof(GlFfVertex);
    uint32_t extra = indexed ? capacity * 3 * sizeof(uint32_t) : 0;
    if (!gl_stream_alloc(bytes + extra, 16, &b->vertices))
        return FALSE;
    static const uint32_t at[4] = {0, 16, 32, 48};
    if (!prepare_stored(ctx, p, in, &b->vertices, TRUE, sizeof(GlFfVertex), at, nullptr))
        return FALSE;

    uint32_t prim = mtl_primitive(mode);
    uint64_t before = GlDev.put;
    if (indexed) {
        if (convert)
            converted_count(mode, in->order == INDEX_LAST, count, &prim);
        MimeGpuDrawIndexed *d = gl_emit(MIME_GPU_DRAW_INDEXED, sizeof(*d));
        d->primitive = prim;
        d->instances = 1;
        d->index_type = 1;
        d->indices = gl_mem(&b->vertices);
        d->indices.offset += bytes;
        draw_count = &d->count;
    } else {
        MimeGpuDraw *d = gl_emit(MIME_GPU_DRAW, sizeof(*d));
        d->primitive = prim;
        d->instances = 1;
        draw_count = &d->count;
    }
    if (GlDev.put == before || GlDev.hdr->lost)
        return FALSE;
    b->put = GlDev.put;
    b->fence = GlDev.fence;
    b->mode = mode;
    b->order = in->order;
    b->capacity = capacity;
    b->emitted = 0;
    append_block(b, mode, vertices, count, indexed);
    *draw_count = b->emitted;
    return TRUE;
}

static void draw_vertices(GlContext *ctx, GLenum mode, const GlFfVertex *vertices,
                          uint32_t count, uint32_t varying, GlImmediateBatch *batch)
{
    count = gl_whole_primitives(mode, count);
    if (!count)
        return;
    if (draw_in_pieces(ctx, mode, vertices, count, varying))
        return;
    gl_device_lock();
    if (batch && (ctx->dirty || ctx->ff.dirty || ctx->pending_clear.mask || !ctx->pass_open))
        gl_ff_settle(ctx);
    GlVertexInput in;
    GlProgram *p = begin_draw(ctx, &in, TRUE, mode);
    if (!p) {
        gl_ff_settle(ctx);
        gl_device_unlock();
        return;
    }
    if (batch) {
        if (gl_ff_batchable(ctx) && join_block(ctx, p, &in, mode, vertices, count, batch)) {
            gl_device_unlock();
            return;
        }
        gl_ff_settle(ctx);
    }
    /* attributes that vary per vertex go into the vertices, the rest become constants. */
    uint32_t stride = 16, color = 0, normal = 0, texcoord = 0;
    if (varying & 1) {
        color = stride;
        stride += 16;
    }
    if (varying & 2) {
        normal = stride;
        stride += 16;
    }
    if (varying & 4) {
        texcoord = stride;
        stride += 16;
    }
    uint64_t bytes = (uint64_t)count * stride;
    BOOL heap = bytes > (1u << 20);
    GlMem mem, constants;
    if (!gl_stream_alloc(48, 16, &constants) ||
        !(heap ? gl_heap_alloc(bytes, &mem) : gl_stream_alloc(bytes, 16, &mem))) {
        gl_device_unlock();
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        const GlFfVertex *v = &vertices[i];
        uint8_t *d = mem.ptr + (uint64_t)i * stride;
        memcpy(d, v->position, 16);
        if (color)
            memcpy(d + color, v->color, 16);
        if (normal)
            memcpy(d + normal, v->normal, 16);
        if (texcoord)
            memcpy(d + texcoord, v->texcoord, 16);
    }
    memcpy(constants.ptr, vertices[0].color, 16);
    memcpy(constants.ptr + 16, vertices[0].normal, 16);
    memcpy(constants.ptr + 32, vertices[0].texcoord, 16);
    const uint32_t at[4] = {0, color, normal, texcoord};
    draw_stored(ctx, p, &in, mode, count, &mem, TRUE, stride, at, &constants, nullptr);
    if (heap)
        gl_heap_free(&mem, gl_batch_fence());
    gl_device_unlock();
}

void gl_draw_vertices(GlContext *ctx, GLenum mode, const GlFfVertex *vertices, uint32_t count, uint32_t varying)
{
    draw_vertices(ctx, mode, vertices, count, varying, nullptr);
}

/* ---------------------------------------------------------------- display list batches */

void gl_batch_free(GlDlBatch *b)
{
    if (!b)
        return;
    gl_heap_free(&b->vb, b->last_use);
    for (unsigned i = 0; i < INDEX_ORDERS; i++)
      gl_heap_free(&b->idx[i], b->last_use);
    gl_free(b->cpu);
    gl_free(b);
}

/* the vertices of a batch as a glBegin collects them, with the current values where the list did not know them. */
static GlFfVertex *batch_vertices(GlContext *ctx, const GlDlBatch *b, uint32_t *varying)
{
    GlFfVertex *v = gl_alloc((SIZE_T)b->count * sizeof(GlFfVertex));
    if (!v)
        return nullptr;
    const GlFixed *f = &ctx->ff;
    for (uint32_t i = 0; i < b->count; i++) {
        GlFfVertex *d = &v[i];
        if (b->cpu) {
            *d = b->cpu[i];
            continue;
        }
        const uint8_t *s = b->vb.ptr + (uint64_t)i * b->stride;
        memcpy(d->position, s, 16);
        for (int a = 0; a < 3; a++) {
            GLfloat *to = a == 0 ? d->color : a == 1 ? d->normal : d->texcoord;
            if (b->offset[a])
                memcpy(to, s + b->offset[a], 16);
            else
                memcpy(to, b->constant[a], 16);
        }
    }
    for (int a = 0; a < 3; a++) {
        uint32_t first = (b->dep >> a) & 1 ? b->count : (b->mixed >> a) & 1 ? b->prefix[a] : 0;
        for (uint32_t i = 0; i < first; i++) {
            GlFfVertex *d = &v[i];
            memcpy(a == 0 ? d->color : a == 1 ? d->normal : d->texcoord, f->current[a], 16);
        }
    }
    *varying = b->varying | b->mixed;
    return v;
}

/* one fixed function draw of a batch of a display list. */
void gl_draw_batch(GlContext *ctx, GlDlBatch *b)
{
    uint32_t count = gl_whole_primitives(b->mode, b->count);
    if (!count)
        return;
    if (b->cpu || b->mixed || gl_lines_wanted(ctx, b->mode)) {
        uint32_t varying;
        GlFfVertex *v = batch_vertices(ctx, b, &varying);
        if (!v)
            return;
        if (gl_lines_wanted(ctx, b->mode))
            gl_lines_draw(ctx, b->mode, v, count);
        else
            gl_draw_vertices(ctx, b->mode, v, count, varying);
        gl_free(v);
        return;
    }
    gl_device_lock();
    GlVertexInput in;
    GlProgram *p = begin_draw(ctx, &in, TRUE, b->mode);
    if (!p) {
        gl_device_unlock();
        return;
    }
    GlMem constants;
    if (!gl_stream_alloc(48, 16, &constants)) {
        gl_device_unlock();
        return;
    }
    for (int a = 0; a < 3; a++)
        memcpy(constants.ptr + 16 * a, (b->dep >> a) & 1 ? ctx->ff.current[a] : b->constant[a], 16);
    const uint32_t at[4] = {0, b->offset[0], b->offset[1], b->offset[2]};
    draw_stored(ctx, p, &in, b->mode, count, &b->vb, FALSE, b->stride, at, &constants, b);
    b->last_use = gl_batch_fence();
    gl_device_unlock();
}
