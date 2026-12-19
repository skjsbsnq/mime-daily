/* Host check: Vulkan BDA probing falls back when a device cannot create BDA buffers. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../host/vulkan/budget.c"

void mime_log(MimeLogLevel level, const char *fmt, ...) { (void)level; (void)fmt; }
uint64_t mime_now_ns(void) { return 0; }
uint64_t mime_memory_room(void) { return 1ull << 30; }

static int create_buffer_calls, bda_attempts, bda_failures;
static VkMemoryRequirements req = {.memoryTypeBits = 0x5};

static VkResult VKAPI_CALL fake_create_image(VkDevice d, const VkImageCreateInfo *i, const VkAllocationCallbacks *a,
                                             VkImage *out)
{
    (void)d; (void)i; (void)a;
    *out = (VkImage)(uintptr_t)1;
    return VK_SUCCESS;
}
static void VKAPI_CALL fake_destroy_image(VkDevice d, VkImage i, const VkAllocationCallbacks *a)
{ (void)d; (void)i; (void)a; }
static void VKAPI_CALL fake_image_req(VkDevice d, VkImage i, VkMemoryRequirements *r)
{ (void)d; (void)i; *r = (VkMemoryRequirements){.memoryTypeBits = 0x3}; }
static VkResult VKAPI_CALL fake_create_buffer(VkDevice d, const VkBufferCreateInfo *i, const VkAllocationCallbacks *a,
                                              VkBuffer *out)
{
    (void)d; (void)a;
    create_buffer_calls++;
    if (i->usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) {
        bda_attempts++;
        if (bda_failures) {
            *out = VK_NULL_HANDLE;
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
    }
    *out = (VkBuffer)(uintptr_t)2;
    return VK_SUCCESS;
}
static void VKAPI_CALL fake_destroy_buffer(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a)
{ (void)d; (void)b; (void)a; }
static void VKAPI_CALL fake_buffer_req(VkDevice d, VkBuffer b, VkMemoryRequirements *r)
{ (void)d; (void)b; *r = req; }
static void VKAPI_CALL fake_phys_props(VkPhysicalDevice p, VkPhysicalDeviceMemoryProperties *out)
{ (void)p; memset(out, 0, sizeof(*out)); }

int main(void)
{
    VkDeviceCreateInfo info = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    assert(!uses_addresses(nullptr));
    assert(!uses_addresses(&info));
    VkPhysicalDeviceVulkan12Features v12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    info.pNext = &v12;
    assert(!uses_addresses(&info));
    v12.bufferDeviceAddress = VK_TRUE;
    assert(uses_addresses(&info));
    VkPhysicalDeviceBufferDeviceAddressFeatures bda = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES, .bufferDeviceAddress = VK_TRUE};
    info.pNext = &bda;
    assert(uses_addresses(&info));
    VkPhysicalDeviceBufferDeviceAddressFeaturesEXT bda_ext = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_EXT, .bufferDeviceAddress = VK_TRUE};
    info.pNext = &bda_ext;
    assert(uses_addresses(&info));
    info.pNext = nullptr;

    uint32_t types = probe_universal_types((VkDevice)1, false, fake_create_image, fake_destroy_image,
                                           fake_image_req, fake_create_buffer, fake_destroy_buffer,
                                           fake_buffer_req);
    assert(types == 0x1 && bda_attempts == 0 && create_buffer_calls == 1);

    create_buffer_calls = bda_attempts = 0;
    bda_failures = 1;
    types = probe_universal_types((VkDevice)1, true, fake_create_image, fake_destroy_image, fake_image_req,
                                  fake_create_buffer, fake_destroy_buffer, fake_buffer_req);
    assert(types == 0x1 && bda_attempts == 1 && create_buffer_calls == 2);
    bda_failures = 0;
    create_buffer_calls = bda_attempts = 0;
    types = probe_universal_types((VkDevice)1, true, fake_create_image, fake_destroy_image, fake_image_req,
                                  fake_create_buffer, fake_destroy_buffer, fake_buffer_req);
    assert(types == 0x1 && bda_attempts == 1 && create_buffer_calls == 1);

    /* mvk_budget_hook records whether the device enabled buffer device address. */
    MvkConnection c = {};
    c.device = (VkDevice)(uintptr_t)0x1234;
    c.physical_device = (VkPhysicalDevice)(uintptr_t)0x5678;
    c.fn.vkAllocateMemory = (PFN_vkAllocateMemory)(uintptr_t)1;
    c.fn.vkCreateImage = fake_create_image;
    c.fn.vkDestroyImage = fake_destroy_image;
    c.fn.vkGetImageMemoryRequirements = fake_image_req;
    c.fn.vkCreateBuffer = fake_create_buffer;
    c.fn.vkDestroyBuffer = fake_destroy_buffer;
    c.fn.vkGetBufferMemoryRequirements = fake_buffer_req;
    c.fn.vkGetPhysicalDeviceMemoryProperties = fake_phys_props;
    info.pNext = &v12;
    mvk_budget_hook(&c, &info);
    assert(g_devices[0].device == c.device && g_devices[0].addresses);
    mvk_budget_forget(c.device);
    c.fn.vkAllocateMemory = (PFN_vkAllocateMemory)(uintptr_t)1;
    info.pNext = nullptr;
    mvk_budget_hook(&c, &info);
    assert(g_devices[0].device == c.device && !g_devices[0].addresses);
    mvk_budget_forget(c.device);
    puts("b1-vulkan-budget-host: PASS (BDA probe fallback and device feature detection)");
    return 0;
}
