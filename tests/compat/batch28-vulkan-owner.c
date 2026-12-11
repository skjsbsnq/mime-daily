/* Neither graphics DLL is an import. Each startup order runs in a fresh process. */
#include "batch28-check.h"
#include <mime/dxgi_mime.h>
#include <vulkan/vulkan.h>

int _fltused;
static WCHAR vk_path[MAX_PATH], dxgi_path[MAX_PATH];

static void system_path(WCHAR *path, const WCHAR *suffix)
{
#ifdef __i386__
    UINT n = GetSystemWow64DirectoryW(path, MAX_PATH);
#else
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
#endif
    REQUIRE(n && n < MAX_PATH && n + lstrlenW(suffix) < MAX_PATH);
    lstrcpyW(path + n, suffix);
}

static HMODULE load_exact(const WCHAR *path)
{
    HMODULE module = LoadLibraryW(path);
    REQUIRE(module);
    WCHAR loaded[MAX_PATH];
    DWORD n = GetModuleFileNameW(module, loaded, MAX_PATH);
    REQUIRE(n && n < MAX_PATH && !lstrcmpiW(path, loaded));
    return module;
}

typedef struct {
    HMODULE module;
    PFN_vkGetInstanceProcAddr resolver;
    VkInstance instance;
    BOOL eligible;
    VkPhysicalDeviceProperties preferred;
} Application;

static int rank(VkPhysicalDeviceType type)
{
    if (type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) return 0;
    if (type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) return 1;
    return 2;
}

static void open_application(Application *app)
{
    app->module = load_exact(vk_path);
    app->resolver = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(app->module, "vkGetInstanceProcAddr");
    REQUIRE(app->resolver);
    PFN_vkEnumerateInstanceVersion version = (void *)app->resolver(nullptr, "vkEnumerateInstanceVersion");
    PFN_vkCreateInstance create = (void *)app->resolver(nullptr, "vkCreateInstance");
    REQUIRE(version && create);
    uint32_t api;
    VkResult result = version(&api);
    if (result == VK_ERROR_INITIALIZATION_FAILED) {
        message("System Vulkan version probe returned VK_ERROR_INITIALIZATION_FAILED.\r\n");
        return;
    }
    EXPECT(result, VK_SUCCESS);
    VkApplicationInfo application = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_0};
    VkInstanceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &application};
    result = create(&info, nullptr, &app->instance);
    EXPECT(result, VK_SUCCESS);
    PFN_vkEnumeratePhysicalDevices enumerate = (void *)app->resolver(app->instance, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties properties = (void *)app->resolver(app->instance, "vkGetPhysicalDeviceProperties");
    REQUIRE(enumerate && properties);
    VkPhysicalDevice physical[8];
    uint32_t n = RTL_NUMBER_OF(physical);
    result = enumerate(app->instance, &n, physical);
    REQUIRE(result == VK_SUCCESS || result == VK_INCOMPLETE);
    REQUIRE(n <= RTL_NUMBER_OF(physical));
    for (uint32_t i = 0; i < n; ++i) {
        VkPhysicalDeviceProperties p;
        properties(physical[i], &p);
        if (api >= VK_API_VERSION_1_3 && p.apiVersion >= VK_API_VERSION_1_3 && p.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU &&
            (!app->eligible || rank(p.deviceType) < rank(app->preferred.deviceType))) {
            app->preferred = p;
            app->eligible = TRUE;
        }
    }
}

static void release_application_module(Application *app)
{
    REQUIRE(FreeLibrary(app->module));
    if (app->instance)
        REQUIRE(GetModuleHandleW(vk_path) == app->module);
}

typedef struct {
    HMODULE module;
    DXGI_ADAPTER_DESC1 desc;
    IMimeDXGIAdapter *adapter;
    MIME_DXGI_VULKAN vk;
} Dxgi;

static void open_dxgi(Dxgi *dx)
{
    dx->module = load_exact(dxgi_path);
    HRESULT (WINAPI *create)(REFIID, void **) = (void *)GetProcAddress(dx->module, "CreateDXGIFactory1");
    REQUIRE(create);
    IDXGIFactory6 *factory = nullptr;
    EXPECT(create(&IID_IDXGIFactory6, (void **)&factory), S_OK);
    IDXGIAdapter1 *adapter = nullptr;
    EXPECT(factory->lpVtbl->EnumAdapterByGpuPreference(factory, 0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                       &IID_IDXGIAdapter1, (void **)&adapter), S_OK);
    EXPECT(adapter->lpVtbl->GetDesc1(adapter, &dx->desc), S_OK);
    EXPECT(adapter->lpVtbl->QueryInterface(adapter, &IID_IMimeDXGIAdapter, (void **)&dx->adapter), S_OK);
    EXPECT(dx->adapter->lpVtbl->GetVulkan(dx->adapter, &dx->vk), S_OK);
    adapter->lpVtbl->Release(adapter);
    factory->lpVtbl->Release(factory);
}

static void shared_lifetime(Dxgi *dx)
{
    PFN_vkGetInstanceProcAddr resolve = dx->vk.GetInstanceProcAddr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties families =
        (void *)resolve(dx->vk.Instance, "vkGetPhysicalDeviceQueueFamilyProperties");
    REQUIRE(families);
    uint32_t n = 0;
    families(dx->vk.PhysicalDevice, &n, nullptr);
    REQUIRE(n && n < 65536);
    VkQueueFamilyProperties *list = HeapAlloc(GetProcessHeap(), 0, n * sizeof(*list));
    REQUIRE(list);
    families(dx->vk.PhysicalDevice, &n, list);
    uint32_t family = 0;
    while (family < n && !(list[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
        ++family;
    REQUIRE(family < n);
    HeapFree(GetProcessHeap(), 0, list);
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family,
                                     .queueCount = 1, .pQueuePriorities = &priority};
    VkDeviceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
                               .pQueueCreateInfos = &queue};
    const UINT profile = 0x2855;
    for (UINT cycle = 0; cycle < 2; ++cycle) {
        MIME_DXGI_SHARED_VK *owner = nullptr, *borrower = nullptr;
        EXPECT(dx->adapter->lpVtbl->AcquireSharedVulkan(dx->adapter, nullptr, nullptr, 0, &owner), S_FALSE);
        EXPECT(dx->adapter->lpVtbl->AcquireSharedVulkan(dx->adapter, &info, &profile, sizeof(profile), &owner), S_OK);
        REQUIRE(owner && owner->Device && owner->QueueCount == 1 && owner->Queues[0]);
        EXPECT(dx->adapter->lpVtbl->AcquireSharedVulkan(dx->adapter, nullptr, nullptr, 0, &borrower), S_OK);
        REQUIRE(borrower == owner);
        dx->adapter->lpVtbl->ReleaseSharedVulkan(dx->adapter, owner);
        PFN_vkGetDeviceProcAddr device_proc = borrower->GetDeviceProcAddr;
        REQUIRE(device_proc);
        PFN_vkQueueWaitIdle idle = (void *)device_proc(borrower->Device, "vkQueueWaitIdle");
        REQUIRE(idle);
        EXPECT(idle(borrower->Queues[0]), VK_SUCCESS);
        dx->adapter->lpVtbl->ReleaseSharedVulkan(dx->adapter, borrower);
        owner = nullptr;
        EXPECT(dx->adapter->lpVtbl->AcquireSharedVulkan(dx->adapter, nullptr, nullptr, 0, &owner), S_FALSE);
    }
}

static void lifetime(BOOL icd_first)
{
    Application app = {};
    Dxgi dx = {};
    REQUIRE(!GetModuleHandleW(vk_path) && !GetModuleHandleW(dxgi_path));
    WCHAR local[MAX_PATH];
    DWORD length = GetModuleFileNameW(nullptr, local, MAX_PATH);
    REQUIRE(length && length < MAX_PATH);
    WCHAR *filename = wcsrchr(local, L'\\');
    REQUIRE(filename && (SIZE_T)(filename - local) + RTL_NUMBER_OF(L"\\vulkan-1.dll") <= MAX_PATH);
    lstrcpyW(filename, L"\\vulkan-1.dll");
    HMODULE shadow = load_exact(local);
    REQUIRE(GetProcAddress(shadow, "Batch28ApplicationLoader") && !GetProcAddress(shadow, "vkGetInstanceProcAddr"));
    REQUIRE(GetModuleHandleW(L"vulkan-1.dll") == shadow && !GetModuleHandleW(vk_path));
    if (icd_first) {
        message("System Vulkan first.\r\n");
        open_application(&app);
        release_application_module(&app);
        open_dxgi(&dx);
    } else {
        message("DXGI first.\r\n");
        open_dxgi(&dx);
        if (dx.vk.Instance)
            REQUIRE(GetModuleHandleW(vk_path));
        open_application(&app);
        release_application_module(&app);
    }
    PFN_vkDestroyInstance destroy = nullptr;
    if (app.instance) {
        destroy = (void *)app.resolver(app.instance, "vkDestroyInstance");
        REQUIRE(destroy);
    }
    if (app.eligible) {
        REQUIRE(dx.vk.Instance && dx.vk.Instance != app.instance && dx.vk.PhysicalDevice);
        REQUIRE(dx.vk.GetInstanceProcAddr == (void *)app.resolver);
        PFN_vkGetPhysicalDeviceProperties properties = (void *)app.resolver(dx.vk.Instance, "vkGetPhysicalDeviceProperties");
        REQUIRE(properties);
        VkPhysicalDeviceProperties selected;
        properties(dx.vk.PhysicalDevice, &selected);
        REQUIRE(selected.deviceID == app.preferred.deviceID && selected.vendorID == app.preferred.vendorID &&
                selected.deviceType == app.preferred.deviceType);
        destroy(app.instance, nullptr);
        shared_lifetime(&dx);
        void *instance = dx.vk.Instance;
        HMODULE owner = dx.module;
        dx.adapter->lpVtbl->Release(dx.adapter);
        REQUIRE(FreeLibrary(owner));
        REQUIRE(GetModuleHandleW(dxgi_path) == owner);
        open_dxgi(&dx);
        REQUIRE(dx.vk.Instance == instance && dx.vk.GetInstanceProcAddr == (void *)app.resolver);
        shared_lifetime(&dx);
        message("Preferred GPU, system resolver and shared-device last release verified.\r\n");
    } else {
        REQUIRE(!dx.vk.Instance && !dx.vk.PhysicalDevice && !dx.vk.GetInstanceProcAddr);
        REQUIRE(dx.desc.VendorId == 0x1414 && dx.desc.DeviceId == 0x8c);
        if (destroy)
            destroy(app.instance, nullptr);
        message("FALLBACK Microsoft Basic Render Driver. System Vulkan provided no eligible GPU.\r\n");
    }
    dx.adapter->lpVtbl->Release(dx.adapter);
    REQUIRE(FreeLibrary(dx.module));
    REQUIRE(FreeLibrary(shadow));
}

void mainCRTStartup(void)
{
    system_path(vk_path, L"\\vulkan-1.dll");
    system_path(dxgi_path, L"\\dxgi.dll");
    WCHAR child_cmd[] = L"batch28-vulkan-owner icd-first";
    BOOL child = !lstrcmpW(GetCommandLineW(), child_cmd);
    lifetime(child);
    if (!child) {
        WCHAR exe[MAX_PATH];
        DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        REQUIRE(n && n < MAX_PATH);
        STARTUPINFOW startup = {.cb = sizeof(startup)};
        PROCESS_INFORMATION process;
        REQUIRE(CreateProcessW(exe, child_cmd, nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &process));
        REQUIRE(WaitForSingleObject(process.hProcess, 45000) == WAIT_OBJECT_0);
        DWORD code;
        REQUIRE(GetExitCodeProcess(process.hProcess, &code) && code == 0);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        message("REGRESSION PASS batch28-vulkan-owner\r\n");
    }
    ExitProcess(0);
}
