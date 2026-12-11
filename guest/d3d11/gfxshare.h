/*
 * resource and fence sharing for d3d11.dll and d3d12.dll: the kernel object behind a shared nt handle, see
 * mime/gfxshare.h, and the description the opening device rebuilds the resource from. both dlls use this code.
 */
#ifndef MIME_GFXSHARE_LIB_H
#define MIME_GFXSHARE_LIB_H

#include <mime/win32/winbase.h>
#include <mime/dxgi_mime.h>
#include <mime/gfxshare.h>

#define VK_USE_PLATFORM_WIN32_KHR 1
#include <vulkan/vulkan_core.h>

typedef struct MimeShare {
    HANDLE handle; /* the device's own handle, keeps the object alive. */
    UINT64 id;
    UINT kind;
    UINT flags;
    UINT legacy; /* legacy shared handle, 0 for none. */
} MimeShare;

/* DXGI_SHARED_RESOURCE_READ and DXGI_SHARED_RESOURCE_WRITE. */
#define MIME_SHARED_READ 0x80000000u
#define MIME_SHARED_WRITE 0x1u

HRESULT MimeShareHResult(NTSTATUS status);
HRESULT MimeFenceReferenceEvent(HANDLE event, HANDLE *owned);

/* creates the object with the handle the device keeps, flags are MIME_GFXSHARE_*. */
HRESULT MimeShareCreate(MimeShare *share, UINT kind, const void *data, UINT size, UINT flags, LPCWSTR name,
                        const SECURITY_ATTRIBUTES *attributes);
/* a new handle for the program. */
HRESULT MimeShareHandle(const MimeShare *share, DWORD access, const SECURITY_ATTRIBUTES *attributes, HANDLE *out);
/* returns a handle for the device to keep, the id and the description. */
HRESULT MimeShareOpen(HANDLE handle, UINT kind, MimeShare *share, void *data, UINT capacity, UINT *size);
/* MIME_GFXSHARE_RESOURCE or MIME_GFXSHARE_SYNC. */
HRESULT MimeShareKind(HANDLE handle, UINT *kind);
HRESULT MimeShareOpenName(LPCWSTR name, UINT kind, HANDLE *out);
/*
 * legacy shared handles are not real handles: an object number with bit 1 set, which no handle has, so the
 * runtimes can tell them apart. they only open while the resource that made them lives.
 */
#define MIME_LEGACY_HANDLE_BIT 2
#define MimeLegacyHandle(number) ((HANDLE)(ULONG_PTR)(((ULONG_PTR)(number) << 2) | MIME_LEGACY_HANDLE_BIT))
#define MimeLegacyNumber(handle) ((UINT)((ULONG_PTR)(handle) >> 2))
HRESULT MimeShareOpenLegacy(UINT legacy, HANDLE *out);
void MimeShareClose(MimeShare *share);

/* keyed mutex: returns STATUS_SUCCESS, STATUS_TIMEOUT or STATUS_ABANDONED. */
NTSTATUS MimeShareAcquire(HANDLE handle, UINT64 key, UINT timeout);
NTSTATUS MimeShareRelease(HANDLE handle, UINT64 key);
/* the holder is going away: the next acquire gets WAIT_ABANDONED. */
void MimeShareAbandon(HANDLE handle);

#endif
