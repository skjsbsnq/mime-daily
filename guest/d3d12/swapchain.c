/*
 * swap chains of a direct queue. back buffers are textures of their own that the program renders to by index.
 * Present blits the current one, scaled to the client area, to an image of a Vulkan swap chain on the window, on
 * the queue after the program's work, then presents it. sync interval 0 presents immediately, others use fifo.
 */
#include "d3d12_private.h"
#include <mime/mvk_wire.h>
#include "../d3d11/stage_profile.h"
#include <mime/vk_gpu_clock.h>

#define MAX_IMAGES 8
#define SLOTS 16
#define GPU_PROFILE_PERIOD 61
#define GPU_PROFILE_PAIRS 512

/* Fresh pairs are reserved for the whole diagnostic run. Read them only at
 * teardown, after the existing queue idle wait, so there is no synchronous
 * Vulkan RPC in the render loop just to collect a result. */
typedef struct D12PresentGpuProfile {
    VkQueryPool pool;
    PFN_vkGetQueryPoolResults get_results;
    UINT bits, pairs, skipped, pending[SLOTS];
    double period;
    UINT64 frequency;
    struct {
        UINT64 submitted, retired;
    } samples[GPU_PROFILE_PAIRS];
} D12PresentGpuProfile;

typedef struct D12SwapChain {
    IDXGISwapChain4 iface;
    LONG refs;
    D12Queue *queue;
    D12Device *device;
    IDXGIFactory *factory;
    HWND window;
    DXGI_SWAP_CHAIN_DESC1 desc;
    DXGI_SWAP_CHAIN_FULLSCREEN_DESC fullscreen;
    BOOL fullscreen_state;
    /* the output a fullscreen swap chain owns and controls the gamma of. */
    IDXGIOutput *owned;
    BOOL windowed_saved;
    RECT windowed_rect;
    LONG windowed_style, windowed_ex_style;
    D12Resource *buffers[DXGI_MAX_SWAP_CHAIN_BUFFERS];
    MimePrivateData data;
    MimeStageProfile *profile;
    D12PresentGpuProfile *gpu;
    BOOL copy_present, copy_logged;

    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkFormat format;
    VkExtent2D extent;
    VkPresentModeKHR mode;
    BOOL recreate;
    UINT image_count;
    VkImage images[MAX_IMAGES];
    VkSemaphore present[MAX_IMAGES];
    /* per frame in flight: acquire semaphore, commands and the serial that used them. */
    VkCommandPool pool;
    VkSemaphore acquire[SLOTS];
    VkCommandBuffer commands[SLOTS];
    UINT64 slot_serial[SLOTS];
    UINT64 completed_serial;

    UINT present_count;
    UINT current;
    UINT max_latency;
    HANDLE latency;
    DXGI_COLOR_SPACE_TYPE color_space;
    VkColorSpaceKHR space;
    BOOL has_metadata;
    VkHdrMetadataEXT metadata;
    DXGI_RGBA background;
    UINT source_width, source_height;
} D12SwapChain;

static D12SwapChain *impl(IDXGISwapChain4 *iface) { return CONTAINING_RECORD(iface, D12SwapChain, iface); }

static HRESULT wait_serial(D12SwapChain *sc, UINT64 serial)
{
    /* A completed timeline value also retires all earlier slots on this queue. */
    if (serial <= sc->completed_serial)
        return D12DeviceStatus(sc->device, FALSE);
    HRESULT hr = D12WaitTimeline(sc->device, sc->queue->timeline, serial);
    if (SUCCEEDED(hr))
        sc->completed_serial = serial;
    return hr;
}

static D12PresentGpuProfile *gpu_profile_create(D12SwapChain *sc)
{
    char enabled[2];
    if (GetEnvironmentVariableA("MIME_D3D12_GPU_PROFILE", enabled, sizeof(enabled)) != 1 || enabled[0] != '1')
        return nullptr;
    D12Vk *vk = &sc->device->vk;
    VkQueueFamilyProperties families[32];
    UINT count = RTL_NUMBER_OF(families), family = sc->queue->family;
    vk->vkGetPhysicalDeviceQueueFamilyProperties(vk->physical, &count, families);
    UINT bits = family < count ? families[family].timestampValidBits : 0;
    float period = sc->device->properties.limits.timestampPeriod;
    LARGE_INTEGER frequency;
    PFN_vkGetQueryPoolResults get = (PFN_vkGetQueryPoolResults)vk->vkGetDeviceProcAddr(vk->device,
                                                                                   "vkGetQueryPoolResults");
    if (!get || !mime_vk_timestamp_supported(bits, period) ||
        !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) {
        D12Log("mime-gpu-profile d12-transfer unsupported family=%u valid_bits=%u", family, bits);
        return nullptr;
    }
    D12PresentGpuProfile *p = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*p));
    if (!p)
        return nullptr;
    VkQueryPoolCreateInfo info = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                  .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2 * GPU_PROFILE_PAIRS};
    VkResult r = vk->vkCreateQueryPool(vk->device, &info, nullptr, &p->pool);
    if (r != VK_SUCCESS) {
        D12Log("mime-gpu-profile d12-transfer query_pool_error=%d", (int)r);
        HeapFree(GetProcessHeap(), 0, p);
        return nullptr;
    }
    /* Each pair is written at most once, even across swapchain recreation. */
    vk->vkResetQueryPool(vk->device, p->pool, 0, info.queryCount);
    p->bits = bits;
    p->period = period;
    p->frequency = (UINT64)frequency.QuadPart;
    p->get_results = get;
    return p;
}

static void gpu_profile_retire(D12PresentGpuProfile *p, UINT slot, VkResult result)
{
    UINT n = p->pending[slot];
    if (!n)
        return;
    if (result == VK_SUCCESS)
        p->samples[n - 1].retired = MimeStageProfileNow();
    p->pending[slot] = 0;
}

static void gpu_profile_destroy(D12SwapChain *sc, VkResult idle)
{
    D12PresentGpuProfile *p = sc->gpu;
    if (!p)
        return;
    D12Vk *vk = &sc->device->vk;
    for (UINT i = 0; i < SLOTS; i++)
        gpu_profile_retire(p, i, idle);
    MimeStageStat stat = {};
    if (idle == VK_SUCCESS) {
        /* Skip unretired pairs. Bound the reply size and group contiguous pairs. */
        for (UINT first = 0, end; first < p->pairs; first = end) {
            if (!p->samples[first].retired) {
                end = first + 1;
                continue;
            }
            MimeVkTimestamp rows[32][2] = {};
            for (end = first + 1; end < p->pairs && end - first < RTL_NUMBER_OF(rows) && p->samples[end].retired; end++)
                ;
            VkResult r = p->get_results(vk->device, p->pool, 2 * first, 2 * (end - first),
                                         sizeof(rows[0]) * (end - first), rows, sizeof(rows[0][0]),
                                         VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
            if (r != VK_SUCCESS && r != VK_NOT_READY)
                continue;
            for (UINT i = first; i < end; i++) {
                uint64_t ns;
                UINT64 before = p->samples[i].submitted, after = p->samples[i].retired;
                if (after >= before && mime_vk_timestamp_delta(rows[i - first][0], rows[i - first][1],
                        p->bits, p->period, (double)(after - before) * 1e9 / p->frequency, &ns)) {
                    stat.count++;
                    stat.total += ns;
                    stat.maximum = D12_MAX(stat.maximum, ns);
                    stat.buckets[MimeStageProfileBucket(ns)]++;
                }
            }
        }
    }
    D12Log("mime-gpu-profile d12-transfer family=%u valid_bits=%u period_ps=%llu every=%u issued=%u cap_dropped=%u",
           sc->queue->family, p->bits, (UINT64)(p->period * 1000), GPU_PROFILE_PERIOD, p->pairs, p->skipped);
    D12Log("mime-gpu-profile d12-transfer count=%llu total_ns=%llu max_ns=%llu", stat.count, stat.total, stat.maximum);
    D12Log("mime-gpu-profile d12-transfer p50_upper_ns=%llu p95_upper_ns=%llu p99_upper_ns=%llu",
           MimeStageProfileQuantile(&stat, 50), MimeStageProfileQuantile(&stat, 95), MimeStageProfileQuantile(&stat, 99));
    vk->vkDestroyQueryPool(vk->device, p->pool, nullptr);
    HeapFree(GetProcessHeap(), 0, p);
}

/* ------------------------------------------------------------------ the vulkan swap chain */

static void destroy_swapchain(D12SwapChain *sc)
{
    D12Vk *vk = &sc->device->vk;
    if (!sc->swapchain)
        return;
    D12QueueWaitIdle(sc->queue);
    /* Host swapchain destruction drains the presenter, which can still be
     * consuming the present semaphores after the render timeline signals. */
    vk->vkDestroySwapchainKHR(vk->device, sc->swapchain, nullptr);
    for (UINT i = 0; i < sc->image_count; i++) {
        if (sc->present[i]) {
            vk->vkDestroySemaphore(vk->device, sc->present[i], nullptr);
            sc->present[i] = VK_NULL_HANDLE;
        }
    }
    sc->swapchain = VK_NULL_HANDLE;
    sc->image_count = 0;
}

static BOOL find_format(const VkSurfaceFormatKHR *formats, UINT count, VkFormat format, VkColorSpaceKHR space)
{
    for (UINT i = 0; i < count; i++)
        if (formats[i].format == format && formats[i].colorSpace == space)
            return TRUE;
    return FALSE;
}

static UINT surface_formats(D12SwapChain *sc, VkSurfaceFormatKHR *formats, UINT count)
{
    D12Vk *vk = &sc->device->vk;
    vk->vkGetPhysicalDeviceSurfaceFormatsKHR(vk->physical, sc->surface, &count, formats);
    return count;
}

/* floats are scRGB and nothing else, ten bits carry HDR10 while a monitor shows high dynamic range. */
static BOOL space_supported(D12SwapChain *sc, DXGI_COLOR_SPACE_TYPE space)
{
    if (sc->desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT)
        return space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
    if (sc->desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM &&
        space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
        VkSurfaceFormatKHR formats[32];
        UINT count = surface_formats(sc, formats, RTL_NUMBER_OF(formats));
        return find_format(formats, count, VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT);
    }
    return space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
}

static DXGI_COLOR_SPACE_TYPE default_space(DXGI_FORMAT format)
{
    return format == DXGI_FORMAT_R16G16B16A16_FLOAT ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                    : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
}

/* picks a surface format that keeps the back buffer's bytes unchanged, srgb or not. */
static VkFormat choose_format(D12SwapChain *sc, VkColorSpaceKHR *space)
{
    VkSurfaceFormatKHR formats[32];
    UINT count = surface_formats(sc, formats, RTL_NUMBER_OF(formats));
    VkColorSpaceKHR plain = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    *space = plain;
    VkFormat wanted;
    switch (sc->desc.Format) {
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        if (find_format(formats, count, VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT)) {
            *space = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
            return VK_FORMAT_R16G16B16A16_SFLOAT;
        }
        /* a standard range display clips at white, and the blit encodes the linear values. */
        wanted = VK_FORMAT_B8G8R8A8_SRGB;
        break;
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        wanted = VK_FORMAT_B8G8R8A8_SRGB;
        break;
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        wanted = VK_FORMAT_R8G8B8A8_SRGB;
        break;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
        wanted = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        if (sc->color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 &&
            find_format(formats, count, wanted, VK_COLOR_SPACE_HDR10_ST2084_EXT)) {
            *space = VK_COLOR_SPACE_HDR10_ST2084_EXT;
            return wanted;
        }
        break;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
        wanted = VK_FORMAT_R8G8B8A8_UNORM;
        break;
    default:
        wanted = VK_FORMAT_B8G8R8A8_UNORM;
        break;
    }
    if (find_format(formats, count, wanted, plain))
        return wanted;
    BOOL srgb = wanted == VK_FORMAT_B8G8R8A8_SRGB || wanted == VK_FORMAT_R8G8B8A8_SRGB;
    return srgb ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM;
}

static void send_metadata(D12SwapChain *sc)
{
    D12Vk *vk = &sc->device->vk;
    if (sc->swapchain && vk->vkSetHdrMetadataEXT)
        vk->vkSetHdrMetadataEXT(vk->device, 1, &sc->swapchain, &sc->metadata);
}

static VkResult create_swapchain(D12SwapChain *sc, VkPresentModeKHR mode)
{
    D12Vk *vk = &sc->device->vk;
    VkSurfaceCapabilitiesKHR caps;
    VkResult r = vk->vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk->physical, sc->surface, &caps);
    if (r != VK_SUCCESS)
        return r;
    if (!caps.currentExtent.width || !caps.currentExtent.height)
        return VK_NOT_READY;
    VkPresentModeKHR modes[8];
    UINT count = RTL_NUMBER_OF(modes);
    r = vk->vkGetPhysicalDeviceSurfacePresentModesKHR(vk->physical, sc->surface, &count, modes);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE)
        return r;
    VkPresentModeKHR chosen = VK_PRESENT_MODE_FIFO_KHR;
    for (UINT i = 0; i < count; i++)
        if (modes[i] == mode)
            chosen = mode;
    if (mode == VK_PRESENT_MODE_IMMEDIATE_KHR && chosen != mode)
        for (UINT i = 0; i < count; i++)
            if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR)
                chosen = VK_PRESENT_MODE_MAILBOX_KHR;
    VkSwapchainCreateInfoKHR info = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    info.surface = sc->surface;
    info.minImageCount = D12_MAX(caps.minImageCount, 3u);
    if (caps.maxImageCount)
        info.minImageCount = D12_MIN(info.minImageCount, caps.maxImageCount);
    info.imageFormat = choose_format(sc, &info.imageColorSpace);
    info.imageExtent = caps.currentExtent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    info.presentMode = chosen;
    info.clipped = TRUE;
    info.oldSwapchain = sc->swapchain;
    VkSwapchainKHR swapchain;
    r = vk->vkCreateSwapchainKHR(vk->device, &info, nullptr, &swapchain);
    if (r != VK_SUCCESS)
        return r;
    destroy_swapchain(sc);
    sc->swapchain = swapchain;
    UINT images = MAX_IMAGES;
    r = vk->vkGetSwapchainImagesKHR(vk->device, swapchain, &images, sc->images);
    if (r == VK_SUCCESS && (!images || images > MAX_IMAGES))
        r = VK_ERROR_INITIALIZATION_FAILED;
    VkSemaphoreCreateInfo sem = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    while (r == VK_SUCCESS && sc->image_count < images) {
        sc->present[sc->image_count] = VK_NULL_HANDLE;
        r = vk->vkCreateSemaphore(vk->device, &sem, nullptr, &sc->present[sc->image_count]);
        if (r == VK_SUCCESS)
            sc->image_count++;
    }
    if (r != VK_SUCCESS) {
        destroy_swapchain(sc);
        return r < 0 ? r : VK_ERROR_INITIALIZATION_FAILED;
    }
    sc->extent = caps.currentExtent;
    sc->format = info.imageFormat;
    sc->space = info.imageColorSpace;
    sc->mode = mode;
    sc->recreate = FALSE;
    if (sc->has_metadata)
        send_metadata(sc);
    return VK_SUCCESS;
}

/* committed render targets per the description, which shaders may also read. */
static HRESULT create_buffers(D12SwapChain *sc, DXGI_SWAP_CHAIN_DESC1 *swap, D12Resource **buffers)
{
    RECT client = {};
    GetClientRect(sc->window, &client);
    if (!swap->Width)
        swap->Width = D12_MAX(client.right - client.left, 1);
    if (!swap->Height)
        swap->Height = D12_MAX(client.bottom - client.top, 1);
    D3D12_RESOURCE_DESC1 desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = swap->Width;
    desc.Height = swap->Height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = swap->Format;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (swap->BufferUsage & DXGI_USAGE_UNORDERED_ACCESS)
        desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
    for (UINT i = 0; i < swap->BufferCount; i++) {
        HRESULT hr = D12CreateResource(sc->device, &heap, D3D12_HEAP_FLAG_NONE, &desc, nullptr, 0,
                                       D3D12_RESOURCE_STATE_PRESENT, nullptr, &buffers[i]);
        if (FAILED(hr))
            return hr;
    }
    return S_OK;
}

static void release_buffers(D12Resource **buffers)
{
    for (UINT i = 0; i < DXGI_MAX_SWAP_CHAIN_BUFFERS; i++)
        if (buffers[i]) {
            buffers[i]->iface.lpVtbl->Release(&buffers[i]->iface);
            buffers[i] = nullptr;
        }
}

/* ------------------------------------------------------------------ presenting */

enum {
    DP_PRELUDE, DP_MODE_CREATE, DP_SLOT_WAIT, DP_SLOT_INIT, DP_ACQUIRE, DP_ACQUIRE_RECREATE,
    DP_RECORD, DP_SUBMIT, DP_QUEUE_SETUP, DP_QUEUE_LOCK, DP_QUEUE_PRESENT, DP_LATENCY_SETUP,
    DP_LATENCY_WAIT, DP_FINISH, DP_TOTAL, DP_STAGE_COUNT,
};
enum {
    DP_INTERVAL_ZERO, DP_INTERVAL_NONZERO, DP_SLOT_WAIT_CALLS, DP_SLOT_WAIT_NONZERO,
    DP_SLOT_INIT_CALLS, DP_ACQUIRE_CALLS, DP_ACQUIRE_RETRIES, DP_RECREATE_CALLS,
    DP_SUBMIT_CALLS, DP_QUEUE_PRESENT_CALLS, DP_LATENCY_WAIT_CALLS, DP_LATENCY_WAIT_NONZERO,
    DP_COMPLETED, DP_EARLY_RETURN, DP_COUNTER_COUNT,
};
static const char *const present_profile_stages[] = {
    "prelude", "mode_create", "slot_wait", "slot_init", "acquire", "acquire_recreate",
    "record_blit", "queue_submit", "queue_setup", "queue_lock", "queue_present", "latency_setup",
    "latency_wait", "finish", "total",
};
static const char *const present_profile_counters[] = {
    "interval_zero", "interval_nonzero", "slot_wait_calls", "slot_wait_nonzero",
    "slot_init_calls", "acquire_calls", "acquire_retries", "recreate_calls",
    "submit_calls", "queue_present_calls", "latency_wait_calls", "latency_wait_nonzero",
    "completed", "early_return",
};

typedef struct D12PresentSample {
    UINT64 ticks[DP_STAGE_COUNT], counters[DP_COUNTER_COUNT];
    UINT64 begin, last;
    UINT stage;
} D12PresentSample;

/* Only clock reads and stack accumulation happen between checkpoints. Histogram
 * updates run after total ends. Repeated acquire attempts share one per-call bin. */
static inline void present_profile_next(D12PresentSample *sample, UINT stage)
{
    if (!sample)
        return;
    UINT64 now = MimeStageProfileNow();
    sample->ticks[sample->stage] += now - sample->last;
    sample->last = now;
    sample->stage = stage;
}

static HRESULT present_chain_error(D12Device *device, VkResult result)
{
    if (result == VK_NOT_READY || result == VK_ERROR_OUT_OF_DATE_KHR)
        return DXGI_STATUS_OCCLUDED;
    HRESULT hr = D12VkError(result);
    return result == VK_ERROR_DEVICE_LOST ? D12DeviceFail(device, hr) : hr;
}

static HRESULT present_body(D12SwapChain *sc, UINT interval, UINT flags, D12PresentSample *sample)
{
    D12Device *device = sc->device;
    D12Vk *vk = &device->vk;
    if (interval > 4)
        return DXGI_ERROR_INVALID_CALL;
    HRESULT hr = D12DeviceStatus(device, FALSE);
    if (FAILED(hr))
        return hr;
    if (IsIconic(sc->window))
        return DXGI_STATUS_OCCLUDED;
    if (flags & DXGI_PRESENT_TEST)
        return S_OK;
    UINT current = sc->current;
    D12Resource *back = sc->buffers[current];
    VkPresentModeKHR mode = interval ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_IMMEDIATE_KHR;
    VkResult r;
    if (!sc->swapchain || sc->mode != mode || sc->recreate) {
        present_profile_next(sample, DP_MODE_CREATE);
        if (sample)
            sample->counters[DP_RECREATE_CALLS]++;
        r = create_swapchain(sc, mode);
        if (r != VK_SUCCESS)
            return present_chain_error(device, r);
    }

    UINT slot = sc->present_count % SLOTS;
    present_profile_next(sample, DP_SLOT_WAIT);
    if (sample) {
        sample->counters[DP_SLOT_WAIT_CALLS]++;
        sample->counters[DP_SLOT_WAIT_NONZERO] += sc->slot_serial[slot] != 0;
    }
    hr = wait_serial(sc, sc->slot_serial[slot]);
    if (FAILED(hr))
        return hr;
    D12PresentGpuProfile *gpu = sc->gpu;
    if (gpu)
        gpu_profile_retire(gpu, slot, VK_SUCCESS);
    present_profile_next(sample, DP_SLOT_INIT);
    if (!sc->acquire[slot]) {
        if (sample)
            sample->counters[DP_SLOT_INIT_CALLS]++;
        VkSemaphoreCreateInfo sem = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore acquire;
        r = vk->vkCreateSemaphore(vk->device, &sem, nullptr, &acquire);
        if (r != VK_SUCCESS)
            return present_chain_error(device, r);
        VkCommandBufferAllocateInfo alloc = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        alloc.commandPool = sc->pool;
        alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc.commandBufferCount = 1;
        r = vk->vkAllocateCommandBuffers(vk->device, &alloc, &sc->commands[slot]);
        if (r != VK_SUCCESS) {
            vk->vkDestroySemaphore(vk->device, acquire, nullptr);
            return present_chain_error(device, r);
        }
        sc->acquire[slot] = acquire;
    }
    UINT index = 0;
    present_profile_next(sample, DP_ACQUIRE);
    if (sample)
        sample->counters[DP_ACQUIRE_CALLS]++;
    r = vk->vkAcquireNextImageKHR(vk->device, sc->swapchain, UINT64_MAX, sc->acquire[slot], VK_NULL_HANDLE, &index);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        present_profile_next(sample, DP_ACQUIRE_RECREATE);
        if (sample) {
            sample->counters[DP_RECREATE_CALLS]++;
            sample->counters[DP_ACQUIRE_RETRIES]++;
        }
        r = create_swapchain(sc, mode);
        if (r != VK_SUCCESS)
            return present_chain_error(device, r);
        present_profile_next(sample, DP_ACQUIRE);
        if (sample)
            sample->counters[DP_ACQUIRE_CALLS]++;
        r = vk->vkAcquireNextImageKHR(vk->device, sc->swapchain, UINT64_MAX, sc->acquire[slot], VK_NULL_HANDLE,
                                      &index);
    }
    if (r == VK_ERROR_DEVICE_LOST || r == VK_ERROR_OUT_OF_HOST_MEMORY || r == VK_ERROR_OUT_OF_DEVICE_MEMORY)
        return D12DeviceFail(device, D12VkError(r));
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
        return present_chain_error(device, r);

    present_profile_next(sample, DP_RECORD);
    VkCommandBuffer cmd = sc->commands[slot];
    r = vk->vkResetCommandBuffer(cmd, 0);
    if (r != VK_SUCCESS)
        return D12DeviceFail(device, D12VkError(r));
    VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    r = vk->vkBeginCommandBuffer(cmd, &begin);
    if (r != VK_SUCCESS)
        return D12DeviceFail(device, D12VkError(r));
    VkImageMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
    barrier.srcAccessMask = 0;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = sc->images[index];
    barrier.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    /* makes the program's back buffer writes visible to the copy/blit. */
    VkMemoryBarrier2 written = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    written.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                           VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    written.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT |
                            VK_ACCESS_2_TRANSFER_WRITE_BIT;
    written.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    written.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
    VkDependencyInfo dep = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &written;
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &barrier;
    vk->vkCmdPipelineBarrier2(cmd, &dep);
    dep.memoryBarrierCount = 0;
    UINT width = sc->source_width ? sc->source_width : sc->desc.Width;
    UINT height = sc->source_height ? sc->source_height : sc->desc.Height;
    VkImageBlit blit = {};
    blit.srcSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = (VkOffset3D){(INT)width, (INT)height, 1};
    blit.dstSubresource = blit.srcSubresource;
    blit.dstOffsets[1] = (VkOffset3D){(INT)sc->extent.width, (INT)sc->extent.height, 1};
    BOOL measure = gpu && !(sc->present_count % GPU_PROFILE_PERIOD);
    if (measure && gpu->pairs == GPU_PROFILE_PAIRS) {
        gpu->skipped++;
        measure = FALSE;
    }
    if (measure)
        vk->vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, gpu->pool, 2 * gpu->pairs);
    /* The pixel centers coincide and no color/alpha conversion is needed.
     * Never substitute a copy for scaling, cropping, sRGB, or HDR. */
    if (sc->copy_present && width && height && width == back->desc.Width && height == back->desc.Height &&
        width == sc->extent.width && height == sc->extent.height && sc->format == back->fmt->vk &&
        (sc->format == VK_FORMAT_R8G8B8A8_UNORM || sc->format == VK_FORMAT_B8G8R8A8_UNORM) &&
        (sc->desc.AlphaMode == DXGI_ALPHA_MODE_UNSPECIFIED || sc->desc.AlphaMode == DXGI_ALPHA_MODE_IGNORE) &&
        sc->color_space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 && sc->space == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
        VkImageCopy copy = {.srcSubresource = blit.srcSubresource, .dstSubresource = blit.dstSubresource,
                            .extent = {width, height, 1}};
        vk->vkCmdCopyImage(cmd, back->image, VK_IMAGE_LAYOUT_GENERAL, sc->images[index],
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        if (!sc->copy_logged) {
            D12Log("mime-d3d12-present-copy format=%u extent=%ux%u", (unsigned)sc->format, width, height);
            sc->copy_logged = TRUE;
        }
    } else {
        vk->vkCmdBlitImage(cmd, back->image, VK_IMAGE_LAYOUT_GENERAL, sc->images[index],
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
    }
    if (measure)
        vk->vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, gpu->pool, 2 * gpu->pairs + 1);
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
    barrier.dstAccessMask = 0;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    vk->vkCmdPipelineBarrier2(cmd, &dep);
    r = vk->vkEndCommandBuffer(cmd);
    if (r != VK_SUCCESS)
        return D12DeviceFail(device, D12VkError(r));

    VkSemaphoreSubmitInfo wait = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    wait.semaphore = sc->acquire[slot];
    wait.stageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    VkSemaphoreSubmitInfo signal = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    signal.semaphore = sc->present[index];
    signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    present_profile_next(sample, DP_SUBMIT);
    if (sample)
        sample->counters[DP_SUBMIT_CALLS]++;
    if (measure) {
        gpu->samples[gpu->pairs].submitted = MimeStageProfileNow();
    }
    UINT64 serial = D12QueueSubmit(sc->queue, &cmd, 1, &wait, 1, &signal, signal.semaphore ? 1 : 0);
    if (!serial)
        return D12DeviceStatus(device, FALSE);
    if (measure)
        gpu->pending[slot] = ++gpu->pairs;
    present_profile_next(sample, DP_QUEUE_SETUP);
    sc->slot_serial[slot] = serial;

    VkPresentInfoKHR info = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    if (signal.semaphore) {
        info.waitSemaphoreCount = 1;
        info.pWaitSemaphores = &sc->present[index];
    }
    info.swapchainCount = 1;
    info.pSwapchains = &sc->swapchain;
    info.pImageIndices = &index;
    present_profile_next(sample, DP_QUEUE_LOCK);
    AcquireSRWLockExclusive(sc->queue->queue_lock);
    present_profile_next(sample, DP_QUEUE_PRESENT);
    if (sample)
        sample->counters[DP_QUEUE_PRESENT_CALLS]++;
    r = device->submit_slot != MVK_D12_NO_SLOT ? vk->present(sc->queue->queue, &info, device->submit_slot)
                                              : vk->vkQueuePresentKHR(sc->queue->queue, &info);
    present_profile_next(sample, DP_LATENCY_SETUP);
    ReleaseSRWLockExclusive(sc->queue->queue_lock);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        sc->recreate = TRUE;
        return DXGI_STATUS_OCCLUDED;
    }
    if (r < 0)
        return D12DeviceFail(device, D12VkError(r));
    sc->current = (current + 1) % sc->desc.BufferCount;

    /* no more frames ahead of the gpu than the latency allows, 3 by default like dxgi. */
    sc->present_count++;
    UINT latency = sc->desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT ? sc->max_latency : 3;
    latency = D12_MAX(1u, D12_MIN(latency, (UINT)SLOTS - 1));
    present_profile_next(sample, DP_LATENCY_WAIT);
    if (sc->present_count > latency) {
        UINT64 latency_serial = sc->slot_serial[(sc->present_count - latency - 1) % SLOTS];
        if (sample) {
            sample->counters[DP_LATENCY_WAIT_CALLS]++;
            sample->counters[DP_LATENCY_WAIT_NONZERO] += latency_serial != 0;
        }
        hr = wait_serial(sc, latency_serial);
        if (FAILED(hr))
            return hr;
    }
    present_profile_next(sample, DP_FINISH);
    if (sc->latency)
        ReleaseSemaphore(sc->latency, 1, nullptr);
    if (sample)
        sample->counters[DP_COMPLETED]++;
    return S_OK;
}

static HRESULT present(D12SwapChain *sc, UINT interval, UINT flags)
{
    MimeStageProfile *p = sc->profile;
    if (!MimeStageProfileSample(p))
        return present_body(sc, interval, flags, nullptr);
    D12PresentSample sample = {};
    sample.counters[interval ? DP_INTERVAL_NONZERO : DP_INTERVAL_ZERO] = 1;
    sample.begin = sample.last = MimeStageProfileNow();
    sample.stage = DP_PRELUDE;
    HRESULT hr = present_body(sc, interval, flags, &sample);
    UINT64 end = MimeStageProfileNow();
    sample.ticks[sample.stage] += end - sample.last;
    sample.ticks[DP_TOTAL] = end - sample.begin;
    sample.counters[DP_EARLY_RETURN] = !sample.counters[DP_COMPLETED];
    for (UINT i = 0; i < DP_STAGE_COUNT; i++)
        MimeStageProfileAdd(p, i, sample.ticks[i]);
    for (UINT i = 0; i < DP_COUNTER_COUNT; i++)
        p->counters[i] += sample.counters[i];
    return hr;
}

/* ------------------------------------------------------------------ IDXGISwapChain4 */

static HRESULT STDMETHODCALLTYPE sc_query(IDXGISwapChain4 *iface, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IDXGIObject) ||
        IsEqualGUID(riid, &IID_IDXGIDeviceSubObject) || IsEqualGUID(riid, &IID_IDXGISwapChain) ||
        IsEqualGUID(riid, &IID_IDXGISwapChain1) || IsEqualGUID(riid, &IID_IDXGISwapChain2) ||
        IsEqualGUID(riid, &IID_IDXGISwapChain3) || IsEqualGUID(riid, &IID_IDXGISwapChain4)) {
        InterlockedIncrement(&impl(iface)->refs);
        *out = iface;
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE sc_add_ref(IDXGISwapChain4 *iface) { return InterlockedIncrement(&impl(iface)->refs); }

static void leave_fullscreen(D12SwapChain *sc);

/* These objects also exist during initial fullscreen entry. At that point
 * no frame has been submitted and unrelated queue work must stay pending. */
static void release_creation_resources(D12SwapChain *sc)
{
    D12Vk *vk = &sc->device->vk;
    if (sc->pool)
        vk->vkDestroyCommandPool(vk->device, sc->pool, nullptr);
    if (sc->surface)
        vk->vkDestroySurfaceKHR(vk->instance, sc->surface, nullptr);
    release_buffers(sc->buffers);
    if (sc->latency)
        CloseHandle(sc->latency);
    MimePrivateClear(&sc->data);
    sc->factory->lpVtbl->Release(sc->factory);
    sc->queue->iface.lpVtbl->Release(&sc->queue->iface);
    HeapFree(GetProcessHeap(), 0, sc);
}

static ULONG STDMETHODCALLTYPE sc_release(IDXGISwapChain4 *iface)
{
    D12SwapChain *sc = impl(iface);
    ULONG refs = InterlockedDecrement(&sc->refs);
    if (refs)
        return refs;
    D12Vk *vk = &sc->device->vk;
    if (sc->fullscreen_state)
        leave_fullscreen(sc);
    VkResult idle = D12QueueWaitIdle(sc->queue);
    gpu_profile_destroy(sc, idle);
    destroy_swapchain(sc);
    for (UINT i = 0; i < SLOTS; i++)
        if (sc->acquire[i])
            vk->vkDestroySemaphore(vk->device, sc->acquire[i], nullptr);
    MimeStageProfileDestroy(sc->profile, "d3d12_present", sc, present_profile_stages, DP_STAGE_COUNT,
                            present_profile_counters, DP_COUNTER_COUNT, D12Log);
    release_creation_resources(sc);
    return 0;
}

static HRESULT STDMETHODCALLTYPE sc_set_private_data(IDXGISwapChain4 *iface, REFGUID guid, UINT size,
                                                     const void *data)
{
    return MimePrivateSet(&impl(iface)->data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE sc_set_private_data_interface(IDXGISwapChain4 *iface, REFGUID guid,
                                                               const IUnknown *unknown)
{
    return MimePrivateSetInterface(&impl(iface)->data, guid, unknown);
}

static HRESULT STDMETHODCALLTYPE sc_get_private_data(IDXGISwapChain4 *iface, REFGUID guid, UINT *size, void *data)
{
    return MimePrivateGet(&impl(iface)->data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE sc_get_parent(IDXGISwapChain4 *iface, REFIID riid, void **parent)
{
    IDXGIFactory *factory = impl(iface)->factory;
    return factory->lpVtbl->QueryInterface(factory, riid, parent);
}

/* the device of a Direct3D 12 swap chain is its queue. */
static HRESULT STDMETHODCALLTYPE sc_get_device(IDXGISwapChain4 *iface, REFIID riid, void **device)
{
    D12Queue *queue = impl(iface)->queue;
    return queue->iface.lpVtbl->QueryInterface(&queue->iface, riid, device);
}

static HRESULT STDMETHODCALLTYPE sc_present(IDXGISwapChain4 *iface, UINT interval, UINT flags)
{
    return present(impl(iface), interval, flags);
}

static HRESULT STDMETHODCALLTYPE sc_get_buffer(IDXGISwapChain4 *iface, UINT index, REFIID riid, void **surface)
{
    D12SwapChain *sc = impl(iface);
    if (!surface)
        return DXGI_ERROR_INVALID_CALL;
    *surface = nullptr;
    if (index >= sc->desc.BufferCount || !sc->buffers[index])
        return DXGI_ERROR_INVALID_CALL;
    return sc->buffers[index]->iface.lpVtbl->QueryInterface(&sc->buffers[index]->iface, riid, surface);
}

static BOOL fullscreen_style(LONG style, LONG ex_style)
{
    return !(style & 0x80CF0000) && (ex_style & 0x789) == WS_EX_TOPMOST;
}

static HRESULT window_error(void)
{
    DWORD error = GetLastError();
    return error ? HRESULT_FROM_WIN32(error) : DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
}

static HRESULT enter_fullscreen(D12SwapChain *sc, IDXGIOutput *output)
{
    DXGI_OUTPUT_DESC desc;
    HRESULT hr = output->lpVtbl->GetDesc(output, &desc);
    if (FAILED(hr))
        return hr;
    BOOL entering = !sc->fullscreen_state;
    LONG style = GetWindowLongW(sc->window, GWL_STYLE), ex_style = GetWindowLongW(sc->window, GWL_EXSTYLE);
    if (!fullscreen_style(style, ex_style)) {
        if (!GetWindowRect(sc->window, &sc->windowed_rect))
            return window_error();
        sc->windowed_style = style;
        sc->windowed_ex_style = ex_style;
        sc->windowed_saved = TRUE;
        SetLastError(0);
        if (!SetWindowLongW(sc->window, GWL_STYLE, style & 0x7F30FFFF) && GetLastError())
            goto failed;
        SetLastError(0);
        if (!SetWindowLongW(sc->window, GWL_EXSTYLE, ex_style & 0xFFFFF87E) && GetLastError())
            goto failed;
    }
    RECT r = desc.DesktopCoordinates;
    SetLastError(0);
    if (!SetWindowPos(sc->window, HWND_TOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top,
                      SWP_NOACTIVATE | SWP_FRAMECHANGED) ||
        !SetWindowPos(sc->window, nullptr, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE))
        goto failed;
    return S_OK;

failed:
    hr = window_error();
    if (entering)
        leave_fullscreen(sc);
    return hr;
}

/* an owned output knows when its swap chain lets go, and shows gdi's gamma again. */
static void own(IDXGIOutput *output, BOOL owned)
{
    IMimeDXGIOutput *mime;
    if (SUCCEEDED(output->lpVtbl->QueryInterface(output, &IID_IMimeDXGIOutput, (void **)&mime))) {
        mime->lpVtbl->SetFullscreenOwner(mime, owned);
        mime->lpVtbl->Release(mime);
    }
}

static void disown(D12SwapChain *sc)
{
    if (!sc->owned)
        return;
    own(sc->owned, FALSE);
    sc->owned->lpVtbl->Release(sc->owned);
    sc->owned = nullptr;
}

static void leave_fullscreen(D12SwapChain *sc)
{
    disown(sc);
    if (!sc->windowed_saved)
        return;
    SetWindowLongW(sc->window, GWL_STYLE, sc->windowed_style);
    SetWindowLongW(sc->window, GWL_EXSTYLE, sc->windowed_ex_style);
    RECT r = sc->windowed_rect;
    SetWindowPos(sc->window, HWND_NOTOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOACTIVATE | SWP_FRAMECHANGED);
    sc->windowed_saved = FALSE;
}

static HRESULT STDMETHODCALLTYPE sc_get_containing_output(IDXGISwapChain4 *iface, IDXGIOutput **output)
{
    if (!output)
        return DXGI_ERROR_INVALID_CALL;
    IDXGIOutput *owned = impl(iface)->owned;
    if (owned) {
        owned->lpVtbl->AddRef(owned);
        *output = owned;
        return S_OK;
    }
    IDXGIAdapter *adapter = impl(iface)->device->adapter;
    return adapter->lpVtbl->EnumOutputs(adapter, 0, output);
}

static HRESULT STDMETHODCALLTYPE sc_set_fullscreen_state(IDXGISwapChain4 *iface, BOOL fullscreen, IDXGIOutput *target)
{
    D12SwapChain *sc = impl(iface);
    if (!fullscreen && target)
        return DXGI_ERROR_INVALID_CALL;
    if (fullscreen) {
        IDXGIOutput *output = target;
        HRESULT hr;
        if (output)
            output->lpVtbl->AddRef(output);
        else if (FAILED(hr = sc_get_containing_output(iface, &output)))
            return hr;
        hr = enter_fullscreen(sc, output);
        if (FAILED(hr)) {
            output->lpVtbl->Release(output);
            return hr;
        }
        disown(sc);
        /* the output is the swap chain's until it leaves fullscreen. */
        own(output, TRUE);
        sc->owned = output;
    } else if (sc->fullscreen_state) {
        leave_fullscreen(sc);
    }
    sc->fullscreen_state = !!fullscreen;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_fullscreen_state(IDXGISwapChain4 *iface, BOOL *fullscreen,
                                                         IDXGIOutput **target)
{
    D12SwapChain *sc = impl(iface);
    if (fullscreen)
        *fullscreen = sc->fullscreen_state;
    if (target) {
        *target = nullptr;
        if (sc->fullscreen_state)
            sc_get_containing_output(iface, target);
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_desc(IDXGISwapChain4 *iface, DXGI_SWAP_CHAIN_DESC *desc)
{
    D12SwapChain *sc = impl(iface);
    if (!desc)
        return E_INVALIDARG;
    memset(desc, 0, sizeof(*desc));
    desc->BufferDesc.Width = sc->desc.Width;
    desc->BufferDesc.Height = sc->desc.Height;
    desc->BufferDesc.RefreshRate = sc->fullscreen.RefreshRate;
    desc->BufferDesc.Format = sc->desc.Format;
    desc->BufferDesc.ScanlineOrdering = sc->fullscreen.ScanlineOrdering;
    desc->BufferDesc.Scaling = sc->fullscreen.Scaling;
    desc->SampleDesc = sc->desc.SampleDesc;
    desc->BufferUsage = sc->desc.BufferUsage;
    desc->BufferCount = sc->desc.BufferCount;
    desc->OutputWindow = sc->window;
    desc->Windowed = !sc->fullscreen_state;
    desc->SwapEffect = sc->desc.SwapEffect;
    desc->Flags = sc->desc.Flags;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_resize_buffers(IDXGISwapChain4 *iface, UINT count, UINT width, UINT height,
                                                   DXGI_FORMAT format, UINT flags)
{
    D12SwapChain *sc = impl(iface);
    /* the program must have let go of every back buffer. */
    for (UINT i = 0; i < DXGI_MAX_SWAP_CHAIN_BUFFERS; i++)
        if (sc->buffers[i] && sc->buffers[i]->child.refs > 1)
            return DXGI_ERROR_INVALID_CALL;
    if (count > DXGI_MAX_SWAP_CHAIN_BUFFERS)
        return DXGI_ERROR_INVALID_CALL;
    VkResult idle = D12QueueWaitIdle(sc->queue);
    if (idle != VK_SUCCESS) {
        HRESULT removed = D12DeviceStatus(sc->device, FALSE);
        return FAILED(removed) ? removed : D12VkError(idle);
    }
    DXGI_SWAP_CHAIN_DESC1 next = sc->desc;
    if (count)
        next.BufferCount = count;
    if (format != DXGI_FORMAT_UNKNOWN)
        next.Format = format;
    next.Width = width;
    next.Height = height;
    next.Flags = flags;
    D12Resource *buffers[DXGI_MAX_SWAP_CHAIN_BUFFERS] = {};
    HRESULT hr = create_buffers(sc, &next, buffers);
    if (FAILED(hr)) {
        release_buffers(buffers);
        return hr;
    }
    release_buffers(sc->buffers);
    memcpy(sc->buffers, buffers, sizeof(buffers));
    sc->desc = next;
    sc->current = 0;
    sc->source_width = sc->source_height = 0;
    if (!space_supported(sc, sc->color_space))
        sc->color_space = default_space(sc->desc.Format);
    VkColorSpaceKHR space;
    sc->recreate |= sc->swapchain && (choose_format(sc, &space) != sc->format || space != sc->space);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_resize_target(IDXGISwapChain4 *iface, const DXGI_MODE_DESC *mode)
{
    D12SwapChain *sc = impl(iface);
    if (!mode)
        return DXGI_ERROR_INVALID_CALL;
    if (sc->fullscreen_state || !mode->Width || !mode->Height)
        return S_OK;
    RECT rect = {0, 0, (LONG)mode->Width, (LONG)mode->Height};
    AdjustWindowRectEx(&rect, GetWindowLongW(sc->window, GWL_STYLE), FALSE, GetWindowLongW(sc->window, GWL_EXSTYLE));
    SetWindowPos(sc->window, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_frame_statistics(IDXGISwapChain4 *iface, DXGI_FRAME_STATISTICS *stats)
{
    if (!stats)
        return E_INVALIDARG;
    memset(stats, 0, sizeof(*stats));
    return DXGI_ERROR_FRAME_STATISTICS_DISJOINT;
}

static HRESULT STDMETHODCALLTYPE sc_get_last_present_count(IDXGISwapChain4 *iface, UINT *count)
{
    if (!count)
        return E_INVALIDARG;
    *count = impl(iface)->present_count;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_desc1(IDXGISwapChain4 *iface, DXGI_SWAP_CHAIN_DESC1 *desc)
{
    if (!desc)
        return E_INVALIDARG;
    *desc = impl(iface)->desc;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_fullscreen_desc(IDXGISwapChain4 *iface, DXGI_SWAP_CHAIN_FULLSCREEN_DESC *desc)
{
    if (!desc)
        return E_INVALIDARG;
    *desc = impl(iface)->fullscreen;
    desc->Windowed = !impl(iface)->fullscreen_state;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_hwnd(IDXGISwapChain4 *iface, HWND *hwnd)
{
    if (!hwnd)
        return DXGI_ERROR_INVALID_CALL;
    *hwnd = impl(iface)->window;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_core_window(IDXGISwapChain4 *iface, REFIID riid, void **window)
{
    if (window)
        *window = nullptr;
    return DXGI_ERROR_INVALID_CALL;
}

static HRESULT STDMETHODCALLTYPE sc_present1(IDXGISwapChain4 *iface, UINT interval, UINT flags,
                                             const DXGI_PRESENT_PARAMETERS *parameters)
{
    return sc_present(iface, interval, flags);
}

static BOOL STDMETHODCALLTYPE sc_is_temporary_mono_supported(IDXGISwapChain4 *iface) { return FALSE; }

static HRESULT STDMETHODCALLTYPE sc_get_restrict_to_output(IDXGISwapChain4 *iface, IDXGIOutput **output)
{
    if (!output)
        return E_INVALIDARG;
    *output = nullptr;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_set_background_color(IDXGISwapChain4 *iface, const DXGI_RGBA *color)
{
    if (!color)
        return E_INVALIDARG;
    impl(iface)->background = *color;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_background_color(IDXGISwapChain4 *iface, DXGI_RGBA *color)
{
    if (!color)
        return E_INVALIDARG;
    *color = impl(iface)->background;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_set_rotation(IDXGISwapChain4 *iface, DXGI_MODE_ROTATION rotation)
{
    return rotation == DXGI_MODE_ROTATION_IDENTITY ? S_OK : DXGI_ERROR_UNSUPPORTED;
}

static HRESULT STDMETHODCALLTYPE sc_get_rotation(IDXGISwapChain4 *iface, DXGI_MODE_ROTATION *rotation)
{
    if (!rotation)
        return E_INVALIDARG;
    *rotation = DXGI_MODE_ROTATION_IDENTITY;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_set_source_size(IDXGISwapChain4 *iface, UINT width, UINT height)
{
    D12SwapChain *sc = impl(iface);
    if (!width || !height || width > sc->desc.Width || height > sc->desc.Height)
        return E_INVALIDARG;
    sc->source_width = width;
    sc->source_height = height;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_source_size(IDXGISwapChain4 *iface, UINT *width, UINT *height)
{
    D12SwapChain *sc = impl(iface);
    if (!width || !height)
        return E_INVALIDARG;
    *width = sc->source_width ? sc->source_width : sc->desc.Width;
    *height = sc->source_height ? sc->source_height : sc->desc.Height;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_set_maximum_frame_latency(IDXGISwapChain4 *iface, UINT latency)
{
    D12SwapChain *sc = impl(iface);
    if (!(sc->desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) || !latency || latency > 16)
        return DXGI_ERROR_INVALID_CALL;
    UINT old = sc->max_latency;
    sc->max_latency = latency;
    if (sc->latency && latency > old)
        ReleaseSemaphore(sc->latency, (LONG)(latency - old), nullptr);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_maximum_frame_latency(IDXGISwapChain4 *iface, UINT *latency)
{
    D12SwapChain *sc = impl(iface);
    if (!latency || !(sc->desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT))
        return DXGI_ERROR_INVALID_CALL;
    *latency = sc->max_latency;
    return S_OK;
}

static HANDLE STDMETHODCALLTYPE sc_get_frame_latency_waitable_object(IDXGISwapChain4 *iface)
{
    D12SwapChain *sc = impl(iface);
    HANDLE handle = nullptr;
    if (sc->latency)
        DuplicateHandle(GetCurrentProcess(), sc->latency, GetCurrentProcess(), &handle, 0, FALSE,
                        DUPLICATE_SAME_ACCESS);
    return handle;
}

static HRESULT STDMETHODCALLTYPE sc_set_matrix_transform(IDXGISwapChain4 *iface, const DXGI_MATRIX_3X2_F *matrix)
{
    return DXGI_ERROR_INVALID_CALL;
}

static HRESULT STDMETHODCALLTYPE sc_get_matrix_transform(IDXGISwapChain4 *iface, DXGI_MATRIX_3X2_F *matrix)
{
    return DXGI_ERROR_INVALID_CALL;
}

static UINT STDMETHODCALLTYPE sc_get_current_back_buffer_index(IDXGISwapChain4 *iface) { return impl(iface)->current; }

static HRESULT STDMETHODCALLTYPE sc_check_color_space_support(IDXGISwapChain4 *iface, DXGI_COLOR_SPACE_TYPE space,
                                                              UINT *support)
{
    if (!support)
        return E_INVALIDARG;
    *support = space_supported(impl(iface), space) ? 1 /* DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT */ : 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_set_color_space1(IDXGISwapChain4 *iface, DXGI_COLOR_SPACE_TYPE space)
{
    D12SwapChain *sc = impl(iface);
    if (!space_supported(sc, space))
        return E_INVALIDARG;
    if (sc->color_space == space)
        return S_OK;
    sc->color_space = space;
    sc->recreate |= sc->swapchain != VK_NULL_HANDLE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_resize_buffers1(IDXGISwapChain4 *iface, UINT count, UINT width, UINT height,
                                                    DXGI_FORMAT format, UINT flags, const UINT *node_masks,
                                                    IUnknown *const *queues)
{
    return sc_resize_buffers(iface, count, width, height, format, flags);
}

static HRESULT STDMETHODCALLTYPE sc_set_hdr_meta_data(IDXGISwapChain4 *iface, DXGI_HDR_METADATA_TYPE type, UINT size,
                                                      void *metadata)
{
    D12SwapChain *sc = impl(iface);
    VkHdrMetadataEXT *v = &sc->metadata;
    if (type == DXGI_HDR_METADATA_TYPE_NONE) {
        /* all zero tells the host to describe the monitor again. */
        *v = (VkHdrMetadataEXT){VK_STRUCTURE_TYPE_HDR_METADATA_EXT};
        if (sc->has_metadata)
            send_metadata(sc);
        sc->has_metadata = FALSE;
        return S_OK;
    }
    const DXGI_HDR_METADATA_HDR10 *m = metadata;
    if (type != DXGI_HDR_METADATA_TYPE_HDR10 || size != sizeof(*m) || !m)
        return E_INVALIDARG;
    *v = (VkHdrMetadataEXT){VK_STRUCTURE_TYPE_HDR_METADATA_EXT};
    v->displayPrimaryRed = (VkXYColorEXT){m->RedPrimary[0] / 50000.0f, m->RedPrimary[1] / 50000.0f};
    v->displayPrimaryGreen = (VkXYColorEXT){m->GreenPrimary[0] / 50000.0f, m->GreenPrimary[1] / 50000.0f};
    v->displayPrimaryBlue = (VkXYColorEXT){m->BluePrimary[0] / 50000.0f, m->BluePrimary[1] / 50000.0f};
    v->whitePoint = (VkXYColorEXT){m->WhitePoint[0] / 50000.0f, m->WhitePoint[1] / 50000.0f};
    /* documented as whole nits, but Microsoft's samples and the games that follow them give ten thousandths. */
    v->maxLuminance = m->MaxMasteringLuminance > 10000 ? m->MaxMasteringLuminance / 10000.0f
                                                       : (float)m->MaxMasteringLuminance;
    v->minLuminance = m->MinMasteringLuminance / 10000.0f;
    v->maxContentLightLevel = m->MaxContentLightLevel;
    v->maxFrameAverageLightLevel = m->MaxFrameAverageLightLevel;
    sc->has_metadata = TRUE;
    send_metadata(sc);
    return S_OK;
}

static const IDXGISwapChain4Vtbl sc_vtbl = {
    sc_query,
    sc_add_ref,
    sc_release,
    sc_set_private_data,
    sc_set_private_data_interface,
    sc_get_private_data,
    sc_get_parent,
    sc_get_device,
    sc_present,
    sc_get_buffer,
    sc_set_fullscreen_state,
    sc_get_fullscreen_state,
    sc_get_desc,
    sc_resize_buffers,
    sc_resize_target,
    sc_get_containing_output,
    sc_get_frame_statistics,
    sc_get_last_present_count,
    sc_get_desc1,
    sc_get_fullscreen_desc,
    sc_get_hwnd,
    sc_get_core_window,
    sc_present1,
    sc_is_temporary_mono_supported,
    sc_get_restrict_to_output,
    sc_set_background_color,
    sc_get_background_color,
    sc_set_rotation,
    sc_get_rotation,
    sc_set_source_size,
    sc_get_source_size,
    sc_set_maximum_frame_latency,
    sc_get_maximum_frame_latency,
    sc_get_frame_latency_waitable_object,
    sc_set_matrix_transform,
    sc_get_matrix_transform,
    sc_get_current_back_buffer_index,
    sc_check_color_space_support,
    sc_set_color_space1,
    sc_resize_buffers1,
    sc_set_hdr_meta_data,
};

/* Direct3D 12 swap chains flip: at least two buffers, none multisampled. */
HRESULT D12CreateSwapChain(D12Queue *queue, IDXGIFactory *factory, HWND window, const DXGI_SWAP_CHAIN_DESC1 *desc,
                           const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *fullscreen, IDXGISwapChain1 **out)
{
    if (!out)
        return DXGI_ERROR_INVALID_CALL;
    *out = nullptr;
    D12Device *device = queue->child.device;
    BOOL flip = desc->SwapEffect == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL || desc->SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (!flip || desc->BufferCount < 2 || desc->BufferCount > DXGI_MAX_SWAP_CHAIN_BUFFERS ||
        desc->SampleDesc.Count != 1)
        return DXGI_ERROR_INVALID_CALL;
    D12SwapChain *sc = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*sc));
    if (!sc)
        return E_OUTOFMEMORY;
    sc->iface.lpVtbl = &sc_vtbl;
    sc->refs = 1;
    sc->queue = queue;
    sc->device = device;
    sc->factory = factory;
    sc->window = window;
    sc->desc = *desc;
    if (fullscreen)
        sc->fullscreen = *fullscreen;
    else
        sc->fullscreen.Windowed = TRUE;
    sc->fullscreen_state = !sc->fullscreen.Windowed;
    sc->max_latency = 1;
    sc->color_space = default_space(sc->desc.Format);
    VkCommandPoolCreateInfo pool = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = queue->family;
    HRESULT hr = device->vk.vkCreateCommandPool(device->vk.device, &pool, nullptr, &sc->pool) == VK_SUCCESS
                     ? create_buffers(sc, &sc->desc, sc->buffers)
                     : E_OUTOFMEMORY;
    VkWin32SurfaceCreateInfoKHR surface = {VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    surface.hinstance = GetModuleHandleW(nullptr);
    surface.hwnd = window;
    if (SUCCEEDED(hr) &&
        device->vk.vkCreateWin32SurfaceKHR(device->vk.instance, &surface, nullptr, &sc->surface) != VK_SUCCESS)
        hr = DXGI_ERROR_UNSUPPORTED;
    if (FAILED(hr)) {
        release_buffers(sc->buffers);
        if (sc->pool)
            device->vk.vkDestroyCommandPool(device->vk.device, sc->pool, nullptr);
        HeapFree(GetProcessHeap(), 0, sc);
        return hr;
    }
    if (desc->Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)
        sc->latency = CreateSemaphoreW(nullptr, sc->max_latency, 16, nullptr);
    factory->lpVtbl->AddRef(factory);
    queue->iface.lpVtbl->AddRef(&queue->iface);
    if (sc->fullscreen_state) {
        sc->fullscreen_state = FALSE;
        hr = sc_set_fullscreen_state(&sc->iface, TRUE, nullptr);
        if (FAILED(hr)) {
            release_creation_resources(sc);
            return hr;
        }
    }
    sc->profile = MimeStageProfileCreate("MIME_D3D12_PROFILE");
    sc->gpu = gpu_profile_create(sc);
    char copy[2];
    sc->copy_present = GetEnvironmentVariableA("MIME_D3D12_PRESENT_COPY", copy, sizeof(copy)) == 1 && copy[0] == '1';
    *out = (IDXGISwapChain1 *)&sc->iface;
    return S_OK;
}
