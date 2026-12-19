/* Native WDDM objects are outside the application-visible Vulkan handle table and rings. */
#include "display.h"
#include "mvk_host.h"
#include "queue_sync.h"
#include "../gpu/gpu.h"

#include <mime/kmt_wire.h>

#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define KMT_OBJECTS 256
#define KMT_DEVICES_PER_PROCESS 8
#define KMT_DEVICES_PER_VM 64
#define KMT_PENDING 64
#define KMT_PINNED_LIMIT (256u << 20)

enum { KMT_BUFFER = 1, KMT_FENCE };

typedef struct KmtObject {
    uint32_t handle, type;
    void *backing;
    size_t backing_size;
    VkDeviceMemory memory;
    VkBuffer buffer;
    VkSemaphore semaphore;
    uint64_t last_use;
    uint64_t promised, min_pending, max_pending;
} KmtObject;

typedef struct KmtDevice {
    struct KmtDevice *next;
    uint64_t owner;
    uint32_t handle, context;
    MvkConnection vk;
    VkQueue queue;
    VkSemaphore health;
    bool lost, opening, closing;
    PFN_vkGetMemoryHostPointerPropertiesEXT host_pointer_properties;
    VkDeviceSize import_alignment, max_timeline_difference;
    VkFence pending[KMT_PENDING];
    uint64_t submitted, completed;
    KmtObject objects[KMT_OBJECTS];
} KmtDevice;

/* Only KMT calls take this lock. Native queue submissions never wait for future user work. */
static pthread_mutex_t g_kmt_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_kmt_changed = PTHREAD_COND_INITIALIZER;
static KmtDevice *g_devices;
static bool g_kmt_stopping;
static size_t g_pinned;
static uint32_t g_next_handle = 0x40000000;

static uint32_t new_handle(void)
{
    return g_next_handle < UINT32_MAX ? ++g_next_handle : 0;
}

static unsigned vk_status(KmtDevice *d, VkResult result)
{
    switch (result) {
    case VK_SUCCESS: return MIME_KMT_OK;
    case VK_ERROR_DEVICE_LOST:
        d->lost = true;
        return MIME_KMT_LOST;
    case VK_ERROR_OUT_OF_HOST_MEMORY:
    case VK_ERROR_OUT_OF_DEVICE_MEMORY:
    case VK_ERROR_TOO_MANY_OBJECTS:
        return MIME_KMT_NO_MEMORY;
    case VK_ERROR_FEATURE_NOT_PRESENT:
    case VK_ERROR_EXTENSION_NOT_PRESENT:
    case VK_ERROR_INVALID_EXTERNAL_HANDLE:
    case VK_ERROR_INCOMPATIBLE_DRIVER:
        return MIME_KMT_UNSUPPORTED;
    default: return MIME_KMT_FAILED;
    }
}

static void free_object(KmtDevice *d, KmtObject *o)
{
    const MvkDispatch *fn = &d->vk.fn;
    VkDevice device = d->vk.device;
    if (o->semaphore)
        fn->vkDestroySemaphore(device, o->semaphore, nullptr);
    if (o->buffer)
        fn->vkDestroyBuffer(device, o->buffer, nullptr);
    if (o->memory)
        fn->vkFreeMemory(device, o->memory, nullptr);
    if (o->backing) {
        munmap(o->backing, o->backing_size);
        __atomic_fetch_sub(&g_pinned, o->backing_size, __ATOMIC_RELAXED);
    }
    *o = (KmtObject){};
}

static void free_device(KmtDevice *d)
{
    MvkConnection *c = &d->vk;
    if (c->device) {
        c->fn.vkDeviceWaitIdle(c->device);
        for (unsigned i = 0; i < KMT_PENDING; i++)
            if (d->pending[i])
                c->fn.vkDestroyFence(c->device, d->pending[i], nullptr);
        for (unsigned i = 0; i < KMT_OBJECTS; i++)
            if (d->objects[i].type)
                free_object(d, &d->objects[i]);
        if (d->health)
            c->fn.vkDestroySemaphore(c->device, d->health, nullptr);
        mime_gpu_teardown_enter();
        mvk_budget_forget(c->device);
        c->fn.vkDestroyDevice(c->device, nullptr);
        mime_gpu_teardown_leave();
    }
    if (c->instance) {
        mime_gpu_teardown_enter();
        c->fn.vkDestroyInstance(c->instance, nullptr);
        mime_gpu_teardown_leave();
        pthread_mutex_destroy(&c->live_lock);
    }
    MvkQueueSyncDestroy(c);
    if (c->library)
        dlclose(c->library);
}

static VkResult create_timeline(KmtDevice *d, uint64_t initial, VkSemaphore *out)
{
    VkSemaphoreTypeCreateInfo type = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr,
                                      VK_SEMAPHORE_TYPE_TIMELINE, initial};
    VkSemaphoreCreateInfo info = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
    VkSemaphore semaphore;
    VkResult result = d->vk.fn.vkCreateSemaphore(d->vk.device, &info, nullptr, &semaphore);
    if (result == VK_SUCCESS)
        *out = semaphore;
    return result;
}

static unsigned open_device(KmtDevice *d, uint32_t index)
{
    MvkConnection *c = &d->vk;
    if (!mvk_internal_instance(c, VK_API_VERSION_1_3))
        return MIME_KMT_UNSUPPORTED;
    VkPhysicalDevice physical = mvk_boot_physical(c, index);
    if (!physical)
        return MIME_KMT_UNSUPPORTED;
    c->physical_device = physical;
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    VkPhysicalDeviceFeatures2 features = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &timeline};
    c->fn.vkGetPhysicalDeviceFeatures2(physical, &features);
    if (!timeline.timelineSemaphore)
        return MIME_KMT_UNSUPPORTED;

    VkQueueFamilyProperties queues[64];
    uint32_t count = sizeof(queues) / sizeof(*queues);
    c->fn.vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, queues);
    uint32_t family = 0;
    while (family < count && !(queues[family].queueCount && (queues[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)))
        family++;
    if (family == count)
        return MIME_KMT_UNSUPPORTED;

    const char *extension = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    bool have_import = false;
    count = 0;
    VkResult result = c->fn.vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
    if (result != VK_SUCCESS)
        return vk_status(d, result);
    VkExtensionProperties *extensions = calloc(count ? count : 1, sizeof(*extensions));
    if (!extensions)
        return MIME_KMT_NO_MEMORY;
    result = c->fn.vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, extensions);
    if (result == VK_SUCCESS)
        for (uint32_t i = 0; i < count; i++)
            have_import |= !strcmp(extensions[i].extensionName, extension);
    free(extensions);
    if (result < 0)
        return vk_status(d, result);

    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &priority};
    VkDeviceCreateInfo info = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &timeline, 0, 1, &queue, 0, nullptr,
                               have_import ? 1u : 0u, &extension};
    VkDevice device = VK_NULL_HANDLE;
    result = c->fn.vkCreateDevice(physical, &info, nullptr, &device);
    if (result != VK_SUCCESS)
        return vk_status(d, result);

    c->device = device;
    PFN_vkGetDeviceProcAddr gdpa = c->fn.vkGetDeviceProcAddr;
    mvk_load_dispatch(&c->fn, c->gipa, c->instance, gdpa, device);
    mvk_budget_hook(c, &info);
    if (have_import)
        d->host_pointer_properties = (PFN_vkGetMemoryHostPointerPropertiesEXT)
            gdpa(device, "vkGetMemoryHostPointerPropertiesEXT");
    c->fn.vkGetDeviceQueue(device, family, 0, &d->queue);
    if (!d->queue || !c->fn.vkGetSemaphoreCounterValue)
        return MIME_KMT_UNSUPPORTED;

    VkPhysicalDeviceExternalMemoryHostPropertiesEXT host = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
    VkPhysicalDeviceTimelineSemaphoreProperties limits = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_PROPERTIES,
                                                          have_import ? &host : nullptr};
    VkPhysicalDeviceProperties2 properties = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &limits};
    c->fn.vkGetPhysicalDeviceProperties2(physical, &properties);
    d->import_alignment = host.minImportedHostPointerAlignment;
    d->max_timeline_difference = limits.maxTimelineSemaphoreValueDifference;
    return vk_status(d, create_timeline(d, 0, &d->health));
}

static unsigned make_buffer(KmtDevice *d, KmtObject *o, VkDeviceSize bytes)
{
    if (!bytes || bytes > MIME_KMT_MAX_BUFFER)
        return MIME_KMT_BAD_ARGUMENT;
    MvkConnection *c = &d->vk;
    const MvkDispatch *fn = &c->fn;
    if (!d->host_pointer_properties || !d->import_alignment ||
        d->import_alignment > MIME_KMT_MAX_BUFFER || (d->import_alignment & (d->import_alignment - 1)))
        return MIME_KMT_UNSUPPORTED;

    VkExternalMemoryBufferCreateInfo external = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, nullptr,
                                                 VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
    VkBufferCreateInfo buffer = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &external, 0, bytes,
                                 VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkPhysicalDeviceExternalBufferInfo probe = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO, nullptr,
                                                buffer.flags, buffer.usage, external.handleTypes};
    VkExternalBufferProperties supported = {VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
    fn->vkGetPhysicalDeviceExternalBufferProperties(c->physical_device, &probe, &supported);
    VkExternalMemoryFeatureFlags flags = supported.externalMemoryProperties.externalMemoryFeatures;
    if (!(flags & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) || (flags & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT))
        return MIME_KMT_UNSUPPORTED;
    VkBuffer native;
    VkResult result = fn->vkCreateBuffer(c->device, &buffer, nullptr, &native);
    if (result != VK_SUCCESS)
        return vk_status(d, result);
    o->buffer = native;
    VkMemoryRequirements requirements;
    fn->vkGetBufferMemoryRequirements(c->device, o->buffer, &requirements);
    if (!requirements.size || requirements.size > MIME_KMT_MAX_BUFFER)
        return MIME_KMT_UNSUPPORTED;

    /* Keep the underlying pages resident in system memory for the lifetime of the import. */
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0)
        return MIME_KMT_FAILED;
    size_t alignment = d->import_alignment > (size_t)page ? d->import_alignment : (size_t)page;
    size_t size = (requirements.size + alignment - 1) & ~(alignment - 1);
    if (size > KMT_PINNED_LIMIT - __atomic_load_n(&g_pinned, __ATOMIC_RELAXED))
        return MIME_KMT_NO_MEMORY;
    void *base = mmap(nullptr, size + alignment, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (base == MAP_FAILED)
        return MIME_KMT_NO_MEMORY;
    size_t prefix = (-(uintptr_t)base) & (alignment - 1);
    o->backing = (char *)base + prefix;
    o->backing_size = size;
    __atomic_fetch_add(&g_pinned, size, __ATOMIC_RELAXED);
    if (prefix)
        munmap(base, prefix);
    munmap((char *)o->backing + size, alignment - prefix);
    if (mlock(o->backing, size))
        return MIME_KMT_NO_MEMORY;

    VkMemoryHostPointerPropertiesEXT props = {VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    result = d->host_pointer_properties(c->device, external.handleTypes, o->backing, &props);
    if (result != VK_SUCCESS)
        return vk_status(d, result);
    uint32_t bits = requirements.memoryTypeBits & props.memoryTypeBits;
    VkPhysicalDeviceMemoryProperties memory;
    fn->vkGetPhysicalDeviceMemoryProperties(c->physical_device, &memory);
    uint32_t type = 0;
    while (type < memory.memoryTypeCount &&
           (!(bits & (1u << type)) || !(memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)))
        type++;
    if (type == memory.memoryTypeCount)
        return MIME_KMT_UNSUPPORTED;

    VkImportMemoryHostPointerInfoEXT import = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, nullptr,
                                               external.handleTypes, o->backing};
    VkMemoryAllocateInfo alloc = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &import, size, type};
    VkDeviceMemory imported;
    result = mvk_budget_allocate(c, &alloc, 1u << type, &imported);
    if (result == VK_SUCCESS) {
        o->memory = imported;
        result = fn->vkBindBufferMemory(c->device, o->buffer, imported, 0);
    }
    return vk_status(d, result);
}

static KmtObject *find_object(KmtDevice *d, uint32_t handle, unsigned type)
{
    if (handle)
        for (unsigned i = 0; i < KMT_OBJECTS; i++)
            if (d->objects[i].handle == handle && d->objects[i].type == type)
                return &d->objects[i];
    return nullptr;
}

static void reap(KmtDevice *d)
{
    for (unsigned i = 0; !d->lost && i < KMT_PENDING && d->completed < d->submitted; i++) {
        uint64_t serial = d->completed + 1;
        unsigned slot = serial % KMT_PENDING;
        VkFence fence = d->pending[slot];
        VkResult result = d->vk.fn.vkGetFenceStatus(d->vk.device, fence);
        if (result != VK_SUCCESS) {
            if (result == VK_ERROR_DEVICE_LOST)
                d->lost = true;
            break;
        }
        d->vk.fn.vkDestroyFence(d->vk.device, fence, nullptr);
        d->pending[slot] = VK_NULL_HANDLE;
        d->completed = serial;
    }
    for (unsigned i = 0; i < KMT_OBJECTS; i++) {
        KmtObject *o = &d->objects[i];
        if (o->type && !o->handle && o->last_use <= d->completed)
            free_object(d, o);
    }
}

static bool fits_timeline(KmtDevice *d, KmtObject *o, uint64_t current, uint64_t value)
{
    uint64_t min = MIME_MIN(current, value), max = MIME_MAX(current, value);
    if (o->last_use > d->completed) {
        min = MIME_MIN(min, o->min_pending);
        max = MIME_MAX(max, o->max_pending);
    }
    return max - min <= d->max_timeline_difference;
}

static unsigned queue_submit(KmtDevice *d, KmtObject **objects, const MimeKmtRequest *req, bool signal)
{
    if (d->submitted == UINT64_MAX || d->submitted - d->completed >= KMT_PENDING)
        return MIME_KMT_BUSY;
    VkSemaphore semaphores[MIME_KMT_MAX_BATCH];
    VkPipelineStageFlags stages[MIME_KMT_MAX_BATCH];
    MvkConnection *c = &d->vk;
    for (uint32_t i = 0; i < req->count; i++) {
        KmtObject *o = objects[i];
        semaphores[i] = o->semaphore;
        stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        uint64_t current, value = req->values[i];
        VkResult result = c->fn.vkGetSemaphoreCounterValue(c->device, o->semaphore, &current);
        if (result != VK_SUCCESS)
            return vk_status(d, result);
        if (signal && value <= o->promised)
            return MIME_KMT_BAD_ARGUMENT;
        /* Work already on this queue can satisfy the wait, including during exit. */
        if ((!signal && value > o->promised) || !fits_timeline(d, o, current, value))
            return MIME_KMT_UNSUPPORTED;
    }

    VkFenceCreateInfo fence_info = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    VkResult result = c->fn.vkCreateFence(c->device, &fence_info, nullptr, &fence);
    if (result != VK_SUCCESS)
        return vk_status(d, result);
    VkTimelineSemaphoreSubmitInfo timeline = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO, &timeline};
    if (signal) {
        timeline.signalSemaphoreValueCount = submit.signalSemaphoreCount = req->count;
        timeline.pSignalSemaphoreValues = req->values;
        submit.pSignalSemaphores = semaphores;
    } else {
        timeline.waitSemaphoreValueCount = submit.waitSemaphoreCount = req->count;
        timeline.pWaitSemaphoreValues = req->values;
        submit.pWaitSemaphores = semaphores;
        submit.pWaitDstStageMask = stages;
    }
    result = c->fn.vkQueueSubmit(d->queue, 1, &submit, fence);
    if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST) {
        c->fn.vkDestroyFence(c->device, fence, nullptr);
        return vk_status(d, result);
    }
    uint64_t serial = ++d->submitted;
    d->pending[serial % KMT_PENDING] = fence;
    /* A submit that reported loss can still own its fence and semaphore references. */
    for (uint32_t i = 0; i < req->count; i++) {
        KmtObject *o = objects[i];
        uint64_t value = req->values[i];
        if (o->last_use <= d->completed)
            o->min_pending = o->max_pending = value;
        else {
            o->min_pending = MIME_MIN(o->min_pending, value);
            o->max_pending = MIME_MAX(o->max_pending, value);
        }
        o->last_use = serial;
        if (signal)
            o->promised = value;
    }
    return vk_status(d, result);
}

static unsigned object_batch(KmtDevice *d, uint64_t op, MimeKmtRequest *req)
{
    if (!req->count || req->count > MIME_KMT_MAX_BATCH)
        return MIME_KMT_BAD_ARGUMENT;
    if (op == MIME_KMT_ALLOCATE) {
        KmtObject *made[MIME_KMT_MAX_BATCH];
        unsigned count = 0;
        unsigned status = MIME_KMT_NO_MEMORY;
        for (unsigned i = 0; i < KMT_OBJECTS && count < req->count; i++) {
            KmtObject *o = &d->objects[i];
            if (o->type)
                continue;
            o->type = KMT_BUFFER;
            made[count] = o;
            status = make_buffer(d, o, req->values[count]);
            req->handles[count++] = o->handle = status == MIME_KMT_OK ? new_handle() : 0;
            if (!o->handle) {
                if (status == MIME_KMT_OK)
                    status = MIME_KMT_NO_MEMORY;
                goto rollback;
            }
        }
        if (count == req->count)
            return MIME_KMT_OK;
        status = MIME_KMT_NO_MEMORY;
rollback:
        while (count)
            free_object(d, made[--count]);
        return status;
    }
    KmtObject *objects[MIME_KMT_MAX_BATCH];
    bool queued = op == MIME_KMT_QUEUE_WAIT || op == MIME_KMT_QUEUE_SIGNAL;
    unsigned type = queued ? KMT_FENCE : KMT_BUFFER;
    for (uint32_t i = 0; i < req->count; i++) {
        objects[i] = find_object(d, req->handles[i], type);
        if (!objects[i])
            return MIME_KMT_BAD_HANDLE;
        for (uint32_t j = 0; op != MIME_KMT_RESIDENCY && j < i; j++)
            if (objects[j] == objects[i])
                return MIME_KMT_BAD_ARGUMENT;
    }
    if (queued)
        return queue_submit(d, objects, req, op == MIME_KMT_QUEUE_SIGNAL);
    for (uint32_t i = 0; i < req->count; i++) {
        if (op == MIME_KMT_FREE)
            free_object(d, objects[i]);
        else
            req->values[i] = 2; /* D3DKMT_ALLOCATIONRESIDENCYSTATUS_RESIDENTINSHAREDMEMORY: pinned import. */
    }
    return MIME_KMT_OK;
}

static unsigned device_call(KmtDevice *d, uint64_t op, MimeKmtRequest *req)
{
    reap(d);
    if (op == MIME_KMT_EXECUTION) {
        uint64_t counter;
        if (!d->lost) {
            unsigned status = vk_status(d, d->vk.fn.vkGetSemaphoreCounterValue(d->vk.device, d->health, &counter));
            if (status != MIME_KMT_OK && status != MIME_KMT_LOST)
                return status;
        }
        req->values[0] = d->lost ? 2 : 1; /* D3DKMT_DEVICEEXECUTION_RESET / ACTIVE */
        return MIME_KMT_OK;
    }
    if (op == MIME_KMT_DESTROY_CONTEXT) {
        d->context = 0;
        return MIME_KMT_OK;
    }
    if (op == MIME_KMT_DESTROY_FENCE) {
        KmtObject *o = find_object(d, req->handle, KMT_FENCE);
        if (!o)
            return MIME_KMT_BAD_HANDLE;
        o->handle = 0;
        if (o->last_use <= d->completed)
            free_object(d, o);
        return MIME_KMT_OK;
    }
    if (op == MIME_KMT_ROLLBACK_BUFFER) {
        KmtObject *o = find_object(d, req->handles[0], KMT_BUFFER);
        if (!o)
            return MIME_KMT_BAD_HANDLE;
        free_object(d, o);
        return MIME_KMT_OK;
    }
    if (d->lost && op != MIME_KMT_FREE)
        return MIME_KMT_LOST;
    switch (op) {
    case MIME_KMT_CREATE_CONTEXT:
        if (d->context)
            return MIME_KMT_UNSUPPORTED;
        d->context = new_handle();
        req->handles[0] = d->context;
        return d->context ? MIME_KMT_OK : MIME_KMT_NO_MEMORY;
    case MIME_KMT_CREATE_FENCE:
        for (unsigned i = 0; i < KMT_OBJECTS; i++) {
            KmtObject *o = &d->objects[i];
            if (o->type)
                continue;
            uint32_t handle = new_handle();
            if (!handle)
                return MIME_KMT_NO_MEMORY;
            unsigned status = vk_status(d, create_timeline(d, req->values[0], &o->semaphore));
            if (status == MIME_KMT_OK) {
                o->type = KMT_FENCE;
                o->promised = req->values[0];
                req->handles[0] = o->handle = handle;
            }
            return status;
        }
        return MIME_KMT_NO_MEMORY;
    case MIME_KMT_ALLOCATE:
    case MIME_KMT_FREE:
    case MIME_KMT_RESIDENCY:
    case MIME_KMT_QUEUE_WAIT:
    case MIME_KMT_QUEUE_SIGNAL:
        return object_batch(d, op, req);
    default:
        return MIME_KMT_BAD_ARGUMENT;
    }
}

/* Keep the reservation visible until native destruction finishes. No other
 * KMT call can use a closing device, and owner cleanup waits for it. */
static void close_device(KmtDevice *d)
{
    d->closing = true;
    pthread_mutex_unlock(&g_kmt_lock);
    free_device(d);
    pthread_mutex_lock(&g_kmt_lock);
    KmtDevice **link = &g_devices;
    while (*link != d)
        link = &(*link)->next;
    *link = d->next;
    free(d);
    pthread_cond_broadcast(&g_kmt_changed);
}

static unsigned call_locked(MimeVm *vm, uint64_t owner, uint64_t op, MimeKmtRequest *req)
{
restart:
    unsigned total = 0, owned = 0;
    for (KmtDevice *d = g_devices; d; d = d->next) {
        if (d->vk.vm == vm)
            total++;
        if (d->vk.vm == vm && d->owner == owner) {
            owned++;
            if (op == MIME_KMT_CLOSE_OWNER || (op == MIME_KMT_DESTROY_DEVICE && d->handle == req->handle)) {
                if (d->opening || d->closing) {
                    if (op == MIME_KMT_DESTROY_DEVICE)
                        return MIME_KMT_BAD_HANDLE;
                    pthread_cond_wait(&g_kmt_changed, &g_kmt_lock);
                } else {
                    close_device(d);
                    if (op == MIME_KMT_DESTROY_DEVICE)
                        return MIME_KMT_OK;
                }
                goto restart;
            }
            if (!d->opening && !d->closing && op != MIME_KMT_CLOSE_OWNER &&
                op != MIME_KMT_CREATE_DEVICE && op != MIME_KMT_DESTROY_DEVICE) {
                bool context = op == MIME_KMT_QUEUE_WAIT || op == MIME_KMT_QUEUE_SIGNAL ||
                               op == MIME_KMT_DESTROY_CONTEXT;
                bool match = op == MIME_KMT_DESTROY_FENCE ? find_object(d, req->handle, KMT_FENCE) != nullptr
                                                         : (context ? d->context : d->handle) == req->handle;
                if (req->handle && match)
                    return device_call(d, op, req);
            }
        }
    }
    if (op == MIME_KMT_CLOSE_OWNER)
        return MIME_KMT_OK;
    if (op != MIME_KMT_CREATE_DEVICE)
        return MIME_KMT_BAD_HANDLE;
    if (g_kmt_stopping || owned >= KMT_DEVICES_PER_PROCESS || total >= KMT_DEVICES_PER_VM)
        return MIME_KMT_NO_MEMORY;
    uint32_t handle = new_handle();
    KmtDevice *d = handle ? calloc(1, sizeof(*d)) : nullptr;
    if (!d)
        return MIME_KMT_NO_MEMORY;
    d->owner = owner;
    d->handle = handle;
    d->vk.vm = vm;
    d->opening = true;
    d->next = g_devices;
    g_devices = d;
    pthread_mutex_unlock(&g_kmt_lock);
    unsigned status = open_device(d, req->handle);
    pthread_mutex_lock(&g_kmt_lock);
    d->opening = false;
    if (status != MIME_KMT_OK) {
        close_device(d);
        return status;
    }
    pthread_cond_broadcast(&g_kmt_changed);
    req->handles[0] = handle;
    return MIME_KMT_OK;
}

uint64_t mime_kmt_call(MimeVm *vm, uint64_t owner, uint64_t op, uint64_t arg, uint64_t extra, uint64_t *result)
{
    MimeKmtRequest *shared = nullptr;
    MimeKmtRequest request = {};
    if (!owner || op > MIME_KMT_EXECUTION)
        return MIME_HC_STATUS_INVALID;
    if (op == MIME_KMT_DESTROY_DEVICE || op == MIME_KMT_DESTROY_CONTEXT ||
        op == MIME_KMT_DESTROY_FENCE || op == MIME_KMT_ROLLBACK_BUFFER) {
        if (arg > UINT32_MAX || extra > UINT32_MAX)
            return MIME_HC_STATUS_INVALID;
        request.handle = (uint32_t)arg;
        request.handles[0] = (uint32_t)extra;
    } else if (op != MIME_KMT_CLOSE_OWNER) {
        shared = mime_vm_phys(vm, arg, sizeof(*shared));
        if (!shared)
            return MIME_HC_STATUS_INVALID;
        memcpy(&request, shared, sizeof(request));
    }
    pthread_mutex_lock(&g_kmt_lock);
    *result = call_locked(vm, owner, op, &request);
    pthread_mutex_unlock(&g_kmt_lock);
    if (*result == MIME_KMT_OK && shared)
        memcpy(shared, &request, sizeof(request));
    return MIME_HC_STATUS_OK;
}

void mime_kmt_close_all(void)
{
    pthread_mutex_lock(&g_kmt_lock);
    g_kmt_stopping = true;
    while (g_devices) {
        KmtDevice *d = g_devices;
        if (d->opening || d->closing)
            pthread_cond_wait(&g_kmt_changed, &g_kmt_lock);
        else
            close_device(d);
    }
    g_kmt_stopping = false;
    pthread_mutex_unlock(&g_kmt_lock);
}
