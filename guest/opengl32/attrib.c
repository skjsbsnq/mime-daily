/*
 * glPushAttrib, glPopAttrib and the client variants. a pop writes the groups back one at a time, so state shared by
 * groups is restored in group order. the stacks are 16 deep, as on Windows.
 */
#include "opengl32.h"

#define ATTRIB_DEPTH 16

typedef struct AttribEntry {
    GLbitfield mask;
    struct {
        GLfloat color[4], normal[4], texcoord[4];
        GLfloat extra[FF_UNITS][4];
        GLfloat index;
        GLboolean edge_flag;
    } current;
    GLfloat point_size;
    GLuint list_base;
    GLfloat zoom[2];
    GlRaster raster;
    GLint line_stipple_factor;
    GLushort line_stipple_pattern;
    GLdouble clip_plane[FF_CLIP_PLANES][4];
    GLenum logic_op;
    GLubyte polygon_stipple[128];
    struct {
        GLfloat width;
    } line;
    struct {
        BOOL cull_face, offset_fill, offset_line, offset_point;
        GLenum cull_mode, front_face, mode;
        GLfloat factor, units;
    } polygon;
    struct {
        BOOL lighting, color_material, local_viewer, two_side;
        GLenum shade_model, material_face, material_mode, color_control;
        GLfloat model_ambient[4];
        GlMaterial material[2];
        GlLight lights[FF_LIGHTS];
    } lighting;
    struct {
        BOOL enabled;
        GLenum mode;
        GLfloat density, start, end, color[4];
    } fog;
    struct {
        BOOL test;
        GLenum func;
        GLboolean mask;
        GLdouble clear;
    } depth;
    struct {
        BOOL test;
        GLenum func[2], fail[2], zfail[2], zpass[2];
        GLint ref[2];
        GLuint value_mask[2], write_mask[2];
        GLint clear;
    } stencil;
    struct {
        GLint box[4];
        GLdouble range[2];
    } viewport;
    struct {
        GLenum matrix_mode;
        BOOL normalize, rescale_normal;
    } transform;
    struct {
        BOOL blend, depth, stencil, scissor, cull, offset_fill, offset_line, offset_point, dither, multisample, alpha_to_coverage;
        BOOL lighting, alpha_test, fog, normalize, rescale_normal, color_material;
        BOOL texture_1d[FF_UNITS], texture_2d[FF_UNITS], texture_3d[FF_UNITS], lights[FF_LIGHTS];
        uint8_t clip_mask;
        BOOL stored[FF_STORED_CAPS];
    } enable;
    struct {
        BOOL alpha_test, blend, dither;
        GLenum alpha_func;
        GLfloat alpha_ref;
        GlBlend blend_state, blend_n[MIME_GPU_MAX_COLORS];
        GLfloat blend_color[4];
        GLboolean mask[4], mask_n[MIME_GPU_MAX_COLORS][4];
        GLfloat clear[4];
        GLfloat clear_index;
        GLuint index_mask;
        GLenum draw_buffer;
    } color_buffer;
    struct {
        GLuint units[FF_UNITS][8];
        GLenum env_mode[FF_UNITS];
        GLfloat env_color[FF_UNITS][4];
        GLuint active;
    } texture;
    struct {
        BOOL test;
        GLint box[4];
    } scissor;
} AttribEntry;

typedef struct ClientEntry {
    GLbitfield mask;
    GlVertexArray array;
    GLuint array_buffer;
    GLuint client_unit;
    BOOL unused[4];
    GLint pack[5], unpack[5], pack_alignment, unpack_alignment;
} ClientEntry;

static void save(GlContext *ctx, AttribEntry *e, GLbitfield mask)
{
    GlFixed *f = &ctx->ff;
    e->mask = mask;
    if (mask & GL_CURRENT_BIT) {
        memcpy(e->current.color, f->current[0], 16);
        memcpy(e->current.normal, f->current[1], 16);
        memcpy(e->current.texcoord, f->current[2], 16);
        memcpy(e->current.extra, f->texcoord, sizeof(f->texcoord));
        e->current.index = f->current_index;
        e->current.edge_flag = f->edge_flag;
    }
    e->point_size = ctx->point_size;
    e->list_base = ctx->dl.base;
    memcpy(e->zoom, ctx->raster.zoom, sizeof(e->zoom));
    e->raster = ctx->raster;
    e->line_stipple_factor = f->line_stipple_factor;
    e->line_stipple_pattern = f->line_stipple_pattern;
    memcpy(e->clip_plane, f->clip_plane, sizeof(e->clip_plane));
    e->logic_op = f->logic_op;
    memcpy(e->polygon_stipple, f->polygon_stipple, sizeof(e->polygon_stipple));
    e->line.width = ctx->line_width;
    e->polygon.cull_face = ctx->cull_face;
    e->polygon.offset_fill = ctx->polygon_offset_fill;
    e->polygon.offset_line = ctx->polygon_offset_line;
    e->polygon.offset_point = ctx->polygon_offset_point;
    e->polygon.cull_mode = ctx->cull_mode;
    e->polygon.front_face = ctx->front_face;
    e->polygon.mode = ctx->polygon_mode;
    e->polygon.factor = ctx->offset_factor;
    e->polygon.units = ctx->offset_units;
    e->lighting.lighting = f->lighting;
    e->lighting.color_material = f->color_material;
    e->lighting.local_viewer = f->local_viewer;
    e->lighting.two_side = f->two_side;
    e->lighting.shade_model = f->shade_model;
    e->lighting.material_face = f->color_material_face;
    e->lighting.material_mode = f->color_material_mode;
    e->lighting.color_control = f->color_control;
    memcpy(e->lighting.model_ambient, f->model_ambient, 16);
    memcpy(e->lighting.material, f->material, sizeof(f->material));
    memcpy(e->lighting.lights, f->lights, sizeof(f->lights));
    e->fog.enabled = f->fog;
    e->fog.mode = f->fog_mode;
    e->fog.density = f->fog_density;
    e->fog.start = f->fog_start;
    e->fog.end = f->fog_end;
    memcpy(e->fog.color, f->fog_color, 16);
    e->depth.test = ctx->depth_test;
    e->depth.func = ctx->depth_func;
    e->depth.mask = ctx->depth_mask;
    e->depth.clear = ctx->clear_depth;
    e->stencil.test = ctx->stencil_test;
    memcpy(e->stencil.func, ctx->stencil_func, sizeof(e->stencil.func));
    memcpy(e->stencil.fail, ctx->stencil_fail, sizeof(e->stencil.fail));
    memcpy(e->stencil.zfail, ctx->stencil_zfail, sizeof(e->stencil.zfail));
    memcpy(e->stencil.zpass, ctx->stencil_zpass, sizeof(e->stencil.zpass));
    memcpy(e->stencil.ref, ctx->stencil_ref, sizeof(e->stencil.ref));
    memcpy(e->stencil.value_mask, ctx->stencil_value_mask, sizeof(e->stencil.value_mask));
    memcpy(e->stencil.write_mask, ctx->stencil_write_mask, sizeof(e->stencil.write_mask));
    e->stencil.clear = ctx->clear_stencil;
    memcpy(e->viewport.box, ctx->viewport, sizeof(ctx->viewport));
    memcpy(e->viewport.range, ctx->depth_range, sizeof(ctx->depth_range));
    e->transform.matrix_mode = f->matrix_mode;
    e->transform.normalize = f->normalize;
    e->transform.rescale_normal = f->rescale_normal;
    e->enable.blend = ctx->blend.enabled;
    e->enable.depth = ctx->depth_test;
    e->enable.stencil = ctx->stencil_test;
    e->enable.scissor = ctx->scissor_test;
    e->enable.cull = ctx->cull_face;
    e->enable.offset_fill = ctx->polygon_offset_fill;
    e->enable.offset_line = ctx->polygon_offset_line;
    e->enable.offset_point = ctx->polygon_offset_point;
    e->enable.dither = ctx->dither;
    e->enable.multisample = ctx->multisample;
    e->enable.alpha_to_coverage = ctx->sample_alpha_to_coverage;
    e->enable.lighting = f->lighting;
    e->enable.alpha_test = f->alpha_test;
    e->enable.fog = f->fog;
    e->enable.normalize = f->normalize;
    e->enable.rescale_normal = f->rescale_normal;
    e->enable.color_material = f->color_material;
    memcpy(e->enable.texture_1d, f->texture_1d, sizeof(f->texture_1d));
    memcpy(e->enable.texture_2d, f->texture_2d, sizeof(f->texture_2d));
    memcpy(e->enable.texture_3d, f->texture_3d, sizeof(f->texture_3d));
    for (int i = 0; i < FF_LIGHTS; i++)
        e->enable.lights[i] = f->lights[i].enabled;
    e->enable.clip_mask = f->clip_mask;
    memcpy(e->enable.stored, f->stored, sizeof(f->stored));
    e->color_buffer.alpha_test = f->alpha_test;
    e->color_buffer.blend = ctx->blend.enabled;
    e->color_buffer.dither = ctx->dither;
    e->color_buffer.alpha_func = f->alpha_func;
    e->color_buffer.alpha_ref = f->alpha_ref;
    e->color_buffer.blend_state = ctx->blend;
    memcpy(e->color_buffer.blend_n, ctx->blend_n, sizeof(ctx->blend_n));
    memcpy(e->color_buffer.mask_n, ctx->color_mask_n, sizeof(ctx->color_mask_n));
    memcpy(e->color_buffer.blend_color, ctx->blend_color, 16);
    memcpy(e->color_buffer.mask, ctx->color_mask, sizeof(ctx->color_mask));
    memcpy(e->color_buffer.clear, ctx->clear_color, 16);
    e->color_buffer.clear_index = f->clear_index;
    e->color_buffer.index_mask = f->index_mask;
    e->color_buffer.draw_buffer = ctx->draw_buffer;
    for (int u = 0; u < FF_UNITS; u++) {
        memcpy(e->texture.units[u], ctx->units[u], sizeof(e->texture.units[u]));
        e->texture.env_mode[u] = f->tex_env_mode[u];
        memcpy(e->texture.env_color[u], f->tex_env_color[u], 16);
    }
    e->texture.active = ctx->active_texture;
    e->scissor.test = ctx->scissor_test;
    memcpy(e->scissor.box, ctx->scissor, sizeof(ctx->scissor));
}

static void restore(GlContext *ctx, const AttribEntry *e)
{
    GlFixed *f = &ctx->ff;
    GLbitfield mask = e->mask;
    if (mask & GL_CURRENT_BIT) {
        GLfloat zoom[2] = {ctx->raster.zoom[0], ctx->raster.zoom[1]};
        ctx->raster = e->raster;
        ctx->raster.zoom[0] = zoom[0];
        ctx->raster.zoom[1] = zoom[1];
        memcpy(f->current[0], e->current.color, 16);
        memcpy(f->current[1], e->current.normal, 16);
        memcpy(f->current[2], e->current.texcoord, 16);
        memcpy(f->texcoord, e->current.extra, sizeof(f->texcoord));
        f->current_index = e->current.index;
        f->edge_flag = e->current.edge_flag;
    }
    if (mask & GL_POINT_BIT)
        ctx->point_size = e->point_size;
    if (mask & GL_POLYGON_STIPPLE_BIT) {
        memcpy(f->polygon_stipple, e->polygon_stipple, sizeof(f->polygon_stipple));
        gl_ff_capability(ctx, GL_POLYGON_STIPPLE, gl_ff_stored_in(e->enable.stored, GL_POLYGON_STIPPLE));
    }
    /* the pixel zoom is part of the pixel mode group, which Coin's pixel pictures and FreeCAD's axis letters change. */
    if (mask & GL_PIXEL_MODE_BIT)
        memcpy(ctx->raster.zoom, e->zoom, sizeof(e->zoom));
    if (mask & GL_LINE_BIT) {
        f->line_stipple_factor = e->line_stipple_factor;
        f->line_stipple_pattern = e->line_stipple_pattern;
    }
    if (mask & GL_LIST_BIT)
        ctx->dl.base = e->list_base;
    if (mask & GL_LINE_BIT)
        ctx->line_width = e->line.width;
    if (mask & GL_POLYGON_BIT) {
        ctx->cull_face = e->polygon.cull_face;
        ctx->polygon_offset_fill = e->polygon.offset_fill;
        ctx->polygon_offset_line = e->polygon.offset_line;
        ctx->polygon_offset_point = e->polygon.offset_point;
        ctx->cull_mode = e->polygon.cull_mode;
        ctx->front_face = e->polygon.front_face;
        ctx->polygon_mode = e->polygon.mode;
        ctx->offset_factor = e->polygon.factor;
        ctx->offset_units = e->polygon.units;
    }
    if (mask & GL_LIGHTING_BIT) {
        f->lighting = e->lighting.lighting;
        f->color_material = e->lighting.color_material;
        f->local_viewer = e->lighting.local_viewer;
        f->two_side = e->lighting.two_side;
        f->shade_model = e->lighting.shade_model;
        f->color_material_face = e->lighting.material_face;
        f->color_material_mode = e->lighting.material_mode;
        f->color_control = e->lighting.color_control;
        memcpy(f->model_ambient, e->lighting.model_ambient, 16);
        memcpy(f->material, e->lighting.material, sizeof(f->material));
        memcpy(f->lights, e->lighting.lights, sizeof(f->lights));
    }
    if (mask & GL_FOG_BIT) {
        f->fog = e->fog.enabled;
        f->fog_mode = e->fog.mode;
        f->fog_density = e->fog.density;
        f->fog_start = e->fog.start;
        f->fog_end = e->fog.end;
        memcpy(f->fog_color, e->fog.color, 16);
    }
    if (mask & GL_DEPTH_BUFFER_BIT) {
        ctx->depth_test = e->depth.test;
        ctx->depth_func = e->depth.func;
        ctx->depth_mask = e->depth.mask;
        ctx->clear_depth = e->depth.clear;
    }
    if (mask & GL_STENCIL_BUFFER_BIT) {
        ctx->stencil_test = e->stencil.test;
        memcpy(ctx->stencil_func, e->stencil.func, sizeof(e->stencil.func));
        memcpy(ctx->stencil_fail, e->stencil.fail, sizeof(e->stencil.fail));
        memcpy(ctx->stencil_zfail, e->stencil.zfail, sizeof(e->stencil.zfail));
        memcpy(ctx->stencil_zpass, e->stencil.zpass, sizeof(e->stencil.zpass));
        memcpy(ctx->stencil_ref, e->stencil.ref, sizeof(e->stencil.ref));
        memcpy(ctx->stencil_value_mask, e->stencil.value_mask, sizeof(e->stencil.value_mask));
        memcpy(ctx->stencil_write_mask, e->stencil.write_mask, sizeof(e->stencil.write_mask));
        ctx->clear_stencil = e->stencil.clear;
    }
    if (mask & GL_VIEWPORT_BIT) {
        memcpy(ctx->viewport, e->viewport.box, sizeof(ctx->viewport));
        memcpy(ctx->depth_range, e->viewport.range, sizeof(ctx->depth_range));
    }
    if (mask & GL_TRANSFORM_BIT) {
        memcpy(f->clip_plane, e->clip_plane, sizeof(f->clip_plane));
        f->clip_mask = e->enable.clip_mask;
        f->matrix_mode = e->transform.matrix_mode;
        f->normalize = e->transform.normalize;
        f->rescale_normal = e->transform.rescale_normal;
    }
    if (mask & GL_ENABLE_BIT) {
        ctx->blend.enabled = e->enable.blend;
        ctx->depth_test = e->enable.depth;
        ctx->stencil_test = e->enable.stencil;
        ctx->scissor_test = e->enable.scissor;
        ctx->cull_face = e->enable.cull;
        ctx->polygon_offset_fill = e->enable.offset_fill;
        ctx->polygon_offset_line = e->enable.offset_line;
        ctx->polygon_offset_point = e->enable.offset_point;
        ctx->dither = e->enable.dither;
        ctx->multisample = e->enable.multisample;
        ctx->sample_alpha_to_coverage = e->enable.alpha_to_coverage;
        f->lighting = e->enable.lighting;
        f->alpha_test = e->enable.alpha_test;
        f->fog = e->enable.fog;
        f->normalize = e->enable.normalize;
        f->rescale_normal = e->enable.rescale_normal;
        f->color_material = e->enable.color_material;
        memcpy(f->texture_1d, e->enable.texture_1d, sizeof(f->texture_1d));
        memcpy(f->texture_2d, e->enable.texture_2d, sizeof(f->texture_2d));
        memcpy(f->texture_3d, e->enable.texture_3d, sizeof(f->texture_3d));
        for (int i = 0; i < FF_LIGHTS; i++)
            f->lights[i].enabled = e->enable.lights[i];
        f->clip_mask = e->enable.clip_mask;
        memcpy(f->stored, e->enable.stored, sizeof(f->stored));
    }
    if (mask & GL_COLOR_BUFFER_BIT) {
        f->logic_op = e->logic_op;
        gl_ff_capability(ctx, GL_COLOR_LOGIC_OP, gl_ff_stored_in(e->enable.stored, GL_COLOR_LOGIC_OP));
        gl_ff_capability(ctx, GL_INDEX_LOGIC_OP, gl_ff_stored_in(e->enable.stored, GL_INDEX_LOGIC_OP));
        f->alpha_test = e->color_buffer.alpha_test;
        ctx->dither = e->color_buffer.dither;
        f->alpha_func = e->color_buffer.alpha_func;
        f->alpha_ref = e->color_buffer.alpha_ref;
        ctx->blend = e->color_buffer.blend_state;
        ctx->blend.enabled = e->color_buffer.blend;
        memcpy(ctx->blend_n, e->color_buffer.blend_n, sizeof(ctx->blend_n));
        memcpy(ctx->color_mask_n, e->color_buffer.mask_n, sizeof(ctx->color_mask_n));
        memcpy(ctx->blend_color, e->color_buffer.blend_color, 16);
        memcpy(ctx->color_mask, e->color_buffer.mask, sizeof(ctx->color_mask));
        memcpy(ctx->clear_color, e->color_buffer.clear, 16);
        f->clear_index = e->color_buffer.clear_index;
        f->index_mask = e->color_buffer.index_mask;
        ctx->draw_buffer = e->color_buffer.draw_buffer;
    }
    if (mask & GL_TEXTURE_BIT) {
        for (int u = 0; u < FF_UNITS; u++) {
            memcpy(ctx->units[u], e->texture.units[u], sizeof(ctx->units[u]));
            f->tex_env_mode[u] = e->texture.env_mode[u];
            memcpy(f->tex_env_color[u], e->texture.env_color[u], 16);
        }
        ctx->active_texture = e->texture.active;
    }
    if (mask & GL_SCISSOR_BIT) {
        ctx->scissor_test = e->scissor.test;
        memcpy(ctx->scissor, e->scissor.box, sizeof(ctx->scissor));
    }
    /* what was written has to reach the host. */
    ctx->dirty |= DIRTY_ALL;
    gl_ff_changed_all(f);
}

GLAPI void APIENTRY glPushAttrib(GLbitfield mask)
{
    GL_CONTEXT_OR_RETURN();
    if (ctx->attrib_depth >= ATTRIB_DEPTH) {
        gl_error(ctx, GL_STACK_OVERFLOW);
        return;
    }
    if (!ctx->attrib_stack) {
        ctx->attrib_stack = gl_alloc(sizeof(AttribEntry) * ATTRIB_DEPTH);
        if (!ctx->attrib_stack) {
            gl_error(ctx, GL_OUT_OF_MEMORY);
            return;
        }
    }
    save(ctx, (AttribEntry *)ctx->attrib_stack + ctx->attrib_depth++, mask);
}

GLAPI void APIENTRY glPopAttrib(void)
{
    GL_CONTEXT_OR_RETURN();
    if (ctx->attrib_depth == 0) {
        gl_error(ctx, GL_STACK_UNDERFLOW);
        return;
    }
    restore(ctx, (AttribEntry *)ctx->attrib_stack + --ctx->attrib_depth);
}

GLAPI void APIENTRY glPushClientAttrib(GLbitfield mask)
{
    GL_CONTEXT_OR_RETURN();
    if (ctx->client_attrib_depth >= ATTRIB_DEPTH) {
        gl_error(ctx, GL_STACK_OVERFLOW);
        return;
    }
    if (!ctx->client_attrib_stack) {
        ctx->client_attrib_stack = gl_alloc(sizeof(ClientEntry) * ATTRIB_DEPTH);
        if (!ctx->client_attrib_stack) {
            gl_error(ctx, GL_OUT_OF_MEMORY);
            return;
        }
    }
    ClientEntry *e = (ClientEntry *)ctx->client_attrib_stack + ctx->client_attrib_depth++;
    e->mask = mask;
    e->array = *ctx->vao;
    e->array_buffer = ctx->array_buffer;
    e->client_unit = ctx->ff.client_unit;
    memcpy(e->unused, ctx->ff.unused_arrays, sizeof(e->unused));
    e->pack[0] = ctx->pack_row_length;
    e->pack[1] = ctx->pack_skip_rows;
    e->pack[2] = ctx->pack_skip_pixels;
    e->pack[3] = ctx->pack_image_height;
    e->pack[4] = ctx->pack_skip_images;
    e->unpack[0] = ctx->unpack_row_length;
    e->unpack[1] = ctx->unpack_skip_rows;
    e->unpack[2] = ctx->unpack_skip_pixels;
    e->unpack[3] = ctx->unpack_image_height;
    e->unpack[4] = ctx->unpack_skip_images;
    e->pack_alignment = ctx->pack_alignment;
    e->unpack_alignment = ctx->unpack_alignment;
}

GLAPI void APIENTRY glPopClientAttrib(void)
{
    GL_CONTEXT_OR_RETURN();
    if (ctx->client_attrib_depth == 0) {
        gl_error(ctx, GL_STACK_UNDERFLOW);
        return;
    }
    const ClientEntry *e = (const ClientEntry *)ctx->client_attrib_stack + --ctx->client_attrib_depth;
    if (e->mask & GL_CLIENT_VERTEX_ARRAY_BIT) {
        /* the arrays go back into the bound vertex array object, under its current name. */
        GLuint name = ctx->vao->name;
        *ctx->vao = e->array;
        ctx->vao->name = name;
        ctx->array_buffer = e->array_buffer;
        ctx->ff.client_unit = e->client_unit;
        memcpy(ctx->ff.unused_arrays, e->unused, sizeof(e->unused));
        ctx->dirty |= DIRTY_VERTEX | DIRTY_PIPELINE;
    }
    if (e->mask & GL_CLIENT_PIXEL_STORE_BIT) {
        ctx->pack_row_length = e->pack[0];
        ctx->pack_skip_rows = e->pack[1];
        ctx->pack_skip_pixels = e->pack[2];
        ctx->pack_image_height = e->pack[3];
        ctx->pack_skip_images = e->pack[4];
        ctx->unpack_row_length = e->unpack[0];
        ctx->unpack_skip_rows = e->unpack[1];
        ctx->unpack_skip_pixels = e->unpack[2];
        ctx->unpack_image_height = e->unpack[3];
        ctx->unpack_skip_images = e->unpack[4];
        ctx->pack_alignment = e->pack_alignment;
        ctx->unpack_alignment = e->unpack_alignment;
    }
}
