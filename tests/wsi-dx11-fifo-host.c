/* Driver-free tests for the reservation contract and actual-queue locks. */
#include "../host/vulkan/fifo_device.h"
#include <assert.h>
#include <stdio.h>
#include <mime/mvk_wsi_fifo.h>

static const VkPhysicalDevice gpu = (VkPhysicalDevice)(uintptr_t)1;
static const VkDevice device = (VkDevice)(uintptr_t)2;
static const VkQueue app = (VkQueue)(uintptr_t)3;
static VkQueue present = (VkQueue)(uintptr_t)4;
static uint32_t capacity = 2;
static bool reject, alias, reject_third, alias_third;
static const VkQueue third = (VkQueue)(uintptr_t)5;
static unsigned requested, attempted, destroyed;

static VKAPI_ATTR void VKAPI_CALL properties(VkPhysicalDevice physical, uint32_t *count, VkQueueFamilyProperties *out)
{
    assert(physical == gpu && *count >= 1);
    *count = 1;
    *out = (VkQueueFamilyProperties){.queueFlags = VK_QUEUE_GRAPHICS_BIT, .queueCount = capacity};
}

static VKAPI_ATTR VkResult VKAPI_CALL create(VkPhysicalDevice physical, const VkDeviceCreateInfo *info,
                                            const VkAllocationCallbacks *alloc, VkDevice *out)
{
    assert(physical == gpu && !alloc && info->queueCreateInfoCount >= 1);
    const VkDeviceQueueCreateInfo *q = info->pQueueCreateInfos;
    assert(q->pQueuePriorities[0] == 0.75f);
    if (info->queueCreateInfoCount == 2)
        assert(q[1].queueFamilyIndex == 7 && q[1].queueCount == 1 && q[1].pQueuePriorities[0] == 0.5f);
    attempted++;
    requested = q->queueCount;
    if (requested == 3 && reject_third)
        return VK_ERROR_INITIALIZATION_FAILED;
    if (requested >= 2) {
        assert(q->queueFamilyIndex == 0 && q->pQueuePriorities[1] == 0.75f);
        if (reject)
            return VK_ERROR_INITIALIZATION_FAILED;
    }
    *out = device;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL get_queue(VkDevice d, uint32_t family, uint32_t index, VkQueue *out)
{
    assert(d == device && family == 0 && index < requested);
    *out = index == 2 && !alias_third ? third : index && !alias ? present : app;
}

static VKAPI_ATTR void VKAPI_CALL destroy(VkDevice d, const VkAllocationCallbacks *alloc)
{
    assert(d == device && !alloc);
    destroyed++;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL get_device_proc(VkDevice d, const char *name)
{
    assert(d == device);
    return !strcmp(name, "vkGetDeviceQueue") ? (PFN_vkVoidFunction)get_queue : nullptr;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL get_instance_proc(VkInstance instance, const char *name)
{
    if (!strcmp(name, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction)get_device_proc;
    if (!strcmp(name, "vkDestroyDevice")) return (PFN_vkVoidFunction)destroy;
    return nullptr;
}

uint64_t mime_now_ns(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
}

static void *test_render_thread(void *data)
{
    MvkConnection *c = data;
    MvkQueueGuard guard;
    assert(MvkQueueTryUntil(c, app, mime_now_ns() + 500000000, &guard));
    assert(guard.mutex == MvkQueueMutex(c, app));
    MvkQueueLeave(&guard);
    assert(!MvkQueueTryUntil(c, present, mime_now_ns() + 10000000, &guard));
    return nullptr;
}

static void test_wire(void)
{
    uint8_t buf[24] = {};
    MvkEncoder e = {.start = buf, .p = buf+4, .end = buf+16};
    mvk_put_d3d11_fifo_hint(&e);
    assert(e.p == e.end && !e.overflow);
    MvkDecoder d = {.start = buf, .p = buf+4, .end = e.p};
    assert(mvk_has_d3d11_fifo_hint(&d) && d.p == buf+4 && !d.error);
    d.end--;
    assert(!mvk_has_d3d11_fifo_hint(&d) && !d.error);
    d.end = buf+24;
    assert(!mvk_has_d3d11_fifo_hint(&d));
    e.p = buf+4;
    e.end = buf+15;
    mvk_put_d3d11_fifo_hint(&e);
    assert(e.p == buf+4 && !e.overflow);
}

int main(void)
{
    test_wire();
    MvkConnection c = {.gipa = get_instance_proc};
    c.fn.vkCreateDevice = create;
    c.fn.vkGetPhysicalDeviceQueueFamilyProperties = properties;
    const float priorities[] = {0.75f, 0.5f};
    const VkDeviceQueueCreateInfo queues[] = {
        {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, 0, 1, priorities},
        {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, 7, 1, priorities+1},
    };
    const VkDeviceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 2,
                                     .pQueueCreateInfos = queues};
    VkQueue fifo;
    assert(MvkCreateDeviceWithFifo(&c, gpu, &info, false, &fifo) == VK_SUCCESS && requested == 1 && !fifo);
    assert(MvkCreateDeviceWithFifo(&c, gpu, &info, true, &fifo) == VK_SUCCESS && requested == 2 && fifo == present);
    assert(queues[0].queueCount == 1 && c.queue_count == 0);
    capacity = 1;
    assert(MvkCreateDeviceWithFifo(&c, gpu, &info, true, &fifo) == VK_SUCCESS && requested == 1 && !fifo);
    capacity = 2;
    reject = true;
    unsigned before = attempted;
    assert(MvkCreateDeviceWithFifo(&c, gpu, &info, true, &fifo) == VK_SUCCESS && requested == 1 && !fifo);
    assert(attempted == before+2 && !destroyed);
    reject = false;
    alias = true;
    assert(MvkCreateDeviceWithFifo(&c, gpu, &info, true, &fifo) == VK_SUCCESS && requested == 1 && !fifo);
    assert(destroyed == 1);

    unsetenv("MIME_VK_QUEUE_SYNC");
    unsetenv("MIME_VK_D3D11_FIFO_QUEUE");
    unsetenv("MIME_VK_D3D11_EARLY_ACQUIRE");
    unsetenv("MIME_VK_D3D11_FIFO_OVERLAP");
    assert(MvkQueueSyncInit(&c) && c.queue_sync->fifo_enabled && c.queue_sync->overlap_enabled);
    MvkQueueSyncDestroy(&c);
    setenv("MIME_VK_D3D11_FIFO_QUEUE", "0", 1);
    assert(MvkQueueSyncInit(&c) && !c.queue_sync->fifo_enabled);
    assert(MvkQueueMutex(&c, present) == MvkQueueMutex(&c, app));
    MvkQueueSyncDestroy(&c);

    setenv("MIME_VK_D3D11_FIFO_QUEUE", "1", 1);
    for (unsigned hashed = 0; hashed < 2; hashed++) {
        setenv("MIME_VK_QUEUE_SYNC", hashed ? "1" : "0", 1);
        assert(MvkQueueSyncInit(&c) && c.queue_sync->fifo_enabled);
        /* Deliberately choose a handle that hashes to the app's bucket. */
        while (MvkQueueLockIndex(app) != MvkQueueLockIndex(present))
            present = (VkQueue)((uintptr_t)present+1);
        c.queue_sync->fifo_queue = present;
        MvkQueueGuard native = MvkQueueEnter(&c, present);
        assert(native.gate && native.mutex != MvkQueueMutex(&c, app));
        assert(pthread_rwlock_trywrlock(&c.queue_sync->device_gate) == EBUSY);
        pthread_t thread;
        assert(!pthread_create(&thread, nullptr, test_render_thread, &c));
        assert(!pthread_join(thread, nullptr));
        MvkQueueLeave(&native);
        MvkDeviceGuard all = MvkDeviceEnter(&c);
        MvkDeviceLeave(&all);
        MvkQueueSyncDestroy(&c);
    }
    alias = false;
    capacity = 3;
    present = (VkQueue)(uintptr_t)4;
    setenv("MIME_VK_D3D11_FIFO_OVERLAP", "1", 1);
    setenv("MIME_VK_D3D11_EARLY_ACQUIRE", "0", 1);
    assert(MvkQueueSyncInit(&c) && !c.queue_sync->overlap_enabled);
    MvkQueueSyncDestroy(&c);
    setenv("MIME_VK_D3D11_EARLY_ACQUIRE", "1", 1);
    for (int mode = 0; mode < 4; mode++) {
        capacity = mode == 1 ? 2 : 3;
        alias_third = mode == 2;
        reject_third = mode == 3;
        assert(MvkQueueSyncInit(&c) && c.queue_sync->overlap_enabled);
        assert(MvkCreateDeviceWithFifo(&c, gpu, &info, true, &fifo) == VK_SUCCESS && fifo == present);
        c.queue_sync->fifo_queue = fifo;
        assert(requested == (mode ? 2u : 3u));
        assert(c.queue_sync->present_queue == (mode ? VK_NULL_HANDLE : third));
        if (!mode) {
            assert(MvkQueueMutex(&c, third) != MvkQueueMutex(&c, present));
            assert(MvkQueueMutex(&c, third) != MvkQueueMutex(&c, app));
        }
        MvkQueueSyncDestroy(&c);
    }
    puts("DX11 FIFO reservation, wire compatibility and exact-handle queue locks PASS");
    return 0;
}
