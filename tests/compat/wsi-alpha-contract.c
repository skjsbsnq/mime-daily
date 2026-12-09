/* Real guest Vulkan WSI contract. Native alpha selection is checked in the
 * host audit log; successful Present is not claimed as a display observation. */
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_win32.h>
int _fltused;
static void check(BOOL ok, const char *message)
{
    DWORD n; HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &n, 0);
    WriteFile(out, message, lstrlenA(message), &n, 0); WriteFile(out, "\r\n", 2, &n, 0);
    if (!ok) ExitProcess(1);
}
static DWORD WINAPI watchdog(void *unused) { Sleep(20000); check(FALSE, "WSI alpha watchdog"); return 0; }
void mainCRTStartup(void)
{
    CreateThread(0, 0, watchdog, 0, 0, 0); SetProcessDPIAware();
    HINSTANCE module = GetModuleHandleW(0);
    WNDCLASSW wc = {.lpfnWndProc = DefWindowProcW, .hInstance = module, .lpszClassName = L"MimeWsiAlphaContract"};
    RegisterClassW(&wc);
    HWND window = CreateWindowExW(0, wc.lpszClassName, L"Mime alpha contract", WS_POPUP | WS_VISIBLE,
                                  80, 80, 320, 240, 0, 0, module, 0);
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_2};
    const char *ie[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
                                .enabledExtensionCount = 2, .ppEnabledExtensionNames = ie};
    VkInstance instance; check(vkCreateInstance(&ici, 0, &instance) == VK_SUCCESS, "Vulkan instance");
    VkWin32SurfaceCreateInfoKHR sci = {.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
                                      .hinstance = module, .hwnd = window};
    VkSurfaceKHR surface; check(vkCreateWin32SurfaceKHR(instance, &sci, 0, &surface) == VK_SUCCESS, "Win32 WSI surface");
    uint32_t n = 1; VkPhysicalDevice physical;
    check(vkEnumeratePhysicalDevices(instance, &n, &physical) >= VK_SUCCESS && n, "physical device");
    VkQueueFamilyProperties families[16]; n = 16; vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, families);
    uint32_t family = 0; while (family < n && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) family++;
    check(family < n, "graphics queue"); float priority = 1;
    VkDeviceQueueCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family,
                                  .queueCount = 1, .pQueuePriorities = &priority};
    const char *de[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
                             .pQueueCreateInfos = &qi, .enabledExtensionCount = 1, .ppEnabledExtensionNames = de};
    VkDevice device; check(vkCreateDevice(physical, &di, 0, &device) == VK_SUCCESS, "Vulkan device");
    VkQueue queue; vkGetDeviceQueue(device, family, 0, &queue);
    VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family};
    VkCommandPool pool; check(vkCreateCommandPool(device, &pi, 0, &pool) == VK_SUCCESS, "command pool");
    VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cmd; check(vkAllocateCommandBuffers(device, &ai, &cmd) == VK_SUCCESS, "command buffer");
    VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore acquired, ready;
    check(vkCreateSemaphore(device, &si, 0, &acquired) == VK_SUCCESS &&
          vkCreateSemaphore(device, &si, 0, &ready) == VK_SUCCESS, "WSI binary semaphores");
    for (unsigned phase = 0; phase < 3; phase++) {
        VkSurfaceCapabilitiesKHR caps; vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps);
        VkSwapchainCreateInfoKHR ci = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = surface,
            .minImageCount = 3, .imageFormat = VK_FORMAT_B8G8R8A8_UNORM, .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
            .imageExtent = {320, 240}, .imageArrayLayers = 1, .imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE, .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
            .compositeAlpha = phase == 1 ? VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR : VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
            .presentMode = VK_PRESENT_MODE_IMMEDIATE_KHR, .clipped = VK_TRUE};
        check(caps.supportedCompositeAlpha & ci.compositeAlpha, "requested alpha supported");
        VkSwapchainKHR chain; check(vkCreateSwapchainKHR(device, &ci, 0, &chain) == VK_SUCCESS, "alpha-mode swapchain");
        VkImage images[8]; n = 8; vkGetSwapchainImagesKHR(device, chain, &n, images);
        for (unsigned frame = 0; frame < 30; frame++) {
            uint32_t index;
            check(vkAcquireNextImageKHR(device, chain, UINT64_MAX, acquired, 0, &index) == VK_SUCCESS, "acquire");
            vkResetCommandBuffer(cmd, 0);
            VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            vkBeginCommandBuffer(cmd, &begin);
            VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkImageMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = images[index], .subresourceRange = range};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 0, 0, 0, 0, 1, &barrier);
            VkClearColorValue color = {{0.1f, 0.2f, 0.3f, 0.5f}};
            vkCmdClearColorImage(cmd, images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; barrier.dstAccessMask = 0;
            barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                 0, 0, 0, 0, 0, 1, &barrier);
            vkEndCommandBuffer(cmd);
            VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
            VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1,
                .pWaitSemaphores = &acquired, .pWaitDstStageMask = &stage, .commandBufferCount = 1,
                .pCommandBuffers = &cmd, .signalSemaphoreCount = 1, .pSignalSemaphores = &ready};
            check(vkQueueSubmit(queue, 1, &submit, 0) == VK_SUCCESS, "submit");
            VkPresentInfoKHR present = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1,
                .pWaitSemaphores = &ready, .swapchainCount = 1, .pSwapchains = &chain, .pImageIndices = &index};
            check(vkQueuePresentKHR(queue, &present) == VK_SUCCESS, "present");
            check(vkQueueWaitIdle(queue) == VK_SUCCESS, "queue drains");
        }
        vkDestroySwapchainKHR(device, chain, 0);
    }
    vkDeviceWaitIdle(device); vkDestroySemaphore(device, acquired, 0); vkDestroySemaphore(device, ready, 0);
    vkDestroyCommandPool(device, pool, 0); vkDestroyDevice(device, 0);
    vkDestroySurfaceKHR(instance, surface, 0); vkDestroyInstance(instance, 0); DestroyWindow(window);
    check(TRUE, "REGRESSION PASS wsi-alpha-contract"); ExitProcess(0);
}
