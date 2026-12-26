/*
 * the instance, its physical devices and entry point lookup. host gpu
 * properties pass through unchanged, except that the guest can only map
 * memory the host imports from guest ram, so other memory types lose their
 * host visibility.
 */
#include "mvk_guest.h"

#define MVK_API_VERSION VK_API_VERSION_1_4

/* host instance extensions the protocol carries, queried once. */
static VkExtensionProperties *g_instance_extensions;
static uint32_t g_instance_extension_count;
static uint32_t g_host_api = VK_API_VERSION_1_0;
static SRWLOCK g_lock = SRWLOCK_INIT;

static VkResult load_instance_extensions(void)
{
    AcquireSRWLockExclusive(&g_lock);
    VkResult result = VK_SUCCESS;
    if (!g_instance_extensions) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        MvkEncoder *e = mvk_call_begin(MVK_OP_INSTANCE_EXTENSIONS);
        MvkDecoder *d = mvk_call_wait(e);
        if (d) {
            result = (VkResult)mvk_get_u32(d);
            if (result == VK_SUCCESS) {
                g_host_api = mvk_get_u32(d);
                uint32_t n = mvk_get_u32(d);
                VkExtensionProperties *list = HeapAlloc(GetProcessHeap(), 0, (n + 1) * sizeof(*list));
                if (list) {
                    for (uint32_t i = 0; i < n; i++)
                        mvk_get_bytes(d, &list[i], sizeof(list[i]));
                    g_instance_extension_count = n;
                    g_instance_extensions = list;
                } else {
                    result = VK_ERROR_OUT_OF_HOST_MEMORY;
                }
            }
        }
        mvk_call_done(d);
    }
    ReleaseSRWLockExclusive(&g_lock);
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceVersion(uint32_t *version)
{
    if (load_instance_extensions() != VK_SUCCESS)
        return VK_ERROR_INITIALIZATION_FAILED;
    *version = g_host_api < MVK_API_VERSION ? g_host_api : MVK_API_VERSION;
    return VK_SUCCESS;
}

static VkResult copy_properties(const VkExtensionProperties *list, uint32_t n, uint32_t *count,
                                VkExtensionProperties *out)
{
    if (!out) {
        *count = n;
        return VK_SUCCESS;
    }
    uint32_t copy = *count < n ? *count : n;
    memcpy(out, list, copy * sizeof(*list));
    *count = copy;
    return copy < n ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceExtensionProperties(const char *layer, uint32_t *count,
                                                                      VkExtensionProperties *properties)
{
    if (layer)
        return VK_ERROR_LAYER_NOT_PRESENT;
    VkResult r = load_instance_extensions();
    if (r != VK_SUCCESS)
        return r;
    return copy_properties(g_instance_extensions, g_instance_extension_count, count, properties);
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceLayerProperties(uint32_t *count, VkLayerProperties *properties)
{
    *count = 0;
    return VK_SUCCESS;
}

static BOOL listed(const VkExtensionProperties *list, uint32_t n, const char *name)
{
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(list[i].extensionName, name))
            return TRUE;
    return FALSE;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateInstance(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *allocator,
                                                VkInstance *out)
{
    VkResult r = load_instance_extensions();
    if (r != VK_SUCCESS)
        return r;
    uint32_t version = info->pApplicationInfo ? info->pApplicationInfo->apiVersion : 0;
    if (version && (VK_API_VERSION_VARIANT(version) ||
        (version & ~0xfffu) > (g_host_api & ~0xfffu) || (version & ~0xfffu) > MVK_API_VERSION))
        return VK_ERROR_INCOMPATIBLE_DRIVER;
    if (info->enabledLayerCount)
        return VK_ERROR_LAYER_NOT_PRESENT;
    for (uint32_t i = 0; i < info->enabledExtensionCount; i++)
        if (!listed(g_instance_extensions, g_instance_extension_count, info->ppEnabledExtensionNames[i]))
            return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkInstance instance = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*instance));
    if (!instance)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    instance->obj.loader_magic = MVK_LOADER_MAGIC;
    instance->obj.id = mvk_new_id();
    instance->api_version = info->pApplicationInfo ? info->pApplicationInfo->apiVersion : VK_API_VERSION_1_0;
    MvkEncoder *e = mvk_call_begin(MVK_OP_CREATE_INSTANCE);
    mvk_put_u64(e, instance->obj.id);
    mvk_put_VkInstanceCreateInfo(e, info);
    MvkDecoder *d = mvk_call_wait(e);
    r = d ? (VkResult)mvk_get_u32(d) : VK_ERROR_INITIALIZATION_FAILED;
    mvk_call_done(d);
    if (r != VK_SUCCESS) {
        mvk_free_id(instance->obj.id);
        HeapFree(GetProcessHeap(), 0, instance);
        return r;
    }
    *out = instance;
    return VK_SUCCESS;
}

static void free_physical_cache(MvkPhysicalCache *c);

VKAPI_ATTR void VKAPI_CALL vkDestroyInstance(VkInstance instance, const VkAllocationCallbacks *allocator)
{
    if (!instance)
        return;
    MvkEncoder *e = mvk_call_begin(MVK_OP_DESTROY_INSTANCE);
    mvk_put_u64(e, instance->obj.id);
    mvk_call_end(e);
    mvk_free_id(instance->obj.id);
    for (uint32_t i = 0; i < instance->physical_count; i++) {
        free_physical_cache(instance->physical[i]->cache);
        HeapFree(GetProcessHeap(), 0, instance->physical[i]);
    }
    HeapFree(GetProcessHeap(), 0, instance);
}

/* ------------------------------------------------------------------ physical devices */

static VkResult load_physical_devices(VkInstance instance)
{
    if (instance->physical_count)
        return VK_SUCCESS;
    uint64_t ids[16];
    for (int i = 0; i < 16; i++)
        ids[i] = mvk_new_id();
    MvkEncoder *e = mvk_call_begin(MVK_OP_PHYSICAL_DEVICES);
    mvk_put_u32(e, 16);
    for (int i = 0; i < 16; i++)
        mvk_put_u64(e, ids[i]);
    MvkDecoder *d = mvk_call_wait(e);
    VkResult r = d ? (VkResult)mvk_get_u32(d) : VK_ERROR_INITIALIZATION_FAILED;
    uint32_t n = d ? mvk_get_u32(d) : 0;
    uint32_t importable[16] = {};
    for (uint32_t i = 0; i < n && i < 16; i++)
        importable[i] = d ? mvk_get_u32(d) : 0;
    uint32_t boot_indices[16];
    for (uint32_t i = 0; i < n && i < 16; i++)
        boot_indices[i] = d ? mvk_get_u32(d) : UINT32_MAX;
    uint32_t vram[16] = {};
    for (uint32_t i = 0; i < n && i < 16; i++)
        vram[i] = d ? mvk_get_u32(d) : 0;
    mvk_call_done(d);
    if (r != VK_SUCCESS)
        return r;
    for (uint32_t i = 0; i < n && i < 16; i++) {
        VkPhysicalDevice p = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*p));
        if (!p)
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        p->obj.loader_magic = MVK_LOADER_MAGIC;
        p->obj.id = ids[i];
        p->instance = instance;
        p->boot_index = boot_indices[i];
        p->importable_types = importable[i];
        p->vram_types = vram[i] & ~importable[i];
        instance->physical[instance->physical_count++] = p;
        mvk_raw_vkGetPhysicalDeviceProperties(p, &p->properties);
        if (p->properties.apiVersion > MVK_API_VERSION)
            p->properties.apiVersion = MVK_API_VERSION;
        mvk_raw_vkGetPhysicalDeviceMemoryProperties(p, &p->memory);
        /* Keep both physical masks stable. Device negotiation only affects allocations. */
        for (uint32_t t = 0; t < p->memory.memoryTypeCount; t++)
            if (!(importable[i] & (1u << t)))
                p->memory.memoryTypes[t].propertyFlags &=
                    ~(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                      VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        p->memory_known = 1;
    }
    for (uint32_t i = n; i < 16; i++)
        mvk_free_id(ids[i]);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumeratePhysicalDevices(VkInstance instance, uint32_t *count, VkPhysicalDevice *out)
{
    VkResult r = load_physical_devices(instance);
    if (r != VK_SUCCESS)
        return r;
    if (!out) {
        *count = instance->physical_count;
        return VK_SUCCESS;
    }
    uint32_t n = *count < instance->physical_count ? *count : instance->physical_count;
    for (uint32_t i = 0; i < n; i++)
        out[i] = instance->physical[i];
    *count = n;
    return n < instance->physical_count ? VK_INCOMPLETE : VK_SUCCESS;
}

/* every physical device is a group of its own. */
VKAPI_ATTR VkResult VKAPI_CALL vkEnumeratePhysicalDeviceGroups(VkInstance instance, uint32_t *count,
                                                               VkPhysicalDeviceGroupProperties *out)
{
    VkResult r = load_physical_devices(instance);
    if (r != VK_SUCCESS)
        return r;
    if (!out) {
        *count = instance->physical_count;
        return VK_SUCCESS;
    }
    uint32_t n = *count < instance->physical_count ? *count : instance->physical_count;
    for (uint32_t i = 0; i < n; i++) {
        out[i].physicalDeviceCount = 1;
        memset(out[i].physicalDevices, 0, sizeof(out[i].physicalDevices));
        out[i].physicalDevices[0] = instance->physical[i];
        out[i].subsetAllocation = VK_FALSE;
    }
    *count = n;
    return n < instance->physical_count ? VK_INCOMPLETE : VK_SUCCESS;
}

/* ------------------------------------------------------------------ physical device query cache */

#define CORE_FORMATS 256
#define IMG_FMT_SLOTS 2048
#define CORE_DESC_TYPES 32

typedef struct ChainEntry {
    VkStructureType sType;
    size_t size;
    uint8_t *bytes;
} ChainEntry;

typedef struct ChainCache {
    ChainEntry *items;
    uint32_t count, cap;
} ChainCache;

typedef struct ExtFmtEntry {
    VkFormat format;
    uint8_t has_fmt, has_fmt3;
    VkFormatProperties fmt;
    VkFormatProperties3 fmt3;
} ExtFmtEntry;

typedef struct ImgFmtKey {
    VkFormat format;
    VkImageType type;
    VkImageTiling tiling;
    VkImageUsageFlags usage;
    VkImageCreateFlags flags;
} ImgFmtKey;

typedef struct ImgFmtEntry {
    uint8_t used;
    ImgFmtKey key;
    VkResult result;
    VkImageFormatProperties props;
} ImgFmtEntry;

typedef struct SparseFmtEntry {
    VkFormat format;
    VkImageType type;
    VkSampleCountFlagBits samples;
    VkImageUsageFlags usage;
    VkImageTiling tiling;
    uint32_t count;
    VkSparseImageFormatProperties *items;
} SparseFmtEntry;

typedef struct ExtBufEntry {
    VkBufferCreateFlags flags;
    VkBufferUsageFlags usage;
    VkExternalMemoryHandleTypeFlagBits handle_type;
    VkExternalMemoryProperties props;
} ExtBufEntry;

typedef struct ExtSyncEntry {
    uint32_t handle_type;
    VkExternalFenceProperties fence;
    VkExternalSemaphoreProperties sem;
} ExtSyncEntry;

typedef struct DescSizeExtEntry {
    VkDescriptorType type;
    VkDeviceSize size;
} DescSizeExtEntry;

struct MvkPhysicalCache {
    SRWLOCK lock;
    VkExtensionProperties *extensions;
    uint32_t extension_count;
    BOOL budget_known;
    ULONGLONG budget_tick;
    LONG budget_generation;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget;
    uint8_t features_known;
    VkPhysicalDeviceFeatures features;
    ChainCache features_chain;
    ChainCache props_chain;

    uint8_t fmt_known[CORE_FORMATS];
    VkFormatProperties fmt[CORE_FORMATS];
    uint8_t fmt3_known[CORE_FORMATS];
    VkFormatProperties3 fmt3[CORE_FORMATS];
    ExtFmtEntry *ext_fmt;
    uint32_t ext_fmt_count, ext_fmt_cap;

    uint8_t queues_known;
    uint32_t queue_count;
    VkQueueFamilyProperties *queues;

    ImgFmtEntry *img_fmt;
    uint32_t img_fmt_used;

    SparseFmtEntry *sparse_fmt;
    uint32_t sparse_fmt_count, sparse_fmt_cap;

    ExtBufEntry *ext_buf;
    uint32_t ext_buf_count, ext_buf_cap;
    ExtSyncEntry *ext_fence;
    uint32_t ext_fence_count, ext_fence_cap;
    ExtSyncEntry *ext_sem;
    uint32_t ext_sem_count, ext_sem_cap;

    uint8_t desc_size_known[CORE_DESC_TYPES];
    VkDeviceSize desc_size[CORE_DESC_TYPES];
    DescSizeExtEntry *desc_size_ext;
    uint32_t desc_size_ext_count, desc_size_ext_cap;
};

static MvkPhysicalCache *physical_cache(VkPhysicalDevice physical)
{
    MvkPhysicalCache *c = __atomic_load_n(&physical->cache, __ATOMIC_ACQUIRE);
    if (c)
        return c;
    AcquireSRWLockExclusive(&g_lock);
    c = physical->cache;
    if (!c) {
        c = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*c));
        if (c) {
            InitializeSRWLock(&c->lock);
            __atomic_store_n(&physical->cache, c, __ATOMIC_RELEASE);
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    return c;
}

static void free_chain_cache(ChainCache *cc)
{
    for (uint32_t i = 0; i < cc->count; i++)
        HeapFree(GetProcessHeap(), 0, cc->items[i].bytes);
    if (cc->items)
        HeapFree(GetProcessHeap(), 0, cc->items);
}

static void free_physical_cache(MvkPhysicalCache *c)
{
    if (!c)
        return;
    free_chain_cache(&c->features_chain);
    free_chain_cache(&c->props_chain);
    if (c->extensions)
        HeapFree(GetProcessHeap(), 0, c->extensions);
    if (c->ext_fmt)
        HeapFree(GetProcessHeap(), 0, c->ext_fmt);
    if (c->queues)
        HeapFree(GetProcessHeap(), 0, c->queues);
    if (c->img_fmt)
        HeapFree(GetProcessHeap(), 0, c->img_fmt);
    for (uint32_t i = 0; i < c->sparse_fmt_count; i++)
        if (c->sparse_fmt[i].items)
            HeapFree(GetProcessHeap(), 0, c->sparse_fmt[i].items);
    if (c->sparse_fmt)
        HeapFree(GetProcessHeap(), 0, c->sparse_fmt);
    if (c->ext_buf)
        HeapFree(GetProcessHeap(), 0, c->ext_buf);
    if (c->ext_fence)
        HeapFree(GetProcessHeap(), 0, c->ext_fence);
    if (c->ext_sem)
        HeapFree(GetProcessHeap(), 0, c->ext_sem);
    if (c->desc_size_ext)
        HeapFree(GetProcessHeap(), 0, c->desc_size_ext);
    HeapFree(GetProcessHeap(), 0, c);
}

static const ChainEntry *chain_find(const ChainCache *cc, VkStructureType sType)
{
    for (uint32_t i = 0; i < cc->count; i++)
        if (cc->items[i].sType == sType)
            return &cc->items[i];
    return nullptr;
}

static void chain_put(ChainCache *cc, const VkBaseOutStructure *s)
{
    size_t sz = mvk_struct_flat_size(s->sType);
    if (!sz || chain_find(cc, s->sType))
        return;
    if (cc->count == cc->cap) {
        uint32_t n = cc->cap ? cc->cap * 2 : 16;
        ChainEntry *list = HeapAlloc(GetProcessHeap(), 0, n * sizeof(*list));
        if (!list)
            return;
        if (cc->items) {
            memcpy(list, cc->items, cc->count * sizeof(*list));
            HeapFree(GetProcessHeap(), 0, cc->items);
        }
        cc->items = list;
        cc->cap = n;
    }
    uint8_t *copy = HeapAlloc(GetProcessHeap(), 0, sz);
    if (!copy)
        return;
    memcpy(copy, s, sz);
    cc->items[cc->count++] = (ChainEntry){s->sType, sz, copy};
}

static BOOL chain_try_fill(const ChainCache *cc, VkBaseOutStructure *next)
{
    for (VkBaseOutStructure *s = next; s; s = s->pNext) {
        if (!mvk_struct_size(s->sType))
            continue;
        if (!mvk_struct_flat_size(s->sType) || !chain_find(cc, s->sType))
            return FALSE;
    }
    size_t hdr = sizeof(VkBaseOutStructure);
    for (VkBaseOutStructure *s = next; s; s = s->pNext) {
        if (!mvk_struct_size(s->sType))
            continue;
        const ChainEntry *e = chain_find(cc, s->sType);
        if (e && e->size > hdr)
            memcpy((uint8_t *)s + hdr, e->bytes + hdr, e->size - hdr);
    }
    return TRUE;
}

static void chain_store_all(ChainCache *cc, const VkBaseOutStructure *next)
{
    for (const VkBaseOutStructure *s = next; s; s = s->pNext)
        chain_put(cc, s);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties(VkPhysicalDevice physical, VkPhysicalDeviceProperties *out)
{
    *out = physical->properties;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties2(VkPhysicalDevice physical, VkPhysicalDeviceProperties2 *out)
{
    if (!out->pNext) {
        out->properties = physical->properties;
        return;
    }
    MvkPhysicalCache *c = physical_cache(physical);
    if (c) {
        AcquireSRWLockShared(&c->lock);
        BOOL hit = chain_try_fill(&c->props_chain, out->pNext);
        ReleaseSRWLockShared(&c->lock);
        if (hit) {
            out->properties = physical->properties;
            return;
        }
    }
    mvk_raw_vkGetPhysicalDeviceProperties2(physical, out);
    out->properties.apiVersion = physical->properties.apiVersion;
    if (c) {
        AcquireSRWLockExclusive(&c->lock);
        chain_store_all(&c->props_chain, out->pNext);
        ReleaseSRWLockExclusive(&c->lock);
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures(VkPhysicalDevice physical, VkPhysicalDeviceFeatures *out)
{
    MvkPhysicalCache *c = physical_cache(physical);
    if (c) {
        AcquireSRWLockShared(&c->lock);
        BOOL hit = c->features_known != 0;
        if (hit)
            *out = c->features;
        ReleaseSRWLockShared(&c->lock);
        if (hit)
            return;
    }
    mvk_raw_vkGetPhysicalDeviceFeatures(physical, out);
    if (c) {
        AcquireSRWLockExclusive(&c->lock);
        c->features = *out;
        c->features_known = 1;
        ReleaseSRWLockExclusive(&c->lock);
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures2(VkPhysicalDevice physical, VkPhysicalDeviceFeatures2 *out)
{
    if (!out->pNext) {
        vkGetPhysicalDeviceFeatures(physical, &out->features);
        return;
    }
    MvkPhysicalCache *c = physical_cache(physical);
    if (c) {
        AcquireSRWLockShared(&c->lock);
        BOOL hit = c->features_known && chain_try_fill(&c->features_chain, out->pNext);
        if (hit)
            out->features = c->features;
        ReleaseSRWLockShared(&c->lock);
        if (hit)
            return;
    }
    mvk_raw_vkGetPhysicalDeviceFeatures2(physical, out);
    /* The inheritance codec carries only one depth range. Cache the guest-visible value. */
    for (VkBaseOutStructure *s = out->pNext; s; s = s->pNext)
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INHERITED_VIEWPORT_SCISSOR_FEATURES_NV)
            ((VkPhysicalDeviceInheritedViewportScissorFeaturesNV *)s)->inheritedViewportScissor2D = VK_FALSE;
    if (c) {
        AcquireSRWLockExclusive(&c->lock);
        c->features = out->features;
        c->features_known = 1;
        chain_store_all(&c->features_chain, out->pNext);
        ReleaseSRWLockExclusive(&c->lock);
    }
}

static ExtFmtEntry *ext_fmt_find(MvkPhysicalCache *c, VkFormat format)
{
    for (uint32_t i = 0; i < c->ext_fmt_count; i++)
        if (c->ext_fmt[i].format == format)
            return &c->ext_fmt[i];
    return nullptr;
}

static ExtFmtEntry *ext_fmt_get_or_add(MvkPhysicalCache *c, VkFormat format)
{
    ExtFmtEntry *e = ext_fmt_find(c, format);
    if (e)
        return e;
    if (c->ext_fmt_count == c->ext_fmt_cap) {
        uint32_t n = c->ext_fmt_cap ? c->ext_fmt_cap * 2 : 32;
        ExtFmtEntry *list = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n * sizeof(*list));
        if (!list)
            return nullptr;
        if (c->ext_fmt) {
            memcpy(list, c->ext_fmt, c->ext_fmt_count * sizeof(*list));
            HeapFree(GetProcessHeap(), 0, c->ext_fmt);
        }
        c->ext_fmt = list;
        c->ext_fmt_cap = n;
    }
    e = &c->ext_fmt[c->ext_fmt_count++];
    memset(e, 0, sizeof(*e));
    e->format = format;
    return e;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice physical, VkFormat format,
                                                               VkFormatProperties *out)
{
    MvkPhysicalCache *c = physical_cache(physical);
    uint32_t f = (uint32_t)format;
    if (c) {
        AcquireSRWLockShared(&c->lock);
        BOOL hit = FALSE;
        if (f < CORE_FORMATS) {
            if (c->fmt_known[f]) {
                *out = c->fmt[f];
                hit = TRUE;
            }
        } else {
            ExtFmtEntry *e = ext_fmt_find(c, format);
            if (e && e->has_fmt) {
                *out = e->fmt;
                hit = TRUE;
            }
        }
        ReleaseSRWLockShared(&c->lock);
        if (hit)
            return;
    }
    mvk_raw_vkGetPhysicalDeviceFormatProperties(physical, format, out);
    if (c) {
        AcquireSRWLockExclusive(&c->lock);
        if (f < CORE_FORMATS) {
            c->fmt[f] = *out;
            c->fmt_known[f] = 1;
        } else {
            ExtFmtEntry *e = ext_fmt_get_or_add(c, format);
            if (e) {
                e->fmt = *out;
                e->has_fmt = 1;
            }
        }
        ReleaseSRWLockExclusive(&c->lock);
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFormatProperties2(VkPhysicalDevice physical, VkFormat format,
                                                                VkFormatProperties2 *out)
{
    if (!out->pNext) {
        vkGetPhysicalDeviceFormatProperties(physical, format, &out->formatProperties);
        return;
    }
    VkFormatProperties3 *fp3 = out->pNext;
    if (fp3->sType != VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3 || fp3->pNext) {
        mvk_raw_vkGetPhysicalDeviceFormatProperties2(physical, format, out);
        return;
    }
    MvkPhysicalCache *c = physical_cache(physical);
    uint32_t f = (uint32_t)format;
    if (c) {
        AcquireSRWLockShared(&c->lock);
        BOOL hit = FALSE;
        if (f < CORE_FORMATS) {
            if (c->fmt_known[f] && c->fmt3_known[f]) {
                out->formatProperties = c->fmt[f];
                fp3->linearTilingFeatures = c->fmt3[f].linearTilingFeatures;
                fp3->optimalTilingFeatures = c->fmt3[f].optimalTilingFeatures;
                fp3->bufferFeatures = c->fmt3[f].bufferFeatures;
                hit = TRUE;
            }
        } else {
            ExtFmtEntry *e = ext_fmt_find(c, format);
            if (e && e->has_fmt && e->has_fmt3) {
                out->formatProperties = e->fmt;
                fp3->linearTilingFeatures = e->fmt3.linearTilingFeatures;
                fp3->optimalTilingFeatures = e->fmt3.optimalTilingFeatures;
                fp3->bufferFeatures = e->fmt3.bufferFeatures;
                hit = TRUE;
            }
        }
        ReleaseSRWLockShared(&c->lock);
        if (hit)
            return;
    }
    mvk_raw_vkGetPhysicalDeviceFormatProperties2(physical, format, out);
    if (c) {
        AcquireSRWLockExclusive(&c->lock);
        if (f < CORE_FORMATS) {
            c->fmt[f] = out->formatProperties;
            c->fmt_known[f] = 1;
            c->fmt3[f] = *fp3;
            c->fmt3_known[f] = 1;
        } else {
            ExtFmtEntry *e = ext_fmt_get_or_add(c, format);
            if (e) {
                e->fmt = out->formatProperties;
                e->has_fmt = 1;
                e->fmt3 = *fp3;
                e->has_fmt3 = 1;
            }
        }
        ReleaseSRWLockExclusive(&c->lock);
    }
}

static BOOL load_queue_families(VkPhysicalDevice physical, MvkPhysicalCache *c)
{
    AcquireSRWLockShared(&c->lock);
    BOOL known = c->queues_known != 0;
    ReleaseSRWLockShared(&c->lock);
    if (known)
        return TRUE;
    uint32_t n = 0;
    mvk_raw_vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, nullptr);
    VkQueueFamilyProperties *list = n ? HeapAlloc(GetProcessHeap(), 0, n * sizeof(*list)) : nullptr;
    if (n && !list)
        return FALSE;
    if (n)
        mvk_raw_vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, list);
    AcquireSRWLockExclusive(&c->lock);
    if (!c->queues_known) {
        c->queues = list;
        c->queue_count = n;
        c->queues_known = 1;
        list = nullptr;
    }
    ReleaseSRWLockExclusive(&c->lock);
    if (list)
        HeapFree(GetProcessHeap(), 0, list);
    return TRUE;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice physical, uint32_t *count,
                                                                    VkQueueFamilyProperties *out)
{
    MvkPhysicalCache *c = physical_cache(physical);
    if (!c || !load_queue_families(physical, c)) {
        mvk_raw_vkGetPhysicalDeviceQueueFamilyProperties(physical, count, out);
        return;
    }
    if (!out) {
        *count = c->queue_count;
        return;
    }
    uint32_t n = *count < c->queue_count ? *count : c->queue_count;
    if (n)
        memcpy(out, c->queues, n * sizeof(*out));
    *count = n;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties2(VkPhysicalDevice physical, uint32_t *count,
                                                                     VkQueueFamilyProperties2 *out)
{
    MvkPhysicalCache *c = physical_cache(physical);
    if (out) {
        for (uint32_t i = 0; i < *count; i++)
            if (out[i].pNext) {
                mvk_raw_vkGetPhysicalDeviceQueueFamilyProperties2(physical, count, out);
                return;
            }
    }
    if (!c || !load_queue_families(physical, c)) {
        mvk_raw_vkGetPhysicalDeviceQueueFamilyProperties2(physical, count, out);
        return;
    }
    if (!out) {
        *count = c->queue_count;
        return;
    }
    uint32_t n = *count < c->queue_count ? *count : c->queue_count;
    for (uint32_t i = 0; i < n; i++)
        out[i].queueFamilyProperties = c->queues[i];
    *count = n;
}

static uint32_t hash_img_fmt(const ImgFmtKey *k)
{
    uint32_t h = 2166136261u;
    const uint32_t v[5] = {(uint32_t)k->format, (uint32_t)k->type, (uint32_t)k->tiling, k->usage, k->flags};
    for (int i = 0; i < 5; i++)
        h = (h ^ v[i]) * 16777619u;
    return h;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceImageFormatProperties(
    VkPhysicalDevice physical, VkFormat format, VkImageType type, VkImageTiling tiling, VkImageUsageFlags usage,
    VkImageCreateFlags flags, VkImageFormatProperties *out)
{
    MvkPhysicalCache *c = physical_cache(physical);
    ImgFmtKey key = {format, type, tiling, usage, flags};
    uint32_t h = hash_img_fmt(&key);
    if (c) {
        AcquireSRWLockShared(&c->lock);
        if (c->img_fmt) {
            for (uint32_t step = 0; step < 32; step++) {
                ImgFmtEntry *e = &c->img_fmt[(h + step) & (IMG_FMT_SLOTS - 1)];
                if (!e->used)
                    break;
                if (memcmp(&e->key, &key, sizeof(key)) == 0) {
                    VkResult r = e->result;
                    if (out && r == VK_SUCCESS)
                        *out = e->props;
                    ReleaseSRWLockShared(&c->lock);
                    return r;
                }
            }
        }
        ReleaseSRWLockShared(&c->lock);
    }
    VkImageFormatProperties props = {};
    VkResult r = mvk_raw_vkGetPhysicalDeviceImageFormatProperties(physical, format, type, tiling, usage, flags, &props);
    if (out && r == VK_SUCCESS)
        *out = props;
    if (c) {
        AcquireSRWLockExclusive(&c->lock);
        if (!c->img_fmt)
            c->img_fmt = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, IMG_FMT_SLOTS * sizeof(*c->img_fmt));
        if (c->img_fmt) {
            if (c->img_fmt_used >= IMG_FMT_SLOTS / 2) {
                memset(c->img_fmt, 0, IMG_FMT_SLOTS * sizeof(*c->img_fmt));
                c->img_fmt_used = 0;
            }
            for (uint32_t step = 0; step < 32; step++) {
                ImgFmtEntry *e = &c->img_fmt[(h + step) & (IMG_FMT_SLOTS - 1)];
                if (!e->used || memcmp(&e->key, &key, sizeof(key)) == 0) {
                    if (!e->used)
                        c->img_fmt_used++;
                    e->used = 1;
                    e->key = key;
                    e->result = r;
                    e->props = props;
                    break;
                }
            }
        }
        ReleaseSRWLockExclusive(&c->lock);
    }
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceImageFormatProperties2(
    VkPhysicalDevice physical, const VkPhysicalDeviceImageFormatInfo2 *info, VkImageFormatProperties2 *out)
{
    if (!info->pNext && !out->pNext)
        return vkGetPhysicalDeviceImageFormatProperties(physical, info->format, info->type, info->tiling, info->usage,
                                                        info->flags, &out->imageFormatProperties);
    return mvk_raw_vkGetPhysicalDeviceImageFormatProperties2(physical, info, out);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceSparseImageFormatProperties(
    VkPhysicalDevice physical, VkFormat format, VkImageType type, VkSampleCountFlagBits samples,
    VkImageUsageFlags usage, VkImageTiling tiling, uint32_t *count, VkSparseImageFormatProperties *out)
{
    MvkPhysicalCache *c = physical_cache(physical);
    if (c) {
        AcquireSRWLockShared(&c->lock);
        for (uint32_t i = 0; i < c->sparse_fmt_count; i++) {
            const SparseFmtEntry *e = &c->sparse_fmt[i];
            if (e->format == format && e->type == type && e->samples == samples && e->usage == usage &&
                e->tiling == tiling) {
                if (!out) {
                    *count = e->count;
                } else {
                    uint32_t n = *count < e->count ? *count : e->count;
                    if (n)
                        memcpy(out, e->items, n * sizeof(*out));
                    *count = n;
                }
                ReleaseSRWLockShared(&c->lock);
                return;
            }
        }
        ReleaseSRWLockShared(&c->lock);
    }
    uint32_t total = 0;
    mvk_raw_vkGetPhysicalDeviceSparseImageFormatProperties(physical, format, type, samples, usage, tiling, &total,
                                                           nullptr);
    VkSparseImageFormatProperties *items = total ? HeapAlloc(GetProcessHeap(), 0, total * sizeof(*items)) : nullptr;
    if (total && items)
        mvk_raw_vkGetPhysicalDeviceSparseImageFormatProperties(physical, format, type, samples, usage, tiling, &total,
                                                               items);
    if (!out) {
        *count = total;
    } else if (items || !total) {
        uint32_t n = *count < total ? *count : total;
        if (n)
            memcpy(out, items, n * sizeof(*out));
        *count = n;
    } else {
        mvk_raw_vkGetPhysicalDeviceSparseImageFormatProperties(physical, format, type, samples, usage, tiling, count,
                                                               out);
    }
    if (c && (items || !total)) {
        AcquireSRWLockExclusive(&c->lock);
        BOOL dup = FALSE;
        for (uint32_t i = 0; i < c->sparse_fmt_count; i++) {
            const SparseFmtEntry *e = &c->sparse_fmt[i];
            if (e->format == format && e->type == type && e->samples == samples && e->usage == usage &&
                e->tiling == tiling) {
                dup = TRUE;
                break;
            }
        }
        if (!dup && c->sparse_fmt_count < 256) {
            if (c->sparse_fmt_count == c->sparse_fmt_cap) {
                uint32_t cap = c->sparse_fmt_cap ? c->sparse_fmt_cap * 2 : 16;
                SparseFmtEntry *list = HeapAlloc(GetProcessHeap(), 0, cap * sizeof(*list));
                if (list) {
                    if (c->sparse_fmt) {
                        memcpy(list, c->sparse_fmt, c->sparse_fmt_count * sizeof(*list));
                        HeapFree(GetProcessHeap(), 0, c->sparse_fmt);
                    }
                    c->sparse_fmt = list;
                    c->sparse_fmt_cap = cap;
                }
            }
            if (c->sparse_fmt_count < c->sparse_fmt_cap) {
                c->sparse_fmt[c->sparse_fmt_count++] = (SparseFmtEntry){format, type, samples, usage, tiling, total, items};
                items = nullptr;
            }
        }
        ReleaseSRWLockExclusive(&c->lock);
    }
    if (items)
        HeapFree(GetProcessHeap(), 0, items);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceSparseImageFormatProperties2(
    VkPhysicalDevice physical, const VkPhysicalDeviceSparseImageFormatInfo2 *info, uint32_t *count,
    VkSparseImageFormatProperties2 *out)
{
    if (info->pNext) {
        mvk_raw_vkGetPhysicalDeviceSparseImageFormatProperties2(physical, info, count, out);
        return;
    }
    if (out) {
        for (uint32_t i = 0; i < *count; i++)
            if (out[i].pNext) {
                mvk_raw_vkGetPhysicalDeviceSparseImageFormatProperties2(physical, info, count, out);
                return;
            }
    }
    if (!out) {
        vkGetPhysicalDeviceSparseImageFormatProperties(physical, info->format, info->type, info->samples, info->usage,
                                                       info->tiling, count, nullptr);
        return;
    }
    uint32_t cap = *count;
    VkSparseImageFormatProperties stack[16];
    VkSparseImageFormatProperties *tmp = cap <= 16 ? stack : HeapAlloc(GetProcessHeap(), 0, cap * sizeof(*tmp));
    if (!tmp) {
        mvk_raw_vkGetPhysicalDeviceSparseImageFormatProperties2(physical, info, count, out);
        return;
    }
    vkGetPhysicalDeviceSparseImageFormatProperties(physical, info->format, info->type, info->samples, info->usage,
                                                   info->tiling, count, tmp);
    for (uint32_t i = 0; i < *count; i++)
        out[i].properties = tmp[i];
    if (tmp != stack)
        HeapFree(GetProcessHeap(), 0, tmp);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceExternalBufferProperties(
    VkPhysicalDevice physical, const VkPhysicalDeviceExternalBufferInfo *info, VkExternalBufferProperties *out)
{
    if (info->pNext || out->pNext) {
        mvk_raw_vkGetPhysicalDeviceExternalBufferProperties(physical, info, out);
        return;
    }
    MvkPhysicalCache *c = physical_cache(physical);
    if (c) {
        AcquireSRWLockShared(&c->lock);
        for (uint32_t i = 0; i < c->ext_buf_count; i++) {
            const ExtBufEntry *e = &c->ext_buf[i];
            if (e->flags == info->flags && e->usage == info->usage && e->handle_type == info->handleType) {
                out->externalMemoryProperties = e->props;
                ReleaseSRWLockShared(&c->lock);
                return;
            }
        }
        ReleaseSRWLockShared(&c->lock);
    }
    mvk_raw_vkGetPhysicalDeviceExternalBufferProperties(physical, info, out);
    if (c) {
        AcquireSRWLockExclusive(&c->lock);
        BOOL dup = FALSE;
        for (uint32_t i = 0; i < c->ext_buf_count; i++)
            if (c->ext_buf[i].flags == info->flags && c->ext_buf[i].usage == info->usage &&
                c->ext_buf[i].handle_type == info->handleType)
                dup = TRUE;
        if (!dup && c->ext_buf_count < 256) {
            if (c->ext_buf_count == c->ext_buf_cap) {
                uint32_t cap = c->ext_buf_cap ? c->ext_buf_cap * 2 : 16;
                ExtBufEntry *list = HeapAlloc(GetProcessHeap(), 0, cap * sizeof(*list));
                if (list) {
                    if (c->ext_buf) {
                        memcpy(list, c->ext_buf, c->ext_buf_count * sizeof(*list));
                        HeapFree(GetProcessHeap(), 0, c->ext_buf);
                    }
                    c->ext_buf = list;
                    c->ext_buf_cap = cap;
                }
            }
            if (c->ext_buf_count < c->ext_buf_cap)
                c->ext_buf[c->ext_buf_count++] = (ExtBufEntry){info->flags, info->usage, info->handleType,
                                                               out->externalMemoryProperties};
        }
        ReleaseSRWLockExclusive(&c->lock);
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceExternalFenceProperties(
    VkPhysicalDevice physical, const VkPhysicalDeviceExternalFenceInfo *info, VkExternalFenceProperties *out)
{
    if (info->pNext || out->pNext) {
        mvk_raw_vkGetPhysicalDeviceExternalFenceProperties(physical, info, out);
        return;
    }
    MvkPhysicalCache *c = physical_cache(physical);
    if (c) {
        AcquireSRWLockShared(&c->lock);
        for (uint32_t i = 0; i < c->ext_fence_count; i++) {
            if (c->ext_fence[i].handle_type == (uint32_t)info->handleType) {
                out->exportFromImportedHandleTypes = c->ext_fence[i].fence.exportFromImportedHandleTypes;
                out->compatibleHandleTypes = c->ext_fence[i].fence.compatibleHandleTypes;
                out->externalFenceFeatures = c->ext_fence[i].fence.externalFenceFeatures;
                ReleaseSRWLockShared(&c->lock);
                return;
            }
        }
        ReleaseSRWLockShared(&c->lock);
    }
    mvk_raw_vkGetPhysicalDeviceExternalFenceProperties(physical, info, out);
    if (c) {
        AcquireSRWLockExclusive(&c->lock);
        BOOL dup = FALSE;
        for (uint32_t i = 0; i < c->ext_fence_count; i++)
            if (c->ext_fence[i].handle_type == (uint32_t)info->handleType)
                dup = TRUE;
        if (!dup && c->ext_fence_count < 32) {
            if (c->ext_fence_count == c->ext_fence_cap) {
                uint32_t cap = c->ext_fence_cap ? c->ext_fence_cap * 2 : 8;
                ExtSyncEntry *list = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, cap * sizeof(*list));
                if (list) {
                    if (c->ext_fence) {
                        memcpy(list, c->ext_fence, c->ext_fence_count * sizeof(*list));
                        HeapFree(GetProcessHeap(), 0, c->ext_fence);
                    }
                    c->ext_fence = list;
                    c->ext_fence_cap = cap;
                }
            }
            if (c->ext_fence_count < c->ext_fence_cap) {
                ExtSyncEntry *e = &c->ext_fence[c->ext_fence_count++];
                e->handle_type = (uint32_t)info->handleType;
                e->fence = *out;
            }
        }
        ReleaseSRWLockExclusive(&c->lock);
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceExternalSemaphoreProperties(
    VkPhysicalDevice physical, const VkPhysicalDeviceExternalSemaphoreInfo *info, VkExternalSemaphoreProperties *out)
{
    if (info->pNext || out->pNext) {
        mvk_raw_vkGetPhysicalDeviceExternalSemaphoreProperties(physical, info, out);
        return;
    }
    MvkPhysicalCache *c = physical_cache(physical);
    if (c) {
        AcquireSRWLockShared(&c->lock);
        for (uint32_t i = 0; i < c->ext_sem_count; i++) {
            if (c->ext_sem[i].handle_type == (uint32_t)info->handleType) {
                out->exportFromImportedHandleTypes = c->ext_sem[i].sem.exportFromImportedHandleTypes;
                out->compatibleHandleTypes = c->ext_sem[i].sem.compatibleHandleTypes;
                out->externalSemaphoreFeatures = c->ext_sem[i].sem.externalSemaphoreFeatures;
                ReleaseSRWLockShared(&c->lock);
                return;
            }
        }
        ReleaseSRWLockShared(&c->lock);
    }
    mvk_raw_vkGetPhysicalDeviceExternalSemaphoreProperties(physical, info, out);
    if (c) {
        AcquireSRWLockExclusive(&c->lock);
        BOOL dup = FALSE;
        for (uint32_t i = 0; i < c->ext_sem_count; i++)
            if (c->ext_sem[i].handle_type == (uint32_t)info->handleType)
                dup = TRUE;
        if (!dup && c->ext_sem_count < 32) {
            if (c->ext_sem_count == c->ext_sem_cap) {
                uint32_t cap = c->ext_sem_cap ? c->ext_sem_cap * 2 : 8;
                ExtSyncEntry *list = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, cap * sizeof(*list));
                if (list) {
                    if (c->ext_sem) {
                        memcpy(list, c->ext_sem, c->ext_sem_count * sizeof(*list));
                        HeapFree(GetProcessHeap(), 0, c->ext_sem);
                    }
                    c->ext_sem = list;
                    c->ext_sem_cap = cap;
                }
            }
            if (c->ext_sem_count < c->ext_sem_cap) {
                ExtSyncEntry *e = &c->ext_sem[c->ext_sem_count++];
                e->handle_type = (uint32_t)info->handleType;
                e->sem = *out;
            }
        }
        ReleaseSRWLockExclusive(&c->lock);
    }
}

VKAPI_ATTR VkDeviceSize VKAPI_CALL vkGetPhysicalDeviceDescriptorSizeEXT(VkPhysicalDevice physical,
                                                                        VkDescriptorType type)
{
    MvkPhysicalCache *c = physical_cache(physical);
    uint32_t t = (uint32_t)type;
    if (c) {
        AcquireSRWLockShared(&c->lock);
        if (t < CORE_DESC_TYPES && c->desc_size_known[t]) {
            VkDeviceSize sz = c->desc_size[t];
            ReleaseSRWLockShared(&c->lock);
            return sz;
        }
        if (t >= CORE_DESC_TYPES) {
            for (uint32_t i = 0; i < c->desc_size_ext_count; i++) {
                if (c->desc_size_ext[i].type == type) {
                    VkDeviceSize sz = c->desc_size_ext[i].size;
                    ReleaseSRWLockShared(&c->lock);
                    return sz;
                }
            }
        }
        ReleaseSRWLockShared(&c->lock);
    }
    VkDeviceSize sz = mvk_raw_vkGetPhysicalDeviceDescriptorSizeEXT(physical, type);
    if (c) {
        AcquireSRWLockExclusive(&c->lock);
        if (t < CORE_DESC_TYPES) {
            c->desc_size[t] = sz;
            c->desc_size_known[t] = 1;
        } else {
            BOOL dup = FALSE;
            for (uint32_t i = 0; i < c->desc_size_ext_count; i++)
                if (c->desc_size_ext[i].type == type)
                    dup = TRUE;
            if (!dup && c->desc_size_ext_count < 32) {
                if (c->desc_size_ext_count == c->desc_size_ext_cap) {
                    uint32_t cap = c->desc_size_ext_cap ? c->desc_size_ext_cap * 2 : 8;
                    DescSizeExtEntry *list = HeapAlloc(GetProcessHeap(), 0, cap * sizeof(*list));
                    if (list) {
                        if (c->desc_size_ext) {
                            memcpy(list, c->desc_size_ext, c->desc_size_ext_count * sizeof(*list));
                            HeapFree(GetProcessHeap(), 0, c->desc_size_ext);
                        }
                        c->desc_size_ext = list;
                        c->desc_size_ext_cap = cap;
                    }
                }
                if (c->desc_size_ext_count < c->desc_size_ext_cap)
                    c->desc_size_ext[c->desc_size_ext_count++] = (DescSizeExtEntry){type, sz};
            }
        }
        ReleaseSRWLockExclusive(&c->lock);
    }
    return sz;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice physical,
                                                               VkPhysicalDeviceMemoryProperties *out)
{
    *out = physical->memory;
    uint32_t types = physical->vram_types;
    if (types)
        for (uint32_t i = 0; i < out->memoryTypeCount; i++)
            if (types & (1u << i))
                out->memoryTypes[i].propertyFlags |= VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
}

/*
 * programs ask for the memory budget every frame, and a reply waits behind everything the ring holds. so the last
 * one stands for a moment, unless the process allocated or freed memory since.
 */
#define BUDGET_AGE_MS 100
#define BUDGET_MIN_AGE_MS 16

static LONG g_memory_generation;

void mvk_memory_changed(void)
{
    InterlockedIncrement(&g_memory_generation);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties2(VkPhysicalDevice physical,
                                                                VkPhysicalDeviceMemoryProperties2 *out)
{
    VkPhysicalDeviceMemoryBudgetPropertiesEXT *budget = out->pNext;
    if (budget && (budget->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT || budget->pNext))
        budget = nullptr;
    ULONGLONG now = GetTickCount64();
    LONG generation = InterlockedCompareExchange(&g_memory_generation, 0, 0);
    MvkPhysicalCache *c = budget ? physical_cache(physical) : nullptr;
    if (c) {
        AcquireSRWLockShared(&c->lock);
        ULONGLONG age = now - c->budget_tick;
        BOOL fresh = c->budget_known &&
                     (age < BUDGET_MIN_AGE_MS || (c->budget_generation == generation && age < BUDGET_AGE_MS));
        if (fresh) {
            memcpy(budget->heapBudget, c->budget.heapBudget, sizeof(budget->heapBudget));
            memcpy(budget->heapUsage, c->budget.heapUsage, sizeof(budget->heapUsage));
        }
        ReleaseSRWLockShared(&c->lock);
        if (fresh) {
            vkGetPhysicalDeviceMemoryProperties(physical, &out->memoryProperties);
            return;
        }
    }
    /* the chain, such as the memory budget, comes from the host; the types are the guest's view. */
    mvk_raw_vkGetPhysicalDeviceMemoryProperties2(physical, out);
    vkGetPhysicalDeviceMemoryProperties(physical, &out->memoryProperties);
    if (c) {
        AcquireSRWLockExclusive(&c->lock);
        c->budget_known = TRUE;
        c->budget_tick = now;
        c->budget_generation = generation;
        c->budget = *budget;
        ReleaseSRWLockExclusive(&c->lock);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceLayerProperties(VkPhysicalDevice physical, uint32_t *count,
                                                                VkLayerProperties *properties)
{
    *count = 0;
    return VK_SUCCESS;
}

VkResult mvk_device_extensions(VkPhysicalDevice physical, VkExtensionProperties **list, uint32_t *count);

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(VkPhysicalDevice physical, const char *layer,
                                                                    uint32_t *count, VkExtensionProperties *out)
{
    if (layer)
        return VK_ERROR_LAYER_NOT_PRESENT;
    VkExtensionProperties *list;
    uint32_t n;
    VkResult r = mvk_device_extensions(physical, &list, &n);
    if (r != VK_SUCCESS)
        return r;
    return copy_properties(list, n, count, out);
}

/* host device extensions the protocol carries, queried once per physical device. */
VkResult mvk_device_extensions(VkPhysicalDevice physical, VkExtensionProperties **out, uint32_t *count)
{
    MvkPhysicalCache *c = physical_cache(physical);
    if (!c)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    AcquireSRWLockExclusive(&c->lock);
    if (c->extensions) {
        *out = c->extensions;
        *count = c->extension_count;
        ReleaseSRWLockExclusive(&c->lock);
        return VK_SUCCESS;
    }
    MvkEncoder *e = mvk_call_begin(MVK_OP_DEVICE_EXTENSIONS);
    mvk_put_u64(e, physical->obj.id);
    MvkDecoder *d = mvk_call_wait(e);
    VkResult r = d ? (VkResult)mvk_get_u32(d) : VK_ERROR_INITIALIZATION_FAILED;
    VkExtensionProperties *list = nullptr;
    uint32_t n = 0;
    if (r == VK_SUCCESS) {
        uint32_t host_count = mvk_get_u32(d);
        list = HeapAlloc(GetProcessHeap(), 0, (host_count + 1) * sizeof(*list));
        for (uint32_t i = 0; list && i < host_count; i++) {
            mvk_get_bytes(d, &list[n], sizeof(list[n]));
            if (strcmp(list[n].extensionName, VK_NV_INHERITED_VIEWPORT_SCISSOR_EXTENSION_NAME))
                n++;
        }
    }
    mvk_call_done(d);
    if (r == VK_SUCCESS && list) {
        c->extensions = list;
        c->extension_count = n;
        *out = list;
        *count = n;
    }
    ReleaseSRWLockExclusive(&c->lock);
    return r == VK_SUCCESS && !list ? VK_ERROR_OUT_OF_HOST_MEMORY : r;
}

/* ------------------------------------------------------------------ entry points */

static uint32_t VKAPI_CALL boot_adapter_index(VkPhysicalDevice physical)
{
    return physical->boot_index;
}

/* Private query for callers selecting ordinary imports before device creation. */
static uint32_t VKAPI_CALL importable_memory_types(VkPhysicalDevice physical)
{
    return physical->importable_types;
}

static const MvkProc *bsearch_proc(const char *name)
{
    size_t lo = 0, hi = mvk_proc_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int cmp = strcmp(mvk_procs[mid].name, name);
        if (cmp == 0)
            return &mvk_procs[mid];
        if (cmp < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return nullptr;
}

static PFN_vkVoidFunction find_proc(const char *name)
{
    if (!name)
        return nullptr;
    if (!strcmp(name, MVK_CHECKED_BIND_SPARSE))
        return (PFN_vkVoidFunction)mvk_queue_bind_sparse_checked;
    if (!strcmp(name, MVK_CHECKED_SUBMIT2))
        return (PFN_vkVoidFunction)mvk_queue_submit2_checked;
    if (!strcmp(name, MVK_D3D11_WAIT_PRESENT_SERIAL))
        return (PFN_vkVoidFunction)mvk_d3d11_wait_present_serial;
    if (!strcmp(name, MVK_D12_RESERVE_SLOT))
        return (PFN_vkVoidFunction)mvk_d12_reserve_slot;
    if (!strcmp(name, MVK_D12_RELEASE_SLOT))
        return (PFN_vkVoidFunction)mvk_d12_release_slot;
    if (!strcmp(name, MVK_D12_SUBMIT_STATUS))
        return (PFN_vkVoidFunction)mvk_d12_submit_status;
    if (!strcmp(name, MVK_D12_SUBMIT2))
        return (PFN_vkVoidFunction)mvk_d12_queue_submit2;
    if (!strcmp(name, MVK_D12_WAIT_SEMAPHORES))
        return (PFN_vkVoidFunction)mvk_d12_wait_semaphores;
    if (!strcmp(name, MVK_D12_PRESENT))
        return (PFN_vkVoidFunction)mvk_d12_present;
    if (!strcmp(name, "vkMimeGetImportableMemoryTypes"))
        return (PFN_vkVoidFunction)importable_memory_types;
    if (!strcmp(name, MVK_BOOT_ADAPTER_INDEX))
        return (PFN_vkVoidFunction)boot_adapter_index;
    const MvkProc *hit = bsearch_proc(name);
    if (hit)
        return hit->fn;
    for (const MvkProc *p = mvk_video_procs; p->name; p++)
        if (!strcmp(p->name, name))
            return p->fn;
    for (const MvkProc *p = mvk_share_procs; p->name; p++)
        if (!strcmp(p->name, name))
            return p->fn;
    for (const MvkProc *p = mvk_wsi_procs; p->name; p++)
        if (!strcmp(p->name, name))
            return p->fn;
    return nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char *name)
{
    if (!name)
        return nullptr;
    if (!strcmp(name, "vkGetInstanceProcAddr"))
        return (PFN_vkVoidFunction)vkGetInstanceProcAddr;
    /* without an instance, only the global commands resolve. */
    if (!instance && strcmp(name, "vkCreateInstance") && strcmp(name, "vkEnumerateInstanceVersion") &&
        strcmp(name, "vkEnumerateInstanceExtensionProperties") && strcmp(name, "vkEnumerateInstanceLayerProperties"))
        return nullptr;
    return find_proc(name);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char *name)
{
    return find_proc(name);
}

/*
 * the driver interface of the khronos loader. a program that ships its own vulkan-1.dll finds this one through the
 * VulkanDriverName of the adapter, see data/vulkan/vulkan-icd.json, and loads it as its driver. version 5 is the
 * last one that asks for nothing more than these: surfaces and vulkan 1.1 and later are the driver's. below version
 * 3 the loader makes the surfaces itself, which this driver cannot take.
 */
VKAPI_ATTR VkResult VKAPI_CALL vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t *version)
{
    if (*version < 3)
        return VK_ERROR_INCOMPATIBLE_DRIVER;
    if (*version > 5)
        *version = 5;
    return VK_SUCCESS;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance instance, const char *name)
{
    return vkGetInstanceProcAddr(instance, name);
}

/* tells the loader which commands it does not know take a physical device, the others it sends to a device. */
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetPhysicalDeviceProcAddr(VkInstance instance, const char *name)
{
    if (!name)
        return nullptr;
    const MvkProc *hit = bsearch_proc(name);
    return hit && hit->physical ? hit->fn : nullptr;
}
