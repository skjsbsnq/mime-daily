/*
 * dcomp.dll exports besides devices: surface handles, the compositor clock and
 * its statistics, which follow the display's blanks on the performance counter.
 * frames are numbered by the blank they start at.
 */
#include "dcomp_private.h"
#include <mime/display_config.h>

int _fltused = 0x9875;

static LONG g_live_devices;

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved) { return TRUE; }

void DcObjectCountChange(LONG delta) { InterlockedExchangeAdd(&g_live_devices, delta); }

/* ------------------------------------------------------------------ devices */

static HRESULT create_device(UINT version, IUnknown *rendering_device, REFIID iid, void **out)
{
    DcDevice *device;
    HRESULT hr = DcDeviceCreate(version, rendering_device, &device);
    if (FAILED(hr)) {
        *out = nullptr;
        return hr;
    }
    /* the device's own query decides by version what it offers. */
    hr = DcDeviceQuery(device, iid, out);
    DcDeviceRelease(device);
    if (FAILED(hr))
        *out = nullptr;
    return hr;
}

DCOMPAPI HRESULT WINAPI DCompositionCreateDevice(IDXGIDevice *dxgi_device, REFIID iid, void **out)
{
    if (!out)
        return E_INVALIDARG;
    *out = nullptr;
    if (!iid)
        return E_INVALIDARG;
    return create_device(0, (IUnknown *)dxgi_device, iid, out);
}

DCOMPAPI HRESULT WINAPI DCompositionCreateDevice2(IUnknown *rendering_device, REFIID iid, void **out)
{
    if (!out)
        return E_INVALIDARG;
    *out = nullptr;
    if (!iid)
        return E_INVALIDARG;
    return create_device(1, rendering_device, iid, out);
}

DCOMPAPI HRESULT WINAPI DCompositionCreateDevice3(IUnknown *rendering_device, REFIID iid, void **out)
{
    if (!out)
        return E_INVALIDARG;
    *out = nullptr;
    if (!iid)
        return E_INVALIDARG;
    return create_device(2, rendering_device, iid, out);
}

/* ------------------------------------------------------------------ surface handles */

/*
 * a handle is a section whose first bytes mark it as a composition surface.
 * it can be duplicated into another process, which finds the surface through
 * those bytes.
 */
#define SURFACE_HANDLE_MAGIC 0x53434D44u

DCOMPAPI HRESULT WINAPI DCompositionCreateSurfaceHandle(DWORD access, SECURITY_ATTRIBUTES *attributes, HANDLE *handle)
{
    if (!handle)
        return E_INVALIDARG;
    *handle = nullptr;
    if (!access)
        return E_ACCESSDENIED_HR;
    SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, FALSE};
    if (attributes) {
        sa.lpSecurityDescriptor = attributes->lpSecurityDescriptor;
        sa.bInheritHandle = attributes->bInheritHandle;
    }
    HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, 4096, nullptr);
    if (!section)
        return HRESULT_FROM_WIN32(GetLastError());
    UINT32 *view = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, 4096);
    if (!view) {
        HRESULT hr = HRESULT_FROM_WIN32(GetLastError());
        CloseHandle(section);
        return hr;
    }
    static volatile LONG serial;
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    view[0] = SURFACE_HANDLE_MAGIC;
    view[1] = GetCurrentProcessId();
    view[2] = (UINT32)InterlockedIncrement(&serial);
    view[3] = (UINT32)counter.LowPart;
    UnmapViewOfFile(view);
    *handle = section;
    return S_OK;
}

/* ------------------------------------------------------------------ the rest of the exports */

DCOMPAPI HRESULT WINAPI DCompositionAttachMouseWheelToHwnd(IDCompositionVisual *visual, HWND hwnd, BOOL enable)
{
    if (!visual || (hwnd && !IsWindow(hwnd)))
        return E_INVALIDARG;
    return S_OK;
}

DCOMPAPI HRESULT WINAPI DCompositionAttachMouseDragToHwnd(IDCompositionVisual *visual, HWND hwnd, BOOL enable)
{
    if (!visual || (hwnd && !IsWindow(hwnd)))
        return E_INVALIDARG;
    return S_OK;
}

static volatile LONG g_dcomp_mmcss;
static volatile LONG g_dcomp_dda;
static volatile LONG g_dcomp_boost;

DCOMPAPI DWORD WINAPI DCompositionWaitForCompositorClock(
  UINT count, const HANDLE *handles, DWORD timeout);

DCOMPAPI HRESULT WINAPI DwmEnableMMCSS(BOOL enable)
{
  InterlockedExchange(&g_dcomp_mmcss, enable ? 1 : 0);
  return S_OK;
}

DCOMPAPI HRESULT WINAPI DwmFlush(void)
{
  DCompositionWaitForCompositorClock(0, nullptr, 100);
  return S_OK;
}

DCOMPAPI HRESULT WINAPI DwmpEnableDDASupport(void)
{
  InterlockedExchange(&g_dcomp_dda, 1);
  return S_OK;
}

DCOMPAPI HRESULT WINAPI DllCanUnloadNow(void) { return g_live_devices ? S_FALSE : S_OK; }

DCOMPAPI HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void **out)
{
    if (out)
        *out = nullptr;
    return CLASS_E_CLASSNOTAVAILABLE;
}

/* the classes of Windows.UI.Composition, as Windows serves them from this dll. */
DCOMPAPI HRESULT WINAPI DllGetActivationFactory(void *class_id, void **factory)
{
    if (!factory)
        return E_POINTER;
    *factory = nullptr;
#ifdef _WIN64
    return DcWucFactory(class_id, factory);
#else
    return CLASS_E_CLASSNOTAVAILABLE;
#endif
}

/* the presentation manager is not supported. */
DCOMPAPI HRESULT WINAPI CreatePresentationFactory(IUnknown *device, REFIID iid, void **factory)
{
    if (factory)
        *factory = nullptr;
    return E_NOTIMPL;
}

/* ------------------------------------------------------------------ time and statistics */

UINT64 DcNow(void)
{
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    return (UINT64)counter.QuadPart;
}

UINT64 DcFrequency(void)
{
    static UINT64 frequency;
    if (!frequency) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        frequency = (UINT64)f.QuadPart;
    }
    return frequency;
}

/* older frames drop out of the statistics, as the dwm keeps only a few seconds. */
#define FRAME_HISTORY 512

static void frame_range(const MIME_VBLANK *vblank, UINT64 *first, UINT64 *last)
{
    UINT64 current = MimeVblankIndex(vblank, DcNow());
    *first = current > FRAME_HISTORY ? current - FRAME_HISTORY : 0;
    *last = current + 1;
}

DCOMPAPI HRESULT WINAPI DCompositionGetFrameId(COMPOSITION_FRAME_ID_TYPE type, COMPOSITION_FRAME_ID *frame_id)
{
    if (!frame_id)
        return E_INVALIDARG;
    if ((UINT)type > COMPOSITION_FRAME_ID_COMPLETED)
        return E_INVALIDARG;
    MIME_VBLANK vblank;
    MimeVblankInfo(&vblank);
    UINT64 current = MimeVblankIndex(&vblank, DcNow());
    /* the frame being made is next, the one at the last blank is confirmed, the one before it completed. */
    switch (type) {
    case COMPOSITION_FRAME_ID_CREATED:
        *frame_id = current + 1;
        break;
    case COMPOSITION_FRAME_ID_CONFIRMED:
        *frame_id = current;
        break;
    default:
        *frame_id = current ? current - 1 : 0;
        break;
    }
    return S_OK;
}

/* User32 exposes the public path and mode layouts through untyped buffers. */
WINUSERAPI LONG WINAPI QueryDisplayConfig(UINT flags, UINT *paths, void *path_data, UINT *modes,
                                           void *mode_data, UINT *topology);

typedef struct DcDisplayPath {
    struct {
        LUID adapterId;
        UINT id, modeInfoIdx, statusFlags;
    } source;
    struct {
        LUID adapterId;
        UINT id, modeInfoIdx, technology, rotation, scaling;
        UINT refreshNumerator, refreshDenominator, scanLineOrdering;
        BOOL available;
        UINT statusFlags;
    } target;
    UINT flags;
} DcDisplayPath;

typedef struct DcDisplayMode {
    UINT type, id;
    LUID adapterId;
    union {
        struct {
            UINT width, height, pixelFormat;
            POINTL position;
        } source;
        UINT64 signal[6];
    };
} DcDisplayMode;

static_assert(sizeof(DcDisplayPath) == 72 && sizeof(DcDisplayMode) == 64, "QueryDisplayConfig buffers");

static BOOL same_adapter(LUID a, LUID b)
{
    return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
}

/* The compositor clock follows the primary source. Request the maximum active
 * set in one call so a display change cannot invalidate a prior size query. */
static HRESULT target_id(COMPOSITION_TARGET_ID *id)
{
    DcDisplayPath paths[MIME_USER_MAX_MONITORS];
    DcDisplayMode modes[2 * MIME_USER_MAX_MONITORS];
    UINT count = RTL_NUMBER_OF(paths), mode_count = RTL_NUMBER_OF(modes);
    LONG error = QueryDisplayConfig(MIME_QDC_ACTIVE, &count, paths, &mode_count, modes, nullptr);
    if (error != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(error);
    if (count > RTL_NUMBER_OF(paths) || mode_count > RTL_NUMBER_OF(modes))
        return E_FAIL;
    for (UINT i = 0; i < count; i++) {
        const DcDisplayPath *path = &paths[i];
        if (!(path->flags & 1) || !path->target.available || path->source.modeInfoIdx >= mode_count)
            continue;
        const DcDisplayMode *mode = &modes[path->source.modeInfoIdx];
        if (mode->type != 1 || mode->id != path->source.id || !same_adapter(mode->adapterId, path->source.adapterId) ||
            mode->source.position.x || mode->source.position.y)
            continue;
        *id = (COMPOSITION_TARGET_ID){.adapterLuid = path->source.adapterId,
                                      .vidPnSourceId = path->source.id,
                                      .uniqueId = path->target.id};
        return S_OK;
    }
    return S_FALSE;
}

DCOMPAPI HRESULT WINAPI DCompositionGetStatistics(COMPOSITION_FRAME_ID frame_id, COMPOSITION_FRAME_STATS *stats,
                                                  UINT target_count, COMPOSITION_TARGET_ID *targets,
                                                  UINT *actual_target_count)
{
    MIME_VBLANK vblank;
    MimeVblankInfo(&vblank);
    UINT64 first, last;
    frame_range(&vblank, &first, &last);
    if (frame_id < first || frame_id > last)
        return E_INVALIDARG;
    if (actual_target_count || (targets && target_count)) {
        COMPOSITION_TARGET_ID current;
        HRESULT hr = target_id(&current);
        if (actual_target_count)
            *actual_target_count = hr == S_OK ? 1 : 0;
        if (FAILED(hr))
            return hr;
        if (hr == S_OK && targets && target_count)
            targets[0] = current;
    }
    if (stats) {
        stats->startTime = MimeVblankTime(&vblank, frame_id);
        stats->targetTime = stats->startTime + vblank.period;
        stats->framePeriod = vblank.period;
    }
    return S_OK;
}

DCOMPAPI HRESULT WINAPI DCompositionGetTargetStatistics(COMPOSITION_FRAME_ID frame_id,
                                                        const COMPOSITION_TARGET_ID *target,
                                                        COMPOSITION_TARGET_STATS *stats)
{
    if (!target || !stats)
        return E_INVALIDARG;
    MIME_VBLANK vblank;
    MimeVblankInfo(&vblank);
    UINT64 first, last;
    frame_range(&vblank, &first, &last);
    if (frame_id < first || frame_id > last)
        return E_INVALIDARG;
    COMPOSITION_TARGET_ID current;
    HRESULT hr = target_id(&current);
    if (FAILED(hr))
        return hr;
    if (hr != S_OK || !same_adapter(target->adapterLuid, current.adapterLuid) ||
        target->vidPnSourceId != current.vidPnSourceId || target->uniqueId != current.uniqueId)
        return E_INVALIDARG;
    memset(stats, 0, sizeof(*stats));
    UINT64 time = MimeVblankTime(&vblank, frame_id);
    stats->presentTime = time;
    stats->vblankDuration = vblank.period;
    stats->presented.presentCount = stats->completed.presentCount = (UINT)frame_id;
    stats->presented.refreshCount = stats->completed.refreshCount = (UINT)frame_id;
    stats->presented.virtualRefreshCount = stats->completed.virtualRefreshCount = (UINT)frame_id;
    stats->presented.time = stats->completed.time = time;
    return S_OK;
}

DCOMPAPI HRESULT WINAPI DCompositionBoostCompositorClock(BOOL enable)
{
  if (enable) {
    InterlockedIncrement(&g_dcomp_boost);
  }
  else {
    LONG cur = InterlockedCompareExchange(&g_dcomp_boost, 0, 0);

    if (cur > 0) {
      InterlockedDecrement(&g_dcomp_boost);
    }
  }

  return S_OK;
}

/*
 * waits for the compositor clock, which ticks at each blank, or for a handle.
 * returns the index of the signaled handle, or count when the clock ticked.
 */
DCOMPAPI DWORD WINAPI DCompositionWaitForCompositorClock(UINT count, const HANDLE *handles, DWORD timeout)
{
    if (count > MAXIMUM_WAIT_OBJECTS || (count && !handles)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return WAIT_FAILED;
    }
    MIME_VBLANK vblank;
    MimeVblankInfo(&vblank);
    UINT64 now = DcNow();
    UINT64 next = MimeVblankTime(&vblank, MimeVblankIndex(&vblank, now) + 1);
    UINT64 wait = (next - now) * 1000 / vblank.frequency + 1;
    if (timeout != INFINITE && timeout < wait) {
        DWORD result = count ? WaitForMultipleObjectsEx(count, handles, FALSE, timeout, FALSE) : (Sleep(timeout), WAIT_TIMEOUT);
        return result;
    }
    /* the tick is waited for on a fine timer: a timeout in milliseconds is as coarse as the clock of the system. */
    if (!count) {
        MimeSleepUntil(next);
        return WAIT_OBJECT_0;
    }
    HANDLE all[MAXIMUM_WAIT_OBJECTS];
    HANDLE timer = count < MAXIMUM_WAIT_OBJECTS
                       ? CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)
                       : nullptr;
    LARGE_INTEGER due = {.QuadPart = -(LONGLONG)((next - now) * 10000000 / vblank.frequency) - 1};
    DWORD result;
    if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
        memcpy(all, handles, count * sizeof(HANDLE));
        all[count] = timer;
        result = WaitForMultipleObjectsEx(count + 1, all, FALSE, INFINITE, FALSE);
    } else {
        result = WaitForMultipleObjectsEx(count, handles, FALSE, (DWORD)wait, FALSE);
        if (result == WAIT_TIMEOUT)
            result = WAIT_OBJECT_0 + count;
    }
    if (timer)
        CloseHandle(timer);
    return result;
}

/* ------------------------------------------------------------------ status codes */

/* maps dwm statuses to HRESULTs the way dcomp.dll does. */
HRESULT DcResultFromStatus(LONG status)
{
    switch (status) {
    case 0:
        return S_OK;
    case (LONG)0xC0000022:
        return E_ACCESSDENIED_HR;
    case (LONG)0xC0000024:
    case (LONG)0xC0000008:
        return E_HANDLE_HR;
    case (LONG)0xC0000017:
        return E_OUTOFMEMORY;
    case (LONG)0x803E0006:
        return DCOMPOSITION_ERROR_WINDOW_ALREADY_COMPOSED;
    case (LONG)0xC0000001:
        return E_FAIL;
    case (LONG)0xC0000002:
        return E_NOTIMPL;
    case (LONG)0xC000000D:
    case (LONG)0xC00000BB:
        return E_INVALIDARG;
    default:
        return (HRESULT)((ULONG)status | 0x10000000);
    }
}

static volatile LONG g_dcomp_process_flag;
static volatile LONG g_dcomp_luid_seq;

HRESULT WINAPI DCompOpenSharedSurfaceHandle(
  HANDLE surface_handle, HANDLE *out_handle)
{
  if (!surface_handle || !out_handle) {
    return E_INVALIDARG;
  }

  *out_handle = nullptr;
  HANDLE proc = GetCurrentProcess();

  if (!DuplicateHandle(
        proc, surface_handle, proc, out_handle, 0, FALSE,
        DUPLICATE_SAME_ACCESS)) {
    return HRESULT_FROM_WIN32(GetLastError());
  }

  return S_OK;
}

HRESULT WINAPI DCompCreateSharedResourceFromHwnd(
  HWND hwnd, LUID *out_luid, HANDLE *out_handle)
{
  if (!out_luid || !out_handle) {
    return E_INVALIDARG;
  }

  out_luid->LowPart = 0;
  out_luid->HighPart = 0;
  *out_handle = nullptr;

  if (!hwnd || !IsWindow(hwnd)) {
    return E_INVALIDARG;
  }

  HANDLE raw = nullptr;
  HRESULT hr = DCompositionCreateSurfaceHandle(
    GENERIC_ALL, nullptr, &raw);

  if (FAILED(hr)) {
    return hr;
  }

  hr = DCompOpenSharedSurfaceHandle(raw, out_handle);
  CloseHandle(raw);

  if (SUCCEEDED(hr)) {
    out_luid->LowPart = (DWORD)InterlockedIncrement(&g_dcomp_luid_seq);
    out_luid->HighPart = 0;
  }

  return hr;
}

HRESULT WINAPI DCompSetProcessFlag(DWORD flag)
{
  InterlockedExchange(&g_dcomp_process_flag, (LONG)flag);
  return S_OK;
}
