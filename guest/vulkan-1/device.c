/*
 * devices and the objects the wire describes by hand: queues, memory, command
 * buffers and their streams, submission, synchronization, descriptor sets and
 * query results.
 */
#include "mvk_guest.h"
#include <mime/mvk_wsi_fifo.h>

void mvk_quarantine_id(uint64_t id);

/* ------------------------------------------------------------------ guest side maps */

/* maps wire ids to guest records, for objects the guest keeps state about. */
typedef struct MapEntry {
    uint64_t id;
    void *value;
} MapEntry;

typedef struct Map {
    SRWLOCK lock;
    MapEntry *entries;
    size_t size, used;
} Map;

static uint64_t mix(uint64_t v)
{
    v ^= v >> 33;
    v *= 0xff51afd7ed558ccdull;
    return v ^ (v >> 33);
}

static BOOL map_grow(Map *m)
{
    size_t old = m->size;
    MapEntry *prev = m->entries;
    size_t size = old ? old * 2 : 256;
    if (size < old || size > SIZE_MAX / sizeof(MapEntry))
        return FALSE;
    MapEntry *entries = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size * sizeof(MapEntry));
    if (!entries)
        return FALSE;
    m->size = size;
    m->entries = entries;
    size_t used = 0;
    for (size_t i = 0; i < old; i++)
        if (prev[i].id && prev[i].value) {
            size_t mask = size - 1;
            for (size_t at = mix(prev[i].id) & mask;; at = (at + 1) & mask)
                if (!entries[at].id) {
                    entries[at] = prev[i];
                    used++;
                    break;
                }
        }
    m->used = used;
    if (prev)
        HeapFree(GetProcessHeap(), 0, prev);
    return TRUE;
}

static BOOL map_put_locked(Map *m, uint64_t id, void *value)
{
    if (!id)
        return FALSE;
    if (m->used >= m->size / 2 && !map_grow(m))
        return FALSE;
    size_t mask = m->size - 1;
    for (size_t i = mix(id) & mask;; i = (i + 1) & mask) {
        if (!m->entries[i].id || m->entries[i].id == id) {
            if (!m->entries[i].id)
                m->used++;
            m->entries[i].id = id;
            m->entries[i].value = value;
            return TRUE;
        }
    }
}

static BOOL map_put(Map *m, uint64_t id, void *value)
{
    BOOL ok;
    AcquireSRWLockExclusive(&m->lock);
    ok = map_put_locked(m, id, value);
    ReleaseSRWLockExclusive(&m->lock);
    return ok;
}

static void *map_get(Map *m, uint64_t id)
{
    void *v = nullptr;
    AcquireSRWLockShared(&m->lock);
    if (m->size) {
        size_t mask = m->size - 1;
        for (size_t i = mix(id) & mask; m->entries[i].id; i = (i + 1) & mask)
            if (m->entries[i].id == id) {
                v = m->entries[i].value;
                break;
            }
    }
    ReleaseSRWLockShared(&m->lock);
    return v;
}

/* removal keeps the slot so probe chains stay whole; a later put reuses it. */
static void *map_replace(Map *m, uint64_t id, void *value)
{
    void *v = nullptr;
    AcquireSRWLockExclusive(&m->lock);
    if (m->size) {
        size_t mask = m->size - 1;
        for (size_t i = mix(id) & mask; m->entries[i].id; i = (i + 1) & mask)
            if (m->entries[i].id == id) {
                v = m->entries[i].value;
                m->entries[i].value = value;
                break;
            }
    }
    ReleaseSRWLockExclusive(&m->lock);
    return v;
}

static void *map_take(Map *m, uint64_t id)
{
    return map_replace(m, id, nullptr);
}

static void map_reset(Map *m)
{
    AcquireSRWLockExclusive(&m->lock);
    if (m->entries)
        HeapFree(GetProcessHeap(), 0, m->entries);
    m->entries = nullptr;
    m->size = 0;
    m->used = 0;
    ReleaseSRWLockExclusive(&m->lock);
}

static void *zalloc(size_t n)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n);
}

static void zfree(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

/* ------------------------------------------------------------------ devices and queues */

VkResult mvk_device_extensions(VkPhysicalDevice physical, VkExtensionProperties **list, uint32_t *count);

static VkResult create_device(VkPhysicalDevice physical, const VkDeviceCreateInfo *info, VkDevice *out,
                              uint64_t wsi_hint)
{
    *out = VK_NULL_HANDLE;
    VkExtensionProperties *list;
    uint32_t n;
    VkResult r = mvk_device_extensions(physical, &list, &n);
    if (r != VK_SUCCESS)
        return r;
    for (uint32_t i = 0; i < info->enabledExtensionCount; i++) {
        BOOL found = FALSE;
        for (uint32_t j = 0; j < n && !found; j++)
            found = !strcmp(list[j].extensionName, info->ppEnabledExtensionNames[i]);
        if (!found)
            return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    for (const VkBaseInStructure *s = info->pNext; s; s = s->pNext)
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INHERITED_VIEWPORT_SCISSOR_FEATURES_NV &&
            ((const VkPhysicalDeviceInheritedViewportScissorFeaturesNV *)s)->inheritedViewportScissor2D)
            return VK_ERROR_FEATURE_NOT_PRESENT;

    VkDevice device = zalloc(sizeof(*device));
    if (!device)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    device->obj.loader_magic = MVK_LOADER_MAGIC;
    device->obj.id = mvk_new_id();
    device->physical = physical;
    MvkEncoder *e = mvk_call_begin(MVK_OP_CREATE_DEVICE);
    if (!e) {
        mvk_free_id(device->obj.id);
        zfree(device);
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    mvk_put_u64(e, physical->obj.id);
    mvk_put_u64(e, device->obj.id);
    mvk_put_VkDeviceCreateInfo(e, info);
    uint32_t queues = 0;
    for (uint32_t i = 0; i < info->queueCreateInfoCount; i++)
        queues += info->pQueueCreateInfos[i].queueCount;
    mvk_put_u32(e, queues);
    for (uint32_t i = 0; i < info->queueCreateInfoCount; i++) {
        const VkDeviceQueueCreateInfo *q = &info->pQueueCreateInfos[i];
        for (uint32_t k = 0; k < q->queueCount; k++) {
            struct VkQueue_T *queue = zalloc(sizeof(*queue));
            if (!queue) {
                while (device->queues) {
                    struct VkQueue_T *old = device->queues;
                    device->queues = old->next;
                    mvk_free_id(old->obj.id);
                    zfree(old);
                }
                mvk_free_id(device->obj.id);
                zfree(device);
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
            queue->obj.loader_magic = MVK_LOADER_MAGIC;
            queue->obj.id = mvk_new_id();
            queue->device = device;
            queue->family = q->queueFamilyIndex;
            queue->index = k;
            queue->flags = q->flags;
            queue->next = device->queues;
            device->queues = queue;
            mvk_put_u32(e, q->queueFamilyIndex);
            mvk_put_u32(e, k);
            mvk_put_u64(e, queue->obj.id);
        }
    }
    if (wsi_hint)
        mvk_put_wsi_hint(e, wsi_hint);
    MvkDecoder *d = mvk_call_wait(e);
    r = d ? (VkResult)mvk_get_u32(d) : VK_ERROR_INITIALIZATION_FAILED;
    if (r == VK_SUCCESS && physical->vram_types)
        device->vram_types = mvk_get_u32(d) & physical->vram_types;
    mvk_call_done(d);
    if (r != VK_SUCCESS) {
        while (device->queues) {
            struct VkQueue_T *q = device->queues;
            device->queues = q->next;
            mvk_free_id(q->obj.id);
            zfree(q);
        }
        mvk_free_id(device->obj.id);
        zfree(device);
        return r;
    }
    *out = device;
    return VK_SUCCESS;
}

static void free_device_cache(MvkDeviceCache *c);
static void cleanup_command_pools(VkDevice device);
static void cleanup_descriptor_pools(VkDevice device);

VKAPI_ATTR VkResult VKAPI_CALL vkCreateDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo *info,
                                              const VkAllocationCallbacks *allocator, VkDevice *out)
{
    return create_device(physical, info, out, 0);
}

VKAPI_ATTR VkResult VKAPI_CALL mvk_create_d3d11_device(VkPhysicalDevice physical, const VkDeviceCreateInfo *info,
                                                     const VkAllocationCallbacks *allocator, VkDevice *out)
{
    return create_device(physical, info, out, MVK_D3D11_FIFO_HINT);
}

VKAPI_ATTR VkResult VKAPI_CALL mvk_create_d3d12_device(VkPhysicalDevice physical, const VkDeviceCreateInfo *info,
                                                       const VkAllocationCallbacks *allocator, VkDevice *out)
{
    return create_device(physical, info, out, MVK_D3D12_PRESENT_HINT);
}
VKAPI_ATTR void VKAPI_CALL vkDestroyDevice(VkDevice device, const VkAllocationCallbacks *allocator)
{
    if (!device)
        return;
    for (struct VkQueue_T *q = device->queues; q; q = q->next)
        if (q->fence_state > 0)
            vkDestroySemaphore(device, (VkSemaphore)q->fence_timeline, nullptr);
    MvkEncoder *e = mvk_call_begin(MVK_OP_DESTROY_DEVICE);
    if (e)
        mvk_put_u64(e, device->obj.id);
    /* This request has no reply. Ring order protects subsequent ID reuse. */
    if ((!e || !mvk_call_end(e)) && !mvk_lost())
        return;
    cleanup_command_pools(device);
    cleanup_descriptor_pools(device);
    while (device->queues) {
        struct VkQueue_T *q = device->queues;
        device->queues = q->next;
        zfree(q);
    }
    free_device_cache(device->cache);
    zfree(device);
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue *out)
{
    *out = nullptr;
    for (struct VkQueue_T *q = device->queues; q; q = q->next)
        if (q->family == family && q->index == index && !q->flags) {
            *out = q;
            return;
        }
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceQueue2(VkDevice device, const VkDeviceQueueInfo2 *info, VkQueue *out)
{
    *out = nullptr;
    for (struct VkQueue_T *q = device->queues; q; q = q->next)
        if (q->family == info->queueFamilyIndex && q->index == info->queueIndex && q->flags == info->flags) {
            *out = q;
            return;
        }
}

/* ------------------------------------------------------------------ memory */

typedef struct Memory {
    void *base; /* imported RAM or placed memory, NULL for an unmappable type */
    VkDeviceSize size;
    BOOL vram;
    uint64_t pa;
    VkDevice device;
} Memory;

static Map g_memory;

VKAPI_ATTR VkResult VKAPI_CALL vkAllocateMemory(VkDevice device, const VkMemoryAllocateInfo *info,
                                                const VkAllocationCallbacks *allocator, VkDeviceMemory *out)
{
    VkPhysicalDevice physical = device->physical;
    *out = VK_NULL_HANDLE;
    if (info->memoryTypeIndex >= physical->memory.memoryTypeCount)
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    uint32_t type = 1u << info->memoryTypeIndex;
    BOOL placed = (physical->vram_types & type) != 0;
    if (placed && (!(device->vram_types & type) || __atomic_load_n(&device->vram_failed, __ATOMIC_ACQUIRE)))
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    VkMemoryPropertyFlags flags = physical->memory.memoryTypes[info->memoryTypeIndex].propertyFlags;
    Memory *m = zalloc(sizeof(*m));
    if (!m)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    m->size = info->allocationSize;
    ULONG64 pa = 0;
    VkDeviceSize span = 0;
    m->vram = placed;
    if (m->vram || (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
        span = (info->allocationSize + 0xFFFF) & ~(VkDeviceSize)0xFFFF;
        if (span && span >= info->allocationSize && (SIZE_T)span == span)
            m->base = mvk_block_alloc((SIZE_T)span | (m->vram ? MVK_BLOCK_VRAM : 0), &pa);
        if (!m->base || (placed && !pa)) {
            if (m->base)
                mvk_block_free(m->base);
            VkResult failed = m->vram ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_ERROR_OUT_OF_HOST_MEMORY;
            zfree(m);
            return failed;
        }
        m->pa = pa;
        m->device = device;
    }
    uint64_t id = mvk_new_id();
    if (!map_put(&g_memory, id, m)) {
        if (m->base)
            mvk_block_free(m->base);
        zfree(m);
        mvk_free_id(id);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    MvkEncoder *e = mvk_call_begin(MVK_OP_ALLOCATE_MEMORY);
    VkResult r = VK_ERROR_OUT_OF_HOST_MEMORY;
    if (e) {
        mvk_put_u64(e, id);
        mvk_put_VkMemoryAllocateInfo(e, info);
        mvk_put_u64(e, pa);
        mvk_put_u64(e, span);
        MvkDecoder *d = mvk_call_wait(e);
        if (d)
            r = (VkResult)mvk_get_u32(d);
        else if (!e->overflow)
            r = VK_ERROR_DEVICE_LOST;
        mvk_call_done(d);
    }
    if (r != VK_SUCCESS) {
        map_take(&g_memory, id);
        if (m->vram && r == VK_ERROR_MEMORY_MAP_FAILED) {
            /* Do not affect another device or descriptor writes to live placements. */
            __atomic_store_n(&device->vram_failed, TRUE, __ATOMIC_RELEASE);
            r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
        if (m->base)
            mvk_block_free(m->base);
        zfree(m);
        mvk_free_id(id);
        return r;
    }
    mvk_memory_changed();
    *out = (VkDeviceMemory)id;
    return VK_SUCCESS;
}

static VkResult free_host_memory(VkDeviceMemory memory)
{
    MvkEncoder *e = mvk_call_begin(MVK_OP_FREE_MEMORY);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u64(e, (uint64_t)memory);
    return mvk_call_result(e);
}

/* imported from another process's device, so the guest cannot map it. */
VkResult mvk_memory_imported(VkDeviceMemory memory, VkDeviceSize size)
{
    Memory *m = zalloc(sizeof(*m));
    if (m)
        m->size = size;
    if (!m || !map_put(&g_memory, (uint64_t)memory, m)) {
        zfree(m);
        if (free_host_memory(memory) != VK_SUCCESS && !mvk_lost())
            mvk_quarantine_id((uint64_t)memory);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    mvk_memory_changed();
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkFreeMemory(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks *allocator)
{
    if (!memory)
        return;
    /* Keep both the placement and the map entry across a failed submission. */
    if (free_host_memory(memory) != VK_SUCCESS && !mvk_lost())
        return;
    Memory *m = map_take(&g_memory, (uint64_t)memory);
    if (!m)
        return;
    mvk_memory_changed();
    if (m->base)
        mvk_block_free(m->base);
    zfree(m);
    mvk_free_id((uint64_t)memory);
}

VKAPI_ATTR VkResult VKAPI_CALL vkMapMemory(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset,
                                           VkDeviceSize size, VkMemoryMapFlags flags, void **data)
{
    Memory *m = map_get(&g_memory, (uint64_t)memory);
    if (!m || !m->base) {
        *data = nullptr;
        return VK_ERROR_MEMORY_MAP_FAILED;
    }
    *data = (uint8_t *)m->base + offset;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkMapMemory2(VkDevice device, const VkMemoryMapInfo *info, void **data)
{
    return vkMapMemory(device, info->memory, info->offset, info->size, info->flags, data);
}

VKAPI_ATTR void VKAPI_CALL vkUnmapMemory(VkDevice device, VkDeviceMemory memory)
{
}

VKAPI_ATTR VkResult VKAPI_CALL vkUnmapMemory2(VkDevice device, const VkMemoryUnmapInfo *info)
{
    return VK_SUCCESS;
}

/* guest and host share the same ram, so there is nothing to flush or invalidate. */
VKAPI_ATTR VkResult VKAPI_CALL vkFlushMappedMemoryRanges(VkDevice device, uint32_t count,
                                                         const VkMappedMemoryRange *ranges)
{
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkInvalidateMappedMemoryRanges(VkDevice device, uint32_t count,
                                                              const VkMappedMemoryRange *ranges)
{
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceMemoryCommitment(VkDevice device, VkDeviceMemory memory, VkDeviceSize *bytes)
{
    Memory *m = map_get(&g_memory, (uint64_t)memory);
    *bytes = m ? m->size : 0;
}

/* ------------------------------------------------------------------ command buffer streams */

#define STREAM_BLOCK (4u << 20)

typedef struct Chunk {
    struct Chunk *next;
    MvkStreamChunk *memory;
    uint64_t pa;
    uint64_t serial; /* the call the host read it in. */
} Chunk;

/* free chunks of every device, and chunks the host has yet to read. */
static SRWLOCK g_chunk_lock = SRWLOCK_INIT;
static Chunk *g_free_chunks, *g_pending_chunks;

static Chunk *chunk_alloc(void)
{
    AcquireSRWLockExclusive(&g_chunk_lock);
    if (g_pending_chunks) {
        /* chunks the host read are free again. */
        extern uint64_t mvk_done_serial(void);
        uint64_t done = mvk_done_serial();
        for (Chunk **link = &g_pending_chunks; *link;) {
            Chunk *c = *link;
            if (c->serial <= done) {
                *link = c->next;
                c->next = g_free_chunks;
                g_free_chunks = c;
            } else {
                link = &c->next;
            }
        }
    }
    if (!g_free_chunks) {
        ULONG64 pa;
        uint8_t *block = mvk_block_alloc(STREAM_BLOCK, &pa);
        for (uint32_t i = 0; block && i < STREAM_BLOCK / MVK_STREAM_CHUNK; i++) {
            Chunk *c = zalloc(sizeof(*c));
            if (!c)
                break;
            c->memory = (MvkStreamChunk *)(block + (size_t)i * MVK_STREAM_CHUNK);
            c->pa = pa + (uint64_t)i * MVK_STREAM_CHUNK;
            c->next = g_free_chunks;
            g_free_chunks = c;
        }
    }
    Chunk *c = g_free_chunks;
    if (c)
        g_free_chunks = c->next;
    ReleaseSRWLockExclusive(&g_chunk_lock);
    if (c) {
        c->next = nullptr;
        c->memory->next_pa = 0;
        c->memory->used = 0;
        c->memory->pad = 0;
    }
    return c;
}

typedef struct Stream {
    Chunk *first, *cur;
    uint64_t read_serial; /* the call the host reads the stream in, 0 while recording. */
} Stream;

static Stream *stream_of(VkCommandBuffer buffer)
{
    return buffer->stream;
}

/* chunks are reused once the host read them. */
static void stream_release(Stream *s)
{
    if (!s->first)
        return;
    AcquireSRWLockExclusive(&g_chunk_lock);
    for (Chunk *c = s->first, *next; c; c = next) {
        next = c->next;
        c->serial = s->read_serial ? s->read_serial : 0;
        if (s->read_serial) {
            c->next = g_pending_chunks;
            g_pending_chunks = c;
        } else {
            c->next = g_free_chunks;
            g_free_chunks = c;
        }
    }
    ReleaseSRWLockExclusive(&g_chunk_lock);
    s->first = s->cur = nullptr;
    s->read_serial = 0;
}

/* reuses a completed stream chain in place to avoid lock and alloc churn. */
static void stream_reset_reuse(VkCommandBuffer buffer, Stream *s)
{
    if (!s)
        return;
    if (s->first && (!s->read_serial || s->read_serial <= mvk_done_serial())) {
        s->first->memory->next_pa = 0;
        s->first->memory->used = 0;
        s->first->memory->pad = 0;
        s->cur = s->first;
        s->read_serial = 0;
        buffer->cur_chunk = s->first->memory;
        return;
    }
    stream_release(s);
    buffer->cur_chunk = nullptr;
}

static Chunk *stream_advance(VkCommandBuffer buffer, Stream *s)
{
    Chunk *c = s->cur;
    if (c && c->next) {
        Chunk *next = c->next;
        next->memory->next_pa = 0;
        next->memory->used = 0;
        next->memory->pad = 0;
        c->memory->next_pa = next->pa;
        s->cur = next;
        buffer->cur_chunk = next->memory;
        return next;
    }
    Chunk *next = chunk_alloc();
    if (!next)
        return nullptr;
    if (c) {
        c->next = next;
        c->memory->next_pa = next->pa;
    } else {
        s->first = next;
    }
    s->cur = next;
    buffer->cur_chunk = next->memory;
    return next;
}

static void stream_append(VkCommandBuffer buffer, const uint8_t *data, size_t n)
{
    Stream *s = stream_of(buffer);
    if (!s)
        return;
    const size_t cap = MVK_STREAM_CHUNK - sizeof(MvkStreamChunk);
    if (n <= cap) {
        Chunk *c = s->cur;
        size_t room = c ? cap - c->memory->used : 0;
        if (room < n) {
            c = stream_advance(buffer, s);
            if (!c) {
                buffer->record_failed = 1;
                mvk_log("vulkan: out of command stream memory");
                return;
            }
        }
        memcpy((uint8_t *)(c->memory + 1) + c->memory->used, data, n);
        c->memory->used += (uint32_t)n;
        buffer->bytes += n;
        return;
    }
    while (n) {
        Chunk *c = s->cur;
        size_t room = c ? cap - c->memory->used : 0;
        if (!room) {
            c = stream_advance(buffer, s);
            if (!c) {
                buffer->record_failed = 1;
                mvk_log("vulkan: out of command stream memory");
                return;
            }
            room = cap;
        }
        c->memory->pad |= MVK_CHUNK_SPANNED;
        size_t take = n < room ? n : room;
        memcpy((uint8_t *)(c->memory + 1) + c->memory->used, data, take);
        c->memory->used += (uint32_t)take;
        buffer->bytes += take;
        data += take;
        n -= take;
    }
}

/* The two direct draws have fixed-size wire records. A draw remains one
 * command, including its arguments and the normal eight-byte alignment. */
static inline void record_direct_draw(VkCommandBuffer buffer, const uint32_t *record, size_t size)
{
    if (!buffer || !buffer->recording || buffer->record_failed || !buffer->stream)
        return;
    Chunk *chunk = buffer->stream->cur;
    if (chunk && size <= MVK_STREAM_CHUNK - sizeof(MvkStreamChunk) - chunk->memory->used) {
        uint8_t *dst = (uint8_t *)(chunk->memory + 1) + chunk->memory->used;
        MVK_COPY(dst, record, size);
        chunk->memory->used += (uint32_t)size;
        buffer->bytes += size;
    } else {
        stream_append(buffer, (const uint8_t *)record, size);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdDraw(VkCommandBuffer commandBuffer, uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance)
{
    const uint32_t record[] = {MVK_OP_vkCmdDraw, 24, vertexCount, instanceCount, firstVertex, firstInstance};
    static_assert(sizeof(record) == 24 && sizeof(MvkStreamCommand) == 8);
    record_direct_draw(commandBuffer, record, sizeof(record));
}

VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndexed(VkCommandBuffer commandBuffer, uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t vertexOffset, uint32_t firstInstance)
{
    const uint32_t record[] = {MVK_OP_vkCmdDrawIndexed, 32, indexCount, instanceCount, firstIndex,
                               (uint32_t)vertexOffset, firstInstance, 0};
    static_assert(sizeof(record) == 32);
    record_direct_draw(commandBuffer, record, sizeof(record));
}

static int cmd_grow(MvkEncoder *e, size_t n)
{
    VkCommandBuffer buffer = e->owner;
    size_t used = e->start ? (size_t)(e->p - e->start) : 0;
    if (used > UINT32_MAX - 64u || n > UINT32_MAX - 64u - used)
        return 0;
    size_t want = buffer->scratch_size ? buffer->scratch_size : 4096;
    while (want < used + n + 64) {
        if (want > SIZE_MAX / 2)
            return 0;
        want *= 2;
    }
    uint8_t *scratch = HeapAlloc(GetProcessHeap(), 0, want);
    if (!scratch)
        return 0;
    if (buffer->scratch) {
        memcpy(scratch, buffer->scratch, used);
        HeapFree(GetProcessHeap(), 0, buffer->scratch);
    }
    buffer->scratch = scratch;
    buffer->scratch_size = want;
    e->start = scratch;
    e->p = scratch + used;
    e->end = scratch + want;
    return 1;
}

/* Begin follows the call header and buffer id. Its relative alignments
 * must match those of the generated codec at that offset. Reserve space
 * for the stream address and size that follow the aligned begin bytes. */
static_assert((sizeof(MvkCallHeader) + sizeof(uint64_t)) % 8 == 0);
#define BEGIN_LIMIT ((MVK_MAX_CALL - sizeof(MvkCallHeader) - 3 * sizeof(uint64_t)) & ~(size_t)7)

/* The generated encoder recurses through pNext and multiplies counts by
 * four in size_t. Check the supported inheritance nodes before encoding,
 * including on i686. Unknown nodes must not silently drop required state. */
static int valid_inheritance_chain(const VkBaseInStructure *node)
{
    unsigned depth = 0;
    for (; node; node = node->pNext) {
        if (++depth > 16)
            return 0;
        uint32_t count = 0;
        switch (node->sType) {
        case VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_CONDITIONAL_RENDERING_INFO_EXT:
        case VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDER_PASS_TRANSFORM_INFO_QCOM:
        case VK_STRUCTURE_TYPE_MULTIVIEW_PER_VIEW_ATTRIBUTES_INFO_NVX:
            break;
        case VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO: {
            const VkCommandBufferInheritanceRenderingInfo *r = (const void *)node;
            count = r->colorAttachmentCount;
            if (count && !r->pColorAttachmentFormats)
                return 0;
            break;
        }
        case VK_STRUCTURE_TYPE_CUSTOM_RESOLVE_CREATE_INFO_EXT: {
            const VkCustomResolveCreateInfoEXT *r = (const void *)node;
            count = r->colorAttachmentCount;
            if (count && !r->pColorAttachmentFormats)
                return 0;
            break;
        }
        case VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_DESCRIPTOR_HEAP_INFO_EXT: {
            const VkCommandBufferInheritanceDescriptorHeapInfoEXT *h = (const void *)node;
            /* Both optional heap records have chains of their own. */
            if ((h->pSamplerHeapBindInfo && h->pSamplerHeapBindInfo->pNext) ||
                (h->pResourceHeapBindInfo && h->pResourceHeapBindInfo->pNext))
                return 0;
            break;
        }
        case VK_STRUCTURE_TYPE_ATTACHMENT_SAMPLE_COUNT_INFO_AMD: {
            const VkAttachmentSampleCountInfoAMD *a = (const void *)node;
            count = a->colorAttachmentCount;
            if (count && !a->pColorAttachmentSamples)
                return 0;
            break;
        }
        case VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_LOCATION_INFO: {
            const VkRenderingAttachmentLocationInfo *a = (const void *)node;
            count = a->colorAttachmentCount;
            if (count && !a->pColorAttachmentLocations)
                return 0;
            break;
        }
        case VK_STRUCTURE_TYPE_RENDERING_INPUT_ATTACHMENT_INDEX_INFO: {
            const VkRenderingInputAttachmentIndexInfo *a = (const void *)node;
            /* The color indices are optional, even for a nonzero count. */
            count = a->colorAttachmentCount;
            break;
        }
        case VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_VIEWPORT_SCISSOR_INFO_NV: {
            const VkCommandBufferInheritanceViewportScissorInfoNV *v = (const void *)node;
            /* The local codec transfers at most one viewport. */
            if (v->viewportDepthCount != (v->pViewportDepths ? 1u : 0u))
                return 0;
            break;
        }
        default:
            return 0;
        }
        if (count > BEGIN_LIMIT / sizeof(uint32_t))
            return 0;
    }
    return 1;
}

static int begin_grow(MvkEncoder *e, size_t n)
{
    VkCommandBuffer buffer = e->owner;
    size_t used = (size_t)(e->p - e->start);
    if (used > BEGIN_LIMIT || n > BEGIN_LIMIT - used)
        return 0;
    size_t want = (size_t)(e->end - e->start);
    while (want < used + n)
        want = want > BEGIN_LIMIT / 2 ? BEGIN_LIMIT : want * 2;
    uint8_t *copy = HeapAlloc(GetProcessHeap(), 0, want);
    if (!copy)
        return 0;
    memcpy(copy, e->start, used);
    zfree(buffer->begin_heap);
    buffer->begin_heap = copy;
    buffer->begin_capacity = want;
    e->start = copy;
    e->p = copy + used;
    e->end = copy + want;
    return 1;
}

/* a record that outgrows the chunk continues in scratch memory. */
int mvk_cmd_spill(MvkEncoder *e, size_t n)
{
    VkCommandBuffer buffer = e->owner;
    if (!buffer->in_place)
        return cmd_grow(e, n);
    size_t used = (size_t)(e->p - e->start);
    MvkEncoder scratch = {buffer->scratch, buffer->scratch, buffer->scratch, 0, buffer, cmd_grow};
    if (n > UINT32_MAX - 64u - used)
        return 0;
    if (!buffer->scratch || buffer->scratch_size < used + n + 64) {
        scratch.p = scratch.start;
        if (!cmd_grow(&scratch, used + n))
            return 0;
    }
    memcpy(buffer->scratch, e->start, used);
    e->start = buffer->scratch;
    e->p = buffer->scratch + used;
    e->end = buffer->scratch + buffer->scratch_size;
    e->grow = cmd_grow;
    buffer->in_place = 0;
    return 1;
}

/* slow path when the stream has no chunk yet or the current chunk is nearly full. */
MvkEncoder *mvk_cmd_begin_slow(VkCommandBuffer buffer, uint32_t op)
{
    if (!buffer || !buffer->recording || buffer->record_failed || !buffer->stream)
        return nullptr;
    Stream *s = buffer->stream;
    Chunk *c = s->cur;
    size_t room = c ? MVK_STREAM_CHUNK - sizeof(MvkStreamChunk) - c->memory->used : 0;
    if (room < 256u) {
        Chunk *next = stream_advance(buffer, s);
        if (next) {
            c = next;
            room = MVK_STREAM_CHUNK - sizeof(MvkStreamChunk);
        }
    }
    if (room >= 256u) {
        uint8_t *at = (uint8_t *)(c->memory + 1) + c->memory->used;
        buffer->enc = (MvkEncoder){at, at, at + room, 0, buffer, mvk_cmd_spill};
        buffer->in_place = 1;
    } else {
        if (!buffer->scratch) {
            buffer->enc = (MvkEncoder){0};
            buffer->enc.owner = buffer;
            if (!cmd_grow(&buffer->enc, 4096)) {
                buffer->record_failed = 1;
                return nullptr;
            }
        }
        buffer->enc = (MvkEncoder){buffer->scratch, buffer->scratch, buffer->scratch + buffer->scratch_size, 0,
                                   buffer, cmd_grow};
        buffer->in_place = 0;
    }
    MvkStreamCommand *h = mvk_reserve(&buffer->enc, sizeof(MvkStreamCommand), 8);
    if (h)
        h->op = op;
    return &buffer->enc;
}

void mvk_cmd_end_slow(VkCommandBuffer buffer, MvkEncoder *e)
{
    mvk_align(e, 8);
    if (e->overflow) {
        buffer->record_failed = 1;
        mvk_log("vulkan: a recorded command does not fit");
        return;
    }
    MvkStreamCommand *h = (MvkStreamCommand *)e->start;
    h->size = (uint32_t)(e->p - e->start);
    if (buffer->in_place) {
        buffer->cur_chunk->used += h->size;
        buffer->bytes += h->size;
    } else {
        stream_append(buffer, e->start, h->size);
    }
}

/* ------------------------------------------------------------------ command pools and buffers */

typedef struct Pool {
    VkDevice device;
    uint64_t id;
    struct Pool *next;
    VkCommandBuffer buffers;
} Pool;

static Map g_pools;
static volatile LONG g_recording_cbs;

VKAPI_ATTR void VKAPI_CALL vkDestroyCommandPool(VkDevice device, VkCommandPool pool,
                                                const VkAllocationCallbacks *allocator);

/* Keep the generated request format and require a matching driver result. */
static VkResult create_pool_or_layout(VkDevice device, uint32_t op, const void *info, uint64_t *out)
{
    MvkEncoder *e = mvk_call_begin(op);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u64(e, device->obj.id);
    mvk_put_u32(e, 1);
    if (op == MVK_OP_vkCreateCommandPool)
        mvk_put_VkCommandPoolCreateInfo(e, info);
    else
        mvk_put_VkDescriptorSetLayoutCreateInfo(e, info);
    uint64_t id = mvk_new_id();
    mvk_put_u64(e, id);
    VkResult result = mvk_call_result(e);
    if (result == VK_SUCCESS)
        *out = id;
    else
        mvk_free_id(id);
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateCommandPool(VkDevice device, const VkCommandPoolCreateInfo *info,
                                                   const VkAllocationCallbacks *allocator, VkCommandPool *pool)
{
    *pool = VK_NULL_HANDLE;
    Pool *p = zalloc(sizeof(*p));
    if (!p)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    VkResult r = create_pool_or_layout(device, MVK_OP_vkCreateCommandPool, info, (uint64_t *)pool);
    if (r != VK_SUCCESS) {
        zfree(p);
        return r;
    }
    p->device = device;
    p->id = (uint64_t)*pool;
    if (!map_put(&g_pools, p->id, p)) {
        vkDestroyCommandPool(device, *pool, allocator);
        *pool = VK_NULL_HANDLE;
        zfree(p);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    return VK_SUCCESS;
}

static void forget_buffer(VkCommandBuffer buffer)
{
    if (buffer->recording) {
        buffer->recording = 0;
        InterlockedDecrement(&g_recording_cbs);
    }
    Stream *s = buffer->stream;
    if (s) {
        stream_release(s);
        zfree(s);
    }
    zfree(buffer->scratch);
    zfree(buffer->begin_heap);
    mvk_free_id(buffer->obj.id);
    zfree(buffer);
}

static void forget_command_pool(Pool *p)
{
    while (p->buffers) {
        VkCommandBuffer b = p->buffers;
        p->buffers = b->pool_next;
        forget_buffer(b);
    }
    mvk_free_id(p->id);
    zfree(p);
}

static void cleanup_command_pools(VkDevice device)
{
    /* Detach in one pass, then release streams and IDs outside the map lock. */
    Pool *pending = nullptr;
    AcquireSRWLockExclusive(&g_pools.lock);
    for (size_t i = 0; i < g_pools.size; i++) {
        Pool *p = g_pools.entries[i].value;
        if (p && p->device == device) {
            g_pools.entries[i].value = nullptr;
            p->next = pending;
            pending = p;
        }
    }
    ReleaseSRWLockExclusive(&g_pools.lock);
    while (pending) {
        Pool *p = pending;
        pending = p->next;
        forget_command_pool(p);
    }
}

/* Teardown must reach the ring before IDs are reused, even on a thread without TLS scratch. */
static MvkEncoder object_call(uint8_t *data, size_t size, uint32_t op, uint64_t id)
{
    MvkEncoder e = {data, data + sizeof(MvkCallHeader), data + size};
    ((MvkCallHeader *)data)->op = op;
    mvk_put_u64(&e, id);
    return e;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyCommandPool(VkDevice device, VkCommandPool pool,
                                                const VkAllocationCallbacks *allocator)
{
    if (!pool || !mvk_connect())
        return;
    alignas(8) uint8_t data[sizeof(MvkCallHeader) + sizeof(uint64_t)];
    MvkEncoder e = object_call(data, sizeof(data), MVK_OP_DESTROY_COMMAND_POOL, (uint64_t)pool);
    VkResult result = mvk_call_result(&e);
    if (result != VK_SUCCESS && !mvk_lost())
        return;
    Pool *p = map_take(&g_pools, (uint64_t)pool);
    if (p)
        forget_command_pool(p);
    else
        mvk_free_id((uint64_t)pool); /* Rollback after map insertion failed. */
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetCommandPool(VkDevice device, VkCommandPool pool, VkCommandPoolResetFlags flags)
{
    Pool *p = map_get(&g_pools, (uint64_t)pool);
    BOOL single = p && p->buffers && !p->buffers->pool_next;
    MvkEncoder *e = mvk_call_begin(MVK_OP_RESET_COMMAND_POOL);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u64(e, (uint64_t)pool);
    mvk_put_u32(e, flags);
    VkResult result = mvk_call_result(e);
    if (result != VK_SUCCESS)
        return result;
    for (VkCommandBuffer b = p ? p->buffers : nullptr; b; b = b->pool_next) {
        Stream *s = stream_of(b);
        if (s) {
            if (single) {
                stream_reset_reuse(b, s);
            } else {
                stream_release(s);
                b->cur_chunk = nullptr;
            }
        }
        if (b->recording) {
            b->recording = 0;
            InterlockedDecrement(&g_recording_cbs);
        }
        b->bytes = 0;
        b->begin_size = 0;
        b->record_failed = 0;
    }
    return result;
}

static void discard_command_buffers(VkCommandBuffer *out, uint32_t allocated, uint32_t count)
{
    for (uint32_t i = 0; i < allocated; i++)
        forget_buffer(out[i]);
    memset(out, 0, (size_t)count * sizeof(*out));
}

VKAPI_ATTR VkResult VKAPI_CALL vkAllocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo *info,
                                                        VkCommandBuffer *out)
{
    Pool *p = map_get(&g_pools, (uint64_t)info->commandPool);
    for (uint32_t i = 0; i < info->commandBufferCount; i++) {
        VkCommandBuffer b = zalloc(sizeof(*b));
        Stream *s = zalloc(sizeof(*s));
        if (!b || !s) {
            zfree(b);
            zfree(s);
            discard_command_buffers(out, i, info->commandBufferCount);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        b->obj.loader_magic = MVK_LOADER_MAGIC;
        b->obj.id = mvk_new_id();
        b->device = device;
        b->pool = (uint64_t)info->commandPool;
        b->level = info->level;
        b->stream = s;
        out[i] = b;
    }
    MvkEncoder *e = mvk_call_begin(MVK_OP_ALLOCATE_COMMAND_BUFFERS);
    if (e) {
        mvk_put_VkCommandBufferAllocateInfo(e, info);
        for (uint32_t i = 0; i < info->commandBufferCount; i++)
            mvk_put_u64(e, out[i]->obj.id);
    }
    if (!e || e->overflow) {
        discard_command_buffers(out, info->commandBufferCount, info->commandBufferCount);
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkResult result = mvk_call_result(e);
    if (result != VK_SUCCESS) {
        discard_command_buffers(out, info->commandBufferCount, info->commandBufferCount);
        return result;
    }
    for (uint32_t i = 0; p && i < info->commandBufferCount; i++) {
        out[i]->pool_next = p->buffers;
        p->buffers = out[i];
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkFreeCommandBuffers(VkDevice device, VkCommandPool pool, uint32_t count,
                                                const VkCommandBuffer *buffers)
{
    if (!pool || !buffers || !count || !mvk_connect())
        return;
    /* Pool ID, padded count and at most one batch of non-null IDs. */
    enum { BATCH = 64 };
    alignas(8) uint8_t data[sizeof(MvkCallHeader) + (2 + BATCH) * sizeof(uint64_t)];
    Pool *p = map_get(&g_pools, (uint64_t)pool);
    for (uint32_t first = 0; first < count;) {
        uint32_t end = count - first > BATCH ? first + BATCH : count;
        uint32_t n = 0;
        for (uint32_t i = first; i < end; i++)
            n += buffers[i] != nullptr;
        if (n) {
            MvkEncoder e = object_call(data, sizeof(data), MVK_OP_FREE_COMMAND_BUFFERS, (uint64_t)pool);
            mvk_put_u32(&e, n);
            for (uint32_t i = first; i < end; i++)
                if (buffers[i])
                    mvk_put_u64(&e, buffers[i]->obj.id);
            VkResult result = mvk_call_result(&e);
            if (result != VK_SUCCESS && !mvk_lost())
                return;
            /* Later batches may fail independently. Retire each completed batch now. */
            for (uint32_t i = first; i < end; i++) {
                VkCommandBuffer b = buffers[i];
                if (!b)
                    continue;
                for (VkCommandBuffer *link = p ? &p->buffers : nullptr; link && *link; link = &(*link)->pool_next)
                    if (*link == b) {
                        *link = b->pool_next;
                        break;
                    }
                forget_buffer(b);
            }
        }
        first = end;
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkBeginCommandBuffer(VkCommandBuffer buffer, const VkCommandBufferBeginInfo *info)
{
    if (!buffer || !info || buffer->recording)
        return VK_ERROR_INITIALIZATION_FAILED;
    Stream *s = stream_of(buffer);
    if (s)
        stream_reset_reuse(buffer, s);
    buffer->bytes = 0;
    buffer->begin_size = 0;
    buffer->record_failed = 0;

    /* Preserve the existing outer-chain policy. Only a secondary buffer
     * consumes inheritance, and the application owns it only until return. */
    VkCommandBufferBeginInfo begin = *info;
    begin.pNext = nullptr;
    if (buffer->level != VK_COMMAND_BUFFER_LEVEL_SECONDARY)
        begin.pInheritanceInfo = nullptr;
    else if (begin.pInheritanceInfo && !valid_inheritance_chain(begin.pInheritanceInfo->pNext))
        return VK_ERROR_INITIALIZATION_FAILED;

    uint8_t *data = buffer->begin_heap ? buffer->begin_heap : buffer->begin;
    size_t capacity = buffer->begin_heap ? buffer->begin_capacity : sizeof(buffer->begin);
    MvkEncoder e = {data, data, data + capacity, 0, buffer, begin_grow};
    mvk_put_VkCommandBufferBeginInfo(&e, &begin);
    if (e.overflow)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    buffer->begin_size = (uint32_t)(e.p - e.start);
    buffer->recording = 1;
    InterlockedIncrement(&g_recording_cbs);
    return VK_SUCCESS;
}

/* the host records the whole buffer from its stream here. */
VKAPI_ATTR VkResult VKAPI_CALL vkEndCommandBuffer(VkCommandBuffer buffer)
{
    if (!buffer || !buffer->recording)
        return VK_ERROR_INITIALIZATION_FAILED;
    buffer->recording = 0;
    LONG others = InterlockedDecrement(&g_recording_cbs);
    /* Keep the stream within the host record() decoder's byte limit. */
    if (buffer->record_failed || buffer->bytes > (1ull << 31))
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    Stream *s = stream_of(buffer);
    MvkEncoder *e = mvk_call_begin(MVK_OP_RECORD);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u64(e, buffer->obj.id);
    mvk_put_bytes(e, buffer->begin_heap ? buffer->begin_heap : buffer->begin, buffer->begin_size);
    mvk_put_u64(e, s && s->first ? s->first->pa : 0);
    mvk_put_u64(e, buffer->bytes | (others > 0 ? MVK_RECORD_PARALLEL_BIT : 0ull));
    if (e->overflow)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (!mvk_call_end(e))
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    if (s)
        s->read_serial = mvk_last_serial();
    return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetCommandBuffer(VkCommandBuffer buffer, VkCommandBufferResetFlags flags)
{
    MvkEncoder *e = mvk_call_begin(MVK_OP_RESET_COMMAND_BUFFER);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u64(e, buffer->obj.id);
    mvk_put_u32(e, flags);
    VkResult result = mvk_call_result(e);
    if (result != VK_SUCCESS)
        return result;
    Stream *s = stream_of(buffer);
    if (s)
        stream_reset_reuse(buffer, s);
    if (buffer->recording) {
        buffer->recording = 0;
        InterlockedDecrement(&g_recording_cbs);
    }
    buffer->bytes = 0;
    buffer->begin_size = 0;
    buffer->record_failed = 0;
    return result;
}

/* ------------------------------------------------------------------ submission */

static BOOL fence_timeline(VkQueue queue);
static void fence_submitted(VkFence fence, VkQueue queue, uint64_t value);

/*
 * a fenced submit signals the queue's timeline semaphore instead of a host VkFence, inlined into the last batch
 * whenever possible. its mirror then answers for the fence without host waits or resets. protected batches stay on
 * the host fence.
 */
VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits, VkFence fence)
{
    BOOL tracked = fence != VK_NULL_HANDLE;
    for (uint32_t i = 0; i < count && tracked; i++)
        for (const VkBaseInStructure *p = submits[i].pNext; p; p = p->pNext)
            if (p->sType == VK_STRUCTURE_TYPE_PROTECTED_SUBMIT_INFO && ((const VkProtectedSubmitInfo *)p)->protectedSubmit)
                tracked = FALSE;
    tracked = tracked && fence_timeline(queue);
    uint64_t value = tracked ? queue->fence_value + 1 : 0;
    const VkSubmitInfo *last = count ? &submits[count - 1] : nullptr;
    BOOL inline_signal = tracked && last && !last->pNext &&
                         last->waitSemaphoreCount <= 16 && last->signalSemaphoreCount <= 15;
    uint32_t unmodified = count - (inline_signal ? 1 : 0);
    MvkEncoder *e = mvk_call_begin(MVK_OP_QUEUE_SUBMIT);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u64(e, queue->obj.id);
    mvk_put_u32(e, unmodified + (tracked ? 1 : 0));
    for (uint32_t i = 0; i < unmodified; i++)
        mvk_put_VkSubmitInfo(e, &submits[i]);
    if (tracked) {
        VkSemaphore timeline = (VkSemaphore)queue->fence_timeline;
        if (inline_signal) {
            VkSemaphore signal_sems[16];
            uint64_t signal_vals[16];
            uint64_t wait_vals[16] = {0};
            for (uint32_t i = 0; i < last->signalSemaphoreCount; i++) {
                signal_sems[i] = last->pSignalSemaphores[i];
                signal_vals[i] = 0;
            }
            signal_sems[last->signalSemaphoreCount] = timeline;
            signal_vals[last->signalSemaphoreCount] = value;
            VkTimelineSemaphoreSubmitInfo values = {
                VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr,
                last->waitSemaphoreCount, last->waitSemaphoreCount ? wait_vals : nullptr,
                last->signalSemaphoreCount + 1, signal_vals,
            };
            VkSubmitInfo signal = *last;
            signal.pNext = &values;
            signal.signalSemaphoreCount = last->signalSemaphoreCount + 1;
            signal.pSignalSemaphores = signal_sems;
            mvk_put_VkSubmitInfo(e, &signal);
        } else {
            VkTimelineSemaphoreSubmitInfo values = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr, 0, nullptr,
                                                    1, &value};
            VkSubmitInfo signal = {VK_STRUCTURE_TYPE_SUBMIT_INFO, &values, 0, nullptr, nullptr, 0, nullptr, 1, &timeline};
            mvk_put_VkSubmitInfo(e, &signal);
        }
    }
    mvk_put_u64(e, tracked ? 0 : (uint64_t)fence);
    if (!mvk_call_end(e))
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    if (tracked)
        fence_submitted(fence, queue, value);
    else if (fence)
        mvk_fence_host(fence);
    return VK_SUCCESS;
}

static VkResult submit2(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence fence, BOOL checked,
                        uint32_t d12_slot)
{
    BOOL tracked = fence != VK_NULL_HANDLE;
    for (uint32_t i = 0; i < count && tracked; i++)
        if (submits[i].flags & VK_SUBMIT_PROTECTED_BIT)
            tracked = FALSE;
    tracked = tracked && fence_timeline(queue);
    uint64_t value = tracked ? queue->fence_value + 1 : 0;
    const VkSubmitInfo2 *last = count ? &submits[count - 1] : nullptr;
    BOOL inline_signal = tracked && last && !last->pNext && last->signalSemaphoreInfoCount <= 15;
    uint32_t unmodified = count - (inline_signal ? 1 : 0);
    BOOL d12 = d12_slot != MVK_D12_NO_SLOT;
    MvkEncoder *e = mvk_call_begin(d12 ? MVK_OP_D12_SUBMIT2 : MVK_OP_QUEUE_SUBMIT2);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    if (d12)
        mvk_put_u32(e, d12_slot);
    mvk_put_u64(e, queue->obj.id);
    mvk_put_u32(e, unmodified + (tracked ? 1 : 0));
    for (uint32_t i = 0; i < unmodified; i++)
        mvk_put_VkSubmitInfo2(e, &submits[i]);
    if (tracked) {
        VkSemaphoreSubmitInfo timeline = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr,
                                          (VkSemaphore)queue->fence_timeline, value,
                                          VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0};
        if (inline_signal) {
            VkSemaphoreSubmitInfo signal_infos[16];
            for (uint32_t i = 0; i < last->signalSemaphoreInfoCount; i++)
                signal_infos[i] = last->pSignalSemaphoreInfos[i];
            signal_infos[last->signalSemaphoreInfoCount] = timeline;
            VkSubmitInfo2 signal = *last;
            signal.signalSemaphoreInfoCount = last->signalSemaphoreInfoCount + 1;
            signal.pSignalSemaphoreInfos = signal_infos;
            mvk_put_VkSubmitInfo2(e, &signal);
        } else {
            VkSubmitInfo2 signal = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2, nullptr, 0, 0, nullptr, 0, nullptr, 1, &timeline};
            mvk_put_VkSubmitInfo2(e, &signal);
        }
    }
    mvk_put_u64(e, tracked ? 0 : (uint64_t)fence);
    if (e->overflow)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (checked) {
        VkResult result = mvk_call_result(e);
        if (result != VK_SUCCESS)
            return result;
    } else {
        if (!mvk_call_end(e))
            return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
        if (d12)
            return mvk_d12_submit_status(d12_slot, VK_FALSE);
    }
    if (tracked)
        fence_submitted(fence, queue, value);
    else if (fence)
        mvk_fence_host(fence);
    return VK_SUCCESS;
}


VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence fence)
{
    return submit2(queue, count, submits, fence, FALSE, MVK_D12_NO_SLOT);
}

VKAPI_ATTR VkResult VKAPI_CALL mvk_queue_submit2_checked(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits,
                                                       VkFence fence)
{
    return submit2(queue, count, submits, fence, TRUE, MVK_D12_NO_SLOT);
}

VKAPI_ATTR VkResult VKAPI_CALL mvk_d12_queue_submit2(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits,
                                                    uint32_t slot, VkBool32 defer)
{
    VkResult status = mvk_d12_submit_status(slot, VK_FALSE);
    if (status != VK_SUCCESS)
        return status;
    return submit2(queue, count, submits, VK_NULL_HANDLE, !defer, slot);
}

static VkResult result_call(MvkEncoder *e)
{
    MvkDecoder *d = mvk_call_wait(e);
    VkResult r = d ? (VkResult)mvk_get_u32(d) : VK_ERROR_DEVICE_LOST;
    mvk_call_done(d);
    return r;
}


static void fence_idle(VkQueue queue);

VKAPI_ATTR VkResult VKAPI_CALL vkQueueWaitIdle(VkQueue queue)
{
    MvkEncoder *e = mvk_call_begin(MVK_OP_QUEUE_WAIT_IDLE);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u64(e, queue->obj.id);
    VkResult r = result_call(e);
    if (r == VK_SUCCESS)
        fence_idle(queue);
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL vkDeviceWaitIdle(VkDevice device)
{
    MvkEncoder *e = mvk_call_begin(MVK_OP_DEVICE_WAIT_IDLE);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u64(e, device->obj.id);
    VkResult r = result_call(e);
    for (struct VkQueue_T *q = device->queues; q && r == VK_SUCCESS; q = q->next)
        fence_idle(q);
    return r;
}

static VkResult bind_sparse(VkQueue queue, uint32_t count, const VkBindSparseInfo *info,
                            VkFence fence, BOOL checked)
{
    MvkEncoder *e = mvk_call_begin(MVK_OP_QUEUE_BIND_SPARSE);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u64(e, queue->obj.id);
    mvk_put_u32(e, count);
    for (uint32_t i = 0; i < count; i++)
        mvk_put_VkBindSparseInfo(e, &info[i]);
    mvk_put_u64(e, (uint64_t)fence);
    if (e->overflow)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (checked) {
        VkResult result = mvk_call_result(e);
        if (result != VK_SUCCESS)
            return result;
    } else {
        if (!mvk_call_end(e))
            return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    if (fence)
        mvk_fence_host(fence);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkQueueBindSparse(VkQueue queue, uint32_t count, const VkBindSparseInfo *info,
                                                 VkFence fence)
{
    return bind_sparse(queue, count, info, fence, FALSE);
}

VKAPI_ATTR VkResult VKAPI_CALL mvk_queue_bind_sparse_checked(VkQueue queue, uint32_t count, const VkBindSparseInfo *info,
                                                            VkFence fence)
{
    return bind_sparse(queue, count, info, fence, TRUE);
}

/* ------------------------------------------------------------------ synchronization */

static VkResult create_object(uint32_t op, uint64_t *out, void (*put)(MvkEncoder *, const void *), const void *info)
{
    *out = 0;
    MvkEncoder *e = mvk_call_begin(op);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    uint64_t id = mvk_new_id();
    mvk_put_u64(e, id);
    put(e, info);
    VkResult result = mvk_call_result(e);
    if (result != VK_SUCCESS) {
        mvk_free_id(id);
        return result;
    }
    *out = id;
    return VK_SUCCESS;
}

static VkResult destroy_object(uint32_t op, uint64_t id)
{
    if (!id)
        return VK_SUCCESS;
    if (!mvk_connect())
        return VK_ERROR_DEVICE_LOST;
    alignas(8) uint8_t data[sizeof(MvkCallHeader) + sizeof(uint64_t)];
    MvkEncoder e = object_call(data, sizeof(data), op, id);
    return mvk_call_result(&e);
}

/* The result reply orders destruction. Retire the ID after detaching its guest state. */
static void retire_object(uint64_t id, VkResult result)
{
    if (result == VK_SUCCESS || (result == VK_ERROR_DEVICE_LOST && mvk_lost()))
        mvk_free_id(id);
}

/*
 * the host keeps timeline semaphore values in header slots, so reading one
 * costs no call. a slot is reused once the host destroyed its last semaphore
 * and writes there no more.
 */
typedef struct Mirror {
    uint64_t semaphore;
    uint64_t freed;
    uint64_t signaled;
} Mirror;

static Mirror g_mirrors[MVK_MIRRORS];
static int g_mirror_high;
static SRWLOCK g_mirror_lock;
static volatile uint64_t g_mirror_seq;
static struct {
    uint64_t sem;
    int slot;
} g_mirror_hint[64];

static int find_mirror(uint64_t semaphore)
{
    uint32_t h = (uint32_t)(semaphore & 63u);
    if (g_mirror_hint[h].sem == semaphore) {
        int s = g_mirror_hint[h].slot;
        if (s >= 0 && s < g_mirror_high && g_mirrors[s].semaphore == semaphore)
            return s;
    }
    int limit = g_mirror_high;
    for (int i = 0; i < limit; i++)
        if (g_mirrors[i].semaphore == semaphore)
            return i;
    return -1;
}

/*
 * what the guest knows of a fence. one submitted with its queue's timeline is signaled once that semaphore's mirror
 * reaches the value of the submit (and never submitted to the host driver as a VkFence), a fence made signaled stays
 * so until reset, and an unsignaled fence needs no host wait or reset until used by a host-tracked operation.
 */
enum { FENCE_HOST, FENCE_UNSIGNALED, FENCE_SIGNALED, FENCE_PENDING };

typedef struct Fence {
    int state;
    BOOL host_dirty;
    int slot;
    uint64_t timeline, value;
} Fence;

static Map g_fences;
/* guards the records, which a wait reads while another thread may reset or destroy the fence. */
static SRWLOCK g_fence_lock;

static Fence fence_read(VkFence fence)
{
    Fence f = {FENCE_HOST, TRUE, -1, 0, 0};
    AcquireSRWLockShared(&g_fence_lock);
    Fence *r = map_get(&g_fences, (uint64_t)fence);
    if (r)
        f = *r;
    ReleaseSRWLockShared(&g_fence_lock);
    return f;
}

static void fence_set(VkFence fence, Fence f)
{
    AcquireSRWLockExclusive(&g_fence_lock);
    Fence *r = map_get(&g_fences, (uint64_t)fence);
    if (r)
        *r = f;
    ReleaseSRWLockExclusive(&g_fence_lock);
}

void mvk_fence_host(VkFence fence)
{
    if (fence)
        fence_set(fence, (Fence){FENCE_HOST, TRUE, -1, 0, 0});
}

static void fence_submitted(VkFence fence, VkQueue queue, uint64_t value)
{
    queue->fence_value = value;
    fence_set(fence, (Fence){FENCE_PENDING, FALSE, queue->fence_slot, queue->fence_timeline, value});
}

static BOOL fence_reached(const Fence *f)
{
    return f->state == FENCE_SIGNALED ||
           (f->state == FENCE_PENDING && (__atomic_load_n(&mvk_mirrors()[f->slot], __ATOMIC_ACQUIRE) >= f->value ||
                                          __atomic_load_n(&g_mirrors[f->slot].signaled, __ATOMIC_ACQUIRE) >= f->value));
}

/* an idle queue has signaled every fence submitted to it, whether or not the host's watcher has moved the mirror yet. */
static void fence_idle(VkQueue queue)
{
    if (queue->fence_state <= 0)
        return;
    AcquireSRWLockExclusive(&g_mirror_lock);
    if (g_mirrors[queue->fence_slot].signaled < queue->fence_value)
        __atomic_store_n(&g_mirrors[queue->fence_slot].signaled, queue->fence_value, __ATOMIC_RELEASE);
    ReleaseSRWLockExclusive(&g_mirror_lock);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateFence(VkDevice device, const VkFenceCreateInfo *info,
                                             const VkAllocationCallbacks *allocator, VkFence *fence)
{
    VkResult r = create_object(MVK_OP_CREATE_FENCE, (uint64_t *)fence,
                               (void (*)(MvkEncoder *, const void *))mvk_put_VkFenceCreateInfo, info);
    if (r != VK_SUCCESS)
        return r;
    Fence *f = zalloc(sizeof(*f));
    if (f) {
        BOOL signaled = (info->flags & VK_FENCE_CREATE_SIGNALED_BIT) != 0;
        *f = (Fence){signaled ? FENCE_SIGNALED : FENCE_UNSIGNALED, signaled, -1, 0, 0};
        AcquireSRWLockExclusive(&g_fence_lock);
        BOOL tracked = map_put(&g_fences, (uint64_t)*fence, f);
        ReleaseSRWLockExclusive(&g_fence_lock);
        if (tracked)
            return VK_SUCCESS;
        zfree(f);
    }
    retire_object((uint64_t)*fence, destroy_object(MVK_OP_DESTROY_FENCE, (uint64_t)*fence));
    *fence = VK_NULL_HANDLE;
    return VK_ERROR_OUT_OF_HOST_MEMORY;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyFence(VkDevice device, VkFence fence, const VkAllocationCallbacks *allocator)
{
    if (!fence)
        return;
    AcquireSRWLockExclusive(&g_fence_lock);
    VkResult result = destroy_object(MVK_OP_DESTROY_FENCE, (uint64_t)fence);
    if (result == VK_SUCCESS || mvk_lost())
        zfree(map_take(&g_fences, (uint64_t)fence));
    ReleaseSRWLockExclusive(&g_fence_lock);
    retire_object((uint64_t)fence, result);
}

/* timeout is in nanoseconds; INFINITE for the longest. */
static ULONG remaining_ms(uint64_t timeout, ULONGLONG start)
{
    if (timeout == UINT64_MAX)
        return INFINITE;
    ULONGLONG total = timeout / 1000000 + 1, spent = GetTickCount64() - start;
    return spent >= total ? 0 : (ULONG)(total - spent);
}

/*
 * a host wait would block every call of the process, so the guest polls with
 * zero timeouts: fences after short sleeps, semaphores after the host's
 * watcher reports one reached its value.
 */
static VkResult wait_fences_now(uint32_t count, const VkFence *fences, VkBool32 all)
{
    MvkEncoder *e = mvk_call_begin(MVK_OP_WAIT_FENCES);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u32(e, count);
    for (uint32_t i = 0; i < count; i++)
        mvk_put_u64(e, (uint64_t)fences[i]);
    mvk_put_u32(e, all);
    mvk_put_u64(e, 0);
    return result_call(e);
}

static VkResult wait_timeout_only(uint64_t timeout, ULONGLONG start)
{
    if (mvk_lost())
        return VK_ERROR_DEVICE_LOST;
    if (!timeout)
        return VK_TIMEOUT;
    for (;;) {
        ULONG left = remaining_ms(timeout, start);
        if (mvk_lost())
            return VK_ERROR_DEVICE_LOST;
        if (!left)
            return VK_TIMEOUT;
        Sleep(left > 10 ? 10 : left);
    }
}

static VkResult wait_host_fences(uint32_t count, const VkFence *fences, VkBool32 all, uint64_t timeout, ULONGLONG start)
{
    for (UINT round = 0;; round++) {
        VkResult r = wait_fences_now(count, fences, all);
        if (r != VK_TIMEOUT || !timeout || !remaining_ms(timeout, start))
            return r;
        if (round < 64)
            YieldProcessor();
        else if (round < 128)
            SwitchToThread();
        else
            Sleep(1);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkWaitForFences(VkDevice device, uint32_t count, const VkFence *fences, VkBool32 all,
                                               uint64_t timeout)
{
    if (!count)
        return VK_SUCCESS;
    ULONGLONG start = GetTickCount64();
    if (count <= 64) {
        VkSemaphore timelines[64];
        uint64_t values[64];
        int slots[64];
        VkFence host[64];
        uint32_t pending = 0, host_count = 0, unsignaled = 0;
        for (uint32_t i = 0; i < count; i++) {
            Fence f = fence_read(fences[i]);
            if (f.state == FENCE_HOST) {
                host[host_count++] = fences[i];
                continue;
            }
            if (f.state == FENCE_UNSIGNALED) {
                unsignaled++;
                continue;
            }
            if (fence_reached(&f)) {
                if (!all)
                    return VK_SUCCESS;
                continue;
            }
            timelines[pending] = (VkSemaphore)f.timeline;
            values[pending] = f.value;
            slots[pending++] = f.slot;
        }
        if (all) {
            if (!pending && !host_count && !unsignaled)
                return VK_SUCCESS;
            if (unsignaled)
                return wait_timeout_only(timeout, start);
            if (pending) {
                if (mvk_lost())
                    return VK_ERROR_DEVICE_LOST;
                if (!timeout)
                    return VK_TIMEOUT;
                VkSemaphoreWaitInfo wait = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, 0, pending, timelines,
                                            values};
                VkResult r = vkWaitSemaphores(device, &wait, timeout);
                if (r != VK_SUCCESS || !host_count)
                    return r;
            }
            return wait_host_fences(host_count, host, VK_TRUE, timeout, start);
        }
        if (!pending && !host_count)
            return wait_timeout_only(timeout, start);
        if (!host_count) {
            if (mvk_lost())
                return VK_ERROR_DEVICE_LOST;
            if (!timeout)
                return VK_TIMEOUT;
            VkSemaphoreWaitInfo wait = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, VK_SEMAPHORE_WAIT_ANY_BIT,
                                        pending, timelines, values};
            return vkWaitSemaphores(device, &wait, timeout);
        }
        if (!pending)
            return wait_host_fences(host_count, host, VK_FALSE, timeout, start);
        /* mixed wait-any across timeline-mirrored and host-tracked fences. */
        volatile uint64_t *mirrors = mvk_mirrors();
        for (UINT round = 0;; round++) {
            for (uint32_t i = 0; i < pending; i++) {
                if (__atomic_load_n(&mirrors[slots[i]], __ATOMIC_ACQUIRE) >= values[i] ||
                    __atomic_load_n(&g_mirrors[slots[i]].signaled, __ATOMIC_ACQUIRE) >= values[i])
                    return VK_SUCCESS;
            }
            VkResult r = wait_fences_now(host_count, host, VK_FALSE);
            if (r != VK_TIMEOUT || !timeout || !remaining_ms(timeout, start))
                return r;
            if (round < 64)
                YieldProcessor();
            else if (round < 128)
                SwitchToThread();
            else
                Sleep(1);
        }
    }
    /* rare >64 fence wait: evaluate each fence according to its tracking state. */
    for (UINT round = 0;; round++) {
        BOOL all_done = TRUE;
        for (uint32_t i = 0; i < count; i++) {
            Fence f = fence_read(fences[i]);
            BOOL ready = FALSE;
            if (f.state == FENCE_HOST) {
                VkResult r = wait_fences_now(1, &fences[i], VK_TRUE);
                if (r == VK_SUCCESS)
                    ready = TRUE;
                else if (r != VK_TIMEOUT)
                    return r;
            } else if (f.state != FENCE_UNSIGNALED) {
                ready = fence_reached(&f);
            }
            if (ready && !all)
                return VK_SUCCESS;
            if (!ready)
                all_done = FALSE;
        }
        if (all && all_done)
            return VK_SUCCESS;
        if (mvk_lost())
            return VK_ERROR_DEVICE_LOST;
        if (!timeout || !remaining_ms(timeout, start))
            return VK_TIMEOUT;
        if (round < 64)
            YieldProcessor();
        else if (round < 128)
            SwitchToThread();
        else
            Sleep(1);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetFenceStatus(VkDevice device, VkFence fence)
{
    Fence f = fence_read(fence);
    if (f.state == FENCE_SIGNALED)
        return VK_SUCCESS;
    if (f.state == FENCE_UNSIGNALED)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_NOT_READY;
    if (f.state == FENCE_PENDING)
        return fence_reached(&f) ? VK_SUCCESS : mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_NOT_READY;
    MvkEncoder *e = mvk_call_begin(MVK_OP_FENCE_STATUS);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u64(e, (uint64_t)fence);
    return result_call(e);
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetFences(VkDevice device, uint32_t count, const VkFence *fences)
{
    /* Keep the local-only reset fast path. Commit cached states after the host batch succeeds. */
    for (uint32_t first = 0; first < count;) {
        uint32_t end = count - first > 64 ? first + 64 : count;
        VkFence host_fences[64];
        uint32_t host_count = 0;
        AcquireSRWLockShared(&g_fence_lock);
        for (uint32_t i = first; i < end; i++) {
            Fence *r = map_get(&g_fences, (uint64_t)fences[i]);
            if (!r || r->host_dirty || r->state == FENCE_HOST)
                host_fences[host_count++] = fences[i];
        }
        ReleaseSRWLockShared(&g_fence_lock);
        if (host_count) {
            MvkEncoder *e = mvk_call_begin(MVK_OP_RESET_FENCES);
            if (!e)
                return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
            mvk_put_u32(e, host_count);
            for (uint32_t k = 0; k < host_count; k++)
                mvk_put_u64(e, (uint64_t)host_fences[k]);
            VkResult result = mvk_call_result(e);
            if (result != VK_SUCCESS)
                return result;
        }
        AcquireSRWLockExclusive(&g_fence_lock);
        for (uint32_t i = first; i < end; i++) {
            Fence *r = map_get(&g_fences, (uint64_t)fences[i]);
            if (r)
                *r = (Fence){FENCE_UNSIGNALED, FALSE, -1, 0, 0};
        }
        ReleaseSRWLockExclusive(&g_fence_lock);
        first = end;
    }
    return VK_SUCCESS;
}

static void mirror(uint64_t semaphore, uint64_t initial, BOOL lazy)
{
    volatile uint64_t *slots = mvk_mirrors();
    if (!slots)
        return;
    uint64_t done = mvk_done_serial();
    AcquireSRWLockExclusive(&g_mirror_lock);
    int slot = -1;
    for (int i = 0; i < MVK_MIRRORS && slot < 0; i++)
        if (!g_mirrors[i].semaphore && g_mirrors[i].freed <= done)
            slot = i;
    if (slot >= 0) {
        /* The host publishes the initial counter only after registration succeeds. */
        MvkEncoder *e = mvk_call_begin(MVK_OP_MIRROR_SEMAPHORE);
        if (!e) {
            ReleaseSRWLockExclusive(&g_mirror_lock);
            return;
        }
        mvk_put_u64(e, semaphore);
        mvk_put_u32(e, (uint32_t)slot | (lazy ? MVK_MIRROR_LAZY : 0u));
        if (mvk_call_result(e) != VK_SUCCESS) {
            ReleaseSRWLockExclusive(&g_mirror_lock);
            return;
        }
        __atomic_add_fetch(&g_mirror_seq, 1, __ATOMIC_SEQ_CST);
        __atomic_store_n(&g_mirrors[slot].freed, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&g_mirrors[slot].signaled, initial, __ATOMIC_RELEASE);
        __atomic_store_n(&g_mirrors[slot].semaphore, semaphore, __ATOMIC_RELEASE);
        uint64_t bit = UINT64_C(1) << (slot % 64);
        __atomic_fetch_and(&mvk_mirror_wake()[slot / 64], ~bit, __ATOMIC_RELAXED);
        if (slot + 1 > g_mirror_high)
            g_mirror_high = slot + 1;
        uint32_t h = (uint32_t)(semaphore & 63u);
        __atomic_store_n(&g_mirror_hint[h].sem, semaphore, __ATOMIC_RELAXED);
        __atomic_store_n(&g_mirror_hint[h].slot, slot, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_mirror_seq, 1, __ATOMIC_SEQ_CST);
    }
    ReleaseSRWLockExclusive(&g_mirror_lock);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateSemaphore(VkDevice device, const VkSemaphoreCreateInfo *info,
                                                 const VkAllocationCallbacks *allocator, VkSemaphore *semaphore)
{
    VkResult r = create_object(MVK_OP_CREATE_SEMAPHORE, (uint64_t *)semaphore,
                               (void (*)(MvkEncoder *, const void *))mvk_put_VkSemaphoreCreateInfo, info);
    if (r != VK_SUCCESS)
        return r;
    for (const VkBaseInStructure *p = info->pNext; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO &&
            ((const VkSemaphoreTypeCreateInfo *)p)->semaphoreType == VK_SEMAPHORE_TYPE_TIMELINE)
            mirror((uint64_t)*semaphore, ((const VkSemaphoreTypeCreateInfo *)p)->initialValue, FALSE);
    return r;
}

VKAPI_ATTR void VKAPI_CALL vkDestroySemaphore(VkDevice device, VkSemaphore semaphore,
                                              const VkAllocationCallbacks *allocator)
{
    if (!semaphore)
        return;
    AcquireSRWLockExclusive(&g_mirror_lock);
    int slot = find_mirror((uint64_t)semaphore);
    VkResult result = destroy_object(MVK_OP_DESTROY_SEMAPHORE, (uint64_t)semaphore);
    if (slot >= 0 && (result == VK_SUCCESS || mvk_lost())) {
        __atomic_add_fetch(&g_mirror_seq, 1, __ATOMIC_RELEASE);
        g_mirrors[slot] = (Mirror){0, mvk_last_serial(), 0};
        uint32_t h = (uint32_t)((uint64_t)semaphore & 63u);
        if (g_mirror_hint[h].sem == (uint64_t)semaphore)
            g_mirror_hint[h].sem = 0;
        while (g_mirror_high > 0 && !g_mirrors[g_mirror_high - 1].semaphore)
            g_mirror_high--;
        __atomic_add_fetch(&g_mirror_seq, 1, __ATOMIC_RELEASE);
    }
    ReleaseSRWLockExclusive(&g_mirror_lock);
    retire_object((uint64_t)semaphore, result);
}

/* the queue's timeline semaphore for fences, made at its first fenced submit where the device has timelines. */
static BOOL fence_timeline(VkQueue queue)
{
    if (!queue->fence_state) {
        queue->fence_state = -1;
        VkPhysicalDeviceTimelineSemaphoreFeatures timeline = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
        VkPhysicalDeviceFeatures2 features = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &timeline};
        vkGetPhysicalDeviceFeatures2(queue->device->physical, &features);
        VkSemaphoreTypeCreateInfo type = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 0};
        VkSemaphoreCreateInfo info = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type, 0};
        VkSemaphore made;
        if (timeline.timelineSemaphore && mvk_mirrors() &&
            create_object(MVK_OP_CREATE_SEMAPHORE, (uint64_t *)&made,
                          (void (*)(MvkEncoder *, const void *))mvk_put_VkSemaphoreCreateInfo, &info) == VK_SUCCESS) {
            mirror((uint64_t)made, 0, TRUE);
            AcquireSRWLockShared(&g_mirror_lock);
            int slot = find_mirror((uint64_t)made);
            ReleaseSRWLockShared(&g_mirror_lock);
            if (slot >= 0) {
                queue->fence_timeline = (uint64_t)made;
                queue->fence_slot = slot;
                queue->fence_state = 1;
            } else {
                vkDestroySemaphore(queue->device, made, nullptr);
            }
        }
    }
    return queue->fence_state > 0;
}

static VkResult get_semaphore_value(VkDevice device, VkSemaphore semaphore, uint64_t *value);

/* when the mirrored values already satisfy the wait, no call is needed. */
static BOOL mirrors_reached(VkDevice device, const VkSemaphoreWaitInfo *info)
{
    BOOL any = (info->flags & VK_SEMAPHORE_WAIT_ANY_BIT) != 0;
    for (uint32_t i = 0; i < info->semaphoreCount; i++) {
        AcquireSRWLockShared(&g_mirror_lock);
        int slot = find_mirror((uint64_t)info->pSemaphores[i]);
        ReleaseSRWLockShared(&g_mirror_lock);
        uint64_t value = 0;
        if (slot < 0 || get_semaphore_value(device, info->pSemaphores[i], &value) != VK_SUCCESS)
            return FALSE;
        BOOL reached = value >= info->pValues[i];
        if (any && reached)
            return TRUE;
        if (!any && !reached)
            return FALSE;
    }
    return !any && info->semaphoreCount;
}

#define MIRROR_WAIT 64

/* the slots of a wait whose semaphores are all mirrored. */
static BOOL mirror_slots(const VkSemaphoreWaitInfo *info, int *slots)
{
    if (!mvk_mirrors() || !info->semaphoreCount || info->semaphoreCount > MIRROR_WAIT)
        return FALSE;
    BOOL all = TRUE;
    AcquireSRWLockShared(&g_mirror_lock);
    for (uint32_t i = 0; i < info->semaphoreCount && all; i++)
        all = info->pSemaphores[i] && (slots[i] = find_mirror((uint64_t)info->pSemaphores[i])) >= 0;
    ReleaseSRWLockShared(&g_mirror_lock);
    return all;
}

static BOOL slots_reached(const VkSemaphoreWaitInfo *info, const int *slots)
{
    BOOL any = (info->flags & VK_SEMAPHORE_WAIT_ANY_BIT) != 0;
    volatile uint64_t *host = mvk_mirrors();
    for (uint32_t i = 0; i < info->semaphoreCount; i++) {
        BOOL reached = __atomic_load_n(&host[slots[i]], __ATOMIC_ACQUIRE) >= info->pValues[i] ||
                       __atomic_load_n(&g_mirrors[slots[i]].signaled, __ATOMIC_ACQUIRE) >= info->pValues[i];
        if (any && reached)
            return TRUE;
        if (!any && !reached)
            return FALSE;
    }
    return !any;
}

static BOOL request_mirror_wake(int slot, uint64_t target)
{
    uint64_t bit = UINT64_C(1) << (slot % 64);
    __atomic_fetch_or(&mvk_mirror_wake()[slot / 64], bit, __ATOMIC_SEQ_CST);
    /* The publisher stores the counter before consuming the request. If it
     * already checked for a request, the recheck observes its publication. */
    return __atomic_load_n(&mvk_mirrors()[slot], __ATOMIC_SEQ_CST) >= target;
}

/*
 * the host's watcher moves a mirror before it counts the event of a watch, so a wait on mirrored semaphores reads
 * them and needs no reply: a reply waits behind everything the ring holds. the host is still asked after a
 * round without news, since it is the one that learns of a lost device.
 */
static VkResult wait_semaphores(VkDevice device, const VkSemaphoreWaitInfo *info, uint64_t timeout, HANDLE interrupt,
                                BOOL wake_from_mirror)
{
    if (mvk_lost())
        return VK_ERROR_DEVICE_LOST;
    int slots[MIRROR_WAIT];
    BOOL mirrored = mirror_slots(info, slots);
    if (mirrored) {
        if (slots_reached(info, slots))
            return VK_SUCCESS;
        if (!timeout)
            return VK_TIMEOUT;
        /* a short spin catches sub-millisecond gpu syncs without vmexit or irq latency. */
        for (unsigned i = 0; i < 45000; i++) {
            mvk_spin(i);
            if (slots_reached(info, slots))
                return VK_SUCCESS;
        }
    } else if (mirrors_reached(device, info)) {
        return VK_SUCCESS;
    }
    ULONGLONG start = GetTickCount64();
    ULONG poll_cap = 2;
    for (BOOL ask = !mirrored;;) {
        if (interrupt && WaitForSingleObject(interrupt, 0) == WAIT_OBJECT_0)
            return VK_NOT_READY;
        uint64_t seen = mvk_events();
        VkResult r = VK_TIMEOUT;
        if (mirrored && !ask) {
            mvk_wait_events_enter();
            if (slots_reached(info, slots)) {
                mvk_wait_events_leave();
                return VK_SUCCESS;
            }
            ULONG left = timeout ? remaining_ms(timeout, start) : 0;
            if (!left) {
                mvk_wait_events_leave();
                return VK_TIMEOUT;
            }
            NTSTATUS news = mvk_wait_events(seen, left < 100 ? left : 100, FALSE, interrupt);
            mvk_wait_events_leave();
            if (interrupt && news == STATUS_ALERTED)
                return VK_NOT_READY;
            if (news == STATUS_DEVICE_REMOVED || mvk_lost())
                return VK_ERROR_DEVICE_LOST;
            if (slots_reached(info, slots))
                return VK_SUCCESS;
            ask = news != STATUS_SUCCESS;
            continue;
        }
        if (mirrored && slots_reached(info, slots))
            return VK_SUCCESS;
        if (ask) {
            MvkEncoder *e = mvk_call_begin(MVK_OP_WAIT_SEMAPHORES);
            if (!e)
                return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
            mvk_put_VkSemaphoreWaitInfo(e, info);
            mvk_put_u64(e, 0);
            r = result_call(e);
        }
        ULONG left = timeout ? remaining_ms(timeout, start) : 0;
        if (r != VK_TIMEOUT || !left)
            return r;
        /* A mirror can advance while the connection is still replaying the
         * command stream in front of the watch. Keep the watch as a fallback. */
        if (wake_from_mirror && mirrored && info->semaphoreCount == 1 && request_mirror_wake(slots[0], info->pValues[0]))
            return VK_SUCCESS;
        MvkEncoder *e = mvk_call_begin(MVK_OP_WATCH_SEMAPHORES);
        if (!e)
            return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
        mvk_put_u32(e, info->semaphoreCount);
        for (uint32_t i = 0; i < info->semaphoreCount; i++) {
            mvk_put_u64(e, (uint64_t)info->pSemaphores[i]);
            mvk_put_u64(e, info->pValues[i]);
        }
        if (!mvk_call_end(e))
            return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
        /* poll adaptively (2 ms -> 100 ms) so any lost wake edge bounds tail latency without busy-waiting. */
        ULONG wait_ms = left < poll_cap ? left : poll_cap;
        if (poll_cap < 100) {
            poll_cap *= 2;
            if (poll_cap > 100)
                poll_cap = 100;
        }
        mvk_wait_events_enter();
        NTSTATUS news = mvk_wait_events(seen, wait_ms, !mirrored, interrupt);
        mvk_wait_events_leave();
        if (interrupt && news == STATUS_ALERTED)
            return VK_NOT_READY;
        ask = !mirrored || news != STATUS_SUCCESS;
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkWaitSemaphores(VkDevice device, const VkSemaphoreWaitInfo *info, uint64_t timeout)
{
    return wait_semaphores(device, info, timeout, nullptr, FALSE);
}

VKAPI_ATTR VkResult VKAPI_CALL mvk_d3d11_wait_present_serial(VkDevice device, const VkSemaphoreWaitInfo *info,
                                                           uint64_t timeout)
{
    return wait_semaphores(device, info, timeout, nullptr, TRUE);
}

VKAPI_ATTR VkResult VKAPI_CALL mvk_d12_wait_semaphores(VkDevice device, const VkSemaphoreWaitInfo *info,
                                                     uint64_t timeout, HANDLE interrupt)
{
    return wait_semaphores(device, info, timeout, interrupt, FALSE);
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetSemaphoreCounterValue(VkDevice device, VkSemaphore semaphore, uint64_t *value)
{
    return get_semaphore_value(device, semaphore, value);
}

static VkResult get_semaphore_value(VkDevice device, VkSemaphore semaphore, uint64_t *value)
{
    volatile uint64_t *host = mvk_mirrors();
    if (__builtin_expect(semaphore && host != nullptr, 1)) {
        uint64_t sem = (uint64_t)semaphore;
        uint32_t h = (uint32_t)(sem & 63u);
        uint64_t s1 = __atomic_load_n(&g_mirror_seq, __ATOMIC_SEQ_CST);
        if (__builtin_expect(!(s1 & 1u) && __atomic_load_n(&g_mirror_hint[h].sem, __ATOMIC_RELAXED) == sem, 1)) {
            int slot = __atomic_load_n(&g_mirror_hint[h].slot, __ATOMIC_RELAXED);
            if (__builtin_expect((unsigned)slot < MVK_MIRRORS &&
                                 __atomic_load_n(&g_mirrors[slot].semaphore, __ATOMIC_RELAXED) == sem, 1)) {
                uint64_t v = __atomic_load_n(&host[slot], __ATOMIC_ACQUIRE);
                uint64_t sig = __atomic_load_n(&g_mirrors[slot].signaled, __ATOMIC_ACQUIRE);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                if (__builtin_expect(__atomic_load_n(&g_mirror_seq, __ATOMIC_SEQ_CST) == s1, 1)) {
                    *value = v > sig ? v : sig;
                    return VK_SUCCESS;
                }
            }
        }
    }
    AcquireSRWLockShared(&g_mirror_lock);
    int slot = semaphore ? find_mirror((uint64_t)semaphore) : -1;
    if (slot >= 0) {
        uint64_t v = __atomic_load_n(&mvk_mirrors()[slot], __ATOMIC_ACQUIRE);
        *value = v > g_mirrors[slot].signaled ? v : g_mirrors[slot].signaled;
        ReleaseSRWLockShared(&g_mirror_lock);
        return VK_SUCCESS;
    }
    ReleaseSRWLockShared(&g_mirror_lock);
    MvkEncoder *e = mvk_call_begin(MVK_OP_SEMAPHORE_VALUE);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u64(e, (uint64_t)semaphore);
    MvkDecoder *d = mvk_call_wait(e);
    VkResult r = d ? (VkResult)mvk_get_u32(d) : VK_ERROR_DEVICE_LOST;
    *value = d ? mvk_get_u64(d) : 0;
    mvk_call_done(d);
    return r;
}


/* the union's target crosses the wire, with ids for the sampler and view; the host returns its driver's bytes. */
VKAPI_ATTR void VKAPI_CALL vkGetDescriptorEXT(VkDevice device, const VkDescriptorGetInfoEXT *info, size_t size,
                                              void *out)
{
    MvkEncoder *e = mvk_call_begin(MVK_OP_GET_DESCRIPTOR);
    if (!e) {
        memset(out, 0, size);
        return;
    }
    mvk_put_u32(e, (uint32_t)info->type);
    const VkDescriptorImageInfo *image = nullptr;
    const VkDescriptorAddressInfoEXT *address = nullptr;
    switch (info->type) {
    case VK_DESCRIPTOR_TYPE_SAMPLER:
        mvk_put_u64(e, info->data.pSampler ? (uint64_t)*info->data.pSampler : 0);
        break;
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
        image = info->data.pCombinedImageSampler;
        break;
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
        image = info->data.pSampledImage;
        break;
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
        image = info->data.pStorageImage;
        break;
    case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
        image = info->data.pInputAttachmentImage;
        break;
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
        address = info->data.pUniformTexelBuffer;
        break;
    case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
        address = info->data.pStorageTexelBuffer;
        break;
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
        address = info->data.pUniformBuffer;
        break;
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
        address = info->data.pStorageBuffer;
        break;
    case VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR:
    case VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_NV:
        mvk_put_u64(e, info->data.accelerationStructure);
        break;
    default:
        break;
    }
    if (info->type <= VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT && info->type != VK_DESCRIPTOR_TYPE_SAMPLER) {
        if (image || address) {
            mvk_put_u32(e, 1);
            if (image) {
                mvk_put_u64(e, (uint64_t)image->sampler);
                mvk_put_u64(e, (uint64_t)image->imageView);
                mvk_put_u32(e, (uint32_t)image->imageLayout);
            } else {
                mvk_put_u64(e, address->address);
                mvk_put_u64(e, address->range);
                mvk_put_u32(e, (uint32_t)address->format);
            }
        } else {
            mvk_put_u32(e, 0);
        }
    }
    mvk_put_u64(e, (uint64_t)size);
    MvkDecoder *d = mvk_call_wait(e);
    if (d)
        mvk_get_bytes(d, out, size);
    else
        memset(out, 0, size);
    mvk_call_done(d);
}

/* Include alignment padding in the lookup so an invalid destination in it
 * cannot fall through to a guest copy. Caller holds g_memory.lock. */
static Memory *placed_at(uintptr_t address)
{
    for (size_t i = 0; i < g_memory.size; i++) {
        Memory *m = g_memory.entries[i].value;
        if (!m || !m->vram || address < (uintptr_t)m->base)
            continue;
        if (address - (uintptr_t)m->base < ((m->size + 0xffff) & ~(VkDeviceSize)0xffff))
            return m;
    }
    return nullptr;
}

/* The API takes address ranges. A direct batch must be contiguous within
 * one placed allocation. Ordinary scatter output still uses the reply. */
static BOOL descriptor_batch(VkDevice device, const VkHostAddressRangeEXT *out, uint32_t *count, uint64_t *pa)
{
    BOOL valid = TRUE;
    AcquireSRWLockShared(&g_memory.lock);
    Memory *m = placed_at((uintptr_t)out[0].address);
    if (!m) {
        for (uint32_t i = 1; i < *count; i++)
            if (placed_at((uintptr_t)out[i].address)) {
                *count = i;
                break;
            }
    } else {
        uint64_t offset = (uintptr_t)out[0].address - (uintptr_t)m->base;
        *pa = m->pa + offset;
        for (uint32_t i = 0; i < *count; i++) {
            if (i && ((uintptr_t)out[i].address != (uintptr_t)m->base + offset || offset == m->size)) {
                *count = i;
                break;
            }
            if (m->device != device || !out[i].size || offset >= m->size || out[i].size > m->size - offset) {
                valid = FALSE;
                break;
            }
            offset += out[i].size;
        }
    }
    ReleaseSRWLockShared(&g_memory.lock);
    return valid;
}

VKAPI_ATTR VkResult VKAPI_CALL vkMxWriteDescriptors(VkDevice device, uint32_t count,
                                                     const VkSamplerCreateInfo *samplers,
                                                     const VkResourceDescriptorInfoEXT *resources,
                                                     const VkHostAddressRangeEXT *out)
{
    if (count && (!out || (samplers == nullptr) == (resources == nullptr)))
        return VK_ERROR_INITIALIZATION_FAILED;
    for (uint32_t at = 0; at < count;) {
        uint32_t n = count - at;
        if (n > MVK_DESCRIPTOR_BATCH)
            n = MVK_DESCRIPTOR_BATCH;
        for (uint32_t i = 0; i < n; i++)
            if (out[at + i].size && !out[at + i].address)
                return VK_ERROR_INITIALIZATION_FAILED;
        uint64_t pa = 0;
        if (device && device->vram_types && !descriptor_batch(device, out + at, &n, &pa))
            return VK_ERROR_MEMORY_MAP_FAILED;
        MvkEncoder *e = mvk_call_begin(MVK_OP_WRITE_DESCRIPTORS);
        if (!e)
            return VK_ERROR_DEVICE_LOST;
        mvk_put_u64(e, pa);
        mvk_put_u32(e, samplers != nullptr);
        mvk_put_u32(e, n);
        for (uint32_t i = 0; i < n; i++) {
            const VkHostAddressRangeEXT *range = &out[at + i];
            mvk_put_u64(e, (uint64_t)range->size);
            if (samplers)
                mvk_put_VkSamplerCreateInfo(e, &samplers[at + i]);
            else
                mvk_put_VkResourceDescriptorInfoEXT(e, &resources[at + i]);
        }
        MvkDecoder *d = mvk_call_wait(e);
        VkResult result = d ? (VkResult)mvk_get_u32(d) : VK_ERROR_DEVICE_LOST;
        if (!pa && result == VK_SUCCESS) {
            for (uint32_t i = 0; i < n; i++)
                mvk_get_bytes(d, out[at + i].address, out[at + i].size);
        }
        mvk_call_done(d);
        if (result != VK_SUCCESS)
            return result;
        at += n;
    }
    return VK_SUCCESS;
}

/* capture and replay needs ids stable across runs, which the protocol does not keep. */
VKAPI_ATTR VkResult VKAPI_CALL vkGetBufferOpaqueCaptureDescriptorDataEXT(VkDevice device,
                                                                         const VkBufferCaptureDescriptorDataInfoEXT *info,
                                                                         void *data)
{
    return VK_ERROR_FEATURE_NOT_PRESENT;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetImageOpaqueCaptureDescriptorDataEXT(VkDevice device,
                                                                        const VkImageCaptureDescriptorDataInfoEXT *info,
                                                                        void *data)
{
    return VK_ERROR_FEATURE_NOT_PRESENT;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetImageViewOpaqueCaptureDescriptorDataEXT(
    VkDevice device, const VkImageViewCaptureDescriptorDataInfoEXT *info, void *data)
{
    return VK_ERROR_FEATURE_NOT_PRESENT;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetSamplerOpaqueCaptureDescriptorDataEXT(
    VkDevice device, const VkSamplerCaptureDescriptorDataInfoEXT *info, void *data)
{
    return VK_ERROR_FEATURE_NOT_PRESENT;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetAccelerationStructureOpaqueCaptureDescriptorDataEXT(
    VkDevice device, const VkAccelerationStructureCaptureDescriptorDataInfoEXT *info, void *data)
{
    return VK_ERROR_FEATURE_NOT_PRESENT;
}

VKAPI_ATTR VkResult VKAPI_CALL vkSignalSemaphore(VkDevice device, const VkSemaphoreSignalInfo *info)
{
    MvkEncoder *e = mvk_call_begin(MVK_OP_SIGNAL_SEMAPHORE);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_VkSemaphoreSignalInfo(e, info);
    VkResult result = mvk_call_result(e);
    if (result != VK_SUCCESS)
        return result;
    AcquireSRWLockExclusive(&g_mirror_lock);
    int slot = find_mirror((uint64_t)info->semaphore);
    if (slot >= 0 && info->value > g_mirrors[slot].signaled)
        __atomic_store_n(&g_mirrors[slot].signaled, info->value, __ATOMIC_RELEASE);
    ReleaseSRWLockExclusive(&g_mirror_lock);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateEvent(VkDevice device, const VkEventCreateInfo *info,
                                             const VkAllocationCallbacks *allocator, VkEvent *event)
{
    return create_object(MVK_OP_CREATE_EVENT, (uint64_t *)event, (void (*)(MvkEncoder *, const void *))mvk_put_VkEventCreateInfo,
                         info);
}

VKAPI_ATTR void VKAPI_CALL vkDestroyEvent(VkDevice device, VkEvent event, const VkAllocationCallbacks *allocator)
{
    retire_object((uint64_t)event, destroy_object(MVK_OP_DESTROY_EVENT, (uint64_t)event));
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetEventStatus(VkDevice device, VkEvent event)
{
    MvkEncoder *e = mvk_call_begin(MVK_OP_EVENT_STATUS);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u64(e, (uint64_t)event);
    return result_call(e);
}

VKAPI_ATTR VkResult VKAPI_CALL vkSetEvent(VkDevice device, VkEvent event)
{
    MvkEncoder *e = mvk_call_begin(MVK_OP_SET_EVENT);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u64(e, (uint64_t)event);
    if (!mvk_call_end(e))
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetEvent(VkDevice device, VkEvent event)
{
    MvkEncoder *e = mvk_call_begin(MVK_OP_RESET_EVENT);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u64(e, (uint64_t)event);
    if (!mvk_call_end(e))
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    return VK_SUCCESS;
}

/* ------------------------------------------------------------------ descriptors */

typedef struct BindingOffset {
    uint32_t binding;
    VkDeviceSize offset;
} BindingOffset;

typedef struct SetLayout {
    SRWLOCK meta_lock;
    uint8_t size_known;
    VkDeviceSize layout_size;
    BindingOffset *offsets;
    uint32_t offset_count, offset_cap;
} SetLayout;

typedef struct SetPool {
    /* ids of the sets live in this pool, returned when the pool is reset or destroyed. */
    SRWLOCK lock;
    uint64_t *set_ids;
    uint32_t set_count, set_cap;
    Map set_index;
    VkDevice device;
} SetPool;

static Map g_set_layouts, g_set_pools;

static BOOL map_reserve(Map *m, size_t additional)
{
    BOOL ok = TRUE;
    AcquireSRWLockExclusive(&m->lock);
    if (additional > SIZE_MAX - m->used || m->used + additional > SIZE_MAX / 2)
        ok = FALSE;
    while (ok && (m->used + additional) * 2 > m->size)
        ok = map_grow(m);
    ReleaseSRWLockExclusive(&m->lock);
    return ok;
}

static BOOL pool_track_reserve_locked(SetPool *p, uint32_t additional)
{
    BOOL ok = TRUE;
    if (additional > UINT32_MAX - p->set_count)
        ok = FALSE;
    uint32_t need = p->set_count + additional;
    if (ok && need > p->set_cap) {
        uint32_t cap = p->set_cap ? p->set_cap : 64;
        while (cap < need) {
            if (cap > UINT32_MAX / 2) {
                ok = FALSE;
                break;
            }
            cap *= 2;
        }
        size_t bytes;
        if (ok && __builtin_mul_overflow((size_t)cap, sizeof(*p->set_ids), &bytes))
            ok = FALSE;
        if (ok) {
            uint64_t *list = HeapAlloc(GetProcessHeap(), 0, bytes);
            if (!list)
                ok = FALSE;
            else {
                if (p->set_ids) {
                    memcpy(list, p->set_ids, (size_t)p->set_count * sizeof(*list));
                    HeapFree(GetProcessHeap(), 0, p->set_ids);
                }
                p->set_ids = list;
                p->set_cap = cap;
            }
        }
    }
    return ok && map_reserve(&p->set_index, additional);
}

static BOOL pool_track_reserve(SetPool *p, uint32_t additional)
{
    if (!p)
        return FALSE;
    AcquireSRWLockExclusive(&p->lock);
    BOOL ok = pool_track_reserve_locked(p, additional);
    ReleaseSRWLockExclusive(&p->lock);
    return ok;
}

static BOOL pool_track_add(SetPool *p, uint64_t id)
{
    if (!p || !id)
        return FALSE;
    AcquireSRWLockExclusive(&p->lock);
    if ((p->set_count == p->set_cap && !pool_track_reserve_locked(p, 1)) ||
        !map_put(&p->set_index, id, (void *)(uintptr_t)(p->set_count + 1))) {
        ReleaseSRWLockExclusive(&p->lock);
        return FALSE;
    }
    p->set_ids[p->set_count++] = id;
    ReleaseSRWLockExclusive(&p->lock);
    return TRUE;
}

static BOOL pool_track_remove(SetPool *p, uint64_t id)
{
    if (!p || !id)
        return FALSE;
    AcquireSRWLockExclusive(&p->lock);
    uintptr_t encoded = (uintptr_t)map_take(&p->set_index, id);
    if (!encoded || encoded > p->set_count) {
        ReleaseSRWLockExclusive(&p->lock);
        return FALSE;
    }
    uint32_t index = (uint32_t)(encoded - 1);
    uint64_t last = p->set_ids[--p->set_count];
    if (index < p->set_count) {
        p->set_ids[index] = last;
        map_replace(&p->set_index, last, (void *)(uintptr_t)(index + 1));
    }
    ReleaseSRWLockExclusive(&p->lock);
    return TRUE;
}

static void pool_track_clear(SetPool *p)
{
    if (!p)
        return;
    AcquireSRWLockExclusive(&p->lock);
    uint32_t count = p->set_count;
    uint64_t *ids = p->set_ids;
    p->set_ids = nullptr;
    p->set_count = p->set_cap = 0;
    map_reset(&p->set_index);
    ReleaseSRWLockExclusive(&p->lock);
    for (uint32_t i = 0; i < count; i++)
        mvk_free_id(ids[i]);
    if (ids)
        HeapFree(GetProcessHeap(), 0, ids);
}

/* Only destruction may release sets incrementally. Reset must remain a single driver operation. */
static VkResult release_pool_sets_for_destroy(VkDescriptorPool pool, SetPool *p)
{
    if (!p)
        return VK_SUCCESS;
    if (!mvk_connect())
        return VK_ERROR_DEVICE_LOST;

    /* Pool ID, padded count and a bounded tail of the live ID list. No TLS scratch needed. */
    enum { BATCH = 256 };
    alignas(8) uint8_t data[sizeof(MvkCallHeader) + (2 + BATCH) * sizeof(uint64_t)];
    static_assert(sizeof(data) <= MVK_MAX_CALL);

    AcquireSRWLockExclusive(&p->lock);
    while (p->set_count) {
        uint32_t n = p->set_count < BATCH ? p->set_count : BATCH;
        uint64_t *ids = p->set_ids + (p->set_count - n);
        MvkEncoder e = object_call(data, sizeof(data), MVK_OP_FREE_DESCRIPTOR_SETS, (uint64_t)pool);
        mvk_put_u32(&e, n);
        for (uint32_t i = 0; i < n; i++)
            mvk_put_u64(&e, ids[i]);
        ReleaseSRWLockExclusive(&p->lock);

        /* Pool destruction is externally synchronized. The tail stays stable during the call. */
        VkResult result = mvk_call_result(&e);
        if (result != VK_SUCCESS)
            return result;

        /* Commit only the acknowledged tail. The remaining indices do not move. */
        AcquireSRWLockExclusive(&p->lock);
        p->set_count -= n;
        for (uint32_t i = 0; i < n; i++) {
            map_take(&p->set_index, ids[i]);
            mvk_free_id(ids[i]);
        }
    }
    ReleaseSRWLockExclusive(&p->lock);
    return VK_SUCCESS;
}

static void cleanup_descriptor_pools(VkDevice device)
{
    for (;;) {
        uint64_t id = 0;
        AcquireSRWLockShared(&g_set_pools.lock);
        if (g_set_pools.size) {
            for (size_t i = 0; i < g_set_pools.size; i++) {
                SetPool *p = g_set_pools.entries[i].value;
                if (p && p->device == device) {
                    id = g_set_pools.entries[i].id;
                    break;
                }
            }
        }
        ReleaseSRWLockShared(&g_set_pools.lock);
        if (!id)
            return;
        SetPool *p = map_take(&g_set_pools, id);
        pool_track_clear(p);
        zfree(p);
    }
}

static VkResult destroy_layout(VkDevice device, VkDescriptorSetLayout layout)
{
    if (!mvk_connect())
        return VK_ERROR_DEVICE_LOST;
    alignas(8) uint8_t data[sizeof(MvkCallHeader) + 2 * sizeof(uint64_t)];
    MvkEncoder e = object_call(data, sizeof(data), MVK_OP_vkDestroyDescriptorSetLayout, device->obj.id);
    mvk_put_u64(&e, (uint64_t)layout);
    return mvk_call_result(&e);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorSetLayout(VkDevice device, const VkDescriptorSetLayoutCreateInfo *info,
                                                           const VkAllocationCallbacks *allocator,
                                                           VkDescriptorSetLayout *layout)
{
    *layout = VK_NULL_HANDLE;
    VkResult r = create_pool_or_layout(device, MVK_OP_vkCreateDescriptorSetLayout, info,
                                       (uint64_t *)layout);
    if (r != VK_SUCCESS)
        return r;
    SetLayout *l = zalloc(sizeof(*l));
    if (!l || !map_put(&g_set_layouts, (uint64_t)*layout, l)) {
        zfree(l);
        retire_object((uint64_t)*layout, destroy_layout(device, *layout));
        *layout = VK_NULL_HANDLE;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    return r;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorSetLayout(VkDevice device, VkDescriptorSetLayout layout,
                                                        const VkAllocationCallbacks *allocator)
{
    if (!layout)
        return;
    VkResult result = destroy_layout(device, layout);
    if (result != VK_SUCCESS && !mvk_lost())
        return;
    SetLayout *l = map_take(&g_set_layouts, (uint64_t)layout);
    if (l) {
        zfree(l->offsets);
        zfree(l);
    }
    retire_object((uint64_t)layout, result);
}

VKAPI_ATTR void VKAPI_CALL vkGetDescriptorSetLayoutSizeEXT(VkDevice device, VkDescriptorSetLayout layout,
                                                           VkDeviceSize *size)
{
    SetLayout *l = map_get(&g_set_layouts, (uint64_t)layout);
    if (l) {
        AcquireSRWLockShared(&l->meta_lock);
        if (l->size_known) {
            *size = l->layout_size;
            ReleaseSRWLockShared(&l->meta_lock);
            return;
        }
        ReleaseSRWLockShared(&l->meta_lock);
    }
    mvk_raw_vkGetDescriptorSetLayoutSizeEXT(device, layout, size);
    if (l) {
        AcquireSRWLockExclusive(&l->meta_lock);
        l->layout_size = *size;
        l->size_known = 1;
        ReleaseSRWLockExclusive(&l->meta_lock);
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetDescriptorSetLayoutBindingOffsetEXT(VkDevice device, VkDescriptorSetLayout layout,
                                                                    uint32_t binding, VkDeviceSize *offset)
{
    SetLayout *l = map_get(&g_set_layouts, (uint64_t)layout);
    if (l) {
        AcquireSRWLockShared(&l->meta_lock);
        for (uint32_t i = 0; i < l->offset_count; i++) {
            if (l->offsets[i].binding == binding) {
                *offset = l->offsets[i].offset;
                ReleaseSRWLockShared(&l->meta_lock);
                return;
            }
        }
        ReleaseSRWLockShared(&l->meta_lock);
    }
    mvk_raw_vkGetDescriptorSetLayoutBindingOffsetEXT(device, layout, binding, offset);
    if (l) {
        AcquireSRWLockExclusive(&l->meta_lock);
        BOOL dup = FALSE;
        for (uint32_t i = 0; i < l->offset_count; i++)
            if (l->offsets[i].binding == binding)
                dup = TRUE;
        if (!dup) {
            if (l->offset_count == l->offset_cap) {
                uint32_t cap = l->offset_cap ? l->offset_cap * 2 : 16;
                BindingOffset *list = zalloc(cap * sizeof(*list));
                if (list) {
                    if (l->offsets) {
                        memcpy(list, l->offsets, l->offset_count * sizeof(*list));
                        zfree(l->offsets);
                    }
                    l->offsets = list;
                    l->offset_cap = cap;
                }
            }
            if (l->offset_count < l->offset_cap)
                l->offsets[l->offset_count++] = (BindingOffset){binding, *offset};
        }
        ReleaseSRWLockExclusive(&l->meta_lock);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorPool(VkDevice device, const VkDescriptorPoolCreateInfo *info,
                                                      const VkAllocationCallbacks *allocator, VkDescriptorPool *pool)
{
    *pool = VK_NULL_HANDLE;
    VkResult r = create_object(MVK_OP_CREATE_DESCRIPTOR_POOL, (uint64_t *)pool,
                               (void (*)(MvkEncoder *, const void *))mvk_put_VkDescriptorPoolCreateInfo, info);
    if (r != VK_SUCCESS)
        return r;
    SetPool *p = zalloc(sizeof(*p));
    if (!p || !map_put(&g_set_pools, (uint64_t)*pool, p)) {
        zfree(p);
        retire_object((uint64_t)*pool, destroy_object(MVK_OP_DESTROY_DESCRIPTOR_POOL, (uint64_t)*pool));
        *pool = VK_NULL_HANDLE;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    p->device = device;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorPool(VkDevice device, VkDescriptorPool pool,
                                                   const VkAllocationCallbacks *allocator)
{
    if (!pool)
        return;
    SetPool *p = map_get(&g_set_pools, (uint64_t)pool);
    VkResult result = release_pool_sets_for_destroy(pool, p);
    if (result != VK_SUCCESS && !mvk_lost())
        return;
    result = destroy_object(MVK_OP_DESTROY_DESCRIPTOR_POOL, (uint64_t)pool);
    if (result != VK_SUCCESS && !mvk_lost())
        return;
    p = map_take(&g_set_pools, (uint64_t)pool);
    pool_track_clear(p);
    zfree(p);
    retire_object((uint64_t)pool, result);
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetDescriptorPool(VkDevice device, VkDescriptorPool pool,
                                                     VkDescriptorPoolResetFlags flags)
{
    SetPool *p = map_get(&g_set_pools, (uint64_t)pool);
    /* A rejected reset leaves every set live. A successful one implicitly frees them all. */
    MvkEncoder *e = mvk_call_begin(MVK_OP_RESET_DESCRIPTOR_POOL);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u64(e, (uint64_t)pool);
    VkResult result = mvk_call_result(e);
    if (result != VK_SUCCESS)
        return result;
    pool_track_clear(p);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkAllocateDescriptorSets(VkDevice device, const VkDescriptorSetAllocateInfo *info,
                                                       VkDescriptorSet *sets)
{
    SetPool *p = map_get(&g_set_pools, (uint64_t)info->descriptorPool);
    uint32_t count = info->descriptorSetCount;
    memset(sets, 0, (size_t)count * sizeof(*sets));
    if (!pool_track_reserve(p, count))
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    MvkEncoder *e = mvk_call_begin(MVK_OP_ALLOCATE_DESCRIPTOR_SETS);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_VkDescriptorSetAllocateInfo(e, info);

    /* Pool access is externally synchronized. Stage only this batch before the driver call. */
    VkResult result = VK_ERROR_OUT_OF_HOST_MEMORY;
    uint32_t staged = 0;
    while (staged < count && !e->overflow) {
        uint64_t id = mvk_new_id();
        if (!pool_track_add(p, id)) {
            mvk_free_id(id);
            break;
        }
        sets[staged++] = (VkDescriptorSet)id;
        mvk_put_u64(e, id);
    }
    if (staged == count && !e->overflow)
        result = mvk_call_result(e);
    if (result != VK_SUCCESS) {
        while (staged) {
            uint64_t id = (uint64_t)sets[--staged];
            if (pool_track_remove(p, id))
                mvk_free_id(id);
            sets[staged] = VK_NULL_HANDLE;
        }
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkFreeDescriptorSets(VkDevice device, VkDescriptorPool pool, uint32_t count,
                                                   const VkDescriptorSet *sets)
{
    SetPool *p = map_get(&g_set_pools, (uint64_t)pool);
    MvkEncoder *e = mvk_call_begin(MVK_OP_FREE_DESCRIPTOR_SETS);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u64(e, (uint64_t)pool);
    mvk_put_u32(e, count);
    for (uint32_t i = 0; i < count; i++)
        mvk_put_u64(e, (uint64_t)sets[i]);
    VkResult result = mvk_call_result(e);
    if (result == VK_SUCCESS)
        for (uint32_t i = 0; i < count; i++)
            if (pool_track_remove(p, (uint64_t)sets[i]))
                mvk_free_id((uint64_t)sets[i]);
    return result;
}

/* ------------------------------------------------------------------ queries */

VKAPI_ATTR VkResult VKAPI_CALL vkGetQueryPoolResults(VkDevice device, VkQueryPool pool, uint32_t first,
                                                     uint32_t count, size_t size, void *data, VkDeviceSize stride,
                                                     VkQueryResultFlags flags)
{
    MvkEncoder *e = mvk_call_begin(MVK_OP_QUERY_POOL_RESULTS);
    if (!e)
        return mvk_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u64(e, (uint64_t)pool);
    mvk_put_u32(e, first);
    mvk_put_u32(e, count);
    mvk_put_u64(e, size);
    mvk_put_u64(e, stride);
    mvk_put_u32(e, flags);
    MvkDecoder *d = mvk_call_wait(e);
    VkResult r = d ? (VkResult)mvk_get_u32(d) : VK_ERROR_DEVICE_LOST;
    if (d) {
        size_t n = 0;
        const void *bytes = mvk_get_blob(d, &n);
        if (bytes && n <= size)
            memcpy(data, bytes, n);
    }
    mvk_call_done(d);
    return r;
}

/* ------------------------------------------------------------------ immutable resource & device query cache */

#define REQ_SLOTS 2048

typedef struct BufReqKey {
    uint32_t flags;
    uint32_t usage;
    uint32_t sharing_mode;
    uint32_t pad;
    uint64_t size;
} BufReqKey;

typedef struct BufReqEntry {
    uint8_t used;
    BufReqKey key;
    VkMemoryRequirements req;
} BufReqEntry;

typedef struct ImgReqKey {
    uint32_t flags;
    uint32_t image_type;
    uint32_t format;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t mip_levels;
    uint32_t array_layers;
    uint32_t samples;
    uint32_t tiling;
    uint32_t usage;
    uint32_t sharing_mode;
    uint32_t initial_layout;
} ImgReqKey;

typedef struct ImgReqEntry {
    uint8_t used;
    ImgReqKey key;
    VkMemoryRequirements req;
} ImgReqEntry;

typedef struct PeerMemEntry {
    uint32_t heap_index;
    uint32_t local_index;
    uint32_t remote_index;
    VkPeerMemoryFeatureFlags features;
} PeerMemEntry;

#define BUF_RULE_SLOTS 256

typedef struct BufReqRule {
    uint8_t state; /* 0 = empty, 1 = one sample, 2 = verified linear, 3 = non-linear */
    uint32_t flags;
    uint32_t usage;
    uint32_t sharing_mode;
    uint64_t sample_size;
    uint64_t alignment;
    uint32_t memory_type_bits;
} BufReqRule;

struct MvkDeviceCache {
    SRWLOCK lock;
    BufReqEntry *buf_reqs;
    uint32_t buf_reqs_used;
    BufReqRule *buf_rules;
    ImgReqEntry *img_reqs;
    uint32_t img_reqs_used;
    PeerMemEntry *peer_mem;
    uint32_t peer_mem_count, peer_mem_cap;
};

static SRWLOCK g_dev_cache_lock = SRWLOCK_INIT;

static MvkDeviceCache *device_cache(VkDevice device)
{
    MvkDeviceCache *c = __atomic_load_n(&device->cache, __ATOMIC_ACQUIRE);
    if (c)
        return c;
    AcquireSRWLockExclusive(&g_dev_cache_lock);
    c = device->cache;
    if (!c) {
        c = zalloc(sizeof(*c));
        if (c) {
            InitializeSRWLock(&c->lock);
            __atomic_store_n(&device->cache, c, __ATOMIC_RELEASE);
        }
    }
    ReleaseSRWLockExclusive(&g_dev_cache_lock);
    return c;
}

static void free_device_cache(MvkDeviceCache *c)
{
    if (!c)
        return;
    zfree(c->buf_reqs);
    zfree(c->buf_rules);
    zfree(c->img_reqs);
    zfree(c->peer_mem);
    zfree(c);
}

static uint32_t hash_bytes(const void *data, size_t n)
{
    const uint32_t *p = data;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n / 4; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

typedef struct BufferRecord {
    uint8_t key_valid;
    uint8_t sparse;
    uint8_t req_known;
    uint8_t addr_known;
    BufReqKey key;
    VkMemoryRequirements req;
    VkDeviceAddress addr;
} BufferRecord;

typedef struct ImageRecord {
    uint8_t key_valid;
    uint8_t req_known;
    ImgReqKey key;
    VkMemoryRequirements req;
} ImageRecord;

typedef struct RenderPassRecord {
    uint8_t gran_known;
    VkExtent2D gran;
} RenderPassRecord;

static Map g_buffers, g_images, g_render_passes;

static BOOL buf_key_of(const VkBufferCreateInfo *info, BufReqKey *key)
{
    if (!info || info->pNext || (info->flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT) ||
        info->sharingMode != VK_SHARING_MODE_EXCLUSIVE)
        return FALSE;
    *key = (BufReqKey){info->flags, info->usage, (uint32_t)info->sharingMode, 0, info->size};
    return TRUE;
}

static uint32_t buf_rule_hash(uint32_t flags, uint32_t usage, uint32_t sharing_mode)
{
    uint32_t triple[3] = {flags, usage, sharing_mode};
    return hash_bytes(triple, sizeof(triple));
}

static BOOL buf_req_lookup(MvkDeviceCache *c, const BufReqKey *key, VkMemoryRequirements *out)
{
    uint32_t rh = buf_rule_hash(key->flags, key->usage, key->sharing_mode);
    uint32_t h = hash_bytes(key, sizeof(*key));
    BOOL hit = FALSE;
    AcquireSRWLockShared(&c->lock);
    if (c->buf_rules && key->size > 0) {
        for (uint32_t step = 0; step < 16; step++) {
            BufReqRule *r = &c->buf_rules[(rh + step) & (BUF_RULE_SLOTS - 1)];
            if (!r->state)
                break;
            if (r->flags == key->flags && r->usage == key->usage && r->sharing_mode == key->sharing_mode) {
                if (r->state == 2) {
                    uint64_t aligned = (key->size + r->alignment - 1) & ~(r->alignment - 1);
                    if (aligned >= key->size) {
                        out->size = aligned;
                        out->alignment = r->alignment;
                        out->memoryTypeBits = r->memory_type_bits;
                        hit = TRUE;
                    }
                }
                break;
            }
        }
    }
    if (!hit && c->buf_reqs) {
        for (uint32_t step = 0; step < 32; step++) {
            BufReqEntry *e = &c->buf_reqs[(h + step) & (REQ_SLOTS - 1)];
            if (!e->used)
                break;
            if (memcmp(&e->key, key, sizeof(*key)) == 0) {
                *out = e->req;
                hit = TRUE;
                break;
            }
        }
    }
    ReleaseSRWLockShared(&c->lock);
    return hit;
}

static void buf_req_store(MvkDeviceCache *c, const BufReqKey *key, const VkMemoryRequirements *req)
{
    uint32_t rh = buf_rule_hash(key->flags, key->usage, key->sharing_mode);
    uint32_t h = hash_bytes(key, sizeof(*key));
    BOOL pow2 = req->alignment > 0 && (req->alignment & (req->alignment - 1)) == 0;
    uint64_t aligned = pow2 ? ((key->size + req->alignment - 1) & ~(req->alignment - 1)) : 0;
    BOOL linear = pow2 && key->size > 0 && aligned >= key->size && req->size == aligned;
    AcquireSRWLockExclusive(&c->lock);
    if (!c->buf_rules)
        c->buf_rules = zalloc(BUF_RULE_SLOTS * sizeof(*c->buf_rules));
    if (c->buf_rules) {
        for (uint32_t step = 0; step < 16; step++) {
            BufReqRule *r = &c->buf_rules[(rh + step) & (BUF_RULE_SLOTS - 1)];
            if (!r->state) {
                r->flags = key->flags;
                r->usage = key->usage;
                r->sharing_mode = key->sharing_mode;
                if (linear) {
                    r->state = 1;
                    r->sample_size = key->size;
                    r->alignment = req->alignment;
                    r->memory_type_bits = req->memoryTypeBits;
                } else {
                    r->state = 3;
                }
                break;
            }
            if (r->flags == key->flags && r->usage == key->usage && r->sharing_mode == key->sharing_mode) {
                if (r->state == 1 && key->size != r->sample_size) {
                    if (linear && req->alignment == r->alignment && req->memoryTypeBits == r->memory_type_bits)
                        r->state = 2;
                    else
                        r->state = 3;
                }
                break;
            }
        }
    }
    if (!c->buf_reqs)
        c->buf_reqs = zalloc(REQ_SLOTS * sizeof(*c->buf_reqs));
    if (c->buf_reqs) {
        if (c->buf_reqs_used >= REQ_SLOTS / 2) {
            memset(c->buf_reqs, 0, REQ_SLOTS * sizeof(*c->buf_reqs));
            c->buf_reqs_used = 0;
        }
        for (uint32_t step = 0; step < 32; step++) {
            BufReqEntry *e = &c->buf_reqs[(h + step) & (REQ_SLOTS - 1)];
            if (!e->used || memcmp(&e->key, key, sizeof(*key)) == 0) {
                if (!e->used)
                    c->buf_reqs_used++;
                e->used = 1;
                e->key = *key;
                e->req = *req;
                break;
            }
        }
    }
    ReleaseSRWLockExclusive(&c->lock);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateBuffer(VkDevice device, const VkBufferCreateInfo *info,
                                              const VkAllocationCallbacks *allocator, VkBuffer *buffer)
{
    VkResult r = mvk_raw_vkCreateBuffer(device, info, allocator, buffer);
    if (r == VK_SUCCESS && *buffer) {
        BufferRecord *rec = zalloc(sizeof(*rec));
        if (rec) {
            rec->sparse = (info->flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT) != 0;
            rec->key_valid = buf_key_of(info, &rec->key) ? 1 : 0;
            if (!map_put(&g_buffers, (uint64_t)*buffer, rec))
                zfree(rec);
        }
    }
    return r;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks *allocator)
{
    if (buffer)
        zfree(map_take(&g_buffers, (uint64_t)buffer));
    mvk_raw_vkDestroyBuffer(device, buffer, allocator);
}

VKAPI_ATTR void VKAPI_CALL vkGetBufferMemoryRequirements(VkDevice device, VkBuffer buffer,
                                                         VkMemoryRequirements *out)
{
    BufferRecord *rec = map_get(&g_buffers, (uint64_t)buffer);
    if (rec && __atomic_load_n(&rec->req_known, __ATOMIC_ACQUIRE)) {
        *out = rec->req;
        return;
    }
    MvkDeviceCache *c = rec && rec->key_valid ? device_cache(device) : nullptr;
    if (c && buf_req_lookup(c, &rec->key, out)) {
        rec->req = *out;
        __atomic_store_n(&rec->req_known, 1, __ATOMIC_RELEASE);
        return;
    }
    mvk_raw_vkGetBufferMemoryRequirements(device, buffer, out);
    if (rec) {
        rec->req = *out;
        __atomic_store_n(&rec->req_known, 1, __ATOMIC_RELEASE);
        if (c)
            buf_req_store(c, &rec->key, out);
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetBufferMemoryRequirements2(VkDevice device, const VkBufferMemoryRequirementsInfo2 *info,
                                                          VkMemoryRequirements2 *out)
{
    if (!info->pNext && !out->pNext) {
        vkGetBufferMemoryRequirements(device, info->buffer, &out->memoryRequirements);
        return;
    }
    mvk_raw_vkGetBufferMemoryRequirements2(device, info, out);
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceBufferMemoryRequirements(VkDevice device,
                                                               const VkDeviceBufferMemoryRequirements *info,
                                                               VkMemoryRequirements2 *out)
{
    BufReqKey key;
    if (!info->pNext && !out->pNext && buf_key_of(info->pCreateInfo, &key)) {
        MvkDeviceCache *c = device_cache(device);
        if (c && buf_req_lookup(c, &key, &out->memoryRequirements))
            return;
        mvk_raw_vkGetDeviceBufferMemoryRequirements(device, info, out);
        if (c)
            buf_req_store(c, &key, &out->memoryRequirements);
        return;
    }
    mvk_raw_vkGetDeviceBufferMemoryRequirements(device, info, out);
}

VKAPI_ATTR VkDeviceAddress VKAPI_CALL vkGetBufferDeviceAddress(VkDevice device, const VkBufferDeviceAddressInfo *info)
{
    if (!info->pNext) {
        BufferRecord *rec = map_get(&g_buffers, (uint64_t)info->buffer);
        if (rec && !rec->sparse && __atomic_load_n(&rec->addr_known, __ATOMIC_ACQUIRE))
            return rec->addr;
        VkDeviceAddress addr = mvk_raw_vkGetBufferDeviceAddress(device, info);
        if (rec && !rec->sparse && addr) {
            rec->addr = addr;
            __atomic_store_n(&rec->addr_known, 1, __ATOMIC_RELEASE);
        }
        return addr;
    }
    return mvk_raw_vkGetBufferDeviceAddress(device, info);
}

static BOOL img_key_of(const VkImageCreateInfo *info, ImgReqKey *key)
{
    if (!info || info->pNext || (info->flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT) ||
        info->sharingMode != VK_SHARING_MODE_EXCLUSIVE)
        return FALSE;
    *key = (ImgReqKey){
        info->flags,        (uint32_t)info->imageType, (uint32_t)info->format,       info->extent.width,
        info->extent.height, info->extent.depth,        info->mipLevels,              info->arrayLayers,
        (uint32_t)info->samples, (uint32_t)info->tiling, info->usage,                 (uint32_t)info->sharingMode,
        (uint32_t)info->initialLayout,
    };
    return TRUE;
}

static BOOL img_req_lookup(MvkDeviceCache *c, const ImgReqKey *key, VkMemoryRequirements *out)
{
    uint32_t h = hash_bytes(key, sizeof(*key));
    BOOL hit = FALSE;
    AcquireSRWLockShared(&c->lock);
    if (c->img_reqs) {
        for (uint32_t step = 0; step < 32; step++) {
            ImgReqEntry *e = &c->img_reqs[(h + step) & (REQ_SLOTS - 1)];
            if (!e->used)
                break;
            if (memcmp(&e->key, key, sizeof(*key)) == 0) {
                *out = e->req;
                hit = TRUE;
                break;
            }
        }
    }
    ReleaseSRWLockShared(&c->lock);
    return hit;
}

static void img_req_store(MvkDeviceCache *c, const ImgReqKey *key, const VkMemoryRequirements *req)
{
    uint32_t h = hash_bytes(key, sizeof(*key));
    AcquireSRWLockExclusive(&c->lock);
    if (!c->img_reqs)
        c->img_reqs = zalloc(REQ_SLOTS * sizeof(*c->img_reqs));
    if (c->img_reqs) {
        if (c->img_reqs_used >= REQ_SLOTS / 2) {
            memset(c->img_reqs, 0, REQ_SLOTS * sizeof(*c->img_reqs));
            c->img_reqs_used = 0;
        }
        for (uint32_t step = 0; step < 32; step++) {
            ImgReqEntry *e = &c->img_reqs[(h + step) & (REQ_SLOTS - 1)];
            if (!e->used || memcmp(&e->key, key, sizeof(*key)) == 0) {
                if (!e->used)
                    c->img_reqs_used++;
                e->used = 1;
                e->key = *key;
                e->req = *req;
                break;
            }
        }
    }
    ReleaseSRWLockExclusive(&c->lock);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateImage(VkDevice device, const VkImageCreateInfo *info,
                                             const VkAllocationCallbacks *allocator, VkImage *image)
{
    VkResult r = mvk_raw_vkCreateImage(device, info, allocator, image);
    if (r == VK_SUCCESS && *image) {
        ImageRecord *rec = zalloc(sizeof(*rec));
        if (rec) {
            rec->key_valid = img_key_of(info, &rec->key) ? 1 : 0;
            if (!map_put(&g_images, (uint64_t)*image, rec))
                zfree(rec);
        }
    }
    return r;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks *allocator)
{
    if (image)
        zfree(map_take(&g_images, (uint64_t)image));
    mvk_raw_vkDestroyImage(device, image, allocator);
}

VKAPI_ATTR void VKAPI_CALL vkGetImageMemoryRequirements(VkDevice device, VkImage image, VkMemoryRequirements *out)
{
    ImageRecord *rec = map_get(&g_images, (uint64_t)image);
    if (rec && __atomic_load_n(&rec->req_known, __ATOMIC_ACQUIRE)) {
        *out = rec->req;
        return;
    }
    MvkDeviceCache *c = rec && rec->key_valid ? device_cache(device) : nullptr;
    if (c && img_req_lookup(c, &rec->key, out)) {
        rec->req = *out;
        __atomic_store_n(&rec->req_known, 1, __ATOMIC_RELEASE);
        return;
    }
    mvk_raw_vkGetImageMemoryRequirements(device, image, out);
    if (rec) {
        rec->req = *out;
        __atomic_store_n(&rec->req_known, 1, __ATOMIC_RELEASE);
        if (c)
            img_req_store(c, &rec->key, out);
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetImageMemoryRequirements2(VkDevice device, const VkImageMemoryRequirementsInfo2 *info,
                                                         VkMemoryRequirements2 *out)
{
    if (!info->pNext && !out->pNext) {
        vkGetImageMemoryRequirements(device, info->image, &out->memoryRequirements);
        return;
    }
    mvk_raw_vkGetImageMemoryRequirements2(device, info, out);
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceImageMemoryRequirements(VkDevice device,
                                                              const VkDeviceImageMemoryRequirements *info,
                                                              VkMemoryRequirements2 *out)
{
    ImgReqKey key;
    if (!info->pNext && !out->pNext && img_key_of(info->pCreateInfo, &key)) {
        MvkDeviceCache *c = device_cache(device);
        if (c && img_req_lookup(c, &key, &out->memoryRequirements))
            return;
        mvk_raw_vkGetDeviceImageMemoryRequirements(device, info, out);
        if (c)
            img_req_store(c, &key, &out->memoryRequirements);
        return;
    }
    mvk_raw_vkGetDeviceImageMemoryRequirements(device, info, out);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateRenderPass(VkDevice device, const VkRenderPassCreateInfo *info,
                                                  const VkAllocationCallbacks *allocator, VkRenderPass *render_pass)
{
    VkResult r = mvk_raw_vkCreateRenderPass(device, info, allocator, render_pass);
    if (r == VK_SUCCESS && *render_pass) {
        RenderPassRecord *rec = zalloc(sizeof(*rec));
        if (rec && !map_put(&g_render_passes, (uint64_t)*render_pass, rec))
            zfree(rec);
    }
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateRenderPass2(VkDevice device, const VkRenderPassCreateInfo2 *info,
                                                   const VkAllocationCallbacks *allocator, VkRenderPass *render_pass)
{
    VkResult r = mvk_raw_vkCreateRenderPass2(device, info, allocator, render_pass);
    if (r == VK_SUCCESS && *render_pass) {
        RenderPassRecord *rec = zalloc(sizeof(*rec));
        if (rec && !map_put(&g_render_passes, (uint64_t)*render_pass, rec))
            zfree(rec);
    }
    return r;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyRenderPass(VkDevice device, VkRenderPass render_pass,
                                               const VkAllocationCallbacks *allocator)
{
    if (render_pass)
        zfree(map_take(&g_render_passes, (uint64_t)render_pass));
    mvk_raw_vkDestroyRenderPass(device, render_pass, allocator);
}

VKAPI_ATTR void VKAPI_CALL vkGetRenderAreaGranularity(VkDevice device, VkRenderPass render_pass,
                                                      VkExtent2D *granularity)
{
    RenderPassRecord *rec = map_get(&g_render_passes, (uint64_t)render_pass);
    if (rec && __atomic_load_n(&rec->gran_known, __ATOMIC_ACQUIRE)) {
        *granularity = rec->gran;
        return;
    }
    mvk_raw_vkGetRenderAreaGranularity(device, render_pass, granularity);
    if (rec) {
        rec->gran = *granularity;
        __atomic_store_n(&rec->gran_known, 1, __ATOMIC_RELEASE);
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceGroupPeerMemoryFeatures(VkDevice device, uint32_t heap_index,
                                                              uint32_t local_device_index, uint32_t remote_device_index,
                                                              VkPeerMemoryFeatureFlags *features)
{
    MvkDeviceCache *c = device_cache(device);
    if (c) {
        AcquireSRWLockShared(&c->lock);
        for (uint32_t i = 0; i < c->peer_mem_count; i++) {
            const PeerMemEntry *e = &c->peer_mem[i];
            if (e->heap_index == heap_index && e->local_index == local_device_index &&
                e->remote_index == remote_device_index) {
                *features = e->features;
                ReleaseSRWLockShared(&c->lock);
                return;
            }
        }
        ReleaseSRWLockShared(&c->lock);
    }
    mvk_raw_vkGetDeviceGroupPeerMemoryFeatures(device, heap_index, local_device_index, remote_device_index, features);
    if (c) {
        AcquireSRWLockExclusive(&c->lock);
        BOOL dup = FALSE;
        for (uint32_t i = 0; i < c->peer_mem_count; i++)
            if (c->peer_mem[i].heap_index == heap_index && c->peer_mem[i].local_index == local_device_index &&
                c->peer_mem[i].remote_index == remote_device_index)
                dup = TRUE;
        if (!dup && c->peer_mem_count < 64) {
            if (c->peer_mem_count == c->peer_mem_cap) {
                uint32_t cap = c->peer_mem_cap ? c->peer_mem_cap * 2 : 16;
                PeerMemEntry *list = zalloc(cap * sizeof(*list));
                if (list) {
                    if (c->peer_mem) {
                        memcpy(list, c->peer_mem, c->peer_mem_count * sizeof(*list));
                        zfree(c->peer_mem);
                    }
                    c->peer_mem = list;
                    c->peer_mem_cap = cap;
                }
            }
            if (c->peer_mem_count < c->peer_mem_cap)
                c->peer_mem[c->peer_mem_count++] =
                    (PeerMemEntry){heap_index, local_device_index, remote_device_index, *features};
        }
        ReleaseSRWLockExclusive(&c->lock);
    }
}
