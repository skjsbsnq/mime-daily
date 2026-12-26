#include "opengl32.h"

/* Halves go to the even neighbour, as the hardware rounds. */
static uint32_t nearest(double v)
{
    uint32_t n = (uint32_t)v;
    double rest = v - n;
    return n + (rest > 0.5 || (rest == 0.5 && (n & 1)));
}

static float clamped(float f) { return f > 0 ? f < 1 ? f : 1 : 0; }

/* A signed value is the middle of its two unsigned ones. */
static uint32_t widened(int32_t v) { return v < 0 ? 0 : (uint32_t)v * 2 + 1; }

FORCEINLINE float read_float(GLenum type, const uint8_t *s)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: return (float)(s[0] / 255.0);
    case GL_BYTE: return (float)(widened((int8_t)s[0]) / 255.0);
    case GL_UNSIGNED_SHORT: return (float)(*(const UnalignedU16 *)s / 65535.0);
    case GL_SHORT: return (float)(widened(*(const UnalignedI16 *)s) / 65535.0);
    case GL_UNSIGNED_INT: return (float)(*(const UnalignedU32 *)s / 4294967295.0);
    case GL_INT: return (float)(widened(*(const UnalignedI32 *)s) / 4294967295.0);
    case GL_UNSIGNED_INT_24_8: return (float)((*(const UnalignedU32 *)s >> 8) / 16777215.0);
    case GL_HALF_FLOAT: return gl_half_to_float(*(const UnalignedU16 *)s);
    default: return *(const UnalignedFloat *)s;
    }
}

/* 24 bits, of which a format with 16 takes the upper ones. */
FORCEINLINE uint32_t read_bits(GLenum type, const uint8_t *s, uint32_t bits)
{
    uint32_t v;
    switch (type) {
    case GL_UNSIGNED_BYTE: return s[0] * 0x010101u;
    case GL_UNSIGNED_SHORT:
    case GL_SHORT:
        v = type == GL_SHORT ? widened(*(const UnalignedI16 *)s) : *(const UnalignedU16 *)s;
        return v << 8 | v >> 8;
    case GL_UNSIGNED_INT:
    case GL_UNSIGNED_INT_24_8: return *(const UnalignedU32 *)s >> 8;
    default: return nearest((double)clamped(read_float(type, s)) * ((1u << bits) - 1)) << (24 - bits);
    }
}

FORCEINLINE void unpack(uint32_t format, uint8_t *dst, GLenum type, const uint8_t *src, uint32_t width)
{
    uint32_t step = gl_client_pixel_bytes(type == GL_UNSIGNED_INT_24_8 || type == GL_FLOAT_32_UNSIGNED_INT_24_8_REV
                                              ? GL_DEPTH_STENCIL
                                              : GL_DEPTH_COMPONENT,
                                          type);
    for (uint32_t x = 0; x < width; x++, src += step) {
        if (format == MTL_D16)
            ((UnalignedU16 *)dst)[x] = (uint16_t)(read_bits(type, src, 16) >> 8);
        else if (format == MTL_D32F || format == MTL_D32F_S8)
            ((UnalignedFloat *)dst)[x] = read_float(type, src);
        else
            ((UnalignedU32 *)dst)[x] = read_bits(type, src, 24);
    }
}

FORCEINLINE void write_bits(GLenum type, uint8_t *d, uint32_t v)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: d[0] = (uint8_t)(v >> 24); break;
    case GL_BYTE: d[0] = (uint8_t)(v >> 25); break;
    case GL_UNSIGNED_SHORT: *(UnalignedU16 *)d = (uint16_t)(v >> 16); break;
    case GL_SHORT: *(UnalignedU16 *)d = (uint16_t)(v >> 17); break;
    case GL_INT: *(UnalignedU32 *)d = v >> 1; break;
    default: *(UnalignedU32 *)d = v; break;
    }
}

FORCEINLINE void write_float(GLenum type, uint8_t *d, float f)
{
    float v = clamped(f);
    switch (type) {
    case GL_UNSIGNED_BYTE: d[0] = (uint8_t)nearest((float)(v * 255.0f)); break;
    case GL_BYTE: d[0] = (uint8_t)(v * 127.0f); break;
    case GL_UNSIGNED_SHORT: *(UnalignedU16 *)d = (uint16_t)nearest((float)(v * 65535.0f)); break;
    case GL_SHORT: *(UnalignedU16 *)d = (uint16_t)(v * 32767.0f); break;
    case GL_UNSIGNED_INT: *(UnalignedU32 *)d = nearest((double)v * 4294967295.0); break;
    case GL_INT: *(UnalignedU32 *)d = nearest((double)v * 2147483647.0); break;
    case GL_HALF_FLOAT: *(UnalignedU16 *)d = gl_float_to_half(f); break;
    default: *(UnalignedFloat *)d = f; break;
    }
}

/* The stencil that shares a pixel with the depth stays as it is. */
FORCEINLINE void pack(uint32_t format, const uint8_t *src, GLenum type, uint8_t *dst, uint32_t width)
{
    BOOL both = type == GL_UNSIGNED_INT_24_8 || type == GL_FLOAT_32_UNSIGNED_INT_24_8_REV;
    uint32_t step = gl_client_pixel_bytes(both ? GL_DEPTH_STENCIL : GL_DEPTH_COMPONENT, type);
    BOOL real = format == MTL_D32F || format == MTL_D32F_S8;
    for (uint32_t x = 0; x < width; x++, dst += step) {
        uint32_t v = 0;
        if (!real)
            v = format == MTL_D16 ? ((const UnalignedU16 *)src)[x] : ((const UnalignedU32 *)src)[x] & 0xffffff;

        if (type == GL_UNSIGNED_INT_24_8) {
            if (real)
                v = nearest((double)clamped(((const UnalignedFloat *)src)[x]) * 16777215.0);
            if (format == MTL_D16)
                v = v << 8 | v >> 8;
            dst[1] = (uint8_t)v;
            dst[2] = (uint8_t)(v >> 8);
            dst[3] = (uint8_t)(v >> 16);
        } else if (real) {
            write_float(type, dst, ((const UnalignedFloat *)src)[x]);
        } else if (format == MTL_D16 && (type == GL_FLOAT || type == GL_HALF_FLOAT || both)) {
            write_float(type, dst, (float)v * (1.0f / 65535.0f));
        } else if (both || type == GL_FLOAT || type == GL_HALF_FLOAT) {
            write_float(type, dst, (float)((double)v / 16777215.0));
        } else {
            write_bits(type, dst, format == MTL_D16 ? v << 16 | v : v << 8 | v >> 16);
        }
    }
}

/* A loop of its own for each type. */
#define EACH_TYPE(CALL)                                                                                                \
    switch (type) {                                                                                                    \
    case GL_UNSIGNED_BYTE: CALL(GL_UNSIGNED_BYTE); break;                                                              \
    case GL_BYTE: CALL(GL_BYTE); break;                                                                                \
    case GL_UNSIGNED_SHORT: CALL(GL_UNSIGNED_SHORT); break;                                                            \
    case GL_SHORT: CALL(GL_SHORT); break;                                                                              \
    case GL_UNSIGNED_INT: CALL(GL_UNSIGNED_INT); break;                                                                \
    case GL_INT: CALL(GL_INT); break;                                                                                  \
    case GL_HALF_FLOAT: CALL(GL_HALF_FLOAT); break;                                                                    \
    case GL_FLOAT: CALL(GL_FLOAT); break;                                                                              \
    case GL_UNSIGNED_INT_24_8: CALL(GL_UNSIGNED_INT_24_8); break;                                                      \
    case GL_FLOAT_32_UNSIGNED_INT_24_8_REV: CALL(GL_FLOAT_32_UNSIGNED_INT_24_8_REV); break;                            \
    }

void gl_unpack_depth_row(uint32_t format, uint8_t *dst, GLenum type, const uint8_t *src, uint32_t width)
{
#define UNPACK(t) unpack(format, dst, t, src, width)
    EACH_TYPE(UNPACK)
#undef UNPACK
}

void gl_pack_depth_row(uint32_t format, const uint8_t *src, GLenum type, uint8_t *dst, uint32_t width)
{
#define PACK(t) pack(format, src, t, dst, width)
    EACH_TYPE(PACK)
#undef PACK
}

/* Larger finite binary32 values are multiples of 256. */
static uint8_t stencil_index(float value)
{
    return value > -2147483648.0f && value < 2147483648.0f ? (uint8_t)(int32_t)value : 0;
}

void gl_unpack_stencil_row(uint8_t *dst, GLenum type, const uint8_t *src, uint32_t width)
{
    for (uint32_t x = 0; x < width; x++) {
        switch (type) {
        case GL_UNSIGNED_BYTE:
        case GL_BYTE: dst[x] = src[x]; break;
        case GL_UNSIGNED_SHORT:
        case GL_SHORT: dst[x] = src[(SIZE_T)x * 2]; break;
        case GL_HALF_FLOAT: dst[x] = stencil_index(gl_half_to_float(((const UnalignedU16 *)src)[x])); break;
        case GL_FLOAT: dst[x] = stencil_index(((const UnalignedFloat *)src)[x]); break;
        case GL_FLOAT_32_UNSIGNED_INT_24_8_REV: dst[x] = src[(SIZE_T)x * 8 + 4]; break;
        case GL_INT:
        case GL_UNSIGNED_INT:
        case GL_UNSIGNED_INT_24_8: dst[x] = src[(SIZE_T)x * 4]; break;
        }
    }
}

/* The depth that shares a pixel with the stencil stays as it is. */
void gl_pack_stencil_row(const uint8_t *src, GLenum type, uint8_t *dst, uint32_t width)
{
    for (uint32_t x = 0; x < width; x++) {
        switch (type) {
        case GL_UNSIGNED_BYTE:
        case GL_BYTE: dst[x] = src[x]; break;
        case GL_UNSIGNED_SHORT:
        case GL_SHORT: ((UnalignedU16 *)dst)[x] = src[x]; break;
        case GL_HALF_FLOAT: ((UnalignedU16 *)dst)[x] = gl_float_to_half(src[x]); break;
        case GL_FLOAT: ((UnalignedFloat *)dst)[x] = src[x]; break;
        case GL_UNSIGNED_INT_24_8: dst[(SIZE_T)x * 4] = src[x]; break;
        case GL_FLOAT_32_UNSIGNED_INT_24_8_REV: ((UnalignedU32 *)dst)[(SIZE_T)x * 2 + 1] = src[x]; break;
        case GL_INT:
        case GL_UNSIGNED_INT: ((UnalignedU32 *)dst)[x] = src[x]; break;
        }
    }
}
