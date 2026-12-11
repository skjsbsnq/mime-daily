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

static inline VkResult MvkCreateDeviceWithD12Present(MvkConnection *c, VkPhysicalDevice physical,
                                                     const VkDeviceCreateInfo *info)
{
    const VkDeviceQueueCreateInfo *app = info->pQueueCreateInfos;
    uint32_t count = app[0].queueCount, family = app[0].queueFamilyIndex;
    float priorities[1 + MIME_ARRAY_COUNT(c->queues)];
    PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)c->gipa(c->instance, "vkGetDeviceProcAddr");
    PFN_vkDestroyDevice destroy = (PFN_vkDestroyDevice)c->gipa(c->instance, "vkDestroyDevice");
    if (!gdpa || !destroy || count >= MIME_ARRAY_COUNT(priorities) ||
        info->queueCreateInfoCount > 2 || MvkFifoFamily(c, physical, family) <= count)
        return c->fn.vkCreateDevice(physical, info, nullptr, &c->device);

    VkDeviceQueueCreateInfo queues[2];
    memcpy(queues, app, info->queueCreateInfoCount * sizeof(*queues));
    memcpy(priorities, app[0].pQueuePriorities, count * sizeof(*priorities));
    priorities[count] = priorities[0];
    queues[0].queueCount = count + 1;
    queues[0].pQueuePriorities = priorities;
    VkDeviceCreateInfo expanded = *info;
    expanded.pQueueCreateInfos = queues;
    VkDevice device = VK_NULL_HANDLE;
    if (c->fn.vkCreateDevice(physical, &expanded, nullptr, &device) == VK_SUCCESS) {
        PFN_vkGetDeviceQueue get = (PFN_vkGetDeviceQueue)gdpa(device, "vkGetDeviceQueue");
        VkQueue present = VK_NULL_HANDLE;
        if (get)
            get(device, family, count, &present);
        bool separate = present != VK_NULL_HANDLE;
        for (uint32_t i = 0; i < count && separate; i++) {
            VkQueue queue = VK_NULL_HANDLE;
            get(device, family, i, &queue);
            separate = queue && queue != present;
        }
        if (separate) {
            c->queue_sync->d12_present_queue = present;
            c->device = device;
            return VK_SUCCESS;
        }
        destroy(device, nullptr);
    }
    return c->fn.vkCreateDevice(physical, info, nullptr, &c->device);
}

#endif
