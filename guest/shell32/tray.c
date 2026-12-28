/*
 * the notification area and app bars.
 *
 * mime has no taskbar. win32k keeps the notification icons and shows them in the host desktop's notification area when
 * there is one, balloons as desktop notifications, and sends clicks back to the window. app bar queries describe the
 * edge the host reserves outside the work area, where the taskbar would be.
 */
#include "shell32_private.h"
#include <mime/ntuser.h>

/* icons stay until deleted or until their window is gone. */
#define MAX_ICONS 256

typedef struct _TRAY_ICON {
    BOOL Used;
    HWND Window;
    UINT Id;
    GUID Guid;
    BOOL HasGuid;
    UINT Callback;
    HICON Icon;
    WCHAR Tip[128];
    DWORD State;
    UINT Version;
} TRAY_ICON;

static SRWLOCK g_icon_lock = SRWLOCK_INIT;
static TRAY_ICON g_icons[MAX_ICONS];

/* the original structure size, with a 64 character tip. */
#define V1_SIZE (offsetof(NOTIFYICONDATAW, szTip) + 64 * sizeof(WCHAR))
/* V2 adds state, version and balloon text, V3 the GUID, V4 the balloon icon. */
#define V2_SIZE offsetof(NOTIFYICONDATAW, guidItem)
#define V3_SIZE offsetof(NOTIFYICONDATAW, hBalloonIcon)
#define V4_SIZE sizeof(NOTIFYICONDATAW)

static TRAY_ICON *find_icon(HWND window, UINT id, const GUID *guid)
{
    for (int i = 0; i < MAX_ICONS; i++) {
        TRAY_ICON *icon = &g_icons[i];
        if (!icon->Used)
            continue;
        /* an icon dies with its window. */
        if (!IsWindow(icon->Window)) {
            memset(icon, 0, sizeof(*icon));
            continue;
        }
        if (guid ? icon->HasGuid && IsEqualGUID(&icon->Guid, guid) : !icon->HasGuid && icon->Window == window && icon->Id == id)
            return icon;
    }
    return nullptr;
}

static void apply_icon(TRAY_ICON *icon, const NOTIFYICONDATAW *data, SIZE_T size, UINT flags)
{
    if (flags & NIF_MESSAGE)
        icon->Callback = data->uCallbackMessage;
    if (flags & NIF_ICON)
        icon->Icon = data->hIcon;
    if (flags & NIF_TIP) {
        SIZE_T chars = size >= V2_SIZE ? 128 : 64;
        SIZE_T n = 0;
        while (n + 1 < chars && data->szTip[n]) {
            icon->Tip[n] = data->szTip[n];
            n++;
        }
        icon->Tip[n] = 0;
    }
    if (flags & NIF_STATE)
        icon->State = (icon->State & ~data->dwStateMask) | (data->dwState & data->dwStateMask);
}

#define H32(h) ((ULONG)(ULONG_PTR)(h))

/* only the fields the program's structure size covers are passed on. */
static void mirror(UINT op, const TRAY_ICON *icon, const NOTIFYICONDATAW *data, SIZE_T size, UINT flags)
{
    MIME_TRAY_REQUEST r;
    memset(&r, 0, sizeof(r));
    r.Window = H32(icon->Window);
    r.Key = (ULONG)(icon - g_icons) + 1;
    r.Id = icon->Id;
    r.Callback = icon->Callback;
    r.Icon = H32(icon->Icon);
    r.State = icon->State;
    r.Version = icon->Version;
    if (data) {
        r.Flags = flags;
        if (flags & NIF_TIP) {
            SIZE_T chars = size >= V2_SIZE ? 128 : 64;
            for (SIZE_T n = 0; n < chars && n + 1 < RTL_NUMBER_OF(r.Tip) && data->szTip[n]; n++)
                r.Tip[n] = data->szTip[n];
        }
        if ((flags & NIF_INFO) && size >= V2_SIZE) {
            for (SIZE_T n = 0; n + 1 < RTL_NUMBER_OF(r.Info) && data->szInfo[n]; n++)
                r.Info[n] = data->szInfo[n];
            for (SIZE_T n = 0; n + 1 < RTL_NUMBER_OF(r.InfoTitle) && data->szInfoTitle[n]; n++)
                r.InfoTitle[n] = data->szInfoTitle[n];
            r.InfoFlags = data->dwInfoFlags;
            r.Timeout = data->uTimeout;
            if (size >= V4_SIZE)
                r.BalloonIcon = H32(data->hBalloonIcon);
        }
    }
    NtUserMimeTray(op, (PUCHAR)&r, sizeof(r));
}

/* windows answers FALSE when the taskbar is not running, which never happens here. */
SHSTDAPI BOOL WINAPI Shell_NotifyIconW(DWORD message, PNOTIFYICONDATAW data)
{
    SetLastError(ERROR_SUCCESS);
    DWORD size = data ? data->cbSize : 0;
    if (size < V1_SIZE || (message == NIM_SETVERSION && size < V2_SIZE)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    /* use the same set of available fields for lookup, local updates and the host request. */
    UINT allowed = 0x1FF;
    if (size < V2_SIZE)
        allowed = 0x07;
    else if (size < V3_SIZE)
        allowed = 0x1F;
    else if (size < V4_SIZE)
        allowed = 0x3F;
    UINT flags = data->uFlags & allowed;
    BOOL ok = FALSE;
    DWORD error = ERROR_SUCCESS;
    const GUID *guid = (flags & NIF_GUID) ? &data->guidItem : nullptr;
    AcquireSRWLockExclusive(&g_icon_lock);
    TRAY_ICON *icon = find_icon(data->hWnd, data->uID, guid);
    switch (message) {
    case NIM_ADD: {
        if (!IsWindow(data->hWnd)) {
            error = ERROR_INVALID_WINDOW_HANDLE;
            break;
        }
        if (icon) {
            error = ERROR_ALREADY_EXISTS;
            break;
        }
        for (int i = 0; i < MAX_ICONS && !icon; i++)
            if (!g_icons[i].Used)
                icon = &g_icons[i];
        if (!icon) {
            error = ERROR_NOT_ENOUGH_MEMORY;
            break;
        }
        memset(icon, 0, sizeof(*icon));
        icon->Used = TRUE;
        icon->Window = data->hWnd;
        icon->Id = data->uID;
        if (guid) {
            icon->Guid = *guid;
            icon->HasGuid = TRUE;
        }
        apply_icon(icon, data, size, flags);
        mirror(MIME_TRAYOP_ADD, icon, data, size, flags);
        ok = TRUE;
        break;
    }
    case NIM_MODIFY:
        if (!icon) {
            error = ERROR_NOT_FOUND;
            break;
        }
        apply_icon(icon, data, size, flags);
        mirror(MIME_TRAYOP_MODIFY, icon, data, size, flags);
        ok = TRUE;
        break;
    case NIM_DELETE:
        if (!icon) {
            error = ERROR_NOT_FOUND;
            break;
        }
        mirror(MIME_TRAYOP_DELETE, icon, nullptr, 0, 0);
        memset(icon, 0, sizeof(*icon));
        ok = TRUE;
        break;
    case NIM_SETFOCUS:
        ok = icon != nullptr;
        if (!ok)
            error = ERROR_NOT_FOUND;
        break;
    case NIM_SETVERSION:
        if (!icon) {
            error = ERROR_NOT_FOUND;
        } else if (data->uVersion > NOTIFYICON_VERSION_4) {
            error = ERROR_INVALID_PARAMETER;
        } else {
            icon->Version = data->uVersion;
            mirror(MIME_TRAYOP_MODIFY, icon, nullptr, 0, 0);
            ok = TRUE;
        }
        break;
    default:
        error = ERROR_INVALID_PARAMETER;
    }
    ReleaseSRWLockExclusive(&g_icon_lock);
    if (error)
        SetLastError(error);
    return ok;
}

/* the end of the taskbar strip when the display reserves one. */
static BOOL tray_corner(RECT *rect);

SHSTDAPI HRESULT WINAPI Shell_NotifyIconGetRect(const NOTIFYICONIDENTIFIER *identifier, RECT *rect)
{
    if (!identifier || !rect || identifier->cbSize != sizeof(*identifier))
        return E_INVALIDARG;
    memset(rect, 0, sizeof(*rect));
    AcquireSRWLockExclusive(&g_icon_lock);
    TRAY_ICON *icon = find_icon(identifier->hWnd, identifier->uID, IsEqualGUID(&identifier->guidItem, &GUID_NULL) ? nullptr : &identifier->guidItem);
    BOOL visible = icon && !(icon->State & NIS_HIDDEN);
    BOOL anchored = FALSE;
    if (visible) {
        MIME_TRAY_REQUEST r = {.Key = (ULONG)(icon - g_icons) + 1};
        anchored = NtUserMimeTray(MIME_TRAYOP_GET_RECT, (PUCHAR)&r, sizeof(r)) != 0;
        if (anchored)
            memcpy(rect, &r, sizeof(*rect));
    }
    ReleaseSRWLockExclusive(&g_icon_lock);
    if (!visible)
        return E_FAIL;
    if (anchored)
        return S_OK;
    return tray_corner(rect) ? S_OK : E_FAIL;
}

/* the strip of the primary monitor outside its work area stands in for the taskbar. */
static BOOL taskbar_position(UINT *edge, RECT *rect)
{
    POINT origin = {0, 0};
    MONITORINFO info = {sizeof(info)};
    if (!GetMonitorInfoW(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &info))
        return FALSE;
    RECT m = info.rcMonitor, w = info.rcWork;
    *rect = m;
    if (w.bottom < m.bottom) {
        *edge = ABE_BOTTOM;
        rect->top = w.bottom;
    } else if (w.top > m.top) {
        *edge = ABE_TOP;
        rect->bottom = w.top;
    } else if (w.left > m.left) {
        *edge = ABE_LEFT;
        rect->right = w.left;
    } else if (w.right < m.right) {
        *edge = ABE_RIGHT;
        rect->left = w.right;
    } else {
        return FALSE;
    }
    return TRUE;
}

static BOOL tray_corner(RECT *rect)
{
    UINT edge;
    RECT strip;
    const int size = 16;
    if (taskbar_position(&edge, &strip)) {
        if (edge == ABE_BOTTOM || edge == ABE_TOP) {
            rect->right = strip.right - 4;
            rect->left = rect->right - size;
            rect->top = (strip.top + strip.bottom - size) / 2;
        } else {
            rect->bottom = strip.bottom - 4;
            rect->top = rect->bottom - size;
            rect->left = (strip.left + strip.right - size) / 2;
        }
    } else {
        POINT origin = {0, 0};
        MONITORINFO info = {sizeof(info)};
        if (!GetMonitorInfoW(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &info))
            return FALSE;
        rect->right = info.rcWork.right - 4;
        rect->left = rect->right - size;
        rect->bottom = info.rcWork.bottom - 4;
        rect->top = rect->bottom - size;
    }
    rect->bottom = rect->top + size;
    rect->right = rect->left + size;
    return TRUE;
}

SHSTDAPI UINT_PTR WINAPI SHAppBarMessage(DWORD message, PAPPBARDATA data)
{
    if (!data)
        return 0;
    switch (message) {
    case ABM_GETTASKBARPOS: {
        UINT edge;
        RECT rect;
        if (!taskbar_position(&edge, &rect))
            return FALSE;
        data->uEdge = edge;
        data->rc = rect;
        return TRUE;
    }
    case ABM_GETSTATE:
        /* the reserved edge never hides and stays above windows. */
        return ABS_ALWAYSONTOP;
    case ABM_GETAUTOHIDEBAR:
    case ABM_GETAUTOHIDEBAREX:
        return 0;
    case ABM_NEW:
    case ABM_REMOVE:
    case ABM_QUERYPOS:
    case ABM_SETPOS:
    case ABM_ACTIVATE:
    case ABM_WINDOWPOSCHANGED:
    case ABM_SETSTATE:
        /* app bars are accepted without reserving space, positions stay as asked. */
        return TRUE;
    case ABM_SETAUTOHIDEBAR:
    case ABM_SETAUTOHIDEBAREX:
        return FALSE;
    default:
        return 0;
    }
}
