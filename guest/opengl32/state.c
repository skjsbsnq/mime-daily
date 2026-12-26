/*
 * fixed state: errors, capabilities, blending, depth, stencil, rasterizer,
 * viewport and scissor, pixel storage, and the queries reading them back.
 * setters only mark what changed; draws send it.
 */
#include "opengl32.h"
#include <mime/gpu_identity.h>

static int hint_index(GLenum target);
static void debug_report_error(GlContext *ctx, GLenum error);
static GLint debug_get_int(GlContext *ctx, GLenum pname);
static void *debug_get_pointer(GlContext *ctx, GLenum pname);

void gl_error(GlContext *ctx, GLenum error)
{
  if (!ctx->error)
    ctx->error = error;
  if (ctx->debug && gl_ff_stored(ctx, GL_DEBUG_OUTPUT))
    debug_report_error(ctx, error);
}

GLAPI GLenum APIENTRY glGetError(void)
{
    GL_CONTEXT_ALLOWED_IN_BEGIN(GL_INVALID_OPERATION);
    GLenum e = ctx->error;
    ctx->error = GL_NO_ERROR;
    return e;
}

void gl_context_init(GlContext *ctx)
{
    ctx->vao = &ctx->default_vao;
    ctx->depth_range[1] = 1.0;
    ctx->clear_depth = 1.0;
    for (unsigned b = 0; b < MIME_GPU_MAX_COLORS; b++) {
        GlBlend *blend = gl_blend_at(ctx, b);
        blend->src_rgb = blend->src_alpha = GL_ONE;
        blend->dst_rgb = blend->dst_alpha = GL_ZERO;
        blend->eq_rgb = blend->eq_alpha = GL_FUNC_ADD;
        for (int i = 0; i < 4; i++)
            gl_color_mask_at(ctx, b)[i] = GL_TRUE;
    }
    ctx->depth_mask = GL_TRUE;
    ctx->depth_func = GL_LESS;
    for (int f = 0; f < 2; f++) {
        ctx->stencil_func[f] = GL_ALWAYS;
        ctx->stencil_value_mask[f] = ctx->stencil_write_mask[f] = ~0u;
        ctx->stencil_fail[f] = ctx->stencil_zfail[f] = ctx->stencil_zpass[f] = GL_KEEP;
    }
    ctx->cull_mode = GL_BACK;
    ctx->front_face = GL_CCW;
    ctx->polygon_mode = GL_FILL;
    ctx->dither = TRUE;
    ctx->multisample = TRUE;
    ctx->line_width = ctx->point_size = 1.0f;
    ctx->point_size_min = 0.0f;
    ctx->point_size_max = 8192.0f;
    ctx->point_fade_threshold = 1.0f;
    ctx->point_attenuation[0] = 1.0f;
    ctx->point_sprite_origin = GL_UPPER_LEFT;
    ctx->pack_alignment = ctx->unpack_alignment = 4;
    for (int i = 0; i < MIME_GPU_MAX_ATTRIBS; i++)
        ctx->generic[i][3] = 1.0f;
    ctx->draw_buffer = ctx->read_buffer = (ctx->pfd.dwFlags & PFD_DOUBLEBUFFER) ? GL_BACK : GL_FRONT;
    ctx->dirty = DIRTY_ALL;
    ctx->swap_interval = 1;
    ctx->provoking_vertex = GL_LAST_VERTEX_CONVENTION;
    ctx->clamp[0] = GL_TRUE;
    ctx->clamp[1] = ctx->clamp[2] = GL_FIXED_ONLY;
    ctx->sample_coverage = 1.0f;
    ctx->sample_mask = ~0u;
    ctx->ff.secondary[3] = 1.0f;
    for (int i = 0; i < 8; i++)
        ctx->hints[i] = GL_DONT_CARE;
    gl_ff_init(ctx);
    gl_raster_init(ctx);
}

/* ---------------------------------------------------------------- capabilities */

static BOOL *capability(GlContext *ctx, GLenum cap, uint32_t *dirty)
{
    switch (cap) {
    case GL_BLEND:
        *dirty = DIRTY_PIPELINE;
        return &ctx->blend.enabled;
    case GL_DEPTH_TEST:
        *dirty = DIRTY_DEPTH;
        return &ctx->depth_test;
    case GL_STENCIL_TEST:
        *dirty = DIRTY_DEPTH;
        return &ctx->stencil_test;
    case GL_SCISSOR_TEST:
        *dirty = DIRTY_SCISSOR;
        return &ctx->scissor_test;
    case GL_CULL_FACE:
        *dirty = DIRTY_RASTER;
        return &ctx->cull_face;
    case GL_POLYGON_OFFSET_FILL:
        *dirty = DIRTY_RASTER;
        return &ctx->polygon_offset_fill;
    case GL_POLYGON_OFFSET_LINE:
        *dirty = DIRTY_RASTER;
        return &ctx->polygon_offset_line;
    case GL_POLYGON_OFFSET_POINT:
        *dirty = DIRTY_RASTER;
        return &ctx->polygon_offset_point;
    case GL_DEPTH_CLAMP:
        *dirty = DIRTY_RASTER;
        return &ctx->depth_clamp;
    case GL_DITHER:
        *dirty = 0;
        return &ctx->dither;
    case GL_MULTISAMPLE:
        *dirty = 0;
        return &ctx->multisample;
    case GL_SAMPLE_ALPHA_TO_COVERAGE:
        *dirty = DIRTY_PIPELINE;
        return &ctx->sample_alpha_to_coverage;
    case GL_PROGRAM_POINT_SIZE:
        *dirty = 0;
        return &ctx->program_point_size;
    case GL_RASTERIZER_DISCARD:
        *dirty = DIRTY_RASTER;
        return &ctx->st.rasterizer_discard;
    case GL_PRIMITIVE_RESTART_FIXED_INDEX:
        *dirty = 0;
        return &ctx->primitive_restart_fixed;
    case GL_PRIMITIVE_RESTART:
        *dirty = 0;
        return &ctx->primitive_restart;
    case GL_FRAMEBUFFER_SRGB:
        *dirty = 0;
        return &ctx->framebuffer_srgb;
    default:
        return nullptr;
    }
}

GlBlend *gl_blend_at(GlContext *ctx, unsigned index)
{
    return index == 0 ? &ctx->blend : &ctx->blend_n[index];
}

GLboolean *gl_color_mask_at(GlContext *ctx, unsigned index)
{
    return index == 0 ? ctx->color_mask : ctx->color_mask_n[index];
}

static void set_capability(GLenum cap, BOOL on)
{
    GL_CONTEXT_OR_RETURN();
    uint32_t dirty = 0;
    if (cap == GL_BLEND) {
        BOOL changed = FALSE;
        for (unsigned i = 0; i < MIME_GPU_MAX_COLORS; i++) {
            GlBlend *b = gl_blend_at(ctx, i);
            if (b->enabled != on) {
                b->enabled = on;
                changed = TRUE;
            }
        }
        if (changed)
            ctx->dirty |= DIRTY_PIPELINE;
        return;
    }
    BOOL *p = capability(ctx, cap, &dirty);
    if (!p) {
        if (!gl_ff_capability(ctx, cap, on))
            gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (*p != on) {
        *p = on;
        ctx->dirty |= dirty;
    }
}

GLAPI void APIENTRY glEnable(GLenum cap)
{
    set_capability(cap, TRUE);
}

GLAPI void APIENTRY glDisable(GLenum cap)
{
    set_capability(cap, FALSE);
}

GLAPI GLboolean APIENTRY glIsEnabled(GLenum cap)
{
    GL_CONTEXT_OR_RETURN(GL_FALSE);
    uint32_t dirty;
    BOOL *p = capability(ctx, cap, &dirty);
    if (!p) {
        BOOL known;
        BOOL on = gl_ff_is_enabled(ctx, cap, &known);
        if (!known)
            gl_error(ctx, GL_INVALID_ENUM);
        return on ? GL_TRUE : GL_FALSE;
    }
    return *p ? GL_TRUE : GL_FALSE;
}

static void set_indexed(GLenum cap, GLuint index, BOOL on)
{
    GL_CONTEXT_OR_RETURN();
    if (cap != GL_BLEND) {
        set_capability(cap, on);
        return;
    }
    if (index >= MIME_GPU_MAX_COLORS) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    GlBlend *b = gl_blend_at(ctx, index);
    if (b->enabled != on) {
        b->enabled = on;
        ctx->dirty |= DIRTY_PIPELINE;
    }
}

GLAPI void APIENTRY glEnablei(GLenum cap, GLuint index)
{
    set_indexed(cap, index, TRUE);
}

GLAPI void APIENTRY glDisablei(GLenum cap, GLuint index)
{
    set_indexed(cap, index, FALSE);
}

GLAPI GLboolean APIENTRY glIsEnabledi(GLenum cap, GLuint index)
{
    GL_CONTEXT_OR_RETURN(GL_FALSE);
    if (cap != GL_BLEND)
        return glIsEnabled(cap);
    if (index >= MIME_GPU_MAX_COLORS) {
        gl_error(ctx, GL_INVALID_VALUE);
        return GL_FALSE;
    }
    return gl_blend_at(ctx, index)->enabled ? GL_TRUE : GL_FALSE;
}

/* ---------------------------------------------------------------- blending */

static BOOL blend_factor_valid(GLenum f, BOOL source)
{
    switch (f) {
    case GL_ZERO:
    case GL_ONE:
    case GL_SRC_COLOR:
    case GL_ONE_MINUS_SRC_COLOR:
    case GL_DST_COLOR:
    case GL_ONE_MINUS_DST_COLOR:
    case GL_SRC_ALPHA:
    case GL_ONE_MINUS_SRC_ALPHA:
    case GL_DST_ALPHA:
    case GL_ONE_MINUS_DST_ALPHA:
    case GL_CONSTANT_COLOR:
    case GL_ONE_MINUS_CONSTANT_COLOR:
    case GL_CONSTANT_ALPHA:
    case GL_ONE_MINUS_CONSTANT_ALPHA:
    case GL_SRC1_COLOR:
    case GL_ONE_MINUS_SRC1_COLOR:
    case GL_SRC1_ALPHA:
    case GL_ONE_MINUS_SRC1_ALPHA:
        return TRUE;
    case GL_SRC_ALPHA_SATURATE:
        return source;
    default:
        return FALSE;
    }
}

static BOOL blend_equation_valid(GLenum e)
{
    return e == GL_FUNC_ADD || e == GL_FUNC_SUBTRACT || e == GL_FUNC_REVERSE_SUBTRACT || e == GL_MIN || e == GL_MAX;
}

static BOOL compare_valid(GLenum f)
{
    return f >= GL_NEVER && f <= GL_ALWAYS;
}

static BOOL stencil_op_valid(GLenum o)
{
    return o == GL_KEEP || o == GL_ZERO || o == GL_REPLACE || o == GL_INCR || o == GL_DECR || o == GL_INVERT ||
           o == GL_INCR_WRAP || o == GL_DECR_WRAP;
}

static void blend_funcs(GlContext *ctx, int index, GLenum src_rgb, GLenum dst_rgb, GLenum src_alpha, GLenum dst_alpha)
{
    if (!blend_factor_valid(src_rgb, TRUE) || !blend_factor_valid(dst_rgb, FALSE) || !blend_factor_valid(src_alpha, TRUE) ||
        !blend_factor_valid(dst_alpha, FALSE)) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    for (unsigned i = index < 0 ? 0 : (unsigned)index; i < (index < 0 ? MIME_GPU_MAX_COLORS : (unsigned)index + 1); i++) {
        GlBlend *b = gl_blend_at(ctx, i);
        b->src_rgb = src_rgb;
        b->dst_rgb = dst_rgb;
        b->src_alpha = src_alpha;
        b->dst_alpha = dst_alpha;
    }
    ctx->dirty |= DIRTY_PIPELINE;
}

static void blend_equations(GlContext *ctx, int index, GLenum rgb, GLenum alpha)
{
    if (!blend_equation_valid(rgb) || !blend_equation_valid(alpha)) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    for (unsigned i = index < 0 ? 0 : (unsigned)index; i < (index < 0 ? MIME_GPU_MAX_COLORS : (unsigned)index + 1); i++) {
        GlBlend *b = gl_blend_at(ctx, i);
        b->eq_rgb = rgb;
        b->eq_alpha = alpha;
    }
    ctx->dirty |= DIRTY_PIPELINE;
}

GLAPI void APIENTRY glBlendFunc(GLenum src, GLenum dst)
{
    GL_CONTEXT_OR_RETURN();
    if (!blend_factor_valid(src, TRUE) || !blend_factor_valid(dst, FALSE)) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    blend_funcs(ctx, -1, src, dst, src, dst);
}

GLAPI void APIENTRY glBlendFuncSeparate(GLenum src_rgb, GLenum dst_rgb, GLenum src_alpha, GLenum dst_alpha)
{
    GL_CONTEXT_OR_RETURN();
    blend_funcs(ctx, -1, src_rgb, dst_rgb, src_alpha, dst_alpha);
}

GLAPI void APIENTRY glBlendEquation(GLenum mode)
{
    GL_CONTEXT_OR_RETURN();
    blend_equations(ctx, -1, mode, mode);
}

GLAPI void APIENTRY glBlendEquationSeparate(GLenum rgb, GLenum alpha)
{
    GL_CONTEXT_OR_RETURN();
    blend_equations(ctx, -1, rgb, alpha);
}

#define BUFFER_OR_RETURN()                                                                                             \
    GL_CONTEXT_OR_RETURN();                                                                                            \
    if (buf >= MIME_GPU_MAX_COLORS) {                                                                                  \
        gl_error(ctx, GL_INVALID_VALUE);                                                                               \
        return;                                                                                                        \
    }

GLAPI void APIENTRY glBlendFunci(GLuint buf, GLenum src, GLenum dst)
{
    BUFFER_OR_RETURN();
    blend_funcs(ctx, (int)buf, src, dst, src, dst);
}

GLAPI void APIENTRY glBlendFuncSeparatei(GLuint buf, GLenum src_rgb, GLenum dst_rgb, GLenum src_alpha, GLenum dst_alpha)
{
    BUFFER_OR_RETURN();
    blend_funcs(ctx, (int)buf, src_rgb, dst_rgb, src_alpha, dst_alpha);
}

GLAPI void APIENTRY glBlendEquationi(GLuint buf, GLenum mode)
{
    BUFFER_OR_RETURN();
    blend_equations(ctx, (int)buf, mode, mode);
}

GLAPI void APIENTRY glBlendEquationSeparatei(GLuint buf, GLenum rgb, GLenum alpha)
{
    BUFFER_OR_RETURN();
    blend_equations(ctx, (int)buf, rgb, alpha);
}

GLAPI void APIENTRY glBlendColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    GL_CONTEXT_OR_RETURN();
    if (ctx->blend_color[0] == r && ctx->blend_color[1] == g &&
        ctx->blend_color[2] == b && ctx->blend_color[3] == a)
        return;
    ctx->blend_color[0] = r;
    ctx->blend_color[1] = g;
    ctx->blend_color[2] = b;
    ctx->blend_color[3] = a;
    ctx->dirty |= DIRTY_BLEND_COLOR;
}

GLAPI void APIENTRY glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a)
{
    GL_CONTEXT_OR_RETURN();
    BOOL changed = FALSE;
    for (unsigned i = 0; i < MIME_GPU_MAX_COLORS; i++) {
        GLboolean *m = gl_color_mask_at(ctx, i);
        if (m[0] != r || m[1] != g || m[2] != b || m[3] != a) {
            m[0] = r;
            m[1] = g;
            m[2] = b;
            m[3] = a;
            changed = TRUE;
        }
    }
    if (changed)
        ctx->dirty |= DIRTY_PIPELINE;
}

GLAPI void APIENTRY glColorMaski(GLuint buf, GLboolean r, GLboolean g, GLboolean b, GLboolean a)
{
    BUFFER_OR_RETURN();
    GLboolean *m = gl_color_mask_at(ctx, buf);
    if (m[0] == r && m[1] == g && m[2] == b && m[3] == a)
        return;
    m[0] = r;
    m[1] = g;
    m[2] = b;
    m[3] = a;
    ctx->dirty |= DIRTY_PIPELINE;
}

/* ---------------------------------------------------------------- depth and stencil */

GLAPI void APIENTRY glDepthFunc(GLenum func)
{
    GL_CONTEXT_OR_RETURN();
    if (!compare_valid(func)) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (ctx->depth_func == func)
        return;
    ctx->depth_func = func;
    ctx->dirty |= DIRTY_DEPTH;
}

GLAPI void APIENTRY glDepthMask(GLboolean flag)
{
    GL_CONTEXT_OR_RETURN();
    if (ctx->depth_mask == flag)
        return;
    ctx->depth_mask = flag;
    ctx->dirty |= DIRTY_DEPTH;
}

GLAPI void APIENTRY glDepthRange(GLdouble n, GLdouble f)
{
    GL_CONTEXT_OR_RETURN();
    ctx->depth_range[0] = n < 0 ? 0 : n > 1 ? 1 : n;
    ctx->depth_range[1] = f < 0 ? 0 : f > 1 ? 1 : f;
    gl_stage_depth_changed(ctx);
    ctx->dirty |= DIRTY_VIEWPORT;
}

GLAPI void APIENTRY glDepthRangef(GLfloat n, GLfloat f)
{
    glDepthRange(n, f);
}

GLAPI void APIENTRY glClearDepth(GLdouble d)
{
    GL_CONTEXT_OR_RETURN();
    ctx->clear_depth = d < 0 ? 0 : d > 1 ? 1 : d;
}

GLAPI void APIENTRY glClearDepthf(GLfloat d)
{
    glClearDepth(d);
}

GLAPI void APIENTRY glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    GL_CONTEXT_OR_RETURN();
    ctx->clear_color[0] = r;
    ctx->clear_color[1] = g;
    ctx->clear_color[2] = b;
    ctx->clear_color[3] = a;
}

GLAPI void APIENTRY glClearStencil(GLint s)
{
    GL_CONTEXT_OR_RETURN();
    ctx->clear_stencil = s;
}

static void stencil_faces(GLenum face, int *first, int *last)
{
    *first = face == GL_BACK ? 1 : 0;
    *last = face == GL_FRONT ? 0 : 1;
}

GLAPI void APIENTRY glStencilFuncSeparate(GLenum face, GLenum func, GLint ref, GLuint mask)
{
    GL_CONTEXT_OR_RETURN();
    if ((face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) || !compare_valid(func)) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    int a, b;
    stencil_faces(face, &a, &b);
    BOOL changed = FALSE;
    for (int f = a; f <= b; f++) {
        if (ctx->stencil_func[f] != func || ctx->stencil_ref[f] != ref || ctx->stencil_value_mask[f] != mask) {
            ctx->stencil_func[f] = func;
            ctx->stencil_ref[f] = ref;
            ctx->stencil_value_mask[f] = mask;
            changed = TRUE;
        }
    }
    if (changed)
        ctx->dirty |= DIRTY_DEPTH;
}

GLAPI void APIENTRY glStencilFunc(GLenum func, GLint ref, GLuint mask)
{
    glStencilFuncSeparate(GL_FRONT_AND_BACK, func, ref, mask);
}

GLAPI void APIENTRY glStencilOpSeparate(GLenum face, GLenum fail, GLenum zfail, GLenum zpass)
{
    GL_CONTEXT_OR_RETURN();
    if ((face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) || !stencil_op_valid(fail) ||
        !stencil_op_valid(zfail) || !stencil_op_valid(zpass)) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    int a, b;
    stencil_faces(face, &a, &b);
    BOOL changed = FALSE;
    for (int f = a; f <= b; f++) {
        if (ctx->stencil_fail[f] != fail || ctx->stencil_zfail[f] != zfail || ctx->stencil_zpass[f] != zpass) {
            ctx->stencil_fail[f] = fail;
            ctx->stencil_zfail[f] = zfail;
            ctx->stencil_zpass[f] = zpass;
            changed = TRUE;
        }
    }
    if (changed)
        ctx->dirty |= DIRTY_DEPTH;
}

GLAPI void APIENTRY glStencilOp(GLenum fail, GLenum zfail, GLenum zpass)
{
    glStencilOpSeparate(GL_FRONT_AND_BACK, fail, zfail, zpass);
}

GLAPI void APIENTRY glStencilMaskSeparate(GLenum face, GLuint mask)
{
    GL_CONTEXT_OR_RETURN();
    if (face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    int a, b;
    stencil_faces(face, &a, &b);
    BOOL changed = FALSE;
    for (int f = a; f <= b; f++) {
        if (ctx->stencil_write_mask[f] != mask) {
            ctx->stencil_write_mask[f] = mask;
            changed = TRUE;
        }
    }
    if (changed)
        ctx->dirty |= DIRTY_DEPTH;
}

GLAPI void APIENTRY glStencilMask(GLuint mask)
{
    glStencilMaskSeparate(GL_FRONT_AND_BACK, mask);
}

/* ---------------------------------------------------------------- rasterizer */

GLAPI void APIENTRY glCullFace(GLenum mode)
{
    GL_CONTEXT_OR_RETURN();
    if (mode != GL_FRONT && mode != GL_BACK && mode != GL_FRONT_AND_BACK) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (ctx->cull_mode == mode)
        return;
    ctx->cull_mode = mode;
    ctx->dirty |= DIRTY_RASTER;
}

GLAPI void APIENTRY glFrontFace(GLenum mode)
{
    GL_CONTEXT_OR_RETURN();
    if (mode != GL_CW && mode != GL_CCW) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (ctx->front_face == mode)
        return;
    ctx->front_face = mode;
    ctx->dirty |= DIRTY_RASTER;
}

GLAPI void APIENTRY glPolygonMode(GLenum face, GLenum mode)
{
    GL_CONTEXT_OR_RETURN();
    if ((face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) ||
        (mode != GL_POINT && mode != GL_LINE && mode != GL_FILL)) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (ctx->polygon_mode == mode)
        return;
    ctx->polygon_mode = mode;
    ctx->dirty |= DIRTY_RASTER;
}

GLAPI void APIENTRY glPolygonOffset(GLfloat factor, GLfloat units)
{
    GL_CONTEXT_OR_RETURN();
    if (ctx->offset_factor == factor && ctx->offset_units == units && ctx->offset_clamp == 0)
        return;
    ctx->offset_factor = factor;
    ctx->offset_units = units;
    ctx->offset_clamp = 0;
    ctx->dirty |= DIRTY_RASTER;
}

GLAPI void APIENTRY glLineWidth(GLfloat width)
{
    GL_CONTEXT_OR_RETURN();
    if (!(width > 0)) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (ctx->line_width == width)
        return;
    ctx->line_width = width;
    ctx->dirty |= DIRTY_RASTER;
}

GLAPI void APIENTRY glPointSize(GLfloat size)
{
    GL_CONTEXT_OR_RETURN();
    if (!(size > 0)) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    ctx->point_size = size;
}

/*
 * the point parameters of OpenGL 1.4 and of the extensions before it. the size limits clamp the size a draw uses and
 * the rest is kept for queries: the distance attenuation of points is not applied.
 */
static void point_parameters(GlContext *ctx, GLenum pname, const GLfloat *v)
{
    switch (pname) {
    case GL_POINT_SIZE_MIN:
        if (v[0] < 0)
            gl_error(ctx, GL_INVALID_VALUE);
        else
            ctx->point_size_min = v[0];
        break;
    case GL_POINT_SIZE_MAX:
        if (v[0] < 0)
            gl_error(ctx, GL_INVALID_VALUE);
        else
            ctx->point_size_max = v[0];
        break;
    case GL_POINT_FADE_THRESHOLD_SIZE:
        if (v[0] < 0)
            gl_error(ctx, GL_INVALID_VALUE);
        else
            ctx->point_fade_threshold = v[0];
        break;
    case GL_POINT_DISTANCE_ATTENUATION:
        memcpy(ctx->point_attenuation, v, sizeof(ctx->point_attenuation));
        break;
    case GL_POINT_SPRITE_COORD_ORIGIN:
        if ((GLenum)v[0] != GL_UPPER_LEFT && (GLenum)v[0] != GL_LOWER_LEFT)
            gl_error(ctx, GL_INVALID_VALUE);
        else
            ctx->point_sprite_origin = (GLenum)v[0];
        break;
    default:
        gl_error(ctx, GL_INVALID_ENUM);
    }
}

GLfloat gl_point_size(const GlContext *ctx)
{
    GLfloat size = ctx->point_size;
    if (size < ctx->point_size_min)
        size = ctx->point_size_min;
    if (size > ctx->point_size_max)
        size = ctx->point_size_max;
    return size;
}

GLAPI void APIENTRY glPointParameterf(GLenum pname, GLfloat value)
{
    GL_CONTEXT_OR_RETURN();
    point_parameters(ctx, pname, &value);
}

GLAPI void APIENTRY glPointParameterfv(GLenum pname, const GLfloat *values)
{
    GL_CONTEXT_OR_RETURN();
    if (!values)
        return;
    point_parameters(ctx, pname, values);
}

GLAPI void APIENTRY glPointParameteri(GLenum pname, GLint value)
{
    GL_CONTEXT_OR_RETURN();
    GLfloat v = (GLfloat)value;
    point_parameters(ctx, pname, &v);
}

GLAPI void APIENTRY glPointParameteriv(GLenum pname, const GLint *values)
{
    GL_CONTEXT_OR_RETURN();
    if (!values)
        return;
    GLfloat v[3] = {(GLfloat)values[0], pname == GL_POINT_DISTANCE_ATTENUATION ? (GLfloat)values[1] : 0,
                    pname == GL_POINT_DISTANCE_ATTENUATION ? (GLfloat)values[2] : 0};
    point_parameters(ctx, pname, v);
}

GLAPI void APIENTRY glPointParameterfARB(GLenum pname, GLfloat value)
{
    glPointParameterf(pname, value);
}

GLAPI void APIENTRY glPointParameterfvARB(GLenum pname, const GLfloat *values)
{
    glPointParameterfv(pname, values);
}

GLAPI void APIENTRY glPointParameterfEXT(GLenum pname, GLfloat value)
{
    glPointParameterf(pname, value);
}

GLAPI void APIENTRY glPointParameterfvEXT(GLenum pname, const GLfloat *values)
{
    glPointParameterfv(pname, values);
}

GLAPI void APIENTRY glViewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
    GL_CONTEXT_OR_RETURN();
    if (w < 0 || h < 0) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (ctx->viewport[0] == x && ctx->viewport[1] == y && ctx->viewport[2] == w && ctx->viewport[3] == h)
        return;
    ctx->viewport[0] = x;
    ctx->viewport[1] = y;
    ctx->viewport[2] = w;
    ctx->viewport[3] = h;
    gl_stage_viewport_changed(ctx);
    ctx->dirty |= DIRTY_VIEWPORT;
}

GLAPI void APIENTRY glScissor(GLint x, GLint y, GLsizei w, GLsizei h)
{
    GL_CONTEXT_OR_RETURN();
    if (w < 0 || h < 0) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (ctx->scissor[0] == x && ctx->scissor[1] == y && ctx->scissor[2] == w && ctx->scissor[3] == h)
        return;
    ctx->scissor[0] = x;
    ctx->scissor[1] = y;
    ctx->scissor[2] = w;
    ctx->scissor[3] = h;
    gl_stage_scissor_changed(ctx);
    ctx->dirty |= DIRTY_SCISSOR;
}

static int hint_index(GLenum target)
{
    switch (target) {
    case GL_PERSPECTIVE_CORRECTION_HINT:
        return 0;
    case GL_POINT_SMOOTH_HINT:
        return 1;
    case GL_LINE_SMOOTH_HINT:
        return 2;
    case GL_POLYGON_SMOOTH_HINT:
        return 3;
    case GL_FOG_HINT:
        return 4;
    case GL_GENERATE_MIPMAP_HINT:
        return 5;
    case GL_TEXTURE_COMPRESSION_HINT:
        return 6;
    case GL_FRAGMENT_SHADER_DERIVATIVE_HINT:
        return 7;
    default:
        return -1;
    }
}

GLAPI void APIENTRY glHint(GLenum target, GLenum mode)
{
    GL_CONTEXT_OR_RETURN();
    int i = hint_index(target);
    if (i < 0 || (mode != GL_DONT_CARE && mode != GL_FASTEST && mode != GL_NICEST)) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    ctx->hints[i] = mode;
}

GLAPI void APIENTRY glPixelStorei(GLenum pname, GLint param)
{
    GL_CONTEXT_OR_RETURN();
    /* a negative length or skip is no value, and nothing is changed. */
    switch (pname) {
    case GL_UNPACK_ROW_LENGTH:
    case GL_UNPACK_SKIP_ROWS:
    case GL_UNPACK_SKIP_PIXELS:
    case GL_UNPACK_IMAGE_HEIGHT:
    case GL_UNPACK_SKIP_IMAGES:
    case GL_PACK_ROW_LENGTH:
    case GL_PACK_SKIP_ROWS:
    case GL_PACK_SKIP_PIXELS:
    case GL_PACK_IMAGE_HEIGHT:
    case GL_PACK_SKIP_IMAGES:
        if (param < 0) {
            gl_error(ctx, GL_INVALID_VALUE);
            return;
        }
        break;
    default:
        break;
    }
    switch (pname) {
    case GL_PACK_ALIGNMENT:
        if (param != 1 && param != 2 && param != 4 && param != 8) {
            gl_error(ctx, GL_INVALID_VALUE);
            return;
        }
        ctx->pack_alignment = param;
        break;
    case GL_UNPACK_LSB_FIRST:
        ctx->unpack_lsb_first = param != 0;
        break;
    case GL_UNPACK_SWAP_BYTES:
        ctx->unpack_swap_bytes = param != 0;
        break;
    case GL_UNPACK_ALIGNMENT:
        if (param != 1 && param != 2 && param != 4 && param != 8) {
            gl_error(ctx, GL_INVALID_VALUE);
            return;
        }
        ctx->unpack_alignment = param;
        break;
    case GL_UNPACK_ROW_LENGTH:
        ctx->unpack_row_length = param;
        break;
    case GL_UNPACK_SKIP_ROWS:
        ctx->unpack_skip_rows = param;
        break;
    case GL_UNPACK_SKIP_PIXELS:
        ctx->unpack_skip_pixels = param;
        break;
    case GL_UNPACK_IMAGE_HEIGHT:
        ctx->unpack_image_height = param;
        break;
    case GL_UNPACK_SKIP_IMAGES:
        ctx->unpack_skip_images = param;
        break;
    case GL_PACK_ROW_LENGTH:
        ctx->pack_row_length = param;
        break;
    case GL_PACK_SKIP_ROWS:
        ctx->pack_skip_rows = param;
        break;
    case GL_PACK_SKIP_PIXELS:
        ctx->pack_skip_pixels = param;
        break;
    case GL_PACK_IMAGE_HEIGHT:
        ctx->pack_image_height = param;
        break;
    case GL_PACK_SKIP_IMAGES:
        ctx->pack_skip_images = param;
        break;
    case GL_PACK_SWAP_BYTES:
    case GL_PACK_LSB_FIRST:
        break;
    default:
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
}

GLAPI void APIENTRY glPixelStoref(GLenum pname, GLfloat param)
{
    glPixelStorei(pname, (GLint)param);
}

/* ---------------------------------------------------------------- flushing */

/* Front-buffer rendering is visible on a flush even in a double-buffered window. */
static void present_front_buffer(GlContext *ctx)
{
    BOOL front = ctx->draw_buffer == GL_FRONT || ctx->draw_buffer == GL_FRONT_LEFT ||
                 ctx->draw_buffer == GL_LEFT || ctx->draw_buffer == GL_FRONT_AND_BACK;
    if (ctx->surface && !ctx->draw_fbo && (!(ctx->pfd.dwFlags & PFD_DOUBLEBUFFER) || front))
        wglSwapBuffers(ctx->dc);
}

GLAPI void APIENTRY glFlush(void)
{
    GL_CONTEXT_OR_RETURN();
    gl_device_lock();
    gl_emit(MIME_GPU_FLUSH, sizeof(MimeGpuCmd));
    gl_publish();
    gl_device_unlock();
    present_front_buffer(ctx);
}

GLAPI void APIENTRY glFinish(void)
{
    GL_CONTEXT_OR_RETURN();
    gl_device_lock();
    gl_flush_clears(ctx);
    uint64_t f = GlDev.put == GlDev.fenced ? GlDev.fence : gl_fence();
    gl_device_unlock();
    gl_wait(f);
    present_front_buffer(ctx);
}

/* ---------------------------------------------------------------- strings */

static const char *gl_vendor_text(void)
{
  if (MimeArm64Machine())
    return "Qualcomm";

  switch (GlDev.hdr->vendor_id) {
    case 0x10DE:
      return "NVIDIA Corporation";
    case 0x1002:
      return "ATI Technologies Inc.";
    case 0x8086:
      return "Intel";
    case 0x5143:
      return "Qualcomm";
    case 0x13B5:
      return "ARM";
    case 0x10005:
      return "Mesa";
    default:
      return "Unknown";
  }
}

static const char *gl_renderer_text(void)
{
  if (MimeArm64Machine())
    return "Qualcomm Adreno X1-85";
  return GlDev.hdr->renderer[0] ? GlDev.hdr->renderer : "OpenGL";
}

static const char *gl_version_text(GlContext *ctx)
{
  if (!ctx->version[0]) {
    USHORT parts[4] = {31, 0, 63, 7};
    if (!MimeArm64Machine())
      MimeGpuDriverVersion(GlDev.hdr->vendor_id, GlDev.hdr->driver_version,
                           parts);
    _snprintf(ctx->version, sizeof(ctx->version),
              "%d.%d.0 - Build %u.%u.%u.%u", ctx->major, ctx->minor,
              parts[0], parts[1], parts[2], parts[3]);
  }
  return ctx->version;
}

static const char *gl_glsl_text(int major, int minor)
{
    static char text[8];
    if (major == 4) {
        _snprintf(text, sizeof(text), "4.%d0", minor);
        return text;
    }
    if (major == 3 && minor >= 2)
        return minor == 3 ? "3.30" : "1.50";
    return "1.30";
}

GLAPI const GLubyte *APIENTRY glGetString(GLenum name)
{
    GL_CONTEXT_OR_RETURN(nullptr);
    switch (name) {
    case GL_VENDOR:
        return (const GLubyte *)(ctx->software ? "Microsoft Corporation" : gl_vendor_text());
    case GL_RENDERER:
        return (const GLubyte *)(ctx->software ? "GDI Generic" : gl_renderer_text());
    case GL_VERSION:
        return (const GLubyte *)(ctx->software ? "1.1.0" :
                                 gl_version_text(ctx));
    case GL_SHADING_LANGUAGE_VERSION:
        if (ctx->software) {
            gl_error(ctx, GL_INVALID_ENUM);
            return nullptr;
        }
        return (const GLubyte *)gl_glsl_text(ctx->major, ctx->minor);
    case GL_EXTENSIONS:
        if (ctx->profile == WGL_CONTEXT_CORE_PROFILE_BIT_ARB) {
            gl_error(ctx, GL_INVALID_ENUM);
            return nullptr;
        }
        return (const GLubyte *)(ctx->software ? "GL_WIN_swap_hint GL_EXT_bgra GL_EXT_paletted_texture" : gl_extension_string());
    default:
        gl_error(ctx, GL_INVALID_ENUM);
        return nullptr;
    }
}

GLAPI const GLubyte *APIENTRY glGetStringi(GLenum name, GLuint index)
{
    GL_CONTEXT_OR_RETURN(nullptr);
    const char *e = name == GL_EXTENSIONS ? gl_extension_at(index) : nullptr;
    if (!e)
        gl_error(ctx, name != GL_EXTENSIONS ? GL_INVALID_ENUM : GL_INVALID_VALUE);
    return (const GLubyte *)e;
}

/* ---------------------------------------------------------------- queries */

static GLint gl_enum_of_bool(BOOL b)
{
    return b ? GL_TRUE : GL_FALSE;
}

/* values as doubles; the typed getters convert. returns the count, 0 if pname is unknown. */
static int get_values(GlContext *ctx, GLenum pname, GLdouble *v, BOOL *colors)
{
    *colors = FALSE;
    switch (pname) {
    case GL_MAJOR_VERSION:
        v[0] = ctx->major;
        return 1;
    case GL_MINOR_VERSION:
        v[0] = ctx->minor;
        return 1;
    case GL_NUM_EXTENSIONS:
        v[0] = gl_extension_count();
        return 1;
    case GL_CONTEXT_PROFILE_MASK:
        v[0] = ctx->profile == WGL_CONTEXT_CORE_PROFILE_BIT_ARB ? GL_CONTEXT_CORE_PROFILE_BIT
                                                                : GL_CONTEXT_COMPATIBILITY_PROFILE_BIT;
        return 1;
    case GL_CONTEXT_FLAGS:
        v[0] = ctx->flags;
        return 1;
    case GL_QUADS_FOLLOW_PROVOKING_VERTEX_CONVENTION:
        v[0] = GL_TRUE;
        return 1;
    case GL_PROVOKING_VERTEX:
        v[0] = ctx->provoking_vertex;
        return 1;
    case GL_CLAMP_VERTEX_COLOR:
    case GL_CLAMP_FRAGMENT_COLOR:
    case GL_CLAMP_READ_COLOR:
        v[0] = ctx->clamp[pname - GL_CLAMP_VERTEX_COLOR];
        return 1;
    case GL_SAMPLE_COVERAGE_VALUE:
        v[0] = ctx->sample_coverage;
        return 1;
    case GL_SAMPLE_COVERAGE_INVERT:
        v[0] = ctx->sample_coverage_invert;
        return 1;
    case GL_SAMPLE_MASK_VALUE:
        v[0] = ctx->sample_mask;
        return 1;
    case GL_MIN_SAMPLE_SHADING_VALUE:
        v[0] = ctx->min_sample_shading;
        return 1;
    case GL_PRIMITIVE_RESTART_INDEX:
        v[0] = ctx->restart_index;
        return 1;
    case GL_CURRENT_SECONDARY_COLOR:
        *colors = TRUE;
        for (int i = 0; i < 4; i++)
            v[i] = ctx->ff.secondary[i];
        return 4;
    case GL_CURRENT_FOG_COORD:
        v[0] = ctx->ff.fog_coord;
        return 1;
    case GL_MAX_TEXTURE_SIZE:
    case GL_MAX_RENDERBUFFER_SIZE:
    case GL_MAX_RECTANGLE_TEXTURE_SIZE:
    case GL_MAX_CUBE_MAP_TEXTURE_SIZE:
        v[0] = 16384;
        return 1;
    case GL_MAX_3D_TEXTURE_SIZE:
        v[0] = 2048;
        return 1;
    case GL_MAX_ARRAY_TEXTURE_LAYERS:
        v[0] = 2048;
        return 1;
    case GL_MAX_VIEWPORT_DIMS:
        v[0] = v[1] = 16384;
        return 2;
    case GL_MAX_TEXTURE_IMAGE_UNITS:
    case GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS:
    case GL_MAX_TEXTURE_UNITS:
        v[0] = 16;
        return 1;
    case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS:
        v[0] = 32;
        return 1;
    case GL_MAX_VERTEX_ATTRIBS:
        v[0] = MIME_GPU_MAX_ATTRIBS;
        return 1;
    case GL_MAX_VERTEX_UNIFORM_COMPONENTS:
    case GL_MAX_FRAGMENT_UNIFORM_COMPONENTS:
        v[0] = 1024;
        return 1;
    case GL_MAX_VERTEX_UNIFORM_VECTORS:
    case GL_MAX_FRAGMENT_UNIFORM_VECTORS:
        v[0] = 256;
        return 1;
    case GL_MAX_VARYING_COMPONENTS:
        v[0] = 64;
        return 1;
    case GL_MAX_VARYING_VECTORS:
        v[0] = 16;
        return 1;
    case GL_MAX_DRAW_BUFFERS:
    case GL_MAX_COLOR_ATTACHMENTS:
        v[0] = MIME_GPU_MAX_COLORS;
        return 1;
    case GL_MAX_SAMPLES:
        v[0] = 4;
        return 1;
    case GL_MAX_ELEMENTS_VERTICES:
    case GL_MAX_ELEMENTS_INDICES:
        v[0] = 1 << 20;
        return 1;
    case GL_MAX_TEXTURE_LOD_BIAS:
        v[0] = 16;
        return 1;
    case GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT:
        v[0] = 16;
        return 1;
    case GL_ALIASED_LINE_WIDTH_RANGE:
    case GL_SMOOTH_LINE_WIDTH_RANGE:
        v[0] = 1;
        v[1] = 64;
        return 2;
    case GL_ALIASED_POINT_SIZE_RANGE:
    case GL_POINT_SIZE_RANGE:
        v[0] = 1;
        v[1] = 511;
        return 2;
    case GL_SUBPIXEL_BITS:
        v[0] = 8;
        return 1;
    case GL_SAMPLE_BUFFERS:
        v[0] = 0;
        return 1;
    case GL_SAMPLES:
        v[0] = 0;
        return 1;
    case GL_RED_BITS:
    case GL_GREEN_BITS:
    case GL_BLUE_BITS:
        v[0] = 8;
        return 1;
    case GL_ALPHA_BITS:
        v[0] = ctx->draw_fbo ? 8 : ctx->pfd.cAlphaBits;
        return 1;
    case GL_DEPTH_BITS:
        v[0] = ctx->draw_fbo ? 24 : ctx->pfd.cDepthBits;
        return 1;
    case GL_STENCIL_BITS:
        v[0] = ctx->draw_fbo ? 8 : ctx->pfd.cStencilBits;
        return 1;
    case GL_DOUBLEBUFFER:
        v[0] = ctx->draw_fbo || (ctx->pfd.dwFlags & PFD_DOUBLEBUFFER);
        return 1;
    case GL_STEREO:
        v[0] = 0;
        return 1;
    case GL_VIEWPORT:
        for (int i = 0; i < 4; i++)
            v[i] = ctx->viewport[i];
        return 4;
    case GL_SCISSOR_BOX:
        for (int i = 0; i < 4; i++)
            v[i] = ctx->scissor[i];
        return 4;
    case GL_DEPTH_RANGE:
        v[0] = ctx->depth_range[0];
        v[1] = ctx->depth_range[1];
        return 2;
    case GL_COLOR_CLEAR_VALUE:
        *colors = TRUE;
        for (int i = 0; i < 4; i++)
            v[i] = ctx->clear_color[i];
        return 4;
    case GL_BLEND_COLOR:
        *colors = TRUE;
        for (int i = 0; i < 4; i++)
            v[i] = ctx->blend_color[i];
        return 4;
    case GL_COLOR_WRITEMASK:
        for (int i = 0; i < 4; i++)
            v[i] = ctx->color_mask[i];
        return 4;
    case GL_DEPTH_CLEAR_VALUE:
        v[0] = ctx->clear_depth;
        return 1;
    case GL_STENCIL_CLEAR_VALUE:
        v[0] = ctx->clear_stencil;
        return 1;
    case GL_DEPTH_WRITEMASK:
        v[0] = ctx->depth_mask;
        return 1;
    case GL_DEPTH_FUNC:
        v[0] = ctx->depth_func;
        return 1;
    case GL_STENCIL_FUNC:
        v[0] = ctx->stencil_func[0];
        return 1;
    case GL_STENCIL_REF:
        v[0] = ctx->stencil_ref[0];
        return 1;
    case GL_STENCIL_VALUE_MASK:
        v[0] = ctx->stencil_value_mask[0];
        return 1;
    case GL_STENCIL_WRITEMASK:
        v[0] = ctx->stencil_write_mask[0];
        return 1;
    case GL_STENCIL_FAIL:
        v[0] = ctx->stencil_fail[0];
        return 1;
    case GL_STENCIL_PASS_DEPTH_FAIL:
        v[0] = ctx->stencil_zfail[0];
        return 1;
    case GL_STENCIL_PASS_DEPTH_PASS:
        v[0] = ctx->stencil_zpass[0];
        return 1;
    case GL_STENCIL_BACK_FUNC:
        v[0] = ctx->stencil_func[1];
        return 1;
    case GL_STENCIL_BACK_REF:
        v[0] = ctx->stencil_ref[1];
        return 1;
    case GL_STENCIL_BACK_VALUE_MASK:
        v[0] = ctx->stencil_value_mask[1];
        return 1;
    case GL_STENCIL_BACK_WRITEMASK:
        v[0] = ctx->stencil_write_mask[1];
        return 1;
    case GL_STENCIL_BACK_FAIL:
        v[0] = ctx->stencil_fail[1];
        return 1;
    case GL_STENCIL_BACK_PASS_DEPTH_FAIL:
        v[0] = ctx->stencil_zfail[1];
        return 1;
    case GL_STENCIL_BACK_PASS_DEPTH_PASS:
        v[0] = ctx->stencil_zpass[1];
        return 1;
    case GL_BLEND_SRC_RGB:
        v[0] = ctx->blend.src_rgb;
        return 1;
    case GL_BLEND_DST_RGB:
        v[0] = ctx->blend.dst_rgb;
        return 1;
    case GL_BLEND_SRC_ALPHA:
        v[0] = ctx->blend.src_alpha;
        return 1;
    case GL_BLEND_DST_ALPHA:
        v[0] = ctx->blend.dst_alpha;
        return 1;
    case GL_BLEND_EQUATION_RGB:
        v[0] = ctx->blend.eq_rgb;
        return 1;
    case GL_BLEND_EQUATION_ALPHA:
        v[0] = ctx->blend.eq_alpha;
        return 1;
    case GL_CULL_FACE_MODE:
        v[0] = ctx->cull_mode;
        return 1;
    case GL_FRONT_FACE:
        v[0] = ctx->front_face;
        return 1;
    case GL_POLYGON_MODE:
        v[0] = v[1] = ctx->polygon_mode;
        return 2;
    case GL_POLYGON_OFFSET_FACTOR:
        v[0] = ctx->offset_factor;
        return 1;
    case GL_POLYGON_OFFSET_UNITS:
        v[0] = ctx->offset_units;
        return 1;
    case GL_LINE_WIDTH:
        v[0] = ctx->line_width;
        return 1;
    case GL_POINT_SIZE:
        v[0] = ctx->point_size;
        return 1;
    case GL_POINT_SIZE_MIN:
        v[0] = ctx->point_size_min;
        return 1;
    case GL_POINT_SIZE_MAX:
        v[0] = ctx->point_size_max;
        return 1;
    case GL_POINT_FADE_THRESHOLD_SIZE:
        v[0] = ctx->point_fade_threshold;
        return 1;
    case GL_POINT_DISTANCE_ATTENUATION:
        for (int i = 0; i < 3; i++)
            v[i] = ctx->point_attenuation[i];
        return 3;
    case GL_PACK_ALIGNMENT:
        v[0] = ctx->pack_alignment;
        return 1;
    case GL_UNPACK_ALIGNMENT:
        v[0] = ctx->unpack_alignment;
        return 1;
    case GL_UNPACK_ROW_LENGTH:
        v[0] = ctx->unpack_row_length;
        return 1;
    case GL_PACK_ROW_LENGTH:
        v[0] = ctx->pack_row_length;
        return 1;
    case GL_UNPACK_SKIP_ROWS:
        v[0] = ctx->unpack_skip_rows;
        return 1;
    case GL_UNPACK_SKIP_PIXELS:
        v[0] = ctx->unpack_skip_pixels;
        return 1;
    case GL_UNPACK_IMAGE_HEIGHT:
        v[0] = ctx->unpack_image_height;
        return 1;
    case GL_UNPACK_SKIP_IMAGES:
        v[0] = ctx->unpack_skip_images;
        return 1;
    case GL_PACK_SKIP_ROWS:
        v[0] = ctx->pack_skip_rows;
        return 1;
    case GL_PACK_SKIP_PIXELS:
        v[0] = ctx->pack_skip_pixels;
        return 1;
    case GL_PACK_IMAGE_HEIGHT:
        v[0] = ctx->pack_image_height;
        return 1;
    case GL_PACK_SKIP_IMAGES:
        v[0] = ctx->pack_skip_images;
        return 1;
    case GL_PACK_SWAP_BYTES:
    case GL_PACK_LSB_FIRST:
        v[0] = 0;
        return 1;
    case GL_ACTIVE_TEXTURE:
        v[0] = GL_TEXTURE0 + ctx->active_texture;
        return 1;
    case GL_TEXTURE_BINDING_2D:
        v[0] = ctx->units[ctx->active_texture][0];
        return 1;
    case GL_TEXTURE_BINDING_CUBE_MAP:
        v[0] = ctx->units[ctx->active_texture][1];
        return 1;
    case GL_TEXTURE_BINDING_3D:
        v[0] = ctx->units[ctx->active_texture][2];
        return 1;
    case GL_TEXTURE_BINDING_2D_ARRAY:
        v[0] = ctx->units[ctx->active_texture][3];
        return 1;
    case GL_TEXTURE_BINDING_RECTANGLE:
        v[0] = ctx->units[ctx->active_texture][4];
        return 1;
    case GL_TEXTURE_BINDING_CUBE_MAP_ARRAY:
        v[0] = ctx->units[ctx->active_texture][8];
        return 1;
    case GL_ARRAY_BUFFER_BINDING:
        v[0] = ctx->array_buffer;
        return 1;
    case GL_ELEMENT_ARRAY_BUFFER_BINDING:
        v[0] = ctx->vao->element_buffer;
        return 1;
    case GL_PIXEL_PACK_BUFFER_BINDING:
        v[0] = ctx->pixel_pack;
        return 1;
    case GL_PIXEL_UNPACK_BUFFER_BINDING:
        v[0] = ctx->pixel_unpack;
        return 1;
    case GL_UNIFORM_BUFFER_BINDING:
        v[0] = ctx->uniform_buffer;
        return 1;
    case GL_DRAW_INDIRECT_BUFFER_BINDING:
        v[0] = ctx->draw_indirect_buffer;
        return 1;
    case GL_PARAMETER_BUFFER_BINDING:
        v[0] = ctx->parameter_buffer;
        return 1;
    case GL_VERTEX_ARRAY_BINDING:
        v[0] = ctx->vao == &ctx->default_vao ? 0 : ctx->vao->name;
        return 1;
    case GL_CURRENT_PROGRAM:
        v[0] = ctx->program;
        return 1;
    case GL_DRAW_FRAMEBUFFER_BINDING:
        v[0] = ctx->draw_fbo;
        return 1;
    case GL_READ_FRAMEBUFFER_BINDING:
        v[0] = ctx->read_fbo;
        return 1;
    case GL_RENDERBUFFER_BINDING:
        v[0] = ctx->renderbuffer;
        return 1;
    case GL_DRAW_BUFFER:
    case GL_DRAW_BUFFER0: {
        GlFramebuffer *fb = ctx->draw_fbo ? gl_framebuffer(ctx, ctx->draw_fbo) : nullptr;
        v[0] = fb ? fb->draw_buffers[0] : ctx->draw_buffer;
        return 1;
    }
    case GL_READ_BUFFER: {
        GlFramebuffer *fb = ctx->read_fbo ? gl_framebuffer(ctx, ctx->read_fbo) : nullptr;
        v[0] = fb ? fb->read_buffer : ctx->read_buffer;
        return 1;
    }
    case GL_IMPLEMENTATION_COLOR_READ_FORMAT:
        v[0] = GL_RGBA;
        return 1;
    case GL_IMPLEMENTATION_COLOR_READ_TYPE:
        v[0] = GL_UNSIGNED_BYTE;
        return 1;
    case GL_NUM_COMPRESSED_TEXTURE_FORMATS:
        v[0] = 0;
        return 1;
    case GL_NUM_SHADER_BINARY_FORMATS:
    case GL_NUM_PROGRAM_BINARY_FORMATS:
        v[0] = 1;
        return 1;
    case GL_PROGRAM_BINARY_FORMATS:
        v[0] = 0x4D494D31;
        return 1;
    case GL_MAX_UNIFORM_BLOCK_SIZE:
        v[0] = 16384;
        return 1;
    case GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT:
        v[0] = 256;
        return 1;
    case GL_MAX_UNIFORM_BUFFER_BINDINGS:
    case GL_MAX_VERTEX_UNIFORM_BLOCKS:
    case GL_MAX_FRAGMENT_UNIFORM_BLOCKS:
        v[0] = MIME_GPU_MAX_UNIFORM_BLOCKS;
        return 1;
    case GL_MAX_VERTEX_ATTRIB_BINDINGS:
        v[0] = MIME_GPU_MAX_ATTRIBS;
        return 1;
    case GL_MAX_DEBUG_MESSAGE_LENGTH:
        v[0] = 1024;
        return 1;
    case GL_MAX_DEBUG_LOGGED_MESSAGES:
        v[0] = 32;
        return 1;
    case GL_MAX_DEBUG_GROUP_STACK_DEPTH:
        v[0] = 64;
        return 1;
    case GL_DEBUG_LOGGED_MESSAGES:
    case GL_DEBUG_NEXT_LOGGED_MESSAGE_LENGTH:
    case GL_DEBUG_GROUP_STACK_DEPTH:
        v[0] = debug_get_int(ctx, pname);
        return 1;
    case GL_MAX_LABEL_LENGTH:
        v[0] = 256;
        return 1;
    case GL_MAX_LIGHTS:
        v[0] = 8;
        return 1;
    case GL_MAX_TEXTURE_COORDS:
        v[0] = 8;
        return 1;
    case GL_PERSPECTIVE_CORRECTION_HINT:
    case GL_POINT_SMOOTH_HINT:
    case GL_LINE_SMOOTH_HINT:
    case GL_POLYGON_SMOOTH_HINT:
    case GL_FOG_HINT:
    case GL_GENERATE_MIPMAP_HINT:
    case GL_TEXTURE_COMPRESSION_HINT:
    case GL_FRAGMENT_SHADER_DERIVATIVE_HINT:
        v[0] = ctx->hints[hint_index(pname)];
        return 1;
    case GL_TIMESTAMP:
        v[0] = (GLdouble)gl_device_time(ctx);
        return 1;
    default: {
        GLboolean b;
        uint32_t dirty;
        BOOL *p = capability(ctx, pname, &dirty);
        if (p) {
            b = *p ? GL_TRUE : GL_FALSE;
            v[0] = b;
            return 1;
        }
        {
            int n = gl_stage_get(ctx, pname, v);
            if (n)
                return n;
        }
        int n = gl_compute_get(ctx, pname, v);
        if (!n)
            n = gl_dsa_get(ctx, pname, v);
        if (!n)
            n = gl_texbuffer_get(ctx, pname, v);
        return n ? n : gl_ff_get(ctx, pname, v, colors);
    }
    }
}

GLAPI void APIENTRY glGetDoublev(GLenum pname, GLdouble *data)
{
    GL_CONTEXT_OR_RETURN();
    GLdouble v[16];
    BOOL colors;
    int n = get_values(ctx, pname, v, &colors);
    if (!n)
        gl_error(ctx, GL_INVALID_ENUM);
    for (int i = 0; i < n; i++)
        data[i] = v[i];
}

GLAPI void APIENTRY glGetFloatv(GLenum pname, GLfloat *data)
{
    GL_CONTEXT_OR_RETURN();
    GLdouble v[16];
    BOOL colors;
    int n = get_values(ctx, pname, v, &colors);
    if (!n)
        gl_error(ctx, GL_INVALID_ENUM);
    for (int i = 0; i < n; i++)
        data[i] = (GLfloat)v[i];
}

static int get_int_values(GlContext *ctx, GLenum pname, GLint *data)
{
    GLdouble v[16];
    BOOL colors;
    int n = get_values(ctx, pname, v, &colors);
    if (!n)
        gl_error(ctx, GL_INVALID_ENUM);
    for (int i = 0; i < n; i++) {
        if (colors)
            data[i] = (GLint)(v[i] * 2147483647.0);
        else if (pname == GL_TIMESTAMP && v[i] > INT32_MAX)
          data[i] = INT32_MAX;
        else if (v[i] >= 4294967295.0)
            data[i] = -1;
        else
            data[i] = (GLint)(int64_t)v[i];
    }
    return n;
}

GLAPI void APIENTRY glGetIntegerv(GLenum pname, GLint *data)
{
    GL_CONTEXT_OR_RETURN();
    get_int_values(ctx, pname, data);
}

GLAPI void APIENTRY glGetInteger64v(GLenum pname, GLint64 *data)
{
  GL_CONTEXT_OR_RETURN();
  if (pname == GL_TIMESTAMP) {
    *data = (GLint64)gl_device_time(ctx);
    return;
  }
  GLdouble v[16];
  BOOL colors;
  int n = get_values(ctx, pname, v, &colors);
  if (!n)
    gl_error(ctx, GL_INVALID_ENUM);
  for (int i = 0; i < n; i++) {
    GLdouble x = colors ? v[i] * 0x1p63 : v[i];
    if (x >= 0x1p63)
      data[i] = INT64_MAX;
    else if (x <= -0x1p63)
      data[i] = INT64_MIN;
    else
      data[i] = (GLint64)x;
  }
}

GLAPI void APIENTRY glGetBooleanv(GLenum pname, GLboolean *data)
{
    GL_CONTEXT_OR_RETURN();
    GLdouble v[16];
    BOOL colors;
    int n = get_values(ctx, pname, v, &colors);
    if (!n)
        gl_error(ctx, GL_INVALID_ENUM);
    for (int i = 0; i < n; i++)
        data[i] = gl_enum_of_bool(v[i] != 0.0);
}

GLAPI void APIENTRY glGetIntegeri_v(GLenum target, GLuint index, GLint *data)
{
    GL_CONTEXT_OR_RETURN();
    if (target == GL_UNIFORM_BUFFER_BINDING || target == GL_UNIFORM_BUFFER_START || target == GL_UNIFORM_BUFFER_SIZE) {
        if (index >= MIME_GPU_MAX_UNIFORM_BLOCKS) {
            gl_error(ctx, GL_INVALID_VALUE);
            return;
        }
        GlBufferBinding *binding = &ctx->uniform_bindings[index];
        GlBuffer *buffer = gl_buffer(ctx, binding->name);
        if (data)
            *data = target == GL_UNIFORM_BUFFER_BINDING ? (GLint)binding->name :
                    target == GL_UNIFORM_BUFFER_START ? (GLint)binding->offset :
                    (GLint)(binding->whole && buffer ? buffer->size : binding->size);
        return;
    }
    GLint64 indexed;
    if (gl_xfb_get_indexed(ctx, target, index, &indexed)) {
        if (data)
            *data = (GLint)indexed;
        return;
    }
    if (gl_compute_get_indexed(ctx, target, index, data))
        return;
    GLint64 binding_value;
    if ((target >= GL_VERTEX_BINDING_DIVISOR && target <= GL_VERTEX_BINDING_STRIDE) || target == GL_VERTEX_BINDING_BUFFER) {
        if (!gl_vertex_binding_get(ctx, target, index, &binding_value))
            gl_error(ctx, GL_INVALID_VALUE);
        else if (data)
            *data = (GLint)binding_value;
        return;
    }
    glGetIntegerv(target, data);
}

GLAPI void APIENTRY glGetBooleani_v(GLenum target, GLuint index, GLboolean *data)
{
    glGetBooleanv(target, data);
}

GLAPI void APIENTRY glGetPointerv(GLenum pname, void **params)
{
  GL_CONTEXT_OR_RETURN();
  if (!params)
    return;

  if (pname == GL_DEBUG_CALLBACK_FUNCTION ||
      pname == GL_DEBUG_CALLBACK_USER_PARAM) {
    *params = debug_get_pointer(ctx, pname);
    return;
  }

  *params = nullptr;
  int array = pname == GL_VERTEX_ARRAY_POINTER ? 0 :
              pname == GL_COLOR_ARRAY_POINTER ? 1 :
              pname == GL_NORMAL_ARRAY_POINTER ? 2 :
              pname == GL_TEXTURE_COORD_ARRAY_POINTER ? 3 : -1;
  if (array == 3)
    array += ctx->ff.client_unit < FF_UNITS ? (int)ctx->ff.client_unit : 0;
  if (array >= 0)
    *params = (void *)ctx->vao->legacy[array].pointer;
}

#define GL_DEBUG_MSG_MAX 1024
#define GL_DEBUG_LOG_CAP 32
#define GL_DEBUG_GROUP_MAX 64
#define GL_DEBUG_OVERRIDE_MAX 64
#define GL_DEBUG_DEFAULT_MASK 0x0Bu

typedef struct GlDebugOverride {
  GLuint id;
  uint8_t source;
  uint8_t type;
  uint8_t enabled;
  uint8_t pad;
} GlDebugOverride;

typedef struct GlDebugGroup {
  GLenum source;
  GLuint id;
  GLsizei length;
  uint16_t override_count;
  uint8_t cat_mask[6][9];
  GlDebugOverride overrides[GL_DEBUG_OVERRIDE_MAX];
  char message[GL_DEBUG_MSG_MAX];
} GlDebugGroup;

typedef struct GlDebugMsg {
  GLenum source, type, severity;
  GLuint id;
  GLsizei length;
  char text[GL_DEBUG_MSG_MAX];
} GlDebugMsg;

typedef struct GlDebugState {
  GLDEBUGPROC callback;
  const void *user_param;
  BOOL in_callback;
  uint32_t log_head, log_count;
  uint32_t group_depth;
  GlDebugMsg log[GL_DEBUG_LOG_CAP];
  GlDebugGroup groups[GL_DEBUG_GROUP_MAX];
} GlDebugState;

static GlDebugState *debug_ensure(GlContext *ctx)
{
  if (ctx->debug)
    return ctx->debug;

  GlDebugState *d = gl_alloc(sizeof(GlDebugState));
  if (!d)
    return nullptr;

  d->group_depth = 1;
  memset(d->groups[0].cat_mask, GL_DEBUG_DEFAULT_MASK,
         sizeof(d->groups[0].cat_mask));
  ctx->debug = d;
  return d;
}

void gl_debug_destroy(GlContext *ctx)
{
  gl_free(ctx->debug);
  ctx->debug = nullptr;
}

static GLint debug_get_int(GlContext *ctx, GLenum pname)
{
  GlDebugState *d = ctx->debug;
  switch (pname) {
    case GL_DEBUG_LOGGED_MESSAGES:
      return d ? (GLint)d->log_count : 0;
    case GL_DEBUG_NEXT_LOGGED_MESSAGE_LENGTH:
      return d && d->log_count ? d->log[d->log_head].length + 1 : 0;
    case GL_DEBUG_GROUP_STACK_DEPTH:
      return d ? (GLint)d->group_depth : 1;
    default:
      return 0;
  }
}

static void *debug_get_pointer(GlContext *ctx, GLenum pname)
{
  GlDebugState *d = ctx->debug;
  if (!d)
    return nullptr;
  if (pname == GL_DEBUG_CALLBACK_FUNCTION)
    return (void *)(ULONG_PTR)d->callback;
  return (void *)d->user_param;
}

static int debug_source_index(GLenum source)
{
  switch (source) {
    case GL_DEBUG_SOURCE_API:
      return 0;
    case GL_DEBUG_SOURCE_WINDOW_SYSTEM:
      return 1;
    case GL_DEBUG_SOURCE_SHADER_COMPILER:
      return 2;
    case GL_DEBUG_SOURCE_THIRD_PARTY:
      return 3;
    case GL_DEBUG_SOURCE_APPLICATION:
      return 4;
    case GL_DEBUG_SOURCE_OTHER:
      return 5;
    default:
      return -1;
  }
}

static int debug_type_index(GLenum type)
{
  switch (type) {
    case GL_DEBUG_TYPE_ERROR:
      return 0;
    case GL_DEBUG_TYPE_DEPRECATED_BEHAVIOR:
      return 1;
    case GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR:
      return 2;
    case GL_DEBUG_TYPE_PORTABILITY:
      return 3;
    case GL_DEBUG_TYPE_PERFORMANCE:
      return 4;
    case GL_DEBUG_TYPE_OTHER:
      return 5;
    case GL_DEBUG_TYPE_MARKER:
      return 6;
    case GL_DEBUG_TYPE_PUSH_GROUP:
      return 7;
    case GL_DEBUG_TYPE_POP_GROUP:
      return 8;
    default:
      return -1;
  }
}

static int debug_severity_index(GLenum severity)
{
  switch (severity) {
    case GL_DEBUG_SEVERITY_HIGH:
      return 0;
    case GL_DEBUG_SEVERITY_MEDIUM:
      return 1;
    case GL_DEBUG_SEVERITY_LOW:
      return 2;
    case GL_DEBUG_SEVERITY_NOTIFICATION:
      return 3;
    default:
      return -1;
  }
}

static BOOL debug_allowed(const GlDebugGroup *g, int si, int ti,
                          GLuint id, int sevi)
{
  for (uint16_t i = 0; i < g->override_count; i++) {
    const GlDebugOverride *o = &g->overrides[i];
    if (o->source == (uint8_t)si && o->type == (uint8_t)ti && o->id == id)
      return o->enabled != 0;
  }

  return (g->cat_mask[si][ti] & (1u << sevi)) != 0;
}

static void debug_emit(GlContext *ctx, const GlDebugGroup *filter,
                       GLenum source, GLenum type, GLuint id,
                       GLenum severity, const GLchar *text, GLsizei len)
{
  GlDebugState *d = ctx->debug;
  if (!d || d->in_callback || !gl_ff_stored(ctx, GL_DEBUG_OUTPUT))
    return;

  int si = debug_source_index(source);
  int ti = debug_type_index(type);
  int sevi = debug_severity_index(severity);
  if (si < 0 || ti < 0 || sevi < 0)
    return;

  if (!debug_allowed(filter, si, ti, id, sevi))
    return;

  if (len >= GL_DEBUG_MSG_MAX)
    len = GL_DEBUG_MSG_MAX - 1;

  if (d->callback) {
    char copy[GL_DEBUG_MSG_MAX];
    if (len > 0)
      memcpy(copy, text, (size_t)len);
    copy[len] = 0;
    d->in_callback = TRUE;
    d->callback(source, type, id, severity, len, copy, d->user_param);
    d->in_callback = FALSE;
    return;
  }

  if (d->log_count >= GL_DEBUG_LOG_CAP)
    return;

  uint32_t slot = (d->log_head + d->log_count) % GL_DEBUG_LOG_CAP;
  GlDebugMsg *m = &d->log[slot];
  m->source = source;
  m->type = type;
  m->severity = severity;
  m->id = id;
  m->length = len;
  if (len > 0)
    memcpy(m->text, text, (size_t)len);
  m->text[len] = 0;
  d->log_count++;
}

static void debug_report_error(GlContext *ctx, GLenum error)
{
  GlDebugState *d = ctx->debug;
  if (!d || !d->group_depth)
    return;

  const char *msg = "GL error";
  switch (error) {
    case GL_INVALID_ENUM:
      msg = "GL_INVALID_ENUM";
      break;
    case GL_INVALID_VALUE:
      msg = "GL_INVALID_VALUE";
      break;
    case GL_INVALID_OPERATION:
      msg = "GL_INVALID_OPERATION";
      break;
    case GL_STACK_OVERFLOW:
      msg = "GL_STACK_OVERFLOW";
      break;
    case GL_STACK_UNDERFLOW:
      msg = "GL_STACK_UNDERFLOW";
      break;
    case GL_OUT_OF_MEMORY:
      msg = "GL_OUT_OF_MEMORY";
      break;
    case GL_INVALID_FRAMEBUFFER_OPERATION:
      msg = "GL_INVALID_FRAMEBUFFER_OPERATION";
      break;
    default:
      break;
  }

  const GlDebugGroup *g = &d->groups[d->group_depth - 1];
  debug_emit(ctx, g, GL_DEBUG_SOURCE_API, GL_DEBUG_TYPE_ERROR,
             (GLuint)error, GL_DEBUG_SEVERITY_HIGH, msg, (GLsizei)strlen(msg));
}

GLAPI void APIENTRY glDebugMessageCallback(GLDEBUGPROC callback,
                                           const void *user)
{
  GL_CONTEXT_OR_RETURN();
  GlDebugState *d = debug_ensure(ctx);
  if (!d)
    return;

  d->callback = callback;
  d->user_param = user;
}

GLAPI void APIENTRY glDebugMessageControl(GLenum source, GLenum type,
                                          GLenum severity, GLsizei count,
                                          const GLuint *ids, GLboolean enabled)
{
  GL_CONTEXT_OR_RETURN();
  if (count < 0) {
    gl_error(ctx, GL_INVALID_VALUE);
    return;
  }

  int si = source == GL_DONT_CARE ? -2 : debug_source_index(source);
  int ti = type == GL_DONT_CARE ? -2 : debug_type_index(type);
  int sevi = severity == GL_DONT_CARE ? -2 : debug_severity_index(severity);
  if (si == -1 || ti == -1 || sevi == -1) {
    gl_error(ctx, GL_INVALID_ENUM);
    return;
  }

  if (count > 0) {
    if (si < 0 || ti < 0 || sevi != -2) {
      gl_error(ctx, GL_INVALID_OPERATION);
      return;
    }
    if (!ids) {
      gl_error(ctx, GL_INVALID_VALUE);
      return;
    }
  }

  GlDebugState *d = debug_ensure(ctx);
  if (!d)
    return;

  GlDebugGroup *g = &d->groups[d->group_depth - 1];
  uint8_t on = enabled != GL_FALSE ? 1 : 0;

  if (count > 0) {
    for (GLsizei i = 0; i < count; i++) {
      GLuint id = ids[i];
      BOOL found = FALSE;
      for (uint16_t k = 0; k < g->override_count; k++) {
        GlDebugOverride *o = &g->overrides[k];
        if (o->source == (uint8_t)si && o->type == (uint8_t)ti &&
            o->id == id) {
          o->enabled = on;
          found = TRUE;
          break;
        }
      }
      if (!found && g->override_count < GL_DEBUG_OVERRIDE_MAX) {
        GlDebugOverride *o = &g->overrides[g->override_count++];
        o->source = (uint8_t)si;
        o->type = (uint8_t)ti;
        o->enabled = on;
        o->id = id;
      }
    }
    return;
  }

  uint8_t bits = sevi == -2 ? 0x0Fu : (uint8_t)(1u << sevi);
  int s0 = si == -2 ? 0 : si, s1 = si == -2 ? 5 : si;
  int t0 = ti == -2 ? 0 : ti, t1 = ti == -2 ? 8 : ti;
  for (int s = s0; s <= s1; s++) {
    for (int t = t0; t <= t1; t++) {
      if (on)
        g->cat_mask[s][t] |= bits;
      else
        g->cat_mask[s][t] &= (uint8_t)~bits;
    }
  }

  uint16_t dst = 0;
  for (uint16_t k = 0; k < g->override_count; k++) {
    GlDebugOverride o = g->overrides[k];
    BOOL match_s = si == -2 || o.source == (uint8_t)si;
    BOOL match_t = ti == -2 || o.type == (uint8_t)ti;
    if (match_s && match_t && sevi == -2)
      continue;
    g->overrides[dst++] = o;
  }
  g->override_count = dst;
}

GLAPI void APIENTRY glDebugMessageInsert(GLenum source, GLenum type, GLuint id,
                                         GLenum severity, GLsizei length,
                                         const GLchar *buf)
{
  GL_CONTEXT_OR_RETURN();
  if (source != GL_DEBUG_SOURCE_APPLICATION &&
      source != GL_DEBUG_SOURCE_THIRD_PARTY) {
    gl_error(ctx, GL_INVALID_ENUM);
    return;
  }

  if (debug_type_index(type) < 0 || debug_severity_index(severity) < 0) {
    gl_error(ctx, GL_INVALID_ENUM);
    return;
  }

  if (!buf) {
    gl_error(ctx, GL_INVALID_VALUE);
    return;
  }

  size_t len = length < 0 ? strlen(buf) : (size_t)length;
  if (len >= GL_DEBUG_MSG_MAX) {
    gl_error(ctx, GL_INVALID_VALUE);
    return;
  }

  GlDebugState *d = debug_ensure(ctx);
  if (!d)
    return;

  const GlDebugGroup *g = &d->groups[d->group_depth - 1];
  debug_emit(ctx, g, source, type, id, severity, buf, (GLsizei)len);
}

GLAPI GLuint APIENTRY glGetDebugMessageLog(GLuint count, GLsizei size,
                                           GLenum *sources, GLenum *types,
                                           GLuint *ids, GLenum *severities,
                                           GLsizei *lengths, GLchar *log)
{
  GL_CONTEXT_OR_RETURN(0);
  if (log && size < 0) {
    gl_error(ctx, GL_INVALID_VALUE);
    return 0;
  }

  GlDebugState *d = ctx->debug;
  if (!d || !count || !d->log_count)
    return 0;

  GLuint returned = 0;
  size_t written = 0;
  while (returned < count && d->log_count > 0) {
    const GlDebugMsg *m = &d->log[d->log_head];
    size_t need = (size_t)m->length + 1;
    if (log && written + need > (size_t)size)
      break;

    if (sources)
      sources[returned] = m->source;
    if (types)
      types[returned] = m->type;
    if (ids)
      ids[returned] = m->id;
    if (severities)
      severities[returned] = m->severity;
    if (lengths)
      lengths[returned] = (GLsizei)need;
    if (log) {
      memcpy(log + written, m->text, need);
      written += need;
    }

    d->log_head = (d->log_head + 1) % GL_DEBUG_LOG_CAP;
    d->log_count--;
    returned++;
  }

  return returned;
}

GLAPI void APIENTRY glPushDebugGroup(GLenum source, GLuint id, GLsizei length,
                                     const GLchar *message)
{
  GL_CONTEXT_OR_RETURN();
  if (source != GL_DEBUG_SOURCE_APPLICATION &&
      source != GL_DEBUG_SOURCE_THIRD_PARTY) {
    gl_error(ctx, GL_INVALID_ENUM);
    return;
  }

  if (!message) {
    gl_error(ctx, GL_INVALID_VALUE);
    return;
  }

  size_t len = length < 0 ? strlen(message) : (size_t)length;
  if (len >= GL_DEBUG_MSG_MAX) {
    gl_error(ctx, GL_INVALID_VALUE);
    return;
  }

  GlDebugState *d = debug_ensure(ctx);
  if (!d)
    return;

  if (d->group_depth >= GL_DEBUG_GROUP_MAX) {
    gl_error(ctx, GL_STACK_OVERFLOW);
    return;
  }

  const GlDebugGroup *parent = &d->groups[d->group_depth - 1];
  debug_emit(ctx, parent, source, GL_DEBUG_TYPE_PUSH_GROUP, id,
             GL_DEBUG_SEVERITY_NOTIFICATION, message, (GLsizei)len);

  GlDebugGroup *next = &d->groups[d->group_depth];
  memcpy(next->cat_mask, parent->cat_mask, sizeof(next->cat_mask));
  next->override_count = parent->override_count;
  if (parent->override_count) {
    memcpy(next->overrides, parent->overrides,
           (size_t)parent->override_count * sizeof(GlDebugOverride));
  }
  next->source = source;
  next->id = id;
  next->length = (GLsizei)len;
  if (len > 0)
    memcpy(next->message, message, len);
  next->message[len] = 0;
  d->group_depth++;
}

GLAPI void APIENTRY glPopDebugGroup(void)
{
  GL_CONTEXT_OR_RETURN();
  GlDebugState *d = ctx->debug;
  if (!d || d->group_depth <= 1) {
    gl_error(ctx, GL_STACK_UNDERFLOW);
    return;
  }

  d->group_depth--;
  const GlDebugGroup *popped = &d->groups[d->group_depth];
  debug_emit(ctx, popped, popped->source, GL_DEBUG_TYPE_POP_GROUP, popped->id,
             GL_DEBUG_SEVERITY_NOTIFICATION, popped->message, popped->length);
}

