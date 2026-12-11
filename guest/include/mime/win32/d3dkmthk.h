/* the display driver model kernel thunks gdi32 exports, as far as mime has them. */
#ifndef MIME_WIN32_D3DKMTHK_H
#define MIME_WIN32_D3DKMTHK_H

#include <mime/win32/wingdi.h>

#ifndef D3DKMTAPI
#define D3DKMTAPI WINGDIAPI
#endif

/* same values as D3DFORMAT. */
typedef enum _D3DDDIFORMAT {
    D3DDDIFMT_UNKNOWN = 0,
    D3DDDIFMT_R8G8B8 = 20,
    D3DDDIFMT_A8R8G8B8 = 21,
    D3DDDIFMT_X8R8G8B8 = 22,
    D3DDDIFMT_R5G6B5 = 23,
    D3DDDIFMT_X1R5G5B5 = 24,
    D3DDDIFMT_A1R5G5B5 = 25,
    D3DDDIFMT_A4R4G4B4 = 26,
    D3DDDIFMT_R3G3B2 = 27,
    D3DDDIFMT_A8 = 28,
    D3DDDIFMT_A8R3G3B2 = 29,
    D3DDDIFMT_X4R4G4B4 = 30,
    D3DDDIFMT_A2B10G10R10 = 31,
    D3DDDIFMT_A8B8G8R8 = 32,
    D3DDDIFMT_X8B8G8R8 = 33,
    D3DDDIFMT_A8P8 = 40,
    D3DDDIFMT_P8 = 41,
    D3DDDIFMT_FORCE_UINT = 0x7FFFFFFF,
} D3DDDIFORMAT;

typedef struct _D3DKMT_CREATEDCFROMMEMORY {
    VOID *pMemory;
    D3DDDIFORMAT Format;
    UINT Width;
    UINT Height;
    UINT Pitch;
    HDC hDeviceDc;
    PALETTEENTRY *pColorTable;
    HDC hDc;
    HANDLE hBitmap;
} D3DKMT_CREATEDCFROMMEMORY;

typedef struct _D3DKMT_DESTROYDCFROMMEMORY {
    HDC hDc;
    HANDLE hBitmap;
} D3DKMT_DESTROYDCFROMMEMORY;

D3DKMTAPI NTSTATUS APIENTRY D3DKMTCreateDCFromMemory(D3DKMT_CREATEDCFROMMEMORY *desc);
D3DKMTAPI NTSTATUS APIENTRY D3DKMTDestroyDCFromMemory(const D3DKMT_DESTROYDCFROMMEMORY *desc);

#define KMT_TYPE(name) name
#define KMT_PTR(type) type *
#include <mime/kmt_layout.inc>
#undef KMT_PTR
#undef KMT_TYPE

typedef struct {
    UINT hDevice;
    struct {
        UINT Type, Flags;
        union {
            struct { ULONG64 FenceValue; } Fence;
            ULONG64 Reserved[8];
        };
        UINT SharedHandle;
    } Info;
    UINT hSyncObject;
} D3DKMT_CREATESYNCHRONIZATIONOBJECT2;

typedef struct { UINT hDevice; } D3DKMT_DESTROYDEVICE;
typedef struct { UINT hContext; } D3DKMT_DESTROYCONTEXT;
typedef struct { UINT hSyncObject; } D3DKMT_DESTROYSYNCHRONIZATIONOBJECT;
typedef struct {
    UINT hDevice, StateType;
    union {
        UINT ExecutionState;
        ULONG64 Reserved[6];
    };
} D3DKMT_GETDEVICESTATE;

/* Private driver descriptor for a stand-alone transfer buffer in pinned shared memory.
 * Supply this via D3DDDI_ALLOCATIONINFO2::pPrivateDriverData with allocation flags clear. */
#define MIME_KMT_BUFFER_VERSION 1u
typedef struct {
    UINT Version, Reserved;
    ULONG64 Size;
} MIME_KMT_BUFFER;

MIME_STATIC_ASSERT(sizeof(D3DKMT_CREATEDEVICE) == (sizeof(void *) == 8 ? 64 : 36), "create device");
MIME_STATIC_ASSERT(sizeof(D3DKMT_CREATECONTEXTVIRTUAL) == (sizeof(void *) == 8 ? 40 : 32), "create context");
MIME_STATIC_ASSERT(sizeof(D3DKMT_CREATEALLOCATION) == (sizeof(void *) == 8 ? 72 : 44), "create allocation");
MIME_STATIC_ASSERT(sizeof(D3DDDI_ALLOCATIONINFO2) == (sizeof(void *) == 8 ? 96 : 56), "allocation info");
MIME_STATIC_ASSERT(sizeof(D3DKMT_QUERYALLOCATIONRESIDENCY) == (sizeof(void *) == 8 ? 32 : 20), "residency");
MIME_STATIC_ASSERT(sizeof(D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU) == 80, "gpu wait");
MIME_STATIC_ASSERT(sizeof(D3DKMT_CREATESYNCHRONIZATIONOBJECT2) == 96, "create synchronization object");
MIME_STATIC_ASSERT(sizeof(D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2) == (sizeof(void *) == 8 ? 96 : 88), "gpu signal");
MIME_STATIC_ASSERT(sizeof(D3DKMT_GETDEVICESTATE) == 56, "device state");

#define KMT_API(name, type) D3DKMTAPI NTSTATUS APIENTRY D3DKMT##name(type *desc);
#include <mime/kmt_api.inc>
#undef KMT_API

#endif
