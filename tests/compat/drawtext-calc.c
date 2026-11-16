/* DT_CALCRECT measures the whole text even with an ellipsis flag; the ellipsis only shortens a draw. */
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
static int fail;
static void out(const char *s){DWORD n = 0, w; while (s[n]) n++; WriteFile(GetStdHandle((DWORD)-11), s, n, &w, 0);}
static void check(const char *what, int ok){if (!ok){out("FAIL ");out(what);out("\r\n");fail = 1;}}
void mainCRTStartup(void)
{
    HDC dc = GetDC(0);
    if (!dc) { out("FAIL no dc\r\n"); ExitProcess(1); }
    const WCHAR *texts[] = {
        L"指定圆的圆心或 [三点(3P) 两点(2P) 切点、切点、半径(T)]:",
        L"Specify center point for circle or [3P/2P/Ttr (tan tan radius)]:",
        L"ABC",
    };
    for (int i = 0; i < 3; i++) {
        RECT plain = {0, 0, 4, 200}, ellipsis = {0, 0, 4, 200};
        int hp = DrawTextW(dc, texts[i], -1, &plain, DT_CALCRECT | DT_SINGLELINE);
        int he = DrawTextW(dc, texts[i], -1, &ellipsis, DT_CALCRECT | DT_SINGLELINE | DT_END_ELLIPSIS);
        check("height differs", hp == he);
        check("ellipsis shrank the calc rect", plain.right == ellipsis.right);
        check("calc width implausible", plain.right > 10);
    }
    RECT draw = {0, 0, 30, 40};
    int h = DrawTextW(dc, texts[0], -1, &draw, DT_SINGLELINE | DT_END_ELLIPSIS);
    check("ellipsis draw returned no height", h > 0);
    ReleaseDC(0, dc);
    if (!fail) out("drawtext-calc: PASS\r\n");
    ExitProcess(fail);
}
