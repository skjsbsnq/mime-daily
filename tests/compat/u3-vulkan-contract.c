/*
 * U3 Vulkan regression: proc lookup (sorted table plus local MVK/D12 custom
 * procs), buffer allocation/mapping, command recording and repeated
 * queue submit/fence waits exercising the wire encoder and GPU kick.
 */
#include "batch28-check.h"
#include <vulkan/vulkan.h>

int _fltused;

static BOOL ptr_matches(PFN_vkVoidFunction a, PFN_vkVoidFunction b) { return a && b && a == b; }

static void check_procs(VkInstance instance, VkDevice device)
{
    static const char *const names[] = {
        "vkGetInstanceProcAddr", "vkGetDeviceProcAddr", "vkCreateDevice", "vkDestroyDevice",
        "vkGetPhysicalDeviceProperties", "vkGetPhysicalDeviceMemoryProperties", "vkCmdCopyBuffer",
        "vkQueueSubmit", "vkQueueSubmit2", "vkWaitForFences", "vkQueueWaitIdle", "vkCreateBuffer",
        "vkAllocateMemory", "vkMapMemory", "vkCmdBeginRenderUpdate" /* deliberately bogus below */
    };
    for (UINT i = 0; i < RTL_NUMBER_OF(names) - 1; ++i) {
        PFN_vkVoidFunction a = vkGetInstanceProcAddr(instance, names[i]);
        PFN_vkVoidFunction b = vkGetInstanceProcAddr(instance, names[i]);
        PFN_vkVoidFunction c = vkGetDeviceProcAddr(device, names[i]);
        REQUIRE(a && b && c);
        REQUIRE(a == b && c == a);
    }
    REQUIRE(vkGetInstanceProcAddr(instance, "vkCmdBeginRenderUpdate") == nullptr);
    REQUIRE(vkGetInstanceProcAddr(instance, nullptr) == nullptr);
    REQUIRE(vkGetDeviceProcAddr(device, nullptr) == nullptr);
    REQUIRE(vkGetInstanceProcAddr(nullptr, "vkCreateInstance") != nullptr);
    REQUIRE(vkGetInstanceProcAddr(nullptr, "vkCreateDevice") == nullptr);

    static const char *const custom[] = {
        "vkMxShareExportMemory", "vkMxShareImportMemory", "vkMxShareExportSemaphore",
        "vkMxShareImportSemaphore", "vkMxCreateD12GraphicsPipeline", "vkMxCreateD12ComputePipeline",
        "vkMimeD3D11WaitPresentSerial", "vkMimeD3D12ReserveSubmitSlot", "vkMimeD3D12ReleaseSubmitSlot",
        "vkMimeD3D12SubmitStatus", "vkMimeD3D12QueueSubmit2", "vkMimeD3D12WaitSemaphores",
        "vkMimeD3D12QueuePresent",
    };
    for (UINT i = 0; i < RTL_NUMBER_OF(custom); ++i) {
        PFN_vkVoidFunction a = vkGetInstanceProcAddr(instance, custom[i]);
        PFN_vkVoidFunction b = vkGetDeviceProcAddr(device, custom[i]);
        REQUIRE(a && b && a == b);
    }
    (void)ptr_matches;
}

static void test_buffers_and_submit(VkPhysicalDevice physical, VkDevice device, VkQueue queue, uint32_t family)
{
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(physical, &mp);
    VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                  .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                  .queueFamilyIndex = family};
    VkCommandPool pool = VK_NULL_HANDLE;
    EXPECT(vkCreateCommandPool(device, &pi, nullptr, &pool), VK_SUCCESS);
    VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                      .commandPool = pool,
                                      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                      .commandBufferCount = 1};
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    EXPECT(vkAllocateCommandBuffers(device, &ai, &cmd), VK_SUCCESS);
    VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    EXPECT(vkCreateFence(device, &fi, nullptr, &fence), VK_SUCCESS);

    enum { bytes = 4096 };
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                             .size = bytes,
                             .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                             .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VkBuffer src = VK_NULL_HANDLE, dst = VK_NULL_HANDLE;
    EXPECT(vkCreateBuffer(device, &bi, nullptr, &src), VK_SUCCESS);
    EXPECT(vkCreateBuffer(device, &bi, nullptr, &dst), VK_SUCCESS);
    VkMemoryRequirements sr, dr;
    vkGetBufferMemoryRequirements(device, src, &sr);
    vkGetBufferMemoryRequirements(device, dst, &dr);
    REQUIRE(sr.memoryTypeBits && dr.memoryTypeBits);
    UINT type = 0;
    for (; type < mp.memoryTypeCount; ++type) {
        VkMemoryPropertyFlags f = mp.memoryTypes[type].propertyFlags;
        if ((sr.memoryTypeBits & (1u << type)) && (dr.memoryTypeBits & (1u << type)) &&
            (f & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
                (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
            break;
    }
    REQUIRE(type < mp.memoryTypeCount);
    VkMemoryAllocateInfo mi = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                               .allocationSize = sr.size,
                               .memoryTypeIndex = type};
    VkDeviceMemory sm = VK_NULL_HANDLE, dm = VK_NULL_HANDLE;
    EXPECT(vkAllocateMemory(device, &mi, nullptr, &sm), VK_SUCCESS);
    mi.allocationSize = dr.size;
    EXPECT(vkAllocateMemory(device, &mi, nullptr, &dm), VK_SUCCESS);
    EXPECT(vkBindBufferMemory(device, src, sm, 0), VK_SUCCESS);
    EXPECT(vkBindBufferMemory(device, dst, dm, 0), VK_SUCCESS);

    for (UINT iter = 0; iter < 32; ++iter) {
        void *p = nullptr;
        EXPECT(vkMapMemory(device, sm, 0, bytes, 0, &p), VK_SUCCESS);
        REQUIRE(p != nullptr);
        UINT *w = (UINT *)p;
        for (UINT i = 0; i < bytes / 4; ++i)
            w[i] = (iter << 16) ^ (i * 0x9e3779b9u + 0x12345678u);
        vkUnmapMemory(device, sm);

        vkResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                          .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        EXPECT(vkBeginCommandBuffer(cmd, &begin), VK_SUCCESS);
        VkBufferCopy copy = {.srcOffset = 0, .dstOffset = 0, .size = bytes};
        vkCmdCopyBuffer(cmd, src, dst, 1, &copy);
        EXPECT(vkEndCommandBuffer(cmd), VK_SUCCESS);

        EXPECT(vkResetFences(device, 1, &fence), VK_SUCCESS);
        VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                           .commandBufferCount = 1,
                           .pCommandBuffers = &cmd};
        if (iter & 1) {
            EXPECT(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE), VK_SUCCESS);
            EXPECT(vkQueueWaitIdle(queue), VK_SUCCESS);
        } else {
            EXPECT(vkQueueSubmit(queue, 1, &si, fence), VK_SUCCESS);
            EXPECT(vkWaitForFences(device, 1, &fence, VK_TRUE, 10000000000ull), VK_SUCCESS);
        }

        void *q = nullptr;
        EXPECT(vkMapMemory(device, dm, 0, bytes, 0, &q), VK_SUCCESS);
        REQUIRE(q != nullptr);
        const UINT *r = (const UINT *)q;
        for (UINT i = 0; i < bytes / 4; ++i) {
            UINT want = (iter << 16) ^ (i * 0x9e3779b9u + 0x12345678u);
            REQUIRE(r[i] == want);
        }
        vkUnmapMemory(device, dm);
    }

    EXPECT(vkDeviceWaitIdle(device), VK_SUCCESS);
    vkDestroyFence(device, fence, nullptr);
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyBuffer(device, dst, nullptr);
    vkDestroyBuffer(device, src, nullptr);
    vkFreeMemory(device, dm, nullptr);
    vkFreeMemory(device, sm, nullptr);
}

void mainCRTStartup(void)
{
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                             .pApplicationName = "u3-vulkan-contract",
                             .apiVersion = VK_API_VERSION_1_0};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance instance = VK_NULL_HANDLE;
    EXPECT(vkCreateInstance(&ici, nullptr, &instance), VK_SUCCESS);
    uint32_t count = 8;
    VkPhysicalDevice physicals[8];
    VkResult r = vkEnumeratePhysicalDevices(instance, &count, physicals);
    REQUIRE((r == VK_SUCCESS || r == VK_INCOMPLETE) && count > 0 && count <= 8);
    VkPhysicalDevice physical = physicals[0];
    VkQueueFamilyProperties families[16];
    uint32_t nfam = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &nfam, families);
    REQUIRE(nfam > 0 && nfam <= 16);
    uint32_t family = 0;
    while (family < nfam && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
        ++family;
    REQUIRE(family < nfam);
    float priority = 1.0f;
    VkDeviceQueueCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                  .queueFamilyIndex = family,
                                  .queueCount = 1,
                                  .pQueuePriorities = &priority};
    VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                             .queueCreateInfoCount = 1,
                             .pQueueCreateInfos = &qi};
    VkDevice device = VK_NULL_HANDLE;
    EXPECT(vkCreateDevice(physical, &di, nullptr, &device), VK_SUCCESS);
    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(device, family, 0, &queue);
    REQUIRE(queue != VK_NULL_HANDLE);
    check_procs(instance, device);
    message("PASS u3-vulkan proc lookup\r\n");
    test_buffers_and_submit(physical, device, queue, family);
    message("PASS u3-vulkan buffer copy/submit/fence loop\r\n");
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    message("REGRESSION PASS u3-vulkan-contract\r\n");
    ExitProcess(0);
}
