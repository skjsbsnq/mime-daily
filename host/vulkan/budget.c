#include "mvk_host.h"

#include <stdlib.h>
#include <string.h>

#define MAX_DEVICES 256
#define MARGIN_MIN (768ull << 20)
#define WARN_INTERVAL_NS 1000000000ull
#define BUDGET_CACHE_NS 50000000ull /* 50 ms conservative headroom cache */

typedef struct BudgetDevice {
    VkDevice device;
    VkPhysicalDevice physical;
    PFN_vkAllocateMemory allocate;
    VkPhysicalDeviceMemoryProperties memory;
    PFN_vkCreateImage create_image;
    PFN_vkDestroyImage destroy_image;
    PFN_vkGetImageMemoryRequirements image_requirements;
    PFN_vkCreateBuffer create_buffer;
    PFN_vkDestroyBuffer destroy_buffer;
    PFN_vkGetBufferMemoryRequirements buffer_requirements;
    bool budgets; /* the device reports VK_EXT_memory_budget. */
    bool pageable; /* the driver can move generic device-local allocations. */
    bool addresses; /* the device enables buffer device address. */
    bool universal_probed;
    uint32_t universal_bits; /* memory types every common image and buffer takes, lazily probed on first need. */
    bool cached_valid;
    uint64_t cached_ns;
    VkDeviceSize cached_room[VK_MAX_MEMORY_HEAPS];
} BudgetDevice;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static BudgetDevice g_devices[MAX_DEVICES];
/* bytes of video memory given system memory since the last warning, and in all. */
static VkDeviceSize g_spilled_recent, g_spilled;
static uint64_t g_spill_warned;
static PFN_vkGetPhysicalDeviceMemoryProperties2 g_properties2;
static PFN_vkEnumerateDeviceExtensionProperties g_extensions;
/* bytes being allocated on each heap, which the driver does not count yet. */
static VkDeviceSize g_pending[VK_MAX_MEMORY_HEAPS];
static uint64_t g_warned;

/*
 * the room the desktop and the driver keep on a heap of size bytes: 10% or 768 MiB. the driver takes what it needs
 * for a process's command streams and shaders from there, and with less a game that fills its budget sees the gpu
 * fault on command memory the driver could not get.
 */
static VkDeviceSize margin_of(VkDeviceSize size) { return MIME_MAX(size / 10, MARGIN_MIN); }

static bool has_budget_extension(VkPhysicalDevice physical)
{
    uint32_t count = 0;
    if (!g_extensions || g_extensions(physical, nullptr, &count, nullptr) < 0 || !count)
        return false;
    VkExtensionProperties *list = calloc(count, sizeof(*list));
    bool found = false;
    if (list && g_extensions(physical, nullptr, &count, list) >= 0)
        for (uint32_t i = 0; i < count && !found; i++)
            found = !strcmp(list[i].extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    free(list);
    return found;
}

/* under g_lock. */
static BudgetDevice *find_device(VkDevice device)
{
    for (int i = 0; i < MAX_DEVICES; i++)
        if (g_devices[i].device == device)
            return &g_devices[i];
    return nullptr;
}

/* what the driver says the process may still take from each heap, the margin left out. */
static bool read_room(VkPhysicalDevice physical, const VkPhysicalDeviceMemoryProperties *memory,
                      VkDeviceSize room[VK_MAX_MEMORY_HEAPS])
{
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &budget};
    if (!g_properties2)
        return false;
    g_properties2(physical, &props);
    for (uint32_t i = 0; i < memory->memoryHeapCount; i++) {
        VkDeviceSize size = memory->memoryHeaps[i].size, limit = budget.heapBudget[i] ? budget.heapBudget[i] : size;
        limit = limit > margin_of(size) ? limit - margin_of(size) : 0;
        room[i] = limit > budget.heapUsage[i] ? limit - budget.heapUsage[i] : 0;
    }
    return true;
}

static bool imports(const VkMemoryAllocateInfo *info)
{
    for (const VkBaseInStructure *s = info->pNext; s; s = s->pNext)
        if (s->sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT ||
            s->sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR ||
            s->sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR ||
            s->sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_NV)
            return true;
    return false;
}

/* takes size bytes of heap if they fit, to be given back by release once the driver has them. */
static bool reserve(BudgetDevice *d, uint32_t heap, VkDeviceSize size)
{
    bool fits;
    if (d->budgets) {
        uint64_t now = mime_now_ns();
        if (d->cached_valid && now - d->cached_ns < BUDGET_CACHE_NS && size <= d->cached_room[heap]) {
            d->cached_room[heap] -= size;
            g_pending[heap] += size;
            return true;
        }
        VkDeviceSize room[VK_MAX_MEMORY_HEAPS];
        if (read_room(d->physical, &d->memory, room)) {
            for (uint32_t i = 0; i < d->memory.memoryHeapCount; i++)
                d->cached_room[i] = room[i] > g_pending[i] ? room[i] - g_pending[i] : 0;
            d->cached_ns = now;
            d->cached_valid = true;
            fits = size <= d->cached_room[heap];
            if (fits) {
                d->cached_room[heap] -= size;
                g_pending[heap] += size;
            }
            return fits;
        }
    }
    fits = size <= d->memory.memoryHeaps[heap].size - MIME_MIN(margin_of(d->memory.memoryHeaps[heap].size),
                                                                d->memory.memoryHeaps[heap].size);
    if (fits)
        g_pending[heap] += size;
    return fits;
}

/* under g_lock. */
static void warn_refused(const BudgetDevice *d, uint32_t heap, VkDeviceSize size)
{
    uint64_t now = mime_now_ns();
    if (now - g_warned > WARN_INTERVAL_NS) {
        g_warned = now;
        mime_warn("vulkan: %llu KiB more on heap %u would leave the desktop less than %llu MiB of video memory, and "
                  "system memory has no room for it, refused",
                  (unsigned long long)(size >> 10), heap,
                  (unsigned long long)(margin_of(d->memory.memoryHeaps[heap].size) >> 20));
    }
}

/* A memory type substitution must be compatible with the actual resource. */
static uint32_t movable_types(const BudgetDevice *d, const VkMemoryAllocateInfo *info, uint32_t bits, bool have_bits, bool *generic)
{
    for (const VkBaseInStructure *s = info->pNext; s; s = s->pNext) {
        switch (s->sType) {
        case VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO: {
            const VkMemoryDedicatedAllocateInfo *dedicated = (const void *)s;
            VkMemoryRequirements req;
            if (dedicated->image && d->image_requirements)
                d->image_requirements(d->device, dedicated->image, &req);
            else if (dedicated->buffer && d->buffer_requirements)
                d->buffer_requirements(d->device, dedicated->buffer, &req);
            else {
                if (generic)
                    *generic = false;
                return 0;
            }
            bits = have_bits ? bits & req.memoryTypeBits : req.memoryTypeBits;
            have_bits = true;
            break;
        }
        case VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT:
            break;
        default:
            /* Imports, exports, capture/replay and unknown extensions keep their advertised memory type. */
            if (generic)
                *generic = false;
            return 0;
        }
    }
    if (generic)
        *generic = !have_bits;
    return bits;
}

static uint32_t probe_universal_types(VkDevice device, bool addresses, PFN_vkCreateImage create_image,
                                      PFN_vkDestroyImage destroy_image, PFN_vkGetImageMemoryRequirements image_req,
                                      PFN_vkCreateBuffer create_buffer, PFN_vkDestroyBuffer destroy_buffer,
                                      PFN_vkGetBufferMemoryRequirements buffer_req)
{
    if (!create_image || !destroy_image || !image_req || !create_buffer || !destroy_buffer || !buffer_req)
        return 0;
    static const struct {
        VkFormat format;
        VkImageUsageFlags usage;
        VkSampleCountFlagBits samples;
    } images[] = {
        {VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                       VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SAMPLE_COUNT_1_BIT},
        {VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
         VK_SAMPLE_COUNT_1_BIT},
        {VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
         VK_SAMPLE_COUNT_1_BIT},
        {VK_FORMAT_D24_UNORM_S8_UINT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_SAMPLE_COUNT_1_BIT},
        {VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_SAMPLE_COUNT_4_BIT},
        {VK_FORMAT_BC7_UNORM_BLOCK, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SAMPLE_COUNT_1_BIT},
    };
    uint32_t bits = ~0u;
    for (size_t i = 0; i < MIME_ARRAY_COUNT(images); i++) {
        VkImageCreateInfo info = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, nullptr, 0, VK_IMAGE_TYPE_2D, images[i].format,
                                  {256, 256, 1}, 1, 1, images[i].samples, VK_IMAGE_TILING_OPTIMAL, images[i].usage,
                                  VK_SHARING_MODE_EXCLUSIVE, 0, nullptr, VK_IMAGE_LAYOUT_UNDEFINED};
        VkImage image;
        if (create_image(device, &info, nullptr, &image) != VK_SUCCESS)
            continue;
        VkMemoryRequirements req;
        image_req(device, image, &req);
        destroy_image(device, image, nullptr);
        bits &= req.memoryTypeBits;
    }
    VkBufferCreateInfo binfo = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, 65536,
                                VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                    VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                    VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                                VK_SHARING_MODE_EXCLUSIVE};
    if (addresses)
        binfo.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    VkBuffer buffer;
    if (create_buffer(device, &binfo, nullptr, &buffer) != VK_SUCCESS) {
        if (!addresses)
            return 0;
        binfo.usage &= ~VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        if (create_buffer(device, &binfo, nullptr, &buffer) != VK_SUCCESS)
            return 0;
    }
    VkMemoryRequirements req;
    buffer_req(device, buffer, &req);
    destroy_buffer(device, buffer, nullptr);
    return bits & req.memoryTypeBits;
}

/* under g_lock; temporarily drops g_lock if probing the device for the first time. */
static uint32_t resolve_movable_bits(BudgetDevice **dp, VkDevice device, const VkMemoryAllocateInfo *info, uint32_t bits, bool have_bits)
{
    BudgetDevice *d = *dp;
    bool generic = false;
    uint32_t resolved = movable_types(d, info, bits, have_bits, &generic);
    if (!generic)
        return resolved;
    if (!d->universal_probed) {
        PFN_vkCreateImage ci = d->create_image;
        PFN_vkDestroyImage di = d->destroy_image;
        PFN_vkGetImageMemoryRequirements ir = d->image_requirements;
        PFN_vkCreateBuffer cb = d->create_buffer;
        PFN_vkDestroyBuffer db = d->destroy_buffer;
        PFN_vkGetBufferMemoryRequirements br = d->buffer_requirements;
        bool addresses = d->addresses;
        pthread_mutex_unlock(&g_lock);
        uint32_t probed = probe_universal_types(device, addresses, ci, di, ir, cb, db, br);
        pthread_mutex_lock(&g_lock);
        d = find_device(device);
        *dp = d;
        if (!d)
            return 0;
        d->universal_bits = probed;
        d->universal_probed = true;
    }
    return d->universal_bits;
}

static int32_t alternate_type(const BudgetDevice *d, uint32_t bits, bool local)
{
    const VkMemoryPropertyFlags wanted = local ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT : 0;
    for (uint32_t i = 0; i < d->memory.memoryTypeCount; i++) {
        const VkMemoryType *type = &d->memory.memoryTypes[i];
        if ((bits & (1u << i)) && type->propertyFlags == wanted &&
            !!(d->memory.memoryHeaps[type->heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) == local)
            return (int32_t)i;
    }
    return -1;
}

static VkResult allocate_with_types(VkDevice device, const VkMemoryAllocateInfo *info,
                                    const VkAllocationCallbacks *a, VkDeviceMemory *memory, uint32_t bits, bool have_bits)
{
    pthread_mutex_lock(&g_lock);
    BudgetDevice *d = find_device(device);
    if (!d) {
        pthread_mutex_unlock(&g_lock);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    PFN_vkAllocateMemory allocate = d->allocate;
    int32_t heap = -1;
    if (info->memoryTypeIndex < d->memory.memoryTypeCount && !imports(info)) {
        uint32_t h = d->memory.memoryTypes[info->memoryTypeIndex].heapIndex;
        if (d->memory.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
            heap = (int32_t)h;
        else if (!d->memory.memoryTypes[info->memoryTypeIndex].propertyFlags) {
            uint32_t compat = resolve_movable_bits(&d, device, info, bits, have_bits);
            if (!d) {
                pthread_mutex_unlock(&g_lock);
                return VK_ERROR_INITIALIZATION_FAILED;
            }
            int32_t promote = alternate_type(d, compat, true);
            if (promote < 0)
                goto allocate_original;
            uint32_t local = d->memory.memoryTypes[promote].heapIndex;
            if (reserve(d, local, info->allocationSize)) {
                VkMemoryAllocateInfo moved = *info;
                moved.memoryTypeIndex = (uint32_t)promote;
                pthread_mutex_unlock(&g_lock);
                VkResult r = allocate(device, &moved, a, memory);
                pthread_mutex_lock(&g_lock);
                g_pending[local] -= info->allocationSize;
                if (r == VK_SUCCESS) {
                    pthread_mutex_unlock(&g_lock);
                    return r;
                }
                if (r != VK_ERROR_OUT_OF_DEVICE_MEMORY) {
                    pthread_mutex_unlock(&g_lock);
                    return r;
                }
            }
        }
    }
    if (heap >= 0) {
        bool reserved = reserve(d, (uint32_t)heap, info->allocationSize);
        if (reserved) {
            pthread_mutex_unlock(&g_lock);
            VkResult first = allocate(device, info, a, memory);
            pthread_mutex_lock(&g_lock);
            g_pending[heap] -= info->allocationSize;
            if (first != VK_ERROR_OUT_OF_DEVICE_MEMORY) {
                pthread_mutex_unlock(&g_lock);
                return first;
            }
            d = find_device(device);
            if (!d) {
                pthread_mutex_unlock(&g_lock);
                return first;
            }
        }
        /*
         * past the budget the allocation goes to system memory, as WDDM would page it out, and the program goes on
         * slower. only with room in system memory, else the program hears what windows tells when both are full.
         */
        VkMemoryPropertyFlags flags = d->memory.memoryTypes[info->memoryTypeIndex].propertyFlags;
        int32_t spill = -1;
        if (flags == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
            uint32_t compat = resolve_movable_bits(&d, device, info, bits, have_bits);
            if (!d) {
                pthread_mutex_unlock(&g_lock);
                return VK_ERROR_INITIALIZATION_FAILED;
            }
            spill = alternate_type(d, compat, false);
        }
        bool room = spill >= 0 && info->allocationSize <= mime_memory_room();
        if (!room && !reserved && d->pageable && flags == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT && !info->pNext) {
            pthread_mutex_unlock(&g_lock);
            return allocate(device, info, a, memory);
        }
        if (!room)
            warn_refused(d, (uint32_t)heap, info->allocationSize);
        pthread_mutex_unlock(&g_lock);
        if (!room)
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        VkMemoryAllocateInfo moved = *info;
        moved.memoryTypeIndex = (uint32_t)spill;
        VkResult r = allocate(device, &moved, a, memory);
        pthread_mutex_lock(&g_lock);
        if (r != VK_SUCCESS) {
            warn_refused(d, (uint32_t)heap, info->allocationSize);
            pthread_mutex_unlock(&g_lock);
            return r;
        }
        g_spilled += info->allocationSize;
        g_spilled_recent += info->allocationSize;
        uint64_t now = mime_now_ns();
        if (now - g_spill_warned > WARN_INTERVAL_NS) {
            g_spill_warned = now;
            mime_info("vulkan: %llu MiB of video memory went to system memory, %llu MiB since the gpu was full",
                      (unsigned long long)(g_spilled_recent >> 20), (unsigned long long)(g_spilled >> 20));
            g_spilled_recent = 0;
        }
        pthread_mutex_unlock(&g_lock);
        return VK_SUCCESS;
    }
allocate_original:
    /* system memory the driver allocates for the guest is host RAM the guest's own grants do not cover. */
    if (heap < 0 && info->memoryTypeIndex < d->memory.memoryTypeCount && !imports(info) &&
        info->allocationSize > mime_memory_room()) {
        pthread_mutex_unlock(&g_lock);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    pthread_mutex_unlock(&g_lock);
    return allocate(device, info, a, memory);
}

static VKAPI_ATTR VkResult VKAPI_CALL allocate_memory(VkDevice device, const VkMemoryAllocateInfo *info,
                                                      const VkAllocationCallbacks *a, VkDeviceMemory *memory)
{
    return allocate_with_types(device, info, a, memory, 0, false);
}

VkResult mvk_budget_allocate(MvkConnection *c, const VkMemoryAllocateInfo *info, uint32_t bits, VkDeviceMemory *memory)
{
    if (c->fn.vkAllocateMemory != allocate_memory)
        return c->fn.vkAllocateMemory(c->device, info, nullptr, memory);
    return allocate_with_types(c->device, info, nullptr, memory, bits, true);
}

bool mvk_budget_fits(MvkConnection *c, VkDeviceSize size)
{
    pthread_mutex_lock(&g_lock);
    BudgetDevice *d = c->device ? find_device(c->device) : nullptr;
    bool fits = true;
    if (d) {
        for (uint32_t i = 0; i < d->memory.memoryHeapCount; i++)
            if (d->memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                fits = reserve(d, i, size);
                if (fits)
                    g_pending[i] -= size;
                break;
            }
    }
    pthread_mutex_unlock(&g_lock);
    return fits;
}

/* the guest sees budgets with the desktop's margin taken out, which is what allocations are held to. */
static void lower_budgets(VkPhysicalDeviceMemoryProperties2 *props)
{
    for (VkBaseOutStructure *s = (VkBaseOutStructure *)props->pNext; s; s = s->pNext) {
        if (s->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT)
            continue;
        VkPhysicalDeviceMemoryBudgetPropertiesEXT *b = (VkPhysicalDeviceMemoryBudgetPropertiesEXT *)s;
        const VkPhysicalDeviceMemoryProperties *m = &props->memoryProperties;
        for (uint32_t i = 0; i < m->memoryHeapCount; i++) {
            if (!(m->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) || !b->heapBudget[i])
                continue;
            VkDeviceSize margin = margin_of(m->memoryHeaps[i].size);
            b->heapBudget[i] = b->heapBudget[i] > margin ? b->heapBudget[i] - margin : 0;
        }
    }
}

static VKAPI_ATTR void VKAPI_CALL memory_properties2(VkPhysicalDevice physical, VkPhysicalDeviceMemoryProperties2 *props)
{
    g_properties2(physical, props);
    lower_budgets(props);
}

static bool uses_addresses(const VkDeviceCreateInfo *info)
{
    for (const VkBaseInStructure *s = info ? info->pNext : nullptr; s; s = s->pNext) {
        switch (s->sType) {
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES:
            if (((const VkPhysicalDeviceVulkan12Features *)s)->bufferDeviceAddress)
                return true;
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES:
            if (((const VkPhysicalDeviceBufferDeviceAddressFeatures *)s)->bufferDeviceAddress)
                return true;
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_EXT:
            if (((const VkPhysicalDeviceBufferDeviceAddressFeaturesEXT *)s)->bufferDeviceAddress)
                return true;
            break;
        default:
            break;
        }
    }
    return false;
}

void mvk_budget_hook(MvkConnection *c, const VkDeviceCreateInfo *info)
{
    pthread_mutex_lock(&g_lock);
    if (c->fn.vkGetPhysicalDeviceMemoryProperties2 && c->fn.vkGetPhysicalDeviceMemoryProperties2 != memory_properties2) {
        g_properties2 = c->fn.vkGetPhysicalDeviceMemoryProperties2;
        c->fn.vkGetPhysicalDeviceMemoryProperties2 = memory_properties2;
    }
    if (c->fn.vkGetPhysicalDeviceMemoryProperties2KHR && g_properties2)
        c->fn.vkGetPhysicalDeviceMemoryProperties2KHR = memory_properties2;
    if (c->fn.vkEnumerateDeviceExtensionProperties)
        g_extensions = c->fn.vkEnumerateDeviceExtensionProperties;
    pthread_mutex_unlock(&g_lock);
    if (!c->device || !c->physical_device || !c->fn.vkAllocateMemory || c->fn.vkAllocateMemory == allocate_memory)
        return;
    BudgetDevice d = {
        .device = c->device,
        .physical = c->physical_device,
        .allocate = c->fn.vkAllocateMemory,
        .create_image = c->fn.vkCreateImage,
        .destroy_image = c->fn.vkDestroyImage,
        .image_requirements = c->fn.vkGetImageMemoryRequirements,
        .create_buffer = c->fn.vkCreateBuffer,
        .destroy_buffer = c->fn.vkDestroyBuffer,
        .buffer_requirements = c->fn.vkGetBufferMemoryRequirements,
    };
    c->fn.vkGetPhysicalDeviceMemoryProperties(c->physical_device, &d.memory);
    d.budgets = has_budget_extension(c->physical_device);
    d.pageable = c->pageable;
    d.addresses = uses_addresses(info);
    pthread_mutex_lock(&g_lock);
    BudgetDevice *slot = find_device(c->device);
    if (!slot)
        slot = find_device(VK_NULL_HANDLE);
    if (slot) {
        *slot = d;
        c->fn.vkAllocateMemory = allocate_memory;
    }
    pthread_mutex_unlock(&g_lock);
}

void mvk_budget_forget(VkDevice device)
{
    pthread_mutex_lock(&g_lock);
    BudgetDevice *d = device ? find_device(device) : nullptr;
    if (d)
        memset(d, 0, sizeof(*d));
    pthread_mutex_unlock(&g_lock);
}
