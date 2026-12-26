#ifndef MIME_LINUX_PIPELINE_CACHE_H
#define MIME_LINUX_PIPELINE_CACHE_H

#include "../vulkan/mvk_host.h"

/* One device for all GL channels. Missing identity disables persistence only. */
VkPipelineCache pipeline_cache_open(MvkConnection *vk, const VkPhysicalDeviceProperties *props,
                                    const VkPhysicalDeviceIDProperties *ids);
void pipeline_cache_built(void);
void pipeline_cache_shutdown(void);

#endif
