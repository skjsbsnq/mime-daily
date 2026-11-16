/* Device-local driver dispatch for buffers backed by imported guest RAM.
   A Vulkan device function returned by one ICD must never be used on another. */
#ifndef MIME_VULKAN_IMPORT_BUFFER_H
#define MIME_VULKAN_IMPORT_BUFFER_H
#include <vulkan/vulkan.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
typedef struct MimeImportBufferDevice {
    struct MimeImportBufferDevice *next;
    VkDevice device;
    PFN_vkCreateBuffer create;
} MimeImportBufferDevice;
static pthread_mutex_t g_import_buffer_lock = PTHREAD_MUTEX_INITIALIZER;
static MimeImportBufferDevice *g_import_buffer_devices;
static bool mime_import_buffer_register(VkDevice device, PFN_vkCreateBuffer create)
{
    MimeImportBufferDevice *node = malloc(sizeof(*node));
    if (!node)
        return false;
    *node = (MimeImportBufferDevice){.device = device, .create = create};
    pthread_mutex_lock(&g_import_buffer_lock);
    node->next = g_import_buffer_devices;
    g_import_buffer_devices = node;
    pthread_mutex_unlock(&g_import_buffer_lock);
    return true;
}
static void mime_import_buffer_forget(VkDevice device)
{
    pthread_mutex_lock(&g_import_buffer_lock);
    MimeImportBufferDevice **link = &g_import_buffer_devices;
    while (*link && (*link)->device != device)
        link = &(*link)->next;
    MimeImportBufferDevice *node = *link;
    if (node)
        *link = node->next;
    pthread_mutex_unlock(&g_import_buffer_lock);
    free(node);
}
static VKAPI_ATTR VkResult VKAPI_CALL mime_import_buffer_create(VkDevice device, const VkBufferCreateInfo *info,
                                                                const VkAllocationCallbacks *allocator,
                                                                VkBuffer *buffer)
{
    PFN_vkCreateBuffer create = NULL;
    pthread_mutex_lock(&g_import_buffer_lock);
    for (MimeImportBufferDevice *node = g_import_buffer_devices; node; node = node->next)
        if (node->device == device) {
            create = node->create;
            break;
        }
    pthread_mutex_unlock(&g_import_buffer_lock);
    if (!create || !info)
        return VK_ERROR_INITIALIZATION_FAILED;
    for (const VkBaseInStructure *s = info->pNext; s; s = s->pNext)
        if (s->sType == VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO)
            return create(device, info, allocator, buffer);
    VkExternalMemoryBufferCreateInfo external = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, info->pNext,
                                                 VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
    VkBufferCreateInfo copy = *info;
    copy.pNext = &external;
    return create(device, &copy, allocator, buffer);
}
#endif
