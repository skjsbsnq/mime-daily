/*
 * memory: large sub-allocated blocks, given back once they stay empty a while. a buffer block is one vulkan buffer
 * over the whole block, so a direct3d buffer is just a range and needs no vulkan object or round trip of its own.
 * image blocks hold images bound at offsets.
 *
 * the ring is upload memory for one command buffer: binding tables and UpdateSubresource bytes. a chunk is reused
 * once the submissions that used it are done.
 */
#include "d3d11_private.h"

#define BLOCK_SIZE (64ull << 20)
#define LOCAL_BLOCK_SIZE (16ull << 20)
#define RING_CHUNK_SIZE (4ull << 20)
#define RING_LOCAL_MAX 16
/* a block empty this long is given back, looked for at most this often. */
#define EMPTY_MS 2000
#define SWEEP_MS 500
#define LOCAL_RETRY_MS 1000

typedef struct D3dRange {
    VkDeviceSize offset, size;
} D3dRange;

struct D3dBlock {
    D3dBlock *next;
    D3dMemoryKind kind;
    BOOL image;
    UINT type;
    VkDeviceMemory memory;
    VkBuffer buffer;
    BYTE *mapped;
    VkDeviceSize size;
    D3dRange *free;
    UINT free_count, free_capacity;
    /* since when nothing is in the block, 0 while something is. */
    ULONGLONG empty_since;
};

struct D3dRingChunk {
    D3dRingChunk *next;
    D3dAllocation alloc;
    VkDeviceSize head;
    UINT64 serial;
    VkDescriptorSet table_set;
    BOOL local;
};

static const VkBufferUsageFlags BUFFER_USAGE =
    VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |
    VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
    VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;

static VkBufferUsageFlags buffer_usage(D3dDevice *device)
{
    VkBufferUsageFlags usage = BUFFER_USAGE;
    if (device->has_transform_feedback)
        usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT;
    if (device->has_conditional)
        usage |= VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT;
    return usage;
}

static int pick_type(D3dDevice *device, D3dMemoryKind kind, UINT allowed)
{
    static const VkMemoryPropertyFlags wanted[D3D_MEMORY_KINDS][3] = {
        [D3D_MEMORY_DEVICE] = {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, 0},
        [D3D_MEMORY_UPLOAD] = {VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, 0},
        [D3D_MEMORY_READBACK] = {VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                     VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0},
        [D3D_MEMORY_LOCAL] = {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                  VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, 0},
    };
    /* Keep ordinary mapped buffers in system memory even when a BAR type comes first.
     * Only the explicit local path opts in. UMA may have no separate system type. */
    int local = -1;
    for (UINT w = 0; w < 3 && wanted[kind][w]; w++)
        for (UINT i = 0; i < device->memory.memoryTypeCount; i++) {
            VkMemoryPropertyFlags flags = device->memory.memoryTypes[i].propertyFlags;
            if (!(allowed & (1u << i)) || (flags & wanted[kind][w]) != wanted[kind][w])
                continue;
            if (kind == D3D_MEMORY_DEVICE || kind == D3D_MEMORY_LOCAL || !(flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
                return (int)i;
            if (local < 0)
                local = (int)i;
        }
    /* device memory falls back to any type, for gpus whose memory is all host visible. */
    if (kind == D3D_MEMORY_DEVICE)
        for (UINT i = 0; i < device->memory.memoryTypeCount; i++)
            if (allowed & (1u << i))
                return (int)i;
    return local;
}

/* Prefer unmapped system memory when the video memory budget runs out. */
static int system_type(D3dDevice *device, UINT allowed)
{
    for (UINT pass = 0; pass < 2; pass++)
        for (UINT i = 0; i < device->memory.memoryTypeCount; i++) {
            VkMemoryPropertyFlags flags = device->memory.memoryTypes[i].propertyFlags;
            if ((allowed & (1u << i)) && !(flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) &&
                (pass || !(flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)))
                return (int)i;
        }
    return -1;
}

static void note_demotion(VkDeviceSize size)
{
    static volatile LONG told;
    if (!InterlockedExchange(&told, 1))
        D3dLog("d3d11: video memory is full, %llu bytes and what follows go to system memory", (unsigned long long)size);
}

static BOOL add_free(D3dBlock *block, VkDeviceSize offset, VkDeviceSize size)
{
    if (block->free_count == block->free_capacity) {
        UINT capacity = block->free_capacity ? block->free_capacity * 2 : 16;
        D3dRange *ranges = block->free ? HeapReAlloc(GetProcessHeap(), 0, block->free, capacity * sizeof(*ranges))
                                       : HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(*ranges));
        if (!ranges)
            return FALSE;
        block->free = ranges;
        block->free_capacity = capacity;
    }
    /* kept sorted by offset and merged with neighbours. */
    UINT at = 0;
    while (at < block->free_count && block->free[at].offset < offset)
        at++;
    if (at && block->free[at - 1].offset + block->free[at - 1].size == offset) {
        block->free[at - 1].size += size;
        if (at < block->free_count && offset + size == block->free[at].offset) {
            block->free[at - 1].size += block->free[at].size;
            memmove(&block->free[at], &block->free[at + 1], (block->free_count - at - 1) * sizeof(D3dRange));
            block->free_count--;
        }
        return TRUE;
    }
    if (at < block->free_count && offset + size == block->free[at].offset) {
        block->free[at].offset = offset;
        block->free[at].size += size;
        return TRUE;
    }
    memmove(&block->free[at + 1], &block->free[at], (block->free_count - at) * sizeof(D3dRange));
    block->free[at].offset = offset;
    block->free[at].size = size;
    block->free_count++;
    return TRUE;
}

/* first fit. */
static BOOL take_range(D3dBlock *block, VkDeviceSize size, VkDeviceSize align, VkDeviceSize *out)
{
    for (UINT i = 0; i < block->free_count; i++) {
        D3dRange r = block->free[i];
        VkDeviceSize start = D3D_ALIGN(r.offset, align);
        if (start + size > r.offset + r.size)
            continue;
        VkDeviceSize tail = r.offset + r.size - (start + size);
        if (start == r.offset) {
            block->free[i].offset += size;
            block->free[i].size -= size;
            if (!block->free[i].size) {
                memmove(&block->free[i], &block->free[i + 1], (block->free_count - i - 1) * sizeof(D3dRange));
                block->free_count--;
            }
        } else {
            block->free[i].size = start - r.offset;
            if (tail && !add_free(block, start + size, tail)) {
                /* A failed range-table growth must not lose the original hole. */
                block->free[i] = r;
                return FALSE;
            }
        }
        *out = start;
        block->empty_since = 0;
        return TRUE;
    }
    return FALSE;
}

static BOOL block_empty(const D3dBlock *block)
{
    return block->free_count == 1 && !block->free[0].offset && block->free[0].size == block->size;
}

static void destroy_block(D3dDevice *device, D3dBlock *block)
{
    D3dVk *vk = &device->vk;
    if (block->buffer) {
        D3dCbvForgetBuffer(device, block->buffer);
        vk->vkDestroyBuffer(vk->device, block->buffer, nullptr);
    }
    vk->vkFreeMemory(vk->device, block->memory, nullptr);
    HeapFree(GetProcessHeap(), 0, block->free);
    HeapFree(GetProcessHeap(), 0, block);
}

/* under the memory lock. */
static UINT sweep_blocks(D3dDevice *device, BOOL now)
{
    ULONGLONG tick = GetTickCount64();
    UINT freed = 0;
    device->blocks_swept = tick;
    for (D3dBlock **link = &device->blocks; *link;) {
        D3dBlock *block = *link;
        if (block == device->depth_reserve) {
            link = &block->next;
            continue;
        }
        /* Retire oversized, completely unused map targets at the next
         * regular sweep after half a second. Keep the depth reserve above. */
        ULONGLONG idle = device->map_streaming && block->image && block->size >= (128ull << 20)
                             ? SWEEP_MS : EMPTY_MS;
        if (block->empty_since && (now || tick - block->empty_since >= idle)) {
            *link = block->next;
            destroy_block(device, block);
            freed++;
        } else {
            link = &block->next;
        }
    }
    return freed;
}

/* Called with ring_lock held. Never query the timeline from a sweep
 * triggered by D3dCompleted itself. */
static void trim_ring(D3dDevice *device, UINT64 completed, VkDeviceSize limit)
{
    VkDeviceSize cached = 0;
    for (D3dRingChunk **link = &device->ring_chunks; *link;) {
        D3dRingChunk *chunk = *link;
        /* Keep a small working set after a loading burst. Explicit Trim
         * still discards every completed chunk. */
        if (chunk->serial <= completed)
            cached += chunk->alloc.size;
        if (chunk->serial <= completed && cached > limit) {
            *link = chunk->next;
            if (chunk->table_set)
                device->vk.vkFreeDescriptorSets(device->vk.device, device->table_pool, 1, &chunk->table_set);
            D3dFree(device, &chunk->alloc);
            device->ring_local_count -= chunk->local;
            HeapFree(GetProcessHeap(), 0, chunk);
        } else {
            link = &chunk->next;
        }
    }
}

void D3dMemorySweep(D3dDevice *device, BOOL now)
{
    if (!now && GetTickCount64() - device->blocks_swept < SWEEP_MS)
        return;
    if (now) {
        UINT64 completed = D3dCompleted(device);
        AcquireSRWLockExclusive(&device->ring_lock);
        trim_ring(device, completed, 0);
        ReleaseSRWLockExclusive(&device->ring_lock);
    }
    AcquireSRWLockExclusive(&device->memory_lock);
    if (now)
        device->depth_reserve = nullptr; /* explicit DXGI Trim */
    sweep_blocks(device, now);
    ReleaseSRWLockExclusive(&device->memory_lock);
}

static D3dBlock *new_block(D3dDevice *device, D3dMemoryKind kind, BOOL image, UINT type, VkDeviceSize size)
{
    D3dVk *vk = &device->vk;
    D3dBlock *block = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*block));
    if (!block)
        return nullptr;
    block->kind = kind;
    block->image = image;
    block->type = type;
    block->size = size;
    VkMemoryAllocateFlagsInfo flags = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    VkMemoryAllocateInfo info = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &flags, size, type};
    if (vk->vkAllocateMemory(vk->device, &info, nullptr, &block->memory) != VK_SUCCESS)
        goto fail;
    if (device->memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
        void *mapped = nullptr;
        if (vk->vkMapMemory(vk->device, block->memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS)
            goto fail;
        block->mapped = mapped;
    }
    if (!image) {
        VkBufferCreateInfo buffer = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        buffer.size = size;
        buffer.usage = buffer_usage(device);
        if (vk->vkCreateBuffer(vk->device, &buffer, nullptr, &block->buffer) != VK_SUCCESS)
            goto fail;
        if (vk->vkBindBufferMemory(vk->device, block->buffer, block->memory, 0) != VK_SUCCESS)
            goto fail;
    }
    if (!add_free(block, 0, size))
        goto fail;
    block->next = device->blocks;
    device->blocks = block;
    return block;
fail:
    if (block->buffer)
        vk->vkDestroyBuffer(vk->device, block->buffer, nullptr);
    if (block->memory)
        vk->vkFreeMemory(vk->device, block->memory, nullptr);
    HeapFree(GetProcessHeap(), 0, block);
    return nullptr;
}

static HRESULT allocate(D3dDevice *device, D3dMemoryKind kind, BOOL image, UINT type, VkDeviceSize size,
                        VkDeviceSize align, D3dAllocation *out)
{
    memset(out, 0, sizeof(*out));
    if (!size)
        size = 1;
    AcquireSRWLockExclusive(&device->memory_lock);
    D3dBlock *block = nullptr;
    VkDeviceSize offset = 0;
    /* Pack small images into ordinary blocks first. Reuse the smallest
     * suitable empty map target only if the existing pools cannot fit it. */
    D3dBlock *spare = nullptr;
    for (D3dBlock *b = device->blocks; b; b = b->next) {
        if (b == device->depth_reserve || b->kind != kind || b->image != image || b->type != type ||
            b->size < size || !b->free_count)
            continue;
        if (device->map_streaming && image && b->size > BLOCK_SIZE && b->empty_since && block_empty(b)) {
            if (!spare || b->size < spare->size)
                spare = b;
            continue;
        }
        if (take_range(b, size, align, &offset)) {
            block = b;
            break;
        }
    }
    if (!block && spare && take_range(spare, size, align, &offset))
        block = spare;
    if (!block) {
        VkDeviceSize whole = D3D_ALIGN(size, 1 << 16);
        /* Smaller upload blocks need shorter contiguous physical runs
         * and can be returned independently after the loading screen. */
        VkDeviceSize preferred = device->map_streaming && kind == D3D_MEMORY_UPLOAD ? (16ull << 20) : BLOCK_SIZE;
        if (kind == D3D_MEMORY_LOCAL)
            preferred = LOCAL_BLOCK_SIZE;
        block = new_block(device, kind, image, type, D3D_MAX(preferred, whole));
        /* near the end of the budget, empty blocks go back and a block just big enough may still fit. */
        if (!block && sweep_blocks(device, TRUE))
            block = new_block(device, kind, image, type, D3D_MAX(preferred, whole));
        /* Near the VRAM limit, share an 8 MiB slab across small textures
         * before resorting to a separate driver allocation per texture. */
        if (!block && device->map_streaming && image && whole < (8ull << 20) &&
            (device->memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            block = new_block(device, kind, image, type, 8ull << 20);
        if (!block && whole < preferred)
            block = new_block(device, kind, image, type, whole);
        if (!block || !take_range(block, size, align, &offset)) {
            ReleaseSRWLockExclusive(&device->memory_lock);
            return E_OUTOFMEMORY;
        }
    }
    ReleaseSRWLockExclusive(&device->memory_lock);
    out->block = block;
    out->memory = block->memory;
    out->buffer = block->buffer;
    out->offset = offset;
    out->size = size;
    out->mapped = block->mapped ? block->mapped + offset : nullptr;
    return S_OK;
}

static BOOL local_available(D3dDevice *device)
{
    UINT type = device->buffer_types[D3D_MEMORY_LOCAL];
    return device->vram_upload && type != ~0u && type != device->buffer_types[D3D_MEMORY_UPLOAD] &&
           GetTickCount64() >= __atomic_load_n(&device->local_retry, __ATOMIC_RELAXED);
}

HRESULT D3dAllocBuffer(D3dDevice *device, D3dMemoryKind kind, VkDeviceSize size, VkDeviceSize align,
                       D3dAllocation *out)
{
    UINT type = device->buffer_types[kind];
    if (kind == D3D_MEMORY_LOCAL && !local_available(device)) {
        kind = D3D_MEMORY_UPLOAD;
        type = device->buffer_types[kind];
    }
    if (type == ~0u)
        return E_OUTOFMEMORY;
    /*
     * texel views, uniform buffers and whole-texel copies all align to 256 bytes. sizes round up too, so small
     * buffers leave no gaps in the free list.
     */
    align = D3D_MAX(align, 256);
    if (device->trace_streaming && size >= (64ull << 20))
        D3dLog("v3-buffer kind=%u KiB=%llu", (UINT)kind, (unsigned long long)(size >> 10));
    HRESULT hr = allocate(device, kind, FALSE, type, D3D_ALIGN(size, align), align, out);
    int other;
    if (FAILED(hr) && kind == D3D_MEMORY_DEVICE && (other = system_type(device, device->buffer_bits)) >= 0 &&
        (UINT)other != type) {
        note_demotion(size);
        hr = allocate(device, kind, FALSE, (UINT)other, D3D_ALIGN(size, align), align, out);
    }
    if (FAILED(hr) && kind == D3D_MEMORY_LOCAL) {
        __atomic_store_n(&device->local_retry, GetTickCount64() + LOCAL_RETRY_MS, __ATOMIC_RELAXED);
        hr = allocate(device, D3D_MEMORY_UPLOAD, FALSE, device->buffer_types[D3D_MEMORY_UPLOAD],
                      D3D_ALIGN(size, align), align, out);
    }
    return hr;
}

/* On the 8 GiB discrete adapter the game fills VRAM with sampled BGRA
 * artwork before allocating its map targets. Cap the early placement in
 * plain system memory and keep all driver budget checks and fallback paths. */
static HRESULT map_image(D3dDevice *device, const VkImageCreateInfo *info, const VkMemoryRequirements *req,
                         UINT type, D3dAllocation *out)
{
    const VkPhysicalDeviceMemoryProperties *props = &device->memory;
    VkMemoryType local = props->memoryTypes[type];
    VkDeviceSize heap = props->memoryHeaps[local.heapIndex].size;
    int other = system_type(device, req->memoryTypeBits);
    if (local.propertyFlags != VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT || heap < (7ull << 30) || heap > (9ull << 30) ||
        other < 0 || props->memoryTypes[other].propertyFlags || props->memoryTypes[other].heapIndex == local.heapIndex)
        return S_FALSE;

    if (info->format == VK_FORMAT_B8G8R8A8_UNORM && info->arrayLayers == 1 && info->extent.depth == 1 &&
        info->usage == (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT) &&
        req->size >= (128ull << 10) && req->size <= BLOCK_SIZE) {
        AcquireSRWLockExclusive(&device->memory_lock);
        BOOL early = !device->depth_seen && device->preload_bytes + req->size <= (1024ull << 20);
        if (early)
            device->preload_bytes += req->size;
        ReleaseSRWLockExclusive(&device->memory_lock);
        if (early && SUCCEEDED(allocate(device, D3D_MEMORY_DEVICE, TRUE, (UINT)other, req->size, req->alignment, out)))
            return S_OK;
    }

    if (info->format != VK_FORMAT_D32_SFLOAT || !(info->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))
        return S_FALSE;
    AcquireSRWLockExclusive(&device->memory_lock);
    /* The large map target can arrive long after loading if play starts
     * paused. Keep its block until use, explicit Trim or allocation failure. */
    if (!device->depth_seen && info->extent.width >= 2048 && info->extent.height >= 2048) {
        device->depth_seen = TRUE;
        if (req->size < BLOCK_SIZE) {
            device->depth_reserve = new_block(device, D3D_MEMORY_DEVICE, TRUE, type, 384ull << 20);
            if (device->depth_reserve)
                device->depth_reserve->empty_since = GetTickCount64();
            if (device->trace_streaming)
                D3dLog("v3-depth reserved=%u preload_KiB=%llu", !!device->depth_reserve,
                       (unsigned long long)(device->preload_bytes >> 10));
        }
    }
    D3dBlock *block = device->depth_reserve;
    VkDeviceSize offset;
    BOOL hit = block && block->type == type && req->size >= (256ull << 20) &&
               take_range(block, req->size, req->alignment, &offset);
    if (hit) {
        device->depth_reserve = nullptr;
        *out = (D3dAllocation){.block = block, .memory = block->memory, .offset = offset, .size = req->size};
    }
    ReleaseSRWLockExclusive(&device->memory_lock);
    return hit ? S_OK : S_FALSE;
}

HRESULT D3dAllocImage(D3dDevice *device, VkImage image, const VkImageCreateInfo *info, D3dAllocation *out)
{
    D3dVk *vk = &device->vk;
    VkMemoryRequirements req = {};
    BOOL cacheable = device->shared.profile->has_maintenance4 && !info->pNext && !info->flags &&
                     info->imageType == VK_IMAGE_TYPE_2D && info->extent.depth == 1 &&
                     info->tiling == VK_IMAGE_TILING_OPTIMAL && info->sharingMode == VK_SHARING_MODE_EXCLUSIVE &&
                     info->initialLayout == VK_IMAGE_LAYOUT_UNDEFINED && !info->queueFamilyIndexCount;
    typeof(device->last_image) *last = &device->last_image;
    if (cacheable) {
        AcquireSRWLockShared(&device->memory_lock);
        if (last->width == info->extent.width && last->height == info->extent.height &&
            last->format == info->format && last->usage == info->usage && last->samples == info->samples &&
            last->mips == info->mipLevels && last->layers == info->arrayLayers)
            req = last->requirements;
        ReleaseSRWLockShared(&device->memory_lock);
    }
    if (!req.size) {
        vk->vkGetImageMemoryRequirements(vk->device, image, &req);
        if (cacheable && req.size && req.memoryTypeBits && req.alignment) {
            AcquireSRWLockExclusive(&device->memory_lock);
            *last = (typeof(*last)){info->extent.width, info->extent.height, info->mipLevels, info->arrayLayers,
                                    info->format, info->samples, info->usage, req};
            ReleaseSRWLockExclusive(&device->memory_lock);
        }
    }
    int type = pick_type(device, D3D_MEMORY_DEVICE, req.memoryTypeBits);
    if (type < 0)
        return E_OUTOFMEMORY;
    ULONGLONG start = device->trace_streaming ? GetTickCount64() : 0;
    HRESULT hr = device->victoria3 ? map_image(device, info, &req, (UINT)type, out) : S_FALSE;
    if (hr != S_OK)
        hr = allocate(device, D3D_MEMORY_DEVICE, TRUE, (UINT)type, req.size, req.alignment, out);
    int other;
    if (FAILED(hr) && (other = system_type(device, req.memoryTypeBits)) >= 0 && other != type) {
        note_demotion(req.size);
        hr = allocate(device, D3D_MEMORY_DEVICE, TRUE, (UINT)other, req.size, req.alignment, out);
    }
    if (FAILED(hr) && device->victoria3) {
        AcquireSRWLockExclusive(&device->memory_lock);
        BOOL released = device->depth_reserve != nullptr;
        device->depth_reserve = nullptr;
        ReleaseSRWLockExclusive(&device->memory_lock);
        if (released)
            hr = allocate(device, D3D_MEMORY_DEVICE, TRUE, (UINT)type, req.size, req.alignment, out);
    }
    if (device->trace_streaming) {
        ULONGLONG elapsed = GetTickCount64() - start;
        if (req.size >= (16ull << 20) || elapsed >= 5 || FAILED(hr))
            D3dLog("v3-image w=%u h=%u layers=%u mips=%u fmt=%u usage=%u KiB=%llu type=%u ms=%llu",
                   info->extent.width, info->extent.height, info->arrayLayers, info->mipLevels, (UINT)info->format,
                   info->usage, (unsigned long long)(req.size >> 10), FAILED(hr) ? ~0u : out->block->type,
                   (unsigned long long)elapsed);
    }
    if (FAILED(hr))
        return hr;
    if (vk->vkBindImageMemory(vk->device, image, out->memory, out->offset) != VK_SUCCESS) {
        D3dFree(device, out);
        return E_OUTOFMEMORY;
    }
    return S_OK;
}

/*
 * shared images get dedicated memory that other devices import under the share object's id. the first device
 * exports it, the others import it with the exporter's memory type and size.
 */
HRESULT D3dAllocImageShared(D3dDevice *device, VkImage image, UINT64 import_id, const MimeShareBlob *blob,
                            D3dAllocation *out, UINT *type_index)
{
    D3dVk *vk = &device->vk;
    VkMemoryRequirements req;
    vk->vkGetImageMemoryRequirements(vk->device, image, &req);
    VkDeviceMemory memory = VK_NULL_HANDLE;
    UINT type = 0;
    VkDeviceSize size = req.size;
    if (import_id) {
        type = blob->type_index;
        size = blob->memory_size;
        if (vk->vkMxShareImportMemory(vk->device, import_id, image, size, type, &memory) != VK_SUCCESS)
            return E_FAIL;
    } else {
        int picked = pick_type(device, D3D_MEMORY_DEVICE, req.memoryTypeBits);
        if (picked < 0)
            return E_OUTOFMEMORY;
        type = (UINT)picked;
        VkMemoryDedicatedAllocateInfo dedicated = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, image};
        VkExportMemoryAllocateInfo export = {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, &dedicated,
                                             VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
        VkMemoryAllocateInfo info = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &export, size, type};
        if (vk->vkAllocateMemory(vk->device, &info, nullptr, &memory) != VK_SUCCESS)
            return E_OUTOFMEMORY;
    }
    if (vk->vkBindImageMemory(vk->device, image, memory, 0) != VK_SUCCESS) {
        vk->vkFreeMemory(vk->device, memory, nullptr);
        return E_OUTOFMEMORY;
    }
    memset(out, 0, sizeof(*out));
    out->memory = memory;
    out->size = size;
    *type_index = type;
    return S_OK;
}

void D3dFree(D3dDevice *device, D3dAllocation *alloc)
{
    if (!alloc->block) {
        /* dedicated memory of a shared image. */
        if (alloc->memory) {
            device->vk.vkFreeMemory(device->vk.device, alloc->memory, nullptr);
            memset(alloc, 0, sizeof(*alloc));
        }
        return;
    }
    AcquireSRWLockExclusive(&device->memory_lock);
    D3dBlock *block = alloc->block;
    add_free(block, alloc->offset, alloc->size);
    if (block_empty(block))
        block->empty_since = GetTickCount64();
    ReleaseSRWLockExclusive(&device->memory_lock);
    memset(alloc, 0, sizeof(*alloc));
}

/* picks each kind's buffer memory type from a probe buffer's requirements. */
HRESULT D3dMemoryInit(D3dDevice *device)
{
    D3dVk *vk = &device->vk;
    VkBufferCreateInfo info = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = 65536;
    info.usage = buffer_usage(device);
    VkBuffer probe;
    if (vk->vkCreateBuffer(vk->device, &info, nullptr, &probe) != VK_SUCCESS)
        return E_FAIL;
    VkMemoryRequirements req;
    vk->vkGetBufferMemoryRequirements(vk->device, probe, &req);
    vk->vkDestroyBuffer(vk->device, probe, nullptr);
    device->buffer_bits = req.memoryTypeBits;
    for (UINT kind = 0; kind < D3D_MEMORY_KINDS; kind++) {
        int type = pick_type(device, kind, req.memoryTypeBits);
        device->buffer_types[kind] = type < 0 ? ~0u : (UINT)type;
    }
    if (device->buffer_types[D3D_MEMORY_DEVICE] == ~0u || device->buffer_types[D3D_MEMORY_UPLOAD] == ~0u)
        return E_FAIL;
    if (device->buffer_types[D3D_MEMORY_READBACK] == ~0u)
        device->buffer_types[D3D_MEMORY_READBACK] = device->buffer_types[D3D_MEMORY_UPLOAD];
    char value[8] = {};
    DWORD error = GetLastError();
    DWORD length = GetEnvironmentVariableA("MIME_D3D11_VRAM_UPLOAD", value, sizeof(value));
    SetLastError(error);
    device->vram_upload = length == 1 && value[0] == '1' && device->buffer_types[D3D_MEMORY_LOCAL] != ~0u;
    return S_OK;
}

/* ------------------------------------------------------------------ the ring */

static D3dRingChunk *take_completed_ring_chunk(D3dDevice *device, UINT64 completed, VkDeviceSize size, BOOL far)
{
    for (D3dRingChunk **link = &device->ring_chunks; *link; link = &(*link)->next) {
        D3dRingChunk *chunk = *link;
        if (chunk->serial <= completed && chunk->alloc.size >= size && !(far && chunk->local)) {
            *link = chunk->next;
            chunk->next = nullptr;
            chunk->head = 0;
            return chunk;
        }
    }
    return nullptr;
}

/* Reserve capacity before dropping ring_lock. A failed or demoted allocation
 * gives its reservation back under the same lock. */
static BOOL reserve_local(D3dDevice *device, VkDeviceSize size, BOOL far)
{
    if (far || size > RING_CHUNK_SIZE || device->ring_local_count >= RING_LOCAL_MAX || !local_available(device))
        return FALSE;
    device->ring_local_count++;
    return TRUE;
}

static D3dRingChunk *alloc_ring_chunk(D3dDevice *device, VkDeviceSize size, BOOL local)
{
    D3dRingChunk *chunk = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*chunk));
    if (!chunk)
        return nullptr;
    D3dMemoryKind kind = local ? D3D_MEMORY_LOCAL : D3D_MEMORY_UPLOAD;
    if (FAILED(D3dAllocBuffer(device, kind, D3D_MAX(RING_CHUNK_SIZE, size), 256, &chunk->alloc))) {
        HeapFree(GetProcessHeap(), 0, chunk);
        return nullptr;
    }
    chunk->local = local && chunk->alloc.block->kind == D3D_MEMORY_LOCAL;
    return chunk;
}

static D3dRingChunk *ring_chunk(D3dDevice *device, VkDeviceSize size)
{
    UINT64 completed = D3dCompleted(device);
    if (device->map_streaming)
        trim_ring(device, completed, 32ull << 20);
    D3dRingChunk *chunk = take_completed_ring_chunk(device, completed, size, FALSE);
    if (chunk)
        return chunk;
    BOOL local = reserve_local(device, size, FALSE);
    chunk = alloc_ring_chunk(device, size, local);
    if (local && (!chunk || !chunk->local))
        device->ring_local_count--;
    return chunk;
}

static BOOL ring_alloc(D3dDevice *device, VkDeviceSize reserved, VkDeviceSize used, VkDeviceSize align,
                       BOOL far, D3dRingSlice *out)
{
    D3dRingChunk **current = far ? &device->ring_far : &device->ring_current;
    AcquireSRWLockExclusive(&device->ring_lock);
    for (;;) {
        D3dRingChunk *chunk = *current;
        if (chunk && D3D_ALIGN(chunk->head, align) + reserved <= chunk->alloc.size) {
            VkDeviceSize offset = D3D_ALIGN(chunk->head, align);
            chunk->head = offset + used;
            chunk->serial = device->next_serial;
            out->chunk = chunk;
            out->buffer = chunk->alloc.buffer;
            out->offset = chunk->alloc.offset + offset;
            out->chunk_offset = offset;
            out->mapped = chunk->alloc.mapped + offset;
            ReleaseSRWLockExclusive(&device->ring_lock);
            return TRUE;
        }
        if (chunk) {
            /* reusable once what is recorded now has run. */
            chunk->serial = device->next_serial;
            chunk->next = device->ring_chunks;
            device->ring_chunks = chunk;
            *current = nullptr;
        }
        /* Fast reuse using cached completed serial before polling or allocating outside ring_lock. */
        UINT64 cached = __atomic_load_n(&device->completed, __ATOMIC_ACQUIRE);
        if (device->map_streaming)
            trim_ring(device, cached, 32ull << 20);
        D3dRingChunk *ready = take_completed_ring_chunk(device, cached, reserved, far);
        if (ready) {
            *current = ready;
            continue;
        }
        ReleaseSRWLockExclusive(&device->ring_lock);

        UINT64 completed = D3dCompleted(device);
        AcquireSRWLockExclusive(&device->ring_lock);
        if (device->map_streaming)
            trim_ring(device, completed, 32ull << 20);
        if (!*current) {
            ready = take_completed_ring_chunk(device, completed, reserved, far);
            if (ready) {
                *current = ready;
                continue;
            }
        } else {
            continue;
        }
        BOOL local = reserve_local(device, reserved, far);
        ReleaseSRWLockExclusive(&device->ring_lock);

        D3dRingChunk *fresh = alloc_ring_chunk(device, reserved, local);
        AcquireSRWLockExclusive(&device->ring_lock);
        if (local && (!fresh || !fresh->local))
            device->ring_local_count--;
        if (!fresh) {
            ReleaseSRWLockExclusive(&device->ring_lock);
            return FALSE;
        }
        if (!*current) {
            *current = fresh;
        } else {
            fresh->serial = 0;
            fresh->next = device->ring_chunks;
            device->ring_chunks = fresh;
        }
    }
}

BOOL D3dRingAllocReserved(D3dDevice *device, VkDeviceSize reserved, VkDeviceSize used, VkDeviceSize align,
                          D3dRingSlice *out)
{
    return ring_alloc(device, reserved, used, align, FALSE, out);
}

BOOL D3dRingAllocFar(D3dDevice *device, VkDeviceSize size, VkDeviceSize align, D3dRingSlice *out)
{
    return device->vram_upload && ring_alloc(device, size, size, align, TRUE, out);
}

BOOL D3dRingAlloc(D3dDevice *device, VkDeviceSize size, VkDeviceSize align, D3dRingSlice *out)
{
    return D3dRingAllocReserved(device, size, size, align, out);
}

D3dRingChunk *D3dRingChunkNew(D3dDevice *device, VkDeviceSize size)
{
    AcquireSRWLockExclusive(&device->ring_lock);
    D3dRingChunk *chunk = ring_chunk(device, size);
    ReleaseSRWLockExclusive(&device->ring_lock);
    return chunk;
}

BOOL D3dRingChunkAllocReserved(D3dRingChunk *chunk, VkDeviceSize reserved, VkDeviceSize used, VkDeviceSize align,
                               D3dRingSlice *out)
{
    VkDeviceSize offset = D3D_ALIGN(chunk->head, align);
    if (offset + reserved > chunk->alloc.size)
        return FALSE;
    chunk->head = offset + used;
    out->chunk = chunk;
    out->buffer = chunk->alloc.buffer;
    out->offset = chunk->alloc.offset + offset;
    out->chunk_offset = offset;
    out->mapped = chunk->alloc.mapped + offset;
    return TRUE;
}

BOOL D3dRingChunkAlloc(D3dRingChunk *chunk, VkDeviceSize size, VkDeviceSize align, D3dRingSlice *out)
{
    return D3dRingChunkAllocReserved(chunk, size, size, align, out);
}

/* ------------------------------------------------------------------ the constant buffer ring */

#define CB_CHUNK_SIZE (4ull << 20)
#define CB_WINDOW ((VkDeviceSize)D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * 16)
#define CB_STEP 256
/* cap ring descriptors to at most half the uniform buffer heap, and at most 8 chunks (32 MiB). */
#define CB_CHUNKS_MAX 8

struct D3dCbChunk {
    D3dCbChunk *next;
    D3dAllocation alloc;
    VkDeviceSize head;
    UINT64 serial;
    LONG pins;
    UINT cbv_base;
    D3dResource *users;
};

static void cb_unlink_locked(D3dResource *r)
{
    D3dCbChunk *chunk = r->buf.cb_chunk;
    if (!chunk)
        return;
    if (r->buf.cb_prev)
        r->buf.cb_prev->buf.cb_next = r->buf.cb_next;
    else
        chunk->users = r->buf.cb_next;
    if (r->buf.cb_next)
        r->buf.cb_next->buf.cb_prev = r->buf.cb_prev;
    r->buf.cb_prev = r->buf.cb_next = nullptr;
    r->buf.cb_chunk = nullptr;
    r->buf.cb_cbv = 0;
    chunk->pins--;
}

static void cb_link_locked(D3dCbChunk *chunk, D3dResource *r, UINT cbv)
{
    r->buf.cb_chunk = chunk;
    r->buf.cb_cbv = cbv;
    r->buf.cb_prev = nullptr;
    r->buf.cb_next = chunk->users;
    if (chunk->users)
        chunk->users->buf.cb_prev = r;
    chunk->users = r;
    chunk->pins++;
}

static D3dCbChunk *cb_chunk(D3dDevice *device)
{
    UINT64 completed = D3dCompleted(device);
    for (D3dCbChunk **link = &device->cb_chunks; *link; link = &(*link)->next) {
        D3dCbChunk *chunk = *link;
        if (chunk->serial <= completed && !chunk->pins) {
            *link = chunk->next;
            chunk->next = nullptr;
            chunk->head = 0;
            return chunk;
        }
    }
    UINT count = (UINT)(CB_CHUNK_SIZE / CB_STEP);
    UINT max_chunks = device->heap.capacity[D3D_HEAP_UNIFORM_BUFFER] / (2 * count);
    if (max_chunks > CB_CHUNKS_MAX)
        max_chunks = CB_CHUNKS_MAX;
    if (!max_chunks && device->heap.capacity[D3D_HEAP_UNIFORM_BUFFER] >= count * 2)
        max_chunks = 1;
    if (device->cb_chunk_count < max_chunks) {
        D3dCbChunk *chunk = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*chunk));
        if (!chunk)
            return nullptr;
        /* an extra window past the last slice keeps every descriptor inside the buffer. */
        if (FAILED(D3dAllocBuffer(device, device->vram_upload ? D3D_MEMORY_LOCAL : D3D_MEMORY_UPLOAD,
                                 CB_CHUNK_SIZE + CB_WINDOW, CB_STEP, &chunk->alloc))) {
            HeapFree(GetProcessHeap(), 0, chunk);
            return nullptr;
        }
        chunk->cbv_base = D3dHeapAllocRange(device, D3D_HEAP_UNIFORM_BUFFER, count);
        if (!chunk->cbv_base) {
            D3dFree(device, &chunk->alloc);
            HeapFree(GetProcessHeap(), 0, chunk);
            return nullptr;
        }
        D3dHeapWriteBuffers(device, chunk->cbv_base, chunk->alloc.buffer, chunk->alloc.offset, CB_STEP, CB_WINDOW, count);
        device->cb_chunk_count++;
        return chunk;
    }
    /*
     * A retired chunk can remain pinned indefinitely by a few rarely-updated dynamic buffers that are still read
     * every frame. When no deferred contexts exist, copy those unmapped buffers back to their own upload
     * allocation (once that original allocation is GPU-idle) and bump chunk->serial past their last_use so the
     * 4 MiB chunk is reclaimed as soon as in-flight reads finish instead of permanently deadlocking the ring.
     */
    if (!device->deferred_active) {
        D3dCbChunk *ready = nullptr;
        for (D3dCbChunk **link = &device->cb_chunks; *link; ) {
            D3dCbChunk *chunk = *link;
            D3dResource *u = chunk->users;
            while (u) {
                D3dResource *next_u = u->buf.cb_next;
                if (!u->buf.map_count && u->buf.alloc.mapped && u->buf.alloc_serial <= completed &&
                    u->buf.copyback_serial <= completed) {
                    memcpy(u->buf.alloc.mapped, u->buf.mapped, u->buf.size);
                    chunk->serial = D3D_MAX(chunk->serial, u->last_use);
                    u->buf.buffer = u->buf.alloc.buffer;
                    u->buf.offset = u->buf.alloc.offset;
                    u->buf.mapped = u->buf.alloc.mapped;
                    cb_unlink_locked(u);
                    u->buf.version++;
                    __atomic_add_fetch(&device->buffer_binding_epoch, 1, __ATOMIC_RELEASE);
                }
                u = next_u;
            }
            if (!ready && chunk->serial <= completed && !chunk->pins) {
                *link = chunk->next;
                chunk->next = nullptr;
                chunk->head = 0;
                ready = chunk;
                continue;
            }
            link = &(*link)->next;
        }
        if (ready)
            return ready;
    }
    return nullptr;
}

BOOL D3dCbAlloc(D3dDevice *device, D3dResource *r, VkDeviceSize size, D3dCbSlice *out, BOOL *retired)
{
    *retired = FALSE;
    if (size > CB_WINDOW)
        return FALSE;
    size = D3D_ALIGN(size, CB_STEP);
    AcquireSRWLockExclusive(&device->cb_lock);
    D3dCbChunk *chunk = device->cb_current;
    if (!chunk || chunk->head + size > CB_CHUNK_SIZE) {
        D3dCbChunk *next = cb_chunk(device);
        if (!next) {
            ReleaseSRWLockExclusive(&device->cb_lock);
            return FALSE;
        }
        if (chunk) {
            chunk->serial = D3D_MAX(chunk->serial, device->next_serial);
            chunk->next = device->cb_chunks;
            device->cb_chunks = chunk;
            *retired = TRUE;
        }
        chunk = device->cb_current = next;
    }
    if (r->buf.cb_chunk) {
        r->buf.cb_chunk->serial = D3D_MAX(r->buf.cb_chunk->serial, D3D_MAX(r->last_use, device->next_serial));
        if (r->buf.cb_chunk != chunk)
            cb_unlink_locked(r);
    } else {
        r->buf.alloc_serial = D3D_MAX(r->last_use, device->next_serial);
    }
    VkDeviceSize offset = chunk->head;
    chunk->head += size;
    UINT cbv = chunk->cbv_base + (UINT)(offset / CB_STEP);
    out->chunk = chunk;
    out->buffer = chunk->alloc.buffer;
    out->offset = chunk->alloc.offset + offset;
    out->mapped = chunk->alloc.mapped + offset;
    if (r->buf.cb_chunk == chunk)
        r->buf.cb_cbv = cbv;
    else
        cb_link_locked(chunk, r, cbv);
    out->cbv = cbv;
    ReleaseSRWLockExclusive(&device->cb_lock);
    return TRUE;
}

/* the gpu may read the chunk until serial. */
void D3dCbUnpin(D3dDevice *device, D3dResource *r, UINT64 serial)
{
    if (!r->buf.cb_chunk)
        return;
    AcquireSRWLockExclusive(&device->cb_lock);
    if (r->buf.cb_chunk) {
        r->buf.cb_chunk->serial = D3D_MAX(r->buf.cb_chunk->serial, serial);
        cb_unlink_locked(r);
    }
    ReleaseSRWLockExclusive(&device->cb_lock);
}

/* gives back the unused end of the chunk's last slice. */
void D3dRingTrim(D3dDevice *device, const D3dRingSlice *slice, VkDeviceSize reserved, VkDeviceSize used)
{
    AcquireSRWLockExclusive(&device->ring_lock);
    if (slice->chunk->head == slice->chunk_offset + reserved)
        slice->chunk->head = slice->chunk_offset + used;
    ReleaseSRWLockExclusive(&device->ring_lock);
}

/* reused once the command list's last execution is done. */
void D3dRingChunkRelease(D3dDevice *device, D3dRingChunk *chunk, UINT64 serial)
{
    D3dCbvForgetRange(device, chunk->alloc.buffer, chunk->alloc.offset, chunk->alloc.size, serial);
    AcquireSRWLockExclusive(&device->ring_lock);
    chunk->serial = serial;
    chunk->next = device->ring_chunks;
    device->ring_chunks = chunk;
    ReleaseSRWLockExclusive(&device->ring_lock);
}

/* binding tables: one dynamic uniform buffer per stage. */
VkDescriptorSet D3dRingTableSet(D3dDevice *device, D3dRingChunk *chunk)
{
    /* the ring lock also serializes descriptor-pool allocation and reclamation. */
    AcquireSRWLockExclusive(&device->ring_lock);
    if (chunk->table_set) {
        VkDescriptorSet set = chunk->table_set;
        ReleaseSRWLockExclusive(&device->ring_lock);
        return set;
    }
    D3dVk *vk = &device->vk;
    VkDescriptorSetAllocateInfo info = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    info.descriptorPool = device->table_pool;
    info.descriptorSetCount = 1;
    info.pSetLayouts = &device->table_layout;
    if (vk->vkAllocateDescriptorSets(vk->device, &info, &chunk->table_set) != VK_SUCCESS) {
        chunk->table_set = VK_NULL_HANDLE;
        ReleaseSRWLockExclusive(&device->ring_lock);
        D3dLog("d3d11: no descriptor set for a binding table chunk");
        return VK_NULL_HANDLE;
    }
    VkDescriptorBufferInfo buffers[D3D_STAGES];
    VkWriteDescriptorSet writes[D3D_STAGES];
    for (UINT i = 0; i < D3D_STAGES; i++) {
        buffers[i] = (VkDescriptorBufferInfo){chunk->alloc.buffer, chunk->alloc.offset, DXBC_TABLE_DWORDS * 4};
        writes[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[i].dstSet = chunk->table_set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        writes[i].pBufferInfo = &buffers[i];
    }
    vk->vkUpdateDescriptorSets(vk->device, D3D_STAGES, writes, 0, nullptr);
    VkDescriptorSet set = chunk->table_set;
    ReleaseSRWLockExclusive(&device->ring_lock);
    return set;
}

void D3dMemoryDestroy(D3dDevice *device)
{
    while (device->blocks) {
        D3dBlock *block = device->blocks;
        device->blocks = block->next;
        destroy_block(device, block);
    }
    if (device->ring_current) {
        device->ring_current->next = device->ring_chunks;
        device->ring_chunks = device->ring_current;
        device->ring_current = nullptr;
    }
    if (device->ring_far) {
        device->ring_far->next = device->ring_chunks;
        device->ring_chunks = device->ring_far;
        device->ring_far = nullptr;
    }
    while (device->ring_chunks) {
        D3dRingChunk *chunk = device->ring_chunks;
        device->ring_chunks = chunk->next;
        HeapFree(GetProcessHeap(), 0, chunk);
    }
    if (device->cb_current) {
        device->cb_current->next = device->cb_chunks;
        device->cb_chunks = device->cb_current;
        device->cb_current = nullptr;
    }
    while (device->cb_chunks) {
        D3dCbChunk *chunk = device->cb_chunks;
        device->cb_chunks = chunk->next;
        HeapFree(GetProcessHeap(), 0, chunk);
    }
}
