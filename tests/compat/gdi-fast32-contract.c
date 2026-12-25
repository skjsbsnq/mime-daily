#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>

int _fltused;
static int failures;
static void check(BOOL ok, const char *s)
{
    HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
    WriteFile(o, s, lstrlenA(s), 0, 0);
    WriteFile(o, "\r\n", 2, 0, 0);
    failures += !ok;
}

#define SRC_W 13
#define SRC_H 7
#define DST_W 48
#define DST_H 32

typedef struct STRETCH_CASE {
    int sx, sy, sw, sh, dx, dy, dw, dh;
    int clip, cl, ct, cr, cb;
} STRETCH_CASE;

static const STRETCH_CASE cases[] = {
    {0, 0, 13, 7, 0, 0, 13, 7, 0, 0, 0, 0, 0},
    {0, 0, 13, 7, 5, 3, 13, 7, 1, 2, 2, 10, 8},
    {0, 0, 13, 7, 4, 2, 37, 19, 1, 6, 4, 34, 18},
    {0, 0, 13, 7, 1, 1, 5, 3, 0, 0, 0, 0, 0},
    {0, 0, 13, 7, 2, 5, 29, 7, 0, 0, 0, 0, 0},
    {0, 0, 13, 7, 3, 1, 13, 17, 0, 0, 0, 0, 0},
    {3, 2, 5, 3, 7, 4, 11, 7, 1, 8, 5, 15, 10},
    {0, 0, 13, 7, 10, 8, 26, 14, 0, 0, 0, 0, 0},
    {1, 1, 12, 6, 3, 4, 24, 13, 1, 4, 5, 26, 14},
    {1, 0, 12, 7, 1, 2, 6, 3, 0, 0, 0, 0, 0},
    {0, 1, 12, 6, 0, 0, 6, 13, 1, 1, 0, 6, 12},
    {0, 0, 13, 7, -3, -1, 26, 14, 1, 0, 0, 1, 13},
};

/* Match the existing clamp even for a color byte larger than its alpha.
 * A zero effective alpha leaves its destination pixel fully unchanged. */
static DWORD over(DWORD src, DWORD dst, DWORD opacity)
{
    DWORD a = (src >> 24) * opacity / 255;
    if (!a)
        return dst;
    DWORD result = 0;
    for (int shift = 0; shift <= 24; shift += 8) {
        DWORD s = ((src >> shift) & 255) * opacity / 255;
        DWORD d = ((dst >> shift) & 255) * (255 - a) / 255;
        result |= (s + d > 255 ? 255 : s + d) << shift;
    }
    return result;
}

static void test_alpha_pairs(HDC src_dc, HDC dst_dc, DWORD *src, DWORD *dst)
{
    static const DWORD values[] = {
        0x00000000u, 0x01010101u, 0x80FF10FFu, 0x00000000u, 0xFF998877u, 0xFF010203u, 0x0180FFFFu,
        0xFEFFFFFFu, 0x40010203u, 0x80402010u, 0x00000000u, 0x00000000u, 0xC0908070u,
    };
    static const BYTE opacity[] = {1, 127, 128, 254, 255};
    for (int i = 0; i < SRC_W; i++)
        src[i] = values[i];
    for (unsigned c = 0; c < sizeof(opacity); c++) {
        for (int scaled = 0; scaled <= 1; scaled++) {
            int width = scaled ? 2 * SRC_W : SRC_W;
            for (int i = 0; i < DST_W; i++)
                dst[i] = 0x7FFEDCBAu;
            GdiFlush();
            BLENDFUNCTION bf = {AC_SRC_OVER, 0, opacity[c], AC_SRC_ALPHA};
            BOOL ok = GdiAlphaBlend(dst_dc, 1, 0, width, 1, src_dc, 0, 0, SRC_W, 1, bf);
            GdiFlush();
            for (int x = 0; x < DST_W; x++) {
                DWORD want = 0x7FFEDCBAu;
                if (x >= 1 && x <= width)
                    want = over(values[(x - 1) / (scaled + 1)], want, opacity[c]);
                if (dst[x] != want)
                    ok = FALSE;
            }
            check(ok, "32bpp alpha pairs saturate channels and preserve transparent pixels and guards");
        }
    }
}

/* Top-down and bottom-up reads, including in-place flips. The reference
 * treats CreateBitmap as word-aligned and CreateDIBSection as dword-aligned. */
static BOOL read_pixels(HDC dc, int w, int bpp, BOOL dib, BOOL top)
{
    enum { h = 7 };
    BYTE data[64 * h], got[64 * h + 2];
    int n = bpp / 8, pitch = (w * n + 3) & ~3, src_pitch = dib ? pitch : (w * n + 1) & ~1;
    for (int i = 0; i < src_pitch * h; i++)
        data[i] = (BYTE)(i * 37 + 51);
    BITMAPINFO bi = {.bmiHeader = {sizeof(BITMAPINFOHEADER), w, top ? -h : h, 1, (WORD)bpp, BI_RGB}};
    BYTE *bits = 0;
    HBITMAP bm = dib ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&bits, 0, 0)
                     : CreateBitmap(w, h, 1, bpp, data);
    if (!bm || (dib && !bits))
        return FALSE;
    BOOL ok = TRUE;
    if (dib)
        for (int i = 0; i < src_pitch * h; i++)
            bits[i] = data[i];

    for (int dir = 0; dir < 2 && ok; dir++) {
        bi.bmiHeader.biHeight = dir ? -h : h;
        for (int start = 0; start <= h; start++) {
            int want = (start & 1) ? 3 : h + 1;
            int rows = want > h - start ? h - start : want;
            for (int j = 0; j < (int)sizeof(got); j++)
                got[j] = 0x5a;
            if (GetDIBits(dc, bm, start, want, got + 1, &bi, DIB_RGB_COLORS) != rows)
                ok = FALSE;
            for (int i = 0; i < rows; i++) {
                int y = h - 1 - start - (dir ? rows - i - 1 : i);
                int row = top ? y : h - 1 - y;
                for (int x = 0; x < pitch; x++) {
                    BYTE expected = x < w * n ? data[row * src_pitch + x] : 0;
                    if (got[1 + pitch * i + x] != expected)
                        ok = FALSE;
                }
            }
            if (got[0] != 0x5a || got[1 + rows * pitch] != 0x5a)
                ok = FALSE;
        }
    }
    if (dib) {
        bi.bmiHeader.biHeight = top ? h : -h;
        if (GetDIBits(dc, bm, 0, h, bits, &bi, DIB_RGB_COLORS) != h)
            ok = FALSE;
        for (int i = 0; i < h; i++)
            for (int j = 0; j < pitch; j++)
                if (bits[i * pitch + j] != (j < w * n ? data[(h - 1 - i) * pitch + j] : 0))
                    ok = FALSE;
    }
    DeleteObject(bm);
    return ok;
}

/* A second view aliases the pixels even though its address is different. */
static void test_section_read(HDC dc)
{
    enum { w = 17, h = 9, size = w * h * sizeof(DWORD) };
    HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, size, nullptr);
    BITMAPINFO bi = {.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB}};
    DWORD *src = nullptr;
    HBITMAP bm = section ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&src, section, 0) : nullptr;
    DWORD *dst = section ? MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, size) : nullptr;
    BOOL ok = bm && src && dst && dst != src;
    if (ok) {
        for (int i = 0; i < w * h; i++)
            src[i] = 0x80402010u + i;
        bi.bmiHeader.biHeight = h;
        ok = GetDIBits(dc, bm, 0, h, dst, &bi, DIB_RGB_COLORS) == h;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                if (dst[y * w + x] != 0x80402010u + (h - 1 - y) * w + x)
                    ok = FALSE;
    }
    check(ok, "GetDIBits snapshots shared section pixels before reversing rows");
    if (dst)
        UnmapViewOfFile(dst);
    if (bm)
        DeleteObject(bm);
    if (section)
        CloseHandle(section);
}

static void test_read_pixels(HDC dc)
{
    for (int depth = 24; depth <= 32; depth += 8) {
        BOOL ok = TRUE;
        for (int w = 1; w <= 16; w++)
            if (!read_pixels(dc, w, depth, FALSE, TRUE) || !read_pixels(dc, w, depth, TRUE, TRUE) ||
                !read_pixels(dc, w, depth, TRUE, FALSE))
                ok = FALSE;
        check(ok, depth == 24 ? "24bpp GetDIBits rows, padding, aliasing and guards"
                              : "32bpp GetDIBits rows, alpha, aliasing and guards");
    }
}

void mainCRTStartup(void)
{
    HDC src_dc = CreateCompatibleDC(0), dst_dc = CreateCompatibleDC(0);
    BITMAPINFO si = {.bmiHeader = {sizeof(BITMAPINFOHEADER), SRC_W, -SRC_H, 1, 32, BI_RGB}};
    BITMAPINFO di = {.bmiHeader = {sizeof(BITMAPINFOHEADER), DST_W, -DST_H, 1, 32, BI_RGB}};
    DWORD *src = 0, *dst = 0;
    HBITMAP src_bmp = CreateDIBSection(src_dc, &si, 0, (void **)&src, 0, 0);
    HBITMAP dst_bmp = CreateDIBSection(dst_dc, &di, 0, (void **)&dst, 0, 0);
    if (!src_dc || !dst_dc || !src_bmp || !dst_bmp || !src || !dst) {
        check(FALSE, "create 32bpp source and destination DIB sections");
        ExitProcess(1);
    }
    HGDIOBJ old_src = SelectObject(src_dc, src_bmp), old_dst = SelectObject(dst_dc, dst_bmp);
    for (int i = 0; i < SRC_W * SRC_H; i++)
        src[i] = 0x80000000u ^ (DWORD)(i * 0x01020304u) ^ (DWORD)(i << 12);
    GdiFlush();
    for (unsigned c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        const STRETCH_CASE *t = &cases[c];
        for (int i = 0; i < DST_W * DST_H; i++)
            dst[i] = 0x40506070u + (DWORD)(i * 3);
        GdiFlush();
        HRGN clip = 0;
        if (t->clip) {
            clip = CreateRectRgn(t->cl, t->ct, t->cr, t->cb);
            SelectClipRgn(dst_dc, clip);
        }
        BOOL ok = StretchBlt(dst_dc, t->dx, t->dy, t->dw, t->dh, src_dc, t->sx, t->sy, t->sw, t->sh, SRCCOPY);
        GdiFlush();
        if (t->clip) {
            SelectClipRgn(dst_dc, 0);
            DeleteObject(clip);
        }
        BOOL match = ok;
        for (int y = 0; y < DST_H && match; y++) {
            for (int x = 0; x < DST_W; x++) {
                DWORD want = 0x40506070u + (DWORD)((y * DST_W + x) * 3);
                BOOL inside = x >= t->dx && x < t->dx + t->dw && y >= t->dy && y < t->dy + t->dh;
                if (t->clip && !(x >= t->cl && x < t->cr && y >= t->ct && y < t->cb))
                    inside = FALSE;
                if (inside) {
                    int sxx = t->sx + ((2 * (x - t->dx) + 1) * t->sw) / (2 * t->dw);
                    int syy = t->sy + ((2 * (y - t->dy) + 1) * t->sh) / (2 * t->dh);
                    want = src[syy * SRC_W + sxx];
                }
                if (dst[y * DST_W + x] != want) {
                    match = FALSE;
                    break;
                }
            }
        }
        char msg[96] = "StretchBlt 32bpp case matches center-sampled pixels";
        check(match, msg);
    }
    test_read_pixels(src_dc);
    test_section_read(src_dc);
    test_alpha_pairs(src_dc, dst_dc, src, dst);
    SelectObject(src_dc, old_src);
    SelectObject(dst_dc, old_dst);
    DeleteObject(src_bmp);
    DeleteObject(dst_bmp);
    DeleteDC(src_dc);
    DeleteDC(dst_dc);
    check(!failures, "GDI FAST32 CONTRACT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
