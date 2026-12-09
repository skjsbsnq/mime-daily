/* Private diagnostic calls. These are not Vulkan extensions and are never
 * forwarded to the host ICD. Untagged commands retain their existing layout. */
#ifndef MIME_MVK_WSI_TRACE_H
#define MIME_MVK_WSI_TRACE_H

#include <mime/mvk_wire.h>
#include <vulkan/vulkan_core.h>

#define MVK_WSI_TRACED_ACQUIRE "vkMimeAcquireNextImageWithTrace"
#define MVK_WSI_TRACED_PRESENT "vkMimeQueuePresentWithTrace"
#define MVK_WSI_TRACE_MAGIC UINT64_C(0x3156434152543131)

typedef VkResult (VKAPI_PTR *MvkTracedAcquire)(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout,
                                             VkSemaphore semaphore, VkFence fence, uint32_t *index, uint64_t frame);
typedef VkResult (VKAPI_PTR *MvkTracedPresent)(VkQueue queue, const VkPresentInfoKHR *info, uint64_t frame);

static inline void mvk_wsi_put_trace(MvkEncoder *e, uint64_t frame)
{
    if (!frame || e->overflow)
        return;
    /* Tracing must not grow or overflow an otherwise valid WSI command. */
    size_t pad = (size_t)(-(uintptr_t)(e->p - e->start)) & 7;
    if ((size_t)(e->end - e->p) < pad + 2 * sizeof(uint64_t))
        return;
    mvk_put_u64(e, MVK_WSI_TRACE_MAGIC);
    mvk_put_u64(e, frame);
}

/* A missing, unknown or truncated trailer is never a WSI error. Leave the
 * main decoder untouched; an unrecognized tag must not affect rendering. */
static inline uint64_t mvk_wsi_get_trace(const MvkDecoder *decoder)
{
    if (decoder->error)
        return 0;
    MvkDecoder tail = *decoder;
    if (mvk_get_u64(&tail) != MVK_WSI_TRACE_MAGIC)
        return 0;
    uint64_t frame = mvk_get_u64(&tail);
    return !tail.error && tail.p == tail.end ? frame : 0;
}

#endif
