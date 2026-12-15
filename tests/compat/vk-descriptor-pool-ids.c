/*
 * Vulkan regression: descriptor set ids must return to the guest id pool when
 * a descriptor pool is reset, destroyed, or its sets are freed explicitly.
 * EU5 recycles per-frame descriptor pools and otherwise exhausts the host's
 * 64M wire-id table after a few minutes, turning every update malformed.
 */
#include "batch28-check.h"
#include <vulkan/vulkan.h>

int _fltused;

static VkInstance make_instance(void)
{
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                             .pApplicationName = "vk-descriptor-pool-ids",
                             .apiVersion = VK_API_VERSION_1_0};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance instance = VK_NULL_HANDLE;
    EXPECT(vkCreateInstance(&ici, nullptr, &instance), VK_SUCCESS);
    return instance;
}

static VkDevice make_device(VkInstance instance, VkPhysicalDevice *out_physical, uint32_t *out_family)
{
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
    *out_physical = physical;
    *out_family = family;
    return device;
}

static VkDescriptorSetLayout make_layout(VkDevice device)
{
    VkDescriptorSetLayoutBinding binding = {.binding = 0,
                                            .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                            .descriptorCount = 1,
                                            .stageFlags = VK_SHADER_STAGE_VERTEX_BIT};
    VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                          .bindingCount = 1,
                                          .pBindings = &binding};
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    EXPECT(vkCreateDescriptorSetLayout(device, &li, nullptr, &layout), VK_SUCCESS);
    return layout;
}

static VkDescriptorPool make_pool(VkDevice device, uint32_t max_sets)
{
    VkDescriptorPoolSize size = {.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .descriptorCount = max_sets};
    VkDescriptorPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                     .maxSets = max_sets,
                                     .poolSizeCount = 1,
                                     .pPoolSizes = &size};
    VkDescriptorPool pool = VK_NULL_HANDLE;
    EXPECT(vkCreateDescriptorPool(device, &pi, nullptr, &pool), VK_SUCCESS);
    return pool;
}

static void allocate_sets(VkDevice device, VkDescriptorPool pool, VkDescriptorSetLayout layout, uint32_t count,
                          VkDescriptorSet *sets)
{
    VkDescriptorSetLayout layouts[8];
    REQUIRE(count <= 8);
    for (uint32_t i = 0; i < count; ++i)
        layouts[i] = layout;
    VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                      .descriptorPool = pool,
                                      .descriptorSetCount = count,
                                      .pSetLayouts = layouts};
    EXPECT(vkAllocateDescriptorSets(device, &ai, sets), VK_SUCCESS);
    for (uint32_t i = 0; i < count; ++i)
        REQUIRE(sets[i] != VK_NULL_HANDLE);
}

static BOOL same_set(const VkDescriptorSet *a, const VkDescriptorSet *b, uint32_t count)
{
    BOOL used[8] = {0};
    for (uint32_t i = 0; i < count; ++i) {
        BOOL hit = FALSE;
        for (uint32_t k = 0; k < count; ++k)
            if (!used[k] && a[i] == b[k]) {
                used[k] = TRUE;
                hit = TRUE;
                break;
            }
        if (!hit)
            return FALSE;
    }
    return TRUE;
}

void mainCRTStartup(void)
{
    VkInstance instance = make_instance();
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkDevice device = make_device(instance, &physical, &family);
    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(device, family, 0, &queue);
    VkDescriptorSetLayout layout = make_layout(device);
    VkPipelineLayoutCreateInfo pli = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                      .setLayoutCount = 1,
                                      .pSetLayouts = &layout};
    VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
    EXPECT(vkCreatePipelineLayout(device, &pli, nullptr, &pipeline_layout), VK_SUCCESS);

    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                             .size = 256,
                             .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                             .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VkBuffer buffer = VK_NULL_HANDLE;
    EXPECT(vkCreateBuffer(device, &bi, nullptr, &buffer), VK_SUCCESS);
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, buffer, &req);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(physical, &mp);
    uint32_t type = 0;
    while (type < mp.memoryTypeCount && !(req.memoryTypeBits & (1u << type)))
        ++type;
    REQUIRE(type < mp.memoryTypeCount);
    VkMemoryAllocateInfo mi = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                               .allocationSize = req.size,
                               .memoryTypeIndex = type};
    VkDeviceMemory memory = VK_NULL_HANDLE;
    EXPECT(vkAllocateMemory(device, &mi, nullptr, &memory), VK_SUCCESS);
    EXPECT(vkBindBufferMemory(device, buffer, memory, 0), VK_SUCCESS);

    VkCommandPoolCreateInfo cpi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family};
    VkCommandPool cmd_pool = VK_NULL_HANDLE;
    EXPECT(vkCreateCommandPool(device, &cpi, nullptr, &cmd_pool), VK_SUCCESS);
    VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                       .commandPool = cmd_pool,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                       .commandBufferCount = 1};
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    EXPECT(vkAllocateCommandBuffers(device, &cai, &cmd), VK_SUCCESS);

    VkDescriptorBufferInfo dbi = {.buffer = buffer, .offset = 0, .range = 256};
    VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                  .dstBinding = 0,
                                  .descriptorCount = 1,
                                  .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                  .pBufferInfo = &dbi};

    VkDescriptorPool pool = make_pool(device, 8);
    VkDescriptorSet first[4], second[4];
    allocate_sets(device, pool, layout, 4, first);
    write.dstSet = first[0];
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);

    EXPECT(vkResetDescriptorPool(device, pool, 0), VK_SUCCESS);
    allocate_sets(device, pool, layout, 4, second);
    REQUIRE(same_set(first, second, 4));
    message("PASS reset descriptor pool reuses set ids\r\n");

    write.dstSet = second[0];
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    EXPECT(vkBeginCommandBuffer(cmd, &begin), VK_SUCCESS);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout, 0, 1, &second[0], 0, nullptr);
    EXPECT(vkEndCommandBuffer(cmd), VK_SUCCESS);
    EXPECT(vkDeviceWaitIdle(device), VK_SUCCESS);
    message("PASS reused descriptor set updates and binds\r\n");

    VkDescriptorSet freed[2], refreed[2];
    allocate_sets(device, pool, layout, 2, freed);
    EXPECT(vkFreeDescriptorSets(device, pool, 2, freed), VK_SUCCESS);
    allocate_sets(device, pool, layout, 2, refreed);
    REQUIRE(same_set(freed, refreed, 2));
    message("PASS explicit free returns set ids\r\n");
    EXPECT(vkResetDescriptorPool(device, pool, 0), VK_SUCCESS);

    VkDescriptorSet destroyed[2], recreated[2];
    VkDescriptorPool pool2 = make_pool(device, 2);
    allocate_sets(device, pool2, layout, 2, destroyed);
    uint64_t freed_ids[3] = {(uint64_t)(uintptr_t)destroyed[0], (uint64_t)(uintptr_t)destroyed[1],
                             (uint64_t)(uintptr_t)pool2};
    vkDestroyDescriptorPool(device, pool2, nullptr);
    VkDescriptorPool pool3 = make_pool(device, 2);
    allocate_sets(device, pool3, layout, 2, recreated);
    uint64_t r0 = (uint64_t)(uintptr_t)recreated[0], r1 = (uint64_t)(uintptr_t)recreated[1];
    BOOL hit0 = r0 == freed_ids[0] || r0 == freed_ids[1] || r0 == freed_ids[2];
    BOOL hit1 = r1 == freed_ids[0] || r1 == freed_ids[1] || r1 == freed_ids[2];
    REQUIRE(hit0 && hit1 && r0 != r1);
    message("PASS destroyed descriptor pool returns set ids\r\n");

    vkDestroyDescriptorPool(device, pool3, nullptr);
    vkDestroyDescriptorPool(device, pool, nullptr);
    vkDestroyCommandPool(device, cmd_pool, nullptr);
    vkDestroyBuffer(device, buffer, nullptr);
    vkFreeMemory(device, memory, nullptr);
    vkDestroyPipelineLayout(device, pipeline_layout, nullptr);
    vkDestroyDescriptorSetLayout(device, layout, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    message("REGRESSION PASS vk-descriptor-pool-ids\r\n");
    ExitProcess(0);
}
