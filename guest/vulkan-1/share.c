/*
 * memory and semaphores shared with other processes' devices, see mime/mvk_share.h. the host keeps the
 * descriptors and these commands name them by shared object id.
 */
#include "mvk_guest.h"

#include <mime/mvk_share.h>

VkResult mvk_memory_imported(VkDeviceMemory memory, VkDeviceSize size);

VKAPI_ATTR VkResult VKAPI_CALL vkMxShareExportMemory(VkDevice device, VkDeviceMemory memory, uint64_t id)
{
    MvkEncoder *e = mvk_call_begin(MVK_OP_SHARE_EXPORT_MEMORY);
    mvk_put_u64(e, (uint64_t)memory);
    mvk_put_u64(e, id);
    MvkDecoder *d = mvk_call_wait(e);
    VkResult result = d ? (VkResult)mvk_get_u32(d) : VK_ERROR_DEVICE_LOST;
    mvk_call_done(d);
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkMxShareImportMemory(VkDevice device, uint64_t id, VkImage dedicated,
                                                       VkDeviceSize size, uint32_t type_index, VkDeviceMemory *memory)
{
    uint64_t memory_id = mvk_new_id();
    MvkEncoder *e = mvk_call_begin(MVK_OP_SHARE_IMPORT_MEMORY);
    mvk_put_u64(e, memory_id);
    mvk_put_u64(e, id);
    mvk_put_u64(e, (uint64_t)dedicated);
    mvk_put_u64(e, size);
    mvk_put_u32(e, type_index);
    mvk_put_u32(e, 0);
    MvkDecoder *d = mvk_call_wait(e);
    VkResult result = d ? (VkResult)mvk_get_u32(d) : VK_ERROR_DEVICE_LOST;
    mvk_call_done(d);
    if (result == VK_SUCCESS)
        result = mvk_memory_imported((VkDeviceMemory)memory_id, size);
    if (result != VK_SUCCESS) {
        mvk_free_id(memory_id);
        return result;
    }
    *memory = (VkDeviceMemory)memory_id;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkMxShareExportSemaphore(VkDevice device, VkSemaphore semaphore, uint64_t id)
{
    MvkEncoder *e = mvk_call_begin(MVK_OP_SHARE_EXPORT_SEMAPHORE);
    mvk_put_u64(e, (uint64_t)semaphore);
    mvk_put_u64(e, id);
    MvkDecoder *d = mvk_call_wait(e);
    VkResult result = d ? (VkResult)mvk_get_u32(d) : VK_ERROR_DEVICE_LOST;
    mvk_call_done(d);
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkMxShareImportSemaphore(VkDevice device, VkSemaphore semaphore, uint64_t id)
{
    MvkEncoder *e = mvk_call_begin(MVK_OP_SHARE_IMPORT_SEMAPHORE);
    mvk_put_u64(e, (uint64_t)semaphore);
    mvk_put_u64(e, id);
    MvkDecoder *d = mvk_call_wait(e);
    VkResult result = d ? (VkResult)mvk_get_u32(d) : VK_ERROR_DEVICE_LOST;
    mvk_call_done(d);
    return result;
}

static void put_d12_stage(MvkEncoder *e, const MvkD12Stage *s)
{
    mvk_put_u64(e, s->h0);
    mvk_put_u64(e, s->h1);
    mvk_put_u32(e, s->stage);
    mvk_put_u32(e, s->vk_stage);
    mvk_put_u32(e, s->sample_count);
    mvk_put_u32(e, s->flags);
    mvk_put_u32(e, s->inf_nan_widths);
    mvk_put_u32(e, s->wave_size);
    mvk_put_u32(e, s->wave_min);
    mvk_put_u32(e, s->wave_max);
    mvk_put_u32(e, s->wave_stages);
    mvk_put_u32(e, s->binding_count);
    mvk_put_u32(e, s->binding_stride);
    mvk_put_u32(e, s->dxil_size);
    if (s->binding_count && s->binding_stride)
        mvk_put_bytes(e, s->bindings, (size_t)s->binding_count * s->binding_stride);
    if (s->dxil_size)
        mvk_put_bytes(e, s->dxil, s->dxil_size);
}

VKAPI_ATTR VkResult VKAPI_CALL vkMxCreateD12GraphicsPipeline(VkDevice device, VkPipelineCache cache,
                                                             const VkGraphicsPipelineCreateInfo *info,
                                                             uint32_t stage_count, const MvkD12Stage *stages,
                                                             VkPipeline *pipeline)
{
    uint64_t id = mvk_new_id();
    MvkEncoder *e = mvk_call_begin(MVK_OP_D12_CREATE_GRAPHICS_PIPELINE);
    if (!e) {
        mvk_free_id(id);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    mvk_put_u64(e, mvk_dispatch_id(device));
    mvk_put_u64(e, (uint64_t)cache);
    mvk_put_VkGraphicsPipelineCreateInfo(e, info);
    mvk_put_u32(e, stage_count);
    for (uint32_t i = 0; i < stage_count; i++)
        put_d12_stage(e, &stages[i]);
    mvk_put_u64(e, id);
    if (e->overflow) {
        mvk_free_id(id);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    mvk_call_end(e);
    *pipeline = (VkPipeline)id;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkMxCreateD12ComputePipeline(VkDevice device, VkPipelineCache cache,
                                                            const VkComputePipelineCreateInfo *info,
                                                            const MvkD12Stage *stage, VkPipeline *pipeline)
{
    uint64_t id = mvk_new_id();
    MvkEncoder *e = mvk_call_begin(MVK_OP_D12_CREATE_COMPUTE_PIPELINE);
    if (!e) {
        mvk_free_id(id);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    mvk_put_u64(e, mvk_dispatch_id(device));
    mvk_put_u64(e, (uint64_t)cache);
    mvk_put_VkComputePipelineCreateInfo(e, info);
    put_d12_stage(e, stage);
    mvk_put_u64(e, id);
    if (e->overflow) {
        mvk_free_id(id);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    mvk_call_end(e);
    *pipeline = (VkPipeline)id;
    return VK_SUCCESS;
}

static VKAPI_ATTR uint64_t VKAPI_CALL vkMxBuildSerial(VkDevice device)
{
    (void)device;
    return mvk_last_serial();
}

static VKAPI_ATTR VkResult VKAPI_CALL vkMxBuildStatus(VkDevice device, uint64_t before, uint64_t last)
{
    (void)device;
    return mvk_build_status(before, last);
}

const MvkProc mvk_share_procs[] = {
    {"vkMxBuildSerial", (PFN_vkVoidFunction)vkMxBuildSerial},
    {"vkMxBuildStatus", (PFN_vkVoidFunction)vkMxBuildStatus},
    {"vkMxWriteDescriptors", (PFN_vkVoidFunction)vkMxWriteDescriptors},
    {"vkMxShareExportMemory", (PFN_vkVoidFunction)vkMxShareExportMemory},
    {"vkMxShareImportMemory", (PFN_vkVoidFunction)vkMxShareImportMemory},
    {"vkMxShareExportSemaphore", (PFN_vkVoidFunction)vkMxShareExportSemaphore},
    {"vkMxShareImportSemaphore", (PFN_vkVoidFunction)vkMxShareImportSemaphore},
    {"vkMxCreateD12GraphicsPipeline", (PFN_vkVoidFunction)vkMxCreateD12GraphicsPipeline},
    {"vkMxCreateD12ComputePipeline", (PFN_vkVoidFunction)vkMxCreateD12ComputePipeline},
    {nullptr, nullptr},
};
