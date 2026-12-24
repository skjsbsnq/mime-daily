/*
 * mime composes every window like windows since 8, so composition is always
 * on. window attributes are stored as window properties.
 */
#define MIME_BUILD_DWMAPI
#include <mime/nt.h>
#include <mime/ntapi.h>
#include <mime/ntrtl.h>
#include <mime/win32/winbase.h>
#include <mime/win32/dwmapi.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>
#include <mime/vblank.h>

NTSYSAPI NTSTATUS NTAPI RtlOpenCurrentUser(ACCESS_MASK access, PHANDLE key);
WINUSERAPI BOOL WINAPI SetPropW(HWND hwnd, LPCWSTR name, HANDLE data);
WINUSERAPI HANDLE WINAPI GetPropW(HWND hwnd, LPCWSTR name);
WINUSERAPI HANDLE WINAPI RemovePropW(HWND hwnd, LPCWSTR name);

/* each attribute is a DWORD, read back as Default when unset. */
static const struct {
    DWORD Attribute;
    LPCWSTR Prop;
    DWORD Default;
} g_attributes[] = {
    {DWMWA_NCRENDERING_POLICY, L"DwmNcRenderingPolicy", DWMNCRP_USEWINDOWSTYLE},
    {DWMWA_TRANSITIONS_FORCEDISABLED, L"DwmTransitionsDisabled", FALSE},
    {DWMWA_ALLOW_NCPAINT, L"DwmAllowNcPaint", FALSE},
    {DWMWA_NONCLIENT_RTL_LAYOUT, L"DwmRtlLayout", FALSE},
    {DWMWA_FORCE_ICONIC_REPRESENTATION, L"DwmForceIconic", FALSE},
    {DWMWA_FLIP3D_POLICY, L"DwmFlip3dPolicy", 0},
    {DWMWA_HAS_ICONIC_BITMAP, L"DwmHasIconicBitmap", FALSE},
    {DWMWA_DISALLOW_PEEK, L"DwmDisallowPeek", FALSE},
    {DWMWA_EXCLUDED_FROM_PEEK, L"DwmExcludedFromPeek", FALSE},
    {DWMWA_CLOAK, L"DwmCloak", FALSE},
    {DWMWA_FREEZE_REPRESENTATION, L"DwmFreeze", FALSE},
    {DWMWA_PASSIVE_UPDATE_MODE, L"DwmPassiveUpdate", FALSE},
    {DWMWA_USE_HOSTBACKDROPBRUSH, L"DwmHostBackdrop", FALSE},
    {19, L"DwmDarkMode", FALSE},
    {DWMWA_USE_IMMERSIVE_DARK_MODE, L"DwmDarkMode", FALSE},
    {DWMWA_WINDOW_CORNER_PREFERENCE, L"DwmCorner", 0},
    {DWMWA_BORDER_COLOR, L"DwmBorderColor", DWMWA_COLOR_DEFAULT},
    {DWMWA_CAPTION_COLOR, L"DwmCaptionColor", DWMWA_COLOR_DEFAULT},
    {DWMWA_TEXT_COLOR, L"DwmTextColor", DWMWA_COLOR_DEFAULT},
    {DWMWA_SYSTEMBACKDROP_TYPE, L"DwmBackdrop", 0},
};

static int find_attribute(DWORD attribute)
{
    for (int i = 0; i < (int)RTL_NUMBER_OF(g_attributes); i++)
        if (g_attributes[i].Attribute == attribute)
            return i;
    return -1;
}

/* properties hold the value plus one, so a stored 0 differs from no property. */
static DWORD read_attribute(HWND hwnd, int index)
{
    ULONG_PTR v = (ULONG_PTR)GetPropW(hwnd, g_attributes[index].Prop);
    return v ? (DWORD)(v - 1) : g_attributes[index].Default;
}

static BOOL is_top_level(HWND hwnd)
{
    return IsWindow(hwnd) && GetAncestor(hwnd, GA_ROOT) == hwnd;
}

/*
 * the window rectangle minus its invisible resize border, as win32k frames
 * it: the sizing and padded borders less one pixel, on every side but the
 * top. a maximized window loses the whole border.
 */
static BOOL visible_frame(HWND hwnd, RECT *r)
{
    if (!GetWindowRect(hwnd, r))
        return FALSE;
    LONG style = GetWindowLongW(hwnd, GWL_STYLE), ex_style = GetWindowLongW(hwnd, GWL_EXSTYLE);
    if (style & WS_CHILD)
        return TRUE;
    UINT dpi = GetDpiForWindow(hwnd);
    int border = 0;
    if ((style & WS_CAPTION) == WS_CAPTION)
        border = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
    else if (style & WS_THICKFRAME)
        border = GetSystemMetricsForDpi(SM_CXFRAME, dpi);
    else if ((style & WS_DLGFRAME) || (ex_style & WS_EX_DLGMODALFRAME))
        border = GetSystemMetricsForDpi(SM_CXDLGFRAME, dpi);
    if (style & WS_MAXIMIZE) {
        InflateRect(r, -border, -border);
        return TRUE;
    }
    /* a client area over the whole window leaves no frame to leave out. */
    RECT client;
    POINT origin = {0, 0};
    if (GetClientRect(hwnd, &client) && ClientToScreen(hwnd, &origin) && origin.x == r->left && origin.y == r->top &&
        client.right == r->right - r->left && client.bottom == r->bottom - r->top)
        return TRUE;
    int inset = border > 1 ? border - 1 : 0;
    r->left += inset;
    r->right -= inset;
    r->bottom -= inset;
    return TRUE;
}

DWMAPI DwmIsCompositionEnabled(BOOL *enabled)
{
    if (!enabled)
        return E_INVALIDARG;
    *enabled = TRUE;
    return S_OK;
}

static volatile LONG g_dwm_composition_req = 1;
static volatile LONG g_dwm_mmcss_enabled;

DWMAPI DwmEnableComposition(UINT action)
{
  if (action > 1) {
    return E_INVALIDARG;
  }

  InterlockedExchange(&g_dwm_composition_req, (LONG)action);
  return S_OK;
}

DWMAPI DwmGetWindowAttribute(HWND hwnd, DWORD attribute, PVOID value, DWORD size)
{
    if (!value || size < sizeof(DWORD))
        return E_INVALIDARG;
    if (!IsWindow(hwnd))
        return HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);
    switch (attribute) {
    case DWMWA_NCRENDERING_ENABLED: {
        int policy = find_attribute(DWMWA_NCRENDERING_POLICY);
        *(BOOL *)value = read_attribute(hwnd, policy) != DWMNCRP_DISABLED;
        return S_OK;
    }
    case DWMWA_EXTENDED_FRAME_BOUNDS:
        if (size != sizeof(RECT))
            return E_INVALIDARG;
        return visible_frame(hwnd, value) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    case DWMWA_CAPTION_BUTTON_BOUNDS: {
        if (size != sizeof(RECT))
            return E_INVALIDARG;
        /* the caption buttons together, in window coordinates. */
        RECT wr;
        if (!GetWindowRect(hwnd, &wr))
            return HRESULT_FROM_WIN32(GetLastError());
        TITLEBARINFOEX bar = {sizeof(bar)};
        SendMessageW(hwnd, WM_GETTITLEBARINFOEX, 0, (LPARAM)&bar);
        RECT *r = value;
        SetRectEmpty(r);
        for (int i = 2; i < 6; i++)
            if (!(bar.rgstate[i] & STATE_SYSTEM_INVISIBLE) && !IsRectEmpty(&bar.rgrect[i]))
                UnionRect(r, r, &bar.rgrect[i]);
        OffsetRect(r, -wr.left, -wr.top);
        return S_OK;
    }
    case DWMWA_CLOAKED: {
        if (size != sizeof(DWORD))
            return E_INVALIDARG;
        *(DWORD *)value = read_attribute(hwnd, find_attribute(DWMWA_CLOAK)) ? DWM_CLOAKED_APP : 0;
        return S_OK;
    }
    case DWMWA_VISIBLE_FRAME_BORDER_THICKNESS:
        if (size != sizeof(UINT))
            return E_INVALIDARG;
        *(UINT *)value = 1;
        return S_OK;
    }
    int index = find_attribute(attribute);
    if (index < 0 || size != sizeof(DWORD))
        return E_INVALIDARG;
    *(DWORD *)value = read_attribute(hwnd, index);
    return S_OK;
}

DWMAPI DwmSetWindowAttribute(HWND hwnd, DWORD attribute, LPCVOID value, DWORD size)
{
    if (!value || size < sizeof(DWORD))
        return E_INVALIDARG;
    int index = find_attribute(attribute);
    if (index < 0 || size != sizeof(DWORD))
        return E_INVALIDARG;
    if (!IsWindow(hwnd))
        return HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);
    DWORD v = *(const DWORD *)value;
    if (attribute == DWMWA_NCRENDERING_POLICY && v >= DWMNCRP_LAST)
        return E_INVALIDARG;
    if (attribute == DWMWA_WINDOW_CORNER_PREFERENCE && v > 3)
        return E_INVALIDARG;
    if (v == g_attributes[index].Default)
        RemovePropW(hwnd, g_attributes[index].Prop);
    else
        SetPropW(hwnd, g_attributes[index].Prop, (HANDLE)(ULONG_PTR)((ULONG_PTR)v + 1));
    return S_OK;
}

/* a margin in 16 bits: a negative one stands for the sheet of glass. */
static ULONG_PTR pack_margins(int a, int b)
{
    USHORT lo = a < 0 ? 0xFFFF : (USHORT)(a > 0x7FFF ? 0x7FFF : a);
    USHORT hi = b < 0 ? 0xFFFF : (USHORT)(b > 0x7FFF ? 0x7FFF : b);
    return (ULONG_PTR)lo | ((ULONG_PTR)hi << 16);
}

/*
 * win32k composes the frame under the client area the margins take and the caption buttons over it, reading the
 * margins from two properties, left and right then top and bottom.
 */
static void store_margins(HWND hwnd, LPCWSTR name, ULONG_PTR value)
{
    if (value)
        SetPropW(hwnd, name, (HANDLE)value);
    else
        RemovePropW(hwnd, name);
}

static BOOL read_margins(HWND hwnd, MARGINS *margins)
{
    ULONG_PTR lr = (ULONG_PTR)GetPropW(hwnd, L"DwmMarginsLR"), tb = (ULONG_PTR)GetPropW(hwnd, L"DwmMarginsTB");
    margins->cxLeftWidth = (SHORT)(lr & 0xFFFF);
    margins->cxRightWidth = (SHORT)((lr >> 16) & 0xFFFF);
    margins->cyTopHeight = (SHORT)(tb & 0xFFFF);
    margins->cyBottomHeight = (SHORT)((tb >> 16) & 0xFFFF);
    return lr || tb;
}

DWMAPI DwmExtendFrameIntoClientArea(HWND hwnd, const MARGINS *margins)
{
    if (!is_top_level(hwnd) || !margins)
        return E_INVALIDARG;
    store_margins(hwnd, L"DwmMarginsLR", pack_margins(margins->cxLeftWidth, margins->cxRightWidth));
    store_margins(hwnd, L"DwmMarginsTB", pack_margins(margins->cyTopHeight, margins->cyBottomHeight));
    return S_OK;
}

DWMAPI DwmEnableBlurBehindWindow(HWND hwnd, const DWM_BLURBEHIND *blur)
{
    if (!is_top_level(hwnd) || !blur || !blur->dwFlags || (blur->dwFlags & ~7u))
        return E_INVALIDARG;
    if ((blur->dwFlags & DWM_BB_BLURREGION) && blur->hRgnBlur) {
        RECT bounds;
        if (!GetRgnBox(blur->hRgnBlur, &bounds))
            return E_INVALIDARG;
    }
    /* Windows 8 and later no longer blur the background, but still honor the
       redirected window's alpha. Keep this state for both GDI and legacy DXGI
       presentation. The caller may delete its region as soon as we return. */
    if (blur->dwFlags & DWM_BB_ENABLE)
        if (!SetPropW(hwnd, L"MimeDwmBlurBehind", (HANDLE)(ULONG_PTR)(blur->fEnable ? 2 : 1)))
            return HRESULT_FROM_WIN32(GetLastError());
    return S_OK;
}

/*
 * the caption buttons the dwm draws over a client area that took the caption. like windows, only a hit test over one
 * of them is answered; presses and the mouse leaving are left to DefWindowProc, which tracks the buttons.
 */
DWMAPI_(BOOL) DwmDefWindowProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam, LRESULT *result)
{
    if (msg != WM_NCHITTEST || GetCapture())
        return FALSE;
    MARGINS margins;
    WINDOWINFO info = {sizeof(info)};
    if (!read_margins(hwnd, &margins) || !GetWindowInfo(hwnd, &info) || info.rcWindow.top != info.rcClient.top)
        return FALSE;
    POINT pt = {(SHORT)LOWORD(lparam), (SHORT)HIWORD(lparam)};
    if (margins.cyTopHeight >= 0 && pt.y > info.rcClient.top + margins.cyTopHeight)
        return FALSE;
    TITLEBARINFOEX bar = {sizeof(bar)};
    SendMessageW(hwnd, WM_GETTITLEBARINFOEX, 0, (LPARAM)&bar);
    static const LRESULT hits[4] = {HTMINBUTTON, HTMAXBUTTON, HTHELP, HTCLOSE};
    for (int i = 0; i < 4; i++) {
        if ((bar.rgstate[2 + i] & (STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_OFFSCREEN)) || !PtInRect(&bar.rgrect[2 + i], pt))
            continue;
        TRACKMOUSEEVENT track = {sizeof(track), TME_LEAVE | TME_NONCLIENT, hwnd, 0};
        TrackMouseEvent(&track);
        if (result)
            *result = hits[i];
        return TRUE;
    }
    return FALSE;
}

/*
 * returns at the next composition, which is the next vblank. programs pace animation threads with it, and one that
 * returns at once lets them spin and flood their own message queue.
 */
DWMAPI DwmFlush(void)
{
    MIME_VBLANK vblank;
    MimeVblankInfo(&vblank);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    MimeSleepUntil(MimeVblankTime(&vblank, MimeVblankIndex(&vblank, (UINT64)now.QuadPart) + 1));
    return S_OK;
}

typedef struct VALUE_PARTIAL {
    ULONG TitleIndex, Type, DataLength;
    UCHAR Data[4];
} VALUE_PARTIAL;

/* a DWORD of the current user's registry, FALSE when it is missing. */
static BOOL read_user_dword(LPCWSTR key_path, LPCWSTR name, DWORD *value)
{
    HANDLE root, key;
    if (!NT_SUCCESS(RtlOpenCurrentUser(KEY_READ, &root)))
        return FALSE;
    UNICODE_STRING path, value_name;
    RtlInitUnicodeString(&path, key_path);
    RtlInitUnicodeString(&value_name, name);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE, root, nullptr);
    BOOL ok = FALSE;
    if (NT_SUCCESS(NtOpenKey(&key, KEY_QUERY_VALUE, &oa))) {
        VALUE_PARTIAL data;
        ULONG length;
        /* KeyValuePartialInformation is 2. */
        if (NT_SUCCESS(NtQueryValueKey(key, &value_name, 2, &data, sizeof(data), &length)) && data.Type == REG_DWORD &&
            data.DataLength == 4) {
            memcpy(value, data.Data, 4);
            ok = TRUE;
        }
        NtClose(key);
    }
    NtClose(root);
    return ok;
}

/*
 * the colorization of the window frames: the DWM key of the user, else the blue of Windows 10, 0x0078D7, at the opacity
 * dwm reports for it. the frames Mime draws do not take the color, a program that asks can use it.
 */
DWMAPI DwmGetColorizationColor(DWORD *color, BOOL *opaque_blend)
{
    if (!color || !opaque_blend)
        return E_INVALIDARG;
    DWORD value = 0;
    if (!read_user_dword(L"Software\\Microsoft\\Windows\\DWM", L"ColorizationColor", color))
        *color = 0xC40078D7;
    *opaque_blend = read_user_dword(L"Software\\Microsoft\\Windows\\DWM", L"ColorizationOpaqueBlend", &value) && value;
    return S_OK;
}

DWMAPI DwmEnableMMCSS(BOOL enable)
{
  InterlockedExchange(&g_dwm_mmcss_enabled, enable ? 1 : 0);
  return S_OK;
}

/*
 * the display's refresh rate, the last vblank on the performance counter,
 * and frame counters that advance by one per call, as windows does since
 * composition moved to dwm's own statistics. only the desktop is accepted.
 */
#pragma pack(push, 1)
typedef struct DWM_TIMING_INFO_RAW {
    UINT32 cbSize;
    UINT32 RateNumerator, RateDenominator;
    ULONGLONG RefreshPeriod;
    UINT32 ComposeNumerator, ComposeDenominator;
    ULONGLONG VBlank, Refresh;
    UINT32 DXRefresh;
    ULONGLONG Compose, Frame;
    UINT32 DXPresent;
    ULONGLONG RefreshFrame, FrameSubmitted;
    UINT32 DXPresentSubmitted;
    ULONGLONG FrameConfirmed;
    UINT32 DXPresentConfirmed;
    ULONGLONG RefreshConfirmed;
    UINT32 DXRefreshConfirmed;
    ULONGLONG FramesLate;
    UINT32 FramesOutstanding;
    BYTE Rest[292 - 124];
} DWM_TIMING_INFO_RAW;
#pragma pack(pop)

static LONG64 g_frames = 1;
static LONG g_dx_frames = 1;

DWMAPI DwmGetCompositionTimingInfo(HWND hwnd, void *info)
{
    DWM_TIMING_INFO_RAW *t = info;
    if (!t)
        return E_INVALIDARG;
    if (t->cbSize != sizeof(*t))
        return (HRESULT)0x88980290;
    if (hwnd)
        return E_INVALIDARG;
    HDC screen = GetDC(nullptr);
    int refresh = screen ? GetDeviceCaps(screen, VREFRESH) : 0;
    if (screen)
        ReleaseDC(nullptr, screen);
    DWORD rate = refresh > 1 ? (DWORD)refresh : 60;
    LARGE_INTEGER frequency, now;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&now);
    ULONGLONG period = (ULONGLONG)frequency.QuadPart / rate;
    LONG64 frame = InterlockedIncrement64(&g_frames);
    LONG dx = InterlockedIncrement(&g_dx_frames);
    memset((BYTE *)t + sizeof(UINT32), 0, sizeof(*t) - sizeof(UINT32));
    t->RateNumerator = t->ComposeNumerator = rate;
    t->RateDenominator = t->ComposeDenominator = 1;
    t->RefreshPeriod = period;
    t->VBlank = t->Compose = (ULONGLONG)now.QuadPart - (ULONGLONG)now.QuadPart % period;
    t->Refresh = (ULONGLONG)frame;
    t->DXRefresh = (UINT32)dx;
    t->Frame = (ULONGLONG)frame - 1;
    t->DXPresent = (UINT32)dx - 1;
    t->RefreshFrame = t->FrameSubmitted = (ULONGLONG)frame - 1;
    t->DXPresentSubmitted = (UINT32)dx - 1;
    t->FrameConfirmed = t->RefreshConfirmed = (ULONGLONG)frame - 2;
    t->DXPresentConfirmed = (UINT32)dx - 2;
    t->FramesOutstanding = 1;
    return S_OK;
}

/* there is no taskbar or switcher to show thumbnails, so the bitmap is accepted and dropped. */
DWMAPI DwmSetIconicThumbnail(HWND hwnd, HBITMAP bitmap, DWORD flags)
{
    if (!IsWindow(hwnd) || !bitmap || (flags & ~1u))
        return E_INVALIDARG;
    return S_OK;
}

DWMAPI DwmInvalidateIconicBitmaps(HWND hwnd)
{
    return IsWindow(hwnd) ? S_OK : E_INVALIDARG;
}

#define HR_INVALID_WINDOW ((HRESULT)0x80070578)
#define HR_INVALID_HANDLE ((HRESULT)0x80070006)

typedef struct DWM_THUMBNAIL_PROPS_RAW {
  DWORD dwFlags;
  RECT rcDestination;
  RECT rcSource;
  BYTE opacity;
  BOOL fVisible;
  BOOL fSourceClientAreaOnly;
} DWM_THUMBNAIL_PROPS_RAW;

typedef struct DWM_THUMBNAIL_NODE {
  struct DWM_THUMBNAIL_NODE *Next;
  HWND Destination;
  HWND Source;
  DWM_THUMBNAIL_PROPS_RAW Props;
} DWM_THUMBNAIL_NODE;

static SRWLOCK g_thumb_lock = SRWLOCK_INIT;
static DWM_THUMBNAIL_NODE *g_thumbs;

DWMAPI DwmRegisterThumbnail(HWND destination, HWND source, PHANDLE thumbnail)
{
  if (!thumbnail) {
    return E_POINTER;
  }
  *thumbnail = nullptr;
  if (!IsWindow(destination) || !IsWindow(source)) {
    return HR_INVALID_WINDOW;
  }

  DWM_THUMBNAIL_NODE *node =
    HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*node));
  if (!node) {
    return E_OUTOFMEMORY;
  }
  node->Destination = destination;
  node->Source = source;
  node->Props.opacity = 255;

  AcquireSRWLockExclusive(&g_thumb_lock);
  node->Next = g_thumbs;
  g_thumbs = node;
  ReleaseSRWLockExclusive(&g_thumb_lock);

  *thumbnail = (HANDLE)node;
  return S_OK;
}

DWMAPI DwmUnregisterThumbnail(HANDLE thumbnail)
{
  if (!thumbnail) {
    return HR_INVALID_HANDLE;
  }

  DWM_THUMBNAIL_NODE *removed = nullptr;
  AcquireSRWLockExclusive(&g_thumb_lock);
  for (DWM_THUMBNAIL_NODE **p = &g_thumbs; *p; p = &(*p)->Next) {
    if ((HANDLE)*p == thumbnail) {
      removed = *p;
      *p = removed->Next;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_thumb_lock);

  if (!removed) {
    return HR_INVALID_HANDLE;
  }
  HeapFree(GetProcessHeap(), 0, removed);
  return S_OK;
}

DWMAPI DwmUpdateThumbnailProperties(HANDLE thumbnail, const void *properties)
{
  if (!properties) {
    return E_INVALIDARG;
  }
  if (!thumbnail) {
    return HR_INVALID_HANDLE;
  }

  const DWM_THUMBNAIL_PROPS_RAW *in =
    (const DWM_THUMBNAIL_PROPS_RAW *)properties;
  BOOL found = FALSE;

  AcquireSRWLockExclusive(&g_thumb_lock);
  for (DWM_THUMBNAIL_NODE *cur = g_thumbs; cur; cur = cur->Next) {
    if ((HANDLE)cur == thumbnail) {
      if (in->dwFlags & 0x01u) {
        cur->Props.rcDestination = in->rcDestination;
      }
      if (in->dwFlags & 0x02u) {
        cur->Props.rcSource = in->rcSource;
      }
      if (in->dwFlags & 0x04u) {
        cur->Props.opacity = in->opacity;
      }
      if (in->dwFlags & 0x08u) {
        cur->Props.fVisible = in->fVisible;
      }
      if (in->dwFlags & 0x10u) {
        cur->Props.fSourceClientAreaOnly = in->fSourceClientAreaOnly;
      }
      cur->Props.dwFlags |= in->dwFlags;
      found = TRUE;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_thumb_lock);

  return found ? S_OK : HR_INVALID_HANDLE;
}

DWMAPI DwmQueryThumbnailSourceSize(HANDLE thumbnail, SIZE *size)
{
  if (!size) {
    return E_POINTER;
  }
  if (!thumbnail) {
    return HR_INVALID_HANDLE;
  }

  HWND src = nullptr;
  BOOL client_only = FALSE;
  AcquireSRWLockShared(&g_thumb_lock);
  for (DWM_THUMBNAIL_NODE *cur = g_thumbs; cur; cur = cur->Next) {
    if ((HANDLE)cur == thumbnail) {
      src = cur->Source;
      client_only = cur->Props.fSourceClientAreaOnly;
      break;
    }
  }
  ReleaseSRWLockShared(&g_thumb_lock);

  if (!src) {
    return HR_INVALID_HANDLE;
  }
  if (!IsWindow(src)) {
    return HR_INVALID_WINDOW;
  }

  RECT r = {};
  BOOL ok = client_only ? GetClientRect(src, &r) : GetWindowRect(src, &r);
  if (!ok) {
    return HRESULT_FROM_WIN32(GetLastError());
  }
  size->cx = r.right - r.left;
  size->cy = r.bottom - r.top;
  return S_OK;
}

/* the preview is only taken for a window that asked to be shown as an icon, which nothing here shows. */
DWMAPI DwmSetIconicLivePreviewBitmap(HWND hwnd, HBITMAP bitmap, POINT *offset, DWORD flags)
{
    if (!IsWindow(hwnd))
        return HR_INVALID_WINDOW;
    if (!bitmap || (flags & ~1u))
        return E_INVALIDARG;
    return S_OK;
}

typedef struct DWM_COLORIZATION_PARAMS {
  DWORD clrColor;
  DWORD clrAfterGlow;
  DWORD nIntensity;
  DWORD clrAfterGlowBalance;
  DWORD clrBlurBalance;
  DWORD clrGlassReflectionIntensity;
  BOOL fOpaque;
} DWM_COLORIZATION_PARAMS;

static const WCHAR g_dwm_key_path[] = L"Software\\Microsoft\\Windows\\DWM";

static BOOL write_user_dword(HANDLE key, LPCWSTR name, DWORD value)
{
  UNICODE_STRING value_name;
  RtlInitUnicodeString(&value_name, name);
  return NT_SUCCESS(
    NtSetValueKey(key, &value_name, 0, REG_DWORD, &value, sizeof(value)));
}

static void delete_user_value(HANDLE key, LPCWSTR name)
{
  UNICODE_STRING value_name;
  RtlInitUnicodeString(&value_name, name);
  NtDeleteValueKey(key, &value_name);
}

DWMAPI DwmpGetColorizationParameters(DWM_COLORIZATION_PARAMS *params)
{
  if (!params) {
    return E_INVALIDARG;
  }

  DWORD color = 0xC40078D7;
  DWORD afterglow = 0xC40078D7;
  DWORD balance = 89;
  DWORD afterglow_balance = 10;
  DWORD blur_balance = 1;
  DWORD enable_color = 1;
  DWORD glass_attr = 0;

  read_user_dword(g_dwm_key_path, L"ColorizationColor", &color);
  read_user_dword(g_dwm_key_path, L"ColorizationAfterglow", &afterglow);
  read_user_dword(g_dwm_key_path, L"ColorizationColorBalance", &balance);
  read_user_dword(
    g_dwm_key_path, L"ColorizationAfterglowBalance", &afterglow_balance);
  read_user_dword(g_dwm_key_path, L"ColorizationBlurBalance", &blur_balance);
  read_user_dword(
    g_dwm_key_path, L"EnableWindowColorization", &enable_color);
  read_user_dword(
    g_dwm_key_path, L"ColorizationGlassAttribute", &glass_attr);

  if (balance > 100) {
    balance = 100;
  }
  if (afterglow_balance > 100) {
    afterglow_balance = 100;
  }
  if (blur_balance > 100) {
    blur_balance = 100;
  }

  params->clrColor = color;
  params->clrAfterGlow = afterglow;
  params->nIntensity = balance;
  params->clrAfterGlowBalance = afterglow_balance;
  params->clrBlurBalance = blur_balance;
  params->clrGlassReflectionIntensity = enable_color ? 1 : 0;
  params->fOpaque = (BOOL)glass_attr;
  return S_OK;
}

DWMAPI DwmpSetColorizationParameters(
  const DWM_COLORIZATION_PARAMS *params, UINT unknown)
{
  if (!params) {
    return E_INVALIDARG;
  }

  HANDLE root = nullptr;
  NTSTATUS st = RtlOpenCurrentUser(KEY_WRITE, &root);
  if (!NT_SUCCESS(st)) {
    return HRESULT_FROM_WIN32(RtlNtStatusToDosError(st));
  }

  UNICODE_STRING path;
  RtlInitUnicodeString(&path, g_dwm_key_path);

  OBJECT_ATTRIBUTES oa;
  InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE, root, nullptr);

  HANDLE key = nullptr;
  st = NtCreateKey(
    &key, KEY_SET_VALUE, &oa, 0, nullptr, REG_OPTION_NON_VOLATILE, nullptr);
  NtClose(root);
  if (!NT_SUCCESS(st)) {
    return HRESULT_FROM_WIN32(RtlNtStatusToDosError(st));
  }

  write_user_dword(key, L"ColorizationColor", params->clrColor);
  write_user_dword(key, L"ColorizationAfterglow", params->clrAfterGlow);
  write_user_dword(key, L"ColorizationColorBalance", params->nIntensity);
  write_user_dword(
    key, L"ColorizationAfterglowBalance", params->clrAfterGlowBalance);
  write_user_dword(key, L"ColorizationBlurBalance", params->clrBlurBalance);
  write_user_dword(
    key,
    L"EnableWindowColorization",
    params->clrGlassReflectionIntensity ? 1 : 0);
  write_user_dword(
    key, L"ColorizationGlassAttribute", (DWORD)params->fOpaque);

  NtClose(key);
  return S_OK;
}

DWMAPI DwmpResetColorizationParameters(void)
{
  HANDLE root = nullptr;
  if (!NT_SUCCESS(RtlOpenCurrentUser(KEY_WRITE, &root))) {
    return S_OK;
  }

  UNICODE_STRING path;
  RtlInitUnicodeString(&path, g_dwm_key_path);

  OBJECT_ATTRIBUTES oa;
  InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE, root, nullptr);

  HANDLE key = nullptr;
  if (NT_SUCCESS(NtOpenKey(&key, KEY_SET_VALUE, &oa))) {
    delete_user_value(key, L"ColorizationColor");
    delete_user_value(key, L"ColorizationColorBalance");
    delete_user_value(key, L"ColorizationAfterglow");
    delete_user_value(key, L"ColorizationAfterglowBalance");
    delete_user_value(key, L"ColorizationBlurBalance");
    delete_user_value(key, L"EnableWindowColorization");
    NtClose(key);
  }

  NtClose(root);
  return S_OK;
}

DWMAPI DwmpSetBlurredWallpaperSurface(PVOID surface, const RECT *rect)
{
  if (surface && !rect) {
    return E_INVALIDARG;
  }

  return S_OK;
}

typedef struct DWM_CONTACT_STATE {
  DWORD PointerId;
  DWORD ShowFlags;
  BOOL Tethered;
  POINT TetherPoint;
} DWM_CONTACT_STATE;

static SRWLOCK g_contact_lock = SRWLOCK_INIT;
static DWM_CONTACT_STATE g_contacts[16];
static UINT g_contact_count;

static DWM_CONTACT_STATE *find_or_alloc_contact(DWORD pointer_id)
{
  for (UINT i = 0; i < g_contact_count; i++) {
    if (g_contacts[i].PointerId == pointer_id) {
      return &g_contacts[i];
    }
  }

  UINT slot = g_contact_count < RTL_NUMBER_OF(g_contacts)
                ? g_contact_count++
                : 0;
  memset(&g_contacts[slot], 0, sizeof(g_contacts[slot]));
  g_contacts[slot].PointerId = pointer_id;
  return &g_contacts[slot];
}

DWMAPI DwmRenderGesture(
  DWORD gt, UINT count, const DWORD *pointer_ids, const POINT *points)
{
  if (!pointer_ids || !points || count < 1 || count > 2) {
    return E_INVALIDARG;
  }

  if ((count == 2 && gt != 10) || (count == 1 && gt == 10)) {
    return E_INVALIDARG;
  }

  AcquireSRWLockExclusive(&g_contact_lock);
  for (UINT i = 0; i < count; i++) {
    DWM_CONTACT_STATE *c = find_or_alloc_contact(pointer_ids[i]);
    c->TetherPoint = points[i];
  }
  ReleaseSRWLockExclusive(&g_contact_lock);
  return S_OK;
}

DWMAPI DwmShowContact(DWORD pointer_id, DWORD show_contact)
{
  AcquireSRWLockExclusive(&g_contact_lock);
  DWM_CONTACT_STATE *c = find_or_alloc_contact(pointer_id);
  c->ShowFlags = show_contact;
  ReleaseSRWLockExclusive(&g_contact_lock);
  return S_OK;
}

DWMAPI DwmTetherContact(DWORD pointer_id, BOOL enable, POINT tether_point)
{
  AcquireSRWLockExclusive(&g_contact_lock);
  DWM_CONTACT_STATE *c = find_or_alloc_contact(pointer_id);
  c->Tethered = enable ? TRUE : FALSE;
  c->TetherPoint = tether_point;
  ReleaseSRWLockExclusive(&g_contact_lock);
  return S_OK;
}

DWMAPI DwmTetherTextContact(
  DWORD pointer_id, BOOL enable, POINT tether_point, DWORD flags)
{
  return DwmTetherContact(pointer_id, enable, tether_point);
}

DWMAPI DwmTransitionOwnedWindow(HWND hwnd, DWORD target)
{
  if (!IsWindow(hwnd) || target > 1) {
    return E_INVALIDARG;
  }
  return S_OK;
}

DWMAPI DwmGetTransportAttributes(BOOL *is_remoting, BOOL *is_connected,
                                 DWORD *generation)
{
  if (!is_remoting || !is_connected || !generation) {
    return E_INVALIDARG;
  }
  *is_remoting = FALSE;
  *is_connected = FALSE;
  *generation = 0;
  return S_OK;
}

DWMAPI DwmGetUnmetTabRequirements(HWND app_window, DWORD *value)
{
  if (!value) {
    return E_INVALIDARG;
  }
  if (app_window && !IsWindow(app_window)) {
    return HR_INVALID_WINDOW;
  }
  *value = 0;
  return S_OK;
}

DWMAPI DwmAttachMilContent(HWND hwnd)
{
  if (!IsWindow(hwnd)) {
    return HR_INVALID_WINDOW;
  }

  store_margins(hwnd, L"DwmMilAttached", 1);
  return S_OK;
}

DWMAPI DwmDetachMilContent(HWND hwnd)
{
  if (!IsWindow(hwnd)) {
    return HR_INVALID_WINDOW;
  }

  RemovePropW(hwnd, L"DwmMilAttached");
  return S_OK;
}

DWMAPI DwmGetGraphicsStreamClient(UINT index, PVOID client_uuid)
{
  if (!client_uuid) {
    return E_INVALIDARG;
  }

  memset(client_uuid, 0, 16);
  return index == 0 ? HRESULT_FROM_WIN32(ERROR_NO_MORE_ITEMS) : E_INVALIDARG;
}

DWMAPI DwmGetGraphicsStreamTransformHint(UINT index, PVOID transform)
{
  if (!transform) {
    return E_INVALIDARG;
  }

  memset(transform, 0, 16 * sizeof(float));
  return index == 0 ? HRESULT_FROM_WIN32(ERROR_NO_MORE_ITEMS) : E_INVALIDARG;
}

DWMAPI DwmSetDxFrameDuration(HWND hwnd, INT refreshes)
{
  if (!IsWindow(hwnd)) {
    return HR_INVALID_WINDOW;
  }
  store_margins(hwnd, L"DwmDxFrameDuration", (ULONG_PTR)(refreshes + 1));
  return S_OK;
}

DWMAPI DwmModifyPreviousDxFrameDuration(
  HWND hwnd, INT refreshes, BOOL relative)
{
  if (!IsWindow(hwnd)) {
    return HR_INVALID_WINDOW;
  }
  ULONG_PTR prev = (ULONG_PTR)GetPropW(hwnd, L"DwmDxFrameDuration");
  INT next = relative ? ((INT)(prev ? prev - 1 : 0) + refreshes) : refreshes;
  store_margins(hwnd, L"DwmDxFrameDuration", (ULONG_PTR)(next + 1));
  return S_OK;
}

DWMAPI DwmSetPresentParameters(HWND hwnd, PVOID params)
{
  if (!IsWindow(hwnd)) {
    return HR_INVALID_WINDOW;
  }
  if (!params) {
    return E_INVALIDARG;
  }
  return S_OK;
}

DWMAPI DwmpDxgiIsThreadDesktopComposited(BOOL *composited)
{
  if (!composited) {
    return E_INVALIDARG;
  }
  *composited = TRUE;
  return S_OK;
}

static volatile LONG g_dda_support_enabled;

DWMAPI DwmpEnableDDASupport(void)
{
  InterlockedExchange(&g_dda_support_enabled, 1);
  return S_OK;
}

DWMAPI DwmpAllocateSecurityDescriptor(DWORD size, PVOID *sd)
{
  if (!sd || !size) {
    return E_INVALIDARG;
  }
  *sd = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
  return *sd ? S_OK : E_OUTOFMEMORY;
}

DWMAPI DwmpFreeSecurityDescriptor(PVOID *sd)
{
  if (!sd) {
    return E_INVALIDARG;
  }
  if (*sd) {
    HeapFree(GetProcessHeap(), 0, *sd);
    *sd = nullptr;
  }
  return S_OK;
}

DWMAPI DwmpRenderFlick(DWORD flick_type, POINT pt)
{
  if (flick_type > 16) {
    return E_INVALIDARG;
  }

  AcquireSRWLockExclusive(&g_contact_lock);
  DWM_CONTACT_STATE *c = find_or_alloc_contact(0xFFFF0000u | flick_type);
  c->TetherPoint = pt;
  ReleaseSRWLockExclusive(&g_contact_lock);
  return S_OK;
}

DWMAPI DwmpUpdateProxyWindowForCapture(HWND proxy, HWND target)
{
  if (!IsWindow(proxy) || (target && !IsWindow(target))) {
    return HR_INVALID_WINDOW;
  }
  store_margins(proxy, L"DwmCaptureTarget", (ULONG_PTR)target);
  return S_OK;
}

DWMAPI DwmpDxGetWindowSharedSurface(
  HWND hwnd, LUID adapter, HMONITOR monitor, DWORD flags, DWORD *format,
  HANDLE *surface, LUID *update_id)
{
  if (surface) {
    *surface = nullptr;
  }
  if (!IsWindow(hwnd)) {
    return HR_INVALID_WINDOW;
  }
  return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

DWMAPI DwmpDxUpdateWindowSharedSurface(
  HWND hwnd, ULONG_PTR surface, ULONG_PTR dirty, ULONG_PTR a3, ULONG_PTR a4,
  ULONG_PTR a5)
{
  if (!IsWindow(hwnd)) {
    return HR_INVALID_WINDOW;
  }
  return S_OK;
}

DWMAPI DwmpIsCompositionCapable(HWND hwnd, BOOL *capable)
{
  (void)hwnd;

  if (!capable) {
    return E_INVALIDARG;
  }

  *capable = TRUE;
  return S_OK;
}

static volatile LONG g_dwm_active_objects;

DWMAPI DllCanUnloadNow(void)
{
  return InterlockedCompareExchange(&g_dwm_active_objects, 0, 0) == 0
    ? S_OK
    : S_FALSE;
}

DWMAPI DllGetClassObject(const void *clsid, const void *riid, void **object)
{
  if (!object) {
    return E_POINTER;
  }
  *object = nullptr;
  if (!clsid || !riid) {
    return E_INVALIDARG;
  }
  return (HRESULT)0x80040111L;
}
