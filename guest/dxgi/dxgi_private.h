/*
 * dxgi.dll: adapters are the host gpus vulkan-1.dll offers, outputs are
 * user32's monitors. swap chains belong to the direct3d device they present,
 * which the factory asks to make them through IMimeDXGIPresenter.
 */
#ifndef DXGI_PRIVATE_H
#define DXGI_PRIVATE_H

#define MIME_BUILD_DXGI
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/winspool.h>
#include <mime/dxgi_mime.h>
#include "../lib/privdata/privdata.h"

#define VK_USE_PLATFORM_WIN32_KHR 1
#include <vulkan/vulkan_core.h>
#include <vulkan/vulkan_win32.h>

typedef struct DxgiFactory DxgiFactory;
typedef struct DxgiAdapter DxgiAdapter;

/* a gpu as vulkan describes it, the same for every factory. */
typedef struct DxgiGpu {
    VkPhysicalDevice physical;
    VkPhysicalDeviceProperties properties;
    VkPhysicalDeviceMemoryProperties memory;
    DXGI_ADAPTER_DESC3 desc;
    LARGE_INTEGER umd_version;
} DxgiGpu;

/*
 * the process's vulkan instance and its gpus, then the adapters windows makes itself, all of them the basic render
 * driver by name: warp, the one of the basic display adapter and the one of an indirect display. the list is the
 * enumeration: the gpus then warp, or behind the basic display adapter its own, warp, the indirect display's and
 * the gpus the machine still tells.
 */
typedef struct DxgiVulkan {
    HMODULE module;
    VkInstance instance;
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkGetPhysicalDeviceMemoryProperties2 get_memory2;
    UINT api_version;
    UINT count;
    DxgiGpu gpus[8];
    DxgiGpu warp;
    DxgiGpu basic;
    DxgiGpu indirect;
    UINT listed;
    const DxgiGpu *list[11];
} DxgiVulkan;

const DxgiVulkan *DxgiGetVulkan(void);
/* the adapter at an index of the enumeration. */
const DxgiGpu *DxgiGpuAt(UINT index);
/* true for a gpu of the host, false for an adapter windows renders itself. */
BOOL DxgiHostGpu(const DxgiGpu *gpu);

struct DxgiFactory {
    IDXGIFactory7 iface;
    IDXGIFactoryMedia media;
    LONG refs;
    UINT flags;
    HWND association;
    MimePrivateData data;
};

struct DxgiAdapter {
    IDXGIAdapter4 iface;
    IMimeDXGIAdapter mime;
    LONG refs;
    DxgiFactory *factory;
    const DxgiGpu *gpu;
    MimePrivateData data;
};

HRESULT DxgiCreateFactory(UINT flags, REFIID riid, void **out);
HRESULT DxgiCreateAdapter(DxgiFactory *factory, const DxgiGpu *gpu, REFIID riid, void **out);
HRESULT DxgiCreateOutput(DxgiAdapter *adapter, HMONITOR monitor, IDXGIOutput **out);
DxgiAdapter *DxgiAdapterFrom(IUnknown *unknown);
/* shared.c: the vulkan device shared by the process's direct3d devices. */
HRESULT DxgiAcquireShared(const DxgiGpu *gpu, const void *create_info, const void *profile, UINT profile_size,
                          MIME_DXGI_SHARED_VK **out);
void DxgiReleaseShared(MIME_DXGI_SHARED_VK *shared);
HRESULT DxgiPublishSemaphore(MIME_DXGI_SHARED_VK *shared, UINT64 id, void *semaphore, void **entry);
HRESULT DxgiOpenSemaphore(MIME_DXGI_SHARED_VK *shared, UINT64 id, void **semaphore, void **entry);
void DxgiReleaseSemaphore(MIME_DXGI_SHARED_VK *shared, void *entry);
BOOL DxgiMonitorNumber(HMONITOR monitor, UINT *number);
/* duplication.c: v1 is DuplicateOutput1, which checks its arguments and needs per monitor dpi. */
HRESULT DxgiDuplicateOutput(IDXGIOutput *output, DxgiAdapter *adapter, HMONITOR monitor, IUnknown *device, BOOL v1,
                            UINT flags, UINT count, const DXGI_FORMAT *formats, IDXGIOutputDuplication **out);

#endif
