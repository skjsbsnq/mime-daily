/* Private DXGI/Vulkan proxy entry points. No hint is passed to the ICD or
 * exposed as a Vulkan extension. A host that doesn't understand the optional
 * trailer handles the ordinary device or swapchain request as before. */
#ifndef MIME_MVK_WSI_FIFO_H
#define MIME_MVK_WSI_FIFO_H

#include <mime/mvk_wire.h>

#define MVK_D3D11_FIFO_DEVICE "vkMimeCreateD3D11Device"
#define MVK_D3D11_FIFO_SWAPCHAIN "vkMimeCreateD3D11WindowSwapchain"
#define MVK_D3D11_FIFO_HINT UINT64_C(0x314f464946313144)

static inline void mvk_put_d3d11_fifo_hint(MvkEncoder *e)
{
    size_t pad = (size_t)(-(uintptr_t)(e->p - e->start)) & 7;
    if (!e->overflow && (size_t)(e->end - e->p) >= pad + sizeof(uint64_t))
        mvk_put_u64(e, MVK_D3D11_FIFO_HINT);
}

static inline bool mvk_has_d3d11_fifo_hint(const MvkDecoder *d)
{
    MvkDecoder tail = *d;
    return !tail.error && mvk_get_u64(&tail) == MVK_D3D11_FIFO_HINT && !tail.error && tail.p == tail.end;
}

#endif
