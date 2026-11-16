/* AutoCAD borrows a fresh tooltip's font for its dynamic-input measuring edit. */
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/commctrl.h>

static int failed;
static void out(const char *s)
{
    DWORD n = 0, written;
    while (s[n]) n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &written, 0);
}
static void check(const char *what, BOOL ok)
{
    if (!ok) { out("FAIL "); out(what); out("\r\n"); failed = 1; }
}

void mainCRTStartup(void)
{
    INITCOMMONCONTROLSEX init = {sizeof(init), ICC_WIN95_CLASSES};
    check("common controls", InitCommonControlsEx(&init));
    HWND tip = CreateWindowExW(0, TOOLTIPS_CLASSW, 0, WS_POPUP, 0, 0, 0, 0, 0, 0, 0, 0);
    if (!tip) { out("FAIL create tooltip\r\n"); ExitProcess(1); }
    HFONT font = (HFONT)SendMessageW(tip, WM_GETFONT, 0, 0);
    LOGFONTW lf = {};
    check("fresh tooltip exposes its default drawing font", font != 0);
    check("default font is valid", GetObjectW(font, sizeof(lf), &lf) == sizeof(lf));
    check("default font is stable", (HFONT)SendMessageW(tip, WM_GETFONT, 0, 0) == font);

    /* The consumer must be able to select and measure with the returned handle. */
    HDC dc = GetDC(0);
    HGDIOBJ old = SelectObject(dc, font);
    SIZE size = {};
    check("borrowed font measures prompt", GetTextExtentPoint32W(dc, L"指定圆的圆心或", 7, &size)
          && size.cx > 0 && size.cy > 0);
    SelectObject(dc, old);
    ReleaseDC(0, dc);

    lf.lfHeight = -19;
    HFONT custom = CreateFontIndirectW(&lf);
    check("create custom font", custom != 0);
    SendMessageW(tip, WM_SETFONT, (WPARAM)custom, FALSE);
    check("explicit font identity", (HFONT)SendMessageW(tip, WM_GETFONT, 0, 0) == custom);
    SendMessageW(tip, WM_SETFONT, 0, FALSE);
    check("null setter restores default drawing font", (HFONT)SendMessageW(tip, WM_GETFONT, 0, 0) == font);
    DestroyWindow(tip);
    check("control does not delete caller font", GetObjectW(custom, sizeof(lf), &lf) == sizeof(lf));
    DeleteObject(custom);
    if (!failed) out("tooltip-font: PASS\r\n");
    ExitProcess(failed);
}
