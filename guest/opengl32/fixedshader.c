/*
 * the general fixed function program: one vertex and one fragment shader reading their whole state from a vec4 array laid
 * out in fixed.h, so it draws any state at once. fixedprogram.c makes the faster ones that take its place.
 */
#include "fixed.h"

#define COMMON_DEFINES(X)                                                                                              \
    X(U_MVP, FF_U_MVP)                                                                                                 \
    X(U_MV, FF_U_MV)                                                                                                   \
    X(U_NORMAL, FF_U_NORMAL)                                                                                           \
    X(U_TEXMAT, FF_U_TEXMAT)                                                                                           \
    X(U_FLAGS0, FF_U_FLAGS0)                                                                                           \
    X(U_FLAGS1, FF_U_FLAGS1)                                                                                           \
    X(U_ENV_COLOR, FF_U_ENV_COLOR)                                                                                     \
    X(U_FOG, FF_U_FOG)                                                                                                 \
    X(U_FOG_COLOR, FF_U_FOG_COLOR)                                                                                     \
    X(U_MISC, FF_U_MISC)                                                                                               \
    X(U_MODEL_AMBIENT, FF_U_MODEL_AMBIENT)                                                                             \
    X(U_EMISSION, FF_U_EMISSION)                                                                                       \
    X(U_AMBIENT, FF_U_AMBIENT)                                                                                         \
    X(U_DIFFUSE, FF_U_DIFFUSE)                                                                                         \
    X(U_SPECULAR, FF_U_SPECULAR)                                                                                       \
    X(U_SHININESS, FF_U_SHININESS)                                                                                     \
    X(U_LIGHT, FF_U_LIGHT)                                                                                             \
    X(U_LIGHT_SIZE, FF_U_LIGHT_SIZE)                                                                                   \
    X(U_CLIP, FF_U_CLIP)                                                                                               \
    X(U_FLAGS2, FF_U_FLAGS2)                                                                                           \
    X(U_STIPPLE, FF_U_STIPPLE)                                                                                         \
    X(CLIP_PLANES, FF_CLIP_PLANES)                                                                                     \
    X(U_COUNT, FF_U_COUNT)                                                                                             \
    X(LIGHTS, FF_LIGHTS)                                                                                               \
    X(TEX_COLOR, FF_TEX_COLOR)                                                                                         \
    X(TEX_ALPHA, FF_TEX_ALPHA)                                                                                         \
    X(TEX_INTENSITY, FF_TEX_INTENSITY)                                                                                 \
    X(ENV_MODULATE, FF_ENV_MODULATE)                                                                                   \
    X(ENV_REPLACE, FF_ENV_REPLACE)                                                                                     \
    X(ENV_DECAL, FF_ENV_DECAL)                                                                                         \
    X(ENV_BLEND, FF_ENV_BLEND)                                                                                         \
    X(ENV_ADD, FF_ENV_ADD)                                                                                             \
    X(ENV_BITMAP, FF_ENV_BITMAP)

static const char g_vertex_body[] =
    "layout(location = 0) in vec4 aPosition;\n"
    "layout(location = 1) in vec4 aColor;\n"
    "layout(location = 2) in vec3 aNormal;\n"
    "layout(location = 3) in vec4 aTexCoord;\n"
    "uniform vec4 u[U_COUNT];\n"
    "out vec4 vColor;\n"
    "flat out vec4 vFlatColor;\n"
    "out vec3 vSecondary;\n"
    "flat out vec3 vFlatSecondary;\n"
    "out vec4 vTexCoord;\n"
    "out float vFog;\n"
    "out float gl_ClipDistance[CLIP_PLANES];\n"
    "invariant gl_Position;\n"
    "void main()\n"
    "{\n"
    "    mat4 mvp = mat4(u[U_MVP], u[U_MVP + 1], u[U_MVP + 2], u[U_MVP + 3]);\n"
    "    mat4 mv = mat4(u[U_MV], u[U_MV + 1], u[U_MV + 2], u[U_MV + 3]);\n"
    "    mat4 texmat = mat4(u[U_TEXMAT], u[U_TEXMAT + 1], u[U_TEXMAT + 2], u[U_TEXMAT + 3]);\n"
    "    gl_Position = mvp * aPosition;\n"
    "    gl_PointSize = u[U_MISC].x;\n"
    "    vTexCoord = texmat * aTexCoord;\n"
    "    vec4 eye = mv * aPosition;\n"
    "    vFog = abs(eye.z);\n"
    "    for (int i = 0; i < CLIP_PLANES; i++) gl_ClipDistance[i] = dot(u[U_CLIP + i], aPosition);\n"
    "    vec4 color = aColor;\n"
    "    vec3 secondary = vec3(0.0);\n"
    "    if (u[U_FLAGS0].x != 0.0) {\n"
    "        vec4 emission = u[U_EMISSION];\n"
    "        vec4 ambient = u[U_AMBIENT];\n"
    "        vec4 diffuse = u[U_DIFFUSE];\n"
    "        vec4 specular = u[U_SPECULAR];\n"
    "        float shininess = u[U_SHININESS].x;\n"
    "        int tracked = int(u[U_MISC].y + 0.5);\n"
    "        if (tracked == 1) emission = aColor;\n"
    "        else if (tracked == 2) ambient = aColor;\n"
    "        else if (tracked == 3) diffuse = aColor;\n"
    "        else if (tracked == 4) specular = aColor;\n"
    "        else if (tracked == 5) { ambient = aColor; diffuse = aColor; }\n"
    "        mat3 nm = mat3(u[U_NORMAL].xyz, u[U_NORMAL + 1].xyz, u[U_NORMAL + 2].xyz);\n"
    "        vec3 n = nm * aNormal;\n"
    "        if (u[U_FLAGS1].w != 0.0) n = normalize(n);\n"
    "        vec3 pos = eye.xyz / eye.w;\n"
    "        vec3 viewer = u[U_MISC].z != 0.0 ? normalize(-pos) : vec3(0.0, 0.0, 1.0);\n"
    "        vec3 lit = u[U_MODEL_AMBIENT].rgb * ambient.rgb;\n"
    "        vec3 shine = vec3(0.0);\n"
    "        for (int i = 0; i < LIGHTS; i++) {\n"
    "            int b = U_LIGHT + U_LIGHT_SIZE * i;\n"
    "            if (u[b + 6].w == 0.0) continue;\n"
    "            vec4 lp = u[b + 3];\n"
    "            vec3 vp;\n"
    "            float att = 1.0;\n"
    "            if (lp.w == 0.0) {\n"
    "                vp = normalize(lp.xyz);\n"
    "            } else {\n"
    "                vec3 d = lp.xyz / lp.w - pos;\n"
    "                float dist = length(d);\n"
    "                vp = dist > 0.0 ? d / dist : vec3(0.0, 0.0, 1.0);\n"
    "                att = 1.0 / (u[b + 6].x + u[b + 6].y * dist + u[b + 6].z * dist * dist);\n"
    "            }\n"
    "            float spot = 1.0;\n"
    "            if (u[b + 5].y != 0.0) {\n"
    "                float c = dot(-vp, u[b + 4].xyz);\n"
    "                if (c < u[b + 5].x) spot = 0.0;\n"
    "                else if (u[b + 4].w != 0.0) spot = pow(max(c, 0.0), u[b + 4].w);\n"
    "            }\n"
    "            float ndl = dot(n, vp);\n"
    "            vec3 term = u[b].rgb * ambient.rgb;\n"
    "            if (ndl > 0.0) {\n"
    "                term += ndl * u[b + 1].rgb * diffuse.rgb;\n"
    "                float ndh = max(dot(n, normalize(vp + viewer)), 0.0);\n"
    "                float f = shininess == 0.0 ? 1.0 : pow(ndh, shininess);\n"
    "                shine += att * spot * f * u[b + 2].rgb * specular.rgb;\n"
    "            }\n"
    "            lit += att * spot * term;\n"
    "        }\n"
    "        if (u[U_MISC].w != 0.0) {\n"
    "            secondary = shine;\n"
    "            color = vec4(emission.rgb + lit, diffuse.a);\n"
    "        } else {\n"
    "            color = vec4(emission.rgb + lit + shine, diffuse.a);\n"
    "        }\n"
    "    }\n"
    "    color = clamp(color, 0.0, 1.0);\n"
    "    secondary = clamp(secondary, 0.0, 1.0);\n"
    "    vColor = color;\n"
    "    vFlatColor = color;\n"
    "    vSecondary = secondary;\n"
    "    vFlatSecondary = secondary;\n"
    "}\n";

static const char g_fragment_body[] =
    "in vec4 vColor;\n"
    "flat in vec4 vFlatColor;\n"
    "in vec3 vSecondary;\n"
    "flat in vec3 vFlatSecondary;\n"
    "in vec4 vTexCoord;\n"
    "in float vFog;\n"
    "uniform vec4 u[U_COUNT];\n"
    "uniform sampler2D tex0;\n"
    "out vec4 fragColor;\n"
    "void main()\n"
    "{\n"
    "    if (u[U_FLAGS2].x != 0.0) {\n"
    "        ivec2 sp = ivec2(gl_FragCoord.xy);\n"
    "        int col = sp.x & 31;\n"
    "        int row = sp.y & 31;\n"
    "        float bits = u[U_STIPPLE + (row >> 1)][((row & 1) << 1) + (col >> 4)];\n"
    "        if (((int(bits) >> (col & 15)) & 1) == 0) discard;\n"
    "    }\n"
    "    bool shadeFlat = u[U_FLAGS1].z != 0.0;\n"
    "    vec4 c = shadeFlat ? vFlatColor : vColor;\n"
    "    vec3 secondary = shadeFlat ? vFlatSecondary : vSecondary;\n"
    "    int mode = int(u[U_FLAGS1].x + 0.5);\n"
    "    if (mode != 0) {\n"
    "        int texFormat = int(u[U_FLAGS1].y + 0.5);\n"
    "        bool hasColor = (texFormat & TEX_COLOR) != 0;\n"
    "        bool hasAlpha = (texFormat & TEX_ALPHA) != 0;\n"
    "        bool intensity = (texFormat & TEX_INTENSITY) != 0;\n"
    "        vec4 t = texture(tex0, vTexCoord.xy / vTexCoord.w);\n"
    "        vec4 env = u[U_ENV_COLOR];\n"
    "        if (mode == ENV_MODULATE) {\n"
    "            if (hasColor) c.rgb *= t.rgb;\n"
    "            if (hasAlpha) c.a *= t.a;\n"
    "        } else if (mode == ENV_REPLACE) {\n"
    "            if (hasColor) c.rgb = t.rgb;\n"
    "            if (hasAlpha) c.a = t.a;\n"
    "        } else if (mode == ENV_DECAL) {\n"
    "            c.rgb = hasAlpha ? mix(c.rgb, t.rgb, t.a) : t.rgb;\n"
    "        } else if (mode == ENV_BLEND) {\n"
    "            if (hasColor) c.rgb = mix(c.rgb, env.rgb, t.rgb);\n"
    "            if (intensity) c.a = mix(c.a, env.a, t.a);\n"
    "            else if (hasAlpha) c.a *= t.a;\n"
    "        } else if (mode == ENV_BITMAP) {\n"
    "            if (t.a < 0.5) discard;\n"
    "        } else if (mode == ENV_ADD) {\n"
    "            if (hasColor) c.rgb += t.rgb;\n"
    "            if (intensity) c.a += t.a;\n"
    "            else if (hasAlpha) c.a *= t.a;\n"
    "        }\n"
    "        c = clamp(c, 0.0, 1.0);\n"
    "    }\n"
    "    c.rgb = clamp(c.rgb + secondary, 0.0, 1.0);\n"
    "    int fogMode = int(u[U_FLAGS0].w + 0.5);\n"
    "    if (fogMode != 0) {\n"
    "        float f;\n"
    "        if (fogMode == 1) f = (u[U_FOG].z - vFog) * u[U_FOG].w;\n"
    "        else if (fogMode == 2) f = exp(-u[U_FOG].x * vFog);\n"
    "        else f = exp(-(u[U_FOG].x * vFog) * (u[U_FOG].x * vFog));\n"
    "        c.rgb = mix(u[U_FOG_COLOR].rgb, c.rgb, clamp(f, 0.0, 1.0));\n"
    "    }\n"
    "    int func = int(u[U_FLAGS0].y + 0.5);\n"
    "    if (func != 7) {\n"
    "        float ref = u[U_FLAGS0].z;\n"
    "        float a = c.a;\n"
    "        if (u[U_FLAGS2].y != 0.0) a = ceil(floor(clamp(a, 0.0, 1.0) * u[U_FLAGS2].y) * u[U_FLAGS2].z - 0.5);\n"
    "        bool pass = func == 0 ? false\n"
    "                  : func == 1 ? a < ref\n"
    "                  : func == 2 ? a == ref\n"
    "                  : func == 3 ? a <= ref\n"
    "                  : func == 4 ? a > ref\n"
    "                  : func == 5 ? a != ref\n"
    "                  : a >= ref;\n"
    "        if (!pass) discard;\n"
    "    }\n"
    "    fragColor = c;\n"
    "}\n";

static char g_vertex[8192], g_fragment[8192];

static void build(void)
{
    if (g_vertex[0])
        return;
    char header[2048];
    int n = _snprintf(header, sizeof(header), "#version 330 core\n");
#define DEFINE(name, value) n += _snprintf(header + n, sizeof(header) - (SIZE_T)n, "#define " #name " %d\n", (int)(value));
    COMMON_DEFINES(DEFINE)
#undef DEFINE
    _snprintf(g_fragment, sizeof(g_fragment), "%s%s", header, g_fragment_body);
    _snprintf(g_vertex, sizeof(g_vertex), "%s%s", header, g_vertex_body);
}

/* linked on the first draw; NULL when the host refused it. */
static GlProgram *ff_program(GlContext *ctx)
{
    GlFixed *f = &ctx->ff;
    if (f->program_failed)
        return nullptr;
    GlProgram *p = f->program;
    if (!p) {
        p = gl_alloc(sizeof(GlProgram));
        if (!p) {
            f->program_failed = TRUE;
            return nullptr;
        }
        f->program = p;
        build();
        gl_program_link_sources(p, g_vertex, g_fragment);
        f->dirty = TRUE;
    }
    if (f->uniform_found)
        return p;
    if (!gl_program_ready(p)) {
        gl_log("the fixed function program failed to link:\n%s", p->log ? p->log : "");
        f->program_failed = TRUE;
        return nullptr;
    }
    for (uint32_t i = 0; i < p->uniform_count; i++) {
        const GlUniform *u = &p->uniforms[i];
        if (u->base_len == 1 && u->name[0] == 'u') {
            f->uniform_offset = u->offset;
            f->uniform_stride = u->array_stride ? u->array_stride : 16;
            f->uniform_found = TRUE;
        }
    }
    if (!f->uniform_found || f->uniform_offset + (FF_U_COUNT - 1) * f->uniform_stride + 16 > p->ublock_size) {
        gl_log("the fixed function program has no uniform array");
        f->uniform_found = FALSE;
        f->program_failed = TRUE;
        return nullptr;
    }
    return p;
}

/* the program for a draw without one, and where it reads its vertices; NULL when nothing is drawn. */
GlProgram *gl_ff_begin_draw(GlContext *ctx, GlVertexInput *in, BOOL immediate, GLenum mode)
{
    GlFixed *f = &ctx->ff;
    const GlVertexAttrib *attribs = ctx->vao->legacy;
    /* the other render modes draw nothing, and arrays need a vertex array. */
    if (f->render_mode != GL_RENDER || (!immediate && !attribs[0].enabled))
        return nullptr;
    GlProgram *p = ff_program(ctx);
    if (!p)
        return nullptr;
    if (!immediate) {
        memcpy(f->constants[1], f->current, sizeof(f->current));
        in->attribs = attribs;
        in->constants = f->constants;
        in->arrays = 0;
        for (uint32_t l = 1; l < 4; l++)
            in->arrays |= attribs[l].enabled ? 1u << l : 0;
    }
    in->fixed = TRUE;
    f->polygon_draw = mode >= GL_TRIANGLES;
    return p;
}

static void prepare_general(GlContext *ctx, GlProgram *p)
{
    GlFixed *f = &ctx->ff;
    if (f->dirty) {
        gl_ff_pack(ctx, f->uniforms);
        f->dirty = FALSE;
    }
    /* state that depends on the bound texture and point size is checked every draw. */
    uint32_t env, format;
    gl_ff_texture_state(ctx, &env, &format);
    f->uniforms[FF_U_FLAGS1][0] = (GLfloat)env;
    f->uniforms[FF_U_FLAGS1][1] = (GLfloat)format;
    f->uniforms[FF_U_MISC][0] = gl_point_size(ctx);
    GLfloat test[4];
    gl_ff_alpha_test(ctx, test);
    f->uniforms[FF_U_FLAGS0][2] = test[0];
    memcpy(&f->uniforms[FF_U_FLAGS2][1], &test[1], 8);
    f->uniforms[FF_U_FLAGS2][0] =
        f->polygon_draw && !f->window_draw && ctx->polygon_mode == GL_FILL && gl_ff_stored(ctx, GL_POLYGON_STIPPLE);
    GLfloat(*u)[4] = f->uniforms;
    GLfloat window[FF_U_COUNT][4];
    if (f->window_draw) {
        static const GLfloat identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        memcpy(window, f->uniforms, sizeof(window));
        memcpy(&window[FF_U_MVP], f->window_mvp, sizeof(f->window_mvp));
        memcpy(&window[FF_U_MV], identity, sizeof(identity));
        for (int i = 0; i < FF_CLIP_PLANES; i++)
            memset(window[FF_U_CLIP + i], 0, 16);
        window[FF_U_FLAGS2][0] = 0;
        if (f->raster_op != FF_RASTER_LINES) {
            memcpy(&window[FF_U_TEXMAT], identity, sizeof(identity));
            window[FF_U_FLAGS0][0] = 0;
            window[FF_U_FLAGS0][3] = 0;
            window[FF_U_FLAGS1][0] = f->raster_op == FF_RASTER_BITMAP ? FF_ENV_BITMAP : FF_ENV_REPLACE;
            window[FF_U_FLAGS1][1] = FF_TEX_COLOR | FF_TEX_ALPHA;
            window[FF_U_FLAGS1][2] = 0;
            window[FF_U_FLAGS1][3] = 0;
        }
        u = window;
    }
    for (uint32_t i = 0; i < FF_U_COUNT; i++) {
        uint8_t *dst = p->ublock + f->uniform_offset + i * f->uniform_stride;
        if (memcmp(dst, u[i], 16)) {
            memcpy(dst, u[i], 16);
            p->ublock_dirty = TRUE;
        }
    }
}

/*
 * the program a draw takes, with its uniforms up to date: the one made for the state, or the general one while there is
 * none and for draws in window coordinates.
 */
GlProgram *gl_ff_prepare(GlContext *ctx, GlVertexInput *in, GLenum mode)
{
    GlFixed *f = &ctx->ff;
    GlProgram *p = nullptr;
    if (f->variants_enabled && !f->window_draw && f->render_mode == GL_RENDER && !ctx->st.pipeline &&
        !(ctx->st.xfb && ctx->st.xfb->active) && mode <= GL_POLYGON)
        p = gl_ff_program(ctx, in, mode);
    if (p) {
        in->mask = p->attrib_mask;
        return p;
    }

    p = ctx->ff.program;
    prepare_general(ctx, p);
    in->mask = 0xF;
    return p;
}
