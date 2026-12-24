#include "dlist.h"
#include "immediate.h"

#define MAX_NESTING 64
#define MAX_STREAM (1u << 30)
/* vertices of one buffer for the primitives that stand alone, a multiple of 12 so every mode ends on a whole primitive. */
#define CHUNK_VERTICES 393216u
#define MAX_WHOLE_VERTICES 500000u

struct GlList {
    GLuint name;
    LONG refs;
    uint8_t *ops;
    size_t size;
    GlDlBatch **batches;
    uint32_t batch_count;
};

struct GlDlBuilder {
    uint8_t *ops;
    size_t size, cap;
    GlDlBatch **batches;
    uint32_t batch_count, batch_cap;
    BOOL failed;

    /* the glBegin being compiled. its vertices are kept as glBegin collects them, and made into a batch at glEnd. */
    GLenum begin_mode;
    GlFfVertex *vertices;
    uint32_t vertex_count, vertex_cap;

    /* what the list knows of the current color, normal and texture coordinate: known has a bit for each one it set, and
       unknown counts the vertices of the batch that were made before it did. */
    uint32_t known;
    uint32_t unknown[3];
    uint32_t set; /* the ones set since glBegin. */
    GLfloat current[3][4];

    /* a glBegin whose glEnd came and that is not made a batch yet: the next one of the same kind goes on in the same
       vertices, so a list of many small shapes is a few draws. what is set meanwhile is not recorded, the vertices that
       follow have it and a batch that ends has it current. */
    BOOL pending;
};

typedef struct OpHeader {
    uint32_t op, size;
} OpHeader;

/* ---------------------------------------------------------------- the names of lists */

static uint32_t hash_name(GLuint name)
{
    return name * 2654435761u;
}

/* the entry of a name that is a list; NULL when it is none. */
static GlListEntry *table_find(GlListTable *t, GLuint name)
{
    if (!t->cap || !name)
        return nullptr;
    for (uint32_t i = hash_name(name) & (t->cap - 1);; i = (i + 1) & (t->cap - 1)) {
        GlListEntry *e = &t->entries[i];
        if (!e->name)
            return nullptr;
        if (e->name == name)
            return e->list ? e : nullptr;
    }
}

static BOOL table_grow(GlListTable *t)
{
    uint32_t cap = t->cap ? t->cap : 64;
    while ((t->count + 1) * 2 > cap)
        cap *= 2;
    GlListEntry *entries = gl_alloc((SIZE_T)cap * sizeof(GlListEntry));
    if (!entries)
        return FALSE;
    for (uint32_t i = 0; i < t->cap; i++) {
        GlListEntry *e = &t->entries[i];
        if (!e->name || !e->list)
            continue;
        uint32_t j = hash_name(e->name) & (cap - 1);
        while (entries[j].name)
            j = (j + 1) & (cap - 1);
        entries[j] = *e;
    }
    gl_free(t->entries);
    t->entries = entries;
    t->cap = cap;
    t->used = t->count;
    return TRUE;
}

/* sets the list of a name and returns the one it replaced. FALSE when the table is out of memory. */
static BOOL table_set(GlListTable *t, GLuint name, GlList *list, GlList **old)
{
    *old = nullptr;
    GlListEntry *e = table_find(t, name);
    if (e) {
        *old = e->list;
        e->list = list;
        return TRUE;
    }
    if ((t->used + 1) * 2 > t->cap && !table_grow(t))
        return FALSE;
    uint32_t i = hash_name(name) & (t->cap - 1);
    while (t->entries[i].name && t->entries[i].list)
        i = (i + 1) & (t->cap - 1);
    if (!t->entries[i].name)
        t->used++;
    t->entries[i].name = name;
    t->entries[i].list = list;
    t->count++;
    return TRUE;
}

static void list_free(GlList *l)
{
    for (uint32_t i = 0; i < l->batch_count; i++)
        gl_batch_free(l->batches[i]);
    gl_free(l->batches);
    gl_free(l->ops);
    gl_free(l);
}

static void list_release(GlList *l)
{
    if (__atomic_sub_fetch(&l->refs, 1, __ATOMIC_ACQ_REL) == 0)
        list_free(l);
}

static GlList *list_acquire(GlShared *s, GLuint name)
{
    gl_lock(&s->lists.lock);
    GlListEntry *e = table_find(&s->lists, name);
    GlList *l = e ? e->list : nullptr;
    if (l)
        __atomic_fetch_add(&l->refs, 1, __ATOMIC_ACQ_REL);
    gl_unlock(&s->lists.lock);
    return l;
}

/* the list a name gets, and the one it had is let go. */
static BOOL list_install(GlShared *s, GLuint name, GlList *list)
{
    GlList *old;
    gl_lock(&s->lists.lock);
    BOOL ok = table_set(&s->lists, name, list, &old);
    gl_unlock(&s->lists.lock);
    if (ok && old)
        list_release(old);
    return ok;
}

void gl_dl_shared_destroy(GlShared *s)
{
    for (uint32_t i = 0; i < s->lists.cap; i++)
        if (s->lists.entries[i].name && s->lists.entries[i].list)
            list_release(s->lists.entries[i].list);
    gl_free(s->lists.entries);
    memset(&s->lists, 0, sizeof(s->lists));
}

/* ---------------------------------------------------------------- the stream of a list being compiled */

static void builder_free(GlDlBuilder *b)
{
    if (!b)
        return;
    for (uint32_t i = 0; i < b->batch_count; i++)
        gl_batch_free(b->batches[i]);
    gl_free(b->batches);
    gl_free(b->ops);
    gl_free(b->vertices);
    gl_free(b);
}

void gl_dl_destroy(GlContext *ctx)
{
    builder_free(ctx->dl.b);
    ctx->dl.b = nullptr;
    ctx->dl.mode = 0;
}

static void flush_pending(GlContext *ctx);

uint8_t *gl_dl_emit(GlContext *ctx, uint32_t op, size_t payload)
{
    GlDlBuilder *b = ctx->dl.b;
    if (b->pending && !ctx->dl.in_begin)
        flush_pending(ctx);
    size_t total = sizeof(OpHeader) + ((payload + 7) & ~(size_t)7);
    if (b->failed || total > MAX_STREAM || b->size + total > MAX_STREAM) {
        b->failed = TRUE;
        return nullptr;
    }
    if (b->size + total > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < b->size + total)
            cap *= 2;
        uint8_t *ops = gl_realloc(b->ops, cap);
        if (!ops) {
            b->failed = TRUE;
            return nullptr;
        }
        b->ops = ops;
        b->cap = cap;
    }
    OpHeader *h = (OpHeader *)(b->ops + b->size);
    h->op = op;
    h->size = (uint32_t)total;
    memset(h + 1, 0, total - sizeof(OpHeader));
    b->size += total;
    return (uint8_t *)(h + 1);
}

void gl_dl_error(GlContext *ctx, GLenum error)
{
    uint8_t *p = gl_dl_emit(ctx, GL_DL_OP_ERROR, 8);
    if (p)
        gl_dl_put_i(p, 0, error);
}

/* ---------------------------------------------------------------- how many values a vector command reads */

int gl_dl_fog_count(GLenum pname)
{
    return pname == GL_FOG_COLOR ? 4 : 1;
}

int gl_dl_light_count(GLenum pname)
{
    switch (pname) {
    case GL_AMBIENT:
    case GL_DIFFUSE:
    case GL_SPECULAR:
    case GL_POSITION:
        return 4;
    case GL_SPOT_DIRECTION:
        return 3;
    default:
        return 1;
    }
}

int gl_dl_light_model_count(GLenum pname)
{
    return pname == GL_LIGHT_MODEL_AMBIENT ? 4 : 1;
}

int gl_dl_material_count(GLenum pname)
{
    switch (pname) {
    case GL_AMBIENT:
    case GL_DIFFUSE:
    case GL_SPECULAR:
    case GL_EMISSION:
    case GL_AMBIENT_AND_DIFFUSE:
        return 4;
    case GL_COLOR_INDEXES:
        return 3;
    default:
        return 1;
    }
}

int gl_dl_point_parameter_count(GLenum pname)
{
    return pname == GL_POINT_DISTANCE_ATTENUATION ? 3 : 1;
}

int gl_dl_tex_env_count(GLenum pname)
{
    return pname == GL_TEXTURE_ENV_COLOR ? 4 : 1;
}

int gl_dl_tex_gen_count(GLenum pname)
{
    return pname == GL_OBJECT_PLANE || pname == GL_EYE_PLANE ? 4 : 1;
}

int gl_dl_tex_parameter_count(GLenum pname)
{
    return pname == GL_TEXTURE_BORDER_COLOR ? 4 : 1;
}

/* ---------------------------------------------------------------- vertices */

static BOOL batch_grow(GlDlBuilder *b)
{
    uint32_t cap = b->vertex_cap ? b->vertex_cap * 2 : 256;
    if (cap < b->vertex_cap || cap > (0x60000000u / sizeof(GlFfVertex)))
        return FALSE;
    GlFfVertex *v = gl_realloc(b->vertices, (SIZE_T)cap * sizeof(GlFfVertex));
    if (!v)
        return FALSE;
    b->vertices = v;
    b->vertex_cap = cap;
    return TRUE;
}

BOOL gl_dl_vertex(GlContext *ctx, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    GlDlBuilder *b = ctx->dl.b;
    if (ctx->dl.in_begin) {
        if (b->vertex_count == b->vertex_cap && !batch_grow(b)) {
            b->failed = TRUE;
        } else if (!b->failed) {
            GlFfVertex *v = &b->vertices[b->vertex_count++];
            v->position[0] = x;
            v->position[1] = y;
            v->position[2] = z;
            v->position[3] = w;
            memcpy(v->color, b->current, sizeof(b->current));
            for (int a = 0; a < 3; a++)
                b->unknown[a] += !((b->known >> a) & 1);
        }
    } else {
        uint8_t *p = gl_dl_emit(ctx, GL_DL_OP_VERTEX, 32);
        if (p) {
            gl_dl_put_f(p, 0, x);
            gl_dl_put_f(p, 1, y);
            gl_dl_put_f(p, 2, z);
            gl_dl_put_f(p, 3, w);
        }
    }
    return ctx->dl.mode == GL_COMPILE;
}

static void put4(uint8_t *p, int first, GLfloat a, GLfloat b, GLfloat c, GLfloat d)
{
    gl_dl_put_f(p, first, a);
    gl_dl_put_f(p, first + 1, b);
    gl_dl_put_f(p, first + 2, c);
    gl_dl_put_f(p, first + 3, d);
}

BOOL gl_dl_color(GlContext *ctx, GLfloat r, GLfloat g, GLfloat b_, GLfloat a)
{
    GlDlBuilder *b = ctx->dl.b;
    b->current[0][0] = r;
    b->current[0][1] = g;
    b->current[0][2] = b_;
    b->current[0][3] = a;
    b->known |= 1;
    if (ctx->dl.in_begin || b->pending) {
        b->set |= 1;
    } else {
        uint8_t *p = gl_dl_emit(ctx, GL_DL_OP_COLOR, 32);
        if (p)
            put4(p, 0, r, g, b_, a);
    }
    return ctx->dl.mode == GL_COMPILE;
}

BOOL gl_dl_normal(GlContext *ctx, GLfloat x, GLfloat y, GLfloat z)
{
    GlDlBuilder *b = ctx->dl.b;
    b->current[1][0] = x;
    b->current[1][1] = y;
    b->current[1][2] = z;
    b->known |= 2;
    if (ctx->dl.in_begin || b->pending) {
        b->set |= 2;
    } else {
        uint8_t *p = gl_dl_emit(ctx, GL_DL_OP_NORMAL, 32);
        if (p)
            put4(p, 0, x, y, z, 0);
    }
    return ctx->dl.mode == GL_COMPILE;
}

BOOL gl_dl_texcoord(GlContext *ctx, GLuint unit, GLfloat s, GLfloat t, GLfloat r, GLfloat q)
{
    GlDlBuilder *b = ctx->dl.b;
    if (unit == 0) {
        b->current[2][0] = s;
        b->current[2][1] = t;
        b->current[2][2] = r;
        b->current[2][3] = q;
        b->known |= 4;
        if (ctx->dl.in_begin || b->pending) {
            b->set |= 4;
            return ctx->dl.mode == GL_COMPILE;
        }
    }
    /* the other units are not drawn with, so a change of one is kept for what it leaves current. */
    uint8_t *p = gl_dl_emit(ctx, GL_DL_OP_TEXCOORD, 40);
    if (p) {
        gl_dl_put_i(p, 0, unit);
        put4(p, 1, s, t, r, q);
    }
    return ctx->dl.mode == GL_COMPILE;
}

BOOL gl_dl_index(GlContext *ctx, GLfloat c)
{
  uint8_t *p = gl_dl_emit(ctx, GL_DL_OP_INDEX, 8);
  if (p)
    gl_dl_put_f(p, 0, c);
  return ctx->dl.mode == GL_COMPILE;
}

BOOL gl_dl_rasterpos(GlContext *ctx, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    if (ctx->dl.in_begin) {
        gl_dl_error(ctx, GL_INVALID_OPERATION);
    } else {
        uint8_t *p = gl_dl_emit(ctx, GL_DL_OP_RASTERPOS, 32);
        if (p)
            put4(p, 0, x, y, z, w);
    }
    return ctx->dl.mode == GL_COMPILE;
}

/* ---------------------------------------------------------------- batches */

static BOOL independent(GLenum mode)
{
    return mode == GL_POINTS || mode == GL_LINES || mode == GL_TRIANGLES || mode == GL_QUADS;
}

static BOOL attribute_differs(const GlFfVertex *v, uint32_t count, int a)
{
    for (uint32_t i = 1; i < count; i++) {
        const GLfloat *x = a == 0 ? v[i].color : a == 1 ? v[i].normal : v[i].texcoord;
        const GLfloat *y = a == 0 ? v[0].color : a == 1 ? v[0].normal : v[0].texcoord;
        if (memcmp(x, y, 16))
            return TRUE;
    }
    return FALSE;
}

static BOOL builder_add_batch(GlDlBuilder *b, GlDlBatch *batch)
{
    if (b->batch_count == b->batch_cap) {
        uint32_t cap = b->batch_cap ? b->batch_cap * 2 : 64;
        GlDlBatch **grown = gl_realloc(b->batches, (SIZE_T)cap * sizeof(GlDlBatch *));
        if (!grown)
            return FALSE;
        b->batches = grown;
        b->batch_cap = cap;
    }
    b->batches[b->batch_count++] = batch;
    return TRUE;
}

/* a batch of count vertices, the first one being vertex first of the glBegin. */
static GlDlBatch *make_batch(GlDlBuilder *b, uint32_t first, uint32_t count, BOOL last)
{
    const GlFfVertex *v = b->vertices + first;
    GlDlBatch *batch = gl_alloc(sizeof(GlDlBatch));
    if (!batch)
        return nullptr;
    batch->mode = b->begin_mode;
    batch->count = count;
    for (int a = 0; a < 3; a++) {
        /* how many of its vertices were made before the list knew the attribute. */
        uint32_t unknown = b->unknown[a] > first ? b->unknown[a] - first : 0;
        if (unknown > count)
            unknown = count;
        if (unknown == 0) {
        } else if (unknown == count) {
            batch->dep |= 1u << a;
        } else {
            batch->mixed |= 1u << a;
            batch->prefix[a] = unknown;
        }
    }
    if (last) {
        batch->set = b->set;
        memcpy(batch->final, b->current, sizeof(batch->final));
    }
    if (!count)
        return batch;
    if (batch->mixed) {
        batch->cpu = gl_alloc((SIZE_T)count * sizeof(GlFfVertex));
        if (!batch->cpu) {
            gl_free(batch);
            return nullptr;
        }
        memcpy(batch->cpu, v, (SIZE_T)count * sizeof(GlFfVertex));
        batch->varying = 7 & ~batch->dep;
        return batch;
    }
    for (int a = 0; a < 3; a++) {
        if (!((batch->dep >> a) & 1) && attribute_differs(v, count, a))
            batch->varying |= 1u << a;
        const GLfloat *first = a == 0 ? v[0].color : a == 1 ? v[0].normal : v[0].texcoord;
        memcpy(batch->constant[a], first, 16);
    }
    uint32_t stride = 16;
    for (int a = 0; a < 3; a++) {
        if ((batch->varying >> a) & 1) {
            batch->offset[a] = stride;
            stride += 16;
        }
    }
    batch->stride = stride;
    if (!gl_heap_alloc((uint64_t)count * stride, &batch->vb)) {
        /* the buffer is not there: the vertices stay where the cpu has them. */
        batch->cpu = gl_alloc((SIZE_T)count * sizeof(GlFfVertex));
        if (!batch->cpu) {
            gl_free(batch);
            return nullptr;
        }
        memcpy(batch->cpu, v, (SIZE_T)count * sizeof(GlFfVertex));
        return batch;
    }
    for (uint32_t i = 0; i < count; i++) {
        uint8_t *d = batch->vb.ptr + (uint64_t)i * stride;
        memcpy(d, v[i].position, 16);
        if (batch->offset[0])
            memcpy(d + batch->offset[0], v[i].color, 16);
        if (batch->offset[1])
            memcpy(d + batch->offset[1], v[i].normal, 16);
        if (batch->offset[2])
            memcpy(d + batch->offset[2], v[i].texcoord, 16);
    }
    return batch;
}

static void emit_batch(GlContext *ctx, GlDlBatch *batch)
{
    GlDlBuilder *b = ctx->dl.b;
    uint8_t *p = batch ? gl_dl_emit(ctx, GL_DL_OP_BATCH, sizeof(void *)) : nullptr;
    if (!p || !builder_add_batch(b, batch)) {
        gl_batch_free(batch);
        b->failed = TRUE;
        return;
    }
    memcpy(p, &batch, sizeof(batch));
}

static void begin_batch(GlContext *ctx, GLenum mode)
{
    GlDlBuilder *b = ctx->dl.b;
    if (b->pending) {
        if (b->begin_mode == mode && independent(mode) && b->vertex_count < (1u << 21)) {
            b->pending = FALSE;
            ctx->dl.in_begin = TRUE;
            return;
        }
        flush_pending(ctx);
    }
    ctx->dl.in_begin = TRUE;
    b->begin_mode = mode;
    b->vertex_count = 0;
    b->set = 0;
    b->unknown[0] = b->unknown[1] = b->unknown[2] = 0;
}

/* the pending glBegin made into the batches that draw it. */
static void bake_pending(GlContext *ctx)
{
    GlDlBuilder *b = ctx->dl.b;
    if (b->failed)
        return;
    uint32_t count = gl_whole_primitives(b->begin_mode, b->vertex_count);
    if (independent(b->begin_mode) && count > CHUNK_VERTICES) {
        for (uint32_t first = 0; first < count; first += CHUNK_VERTICES) {
            uint32_t n = count - first < CHUNK_VERTICES ? count - first : CHUNK_VERTICES;
            emit_batch(ctx, make_batch(b, first, n, first + n == count));
        }
        return;
    }
    if (count > MAX_WHOLE_VERTICES) {
        /* a strip or a fan that large is drawn from the cpu's copy of it. */
        GlDlBatch *batch = gl_alloc(sizeof(GlDlBatch));
        if (batch) {
            batch->mode = b->begin_mode;
            batch->count = count;
            batch->cpu = gl_alloc((SIZE_T)count * sizeof(GlFfVertex));
            if (!batch->cpu) {
                gl_free(batch);
                batch = nullptr;
            } else {
                memcpy(batch->cpu, b->vertices, (SIZE_T)count * sizeof(GlFfVertex));
                for (int a = 0; a < 3; a++) {
                    if (b->unknown[a] >= b->vertex_count)
                        batch->dep |= 1u << a;
                    else if (b->unknown[a])
                        batch->mixed |= 1u << a, batch->prefix[a] = b->unknown[a];
                }
                batch->varying = 7 & ~batch->dep;
                batch->set = b->set;
                memcpy(batch->final, b->current, sizeof(batch->final));
            }
        }
        emit_batch(ctx, batch);
        return;
    }
    emit_batch(ctx, make_batch(b, 0, count, TRUE));
}

static void flush_pending(GlContext *ctx)
{
    GlDlBuilder *b = ctx->dl.b;
    if (!b->pending)
        return;
    b->pending = FALSE;
    bake_pending(ctx);
    b->vertex_count = 0;
    b->set = 0;
    b->unknown[0] = b->unknown[1] = b->unknown[2] = 0;
}

static void end_batch(GlContext *ctx)
{
    GlDlBuilder *b = ctx->dl.b;
    ctx->dl.in_begin = FALSE;
    /* a part of a primitive at the end is dropped now, so the next glBegin of the kind starts on one. */
    uint32_t whole = gl_whole_primitives(b->begin_mode, b->vertex_count);
    if (whole < b->vertex_count) {
        b->vertex_count = whole;
        for (int a = 0; a < 3; a++)
            if (b->unknown[a] > whole)
                b->unknown[a] = whole;
    }
    b->pending = TRUE;
}

/* ---------------------------------------------------------------- the commands recorded by hand */

#define RUN(ctx) ((ctx)->dl.mode == GL_COMPILE_AND_EXECUTE)

BOOL gl_dl_custom_glBegin(GlContext *ctx, GLenum mode)
{
    if (mode > GL_POLYGON)
        gl_dl_error(ctx, GL_INVALID_ENUM);
    else
        begin_batch(ctx, mode);
    return RUN(ctx);
}

BOOL gl_dl_custom_glEnd(GlContext *ctx)
{
    if (!ctx->dl.in_begin)
        gl_dl_error(ctx, GL_INVALID_OPERATION);
    else
        end_batch(ctx);
    return RUN(ctx);
}

BOOL gl_dl_custom_glEdgeFlag(GlContext *ctx, GLboolean flag)
{
    uint8_t *p = gl_dl_emit(ctx, GL_DL_OP_EDGEFLAG, 8);
    if (p)
        gl_dl_put_i(p, 0, flag);
    return RUN(ctx);
}

BOOL gl_dl_custom_glEdgeFlagv(GlContext *ctx, const GLboolean *flag)
{
    return gl_dl_custom_glEdgeFlag(ctx, *flag);
}

/* the attributes and the position of vertex i of the client arrays, as the commands a glBegin would have got. */
static void record_element(GlContext *ctx, GLint i)
{
    const GlVertexArray *vao = ctx->vao;
    GLfloat v[4];
    int n = gl_read_array(ctx, &vao->legacy[1], i, v);
    if (n)
        gl_dl_color(ctx, v[0], v[1], v[2], n > 3 ? v[3] : 1);
    n = gl_read_array(ctx, &vao->legacy[2], i, v);
    if (n)
        gl_dl_normal(ctx, v[0], v[1], v[2]);
    for (GLuint unit = 0; unit < FF_UNITS; unit++) {
        GLfloat t[4] = {0, 0, 0, 1};
        n = gl_read_array(ctx, &vao->legacy[3 + unit], i, t);
        if (n)
            gl_dl_texcoord(ctx, unit, t[0], n > 1 ? t[1] : 0, n > 2 ? t[2] : 0, n > 3 ? t[3] : 1);
    }
    GLfloat p[4] = {0, 0, 0, 1};
    n = gl_read_array(ctx, &vao->legacy[0], i, p);
    if (n)
        gl_dl_vertex(ctx, p[0], p[1], n > 2 ? p[2] : 0, n > 3 ? p[3] : 1);
}

BOOL gl_dl_custom_glArrayElement(GlContext *ctx, GLint i)
{
    record_element(ctx, i);
    return RUN(ctx);
}

static BOOL draws_arrays(const GlContext *ctx)
{
    return ctx->vao->legacy[0].enabled && !ctx->current_program;
}

static void record_arrays(GlContext *ctx, GLenum mode, GLint first, GLsizei count)
{
    begin_batch(ctx, mode);
    for (GLsizei i = 0; i < count && !ctx->dl.b->failed; i++)
        record_element(ctx, first + i);
    end_batch(ctx);
}

BOOL gl_dl_custom_glDrawArrays(GlContext *ctx, GLenum mode, GLint first, GLsizei count)
{
    if (first < 0 || count < 0)
        gl_dl_error(ctx, GL_INVALID_VALUE);
    else if (mode > GL_POLYGON)
        gl_dl_error(ctx, GL_INVALID_ENUM);
    else if (count && draws_arrays(ctx))
        record_arrays(ctx, mode, first, count);
    return RUN(ctx);
}

BOOL gl_dl_custom_glMultiDrawArrays(GlContext *ctx, GLenum mode, const GLint *first, const GLsizei *count, GLsizei n)
{
    for (GLsizei i = 0; i < n; i++)
        gl_dl_custom_glDrawArrays(ctx, mode, first[i], count[i]);
    return RUN(ctx);
}

static uint32_t read_index(const void *indices, GLenum type, uint32_t i)
{
    switch (type) {
    case GL_UNSIGNED_BYTE:
        return ((const uint8_t *)indices)[i];
    case GL_UNSIGNED_SHORT:
        return ((const uint16_t *)indices)[i];
    default:
        return ((const uint32_t *)indices)[i];
    }
}

static void record_elements(GlContext *ctx, GLenum mode, GLsizei count, GLenum type, const void *indices)
{
    /* the indices are read now, from the buffer when one is bound. */
    uint32_t size = type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : 4;
    const uint8_t *data = indices;
    GlBuffer *eb = ctx->vao->element_buffer ? gl_buffer(ctx, ctx->vao->element_buffer) : nullptr;
    if (eb) {
        if (!eb->mem.ptr || (uint64_t)(ULONG_PTR)indices + (uint64_t)count * size > eb->size)
            return;
        gl_buffer_read_ready(eb);
        data = eb->mem.ptr + (ULONG_PTR)indices;
    }
    if (!data)
        return;
    begin_batch(ctx, mode);
    for (GLsizei i = 0; i < count && !ctx->dl.b->failed; i++)
        record_element(ctx, (GLint)read_index(data, type, (uint32_t)i));
    end_batch(ctx);
}

BOOL gl_dl_custom_glDrawElements(GlContext *ctx, GLenum mode, GLsizei count, GLenum type, const void *indices)
{
    if (count < 0)
        gl_dl_error(ctx, GL_INVALID_VALUE);
    else if (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_INT)
        gl_dl_error(ctx, GL_INVALID_ENUM);
    else if (mode > GL_POLYGON)
        gl_dl_error(ctx, GL_INVALID_ENUM);
    else if (count && draws_arrays(ctx))
        record_elements(ctx, mode, count, type, indices);
    return RUN(ctx);
}

BOOL gl_dl_custom_glDrawRangeElements(GlContext *ctx, GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type,
                                      const void *indices)
{
    return gl_dl_custom_glDrawElements(ctx, mode, count, type, indices);
}

BOOL gl_dl_custom_glMultiDrawElements(GlContext *ctx, GLenum mode, const GLsizei *count, GLenum type,
                                      const void *const *indices, GLsizei n)
{
    for (GLsizei i = 0; i < n; i++)
        gl_dl_custom_glDrawElements(ctx, mode, count[i], type, indices[i]);
    return RUN(ctx);
}

/* a rectangle is a polygon of four vertices. */
static BOOL record_rect(GlContext *ctx, GLfloat x1, GLfloat y1, GLfloat x2, GLfloat y2)
{
    begin_batch(ctx, GL_POLYGON);
    gl_dl_vertex(ctx, x1, y1, 0, 1);
    gl_dl_vertex(ctx, x2, y1, 0, 1);
    gl_dl_vertex(ctx, x2, y2, 0, 1);
    gl_dl_vertex(ctx, x1, y2, 0, 1);
    end_batch(ctx);
    return RUN(ctx);
}

BOOL gl_dl_custom_glRectd(GlContext *ctx, GLdouble x1, GLdouble y1, GLdouble x2, GLdouble y2)
{
    return record_rect(ctx, (GLfloat)x1, (GLfloat)y1, (GLfloat)x2, (GLfloat)y2);
}

BOOL gl_dl_custom_glRectdv(GlContext *ctx, const GLdouble *v1, const GLdouble *v2)
{
    return record_rect(ctx, (GLfloat)v1[0], (GLfloat)v1[1], (GLfloat)v2[0], (GLfloat)v2[1]);
}

BOOL gl_dl_custom_glRectf(GlContext *ctx, GLfloat x1, GLfloat y1, GLfloat x2, GLfloat y2)
{
    return record_rect(ctx, x1, y1, x2, y2);
}

BOOL gl_dl_custom_glRectfv(GlContext *ctx, const GLfloat *v1, const GLfloat *v2)
{
    return record_rect(ctx, v1[0], v1[1], v2[0], v2[1]);
}

BOOL gl_dl_custom_glRecti(GlContext *ctx, GLint x1, GLint y1, GLint x2, GLint y2)
{
    return record_rect(ctx, (GLfloat)x1, (GLfloat)y1, (GLfloat)x2, (GLfloat)y2);
}

BOOL gl_dl_custom_glRectiv(GlContext *ctx, const GLint *v1, const GLint *v2)
{
    return record_rect(ctx, (GLfloat)v1[0], (GLfloat)v1[1], (GLfloat)v2[0], (GLfloat)v2[1]);
}

BOOL gl_dl_custom_glRects(GlContext *ctx, GLshort x1, GLshort y1, GLshort x2, GLshort y2)
{
    return record_rect(ctx, (GLfloat)x1, (GLfloat)y1, (GLfloat)x2, (GLfloat)y2);
}

BOOL gl_dl_custom_glRectsv(GlContext *ctx, const GLshort *v1, const GLshort *v2)
{
    return record_rect(ctx, (GLfloat)v1[0], (GLfloat)v1[1], (GLfloat)v2[0], (GLfloat)v2[1]);
}

/* calling a list inside one keeps the call, and the called list may set any attribute. */
static void forget_attributes(GlDlBuilder *b)
{
    b->known = 0;
}

BOOL gl_dl_custom_glCallList(GlContext *ctx, GLuint list)
{
    uint8_t *p = gl_dl_emit(ctx, GL_DL_OP_CALL, 8);
    if (p)
        gl_dl_put_i(p, 0, list);
    forget_attributes(ctx->dl.b);
    return RUN(ctx);
}

static size_t list_id_size(GLenum type)
{
    switch (type) {
    case GL_BYTE:
    case GL_UNSIGNED_BYTE:
        return 1;
    case GL_SHORT:
    case GL_UNSIGNED_SHORT:
    case GL_2_BYTES:
        return 2;
    case GL_3_BYTES:
        return 3;
    case GL_INT:
    case GL_UNSIGNED_INT:
    case GL_FLOAT:
    case GL_4_BYTES:
        return 4;
    default:
        return 0;
    }
}

BOOL gl_dl_custom_glCallLists(GlContext *ctx, GLsizei n, GLenum type, const GLvoid *lists)
{
    size_t bytes = lists ? gl_dl_bytes(n, list_id_size(type)) : 0;
    uint8_t *p = gl_dl_emit(ctx, GL_DL_OP_CALLS, 24 + bytes);
    if (p) {
        gl_dl_put_i(p, 0, (uint64_t)(int64_t)n);
        gl_dl_put_i(p, 1, type);
        gl_dl_put_i(p, 2, bytes ? 1 : 0);
        if (bytes)
            memcpy(p + 24, lists, bytes);
    }
    forget_attributes(ctx->dl.b);
    return RUN(ctx);
}

BOOL gl_dl_custom_glPopAttrib(GlContext *ctx)
{
    /* the current values come back from the stack. */
    gl_dl_emit(ctx, GL_DL_OP_POPATTRIB, 0);
    forget_attributes(ctx->dl.b);
    return RUN(ctx);
}

/* ---------------------------------------------------------------- pixels */

enum {
    IMG_TEXIMAGE1D,
    IMG_TEXIMAGE2D,
    IMG_TEXIMAGE3D,
    IMG_TEXSUBIMAGE1D,
    IMG_TEXSUBIMAGE2D,
    IMG_TEXSUBIMAGE3D,
    IMG_COMPRESSED2D,
    IMG_COMPRESSED_SUB2D,
    IMG_DRAWPIXELS,
    IMG_BITMAP,
    IMG_STIPPLE,
};

/* slots of an image operation: what it is, the pixel store flags, where the data is, and its arguments. */
#define IMG_ARGS 12
#define IMG_FIRST_ARG 3

static const uint8_t *unpack_source(GlContext *ctx, const void *pixels, uint64_t needed)
{
    if (ctx->pixel_unpack) {
        GlBuffer *b = gl_buffer(ctx, ctx->pixel_unpack);
        uint64_t offset = (uint64_t)(ULONG_PTR)pixels;
        if (!b || !b->mem.ptr || offset > b->size || needed > b->size - offset)
            return nullptr;
        gl_buffer_read_ready(b);
        return b->mem.ptr + offset;
    }
    return pixels;
}

/* the bytes of w by h by d pixels once they are tightly packed; 0 when the format and type are not known. */
static uint64_t packed_bytes(GLsizei w, GLsizei h, GLsizei d, GLenum format, GLenum type, uint32_t *pixel)
{
    uint32_t bpp = gl_client_pixel_bytes(format, type);
    if (pixel)
        *pixel = bpp;
    if (!bpp || w <= 0 || h <= 0 || d <= 0)
        return 0;
    return (uint64_t)w * (uint64_t)h * (uint64_t)d * bpp;
}

/* tightly packed copies of the pixels as the pixel store of the context reads them now. */
static void pack_pixels(GlContext *ctx, GLsizei w, GLsizei h, GLsizei d, uint32_t bpp, const uint8_t *src, uint8_t *dst)
{
    uint64_t row_length = ctx->unpack_row_length > 0 ? (uint64_t)ctx->unpack_row_length : (uint64_t)w;
    uint64_t align = ctx->unpack_alignment > 0 ? (uint64_t)ctx->unpack_alignment : 1;
    uint64_t stride = (row_length * bpp + align - 1) / align * align;
    uint64_t rows = ctx->unpack_image_height > 0 ? (uint64_t)ctx->unpack_image_height : (uint64_t)h;
    src += (uint64_t)(ctx->unpack_skip_images > 0 ? ctx->unpack_skip_images : 0) * rows * stride +
           (uint64_t)(ctx->unpack_skip_rows > 0 ? ctx->unpack_skip_rows : 0) * stride +
           (uint64_t)(ctx->unpack_skip_pixels > 0 ? ctx->unpack_skip_pixels : 0) * bpp;
    for (GLsizei k = 0; k < d; k++)
        for (GLsizei r = 0; r < h; r++)
            memcpy(dst + ((uint64_t)k * (uint64_t)h + (uint64_t)r) * (uint64_t)w * bpp,
                   src + (uint64_t)k * rows * stride + (uint64_t)r * stride, (size_t)w * bpp);
}

/* the bits of a bitmap read with the pixel store, most significant bit first and rows of whole bytes. */
static void pack_bits(GlContext *ctx, GLsizei w, GLsizei h, const uint8_t *src, uint8_t *dst)
{
    uint64_t row_length = ctx->unpack_row_length > 0 ? (uint64_t)ctx->unpack_row_length : (uint64_t)w;
    uint64_t align = ctx->unpack_alignment > 0 ? (uint64_t)ctx->unpack_alignment : 1;
    uint64_t stride = ((row_length + 7) / 8 + align - 1) / align * align;
    src += (uint64_t)(ctx->unpack_skip_rows > 0 ? ctx->unpack_skip_rows : 0) * stride;
    uint64_t skip = ctx->unpack_skip_pixels > 0 ? (uint64_t)ctx->unpack_skip_pixels : 0;
    size_t out_stride = ((size_t)w + 7) / 8;
    for (GLsizei y = 0; y < h; y++) {
        const uint8_t *row = src + (uint64_t)y * stride;
        uint8_t *out = dst + (size_t)y * out_stride;
        for (GLsizei x = 0; x < w; x++) {
            uint64_t bit = skip + (uint64_t)x;
            unsigned shift = ctx->unpack_lsb_first ? (unsigned)(bit & 7) : 7 - (unsigned)(bit & 7);
            if ((row[bit >> 3] >> shift) & 1)
                out[x >> 3] |= (uint8_t)(0x80 >> (x & 7));
        }
    }
}

static uint8_t *emit_image(GlContext *ctx, int fn, uint64_t data_bytes, const int64_t *args, int count, uint64_t *offset)
{
    size_t header = (IMG_FIRST_ARG + IMG_ARGS) * 8;
    uint8_t *p = gl_dl_emit(ctx, GL_DL_OP_IMAGE, header + gl_dl_blob((size_t)data_bytes));
    if (!p)
        return nullptr;
    gl_dl_put_i(p, 0, (uint64_t)fn);
    gl_dl_put_i(p, 1, ctx->unpack_swap_bytes ? 1 : 0);
    for (int i = 0; i < count; i++)
        gl_dl_put_i(p, IMG_FIRST_ARG + i, (uint64_t)args[i]);
    *offset = header;
    return p;
}

/* a command with an image: the pixels are read now and copied, and the command runs on the copy when the list does. */
static BOOL record_image(GlContext *ctx, int fn, GLsizei w, GLsizei h, GLsizei d, GLenum format, GLenum type,
                         const void *pixels, const int64_t *args, int count)
{
    uint32_t bpp;
    uint64_t bytes = packed_bytes(w, h, d, format, type, &bpp);
    const uint8_t *src = pixels && bytes ? unpack_source(ctx, pixels, bytes) : nullptr;
    uint64_t at;
    uint8_t *p = emit_image(ctx, fn, src ? bytes : 0, args, count, &at);
    if (p && src) {
        gl_dl_put_i(p, 2, at);
        pack_pixels(ctx, w, h, d, bpp, src, p + at);
    }
    return RUN(ctx);
}

static BOOL proxy_target(GLenum target)
{
    return gl_is_proxy_target(target);
}

BOOL gl_dl_custom_glTexImage1D(GlContext *ctx, GLenum target, GLint level, GLint internal, GLsizei w, GLint border,
                               GLenum format, GLenum type, const void *pixels)
{
    if (proxy_target(target))
        return TRUE;
    const int64_t a[] = {target, level, internal, w, border, format, type};
    return record_image(ctx, IMG_TEXIMAGE1D, w, 1, 1, format, type, pixels, a, 7);
}

BOOL gl_dl_custom_glTexImage2D(GlContext *ctx, GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h,
                               GLint border, GLenum format, GLenum type, const void *pixels)
{
    if (proxy_target(target))
        return TRUE;
    const int64_t a[] = {target, level, internal, w, h, border, format, type};
    return record_image(ctx, IMG_TEXIMAGE2D, w, h, 1, format, type, pixels, a, 8);
}

BOOL gl_dl_custom_glTexImage3D(GlContext *ctx, GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLsizei d,
                               GLint border, GLenum format, GLenum type, const void *pixels)
{
    if (proxy_target(target))
        return TRUE;
    const int64_t a[] = {target, level, internal, w, h, d, border, format, type};
    return record_image(ctx, IMG_TEXIMAGE3D, w, h, d, format, type, pixels, a, 9);
}

BOOL gl_dl_custom_glTexSubImage1D(GlContext *ctx, GLenum target, GLint level, GLint x, GLsizei w, GLenum format,
                                  GLenum type, const void *pixels)
{
    const int64_t a[] = {target, level, x, w, format, type};
    return record_image(ctx, IMG_TEXSUBIMAGE1D, w, 1, 1, format, type, pixels, a, 6);
}

BOOL gl_dl_custom_glTexSubImage2D(GlContext *ctx, GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h,
                                  GLenum format, GLenum type, const void *pixels)
{
    const int64_t a[] = {target, level, x, y, w, h, format, type};
    return record_image(ctx, IMG_TEXSUBIMAGE2D, w, h, 1, format, type, pixels, a, 8);
}

BOOL gl_dl_custom_glTexSubImage3D(GlContext *ctx, GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w,
                                  GLsizei h, GLsizei d, GLenum format, GLenum type, const void *pixels)
{
    const int64_t a[] = {target, level, x, y, z, w, h, d, format, type};
    return record_image(ctx, IMG_TEXSUBIMAGE3D, w, h, d, format, type, pixels, a, 10);
}

BOOL gl_dl_custom_glDrawPixels(GlContext *ctx, GLsizei width, GLsizei height, GLenum format, GLenum type,
                               const GLvoid *pixels)
{
    const int64_t a[] = {width, height, format, type};
    return record_image(ctx, IMG_DRAWPIXELS, width, height, 1, format, type, pixels, a, 4);
}

static BOOL record_compressed(GlContext *ctx, int fn, GLsizei size, const void *data, const int64_t *args, int count)
{
    uint64_t bytes = size > 0 ? (uint64_t)size : 0;
    const uint8_t *src = data && bytes ? unpack_source(ctx, data, bytes) : nullptr;
    uint64_t at;
    uint8_t *p = emit_image(ctx, fn, src ? bytes : 0, args, count, &at);
    if (p && src) {
        gl_dl_put_i(p, 2, at);
        memcpy(p + at, src, (size_t)bytes);
    }
    return RUN(ctx);
}

BOOL gl_dl_custom_glCompressedTexImage2D(GlContext *ctx, GLenum target, GLint level, GLenum internal, GLsizei w,
                                         GLsizei h, GLint border, GLsizei size, const void *data)
{
    if (proxy_target(target))
        return TRUE;
    const int64_t a[] = {target, level, internal, w, h, border, size};
    return record_compressed(ctx, IMG_COMPRESSED2D, size, data, a, 7);
}

BOOL gl_dl_custom_glCompressedTexSubImage2D(GlContext *ctx, GLenum target, GLint level, GLint x, GLint y, GLsizei w,
                                            GLsizei h, GLenum format, GLsizei size, const void *data)
{
    const int64_t a[] = {target, level, x, y, w, h, format, size};
    return record_compressed(ctx, IMG_COMPRESSED_SUB2D, size, data, a, 8);
}

static BOOL record_bits(GlContext *ctx, int fn, GLsizei w, GLsizei h, const GLubyte *bits, const int64_t *args, int count)
{
    uint64_t bytes = w > 0 && h > 0 ? (uint64_t)(((uint64_t)w + 7) / 8) * (uint64_t)h : 0;
    uint64_t needed = bytes ? (((uint64_t)w + 7) / 8 + 3) * (uint64_t)h + 4096 : 0;
    /* the source is read the way the pixel store says, so the buffer is only checked for being there. */
    const uint8_t *src = bits && bytes ? unpack_source(ctx, bits, 1) : nullptr;
    (void)needed;
    uint64_t at;
    uint8_t *p = emit_image(ctx, fn, src ? bytes : 0, args, count, &at);
    if (p && src) {
        gl_dl_put_i(p, 2, at);
        pack_bits(ctx, w, h, src, p + at);
    }
    return RUN(ctx);
}

static int64_t float_bits(GLfloat f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

BOOL gl_dl_custom_glBitmap(GlContext *ctx, GLsizei width, GLsizei height, GLfloat xorig, GLfloat yorig, GLfloat xmove,
                           GLfloat ymove, const GLubyte *bitmap)
{
    const int64_t a[] = {width, height, float_bits(xorig), float_bits(yorig), float_bits(xmove), float_bits(ymove)};
    return record_bits(ctx, IMG_BITMAP, width, height, bitmap, a, 6);
}

BOOL gl_dl_custom_glPolygonStipple(GlContext *ctx, const GLubyte *mask)
{
    return record_bits(ctx, IMG_STIPPLE, 32, 32, mask, nullptr, 0);
}

/* runs an image operation with the pixel store the copy was made for. */
static void run_image(const uint8_t *p)
{
    GlContext *ctx = gl_current();
    if (!ctx)
        return;
    int fn = (int)gl_dl_get_i(p, 0);
    uint64_t flags = gl_dl_get_i(p, 1), at = gl_dl_get_i(p, 2);
    const void *data = at ? p + at : nullptr;
    int64_t a[IMG_ARGS];
    for (int i = 0; i < IMG_ARGS; i++)
        a[i] = (int64_t)gl_dl_get_i(p, IMG_FIRST_ARG + i);

    GLint saved[8] = {ctx->unpack_alignment, ctx->unpack_row_length, ctx->unpack_skip_rows, ctx->unpack_skip_pixels,
                      ctx->unpack_image_height, ctx->unpack_skip_images, (GLint)ctx->pixel_unpack,
                      ctx->unpack_lsb_first | (ctx->unpack_swap_bytes << 1)};
    ctx->unpack_alignment = 1;
    ctx->unpack_row_length = ctx->unpack_skip_rows = ctx->unpack_skip_pixels = 0;
    ctx->unpack_image_height = ctx->unpack_skip_images = 0;
    ctx->pixel_unpack = 0;
    ctx->unpack_lsb_first = FALSE;
    ctx->unpack_swap_bytes = (flags & 1) != 0;
    switch (fn) {
    case IMG_TEXIMAGE1D:
        glTexImage1D((GLenum)a[0], (GLint)a[1], (GLint)a[2], (GLsizei)a[3], (GLint)a[4], (GLenum)a[5], (GLenum)a[6], data);
        break;
    case IMG_TEXIMAGE2D:
        glTexImage2D((GLenum)a[0], (GLint)a[1], (GLint)a[2], (GLsizei)a[3], (GLsizei)a[4], (GLint)a[5], (GLenum)a[6],
                     (GLenum)a[7], data);
        break;
    case IMG_TEXIMAGE3D:
        glTexImage3D((GLenum)a[0], (GLint)a[1], (GLint)a[2], (GLsizei)a[3], (GLsizei)a[4], (GLsizei)a[5], (GLint)a[6],
                     (GLenum)a[7], (GLenum)a[8], data);
        break;
    case IMG_TEXSUBIMAGE1D:
        glTexSubImage1D((GLenum)a[0], (GLint)a[1], (GLint)a[2], (GLsizei)a[3], (GLenum)a[4], (GLenum)a[5], data);
        break;
    case IMG_TEXSUBIMAGE2D:
        glTexSubImage2D((GLenum)a[0], (GLint)a[1], (GLint)a[2], (GLint)a[3], (GLsizei)a[4], (GLsizei)a[5], (GLenum)a[6],
                        (GLenum)a[7], data);
        break;
    case IMG_TEXSUBIMAGE3D:
        glTexSubImage3D((GLenum)a[0], (GLint)a[1], (GLint)a[2], (GLint)a[3], (GLint)a[4], (GLsizei)a[5], (GLsizei)a[6],
                        (GLsizei)a[7], (GLenum)a[8], (GLenum)a[9], data);
        break;
    case IMG_COMPRESSED2D:
        glCompressedTexImage2D((GLenum)a[0], (GLint)a[1], (GLenum)a[2], (GLsizei)a[3], (GLsizei)a[4], (GLint)a[5],
                               (GLsizei)a[6], data);
        break;
    case IMG_COMPRESSED_SUB2D:
        glCompressedTexSubImage2D((GLenum)a[0], (GLint)a[1], (GLint)a[2], (GLint)a[3], (GLsizei)a[4], (GLsizei)a[5],
                                  (GLenum)a[6], (GLsizei)a[7], data);
        break;
    case IMG_DRAWPIXELS:
        glDrawPixels((GLsizei)a[0], (GLsizei)a[1], (GLenum)a[2], (GLenum)a[3], data);
        break;
    case IMG_BITMAP: {
        float f[4];
        for (int i = 0; i < 4; i++) {
            uint32_t u = (uint32_t)a[2 + i];
            memcpy(&f[i], &u, 4);
        }
        glBitmap((GLsizei)a[0], (GLsizei)a[1], f[0], f[1], f[2], f[3], data);
        break;
    }
    case IMG_STIPPLE:
        glPolygonStipple(data);
        break;
    default:
        break;
    }
    ctx->unpack_alignment = saved[0];
    ctx->unpack_row_length = saved[1];
    ctx->unpack_skip_rows = saved[2];
    ctx->unpack_skip_pixels = saved[3];
    ctx->unpack_image_height = saved[4];
    ctx->unpack_skip_images = saved[5];
    ctx->pixel_unpack = (GLuint)saved[6];
    ctx->unpack_lsb_first = saved[7] & 1;
    ctx->unpack_swap_bytes = (saved[7] & 2) != 0;
}

/* ---------------------------------------------------------------- running a list */

static void apply_final(GlContext *ctx, const GlDlBatch *b)
{
    if (b->set & 1)
        gl_ff_color(ctx, b->final[0][0], b->final[0][1], b->final[0][2], b->final[0][3]);
    if (b->set & 2)
        gl_ff_normal(ctx, b->final[1][0], b->final[1][1], b->final[1][2]);
    if (b->set & 4)
        gl_ff_texcoord(ctx, 0, b->final[2][0], b->final[2][1], b->final[2][2], b->final[2][3]);
}

static void run_list(GlContext *ctx, const GlList *l)
{
    const uint8_t *p = l->ops, *end = l->ops + l->size;
    while (p < end) {
        OpHeader h;
        memcpy(&h, p, sizeof(h));
        const uint8_t *payload = p + sizeof(h);
        switch (h.op) {
        case GL_DL_OP_ERROR:
            gl_error(ctx, (GLenum)gl_dl_get_i(payload, 0));
            break;
        case GL_DL_OP_CALL:
            glCallList((GLuint)gl_dl_get_i(payload, 0));
            break;
        case GL_DL_OP_CALLS:
            glCallLists((GLsizei)(int64_t)gl_dl_get_i(payload, 0), (GLenum)gl_dl_get_i(payload, 1),
                        gl_dl_get_i(payload, 2) ? payload + 24 : nullptr);
            break;
        case GL_DL_OP_BATCH: {
            GlDlBatch *b;
            memcpy(&b, payload, sizeof(b));
            if (ctx->ff.in_begin) {
                gl_error(ctx, GL_INVALID_OPERATION);
            } else {
                gl_draw_batch(ctx, b);
                apply_final(ctx, b);
            }
            break;
        }
        case GL_DL_OP_VERTEX:
            gl_ff_vertex(ctx, gl_dl_get_f(payload, 0), gl_dl_get_f(payload, 1), gl_dl_get_f(payload, 2),
                         gl_dl_get_f(payload, 3));
            break;
        case GL_DL_OP_COLOR:
            gl_ff_color(ctx, gl_dl_get_f(payload, 0), gl_dl_get_f(payload, 1), gl_dl_get_f(payload, 2),
                        gl_dl_get_f(payload, 3));
            break;
        case GL_DL_OP_NORMAL:
            gl_ff_normal(ctx, gl_dl_get_f(payload, 0), gl_dl_get_f(payload, 1), gl_dl_get_f(payload, 2));
            break;
        case GL_DL_OP_TEXCOORD:
            gl_ff_texcoord(ctx, (GLuint)gl_dl_get_i(payload, 0), gl_dl_get_f(payload, 1), gl_dl_get_f(payload, 2),
                           gl_dl_get_f(payload, 3), gl_dl_get_f(payload, 4));
            break;
        case GL_DL_OP_EDGEFLAG:
            ctx->ff.edge_flag = (GLboolean)gl_dl_get_i(payload, 0);
            break;
        case GL_DL_OP_RASTERPOS:
            if (ctx->ff.in_begin)
                gl_error(ctx, GL_INVALID_OPERATION);
            else
                gl_raster_position(ctx, gl_dl_get_f(payload, 0), gl_dl_get_f(payload, 1), gl_dl_get_f(payload, 2),
                                   gl_dl_get_f(payload, 3));
            break;
        case GL_DL_OP_IMAGE:
            run_image(payload);
            break;
        case GL_DL_OP_POPATTRIB:
            glPopAttrib();
            break;
        case GL_DL_OP_INDEX:
            ctx->ff.current_index = gl_dl_get_f(payload, 0);
            break;
        case GL_DL_OP_TRANSLATE:
            glTranslatef(gl_dl_get_f(payload, 0), gl_dl_get_f(payload, 1),
                         gl_dl_get_f(payload, 2));
            break;
        default:
            if (h.op >= GL_DL_FIRST_GENERATED && h.op - GL_DL_FIRST_GENERATED < gl_dl_run_count)
                gl_dl_run[h.op - GL_DL_FIRST_GENERATED](payload);
            break;
        }
        p += h.size;
    }
}

static void call_list(GlContext *ctx, GLuint name)
{
    GlList *l = list_acquire(ctx->shared, name);
    if (!l)
        return;
    if (ctx->dl.depth < MAX_NESTING) {
        ctx->dl.depth++;
        run_list(ctx, l);
        ctx->dl.depth--;
    }
    list_release(l);
}

/* ---------------------------------------------------------------- the commands of lists */

GLAPI GLuint APIENTRY glGenLists(GLsizei range)
{
    GL_CONTEXT_OR_RETURN(0);
    if (range < 0) {
        gl_error(ctx, GL_INVALID_VALUE);
        return 0;
    }
    if (!range)
        return 0;
    GlListTable *t = &ctx->shared->lists;
    gl_lock(&t->lock);
    uint64_t start = t->next ? t->next : 1;
    BOOL wrapped = FALSE;
    GLuint result = 0;
    for (;;) {
        if (start + (uint64_t)range - 1 > 0xFFFFFFFFull) {
            if (wrapped)
                break;
            wrapped = TRUE;
            start = 1;
            continue;
        }
        uint64_t taken = 0;
        for (GLsizei i = 0; i < range && !taken; i++)
            if (table_find(t, (GLuint)(start + (uint64_t)i)))
                taken = (uint64_t)i + 1;
        if (!taken) {
            result = (GLuint)start;
            break;
        }
        start += taken;
    }
    BOOL ok = result != 0;
    for (GLsizei i = 0; ok && i < range; i++) {
        GlList *l = gl_alloc(sizeof(GlList)), *old;
        if (l) {
            l->refs = 1;
            l->name = result + (GLuint)i;
        }
        if (!l || !table_set(t, result + (GLuint)i, l, &old)) {
            gl_free(l);
            ok = FALSE;
        }
    }
    if (ok)
        t->next = result + (GLuint)range;
    gl_unlock(&t->lock);
    return ok ? result : 0;
}

GLAPI GLboolean APIENTRY glIsList(GLuint list)
{
    GL_CONTEXT_OR_RETURN(GL_FALSE);
    GlListTable *t = &ctx->shared->lists;
    gl_lock(&t->lock);
    BOOL found = table_find(t, list) != nullptr;
    gl_unlock(&t->lock);
    return found ? GL_TRUE : GL_FALSE;
}

GLAPI void APIENTRY glDeleteLists(GLuint list, GLsizei range)
{
    GL_CONTEXT_OR_RETURN();
    if (range < 0) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    GlListTable *t = &ctx->shared->lists;
    uint64_t last = (uint64_t)list + (uint64_t)range; /* one past the range. */
    gl_lock(&t->lock);
    if ((uint64_t)range > t->count) {
        for (uint32_t i = 0; i < t->cap; i++) {
            GlListEntry *e = &t->entries[i];
            if (e->name && e->list && e->name >= list && (uint64_t)e->name < last) {
                GlList *old = e->list;
                e->list = nullptr;
                t->count--;
                list_release(old);
            }
        }
    } else {
        for (GLsizei i = 0; i < range; i++) {
            GlListEntry *e = table_find(t, list + (GLuint)i);
            if (!e)
                continue;
            GlList *old = e->list;
            e->list = nullptr;
            t->count--;
            list_release(old);
        }
    }
    gl_unlock(&t->lock);
}

GLAPI void APIENTRY glNewList(GLuint list, GLenum mode)
{
    GL_CONTEXT_OR_RETURN();
    if (list == 0) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (mode != GL_COMPILE && mode != GL_COMPILE_AND_EXECUTE) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (ctx->dl.mode) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    GlDlBuilder *b = gl_alloc(sizeof(GlDlBuilder));
    if (!b) {
        gl_error(ctx, GL_OUT_OF_MEMORY);
        return;
    }
    ctx->dl.b = b;
    ctx->dl.list = list;
    ctx->dl.mode = mode;
    ctx->dl.in_begin = FALSE;
}

GLAPI void APIENTRY glEndList(void)
{
    GL_CONTEXT_OR_RETURN();
    GlDlBuilder *b = ctx->dl.b;
    if (!ctx->dl.mode) {
        gl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    GLuint name = ctx->dl.list;
    flush_pending(ctx);
    ctx->dl.mode = 0;
    ctx->dl.b = nullptr;
    ctx->dl.list = 0;
    ctx->dl.in_begin = FALSE;
    /* a glBegin without its glEnd is dropped. */
    GlList *l = b->failed ? nullptr : gl_alloc(sizeof(GlList));
    if (l) {
        l->name = name;
        l->refs = 1;
        l->ops = b->ops;
        l->size = b->size;
        l->batches = b->batches;
        l->batch_count = b->batch_count;
        b->ops = nullptr;
        b->batches = nullptr;
        b->batch_count = 0;
        if (!list_install(ctx->shared, name, l)) {
            list_free(l);
            l = nullptr;
        }
    }
    builder_free(b);
    if (!l)
        gl_error(ctx, GL_OUT_OF_MEMORY);
}

GLAPI void APIENTRY glListBase(GLuint base)
{
    GL_CONTEXT_OR_RETURN();
    ctx->dl.base = base;
}

GLAPI void APIENTRY glCallList(GLuint list)
{
    GL_CONTEXT_ALLOWED_IN_BEGIN();
    if (list == 0) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    call_list(ctx, list);
}

GLAPI void APIENTRY glCallLists(GLsizei n, GLenum type, const GLvoid *lists)
{
    GL_CONTEXT_ALLOWED_IN_BEGIN();
    if (n < 0) {
        gl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    size_t size = list_id_size(type);
    if (!size) {
        gl_error(ctx, GL_INVALID_ENUM);
        return;
    }
    if (!lists)
        return;
    const uint8_t *p = lists;
    for (GLsizei i = 0; i < n; i++, p += size) {
        GLuint offset;
        switch (type) {
        case GL_BYTE:
            offset = (GLuint)(GLint)*(const int8_t *)p;
            break;
        case GL_UNSIGNED_BYTE:
            offset = *p;
            break;
        case GL_SHORT: {
            int16_t v;
            memcpy(&v, p, 2);
            offset = (GLuint)(GLint)v;
            break;
        }
        case GL_UNSIGNED_SHORT: {
            uint16_t v;
            memcpy(&v, p, 2);
            offset = v;
            break;
        }
        case GL_INT:
        case GL_UNSIGNED_INT: {
            memcpy(&offset, p, 4);
            break;
        }
        case GL_FLOAT: {
            float v;
            memcpy(&v, p, 4);
            offset = (GLuint)(GLint)v;
            break;
        }
        default: {
            /* two, three and four bytes, the first one the most significant. */
            offset = 0;
            for (size_t k = 0; k < size; k++)
                offset = (offset << 8) | p[k];
            break;
        }
        }
        GLuint name = ctx->dl.base + offset;
        if (name)
            call_list(ctx, name);
    }
}

/* ---------------------------------------------------------------- the glyphs of a font */

/* Raster fonts have no outlines. Draw a row of cells into a bottom-up
 * monochrome bitmap so each list can read its columns directly. */
static BOOL raster_lists(GlContext *ctx, HDC dc, DWORD first, DWORD count,
                         DWORD base)
{
  struct {
    TEXTMETRICW tm;
    DWORD diff[2];
  } metrics;
  TEXTMETRICW *tm = &metrics.tm;
  if (!NtGdiGetTextMetricsW(dc, tm, sizeof(metrics)) ||
      (tm->tmPitchAndFamily & TMPF_VECTOR))
    return FALSE;

  enum { CELLS = 64 };
  int64_t cell = (int64_t)tm->tmMaxCharWidth + tm->tmOverhang;
  if (cell <= 0 || cell > 32768 || tm->tmHeight <= 0)
    return FALSE;
  DWORD batch = count < CELLS ? count : CELLS;
  if (batch * cell > 32768)
    batch = (DWORD)(32768 / cell);
  LONG width = (LONG)(cell * batch);
  struct {
    BITMAPINFOHEADER header;
    RGBQUAD colors[2];
  } info = {
    {sizeof(BITMAPINFOHEADER), width, tm->tmHeight, 1, 1, BI_RGB},
    {{255, 255, 255}, {0, 0, 0}}
  };
  HDC mem = NtGdiCreateCompatibleDC(dc);
  if (!mem)
    return FALSE;
  HFONT font = NtGdiGetDCObject(dc, OBJ_FONT);
  void *bits = nullptr;
  HBITMAP image = NtGdiCreateDIBSection(
    mem, nullptr, 0, (BITMAPINFO *)&info, DIB_RGB_COLORS,
    sizeof(info), 0, 0, &bits
  );
  BOOL ok = image && bits && NtGdiSelectBitmap(mem, image) &&
            NtGdiSelectFont(mem, font);
  ctx->unpack_alignment = 4;
  ctx->unpack_row_length = width;
  SIZE_T stride = (SIZE_T)((width + 31) / 32) * 4;
  SIZE_T bytes = stride * (SIZE_T)tm->tmHeight;
  for (DWORD i = 0; ok && i < count; i += batch) {
    memset(bits, 0, bytes);
    WCHAR text[CELLS];
    WORD glyphs[CELLS];
    INT dx[CELLS], advances[CELLS];
    DWORD n = count - i < batch ? count - i : batch;
    for (DWORD j = 0; j < n; j++) {
      text[j] = (WCHAR)(first + i + j);
      dx[j] = (INT)cell;
    }
    if (NtGdiGetGlyphIndicesW(mem, text, n, glyphs,
                              GGI_MARK_NONEXISTING_GLYPHS) != n ||
        !NtGdiGetCharWidthW(mem, first + i, n, nullptr, MIME_GCW_INT,
                            advances)) {
      ok = FALSE;
      break;
    }
    for (DWORD j = 0; j < n; j++) {
      if (glyphs[j] == 0xffff)
        text[j] = ' ';
    }
    if (!NtGdiExtTextOutW(mem, 0, 0, 0, nullptr, text, n, dx, 0)) {
      ok = FALSE;
      break;
    }
    for (DWORD j = 0; j < n; j++) {
      glNewList(base + i + j, GL_COMPILE);
      if (!ctx->dl.mode) {
        ok = FALSE;
        break;
      }
      if (glyphs[j] != 0xffff) {
        ctx->unpack_skip_pixels = (GLint)(j * cell);
        gl_dl_custom_glBitmap(ctx, (GLsizei)cell, tm->tmHeight, 0,
                              (GLfloat)tm->tmDescent, (GLfloat)advances[j],
                              0, bits);
      }
      glEndList();
    }
  }

  NtGdiDeleteObjectApp(mem);
  if (image)
    NtGdiDeleteObjectApp(image);
  return ok;
}

/* The rows of an outline glyph start at the top. OpenGL starts at the bottom. */
BOOL gl_dl_font_bitmaps(GlContext *ctx, HDC dc, DWORD first, DWORD count, DWORD list_base)
{
    if (ctx->dl.mode || ctx->ff.in_begin || !dc || !count || first > 0xFFFF || count > 0x10000 - first)
        return FALSE;
    GLint saved[8] = {ctx->unpack_alignment, ctx->unpack_row_length, ctx->unpack_skip_rows, ctx->unpack_skip_pixels,
                      ctx->unpack_image_height, ctx->unpack_skip_images, (GLint)ctx->pixel_unpack,
                      ctx->unpack_lsb_first | (ctx->unpack_swap_bytes << 1)};
    ctx->unpack_alignment = 1;
    ctx->unpack_row_length = ctx->unpack_skip_rows = ctx->unpack_skip_pixels = 0;
    ctx->unpack_image_height = ctx->unpack_skip_images = 0;
    ctx->pixel_unpack = 0;
    ctx->unpack_lsb_first = ctx->unpack_swap_bytes = FALSE;
    static const MAT2 identity = {{0, 1}, {0, 0}, {0, 0}, {0, 1}};
    BOOL ok = TRUE;
    for (DWORD i = 0; i < count && ok; i++) {
        GLYPHMETRICS gm;
        memset(&gm, 0, sizeof(gm));
        ULONG size = NtGdiGetGlyphOutline(dc, (WCHAR)(first + i), GGO_BITMAP, &gm, 0, nullptr, (LPMAT2)&identity, FALSE);
        if (size == GDI_ERROR) {
          ok = i == 0 && raster_lists(ctx, dc, first, count, list_base);
          break;
        }
        uint8_t *rows = nullptr, *flipped = nullptr;
        UINT w = gm.gmBlackBoxX, h = gm.gmBlackBoxY;
        if (size && w && h) {
            rows = gl_alloc(size);
            flipped = gl_alloc(((size_t)w + 7) / 8 * h);
            if (!rows || !flipped || NtGdiGetGlyphOutline(dc, (WCHAR)(first + i), GGO_BITMAP, &gm, size, rows,
                                                           (LPMAT2)&identity, FALSE) == GDI_ERROR) {
                ok = FALSE;
            } else {
                size_t stride = (size / h), row_bytes = ((size_t)w + 7) / 8;
                for (UINT r = 0; r < h; r++)
                    memcpy(flipped + r * row_bytes, rows + (size_t)(h - 1 - r) * stride, row_bytes);
            }
        }
        if (ok) {
            glNewList(list_base + i, GL_COMPILE);
            if (flipped)
                gl_dl_custom_glBitmap(ctx, (GLsizei)w, (GLsizei)h, (GLfloat)-gm.gmptGlyphOrigin.x,
                                      (GLfloat)((int)h - gm.gmptGlyphOrigin.y), (GLfloat)gm.gmCellIncX,
                                      (GLfloat)gm.gmCellIncY, flipped);
            else
                gl_dl_custom_glBitmap(ctx, 0, 0, 0, 0, (GLfloat)gm.gmCellIncX, (GLfloat)gm.gmCellIncY, nullptr);
            glEndList();
        }
        gl_free(rows);
        gl_free(flipped);
    }
    ctx->unpack_alignment = saved[0];
    ctx->unpack_row_length = saved[1];
    ctx->unpack_skip_rows = saved[2];
    ctx->unpack_skip_pixels = saved[3];
    ctx->unpack_image_height = saved[4];
    ctx->unpack_skip_images = saved[5];
    ctx->pixel_unpack = (GLuint)saved[6];
    ctx->unpack_lsb_first = saved[7] & 1;
    ctx->unpack_swap_bytes = (saved[7] & 2) != 0;
    return ok;
}

#ifndef WGL_FONT_LINES
#define WGL_FONT_LINES 0
#define WGL_FONT_POLYGONS 1
#endif

typedef struct FontPt {
  float x, y;
} FontPt;

typedef struct FontContour {
  FontPt *pts;
  uint32_t count, cap;
  int depth;
  float area;
} FontContour;

typedef struct FontMesh {
  FontContour *contours;
  uint32_t count, cap;
} FontMesh;

static float dl_sqrtf(float x)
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

static inline float fx_to_f(FIXED f, float scale)
{
  return ((float)f.value + (float)f.fract * (1.0f / 65536.0f)) * scale;
}

static BOOL contour_push(FontContour *c, float x, float y)
{
  if (c->count > 0) {
    float dx = x - c->pts[c->count - 1].x;
    float dy = y - c->pts[c->count - 1].y;
    if (dx * dx + dy * dy < 1e-12f)
      return TRUE;
  }

  if (c->count == c->cap) {
    uint32_t cap = c->cap ? c->cap * 2 : 32;
    FontPt *p = gl_realloc(c->pts, (SIZE_T)cap * sizeof(FontPt));
    if (!p)
      return FALSE;
    c->pts = p;
    c->cap = cap;
  }

  c->pts[c->count].x = x;
  c->pts[c->count].y = y;
  c->count++;
  return TRUE;
}

static BOOL contour_quad(FontContour *c, FontPt a, FontPt b, FontPt p,
                         float dev)
{
  float dx = 0.25f * (a.x - 2.0f * b.x + p.x);
  float dy = 0.25f * (a.y - 2.0f * b.y + p.y);
  float dist = dl_sqrtf(dx * dx + dy * dy);
  int steps = 1;
  if (dist > dev) {
    float r = dl_sqrtf(dist / dev);
    steps = (int)r + 1;
    if (steps > 16)
      steps = 16;
  }

  for (int s = 1; s <= steps; s++) {
    float t = (float)s / (float)steps;
    float u = 1.0f - t;
    float x = u * u * a.x + 2.0f * u * t * b.x + t * t * p.x;
    float y = u * u * a.y + 2.0f * u * t * b.y + t * t * p.y;
    if (!contour_push(c, x, y))
      return FALSE;
  }

  return TRUE;
}

static BOOL contour_cubic(FontContour *c, FontPt p0, FontPt p1, FontPt p2,
                          FontPt p3, float dev)
{
  float dx1 = p1.x - (p0.x + (p3.x - p0.x) * (1.0f / 3.0f));
  float dy1 = p1.y - (p0.y + (p3.y - p0.y) * (1.0f / 3.0f));
  float dx2 = p2.x - (p0.x + (p3.x - p0.x) * (2.0f / 3.0f));
  float dy2 = p2.y - (p0.y + (p3.y - p0.y) * (2.0f / 3.0f));
  float d1 = dl_sqrtf(dx1 * dx1 + dy1 * dy1);
  float d2 = dl_sqrtf(dx2 * dx2 + dy2 * dy2);
  float dist = d1 > d2 ? d1 : d2;
  int steps = 1;
  if (dist > dev) {
    float r = dl_sqrtf(dist / dev);
    steps = (int)r + 1;
    if (steps > 16)
      steps = 16;
  }

  for (int s = 1; s <= steps; s++) {
    float t = (float)s / (float)steps;
    float u = 1.0f - t;
    float x = u * u * u * p0.x + 3.0f * u * u * t * p1.x +
              3.0f * u * t * t * p2.x + t * t * t * p3.x;
    float y = u * u * u * p0.y + 3.0f * u * u * t * p1.y +
              3.0f * u * t * t * p2.y + t * t * t * p3.y;
    if (!contour_push(c, x, y))
      return FALSE;
  }

  return TRUE;
}

static void font_mesh_free(FontMesh *m)
{
  for (uint32_t i = 0; i < m->count; i++)
    gl_free(m->contours[i].pts);
  gl_free(m->contours);
  memset(m, 0, sizeof(*m));
}

static float contour_area(const FontPt *pts, uint32_t n)
{
  float a = 0.0f;
  for (uint32_t i = 0; i < n; i++) {
    uint32_t j = (i + 1) % n;
    a += pts[i].x * pts[j].y - pts[j].x * pts[i].y;
  }
  return 0.5f * a;
}

static void contour_reverse(FontContour *c)
{
  for (uint32_t i = 0; i < c->count / 2; i++) {
    FontPt t = c->pts[i];
    c->pts[i] = c->pts[c->count - 1 - i];
    c->pts[c->count - 1 - i] = t;
  }
  c->area = -c->area;
}

static BOOL point_in_poly(FontPt pt, const FontPt *poly, uint32_t n)
{
  BOOL inside = FALSE;
  for (uint32_t i = 0, j = n - 1; i < n; j = i++) {
    float yi = poly[i].y, yj = poly[j].y;
    if ((yi > pt.y) != (yj > pt.y)) {
      float xi = poly[i].x, xj = poly[j].x;
      float x = xi + (pt.y - yi) * (xj - xi) / (yj - yi);
      if (pt.x < x)
        inside = !inside;
    }
  }
  return inside;
}

static BOOL extract_contours(const uint8_t *buf, ULONG bytes, float scale,
                             float dev, FontMesh *mesh)
{
  ULONG pos = 0;
  while (pos + sizeof(TTPOLYGONHEADER) <= bytes) {
    const TTPOLYGONHEADER *hdr = (const TTPOLYGONHEADER *)(buf + pos);
    if (hdr->cb < sizeof(TTPOLYGONHEADER) || pos + hdr->cb > bytes)
      break;

    if (hdr->dwType == TT_POLYGON_TYPE) {
      if (mesh->count == mesh->cap) {
        uint32_t cap = mesh->cap ? mesh->cap * 2 : 8;
        FontContour *arr = gl_realloc(mesh->contours,
                                      (SIZE_T)cap * sizeof(FontContour));
        if (!arr)
          return FALSE;
        mesh->contours = arr;
        mesh->cap = cap;
      }

      FontContour *c = &mesh->contours[mesh->count];
      memset(c, 0, sizeof(*c));
      FontPt cur = {fx_to_f(hdr->pfxStart.x, scale),
                    fx_to_f(hdr->pfxStart.y, scale)};
      if (!contour_push(c, cur.x, cur.y))
        return FALSE;

      ULONG sub = sizeof(TTPOLYGONHEADER);
      while (sub + offsetof(TTPOLYCURVE, apfx) <= hdr->cb) {
        const TTPOLYCURVE *pc = (const TTPOLYCURVE *)(buf + pos + sub);
        ULONG rec = (ULONG)offsetof(TTPOLYCURVE, apfx) +
                    (ULONG)pc->cpfx * (ULONG)sizeof(POINTFX);
        if (sub + rec > hdr->cb)
          break;

        if (pc->wType == TT_PRIM_LINE) {
          for (WORD k = 0; k < pc->cpfx; k++) {
            cur.x = fx_to_f(pc->apfx[k].x, scale);
            cur.y = fx_to_f(pc->apfx[k].y, scale);
            if (!contour_push(c, cur.x, cur.y)) {
              gl_free(c->pts);
              return FALSE;
            }
          }
        }
        else if (pc->wType == TT_PRIM_QSPLINE && pc->cpfx >= 2) {
          for (WORD k = 0; k + 1 < pc->cpfx; k++) {
            FontPt b = {fx_to_f(pc->apfx[k].x, scale),
                        fx_to_f(pc->apfx[k].y, scale)};
            FontPt next = {fx_to_f(pc->apfx[k + 1].x, scale),
                           fx_to_f(pc->apfx[k + 1].y, scale)};
            FontPt end = (k + 2 == pc->cpfx)
                           ? next
                           : (FontPt){0.5f * (b.x + next.x),
                                      0.5f * (b.y + next.y)};
            if (!contour_quad(c, cur, b, end, dev)) {
              gl_free(c->pts);
              return FALSE;
            }
            cur = end;
          }
        }
        else if (pc->wType == TT_PRIM_CSPLINE && pc->cpfx >= 3) {
          for (WORD k = 0; k + 2 < pc->cpfx; k += 3) {
            FontPt p1 = {fx_to_f(pc->apfx[k].x, scale),
                         fx_to_f(pc->apfx[k].y, scale)};
            FontPt p2 = {fx_to_f(pc->apfx[k + 1].x, scale),
                         fx_to_f(pc->apfx[k + 1].y, scale)};
            FontPt p3 = {fx_to_f(pc->apfx[k + 2].x, scale),
                         fx_to_f(pc->apfx[k + 2].y, scale)};
            if (!contour_cubic(c, cur, p1, p2, p3, dev)) {
              gl_free(c->pts);
              return FALSE;
            }
            cur = p3;
          }
        }

        sub += rec;
      }

      if (c->count > 1) {
        float dx = c->pts[c->count - 1].x - c->pts[0].x;
        float dy = c->pts[c->count - 1].y - c->pts[0].y;
        if (dx * dx + dy * dy < 1e-12f)
          c->count--;
      }

      if (c->count >= 3) {
        c->area = contour_area(c->pts, c->count);
        mesh->count++;
      }
      else {
        gl_free(c->pts);
      }
    }

    pos += hdr->cb;
  }

  for (uint32_t i = 0; i < mesh->count; i++) {
    int depth = 0;
    FontPt p = mesh->contours[i].pts[0];
    for (uint32_t j = 0; j < mesh->count; j++) {
      if (i != j && point_in_poly(p, mesh->contours[j].pts,
                                  mesh->contours[j].count))
        depth++;
    }
    mesh->contours[i].depth = depth;
    BOOL want_ccw = (depth & 1) == 0;
    if ((want_ccw && mesh->contours[i].area < 0.0f) ||
        (!want_ccw && mesh->contours[i].area > 0.0f))
      contour_reverse(&mesh->contours[i]);
  }

  return TRUE;
}

static inline float cross2(FontPt a, FontPt b, FontPt c)
{
  return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

static BOOL pt_in_tri(FontPt p, FontPt a, FontPt b, FontPt c)
{
  float c1 = cross2(a, b, p);
  float c2 = cross2(b, c, p);
  float c3 = cross2(c, a, p);
  return c1 >= -1e-7f && c2 >= -1e-7f && c3 >= -1e-7f;
}

static uint32_t find_bridge_vertex(const FontPt *outer, uint32_t n, FontPt m)
{
  float best_x = 1e30f;
  uint32_t best_edge = 0;
  BOOL found_edge = FALSE;

  for (uint32_t i = 0; i < n; i++) {
    FontPt a = outer[i];
    FontPt b = outer[(i + 1) % n];
    if ((a.y > m.y) == (b.y > m.y))
      continue;
    float x = a.x + (m.y - a.y) * (b.x - a.x) / (b.y - a.y);
    if (x >= m.x - 1e-6f && x < best_x) {
      best_x = x;
      best_edge = i;
      found_edge = TRUE;
    }
  }

  if (!found_edge) {
    float best_d = 1e30f;
    uint32_t best_v = 0;
    for (uint32_t i = 0; i < n; i++) {
      float dx = outer[i].x - m.x;
      float dy = outer[i].y - m.y;
      float d = dx * dx + dy * dy;
      if (d < best_d) {
        best_d = d;
        best_v = i;
      }
    }
    return best_v;
  }

  uint32_t i0 = best_edge;
  uint32_t i1 = (best_edge + 1) % n;
  uint32_t cand = outer[i0].x >= outer[i1].x ? i0 : i1;
  FontPt p = outer[cand];
  FontPt hit = {best_x, m.y};
  if (p.x == hit.x && p.y == hit.y)
    return cand;

  uint32_t best_v = cand;
  float best_slope = 1e30f;
  for (uint32_t i = 0; i < n; i++) {
    if (i == cand)
      continue;
    FontPt prev = outer[(i + n - 1) % n];
    FontPt curr = outer[i];
    FontPt next = outer[(i + 1) % n];
    if (cross2(prev, curr, next) >= 0.0f)
      continue;
    if (curr.x < m.x - 1e-6f)
      continue;
    BOOL in_t = p.y >= m.y ? pt_in_tri(curr, m, hit, p) :
                             pt_in_tri(curr, m, p, hit);
    if (!in_t)
      continue;
    float dx = curr.x - m.x;
    float dy = curr.y - m.y;
    if (dy < 0.0f)
      dy = -dy;
    float slope = dx > 1e-7f ? dy / dx : 1e20f;
    if (slope < best_slope) {
      best_slope = slope;
      best_v = i;
    }
  }

  return best_v;
}

typedef struct FontTri {
  FontPt v[3];
} FontTri;

typedef struct FontTriBuf {
  FontTri *tris;
  uint32_t count, cap;
} FontTriBuf;

static BOOL tri_push(FontTriBuf *tb, FontPt a, FontPt b, FontPt c)
{
  if (tb->count == tb->cap) {
    uint32_t cap = tb->cap ? tb->cap * 2 : 64;
    FontTri *t = gl_realloc(tb->tris, (SIZE_T)cap * sizeof(FontTri));
    if (!t)
      return FALSE;
    tb->tris = t;
    tb->cap = cap;
  }

  tb->tris[tb->count].v[0] = a;
  tb->tris[tb->count].v[1] = b;
  tb->tris[tb->count].v[2] = c;
  tb->count++;
  return TRUE;
}

static BOOL triangulate_poly(const FontPt *pts, uint32_t n, FontTriBuf *tb)
{
  if (n < 3)
    return TRUE;

  uint32_t *idx = gl_alloc((SIZE_T)n * sizeof(uint32_t));
  if (!idx)
    return FALSE;
  for (uint32_t i = 0; i < n; i++)
    idx[i] = i;

  uint32_t rem = n;
  BOOL ok = TRUE;
  while (rem > 3 && ok) {
    BOOL clipped = FALSE;
    for (uint32_t i = 0; i < rem; i++) {
      uint32_t pi = idx[(i + rem - 1) % rem];
      uint32_t ci = idx[i];
      uint32_t ni = idx[(i + 1) % rem];
      FontPt a = pts[pi], b = pts[ci], c = pts[ni];
      if (cross2(a, b, c) <= 1e-8f)
        continue;

      BOOL has_inside = FALSE;
      for (uint32_t k = 0; k < rem; k++) {
        uint32_t ki = idx[k];
        if (ki == pi || ki == ci || ki == ni)
          continue;
        FontPt p = pts[ki];
        if ((p.x == a.x && p.y == a.y) || (p.x == b.x && p.y == b.y) ||
            (p.x == c.x && p.y == c.y))
          continue;
        if (pt_in_tri(p, a, b, c)) {
          has_inside = TRUE;
          break;
        }
      }

      if (!has_inside) {
        ok = tri_push(tb, a, b, c);
        memmove(&idx[i], &idx[i + 1], (SIZE_T)(rem - i - 1) * sizeof(uint32_t));
        rem--;
        clipped = TRUE;
        break;
      }
    }

    if (!clipped) {
      uint32_t best = 0;
      float best_c = -1e30f;
      for (uint32_t i = 0; i < rem; i++) {
        FontPt a = pts[idx[(i + rem - 1) % rem]];
        FontPt b = pts[idx[i]];
        FontPt c = pts[idx[(i + 1) % rem]];
        float cr = cross2(a, b, c);
        if (cr > best_c) {
          best_c = cr;
          best = i;
        }
      }
      FontPt a = pts[idx[(best + rem - 1) % rem]];
      FontPt b = pts[idx[best]];
      FontPt c = pts[idx[(best + 1) % rem]];
      if (best_c > 1e-10f)
        ok = tri_push(tb, a, b, c);
      memmove(&idx[best], &idx[best + 1],
              (SIZE_T)(rem - best - 1) * sizeof(uint32_t));
      rem--;
    }
  }

  if (ok && rem == 3) {
    FontPt a = pts[idx[0]], b = pts[idx[1]], c = pts[idx[2]];
    if (cross2(a, b, c) > 1e-10f)
      ok = tri_push(tb, a, b, c);
  }

  gl_free(idx);
  return ok;
}

static BOOL triangulate_mesh(const FontMesh *mesh, FontTriBuf *tb)
{
  for (uint32_t oi = 0; oi < mesh->count; oi++) {
    const FontContour *outer = &mesh->contours[oi];
    if (outer->depth & 1)
      continue;

    uint32_t holes[64];
    uint32_t hcount = 0;
    for (uint32_t hi = 0; hi < mesh->count && hcount < 64; hi++) {
      const FontContour *hc = &mesh->contours[hi];
      if (hc->depth != outer->depth + 1)
        continue;
      if (point_in_poly(hc->pts[0], outer->pts, outer->count))
        holes[hcount++] = hi;
    }

    uint32_t hmax[64];
    for (uint32_t h = 0; h < hcount; h++) {
      const FontContour *hc = &mesh->contours[holes[h]];
      uint32_t best = 0;
      for (uint32_t k = 1; k < hc->count; k++)
        if (hc->pts[k].x > hc->pts[best].x)
          best = k;
      hmax[h] = best;
    }

    for (uint32_t a = 0; a < hcount; a++) {
      for (uint32_t b = a + 1; b < hcount; b++) {
        float xa = mesh->contours[holes[a]].pts[hmax[a]].x;
        float xb = mesh->contours[holes[b]].pts[hmax[b]].x;
        if (xb > xa) {
          uint32_t t = holes[a];
          holes[a] = holes[b];
          holes[b] = t;
          t = hmax[a];
          hmax[a] = hmax[b];
          hmax[b] = t;
        }
      }
    }

    uint32_t poly_n = outer->count;
    uint32_t total_n = poly_n;
    for (uint32_t h = 0; h < hcount; h++)
      total_n += mesh->contours[holes[h]].count + 2;

    FontPt *poly = gl_alloc((SIZE_T)total_n * sizeof(FontPt));
    if (!poly)
      return FALSE;
    memcpy(poly, outer->pts, (SIZE_T)poly_n * sizeof(FontPt));

    for (uint32_t h = 0; h < hcount; h++) {
      const FontContour *hc = &mesh->contours[holes[h]];
      uint32_t mi = hmax[h];
      uint32_t vi = find_bridge_vertex(poly, poly_n, hc->pts[mi]);
      uint32_t add = hc->count + 2;
      memmove(&poly[vi + 1 + add], &poly[vi + 1],
              (SIZE_T)(poly_n - vi - 1) * sizeof(FontPt));
      uint32_t w = vi + 1;
      for (uint32_t k = 0; k < hc->count; k++)
        poly[w++] = hc->pts[(mi + k) % hc->count];
      poly[w++] = hc->pts[mi];
      poly[w++] = poly[vi];
      poly_n += add;
    }

    BOOL ok = triangulate_poly(poly, poly_n, tb);
    gl_free(poly);
    if (!ok)
      return FALSE;
  }

  return TRUE;
}

static void dl_record_translate(GlContext *ctx, GLfloat x, GLfloat y,
                                GLfloat z)
{
  uint8_t *p = gl_dl_emit(ctx, GL_DL_OP_TRANSLATE, 24);
  if (p) {
    gl_dl_put_f(p, 0, x);
    gl_dl_put_f(p, 1, y);
    gl_dl_put_f(p, 2, z);
  }
}

static void emit_glyph_lines(GlContext *ctx, const FontMesh *mesh,
                             FLOAT extrusion)
{
  for (uint32_t ci = 0; ci < mesh->count; ci++) {
    const FontContour *c = &mesh->contours[ci];
    if (c->count < 2)
      continue;

    gl_dl_custom_glBegin(ctx, GL_LINE_LOOP);
    for (uint32_t i = 0; i < c->count; i++)
      gl_dl_vertex(ctx, c->pts[i].x, c->pts[i].y, 0.0f, 1.0f);
    gl_dl_custom_glEnd(ctx);

    if (extrusion > 0.0f) {
      gl_dl_custom_glBegin(ctx, GL_LINE_LOOP);
      for (uint32_t i = 0; i < c->count; i++)
        gl_dl_vertex(ctx, c->pts[i].x, c->pts[i].y, -extrusion, 1.0f);
      gl_dl_custom_glEnd(ctx);

      gl_dl_custom_glBegin(ctx, GL_LINES);
      for (uint32_t i = 0; i < c->count; i++) {
        gl_dl_vertex(ctx, c->pts[i].x, c->pts[i].y, 0.0f, 1.0f);
        gl_dl_vertex(ctx, c->pts[i].x, c->pts[i].y, -extrusion, 1.0f);
      }
      gl_dl_custom_glEnd(ctx);
    }
  }
}

static BOOL emit_glyph_polygons(GlContext *ctx, const FontMesh *mesh,
                                FLOAT extrusion)
{
  FontTriBuf tb = {};
  if (!triangulate_mesh(mesh, &tb)) {
    gl_free(tb.tris);
    return FALSE;
  }

  if (tb.count > 0) {
    gl_dl_custom_glBegin(ctx, GL_TRIANGLES);
    gl_dl_normal(ctx, 0.0f, 0.0f, 1.0f);
    for (uint32_t i = 0; i < tb.count; i++) {
      for (int k = 0; k < 3; k++)
        gl_dl_vertex(ctx, tb.tris[i].v[k].x, tb.tris[i].v[k].y, 0.0f, 1.0f);
    }

    if (extrusion > 0.0f) {
      gl_dl_normal(ctx, 0.0f, 0.0f, -1.0f);
      for (uint32_t i = 0; i < tb.count; i++) {
        gl_dl_vertex(ctx, tb.tris[i].v[0].x, tb.tris[i].v[0].y,
                     -extrusion, 1.0f);
        gl_dl_vertex(ctx, tb.tris[i].v[2].x, tb.tris[i].v[2].y,
                     -extrusion, 1.0f);
        gl_dl_vertex(ctx, tb.tris[i].v[1].x, tb.tris[i].v[1].y,
                     -extrusion, 1.0f);
      }

      for (uint32_t ci = 0; ci < mesh->count; ci++) {
        const FontContour *c = &mesh->contours[ci];
        for (uint32_t i = 0; i < c->count; i++) {
          FontPt p0 = c->pts[i];
          FontPt p1 = c->pts[(i + 1) % c->count];
          float dx = p1.x - p0.x;
          float dy = p1.y - p0.y;
          float len = dl_sqrtf(dx * dx + dy * dy);
          if (len < 1e-7f)
            continue;
          float nx = dy / len;
          float ny = -dx / len;
          gl_dl_normal(ctx, nx, ny, 0.0f);
          gl_dl_vertex(ctx, p0.x, p0.y, 0.0f, 1.0f);
          gl_dl_vertex(ctx, p0.x, p0.y, -extrusion, 1.0f);
          gl_dl_vertex(ctx, p1.x, p1.y, -extrusion, 1.0f);
          gl_dl_vertex(ctx, p0.x, p0.y, 0.0f, 1.0f);
          gl_dl_vertex(ctx, p1.x, p1.y, -extrusion, 1.0f);
          gl_dl_vertex(ctx, p1.x, p1.y, 0.0f, 1.0f);
        }
      }
    }

    gl_dl_custom_glEnd(ctx);
  }

  gl_free(tb.tris);
  return TRUE;
}

BOOL gl_dl_font_outlines(GlContext *ctx, HDC dc, DWORD first, DWORD count,
                         DWORD list_base, FLOAT deviation, FLOAT extrusion,
                         int format, LPGLYPHMETRICSFLOAT metrics, BOOL ansi)
{
  if (ctx->dl.mode || ctx->ff.in_begin || !dc)
    return FALSE;
  if (format != WGL_FONT_LINES && format != WGL_FONT_POLYGONS)
    return FALSE;
  if (extrusion < 0.0f)
    return FALSE;
  if (!count)
    return TRUE;
  if (first > 0xFFFF || count > 0x10000 - first)
    return FALSE;

  struct {
    TEXTMETRICW tm;
    DWORD diff[2];
  } tm_buf;
  memset(&tm_buf, 0, sizeof(tm_buf));
  if (!NtGdiGetTextMetricsW(dc, &tm_buf.tm, sizeof(tm_buf)))
    return FALSE;

  LONG em = tm_buf.tm.tmHeight - tm_buf.tm.tmInternalLeading;
  if (em <= 0)
    em = tm_buf.tm.tmHeight;
  if (em <= 0)
    return FALSE;

  float scale = 1.0f / (float)em;
  float dev = deviation > 0.0f ? deviation : scale;
  if (dev < 0.0005f)
    dev = 0.0005f;

  static const MAT2 identity = {{0, 1}, {0, 0}, {0, 0}, {0, 1}};
  uint8_t *buf = nullptr;
  ULONG buf_cap = 0;
  BOOL ok = TRUE;

  for (DWORD i = 0; i < count && ok; i++) {
    WCHAR ch = (WCHAR)(first + i);
    if (ansi && (first + i) <= 0xFF) {
      CHAR c8 = (CHAR)(first + i);
      WCHAR wide = 0;
      ULONG written = 0;
      if (NT_SUCCESS(RtlMultiByteToUnicodeN(&wide, sizeof(wide), &written,
                                            &c8, 1)) &&
          written == sizeof(wide))
        ch = wide;
    }

    GLYPHMETRICS gm;
    memset(&gm, 0, sizeof(gm));
    ULONG size = NtGdiGetGlyphOutline(dc, ch, GGO_NATIVE, &gm, 0, nullptr,
                                      (LPMAT2)&identity, FALSE);
    if (size == GDI_ERROR) {
      ok = FALSE;
      break;
    }

    if (size > buf_cap) {
      uint8_t *nb = gl_realloc(buf, size);
      if (!nb) {
        ok = FALSE;
        break;
      }
      buf = nb;
      buf_cap = size;
    }

    if (size > 0 &&
        NtGdiGetGlyphOutline(dc, ch, GGO_NATIVE, &gm, size, buf,
                             (LPMAT2)&identity, FALSE) == GDI_ERROR) {
      ok = FALSE;
      break;
    }

    FontMesh mesh = {};
    if (size > 0 && !extract_contours(buf, size, scale, dev, &mesh)) {
      font_mesh_free(&mesh);
      ok = FALSE;
      break;
    }

    GLYPHMETRICSFLOAT gmf;
    gmf.gmfBlackBoxX = (float)gm.gmBlackBoxX * scale;
    gmf.gmfBlackBoxY = (float)gm.gmBlackBoxY * scale;
    gmf.gmfptGlyphOrigin.x = (float)gm.gmptGlyphOrigin.x * scale;
    gmf.gmfptGlyphOrigin.y = (float)gm.gmptGlyphOrigin.y * scale;
    gmf.gmfCellIncX = (float)gm.gmCellIncX * scale;
    gmf.gmfCellIncY = (float)gm.gmCellIncY * scale;

    glNewList(list_base + i, GL_COMPILE);
    if (!ctx->dl.mode) {
      font_mesh_free(&mesh);
      ok = FALSE;
      break;
    }

    if (mesh.count > 0) {
      if (format == WGL_FONT_LINES)
        emit_glyph_lines(ctx, &mesh, extrusion);
      else if (!emit_glyph_polygons(ctx, &mesh, extrusion))
        ok = FALSE;
    }

    if (gmf.gmfCellIncX != 0.0f || gmf.gmfCellIncY != 0.0f)
      dl_record_translate(ctx, gmf.gmfCellIncX, gmf.gmfCellIncY, 0.0f);

    glEndList();
    font_mesh_free(&mesh);

    if (ok && metrics)
      metrics[i] = gmf;
  }

  gl_free(buf);
  return ok;
}
