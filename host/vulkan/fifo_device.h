/* A host-only queue in the app's graphics family. Never put it in the wire
 * handle table, nor change the priorities or indices of the application's
 * queues. Other host queues (e.g. video) keep their original requests. */
#ifndef MIME_VK_FIFO_DEVICE_H
#define MIME_VK_FIFO_DEVICE_H

#include "queue_sync.h"

static inline uint32_t MvkFifoFamily(MvkConnection *c, VkPhysicalDevice physical, uint32_t family)
{
    VkQueueFamilyProperties props[32];
    uint32_t count = 32;
    if (family >= count || !c->fn.vkGetPhysicalDeviceQueueFamilyProperties)
        return false;
    c->fn.vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, props);
    return family < count && (props[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) ? props[family].queueCount : 0;
}

static inline VkResult MvkCreateDeviceWithFifo(MvkConnection *c, VkPhysicalDevice physical,
                                               const VkDeviceCreateInfo *info, bool reserve, VkQueue *fifo)
{
    *fifo = VK_NULL_HANDLE;
    if (reserve && info->queueCreateInfoCount && info->queueCreateInfoCount <= 2) {
        VkDeviceQueueCreateInfo queues[2];
        memcpy(queues, info->pQueueCreateInfos, info->queueCreateInfoCount * sizeof(*queues));
        const uint32_t family = queues[0].queueFamilyIndex;
        PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)c->gipa(c->instance, "vkGetDeviceProcAddr");
        PFN_vkDestroyDevice destroy = (PFN_vkDestroyDevice)c->gipa(c->instance, "vkDestroyDevice");
        if (gdpa && destroy && queues[0].queueCount == 1 && queues[0].pQueuePriorities && !queues[0].flags &&
            !queues[0].pNext && (info->queueCreateInfoCount == 1 || queues[1].queueFamilyIndex != family) &&
            MvkFifoFamily(c, physical, family) >= 2) {
            float priority = queues[0].pQueuePriorities[0];
            float priorities[] = {priority, priority, priority};
            bool overlap = c->queue_sync && c->queue_sync->overlap_enabled && MvkFifoFamily(c, physical, family) >= 3;
            queues[0].queueCount = overlap ? 3 : 2;
            queues[0].pQueuePriorities = priorities;
            VkDeviceCreateInfo expanded = *info;
            expanded.pQueueCreateInfos = queues;
            VkDevice device = VK_NULL_HANDLE;
retry:
            ;
            VkResult result = c->fn.vkCreateDevice(physical, &expanded, nullptr, &device);
            if (result == VK_SUCCESS) {
                PFN_vkGetDeviceQueue get = (PFN_vkGetDeviceQueue)gdpa(device, "vkGetDeviceQueue");
                VkQueue app = VK_NULL_HANDLE, present = VK_NULL_HANDLE;
                if (get) {
                    get(device, family, 0, &app);
                    get(device, family, 1, &present);
                }
                VkQueue extra = VK_NULL_HANDLE;
                if (get && overlap)
                    get(device, family, 2, &extra);
                if (app && present && app != present && (!overlap || (extra && extra != app && extra != present))) {
                    if (overlap)
                        c->queue_sync->present_queue = extra;
                    *fifo = present;
                    c->device = device;
                    return VK_SUCCESS;
                }
                /* The device was never published and has no work. */
                destroy(device, nullptr);
            }
            if (overlap) {
                overlap = false;
                queues[0].queueCount = 2;
                device = VK_NULL_HANDLE;
                goto retry;
            }
        }
    }
    return c->fn.vkCreateDevice(physical, info, nullptr, &c->device);
}

#endif
