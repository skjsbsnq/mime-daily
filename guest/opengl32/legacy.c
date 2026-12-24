/*
 * legacy commands accepted so programs link and start, which draw nothing: evaluators, color indexes, texture coordinate
 * generation, pixel transfer and the accumulation buffer. what the specification makes an error is still one.
 */
#include "immediate.h"

/* ---------------------------------------------------------------- raster position and pixels */

GLAPI void APIENTRY glPixelTransferf(GLenum pname, GLfloat param)
{
    GL_CONTEXT_OR_RETURN();
}

GLAPI void APIENTRY glPixelTransferi(GLenum pname, GLint param)
{
    GL_CONTEXT_OR_RETURN();
}

GLAPI void APIENTRY glPixelMapfv(GLenum map, GLsizei mapsize, const GLfloat *values)
{
    GL_CONTEXT_OR_RETURN();
}

GLAPI void APIENTRY glPixelMapuiv(GLenum map, GLsizei mapsize, const GLuint *values)
{
    GL_CONTEXT_OR_RETURN();
}

GLAPI void APIENTRY glPixelMapusv(GLenum map, GLsizei mapsize, const GLushort *values)
{
    GL_CONTEXT_OR_RETURN();
}

GLAPI void APIENTRY glGetPixelMapfv(GLenum map, GLfloat *values)
{
    GL_CONTEXT_OR_RETURN();
}

GLAPI void APIENTRY glGetPixelMapuiv(GLenum map, GLuint *values)
{
    GL_CONTEXT_OR_RETURN();
}

GLAPI void APIENTRY glGetPixelMapusv(GLenum map, GLushort *values)
{
    GL_CONTEXT_OR_RETURN();
}

GLAPI void APIENTRY glAccum(GLenum op, GLfloat value)
{
    GL_CONTEXT_OR_RETURN();
    /* there is no accumulation buffer, so the operation is an error. */
    gl_error(ctx, GL_INVALID_OPERATION);
}

GLAPI void APIENTRY glClearAccum(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha)
{
    GL_CONTEXT_OR_RETURN();
}

/* ---------------------------------------------------------------- color indexes */

static inline void set_index(GlContext *ctx, GLfloat c)
{
  if (__builtin_expect(ctx->dl.mode != 0, 0) && gl_dl_index(ctx, c))
    return;
  ctx->ff.current_index = c;
}

GLAPI void APIENTRY glClearIndex(GLfloat c)
{
  GL_CONTEXT_OR_RETURN();
  ctx->ff.clear_index = c;
}

GLAPI void APIENTRY glIndexMask(GLuint mask)
{
  GL_CONTEXT_OR_RETURN();
  ctx->ff.index_mask = mask;
}

GLAPI void APIENTRY glIndexd(GLdouble c)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  set_index(ctx, (GLfloat)c);
}

GLAPI void APIENTRY glIndexdv(const GLdouble *c)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  if (!c)
    return;
  set_index(ctx, (GLfloat)*c);
}

GLAPI void APIENTRY glIndexf(GLfloat c)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  set_index(ctx, c);
}

GLAPI void APIENTRY glIndexfv(const GLfloat *c)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  if (!c)
    return;
  set_index(ctx, *c);
}

GLAPI void APIENTRY glIndexi(GLint c)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  set_index(ctx, (GLfloat)c);
}

GLAPI void APIENTRY glIndexiv(const GLint *c)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  if (!c)
    return;
  set_index(ctx, (GLfloat)*c);
}

GLAPI void APIENTRY glIndexs(GLshort c)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  set_index(ctx, (GLfloat)c);
}

GLAPI void APIENTRY glIndexsv(const GLshort *c)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  if (!c)
    return;
  set_index(ctx, (GLfloat)*c);
}

GLAPI void APIENTRY glIndexub(GLubyte c)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  set_index(ctx, (GLfloat)c);
}

GLAPI void APIENTRY glIndexubv(const GLubyte *c)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  if (!c)
    return;
  set_index(ctx, (GLfloat)*c);
}

/* ---------------------------------------------------------------- generation */

GLAPI void APIENTRY glTexGend(GLenum coord, GLenum pname, GLdouble param)
{
    GL_CONTEXT_OR_RETURN();
}

GLAPI void APIENTRY glTexGenf(GLenum coord, GLenum pname, GLfloat param)
{
    GL_CONTEXT_OR_RETURN();
}

GLAPI void APIENTRY glTexGeni(GLenum coord, GLenum pname, GLint param)
{
    GL_CONTEXT_OR_RETURN();
}

GLAPI void APIENTRY glTexGendv(GLenum coord, GLenum pname, const GLdouble *params)
{
    GL_CONTEXT_OR_RETURN();
}

GLAPI void APIENTRY glTexGenfv(GLenum coord, GLenum pname, const GLfloat *params)
{
    GL_CONTEXT_OR_RETURN();
}

GLAPI void APIENTRY glTexGeniv(GLenum coord, GLenum pname, const GLint *params)
{
    GL_CONTEXT_OR_RETURN();
}

GLAPI void APIENTRY glGetTexGendv(GLenum coord, GLenum pname, GLdouble *params)
{
    GL_CONTEXT_OR_RETURN();
    if (coord < GL_S || coord > GL_Q || (pname != GL_TEXTURE_GEN_MODE && pname != GL_OBJECT_PLANE && pname != GL_EYE_PLANE)) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (pname == GL_TEXTURE_GEN_MODE) {
        params[0] = (GLdouble)GL_EYE_LINEAR;
        return;
    }
    for (int i = 0; i < 4; i++)
        params[i] = (GLdouble)(i == (coord == GL_S ? 0 : coord == GL_T ? 1 : 4) ? 1 : 0);
}

GLAPI void APIENTRY glGetTexGenfv(GLenum coord, GLenum pname, GLfloat *params)
{
    GL_CONTEXT_OR_RETURN();
    if (coord < GL_S || coord > GL_Q || (pname != GL_TEXTURE_GEN_MODE && pname != GL_OBJECT_PLANE && pname != GL_EYE_PLANE)) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (pname == GL_TEXTURE_GEN_MODE) {
        params[0] = (GLfloat)GL_EYE_LINEAR;
        return;
    }
    for (int i = 0; i < 4; i++)
        params[i] = (GLfloat)(i == (coord == GL_S ? 0 : coord == GL_T ? 1 : 4) ? 1 : 0);
}

GLAPI void APIENTRY glGetTexGeniv(GLenum coord, GLenum pname, GLint *params)
{
    GL_CONTEXT_OR_RETURN();
    if (coord < GL_S || coord > GL_Q || (pname != GL_TEXTURE_GEN_MODE && pname != GL_OBJECT_PLANE && pname != GL_EYE_PLANE)) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (pname == GL_TEXTURE_GEN_MODE) {
        params[0] = (GLint)GL_EYE_LINEAR;
        return;
    }
    for (int i = 0; i < 4; i++)
        params[i] = (GLint)(i == (coord == GL_S ? 0 : coord == GL_T ? 1 : 4) ? 1 : 0);
}

/* ---------------------------------------------------------------- evaluators */

#define GL_EVAL_MAX_ORDER 32

enum {
  EVAL_VERTEX_3 = 0,
  EVAL_VERTEX_4,
  EVAL_INDEX,
  EVAL_COLOR_4,
  EVAL_NORMAL,
  EVAL_TEXCOORD_1,
  EVAL_TEXCOORD_2,
  EVAL_TEXCOORD_3,
  EVAL_TEXCOORD_4,
  EVAL_MAP_COUNT,
};

typedef struct GlEvalMap1 {
  GLdouble u1, u2;
  GLint order;
  GLfloat *points;
} GlEvalMap1;

typedef struct GlEvalMap2 {
  GLdouble u1, u2, v1, v2;
  GLint uorder, vorder;
  GLfloat *points;
} GlEvalMap2;

typedef struct GlEvalState {
  GlEvalMap1 map1[EVAL_MAP_COUNT];
  GlEvalMap2 map2[EVAL_MAP_COUNT];
  GLint grid1_n, grid2_un, grid2_vn;
  GLdouble grid1_u1, grid1_u2;
  GLdouble grid2_u1, grid2_u2, grid2_v1, grid2_v2;
} GlEvalState;

static const int g_eval_size[EVAL_MAP_COUNT] = {3, 4, 1, 4, 3, 1, 2, 3, 4};

static const GLfloat g_eval_default[EVAL_MAP_COUNT][4] = {
  {0.0f, 0.0f, 0.0f, 1.0f},
  {0.0f, 0.0f, 0.0f, 1.0f},
  {1.0f, 0.0f, 0.0f, 0.0f},
  {1.0f, 1.0f, 1.0f, 1.0f},
  {0.0f, 0.0f, 1.0f, 0.0f},
  {0.0f, 0.0f, 0.0f, 1.0f},
  {0.0f, 0.0f, 0.0f, 1.0f},
  {0.0f, 0.0f, 0.0f, 1.0f},
  {0.0f, 0.0f, 0.0f, 1.0f},
};

static int eval_map1_index(GLenum target)
{
  switch (target) {
    case GL_MAP1_VERTEX_3:
      return EVAL_VERTEX_3;
    case GL_MAP1_VERTEX_4:
      return EVAL_VERTEX_4;
    case GL_MAP1_INDEX:
      return EVAL_INDEX;
    case GL_MAP1_COLOR_4:
      return EVAL_COLOR_4;
    case GL_MAP1_NORMAL:
      return EVAL_NORMAL;
    case GL_MAP1_TEXTURE_COORD_1:
      return EVAL_TEXCOORD_1;
    case GL_MAP1_TEXTURE_COORD_2:
      return EVAL_TEXCOORD_2;
    case GL_MAP1_TEXTURE_COORD_3:
      return EVAL_TEXCOORD_3;
    case GL_MAP1_TEXTURE_COORD_4:
      return EVAL_TEXCOORD_4;
    default:
      return -1;
  }
}

static int eval_map2_index(GLenum target)
{
  switch (target) {
    case GL_MAP2_VERTEX_3:
      return EVAL_VERTEX_3;
    case GL_MAP2_VERTEX_4:
      return EVAL_VERTEX_4;
    case GL_MAP2_INDEX:
      return EVAL_INDEX;
    case GL_MAP2_COLOR_4:
      return EVAL_COLOR_4;
    case GL_MAP2_NORMAL:
      return EVAL_NORMAL;
    case GL_MAP2_TEXTURE_COORD_1:
      return EVAL_TEXCOORD_1;
    case GL_MAP2_TEXTURE_COORD_2:
      return EVAL_TEXCOORD_2;
    case GL_MAP2_TEXTURE_COORD_3:
      return EVAL_TEXCOORD_3;
    case GL_MAP2_TEXTURE_COORD_4:
      return EVAL_TEXCOORD_4;
    default:
      return -1;
  }
}

static GlEvalState *eval_ensure(GlContext *ctx)
{
  if (ctx->ff.eval)
    return ctx->ff.eval;

  GlEvalState *e = gl_alloc(sizeof(GlEvalState));
  if (!e)
    return nullptr;

  for (int i = 0; i < EVAL_MAP_COUNT; i++) {
    e->map1[i].u1 = 0.0;
    e->map1[i].u2 = 1.0;
    e->map1[i].order = 1;
    e->map2[i].u1 = 0.0;
    e->map2[i].u2 = 1.0;
    e->map2[i].v1 = 0.0;
    e->map2[i].v2 = 1.0;
    e->map2[i].uorder = 1;
    e->map2[i].vorder = 1;
  }

  e->grid1_n = 1;
  e->grid1_u1 = 0.0;
  e->grid1_u2 = 1.0;
  e->grid2_un = 1;
  e->grid2_u1 = 0.0;
  e->grid2_u2 = 1.0;
  e->grid2_vn = 1;
  e->grid2_v1 = 0.0;
  e->grid2_v2 = 1.0;
  ctx->ff.eval = e;
  return e;
}

void gl_eval_destroy(GlContext *ctx)
{
  GlEvalState *e = ctx->ff.eval;
  if (!e)
    return;

  for (int i = 0; i < EVAL_MAP_COUNT; i++) {
    gl_free(e->map1[i].points);
    gl_free(e->map2[i].points);
  }
  gl_free(e);
  ctx->ff.eval = nullptr;
}

int gl_eval_get(GlContext *ctx, GLenum pname, GLdouble *v)
{
  const GlEvalState *e = ctx->ff.eval;
  switch (pname) {
    case GL_MAX_EVAL_ORDER:
      v[0] = GL_EVAL_MAX_ORDER;
      return 1;
    case GL_MAP1_GRID_DOMAIN:
      v[0] = e ? e->grid1_u1 : 0.0;
      v[1] = e ? e->grid1_u2 : 1.0;
      return 2;
    case GL_MAP1_GRID_SEGMENTS:
      v[0] = e ? e->grid1_n : 1;
      return 1;
    case GL_MAP2_GRID_DOMAIN:
      v[0] = e ? e->grid2_u1 : 0.0;
      v[1] = e ? e->grid2_u2 : 1.0;
      v[2] = e ? e->grid2_v1 : 0.0;
      v[3] = e ? e->grid2_v2 : 1.0;
      return 4;
    case GL_MAP2_GRID_SEGMENTS:
      v[0] = e ? e->grid2_un : 1;
      v[1] = e ? e->grid2_vn : 1;
      return 2;
    default:
      return 0;
  }
}

static float eval_sqrtf(float x)
{
  if (!(x > 0.0f))
    return 0.0f;
  uint32_t bits;
  memcpy(&bits, &x, sizeof(bits));
  bits = (bits >> 1) + 0x1FC00000u;
  float g;
  memcpy(&g, &bits, sizeof(g));
  for (int i = 0; i < 4; i++)
    g = 0.5f * (g + x / g);
  return g;
}

static void bernstein(GLint order, float t, float *b)
{
  b[0] = 1.0f;
  float omt = 1.0f - t;
  for (GLint k = 1; k < order; k++) {
    b[k] = b[k - 1] * t;
    for (GLint j = k - 1; j > 0; j--)
      b[j] = b[j] * omt + b[j - 1] * t;
    b[0] *= omt;
  }
}

static void eval_map1(const GlEvalState *e, int idx, GLdouble u, GLfloat out[4])
{
  memcpy(out, g_eval_default[idx], 4 * sizeof(GLfloat));
  if (!e || !e->map1[idx].points)
    return;

  const GlEvalMap1 *m = &e->map1[idx];
  int k = g_eval_size[idx];
  if (m->order <= 1) {
    for (int c = 0; c < k; c++)
      out[c] = m->points[c];
    return;
  }

  float t = (float)((u - m->u1) / (m->u2 - m->u1));
  float bu[GL_EVAL_MAX_ORDER];
  bernstein(m->order, t, bu);

  for (int c = 0; c < k; c++)
    out[c] = 0.0f;
  for (GLint i = 0; i < m->order; i++) {
    const GLfloat *p = m->points + i * k;
    float w = bu[i];
    for (int c = 0; c < k; c++)
      out[c] += w * p[c];
  }
}

static void eval_map2(const GlEvalState *e, int idx, GLdouble u, GLdouble v,
                      GLfloat out[4], GLfloat du_out[4], GLfloat dv_out[4])
{
  memcpy(out, g_eval_default[idx], 4 * sizeof(GLfloat));
  if (du_out)
    memset(du_out, 0, 4 * sizeof(GLfloat));
  if (dv_out)
    memset(dv_out, 0, 4 * sizeof(GLfloat));

  if (!e || !e->map2[idx].points)
    return;

  const GlEvalMap2 *m = &e->map2[idx];
  int k = g_eval_size[idx];
  if (m->uorder <= 1 && m->vorder <= 1) {
    for (int c = 0; c < k; c++)
      out[c] = m->points[c];
    return;
  }

  float tu = (float)((u - m->u1) / (m->u2 - m->u1));
  float tv = (float)((v - m->v1) / (m->v2 - m->v1));
  float bu[GL_EVAL_MAX_ORDER], bv[GL_EVAL_MAX_ORDER];
  bernstein(m->uorder, tu, bu);
  bernstein(m->vorder, tv, bv);

  for (int c = 0; c < k; c++)
    out[c] = 0.0f;
  for (GLint i = 0; i < m->uorder; i++) {
    for (GLint j = 0; j < m->vorder; j++) {
      const GLfloat *p = m->points + (i * m->vorder + j) * k;
      float w = bu[i] * bv[j];
      for (int c = 0; c < k; c++)
        out[c] += w * p[c];
    }
  }

  if (du_out && m->uorder > 1) {
    float bdu[GL_EVAL_MAX_ORDER];
    bernstein(m->uorder - 1, tu, bdu);
    float scale = (float)(m->uorder - 1) / (float)(m->u2 - m->u1);
    for (GLint i = 0; i < m->uorder - 1; i++) {
      for (GLint j = 0; j < m->vorder; j++) {
        const GLfloat *p0 = m->points + (i * m->vorder + j) * k;
        const GLfloat *p1 = m->points + ((i + 1) * m->vorder + j) * k;
        float w = bdu[i] * bv[j] * scale;
        for (int c = 0; c < k; c++)
          du_out[c] += w * (p1[c] - p0[c]);
      }
    }
  }

  if (dv_out && m->vorder > 1) {
    float bdv[GL_EVAL_MAX_ORDER];
    bernstein(m->vorder - 1, tv, bdv);
    float scale = (float)(m->vorder - 1) / (float)(m->v2 - m->v1);
    for (GLint i = 0; i < m->uorder; i++) {
      for (GLint j = 0; j < m->vorder - 1; j++) {
        const GLfloat *p0 = m->points + (i * m->vorder + j) * k;
        const GLfloat *p1 = m->points + (i * m->vorder + j + 1) * k;
        float w = bu[i] * bdv[j] * scale;
        for (int c = 0; c < k; c++)
          dv_out[c] += w * (p1[c] - p0[c]);
      }
    }
  }
}

static void eval_coord1(GlContext *ctx, GLdouble u)
{
  BOOL has_v4 = gl_ff_stored(ctx, GL_MAP1_VERTEX_4);
  BOOL has_v3 = !has_v4 && gl_ff_stored(ctx, GL_MAP1_VERTEX_3);
  if (!has_v4 && !has_v3)
    return;

  const GlEvalState *e = ctx->ff.eval;
  GLfloat saved_cur[3][4];
  GLfloat saved_idx = ctx->ff.current_index;
  BOOL save_state = ctx->dl.mode == 0;
  BOOL color_set = FALSE;
  if (save_state)
    memcpy(saved_cur, ctx->ff.current, sizeof(saved_cur));

  GLfloat val[4];
  if (gl_ff_stored(ctx, GL_MAP1_COLOR_4)) {
    eval_map1(e, EVAL_COLOR_4, u, val);
    gl_api_color(ctx, val[0], val[1], val[2], val[3]);
    color_set = TRUE;
  }

  if (gl_ff_stored(ctx, GL_MAP1_INDEX)) {
    eval_map1(e, EVAL_INDEX, u, val);
    set_index(ctx, val[0]);
  }

  if (gl_ff_stored(ctx, GL_MAP1_NORMAL)) {
    eval_map1(e, EVAL_NORMAL, u, val);
    gl_api_normal(ctx, val[0], val[1], val[2]);
  }

  if (gl_ff_stored(ctx, GL_MAP1_TEXTURE_COORD_4)) {
    eval_map1(e, EVAL_TEXCOORD_4, u, val);
    gl_api_texcoord(ctx, 0, val[0], val[1], val[2], val[3]);
  }
  else if (gl_ff_stored(ctx, GL_MAP1_TEXTURE_COORD_3)) {
    eval_map1(e, EVAL_TEXCOORD_3, u, val);
    gl_api_texcoord(ctx, 0, val[0], val[1], val[2], 1.0f);
  }
  else if (gl_ff_stored(ctx, GL_MAP1_TEXTURE_COORD_2)) {
    eval_map1(e, EVAL_TEXCOORD_2, u, val);
    gl_api_texcoord(ctx, 0, val[0], val[1], 0.0f, 1.0f);
  }
  else if (gl_ff_stored(ctx, GL_MAP1_TEXTURE_COORD_1)) {
    eval_map1(e, EVAL_TEXCOORD_1, u, val);
    gl_api_texcoord(ctx, 0, val[0], 0.0f, 0.0f, 1.0f);
  }

  eval_map1(e, has_v4 ? EVAL_VERTEX_4 : EVAL_VERTEX_3, u, val);
  gl_api_vertex(ctx, val[0], val[1], val[2], has_v4 ? val[3] : 1.0f);

  if (save_state) {
    memcpy(ctx->ff.current, saved_cur, sizeof(saved_cur));
    ctx->ff.current_index = saved_idx;
    if (color_set && ctx->ff.color_material)
      gl_ff_track_color(ctx);
  }
}

static void eval_coord2(GlContext *ctx, GLdouble u, GLdouble v)
{
  BOOL has_v4 = gl_ff_stored(ctx, GL_MAP2_VERTEX_4);
  BOOL has_v3 = !has_v4 && gl_ff_stored(ctx, GL_MAP2_VERTEX_3);
  if (!has_v4 && !has_v3)
    return;

  const GlEvalState *e = ctx->ff.eval;
  GLfloat saved_cur[3][4];
  GLfloat saved_idx = ctx->ff.current_index;
  BOOL save_state = ctx->dl.mode == 0;
  BOOL color_set = FALSE;
  if (save_state)
    memcpy(saved_cur, ctx->ff.current, sizeof(saved_cur));

  GLfloat val[4];
  if (gl_ff_stored(ctx, GL_MAP2_COLOR_4)) {
    eval_map2(e, EVAL_COLOR_4, u, v, val, nullptr, nullptr);
    gl_api_color(ctx, val[0], val[1], val[2], val[3]);
    color_set = TRUE;
  }

  if (gl_ff_stored(ctx, GL_MAP2_INDEX)) {
    eval_map2(e, EVAL_INDEX, u, v, val, nullptr, nullptr);
    set_index(ctx, val[0]);
  }

  BOOL auto_norm = gl_ff_stored(ctx, GL_AUTO_NORMAL);
  GLfloat pos[4], du[4], dv[4];
  eval_map2(e, has_v4 ? EVAL_VERTEX_4 : EVAL_VERTEX_3, u, v, pos,
            auto_norm ? du : nullptr, auto_norm ? dv : nullptr);

  if (auto_norm) {
    float tx, ty, tz, sx, sy, sz;
    if (has_v4) {
      tx = pos[3] * du[0] - pos[0] * du[3];
      ty = pos[3] * du[1] - pos[1] * du[3];
      tz = pos[3] * du[2] - pos[2] * du[3];
      sx = pos[3] * dv[0] - pos[0] * dv[3];
      sy = pos[3] * dv[1] - pos[1] * dv[3];
      sz = pos[3] * dv[2] - pos[2] * dv[3];
    }
    else {
      tx = du[0];
      ty = du[1];
      tz = du[2];
      sx = dv[0];
      sy = dv[1];
      sz = dv[2];
    }

    float nx = ty * sz - tz * sy;
    float ny = tz * sx - tx * sz;
    float nz = tx * sy - ty * sx;
    float len = eval_sqrtf(nx * nx + ny * ny + nz * nz);
    if (len > 1e-12f)
      gl_api_normal(ctx, nx / len, ny / len, nz / len);
    else
      gl_api_normal(ctx, 0.0f, 0.0f, 1.0f);
  }
  else if (gl_ff_stored(ctx, GL_MAP2_NORMAL)) {
    eval_map2(e, EVAL_NORMAL, u, v, val, nullptr, nullptr);
    gl_api_normal(ctx, val[0], val[1], val[2]);
  }

  if (gl_ff_stored(ctx, GL_MAP2_TEXTURE_COORD_4)) {
    eval_map2(e, EVAL_TEXCOORD_4, u, v, val, nullptr, nullptr);
    gl_api_texcoord(ctx, 0, val[0], val[1], val[2], val[3]);
  }
  else if (gl_ff_stored(ctx, GL_MAP2_TEXTURE_COORD_3)) {
    eval_map2(e, EVAL_TEXCOORD_3, u, v, val, nullptr, nullptr);
    gl_api_texcoord(ctx, 0, val[0], val[1], val[2], 1.0f);
  }
  else if (gl_ff_stored(ctx, GL_MAP2_TEXTURE_COORD_2)) {
    eval_map2(e, EVAL_TEXCOORD_2, u, v, val, nullptr, nullptr);
    gl_api_texcoord(ctx, 0, val[0], val[1], 0.0f, 1.0f);
  }
  else if (gl_ff_stored(ctx, GL_MAP2_TEXTURE_COORD_1)) {
    eval_map2(e, EVAL_TEXCOORD_1, u, v, val, nullptr, nullptr);
    gl_api_texcoord(ctx, 0, val[0], 0.0f, 0.0f, 1.0f);
  }

  gl_api_vertex(ctx, pos[0], pos[1], pos[2], has_v4 ? pos[3] : 1.0f);

  if (save_state) {
    memcpy(ctx->ff.current, saved_cur, sizeof(saved_cur));
    ctx->ff.current_index = saved_idx;
    if (color_set && ctx->ff.color_material)
      gl_ff_track_color(ctx);
  }
}

static GLdouble grid_coord(GLint i, GLint n, GLdouble a, GLdouble b)
{
  if (i == 0)
    return a;
  if (i == n)
    return b;
  return a + (GLdouble)i * (b - a) / (GLdouble)n;
}

static void eval_point1(GlContext *ctx, GLint i)
{
  const GlEvalState *e = ctx->ff.eval;
  GLint n = e ? e->grid1_n : 1;
  GLdouble u1 = e ? e->grid1_u1 : 0.0;
  GLdouble u2 = e ? e->grid1_u2 : 1.0;
  eval_coord1(ctx, grid_coord(i, n, u1, u2));
}

static void eval_point2(GlContext *ctx, GLint i, GLint j)
{
  const GlEvalState *e = ctx->ff.eval;
  GLint un = e ? e->grid2_un : 1;
  GLint vn = e ? e->grid2_vn : 1;
  GLdouble u1 = e ? e->grid2_u1 : 0.0;
  GLdouble u2 = e ? e->grid2_u2 : 1.0;
  GLdouble v1 = e ? e->grid2_v1 : 0.0;
  GLdouble v2 = e ? e->grid2_v2 : 1.0;
  eval_coord2(ctx, grid_coord(i, un, u1, u2), grid_coord(j, vn, v1, v2));
}

static void eval_begin(GlContext *ctx, GLenum mode)
{
  if (ctx->dl.mode && !gl_dl_custom_glBegin(ctx, mode))
    return;
  glBegin(mode);
}

static void eval_end(GlContext *ctx)
{
  if (ctx->dl.mode && !gl_dl_custom_glEnd(ctx))
    return;
  glEnd();
}

GLAPI void APIENTRY glEvalCoord1d(GLdouble u)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  eval_coord1(ctx, u);
}

GLAPI void APIENTRY glEvalCoord1dv(const GLdouble *u)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  if (!u)
    return;
  eval_coord1(ctx, u[0]);
}

GLAPI void APIENTRY glEvalCoord2d(GLdouble u, GLdouble v)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  eval_coord2(ctx, u, v);
}

GLAPI void APIENTRY glEvalCoord2dv(const GLdouble *u)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  if (!u)
    return;
  eval_coord2(ctx, u[0], u[1]);
}

GLAPI void APIENTRY glMapGrid1d(GLint un, GLdouble u1, GLdouble u2)
{
  GL_CONTEXT_OR_RETURN();
  if (un <= 0) {
    gl_error(ctx, GL_INVALID_VALUE);
    return;
  }
  GlEvalState *e = eval_ensure(ctx);
  if (!e)
    return;
  e->grid1_n = un;
  e->grid1_u1 = u1;
  e->grid1_u2 = u2;
}

GLAPI void APIENTRY glMapGrid2d(GLint un, GLdouble u1, GLdouble u2,
                                GLint vn, GLdouble v1, GLdouble v2)
{
  GL_CONTEXT_OR_RETURN();
  if (un <= 0 || vn <= 0) {
    gl_error(ctx, GL_INVALID_VALUE);
    return;
  }
  GlEvalState *e = eval_ensure(ctx);
  if (!e)
    return;
  e->grid2_un = un;
  e->grid2_u1 = u1;
  e->grid2_u2 = u2;
  e->grid2_vn = vn;
  e->grid2_v1 = v1;
  e->grid2_v2 = v2;
}

static void set_map1(GlContext *ctx, GLenum target, GLdouble u1, GLdouble u2,
                     GLint stride, GLint order, const void *points,
                     BOOL is_double)
{
  int idx = eval_map1_index(target);
  if (idx < 0) {
    gl_error(ctx, GL_INVALID_ENUM);
    return;
  }

  int k = g_eval_size[idx];
  if (u1 == u2 || order < 1 || order > GL_EVAL_MAX_ORDER || stride < k ||
      !points) {
    gl_error(ctx, GL_INVALID_VALUE);
    return;
  }

  GlEvalState *e = eval_ensure(ctx);
  if (!e)
    return;

  GLfloat *buf = gl_alloc((SIZE_T)order * (SIZE_T)k * sizeof(GLfloat));
  if (!buf) {
    gl_error(ctx, GL_OUT_OF_MEMORY);
    return;
  }

  for (GLint i = 0; i < order; i++) {
    for (int c = 0; c < k; c++) {
      if (is_double)
        buf[i * k + c] = (GLfloat)((const GLdouble *)points)[i * stride + c];
      else
        buf[i * k + c] = ((const GLfloat *)points)[i * stride + c];
    }
  }

  GlEvalMap1 *m = &e->map1[idx];
  gl_free(m->points);
  m->u1 = u1;
  m->u2 = u2;
  m->order = order;
  m->points = buf;
}

static void set_map2(GlContext *ctx, GLenum target, GLdouble u1, GLdouble u2,
                     GLint ustride, GLint uorder, GLdouble v1, GLdouble v2,
                     GLint vstride, GLint vorder, const void *points,
                     BOOL is_double)
{
  int idx = eval_map2_index(target);
  if (idx < 0) {
    gl_error(ctx, GL_INVALID_ENUM);
    return;
  }

  int k = g_eval_size[idx];
  if (u1 == u2 || v1 == v2 || uorder < 1 || uorder > GL_EVAL_MAX_ORDER ||
      vorder < 1 || vorder > GL_EVAL_MAX_ORDER || ustride < k || vstride < k ||
      !points) {
    gl_error(ctx, GL_INVALID_VALUE);
    return;
  }

  GlEvalState *e = eval_ensure(ctx);
  if (!e)
    return;

  SIZE_T total = (SIZE_T)uorder * (SIZE_T)vorder * (SIZE_T)k;
  GLfloat *buf = gl_alloc(total * sizeof(GLfloat));
  if (!buf) {
    gl_error(ctx, GL_OUT_OF_MEMORY);
    return;
  }

  for (GLint i = 0; i < uorder; i++) {
    for (GLint j = 0; j < vorder; j++) {
      GLint src = i * ustride + j * vstride;
      GLint dst = (i * vorder + j) * k;
      for (int c = 0; c < k; c++) {
        if (is_double)
          buf[dst + c] = (GLfloat)((const GLdouble *)points)[src + c];
        else
          buf[dst + c] = ((const GLfloat *)points)[src + c];
      }
    }
  }

  GlEvalMap2 *m = &e->map2[idx];
  gl_free(m->points);
  m->u1 = u1;
  m->u2 = u2;
  m->v1 = v1;
  m->v2 = v2;
  m->uorder = uorder;
  m->vorder = vorder;
  m->points = buf;
}

GLAPI void APIENTRY glMap1d(GLenum target, GLdouble u1, GLdouble u2,
                            GLint stride, GLint order, const GLdouble *points)
{
  GL_CONTEXT_OR_RETURN();
  set_map1(ctx, target, u1, u2, stride, order, points, TRUE);
}

GLAPI void APIENTRY glMap2d(GLenum target, GLdouble u1, GLdouble u2,
                            GLint ustride, GLint uorder, GLdouble v1,
                            GLdouble v2, GLint vstride, GLint vorder,
                            const GLdouble *points)
{
  GL_CONTEXT_OR_RETURN();
  set_map2(ctx, target, u1, u2, ustride, uorder, v1, v2, vstride, vorder,
           points, TRUE);
}

GLAPI void APIENTRY glEvalCoord1f(GLfloat u)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  eval_coord1(ctx, (GLdouble)u);
}

GLAPI void APIENTRY glEvalCoord1fv(const GLfloat *u)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  if (!u)
    return;
  eval_coord1(ctx, (GLdouble)u[0]);
}

GLAPI void APIENTRY glEvalCoord2f(GLfloat u, GLfloat v)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  eval_coord2(ctx, (GLdouble)u, (GLdouble)v);
}

GLAPI void APIENTRY glEvalCoord2fv(const GLfloat *u)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  if (!u)
    return;
  eval_coord2(ctx, (GLdouble)u[0], (GLdouble)u[1]);
}

GLAPI void APIENTRY glMapGrid1f(GLint un, GLfloat u1, GLfloat u2)
{
  glMapGrid1d(un, (GLdouble)u1, (GLdouble)u2);
}

GLAPI void APIENTRY glMapGrid2f(GLint un, GLfloat u1, GLfloat u2,
                                GLint vn, GLfloat v1, GLfloat v2)
{
  glMapGrid2d(un, (GLdouble)u1, (GLdouble)u2, vn, (GLdouble)v1, (GLdouble)v2);
}

GLAPI void APIENTRY glMap1f(GLenum target, GLfloat u1, GLfloat u2,
                            GLint stride, GLint order, const GLfloat *points)
{
  GL_CONTEXT_OR_RETURN();
  set_map1(ctx, target, (GLdouble)u1, (GLdouble)u2, stride, order, points,
           FALSE);
}

GLAPI void APIENTRY glMap2f(GLenum target, GLfloat u1, GLfloat u2,
                            GLint ustride, GLint uorder, GLfloat v1,
                            GLfloat v2, GLint vstride, GLint vorder,
                            const GLfloat *points)
{
  GL_CONTEXT_OR_RETURN();
  set_map2(ctx, target, (GLdouble)u1, (GLdouble)u2, ustride, uorder,
           (GLdouble)v1, (GLdouble)v2, vstride, vorder, points, FALSE);
}

GLAPI void APIENTRY glEvalMesh1(GLenum mode, GLint i1, GLint i2)
{
  GL_CONTEXT_OR_RETURN();
  if (mode != GL_POINT && mode != GL_LINE) {
    gl_error(ctx, GL_INVALID_ENUM);
    return;
  }

  eval_begin(ctx, mode == GL_POINT ? GL_POINTS : GL_LINE_STRIP);
  for (GLint i = i1; i <= i2; i++)
    eval_point1(ctx, i);
  eval_end(ctx);
}

GLAPI void APIENTRY glEvalMesh2(GLenum mode, GLint i1, GLint i2,
                                GLint j1, GLint j2)
{
  GL_CONTEXT_OR_RETURN();
  if (mode == GL_POINT) {
    eval_begin(ctx, GL_POINTS);
    for (GLint j = j1; j <= j2; j++) {
      for (GLint i = i1; i <= i2; i++)
        eval_point2(ctx, i, j);
    }
    eval_end(ctx);
    return;
  }

  if (mode == GL_LINE) {
    for (GLint j = j1; j <= j2; j++) {
      eval_begin(ctx, GL_LINE_STRIP);
      for (GLint i = i1; i <= i2; i++)
        eval_point2(ctx, i, j);
      eval_end(ctx);
    }
    for (GLint i = i1; i <= i2; i++) {
      eval_begin(ctx, GL_LINE_STRIP);
      for (GLint j = j1; j <= j2; j++)
        eval_point2(ctx, i, j);
      eval_end(ctx);
    }
    return;
  }

  if (mode == GL_FILL) {
    for (GLint j = j1; j < j2; j++) {
      eval_begin(ctx, GL_QUAD_STRIP);
      for (GLint i = i1; i <= i2; i++) {
        eval_point2(ctx, i, j);
        eval_point2(ctx, i, j + 1);
      }
      eval_end(ctx);
    }
    return;
  }

  gl_error(ctx, GL_INVALID_ENUM);
}

GLAPI void APIENTRY glEvalPoint1(GLint i)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  eval_point1(ctx, i);
}

GLAPI void APIENTRY glEvalPoint2(GLint i, GLint j)
{
  GL_CONTEXT_ALLOWED_IN_BEGIN();
  eval_point2(ctx, i, j);
}

static void get_map(GlContext *ctx, GLenum target, GLenum query, void *out,
                    int kind)
{
  int idx1 = eval_map1_index(target);
  int idx2 = idx1 < 0 ? eval_map2_index(target) : -1;
  if (idx1 < 0 && idx2 < 0) {
    gl_error(ctx, GL_INVALID_ENUM);
    return;
  }

  if (query != GL_COEFF && query != GL_ORDER && query != GL_DOMAIN) {
    gl_error(ctx, GL_INVALID_ENUM);
    return;
  }

  if (!out)
    return;

  const GlEvalState *e = ctx->ff.eval;
  GLdouble vals[4];
  int count = 0;

  if (idx1 >= 0) {
    const GlEvalMap1 *m = e ? &e->map1[idx1] : nullptr;
    int k = g_eval_size[idx1];
    if (query == GL_DOMAIN) {
      vals[0] = m ? m->u1 : 0.0;
      vals[1] = m ? m->u2 : 1.0;
      count = 2;
    }
    else if (query == GL_ORDER) {
      vals[0] = m ? m->order : 1;
      count = 1;
    }
    else {
      GLint order = m ? m->order : 1;
      const GLfloat *pts = m && m->points ? m->points : g_eval_default[idx1];
      GLint total = order * k;
      for (GLint i = 0; i < total; i++) {
        if (kind == 0)
          ((GLdouble *)out)[i] = (GLdouble)pts[i];
        else if (kind == 1)
          ((GLfloat *)out)[i] = pts[i];
        else
          ((GLint *)out)[i] = (GLint)(pts[i] >= 0.0f ? pts[i] + 0.5f :
                                      pts[i] - 0.5f);
      }
      return;
    }
  }
  else {
    const GlEvalMap2 *m = e ? &e->map2[idx2] : nullptr;
    int k = g_eval_size[idx2];
    if (query == GL_DOMAIN) {
      vals[0] = m ? m->u1 : 0.0;
      vals[1] = m ? m->u2 : 1.0;
      vals[2] = m ? m->v1 : 0.0;
      vals[3] = m ? m->v2 : 1.0;
      count = 4;
    }
    else if (query == GL_ORDER) {
      vals[0] = m ? m->uorder : 1;
      vals[1] = m ? m->vorder : 1;
      count = 2;
    }
    else {
      GLint uo = m ? m->uorder : 1;
      GLint vo = m ? m->vorder : 1;
      const GLfloat *pts = m && m->points ? m->points : g_eval_default[idx2];
      GLint total = uo * vo * k;
      for (GLint i = 0; i < total; i++) {
        if (kind == 0)
          ((GLdouble *)out)[i] = (GLdouble)pts[i];
        else if (kind == 1)
          ((GLfloat *)out)[i] = pts[i];
        else
          ((GLint *)out)[i] = (GLint)(pts[i] >= 0.0f ? pts[i] + 0.5f :
                                      pts[i] - 0.5f);
      }
      return;
    }
  }

  for (int i = 0; i < count; i++) {
    if (kind == 0)
      ((GLdouble *)out)[i] = vals[i];
    else if (kind == 1)
      ((GLfloat *)out)[i] = (GLfloat)vals[i];
    else
      ((GLint *)out)[i] = (GLint)(vals[i] >= 0.0 ? vals[i] + 0.5 :
                                  vals[i] - 0.5);
  }
}

GLAPI void APIENTRY glGetMapdv(GLenum target, GLenum query, GLdouble *v)
{
  GL_CONTEXT_OR_RETURN();
  get_map(ctx, target, query, v, 0);
}

GLAPI void APIENTRY glGetMapfv(GLenum target, GLenum query, GLfloat *v)
{
  GL_CONTEXT_OR_RETURN();
  get_map(ctx, target, query, v, 1);
}

GLAPI void APIENTRY glGetMapiv(GLenum target, GLenum query, GLint *v)
{
  GL_CONTEXT_OR_RETURN();
  get_map(ctx, target, query, v, 2);
}

/* ---------------------------------------------------------------- textures */

GLAPI GLboolean APIENTRY glAreTexturesResident(GLsizei n, const GLuint *textures, GLboolean *residences)
{
    GL_CONTEXT_OR_RETURN(GL_FALSE);
    if (n < 0) {
        gl_error(ctx, GL_INVALID_VALUE);
        return GL_FALSE;
    }
    for (GLsizei i = 0; i < n; i++) {
        if (!textures[i] || !glIsTexture(textures[i])) {
            gl_error(ctx, GL_INVALID_VALUE);
            return GL_FALSE;
        }
        residences[i] = GL_TRUE;
    }
    return GL_TRUE;
}

GLAPI void APIENTRY glPrioritizeTextures(GLsizei n, const GLuint *textures, const GLclampf *priorities)
{
    GL_CONTEXT_OR_RETURN();
    if (n < 0)
        gl_error(ctx, GL_INVALID_VALUE);
}

GLAPI void APIENTRY glCopyTexImage1D(GLenum target, GLint level, GLenum internalformat, GLint x, GLint y, GLsizei width, GLint border)
{
    GL_CONTEXT_OR_RETURN();
}

GLAPI void APIENTRY glCopyTexSubImage1D(GLenum target, GLint level, GLint xoffset, GLint x, GLint y, GLsizei width)
{
    GL_CONTEXT_OR_RETURN();
    glCopyTexSubImage2D(target, level, xoffset, 0, x, y, width, 1);
}
