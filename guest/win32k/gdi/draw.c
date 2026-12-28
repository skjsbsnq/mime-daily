/*
 * drawing primitives on surfaces and the gdi drawing services.
 */
#include "../win32k.h"
#include "ttf/ttf.h"

typedef unsigned char v16u8 __attribute__((vector_size(16)));
typedef unsigned short v8u16 __attribute__((vector_size(16)));
typedef unsigned int v4u32 __attribute__((vector_size(16)));

static inline void copy_or_alpha_32(PULONG d, const ULONG *s, SIZE_T n, ULONG force_alpha)
{
    SIZE_T j = 0;
    v4u32 fa = {force_alpha, force_alpha, force_alpha, force_alpha};
    for (; j + 8 <= n; j += 8) {
        v4u32 v0, v1;
        memcpy(&v0, s + j, 16);
        memcpy(&v1, s + j + 4, 16);
        v0 |= fa;
        v1 |= fa;
        memcpy(d + j, &v0, 16);
        memcpy(d + j + 4, &v1, 16);
    }
    for (; j + 4 <= n; j += 4) {
        v4u32 v;
        memcpy(&v, s + j, 16);
        v |= fa;
        memcpy(d + j, &v, 16);
    }
    for (; j < n; j++)
        d[j] = s[j] | force_alpha;
}

static inline v4u32 load_4px(const ULONG *p)
{
    v4u32 pixels;
    memcpy(&pixels, p, sizeof(pixels));
    return pixels;
}

/* At 2:1 the pixel center selects the odd member of each source pair. */
static inline v4u32 sample_2to1(const ULONG *s)
{
    v4u32 lo = load_4px(s), hi = load_4px(s + 4);
    return __builtin_shufflevector(lo, hi, 1, 3, 5, 7);
}

/* For expansion, second is the optional second copy of the same row within the clip. */
static inline void scale_row_2x(PULONG d, PULONG second, const ULONG *s, SIZE_T n, SIZE_T start, BOOLEAN expand,
                                ULONG alpha)
{
    v4u32 mask = {alpha, alpha, alpha, alpha};
    if (expand) {
        s += start / 2;
        /* A clip can begin on the second copy of the first source pixel. */
        if (start & 1) {
            ULONG pixel = *s++ | alpha;
            *d++ = pixel;
            if (second)
                *second++ = pixel;
            n--;
        }
        for (; n >= 8; n -= 8, d += 8, s += 4) {
            v4u32 pixels = load_4px(s) | mask;
            v4u32 lo = __builtin_shufflevector(pixels, pixels, 0, 0, 1, 1);
            v4u32 hi = __builtin_shufflevector(pixels, pixels, 2, 2, 3, 3);
            memcpy(d, &lo, 16);
            memcpy(d + 4, &hi, 16);
            if (second) {
                memcpy(second, &lo, 16);
                memcpy(second + 4, &hi, 16);
                second += 8;
            }
        }
        for (SIZE_T x = 0; x < n; x++) {
            ULONG pixel = s[x / 2] | alpha;
            d[x] = pixel;
            if (second)
                second[x] = pixel;
        }
    } else {
        s += start * 2;
        for (; n >= 4; n -= 4, d += 4, s += 8) {
            v4u32 pixels = sample_2to1(s) | mask;
            memcpy(d, &pixels, 16);
        }
        for (SIZE_T x = 0; x < n; x++)
            d[x] = s[2 * x + 1] | alpha;
    }
}

static inline v8u16 div255_v8u16(v8u16 v)
{
    v8u16 one = {1, 1, 1, 1, 1, 1, 1, 1};
    return (v + one + (v >> 8)) >> 8;
}

static inline v8u16 blend_div255(v8u16 v)
{
#if defined(__SSE2__)
    /* Exact for byte products through 255 * 255, including multiples of 255. */
    v8u16 one = {1, 1, 1, 1, 1, 1, 1, 1};
    v8u16 factor = {257, 257, 257, 257, 257, 257, 257, 257};
    return __builtin_ia32_pmulhuw128(v + one, factor);
#else
    return div255_v8u16(v);
#endif
}

static inline v8u16 unpack_2px_mem(const ULONG *p)
{
    v16u8 b = {0};
    memcpy(&b, p, 8);
    v16u8 z = {0};
    v16u8 lo = __builtin_shufflevector(b, z, 0, 16, 1, 17, 2, 18, 3, 19, 4, 20, 5, 21, 6, 22, 7, 23);
    v8u16 r;
    memcpy(&r, &lo, 16);
    return r;
}

static inline v8u16 unpack_2px(ULONG p0, ULONG p1)
{
    ULONG pair[2] = {p0, p1};
    return unpack_2px_mem(pair);
}

#if defined(__SSE2__)
typedef short v8s16 __attribute__((vector_size(16)));
#endif

static inline void pack_2px_mem(PULONG dst, v8u16 v, ULONG force_alpha)
{
#if defined(__SSE2__)
    /* Each input is a sum of two byte channels, at most 510 even for
     * non-premultiplied input. Signed words therefore pack without a sign change. */
    v4u32 pv = (v4u32)__builtin_ia32_packuswb128((v8s16)v, (v8s16)v);
#else
    v8u16 maxv = {255, 255, 255, 255, 255, 255, 255, 255};
    v = __builtin_elementwise_min(v, maxv);
    v16u8 bytes;
    memcpy(&bytes, &v, 16);
    v16u8 packed = __builtin_shufflevector(bytes, bytes, 0, 2, 4, 6, 8, 10, 12, 14, 0, 2, 4, 6, 8, 10, 12, 14);
    v4u32 pv;
    memcpy(&pv, &packed, 16);
#endif
    v4u32 fa = {force_alpha, force_alpha, 0, 0};
    pv |= fa;
    memcpy(dst, &pv, 8);
}

static inline v8u16 over_channels(v8u16 sv, v8u16 dv)
{
    v8u16 alpha = __builtin_shufflevector(sv, sv, 3, 3, 3, 3, 7, 7, 7, 7);
    v8u16 maxv = {255, 255, 255, 255, 255, 255, 255, 255};
    return sv + blend_div255(dv * (maxv - alpha));
}

#if defined(__SSE2__)
static inline v8u16 unpack_lo_4px(v4u32 pixels)
{
    v16u8 bytes = (v16u8)pixels, zero = {0};
    return (v8u16)__builtin_shufflevector(bytes, zero, 0, 16, 1, 17, 2, 18, 3, 19, 4, 20, 5, 21, 6, 22, 7, 23);
}

static inline v8u16 unpack_hi_4px(v4u32 pixels)
{
    v16u8 bytes = (v16u8)pixels, zero = {0};
    return (v8u16)__builtin_shufflevector(bytes, zero, 8, 16, 9, 17, 10, 18, 11, 19, 12, 20, 13, 21, 14, 22, 15, 23);
}

static inline void store_4px(PULONG d, v8u16 lo, v8u16 hi, ULONG force_alpha, v4u32 dst, v4u32 keep)
{
    v4u32 packed = (v4u32)__builtin_ia32_packuswb128((v8s16)lo, (v8s16)hi);
    packed |= (v4u32){force_alpha, force_alpha, force_alpha, force_alpha};
    /* Transparent pixels preserve even the original destination alpha. */
    v4u32 result = (keep & dst) | (~keep & packed);
    memcpy(d, &result, 16);
}

static inline void blend_4px_over(PULONG d, v4u32 src, ULONG force_alpha)
{
    if (!(__builtin_reduce_or(src) >> 24))
        return;
    if ((__builtin_reduce_and(src) >> 24) == 255) {
        memcpy(d, &src, 16);
        return;
    }
    v4u32 dst = load_4px(d);
    v8u16 lo = over_channels(unpack_lo_4px(src), unpack_lo_4px(dst));
    v8u16 hi = over_channels(unpack_hi_4px(src), unpack_hi_4px(dst));
    v4u32 keep = (v4u32)((src >> 24) == 0);
    store_4px(d, lo, hi, force_alpha, dst, keep);
}

static inline void blend_4px_const_opaque(PULONG d, const ULONG *s, unsigned short c, unsigned short inv,
                                          ULONG force_alpha)
{
    v4u32 src = load_4px(s) | 0xFF000000u;
    v4u32 dst = load_4px(d);
    v8u16 cv = {c, c, c, c, c, c, c, c};
    v8u16 iv = {inv, inv, inv, inv, inv, inv, inv, inv};
    /* Round each contribution separately, including the opaque source alpha. */
    v8u16 lo = blend_div255(unpack_lo_4px(src) * cv) + blend_div255(unpack_lo_4px(dst) * iv);
    v8u16 hi = blend_div255(unpack_hi_4px(src) * cv) + blend_div255(unpack_hi_4px(dst) * iv);
    store_4px(d, lo, hi, force_alpha, dst, (v4u32){0});
}

static inline void blend_4px_const_pp(PULONG d, const ULONG *s, unsigned short c, ULONG force_alpha)
{
    v4u32 src = load_4px(s);
    v8u16 cv = {c, c, c, c, c, c, c, c};
    v8u16 lo = blend_div255(unpack_lo_4px(src) * cv);
    v8u16 hi = blend_div255(unpack_hi_4px(src) * cv);
    /* Each scaled alpha controls one entire destination DWORD. */
    v8u16 alpha = __builtin_shufflevector(lo, hi, 3, 3, 7, 7, 11, 11, 15, 15);
    v4u32 keep = (v4u32)(alpha == 0);
    v4u32 dst = load_4px(d);
    store_4px(d, over_channels(lo, unpack_lo_4px(dst)), over_channels(hi, unpack_hi_4px(dst)), force_alpha, dst, keep);
}
#endif

static inline void blend_2px_over_pp(PULONG d_ptr, ULONG s0, ULONG s1, ULONG force_alpha)
{
    ULONG sa0 = s0 >> 24, sa1 = s1 >> 24;
    if (!(sa0 | sa1))
        return;
    if ((sa0 & sa1) == 255u) {
        d_ptr[0] = s0 | force_alpha;
        d_ptr[1] = s1 | force_alpha;
        return;
    }
    v8u16 sv = unpack_2px(s0, s1);
    v8u16 dv = unpack_2px_mem(d_ptr);
    v8u16 rv = over_channels(sv, dv);
    if (sa0 && sa1) {
        pack_2px_mem(d_ptr, rv, force_alpha);
    } else {
        ULONG out[2];
        pack_2px_mem(out, rv, force_alpha);
        if (sa0)
            d_ptr[0] = out[0];
        if (sa1)
            d_ptr[1] = out[1];
    }
}

static inline void blend_2px_const_opaque(PULONG d_ptr, ULONG s0, ULONG s1, unsigned short c, unsigned short inv,
                                          ULONG force_alpha)
{
    v8u16 sv = unpack_2px(s0, s1);
    v8u16 dv = unpack_2px_mem(d_ptr);
    v8u16 cv = {c, c, c, c, c, c, c, c};
    v8u16 iv = {inv, inv, inv, inv, inv, inv, inv, inv};
    v8u16 sc = blend_div255(sv * cv);
    sc = __builtin_shufflevector(sc, cv, 0, 1, 2, 11, 4, 5, 6, 15);
    v8u16 rv = sc + blend_div255(dv * iv);
    pack_2px_mem(d_ptr, rv, force_alpha);
}

static inline void blend_2px_const_pp(PULONG d_ptr, ULONG s0, ULONG s1, unsigned short c, ULONG force_alpha)
{
    v8u16 sv = unpack_2px(s0, s1);
    v8u16 cv = {c, c, c, c, c, c, c, c};
    v8u16 sc = blend_div255(sv * cv);
    unsigned short sa0 = sc[3], sa1 = sc[7];
    if (!(sa0 | sa1))
        return;
    v8u16 dv = unpack_2px_mem(d_ptr);
    v8u16 rv = over_channels(sc, dv);
    if (sa0 && sa1) {
        pack_2px_mem(d_ptr, rv, force_alpha);
    } else {
        ULONG out[2];
        pack_2px_mem(out, rv, force_alpha);
        if (sa0)
            d_ptr[0] = out[0];
        if (sa1)
            d_ptr[1] = out[1];
    }
}

/* ------------------------------------------------------------------ raster operations */

/* evaluates a ternary raster operation bitwise: bit i of the code is the result for p s d = i. */
static ULONG rop3(UCHAR code, ULONG p, ULONG s, ULONG d)
{
    switch (code) {
    case 0xCC:
        return s;
    case 0xF0:
        return p;
    case 0xAA:
        return d;
    case 0x00:
        return 0;
    case 0xFF:
        return 0xFFFFFFFF;
    case 0x66:
        return s ^ d;
    case 0x88:
        return s & d;
    case 0xEE:
        return s | d;
    case 0x5A:
        return p ^ d;
    case 0x55:
        return ~d;
    case 0x33:
        return ~s;
    }
    ULONG r = 0;
    for (int i = 0; i < 8; i++) {
        if (!((code >> i) & 1))
            continue;
        r |= ((i & 4) ? p : ~p) & ((i & 2) ? s : ~s) & ((i & 1) ? d : ~d);
    }
    return r;
}

static ULONG rop2_apply(int rop2, ULONG pen, ULONG d)
{
    switch (rop2) {
    case R2_BLACK:
        return 0;
    case R2_NOTMERGEPEN:
        return ~(pen | d);
    case R2_MASKNOTPEN:
        return ~pen & d;
    case R2_NOTCOPYPEN:
        return ~pen;
    case R2_MASKPENNOT:
        return pen & ~d;
    case R2_NOT:
        return ~d;
    case R2_XORPEN:
        return pen ^ d;
    case R2_NOTMASKPEN:
        return ~(pen & d);
    case R2_MASKPEN:
        return pen & d;
    case R2_NOTXORPEN:
        return ~(pen ^ d);
    case R2_NOP:
        return d;
    case R2_MERGENOTPEN:
        return ~pen | d;
    case R2_MERGEPENNOT:
        return pen | ~d;
    case R2_MERGEPEN:
        return pen | d;
    case R2_WHITE:
        return 0xFFFFFFFF;
    default:
        return pen;
    }
}

/* ------------------------------------------------------------------ fills */

static void fill_span32(SURFACE *s, LONG y, LONG x0, LONG x1, ULONG pixel)
{
    PULONG row = (PULONG)(s->Bits + (LONG_PTR)y * s->Stride);
    if (s->Flags & SURF_DEVICE)
        pixel |= 0xFF000000u;
    for (LONG x = x0; x < x1; x++)
        row[x] = pixel;
}

void DrawFillRect(SURFACE *s, const REGION *clip, const RECT *rect, ULONG pixel)
{
    if (!s->Bits && !SurfaceEnsureBits(s))
        return;
    for (ULONG i = 0; i < clip->Count; i++) {
        RECT r;
        if (!RectIntersect(&r, &clip->Rects[i], rect))
            continue;
        for (LONG y = r.top; y < r.bottom; y++) {
            if (s->Bpp == 32)
                fill_span32(s, y, r.left, r.right, pixel);
            else
                for (LONG x = r.left; x < r.right; x++)
                    SurfacePutPixel(s, x, y, pixel);
        }
    }
}

void DrawFillRectRop(SURFACE *s, const REGION *clip, const RECT *rect, ULONG pixel, int rop2)
{
    if (rop2 == R2_COPYPEN) {
        DrawFillRect(s, clip, rect, pixel);
        return;
    }
    for (ULONG i = 0; i < clip->Count; i++) {
        RECT r;
        if (!RectIntersect(&r, &clip->Rects[i], rect))
            continue;
        for (LONG y = r.top; y < r.bottom; y++)
            for (LONG x = r.left; x < r.right; x++)
                SurfacePutPixel(s, x, y, rop2_apply(rop2, pixel, SurfaceGetPixel(s, x, y)) & 0xFFFFFF);
    }
}

static BOOLEAN hatch_on(ULONG_PTR hatch, LONG x, LONG y)
{
    ULONG hx = (ULONG)x & 7, hy = (ULONG)y & 7;
    switch (hatch) {
    case 0: return hy == 4;                  /* HS_HORIZONTAL */
    case 1: return hx == 4;                  /* HS_VERTICAL */
    case 2: return hx == hy;                 /* HS_FDIAGONAL */
    case 3: return hx == 7 - hy;             /* HS_BDIAGONAL */
    case 4: return hx == 4 || hy == 4;       /* HS_CROSS */
    case 5: return hx == hy || hx == 7 - hy; /* HS_DIAGCROSS */
    default: return FALSE;
    }
}

static ULONG brush_pixel(DC *dc, BRUSH *b, LONG x, LONG y)
{
    if (b->Header.Handle == GdiStockHandle(DC_BRUSH))
        return ColorToPixel(dc->State.BrushColor);
    if (b->SysColor >= 0)
        return ColorToPixel(MetricsSysColor(b->SysColor));
    if (b->Style == BS_PATTERN && b->Pattern) {
        SURFACE *p = b->Pattern;
        LONG px = ((x % p->Width) + p->Width) % p->Width, py = ((y % p->Height) + p->Height) % p->Height;
        ULONG v = SurfaceGetPixel(p, px, py);
        if (p->Bpp == 1)
            return ColorToPixel((v & 0xFFFFFF) ? dc->State.BkColor : dc->State.TextColor);
        return v & 0xFFFFFF;
    }
    if (b->Style == BS_HATCHED)
        return ColorToPixel(hatch_on(b->Hatch, x, y) ? b->Color : dc->State.BkColor);
    return ColorToPixel(b->Color);
}

static void brush_rect(DC *dc, const REGION *clip, const RECT *rect, BRUSH *brush, DWORD rop, BOOLEAN shape)
{
    if (!brush || brush->Style == BS_NULL)
        return;
    (void)shape;
    UCHAR code = (UCHAR)(rop >> 16);
    SURFACE *s = dc->Surface;
    BOOLEAN solid = brush->Style == BS_SOLID;
    ULONG solid_pixel = solid ? brush_pixel(dc, brush, 0, 0) : 0;
    if (solid && code == 0xF0) {
        DrawFillRect(s, clip, rect, solid_pixel);
        return;
    }
    if (!s->Bits && !SurfaceEnsureBits(s))
        return;
    BOOLEAN hatch_trans = brush->Style == BS_HATCHED && dc->State.BkMode == TRANSPARENT;
    ULONG hatch_fg = brush->Style == BS_HATCHED ? ColorToPixel(brush->Color) : 0;
    LONG ox = dc->Origin.x + dc->State.BrushOrigin.x, oy = dc->Origin.y + dc->State.BrushOrigin.y;
    BOOLEAN needs_dst = ((code >> 1) & 0x55) != (code & 0x55);
    for (ULONG i = 0; i < clip->Count; i++) {
        RECT r;
        if (!RectIntersect(&r, &clip->Rects[i], rect))
            continue;
        for (LONG y = r.top; y < r.bottom; y++) {
            for (LONG x = r.left; x < r.right; x++) {
                ULONG p;
                if (solid) {
                    p = solid_pixel;
                } else if (hatch_trans) {
                    if (!hatch_on(brush->Hatch, x - ox, y - oy))
                        continue;
                    p = hatch_fg;
                } else {
                    p = brush_pixel(dc, brush, x - ox, y - oy);
                }
                ULONG d = needs_dst ? SurfaceGetPixel(s, x, y) : 0;
                SurfacePutPixel(s, x, y, rop3(code, p, 0, d) & 0xFFFFFF);
            }
        }
    }
}

/* Preserve transparent hatch gaps for both existing PatBlt clients and shape fills. */
static DWORD brush_rop(DC *dc)
{
    ULONG r = (dc->State.Rop2 - 1) & 15;
    return (((r & 3) * 5) | ((r & 12) * 20)) << 16;
}

void DrawBrushRect(DC *dc, const REGION *clip, const RECT *rect, BRUSH *brush, DWORD rop)
{
    brush_rect(dc, clip, rect, brush, rop, FALSE);
}

void DrawShapeBrushRect(DC *dc, const REGION *clip, const RECT *rect, BRUSH *brush, DWORD rop)
{
    brush_rect(dc, clip, rect, brush, rop, TRUE);
}

/* ------------------------------------------------------------------ blits */

BOOLEAN BltSurface(SURFACE *dst, const REGION *clip, LONG dx, LONG dy, LONG width, LONG height, SURFACE *src,
                   LONG sx, LONG sy, DWORD rop, DC *dst_dc)
{
    UCHAR code = (UCHAR)(rop >> 16);
    if (width <= 0 || height <= 0)
        return TRUE;
    if (!dst->Bits && !SurfaceEnsureBits(dst))
        return FALSE;
    if (src && !src->Bits && !SurfaceEnsureBits(src))
        return FALSE;
    /* clip the source to its bounds by shrinking the destination rectangle. */
    if (src) {
        if (sx < 0) {
            dx -= sx;
            width += sx;
            sx = 0;
        }
        if (sy < 0) {
            dy -= sy;
            height += sy;
            sy = 0;
        }
        width = W32Min(width, src->Width - sx);
        height = W32Min(height, src->Height - sy);
        if (width <= 0 || height <= 0)
            return TRUE;
    }
    RECT target = {dx, dy, dx + width, dy + height};
    BOOLEAN needs_dst = ((code >> 1) & 0x55) != (code & 0x55);
    BRUSH *brush = dst_dc ? dst_dc->State.Brush : nullptr;
    BOOLEAN needs_pat = ((code >> 4) & 0x0F) != (code & 0x0F);
    BOOLEAN overlap = src == dst && sy < dy;
    for (ULONG i = 0; i < clip->Count; i++) {
        RECT r;
        if (!RectIntersect(&r, &clip->Rects[i], &target))
            continue;
        LONG rows = r.bottom - r.top;
        if (code == 0xCC && src && src->Bpp == 32 && dst->Bpp == 32 && !overlap && dst->Bits != src->Bits) {
            SIZE_T n = (SIZE_T)(r.right - r.left);
            if (n * 4 == (SIZE_T)dst->Stride && dst->Stride == src->Stride && dst->Stride > 0 &&
                r.left == 0 && sx + (r.left - dx) == 0) {
                PULONG d0 = (PULONG)(dst->Bits + (LONG_PTR)r.top * dst->Stride);
                PULONG s0 = (PULONG)(src->Bits + (LONG_PTR)(sy + (r.top - dy)) * src->Stride);
                SIZE_T total_px = n * (SIZE_T)rows;
                if (dst->Flags & SURF_DEVICE)
                    copy_or_alpha_32(d0, s0, total_px, 0xFF000000u);
                else
                    memcpy(d0, s0, total_px * 4);
                continue;
            }
        }
        for (LONG k = 0; k < rows; k++) {
            /* copy bottom up when moving down within one surface. */
            LONG y = overlap ? r.bottom - 1 - k : r.top + k;
            LONG syy = sy + (y - dy);
            if (code == 0xCC && src && src->Bpp == 32 && dst->Bpp == 32) {
                PULONG d = (PULONG)(dst->Bits + (LONG_PTR)y * dst->Stride) + r.left;
                PULONG s = (PULONG)(src->Bits + (LONG_PTR)syy * src->Stride) + sx + (r.left - dx);
                SIZE_T n = (SIZE_T)(r.right - r.left);
                if (dst->Flags & SURF_DEVICE) {
                    if (src->Bits == dst->Bits && s < d && s + n > d) {
                        for (SIZE_T j = n; j-- > 0;)
                            d[j] = s[j] | 0xFF000000u;
                    } else if (src->Bits != dst->Bits || d + n <= s || s + n <= d) {
                        copy_or_alpha_32(d, s, n, 0xFF000000u);
                    } else {
                        for (SIZE_T j = 0; j < n; j++)
                            d[j] = s[j] | 0xFF000000u;
                    }
                } else {
                    memmove(d, s, n * 4);
                }
                continue;
            }
            for (LONG x = r.left; x < r.right; x++) {
                ULONG s = 0;
                if (src) {
                    s = SurfaceGetPixel(src, sx + (x - dx), syy);
                    if (src->Bpp == 1 && dst->Bpp != 1 && dst_dc) {
                        /* monochrome sources map 0 to the text color and 1 to the background color. */
                        s = ColorToPixel((s & 0xFFFFFF) ? dst_dc->State.BkColor : dst_dc->State.TextColor);
                    } else if (dst->Bpp == 1 && src->Bpp != 1 && dst_dc) {
                        s = ((s & 0xFFFFFF) == ColorToPixel(dst_dc->State.BkColor)) ? 0xFFFFFF : 0;
                    }
                }
                ULONG p = needs_pat && dst_dc
                              ? brush_pixel(dst_dc, brush, x - dst_dc->Origin.x - dst_dc->State.BrushOrigin.x,
                                            y - dst_dc->Origin.y - dst_dc->State.BrushOrigin.y)
                              : 0;
                ULONG d = needs_dst ? SurfaceGetPixel(dst, x, y) : 0;
                ULONG v = rop3(code, p, s, d);
                if (dst->Bpp != 32)
                    v &= 0xFFFFFF;
                SurfacePutPixel(dst, x, y, v);
            }
        }
    }
    return TRUE;
}

/* The 32bpp fast paths change the order of reads and writes. Compare
 * whole surface spans, since Bits is the first displayed row and two
 * views of the same storage can have opposite strides. */
static inline BOOLEAN separate_bits(const SURFACE *src, const SURFACE *dst)
{
    /* Distinct virtual addresses can still refer to the same memory. */
    if (src->Bits == dst->Bits || ((src->Flags | dst->Flags) & SURF_FOREIGN) ||
        (src->UserSection && dst->UserSection))
        return FALSE;

    LONG_PTR src_last = ((LONG_PTR)src->Height - 1) * src->Stride;
    LONG_PTR dst_last = ((LONG_PTR)dst->Height - 1) * dst->Stride;
    SIZE_T s = (SIZE_T)src->Bits, d = (SIZE_T)dst->Bits;
    if (src_last < 0) {
        s += src_last;
        src_last = -src_last;
    }
    if (dst_last < 0) {
        d += dst_last;
        dst_last = -dst_last;
    }
    if (s < d)
        return d - s >= (SIZE_T)src_last + (SIZE_T)src->Width * sizeof(ULONG);
    return s - d >= (SIZE_T)dst_last + (SIZE_T)dst->Width * sizeof(ULONG);
}

/* Bound row offsets and the column map size before using the 32bpp paths. */
static inline BOOLEAN stretch_layout32(const SURFACE *s)
{
    LONG64 stride = s->Stride;
    if (stride < 0)
        stride = -stride;
    LONG64 bytes = (LONG64)s->Width * (LONG64)sizeof(ULONG);
    return s->Width > 0 && s->Height > 0 && bytes <= stride &&
           (ULONG64)((s->Height - 1) * stride + bytes) <= ((SIZE_T)-1 >> 1);
}

/* The pixel is clipped to the destination interval and both extents fit in LONG.
 * Even for a reversed interval the doubled center times the span fits in LONG64. */
static inline LONG stretch_sample(LONG pixel, LONG dst, LONG extent, LONG src, LONG span, LONG limit)
{
    LONG64 center = 2 * ((LONG64)pixel - dst) + 1;
    LONG64 sample = src + center * span / (2 * (LONG64)extent);
    return sample >= 0 && sample < limit ? (LONG)sample : -1;
}

BOOLEAN StretchSurface(SURFACE *dst, const REGION *clip, const RECT *dst_rect, SURFACE *src, const RECT *src_rect,
                       DWORD rop, int mode)
{
    (void)mode;
    LONG dw, dh, sw, sh;
    if (__builtin_sub_overflow(dst_rect->right, dst_rect->left, &dw) ||
        __builtin_sub_overflow(dst_rect->bottom, dst_rect->top, &dh) ||
        __builtin_sub_overflow(src_rect->right, src_rect->left, &sw) ||
        __builtin_sub_overflow(src_rect->bottom, src_rect->top, &sh))
        return FALSE;
    if (!dw || !dh || !sw || !sh)
        return TRUE;
    UCHAR code = (UCHAR)(rop >> 16);
    RECT target = {W32Max(0, W32Min(dst_rect->left, dst_rect->right)),
                   W32Max(0, W32Min(dst_rect->top, dst_rect->bottom)),
                   W32Min(dst->Width, W32Max(dst_rect->left, dst_rect->right)),
                   W32Min(dst->Height, W32Max(dst_rect->top, dst_rect->bottom))};
    BOOLEAN fast32 = dst->Bpp == 32 && src->Bpp == 32 && code == 0xCC && dw > 0 && dh > 0 && sw > 0 && sh > 0 &&
                     src_rect->left >= 0 && src_rect->top >= 0 && src_rect->right <= src->Width &&
                     src_rect->bottom <= src->Height && SurfaceEnsureBits(dst) && SurfaceEnsureBits(src);
    if (fast32 && (!stretch_layout32(src) || !stretch_layout32(dst)))
        return FALSE;
    ULONG force_alpha = (dst->Flags & SURF_DEVICE) ? 0xFF000000u : 0;
    for (ULONG i = 0; i < clip->Count; i++) {
        RECT r;
        if (!RectIntersect(&r, &clip->Rects[i], &target))
            continue;
        if (fast32) {
            if (dw == sw && dh == sh) {
                LONG64 dx_off = (LONG64)src_rect->left - dst_rect->left;
                LONG64 dy_off = (LONG64)src_rect->top - dst_rect->top;
                SIZE_T bytes = (SIZE_T)(r.right - r.left) * 4;
                BOOLEAN reverse_y = src == dst && dy_off < 0;
                LONG y_start = reverse_y ? r.bottom - 1 : r.top;
                LONG y_end = reverse_y ? r.top - 1 : r.bottom;
                LONG y_step = reverse_y ? -1 : 1;
                if (!force_alpha && src != dst) {
                    for (LONG y = r.top; y < r.bottom; y++) {
                        PULONG d_row = (PULONG)(dst->Bits + (LONG_PTR)y * dst->Stride) + r.left;
                        const ULONG *s_row =
                            (const ULONG *)(src->Bits + (LONG_PTR)(y + dy_off) * src->Stride) + (r.left + dx_off);
                        memcpy(d_row, s_row, bytes);
                    }
                } else if (!force_alpha) {
                    for (LONG y = y_start; y != y_end; y += y_step) {
                        PULONG d_row = (PULONG)(dst->Bits + (LONG_PTR)y * dst->Stride) + r.left;
                        const ULONG *s_row =
                            (const ULONG *)(src->Bits + (LONG_PTR)(y + dy_off) * src->Stride) + (r.left + dx_off);
                        memmove(d_row, s_row, bytes);
                    }
                } else {
                    BOOLEAN forward_x = src == dst && dy_off == 0 && dx_off > 0;
                    BOOLEAN no_overlap = src->Bits != dst->Bits;
                    LONG width = r.right - r.left;
                    for (LONG y = y_start; y != y_end; y += y_step) {
                        PULONG d_row = (PULONG)(dst->Bits + (LONG_PTR)y * dst->Stride) + r.left;
                        const ULONG *s_row =
                            (const ULONG *)(src->Bits + (LONG_PTR)(y + dy_off) * src->Stride) + (r.left + dx_off);
                        if (no_overlap) {
                            copy_or_alpha_32(d_row, s_row, (SIZE_T)width, force_alpha);
                        } else if (forward_x) {
                            for (LONG x = 0; x < width; x++)
                                d_row[x] = s_row[x] | force_alpha;
                        } else {
                            for (LONG x = width - 1; x >= 0; x--)
                                d_row[x] = s_row[x] | force_alpha;
                        }
                    }
                }
                continue;
            }
            /* nearest sample at the destination pixel center with a fixed point source step. */
            ULONG64 step_num = 2ull * (ULONG64)(ULONG)sw, den = 2ull * (ULONG64)(ULONG)dw;
            ULONG64 inc_q = step_num / den, inc_r = step_num % den;
            LONG64 start = (LONG64)r.left - dst_rect->left;
            ULONG64 num = (ULONG64)(2 * start + 1) * (ULONG64)(ULONG)sw;
            ULONG64 q = num / den, rem = num % den;
            LONG width = r.right - r.left;
            BOOLEAN expand = (LONG64)sw * 2 == dw;
            if ((expand || (LONG64)dw * 2 == sw) && separate_bits(src, dst)) {
                if (expand && (LONG64)sh * 2 == dh) {
                    for (LONG y = r.top; y < r.bottom;) {
                        LONG64 offset = (LONG64)y - dst_rect->top;
                        LONG sy = src_rect->top + (LONG)(offset / 2);
                        const ULONG *s = (const ULONG *)(src->Bits + (LONG_PTR)sy * src->Stride) + src_rect->left;
                        PULONG d = (PULONG)(dst->Bits + (LONG_PTR)y * dst->Stride) + r.left;
                        /* An odd top or a final unpaired row belongs to this clip alone. */
                        BOOLEAN pair = !(offset & 1) && y + 1 < r.bottom;
                        PULONG second = pair ? (PULONG)(dst->Bits + (LONG_PTR)(y + 1) * dst->Stride) + r.left : nullptr;
                        scale_row_2x(d, second, s, (SIZE_T)width, (SIZE_T)start, TRUE, force_alpha);
                        y += pair ? 2 : 1;
                    }
                    continue;
                }
                const ULONG *prev_d = nullptr;
                LONG prev_sy = -1;
                for (LONG y = r.top; y < r.bottom; y++) {
                    LONG sy = stretch_sample(y, dst_rect->top, dh, src_rect->top, sh, src->Height);
                    if (sy < 0)
                        continue;
                    PULONG d = (PULONG)(dst->Bits + (LONG_PTR)y * dst->Stride) + r.left;
                    if (sy == prev_sy && prev_d) {
                        memcpy(d, prev_d, (SIZE_T)width * 4);
                        continue;
                    }
                    const ULONG *s = (const ULONG *)(src->Bits + (LONG_PTR)sy * src->Stride) + src_rect->left;
                    scale_row_2x(d, nullptr, s, (SIZE_T)width, (SIZE_T)start, expand, force_alpha);
                    prev_sy = sy;
                    prev_d = d;
                }
                continue;
            }
            LONG stack_sx[2048];
            LONG *sx_map = width <= 2048 ? stack_sx : W32Alloc((SIZE_T)width * sizeof(LONG));
            if (sx_map) {
                ULONG64 col_q = q, col_rem = rem;
                for (LONG k = 0; k < width; k++) {
                    sx_map[k] = (LONG)col_q;
                    col_q += inc_q;
                    col_rem += inc_r;
                    if (col_rem >= den) {
                        col_rem -= den;
                        col_q++;
                    }
                }
                BOOLEAN can_repeat_row = src->Bits != dst->Bits;
                LONG prev_syy = -1;
                const ULONG *prev_d = nullptr;
                SIZE_T row_bytes = (SIZE_T)width * 4;
                for (LONG y = r.top; y < r.bottom; y++) {
                    LONG syy = stretch_sample(y, dst_rect->top, dh, src_rect->top, sh, src->Height);
                    if (syy < 0)
                        continue;
                    PULONG d_row = (PULONG)(dst->Bits + (LONG_PTR)y * dst->Stride) + r.left;
                    if (can_repeat_row && syy == prev_syy && prev_d) {
                        memcpy(d_row, prev_d, row_bytes);
                        continue;
                    }
                    const ULONG *s_row = (const ULONG *)(src->Bits + (LONG_PTR)syy * src->Stride) + src_rect->left;
                    if (!force_alpha) {
                        for (LONG k = 0; k < width; k++)
                            d_row[k] = s_row[sx_map[k]];
                    } else {
                        for (LONG k = 0; k < width; k++)
                            d_row[k] = s_row[sx_map[k]] | force_alpha;
                    }
                    prev_syy = syy;
                    prev_d = d_row;
                }
                if (sx_map != stack_sx)
                    W32Free(sx_map);
            } else {
                for (LONG y = r.top; y < r.bottom; y++) {
                    LONG syy = stretch_sample(y, dst_rect->top, dh, src_rect->top, sh, src->Height);
                    if (syy < 0)
                        continue;
                    PULONG d_row = (PULONG)(dst->Bits + (LONG_PTR)y * dst->Stride);
                    const ULONG *s_row = (const ULONG *)(src->Bits + (LONG_PTR)syy * src->Stride) + src_rect->left;
                    ULONG64 col_q = q, col_rem = rem;
                    for (LONG x = r.left; x < r.right; x++) {
                        d_row[x] = s_row[col_q] | force_alpha;
                        col_q += inc_q;
                        col_rem += inc_r;
                        if (col_rem >= den) {
                            col_rem -= den;
                            col_q++;
                        }
                    }
                }
            }
            continue;
        }
        for (LONG y = r.top; y < r.bottom; y++) {
            /* nearest sample at the destination pixel center; negative extents mirror. */
            LONG syy = stretch_sample(y, dst_rect->top, dh, src_rect->top, sh, src->Height);
            if (syy < 0)
                continue;
            for (LONG x = r.left; x < r.right; x++) {
                LONG sxx = stretch_sample(x, dst_rect->left, dw, src_rect->left, sw, src->Width);
                if (sxx < 0)
                    continue;
                ULONG s = SurfaceGetPixel(src, sxx, syy);
                ULONG d = code == 0xCC ? 0 : SurfaceGetPixel(dst, x, y);
                SurfacePutPixel(dst, x, y, rop3(code, 0, s, d));
            }
        }
    }
    return TRUE;
}

static inline UCHAR div255(ULONG v)
{
    return (UCHAR)((v + 1 + (v >> 8)) >> 8);
}

/* source-over for one pixel; the destination share keeps the local div255 rounding. */
static inline ULONG blend_pixel_over(ULONG d, ULONG sb, ULONG sg, ULONG sr, ULONG sa)
{
    ULONG inv = 255u - sa;
    ULONG ob = sb + div255((d & 0xFFu) * inv);
    ULONG og = sg + div255(((d >> 8) & 0xFFu) * inv);
    ULONG orr = sr + div255(((d >> 16) & 0xFFu) * inv);
    ULONG oa = sa + div255((d >> 24) * inv);
    if (ob > 255u)
        ob = 255u;
    if (og > 255u)
        og = 255u;
    if (orr > 255u)
        orr = 255u;
    return (oa << 24) | (orr << 16) | (og << 8) | ob;
}

static inline void blend_1px_over_pp(PULONG d, ULONG s, ULONG force_alpha)
{
    ULONG sa = s >> 24;
    if (sa == 255)
        *d = s;
    else if (sa)
        *d = blend_pixel_over(*d, s & 0xFFu, (s >> 8) & 0xFFu, (s >> 16) & 0xFFu, sa) | force_alpha;
}

static inline LONG alpha_sample_y(LONG offset, LONG sh, LONG dh)
{
    if (sh == dh)
        return offset;
    if (sh == 1)
        return 0;
    return (LONG)(((2 * (LONG64)offset + 1) * sh) / (2 * (LONG64)dh));
}

BOOLEAN AlphaBlendSurface(SURFACE *dst, const REGION *clip, const RECT *dst_rect, SURFACE *src, const RECT *src_rect,
                          BLENDFUNCTION blend)
{
    LONG dw = dst_rect->right - dst_rect->left, dh = dst_rect->bottom - dst_rect->top;
    LONG sw = src_rect->right - src_rect->left, sh = src_rect->bottom - src_rect->top;
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0)
        return FALSE;
    BOOLEAN per_pixel = (blend.AlphaFormat & AC_SRC_ALPHA) && src->Bpp == 32;
    ULONG constant = blend.SourceConstantAlpha;
    if (constant == 0 && per_pixel)
        return TRUE;
    BOOLEAN fast32 = dst->Bpp == 32 && src->Bpp == 32 && SurfaceEnsureBits(dst) && SurfaceEnsureBits(src);
    ULONG force_alpha = (dst->Flags & SURF_DEVICE) ? 0xFF000000u : 0;
    for (ULONG i = 0; i < clip->Count; i++) {
        RECT r;
        if (!RectIntersect(&r, &clip->Rects[i], dst_rect))
            continue;
        if (fast32 && src_rect->left >= 0 && src_rect->top >= 0 &&
            src_rect->right <= src->Width && src_rect->bottom <= src->Height) {
            if (dw == sw && dh == sh) {
                LONG dx_off = src_rect->left - dst_rect->left;
                LONG dy_off = src_rect->top - dst_rect->top;
                BOOLEAN no_overlap = src->Bits != dst->Bits;
                LONG width = r.right - r.left;
#if defined(__SSE2__)
                BOOLEAN can_blend_four = (per_pixel || constant != 255) && separate_bits(src, dst);
#endif
                if (per_pixel && constant == 255) {
                    for (LONG y = r.top; y < r.bottom; y++) {
                        PULONG d_row = (PULONG)(dst->Bits + (LONG_PTR)y * dst->Stride) + r.left;
                        const ULONG *s_row =
                            (const ULONG *)(src->Bits + (LONG_PTR)(y + dy_off) * src->Stride) + (r.left + dx_off);
                        LONG k = 0;
                        if (no_overlap) {
#if defined(__SSE2__)
                            if (can_blend_four) {
                                for (; k <= width - 4; k += 4)
                                    blend_4px_over(d_row + k, load_4px(s_row + k), force_alpha);
                            }
#endif
                            for (; k + 2 <= width; k += 2)
                                blend_2px_over_pp(d_row + k, s_row[k], s_row[k + 1], force_alpha);
                        }
                        for (; k < width; k++)
                            blend_1px_over_pp(d_row + k, s_row[k], force_alpha);
                    }
                    continue;
                }
                if (!per_pixel && constant == 255) {
                    for (LONG y = r.top; y < r.bottom; y++) {
                        PULONG d_row = (PULONG)(dst->Bits + (LONG_PTR)y * dst->Stride) + r.left;
                        const ULONG *s_row =
                            (const ULONG *)(src->Bits + (LONG_PTR)(y + dy_off) * src->Stride) + (r.left + dx_off);
                        if (no_overlap) {
                            copy_or_alpha_32(d_row, s_row, (SIZE_T)width, 0xFF000000u);
                        } else {
                            for (LONG k = 0; k < width; k++)
                                d_row[k] = s_row[k] | 0xFF000000u;
                        }
                    }
                    continue;
                }
                unsigned short c16 = (unsigned short)constant;
                unsigned short inv16 = (unsigned short)(255u - constant);
                for (LONG y = r.top; y < r.bottom; y++) {
                    PULONG d_row = (PULONG)(dst->Bits + (LONG_PTR)y * dst->Stride) + r.left;
                    const ULONG *s_row =
                        (const ULONG *)(src->Bits + (LONG_PTR)(y + dy_off) * src->Stride) + (r.left + dx_off);
                    LONG k = 0;
                    if (no_overlap) {
                        if (!per_pixel) {
#if defined(__SSE2__)
                            if (can_blend_four) {
                                for (; k <= width - 4; k += 4)
                                    blend_4px_const_opaque(d_row + k, s_row + k, c16, inv16, force_alpha);
                            }
#endif
                            for (; k + 2 <= width; k += 2)
                                blend_2px_const_opaque(d_row + k, s_row[k], s_row[k + 1], c16, inv16, force_alpha);
                        } else {
#if defined(__SSE2__)
                            if (can_blend_four) {
                                for (; k <= width - 4; k += 4)
                                    blend_4px_const_pp(d_row + k, s_row + k, c16, force_alpha);
                            }
#endif
                            for (; k + 2 <= width; k += 2)
                                blend_2px_const_pp(d_row + k, s_row[k], s_row[k + 1], c16, force_alpha);
                        }
                    }
                    for (; k < width; k++) {
                        ULONG s = s_row[k];
                        ULONG sb = div255((s & 0xFFu) * constant);
                        ULONG sg = div255(((s >> 8) & 0xFFu) * constant);
                        ULONG sr = div255(((s >> 16) & 0xFFu) * constant);
                        ULONG sa = per_pixel ? div255((s >> 24) * constant) : constant;
                        if (sa == 0 && per_pixel)
                            continue;
                        d_row[k] = blend_pixel_over(d_row[k], sb, sg, sr, sa) | force_alpha;
                    }
                }
                continue;
            }
            LONG64 start = (LONG64)r.left - dst_rect->left;
            LONG width = r.right - r.left;
#if defined(__SSE2__)
            if (per_pixel && constant == 255 && (LONG64)dw * 2 == sw && separate_bits(src, dst)) {
                for (LONG y = r.top; y < r.bottom; y++) {
                    LONG sy = src_rect->top + alpha_sample_y(y - dst_rect->top, sh, dh);
                    const ULONG *p =
                        (const ULONG *)(src->Bits + (LONG_PTR)sy * src->Stride) + src_rect->left + 2 * start;
                    PULONG d = (PULONG)(dst->Bits + (LONG_PTR)y * dst->Stride) + r.left;
                    LONG k = 0;
                    for (; k <= width - 4; k += 4)
                        blend_4px_over(d + k, sample_2to1(p + 2 * k), force_alpha);
                    for (; k < width; k++)
                        blend_1px_over_pp(d + k, p[2 * k + 1], force_alpha);
                }
                continue;
            }
#endif
            /* nearest sample at the destination pixel center with a fixed point source step. */
            ULONG64 den = 2ull * (ULONG64)(ULONG)dw, step = 2ull * (ULONG64)(ULONG)sw;
            ULONG64 inc_q = step / den, inc_r = step % den;
            ULONG64 num = (ULONG64)(2 * start + 1) * (ULONG64)(ULONG)sw;
            ULONG64 col_q = num / den, col_rem = num % den;
            LONG stack_sx[2048];
            LONG *sx_map = (src->Bits != dst->Bits && width <= 2048) ? stack_sx
                           : (src->Bits != dst->Bits ? W32Alloc((SIZE_T)width * sizeof(LONG)) : nullptr);
            if (sx_map) {
                ULONG64 q = col_q, rem = col_rem;
                for (LONG k = 0; k < width; k++) {
                    sx_map[k] = (LONG)q;
                    q += inc_q;
                    rem += inc_r;
                    if (rem >= den) {
                        rem -= den;
                        q++;
                    }
                }
                unsigned short c16 = (unsigned short)constant;
                unsigned short inv16 = (unsigned short)(255u - constant);
                for (LONG y = r.top; y < r.bottom; y++) {
                    LONG syy = src_rect->top + alpha_sample_y(y - dst_rect->top, sh, dh);
                    const ULONG *srow = (const ULONG *)(src->Bits + (LONG_PTR)syy * src->Stride) + src_rect->left;
                    ULONG *drow = (ULONG *)(dst->Bits + (LONG_PTR)y * dst->Stride) + r.left;
                    LONG k = 0;
                    if (per_pixel && constant == 255) {
                        for (; k + 2 <= width; k += 2)
                            blend_2px_over_pp(drow + k, srow[sx_map[k]], srow[sx_map[k + 1]], force_alpha);
                        for (; k < width; k++)
                            blend_1px_over_pp(drow + k, srow[sx_map[k]], force_alpha);
                    } else if (!per_pixel && constant == 255) {
                        for (; k < width; k++)
                            drow[k] = srow[sx_map[k]] | 0xFF000000u;
                    } else if (!per_pixel) {
                        for (; k + 2 <= width; k += 2)
                            blend_2px_const_opaque(drow + k, srow[sx_map[k]], srow[sx_map[k + 1]], c16, inv16,
                                                   force_alpha);
                        for (; k < width; k++) {
                            ULONG s = srow[sx_map[k]];
                            ULONG sb = div255((s & 0xFFu) * constant);
                            ULONG sg = div255(((s >> 8) & 0xFFu) * constant);
                            ULONG sr = div255(((s >> 16) & 0xFFu) * constant);
                            drow[k] = blend_pixel_over(drow[k], sb, sg, sr, constant) | force_alpha;
                        }
                    } else {
                        for (; k + 2 <= width; k += 2)
                            blend_2px_const_pp(drow + k, srow[sx_map[k]], srow[sx_map[k + 1]], c16, force_alpha);
                        for (; k < width; k++) {
                            ULONG s = srow[sx_map[k]];
                            ULONG sb = div255((s & 0xFFu) * constant);
                            ULONG sg = div255(((s >> 8) & 0xFFu) * constant);
                            ULONG sr = div255(((s >> 16) & 0xFFu) * constant);
                            ULONG sa = div255((s >> 24) * constant);
                            if (!sa)
                                continue;
                            drow[k] = blend_pixel_over(drow[k], sb, sg, sr, sa) | force_alpha;
                        }
                    }
                }
                if (sx_map != stack_sx)
                    W32Free(sx_map);
                continue;
            }
            for (LONG y = r.top; y < r.bottom; y++) {
                LONG syy = src_rect->top + alpha_sample_y(y - dst_rect->top, sh, dh);
                const ULONG *srow = (const ULONG *)(src->Bits + (LONG_PTR)syy * src->Stride) + src_rect->left;
                ULONG *drow = (ULONG *)(dst->Bits + (LONG_PTR)y * dst->Stride);
                ULONG64 q = col_q, rem = col_rem;
                for (LONG x = r.left; x < r.right; x++) {
                    ULONG s = srow[q];
                    q += inc_q;
                    rem += inc_r;
                    if (rem >= den) {
                        rem -= den;
                        q++;
                    }
                    ULONG sa = per_pixel ? s >> 24 : 255;
                    if (constant == 255 && sa == 255) {
                        drow[x] = s | 0xFF000000u;
                        continue;
                    }
                    ULONG sb = s & 0xFF, sg = (s >> 8) & 0xFF, sr = (s >> 16) & 0xFF;
                    if (constant != 255) {
                        sb = div255(sb * constant);
                        sg = div255(sg * constant);
                        sr = div255(sr * constant);
                        sa = div255(sa * constant);
                    }
                    if (sa == 0 && per_pixel)
                        continue;
                    ULONG d = drow[x];
                    ULONG inv = 255 - sa;
                    ULONG ob = sb + div255((d & 0xFF) * inv);
                    ULONG og = sg + div255(((d >> 8) & 0xFF) * inv);
                    ULONG orr = sr + div255(((d >> 16) & 0xFF) * inv);
                    ULONG oa = sa + div255((d >> 24) * inv);
                    drow[x] = force_alpha | (oa << 24) | ((orr > 255 ? 255u : orr) << 16) |
                              ((og > 255 ? 255u : og) << 8) | (ob > 255 ? 255u : ob);
                }
            }
            continue;
        }
        for (LONG y = r.top; y < r.bottom; y++) {
            LONG syy = src_rect->top + (LONG)(((LONG64)(2 * (y - dst_rect->top) + 1) * sh) / (2 * (LONG64)dh));
            for (LONG x = r.left; x < r.right; x++) {
                LONG sxx = src_rect->left + (LONG)(((LONG64)(2 * (x - dst_rect->left) + 1) * sw) / (2 * (LONG64)dw));
                ULONG s = SurfaceGetPixel(src, sxx, syy);
                ULONG sb = s & 0xFF, sg = (s >> 8) & 0xFF, sr = (s >> 16) & 0xFF, sa = per_pixel ? s >> 24 : 255;
                if (constant != 255) {
                    sb = div255(sb * constant);
                    sg = div255(sg * constant);
                    sr = div255(sr * constant);
                    sa = div255(sa * constant);
                } else if (!per_pixel) {
                    sa = 255;
                }
                if (sa == 0 && per_pixel)
                    continue;
                ULONG d = SurfaceGetPixel(dst, x, y);
                ULONG inv = 255 - sa;
                ULONG ob = sb + div255((d & 0xFF) * inv);
                ULONG og = sg + div255(((d >> 8) & 0xFF) * inv);
                ULONG orr = sr + div255(((d >> 16) & 0xFF) * inv);
                ULONG oa = sa + div255((d >> 24) * inv);
                SurfacePutPixel(dst, x, y, (oa << 24) | (W32Min((LONG)orr, 255) << 16) | (W32Min((LONG)og, 255) << 8) |
                                               W32Min((LONG)ob, 255));
            }
        }
    }
    return TRUE;
}

/* blends an 8 bit coverage mask in a solid color. */
void DrawCoverage(SURFACE *s, const REGION *clip, LONG x, LONG y, const UCHAR *coverage, LONG width, LONG height,
                  LONG stride, ULONG pixel)
{
    RECT box = {x, y, x + width, y + height};
    ULONG cr = (pixel >> 16) & 0xFF, cg = (pixel >> 8) & 0xFF, cb = pixel & 0xFF;
    BOOLEAN fast32 = s->Bpp == 32 && s->Bits != nullptr;
    ULONG force_alpha = (s->Flags & SURF_DEVICE) ? 0xFF000000u : 0;
    for (ULONG i = 0; i < clip->Count; i++) {
        RECT r;
        if (!RectIntersect(&r, &clip->Rects[i], &box))
            continue;
        if (fast32) {
            v8u16 cv = {(unsigned short)cb, (unsigned short)cg, (unsigned short)cr, 0,
                        (unsigned short)cb, (unsigned short)cg, (unsigned short)cr, 0};
            ULONG solid = pixel | force_alpha;
            for (LONG yy = r.top; yy < r.bottom; yy++) {
                const UCHAR *cov = coverage + (yy - y) * stride + (r.left - x);
                PULONG d_row = (PULONG)(s->Bits + (LONG_PTR)yy * s->Stride) + r.left;
                LONG w = r.right - r.left;
                LONG k = 0;
                for (; k + 2 <= w; k += 2) {
                    ULONG a0 = cov[k], a1 = cov[k + 1];
                    if (!(a0 | a1))
                        continue;
                    if ((a0 & a1) == 255u) {
                        d_row[k] = solid;
                        d_row[k + 1] = solid;
                        continue;
                    }
                    ULONG d0 = d_row[k], d1 = d_row[k + 1];
                    unsigned short wa0 = (unsigned short)a0, wa1 = (unsigned short)a1;
                    unsigned short inv0 = (unsigned short)(255u - a0), inv1 = (unsigned short)(255u - a1);
                    v8u16 av = {wa0, wa0, wa0, 0, wa1, wa1, wa1, 0};
                    v8u16 iv = {inv0, inv0, inv0, 0, inv1, inv1, inv1, 0};
                    v8u16 dv = unpack_2px(d0, d1);
                    v8u16 rv = div255_v8u16(cv * av + dv * iv);
                    if (a0) {
                        d_row[k] = a0 == 255u
                                       ? solid
                                       : ((force_alpha ? force_alpha : (d0 & 0xFF000000u)) | ((ULONG)rv[2] << 16) |
                                          ((ULONG)rv[1] << 8) | (ULONG)rv[0]);
                    }
                    if (a1) {
                        d_row[k + 1] = a1 == 255u
                                           ? solid
                                           : ((force_alpha ? force_alpha : (d1 & 0xFF000000u)) | ((ULONG)rv[6] << 16) |
                                              ((ULONG)rv[5] << 8) | (ULONG)rv[4]);
                    }
                }
                for (; k < w; k++) {
                    ULONG a = cov[k];
                    if (!a)
                        continue;
                    if (a == 255) {
                        d_row[k] = solid;
                        continue;
                    }
                    ULONG d = d_row[k];
                    ULONG inv = 255 - a;
                    ULONG nb = div255(cb * a + (d & 0xFF) * inv);
                    ULONG ng = div255(cg * a + ((d >> 8) & 0xFF) * inv);
                    ULONG nr = div255(cr * a + ((d >> 16) & 0xFF) * inv);
                    d_row[k] = (force_alpha ? force_alpha : (d & 0xFF000000u)) | (nr << 16) | (ng << 8) | nb;
                }
            }
            continue;
        }
        for (LONG yy = r.top; yy < r.bottom; yy++) {
            const UCHAR *cov = coverage + (yy - y) * stride;
            for (LONG xx = r.left; xx < r.right; xx++) {
                ULONG a = cov[xx - x];
                if (!a)
                    continue;
                if (a == 255) {
                    SurfacePutPixel(s, xx, yy, pixel);
                    continue;
                }
                ULONG d = SurfaceGetPixel(s, xx, yy);
                ULONG inv = 255 - a;
                ULONG nb = div255(cb * a + (d & 0xFF) * inv);
                ULONG ng = div255(cg * a + ((d >> 8) & 0xFF) * inv);
                ULONG nr = div255(cr * a + ((d >> 16) & 0xFF) * inv);
                SurfacePutPixel(s, xx, yy, (d & 0xFF000000u) | (nr << 16) | (ng << 8) | nb);
            }
        }
    }
}

/*
 * ClearType: every channel of a pixel has its own coverage, a level from 0 to 6. the blend happens in a space made
 * with the font smoothing gamma, as windows does it: the destination and the color go through the table, are mixed
 * by the level in twenty bit fractions of a sixth, and come back through the inverse table.
 */
static UINT g_ct_gamma;
static UCHAR g_ct_linear[256], g_ct_encoded[256];

static void clear_type_tables(UINT gamma)
{
    if (g_ct_gamma != gamma) {
        mime_ttf_gamma_tables(gamma, g_ct_linear, g_ct_encoded);
        g_ct_gamma = gamma;
    }
}

static BOOLEAN surface_takes_clear_type(const SURFACE *s)
{
    if (s->Bpp < 16)
        return FALSE;
    /* the pixels of a layered window carry alpha that stripes of color would break. */
    if (s->Window && s->Window->LayerFlags)
        return FALSE;
    return TRUE;
}

void DrawPrepareSmoothing(GLYPH_SMOOTHING *st)
{
    MetricsFontSmoothing(&st->Type, &st->Gamma, &st->Orientation);
    clear_type_tables(st->Gamma);
}

static void draw_subpixel(SURFACE *s, const REGION *clip, LONG x, LONG y, const UCHAR *levels, LONG width, LONG height,
                          ULONG pixel, const GLYPH_SMOOTHING *smooth)
{
    static const LONG weight[7] = {0, 0x2AAAB, 0x55555, 0x80000, 0xAAAAB, 0xD5555, 0x100000};
    UINT orientation = smooth->Orientation;
    LONG fg[3] = {g_ct_linear[(pixel >> 16) & 0xFF], g_ct_linear[(pixel >> 8) & 0xFF], g_ct_linear[pixel & 0xFF]};
    /* the stripes run left to right, red first unless the panel is the other way round. */
    int stripe_r = orientation ? 0 : 2, stripe_b = orientation ? 2 : 0;
    RECT box = {x, y, x + width, y + height};
    BOOLEAN fast32 = s->Bpp == 32 && s->Bits != nullptr;
    ULONG force_alpha = (s->Flags & SURF_DEVICE) ? 0xFF000000u : 0;
    for (ULONG i = 0; i < clip->Count; i++) {
        RECT r;
        if (!RectIntersect(&r, &clip->Rects[i], &box))
            continue;
        if (fast32) {
            for (LONG yy = r.top; yy < r.bottom; yy++) {
                const UCHAR *row = levels + (SIZE_T)(yy - y) * (SIZE_T)width * 3;
                PULONG d_row = (PULONG)(s->Bits + (LONG_PTR)yy * s->Stride);
                for (LONG xx = r.left; xx < r.right; xx++) {
                    const UCHAR *k = row + (SIZE_T)(xx - x) * 3;
                    if (!(k[0] | k[1] | k[2]))
                        continue;
                    ULONG d = d_row[xx];
                    ULONG keep = force_alpha ? force_alpha : (d & 0xFF000000u);
                    if (k[0] == 6 && k[1] == 6 && k[2] == 6) {
                        d_row[xx] = keep | (pixel & 0xFFFFFF);
                        continue;
                    }
                    LONG dr = g_ct_linear[(d >> 16) & 0xFF], dg = g_ct_linear[(d >> 8) & 0xFF],
                         db = g_ct_linear[d & 0xFF];
                    LONG nr = dr + (LONG)(((LONG64)weight[k[stripe_r]] * (fg[0] - dr) + 0x80000) >> 20);
                    LONG ng = dg + (LONG)(((LONG64)weight[k[1]] * (fg[1] - dg) + 0x80000) >> 20);
                    LONG nb = db + (LONG)(((LONG64)weight[k[stripe_b]] * (fg[2] - db) + 0x80000) >> 20);
                    d_row[xx] = keep | ((ULONG)g_ct_encoded[nr] << 16) | ((ULONG)g_ct_encoded[ng] << 8) |
                                g_ct_encoded[nb];
                }
            }
            continue;
        }
        for (LONG yy = r.top; yy < r.bottom; yy++) {
            const UCHAR *row = levels + (SIZE_T)(yy - y) * (SIZE_T)width * 3;
            for (LONG xx = r.left; xx < r.right; xx++) {
                const UCHAR *k = row + (SIZE_T)(xx - x) * 3;
                if (!(k[0] | k[1] | k[2]))
                    continue;
                ULONG d = SurfaceGetPixel(s, xx, yy);
                if (k[0] == 6 && k[1] == 6 && k[2] == 6) {
                    SurfacePutPixel(s, xx, yy, (d & 0xFF000000u) | (pixel & 0xFFFFFF));
                    continue;
                }
                LONG dr = g_ct_linear[(d >> 16) & 0xFF], dg = g_ct_linear[(d >> 8) & 0xFF], db = g_ct_linear[d & 0xFF];
                LONG nr = dr + (LONG)(((LONG64)weight[k[stripe_r]] * (fg[0] - dr) + 0x80000) >> 20);
                LONG ng = dg + (LONG)(((LONG64)weight[k[1]] * (fg[1] - dg) + 0x80000) >> 20);
                LONG nb = db + (LONG)(((LONG64)weight[k[stripe_b]] * (fg[2] - db) + 0x80000) >> 20);
                SurfacePutPixel(s, xx, yy,
                                (d & 0xFF000000u) | ((ULONG)g_ct_encoded[nr] << 16) | ((ULONG)g_ct_encoded[ng] << 8) |
                                    g_ct_encoded[nb]);
            }
        }
    }
}

/*
 * gray text, vSrcTranCopyS4D32: a level from 0 to 15 moves each channel toward the color by a fraction of a table,
 * one for channels that grow lighter and one for those that grow darker.
 */
static void draw_gray(SURFACE *s, const REGION *clip, LONG x, LONG y, const UCHAR *levels, LONG width, LONG height,
                      ULONG pixel)
{
    static const LONG lighter[16] = {0,     26846, 31949, 36148, 39781, 43019, 45961, 48672,
                                     51196, 53564, 55800, 57923, 59948, 61885, 63745, 65536};
    static const LONG darker[16] = {0,     3650,  5587,  7612,  9735,  11971, 14339, 16863,
                                    19574, 22516, 25754, 29387, 33586, 38689, 45597, 65536};
    RECT box = {x, y, x + width, y + height};
    for (ULONG i = 0; i < clip->Count; i++) {
        RECT r;
        if (!RectIntersect(&r, &clip->Rects[i], &box))
            continue;
        for (LONG yy = r.top; yy < r.bottom; yy++) {
            const UCHAR *row = levels + (SIZE_T)(yy - y) * (SIZE_T)width;
            for (LONG xx = r.left; xx < r.right; xx++) {
                UCHAR k = row[xx - x];
                if (!k)
                    continue;
                ULONG d = SurfaceGetPixel(s, xx, yy);
                if (k >= 15) {
                    SurfacePutPixel(s, xx, yy, (d & 0xFF000000u) | (pixel & 0xFFFFFF));
                    continue;
                }
                ULONG out = d & 0xFF000000u;
                for (int shift = 0; shift < 24; shift += 8) {
                    LONG b = (LONG)((d >> shift) & 0xFF), f = (LONG)((pixel >> shift) & 0xFF);
                    LONG v = ((b << 16) + (f >= b ? lighter[k] : darker[k]) * (f - b)) >> 16;
                    out |= (ULONG)v << shift;
                }
                SurfacePutPixel(s, xx, yy, out);
            }
        }
    }
}

void DrawGlyphSmooth(SURFACE *s, const REGION *clip, LONG x, LONG y, const GLYPH *g, ULONG pixel,
                     const GLYPH_SMOOTHING *st)
{
    if (g->Subpixel && g->SubWidth && g->SubHeight && surface_takes_clear_type(s)) {
        draw_subpixel(s, clip, x + g->SubLeft, y + g->SubTop, g->Subpixel, g->SubWidth, g->SubHeight, pixel, st);
        return;
    }
    if (g->Width && g->Height) {
        const UCHAR *cov = FontGlyphCoverage(g);
        if (cov && g->Gray)
            draw_gray(s,clip,x+g->Left,y+g->Top,cov,g->Width,g->Height,pixel);
        else if (cov)
            DrawCoverage(s, clip, x + g->Left, y + g->Top, cov, g->Width, g->Height, g->Width, pixel);
    }
}

void DrawGlyph(SURFACE *s, const REGION *clip, LONG x, LONG y, const GLYPH *g, ULONG pixel)
{
    GLYPH_SMOOTHING st = {};
    if (g->Subpixel && g->SubWidth && g->SubHeight && surface_takes_clear_type(s)) {
        DrawPrepareSmoothing(&st);
        draw_subpixel(s, clip, x + g->SubLeft, y + g->SubTop, g->Subpixel, g->SubWidth, g->SubHeight, pixel, &st);
        return;
    }
    DrawGlyphSmooth(s, clip, x, y, g, pixel, &st);
}

/*
 * tests whether a point is inside the ellipse with semi axes a and b around the origin, all in the same unit. for
 * large axes the squares are scaled down so the products fit in 64 bits.
 */
typedef struct ELLIPSE_TEST {
    ULONG64 A2, B2, Limit;
    UINT Shift;
} ELLIPSE_TEST;

static void ellipse_test_init(ELLIPSE_TEST *e, LONG a, LONG b)
{
    ULONG64 big = (ULONG64)(a > b ? a : b);
    UINT shift = 0;
    /* with the axes under 40000 the sum of two such products fits in 64 bits. */
    while ((big >> shift) > 40000)
        shift++;
    e->Shift = shift;
    ULONG64 sa = (ULONG64)a >> shift, sb = (ULONG64)b >> shift;
    e->A2 = sa * sa;
    e->B2 = sb * sb;
    e->Limit = e->A2 * e->B2;
}

/* grows with the distance from the center, compared against Limit. */
static ULONG64 ellipse_value(const ELLIPSE_TEST *e, LONG px, LONG py)
{
    ULONG64 x = (ULONG64)(px < 0 ? -px : px) >> e->Shift, y = (ULONG64)(py < 0 ? -py : py) >> e->Shift;
    return x * x * e->B2 + y * y * e->A2;
}

/*
 * anti-aliased rectangle whose corners are quarter ellipses with semi axes rx and ry, so an ellipse is its box with
 * the largest corners. an optional border of border_width pixels sits inside the rectangle, plus a fill. coverage
 * uses 4x4 supersampling, only on pixels the edge crosses.
 */
void DrawRoundRectAA(SURFACE *s, const REGION *clip, const RECT *rect, LONG rx, LONG ry, BOOLEAN filled, ULONG fill,
                     ULONG border, LONG border_width)
{
    LONG w = rect->right - rect->left, h = rect->bottom - rect->top;
    if (w <= 0 || h <= 0)
        return;
    rx = W32Min(rx, w / 2);
    ry = W32Min(ry, h / 2);
    BOOLEAN corners = rx > 0 && ry > 0;
    ELLIPSE_TEST outer_test, inner_test;
    LONG rin_x = rx - border_width, rin_y = ry - border_width;
    BOOLEAN has_inner = rin_x > 0 && rin_y > 0;
    if (corners) {
        ellipse_test_init(&outer_test, rx * 8, ry * 8);
        if (has_inner)
            ellipse_test_init(&inner_test, rin_x * 8, rin_y * 8);
    }
    for (ULONG i = 0; i < clip->Count; i++) {
        RECT r;
        if (!RectIntersect(&r, &clip->Rects[i], rect))
            continue;
        for (LONG y = r.top; y < r.bottom; y++) {
            for (LONG x = r.left; x < r.right; x++) {
                LONG lx = x - rect->left, ly = y - rect->top;
                /* the center of the corner the pixel is in, if it is in one. */
                LONG cx = lx < rx ? rx : lx >= w - rx ? w - rx : -1;
                LONG cy = ly < ry ? ry : ly >= h - ry ? h - ry : -1;
                ULONG outer = 16, inner = 16;
                if (cx >= 0 && cy >= 0 && corners) {
                    /* the pixel's nearest and farthest corners from the center, in 1/8 pixels. */
                    LONG near_x = (lx < cx ? cx - lx - 1 : lx - cx) * 8, far_x = near_x + 8;
                    LONG near_y = (ly < cy ? cy - ly - 1 : ly - cy) * 8, far_y = near_y + 8;
                    ULONG outer_hits = 16, inner_hits = 16;
                    if (ellipse_value(&outer_test, near_x, near_y) >= outer_test.Limit) {
                        outer_hits = 0;
                    } else if (ellipse_value(&outer_test, far_x, far_y) > outer_test.Limit) {
                        outer_hits = 0;
                        for (int sy = 0; sy < 4; sy++)
                            for (int sx = 0; sx < 4; sx++) {
                                LONG px = (lx * 8 + sx * 2 + 1) - cx * 8, py = (ly * 8 + sy * 2 + 1) - cy * 8;
                                if (ellipse_value(&outer_test, px, py) <= outer_test.Limit)
                                    outer_hits++;
                            }
                    }
                    if (!has_inner || ellipse_value(&inner_test, near_x, near_y) >= inner_test.Limit) {
                        inner_hits = 0;
                    } else if (ellipse_value(&inner_test, far_x, far_y) > inner_test.Limit) {
                        inner_hits = 0;
                        for (int sy = 0; sy < 4; sy++)
                            for (int sx = 0; sx < 4; sx++) {
                                LONG px = (lx * 8 + sx * 2 + 1) - cx * 8, py = (ly * 8 + sy * 2 + 1) - cy * 8;
                                if (ellipse_value(&inner_test, px, py) <= inner_test.Limit)
                                    inner_hits++;
                            }
                    }
                    outer = outer_hits;
                    inner = inner_hits;
                } else if (border_width > 0) {
                    BOOLEAN on_edge = lx < border_width || ly < border_width || lx >= w - border_width ||
                                      ly >= h - border_width;
                    inner = on_edge ? 0 : 16;
                }
                if (!border_width)
                    inner = outer;
                if (!outer)
                    continue;
                ULONG d = SurfaceGetPixel(s, x, y);
                /* the inner area takes the fill, the ring between takes the border. */
                ULONG fa = filled ? inner * 255 / 16 : 0, ba = (outer - inner) * 255 / 16;
                ULONG out_px = d;
                if (ba) {
                    ULONG inv = 255 - ba;
                    out_px = (div255(((border >> 16) & 0xFF) * ba + ((out_px >> 16) & 0xFF) * inv) << 16) |
                             (div255(((border >> 8) & 0xFF) * ba + ((out_px >> 8) & 0xFF) * inv) << 8) |
                             div255((border & 0xFF) * ba + (out_px & 0xFF) * inv);
                }
                if (fa) {
                    ULONG inv = 255 - fa;
                    out_px = (div255(((fill >> 16) & 0xFF) * fa + ((out_px >> 16) & 0xFF) * inv) << 16) |
                             (div255(((fill >> 8) & 0xFF) * fa + ((out_px >> 8) & 0xFF) * inv) << 8) |
                             div255((fill & 0xFF) * fa + (out_px & 0xFF) * inv);
                }
                SurfacePutPixel(s, x, y, out_px);
            }
        }
    }
}

/* ------------------------------------------------------------------ helpers for services */

typedef struct DRAW_CONTEXT {
    DC *Dc;
    REGION Clip;
} DRAW_CONTEXT;

static BOOLEAN begin_draw(HDC hdc, DRAW_CONTEXT *ctx)
{
    ctx->Dc = DcLookup(hdc);
    RgnInit(&ctx->Clip);
    if (!ctx->Dc || !ctx->Dc->Surface)
        return FALSE;
    if (DcHoldsStockBitmap(ctx->Dc))
        return TRUE;
    return DcGetClip(ctx->Dc, &ctx->Clip);
}

static void end_draw(DRAW_CONTEXT *ctx, const RECT *touched)
{
    if (ctx->Dc && ctx->Dc->Surface && touched) {
        if (!RectEmpty(touched))
            ctx->Dc->Flags |= DC_DREW;
        SurfaceMarkDrawn(ctx->Dc->Surface, touched, &ctx->Clip);
    }
    RgnFree(&ctx->Clip);
}

static RECT logical_rect_to_surface(DC *dc, LONG left, LONG top, LONG right, LONG bottom)
{
    return DcRectToSurface(dc, left, top, right, bottom);
}

/* rectangles, ellipses and round rectangles include their right and bottom edges in the advanced mode. */
static RECT shape_rect(DC *dc, LONG left, LONG top, LONG right, LONG bottom)
{
    RECT r = logical_rect_to_surface(dc, left, top, right, bottom);
    if (dc->State.GraphicsMode == GM_ADVANCED) {
        r.right++;
        r.bottom++;
    }
    return r;
}

static ULONG pen_pixel(DC *dc)
{
    PEN *p = dc->State.Pen;
    if (p->Header.Handle == GdiStockHandle(DC_PEN))
        return ColorToPixel(dc->State.PenColor);
    return ColorToPixel(p->Color);
}

/* ------------------------------------------------------------------ services */

BOOL NTAPI NtGdiPatBlt(HDC hdc, int x, int y, int width, int height, DWORD rop)
{
    UserEnter();
    DRAW_CONTEXT ctx;
    BOOL ok = FALSE;
    RECT r = {0, 0, 0, 0};
    if (begin_draw(hdc, &ctx)) {
        r = logical_rect_to_surface(ctx.Dc, x, y, x + width, y + height);
        DrawBrushRect(ctx.Dc, &ctx.Clip, &r, ctx.Dc->State.Brush, rop);
        ok = TRUE;
    } else if (ctx.Dc) {
        ok = TRUE;
    }
    end_draw(&ctx, &r);
    UserLeave();
    return ok;
}

static inline BOOLEAN blt_dcs_scaled(DC *d, DC *s)
{
    return (d && (DcIsScaled(d) || DcMirrorWidth(d))) || (s && DcIsScaled(s));
}

/* Keep the DC coordinate conversion but check the integer translations before
 * using either endpoint of a blit. Page transforms already clamp to LONG. */
static BOOLEAN blt_point(DC *dc, LONG *x, LONG *y)
{
    if (dc->State.HasPage) {
        DcLogicalToDevice(dc, x, y);
    } else {
        DcTransformPoint(dc, x, y);
        if (__builtin_sub_overflow(*x, dc->State.WindowOrg.x, x) ||
            __builtin_sub_overflow(*y, dc->State.WindowOrg.y, y) ||
            __builtin_add_overflow(*x, dc->State.ViewportOrg.x, x) ||
            __builtin_add_overflow(*y, dc->State.ViewportOrg.y, y))
            return FALSE;
    }
    LONG mirror = DcMirrorWidth(dc);
    if (mirror && __builtin_sub_overflow((LONG64)mirror - 1, *x, x))
        return FALSE;
    return !__builtin_add_overflow(*x, dc->Origin.x, x) && !__builtin_add_overflow(*y, dc->Origin.y, y);
}

static BOOL stretch_blt_locked(DRAW_CONTEXT *ctx, int x, int y, int width, int height, DC *src, int src_x, int src_y,
                               int src_width, int src_height, DWORD rop, RECT *dirty)
{
    if (!src || !src->Surface)
        return FALSE;
    LONG x0 = x, y0 = y, x1, y1;
    LONG sx0 = src_x, sy0 = src_y, sx1, sy1;
    if (__builtin_add_overflow(x, width, &x1) || __builtin_add_overflow(y, height, &y1) ||
        __builtin_add_overflow(src_x, src_width, &sx1) || __builtin_add_overflow(src_y, src_height, &sy1) ||
        !blt_point(ctx->Dc, &x0, &y0) || !blt_point(ctx->Dc, &x1, &y1) ||
        !blt_point(src, &sx0, &sy0) || !blt_point(src, &sx1, &sy1))
        return FALSE;
    /*
     * measured on windows 11: a mirrored dc shows the bits mirrored over the mirror of the rectangle, and with
     * LAYOUT_BITMAPORIENTATIONPRESERVED or NOMIRRORBITMAP as they are, one pixel to the left of it.
     */
    if (DcMirrorWidth(ctx->Dc) && ((ctx->Dc->State.Layout & LAYOUT_BITMAPORIENTATIONPRESERVED) || (rop & NOMIRRORBITMAP))) {
        LONG t = x0;
        x0 = x1;
        x1 = t;
    }
    /* measured on windows 11: a destination the other way round covers its start and not its end. */
    if (x0 > x1) {
        if (x0 == 0x7FFFFFFF)
            return FALSE;
        x0++;
        x1++;
    }
    if (y0 > y1) {
        if (y0 == 0x7FFFFFFF)
            return FALSE;
        y0++;
        y1++;
    }
    RECT dr = {x0, y0, x1, y1}, sr = {sx0, sy0, sx1, sy1};
    if (ScreenIsSurface(src->Surface))
        ScreenComposeFor(src->Surface, &(RECT){W32Min(sx0, sx1), W32Min(sy0, sy1), W32Max(sx0, sx1), W32Max(sy0, sy1)});
    BOOL ok = StretchSurface(ctx->Dc->Surface, &ctx->Clip, &dr, src->Surface, &sr, rop, ctx->Dc->State.StretchMode);
    *dirty = (RECT){W32Min(x0, x1), W32Min(y0, y1), W32Max(x0, x1), W32Max(y0, y1)};
    return ok;
}

static BOOL bitblt_locked(DRAW_CONTEXT *ctx, int x, int y, int width, int height, DC *src, int src_x, int src_y,
                          DWORD rop, BOOLEAN uses_src, RECT *r)
{
    if (!uses_src) {
        LONG right, bottom;
        if (__builtin_add_overflow(x, width, &right) || __builtin_add_overflow(y, height, &bottom))
            return FALSE;
        *r = logical_rect_to_surface(ctx->Dc, x, y, right, bottom);
        DrawBrushRect(ctx->Dc, &ctx->Clip, r, ctx->Dc->State.Brush, rop);
        return TRUE;
    }
    if (src && DcHoldsStockBitmap(src))
        return TRUE;
    if (!src || !src->Surface)
        return FALSE;
    LONG dx = x, dy = y, sx = src_x, sy = src_y;
    LONG right, bottom, src_right, src_bottom, ox, oy;
    if (!blt_point(ctx->Dc, &dx, &dy) || !blt_point(src, &sx, &sy) ||
        __builtin_add_overflow(dx, width, &right) || __builtin_add_overflow(dy, height, &bottom) ||
        __builtin_add_overflow(sx, width, &src_right) || __builtin_add_overflow(sy, height, &src_bottom) ||
        __builtin_sub_overflow(dx, sx, &ox) || __builtin_sub_overflow(dy, sy, &oy))
        return FALSE;
    if (ScreenIsSurface(src->Surface))
        ScreenComposeFor(src->Surface, &(RECT){sx, sy, src_right, src_bottom});
    /* Clip before translating so every offset lies within the checked endpoints. */
    RECT requested = {sx, sy, src_right, src_bottom};
    if (src->VisRgn.Count == 1 && ctx->Clip.Count == 1) {
        RECT sv;
        if (!RectIntersect(&sv, &src->VisRgn.Rects[0], &requested))
            return TRUE;
        RectOffset(&sv, ox, oy);
        RECT inter;
        if (!RectIntersect(&inter, &ctx->Clip.Rects[0], &sv)) {
            RgnClear(&ctx->Clip);
        } else {
            RgnSetRect(&ctx->Clip, &inter);
        }
    } else {
        REGION src_vis;
        RgnInit(&src_vis);
        BOOLEAN ok = RgnCombineRect(&src_vis, &src->VisRgn, &requested, RGN_AND);
        if (ok) {
            RgnOffset(&src_vis, ox, oy);
            ok = RgnCombine(&ctx->Clip, &ctx->Clip, &src_vis, RGN_AND);
        }
        RgnFree(&src_vis);
        if (!ok)
            return FALSE;
    }
    BOOL ok = BltSurface(ctx->Dc->Surface, &ctx->Clip, dx, dy, width, height, src->Surface, sx, sy, rop, ctx->Dc);
    *r = (RECT){dx, dy, right, bottom};
    return ok;
}

BOOL NTAPI NtGdiBitBlt(HDC hdst, int x, int y, int width, int height, HDC hsrc, int src_x, int src_y, DWORD rop,
                       DWORD bk_color, ULONG flags)
{
    (void)bk_color;
    (void)flags;
    UCHAR code = (UCHAR)(rop >> 16);
    BOOLEAN uses_src = ((code >> 2) & 0x33) != (code & 0x33);
    UserEnter();
    DRAW_CONTEXT ctx;
    BOOL ok = FALSE;
    RECT r = {0, 0, 0, 0};
    DC *src = hsrc ? DcLookup(hsrc) : nullptr;
    if (begin_draw(hdst, &ctx)) {
        if (uses_src && blt_dcs_scaled(ctx.Dc, src))
            ok = stretch_blt_locked(&ctx, x, y, width, height, src, src_x, src_y, width, height, rop, &r);
        else
            ok = bitblt_locked(&ctx, x, y, width, height, src, src_x, src_y, rop, uses_src, &r);
    } else if (ctx.Dc) {
        ok = TRUE;
    }
    end_draw(&ctx, &r);
    UserLeave();
    return ok;
}

BOOL NTAPI NtGdiStretchBlt(HDC hdst, int x, int y, int width, int height, HDC hsrc, int src_x, int src_y,
                           int src_width, int src_height, DWORD rop, DWORD bk_color)
{
    (void)bk_color;
    UserEnter();
    DRAW_CONTEXT ctx;
    BOOL ok = FALSE;
    RECT dirty = {0, 0, 0, 0};
    DC *src = hsrc ? DcLookup(hsrc) : nullptr;
    if (begin_draw(hdst, &ctx)) {
        if (width == src_width && height == src_height && !blt_dcs_scaled(ctx.Dc, src)) {
            UCHAR code = (UCHAR)(rop >> 16);
            BOOLEAN uses_src = ((code >> 2) & 0x33) != (code & 0x33);
            ok = bitblt_locked(&ctx, x, y, width, height, src, src_x, src_y, rop, uses_src, &dirty);
        } else {
            ok = stretch_blt_locked(&ctx, x, y, width, height, src, src_x, src_y, src_width, src_height, rop, &dirty);
        }
    } else if (ctx.Dc) {
        ok = TRUE;
    }
    end_draw(&ctx, &dirty);
    UserLeave();
    return ok;
}

BOOL NTAPI NtGdiAlphaBlend(HDC hdst, int x, int y, int width, int height, HDC hsrc, int src_x, int src_y,
                           int src_width, int src_height, BLENDFUNCTION blend, HANDLE transform)
{
    UserEnter();
    DRAW_CONTEXT ctx;
    BOOL ok = FALSE;
    RECT dirty = {0, 0, 0, 0};
    DC *src = DcLookup(hsrc);
    if (begin_draw(hdst, &ctx) && src && src->Surface) {
        RECT dr = logical_rect_to_surface(ctx.Dc, x, y, x + width, y + height);
        RECT sr = logical_rect_to_surface(src, src_x, src_y, src_x + src_width, src_y + src_height);
        if (ScreenIsSurface(src->Surface))
            ScreenComposeFor(src->Surface, &sr);
        RECT sb = {0, 0, src->Surface->Width, src->Surface->Height}, tmp;
        if (RectIntersect(&tmp, &sr, &sb) && tmp.left == sr.left && tmp.right == sr.right && tmp.top == sr.top &&
            tmp.bottom == sr.bottom)
            ok = AlphaBlendSurface(ctx.Dc->Surface, &ctx.Clip, &dr, src->Surface, &sr, blend);
        dirty = dr;
    } else if (ctx.Dc) {
        ok = TRUE;
    }
    end_draw(&ctx, &dirty);
    UserLeave();
    return ok;
}

/*
 * PlgBlt: the source rectangle lands on the parallelogram of three corners, upper left, upper right and lower left.
 * each pixel of it takes the source pixel its centre falls in, and a monochrome mask keeps only the pixels it has a 1
 * for.
 */
BOOL NTAPI NtGdiPlgBlt(HDC hdst, const POINT *user_points, HDC hsrc, int src_x, int src_y, int width, int height,
                       HBITMAP mask, int mask_x, int mask_y, DWORD bk_color)
{
    POINT pt[3];
    if (!user_points || !NT_SUCCESS(MimeCopyFromUser(pt, (PVOID)user_points, sizeof(pt))))
        return FALSE;
    UserEnter();
    DRAW_CONTEXT ctx;
    BOOL ok = FALSE;
    RECT dirty = {0, 0, 0, 0};
    DC *src = hsrc ? DcLookup(hsrc) : nullptr;
    SURFACE *m = mask ? SurfaceLookup(mask) : nullptr;
    BOOLEAN usable = src && src->Surface && width && height && (!mask || (m && m->Bpp == 1));
    if (usable && begin_draw(hdst, &ctx)) {
        DC *dc = ctx.Dc;
        SURFACE *ds = dc->Surface, *ss = src->Surface;
        if ((!ds->Bits && !SurfaceEnsureBits(ds)) || (!ss->Bits && !SurfaceEnsureBits(ss)) ||
            (m && !m->Bits && !SurfaceEnsureBits(m))) {
            end_draw(&ctx, &dirty);
            UserLeave();
            return FALSE;
        }
        LONG sx = src_x, sy = src_y;
        DcLogicalToSurface(src, &sx, &sy);
        if (ScreenIsSurface(ss))
            ScreenComposeFor(ss, &(RECT){sx, sy, sx + width, sy + height});
        for (int i = 0; i < 3; i++)
            DcLogicalToSurface(dc, &pt[i].x, &pt[i].y);
        double ax = pt[0].x, ay = pt[0].y, ux = pt[1].x - ax, uy = pt[1].y - ay, vx = pt[2].x - ax, vy = pt[2].y - ay;
        double det = ux * vy - uy * vx;
        POINT far = {pt[1].x + pt[2].x - pt[0].x, pt[1].y + pt[2].y - pt[0].y};
        RECT box = {W32Min(W32Min(pt[0].x, pt[1].x), W32Min(pt[2].x, far.x)), W32Min(W32Min(pt[0].y, pt[1].y), W32Min(pt[2].y, far.y)),
                    W32Max(W32Max(pt[0].x, pt[1].x), W32Max(pt[2].x, far.x)), W32Max(W32Max(pt[0].y, pt[1].y), W32Max(pt[2].y, far.y))};
        for (ULONG i = 0; det != 0 && i < ctx.Clip.Count; i++) {
            RECT r;
            if (!RectIntersect(&r, &ctx.Clip.Rects[i], &box))
                continue;
            for (LONG py = r.top; py < r.bottom; py++) {
                for (LONG px = r.left; px < r.right; px++) {
                    double dx = px + 0.5 - ax, dy = py + 0.5 - ay;
                    double u = (dx * vy - dy * vx) / det, v = (ux * dy - uy * dx) / det;
                    if (u < 0 || u >= 1 || v < 0 || v >= 1)
                        continue;
                    LONG ox = (LONG)(u * width), oy = (LONG)(v * height);
                    if (m) {
                        LONG mx = mask_x + ox, my = mask_y + oy;
                        if (mx < 0 || my < 0 || mx >= m->Width || my >= m->Height || !(SurfaceGetPixel(m, mx, my) & 0xFFFFFF))
                            continue;
                    }
                    LONG qx = sx + ox, qy = sy + oy;
                    if (qx < 0 || qy < 0 || qx >= ss->Width || qy >= ss->Height)
                        continue;
                    ULONG px_val = SurfaceGetPixel(ss, qx, qy);
                    if (ss->Bpp == 1 && ds->Bpp != 1)
                        px_val = ColorToPixel((px_val & 0xFFFFFF) ? dc->State.BkColor : dc->State.TextColor);
                    SurfacePutPixel(ds, px, py, px_val & 0xFFFFFF);
                }
            }
        }
        dirty = box;
        ok = det != 0;
    } else if (usable && ctx.Dc) {
        ok = TRUE;
    }
    if (usable)
        end_draw(&ctx, &dirty);
    UserLeave();
    (void)bk_color;
    return ok;
}

static BOOLEAN pen_step_on(const PEN *pen, ULONG step)
{
    UINT style = PenStyle(pen);
    switch (style) {
    case PS_DASH:
        return (step % 24) < 18;
    case PS_DOT:
    case PS_ALTERNATE:
        return (step & 1) == 0;
    case PS_DASHDOT: {
        ULONG p = step % 24;
        return p < 12 || (p >= 16 && p < 19);
    }
    case PS_DASHDOTDOT: {
        ULONG p = step % 24;
        return p < 10 || (p >= 13 && p < 15) || (p >= 18 && p < 20);
    }
    case PS_USERSTYLE:
        if (pen->StyleCount && pen->StyleTotal) {
            ULONG p = step % pen->StyleTotal;
            for (ULONG i = 0; i < pen->StyleCount; i++) {
                if (p < pen->Styles[i])
                    return (i & 1) == 0;
                p -= pen->Styles[i];
            }
        }
        return TRUE;
    default:
        return TRUE;
    }
}

/* bresenham in surface coordinates, last point excluded like gdi; step_io preserves dash phase across segments. */
void DrawLineStep(DC *dc, const REGION *clip, LONG x0, LONG y0, LONG x1, LONG y1, RECT *dirty, ULONG *step_io)
{
    PEN *pen = dc->State.Pen;
    UINT style = PenStyle(pen);
    if (style == PS_NULL)
        return;
    ULONG px = pen_pixel(dc);
    ULONG bk_px = ColorToPixel(dc->State.BkColor);
    LONG width = DcPenWidth(dc);
    BOOLEAN styled = style != PS_SOLID && style != PS_INSIDEFRAME;
    BOOLEAN opaque_gap = styled && width == 1 && dc->State.BkMode == OPAQUE;
    LONG dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y0 - y1 : y1 - y0;
    LONG sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx + dy;
    ULONG step = step_io ? *step_io : 0;
    while (x0 != x1 || y0 != y1) {
        BOOLEAN on = styled ? pen_step_on(pen, step) : TRUE;
        if (on || opaque_gap) {
            RECT r = {x0 - (width - 1) / 2, y0 - (width - 1) / 2, x0 - (width - 1) / 2 + width,
                      y0 - (width - 1) / 2 + width};
            DrawFillRectRop(dc->Surface, clip, &r, on ? px : bk_px, dc->State.Rop2);
            RectUnion(dirty, dirty, &r);
        }
        step++;
        LONG e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
    if (step_io)
        *step_io = step;
}

void DrawLine(DC *dc, const REGION *clip, LONG x0, LONG y0, LONG x1, LONG y1, RECT *dirty)
{
    DrawLineStep(dc, clip, x0, y0, x1, y1, dirty, nullptr);
}

/* while a path is open, drawing calls only record figures. */
static DC *path_dc(HDC hdc)
{
    DC *dc = DcLookup(hdc);
    return dc && DcIsPathOpen(dc) ? dc : nullptr;
}

BOOL NTAPI NtGdiLineTo(HDC hdc, int x, int y)
{
    UserEnter();
    DC *pdc = path_dc(hdc);
    if (pdc) {
        BOOL recorded = PathLineTo(pdc, x, y);
        pdc->State.CurrentPos = (POINT){x, y};
        UserLeave();
        return recorded;
    }
    DRAW_CONTEXT ctx;
    RECT dirty = {0, 0, 0, 0};
    BOOL ok = begin_draw(hdc, &ctx) || ctx.Dc;
    if (ctx.Dc && !RgnIsEmpty(&ctx.Clip)) {
        LONG x0 = ctx.Dc->State.CurrentPos.x, y0 = ctx.Dc->State.CurrentPos.y, x1 = x, y1 = y;
        DcLogicalToSurface(ctx.Dc, &x0, &y0);
        DcLogicalToSurface(ctx.Dc, &x1, &y1);
        DrawLine(ctx.Dc, &ctx.Clip, x0, y0, x1, y1, &dirty);
    }
    if (ctx.Dc)
        ctx.Dc->State.CurrentPos = (POINT){x, y};
    end_draw(&ctx, &dirty);
    UserLeave();
    return ok;
}

static void frame_rect_pen(DC *dc, const REGION *clip, const RECT *r, RECT *dirty)
{
    PEN *pen = dc->State.Pen;
    if (PenStyle(pen) == PS_NULL)
        return;
    LONG w = DcPenWidth(dc);
    ULONG px = pen_pixel(dc);
    RECT edges[4] = {
        {r->left, r->top, r->right, r->top + w},
        {r->left, r->bottom - w, r->right, r->bottom},
        {r->left, r->top, r->left + w, r->bottom},
        {r->right - w, r->top, r->right, r->bottom},
    };
    for (int i = 0; i < 4; i++)
        DrawFillRectRop(dc->Surface, clip, &edges[i], px, dc->State.Rop2);
    RectUnion(dirty, dirty, r);
}

BOOL NTAPI NtGdiRectangle(HDC hdc, int left, int top, int right, int bottom)
{
    UserEnter();
    DC *pdc = path_dc(hdc);
    if (pdc) {
        BOOL recorded = PathRectangle(pdc, left, top, right, bottom);
        UserLeave();
        return recorded;
    }
    DRAW_CONTEXT ctx;
    RECT dirty = {0, 0, 0, 0};
    BOOL ok = FALSE;
    if (begin_draw(hdc, &ctx)) {
        RECT r = shape_rect(ctx.Dc, left, top, right, bottom);
        LONG inset = PenStyle(ctx.Dc->State.Pen) == PS_NULL ? 0 : 1;
        /* with a null pen the rectangle shrinks by one pixel at the right and bottom. */
        RECT inner = r;
        if (!inset) {
            inner.right--;
            inner.bottom--;
        }
        DrawShapeBrushRect(ctx.Dc, &ctx.Clip, &inner, ctx.Dc->State.Brush, brush_rop(ctx.Dc));
        frame_rect_pen(ctx.Dc, &ctx.Clip, &r, &dirty);
        RectUnion(&dirty, &dirty, &inner);
        ok = TRUE;
    } else if (ctx.Dc) {
        ok = TRUE;
    }
    end_draw(&ctx, &dirty);
    UserLeave();
    return ok;
}

static BOOL draw_round_rect(HDC hdc, int left, int top, int right, int bottom, int width, int height, BOOLEAN ellipse)
{
    DRAW_CONTEXT ctx;
    RECT dirty = {0, 0, 0, 0};
    BOOL ok = FALSE;
    UserEnter();
    if (begin_draw(hdc, &ctx)) {
        RECT r = shape_rect(ctx.Dc, left, top, right, bottom);
        BRUSH *b = ctx.Dc->State.Brush;
        ULONG fill = b->Style == BS_NULL ? 0 : brush_pixel(ctx.Dc, b, 0, 0);
        PEN *p = ctx.Dc->State.Pen;
        LONG bw = PenStyle(p) == PS_NULL ? 0 : DcPenWidth(ctx.Dc);
        LONG rx, ry;
        if (ellipse) {
            rx = (r.right - r.left) / 2;
            ry = (r.bottom - r.top) / 2;
        } else {
            rx = DcScaleToDevice(ctx.Dc, width < 0 ? -width : width) / 2;
            ry = DcScaleToDevice(ctx.Dc, height < 0 ? -height : height) / 2;
        }
        if (b->Style == BS_NULL) {
            /* frame only: draw the border ring over the existing pixels. */
            REGION ring;
            RgnInit(&ring);
            RgnCopy(&ring, &ctx.Clip);
            DrawRoundRectAA(ctx.Dc->Surface, &ring, &r, rx, ry, FALSE, 0, pen_pixel(ctx.Dc), bw);
            RgnFree(&ring);
        } else if (b->Style == BS_HATCHED) {
            HRGN hrgn = NtGdiCreateRoundRectRgn(r.left, r.top, r.right + 1, r.bottom + 1, rx * 2, ry * 2);
            GDI_REGION *gr = hrgn ? (GDI_REGION *)GdiLookup(hrgn, GDI_TYPE_REGION) : nullptr;
            if (gr) {
                REGION c;
                RgnInit(&c);
                RgnCombine(&c, &ctx.Clip, &gr->Region, RGN_AND);
                DrawShapeBrushRect(ctx.Dc, &c, &r, b, brush_rop(ctx.Dc));
                RgnFree(&c);
                GdiDeleteObject(&gr->Header);
            }
            if (bw)
                DrawRoundRectAA(ctx.Dc->Surface, &ctx.Clip, &r, rx, ry, FALSE, 0, pen_pixel(ctx.Dc), bw);
        } else {
            DrawRoundRectAA(ctx.Dc->Surface, &ctx.Clip, &r, rx, ry, TRUE, fill, bw ? pen_pixel(ctx.Dc) : fill, bw);
        }
        dirty = r;
        ok = TRUE;
    } else if (ctx.Dc) {
        ok = TRUE;
    }
    end_draw(&ctx, &dirty);
    UserLeave();
    return ok;
}

BOOL NTAPI NtGdiRoundRect(HDC hdc, int left, int top, int right, int bottom, int width, int height)
{
    UserEnter();
    DC *pdc = path_dc(hdc);
    if (pdc) {
        /* a path keeps the rounded rectangle as a plain rectangle. */
        BOOL recorded = PathRectangle(pdc, left, top, right, bottom);
        UserLeave();
        return recorded;
    }
    UserLeave();
    return draw_round_rect(hdc, left, top, right, bottom, width, height, FALSE);
}

BOOL NTAPI NtGdiEllipse(HDC hdc, int left, int top, int right, int bottom)
{
    UserEnter();
    DC *pdc = path_dc(hdc);
    if (pdc) {
        BOOL recorded = PathEllipse(pdc, left, top, right, bottom);
        UserLeave();
        return recorded;
    }
    UserLeave();
    return draw_round_rect(hdc, left, top, right, bottom, 0, 0, TRUE);
}

/* flattens one cubic bezier from p0 into 16 segments, in surface coordinates. */
static void draw_bezier(DC *dc, const REGION *clip, POINT p0, const POINT *c, RECT *dirty, ULONG *step_io)
{
    LONG px = p0.x, py = p0.y;
    for (int s = 1; s <= 16; s++) {
        LONG64 t = s, u = 16 - s, d = 16 * 16 * 16;
        LONG64 x = u * u * u * p0.x + 3 * u * u * t * c[0].x + 3 * u * t * t * c[1].x + t * t * t * c[2].x;
        LONG64 y = u * u * u * p0.y + 3 * u * u * t * c[0].y + 3 * u * t * t * c[1].y + t * t * t * c[2].y;
        LONG nx = (LONG)((x + d / 2) / d), ny = (LONG)((y + d / 2) / d);
        DrawLineStep(dc, clip, px, py, nx, ny, dirty, step_io);
        px = nx;
        py = ny;
    }
}

static void to_surface(DC *dc, POINT *pts, ULONG n)
{
    for (ULONG i = 0; i < n; i++)
        DcLogicalToSurface(dc, &pts[i].x, &pts[i].y);
}

static void record_path(DC *dc, POINT *pts, const ULONG *counts, ULONG count, int function)
{
    ULONG base = 0;
    for (ULONG i = 0; i < count; i++) {
        ULONG n = counts[i];
        POINT *p = pts + base;
        switch (function) {
        case MIME_POLY_POLYGON:
            PathPolygon(dc, p, n, TRUE);
            break;
        case MIME_POLY_POLYLINE:
            PathPolygon(dc, p, n, FALSE);
            break;
        case MIME_POLY_BEZIER:
            if (n) {
                PathPolygon(dc, p, 1, FALSE);
                PathBezierTo(dc, p + 1, (n - 1) / 3 * 3);
            }
            break;
        case MIME_POLY_LINETO:
            for (ULONG k = 0; k < n; k++)
                PathLineTo(dc, p[k].x, p[k].y);
            if (n)
                dc->State.CurrentPos = p[n - 1];
            break;
        case MIME_POLY_BEZIERTO:
            PathBezierTo(dc, p, n / 3 * 3);
            if (n >= 3)
                dc->State.CurrentPos = p[n / 3 * 3 - 1];
            break;
        }
        base += n;
    }
}

/* polygons are filled with the brush and outlined with the pen; the other functions draw lines and curves. */
ULONG NTAPI NtGdiPolyPolyDraw(HDC hdc, POINT *user_points, ULONG *user_counts, ULONG count, int function)
{
    if (count == 0 || count > 1024 || function < MIME_POLY_POLYGON || function > MIME_POLY_BEZIERTO)
        return 0;
    ULONG counts[1024];
    if (!NT_SUCCESS(MimeCopyFromUser(counts, user_counts, count * sizeof(ULONG))))
        return 0;
    ULONG total = 0;
    for (ULONG i = 0; i < count; i++) {
        total += counts[i];
        if (total > 65536)
            return 0;
    }
    if ((function == MIME_POLY_BEZIER && (counts[0] < 1 || (counts[0] - 1) % 3)) ||
        (function == MIME_POLY_BEZIERTO && counts[0] % 3))
        return 0;
    POINT *pts = W32Alloc(total * sizeof(POINT) + 1);
    if (!pts || !NT_SUCCESS(MimeCopyFromUser(pts, user_points, total * sizeof(POINT)))) {
        W32Free(pts);
        return 0;
    }
    UserEnter();
    DC *pdc = path_dc(hdc);
    if (pdc) {
        record_path(pdc, pts, counts, count, function);
        UserLeave();
        W32Free(pts);
        return 1;
    }
    DRAW_CONTEXT ctx;
    RECT dirty = {0, 0, 0, 0};
    BOOL ok = FALSE;
    POINT cur = {0, 0};
    BOOLEAN have_dc = begin_draw(hdc, &ctx);
    if (ctx.Dc) {
        cur = ctx.Dc->State.CurrentPos;
        if (function == MIME_POLY_LINETO && total)
            ctx.Dc->State.CurrentPos = pts[total - 1];
        else if (function == MIME_POLY_BEZIERTO && total >= 3)
            ctx.Dc->State.CurrentPos = pts[total / 3 * 3 - 1];
        ok = TRUE;
    }
    if (have_dc) {
        DC *dc = ctx.Dc;
        if (function == MIME_POLY_POLYGON && dc->State.Brush->Style != BS_NULL) {
            POINT *spts = W32Alloc(total * sizeof(POINT) + 1);
            if (spts) {
                memcpy(spts, pts, total * sizeof(POINT));
                to_surface(dc, spts, total);
                REGION area, c;
                RgnInit(&area);
                RgnInit(&c);
                if (RgnFromPolygons(&area, spts, counts, count,
                                    dc->State.PolyFillMode == WINDING ? WINDING : ALTERNATE)) {
                    RgnCombine(&c, &ctx.Clip, &area, RGN_AND);
                    if (!RgnIsEmpty(&c)) {
                        DrawShapeBrushRect(dc, &c, &c.Extents, dc->State.Brush, brush_rop(dc));
                        RectUnion(&dirty, &dirty, &c.Extents);
                    }
                }
                RgnFree(&area);
                RgnFree(&c);
                W32Free(spts);
            }
        }
        DcLogicalToSurface(dc, &cur.x, &cur.y);
        to_surface(dc, pts, total);
        ULONG base = 0;
        for (ULONG i = 0; i < count; i++) {
            ULONG n = counts[i];
            POINT *p = pts + base;
            ULONG step = 0;
            switch (function) {
            case MIME_POLY_POLYGON:
            case MIME_POLY_POLYLINE:
                for (ULONG k = 0; k + 1 < n; k++)
                    DrawLineStep(dc, &ctx.Clip, p[k].x, p[k].y, p[k + 1].x, p[k + 1].y, &dirty, &step);
                if (function == MIME_POLY_POLYGON && n > 2)
                    DrawLineStep(dc, &ctx.Clip, p[n - 1].x, p[n - 1].y, p[0].x, p[0].y, &dirty, &step);
                break;
            case MIME_POLY_LINETO:
                for (ULONG k = 0; k < n; k++) {
                    DrawLineStep(dc, &ctx.Clip, cur.x, cur.y, p[k].x, p[k].y, &dirty, &step);
                    cur = p[k];
                }
                break;
            case MIME_POLY_BEZIER:
                for (ULONG k = 1; k + 2 < n; k += 3)
                    draw_bezier(dc, &ctx.Clip, p[k - 1], p + k, &dirty, &step);
                break;
            case MIME_POLY_BEZIERTO:
                for (ULONG k = 0; k + 2 < n; k += 3) {
                    draw_bezier(dc, &ctx.Clip, cur, p + k, &dirty, &step);
                    cur = p[k + 2];
                }
                break;
            }
            base += n;
        }
    }
    end_draw(&ctx, &dirty);
    UserLeave();
    W32Free(pts);
    return ok;
}

COLORREF NTAPI NtGdiSetPixel(HDC hdc, int x, int y, COLORREF color)
{
    UserEnter();
    DRAW_CONTEXT ctx;
    COLORREF result = CLR_INVALID;
    RECT dirty = {0, 0, 0, 0};
    if (begin_draw(hdc, &ctx)) {
        LONG sx = x, sy = y;
        DcLogicalToSurface(ctx.Dc, &sx, &sy);
        if (RgnPtIn(&ctx.Clip, sx, sy)) {
            SurfacePutPixel(ctx.Dc->Surface, sx, sy, ColorToPixel(color));
            result = PixelToColor(SurfaceGetPixel(ctx.Dc->Surface, sx, sy));
            dirty = (RECT){sx, sy, sx + 1, sy + 1};
        }
    }
    end_draw(&ctx, &dirty);
    UserLeave();
    return result;
}

/*
 * measured on windows 11: the fill spreads to the four neighbours of a pixel and never across a corner, stays in
 * the clip, and is drawn with the brush through the drawing mode. FLOODFILLBORDER takes the pixels that are not of
 * the color, any other kind those of it. a start that is out of the clip or does not qualify is FALSE.
 */
BOOL NTAPI NtGdiExtFloodFill(HDC hdc, int x, int y, COLORREF color, UINT kind)
{
    UserEnter();
    DRAW_CONTEXT ctx;
    BOOL ok = FALSE;
    RECT dirty = {0, 0, 0, 0};
    if (begin_draw(hdc, &ctx)) {
        DC *dc = ctx.Dc;
        SURFACE *s = dc->Surface;
        LONG sx = x, sy = y;
        DcLogicalToSurface(dc, &sx, &sy);
        RECT box = ctx.Clip.Extents, whole = {0, 0, s->Width, s->Height};
        BOOLEAN some = !RgnIsEmpty(&ctx.Clip) && RectIntersect(&box, &box, &whole);
        LONG w = some ? box.right - box.left : 0, h = some ? box.bottom - box.top : 0;
        ULONG mask = s->Bpp >= 24 ? 0xFFFFFF : 0xFFFFFFFF, want = ColorToPixel(color) & mask;
        BOOLEAN surface = kind != FLOODFILLBORDER, simple = ctx.Clip.Count == 1;
        /* 1 for a pixel that qualifies, 2 once it is taken. */
        SIZE_T cells = (SIZE_T)w * (SIZE_T)h;
        PUCHAR state = some && cells && cells <= 0x10000000 ? W32Alloc(cells) : nullptr;
        ULONG capacity = 256, depth = 0;
        POINT *stack = state ? W32Alloc(capacity * sizeof(POINT)) : nullptr;
        if (stack) {
            for (LONG py = 0; py < h; py++) {
                for (LONG px = 0; px < w; px++) {
                    BOOLEAN same = (SurfaceGetPixel(s, box.left + px, box.top + py) & mask) == want;
                    state[py * w + px] = same == surface && (simple || RgnPtIn(&ctx.Clip, box.left + px, box.top + py));
                }
            }
            LONG fx = sx - box.left, fy = sy - box.top;
            /* a kind past FLOODFILLSURFACE fills like it, and takes the start whatever its color. */
            if (kind > FLOODFILLSURFACE && fx >= 0 && fy >= 0 && fx < w && fy < h &&
                (simple || RgnPtIn(&ctx.Clip, sx, sy)))
                state[fy * w + fx] = 1;
            if (fx >= 0 && fy >= 0 && fx < w && fy < h && state[fy * w + fx] == 1) {
                ok = TRUE;
                stack[depth++] = (POINT){fx, fy};
            }
            REGION run;
            RgnInit(&run);
            BRUSH *brush = dc->State.Brush;
            while (depth) {
                POINT at = stack[--depth];
                PUCHAR row = state + at.y * w;
                if (row[at.x] != 1)
                    continue;
                LONG left = at.x, right = at.x + 1;
                while (left > 0 && row[left - 1] == 1)
                    left--;
                while (right < w && row[right] == 1)
                    right++;
                memset(row + left, 2, (SIZE_T)(right - left));
                RECT r = {box.left + left, box.top + at.y, box.left + right, box.top + at.y + 1};
                if (brush && brush->Style != BS_NULL && RgnSetRect(&run, &r))
                    brush_rect(dc, &run, &r, brush, brush_rop(dc), TRUE);
                dirty = dirty.right > dirty.left ? (RECT){W32Min(dirty.left, r.left), W32Min(dirty.top, r.top),
                                                          W32Max(dirty.right, r.right), W32Max(dirty.bottom, r.bottom)}
                                                 : r;
                for (LONG ny = at.y - 1; ny <= at.y + 1; ny += 2) {
                    if (ny < 0 || ny >= h)
                        continue;
                    PUCHAR next = state + ny * w;
                    for (LONG px = left; px < right; px++) {
                        if (next[px] != 1 || (px > left && next[px - 1] == 1))
                            continue;
                        if (depth == capacity) {
                            POINT *grown = W32Alloc((SIZE_T)capacity * 2 * sizeof(POINT));
                            if (!grown) {
                                ok = FALSE;
                                depth = 0;
                                break;
                            }
                            memcpy(grown, stack, capacity * sizeof(POINT));
                            W32Free(stack);
                            stack = grown;
                            capacity *= 2;
                        }
                        stack[depth++] = (POINT){px, ny};
                    }
                }
            }
            RgnFree(&run);
        }
        W32Free(stack);
        W32Free(state);
    }
    end_draw(&ctx, dirty.right > dirty.left ? &dirty : nullptr);
    UserLeave();
    return ok;
}

COLORREF NTAPI NtGdiGetPixel(HDC hdc, int x, int y)
{
    UserEnter();
    DC *dc = DcLookup(hdc);
    COLORREF result = CLR_INVALID;
    if (dc && dc->Surface && !DcHoldsStockBitmap(dc)) {
        LONG sx = x, sy = y;
        DcLogicalToSurface(dc, &sx, &sy);
        if (RgnPtIn(&dc->VisRgn, sx, sy) && sx < dc->Surface->Width && sy < dc->Surface->Height) {
            if (ScreenIsSurface(dc->Surface))
                ScreenComposeFor(dc->Surface, &(RECT){sx, sy, sx + 1, sy + 1});
            result = PixelToColor(SurfaceGetPixel(dc->Surface, sx, sy));
        }
    }
    UserLeave();
    return result;
}

static BOOL fill_region(HDC hdc, HRGN region, HBRUSH hbrush, int frame_w, int frame_h, BOOLEAN invert)
{
    UserEnter();
    DRAW_CONTEXT ctx;
    BOOL ok = FALSE;
    RECT dirty = {0, 0, 0, 0};
    GDI_REGION *r = (GDI_REGION *)GdiLookup(region, GDI_TYPE_REGION);
    BRUSH *b = hbrush ? (BRUSH *)GdiLookup(hbrush, GDI_TYPE_BRUSH) : nullptr;
    if (begin_draw(hdc, &ctx) && r && (b || invert)) {
        REGION area;
        RgnInit(&area);
        RgnCopy(&area, &r->Region);
        if (frame_w || frame_h) {
            /* the frame is the region minus the region eroded by the frame size. */
            REGION inner, shifted;
            RgnInit(&inner);
            RgnInit(&shifted);
            RgnCopy(&inner, &r->Region);
            LONG offs[4][2] = {{frame_w, 0}, {-frame_w, 0}, {0, frame_h}, {0, -frame_h}};
            for (int k = 0; k < 4; k++) {
                RgnCopy(&shifted, &r->Region);
                RgnOffset(&shifted, offs[k][0], offs[k][1]);
                RgnCombine(&inner, &inner, &shifted, RGN_AND);
            }
            RgnCombine(&area, &area, &inner, RGN_DIFF);
            RgnFree(&inner);
            RgnFree(&shifted);
        }
        if (DcIsScaled(ctx.Dc)) {
            /* the region is logical: its rectangles go through the transform. */
            XFORM m;
            DcGetXform(ctx.Dc, &m);
            m.eDx += (float)ctx.Dc->Origin.x;
            m.eDy += (float)ctx.Dc->Origin.y;
            REGION copy;
            RgnInit(&copy);
            RgnCopy(&copy, &area);
            RgnTransform(&area, copy.Rects, copy.Count, &m);
            RgnFree(&copy);
        } else {
            LONG ox = 0, oy = 0;
            DcLogicalToDevice(ctx.Dc, &ox, &oy);
            RgnOffset(&area, ox, oy);
            /* measured on windows 11: a mirrored dc fills a region one pixel left of its mirror image. */
            if (DcMirrorWidth(ctx.Dc)) {
                DcMirrorRegion(ctx.Dc, &area);
                RgnOffset(&area, -1, 0);
            }
            RgnOffset(&area, ctx.Dc->Origin.x, ctx.Dc->Origin.y);
        }
        RgnCombine(&ctx.Clip, &ctx.Clip, &area, RGN_AND);
        if (invert)
            DrawFillRectRop(ctx.Dc->Surface, &ctx.Clip, &area.Extents, 0, R2_NOT);
        else
            DrawShapeBrushRect(ctx.Dc, &ctx.Clip, &area.Extents, b, PATCOPY);
        dirty = area.Extents;
        RgnFree(&area);
        ok = TRUE;
    }
    end_draw(&ctx, &dirty);
    UserLeave();
    return ok;
}

BOOL NTAPI NtGdiFillRgn(HDC hdc, HRGN region, HBRUSH brush)
{
    return fill_region(hdc, region, brush, 0, 0, FALSE);
}

BOOL NTAPI NtGdiFrameRgn(HDC hdc, HRGN region, HBRUSH brush, int width, int height)
{
    return fill_region(hdc, region, brush, width, height, FALSE);
}

BOOL NTAPI NtGdiInvertRgn(HDC hdc, HRGN region)
{
    return fill_region(hdc, region, nullptr, 0, 0, TRUE);
}
