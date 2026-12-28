/*
 * window tree, lifetime, positioning, visibility and focus. rectangles use screen coordinates. each visible top level
 * window owns a surface; children draw into it through their visible regions.
 */
#include "win32k.h"

static WND *g_desktop;
static ULONG g_cascade;

/* A published non-desktop window can be outside the sibling tree during creation.
 * Keep its creation references findable even if the thread exits in user32. */
typedef struct WINDOW_ENTRY {
    WND Window;
    LIST_ENTRY Links;
    WND *CreateParent;
} WINDOW_ENTRY;

static LIST_ENTRY g_creating = {&g_creating, &g_creating};
static LIST_ENTRY g_windows = {&g_windows, &g_windows};

WND *WndLookup(HWND hwnd)
{
    if (!hwnd)
        return nullptr;
    WND *w = (WND *)UserLookup(hwnd, USER_TYPE_WINDOW);
    if (!w && g_desktop && (hwnd == WndHandle(g_desktop)))
        return g_desktop;
    /* jobs can restrict processes to windows belonging to the job. */
    if (w && w->Thread && w->Thread->Process && w->Thread->Process->Process != PsGetCurrentProcess() &&
        !MimeProcessMayUseUserHandles(PsGetCurrentProcess(), w->Thread->Process->Process))
        return nullptr;
    return w;
}

WND *WndDesktop(void)
{
    if (g_desktop)
        return g_desktop;
    WND *w = W32Alloc(sizeof(WND));
    if (!w)
        return nullptr;
    w->Class = ClassFind(nullptr, nullptr, 32769, nullptr);
    w->Style = WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
    w->WindowRect = (RECT){0, 0, W32Display.Width, W32Display.Height};
    w->ClientRect = w->WindowRect;
    w->Dpi = W32SystemDpi();
    w->Awareness = DPI_AWARE_SYSTEM;
    InitializeListHead(&w->WindowDcs);
    RgnInit(&w->Update);
    if (w->Class) {
        w->Class->Windows++;
        w->Extra = W32Alloc((SIZE_T)w->Class->WindowExtra);
        w->ExtraSize = (ULONG)w->Class->WindowExtra;
    }
    if (!UserCreateHandle(&w->Header, USER_TYPE_WINDOW)) {
        W32Free(w);
        return nullptr;
    }
    g_desktop = w;
    return w;
}

/* the dpi of the monitor a window is mostly on. */
UINT WndMonitorDpi(const WND *w)
{
    RECT physical;
    WndPhysicalRect(WndTopLevel((WND *)w) ? WndTopLevel((WND *)w) : w, &physical);
    return MonitorDpiOfRect(&physical);
}

/* a distance in the pixels of a window in physical ones, at the scale of the monitor the window is on. */
LONG WndToPhysical(const WND *w, LONG value)
{
    if (w->Awareness >= DPI_AWARE_PER_MONITOR)
        return value;
    return DpiLength(value, w->Awareness, DPI_PHYSICAL, WndMonitorDpi(w));
}

/* the window rectangle in physical pixels. */
void WndPhysicalRect(const WND *w, RECT *out)
{
    *out = w->WindowRect;
    DpiRectConvert(out, w->Awareness, DPI_PHYSICAL);
}

BOOLEAN WndCoversMonitor(WND *w)
{
    RECT physical;
    WndPhysicalRect(w, &physical);
    return MonitorCoveredBy(&physical);
}

/*
 * whether a window takes a monitor as a fullscreen window. a thin border, as on Godot fullscreen windows, does not
 * imply a title bar. Chromium/Electron fullscreen windows strip WS_CAPTION and WS_THICKFRAME while keeping
 * WS_MAXIMIZEBOX on an overlapped window; custom-frame windows such as FL Studio use WS_POPUP with WS_MAXIMIZEBOX
 * (and/or WS_MAXIMIZE) and fill the work area, which is the monitor on a host that tells of no bar. SDL borderless
 * fullscreen keeps WS_CAPTION in its popup style but handles WM_NCCALCSIZE to take the whole window as client area.
 */
BOOLEAN WndIsFullscreen(WND *w)
{
    w = WndTopLevel(w);
    if (!w || w == WndDesktop())
        return FALSE;
    BOOLEAN custom_chrome = (w->Style & (WS_POPUP | WS_MAXIMIZEBOX)) == (WS_POPUP | WS_MAXIMIZEBOX);
    BOOLEAN frameless = (w->Style & WS_CAPTION) != WS_CAPTION || FrameClientOnly(w);
    return (w->Flags & WNDF_FULLSCREEN) ||
           (frameless && !custom_chrome &&
            !(w->Style & (WS_THICKFRAME | WS_MINIMIZE | WS_MAXIMIZE)) && WndCoversMonitor(w));
}

/* coordinates between the awareness of a window and the one of the calling thread. */
static void rect_to_caller(const WND *w, RECT *r)
{
    DpiRectConvert(r, w->Awareness, DpiCurrentAwareness());
}

static void point_to_caller(const WND *w, POINT *p)
{
    DpiPointConvert(p, w->Awareness, DpiCurrentAwareness());
}

static void point_from_caller(const WND *w, POINT *p)
{
    DpiPointConvert(p, DpiCurrentAwareness(), w->Awareness);
}

/* a distance in the pixels of the calling thread and one of the window, which depend on the monitor of per monitor ones. */
static UINT scale_dpi(const WND *w, ULONG other)
{
    return w->Awareness != other && (w->Awareness >= DPI_AWARE_PER_MONITOR || other >= DPI_AWARE_PER_MONITOR)
               ? WndMonitorDpi(w)
               : 96;
}

static void size_from_caller(const WND *w, POINT *p)
{
    UINT dpi = scale_dpi(w, DpiCurrentAwareness());
    p->x = DpiLength(p->x, DpiCurrentAwareness(), w->Awareness, dpi);
    p->y = DpiLength(p->y, DpiCurrentAwareness(), w->Awareness, dpi);
}

static void size_to_caller(const WND *w, POINT *p)
{
    UINT dpi = scale_dpi(w, DpiCurrentAwareness());
    p->x = DpiLength(p->x, w->Awareness, DpiCurrentAwareness(), dpi);
    p->y = DpiLength(p->y, w->Awareness, DpiCurrentAwareness(), dpi);
}

BOOLEAN WndIsTopLevel(WND *w)
{
    return w && w->Parent && w->Parent == g_desktop;
}

WND *WndTopLevel(WND *w)
{
    while (w && w->Parent && w->Parent != g_desktop)
        w = w->Parent;
    return w;
}

static BOOLEAN is_message_window(const WND *w);

BOOLEAN WndIsVisible(WND *w)
{
    for (; w && w != g_desktop; w = w->Parent)
        if (!(w->Style & WS_VISIBLE) || is_message_window(w))
            return FALSE;
    return w != nullptr;
}

BOOLEAN WndIsChildOf(WND *child, WND *parent)
{
    for (WND *w = child ? child->Parent : nullptr; w; w = w->Parent)
        if (w == parent)
            return TRUE;
    return FALSE;
}

/* the dpi a window works at: the one its program was last told of while the changes are deferred. */
UINT WndGetDpi(WND *w)
{
    if (w && w->DeferredDpi)
        return w->DeferredDpi;
    return w && w->Dpi ? w->Dpi : W32SystemDpi();
}

/* the dpi a frame is drawn at. a per monitor window keeps the one of the system unless it scales its frame itself. */
UINT WndFrameDpi(WND *w)
{
    WND *top = WndTopLevel(w);
    if (top && top->Awareness == DPI_AWARE_PER_MONITOR && !(top->Flags & WNDF_NCDPI))
        return W32SystemDpi();
    return WndGetDpi(w);
}

/* tree links. */

ULONG WndVisSerial = 1;

void WndBumpVisSerial(void)
{
    if (++WndVisSerial == 0)
        WndVisSerial = 1;
}

static void unlink_window(WND *w)
{
    WND *p = w->Parent;
    if (!p || (!w->Prev && !w->Next && p->FirstChild != w))
        return;
    if (w->Prev)
        w->Prev->Next = w->Next;
    else
        p->FirstChild = w->Next;
    if (w->Next)
        w->Next->Prev = w->Prev;
    else
        p->LastChild = w->Prev;
    w->Next = w->Prev = nullptr;
    WndBumpVisSerial();
}

static void link_after(WND *parent, WND *w, WND *above)
{
    w->Parent = parent;
    w->Prev = above;
    w->Next = above ? above->Next : parent->FirstChild;
    if (w->Next)
        w->Next->Prev = w;
    else
        parent->LastChild = w;
    if (above)
        above->Next = w;
    else
        parent->FirstChild = w;
    WndBumpVisSerial();
}

/* places w below `after` in its parent, honoring the topmost band of top level windows. */
static void link_window(WND *parent, WND *w, HWND after)
{
    WND *above = nullptr;
    BOOLEAN topmost_band = parent == g_desktop;
    if (after == HWND_BOTTOM) {
        above = parent->LastChild;
        if (topmost_band && !(w->ExStyle & WS_EX_TOPMOST))
            ; /* the bottom of the whole list is fine for a normal window. */
        else if (topmost_band) {
            /* topmost windows stay above every normal window. */
            above = nullptr;
            for (WND *c = parent->FirstChild; c && (c->ExStyle & WS_EX_TOPMOST); c = c->Next)
                above = c;
        }
    } else if (after == HWND_TOP || after == HWND_TOPMOST || after == HWND_NOTOPMOST || !after) {
        above = nullptr;
        if (topmost_band && !(w->ExStyle & WS_EX_TOPMOST))
            for (WND *c = parent->FirstChild; c && (c->ExStyle & WS_EX_TOPMOST); c = c->Next)
                above = c;
    } else {
        WND *a = WndLookup(after);
        if (a && a->Parent == parent && a != w)
            above = a;
        else
            above = nullptr;
    }
    if (above == w)
        above = w->Prev;
    link_after(parent, w, above);
}

/*
 * ZOrderByOwner of win32kfull: a top level window moves with the windows it owns, and with its owners when it
 * leaves their tree. measured on windows 11 with zorder/probe.c of scratch/fl-vst in the research repository.
 */
#define OWNER_DEPTH 32

static BOOLEAN is_message_window(const WND *w)
{
    return (w->ExStyle & 0x80000000u) != 0;
}

static BOOLEAN owned_by(const WND *c, const WND *owner)
{
    return c->Owner == owner && c != owner && c->Parent == g_desktop && !is_message_window(c) &&
           !(c->Flags & WNDF_DESTROYING);
}

static WND *owner_of(const WND *w)
{
    WND *o = w->Owner;
    return o && o != w && o->Parent == g_desktop && !is_message_window(o) ? o : nullptr;
}

static WND *tree_root(WND *w)
{
    for (ULONG depth = 0; owner_of(w) && depth < OWNER_DEPTH; depth++)
        w = owner_of(w);
    return w;
}

static BOOLEAN listed(WND *const *list, ULONG n, const WND *w)
{
    for (ULONG i = 0; i < n; i++)
        if (list[i] == w)
            return TRUE;
    return FALSE;
}

/* the windows w owns, each after those it owns itself, in the order they have, then w. */
static ULONG owned_group(WND *w, WND **out, ULONG n, ULONG max, ULONG depth)
{
    if (depth < OWNER_DEPTH)
        for (WND *c = g_desktop->FirstChild; c; c = c->Next)
            if (owned_by(c, w) && !listed(out, n, c))
                n = owned_group(c, out, n, max, depth + 1);
    if (n < max && !listed(out, n, w))
        out[n++] = w;
    return n;
}

/*
 * the tree of the owner at the top of the chain of w. the branch of w comes first when the tree goes to the top,
 * and last, next to its owners, when it goes to the bottom or after another window.
 */
static ULONG owner_tree(WND *w, WND **out, ULONG max, BOOLEAN branch_first)
{
    WND *chain[OWNER_DEPTH];
    ULONG links = 0, n = 0;
    for (WND *c = w; c && links < OWNER_DEPTH; c = owner_of(c))
        chain[links++] = c;
    if (branch_first)
        n = owned_group(w, out, n, max, 0);
    for (ULONG k = 1; k < links; k++) {
        ULONG i = branch_first ? k : links - k;
        for (WND *c = g_desktop->FirstChild; c; c = c->Next)
            if (owned_by(c, chain[i]) && c != chain[i - 1] && !listed(out, n, c))
                n = owned_group(c, out, n, max, 0);
        if (branch_first && n < max)
            out[n++] = chain[i];
    }
    if (!branch_first) {
        n = owned_group(w, out, n, max, 0);
        for (ULONG i = 1; i < links && n < max; i++)
            out[n++] = chain[i];
    }
    return n;
}

static BOOLEAN zorder_alone(WND *w, HWND after)
{
    WND *old_prev = w->Prev;
    WND *old_next = w->Next;
    BOOLEAN old_top = (w->ExStyle & WS_EX_TOPMOST) != 0;
    if (after == HWND_TOPMOST)
        w->ExStyle |= WS_EX_TOPMOST;
    else if (after == HWND_NOTOPMOST)
        w->ExStyle &= ~WS_EX_TOPMOST;
    WND *parent = w->Parent;
    unlink_window(w);
    link_window(parent, w, after);
    return w->Prev != old_prev || w->Next != old_next || ((w->ExStyle & WS_EX_TOPMOST) != 0) != old_top;
}

static BOOLEAN zorder_top_level(WND *w, HWND after)
{
    ULONG max = 0;
    for (WND *c = g_desktop->FirstChild; c; c = c->Next)
        max++;
    WND *stack_buf[64];
    WND **list = 2 * max <= RTL_NUMBER_OF(stack_buf) ? stack_buf : W32Alloc(2 * max * sizeof(WND *));
    if (!list)
        return zorder_alone(w, after);
    ULONG n = 0;
    BOOLEAN changed = FALSE;
    WND **snap = list + max;
    WND *target = after && after != HWND_TOPMOST && after != HWND_NOTOPMOST && after != HWND_BOTTOM ? WndLookup(after)
                                                                                                  : nullptr;
    if (target && (target->Parent != g_desktop || is_message_window(target)))
        target = nullptr;
    if (after == HWND_NOTOPMOST) {
        /* a window that is not topmost stays where it is. its whole tree leaves the band with it, in its order. */
        if (w->ExStyle & WS_EX_TOPMOST) {
            WND **members = list + max;
            ULONG count = owned_group(tree_root(w), members, 0, max, 0);
            for (WND *c = g_desktop->FirstChild; c; c = c->Next)
                if (listed(members, count, c))
                    list[n++] = c;
            for (ULONG i = 0; i < n; i++)
                snap[i] = list[i]->Prev;
            for (ULONG i = n; i; i--) {
                if (list[i - 1]->ExStyle & WS_EX_TOPMOST) {
                    list[i - 1]->ExStyle &= ~WS_EX_TOPMOST;
                    changed = TRUE;
                }
                unlink_window(list[i - 1]);
                link_window(g_desktop, list[i - 1], HWND_TOP);
            }
            for (ULONG i = 0; i < n && !changed; i++)
                if (list[i]->Prev != snap[i])
                    changed = TRUE;
        }
    } else if (after == HWND_BOTTOM) {
        n = owner_tree(w, list, max, FALSE);
        BOOLEAN leaves = (w->ExStyle & WS_EX_TOPMOST) != 0;
        for (ULONG i = 0; i < n; i++)
            snap[i] = list[i]->Prev;
        for (ULONG i = 0; i < n; i++) {
            if (leaves && (list[i]->ExStyle & WS_EX_TOPMOST)) {
                list[i]->ExStyle &= ~WS_EX_TOPMOST;
                changed = TRUE;
            }
            unlink_window(list[i]);
            link_window(g_desktop, list[i], HWND_BOTTOM);
        }
        for (ULONG i = 0; i < n && !changed; i++)
            if (list[i]->Prev != snap[i])
                changed = TRUE;
    } else if (!target) {
        if (after == HWND_TOPMOST) {
            n = owned_group(w, list, 0, max, 0);
            for (ULONG i = 0; i < n; i++) {
                if (!(list[i]->ExStyle & WS_EX_TOPMOST)) {
                    list[i]->ExStyle |= WS_EX_TOPMOST;
                    changed = TRUE;
                }
            }
        }
        n = owner_tree(w, list, max, TRUE);
        for (ULONG i = 0; i < n; i++)
            snap[i] = list[i]->Prev;
        for (ULONG i = n; i; i--) {
            unlink_window(list[i - 1]);
            link_window(g_desktop, list[i - 1], HWND_TOP);
        }
        for (ULONG i = 0; i < n && !changed; i++)
            if (list[i]->Prev != snap[i])
                changed = TRUE;
    } else if (target != w) {
        /* a window already under the other one stays, and so does one told to go under a window it owns. */
        n = owned_group(w, list, 0, max, 0);
        if (w->Prev != target && !listed(list, n, target)) {
            /* inside its tree the window moves with what it owns, outside the whole tree follows. */
            if (tree_root(w) != tree_root(target))
                n = owner_tree(w, list, max, FALSE);
            for (ULONG i = 0; i < n; i++)
                snap[i] = list[i]->Prev;
            for (ULONG i = 0; i < n; i++)
                unlink_window(list[i]);
            /* what goes under a window that is not topmost is not either, and between two topmost ones it is. */
            if (!(target->ExStyle & WS_EX_TOPMOST)) {
                for (ULONG i = 0; i < n; i++) {
                    if (list[i]->ExStyle & WS_EX_TOPMOST) {
                        list[i]->ExStyle &= ~WS_EX_TOPMOST;
                        changed = TRUE;
                    }
                }
            } else if (target->Next && (target->Next->ExStyle & WS_EX_TOPMOST)) {
                for (ULONG i = 0; i < n; i++) {
                    if (!(list[i]->ExStyle & WS_EX_TOPMOST)) {
                        list[i]->ExStyle |= WS_EX_TOPMOST;
                        changed = TRUE;
                    }
                }
            }
            WND *above = target;
            for (ULONG pass = 0; pass < 2; pass++)
                for (ULONG i = 0; i < n; i++)
                    if ((!(list[i]->ExStyle & WS_EX_TOPMOST)) == pass) {
                        link_after(g_desktop, list[i], above);
                        above = list[i];
                    }
            for (ULONG i = 0; i < n && !changed; i++)
                if (list[i]->Prev != snap[i])
                    changed = TRUE;
        }
    }
    if (list != stack_buf)
        W32Free(list);
    return changed;
}

static void offset_tree(WND *w, LONG dx, LONG dy)
{
    RectOffset(&w->WindowRect, dx, dy);
    RectOffset(&w->ClientRect, dx, dy);
    RgnOffset(&w->Update, dx, dy);
    for (WND *c = w->FirstChild; c; c = c->Next)
        offset_tree(c, dx, dy);
}

/*
 * UpdateLayeredWindow moves and sizes the rectangles of the window and its client area by the same distances and
 * sends nothing: no WM_WINDOWPOSCHANGING, no WM_NCCALCSIZE, so a program may call it from a thread that does not own
 * the window while the owner is waiting for it. children move with the window and do not change size.
 * returns whether anything changed.
 */
BOOLEAN WndLayerRects(WND *w, const POINT *pos, const SIZE *size)
{
    LONG dx = pos ? pos->x - w->WindowRect.left : 0, dy = pos ? pos->y - w->WindowRect.top : 0;
    LONG dw = size ? size->cx - (w->WindowRect.right - w->WindowRect.left) : 0;
    LONG dh = size ? size->cy - (w->WindowRect.bottom - w->WindowRect.top) : 0;
    if (!dx && !dy && !dw && !dh)
        return FALSE;
    w->WindowRect.left += dx;
    w->WindowRect.top += dy;
    w->WindowRect.right += dx + dw;
    w->WindowRect.bottom += dy + dh;
    w->ClientRect.left += dx;
    w->ClientRect.top += dy;
    w->ClientRect.right += dx + dw;
    w->ClientRect.bottom += dy + dh;
    if (dx || dy)
        for (WND *c = w->FirstChild; c; c = c->Next)
            offset_tree(c, dx, dy);
    return TRUE;
}

/* the client origin of a parent in the pixels of a child, which may be of another awareness than its parent. */
static POINT parent_origin(const WND *parent, ULONG awareness)
{
    POINT origin = {parent->ClientRect.left, parent->ClientRect.top};
    DpiPointConvert(&origin, parent->Awareness, awareness);
    return origin;
}

/* the right edge of the client area of a parent laid out from the right, which its children are placed from. */
static LONG parent_right(const WND *parent, ULONG awareness)
{
    POINT right = {parent->ClientRect.right, parent->ClientRect.top};
    DpiPointConvert(&right, parent->Awareness, awareness);
    return right.x;
}

/* screen rectangle to the coordinates used for positioning: parent client, or screen for top level windows. */
static void screen_to_parent(WND *w, RECT *r)
{
    if (w->Parent && w->Parent != g_desktop) {
        POINT origin = parent_origin(w->Parent, w->Awareness);
        if (w->Parent->ExStyle & WS_EX_LAYOUTRTL) {
            LONG right = parent_right(w->Parent, w->Awareness);
            *r = (RECT){right - r->right, r->top, right - r->left, r->bottom};
            RectOffset(r, 0, -origin.y);
        } else {
            RectOffset(r, -origin.x, -origin.y);
        }
    }
}

/* measured on windows 11: a child of a window laid out from the right is placed from the right edge of its client area. */
static void parent_to_screen(WND *parent, ULONG awareness, RECT *r)
{
    if (parent && parent != g_desktop) {
        POINT origin = parent_origin(parent, awareness);
        if (parent->ExStyle & WS_EX_LAYOUTRTL) {
            LONG right = parent_right(parent, awareness);
            *r = (RECT){right - r->right, r->top, right - r->left, r->bottom};
            RectOffset(r, 0, origin.y);
        } else {
            RectOffset(r, origin.x, origin.y);
        }
    }
}

/* text. */

/*
 * OffsetChildren of win32kfull, measured on windows 11 through ScrollWindowEx: the children move with no message, and
 * with a rectangle to hit only those that touch it, at every depth, so a child may move and leave a child of its own.
 */
void WndOffsetChildren(WND *w, LONG dx, LONG dy, const RECT *screen_hit)
{
    for (WND *c = w->FirstChild; c; c = c->Next) {
        RECT touched;
        if (screen_hit && !RectIntersect(&touched, &c->WindowRect, screen_hit))
            continue;
        RectOffset(&c->WindowRect, dx, dy);
        RectOffset(&c->ClientRect, dx, dy);
        RgnOffset(&c->Update, dx, dy);
        WndOffsetChildren(c, dx, dy, screen_hit);
    }
}

void WndSetText(WND *w, PCWSTR text, ULONG chars)
{
    W32Free(w->Text);
    w->Text = nullptr;
    w->TextLength = 0;
    if (text) {
        w->Text = W32StrDup(text, chars);
        if (w->Text)
            w->TextLength = chars;
    }
    if (FrameHasCaption(w->Style, w->ExStyle)) {
        w->Flags |= WNDF_FRAME_DIRTY;
        if (w->Thread)
            QueueWake(w->Thread, QS_PAINT);
    }
    if (WndIsTopLevel(w)) {
        WndUpdateHostConfig(w, FALSE);
        ShellWindowRenamed(w);
    }
}

/* One screen update lock. References survive window destruction until unlock. */
BOOLEAN WndUpdateLockActive;
static WND *g_update_locked;
static W32THREAD *g_update_locker;
static void unlock_update(void);

/* visible regions. */

/* what a window occupies in screen coordinates: its window rectangle cut by its SetWindowRgn shape. */
static void shaped_window_region(const WND *w, REGION *out)
{
    RgnInit(out);
    if (!w->Shape) {
        RgnSetRect(out, &w->WindowRect);
        return;
    }
    RgnCopy(out, w->Shape);
    RgnOffset(out, w->WindowRect.left, w->WindowRect.top);
    RgnCombineRect(out, out, &w->WindowRect, RGN_AND);
}

static void cut_shaped_window(REGION *rgn, const WND *w)
{
    if (!w->Shape) {
        RgnCombineRect(rgn, rgn, &w->WindowRect, RGN_DIFF);
        return;
    }
    REGION s;
    shaped_window_region(w, &s);
    RgnCombine(rgn, rgn, &s, RGN_DIFF);
    RgnFree(&s);
}

static void keep_shaped_window(REGION *rgn, const WND *w)
{
    if (!w->Shape)
        return;
    REGION s;
    shaped_window_region(w, &s);
    RgnCombine(rgn, rgn, &s, RGN_AND);
    RgnFree(&s);
}

static void subtract_siblings_above(WND *w, REGION *rgn)
{
    for (WND *s = w->Prev; s; s = s->Prev)
        if ((s->Style & WS_VISIBLE) && !(s->ExStyle & WS_EX_TRANSPARENT))
            cut_shaped_window(rgn, s);
}

static void vis_rgn(WND *w, BOOLEAN client, BOOLEAN clip_siblings, BOOLEAN clip_children, REGION *out)
{
    RgnClear(out);
    if (!w || w == g_desktop || !WndIsVisible(w))
        return;
    WND *top = WndTopLevel(w);
    RgnSetRect(out, client ? &w->ClientRect : &w->WindowRect);
    keep_shaped_window(out, w);
    for (WND *c = w; c != top; c = c->Parent) {
        WND *p = c->Parent;
        RgnCombineRect(out, out, &p->ClientRect, RGN_AND);
        if (p != top)
            keep_shaped_window(out, p);
        if (c == w ? clip_siblings : (c->Style & WS_CLIPSIBLINGS) != 0)
            subtract_siblings_above(c, out);
    }
    RgnCombineRect(out, out, &top->WindowRect, RGN_AND);
    if (w != top)
        keep_shaped_window(out, top);
    if (clip_children)
        for (WND *c = w->FirstChild; c; c = c->Next)
            if ((c->Style & WS_VISIBLE) && !(c->ExStyle & WS_EX_TRANSPARENT))
                cut_shaped_window(out, c);
    RgnOffset(out, -top->WindowRect.left, -top->WindowRect.top);
    /* the surface may lag behind the window when it could not grow; never draw past it. */
    RECT surface = {0, 0, top->Surface ? top->Surface->Width : 0, top->Surface ? top->Surface->Height : 0};
    RgnCombineRect(out, out, &surface, RGN_AND);
}

void WndComputeVisRgn(WND *w, BOOLEAN client, ULONG dcx_flags, REGION *out)
{
    vis_rgn(w, client, (dcx_flags & DCX_CLIPSIBLINGS) || (w->Style & WS_CLIPSIBLINGS),
            (dcx_flags & DCX_CLIPCHILDREN) || (w->Style & WS_CLIPCHILDREN), out);
}

void WndClipUpdateLocked(DC *dc, REGION *out)
{
    WND *w = dc->Window;
    if (!g_update_locked || !w || (dc->VisFlags & DCX_LOCKWINDOWUPDATE))
        return;
    if (w == g_update_locked || WndIsChildOf(w, g_update_locked)) {
        RgnClear(out);
        return;
    }
    /* An ancestor/sibling DC must not paint over the locked part of the same
     * shared window surface. Keep application clipping and viewport intact. */
    WND *top = WndTopLevel(w);
    if (top && top == WndTopLevel(g_update_locked)) {
        REGION locked;
        shaped_window_region(g_update_locked, &locked);
        RgnOffset(&locked, -top->WindowRect.left, -top->WindowRect.top);
        RgnCombine(out, out, &locked, RGN_DIFF);
        RgnFree(&locked);
    }
}

static void unlock_update(void)
{
    WND *w = g_update_locked;
    g_update_locked = nullptr;
    g_update_locker = nullptr;
    WndUpdateLockActive = FALSE;
    WndBumpVisSerial();
    if (w) {
        if (!w->Header.Destroyed && !(w->Flags & WNDF_DESTROYING))
            WndInvalidateRegion(w, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
        UserDereference(&w->Header);
    }
}

BOOL NTAPI NtUserLockWindowUpdate(HWND hwnd)
{
    UserEnter();
    W32THREAD *thread = W32GetThread();
    WND *w = hwnd ? WndLookup(hwnd) : nullptr;
    ULONG error = 0;
    if (hwnd && !w)
        error = ERROR_INVALID_WINDOW_HANDLE;
    else if (g_update_locker && g_update_locker != thread)
        error = 1440; /* ERROR_SCREEN_ALREADY_LOCKED */
    else if ((w != nullptr) == (g_update_locked != nullptr))
        error = ERROR_INVALID_PARAMETER;
    else if (w) {
        UserReference(&w->Header);
        g_update_locked = w;
        g_update_locker = thread;
        WndUpdateLockActive = TRUE;
        WndBumpVisSerial();
    } else {
        unlock_update();
    }
    UserLeave();
    if (error)
        W32SetLastError(error);
    return !error;
}

void WndUpdateLockThreadGone(W32THREAD *thread)
{
    if (g_update_locker == thread)
        unlock_update();
}

/* invalidation. */

static void wake_paint(WND *w)
{
    if (w->Thread)
        QueueWake(w->Thread, QS_PAINT);
}

static ULONG g_sync_marking;
static void mark_sync_paint(WND *w)
{
    w->SyncPaint=TRUE;
    for(WND *p=w;p&&p!=g_desktop;p=p->Parent){
        if(p->SyncSubtree)break;
        p->SyncSubtree=TRUE;
    }
}

/* screen_rgn NULL invalidates the whole window. flags are RDW_*. */
void WndInvalidateRegion(WND *w, const REGION *screen_rgn, ULONG flags)
{
    if (!w || w == g_desktop || (w->Flags & WNDF_DESTROYING) || !WndIsVisible(w))
        return;
    REGION rgn;
    RgnInit(&rgn);
    if (screen_rgn) {
        RgnCopy(&rgn, screen_rgn);
        RgnCombineRect(&rgn, &rgn, &w->WindowRect, RGN_AND);
    } else {
        RgnSetRect(&rgn, &w->WindowRect);
    }
    if (RgnIsEmpty(&rgn)) {
        RgnFree(&rgn);
        return;
    }
    if (flags & (RDW_INVALIDATE | RDW_VALIDATE | RDW_INTERNALPAINT))
        w->Flags &= ~(WNDF_D3D_PAINT | WNDF_D3D_PAINT_RETRY);
    if (flags & RDW_INVALIDATE) {
        /* measured on windows 11: RDW_FRAME brings WM_NCPAINT, for a window without a frame and a part of the client too. */
        if (flags & RDW_FRAME) {
            /* what WM_NCPAINT is given: a frame that is dirty already for all of the window stays so. */
            RgnOffset(&rgn, -w->WindowRect.left, -w->WindowRect.top);
            if (!(w->Flags & WNDF_FRAME_DIRTY))
                RgnCopy(&w->FrameUpdate, &rgn);
            else if (!RgnIsEmpty(&w->FrameUpdate))
                RgnCombine(&w->FrameUpdate, &w->FrameUpdate, &rgn, RGN_OR);
            RgnOffset(&rgn, w->WindowRect.left, w->WindowRect.top);
            w->Flags |= WNDF_FRAME_DIRTY;
            if(g_sync_marking) mark_sync_paint(w);
        }
        REGION client;
        RgnInit(&client);
        RgnCombineRect(&client, &rgn, &w->ClientRect, RGN_AND);
        if (!RgnIsEmpty(&client)) {
            RgnCombine(&w->Update, &w->Update, &client, RGN_OR);
            if (flags & RDW_ERASE) {
                w->Flags |= WNDF_NEEDS_ERASE | WNDF_ERASE_PENDING;
                if(g_sync_marking) mark_sync_paint(w);
            }
        }
        RgnFree(&client);
        if (flags & RDW_INTERNALPAINT)
            w->Flags |= WNDF_INTERNAL_PAINT;
        wake_paint(w);
    } else if (flags & RDW_VALIDATE) {
        RgnCombine(&w->Update, &w->Update, &rgn, RGN_DIFF);
        if (flags & RDW_NOFRAME)
            ;
        else if (flags & RDW_FRAME)
            w->Flags &= ~WNDF_FRAME_DIRTY;
        if (flags & RDW_NOERASE)
            w->Flags &= ~(WNDF_NEEDS_ERASE | WNDF_ERASE_PENDING);
        if (flags & RDW_NOINTERNALPAINT)
            w->Flags &= ~WNDF_INTERNAL_PAINT;
        if (RgnIsEmpty(&w->Update))
            w->Flags &= ~(WNDF_NEEDS_ERASE | WNDF_ERASE_PENDING);
    } else if (flags & RDW_INTERNALPAINT) {
        w->Flags |= WNDF_INTERNAL_PAINT;
        wake_paint(w);
    }
    BOOLEAN children = (flags & RDW_ALLCHILDREN) || (!(flags & RDW_NOCHILDREN) && !(w->Style & WS_CLIPCHILDREN));
    if (children)
        for (WND *c = w->FirstChild; c; c = c->Next)
            if (c->Style & WS_VISIBLE)
                WndInvalidateRegion(c, &rgn, flags | RDW_FRAME);
    /* the parent erases under a transparent child, which draws itself again. */
    if (!children && (flags & RDW_INVALIDATE))
        for (WND *c = w->FirstChild; c; c = c->Next)
            if ((c->Style & WS_VISIBLE) && (c->ExStyle & WS_EX_TRANSPARENT))
                WndInvalidateRegion(c, &rgn, flags | RDW_FRAME);
    RgnFree(&rgn);
}

void WndInvalidate(WND *w, const RECT *client_rect, BOOLEAN erase, BOOLEAN children)
{
    if (!w)
        return;
    RECT r = client_rect ? *client_rect : (RECT){0, 0, w->ClientRect.right - w->ClientRect.left,
                                                 w->ClientRect.bottom - w->ClientRect.top};
    RectOffset(&r, w->ClientRect.left, w->ClientRect.top);
    REGION rgn;
    RgnInit(&rgn);
    RgnSetRect(&rgn, &r);
    WndInvalidateRegion(w, &rgn, RDW_INVALIDATE | (erase ? RDW_ERASE : 0) | (children ? RDW_ALLCHILDREN : 0));
    RgnFree(&rgn);
}

void WndValidate(WND *w, const RECT *client_rect)
{
    w->Flags &= ~(WNDF_D3D_PAINT | WNDF_D3D_PAINT_RETRY);
    if (!client_rect) {
        RgnClear(&w->Update);
        w->Flags &= ~(WNDF_NEEDS_ERASE | WNDF_ERASE_PENDING | WNDF_INTERNAL_PAINT);
        return;
    }
    RECT r = *client_rect;
    RectOffset(&r, w->ClientRect.left, w->ClientRect.top);
    RgnCombineRect(&w->Update, &w->Update, &r, RGN_DIFF);
    if (RgnIsEmpty(&w->Update))
        w->Flags &= ~(WNDF_NEEDS_ERASE | WNDF_ERASE_PENDING);
}

static BOOLEAN needs_paint(WND *w)
{
    if (w->LayerFlags & MIME_LAYER_UPDATE)
        return FALSE;
    return !RgnIsEmpty(&w->Update) || (w->Flags & (WNDF_FRAME_DIRTY | WNDF_INTERNAL_PAINT));
}

static WND *find_paint(WND *w, W32THREAD *t)
{
    for (; w; w = w->Next) {
        if (!(w->Style & WS_VISIBLE) || (w->Flags & WNDF_DESTROYING))
            continue;
        /* a transparent window waits for the siblings beneath it, which it draws over. */
        if ((w->ExStyle & WS_EX_TRANSPARENT) && w->Next) {
            WND *under = find_paint(w->Next, t);
            if (under)
                return under;
            if (w->Thread == t && needs_paint(w))
                return w;
            return find_paint(w->FirstChild, t);
        }
        if (w->Thread == t && needs_paint(w))
            return w;
        WND *c = find_paint(w->FirstChild, t);
        if (c)
            return c;
    }
    return nullptr;
}

WND *WndFindNeedsPaint(W32THREAD *t, HWND filter)
{
    if (!g_desktop)
        return nullptr;
    if (filter) {
        WND *f = WndLookup(filter);
        if (!f || !WndIsVisible(f))
            return nullptr;
        if (f->Thread == t && needs_paint(f))
            return f;
        return find_paint(f->FirstChild, t);
    }
    return find_paint(g_desktop->FirstChild, t);
}

/* host configuration. */

void WndUpdateHostConfig(WND *w, BOOLEAN activate)
{
    if (!WndIsTopLevel(w) || !(w->Flags & WNDF_HOST_WINDOW))
        return;
    HostConfigure(w, activate);
}

/* top level windows render into a surface the size of their window rectangle. */
void WndEnsureSurface(WND *w)
{
    if (!WndIsTopLevel(w) || w->Parent == nullptr || (w->ExStyle & 0x80000000u))
        return;
    LONG width = w->WindowRect.right - w->WindowRect.left;
    LONG height = w->WindowRect.bottom - w->WindowRect.top;
    if (width <= 0)
        width = 1;
    if (height <= 0)
        height = 1;
    if (w->Surface && w->Surface->Width == width && w->Surface->Height == height)
        return;
    BOOLEAN layered = (w->ExStyle & WS_EX_LAYERED) != 0;
    ULONG sflags = SURF_DEVICE | SURF_CONTIGUOUS | SURF_TOPDOWN;
    SURFACE *s = SurfaceCreate(width, height, 32, sflags);
    if (!s)
        return;
    s->Window = w;
    LONG copy_width = 0, copy_height = 0;
    if (w->Surface) {
        copy_width = W32Min(width, w->Surface->Width);
        copy_height = W32Min(height, w->Surface->Height);
        for (LONG y = 0; y < copy_height; y++) {
            PULONG row = (PULONG)(s->Bits + (SIZE_T)y * s->Stride);
            memcpy(row, w->Surface->Bits + (SIZE_T)y * w->Surface->Stride, (SIZE_T)copy_width * 4);
            if (!layered) {
                for (LONG x = copy_width; x < width; x++)
                    row[x] = 0xFF000000u;
            }
        }
        PaintRetireSurface(w->Surface);
    }
    /* the host blends by alpha, so what was never painted is black as on Windows and not see-through. */
    if (!layered) {
        for (LONG y = copy_height; y < height; y++) {
            PULONG row = (PULONG)(s->Bits + (SIZE_T)y * s->Stride);
            for (LONG x = 0; x < width; x++)
                row[x] = 0xFF000000u;
        }
    }
    w->Surface = s;
    WndBumpVisSerial();
    SurfaceSetDirty(s, &(RECT){0, 0, width, height});
    FrameSurfaceAlpha(w);
    if (!(w->Flags & WNDF_HOST_WINDOW)) {
        HostWindowCreate(w);
        w->Flags |= WNDF_HOST_WINDOW;
    }
}

/* messages helpers. */

static BOOLEAN alive(WND *w)
{
    return w && !w->Header.Destroyed;
}

static LRESULT send_kernel(WND *w, UINT msg, WPARAM wparam, PVOID data, ULONG kind, ULONG size)
{
    return MsgSendKernel(w, msg, wparam, (LPARAM)data, kind, size);
}

/* minimized windows belong to the monitor containing their restore rectangle. */
static RECT monitor_rect(const WND *w)
{
    return (w->Style & WS_MINIMIZE) && WndIsTopLevel((WND *)w) ? w->NormalRect : w->WindowRect;
}

/* the work area of the monitor a window rectangle is on, in the pixels of the window's awareness. */
static RECT work_of(const WND *w, const RECT *rect)
{
    RECT physical = *rect;
    DpiRectConvert(&physical, w->Awareness, DPI_PHYSICAL);
    RECT work = MonitorWorkOfRect(&physical);
    DpiRectConvert(&work, DPI_PHYSICAL, w->Awareness);
    return work;
}

void WndGetMinMaxInfo(WND *w, MINMAXINFO *mmi)
{
    UINT dpi = WndFrameDpi(w);
    memset(mmi, 0, sizeof(*mmi));
    FRAME_METRICS m;
    FrameGetMetrics(w->Style, w->ExStyle, dpi, &m);
    RECT mrect = monitor_rect(w);
    RECT work = work_of(w, &mrect);
    LONG work_w = work.right - work.left;
    LONG work_h = work.bottom - work.top;
    if (!WndIsTopLevel(w) && w->Parent) {
        work_w = w->Parent->ClientRect.right - w->Parent->ClientRect.left;
        work_h = w->Parent->ClientRect.bottom - w->Parent->ClientRect.top;
    }
    mmi->ptMaxSize = (POINT){work_w + 2 * m.Border, work_h + m.Border + m.Border};
    mmi->ptMaxPosition = (POINT){-m.Border, -m.Border};
    mmi->ptMinTrackSize = (POINT){MetricsGetFor(SM_CXMINTRACK, dpi, w->Awareness),
                                  MetricsGetFor(SM_CYMINTRACK, dpi, w->Awareness)};
    mmi->ptMaxTrackSize = (POINT){MetricsGetFor(SM_CXMAXTRACK, dpi, w->Awareness),
                                  MetricsGetFor(SM_CYMAXTRACK, dpi, w->Awareness)};
    if (w->Style & (WS_THICKFRAME | WS_CAPTION))
        send_kernel(w, WM_GETMINMAXINFO, 0, mmi, MIME_LPARAM_INOUT, sizeof(*mmi));
    mmi->ptMaxTrackSize.x = W32Max(mmi->ptMaxTrackSize.x, mmi->ptMinTrackSize.x);
    mmi->ptMaxTrackSize.y = W32Max(mmi->ptMaxTrackSize.y, mmi->ptMinTrackSize.y);
    w->MinTrack = mmi->ptMinTrackSize;
    w->MaxTrack = mmi->ptMaxTrackSize;
}

/* computes the client rectangle for a window rectangle given in parent coordinates. */
static void calc_client(WND *w, const RECT *window, const RECT *old_window, RECT *client, BOOLEAN full)
{
    /* the default processing of the message tells the window how much of the top the menu bar takes. */
    WND *saved = MenuBarCalcWindow;
    MenuBarCalcWindow = w;
    w->MenuBarHeight = 0;
    if (!full) {
        RECT r = *window;
        send_kernel(w, WM_NCCALCSIZE, FALSE, &r, MIME_LPARAM_INOUT, sizeof(r));
        *client = r;
        MenuBarCalcWindow = saved;
        return;
    }
    struct {
        NCCALCSIZE_PARAMS p;
        WINDOWPOS pos;
    } data;
    memset(&data, 0, sizeof(data));
    data.p.rgrc[0] = *window;
    data.p.rgrc[1] = *old_window;
    RECT old_client = w->ClientRect;
    screen_to_parent(w, &old_client);
    data.p.rgrc[2] = old_client;
    data.pos.hwnd = WndHandle(w);
    data.pos.x = window->left;
    data.pos.y = window->top;
    data.pos.cx = window->right - window->left;
    data.pos.cy = window->bottom - window->top;
    send_kernel(w, WM_NCCALCSIZE, TRUE, &data, MIME_LPARAM_INOUT, sizeof(data));
    *client = data.p.rgrc[0];
    MenuBarCalcWindow = saved;
}

/* positioning. */

static void notify_parent(WND *w, UINT event)
{
    if ((w->Style & WS_CHILD) && !(w->ExStyle & WS_EX_NOPARENTNOTIFY) && w->Parent && w->Parent != g_desktop)
        MsgSend(w->Parent, WM_PARENTNOTIFY, MAKEWPARAM(event, (WORD)w->Id), (LPARAM)WndHandle(w));
}

static void invalidate_screen_rect(WND *parent, const RECT *r)
{
    if (!parent || parent == g_desktop)
        return;
    REGION rgn;
    RgnInit(&rgn);
    RgnSetRect(&rgn, r);
    WndInvalidateRegion(parent, &rgn, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    RgnFree(&rgn);
}

/*
 * moves the pixels of a region of a surface by dx,dy, dst being where they land. the rectangles are taken in the order
 * that never reads one already written.
 */
static void copy_surface_bits(SURFACE *s, const REGION *dst, LONG dx, LONG dy)
{
    /* When x and y move in opposite directions, reverse each band within the traversal. */
    BOOLEAN reverse_band = (dy > 0 && dx < 0) || (dy < 0 && dx > 0);
    ULONG lo = 0, hi = 0;
    for (ULONG n = 0; n < dst->Count; n++) {
        ULONG i = dy > 0 || (!dy && dx > 0) ? dst->Count - 1 - n : n;
        if (reverse_band) {
            if (i < lo || i >= hi) {
                lo = i;
                hi = i + 1;
                while (lo && dst->Rects[lo - 1].top == dst->Rects[i].top)
                    lo--;
                while (hi < dst->Count && dst->Rects[hi].top == dst->Rects[i].top)
                    hi++;
            }
            i = lo + (hi - 1 - i);
        }
        const RECT *r = &dst->Rects[i];
        SIZE_T bytes = (SIZE_T)(r->right - r->left) * 4;
        for (LONG row = 0; row < r->bottom - r->top; row++) {
            LONG y = dy > 0 ? r->bottom - 1 - row : r->top + row;
            memmove(s->Bits + (SIZE_T)y * s->Stride + (SIZE_T)r->left * 4,
                    s->Bits + (SIZE_T)(y - dy) * s->Stride + (SIZE_T)(r->left - dx) * 4, bytes);
        }
    }
    SurfaceMarkDirty(s, &dst->Extents);
}

static void fill_surface(SURFACE *s, const RECT *r, ULONG px)
{
    for (LONG y = r->top; y < r->bottom; y++) {
        PULONG row = (PULONG)(s->Bits + (SIZE_T)y * s->Stride);
        for (LONG x = r->left; x < r->right; x++)
            row[x] = px;
    }
}

/*
 * a top level window whose client area moves in it, as when its frame changes: the frame windows draws is not in the
 * redirection surface, which still holds what it held there, the white a window with a border starts with, and the
 * pixels of the client area that stay valid move with it unless SWP_NOCOPYBITS. measured on windows.
 */
static void client_bits(WND *w, const RECT *old_window, const RECT *old_client, UINT flags)
{
    SURFACE *s = w->Surface;
    LONG old_x = old_client->left - old_window->left, old_y = old_client->top - old_window->top;
    LONG new_x = w->ClientRect.left - w->WindowRect.left, new_y = w->ClientRect.top - w->WindowRect.top;
    if (!s || s->Bpp != 32 || (w->LayerFlags & MIME_LAYER_UPDATE) || (old_x == new_x && old_y == new_y))
        return;
    RECT bounds = {0, 0, s->Width, s->Height};
    RECT client = {old_x, old_y, old_x + (old_client->right - old_client->left), old_y + (old_client->bottom - old_client->top)};
    if (flags & SWP_FRAMECHANGED) {
        REGION frame;
        RgnInit(&frame);
        RECT window = {0, 0, old_window->right - old_window->left, old_window->bottom - old_window->top};
        RgnSetRect(&frame, &window);
        RgnCombineRect(&frame, &frame, &client, RGN_DIFF);
        RgnCombineRect(&frame, &frame, &bounds, RGN_AND);
        for (ULONG i = 0; i < frame.Count; i++)
            fill_surface(s, &frame.Rects[i], 0xFFFFFFFFu);
        RgnFree(&frame);
    }
    if (!(flags & SWP_NOCOPYBITS)) {
        LONG width = W32Min(client.right - client.left, w->ClientRect.right - w->ClientRect.left);
        LONG height = W32Min(client.bottom - client.top, w->ClientRect.bottom - w->ClientRect.top);
        RECT to = {new_x, new_y, new_x + width, new_y + height}, from = {old_x, old_y, old_x + width, old_y + height};
        RectOffset(&from, new_x - old_x, new_y - old_y);
        REGION kept;
        RgnInit(&kept);
        RgnSetRect(&kept, &to);
        RgnCombineRect(&kept, &kept, &bounds, RGN_AND);
        RgnCombineRect(&kept, &kept, &from, RGN_AND);
        RectOffset(&bounds, new_x - old_x, new_y - old_y);
        RgnCombineRect(&kept, &kept, &bounds, RGN_AND);
        if (!RgnIsEmpty(&kept))
            copy_surface_bits(s, &kept, new_x - old_x, new_y - old_y);
        RgnFree(&kept);
    }
    RECT all = {0, 0, s->Width, s->Height};
    SurfaceMarkDirty(s, &all);
}

/* the windows zorder_top_level moves with w, top first. */
static ULONG zorder_members(WND *w, HWND after, WND **list, ULONG max)
{
    if (after == HWND_NOTOPMOST)
        return 0;
    if (after == HWND_BOTTOM)
        return owner_tree(w, list, max, FALSE);
    WND *target = after && after != HWND_TOPMOST ? WndLookup(after) : nullptr;
    if (target && (target->Parent != g_desktop || is_message_window(target)))
        target = nullptr;
    if (!target)
        return owner_tree(w, list, max, TRUE);
    if (target == w)
        return 0;
    ULONG n = owned_group(w, list, 0, max, 0);
    if (w->Prev == target || listed(list, n, target))
        return 0;
    return tree_root(w) != tree_root(target) ? owner_tree(w, list, max, FALSE) : n;
}

/*
 * ZOrderByOwner puts the windows that move with w in the same SetWindowPos, so each of them hears of it, in the order
 * they end in, measured on windows 11. only the windows of the thread of w are told here.
 */
typedef struct {
    WND **list, **prev;
    ULONG count, self;
    WND *inline_buf[64];
} ZGROUP;

static void zgroup_begin(ZGROUP *g, WND *w, HWND after, UINT flags)
{
    g->list = nullptr;
    g->prev = nullptr;
    g->count = 0;
    g->self = 0;
    if ((flags & (SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING)) || !WndIsTopLevel(w) || is_message_window(w))
        return;
    ULONG max = 0;
    for (WND *c = g_desktop->FirstChild; c; c = c->Next)
        max++;
    WND **list = 2 * max <= RTL_NUMBER_OF(g->inline_buf) ? g->inline_buf : W32Alloc(2 * max * sizeof(WND *));
    if (!list)
        return;
    ULONG n = zorder_members(w, after, list, max), kept = 0;
    for (ULONG i = 0; i < n; i++)
        if (list[i] == w || list[i]->Thread == w->Thread)
            list[kept++] = list[i];
    if (kept < 2) {
        if (list != g->inline_buf)
            W32Free(list);
        return;
    }
    g->list = list;
    g->prev = list + max;
    g->count = kept;
    for (ULONG i = 0; i < kept; i++) {
        UserReference(&list[i]->Header);
        g->prev[i] = list[i]->Prev;
        if (list[i] == w)
            g->self = i;
    }
}

static void zgroup_changing(ZGROUP *g, BOOLEAN above, HWND after)
{
    ULONG from = above ? 0 : g->self + 1, to = above ? g->self : g->count;
    for (ULONG i = from; i < to; i++) {
        WND *m = g->list[i];
        if (!alive(m))
            continue;
        WINDOWPOS pos = {WndHandle(m), i ? WndHandle(g->list[i - 1]) : after, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE};
        send_kernel(m, WM_WINDOWPOSCHANGING, 0, &pos, MIME_LPARAM_INOUT, sizeof(pos));
    }
}

/* a window that kept its place is not told again. */
static void zgroup_changed(ZGROUP *g, BOOLEAN above)
{
    ULONG from = above ? 0 : g->self + 1, to = above ? g->self : g->count;
    for (ULONG i = from; i < to; i++) {
        WND *m = g->list[i];
        if (!alive(m) || m->Prev == g->prev[i])
            continue;
        RECT r = m->WindowRect;
        screen_to_parent(m, &r);
        WINDOWPOS pos = {WndHandle(m), m->Prev ? WndHandle(m->Prev) : HWND_TOP, r.left, r.top, r.right - r.left,
                         r.bottom - r.top,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOCLIENTMOVE | SWP_NOCLIENTSIZE |
                             (WndIsVisible(m) ? 0 : SWP_NOREDRAW)};
        send_kernel(m, WM_WINDOWPOSCHANGED, 0, &pos, MIME_LPARAM_IN, sizeof(pos));
    }
}

static void zgroup_end(ZGROUP *g)
{
    for (ULONG i = 0; i < g->count; i++)
        UserDereference(&g->list[i]->Header);
    if (g->list && g->list != g->inline_buf)
        W32Free(g->list);
}

static void sync_paint(WND *w)
{
    if(!w || w==g_desktop || !WndIsVisible(w) || (w->Flags&WNDF_DESTROYING)) return;
    if(!w->SyncSubtree&&!w->SyncPaint)return;
    w->SyncSubtree=FALSE;
    UserReference(&w->Header);
    if(w->SyncPaint) {w->SyncPaint=FALSE;PaintSync(w);}
    if(alive(w) && (w->Style&WS_CLIPCHILDREN)) {
        ULONG count=0;for(WND *c=w->FirstChild;c;c=c->Next) count++;
        HWND local[32];
        HWND *list=count==0?nullptr:(count<=32?local:W32Alloc(count*sizeof(HWND)));
        if(list) {
            count=0;for(WND *c=w->FirstChild;c;c=c->Next)list[count++]=WndHandle(c);
            for(ULONG i=0;i<count&&alive(w);i++){WND*c=WndLookup(list[i]);if(c&&c->Parent==w)sync_paint(c);}
            if(list!=local)W32Free(list);
        }
    }
    UserDereference(&w->Header);
}

void WndSetPos(WND *w, WND *after_wnd, LONG x, LONG y, LONG cx, LONG cy, UINT flags)
{
    if (!w || w == g_desktop)
        return;
    ScreenSerial++;
    UserReference(&w->Header);
    HWND after = (HWND)after_wnd;
    WINDOWPOS pos = {WndHandle(w), after, x, y, cx, cy, flags};
    RECT old_window = w->WindowRect;
    screen_to_parent(w, &old_window);
    if (pos.flags & SWP_NOMOVE) {
        pos.x = old_window.left;
        pos.y = old_window.top;
    }
    if (pos.flags & SWP_NOSIZE) {
        pos.cx = old_window.right - old_window.left;
        pos.cy = old_window.bottom - old_window.top;
    }
    /*
     * WM_WINDOWPOSCHANGING gets the place and size as the caller gave them, whatever the flags keep, and SWP_SHOWWINDOW
     * of a window that is shown already: measured on windows 11, the flag that changes nothing goes afterwards.
     */
    if ((pos.flags & SWP_HIDEWINDOW) && !(w->Style & WS_VISIBLE))
        pos.flags &= ~SWP_HIDEWINDOW;
    ZGROUP group;
    zgroup_begin(&group, w, after, flags);
    zgroup_changing(&group, TRUE, after);
    if (!alive(w))
        goto done;
    if (!(pos.flags & SWP_NOSENDCHANGING)) {
        send_kernel(w, WM_WINDOWPOSCHANGING, 0, &pos, MIME_LPARAM_INOUT, sizeof(pos));
        zgroup_changing(&group, FALSE, after);
        if (!alive(w))
            goto done;
        /*
         * the program may have moved the window meanwhile. what it wrote over a position or size the flags keep is
         * ignored: delphi forms write their own bounds there whatever the flags say.
         */
        old_window = w->WindowRect;
        screen_to_parent(w, &old_window);
        if (pos.flags & SWP_NOMOVE) {
            pos.x = old_window.left;
            pos.y = old_window.top;
        }
        if (pos.flags & SWP_NOSIZE) {
            pos.cx = old_window.right - old_window.left;
            pos.cy = old_window.bottom - old_window.top;
        }
    }
    if ((pos.flags & SWP_SHOWWINDOW) && (w->Style & WS_VISIBLE))
        pos.flags &= ~SWP_SHOWWINDOW;
    if (pos.cx < 0)
        pos.cx = 0;
    if (pos.cy < 0)
        pos.cy = 0;

    RECT new_window = {pos.x, pos.y, pos.x + pos.cx, pos.y + pos.cy};
    BOOLEAN moved = new_window.left != old_window.left || new_window.top != old_window.top;
    BOOLEAN sized = (new_window.right - new_window.left) != (old_window.right - old_window.left) ||
                    (new_window.bottom - new_window.top) != (old_window.bottom - old_window.top);
    RECT old_screen = w->WindowRect;
    RECT old_client_screen = w->ClientRect;
    BOOLEAN was_visible = WndIsVisible(w);
    /* what the window procedure is told of the client area: it is told of a move or a size that happened to it. */
    BOOLEAN client_moved = FALSE, client_sized = FALSE;
    /* a child that only moves keeps what it shows: its pixels follow it and only what the move uncovers is painted. */
    BOOLEAN copy_bits = moved && !sized && was_visible && !WndIsTopLevel(w) &&
                        !(pos.flags & (SWP_NOCOPYBITS | SWP_NOREDRAW | SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_HIDEWINDOW));
    REGION old_vis;
    RgnInit(&old_vis);
    if (copy_bits)
        vis_rgn(w, FALSE, TRUE, FALSE, &old_vis);

    if (moved || sized || (pos.flags & SWP_FRAMECHANGED)) {
        RECT client;
        if (sized || (pos.flags & SWP_FRAMECHANGED)) {
            calc_client(w, &new_window, &old_window, &client, TRUE);
            if (!alive(w))
                goto done;
        } else {
            /* a move alone does not ask the window for its client area, which moves with it. */
            client = w->ClientRect;
            screen_to_parent(w, &client);
            RectOffset(&client, new_window.left - old_window.left, new_window.top - old_window.top);
        }
        if (w->Style & WS_MINIMIZE)
            client = (RECT){new_window.left, new_window.top, new_window.left, new_window.top};
        RECT win_screen = new_window, client_screen = client;
        parent_to_screen(w->Parent, w->Awareness, &win_screen);
        parent_to_screen(w->Parent, w->Awareness, &client_screen);
        /* the children of a window laid out from the right keep their place from its right edge. */
        LONG dx = (w->ExStyle & WS_EX_LAYOUTRTL) ? client_screen.right - w->ClientRect.right
                                                 : client_screen.left - w->ClientRect.left;
        LONG dy = client_screen.top - w->ClientRect.top;
        client_moved = (client_screen.left - w->ClientRect.left) || dy;
        client_sized = (client_screen.right - client_screen.left) != (w->ClientRect.right - w->ClientRect.left) ||
                       (client_screen.bottom - client_screen.top) != (w->ClientRect.bottom - w->ClientRect.top);
        /* children follow the client origin. */
        if (dx || dy) {
            for (WND *c = w->FirstChild; c; c = c->Next)
                offset_tree(c, dx, dy);
            RgnOffset(&w->Update, dx, dy);
        }
        w->WindowRect = win_screen;
        w->ClientRect = client_screen;
        RgnCombineRect(&w->Update, &w->Update, &w->ClientRect, RGN_AND);
    }

    if (!(pos.flags & SWP_NOZORDER) && w->Parent) {
        BOOLEAN zchanged;
        if (w->Parent != g_desktop || is_message_window(w) || (pos.flags & SWP_NOOWNERZORDER))
            zchanged = zorder_alone(w, pos.hwndInsertAfter);
        else
            zchanged = zorder_top_level(w, pos.hwndInsertAfter);
        if (!zchanged)
            pos.flags |= SWP_NOZORDER;
    }

    if (pos.flags & SWP_SHOWWINDOW)
        w->Style |= WS_VISIBLE;
    else if (pos.flags & SWP_HIDEWINDOW)
        w->Style &= ~WS_VISIBLE;
    if (pos.flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW))
        PropSetRedraw(w, FALSE);
    WndBumpVisSerial();
    BOOLEAN visible = WndIsVisible(w);
    if (visible != was_visible)
        ShellWindowShown(w, visible);

    g_sync_marking++;
    if (WndIsTopLevel(w)) {
        if (pos.flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW))
            w->ShownInactive = (pos.flags & SWP_SHOWWINDOW) && (pos.flags & SWP_NOACTIVATE) && InputForeground != w;
        if (visible && !(w->Style & WS_MINIMIZE)) {
            WndEnsureSurface(w);
        } else if (w->Present) {
            PaintRetireSurface(w->Present);
            w->Present = nullptr;
        }
        if (visible && !(w->Style & WS_MINIMIZE) && !(pos.flags & SWP_SHOWWINDOW))
            client_bits(w, &old_screen, &old_client_screen, pos.flags);
        if (!(pos.flags & SWP_NOREDRAW) && (sized || (pos.flags & (SWP_FRAMECHANGED | SWP_SHOWWINDOW))) && visible && !(w->Style & WS_MINIMIZE)) {
            w->Flags |= WNDF_FRAME_DIRTY;
            RgnClear(&w->FrameUpdate);
            UINT cls=w->Class?w->Class->Style:0;
            LONG ow=old_client_screen.right-old_client_screen.left,oh=old_client_screen.bottom-old_client_screen.top;
            LONG nw=w->ClientRect.right-w->ClientRect.left,nh=w->ClientRect.bottom-w->ClientRect.top;
            BOOLEAN whole=(pos.flags&(SWP_FRAMECHANGED|SWP_SHOWWINDOW)) || !w->Surface ||
                ((cls&CS_HREDRAW)&&ow!=nw) || ((cls&CS_VREDRAW)&&oh!=nh);
            if(whole) WndInvalidateRegion(w,nullptr,RDW_INVALIDATE|RDW_ERASE|RDW_FRAME|RDW_ALLCHILDREN);
            else {
                REGION grown;RgnInit(&grown);RgnSetRect(&grown,&w->ClientRect);
                RECT kept={w->ClientRect.left,w->ClientRect.top,w->ClientRect.left+ow,w->ClientRect.top+oh};
                RgnCombineRect(&grown,&grown,&kept,RGN_DIFF);
                if(!RgnIsEmpty(&grown))WndInvalidateRegion(w,&grown,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN);
                RgnFree(&grown);mark_sync_paint(w);
            }
        }
        if (w->Flags & WNDF_HOST_WINDOW)
            WndUpdateHostConfig(w, FALSE);
    } else if (!(pos.flags & SWP_NOREDRAW)) {
        BOOLEAN changed = moved || sized || (pos.flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW | SWP_FRAMECHANGED)) ||
                          !(pos.flags & SWP_NOZORDER);
        WND *top = WndTopLevel(w);
        if (changed && copy_bits && (pos.flags & SWP_NOZORDER) && visible &&
            top->Surface && top->Surface->Bpp == 32) {
            LONG dx = w->WindowRect.left - old_screen.left, dy = w->WindowRect.top - old_screen.top;
            REGION new_vis, kept;
            RgnInit(&new_vis);
            RgnInit(&kept);
            vis_rgn(w, FALSE, TRUE, FALSE, &new_vis);
            /* the surface may have been made again since. */
            RECT surface = {0, 0, top->Surface->Width, top->Surface->Height};
            RgnCombineRect(&old_vis, &old_vis, &surface, RGN_AND);
            RgnOffset(&old_vis, dx, dy);
            RgnCombine(&kept, &new_vis, &old_vis, RGN_AND);
            copy_surface_bits(top->Surface, &kept, dx, dy);
            RgnCombine(&new_vis, &new_vis, &kept, RGN_DIFF);
            if (!RgnIsEmpty(&new_vis)) {
                RgnOffset(&new_vis, top->WindowRect.left, top->WindowRect.top);
                WndInvalidateRegion(w, &new_vis, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
            }
            REGION left;
            RgnInit(&left);
            RgnSetRect(&left, &old_screen);
            cut_shaped_window(&left, w);
            if (!RgnIsEmpty(&left))
                WndInvalidateRegion(w->Parent, &left, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
            RgnFree(&left);
            RgnFree(&kept);
            RgnFree(&new_vis);
        } else if (changed) {
                UINT cls=w->Class?w->Class->Style:0;
                LONG ow=old_screen.right-old_screen.left,oh=old_screen.bottom-old_screen.top;
                LONG nw=w->WindowRect.right-w->WindowRect.left,nh=w->WindowRect.bottom-w->WindowRect.top;
                BOOLEAN keeps=sized&&!moved&&was_visible&&(pos.flags&SWP_NOZORDER)&&
                    !(pos.flags&(SWP_SHOWWINDOW|SWP_FRAMECHANGED|SWP_NOCOPYBITS))&&
                    !((cls&CS_HREDRAW)&&ow!=nw)&&!((cls&CS_VREDRAW)&&oh!=nh);
            if(was_visible && (pos.flags & SWP_NOZORDER)){
                REGION uncovered;RgnInit(&uncovered);RgnSetRect(&uncovered,&old_screen);
                if(visible)RgnCombineRect(&uncovered,&uncovered,&w->WindowRect,RGN_DIFF);
                if(!RgnIsEmpty(&uncovered))WndInvalidateRegion(w->Parent,&uncovered,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN);
                RgnFree(&uncovered);
            }else if(visible)invalidate_screen_rect(w->Parent,&w->WindowRect);
            if(visible){
                if(keeps){
                    REGION grown;RgnInit(&grown);RgnSetRect(&grown,&w->WindowRect);
                    RgnCombineRect(&grown,&grown,&old_screen,RGN_DIFF);
                    if(!RgnIsEmpty(&grown))WndInvalidateRegion(w->Parent,&grown,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN);
                    RgnFree(&grown);
                } else if (sized || (pos.flags & (SWP_SHOWWINDOW | SWP_FRAMECHANGED)) || !(pos.flags & SWP_NOZORDER) ||
                    !(pos.flags & SWP_NOCOPYBITS) || moved)
                    WndInvalidateRegion(w, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
            }
        }
    }
    g_sync_marking--;
    RgnFree(&old_vis);

    /* a visible top level window placed without SWP_NOACTIVATE becomes active, as BringWindowToTop makes it. */
    if (!(pos.flags & SWP_NOACTIVATE) && WndIsTopLevel(w) && visible && !(w->ExStyle & WS_EX_NOACTIVATE) &&
        ((pos.flags & SWP_SHOWWINDOW) || w->Thread == W32GetThread()))
        WndActivate(w, FALSE);
    /*
     * a child that is hidden gives the focus it or a child holds to its parent. one that was hidden already keeps
     * it: a dialog page sets the focus to one of its controls, is moved in place and only then shown.
     */
    if ((((pos.flags & SWP_HIDEWINDOW) && !WndIsTopLevel(w)) ||
         ((pos.flags & SWP_STATECHANGED) && (w->Style & WS_MINIMIZE))) &&
        w->Thread) {
        W32THREAD *t = w->Thread;
        WND *focus = WndLookup(t->Focus);
        if (focus && (focus == w || WndIsChildOf(focus, w)))
            WndSetFocus(w->Parent && w->Parent != g_desktop ? w->Parent : nullptr);
    }

    /* a child that is positioned without SWP_NOACTIVATE is told so before its window position is final: Windows sends
     * WM_CHILDACTIVATE from SetWindowPos (xxxSwpActivate), which is how an MDI child that is brought to the top, moved or
     * sized becomes the active document, and how a program that does the activation itself has it done below. */
    if (!(pos.flags & SWP_NOACTIVATE) && (w->Style & (WS_CHILD | WS_POPUP)) == WS_CHILD && alive(w))
        MsgSend(w, WM_CHILDACTIVATE, 0, 0);
    if (!alive(w))
        goto done;
    if ((w->Flags & WNDF_INITIAL_LAYOUT) && (pos.flags & SWP_SHOWWINDOW)) {
        w->Flags &= ~WNDF_INITIAL_LAYOUT;
        client_moved = client_sized = TRUE;
    }
    pos.flags |= (moved ? 0 : SWP_NOMOVE) | (sized ? 0 : SWP_NOSIZE) | (client_moved ? 0 : SWP_NOCLIENTMOVE) |
                 (client_sized ? 0 : SWP_NOCLIENTSIZE);
    RECT final = w->WindowRect;
    screen_to_parent(w, &final);
    pos.x = final.left;
    pos.y = final.top;
    pos.cx = final.right - final.left;
    pos.cy = final.bottom - final.top;
    /* Windows does not tell a window of a call that changed nothing. */
    BOOLEAN same = !moved && !sized && !client_moved && !client_sized && (pos.flags & SWP_NOZORDER) &&
                   !(pos.flags & (SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_HIDEWINDOW));
    if(!same && !(pos.flags&(SWP_DEFERERASE|SWP_NOREDRAW))) {
        W32THREAD *self=W32GetThread();WND *top=WndTopLevel(w),*previous=self?self->UpdatingTop:nullptr;
        if(self && top && top->Thread==self)self->UpdatingTop=top;
        sync_paint(WndIsTopLevel(w)?w:w->Parent);
        if(self)self->UpdatingTop=previous;
        if(!alive(w))goto done;
    }
    zgroup_changed(&group, TRUE);
    if (!same && (!(pos.flags & SWP_NOSENDCHANGING) || moved || sized || (pos.flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW))))
        send_kernel(w, WM_WINDOWPOSCHANGED, 0, &pos, MIME_LPARAM_IN, sizeof(pos));
    zgroup_changed(&group, FALSE);
    if ((moved || sized) && alive(w))
        WndCheckMonitorDpi(w);
    if (alive(w))
        ScreenLayersChanged(w);
done:
    zgroup_end(&group);
    UserDereference(&w->Header);
}

static void maximized_rect(WND *w, RECT *r)
{
    MINMAXINFO mmi;
    WndGetMinMaxInfo(w, &mmi);
    if (!alive(w)) {
        *r = (RECT){0};
        return;
    }
    RECT mrect = monitor_rect(w);
    RECT work = work_of(w, &mrect);
    r->left = (WndIsTopLevel(w) ? work.left : 0) + mmi.ptMaxPosition.x;
    r->top = (WndIsTopLevel(w) ? work.top : 0) + mmi.ptMaxPosition.y;
    r->right = r->left + mmi.ptMaxSize.x;
    r->bottom = r->top + mmi.ptMaxSize.y;
}

/* a theme change goes to the window and all of its children, a system color change only to the top level ones. */
static void post_theme_change(WND *w)
{
    if (w->Thread)
        QueuePost(w->Thread, WndHandle(w), WM_THEMECHANGED, 0, 0);
    for (WND *c = w->FirstChild; c; c = c->Next)
        if (!(c->Flags & WNDF_DESTROYING))
            post_theme_change(c);
}

void WndSystemChanged(void)
{
    WND *desktop = WndDesktop();
    for (WND *c = desktop ? desktop->FirstChild : nullptr; c; c = c->Next) {
        if (c->Flags & WNDF_DESTROYING)
            continue;
        if (c->Thread)
            QueuePost(c->Thread, WndHandle(c), WM_SYSCOLORCHANGE, 0, 0);
        post_theme_change(c);
        if (c->Style & WS_VISIBLE)
            WndInvalidateRegion(c, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
    }
}

/* resize the desktop to the display and maximized windows to the work area, then notify top level windows. */
void WndDisplayChanged(void)
{
    if (!g_desktop)
        return;
    g_desktop->WindowRect = (RECT){0, 0, W32Display.Width, W32Display.Height};
    g_desktop->ClientRect = g_desktop->WindowRect;
    WndBumpVisSerial();

    /* Both the min/max query and positioning can destroy or reorder windows. */
    HWND local[64];
    ULONG count = 0;
    for (WND *c = g_desktop->FirstChild; c; c = c->Next)
        count++;
    HWND *top = count <= RTL_NUMBER_OF(local) ? local : W32Alloc(count * sizeof(HWND));
    if (!top)
        top = local;
    ULONG capacity = top == local ? RTL_NUMBER_OF(local) : count;
    count = 0;
    for (WND *c = g_desktop->FirstChild; c && count < capacity; c = c->Next)
        if (!(c->Flags & WNDF_DESTROYING))
            top[count++] = WndHandle(c);

    for (ULONG i = 0; i < count; i++) {
        WND *c = (WND *)UserLookup(top[i], USER_TYPE_WINDOW);
        if (!WndIsTopLevel(c) || (c->Flags & WNDF_DESTROYING))
            continue;
        if ((c->Style & WS_MAXIMIZE) && !(c->Flags & WNDF_FULLSCREEN)) {
            RECT r;
            UserReference(&c->Header);
            maximized_rect(c, &r);
            if (alive(c) && WndIsTopLevel(c) && (c->Style & WS_MAXIMIZE) &&
                !(c->Flags & (WNDF_DESTROYING | WNDF_FULLSCREEN)))
                WndSetPos(c, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
            UserDereference(&c->Header);
            c = (WND *)UserLookup(top[i], USER_TYPE_WINDOW);
        }
        if (WndIsTopLevel(c) && !(c->Flags & WNDF_DESTROYING) && c->Thread)
            QueuePost(c->Thread, top[i], WM_DISPLAYCHANGE, W32Display.Bits,
                      MAKELPARAM((WORD)W32Display.Width, (WORD)W32Display.Height));
    }
    for (ULONG i = 0; i < count; i++) {
        WND *c = WndLookup(top[i]);
        if (WndIsTopLevel(c))
            WndCheckMonitorDpi(c);
    }
    if (top != local)
        W32Free(top);
}

void WndMinimizeCapabilityChanged(void)
{
    if (!g_desktop)
        return;
    for (WND *c = g_desktop->FirstChild; c; c = c->Next) {
        if (c->Flags & WNDF_DESTROYING)
            continue;
        MenuRefreshWindowState(c);
        if (FrameHasCaption(c->Style, c->ExStyle)) {
            c->Flags |= WNDF_FRAME_DIRTY;
            if (c->Thread)
                QueueWake(c->Thread, QS_PAINT);
        }
    }
}

/* per-monitor-aware windows use their own DPI; others use system DPI. */
UINT WndHostDpi(WND *w)
{
    WND *top = WndTopLevel(w);
    if (top && top->Awareness >= DPI_AWARE_PER_MONITOR && top->Dpi)
        return top->Dpi;
    return top ? WndMonitorDpi(top) : W32SystemDpi();
}

static void set_tree_dpi(WND *w, UINT dpi)
{
    w->Dpi = dpi;
    for (WND *c = w->FirstChild; c; c = c->Next)
        if (c->Awareness >= DPI_AWARE_PER_MONITOR)
            set_tree_dpi(c, dpi);
}

/* whether the dpi of the window reaches its children: always for per monitor v2, on request for per monitor. */
BOOLEAN WndBroadcastsDpi(const WND *w)
{
    return w->Awareness >= DPI_AWARE_PER_MONITOR && (w->Flags & WNDF_DPI_CHILDREN);
}

/* the descendants in the order of a tree walk, parents first. */
static ULONG collect_descendants(WND *w, HWND *out, ULONG capacity, ULONG count)
{
    for (WND *c = w->FirstChild; c; c = c->Next) {
        if (c->Flags & WNDF_DESTROYING)
            continue;
        if (count < capacity)
            out[count] = WndHandle(c);
        count = collect_descendants(c, out, capacity, count + 1);
    }
    return count;
}

static void send_child_dpi(HWND handle, BOOLEAN before)
{
    WND *c = WndLookup(handle);
    if (!c || c->Awareness < DPI_AWARE_PER_MONITOR || (c->Flags & WNDF_DESTROYING))
        return;
    UserReference(&c->Header);
    MsgSend(c, before ? WM_DPICHANGED_BEFOREPARENT : WM_DPICHANGED_AFTERPARENT, 0, 0);
    /* the frame is recalculated at the new dpi once the child knows. */
    if (before && alive(c))
        WndSetPos(c, nullptr, 0, 0, 0, 0,
                  SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    UserDereference(&c->Header);
}

/*
 * the rectangle a window of the dpi it is on gets at another one: the program is asked for the size first, as
 * WM_GETDPISCALEDSIZE, when the dpi reaches its children. else the size scales and the corner stays.
 */
static RECT dpi_candidate_rect(WND *w, UINT old, UINT dpi)
{
    RECT current = w->WindowRect;
    if (WndBroadcastsDpi(w)) {
        SIZE size = {current.right - current.left, current.bottom - current.top};
        UserReference(&w->Header);
        LRESULT handled = send_kernel(w, WM_GETDPISCALEDSIZE, dpi, &size, MIME_LPARAM_INOUT, sizeof(size));
        UserDereference(&w->Header);
        if (handled)
            return (RECT){current.left, current.top, current.left + size.cx, current.top + size.cy};
    }
    return (RECT){current.left, current.top, current.left + W32MulDiv(current.right - current.left, (LONG)dpi, (LONG)old),
                  current.top + W32MulDiv(current.bottom - current.top, (LONG)dpi, (LONG)old)};
}

/*
 * the dpi of a window tree has changed and the windows tell their programs, in the order of windows: the children
 * of the tree hear WM_DPICHANGED_BEFOREPARENT from the last to the first, the top level window gets
 * WM_DPICHANGED with the rectangle it should have, and the children hear WM_DPICHANGED_AFTERPARENT from the
 * first to the last. a window that does not reach its children is told alone.
 */
void WndNotifyDpiChanged(WND *w, UINT old, const RECT *suggested)
{
    UINT dpi = w->Dpi;
    BOOLEAN top = WndIsTopLevel(w), broadcast = WndBroadcastsDpi(w);
    RECT rect = {};
    if (top)
        rect = suggested ? *suggested : dpi_candidate_rect(w, old, dpi);
    HWND small[32];
    HWND *list = small;
    ULONG count = 0, capacity = RTL_NUMBER_OF(small);
    UserReference(&w->Header);
    if (broadcast) {
        count = collect_descendants(w, small, capacity, 0);
        if (count > capacity) {
            capacity = count;
            list = W32Alloc(capacity * sizeof(HWND));
            if (!list) {
                list = small;
                count = capacity = RTL_NUMBER_OF(small);
            } else {
                count = collect_descendants(w, list, capacity, 0);
            }
        }
    }
    for (ULONG i = count; i > 0 && alive(w); i--)
        send_child_dpi(list[i - 1], TRUE);
    if (alive(w) && top) {
        send_kernel(w, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), &rect, MIME_LPARAM_IN, sizeof(rect));
        if (alive(w))
            WndSetPos(w, nullptr, 0, 0, 0, 0,
                      SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    } else if (alive(w) && broadcast) {
        /* a child that moved under a parent of another dpi hears both about itself. */
        send_child_dpi(WndHandle(w), TRUE);
        send_child_dpi(WndHandle(w), FALSE);
    }
    for (ULONG i = 0; i < count && alive(w); i++)
        send_child_dpi(list[i], FALSE);
    if (list != small)
        W32Free(list);
    UserDereference(&w->Header);
}

/*
 * a per monitor aware window that moved mostly onto a monitor of another dpi follows it. the program is asked for
 * the size at the new dpi while the window still has the old one.
 */
void WndCheckMonitorDpi(WND *w)
{
    if (!WndIsTopLevel(w) || w->Awareness < DPI_AWARE_PER_MONITOR ||
        (w->Flags & WNDF_DESTROYING) || (w->Style & WS_MINIMIZE) || (w->ExStyle & 0x80000000u))
        return;
    UINT dpi = MonitorDpiOfRect(&w->WindowRect), old = w->Dpi ? w->Dpi : W32SystemDpi();
    /* only a move to a monitor of another dpi counts, not the dpi a test gave the window. */
    if (!dpi || dpi == w->MonitorDpi)
        return;
    w->MonitorDpi = dpi;
    if (dpi == old)
        return;
    UserReference(&w->Header);
    /* a program that deferred the changes is told when it restores them. */
    if (w->DeferredDpi) {
        set_tree_dpi(w, dpi);
        w->Flags |= WNDF_DPI_PENDING;
    } else {
        RECT suggested = dpi_candidate_rect(w, old, dpi);
        if (alive(w)) {
            set_tree_dpi(w, dpi);
            WndNotifyDpiChanged(w, old, &suggested);
        }
    }
    if (alive(w))
        WndUpdateHostConfig(w, FALSE);
    UserDereference(&w->Header);
}

/* the scales a display can have: 100 to 250 percent in steps of 25, then 300 to 500 in steps of 50. */
static BOOLEAN valid_plateau(UINT dpi)
{
    static const UINT plateaus[] = {96, 120, 144, 168, 192, 216, 240, 288, 336, 384, 432, 480};
    for (ULONG i = 0; i < RTL_NUMBER_OF(plateaus); i++)
        if (plateaus[i] == dpi)
            return TRUE;
    return FALSE;
}

/*
 * the dpi of the window tree is forced, as if the window moved to a monitor of that dpi. the program is asked for
 * the size while the window still has the old dpi, as a move does it.
 */
BOOLEAN WndForceDpi(WND *w, UINT dpi)
{
    if (!WndIsTopLevel(w) || w->Awareness < DPI_AWARE_PER_MONITOR || !valid_plateau(dpi))
        return FALSE;
    UINT old = w->Dpi ? w->Dpi : W32SystemDpi();
    UserReference(&w->Header);
    if (w->DeferredDpi) {
        set_tree_dpi(w, dpi);
        w->Flags |= WNDF_DPI_PENDING;
    } else {
        RECT suggested = dpi_candidate_rect(w, old, dpi);
        if (alive(w)) {
            set_tree_dpi(w, dpi);
            WndNotifyDpiChanged(w, old, &suggested);
        }
    }
    if (alive(w))
        WndUpdateHostConfig(w, FALSE);
    UserDereference(&w->Header);
    return TRUE;
}

/* the dpi the windows of a tree last told their programs of, kept while the changes wait. a window whose program
   deferred its own changes keeps its state, and its windows with it. */
static void set_tree_deferred(const WND *root, WND *w, UINT dpi)
{
    if (w != root && (w->Flags & WNDF_DPI_DEFERRED))
        return;
    w->DeferredDpi = (USHORT)dpi;
    for (WND *c = w->FirstChild; c; c = c->Next)
        set_tree_deferred(root, c, dpi);
}

/* SetDeferredDpiStateForWindowAndChildren of win32kfull. */
static BOOLEAN set_deferred_dpi(WND *w, BOOLEAN defer, BOOLEAN by_program)
{
    if ((w->Flags & WNDF_DPI_DEFERRED) && !by_program)
        return FALSE;
    if (defer == (w->DeferredDpi != 0)) {
        if (!(w->Flags & WNDF_DPI_DEFERRED) && by_program) {
            w->Flags |= WNDF_DPI_DEFERRED;
            return TRUE;
        }
        return FALSE;
    }
    set_tree_deferred(w, w, defer ? WndGetDpi(w) : 0);
    if (defer && by_program)
        w->Flags |= WNDF_DPI_DEFERRED;
    else
        w->Flags &= ~WNDF_DPI_DEFERRED;
    return TRUE;
}

/* the windows of the tree keep the dpi their program knows until it restores the changes. */
BOOLEAN WndDeferDpiChanges(WND *w)
{
    if (w->Awareness < DPI_AWARE_PER_MONITOR) {
        W32SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return set_deferred_dpi(w, TRUE, TRUE);
}

/* the deferral ends and the program hears of what it missed, from the dpi it knew. */
BOOLEAN WndRestoreDpiChanges(WND *w)
{
    if (w->Awareness < DPI_AWARE_PER_MONITOR) {
        W32SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    UINT known = w->DeferredDpi;
    if (!known)
        return FALSE;
    if (w->Parent && !WndIsTopLevel(w) && w->Parent->DeferredDpi) {
        w->Flags &= ~WNDF_DPI_DEFERRED;
        return TRUE;
    }
    UserReference(&w->Header);
    /* the program is asked for the size while the window still has the dpi it knows. */
    BOOLEAN changed = known != w->Dpi;
    RECT suggested = {};
    if (changed && WndIsTopLevel(w))
        suggested = dpi_candidate_rect(w, known, w->Dpi);
    BOOLEAN ok = alive(w) && set_deferred_dpi(w, FALSE, TRUE);
    w->Flags &= ~WNDF_DPI_PENDING;
    if (changed && alive(w)) {
        WndNotifyDpiChanged(w, known, WndIsTopLevel(w) ? &suggested : nullptr);
        if (alive(w))
            WndUpdateHostConfig(w, FALSE);
    }
    UserDereference(&w->Header);
    return ok;
}

/*
 * move to the new monitor, preserving the offset from the monitor corner within its work area. maximized windows fill
 * the new work area.
 */
void WndHostDisplay(WND *w, ULONG monitor)
{
    MIME_MONITOR_INFO to, from;
    if (!w || !WndIsTopLevel(w) || (w->Style & WS_MINIMIZE) || (w->Flags & WNDF_DESTROYING) ||
        !MonitorGet(monitor, &to))
        return;
    /* the monitors are in physical pixels. */
    RECT rect = w->WindowRect;
    DpiRectConvert(&rect, w->Awareness, DPI_PHYSICAL);
    LONG now = MonitorFromRectIndex(&rect, FALSE);
    if (now == (LONG)monitor)
        return;
    /* a window that is not per monitor aware keeps its size, which takes the pixels of the monitor it goes to. */
    LONG width = rect.right - rect.left, height = rect.bottom - rect.top;
    if (w->Awareness < DPI_AWARE_PER_MONITOR) {
        UINT dpi = to.Dpi ? to.Dpi : 96;
        width = DpiLength(w->WindowRect.right - w->WindowRect.left, w->Awareness, DPI_PHYSICAL, dpi);
        height = DpiLength(w->WindowRect.bottom - w->WindowRect.top, w->Awareness, DPI_PHYSICAL, dpi);
    }
    LONG dx = 0, dy = 0;
    if (MonitorGet(now < 0 ? 0 : (ULONG)now, &from)) {
        dx = W32Max(rect.left - from.Rect.left, 0);
        dy = W32Max(rect.top - from.Rect.top, 0);
    }
    LONG x = to.Rect.left + dx, y = to.Rect.top + dy;
    x = W32Max(to.Work.left, W32Min(x, to.Work.right - width));
    y = W32Max(to.Work.top, W32Min(y, to.Work.bottom - height));
    POINT at = {x, y};
    DpiPointConvert(&at, DPI_PHYSICAL, w->Awareness);
    WndSetPos(w, nullptr, at.x, at.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (alive(w) && (w->Style & WS_MAXIMIZE) && !(w->Flags & WNDF_FULLSCREEN)) {
        RECT max;
        maximized_rect(w, &max);
        WndSetPos(w, nullptr, max.left, max.top, max.right - max.left, max.bottom - max.top,
                  SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

static BOOLEAN fits(const WND *w, LONG cx, LONG cy)
{
    LONG dx = w->WindowRect.right - w->WindowRect.left - cx, dy = w->WindowRect.bottom - w->WindowRect.top - cy;
    return dx >= -2 && dx <= 2 && dy >= -2 && dy <= 2;
}

static BOOLEAN overflows(const WND *w, LONG cx, LONG cy)
{
    return (w->WindowRect.right - w->WindowRect.left) > cx + 2 || (w->WindowRect.bottom - w->WindowRect.top) > cy + 2;
}

/*
 * a window the host does not place has a made up position, and one the host made larger must not hang off the
 * screen: the pointer stops at the edge of the screen and would never reach the border there.
 */
static void keep_on_monitor(WND *w)
{
    MIME_MONITOR_INFO m;
    if ((w->Flags & WNDF_HOST_PLACED) || (w->Style & (WS_MAXIMIZE | WS_MINIMIZE)))
        return;
    RECT rect = w->WindowRect;
    DpiRectConvert(&rect, w->Awareness, DPI_PHYSICAL);
    LONG index = MonitorFromRectIndex(&rect, FALSE);
    if (!MonitorGet(index < 0 ? 0 : (ULONG)index, &m))
        return;
    POINT at = {W32Max(m.Rect.left, W32Min(rect.left, m.Rect.right - (rect.right - rect.left))),
                W32Max(m.Rect.top, W32Min(rect.top, m.Rect.bottom - (rect.bottom - rect.top)))};
    if (at.x == rect.left && at.y == rect.top)
        return;
    DpiPointConvert(&at, DPI_PHYSICAL, w->Awareness);
    WndSetPos(w, nullptr, at.x, at.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

/* the compositor reports its window size in physical pixels. add the window bounds outside the host-covered area. */
void WndHostSize(WND *w, LONG width, LONG height)
{
    if (!w || !WndIsTopLevel(w) || (w->Style & WS_MINIMIZE) || (w->Flags & (WNDF_DESTROYING | WNDF_FULLSCREEN)) ||
        width < 1 || height < 1)
        return;
    RECT part, window = w->WindowRect;
    HostPart(w, &part);
    DpiRectConvert(&window, w->Awareness, DPI_PHYSICAL);
    LONG cx = width + (window.right - window.left) - (part.right - part.left);
    LONG cy = height + (window.bottom - window.top) - (part.bottom - part.top);
    if (cx == window.right - window.left && cy == window.bottom - window.top)
        return;
    window.right = window.left + cx;
    window.bottom = window.top + cy;
    DpiRectConvert(&window, DPI_PHYSICAL, w->Awareness);
    cx = window.right - window.left;
    cy = window.bottom - window.top;
    UserReference(&w->Header);
    WndSetPos(w, nullptr, 0, 0, cx, cy, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (alive(w))
        keep_on_monitor(w);
    /*
     * a maximized window that keeps the size of the work area, as FL Studio's does, overflows a smaller place the
     * compositor gave it, a tile. it is restored there, as a maximized window dragged off the top of the screen is.
     * one clamped smaller by its own ptMaxTrackSize fits inside the maximized area and stays maximized.
     */
    if (alive(w) && (w->Style & WS_MAXIMIZE) && overflows(w, cx, cy)) {
        MsgSend(w, WM_SYSCOMMAND, SC_RESTORE, 0);
        if (alive(w) && !(w->Style & (WS_MAXIMIZE | WS_MINIMIZE)) && !fits(w, cx, cy)) {
            WndSetPos(w, nullptr, 0, 0, cx, cy, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            if (alive(w))
                keep_on_monitor(w);
        }
    }
    UserDereference(&w->Header);
}

static BOOLEAN takes_activation(WND *c, WND *w)
{
    return c != w && (c->Style & WS_VISIBLE) && !(c->Style & (WS_MINIMIZE | WS_DISABLED)) && c->Thread == w->Thread &&
           !(c->ExStyle & WS_EX_NOACTIVATE);
}

/*
 * SW_MINIMIZE, measured on windows 11: the active window going to an icon gives the activation to its owner or to the
 * next window, and an inactive one of the thread of the active window still moves it to the window after that one.
 */
static void deactivate_minimized(WND *w)
{
    WND *active = InputForeground;
    if (active != w) {
        for (WND *c = active && WndIsTopLevel(w) && active->Thread == w->Thread ? active->Next : nullptr; c; c = c->Next)
            if (takes_activation(c, w)) {
                WndActivate(c, FALSE);
                break;
            }
        return;
    }
    WND *next = w->Owner;
    if (next && (!WndIsVisible(next) || (next->Style & (WS_MINIMIZE | WS_DISABLED))))
        next = nullptr;
    for (WND *c = g_desktop->FirstChild; !next && c; c = c->Next)
        if (takes_activation(c, w))
            next = c;
    if (next) {
        WndActivate(next, FALSE);
        return;
    }
    InputSetForeground(nullptr);
    if (w->Thread)
        w->Thread->Active = nullptr;
    MsgSendEvent(w, WM_NCACTIVATE, FALSE, 0);
    if (alive(w))
        MsgSendEvent(w, WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, TRUE), 0);
}

BOOLEAN WndCanMinimize(WND *w)
{
    return !(W32Display.NoMinimize && WndIsTopLevel(w));
}

/*
 * xxxShowOwnedWindows: the top level windows a window owns are told that it closes or opens, and the default
 * processing of WM_SHOWWINDOW hides the visible ones and shows the ones it hid.
 */
void WndShowOwned(WND *owner, UINT cmd)
{
    if ((owner->Style & (WS_CHILD | WS_POPUP)) == WS_CHILD)
        return;
    ULONG count = 0;
    for (WND *c = g_desktop->FirstChild; c; c = c->Next)
        count++;
    HWND local[32];
    HWND *list = count == 0 ? nullptr : (count <= 32 ? local : W32Alloc(count * sizeof(HWND)));
    if (!list)
        return;
    count = 0;
    for (WND *c = g_desktop->FirstChild; c; c = c->Next)
        list[count++] = WndHandle(c);
    BOOLEAN show = cmd >= SW_PARENTOPENING;
    UserReference(&owner->Header);
    for (ULONG i = 0; i < count && alive(owner); i++) {
        WND *c = (WND *)UserLookup(list[i], USER_TYPE_WINDOW);
        if (!c || c == owner || (c->Flags & WNDF_DESTROYING))
            continue;
        /* the owner at the top of the chain, which stops at an overlapped window. */
        WND *top = c->Owner;
        while (top && top != owner && top->Owner) {
            ULONG kind = top->Style & (WS_CHILD | WS_POPUP);
            if (!kind || kind == (WS_CHILD | WS_POPUP))
                break;
            top = top->Owner;
        }
        if (top != owner)
            continue;
        if (show ? (c->Flags & WNDF_HIDDENPOPUP) != 0 : (c->Style & WS_VISIBLE) != 0)
            MsgSend(c, WM_SHOWWINDOW, show, cmd);
    }
    UserDereference(&owner->Header);
    if (list != local)
        W32Free(list);
}

static void activate_next_hidden(WND *w)
{
    WND *next = w->Owner && WndIsVisible(w->Owner) ? w->Owner : nullptr;
    for (WND *c = g_desktop->FirstChild; !next && c; c = c->Next)
        if (c != w && (c->Style & WS_VISIBLE) && c->Thread == w->Thread && !(c->ExStyle & WS_EX_NOACTIVATE))
            next = c;
    if (next)
        WndActivate(next, FALSE);
    else
        InputSetForeground(nullptr);
}

void WndShow(WND *w, int cmd)
{
    if (!w || w == g_desktop || (UINT)cmd > SW_FORCEMINIMIZE)
        return;
    if (cmd == SW_SHOWDEFAULT)
        cmd = SW_SHOWNORMAL;
    if (!WndCanMinimize(w) && !(w->Style & WS_MINIMIZE) &&
        (cmd == SW_MINIMIZE || cmd == SW_SHOWMINIMIZED || cmd == SW_SHOWMINNOACTIVE || cmd == SW_FORCEMINIMIZE)) {
        /* a window that is there stays as it is, one that opens as an icon opens as a window. */
        if (w->Style & WS_VISIBLE)
            return;
        cmd = cmd == SW_SHOWMINIMIZED ? SW_SHOWNORMAL : SW_SHOWNOACTIVATE;
    }
    UserReference(&w->Header);
    if ((w->Flags & WNDF_FULLSCREEN) && cmd != SW_SHOW && cmd != SW_SHOWNA) {
        WndFullscreen(w, FALSE, nullptr);
        if (!alive(w))
            goto done;
    }
    BOOLEAN was_visible = (w->Style & WS_VISIBLE) != 0;
    BOOLEAN show = cmd != SW_HIDE;
    /* measured on windows 11: a plain child becomes active when it is maximized or shown as an icon; MDI children activate on show. */
    BOOLEAN noactivate = cmd == SW_HIDE || cmd == SW_SHOWNOACTIVATE || cmd == SW_SHOWNA ||
                         cmd == SW_SHOWMINNOACTIVE || cmd == SW_MINIMIZE || cmd == SW_FORCEMINIMIZE ||
                         ((w->Style & WS_CHILD) && !(w->ExStyle & WS_EX_MDICHILD) &&
                          cmd != SW_MAXIMIZE && cmd != SW_SHOWMINIMIZED);
    DWORD old_state = w->Style & (WS_MINIMIZE | WS_MAXIMIZE);
    DWORD new_state = old_state;
    switch (cmd) {
    case SW_MINIMIZE:
    case SW_SHOWMINIMIZED:
    case SW_SHOWMINNOACTIVE:
    case SW_FORCEMINIMIZE:
        new_state = WS_MINIMIZE;
        break;
    case SW_MAXIMIZE:
        new_state = WS_MAXIMIZE;
        break;
    case SW_SHOWNORMAL:
        new_state = 0;
        break;
    case SW_RESTORE:
    case SW_SHOWNOACTIVATE:
        new_state = (old_state & WS_MINIMIZE) && (w->Flags & WNDF_RESTORETOMAX) ? WS_MAXIMIZE : 0;
        break;
    }
    BOOLEAN state_changed = old_state != new_state;
    /*
     * xxxShowWindowEx: a window that is already shown is left as it is and does not become active, by SW_SHOW
     * whatever its state, and by the commands that restore when it is neither an icon nor maximized.
     */
    if (was_visible && (cmd == SW_SHOW || (!old_state && (cmd == SW_SHOWNORMAL || cmd == SW_RESTORE ||
                                                          cmd == SW_SHOWNOACTIVATE))))
        goto done;
    if (state_changed && (HookCbt(w, HCBT_MINMAX, (WPARAM)WndHandle(w), cmd, 0) || !alive(w)))
        goto done;
    if (state_changed && (old_state & WS_MINIMIZE)) {
        LRESULT restore = MsgSend(w, WM_QUERYOPEN, 0, 0);
        if (!restore || !alive(w)) {
            if (alive(w))
                WndUpdateHostConfig(w, FALSE);
            goto done;
        }
    }
    RECT rect = w->WindowRect;
    screen_to_parent(w, &rect);
    UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER;
    if (noactivate)
        flags |= SWP_NOACTIVATE;
    if (state_changed) {
        if (!old_state)
            w->NormalRect = rect;
        if (new_state == WS_MINIMIZE) {
            WndShowOwned(w, SW_PARENTCLOSING);
            if (!alive(w))
                goto done;
            /* a window that goes to an icon gives its focus to its parent, or to none. */
            W32THREAD *self = W32GetThread();
            for (WND *f = self ? WndLookup(self->Focus) : nullptr; f; f = f->Parent)
                if (f == w) {
                    WndSetFocus(WndIsTopLevel(w) ? nullptr : w->Parent);
                    break;
                }
            if (!alive(w))
                goto done;
            WndEnsureSurface(w);
            if (old_state & WS_MAXIMIZE)
                w->Flags |= WNDF_RESTORETOMAX;
            else
                w->Flags &= ~WNDF_RESTORETOMAX;
            LONG x = WndIsTopLevel(w) ? -32000 : 0;
            LONG y = WndIsTopLevel(w) ? -32000 : 0;
            rect = (RECT){x, y, x + MetricsGetFor(SM_CXMINIMIZED, WndFrameDpi(w), w->Awareness),
                         y + MetricsGetFor(SM_CYMINIMIZED, WndFrameDpi(w), w->Awareness)};
            flags &= ~(SWP_NOMOVE | SWP_NOSIZE);
        } else if (new_state == WS_MAXIMIZE) {
            maximized_rect(w, &rect);
            if (!alive(w))
                goto done;
            w->Flags |= WNDF_RESTORETOMAX;
            flags &= ~(SWP_NOMOVE | SWP_NOSIZE);
        } else {
            rect = w->NormalRect;
            w->Flags &= ~WNDF_RESTORETOMAX;
            flags &= ~(SWP_NOMOVE | SWP_NOSIZE);
        }
        w->Style = (w->Style & ~(WS_MINIMIZE | WS_MAXIMIZE)) | new_state;
        MenuRefreshWindowState(w);
        flags |= SWP_FRAMECHANGED | SWP_STATECHANGED;
    }
    if (show != was_visible) {
        MsgSend(w, WM_SHOWWINDOW, show, 0);
        if (!alive(w))
            goto done;
        flags |= show ? SWP_SHOWWINDOW : SWP_HIDEWINDOW;
    }
    BOOLEAN restored = state_changed && (old_state & WS_MINIMIZE);
    BOOLEAN to_icon = state_changed && new_state == WS_MINIMIZE;
    if (to_icon)
        flags |= SWP_SHOWWINDOW | SWP_NOCOPYBITS;
    if (cmd == SW_SHOWNA && was_visible)
        flags |= SWP_SHOWWINDOW;
    if (state_changed || show != was_visible || cmd == SW_SHOWNA) {
        /*
         * a top level window comes to the top when it is activated, shown by SW_SHOWNA, or restored from an icon, and
         * goes to the bottom when it becomes an icon without being activated. a child changes its place when activated.
         */
        HWND after = HWND_TOP;
        if (show && WndIsTopLevel(w) && (!noactivate || cmd == SW_SHOWNA || restored))
            flags &= ~SWP_NOZORDER;
        else if (to_icon && WndIsTopLevel(w) && (cmd == SW_MINIMIZE || cmd == SW_FORCEMINIMIZE)) {
            flags &= ~SWP_NOZORDER;
            after = HWND_BOTTOM;
        } else if (show && !WndIsTopLevel(w) && !noactivate)
            flags &= ~SWP_NOZORDER;
        WndSetPos(w, (WND *)after, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top, flags);
        if (!alive(w))
            goto done;
        if (restored) {
            WndShowOwned(w, SW_PARENTOPENING);
            if (!alive(w))
                goto done;
        }
    }
    /* SW_SHOWMINNOACTIVE leaves the activation where it is, even on the window it makes an icon. */
    if (show && new_state == WS_MINIMIZE && noactivate && (cmd == SW_MINIMIZE || cmd == SW_FORCEMINIMIZE))
        deactivate_minimized(w);
    else if (show && !noactivate && WndIsTopLevel(w))
        WndActivate(w, FALSE);
    else if (!show && was_visible && WndIsTopLevel(w) && InputForeground == w)
        activate_next_hidden(w);
    /*
     * xxxShowWindowEx activates the next window first, which takes the focus from the hidden one, and only then moves
     * a focus that is left away. SetWindowPos alone leaves it to a hidden top level window, as windows does.
     */
    if (!show && was_visible && WndIsTopLevel(w)) {
        W32THREAD *t = alive(w) ? w->Thread : nullptr;
        WND *focus = t ? WndLookup(t->Focus) : nullptr;
        if (focus && (focus == w || WndIsChildOf(focus, w)))
            WndSetFocus(nullptr);
    }
    /* xxxMinMaximizeEx: a window restored from an icon takes the focus, and a top level one is told it is active. */
    if (restored && !noactivate && alive(w)) {
        WndSetFocus(w);
        if (alive(w) && !(w->Style & WS_CHILD))
            MsgSend(w, WM_ACTIVATE, WA_ACTIVE, 0);
    }
done:
    UserDereference(&w->Header);
}

void WndFullscreen(WND *w, BOOLEAN enter, const RECT *rect)
{
    if (!WndIsTopLevel(w) || enter == ((w->Flags & WNDF_FULLSCREEN) != 0))
        return;
    UserReference(&w->Header);
    RECT target;
    if (enter) {
        if (w->Style & WS_MINIMIZE)
            WndShow(w, SW_RESTORE);
        if (!alive(w) || (w->Style & WS_MINIMIZE))
            goto done;
        w->FullscreenRect = w->WindowRect;
        w->FullscreenNormalRect = (w->Style & WS_MAXIMIZE) ? w->NormalRect : w->WindowRect;
        w->FullscreenStyle = w->Style;
        w->FullscreenExStyle = w->ExStyle;
        w->FullscreenRestoreFlags = w->Flags & WNDF_RESTORETOMAX;
        w->Flags |= WNDF_FULLSCREEN;
        /*
         * preserve application-managed fullscreen styles and bounds. Godot leaves fullscreen if its window no longer
         * matches the screen.
         */
        if ((w->Style & WS_CAPTION) != WS_CAPTION && !(w->Style & WS_THICKFRAME)) {
            w->Flags |= WNDF_APP_FULLSCREEN;
            if (WndCoversMonitor(w)) {
                MenuRefreshWindowState(w);
                goto done;
            }
        } else {
            w->Style &= ~(WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZE);
            w->ExStyle &= ~(WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_DLGMODALFRAME | WS_EX_STATICEDGE);
        }
        target = *rect;
    } else {
        w->Flags = (w->Flags & ~(WNDF_FULLSCREEN | WNDF_APP_FULLSCREEN | WNDF_RESTORETOMAX)) | w->FullscreenRestoreFlags;
        w->Style = (w->FullscreenStyle & ~WS_VISIBLE) | (w->Style & WS_VISIBLE);
        w->ExStyle = w->FullscreenExStyle;
        w->NormalRect = w->FullscreenNormalRect;
        target = w->FullscreenRect;
    }
    MenuRefreshWindowState(w);
    WndBumpVisSerial();
    WndSetPos(w, nullptr, target.left, target.top, target.right - target.left, target.bottom - target.top,
              SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
done:
    UserDereference(&w->Header);
}

void WndCenterOnOwner(WND *w)
{
    RECT screen = DpiWorkArea(w->Awareness);
    RECT ref = screen;
    if (w->Owner && (w->Owner->Style & WS_VISIBLE) && !(w->Owner->Style & WS_MINIMIZE)) {
        ref = w->Owner->WindowRect;
        DpiRectConvert(&ref, w->Owner->Awareness, w->Awareness);
        screen = work_of(w, &ref);
    }
    LONG width = w->WindowRect.right - w->WindowRect.left;
    LONG height = w->WindowRect.bottom - w->WindowRect.top;
    LONG x = ref.left + (ref.right - ref.left - width) / 2;
    LONG y = ref.top + (ref.bottom - ref.top - height) / 2;
    x = W32Max(screen.left, W32Min(x, screen.right - width));
    y = W32Max(screen.top, W32Min(y, screen.bottom - height));
    WndSetPos(w, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

/* activation and focus. */

/* the host already focused and raised this window; do not ask it to raise again. */
BOOLEAN WndActivatedByHost;
/*
 * the window the host last said it focused, and one the program activated since that the host has not focused yet: a
 * focus the host gives a window before it handled the request for the next one must not take the activation back.
 */
WND *WndHostFocus, *WndHostPending;
/* the window the program activated last, and when, which a focus the host moves elsewhere at once does not undo. */
WND *WndGuestActivated;
ULONG WndGuestActivatedTick;

/*
 * WM_ACTIVATEAPP goes to every top level window of the thread that loses the activation and of the one that gets it,
 * and only when the active thread changes, as windows does.
 */
void WndSendActivateApp(W32THREAD *t, BOOLEAN active, HANDLE other)
{
    if (!t || !g_desktop || t->AppActive == active)
        return;
    t->AppActive = active;
    HWND list[256];
    UINT count = 0;
    for (WND *c = g_desktop->FirstChild; c && count < sizeof(list) / sizeof(list[0]); c = c->Next) {
        if (c->Thread == t && !(c->Flags & WNDF_DESTROYING))
            list[count++] = WndHandle(c);
    }
    for (UINT i = 0; i < count; i++) {
        WND *c = WndLookup(list[i]);
        if (c && alive(c))
            MsgSendEvent(c, WM_ACTIVATEAPP, active, (LPARAM)other);
    }
}

void WndActivate(WND *w, BOOLEAN click)
{
    if (w)
        w = WndTopLevel(w);
    if (!w || w == g_desktop || is_message_window(w) || (w->Flags & WNDF_DESTROYING))
        return;
    WND *old = InputForeground;
    if (old == w) {
        if (w->Thread)
            w->Thread->Active = WndHandle(w);
        return;
    }
    UserReference(&w->Header);
    CBTACTIVATESTRUCT activate = {click, WndHandle(old)};
    if (HookCbt(w, HCBT_ACTIVATE, (WPARAM)WndHandle(w), (LPARAM)&activate, sizeof(activate)) || !alive(w))
        goto done;
    old = InputForeground;
    if (old && alive(old)) {
        UserReference(&old->Header);
        MsgSendEvent(old, WM_NCACTIVATE, FALSE, (LPARAM)WndHandle(w));
        MsgSendEvent(old, WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, (old->Style & WS_MINIMIZE) != 0), (LPARAM)WndHandle(w));
        if (old->Thread && old->Thread != w->Thread)
            WndSendActivateApp(old->Thread, FALSE, w->Thread ? w->Thread->Tid : nullptr);
        if (old->Thread && old->Thread != w->Thread)
            old->Thread->Active = nullptr;
        UserDereference(&old->Header);
    }
    if (!alive(w))
        goto done;
    InputSetForeground(w);
    if (w->Thread)
        w->Thread->Active = WndHandle(w);
    ImeFocusChanged();
    if (WndIsTopLevel(w)) {
        zorder_top_level(w, HWND_TOP);
    }
    WndUpdateHostConfig(w, !WndActivatedByHost);
    WndHostPending = WndActivatedByHost || WndHostFocus == w ? nullptr : w;
    w->ShownInactive = FALSE;
    if (!WndActivatedByHost) {
        WndGuestActivated = w;
        WndGuestActivatedTick = W32TickCount();
    }
    if (!old || old->Thread != w->Thread)
        WndSendActivateApp(w->Thread, TRUE, old && old->Thread ? old->Thread->Tid : nullptr);
    MsgSendEvent(w, WM_NCACTIVATE, TRUE, (LPARAM)WndHandle(old));
    MsgSendEvent(w, WM_ACTIVATE, MAKEWPARAM(click ? WA_CLICKACTIVE : WA_ACTIVE, (w->Style & WS_MINIMIZE) != 0),
                 (LPARAM)WndHandle(old));
    /* an icon that becomes active takes no focus, and a focus left in another window goes. */
    if (alive(w) && (w->Style & WS_MINIMIZE) && w->Thread && w->Thread == W32GetThread()) {
        WND *focus = WndLookup(w->Thread->Focus);
        if (focus && WndTopLevel(focus) != w)
            WndSetFocus(nullptr);
    }
done:
    UserDereference(&w->Header);
}

void WndSetFocus(WND *w)
{
    W32THREAD *t = w ? w->Thread : W32GetThread();
    if (!t)
        return;
    HWND old_h = t->Focus;
    if (old_h == WndHandle(w))
        return;
    if (w)
        UserReference(&w->Header);
    BOOLEAN refused = HookCbt(w, HCBT_SETFOCUS, (WPARAM)WndHandle(w), (LPARAM)old_h, 0) || (w && !alive(w));
    if (w)
        UserDereference(&w->Header);
    if (refused)
        return;
    old_h = t->Focus;
    if (w) {
        UserReference(&w->Header);
        WND *top = WndTopLevel(w);
        if (top != InputForeground && top->Thread == t && WndIsVisible(top) &&
            (!InputForeground || InputForeground->Thread == t ||
             (InputForeground->Thread && InputForeground->Thread->Process == t->Process)))
            WndActivate(top, FALSE);
        if (!alive(w)) {
            UserDereference(&w->Header);
            return;
        }
    }
    WND *old = WndLookup(old_h);
    t->Focus = WndHandle(w);
    if (w) {
        if (!InputForeground || WndTopLevel(w) == InputForeground)
            InputFocusOwner = t;
    } else if (InputFocusOwner == t)
        InputFocusOwner = nullptr;
    InputKeysChanged();
    ImeFocusChanged();
    if (old)
        MsgSend(old, WM_KILLFOCUS, (WPARAM)WndHandle(w), 0);
    if (w && alive(w) && t->Focus == WndHandle(w))
        MsgSend(w, WM_SETFOCUS, (WPARAM)old_h, 0);
    if (w)
        UserDereference(&w->Header);
}

/* hit testing. */

WND *WndChildFromPoint(WND *parent, POINT pt, BOOLEAN skip_disabled)
{
    for (WND *c = parent->FirstChild; c; c = c->Next) {
        /* the desktop is in physical pixels and a top level window in its own. */
        POINT at = pt;
        if (parent == g_desktop)
            DpiPixelConvert(&at, DPI_PHYSICAL, c->Awareness);
        if (!(c->Style & WS_VISIBLE) || !RectContains(&c->WindowRect, at.x, at.y) || !LayerHitTest(c, at))
            continue;
        if (skip_disabled && (c->Style & WS_DISABLED))
            continue;
        return c;
    }
    return nullptr;
}

/*
 * find the deepest window under pt. a disabled top level window is returned even over its children; disabled children
 * are skipped so input passes to the window below or their parent.
 */
WND *WndFromPoint(WND *top, POINT pt)
{
    WND *w = top;
    if (!w)
        return nullptr;
    for (;;) {
        if (!RectContains(&w->ClientRect, pt.x, pt.y) || (w->Style & WS_MINIMIZE) || (w == top && (w->Style & WS_DISABLED) && WndIsTopLevel(w)))
            return w;
        WND *c = WndChildFromPoint(w, pt, TRUE);
        if (!c)
            return w;
        /* static controls and group boxes are transparent to the mouse via WM_NCHITTEST HTTRANSPARENT, handled by the caller. */
        w = c;
    }
}

/* a window of the calling thread that answers HTTRANSPARENT lets the point through to what is under it. */
static BOOLEAN transparent_to(WND *w, POINT at)
{
    if (w->Thread != W32GetThread())
        return FALSE;
    UserReference(&w->Header);
    LONG hit = (LONG)MsgSend(w, WM_NCHITTEST, 0, MAKELPARAM(at.x, at.y));
    BOOLEAN gone = w->Header.Destroyed;
    UserDereference(&w->Header);
    return gone || hit == HTTRANSPARENT;
}

/*
 * xxxDCEWindowHitTestIndirect: the deepest visible window under pt in the caller's units; windows of the calling thread
 * are asked with WM_NCHITTEST and HTTRANSPARENT passes the point to the sibling under it, or to its parent.
 */
HWND WndWindowFromPoint(POINT pt)
{
    HWND found = nullptr;
    DpiPixelConvert(&pt, DpiCurrentAwareness(), DPI_PHYSICAL);
    WND *desktop = WndDesktop();
    for (WND *c = desktop ? desktop->FirstChild : nullptr; c && !found; c = c->Next) {
        POINT at = pt;
        DpiPixelConvert(&at, DPI_PHYSICAL, c->Awareness);
        if (!(c->Style & WS_VISIBLE) || (c->Style & WS_MINIMIZE) || (c->ExStyle & WS_EX_TRANSPARENT) ||
            (c->ExStyle & 0x80000000u) || !RectContains(&c->WindowRect, at.x, at.y) || !LayerHitTest(c, at))
            continue;
        WND *w = WndFromPoint(c, at);
        while (w && transparent_to(w, at)) {
            if (w == c || w->Header.Destroyed) {
                w = nullptr;
                break;
            }
            WND *below = nullptr;
            for (WND *s = w->Next; s && !below; s = s->Next)
                if ((s->Style & WS_VISIBLE) && RectContains(&s->WindowRect, at.x, at.y))
                    below = s;
            w = below ? WndFromPoint(below, at) : w->Parent;
        }
        if (w)
            found = WndHandle(w);
    }
    return found;
}

HWND NTAPI NtUserRealChildWindowFromPoint(HWND hwnd, POINT pt)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    HWND found = nullptr;
    if (w) {
        size_from_caller(w, &pt);
        if (w != g_desktop) {
            pt.x += w->ClientRect.left;
            pt.y += w->ClientRect.top;
        }
        if (RectContains(&w->ClientRect, pt.x, pt.y) && LayerHitTest(w, pt)) {
            found = WndHandle(w);
            for (WND *c = w->FirstChild; c; c = c->Next) {
                POINT at = pt;
                if (w == g_desktop)
                    DpiPixelConvert(&at, DPI_PHYSICAL, c->Awareness);
                if (!(c->Style & WS_VISIBLE) || !RectContains(&c->WindowRect, at.x, at.y) || !LayerHitTest(c, at))
                    continue;
                found = WndHandle(c);
                if (!c->Class || (c->Class->Fnid != MIME_FNID_BUTTON &&
                                 (!c->Class->Name || _wcsicmp(c->Class->Name, L"Button"))) ||
                    (c->Style & BS_TYPEMASK) != BS_GROUPBOX)
                    break;
            }
        }
    }
    UserLeave();
    if (!w)
        W32SetLastError(ERROR_INVALID_WINDOW_HANDLE);
    return found;
}

/* destruction. */

static void free_window(WND *w)
{
    ScreenHeldGone(w);
    if (w->OwnDC) {
        DC *dc = w->OwnDC;
        w->OwnDC = nullptr;
        PaintReleaseDC(dc);
    }
    GdiWindowDestroyed(w);
    TimerRemoveWindow(w);
    HotkeyRemoveWindow(w);
    W32THREAD *t = w->Thread;
    if (t) {
        HWND h = WndHandle(w);
        if (t->Focus == h)
            t->Focus = nullptr;
        if (t->Active == h)
            t->Active = nullptr;
        if (t->Capture == h)
            InputSetCapture(t, nullptr, 0);
        if (t->MouseWindow == h)
            t->MouseWindow = nullptr;
        if (t->UpdatingTop == w)
            t->UpdatingTop = nullptr;
    }
    if (InputForeground == w)
        InputSetForeground(nullptr);
    if (WndHostFocus == w)
        WndHostFocus = nullptr;
    if (WndHostPending == w)
        WndHostPending = nullptr;
    if (WndGuestActivated == w)
        WndGuestActivated = nullptr;
    MenuWindowDestroyed(w);
    ClipboardWindowDestroyed(w);
    DndWindowDestroyed(w);
    TrayWindowDestroyed(w);
    ImeWindowDestroyed(w);
    PropFreeWindow(w);
    W32Free(w->ShutdownReason);
    if (w->Flags & WNDF_HOST_WINDOW) {
        HostWindowDestroy(w);
        w->Flags &= ~WNDF_HOST_WINDOW;
    }
    LayerWindowDestroyed(w);
    if (w->Surface) {
        PaintRetireSurface(w->Surface);
        w->Surface = nullptr;
        WndBumpVisSerial();
    }
    unlink_window(w);
    for (WND *c = g_desktop ? g_desktop->FirstChild : nullptr; c; c = c->Next)
        if (c->Owner == w)
            c->Owner = nullptr;
    for (WND *c = g_desktop ? g_desktop->FirstChild : nullptr; c; c = c->Next)
        if (c->HostOwner == w)
            c->HostOwner = nullptr;
    /* A child already in its own destruction callback was skipped by first_live_child. */
    while (w->FirstChild) {
        WND *c = w->FirstChild;
        unlink_window(c);
        c->Parent = nullptr;
    }
    /* Pending creations may still be invisible to the desktop and child walks. */
    for (LIST_ENTRY *link = g_creating.Flink; link != &g_creating; link = link->Flink) {
        WND *c = &CONTAINING_RECORD(link, WINDOW_ENTRY, Links)->Window;
        if (c->Owner == w)
            c->Owner = nullptr;
        if (c->HostOwner == w)
            c->HostOwner = nullptr;
        if (alive(c) && c->Parent == w)
            c->Parent = nullptr;
    }
    WINDOW_ENTRY *entry = CONTAINING_RECORD(w, WINDOW_ENTRY, Window);
    if (!entry->CreateParent)
        RemoveEntryList(&entry->Links);
    if (w->Class)
        w->Class->Windows--;
    W32Free(w->Text);
    w->Text = nullptr;
    W32Free(w->CreateName);
    w->CreateName = nullptr;
    W32Free(w->Extra);
    w->Extra = nullptr;
    RgnFree(&w->Update);
    RgnFree(&w->FrameUpdate);
    w->Header.Destroyed = TRUE;
    UserFreeHandle(&w->Header);
    UserDereference(&w->Header);
}

static WND *first_live_child(WND *w)
{
    for (WND *c = w->FirstChild; c; c = c->Next)
        if (!(c->Flags & WNDF_DESTROYING))
            return c;
    return nullptr;
}

static void destroy_tree(WND *w)
{
    w->Flags |= WNDF_DESTROYING;
    UserReference(&w->Header);
    if (g_update_locked == w)
        unlock_update();
    ClipboardDisown(w);
    MsgSend(w, WM_DESTROY, 0, 0);
    WND *c;
    while (alive(w) && (c = first_live_child(w)))
        destroy_tree(c);
    if (alive(w))
        MsgSend(w, WM_NCDESTROY, 0, 0);
    if (alive(w))
        free_window(w);
    UserDereference(&w->Header);
}

void WndDestroy(WND *w)
{
    if (!w || w == g_desktop || (w->Flags & WNDF_DESTROYING))
        return;
    UserReference(&w->Header);
    notify_parent(w, WM_DESTROY);
    if (!alive(w) || (w->Flags & WNDF_DESTROYING))
        goto done;
    /* owned windows go first. */
    if (WndIsTopLevel(w)) {
        for (;;) {
            WND *owned = nullptr;
            for (WND *c = g_desktop->FirstChild; c; c = c->Next)
                if (c->Owner == w && !(c->Flags & WNDF_DESTROYING))
                    owned = c;
            if (!owned)
                break;
            WndDestroy(owned);
            if (!alive(w) || (w->Flags & WNDF_DESTROYING))
                goto done;
        }
    }
    w->InDestroy = TRUE;
    if (w->Style & WS_VISIBLE) {
        BOOLEAN was_fg = WndIsTopLevel(w) && InputForeground == w;
        WndSetPos(w, nullptr, 0, 0, 0, 0,
                  SWP_HIDEWINDOW | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | (WndIsTopLevel(w) ? 0 : SWP_NOACTIVATE));
        /* the shell hooks hear of it while the window is still there, as on windows. */
        if (W32GetThread())
            ShellRunPending(W32GetThread());
        if (was_fg && alive(w) && InputForeground == w)
            activate_next_hidden(w);
    }
    if (alive(w) && !(w->Flags & WNDF_DESTROYING))
        destroy_tree(w);
done:
    UserDereference(&w->Header);
}

/* count top level and child windows as process USER objects. */
static ULONG count_tree(WND *w, W32PROCESS *p)
{
    ULONG n = 0;
    for (WND *c = w->FirstChild; c; c = c->Next)
        n += (c->Thread && c->Thread->Process == p) + count_tree(c, p);
    return n;
}

ULONG WndCountProcessObjects(W32PROCESS *p)
{
    return g_desktop ? count_tree(g_desktop, p) : 0;
}

BOOL WndThreadHasWindows(W32THREAD *t)
{
    if (!g_desktop)
        return FALSE;
    for (WND *c = g_desktop->FirstChild; c; c = c->Next)
        if (c->Thread == t && !(c->Flags & WNDF_DESTROYING))
            return TRUE;
    return FALSE;
}

static void finish_creation(WINDOW_ENTRY *entry)
{
    WND *parent = entry->CreateParent;
    RemoveEntryList(&entry->Links);
    entry->CreateParent = nullptr;
    if (alive(&entry->Window))
        InsertTailList(&g_windows, &entry->Links);
    if (parent != g_desktop)
        UserDereference(&parent->Header);
    UserDereference(&entry->Window.Header);
}

static WINDOW_ENTRY *find_thread_window(LIST_ENTRY *head, W32THREAD *t)
{
    for (LIST_ENTRY *link = head->Flink; link != head; link = link->Flink) {
        WINDOW_ENTRY *entry = CONTAINING_RECORD(link, WINDOW_ENTRY, Links);
        if (entry->Window.Thread == t)
            return entry;
    }
    return nullptr;
}

/* Without callbacks, the parent links provide an unbounded postorder walk.
 * free_window unlinks each leaf, exposing its next sibling. */
static void free_exit_tree(WND *root)
{
    WND *w = root;
    while (alive(w)) {
        w->Flags |= WNDF_DESTROYING;
        if (w->FirstChild) {
            w = w->FirstChild;
            continue;
        }
        WND *parent = w == root ? nullptr : w->Parent;
        free_window(w);
        w = parent;
    }
}

void WndDestroyThreadWindows(W32THREAD *t)
{
    WINDOW_ENTRY *entry;
    while ((entry = find_thread_window(&g_creating, t))) {
        free_exit_tree(&entry->Window);
        finish_creation(entry);
    }
    /* Sweep all remaining published handles, including partially destroyed windows. */
    while ((entry = find_thread_window(&g_windows, t)))
        free_exit_tree(&entry->Window);
}

static BOOLEAN creation_valid(WND *w, WND *parent)
{
    return alive(w) && !w->InDestroy && !(w->Flags & WNDF_DESTROYING) && w->Parent == parent &&
           alive(parent) && !parent->InDestroy && !(parent->Flags & WNDF_DESTROYING);
}

/* creation. */

static NTSTATUS capture_class_name(PUNICODE_STRING user, PWSTR *name, ATOM *atom)
{
    UNICODE_STRING s;
    *name = nullptr;
    *atom = 0;
    if (!user)
        return STATUS_INVALID_PARAMETER;
    if (!NT_SUCCESS(MimeCopyFromUser(&s, user, sizeof(s))))
        return STATUS_ACCESS_VIOLATION;
    if (!s.Length && (ULONG_PTR)s.Buffer < 0x10000) {
        *atom = (ATOM)(ULONG_PTR)s.Buffer;
        return STATUS_SUCCESS;
    }
    return W32CaptureString(user, name, nullptr);
}

/* the CREATESTRUCTW given to WM_NCCREATE and WM_CREATE, with its strings appended. */
static PVOID build_createstruct(WND *w, LPVOID param, HWND parent, int x, int y, int cx, int cy, PCWSTR name,
                                PCWSTR class_name, ULONG *size)
{
    SIZE_T name_bytes = name ? (wcslen(name) + 1) * sizeof(WCHAR) : 0;
    SIZE_T class_bytes = (wcslen(class_name) + 1) * sizeof(WCHAR);
    SIZE_T total = sizeof(CREATESTRUCTW) + name_bytes + class_bytes;
    PUCHAR buf = W32Alloc(total);
    if (!buf)
        return nullptr;
    CREATESTRUCTW *cs = (CREATESTRUCTW *)buf;
    cs->lpCreateParams = param;
    cs->hInstance = w->Instance;
    cs->hMenu = (HMENU)w->Id;
    cs->hwndParent = parent;
    cs->x = x;
    cs->y = y;
    cs->cx = cx;
    cs->cy = cy;
    cs->style = (LONG)w->Style;
    cs->dwExStyle = w->ExStyle;
    SIZE_T off = sizeof(CREATESTRUCTW);
    if (name) {
        memcpy(buf + off, name, name_bytes);
        cs->lpszName = (LPCWSTR)off;
        off += name_bytes;
    }
    memcpy(buf + off, class_name, class_bytes);
    cs->lpszClass = (LPCWSTR)off;
    *size = (ULONG)total;
    return buf;
}

/*
 * HCBT_CREATEWND comes before the first message. the hook may change the place, the size and the window it goes
 * after, or refuse the window.
 */
static BOOLEAN cbt_create(WND *w, LPVOID param, HWND parent, int placed[4], PCWSTR name, PCWSTR class_name,
                          HWND *after)
{
    ULONG cs_size;
    PUCHAR cs = build_createstruct(w, param, parent, placed[0], placed[1], placed[2], placed[3], name, class_name,
                                   &cs_size);
    if (!cs)
        return FALSE;
    ULONG size = sizeof(CBT_CREATEWNDW) + cs_size;
    PUCHAR data = W32Alloc(size);
    if (!data) {
        W32Free(cs);
        return FALSE;
    }
    CBT_CREATEWNDW *cbt = (CBT_CREATEWNDW *)data;
    cbt->lpcs = nullptr;
    cbt->hwndInsertAfter = *after;
    memcpy(cbt + 1, cs, cs_size);
    W32Free(cs);
    BOOLEAN refused = HookCbt(w, HCBT_CREATEWND, (WPARAM)WndHandle(w), (LPARAM)data, size);
    const CREATESTRUCTW *out = (const CREATESTRUCTW *)(cbt + 1);
    placed[0] = out->x, placed[1] = out->y, placed[2] = out->cx, placed[3] = out->cy;
    *after = cbt->hwndInsertAfter;
    W32Free(data);
    return !refused;
}

HWND NTAPI NtUserCreateWindowEx(DWORD ex_style, PUNICODE_STRING user_class, PUNICODE_STRING user_name, DWORD style,
                                int x, int y, int cx, int cy, HWND parent_h, HMENU menu, HINSTANCE instance,
                                LPVOID param, DWORD flags)
{
    BOOLEAN ansi_creator = (ex_style & 0x80000000u) != 0;
    ex_style &= ~0x80000000u;
    PWSTR class_name = nullptr, name = nullptr;
    ATOM atom;
    SIZE_T name_chars = 0;
    HWND result = nullptr;
    if (!NT_SUCCESS(capture_class_name(user_class, &class_name, &atom)))
        return nullptr;
    if (user_name) {
        UNICODE_STRING s;
        if (!NT_SUCCESS(MimeCopyFromUser(&s, user_name, sizeof(s)))) {
            W32Free(class_name);
            return nullptr;
        }
        if (!s.Length && s.Buffer && (ULONG_PTR)s.Buffer < 0x10000) {
            /* dialog templates may name a resource with 0xFFFF followed by its ordinal. */
            name = W32Alloc(3 * sizeof(WCHAR));
            if (name) {
                name[0] = 0xFFFF;
                name[1] = (WCHAR)(ULONG_PTR)s.Buffer;
                name_chars = 2;
            }
        } else if (!NT_SUCCESS(W32CaptureString(user_name, &name, &name_chars))) {
            W32Free(class_name);
            return nullptr;
        }
    }
    UserEnter();
    W32THREAD *t = W32GetThread();
    WND *desktop = WndDesktop();
    WND_CLASS *cls = t ? ClassFind(t->Process, class_name, atom, instance) : nullptr;
    if (!cls || !desktop) {
        DbgPrint("win32k: CreateWindowEx: class %ws (%x) not found\n", class_name ? class_name : L"", atom);
        goto out;
    }

    BOOLEAN message_only = parent_h == HWND_MESSAGE;
    WND *parent = desktop, *owner = nullptr;
    if (parent_h && !message_only) {
        WND *p = WndLookup(parent_h);
        if (!p)
            goto out;
        if (style & WS_CHILD)
            parent = p;
        else
            owner = p == desktop ? nullptr : WndTopLevel(p);
    } else if ((style & WS_CHILD) && !message_only) {
        goto out; /* children need a parent. */
    }
    /*
     * xxxCreateWindowEx: a child takes the right to left layout of a parent that lets it, and a window with neither
     * parent nor owner the default layout of its process, unless it is a dialog made by the atom of its class.
     */
    if (!(ex_style & WS_EX_LAYOUTRTL)) {
        W32PROCESS *maker = W32GetProcess();
        if (parent_h) {
            if (!message_only && (style & (WS_CHILD | WS_POPUP)) == WS_CHILD &&
                (parent->ExStyle & (WS_EX_LAYOUTRTL | WS_EX_NOINHERITLAYOUT)) == WS_EX_LAYOUTRTL)
                ex_style |= WS_EX_LAYOUTRTL;
        } else if (atom != 0x8002 && maker && (maker->Layout & LAYOUT_RTL)) {
            ex_style |= WS_EX_LAYOUTRTL;
        }
    }

    if (parent->InDestroy || (parent->Flags & WNDF_DESTROYING))
        goto out;
    WINDOW_ENTRY *entry = W32Alloc(sizeof(*entry));
    if (!entry)
        goto out;
    WND *w = &entry->Window;
    w->Extra = cls->WindowExtra > 0 ? W32Alloc((SIZE_T)cls->WindowExtra) : nullptr;
    w->ExtraSize = cls->WindowExtra > 0 ? (ULONG)cls->WindowExtra : 0;
    if ((w->ExtraSize && !w->Extra) || !UserCreateHandle(&w->Header, USER_TYPE_WINDOW)) {
        W32Free(w->Extra);
        W32Free(entry);
        goto out;
    }
    InitializeListHead(&w->WindowDcs);
    RgnInit(&w->Update);
    RgnInit(&w->FrameUpdate);
    w->Thread = t;
    w->Class = cls;
    cls->Windows++;
    w->Proc = ClassProc(cls, t->Process);
    w->Ansi = cls->Ansi || (ansi_creator && cls->Fnid);
    w->AnsiCreator = ansi_creator;
    w->Instance = instance;
    w->Owner = owner;
    /*
     * a child works in the pixels of its parent, unless the parent was made by a thread that hosts windows of any
     * awareness and the child is not more aware than it, and a top level window in those of its thread.
     */
    w->Hosting = (UCHAR)t->DpiHosting;
    w->Awareness = (UCHAR)(parent != desktop && !DpiChildIsolated(parent, DpiThreadAwareness(t)) ? parent->Awareness
                                                                                                : DpiThreadAwareness(t));
    w->Dpi = parent != desktop && w->Awareness == parent->Awareness ? parent->Dpi : DpiScaleOf(w->Awareness);
    if (w->Awareness == DPI_AWARE_PER_MONITOR_V2)
        w->Flags |= WNDF_DPI_CHILDREN;
    w->Icon = cls->Icon;
    w->IconSmall = cls->IconSmall;
    if (cls->Fnid == MIME_FNID_DIALOG)
        w->Flags |= WNDF_DIALOG;
    if (message_only)
        ex_style |= 0x80000000u; /* private marker: message only window, never visible. */
    if (!(style & WS_CHILD)) {
        if(cls->Fnid!=MIME_FNID_MENU) style |= WS_CLIPSIBLINGS;
        if (!(style & WS_POPUP))
            style |= WS_CAPTION;
    }
    if ((style & WS_CAPTION) == WS_CAPTION || (style & WS_THICKFRAME))
        ex_style |= WS_EX_WINDOWEDGE;
    if (ex_style & WS_EX_DLGMODALFRAME)
        ex_style |= WS_EX_WINDOWEDGE;
    w->Style = style & ~(WS_VISIBLE | WS_MINIMIZE | WS_MAXIMIZE);
    w->MinPosition = (POINT){-1, -1};
    w->MaxPosition = (POINT){-1, -1};
    w->ExStyle = ex_style;
    if ((style & WS_CHILD) && parent && parent != desktop)
        w->UiState = parent->UiState;
    if (style & WS_CHILD) {
        w->Id = (UINT_PTR)menu;
    } else {
        MenuWindowSetMenu(w, menu);
        /* the keyboard cues of a top level window are hidden until the keyboard is used. */
        w->UiState = MetricsKeyboardCues() ? 0 : UISF_HIDEFOCUS | UISF_HIDEACCEL;
    }
    /*
     * a name that is 0xffff and the number of a resource reaches WM_CREATE and is not the text of the window. the
     * text is set by DefWindowProc's WM_NCCREATE, from the name the window was made with, as xxxRealDefWindowProc does.
     */
    if (name && name[0] != 0xFFFF && (w->CreateName = W32StrDup(name, name_chars)))
        w->CreateNameChars = (ULONG)name_chars;

    /* default positions for overlapped windows. */
    UINT dpi = w->Dpi;
    if (!(style & (WS_CHILD | WS_POPUP)) && !message_only) {
        RECT work = DpiWorkArea(w->Awareness);
        if (x == (int)CW_USEDEFAULT) {
            LONG step = W32MulDiv(26, (LONG)dpi, 96);
            ULONG n = g_cascade++ % 8;
            x = work.left + step * (LONG)(n + 1);
            if (y == (int)CW_USEDEFAULT || y == SW_SHOW || !y)
                y = work.top + step * (LONG)(n + 1);
        }
        if (cx == (int)CW_USEDEFAULT) {
            cx = (work.right - work.left) * 3 / 4;
            cy = (work.bottom - work.top) * 3 / 4;
        }
    } else {
        if (x == (int)CW_USEDEFAULT)
            x = y = 0;
        if (cx == (int)CW_USEDEFAULT)
            cx = cy = 0;
    }
    if (cx < 0)
        cx = 0;
    if (cy < 0)
        cy = 0;
    /* a child that took the awareness of its parent is placed in the pixels of its parent. */
    ULONG creator = DpiThreadAwareness(t);
    if (w->Awareness != creator) {
        x = DpiScale(x, DpiScaleOf(creator), DpiScaleOf(w->Awareness));
        y = DpiScale(y, DpiScaleOf(creator), DpiScaleOf(w->Awareness));
        cx = DpiScale(cx, DpiScaleOf(creator), DpiScaleOf(w->Awareness));
        cy = DpiScale(cy, DpiScaleOf(creator), DpiScaleOf(w->Awareness));
    }

    HWND after = (style & WS_CHILD) ? HWND_BOTTOM : HWND_TOP;
    w->Parent = parent;
    RECT rect = {x, y, x + cx, y + cy};
    parent_to_screen(parent, w->Awareness, &rect);
    w->WindowRect = rect;
    w->ClientRect = rect;
    /* per-monitor-aware windows start with their monitor's DPI. */
    if (parent == desktop && w->Awareness >= DPI_AWARE_PER_MONITOR && !message_only)
        w->Dpi = w->MonitorDpi = MonitorDpiOfRect(&rect);
    UserReference(&w->Header);
    if (parent != desktop)
        UserReference(&parent->Header);
    entry->CreateParent = parent;
    InsertTailList(&g_creating, &entry->Links);

    if (HookActive(WH_CBT, t)) {
        PCWSTR hook_class = cls->Name ? cls->Name : L"";
        int placed[4] = {x, y, cx, cy};
        if (!cbt_create(w, param, parent_h, placed, name, hook_class, &after) || !creation_valid(w, parent))
            goto fail;
        x = placed[0], y = placed[1], cx = W32Max(placed[2], 0), cy = W32Max(placed[3], 0);
        rect = (RECT){x, y, x + cx, y + cy};
        parent_to_screen(parent, w->Awareness, &rect);
        w->WindowRect = rect;
        w->ClientRect = rect;
    }

    if ((style & WS_THICKFRAME) || !(style & (WS_POPUP | WS_CHILD))) {
        MINMAXINFO mmi;
        WndGetMinMaxInfo(w, &mmi);
        if (!creation_valid(w, parent))
            goto fail;
        if (cx > mmi.ptMaxTrackSize.x)
            cx = mmi.ptMaxTrackSize.x;
        if (cy > mmi.ptMaxTrackSize.y)
            cy = mmi.ptMaxTrackSize.y;
        if ((style & WS_THICKFRAME)) {
            cx = W32Max(cx, mmi.ptMinTrackSize.x);
            cy = W32Max(cy, mmi.ptMinTrackSize.y);
        }
        rect = (RECT){x, y, x + cx, y + cy};
        parent_to_screen(parent, w->Awareness, &rect);
        w->WindowRect = rect;
        w->ClientRect = rect;
    }

    ULONG cs_size;
    PCWSTR real_class = cls->Name ? cls->Name : L"";
    PVOID cs = build_createstruct(w, param, parent_h, x, y, cx, cy, name, real_class, &cs_size);
    if (!cs)
        goto fail;
    LRESULT r = send_kernel(w, WM_NCCREATE, 0, cs, MIME_LPARAM_CREATESTRUCT, cs_size);
    if (alive(w)) {
        W32Free(w->CreateName);
        w->CreateName = nullptr;
        w->CreateNameChars = 0;
    }
    if (!creation_valid(w, parent) || !r) {
        W32Free(cs);
        goto fail;
    }
    /* Link into the sibling/child tree only after WM_NCCREATE succeeds (matching Windows), so parent layout during
     * WM_NCCREATE (e.g. CSplitterWnd::OnNcCreate removing WS_EX_CLIENTEDGE) does not resize a half-created child. */
    if (!w->Prev && !w->Next && parent->FirstChild != w)
        link_window(parent, w, after);

    /* the window may have been placed again while it handled WM_NCCREATE, the client area follows where it is now. */
    RECT window = w->WindowRect, client;
    screen_to_parent(w, &window);
    calc_client(w, &window, &window, &client, FALSE);
    if (!creation_valid(w, parent)) {
        W32Free(cs);
        goto fail;
    }
    parent_to_screen(w->Parent, w->Awareness, &client);
    w->ClientRect = client;
    WndBumpVisSerial();

    r = send_kernel(w, WM_CREATE, 0, cs, MIME_LPARAM_CREATESTRUCT, cs_size);
    W32Free(cs);
    if (!creation_valid(w, parent) || r == -1)
        goto fail;
    w->Flags |= WNDF_SENT_CREATE;

    if (!(style & (WS_CHILD | WS_POPUP)) && !(w->Style & WS_VISIBLE)) {
        w->Flags |= WNDF_INITIAL_LAYOUT;
    } else if (!(w->Flags & WNDF_DESTROYING)) {
        MsgSend(w, WM_SIZE, SIZE_RESTORED,
                MAKELPARAM(w->ClientRect.right - w->ClientRect.left, w->ClientRect.bottom - w->ClientRect.top));
        if (!creation_valid(w, parent))
            goto fail;
        RECT c = w->ClientRect;
        screen_to_parent(w, &c);
        MsgSend(w, WM_MOVE, 0, MAKELPARAM(c.left, c.top));
    }
    if (!creation_valid(w, parent))
        goto fail;
    notify_parent(w, WM_CREATE);
    if (!creation_valid(w, parent))
        goto fail;
    ShellWindowMade(w);
    if (!creation_valid(w, parent))
        goto fail;

    if (style & WS_MINIMIZE) {
        WndShow(w, SW_SHOWMINIMIZED);
    } else if (style & WS_MAXIMIZE) {
        WndShow(w, SW_MAXIMIZE);
    } else if (style & WS_VISIBLE) {
        if (style & WS_CHILD)
            WndShow(w, SW_SHOWNA);
        else
            WndShow(w, SW_SHOW);
    }
    if (!creation_valid(w, parent))
        goto fail;
    result = WndHandle(w);
    goto release;

fail:
    if (alive(w) && !(w->Flags & WNDF_DESTROYING)) {
        if (w->Parent == parent && (parent->InDestroy || (parent->Flags & WNDF_DESTROYING))) {
            unlink_window(w);
            w->Parent = nullptr;
        }
        WndDestroy(w);
    }
release:
    finish_creation(entry);
out:
    UserLeave();
    W32Free(class_name);
    W32Free(name);
    return result;
}

/* services. */

static BOOLEAN can_touch(WND *w)
{
    return w && w != g_desktop;
}

BOOL NTAPI NtUserDestroyWindow(HWND hwnd)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    BOOL ok = FALSE;
    if (can_touch(w)) {
        W32THREAD *t = W32GetThread();
        if (w->Thread == t) {
            UserReference(&w->Header);
            if (!HookCbt(w, HCBT_DESTROYWND, (WPARAM)hwnd, 0, 0) && alive(w)) {
                WndDestroy(w);
                ok = TRUE;
            }
            UserDereference(&w->Header);
        }
    }
    UserLeave();
    return ok;
}

BOOL NTAPI NtUserShowWindow(HWND hwnd, int cmd)
{
    if ((UINT)cmd > SW_FORCEMINIMIZE) {
        W32SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    UserEnter();
    WND *w = WndLookup(hwnd);
    BOOL was = FALSE;
    if (can_touch(w)) {
        if (w->InDestroy) {
            W32SetLastError(ERROR_INVALID_PARAMETER);
        } else {
            was = (w->Style & WS_VISIBLE) != 0;
            WndShow(w, cmd);
        }
    }
    UserLeave();
    return was;
}

BOOL NTAPI NtUserShowWindowAsync(HWND hwnd, int cmd)
{
    if ((UINT)cmd > SW_FORCEMINIMIZE) {
        W32SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    UserEnter();
    WND *w = WndLookup(hwnd);
    BOOL queued = FALSE;
    if (can_touch(w)) {
        queued = QueueWindowOperation(w->Thread, hwnd, (UINT)cmd, nullptr);
        if (!queued)
            W32SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    } else {
        W32SetLastError(ERROR_INVALID_WINDOW_HANDLE);
    }
    UserLeave();
    return queued;
}

static BOOLEAN follows(LONG moved, LONG pointer)
{
    LONG d = moved - pointer;
    return d > -8 && d < 8;
}

/*
 * a program that draws its own frame moves and sizes its window by placing it at each move of the mouse while the
 * button is held, as FL Studio does. a host whose compositor alone places windows, as on Wayland, takes the drag over
 * once a step of the window is the step of the pointer, and the button is released for the program. TRUE when it did.
 */
static BOOLEAN host_takes_drag(WND *w, POINT at, POINT size, UINT flags)
{
    static ULONG press;
    static HWND window;
    static POINT last;
    /* a window with an owner or a tool style is no window of the compositor to move: a menu, or what a drag carries. */
    if (!InputHostPress || !WndIsTopLevel(w) || !(w->Flags & WNDF_HOST_WINDOW) || w->Thread != W32GetThread() ||
        (w->Style & (WS_VISIBLE | WS_MINIMIZE | WS_MAXIMIZE)) != WS_VISIBLE || w->Owner ||
        (w->ExStyle & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)))
        return FALSE;
    if (press != InputHostPress || window != WndHandle(w)) {
        press = InputHostPress;
        window = WndHandle(w);
        last = InputPressPos;
    }
    LONG dx = InputCursorPos.x - last.x, dy = InputCursorPos.y - last.y;
    last = InputCursorPos;
    if (!dx && !dy)
        return FALSE;
    RECT now = w->WindowRect, r = now;
    if (!(flags & SWP_NOMOVE))
        r = (RECT){at.x, at.y, at.x + r.right - r.left, at.y + r.bottom - r.top};
    if (!(flags & SWP_NOSIZE)) {
        r.right = r.left + size.x;
        r.bottom = r.top + size.y;
    }
    LONG left = r.left - now.left, top = r.top - now.top, right = r.right - now.right, bottom = r.bottom - now.bottom;
    ULONG edge = 0;
    if (left == right && top == bottom) {
        if ((!left && !top) || !follows(left, dx) || !follows(top, dy))
            return FALSE;
    } else {
        /* one side stays where it was on each axis that changes. */
        if ((left && right) || (top && bottom) || (left && !follows(left, dx)) || (right && !follows(right, dx)) ||
            (top && !follows(top, dy)) || (bottom && !follows(bottom, dy)))
            return FALSE;
        static const UCHAR edges[3][3] = {{0, WMSZ_LEFT, WMSZ_RIGHT},
                                          {WMSZ_TOP, WMSZ_TOPLEFT, WMSZ_TOPRIGHT},
                                          {WMSZ_BOTTOM, WMSZ_BOTTOMLEFT, WMSZ_BOTTOMRIGHT}};
        edge = edges[top ? 1 : bottom ? 2 : 0][left ? 1 : right ? 2 : 0];
    }
    /* a host that refuses is asked again at the next step: a window leaves the whole screen as it starts to move. */
    return HostMoveSize(w, edge);
}

BOOL NTAPI NtUserSetWindowPos(HWND hwnd, HWND after, int x, int y, int cx, int cy, UINT flags)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    BOOL ok = FALSE;
    if (can_touch(w)) {
        if (w->InDestroy) {
            W32SetLastError(ERROR_INVALID_PARAMETER);
        } else {
            POINT at = {x, y}, size = {cx, cy};
            /* a top level window is placed on the screen and a child in its parent. */
            if (WndIsTopLevel(w))
                point_from_caller(w, &at);
            else
                size_from_caller(w, &at);
            size_from_caller(w, &size);
            if ((flags & (SWP_NOMOVE | SWP_NOSIZE)) == (SWP_NOMOVE | SWP_NOSIZE) || !host_takes_drag(w, at, size, flags))
                WndSetPos(w, (WND *)after, at.x, at.y, size.x, size.y, flags);
            ok = TRUE;
        }
    }
    UserLeave();
    return ok;
}

/*
 * BeginDeferWindowPos, DeferWindowPos and EndDeferWindowPos, like win32kfull 26300: a list of positions a thread
 * owns, which the end applies in the order they came and frees. the end answers TRUE whatever it applied. a
 * position for a window band is for the shell alone, as a program has no access to bands.
 */
#define ERROR_INVALID_DWP_HANDLE_ 1405
#define ERROR_SCREEN_ALREADY_LOCKED_ 1440
#define DWP_MAX 0xC30C30

typedef struct DEFER_POS {
    HWND Hwnd, After;
    int X, Y, Cx, Cy;
    UINT Flags;
} DEFER_POS;

typedef struct DEFER_LIST {
    USER_OBJECT Header;
    struct DEFER_LIST *Next;
    W32THREAD *Thread;
    ULONG Count, Size;
    DEFER_POS *Pos;
} DEFER_LIST;

static DEFER_LIST *g_defer_lists;

static void defer_free(DEFER_LIST *d)
{
    if (d->Header.Destroyed)
        return;
    DEFER_LIST **link = &g_defer_lists;
    while (*link && *link != d) link = &(*link)->Next;
    if (*link) *link = d->Next;
    d->Header.Destroyed = TRUE;
    W32Free(d->Pos);
    d->Pos = nullptr;
    UserDereference(&d->Header);
}

HANDLE NTAPI NtUserBeginDeferWindowPos(int count)
{
    ULONG size = count ? (ULONG)count : 8;
    if (count < 0 || size > DWP_MAX) {
        W32SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    DEFER_LIST *d = W32Alloc(sizeof(*d));
    DEFER_POS *pos = W32Alloc(size * sizeof(DEFER_POS));
    HANDLE h = nullptr;
    if (d && pos) {
        UserEnter();
        d->Thread = W32GetThread();
        d->Size = size;
        d->Pos = pos;
        h = UserCreateHandle(&d->Header, USER_TYPE_SETWINDOWPOS);
        if (h) { d->Next = g_defer_lists; g_defer_lists = d; }
        UserLeave();
    }
    if (!h) {
        W32Free(pos);
        W32Free(d);
        W32SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    }
    return h;
}

static int clamp_coord(int v, int low)
{
    return v > 0x7FFF ? 0x7FFF : v < low ? low : v;
}

HANDLE NTAPI NtUserDeferWindowPosAndBand(HANDLE hdwp, HWND hwnd, HWND after, int x, int y, int cx, int cy, UINT flags,
                                         ULONG band, ULONG band_options)
{
    if (flags & 0xFFFD9800) {
        W32SetLastError(ERROR_INVALID_FLAGS);
        return nullptr;
    }
    UserEnter();
    DEFER_LIST *d = (DEFER_LIST *)UserLookup(hdwp, USER_TYPE_SETWINDOWPOS);
    HANDLE result = nullptr;
    ULONG error = 0;
    WND *w = d ? WndLookup(hwnd) : nullptr;
    if (!d || d->Thread != W32GetThread()) {
        error = ERROR_INVALID_DWP_HANDLE_;
    } else if (!can_touch(w) ||
               (after && after != HWND_BOTTOM && after != HWND_TOPMOST && after != HWND_NOTOPMOST && !WndLookup(after))) {
        error = ERROR_INVALID_WINDOW_HANDLE;
    } else if (band_options) {
        error = ERROR_ACCESS_DENIED;
    } else if (flags & ~0x3FFu) {
        error = ERROR_INVALID_PARAMETER;
    } else {
        if (!(flags & SWP_NOMOVE)) {
            x = clamp_coord(x, -0x8000);
            y = clamp_coord(y, -0x8000);
        }
        if (!(flags & SWP_NOSIZE)) {
            cx = clamp_coord(cx, 0);
            cy = clamp_coord(cy, 0);
        }
        if (d->Count == d->Size) {
            ULONG size = d->Size + 4;
            DEFER_POS *pos = size <= DWP_MAX ? W32Alloc(size * sizeof(DEFER_POS)) : nullptr;
            if (pos) {
                memcpy(pos, d->Pos, d->Count * sizeof(DEFER_POS));
                W32Free(d->Pos);
                d->Pos = pos;
                d->Size = size;
            }
        }
        if (d->Count < d->Size) {
            d->Pos[d->Count++] = (DEFER_POS){hwnd, after, x, y, cx, cy, flags};
            result = hdwp;
        } else {
            defer_free(d);
            error = ERROR_NOT_ENOUGH_MEMORY;
        }
    }
    if (error && d && d->Thread == W32GetThread() && band_options)
        defer_free(d);
    UserLeave();
    if (error)
        W32SetLastError(error);
    return result;
}

BOOL NTAPI NtUserEndDeferWindowPosEx(HANDLE hdwp, BOOL async)
{
    UserEnter();
    DEFER_LIST *d = (DEFER_LIST *)UserLookup(hdwp, USER_TYPE_SETWINDOWPOS);
    if (!d || d->Thread != W32GetThread()) {
        UserLeave();
        W32SetLastError(ERROR_INVALID_DWP_HANDLE_);
        return FALSE;
    }
    /* the list leaves the handle table first, so a procedure called by a move cannot end it again. */
    DEFER_POS *pos = d->Pos;
    ULONG count = d->Count;
    d->Pos = nullptr;
    defer_free(d);
    UserLeave();
    (void)async;
    for (ULONG i = 0; i < count; i++) {
        /* every position is worked out from the window as it was, so of two for one window the last one counts. */
        ULONG later = i + 1;
        while (later < count && pos[later].Hwnd != pos[i].Hwnd)
            later++;
        if (later == count)
            NtUserSetWindowPos(pos[i].Hwnd, pos[i].After, pos[i].X, pos[i].Y, pos[i].Cx, pos[i].Cy, pos[i].Flags);
    }
    W32Free(pos);
    return TRUE;
}

void WndDeferThreadGone(W32THREAD *thread)
{
    DEFER_LIST *d = g_defer_lists;
    while (d) {
        DEFER_LIST *next = d->Next;
        if (d->Thread == thread) defer_free(d);
        d = next;
    }
}

BOOL NTAPI NtUserEnableWindow(HWND hwnd, BOOL enable)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    BOOL was_disabled = FALSE;
    if (can_touch(w)) {
        was_disabled = (w->Style & WS_DISABLED) != 0;
        if (enable && was_disabled) {
            w->Style &= ~WS_DISABLED;
            MsgSend(w, WM_ENABLE, TRUE, 0);
        } else if (!enable && !was_disabled) {
            MsgSend(w, WM_CANCELMODE, 0, 0);
            if (alive(w)) {
                w->Style |= WS_DISABLED;
                W32THREAD *t = w->Thread;
                if (t && (t->Focus == WndHandle(w) || WndIsChildOf(WndLookup(t->Focus), w)))
                    WndSetFocus(nullptr);
                if (alive(w))
                    MsgSend(w, WM_ENABLE, FALSE, 0);
            }
        }
        if (alive(w) && WndIsTopLevel(w))
            WndUpdateHostConfig(w, FALSE);
    }
    UserLeave();
    return was_disabled;
}

HWND NTAPI NtUserSetParent(HWND hwnd, HWND parent_h)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    BOOLEAN to_message = parent_h == HWND_MESSAGE;
    WND *p = to_message || !parent_h ? WndDesktop() : WndLookup(parent_h);
    HWND old = nullptr;
    /* a window of the same program cannot go under one of another awareness unless the parent hosts mixed ones. */
    if (w && p && p != g_desktop && w->Thread && p->Thread && w->Thread->Process == p->Thread->Process &&
        W32Min(w->Awareness, DPI_AWARE_PER_MONITOR) != W32Min(p->Awareness, DPI_AWARE_PER_MONITOR) &&
        !DpiChildIsolated(p, w->Awareness)) {
        W32SetLastError(5023);
        UserLeave();
        return nullptr;
    }
    if (can_touch(w) && !w->InDestroy && p && !p->InDestroy && !((w->Flags | p->Flags) & WNDF_DESTROYING) &&
        p != w && !WndIsChildOf(p, w)) {
        BOOLEAN visible = (w->Style & WS_VISIBLE) != 0;
        /* Hiding, showing and DPI notifications can synchronously destroy or reparent either window. */
        BOOLEAN guarded = visible || w->Awareness >= DPI_AWARE_PER_MONITOR;
        BOOLEAN ref_parent = FALSE;
        if (guarded) {
            UserReference(&w->Header);
            ref_parent = p != g_desktop;
            if (ref_parent)
                UserReference(&p->Header);
        }
        old = WndHandle(w->Parent);
        if (visible)
            WndSetPos(w, nullptr, 0, 0, 0, 0, SWP_HIDEWINDOW | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (guarded && (!alive(w) || !alive(p) || w->InDestroy || p->InDestroy ||
                        ((w->Flags | p->Flags) & WNDF_DESTROYING) || WndHandle(w->Parent) != old || WndIsChildOf(p, w))) {
            old = nullptr;
            goto release;
        }
        RECT r = w->WindowRect;
        screen_to_parent(w, &r);
        WND *old_parent = w->Parent;
        unlink_window(w);
        if (to_message)
            w->ExStyle |= 0x80000000u;
        else
            w->ExStyle &= ~0x80000000u;
        if (old_parent == g_desktop && (p != g_desktop || to_message) && w->Surface) {
            HostWindowDestroy(w);
            w->Flags &= ~WNDF_HOST_WINDOW;
            PaintRetireSurface(w->Surface);
            w->Surface = nullptr;
        }
        link_window(p, w, HWND_TOP);
        w->HostOwner = p == g_desktop && !to_message && old_parent != g_desktop ? WndTopLevel(old_parent) : nullptr;
        /* keep the position relative to the new parent. */
        RECT nr = r;
        parent_to_screen(p, w->Awareness, &nr);
        offset_tree(w, nr.left - w->WindowRect.left, nr.top - w->WindowRect.top);
        WndBumpVisSerial();
        if (visible)
            WndSetPos(w, nullptr, 0, 0, 0, 0, SWP_SHOWWINDOW | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
        if (alive(w))
            ScreenLayersChanged(w);
        /* the window takes the monitor of its new parent, and tells its program when the dpi is not the same. */
        if (guarded && alive(w) && alive(p) && w->Parent == p && w->Awareness >= DPI_AWARE_PER_MONITOR) {
            if (p == g_desktop && !to_message) {
                WndCheckMonitorDpi(w);
            } else if (p != g_desktop && p->Awareness >= DPI_AWARE_PER_MONITOR && p->Dpi && p->Dpi != w->Dpi) {
                UINT before = w->Dpi;
                set_tree_dpi(w, p->Dpi);
                WndNotifyDpiChanged(w, before, nullptr);
            }
        }
    release:
        if (guarded) {
            if (ref_parent)
                UserDereference(&p->Header);
            UserDereference(&w->Header);
        }
    }
    UserLeave();
    return old;
}

static WND *root_owner(WND *w)
{
    w = WndTopLevel(w);
    while (w && w->Owner)
        w = w->Owner;
    return w;
}

HWND NTAPI NtUserGetAncestor(HWND hwnd, UINT flags)
{
    UserEnter();
    WND *w = WndLookup(hwnd), *r = nullptr;
    if (w && w != g_desktop) {
        switch (flags) {
        case GA_PARENT:
            r = w->Parent;
            break;
        case GA_ROOT:
            r = WndTopLevel(w);
            break;
        case GA_ROOTOWNER:
            r = root_owner(w);
            break;
        }
    }
    HWND h = WndHandle(r);
    UserLeave();
    return h;
}

/* Only the owning process can read or replace a window procedure. */
static BOOLEAN proc_hidden(const WND *w)
{
    if (!w->Thread || w->Thread->Process == W32GetProcess())
        return FALSE;
    W32SetLastError(ERROR_ACCESS_DENIED);
    return TRUE;
}

static LONG_PTR get_long(WND *w, int index, BOOL ansi, BOOLEAN *ok)
{
    *ok = TRUE;
    switch (index) {
    case GWLP_WNDPROC:
        return proc_hidden(w) ? 0 : (LONG_PTR)w->Proc;
    case GWLP_HINSTANCE:
        return (LONG_PTR)w->Instance;
    case GWLP_HWNDPARENT:
        return (LONG_PTR)((w->Style & WS_CHILD) ? WndHandle(w->Parent) : WndHandle(w->Owner));
    case GWLP_ID:
        return (LONG_PTR)w->Id;
    case GWL_STYLE:
        return (LONG)w->Style;
    case GWL_EXSTYLE:
        return (LONG)(w->ExStyle & 0x7FFFFFFFu);
    case GWLP_USERDATA:
        return w->UserData;
    }
    if (index >= 0 && w->Extra && (ULONG)index + sizeof(LONG) <= w->ExtraSize) {
        LONG_PTR v = 0;
        SIZE_T n = (ULONG)index + sizeof(LONG_PTR) <= w->ExtraSize ? sizeof(LONG_PTR) : sizeof(LONG);
        memcpy(&v, w->Extra + index, n);
        return v;
    }
    (void)ansi;
    *ok = FALSE;
    return 0;
}

static LONG_PTR set_long(WND *w, int index, LONG_PTR value, BOOL ansi, SIZE_T size)
{
    LONG_PTR old;
    switch (index) {
    case GWLP_WNDPROC:
        if (proc_hidden(w))
            return 0;
        old = (LONG_PTR)CallProcShown(w->Class, w->Proc, w->Ansi, ansi != 0);
        w->Proc = (WNDPROC)value;
        w->Ansi = ansi != 0;
        CallProcResolve((ULONG_PTR)value, &w->Proc, &w->Ansi);
        return old;
    case GWLP_HINSTANCE:
        old = (LONG_PTR)w->Instance;
        w->Instance = (HINSTANCE)value;
        return old;
    case GWLP_HWNDPARENT:
        if (w->Style & WS_CHILD)
            return 0;
        old = (LONG_PTR)WndHandle(w->Owner);
        w->Owner = value ? WndTopLevel(WndLookup((HWND)value)) : nullptr;
        if (w->Owner == w)
            w->Owner = nullptr;
        return old;
    case GWLP_ID:
        old = (LONG_PTR)w->Id;
        if (w->Style & WS_CHILD)
            w->Id = (UINT_PTR)value;
        else
            MenuWindowSetMenu(w, (HMENU)value);
        return old;
    case GWLP_USERDATA:
        old = w->UserData;
        w->UserData = value;
        return old;
    case GWL_STYLE:
    case GWL_EXSTYLE: {
        STYLESTRUCT ss;
        BOOLEAN is_style = index == GWL_STYLE;
        old = (LONG)(is_style ? w->Style : w->ExStyle & 0x7FFFFFFFu);
        ss.styleOld = (DWORD)old;
        ss.styleNew = (DWORD)value;
        MsgSendKernel(w, WM_STYLECHANGING, (WPARAM)index, (LPARAM)&ss, MIME_LPARAM_INOUT, sizeof(ss));
        if (!alive(w))
            return old;
        if (is_style) {
            /* Setting WS_VISIBLE is a style update, not ShowWindow. Frame procedures temporarily clear it to
             * suppress nonclient redraw; synthesizing show/position/activation messages here reenters them. */
            w->Style = ss.styleNew;
            /* restoring the application frame ends its fullscreen host space. */
            if ((w->Flags & WNDF_APP_FULLSCREEN) &&
                ((w->Style & WS_CAPTION) == WS_CAPTION || (w->Style & WS_THICKFRAME)))
                w->Flags &= ~(WNDF_FULLSCREEN | WNDF_APP_FULLSCREEN);
        } else {
            w->ExStyle = (ss.styleNew & 0x7FFFFFFFu) | (w->ExStyle & 0x80000000u);
            LayerStyleChanged(w);
        }
        WndBumpVisSerial();
        if (alive(w))
            MsgSendKernel(w, WM_STYLECHANGED, (WPARAM)index, (LPARAM)&ss, MIME_LPARAM_IN, sizeof(ss));
        if (alive(w) && WndIsTopLevel(w))
            WndUpdateHostConfig(w, FALSE);
        return old;
    }
    }
    if (index >= 0 && w->Extra && (ULONG)index + size <= w->ExtraSize) {
        old = 0;
        memcpy(&old, w->Extra + index, size);
        memcpy(w->Extra + index, &value, size);
        return old;
    }
    return 0;
}

LONG_PTR NTAPI NtUserSetWindowLongPtr(HWND hwnd, int index, LONG_PTR value, BOOL ansi)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    LONG_PTR old = can_touch(w) ? set_long(w, index, value, ansi, sizeof(LONG_PTR)) : 0;
    UserLeave();
    return old;
}

LONG NTAPI NtUserSetWindowLong(HWND hwnd, int index, LONG value, BOOL ansi)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    LONG old = 0;
    if (can_touch(w)) {
        if (index < 0)
            old = (LONG)set_long(w, index, (LONG_PTR)value, ansi, sizeof(LONG));
        else
            old = (LONG)set_long(w, index, (LONG_PTR)(ULONG)value, ansi, sizeof(LONG));
    }
    UserLeave();
    return old;
}

BOOL NTAPI NtUserDefSetText(HWND hwnd, PUNICODE_STRING user_text)
{
    PWSTR text = nullptr;
    SIZE_T chars = 0;
    if (user_text && !NT_SUCCESS(W32CaptureString(user_text, &text, &chars)))
        return FALSE;
    UserEnter();
    WND *w = WndLookup(hwnd);
    if (can_touch(w))
        WndSetText(w, text, (ULONG)chars);
    UserLeave();
    W32Free(text);
    return w != nullptr;
}

int NTAPI NtUserInternalGetWindowText(HWND hwnd, LPWSTR buffer, int count)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    int n = 0;
    if (w && buffer && count > 0) {
        n = (int)W32Min((LONG)w->TextLength, count - 1);
        WCHAR zero = 0;
        if (n && !NT_SUCCESS(MimeCopyToUser(buffer, w->Text, (SIZE_T)n * sizeof(WCHAR))))
            n = 0;
        MimeCopyToUser(buffer + n, &zero, sizeof(zero));
    }
    UserLeave();
    return n;
}

static BOOLEAN class_name_matches(WND *w, PCWSTR name, ATOM atom)
{
    if (!w->Class)
        return FALSE;
    if (atom)
        return w->Class->Atom == atom;
    return w->Class->Name && !_wcsicmp(w->Class->Name, name);
}

HWND NTAPI NtUserFindWindowEx(HWND parent_h, HWND after_h, PUNICODE_STRING user_class, PUNICODE_STRING user_name,
                              DWORD type)
{
    PWSTR class_name = nullptr, name = nullptr;
    ATOM atom = 0;
    BOOLEAN have_class = FALSE, have_name = FALSE;
    if (user_class) {
        UNICODE_STRING s;
        if (NT_SUCCESS(MimeCopyFromUser(&s, user_class, sizeof(s))) && (s.Buffer || s.Length)) {
            capture_class_name(user_class, &class_name, &atom);
            have_class = class_name || atom;
        }
    }
    if (user_name) {
        UNICODE_STRING s;
        if (NT_SUCCESS(MimeCopyFromUser(&s, user_name, sizeof(s))) && s.Buffer) {
            SIZE_T chars;
            W32CaptureString(user_name, &name, &chars);
            have_name = name != nullptr;
        }
    }
    UserEnter();
    HWND result = nullptr;
    BOOLEAN message_only = parent_h == HWND_MESSAGE;
    WND *parent = parent_h && !message_only ? WndLookup(parent_h) : WndDesktop();
    if (parent) {
        WND *c = parent->FirstChild;
        if (after_h) {
            WND *a = WndLookup(after_h);
            c = a && a->Parent == parent && is_message_window(a) == message_only ? a->Next : nullptr;
        }
        for (; c; c = c->Next) {
            if (c->Flags & WNDF_DESTROYING)
                continue;
            /* Only the all-NULL parent/after search spans both desktop lists. */
            if ((parent_h || after_h) && is_message_window(c) != message_only)
                continue;
            if (have_class && !class_name_matches(c, class_name, atom))
                continue;
            if (have_name) {
                PCWSTR text = c->Text ? c->Text : L"";
                if (wcscmp(text, name))
                    continue;
            }
            result = WndHandle(c);
            break;
        }
    }
    UserLeave();
    W32Free(class_name);
    W32Free(name);
    (void)type;
    return result;
}

/*
 * NtUserBuildHwndList and InternalBuildHwndList of win32kfull 26300: with no window the top level windows, else with
 * children asked the windows under it depth first, and without them the window itself and the siblings after it. a
 * thread or a desktop given starts from the desktop's top-level children. the flag that leaves out immersive windows
 * has none to leave out in mime. the list is the z order from the top, hidden, disabled and owned windows included,
 * message windows left out. one entry past the windows closes it and is counted: user32 refuses a count of one and
 * walks all but the last.
 */
NTSTATUS NTAPI NtUserBuildHwndList(HDESK desktop, HWND parent_h, BOOL children, BOOL remove_immersive, ULONG thread,
                                   ULONG max, HWND *list, ULONG *count)
{
    UserEnter();
    WND *root = parent_h ? WndLookup(parent_h) : nullptr;
    ULONG n = 0;
    NTSTATUS status = STATUS_SUCCESS;
    if (parent_h && !root) {
        W32SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        UserLeave();
        return STATUS_INVALID_HANDLE;
    }
    if (thread && !W32LookupThread((HANDLE)(ULONG_PTR)thread)) {
        W32SetLastError(ERROR_INVALID_PARAMETER);
        UserLeave();
        return STATUS_INVALID_PARAMETER;
    }
    WND *c;
    BOOLEAN recurse = FALSE;
    if (thread || desktop || !root) {
        c = WndDesktop() ? WndDesktop()->FirstChild : nullptr;
        recurse = children != 0;
    } else if (children) {
        c = root->FirstChild;
        recurse = TRUE;
    } else {
        c = root;
    }
    WND *level = c ? c->Parent : nullptr;
    while (c) {
        if (is_message_window(c)) {
            c = c->Next;
            continue;
        }
        if (!(c->Flags & WNDF_DESTROYING) && (!thread || (c->Thread && (ULONG)(ULONG_PTR)c->Thread->Tid == thread))) {
            if (n < max) {
                HWND h = WndHandle(c);
                if (!NT_SUCCESS(MimeCopyToUser(&list[n], &h, sizeof(h)))) {
                    status = STATUS_ACCESS_VIOLATION;
                    break;
                }
            }
            n++;
        }
        if (recurse && c->FirstChild) {
            c = c->FirstChild;
            continue;
        }
        while (c && !c->Next && c->Parent != level)
            c = c->Parent;
        c = c ? c->Next : nullptr;
    }
    if (NT_SUCCESS(status)) {
        HWND end = (HWND)(ULONG_PTR)1;
        if (n < max && !NT_SUCCESS(MimeCopyToUser(&list[n], &end, sizeof(end))))
            status = STATUS_ACCESS_VIOLATION;
        n++;
    }
    if (NT_SUCCESS(status) && n > max)
        status = STATUS_BUFFER_TOO_SMALL;
    MimeCopyToUser(count, &n, sizeof(n));
    UserLeave();
    (void)remove_immersive;
    return status;
}

static void placement_offset(WND *w, RECT *rect, BOOLEAN to_screen)
{
    if (WndIsTopLevel(w) && !(w->ExStyle & WS_EX_TOOLWINDOW)) {
        RECT work = DpiWorkArea(w->Awareness);
        RectOffset(rect, to_screen ? work.left : -work.left, to_screen ? work.top : -work.top);
    }
}

BOOL NTAPI NtUserGetWindowPlacement(HWND hwnd, WINDOWPLACEMENT *user_wp)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    BOOL ok = FALSE;
    if (can_touch(w)) {
        WINDOWPLACEMENT wp = {};
        wp.length = sizeof(wp);
        wp.showCmd = (w->Style & WS_MINIMIZE) ? SW_SHOWMINIMIZED
                     : (w->Style & WS_MAXIMIZE) ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
        if ((w->Style & WS_MAXIMIZE) || (w->Flags & WNDF_RESTORETOMAX))
            wp.flags |= WPF_RESTORETOMAXIMIZED;
        if (w->Style & (WS_MINIMIZE | WS_MAXIMIZE))
            wp.rcNormalPosition = w->NormalRect;
        else if (w->Flags & WNDF_FULLSCREEN)
            wp.rcNormalPosition = w->FullscreenNormalRect;
        else {
            wp.rcNormalPosition = w->WindowRect;
            screen_to_parent(w, &wp.rcNormalPosition);
        }
        placement_offset(w, &wp.rcNormalPosition, FALSE);
        rect_to_caller(w, &wp.rcNormalPosition);
        wp.ptMinPosition = w->MinPosition;
        wp.ptMaxPosition = w->MaxPosition;
        point_to_caller(w, &wp.ptMinPosition);
        point_to_caller(w, &wp.ptMaxPosition);
        ok = NT_SUCCESS(MimeCopyToUser(user_wp, &wp, sizeof(wp)));
        if (!ok)
            W32SetLastError(ERROR_NOACCESS);
    } else {
        W32SetLastError(ERROR_INVALID_WINDOW_HANDLE);
    }
    UserLeave();
    return ok;
}

BOOL WndSetPlacement(WND *w, const WINDOWPLACEMENT *placement)
{
    WINDOWPLACEMENT wp = *placement;
    UserReference(&w->Header);
    if (w->Flags & WNDF_FULLSCREEN) {
        WndFullscreen(w, FALSE, nullptr);
        if (!alive(w)) {
            UserDereference(&w->Header);
            return FALSE;
        }
    }
    placement_offset(w, &wp.rcNormalPosition, TRUE);
    w->NormalRect = wp.rcNormalPosition;
    w->MaxPosition = wp.ptMaxPosition;
    if (wp.flags & WPF_SETMINPOSITION)
        w->MinPosition = wp.ptMinPosition;
    if (!(w->Style & (WS_MINIMIZE | WS_MAXIMIZE))) {
        RECT r = wp.rcNormalPosition;
        WndSetPos(w, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                  SWP_NOZORDER | SWP_NOACTIVATE);
    }
    BOOL ok = alive(w);
    if (ok) {
        WndShow(w, (int)wp.showCmd);
        if (alive(w) && (w->Style & WS_MINIMIZE)) {
            if (wp.flags & WPF_RESTORETOMAXIMIZED)
                w->Flags |= WNDF_RESTORETOMAX;
            else
                w->Flags &= ~WNDF_RESTORETOMAX;
        }
    }
    UserDereference(&w->Header);
    return ok;
}

BOOL NTAPI NtUserSetWindowPlacement(HWND hwnd, const WINDOWPLACEMENT *user_wp)
{
    WINDOWPLACEMENT wp;
    if (!NT_SUCCESS(MimeCopyFromUser(&wp, user_wp, sizeof(wp)))) {
        W32SetLastError(ERROR_NOACCESS);
        return FALSE;
    }
    if (wp.length != sizeof(wp) || wp.showCmd > SW_FORCEMINIMIZE) {
        W32SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    UserEnter();
    WND *w = WndLookup(hwnd);
    BOOL ok = FALSE;
    if (can_touch(w)) {
        DpiRectConvert(&wp.rcNormalPosition, DpiCurrentAwareness(), w->Awareness);
        DpiPointConvert(&wp.ptMinPosition, DpiCurrentAwareness(), w->Awareness);
        DpiPointConvert(&wp.ptMaxPosition, DpiCurrentAwareness(), w->Awareness);
        if ((wp.flags & WPF_ASYNCWINDOWPLACEMENT) && w->Thread != W32GetThread()) {
            ok = QueueWindowOperation(w->Thread, hwnd, wp.showCmd, &wp);
            if (!ok)
                W32SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        } else {
            ok = WndSetPlacement(w, &wp);
        }
    } else {
        W32SetLastError(ERROR_INVALID_WINDOW_HANDLE);
    }
    UserLeave();
    return ok;
}

HWND NTAPI NtUserSetFocus(HWND hwnd)
{
    UserEnter();
    W32THREAD *t = W32GetThread();
    HWND old = t ? t->Focus : nullptr;
    WND *w = hwnd ? WndLookup(hwnd) : nullptr;
    if (hwnd && (!can_touch(w) || (w->Style & WS_DISABLED) || w->Thread != t)) {
        UserLeave();
        return nullptr;
    }
    if (w && (w->Style & WS_MINIMIZE)) {
        UserLeave();
        return old;
    }
    WndSetFocus(w);
    UserLeave();
    return old;
}

HWND NTAPI NtUserSetActiveWindow(HWND hwnd)
{
    UserEnter();
    W32THREAD *t = W32GetThread();
    HWND old = t ? t->Active : nullptr;
    WND *w = hwnd ? WndLookup(hwnd) : nullptr;
    if (w && can_touch(w) && WndIsTopLevel(w) && w->Thread == t)
        WndActivate(w, FALSE);
    else if (!hwnd && t && InputForeground && InputForeground->Thread == t)
        InputSetForeground(nullptr);
    UserLeave();
    return old;
}

HWND NTAPI NtUserGetForegroundWindow(void)
{
    UserEnter();
    HWND h = WndHandle(InputForeground);
    UserLeave();
    return h;
}

/* hwnd multiplexers. */

static ULONG text_length(WND *w)
{
    return w->TextLength;
}

ULONG_PTR NTAPI NtUserCallHwnd(HWND hwnd, ULONG routine)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    ULONG_PTR r = 0;
    if (w) {
        switch (routine) {
        case MIME_HWND_GETPARENT:
            /* GetParent: the parent of a child, the owner of a popup. */
            if (w->Style & WS_CHILD)
                r = (ULONG_PTR)WndHandle(w->Parent);
            else if (w->Style & WS_POPUP)
                r = (ULONG_PTR)WndHandle(w->Owner);
            break;
        case MIME_HWND_ISWINDOW:
            r = 1;
            break;
        case MIME_HWND_ISVISIBLE:
            r = WndIsVisible(w);
            break;
        case MIME_HWND_ISENABLED:
            r = !(w->Style & WS_DISABLED);
            break;
        case MIME_HWND_GETDPI:
            r = WndGetDpi(w);
            break;
        case MIME_HWND_SETFOREGROUND:
            if (can_touch(w)) {
                WndActivate(w, FALSE);
                r = 1;
            }
            break;
        case MIME_HWND_GETTEXTLENGTH:
            r = text_length(w);
            break;
        case MIME_HWND_UPDATEWINDOW:
            r = 1;
            break;
        case MIME_HWND_ISICONIC:
            r = (w->Style & WS_MINIMIZE) != 0;
            break;
        case MIME_HWND_ISZOOMED:
            r = (w->Style & WS_MAXIMIZE) != 0;
            break;
        case MIME_HWND_MONITOR: {
            RECT physical = w->WindowRect;
            DpiRectConvert(&physical, w->Awareness, DPI_PHYSICAL);
            LONG index = MonitorFromRectIndex(&physical, TRUE);
            r = (ULONG_PTR)MonitorHandle(index < 0 ? 0 : (ULONG)index);
            break;
        }
        case MIME_HWND_ISUNICODE:
            r = !w->Ansi;
            break;
        case MIME_HWND_GETDPIAWARENESS:
            r = w->Awareness;
            break;
        case MIME_HWND_GETDPIHOSTING:
            r = w->Hosting;
            break;
        case MIME_HWND_PAINTDISPATCHED:
            MsgPaintDispatched(w);
            break;
        case MIME_HWND_ISDIALOG:
            r = (w->Flags & WNDF_DIALOG) != 0;
            break;
        case MIME_HWND_GETCONTROLDPIBEHAVIOR:
            r = w->ControlDpi;
            break;
        case MIME_HWND_ISCHILDDPIMESSAGE:
            r = DpiChildMessageEnabled(w);
            break;
        case MIME_HWND_GETWINDOWDPI:
            r = DpiWindowDpi(w);
            break;
        }
    }
    UserLeave();
    if (routine == MIME_HWND_UPDATEWINDOW && w)
        NtUserRedrawWindow(hwnd, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
    return r;
}

/* Message-only windows share the desktop's backing list, not its public Z order. */
static WND *window_in_band(WND *c, BOOLEAN message_only, BOOLEAN reverse)
{
    while (c && is_message_window(c) != message_only)
        c = reverse ? c->Prev : c->Next;
    return c;
}

static WND *get_window_rel(WND *w, UINT cmd)
{
    switch (cmd) {
    case GW_HWNDFIRST:
        return w->Parent ? window_in_band(w->Parent->FirstChild, is_message_window(w), FALSE) : nullptr;
    case GW_HWNDLAST:
        return w->Parent ? window_in_band(w->Parent->LastChild, is_message_window(w), TRUE) : nullptr;
    case GW_HWNDNEXT:
        return window_in_band(w->Next, is_message_window(w), FALSE);
    case GW_HWNDPREV:
        return window_in_band(w->Prev, is_message_window(w), TRUE);
    case GW_OWNER:
        return w->Owner;
    case GW_CHILD:
        return window_in_band(w->FirstChild, FALSE, FALSE);
    case GW_ENABLEDPOPUP: {
        for (WND *c = g_desktop->FirstChild; c; c = c->Next)
            if (!is_message_window(c) && c->Owner == w && (c->Style & WS_VISIBLE) && !(c->Style & WS_DISABLED) &&
                (c->Style & WS_POPUP))
                return c;
        return nullptr;
    }
    }
    return nullptr;
}

static WND *find_dlg_item(WND *w, UINT_PTR id)
{
    for (WND *c = w->FirstChild; c; c = c->Next)
        if (c->Id == id && !(c->Flags & WNDF_DESTROYING))
            return c;
    return nullptr;
}

/*
 * the points are in the pixels of the calling thread. a point of a window is a distance from its client corner and
 * scales by the awareness, a screen point is placed by the monitor it is on, so it goes through the physical screen.
 */
static void map_points(WND *from, WND *to, POINT *pts, UINT count)
{
    ULONG caller = DpiCurrentAwareness();
    BOOLEAN from_window = from && from != g_desktop, to_window = to && to != g_desktop;
    ULONG from_aw = from_window ? from->Awareness : caller;
    ULONG to_aw = to_window ? to->Awareness : caller;
    for (UINT i = 0; i < count; i++) {
        POINT p = pts[i];
        if (from_window) {
            UINT mdpi = scale_dpi(from, caller);
            p = (POINT){DpiLength(p.x, caller, from_aw, mdpi), DpiLength(p.y, caller, from_aw, mdpi)};
            p.x += from->ClientRect.left;
            p.y += from->ClientRect.top;
        }
        DpiPointConvert(&p, from_aw, to_aw);
        if (to_window) {
            p.x -= to->ClientRect.left;
            p.y -= to->ClientRect.top;
            UINT mdpi = scale_dpi(to, caller);
            p = (POINT){DpiLength(p.x, to_aw, caller, mdpi), DpiLength(p.y, to_aw, caller, mdpi)};
        }
        pts[i] = p;
    }
}

/*
 * like win32kfull's NtUserQueryWindow: what the classes of WINDOWINFOCLASS ask of a window's owner. the process and
 * thread are the creating thread's, the active and focus windows its queue's, and the default ime window and input
 * context are none here. any other class, or a window that does not exist, answers zero.
 */
ULONG_PTR NTAPI NtUserQueryWindow(HWND hwnd, ULONG klass)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    ULONG_PTR r = 0;
    W32THREAD *t = w ? w->Thread : nullptr;
    if (w == g_desktop && InputThreadId) {
        if (klass == 0 || klass == 1)
            r = (ULONG_PTR)InputProcessId;
        else if (klass == 2)
            r = (ULONG_PTR)InputThreadId;
    } else if (t) {
        switch (klass) {
        case 0: /* WindowProcess */
        case 1: /* WindowRealProcess */
            r = (ULONG_PTR)t->Process->Pid;
            break;
        case 2: /* WindowThread */
            r = (ULONG_PTR)t->Tid;
            break;
        case 3: /* WindowActiveWindow */
            r = (ULONG_PTR)t->Active;
            break;
        case 4: /* WindowFocusWindow */
            r = (ULONG_PTR)t->Focus;
            break;
        case 5: /* WindowIsHung */
            r = MsgThreadHung(t);
            break;
        case 7: /* WindowIsForegroundThread */
            r = InputForeground && InputForeground->Thread == t;
            break;
        default:
            break;
        }
    }
    UserLeave();
    return r;
}

ULONG_PTR NTAPI NtUserCallHwndParam(HWND hwnd, ULONG_PTR param, ULONG routine)
{
    if (routine == MIME_HWNDPARAM_PRESENTOPAQUEBITS)
        return (ULONG)PaintPresentOpaqueBits(hwnd, (const MIME_OPAQUE_BITS *)param);
    UserEnter();
    WND *w = WndLookup(hwnd);
    ULONG_PTR r = 0;
    if (!w && !((routine == MIME_HWNDPARAM_MAPPOINTS || routine == MIME_HWNDPARAM_DPICONVERT) && !hwnd))
        goto out;
    switch (routine) {
    case MIME_HWNDPARAM_GETWINDOWPROC:
        if (proc_hidden(w))
            break;
        r = CallProcShown(w->Class, w->Proc, w->Ansi, param != 0);
        break;
    case MIME_HWNDPARAM_GETCLASSPROC:
        r = CallProcShown(w->Class, ClassProc(w->Class, W32GetProcess()), w->Class->Ansi, param != 0);
        break;
    case MIME_HWNDPARAM_GETWINDOWLONG: {
        BOOLEAN ok;
        r = (ULONG_PTR)get_long(w, (int)param, FALSE, &ok);
        break;
    }
    case MIME_HWNDPARAM_GETCLASSDWORD:
    case MIME_HWNDPARAM_GETCLASSLONG: {
        WND_CLASS *c = w->Class;
        if (!c)
            break;
        int index = (int)param;
        switch (index) {
        case GCLP_WNDPROC:
            r = (ULONG_PTR)ClassProc(c, W32GetProcess());
            break;
        case GCLP_HBRBACKGROUND:
            r = (ULONG_PTR)c->Background;
            break;
        case GCLP_HCURSOR:
            r = (ULONG_PTR)c->Cursor;
            break;
        case GCLP_HICON:
            r = (ULONG_PTR)c->Icon;
            break;
        case GCLP_HICONSM:
            r = (ULONG_PTR)c->IconSmall;
            break;
        case GCLP_HMODULE:
            r = (ULONG_PTR)c->Instance;
            break;
        case GCL_STYLE:
            r = c->Style;
            break;
        case GCL_CBWNDEXTRA:
            r = (ULONG_PTR)c->WindowExtra;
            break;
        case GCL_CBCLSEXTRA:
            r = (ULONG_PTR)c->ClassExtra;
            break;
        case GCW_ATOM:
            r = c->Atom;
            break;
        default: {
            SIZE_T width = routine == MIME_HWNDPARAM_GETCLASSDWORD ? sizeof(DWORD) : sizeof(ULONG_PTR);
            if (index >= 0 && c->Extra && (SIZE_T)index + width <= (SIZE_T)c->ClassExtra)
                memcpy(&r, c->Extra + index, width);
            break;
        }
        }
        break;
    }
    case MIME_HWNDPARAM_GETWINDOW:
        r = (ULONG_PTR)WndHandle(get_window_rel(w, (UINT)param));
        break;
    case MIME_HWNDPARAM_DIRECTPROC: {
        MIME_DIRECT_PROC direct;
        WNDPROC proc;
        BOOLEAN ansi;
        if (!NT_SUCCESS(MimeCopyFromUser(&direct, (PVOID)param, sizeof(direct))) ||
            !MsgDirectProc(w, direct.Msg, (direct.Flags & MIME_DIRECT_SEND) != 0, &proc, &ansi))
            break;
        direct.Proc = (ULONG64)(ULONG_PTR)proc;
        direct.Flags = ansi ? MIME_DIRECT_ANSI : 0;
        r = NT_SUCCESS(MimeCopyToUser((PVOID)param, &direct, sizeof(direct)));
        break;
    }
    case MIME_HWNDPARAM_GETWINDOWRECT: {
        RECT rect = w->WindowRect;
        rect_to_caller(w, &rect);
        r = NT_SUCCESS(MimeCopyToUser((PVOID)param, &rect, sizeof(RECT)));
        break;
    }
    case MIME_HWNDPARAM_GETCLIENTRECT: {
        POINT size = {w->ClientRect.right - w->ClientRect.left, w->ClientRect.bottom - w->ClientRect.top};
        size_to_caller(w, &size);
        RECT c = {0, 0, size.x, size.y};
        r = NT_SUCCESS(MimeCopyToUser((PVOID)param, &c, sizeof(RECT)));
        break;
    }
    case MIME_HWNDPARAM_ISCHILD: {
        WND *p = WndLookup((HWND)param);
        WND *c = w;
        r = 0;
        while (p && c && (c->Style & WS_CHILD)) {
            c = c->Parent;
            if (c == p) {
                r = 1;
                break;
            }
        }
        break;
    }
    case MIME_HWNDPARAM_GETDLGITEM:
        r = (ULONG_PTR)WndHandle(find_dlg_item(w, param));
        break;
    case MIME_HWNDPARAM_GETTHREADPROCESSID:
        if (w == g_desktop && InputThreadId) {
            DWORD pid = (DWORD)(ULONG_PTR)InputProcessId;
            if (param)
                MimeCopyToUser((PVOID)param, &pid, sizeof(pid));
            r = (ULONG_PTR)InputThreadId;
        } else if (w->Thread) {
            DWORD pid = (DWORD)(ULONG_PTR)w->Thread->Process->Pid;
            if (param)
                MimeCopyToUser((PVOID)param, &pid, sizeof(pid));
            r = (ULONG_PTR)w->Thread->Tid;
        }
        break;
    case MIME_HWNDPARAM_MAPPOINTS: {
        MIME_MAP_POINTS mp;
        if (!NT_SUCCESS(MimeCopyFromUser(&mp, (PVOID)param, sizeof(mp))) || mp.Count > 4096)
            break;
        WND *to = mp.To ? WndLookup(mp.To) : nullptr;
        POINT local[64];
        POINT *pts = mp.Count <= 64 ? local : W32Alloc(mp.Count * sizeof(POINT));
        if (!pts)
            break;
        if (NT_SUCCESS(MimeCopyFromUser(pts, mp.Points, mp.Count * sizeof(POINT)))) {
            map_points(w, to, pts, mp.Count);
            if (NT_SUCCESS(MimeCopyToUser(mp.Points, pts, mp.Count * sizeof(POINT)))) {
                LONG fx = w && w != g_desktop ? w->ClientRect.left : 0, fy = w && w != g_desktop ? w->ClientRect.top : 0;
                LONG tx = to && to != g_desktop ? to->ClientRect.left : 0, ty = to && to != g_desktop ? to->ClientRect.top : 0;
                r = (ULONG_PTR)MAKELONG((WORD)(fx - tx), (WORD)(fy - ty));
                if (!r)
                    r = 0x80000000u; /* nonzero success marker for a zero offset. */
            }
        }
        if (pts != local)
            W32Free(pts);
        break;
    }
    case MIME_HWNDPARAM_GETWINDOWINFO: {
        WINDOWINFO wi;
        memset(&wi, 0, sizeof(wi));
        wi.cbSize = sizeof(wi);
        wi.rcWindow = w->WindowRect;
        wi.rcClient = w->ClientRect;
        rect_to_caller(w, &wi.rcWindow);
        rect_to_caller(w, &wi.rcClient);
        wi.dwStyle = w->Style;
        wi.dwExStyle = w->ExStyle & 0x7FFFFFFFu;
        wi.dwWindowStatus = InputForeground == w ? 1 /* WS_ACTIVECAPTION */ : 0;
        FRAME_METRICS m;
        FrameGetMetrics(w->Style, w->ExStyle, WndFrameDpi(w), &m);
        wi.cxWindowBorders = (UINT)(wi.rcClient.left - wi.rcWindow.left);
        wi.cyWindowBorders = (UINT)(wi.rcWindow.bottom - wi.rcClient.bottom);
        wi.atomWindowType = w->Class ? w->Class->Atom : 0;
        wi.wCreatorVersion = 0x0400;
        r = NT_SUCCESS(MimeCopyToUser((PVOID)param, &wi, sizeof(wi)));
        break;
    }
    case MIME_HWNDPARAM_GETTITLEBARINFO: {
        TITLEBARINFOEX info;
        if (!NT_SUCCESS(MimeCopyFromUser(&info.cbSize, (PVOID)param, sizeof(info.cbSize))))
            break;
        /* GetTitleBarInfo wants the short structure, WM_GETTITLEBARINFOEX the one with the rectangles. */
        if (info.cbSize != sizeof(TITLEBARINFO) && info.cbSize != sizeof(TITLEBARINFOEX)) {
            W32SetLastError(ERROR_INVALID_PARAMETER);
            break;
        }
        FrameGetTitleBarInfo(w, &info);
        rect_to_caller(w, &info.rcTitleBar);
        for (int i = 0; i < 6; i++)
            if (!RectEmpty(&info.rgrect[i]))
                rect_to_caller(w, &info.rgrect[i]);
        r = NT_SUCCESS(MimeCopyToUser((PVOID)param, &info, info.cbSize));
        break;
    }
    case MIME_HWNDPARAM_SETICON: {
        MIME_SET_ICON si;
        if (!NT_SUCCESS(MimeCopyFromUser(&si, (PVOID)param, sizeof(si))))
            break;
        if (si.Which == ICON_BIG) {
            r = (ULONG_PTR)w->Icon;
            w->Icon = si.Icon;
        } else {
            r = (ULONG_PTR)w->IconSmall;
            w->IconSmall = si.Icon;
        }
        if (FrameHasCaption(w->Style, w->ExStyle)) {
            w->Flags |= WNDF_FRAME_DIRTY;
            wake_paint(w);
        }
        break;
    }
    case MIME_HWNDPARAM_GETICON:
        r = (ULONG_PTR)(param == ICON_BIG ? w->Icon : param == ICON_SMALL ? w->IconSmall
                                                                           : (w->IconSmall ? w->IconSmall : w->Icon));
        break;
    case MIME_HWNDPARAM_SETDIALOGINFO:
        if (param)
            w->Flags |= WNDF_DIALOG;
        else
            w->Flags &= ~WNDF_DIALOG;
        r = 1;
        break;
    case MIME_HWNDPARAM_ADJUSTRECT: {
        MIME_ADJUST_RECT ar;
        if (!NT_SUCCESS(MimeCopyFromUser(&ar, (PVOID)param, sizeof(ar))))
            break;
        FrameAdjustRect(&ar.Rect, ar.Style, ar.ExStyle, ar.Dpi ? ar.Dpi : WndFrameDpi(w));
        if (ar.Menu)
            ar.Rect.top -= MetricsGet(SM_CYMENU, ar.Dpi ? ar.Dpi : WndFrameDpi(w));
        r = NT_SUCCESS(MimeCopyToUser((PVOID)param, &ar, sizeof(ar)));
        break;
    }
    case MIME_HWNDPARAM_CHILDFROMPOINT: {
        POINT pt = {(SHORT)LOWORD(param), (SHORT)HIWORD(param)};
        size_from_caller(w, &pt);
        pt.x += w->ClientRect.left;
        pt.y += w->ClientRect.top;
        WND *c = WndChildFromPoint(w, pt, FALSE);
        r = (ULONG_PTR)WndHandle(c ? c : (RectContains(&w->ClientRect, pt.x, pt.y) ? w : nullptr));
        break;
    }
    case MIME_HWNDPARAM_SETCONTEXTHELPID:
        w->ContextHelpId = (DWORD)param;
        r = 1;
        break;
    case MIME_HWNDPARAM_GETCONTEXTHELPID:
        r = w->ContextHelpId;
        break;
    case MIME_HWNDPARAM_SETWINDOWWORD: {
        ULONG offset = (ULONG)(param >> 16);
        r = (ULONG_PTR)-1;
        if (can_touch(w) && w->Extra && offset + sizeof(WORD) <= w->ExtraSize)
            r = (WORD)set_long(w, (int)offset, (WORD)param, FALSE, sizeof(WORD));
        break;
    }
    case MIME_HWNDPARAM_DPICONVERT: {
        MIME_DPI_CONVERT dc;
        if (!NT_SUCCESS(MimeCopyFromUser(&dc, (PVOID)param, sizeof(dc))))
            break;
        ULONG thread = DpiCurrentAwareness(), own = w ? w->Awareness : thread;
        POINT pt = dc.Point;
        BOOLEAN ok = TRUE;
        switch (dc.Op) {
        case MIME_DPI_WINDOW_TO_PHYSICAL:
            DpiPointConvert(&pt, own, DPI_PHYSICAL);
            break;
        case MIME_DPI_PHYSICAL_TO_WINDOW:
            DpiPointConvert(&pt, DPI_PHYSICAL, own);
            break;
        case MIME_DPI_THREAD_TO_PHYSICAL:
            DpiPointConvert(&pt, thread, own);
            ok = !w || RectContains(&w->WindowRect, pt.x, pt.y);
            DpiPointConvert(&pt, own, DPI_PHYSICAL);
            break;
        case MIME_DPI_PHYSICAL_TO_THREAD:
            DpiPointConvert(&pt, DPI_PHYSICAL, own);
            ok = !w || RectContains(&w->WindowRect, pt.x, pt.y);
            break;
        default:
            ok = FALSE;
        }
        dc.Point = pt;
        r = ok && NT_SUCCESS(MimeCopyToUser((PVOID)param, &dc, sizeof(dc)));
        break;
    }
    case MIME_HWNDPARAM_PREPAREOPAQUE:
    case MIME_HWNDPARAM_PRESENTOPAQUE:
        r = PaintPresentOpaque(w, (MIME_OPAQUE_PRESENT *)param, routine == MIME_HWNDPARAM_PREPAREOPAQUE);
        break;
    case MIME_HWNDPARAM_QUERY_PRESENTLAYER:
        if (!w->Thread || w->Thread->Process != W32GetProcess())
            break;
        [[fallthrough]];
    case MIME_HWNDPARAM_PRESENTLAYER: {
        MIME_PRESENT_LAYER layer;
        ScreenLayer(w, &layer);
        r = NT_SUCCESS(MimeCopyToUser((PVOID)param, &layer, sizeof(layer)));
        if (r && routine == MIME_HWNDPARAM_PRESENTLAYER)
            w->Flags |= WNDF_PRESENTS;
        break;
    }
    case MIME_HWNDPARAM_ENABLENCDPI:
        /* a per monitor window scales its frame itself from now on, a per monitor v2 one always did. */
        if (!w->Thread || w->Thread->Process != W32GetProcess()) {
            W32SetLastError(ERROR_ACCESS_DENIED);
        } else if (WndIsTopLevel(w) && w->Awareness >= DPI_AWARE_PER_MONITOR) {
            if (w->Awareness == DPI_AWARE_PER_MONITOR && !(w->Flags & WNDF_NCDPI)) {
                w->Flags |= WNDF_NCDPI;
                /* the frame of a window that is still being created is calculated after its creation. */
                if (w->Flags & WNDF_SENT_CREATE)
                    WndSetPos(w, nullptr, 0, 0, 0, 0,
                              SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
            }
            r = 1;
        }
        break;
    case MIME_HWNDPARAM_CONTROLDPIBEHAVIOR:
        /* only a window of the program can be changed. */
        if (w->Thread && w->Thread->Process == W32GetProcess()) {
            UCHAR mask = (UCHAR)(param & 3);
            w->ControlDpi = (UCHAR)(((param >> 8) & mask) | (w->ControlDpi & ~mask));
            r = 1;
        } else {
            W32SetLastError(ERROR_ACCESS_DENIED);
        }
        break;
    case MIME_HWNDPARAM_DPICHILDREN:
        /* only a per monitor top level window decides, the v2 ones always tell their children. */
        if (WndIsTopLevel(w) && w->Awareness == DPI_AWARE_PER_MONITOR) {
            if (param)
                w->Flags |= WNDF_DPI_CHILDREN;
            else
                w->Flags &= ~WNDF_DPI_CHILDREN;
            r = 1;
        }
        break;
    case MIME_HWNDPARAM_SETTOUCH:
        w->TouchFlags = (ULONG)param;
        r = 1;
        break;
    case MIME_HWNDPARAM_SETAFFINITY:
        w->DisplayAffinity = (ULONG)param;
        ScreenSerial++;
        r = 1;
        break;
    case MIME_HWNDPARAM_GETAFFINITY:
        r = w->DisplayAffinity;
        break;
    case MIME_HWNDPARAM_MENUBAR:
        r = MenuBarCall(w, (PVOID)param);
        break;
    case MIME_HWNDPARAM_GETCLASSWORD: {
        /* the atom, or a whole word within the extra bytes. */
        WND_CLASS *c = w->Class;
        int index = (int)param;
        if (!c)
            break;
        if (index == GCW_ATOM) {
            r = c->Atom;
        } else if (index >= 0 && c->Extra && (SIZE_T)index + 2 <= (SIZE_T)c->ClassExtra) {
            USHORT word;
            memcpy(&word, c->Extra + index, sizeof(word));
            r = word;
        } else {
            W32SetLastError(ERROR_INVALID_INDEX);
        }
        break;
    }
    case MIME_HWNDPARAM_SYSTIMER: {
        MIME_SYS_TIMER st;
        if (!NT_SUCCESS(MimeCopyFromUser(&st, (PVOID)param, sizeof(st))))
            break;
        W32THREAD *t = W32GetThread();
        r = st.Elapse ? TimerSet(t, hwnd, st.Id, st.Elapse, nullptr, TRUE) : TimerKill(t, hwnd, st.Id, TRUE);
        break;
    }
    case MIME_HWNDPARAM_ENABLECLOSE: {
        ULONG old = w->Flags;
        if (param)
            w->Flags &= ~WNDF_NOCLOSE;
        else
            w->Flags |= WNDF_NOCLOSE;
        if (old != w->Flags && FrameHasCaption(w->Style, w->ExStyle)) {
            w->Flags |= WNDF_FRAME_DIRTY;
            wake_paint(w);
        }
        r = (old & WNDF_NOCLOSE) ? 0 : 1;
        break;
    }
    }
out:
    UserLeave();
    return r;
}

BOOL NTAPI NtUserIsTouchWindow(HWND hwnd, PULONG user_flags)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    ULONG flags = w ? w->TouchFlags : 0;
    UserLeave();
    if (!w)
        W32SetLastError(ERROR_INVALID_WINDOW_HANDLE);
    /* the flags are only given for a window that takes touches. */
    if (user_flags && (flags & MIME_TOUCH_REGISTERED)) {
        ULONG out = flags & ~MIME_TOUCH_REGISTERED;
        MimeCopyToUser(user_flags, &out, sizeof(out));
    }
    return (flags & MIME_TOUCH_REGISTERED) != 0;
}

/* RegisterTouchWindow and UnregisterTouchWindow of user32, on a window of the calling thread. */
BOOL NTAPI NtUserModifyWindowTouchCapability(HWND hwnd, ULONG flags, BOOL enable)
{
    BOOL ok = FALSE;
    UserEnter();
    WND *w = WndLookup(hwnd);
    if (!w)
        W32SetLastError(ERROR_INVALID_WINDOW_HANDLE);
    else if (flags & ~(TWF_FINETOUCH | TWF_WANTPALM))
        W32SetLastError(ERROR_INVALID_FLAGS);
    else if (w->Thread != W32GetThread())
        W32SetLastError(ERROR_ACCESS_DENIED);
    else {
        w->TouchFlags = enable ? flags | MIME_TOUCH_REGISTERED : 0;
        ok = TRUE;
    }
    UserLeave();
    return ok;
}

BOOL NTAPI NtUserShowOwnedPopups(HWND hwnd, BOOL show)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    if (w)
        WndShowOwned(w, show ? SW_PARENTOPENING : SW_PARENTCLOSING);
    else
        W32SetLastError(ERROR_INVALID_WINDOW_HANDLE);
    UserLeave();
    return w != nullptr;
}

BOOL NTAPI NtUserForceWindowToDpiForTest(HWND hwnd, UINT dpi)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    BOOL r = w && can_touch(w) && WndForceDpi(w, dpi);
    UserLeave();
    return r;
}

BOOL NTAPI NtUserDeferWindowDpiChanges(HWND hwnd)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    BOOL r = w && WndDeferDpiChanges(w);
    UserLeave();
    return r;
}

BOOL NTAPI NtUserRestoreWindowDpiChanges(HWND hwnd)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    BOOL r = w && WndRestoreDpiChanges(w);
    UserLeave();
    return r;
}

/* the window decides its dpi in a later Windows, here nothing can be set. */
BOOL NTAPI NtUserSetDpiForWindow(HWND hwnd, UINT dpi)
{
    (void)dpi;
    UserEnter();
    WND *w = WndLookup(hwnd);
    if (!w)
        W32SetLastError(ERROR_INVALID_WINDOW_HANDLE);
    else
        W32SetLastError(ERROR_NOT_SUPPORTED);
    UserLeave();
    return FALSE;
}

/* a per monitor top level window decides whether its children hear of the dpi, and the frame follows. */
BOOL NTAPI NtUserEnableChildWindowDpiMessage(HWND hwnd, BOOL enable)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    BOOL r = FALSE;
    if (w && can_touch(w) && WndIsTopLevel(w) && w->Awareness >= DPI_AWARE_PER_MONITOR) {
        if (enable)
            w->Flags |= WNDF_DPI_CHILDREN | WNDF_NCDPI;
        else
            w->Flags &= ~(WNDF_DPI_CHILDREN | WNDF_NCDPI);
        WndSetPos(w, nullptr, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        r = TRUE;
    }
    UserLeave();
    return r;
}

BOOL NTAPI NtUserIsChildWindowDpiMessageEnabled(HWND hwnd)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    BOOL r = w && DpiChildMessageEnabled(w);
    UserLeave();
    return r;
}

BOOL NTAPI NtUserIsWindowBroadcastingDpiToChildren(HWND hwnd)
{
    UserEnter();
    WND *w = WndLookup(hwnd);
    BOOL r = w && WndIsTopLevel(w) && WndBroadcastsDpi(w);
    UserLeave();
    return r;
}

/* _GetProcessDefaultLayout and _SetProcessDefaultLayout: the three low bits are kept, another one is refused. */
BOOL NTAPI NtUserGetProcessDefaultLayout(DWORD *user_layout)
{
    UserEnter();
    W32PROCESS *p = W32GetProcess();
    DWORD layout = p ? p->Layout : 0;
    BOOL ok = user_layout && NT_SUCCESS(MimeCopyToUser(user_layout, &layout, sizeof(layout)));
    if (!ok)
        W32SetLastError(ERROR_NOACCESS);
    UserLeave();
    return ok;
}

BOOL NTAPI NtUserSetProcessDefaultLayout(DWORD layout)
{
    UserEnter();
    W32PROCESS *p = W32GetProcess();
    BOOL ok = p && !(layout & ~7u);
    if (ok)
        p->Layout = layout;
    else
        W32SetLastError(ERROR_INVALID_PARAMETER);
    UserLeave();
    return ok;
}
