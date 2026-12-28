/*
 * the descriptor heap: one update-after-bind array per descriptor kind, so a view's descriptor is written once when
 * the view is made, without waiting. index 0 of each array is a null descriptor, so unbound slots read zeros.
 *
 * also deferred destruction of objects the gpu may still use.
 */
#include "d3d11_private.h"

typedef struct D3dCbvEntry {
    VkBuffer buffer;
    VkDeviceSize offset, size;
    UINT index;
    UINT64 last_use;
} D3dCbvEntry;

static UINT heap_pop_ready(D3dHeap *heap, UINT kind, UINT64 completed, BOOL scan_all)
{
    UINT count = heap->freed[kind].count;
    if (!count)
        return 0;
    UINT cap = heap->freed[kind].capacity;
    UINT head = heap->freed[kind].head;
    if (heap->freed[kind].serial[head] <= completed) {
        UINT index = heap->freed[kind].index[head];
        heap->freed[kind].head = (head + 1) % cap;
        heap->freed[kind].count--;
        return index;
    }
    if (!scan_all)
        return 0;
    for (UINT i = 1; i < count; i++) {
        UINT pos = (head + i) % cap;
        if (heap->freed[kind].serial[pos] <= completed) {
            UINT index = heap->freed[kind].index[pos];
            UINT last = (head + count - 1) % cap;
            heap->freed[kind].index[pos] = heap->freed[kind].index[last];
            heap->freed[kind].serial[pos] = heap->freed[kind].serial[last];
            heap->freed[kind].count--;
            return index;
        }
    }
    return 0;
}

UINT D3dHeapAlloc(D3dDevice *device, UINT kind)
{
    D3dHeap *heap = &device->heap;
    UINT index = 0;
    AcquireSRWLockExclusive(&heap->lock);
    UINT64 completed = device->completed;
    /* reuse a freed index the gpu is done with, else take a new one. */
    index = heap_pop_ready(heap, kind, completed, FALSE);
    if (!index && heap->next[kind] < heap->capacity[kind])
        index = heap->next[kind]++;
    ReleaseSRWLockExclusive(&heap->lock);
    if (index)
        return index;

    /* heap appears full: refresh GPU progress, collect deferred garbage, and sweep cached CBVs. */
    completed = D3dCompleted(device);
    if (kind == D3D_HEAP_UNIFORM_BUFFER)
        D3dCbvSweep(device, completed, TRUE);
    AcquireSRWLockExclusive(&heap->lock);
    index = heap_pop_ready(heap, kind, device->completed, TRUE);
    if (!index && heap->next[kind] < heap->capacity[kind])
        index = heap->next[kind]++;
    BOOL has_pending = heap->freed[kind].count != 0;
    ReleaseSRWLockExclusive(&heap->lock);
    if (index)
        return index;

    /* last resort: wait for already-submitted GPU work so in-flight descriptors can be reclaimed. */
    BOOL has_cbvs = FALSE;
    if (kind == D3D_HEAP_UNIFORM_BUFFER) {
        AcquireSRWLockShared(&device->cbv_lock);
        has_cbvs = device->cbv_count != 0;
        ReleaseSRWLockShared(&device->cbv_lock);
    }
    UINT64 submitted = device->next_serial > 1 ? device->next_serial - 1 : 0;
    if (submitted > device->completed && (has_pending || device->garbage_count || has_cbvs)) {
        D3dWaitSerial(device, submitted);
        if (kind == D3D_HEAP_UNIFORM_BUFFER)
            D3dCbvSweep(device, device->completed, TRUE);
        AcquireSRWLockExclusive(&heap->lock);
        index = heap_pop_ready(heap, kind, device->completed, TRUE);
        if (!index && heap->next[kind] < heap->capacity[kind])
            index = heap->next[kind]++;
        ReleaseSRWLockExclusive(&heap->lock);
        if (index)
            return index;
    }

    LONG logged = InterlockedIncrement(&heap->full_logs[kind]);
    if (logged <= 4 || (logged & (logged - 1)) == 0)
        D3dLog("d3d11: descriptor heap %u is full (count=%ld)", kind, logged);
    return 0;
}

UINT D3dHeapAllocRange(D3dDevice *device, UINT kind, UINT count)
{
    D3dHeap *heap = &device->heap;
    UINT index = 0;
    AcquireSRWLockExclusive(&heap->lock);
    if (heap->next[kind] + count <= heap->capacity[kind]) {
        index = heap->next[kind];
        heap->next[kind] += count;
    }
    ReleaseSRWLockExclusive(&heap->lock);
    return index;
}

static void heap_release(D3dDevice *device, UINT kind, UINT index, UINT64 serial)
{
    D3dHeap *heap = &device->heap;
    if (serial <= device->completed)
        serial = 0;
    AcquireSRWLockExclusive(&heap->lock);
    if (heap->freed[kind].count == heap->freed[kind].capacity) {
        UINT old_cap = heap->freed[kind].capacity;
        UINT capacity = old_cap ? old_cap * 2 : 256;
        UINT *index_array = HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(UINT));
        UINT64 *serial_array = HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(UINT64));
        if (index_array && serial_array) {
            for (UINT i = 0; i < heap->freed[kind].count; i++) {
                UINT pos = (heap->freed[kind].head + i) % old_cap;
                index_array[i] = heap->freed[kind].index[pos];
                serial_array[i] = heap->freed[kind].serial[pos];
            }
            HeapFree(GetProcessHeap(), 0, heap->freed[kind].index);
            HeapFree(GetProcessHeap(), 0, heap->freed[kind].serial);
            heap->freed[kind].index = index_array;
            heap->freed[kind].serial = serial_array;
            heap->freed[kind].head = 0;
            heap->freed[kind].capacity = capacity;
        } else {
            HeapFree(GetProcessHeap(), 0, index_array);
            HeapFree(GetProcessHeap(), 0, serial_array);
        }
    }
    if (heap->freed[kind].count < heap->freed[kind].capacity) {
        UINT cap = heap->freed[kind].capacity;
        UINT pos;
        if (!serial) {
            heap->freed[kind].head = (heap->freed[kind].head + cap - 1) % cap;
            pos = heap->freed[kind].head;
        } else {
            pos = (heap->freed[kind].head + heap->freed[kind].count) % cap;
        }
        heap->freed[kind].index[pos] = index;
        heap->freed[kind].serial[pos] = serial;
        heap->freed[kind].count++;
    }
    ReleaseSRWLockExclusive(&heap->lock);
}

/* the index is reused once what is recorded now has run. */
void D3dHeapFree(D3dDevice *device, UINT kind, UINT index)
{
    if (index)
        heap_release(device, kind, index, device->next_serial);
}

static const VkDescriptorType HEAP_TYPES[D3D_HEAP_KINDS] = {
    VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,        VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
    VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,
    VK_DESCRIPTOR_TYPE_SAMPLER,              VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
    VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
};

static void write_one(D3dDevice *device, UINT kind, UINT index, const VkDescriptorImageInfo *image,
                      const VkBufferView *texel, const VkDescriptorBufferInfo *buffer)
{
    VkWriteDescriptorSet write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = device->heap.set;
    write.dstBinding = kind;
    write.dstArrayElement = index;
    write.descriptorCount = 1;
    write.descriptorType = HEAP_TYPES[kind];
    write.pImageInfo = image;
    write.pTexelBufferView = texel;
    write.pBufferInfo = buffer;
    device->vk.vkUpdateDescriptorSets(device->vk.device, 1, &write, 0, nullptr);
}

void D3dHeapWriteImage(D3dDevice *device, UINT kind, UINT index, VkImageView view)
{
    VkDescriptorImageInfo info = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    write_one(device, kind, index, &info, nullptr, nullptr);
}

void D3dHeapWriteTexel(D3dDevice *device, UINT kind, UINT index, VkBufferView view)
{
    write_one(device, kind, index, nullptr, &view, nullptr);
}

void D3dHeapWriteSampler(D3dDevice *device, UINT index, VkSampler sampler)
{
    VkDescriptorImageInfo info = {sampler};
    write_one(device, D3D_HEAP_SAMPLER, index, &info, nullptr, nullptr);
}

void D3dHeapWriteBuffer(D3dDevice *device, UINT index, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize range)
{
    VkDescriptorBufferInfo info = {buffer, offset, range};
    write_one(device, D3D_HEAP_UNIFORM_BUFFER, index, nullptr, nullptr, &info);
}

void D3dHeapWriteStorageBuffer(D3dDevice *device, UINT index, VkBuffer buffer, VkDeviceSize offset,
                               VkDeviceSize range)
{
    VkDescriptorBufferInfo info = {buffer, offset, range};
    write_one(device, D3D_HEAP_STORAGE_BUFFER, index, nullptr, nullptr, &info);
}

void D3dHeapWriteBuffers(D3dDevice *device, UINT index, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize stride,
                         VkDeviceSize range, UINT count)
{
    VkDescriptorBufferInfo *infos = HeapAlloc(GetProcessHeap(), 0, count * sizeof(*infos));
    if (!infos)
        return;
    for (UINT i = 0; i < count; i++)
        infos[i] = (VkDescriptorBufferInfo){buffer, offset + i * stride, range};
    VkWriteDescriptorSet write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = device->heap.set;
    write.dstBinding = D3D_HEAP_UNIFORM_BUFFER;
    write.dstArrayElement = index;
    write.descriptorCount = count;
    write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    write.pBufferInfo = infos;
    device->vk.vkUpdateDescriptorSets(device->vk.device, 1, &write, 0, nullptr);
    HeapFree(GetProcessHeap(), 0, infos);
}

/* the heap is sized by the gpu's limits. direct3d allows only 4096 sampler states. */
#define NULL_BUFFER_SIZE 256

/*
 * without null descriptors, as on macOS, index 0 of each array holds a zeroed 1x1 image and a zeroed buffer,
 * which read zeros like direct3d's unbound slots. shaders that read another kind of image than 2d there get no
 * defined result.
 */
static HRESULT null_stand_ins(D3dDevice *device)
{
    D3dVk *vk = &device->vk;
    VkImageCreateInfo image = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = VK_FORMAT_R8G8B8A8_UNORM;
    image.extent = (VkExtent3D){1, 1, 1};
    image.mipLevels = image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (vk->vkCreateImage(vk->device, &image, nullptr, &device->null_image) != VK_SUCCESS ||
        FAILED(D3dAllocImage(device, device->null_image, &image, &device->null_image_memory)))
        return E_FAIL;
    VkImageViewCreateInfo view = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = device->null_image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = image.format;
    view.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vk->vkCreateImageView(vk->device, &view, nullptr, &device->null_image_view) != VK_SUCCESS)
        return E_FAIL;
    if (FAILED(D3dAllocBuffer(device, D3D_MEMORY_DEVICE, NULL_BUFFER_SIZE, 256, &device->null_buffer)))
        return E_FAIL;
    for (UINT i = 0; i < 2; i++) {
        VkBufferViewCreateInfo texel = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};
        texel.buffer = device->null_buffer.buffer;
        texel.format = VK_FORMAT_R32_UINT;
        texel.offset = device->null_buffer.offset;
        texel.range = NULL_BUFFER_SIZE;
        if (vk->vkCreateBufferView(vk->device, &texel, nullptr, &device->null_texel_views[i]) != VK_SUCCESS)
            return E_FAIL;
    }
    VkCommandBuffer cmd = D3dInitCommands(device);
    if (!cmd) {
        HRESULT hr = (HRESULT)GetLastError();
        D3dInitDone(device);
        return FAILED(hr) ? hr : E_FAIL;
    }
    VkImageMemoryBarrier2 to_clear = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    to_clear.dstStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT;
    to_clear.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    to_clear.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_clear.srcQueueFamilyIndex = to_clear.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_clear.image = device->null_image;
    to_clear.subresourceRange = view.subresourceRange;
    VkDependencyInfo dependency = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &to_clear;
    vk->vkCmdPipelineBarrier2(cmd, &dependency);
    VkClearColorValue zero = {};
    vk->vkCmdClearColorImage(cmd, device->null_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1,
                             &view.subresourceRange);
    vk->vkCmdFillBuffer(cmd, device->null_buffer.buffer, device->null_buffer.offset, NULL_BUFFER_SIZE, 0);
    VkImageMemoryBarrier2 to_use = to_clear;
    to_use.srcStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT;
    to_use.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    to_use.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    to_use.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
    to_use.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_use.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkMemoryBarrier2 buffer_ready = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    buffer_ready.srcStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT;
    buffer_ready.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    buffer_ready.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    buffer_ready.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    dependency.pImageMemoryBarriers = &to_use;
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &buffer_ready;
    vk->vkCmdPipelineBarrier2(cmd, &dependency);
    D3dInitDone(device);
    D3dHeapWriteImage(device, D3D_HEAP_SAMPLED_IMAGE, 0, device->null_image_view);
    D3dHeapWriteImage(device, D3D_HEAP_STORAGE_IMAGE, 0, device->null_image_view);
    D3dHeapWriteTexel(device, D3D_HEAP_UNIFORM_TEXEL, 0, device->null_texel_views[0]);
    D3dHeapWriteTexel(device, D3D_HEAP_STORAGE_TEXEL, 0, device->null_texel_views[1]);
    D3dHeapWriteBuffer(device, 0, device->null_buffer.buffer, device->null_buffer.offset, NULL_BUFFER_SIZE);
    D3dHeapWriteStorageBuffer(device, 0, device->null_buffer.buffer, device->null_buffer.offset, NULL_BUFFER_SIZE);
    return S_OK;
}

HRESULT D3dHeapInit(D3dDevice *device)
{
    D3dVk *vk = &device->vk;
    D3dHeap *heap = &device->heap;
    VkPhysicalDeviceVulkan12Properties p12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    VkPhysicalDeviceProperties2 props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &p12};
    vk->vkGetPhysicalDeviceProperties2(vk->physical, &props);
    UINT limits[D3D_HEAP_KINDS] = {
        p12.maxDescriptorSetUpdateAfterBindSampledImages, p12.maxDescriptorSetUpdateAfterBindStorageImages,
        p12.maxDescriptorSetUpdateAfterBindSampledImages, p12.maxDescriptorSetUpdateAfterBindStorageImages,
        p12.maxDescriptorSetUpdateAfterBindSamplers,      p12.maxDescriptorSetUpdateAfterBindUniformBuffers,
        p12.maxDescriptorSetUpdateAfterBindStorageBuffers,
    };
    static const UINT wanted[D3D_HEAP_KINDS] = {1 << 18, 1 << 16, 1 << 16, 1 << 16, 4096 + 1, 1 << 18, 1 << 16};
    VkDescriptorSetLayoutBinding bindings[D3D_HEAP_KINDS];
    VkDescriptorBindingFlags flags[D3D_HEAP_KINDS];
    VkDescriptorPoolSize sizes[D3D_HEAP_KINDS];
    for (UINT i = 0; i < D3D_HEAP_KINDS; i++) {
        heap->capacity[i] = D3D_MIN(wanted[i], limits[i]);
        heap->next[i] = 1;
        bindings[i] = (VkDescriptorSetLayoutBinding){i, HEAP_TYPES[i], heap->capacity[i], VK_SHADER_STAGE_ALL};
        flags[i] = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
                   VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
        sizes[i] = (VkDescriptorPoolSize){HEAP_TYPES[i], heap->capacity[i]};
    }
    VkDescriptorSetLayoutBindingFlagsCreateInfo binding_flags = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    binding_flags.bindingCount = D3D_HEAP_KINDS;
    binding_flags.pBindingFlags = flags;
    VkDescriptorSetLayoutCreateInfo layout = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &binding_flags};
    layout.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    layout.bindingCount = D3D_HEAP_KINDS;
    layout.pBindings = bindings;
    if (vk->vkCreateDescriptorSetLayout(vk->device, &layout, nullptr, &device->heap_layout) != VK_SUCCESS)
        return E_FAIL;

    VkDescriptorPoolCreateInfo pool = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    pool.maxSets = 1;
    pool.poolSizeCount = D3D_HEAP_KINDS;
    pool.pPoolSizes = sizes;
    if (vk->vkCreateDescriptorPool(vk->device, &pool, nullptr, &device->heap_pool) != VK_SUCCESS)
        return E_FAIL;
    VkDescriptorSetAllocateInfo alloc = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    alloc.descriptorPool = device->heap_pool;
    alloc.descriptorSetCount = 1;
    alloc.pSetLayouts = &device->heap_layout;
    if (vk->vkAllocateDescriptorSets(vk->device, &alloc, &heap->set) != VK_SUCCESS)
        return E_FAIL;

    /* binding tables: a dynamic uniform buffer per stage. */
    VkDescriptorSetLayoutBinding tables[D3D_STAGES];
    for (UINT i = 0; i < D3D_STAGES; i++)
        tables[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_ALL};
    VkDescriptorSetLayoutCreateInfo table_layout = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    table_layout.bindingCount = D3D_STAGES;
    table_layout.pBindings = tables;
    if (vk->vkCreateDescriptorSetLayout(vk->device, &table_layout, nullptr, &device->table_layout) != VK_SUCCESS)
        return E_FAIL;
    VkDescriptorPoolSize table_size = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1024 * D3D_STAGES};
    VkDescriptorPoolCreateInfo table_pool = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    /* a chunk's set goes back when the chunk does. */
    table_pool.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    table_pool.maxSets = 1024;
    table_pool.poolSizeCount = 1;
    table_pool.pPoolSizes = &table_size;
    if (vk->vkCreateDescriptorPool(vk->device, &table_pool, nullptr, &device->table_pool) != VK_SUCCESS)
        return E_FAIL;

    if (device->has_push_descriptor) {
        VkDescriptorSetLayoutBinding cbs[DXBC_DIRECT_CB_BINDINGS];
        for (UINT i = 0; i < DXBC_DIRECT_CB_BINDINGS; i++)
            cbs[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_ALL};
        VkDescriptorSetLayoutCreateInfo cb_layout = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        cb_layout.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
        cb_layout.bindingCount = DXBC_DIRECT_CB_BINDINGS;
        cb_layout.pBindings = cbs;
        if (vk->vkCreateDescriptorSetLayout(vk->device, &cb_layout, nullptr, &device->cb_layout) != VK_SUCCESS)
            device->cb_layout = VK_NULL_HANDLE;
    }

    VkDescriptorSetLayout sets[3] = {device->heap_layout, device->table_layout, device->cb_layout};
    VkPipelineLayoutCreateInfo pipeline = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipeline.setLayoutCount = device->cb_layout ? 3 : 2;
    pipeline.pSetLayouts = sets;
    if (vk->vkCreatePipelineLayout(vk->device, &pipeline, nullptr, &device->pipeline_layout) != VK_SUCCESS)
        return E_FAIL;

    if (device->has_null_descriptor) {
        D3dHeapWriteImage(device, D3D_HEAP_SAMPLED_IMAGE, 0, VK_NULL_HANDLE);
        D3dHeapWriteImage(device, D3D_HEAP_STORAGE_IMAGE, 0, VK_NULL_HANDLE);
        D3dHeapWriteTexel(device, D3D_HEAP_UNIFORM_TEXEL, 0, VK_NULL_HANDLE);
        D3dHeapWriteTexel(device, D3D_HEAP_STORAGE_TEXEL, 0, VK_NULL_HANDLE);
        D3dHeapWriteBuffer(device, 0, VK_NULL_HANDLE, 0, VK_WHOLE_SIZE);
        D3dHeapWriteStorageBuffer(device, 0, VK_NULL_HANDLE, 0, VK_WHOLE_SIZE);
    } else {
        HRESULT hr = null_stand_ins(device);
        if (FAILED(hr))
            return hr;
    }
    /* the null sampler is direct3d's default sampler state. */
    VkSamplerCreateInfo sampler = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.maxLod = VK_LOD_CLAMP_NONE;
    if (vk->vkCreateSampler(vk->device, &sampler, nullptr, &device->null_sampler) != VK_SUCCESS)
        return E_FAIL;
    D3dHeapWriteSampler(device, 0, device->null_sampler);
    return S_OK;
}

/* ------------------------------------------------------------------ constant buffer descriptors */

static UINT64 cbv_hash(VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size)
{
    return ((UINT64)(UINT_PTR)buffer * 0x9E3779B97F4A7C15ull) ^ (offset * 0xC2B2AE3D27D4EB4Full) ^ size;
}

/* cached per range, made the first time it is bound. */
static UINT cbv_index(D3dDevice *device, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size,
                      BOOL pinned, BOOL require_cached)
{
    size = D3D_MIN(size, D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * 16);
    UINT64 hash = cbv_hash(buffer, offset, size);
    UINT64 use_serial = pinned ? UINT64_MAX : device->next_serial;
    AcquireSRWLockShared(&device->cbv_lock);
    if (device->cbv_capacity) {
        UINT mask = device->cbv_capacity - 1;
        for (UINT i = (UINT)(hash >> 32) & mask;; i = (i + 1) & mask) {
            D3dCbvEntry *e = &device->cbv[i];
            if (!e->buffer)
                break;
            if (e->buffer == buffer && e->offset == offset && e->size == size) {
                UINT index = e->index;
                if (e->last_use < use_serial)
                    e->last_use = use_serial;
                ReleaseSRWLockShared(&device->cbv_lock);
                return index;
            }
        }
    }
    UINT current_count = device->cbv_count;
    ReleaseSRWLockShared(&device->cbv_lock);

    UINT soft_cap = D3D_MIN(D3D_MAX(device->heap.capacity[D3D_HEAP_UNIFORM_BUFFER] / 4, 4096u), 65536u);
    if (current_count >= soft_cap) {
        UINT64 completed = __atomic_load_n(&device->completed, __ATOMIC_RELAXED);
        if (completed > 8 && completed > __atomic_load_n(&device->cbv_sweep_completed, __ATOMIC_RELAXED))
            D3dCbvSweep(device, completed, FALSE);
    }

    UINT index = D3dHeapAlloc(device, D3D_HEAP_UNIFORM_BUFFER);
    if (!index)
        return 0;
    D3dHeapWriteBuffer(device, index, buffer, offset, size);
    AcquireSRWLockExclusive(&device->cbv_lock);
    if ((device->cbv_count + 1) * 2 > device->cbv_capacity) {
        UINT capacity = device->cbv_capacity ? device->cbv_capacity * 2 : 1024;
        D3dCbvEntry *table = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, capacity * sizeof(*table));
        if (table) {
            for (UINT i = 0; i < device->cbv_capacity; i++) {
                D3dCbvEntry *e = &device->cbv[i];
                if (!e->buffer)
                    continue;
                UINT j = (UINT)(cbv_hash(e->buffer, e->offset, e->size) >> 32) & (capacity - 1);
                while (table[j].buffer)
                    j = (j + 1) & (capacity - 1);
                table[j] = *e;
            }
            HeapFree(GetProcessHeap(), 0, device->cbv);
            device->cbv = table;
            device->cbv_capacity = capacity;
        }
    }
    if ((device->cbv_count + 1) * 2 <= device->cbv_capacity) {
        UINT mask = device->cbv_capacity - 1;
        UINT i = (UINT)(hash >> 32) & mask;
        while (device->cbv[i].buffer && !(device->cbv[i].buffer == buffer && device->cbv[i].offset == offset &&
                                          device->cbv[i].size == size))
            i = (i + 1) & mask;
        if (!device->cbv[i].buffer) {
            device->cbv[i] = (D3dCbvEntry){buffer, offset, size, index, use_serial};
            device->cbv_count++;
        } else {
            /* another thread made it first. */
            if (device->cbv[i].last_use < use_serial)
                device->cbv[i].last_use = use_serial;
            D3dHeapFree(device, D3D_HEAP_UNIFORM_BUFFER, index);
            index = device->cbv[i].index;
        }
    } else {
        /* table failed to grow: return descriptor when this submission completes so it cannot leak. */
        D3dHeapFree(device, D3D_HEAP_UNIFORM_BUFFER, index);
        if (require_cached)
            index = 0;
    }
    ReleaseSRWLockExclusive(&device->cbv_lock);
    return index;
}

UINT D3dCbvIndex(D3dDevice *device, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size, BOOL pinned)
{
    return cbv_index(device, buffer, offset, size, pinned, FALSE);
}

/* A reusable list needs a pin until chunk release. A transient index expires at next_serial. */
UINT D3dListCbvIndex(D3dDevice *device, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size)
{
    return cbv_index(device, buffer, offset, size, TRUE, TRUE);
}

static void cbv_erase_at(D3dDevice *device, UINT i)
{
    UINT mask = device->cbv_capacity - 1;
    device->cbv[i] = (D3dCbvEntry){0};
    device->cbv_count--;
    for (UINT j = (i + 1) & mask; device->cbv[j].buffer; j = (j + 1) & mask) {
        D3dCbvEntry move = device->cbv[j];
        device->cbv[j] = (D3dCbvEntry){0};
        UINT k = (UINT)(cbv_hash(move.buffer, move.offset, move.size) >> 32) & mask;
        while (device->cbv[k].buffer)
            k = (k + 1) & mask;
        device->cbv[k] = move;
    }
}

void D3dCbvSweep(D3dDevice *device, UINT64 completed, BOOL aggressive)
{
    UINT64 cutoff = aggressive ? completed : (completed > 8 ? completed - 8 : 0);
    if (!cutoff && !aggressive)
        return;
    AcquireSRWLockExclusive(&device->cbv_lock);
    if (!device->cbv_count) {
        ReleaseSRWLockExclusive(&device->cbv_lock);
        return;
    }
    if (completed > device->cbv_sweep_completed)
        __atomic_store_n(&device->cbv_sweep_completed, completed, __ATOMIC_RELAXED);
    UINT cap = device->cbv_capacity;
    for (UINT i = 0; i < cap; i++) {
        while (device->cbv[i].buffer && device->cbv[i].last_use != UINT64_MAX &&
               device->cbv[i].last_use <= cutoff) {
            heap_release(device, D3D_HEAP_UNIFORM_BUFFER, device->cbv[i].index, 0);
            cbv_erase_at(device, i);
        }
    }
    ReleaseSRWLockExclusive(&device->cbv_lock);
}

void D3dCbvForgetRange(D3dDevice *device, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size, UINT64 serial)
{
    if (!buffer || !size)
        return;
    VkDeviceSize end = offset + size;
    AcquireSRWLockExclusive(&device->cbv_lock);
    if (!device->cbv_count) {
        ReleaseSRWLockExclusive(&device->cbv_lock);
        return;
    }
    UINT cap = device->cbv_capacity;
    for (UINT i = 0; i < cap; i++) {
        while (device->cbv[i].buffer == buffer && device->cbv[i].offset >= offset && device->cbv[i].offset < end) {
            heap_release(device, D3D_HEAP_UNIFORM_BUFFER, device->cbv[i].index, serial);
            cbv_erase_at(device, i);
        }
    }
    ReleaseSRWLockExclusive(&device->cbv_lock);
}

void D3dCbvForgetBuffer(D3dDevice *device, VkBuffer buffer)
{
    if (!buffer)
        return;
    AcquireSRWLockExclusive(&device->cbv_lock);
    if (device->cbv_capacity) {
        UINT cap = device->cbv_capacity;
        UINT mask = cap - 1;
        for (UINT i = 0; i < cap; i++) {
            while (device->cbv[i].buffer == buffer) {
                D3dHeapFree(device, D3D_HEAP_UNIFORM_BUFFER, device->cbv[i].index);
                device->cbv[i] = (D3dCbvEntry){0};
                device->cbv_count--;
                for (UINT j = (i + 1) & mask; device->cbv[j].buffer; j = (j + 1) & mask) {
                    D3dCbvEntry move = device->cbv[j];
                    device->cbv[j] = (D3dCbvEntry){0};
                    UINT k = (UINT)(cbv_hash(move.buffer, move.offset, move.size) >> 32) & mask;
                    while (device->cbv[k].buffer)
                        k = (k + 1) & mask;
                    device->cbv[k] = move;
                }
            }
        }
    }
    ReleaseSRWLockExclusive(&device->cbv_lock);
}

/* ------------------------------------------------------------------ deferred destruction */

static void destroy(D3dDevice *device, D3dGarbage *g)
{
    D3dVk *vk = &device->vk;
    switch (g->type) {
    case D3D_GARBAGE_IMAGE:
        vk->vkDestroyImage(vk->device, (VkImage)g->handle, nullptr);
        break;
    case D3D_GARBAGE_IMAGE_VIEW:
        vk->vkDestroyImageView(vk->device, (VkImageView)g->handle, nullptr);
        break;
    case D3D_GARBAGE_BUFFER_VIEW:
        vk->vkDestroyBufferView(vk->device, (VkBufferView)g->handle, nullptr);
        break;
    case D3D_GARBAGE_SAMPLER:
        vk->vkDestroySampler(vk->device, (VkSampler)g->handle, nullptr);
        break;
    case D3D_GARBAGE_SHADER:
        vk->vkDestroyShaderEXT(vk->device, (VkShaderEXT)g->handle, nullptr);
        break;
    case D3D_GARBAGE_QUERY_POOL:
        vk->vkDestroyQueryPool(vk->device, (VkQueryPool)g->handle, nullptr);
        break;
    case D3D_GARBAGE_MEMORY:
        D3dFree(device, &g->alloc);
        break;
    case D3D_GARBAGE_HEAP:
        heap_release(device, g->heap_kind, (UINT)g->handle, 0);
        break;
    case D3D_GARBAGE_COMMAND_POOL:
        vk->vkDestroyCommandPool(vk->device, (VkCommandPool)g->handle, nullptr);
        break;
    case D3D_GARBAGE_SEMAPHORE:
        vk->vkDestroySemaphore(vk->device, (VkSemaphore)g->handle, nullptr);
        break;
    case D3D_GARBAGE_SHARED_SEMAPHORE:
        device->shared.adapter->lpVtbl->ReleaseSemaphore(device->shared.adapter, device->shared.vk,
                                                         (void *)(UINT_PTR)g->handle);
        break;
    }
}

static void defer(D3dDevice *device, const D3dGarbage *g)
{
    if (g->serial <= device->completed) {
        D3dGarbage copy = *g;
        destroy(device, &copy);
        return;
    }
    AcquireSRWLockExclusive(&device->garbage_lock);
    if (device->garbage_count == device->garbage_capacity) {
        UINT capacity = device->garbage_capacity ? device->garbage_capacity * 2 : 256;
        D3dGarbage *list = device->garbage
                               ? HeapReAlloc(GetProcessHeap(), 0, device->garbage, capacity * sizeof(*list))
                               : HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(*list));
        if (!list) {
            ReleaseSRWLockExclusive(&device->garbage_lock);
            /* leak rather than free something still in use. */
            return;
        }
        device->garbage = list;
        device->garbage_capacity = capacity;
    }
    device->garbage[device->garbage_count++] = *g;
    ReleaseSRWLockExclusive(&device->garbage_lock);
}

void D3dDefer(D3dDevice *device, UINT64 serial, D3dGarbageType type, UINT64 handle)
{
    if (!handle)
        return;
    D3dGarbage g = {serial, type, handle};
    if (type == D3D_GARBAGE_HEAP) {
        g.heap_kind = (UINT)(handle >> 32);
        g.handle = (UINT)handle;
    }
    defer(device, &g);
}

void D3dDeferFree(D3dDevice *device, UINT64 serial, D3dAllocation *alloc)
{
    if (!alloc->block && !alloc->memory)
        return;
    D3dGarbage g = {serial, D3D_GARBAGE_MEMORY};
    g.alloc = *alloc;
    memset(alloc, 0, sizeof(*alloc));
    defer(device, &g);
}

void D3dCollectGarbage(D3dDevice *device)
{
    AcquireSRWLockExclusive(&device->garbage_lock);
    UINT64 completed = device->completed;
    UINT kept = 0;
    for (UINT i = 0; i < device->garbage_count; i++) {
        if (device->garbage[i].serial <= completed)
            destroy(device, &device->garbage[i]);
        else
            device->garbage[kept++] = device->garbage[i];
    }
    device->garbage_count = kept;
    ReleaseSRWLockExclusive(&device->garbage_lock);
    D3dMemorySweep(device, FALSE);
}

void D3dHeapDestroy(D3dDevice *device)
{
    D3dVk *vk = &device->vk;
    for (UINT i = 0; i < 2; i++)
        if (device->null_texel_views[i])
            vk->vkDestroyBufferView(vk->device, device->null_texel_views[i], nullptr);
    if (device->null_image_view)
        vk->vkDestroyImageView(vk->device, device->null_image_view, nullptr);
    if (device->null_image)
        vk->vkDestroyImage(vk->device, device->null_image, nullptr);
    for (UINT i = 0; i < D3D_HEAP_KINDS; i++) {
        HeapFree(GetProcessHeap(), 0, device->heap.freed[i].index);
        HeapFree(GetProcessHeap(), 0, device->heap.freed[i].serial);
    }
    HeapFree(GetProcessHeap(), 0, device->cbv);
    HeapFree(GetProcessHeap(), 0, device->garbage);
}
