/*
 * host monitors use device pixels in a virtual screen with the primary at 0, 0. DPI is 96 times the scale. programs
 * see MonitorHandle handles and display devices; DPI-aware programs get per-monitor DPI. a window belongs to the
 * monitor it overlaps most.
 */
#include "win32k.h"

_Static_assert(MIME_USER_MAX_MONITORS == MIME_MAX_MONITORS, "the monitors user mode can ask for");

static MIME_MONITOR_INFO g_monitors[MIME_MAX_MONITORS];
static ULONG g_count;
static MimeMonitor *g_page;
static BOOLEAN g_changed;
static ULONG g_generation;
static ULONG g_mm[MIME_MAX_MONITORS][2]; /* the size of each in millimetres, 0 when the host does not know it. */

/* \\.\DISPLAYn of a monitor, n counting from 1. */
static void device_name(ULONG index, WCHAR name[32])
{
    static const WCHAR prefix[] = L"\\\\.\\DISPLAY";
    memcpy(name, prefix, sizeof(prefix));
    ULONG n = index + 1, digits = 0;
    WCHAR text[12];
    do {
        text[digits++] = (WCHAR)(L'0' + n % 10);
        n /= 10;
    } while (n);
    ULONG at = RTL_NUMBER_OF(prefix) - 1;
    while (digits)
        name[at++] = text[--digits];
    name[at] = 0;
}

/* the primary monitor matches boot information; an application display mode overrides its size. */
static void primary(MIME_MONITOR_INFO *m)
{
    m->Rect = (RECT){0, 0, W32Display.Width, W32Display.Height};
    m->Work = W32Display.Work;
    m->Flags |= MONITORINFOF_PRIMARY;
    if (!m->Dpi)
        m->Dpi = W32Display.Dpi ? W32Display.Dpi : 96;
    m->RefreshHz = W32Display.RefreshHz;
}

void MonitorsRefresh(void)
{
    MIME_MONITOR_INFO before[MIME_MAX_MONITORS];
    ULONG before_count = g_count;
    memcpy(before, g_monitors, sizeof(before));
    ULONG count = 0;
    if (!g_page)
        g_page = MmAllocateContiguousPages(4096);
    if (g_page) {
        ULONG64 value = 0;
        memset(g_page, 0, MIME_MAX_MONITORS * sizeof(MimeMonitor));
        if (HalMimeHypercall(MIME_HC_MONITORS, (ULONG64)MmGetPhysicalAddress(g_page).QuadPart, MIME_MAX_MONITORS, 0, 0,
                             0, 0, &value) == MIME_HC_STATUS_OK &&
            value > 0 && value <= MIME_MAX_MONITORS)
            count = (ULONG)value;
    }
    memset(g_monitors, 0, sizeof(g_monitors));
    memset(g_mm, 0, sizeof(g_mm));
    for (ULONG i = 0; i < count; i++) {
        const MimeMonitor *h = &g_page[i];
        MIME_MONITOR_INFO *m = &g_monitors[i];
        g_mm[i][0] = h->width_mm;
        g_mm[i][1] = h->height_mm;
        m->Flags = (h->flags & MIME_MONITOR_PRIMARY) ? MONITORINFOF_PRIMARY : 0;
        if (h->flags & MIME_MONITOR_HDR)
            m->Flags |= MIME_MONITORINFOF_HDR;
        _Static_assert(sizeof(m->Color) == sizeof(h->color), "the color of a monitor");
        memcpy(&m->Color, &h->color, sizeof(m->Color));
        m->Dpi = h->dpi;
        m->RefreshHz = h->refresh_hz;
        m->Rect = (RECT){h->rect.left, h->rect.top, h->rect.right, h->rect.bottom};
        m->Work = (RECT){h->work.left, h->work.top, h->work.right, h->work.bottom};
        for (ULONG c = 0; c < 31 && h->name[c]; c++)
            m->Name[c] = h->name[c];
        device_name(i, m->Device);
    }
    /* a host that knows one display only. */
    if (!count)
        count = 1;
    g_count = count;
    device_name(0, g_monitors[0].Device);
    primary(&g_monitors[0]);
    if (before_count != g_count || memcmp(before, g_monitors, sizeof(before))) {
        g_changed = TRUE;
        g_generation++;
    }
}

/* counts the changes of the monitors, so what was worked out from them can be kept. */
ULONG MonitorGeneration(void)
{
    return g_generation;
}

BOOLEAN MonitorsTakeChanged(void)
{
    BOOLEAN changed = g_changed;
    g_changed = FALSE;
    return changed;
}

ULONG MonitorCount(void)
{
    if (!g_count)
        MonitorsRefresh();
    return g_count;
}

/* the primary monitor follows the display mode. */
BOOLEAN MonitorGet(ULONG index, MIME_MONITOR_INFO *out)
{
    if (index >= MonitorCount())
        return FALSE;
    *out = g_monitors[index];
    if (index == 0)
        primary(out);
    return TRUE;
}

static LONG64 overlap(const RECT *a, const RECT *b)
{
    LONG w = W32Min(a->right, b->right) - W32Max(a->left, b->left);
    LONG h = W32Min(a->bottom, b->bottom) - W32Max(a->top, b->top);
    return w > 0 && h > 0 ? (LONG64)w * h : 0;
}

static LONG64 distance(const RECT *r, const RECT *m)
{
    LONG dx = r->right <= m->left ? m->left - r->right : r->left >= m->right ? r->left - m->right + 1 : 0;
    LONG dy = r->bottom <= m->top ? m->top - r->bottom : r->top >= m->bottom ? r->top - m->bottom + 1 : 0;
    return (LONG64)dx * dx + (LONG64)dy * dy;
}

/* choose the largest overlap, or the nearest monitor if there is none. a point belongs to its containing monitor. */
LONG MonitorFromRectIndex(const RECT *rect, BOOLEAN nearest)
{
    MIME_MONITOR_INFO m;
    LONG best = -1;
    LONG64 best_area = 0;
    for (ULONG i = 0; MonitorGet(i, &m); i++) {
        LONG64 area = overlap(rect, &m.Rect);
        if (rect->left == rect->right && rect->top == rect->bottom && rect->left >= m.Rect.left &&
            rect->left < m.Rect.right && rect->top >= m.Rect.top && rect->top < m.Rect.bottom)
            area = 1;
        if (area > best_area) {
            best_area = area;
            best = (LONG)i;
        }
    }
    if (best >= 0 || !nearest)
        return best;
    LONG64 best_distance = -1;
    for (ULONG i = 0; MonitorGet(i, &m); i++) {
        LONG64 d = distance(rect, &m.Rect);
        if (best_distance < 0 || d < best_distance) {
            best_distance = d;
            best = (LONG)i;
        }
    }
    return best;
}

RECT MonitorWorkOfRect(const RECT *rect)
{
    MIME_MONITOR_INFO m;
    LONG index = MonitorFromRectIndex(rect, TRUE);
    if (index < 0 || !MonitorGet((ULONG)index, &m))
        return W32Display.Work;
    return m.Work;
}

UINT MonitorDpiOfRect(const RECT *rect)
{
    MIME_MONITOR_INFO m;
    LONG index = MonitorFromRectIndex(rect, TRUE);
    if (index < 0 || !MonitorGet((ULONG)index, &m))
        return W32SystemDpi();
    return m.Dpi ? m.Dpi : 96;
}

RECT MonitorVirtualScreen(void)
{
    MIME_MONITOR_INFO m;
    RECT all = {0, 0, W32Display.Width, W32Display.Height};
    for (ULONG i = 1; MonitorGet(i, &m); i++) {
        all.left = W32Min(all.left, m.Rect.left);
        all.top = W32Min(all.top, m.Rect.top);
        all.right = W32Max(all.right, m.Rect.right);
        all.bottom = W32Max(all.bottom, m.Rect.bottom);
    }
    return all;
}

BOOLEAN MonitorCoveredBy(const RECT *rect)
{
    MIME_MONITOR_INFO m;
    for (ULONG i = 0; MonitorGet(i, &m); i++)
        if (rect->left <= m.Rect.left && rect->top <= m.Rect.top && rect->right >= m.Rect.right &&
            rect->bottom >= m.Rect.bottom)
            return TRUE;
    return FALSE;
}

/* returns the monitor index for a device name, or -1. */
LONG MonitorFromDeviceName(PCWSTR name)
{
    for (ULONG i = 0; i < MonitorCount(); i++) {
        WCHAR device[32];
        device_name(i, device);
        if (!_wcsicmp(name, device))
            return (LONG)i;
    }
    return -1;
}

HMONITOR MonitorHandle(ULONG index)
{
    return (HMONITOR)(ULONG_PTR)(0x00010001 + index);
}

LONG MonitorIndexOfHandle(HMONITOR monitor)
{
    ULONG_PTR h = (ULONG_PTR)monitor;
    if (h < 0x00010001 || h - 0x00010001 >= MonitorCount())
        return -1;
    return (LONG)(h - 0x00010001);
}

/*
 * the size the edid of a monitor tells, as monitor_edid of ntos/cm/boot.c writes it: centimetres in the basic block,
 * 34 by 19 when the host does not know them, and millimetres in the detailed timing, which are the centimetres when
 * it does not either.
 */
void MonitorEdidSize(ULONG index, ULONG mm[2], ULONG cm[2])
{
    const MimeBootInfo *boot = HalMimeGetBootInfo();
    if (index == 0 && boot && boot->monitor_edid_size >= 128) {
        const UCHAR *edid = boot->monitor_edid;
        ULONG edid_cm[2] = {edid[21], edid[22]};
        ULONG edid_mm[2] = {
            (ULONG)edid[66] | (((ULONG)edid[68] >> 4) << 8),
            (ULONG)edid[67] | (((ULONG)edid[68] & 0x0Fu) << 8),
        };
        if (edid_cm[0] && edid_cm[1]) {
            cm[0] = edid_cm[0];
            cm[1] = edid_cm[1];
            mm[0] = edid_mm[0] ? edid_mm[0] : cm[0] * 10;
            mm[1] = edid_mm[1] ? edid_mm[1] : cm[1] * 10;
            return;
        }
    }
    static const ULONG unknown[2] = {34, 19};
    for (ULONG i = 0; i < 2; i++) {
        ULONG host = index < MonitorCount() ? g_mm[index][i] : 0;
        cm[i] = host / 10 ? host / 10 : unknown[i];
        mm[i] = host ? host : cm[i] * 10;
    }
}

/* NtUserCallTwoParam's monitor requests. */
ULONG_PTR MonitorCall(ULONG_PTR param1, ULONG_PTR param2, ULONG routine)
{
    MIME_MONITOR_INFO list[MIME_MAX_MONITORS];
    MIME_MONITOR_INFO m;
    ULONG count = MonitorCount();
    switch (routine) {
    case MIME_TWOPARAM_GETMONITORINFO: {
        LONG index = MonitorIndexOfHandle((HMONITOR)param1);
        MONITORINFOEXW mi;
        if (index < 0 || !MonitorGet((ULONG)index, &m))
            return 0;
        if (!NT_SUCCESS(MimeCopyFromUser(&mi.cbSize, (PVOID)param2, sizeof(DWORD))))
            return 0;
        if (mi.cbSize != sizeof(MONITORINFO) && mi.cbSize != sizeof(MONITORINFOEXW))
            return 0;
        mi.rcMonitor = m.Rect;
        mi.rcWork = m.Work;
        DpiRectConvert(&mi.rcMonitor, DPI_PHYSICAL, DpiCurrentAwareness());
        DpiRectConvert(&mi.rcWork, DPI_PHYSICAL, DpiCurrentAwareness());
        mi.dwFlags = m.Flags & MONITORINFOF_PRIMARY;
        memcpy(mi.szDevice, m.Device, sizeof(mi.szDevice));
        return NT_SUCCESS(MimeCopyToUser((PVOID)param2, &mi, mi.cbSize));
    }
    case MIME_TWOPARAM_GETMONITORS:
        if (count > param2)
            count = (ULONG)param2;
        for (ULONG i = 0; i < count; i++) {
            MonitorGet(i, &list[i]);
            DpiRectConvert(&list[i].Rect, DPI_PHYSICAL, DpiCurrentAwareness());
            DpiRectConvert(&list[i].Work, DPI_PHYSICAL, DpiCurrentAwareness());
        }
        if (count && !NT_SUCCESS(MimeCopyToUser((PVOID)param1, list, count * sizeof(list[0]))))
            return 0;
        return count;
    }
    return 0;
}

/* ------------------------------------------------------------------ services of user32 */

/* MONITOR_DPI_TYPE of shellscalingapi.h. */
enum { MDT_EFFECTIVE_DPI = 0, MDT_ANGULAR_DPI = 1, MDT_RAW_DPI = 2 };

/* the name of the display of a monitor, at most 32 characters with the terminator. */
BOOL NTAPI NtUserGetHDevName(HMONITOR monitor, PWSTR user_name)
{
    UserEnter();
    LONG index = MonitorIndexOfHandle(monitor);
    MIME_MONITOR_INFO m;
    BOOLEAN found = index >= 0 && MonitorGet((ULONG)index, &m);
    UserLeave();
    if (!found) {
        W32SetLastError(ERROR_INVALID_MONITOR_HANDLE);
        return FALSE;
    }
    m.Device[RTL_NUMBER_OF(m.Device) - 1] = 0;
    SIZE_T bytes = (wcslen(m.Device) + 1) * sizeof(WCHAR);
    if (!NT_SUCCESS(MimeCopyToUser(user_name, m.Device, bytes))) {
        W32SetLastError(ERROR_NOACCESS);
        return FALSE;
    }
    return TRUE;
}

/*
 * NtUserGetDpiForMonitor. the effective dpi is the monitor's for a per monitor aware thread, the system's for a
 * system aware one and 96 for the others. the raw and the angular dpi come from the size in the edid, and are scaled
 * to what the thread sees unless it is per monitor aware.
 */
BOOL NTAPI NtUserGetDpiForMonitor(HMONITOR monitor, ULONG type, UINT *user_x, UINT *user_y)
{
    UserEnter();
    LONG index = MonitorIndexOfHandle(monitor);
    MIME_MONITOR_INFO m;
    ULONG mm[2], cm[2];
    BOOLEAN found = index >= 0 && MonitorGet((ULONG)index, &m);
    if (found)
        MonitorEdidSize((ULONG)index, mm, cm);
    ULONG awareness = DpiCurrentAwareness();
    UINT own = W32SystemDpi();
    UserLeave();
    if (!found) {
        W32SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    UINT dpi = m.Dpi ? m.Dpi : 96;
    UINT seen = awareness >= DPI_AWARE_PER_MONITOR ? dpi : awareness == DPI_AWARE_SYSTEM ? own : 96;
    LONG64 size[2] = {m.Rect.right - m.Rect.left, m.Rect.bottom - m.Rect.top};
    UINT out[2] = {seen, seen};
    for (ULONG i = 0; i < 2; i++) {
        if (type == MDT_RAW_DPI)
            out[i] = (UINT)(size[i] * 254 / ((LONG64)mm[i] * 10));
        else if (type == MDT_ANGULAR_DPI)
            out[i] = (UINT)W32MulDiv((LONG)((size[i] * 254 + cm[i] * 50) / (cm[i] * 100)), 96, 100);
        if (type != MDT_EFFECTIVE_DPI && awareness < DPI_AWARE_PER_MONITOR)
            out[i] = (UINT)W32MulDiv((LONG)out[i], (LONG)seen, (LONG)dpi);
    }
    if (!NT_SUCCESS(MimeCopyToUser(user_x, &out[0], sizeof(UINT))) ||
        !NT_SUCCESS(MimeCopyToUser(user_y, &out[1], sizeof(UINT)))) {
        W32SetLastError(ERROR_INVALID_ADDRESS);
        return FALSE;
    }
    return TRUE;
}
