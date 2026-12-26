/*
 * pixel transfer: rows between the application's format and type and the Metal format a texture is stored in. common
 * layouts are copied or swizzled directly, anything else goes through floats.
 */
#include "opengl32.h"

enum {
    MTL_A8 = 1,
    MTL_R8 = 10,
    MTL_R16 = 20,
    MTL_R16F = 25,
    MTL_RG8 = 30,
    MTL_R32UI = 53,
    MTL_R32F = 55,
    MTL_RG16 = 60,
    MTL_RG16F = 65,
    MTL_RGBA8 = 70,
    MTL_RGBA8_SRGB = 71,
    MTL_RGBA8UI = 73,
    MTL_BGRA8 = 80,
    MTL_BGRA8_SRGB = 81,
    MTL_RGB10A2 = 90,
    MTL_RG32F = 105,
    MTL_RGBA16 = 110,
    MTL_RGBA16F = 115,
    MTL_RGBA32F = 125,
};

float gl_half_to_float(uint16_t h)
{
    uint32_t s = (uint32_t)(h & 0x8000) << 16, e = (h >> 10) & 0x1F, m = h & 0x3FF, bits;
    if (e == 0) {
        float f = (float)m * (1.0f / 16777216.0f);
        return s ? -f : f;
    }
    bits = e == 31 ? s | 0x7F800000 | (m << 13) : s | ((e + 112) << 23) | (m << 13);
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

static uint16_t float_to_half(float f)
{
    uint32_t x;
    memcpy(&x, &f, 4);
    uint32_t s = (x >> 16) & 0x8000;
    int32_t e = (int32_t)((x >> 23) & 0xFF) - 127 + 15;
    uint32_t m = x & 0x7FFFFF;
    if (((x >> 23) & 0xFF) == 0xFF)
        return (uint16_t)(s | 0x7C00 | (m ? 0x200 : 0));
    if (e >= 31)
        return (uint16_t)(s | 0x7C00);
    if (e <= 0) {
        if (e < -10)
            return (uint16_t)s;
        m |= 0x800000;
        return (uint16_t)(s | (m >> (14 - e)));
    }
    return (uint16_t)(s | ((uint32_t)e << 10) | (m >> 13));
}

/* Binary16 with round-to-nearest-even, including subnormal results. */
uint16_t gl_float_to_half(float f)
{
    uint32_t bits;
    memcpy(&bits, &f, sizeof(bits));
    uint32_t sign = (bits >> 16) & 0x8000;
    bits &= 0x7fffffff;
    if (bits >= 0x47800000)
        return (uint16_t)(sign | (bits > 0x7f800000 ? 0x7e00 : 0x7c00));
    if (bits < 0x33000000)
        return (uint16_t)sign;
    unsigned shift = 13;
    if (bits < 0x38800000) {
        shift += 113 - (bits >> 23);
        bits = (bits & 0x7fffff) | 0x800000;
    } else {
        bits -= 112u << 23;
    }
    uint32_t odd = (bits >> shift) & 1;
    return (uint16_t)(sign | ((bits + (1u << (shift - 1)) - 1 + odd) >> shift));
}

uint32_t gl_format_bytes(uint32_t f)
{
    switch (f) {
    case MTL_A8:
    case MTL_R8:
    case MTL_S8:
        return 1;
    case MTL_R16:
    case MTL_R16F:
    case MTL_RG8:
    case MTL_D16:
        return 2;
    case MTL_RGBA16:
    case MTL_RGBA16F:
    case MTL_RG32F:
        return 8;
    case MTL_D32F_S8:
        return gl_wave4_formats() ? 4 : 8;
    case MTL_RGBA32F:
        return 16;
    default:
        return 4;
    }
}

BOOL gl_format_is_depth(uint32_t f)
{
  return f == MTL_D16 || f == MTL_D24 || f == MTL_D32F || gl_format_has_stencil(f);
}

BOOL gl_format_has_stencil(uint32_t f)
{
  return f == MTL_S8 || f == MTL_D24_S8 || f == MTL_D32F_S8;
}

static uint32_t depth_of(uint32_t f)
{
  return f == MTL_D24_S8 ? MTL_D24 : f == MTL_D32F_S8 ? MTL_D32F : f;
}

BOOL gl_same_depth(uint32_t a, uint32_t b)
{
  return depth_of(a) == depth_of(b);
}

/* components of the client format, 0 if it is not a color format. */
static int components(GLenum format)
{
    switch (format) {
    case GL_RED:
    case GL_GREEN:
    case GL_BLUE:
    case GL_ALPHA:
    case GL_LUMINANCE:
    case GL_RED_INTEGER:
    case GL_GREEN_INTEGER:
    case GL_BLUE_INTEGER:
    case GL_DEPTH_COMPONENT:
    case GL_STENCIL_INDEX:
        return 1;
    case GL_RG:
    case GL_LUMINANCE_ALPHA:
    case GL_RG_INTEGER:
    case GL_DEPTH_STENCIL:
        return 2;
    case GL_RGB:
    case GL_BGR:
    case GL_RGB_INTEGER:
    case GL_BGR_INTEGER:
        return 3;
    case GL_RGBA:
    case GL_BGRA:
    case GL_RGBA_INTEGER:
    case GL_BGRA_INTEGER:
        return 4;
    default:
        return 0;
    }
}

static BOOL integer_format(GLenum format)
{
    return format == GL_RED_INTEGER || format == GL_GREEN_INTEGER || format == GL_BLUE_INTEGER ||
           format == GL_RG_INTEGER || format == GL_RGB_INTEGER || format == GL_BGR_INTEGER ||
           format == GL_RGBA_INTEGER || format == GL_BGRA_INTEGER;
}

GLenum gl_pixel_transfer_error(uint32_t mtl, GLenum format, GLenum type)
{
    if (!components(format))
        return GL_INVALID_ENUM;
    if (!gl_client_pixel_bytes(format, type) ||
        (format == GL_DEPTH_STENCIL && type != GL_UNSIGNED_INT_24_8 && type != GL_FLOAT_32_UNSIGNED_INT_24_8_REV))
        return GL_INVALID_OPERATION;
    BOOL integer = mtl == MTL_RGBA8UI || mtl == MTL_R32UI;
    if (integer != integer_format(format))
        return GL_INVALID_OPERATION;
    if (integer && type != GL_BYTE && type != GL_UNSIGNED_BYTE && type != GL_SHORT &&
        type != GL_UNSIGNED_SHORT && type != GL_INT && type != GL_UNSIGNED_INT)
        return GL_INVALID_OPERATION;
    if (!gl_wave4_formats())
        return GL_NO_ERROR;
    switch (format) {
    case GL_DEPTH_STENCIL:
        return gl_format_has_stencil(mtl) && mtl != MTL_S8 ? GL_NO_ERROR : GL_INVALID_OPERATION;
    case GL_DEPTH_COMPONENT:
        return gl_format_is_depth(mtl) && mtl != MTL_S8 ? GL_NO_ERROR : GL_INVALID_OPERATION;
    case GL_STENCIL_INDEX:
        return gl_format_has_stencil(mtl) ? GL_NO_ERROR : GL_INVALID_OPERATION;
    default:
        return gl_format_is_depth(mtl) ? GL_INVALID_OPERATION : GL_NO_ERROR;
    }
}

static int64_t integer_component(const uint8_t *source, GLenum type, int component)
{
    switch (type) {
    case GL_BYTE: return ((const int8_t *)source)[component];
    case GL_UNSIGNED_BYTE: return source[component];
    case GL_SHORT: return ((const UnalignedI16 *)source)[component];
    case GL_UNSIGNED_SHORT: return ((const UnalignedU16 *)source)[component];
    case GL_INT: return ((const UnalignedI32 *)source)[component];
    case GL_UNSIGNED_INT: return ((const UnalignedU32 *)source)[component];
    default: return 0;
    }
}

static void store_integer(uint8_t *destination, GLenum type, int component, int64_t value)
{
    int64_t minimum, maximum;
    switch (type) {
    case GL_BYTE: minimum = -128; maximum = 127; break;
    case GL_UNSIGNED_BYTE: minimum = 0; maximum = 255; break;
    case GL_SHORT: minimum = -32768; maximum = 32767; break;
    case GL_UNSIGNED_SHORT: minimum = 0; maximum = 65535; break;
    case GL_INT: minimum = -2147483647 - 1; maximum = 2147483647; break;
    case GL_UNSIGNED_INT: minimum = 0; maximum = 0xffffffffll; break;
    default: return;
    }
    value = value < minimum ? minimum : value > maximum ? maximum : value;
    switch (type) {
    case GL_BYTE: ((int8_t *)destination)[component] = (int8_t)value; break;
    case GL_UNSIGNED_BYTE: destination[component] = (uint8_t)value; break;
    case GL_SHORT: ((UnalignedI16 *)destination)[component] = (int16_t)value; break;
    case GL_UNSIGNED_SHORT: ((UnalignedU16 *)destination)[component] = (uint16_t)value; break;
    case GL_INT: ((UnalignedI32 *)destination)[component] = (int32_t)value; break;
    case GL_UNSIGNED_INT: ((UnalignedU32 *)destination)[component] = (uint32_t)value; break;
    }
}

static int integer_channel(GLenum format, int component)
{
    if (format == GL_GREEN_INTEGER) return 1;
    if (format == GL_BLUE_INTEGER) return 2;
    if ((format == GL_BGR_INTEGER || format == GL_BGRA_INTEGER) && component < 3)
        return 2 - component;
    return component;
}

/* integer transfers preserve all 32 bits without passing through normalized floats. */
static void unpack_integer(uint32_t mtl, uint8_t *dst, GLenum format, GLenum type, const uint8_t *src, uint32_t width)
{
    uint32_t source_bytes = gl_client_pixel_bytes(format, type);
    for (uint32_t x = 0; x < width; x++, src += source_bytes, dst += 4) {
        int64_t value[4] = {0, 0, 0, 1};
        for (int i = 0; i < components(format); i++)
            value[integer_channel(format, i)] = integer_component(src, type, i);
        if (mtl == MTL_R32UI)
            store_integer(dst, GL_UNSIGNED_INT, 0, value[0]);
        else
            for (int i = 0; i < 4; i++)
                store_integer(dst, GL_UNSIGNED_BYTE, i, value[i]);
    }
}

static void pack_integer(uint32_t mtl, const uint8_t *src, GLenum format, GLenum type, uint8_t *dst, uint32_t width)
{
    uint32_t destination_bytes = gl_client_pixel_bytes(format, type);
    for (uint32_t x = 0; x < width; x++, src += 4, dst += destination_bytes) {
        int64_t value[4] = {0, 0, 0, 1};
        if (mtl == MTL_R32UI)
            value[0] = *(const UnalignedU32 *)src;
        else
            for (int i = 0; i < 4; i++)
                value[i] = src[i];
        for (int i = 0; i < components(format); i++)
            store_integer(dst, type, i, value[integer_channel(format, i)]);
    }
}

GlPixelOp gl_pixel_op(uint32_t mtl, GLenum format, GLenum type)
{
  if ((type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_INT_8_8_8_8_REV) &&
      (format == GL_RGBA || format == GL_BGRA)) {
    if (mtl == MTL_RGBA8 || mtl == MTL_RGBA8_SRGB)
      return format == GL_RGBA ? PIXEL_COPY : PIXEL_SWAP_RB;
    if (mtl == MTL_BGRA8 || mtl == MTL_BGRA8_SRGB)
      return format == GL_BGRA ? PIXEL_COPY : PIXEL_SWAP_RB;
  }

    if (format == GL_DEPTH_COMPONENT && gl_wave4_formats() &&
        ((mtl == MTL_D16 && type == GL_UNSIGNED_SHORT) ||
         ((mtl == MTL_D32F || mtl == MTL_D32F_S8) && type == GL_FLOAT)))
        return PIXEL_COPY;
    if (format == GL_STENCIL_INDEX && mtl == MTL_S8 && type == GL_UNSIGNED_BYTE && gl_wave4_formats())
        return PIXEL_COPY;
    BOOL same = FALSE;
  switch (type) {
    case GL_UNSIGNED_BYTE:
      same = (format == GL_RGBA_INTEGER && mtl == MTL_RGBA8UI)
          || (format == GL_RED && mtl == MTL_R8)
          || (format == GL_RG && mtl == MTL_RG8);
      break;
    case GL_UNSIGNED_INT:
      same = format == GL_RED_INTEGER && mtl == MTL_R32UI;
      break;
    case GL_FLOAT:
      same = (format == GL_RGBA && mtl == MTL_RGBA32F)
          || (format == GL_RG && mtl == MTL_RG32F)
          || (format == GL_RED && mtl == MTL_R32F);
      break;
    case GL_HALF_FLOAT:
      same = (format == GL_RGBA && mtl == MTL_RGBA16F)
          || (format == GL_RG && mtl == MTL_RG16F)
          || (format == GL_RED && mtl == MTL_R16F);
      break;
  }
  return same ? PIXEL_COPY : PIXEL_CONVERT;
}

typedef uint32_t Pixels __attribute__((vector_size(16), may_alias, aligned(1)));

static inline Pixels swap_rb(Pixels p)
{
  return (p & 0xff00ff00u) | ((p & 255u) << 16) | ((p >> 16) & 255u);
}

void gl_copy_bytes(uint8_t *dst, const uint8_t *src, SIZE_T bytes,
                   GlPixelOp op, BOOL stream_store)
{
#if defined(__i386__) || defined(__x86_64__)
  if (stream_store && bytes >= (256u << 10) && !((ULONG_PTR)dst & 15)) {
    typedef uint32_t Aligned __attribute__((vector_size(16), may_alias));
    while (bytes >= 64) {
      for (unsigned i = 0; i < 4; i++) {
        Pixels p = ((const Pixels *)src)[i];
        if (op == PIXEL_SWAP_RB)
          p = swap_rb(p);
        __builtin_nontemporal_store(p, (Aligned *)dst + i);
      }
      bytes -= 64;
      src += 64;
      dst += 64;
    }
    __asm__ volatile("sfence" ::: "memory");
  }
#else
  (void)stream_store;
#endif
  if (op == PIXEL_COPY) {
    memcpy(dst, src, bytes);
    return;
  }

  while (bytes >= sizeof(Pixels)) {
    *(Pixels *)dst = swap_rb(*(const Pixels *)src);
    bytes -= sizeof(Pixels);
    src += sizeof(Pixels);
    dst += sizeof(Pixels);
  }
  while (bytes >= 4) {
    uint8_t r = src[0];
    dst[0] = src[2];
    dst[1] = src[1];
    dst[2] = r;
    dst[3] = src[3];
    bytes -= 4;
    src += 4;
    dst += 4;
  }
}

uint32_t gl_client_pixel_bytes(GLenum format, GLenum type)
{
    if (format == GL_DEPTH_STENCIL && type != GL_UNSIGNED_INT_24_8 &&
        type != GL_FLOAT_32_UNSIGNED_INT_24_8_REV && gl_wave4_formats())
        return 0;
    switch (type) {
    case GL_UNSIGNED_SHORT_5_6_5:
    case GL_UNSIGNED_SHORT_5_6_5_REV:
        return format == GL_RGB ? 2 : 0;
    case GL_UNSIGNED_SHORT_4_4_4_4:
    case GL_UNSIGNED_SHORT_4_4_4_4_REV:
    case GL_UNSIGNED_SHORT_5_5_5_1:
    case GL_UNSIGNED_SHORT_1_5_5_5_REV:
        return format == GL_RGBA || format == GL_BGRA ? 2 : 0;
    case GL_UNSIGNED_INT_8_8_8_8:
    case GL_UNSIGNED_INT_8_8_8_8_REV:
    case GL_UNSIGNED_INT_10_10_10_2:
    case GL_UNSIGNED_INT_2_10_10_10_REV:
        return format == GL_RGBA || format == GL_BGRA ? 4 : 0;
    case GL_UNSIGNED_INT_24_8:
        return format == GL_DEPTH_STENCIL ? 4 : 0;
    case GL_FLOAT_32_UNSIGNED_INT_24_8_REV:
        return format == GL_DEPTH_STENCIL ? 8 : 0;
    default:
        break;
    }
    int n = components(format);
    switch (type) {
    case GL_UNSIGNED_BYTE:
    case GL_BYTE:
        return (uint32_t)n;
    case GL_UNSIGNED_SHORT:
    case GL_SHORT:
    case GL_HALF_FLOAT:
        return (uint32_t)n * 2;
    case GL_UNSIGNED_INT:
    case GL_INT:
    case GL_FLOAT:
        return (uint32_t)n * 4;
    default:
        return 0;
    }
}

/* ---------------------------------------------------------------- decode */

static float unorm(uint32_t v, int bits)
{
    return (float)v / (float)((1u << bits) - 1);
}

/* one client pixel as rgba floats; depth lands in red. */
static void decode(GLenum format, GLenum type, const uint8_t *p, float out[4])
{
    float c[4] = {0, 0, 0, 1};
    switch (type) {
    case GL_UNSIGNED_SHORT_5_6_5: {
        uint16_t v = *(const UnalignedU16 *)p;
        c[0] = unorm(v >> 11, 5);
        c[1] = unorm((v >> 5) & 63, 6);
        c[2] = unorm(v & 31, 5);
        goto order;
    }
    case GL_UNSIGNED_SHORT_5_6_5_REV: {
        uint16_t v = *(const UnalignedU16 *)p;
        c[0] = unorm(v & 31, 5);
        c[1] = unorm((v >> 5) & 63, 6);
        c[2] = unorm(v >> 11, 5);
        goto order;
    }
    case GL_UNSIGNED_SHORT_4_4_4_4: {
        uint16_t v = *(const UnalignedU16 *)p;
        c[0] = unorm(v >> 12, 4);
        c[1] = unorm((v >> 8) & 15, 4);
        c[2] = unorm((v >> 4) & 15, 4);
        c[3] = unorm(v & 15, 4);
        goto order;
    }
    case GL_UNSIGNED_SHORT_4_4_4_4_REV: {
        uint16_t v = *(const UnalignedU16 *)p;
        c[0] = unorm(v & 15, 4);
        c[1] = unorm((v >> 4) & 15, 4);
        c[2] = unorm((v >> 8) & 15, 4);
        c[3] = unorm(v >> 12, 4);
        goto order;
    }
    case GL_UNSIGNED_SHORT_5_5_5_1: {
        uint16_t v = *(const UnalignedU16 *)p;
        c[0] = unorm(v >> 11, 5);
        c[1] = unorm((v >> 6) & 31, 5);
        c[2] = unorm((v >> 1) & 31, 5);
        c[3] = (float)(v & 1);
        goto order;
    }
    case GL_UNSIGNED_SHORT_1_5_5_5_REV: {
        uint16_t v = *(const UnalignedU16 *)p;
        c[0] = unorm(v & 31, 5);
        c[1] = unorm((v >> 5) & 31, 5);
        c[2] = unorm((v >> 10) & 31, 5);
        c[3] = (float)(v >> 15);
        goto order;
    }
    case GL_UNSIGNED_INT_8_8_8_8: {
        uint32_t v = *(const UnalignedU32 *)p;
        c[0] = unorm(v >> 24, 8);
        c[1] = unorm((v >> 16) & 255, 8);
        c[2] = unorm((v >> 8) & 255, 8);
        c[3] = unorm(v & 255, 8);
        goto order;
    }
    case GL_UNSIGNED_INT_8_8_8_8_REV: {
        uint32_t v = *(const UnalignedU32 *)p;
        c[0] = unorm(v & 255, 8);
        c[1] = unorm((v >> 8) & 255, 8);
        c[2] = unorm((v >> 16) & 255, 8);
        c[3] = unorm(v >> 24, 8);
        goto order;
    }
    case GL_UNSIGNED_INT_10_10_10_2: {
        uint32_t v = *(const UnalignedU32 *)p;
        c[0] = unorm(v >> 22, 10);
        c[1] = unorm((v >> 12) & 1023, 10);
        c[2] = unorm((v >> 2) & 1023, 10);
        c[3] = unorm(v & 3, 2);
        goto order;
    }
    case GL_UNSIGNED_INT_2_10_10_10_REV: {
        uint32_t v = *(const UnalignedU32 *)p;
        c[0] = unorm(v & 1023, 10);
        c[1] = unorm((v >> 10) & 1023, 10);
        c[2] = unorm((v >> 20) & 1023, 10);
        c[3] = unorm(v >> 30, 2);
        goto order;
    }
    case GL_FLOAT_32_UNSIGNED_INT_24_8_REV:
        c[0] = *(const UnalignedFloat *)p;
        c[1] = (float)(*(const UnalignedU32 *)(p + 4) & 255);
        break;
    case GL_UNSIGNED_INT_24_8: {
        uint32_t v = *(const UnalignedU32 *)p;
        c[0] = unorm(v >> 8, 24);
        c[1] = (float)(v & 255);
        break;
    }
    default: {
        int n = components(format);
        float v[4] = {0, 0, 0, 1};
        for (int i = 0; i < n; i++) {
            switch (type) {
            case GL_UNSIGNED_BYTE:
                v[i] = p[i] / 255.0f;
                break;
            case GL_BYTE:
                v[i] = ((const int8_t *)p)[i] / 127.0f;
                break;
            case GL_UNSIGNED_SHORT:
                v[i] = ((const UnalignedU16 *)p)[i] / 65535.0f;
                break;
            case GL_SHORT:
                v[i] = ((const UnalignedI16 *)p)[i] / 32767.0f;
                break;
            case GL_UNSIGNED_INT:
                v[i] = (float)(((const UnalignedU32 *)p)[i] / 4294967295.0);
                break;
            case GL_INT:
                v[i] = (float)(((const UnalignedI32 *)p)[i] / 2147483647.0);
                break;
            case GL_HALF_FLOAT:
                v[i] = gl_half_to_float(((const UnalignedU16 *)p)[i]);
                break;
            case GL_FLOAT:
                v[i] = ((const UnalignedFloat *)p)[i];
                break;
            }
        }
        switch (format) {
        case GL_ALPHA:
            c[3] = v[0];
            break;
        case GL_LUMINANCE:
            c[0] = c[1] = c[2] = v[0];
            break;
        case GL_LUMINANCE_ALPHA:
            c[0] = c[1] = c[2] = v[0];
            c[3] = v[1];
            break;
        case GL_GREEN:
            c[1] = v[0];
            break;
        case GL_BLUE:
            c[2] = v[0];
            break;
        case GL_BGR:
        case GL_BGRA:
            c[0] = v[2];
            c[1] = v[1];
            c[2] = v[0];
            c[3] = n == 4 ? v[3] : 1;
            break;
        default:
            for (int i = 0; i < n; i++)
                c[i] = v[i];
            break;
        }
        break;
    }
    }
    memcpy(out, c, sizeof(c));
    return;
order:
    if (format == GL_BGRA || format == GL_BGR) {
        float t = c[0];
        c[0] = c[2];
        c[2] = t;
    }
    memcpy(out, c, sizeof(c));
}

static uint8_t to8(float v)
{
    v = !(v > 0) ? 0 : v > 1 ? 1 : v;
    return (uint8_t)(v * 255.0f + 0.5f);
}

static uint16_t to16(float v)
{
    v = v < 0 ? 0 : v > 1 ? 1 : v;
    return (uint16_t)(v * 65535.0f + 0.5f);
}

/* one texel of the Metal format from rgba floats. the source format decides where luminance and alpha land. */
static void encode_texel(uint32_t f, GLenum src_format, const float c[4], uint8_t *d)
{
    float r = c[0];
    if (src_format == GL_ALPHA)
        r = c[3];
    switch (f) {
    case MTL_A8:
        d[0] = to8(c[3]);
        break;
    case MTL_R8:
        d[0] = to8(r);
        break;
    case MTL_RG8:
        d[0] = to8(r);
        d[1] = to8(src_format == GL_LUMINANCE_ALPHA ? c[3] : c[1]);
        break;
    case MTL_R16:
        *(UnalignedU16 *)d = to16(r);
        break;
    case MTL_RG16:
        ((UnalignedU16 *)d)[0] = to16(c[0]);
        ((UnalignedU16 *)d)[1] = to16(c[1]);
        break;
    case MTL_R16F:
        *(UnalignedU16 *)d = float_to_half(r);
        break;
    case MTL_RG16F:
        ((UnalignedU16 *)d)[0] = float_to_half(c[0]);
        ((UnalignedU16 *)d)[1] = float_to_half(c[1]);
        break;
    case MTL_R32F:
    case MTL_D32F:
        *(UnalignedFloat *)d = r;
        break;
    case MTL_RG32F:
        ((UnalignedFloat *)d)[0] = c[0];
        ((UnalignedFloat *)d)[1] = c[1];
        break;
    case MTL_RGBA16F:
        for (int i = 0; i < 4; i++)
            ((UnalignedU16 *)d)[i] = float_to_half(c[i]);
        break;
    case MTL_RGBA16:
        for (int i = 0; i < 4; i++)
            ((UnalignedU16 *)d)[i] = to16(c[i]);
        break;
    case MTL_RGBA32F:
        memcpy(d, c, 16);
        break;
    case MTL_RGB10A2: {
        uint32_t v = (uint32_t)(c[0] * 1023 + 0.5f) | (uint32_t)(c[1] * 1023 + 0.5f) << 10 |
                     (uint32_t)(c[2] * 1023 + 0.5f) << 20 | (uint32_t)(c[3] * 3 + 0.5f) << 30;
        *(UnalignedU32 *)d = v;
        break;
    }
    case MTL_BGRA8:
    case MTL_BGRA8_SRGB:
        d[0] = to8(c[2]);
        d[1] = to8(c[1]);
        d[2] = to8(c[0]);
        d[3] = to8(c[3]);
        break;
    case MTL_D16:
        *(UnalignedU16 *)d = to16(r);
        break;
    default:
        d[0] = to8(c[0]);
        d[1] = to8(c[1]);
        d[2] = to8(c[2]);
        d[3] = to8(c[3]);
        break;
    }
}

static void decode_texel(uint32_t f, const uint8_t *s, float c[4])
{
    c[0] = c[1] = c[2] = 0;
    c[3] = 1;
    switch (f) {
    case MTL_A8:
        c[3] = s[0] / 255.0f;
        break;
    case MTL_R8:
        c[0] = s[0] / 255.0f;
        break;
    case MTL_RG8:
        c[0] = s[0] / 255.0f;
        c[1] = s[1] / 255.0f;
        break;
    case MTL_R16F:
        c[0] = gl_half_to_float(*(const UnalignedU16 *)s);
        break;
    case MTL_R32F:
    case MTL_D32F:
    case MTL_D32F_S8:
        c[0] = *(const UnalignedFloat *)s;
        break;
    case MTL_D16:
        c[0] = *(const UnalignedU16 *)s / 65535.0f;
        break;
    case MTL_RG32F:
        c[0] = ((const UnalignedFloat *)s)[0];
        c[1] = ((const UnalignedFloat *)s)[1];
        break;
    case MTL_RGBA16F:
        for (int i = 0; i < 4; i++)
            c[i] = gl_half_to_float(((const UnalignedU16 *)s)[i]);
        break;
    case MTL_RGBA32F:
        memcpy(c, s, 16);
        break;
    case MTL_BGRA8:
    case MTL_BGRA8_SRGB:
        c[0] = s[2] / 255.0f;
        c[1] = s[1] / 255.0f;
        c[2] = s[0] / 255.0f;
        c[3] = s[3] / 255.0f;
        break;
    default:
        for (int i = 0; i < 4; i++)
            c[i] = s[i] / 255.0f;
        break;
    }
}

static uint32_t pack_unorm(float v, unsigned bits)
{
    uint32_t max = (1u << bits) - 1;
    return !(v > 0) ? 0 : v >= 1 ? max : (uint32_t)((double)v * max + 0.5);
}

/* Component order comes from format. REV puts the first field in the low bits. */
static uint32_t pack_color(const float v[4], unsigned r, unsigned g, unsigned b, unsigned a, BOOL rev)
{
    uint32_t x = pack_unorm(v[0], r), y = pack_unorm(v[1], g), z = pack_unorm(v[2], b);
    uint32_t w = a ? pack_unorm(v[3], a) : 0;
    if (rev)
        return x | y << r | z << (r + g) | w << (r + g + b);
    return x << (g + b + a) | y << (b + a) | z << a | w;
}

/* writes rgba floats as one client pixel. */
static void encode_client(GLenum format, GLenum type, const float c[4], uint8_t *p)
{
    float v[4];
    int n = components(format);
    switch (format) {
    case GL_ALPHA:
        v[0] = c[3];
        break;
    case GL_LUMINANCE:
        v[0] = c[0];
        break;
    case GL_LUMINANCE_ALPHA:
        v[0] = c[0];
        v[1] = c[3];
        break;
    case GL_GREEN:
        v[0] = c[1];
        break;
    case GL_BLUE:
        v[0] = c[2];
        break;
    case GL_BGR:
    case GL_BGRA:
        v[0] = c[2];
        v[1] = c[1];
        v[2] = c[0];
        v[3] = c[3];
        break;
    default:
        memcpy(v, c, sizeof(v));
        break;
    }
    if (type == GL_UNSIGNED_INT_8_8_8_8_REV) {
        *(UnalignedU32 *)p = to8(v[0]) | (uint32_t)to8(v[1]) << 8 | (uint32_t)to8(v[2]) << 16 | (uint32_t)to8(v[3]) << 24;
        return;
    }
    if (type == GL_UNSIGNED_INT_8_8_8_8) {
        *(UnalignedU32 *)p = to8(v[3]) | (uint32_t)to8(v[2]) << 8 | (uint32_t)to8(v[1]) << 16 | (uint32_t)to8(v[0]) << 24;
        return;
    }
    switch (type) {
    case GL_UNSIGNED_SHORT_5_6_5:
    case GL_UNSIGNED_SHORT_5_6_5_REV:
        *(UnalignedU16 *)p = (uint16_t)pack_color(v, 5, 6, 5, 0, type == GL_UNSIGNED_SHORT_5_6_5_REV);
        return;
    case GL_UNSIGNED_SHORT_4_4_4_4:
    case GL_UNSIGNED_SHORT_4_4_4_4_REV:
        *(UnalignedU16 *)p = (uint16_t)pack_color(v, 4, 4, 4, 4, type == GL_UNSIGNED_SHORT_4_4_4_4_REV);
        return;
    case GL_UNSIGNED_SHORT_5_5_5_1:
    case GL_UNSIGNED_SHORT_1_5_5_5_REV:
        *(UnalignedU16 *)p = (uint16_t)pack_color(v, 5, 5, 5, 1, type == GL_UNSIGNED_SHORT_1_5_5_5_REV);
        return;
    case GL_UNSIGNED_INT_10_10_10_2:
    case GL_UNSIGNED_INT_2_10_10_10_REV:
        *(UnalignedU32 *)p = pack_color(v, 10, 10, 10, 2, type == GL_UNSIGNED_INT_2_10_10_10_REV);
        return;
    case GL_UNSIGNED_INT_24_8:
    case GL_FLOAT_32_UNSIGNED_INT_24_8_REV: {
        /* Depth is normalized. The stencil component is already an integer. */
        uint32_t stencil = !(v[1] > 0) ? 0 : v[1] >= 255 ? 255 : (uint32_t)v[1];
        if (type == GL_UNSIGNED_INT_24_8)
            *(UnalignedU32 *)p = (pack_unorm(v[0], 24) << 8) | stencil;
        else {
            *(UnalignedFloat *)p = v[0];
            *(UnalignedU32 *)(p + 4) = stencil;
        }
        return;
    }
    }
    for (int i = 0; i < n; i++) {
        switch (type) {
        case GL_UNSIGNED_BYTE:
            p[i] = to8(v[i]);
            break;
        case GL_BYTE:
            ((int8_t *)p)[i] = (int8_t)(v[i] * 127.0f);
            break;
        case GL_UNSIGNED_SHORT:
            ((UnalignedU16 *)p)[i] = to16(v[i]);
            break;
        case GL_SHORT:
            ((UnalignedI16 *)p)[i] = (int16_t)(v[i] * 32767.0f);
            break;
        case GL_UNSIGNED_INT:
            ((UnalignedU32 *)p)[i] = (uint32_t)((double)(v[i] < 0 ? 0 : v[i] > 1 ? 1 : v[i]) * 4294967295.0);
            break;
        case GL_INT:
            ((UnalignedI32 *)p)[i] = (int32_t)((double)v[i] * 2147483647.0);
            break;
        case GL_HALF_FLOAT:
            ((UnalignedU16 *)p)[i] = float_to_half(v[i]);
            break;
        case GL_FLOAT:
            ((UnalignedFloat *)p)[i] = v[i];
            break;
        }
    }
}

/* ---------------------------------------------------------------- rows */

/* Intrinsic luminance-alpha stores red and alpha in RG8, even for an RG source. */
void gl_unpack_row_la(uint8_t *dst, GLenum format, GLenum type, const uint8_t *src, uint32_t width)
{
    uint32_t sb = gl_client_pixel_bytes(format, type);
    for (uint32_t x = 0; x < width; x++, src += sb, dst += 2) {
        float c[4];
        decode(format, type, src, c);
        dst[0] = to8(c[0]);
        dst[1] = to8(c[3]);
    }
}

void gl_unpack_row(uint32_t dst_format, uint8_t *dst, GLenum format, GLenum type,
                   const uint8_t *src, uint32_t width)
{
    GlPixelOp op = gl_pixel_op(dst_format, format, type);
    if (op != PIXEL_CONVERT) {
      gl_copy_bytes(dst, src, (SIZE_T)width * gl_format_bytes(dst_format),
                    op, TRUE);
      return;
    }
    if (dst_format == MTL_S8) {
        gl_unpack_stencil_row(dst, type, src, width);
        return;
    }
    if (gl_format_is_depth(dst_format) && gl_wave4_formats()) {
        gl_unpack_depth_row(dst_format, dst, type, src, width);
        return;
    }
    if (dst_format == MTL_RGBA8UI || dst_format == MTL_R32UI) {
        unpack_integer(dst_format, dst, format, type, src, width);
        return;
    }
    if (type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_INT_8_8_8_8_REV) {
        if ((format == GL_RGB || format == GL_BGR) && dst_format == MTL_RGBA8) {
            int r = format == GL_RGB ? 0 : 2, b = 2 - r;
            for (uint32_t x = 0; x < width; x++, src += 3, dst += 4) {
                dst[0] = src[r];
                dst[1] = src[1];
                dst[2] = src[b];
                dst[3] = 255;
            }
            return;
        }
        if (dst_format == MTL_R8 && components(format) == 1) {
            memcpy(dst, src, width);
            return;
        }
        if (dst_format == MTL_RG8 && components(format) == 2) {
            memcpy(dst, src, (SIZE_T)width * 2);
            return;
        }
    }
    uint32_t sb = gl_client_pixel_bytes(format, type), db = gl_format_bytes(dst_format);
    for (uint32_t x = 0; x < width; x++, src += sb, dst += db) {
        float c[4];
        decode(format, type, src, c);
        encode_texel(dst_format, format, c, dst);
    }
}

void gl_pack_row(uint32_t src_format, const uint8_t *src, GLenum format, GLenum type, uint8_t *dst, uint32_t width)
{
    if (src_format == MTL_RGBA8UI || src_format == MTL_R32UI) {
        pack_integer(src_format, src, format, type, dst, width);
        return;
    }
    GlPixelOp op = gl_pixel_op(src_format, format, type);
    if (op != PIXEL_CONVERT) {
      gl_copy_bytes(dst, src, (SIZE_T)width * gl_format_bytes(src_format),
                    op, FALSE);
      return;
    }
    uint32_t sb = gl_format_bytes(src_format), db = gl_client_pixel_bytes(format, type);
    if (format == GL_STENCIL_INDEX && !gl_wave4_formats()) {
        /* stencil values go out as integers, not normalized. */
        for (uint32_t x = 0; x < width; x++, src += sb, dst += db) {
            if (type == GL_FLOAT) {
                float value = (float)src[0];
                memcpy(dst, &value, sizeof(value));
            }
            else if (type == GL_HALF_FLOAT) {
                uint16_t value = float_to_half((float)src[0]);
                memcpy(dst, &value, sizeof(value));
            }
            else
                store_integer(dst, type, 0, src[0]);
        }
        return;
    }
    if (src_format == MTL_S8) {
        gl_pack_stencil_row(src, type, dst, width);
        return;
    }
    if (gl_format_is_depth(src_format) && gl_wave4_formats()) {
        gl_pack_depth_row(src_format, src, type, dst, width);
        return;
    }
    for (uint32_t x = 0; x < width; x++, src += sb, dst += db) {
        float c[4];
        decode_texel(src_format, src, c);
        encode_client(format, type, c, dst);
    }
}
