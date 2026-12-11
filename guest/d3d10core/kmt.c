/*
 * shared by d3d10core.dll and d3d10_1core.dll: the version, the layers, the
 * driver entry points d3d11.dll answers for, and the kernel thunks the
 * reference rasterizer once called.
 */
#include <mime/win32/winbase.h>
#include <mime/kmt_syscalls.h>

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void *reserved)
{
    return TRUE;
}

DECLSPEC_EXPORT UINT64 WINAPI D3D10CoreGetVersion(void) { return 0x000A000100041770ull; }

DECLSPEC_EXPORT HRESULT WINAPI D3D10CoreRegisterLayers(void) { return E_NOTIMPL; }

DECLSPEC_EXPORT HRESULT WINAPI D3D10CoreGetSupportedVersions(void *adapter, UINT *count, void *versions)
{
    return E_NOTIMPL;
}

typedef HRESULT(APIENTRY *OpenAdapter)(void *args);

static HRESULT open_adapter(const char *name, void *args)
{
    HMODULE d3d11 = GetModuleHandleA("D3D11.DLL");
    OpenAdapter open = d3d11 ? (OpenAdapter)(void *)GetProcAddress(d3d11, name) : nullptr;
    return open ? open(args) : E_NOTIMPL;
}

DECLSPEC_EXPORT HRESULT APIENTRY OpenAdapter10(void *args) { return open_adapter("OpenAdapter10", args); }

DECLSPEC_EXPORT HRESULT APIENTRY OpenAdapter10_2(void *args) { return open_adapter("OpenAdapter10_2", args); }

#define KMT_FORWARD(name) \
    DECLSPEC_EXPORT NTSTATUS APIENTRY D3DKMT##name(void *args) { return NtGdiDdDDI##name(args); }

KMT_FORWARD(CreateAllocation)
KMT_FORWARD(CreateDevice)
KMT_FORWARD(DestroyAllocation)
KMT_FORWARD(DestroyContext)
KMT_FORWARD(DestroyDevice)
KMT_FORWARD(DestroySynchronizationObject)
KMT_FORWARD(QueryAllocationResidency)
KMT_FORWARD(GetDeviceState)

#define KMT_UNSUPPORTED(name)                                                                                                  \
    DECLSPEC_EXPORT LONG APIENTRY name(void *args) { return args ? STATUS_NOT_SUPPORTED : STATUS_INVALID_PARAMETER; }

KMT_UNSUPPORTED(D3DKMTCreateContext)
KMT_UNSUPPORTED(D3DKMTCreateSynchronizationObject)
KMT_UNSUPPORTED(D3DKMTEscape)
KMT_UNSUPPORTED(D3DKMTGetContextSchedulingPriority)
KMT_UNSUPPORTED(D3DKMTGetMultisampleMethodList)
KMT_UNSUPPORTED(D3DKMTGetRuntimeData)
KMT_UNSUPPORTED(D3DKMTGetSharedPrimaryHandle)
KMT_UNSUPPORTED(D3DKMTLock)
KMT_UNSUPPORTED(D3DKMTPresent)
KMT_UNSUPPORTED(D3DKMTRender)
KMT_UNSUPPORTED(D3DKMTSetAllocationPriority)
KMT_UNSUPPORTED(D3DKMTSetContextSchedulingPriority)
KMT_UNSUPPORTED(D3DKMTSetDisplayMode)
KMT_UNSUPPORTED(D3DKMTSetDisplayPrivateDriverFormat)
KMT_UNSUPPORTED(D3DKMTSetGammaRamp)
KMT_UNSUPPORTED(D3DKMTSetVidPnSourceOwner)
KMT_UNSUPPORTED(D3DKMTSignalSynchronizationObject)
KMT_UNSUPPORTED(D3DKMTUnlock)
KMT_UNSUPPORTED(D3DKMTWaitForSynchronizationObject)
KMT_UNSUPPORTED(D3DKMTWaitForVerticalBlankEvent)

KMT_UNSUPPORTED(D3DKMTOpenResource)
KMT_UNSUPPORTED(D3DKMTQueryResourceInfo)
