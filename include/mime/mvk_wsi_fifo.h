/* Private DXGI/Vulkan proxy entry points. No hint is passed to the ICD or
 * exposed as a Vulkan extension. A host that doesn't understand the optional
 * trailer handles the ordinary device or swapchain request as before. */
#ifndef MIME_MVK_WSI_FIFO_H
#define MIME_MVK_WSI_FIFO_H

#include <mime/mvk_wire.h>

#define MVK_D3D11_FIFO_DEVICE "vkMimeCreateD3D11Device"
#define MVK_D3D11_FIFO_SWAPCHAIN "vkMimeCreateD3D11WindowSwapchain"
#define MVK_D3D11_FIFO_HINT UINT64_C(0x314f464946313144)
#define MVK_D3D11_IMAGE_SWAPCHAIN "vkMimeCreateD3D11ImageSwapchain"
#define MVK_D3D11_IMAGE_HINT UINT64_C(0x31474d493131444d)
#define MVK_D3D11_DIRECT_SWAPCHAIN "vkMimeCreateD3D11DirectSwapchain"
#define MVK_D3D11_DIRECT_HINT UINT64_C(0x315249443131444d)
#define MVK_D3D12_PRESENT_DEVICE "vkMimeCreateD3D12Device"
#define MVK_D3D12_PRESENT_HINT UINT64_C(0x31544e5350323144)

static inline void mvk_put_wsi_hint(MvkEncoder *e, uint64_t hint)
{
    size_t pad = (size_t)(-(uintptr_t)(e->p - e->start)) & 7;
    if (!e->overflow && (size_t)(e->end - e->p) >= pad + sizeof(uint64_t))
        mvk_put_u64(e, hint);
}

static inline uint64_t mvk_get_wsi_hint(const MvkDecoder *d)
{
    MvkDecoder tail = *d;
    uint64_t hint = mvk_get_u64(&tail);
    return !tail.error && tail.p == tail.end ? hint : 0;
}

static inline void mvk_put_d3d11_fifo_hint(MvkEncoder *e)
{
    mvk_put_wsi_hint(e, MVK_D3D11_FIFO_HINT);
}

static inline bool mvk_has_d3d11_fifo_hint(const MvkDecoder *d)
{
    return mvk_get_wsi_hint(d) == MVK_D3D11_FIFO_HINT;
}

#define MVK_COMPOSITOR_ACQUIRE "vkMimeCompositorAcquire"
#define MVK_COMPOSITOR_PRESENT "vkMimeCompositorPresent"

#endif
