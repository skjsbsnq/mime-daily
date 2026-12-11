/*
 * display modes and gamma ramps. the host display is the one real mode, but a program may switch to the smaller
 * sizes and 8, 16 or 32 bit modes windows lists. the host scales a fullscreen window of a smaller mode to its
 * screen like a monitor would, and drawing stays 32 bits. like windows, a CDS_FULLSCREEN mode reverts when the
 * process that set it ends.
 */
#include "win32k.h"
#include <mime/win32/winspool.h>
#include <mime/display_modes.h>
#include <mime/display_config.h>

static struct {
    BOOLEAN active;
    DWORD width, height, bits;
    HANDLE owner; /* a temporary mode reverts when this process ends. */
} g_mode;

static LONG g_native_width, g_native_height;

/* modes in windows' order: by bits, then width, then height, each size up to the native one. */
static BOOLEAN mode_at(DWORD index, DWORD *width, DWORD *height, DWORD *bits)
{
    static const DWORD BITS[] = {8, 16, 32};
    DWORD n = 0;
    for (ULONG b = 0; b < RTL_NUMBER_OF(BITS); b++) {
        BOOLEAN native_done = FALSE;
        for (ULONG i = 0; i <= RTL_NUMBER_OF(MIME_DISPLAY_RESOLUTIONS); i++) {
            DWORD w, h;
            if (i < RTL_NUMBER_OF(MIME_DISPLAY_RESOLUTIONS)) {
                w = MIME_DISPLAY_RESOLUTIONS[i].width;
                h = MIME_DISPLAY_RESOLUTIONS[i].height;
                if ((LONG)w > g_native_width || (LONG)h > g_native_height)
                    continue;
                if ((LONG)w == g_native_width && (LONG)h == g_native_height)
                    native_done = TRUE;
            } else {
                if (native_done)
                    break;
                w = (DWORD)g_native_width;
                h = (DWORD)g_native_height;
            }
            if (n++ == index) {
                *width = w;
                *height = h;
                *bits = BITS[b];
                return TRUE;
            }
        }
    }
    return FALSE;
}

static BOOLEAN mode_exists(DWORD width, DWORD height, DWORD bits)
{
    DWORD w, h, b;
    for (DWORD i = 0; mode_at(i, &w, &h, &b); i++)
        if (w == width && h == height && b == bits)
            return TRUE;
    return FALSE;
}

/* W32Display comes in as the host display. a set mode replaces its size, and the work area becomes the whole screen. */
void DisplayApplyMode(void)
{
    g_native_width = W32Display.Width;
    g_native_height = W32Display.Height;
    if (g_mode.active && ((LONG)g_mode.width > g_native_width || (LONG)g_mode.height > g_native_height))
        g_mode.active = FALSE;
    W32Display.Bits = 32;
    if (!g_mode.active)
        return;
    W32Display.Width = (LONG)g_mode.width;
    W32Display.Height = (LONG)g_mode.height;
    W32Display.Work = (RECT){0, 0, W32Display.Width, W32Display.Height};
    W32Display.Bits = g_mode.bits;
}

static void set_mode(BOOLEAN active, DWORD width, DWORD height, DWORD bits, HANDLE owner)
{
    BOOLEAN changed = active != g_mode.active ||
                      (active && (width != g_mode.width || height != g_mode.height || bits != g_mode.bits));
    g_mode.active = active;
    g_mode.width = width;
    g_mode.height = height;
    g_mode.bits = bits;
    g_mode.owner = owner;
    if (changed)
        MetricsDisplayChanged();
}

static void gamma_process_exited(HANDLE pid);

void DisplayProcessExited(HANDLE pid)
{
    if (g_mode.active && g_mode.owner && g_mode.owner == pid)
        set_mode(FALSE, 0, 0, 0, nullptr);
    gamma_process_exited(pid);
}

/* no name means the primary monitor, -1 means the name is no monitor's. */
static LONG device_monitor(PUNICODE_STRING user_device)
{
    PWSTR device;
    SIZE_T chars;
    if (!NT_SUCCESS(W32CaptureString(user_device, &device, &chars)))
        return -1;
    LONG index = -1;
    if (!device || !chars)
        index = 0;
    else if (chars < 32)
        index = MonitorFromDeviceName(device);
    W32Free(device);
    return index;
}

static void fill(DEVMODEW *m, LONG monitor, DWORD width, DWORD height, DWORD bits)
{
    MIME_MONITOR_INFO info;
    memset(m, 0, sizeof(*m));
    if (MonitorGet((ULONG)monitor, &info))
        memcpy(m->dmDeviceName, info.Device, sizeof(m->dmDeviceName) < sizeof(info.Device) ? sizeof(m->dmDeviceName) : sizeof(info.Device));
    m->dmSpecVersion = DM_SPECVERSION;
    m->dmSize = sizeof(*m);
    m->dmFields = DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFLAGS | DM_DISPLAYFREQUENCY | DM_POSITION |
                  DM_DISPLAYORIENTATION | DM_DISPLAYFIXEDOUTPUT;
    m->dmBitsPerPel = bits;
    m->dmPelsWidth = width;
    m->dmPelsHeight = height;
    m->dmDisplayFrequency = info.RefreshHz ? info.RefreshHz : W32Display.RefreshHz;
    m->dmPosition = (POINTL){info.Rect.left, info.Rect.top};
}

/* ENUM_REGISTRY_SETTINGS is the mode the system starts in. only the caller's dmSize bytes are written. */
NTSTATUS NTAPI NtUserEnumDisplaySettings(PUNICODE_STRING device, DWORD index, DEVMODEW *user_mode, DWORD flags)
{
    WORD size;
    if (!user_mode || !NT_SUCCESS(MimeCopyFromUser(&size, &user_mode->dmSize, sizeof(size))))
        return STATUS_INVALID_PARAMETER;
    LONG monitor = device_monitor(device);
    if (size < offsetof(DEVMODEW, dmICMMethod) || monitor < 0)
        return STATUS_INVALID_PARAMETER;
    UserEnter();
    DEVMODEW m;
    NTSTATUS status = STATUS_SUCCESS;
    DWORD width, height, bits;
    MIME_MONITOR_INFO info;
    if (!MonitorGet((ULONG)monitor, &info)) {
        status = STATUS_INVALID_PARAMETER;
    } else if (monitor > 0) {
        /* the other monitors only have their own size at 32 bits. */
        if (index == ENUM_CURRENT_SETTINGS || index == ENUM_REGISTRY_SETTINGS || index == 0)
            fill(&m, monitor, (DWORD)(info.Rect.right - info.Rect.left), (DWORD)(info.Rect.bottom - info.Rect.top), 32);
        else
            status = STATUS_INVALID_PARAMETER;
    } else if (index == ENUM_CURRENT_SETTINGS)
        fill(&m, 0, (DWORD)W32Display.Width, (DWORD)W32Display.Height, W32Display.Bits);
    else if (index == ENUM_REGISTRY_SETTINGS)
        fill(&m, 0, (DWORD)g_native_width, (DWORD)g_native_height, 32);
    else if (mode_at(index, &width, &height, &bits))
        fill(&m, 0, width, height, bits);
    else
        status = STATUS_INVALID_PARAMETER;
    UserLeave();
    if (!NT_SUCCESS(status))
        return status;
    m.dmSize = size < sizeof(m) ? size : sizeof(m);
    return MimeCopyToUser(user_mode, &m, m.dmSize);
}

/*
 * fields a mode leaves out keep the current values, and a null mode goes back to the registry mode. the native
 * size at 32 bits is not a mode of its own, just the display.
 */
LONG NTAPI NtUserChangeDisplaySettings(PUNICODE_STRING device, DEVMODEW *user_mode, DWORD flags, PVOID lparam)
{
    /* the result code for a refusal is a guess. */
    if (W32UiLimited(W32_UILIMIT_DISPLAYSETTINGS))
        return DISP_CHANGE_FAILED;
    if (flags & ~(CDS_UPDATEREGISTRY | CDS_TEST | CDS_FULLSCREEN | CDS_GLOBAL | CDS_SET_PRIMARY | CDS_VIDEOPARAMETERS |
                  CDS_ENABLE_UNSAFE_MODES | CDS_DISABLE_UNSAFE_MODES | CDS_RESET | CDS_RESET_EX | CDS_NORESET))
        return DISP_CHANGE_BADFLAGS;
    if ((flags & CDS_GLOBAL) && !(flags & CDS_UPDATEREGISTRY))
        return DISP_CHANGE_BADFLAGS;
    LONG monitor = device_monitor(device);
    if (monitor < 0)
        return DISP_CHANGE_BADPARAM;
    DEVMODEW m = {};
    BOOLEAN reset = !user_mode;
    if (user_mode) {
        WORD size;
        if (!NT_SUCCESS(MimeCopyFromUser(&size, &user_mode->dmSize, sizeof(size))))
            return DISP_CHANGE_BADPARAM;
        if (size < offsetof(DEVMODEW, dmICMMethod))
            return DISP_CHANGE_BADMODE;
        if (!NT_SUCCESS(MimeCopyFromUser(&m, user_mode, size < sizeof(m) ? size : sizeof(m))))
            return DISP_CHANGE_BADPARAM;
    }
    UserEnter();
    LONG result = DISP_CHANGE_SUCCESSFUL;
    if (monitor > 0) {
        /* the other monitors only accept the mode they already have. */
        MIME_MONITOR_INFO info;
        if (!reset && MonitorGet((ULONG)monitor, &info) &&
            (((m.dmFields & DM_PELSWIDTH) && m.dmPelsWidth != (DWORD)(info.Rect.right - info.Rect.left)) ||
             ((m.dmFields & DM_PELSHEIGHT) && m.dmPelsHeight != (DWORD)(info.Rect.bottom - info.Rect.top)) ||
             ((m.dmFields & DM_BITSPERPEL) && m.dmBitsPerPel != 32)))
            result = DISP_CHANGE_BADMODE;
        UserLeave();
        return result;
    }
    DWORD width = (DWORD)W32Display.Width, height = (DWORD)W32Display.Height, bits = W32Display.Bits;
    if (reset) {
        width = (DWORD)g_native_width;
        height = (DWORD)g_native_height;
        bits = 32;
    } else {
        if (m.dmFields & DM_PELSWIDTH)
            width = m.dmPelsWidth;
        if (m.dmFields & DM_PELSHEIGHT)
            height = m.dmPelsHeight;
        if (m.dmFields & DM_BITSPERPEL)
            bits = m.dmBitsPerPel;
        if ((m.dmFields & DM_DISPLAYFREQUENCY) && m.dmDisplayFrequency > 1 &&
            m.dmDisplayFrequency != W32Display.RefreshHz)
            result = DISP_CHANGE_BADMODE;
        if (!mode_exists(width, height, bits))
            result = DISP_CHANGE_BADMODE;
    }
    if (result == DISP_CHANGE_SUCCESSFUL && !(flags & CDS_TEST) && !(flags & CDS_NORESET)) {
        BOOLEAN native = (LONG)width == g_native_width && (LONG)height == g_native_height && bits == 32;
        HANDLE owner = (flags & CDS_FULLSCREEN) ? PsGetCurrentProcessId() : nullptr;
        set_mode(!native, width, height, bits, owner);
    }
    UserLeave();
    (void)lparam;
    return result;
}

/* ------------------------------------------------------------------ gamma */

/*
 * gamma composes like on windows: the gdi ramp belongs to the session and outlives its process, and a fullscreen
 * program's device ramp replaces it until the program drops it or ends. the host applies the result.
 */
#define RAMP_VALUES (3 * 256)

static USHORT g_gdi_ramp[RAMP_VALUES];
static BOOLEAN g_gdi_ramp_set;
static USHORT g_device_ramp[RAMP_VALUES];
static HANDLE g_device_owner;
static USHORT *g_host_ramp; /* contiguous, as the host reads it. */

static void identity_ramp(USHORT *ramp)
{
    for (ULONG c = 0; c < 3; c++)
        for (ULONG i = 0; i < 256; i++)
            ramp[c * 256 + i] = (USHORT)(i * 257);
}

static void apply_gamma(void)
{
    const USHORT *ramp = g_device_owner ? g_device_ramp : g_gdi_ramp_set ? g_gdi_ramp : nullptr;
    if (ramp && !g_host_ramp) {
        PHYSICAL_ADDRESS highest;
        highest.QuadPart = -1;
        g_host_ramp = MmAllocateContiguousMemory(RAMP_VALUES * sizeof(USHORT), highest);
    }
    ULONG64 pa = 0;
    if (ramp && g_host_ramp) {
        memcpy(g_host_ramp, ramp, RAMP_VALUES * sizeof(USHORT));
        pa = (ULONG64)MmGetPhysicalAddress(g_host_ramp).QuadPart;
    }
    HalMimeHypercall(MIME_HC_GAMMA, pa, 0, 0, 0, 0, 0, nullptr);
}

static void gamma_process_exited(HANDLE pid)
{
    if (g_device_owner && g_device_owner == pid) {
        g_device_owner = nullptr;
        apply_gamma();
    }
}

NTSTATUS NTAPI NtGdiMimeGamma(ULONG op, PUSHORT user_ramp)
{
    USHORT ramp[RAMP_VALUES];
    NTSTATUS status;
    if (op == MIME_GAMMA_GET) {
        UserEnter();
        if (g_gdi_ramp_set)
            memcpy(ramp, g_gdi_ramp, sizeof(ramp));
        else
            identity_ramp(ramp);
        UserLeave();
        return MimeCopyToUser(user_ramp, ramp, sizeof(ramp));
    }
    if (op != MIME_GAMMA_SET && op != MIME_GAMMA_DEVICE)
        return STATUS_INVALID_PARAMETER;
    if (op == MIME_GAMMA_SET && !user_ramp)
        return STATUS_INVALID_PARAMETER;
    if (user_ramp && !NT_SUCCESS(status = MimeCopyFromUser(ramp, user_ramp, sizeof(ramp))))
        return status;
    UserEnter();
    HANDLE pid = PsGetCurrentProcessId();
    if (op == MIME_GAMMA_SET) {
        memcpy(g_gdi_ramp, ramp, sizeof(ramp));
        g_gdi_ramp_set = TRUE;
        apply_gamma();
    } else if (user_ramp) {
        memcpy(g_device_ramp, ramp, sizeof(ramp));
        g_device_owner = pid;
        apply_gamma();
    } else {
        gamma_process_exited(pid);
    }
    UserLeave();
    return STATUS_SUCCESS;
}

/*
 * NtGdiGetMonitorID, measured on windows 11: the id of the monitor as EnumDisplayDevices gives it, for a memory dc as
 * for a display one. gdi32 looks the color profile of a dc up by it. a buffer too small for it gets nothing.
 */
BOOL NTAPI NtGdiGetMonitorID(HDC hdc, DWORD bytes, PWSTR user_id)
{
    static const WCHAR id[] = L"MONITOR\\MS_0025\\{4d36e96e-e325-11ce-bfc1-08002be10318}\\0000";
    UserEnter();
    BOOL ok = DcLookup(hdc) != nullptr;
    UserLeave();
    return ok && user_id && bytes >= sizeof(id) && NT_SUCCESS(MimeCopyToUser(user_id, id, sizeof(id)));
}

NTKERNELAPI extern MimeBootInfo *HalBootInfo;

ULONG DisplayAdapterLuid(void)
{
    /* The virtual desktop uses the first boot GPU, with a software adapter when none was found. */
    return HalBootInfo->gpu_count ? MIME_DISPLAY_ADAPTER_LUID : MIME_DISPLAY_ADAPTER_LUID + 8;
}

/* The virtual signal has no blanking interval. Its size, position and refresh
 * follow the current monitor snapshot, including a virtual fullscreen mode. */
static MIME_VIDEO_SIGNAL display_signal(ULONG w, ULONG h, ULONG hz)
{
    return (MIME_VIDEO_SIGNAL){(ULONG64)w * h * hz, h * hz, 1, hz, 1, w, h, w, h, (1u << 16) | 255, 1};
}

static ULONG connector_type(const WCHAR *name)
{
    if (!_wcsnicmp(name, L"eDP", 3))
        return 11;
    if (!_wcsnicmp(name, L"HDMI", 4))
        return 5;
    if (!_wcsnicmp(name, L"DVI", 3))
        return 4;
    if (!_wcsnicmp(name, L"VGA", 3))
        return 0;
    return 10;
}

static BOOLEAN config_kind(ULONG flags)
{
    ULONG kind = flags & 7;
    return kind == MIME_QDC_ALL_PATHS || kind == MIME_QDC_ACTIVE || kind == MIME_QDC_DATABASE;
}

NTSTATUS NTAPI NtUserGetDisplayConfigBufferSizes(ULONG flags, PUINT paths)
{
    UINT count = 0;
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    if (config_kind(flags) && !(flags & ~MIME_QDC_KNOWN)) {
        UserEnter();
        count = MonitorCount();
        UserLeave();
        status = STATUS_SUCCESS;
    }
    if (!NT_SUCCESS(MimeCopyToUser(paths, &count, sizeof(count))))
        return STATUS_ACCESS_VIOLATION;
    return status;
}

NTSTATUS NTAPI NtUserQueryDisplayConfig(ULONG flags, PUINT paths, PVOID output, PULONG topology, ULONG reserved)
{
    if (!config_kind(flags) || (flags & ~MIME_QDC_KNOWN) || !paths || !output ||
        ((flags & 7) == MIME_QDC_DATABASE) != (topology != nullptr) || reserved)
        return STATUS_INVALID_PARAMETER;
    UINT capacity;
    if (!NT_SUCCESS(MimeCopyFromUser(&capacity, paths, sizeof(capacity))))
        return STATUS_ACCESS_VIOLATION;
    if (!capacity)
        return STATUS_INVALID_PARAMETER;
    MIME_DISPLAY_PATH records[MIME_MAX_MONITORS] = {};
    UserEnter();
    UINT count = MonitorCount();
    NTSTATUS status = STATUS_SUCCESS;
    if (count > capacity || count > RTL_NUMBER_OF(records))
        status = STATUS_BUFFER_TOO_SMALL;
    for (ULONG i = 0; NT_SUCCESS(status) && i < count; i++) {
        MIME_MONITOR_INFO m;
        if (!MonitorGet(i, &m)) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        MIME_DISPLAY_PATH *r = &records[i];
        LONG width = m.Rect.right - m.Rect.left, height = m.Rect.bottom - m.Rect.top;
        if (width <= 0 || height <= 0 || !m.RefreshHz || (ULONG)height > ~0u / m.RefreshHz) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        r->Flags = (1ull << 63) | (1ull << 62) | (1ull << 61) | (1ull << 56) | 0x40000830802ull;
        r->Adapter.LowPart = DisplayAdapterLuid();
        r->Source = i;
        r->Target = MIME_DISPLAY_TARGET_BASE + i;
        r->Signal = display_signal(width, height, m.RefreshHz);
        r->Technology = connector_type(m.Name);
        r->ImageSize = r->SourceSize = (SIZE){width, height};
        r->DesktopImage = 1;
        r->ActiveScaling = 1;
        r->DatabaseScaling = 4;
        r->Position = (POINT){m.Rect.left, m.Rect.top};
        r->ImageRegion = (RECT){0, 0, width, height};
    }
    UserLeave();
    if (!NT_SUCCESS(status))
        return status;
    if (!NT_SUCCESS(MimeCopyToUser(output, records, count * sizeof(*records))) ||
        !NT_SUCCESS(MimeCopyToUser(paths, &count, sizeof(count))))
        return STATUS_ACCESS_VIOLATION;
    ULONG kind = count > 1 ? 4 : records[0].Technology == 11 ? 1 : 8;
    return topology ? MimeCopyToUser(topology, &kind, sizeof(kind)) : STATUS_SUCCESS;
}

NTSTATUS NTAPI NtUserDisplayConfigGetDeviceInfo(PVOID user)
{
    struct { ULONG type, size; LUID adapter; UINT id; } h;
    if (!NT_SUCCESS(MimeCopyFromUser(&h, user, sizeof(h))) || h.size < sizeof(h))
        return STATUS_UNSUCCESSFUL;
    static const USHORT sizes[16] = {[1] = 84, [2] = 420, [3] = 80, [6] = 24, [7] = 24,
                                     [9] = 32, [11] = 24, [15] = 36};
    if (h.type >= RTL_NUMBER_OF(sizes) || !sizes[h.type])
        return STATUS_NOT_SUPPORTED;
    if (h.size != sizes[h.type] || h.adapter.HighPart || h.adapter.LowPart != DisplayAdapterLuid())
        return STATUS_INVALID_PARAMETER;
    ULONG i = h.type == 1 ? h.id : h.id - MIME_DISPLAY_TARGET_BASE;
    MIME_MONITOR_INFO m;
    UserEnter();
    BOOLEAN found = MonitorGet(i, &m);
    LONG native_width = g_native_width, native_height = g_native_height;
    UserLeave();
    if (!found)
        return h.type == 1 ? STATUS_UNSUCCESSFUL : STATUS_INVALID_PARAMETER;
    _Alignas(8) UCHAR packet[420] = {};
    memcpy(packet, &h, sizeof(h));
    ULONG *v = (ULONG *)(packet + sizeof(h));
    BOOLEAN hdr = (m.Flags & MIME_MONITORINFOF_HDR) != 0;
    switch (h.type) {
    case 1:
        memcpy(v, m.Device, sizeof(m.Device));
        break;
    case 2:
        v[1] = connector_type(m.Name);
        v[3] = i;
        memcpy(packet + 36, m.Name, sizeof(m.Name));
        _snwprintf((PWCHAR)(packet + 164), 127,
                   L"\\\\?\\DISPLAY#MS_0025#5&2f3c1a9b&0&UID%04u#{e6f07b5f-ee97-4a90-b076-33f57bf4eaa7}", i);
        break;
    case 3: {
        LONG w = i ? m.Rect.right - m.Rect.left : native_width;
        LONG hgt = i ? m.Rect.bottom - m.Rect.top : native_height;
        if (w <= 0 || hgt <= 0 || !m.RefreshHz || (ULONG)hgt > ~0u / m.RefreshHz)
            return STATUS_UNSUCCESSFUL;
        v[0] = w;
        v[1] = hgt;
        MIME_VIDEO_SIGNAL signal = display_signal(w, hgt, m.RefreshHz);
        memcpy(packet + 32, &signal, sizeof(signal));
        break;
    }
    case 6: v[0] = connector_type(m.Name); break;
    case 7: break; /* virtual resolution switching is unavailable */
    case 9:
    case 15:
        v[0] = hdr ? (h.type == 9 ? 3 : 0x33) : 0;
        v[2] = hdr ? 10 : 8;
        if (h.type == 15)
            v[3] = hdr ? 2 : 0;
        break;
    case 11:
        v[0] = hdr ? (m.Color.WhiteNits ? m.Color.WhiteNits / 800 : 2537) : 1000;
        break;
    }
    return MimeCopyToUser(user, packet, h.size);
}

/* Open references to one adapter share a handle until the last close.
 * A new lifetime gets a new generation so a closed handle cannot revive. */
static BOOLEAN valid_luid(ULONG luid)
{
    ULONG i = luid - MIME_DISPLAY_ADAPTER_LUID;
    return i == 8 || (i < MIME_BOOT_GPUS && i < HalBootInfo->gpu_count);
}

/* All users hold the USER lock, including process teardown. */
ULONG KmtAdapterLuid(UINT handle)
{
    W32PROCESS *p = W32GetProcess();
    UINT i = handle & 15;
    if (!p || i >= RTL_NUMBER_OF(p->Adapters) || !p->Adapters[i].refs || p->Adapters[i].handle != handle)
        return 0;
    return MIME_DISPLAY_ADAPTER_LUID + i;
}

static NTSTATUS open_luid(ULONG luid, UINT *handle)
{
    W32PROCESS *p = W32GetProcess();
    if (!p)
        return STATUS_NO_MEMORY;
    UINT i = luid - MIME_DISPLAY_ADAPTER_LUID;
    if (i >= RTL_NUMBER_OF(p->Adapters))
        return STATUS_INVALID_PARAMETER;
    if (!p->Adapters[i].refs) {
        if (p->Adapters[i].handle >= 0x3ffffff0u)
            return STATUS_INSUFFICIENT_RESOURCES;
        p->Adapters[i].handle = (p->Adapters[i].handle + 16) | i;
    }
    if (p->Adapters[i].refs == ~0u)
        return STATUS_INSUFFICIENT_RESOURCES;
    p->Adapters[i].refs++;
    *handle = p->Adapters[i].handle;
    return STATUS_SUCCESS;
}

static void close_luid(UINT handle)
{
    W32GetProcess()->Adapters[handle & 15].refs--;
}

NTSTATUS NTAPI NtGdiDdDDIOpenAdapterFromLuid(MIME_KMT_OPEN_LUID *user)
{
    MIME_KMT_OPEN_LUID req;
    NTSTATUS status = MimeCopyFromUser(&req, user, sizeof(req));
    if (!NT_SUCCESS(status))
        return status;
    if (req.Luid.HighPart || !valid_luid(req.Luid.LowPart))
        return STATUS_INVALID_PARAMETER;
    UserEnter();
    status = open_luid(req.Luid.LowPart, &req.Adapter);
    if (NT_SUCCESS(status) && !NT_SUCCESS(status = MimeCopyToUser(user, &req, sizeof(req))))
        close_luid(req.Adapter);
    UserLeave();
    return status;
}

NTSTATUS NTAPI NtGdiDdDDIOpenAdapterFromHdc(MIME_KMT_OPEN_DC *user)
{
    MIME_KMT_OPEN_DC req = {};
    NTSTATUS status = MimeCopyFromUser(&req.Dc, user, sizeof(req.Dc));
    if (!NT_SUCCESS(status))
        return status;
    UserEnter();
    DC *dc = DcLookup(req.Dc);
    status = STATUS_INVALID_PARAMETER;
    if (dc && dc->Header.OwnerPid == PsGetCurrentProcessId() && !(dc->Flags & (DC_MEMORY | DC_METAFILE))) {
        if (dc->OfMonitor) {
            MIME_MONITOR_INFO monitor;
            if (!MonitorGet(dc->Monitor, &monitor))
                goto done;
            req.Source = dc->Monitor;
        } else if (dc->Window && dc->Window != WndDesktop()) {
            RECT physical = dc->Window->WindowRect;
            DpiRectConvert(&physical, dc->Window->Awareness, DPI_PHYSICAL);
            LONG i = MonitorFromRectIndex(&physical, TRUE);
            if (i < 0)
                goto done;
            req.Source = (ULONG)i;
        }
        req.Luid.LowPart = DisplayAdapterLuid();
        status = open_luid(req.Luid.LowPart, &req.Adapter);
        if (NT_SUCCESS(status) && !NT_SUCCESS(status = MimeCopyToUser(user, &req, sizeof(req))))
            close_luid(req.Adapter);
    }
done:
    UserLeave();
    return status;
}

NTSTATUS NTAPI NtGdiDdDDICloseAdapter(const UINT *user)
{
    UINT handle;
    NTSTATUS status = MimeCopyFromUser(&handle, user, sizeof(handle));
    if (!NT_SUCCESS(status))
        return status;
    UserEnter();
    if (KmtAdapterLuid(handle))
        close_luid(handle);
    else
        status = STATUS_INVALID_PARAMETER;
    UserLeave();
    return status;
}

static MIME_KMT_MODE kmt_mode(UINT width, UINT height, UINT bits, UINT hz)
{
    return (MIME_KMT_MODE){width, height, bits == 32 ? 22u : bits == 16 ? 23u : 41u, hz, hz, 1, 1, 1};
}

NTSTATUS NTAPI NtGdiDdDDIGetDisplayModeList(MIME_KMT_MODE_LIST *user)
{
    MIME_KMT_MODE_LIST req;
    NTSTATUS status = MimeCopyFromUser(&req, user, sizeof(req));
    if (!NT_SUCCESS(status))
        return status;
    MIME_KMT_MODE modes[(RTL_NUMBER_OF(MIME_DISPLAY_RESOLUTIONS) + 1) * 3];
    UINT count = 0;
    UserEnter();
    MIME_MONITOR_INFO m;
    if (KmtAdapterLuid(req.Adapter) != DisplayAdapterLuid() || !MonitorGet(req.Source, &m) || !m.RefreshHz) {
        status = STATUS_INVALID_PARAMETER;
    } else if (!req.Source) {
        DWORD w, h, bits;
        while (count < RTL_NUMBER_OF(modes) && mode_at(count, &w, &h, &bits)) {
            modes[count] = kmt_mode(w, h, bits, m.RefreshHz);
            count++;
        }
    } else {
        modes[count++] = kmt_mode(m.Rect.right - m.Rect.left, m.Rect.bottom - m.Rect.top, 32, m.RefreshHz);
    }
    UserLeave();
    if (!NT_SUCCESS(status))
        return status;
    if (req.Modes && req.Count >= count) {
        status = MimeCopyToUser(req.Modes, modes, count * sizeof(*modes));
        if (!NT_SUCCESS(status))
            return status;
    }
    status = MimeCopyToUser(&user->Count, &count, sizeof(count));
    return NT_SUCCESS(status) && req.Modes && req.Count < count ? STATUS_BUFFER_TOO_SMALL : status;
}

/* Metadata comes from the same ranked physical device inventory used to
 * populate the display registry at boot. Keep residency and execution-state
 * queries in the GPU object domain. */
NTSTATUS NTAPI NtGdiDdDDIQueryAdapterInfo(const MIME_KMT_QUERY *user)
{
    MIME_KMT_QUERY req;
    NTSTATUS status = MimeCopyFromUser(&req, user, sizeof(req));
    if (!NT_SUCCESS(status))
        return status;
    if (!req.Data)
        return STATUS_INVALID_PARAMETER;
    UserEnter();
    ULONG luid = KmtAdapterLuid(req.Adapter);
    if (!luid) {
        UserLeave();
        return STATUS_INVALID_PARAMETER;
    }
    ULONG index = luid - MIME_DISPLAY_ADAPTER_LUID;
    const MimeBootGpu *gpu = index < HalBootInfo->gpu_count && index < MIME_BOOT_GPUS ? &HalBootInfo->gpus[index] : nullptr;
    union {
        UINT value;
        struct { UINT source; MIME_KMT_MODE mode; } current;
        struct { ULONG64 dedicated, system, shared; } segments;
        struct { ULONG bus, device, function; } address;
        struct { UINT physical, vendor, device, subvendor, subsystem, revision, bus; } ids;
    } data = {};
    ULONG bytes = 0;
    switch (req.Type) {
    case 3: /* GETSEGMENTSIZE */
        data.segments.dedicated = gpu ? gpu->memory : 0;
        data.segments.shared = HalBootInfo->ram_size / 2;
        bytes = sizeof(data.segments);
        break;
    case 6: case 53: /* ADAPTERADDRESS, ADAPTERADDRESS_RENDER */
        if (gpu) {
            data.address.bus = gpu->bus;
            data.address.device = gpu->slot >> 3;
            data.address.function = gpu->slot & 7;
        }
        bytes = sizeof(data.address);
        break;
    case 9: { /* CURRENTDISPLAYMODE */
        bytes = sizeof(data.current);
        if (luid != DisplayAdapterLuid() || req.Size != bytes) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        status = MimeCopyFromUser(&data.current.source, req.Data, sizeof(data.current.source));
        MIME_MONITOR_INFO m;
        if (NT_SUCCESS(status)) {
            if (!MonitorGet(data.current.source, &m) || !m.RefreshHz)
                status = STATUS_INVALID_PARAMETER;
            else
                data.current.mode = kmt_mode(m.Rect.right - m.Rect.left, m.Rect.bottom - m.Rect.top,
                                             data.current.source ? 32 : W32Display.Bits, m.RefreshHz);
        }
        break;
    }
    case 15: case 57: /* ADAPTERTYPE, ADAPTERTYPE_RENDER */
        data.value = 1u | (luid == DisplayAdapterLuid() ? 2u : 0u) | (gpu ? 0u : 4u);
        bytes = sizeof(data.value);
        break;
    case 30: /* PHYSICALADAPTERCOUNT, for this logical adapter */
        data.value = 1;
        bytes = sizeof(data.value);
        break;
    case 31: /* PHYSICALADAPTERDEVICEIDS */
        bytes = sizeof(data.ids);
        if (req.Size != bytes) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        status = MimeCopyFromUser(&data.ids.physical, req.Data, sizeof(data.ids.physical));
        if (!NT_SUCCESS(status))
            break;
        if (data.ids.physical) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        if (gpu) {
#if defined(__aarch64__)
            data.ids.vendor = 0x4d4f4351;
            data.ids.device = 0x36334330;
            data.ids.subvendor = 0x0c69;
            data.ids.subsystem = 0x1028;
            data.ids.revision = 0x86;
            data.ids.bus = 15; /* ACPI */
#else
            data.ids.vendor = gpu->vendor;
            data.ids.device = gpu->device;
            data.ids.subvendor = gpu->subsystem & 0xffff;
            data.ids.subsystem = gpu->subsystem >> 16;
            data.ids.revision = gpu->revision;
            data.ids.bus = 3;
#endif
        } else {
            data.ids.vendor = 0x1414;
            data.ids.device = 0x8c;
        }
        break;
    default:
        status = STATUS_NOT_SUPPORTED;
        break;
    }
    UserLeave();
    if (!NT_SUCCESS(status))
        return status;
    return req.Size == bytes ? MimeCopyToUser(req.Data, &data, bytes) : STATUS_INVALID_PARAMETER;
}

static NTSTATUS enumerate_kmt(PUINT user_count, MIME_KMT_ADAPTER_INFO *user_list, UINT room, BOOLEAN sources)
{
    UINT physical = HalBootInfo->gpu_count < MIME_BOOT_GPUS ? HalBootInfo->gpu_count : MIME_BOOT_GPUS;
    UINT count = physical + 1;
    if (!user_list || room < count) {
        NTSTATUS status = MimeCopyToUser(user_count, &count, sizeof(count));
        return NT_SUCCESS(status) && user_list ? STATUS_BUFFER_TOO_SMALL : status;
    }
    MIME_KMT_ADAPTER_INFO infos[MIME_BOOT_GPUS + 1] = {};
    UserEnter();
    UINT opened = 0;
    NTSTATUS status = STATUS_SUCCESS;
    while (opened < count) {
        MIME_KMT_ADAPTER_INFO *a = &infos[opened];
        a->Luid.LowPart = MIME_DISPLAY_ADAPTER_LUID + (opened == physical ? 8 : opened);
        if (sources && a->Luid.LowPart == DisplayAdapterLuid())
            a->Sources = MonitorCount();
        status = open_luid(a->Luid.LowPart, &a->Handle);
        if (!NT_SUCCESS(status))
            break;
        opened++;
    }
    if (NT_SUCCESS(status))
        status = MimeCopyToUser(user_list, infos, count * sizeof(*infos));
    if (NT_SUCCESS(status))
        status = MimeCopyToUser(user_count, &count, sizeof(count));
    if (!NT_SUCCESS(status))
        while (opened)
            close_luid(infos[--opened].Handle);
    UserLeave();
    return status;
}

NTSTATUS NTAPI NtGdiDdDDIEnumAdapters(MIME_KMT_ENUM *user)
{
    if (!user)
        return STATUS_INVALID_PARAMETER;
    return enumerate_kmt(&user->Count, user->List, RTL_NUMBER_OF(user->List), TRUE);
}

NTSTATUS NTAPI NtGdiDdDDIEnumAdapters2(MIME_KMT_ENUM2 *user)
{
    MIME_KMT_ENUM2 req;
    NTSTATUS status = MimeCopyFromUser(&req, user, sizeof(req));
    return NT_SUCCESS(status) ? enumerate_kmt(&user->Count, req.List, req.Count, TRUE) : status;
}

NTSTATUS NTAPI NtDxgkEnumAdapters3(MIME_KMT_ENUM3 *user)
{
    MIME_KMT_ENUM3 req;
    NTSTATUS status = MimeCopyFromUser(&req, user, sizeof(req));
    if (!NT_SUCCESS(status))
        return status;
    if (req.Filter & ~7ull)
        return STATUS_INVALID_PARAMETER;
    /* The guest exposes render adapters. It has no compute-only or
     * display-only accelerator to add for the optional filter bits. */
    return enumerate_kmt(&user->Count, req.List, req.Count, FALSE);
}

NTSTATUS NTAPI NtGdiDdDDIOpenAdapterFromDeviceName(MIME_KMT_OPEN_NAME *user)
{
    MIME_KMT_OPEN_NAME req = {};
    NTSTATUS status = MimeCopyFromUser(&req.Name, user, sizeof(req.Name));
    if (!NT_SUCCESS(status))
        return status;
    if (!req.Name)
        return STATUS_INVALID_PARAMETER;
    WCHAR name[32];
    for (UINT i = 0;; i++) {
        if (i >= RTL_NUMBER_OF(name))
            return STATUS_NO_SUCH_DEVICE;
        status = MimeCopyFromUser(&name[i], req.Name + i, sizeof(WCHAR));
        if (!NT_SUCCESS(status))
            return status;
        if (!name[i])
            break;
    }
    if (!name[0])
        return STATUS_INVALID_PARAMETER;
    UserEnter();
    if (MonitorFromDeviceName(name) < 0) {
        status = STATUS_NO_SUCH_DEVICE;
    } else {
        req.Luid.LowPart = DisplayAdapterLuid();
        status = open_luid(req.Luid.LowPart, &req.Adapter);
        if (NT_SUCCESS(status) && !NT_SUCCESS(status = MimeCopyToUser(user, &req, sizeof(req))))
            close_luid(req.Adapter);
    }
    UserLeave();
    return status;
}
