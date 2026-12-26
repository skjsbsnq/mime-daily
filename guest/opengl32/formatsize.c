#include "opengl32.h"

#define NORMALIZED GL_UNSIGNED_NORMALIZED

typedef struct FormatSize {
    uint16_t internal;
    uint8_t red, green, blue, alpha;
    uint8_t luminance, intensity, depth, stencil, shared;
    uint16_t type;
} FormatSize;

static const FormatSize g_sizes[] = {
    {1, .luminance = 8},
    {2, .luminance = 8, .alpha = 8},
    {3, 8, 8, 8},
    {4, 8, 8, 8, 8},
    {GL_ALPHA, .alpha = 8},
    {GL_ALPHA4, .alpha = 8},
    {GL_ALPHA8, .alpha = 8},
    {GL_ALPHA12, .alpha = 16},
    {GL_ALPHA16, .alpha = 16},
    {GL_LUMINANCE, .luminance = 8},
    {GL_LUMINANCE4, .luminance = 8},
    {GL_LUMINANCE8, .luminance = 8},
    {GL_LUMINANCE12, .luminance = 16},
    {GL_LUMINANCE16, .luminance = 16},
    {GL_LUMINANCE_ALPHA, .luminance = 8, .alpha = 8},
    {GL_LUMINANCE4_ALPHA4, .luminance = 8, .alpha = 8},
    {GL_LUMINANCE6_ALPHA2, .luminance = 8, .alpha = 8},
    {GL_LUMINANCE8_ALPHA8, .luminance = 8, .alpha = 8},
    {GL_LUMINANCE12_ALPHA4, .luminance = 16, .alpha = 16},
    {GL_LUMINANCE12_ALPHA12, .luminance = 16, .alpha = 16},
    {GL_LUMINANCE16_ALPHA16, .luminance = 16, .alpha = 16},
    {GL_INTENSITY, .intensity = 8},
    {GL_INTENSITY4, .intensity = 8},
    {GL_INTENSITY8, .intensity = 8},
    {GL_INTENSITY12, .intensity = 16},
    {GL_INTENSITY16, .intensity = 16},
    {GL_RED, 8},
    {GL_RG, 8, 8},
    {GL_RGB, 8, 8, 8},
    {GL_RGBA, 8, 8, 8, 8},
    {GL_BGRA, 8, 8, 8, 8},
    {GL_BGRA8_EXT, 8, 8, 8, 8},
    {GL_R3_G3_B2, 3, 3, 2},
    {GL_RGB4, 4, 4, 4},
    {GL_RGB5, 5, 5, 5},
    {GL_RGB565, 5, 6, 5},
    {GL_RGB8, 8, 8, 8},
    {GL_RGB10, 10, 10, 10},
    {GL_RGB12, 16, 16, 16},
    {GL_RGB16, 16, 16, 16},
    {GL_RGBA2, 2, 2, 2, 2},
    {GL_RGBA4, 4, 4, 4, 4},
    {GL_RGB5_A1, 5, 5, 5, 1},
    {GL_RGBA8, 8, 8, 8, 8},
    {GL_RGB10_A2, 10, 10, 10, 2},
    {GL_RGBA12, 16, 16, 16, 16},
    {GL_RGBA16, 16, 16, 16, 16},
    {GL_SRGB, 8, 8, 8},
    {GL_SRGB8, 8, 8, 8},
    {GL_SRGB_ALPHA, 8, 8, 8, 8},
    {GL_SRGB8_ALPHA8, 8, 8, 8, 8},
    {GL_R8, 8},
    {GL_RG8, 8, 8},
    {GL_R16, 16},
    {GL_RG16, 16, 16},
    {GL_R8_SNORM, 8, .type = GL_SIGNED_NORMALIZED},
    {GL_RG8_SNORM, 8, 8, .type = GL_SIGNED_NORMALIZED},
    {GL_RGB8_SNORM, 8, 8, 8, .type = GL_SIGNED_NORMALIZED},
    {GL_RGBA8_SNORM, 8, 8, 8, 8, .type = GL_SIGNED_NORMALIZED},
    {GL_R16F, 16, .type = GL_FLOAT},
    {GL_RG16F, 16, 16, .type = GL_FLOAT},
    {GL_RGB16F, 16, 16, 16, .type = GL_FLOAT},
    {GL_RGBA16F, 16, 16, 16, 16, .type = GL_FLOAT},
    {GL_R32F, 32, .type = GL_FLOAT},
    {GL_RG32F, 32, 32, .type = GL_FLOAT},
    {GL_RGB32F, 32, 32, 32, .type = GL_FLOAT},
    {GL_RGBA32F, 32, 32, 32, 32, .type = GL_FLOAT},
    {GL_R11F_G11F_B10F, 11, 11, 10, .type = GL_FLOAT},
    {GL_RGB9_E5, 9, 9, 9, .shared = 5, .type = GL_FLOAT},
    {GL_R8UI, 8, .type = GL_UNSIGNED_INT},
    {GL_R8I, 8, .type = GL_INT},
    {GL_R16UI, 16, .type = GL_UNSIGNED_INT},
    {GL_R16I, 16, .type = GL_INT},
    {GL_R32UI, 32, .type = GL_UNSIGNED_INT},
    {GL_R32I, 32, .type = GL_INT},
    {GL_RG8UI, 8, 8, .type = GL_UNSIGNED_INT},
    {GL_RG8I, 8, 8, .type = GL_INT},
    {GL_RG16UI, 16, 16, .type = GL_UNSIGNED_INT},
    {GL_RG16I, 16, 16, .type = GL_INT},
    {GL_RG32UI, 32, 32, .type = GL_UNSIGNED_INT},
    {GL_RG32I, 32, 32, .type = GL_INT},
    {GL_RGBA8UI, 8, 8, 8, 8, .type = GL_UNSIGNED_INT},
    {GL_RGBA8I, 8, 8, 8, 8, .type = GL_INT},
    {GL_RGBA16UI, 16, 16, 16, 16, .type = GL_UNSIGNED_INT},
    {GL_RGBA16I, 16, 16, 16, 16, .type = GL_INT},
    {GL_RGBA32UI, 32, 32, 32, 32, .type = GL_UNSIGNED_INT},
    {GL_RGBA32I, 32, 32, 32, 32, .type = GL_INT},
    {GL_RGB10_A2UI, 10, 10, 10, 2, .type = GL_UNSIGNED_INT},
    {GL_DEPTH_COMPONENT, .depth = 24},
    {GL_DEPTH_COMPONENT16, .depth = 16},
    {GL_DEPTH_COMPONENT24, .depth = 24},
    {GL_DEPTH_COMPONENT32, .depth = 32},
    {GL_DEPTH_COMPONENT32F, .depth = 32, .type = GL_FLOAT},
    {GL_DEPTH_STENCIL, .depth = 24, .stencil = 8},
    {GL_DEPTH24_STENCIL8, .depth = 24, .stencil = 8},
    {GL_DEPTH32F_STENCIL8, .depth = 32, .stencil = 8, .type = GL_FLOAT},
    {GL_STENCIL_INDEX8, .stencil = 8},
    {GL_COMPRESSED_RGB, 8, 8, 8},
    {GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, 8, 8},
};

GLint gl_format_size(GLenum internal, GLenum pname)
{
    static const FormatSize usual = {0, 8, 8, 8, 8};
    const FormatSize *s = &usual;
    for (size_t i = 0; i < ARRAYSIZE(g_sizes); i++)
        if (g_sizes[i].internal == internal) {
            s = &g_sizes[i];
            break;
        }

    GLint type = s->type ? s->type : NORMALIZED;
    switch (pname) {
    case GL_TEXTURE_RED_SIZE: return s->red;
    case GL_TEXTURE_GREEN_SIZE: return s->green;
    case GL_TEXTURE_BLUE_SIZE: return s->blue;
    case GL_TEXTURE_ALPHA_SIZE: return s->alpha;
    case GL_TEXTURE_LUMINANCE_SIZE: return s->luminance;
    case GL_TEXTURE_INTENSITY_SIZE: return s->intensity;
    case GL_TEXTURE_DEPTH_SIZE: return s->depth;
    case GL_TEXTURE_STENCIL_SIZE: return s->stencil;
    case GL_TEXTURE_SHARED_SIZE: return s->shared;
    case GL_TEXTURE_RED_TYPE: return s->red ? type : GL_NONE;
    case GL_TEXTURE_GREEN_TYPE: return s->green ? type : GL_NONE;
    case GL_TEXTURE_BLUE_TYPE: return s->blue ? type : GL_NONE;
    case GL_TEXTURE_ALPHA_TYPE: return s->alpha ? type : GL_NONE;
    case GL_TEXTURE_LUMINANCE_TYPE: return s->luminance ? type : GL_NONE;
    case GL_TEXTURE_INTENSITY_TYPE: return s->intensity ? type : GL_NONE;
    case GL_TEXTURE_DEPTH_TYPE: return s->depth ? type : GL_NONE;
    default: return 0;
    }
}
