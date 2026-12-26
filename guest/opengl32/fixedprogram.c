/* Fixed-function specialization. Programs are private to a context and
 * the device lock serializes lookup, submission and destruction. */
#include "fixed.h"
#include <stdarg.h>

enum { FF_VARIANT_SLOTS = 512, FF_VARIANT_LIMIT = 384 };

BOOL gl_ff_variants_enabled(void)
{
    return !gl_host_has(MIME_GPU_FEATURE_DISABLE_FFP_VARIANTS);
}

typedef union FfKey {
    struct {
        uint64_t colors : 1, normals : 1, coords : 1;
        uint64_t lighting : 1, tracked : 3, normalize : 1, viewer : 1;
        uint64_t separate : 1, shine : 1, flat : 1, points : 1;
        uint64_t matrix : 1, env : 3, format : 3;
        uint64_t fog : 2, alpha : 3, steps : 1, stipple : 1, planes : 8;
        uint64_t lights : 4, point : 8, spot : 8, fade : 8;
    };
    uint64_t all;
} FfKey;

static_assert(sizeof(FfKey) == 8 && FF_LIGHTS == 8 && FF_CLIP_PLANES == 8);

/* Where the values of a light are, 0 for those that it does without. */
typedef struct FfLightSlots {
    uint8_t position, half, ambient, diffuse, specular, cone, fade;
} FfLightSlots;

/* The matrix of a vertex comes first, other values are at 0 when unused. */
typedef struct FfLayout {
    uint8_t normal, eye, matrix, distance, planes, point;
    uint8_t color, normals, coords;
    uint8_t scene, scene_color, shininess;
    uint8_t env, fog, fog_color, alpha, stipple;
    uint8_t count;
    FfLightSlots light[FF_LIGHTS];
} FfLayout;

struct GlFfVariant {
    FfKey key;
    FfLayout at;
    GlProgram *program;
    BOOL ready, failed;
    uint32_t version[FF_PARTS];
    GLfloat color[4];
};

enum { TRACK_EMISSION = 1, TRACK_AMBIENT, TRACK_DIFFUSE, TRACK_SPECULAR, TRACK_BOTH };

static BOOL follows_ambient(FfKey k)
{
    return k.tracked == TRACK_AMBIENT || k.tracked == TRACK_BOTH;
}

static BOOL follows_diffuse(FfKey k)
{
    return k.tracked == TRACK_DIFFUSE || k.tracked == TRACK_BOTH;
}

/* A light that is as bright everywhere adds its ambient part to the scene. */
static BOOL scaled(FfKey k, uint32_t i)
{
    return (k.spot | k.fade) >> i & 1;
}

static FfLayout layout(FfKey k)
{
    FfLayout at = {};
    uint32_t n = 4;
#define TAKE(member, slots, wanted)                                                                                    \
    do {                                                                                                               \
        if (wanted) {                                                                                                  \
            at.member = (uint8_t)n;                                                                                    \
            n += (slots);                                                                                              \
        }                                                                                                              \
    } while (0)

    TAKE(normal, 3, k.lighting);
    TAKE(color, 1, !k.lighting && !k.colors);
    TAKE(scene, 1, k.lighting);
    TAKE(scene_color, 1, k.tracked == TRACK_EMISSION || follows_ambient(k));
    for (uint32_t i = 0; i < k.lights; i++) {
        BOOL point = k.point >> i & 1;
        TAKE(light[i].position, 1, TRUE);
        TAKE(light[i].diffuse, 1, TRUE);
        TAKE(light[i].half, 1, k.shine && !point && !k.viewer);
        TAKE(light[i].specular, 1, k.shine);
        TAKE(light[i].ambient, 1, scaled(k, i));
        TAKE(light[i].cone, 1, k.spot >> i & 1);
        TAKE(light[i].fade, 1, scaled(k, i));
    }
    TAKE(shininess, 1, k.shine);
    TAKE(normals, 1, k.lighting && !k.normals);
    TAKE(eye, 4, k.point || k.viewer);
    TAKE(coords, 1, k.env && !k.coords);
    TAKE(matrix, 4, k.matrix);
    TAKE(env, 1, k.env == FF_ENV_BLEND);
    TAKE(distance, 1, k.fog);
    TAKE(fog, 1, k.fog);
    TAKE(fog_color, 1, k.fog);
    TAKE(alpha, 1, k.alpha != 7);
    TAKE(point, 1, k.points);
    TAKE(planes, __builtin_popcount((uint32_t)k.planes), k.planes);
    TAKE(stipple, 16, k.stipple);
#undef TAKE
    at.count = (uint8_t)n;
    return at;
}

/* ------------------------------------------------------------ source */

typedef struct Text {
    char *at, *end;
} Text;

static void put(Text *t, const char *format, ...)
{
    if (t->at >= t->end)
        return;
    va_list args;
    va_start(args, format);
    int n = _vsnprintf(t->at, (SIZE_T)(t->end - t->at), format, args);
    va_end(args);
    if (n < 0 || (SIZE_T)n >= (SIZE_T)(t->end - t->at)) {
        t->at = t->end;
        return;
    }
    t->at += n;
    *t->at = 0;
}

static BOOL draws_colors(FfKey k)
{
    return k.lighting || k.colors;
}

static void put_varyings(Text *t, FfKey k, const char *direction)
{
    const char *flat = k.flat ? "flat " : "";
    if (draws_colors(k))
        put(t, "%s%s vec4 vColor;\n", flat, direction);
    if (k.separate)
        put(t, "%s%s vec3 vShine;\n", flat, direction);
    if (k.env)
        put(t, "%s vec4 vCoord;\n", direction);
    if (k.fog)
        put(t, "%s float vDistance;\n", direction);
}

static void put_light(Text *t, FfKey k, const FfLayout *at, uint32_t i)
{
    const FfLightSlots *l = &at->light[i];
    BOOL fade = k.fade >> i & 1, spot = k.spot >> i & 1;
    const char *scale = scaled(k, i) ? "scale * " : "";
    put(t, "  {\n");
    if (scaled(k, i))
        put(t, "    float scale = 1.0;\n");

    if (k.point >> i & 1) {
        put(t,
            "    vec3 d = u[%u].xyz - pos;\n"
            "    float far = length(d);\n"
            "    vec3 to = far > 0.0 ? d / far : vec3(0.0, 0.0, 1.0);\n",
            l->position);
        if (fade)
            put(t, "    scale = 1.0 / dot(u[%u].xyz, vec3(1.0, far, far * far));\n", l->fade);
    } else {
        put(t, "    vec3 to = u[%u].xyz;\n", l->position);
    }

    if (spot)
        put(t,
            "    float c = dot(-to, u[%u].xyz);\n"
            "    if (c < u[%u].w) scale = 0.0;\n"
            "    else if (u[%u].w != 0.0) scale *= pow(max(c, 0.0), u[%u].w);\n",
            l->cone, l->fade, l->cone, l->cone);

    put(t,
        "    float facing = dot(n, to);\n"
        "    lit += %smax(facing, 0.0) * u[%u].rgb%s;\n",
        scale, l->diffuse, follows_diffuse(k) ? " * aColor.rgb" : "");
    if (l->ambient)
        put(t, "    lit += scale * u[%u].rgb%s;\n", l->ambient, follows_ambient(k) ? " * aColor.rgb" : "");

    if (k.shine) {
        if (l->half)
            put(t, "    vec3 h = u[%u].xyz;\n", l->half);
        else
            put(t, "    vec3 h = normalize(to + %s);\n", k.viewer ? "viewer" : "vec3(0.0, 0.0, 1.0)");
        put(t,
            "    float near = max(dot(n, h), 0.0);\n"
            "    float power = u[%u].x;\n"
            "    if (facing > 0.0)\n"
            "      shine += %s(power == 0.0 ? 1.0 : pow(near, power)) * "
            "u[%u].rgb%s;\n",
            at->shininess, scale, l->specular, k.tracked == TRACK_SPECULAR ? " * aColor.rgb" : "");
    }
    put(t, "  }\n");
}

static void put_lighting(Text *t, FfKey k, const FfLayout *at)
{
    put(t, "  vec3 n = mat3(u[%u].xyz, u[%u].xyz, u[%u].xyz) * ", at->normal, at->normal + 1, at->normal + 2);
    if (k.normals)
        put(t, "aNormal;\n");
    else
        put(t, "u[%u].xyz;\n", at->normals);
    if (k.normalize)
        put(t, "  n = normalize(n);\n");
    if (at->eye)
        put(t,
            "  vec4 eye = mat4(u[%u], u[%u], u[%u], u[%u]) * aPosition;\n"
            "  vec3 pos = eye.xyz / eye.w;\n",
            at->eye, at->eye + 1, at->eye + 2, at->eye + 3);
    if (k.viewer)
        put(t, "  vec3 viewer = normalize(-pos);\n");

    put(t, "  vec3 lit = u[%u].rgb", at->scene);
    if (at->scene_color)
        put(t, " + u[%u].rgb * aColor.rgb", at->scene_color);
    put(t, ";\n");
    if (k.shine)
        put(t, "  vec3 shine = vec3(0.0);\n");
    for (uint32_t i = 0; i < k.lights; i++)
        put_light(t, k, at, i);

    put(t, "  vColor = clamp(vec4(lit%s, ", k.shine && !k.separate ? " + shine" : "");
    if (follows_diffuse(k))
        put(t, "aColor.a");
    else
        put(t, "u[%u].a", at->scene);
    put(t, "), 0.0, 1.0);\n");
    if (k.separate)
        put(t, "  vShine = clamp(shine, 0.0, 1.0);\n");
}

static void put_vertex(Text *t, FfKey k, const FfLayout *at)
{
    put(t, "#version 330 core\n"
           "layout(location = 0) in vec4 aPosition;\n");
    if (k.colors)
        put(t, "layout(location = 1) in vec4 aColor;\n");
    if (k.normals)
        put(t, "layout(location = 2) in vec3 aNormal;\n");
    if (k.coords)
        put(t, "layout(location = 3) in vec4 aCoord;\n");
    put(t, "uniform vec4 u[%u];\n", at->count);
    put_varyings(t, k, "out");
    if (k.planes)
        put(t, "out float gl_ClipDistance[%u];\n", (uint32_t)FF_CLIP_PLANES);

    /* Passes over a surface in other states have to meet it exactly. */
    put(t, "invariant gl_Position;\n"
           "void main()\n"
           "{\n"
           "  gl_Position = mat4(u[0], u[1], u[2], u[3]) * aPosition;\n");
    /* The local host masks gl_ClipDistance by original index. Only the
     * uniforms are dense, so enabling plane seven alone still writes [7]. */
    if (k.planes) {
        uint32_t slot = at->planes;
        for (uint32_t i = 0; i < FF_CLIP_PLANES; i++) {
            if (k.planes >> i & 1)
                put(t, "  gl_ClipDistance[%u] = dot(u[%u], aPosition);\n", i, slot++);
            else
                put(t, "  gl_ClipDistance[%u] = 0.0;\n", i);
        }
    }
    if (k.points)
        put(t, "  gl_PointSize = u[%u].x;\n", at->point);
    if (k.fog)
        put(t, "  vDistance = abs(dot(u[%u], aPosition));\n", at->distance);

    if (k.env) {
        put(t, "  vCoord = ");
        if (k.matrix)
            put(t, "mat4(u[%u], u[%u], u[%u], u[%u]) * ", at->matrix, at->matrix + 1, at->matrix + 2, at->matrix + 3);
        if (k.coords)
            put(t, "aCoord;\n");
        else
            put(t, "u[%u];\n", at->coords);
    }

    if (k.lighting)
        put_lighting(t, k, at);
    else if (k.colors)
        put(t, "  vColor = clamp(aColor, 0.0, 1.0);\n");
    put(t, "}\n");
}

static void put_texture(Text *t, FfKey k, const FfLayout *at)
{
    BOOL color = (k.format & FF_TEX_COLOR) != 0;
    BOOL alpha = (k.format & FF_TEX_ALPHA) != 0;
    BOOL intensity = (k.format & FF_TEX_INTENSITY) != 0;
    put(t, "  vec4 t = texture(tex0, vCoord.xy / vCoord.w);\n");
    switch (k.env) {
    case FF_ENV_MODULATE:
        put(t, "%s%s", color ? "  c.rgb *= t.rgb;\n" : "", alpha ? "  c.a *= t.a;\n" : "");
        break;
    case FF_ENV_REPLACE:
        put(t, "%s%s", color ? "  c.rgb = t.rgb;\n" : "", alpha ? "  c.a = t.a;\n" : "");
        break;
    case FF_ENV_DECAL:
        put(t, alpha ? "  c.rgb = mix(c.rgb, t.rgb, t.a);\n" : "  c.rgb = t.rgb;\n");
        break;
    case FF_ENV_BLEND:
        if (color)
            put(t, "  c.rgb = mix(c.rgb, u[%u].rgb, t.rgb);\n", at->env);
        if (intensity)
            put(t, "  c.a = mix(c.a, u[%u].a, t.a);\n", at->env);
        else if (alpha)
            put(t, "  c.a *= t.a;\n");
        break;
    case FF_ENV_ADD:
        if (color)
            put(t, "  c.rgb += t.rgb;\n");
        if (intensity)
            put(t, "  c.a += t.a;\n");
        else if (alpha)
            put(t, "  c.a *= t.a;\n");
        break;
    }
    put(t, "  c = clamp(c, 0.0, 1.0);\n");
}

static void put_fragment(Text *t, FfKey k, const FfLayout *at)
{
    put(t, "#version 330 core\n");
    if (at->color || at->env || at->fog || at->alpha || at->stipple)
        put(t, "uniform vec4 u[%u];\n", at->count);
    put_varyings(t, k, "in");
    if (k.env)
        put(t, "uniform sampler2D tex0;\n");
    put(t, "out vec4 fragColor;\n"
           "void main()\n"
           "{\n");
    if (k.stipple)
        put(t,
            "  ivec2 sp = ivec2(gl_FragCoord.xy) & 31;\n"
            "  float bits = u[%u + (sp.y >> 1)]"
            "[((sp.y & 1) << 1) + (sp.x >> 4)];\n"
            "  if (((int(bits) >> (sp.x & 15)) & 1) == 0) discard;\n",
            at->stipple);

    if (draws_colors(k))
        put(t, "  vec4 c = vColor;\n");
    else
        put(t, "  vec4 c = u[%u];\n", at->color);
    if (k.env)
        put_texture(t, k, at);
    if (k.separate)
        put(t, "  c.rgb = clamp(c.rgb + vShine, 0.0, 1.0);\n");

    if (k.fog) {
        static const char *const amount[] = {"(u[%u].z - vDistance) * u[%u].w", "exp(-u[%u].x * vDistance)",
                                             "exp(-(u[%u].x * vDistance) * (u[%u].x * vDistance))"};
        put(t, "  float f = ");
        put(t, amount[k.fog - 1], at->fog, at->fog);
        put(t, ";\n  c.rgb = mix(u[%u].rgb, c.rgb, clamp(f, 0.0, 1.0));\n", at->fog_color);
    }

    if (k.alpha == 0) {
        put(t, "  discard;\n");
    } else if (k.alpha != 7) {
        static const char *const test[] = {"<", "==", "<=", ">", "!=", ">="};
        put(t, "  float a = c.a;\n");
        if (k.steps)
            put(t,
                "  a = floor(clamp(a, 0.0, 1.0) * u[%u].y);\n"
                "  a = ceil(a * u[%u].z - 0.5);\n",
                at->alpha, at->alpha);
        put(t, "  if (!(a %s u[%u].x)) discard;\n", test[k.alpha - 1], at->alpha);
    }
    put(t, "  fragColor = c;\n"
           "}\n");
}

static GlProgram *build(FfKey k, const FfLayout *at)
{
    enum { room = 12288 };
    char *text = gl_alloc(2 * room);
    GlProgram *p = gl_alloc(sizeof(GlProgram));
    if (text && p) {
        Text vertex = {text, text + room};
        Text fragment = {text + room, text + 2 * room};
        put_vertex(&vertex, k, at);
        put_fragment(&fragment, k, at);
        if (vertex.at < vertex.end && fragment.at < fragment.end && gl_program_link_variant(p, text, text + room)) {
            gl_free(text);
            return p;
        }
    }
    if (p)
        gl_program_free_internal(p);
    gl_free(text);
    return nullptr;
}

/* ------------------------------------------------------------ values */

static void set3(GLfloat *d, const GLfloat *s, GLfloat w)
{
    d[0] = s[0];
    d[1] = s[1];
    d[2] = s[2];
    d[3] = w;
}

static void normalize3(GLfloat *v)
{
    double length = gl_ff_root((double)v[0] * v[0] + (double)v[1] * v[1] + (double)v[2] * v[2]);
    if (length > 0)
        for (int i = 0; i < 3; i++)
            v[i] = (GLfloat)(v[i] / length);
}

static void put_matrices(const GlFixed *f, const GlFfVariant *v, GLfloat (*u)[4])
{
    const FfLayout *at = &v->at;
    const GLfloat *mv = f->modelview[f->modelview_depth];
    GLfloat mvp[16];
    gl_ff_multiply(mvp, f->projection[f->projection_depth], mv);
    memcpy(u, mvp, sizeof(mvp));
    if (at->normal) {
        GLfloat n[9];
        gl_ff_normal_matrix(mv, n);
        for (int c = 0; c < 3; c++)
            set3(u[at->normal + c], &n[c * 3], 0);
    }
    if (at->eye)
        memcpy(&u[at->eye], mv, 16 * sizeof(GLfloat));
    if (at->distance)
        for (int c = 0; c < 4; c++)
            u[at->distance][c] = mv[c * 4 + 2];
}

static void put_lights(const GlFixed *f, const GlFfVariant *v, GLfloat (*u)[4])
{
    const FfLightSlots *at = v->at.light;
    for (int i = 0; i < FF_LIGHTS; i++) {
        const GlLight *l = &f->lights[i];
        if (!l->enabled)
            continue;

        GLfloat *to = u[at->position];
        set3(to, l->position, 0);
        if (l->position[3] != 0) {
            for (int k = 0; k < 3; k++)
                to[k] /= l->position[3];
        } else {
            normalize3(to);
        }
        if (at->half) {
            GLfloat h[3] = {to[0], to[1], to[2] + 1};
            normalize3(h);
            set3(u[at->half], h, 0);
        }
        if (at->cone) {
            GLfloat d[3] = {l->spot_direction[0], l->spot_direction[1], l->spot_direction[2]};
            normalize3(d);
            set3(u[at->cone], d, l->spot_exponent);
        }
        if (at->fade)
            set3(u[at->fade], l->attenuation, at->cone ? (GLfloat)gl_ff_cosine(l->spot_cutoff) : 0);
        at++;
    }
}

/* A parameter that follows the colors of the vertices is multiplied in the
 * program, all others are by here. */
static void put_colors(const GlFixed *f, const GlFfVariant *v, const GLfloat *color, GLfloat (*u)[4])
{
    static const GLfloat ones[4] = {1, 1, 1, 1};
    const FfLayout *at = &v->at;
    const GlMaterial *m = &f->material[0];
    const GLfloat *emission = m->emission, *ambient = m->ambient;
    const GLfloat *diffuse = m->diffuse, *specular = m->specular;
    FfKey k = v->key;
    uint32_t tracked = k.colors ? k.tracked : gl_ff_tracked(f);
    if (k.colors)
        color = ones;
    if (tracked == TRACK_EMISSION)
        emission = color;
    if (tracked == TRACK_AMBIENT || tracked == TRACK_BOTH)
        ambient = color;
    if (tracked == TRACK_DIFFUSE || tracked == TRACK_BOTH)
        diffuse = color;
    if (tracked == TRACK_SPECULAR)
        specular = color;

    GLfloat fixed[3] = {}, followed[3] = {};
    GLfloat *glow = k.tracked == TRACK_EMISSION ? followed : fixed;
    GLfloat *fill = follows_ambient(k) ? followed : fixed;
    for (int c = 0; c < 3; c++) {
        glow[c] += emission[c];
        fill[c] += f->model_ambient[c] * ambient[c];
    }

    const FfLightSlots *slot = at->light;
    for (int i = 0; i < FF_LIGHTS; i++) {
        const GlLight *l = &f->lights[i];
        if (!l->enabled)
            continue;
        for (int c = 0; c < 3; c++) {
            if (slot->ambient)
                u[slot->ambient][c] = l->ambient[c] * ambient[c];
            else
                fill[c] += l->ambient[c] * ambient[c];
            u[slot->diffuse][c] = l->diffuse[c] * diffuse[c];
            if (slot->specular)
                u[slot->specular][c] = l->specular[c] * specular[c];
        }
        slot++;
    }

    set3(u[at->scene], fixed, diffuse[3]);
    if (at->scene_color)
        set3(u[at->scene_color], followed, 0);
    if (at->shininess)
        u[at->shininess][0] = m->shininess;
}

static void put_state(GlContext *ctx, const GlFfVariant *v, GLfloat (*u)[4])
{
    const GlFixed *f = &ctx->ff;
    const FfLayout *at = &v->at;
    if (at->matrix)
        memcpy(&u[at->matrix], f->texture[0][f->texture_depth[0]], 16 * sizeof(GLfloat));
    if (at->env)
        memcpy(u[at->env], f->tex_env_color[0], 16);
    if (at->fog) {
        GLfloat range = f->fog_end - f->fog_start;
        GLfloat *fog = u[at->fog];
        fog[0] = f->fog_density;
        fog[1] = f->fog_start;
        fog[2] = f->fog_end;
        fog[3] = range != 0 ? 1 / range : 0;
        memcpy(u[at->fog_color], f->fog_color, 16);
    }
    if (at->stipple)
        gl_stipple_pack(ctx, &u[at->stipple]);
}

static BOOL give(GLfloat *to, const GLfloat *from)
{
    if (!memcmp(to, from, 16))
        return FALSE;
    memcpy(to, from, 16);
    return TRUE;
}

static void update(GlContext *ctx, GlFfVariant *v, const GLfloat (*constants)[4])
{
    const GlFixed *f = &ctx->ff;
    const FfLayout *at = &v->at;
    GLfloat(*u)[4] = (GLfloat(*)[4])v->program->ublock;
    uint32_t changed = 0;
    for (int i = 0; i < FF_PARTS; i++) {
        if (v->version[i] == f->version[i])
            continue;
        v->version[i] = f->version[i];
        changed |= 1u << i;
    }

    if (changed & (1u << FF_PART_MATRIX))
        put_matrices(f, v, u);
    if (at->planes && changed & (1u << FF_PART_MATRIX | 1u << FF_PART_STATE))
        for (uint32_t m = f->clip_mask, i = 0; m; m &= m - 1)
            gl_clip_plane(f, (uint32_t)__builtin_ctz(m), u[at->planes + i++]);
    if (changed & (1u << FF_PART_STATE))
        put_state(ctx, v, u);
    if (v->key.lighting) {
        if (changed & (1u << FF_PART_LIGHT))
            put_lights(f, v, u);
        BOOL recolor = changed & (1u << FF_PART_LIGHT | 1u << FF_PART_MATERIAL);
        if (!v->key.colors && f->color_material && give(v->color, constants[1])) {
            changed |= 1u << FF_PART_MATERIAL;
            recolor = TRUE;
        }
        if (recolor)
            put_colors(f, v, constants[1], u);
    }

    BOOL given = changed != 0;
    if (at->color) {
        GLfloat color[4];
        for (int i = 0; i < 4; i++) {
            GLfloat c = constants[1][i];
            color[i] = c < 0 ? 0 : c > 1 ? 1 : c;
        }
        given |= give(u[at->color], color);
    }
    if (at->normals)
        given |= give(u[at->normals], constants[2]);
    if (at->coords)
        given |= give(u[at->coords], constants[3]);
    if (at->alpha) {
        GLfloat test[4];
        gl_ff_alpha_test(ctx, test);
        given |= give(u[at->alpha], test);
    }
    if (at->point) {
        GLfloat size[4] = {gl_point_size(ctx)};
        given |= give(u[at->point], size);
    }
    if (given)
        v->program->ublock_dirty = TRUE;
}

/* ------------------------------------------------------------ choice */

static BOOL lit_color(const GLfloat *c)
{
    return c[0] != 0 || c[1] != 0 || c[2] != 0;
}

static FfKey state_key(GlContext *ctx)
{
    static const GLfloat identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    GlFixed *f = &ctx->ff;
    FfKey k = {};
    k.lighting = f->lighting != 0;
    k.flat = f->shade_model == GL_FLAT;
    k.fog = !f->fog ? 0 : f->fog_mode == GL_LINEAR ? 1 : f->fog_mode == GL_EXP ? 2 : 3;
    k.alpha = f->alpha_test ? f->alpha_func - GL_NEVER : 7;
    k.stipple = gl_ff_stored(ctx, GL_POLYGON_STIPPLE) != 0;
    k.matrix = memcmp(f->texture[0][f->texture_depth[0]], identity, sizeof(identity)) != 0;
    k.planes = f->clip_mask;
    return k;
}

static FfKey light_key(const GlFixed *f)
{
    FfKey k = {};
    if (!f->lighting)
        return k;

    BOOL shine = FALSE;
    uint32_t n = 0;
    for (int i = 0; i < FF_LIGHTS; i++) {
        const GlLight *l = &f->lights[i];
        if (!l->enabled)
            continue;
        BOOL point = l->position[3] != 0;
        k.point |= (uint64_t)point << n;
        k.spot |= (uint64_t)(l->spot_cutoff != 180) << n;
        k.fade |= (uint64_t)(point && (l->attenuation[0] != 1 || l->attenuation[1] != 0 || l->attenuation[2] != 0))
                  << n;
        shine |= lit_color(l->specular);
        n++;
    }
    k.lights = n;
    k.normalize = f->normalize || f->rescale_normal;
    k.tracked = gl_ff_tracked(f);
    k.shine = shine && (k.tracked == TRACK_SPECULAR || lit_color(f->material[0].specular));
    k.viewer = k.shine && f->local_viewer;
    k.separate = k.shine && f->color_control == GL_SEPARATE_SPECULAR_COLOR;
    return k;
}

/* The key of a draw whose vertices have the arrays at these locations. */
static FfKey draw_key(GlContext *ctx, uint32_t arrays, GLenum mode)
{
    GlFixed *f = &ctx->ff;
    uint32_t state = f->version[FF_PART_STATE];
    uint32_t light = state + f->version[FF_PART_LIGHT] + f->version[FF_PART_MATERIAL];
    if (f->key_state != state) {
        f->state_key = state_key(ctx).all;
        f->key_state = state;
    }
    if (f->key_light != light) {
        f->light_key = light_key(f).all;
        f->key_light = light;
    }

    FfKey k = {.all = f->state_key | f->light_key};
    k.colors = arrays >> 1 & 1;
    if (k.lighting) {
        k.normals = arrays >> 2 & 1;
        if (!k.colors)
            k.tracked = 0;
        if (!k.tracked)
            k.colors = 0;
    } else if (!k.colors) {
        k.flat = 0;
    }

    uint32_t env, format;
    if (gl_ff_texture_state(ctx, &env, &format)) {
        k.env = env;
        k.format = format;
        k.coords = arrays >> 3 & 1;
    } else {
        k.matrix = 0;
    }
    k.points = mode == GL_POINTS;
    if (k.alpha && k.alpha != 7) {
        GLfloat test[4];
        k.steps = gl_ff_alpha_test(ctx, test);
    }
    if (mode < GL_TRIANGLES || ctx->polygon_mode != GL_FILL)
        k.stipple = 0;
    return k;
}

static GlFfVariant *find(GlFixed *f, FfKey k)
{
    if (!f->variants) {
        f->variants = gl_alloc(FF_VARIANT_SLOTS * sizeof(*f->variants));
        if (!f->variants)
            return nullptr;
    }

    uint64_t h = (k.all ^ k.all >> 29) * 0x9E3779B97F4A7C15ull;
    uint32_t i = (uint32_t)(h >> 55);
    while (f->variants[i]) {
        if (f->variants[i]->key.all == k.all)
            return f->variants[i];
        i = (i + 1) % FF_VARIANT_SLOTS;
    }
    if (f->variant_count >= FF_VARIANT_LIMIT)
        return nullptr;

    GlFfVariant *v = gl_alloc(sizeof(*v));
    if (!v)
        return nullptr;
    v->key = k;
    v->at = layout(k);
    v->program = build(k, &v->at);
    if (!v->program) {
        gl_free(v);
        return nullptr;
    }
    f->variants[i] = v;
    f->variant_count++;
    return v;
}

/* Whether the host has built the program, without waiting for it. */
static BOOL usable(const GlFixed *f, GlFfVariant *v)
{
    if (v->failed)
        return FALSE;
    GlProgram *p = v->program;
    if (!gl_program_try_finish(p))
        return FALSE;

    uint32_t bytes = v->at.count * 16u;
    BOOL found = FALSE;
    gl_heap_free(&p->info, gl_batch_fence());
    if (p->link_status && p->ublock && p->ublock_size <= 4096 && (p->attrib_mask & 1) && !(p->attrib_mask & ~0xfu))
        for (uint32_t i = 0; i < p->uniform_count; i++) {
            const GlUniform *u = &p->uniforms[i];
            found |=
                u->base_len == 1 && u->name[0] == 'u' && !u->offset && u->array_stride == 16 && p->ublock_size >= bytes;
        }
    if (!found) {
        gl_log("a fixed function program failed to link:\n%s", p->log ? p->log : "");
        v->failed = TRUE;
        return FALSE;
    }

    for (int i = 0; i < FF_PARTS; i++)
        v->version[i] = f->version[i] - 1;
    v->ready = TRUE;
    return TRUE;
}

/* NULL until the host has built the program, the general one draws then. */
GlProgram *gl_ff_program(GlContext *ctx, const GlVertexInput *in, GLenum mode)
{
    GlFixed *f = &ctx->ff;
    if (!GlDev.open || __atomic_load_n(&GlDev.hdr->lost, __ATOMIC_ACQUIRE))
        return nullptr;
    FfKey k = draw_key(ctx, in->arrays, mode);
    GlFfVariant *v = f->variant;
    if (!v || v->key.all != k.all) {
        v = find(f, k);
        if (!v)
            return nullptr;
        f->variant = v;
    }
    if (!v->ready && !usable(f, v))
        return nullptr;
    update(ctx, v, in->constants);
    return v->program;
}

void gl_ff_programs_free(GlFixed *f)
{
    for (uint32_t i = 0; f->variants && i < FF_VARIANT_SLOTS; i++) {
        GlFfVariant *v = f->variants[i];
        if (!v)
            continue;
        if (v->program)
            gl_program_free_internal(v->program);
        gl_free(v);
    }
    gl_free(f->variants);
    f->variants = nullptr;
    f->variant = nullptr;
    f->variant_count = 0;
}
