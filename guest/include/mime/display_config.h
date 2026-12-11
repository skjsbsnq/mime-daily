/* Win32k display-config records consumed by the Windows 11 User32 converter. */
#ifndef MIME_DISPLAY_CONFIG_H
#define MIME_DISPLAY_CONFIG_H
#include <mime/ntuser.h>

#define MIME_DISPLAY_ADAPTER_LUID 0xD3D0u
#define MIME_DISPLAY_TARGET_BASE 0x100u
#define MIME_QDC_ALL_PATHS 1u
#define MIME_QDC_ACTIVE 2u
#define MIME_QDC_DATABASE 4u
#define MIME_QDC_VIRTUAL 0x10u
#define MIME_QDC_KNOWN 0x40000077u

typedef struct MIME_VIDEO_SIGNAL {
    ULONG64 PixelRate;
    ULONG HSyncNumerator, HSyncDenominator, VSyncNumerator, VSyncDenominator;
    ULONG ActiveWidth, ActiveHeight, TotalWidth, TotalHeight;
    ULONG VideoStandard, ScanLineOrdering;
} MIME_VIDEO_SIGNAL;

typedef struct MIME_DISPLAY_PATH {
    ULONG64 Flags, Reserved;
    LUID Adapter;
    ULONG Source, Target;
    MIME_VIDEO_SIGNAL Signal;
    ULONG Technology, Reserved84;
    SIZE ImageSize;
    BYTE Reserved96[5], DesktopImage, Reserved102[6];
    ULONG ActiveScaling, DatabaseScaling;
    POINT Position;
    SIZE SourceSize;
    BYTE Reserved132[8];
    RECT ImageRegion;
    BYTE Reserved156[60];
} MIME_DISPLAY_PATH;
MIME_STATIC_ASSERT(sizeof(MIME_DISPLAY_PATH) == 216, "Win32k display config record");
MIME_STATIC_ASSERT(offsetof(MIME_DISPLAY_PATH, ImageRegion) == 140, "Win32k desktop region offset");

W32KAPI NTSTATUS NTAPI NtUserGetDisplayConfigBufferSizes(ULONG flags, PUINT paths);
W32KAPI NTSTATUS NTAPI NtUserQueryDisplayConfig(ULONG flags, PUINT paths, PVOID records, PULONG topology,
                                                ULONG reserved);
W32KAPI NTSTATUS NTAPI NtUserDisplayConfigGetDeviceInfo(PVOID packet);
typedef struct MIME_KMT_MODE {
    UINT Width, Height, Format, IntegerRefresh, RefreshNumerator, RefreshDenominator;
    UINT ScanLineOrdering, Orientation, FixedOutput, Flags, Flags2;
} MIME_KMT_MODE;
MIME_STATIC_ASSERT(sizeof(MIME_KMT_MODE) == 44, "D3DKMT_DISPLAYMODE");
typedef struct MIME_KMT_MODE_LIST {
    UINT Adapter, Source;
    MIME_KMT_MODE *Modes;
    UINT Count;
} MIME_KMT_MODE_LIST;
typedef struct MIME_KMT_OPEN_DC {
    HDC Dc;
    UINT Adapter;
    LUID Luid;
    UINT Source;
} MIME_KMT_OPEN_DC;
typedef struct MIME_KMT_OPEN_LUID { LUID Luid; UINT Adapter; } MIME_KMT_OPEN_LUID;
typedef struct MIME_KMT_QUERY { UINT Adapter, Type; PVOID Data; UINT Size; } MIME_KMT_QUERY;
W32KAPI NTSTATUS NTAPI NtGdiDdDDIOpenAdapterFromLuid(MIME_KMT_OPEN_LUID *user);
W32KAPI NTSTATUS NTAPI NtGdiDdDDIOpenAdapterFromHdc(MIME_KMT_OPEN_DC *user);
W32KAPI NTSTATUS NTAPI NtGdiDdDDICloseAdapter(const UINT *user);
W32KAPI NTSTATUS NTAPI NtGdiDdDDIGetDisplayModeList(MIME_KMT_MODE_LIST *user);
W32KAPI NTSTATUS NTAPI NtGdiDdDDIQueryAdapterInfo(const MIME_KMT_QUERY *user);
typedef struct MIME_KMT_SHARED_LUID { HANDLE Resource; LUID Luid; } MIME_KMT_SHARED_LUID;
W32KAPI NTSTATUS NTAPI NtGdiDdDDIGetSharedResourceAdapterLuid(MIME_KMT_SHARED_LUID *user);
typedef struct MIME_KMT_ADAPTER_INFO { UINT Handle; LUID Luid; ULONG Sources; BOOL Precise; } MIME_KMT_ADAPTER_INFO;
MIME_STATIC_ASSERT(sizeof(MIME_KMT_ADAPTER_INFO) == 20, "D3DKMT_ADAPTERINFO");
typedef struct MIME_KMT_ENUM { UINT Count; MIME_KMT_ADAPTER_INFO List[16]; } MIME_KMT_ENUM;
typedef struct MIME_KMT_ENUM2 { UINT Count; MIME_KMT_ADAPTER_INFO *List; } MIME_KMT_ENUM2;
W32KAPI NTSTATUS NTAPI NtGdiDdDDIEnumAdapters(MIME_KMT_ENUM *user);
W32KAPI NTSTATUS NTAPI NtGdiDdDDIEnumAdapters2(MIME_KMT_ENUM2 *user);
typedef struct MIME_KMT_OPEN_NAME { PCWSTR Name; UINT Adapter; LUID Luid; } MIME_KMT_OPEN_NAME;
typedef struct MIME_KMT_ENUM3 { ULONG64 Filter; UINT Count; MIME_KMT_ADAPTER_INFO *List; } MIME_KMT_ENUM3;
W32KAPI NTSTATUS NTAPI NtGdiDdDDIOpenAdapterFromDeviceName(MIME_KMT_OPEN_NAME *user);
W32KAPI NTSTATUS NTAPI NtDxgkEnumAdapters3(MIME_KMT_ENUM3 *user);
#endif
