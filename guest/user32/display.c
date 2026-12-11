/* display settings for the single virtual monitor. */
#include "user32_private.h"
#include <mime/display_config.h>
#include <mime/win32/winspool.h>

/* win32k owns and changes the display modes, see guest/win32k/display.c. */
WINUSERAPI BOOL WINAPI EnumDisplaySettingsExW(LPCWSTR device, DWORD index, DEVMODEW *mode, DWORD flags)
{
    if (!mode) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    UNICODE_STRING name;
    if (device)
        RtlInitUnicodeString(&name, device);
    return NT_SUCCESS(NtUserEnumDisplaySettings(device ? &name : nullptr, index, mode, flags));
}

WINUSERAPI BOOL WINAPI EnumDisplaySettingsW(LPCWSTR device, DWORD index, DEVMODEW *mode)
{
    return EnumDisplaySettingsExW(device, index, mode, 0);
}

/* DEVMODEA has the same fields, with the two names as byte strings. */
static void mode_to_ansi(const DEVMODEW *w, DEVMODEA *a, WORD size)
{
    DEVMODEA m;
    memset(&m, 0, sizeof(m));
    WideCharToMultiByte(CP_ACP, 0, w->dmDeviceName, -1, (LPSTR)m.dmDeviceName, sizeof(m.dmDeviceName), nullptr,
                        nullptr);
    memcpy(&m.dmSpecVersion, &w->dmSpecVersion, offsetof(DEVMODEW, dmFormName) - offsetof(DEVMODEW, dmSpecVersion));
    WideCharToMultiByte(CP_ACP, 0, w->dmFormName, -1, (LPSTR)m.dmFormName, sizeof(m.dmFormName), nullptr, nullptr);
    memcpy(&m.dmLogPixels, &w->dmLogPixels, sizeof(DEVMODEW) - offsetof(DEVMODEW, dmLogPixels));
    m.dmSize = size < sizeof(m) ? size : sizeof(m);
    m.dmDriverExtra = 0;
    memcpy(a, &m, m.dmSize);
}

static void mode_from_ansi(const DEVMODEA *a, DEVMODEW *w)
{
    DEVMODEA m;
    memset(&m, 0, sizeof(m));
    memcpy(&m, a, a->dmSize < sizeof(m) ? a->dmSize : sizeof(m));
    memset(w, 0, sizeof(*w));
    MultiByteToWideChar(CP_ACP, 0, (LPCSTR)m.dmDeviceName, sizeof(m.dmDeviceName), w->dmDeviceName,
                        RTL_NUMBER_OF(w->dmDeviceName));
    w->dmDeviceName[RTL_NUMBER_OF(w->dmDeviceName) - 1] = 0;
    memcpy(&w->dmSpecVersion, &m.dmSpecVersion, offsetof(DEVMODEA, dmFormName) - offsetof(DEVMODEA, dmSpecVersion));
    MultiByteToWideChar(CP_ACP, 0, (LPCSTR)m.dmFormName, sizeof(m.dmFormName), w->dmFormName,
                        RTL_NUMBER_OF(w->dmFormName));
    w->dmFormName[RTL_NUMBER_OF(w->dmFormName) - 1] = 0;
    memcpy(&w->dmLogPixels, &m.dmLogPixels, sizeof(DEVMODEA) - offsetof(DEVMODEA, dmLogPixels));
    /* dmSize counts byte names for ansi and wide names for wide. */
    w->dmSize = a->dmSize >= sizeof(DEVMODEA) ? sizeof(DEVMODEW) : a->dmSize + sizeof(DEVMODEW) - sizeof(DEVMODEA);
    w->dmDriverExtra = 0;
}

WINUSERAPI BOOL WINAPI EnumDisplaySettingsExA(LPCSTR device, DWORD index, DEVMODEA *mode, DWORD flags)
{
    if (!mode) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    LPWSTR name = UserAtoW(device);
    DEVMODEW w = {.dmSize = sizeof(w)};
    BOOL ok = EnumDisplaySettingsExW(name, index, &w, flags);
    UserFreeConverted(name, device);
    if (ok)
        mode_to_ansi(&w, mode, mode->dmSize);
    return ok;
}

WINUSERAPI BOOL WINAPI EnumDisplaySettingsA(LPCSTR device, DWORD index, DEVMODEA *mode)
{
    return EnumDisplaySettingsExA(device, index, mode, 0);
}

WINUSERAPI LONG WINAPI ChangeDisplaySettingsExW(LPCWSTR device, DEVMODEW *mode, HWND window, DWORD flags,
                                                LPVOID param)
{
    UNICODE_STRING name;
    if (device)
        RtlInitUnicodeString(&name, device);
    return NtUserChangeDisplaySettings(device ? &name : nullptr, mode, flags, param);
}

WINUSERAPI LONG WINAPI ChangeDisplaySettingsW(DEVMODEW *mode, DWORD flags)
{
    return ChangeDisplaySettingsExW(nullptr, mode, nullptr, flags, nullptr);
}

WINUSERAPI LONG WINAPI ChangeDisplaySettingsExA(LPCSTR device, DEVMODEA *mode, HWND window, DWORD flags,
                                                LPVOID param)
{
    DEVMODEW w;
    if (mode)
        mode_from_ansi(mode, &w);
    LPWSTR name = UserAtoW(device);
    LONG result = ChangeDisplaySettingsExW(name, mode ? &w : nullptr, window, flags, param);
    UserFreeConverted(name, device);
    return result;
}

WINUSERAPI LONG WINAPI ChangeDisplaySettingsA(DEVMODEA *mode, DWORD flags)
{
    return ChangeDisplaySettingsExA(nullptr, mode, nullptr, flags, nullptr);
}

/* ------------------------------------------------------------------ display configuration */

typedef struct DISPLAYCONFIG_RATIONAL {
    UINT32 Numerator, Denominator;
} DISPLAYCONFIG_RATIONAL;

typedef struct DISPLAYCONFIG_PATH_INFO {
    struct {
        LUID adapterId;
        UINT32 id;
        UINT32 modeInfoIdx;
        UINT32 statusFlags;
    } sourceInfo;
    struct {
        LUID adapterId;
        UINT32 id;
        UINT32 modeInfoIdx;
        UINT32 outputTechnology;
        UINT32 rotation;
        UINT32 scaling;
        DISPLAYCONFIG_RATIONAL refreshRate;
        UINT32 scanLineOrdering;
        BOOL targetAvailable;
        UINT32 statusFlags;
    } targetInfo;
    UINT32 flags;
} DISPLAYCONFIG_PATH_INFO;

typedef struct DISPLAYCONFIG_MODE_INFO {
    UINT32 infoType;
    UINT32 id;
    LUID adapterId;
    union {
        struct {
            UINT64 pixelRate;
            DISPLAYCONFIG_RATIONAL hSyncFreq, vSyncFreq;
            SIZE activeSize, totalSize;
            UINT32 videoStandard;
            UINT32 scanLineOrdering;
        } target;
        struct {
            UINT32 width, height;
            UINT32 pixelFormat;
            POINTL position;
        } source;
        struct {
            POINTL pathSourceSize;
            RECT desktopImageRegion, desktopImageClip;
        } desktop;
    };
} DISPLAYCONFIG_MODE_INFO;

static_assert(sizeof(DISPLAYCONFIG_PATH_INFO) == 72 && sizeof(DISPLAYCONFIG_MODE_INFO) == 64, "display paths");

WINUSERAPI LONG WINAPI GetDisplayConfigBufferSizes(UINT flags, UINT *paths, UINT *modes)
{
    if (!paths || !modes)
        return ERROR_INVALID_PARAMETER;
    UINT count = 0;
    NTSTATUS status = NtUserGetDisplayConfigBufferSizes(flags, &count);
    *paths = count;
    *modes = count * ((flags & MIME_QDC_VIRTUAL) ? 3 : 2);
    return RtlNtStatusToDosError(status);
}

WINUSERAPI LONG WINAPI QueryDisplayConfig(UINT flags, UINT *paths, void *path_data, UINT *modes,
                                         void *mode_data, UINT *topology)
{
    if (!paths || !modes || !path_data || !mode_data)
        return ERROR_INVALID_PARAMETER;
    MIME_DISPLAY_PATH snapshot[MIME_USER_MAX_MONITORS];
    UINT count = RTL_NUMBER_OF(snapshot);
    ULONG kind;
    NTSTATUS status = NtUserQueryDisplayConfig(flags, &count, snapshot, topology ? &kind : nullptr, 0);
    if (!NT_SUCCESS(status))
        return status == STATUS_BUFFER_TOO_SMALL ? ERROR_INSUFFICIENT_BUFFER : RtlNtStatusToDosError(status);
    BOOL virtual = (flags & MIME_QDC_VIRTUAL) != 0;
    UINT stride = virtual ? 3 : 2;
    if (*paths < count || *modes < count * stride)
        return ERROR_INSUFFICIENT_BUFFER;
    DISPLAYCONFIG_PATH_INFO *path = path_data;
    DISPLAYCONFIG_MODE_INFO *mode = mode_data;
    memset(path, 0, count * sizeof(*path));
    memset(mode, 0, count * stride * sizeof(*mode));
    for (UINT i = 0; i < count; i++) {
        const MIME_DISPLAY_PATH *r = &snapshot[i];
        DISPLAYCONFIG_PATH_INFO *p = &path[i];
        UINT idx = i * stride;
        p->sourceInfo.adapterId = p->targetInfo.adapterId = r->Adapter;
        p->sourceInfo.id = r->Source;
        p->sourceInfo.modeInfoIdx = virtual ? (idx << 16) | 0xffff : idx;
        p->sourceInfo.statusFlags = 1;
        p->targetInfo.id = r->Target;
        p->targetInfo.modeInfoIdx = virtual ? ((idx + 1) << 16) | (idx + 2) : idx + 1;
        p->targetInfo.outputTechnology = r->Technology;
        p->targetInfo.rotation = 1;
        p->targetInfo.scaling = topology ? r->DatabaseScaling : r->ActiveScaling;
        p->targetInfo.refreshRate = (DISPLAYCONFIG_RATIONAL){r->Signal.VSyncNumerator, r->Signal.VSyncDenominator};
        p->targetInfo.scanLineOrdering = r->Signal.ScanLineOrdering;
        p->targetInfo.targetAvailable = TRUE;
        p->targetInfo.statusFlags = 1;
        p->flags = virtual ? 9 : 1;
        DISPLAYCONFIG_MODE_INFO *source = &mode[idx], *target = source + 1;
        source->infoType = 1;
        source->id = r->Source;
        source->adapterId = target->adapterId = r->Adapter;
        source->source.width = r->SourceSize.cx;
        source->source.height = r->SourceSize.cy;
        source->source.pixelFormat = 4;
        source->source.position = (POINTL){r->Position.x, r->Position.y};
        target->infoType = 2;
        target->id = r->Target;
        static_assert(sizeof(target->target) == sizeof(r->Signal), "display target mode");
        memcpy(&target->target, &r->Signal, sizeof(r->Signal));
        if (virtual) {
            DISPLAYCONFIG_MODE_INFO *image = target + 1;
            image->adapterId = r->Adapter;
            image->id = r->Target;
            image->infoType = 3;
            image->desktop.pathSourceSize = (POINTL){r->SourceSize.cx, r->SourceSize.cy};
            image->desktop.desktopImageRegion = image->desktop.desktopImageClip = r->ImageRegion;
        }
    }
    *paths = count;
    *modes = count * stride;
    if (topology)
        *topology = kind;
    return ERROR_SUCCESS;
}

WINUSERAPI LONG WINAPI DisplayConfigGetDeviceInfo(void *info)
{
    if (!info)
        return ERROR_INVALID_PARAMETER;
    return RtlNtStatusToDosError(NtUserDisplayConfigGetDeviceInfo(info));
}

/* the host owns the display configuration, so nothing in it can be changed. */
WINUSERAPI LONG WINAPI DisplayConfigSetDeviceInfo(void *info)
{
    return info ? ERROR_NOT_SUPPORTED : ERROR_INVALID_PARAMETER;
}

#define WDA_NONE 0x0
#define WDA_MONITOR 0x1
#define WDA_EXCLUDEFROMCAPTURE 0x11

/*
 * every screen capture honors the affinity: like windows 11, WDA_MONITOR shows as black and WDA_EXCLUDEFROMCAPTURE
 * is left out. only windows of the calling process may be changed.
 */
WINUSERAPI BOOL WINAPI SetWindowDisplayAffinity(HWND window, DWORD affinity)
{
    DWORD process = 0;
    if (!IsWindow(window)) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    if (affinity != WDA_NONE && affinity != WDA_MONITOR && affinity != WDA_EXCLUDEFROMCAPTURE) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    GetWindowThreadProcessId(window, &process);
    if (process != GetCurrentProcessId()) {
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    NtUserCallHwndParam(window, affinity, MIME_HWNDPARAM_SETAFFINITY);
    return TRUE;
}

WINUSERAPI BOOL WINAPI GetWindowDisplayAffinity(HWND window, DWORD *affinity)
{
    if (!IsWindow(window)) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    if (!affinity) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *affinity = (DWORD)NtUserCallHwndParam(window, 0, MIME_HWNDPARAM_GETAFFINITY);
    return TRUE;
}

/* there is no snap layout, so no window is ever arranged. */
WINUSERAPI BOOL WINAPI IsWindowArranged(HWND window)
{
    return FALSE;
}

#define PW_CLIENTONLY 0x1
#define PW_RENDERFULLCONTENT 0x2

/*
 * win32k captures the window's own pixels, whatever covers it: its redirection surface and, for
 * PW_RENDERFULLCONTENT, the image its process presented through the host, which covers windows filled by a Direct3D
 * or DirectComposition swap chain. the window is painted first, as UpdateWindow does. a missing device context or an
 * empty capture is not a failure. the desktop cannot be printed and fails without an error.
 */
WINUSERAPI BOOL WINAPI PrintWindow(HWND window, HDC dc, UINT flags)
{
    if (!IsWindow(window)) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    if (window == GetDesktopWindow())
        return FALSE;
    if (flags & ~(PW_CLIENTONLY | PW_RENDERFULLCONTENT)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    RedrawWindow(window, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
    MIME_CAPTURE_WINDOW info = {.Flags = flags};
    if (NtUserMimeCapture(MIME_CAPOP_WINDOW, (ULONG)(ULONG_PTR)window, (PUCHAR)&info, nullptr, 0) < 0)
        return FALSE;
    if (!dc || !info.Width || !info.Height)
        return TRUE;
    SIZE_T size = (SIZE_T)info.Width * info.Height * 4;
    void *bits = HeapAlloc(GetProcessHeap(), 0, size);
    if (!bits)
        return FALSE;
    BOOL ok = NtUserMimeCapture(MIME_CAPOP_WINDOW, (ULONG)(ULONG_PTR)window, (PUCHAR)&info, bits, (ULONG)size) >= 0;
    if (ok) {
        BITMAPINFO bmi = {.bmiHeader = {sizeof(BITMAPINFOHEADER), (LONG)info.Width, -(LONG)info.Height, 1, 32, BI_RGB}};
        SetDIBitsToDevice(dc, 0, 0, info.Width, info.Height, 0, 0, 0, info.Height, bits, &bmi, DIB_RGB_COLORS);
    }
    HeapFree(GetProcessHeap(), 0, bits);
    return ok;
}

/*
 * DefWindowProc's WM_PRINT: the device context holds the window from its top left corner. the frame comes from what the
 * window shows, the client area from WM_ERASEBKGND and WM_PRINTCLIENT at its origin, then the children from the bottom
 * of the z order up.
 */
void UserDefPrint(HWND hwnd, HDC dc, DWORD flags)
{
    if (!dc || ((flags & PRF_CHECKVISIBLE) && !IsWindowVisible(hwnd)))
        return;
    RECT window, client;
    GetWindowRect(hwnd, &window);
    GetClientRect(hwnd, &client);
    POINT origin = {0, 0};
    ClientToScreen(hwnd, &origin);
    int cx = origin.x - window.left, cy = origin.y - window.top;
    if ((flags & PRF_NONCLIENT) && (cx || cy || client.right != window.right - window.left ||
                                     client.bottom != window.bottom - window.top)) {
        MIME_CAPTURE_WINDOW info = {0};
        if (NtUserMimeCapture(MIME_CAPOP_WINDOW, (ULONG)(ULONG_PTR)hwnd, (PUCHAR)&info, nullptr, 0) >= 0 &&
            info.Width && info.Height) {
            SIZE_T size = (SIZE_T)info.Width * info.Height * 4;
            void *bits = HeapAlloc(GetProcessHeap(), 0, size);
            if (bits && NtUserMimeCapture(MIME_CAPOP_WINDOW, (ULONG)(ULONG_PTR)hwnd, (PUCHAR)&info, bits, (ULONG)size) >= 0) {
                int saved = SaveDC(dc);
                ExcludeClipRect(dc, cx, cy, cx + client.right, cy + client.bottom);
                BITMAPINFO bmi = {.bmiHeader = {sizeof(BITMAPINFOHEADER), (LONG)info.Width, -(LONG)info.Height, 1, 32,
                                                BI_RGB}};
                SetDIBitsToDevice(dc, 0, 0, info.Width, info.Height, 0, 0, 0, info.Height, bits, &bmi, DIB_RGB_COLORS);
                RestoreDC(dc, saved);
            }
            HeapFree(GetProcessHeap(), 0, bits);
        }
    }
    if (flags & (PRF_ERASEBKGND | PRF_CLIENT)) {
        int saved = SaveDC(dc);
        OffsetViewportOrgEx(dc, cx, cy, nullptr);
        IntersectClipRect(dc, 0, 0, client.right, client.bottom);
        if (flags & PRF_ERASEBKGND)
            SendMessageW(hwnd, WM_ERASEBKGND, (WPARAM)dc, 0);
        if (flags & PRF_CLIENT)
            SendMessageW(hwnd, WM_PRINTCLIENT, (WPARAM)dc, flags);
        RestoreDC(dc, saved);
    }
    if (!(flags & PRF_CHILDREN))
        return;
    for (HWND child = GetWindow(GetWindow(hwnd, GW_CHILD), GW_HWNDLAST); child; child = GetWindow(child, GW_HWNDPREV)) {
        if (!IsWindowVisible(child))
            continue;
        RECT r;
        GetWindowRect(child, &r);
        int saved = SaveDC(dc);
        OffsetViewportOrgEx(dc, r.left - window.left, r.top - window.top, nullptr);
        IntersectClipRect(dc, 0, 0, r.right - r.left, r.bottom - r.top);
        SendMessageW(child, WM_PRINT, (WPARAM)dc, flags & ~PRF_CHECKVISIBLE);
        RestoreDC(dc, saved);
    }
}

/* ------------------------------------------------------------------ pointers and power */

#define FEEDBACK_MAX 12
#define GWFS_INCLUDE_ANCESTORS 1

/* the setting of a window, kept as a property holding the value plus one so that zero means none. */
static void feedback_name(WCHAR name[24], UINT feedback)
{
    wsprintfW(name, L"FeedbackHost%u", feedback);
}

/* the visual feedback of touch and pen input. a window has none set until a program sets one. */
WINUSERAPI BOOL WINAPI SetWindowFeedbackSetting(HWND window, UINT feedback, DWORD flags, UINT32 size,
                                                const void *configuration)
{
    WCHAR name[24];
    if (!IsWindow(window)) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    if (!feedback || feedback > FEEDBACK_MAX || flags || (configuration ? size != sizeof(BOOL) : size != 0)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    feedback_name(name, feedback);
    if (!configuration) {
        RemovePropW(window, name);
        return TRUE;
    }
    return SetPropW(window, name, (HANDLE)(ULONG_PTR)(!!*(const BOOL *)configuration + 1));
}

WINUSERAPI BOOL WINAPI GetWindowFeedbackSetting(HWND window, UINT feedback, DWORD flags, UINT32 *size,
                                                void *configuration)
{
    WCHAR name[24];
    if (!IsWindow(window)) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    if (!feedback || feedback > FEEDBACK_MAX || (flags & ~GWFS_INCLUDE_ANCESTORS) || !size ||
        (configuration && *size < sizeof(BOOL))) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    feedback_name(name, feedback);
    ULONG_PTR value = 0;
    for (HWND w = window; w && !value; w = flags & GWFS_INCLUDE_ANCESTORS ? GetAncestor(w, GA_PARENT) : nullptr)
        value = (ULONG_PTR)GetPropW(w, name);
    if (!value)
        return FALSE;
    *size = sizeof(BOOL);
    if (configuration)
        *(BOOL *)configuration = (BOOL)(value - 1);
    return TRUE;
}


#define PT_MOUSE 4
#define MOUSE_POINTER_ID 1

/* the machine has a mouse and no touch screen or pen. */
WINUSERAPI BOOL WINAPI GetPointerType(UINT32 id, int *type)
{
    if (!type || id != MOUSE_POINTER_ID) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *type = PT_MOUSE;
    return TRUE;
}

WINUSERAPI BOOL WINAPI GetPointerDevices(UINT32 *count, void *devices)
{
    if (!count) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *count = 0;
    return TRUE;
}

WINUSERAPI BOOL WINAPI GetPointerDevice(HANDLE device, void *info)
{
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}

WINUSERAPI BOOL WINAPI GetPointerPenInfo(UINT32 id, void *info)
{
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}

WINUSERAPI BOOL WINAPI GetPointerTouchInfo(UINT32 id, void *info)
{
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}

WINUSERAPI BOOL WINAPI RegisterPointerDeviceNotifications(HWND window, BOOL range)
{
    if (!IsWindow(window)) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    return TRUE;
}

typedef struct {
    UINT32 pointerId;
    POINT point;
    RECT boundingBox;
    RECT nonOccludedBoundingBox;
    UINT32 orientation;
} TOUCH_HIT_TESTING_INPUT;

typedef struct {
    UINT16 score;
    POINT adjustedPoint;
} TOUCH_HIT_TESTING_PROXIMITY_EVALUATION;

#define TOUCH_HIT_TESTING_NONE 0x2
#define TOUCH_HIT_TESTING_PROXIMITY_FARTHEST 0xFFF

/* there is no touch screen, so no window is ever asked with WM_TOUCHHITTESTING. */
WINUSERAPI BOOL WINAPI RegisterTouchHitTestingWindow(HWND window, ULONG value)
{
    if (!IsWindow(window)) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    if (value > TOUCH_HIT_TESTING_NONE) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return TRUE;
}

/* windows ranks a rectangle the contact misses by its shape, this takes the distance to its nearest point. */
WINUSERAPI BOOL WINAPI EvaluateProximityToRect(const RECT *box, const TOUCH_HIT_TESTING_INPUT *input,
                                               TOUCH_HIT_TESTING_PROXIMITY_EVALUATION *evaluation)
{
    if (!box || !input || !evaluation) {
        SetLastError(ERROR_BAD_ARGUMENTS);
        return FALSE;
    }
    if (box->top == box->bottom || box->left == box->right) {
        evaluation->score = TOUCH_HIT_TESTING_PROXIMITY_FARTHEST;
        return TRUE;
    }
    POINT p = input->point;
    if (PtInRect(box, p)) {
        evaluation->adjustedPoint = p;
        evaluation->score = 0;
        return TRUE;
    }
    LONG x = p.x < box->left ? box->left : p.x >= box->right ? box->right - 1 : p.x;
    LONG y = p.y < box->top ? box->top : p.y >= box->bottom ? box->bottom - 1 : p.y;
    LONGLONG dx = x - p.x, dy = y - p.y, squared = dx * dx + dy * dy;
    ULONG distance = 0;
    while ((LONGLONG)(distance + 1) * (distance + 1) <= squared && distance < TOUCH_HIT_TESTING_PROXIMITY_FARTHEST)
        distance++;
    evaluation->score = (UINT16)distance;
    evaluation->adjustedPoint.x = x;
    evaluation->adjustedPoint.y = y;
    return TRUE;
}

/* the score in bits 20 to 31 and the adjustment in two signed 10 bit fields, or farthest when it does not fit. */
WINUSERAPI LRESULT WINAPI PackTouchHitTestingProximityEvaluation(const TOUCH_HIT_TESTING_INPUT *input,
                                                                 const TOUCH_HIT_TESTING_PROXIMITY_EVALUATION *evaluation)
{
    LONG dx = evaluation->adjustedPoint.x - input->point.x, dy = evaluation->adjustedPoint.y - input->point.y;
    if (evaluation->score > TOUCH_HIT_TESTING_PROXIMITY_FARTHEST || (dx < 0 ? -dx : dx) >= 511 ||
        (dy < 0 ? -dy : dy) >= 511)
        return 0xFFF00000;
    return (LRESULT)(((((ULONG)dx & 0x3FF) + ((ULONG)evaluation->score << 10)) << 10) + ((ULONG)dy & 0x3FF));
}

#ifndef DEVICE_NOTIFY_CALLBACK
#define DEVICE_NOTIFY_CALLBACK 0x2
#endif

/* the machine never sleeps, so the registration stands but nothing is ever sent. */
WINUSERAPI HANDLE WINAPI RegisterSuspendResumeNotification(HANDLE recipient, DWORD flags)
{
    if (!recipient || (flags != DEVICE_NOTIFY_WINDOW_HANDLE && flags != DEVICE_NOTIFY_CALLBACK)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    HANDLE *registration = HeapAlloc(GetProcessHeap(), 0, sizeof(HANDLE));
    if (registration)
        *registration = recipient;
    return registration;
}

WINUSERAPI BOOL WINAPI UnregisterSuspendResumeNotification(HANDLE registration)
{
    if (!registration) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    HeapFree(GetProcessHeap(), 0, registration);
    return TRUE;
}

/* AR_NOT_SUPPORTED (0x20): desktop display has no hardware auto-rotation sensor. */
WINUSERAPI BOOL WINAPI GetAutoRotationState(DWORD *state)
{
    if (!state) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *state = 0x20;
    return TRUE;
}
