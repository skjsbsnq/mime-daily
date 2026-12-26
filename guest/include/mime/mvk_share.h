/*
 * memory and semaphores shared between processes. each process has its own vulkan device on the host, so these
 * private commands, found by direct3d through vkGetDeviceProcAddr, export a device's memory or timeline semaphore
 * under a shared object's id, see mime/gfxshare.h, and import it into another process's device.
 */
#ifndef MIME_MVK_SHARE_H
#define MIME_MVK_SHARE_H

#include <vulkan/vulkan_core.h>

/* asynchronous shader and pipeline compilation progress. */
typedef uint64_t(VKAPI_PTR *PFN_vkMxBuildSerial)(VkDevice device);
typedef VkResult(VKAPI_PTR *PFN_vkMxBuildStatus)(VkDevice device, uint64_t before, uint64_t last);

/* descriptor bytes copied back from the host driver into caller-owned ranges. */
typedef VkResult(VKAPI_PTR *PFN_vkMxWriteDescriptors)(
    VkDevice device, uint32_t count, const VkSamplerCreateInfo *samplers,
    const VkResourceDescriptorInfoEXT *resources, const VkHostAddressRangeEXT *out);

/* keeps memory allocated with VkExportMemoryAllocateInfo for opaque descriptors under the id. */
typedef VkResult(VKAPI_PTR *PFN_vkMxShareExportMemory)(VkDevice device, VkDeviceMemory memory, uint64_t id);
/* new device memory from the one kept under the id, with the exporter's size and type. */
typedef VkResult(VKAPI_PTR *PFN_vkMxShareImportMemory)(VkDevice device, uint64_t id, VkImage dedicated,
                                                         VkDeviceSize size, uint32_t type_index,
                                                         VkDeviceMemory *memory);
/* the timeline semaphore must be created with VkExportSemaphoreCreateInfo for opaque descriptors. */
typedef VkResult(VKAPI_PTR *PFN_vkMxShareExportSemaphore)(VkDevice device, VkSemaphore semaphore, uint64_t id);
/* makes the semaphore, a timeline of the device, share the payload kept under the id. */
typedef VkResult(VKAPI_PTR *PFN_vkMxShareImportSemaphore)(VkDevice device, VkSemaphore semaphore, uint64_t id);

/* raw DXIL stage sent to the host for native compilation and pipeline library linking. */
typedef struct MvkD12Stage {
    uint64_t h0;
    uint64_t h1;
    uint32_t stage;
    uint32_t vk_stage;
    const void *dxil;
    uint32_t dxil_size;
    const void *bindings;
    uint32_t binding_count;
    uint32_t binding_stride;
    uint32_t sample_count;
    uint32_t flags; /* bit0=dual_source, bit1=nonconstant_offsets, bit2=compute_derivatives, bit3=residency */
    uint32_t inf_nan_widths;
    uint32_t wave_size;
    uint32_t wave_min;
    uint32_t wave_max;
    uint32_t wave_stages;
} MvkD12Stage;

typedef VkResult(VKAPI_PTR *PFN_vkMxCreateD12GraphicsPipeline)(VkDevice device, VkPipelineCache cache,
                                                               const VkGraphicsPipelineCreateInfo *info,
                                                               uint32_t stage_count, const MvkD12Stage *stages,
                                                               VkPipeline *pipeline);
typedef VkResult(VKAPI_PTR *PFN_vkMxCreateD12ComputePipeline)(VkDevice device, VkPipelineCache cache,
                                                              const VkComputePipelineCreateInfo *info,
                                                              const MvkD12Stage *stage, VkPipeline *pipeline);

#endif
