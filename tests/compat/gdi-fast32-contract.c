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
};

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
    SelectObject(src_dc, old_src);
    SelectObject(dst_dc, old_dst);
    DeleteObject(src_bmp);
    DeleteObject(dst_bmp);
    DeleteDC(src_dc);
    DeleteDC(dst_dc);
    check(!failures, "GDI FAST32 CONTRACT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
