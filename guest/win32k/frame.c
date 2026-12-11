/*
 * the window frame, drawn by win32k in the role of the desktop window manager: a windows 10 caption with the caption
 * buttons of the Window class of the visual style. the host compositor adds the 1 pixel border.
 *
 * resizable windows keep the invisible resize borders of windows 10 and 11: the window rectangle extends 7 pixels
 * at 96 dpi beyond the visible frame on the left, right and bottom.
 */
#include "win32k.h"
#include <msstyles/msstyles.h>
#include <png/png.h>

#define FRAME_TAG W32_TAG('W', 'f', 'r', 'm')

/* the parts of the Window class the frame draws. */
enum {
    WP_CAPTION = 1,
    WP_FRAMELEFT = 7,
    WP_MINBUTTON = 15,
    WP_MAXBUTTON = 17,
    WP_CLOSEBUTTON = 18,
    WP_RESTOREBUTTON = 21,
    WP_HELPBUTTON = 23,
};

static LONG scale(LONG v, UINT dpi)
{
    return W32MulDiv(v, (LONG)dpi, 96);
}

/* ------------------------------------------------------------------ metrics */

BOOLEAN FrameHasCaption(DWORD style, DWORD ex_style)
{
    (void)ex_style;
    return (style & WS_CAPTION) == WS_CAPTION;
}

static BOOLEAN is_top_frame(DWORD style)
{
    return !(style & WS_CHILD);
}

void FrameGetMetrics(DWORD style, DWORD ex_style, UINT dpi, FRAME_METRICS *m)
{
    memset(m, 0, sizeof(*m));
    BOOLEAN caption = FrameHasCaption(style, ex_style);
    BOOLEAN thick = (style & WS_THICKFRAME) != 0;
    BOOLEAN dlg = (style & WS_DLGFRAME) || (ex_style & WS_EX_DLGMODALFRAME);
    if (is_top_frame(style) && (caption || thick || dlg || (style & WS_BORDER))) {
        /* any caption window gets the sizing border and the padded border, sizable or not. */
        if (caption)
            m->Border = MetricsGet(SM_CXFRAME, dpi) + MetricsGet(SM_CXPADDEDBORDER, dpi);
        else if (thick)
            m->Border = MetricsGet(SM_CXFRAME, dpi);
        else if (dlg)
            m->Border = MetricsGet(SM_CXDLGFRAME, dpi);
        else
            m->Border = 1;
        m->VisibleInset = m->Border > 1 ? m->Border - 1 : 0;
        m->Caption = caption ? MetricsGet((ex_style & WS_EX_TOOLWINDOW) ? SM_CYSMCAPTION : SM_CYCAPTION, dpi) : 0;
        m->Top = m->Border + m->Caption;
        /* the dwm makes the buttons of a tool window square, 21/22 of its caption. */
        m->ButtonWidth = (ex_style & WS_EX_TOOLWINDOW) ? (m->Caption * 21 + 11) / 22 : scale(46, dpi);
        m->CornerRadius = 0; /* windows 10 frames are square. */
        return;
    }
    /* child windows keep the classic edges. */
    LONG b = 0;
    if (ex_style & WS_EX_CLIENTEDGE)
        b += 2;
    if (ex_style & WS_EX_STATICEDGE)
        b += 1;
    if (thick)
        b += MetricsGet(SM_CXFRAME, dpi);
    else if (dlg)
        b += MetricsGet(SM_CXDLGFRAME, dpi);
    else if (style & WS_BORDER)
        b += 1;
    m->Border = b;
    m->Caption = caption ? MetricsGet(SM_CYCAPTION, dpi) : 0;
    m->Top = b + m->Caption;
    m->ButtonWidth = scale(46, dpi);
}

void FrameAdjustRect(RECT *r, DWORD style, DWORD ex_style, UINT dpi)
{
    FRAME_METRICS m;
    FrameGetMetrics(style, ex_style, dpi, &m);
    r->left -= m.Border;
    r->right += m.Border;
    r->top -= m.Top;
    r->bottom += m.Border;
}

BOOLEAN FrameLeftScrollBar(DWORD ex_style)
{
    return ((ex_style & WS_EX_LEFTSCROLLBAR) != 0) != ((ex_style & WS_EX_LAYOUTRTL) != 0);
}

void FrameClientFromWindow(RECT *r, DWORD style, DWORD ex_style, UINT dpi)
{
    FRAME_METRICS m;
    FrameGetMetrics(style, ex_style, dpi, &m);
    r->left += m.Border;
    r->right -= m.Border;
    r->top += m.Top;
    r->bottom -= m.Border;
    /* as FindNCHit of user32: the vertical scroll bar is on the left with WS_EX_LEFTSCROLLBAR or WS_EX_LAYOUTRTL, not both. */
    if ((style & WS_VSCROLL) && FrameLeftScrollBar(ex_style))
        r->left += MetricsGet(SM_CXVSCROLL, dpi);
    else if (style & WS_VSCROLL)
        r->right -= MetricsGet(SM_CXVSCROLL, dpi);
    if (style & WS_HSCROLL)
        r->bottom -= MetricsGet(SM_CYHSCROLL, dpi);
    if (r->right < r->left)
        r->right = r->left;
    if (r->bottom < r->top)
        r->bottom = r->top;
}

/* a window whose WM_NCCALCSIZE took the whole frame as client area, as borderless toolkit windows do: no frame shows. */
BOOLEAN FrameClientOnly(const WND *w)
{
    return w->ClientRect.left == w->WindowRect.left && w->ClientRect.top == w->WindowRect.top &&
           w->ClientRect.right == w->WindowRect.right && w->ClientRect.bottom == w->WindowRect.bottom;
}

void FrameGetVisibleRect(WND *w, RECT *r)
{
    LONG width = w->WindowRect.right - w->WindowRect.left;
    LONG height = w->WindowRect.bottom - w->WindowRect.top;
    *r = (RECT){0, 0, width, height};
    if (!is_top_frame(w->Style))
        return;
    FRAME_METRICS m;
    FrameGetMetrics(w->Style, w->ExStyle, WndFrameDpi(w), &m);
    if (w->Style & WS_MAXIMIZE) {
        /*
         * a maximized window shows what of it is on the work area, where windows leaves its frame outside. a
         * borderless toolkit window, as sdl's, maximizes at the work area itself and shows whole.
         */
        if (WndIsTopLevel(w)) {
            RECT physical = w->WindowRect;
            DpiRectConvert(&physical, w->Awareness, DPI_PHYSICAL);
            RECT work = MonitorWorkOfRect(&physical);
            DpiRectConvert(&work, DPI_PHYSICAL, w->Awareness);
            RECT in = {W32Max(work.left - w->WindowRect.left, 0), W32Max(work.top - w->WindowRect.top, 0),
                       W32Min(work.right - w->WindowRect.left, width), W32Min(work.bottom - w->WindowRect.top, height)};
            if (in.right > in.left && in.bottom > in.top) {
                *r = in;
                return;
            }
        }
        *r = (RECT){m.Border, m.Border, width - m.Border, height - m.Border};
        return;
    }
    if (FrameClientOnly(w))
        return;
    r->left = m.VisibleInset;
    r->right = width - m.VisibleInset;
    r->bottom = height - m.VisibleInset;
}

static BOOLEAN has_minmax(WND *w)
{
    DWORD boxes = w->Style & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
    if (!WndCanMinimize(w))
        boxes &= ~(DWORD)WS_MINIMIZEBOX;
    return boxes && !(w->ExStyle & WS_EX_TOOLWINDOW);
}

static BOOLEAN has_help(WND *w)
{
    return (w->ExStyle & WS_EX_CONTEXTHELP) && !has_minmax(w);
}

/* window relative, right to left. */
void FrameGetButtonRect(WND *w, int button, RECT *r)
{
    *r = (RECT){0, 0, 0, 0};
    if (!FrameHasCaption(w->Style, w->ExStyle) || !(w->Style & WS_SYSMENU))
        return;
    FRAME_METRICS m;
    FrameGetMetrics(w->Style, w->ExStyle, WndFrameDpi(w), &m);
    RECT vis;
    FrameGetVisibleRect(w, &vis);
    LONG top = vis.top;
    LONG bottom = (w->Style & WS_MAXIMIZE) ? m.Top : m.Top;
    LONG right = vis.right;
    int slot;
    switch (button) {
    case CAPTION_CLOSE:
        slot = 0;
        break;
    case CAPTION_MAX:
        if (!has_minmax(w))
            return;
        slot = 1;
        break;
    case CAPTION_MIN:
        if (!has_minmax(w) || !WndCanMinimize(w))
            return;
        slot = 2;
        break;
    case CAPTION_HELP:
        if (!has_help(w))
            return;
        slot = 1;
        break;
    default:
        return;
    }
    LONG bw = m.ButtonWidth;
    *r = (RECT){right - bw * (slot + 1), top, right - bw * slot, bottom};
    if (w->ExStyle & WS_EX_LAYOUTRTL)
        *r = (RECT){vis.left + vis.right - r->right, r->top, vis.left + vis.right - r->left, r->bottom};
}

/* the part of the caption a window laid out from the right mirrors: x across the visible rectangle. */
static LONG caption_x(WND *w, const RECT *vis, LONG x)
{
    return (w->ExStyle & WS_EX_LAYOUTRTL) ? vis->left + vis->right - x : x;
}

static int button_at(WND *w, POINT wp)
{
    static const int buttons[] = {CAPTION_CLOSE, CAPTION_MAX, CAPTION_MIN, CAPTION_HELP};
    for (ULONG i = 0; i < RTL_NUMBER_OF(buttons); i++) {
        RECT r;
        FrameGetButtonRect(w, buttons[i], &r);
        if (!RectEmpty(&r) && RectContains(&r, wp.x, wp.y))
            return buttons[i];
    }
    return CAPTION_NONE;
}

/* where the caption buttons start, seen from the side of the title: their left edge, or their right one when mirrored. */
static LONG caption_buttons_left(WND *w)
{
    RECT vis;
    FrameGetVisibleRect(w, &vis);
    BOOLEAN mirrored = (w->ExStyle & WS_EX_LAYOUTRTL) != 0;
    LONG left = mirrored ? vis.left : vis.right;
    static const int buttons[] = {CAPTION_CLOSE, CAPTION_MAX, CAPTION_MIN, CAPTION_HELP};
    for (ULONG i = 0; i < RTL_NUMBER_OF(buttons); i++) {
        RECT r;
        FrameGetButtonRect(w, buttons[i], &r);
        if (!RectEmpty(&r) && (mirrored ? r.right > left : r.left < left))
            left = mirrored ? r.right : r.left;
    }
    return left;
}

ULONG FrameGetDragRects(WND *w, RECT *rects, ULONG max)
{
    if (!max || !FrameHasCaption(w->Style, w->ExStyle) || !is_top_frame(w->Style))
        return 0;
    FRAME_METRICS m;
    FrameGetMetrics(w->Style, w->ExStyle, WndFrameDpi(w), &m);
    RECT vis;
    FrameGetVisibleRect(w, &vis);
    LONG top = vis.top;
    if ((w->Style & WS_THICKFRAME) && !(w->Style & WS_MAXIMIZE))
        top += scale(4, WndFrameDpi(w)); /* leave the top resize strip to the window. */
    /* a client area that took the caption with WM_NCCALCSIZE answers its own hit tests there. */
    LONG bottom = W32Min(m.Top, w->ClientRect.top - w->WindowRect.top);
    rects[0] = (w->ExStyle & WS_EX_LAYOUTRTL) ? (RECT){caption_buttons_left(w), top, vis.right, bottom}
                                              : (RECT){vis.left, top, caption_buttons_left(w), bottom};
    return RectEmpty(&rects[0]) ? 0 : 1;
}

void FrameGetTitleBarInfo(WND *w, TITLEBARINFOEX *info)
{
    memset(&info->rcTitleBar, 0, sizeof(*info) - sizeof(info->cbSize));
    LONG x = w->WindowRect.left, y = w->WindowRect.top;
    if (!FrameHasCaption(w->Style, w->ExStyle)) {
        for (int i = 0; i < 6; i++)
            info->rgstate[i] = STATE_SYSTEM_INVISIBLE;
        return;
    }
    FRAME_METRICS m;
    FrameGetMetrics(w->Style, w->ExStyle, WndFrameDpi(w), &m);
    RECT vis;
    FrameGetVisibleRect(w, &vis);
    info->rcTitleBar = (RECT){vis.left + 1, vis.top + 1, vis.right - 1, m.Top};
    RectOffset(&info->rcTitleBar, x, y);
    info->rgstate[0] = STATE_SYSTEM_FOCUSABLE;
    if (!WndIsVisible(w))
        info->rgstate[0] |= STATE_SYSTEM_INVISIBLE;
    info->rgstate[1] = STATE_SYSTEM_INVISIBLE;
    /* the buttons in the order of the structure: minimize, maximize, help and close. */
    static const int buttons[4] = {CAPTION_MIN, CAPTION_MAX, CAPTION_HELP, CAPTION_CLOSE};
    for (int i = 0; i < 4; i++) {
        RECT r;
        FrameGetButtonRect(w, buttons[i], &r);
        if (RectEmpty(&r)) {
            info->rgstate[2 + i] = STATE_SYSTEM_INVISIBLE;
            continue;
        }
        BOOLEAN enabled = !(w->Style & WS_DISABLED) &&
                          (buttons[i] == CAPTION_MAX   ? (w->Style & WS_MAXIMIZEBOX) != 0
                           : buttons[i] == CAPTION_MIN ? (w->Style & WS_MINIMIZEBOX) != 0
                           : buttons[i] == CAPTION_CLOSE ? !(w->Flags & WNDF_NOCLOSE)
                                                         : TRUE);
        if (!enabled)
            info->rgstate[2 + i] |= STATE_SYSTEM_UNAVAILABLE;
        if (w->CaptionPressed == buttons[i])
            info->rgstate[2 + i] |= STATE_SYSTEM_PRESSED;
        RectOffset(&r, x, y);
        info->rgrect[2 + i] = r;
    }
}

/* ------------------------------------------------------------------ hit testing */

LRESULT FrameHitTest(WND *w, POINT pt)
{
    if (!RectContains(&w->WindowRect, pt.x, pt.y))
        return HTNOWHERE;
    if (RectContains(&w->ClientRect, pt.x, pt.y))
        return HTCLIENT;
    if (w->Style & WS_MINIMIZE)
        return HTCAPTION;
    RECT bar;
    if (!(w->Style & WS_CHILD) && MenuBarArea(w, &bar) && RectContains(&bar, pt.x, pt.y))
        return HTMENU;
    UINT dpi = WndFrameDpi(w);
    POINT wp = {pt.x - w->WindowRect.left, pt.y - w->WindowRect.top};
    LONG width = w->WindowRect.right - w->WindowRect.left;
    LONG height = w->WindowRect.bottom - w->WindowRect.top;
    FRAME_METRICS m;
    FrameGetMetrics(w->Style, w->ExStyle, dpi, &m);

    /* scroll bars sit between the client area and the frame. */
    RECT inner = w->WindowRect;
    FrameClientFromWindow(&inner, w->Style & ~(WS_VSCROLL | WS_HSCROLL), w->ExStyle, dpi);
    if (RectContains(&inner, pt.x, pt.y)) {
        BOOLEAN left = FrameLeftScrollBar(w->ExStyle);
        if ((w->Style & WS_VSCROLL) && (left ? pt.x < w->ClientRect.left : pt.x >= w->ClientRect.right))
            return (w->Style & WS_HSCROLL) && pt.y >= w->ClientRect.bottom ? HTSIZE : HTVSCROLL;
        if ((w->Style & WS_HSCROLL) && pt.y >= w->ClientRect.bottom)
            return HTHSCROLL;
    }

    if ((w->Style & WS_THICKFRAME) && !(w->Style & WS_MAXIMIZE)) {
        LONG edge = m.Border;
        LONG corner = scale(16, dpi);
        LONG top_edge = scale(4, dpi);
        BOOLEAN left = wp.x < edge, right = wp.x >= width - edge;
        BOOLEAN top = wp.y < top_edge, bottom = wp.y >= height - edge;
        if (top || bottom || left || right) {
            BOOLEAN near_left = wp.x < corner, near_right = wp.x >= width - corner;
            BOOLEAN near_top = wp.y < corner, near_bottom = wp.y >= height - corner;
            if ((top && near_left) || (left && near_top))
                return HTTOPLEFT;
            if ((top && near_right) || (right && near_top))
                return HTTOPRIGHT;
            if ((bottom && near_left) || (left && near_bottom))
                return HTBOTTOMLEFT;
            if ((bottom && near_right) || (right && near_bottom))
                return HTBOTTOMRIGHT;
            if (top)
                return HTTOP;
            if (bottom)
                return HTBOTTOM;
            return left ? HTLEFT : HTRIGHT;
        }
    }

    if (FrameHasCaption(w->Style, w->ExStyle) && wp.y < m.Top) {
        RECT vis;
        FrameGetVisibleRect(w, &vis);
        switch (button_at(w, wp)) {
        case CAPTION_CLOSE:
            return HTCLOSE;
        case CAPTION_MAX:
            return HTMAXBUTTON;
        case CAPTION_MIN:
            return HTMINBUTTON;
        case CAPTION_HELP:
            return HTHELP;
        }
        if ((w->Style & WS_SYSMENU) && w->IconSmall && !(w->ExStyle & (WS_EX_DLGMODALFRAME | WS_EX_TOOLWINDOW)) &&
            caption_x(w, &vis, wp.x) < vis.left + scale(32, dpi) && wp.y >= vis.top)
            return HTSYSMENU;
        if (wp.y >= vis.top && wp.x >= vis.left && wp.x < vis.right)
            return HTCAPTION;
    }
    return HTBORDER;
}

/* ------------------------------------------------------------------ the visual style */

static void *frame_alloc(void *ctx, size_t size)
{
    (void)ctx;
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, size ? size : 1, FRAME_TAG);
}

static void frame_free(void *ctx, void *p)
{
    (void)ctx;
    if (p)
        ExFreePool(p);
}

static const MimeAllocator g_frame_alloc = {frame_alloc, frame_free, nullptr};

/* the classes of the style the frame and the menus read, light and dark. */
enum { CLASS_WINDOW, CLASS_WINDOW_DARK, CLASS_MENU, CLASS_MENU_DARK, CLASS_COUNT };
/* the dark classes are named DarkMode::Window and DarkMode::Menu, the part before :: being the app. */
static const char *const g_class_apps[CLASS_COUNT] = {nullptr, "DarkMode", nullptr, "DarkMode"};
static const char *const g_class_names[CLASS_COUNT] = {"Window", "Window", "Menu", "Menu"};

/* the coverage of a glyph image, to be tinted when drawn. */
typedef struct GLYPH_MASK {
    struct GLYPH_MASK *Next;
    int32_t ResId, Top;
    LONG Width, Height;
    PUCHAR Coverage;
} GLYPH_MASK;

static struct {
    BOOLEAN Tried;
    BOOLEAN Ready;
    BOOLEAN Mapped;
    PVOID WindowRef;
    const UCHAR *File;
    MimeMsstyles Theme;
    int Class[CLASS_COUNT];
    GLYPH_MASK *Masks;
} g_theme;

static const UCHAR *read_whole_file(PCWSTR path, SIZE_T *size_out, PVOID *ref_out, BOOLEAN *mapped_out)
{
    *ref_out = nullptr;
    *mapped_out = FALSE;
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, path);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, nullptr, nullptr);
    IO_STATUS_BLOCK iosb;
    HANDLE h;
    if (!NT_SUCCESS(ZwCreateFile(&h, FILE_READ_DATA | SYNCHRONIZE, &oa, &iosb, nullptr, 0, FILE_SHARE_READ, FILE_OPEN,
                                 FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, nullptr, 0)))
        return nullptr;
    const void *mapped = nullptr;
    SIZE_T mapped_size = 0;
    PVOID ref = nullptr;
    if (MimeMapReadOnlyFile(h, &mapped, &mapped_size, &ref) && mapped_size > 0 && mapped_size < 32 * 1024 * 1024) {
        ZwClose(h);
        *size_out = mapped_size;
        *ref_out = ref;
        *mapped_out = TRUE;
        return (const UCHAR *)mapped;
    }
    MimeUnmapReadOnlyFile(ref);
    FILE_STANDARD_INFORMATION info;
    PUCHAR data = nullptr;
    if (NT_SUCCESS(ZwQueryInformationFile(h, &iosb, &info, sizeof(info), FileStandardInformation)) &&
        info.EndOfFile.QuadPart > 0 && info.EndOfFile.QuadPart < 32 * 1024 * 1024) {
        SIZE_T size = (SIZE_T)info.EndOfFile.QuadPart;
        data = ExAllocatePool2(POOL_FLAG_NON_PAGED, size, FRAME_TAG);
        LARGE_INTEGER off = {};
        if (data && (!NT_SUCCESS(ZwReadFile(h, nullptr, nullptr, nullptr, &iosb, data, (ULONG)size, &off, nullptr)) ||
                     iosb.Information != size)) {
            ExFreePool(data);
            data = nullptr;
        }
        if (data)
            *size_out = size;
    }
    ZwClose(h);
    return data;
}

static BOOLEAN load_theme(void)
{
    if (g_theme.Tried)
        return g_theme.Ready;
    g_theme.Tried = TRUE;
    SIZE_T size = 0;
    g_theme.File = read_whole_file(L"\\SystemRoot\\Resources\\Themes\\aero\\aero.msstyles", &size, &g_theme.WindowRef,
                                   &g_theme.Mapped);
    if (!g_theme.File) {
        W32Trace("win32k: aero.msstyles not found, using the built in frame\n");
        return FALSE;
    }
    if (!mime_msstyles_open(&g_theme.Theme, g_theme.File, size, nullptr, 0, &g_frame_alloc)) {
        W32Trace("win32k: cannot parse aero.msstyles\n");
        return FALSE;
    }
    for (int i = 0; i < CLASS_COUNT; i++)
        g_theme.Class[i] = mime_msstyles_find_class(&g_theme.Theme, g_class_apps[i], g_class_names[i]);
    /* a style without dark classes shows the light ones. */
    if (g_theme.Class[CLASS_WINDOW_DARK] < 0)
        g_theme.Class[CLASS_WINDOW_DARK] = g_theme.Class[CLASS_WINDOW];
    if (g_theme.Class[CLASS_MENU_DARK] < 0)
        g_theme.Class[CLASS_MENU_DARK] = g_theme.Class[CLASS_MENU];
    g_theme.Ready = g_theme.Class[CLASS_WINDOW] >= 0;
    return g_theme.Ready;
}

/* a color of the style, as a COLORREF. */
static BOOLEAN theme_color(int which, int part, int state, int prop, COLORREF *out)
{
    uint32_t c;
    if (!load_theme() || MetricsHighContrast() || g_theme.Class[which] < 0 ||
        !mime_msstyles_get_color(&g_theme.Theme, g_theme.Class[which], part, state, prop, &c))
        return FALSE;
    *out = (COLORREF)c;
    return TRUE;
}

BOOLEAN FrameThemeColor(BOOLEAN menu, BOOLEAN dark, int part, int state, int prop, COLORREF *out)
{
    return theme_color(menu ? (dark ? CLASS_MENU_DARK : CLASS_MENU) : (dark ? CLASS_WINDOW_DARK : CLASS_WINDOW), part,
                       state, prop, out);
}

/* the 1 pixel border of the window as the compositor draws it, 0xAARRGGBB. */
BOOLEAN FrameBorderColor(BOOLEAN dark, BOOLEAN active, ULONG *argb)
{
    COLORREF c;
    if (!FrameThemeColor(FALSE, dark, WP_FRAMELEFT, active ? 1 : 2, MIME_TMT_BORDERCOLOR, &c))
        return FALSE;
    *argb = 0xFF000000u | ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF);
    return TRUE;
}

/* the glyph of a caption button for a state at a dpi, as 8 bit coverage. */
static const GLYPH_MASK *glyph_mask(BOOLEAN dark, int part, int state, UINT dpi)
{
    MimeMsstylesImage img;
    if (!load_theme() || !mime_msstyles_get_image(&g_theme.Theme, g_theme.Class[dark ? CLASS_WINDOW_DARK : CLASS_WINDOW],
                                                  part, state, dpi, 0, 0, MIME_MSSTYLES_GLYPH, &img))
        return nullptr;
    for (GLYPH_MASK *m = g_theme.Masks; m; m = m->Next)
        if (m->ResId == img.res_id && m->Top == img.src.top)
            return m;
    MimePngInfo info;
    LONG width = img.src.right - img.src.left, height = img.src.bottom - img.src.top;
    if (!mime_png_info(img.data, img.size, &info) || width <= 0 || height <= 0 || info.width > 1024 ||
        info.height > 4096 || img.src.right > (LONG)info.width || img.src.bottom > (LONG)info.height)
        return nullptr;
    SIZE_T pixels = (SIZE_T)info.width * info.height;
    PUCHAR argb = frame_alloc(nullptr, pixels * 4);
    GLYPH_MASK *mask = frame_alloc(nullptr, sizeof(*mask) + (SIZE_T)width * height);
    if (!argb || !mask || mime_png_decode(img.data, img.size, &g_frame_alloc, MIME_PNG_PREMULTIPLIED, argb,
                                          (size_t)info.width * 4) != MIME_PNG_OK) {
        frame_free(nullptr, argb);
        frame_free(nullptr, mask);
        return nullptr;
    }
    mask->ResId = img.res_id;
    mask->Top = img.src.top;
    mask->Width = width;
    mask->Height = height;
    mask->Coverage = (PUCHAR)(mask + 1);
    for (LONG y = 0; y < height; y++)
        for (LONG x = 0; x < width; x++)
            mask->Coverage[y * width + x] = argb[((SIZE_T)(img.src.top + y) * info.width + img.src.left + x) * 4 + 3];
    frame_free(nullptr, argb);
    mask->Next = g_theme.Masks;
    g_theme.Masks = mask;
    return mask;
}

/* ------------------------------------------------------------------ painting */

/* what the frame draws when the style has no value. */
#define CAPTION_COLOR RGB(0xFF, 0xFF, 0xFF)
#define CAPTION_DARK RGB(0x20, 0x20, 0x20)
#define TEXT_ACTIVE RGB(0x00, 0x00, 0x00)
#define TEXT_ACTIVE_DARK RGB(0xFF, 0xFF, 0xFF)
#define TEXT_INACTIVE RGB(0x99, 0x99, 0x99)
#define TEXT_INACTIVE_DARK RGB(0x9A, 0x9A, 0x9A)

/* dwm color attributes are stored as the value plus one, so zero means unset. */
static BOOLEAN dwm_color(WND *w, PCWSTR name, ULONG *out)
{
    ULONG_PTR v = (ULONG_PTR)PropGetData(w, PropAtom(name));
    if (!v)
        return FALSE;
    *out = (ULONG)(v - 1);
    return TRUE;
}

static BOOLEAN dark_frame(WND *w)
{
    return PropGetData(w, PropAtom(L"DwmDarkMode")) != nullptr;
}

BOOLEAN FrameIsDark(WND *w)
{
    return dark_frame(w);
}

/* the visual style is there: the menu bar takes the look of its Menu class instead of the flat system colors. */
BOOLEAN FrameThemed(void)
{
    return load_theme() && !MetricsHighContrast();
}

typedef struct FRAME_COLORS {
    ULONG Caption, Border, TextActive, TextInactive;
} FRAME_COLORS;

/* the resize border takes the window background, as the app paints over the caption. */
static BOOLEAN background_color(WND *w, ULONG *out)
{
    HBRUSH b = w->Class ? w->Class->Background : nullptr;
    if ((ULONG_PTR)b && (ULONG_PTR)b <= COLOR_MENUBAR + 1)
        b = MetricsSysColorBrush((int)(ULONG_PTR)b - 1);
    BRUSH *brush = b ? (BRUSH *)GdiLookup(b, GDI_TYPE_BRUSH) : nullptr;
    if (!brush)
        return FALSE;
    *out = brush->Color;
    return TRUE;
}

static void frame_colors(WND *w, FRAME_COLORS *c)
{
    BOOLEAN dark = dark_frame(w);
    COLORREF v;
    if (MetricsHighContrast()) {
        /* the caption and its buttons are drawn in the colors of the system. */
        c->Caption = c->Border = MetricsSysColor(COLOR_ACTIVECAPTION);
        c->TextActive = MetricsSysColor(COLOR_CAPTIONTEXT);
        c->TextInactive = MetricsSysColor(COLOR_INACTIVECAPTIONTEXT);
        return;
    }
    c->Caption = FrameThemeColor(FALSE, dark, WP_CAPTION, 1, MIME_TMT_FILLCOLOR, &v) ? v
                 : dark                                                              ? CAPTION_DARK
                                                                                     : CAPTION_COLOR;
    c->Border = c->Caption;
    c->TextActive = FrameThemeColor(FALSE, dark, WP_CAPTION, 1, MIME_TMT_TEXTCOLOR, &v) ? v
                    : dark                                                              ? TEXT_ACTIVE_DARK
                                                                                        : TEXT_ACTIVE;
    c->TextInactive = FrameThemeColor(FALSE, dark, WP_CAPTION, 2, MIME_TMT_TEXTCOLOR, &v) ? v
                      : dark                                                              ? TEXT_INACTIVE_DARK
                                                                                          : TEXT_INACTIVE;
    ULONG custom;
    BOOLEAN caption_set = dwm_color(w, L"DwmCaptionColor", &custom);
    if (caption_set)
        c->Caption = c->Border = custom;
    if (dwm_color(w, L"DwmTextColor", &custom))
        c->TextActive = c->TextInactive = custom;
    else if (caption_set) {
        /* a caption of another color takes the text that reads on it. */
        ULONG cap = c->Caption;
        ULONG lum = ((cap & 0xFF) * 299 + ((cap >> 8) & 0xFF) * 587 + ((cap >> 16) & 0xFF) * 114) / 1000;
        c->TextActive = lum < 128 ? TEXT_ACTIVE_DARK : TEXT_ACTIVE;
        c->TextInactive = lum < 128 ? TEXT_INACTIVE_DARK : TEXT_INACTIVE;
    }
    if (!caption_set && background_color(w, &custom))
        c->Border = custom;
}

static FONT_INSTANCE *caption_font(UINT dpi)
{
    static FONT_INSTANCE *font;
    static UINT font_dpi;
    if (!font || font_dpi != dpi) {
        LOGFONTW lf = W32CaptionFontForDpi(dpi);
        FONT_INSTANCE *f = FontRealize(&lf, dpi);
        if (f) {
            font = f;
            font_dpi = dpi;
        }
    }
    return font;
}

void FrameDrawText(SURFACE *s, const REGION *clip, FONT_INSTANCE *fi, LONG x, LONG baseline, PCWSTR text,
                   ULONG count, LONG max_right, ULONG pixel)
{
    for (ULONG i = 0; i < count; i++) {
        const GLYPH *g = FontGetGlyph(fi, text[i]);
        if (!g)
            continue;
        if (x + g->Advance > max_right)
            break;
        DrawGlyph(s, clip, x, baseline, g, pixel);
        x += g->Advance;
    }
}

/* like the windows caption, a title that does not fit ends with "...". */
static ULONG fit_title(FONT_INSTANCE *fi, PCWSTR text, ULONG count, LONG width, PWSTR out, ULONG cap)
{
    if (FontTextWidth(fi, text, count, 0) <= width) {
        ULONG n = count < cap ? count : cap;
        memcpy(out, text, n * sizeof(WCHAR));
        return n;
    }
    LONG dots = FontTextWidth(fi, L"...", 3, 0);
    ULONG n = 0;
    LONG used = 0;
    while (n < count && n + 3 < cap) {
        const GLYPH *g = FontGetGlyph(fi, text[n]);
        LONG adv = g ? g->Advance : 0;
        if (used + adv + dots > width)
            break;
        used += adv;
        out[n] = text[n];
        n++;
    }
    out[n++] = L'.';
    out[n++] = L'.';
    out[n++] = L'.';
    return n;
}

/* a glyph of the style tinted with a color. */
static void draw_glyph(SURFACE *s, const REGION *clip, const GLYPH_MASK *mask, const RECT *button, ULONG pixel)
{
    LONG x = button->left + (button->right - button->left - mask->Width) / 2;
    LONG y = button->top + (button->bottom - button->top - mask->Height) / 2;
    DrawCoverage(s, clip, x, y, mask->Coverage, mask->Width, mask->Height, mask->Width, pixel);
}

/* fallback glyphs when the style is missing: 1 pixel strokes scaled to the dpi. */
static void draw_fallback_glyph(SURFACE *s, const REGION *clip, int button, BOOLEAN maximized, const RECT *br,
                                ULONG pixel, UINT dpi)
{
    LONG size = scale(10, dpi);
    LONG cx = (br->left + br->right) / 2, cy = (br->top + br->bottom) / 2;
    LONG l = cx - size / 2, t = cy - size / 2;
    LONG th = W32Max(1, scale(1, dpi));
    switch (button) {
    case CAPTION_MIN: {
        RECT r = {l, cy, l + size, cy + th};
        DrawFillRect(s, clip, &r, pixel);
        break;
    }
    case CAPTION_MAX: {
        RECT edges[4] = {{l, t, l + size, t + th}, {l, t + size - th, l + size, t + size},
                         {l, t, l + th, t + size}, {l + size - th, t, l + size, t + size}};
        if (maximized)
            for (int i = 0; i < 4; i++)
                RectOffset(&edges[i], 0, scale(2, dpi));
        for (int i = 0; i < 4; i++)
            DrawFillRect(s, clip, &edges[i], pixel);
        break;
    }
    case CAPTION_CLOSE:
    case CAPTION_HELP:
        for (LONG i = 0; i < size; i++) {
            RECT a = {l + i, t + i, l + i + th, t + i + th};
            RECT b = {l + size - 1 - i, t + i, l + size - 1 - i + th, t + i + th};
            DrawFillRect(s, clip, &a, pixel);
            DrawFillRect(s, clip, &b, pixel);
        }
        break;
    }
}

static void draw_button(WND *w, SURFACE *s, const REGION *clip, POINT origin, int button, UINT dpi, BOOLEAN active,
                        const FRAME_COLORS *colors)
{
    RECT br;
    FrameGetButtonRect(w, button, &br);
    if (RectEmpty(&br))
        return;
    RectOffset(&br, origin.x, origin.y);
    BOOLEAN disabled = (button == CAPTION_MAX && !(w->Style & WS_MAXIMIZEBOX)) ||
                       (button == CAPTION_MIN && !(w->Style & WS_MINIMIZEBOX)) ||
                       (button == CAPTION_CLOSE && (w->Flags & WNDF_NOCLOSE)) || (w->Style & WS_DISABLED);
    BOOLEAN hot = !disabled && w->CaptionHot == button && (!w->CaptionTracking || w->CaptionTracking == button);
    BOOLEAN pressed = hot && w->CaptionPressed == button;
    BOOLEAN maximized = (w->Style & WS_MAXIMIZE) != 0;
    BOOLEAN dark = dark_frame(w);
    int part;
    switch (button) {
    case CAPTION_CLOSE:
        part = WP_CLOSEBUTTON;
        break;
    case CAPTION_HELP:
        part = WP_HELPBUTTON;
        break;
    case CAPTION_MAX:
        part = maximized ? WP_RESTOREBUTTON : WP_MAXBUTTON;
        break;
    default:
        part = WP_MINBUTTON;
        break;
    }
    /* normal, hot, pushed, disabled, inactive. */
    int state = disabled ? 4 : pressed ? 3 : hot ? 2 : active ? 1 : 5;
    COLORREF fill, glyph_color;
    if (MetricsHighContrast() && (state == 2 || state == 3))
        DrawFillRect(s, clip, &br, ColorToPixel(MetricsSysColor(COLOR_HIGHLIGHT)));
    else if ((state == 2 || state == 3) && FrameThemeColor(FALSE, dark, part, state, MIME_TMT_FILLCOLOR, &fill))
        DrawFillRect(s, clip, &br, ColorToPixel(fill));
    glyph_color = disabled ? RGB(0xC0, 0xC0, 0xC0) : active ? colors->TextActive : colors->TextInactive;
    if (MetricsHighContrast())
        glyph_color = disabled ? MetricsSysColor(COLOR_GRAYTEXT)
                      : hot    ? MetricsSysColor(COLOR_HIGHLIGHTTEXT)
                               : glyph_color;
    else if (state >= 2 && state <= 4)
        FrameThemeColor(FALSE, dark, part, state, MIME_TMT_TEXTCOLOR, &glyph_color);
    const GLYPH_MASK *mask = glyph_mask(dark, part, state, dpi);
    if (mask)
        draw_glyph(s, clip, mask, &br, ColorToPixel(glyph_color));
    else
        draw_fallback_glyph(s, clip, button, maximized, &br, ColorToPixel(glyph_color), dpi);
}

static void paint_classic_edges(WND *w, SURFACE *s, const REGION *clip, RECT r)
{
    if (w->ExStyle & WS_EX_CLIENTEDGE) {
        ULONG shadow = ColorToPixel(MetricsSysColor(COLOR_3DSHADOW));
        ULONG light = ColorToPixel(MetricsSysColor(COLOR_3DHILIGHT));
        ULONG dark = ColorToPixel(MetricsSysColor(COLOR_3DDKSHADOW));
        ULONG face = ColorToPixel(MetricsSysColor(COLOR_3DLIGHT));
        for (int i = 0; i < 2; i++) {
            ULONG tl = i == 0 ? shadow : dark, br = i == 0 ? light : face;
            RECT top = {r.left, r.top, r.right, r.top + 1}, left = {r.left, r.top, r.left + 1, r.bottom};
            RECT bottom = {r.left, r.bottom - 1, r.right, r.bottom}, right = {r.right - 1, r.top, r.right, r.bottom};
            DrawFillRect(s, clip, &top, tl);
            DrawFillRect(s, clip, &left, tl);
            DrawFillRect(s, clip, &bottom, br);
            DrawFillRect(s, clip, &right, br);
            r.left++, r.top++, r.right--, r.bottom--;
        }
    } else if ((w->Style & WS_BORDER) || (w->ExStyle & WS_EX_STATICEDGE)) {
        ULONG c = ColorToPixel(MetricsSysColor((w->ExStyle & WS_EX_STATICEDGE) ? COLOR_3DSHADOW : COLOR_WINDOWFRAME));
        RECT edges[4] = {{r.left, r.top, r.right, r.top + 1},
                         {r.left, r.bottom - 1, r.right, r.bottom},
                         {r.left, r.top, r.left + 1, r.bottom},
                         {r.right - 1, r.top, r.right, r.bottom}};
        for (int i = 0; i < 4; i++)
            DrawFillRect(s, clip, &edges[i], c);
    }
}

/*
 * the frame of w into s, where the window's top left corner is origin, inside clip. print is the context of a WM_PRINT
 * the icon goes through, null when the frame is painted in the window.
 */
static void frame_draw(WND *w, SURFACE *s, const REGION *clip, POINT origin, DC *print)
{
    if((w->Class && w->Class->Fnid==MIME_FNID_MENU))return;
    UINT dpi = WndFrameDpi(w);
    RECT window = {origin.x, origin.y, origin.x + (w->WindowRect.right - w->WindowRect.left),
                   origin.y + (w->WindowRect.bottom - w->WindowRect.top)};
    if (!is_top_frame(w->Style)) {
        paint_classic_edges(w, s, clip, window);
        return;
    }

    load_theme();
    BOOLEAN active = (w->Flags & WNDF_ACTIVE_FRAME) != 0;
    FRAME_COLORS colors;
    frame_colors(w, &colors);
    FRAME_METRICS m;
    FrameGetMetrics(w->Style, w->ExStyle, dpi, &m);
    RECT vis;
    FrameGetVisibleRect(w, &vis);
    RectOffset(&vis, origin.x, origin.y);

    /* the resize border takes the window background, the caption the caption color; the host draws the border line over it. */
    DrawFillRect(s, clip, &window, ColorToPixel(colors.Border));
    if (FrameHasCaption(w->Style, w->ExStyle)) {
        RECT caption = {vis.left + 1, vis.top, vis.right - 1, origin.y + m.Top};
        if (caption.bottom > caption.top && caption.right > caption.left)
            DrawFillRect(s, clip, &caption, ColorToPixel(colors.Caption));
    }

    if (FrameHasCaption(w->Style, w->ExStyle)) {
        LONG caption_top = vis.top;
        LONG caption_bottom = origin.y + m.Top;
        LONG x = vis.left + scale(12, dpi);
        BOOLEAN icon = (w->Style & WS_SYSMENU) && w->IconSmall && !(w->ExStyle & (WS_EX_DLGMODALFRAME | WS_EX_TOOLWINDOW));
        BOOLEAN mirrored = (w->ExStyle & WS_EX_LAYOUTRTL) != 0;
        if (icon) {
            LONG size = MetricsGet(SM_CXSMICON, dpi);
            LONG ix = vis.left + scale(8, dpi);
            LONG iy = caption_top + (caption_bottom - caption_top - size) / 2;
            RECT selection = {vis.left + 1, caption_top, ix + size + scale(8, dpi), caption_bottom};
            if (mirrored) {
                ix = vis.right - scale(8, dpi) - size;
                selection = (RECT){ix - scale(8, dpi), caption_top, vis.right - 1, caption_bottom};
            }
            MenuBarPaintIcon(w, s, clip, &selection);
            if (print) {
                CursorDrawIcon(print, ix - origin.x, iy - origin.y, w->IconSmall, size, size, DI_NORMAL);
            } else {
                HDC hdc = PaintGetDC(w, nullptr, DCX_WINDOW);
                DC *dc = DcLookup(hdc);
                if (dc) {
                    RgnCopy(&dc->VisRgn, clip);
                    CursorDrawIcon(dc, ix - origin.x, iy - origin.y, w->IconSmall, size, size, DI_NORMAL);
                    PaintReleaseDC(dc);
                }
            }
            x = ix + size + scale(8, dpi);
        }
        FONT_INSTANCE *fi = caption_font(dpi);
        if (fi && w->Text && w->TextLength) {
            LONG right = caption_buttons_left(w) + origin.x - scale(4, dpi);
            /* mirrored, the title ends where the icon starts and keeps clear of the buttons on its left. */
            LONG end = icon ? vis.right - scale(16, dpi) - MetricsGet(SM_CXSMICON, dpi) : vis.right - scale(12, dpi);
            if (mirrored) {
                x = caption_buttons_left(w) + origin.x + scale(4, dpi);
                right = end;
            }
            WCHAR title[260];
            ULONG n = fit_title(fi, w->Text, w->TextLength, right - x, title, RTL_NUMBER_OF(title));
            if (mirrored)
                x = W32Max(x, right - FontTextWidth(fi, title, n, 0));
            LONG text_h = fi->Metrics.tmAscent + fi->Metrics.tmDescent;
            LONG baseline = caption_top + (caption_bottom - caption_top - text_h) / 2 + fi->Metrics.tmAscent;
            FrameDrawText(s, clip, fi, x, baseline, title, n, right, ColorToPixel(active ? colors.TextActive : colors.TextInactive));
        }
        static const int buttons[] = {CAPTION_CLOSE, CAPTION_MAX, CAPTION_MIN, CAPTION_HELP};
        for (ULONG i = 0; i < RTL_NUMBER_OF(buttons); i++)
            draw_button(w, s, clip, origin, buttons[i], dpi, active, &colors);
    }
    MenuBarPaint(w, s, clip, origin);
}

void FramePaint(WND *w)
{
    WND *top = WndTopLevel(w);
    if (!top || !top->Surface || !WndIsVisible(w))
        return;
    SURFACE *s = top->Surface;
    POINT origin = {w->WindowRect.left - top->WindowRect.left, w->WindowRect.top - top->WindowRect.top};

    REGION clip;
    RgnInit(&clip);
    WndComputeVisRgn(w, FALSE, 0, &clip);
    RECT client = w->ClientRect;
    RectOffset(&client, -top->WindowRect.left, -top->WindowRect.top);
    RgnCombineRect(&clip, &clip, &client, RGN_DIFF);
    if (RgnIsEmpty(&clip)) {
        RgnFree(&clip);
        return;
    }

    frame_draw(w, s, &clip, origin, nullptr);
    RECT window = {origin.x, origin.y, origin.x + (w->WindowRect.right - w->WindowRect.left),
                   origin.y + (w->WindowRect.bottom - w->WindowRect.top)};
    /* drawn straight into the surface, so the present needs to know. */
    SurfaceMarkDrawn(s, &window, &clip);
    RgnFree(&clip);
    if (is_top_frame(w->Style) && top->Thread == W32GetThread() && (top->Flags & WNDF_PRESENTED))
        PaintPresent(top);
}

/* WM_PRINT with PRF_NONCLIENT: the frame into a context whose origin is the window's top left corner. */
void FramePrint(WND *w, DC *dc)
{
    if (!dc->Surface)
        return;
    POINT origin = {0, 0};
    DcLogicalToSurface(dc, &origin.x, &origin.y);
    REGION clip;
    RgnInit(&clip);
    if (!DcGetClip(dc, &clip)) {
        RgnFree(&clip);
        return;
    }
    RECT window = {origin.x, origin.y, origin.x + (w->WindowRect.right - w->WindowRect.left),
                   origin.y + (w->WindowRect.bottom - w->WindowRect.top)};
    RECT client = w->ClientRect;
    RectOffset(&client, origin.x - w->WindowRect.left, origin.y - w->WindowRect.top);
    RgnCombineRect(&clip, &clip, &window, RGN_AND);
    RgnCombineRect(&clip, &clip, &client, RGN_DIFF);
    if (!RgnIsEmpty(&clip)) {
        frame_draw(w, dc->Surface, &clip, origin, dc);
        dc->Flags |= DC_DREW;
        SurfaceMarkDrawn(dc->Surface, &window, &clip);
    }
    RgnFree(&clip);
}

/* ------------------------------------------------------------------ the frame extended into the client area */

/*
 * dwmapi keeps the margins of DwmExtendFrameIntoClientArea in two properties of 16 bit halves, left and right in
 * DwmMarginsLR, top and bottom in DwmMarginsTB. a negative margin makes the whole client area a sheet of glass.
 */
static BOOLEAN frame_margins(WND *w, LONG margins[4])
{
    ULONG_PTR lr = (ULONG_PTR)PropGetData(w, PropAtom(L"DwmMarginsLR"));
    ULONG_PTR tb = (ULONG_PTR)PropGetData(w, PropAtom(L"DwmMarginsTB"));
    margins[0] = (SHORT)(lr & 0xFFFF);
    margins[1] = (SHORT)((lr >> 16) & 0xFFFF);
    margins[2] = (SHORT)(tb & 0xFFFF);
    margins[3] = (SHORT)((tb >> 16) & 0xFFFF);
    return (lr || tb) && is_top_frame(w->Style);
}

/* the part of the client area, window relative, where the frame shows under what the program draws. */
BOOLEAN FrameExtension(WND *w, REGION *out)
{
    RgnInit(out);
    LONG margins[4];
    if (!frame_margins(w, margins))
        return FALSE;
    RECT client = w->ClientRect;
    RectOffset(&client, -w->WindowRect.left, -w->WindowRect.top);
    if (RectEmpty(&client))
        return FALSE;
    RgnSetRect(out, &client);
    if (margins[0] >= 0 && margins[1] >= 0 && margins[2] >= 0 && margins[3] >= 0) {
        RECT inner = {client.left + margins[0], client.top + margins[2], client.right - margins[1],
                      client.bottom - margins[3]};
        if (!RectEmpty(&inner))
            RgnCombineRect(out, out, &inner, RGN_DIFF);
    }
    if (RgnIsEmpty(out)) {
        RgnFree(out);
        return FALSE;
    }
    return TRUE;
}

/*
 * the dwm draws the caption buttons over a client area that took the caption, as long as the frame reaches them: the
 * top margin, or a sheet of glass.
 */
BOOLEAN FrameDwmButtons(WND *w)
{
    LONG margins[4];
    if (!frame_margins(w, margins) || !FrameHasCaption(w->Style, w->ExStyle) || !(w->Style & WS_SYSMENU))
        return FALSE;
    RECT close;
    FrameGetButtonRect(w, CAPTION_CLOSE, &close);
    LONG client_top = w->ClientRect.top - w->WindowRect.top;
    if (RectEmpty(&close) || client_top >= close.bottom)
        return FALSE;
    return margins[2] < 0 || margins[0] < 0 || margins[1] < 0 || margins[3] < 0 || margins[2] > 0;
}

/*
 * what the dwm composes for a window that extended its frame: the caption color under the pixels of the extended part
 * and the caption buttons over them. dst holds the window's pixels in area, window relative.
 */
void FrameCompose(WND *w, SURFACE *dst, const RECT *area)
{
    REGION ext;
    if (!FrameExtension(w, &ext))
        return;
    FRAME_COLORS colors;
    frame_colors(w, &colors);
    ULONG frame = ColorToPixel(colors.Caption) | 0xFF000000u;
    RgnCombineRect(&ext, &ext, area, RGN_AND);
    /* the rest of the window is opaque whatever alpha gdi left there. */
    REGION rest;
    RgnInit(&rest);
    RgnSetRect(&rest, area);
    RgnCombine(&rest, &rest, &ext, RGN_DIFF);
    for (ULONG i = 0; i < rest.Count; i++) {
        const RECT *r = &rest.Rects[i];
        for (LONG y = r->top; y < r->bottom; y++) {
            ULONG *row = (ULONG *)(dst->Bits + (LONG_PTR)y * dst->Stride);
            for (LONG x = r->left; x < r->right; x++)
                row[x] |= 0xFF000000u;
        }
    }
    RgnFree(&rest);
    for (ULONG i = 0; i < ext.Count; i++) {
        const RECT *r = &ext.Rects[i];
        for (LONG y = r->top; y < r->bottom; y++) {
            ULONG *row = (ULONG *)(dst->Bits + (LONG_PTR)y * dst->Stride);
            for (LONG x = r->left; x < r->right; x++) {
                ULONG s = row[x], a = 255 - (s >> 24);
                if (!a)
                    continue;
                /* gdi leaves its colors at alpha 0, so the sum is held to white. */
                ULONG out = 0xFF000000u;
                for (int shift = 0; shift < 24; shift += 8) {
                    ULONG c = ((s >> shift) & 0xFF) + (((frame >> shift) & 0xFF) * a + 127) / 255;
                    out |= (c > 255 ? 255 : c) << shift;
                }
                row[x] = out;
            }
        }
    }
    RgnFree(&ext);
    if (!FrameDwmButtons(w))
        return;
    load_theme();
    REGION clip;
    RgnInit(&clip);
    RgnSetRect(&clip, area);
    BOOLEAN active = (w->Flags & WNDF_ACTIVE_FRAME) != 0;
    static const int buttons[] = {CAPTION_CLOSE, CAPTION_MAX, CAPTION_MIN, CAPTION_HELP};
    for (ULONG i = 0; i < RTL_NUMBER_OF(buttons); i++)
        draw_button(w, dst, &clip, (POINT){0, 0}, buttons[i], WndFrameDpi(w), active, &colors);
    RgnFree(&clip);
}

/*
 * gdi leaves alpha 0 in a window that extended its frame, as windows' redirection surfaces have it, so the black a
 * program paints there shows the frame. other windows take what gdi draws as opaque.
 */
void FrameSurfaceAlpha(WND *w)
{
    if (!w->Surface)
        return;
    REGION ext;
    if ((ULONG_PTR)PropGetData(w, PropAtom(L"MimeDwmBlurBehind")) == 2) {
        w->Surface->Flags &= ~SURF_DEVICE;
    } else if (FrameExtension(w, &ext)) {
        RgnFree(&ext);
        w->Surface->Flags &= ~SURF_DEVICE;
    } else {
        w->Surface->Flags |= SURF_DEVICE;
    }
}

/* the caption buttons the dwm shows over the client area changed state. */
static void recompose_buttons(WND *w)
{
    if (!w->Surface || !FrameDwmButtons(w))
        return;
    RECT all = {0, 0, 0, 0};
    static const int buttons[] = {CAPTION_CLOSE, CAPTION_MAX, CAPTION_MIN, CAPTION_HELP};
    for (ULONG i = 0; i < RTL_NUMBER_OF(buttons); i++) {
        RECT r;
        FrameGetButtonRect(w, buttons[i], &r);
        if (RectEmpty(&r))
            continue;
        if (RectEmpty(&all))
            all = r;
        else
            RectUnion(&all, &all, &r);
    }
    if (RectEmpty(&all))
        return;
    SurfaceMarkDirty(w->Surface, &all);
    if (w->Thread == W32GetThread() && (w->Flags & WNDF_PRESENTED))
        PaintPresent(w);
}

/*
 * the visible 1 pixel border takes the color just inside it, so a dark program does not show the light
 * frame the caption color would give. runs before the present, after the program painted.
 */
static void frame_bleed(WND *w, RECT *dirty, BOOLEAN paint)
{
    SURFACE *s = w->Surface;
    if (!s || !WndIsTopLevel(w) || (w->Style & WS_MAXIMIZE))
        return;
    FRAME_METRICS m;
    FrameGetMetrics(w->Style, w->ExStyle, WndFrameDpi(w), &m);
    if (!m.VisibleInset || FrameClientOnly(w))
        return;
    RECT vis;
    FrameGetVisibleRect(w, &vis);
    LONG left = vis.left, right = vis.right - 1, bottom = vis.bottom - 1;
    if (left < 0 || right >= s->Width || bottom <= 0 || bottom >= s->Height || right <= left)
        return;
    BOOLEAN touch_left = !dirty || dirty->left <= left + 1;
    BOOLEAN touch_right = !dirty || dirty->right >= right;
    BOOLEAN touch_bottom = !dirty || dirty->bottom >= bottom;
    BOOLEAN no_caption = !FrameHasCaption(w->Style, w->ExStyle) && vis.top + m.Top < s->Height;
    BOOLEAN touch_top = no_caption && (!dirty || dirty->top <= vis.top + m.Top);
    if (dirty) {
        if (touch_left)
            dirty->left = W32Min(dirty->left, left);
        if (touch_right)
            dirty->right = W32Max(dirty->right, right + 1);
        if (touch_bottom)
            dirty->bottom = W32Max(dirty->bottom, bottom + 1);
        if (touch_top)
            dirty->top = W32Min(dirty->top, vis.top);
    }
    if (!paint)
        return;
    LONG x0 = dirty ? W32Max(left, dirty->left) : left;
    LONG x1 = dirty ? W32Min(right, dirty->right - 1) : right;
    LONG y0 = dirty ? W32Max(vis.top, dirty->top) : vis.top;
    LONG y1 = dirty ? W32Min(bottom, dirty->bottom - 1) : bottom;
    if (touch_bottom && x0 <= x1) {
        ULONG *dst = (ULONG *)(s->Bits + (SIZE_T)bottom * s->Stride);
        ULONG *src = (ULONG *)(s->Bits + (SIZE_T)(bottom - 1) * s->Stride);
        for (LONG x = x0; x <= x1; x++)
            dst[x] = src[x];
    }
    if ((touch_left || touch_right) && y0 <= y1) {
        for (LONG y = y0; y <= y1; y++) {
            ULONG *row = (ULONG *)(s->Bits + (SIZE_T)y * s->Stride);
            if (touch_left)
                row[left] = row[left + 1];
            if (touch_right)
                row[right] = row[right - 1];
        }
    }
    /* a window without a caption has no title bar to keep, so its top frame takes the client too. */
    if (touch_top && x0 <= x1) {
        ULONG *src = (ULONG *)(s->Bits + (SIZE_T)(vis.top + m.Top) * s->Stride);
        for (LONG y = vis.top; y < vis.top + m.Top; y++) {
            ULONG *row = (ULONG *)(s->Bits + (SIZE_T)y * s->Stride);
            memcpy(row + x0, src + x0, (SIZE_T)(x1 - x0 + 1) * sizeof(ULONG));
        }
    }
}

void FrameBleedBounds(WND *w, RECT *dirty)
{
    frame_bleed(w, dirty, FALSE);
}

void FrameBleed(WND *w, RECT *dirty)
{
    frame_bleed(w, dirty, TRUE);
}

/* ------------------------------------------------------------------ mouse */
static void repaint_buttons(WND *w)
{
    if (!WndIsVisible(w))
        return;
    FramePaint(w);
    recompose_buttons(w);
}

static UINT button_command(WND *w, int button)
{
    switch (button) {
    case CAPTION_CLOSE:
        return SC_CLOSE;
    case CAPTION_MAX:
        return (w->Style & WS_MAXIMIZE) ? SC_RESTORE : SC_MAXIMIZE;
    case CAPTION_MIN:
        return SC_MINIMIZE;
    case CAPTION_HELP:
        return SC_CONTEXTHELP;
    }
    return 0;
}

static BOOLEAN button_enabled(WND *w, int button)
{
    if (w->Style & WS_DISABLED)
        return FALSE;
    if (button == CAPTION_MAX)
        return (w->Style & WS_MAXIMIZEBOX) != 0;
    if (button == CAPTION_MIN)
        return (w->Style & WS_MINIMIZEBOX) != 0;
    if (button == CAPTION_CLOSE)
        return !(w->Flags & WNDF_NOCLOSE);
    return button != CAPTION_NONE;
}

LRESULT FrameMouse(WND *w, UINT msg, LONG hit, POINT pt)
{
    POINT wp = {pt.x - w->WindowRect.left, pt.y - w->WindowRect.top};
    int over = button_at(w, wp);
    if (!button_enabled(w, over))
        over = CAPTION_NONE;
    W32THREAD *t = w->Thread;
    switch (msg) {
    case WM_NCMOUSEMOVE:
        if (w->CaptionHot != over) {
            w->CaptionHot = (UCHAR)over;
            repaint_buttons(w);
        }
        break;
    case WM_NCLBUTTONDOWN:
        if (over != CAPTION_NONE) {
            w->CaptionHot = w->CaptionPressed = w->CaptionTracking = (UCHAR)over;
            if (t)
                InputSetCapture(t, w, (ULONG)hit);
            repaint_buttons(w);
        }
        break;
    case WM_NCLBUTTONUP:
        if (w->CaptionTracking) {
            int tracked = w->CaptionTracking;
            w->CaptionTracking = w->CaptionPressed = 0;
            w->CaptionHot = (UCHAR)over;
            if (t && t->Capture == WndHandle(w))
                InputSetCapture(t, nullptr, 0);
            repaint_buttons(w);
            if (over == tracked && !w->Header.Destroyed) {
                UINT cmd = button_command(w, tracked);
                if (cmd)
                    MsgSend(w, WM_SYSCOMMAND, cmd, MAKELPARAM(pt.x, pt.y));
            }
        }
        break;
    case WM_NCLBUTTONDBLCLK:
        if (hit == HTCAPTION && (w->Style & WS_MAXIMIZEBOX) && (w->Style & WS_THICKFRAME))
            MsgSend(w, WM_SYSCOMMAND, (w->Style & WS_MAXIMIZE) ? SC_RESTORE : SC_MAXIMIZE, MAKELPARAM(pt.x, pt.y));
        else if (hit == HTSYSMENU)
            MsgSend(w, WM_SYSCOMMAND, SC_CLOSE, MAKELPARAM(pt.x, pt.y));
        else if (over != CAPTION_NONE)
            return FrameMouse(w, WM_NCLBUTTONDOWN, hit, pt);
        break;
    case WM_NCMOUSELEAVE:
        if (w->CaptionHot && !w->CaptionTracking) {
            w->CaptionHot = CAPTION_NONE;
            repaint_buttons(w);
        }
        break;
    }
    return 0;
}
