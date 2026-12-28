/*
 * command allocators and lists. an allocator is a vulkan command pool, and a list records into one of its command
 * buffers, which mime's vulkan-1 writes to guest memory and sends at Close. rendering begins at the first draw
 * after the targets change and ends before anything that may not run inside it. root arguments are push constants,
 * pushed for the bind point that draws or dispatches. the heaps are descriptor buffers.
 */
#include "d3d12_private.h"

/* ------------------------------------------------------------------ allocators */

static D12CommandAllocator *allocator_impl(ID3D12CommandAllocator *iface)
{
    return CONTAINING_RECORD(iface, D12CommandAllocator, iface);
}

D12CommandAllocator *D12AllocatorFrom(ID3D12CommandAllocator *iface) { return iface ? allocator_impl(iface) : nullptr; }

static HRESULT STDMETHODCALLTYPE allocator_query(ID3D12CommandAllocator *iface, REFIID riid, void **out)
{
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_ID3D12Object) ||
        IsEqualGUID(riid, &IID_ID3D12DeviceChild) || IsEqualGUID(riid, &IID_ID3D12Pageable) ||
        IsEqualGUID(riid, &IID_ID3D12CommandAllocator)) {
        iface->lpVtbl->AddRef(iface);
        *out = iface;
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE allocator_add_ref(ID3D12CommandAllocator *iface)
{
    return InterlockedIncrement(&allocator_impl(iface)->child.refs);
}

/* ------------------------------------------------------------------ scratch memory */

BOOL D12ScratchAlloc(D12CommandAllocator *allocator, UINT64 size, UINT64 alignment, UINT type_bits,
                     VkDeviceAddress *address)
{
    D12Device *device = allocator->child.device;
    D12Vk *vk = &device->vk;
    alignment = alignment ? alignment : 1;
    for (D12Scratch *b = allocator->scratch; b; b = b->next) {
        UINT64 rem = (b->address + b->used) % alignment;
        UINT64 at = b->used + (rem ? alignment - rem : 0);
        if ((type_bits & (1u << b->type)) && at + size <= b->size) {
            b->used = at + size;
            *address = b->address + at;
            return TRUE;
        }
    }
    D12Scratch *b = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*b));
    if (!b)
        return FALSE;
    b->size = D12_MAX(size + alignment, (UINT64)1 << 20);
    /* used for generated command preprocessing, indirect arguments shaders write, and clear sources. */
    VkBufferUsageFlags2CreateInfoKHR usage = {VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO_KHR};
    usage.usage = VK_BUFFER_USAGE_2_PREPROCESS_BUFFER_BIT_EXT | VK_BUFFER_USAGE_2_SHADER_DEVICE_ADDRESS_BIT_KHR |
                  VK_BUFFER_USAGE_2_INDIRECT_BUFFER_BIT_KHR | VK_BUFFER_USAGE_2_STORAGE_BUFFER_BIT_KHR |
                  VK_BUFFER_USAGE_2_TRANSFER_SRC_BIT_KHR | VK_BUFFER_USAGE_2_TRANSFER_DST_BIT_KHR;
    VkBufferCreateInfo info = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, device->has_dgc ? &usage : nullptr};
    info.usage = device->has_dgc ? 0
                                 : VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                       VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    info.size = b->size;
    VkMemoryRequirements req;
    int type = -1;
    if (vk->vkCreateBuffer(vk->device, &info, nullptr, &b->buffer) == VK_SUCCESS) {
        vk->vkGetBufferMemoryRequirements(vk->device, b->buffer, &req);
        for (UINT i = 0; i < device->memory.memoryTypeCount; i++) {
            BOOL local = (device->memory.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0;
            if ((req.memoryTypeBits & type_bits & (1u << i)) && (type < 0 || local))
                type = (int)i;
            if (type == (int)i && local)
                break;
        }
    }
    VkMemoryAllocateFlagsInfo flags = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo alloc = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &flags};
    alloc.allocationSize = type >= 0 ? req.size : 0;
    alloc.memoryTypeIndex = (UINT)type;
    VkResult r = type >= 0 ? vk->vkAllocateMemory(vk->device, &alloc, nullptr, &b->memory) : VK_ERROR_OUT_OF_DEVICE_MEMORY;
    /* with video memory full, system memory: the gpu reads it slower, but the commands still run. */
    for (UINT i = 0; r != VK_SUCCESS && type >= 0 && i < device->memory.memoryTypeCount; i++)
        if ((req.memoryTypeBits & type_bits & (1u << i)) &&
            !(device->memory.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            alloc.memoryTypeIndex = i;
            if ((r = vk->vkAllocateMemory(vk->device, &alloc, nullptr, &b->memory)) == VK_SUCCESS)
                type = (int)i;
        }
    if (r != VK_SUCCESS) {
        if (b->buffer)
            vk->vkDestroyBuffer(vk->device, b->buffer, nullptr);
        HeapFree(GetProcessHeap(), 0, b);
        return FALSE;
    }
    vk->vkBindBufferMemory(vk->device, b->buffer, b->memory, 0);
    VkBufferDeviceAddressInfo where = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    where.buffer = b->buffer;
    b->address = vk->vkGetBufferDeviceAddress(vk->device, &where);
    b->type = (UINT)type;
    b->next = allocator->scratch;
    allocator->scratch = b;
    UINT64 at = (alignment - b->address % alignment) % alignment;
    b->used = at + size;
    *address = b->address + at;
    return TRUE;
}

BOOL D12QueryAlloc(D12CommandAllocator *allocator, VkQueryType type, UINT count, VkQueryPool *pool, UINT *first)
{
    D12Vk *vk = &allocator->child.device->vk;
    for (D12QueryBlock *q = allocator->queries; q; q = q->next)
        if (q->type == type && q->used + count <= 256) {
            *pool = q->pool;
            *first = q->used;
            q->used += count;
            return TRUE;
        }
    if (count > 256)
        return FALSE;
    D12QueryBlock *q = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*q));
    if (!q)
        return FALSE;
    VkQueryPoolCreateInfo info = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType = type;
    info.queryCount = 256;
    if (vk->vkCreateQueryPool(vk->device, &info, nullptr, &q->pool) != VK_SUCCESS) {
        HeapFree(GetProcessHeap(), 0, q);
        return FALSE;
    }
    q->type = type;
    q->used = count;
    q->next = allocator->queries;
    allocator->queries = q;
    *pool = q->pool;
    *first = 0;
    return TRUE;
}

static void scratch_free(D12CommandAllocator *allocator)
{
    D12Vk *vk = &allocator->child.device->vk;
    while (allocator->scratch) {
        D12Scratch *b = allocator->scratch;
        allocator->scratch = b->next;
        vk->vkDestroyBuffer(vk->device, b->buffer, nullptr);
        vk->vkFreeMemory(vk->device, b->memory, nullptr);
        HeapFree(GetProcessHeap(), 0, b);
    }
    while (allocator->queries) {
        D12QueryBlock *q = allocator->queries;
        allocator->queries = q->next;
        vk->vkDestroyQueryPool(vk->device, q->pool, nullptr);
        HeapFree(GetProcessHeap(), 0, q);
    }
}

static ULONG STDMETHODCALLTYPE allocator_release(ID3D12CommandAllocator *iface)
{
    D12CommandAllocator *allocator = allocator_impl(iface);
    ULONG refs = InterlockedDecrement(&allocator->child.refs);
    if (!refs) {
        D12Device *device = allocator->child.device;
        scratch_free(allocator);
        device->vk.vkDestroyCommandPool(device->vk.device, allocator->pool, nullptr);
        HeapFree(GetProcessHeap(), 0, allocator->buffers);
        D12ChildRelease(&allocator->child);
        HeapFree(GetProcessHeap(), 0, allocator);
    }
    return refs;
}

static HRESULT STDMETHODCALLTYPE allocator_get_private_data(ID3D12CommandAllocator *iface, REFGUID guid, UINT *size,
                                                            void *data)
{
    return MimePrivateGet(&allocator_impl(iface)->child.data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE allocator_set_private_data(ID3D12CommandAllocator *iface, REFGUID guid, UINT size,
                                                            const void *data)
{
    return MimePrivateSet(&allocator_impl(iface)->child.data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE allocator_set_private_data_interface(ID3D12CommandAllocator *iface, REFGUID guid,
                                                                      const IUnknown *data)
{
    return MimePrivateSetInterface(&allocator_impl(iface)->child.data, guid, data);
}

static HRESULT STDMETHODCALLTYPE allocator_set_name(ID3D12CommandAllocator *iface, LPCWSTR name) { return S_OK; }

static HRESULT STDMETHODCALLTYPE allocator_get_device(ID3D12CommandAllocator *iface, REFIID riid, void **device)
{
    return D12ChildGetDevice(&allocator_impl(iface)->child, riid, device);
}

/* the program must have waited for the gpu to finish every list the allocator recorded. */
static HRESULT STDMETHODCALLTYPE allocator_reset(ID3D12CommandAllocator *iface)
{
    D12CommandAllocator *allocator = allocator_impl(iface);
    D12Device *device = allocator->child.device;
    if (allocator->recording)
        return E_FAIL;
    device->vk.vkResetCommandPool(device->vk.device, allocator->pool, 0);
    allocator->used = 0;
    for (D12Scratch *b = allocator->scratch; b; b = b->next)
        b->used = 0;
    for (D12QueryBlock *q = allocator->queries; q; q = q->next)
        q->used = 0;
    return S_OK;
}

static const struct ID3D12CommandAllocatorVtbl g_allocator_vtbl = {
    allocator_query,
    allocator_add_ref,
    allocator_release,
    allocator_get_private_data,
    allocator_set_private_data,
    allocator_set_private_data_interface,
    allocator_set_name,
    allocator_get_device,
    allocator_reset,
};

HRESULT D12CreateCommandAllocator(D12Device *device, D3D12_COMMAND_LIST_TYPE type, D12CommandAllocator **out)
{
    if (type != D3D12_COMMAND_LIST_TYPE_DIRECT && type != D3D12_COMMAND_LIST_TYPE_BUNDLE &&
        type != D3D12_COMMAND_LIST_TYPE_COMPUTE && type != D3D12_COMMAND_LIST_TYPE_COPY)
        return E_INVALIDARG;
    D12CommandAllocator *allocator = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*allocator));
    if (!allocator)
        return E_OUTOFMEMORY;
    allocator->iface.lpVtbl = &g_allocator_vtbl;
    allocator->type = type;
    VkCommandPoolCreateInfo info = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    info.queueFamilyIndex = device->family;
    if (device->vk.vkCreateCommandPool(device->vk.device, &info, nullptr, &allocator->pool) != VK_SUCCESS) {
        HeapFree(GetProcessHeap(), 0, allocator);
        return E_OUTOFMEMORY;
    }
    allocator->child.refs = 1;
    D12ChildInit(&allocator->child, device);
    *out = allocator;
    return S_OK;
}

/* returns a command buffer not yet recorded since the last reset. */
static VkCommandBuffer allocator_take(D12CommandAllocator *allocator)
{
    D12Device *device = allocator->child.device;
    if (allocator->used == allocator->count) {
        if (allocator->count == allocator->capacity) {
            UINT capacity = allocator->capacity ? allocator->capacity * 2 : 4;
            VkCommandBuffer *list = allocator->buffers
                                        ? HeapReAlloc(GetProcessHeap(), 0, allocator->buffers, capacity * sizeof(*list))
                                        : HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(*list));
            if (!list)
                return VK_NULL_HANDLE;
            allocator->buffers = list;
            allocator->capacity = capacity;
        }
        VkCommandBufferAllocateInfo info = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool = allocator->pool;
        info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        info.commandBufferCount = 1;
        if (device->vk.vkAllocateCommandBuffers(device->vk.device, &info, &allocator->buffers[allocator->count]) !=
            VK_SUCCESS)
            return VK_NULL_HANDLE;
        allocator->count++;
    }
    return allocator->buffers[allocator->used++];
}

/* ------------------------------------------------------------------ the list */

static D12CommandList *impl(ID3D12GraphicsCommandList10 *iface) { return CONTAINING_RECORD(iface, D12CommandList, iface); }

D12CommandList *D12CommandListFrom(ID3D12CommandList *iface)
{
    return iface ? CONTAINING_RECORD(iface, D12CommandList, iface) : nullptr;
}

/* NULL while the list is open or failed. */
VkCommandBuffer D12CommandListBuffer(ID3D12CommandList *iface)
{
    D12CommandList *list = D12CommandListFrom(iface);
    return list->open || FAILED(list->error) ? VK_NULL_HANDLE : list->cmd;
}

BOOL D12CommandListNeedsBoundary(ID3D12CommandList *iface)
{
    D12CommandList *list = D12CommandListFrom(iface);
    return list && list->copied;
}

static D12Vk *vk_of(D12CommandList *list) { return &list->child.device->vk; }

static void end_stream_output(D12CommandList *list);

static void end_rendering(D12CommandList *list)
{
    if (!list->rendering)
        return;
    if (list->so_active)
        end_stream_output(list);
    vk_of(list)->vkCmdEndRendering(list->cmd);
    list->rendering = FALSE;
}

static void flush_pending_clears(D12CommandList *list);

static void flush_barriers_only(D12CommandList *list)
{
    if (!list->has_pending_mem && !list->pending_img_count)
        return;
    end_rendering(list);
    VkDependencyInfo dep = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    if (list->has_pending_mem) {
        dep.memoryBarrierCount = 1;
        dep.pMemoryBarriers = &list->pending_mem;
    }
    if (list->pending_img_count) {
        dep.imageMemoryBarrierCount = list->pending_img_count;
        dep.pImageMemoryBarriers = list->pending_img;
    }
    vk_of(list)->vkCmdPipelineBarrier2(list->cmd, &dep);
    if (list->pending_img_count ||
        (list->has_pending_mem &&
         ((list->pending_mem.srcStageMask & list->pending_mem.dstStageMask & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) ||
          ((list->pending_mem.srcStageMask & VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT) &&
           (list->pending_mem.dstStageMask & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) &&
           (list->pending_mem.srcAccessMask & VK_ACCESS_2_TRANSFER_WRITE_BIT))))) {
        list->written_count = 0;
    } else if (list->has_pending_mem && list->written_count) {
        BOOL flush_color = (list->pending_mem.srcStageMask & VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT) &&
                           (list->pending_mem.srcAccessMask & VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        BOOL flush_depth = (list->pending_mem.srcStageMask & VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT) &&
                           (list->pending_mem.srcAccessMask & VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
        if (flush_color || flush_depth) {
            UINT kept = 0;
            for (UINT i = 0; i < list->written_count; i++) {
                if ((list->written_depth[i] && flush_depth) || (!list->written_depth[i] && flush_color))
                    continue;
                list->written[kept] = list->written[i];
                list->written_depth[kept] = list->written_depth[i];
                kept++;
            }
            list->written_count = kept;
        }
    }
    if (list->has_pending_mem) {
        VkPipelineStageFlags2 ss = list->pending_mem.srcStageMask, ds = list->pending_mem.dstStageMask;
        VkAccessFlags2 sa = list->pending_mem.srcAccessMask;
        if (list->copy_range_count) {
          VkPipelineStageFlags2 transfers =
            VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT |
            VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
          VkAccessFlags2 writes = VK_ACCESS_2_TRANSFER_WRITE_BIT |
            VK_ACCESS_2_MEMORY_WRITE_BIT;
          if ((ss & transfers) && (ds & transfers) && (sa & writes) &&
              (list->pending_mem.dstAccessMask & writes))
            list->copy_range_count = 0;
        }
        if ((ss & VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT) && (sa & VK_ACCESS_2_TRANSFER_WRITE_BIT) &&
            ((ds & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) ||
             ((ds & VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT) && (ds & VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT))))
            list->copied = FALSE;
        if ((ss & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) ||
            ((ss & VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT) &&
             (sa & (VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT))))
            list->gfx_uav_dirty = FALSE;
        if ((ss & (VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT)) &&
            (ds & (VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT)) &&
            (sa & (VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT)))
            list->cs_uav_needs_gfx = FALSE;
    }
    list->has_pending_mem = FALSE;
    list->pending_mem = (VkMemoryBarrier2){VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    list->pending_img_count = 0;
}

void D12FlushBarriers(D12CommandList *list)
{
    flush_barriers_only(list);
    if (list->pending_clear_count)
        flush_pending_clears(list);
}

static void queue_mem_barrier(D12CommandList *list, VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                              VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access)
{
    if (list->rendering)
        end_rendering(list);
    if (list->pending_clear_count)
        flush_pending_clears(list);
    if (!list->has_pending_mem) {
        list->pending_mem = (VkMemoryBarrier2){VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        list->has_pending_mem = TRUE;
    }
    list->pending_mem.srcStageMask |= src_stage;
    list->pending_mem.srcAccessMask |= src_access;
    list->pending_mem.dstStageMask |= dst_stage;
    list->pending_mem.dstAccessMask |= dst_access;
}

static void queue_img_reinit(D12CommandList *list, const D12Resource *resource, VkImageSubresourceRange range)
{
    if (list->rendering)
        end_rendering(list);
    if (list->pending_clear_count)
        flush_pending_clears(list);
    if (list->pending_img_count == RTL_NUMBER_OF(list->pending_img))
        flush_barriers_only(list);
    VkImageMemoryBarrier2 *b = &list->pending_img[list->pending_img_count++];
    *b = (VkImageMemoryBarrier2){VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b->srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b->dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b->dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b->oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b->newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b->srcQueueFamilyIndex = b->dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b->image = resource->image;
    b->subresourceRange = range;
}

/* a full barrier outside rendering: everything before is written and visible to everything after. */
static void barrier(D12CommandList *list)
{
    queue_mem_barrier(list, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    D12FlushBarriers(list);
}

/*
 * direct3d orders draws and clears to a target, vulkan only within one rendering. so before attachments or a clear
 * write an image an earlier rendering or clear wrote, a barrier goes between them, outside rendering.
 */
static void order_targets(D12CommandList *list, const VkImage *images, const BOOL *is_depth, UINT count)
{
    BOOL again = FALSE;
    for (UINT i = 0; i < count && !again; i++)
        for (UINT k = 0; k < list->written_count && !again; k++)
            again = images[i] && images[i] == list->written[k];
    if (again || list->written_count + count > RTL_NUMBER_OF(list->written)) {
        const VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT |
                                             VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                                             VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT |
                                             VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        const VkAccessFlags2 src_acc = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                                       VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                                       VK_ACCESS_2_TRANSFER_WRITE_BIT;
        queue_mem_barrier(list, stages, src_acc, stages,
                          src_acc | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT |
                              VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT);
        list->written_count = 0;
    }
    D12FlushBarriers(list);
    for (UINT i = 0; i < count; i++)
        if (images[i]) {
            list->written[list->written_count] = images[i];
            list->written_depth[list->written_count] = is_depth ? is_depth[i] : FALSE;
            list->written_count++;
        }
}

static void reset_state(D12CommandList *list)
{
    list->pipeline = nullptr;
    memset(&list->graphics, 0, sizeof(list->graphics));
    memset(&list->compute, 0, sizeof(list->compute));
    list->pushed_compute = -1;
    list->heaps[0] = list->heaps[1] = nullptr;
    list->heaps_dirty = TRUE;
    list->topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    memset(list->vb, 0, sizeof(list->vb));
    list->vb_dirty = ~0u;
    memset(&list->ib, 0, sizeof(list->ib));
    list->ib_dirty = FALSE;
    list->strip_cut = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
    list->dyn_topo_valid = FALSE;
    list->dyn_patch_points = 0;
    memset(list->addr_cache, 0, sizeof(list->addr_cache));
    list->addr_cache_gen = __atomic_load_n(&list->child.device->address_gen, __ATOMIC_ACQUIRE);
    list->addr_cache_next = 0;
    list->viewport_count = list->scissor_count = 0;
    list->vp_dirty = list->sc_dirty = TRUE;
    for (UINT i = 0; i < 4; i++)
        list->blend_factor[i] = 0;
    list->stencil_ref[0] = list->stencil_ref[1] = 0;
    list->depth_bounds[0] = 0;
    list->depth_bounds[1] = 1;
    list->depth_bias_set = FALSE;
    list->rtv_count = 0;
    list->has_dsv = FALSE;
    list->rendering = FALSE;
    list->pass_active = FALSE;
    list->pass_count = 0;
    list->pending_clear_count = 0;
    list->targets_dirty = TRUE;
    list->state_dirty = TRUE;
    list->dyn_valid = FALSE;
    list->gfx_uav_dirty = list->type == D3D12_COMMAND_LIST_TYPE_DIRECT;
    list->cs_uav_needs_gfx = FALSE;
    list->q_window_count = 0;
    list->shading_rate = D3D12_SHADING_RATE_1X1;
    list->rate_combiners[0] = list->rate_combiners[1] = D3D12_SHADING_RATE_COMBINER_PASSTHROUGH;
    list->rate_image = nullptr;
    list->rate_dirty = TRUE;
    list->bound_graphics = nullptr;
    list->bound_cs = VK_NULL_HANDLE;
    list->rt_state = nullptr;
    list->bound_rt = VK_NULL_HANDLE;
    memset(list->so, 0, sizeof(list->so));
    list->so_active = FALSE;
    list->predicated = FALSE;
}

static void set_pipeline(D12CommandList *list, D12PipelineState *state)
{
    list->pipeline = state;
    if (!state)
        return;
    if (!state->compute) {
        list->state_dirty = TRUE;
        list->vertex_input_dirty = TRUE;
    }
}

/* ------------------------------------------------------------------ root arguments and heaps */

static D12RootState *root_state(D12CommandList *list, BOOL compute) { return compute ? &list->compute : &list->graphics; }

static void set_root_signature(D12CommandList *list, BOOL compute, ID3D12RootSignature *iface)
{
    D12RootState *s = root_state(list, compute);
    D12RootSignature *root = D12RootSignatureFrom(iface);
    if (s->root == root)
        return;
    s->root = root;
    memset(s->push, 0, sizeof(s->push));
    s->push_lo = s->push_hi = 0;
    s->push_dirty = TRUE;
    s->sets_dirty = TRUE;
    if (list->pushed_compute == compute)
        list->pushed_compute = -1;
}

static void set_root_words(D12CommandList *list, BOOL compute, UINT index, UINT offset, UINT count, const void *data)
{
    D12RootState *s = root_state(list, compute);
    if (!s->root || index >= s->root->param_count || !count)
        return;
    UINT at = s->root->params[index].push_offset / 4 + offset;
    if (at + count > 64)
        return;
    if (count == 1) {
        UINT w;
        memcpy(&w, data, 4);
        if (s->push[at] == w)
            return;
        s->push[at] = w;
    } else if (count == 2) {
        UINT64 q, old;
        memcpy(&q, data, 8);
        memcpy(&old, &s->push[at], 8);
        if (old == q)
            return;
        memcpy(&s->push[at], &q, 8);
    } else {
        const UINT *src = (const UINT *)data;
        UINT *dst = &s->push[at];
        UINT first = count, last = 0;
        for (UINT i = 0; i < count; i++) {
            UINT w;
            memcpy(&w, &src[i], 4);
            if (dst[i] != w) {
                dst[i] = w;
                if (first == count)
                    first = i;
                last = i + 1;
            }
        }
        if (first == count)
            return;
        at += first;
        count = last - first;
    }
    if (s->push_hi <= s->push_lo) {
        s->push_lo = at;
        s->push_hi = at + count;
    } else {
        s->push_lo = D12_MIN(s->push_lo, at);
        s->push_hi = D12_MAX(s->push_hi, at + count);
    }
    s->push_dirty = TRUE;
}

static void set_root_table(D12CommandList *list, BOOL compute, UINT index, D3D12_GPU_DESCRIPTOR_HANDLE base)
{
    UINT word = (UINT)((base.ptr & (((UINT64)1 << D12_HANDLE_SHIFT) - 1)) >> D12_INCREMENT_SHIFT);
    set_root_words(list, compute, index, 0, 1, &word);
}

static void set_root_address(D12CommandList *list, BOOL compute, UINT index, D3D12_GPU_VIRTUAL_ADDRESS address)
{
    set_root_words(list, compute, index, 0, 2, &address);
}

static void set_offsets(D12CommandList *list, VkPipelineBindPoint point, D12RootSignature *root);

/* binds the heaps' descriptor buffers, then points the bind point's sets at them per its root signature. */
static void bind_sets(D12CommandList *list, BOOL compute)
{
    D12Device *device = list->child.device;
    D12Vk *vk = &device->vk;
    D12RootState *s = root_state(list, compute);
    if (list->heaps_dirty) {
        D12DescriptorHeap *resources = list->heaps[0] ? list->heaps[0] : device->dummy_heaps[0];
        D12DescriptorHeap *samplers = list->heaps[1] ? list->heaps[1] : device->dummy_heaps[1];
        VkDescriptorBufferBindingInfoEXT infos[2] = {{VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT},
                                                     {VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT}};
        infos[0].address = resources->address;
        infos[0].usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                         VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        infos[1].address = samplers->address;
        infos[1].usage = VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        vk->vkCmdBindDescriptorBuffersEXT(list->cmd, 2, infos);
        list->heaps_dirty = FALSE;
        list->graphics.sets_dirty = list->compute.sets_dirty = TRUE;
    }
    if (!s->sets_dirty || !s->root)
        return;
    set_offsets(list, compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS, s->root);
    s->sets_dirty = FALSE;
}

static void set_offsets(D12CommandList *list, VkPipelineBindPoint point, D12RootSignature *root)
{
    D12Device *device = list->child.device;
    D12Vk *vk = &device->vk;
    UINT32 indices[2] = {0, 1};
    VkDeviceSize offsets[2] = {device->record_offset, 0};
    vk->vkCmdSetDescriptorBufferOffsetsEXT(list->cmd, point, root->layout, 0, 2, indices, offsets);
    if (root->static_layout)
        vk->vkCmdBindDescriptorBufferEmbeddedSamplersEXT(list->cmd, point, root->layout, 2);
    if (device->atomic_layout) {
        D12DescriptorHeap *resources = list->heaps[0] ? list->heaps[0] : device->dummy_heaps[0];
        UINT32 record_indices[2] = {0, 0};
        VkDeviceSize record_offsets[2] = {0, resources->atomic_offset};
        vk->vkCmdSetDescriptorBufferOffsetsEXT(list->cmd, point, root->layout, 3, 2, record_indices, record_offsets);
    } else {
        UINT32 record_index = 0;
        VkDeviceSize record_offset = 0;
        vk->vkCmdSetDescriptorBufferOffsetsEXT(list->cmd, point, root->layout, 3, 1, &record_index, &record_offset);
    }
}

/* push constants hold the root arguments of one bind point at a time: the one about to run. */
static void push_root(D12CommandList *list, BOOL compute)
{
    D12RootState *s = root_state(list, compute);
    if (!s->root || !s->root->push_size || (list->pushed_compute == compute && !s->push_dirty))
        return;
    /* push everything if the other bind point pushed last, otherwise only the changed words. */
    UINT lo = 0, hi = s->root->push_size;
    if (list->pushed_compute == compute && s->push_hi > s->push_lo) {
        lo = s->push_lo * 4;
        hi = D12_MIN(s->push_hi * 4, s->root->push_size);
    }
    if (hi > lo)
        vk_of(list)->vkCmdPushConstants(list->cmd, s->root->layout, VK_SHADER_STAGE_ALL, lo, hi - lo,
                                        (const BYTE *)s->push + lo);
    list->pushed_compute = compute;
    s->push_dirty = FALSE;
    s->push_lo = s->push_hi = 0;
}

/* ------------------------------------------------------------------ fixed function state */

static VkPrimitiveTopology topology(D3D_PRIMITIVE_TOPOLOGY t)
{
    switch (t) {
    case D3D_PRIMITIVE_TOPOLOGY_POINTLIST:
        return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case D3D_PRIMITIVE_TOPOLOGY_LINELIST:
        return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP:
        return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case D3D_PRIMITIVE_TOPOLOGY_TRIANGLEFAN:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    case D3D_PRIMITIVE_TOPOLOGY_LINELIST_ADJ:
        return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
    case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ:
        return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
    case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
    case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
    default:
        if (t >= D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST && t <= D3D_PRIMITIVE_TOPOLOGY_32_CONTROL_POINT_PATCHLIST)
            return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

static VkExtent2D render_area(D12CommandList *list, UINT *layers)
{
    VkExtent2D area = {~0u, ~0u};
    UINT l = ~0u;
    for (UINT i = 0; i < list->rtv_count; i++)
        if (list->rtv[i].view) {
            area.width = D12_MIN(area.width, list->rtv[i].extent.width);
            area.height = D12_MIN(area.height, list->rtv[i].extent.height);
            l = D12_MIN(l, list->rtv[i].range.layerCount);
        }
    if (list->has_dsv) {
        area.width = D12_MIN(area.width, list->dsv.extent.width);
        area.height = D12_MIN(area.height, list->dsv.extent.height);
        l = D12_MIN(l, list->dsv.range.layerCount);
    }
    if (area.width == ~0u) {
        area.width = list->viewport_count ? (UINT)D12_MAX(list->viewports[0].x + list->viewports[0].width, 1.0f) : 1;
        area.height = list->viewport_count ? (UINT)D12_MAX(list->viewports[0].y, 1.0f) : 1;
        l = 1;
    }
    *layers = l;
    return area;
}

static void emit_viewports(D12CommandList *list, BOOL force)
{
    D12Vk *vk = vk_of(list);
    UINT count = D12_MAX(list->viewport_count, 1u);
    if (force || list->vp_dirty) {
        VkViewport viewports[D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
        for (UINT i = 0; i < count; i++)
            viewports[i] = i < list->viewport_count ? list->viewports[i] : (VkViewport){0, 1, 1, -1, 0, 1};
        vk->vkCmdSetViewportWithCount(list->cmd, count, viewports);
        list->vp_dirty = FALSE;
    }
    if (force || list->sc_dirty) {
        VkRect2D scissors[D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
        for (UINT i = 0; i < count; i++)
            /* direct3d 12 has no scissor enable: unset rectangles clip everything. */
            scissors[i] = i < list->scissor_count ? list->scissors[i] : (VkRect2D){{0, 0}, {0, 0}};
        vk->vkCmdSetScissorWithCount(list->cmd, count, scissors);
        list->sc_dirty = FALSE;
    }
}

static VkStencilOp cmd_stencil_op(D3D12_STENCIL_OP op)
{
    static const VkStencilOp OPS[] = {VK_STENCIL_OP_KEEP,
                                      VK_STENCIL_OP_KEEP,
                                      VK_STENCIL_OP_ZERO,
                                      VK_STENCIL_OP_REPLACE,
                                      VK_STENCIL_OP_INCREMENT_AND_CLAMP,
                                      VK_STENCIL_OP_DECREMENT_AND_CLAMP,
                                      VK_STENCIL_OP_INVERT,
                                      VK_STENCIL_OP_INCREMENT_AND_WRAP,
                                      VK_STENCIL_OP_DECREMENT_AND_WRAP};
    return (UINT)op < RTL_NUMBER_OF(OPS) ? OPS[op] : VK_STENCIL_OP_KEEP;
}

static VkCompareOp cmd_compare_op(D3D12_COMPARISON_FUNC f)
{
    return f >= D3D12_COMPARISON_FUNC_NEVER && f <= D3D12_COMPARISON_FUNC_ALWAYS ? (VkCompareOp)(f - 1)
                                                                                 : VK_COMPARE_OP_ALWAYS;
}

/* the dynamic parts of the graphics state: depth bias, and depth and stencil tests as the targets allow. */
static void emit_state(D12CommandList *list)
{
    D12Device *device = list->child.device;
    D12Vk *vk = &device->vk;
    D12PipelineState *p = list->pipeline;
    VkCommandBuffer cmd = list->cmd;
    BOOL first = !list->dyn_valid;

    const D3D12_RASTERIZER_DESC2 *rs = &p->rasterizer;
    static const VkCullModeFlags CULL[] = {VK_CULL_MODE_NONE, VK_CULL_MODE_NONE, VK_CULL_MODE_FRONT_BIT,
                                           VK_CULL_MODE_BACK_BIT};
    VkCullModeFlags cull = CULL[rs->CullMode & 3];
    if (first || list->dyn_cull != cull) {
        vk->vkCmdSetCullMode(cmd, cull);
        list->dyn_cull = cull;
    }
    VkFrontFace front = rs->FrontCounterClockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    if (first || list->dyn_front != front) {
        vk->vkCmdSetFrontFace(cmd, front);
        list->dyn_front = front;
    }
    VkBool32 discard = p->stream_output && p->rasterized_stream == D3D12_SO_NO_RASTERIZED_STREAM;
    if (first || list->dyn_discard != discard) {
        vk->vkCmdSetRasterizerDiscardEnable(cmd, discard);
        list->dyn_discard = discard;
    }
    FLOAT bias = list->depth_bias_set ? list->depth_bias[0] : rs->DepthBias;
    FLOAT clamp = list->depth_bias_set ? list->depth_bias[1] : rs->DepthBiasClamp;
    FLOAT slope = list->depth_bias_set ? list->depth_bias[2] : rs->SlopeScaledDepthBias;
    VkBool32 bias_en = bias != 0 || slope != 0;
    if (first || list->dyn_bias_enable != bias_en) {
        vk->vkCmdSetDepthBiasEnable(cmd, bias_en);
        list->dyn_bias_enable = bias_en;
    }
    if (first || list->dyn_bias[0] != bias || list->dyn_bias[1] != clamp || list->dyn_bias[2] != slope) {
        vk->vkCmdSetDepthBias(cmd, bias, clamp, slope);
        list->dyn_bias[0] = bias;
        list->dyn_bias[1] = clamp;
        list->dyn_bias[2] = slope;
    }

    const D3D12_DEPTH_STENCIL_DESC2 *ds = &p->depth_stencil;
    BOOL has_depth = list->has_dsv && (list->dsv.range.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) && p->depth_format;
    BOOL has_stencil = list->has_dsv && (list->dsv.range.aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT) && p->stencil_format;
    VkBool32 dtest = ds->DepthEnable && has_depth;
    if (first || list->dyn_depth_test != dtest) {
        vk->vkCmdSetDepthTestEnable(cmd, dtest);
        list->dyn_depth_test = dtest;
    }
    VkBool32 dwrite = ds->DepthEnable && ds->DepthWriteMask == D3D12_DEPTH_WRITE_MASK_ALL && has_depth &&
                      !list->dsv.read_only_depth;
    if (first || list->dyn_depth_write != dwrite) {
        vk->vkCmdSetDepthWriteEnable(cmd, dwrite);
        list->dyn_depth_write = dwrite;
    }
    VkCompareOp dcmp = cmd_compare_op(ds->DepthFunc);
    if (first || list->dyn_depth_cmp != dcmp) {
        vk->vkCmdSetDepthCompareOp(cmd, dcmp);
        list->dyn_depth_cmp = dcmp;
    }
    VkBool32 stest = ds->StencilEnable && has_stencil;
    if (first || list->dyn_stencil_test != stest) {
        vk->vkCmdSetStencilTestEnable(cmd, stest);
        list->dyn_stencil_test = stest;
    }
    VkStencilOp sff = cmd_stencil_op(ds->FrontFace.StencilFailOp);
    VkStencilOp sfp = cmd_stencil_op(ds->FrontFace.StencilPassOp);
    VkStencilOp sfd = cmd_stencil_op(ds->FrontFace.StencilDepthFailOp);
    VkCompareOp sfc = cmd_compare_op(ds->FrontFace.StencilFunc);
    VkStencilOp sbf = cmd_stencil_op(ds->BackFace.StencilFailOp);
    VkStencilOp sbp = cmd_stencil_op(ds->BackFace.StencilPassOp);
    VkStencilOp sbd = cmd_stencil_op(ds->BackFace.StencilDepthFailOp);
    VkCompareOp sbc = cmd_compare_op(ds->BackFace.StencilFunc);
    BOOL sf_dirty = first || list->dyn_sf_fail != sff || list->dyn_sf_pass != sfp || list->dyn_sf_dfail != sfd ||
                    list->dyn_sf_cmp != sfc;
    BOOL sb_dirty = first || list->dyn_sb_fail != sbf || list->dyn_sb_pass != sbp || list->dyn_sb_dfail != sbd ||
                    list->dyn_sb_cmp != sbc;
    if (sf_dirty && sb_dirty && sff == sbf && sfp == sbp && sfd == sbd && sfc == sbc) {
        vk->vkCmdSetStencilOp(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, sff, sfp, sfd, sfc);
        list->dyn_sf_fail = list->dyn_sb_fail = sff;
        list->dyn_sf_pass = list->dyn_sb_pass = sfp;
        list->dyn_sf_dfail = list->dyn_sb_dfail = sfd;
        list->dyn_sf_cmp = list->dyn_sb_cmp = sfc;
    } else {
        if (sf_dirty) {
            vk->vkCmdSetStencilOp(cmd, VK_STENCIL_FACE_FRONT_BIT, sff, sfp, sfd, sfc);
            list->dyn_sf_fail = sff;
            list->dyn_sf_pass = sfp;
            list->dyn_sf_dfail = sfd;
            list->dyn_sf_cmp = sfc;
        }
        if (sb_dirty) {
            vk->vkCmdSetStencilOp(cmd, VK_STENCIL_FACE_BACK_BIT, sbf, sbp, sbd, sbc);
            list->dyn_sb_fail = sbf;
            list->dyn_sb_pass = sbp;
            list->dyn_sb_dfail = sbd;
            list->dyn_sb_cmp = sbc;
        }
    }
    UINT sf_rmask = ds->FrontFace.StencilReadMask;
    UINT sb_rmask = ds->BackFace.StencilReadMask;
    BOOL sfr_dirty = first || list->dyn_sf_rmask != sf_rmask;
    BOOL sbr_dirty = first || list->dyn_sb_rmask != sb_rmask;
    if (sfr_dirty && sbr_dirty && sf_rmask == sb_rmask) {
        vk->vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, sf_rmask);
        list->dyn_sf_rmask = list->dyn_sb_rmask = sf_rmask;
    } else {
        if (sfr_dirty) {
            vk->vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_FRONT_BIT, sf_rmask);
            list->dyn_sf_rmask = sf_rmask;
        }
        if (sbr_dirty) {
            vk->vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_BACK_BIT, sb_rmask);
            list->dyn_sb_rmask = sb_rmask;
        }
    }
    UINT sf_wmask = list->dsv.read_only_stencil ? 0 : ds->FrontFace.StencilWriteMask;
    UINT sb_wmask = list->dsv.read_only_stencil ? 0 : ds->BackFace.StencilWriteMask;
    BOOL sfw_dirty = first || list->dyn_sf_wmask != sf_wmask;
    BOOL sbw_dirty = first || list->dyn_sb_wmask != sb_wmask;
    if (sfw_dirty && sbw_dirty && sf_wmask == sb_wmask) {
        vk->vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, sf_wmask);
        list->dyn_sf_wmask = list->dyn_sb_wmask = sf_wmask;
    } else {
        if (sfw_dirty) {
            vk->vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_FRONT_BIT, sf_wmask);
            list->dyn_sf_wmask = sf_wmask;
        }
        if (sbw_dirty) {
            vk->vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_BACK_BIT, sb_wmask);
            list->dyn_sb_wmask = sb_wmask;
        }
    }
    UINT sf_ref = list->stencil_ref[0] & 0xFF;
    UINT sb_ref = list->stencil_ref[1] & 0xFF;
    BOOL sfref_dirty = first || list->dyn_sf_ref != sf_ref;
    BOOL sbref_dirty = first || list->dyn_sb_ref != sb_ref;
    if (sfref_dirty && sbref_dirty && sf_ref == sb_ref) {
        vk->vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, sf_ref);
        list->dyn_sf_ref = list->dyn_sb_ref = sf_ref;
    } else {
        if (sfref_dirty) {
            vk->vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_BIT, sf_ref);
            list->dyn_sf_ref = sf_ref;
        }
        if (sbref_dirty) {
            vk->vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_BACK_BIT, sb_ref);
            list->dyn_sb_ref = sb_ref;
        }
    }
    if (first || memcmp(list->dyn_blend, list->blend_factor, sizeof(list->dyn_blend)) != 0) {
        vk->vkCmdSetBlendConstants(cmd, list->blend_factor);
        memcpy(list->dyn_blend, list->blend_factor, sizeof(list->dyn_blend));
    }
    if (device->has_depth_bounds) {
        VkBool32 db_en = p->depth_bounds ? VK_TRUE : VK_FALSE;
        if (first || list->dyn_depth_bounds_enable != db_en) {
            vk->vkCmdSetDepthBoundsTestEnable(cmd, db_en);
            list->dyn_depth_bounds_enable = db_en;
        }
        if (first || list->dyn_depth_bounds[0] != list->depth_bounds[0] ||
            list->dyn_depth_bounds[1] != list->depth_bounds[1]) {
            vk->vkCmdSetDepthBounds(cmd, list->depth_bounds[0], list->depth_bounds[1]);
            list->dyn_depth_bounds[0] = list->depth_bounds[0];
            list->dyn_depth_bounds[1] = list->depth_bounds[1];
        }
    }
    list->dyn_valid = TRUE;
}

static void emit_topology(D12CommandList *list)
{
    D12Vk *vk = vk_of(list);
    VkPrimitiveTopology t = topology(list->topology);
    BOOL first = !list->dyn_topo_valid;
    if (first || list->dyn_topology != t) {
        vk->vkCmdSetPrimitiveTopology(list->cmd, t);
        list->dyn_topology = t;
    }
    BOOL strip = t == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP || t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP ||
                 t == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY ||
                 t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
    D3D12_INDEX_BUFFER_STRIP_CUT_VALUE cut = list->strip_cut ? list->strip_cut : list->pipeline->strip_cut;
    VkBool32 restart = (strip && cut != D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED) ? VK_TRUE : VK_FALSE;
    if (first || list->dyn_prim_restart != restart) {
        vk->vkCmdSetPrimitiveRestartEnable(list->cmd, restart);
        list->dyn_prim_restart = restart;
    }
    if (list->child.device->has_patch_points && t == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST) {
        UINT pts = list->topology - D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST + 1;
        if (first || list->dyn_patch_points != pts) {
            vk->vkCmdSetPatchControlPointsEXT(list->cmd, pts);
            list->dyn_patch_points = pts;
        }
    }
    list->dyn_topo_valid = TRUE;
}

static BOOL list_address_lookup(D12CommandList *list, D3D12_GPU_VIRTUAL_ADDRESS va, VkBuffer *buffer,
                                VkDeviceSize *offset, UINT64 *available)
{
    D12Device *device = list->child.device;
    LONG gen = __atomic_load_n(&device->address_gen, __ATOMIC_ACQUIRE);
    if (__builtin_expect(gen != list->addr_cache_gen, 0)) {
        memset(list->addr_cache, 0, sizeof(list->addr_cache));
        list->addr_cache_gen = gen;
    }
    UINT mask = RTL_NUMBER_OF(list->addr_cache) - 1;
    UINT hint = (list->addr_cache_next - 1) & mask;
    if (va >= list->addr_cache[hint].va_base && va < list->addr_cache[hint].va_end) {
        *buffer = list->addr_cache[hint].buffer;
        *offset = va - list->addr_cache[hint].va_base;
        if (available)
            *available = list->addr_cache[hint].va_end - va;
        return TRUE;
    }
    for (UINT i = 0; i < RTL_NUMBER_OF(list->addr_cache); i++) {
        if (va >= list->addr_cache[i].va_base && va < list->addr_cache[i].va_end) {
            *buffer = list->addr_cache[i].buffer;
            *offset = va - list->addr_cache[i].va_base;
            if (available)
                *available = list->addr_cache[i].va_end - va;
            return TRUE;
        }
    }
    VkBuffer buf = VK_NULL_HANDLE;
    D3D12_GPU_VIRTUAL_ADDRESS base = 0;
    UINT64 size = 0;
    if (!D12AddressLookupRange(device, va, &buf, &base, &size))
        return FALSE;
    UINT slot = list->addr_cache_next++ & (RTL_NUMBER_OF(list->addr_cache) - 1);
    list->addr_cache[slot].va_base = base;
    list->addr_cache[slot].va_end = base + size;
    list->addr_cache[slot].buffer = buf;
    *buffer = buf;
    *offset = va - base;
    if (available)
        *available = (base + size) - va;
    return TRUE;
}

static void emit_buffers(D12CommandList *list)
{
    D12Device *device = list->child.device;
    D12Vk *vk = &device->vk;
    UINT need = list->vb_dirty & (list->pipeline ? list->pipeline->slot_mask : ~0u);
    if (need) {
        VkBuffer buffers[D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT];
        VkDeviceSize offsets[D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT];
        VkDeviceSize sizes[D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT];
        VkDeviceSize strides[D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT];
        UINT i = 0;
        while (i < D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT) {
            if (!(need & (1u << i))) {
                i++;
                continue;
            }
            UINT first = i, count = 0;
            BOOL any_null = FALSE;
            while (i < D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT && (need & (1u << i))) {
                VkBuffer buffer = VK_NULL_HANDLE;
                VkDeviceSize offset = 0, size = 0;
                UINT64 available;
                if (list->vb[i].BufferLocation &&
                    list_address_lookup(list, list->vb[i].BufferLocation, &buffer, &offset, &available))
                    size = D12_MIN((UINT64)list->vb[i].SizeInBytes, available);
                if (!size) {
                    buffer = VK_NULL_HANDLE, offset = 0, size = VK_WHOLE_SIZE;
                    any_null = TRUE;
                }
                buffers[count] = buffer;
                offsets[count] = offset;
                sizes[count] = size;
                strides[count] = list->vb[i].StrideInBytes;
                count++;
                i++;
            }
            if (!any_null) {
                vk->vkCmdBindVertexBuffers2(list->cmd, first, count, buffers, offsets, sizes, strides);
            } else {
                for (UINT k = 0; k < count; k++)
                    vk->vkCmdBindVertexBuffers2(list->cmd, first + k, 1, &buffers[k], &offsets[k],
                                                buffers[k] ? &sizes[k] : nullptr, &strides[k]);
            }
        }
        list->vb_dirty &= ~need;
    }
    if (list->ib_dirty && list->ib.BufferLocation) {
        VkBuffer buffer;
        VkDeviceSize offset;
        if (list_address_lookup(list, list->ib.BufferLocation, &buffer, &offset, nullptr))
            vk->vkCmdBindIndexBuffer(list->cmd, buffer, offset,
                                     list->ib.Format == DXGI_FORMAT_R16_UINT ? VK_INDEX_TYPE_UINT16
                                                                             : VK_INDEX_TYPE_UINT32);
    }
    list->ib_dirty = FALSE;
}

/* ------------------------------------------------------------------ rendering */

/* uses the attachment count and formats of the graphics state. */
static void begin_rendering(D12CommandList *list)
{
    D12Device *device = list->child.device;
    D12PipelineState *p = list->pipeline;
    VkRenderingAttachmentInfo colors[D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT];
    VkRenderingAttachmentInfo depth = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingAttachmentInfo stencil = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    UINT layers;
    VkExtent2D area = render_area(list, &layers);
    for (UINT i = 0; i < p->rt_count; i++) {
        colors[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        const D12TargetView *v = i < list->rtv_count ? &list->rtv[i] : nullptr;
        if (!v || !v->view)
            continue;
        colors[i].imageView = v->view->view;
        colors[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        if (list->pass_active && i < list->pass_count) {
            colors[i].loadOp = list->pass_rtv_load[i];
            colors[i].clearValue.color = list->pass_rtv_clear[i];
            list->pass_rtv_clear_pending[i] = FALSE;
        } else {
            colors[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        }
        /* fold any matching deferred ClearRenderTargetView into native LOAD_OP_CLEAR. */
        if (v->extent.width == area.width && v->extent.height == area.height && v->range.layerCount == layers) {
            for (UINT k = 0; k < list->pending_clear_count; k++) {
                const D12PendingClear *pc = &list->pending_clears[k];
                if (!pc->is_depth && pc->target.view == v->view) {
                    colors[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                    colors[i].clearValue.color = pc->color;
                    list->pending_clears[k] = list->pending_clears[--list->pending_clear_count];
                    break;
                }
            }
        }
        colors[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    }
    VkRenderingInfo info = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea.extent = area;
    info.layerCount = layers;
    info.colorAttachmentCount = p->rt_count;
    info.pColorAttachments = colors;
    if (list->has_dsv) {
        depth.imageView = list->dsv.view->view;
        depth.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        depth.loadOp = list->pass_active ? list->pass_dsv_load : VK_ATTACHMENT_LOAD_OP_LOAD;
        depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depth.clearValue.depthStencil = list->pass_dsv_clear;
        stencil = depth;
        stencil.loadOp = list->pass_active ? list->pass_stencil_load : VK_ATTACHMENT_LOAD_OP_LOAD;
    }
    if (p->depth_format && list->has_dsv && (list->dsv.range.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT)) {
        info.pDepthAttachment = &depth;
        list->pass_dsv_clear_pending = FALSE;
    }
    if (p->stencil_format && list->has_dsv && (list->dsv.range.aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT)) {
        info.pStencilAttachment = &stencil;
        list->pass_stencil_clear_pending = FALSE;
    }
    if (list->has_dsv && list->dsv.extent.width == area.width && list->dsv.extent.height == area.height &&
        list->dsv.range.layerCount == layers) {
        for (UINT k = 0; k < list->pending_clear_count; k++) {
            D12PendingClear *pc = &list->pending_clears[k];
            if (pc->is_depth && pc->target.view == list->dsv.view) {
                if ((pc->dflags & D3D12_CLEAR_FLAG_DEPTH) && info.pDepthAttachment) {
                    depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                    depth.clearValue.depthStencil.depth = pc->ds.depth;
                    pc->dflags &= ~D3D12_CLEAR_FLAG_DEPTH;
                }
                if ((pc->dflags & D3D12_CLEAR_FLAG_STENCIL) && info.pStencilAttachment) {
                    stencil.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                    stencil.clearValue.depthStencil.stencil = pc->ds.stencil;
                    pc->dflags &= ~D3D12_CLEAR_FLAG_STENCIL;
                }
                if (!pc->dflags)
                    list->pending_clears[k] = list->pending_clears[--list->pending_clear_count];
                break;
            }
        }
    }
    list->pass_active = FALSE;
    /* the shading rate image, if it covers the render area. */
    VkRenderingFragmentShadingRateAttachmentInfoKHR rates = {
        VK_STRUCTURE_TYPE_RENDERING_FRAGMENT_SHADING_RATE_ATTACHMENT_INFO_KHR};
    D12Resource *r = list->rate_image;
    if (r && device->vrs_tile && (UINT64)r->desc.Width * device->vrs_tile >= area.width &&
        (UINT64)r->desc.Height * device->vrs_tile >= area.height) {
        VkImageViewCreateInfo view = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = VK_FORMAT_R8_UINT;
        view.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        D12ImageView *v = D12ResourceView(r, &view, VK_IMAGE_USAGE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR);
        if (v) {
            rates.imageView = v->view;
            rates.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            rates.shadingRateAttachmentTexelSize = (VkExtent2D){device->vrs_tile, device->vrs_tile};
            info.pNext = &rates;
        }
    }
    VkImage images[D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT + 1];
    BOOL depths[D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT + 1];
    UINT n = 0;
    for (UINT i = 0; i < p->rt_count; i++)
        if (colors[i].imageView) {
            images[n] = list->rtv[i].resource->image;
            depths[n++] = FALSE;
        }
    if (info.pDepthAttachment || info.pStencilAttachment) {
        images[n] = list->dsv.resource->image;
        depths[n++] = TRUE;
    }
    order_targets(list, images, depths, n);
    device->vk.vkCmdBeginRendering(list->cmd, &info);
    list->rendering = TRUE;
    list->targets_dirty = FALSE;
    list->render_rt_count = p->rt_count;
    list->render_depth_format = p->depth_format;
    list->render_stencil_format = p->stencil_format;
}

/* ------------------------------------------------------------------ stream output */

static void begin_stream_output(D12CommandList *list)
{
    D12Device *device = list->child.device;
    VkBuffer buffers[4], counters[4];
    VkDeviceSize offsets[4], sizes[4], counter_offsets[4];
    for (UINT i = 0; i < 4; i++) {
        const D3D12_STREAM_OUTPUT_BUFFER_VIEW *v = &list->so[i];
        UINT64 available = 0;
        if (!v->BufferLocation || !D12AddressLookup(device, v->BufferLocation, &buffers[i], &offsets[i], &available)) {
            buffers[i] = device->null_buffer.heap->buffer;
            offsets[i] = device->null_buffer.offset;
            available = 4;
        }
        sizes[i] = D12_MIN(v->SizeInBytes ? v->SizeInBytes : 4, available);
        if (!v->BufferFilledSizeLocation ||
            !D12AddressLookup(device, v->BufferFilledSizeLocation, &counters[i], &counter_offsets[i], nullptr))
            counters[i] = VK_NULL_HANDLE, counter_offsets[i] = 0;
    }
    device->vk.vkCmdBindTransformFeedbackBuffersEXT(list->cmd, 0, 4, buffers, offsets, sizes);
    device->vk.vkCmdBeginTransformFeedbackEXT(list->cmd, 0, 4, counters, counter_offsets);
    list->so_active = TRUE;
}

static void end_stream_output(D12CommandList *list)
{
    D12Device *device = list->child.device;
    VkBuffer counters[4];
    VkDeviceSize counter_offsets[4];
    for (UINT i = 0; i < 4; i++) {
        const D3D12_STREAM_OUTPUT_BUFFER_VIEW *v = &list->so[i];
        if (!v->BufferFilledSizeLocation ||
            !D12AddressLookup(device, v->BufferFilledSizeLocation, &counters[i], &counter_offsets[i], nullptr))
            counters[i] = VK_NULL_HANDLE, counter_offsets[i] = 0;
    }
    device->vk.vkCmdEndTransformFeedbackEXT(list->cmd, 0, 4, counters, counter_offsets);
    list->so_active = FALSE;
}

/* ------------------------------------------------------------------ draws and dispatches */

/* direct3d's combiners map to vulkan's, its sum of log2 rates being a product of sizes. */
static void emit_shading_rate(D12CommandList *list)
{
    static const VkFragmentShadingRateCombinerOpKHR OPS[] = {
        VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR, VK_FRAGMENT_SHADING_RATE_COMBINER_OP_REPLACE_KHR,
        VK_FRAGMENT_SHADING_RATE_COMBINER_OP_MIN_KHR, VK_FRAGMENT_SHADING_RATE_COMBINER_OP_MAX_KHR,
        VK_FRAGMENT_SHADING_RATE_COMBINER_OP_MUL_KHR};
    D12Device *device = list->child.device;
    VkExtent2D size = {1u << (list->shading_rate >> 2 & 3), 1u << (list->shading_rate & 3)};
    VkFragmentShadingRateCombinerOpKHR ops[2];
    for (UINT i = 0; i < 2; i++)
        ops[i] = device->vrs_tier >= D3D12_VARIABLE_SHADING_RATE_TIER_2 && list->rate_combiners[i] < RTL_NUMBER_OF(OPS)
                     ? OPS[list->rate_combiners[i]]
                     : VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR;
    device->vk.vkCmdSetFragmentShadingRateKHR(list->cmd, &size, ops);
}

/*
 * a copy, fill or clear that the program follows with a draw or dispatch reading the same resource, without a
 * barrier as its implicit state promotion lets it think, is done before the work starts. drivers order them on
 * Windows, and a gpu that runs them at once, as Metal does, would read what was there before.
 */
static void copy_fence(D12CommandList *list)
{
    if (!list->copied)
        return;
    D12Device *device = list->child.device;
    VkPipelineStageFlags2 dst = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                                VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT |
                                (device->has_rt_pipeline ? VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR : 0);
    queue_mem_barrier(list, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, dst,
                      VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT |
                          VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                          VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                          VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT |
                          VK_ACCESS_2_INDEX_READ_BIT | VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT |
                          VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
    list->copied = FALSE;
}

static BOOL prepare_draw(D12CommandList *list)
{
    D12PipelineState *p = list->pipeline;
    if (__builtin_expect(
            list->open && p && !p->compute && list->graphics.root &&
            list->rendering && list->bound_graphics == p && list->dyn_valid &&
            !(list->cs_uav_needs_gfx | list->copied | list->targets_dirty |
              list->state_dirty | list->topology_dirty | list->vp_dirty |
              list->sc_dirty | list->rate_dirty | list->heaps_dirty |
              list->graphics.sets_dirty | list->has_pending_mem |
              list->pending_img_count | list->pending_clear_count |
              list->so_active | p->stream_output),
            1)) {
        list->gfx_uav_dirty = TRUE;
        if (list->graphics.push_dirty || list->pushed_compute != FALSE)
            push_root(list, FALSE);
        if (!p->mesh && (list->vb_dirty | list->ib_dirty))
            emit_buffers(list);
        return TRUE;
    }
    D12Device *device = list->child.device;
    D12Vk *vk = &device->vk;
    if (!list->open || !p || p->compute || !list->graphics.root)
        return FALSE;
    if (list->cs_uav_needs_gfx) {
        queue_mem_barrier(list, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT,
                          VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT,
                          VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
        list->cs_uav_needs_gfx = FALSE;
    }
    copy_fence(list);
    list->gfx_uav_dirty = TRUE;
    BOOL so = p->stream_output && device->has_transform_feedback;
    /* a pipeline with other attachment formats than the current rendering needs a new rendering. */
    BOOL layout = list->rendering && (list->render_rt_count != p->rt_count || list->render_depth_format != p->depth_format ||
                                      list->render_stencil_format != p->stencil_format);
    if (list->rendering && (list->targets_dirty || layout || (list->so_active && !so)))
        end_rendering(list);
    if (!list->rendering) {
        flush_barriers_only(list);
        begin_rendering(list);
    } else {
        D12FlushBarriers(list);
    }
    if (list->bound_graphics != p) {
      BOOL was_mesh = list->bound_graphics && list->bound_graphics->mesh;
      BOOL stride_disturbed = list->bound_graphics &&
        (list->bound_graphics->mesh || !list->bound_graphics->slot_mask);
      BOOL strip_changed = !list->bound_graphics ||
        list->bound_graphics->strip_cut != p->strip_cut;
      vk->vkCmdBindPipeline(
        list->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p->pipeline
      );
      list->bound_graphics = p;
      list->state_dirty = TRUE;
      if (stride_disturbed && !p->mesh && p->slot_mask)
        list->vb_dirty |= ~0u;
      if (was_mesh && !p->mesh) {
        list->topology_dirty = TRUE;
        list->dyn_topo_valid = FALSE;
      }
      else if (strip_changed && !p->mesh) {
        list->topology_dirty = TRUE;
      }
    }
    BOOL first_dyn = !list->dyn_valid;
    /* mesh pipelines have no topology or vertex buffers, those wait for the next vertex pipeline. */
    if (list->state_dirty)
        emit_state(list);
    if (!p->mesh && (first_dyn || list->topology_dirty)) {
        emit_topology(list);
        list->topology_dirty = FALSE;
    }
    if (first_dyn || list->vp_dirty || list->sc_dirty)
        emit_viewports(list, first_dyn);
    if (device->vrs_tier && (first_dyn || list->rate_dirty)) {
        emit_shading_rate(list);
        list->rate_dirty = FALSE;
    }
    list->state_dirty = FALSE;
    bind_sets(list, FALSE);
    push_root(list, FALSE);
    if (!p->mesh)
        emit_buffers(list);
    if (so && !list->so_active)
        begin_stream_output(list);
    return TRUE;
}

static BOOL prepare_dispatch(D12CommandList *list)
{
    D12PipelineState *p = list->pipeline;
    if (__builtin_expect(
            list->open && p && p->compute && list->compute.root &&
            !list->rendering && list->bound_cs == p->pipeline &&
            !(list->copied | list->has_pending_mem | list->pending_img_count |
              list->pending_clear_count | list->heaps_dirty |
              list->compute.sets_dirty),
            1)) {
        if (list->compute.push_dirty || list->pushed_compute != TRUE)
            push_root(list, TRUE);
        return TRUE;
    }
    if (!list->open || !p || !p->compute || !list->compute.root)
        return FALSE;
    end_rendering(list);
    copy_fence(list);
    D12FlushBarriers(list);
    if (list->bound_cs != p->pipeline) {
        vk_of(list)->vkCmdBindPipeline(list->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p->pipeline);
        list->bound_cs = p->pipeline;
    }
    bind_sets(list, TRUE);
    push_root(list, TRUE);
    return TRUE;
}

static void STDMETHODCALLTYPE list_draw_instanced(ID3D12GraphicsCommandList10 *iface, UINT vertices, UINT instances,
                                                  UINT start_vertex, UINT start_instance)
{
    D12CommandList *list = impl(iface);
    if (!vertices || !instances || !prepare_draw(list))
        return;
    vk_of(list)->vkCmdDraw(list->cmd, vertices, instances, start_vertex, start_instance);
}

static void STDMETHODCALLTYPE list_draw_indexed_instanced(ID3D12GraphicsCommandList10 *iface, UINT indices,
                                                          UINT instances, UINT start_index, INT base_vertex,
                                                          UINT start_instance)
{
    D12CommandList *list = impl(iface);
    if (!indices || !instances || !list->ib.BufferLocation || !prepare_draw(list))
        return;
    vk_of(list)->vkCmdDrawIndexed(list->cmd, indices, instances, start_index, base_vertex, start_instance);
}

static void STDMETHODCALLTYPE list_dispatch(ID3D12GraphicsCommandList10 *iface, UINT x, UINT y, UINT z)
{
    D12CommandList *list = impl(iface);
    if (!x || !y || !z || !prepare_dispatch(list))
        return;
    vk_of(list)->vkCmdDispatch(list->cmd, x, y, z);
}

/* ------------------------------------------------------------------ IUnknown and ID3D12Object */

static HRESULT STDMETHODCALLTYPE list_query(ID3D12GraphicsCommandList10 *iface, REFIID riid, void **out)
{
    static const GUID *const ids[] = {
        &IID_IUnknown,
        &IID_ID3D12Object,
        &IID_ID3D12DeviceChild,
        &IID_ID3D12CommandList,
        &IID_ID3D12GraphicsCommandList,
        &IID_ID3D12GraphicsCommandList1,
        &IID_ID3D12GraphicsCommandList2,
        &IID_ID3D12GraphicsCommandList3,
        &IID_ID3D12GraphicsCommandList4,
        &IID_ID3D12GraphicsCommandList5,
        &IID_ID3D12GraphicsCommandList6,
        &IID_ID3D12GraphicsCommandList7,
        &IID_ID3D12GraphicsCommandList8,
        &IID_ID3D12GraphicsCommandList9,
        &IID_ID3D12GraphicsCommandList10,
    };
    for (UINT i = 0; i < RTL_NUMBER_OF(ids); i++)
        if (IsEqualGUID(riid, ids[i])) {
            iface->lpVtbl->AddRef(iface);
            *out = iface;
            return S_OK;
        }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE list_add_ref(ID3D12GraphicsCommandList10 *iface)
{
    return InterlockedIncrement(&impl(iface)->child.refs);
}

static ULONG STDMETHODCALLTYPE list_release(ID3D12GraphicsCommandList10 *iface)
{
    D12CommandList *list = impl(iface);
    ULONG refs = InterlockedDecrement(&list->child.refs);
    if (!refs) {
        if (list->open && list->allocator)
            list->allocator->recording = nullptr;
        if (list->allocator)
            list->allocator->iface.lpVtbl->Release(&list->allocator->iface);
        HeapFree(GetProcessHeap(), 0, list->calls);
        D12ChildRelease(&list->child);
        HeapFree(GetProcessHeap(), 0, list);
    }
    return refs;
}

static HRESULT STDMETHODCALLTYPE list_get_private_data(ID3D12GraphicsCommandList10 *iface, REFGUID guid, UINT *size,
                                                       void *data)
{
    return MimePrivateGet(&impl(iface)->child.data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE list_set_private_data(ID3D12GraphicsCommandList10 *iface, REFGUID guid, UINT size,
                                                       const void *data)
{
    return MimePrivateSet(&impl(iface)->child.data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE list_set_private_data_interface(ID3D12GraphicsCommandList10 *iface, REFGUID guid,
                                                                 const IUnknown *data)
{
    return MimePrivateSetInterface(&impl(iface)->child.data, guid, data);
}

static HRESULT STDMETHODCALLTYPE list_set_name(ID3D12GraphicsCommandList10 *iface, LPCWSTR name) { return S_OK; }

static HRESULT STDMETHODCALLTYPE list_get_device(ID3D12GraphicsCommandList10 *iface, REFIID riid, void **device)
{
    return D12ChildGetDevice(&impl(iface)->child, riid, device);
}

static D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE list_get_type(ID3D12GraphicsCommandList10 *iface)
{
    return impl(iface)->type;
}

/* ------------------------------------------------------------------ recording */

static HRESULT STDMETHODCALLTYPE list_close(ID3D12GraphicsCommandList10 *iface)
{
  D12CommandList *list = impl(iface);
  if (!list->open)
    return E_FAIL;

  end_rendering(list);
  if (list->pending_clear_count)
    flush_pending_clears(list);
  if (list->cs_uav_needs_gfx) {
    queue_mem_barrier(
      list,
      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
      VK_ACCESS_2_SHADER_WRITE_BIT,
      VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT,
      VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT
    );
    list->cs_uav_needs_gfx = FALSE;
  }
  if (list->copied) {
    VkAccessFlags2 full_rw = VK_ACCESS_2_MEMORY_READ_BIT |
      VK_ACCESS_2_MEMORY_WRITE_BIT;
    BOOL covered = list->has_pending_mem &&
      (list->pending_mem.srcStageMask & VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT) &&
      (list->pending_mem.srcAccessMask & VK_ACCESS_2_TRANSFER_WRITE_BIT) &&
      (list->pending_mem.dstStageMask & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) &&
      (list->pending_mem.dstAccessMask & full_rw) == full_rw;
    if (!covered) {
      queue_mem_barrier(
        list,
        VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
        VK_ACCESS_2_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        full_rw
      );
    }
  }
  D12FlushBarriers(list);
  if (list->predicated) {
    vk_of(list)->vkCmdEndConditionalRenderingEXT(list->cmd);
    list->predicated = FALSE;
  }
  if (vk_of(list)->vkEndCommandBuffer(list->cmd) != VK_SUCCESS &&
      SUCCEEDED(list->error))
    list->error = E_OUTOFMEMORY;
  list->open = FALSE;
  if (list->allocator)
    list->allocator->recording = nullptr;
  return list->error;
}

static HRESULT begin(D12CommandList *list, D12CommandAllocator *allocator, D12PipelineState *initial)
{
    if (list->open || !allocator || allocator->type != list->type)
        return E_INVALIDARG;
    if (allocator->recording)
        return E_INVALIDARG;
    VkCommandBuffer cmd = allocator_take(allocator);
    if (!cmd)
        return E_OUTOFMEMORY;
    VkCommandBufferBeginInfo info = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    if (vk_of(list)->vkBeginCommandBuffer(cmd, &info) != VK_SUCCESS)
        return E_OUTOFMEMORY;
    if (list->allocator != allocator) {
        allocator->iface.lpVtbl->AddRef(&allocator->iface);
        if (list->allocator)
            list->allocator->iface.lpVtbl->Release(&list->allocator->iface);
        list->allocator = allocator;
    }
    allocator->recording = list;
    list->cmd = cmd;
    list->open = TRUE;
    list->error = S_OK;
    list->render_samples = 0;
    list->written_count = 0;
    list->copied = FALSE;
    list->copy_range_count = 0;
    list->has_pending_mem = FALSE;
    list->pending_mem = (VkMemoryBarrier2){VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    list->pending_img_count = 0;
    reset_state(list);
    set_pipeline(list, initial);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE list_reset(ID3D12GraphicsCommandList10 *iface, ID3D12CommandAllocator *allocator,
                                            ID3D12PipelineState *initial)
{
    return begin(impl(iface), D12AllocatorFrom(allocator), D12PipelineFrom(initial));
}

static void STDMETHODCALLTYPE list_clear_state(ID3D12GraphicsCommandList10 *iface, ID3D12PipelineState *state)
{
    D12CommandList *list = impl(iface);
    end_rendering(list);
    reset_state(list);
    set_pipeline(list, D12PipelineFrom(state));
}

/* ------------------------------------------------------------------ copies */

static void flush_buffer_copy_ranges(D12CommandList *list)
{
  queue_mem_barrier(
    list,
    VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
    VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT,
    VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
    VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT
  );
  flush_barriers_only(list);
  list->copy_range_count = 0;
}

static void track_buffer_copy_read(
  D12CommandList *list, VkBuffer src, VkDeviceSize first, VkDeviceSize end
)
{
  if (!src || end <= first)
    return;

  for (UINT i = 0; i < list->copy_range_count; i++) {
    const D12CopyRange *range = &list->copy_ranges[i];
    if (range->buffer == src && first < range->end && range->first < end) {
      flush_buffer_copy_ranges(list);
      return;
    }
  }
}

/* D3D orders overlapping buffer transfers. Keep disjoint writes batched. */
static void track_buffer_copy_write(
  D12CommandList *list, VkBuffer dst, VkDeviceSize first, VkDeviceSize end
)
{
  if (!dst || end <= first)
    return;

  for (UINT i = 0; i < list->copy_range_count; i++) {
    const D12CopyRange *range = &list->copy_ranges[i];
    if (range->buffer == dst && first < range->end && range->first < end) {
      flush_buffer_copy_ranges(list);
      break;
    }
  }

  for (UINT i = 0; i < list->copy_range_count; i++) {
    D12CopyRange *range = &list->copy_ranges[i];
    if (range->buffer != dst)
      continue;
    if (first == range->end) {
      range->end = end;
      for (UINT j = i + 1; j < list->copy_range_count; j++) {
        if (list->copy_ranges[j].buffer == dst &&
            list->copy_ranges[j].first == range->end) {
          range->end = list->copy_ranges[j].end;
          list->copy_ranges[j] = list->copy_ranges[--list->copy_range_count];
          break;
        }
      }
      return;
    }
    if (end == range->first) {
      range->first = first;
      for (UINT j = i + 1; j < list->copy_range_count; j++) {
        if (list->copy_ranges[j].buffer == dst &&
            list->copy_ranges[j].end == range->first) {
          range->first = list->copy_ranges[j].first;
          list->copy_ranges[j] = list->copy_ranges[--list->copy_range_count];
          break;
        }
      }
      return;
    }
  }

  if (list->copy_range_count == RTL_NUMBER_OF(list->copy_ranges))
    flush_buffer_copy_ranges(list);
  list->copy_ranges[list->copy_range_count++] = (D12CopyRange){
    dst, first, end
  };
}

static UINT64 footprint_span(
  const D3D12_PLACED_SUBRESOURCE_FOOTPRINT *fp,
  VkExtent3D extent,
  UINT block,
  UINT block_bytes
)
{
  if (!extent.width || !extent.height || !extent.depth)
    return 0;
  UINT64 rows = ((UINT64)extent.height + block - 1) / block;
  UINT64 cols = ((UINT64)extent.width + block - 1) / block;
  UINT64 fp_rows = ((UINT64)fp->Footprint.Height + block - 1) / block;
  UINT64 slice = (UINT64)fp->Footprint.RowPitch * D12_MAX(rows, fp_rows);
  return (UINT64)(extent.depth - 1) * slice +
    (rows - 1) * (UINT64)fp->Footprint.RowPitch +
    cols * (UINT64)block_bytes;
}

static void copy_buffer(
  D12CommandList *list,
  VkBuffer src,
  VkBuffer dst,
  const VkBufferCopy *region
)
{
  if (!region->size)
    return;
  track_buffer_copy_read(
    list, src, region->srcOffset, region->srcOffset + region->size
  );
  track_buffer_copy_write(
    list, dst, region->dstOffset, region->dstOffset + region->size
  );
  list->copied = TRUE;
  vk_of(list)->vkCmdCopyBuffer(list->cmd, src, dst, 1, region);
}

static void STDMETHODCALLTYPE list_copy_buffer_region(ID3D12GraphicsCommandList10 *iface, ID3D12Resource *dst,
                                                      UINT64 dst_offset, ID3D12Resource *src, UINT64 src_offset,
                                                      UINT64 bytes)
{
    D12CommandList *list = impl(iface);
    D12Resource *d = D12ResourceFrom(dst), *s = D12ResourceFrom(src);
    if (!list->open || !d || !s || !d->buffer || !s->buffer || !bytes)
        return;
    end_rendering(list);
    D12FlushBarriers(list);
    VkBufferCopy region = {s->offset + src_offset, d->offset + dst_offset, bytes};
    copy_buffer(list, s->buffer, d->buffer, &region);
}

/* only the aspect of the subresource's plane. */
static VkImageSubresourceLayers subresource_layers(const D12Resource *r, UINT index)
{
    UINT mip, layer, plane;
    D12SubresourceDecompose(r, index, &mip, &layer, &plane);
    return (VkImageSubresourceLayers){D12PlaneAspect(r, plane), mip, layer, 1};
}

static VkBufferImageCopy footprint_region(const D12Resource *buffer, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT *fp,
                                          const D12Resource *image, UINT sub, VkOffset3D at, const D3D12_BOX *box,
                                          BOOL box_in_buffer)
{
    const D3dFormat *f = D3dGetFormat(fp->Footprint.Format);
    UINT block = f->vk != VK_FORMAT_UNDEFINED ? f->block : 1;
    UINT block_bytes = f->vk != VK_FORMAT_UNDEFINED ? f->block_bytes : 4;
    VkBufferImageCopy region = {};
    region.bufferOffset = buffer->offset + fp->Offset;
    region.bufferRowLength = fp->Footprint.RowPitch / block_bytes * block;
    region.bufferImageHeight = fp->Footprint.Height;
    region.imageSubresource = subresource_layers(image, sub);
    region.imageOffset = at;
    VkExtent3D extent = {fp->Footprint.Width, fp->Footprint.Height, fp->Footprint.Depth};
    if (box) {
        extent = (VkExtent3D){box->right - box->left, box->bottom - box->top, box->back - box->front};
        if (box_in_buffer)
            region.bufferOffset += (UINT64)box->front * fp->Footprint.RowPitch * (fp->Footprint.Height / block) +
                                   (UINT64)(box->top / block) * fp->Footprint.RowPitch +
                                   (UINT64)(box->left / block) * block_bytes;
        else
            region.imageOffset = (VkOffset3D){(INT)box->left, (INT)box->top, (INT)box->front};
    }
    /* block compressed mips smaller than a block copy at the mip's own size. */
    VkExtent3D mip = D12MipExtent(image, region.imageSubresource.mipLevel);
    extent.width = D12_MIN(extent.width, mip.width - (UINT)region.imageOffset.x);
    extent.height = D12_MIN(extent.height, mip.height - (UINT)region.imageOffset.y);
    extent.depth = D12_MIN(extent.depth, mip.depth - (UINT)region.imageOffset.z);
    region.imageExtent = extent;
    return region;
}

static BOOL scratch_buffer(D12CommandAllocator *allocator, VkDeviceAddress address, VkBuffer *buffer,
                           VkDeviceSize *offset)
{
    for (D12Scratch *b = allocator->scratch; b; b = b->next)
        if (address >= b->address && address < b->address + b->size) {
            *buffer = b->buffer;
            *offset = address - b->address;
            return TRUE;
        }
    return FALSE;
}

static void transfer_barrier(D12CommandList *list)
{
    VkMemoryBarrier2 b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
    VkDependencyInfo dep = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &b;
    vk_of(list)->vkCmdPipelineBarrier2(list->cmd, &dep);
    list->copy_range_count = 0;
}

/* bytes per texel of one aspect in a buffer. */
static UINT aspect_bytes(const D12Resource *r, VkImageAspectFlags aspect)
{
    if (aspect == VK_IMAGE_ASPECT_STENCIL_BIT)
        return 1;
    if (aspect == VK_IMAGE_ASPECT_DEPTH_BIT)
        return r->fmt->block_bytes == 2 ? 2 : 4;
    return r->fmt->block_bytes;
}

/*
 * direct3d also copies between a depth or stencil plane and a same sized color texture. vulkan does that with
 * VK_KHR_maintenance8, otherwise it goes through the allocator's memory.
 */
static void copy_image(D12CommandList *list, D12Resource *s, D12Resource *d, const VkImageCopy *region)
{
    D12Vk *vk = vk_of(list);
    BOOL src_color = region->srcSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT;
    BOOL dst_color = region->dstSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT;
    if (src_color == dst_color || list->child.device->has_maintenance8) {
        list->copied = TRUE;
        vk->vkCmdCopyImage(list->cmd, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, region);
        return;
    }
    UINT bytes = aspect_bytes(s, region->srcSubresource.aspectMask);
    if (bytes != aspect_bytes(d, region->dstSubresource.aspectMask))
        return;
    VkDeviceAddress address;
    VkBuffer buffer;
    VkDeviceSize offset;
    UINT64 size = (UINT64)region->extent.width * region->extent.height * region->extent.depth * bytes;
    if (!D12ScratchAlloc(list->allocator, size, 16, ~0u, &address) ||
        !scratch_buffer(list->allocator, address, &buffer, &offset))
        return;
    VkBufferImageCopy through = {offset, 0, 0, region->srcSubresource, region->srcOffset, region->extent};
    list->copied = TRUE;
    vk->vkCmdCopyImageToBuffer(list->cmd, s->image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &through);
    transfer_barrier(list);
    through.imageSubresource = region->dstSubresource;
    through.imageOffset = region->dstOffset;
    list->copied = TRUE;
    vk->vkCmdCopyBufferToImage(list->cmd, buffer, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &through);
}

static void STDMETHODCALLTYPE list_copy_texture_region(ID3D12GraphicsCommandList10 *iface,
                                                       const D3D12_TEXTURE_COPY_LOCATION *dst, UINT x, UINT y, UINT z,
                                                       const D3D12_TEXTURE_COPY_LOCATION *src, const D3D12_BOX *box)
{
    D12CommandList *list = impl(iface);
    D12Resource *d = D12ResourceFrom(dst->pResource), *s = D12ResourceFrom(src->pResource);
    if (!list->open || !d || !s)
        return;
    end_rendering(list);
    D12FlushBarriers(list);
    D12Vk *vk = vk_of(list);
    VkOffset3D at = {(INT)x, (INT)y, (INT)z};
    if (dst->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX &&
        src->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT) {
        if (!d->image || !s->buffer)
            return;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp = src->PlacedFootprint;
        VkBufferImageCopy region = footprint_region(s, &fp, d, dst->SubresourceIndex, at, box, TRUE);
        if (region.imageExtent.width && region.imageExtent.height && region.imageExtent.depth) {
            const D3dFormat *f = D3dGetFormat(fp.Footprint.Format);
            UINT block = f->vk != VK_FORMAT_UNDEFINED ? f->block : 1;
            UINT block_bytes = f->vk != VK_FORMAT_UNDEFINED ? f->block_bytes : 4;
            UINT64 span = footprint_span(&fp, region.imageExtent, block, block_bytes);
            track_buffer_copy_read(
              list, s->buffer, region.bufferOffset, region.bufferOffset + span
            );
            list->copied = TRUE;
            vk->vkCmdCopyBufferToImage(list->cmd, s->buffer, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
        }
    }
    else if (dst->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT &&
             src->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX) {
        if (!s->image || !d->buffer)
            return;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp = dst->PlacedFootprint;
        VkBufferImageCopy region = footprint_region(d, &fp, s, src->SubresourceIndex, (VkOffset3D){0}, box, FALSE);
        /* the destination point offsets into the buffer, in blocks. */
        const D3dFormat *f = D3dGetFormat(fp.Footprint.Format);
        UINT block = f->vk != VK_FORMAT_UNDEFINED ? f->block : 1;
        UINT block_bytes = f->vk != VK_FORMAT_UNDEFINED ? f->block_bytes : 4;
        region.bufferOffset += (UINT64)z * fp.Footprint.RowPitch * (fp.Footprint.Height / block) +
                               (UINT64)(y / block) * fp.Footprint.RowPitch + (UINT64)(x / block) * block_bytes;
        if (region.imageExtent.width && region.imageExtent.height && region.imageExtent.depth) {
            UINT64 span = footprint_span(&fp, region.imageExtent, block, block_bytes);
            track_buffer_copy_write(
              list, d->buffer, region.bufferOffset, region.bufferOffset + span
            );
            list->copied = TRUE;
            vk->vkCmdCopyImageToBuffer(list->cmd, s->image, VK_IMAGE_LAYOUT_GENERAL, d->buffer, 1, &region);
        }
    } else if (dst->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX &&
               src->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX) {
        if (!s->image || !d->image)
            return;
        VkImageCopy region = {};
        region.srcSubresource = subresource_layers(s, src->SubresourceIndex);
        region.dstSubresource = subresource_layers(d, dst->SubresourceIndex);
        region.dstOffset = at;
        VkExtent3D e = D12MipExtent(s, region.srcSubresource.mipLevel);
        if (box) {
            region.srcOffset = (VkOffset3D){(INT)box->left, (INT)box->top, (INT)box->front};
            e = (VkExtent3D){box->right - box->left, box->bottom - box->top, box->back - box->front};
        }
        VkExtent3D de = D12MipExtent(d, region.dstSubresource.mipLevel);
        /* block compressed to uncompressed copies count the destination in blocks. */
        if (s->fmt->block > d->fmt->block)
            de = (VkExtent3D){de.width * s->fmt->block, de.height * s->fmt->block, de.depth};
        e.width = D12_MIN(e.width, de.width - x);
        e.height = D12_MIN(e.height, de.height - y);
        e.depth = D12_MIN(e.depth, de.depth - z);
        region.extent = e;
        if (e.width && e.height && e.depth)
            copy_image(list, s, d, &region);
    }
}

static void STDMETHODCALLTYPE list_copy_resource(ID3D12GraphicsCommandList10 *iface, ID3D12Resource *dst,
                                                 ID3D12Resource *src)
{
    D12CommandList *list = impl(iface);
    D12Resource *d = D12ResourceFrom(dst), *s = D12ResourceFrom(src);
    if (!list->open || !d || !s)
        return;
    end_rendering(list);
    D12FlushBarriers(list);
    if (d->buffer && s->buffer) {
        VkBufferCopy region = {s->offset, d->offset, D12_MIN(s->desc.Width, d->desc.Width)};
        copy_buffer(list, s->buffer, d->buffer, &region);
        return;
    }
    if (!d->image || !s->image)
        return;
    UINT count = D12_MIN(D12SubresourceCount(s), D12SubresourceCount(d));
    for (UINT i = 0; i < count; i++) {
        VkImageCopy region = {};
        region.srcSubresource = subresource_layers(s, i);
        region.dstSubresource = subresource_layers(d, i);
        region.extent = D12MipExtent(s, region.srcSubresource.mipLevel);
        copy_image(list, s, d, &region);
    }
}

/*
 * tiles to or from a buffer, 64 KiB per tile in region order. a texture tile is laid out as rows of the tile
 * shape, a buffer or mip tail tile as its bytes.
 */
static void STDMETHODCALLTYPE list_copy_tiles(ID3D12GraphicsCommandList10 *iface, ID3D12Resource *tiled,
                                              const D3D12_TILED_RESOURCE_COORDINATE *start,
                                              const D3D12_TILE_REGION_SIZE *size, ID3D12Resource *buffer,
                                              UINT64 buffer_offset, D3D12_TILE_COPY_FLAGS flags)
{
    D12CommandList *list = impl(iface);
    D12Resource *r = D12ResourceFrom(tiled), *b = D12ResourceFrom(buffer);
    if (!list->open || !r || !r->reserved || !b || !b->buffer || !size)
        return;
    UINT total = size->UseBox ? size->Width * size->Height * size->Depth : size->NumTiles;
    UINT *tiles = HeapAlloc(GetProcessHeap(), 0, (total + 1) * sizeof(UINT));
    if (!tiles)
        return;
    end_rendering(list);
    D12FlushBarriers(list);
    BOOL to_buffer = (flags & D3D12_TILE_COPY_FLAG_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER) != 0;
    UINT n = D12RegionTiles(r, start, size, tiles, total);
    D12Vk *vk = vk_of(list);
    for (UINT i = 0; i < n; i++) {
        D12TilePlace place;
        if (!D12TileAt(r, tiles[i], &place))
            continue;
        VkDeviceSize at = b->offset + buffer_offset + (VkDeviceSize)i * 65536;
        if (!r->image) {
            VkBufferCopy region = {to_buffer ? place.opaque : at, to_buffer ? at : place.opaque, 65536};
            copy_buffer(list, to_buffer ? r->buffer : b->buffer,
                        to_buffer ? b->buffer : r->buffer, &region);
            continue;
        }
        /* direct3d defines no layout for packed mips, so their tiles do not copy. */
        if (place.packed)
            continue;
        VkBufferImageCopy region = {at, r->tile_shape.width, r->tile_shape.height,
                                    {VK_IMAGE_ASPECT_COLOR_BIT, place.mip, place.layer, 1}, place.at, place.extent};
        if (to_buffer) {
            track_buffer_copy_write(list, b->buffer, at, at + 65536);
            list->copied = TRUE;
            vk->vkCmdCopyImageToBuffer(list->cmd, r->image, VK_IMAGE_LAYOUT_GENERAL, b->buffer, 1, &region);
        }
        else {
            track_buffer_copy_read(list, b->buffer, at, at + 65536);
            list->copied = TRUE;
            vk->vkCmdCopyBufferToImage(list->cmd, b->buffer, r->image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
        }
    }
    HeapFree(GetProcessHeap(), 0, tiles);
}

static void resolve(D12CommandList *list, D12Resource *d, UINT dst_sub, UINT dst_x, UINT dst_y, D12Resource *s,
                    UINT src_sub, const D3D12_RECT *rect)
{
    if (!list->open || !d || !s || !d->image || !s->image)
        return;
    end_rendering(list);
    D12FlushBarriers(list);
    VkImageResolve region = {};
    region.srcSubresource = subresource_layers(s, src_sub);
    region.dstSubresource = subresource_layers(d, dst_sub);
    region.extent = D12MipExtent(s, region.srcSubresource.mipLevel);
    region.dstOffset = (VkOffset3D){(INT)dst_x, (INT)dst_y, 0};
    if (rect) {
        region.srcOffset = (VkOffset3D){rect->left, rect->top, 0};
        region.extent = (VkExtent3D){(UINT)(rect->right - rect->left), (UINT)(rect->bottom - rect->top), 1};
    }
    list->copied = TRUE;
    vk_of(list)->vkCmdResolveImage(list->cmd, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1,
                                   &region);
}

static void STDMETHODCALLTYPE list_resolve_subresource(ID3D12GraphicsCommandList10 *iface, ID3D12Resource *dst,
                                                       UINT dst_sub, ID3D12Resource *src, UINT src_sub,
                                                       DXGI_FORMAT format)
{
    resolve(impl(iface), D12ResourceFrom(dst), dst_sub, 0, 0, D12ResourceFrom(src), src_sub, nullptr);
}

/*
 * decodes a min mip feedback map to an R8_UINT texture of its regions, or encodes it back, with a blit. mip region
 * used maps are not decoded.
 */
static void code_feedback(D12CommandList *list, D12Resource *d, UINT dst_sub, D12Resource *s, UINT src_sub, BOOL decode)
{
    D12Resource *map = decode ? s : d, *bytes = decode ? d : s;
    if (!list->open || !map->image || !bytes->image)
        return;
    if (map->desc.Format != DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE) {
        D12Log("d3d12: mip region used feedback maps are not decoded");
        return;
    }
    end_rendering(list);
    D12FlushBarriers(list);
    VkExtent2D e = D12FeedbackExtent(&map->desc);
    VkImageSubresourceLayers map_layers = {VK_IMAGE_ASPECT_COLOR_BIT, 0, (decode ? src_sub : dst_sub) % map->layers, 1};
    VkImageSubresourceLayers byte_layers = subresource_layers(bytes, decode ? dst_sub : src_sub);
    VkExtent3D b = D12MipExtent(bytes, byte_layers.mipLevel);
    VkOffset3D size = {(INT)D12_MIN(e.width, b.width), (INT)D12_MIN(e.height, b.height), 1};
    VkImageBlit blit = {decode ? map_layers : byte_layers, {{0}, size}, decode ? byte_layers : map_layers, {{0}, size}};
    list->copied = TRUE;
    vk_of(list)->vkCmdBlitImage(list->cmd, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1,
                                &blit, VK_FILTER_NEAREST);
}

static void STDMETHODCALLTYPE list_resolve_subresource_region(ID3D12GraphicsCommandList10 *iface, ID3D12Resource *dst,
                                                              UINT dst_sub, UINT dst_x, UINT dst_y,
                                                              ID3D12Resource *src, UINT src_sub, D3D12_RECT *rect,
                                                              DXGI_FORMAT format, D3D12_RESOLVE_MODE mode)
{
    D12Resource *d = D12ResourceFrom(dst), *s = D12ResourceFrom(src);
    if ((mode == D3D12_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK || mode == D3D12_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK) &&
        d && s) {
        code_feedback(impl(iface), d, dst_sub, s, src_sub, mode == D3D12_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK);
        return;
    }
    resolve(impl(iface), d, dst_sub, dst_x, dst_y, s, src_sub, rect);
}

/* ------------------------------------------------------------------ input assembler, rasterizer, output merger */

static void STDMETHODCALLTYPE list_ia_set_primitive_topology(ID3D12GraphicsCommandList10 *iface,
                                                             D3D_PRIMITIVE_TOPOLOGY t)
{
    D12CommandList *list = impl(iface);
    if (list->topology != t) {
        list->topology = t;
        list->topology_dirty = TRUE;
    }
}

static void STDMETHODCALLTYPE list_rs_set_viewports(ID3D12GraphicsCommandList10 *iface, UINT count,
                                                    const D3D12_VIEWPORT *viewports)
{
    D12CommandList *list = impl(iface);
    count = D12_MIN(count, (UINT)D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE);
    VkViewport next[D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    for (UINT i = 0; i < count; i++) {
        D3D12_VIEWPORT v = viewports[i];
        if (v.Width <= 0)
            v.Width = 1;
        /* direct3d's y points down, so a negative height viewport flips vulkan's. */
        next[i] = (VkViewport){v.TopLeftX, v.TopLeftY + v.Height, v.Width, -v.Height, v.MinDepth, v.MaxDepth};
        if (v.Height == 0)
            next[i].height = -1, next[i].y = v.TopLeftY + 1;
    }
    if (count == list->viewport_count && (!count || memcmp(list->viewports, next, count * sizeof(next[0])) == 0))
        return;
    if (D12_MAX(count, 1u) != D12_MAX(list->viewport_count, 1u))
        list->sc_dirty = TRUE;
    if (count)
        memcpy(list->viewports, next, count * sizeof(next[0]));
    list->viewport_count = count;
    list->vp_dirty = TRUE;
}

static void STDMETHODCALLTYPE list_rs_set_scissor_rects(ID3D12GraphicsCommandList10 *iface, UINT count,
                                                        const D3D12_RECT *rects)
{
    D12CommandList *list = impl(iface);
    count = D12_MIN(count, (UINT)D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE);
    VkRect2D next[D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    for (UINT i = 0; i < count; i++) {
        LONG left = D12_MAX(rects[i].left, 0), top = D12_MAX(rects[i].top, 0);
        next[i] = (VkRect2D){{left, top},
                             {(UINT)D12_MAX(rects[i].right - left, 0), (UINT)D12_MAX(rects[i].bottom - top, 0)}};
    }
    if (count == list->scissor_count && (!count || memcmp(list->scissors, next, count * sizeof(next[0])) == 0))
        return;
    if (count)
        memcpy(list->scissors, next, count * sizeof(next[0]));
    list->scissor_count = count;
    list->sc_dirty = TRUE;
}

static void STDMETHODCALLTYPE list_om_set_blend_factor(ID3D12GraphicsCommandList10 *iface, const FLOAT factor[4])
{
    D12CommandList *list = impl(iface);
    for (UINT i = 0; i < 4; i++)
        list->blend_factor[i] = factor ? factor[i] : 1.0f;
    if (list->open && list->dyn_valid && memcmp(list->dyn_blend, list->blend_factor, sizeof(list->dyn_blend)) != 0) {
        vk_of(list)->vkCmdSetBlendConstants(list->cmd, list->blend_factor);
        memcpy(list->dyn_blend, list->blend_factor, sizeof(list->dyn_blend));
    }
}

static void STDMETHODCALLTYPE list_om_set_stencil_ref(ID3D12GraphicsCommandList10 *iface, UINT ref)
{
    D12CommandList *list = impl(iface);
    list->stencil_ref[0] = list->stencil_ref[1] = ref;
    UINT r = ref & 0xFF;
    if (list->open && list->dyn_valid && (list->dyn_sf_ref != r || list->dyn_sb_ref != r)) {
        vk_of(list)->vkCmdSetStencilReference(list->cmd, VK_STENCIL_FACE_FRONT_AND_BACK, r);
        list->dyn_sf_ref = list->dyn_sb_ref = r;
    }
}

static void STDMETHODCALLTYPE list_om_set_front_and_back_stencil_ref(ID3D12GraphicsCommandList10 *iface, UINT front,
                                                                     UINT back)
{
    D12CommandList *list = impl(iface);
    list->stencil_ref[0] = front;
    list->stencil_ref[1] = back;
    UINT f = front & 0xFF, b = back & 0xFF;
    if (list->open && list->dyn_valid) {
        if (list->dyn_sf_ref != f && list->dyn_sb_ref != b && f == b) {
            vk_of(list)->vkCmdSetStencilReference(list->cmd, VK_STENCIL_FACE_FRONT_AND_BACK, f);
            list->dyn_sf_ref = list->dyn_sb_ref = f;
        } else {
            if (list->dyn_sf_ref != f) {
                vk_of(list)->vkCmdSetStencilReference(list->cmd, VK_STENCIL_FACE_FRONT_BIT, f);
                list->dyn_sf_ref = f;
            }
            if (list->dyn_sb_ref != b) {
                vk_of(list)->vkCmdSetStencilReference(list->cmd, VK_STENCIL_FACE_BACK_BIT, b);
                list->dyn_sb_ref = b;
            }
        }
    }
}

static void STDMETHODCALLTYPE list_om_set_depth_bounds(ID3D12GraphicsCommandList10 *iface, FLOAT min, FLOAT max)
{
    D12CommandList *list = impl(iface);
    list->depth_bounds[0] = min;
    list->depth_bounds[1] = max;
    if (list->open && list->dyn_valid && list->child.device->has_depth_bounds &&
        (list->dyn_depth_bounds[0] != min || list->dyn_depth_bounds[1] != max)) {
        vk_of(list)->vkCmdSetDepthBounds(list->cmd, min, max);
        list->dyn_depth_bounds[0] = min;
        list->dyn_depth_bounds[1] = max;
    }
}

static void STDMETHODCALLTYPE list_rs_set_depth_bias(ID3D12GraphicsCommandList10 *iface, FLOAT bias, FLOAT clamp,
                                                     FLOAT slope)
{
    D12CommandList *list = impl(iface);
    if (list->depth_bias_set && list->depth_bias[0] == bias && list->depth_bias[1] == clamp &&
        list->depth_bias[2] == slope)
        return;
    list->depth_bias[0] = bias;
    list->depth_bias[1] = clamp;
    list->depth_bias[2] = slope;
    list->depth_bias_set = TRUE;
    list->state_dirty = TRUE;
}

static void STDMETHODCALLTYPE list_ia_set_strip_cut(ID3D12GraphicsCommandList10 *iface,
                                                    D3D12_INDEX_BUFFER_STRIP_CUT_VALUE value)
{
    D12CommandList *list = impl(iface);
    if (list->strip_cut == value)
        return;
    list->strip_cut = value;
    list->topology_dirty = TRUE;
}

static void STDMETHODCALLTYPE list_set_pipeline_state(ID3D12GraphicsCommandList10 *iface, ID3D12PipelineState *state)
{
    D12CommandList *list = impl(iface);
    D12PipelineState *p = D12PipelineFrom(state);
    if (p != list->pipeline)
        set_pipeline(list, p);
}

static void STDMETHODCALLTYPE list_ia_set_index_buffer(ID3D12GraphicsCommandList10 *iface,
                                                       const D3D12_INDEX_BUFFER_VIEW *view)
{
    D12CommandList *list = impl(iface);
    D3D12_INDEX_BUFFER_VIEW v = view ? *view : (D3D12_INDEX_BUFFER_VIEW){0};
    if (v.BufferLocation == list->ib.BufferLocation && v.SizeInBytes == list->ib.SizeInBytes &&
        v.Format == list->ib.Format)
        return;
    list->ib = v;
    list->ib_dirty = TRUE;
}

static void STDMETHODCALLTYPE list_ia_set_vertex_buffers(ID3D12GraphicsCommandList10 *iface, UINT start, UINT count,
                                                         const D3D12_VERTEX_BUFFER_VIEW *views)
{
    D12CommandList *list = impl(iface);
    for (UINT i = 0; i < count && start + i < D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT; i++) {
        D3D12_VERTEX_BUFFER_VIEW v = views ? views[i] : (D3D12_VERTEX_BUFFER_VIEW){0};
        D3D12_VERTEX_BUFFER_VIEW *slot = &list->vb[start + i];
        if (v.BufferLocation == slot->BufferLocation && v.SizeInBytes == slot->SizeInBytes &&
            v.StrideInBytes == slot->StrideInBytes)
            continue;
        if (v.StrideInBytes != slot->StrideInBytes)
            list->vertex_input_dirty = TRUE;
        *slot = v;
        list->vb_dirty |= 1u << (start + i);
    }
}

static void STDMETHODCALLTYPE list_so_set_targets(ID3D12GraphicsCommandList10 *iface, UINT start, UINT count,
                                                  const D3D12_STREAM_OUTPUT_BUFFER_VIEW *views)
{
    D12CommandList *list = impl(iface);
    if (list->so_active) {
        end_stream_output(list);
    }
    for (UINT i = 0; i < count && start + i < D3D12_SO_BUFFER_SLOT_COUNT; i++)
        list->so[start + i] = views ? views[i] : (D3D12_STREAM_OUTPUT_BUFFER_VIEW){0};
}

static void STDMETHODCALLTYPE list_om_set_render_targets(ID3D12GraphicsCommandList10 *iface, UINT count,
                                                         const D3D12_CPU_DESCRIPTOR_HANDLE *targets, BOOL single_range,
                                                         const D3D12_CPU_DESCRIPTOR_HANDLE *depth)
{
    D12CommandList *list = impl(iface);
    D12Device *device = list->child.device;
    count = D12_MIN(count, (UINT)D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT);
    D12TargetView new_rtv[D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT];
    BOOL same = count == list->rtv_count;
    for (UINT i = 0; i < count; i++) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = single_range ? (D3D12_CPU_DESCRIPTOR_HANDLE){targets[0].ptr + i * D12_INCREMENT}
                                                     : targets[i];
        const D12TargetView *t = D12TargetFrom(device, h);
        new_rtv[i] = t ? *t : (D12TargetView){0};
        if (same && (new_rtv[i].view != list->rtv[i].view || new_rtv[i].resource != list->rtv[i].resource))
            same = FALSE;
    }
    const D12TargetView *d = depth ? D12TargetFrom(device, *depth) : nullptr;
    BOOL new_has_dsv = d && d->view;
    D12TargetView new_dsv = new_has_dsv ? *d : (D12TargetView){0};
    if (same && new_has_dsv == list->has_dsv &&
        (!new_has_dsv || (new_dsv.view == list->dsv.view && new_dsv.resource == list->dsv.resource &&
                          new_dsv.read_only_depth == list->dsv.read_only_depth &&
                          new_dsv.read_only_stencil == list->dsv.read_only_stencil)))
        return;
    for (UINT i = 0; i < count; i++)
        list->rtv[i] = new_rtv[i];
    list->rtv_count = count;
    list->has_dsv = new_has_dsv;
    list->dsv = new_dsv;
    list->targets_dirty = TRUE;
    list->state_dirty = TRUE;
}

/* ------------------------------------------------------------------ clears */

static BOOL is_sint(VkFormat f)
{
    switch (f) {
    case VK_FORMAT_R8_SINT:
    case VK_FORMAT_R8G8_SINT:
    case VK_FORMAT_R8G8B8A8_SINT:
    case VK_FORMAT_R16_SINT:
    case VK_FORMAT_R16G16_SINT:
    case VK_FORMAT_R16G16B16A16_SINT:
    case VK_FORMAT_R32_SINT:
    case VK_FORMAT_R32G32_SINT:
    case VK_FORMAT_R32G32B32_SINT:
    case VK_FORMAT_R32G32B32A32_SINT:
        return TRUE;
    default:
        return FALSE;
    }
}

static BOOL is_uint(VkFormat f)
{
    switch (f) {
    case VK_FORMAT_R8_UINT:
    case VK_FORMAT_R8G8_UINT:
    case VK_FORMAT_R8G8B8A8_UINT:
    case VK_FORMAT_R16_UINT:
    case VK_FORMAT_R16G16_UINT:
    case VK_FORMAT_R16G16B16A16_UINT:
    case VK_FORMAT_R32_UINT:
    case VK_FORMAT_R32G32_UINT:
    case VK_FORMAT_R32G32B32_UINT:
    case VK_FORMAT_R32G32B32A32_UINT:
    case VK_FORMAT_A2B10G10R10_UINT_PACK32:
        return TRUE;
    default:
        return FALSE;
    }
}

/* clears rectangles of an attachment in a rendering of its own. */
static void clear_attachment_rects(D12CommandList *list, const D12TargetView *t, const VkClearAttachment *clear,
                                   UINT rect_count, const D3D12_RECT *rects)
{
    D12Vk *vk = vk_of(list);
    end_rendering(list);
    VkRenderingAttachmentInfo att = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    att.imageView = t->view->view;
    att.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo info = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea.extent = t->extent;
    info.layerCount = t->range.layerCount;
    BOOL is_d = (clear->aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) == 0;
    order_targets(list, &t->resource->image, &is_d, 1);
    if (clear->aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) {
        info.colorAttachmentCount = 1;
        info.pColorAttachments = &att;
    } else {
        if (t->range.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT)
            info.pDepthAttachment = &att;
        if (t->range.aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT)
            info.pStencilAttachment = &att;
    }
    vk->vkCmdBeginRendering(list->cmd, &info);
    for (UINT i = 0; i < rect_count; i++) {
        LONG left = D12_MAX(rects[i].left, 0), top = D12_MAX(rects[i].top, 0);
        LONG right = D12_MIN(rects[i].right, (LONG)t->extent.width), bottom = D12_MIN(rects[i].bottom, (LONG)t->extent.height);
        if (right <= left || bottom <= top)
            continue;
        VkClearRect r = {{{left, top}, {(UINT)(right - left), (UINT)(bottom - top)}}, 0, t->range.layerCount};
        vk->vkCmdClearAttachments(list->cmd, 1, clear, 1, &r);
    }
    vk->vkCmdEndRendering(list->cmd);
}

/*
 * a clear of a whole image takes its values in the image's format, which for a typeless texture is an integer one: a
 * float 1.0 clamps to 0xffff there, a half float nan where the view reads it. the values go through the view's format
 * to bits, and those bits to the image's format. false when they cannot.
 */
static BOOL image_clear_value(const D12Resource *r, VkFormat view, const UINT *uints, const FLOAT *floats,
                              VkClearColorValue *value)
{
    if (!r->fmt || r->fmt->vk == view || r->fmt->vk == VK_FORMAT_UNDEFINED)
        return TRUE;
    BYTE packed[16];
    UINT size;
    return D3dPackClear(view, uints, floats, packed, &size) && D3dClearValueOfBits(r->fmt->vk, packed, value);
}

static void emit_clear_rtv(D12CommandList *list, const D12TargetView *t, const FLOAT color[4],
                           VkClearColorValue value)
{
    D3D12_RECT whole = {0, 0, (LONG)t->extent.width, (LONG)t->extent.height};
    if (!image_clear_value(t->resource, t->format, nullptr, color, &value)) {
        VkClearAttachment clear = {VK_IMAGE_ASPECT_COLOR_BIT, 0, {.color = value}};
        clear_attachment_rects(list, t, &clear, 1, &whole);
        return;
    }
    end_rendering(list);
    VkImageSubresourceRange range = t->range;
    if (t->resource->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D) {
        range.baseArrayLayer = 0;
        range.layerCount = 1;
    }
    BOOL is_d = FALSE;
    order_targets(list, &t->resource->image, &is_d, 1);
    list->copied = TRUE;
    vk_of(list)->vkCmdClearColorImage(list->cmd, t->resource->image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &range);
}

static void emit_clear_dsv(D12CommandList *list, const D12TargetView *t, D3D12_CLEAR_FLAGS flags,
                           VkClearDepthStencilValue value)
{
    VkImageAspectFlags aspects = 0;
    if (flags & D3D12_CLEAR_FLAG_DEPTH)
        aspects |= VK_IMAGE_ASPECT_DEPTH_BIT;
    if (flags & D3D12_CLEAR_FLAG_STENCIL)
        aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;
    aspects &= t->range.aspectMask;
    if (!aspects)
        return;
    end_rendering(list);
    VkImageSubresourceRange range = t->range;
    range.aspectMask = aspects;
    BOOL is_d = TRUE;
    order_targets(list, &t->resource->image, &is_d, 1);
    list->copied = TRUE;
    vk_of(list)->vkCmdClearDepthStencilImage(list->cmd, t->resource->image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &range);
}

static void flush_pending_clears(D12CommandList *list)
{
    if (!list->pending_clear_count)
        return;
    D12PendingClear local[RTL_NUMBER_OF(list->pending_clears)];
    UINT n = list->pending_clear_count;
    memcpy(local, list->pending_clears, n * sizeof(local[0]));
    list->pending_clear_count = 0;
    flush_barriers_only(list);
    for (UINT i = 0; i < n; i++) {
        if (local[i].is_depth)
            emit_clear_dsv(list, &local[i].target, local[i].dflags, local[i].ds);
        else
            emit_clear_rtv(list, &local[i].target, local[i].color_f, local[i].color);
    }
}

static void STDMETHODCALLTYPE list_clear_render_target_view(ID3D12GraphicsCommandList10 *iface,
                                                            D3D12_CPU_DESCRIPTOR_HANDLE view, const FLOAT color[4],
                                                            UINT rect_count, const D3D12_RECT *rects)
{
    D12CommandList *list = impl(iface);
    const D12TargetView *t = D12TargetFrom(list->child.device, view);
    if (!list->open || !t || !t->view)
        return;
    VkClearColorValue value;
    for (UINT i = 0; i < 4; i++) {
        if (is_uint(t->format))
            value.uint32[i] = (UINT)color[i];
        else if (is_sint(t->format))
            value.int32[i] = (INT)color[i];
        else
            value.float32[i] = color[i];
    }
    if (rect_count && rects) {
        flush_pending_clears(list);
        VkClearAttachment clear = {VK_IMAGE_ASPECT_COLOR_BIT, 0, {.color = value}};
        clear_attachment_rects(list, t, &clear, rect_count, rects);
        return;
    }
    if (list->rendering)
        end_rendering(list);
    /* defer whole-view clears so begin_rendering folds them into LOAD_OP_CLEAR. */
    for (UINT i = 0; i < list->pending_clear_count; i++) {
        if (!list->pending_clears[i].is_depth && list->pending_clears[i].target.view == t->view) {
            list->pending_clears[i].color = value;
            memcpy(list->pending_clears[i].color_f, color, sizeof(list->pending_clears[i].color_f));
            return;
        }
        if (list->pending_clears[i].target.resource->image == t->resource->image) {
            flush_pending_clears(list);
            break;
        }
    }
    if (list->pending_clear_count == RTL_NUMBER_OF(list->pending_clears))
        flush_pending_clears(list);
    D12PendingClear *pc = &list->pending_clears[list->pending_clear_count++];
    memset(pc, 0, sizeof(*pc));
    pc->target = *t;
    pc->is_depth = FALSE;
    pc->color = value;
    memcpy(pc->color_f, color, sizeof(pc->color_f));
}

static void STDMETHODCALLTYPE list_clear_depth_stencil_view(ID3D12GraphicsCommandList10 *iface,
                                                            D3D12_CPU_DESCRIPTOR_HANDLE view, D3D12_CLEAR_FLAGS flags,
                                                            FLOAT depth, UINT8 stencil, UINT rect_count,
                                                            const D3D12_RECT *rects)
{
    D12CommandList *list = impl(iface);
    const D12TargetView *t = D12TargetFrom(list->child.device, view);
    if (!list->open || !t || !t->view)
        return;
    VkImageAspectFlags aspects = 0;
    if (flags & D3D12_CLEAR_FLAG_DEPTH)
        aspects |= VK_IMAGE_ASPECT_DEPTH_BIT;
    if (flags & D3D12_CLEAR_FLAG_STENCIL)
        aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;
    aspects &= t->range.aspectMask;
    if (!aspects)
        return;
    VkClearDepthStencilValue value = {depth, stencil};
    if (rect_count && rects) {
        flush_pending_clears(list);
        VkClearAttachment clear = {aspects, 0, {.depthStencil = value}};
        clear_attachment_rects(list, t, &clear, rect_count, rects);
        return;
    }
    if (list->rendering)
        end_rendering(list);
    D3D12_CLEAR_FLAGS clean_flags = (aspects & VK_IMAGE_ASPECT_DEPTH_BIT ? D3D12_CLEAR_FLAG_DEPTH : 0) |
                                    (aspects & VK_IMAGE_ASPECT_STENCIL_BIT ? D3D12_CLEAR_FLAG_STENCIL : 0);
    for (UINT i = 0; i < list->pending_clear_count; i++) {
        if (list->pending_clears[i].is_depth && list->pending_clears[i].target.view == t->view) {
            if (clean_flags & D3D12_CLEAR_FLAG_DEPTH)
                list->pending_clears[i].ds.depth = depth;
            if (clean_flags & D3D12_CLEAR_FLAG_STENCIL)
                list->pending_clears[i].ds.stencil = stencil;
            list->pending_clears[i].dflags |= clean_flags;
            return;
        }
        if (list->pending_clears[i].target.resource->image == t->resource->image) {
            flush_pending_clears(list);
            break;
        }
    }
    if (list->pending_clear_count == RTL_NUMBER_OF(list->pending_clears))
        flush_pending_clears(list);
    D12PendingClear *pc = &list->pending_clears[list->pending_clear_count++];
    memset(pc, 0, sizeof(*pc));
    pc->target = *t;
    pc->is_depth = TRUE;
    pc->dflags = clean_flags;
    pc->ds = value;
}

/* patterns of up to 16 bytes, filled a word at a time when the pattern fits in one. */
static void fill_pattern(
  D12CommandList *list,
  VkBuffer buffer,
  VkDeviceSize offset,
  VkDeviceSize size,
  const BYTE *pattern,
  UINT pattern_size
)
{
  D12Vk *vk = vk_of(list);
  VkDeviceSize aligned = size & ~3ull;
  if (!aligned)
    return;

  track_buffer_copy_write(list, buffer, offset, offset + aligned);
  UINT word;
  if (pattern_size <= 4 && 4 % pattern_size == 0) {
    BYTE w[4];
    for (UINT i = 0; i < 4; i++)
      w[i] = pattern[i % pattern_size];
    memcpy(&word, w, 4);
    list->copied = TRUE;
    vk->vkCmdFillBuffer(list->cmd, buffer, offset, aligned, word);
    return;
  }
  if (!(offset & 3) && (pattern_size == 8 || pattern_size == 12 || pattern_size == 16) &&
      !memcmp(pattern, pattern + 4, pattern_size - 4)) {
    memcpy(&word, pattern, sizeof(word));
    list->copied = TRUE;
    vk->vkCmdFillBuffer(list->cmd, buffer, offset, aligned, word);
    return;
  }

  BYTE chunk[4096];
  UINT chunk_size = sizeof(chunk) / pattern_size * pattern_size;
  for (UINT i = 0; i < chunk_size; i += pattern_size)
    memcpy(chunk + i, pattern, pattern_size);
  for (VkDeviceSize done = 0; done < aligned;) {
    VkDeviceSize n = D12_MIN((VkDeviceSize)chunk_size, aligned - done) & ~3ull;
    if (!n)
      break;
    list->copied = TRUE;
    vk->vkCmdUpdateBuffer(list->cmd, buffer, offset + done, n, chunk);
    done += n;
  }
}

/*
 * a storage image may not be a render target, so rectangles are cleared by filling rows of the packed value in
 * scratch memory once and copying them over each rectangle in bands of that many rows.
 */
static void clear_uav_rects(D12CommandList *list, const D12DescriptorInfo *info, const UINT *uints,
                            const FLOAT *floats, UINT rect_count, const D3D12_RECT *rects)
{
    D12Resource *r = info->resource;
    BYTE pattern[16];
    UINT size, ints[4];
    if (!uints && (is_uint(info->format) || is_sint(info->format))) {
        for (UINT i = 0; i < 4; i++)
            ints[i] = is_uint(info->format) ? (UINT)floats[i] : (UINT)(INT)floats[i];
        uints = ints, floats = nullptr;
    }
    if (!D3dPackClear(info->format, uints, uints ? nullptr : floats, pattern, &size))
        return;
    UINT mip = info->range.baseMipLevel;
    BOOL volume = r->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    LONG width = (LONG)D12_MAX(r->desc.Width >> mip, 1ull), height = (LONG)D12_MAX(r->desc.Height >> mip, 1u);
    UINT depth = volume ? D12_MAX((UINT)r->desc.DepthOrArraySize >> mip, 1u) : 1;
    UINT widest = 0;
    for (UINT i = 0; i < rect_count; i++)
        widest = D12_MAX(widest, (UINT)D12_MAX(D12_MIN(rects[i].right, width) - D12_MAX(rects[i].left, 0), 0));
    if (!widest)
        return;
    UINT rows = D12_MAX(65536 / (widest * size), 1u);
    VkDeviceAddress address;
    VkBuffer buffer;
    VkDeviceSize offset;
    UINT64 bytes = ((UINT64)widest * rows * size + 3) & ~3ull;
    if (!D12ScratchAlloc(list->allocator, bytes, 16, ~0u, &address) ||
        !scratch_buffer(list->allocator, address, &buffer, &offset))
        return;
    fill_pattern(list, buffer, offset, bytes, pattern, size);
    transfer_barrier(list);
    for (UINT i = 0; i < rect_count; i++) {
        LONG left = D12_MAX(rects[i].left, 0), top = D12_MAX(rects[i].top, 0);
        LONG right = D12_MIN(rects[i].right, width), bottom = D12_MIN(rects[i].bottom, height);
        if (right <= left || bottom <= top)
            continue;
        for (LONG y = top; y < bottom; y += (LONG)rows)
            for (UINT z = 0; z < depth; z++) {
                VkBufferImageCopy region = {offset, (UINT)(right - left), 0};
                region.imageSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, mip,
                                                                     info->range.baseArrayLayer,
                                                                     volume ? 1 : info->range.layerCount};
                region.imageOffset = (VkOffset3D){left, y, (INT)z};
                region.imageExtent = (VkExtent3D){(UINT)(right - left), (UINT)D12_MIN((LONG)rows, bottom - y), 1};
                list->copied = TRUE;
                vk_of(list)->vkCmdCopyBufferToImage(list->cmd, buffer, r->image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
            }
    }
}

static void clear_uav(D12CommandList *list, D3D12_CPU_DESCRIPTOR_HANDLE cpu, const UINT *uints, const FLOAT *floats,
                      UINT rect_count, const D3D12_RECT *rects)
{
    const D12DescriptorInfo *info = D12DescriptorInfoFrom(list->child.device, cpu);
    if (!list->open || !info || !info->resource)
        return;
    end_rendering(list);
    D12FlushBarriers(list);
    D12Resource *r = info->resource;
    /* feedback maps clear to nothing sampled, whatever the values. */
    static const UINT none_min[4] = {0xFF}, none_used[4] = {};
    if (D12IsFeedback(r->desc.Format)) {
        uints = r->desc.Format == DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE ? none_min : none_used;
        floats = nullptr;
        rect_count = 0;
    }
    if (r->buffer) {
        BYTE pattern[16];
        UINT size = 4;
        if (info->format == VK_FORMAT_R32_UINT || info->format == VK_FORMAT_UNDEFINED) {
            UINT v = uints ? uints[0] : (UINT)floats[0];
            memcpy(pattern, &v, 4);
        } else if (!D3dPackClear(info->format, uints, floats, pattern, &size)) {
            return;
        }
        fill_pattern(list, r->buffer, r->offset + info->offset, info->size, pattern, size);
        return;
    }
    VkClearColorValue value;
    for (UINT i = 0; i < 4; i++) {
        if (uints)
            value.uint32[i] = uints[i];
        else if (is_uint(info->format))
            value.uint32[i] = (UINT)floats[i];
        else if (is_sint(info->format))
            value.int32[i] = (INT)floats[i];
        else
            value.float32[i] = floats[i];
    }
    /* uint clears of non-integer formats write the raw bits of the values, as the format stores them. */
    if (uints && !is_uint(info->format) && !is_sint(info->format)) {
        BYTE packed[16];
        UINT size;
        if (D3dPackClear(info->format, uints, nullptr, packed, &size))
            D3dClearValueOfBits(info->format, packed, &value);
    }
    VkImageSubresourceRange range = info->range;
    if (rect_count && rects) {
        clear_uav_rects(list, info, uints, floats, rect_count, rects);
        return;
    }
    if (!image_clear_value(r, info->format, uints, floats, &value))
        return;
    list->copied = TRUE;
    vk_of(list)->vkCmdClearColorImage(list->cmd, r->image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &range);
}

static void STDMETHODCALLTYPE list_clear_uav_uint(ID3D12GraphicsCommandList10 *iface, D3D12_GPU_DESCRIPTOR_HANDLE gpu,
                                                  D3D12_CPU_DESCRIPTOR_HANDLE cpu, ID3D12Resource *resource,
                                                  const UINT values[4], UINT rect_count, const D3D12_RECT *rects)
{
    clear_uav(impl(iface), cpu, values, nullptr, rect_count, rects);
}

static void STDMETHODCALLTYPE list_clear_uav_float(ID3D12GraphicsCommandList10 *iface, D3D12_GPU_DESCRIPTOR_HANDLE gpu,
                                                   D3D12_CPU_DESCRIPTOR_HANDLE cpu, ID3D12Resource *resource,
                                                   const FLOAT values[4], UINT rect_count, const D3D12_RECT *rects)
{
    clear_uav(impl(iface), cpu, nullptr, values, rect_count, rects);
}

/*
 * images whose contents a discard or an aliased use left undefined enter the general layout again from undefined, as
 * vulkan wants of memory another image wrote. the gpu resets their compression state then: left as the other image
 * wrote it, it shows as corrupt blocks.
 */
/* subresources first to first + count, or all of them for count ~0u. */
static void reinit_subresources(D12CommandList *list, const D12Resource *resource, UINT first, UINT count)
{
    UINT total = D12SubresourceCount(resource);
    if (count == ~0u || (first == 0 && count >= total)) {
        queue_img_reinit(list, resource,
                         (VkImageSubresourceRange){resource->aspect, 0, VK_REMAINING_MIP_LEVELS, 0,
                                                   VK_REMAINING_ARRAY_LAYERS});
        return;
    }
    for (UINT i = first; i < first + count && i < total; i++) {
        VkImageSubresourceLayers l = subresource_layers(resource, i);
        queue_img_reinit(list, resource, (VkImageSubresourceRange){l.aspectMask, l.mipLevel, 1, l.baseArrayLayer, 1});
    }
}

/* an enhanced barrier's range: a subresource index when it names no mips, every subresource for ~0u. */
static void reinit_range(D12CommandList *list, const D12Resource *resource, const D3D12_BARRIER_SUBRESOURCE_RANGE *range)
{
    if (!range->NumMipLevels) {
        reinit_subresources(list, resource, range->IndexOrFirstMipLevel,
                            range->IndexOrFirstMipLevel == ~0u ? ~0u : 1);
        return;
    }
    for (UINT plane = range->FirstPlane; plane < range->FirstPlane + D12_MAX(range->NumPlanes, 1u); plane++)
        queue_img_reinit(list, resource,
                         (VkImageSubresourceRange){D12PlaneAspect(resource, plane), range->IndexOrFirstMipLevel,
                                                   range->NumMipLevels, range->FirstArraySlice,
                                                   D12_MAX(range->NumArraySlices, 1u)});
}

static BOOL image_needs_reinit(const D12Resource *r)
{
  if (!r || !r->image || r->committed)
    return FALSE;
  if (r->shared_image && !__atomic_load_n(&r->shared_image->aliased, __ATOMIC_ACQUIRE))
    return FALSE;
  return TRUE;
}

/* discard is a content-lifetime hint; all images remain in GENERAL layout, and aliasing ownership switches use aliasing/enhanced barriers. */
static void STDMETHODCALLTYPE list_discard_resource(ID3D12GraphicsCommandList10 *iface, ID3D12Resource *resource,
                                                    const D3D12_DISCARD_REGION *region)
{
    (void)iface;
    (void)resource;
    (void)region;
}

/* ------------------------------------------------------------------ barriers */

static VkPipelineStageFlags2 shader_stages(D12Device *device)
{
    VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    if (device->has_geometry)
        stages |= VK_PIPELINE_STAGE_2_GEOMETRY_SHADER_BIT;
    if (device->has_tessellation)
        stages |= VK_PIPELINE_STAGE_2_TESSELLATION_CONTROL_SHADER_BIT |
                  VK_PIPELINE_STAGE_2_TESSELLATION_EVALUATION_SHADER_BIT;
    if (device->has_mesh)
        stages |= VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT | VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT;
    if (device->has_rt_pipeline)
        stages |= VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR;
    return stages;
}

/*
 * the stages and accesses a resource state covers, including the vulkan commands mime runs for it: clears and
 * copies are transfers, uav clears included. common, or a state with unknown bits, covers every command.
 */
static void state_scope_ex(D12Device *device, UINT state, BOOL is_image, BOOL has_copy,
                           VkPipelineStageFlags2 *stages, VkAccessFlags2 *access)
{
    const UINT known = 0x3FFF | D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE |
                       D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE;
    VkPipelineStageFlags2 shaders = shader_stages(device), s = 0;
    VkAccessFlags2 a = 0;
    if (!state || (state & ~known)) {
        *stages |= VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        *access |= VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        return;
    }
    if (state & D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER) {
        s |= VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT | shaders;
        a |= VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT;
    }
    if (state & D3D12_RESOURCE_STATE_INDEX_BUFFER) {
        s |= VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT;
        a |= VK_ACCESS_2_INDEX_READ_BIT;
    }
    if (state & D3D12_RESOURCE_STATE_RENDER_TARGET) {
        s |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        a |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        if (has_copy) {
            s |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
            a |= VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
        }
    }
    if (state & D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
        s |= shaders;
        a |= VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
        if (has_copy) {
            s |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
            a |= VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
        }
    }
    if (state & (D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_DEPTH_READ)) {
        s |= VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        a |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    }
    if (state & D3D12_RESOURCE_STATE_DEPTH_WRITE) {
        a |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        if (has_copy) {
            s |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
            a |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
        }
    }
    if (state & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) {
        s |= shaders & ~VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        a |= VK_ACCESS_2_SHADER_READ_BIT;
        /* acceleration structure build inputs are buffers in this state. */
        if (device->has_rt && !is_image)
            s |= VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
    }
    if (state & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) {
        s |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        a |= VK_ACCESS_2_SHADER_READ_BIT;
    }
    if (state & D3D12_RESOURCE_STATE_STREAM_OUT) {
        s |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        a |= VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
        if (device->has_transform_feedback) {
            s |= VK_PIPELINE_STAGE_2_TRANSFORM_FEEDBACK_BIT_EXT;
            a |= VK_ACCESS_2_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_2_TRANSFORM_FEEDBACK_COUNTER_READ_BIT_EXT |
                 VK_ACCESS_2_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT;
        }
    }
    /* indirect arguments and predicates: read by draws, command generation and mime's compute shaders. */
    if (state & D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT) {
        s |= VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
             VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        a |= VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT;
        if (device->has_conditional) {
            s |= VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT;
            a |= VK_ACCESS_2_CONDITIONAL_RENDERING_READ_BIT_EXT;
        }
        if (device->has_dgc) {
            s |= VK_PIPELINE_STAGE_2_COMMAND_PREPROCESS_BIT_EXT;
            a |= VK_ACCESS_2_COMMAND_PREPROCESS_READ_BIT_EXT;
        }
    }
    if (state & (D3D12_RESOURCE_STATE_COPY_DEST | D3D12_RESOURCE_STATE_RESOLVE_DEST)) {
        s |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        a |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
    }
    if (state & (D3D12_RESOURCE_STATE_COPY_SOURCE | D3D12_RESOURCE_STATE_RESOLVE_SOURCE)) {
        s |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        a |= VK_ACCESS_2_TRANSFER_READ_BIT;
    }
    if (state & D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE) {
        if (device->vrs_tier >= D3D12_VARIABLE_SHADING_RATE_TIER_2) {
            s |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR;
            a |= VK_ACCESS_2_FRAGMENT_SHADING_RATE_ATTACHMENT_READ_BIT_KHR;
        } else {
            s |= VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            a |= VK_ACCESS_2_MEMORY_READ_BIT;
        }
    }
    if (state & D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE) {
        s |= shaders;
        a |= VK_ACCESS_2_SHADER_READ_BIT;
        if (device->has_rt) {
            s |= VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                 VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_COPY_BIT_KHR;
            a |= VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        }
    }
    *stages |= s;
    *access |= a;
}

/*
 * every image stays in the general layout, so barriers only order memory, all of a call's in one: a transition
 * from the work of the state before to that of the state after, a uav barrier between view and acceleration
 * structure work, an aliasing barrier between all work.
 */
static void STDMETHODCALLTYPE list_resource_barrier(ID3D12GraphicsCommandList10 *iface, UINT count,
                                                    const D3D12_RESOURCE_BARRIER *barriers)
{
    D12CommandList *list = impl(iface);
    if (!list->open || !count)
        return;
    D12Device *device = list->child.device;
    VkMemoryBarrier2 b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    const UINT known = 0x3FFF | D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE |
                       D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE;
    const UINT write_states = D3D12_RESOURCE_STATE_RENDER_TARGET | D3D12_RESOURCE_STATE_UNORDERED_ACCESS |
                              D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_STREAM_OUT |
                              D3D12_RESOURCE_STATE_COPY_DEST | D3D12_RESOURCE_STATE_RESOLVE_DEST;
    const VkAccessFlags2 write_access =
        VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT |
        VK_ACCESS_2_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_2_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT |
        VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    /* Queuing this barrier emits outstanding clears as transfers. */
    BOOL transfers = list->copied || list->pending_clear_count;
    for (UINT i = 0; i < count; i++) {
        const D3D12_RESOURCE_BARRIER *r = &barriers[i];
        if (r->Flags & D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY)
            continue;
        if (r->Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
            D12Resource *before = D12ResourceFrom(r->Aliasing.pResourceBefore);
            D12Resource *after = D12ResourceFrom(r->Aliasing.pResourceAfter);
            /* only placed resources aliasing a different overlapping image need an undefined->general metadata reset. */
            if (image_needs_reinit(after) && (!before || before->image != after->image))
                reinit_subresources(list, after, 0, ~0u);
            b.srcStageMask |= VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            b.srcAccessMask |= VK_ACCESS_2_MEMORY_WRITE_BIT;
            b.dstStageMask |= VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            b.dstAccessMask |= VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
            continue;
        }
        switch (r->Type) {
        case D3D12_RESOURCE_BARRIER_TYPE_TRANSITION: {
            UINT before = r->Transition.StateBefore, after = r->Transition.StateAfter;
            D12Resource *res = D12ResourceFrom(r->Transition.pResource);
            BOOL is_img = res && res->image != VK_NULL_HANDLE;
            BOOL before_ro = before && !(before & ~known) && !(before & write_states);
            BOOL after_ro = after && !(after & ~known) && !(after & write_states);
            if (before_ro && after_ro)
                break;
            /* decay from read-only to COMMON needs no barrier; promotion from COMMON to read-only syncs copies and decayed buffers. */
            if (before_ro && !after)
                break;
            if (!before && after_ro) {
                if (transfers || !is_img) {
                    b.srcStageMask |= transfers
                      ? (VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT | VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT)
                      : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                    b.srcAccessMask |= !is_img ? VK_ACCESS_2_MEMORY_WRITE_BIT : VK_ACCESS_2_TRANSFER_WRITE_BIT;
                    state_scope_ex(device, after, is_img, FALSE, &b.dstStageMask, &b.dstAccessMask);
                }
                break;
            }
            if (!before && !after_ro) {
                if (transfers || !is_img) {
                    b.srcStageMask |= VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                    b.srcAccessMask |= !is_img ? VK_ACCESS_2_MEMORY_WRITE_BIT : VK_ACCESS_2_TRANSFER_WRITE_BIT;
                }
                else {
                    b.srcStageMask |= VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                }
                state_scope_ex(device, after, is_img, TRUE, &b.dstStageMask, &b.dstAccessMask);
                break;
            }
            state_scope_ex(device, before, is_img, transfers, &b.srcStageMask,
                           &b.srcAccessMask);
            state_scope_ex(device, after, is_img, TRUE, &b.dstStageMask, &b.dstAccessMask);
            break;
        }
        case D3D12_RESOURCE_BARRIER_TYPE_UAV: {
            D12Resource *res = D12ResourceFrom(r->UAV.pResource);
            BOOL is_img = res && res->image != VK_NULL_HANDLE;
            if (!list->gfx_uav_dirty && !transfers) {
                /* consecutive compute UAV barriers need only a fast compute-to-compute memory barrier;
                 * visibility to any subsequent graphics/RT draw is deferred until prepare_draw/list_close. */
                b.srcStageMask |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
                b.srcAccessMask |= VK_ACCESS_2_SHADER_WRITE_BIT;
                b.dstStageMask |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
                b.dstAccessMask |= VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT;
                if (list->type == D3D12_COMMAND_LIST_TYPE_DIRECT)
                    list->cs_uav_needs_gfx = TRUE;
            }
            else {
                UINT mask = D3D12_RESOURCE_STATE_UNORDERED_ACCESS |
                            (is_img ? 0 : D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
                state_scope_ex(device, mask, is_img, transfers, &b.srcStageMask, &b.srcAccessMask);
                state_scope_ex(device, mask, is_img, TRUE, &b.dstStageMask, &b.dstAccessMask);
            }
            break;
        }
        default:
            state_scope_ex(device, 0, FALSE, TRUE, &b.srcStageMask, &b.srcAccessMask);
            state_scope_ex(device, 0, FALSE, TRUE, &b.dstStageMask, &b.dstAccessMask);
            break;
        }
    }
    if (!b.srcStageMask)
        return;
    b.srcAccessMask &= write_access;
    if (!b.srcAccessMask)
        b.dstAccessMask = 0;
    queue_mem_barrier(list, b.srcStageMask, b.srcAccessMask, b.dstStageMask, b.dstAccessMask);
}

/* vulkan stages for enhanced barrier sync scopes, including the commands mime runs for them. */
static VkPipelineStageFlags2 sync_stages(D12Device *device, UINT sync)
{
    VkPipelineStageFlags2 shaders = shader_stages(device), s = 0;
    if (sync & (D3D12_BARRIER_SYNC_ALL | D3D12_BARRIER_SYNC_VIDEO_DECODE | D3D12_BARRIER_SYNC_VIDEO_PROCESS |
                D3D12_BARRIER_SYNC_VIDEO_ENCODE | D3D12_BARRIER_SYNC_SPLIT))
        return VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    if (sync & D3D12_BARRIER_SYNC_DRAW)
        s |= VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    if (sync & D3D12_BARRIER_SYNC_INDEX_INPUT)
        s |= VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT;
    if (sync & D3D12_BARRIER_SYNC_VERTEX_SHADING) {
        s |= VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT | (shaders & ~(VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                                                                           VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                                                                           VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR));
        if (device->has_transform_feedback)
            s |= VK_PIPELINE_STAGE_2_TRANSFORM_FEEDBACK_BIT_EXT;
    }
    if (sync & D3D12_BARRIER_SYNC_PIXEL_SHADING) {
        s |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        if (device->vrs_tier >= D3D12_VARIABLE_SHADING_RATE_TIER_2)
            s |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR;
    }
    if (sync & D3D12_BARRIER_SYNC_DEPTH_STENCIL)
        s |= VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT |
             VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    if (sync & D3D12_BARRIER_SYNC_RENDER_TARGET)
        s |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    if (sync & D3D12_BARRIER_SYNC_COMPUTE_SHADING)
        s |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    if ((sync & D3D12_BARRIER_SYNC_RAYTRACING) && device->has_rt_pipeline)
        s |= VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR;
    if (sync & (D3D12_BARRIER_SYNC_COPY | D3D12_BARRIER_SYNC_RESOLVE | D3D12_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW))
        s |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    /* indirect arguments and predicates: read by draws, command generation and mime's compute shaders. */
    if (sync & D3D12_BARRIER_SYNC_EXECUTE_INDIRECT) {
        s |= VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
             VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        if (device->has_conditional)
            s |= VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT;
        if (device->has_dgc)
            s |= VK_PIPELINE_STAGE_2_COMMAND_PREPROCESS_BIT_EXT;
    }
    if (sync & D3D12_BARRIER_SYNC_ALL_SHADING)
        s |= shaders;
    if (sync & D3D12_BARRIER_SYNC_NON_PIXEL_SHADING)
        s |= shaders & ~VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    if (device->has_rt && (sync & (D3D12_BARRIER_SYNC_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO |
                                   D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE |
                                   D3D12_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE)))
        s |= VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
             VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_COPY_BIT_KHR | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    return s;
}

/* accesses that write. */
#define WRITE_ACCESSES                                                                                                 \
    (D3D12_BARRIER_ACCESS_RENDER_TARGET | D3D12_BARRIER_ACCESS_UNORDERED_ACCESS |                                      \
     D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE | D3D12_BARRIER_ACCESS_STREAM_OUTPUT | D3D12_BARRIER_ACCESS_COPY_DEST |  \
     D3D12_BARRIER_ACCESS_RESOLVE_DEST | D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE |                \
     D3D12_BARRIER_ACCESS_VIDEO_DECODE_WRITE | D3D12_BARRIER_ACCESS_VIDEO_PROCESS_WRITE |                              \
     D3D12_BARRIER_ACCESS_VIDEO_ENCODE_WRITE)

/*
 * folds one enhanced barrier into a memory barrier: the scopes come from its syncs, and its writes are made
 * available as a whole and visible to every later access, since images stay in the general layout. a split
 * barrier only takes effect at its end, waiting for everything before.
 */
static void add_enhanced(D12Device *device, VkMemoryBarrier2 *b, UINT sync_before, UINT sync_after,
                         UINT access_before, UINT access_after)
{
    if (sync_after == (UINT)D3D12_BARRIER_SYNC_SPLIT)
        return;
    BOOL before_writes = !(access_before & D3D12_BARRIER_ACCESS_NO_ACCESS) &&
                         (access_before == D3D12_BARRIER_ACCESS_COMMON || (access_before & WRITE_ACCESSES));
    BOOL after_writes = !(access_after & D3D12_BARRIER_ACCESS_NO_ACCESS) &&
                        (access_after == D3D12_BARRIER_ACCESS_COMMON || (access_after & WRITE_ACCESSES));
    if (!before_writes && !after_writes)
        return;
    VkPipelineStageFlags2 src = sync_stages(device, sync_before), dst = sync_stages(device, sync_after);
    b->srcStageMask |= src;
    b->dstStageMask |= dst;
    if (src && before_writes)
        b->srcAccessMask |= VK_ACCESS_2_MEMORY_WRITE_BIT;
    if (dst && !(access_after & D3D12_BARRIER_ACCESS_NO_ACCESS))
        b->dstAccessMask |= VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
}

static void STDMETHODCALLTYPE list_barrier(ID3D12GraphicsCommandList10 *iface, UINT32 count,
                                           const D3D12_BARRIER_GROUP *groups)
{
    D12CommandList *list = impl(iface);
    if (!list->open || !count || !groups)
        return;
    D12Device *device = list->child.device;
    VkMemoryBarrier2 b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    for (UINT32 g = 0; g < count; g++) {
        for (UINT32 i = 0; i < groups[g].NumBarriers; i++) {
            switch (groups[g].Type) {
            case D3D12_BARRIER_TYPE_GLOBAL: {
                const D3D12_GLOBAL_BARRIER *x = &groups[g].pGlobalBarriers[i];
                add_enhanced(device, &b, x->SyncBefore, x->SyncAfter, x->AccessBefore, x->AccessAfter);
                break;
            }
            case D3D12_BARRIER_TYPE_TEXTURE: {
                const D3D12_TEXTURE_BARRIER *x = &groups[g].pTextureBarriers[i];
                add_enhanced(device, &b, x->SyncBefore, x->SyncAfter, x->AccessBefore, x->AccessAfter);
                D12Resource *r = D12ResourceFrom(x->pResource);
                if (image_needs_reinit(r) && (UINT)x->SyncAfter != (UINT)D3D12_BARRIER_SYNC_SPLIT &&
                    (x->LayoutBefore == D3D12_BARRIER_LAYOUT_UNDEFINED || (x->Flags & D3D12_TEXTURE_BARRIER_FLAG_DISCARD)))
                    reinit_range(list, r, &x->Subresources);
                break;
            }
            case D3D12_BARRIER_TYPE_BUFFER: {
                const D3D12_BUFFER_BARRIER *x = &groups[g].pBufferBarriers[i];
                add_enhanced(device, &b, x->SyncBefore, x->SyncAfter, x->AccessBefore, x->AccessAfter);
                break;
            }
            default:
                add_enhanced(device, &b, D3D12_BARRIER_SYNC_ALL, D3D12_BARRIER_SYNC_ALL, 0, 0);
                break;
            }
        }
    }
    if (!b.srcStageMask && !b.dstStageMask)
        return;
    if (!b.srcStageMask)
        b.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
    if (!b.srcAccessMask)
        b.dstAccessMask = 0;
    queue_mem_barrier(list, b.srcStageMask, b.srcAccessMask, b.dstStageMask, b.dstAccessMask);
}

/* ------------------------------------------------------------------ root signatures and arguments */

static void STDMETHODCALLTYPE list_set_descriptor_heaps(ID3D12GraphicsCommandList10 *iface, UINT count,
                                                        ID3D12DescriptorHeap *const *heaps)
{
    D12CommandList *list = impl(iface);
    for (UINT i = 0; i < count; i++) {
        D12DescriptorHeap *heap = D12DescriptorHeapFrom(heaps[i]);
        if (!heap || !(heap->desc.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE))
            continue;
        UINT which = heap->desc.Type == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
        if (list->heaps[which] != heap) {
            list->heaps[which] = heap;
            list->heaps_dirty = TRUE;
        }
    }
}

static void STDMETHODCALLTYPE list_set_compute_root_signature(ID3D12GraphicsCommandList10 *iface,
                                                              ID3D12RootSignature *root)
{
    set_root_signature(impl(iface), TRUE, root);
}

static void STDMETHODCALLTYPE list_set_graphics_root_signature(ID3D12GraphicsCommandList10 *iface,
                                                               ID3D12RootSignature *root)
{
    set_root_signature(impl(iface), FALSE, root);
}

static void STDMETHODCALLTYPE list_set_compute_root_descriptor_table(ID3D12GraphicsCommandList10 *iface, UINT index,
                                                                     D3D12_GPU_DESCRIPTOR_HANDLE base)
{
    set_root_table(impl(iface), TRUE, index, base);
}

static void STDMETHODCALLTYPE list_set_graphics_root_descriptor_table(ID3D12GraphicsCommandList10 *iface, UINT index,
                                                                      D3D12_GPU_DESCRIPTOR_HANDLE base)
{
    set_root_table(impl(iface), FALSE, index, base);
}

static void STDMETHODCALLTYPE list_set_compute_root_32bit_constant(ID3D12GraphicsCommandList10 *iface, UINT index,
                                                                   UINT data, UINT offset)
{
    set_root_words(impl(iface), TRUE, index, offset, 1, &data);
}

static void STDMETHODCALLTYPE list_set_graphics_root_32bit_constant(ID3D12GraphicsCommandList10 *iface, UINT index,
                                                                    UINT data, UINT offset)
{
    set_root_words(impl(iface), FALSE, index, offset, 1, &data);
}

static void STDMETHODCALLTYPE list_set_compute_root_32bit_constants(ID3D12GraphicsCommandList10 *iface, UINT index,
                                                                    UINT count, const void *data, UINT offset)
{
    set_root_words(impl(iface), TRUE, index, offset, count, data);
}

static void STDMETHODCALLTYPE list_set_graphics_root_32bit_constants(ID3D12GraphicsCommandList10 *iface, UINT index,
                                                                     UINT count, const void *data, UINT offset)
{
    set_root_words(impl(iface), FALSE, index, offset, count, data);
}

static void STDMETHODCALLTYPE list_set_compute_root_view(ID3D12GraphicsCommandList10 *iface, UINT index,
                                                         D3D12_GPU_VIRTUAL_ADDRESS address)
{
    set_root_address(impl(iface), TRUE, index, address);
}

static void STDMETHODCALLTYPE list_set_graphics_root_view(ID3D12GraphicsCommandList10 *iface, UINT index,
                                                          D3D12_GPU_VIRTUAL_ADDRESS address)
{
    set_root_address(impl(iface), FALSE, index, address);
}

/* ------------------------------------------------------------------ queries and predication */

void D12BeginQuery(D12CommandList *list, D12QueryHeap *heap, D3D12_QUERY_TYPE type, UINT index);
void D12EndQuery(D12CommandList *list, D12QueryHeap *heap, D3D12_QUERY_TYPE type, UINT index);
void D12ResolveQueries(D12CommandList *list, D12QueryHeap *heap, D3D12_QUERY_TYPE type, UINT start, UINT count,
                       D12Resource *dst, UINT64 offset);

static void STDMETHODCALLTYPE list_begin_query(ID3D12GraphicsCommandList10 *iface, ID3D12QueryHeap *heap,
                                               D3D12_QUERY_TYPE type, UINT index)
{
    D12CommandList *list = impl(iface);
    if (list->open && heap)
        D12BeginQuery(list, D12QueryHeapFrom(heap), type, index);
}

static void STDMETHODCALLTYPE list_end_query(ID3D12GraphicsCommandList10 *iface, ID3D12QueryHeap *heap,
                                             D3D12_QUERY_TYPE type, UINT index)
{
    D12CommandList *list = impl(iface);
    if (list->open && heap)
        D12EndQuery(list, D12QueryHeapFrom(heap), type, index);
}

static void STDMETHODCALLTYPE list_resolve_query_data(
  ID3D12GraphicsCommandList10 *iface,
  ID3D12QueryHeap *heap,
  D3D12_QUERY_TYPE type,
  UINT start,
  UINT count,
  ID3D12Resource *dst,
  UINT64 offset
)
{
  D12CommandList *list = impl(iface);
  D12Resource *d = D12ResourceFrom(dst);
  if (!list->open || !heap || !d || !d->buffer || !count)
    return;
  D12QueryHeap *q = D12QueryHeapFrom(heap);
  if (start > q->desc.Count || count > q->desc.Count - start)
    return;
  UINT stride = 8;
  if (type == D3D12_QUERY_TYPE_PIPELINE_STATISTICS)
    stride = sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS);
  else if (type >= D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0 &&
           type <= D3D12_QUERY_TYPE_SO_STATISTICS_STREAM3)
    stride = sizeof(D3D12_QUERY_DATA_SO_STATISTICS);
  UINT64 bytes = (UINT64)count * stride;
  if (offset > d->desc.Width || bytes > d->desc.Width - offset || d->offset > UINT64_MAX - offset - bytes)
    return;

  end_rendering(list);
  D12FlushBarriers(list);
  track_buffer_copy_write(list, d->buffer, d->offset + offset, d->offset + offset + bytes);
  list->copied = TRUE;
  D12ResolveQueries(list, q, type, start, count, d, offset);
}

/* uses vulkan conditional rendering, which reads the predicate's low 32 bits. */
static void STDMETHODCALLTYPE list_set_predication(ID3D12GraphicsCommandList10 *iface, ID3D12Resource *buffer,
                                                   UINT64 offset, D3D12_PREDICATION_OP op)
{
    D12CommandList *list = impl(iface);
    D12Device *device = list->child.device;
    if (!list->open || !device->has_conditional)
        return;
    end_rendering(list);
    D12FlushBarriers(list);
    if (list->predicated) {
        device->vk.vkCmdEndConditionalRenderingEXT(list->cmd);
        list->predicated = FALSE;
    }
    D12Resource *r = D12ResourceFrom(buffer);
    if (!r || !r->buffer)
        return;
    VkConditionalRenderingBeginInfoEXT info = {VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT};
    info.buffer = r->buffer;
    info.offset = r->offset + offset;
    info.flags = op == D3D12_PREDICATION_OP_NOT_EQUAL_ZERO ? VK_CONDITIONAL_RENDERING_INVERTED_BIT_EXT : 0;
    device->vk.vkCmdBeginConditionalRenderingEXT(list->cmd, &info);
    list->predicated = TRUE;
}

static void STDMETHODCALLTYPE list_set_marker(ID3D12GraphicsCommandList10 *iface, UINT metadata, const void *data,
                                              UINT size)
{
}

static void STDMETHODCALLTYPE list_end_event(ID3D12GraphicsCommandList10 *iface) {}

/* ------------------------------------------------------------------ indirect */

static VkPipeline prepare_rays(D12CommandList *list);

/*
 * device generated commands from the argument buffer, each changing root arguments, vertex or index buffers before
 * its draw or dispatch. root arguments are push constants and direct3d addresses are vulkan addresses, so the
 * arguments are read as they are. the state they change is undefined afterwards, so the next draw or dispatch sets
 * it again.
 */
static void generated_commands(D12CommandList *list, D12CommandSignature *signature, D12Resource *args,
                               UINT64 arguments_offset, UINT max_count, D12Resource *counts, UINT64 count_offset)
{
    D12Device *device = list->child.device;
    D12Vk *vk = &device->vk;
    BOOL rays = (signature->stages & VK_SHADER_STAGE_RAYGEN_BIT_KHR) != 0;
    BOOL compute = rays || signature->stages == VK_SHADER_STAGE_COMPUTE_BIT;
    VkGeneratedCommandsPipelineInfoEXT pipeline = {VK_STRUCTURE_TYPE_GENERATED_COMMANDS_PIPELINE_INFO_EXT};
    if (rays) {
        if (!(pipeline.pipeline = prepare_rays(list)))
            return;
    } else {
        if (compute ? !prepare_dispatch(list) : !prepare_draw(list))
            return;
        pipeline.pipeline = list->pipeline->pipeline;
    }
    VkGeneratedCommandsMemoryRequirementsInfoEXT req_info = {
        VK_STRUCTURE_TYPE_GENERATED_COMMANDS_MEMORY_REQUIREMENTS_INFO_EXT, &pipeline};
    req_info.indirectCommandsLayout = signature->layout;
    req_info.maxSequenceCount = max_count;
    VkMemoryRequirements2 req = {VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
    vk->vkGetGeneratedCommandsMemoryRequirementsEXT(vk->device, &req_info, &req);
    VkDeviceAddress preprocess = 0;
    if (req.memoryRequirements.size &&
        !D12ScratchAlloc(list->allocator, req.memoryRequirements.size, req.memoryRequirements.alignment,
                         req.memoryRequirements.memoryTypeBits, &preprocess)) {
        D12Log("d3d12: no memory for generated commands");
        return;
    }
    VkGeneratedCommandsInfoEXT info = {VK_STRUCTURE_TYPE_GENERATED_COMMANDS_INFO_EXT, &pipeline};
    info.shaderStages = signature->stages;
    info.indirectCommandsLayout = signature->layout;
    info.indirectAddress = args->va + arguments_offset;
    UINT64 avail_args = arguments_offset < args->desc.Width ? args->desc.Width - arguments_offset : 0;
    UINT64 want_args = (UINT64)signature->stride * max_count;
    info.indirectAddressSize = D12_MIN(want_args, avail_args);
    info.preprocessAddress = preprocess;
    info.preprocessSize = req.memoryRequirements.size;
    info.maxSequenceCount = max_count;
    if (counts)
        info.sequenceCountAddress = counts->va + count_offset;
    vk->vkCmdExecuteGeneratedCommandsEXT(list->cmd, VK_FALSE, &info);
    D12RootState *s = compute ? &list->compute : &list->graphics;
    s->push_dirty = TRUE;
    list->pushed_compute = -1;
    if (!compute) {
        list->vb_dirty = ~0u;
        list->ib_dirty = TRUE;
    }
}

static void STDMETHODCALLTYPE list_execute_indirect(ID3D12GraphicsCommandList10 *iface,
                                                    ID3D12CommandSignature *signature_iface, UINT max_count,
                                                    ID3D12Resource *arguments, UINT64 arguments_offset,
                                                    ID3D12Resource *count, UINT64 count_offset)
{
    D12CommandList *list = impl(iface);
    D12CommandSignature *signature = D12CommandSignatureFrom(signature_iface);
    D12Resource *args = D12ResourceFrom(arguments), *counts = D12ResourceFrom(count);
    if (!list->open || !signature || !args || !args->buffer || !max_count)
        return;
    D12Vk *vk = vk_of(list);
    const D3D12_INDIRECT_ARGUMENT_DESC *last = &signature->args[signature->arg_count - 1];
    if (signature->layout && (signature->arg_count > 1 || (counts && last->Type == D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH))) {
        generated_commands(list, signature, args, arguments_offset, max_count, counts, count_offset);
        return;
    }
    if (counts && last->Type == D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH) {
        D12Log("d3d12: counted dispatch requires generated commands");
        return;
    }
    if (signature->arg_count != 1) {
        D12Log("d3d12: command signatures changing state per command are not supported without generated commands");
        return;
    }
    VkDeviceSize offset = args->offset + arguments_offset;
    switch (last->Type) {
    case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW:
        if (!prepare_draw(list))
            return;
        if (counts)
            vk->vkCmdDrawIndirectCount(list->cmd, args->buffer, offset, counts->buffer, counts->offset + count_offset,
                                       max_count, signature->stride);
        else
            vk->vkCmdDrawIndirect(list->cmd, args->buffer, offset, max_count, signature->stride);
        break;
    case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED:
        if (!list->ib.BufferLocation || !prepare_draw(list))
            return;
        if (counts)
            vk->vkCmdDrawIndexedIndirectCount(list->cmd, args->buffer, offset, counts->buffer,
                                              counts->offset + count_offset, max_count, signature->stride);
        else
            vk->vkCmdDrawIndexedIndirect(list->cmd, args->buffer, offset, max_count, signature->stride);
        break;
    case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH:
        if (!list->pipeline || !list->pipeline->mesh || !prepare_draw(list))
            return;
        if (counts)
            vk->vkCmdDrawMeshTasksIndirectCountEXT(list->cmd, args->buffer, offset, counts->buffer,
                                                   counts->offset + count_offset, max_count, signature->stride);
        else
            vk->vkCmdDrawMeshTasksIndirectEXT(list->cmd, args->buffer, offset, max_count, signature->stride);
        break;
    case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH:
        if (!prepare_dispatch(list))
            return;
        /* a guess: the count buffer is not read, every command up to the maximum runs. */
        for (UINT i = 0; i < max_count; i++)
            vk->vkCmdDispatchIndirect(list->cmd, args->buffer, offset + (VkDeviceSize)i * signature->stride);
        break;
    case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS: {
        /* the arguments match VkTraceRaysIndirectCommand2KHR, limited to the count by a copy. */
        VkDeviceAddress at = args->va + arguments_offset;
        VkDeviceSize stride = signature->stride;
        if (counts) {
            VkDeviceAddress limited;
            if (!list->open || !D12ScratchAlloc(list->allocator, (UINT64)max_count * sizeof(D3D12_DISPATCH_RAYS_DESC), 16,
                                                ~0u, &limited))
                return;
            end_rendering(list);
            D12FlushBarriers(list);
            D12LimitRays(list->child.device, list->cmd, at, signature->stride, max_count, counts->va + count_offset,
                         limited);
            list->bound_cs = VK_NULL_HANDLE;
            list->pushed_compute = -1;
            list->compute.sets_dirty = list->compute.push_dirty = TRUE;
            barrier(list);
            at = limited;
            stride = sizeof(D3D12_DISPATCH_RAYS_DESC);
        }
        if (!prepare_rays(list))
            return;
        for (UINT i = 0; i < max_count; i++)
            vk->vkCmdTraceRaysIndirect2KHR(list->cmd, at + i * stride);
        break;
    }
    default:
        D12Log("d3d12: indirect argument type %u is not supported", last->Type);
        break;
    }
}

/* ------------------------------------------------------------------ newer list methods */

static void atomic_copy(D12CommandList *list, ID3D12Resource *dst, UINT64 dst_offset, ID3D12Resource *src,
                        UINT64 src_offset, UINT64 size)
{
    D12Resource *d = D12ResourceFrom(dst), *s = D12ResourceFrom(src);
    if (!list->open || !d || !s || !d->buffer || !s->buffer)
        return;
    end_rendering(list);
    D12FlushBarriers(list);
    VkBufferCopy region = {s->offset + src_offset, d->offset + dst_offset, size};
    copy_buffer(list, s->buffer, d->buffer, &region);
}

static void STDMETHODCALLTYPE list_atomic_copy_uint(ID3D12GraphicsCommandList10 *iface, ID3D12Resource *dst,
                                                    UINT64 dst_offset, ID3D12Resource *src, UINT64 src_offset,
                                                    UINT dependencies, ID3D12Resource *const *resources,
                                                    const void *ranges)
{
    atomic_copy(impl(iface), dst, dst_offset, src, src_offset, 4);
}

static void STDMETHODCALLTYPE list_atomic_copy_uint64(ID3D12GraphicsCommandList10 *iface, ID3D12Resource *dst,
                                                      UINT64 dst_offset, ID3D12Resource *src, UINT64 src_offset,
                                                      UINT dependencies, ID3D12Resource *const *resources,
                                                      const void *ranges)
{
    atomic_copy(impl(iface), dst, dst_offset, src, src_offset, 8);
}

static void STDMETHODCALLTYPE list_set_sample_positions(ID3D12GraphicsCommandList10 *iface, UINT samples, UINT pixels,
                                                        const void *positions)
{
}

static void STDMETHODCALLTYPE list_set_view_instance_mask(ID3D12GraphicsCommandList10 *iface, UINT mask) {}

/* each parameter is a destination address and a value. */
static void STDMETHODCALLTYPE list_write_buffer_immediate(ID3D12GraphicsCommandList10 *iface, UINT count,
                                                          const void *parameters, const void *modes)
{
    D12CommandList *list = impl(iface);
    if (!list->open)
        return;
    end_rendering(list);
    D12FlushBarriers(list);
    const BYTE *p = parameters;
    for (UINT i = 0; i < count; i++, p += 16) {
        D3D12_GPU_VIRTUAL_ADDRESS address;
        UINT value;
        memcpy(&address, p, 8);
        memcpy(&value, p + 8, 4);
        VkBuffer buffer;
        VkDeviceSize offset;
        if (D12AddressLookup(list->child.device, address, &buffer, &offset, nullptr)) {
            track_buffer_copy_write(list, buffer, offset, offset + 4);
            list->copied = TRUE;
            vk_of(list)->vkCmdUpdateBuffer(list->cmd, buffer, offset, 4, &value);
        }
    }
}

static void STDMETHODCALLTYPE list_set_protected_session(ID3D12GraphicsCommandList10 *iface, void *session) {}

/* sets the targets, clears them as asked, and resolves them at the end. */
static void STDMETHODCALLTYPE list_begin_render_pass(ID3D12GraphicsCommandList10 *iface, UINT count,
                                                     const D3D12_RENDER_PASS_RENDER_TARGET_DESC *targets,
                                                     const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC *depth,
                                                     D3D12_RENDER_PASS_FLAGS flags)
{
    D12CommandList *list = impl(iface);
    D3D12_CPU_DESCRIPTOR_HANDLE handles[8];
    count = D12_MIN(count, 8u);
    for (UINT i = 0; i < count; i++)
        handles[i] = targets[i].cpuDescriptor;
    list_om_set_render_targets(iface, count, handles, FALSE, depth ? &depth->cpuDescriptor : nullptr);
    list->pass_active = TRUE;
    for (UINT i = 0; i < count; i++) {
        list->pass_rtv_clear_pending[i] = FALSE;
        UINT t = targets[i].BeginningAccess.Type;
        if (t == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR) {
            list->pass_rtv_load[i] = VK_ATTACHMENT_LOAD_OP_CLEAR;
            const D12TargetView *tv = i < list->rtv_count ? &list->rtv[i] : nullptr;
            const FLOAT *col = targets[i].BeginningAccess.Clear.ClearValue.Color;
            for (UINT k = 0; k < 4; k++) {
                if (tv && is_uint(tv->format))
                    list->pass_rtv_clear[i].uint32[k] = (UINT)col[k];
                else if (tv && is_sint(tv->format))
                    list->pass_rtv_clear[i].int32[k] = (INT)col[k];
                else
                    list->pass_rtv_clear[i].float32[k] = col[k];
            }
            list->pass_rtv_clear_pending[i] = TRUE;
        } else if (t == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_DISCARD) {
            list->pass_rtv_load[i] = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        } else {
            list->pass_rtv_load[i] = VK_ATTACHMENT_LOAD_OP_LOAD;
        }
    }
    list->pass_dsv_load = VK_ATTACHMENT_LOAD_OP_LOAD;
    list->pass_stencil_load = VK_ATTACHMENT_LOAD_OP_LOAD;
    list->pass_dsv_clear_pending = FALSE;
    list->pass_stencil_clear_pending = FALSE;
    if (depth) {
        list->pass_dsv_handle = depth->cpuDescriptor;
        UINT dt = depth->DepthBeginningAccess.Type, st = depth->StencilBeginningAccess.Type;
        if (dt == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR) {
            list->pass_dsv_load = VK_ATTACHMENT_LOAD_OP_CLEAR;
            list->pass_dsv_clear.depth = depth->DepthBeginningAccess.Clear.ClearValue.DepthStencil.Depth;
            list->pass_dsv_clear_pending = TRUE;
        } else if (dt == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_DISCARD) {
            list->pass_dsv_load = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        }
        if (st == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR) {
            list->pass_stencil_load = VK_ATTACHMENT_LOAD_OP_CLEAR;
            list->pass_dsv_clear.stencil = depth->StencilBeginningAccess.Clear.ClearValue.DepthStencil.Stencil;
            list->pass_stencil_clear_pending = TRUE;
        } else if (st == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_DISCARD) {
            list->pass_stencil_load = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        }
    }
    memcpy(list->pass_targets, targets, count * sizeof(*targets));
    list->pass_count = count;
}

static void STDMETHODCALLTYPE list_end_render_pass(ID3D12GraphicsCommandList10 *iface)
{
    D12CommandList *list = impl(iface);
    end_rendering(list);
    /* flush any clear-only attachments that had no draw inside the render pass. */
    for (UINT i = 0; i < list->pass_count; i++) {
        if (list->pass_rtv_clear_pending[i]) {
            list->pass_rtv_clear_pending[i] = FALSE;
            list_clear_render_target_view(iface, list->pass_targets[i].cpuDescriptor,
                                          list->pass_targets[i].BeginningAccess.Clear.ClearValue.Color, 0, nullptr);
        }
    }
    if ((list->pass_dsv_clear_pending || list->pass_stencil_clear_pending) && list->has_dsv) {
        D3D12_CLEAR_FLAGS flags = (list->pass_dsv_clear_pending ? D3D12_CLEAR_FLAG_DEPTH : 0) |
                                  (list->pass_stencil_clear_pending ? D3D12_CLEAR_FLAG_STENCIL : 0);
        list->pass_dsv_clear_pending = FALSE;
        list->pass_stencil_clear_pending = FALSE;
        list_clear_depth_stencil_view(iface, list->pass_dsv_handle, flags, list->pass_dsv_clear.depth,
                                      (UINT8)list->pass_dsv_clear.stencil, 0, nullptr);
    }
    list->pass_active = FALSE;
    for (UINT i = 0; i < list->pass_count; i++) {
        const D3D12_RENDER_PASS_ENDING_ACCESS *e = &list->pass_targets[i].EndingAccess;
        if (e->Type != D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_RESOLVE)
            continue;
        for (UINT k = 0; k < e->Resolve.SubresourceCount; k++) {
            const D3D12_RENDER_PASS_ENDING_ACCESS_RESOLVE_SUBRESOURCE_PARAMETERS *p = &e->Resolve.pSubresourceParameters[k];
            resolve(list, D12ResourceFrom(e->Resolve.pDstResource), p->DstSubresource, p->DstX, p->DstY,
                    D12ResourceFrom(e->Resolve.pSrcResource), p->SrcSubresource, &p->SrcRect);
        }
    }
    list->pass_count = 0;
}

static void STDMETHODCALLTYPE list_meta_command(ID3D12GraphicsCommandList10 *iface, void *command, const void *data,
                                                SIZE_T size)
{
}

static void track_postbuild_info_write(
  D12CommandList *list,
  const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC *desc,
  UINT count
)
{
  if (!desc || !count)
    return;
  UINT stride = desc->InfoType ==
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_SERIALIZATION
    ? 16 : 8;
  VkBuffer buffer;
  VkDeviceSize offset;
  if (D12AddressLookup(
    list->child.device, desc->DestBuffer, &buffer, &offset, nullptr
  )) {
    track_buffer_copy_write(
      list, buffer, offset, offset + (VkDeviceSize)count * stride
    );
  }
}

static void STDMETHODCALLTYPE list_build_acceleration_structure(
    ID3D12GraphicsCommandList10 *iface, const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC *desc, UINT count,
    const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC *postbuild)
{
    D12CommandList *list = impl(iface);
    D12Device *device = list->child.device;
    if (!list->open || !desc || !device->has_rt)
        return;
    end_rendering(list);
    if (list->cs_uav_needs_gfx) {
        queue_mem_barrier(list, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT,
                          VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                          VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);
        list->cs_uav_needs_gfx = FALSE;
    }
    D12FlushBarriers(list);
    list->gfx_uav_dirty = TRUE;
    D12BuildAccelerationStructure(device, list->cmd, desc);
    if (!count || !postbuild)
        return;
    /* postbuild info needs the finished build. */
    barrier(list);
    list->copied = TRUE;
    for (UINT i = 0; i < count; i++) {
        track_postbuild_info_write(list, &postbuild[i], 1);
        D12EmitPostbuildInfo(list->allocator, list->cmd, &postbuild[i], 1, &desc->DestAccelerationStructureData);
    }
}

static void STDMETHODCALLTYPE list_emit_postbuild_info(
    ID3D12GraphicsCommandList10 *iface, const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC *desc,
    UINT count, const D3D12_GPU_VIRTUAL_ADDRESS *src)
{
    D12CommandList *list = impl(iface);
    if (!list->open || !desc || !src || !list->child.device->has_rt)
        return;
    end_rendering(list);
    D12FlushBarriers(list);
    track_postbuild_info_write(list, desc, count);
    D12EmitPostbuildInfo(list->allocator, list->cmd, desc, count, src);
    list->copied = TRUE;
}

static void STDMETHODCALLTYPE list_copy_acceleration_structure(ID3D12GraphicsCommandList10 *iface,
                                                               D3D12_GPU_VIRTUAL_ADDRESS dst,
                                                               D3D12_GPU_VIRTUAL_ADDRESS src, UINT mode)
{
    D12CommandList *list = impl(iface);
    if (!list->open || !list->child.device->has_rt)
        return;
    end_rendering(list);
    if (list->cs_uav_needs_gfx) {
        queue_mem_barrier(list, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT,
                          VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_COPY_BIT_KHR,
                          VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);
        list->cs_uav_needs_gfx = FALSE;
    }
    D12FlushBarriers(list);
    list->gfx_uav_dirty = TRUE;
    D12CopyAccelerationStructure(list->child.device, list->cmd, dst, src, mode);
}

static void STDMETHODCALLTYPE list_set_pipeline_state1(ID3D12GraphicsCommandList10 *iface, ID3D12StateObject *state)
{
    D12CommandList *list = impl(iface);
    if (list->open)
        list->rt_state = D12StateObjectFrom(state);
}

/* binds the ray tracing pipeline and compute root arguments, returns VK_NULL_HANDLE if there is no pipeline. */
static VkPipeline prepare_rays(D12CommandList *list)
{
    VkPipeline pipeline = list->rt_state ? D12StateObjectPipeline(list->rt_state) : VK_NULL_HANDLE;
    if (!list->open || !pipeline || !list->compute.root)
        return VK_NULL_HANDLE;
    D12Vk *vk = vk_of(list);
    end_rendering(list);
    if (list->cs_uav_needs_gfx) {
        queue_mem_barrier(list, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT,
                          VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR,
                          VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
        list->cs_uav_needs_gfx = FALSE;
    }
    copy_fence(list);
    D12FlushBarriers(list);
    list->gfx_uav_dirty = TRUE;
    if (list->bound_rt != pipeline) {
        vk->vkCmdBindPipeline(list->cmd, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, pipeline);
        list->bound_rt = pipeline;
    }
    bind_sets(list, TRUE);
    set_offsets(list, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, list->compute.root);
    push_root(list, TRUE);
    vk->vkCmdSetRayTracingPipelineStackSizeKHR(list->cmd, (UINT32)D12StateObjectStackSize(list->rt_state));
    return pipeline;
}

/* shader tables map directly. the ray generation record is a region of one record. */
static void STDMETHODCALLTYPE list_dispatch_rays(ID3D12GraphicsCommandList10 *iface, const D3D12_DISPATCH_RAYS_DESC *desc)
{
    D12CommandList *list = impl(iface);
    if (!desc || !desc->Width || !desc->Height || !desc->Depth || !prepare_rays(list))
        return;
    D12Vk *vk = vk_of(list);
    VkStridedDeviceAddressRegionKHR raygen = {desc->RayGenerationShaderRecord.StartAddress,
                                              desc->RayGenerationShaderRecord.SizeInBytes,
                                              desc->RayGenerationShaderRecord.SizeInBytes};
    VkStridedDeviceAddressRegionKHR miss = {desc->MissShaderTable.StartAddress, desc->MissShaderTable.StrideInBytes,
                                            desc->MissShaderTable.SizeInBytes};
    VkStridedDeviceAddressRegionKHR hit = {desc->HitGroupTable.StartAddress, desc->HitGroupTable.StrideInBytes,
                                           desc->HitGroupTable.SizeInBytes};
    VkStridedDeviceAddressRegionKHR callable = {desc->CallableShaderTable.StartAddress,
                                                desc->CallableShaderTable.StrideInBytes,
                                                desc->CallableShaderTable.SizeInBytes};
    vk->vkCmdTraceRaysKHR(list->cmd, &raygen, &miss, &hit, &callable, desc->Width, desc->Height, desc->Depth);
}

static void STDMETHODCALLTYPE list_rs_set_shading_rate(ID3D12GraphicsCommandList10 *iface, UINT rate,
                                                       const UINT *combiners)
{
    D12CommandList *list = impl(iface);
    UINT c0 = combiners ? combiners[0] : D3D12_SHADING_RATE_COMBINER_PASSTHROUGH;
    UINT c1 = combiners ? combiners[1] : D3D12_SHADING_RATE_COMBINER_PASSTHROUGH;
    if (list->shading_rate == rate && list->rate_combiners[0] == c0 && list->rate_combiners[1] == c1)
        return;
    list->shading_rate = rate;
    list->rate_combiners[0] = c0;
    list->rate_combiners[1] = c1;
    list->rate_dirty = TRUE;
}

/* the image is a rendering attachment, so rendering restarts with it. */
static void STDMETHODCALLTYPE list_rs_set_shading_rate_image(ID3D12GraphicsCommandList10 *iface, ID3D12Resource *image)
{
    D12CommandList *list = impl(iface);
    D12Resource *r = D12ResourceFrom(image);
    if (r && (!r->image || !(r->usage & VK_IMAGE_USAGE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR)))
        r = nullptr;
    if (r != list->rate_image) {
        list->rate_image = r;
        list->targets_dirty = TRUE;
    }
}

static void STDMETHODCALLTYPE list_dispatch_mesh(ID3D12GraphicsCommandList10 *iface, UINT x, UINT y, UINT z)
{
    D12CommandList *list = impl(iface);
    if (!x || !y || !z || !list->pipeline || !list->pipeline->mesh || !prepare_draw(list))
        return;
    vk_of(list)->vkCmdDrawMeshTasksEXT(list->cmd, x, y, z);
}

static void STDMETHODCALLTYPE list_set_program(ID3D12GraphicsCommandList10 *iface, const void *desc) {}

/* ------------------------------------------------------------------ bundles */

/*
 * a bundle records its calls and the executing list replays them, so like direct3d it inherits that list's root
 * signatures, arguments and heaps, and leaves its own state behind.
 */
enum {
    CALL_DRAW,
    CALL_DRAW_INDEXED,
    CALL_DISPATCH,
    CALL_DISPATCH_MESH,
    CALL_TOPOLOGY,
    CALL_BLEND_FACTOR,
    CALL_STENCIL_REF,
    CALL_FRONT_BACK_STENCIL_REF,
    CALL_DEPTH_BOUNDS,
    CALL_DEPTH_BIAS,
    CALL_STRIP_CUT,
    CALL_PIPELINE,
    CALL_HEAPS,
    CALL_ROOT_SIGNATURE,
    CALL_ROOT_TABLE,
    CALL_ROOT_CONSTANTS,
    CALL_ROOT_VIEW,
    CALL_INDEX_BUFFER,
    CALL_VERTEX_BUFFERS,
    CALL_EXECUTE_INDIRECT,
    CALL_STATE_OBJECT,
    CALL_DISPATCH_RAYS,
};

typedef struct BundleCall {
    UINT op;
    /* in bytes, header included. */
    UINT size;
    /* compute bind point for root calls. */
    UINT compute;
    UINT count;
    UINT64 a[6];
} BundleCall;

/* extra is room for bytes after the call. NULL when out of memory. */
static BundleCall *record(D12CommandList *list, UINT op, UINT extra)
{
    if (!list->recording)
        return nullptr;
    SIZE_T size = D12_ALIGN(sizeof(BundleCall) + extra, 8);
    if (list->call_size + size > list->call_capacity) {
        SIZE_T capacity = D12_MAX(list->call_capacity * 2, list->call_size + size + 4096);
        BYTE *calls = list->calls ? HeapReAlloc(GetProcessHeap(), 0, list->calls, capacity)
                                  : HeapAlloc(GetProcessHeap(), 0, capacity);
        if (!calls) {
            list->error = E_OUTOFMEMORY;
            return nullptr;
        }
        list->calls = calls;
        list->call_capacity = capacity;
    }
    BundleCall *call = (BundleCall *)(list->calls + list->call_size);
    memset(call, 0, sizeof(*call));
    call->op = op;
    call->size = (UINT)size;
    list->call_size += size;
    return call;
}

static void STDMETHODCALLTYPE bundle_draw_instanced(ID3D12GraphicsCommandList10 *iface, UINT vertices, UINT instances,
                                                    UINT start_vertex, UINT start_instance)
{
    BundleCall *c = record(impl(iface), CALL_DRAW, 0);
    if (c)
        c->a[0] = vertices, c->a[1] = instances, c->a[2] = start_vertex, c->a[3] = start_instance;
}

static void STDMETHODCALLTYPE bundle_draw_indexed_instanced(ID3D12GraphicsCommandList10 *iface, UINT indices,
                                                            UINT instances, UINT start_index, INT base_vertex,
                                                            UINT start_instance)
{
    BundleCall *c = record(impl(iface), CALL_DRAW_INDEXED, 0);
    if (c)
        c->a[0] = indices, c->a[1] = instances, c->a[2] = start_index, c->a[3] = (UINT)base_vertex,
        c->a[4] = start_instance;
}

static void STDMETHODCALLTYPE bundle_dispatch(ID3D12GraphicsCommandList10 *iface, UINT x, UINT y, UINT z)
{
    BundleCall *c = record(impl(iface), CALL_DISPATCH, 0);
    if (c)
        c->a[0] = x, c->a[1] = y, c->a[2] = z;
}

static void STDMETHODCALLTYPE bundle_dispatch_mesh(ID3D12GraphicsCommandList10 *iface, UINT x, UINT y, UINT z)
{
    BundleCall *c = record(impl(iface), CALL_DISPATCH_MESH, 0);
    if (c)
        c->a[0] = x, c->a[1] = y, c->a[2] = z;
}

static void STDMETHODCALLTYPE bundle_set_pipeline_state1(ID3D12GraphicsCommandList10 *iface, ID3D12StateObject *state)
{
    BundleCall *c = record(impl(iface), CALL_STATE_OBJECT, 0);
    if (c)
        c->a[0] = (ULONG_PTR)state;
}

static void STDMETHODCALLTYPE bundle_dispatch_rays(ID3D12GraphicsCommandList10 *iface, const D3D12_DISPATCH_RAYS_DESC *desc)
{
    BundleCall *c = desc ? record(impl(iface), CALL_DISPATCH_RAYS, sizeof(*desc)) : nullptr;
    if (c)
        memcpy(c + 1, desc, sizeof(*desc));
}

static void STDMETHODCALLTYPE bundle_ia_set_primitive_topology(ID3D12GraphicsCommandList10 *iface,
                                                               D3D_PRIMITIVE_TOPOLOGY t)
{
    BundleCall *c = record(impl(iface), CALL_TOPOLOGY, 0);
    if (c)
        c->a[0] = t;
}

static void STDMETHODCALLTYPE bundle_om_set_blend_factor(ID3D12GraphicsCommandList10 *iface, const FLOAT factor[4])
{
    BundleCall *c = record(impl(iface), CALL_BLEND_FACTOR, 16);
    if (c) {
        c->count = factor != nullptr;
        if (factor)
            memcpy(c + 1, factor, 16);
    }
}

static void STDMETHODCALLTYPE bundle_om_set_stencil_ref(ID3D12GraphicsCommandList10 *iface, UINT ref)
{
    BundleCall *c = record(impl(iface), CALL_STENCIL_REF, 0);
    if (c)
        c->a[0] = ref;
}

static void STDMETHODCALLTYPE bundle_om_set_front_and_back_stencil_ref(ID3D12GraphicsCommandList10 *iface,
                                                                       UINT front, UINT back)
{
    BundleCall *c = record(impl(iface), CALL_FRONT_BACK_STENCIL_REF, 0);
    if (c)
        c->a[0] = front, c->a[1] = back;
}

static void STDMETHODCALLTYPE bundle_om_set_depth_bounds(ID3D12GraphicsCommandList10 *iface, FLOAT min, FLOAT max)
{
    BundleCall *c = record(impl(iface), CALL_DEPTH_BOUNDS, 8);
    if (c) {
        FLOAT v[2] = {min, max};
        memcpy(c + 1, v, 8);
    }
}

static void STDMETHODCALLTYPE bundle_rs_set_depth_bias(ID3D12GraphicsCommandList10 *iface, FLOAT bias, FLOAT clamp,
                                                       FLOAT slope)
{
    BundleCall *c = record(impl(iface), CALL_DEPTH_BIAS, 12);
    if (c) {
        FLOAT v[3] = {bias, clamp, slope};
        memcpy(c + 1, v, 12);
    }
}

static void STDMETHODCALLTYPE bundle_ia_set_strip_cut(ID3D12GraphicsCommandList10 *iface,
                                                      D3D12_INDEX_BUFFER_STRIP_CUT_VALUE value)
{
    BundleCall *c = record(impl(iface), CALL_STRIP_CUT, 0);
    if (c)
        c->a[0] = value;
}

static void STDMETHODCALLTYPE bundle_set_pipeline_state(ID3D12GraphicsCommandList10 *iface, ID3D12PipelineState *state)
{
    BundleCall *c = record(impl(iface), CALL_PIPELINE, 0);
    if (c)
        c->a[0] = (UINT64)(ULONG_PTR)state;
}

static void STDMETHODCALLTYPE bundle_set_descriptor_heaps(ID3D12GraphicsCommandList10 *iface, UINT count,
                                                          ID3D12DescriptorHeap *const *heaps)
{
    BundleCall *c = record(impl(iface), CALL_HEAPS, 0);
    if (c) {
        c->count = D12_MIN(count, 2u);
        for (UINT i = 0; i < c->count; i++)
            c->a[i] = (UINT64)(ULONG_PTR)heaps[i];
    }
}

static void bundle_root_signature(ID3D12GraphicsCommandList10 *iface, BOOL compute, ID3D12RootSignature *root)
{
    BundleCall *c = record(impl(iface), CALL_ROOT_SIGNATURE, 0);
    if (c)
        c->compute = compute, c->a[0] = (UINT64)(ULONG_PTR)root;
}

static void STDMETHODCALLTYPE bundle_set_compute_root_signature(ID3D12GraphicsCommandList10 *iface,
                                                                ID3D12RootSignature *root)
{
    bundle_root_signature(iface, TRUE, root);
}

static void STDMETHODCALLTYPE bundle_set_graphics_root_signature(ID3D12GraphicsCommandList10 *iface,
                                                                 ID3D12RootSignature *root)
{
    bundle_root_signature(iface, FALSE, root);
}

static void bundle_root_table(ID3D12GraphicsCommandList10 *iface, BOOL compute, UINT index,
                              D3D12_GPU_DESCRIPTOR_HANDLE base)
{
    BundleCall *c = record(impl(iface), CALL_ROOT_TABLE, 0);
    if (c)
        c->compute = compute, c->a[0] = index, c->a[1] = base.ptr;
}

static void STDMETHODCALLTYPE bundle_set_compute_root_descriptor_table(ID3D12GraphicsCommandList10 *iface, UINT index,
                                                                       D3D12_GPU_DESCRIPTOR_HANDLE base)
{
    bundle_root_table(iface, TRUE, index, base);
}

static void STDMETHODCALLTYPE bundle_set_graphics_root_descriptor_table(ID3D12GraphicsCommandList10 *iface, UINT index,
                                                                        D3D12_GPU_DESCRIPTOR_HANDLE base)
{
    bundle_root_table(iface, FALSE, index, base);
}

static void bundle_root_constants(ID3D12GraphicsCommandList10 *iface, BOOL compute, UINT index, UINT count,
                                  const void *data, UINT offset)
{
    BundleCall *c = record(impl(iface), CALL_ROOT_CONSTANTS, count * 4);
    if (c) {
        c->compute = compute, c->count = count, c->a[0] = index, c->a[1] = offset;
        memcpy(c + 1, data, count * 4);
    }
}

static void STDMETHODCALLTYPE bundle_set_compute_root_32bit_constant(ID3D12GraphicsCommandList10 *iface, UINT index,
                                                                     UINT data, UINT offset)
{
    bundle_root_constants(iface, TRUE, index, 1, &data, offset);
}

static void STDMETHODCALLTYPE bundle_set_graphics_root_32bit_constant(ID3D12GraphicsCommandList10 *iface, UINT index,
                                                                      UINT data, UINT offset)
{
    bundle_root_constants(iface, FALSE, index, 1, &data, offset);
}

static void STDMETHODCALLTYPE bundle_set_compute_root_32bit_constants(ID3D12GraphicsCommandList10 *iface, UINT index,
                                                                      UINT count, const void *data, UINT offset)
{
    bundle_root_constants(iface, TRUE, index, count, data, offset);
}

static void STDMETHODCALLTYPE bundle_set_graphics_root_32bit_constants(ID3D12GraphicsCommandList10 *iface, UINT index,
                                                                       UINT count, const void *data, UINT offset)
{
    bundle_root_constants(iface, FALSE, index, count, data, offset);
}

static void bundle_root_view(ID3D12GraphicsCommandList10 *iface, BOOL compute, UINT index,
                             D3D12_GPU_VIRTUAL_ADDRESS address)
{
    BundleCall *c = record(impl(iface), CALL_ROOT_VIEW, 0);
    if (c)
        c->compute = compute, c->a[0] = index, c->a[1] = address;
}

static void STDMETHODCALLTYPE bundle_set_compute_root_view(ID3D12GraphicsCommandList10 *iface, UINT index,
                                                           D3D12_GPU_VIRTUAL_ADDRESS address)
{
    bundle_root_view(iface, TRUE, index, address);
}

static void STDMETHODCALLTYPE bundle_set_graphics_root_view(ID3D12GraphicsCommandList10 *iface, UINT index,
                                                            D3D12_GPU_VIRTUAL_ADDRESS address)
{
    bundle_root_view(iface, FALSE, index, address);
}

static void STDMETHODCALLTYPE bundle_ia_set_index_buffer(ID3D12GraphicsCommandList10 *iface,
                                                         const D3D12_INDEX_BUFFER_VIEW *view)
{
    BundleCall *c = record(impl(iface), CALL_INDEX_BUFFER, sizeof(*view));
    if (c) {
        c->count = view != nullptr;
        if (view)
            memcpy(c + 1, view, sizeof(*view));
    }
}

static void STDMETHODCALLTYPE bundle_ia_set_vertex_buffers(ID3D12GraphicsCommandList10 *iface, UINT start, UINT count,
                                                           const D3D12_VERTEX_BUFFER_VIEW *views)
{
    count = D12_MIN(count, (UINT)D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT);
    BundleCall *c = record(impl(iface), CALL_VERTEX_BUFFERS, count * sizeof(*views));
    if (c) {
        c->count = count, c->a[0] = start, c->a[1] = views != nullptr;
        if (views)
            memcpy(c + 1, views, count * sizeof(*views));
    }
}

static void STDMETHODCALLTYPE bundle_execute_indirect(ID3D12GraphicsCommandList10 *iface,
                                                      ID3D12CommandSignature *signature, UINT max_count,
                                                      ID3D12Resource *arguments, UINT64 arguments_offset,
                                                      ID3D12Resource *count, UINT64 count_offset)
{
    BundleCall *c = record(impl(iface), CALL_EXECUTE_INDIRECT, 0);
    if (c)
        c->a[0] = (UINT64)(ULONG_PTR)signature, c->a[1] = max_count, c->a[2] = (UINT64)(ULONG_PTR)arguments,
        c->a[3] = arguments_offset, c->a[4] = (UINT64)(ULONG_PTR)count, c->a[5] = count_offset;
}

static HRESULT bundle_begin(D12CommandList *list, D12CommandAllocator *allocator, D12PipelineState *initial)
{
    if (list->recording || !allocator || allocator->type != D3D12_COMMAND_LIST_TYPE_BUNDLE)
        return E_INVALIDARG;
    if (list->allocator != allocator) {
        allocator->iface.lpVtbl->AddRef(&allocator->iface);
        if (list->allocator)
            list->allocator->iface.lpVtbl->Release(&list->allocator->iface);
        list->allocator = allocator;
    }
    list->recording = TRUE;
    list->error = S_OK;
    list->call_size = 0;
    list->bundle_initial = initial;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE bundle_close(ID3D12GraphicsCommandList10 *iface)
{
    D12CommandList *list = impl(iface);
    if (!list->recording)
        return E_FAIL;
    list->recording = FALSE;
    return list->error;
}

static HRESULT STDMETHODCALLTYPE bundle_reset(ID3D12GraphicsCommandList10 *iface, ID3D12CommandAllocator *allocator,
                                              ID3D12PipelineState *initial)
{
    return bundle_begin(impl(iface), D12AllocatorFrom(allocator), D12PipelineFrom(initial));
}

static void STDMETHODCALLTYPE bundle_clear_state(ID3D12GraphicsCommandList10 *iface, ID3D12PipelineState *state) {}

/* replays the bundle's calls on the executing list. */
static void STDMETHODCALLTYPE list_execute_bundle(ID3D12GraphicsCommandList10 *iface, ID3D12GraphicsCommandList *bundle_iface)
{
    D12CommandList *list = impl(iface), *bundle = bundle_iface ? impl((ID3D12GraphicsCommandList10 *)bundle_iface) : nullptr;
    if (!list->open || !bundle || bundle->type != D3D12_COMMAND_LIST_TYPE_BUNDLE || bundle->recording)
        return;
    const struct ID3D12GraphicsCommandList10Vtbl *v = iface->lpVtbl;
    if (bundle->bundle_initial)
        v->SetPipelineState(iface, &bundle->bundle_initial->iface);
    for (SIZE_T at = 0; at + sizeof(BundleCall) <= bundle->call_size;) {
        const BundleCall *c = (const BundleCall *)(bundle->calls + at);
        const void *extra = c + 1;
        at += c->size;
        switch (c->op) {
        case CALL_DRAW: v->DrawInstanced(iface, (UINT)c->a[0], (UINT)c->a[1], (UINT)c->a[2], (UINT)c->a[3]); break;
        case CALL_DRAW_INDEXED:
            v->DrawIndexedInstanced(iface, (UINT)c->a[0], (UINT)c->a[1], (UINT)c->a[2], (INT)(UINT)c->a[3],
                                    (UINT)c->a[4]);
            break;
        case CALL_DISPATCH: v->Dispatch(iface, (UINT)c->a[0], (UINT)c->a[1], (UINT)c->a[2]); break;
        case CALL_DISPATCH_MESH: v->DispatchMesh(iface, (UINT)c->a[0], (UINT)c->a[1], (UINT)c->a[2]); break;
        case CALL_TOPOLOGY: v->IASetPrimitiveTopology(iface, (D3D_PRIMITIVE_TOPOLOGY)c->a[0]); break;
        case CALL_BLEND_FACTOR: v->OMSetBlendFactor(iface, c->count ? extra : nullptr); break;
        case CALL_STENCIL_REF: v->OMSetStencilRef(iface, (UINT)c->a[0]); break;
        case CALL_FRONT_BACK_STENCIL_REF: v->OMSetFrontAndBackStencilRef(iface, (UINT)c->a[0], (UINT)c->a[1]); break;
        case CALL_DEPTH_BOUNDS: {
            FLOAT b[2];
            memcpy(b, extra, 8);
            v->OMSetDepthBounds(iface, b[0], b[1]);
            break;
        }
        case CALL_DEPTH_BIAS: {
            FLOAT b[3];
            memcpy(b, extra, 12);
            v->RSSetDepthBias(iface, b[0], b[1], b[2]);
            break;
        }
        case CALL_STRIP_CUT: v->IASetIndexBufferStripCutValue(iface, (D3D12_INDEX_BUFFER_STRIP_CUT_VALUE)c->a[0]); break;
        case CALL_PIPELINE: v->SetPipelineState(iface, (ID3D12PipelineState *)(ULONG_PTR)c->a[0]); break;
        case CALL_HEAPS: {
            ID3D12DescriptorHeap *heaps[2] = {(ID3D12DescriptorHeap *)(ULONG_PTR)c->a[0],
                                              (ID3D12DescriptorHeap *)(ULONG_PTR)c->a[1]};
            v->SetDescriptorHeaps(iface, c->count, heaps);
            break;
        }
        case CALL_ROOT_SIGNATURE:
            if (c->compute)
                v->SetComputeRootSignature(iface, (ID3D12RootSignature *)(ULONG_PTR)c->a[0]);
            else
                v->SetGraphicsRootSignature(iface, (ID3D12RootSignature *)(ULONG_PTR)c->a[0]);
            break;
        case CALL_ROOT_TABLE: {
            D3D12_GPU_DESCRIPTOR_HANDLE base = {c->a[1]};
            if (c->compute)
                v->SetComputeRootDescriptorTable(iface, (UINT)c->a[0], base);
            else
                v->SetGraphicsRootDescriptorTable(iface, (UINT)c->a[0], base);
            break;
        }
        case CALL_ROOT_CONSTANTS:
            if (c->compute)
                v->SetComputeRoot32BitConstants(iface, (UINT)c->a[0], c->count, extra, (UINT)c->a[1]);
            else
                v->SetGraphicsRoot32BitConstants(iface, (UINT)c->a[0], c->count, extra, (UINT)c->a[1]);
            break;
        case CALL_ROOT_VIEW:
            if (c->compute)
                v->SetComputeRootConstantBufferView(iface, (UINT)c->a[0], c->a[1]);
            else
                v->SetGraphicsRootConstantBufferView(iface, (UINT)c->a[0], c->a[1]);
            break;
        case CALL_INDEX_BUFFER: v->IASetIndexBuffer(iface, c->count ? extra : nullptr); break;
        case CALL_VERTEX_BUFFERS: v->IASetVertexBuffers(iface, (UINT)c->a[0], c->count, c->a[1] ? extra : nullptr); break;
        case CALL_EXECUTE_INDIRECT:
            v->ExecuteIndirect(iface, (ID3D12CommandSignature *)(ULONG_PTR)c->a[0], (UINT)c->a[1],
                               (ID3D12Resource *)(ULONG_PTR)c->a[2], c->a[3], (ID3D12Resource *)(ULONG_PTR)c->a[4],
                               c->a[5]);
            break;
        case CALL_STATE_OBJECT: v->SetPipelineState1(iface, (ID3D12StateObject *)(ULONG_PTR)c->a[0]); break;
        case CALL_DISPATCH_RAYS: v->DispatchRays(iface, (const D3D12_DISPATCH_RAYS_DESC *)extra); break;
        default: break;
        }
    }
}

static const struct ID3D12GraphicsCommandList10Vtbl g_list_vtbl = {
    list_query,
    list_add_ref,
    list_release,
    list_get_private_data,
    list_set_private_data,
    list_set_private_data_interface,
    list_set_name,
    list_get_device,
    list_get_type,
    list_close,
    list_reset,
    list_clear_state,
    list_draw_instanced,
    list_draw_indexed_instanced,
    list_dispatch,
    list_copy_buffer_region,
    list_copy_texture_region,
    list_copy_resource,
    list_copy_tiles,
    list_resolve_subresource,
    list_ia_set_primitive_topology,
    list_rs_set_viewports,
    list_rs_set_scissor_rects,
    list_om_set_blend_factor,
    list_om_set_stencil_ref,
    list_set_pipeline_state,
    list_resource_barrier,
    list_execute_bundle,
    list_set_descriptor_heaps,
    list_set_compute_root_signature,
    list_set_graphics_root_signature,
    list_set_compute_root_descriptor_table,
    list_set_graphics_root_descriptor_table,
    list_set_compute_root_32bit_constant,
    list_set_graphics_root_32bit_constant,
    list_set_compute_root_32bit_constants,
    list_set_graphics_root_32bit_constants,
    list_set_compute_root_view,
    list_set_graphics_root_view,
    list_set_compute_root_view,
    list_set_graphics_root_view,
    list_set_compute_root_view,
    list_set_graphics_root_view,
    list_ia_set_index_buffer,
    list_ia_set_vertex_buffers,
    list_so_set_targets,
    list_om_set_render_targets,
    list_clear_depth_stencil_view,
    list_clear_render_target_view,
    list_clear_uav_uint,
    list_clear_uav_float,
    list_discard_resource,
    list_begin_query,
    list_end_query,
    list_resolve_query_data,
    list_set_predication,
    list_set_marker,
    list_set_marker,
    list_end_event,
    list_execute_indirect,
    list_atomic_copy_uint,
    list_atomic_copy_uint64,
    list_om_set_depth_bounds,
    list_set_sample_positions,
    list_resolve_subresource_region,
    list_set_view_instance_mask,
    list_write_buffer_immediate,
    list_set_protected_session,
    list_begin_render_pass,
    list_end_render_pass,
    list_meta_command,
    list_meta_command,
    list_build_acceleration_structure,
    list_emit_postbuild_info,
    list_copy_acceleration_structure,
    list_set_pipeline_state1,
    list_dispatch_rays,
    list_rs_set_shading_rate,
    list_rs_set_shading_rate_image,
    list_dispatch_mesh,
    list_barrier,
    list_om_set_front_and_back_stencil_ref,
    list_rs_set_depth_bias,
    list_ia_set_strip_cut,
    list_set_program,
    list_set_program,
};

/* a bundle records the calls it may hold. everything else does nothing, since no open list runs it. */
static const struct ID3D12GraphicsCommandList10Vtbl g_bundle_vtbl = {
    list_query,
    list_add_ref,
    list_release,
    list_get_private_data,
    list_set_private_data,
    list_set_private_data_interface,
    list_set_name,
    list_get_device,
    list_get_type,
    bundle_close,
    bundle_reset,
    bundle_clear_state,
    bundle_draw_instanced,
    bundle_draw_indexed_instanced,
    bundle_dispatch,
    list_copy_buffer_region,
    list_copy_texture_region,
    list_copy_resource,
    list_copy_tiles,
    list_resolve_subresource,
    bundle_ia_set_primitive_topology,
    list_rs_set_viewports,
    list_rs_set_scissor_rects,
    bundle_om_set_blend_factor,
    bundle_om_set_stencil_ref,
    bundle_set_pipeline_state,
    list_resource_barrier,
    list_execute_bundle,
    bundle_set_descriptor_heaps,
    bundle_set_compute_root_signature,
    bundle_set_graphics_root_signature,
    bundle_set_compute_root_descriptor_table,
    bundle_set_graphics_root_descriptor_table,
    bundle_set_compute_root_32bit_constant,
    bundle_set_graphics_root_32bit_constant,
    bundle_set_compute_root_32bit_constants,
    bundle_set_graphics_root_32bit_constants,
    bundle_set_compute_root_view,
    bundle_set_graphics_root_view,
    bundle_set_compute_root_view,
    bundle_set_graphics_root_view,
    bundle_set_compute_root_view,
    bundle_set_graphics_root_view,
    bundle_ia_set_index_buffer,
    bundle_ia_set_vertex_buffers,
    list_so_set_targets,
    list_om_set_render_targets,
    list_clear_depth_stencil_view,
    list_clear_render_target_view,
    list_clear_uav_uint,
    list_clear_uav_float,
    list_discard_resource,
    list_begin_query,
    list_end_query,
    list_resolve_query_data,
    list_set_predication,
    list_set_marker,
    list_set_marker,
    list_end_event,
    bundle_execute_indirect,
    list_atomic_copy_uint,
    list_atomic_copy_uint64,
    bundle_om_set_depth_bounds,
    list_set_sample_positions,
    list_resolve_subresource_region,
    list_set_view_instance_mask,
    list_write_buffer_immediate,
    list_set_protected_session,
    list_begin_render_pass,
    list_end_render_pass,
    list_meta_command,
    list_meta_command,
    list_build_acceleration_structure,
    list_emit_postbuild_info,
    list_copy_acceleration_structure,
    bundle_set_pipeline_state1,
    bundle_dispatch_rays,
    list_rs_set_shading_rate,
    list_rs_set_shading_rate_image,
    bundle_dispatch_mesh,
    list_barrier,
    bundle_om_set_front_and_back_stencil_ref,
    bundle_rs_set_depth_bias,
    bundle_ia_set_strip_cut,
    list_set_program,
    list_set_program,
};


HRESULT D12CreateCommandList(D12Device *device, D3D12_COMMAND_LIST_TYPE type, D12CommandAllocator *allocator,
                             D12PipelineState *initial, D12CommandList **out)
{
    if (type != D3D12_COMMAND_LIST_TYPE_DIRECT && type != D3D12_COMMAND_LIST_TYPE_BUNDLE &&
        type != D3D12_COMMAND_LIST_TYPE_COMPUTE && type != D3D12_COMMAND_LIST_TYPE_COPY)
        return E_INVALIDARG;
    D12CommandList *list = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*list));
    if (!list)
        return E_OUTOFMEMORY;
    BOOL bundle = type == D3D12_COMMAND_LIST_TYPE_BUNDLE;
    list->iface.lpVtbl = bundle ? &g_bundle_vtbl : &g_list_vtbl;
    list->child.refs = 1;
    list->child.device = device;
    list->type = type;
    if (allocator) {
        HRESULT hr = bundle ? bundle_begin(list, allocator, initial) : begin(list, allocator, initial);
        if (FAILED(hr)) {
            if (list->allocator)
                list->allocator->iface.lpVtbl->Release(&list->allocator->iface);
            HeapFree(GetProcessHeap(), 0, list);
            return hr;
        }
    }
    D12ChildInit(&list->child, device);
    *out = list;
    return S_OK;
}
