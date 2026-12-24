/*
 * swap chains. the back buffer is an ordinary device texture. Present blits it, scaled to the client area, to an
 * image of a vulkan swap chain on the window and presents that. sync interval 0 presents immediately, others use
 * fifo, and switching between them recreates the vulkan swap chain. with a flip model the program still sees one
 * back buffer, as in direct3d 11.
 *
 * composition swap chains have no window. Present copies the back buffer to a texture of its own, which dcomp.dll
 * draws into the windows it composes, and notifies it. the sync interval paces the caller to display blanks like
 * the compositor would: a frame shows at the first blank after it was presented once the previous frame has had
 * its intervals, and Present waits when more frames than the latency allows are still to show.
 */
#include "d3d11_private.h"
#include "present_latency.h"
#include "present_profile.h"
#include <mime/ntapi.h>
#include <mime/mvk_wsi_fifo.h>
#include <mime/vblank.h>

#define MAX_IMAGES D3D_SWAPCHAIN_IMAGES
#define SEMAPHORES 16

#define MAX_LISTENERS 4
#define SHOWN_FRAMES 32

struct D3dSwapChain {
    IDXGISwapChain4 iface;
    IMimeDXGICompositionSource source;
    IMimeDXGICompositionDirect attachment;
    IDXGISwapChainMedia media;
    LONG refs;
    LONG internal_refs;
    D3dDevice *device;
    IDXGIFactory *factory;
    HWND window;
    DXGI_SWAP_CHAIN_DESC1 desc;
    DXGI_SWAP_CHAIN_FULLSCREEN_DESC fullscreen;
    BOOL fullscreen_state;
    /* the output a fullscreen swap chain owns and controls the gamma of. */
    IDXGIOutput *owned;
    IDXGIOutput *restrict_to;
    /* window placement saved before going fullscreen. */
    BOOL windowed_saved;
    RECT windowed_rect;
    LONG windowed_style, windowed_ex_style;
    D3dResource *back;
    /* a multisampled back buffer resolves here before the blit. */
    D3dResource *resolved;
    MimePrivateData data;

    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    BOOL premultiplied;
    VkFormat format;
    VkExtent2D extent;
    VkPresentModeKHR mode;
    UINT image_count;
    VkImage images[MAX_IMAGES];
    VkSemaphore present[MAX_IMAGES];
    VkSemaphore acquire[SEMAPHORES];
    UINT64 acquire_serial[SEMAPHORES];

    D3dSwapChain *next_direct;
    BOOL direct;
    BOOL preserve_pending;
    UINT current_image, last_direct;
    BOOL image_initialized[MAX_IMAGES];
    UINT acquire_count;
    HWND direct_window;
    HWND rejected_window;
    BOOL direct_showing;
    UINT64 front_serial;

    UINT present_count;
    UINT64 frame_serials[16];
    LONGLONG pace_hz, pace_start, pace_deadline, pace_period;
    LONGLONG pace_previous, pace_longest;
    UINT pace_frames;
    UINT max_latency;
    HANDLE latency;
    D11PresentProfile *present_profile;
    DXGI_COLOR_SPACE_TYPE color_space;
    VkColorSpaceKHR space;
    BOOL has_metadata;
    VkHdrMetadataEXT metadata;
    DXGI_MODE_ROTATION rotation;
    DXGI_RGBA background;
    UINT source_width, source_height;

    /* composition: the last presented frame and the listeners for the next one. */
    BOOL composition;
    HANDLE surface_handle;
    CRITICAL_SECTION frame_lock;
    D3dResource *front;
    BOOL front_valid;
    UINT64 frame_serial;
    DXGI_MATRIX_3X2_F matrix;
    struct {
        MIME_COMPOSITION_LISTENER function;
        void *context;
    } listeners[MAX_LISTENERS];
    /* id of each recent present and the blank it shows at. */
    struct {
        UINT id;
        UINT64 blank;
    } shown[SHOWN_FRAMES];
  UINT shown_index;
  UINT64 last_blank;
  UINT last_interval;
    UINT present_duration;
};

static D3dSwapChain *impl(IDXGISwapChain4 *iface) { return CONTAINING_RECORD(iface, D3dSwapChain, iface); }
static D3dSwapChain *source_impl(IMimeDXGICompositionSource *iface)
{
    return CONTAINING_RECORD(iface, D3dSwapChain, source);
}
static D3dSwapChain *media_impl(IDXGISwapChainMedia *iface) { return CONTAINING_RECORD(iface, D3dSwapChain, media); }

/* ------------------------------------------------------------------ the vulkan swap chain */

static BOOL copy_direct_image(D3dSwapChain *sc, VkImage src, VkImage dst)
{
    D3dDevice *device = sc->device;
    D3dContext *c = device->immediate;
    VkCommandBuffer cmd = D3dContextCommandsRaw(c, TRUE);
    if (!cmd)
        return FALSE;
    const VkImageSubresourceLayers color = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    VkImageCopy copy = {.srcSubresource = color, .dstSubresource = color,
                        .extent = {sc->back->tex.width, sc->back->tex.height, 1}};
    device->vk.vkCmdCopyImage(cmd, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    c->pending_barrier = D3D_BARRIER_FULL;
    D3dContextUse(c, sc->back);
    return TRUE;
}

static void set_preserve(D3dSwapChain *sc, BOOL pending)
{
    if (pending == sc->preserve_pending)
        return;
    if (pending)
        sc->device->direct_preserves++;
    else
        sc->device->direct_preserves--;
    sc->preserve_pending = pending;
}

/* DComp can also sample the retained back buffer of a legacy HWND discard chain. */
static BOOL preserves_back_buffer(const D3dSwapChain *sc)
{
    return sc->desc.SwapEffect == DXGI_SWAP_EFFECT_DISCARD || sc->desc.SwapEffect == DXGI_SWAP_EFFECT_SEQUENTIAL ||
           sc->desc.SwapEffect == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
}

/* Materialize retained pixels before a read or partial redraw. */
BOOL D3dPreserveDirectBackBuffers(D3dContext *c, const D3dResource *overwrite)
{
    D3dSwapChain *discard = nullptr;
    for (D3dSwapChain *sc = c->child.device->direct_swapchains; sc; sc = sc->next_direct) {
        if (!sc->preserve_pending)
            continue;
        if (sc->back == overwrite) {
            discard = sc;
            continue;
        }
        if (!copy_direct_image(sc, sc->images[sc->last_direct], sc->back->tex.image))
            return FALSE;
        set_preserve(sc, FALSE);
    }
    if (discard) {
        if (!D3dContextCommandsRaw(c, TRUE))
            return FALSE;
        set_preserve(discard, FALSE);
    }
    return TRUE;
}

static void destroy_swapchain(D3dSwapChain *sc)
{
    D3dDevice *device = sc->device;
    D3dVk *vk = &device->vk;
    sc->pace_start = 0;
    if (!sc->swapchain)
        return;
    if (sc->direct && sc->back && sc->current_image < sc->image_count && device->removed == S_OK) {
        UINT current = sc->preserve_pending ? sc->last_direct : sc->current_image;
        if (!copy_direct_image(sc, sc->images[current], sc->back->backing_image))
            D3dCheckResult(device, VK_ERROR_DEVICE_LOST);
    }
    /* Submit a pending acquire even if the app has not recorded any draws yet. */
    if (sc->direct && sc->acquire_count && sc->acquire_serial[(sc->acquire_count - 1) % SEMAPHORES] >= device->next_serial)
        D3dContextSubmit(device->immediate, nullptr, nullptr);
    else
        D3dContextFlush(device->immediate);
    vk->vkDeviceWaitIdle(vk->device);
    if (sc->direct) {
        D3dWaitSerial(device, device->next_serial - 1);
        if (sc->back) {
            D3dResourceRestoreSwapchainImage(sc->back);
            D3dContextRefreshResource(device->immediate, sc->back);
        }
        for (D3dSwapChain **link = &device->direct_swapchains; *link; link = &(*link)->next_direct)
            if (*link == sc) {
                *link = sc->next_direct;
                break;
            }
        set_preserve(sc, FALSE);
        sc->direct = FALSE;
        sc->next_direct = nullptr;
        sc->current_image = sc->last_direct = MAX_IMAGES;
        sc->direct_showing = FALSE;
    }
    for (UINT i = 0; i < sc->image_count; i++) {
        if (sc->present[i]) {
            vk->vkDestroySemaphore(vk->device, sc->present[i], nullptr);
            sc->present[i] = VK_NULL_HANDLE;
        }
    }
    vk->vkDestroySwapchainKHR(vk->device, sc->swapchain, nullptr);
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

static UINT surface_formats(D3dSwapChain *sc, VkSurfaceFormatKHR *formats, UINT count)
{
    D3dVk *vk = &sc->device->vk;
    vk->vkGetPhysicalDeviceSurfaceFormatsKHR(vk->physical, sc->surface, &count, formats);
    return count;
}

/* floats are scRGB and nothing else, ten bits carry HDR10 while a monitor shows high dynamic range. */
static BOOL space_supported(D3dSwapChain *sc, DXGI_COLOR_SPACE_TYPE space)
{
    if (sc->desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT)
        return space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
    if (!sc->composition && sc->desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM &&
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
static VkFormat choose_format(D3dSwapChain *sc, VkColorSpaceKHR *space)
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

static void send_metadata(D3dSwapChain *sc)
{
    D3dVk *vk = &sc->device->vk;
    if (sc->swapchain && vk->vkSetHdrMetadataEXT)
        vk->vkSetHdrMetadataEXT(vk->device, 1, &sc->swapchain, &sc->metadata);
}

/* VK_NOT_READY when the window has no area to show anything in. */
/* A legacy discard swapchain gets its per-pixel alpha from DWM's window
   redirection state, rather than DXGI_ALPHA_MODE (the old descriptor has none). */
static BOOL swapchain_alpha(const D3dSwapChain *sc)
{
    return sc->desc.AlphaMode == DXGI_ALPHA_MODE_PREMULTIPLIED ||
           ((sc->desc.SwapEffect == DXGI_SWAP_EFFECT_DISCARD || sc->desc.SwapEffect == DXGI_SWAP_EFFECT_SEQUENTIAL) &&
            (ULONG_PTR)GetPropW(sc->window, L"MimeDwmBlurBehind") == 2);
}

static BOOL direct_format(DXGI_FORMAT format)
{
    return format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_R8G8B8A8_UNORM;
}

static BOOL direct_allowed(const D3dSwapChain *sc)
{
    const UINT allowed = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH | DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING |
                         DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    return sc->back->backing_image && !sc->device->direct_disabled && !sc->fullscreen_state &&
           !(sc->desc.Flags & ~allowed) && !sc->desc.Stereo && !sc->surface_handle &&
           sc->desc.BufferCount <= MAX_IMAGES && sc->desc.SampleDesc.Count == 1 && direct_format(sc->desc.Format);
}

static VkResult create_swapchain(D3dSwapChain *sc, VkPresentModeKHR mode, BOOL direct)
{
    D3dDevice *device = sc->device;
    D3dVk *vk = &device->vk;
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
    /* the host copies a presented image out at once, so two are enough to draw one while the other shows. */
    info.minImageCount = D3D_MAX(caps.minImageCount, 2);
    if (caps.maxImageCount)
        info.minImageCount = D3D_MIN(info.minImageCount, caps.maxImageCount);
    info.imageFormat = choose_format(sc, &info.imageColorSpace);
    info.imageExtent = caps.currentExtent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    BOOL premultiplied = swapchain_alpha(sc);
    info.compositeAlpha = premultiplied ? VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR
                                       : VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    info.presentMode = chosen;
    info.clipped = TRUE;
    info.oldSwapchain = sc->swapchain;
    PFN_vkCreateSwapchainKHR create = vk->vkCreateSwapchainKHR;
    if (sc->window && !sc->fullscreen_state && (mode == chosen || chosen == VK_PRESENT_MODE_MAILBOX_KHR)) {
        const char *name = chosen == VK_PRESENT_MODE_FIFO_KHR ? MVK_D3D11_FIFO_SWAPCHAIN : MVK_D3D11_IMAGE_SWAPCHAIN;
        PFN_vkCreateSwapchainKHR window_swapchain = (PFN_vkCreateSwapchainKHR)vk->vkGetDeviceProcAddr(vk->device, name);
        if (window_swapchain)
            create = window_swapchain;
    }
    VkFormat views[2] = {info.imageFormat, info.imageFormat == VK_FORMAT_B8G8R8A8_UNORM
                                          ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_R8G8B8A8_SRGB};
    VkImageFormatListCreateInfo view_list = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, nullptr, 2, views};
    if (direct) {
        if (info.imageColorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR || info.imageFormat != sc->back->tex.fmt->vk ||
            info.imageExtent.width != sc->back->tex.width || info.imageExtent.height != sc->back->tex.height ||
            (caps.maxImageCount && caps.maxImageCount < 3))
            return VK_ERROR_FORMAT_NOT_SUPPORTED;
        create = (PFN_vkCreateSwapchainKHR)vk->vkGetDeviceProcAddr(vk->device, MVK_D3D11_DIRECT_SWAPCHAIN);
        if (!create)
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        info.minImageCount = D3D_MAX(info.minImageCount, 3);
        info.flags = VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR;
        info.pNext = &view_list;
        info.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (sc->desc.BufferUsage & DXGI_USAGE_UNORDERED_ACCESS)
            info.imageUsage |= VK_IMAGE_USAGE_STORAGE_BIT;
    }
    /* Keep the displayed image out of the rotation while up to three frames
     * are pending. The DXGI frame latency limit is unchanged. */
    UINT minimum = info.minImageCount;
    if (direct && device->map_streaming && chosen == VK_PRESENT_MODE_FIFO_KHR &&
        (!caps.maxImageCount || caps.maxImageCount >= 5) && MAX_IMAGES >= 5)
        info.minImageCount = D3D_MAX(minimum, 5);
    VkSwapchainKHR swapchain;
    r = create(vk->device, &info, nullptr, &swapchain);
    if (info.minImageCount != minimum && (r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY)) {
        info.minImageCount = minimum;
        r = create(vk->device, &info, nullptr, &swapchain);
    }
    /* the old one may be what keeps the new one from fitting. */
    if (r == VK_ERROR_OUT_OF_DEVICE_MEMORY && sc->swapchain) {
        destroy_swapchain(sc);
        info.oldSwapchain = VK_NULL_HANDLE;
        r = create(vk->device, &info, nullptr, &swapchain);
    }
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
        r = vk->vkCreateSemaphore(vk->device, &sem, nullptr, &sc->present[sc->image_count]);
        if (r == VK_SUCCESS)
            sc->image_count++;
    }
    if (r != VK_SUCCESS) {
        destroy_swapchain(sc);
        return r < 0 ? r : VK_ERROR_INITIALIZATION_FAILED;
    }
    sc->premultiplied = premultiplied;
    sc->extent = caps.currentExtent;
    sc->format = info.imageFormat;
    sc->space = info.imageColorSpace;
    sc->mode = mode;
    if (direct) {
        sc->direct = TRUE;
        sc->current_image = sc->last_direct = MAX_IMAGES;
        memset(sc->image_initialized, 0, sizeof(sc->image_initialized));
        sc->next_direct = device->direct_swapchains;
        device->direct_swapchains = sc;
    }
    if (sc->has_metadata)
        send_metadata(sc);
    return VK_SUCCESS;
}

/* a window with no area shows nothing and is not an error; other failures are the program's to know. */
static HRESULT present_failed(D3dSwapChain *sc, VkResult r, BOOL checked)
{
    D3dContextFlush(sc->device->immediate);
    if (r == VK_NOT_READY || r == VK_TIMEOUT || r == VK_ERROR_SURFACE_LOST_KHR || r == VK_ERROR_OUT_OF_DATE_KHR) {
        if (checked && r == VK_ERROR_SURFACE_LOST_KHR) {
            destroy_swapchain(sc);
            if (sc->surface)
                sc->device->vk.vkDestroySurfaceKHR(sc->device->vk.instance, sc->surface, nullptr);
            sc->surface = VK_NULL_HANDLE;
            return DXGI_ERROR_ACCESS_LOST;
        }
        return checked ? S_FALSE : (r == VK_ERROR_OUT_OF_DATE_KHR ? E_FAIL : S_OK);
    }
    if (checked && (r == VK_ERROR_FEATURE_NOT_PRESENT || r == VK_ERROR_EXTENSION_NOT_PRESENT ||
                    r == VK_ERROR_FORMAT_NOT_SUPPORTED))
        return DXGI_ERROR_UNSUPPORTED;
    return D3dCheckResult(sc->device, r);
}

static HRESULT swapchain_failed(D3dSwapChain *sc, VkResult r, BOOL checked)
{
    if (!sc->swapchain && sc->desc.AlphaMode == DXGI_ALPHA_MODE_PREMULTIPLIED &&
        (r == VK_ERROR_EXTENSION_NOT_PRESENT || r == VK_ERROR_FEATURE_NOT_PRESENT ||
         r == VK_ERROR_FORMAT_NOT_SUPPORTED)) {
        D3dContextFlush(sc->device->immediate);
        return DXGI_ERROR_UNSUPPORTED;
    }
    return present_failed(sc, r, checked);
}

static HRESULT create_back_buffer(D3dSwapChain *sc)
{
    if (!sc->composition && (!sc->desc.Width || !sc->desc.Height)) {
        RECT client;
        GetClientRect(sc->window, &client);
        if (!sc->desc.Width)
            sc->desc.Width = D3D_MAX(client.right - client.left, 1);
        if (!sc->desc.Height)
            sc->desc.Height = D3D_MAX(client.bottom - client.top, 1);
    }
    D3D11_TEXTURE2D_DESC1 desc = {};
    desc.Width = sc->desc.Width;
    desc.Height = sc->desc.Height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = sc->desc.Format;
    desc.SampleDesc = sc->desc.SampleDesc;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (sc->desc.BufferUsage & DXGI_USAGE_UNORDERED_ACCESS)
        desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
    HRESULT hr = D3dCreateTexture(sc->device, D3D11_RESOURCE_DIMENSION_TEXTURE2D, &desc, nullptr, &sc->back);
    if (SUCCEEDED(hr)) {
        if (direct_format(desc.Format) && desc.SampleDesc.Count == 1 && !sc->device->direct_disabled) {
            WCHAR value[2];
            if (GetEnvironmentVariableW(L"MIME_D3D11_DIRECT_PRESENT", value, RTL_NUMBER_OF(value)) != 1 ||
                value[0] != L'0') {
                sc->back->backing_image = sc->back->tex.image;
                sc->back->swapchain_image = MAX_IMAGES;
                InitializeSRWLock(&sc->back->swapchain_views_lock);
            }
        }
    }
    return hr;
}

static void attach_back_buffer(D3dSwapChain *sc)
{
    InterlockedIncrement(&sc->internal_refs);
    sc->back->swapchain = sc;
}

/* ------------------------------------------------------------------ presenting */

static VkResult present_acquire(D3dSwapChain *sc, UINT slot, UINT *index, const D11PresentSample *sample,
                                 BOOL checked)
{
    D3dVk *vk = &sc->device->vk;
    if (checked) {
        PFN_vkAcquireNextImageKHR acquire =
            (PFN_vkAcquireNextImageKHR)vk->vkGetDeviceProcAddr(vk->device, MVK_COMPOSITOR_ACQUIRE);
        return acquire ? acquire(vk->device, sc->swapchain, 0, sc->acquire[slot], VK_NULL_HANDLE, index)
                       : VK_ERROR_FEATURE_NOT_PRESENT;
    }
    if (sample && sc->present_profile->traced_acquire)
        return sc->present_profile->traced_acquire(vk->device, sc->swapchain, UINT64_MAX, sc->acquire[slot],
                                                  VK_NULL_HANDLE, index, sample->key);
    return vk->vkAcquireNextImageKHR(vk->device, sc->swapchain, UINT64_MAX, sc->acquire[slot], VK_NULL_HANDLE, index);
}

static VkResult acquire_direct_image(D3dSwapChain *sc, BOOL checked)
{
    D3dDevice *device = sc->device;
    D3dVk *vk = &device->vk;
    D3dContext *c = device->immediate;
    UINT slot = sc->acquire_count % SEMAPHORES;
    D3dWaitSerial(device, sc->acquire_serial[slot]);
    if (!sc->acquire[slot]) {
        VkSemaphoreCreateInfo sem = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkResult r = vk->vkCreateSemaphore(vk->device, &sem, nullptr, &sc->acquire[slot]);
        if (r != VK_SUCCESS)
            return r;
    }
    UINT index;
    VkResult r = present_acquire(sc, slot, &index, nullptr, checked);
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
        return r;
    D3dQueueWait(device, sc->acquire[slot], 0);
    sc->acquire_serial[slot] = device->next_serial;
    sc->acquire_count++;
    if (!sc->image_initialized[index]) {
        VkCommandBuffer cmd = D3dContextCommandsRaw(c, TRUE);
        if (!cmd)
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        VkImageMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = sc->images[index], .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VkDependencyInfo dep = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1,
                                .pImageMemoryBarriers = &barrier};
        vk->vkCmdPipelineBarrier2(cmd, &dep);
        sc->image_initialized[index] = TRUE;
    }
    if (!D3dResourceRotateSwapchainImage(sc->back, sc->images[index], index))
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    sc->current_image = index;
    D3dContextRefreshResource(c, sc->back);
    set_preserve(sc, preserves_back_buffer(sc) && sc->last_direct < MAX_IMAGES && sc->last_direct != index);
    return VK_SUCCESS;
}

static VkResult start_direct_swapchain(D3dSwapChain *sc, VkPresentModeKHR mode, BOOL checked)
{
    VkResult r = create_swapchain(sc, mode, TRUE);
    if (r == VK_SUCCESS)
        r = acquire_direct_image(sc, checked);
    if (r == VK_SUCCESS && !copy_direct_image(sc, sc->back->backing_image, sc->back->tex.image)) {
        sc->current_image = MAX_IMAGES;
        r = VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    if (r != VK_SUCCESS && sc->direct)
        destroy_swapchain(sc);
    return r;
}

/* Measure the achieved rate across a whole group (including blocked calls).
 * Bound the short returns below that rate, leaving headroom for work between
 * Presents. The copy and its dependencies must be submitted before pacing. */
static LONGLONG fifo_pacing_delay(D3dSwapChain *sc)
{
    LARGE_INTEGER qpc;
    if (!sc->pace_hz) {
        if (!QueryPerformanceFrequency(&qpc) || qpc.QuadPart <= 0)
            return 0;
        sc->pace_hz = qpc.QuadPart;
    }
    if (!QueryPerformanceCounter(&qpc))
        return 0;
    LONGLONG now = qpc.QuadPart;
    if (!sc->pace_start || now - sc->pace_deadline > sc->pace_hz / 10) {
        sc->pace_previous = now;
        sc->pace_longest = 0;
        sc->pace_start = now;
        sc->pace_deadline = now;
        sc->pace_frames = 0;
        sc->pace_period = 0;
        return 0;
    }
    LONGLONG elapsed = now - sc->pace_previous;
    sc->pace_previous = now;
    if (elapsed > sc->pace_longest)
        sc->pace_longest = elapsed;
    if (++sc->pace_frames == 8) {
        LONGLONG period = (now - sc->pace_start) / 8;
        LONGLONG refresh_period = sc->pace_hz / MimeRefreshRate();
        LONGLONG other_seven = (now - sc->pace_start - sc->pace_longest) / 7;
        sc->pace_longest = 0;
        /* At the panel's cadence, a blocked Present is not a new target
         * rate. One isolated late submission can skew the whole group. */
        if (period >= refresh_period * 7 / 8 &&
            (period <= refresh_period * 9 / 8 || (other_seven >= refresh_period * 7 / 8 &&
                                                 other_seven <= refresh_period * 9 / 8)))
            sc->pace_period = refresh_period;
        else
            sc->pace_period = period > 0 && period < sc->pace_hz / 30 ? period * 15 / 16 : 0;
        /* Simulation and map streaming spikes should not become a slower target
         * for the next eight frames. FIFO still enforces the display cadence. */
        if (sc->device->map_streaming && sc->pace_period > refresh_period)
            sc->pace_period = refresh_period;
        sc->pace_frames = 0;
        sc->pace_start = now;
    }
    LONGLONG remaining = sc->pace_deadline + sc->pace_period - now;
    if (remaining < 0 || remaining > sc->pace_period)
        remaining = 0;
    sc->pace_deadline = now + remaining;
    /* Preserve the fractional millisecond on high-refresh outputs. */
    return remaining * 10000000 / sc->pace_hz;
}

static VkResult queue_image(D3dSwapChain *sc, UINT index, PFN_vkQueuePresentKHR compositor, D11PresentSample *sample)
{
    D3dDevice *device = sc->device;
    VkSemaphore sem = sc->present[index];
    VkPresentInfoKHR info = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    if (sem) {
        info.waitSemaphoreCount = 1;
        info.pWaitSemaphores = &sem;
    }
    info.swapchainCount = 1;
    info.pSwapchains = &sc->swapchain;
    info.pImageIndices = &index;
    D11PresentNext(sample, D11P_QUEUE_LOCK);
    AcquireSRWLockExclusive(device->queue_lock);
    D11PresentNext(sample, D11P_WIRE_PRESENT);
    VkResult result = compositor ? compositor(device->queue, &info)
                         : sample && sc->present_profile->traced_present
                             ? sc->present_profile->traced_present(device->queue, &info, sample->key)
                             : device->vk.vkQueuePresentKHR(device->queue, &info);
    ReleaseSRWLockExclusive(device->queue_lock);
    return result;
}

static HRESULT present(D3dSwapChain *sc, UINT interval, UINT flags, D11PresentSample *sample, LONGLONG *delay)
{
    D3dDevice *device = sc->device;
    D3dVk *vk = &device->vk;
    D3dContext *c = device->immediate;
    BOOL checked = (flags & MIME_DXGI_PRESENT_COMPOSITOR) != 0;
    flags &= ~MIME_DXGI_PRESENT_COMPOSITOR;
    PFN_vkQueuePresentKHR compositor = checked
        ? (PFN_vkQueuePresentKHR)vk->vkGetDeviceProcAddr(vk->device, MVK_COMPOSITOR_PRESENT) : nullptr;
    if (checked && (!compositor || sc->desc.AlphaMode != DXGI_ALPHA_MODE_PREMULTIPLIED))
        return DXGI_ERROR_UNSUPPORTED;
    if (interval > 4)
        return DXGI_ERROR_INVALID_CALL;
    if (device->removed != S_OK)
        return DXGI_ERROR_DEVICE_REMOVED;
    if (IsIconic(sc->window))
        return DXGI_STATUS_OCCLUDED;
    if (flags & DXGI_PRESENT_TEST)
        return S_OK;
    if (!sc->surface && checked) {
        VkWin32SurfaceCreateInfoKHR info = {VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
        info.hwnd = sc->window;
        VkResult surface = vk->vkCreateWin32SurfaceKHR(vk->instance, &info, nullptr, &sc->surface);
        if (surface != VK_SUCCESS)
            return present_failed(sc, surface, checked);
    }
    VkPresentModeKHR mode = interval ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_IMMEDIATE_KHR;
    BOOL direct = !checked && direct_allowed(sc);
    if (sc->direct && !direct)
        destroy_swapchain(sc);
    VkResult made = VK_SUCCESS;
    if (!sc->swapchain || sc->mode != mode || sc->premultiplied != swapchain_alpha(sc)) {
        if (direct)
            made = start_direct_swapchain(sc, mode, FALSE);
        if (!direct || made != VK_SUCCESS)
            made = create_swapchain(sc, mode, FALSE);
        if (made != VK_SUCCESS)
            return swapchain_failed(sc, made, checked);
    }

    UINT slot = sc->present_count % SEMAPHORES, index = sc->current_image;
    if (sc->direct) {
        D11PresentNext(sample, D11P_SLOT_WAIT);
        D11PresentNext(sample, D11P_ACQUIRE);
        D11PresentNext(sample, D11P_RECORD);
        if (sc->preserve_pending && !D3dPreserveDirectBackBuffers(c, nullptr))
            return E_OUTOFMEMORY;
    } else {
        BOOL resolve = sc->back->tex.samples > 1;
        if (resolve && !sc->resolved) {
            D3D11_TEXTURE2D_DESC1 desc = {};
            desc.Width = sc->back->tex.width;
            desc.Height = sc->back->tex.height;
            desc.MipLevels = desc.ArraySize = 1;
            desc.Format = sc->back->tex.format;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_RENDER_TARGET;
            HRESULT hr = D3dCreateTexture(device, D3D11_RESOURCE_DIMENSION_TEXTURE2D, &desc, nullptr, &sc->resolved);
            if (FAILED(hr))
                return hr;
        }

        D11PresentNext(sample, D11P_SLOT_WAIT);
        if (sample)
            sample->slot_target = sc->acquire_serial[slot];
        D3dWaitSerial(device, sc->acquire_serial[slot]);
        if (!sc->acquire[slot]) {
            VkSemaphoreCreateInfo sem = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            VkResult r = vk->vkCreateSemaphore(vk->device, &sem, nullptr, &sc->acquire[slot]);
            if (r != VK_SUCCESS)
                return present_failed(sc, r, checked);
        }
        D11PresentNext(sample, D11P_ACQUIRE);
        VkResult r = present_acquire(sc, slot, &index, sample, checked);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) {
            /* the window was resized. */
            if ((made = create_swapchain(sc, mode, FALSE)) != VK_SUCCESS)
                return present_failed(sc, made, checked);
            r = present_acquire(sc, slot, &index, sample, checked);
        }
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
            return present_failed(sc, r, checked);

        D11PresentNext(sample, D11P_RECORD);
        VkCommandBuffer cmd = D3dContextCommands(c, TRUE);
        if (!cmd) {
            /* There is no submission to consume this acquire semaphore. Retire the
             * chain and the signaled semaphore together so the next Present can retry. */
            destroy_swapchain(sc);
            vk->vkDestroySemaphore(vk->device, sc->acquire[slot], nullptr);
            sc->acquire[slot] = VK_NULL_HANDLE;
            sc->acquire_serial[slot] = 0;
            return E_OUTOFMEMORY;
        }
        D3dContextSyncTransfer(c, cmd, sc->back, nullptr, ~0u, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT);
        VkImageMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = sc->images[index];
        barrier.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo dep = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &barrier;
        vk->vkCmdPipelineBarrier2(cmd, &dep);
        VkImage source = sc->back->tex.image;
        if (resolve) {
            D3dContextSyncTransfer(c, cmd, nullptr, sc->resolved, ~0u, VK_PIPELINE_STAGE_2_RESOLVE_BIT);
            VkImageResolve region = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                     {0, 0, 0}, {sc->back->tex.width, sc->back->tex.height, 1}};
            vk->vkCmdResolveImage(cmd, source, VK_IMAGE_LAYOUT_GENERAL, sc->resolved->tex.image, VK_IMAGE_LAYOUT_GENERAL,
                                  1, &region);
            D3dBarrierScoped(cmd, device, VK_PIPELINE_STAGE_2_RESOLVE_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
            source = sc->resolved->tex.image;
            D3dContextUse(c, sc->resolved);
        }
        if (sc->back->tex.width == sc->extent.width && sc->back->tex.height == sc->extent.height &&
            sc->back->tex.fmt->vk == sc->format) {
            VkImageCopy copy = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                {0, 0, 0}, {sc->extent.width, sc->extent.height, 1}};
            vk->vkCmdCopyImage(cmd, source, VK_IMAGE_LAYOUT_GENERAL, sc->images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               1, &copy);
        } else {
            VkImageBlit blit = {};
            blit.srcSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            blit.srcOffsets[1] = (VkOffset3D){sc->back->tex.width, sc->back->tex.height, 1};
            blit.dstSubresource = blit.srcSubresource;
            blit.dstOffsets[1] = (VkOffset3D){sc->extent.width, sc->extent.height, 1};
            vk->vkCmdBlitImage(cmd, source, VK_IMAGE_LAYOUT_GENERAL, sc->images[index],
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
        }
        D3dContextMarkTransfer(c, sc->back, nullptr, ~0u, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT);
        if (sc->back->tex.samples > 1)
            D3dContextMarkTransfer(c, sc->resolved, nullptr, ~0u, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT);
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
        barrier.dstAccessMask = 0;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        vk->vkCmdPipelineBarrier2(cmd, &dep);
        D3dContextUse(c, sc->back);

    }

    D11PresentNext(sample, D11P_SUBMIT);
    VkSemaphoreSubmitInfo wait = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    wait.semaphore = sc->acquire[slot];
    wait.stageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    VkSemaphore present_sem =
      index < sc->image_count ? sc->present[index] : VK_NULL_HANDLE;
    VkSemaphoreSubmitInfo signal = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    signal.semaphore = present_sem;
    signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    const VkSemaphoreSubmitInfo *acquire = sc->direct ? nullptr : &wait;
    UINT64 serial = D3dContextSubmitChecked(c, acquire, present_sem ? &signal : nullptr, checked);
    if (!serial)
        return DXGI_ERROR_DEVICE_REMOVED;
    if (!sc->direct)
        sc->acquire_serial[slot] = serial;
    if (sample)
        sample->submit_serial = serial;

    VkResult presented = queue_image(sc, index, compositor, sample);
    if (presented == VK_ERROR_DEVICE_LOST)
        return D3dCheckResult(device, presented);
    if (checked && presented != VK_SUCCESS && presented != VK_SUBOPTIMAL_KHR)
        return present_failed(sc, presented, TRUE);

    if (sc->direct) {
        sc->last_direct = index;
        if (presented != VK_SUCCESS || acquire_direct_image(sc, FALSE) != VK_SUCCESS)
            destroy_swapchain(sc);
    }

    D11PresentNext(sample, D11P_LATENCY_WAIT);
    /* Keep the GPU at most the latency's worth of frames behind. The
     * opt-in tightens this budget only for ordinary windowed VSync. */
    UINT request = __atomic_load_n(&device->requested_frame_latency, __ATOMIC_RELAXED);
    UINT latency = D11WindowFrameLatency(request, sc->max_latency,
                                         (sc->desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) != 0,
                                         device->vsync_low_latency, sc->fullscreen_state, interval, flags);
    sc->frame_serials[sc->present_count % 16] = serial;
    sc->present_count++;
    MIME_VBLANK vblank;
    MimeVblankInfo(&vblank);
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    UINT64 blank = MimeVblankIndex(&vblank, (UINT64)counter.QuadPart);
    if (interval && sc->present_count > 1) {
      UINT64 held = sc->last_blank + interval;
      if (held > blank)
        blank = held;
    }
    UINT shown_idx = sc->present_count % SHOWN_FRAMES;
    sc->shown[shown_idx].blank = blank;
    __atomic_store_n(&sc->shown[shown_idx].id, sc->present_count,
                     __ATOMIC_RELEASE);
    sc->last_blank = blank;
    sc->last_interval = interval;
    latency = D3D_MAX(1, D3D_MIN(latency, 15));
    if (sample)
        sample->latency = latency;
    if (sc->present_count > latency) {
        UINT64 target = sc->frame_serials[(sc->present_count - latency - 1) % 16];
        if (sample)
            sample->latency_target = target;
        if (device->recheck_present_serial && target > device->completed && (latency == 1 || latency == 3) && interval == 1 &&
            !flags && !sc->fullscreen_state && !(sc->desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)) {
            /* The shared timeline counter can advance while the explicit wake request
             * is still in the wire queue. Recheck briefly before arming a blocking wait. */
            LARGE_INTEGER pause = {.QuadPart = -5000}; /* relative 100 ns units, 0.5 ms */
            for (UINT i = 0; i < 32; ++i) {
                UINT64 value;
                if (vk->vkGetSemaphoreCounterValue(vk->device, device->timeline, &value) != VK_SUCCESS || value >= target)
                    break;
                if (NtDelayExecution(FALSE, &pause) != STATUS_SUCCESS)
                    break;
            }
        }
        if (sc->direct && !interval && !flags && !sc->fullscreen_state &&
            !(sc->desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT))
            D3dWaitPresentSerial(device, target);
        else
            D3dWaitSerial(device, target);
    }
    D11PresentNext(sample, D11P_FINISH);
    if (presented == VK_SUCCESS && (latency == 1 || latency == 3) && interval == 1 && !flags && !sc->fullscreen_state &&
        !(sc->desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT))
        *delay = fifo_pacing_delay(sc);
    else
        sc->pace_start = 0;
    if (sc->latency)
        ReleaseSemaphore(sc->latency, 1, nullptr);
    return device->removed != S_OK ? DXGI_ERROR_DEVICE_REMOVED : S_OK;
}

/* ------------------------------------------------------------------ composition */

/* composition reads frame bytes as they are: srgb formats are stored typeless and viewed as plain unorm. */
static DXGI_FORMAT view_format(DXGI_FORMAT format)
{
    switch (format) {
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    default:
        return format;
    }
}

static DXGI_FORMAT storage_format(DXGI_FORMAT format)
{
    switch (format) {
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8A8_TYPELESS;
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return DXGI_FORMAT_R8G8B8A8_TYPELESS;
    default:
        return format;
    }
}

static HRESULT create_front(D3dSwapChain *sc)
{
    D3D11_TEXTURE2D_DESC1 desc = {};
    desc.Width = sc->back->tex.width;
    desc.Height = sc->back->tex.height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = storage_format(sc->desc.Format);
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3dResource *front;
    HRESULT hr = D3dCreateTexture(sc->device, D3D11_RESOURCE_DIMENSION_TEXTURE2D, &desc, nullptr, &front);
    if (FAILED(hr))
        return hr;
    EnterCriticalSection(&sc->frame_lock);
    D3dResource *old = sc->front;
    sc->front = front;
    sc->front_valid = FALSE;
    LeaveCriticalSection(&sc->frame_lock);
    if (old)
        D3dResourceRelease(old);
    return S_OK;
}

static void copy_dirty_rects(D3dContext *c, D3dResource *dst, D3dResource *src,
                             const DXGI_PRESENT_PARAMETERS *params)
{
  if (!params || !params->DirtyRectsCount || params->DirtyRectsCount > 32 ||
      params->pScrollRect || params->pScrollOffset ||
      ((src->tex.fmt->flags | dst->tex.fmt->flags) & D3D_FORMAT_PLANAR) ||
      !dst->tex.image || !src->tex.image) {
    D3dCtxCopyResource(c, dst->iface, src->iface);
    return;
  }

  UINT64 total = (UINT64)dst->tex.width * (UINT64)dst->tex.height;
  UINT64 dirty = 0;
  VkImageCopy copies[32];
  VkImageAspectFlags aspect = src->tex.aspect & dst->tex.aspect;
  if (!aspect)
    aspect = VK_IMAGE_ASPECT_COLOR_BIT;
  for (UINT i = 0; i < params->DirtyRectsCount; i++) {
    RECT r = params->pDirtyRects[i];
    if (r.left < 0 || r.top < 0 || (UINT)r.right > dst->tex.width ||
        (UINT)r.bottom > dst->tex.height) {
      D3dCtxCopyResource(c, dst->iface, src->iface);
      return;
    }
    UINT w = (UINT)(r.right - r.left);
    UINT h = (UINT)(r.bottom - r.top);
    dirty += (UINT64)w * (UINT64)h;
    if (dirty * 4 >= total * 3) {
      D3dCtxCopyResource(c, dst->iface, src->iface);
      return;
    }
    copies[i] = (VkImageCopy){
      {aspect, 0, 0, 1}, {r.left, r.top, 0},
      {aspect, 0, 0, 1}, {r.left, r.top, 0},
      {w, h, 1}
    };
  }

  VkCommandBuffer cmd = D3dContextCommands(c, TRUE);
  if (!cmd)
    return;
  D3dContextSyncTransfer(c, cmd, src, dst, ~0u, VK_PIPELINE_STAGE_2_COPY_BIT);
  c->child.device->vk.vkCmdCopyImage(
    cmd, src->tex.image, VK_IMAGE_LAYOUT_GENERAL, dst->tex.image,
    VK_IMAGE_LAYOUT_GENERAL, params->DirtyRectsCount, copies
  );
  D3dContextMarkTransfer(c, src, dst, ~0u, VK_PIPELINE_STAGE_2_COPY_BIT);
  D3dContextUse(c, src);
  D3dContextUse(c, dst);
}

static HRESULT wait_for_frame(D3dSwapChain *sc, const MIME_VBLANK *clock,
                              UINT flags)
{
  D3dDevice *device = sc->device;
  D3dContext *c = device->immediate;
  BOOL waitable = sc->desc.Flags &
                  DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
  UINT latency = waitable ? sc->max_latency
      : D11DeviceFrameLatency(__atomic_load_n(&device->requested_frame_latency, __ATOMIC_RELAXED));
  latency = D3D_MAX(1, D3D_MIN(latency, ARRAYSIZE(sc->frame_serials)));

  /* Replacing a pending frame still consumes GPU time. */
  if (sc->present_count >= latency) {
    UINT slot = (sc->present_count - latency) % ARRAYSIZE(sc->frame_serials);
    UINT64 serial = sc->frame_serials[slot];
    UINT64 done = __atomic_load_n(&device->completed, __ATOMIC_ACQUIRE);
    if (serial > done && serial > D3dCompleted(device)) {
      if (flags & DXGI_PRESENT_DO_NOT_WAIT)
        return DXGI_ERROR_WAS_STILL_DRAWING;
      LeaveCriticalSection(&c->lock);
      D3dWaitSerial(device, serial);
      EnterCriticalSection(&c->lock);
      if (device->removed != S_OK)
        return DXGI_ERROR_DEVICE_REMOVED;
    }
  }

  /* An unsynchronized frame can be replaced until its blank arrives. */
  if (!sc->last_interval)
    return S_OK;

  for (;;) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    UINT64 current = MimeVblankIndex(clock, (UINT64)now.QuadPart);
    UINT64 oldest = UINT64_MAX;
    UINT ahead = 0;
    for (UINT i = 0; i < SHOWN_FRAMES; i++) {
      if (sc->shown[i].blank > current) {
        oldest = D3D_MIN(oldest, sc->shown[i].blank);
        ahead++;
      }
    }
    if (ahead < latency)
      return S_OK;
    if (flags & DXGI_PRESENT_DO_NOT_WAIT)
      return DXGI_ERROR_WAS_STILL_DRAWING;
    UINT64 wake = MimeVblankTime(clock, oldest);
    LeaveCriticalSection(&c->lock);
    MimeSleepUntil(wake);
    EnterCriticalSection(&c->lock);
    if (device->removed != S_OK)
      return DXGI_ERROR_DEVICE_REMOVED;
  }
}

static BOOL snapshot_direct_frame(D3dSwapChain *sc)
{
    if (!sc->direct_showing || sc->front_serial == sc->frame_serial)
        return TRUE;
    if (!copy_direct_image(sc, sc->images[sc->last_direct], sc->front->tex.image))
        return FALSE;
    D3dContextUse(sc->device->immediate, sc->front);
    D3dResourceMarkWritten(sc->front);
    D3dContextFlush(sc->device->immediate);
    sc->front_serial = sc->frame_serial;
    return sc->device->removed == S_OK;
}

static void stop_composition_direct(D3dSwapChain *sc)
{
    if (!snapshot_direct_frame(sc))
        D3dCheckResult(sc->device, VK_ERROR_DEVICE_LOST);
    destroy_swapchain(sc);
    D3dVk *vk = &sc->device->vk;
    if (sc->surface) {
        vk->vkDestroySurfaceKHR(vk->instance, sc->surface, nullptr);
        sc->surface = VK_NULL_HANDLE;
    }
}

void D3dDisableDirectSwapchains(D3dDevice *device)
{
    device->direct_disabled = TRUE;
    while (device->direct_swapchains) {
        D3dSwapChain *sc = device->direct_swapchains;
        if (sc->composition)
            stop_composition_direct(sc);
        else
            destroy_swapchain(sc);
    }
}

/* A texture explicitly shared with DComp must expose the same backing between renders. */
void D3dPinSwapchainBacking(D3dResource *r)
{
    D3dDevice *device = r->child.device;
    D3D_DEVICE_SYNC(device);
    if (!r->backing_image)
        return;
    for (D3dSwapChain *sc = device->direct_swapchains; sc; sc = sc->next_direct)
        if (sc->back == r) {
            if (sc->composition)
                stop_composition_direct(sc);
            else
                destroy_swapchain(sc);
            break;
        }
    r->backing_image = VK_NULL_HANDLE;
}

static BOOL composition_direct_allowed(D3dSwapChain *sc, HWND hwnd)
{
    if (!hwnd || sc->rejected_window == hwnd || !direct_allowed(sc) ||
        (sc->desc.AlphaMode != DXGI_ALPHA_MODE_PREMULTIPLIED && sc->desc.AlphaMode != DXGI_ALPHA_MODE_IGNORE) ||
        (sc->source_width && sc->source_width != sc->desc.Width) ||
        (sc->source_height && sc->source_height != sc->desc.Height))
        return FALSE;
    RECT client;
    if (IsIconic(hwnd) || !GetClientRect(hwnd, &client) || client.right - client.left != (LONG)sc->desc.Width ||
        client.bottom - client.top != (LONG)sc->desc.Height)
        return FALSE;
    EnterCriticalSection(&sc->frame_lock);
    UINT listeners = 0;
    for (UINT i = 0; i < MAX_LISTENERS; i++)
        listeners += sc->listeners[i].function != nullptr;
    const DXGI_MATRIX_3X2_F *m = &sc->matrix;
    BOOL identity = m->_11 == 1.0f && m->_22 == 1.0f && m->_12 == 0.0f && m->_21 == 0.0f &&
                    m->_31 == 0.0f && m->_32 == 0.0f;
    LeaveCriticalSection(&sc->frame_lock);
    return listeners == 1 && identity;
}

static BOOL present_composition_direct(D3dSwapChain *sc, UINT64 *out_serial)
{
    D3dDevice *device = sc->device;
    D3dVk *vk = &device->vk;
    PFN_vkQueuePresentKHR checked = (PFN_vkQueuePresentKHR)vk->vkGetDeviceProcAddr(vk->device, MVK_COMPOSITOR_PRESENT);
    VkResult r = checked ? VK_SUCCESS : VK_ERROR_EXTENSION_NOT_PRESENT;
    if (r == VK_SUCCESS && !sc->direct) {
        VkWin32SurfaceCreateInfoKHR info = {VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
        info.hwnd = sc->direct_window;
        r = vk->vkCreateWin32SurfaceKHR(vk->instance, &info, nullptr, &sc->surface);
        if (r == VK_SUCCESS)
            r = start_direct_swapchain(sc, VK_PRESENT_MODE_IMMEDIATE_KHR, TRUE);
    }
    if (r == VK_SUCCESS && sc->preserve_pending && !D3dPreserveDirectBackBuffers(device->immediate, nullptr))
        r = VK_ERROR_OUT_OF_HOST_MEMORY;
    UINT index = sc->current_image;
    if (r == VK_SUCCESS) {
        VkSemaphoreSubmitInfo signal = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        signal.semaphore = sc->present[index];
        signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        UINT64 serial = D3dContextSubmitChecked(device->immediate, nullptr, &signal, TRUE);
        if (!serial)
            r = VK_ERROR_DEVICE_LOST;
        else {
            *out_serial = serial;
            r = queue_image(sc, index, checked, nullptr);
        }
    }
    if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) {
        /* Preserve the older front on any failure until the next frame is published. */
        sc->direct_showing = FALSE;
        sc->last_direct = index;
        r = acquire_direct_image(sc, TRUE);
        if (r == VK_SUCCESS)
            return TRUE;
    }
    if (r != VK_NOT_READY && r != VK_TIMEOUT && r != VK_ERROR_OUT_OF_DATE_KHR)
        sc->rejected_window = sc->direct_window;
    stop_composition_direct(sc);
    if (r == VK_ERROR_DEVICE_LOST)
        D3dCheckResult(device, r);
    return FALSE;
}

static void queue_frame(D3dSwapChain *sc, const MIME_VBLANK *clock,
                        UINT interval, UINT64 serial, BOOL direct)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    UINT64 slot = MimeVblankIndex(clock, (UINT64)now.QuadPart) + 1;

    /* A zero interval ends the prior frame after its first blank. */
    UINT hold = interval ? sc->last_interval : D3D_MIN(sc->last_interval, 1u);
    slot = D3D_MAX(slot, sc->last_blank + hold);
    if (slot != sc->last_blank)
        sc->shown_index = (sc->shown_index + 1) % SHOWN_FRAMES;

    sc->frame_serials[sc->present_count % ARRAYSIZE(sc->frame_serials)] = serial;
    sc->present_count++;
    sc->last_blank = slot;
    sc->last_interval = interval;

    EnterCriticalSection(&sc->frame_lock);
    sc->shown[sc->shown_index].blank = slot;
    sc->shown[sc->shown_index].id = sc->present_count;
    sc->frame_serial++;
    sc->direct_showing = direct;
    if (!direct)
        sc->front_serial = sc->frame_serial;
    LeaveCriticalSection(&sc->frame_lock);
}

/* publishes the back buffer as the frame, paced to the display. */
static HRESULT present_composition(D3dSwapChain *sc, UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS *params)
{
    D3dDevice *device = sc->device;
    D3dContext *c = device->immediate;
    const UINT known = DXGI_PRESENT_TEST | DXGI_PRESENT_DO_NOT_SEQUENCE | DXGI_PRESENT_RESTART |
                       DXGI_PRESENT_DO_NOT_WAIT | 0x10 | 0x20 | 0x40 | 0x100 | DXGI_PRESENT_ALLOW_TEARING;
    if (interval > 4 || (flags & ~known))
        return DXGI_ERROR_INVALID_CALL;
    if ((flags & DXGI_PRESENT_TEST) && flags != DXGI_PRESENT_TEST)
        return DXGI_ERROR_INVALID_CALL;
    if ((flags & DXGI_PRESENT_ALLOW_TEARING) && (interval || !(sc->desc.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING)))
        return DXGI_ERROR_INVALID_CALL;
    if (device->removed != S_OK)
        return DXGI_ERROR_DEVICE_REMOVED;
    if (params) {
        /* dirty rects must be non-empty and inside the buffer. a scroll needs dirty rects and a scroll rect. */
        RECT buffer = {0, 0, (LONG)sc->desc.Width, (LONG)sc->desc.Height};
        if (params->DirtyRectsCount && !params->pDirtyRects)
            return DXGI_ERROR_INVALID_CALL;
        for (UINT i = 0; i < params->DirtyRectsCount; i++) {
            RECT r = params->pDirtyRects[i], clipped;
            if (r.left >= r.right || r.top >= r.bottom || !IntersectRect(&clipped, &r, &buffer) ||
                !EqualRect(&clipped, &r))
                return DXGI_ERROR_INVALID_CALL;
        }
        if (params->pScrollRect || params->pScrollOffset) {
            if (!params->DirtyRectsCount || !params->pScrollRect)
                return DXGI_ERROR_INVALID_CALL;
            RECT r = *params->pScrollRect, clipped, moved = r;
            if (r.left >= r.right || r.top >= r.bottom || !IntersectRect(&clipped, &r, &buffer) ||
                !EqualRect(&clipped, &r))
                return DXGI_ERROR_INVALID_CALL;
            if (params->pScrollOffset) {
                OffsetRect(&moved, params->pScrollOffset->x, params->pScrollOffset->y);
                if (!IntersectRect(&clipped, &moved, &buffer) || !EqualRect(&clipped, &moved))
                    return DXGI_ERROR_INVALID_CALL;
            }
        }
    }
    if (flags & DXGI_PRESENT_TEST)
        return S_OK;

    if (!sc->back)
        return DXGI_ERROR_INVALID_CALL;
    MIME_VBLANK vblank;
    MimeVblankInfo(&vblank);
    HRESULT ready = wait_for_frame(sc, &vblank, flags);
    if (FAILED(ready))
        return ready;

    if (!sc->front || sc->front->tex.width != sc->back->tex.width || sc->front->tex.height != sc->back->tex.height) {
        HRESULT hr = create_front(sc);
        if (FAILED(hr))
            return hr;
    }
    BOOL plain = !flags && !(params && (params->DirtyRectsCount || params->pScrollRect || params->pScrollOffset));
    BOOL direct = FALSE;
    UINT64 serial = 0;
    if (plain && composition_direct_allowed(sc, sc->direct_window))
        direct = present_composition_direct(sc, &serial);
    else if (sc->direct)
        stop_composition_direct(sc);
    if (direct) {
        sc->front_valid = FALSE;
    } else if (device->removed == S_OK) {
        if (sc->front_valid &&
            sc->desc.SwapEffect == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL &&
            params && params->DirtyRectsCount)
            copy_dirty_rects(c, sc->front, sc->back, params);
        else
            D3dCtxCopyResource(c, sc->front->iface, sc->back->iface);
        sc->front_valid = TRUE;
        serial = D3dContextSubmit(c, nullptr, nullptr);
    }
    queue_frame(sc, &vblank, interval, serial, direct);
    if (sc->latency)
        ReleaseSemaphore(sc->latency, 1, nullptr);
    return device->removed != S_OK ? DXGI_ERROR_DEVICE_REMOVED : S_OK;
}

/* called after the device lock is released, so listeners may draw with the device. */
static void notify_listeners(D3dSwapChain *sc)
{
    struct {
        MIME_COMPOSITION_LISTENER function;
        void *context;
    } copy[MAX_LISTENERS];
    EnterCriticalSection(&sc->frame_lock);
    memcpy(copy, sc->listeners, sizeof(copy));
    LeaveCriticalSection(&sc->frame_lock);
    for (UINT i = 0; i < MAX_LISTENERS; i++)
        if (copy[i].function)
            copy[i].function(copy[i].context, (IUnknown *)&sc->iface);
}

/* ------------------------------------------------------------------ IDXGISwapChain4 */

static ULONG STDMETHODCALLTYPE sc_add_ref(IDXGISwapChain4 *iface)
{
    D3dSwapChain *sc = impl(iface);
    ULONG refs = InterlockedIncrement(&sc->refs);
    if (refs == 1)
        InterlockedIncrement(&sc->internal_refs);
    return refs;
}

static HRESULT STDMETHODCALLTYPE sc_query(IDXGISwapChain4 *iface, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    D3dSwapChain *sc = impl(iface);
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IDXGIObject) ||
        IsEqualGUID(riid, &IID_IDXGIDeviceSubObject) || IsEqualGUID(riid, &IID_IDXGISwapChain) ||
        IsEqualGUID(riid, &IID_IDXGISwapChain1) || IsEqualGUID(riid, &IID_IDXGISwapChain2) ||
        IsEqualGUID(riid, &IID_IDXGISwapChain3) || IsEqualGUID(riid, &IID_IDXGISwapChain4)) {
        sc_add_ref(iface);
        *out = iface;
        return S_OK;
    }
    if (IsEqualGUID(riid, &IID_IDXGISwapChainMedia)) {
        sc_add_ref(iface);
        *out = &sc->media;
        return S_OK;
    }
    if (sc->composition && IsEqualGUID(riid, &IID_IMimeDXGICompositionSource)) {
        sc_add_ref(iface);
        *out = &sc->source;
        return S_OK;
    }
    if (sc->composition && IsEqualGUID(riid, &IID_IMimeDXGICompositionDirect)) {
        sc_add_ref(iface);
        *out = &sc->attachment;
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static void leave_fullscreen(D3dSwapChain *sc);

static void sc_destroy(D3dSwapChain *sc)
{
    D3dDevice *device = sc->device;
    if (sc->fullscreen_state)
        leave_fullscreen(sc);
    EnterCriticalSection(&device->immediate->lock);
    destroy_swapchain(sc);
    LeaveCriticalSection(&device->immediate->lock);
    D3dVk *vk = &device->vk;
    for (UINT i = 0; i < SEMAPHORES; i++)
        if (sc->acquire[i])
            vk->vkDestroySemaphore(vk->device, sc->acquire[i], nullptr);
    if (sc->surface)
        vk->vkDestroySurfaceKHR(vk->instance, sc->surface, nullptr);
    if (sc->resolved)
        D3dResourceRelease(sc->resolved);
    if (sc->front)
        D3dResourceRelease(sc->front);
    if (sc->composition)
        DeleteCriticalSection(&sc->frame_lock);
    if (sc->surface_handle)
        CloseHandle(sc->surface_handle);
    if (sc->latency)
        CloseHandle(sc->latency);
    if (sc->restrict_to) {
      sc->restrict_to->lpVtbl->Release(sc->restrict_to);
      sc->restrict_to = nullptr;
    }
    MimePrivateClear(&sc->data);
    D11PresentProfileDestroy(sc->present_profile, sc);
    sc->factory->lpVtbl->Release(sc->factory);
    device->iface.lpVtbl->Release(&device->iface);
    HeapFree(GetProcessHeap(), 0, sc);
}

void D3dSwapChainInternalRelease(D3dSwapChain *sc)
{
    if (!InterlockedDecrement(&sc->internal_refs))
        sc_destroy(sc);
}

static ULONG STDMETHODCALLTYPE sc_release(IDXGISwapChain4 *iface)
{
    D3dSwapChain *sc = impl(iface);
    ULONG refs = InterlockedDecrement(&sc->refs);
    if (refs)
        return refs;
    D3dDevice *device = sc->device;
    if (sc->fullscreen_state)
        leave_fullscreen(sc);
    /* Restore direct-present back buffer images while the chain still owns them. */
    EnterCriticalSection(&device->immediate->lock);
    destroy_swapchain(sc);
    LeaveCriticalSection(&device->immediate->lock);
    D3dResource *back = sc->back;
    sc->back = nullptr;
    if (back)
        D3dResourceRelease(back);
    D3dSwapChainInternalRelease(sc);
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

static HRESULT STDMETHODCALLTYPE sc_get_device(IDXGISwapChain4 *iface, REFIID riid, void **device)
{
    D3dDevice *d = impl(iface)->device;
    return d->iface.lpVtbl->QueryInterface(&d->iface, riid, device);
}

static HRESULT present_locked(D3dSwapChain *sc, UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS *params)
{
    D11PresentProfile *profile = sc->present_profile;
    D11PresentSample row;
    D11PresentSample *sample = profile && D11PresentBegin(profile, &row, interval, flags) ? &row : nullptr;
    EnterCriticalSection(&sc->device->immediate->lock);
    D11PresentNext(sample, D11P_PRELUDE);
    LONGLONG delay = 0;
    HRESULT hr = sc->composition ? present_composition(sc, interval, flags, params) : present(sc, interval, flags, sample, &delay);
    if (sample)
        D11PresentEnd(sample, hr);
    LeaveCriticalSection(&sc->device->immediate->lock);
    if (sample) {
        sample->delay_ms = (UINT)(delay / 10000);
        sample->sleep_begin = MimeStageProfileNow();
    }
    if (delay) {
        LARGE_INTEGER relative = {.QuadPart = -delay};
        NtDelayExecution(FALSE, &relative);
    }
    if (sample) {
        sample->sleep_end = MimeStageProfileNow();
        D11PresentPublish(profile, sample);
    }
    /* notify only once the device is free again. */
    if (SUCCEEDED(hr) && sc->composition && !(flags & DXGI_PRESENT_TEST))
        notify_listeners(sc);
    return hr;
}

static HRESULT STDMETHODCALLTYPE sc_present(IDXGISwapChain4 *iface, UINT interval, UINT flags)
{
    return present_locked(impl(iface), interval, flags, nullptr);
}

static HRESULT STDMETHODCALLTYPE sc_get_buffer(IDXGISwapChain4 *iface, UINT index, REFIID riid, void **surface)
{
    D3dSwapChain *sc = impl(iface);
    if (!surface)
        return DXGI_ERROR_INVALID_CALL;
    *surface = nullptr;
    BOOL flip = sc->desc.SwapEffect == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL ||
                sc->desc.SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (!sc->back || (index && (!flip || index >= sc->desc.BufferCount)))
        return DXGI_ERROR_INVALID_CALL;
    return sc->back->iface->lpVtbl->QueryInterface(sc->back->iface, riid, surface);
}

/*
 * fullscreen like dxgi does it, without a mode change: the window loses its frame and edges and covers the output,
 * topmost. leaving restores its styles, position and size.
 */
static BOOL fullscreen_style(LONG style, LONG ex_style)
{
    return !(style & 0x80CF0000) && (ex_style & 0x789) == WS_EX_TOPMOST;
}

static void enter_fullscreen(D3dSwapChain *sc, IDXGIOutput *output)
{
    LONG style = GetWindowLongW(sc->window, GWL_STYLE), ex_style = GetWindowLongW(sc->window, GWL_EXSTYLE);
    if (!fullscreen_style(style, ex_style)) {
        GetWindowRect(sc->window, &sc->windowed_rect);
        sc->windowed_style = style;
        sc->windowed_ex_style = ex_style;
        sc->windowed_saved = TRUE;
        SetWindowLongW(sc->window, GWL_STYLE, style & 0x7F30FFFF);
        SetWindowLongW(sc->window, GWL_EXSTYLE, ex_style & 0xFFFFF87E);
    }
    DXGI_OUTPUT_DESC desc;
    if (FAILED(output->lpVtbl->GetDesc(output, &desc)))
        return;
    RECT r = desc.DesktopCoordinates;
    SetWindowPos(sc->window, HWND_TOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOACTIVATE | SWP_FRAMECHANGED);
    SetWindowPos(sc->window, nullptr, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE);
}

/* an output released by its swap chain shows gdi's gamma again. */
static void own(IDXGIOutput *output, BOOL owned)
{
    IMimeDXGIOutput *mime;
    if (SUCCEEDED(output->lpVtbl->QueryInterface(output, &IID_IMimeDXGIOutput, (void **)&mime))) {
        mime->lpVtbl->SetFullscreenOwner(mime, owned);
        mime->lpVtbl->Release(mime);
    }
}

static void disown(D3dSwapChain *sc)
{
    if (!sc->owned)
        return;
    own(sc->owned, FALSE);
    sc->owned->lpVtbl->Release(sc->owned);
    sc->owned = nullptr;
}

static void leave_fullscreen(D3dSwapChain *sc)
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

static HRESULT STDMETHODCALLTYPE sc_set_fullscreen_state(IDXGISwapChain4 *iface, BOOL fullscreen, IDXGIOutput *target)
{
    D3dSwapChain *sc = impl(iface);
    if (sc->composition)
        return DXGI_ERROR_INVALID_CALL;
    if (!fullscreen && target)
        return DXGI_ERROR_INVALID_CALL;
    if (fullscreen) {
        IDXGIOutput *output = target;
        if (output)
            output->lpVtbl->AddRef(output);
        else if (FAILED(iface->lpVtbl->GetContainingOutput(iface, &output)))
            return DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
        disown(sc);
        enter_fullscreen(sc, output);
        own(output, TRUE);
        sc->owned = output;
    } else if (sc->fullscreen_state) {
        leave_fullscreen(sc);
    }
    sc->fullscreen_state = !!fullscreen;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_containing_output(IDXGISwapChain4 *iface, IDXGIOutput **output)
{
    if (!output)
        return DXGI_ERROR_INVALID_CALL;
    if (impl(iface)->composition) {
        *output = nullptr;
        return DXGI_ERROR_INVALID_CALL;
    }
    IDXGIOutput *owned = impl(iface)->owned;
    if (owned) {
        owned->lpVtbl->AddRef(owned);
        *output = owned;
        return S_OK;
    }
    IDXGIAdapter *adapter = impl(iface)->device->adapter;
    return adapter->lpVtbl->EnumOutputs(adapter, 0, output);
}

static HRESULT STDMETHODCALLTYPE sc_get_fullscreen_state(IDXGISwapChain4 *iface, BOOL *fullscreen,
                                                         IDXGIOutput **target)
{
    D3dSwapChain *sc = impl(iface);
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
    D3dSwapChain *sc = impl(iface);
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

static HRESULT resize_buffers(D3dSwapChain *sc, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags)
{
    /* no window to take the size from. */
    if (sc->composition && (!width || !height))
        return DXGI_ERROR_INVALID_CALL;
    /* what the context still binds of the back buffer goes first: only what the program holds keeps the buffers. */
    if (sc->back)
        D3dContextUnbindResource(sc->device->immediate, sc->back);
    D3dContextFlush(sc->device->immediate);
    if (sc->back && sc->back->child.refs > 1)
        return DXGI_ERROR_INVALID_CALL;
    DXGI_SWAP_CHAIN_DESC1 previous = sc->desc;
    if (count)
        sc->desc.BufferCount = count;
    if (format != DXGI_FORMAT_UNKNOWN)
        sc->desc.Format = format;
    sc->desc.Width = width;
    sc->desc.Height = height;
    sc->desc.Flags = flags;
    D3dResource *old = sc->back;
    sc->back = nullptr;
    HRESULT hr = create_back_buffer(sc);
    if (FAILED(hr)) {
        sc->back = old;
        sc->desc = previous;
        return hr;
    }
    if (sc->direct) {
        D3dResource *replacement = sc->back;
        sc->back = old;
        if (sc->composition)
            stop_composition_direct(sc);
        else
            destroy_swapchain(sc);
        sc->back = replacement;
    }
    sc->rejected_window = nullptr;
    attach_back_buffer(sc);
    sc->front_valid = FALSE;
    if (old)
        D3dResourceRelease(old);
    if (sc->resolved) {
        D3dResourceRelease(sc->resolved);
        sc->resolved = nullptr;
    }
    sc->source_width = sc->source_height = 0;
    if (!space_supported(sc, sc->color_space))
        sc->color_space = default_space(sc->desc.Format);
    VkColorSpaceKHR space;
    if (sc->swapchain && (choose_format(sc, &space) != sc->format || space != sc->space)) {
        VkResult r = create_swapchain(sc, sc->mode, FALSE);
        if (r != VK_SUCCESS && r != VK_NOT_READY)
            return D3dCheckResult(sc->device, r);
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_resize_buffers(IDXGISwapChain4 *iface, UINT count, UINT width, UINT height,
                                                    DXGI_FORMAT format, UINT flags)
{
    D3dSwapChain *sc = impl(iface);
    EnterCriticalSection(&sc->device->immediate->lock);
    HRESULT hr = resize_buffers(sc, count, width, height, format, flags);
    LeaveCriticalSection(&sc->device->immediate->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE sc_resize_target(IDXGISwapChain4 *iface, const DXGI_MODE_DESC *mode)
{
    D3dSwapChain *sc = impl(iface);
    if (!mode || sc->composition)
        return DXGI_ERROR_INVALID_CALL;
    if (sc->fullscreen_state || !mode->Width || !mode->Height)
        return S_OK;
    RECT rect = {0, 0, mode->Width, mode->Height};
    AdjustWindowRectEx(&rect, GetWindowLongW(sc->window, GWL_STYLE), FALSE, GetWindowLongW(sc->window, GWL_EXSTYLE));
    SetWindowPos(sc->window, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    return S_OK;
}

/*
 * the last present that reached the display, the blank it showed at and the latest blank. until a frame has shown
 * the statistics are disjoint, like dxgi's.
 */
static HRESULT frame_statistics(D3dSwapChain *sc, UINT *present_count,
                                UINT *present_refresh, UINT *sync_refresh,
                                LARGE_INTEGER *sync_time)
{
  MIME_VBLANK vblank;
  MimeVblankInfo(&vblank);
  LARGE_INTEGER counter;
  QueryPerformanceCounter(&counter);
  UINT64 current = MimeVblankIndex(&vblank, (UINT64)counter.QuadPart);
  UINT found = 0;
  UINT64 blank = 0;
  if (sc->composition)
    EnterCriticalSection(&sc->frame_lock);
  for (UINT i = 0; i < SHOWN_FRAMES; i++) {
    UINT id = __atomic_load_n(&sc->shown[i].id, __ATOMIC_ACQUIRE);
    UINT64 b = sc->shown[i].blank;
    if (id && b <= current && id > found) {
      found = id;
      blank = b;
    }
  }
  if (sc->composition)
    LeaveCriticalSection(&sc->frame_lock);
  *present_count = *present_refresh = *sync_refresh = 0;
  sync_time->QuadPart = 0;
  if (!found)
    return DXGI_ERROR_FRAME_STATISTICS_DISJOINT;
  *present_count = found;
  *present_refresh = (UINT)blank;
  *sync_refresh = (UINT)current;
  sync_time->QuadPart = (LONGLONG)MimeVblankTime(&vblank, current);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_frame_statistics(IDXGISwapChain4 *iface, DXGI_FRAME_STATISTICS *stats)
{
    if (!stats)
        return E_INVALIDARG;
    memset(stats, 0, sizeof(*stats));
    return frame_statistics(impl(iface), &stats->PresentCount, &stats->PresentRefreshCount, &stats->SyncRefreshCount,
                            &stats->SyncQPCTime);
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
    if (impl(iface)->composition) {
        memset(desc, 0, sizeof(*desc));
        return DXGI_ERROR_INVALID_CALL;
    }
    *desc = impl(iface)->fullscreen;
    desc->Windowed = !impl(iface)->fullscreen_state;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_hwnd(IDXGISwapChain4 *iface, HWND *hwnd)
{
    if (!hwnd)
        return DXGI_ERROR_INVALID_CALL;
    *hwnd = impl(iface)->window;
    return impl(iface)->composition ? DXGI_ERROR_INVALID_CALL : S_OK;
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
    return present_locked(impl(iface), interval, flags, parameters);
}

static BOOL STDMETHODCALLTYPE sc_is_temporary_mono_supported(IDXGISwapChain4 *iface) { return FALSE; }

void D3dSwapChainSetRestrictToOutput(IDXGISwapChain1 *swapchain,
                                     IDXGIOutput *output)
{
  D3dSwapChain *sc = impl((IDXGISwapChain4 *)swapchain);
  if (sc->restrict_to)
    sc->restrict_to->lpVtbl->Release(sc->restrict_to);
  sc->restrict_to = output;
  if (output)
    output->lpVtbl->AddRef(output);
}

static HRESULT STDMETHODCALLTYPE sc_get_restrict_to_output(
    IDXGISwapChain4 *iface, IDXGIOutput **output)
{
  if (!output)
    return E_INVALIDARG;
  D3dSwapChain *sc = impl(iface);
  *output = sc->restrict_to;
  if (sc->restrict_to)
    sc->restrict_to->lpVtbl->AddRef(sc->restrict_to);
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
    if (rotation != DXGI_MODE_ROTATION_IDENTITY)
        return DXGI_ERROR_UNSUPPORTED;
    impl(iface)->rotation = rotation;
    return S_OK;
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
    D3dSwapChain *sc = impl(iface);
    D3D_DEVICE_SYNC(sc->device);
    if (!width || !height || width > sc->desc.Width || height > sc->desc.Height)
        return E_INVALIDARG;
    sc->source_width = width;
    sc->source_height = height;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_source_size(IDXGISwapChain4 *iface, UINT *width, UINT *height)
{
    D3dSwapChain *sc = impl(iface);
    if (!width || !height)
        return E_INVALIDARG;
    *width = sc->source_width ? sc->source_width : sc->desc.Width;
    *height = sc->source_height ? sc->source_height : sc->desc.Height;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_set_maximum_frame_latency(IDXGISwapChain4 *iface, UINT latency)
{
    D3dSwapChain *sc = impl(iface);
    if (!(sc->desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) || !latency || latency > 16)
        return DXGI_ERROR_INVALID_CALL;
    sc->max_latency = latency;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_maximum_frame_latency(IDXGISwapChain4 *iface, UINT *latency)
{
    D3dSwapChain *sc = impl(iface);
    if (!latency || !(sc->desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT))
        return DXGI_ERROR_INVALID_CALL;
    *latency = sc->max_latency;
    return S_OK;
}

/* each caller gets its own handle to close. */
static HANDLE STDMETHODCALLTYPE sc_get_frame_latency_waitable_object(IDXGISwapChain4 *iface)
{
    D3dSwapChain *sc = impl(iface);
    HANDLE handle = nullptr;
    if (sc->latency)
        DuplicateHandle(GetCurrentProcess(), sc->latency, GetCurrentProcess(), &handle, 0, FALSE,
                        DUPLICATE_SAME_ACCESS);
    return handle;
}

/* only scale and translation, no skew or rotation. */
static HRESULT STDMETHODCALLTYPE sc_set_matrix_transform(IDXGISwapChain4 *iface, const DXGI_MATRIX_3X2_F *matrix)
{
    D3dSwapChain *sc = impl(iface);
    if (!matrix || !sc->composition)
        return DXGI_ERROR_INVALID_CALL;
    const float *f = &matrix->_11;
    for (UINT i = 0; i < 6; i++)
        if (!(f[i] - f[i] == 0.0f))
            return DXGI_ERROR_INVALID_CALL;
    if (matrix->_12 != 0.0f || matrix->_21 != 0.0f)
        return DXGI_ERROR_INVALID_CALL;
    EnterCriticalSection(&sc->frame_lock);
    sc->matrix = *matrix;
    LeaveCriticalSection(&sc->frame_lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_matrix_transform(IDXGISwapChain4 *iface, DXGI_MATRIX_3X2_F *matrix)
{
    D3dSwapChain *sc = impl(iface);
    if (!matrix || !sc->composition)
        return DXGI_ERROR_INVALID_CALL;
    EnterCriticalSection(&sc->frame_lock);
    *matrix = sc->matrix;
    LeaveCriticalSection(&sc->frame_lock);
    return S_OK;
}

static UINT STDMETHODCALLTYPE sc_get_current_back_buffer_index(IDXGISwapChain4 *iface)
{
    D3dSwapChain *sc = impl(iface);
    return sc->desc.BufferCount ? sc->present_count % sc->desc.BufferCount : 0;
}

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
    D3dSwapChain *sc = impl(iface);
    D3D_DEVICE_SYNC(sc->device);
    if (!space_supported(sc, space))
        return E_INVALIDARG;
    if (sc->color_space == space)
        return S_OK;
    sc->color_space = space;
    if (sc->swapchain)
        create_swapchain(sc, sc->mode, FALSE);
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
    D3dSwapChain *sc = impl(iface);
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

/* ------------------------------------------------------------------ composition source */

static HRESULT STDMETHODCALLTYPE src_query(IMimeDXGICompositionSource *iface, REFIID riid, void **out)
{
    return sc_query(&source_impl(iface)->iface, riid, out);
}

static ULONG STDMETHODCALLTYPE src_add_ref(IMimeDXGICompositionSource *iface)
{
    return sc_add_ref(&source_impl(iface)->iface);
}

static ULONG STDMETHODCALLTYPE src_release(IMimeDXGICompositionSource *iface)
{
    return sc_release(&source_impl(iface)->iface);
}

/* S_FALSE until the first Present. */
static HRESULT STDMETHODCALLTYPE src_get_frame(IMimeDXGICompositionSource *iface, MIME_COMPOSITION_FRAME *frame)
{
    D3dSwapChain *sc = source_impl(iface);
    if (!frame)
        return E_INVALIDARG;
    memset(frame, 0, sizeof(*frame));
    EnterCriticalSection(&sc->device->immediate->lock);
    if (!snapshot_direct_frame(sc)) {
        LeaveCriticalSection(&sc->device->immediate->lock);
        return E_FAIL;
    }
    EnterCriticalSection(&sc->frame_lock);
    D3dResource *front = sc->front;
    if (front) {
        front->iface->lpVtbl->AddRef(front->iface);
        frame->Texture = (IUnknown *)front->iface;
    }
    frame->Serial = sc->frame_serial;
    frame->Matrix = sc->matrix;
    LeaveCriticalSection(&sc->frame_lock);
    if (!front) {
        LeaveCriticalSection(&sc->device->immediate->lock);
        return S_FALSE;
    }
    frame->Width = front->tex.width;
    frame->Height = front->tex.height;
    frame->Source.right = sc->source_width && sc->source_width <= frame->Width ? (LONG)sc->source_width : (LONG)frame->Width;
    frame->Source.bottom =
        sc->source_height && sc->source_height <= frame->Height ? (LONG)sc->source_height : (LONG)frame->Height;
    frame->ViewFormat = view_format(sc->desc.Format);
    frame->AlphaMode = sc->desc.AlphaMode;
    frame->ColorSpace = sc->color_space;
    LeaveCriticalSection(&sc->device->immediate->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE src_add_listener(IMimeDXGICompositionSource *iface, MIME_COMPOSITION_LISTENER function,
                                                  void *context)
{
    D3dSwapChain *sc = source_impl(iface);
    HRESULT hr = E_OUTOFMEMORY;
    EnterCriticalSection(&sc->frame_lock);
    for (UINT i = 0; i < MAX_LISTENERS && FAILED(hr); i++)
        if (!sc->listeners[i].function) {
            sc->listeners[i].function = function;
            sc->listeners[i].context = context;
            hr = S_OK;
        }
    LeaveCriticalSection(&sc->frame_lock);
    return hr;
}

static void STDMETHODCALLTYPE src_remove_listener(IMimeDXGICompositionSource *iface, void *context)
{
    D3dSwapChain *sc = source_impl(iface);
    EnterCriticalSection(&sc->frame_lock);
    for (UINT i = 0; i < MAX_LISTENERS; i++)
        if (sc->listeners[i].function && sc->listeners[i].context == context)
            memset(&sc->listeners[i], 0, sizeof(sc->listeners[i]));
    LeaveCriticalSection(&sc->frame_lock);
}

static const IMimeDXGICompositionSourceVtbl src_vtbl = {
    src_query, src_add_ref, src_release, src_get_frame, src_add_listener, src_remove_listener,
};

static D3dSwapChain *attachment_impl(IMimeDXGICompositionDirect *iface)
{
    return CONTAINING_RECORD(iface, D3dSwapChain, attachment);
}

static HRESULT STDMETHODCALLTYPE direct_query(IMimeDXGICompositionDirect *iface, REFIID riid, void **out)
{
    return sc_query(&attachment_impl(iface)->iface, riid, out);
}

static ULONG STDMETHODCALLTYPE direct_ref(IMimeDXGICompositionDirect *iface)
{
    return sc_add_ref(&attachment_impl(iface)->iface);
}

static ULONG STDMETHODCALLTYPE direct_release(IMimeDXGICompositionDirect *iface)
{
    return sc_release(&attachment_impl(iface)->iface);
}

static HRESULT STDMETHODCALLTYPE direct_attach(IMimeDXGICompositionDirect *iface, HWND window, IUnknown *device)
{
    D3dSwapChain *sc = attachment_impl(iface);
    IUnknown *identity = nullptr;
    if (device && FAILED(device->lpVtbl->QueryInterface(device, &IID_IUnknown, (void **)&identity)))
        return DXGI_ERROR_UNSUPPORTED;
    BOOL same = !device || identity == (IUnknown *)&sc->device->iface;
    if (identity)
        identity->lpVtbl->Release(identity);
    if (!same)
        return DXGI_ERROR_UNSUPPORTED;
    EnterCriticalSection(&sc->device->immediate->lock);
    HRESULT hr = DXGI_ERROR_UNSUPPORTED;
    if ((!sc->direct_window || sc->direct_window == window) && composition_direct_allowed(sc, window)) {
        sc->direct_window = window;
        hr = sc->direct_showing ? S_OK : S_FALSE;
    }
    LeaveCriticalSection(&sc->device->immediate->lock);
    return hr;
}

static void STDMETHODCALLTYPE direct_detach(IMimeDXGICompositionDirect *iface, HWND window)
{
    D3dSwapChain *sc = attachment_impl(iface);
    EnterCriticalSection(&sc->device->immediate->lock);
    if (sc->direct_window == window) {
        stop_composition_direct(sc);
        sc->direct_window = nullptr;
    }
    LeaveCriticalSection(&sc->device->immediate->lock);
}

static const IMimeDXGICompositionDirectVtbl direct_vtbl = {
    direct_query, direct_ref, direct_release, direct_attach, direct_detach,
};

/* ------------------------------------------------------------------ IDXGISwapChainMedia */

static HRESULT STDMETHODCALLTYPE media_query(IDXGISwapChainMedia *iface, REFIID riid, void **out)
{
    return sc_query(&media_impl(iface)->iface, riid, out);
}

static ULONG STDMETHODCALLTYPE media_add_ref(IDXGISwapChainMedia *iface)
{
    return sc_add_ref(&media_impl(iface)->iface);
}

static ULONG STDMETHODCALLTYPE media_release(IDXGISwapChainMedia *iface)
{
    return sc_release(&media_impl(iface)->iface);
}

static HRESULT STDMETHODCALLTYPE media_get_frame_statistics(IDXGISwapChainMedia *iface,
                                                            DXGI_FRAME_STATISTICS_MEDIA *stats)
{
    D3dSwapChain *sc = media_impl(iface);
    if (!stats)
        return DXGI_ERROR_INVALID_CALL;
    memset(stats, 0, sizeof(*stats));
    HRESULT hr = frame_statistics(sc, &stats->PresentCount, &stats->PresentRefreshCount, &stats->SyncRefreshCount,
                                  &stats->SyncQPCTime);
    stats->CompositionMode = DXGI_FRAME_PRESENTATION_MODE_COMPOSED;
    stats->ApprovedPresentDuration = sc->present_duration;
    return hr;
}

static HRESULT STDMETHODCALLTYPE media_set_present_duration(IDXGISwapChainMedia *iface, UINT duration)
{
    media_impl(iface)->present_duration = duration;
    return S_OK;
}

/* the display has one rate, so the only supported duration is its period, in 100 ns units. */
static HRESULT STDMETHODCALLTYPE media_check_present_duration_support(IDXGISwapChainMedia *iface, UINT desired,
                                                                      UINT *smaller, UINT *larger)
{
    if (!smaller || !larger)
        return E_INVALIDARG;
    UINT period = 10000000 / MimeRefreshRate();
    if (desired > period) {
        *smaller = period;
        *larger = 0;
    } else if (desired >= period) {
        *smaller = *larger = desired;
    } else {
        *smaller = 0;
        *larger = period;
    }
    return S_OK;
}

static const IDXGISwapChainMediaVtbl media_vtbl = {
    media_query,
    media_add_ref,
    media_release,
    media_get_frame_statistics,
    media_set_present_duration,
    media_check_present_duration_support,
};

HRESULT D3dCreateSwapChain(D3dDevice *device, IDXGIFactory *factory, HWND window, const DXGI_SWAP_CHAIN_DESC1 *desc,
                           const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *fullscreen, IDXGISwapChain1 **out)
{
    if (!desc->BufferCount || desc->BufferCount > DXGI_MAX_SWAP_CHAIN_BUFFERS || !desc->SampleDesc.Count)
        return DXGI_ERROR_INVALID_CALL;
    BOOL flip = desc->SwapEffect == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL || desc->SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (flip && (desc->BufferCount < 2 || desc->SampleDesc.Count > 1))
        return DXGI_ERROR_INVALID_CALL;
    D3dSwapChain *sc = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*sc));
    if (!sc)
        return E_OUTOFMEMORY;
    sc->iface.lpVtbl = &sc_vtbl;
    sc->source.lpVtbl = &src_vtbl;
    sc->attachment.lpVtbl = &direct_vtbl;
    sc->media.lpVtbl = &media_vtbl;
    sc->refs = 1;
    sc->internal_refs = 1;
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
    sc->rotation = DXGI_MODE_ROTATION_IDENTITY;
    HRESULT hr = create_back_buffer(sc);
    if (FAILED(hr)) {
        HeapFree(GetProcessHeap(), 0, sc);
        return hr;
    }
    VkWin32SurfaceCreateInfoKHR surface = {VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    surface.hinstance = GetModuleHandleW(nullptr);
    surface.hwnd = window;
    VkResult result = device->vk.vkCreateWin32SurfaceKHR(device->vk.instance, &surface, nullptr, &sc->surface);
    if (result != VK_SUCCESS) {
        D3dResourceRelease(sc->back);
        HeapFree(GetProcessHeap(), 0, sc);
        if (result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY)
            return E_OUTOFMEMORY;
        if (result == VK_ERROR_DEVICE_LOST)
            return DXGI_ERROR_DEVICE_REMOVED;
        return result == VK_ERROR_EXTENSION_NOT_PRESENT ? DXGI_ERROR_UNSUPPORTED : E_FAIL;
    }
    if (desc->Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)
        sc->latency = CreateSemaphoreW(nullptr, sc->max_latency, 16, nullptr);
    attach_back_buffer(sc);
    factory->lpVtbl->AddRef(factory);
    device->iface.lpVtbl->AddRef(&device->iface);
    if (sc->fullscreen_state) {
        sc->fullscreen_state = FALSE;
        sc_set_fullscreen_state(&sc->iface, TRUE, nullptr);
    }
    sc->present_profile = D11PresentProfileCreate(&device->vk);
    *out = (IDXGISwapChain1 *)&sc->iface;
    return S_OK;
}

/* the checks are dxgi's for a windowless flip model chain. */
HRESULT D3dCreateCompositionSwapChain(D3dDevice *device, IDXGIFactory *factory, HANDLE surface,
                                      const DXGI_SWAP_CHAIN_DESC1 *desc, IDXGISwapChain1 **out)
{
    if (!desc->Width || !desc->Height)
        return DXGI_ERROR_INVALID_CALL;
    if (desc->AlphaMode > DXGI_ALPHA_MODE_IGNORE || desc->AlphaMode == DXGI_ALPHA_MODE_STRAIGHT)
        return DXGI_ERROR_INVALID_CALL;
    if (desc->SwapEffect != DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL && desc->SwapEffect != DXGI_SWAP_EFFECT_FLIP_DISCARD)
        return DXGI_ERROR_INVALID_CALL;
    if (desc->BufferCount < 2 || desc->BufferCount > DXGI_MAX_SWAP_CHAIN_BUFFERS)
        return DXGI_ERROR_INVALID_CALL;
    switch (desc->Format) {
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
        break;
    default:
        return DXGI_ERROR_INVALID_CALL;
    }
    if (desc->SampleDesc.Count != 1 || desc->SampleDesc.Quality)
        return DXGI_ERROR_INVALID_CALL;
    if (desc->BufferUsage & ~(DXGI_USAGE_SHADER_INPUT | DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_BACK_BUFFER |
                              DXGI_USAGE_UNORDERED_ACCESS))
        return DXGI_ERROR_INVALID_CALL;
    if (desc->Scaling != DXGI_SCALING_STRETCH || desc->Stereo)
        return DXGI_ERROR_INVALID_CALL;
    UINT flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH | DXGI_SWAP_CHAIN_FLAG_RESTRICTED_CONTENT |
                 DXGI_SWAP_CHAIN_FLAG_RESTRICT_SHARED_RESOURCE_DRIVER |
                 DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING |
                 DXGI_SWAP_CHAIN_FLAG_RESTRICTED_TO_ALL_HOLOGRAPHIC_DISPLAYS | 0x2000;
    /* a surface handle makes a video chain, which also accepts the video flags. */
    if (surface)
        flags |= DXGI_SWAP_CHAIN_FLAG_DISPLAY_ONLY | DXGI_SWAP_CHAIN_FLAG_FULLSCREEN_VIDEO |
                 DXGI_SWAP_CHAIN_FLAG_YUV_VIDEO | DXGI_SWAP_CHAIN_FLAG_HW_PROTECTED;
    if (desc->Flags & ~flags)
        return DXGI_ERROR_INVALID_CALL;
    D3dSwapChain *sc = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*sc));
    if (!sc)
        return E_OUTOFMEMORY;
    sc->iface.lpVtbl = &sc_vtbl;
    sc->source.lpVtbl = &src_vtbl;
    sc->attachment.lpVtbl = &direct_vtbl;
    sc->media.lpVtbl = &media_vtbl;
    sc->refs = 1;
    sc->internal_refs = 1;
    sc->device = device;
    sc->factory = factory;
    sc->composition = TRUE;
    sc->desc = *desc;
    sc->fullscreen.Windowed = TRUE;
    sc->max_latency = 1;
    sc->color_space = default_space(sc->desc.Format);
    sc->rotation = DXGI_MODE_ROTATION_IDENTITY;
    sc->matrix._11 = sc->matrix._22 = 1.0f;
    InitializeCriticalSection(&sc->frame_lock);
    HRESULT hr = create_back_buffer(sc);
    if (FAILED(hr)) {
        DeleteCriticalSection(&sc->frame_lock);
        HeapFree(GetProcessHeap(), 0, sc);
        return hr;
    }
    if (desc->Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)
        sc->latency = CreateSemaphoreW(nullptr, sc->max_latency, 16, nullptr);
    if (surface && !DuplicateHandle(GetCurrentProcess(), surface, GetCurrentProcess(), &sc->surface_handle, 0, FALSE,
                                    DUPLICATE_SAME_ACCESS)) {
        D3dResourceRelease(sc->back);
        if (sc->latency)
            CloseHandle(sc->latency);
        DeleteCriticalSection(&sc->frame_lock);
        HeapFree(GetProcessHeap(), 0, sc);
        return DXGI_ERROR_INVALID_CALL;
    }
    attach_back_buffer(sc);
    factory->lpVtbl->AddRef(factory);
    device->iface.lpVtbl->AddRef(&device->iface);
    *out = (IDXGISwapChain1 *)&sc->iface;
    return S_OK;
}
