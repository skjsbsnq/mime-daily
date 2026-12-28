/*
 * the immediate context. bindings are kept as direct3d sees them, holding a
 * reference on what is bound. a draw turns what changed into vulkan commands:
 * shaders bound as shader objects, fixed function state as dynamic state, and
 * per stage a table of the heap indices its shader reads, uploaded to the
 * ring when it changes.
 *
 * rendering to the bound targets stays open across draws and closes for
 * anything that cannot happen inside it. closing it, a copy or a dispatch
 * leaves a full barrier for whatever comes next.
 */
#include "d3d11_private.h"
#include "stage_profile.h"

#define VTBL_FN(f) ((void *)(f))

/* One sampled draw keeps boundaries on the stack; histogram updates happen afterwards. */
typedef struct D3dDrawSample {
    UINT64 ticks[7];
    UINT phases;
    UINT table_checks, table_entries, stale_tables, table_rebuilds, epoch_resources;
} D3dDrawSample;

static inline __attribute__((always_inline)) void draw_checkpoint(D3dDrawSample *sample)
{
    if (sample)
        sample->ticks[++sample->phases] = MimeStageProfileNow();
}

static D3dContext *impl(ID3D11DeviceContext4 *iface) { return CONTAINING_RECORD(iface, D3dContext, iface); }

D3dContext *D3dContextFrom(ID3D11DeviceContext *iface)
{
    return iface ? CONTAINING_RECORD((void *)iface, D3dContext, iface) : nullptr;
}

/* context_copy.c. */
void D3dCtxCopySubresourceRegion(D3dContext *c, ID3D11Resource *dst, UINT dst_sub, UINT x, UINT y, UINT z,
                                 ID3D11Resource *src, UINT src_sub, const D3D11_BOX *box, UINT flags);
void D3dCtxUpdateSubresource(D3dContext *c, ID3D11Resource *dst, UINT dst_sub, const D3D11_BOX *box,
                             const void *data, UINT row_pitch, UINT depth_pitch, UINT flags);
void D3dCtxCopyStructureCount(D3dContext *c, ID3D11Buffer *dst, UINT offset, ID3D11UnorderedAccessView *src);
void D3dCtxClearRenderTargetView(D3dContext *c, ID3D11RenderTargetView *view, const FLOAT color[4]);
void D3dCtxClearUnorderedAccessViewUint(D3dContext *c, ID3D11UnorderedAccessView *view, const UINT values[4]);
void D3dCtxClearUnorderedAccessViewFloat(D3dContext *c, ID3D11UnorderedAccessView *view, const FLOAT values[4]);
void D3dCtxClearDepthStencilView(D3dContext *c, ID3D11DepthStencilView *view, UINT flags, FLOAT depth,
                                 UINT8 stencil);
void D3dCtxClearView(D3dContext *c, ID3D11View *view, const FLOAT color[4], const D3D11_RECT *rects, UINT count);
void D3dCtxGenerateMips(D3dContext *c, ID3D11ShaderResourceView *view);
void D3dCtxResolveSubresource(D3dContext *c, ID3D11Resource *dst, UINT dst_sub, ID3D11Resource *src, UINT src_sub,
                              DXGI_FORMAT format);
HRESULT D3dCtxMap(D3dContext *c, ID3D11Resource *resource, UINT sub, D3D11_MAP type, UINT flags,
                  D3D11_MAPPED_SUBRESOURCE *mapped);
void D3dCtxUnmap(D3dContext *c, ID3D11Resource *resource, UINT sub);

/* ------------------------------------------------------------------ references on what is bound */

static void ref_resource(D3dResource **slot, D3dResource *r)
{
    if (*slot == r)
        return;
    if (r)
        D3dResourceAddRef(r);
    if (*slot)
        D3dResourceRelease(*slot);
    *slot = r;
}

static void begin_commands(D3dContext *c);

static BOOL list_oom(D3dContext *c)
{
    if (c->type == D3D11_DEVICE_CONTEXT_DEFERRED && SUCCEEDED(c->list_error))
        c->list_error = E_OUTOFMEMORY;
    return FALSE;
}

/* on a deferred context, the command list being recorded keeps the reference instead. */
static void drop(D3dContext *c, IUnknown *o)
{
    if (c->type == D3D11_DEVICE_CONTEXT_DEFERRED) {
        if (c->list_held_count == c->list_held_capacity) {
            UINT capacity = c->list_held_capacity ? c->list_held_capacity * 2 : 64;
            IUnknown **list = c->list_held ? HeapReAlloc(GetProcessHeap(), 0, c->list_held, capacity * sizeof(*list))
                                           : HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(*list));
            if (list) {
                c->list_held = list;
                c->list_held_capacity = capacity;
            }
        }
        if (c->list_held_count < c->list_held_capacity) {
            c->list_held[c->list_held_count++] = o;
            return;
        }
        list_oom(c);
    }
    o->lpVtbl->Release(o);
}

void D3dContextHold(D3dContext *c, IUnknown *o)
{
    if (!o)
        return;
    o->lpVtbl->AddRef(o);
    drop(c, o);
}

#define REF_OBJECT(type, field_iface)                                                                                  \
    static void ref_##type(D3dContext *c, type **slot, type *o)                                                        \
    {                                                                                                                  \
        if (*slot == o)                                                                                                \
            return;                                                                                                    \
        if (o)                                                                                                         \
            o->field_iface.lpVtbl->AddRef((void *)&o->field_iface);                                                    \
        if (*slot)                                                                                                     \
            drop(c, (IUnknown *)&(*slot)->field_iface);                                                                \
        *slot = o;                                                                                                     \
    }

REF_OBJECT(D3dShader, iface.vs)
REF_OBJECT(D3dInputLayout, iface)
REF_OBJECT(D3dBlendState, iface)
REF_OBJECT(D3dRasterizerState, iface)
REF_OBJECT(D3dDepthStencilState, iface)
REF_OBJECT(D3dSamplerState, iface)

static void ref_view(D3dContext *c, D3dView **slot, D3dView *v)
{
    if (*slot == v)
        return;
    if (v)
        InterlockedIncrement(&v->child.refs);
    if (*slot)
        drop(c, (IUnknown *)&(*slot)->iface);
    *slot = v;
}

static void update_vb_high(D3dContext *c)
{
    UINT high = D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT;
    while (high && !c->vb[high - 1])
        high--;
    c->vb_high = high;
}

/* Keep the dense array for execution and release. Open addressing at <= 50% load
 * avoids modifying a shared resource when two contexts record it concurrently. */
static D3dListEntry *lookup_resource(D3dContext *c, D3dResource *r)
{
    UINT mask = 2 * c->list_resource_capacity - 1;
    UINT slot = (UINT)r->id & mask;
    while (c->list_lookup[slot].resource && c->list_resources[c->list_lookup[slot].resource - 1] != r)
        slot = (slot + 1) & mask;
    return &c->list_lookup[slot];
}

static BOOL grow_resources(D3dContext *c)
{
    UINT old = c->list_resource_capacity;
    if (old > ~0u / 4 / sizeof(D3dListEntry))
        return list_oom(c);
    UINT capacity = old ? old * 2 : 64;
    D3dListEntry *lookup = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 2 * capacity * sizeof(*lookup));
    if (!lookup)
        return list_oom(c);
    D3dResource **resources = c->list_resources
        ? HeapReAlloc(GetProcessHeap(), 0, c->list_resources, capacity * sizeof(*resources))
        : HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(*resources));
    if (!resources) {
        HeapFree(GetProcessHeap(), 0, lookup);
        return list_oom(c);
    }
    D3dListEntry *previous = c->list_lookup;
    c->list_resources = resources;
    c->list_resource_capacity = capacity;
    c->list_lookup = lookup;
    for (UINT i = 0; i < 2 * old; i++)
        if (previous[i].resource)
            *lookup_resource(c, resources[previous[i].resource - 1]) = previous[i];
    HeapFree(GetProcessHeap(), 0, previous);
    return TRUE;
}

static D3dListEntry *retain_resource(D3dContext *c, D3dResource *r)
{
    if (!c->cmd)
        begin_commands(c);
    if (!c->cmd || FAILED(c->list_error))
        return nullptr;
    D3dListEntry *entry = c->list_lookup ? lookup_resource(c, r) : nullptr;
    if (entry && entry->resource)
        return entry;
    if (c->list_resource_count == c->list_resource_capacity) {
        if (!grow_resources(c))
            return nullptr;
        entry = lookup_resource(c, r);
    }
    D3dResourceAddRef(r);
    c->list_resources[c->list_resource_count++] = r;
    entry->resource = c->list_resource_count;
    return entry;
}

void D3dContextUseList(D3dContext *c, D3dResource *r)
{
    retain_resource(c, r);
}

/* the immediate context allocates from the ring, a deferred one from its own chunks. */
static BOOL context_ring_alloc_reserved(D3dContext *c, VkDeviceSize reserved, VkDeviceSize used, VkDeviceSize align,
                                        D3dRingSlice *out)
{
    D3dDevice *device = c->child.device;
    if (c->type == D3D11_DEVICE_CONTEXT_IMMEDIATE)
        return D3dRingAllocReserved(device, reserved, used, align, out);
    if (c->list_chunk_count &&
        D3dRingChunkAllocReserved(c->list_chunks[c->list_chunk_count - 1], reserved, used, align, out))
        return TRUE;
    if (c->list_chunk_count == c->list_chunk_capacity) {
        UINT capacity = c->list_chunk_capacity ? c->list_chunk_capacity * 2 : 8;
        D3dRingChunk **list = c->list_chunks ? HeapReAlloc(GetProcessHeap(), 0, c->list_chunks, capacity * sizeof(*list))
                                             : HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(*list));
        if (!list)
            return FALSE;
        c->list_chunks = list;
        c->list_chunk_capacity = capacity;
    }
    D3dRingChunk *chunk = D3dRingChunkNew(device, reserved + align);
    if (!chunk)
        return FALSE;
    c->list_chunks[c->list_chunk_count++] = chunk;
    return D3dRingChunkAllocReserved(chunk, reserved, used, align, out);
}

BOOL D3dContextRingAlloc(D3dContext *c, VkDeviceSize size, VkDeviceSize align, D3dRingSlice *out)
{
    return context_ring_alloc_reserved(c, size, size, align, out) || list_oom(c);
}

BOOL D3dContextUploadAlloc(D3dContext *c, VkDeviceSize size, VkDeviceSize align, BOOL drawing,
                           D3dRingSlice *out)
{
    if (c->child.device->vram_upload && size >= D3D_FAR_UPLOAD && !drawing &&
        c->type == D3D11_DEVICE_CONTEXT_IMMEDIATE &&
        D3dRingAllocFar(c->child.device, size, align, out))
        return TRUE;
    return D3dContextRingAlloc(c, size, align, out);
}

const D3dRingSlice *D3dContextListRange(const D3dContext *c, const D3dResource *r)
{
    if (c->type == D3D11_DEVICE_CONTEXT_IMMEDIATE || r->usage != D3D11_USAGE_DYNAMIC)
        return nullptr;
    for (UINT i = 0; i < c->list_range_count; i++)
        if (c->list_ranges[i].resource == r)
            return &c->list_ranges[i].slice;
    return nullptr;
}

/* Deferred discards give later commands list-owned bytes. Keep this path
 * separate so the immediate copy and clear wrappers can share a code page. */
__attribute__((section(".text$deferred")))
const D3dRingSlice *D3dContextListDiscard(D3dContext *c, D3dResource *r)
{
    /* Map can be the first operation. Retain the buffer under this recording's list ID. */
    if (c->type == D3D11_DEVICE_CONTEXT_DEFERRED && !c->cmd) {
        begin_commands(c);
        if (!c->cmd)
            return nullptr;
    }
    D3dRingSlice slice;
    if (!D3dContextRingAlloc(c, r->buf.size, 256, &slice))
        return nullptr;
    if (!retain_resource(c, r))
        return nullptr;
    c->ia_dirty = TRUE;
    for (UINT i = 0; i < D3D_STAGES; i++)
        c->stages[i].table_valid = FALSE;
    for (UINT i = 0; i < c->list_range_count; i++)
        if (c->list_ranges[i].resource == r) {
            c->list_ranges[i].slice = slice;
            return &c->list_ranges[i].slice;
        }
    if (c->list_range_count == c->list_range_capacity) {
        UINT capacity = c->list_range_capacity ? c->list_range_capacity * 2 : 16;
        struct D3dListRange *list =
            c->list_ranges ? HeapReAlloc(GetProcessHeap(), 0, c->list_ranges, capacity * sizeof(*list))
                           : HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(*list));
        if (!list)
            return nullptr;
        c->list_ranges = list;
        c->list_range_capacity = capacity;
    }
    c->list_ranges[c->list_range_count].resource = r;
    c->list_ranges[c->list_range_count].slice = slice;
    return &c->list_ranges[c->list_range_count++].slice;
}

/* One stable range per DEFAULT CB for the entire recording. Later writes never
 * change the import decision, even if they eventually replace every byte. */
static D3dListCb *list_cb(D3dContext *c, D3dResource *r, UINT write_size)
{
    D3dListEntry *entry = retain_resource(c, r);
    if (!entry)
        return nullptr;
    if (!entry->cb) {
        if (c->list_cb_count == c->list_cb_capacity) {
            UINT capacity = c->list_cb_capacity ? 2 * c->list_cb_capacity : 16;
            D3dListCb *items = capacity > ~0u / sizeof(*items) ? nullptr :
                c->list_cbs ? HeapReAlloc(GetProcessHeap(), 0, c->list_cbs, capacity * sizeof(*items))
                            : HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(*items));
            if (!items) {
                list_oom(c);
                return nullptr;
            }
            c->list_cbs = items;
            c->list_cb_capacity = capacity;
        }
        VkDeviceSize align = D3D_MAX(256, c->child.device->properties.limits.minUniformBufferOffsetAlignment);
        D3dRingSlice slice;
        if (!D3dContextRingAlloc(c, r->buf.size, align, &slice))
            return nullptr;
        c->list_cbs[c->list_cb_count++] = (D3dListCb){r, slice, write_size != r->buf.size, FALSE};
        entry->cb = c->list_cb_count;
    }
    D3dListCb *cb = &c->list_cbs[entry->cb - 1];
    if (write_size)
        cb->written = TRUE;
    return cb;
}

BOOL D3dContextBufferRange(D3dContext *c, D3dResource *r, UINT write_size, VkBuffer *buffer, VkDeviceSize *offset)
{
    const D3dRingSlice *slice;
    if (c->type == D3D11_DEVICE_CONTEXT_DEFERRED && D3dDefaultCb(r)) {
        D3dListCb *cb = list_cb(c, r, write_size);
        if (!cb)
            return FALSE;
        slice = &cb->slice;
    } else {
        slice = D3dContextListRange(c, r);
    }
    *buffer = slice ? slice->buffer : r->buf.buffer;
    *offset = slice ? slice->offset : r->buf.offset;
    return TRUE;
}

static volatile LONG64 g_list_ids;

/* ------------------------------------------------------------------ recording */

static void reset_hazards(D3dContext *c);

/* records into a command buffer from a pool of its own, which the command list takes over. */
static BOOL begin_list(D3dContext *c)
{
    D3dDevice *device = c->child.device;
    D3dVk *vk = &device->vk;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    UINT64 completed = __atomic_load_n(&device->completed, __ATOMIC_ACQUIRE);
    for (UINT pass = 0; pass < 2 && !pool; pass++) {
        AcquireSRWLockExclusive(&device->garbage_lock);
        for (UINT i = 0; i < device->list_pool_count; i++) {
            if (device->list_pools[i].serial <= completed) {
                pool = device->list_pools[i].pool;
                cmd = device->list_pools[i].cmd;
                device->list_pools[i] = device->list_pools[--device->list_pool_count];
                break;
            }
        }
        BOOL any = device->list_pool_count != 0;
        ReleaseSRWLockExclusive(&device->garbage_lock);
        if (!pool && !pass && any)
            completed = D3dCompleted(device);
        else
            break;
    }
    VkResult result;
    if (pool) {
        result = vk->vkResetCommandPool(vk->device, pool, 0);
    } else {
        VkCommandPoolCreateInfo pinfo = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pinfo.queueFamilyIndex = device->queue_family;
        result = vk->vkCreateCommandPool(vk->device, &pinfo, nullptr, &pool);
        if (result != VK_SUCCESS) {
            c->list_error = D3dCheckResult(device, result);
            return FALSE;
        }
        VkCommandBufferAllocateInfo alloc = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        alloc.commandPool = pool;
        alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc.commandBufferCount = 1;
        result = vk->vkAllocateCommandBuffers(vk->device, &alloc, &cmd);
    }
    /* A list may be executed again while it still runs. */
    if (result == VK_SUCCESS) {
        VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
        result = vk->vkBeginCommandBuffer(cmd, &begin);
    }
    if (result != VK_SUCCESS) {
        c->list_error = D3dCheckResult(device, result);
        vk->vkDestroyCommandPool(vk->device, pool, nullptr);
        return FALSE;
    }
    c->list_pool = pool;
    c->list_cmd.buffer = cmd;
    c->list_cmd.serial = UINT64_MAX;
    c->list_id = (UINT64)InterlockedIncrement64(&g_list_ids);
    c->cmd = &c->list_cmd;
    InterlockedIncrement(&device->deferred_active);
    D3dBarrier(c->cmd->buffer, device);
    return TRUE;
}

/* Reserve a tracked slot before recording. A subsequent reservation may move
 * c->buffers, so callers keeping multiple slots retain their indices. */
static D3dCommandBuffer *begin_immediate_buffer(D3dContext *c, UINT64 *done)
{
    D3dDevice *device = c->child.device;
    D3dVk *vk = &device->vk;
    UINT64 completed = __atomic_load_n(&device->completed, __ATOMIC_ACQUIRE);
    D3dCommandBuffer *cmd = nullptr;
    for (UINT pass = 0; pass < 2 && !cmd; pass++) {
        for (UINT i = 0; i < c->buffer_count && !cmd; i++)
            if (c->buffers[i].serial <= completed)
                cmd = &c->buffers[i];
        if (!cmd && !pass && c->buffer_count >= 4)
            completed = D3dCompleted(device);
        else
            break;
    }
    if (!cmd) {
        D3dCommandBuffer *list = c->buffers ? HeapReAlloc(GetProcessHeap(), 0, c->buffers,
                                                          (c->buffer_count + 1) * sizeof(*list))
                                            : HeapAlloc(GetProcessHeap(), 0, sizeof(*list));
        if (!list)
            return nullptr;
        c->buffers = list;
        cmd = &c->buffers[c->buffer_count++];
        VkCommandBufferAllocateInfo alloc = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        alloc.commandPool = c->pool;
        alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc.commandBufferCount = 1;
        if (vk->vkAllocateCommandBuffers(vk->device, &alloc, &cmd->buffer) != VK_SUCCESS) {
            c->buffer_count--;
            return nullptr;
        }
    } else if (vk->vkResetCommandBuffer(cmd->buffer, 0) != VK_SUCCESS) {
        D3dDeviceLost(device);
        return nullptr;
    }
    VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vk->vkBeginCommandBuffer(cmd->buffer, &begin) != VK_SUCCESS) {
        cmd->serial = 0;
        D3dDeviceLost(device);
        return nullptr;
    }
    cmd->serial = UINT64_MAX;
    *done = completed;
    return cmd;
}

static void begin_commands(D3dContext *c)
{
    if (c->cmd)
        return;
    D3dDevice *device = c->child.device;
    if (c->type == D3D11_DEVICE_CONTEXT_DEFERRED) {
        if (FAILED(c->list_error) || !begin_list(c))
            return;
        goto fresh;
    }
    if (FAILED(device->removed))
        return;
    UINT64 completed;
    D3dCommandBuffer *cmd = begin_immediate_buffer(c, &completed);
    if (!cmd)
        return;
    c->cmd = cmd;
    /* Prune hazards from finished submissions and flush their writes once. */
    if (c->hazard_count && c->hazard_oldest_serial &&
        c->hazard_oldest_serial <= completed) {
      VkPipelineStageFlags2 src_s = 0;
      VkAccessFlags2 src_a = 0;
      UINT64 next_oldest = 0;
      UINT active = 0;
      for (UINT i = 0; i < c->hazard_count; i++) {
        struct D3dHazardEntry *e = &c->hazards[c->hazard_active[i]];
        if (!e->write_stages && !e->read_stages)
          continue;
        if (e->serial <= completed) {
          if (e->write_stages) {
            src_s |= e->write_stages;
            src_a |= e->write_access;
            c->hazard_write_count--;
          }
          e->write_stages = 0;
          e->write_access = 0;
          e->visible_to = 0;
          e->read_stages = 0;
          e->serial = 0;
        }
        else {
          active++;
          if (!next_oldest || e->serial < next_oldest)
            next_oldest = e->serial;
        }
      }
      if (src_s) {
        D3dBarrierScoped(cmd->buffer, device, src_s, src_a,
                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                         VK_ACCESS_2_MEMORY_READ_BIT |
                         VK_ACCESS_2_MEMORY_WRITE_BIT);
      }
      if (!active)
        reset_hazards(c);
      else
        c->hazard_oldest_serial = next_oldest;
    }
fresh:
    /* a new command buffer has no state: set everything and upload the tables again. */
    c->state_dirty = TRUE;
    c->shaders_dirty = TRUE;
    c->bound_gs = c->bound_ps = c->bound_cs = VK_NULL_HANDLE;
    c->ia_dirty = c->vertex_input_dirty = TRUE;
    c->rs_dirty = c->om_dirty = c->viewports_dirty = c->scissors_dirty = TRUE;
    c->heap_bound[0] = c->heap_bound[1] = FALSE;
    c->tables_bound[0] = c->tables_bound[1] = FALSE;
    memset(c->pushed_cb, 0, sizeof(c->pushed_cb));
    c->compute_bound = FALSE;
    c->table_chunk = nullptr;
    c->table_set = VK_NULL_HANDLE;
    for (UINT i = 0; i < D3D_STAGES; i++)
        c->stages[i].table_valid = FALSE;
    c->draw_hazards_clean = FALSE;
}

/* ------------------------------------------------------------------ scoped resource hazards */

static void reset_hazards(D3dContext *c)
{
    for (UINT i = 0; i < c->hazard_count; i++)
        c->hazards[c->hazard_active[i]].id = 0;
    c->hazard_count = 0;
    c->hazard_write_count = 0;
    c->hazard_oldest_serial = 0;
    c->draw_hazards_clean = FALSE;
}

static struct D3dHazardEntry *hazard_find(D3dContext *c, UINT64 id)
{
    if (!id || !c->hazard_count)
        return nullptr;
    UINT mask = D3D_HAZARD_SLOTS - 1;
    UINT i = (UINT)((id * 0x9E3779B97F4A7C15ull) >> 55) & mask;
    for (;;) {
        struct D3dHazardEntry *e = &c->hazards[i];
        if (!e->id)
            return nullptr;
        if (e->id == id)
            return e;
        i = (i + 1) & mask;
    }
}

static struct D3dHazardEntry *hazard_get(D3dContext *c, UINT64 id)
{
    if (!id)
        return nullptr;
    if (c->hazard_count >= (D3D_HAZARD_SLOTS * 3) / 4) {
        if (c->cmd && !c->rendering)
            D3dBarrier(c->cmd->buffer, c->child.device);
        else
            c->pending_barrier = TRUE;
        reset_hazards(c);
    }
    UINT mask = D3D_HAZARD_SLOTS - 1;
    UINT i = (UINT)((id * 0x9E3779B97F4A7C15ull) >> 55) & mask;
    for (;;) {
        struct D3dHazardEntry *e = &c->hazards[i];
        if (!e->id) {
            *e = (struct D3dHazardEntry){.id = id, .write_sub = ~0u};
            c->hazard_active[c->hazard_count++] = (USHORT)i;
            return e;
        }
        if (e->id == id)
            return e;
        i = (i + 1) & mask;
    }
}

static VkAccessFlags2 stage_access(VkPipelineStageFlags2 stages)
{
    VkAccessFlags2 a = 0;
    if (stages & (VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_TESSELLATION_CONTROL_SHADER_BIT |
                  VK_PIPELINE_STAGE_2_TESSELLATION_EVALUATION_SHADER_BIT | VK_PIPELINE_STAGE_2_GEOMETRY_SHADER_BIT |
                  VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT))
        a |= VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_UNIFORM_READ_BIT;
    if (stages & VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT)
        a |= VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT;
    if (stages & VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT)
        a |= VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT;
    if (stages & VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT)
        a |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    if (stages & (VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT))
        a |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    if (stages & (VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT |
                  VK_PIPELINE_STAGE_2_RESOLVE_BIT))
        a |= VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
    if (stages & VK_PIPELINE_STAGE_2_CLEAR_BIT)
        a |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
    if (stages & VK_PIPELINE_STAGE_2_TRANSFORM_FEEDBACK_BIT_EXT)
        a |= VK_ACCESS_2_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_2_TRANSFORM_FEEDBACK_COUNTER_READ_BIT_EXT |
             VK_ACCESS_2_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT;
    return a;
}

static void check_read_hazard(D3dContext *c, const D3dResource *r, VkPipelineStageFlags2 dst_stage,
                              VkPipelineStageFlags2 *src_s, VkAccessFlags2 *src_a, VkPipelineStageFlags2 *dst_s)
{
    if (!r || !c->hazard_count)
        return;
    struct D3dHazardEntry *e = hazard_find(c, r->id);
    if (!e || !e->write_stages || (e->visible_to & dst_stage) == dst_stage)
        return;
    *src_s |= e->write_stages;
    *src_a |= e->write_access;
    *dst_s |= dst_stage;
}

static void check_write_hazard(D3dContext *c, const D3dResource *r, UINT sub, VkPipelineStageFlags2 dst_stage,
                               VkPipelineStageFlags2 *src_s, VkAccessFlags2 *src_a, VkPipelineStageFlags2 *dst_s)
{
    if (!r || !c->hazard_count)
        return;
    struct D3dHazardEntry *e = hazard_find(c, r->id);
    if (!e)
        return;
    if (e->write_stages) {
        BOOL disjoint_sub = dst_stage == VK_PIPELINE_STAGE_2_COPY_BIT &&
                            e->write_stages == VK_PIPELINE_STAGE_2_COPY_BIT &&
                            sub != ~0u && e->write_sub != ~0u && sub != e->write_sub;
        if (!disjoint_sub) {
            *src_s |= e->write_stages;
            *src_a |= e->write_access;
            *dst_s |= dst_stage;
        }
    }
    if (e->read_stages) {
        *src_s |= e->read_stages;
        *dst_s |= dst_stage;
    }
}

static void emit_scoped_barrier(D3dContext *c, VkCommandBuffer cmd, VkPipelineStageFlags2 src_s,
                                VkAccessFlags2 src_a, VkPipelineStageFlags2 dst_s)
{
    if (!src_s || !dst_s)
        return;
    VkAccessFlags2 dst_a = src_a ? stage_access(dst_s) : 0;
    D3dBarrierScoped(cmd, c->child.device, src_s, src_a, dst_s, dst_a);
    for (UINT i = 0; i < c->hazard_count; i++) {
        struct D3dHazardEntry *e = &c->hazards[c->hazard_active[i]];
        /* the stages may be there for a read, without this write. */
        if (e->write_stages && !(e->write_stages & ~src_s) && !(e->write_access & ~src_a))
            e->visible_to |= dst_s;
    }
}

static void mark_read(D3dContext *c, const D3dResource *r, VkPipelineStageFlags2 stage)
{
    if (!r || c->type != D3D11_DEVICE_CONTEXT_IMMEDIATE)
        return;
    if (r->usage == D3D11_USAGE_IMMUTABLE || r->buf.cb_chunk)
        return;
    struct D3dHazardEntry *e = hazard_get(c, r->id);
    if (e) {
      e->read_stages |= stage;
      UINT64 serial = c->child.device->next_serial;
      e->serial = serial;
      if (!c->hazard_oldest_serial || serial < c->hazard_oldest_serial)
        c->hazard_oldest_serial = serial;
      if (r->misc & D3D_SHARE_MISC)
        c->touched_shared = TRUE;
    }
}

static void mark_write(D3dContext *c, const D3dResource *r, UINT sub, VkPipelineStageFlags2 stage,
                       VkAccessFlags2 access)
{
    if (!r || c->type != D3D11_DEVICE_CONTEXT_IMMEDIATE)
        return;
    struct D3dHazardEntry *e = hazard_get(c, r->id);
    if (!e)
        return;
    if (e->write_stages == stage && stage == VK_PIPELINE_STAGE_2_COPY_BIT && e->write_sub != sub)
        e->write_sub = ~0u;
    else
        e->write_sub = sub;
    if (!e->write_stages)
        c->hazard_write_count++;
    e->write_stages = stage;
    e->write_access = access;
    e->visible_to = 0;
    e->read_stages = 0;
    UINT64 serial = c->child.device->next_serial;
    e->serial = serial;
    if (!c->hazard_oldest_serial || serial < c->hazard_oldest_serial)
      c->hazard_oldest_serial = serial;
    if (r->misc & D3D_SHARE_MISC)
      c->touched_shared = TRUE;
    c->draw_hazards_clean = FALSE;
}

void D3dContextSyncTransfer(D3dContext *c, VkCommandBuffer cmd, D3dResource *src, D3dResource *dst,
                            UINT dst_sub, VkPipelineStageFlags2 stage)
{
    if (c->child.device->vram_upload && dst && dst->dimension == D3D11_RESOURCE_DIMENSION_BUFFER)
        __atomic_store_n(&dst->buf.gpu_written, TRUE, __ATOMIC_RELEASE);
    if (c->type != D3D11_DEVICE_CONTEXT_IMMEDIATE)
        return;
    VkPipelineStageFlags2 src_s = 0, dst_s = 0;
    VkAccessFlags2 src_a = 0;
    if (src)
        check_read_hazard(c, src, stage, &src_s, &src_a, &dst_s);
    if (dst)
        check_write_hazard(c, dst, dst_sub, stage, &src_s, &src_a, &dst_s);
    if (src_s)
        emit_scoped_barrier(c, cmd, src_s, src_a, dst_s);
}

void D3dContextMarkTransfer(D3dContext *c, D3dResource *src, D3dResource *dst, UINT dst_sub,
                            VkPipelineStageFlags2 stage)
{
    if (c->type != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        c->pending_barrier = TRUE;
        return;
    }
    if (src)
        mark_read(c, src, stage);
    if (dst) {
      /* ClearAttachments writes through the attachment stages. */
      VkAccessFlags2 writes = VK_ACCESS_2_TRANSFER_WRITE_BIT |
        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
      mark_write(c, dst, dst_sub, stage, stage_access(stage) & writes);
    }
}

static void end_stream_output(D3dContext *c, VkCommandBuffer cmd);
static VkPipelineStageFlags2 view_stages(const D3dContext *c);

static void end_rendering(D3dContext *c)
{
    if (!c->rendering)
        return;
    D3dQueriesClose(c, c->cmd->buffer);
    if (c->xfb_active)
        end_stream_output(c, c->cmd->buffer);
    c->child.device->vk.vkCmdEndRendering(c->cmd->buffer);
    c->rendering = FALSE;
    c->draw_hazards_clean = FALSE;
    if (c->type == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        for (UINT i = 0; i < c->rtv_count; i++)
            if (c->rtv[i])
                mark_write(c, c->rtv[i]->resource, ~0u, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                           VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        if (c->dsv) {
          VkPipelineStageFlags2 ds_st =
            VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
            VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
          if (c->rp_dsv_store)
            mark_write(c, c->dsv->resource, ~0u, ds_st,
                       VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
          else
            mark_read(c, c->dsv->resource, ds_st);
        }
        if (c->rp_wrote_uav)
            for (UINT i = 0; i < D3D11_1_UAV_SLOT_COUNT; i++)
                if (c->om_uav[i])
                    mark_write(c, c->om_uav[i]->resource, ~0u, view_stages(c),
                               VK_ACCESS_2_SHADER_WRITE_BIT);
        if (c->rp_wrote_so)
            for (UINT i = 0; i < D3D11_SO_BUFFER_SLOT_COUNT; i++)
                if (c->so[i])
                    mark_write(c, c->so[i], ~0u, VK_PIPELINE_STAGE_2_TRANSFORM_FEEDBACK_BIT_EXT,
                               VK_ACCESS_2_TRANSFORM_FEEDBACK_WRITE_BIT_EXT |
                                   VK_ACCESS_2_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT);
    } else {
        c->pending_barrier = D3D_BARRIER_FULL;
    }
    c->rp_dsv_store = c->rp_wrote_uav = c->rp_wrote_so = FALSE;
}

void D3dContextEndRendering(D3dContext *c) { end_rendering(c); }

static BOOL preserve_back_buffers(D3dContext *c, const D3dResource *overwrite);

/* flushes queued whole-view clears as LOAD_OP_CLEAR passes outside rendering. */
static BOOL flush_clears(D3dContext *c)
{
    if (!c->pending_clear_count)
        return TRUE;
    if (c->rendering)
        end_rendering(c);
    struct D3dPendingClear list[D3D_PENDING_CLEARS];
    UINT count = c->pending_clear_count;
    memcpy(list, c->pending_clears, count * sizeof(list[0]));
    c->pending_clear_count = 0;
    VkCommandBuffer cmd = D3dContextCommands(c, TRUE);
    if (!cmd) {
        /* A failed submission can retry with the original views and clear values. */
        memcpy(c->pending_clears, list, count * sizeof(list[0]));
        c->pending_clear_count = count;
        return FALSE;
    }
    VkPipelineStageFlags2 src_s = 0, dst_s = 0;
    VkAccessFlags2 src_a = 0;
    for (UINT i = 0; i < count; i++) {
        VkPipelineStageFlags2 st =
            list[i].view->kind == D3D_VIEW_RTV
                ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT
                : (VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT);
        check_write_hazard(c, list[i].view->resource, ~0u, st, &src_s, &src_a, &dst_s);
    }
    if (src_s)
        emit_scoped_barrier(c, cmd, src_s, src_a, dst_s);
    D3dVk *vk = &c->child.device->vk;
    for (UINT i = 0; i < count; i++) {
        D3dView *view = list[i].view;
        VkRenderingInfo rendering = {VK_STRUCTURE_TYPE_RENDERING_INFO};
        rendering.renderArea.extent = (VkExtent2D){view->extent.width, view->extent.height};
        rendering.layerCount = view->range.layerCount;
        VkRenderingAttachmentInfo att = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        VkRenderingAttachmentInfo st_att = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        att.imageView = view->image_view;
        att.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.clearValue = list[i].value;
        if (view->kind == D3D_VIEW_RTV) {
            att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            rendering.colorAttachmentCount = 1;
            rendering.pColorAttachments = &att;
        } else {
            st_att = att;
            att.loadOp = (list[i].aspects & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                                                       : VK_ATTACHMENT_LOAD_OP_LOAD;
            st_att.loadOp = (list[i].aspects & VK_IMAGE_ASPECT_STENCIL_BIT) ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                                                            : VK_ATTACHMENT_LOAD_OP_LOAD;
            if (view->range.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT)
                rendering.pDepthAttachment = &att;
            if (view->range.aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT)
                rendering.pStencilAttachment = &st_att;
        }
        vk->vkCmdBeginRendering(cmd, &rendering);
        vk->vkCmdEndRendering(cmd);
        D3dContextCleared(c, view);
        D3dContextUse(c, view->resource);
        view->iface.rtv.lpVtbl->Release(&view->iface.rtv);
    }
    return TRUE;
}

void D3dContextFlushClears(D3dContext *c)
{
    if (flush_clears(c))
        return;
    /* Recording callers cannot continue with a missing clear or a full pending list. */
    D3dDeviceLost(c->child.device);
    while (c->pending_clear_count) {
        D3dView *view = c->pending_clears[--c->pending_clear_count].view;
        view->iface.rtv.lpVtbl->Release(&view->iface.rtv);
    }
}

/* queues a whole-view clear to merge into the next render pass as LOAD_OP_CLEAR. */
BOOL D3dContextQueueClear(D3dContext *c, D3dView *view, VkImageAspectFlags aspects, const VkClearValue *value)
{
    if (c->type != D3D11_DEVICE_CONTEXT_IMMEDIATE)
        return FALSE;
    D3dResource *r = view->resource;
    BOOL full = aspects == r->tex.aspect && view->range.levelCount == r->tex.mips &&
                view->range.layerCount == r->tex.layers;
    if (!preserve_back_buffers(c, full ? r : nullptr))
        return FALSE;
    /* Bound clears stay inside the pass. Reserve the recording without draining earlier clears. */
    end_rendering(c);
    begin_commands(c);
    if (!c->cmd)
        return FALSE;
    for (UINT i = 0; i < c->pending_clear_count; i++) {
        if (c->pending_clears[i].view == view) {
            if (view->kind == D3D_VIEW_RTV) {
                c->pending_clears[i].value = *value;
                c->pending_clears[i].aspects = aspects;
            } else {
                if (aspects & VK_IMAGE_ASPECT_DEPTH_BIT)
                    c->pending_clears[i].value.depthStencil.depth = value->depthStencil.depth;
                if (aspects & VK_IMAGE_ASPECT_STENCIL_BIT)
                    c->pending_clears[i].value.depthStencil.stencil = value->depthStencil.stencil;
                c->pending_clears[i].aspects |= aspects;
            }
            D3dContextUse(c, view->resource);
            return TRUE;
        }
        if (c->pending_clears[i].view->resource == view->resource) {
            D3dContextFlushClears(c);
            break;
        }
    }
    if (c->pending_clear_count == D3D_PENDING_CLEARS)
        D3dContextFlushClears(c);
    InterlockedIncrement(&view->child.refs);
    c->pending_clears[c->pending_clear_count++] = (struct D3dPendingClear){view, aspects, *value};
    D3dContextUse(c, view->resource);
    return TRUE;
}

VkCommandBuffer D3dContextCommandsRaw(D3dContext *c, BOOL transfer)
{
    begin_commands(c);
    if (!c->cmd)
        return VK_NULL_HANDLE;
    if (transfer) {
        end_rendering(c);
        if (c->pending_clear_count)
            D3dContextFlushClears(c);
    }
    if (c->pending_barrier && !c->rendering) {
        D3dBarrier(c->cmd->buffer, c->child.device);
        c->pending_barrier = D3D_BARRIER_NONE;
        reset_hazards(c);
    }
    return c->cmd->buffer;
}

static BOOL preserve_back_buffers(D3dContext *c, const D3dResource *overwrite)
{
    return c->type != D3D11_DEVICE_CONTEXT_IMMEDIATE || !c->child.device->direct_preserves ||
           D3dPreserveDirectBackBuffers(c, overwrite);
}

VkCommandBuffer D3dContextCommands(D3dContext *c, BOOL transfer)
{
    return preserve_back_buffers(c, nullptr) ? D3dContextCommandsRaw(c, transfer) : VK_NULL_HANDLE;
}

VkCommandBuffer D3dContextOverwriteCommands(D3dContext *c, const D3dResource *overwrite)
{
    return preserve_back_buffers(c, overwrite) ? D3dContextCommandsRaw(c, TRUE) : VK_NULL_HANDLE;
}

static BOOL private_clear_image(const D3dResource *r)
{
    return r->tex.image && !(r->misc & D3D_SHARE_MISC);
}

VkCommandBuffer D3dContextClearCommands(D3dContext *c, const D3dResource *r, BOOL full)
{
    if (!preserve_back_buffers(c, full ? r : nullptr))
        return VK_NULL_HANDLE;
    if (c->cmd && !c->rendering && c->pending_barrier == D3D_BARRIER_CLEARS &&
        c->clear_image_count < RTL_NUMBER_OF(c->clear_images) && private_clear_image(r)) {
        /* Distinct, non-aliasing images do not need a dependency between the clears. */
        for (UINT i = 0; i < c->clear_image_count; i++)
            if (c->clear_images[i] == r->tex.image)
                return D3dContextCommandsRaw(c, TRUE);
        return c->cmd->buffer;
    }
    return D3dContextCommandsRaw(c, TRUE);
}

void D3dContextCleared(D3dContext *c, const D3dView *view)
{
    const D3dResource *r = view->resource;
    if (c->type == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        if (view->kind == D3D_VIEW_RTV)
            mark_write(c, r, ~0u, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                       VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        else
            mark_write(c, r, ~0u,
                       VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                       VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
        return;
    }
    if (!private_clear_image(r)) {
        c->pending_barrier = D3D_BARRIER_FULL;
        return;
    }
    if (c->pending_barrier != D3D_BARRIER_CLEARS)
        c->clear_image_count = 0;
    c->clear_images[c->clear_image_count++] = r->tex.image;
    c->pending_barrier = D3D_BARRIER_CLEARS;
}

/* returns the serial the submission signals. */
UINT64 D3dContextSubmitChecked(D3dContext *c, const VkSemaphoreSubmitInfo *wait,
                               const VkSemaphoreSubmitInfo *signal, BOOL checked)
{
    D3dDevice *device = c->child.device;
    if (FAILED(device->removed) || (c->pending_clear_count && !flush_clears(c)))
        return 0;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (c->cmd) {
        end_rendering(c);
        D3dQueriesClose(c, c->cmd->buffer);
        /*
         * only the processor reads the results, once the submission is done, so their copies wait for its end: one
         * between two render pass instances keeps a tile based gpu from drawing them as one.
         */
        D3dQueriesCopy(c, c->cmd->buffer);
        /* Intermediate barriers may reset hazards within this recording. Keep
         * the shared-resource flag until the whole batch reaches the queue. */
        if (c->touched_shared)
            checked = TRUE;
        if (c->pending_barrier != D3D_BARRIER_NONE || c->touched_shared) {
            D3dBarrier(c->cmd->buffer, device);
            c->pending_barrier = D3D_BARRIER_NONE;
            reset_hazards(c);
        } else if (c->hazard_write_count) {
            VkPipelineStageFlags2 src_s = 0;
            VkAccessFlags2 src_a = 0;
            for (UINT i = 0; i < c->hazard_count; i++) {
                struct D3dHazardEntry *e = &c->hazards[c->hazard_active[i]];
                if (e->write_stages) {
                    src_s |= e->write_stages;
                    src_a |= e->write_access;
                }
            }
            if (src_s)
                D3dBarrierScoped(c->cmd->buffer, device, src_s, src_a,
                                 VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                 VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
            reset_hazards(c);
        }
        if (device->vk.vkEndCommandBuffer(c->cmd->buffer) != VK_SUCCESS) {
            c->cmd->serial = 0;
            c->cmd = nullptr;
            D3dDeviceLost(device);
            return 0;
        }
        cmd = c->cmd->buffer;
    }
    UINT64 serial = D3dSubmit(device, cmd, wait, signal, checked);
    if (c->cmd) {
        c->cmd->serial = serial;
        c->cmd = nullptr;
        c->touched_shared = FALSE;
    }
    return serial;
}

UINT64 D3dContextSubmit(D3dContext *c, const VkSemaphoreSubmitInfo *wait, const VkSemaphoreSubmitInfo *signal)
{
    return D3dContextSubmitChecked(c, wait, signal, FALSE);
}

void D3dContextFlush(D3dContext *c)
{
    if ((c->cmd || c->pending_clear_count) && c->type == D3D11_DEVICE_CONTEXT_IMMEDIATE)
        D3dContextSubmit(c, nullptr, nullptr);
}

/* ------------------------------------------------------------------ hazards */

static VkImageAspectFlags written_aspects(const D3dView *view)
{
    VkImageAspectFlags aspects = view->range.aspectMask;
    if (view->kind == D3D_VIEW_DSV) {
        if (view->desc.dsv.Flags & D3D11_DSV_READ_ONLY_DEPTH)
            aspects &= ~VK_IMAGE_ASPECT_DEPTH_BIT;
        if (view->desc.dsv.Flags & D3D11_DSV_READ_ONLY_STENCIL)
            aspects &= ~VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    return aspects;
}

/* A buffer is one subresource. All depth slices of a volume mip share a subresource. */
static BOOL views_overlap(const D3dView *output, const D3dView *input)
{
    if (output->resource != input->resource)
        return FALSE;
    if (output->resource->dimension == D3D11_RESOURCE_DIMENSION_BUFFER)
        return TRUE;
    const VkImageSubresourceRange *o = &output->range, *i = &input->range;
    if (!(written_aspects(output) & i->aspectMask) || o->baseMipLevel >= i->baseMipLevel + i->levelCount ||
        i->baseMipLevel >= o->baseMipLevel + o->levelCount)
        return FALSE;
    return output->resource->dimension == D3D11_RESOURCE_DIMENSION_TEXTURE3D ||
           (o->baseArrayLayer < i->baseArrayLayer + i->layerCount &&
            i->baseArrayLayer < o->baseArrayLayer + o->layerCount);
}

/* A null output requests a whole-resource unbind, including stream output. */
static void unbind_inputs(D3dContext *c, D3dResource *r, const D3dView *output)
{
    if (!r)
        return;
    for (UINT s = 0; s < D3D_STAGES; s++)
        for (UINT i = 0; i < D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT; i++)
            if (c->stages[s].srv[i] && c->stages[s].srv[i]->resource == r &&
                (!output || views_overlap(output, c->stages[s].srv[i]))) {
                ref_view(c, &c->stages[s].srv[i], nullptr);
                c->stages[s].table_valid = FALSE;
                c->draw_hazards_clean = FALSE;
            }
    if (r->dimension != D3D11_RESOURCE_DIMENSION_BUFFER)
        return;
    for (UINT s = 0; s < D3D_STAGES; s++)
        for (UINT i = 0; i < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT; i++)
            if (c->stages[s].cb[i] == r) {
                ref_resource(&c->stages[s].cb[i], nullptr);
                c->stages[s].table_valid = FALSE;
                c->draw_hazards_clean = FALSE;
            }
    for (UINT i = 0; i < D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT; i++)
        if (c->vb[i] == r) {
            ref_resource(&c->vb[i], nullptr);
            c->ia_dirty = TRUE;
            c->draw_hazards_clean = FALSE;
            update_vb_high(c);
        }
    if (c->ib == r) {
        ref_resource(&c->ib, nullptr);
        c->ia_dirty = TRUE;
        c->draw_hazards_clean = FALSE;
    }
}

/* rebuilt after output bindings change. */
static void gather_outputs(D3dContext *c)
{
    UINT n = 0;
    for (UINT i = 0; i < c->rtv_count; i++)
        if (c->rtv[i])
            c->outputs[n++] = c->rtv[i]->resource;
    if (c->dsv)
        c->outputs[n++] = c->dsv->resource;
    for (UINT i = 0; i < D3D11_1_UAV_SLOT_COUNT; i++) {
        if (c->om_uav[i])
            c->outputs[n++] = c->om_uav[i]->resource;
        if (c->stages[D3D_CS].uav[i])
            c->outputs[n++] = c->stages[D3D_CS].uav[i]->resource;
    }
    for (UINT i = 0; i < D3D11_SO_BUFFER_SLOT_COUNT; i++)
        if (c->so[i])
            c->outputs[n++] = c->so[i];
    c->output_count = n;
    c->outputs_dirty = FALSE;
}

/* Fast resource-level filter before comparing texture subresources. */
static BOOL bound_as_output(D3dContext *c, D3dResource *r)
{
    if (!r)
        return FALSE;
    if (c->outputs_dirty)
        gather_outputs(c);
    for (UINT i = 0; i < c->output_count; i++)
        if (c->outputs[i] == r)
            return TRUE;
    return FALSE;
}

static BOOL written_by_output(D3dContext *c, const D3dView *input)
{
    if (!bound_as_output(c, input->resource))
        return FALSE;
    /* Includes stream output, which only binds buffers. */
    if (input->resource->dimension == D3D11_RESOURCE_DIMENSION_BUFFER)
        return TRUE;
    for (UINT i = 0; i < c->rtv_count; i++)
        if (c->rtv[i] && views_overlap(c->rtv[i], input))
            return TRUE;
    if (c->dsv && views_overlap(c->dsv, input))
        return TRUE;
    for (UINT i = 0; i < D3D11_1_UAV_SLOT_COUNT; i++) {
        const D3dView *pixel = c->om_uav[i], *compute = c->stages[D3D_CS].uav[i];
        if ((pixel && views_overlap(pixel, input)) || (compute && views_overlap(compute, input)))
            return TRUE;
    }
    return FALSE;
}

/* ------------------------------------------------------------------ binding methods */

static void set_constant_buffers(D3dContext *c, D3dStage stage, UINT slot, UINT count,
                                 ID3D11Buffer *const *buffers, const UINT *first, const UINT *num)
{
    if (slot >= D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT)
        return;
    count = D3D_MIN(count, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT - slot);
    D3dStageState *s = &c->stages[stage];
    BOOL changed = FALSE;
    UINT changed_mask = 0;
    for (UINT i = 0; i < count; i++) {
        D3dResource *r = buffers ? D3dResourceFrom((ID3D11Resource *)buffers[i]) : nullptr;
        D3dResource *bound = bound_as_output(c, r) ? nullptr : r;
        UINT f = first ? first[i] : 0;
        UINT n = num ? num[i] : D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT;
        UINT k = slot + i;
        if (s->cb[k] != bound || s->cb_first[k] != f || s->cb_count[k] != n) {
            if (s->cb[k] != bound)
                ref_resource(&s->cb[k], bound);
            s->cb_first[k] = f;
            s->cb_count[k] = n;
            changed = TRUE;
            changed_mask |= 1u << k;
        }
    }
    if (!changed)
        return;
    if (!s->shader || (changed_mask & ~s->shader->info.direct_cb_mask))
        s->table_valid = FALSE;
    c->draw_hazards_clean = FALSE;
}

static void set_shader_resources(D3dContext *c, D3dStage stage, UINT slot, UINT count,
                                 ID3D11ShaderResourceView *const *views)
{
    if (slot >= D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT)
        return;
    count = D3D_MIN(count, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT - slot);
    D3dStageState *s = &c->stages[stage];
    BOOL changed = FALSE;
    for (UINT i = 0; i < count; i++) {
        D3dView *v = views ? D3dViewFrom(views[i], D3D_VIEW_SRV) : nullptr;
        if (v && written_by_output(c, v))
            v = nullptr;
        if (s->srv[slot + i] != v) {
            ref_view(c, &s->srv[slot + i], v);
            changed = TRUE;
        }
    }
    if (!changed)
        return;
    s->table_valid = FALSE;
    c->draw_hazards_clean = FALSE;
}

static void set_samplers(D3dContext *c, D3dStage stage, UINT slot, UINT count, ID3D11SamplerState *const *samplers)
{
    if (slot >= D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT)
        return;
    count = D3D_MIN(count, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT - slot);
    D3dStageState *s = &c->stages[stage];
    BOOL changed = FALSE;
    for (UINT i = 0; i < count; i++) {
        D3dSamplerState *sm = samplers ? D3dSamplerFrom(samplers[i]) : nullptr;
        if (s->sampler[slot + i] != sm) {
            ref_D3dSamplerState(c, &s->sampler[slot + i], sm);
            changed = TRUE;
        }
    }
    if (changed)
        s->table_valid = FALSE;
}

static void set_shader(D3dContext *c, D3dStage stage, void *iface)
{
    D3dShader *shader = D3dShaderFrom(iface, stage);
    if (c->stages[stage].shader == shader)
        return;
    /* End XFB with its original shader. A new graphics shader can change UAV stages. */
    if ((stage == D3D_GS && c->xfb_active) ||
        (stage <= D3D_PS && ((shader && shader->info.uav_mask) ||
                             (c->stages[stage].shader && c->stages[stage].shader->info.uav_mask))))
        end_rendering(c);
    ref_D3dShader(c, &c->stages[stage].shader, shader);
    UINT bit = 1u << stage;
    c->shader_stages = (c->shader_stages & ~bit) | (shader ? bit : 0);
    c->direct_cb_stages = (c->direct_cb_stages & ~bit) | (shader && shader->info.direct_cb_mask ? bit : 0);
    c->stages[stage].table_valid = FALSE;
    c->shaders_dirty = TRUE;
    c->draw_hazards_clean = FALSE;
    if (stage == D3D_HS || stage == D3D_GS)
        c->rs_dirty = TRUE;
}

static void get_constant_buffers(D3dContext *c, D3dStage stage, UINT slot, UINT count, ID3D11Buffer **buffers,
                                 UINT *first, UINT *num)
{
    for (UINT i = 0; i < count; i++) {
        UINT k = slot + i;
        D3dResource *r = k < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT ? c->stages[stage].cb[k] : nullptr;
        if (buffers) {
            buffers[i] = r ? &r->u.buffer : nullptr;
            if (r)
                D3dResourceAddRef(r);
        }
        if (first)
            first[i] = r ? c->stages[stage].cb_first[k] : 0;
        if (num)
            num[i] = r ? c->stages[stage].cb_count[k] : 0;
    }
}

static void get_shader_resources(D3dContext *c, D3dStage stage, UINT slot, UINT count,
                                 ID3D11ShaderResourceView **views)
{
    for (UINT i = 0; i < count; i++) {
        D3dView *v = slot + i < D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT ? c->stages[stage].srv[slot + i] : nullptr;
        views[i] = v ? (ID3D11ShaderResourceView *)&v->iface : nullptr;
        if (v)
            InterlockedIncrement(&v->child.refs);
    }
}

static void get_samplers(D3dContext *c, D3dStage stage, UINT slot, UINT count, ID3D11SamplerState **samplers)
{
    for (UINT i = 0; i < count; i++) {
        D3dSamplerState *s = slot + i < D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT ? c->stages[stage].sampler[slot + i]
                                                                               : nullptr;
        samplers[i] = s ? (ID3D11SamplerState *)&s->iface : nullptr;
        if (s)
            s->iface.lpVtbl->AddRef((void *)&s->iface);
    }
}

static void get_shader(D3dContext *c, D3dStage stage, void **shader, ID3D11ClassInstance **instances, UINT *count)
{
    D3dShader *s = c->stages[stage].shader;
    if (shader) {
        *shader = s ? &s->iface : nullptr;
        if (s)
            InterlockedIncrement(&s->child.refs);
    }
    if (count)
        *count = 0;
}

/* per stage methods, identical but for the stage. */
#define STAGE_METHODS(prefix, stage, type)                                                                             \
    static void STDMETHODCALLTYPE prefix##_set_constant_buffers(ID3D11DeviceContext4 *iface, UINT slot, UINT count,    \
                                                                ID3D11Buffer *const *buffers)                          \
    {                                                                                                                  \
        D3D_SYNC(impl(iface));                                                                                         \
        set_constant_buffers(impl(iface), stage, slot, count, buffers, nullptr, nullptr);                              \
    }                                                                                                                  \
    static void STDMETHODCALLTYPE prefix##_set_constant_buffers1(ID3D11DeviceContext4 *iface, UINT slot, UINT count,   \
                                                                 ID3D11Buffer *const *buffers, const UINT *first,      \
                                                                 const UINT *num)                                      \
    {                                                                                                                  \
        D3D_SYNC(impl(iface));                                                                                         \
        set_constant_buffers(impl(iface), stage, slot, count, buffers, first, num);                                    \
    }                                                                                                                  \
    static void STDMETHODCALLTYPE prefix##_set_shader_resources(ID3D11DeviceContext4 *iface, UINT slot, UINT count,    \
                                                                ID3D11ShaderResourceView *const *views)                \
    {                                                                                                                  \
        D3D_SYNC(impl(iface));                                                                                         \
        set_shader_resources(impl(iface), stage, slot, count, views);                                                  \
    }                                                                                                                  \
    static void STDMETHODCALLTYPE prefix##_set_samplers(ID3D11DeviceContext4 *iface, UINT slot, UINT count,            \
                                                        ID3D11SamplerState *const *samplers)                           \
    {                                                                                                                  \
        D3D_SYNC(impl(iface));                                                                                         \
        set_samplers(impl(iface), stage, slot, count, samplers);                                                       \
    }                                                                                                                  \
    static void STDMETHODCALLTYPE prefix##_set_shader(ID3D11DeviceContext4 *iface, type *shader,                       \
                                                      ID3D11ClassInstance *const *instances, UINT count)               \
    {                                                                                                                  \
        D3D_SYNC(impl(iface));                                                                                         \
        set_shader(impl(iface), stage, shader);                                                                        \
    }                                                                                                                  \
    static void STDMETHODCALLTYPE prefix##_get_constant_buffers(ID3D11DeviceContext4 *iface, UINT slot, UINT count,    \
                                                                ID3D11Buffer **buffers)                                \
    {                                                                                                                  \
        D3D_SYNC(impl(iface));                                                                                         \
        get_constant_buffers(impl(iface), stage, slot, count, buffers, nullptr, nullptr);                              \
    }                                                                                                                  \
    static void STDMETHODCALLTYPE prefix##_get_constant_buffers1(ID3D11DeviceContext4 *iface, UINT slot, UINT count,   \
                                                                 ID3D11Buffer **buffers, UINT *first, UINT *num)       \
    {                                                                                                                  \
        D3D_SYNC(impl(iface));                                                                                         \
        get_constant_buffers(impl(iface), stage, slot, count, buffers, first, num);                                    \
    }                                                                                                                  \
    static void STDMETHODCALLTYPE prefix##_get_shader_resources(ID3D11DeviceContext4 *iface, UINT slot, UINT count,    \
                                                                ID3D11ShaderResourceView **views)                      \
    {                                                                                                                  \
        D3D_SYNC(impl(iface));                                                                                         \
        get_shader_resources(impl(iface), stage, slot, count, views);                                                  \
    }                                                                                                                  \
    static void STDMETHODCALLTYPE prefix##_get_samplers(ID3D11DeviceContext4 *iface, UINT slot, UINT count,            \
                                                        ID3D11SamplerState **samplers)                                 \
    {                                                                                                                  \
        D3D_SYNC(impl(iface));                                                                                         \
        get_samplers(impl(iface), stage, slot, count, samplers);                                                       \
    }                                                                                                                  \
    static void STDMETHODCALLTYPE prefix##_get_shader(ID3D11DeviceContext4 *iface, type **shader,                      \
                                                      ID3D11ClassInstance **instances, UINT *count)                    \
    {                                                                                                                  \
        D3D_SYNC(impl(iface));                                                                                         \
        get_shader(impl(iface), stage, (void **)shader, instances, count);                                             \
    }

STAGE_METHODS(vs, D3D_VS, ID3D11VertexShader)
STAGE_METHODS(hs, D3D_HS, ID3D11HullShader)
STAGE_METHODS(ds, D3D_DS, ID3D11DomainShader)
STAGE_METHODS(gs, D3D_GS, ID3D11GeometryShader)
STAGE_METHODS(ps, D3D_PS, ID3D11PixelShader)
STAGE_METHODS(cs, D3D_CS, ID3D11ComputeShader)

/* ------------------------------------------------------------------ the input assembler */

static void STDMETHODCALLTYPE ia_set_input_layout(ID3D11DeviceContext4 *iface, ID3D11InputLayout *layout)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    D3dInputLayout *l = D3dInputLayoutFrom(layout);
    if (c->layout != l) {
        ref_D3dInputLayout(c, &c->layout, l);
        c->vertex_input_dirty = TRUE;
    }
}

static void STDMETHODCALLTYPE ia_set_vertex_buffers(ID3D11DeviceContext4 *iface, UINT slot, UINT count,
                                                    ID3D11Buffer *const *buffers, const UINT *strides,
                                                    const UINT *offsets)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    if (slot >= D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT)
        return;
    count = D3D_MIN(count, D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT - slot);
    BOOL reuse = c->type == D3D11_DEVICE_CONTEXT_IMMEDIATE;
    BOOL changed = FALSE;
    for (UINT i = 0; i < count; i++) {
        UINT k = slot + i;
        D3dResource *r = buffers ? D3dResourceFrom((ID3D11Resource *)buffers[i]) : nullptr;
        if (bound_as_output(c, r))
            r = nullptr;
        UINT stride = strides ? strides[i] : 0;
        UINT offset = offsets ? offsets[i] : 0;
        if (reuse && c->vb[k] == r && c->vb_stride[k] == stride && c->vb_offset[k] == offset &&
            (!r || c->vb_version[k] == r->buf.version))
            continue;
        changed = TRUE;
        if (c->vb_stride[k] != stride)
            c->vertex_input_dirty = TRUE;
        ref_resource(&c->vb[k], r);
        c->vb_stride[k] = stride;
        c->vb_offset[k] = offset;
        c->vb_version[k] = ~0u;
    }
    if (changed || !reuse) {
        update_vb_high(c);
        c->ia_dirty = TRUE;
    }
    if (changed)
        c->draw_hazards_clean = FALSE;
}

static void STDMETHODCALLTYPE ia_set_index_buffer(ID3D11DeviceContext4 *iface, ID3D11Buffer *buffer,
                                                  DXGI_FORMAT format, UINT offset)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    D3dResource *r = D3dResourceFrom((ID3D11Resource *)buffer);
    if (bound_as_output(c, r))
        r = nullptr;
    if (c->type == D3D11_DEVICE_CONTEXT_IMMEDIATE &&
        c->ib == r && c->ib_format == format && c->ib_offset == offset &&
        (!r || c->ib_version == r->buf.version))
        return;
    ref_resource(&c->ib, r);
    c->ib_format = format;
    c->ib_offset = offset;
    c->ib_version = ~0u;
    c->ia_dirty = TRUE;
    c->draw_hazards_clean = FALSE;
}

static void STDMETHODCALLTYPE ia_set_primitive_topology(ID3D11DeviceContext4 *iface,
                                                        D3D11_PRIMITIVE_TOPOLOGY topology)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    if (c->topology != topology) {
        c->topology = topology;
        c->rs_dirty = TRUE;
    }
}

static void STDMETHODCALLTYPE ia_get_input_layout(ID3D11DeviceContext4 *iface, ID3D11InputLayout **layout)
{
    D3D_SYNC(impl(iface));
    D3dInputLayout *l = impl(iface)->layout;
    *layout = l ? &l->iface : nullptr;
    if (l)
        InterlockedIncrement(&l->child.refs);
}

static void STDMETHODCALLTYPE ia_get_vertex_buffers(ID3D11DeviceContext4 *iface, UINT slot, UINT count,
                                                    ID3D11Buffer **buffers, UINT *strides, UINT *offsets)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    for (UINT i = 0; i < count; i++) {
        UINT k = slot + i;
        BOOL valid = k < D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT;
        D3dResource *r = valid ? c->vb[k] : nullptr;
        if (buffers) {
            buffers[i] = r ? &r->u.buffer : nullptr;
            if (r)
                D3dResourceAddRef(r);
        }
        if (strides)
            strides[i] = valid ? c->vb_stride[k] : 0;
        if (offsets)
            offsets[i] = valid ? c->vb_offset[k] : 0;
    }
}

static void STDMETHODCALLTYPE ia_get_index_buffer(ID3D11DeviceContext4 *iface, ID3D11Buffer **buffer,
                                                  DXGI_FORMAT *format, UINT *offset)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    if (buffer) {
        *buffer = c->ib ? &c->ib->u.buffer : nullptr;
        if (c->ib)
            D3dResourceAddRef(c->ib);
    }
    if (format)
        *format = c->ib_format;
    if (offset)
        *offset = c->ib_offset;
}

static void STDMETHODCALLTYPE ia_get_primitive_topology(ID3D11DeviceContext4 *iface,
                                                        D3D11_PRIMITIVE_TOPOLOGY *topology)
{
    D3D_SYNC(impl(iface));
    *topology = impl(iface)->topology;
}

/* ------------------------------------------------------------------ the rasterizer and output merger */

static void STDMETHODCALLTYPE rs_set_state(ID3D11DeviceContext4 *iface, ID3D11RasterizerState *state)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    D3dRasterizerState *s = D3dRasterizerFrom(state);
    if (c->rasterizer != s) {
        ref_D3dRasterizerState(c, &c->rasterizer, s);
        c->rs_dirty = c->viewports_dirty = TRUE;
    }
}

static void STDMETHODCALLTYPE rs_set_viewports(ID3D11DeviceContext4 *iface, UINT count,
                                               const D3D11_VIEWPORT *viewports)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    count = D3D_MIN(count, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE);
    if (c->viewport_count == count && (!count || !memcmp(c->viewports, viewports, count * sizeof(*viewports))))
        return;
    memcpy(c->viewports, viewports, count * sizeof(*viewports));
    c->viewport_count = count;
    c->viewports_dirty = TRUE;
}

static void STDMETHODCALLTYPE rs_set_scissor_rects(ID3D11DeviceContext4 *iface, UINT count, const D3D11_RECT *rects)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    count = D3D_MIN(count, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE);
    if (c->scissor_count == count && (!count || !memcmp(c->scissors, rects, count * sizeof(*rects))))
        return;
    memcpy(c->scissors, rects, count * sizeof(*rects));
    c->scissor_count = count;
    c->scissors_dirty = TRUE;
}

static void STDMETHODCALLTYPE rs_get_state(ID3D11DeviceContext4 *iface, ID3D11RasterizerState **state)
{
    D3D_SYNC(impl(iface));
    D3dRasterizerState *s = impl(iface)->rasterizer;
    *state = s ? (ID3D11RasterizerState *)&s->iface : nullptr;
    if (s)
        InterlockedIncrement(&s->child.refs);
}

static void STDMETHODCALLTYPE rs_get_viewports(ID3D11DeviceContext4 *iface, UINT *count, D3D11_VIEWPORT *viewports)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    if (viewports)
        for (UINT i = 0; i < *count; i++)
            viewports[i] = i < c->viewport_count ? c->viewports[i] : (D3D11_VIEWPORT){0};
    else
        *count = c->viewport_count;
}

static void STDMETHODCALLTYPE rs_get_scissor_rects(ID3D11DeviceContext4 *iface, UINT *count, D3D11_RECT *rects)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    if (rects)
        for (UINT i = 0; i < *count; i++)
            rects[i] = i < c->scissor_count ? c->scissors[i] : (D3D11_RECT){0};
    else
        *count = c->scissor_count;
}

static void STDMETHODCALLTYPE om_set_blend_state(ID3D11DeviceContext4 *iface, ID3D11BlendState *state,
                                                 const FLOAT factor[4], UINT mask)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    D3dBlendState *b = D3dBlendFrom(state);
    static const FLOAT ones[4] = {1, 1, 1, 1};
    const FLOAT *f = factor ? factor : ones;
    if (c->blend == b && c->sample_mask == mask && !memcmp(c->blend_factor, f, sizeof(c->blend_factor)))
        return;
    ref_D3dBlendState(c, &c->blend, b);
    memcpy(c->blend_factor, f, sizeof(c->blend_factor));
    c->sample_mask = mask;
    c->om_dirty = TRUE;
}

static void STDMETHODCALLTYPE om_set_depth_stencil_state(ID3D11DeviceContext4 *iface, ID3D11DepthStencilState *state,
                                                         UINT ref)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    D3dDepthStencilState *ds = D3dDepthStencilFrom(state);
    if (c->depth_stencil == ds && c->stencil_ref == ref)
        return;
    ref_D3dDepthStencilState(c, &c->depth_stencil, ds);
    c->stencil_ref = ref;
    c->om_dirty = TRUE;
}

static void set_render_targets(D3dContext *c, UINT count, ID3D11RenderTargetView *const *views,
                               ID3D11DepthStencilView *depth)
{
    count = D3D_MIN(count, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT);
    D3dView *d = D3dViewFrom(depth, D3D_VIEW_DSV);
    /*
     * the same targets again change nothing, and the rendering to them goes on. without targets, the rendering takes
     * the extent of the viewport, so it starts again.
     */
    BOOL same = c->rtv_count == count && c->dsv == d;
    BOOL bound = d != nullptr;
    D3dView *targets[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
    for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; i++) {
        targets[i] = i < count && views ? D3dViewFrom(views[i], D3D_VIEW_RTV) : nullptr;
        if (targets[i])
            bound = TRUE;
        same = same && c->rtv[i] == targets[i];
    }
    if (same && bound)
        return;
    /* end_rendering records writes against the old bindings, before ref_view replaces them. */
    end_rendering(c);
    for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; i++) {
        if (targets[i])
            unbind_inputs(c, targets[i]->resource, targets[i]);
        ref_view(c, &c->rtv[i], targets[i]);
    }
    c->rtv_count = count;
    if (d)
        unbind_inputs(c, d->resource, d);
    ref_view(c, &c->dsv, d);
    c->targets_dirty = TRUE;
    c->outputs_dirty = TRUE;
    c->om_dirty = TRUE;
    c->draw_hazards_clean = FALSE;
}

/*
 * what the context has bound of a resource is let go. a swap chain does this before it resizes: windows counts the
 * references of the program only, so a view of the back buffer that the program released but left bound does not
 * keep the buffers.
 */
void D3dContextUnbindResource(D3dContext *c, D3dResource *r)
{
    D3D_SYNC(c);
    if (c->rendering && bound_as_output(c, r))
        end_rendering(c);
    unbind_inputs(c, r, nullptr);
    BOOL outputs = FALSE;
    for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; i++)
        if (c->rtv[i] && c->rtv[i]->resource == r) {
            ref_view(c, &c->rtv[i], nullptr);
            outputs = TRUE;
        }
    if (c->dsv && c->dsv->resource == r) {
        ref_view(c, &c->dsv, nullptr);
        c->om_dirty = TRUE;
        outputs = TRUE;
    }
    for (UINT i = 0; i < D3D11_1_UAV_SLOT_COUNT; i++) {
        if (c->om_uav[i] && c->om_uav[i]->resource == r) {
            ref_view(c, &c->om_uav[i], nullptr);
            for (UINT stage = D3D_VS; stage <= D3D_PS; stage++)
                c->stages[stage].table_valid = FALSE;
            outputs = TRUE;
        }
        for (UINT stage = 0; stage < D3D_STAGES; stage++)
            if (c->stages[stage].uav[i] && c->stages[stage].uav[i]->resource == r) {
                ref_view(c, &c->stages[stage].uav[i], nullptr);
                c->stages[stage].table_valid = FALSE;
                outputs = TRUE;
            }
    }
    if (outputs) {
        c->targets_dirty = TRUE;
        c->outputs_dirty = TRUE;
        c->draw_hazards_clean = FALSE;
    }
}

/* Rotating a bitblt back buffer preserves its bindings. Refresh Vulkan state at the next draw. */
void D3dContextRefreshResource(D3dContext *c, D3dResource *r)
{
    for (UINT i = 0; i < D3D_STAGES; i++) {
        D3dStageState *s = &c->stages[i];
        if (!s->table_valid || !s->shader)
            continue;
        for (UINT k = 0; k < s->shader->info.table_count; k++)
            if (s->table_resources[k] == r) {
                s->table_valid = FALSE;
                break;
            }
    }
    BOOL is_target = c->dsv && c->dsv->resource == r;
    for (UINT i = 0; !is_target && i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; i++)
        if (c->rtv[i] && c->rtv[i]->resource == r)
            is_target = TRUE;
    if (is_target)
        c->targets_dirty = TRUE;
}

static void set_om_uavs(D3dContext *c, UINT start, UINT count, ID3D11UnorderedAccessView *const *views,
                        const UINT *initial_counts)
{
    BOOL same = c->om_uav_start == start;
    for (UINT i = 0; i < D3D11_1_UAV_SLOT_COUNT; i++) {
        D3dView *v = i >= start && i < start + count && views ? D3dViewFrom(views[i - start], D3D_VIEW_UAV) : nullptr;
        if (v)
            unbind_inputs(c, v->resource, v);
        if (c->om_uav[i] != v) {
            if (c->rendering)
                end_rendering(c);
            same = FALSE;
        }
        ref_view(c, &c->om_uav[i], v);
    }
    c->om_uav_start = start;
    if (same)
        return;
    for (UINT stage = D3D_VS; stage <= D3D_PS; stage++)
        c->stages[stage].table_valid = FALSE;
    c->targets_dirty = TRUE;
    c->outputs_dirty = TRUE;
    c->draw_hazards_clean = FALSE;
}

static void STDMETHODCALLTYPE om_set_render_targets(ID3D11DeviceContext4 *iface, UINT count,
                                                    ID3D11RenderTargetView *const *views,
                                                    ID3D11DepthStencilView *depth)
{
    D3D_SYNC(impl(iface));
    set_render_targets(impl(iface), count, views, depth);
}

static void STDMETHODCALLTYPE om_set_render_targets_and_uavs(ID3D11DeviceContext4 *iface, UINT count,
                                                             ID3D11RenderTargetView *const *views,
                                                             ID3D11DepthStencilView *depth, UINT uav_slot,
                                                             UINT uav_count,
                                                             ID3D11UnorderedAccessView *const *uavs,
                                                             const UINT *initial_counts)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    if (count != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL)
        set_render_targets(c, count, views, depth);
    if (uav_count != D3D11_KEEP_UNORDERED_ACCESS_VIEWS)
        set_om_uavs(c, uav_slot, uav_count, uavs, initial_counts);
}

static void STDMETHODCALLTYPE om_get_render_targets(ID3D11DeviceContext4 *iface, UINT count,
                                                    ID3D11RenderTargetView **views, ID3D11DepthStencilView **depth)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    if (views)
        for (UINT i = 0; i < count; i++) {
            D3dView *v = i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT ? c->rtv[i] : nullptr;
            views[i] = v ? (ID3D11RenderTargetView *)&v->iface : nullptr;
            if (v)
                InterlockedIncrement(&v->child.refs);
        }
    if (depth) {
        *depth = c->dsv ? (ID3D11DepthStencilView *)&c->dsv->iface : nullptr;
        if (c->dsv)
            InterlockedIncrement(&c->dsv->child.refs);
    }
}

static void STDMETHODCALLTYPE om_get_render_targets_and_uavs(ID3D11DeviceContext4 *iface, UINT count,
                                                             ID3D11RenderTargetView **views,
                                                             ID3D11DepthStencilView **depth, UINT uav_slot,
                                                             UINT uav_count, ID3D11UnorderedAccessView **uavs)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    om_get_render_targets(iface, count, views, depth);
    if (uavs)
        for (UINT i = 0; i < uav_count; i++) {
            D3dView *v = uav_slot + i < D3D11_1_UAV_SLOT_COUNT ? c->om_uav[uav_slot + i] : nullptr;
            uavs[i] = v ? (ID3D11UnorderedAccessView *)&v->iface : nullptr;
            if (v)
                InterlockedIncrement(&v->child.refs);
        }
}

static void STDMETHODCALLTYPE om_get_blend_state(ID3D11DeviceContext4 *iface, ID3D11BlendState **state,
                                                 FLOAT factor[4], UINT *mask)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    if (state) {
        *state = c->blend ? (ID3D11BlendState *)&c->blend->iface : nullptr;
        if (c->blend)
            InterlockedIncrement(&c->blend->child.refs);
    }
    if (factor)
        memcpy(factor, c->blend_factor, sizeof(c->blend_factor));
    if (mask)
        *mask = c->sample_mask;
}

static void STDMETHODCALLTYPE om_get_depth_stencil_state(ID3D11DeviceContext4 *iface,
                                                         ID3D11DepthStencilState **state, UINT *ref)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    if (state) {
        *state = c->depth_stencil ? &c->depth_stencil->iface : nullptr;
        if (c->depth_stencil)
            InterlockedIncrement(&c->depth_stencil->child.refs);
    }
    if (ref)
        *ref = c->stencil_ref;
}

static void STDMETHODCALLTYPE cs_set_unordered_access_views(ID3D11DeviceContext4 *iface, UINT slot, UINT count,
                                                            ID3D11UnorderedAccessView *const *views,
                                                            const UINT *initial_counts)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    if (slot >= D3D11_1_UAV_SLOT_COUNT)
        return;
    count = D3D_MIN(count, D3D11_1_UAV_SLOT_COUNT - slot);
    for (UINT i = 0; i < count; i++) {
        D3dView *v = views ? D3dViewFrom(views[i], D3D_VIEW_UAV) : nullptr;
        if (v)
            unbind_inputs(c, v->resource, v);
        ref_view(c, &c->stages[D3D_CS].uav[slot + i], v);
    }
    c->stages[D3D_CS].table_valid = FALSE;
    c->outputs_dirty = TRUE;
}

static void STDMETHODCALLTYPE cs_get_unordered_access_views(ID3D11DeviceContext4 *iface, UINT slot, UINT count,
                                                            ID3D11UnorderedAccessView **views)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    for (UINT i = 0; i < count; i++) {
        D3dView *v = slot + i < D3D11_1_UAV_SLOT_COUNT ? c->stages[D3D_CS].uav[slot + i] : nullptr;
        views[i] = v ? (ID3D11UnorderedAccessView *)&v->iface : nullptr;
        if (v)
            InterlockedIncrement(&v->child.refs);
    }
}

/*
 * new targets end the old ones' transform feedback. an offset other than -1
 * sets the buffer's count of bytes written, -1 appends after what was written.
 */
static void STDMETHODCALLTYPE so_set_targets(ID3D11DeviceContext4 *iface, UINT count, ID3D11Buffer *const *buffers,
                                             const UINT *offsets)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    D3dDevice *device = c->child.device;
    if (c->rendering || c->xfb_active || c->rp_wrote_so)
        end_rendering(c);
    c->draw_hazards_clean = FALSE;
    for (UINT i = 0; i < D3D11_SO_BUFFER_SLOT_COUNT; i++) {
        D3dResource *r = i < count && buffers ? D3dResourceFrom((ID3D11Resource *)buffers[i]) : nullptr;
        if (r && !r->buf.so_counter)
            r = nullptr;
        unbind_inputs(c, r, nullptr);
        ref_resource(&c->so[i], r);
        c->outputs_dirty = TRUE;
        c->so_offset[i] = i < count && offsets ? offsets[i] : 0;
        if (r && c->so_offset[i] != ~0u) {
            VkCommandBuffer cmd = D3dContextCommands(c, TRUE);
            if (!cmd)
                continue;
            VkPipelineStageFlags2 stage = VK_PIPELINE_STAGE_2_CLEAR_BIT;
            D3dContextSyncTransfer(c, cmd, nullptr, r, ~0u, stage);
            device->vk.vkCmdUpdateBuffer(cmd, r->buf.buffer, r->buf.offset + r->buf.so_counter, 4, &c->so_offset[i]);
            D3dContextUse(c, r);
            D3dContextMarkTransfer(c, nullptr, r, ~0u, stage);
        }
    }
}

static void STDMETHODCALLTYPE so_get_targets(ID3D11DeviceContext4 *iface, UINT count, ID3D11Buffer **buffers)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    for (UINT i = 0; i < count; i++) {
        D3dResource *r = i < D3D11_SO_BUFFER_SLOT_COUNT ? c->so[i] : nullptr;
        buffers[i] = r ? &r->u.buffer : nullptr;
        if (r)
            D3dResourceAddRef(r);
    }
}

/* ------------------------------------------------------------------ state as vulkan dynamic state */

static VkBlendFactor blend_factor(D3D11_BLEND b, BOOL alpha)
{
    switch (b) {
    case D3D11_BLEND_ZERO:
        return VK_BLEND_FACTOR_ZERO;
    case D3D11_BLEND_ONE:
        return VK_BLEND_FACTOR_ONE;
    case D3D11_BLEND_SRC_COLOR:
        return VK_BLEND_FACTOR_SRC_COLOR;
    case D3D11_BLEND_INV_SRC_COLOR:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case D3D11_BLEND_SRC_ALPHA:
        return VK_BLEND_FACTOR_SRC_ALPHA;
    case D3D11_BLEND_INV_SRC_ALPHA:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case D3D11_BLEND_DEST_ALPHA:
        return VK_BLEND_FACTOR_DST_ALPHA;
    case D3D11_BLEND_INV_DEST_ALPHA:
        return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case D3D11_BLEND_DEST_COLOR:
        return VK_BLEND_FACTOR_DST_COLOR;
    case D3D11_BLEND_INV_DEST_COLOR:
        return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case D3D11_BLEND_SRC_ALPHA_SAT:
        return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case D3D11_BLEND_BLEND_FACTOR:
        return alpha ? VK_BLEND_FACTOR_CONSTANT_ALPHA : VK_BLEND_FACTOR_CONSTANT_COLOR;
    case D3D11_BLEND_INV_BLEND_FACTOR:
        return alpha ? VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case D3D11_BLEND_SRC1_COLOR:
        return VK_BLEND_FACTOR_SRC1_COLOR;
    case D3D11_BLEND_INV_SRC1_COLOR:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case D3D11_BLEND_SRC1_ALPHA:
        return VK_BLEND_FACTOR_SRC1_ALPHA;
    case D3D11_BLEND_INV_SRC1_ALPHA:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    default:
        return VK_BLEND_FACTOR_ONE;
    }
}

static BOOL second_source(D3D11_BLEND b) { return b >= D3D11_BLEND_SRC1_COLOR && b <= D3D11_BLEND_INV_SRC1_ALPHA; }

/* the first target blends with the pixel shader's second output, which vulkan takes at location 0 and index 1. */
static BOOL dual_source(const D3dContext *c)
{
    if (!c->blend)
        return FALSE;
    const D3D11_RENDER_TARGET_BLEND_DESC1 *b = &c->blend->desc.RenderTarget[0];
    return b->BlendEnable && (second_source(b->SrcBlend) || second_source(b->DestBlend) ||
                              second_source(b->SrcBlendAlpha) || second_source(b->DestBlendAlpha));
}

static VkStencilOp stencil_op(D3D11_STENCIL_OP op)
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

static VkPrimitiveTopology topology(D3D11_PRIMITIVE_TOPOLOGY t)
{
    if ((UINT)t == MIME_TOPOLOGY_TRIANGLEFAN)
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    switch ((UINT)t & ~MIME_TOPOLOGY_D3D9) {
    case D3D_PRIMITIVE_TOPOLOGY_POINTLIST:
        return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case D3D_PRIMITIVE_TOPOLOGY_LINELIST:
        return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP:
        return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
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

/* direct3d's default states, used when null is bound. */
static const D3D11_RASTERIZER_DESC2 DEFAULT_RS = {D3D11_FILL_SOLID, D3D11_CULL_BACK, FALSE, 0, 0, 0, TRUE};
static const D3D11_DEPTH_STENCIL_DESC DEFAULT_DS = {
    TRUE, D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_LESS, FALSE, 0xFF, 0xFF,
    {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS},
    {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS}};

static VkExtent2D render_area(D3dContext *c, UINT *layers);

static void emit_viewports(D3dContext *c, VkCommandBuffer cmd)
{
    UINT count = D3D_MAX(c->viewport_count, 1);
    VkViewport viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    for (UINT i = 0; i < count; i++) {
        D3D11_VIEWPORT v = i < c->viewport_count ? c->viewports[i] : (D3D11_VIEWPORT){0, 0, 0, 0, 0, 1};
        /* direct3d's y points down, so a negative height viewport flips vulkan's. */
        if (v.Width <= 0 || v.Height <= 0)
            v.Width = v.Height = 1;
        viewports[i] = (VkViewport){v.TopLeftX, v.TopLeftY + v.Height, v.Width, -v.Height,
                                    D3D_MAX(0.0f, D3D_MIN(v.MinDepth, 1.0f)), D3D_MAX(0.0f, D3D_MIN(v.MaxDepth, 1.0f))};
    }
    c->child.device->vk.vkCmdSetViewportWithCount(cmd, count, viewports);
}

static void emit_scissors(D3dContext *c, VkCommandBuffer cmd)
{
    D3dVk *vk = &c->child.device->vk;
    const D3D11_RASTERIZER_DESC2 *rs = c->rasterizer ? &c->rasterizer->desc : &DEFAULT_RS;
    UINT count = D3D_MAX(c->viewport_count, 1);
    UINT layers;
    VkExtent2D area = {0};
    if (!rs->ScissorEnable)
        area = render_area(c, &layers);
    VkRect2D scissors[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    for (UINT i = 0; i < count; i++) {
        if (rs->ScissorEnable) {
            D3D11_RECT r = i < c->scissor_count ? c->scissors[i] : (D3D11_RECT){0};
            LONG left = D3D_MAX(r.left, 0), top = D3D_MAX(r.top, 0);
            scissors[i] = (VkRect2D){{left, top},
                                     {(UINT)D3D_MAX(r.right - left, 0), (UINT)D3D_MAX(r.bottom - top, 0)}};
        } else {
            scissors[i] = (VkRect2D){{0, 0}, area};
        }
    }
    vk->vkCmdSetScissorWithCount(cmd, count, scissors);
}

/* stores the value when it differs from the command buffer's. in a new command buffer everything differs. */
#define DYN_CHANGED(field, value) (c->state_dirty || c->dyn.field != (value) ? (c->dyn.field = (value), TRUE) : FALSE)

static inline __attribute__((always_inline)) BOOL dyn_changed_bytes(D3dContext *c, void *field, const void *value,
                                                                  SIZE_T size)
{
    if (!c->state_dirty && !memcmp(field, value, size))
        return FALSE;
    memcpy(field, value, size);
    return TRUE;
}

static void emit_rasterizer(D3dContext *c, VkCommandBuffer cmd)
{
    D3dDevice *device = c->child.device;
    D3dVk *vk = &device->vk;
    const D3D11_RASTERIZER_DESC2 *rs = c->rasterizer ? &c->rasterizer->desc : &DEFAULT_RS;
    static const VkCullModeFlags CULL[] = {VK_CULL_MODE_NONE, VK_CULL_MODE_NONE, VK_CULL_MODE_FRONT_BIT,
                                           VK_CULL_MODE_BACK_BIT};
    /* stream output may rasterize a stream other than the first, or none. */
    D3dShader *gs = c->stages[D3D_GS].shader;
    UINT stream = gs && gs->so ? gs->rasterized_stream : 0;
    if (DYN_CHANGED(discard, (UINT)(stream == D3D11_SO_NO_RASTERIZED_STREAM)))
        vk->vkCmdSetRasterizerDiscardEnable(cmd, c->dyn.discard);
    if (DYN_CHANGED(cull, (UINT)CULL[rs->CullMode]))
        vk->vkCmdSetCullMode(cmd, c->dyn.cull);
    if (DYN_CHANGED(front, (UINT)(rs->FrontCounterClockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE)))
        vk->vkCmdSetFrontFace(cmd, (VkFrontFace)c->dyn.front);
    if (DYN_CHANGED(polygon, (UINT)(rs->FillMode == D3D11_FILL_WIREFRAME ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL)))
        vk->vkCmdSetPolygonModeEXT(cmd, (VkPolygonMode)c->dyn.polygon);
    if (DYN_CHANGED(bias_enable, (UINT)(rs->DepthBias || rs->SlopeScaledDepthBias)))
        vk->vkCmdSetDepthBiasEnable(cmd, c->dyn.bias_enable);
    float bias[3] = {(float)rs->DepthBias, rs->DepthBiasClamp, rs->SlopeScaledDepthBias};
    if (dyn_changed_bytes(c, c->dyn.bias, bias, sizeof(bias)))
        vk->vkCmdSetDepthBias(cmd, bias[0], bias[1], bias[2]);
    /* direct3d always clamps depth to the viewport, so disabling clipping leaves only the clamp. */
    if (device->has_depth_clip) {
        if (DYN_CHANGED(clamp, TRUE))
            vk->vkCmdSetDepthClampEnableEXT(cmd, TRUE);
        if (DYN_CHANGED(clip, (UINT)rs->DepthClipEnable))
            vk->vkCmdSetDepthClipEnableEXT(cmd, c->dyn.clip);
    } else if (DYN_CHANGED(clamp, (UINT)!rs->DepthClipEnable)) {
        vk->vkCmdSetDepthClampEnableEXT(cmd, c->dyn.clamp);
    }
    if (c->state_dirty) {
        vk->vkCmdSetLineWidth(cmd, 1.0f);
        if (device->has_tessellation)
            vk->vkCmdSetTessellationDomainOriginEXT(cmd, VK_TESSELLATION_DOMAIN_ORIGIN_UPPER_LEFT);
        /* features enabled for direct3d 12 whose state shader objects need set. */
        if (device->has_conservative)
            vk->vkCmdSetConservativeRasterizationModeEXT(cmd, VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT);
        if (device->has_vrs) {
            const VkExtent2D one = {1, 1};
            const VkFragmentShadingRateCombinerOpKHR keep[2] = {VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR,
                                                                VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR};
            vk->vkCmdSetFragmentShadingRateKHR(cmd, &one, keep);
        }
    }
    VkPrimitiveTopology t = topology(c->topology);
    if (DYN_CHANGED(topology, (UINT)t))
        vk->vkCmdSetPrimitiveTopology(cmd, t);
    /* direct3d 10 and later always cut strips at the all ones index, direct3d 9 does not. */
    UINT restart = !(c->topology & MIME_TOPOLOGY_D3D9) &&
                   (t == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP || t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP ||
                    t == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY ||
                    t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY);
    if (DYN_CHANGED(restart, restart))
        vk->vkCmdSetPrimitiveRestartEnable(cmd, restart);
    if (device->has_tessellation) {
        UINT points = t == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST ? c->topology - D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST + 1 : 1;
        if (DYN_CHANGED(points, points))
            vk->vkCmdSetPatchControlPointsEXT(cmd, points);
    }
    if (device->has_transform_feedback && DYN_CHANGED(stream, stream < 4 ? stream : 0))
        vk->vkCmdSetRasterizationStreamEXT(cmd, c->dyn.stream);
}

static void emit_output_merger(D3dContext *c, VkCommandBuffer cmd)
{
    D3dDevice *device = c->child.device;
    D3dVk *vk = &device->vk;
    const D3D11_DEPTH_STENCIL_DESC *ds = c->depth_stencil ? &c->depth_stencil->desc : &DEFAULT_DS;
    BOOL has_depth = c->dsv && (c->dsv->range.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT);
    BOOL has_stencil = c->dsv && (c->dsv->range.aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT);
    if (DYN_CHANGED(depth_test, (UINT)(ds->DepthEnable && has_depth)))
        vk->vkCmdSetDepthTestEnable(cmd, c->dyn.depth_test);
    if (DYN_CHANGED(depth_write, (UINT)(ds->DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL && has_depth &&
                                        !(c->dsv->desc.dsv.Flags & D3D11_DSV_READ_ONLY_DEPTH))))
        vk->vkCmdSetDepthWriteEnable(cmd, c->dyn.depth_write);
    if (DYN_CHANGED(depth_op, (UINT)(ds->DepthFunc - 1)))
        vk->vkCmdSetDepthCompareOp(cmd, (VkCompareOp)c->dyn.depth_op);
    if (c->state_dirty)
        vk->vkCmdSetDepthBoundsTestEnable(cmd, FALSE);
    if (DYN_CHANGED(stencil_test, (UINT)(ds->StencilEnable && has_stencil)))
        vk->vkCmdSetStencilTestEnable(cmd, c->dyn.stencil_test);
    BOOL stencil_writes = !(c->dsv && (c->dsv->desc.dsv.Flags & D3D11_DSV_READ_ONLY_STENCIL));
    const D3D11_DEPTH_STENCILOP_DESC *faces[2] = {&ds->FrontFace, &ds->BackFace};
    for (UINT i = 0; i < 2; i++) {
        UINT ops[4] = {
            stencil_writes ? stencil_op(faces[i]->StencilFailOp) : VK_STENCIL_OP_KEEP,
            stencil_writes ? stencil_op(faces[i]->StencilPassOp) : VK_STENCIL_OP_KEEP,
            stencil_writes ? stencil_op(faces[i]->StencilDepthFailOp) : VK_STENCIL_OP_KEEP,
            faces[i]->StencilFunc - 1
        };
        if (dyn_changed_bytes(c, c->dyn.stencil_ops[i], ops, sizeof(ops)))
            vk->vkCmdSetStencilOp(cmd, i ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT, (VkStencilOp)ops[0],
                                  (VkStencilOp)ops[1], (VkStencilOp)ops[2], (VkCompareOp)ops[3]);
    }
    if (DYN_CHANGED(compare_mask, (UINT)ds->StencilReadMask))
        vk->vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, c->dyn.compare_mask);
    if (DYN_CHANGED(write_mask, (UINT)(stencil_writes ? ds->StencilWriteMask : 0)))
        vk->vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, c->dyn.write_mask);
    if (DYN_CHANGED(reference, c->stencil_ref & 0xFF))
        vk->vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, c->dyn.reference);

    const D3D11_BLEND_DESC1 *blend = c->blend ? &c->blend->desc : nullptr;
    VkBool32 enables[8];
    VkColorBlendEquationEXT equations[8];
    VkColorComponentFlags masks[8];
    VkBool32 logic = FALSE;
    VkLogicOp op = VK_LOGIC_OP_NO_OP;
    for (UINT i = 0; i < 8; i++) {
        const D3D11_RENDER_TARGET_BLEND_DESC1 *t = blend ? &blend->RenderTarget[i] : nullptr;
        enables[i] = t && t->BlendEnable;
        equations[i] = (VkColorBlendEquationEXT){
            t ? blend_factor(t->SrcBlend, FALSE) : VK_BLEND_FACTOR_ONE,
            t ? blend_factor(t->DestBlend, FALSE) : VK_BLEND_FACTOR_ZERO,
            t ? (VkBlendOp)(t->BlendOp - 1) : VK_BLEND_OP_ADD,
            t ? blend_factor(t->SrcBlendAlpha, TRUE) : VK_BLEND_FACTOR_ONE,
            t ? blend_factor(t->DestBlendAlpha, TRUE) : VK_BLEND_FACTOR_ZERO,
            t ? (VkBlendOp)(t->BlendOpAlpha - 1) : VK_BLEND_OP_ADD};
        masks[i] = t ? t->RenderTargetWriteMask & 0xF : 0xF;
        if (t && t->LogicOpEnable) {
            logic = TRUE;
            static const VkLogicOp LOGIC[] = {
                VK_LOGIC_OP_CLEAR,      VK_LOGIC_OP_SET,           VK_LOGIC_OP_COPY,         VK_LOGIC_OP_COPY_INVERTED,
                VK_LOGIC_OP_NO_OP,      VK_LOGIC_OP_INVERT,        VK_LOGIC_OP_AND,          VK_LOGIC_OP_NAND,
                VK_LOGIC_OP_OR,         VK_LOGIC_OP_NOR,           VK_LOGIC_OP_XOR,          VK_LOGIC_OP_EQUIVALENT,
                VK_LOGIC_OP_AND_REVERSE, VK_LOGIC_OP_AND_INVERTED, VK_LOGIC_OP_OR_REVERSE,  VK_LOGIC_OP_OR_INVERTED};
            op = LOGIC[t->LogicOp & 15];
        }
    }
    if (dyn_changed_bytes(c, c->dyn.blend_enables, enables, sizeof(enables)))
        vk->vkCmdSetColorBlendEnableEXT(cmd, 0, 8, enables);
    if (dyn_changed_bytes(c, c->dyn.equations, equations, sizeof(equations)))
        vk->vkCmdSetColorBlendEquationEXT(cmd, 0, 8, equations);
    if (dyn_changed_bytes(c, c->dyn.color_masks, masks, sizeof(masks)))
        vk->vkCmdSetColorWriteMaskEXT(cmd, 0, 8, masks);
    if (device->has_logic_op) {
        if (DYN_CHANGED(logic, (UINT)logic))
            vk->vkCmdSetLogicOpEnableEXT(cmd, logic);
        if (DYN_CHANGED(logic_op, (UINT)op))
            vk->vkCmdSetLogicOpEXT(cmd, op);
    }
    if (dyn_changed_bytes(c, c->dyn.blend_constants, c->blend_factor, sizeof(c->dyn.blend_constants)))
        vk->vkCmdSetBlendConstants(cmd, c->blend_factor);
    if (DYN_CHANGED(alpha_to_coverage, (UINT)(blend && blend->AlphaToCoverageEnable)))
        vk->vkCmdSetAlphaToCoverageEnableEXT(cmd, c->dyn.alpha_to_coverage);
    VkSampleMask mask = c->sample_mask;
    UINT samples = c->render_samples ? c->render_samples : 1;
    BOOL samples_changed = DYN_CHANGED(samples, samples);
    if (samples_changed)
        vk->vkCmdSetRasterizationSamplesEXT(cmd, (VkSampleCountFlagBits)samples);
    if (DYN_CHANGED(sample_mask, (UINT)mask) || samples_changed)
        vk->vkCmdSetSampleMaskEXT(cmd, (VkSampleCountFlagBits)samples, &mask);
}

/* the layout's slots with the bound strides, and the attributes. */
static void emit_vertex_input(D3dContext *c, VkCommandBuffer cmd)
{
    D3dDevice *device = c->child.device;
    D3dVk *vk = &device->vk;
    VkVertexInputBindingDescription2EXT bindings[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT];
    UINT count = 0;
    D3dInputLayout *layout = c->layout;
    if (layout)
        for (UINT slots = layout->slot_mask; slots; slots &= slots - 1) {
            UINT i = (UINT)__builtin_ctz(slots);
            VkVertexInputBindingDescription2EXT *b = &bindings[count++];
            b->sType = VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT;
            b->pNext = nullptr;
            b->binding = i;
            b->stride = c->vb_stride[i];
            b->inputRate = layout->instanced[i] ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
            /* a step rate of 0 gives every instance the first element. */
            UINT step = layout->instanced[i] ? layout->step_rate[i] : 1;
            b->divisor = (step > 1 && device->has_divisor) || (!step && device->has_zero_divisor) ? step : 1;
        }
    vk->vkCmdSetVertexInputEXT(cmd, count, bindings, layout ? layout->count : 0, layout ? layout->attributes : nullptr);
}

static void emit_buffers(D3dContext *c, VkCommandBuffer cmd)
{
    D3dVk *vk = &c->child.device->vk;
    for (UINT i = 0; i < c->vb_high; i++) {
        D3dResource *r = c->vb[i];
        if (r && c->vb_version[i] == r->buf.version && !c->ia_dirty)
            continue;
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceSize offset = 0, size = VK_WHOLE_SIZE;
        if (r && c->vb_offset[i] < r->buf.size) {
            if (!D3dContextBufferRange(c, r, 0, &buffer, &offset))
                return;
            offset += c->vb_offset[i];
            size = r->buf.size - c->vb_offset[i];
            c->vb_version[i] = r->buf.version;
        } else if (!r) {
            continue;
        }
        /* the stride again, which the vertex input already gives: some drivers read it here. */
        VkDeviceSize stride = c->vb_stride[i];
        if (buffer) {
            vk->vkCmdBindVertexBuffers2(cmd, i, 1, &buffer, &offset, &size, &stride);
            D3dContextUse(c, r);
        }
    }
    if (c->ib && (c->ia_dirty || c->ib_version != c->ib->buf.version) && c->ib_offset < c->ib->buf.size) {
        VkBuffer buffer;
        VkDeviceSize offset;
        if (!D3dContextBufferRange(c, c->ib, 0, &buffer, &offset))
            return;
        vk->vkCmdBindIndexBuffer(cmd, buffer, offset + c->ib_offset,
                                 c->ib_format == DXGI_FORMAT_R16_UINT ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
        c->ib_version = c->ib->buf.version;
        D3dContextUse(c, c->ib);
    }
    c->ia_dirty = FALSE;
}

/* ------------------------------------------------------------------ binding tables */

static UINT cb_range(const D3dStageState *s, UINT slot, const D3dResource *r, UINT *first)
{
    if (s->cb_first[slot] > r->buf.size / 16)
        return 0;
    *first = s->cb_first[slot] * 16;
    UINT count = D3D_MIN(s->cb_count[slot], D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT);
    return D3D_MIN(count * 16, r->buf.size - *first);
}

/* also returns the resource behind the entry. */
static UINT table_value(D3dContext *c, D3dStage stage, UINT entry, D3dResource **resource)
{
    D3dStageState *s = &c->stages[stage];
    const DxbcShaderInfo *info = &s->shader->info;
    *resource = nullptr;
    if (entry == DXBC_TABLE_SAMPLE_COUNT)
        return c->render_samples ? c->render_samples : 1;
    if (entry < DXBC_TABLE_SAMPLER) {
        UINT i = entry - DXBC_TABLE_CB;
        D3dResource *r = s->cb[i];
        if (!r)
            return 0;
        *resource = r;
        UINT first;
        UINT size = cb_range(s, i, r, &first);
        if (!size)
            return 0;
        BOOL deferred = c->type == D3D11_DEVICE_CONTEXT_DEFERRED;
        if (deferred && (D3dDefaultCb(r) || D3dContextListRange(c, r))) {
            VkBuffer buffer;
            VkDeviceSize offset;
            if (!D3dContextBufferRange(c, r, 0, &buffer, &offset))
                return 0;
            UINT index = D3dListCbvIndex(c->child.device, buffer, offset + first, size);
            if (!index)
                list_oom(c);
            return index;
        }
        return D3dBufferCbv(r, first, size, deferred);
    }
    if (entry < DXBC_TABLE_SRV) {
        D3dSamplerState *sampler = s->sampler[entry - DXBC_TABLE_SAMPLER];
        return sampler ? sampler->heap_index : 0;
    }
    if (entry < DXBC_TABLE_UAV) {
        UINT i = entry - DXBC_TABLE_SRV;
        D3dView *v = s->srv[i];
        if (!v)
            return 0;
        D3dViewRefresh(v);
        *resource = v->resource;
        /* a view of the wrong kind for the shader's declaration reads as null. */
        UINT kind = info->srv_kind[i] == DXBC_SLOT_STORAGE_BUFFER ? D3D_HEAP_STORAGE_BUFFER
                    : info->srv_kind[i] == DXBC_SLOT_BUFFER       ? D3D_HEAP_UNIFORM_TEXEL
                                                                  : D3D_HEAP_SAMPLED_IMAGE;
        /* a texture that got no image reads as none. */
        if (kind == D3D_HEAP_SAMPLED_IMAGE && !v->image_view)
            return 0;
        return v->heap_kind == kind ? v->heap_index : 0;
    }
    D3dView *const *uavs = stage == D3D_CS ? s->uav : c->om_uav;
    BOOL counter = entry >= DXBC_TABLE_UAV_COUNTER;
    UINT i = counter ? entry - DXBC_TABLE_UAV_COUNTER : entry - DXBC_TABLE_UAV;
    D3dView *v = uavs[i];
    if (!v)
        return 0;
    D3dViewRefresh(v);
    *resource = v->resource;
    if (counter)
        return v->counter_index;
    UINT kind = info->uav_kind[i] == DXBC_SLOT_STORAGE_BUFFER ? D3D_HEAP_STORAGE_BUFFER
                : info->uav_kind[i] == DXBC_SLOT_BUFFER       ? D3D_HEAP_STORAGE_TEXEL
                                                              : D3D_HEAP_STORAGE_IMAGE;
    return v->heap_kind == kind ? v->heap_index : 0;
}

static void build_table(D3dContext *c, D3dStage stage, D3dBindingTable *t)
{
    D3dStageState *s = &c->stages[stage];
    const DxbcShaderInfo *info = &s->shader->info;
    UINT64 cur_epoch = __atomic_load_n(&c->child.device->buffer_binding_epoch, __ATOMIC_ACQUIRE);
    UINT nb = 0;
    for (UINT k = 0; k < info->table_count; k++) {
        D3dResource *r;
        t->entries[k] = table_value(c, stage, info->table_entries[k], &r);
        s->table_resources[k] = r;
        /* A list's working range is independent of concurrent live renames. */
        if (r && r->dimension == D3D11_RESOURCE_DIMENSION_BUFFER &&
            !(c->type == D3D11_DEVICE_CONTEXT_DEFERRED && D3dDefaultCb(r))) {
            s->table_versions[k] = r->buf.version;
            s->table_buf_idx[nb++] = (UCHAR)k;
        }
        D3dContextUse(c, r);
    }
    s->table_buf_count = nb;
    s->table_checked_epoch = cur_epoch;
}

/* stale when a buffer the table read was renamed since. */
static inline __attribute__((always_inline)) BOOL table_stale(D3dDevice *device, D3dStageState *s,
                                                              D3dDrawSample *sample)
{
    UINT nb = s->table_buf_count;
    if (!nb) {
        if (sample)
            sample->table_checks++;
        return FALSE;
    }
    UINT64 cur_epoch = __atomic_load_n(&device->buffer_binding_epoch, __ATOMIC_ACQUIRE);
    if (s->table_checked_epoch == cur_epoch) {
        if (sample)
            sample->table_checks++;
        return FALSE;
    }
    for (UINT i = 0; i < nb; i++) {
        UINT k = s->table_buf_idx[i];
        const D3dResource *r = s->table_resources[k];
        if (r->buf.version != s->table_versions[k]) {
            if (sample) {
                sample->table_checks++;
                sample->table_entries += i + 1;
                sample->stale_tables++;
            }
            return TRUE;
        }
    }
    s->table_checked_epoch = cur_epoch;
    if (sample) {
        sample->table_checks++;
        sample->table_entries += nb;
    }
    return FALSE;
}

static inline UINT active_stages(UINT stages, BOOL compute)
{
    return stages & (compute ? 1u << D3D_CS : (1u << D3D_CS) - 1);
}

static void emit_direct_cbs(D3dContext *c, VkCommandBuffer cmd, BOOL compute)
{
    D3dDevice *device = c->child.device;
    if (!device->cb_layout)
        return;
    VkDescriptorBufferInfo infos[DXBC_DIRECT_CB_BINDINGS];
    VkWriteDescriptorSet writes[DXBC_DIRECT_CB_BINDINGS];
    UINT n = 0;
    for (UINT stages = active_stages(c->direct_cb_stages, compute); stages; stages &= stages - 1) {
        UINT stage = (UINT)__builtin_ctz(stages);
        D3dStageState *s = &c->stages[stage];
        UINT mask = s->shader->info.direct_cb_mask;
        while (mask) {
            UINT slot = (UINT)__builtin_ctz(mask);
            mask &= mask - 1;
            int binding = dxbc_direct_cb_binding(s->shader->info.program, slot);
            if (binding < 0)
                continue;
            D3dResource *r = s->cb[slot];
            VkBuffer buf = VK_NULL_HANDLE;
            VkDeviceSize off = 0, rng = VK_WHOLE_SIZE;
            if (r) {
                D3dContextUse(c, r);
                UINT first;
                UINT size = cb_range(s, slot, r, &first);
                if (size) {
                    if (!D3dContextBufferRange(c, r, 0, &buf, &off))
                        return;
                    off += first;
                    rng = size;
                }
            }
            if (!buf && !device->has_null_descriptor) {
                buf = device->null_buffer.buffer;
                off = device->null_buffer.offset;
                rng = 256;
            }
            if (c->pushed_cb[compute][binding].valid && c->pushed_cb[compute][binding].buffer == buf &&
                c->pushed_cb[compute][binding].offset == off && c->pushed_cb[compute][binding].range == rng)
                continue;
            c->pushed_cb[compute][binding].buffer = buf;
            c->pushed_cb[compute][binding].offset = off;
            c->pushed_cb[compute][binding].range = rng;
            c->pushed_cb[compute][binding].valid = TRUE;
            infos[n] = (VkDescriptorBufferInfo){buf, off, rng};
            writes[n] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            writes[n].dstBinding = (UINT)binding;
            writes[n].descriptorCount = 1;
            writes[n].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            writes[n].pBufferInfo = &infos[n];
            n++;
        }
    }
    if (n) {
        VkPipelineBindPoint point = compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
        device->vk.vkCmdPushDescriptorSetKHR(cmd, point, device->pipeline_layout, DXBC_SET_CB, n, writes);
    }
}

/*
 * uploads and binds the tables of stages whose bindings changed. the other
 * stages only mark their resources used, once per submission or list.
 */
static BOOL emit_tables(D3dContext *c, VkCommandBuffer cmd, BOOL compute, D3dDrawSample *sample)
{
    D3dDevice *device = c->child.device;
    BOOL changed = FALSE;
    UINT64 epoch = c->type == D3D11_DEVICE_CONTEXT_IMMEDIATE ? device->next_serial : c->list_id;
#ifndef NDEBUG
    UINT shaders = 0, direct = 0;
    for (UINT i = 0; i < D3D_STAGES; i++) {
        D3dShader *shader = c->stages[i].shader;
        if (shader)
            shaders |= 1u << i;
        if (shader && shader->info.direct_cb_mask)
            direct |= 1u << i;
    }
    if (shaders != c->shader_stages || direct != c->direct_cb_stages)
        __builtin_trap();
#endif
    for (UINT stages = active_stages(c->shader_stages, compute); stages; stages &= stages - 1) {
        UINT stage = (UINT)__builtin_ctz(stages);
        D3dStageState *s = &c->stages[stage];
        if (s->table_valid && !table_stale(device, s, sample)) {
            if (s->table_epoch != epoch) {
                if (sample)
                    sample->epoch_resources += s->shader->info.table_count;
                for (UINT k = 0; k < s->shader->info.table_count; k++)
                    D3dContextUse(c, s->table_resources[k]);
                s->table_epoch = epoch;
            }
            continue;
        }
        UINT count = s->shader->info.table_count;
        D3dBindingTable table;
        if (sample)
            sample->table_rebuilds++;
        build_table(c, stage, &table);
        if (FAILED(c->list_error))
            return FALSE;
        s->table_epoch = epoch;
        /* the set's descriptors span a whole table: reserve room for one, advance only by used. */
        D3dRingSlice slice;
        VkDeviceSize used = D3D_ALIGN(count * sizeof(UINT), 16);
        if (!context_ring_alloc_reserved(c, sizeof(table), used,
                                         device->properties.limits.minUniformBufferOffsetAlignment, &slice))
            return list_oom(c);
        memcpy(slice.mapped, table.entries, count * sizeof(UINT));
        VkDescriptorSet set = c->table_set;
        if (slice.chunk != c->table_chunk) {
            set = D3dRingTableSet(device, slice.chunk);
            if (!set)
                return list_oom(c);
        }
        s->table_valid = TRUE;
        /* the restart below keeps this stage's table and must bind its offset. */
        c->table_offsets[stage] = (UINT)slice.chunk_offset;
        if (slice.chunk != c->table_chunk) {
            /* a new chunk needs its own set, and the other stages' tables uploaded into it again. */
            c->table_chunk = slice.chunk;
            c->table_set = set;
            for (UINT k = 0; k < D3D_STAGES; k++)
                if (k != stage)
                    c->stages[k].table_valid = FALSE;
            c->tables_bound[0] = c->tables_bound[1] = FALSE;
            if (stage != (compute ? D3D_CS : D3D_VS)) {
                /* the stages before this one have tables in the old chunk: start over. */
                return emit_tables(c, cmd, compute, sample);
            }
        }
        changed = TRUE;
    }
    VkPipelineBindPoint point = compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
    D3dVk *vk = &device->vk;
    if (!c->heap_bound[compute]) {
        vk->vkCmdBindDescriptorSets(cmd, point, device->pipeline_layout, 0, 1, &device->heap.set, 0, nullptr);
        c->heap_bound[compute] = TRUE;
    }
    if (c->table_set && (changed || !c->tables_bound[compute])) {
        vk->vkCmdBindDescriptorSets(cmd, point, device->pipeline_layout, 1, 1, &c->table_set, D3D_STAGES,
                                    c->table_offsets);
        c->tables_bound[compute] = TRUE;
    }
    emit_direct_cbs(c, cmd, compute);
    return SUCCEEDED(c->list_error);
}

/* ------------------------------------------------------------------ rendering */

/* the area all bound targets cover, and the layer count. */
static VkExtent2D render_area(D3dContext *c, UINT *layers)
{
    VkExtent2D area = {~0u, ~0u};
    UINT l = ~0u;
    for (UINT i = 0; i < c->rtv_count; i++)
        if (c->rtv[i]) {
            area.width = D3D_MIN(area.width, c->rtv[i]->extent.width);
            area.height = D3D_MIN(area.height, c->rtv[i]->extent.height);
            l = D3D_MIN(l, c->rtv[i]->range.layerCount);
        }
    if (c->dsv) {
        area.width = D3D_MIN(area.width, c->dsv->extent.width);
        area.height = D3D_MIN(area.height, c->dsv->extent.height);
        l = D3D_MIN(l, c->dsv->range.layerCount);
    }
    if (area.width == ~0u) {
        /* without targets, rendering that only writes views uses the viewport's extent. */
        area.width = c->viewport_count ? (UINT)D3D_MAX(c->viewports[0].TopLeftX + c->viewports[0].Width, 1) : 1;
        area.height = c->viewport_count ? (UINT)D3D_MAX(c->viewports[0].TopLeftY + c->viewports[0].Height, 1) : 1;
        l = 1;
    }
    *layers = l;
    return area;
}

static const VkPipelineStageFlags2 STAGE_VK[D3D_STAGES] = {
    VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
    VK_PIPELINE_STAGE_2_TESSELLATION_CONTROL_SHADER_BIT,
    VK_PIPELINE_STAGE_2_TESSELLATION_EVALUATION_SHADER_BIT,
    VK_PIPELINE_STAGE_2_GEOMETRY_SHADER_BIT,
    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
};

/* returns whether a pending clear can merge into the upcoming render pass. */
static BOOL clear_matches_targets(const D3dContext *c, const D3dView *view, VkExtent2D area, UINT layers)
{
    if (view->extent.width != area.width || view->extent.height != area.height || view->range.layerCount != layers)
        return FALSE;
    /* An input can read a read-only aspect during this pass. Complete its clear first. */
    if (c->dsv == view)
        return written_aspects(view) == view->range.aspectMask;
    for (UINT i = 0; i < c->rtv_count; i++)
        if (c->rtv[i] == view)
            return TRUE;
    return FALSE;
}

/* flushes any queued clears that will not merge into the upcoming render pass. */
static void flush_other_clears(D3dContext *c)
{
    if (!c->pending_clear_count)
        return;
    UINT layers;
    VkExtent2D area = render_area(c, &layers);
    BOOL any_other = FALSE;
    for (UINT i = 0; i < c->pending_clear_count; i++)
        if (!clear_matches_targets(c, c->pending_clears[i].view, area, layers)) {
            any_other = TRUE;
            break;
        }
    if (!any_other)
        return;
    /* partition matching clears to keep and flush the rest. */
    struct D3dPendingClear keep[D3D_PENDING_CLEARS], flush[D3D_PENDING_CLEARS];
    UINT keep_n = 0, flush_n = 0;
    for (UINT i = 0; i < c->pending_clear_count; i++) {
        if (clear_matches_targets(c, c->pending_clears[i].view, area, layers))
            keep[keep_n++] = c->pending_clears[i];
        else
            flush[flush_n++] = c->pending_clears[i];
    }
    memcpy(c->pending_clears, flush, flush_n * sizeof(flush[0]));
    c->pending_clear_count = flush_n;
    D3dContextFlushClears(c);
    memcpy(c->pending_clears, keep, keep_n * sizeof(keep[0]));
    c->pending_clear_count = keep_n;
}

static void begin_rendering(D3dContext *c, VkCommandBuffer cmd)
{
    D3dDevice *device = c->child.device;
    VkRenderingAttachmentInfo colors[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
    VkRenderingAttachmentInfo depth = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingAttachmentInfo stencil = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    UINT layers;
    VkExtent2D area = render_area(c, &layers);
    UINT samples = 0;
    c->rp_wrote_uav = c->rp_wrote_so = FALSE;
    D3dPassFormats formats = {};
    formats.color_count = c->rtv_count;
    for (UINT i = 0; i < c->rtv_count; i++) {
        colors[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        D3dView *v = c->rtv[i];
        if (!v)
            continue;
        colors[i].imageView = v->image_view;
        colors[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        colors[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        colors[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        formats.colors[i] = v->format;
        samples = v->samples;
        D3dContextUse(c, v->resource);
    }
    VkRenderingInfo info = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea.extent = area;
    info.layerCount = layers;
    info.colorAttachmentCount = c->rtv_count;
    info.pColorAttachments = colors;
    if (c->dsv) {
        depth.imageView = c->dsv->image_view;
        depth.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        stencil = depth;
        samples = c->dsv->samples;
        if (c->dsv->range.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) {
            info.pDepthAttachment = &depth;
            formats.depth = c->dsv->format;
        }
        if (c->dsv->range.aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT) {
            info.pStencilAttachment = &stencil;
            formats.stencil = c->dsv->format;
        }
        D3dContextUse(c, c->dsv->resource);
    }
    if (memcmp(&formats, &c->pass_formats, sizeof(formats))) {
        c->pass_formats = formats;
        c->shaders_dirty = TRUE;
    }
    /* consume any matching queued clears as LOAD_OP_CLEAR. */
    if (c->pending_clear_count) {
        UINT left = 0;
        for (UINT k = 0; k < c->pending_clear_count; k++) {
            struct D3dPendingClear *pc = &c->pending_clears[k];
            BOOL used = FALSE;
            if (pc->view->extent.width == area.width && pc->view->extent.height == area.height &&
                pc->view->range.layerCount == layers) {
                if (c->dsv == pc->view) {
                    if (pc->aspects & VK_IMAGE_ASPECT_DEPTH_BIT) {
                        depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                        depth.clearValue.depthStencil.depth = pc->value.depthStencil.depth;
                    }
                    if (pc->aspects & VK_IMAGE_ASPECT_STENCIL_BIT) {
                        stencil.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                        stencil.clearValue.depthStencil.stencil = pc->value.depthStencil.stencil;
                    }
                    used = TRUE;
                } else {
                    for (UINT i = 0; i < c->rtv_count; i++)
                        if (c->rtv[i] == pc->view) {
                            colors[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                            colors[i].clearValue = pc->value;
                            used = TRUE;
                        }
                }
            }
            if (used)
                pc->view->iface.rtv.lpVtbl->Release(&pc->view->iface.rtv);
            else
                c->pending_clears[left++] = *pc;
        }
        c->pending_clear_count = left;
    }
    if (c->dsv) {
      UINT ro = c->dsv->desc.dsv.Flags;
      if ((ro & D3D11_DSV_READ_ONLY_DEPTH) &&
          depth.loadOp != VK_ATTACHMENT_LOAD_OP_CLEAR)
        depth.storeOp = VK_ATTACHMENT_STORE_OP_NONE;
      if ((ro & D3D11_DSV_READ_ONLY_STENCIL) &&
          stencil.loadOp != VK_ATTACHMENT_LOAD_OP_CLEAR)
        stencil.storeOp = VK_ATTACHMENT_STORE_OP_NONE;
      c->rp_dsv_store =
        (info.pDepthAttachment &&
         depth.storeOp == VK_ATTACHMENT_STORE_OP_STORE) ||
        (info.pStencilAttachment &&
         stencil.storeOp == VK_ATTACHMENT_STORE_OP_STORE);
    }
    else {
      c->rp_dsv_store = FALSE;
    }
    if (!samples)
        samples = c->rasterizer && c->rasterizer->desc.ForcedSampleCount ? c->rasterizer->desc.ForcedSampleCount : 1;
    /* query segments begun for dispatches end outside the render pass instance. */
    D3dQueriesClose(c, cmd);
    device->vk.vkCmdBeginRendering(cmd, &info);
    c->rendering = TRUE;
    c->targets_dirty = FALSE;
    if (c->render_samples != samples || c->render_color_count != c->rtv_count)
        c->om_dirty = TRUE;
    /* pixel shaders may read the sample count from their table. */
    if (c->render_samples != samples)
        c->stages[D3D_PS].table_valid = FALSE;
    c->render_samples = samples;
    c->render_color_count = c->rtv_count;
    c->viewports_dirty = TRUE;
}

/* ------------------------------------------------------------------ stream output */

/* needs a geometry shader with a declaration and buffers to write. */
static BOOL streams_out(D3dContext *c)
{
    D3dShader *gs = c->stages[D3D_GS].shader;
    if (!gs || !gs->so || !c->child.device->has_transform_feedback)
        return FALSE;
    for (UINT i = 0; i < D3D11_SO_BUFFER_SLOT_COUNT; i++)
        if (c->so[i])
            return TRUE;
    return FALSE;
}

/* the targets and their written byte counters, with the dummy for empty slots. */
static void stream_output_buffers(D3dContext *c, VkBuffer *buffers, VkDeviceSize *offsets, VkDeviceSize *sizes,
                                  VkBuffer *counters, VkDeviceSize *counter_offsets)
{
    D3dDevice *device = c->child.device;
    for (UINT i = 0; i < D3D11_SO_BUFFER_SLOT_COUNT; i++) {
        D3dResource *r = c->so[i];
        buffers[i] = r ? r->buf.buffer : device->so_dummy.buffer;
        offsets[i] = r ? r->buf.offset : device->so_dummy.offset;
        sizes[i] = r ? r->buf.size : 4;
        counters[i] = r ? r->buf.buffer : VK_NULL_HANDLE;
        counter_offsets[i] = r ? r->buf.offset + r->buf.so_counter : 0;
    }
}

/* starts inside a render pass instance, at each buffer's written byte count. */
static void begin_stream_output(D3dContext *c, VkCommandBuffer cmd)
{
    D3dVk *vk = &c->child.device->vk;
    VkBuffer buffers[4], counters[4];
    VkDeviceSize offsets[4], sizes[4], counter_offsets[4];
    stream_output_buffers(c, buffers, offsets, sizes, counters, counter_offsets);
    vk->vkCmdBindTransformFeedbackBuffersEXT(cmd, 0, 4, buffers, offsets, sizes);
    vk->vkCmdBeginTransformFeedbackEXT(cmd, 0, 4, counters, counter_offsets);
    for (UINT i = 0; i < D3D11_SO_BUFFER_SLOT_COUNT; i++)
        D3dContextUse(c, c->so[i]);
    c->xfb_active = TRUE;
}

static void end_stream_output(D3dContext *c, VkCommandBuffer cmd)
{
    VkBuffer buffers[4], counters[4];
    VkDeviceSize offsets[4], sizes[4], counter_offsets[4];
    stream_output_buffers(c, buffers, offsets, sizes, counters, counter_offsets);
    c->child.device->vk.vkCmdEndTransformFeedbackEXT(cmd, 0, 4, counters, counter_offsets);
    c->xfb_active = FALSE;
}

/* the geometry shader input primitive, numbered like dcl_inputprimitive. */
static UINT input_primitive(D3dContext *c)
{
    switch (c->topology) {
    case D3D_PRIMITIVE_TOPOLOGY_POINTLIST:
        return 1;
    case D3D_PRIMITIVE_TOPOLOGY_LINELIST:
    case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP:
        return 2;
    case D3D_PRIMITIVE_TOPOLOGY_LINELIST_ADJ:
    case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ:
        return 6;
    case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ:
    case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ:
        return 7;
    default:
        break;
    }
    /* with patches, the tessellator output decides. */
    D3dShader *hs = c->stages[D3D_HS].shader;
    if (c->topology >= D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST && hs)
        return hs->info.tess_output_primitive <= 2 ? hs->info.tess_output_primitive : 3;
    return 3;
}

static VkPipelineStageFlags2 view_stages(const D3dContext *c)
{
    VkPipelineStageFlags2 stages = 0;
    for (UINT stage = D3D_VS; stage <= D3D_PS; stage++) {
        const D3dShader *shader = c->stages[stage].shader;
        if (shader && shader->info.uav_mask)
            stages |= STAGE_VK[stage];
    }
    return stages;
}

static BOOL writes_views(D3dContext *c)
{
    return view_stages(c) != 0;
}

/* checks hazards on a stage's bound shader inputs against prior writes. */
static void check_stage_hazards(D3dContext *c, D3dStage stage, BOOL include_uav, VkPipelineStageFlags2 *src_s,
                                VkAccessFlags2 *src_a, VkPipelineStageFlags2 *dst_s)
{
    D3dStageState *s = &c->stages[stage];
    if (!s->shader)
        return;
    VkPipelineStageFlags2 st = STAGE_VK[stage];
    const DxbcShaderInfo *info = &s->shader->info;
    UINT cb_mask = info->direct_cb_mask;
    while (cb_mask) {
        UINT slot = (UINT)__builtin_ctz(cb_mask);
        cb_mask &= cb_mask - 1;
        D3dResource *r = s->cb[slot];
        if (r && !r->buf.cb_chunk)
            check_read_hazard(c, r, st, src_s, src_a, dst_s);
    }
    for (UINT k = 0; k < info->table_count; k++) {
        UINT entry = info->table_entries[k];
        if (entry == DXBC_TABLE_SAMPLE_COUNT)
            continue;
        if (entry < DXBC_TABLE_SAMPLER) {
            D3dResource *r = s->cb[entry - DXBC_TABLE_CB];
            if (r && !r->buf.cb_chunk)
                check_read_hazard(c, r, st, src_s, src_a, dst_s);
        } else if (entry < DXBC_TABLE_SRV) {
            continue;
        } else if (entry < DXBC_TABLE_UAV) {
            D3dView *v = s->srv[entry - DXBC_TABLE_SRV];
            if (v)
                check_read_hazard(c, v->resource, st, src_s, src_a, dst_s);
        } else if (include_uav) {
            D3dView *const *uavs = stage == D3D_CS ? s->uav : c->om_uav;
            UINT i = entry >= DXBC_TABLE_UAV_COUNTER ? entry - DXBC_TABLE_UAV_COUNTER : entry - DXBC_TABLE_UAV;
            D3dView *v = uavs[i];
            if (v) {
                check_read_hazard(c, v->resource, st, src_s, src_a, dst_s);
                check_write_hazard(c, v->resource, ~0u, st, src_s, src_a, dst_s);
            }
        }
    }
}

static BOOL dsv_read_only(const D3dContext *c)
{
    if (!c->dsv || written_aspects(c->dsv))
        return FALSE;
    for (UINT i = 0; i < c->pending_clear_count; i++)
        if (c->pending_clears[i].view == c->dsv)
            return FALSE;
    return TRUE;
}

/* FALSE when the draw cannot happen. */
static inline __attribute__((always_inline)) BOOL prepare_draw_core(D3dContext *c, D3dDrawSample *sample, D3dResource *indirect)
{
    D3dDevice *device = c->child.device;
    D3dVk *vk = &device->vk;
    if (FAILED(device->removed) || !c->stages[D3D_VS].shader || !preserve_back_buffers(c, nullptr))
        return FALSE;
    if (__builtin_expect(
            c->rendering && c->cmd && c->draw_hazards_clean && !indirect &&
            !c->targets_dirty && !c->shaders_dirty && !c->compute_bound &&
            !c->pipeline_waiting &&
            !c->state_dirty && !c->rs_dirty && !c->om_dirty &&
            !c->viewports_dirty && !c->scissors_dirty && !c->vertex_input_dirty && !c->query_count &&
            !c->pending_clear_count && !c->xfb_active && !streams_out(c),
            1)) {
        VkCommandBuffer cmd = c->cmd->buffer;
        if (!emit_tables(c, cmd, FALSE, sample))
            return FALSE;
        emit_buffers(c, cmd);
        return TRUE;
    }
    begin_commands(c);
    draw_checkpoint(sample);
    if (!c->cmd)
        return FALSE;
    VkCommandBuffer cmd = c->cmd->buffer;
    BOOL so = streams_out(c);
    if (c->rendering && (c->targets_dirty || c->xfb_active != so))
        end_rendering(c);
    if (!c->rendering && c->pending_clear_count)
        flush_other_clears(c);
    if (c->type == D3D11_DEVICE_CONTEXT_IMMEDIATE && c->hazard_count &&
        (!c->draw_hazards_clean || indirect) &&
        (!c->rendering || c->hazard_write_count)) {
        VkPipelineStageFlags2 src_s = 0, dst_s = 0;
        VkAccessFlags2 src_a = 0;
        for (UINT i = 0; i < c->vb_high; i++)
            check_read_hazard(c, c->vb[i], VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT, &src_s, &src_a, &dst_s);
        check_read_hazard(c, c->ib, VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT, &src_s, &src_a, &dst_s);
        if (indirect)
            check_read_hazard(c, indirect, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, &src_s, &src_a, &dst_s);
        for (UINT st = D3D_VS; st <= D3D_PS; st++)
            check_stage_hazards(c, st, !c->rendering, &src_s, &src_a, &dst_s);
        if (src_s && c->rendering) {
            /* Closing the pass publishes new attachment, UAV and stream-output writes. */
            end_rendering(c);
            if (writes_views(c))
                for (UINT st = D3D_VS; st <= D3D_PS; st++)
                    check_stage_hazards(c, st, TRUE, &src_s, &src_a, &dst_s);
        }
        if (!c->rendering) {
            for (UINT i = 0; i < c->rtv_count; i++)
                if (c->rtv[i]) {
                    check_read_hazard(c, c->rtv[i]->resource, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, &src_s,
                                      &src_a, &dst_s);
                    check_write_hazard(c, c->rtv[i]->resource, ~0u, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                       &src_s, &src_a, &dst_s);
                }
            if (c->dsv) {
                VkPipelineStageFlags2 ds_st =
                    VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
                check_read_hazard(c, c->dsv->resource, ds_st, &src_s, &src_a, &dst_s);
                if (!dsv_read_only(c))
                    check_write_hazard(c, c->dsv->resource, ~0u, ds_st, &src_s, &src_a, &dst_s);
            }
            if (so)
                for (UINT i = 0; i < D3D11_SO_BUFFER_SLOT_COUNT; i++)
                    if (c->so[i])
                        check_write_hazard(c, c->so[i], ~0u, VK_PIPELINE_STAGE_2_TRANSFORM_FEEDBACK_BIT_EXT, &src_s,
                                           &src_a, &dst_s);
        }
        if (src_s)
            emit_scoped_barrier(c, cmd, src_s, src_a, dst_s);
    }
    if (!c->rendering) {
        if (c->pending_barrier) {
            D3dBarrier(cmd, device);
            c->pending_barrier = D3D_BARRIER_NONE;
            reset_hazards(c);
        }
        begin_rendering(c, cmd);
    }
    if (c->query_count)
        D3dQueriesOpen(c, cmd, TRUE);
    draw_checkpoint(sample);
    BOOL tables_ready = emit_tables(c, cmd, FALSE, sample);
    draw_checkpoint(sample);
    if (!tables_ready)
        return FALSE;
    D3dShader *gs = c->stages[D3D_GS].shader;
    VkShaderEXT gs_shader = gs ? D3dShaderVariant(gs, input_primitive(c)) : VK_NULL_HANDLE;
    D3dShader *ps = c->stages[D3D_PS].shader;
    BOOL dual = dual_source(c);
    VkShaderEXT ps_shader = !ps ? VK_NULL_HANDLE : dual ? D3dShaderDual(ps) : ps->shader;
    if (gs_shader != c->bound_gs || ps_shader != c->bound_ps || dual != c->bound_dual)
        c->shaders_dirty = TRUE;
    BOOL rebind = c->shaders_dirty || c->compute_bound;
    VkPipeline pipeline = rebind || c->pipeline_waiting
                              ? D3dPipelineFor(c, dual, &c->pipeline_waiting) : VK_NULL_HANDLE;
    if (FAILED(device->removed))
        return FALSE;
    if (pipeline) {
        vk->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        c->bound_gs = gs_shader;
        c->bound_ps = ps_shader;
        c->bound_dual = dual;
        c->shaders_dirty = FALSE;
        c->compute_bound = FALSE;
    } else if (rebind) {
        VkShaderStageFlagBits stages[7] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT,
                                           VK_SHADER_STAGE_GEOMETRY_BIT, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
                                           VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, VK_SHADER_STAGE_TASK_BIT_EXT,
                                           VK_SHADER_STAGE_MESH_BIT_EXT};
        D3dShader *hs = c->stages[D3D_HS].shader, *ds = c->stages[D3D_DS].shader;
        D3dShader *vs = c->stages[D3D_VS].shader;
        VkShaderEXT vs_shader = vs->shader, ds_shader = ds ? ds->shader : VK_NULL_HANDLE;
        if (device->lazy_shader_stages) {
            VkShaderStageFlagBits after_ds = gs_shader ? VK_SHADER_STAGE_GEOMETRY_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
            VkShaderStageFlagBits after_vs = hs ? VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT : after_ds;
            vs_shader = D3dShaderFeeding(vs, after_vs);
            if (ds)
                ds_shader = D3dShaderFeeding(ds, after_ds);
            if (!vs_shader || (ds && !ds_shader))
                return FALSE;
        }
        VkShaderEXT shaders[7] = {vs_shader, ps_shader, gs_shader, hs ? hs->shader : VK_NULL_HANDLE, ds_shader};
        UINT count = 2 + (device->has_geometry ? 1 : 0);
        if (device->has_tessellation) {
            if (!device->has_geometry) {
                stages[2] = stages[3], shaders[2] = shaders[3];
                stages[3] = stages[4], shaders[3] = shaders[4];
            }
            count += 2;
        }
        /* a device with mesh shaders needs those stages bound too, to nothing. */
        if (device->has_mesh) {
            stages[count] = VK_SHADER_STAGE_TASK_BIT_EXT;
            shaders[count++] = VK_NULL_HANDLE;
            stages[count] = VK_SHADER_STAGE_MESH_BIT_EXT;
            shaders[count++] = VK_NULL_HANDLE;
        }
        vk->vkCmdBindShadersEXT(cmd, count, stages, shaders);
        c->bound_gs = gs_shader;
        c->bound_ps = ps_shader;
        c->bound_dual = dual;
        c->shaders_dirty = FALSE;
        c->compute_bound = FALSE;
    }
    draw_checkpoint(sample);
    if (c->state_dirty || c->rs_dirty) {
        emit_rasterizer(c, cmd);
        c->rs_dirty = FALSE;
    }
    if (c->state_dirty || c->om_dirty) {
        emit_output_merger(c, cmd);
        c->om_dirty = FALSE;
    }
    if (c->state_dirty || c->viewports_dirty) {
        emit_viewports(c, cmd);
        c->scissors_dirty = TRUE;
        c->viewports_dirty = FALSE;
    }
    if (c->state_dirty || c->scissors_dirty) {
        emit_scissors(c, cmd);
        c->scissors_dirty = FALSE;
    }
    if (c->state_dirty || c->vertex_input_dirty) {
        emit_vertex_input(c, cmd);
        c->vertex_input_dirty = FALSE;
    }
    c->state_dirty = FALSE;
    draw_checkpoint(sample);
    if (so && !c->xfb_active)
        begin_stream_output(c, cmd);
    emit_buffers(c, cmd);
    if (!c->draw_hazards_clean || indirect) {
      for (UINT i = 0; i < c->vb_high; i++) {
        D3dContextUse(c, c->vb[i]);
        mark_read(c, c->vb[i], VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT);
      }
      D3dContextUse(c, c->ib);
      for (UINT i = 0; i < c->rtv_count; i++)
          if (c->rtv[i])
              D3dResourceMarkWritten(c->rtv[i]->resource);
      if (c->dsv)
          D3dResourceMarkWritten(c->dsv->resource);
      if (writes_views(c))
          for (UINT i = 0; i < D3D11_1_UAV_SLOT_COUNT; i++)
              if (c->om_uav[i])
                  D3dResourceMarkWritten(c->om_uav[i]->resource);
      mark_read(c, c->ib, VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT);
      if (indirect)
        mark_read(c, indirect, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT);
      if (c->type == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        for (UINT st = D3D_VS; st <= D3D_PS; st++) {
          D3dStageState *s = &c->stages[st];
          if (!s->shader)
            continue;
          VkPipelineStageFlags2 vkst = STAGE_VK[st];
          UINT cb_mask = s->shader->info.direct_cb_mask;
          while (cb_mask) {
            UINT slot = (UINT)__builtin_ctz(cb_mask);
            cb_mask &= cb_mask - 1;
            mark_read(c, s->cb[slot], vkst);
          }
          for (UINT k = 0; k < s->shader->info.table_count; k++)
            mark_read(c, s->table_resources[k], vkst);
        }
        if (writes_views(c))
          c->rp_wrote_uav = TRUE;
        if (so)
          c->rp_wrote_so = TRUE;
        if (c->rendering && !indirect)
          c->draw_hazards_clean = TRUE;
      }
    }
    return TRUE;
}

static const char *const DRAW_PROFILE_STAGES[] = {
    "prepare_total", "begin_commands", "rendering_queries", "emit_tables", "shader_binding", "dirty_states",
    "buffers_tracking",
};

static const char *const DRAW_PROFILE_COUNTERS[] = {
    "sampled_success", "sampled_failure", "table_checks", "table_entries_scanned", "tables_stale",
    "table_rebuilds", "table_epoch_resources",
};

/* The NULL specialization has no QPC reads. A sampled draw records only boundaries
 * and local table counters; histogram updates stay outside the measured interval. */
static BOOL prepare_draw(D3dContext *c, D3dResource *indirect)
{
    MimeStageProfile *p = c->draw_profile;
    if (!MimeStageProfileSample(p))
        return prepare_draw_core(c, nullptr, indirect);
    D3dDrawSample sample = {};
    sample.ticks[0] = MimeStageProfileNow();
    BOOL ready = prepare_draw_core(c, &sample, indirect);
    UINT64 end = MimeStageProfileNow();
    if (ready)
        sample.phases++;
    else if (!sample.phases)
        sample.phases = 1;
    /* A failed command allocation or table upload finishes the last reached phase. */
    sample.ticks[sample.phases] = end;
    MimeStageProfileAdd(p, 0, end - sample.ticks[0]);
    for (UINT i = 0; i < sample.phases; i++)
        MimeStageProfileAdd(p, i + 1, sample.ticks[i + 1] - sample.ticks[i]);
    p->counters[ready ? 0 : 1]++;
    p->counters[2] += sample.table_checks;
    p->counters[3] += sample.table_entries;
    p->counters[4] += sample.stale_tables;
    p->counters[5] += sample.table_rebuilds;
    p->counters[6] += sample.epoch_resources;
    return ready;
}

/* on deferred contexts, a draw that wrote views ends rendering so later work sees its writes. */
static void finish_draw(D3dContext *c)
{
    if (c->type != D3D11_DEVICE_CONTEXT_IMMEDIATE && writes_views(c))
        end_rendering(c);
}

static void STDMETHODCALLTYPE draw(ID3D11DeviceContext4 *iface, UINT count, UINT start)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    if (!count || !prepare_draw(c, nullptr))
        return;
    c->child.device->vk.vkCmdDraw(c->cmd->buffer, count, 1, start, 0);
    finish_draw(c);
}

static void STDMETHODCALLTYPE draw_indexed(ID3D11DeviceContext4 *iface, UINT count, UINT start, INT base)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    if (!count || !c->ib || !prepare_draw(c, nullptr))
        return;
    c->child.device->vk.vkCmdDrawIndexed(c->cmd->buffer, count, 1, start, base, 0);
    finish_draw(c);
}

static void STDMETHODCALLTYPE draw_instanced(ID3D11DeviceContext4 *iface, UINT count, UINT instances, UINT start,
                                             UINT start_instance)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    if (!count || !instances || !prepare_draw(c, nullptr))
        return;
    c->child.device->vk.vkCmdDraw(c->cmd->buffer, count, instances, start, start_instance);
    finish_draw(c);
}

static void STDMETHODCALLTYPE draw_indexed_instanced(ID3D11DeviceContext4 *iface, UINT count, UINT instances,
                                                     UINT start, INT base, UINT start_instance)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    if (!count || !instances || !c->ib || !prepare_draw(c, nullptr))
        return;
    c->child.device->vk.vkCmdDrawIndexed(c->cmd->buffer, count, instances, start, base, start_instance);
    finish_draw(c);
}

/* the vertex count is what stream output wrote to the first vertex buffer, past its offset. */
static void STDMETHODCALLTYPE draw_auto(ID3D11DeviceContext4 *iface)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    D3dResource *r = c->vb[0];
    if (!r || !r->buf.so_counter || !c->vb_stride[0] || !c->child.device->has_transform_feedback ||
        !prepare_draw(c, r))
        return;
    c->child.device->vk.vkCmdDrawIndirectByteCountEXT(c->cmd->buffer, 1, 0, r->buf.buffer,
                                                      r->buf.offset + r->buf.so_counter, c->vb_offset[0],
                                                      c->vb_stride[0]);
    finish_draw(c);
}

static void STDMETHODCALLTYPE draw_indexed_instanced_indirect(ID3D11DeviceContext4 *iface, ID3D11Buffer *buffer,
                                                              UINT offset)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    D3dResource *r = D3dResourceFrom((ID3D11Resource *)buffer);
    if (!r || !c->ib || !prepare_draw(c, r))
        return;
    D3dContextUse(c, r);
    VkBuffer args;
    VkDeviceSize base;
    if (!D3dContextBufferRange(c, r, 0, &args, &base))
        return;
    c->child.device->vk.vkCmdDrawIndexedIndirect(c->cmd->buffer, args, base + offset, 1, 20);
    finish_draw(c);
}

static void STDMETHODCALLTYPE draw_instanced_indirect(ID3D11DeviceContext4 *iface, ID3D11Buffer *buffer,
                                                      UINT offset)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    D3dResource *r = D3dResourceFrom((ID3D11Resource *)buffer);
    if (!r || !prepare_draw(c, r))
        return;
    D3dContextUse(c, r);
    VkBuffer args;
    VkDeviceSize base;
    if (!D3dContextBufferRange(c, r, 0, &args, &base))
        return;
    c->child.device->vk.vkCmdDrawIndirect(c->cmd->buffer, args, base + offset, 1, 16);
    finish_draw(c);
}

/* ------------------------------------------------------------------ compute */

static BOOL prepare_dispatch(D3dContext *c, D3dResource *indirect)
{
    D3dDevice *device = c->child.device;
    if (!c->stages[D3D_CS].shader)
        return FALSE;
    VkCommandBuffer cmd = D3dContextCommands(c, TRUE);
    if (!cmd)
        return FALSE;
    if (c->type == D3D11_DEVICE_CONTEXT_IMMEDIATE && c->hazard_count) {
        VkPipelineStageFlags2 src_s = 0, dst_s = 0;
        VkAccessFlags2 src_a = 0;
        if (indirect)
            check_read_hazard(c, indirect, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, &src_s, &src_a, &dst_s);
        check_stage_hazards(c, D3D_CS, TRUE, &src_s, &src_a, &dst_s);
        if (src_s)
            emit_scoped_barrier(c, cmd, src_s, src_a, dst_s);
    }
    if (!emit_tables(c, cmd, TRUE, nullptr))
        return FALSE;
    if (c->query_count)
        D3dQueriesOpen(c, cmd, FALSE);
    VkShaderEXT cs_shader = c->stages[D3D_CS].shader->shader;
    if (cs_shader != c->bound_cs) {
        VkShaderStageFlagBits stage = VK_SHADER_STAGE_COMPUTE_BIT;
        device->vk.vkCmdBindShadersEXT(cmd, 1, &stage, &cs_shader);
        c->bound_cs = cs_shader;
    }
    for (UINT i = 0; i < D3D11_1_UAV_SLOT_COUNT; i++)
        if (c->stages[D3D_CS].uav[i])
            D3dResourceMarkWritten(c->stages[D3D_CS].uav[i]->resource);
    return TRUE;
}

static void finish_dispatch(D3dContext *c, D3dResource *indirect)
{
    if (c->type != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        c->pending_barrier = TRUE;
        return;
    }
    if (indirect)
        mark_read(c, indirect, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT);
    D3dStageState *s = &c->stages[D3D_CS];
    const DxbcShaderInfo *info = &s->shader->info;
    UINT cb_mask = info->direct_cb_mask;
    while (cb_mask) {
        UINT slot = (UINT)__builtin_ctz(cb_mask);
        cb_mask &= cb_mask - 1;
        mark_read(c, s->cb[slot], VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    }
    for (UINT k = 0; k < info->table_count; k++) {
        UINT entry = info->table_entries[k];
        if (entry >= DXBC_TABLE_UAV) {
            UINT i = entry >= DXBC_TABLE_UAV_COUNTER ? entry - DXBC_TABLE_UAV_COUNTER : entry - DXBC_TABLE_UAV;
            if (s->uav[i])
                mark_write(c, s->uav[i]->resource, ~0u, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                           VK_ACCESS_2_SHADER_WRITE_BIT);
        } else {
            mark_read(c, s->table_resources[k], VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
        }
    }
}

static void STDMETHODCALLTYPE dispatch(ID3D11DeviceContext4 *iface, UINT x, UINT y, UINT z)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    if (!x || !y || !z || !prepare_dispatch(c, nullptr))
        return;
    c->child.device->vk.vkCmdDispatch(c->cmd->buffer, x, y, z);
    finish_dispatch(c, nullptr);
}

static void STDMETHODCALLTYPE dispatch_indirect(ID3D11DeviceContext4 *iface, ID3D11Buffer *buffer, UINT offset)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    D3dResource *r = D3dResourceFrom((ID3D11Resource *)buffer);
    if (!r || !prepare_dispatch(c, r))
        return;
    D3dContextUse(c, r);
    VkBuffer args;
    VkDeviceSize base;
    if (!D3dContextBufferRange(c, r, 0, &args, &base))
        return;
    c->child.device->vk.vkCmdDispatchIndirect(c->cmd->buffer, args, base + offset);
    finish_dispatch(c, r);
}

/* ------------------------------------------------------------------ queries and predication */

static void STDMETHODCALLTYPE begin(ID3D11DeviceContext4 *iface, ID3D11Asynchronous *async)
{
    D3D_SYNC(impl(iface));
    D3dQuery *q = D3dQueryFrom(async);
    if (q)
        D3dQueryBegin(impl(iface), q);
}

static void STDMETHODCALLTYPE end(ID3D11DeviceContext4 *iface, ID3D11Asynchronous *async)
{
    D3D_SYNC(impl(iface));
    D3dQuery *q = D3dQueryFrom(async);
    if (q)
        D3dQueryEnd(impl(iface), q);
}

static HRESULT STDMETHODCALLTYPE get_data(ID3D11DeviceContext4 *iface, ID3D11Asynchronous *async, void *data,
                                          UINT size, UINT flags)
{
    D3D_SYNC(impl(iface));
    D3dQuery *q = D3dQueryFrom(async);
    return q ? D3dQueryGetData(impl(iface), q, data, size, flags) : E_INVALIDARG;
}

static void STDMETHODCALLTYPE set_predication(ID3D11DeviceContext4 *iface, ID3D11Predicate *predicate, BOOL value)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    if (predicate)
        predicate->lpVtbl->AddRef(predicate);
    if (c->predicate)
        c->predicate->lpVtbl->Release(c->predicate);
    c->predicate = predicate;
    c->predicate_value = value;
}

static void STDMETHODCALLTYPE get_predication(ID3D11DeviceContext4 *iface, ID3D11Predicate **predicate,
                                              BOOL *value)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    if (predicate) {
        *predicate = c->predicate;
        if (c->predicate)
            c->predicate->lpVtbl->AddRef(c->predicate);
    }
    if (value)
        *value = c->predicate_value;
}

/* ------------------------------------------------------------------ the rest of ID3D11DeviceContext */

static void STDMETHODCALLTYPE map_unmap(ID3D11DeviceContext4 *iface, ID3D11Resource *resource, UINT sub)
{
    D3D_SYNC(impl(iface));
    D3dCtxUnmap(impl(iface), resource, sub);
}

static HRESULT STDMETHODCALLTYPE map(ID3D11DeviceContext4 *iface, ID3D11Resource *resource, UINT sub,
                                     D3D11_MAP type, UINT flags, D3D11_MAPPED_SUBRESOURCE *mapped)
{
    D3D_SYNC(impl(iface));
    return D3dCtxMap(impl(iface), resource, sub, type, flags, mapped);
}

static void STDMETHODCALLTYPE copy_subresource_region(ID3D11DeviceContext4 *iface, ID3D11Resource *dst,
                                                      UINT dst_sub, UINT x, UINT y, UINT z, ID3D11Resource *src,
                                                      UINT src_sub, const D3D11_BOX *box)
{
    D3D_SYNC(impl(iface));
    D3dCtxCopySubresourceRegion(impl(iface), dst, dst_sub, x, y, z, src, src_sub, box, 0);
}

static void STDMETHODCALLTYPE copy_subresource_region1(ID3D11DeviceContext4 *iface, ID3D11Resource *dst,
                                                       UINT dst_sub, UINT x, UINT y, UINT z, ID3D11Resource *src,
                                                       UINT src_sub, const D3D11_BOX *box, UINT flags)
{
    D3D_SYNC(impl(iface));
    D3dCtxCopySubresourceRegion(impl(iface), dst, dst_sub, x, y, z, src, src_sub, box, flags);
}

static void STDMETHODCALLTYPE copy_resource(ID3D11DeviceContext4 *iface, ID3D11Resource *dst, ID3D11Resource *src)
{
    D3D_SYNC(impl(iface));
    D3dCtxCopyResource(impl(iface), dst, src);
}

static void STDMETHODCALLTYPE update_subresource(ID3D11DeviceContext4 *iface, ID3D11Resource *dst, UINT dst_sub,
                                                 const D3D11_BOX *box, const void *data, UINT row_pitch,
                                                 UINT depth_pitch)
{
    D3D_SYNC(impl(iface));
    D3dCtxUpdateSubresource(impl(iface), dst, dst_sub, box, data, row_pitch, depth_pitch, 0);
}

static void STDMETHODCALLTYPE update_subresource1(ID3D11DeviceContext4 *iface, ID3D11Resource *dst, UINT dst_sub,
                                                  const D3D11_BOX *box, const void *data, UINT row_pitch,
                                                  UINT depth_pitch, UINT flags)
{
    D3D_SYNC(impl(iface));
    D3dCtxUpdateSubresource(impl(iface), dst, dst_sub, box, data, row_pitch, depth_pitch, flags);
}

static void STDMETHODCALLTYPE copy_structure_count(ID3D11DeviceContext4 *iface, ID3D11Buffer *dst, UINT offset,
                                                   ID3D11UnorderedAccessView *src)
{
    D3D_SYNC(impl(iface));
    D3dCtxCopyStructureCount(impl(iface), dst, offset, src);
}

static void STDMETHODCALLTYPE clear_render_target_view(ID3D11DeviceContext4 *iface, ID3D11RenderTargetView *view,
                                                       const FLOAT color[4])
{
    D3D_SYNC(impl(iface));
    D3dCtxClearRenderTargetView(impl(iface), view, color);
}

static void STDMETHODCALLTYPE clear_uav_uint(ID3D11DeviceContext4 *iface, ID3D11UnorderedAccessView *view,
                                             const UINT values[4])
{
    D3D_SYNC(impl(iface));
    D3dCtxClearUnorderedAccessViewUint(impl(iface), view, values);
}

static void STDMETHODCALLTYPE clear_uav_float(ID3D11DeviceContext4 *iface, ID3D11UnorderedAccessView *view,
                                              const FLOAT values[4])
{
    D3D_SYNC(impl(iface));
    D3dCtxClearUnorderedAccessViewFloat(impl(iface), view, values);
}

static void STDMETHODCALLTYPE clear_depth_stencil_view(ID3D11DeviceContext4 *iface, ID3D11DepthStencilView *view,
                                                       UINT flags, FLOAT depth, UINT8 stencil)
{
    D3D_SYNC(impl(iface));
    D3dCtxClearDepthStencilView(impl(iface), view, flags, depth, stencil);
}

static void STDMETHODCALLTYPE generate_mips(ID3D11DeviceContext4 *iface, ID3D11ShaderResourceView *view)
{
    D3D_SYNC(impl(iface));
    D3dCtxGenerateMips(impl(iface), view);
}

static void STDMETHODCALLTYPE set_resource_min_lod(ID3D11DeviceContext4 *iface, ID3D11Resource *resource, FLOAT lod)
{
}

static FLOAT STDMETHODCALLTYPE get_resource_min_lod(ID3D11DeviceContext4 *iface, ID3D11Resource *resource)
{
    return 0.0f;
}

static void STDMETHODCALLTYPE resolve_subresource(ID3D11DeviceContext4 *iface, ID3D11Resource *dst, UINT dst_sub,
                                                  ID3D11Resource *src, UINT src_sub, DXGI_FORMAT format)
{
    D3D_SYNC(impl(iface));
    D3dCtxResolveSubresource(impl(iface), dst, dst_sub, src, src_sub, format);
}

/* ------------------------------------------------------------------ command lists */

typedef struct D3dCommandList {
    ID3D11CommandList iface;
    D3dChild child;
    VkCommandPool pool;
    VkCommandBuffer cmd;
    D3dRingChunk **chunks;
    UINT chunk_count;
    D3dResource **resources;
    UINT resource_count;
    D3dListCb *cbs;
    UINT cb_count;
    IUnknown **held;
    UINT held_count;
    UINT64 last_serial;
    BOOL compositor;
} D3dCommandList;

static D3dCommandList *list_impl(void *iface) { return CONTAINING_RECORD(iface, D3dCommandList, iface); }

static HRESULT STDMETHODCALLTYPE list_query(void *iface, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_ID3D11DeviceChild) ||
        IsEqualGUID(riid, &IID_ID3D11CommandList)) {
        InterlockedIncrement(&list_impl(iface)->child.refs);
        *out = iface;
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE list_add_ref(void *iface) { return InterlockedIncrement(&list_impl(iface)->child.refs); }

/* what the list owns is freed once its last execution is done. */
static ULONG STDMETHODCALLTYPE list_release(void *iface)
{
    D3dCommandList *list = list_impl(iface);
    ULONG refs = InterlockedDecrement(&list->child.refs);
    if (refs)
        return refs;
    D3dDevice *device = list->child.device;
    for (UINT i = 0; i < list->chunk_count; i++)
        D3dRingChunkRelease(device, list->chunks[i], list->last_serial);
    for (UINT i = 0; i < list->resource_count; i++)
        D3dResourceRelease(list->resources[i]);
    for (UINT i = 0; i < list->held_count; i++)
        list->held[i]->lpVtbl->Release(list->held[i]);
    BOOL cached = FALSE;
    if (list->pool && list->cmd) {
        AcquireSRWLockExclusive(&device->garbage_lock);
        if (device->list_pool_count < D3D_LIST_POOL_CACHE) {
            device->list_pools[device->list_pool_count].pool = list->pool;
            device->list_pools[device->list_pool_count].cmd = list->cmd;
            device->list_pools[device->list_pool_count].serial = list->last_serial;
            device->list_pool_count++;
            cached = TRUE;
        }
        ReleaseSRWLockExclusive(&device->garbage_lock);
    }
    if (!cached)
        D3dDefer(device, list->last_serial, D3D_GARBAGE_COMMAND_POOL, (UINT64)list->pool);
    InterlockedDecrement(&device->deferred_active);
    HeapFree(GetProcessHeap(), 0, list->held);
    HeapFree(GetProcessHeap(), 0, list->chunks);
    HeapFree(GetProcessHeap(), 0, list->cbs);
    HeapFree(GetProcessHeap(), 0, list->resources);
    D3dChildRelease(&list->child);
    HeapFree(GetProcessHeap(), 0, list);
    return 0;
}

static void STDMETHODCALLTYPE list_get_device(void *iface, ID3D11Device **device)
{
    D3dDevice *d = list_impl(iface)->child.device;
    d->iface.lpVtbl->AddRef(&d->iface);
    *device = (ID3D11Device *)&d->iface;
}

static HRESULT STDMETHODCALLTYPE list_get_private_data(void *iface, REFGUID guid, UINT *size, void *data)
{
    return MimePrivateGet(&list_impl(iface)->child.data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE list_set_private_data(void *iface, REFGUID guid, UINT size, const void *data)
{
    D3dCommandList *list = list_impl(iface);
    if (IsEqualGUID(guid, &MIME_D3D11_COMPOSITOR_COMMANDS)) {
        if (size != sizeof(BOOL) || !data)
            return E_INVALIDARG;
        list->compositor = *(const BOOL *)data;
        return S_OK;
    }
    return MimePrivateSet(&list->child.data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE list_set_private_data_interface(void *iface, REFGUID guid, const IUnknown *data)
{
    return MimePrivateSetInterface(&list_impl(iface)->child.data, guid, data);
}

static UINT STDMETHODCALLTYPE list_get_context_flags(void *iface) { return 0; }

static const ID3D11CommandListVtbl list_vtbl = {
    VTBL_FN(list_query),           VTBL_FN(list_add_ref),          VTBL_FN(list_release),
    VTBL_FN(list_get_device),      VTBL_FN(list_get_private_data), VTBL_FN(list_set_private_data),
    VTBL_FN(list_set_private_data_interface), VTBL_FN(list_get_context_flags),
};

static void clear_state(D3dContext *c);

/* Resolve the live range after the prefix flush, on each execution. Both ends
 * of the reusable command buffer already have a full barrier. The first one
 * also orders a full-first write after earlier executions that used the slice. */
static UINT64 submit_list(D3dContext *c, D3dCommandList *list)
{
    D3dDevice *device = c->child.device;
    VkCommandBuffer commands[3];
    UINT slots[2], slot_count = 0, count = 0;
    UINT64 serial = 0;
    for (UINT pass = 0; pass < 2; pass++) {
        BOOL importing = pass == 0;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        for (UINT i = 0; i < list->cb_count; i++) {
            const D3dListCb *cb = &list->cbs[i];
            if (!(importing ? cb->needs_import : cb->written))
                continue;
            if (!cmd) {
                UINT64 done;
                D3dCommandBuffer *slot = begin_immediate_buffer(c, &done);
                if (!slot)
                    goto retire;
                slots[slot_count++] = (UINT)(slot - c->buffers);
                cmd = slot->buffer;
                if (importing)
                    D3dBarrier(cmd, device);
            }
            const D3dResource *r = cb->resource;
            VkBufferCopy copy = {importing ? r->buf.offset : cb->slice.offset,
                                 importing ? cb->slice.offset : r->buf.offset, r->buf.size};
            device->vk.vkCmdCopyBuffer(cmd, importing ? r->buf.buffer : cb->slice.buffer,
                                       importing ? cb->slice.buffer : r->buf.buffer, 1, &copy);
        }
        if (cmd) {
            if (!importing)
                D3dBarrierScoped(cmd, device, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
                                 VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_HOST_READ_BIT);
            VkResult result = device->vk.vkEndCommandBuffer(cmd);
            if (result != VK_SUCCESS) {
                D3dCheckResult(device, result);
                goto retire;
            }
            commands[count++] = cmd;
        }
        if (importing)
            commands[count++] = list->cmd;
    }
    BOOL checked = list->compositor;
    for (UINT i = 0; !checked && i < list->resource_count; i++)
        checked = (list->resources[i]->misc & D3D_SHARE_MISC) != 0;
    serial = D3dSubmitBatch(device, commands, count, nullptr, nullptr, checked);
retire:
    /* On failure no wrapper reached the queue. Reset its slot on the next use. */
    for (UINT i = 0; i < slot_count; i++)
        c->buffers[slots[i]].serial = serial;
    return serial;
}

/*
 * submits what the immediate context recorded so far, then the list's
 * command buffer, whose serial the list's resources take.
 */
static void STDMETHODCALLTYPE execute_command_list(ID3D11DeviceContext4 *iface, ID3D11CommandList *iface_list,
                                                   BOOL restore)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    if (!iface_list)
        return;
    D3dCommandList *list = list_impl(iface_list);
    if (c->type != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        D3dLog("d3d11: command lists executed by deferred contexts are not implemented");
        return;
    }
    if (list->child.device != c->child.device || FAILED(c->child.device->removed))
        return;
    if ((c->cmd || c->pending_clear_count) && !D3dContextSubmitChecked(c, nullptr, nullptr, list->compositor))
        return;
    UINT64 serial = submit_list(c, list);
    if (!serial)
        return;
    reset_hazards(c);
    list->last_serial = serial;
    for (UINT i = 0; i < list->cb_count; i++)
        if (list->cbs[i].written) {
            list->cbs[i].resource->buf.copyback_serial = serial;
            if (c->child.device->vram_upload)
                __atomic_store_n(&list->cbs[i].resource->buf.gpu_written, TRUE, __ATOMIC_RELEASE);
        }
    for (UINT i = 0; i < list->resource_count; i++) {
        if (list->resources[i]->last_use < serial)
            list->resources[i]->last_use = serial;
        D3dResourceMarkWritten(list->resources[i]);
    }
    if (!restore)
        clear_state(c);
}

static void clear_state(D3dContext *c)
{
    end_rendering(c);
    for (UINT s = 0; s < D3D_STAGES; s++) {
        D3dStageState *st = &c->stages[s];
        ref_D3dShader(c, &st->shader, nullptr);
        for (UINT i = 0; i < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT; i++)
            ref_resource(&st->cb[i], nullptr);
        for (UINT i = 0; i < D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT; i++)
            ref_view(c, &st->srv[i], nullptr);
        for (UINT i = 0; i < D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT; i++)
            ref_D3dSamplerState(c, &st->sampler[i], nullptr);
        for (UINT i = 0; i < D3D11_1_UAV_SLOT_COUNT; i++)
            ref_view(c, &st->uav[i], nullptr);
        st->table_valid = FALSE;
    }
    c->shader_stages = c->direct_cb_stages = 0;
    ref_D3dInputLayout(c, &c->layout, nullptr);
    for (UINT i = 0; i < D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT; i++) {
        ref_resource(&c->vb[i], nullptr);
        c->vb_stride[i] = c->vb_offset[i] = 0;
    }
    c->vb_high = 0;
    ref_resource(&c->ib, nullptr);
    c->ib_format = DXGI_FORMAT_UNKNOWN;
    c->ib_offset = 0;
    c->topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ref_D3dRasterizerState(c, &c->rasterizer, nullptr);
    ref_D3dBlendState(c, &c->blend, nullptr);
    ref_D3dDepthStencilState(c, &c->depth_stencil, nullptr);
    for (UINT i = 0; i < 4; i++)
        c->blend_factor[i] = 1.0f;
    c->sample_mask = 0xFFFFFFFF;
    c->stencil_ref = 0;
    c->viewport_count = c->scissor_count = 0;
    for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; i++)
        ref_view(c, &c->rtv[i], nullptr);
    c->rtv_count = 0;
    ref_view(c, &c->dsv, nullptr);
    for (UINT i = 0; i < D3D11_1_UAV_SLOT_COUNT; i++)
        ref_view(c, &c->om_uav[i], nullptr);
    for (UINT i = 0; i < D3D11_SO_BUFFER_SLOT_COUNT; i++)
        ref_resource(&c->so[i], nullptr);
    set_predication(&c->iface, nullptr, FALSE);
    c->outputs_dirty = TRUE;
    c->targets_dirty = c->shaders_dirty = c->ia_dirty = c->vertex_input_dirty = TRUE;
    c->rs_dirty = c->om_dirty = c->viewports_dirty = c->scissors_dirty = TRUE;
    c->draw_hazards_clean = FALSE;
}

static void STDMETHODCALLTYPE context_clear_state(ID3D11DeviceContext4 *iface) {
    D3D_SYNC(impl(iface));
    end_rendering(impl(iface));
    clear_state(impl(iface));
}

static void STDMETHODCALLTYPE flush(ID3D11DeviceContext4 *iface) {
    D3D_SYNC(impl(iface));
    D3dContextFlush(impl(iface));
}

static D3D11_DEVICE_CONTEXT_TYPE STDMETHODCALLTYPE get_type(ID3D11DeviceContext4 *iface) { return impl(iface)->type; }

static UINT STDMETHODCALLTYPE get_context_flags(ID3D11DeviceContext4 *iface) { return 0; }

/* The recording's storage has either moved to a list or been freed after a failed finish. */
static void reset_deferred_recording(D3dContext *c)
{
    HeapFree(GetProcessHeap(), 0, c->list_lookup);
    c->list_lookup = nullptr;
    c->list_cbs = nullptr;
    c->list_cb_count = c->list_cb_capacity = 0;
    c->list_error = S_OK;
    c->list_id = 0;
    c->list_pool = VK_NULL_HANDLE;
    c->list_cmd.buffer = VK_NULL_HANDLE;
    c->cmd = nullptr;
    c->list_chunks = nullptr;
    c->list_chunk_count = c->list_chunk_capacity = 0;
    c->list_resources = nullptr;
    c->list_resource_count = c->list_resource_capacity = 0;
    c->list_held = nullptr;
    c->list_held_count = c->list_held_capacity = 0;
    c->list_map_count = 0;
    c->list_range_count = 0;
    memset(c->pushed_cb, 0, sizeof(c->pushed_cb));
    c->table_chunk = nullptr;
    c->table_set = VK_NULL_HANDLE;
    for (UINT i = 0; i < D3D_STAGES; i++)
        c->stages[i].table_valid = FALSE;
    c->clear_image_count = 0;
    c->pending_barrier = D3D_BARRIER_NONE;
    reset_hazards(c);
}

static void discard_deferred_recording(D3dContext *c)
{
    D3dDevice *device = c->child.device;
    for (UINT i = 0; i < c->list_chunk_count; i++)
        D3dRingChunkRelease(device, c->list_chunks[i], 0);
    for (UINT i = 0; i < c->list_resource_count; i++)
        D3dResourceRelease(c->list_resources[i]);
    for (UINT i = 0; i < c->list_held_count; i++)
        c->list_held[i]->lpVtbl->Release(c->list_held[i]);
    if (c->list_pool) {
        device->vk.vkDestroyCommandPool(device->vk.device, c->list_pool, nullptr);
        InterlockedDecrement(&device->deferred_active);
    }
    HeapFree(GetProcessHeap(), 0, c->list_cbs);
    HeapFree(GetProcessHeap(), 0, c->list_chunks);
    HeapFree(GetProcessHeap(), 0, c->list_resources);
    HeapFree(GetProcessHeap(), 0, c->list_held);
    reset_deferred_recording(c);
}

/* the recording becomes a command list and the context starts a new one. */
static HRESULT STDMETHODCALLTYPE finish_command_list(ID3D11DeviceContext4 *iface, BOOL restore,
                                                     ID3D11CommandList **out)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    D3dDevice *device = c->child.device;
    if (out)
        *out = nullptr;
    if (c->type != D3D11_DEVICE_CONTEXT_DEFERRED || !out)
        return DXGI_ERROR_INVALID_CALL;
    begin_commands(c);
    end_rendering(c);
    if (!c->cmd || FAILED(c->list_error)) {
        HRESULT hr = FAILED(c->list_error) ? c->list_error : E_OUTOFMEMORY;
        discard_deferred_recording(c);
        return hr;
    }
    D3dCommandList *list = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*list));
    if (!list) {
        discard_deferred_recording(c);
        return E_OUTOFMEMORY;
    }
    D3dBarrier(c->cmd->buffer, device);
    VkResult result = device->vk.vkEndCommandBuffer(c->cmd->buffer);
    if (result != VK_SUCCESS) {
        HRESULT hr = D3dCheckResult(device, result);
        HeapFree(GetProcessHeap(), 0, list);
        discard_deferred_recording(c);
        return hr;
    }
    /* the list also owns what stays bound: it holds a reference, or clearing the state hands one over. */
    if (restore) {
        for (UINT s = 0; s < D3D_STAGES; s++) {
            D3dStageState *st = &c->stages[s];
            if (st->shader)
                D3dContextHold(c, (IUnknown *)&st->shader->iface.vs);
            for (UINT i = 0; i < D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT; i++)
                if (st->srv[i])
                    D3dContextHold(c, (IUnknown *)&st->srv[i]->iface);
            for (UINT i = 0; i < D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT; i++)
                if (st->sampler[i])
                    D3dContextHold(c, (IUnknown *)&st->sampler[i]->iface);
            for (UINT i = 0; i < D3D11_1_UAV_SLOT_COUNT; i++)
                if (st->uav[i])
                    D3dContextHold(c, (IUnknown *)&st->uav[i]->iface);
        }
        for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; i++)
            if (c->rtv[i])
                D3dContextHold(c, (IUnknown *)&c->rtv[i]->iface);
        if (c->dsv)
            D3dContextHold(c, (IUnknown *)&c->dsv->iface);
        for (UINT i = 0; i < D3D11_1_UAV_SLOT_COUNT; i++)
            if (c->om_uav[i])
                D3dContextHold(c, (IUnknown *)&c->om_uav[i]->iface);
    } else {
        clear_state(c);
    }
    if (FAILED(c->list_error)) {
        HRESULT hr = c->list_error;
        HeapFree(GetProcessHeap(), 0, list);
        discard_deferred_recording(c);
        return hr;
    }
    list->iface.lpVtbl = &list_vtbl;
    D3dChildInit(&list->child, device);
    list->pool = c->list_pool;
    list->cmd = c->list_cmd.buffer;
    list->chunks = c->list_chunks;
    list->chunk_count = c->list_chunk_count;
    list->resources = c->list_resources;
    list->resource_count = c->list_resource_count;
    list->cbs = c->list_cbs;
    list->cb_count = c->list_cb_count;
    list->held = c->list_held;
    list->held_count = c->list_held_count;
    reset_deferred_recording(c);
    *out = &list->iface;
    return S_OK;
}

/* ------------------------------------------------------------------ ID3D11DeviceContext1 to 4 */

static void STDMETHODCALLTYPE discard_resource(ID3D11DeviceContext4 *iface, ID3D11Resource *resource) {}

static void STDMETHODCALLTYPE discard_view(ID3D11DeviceContext4 *iface, ID3D11View *view) {}

static void STDMETHODCALLTYPE discard_view1(ID3D11DeviceContext4 *iface, ID3D11View *view, const D3D11_RECT *rects,
                                            UINT count)
{
    D3D_SYNC(impl(iface));
}

static void STDMETHODCALLTYPE swap_device_context_state(ID3D11DeviceContext4 *iface, ID3DDeviceContextState *state,
                                                        ID3DDeviceContextState **previous)
{
    if (previous)
        *previous = nullptr;
}

static void STDMETHODCALLTYPE clear_view(ID3D11DeviceContext4 *iface, ID3D11View *view, const FLOAT color[4],
                                         const D3D11_RECT *rects, UINT count)
{
    D3D_SYNC(impl(iface));
    D3dCtxClearView(impl(iface), view, color, rects, count);
}

static HRESULT STDMETHODCALLTYPE update_tile_mappings(ID3D11DeviceContext4 *iface, ID3D11Resource *resource,
                                                      UINT region_count,
                                                      const D3D11_TILED_RESOURCE_COORDINATE *coordinates,
                                                      const D3D11_TILE_REGION_SIZE *sizes, ID3D11Buffer *pool,
                                                      UINT range_count, const UINT *range_flags,
                                                      const UINT *pool_starts, const UINT *range_tiles, UINT flags)
{
    return E_INVALIDARG;
}

static HRESULT STDMETHODCALLTYPE copy_tile_mappings(ID3D11DeviceContext4 *iface, ID3D11Resource *dst,
                                                    const D3D11_TILED_RESOURCE_COORDINATE *dst_start,
                                                    ID3D11Resource *src,
                                                    const D3D11_TILED_RESOURCE_COORDINATE *src_start,
                                                    const D3D11_TILE_REGION_SIZE *size, UINT flags)
{
    return E_INVALIDARG;
}

static void STDMETHODCALLTYPE copy_tiles(ID3D11DeviceContext4 *iface, ID3D11Resource *resource,
                                         const D3D11_TILED_RESOURCE_COORDINATE *start,
                                         const D3D11_TILE_REGION_SIZE *size, ID3D11Buffer *buffer, UINT64 offset,
                                         UINT flags)
{
}

static void STDMETHODCALLTYPE update_tiles(ID3D11DeviceContext4 *iface, ID3D11Resource *resource,
                                           const D3D11_TILED_RESOURCE_COORDINATE *start,
                                           const D3D11_TILE_REGION_SIZE *size, const void *data, UINT flags)
{
}

static HRESULT STDMETHODCALLTYPE resize_tile_pool(ID3D11DeviceContext4 *iface, ID3D11Buffer *pool, UINT64 size)
{
    return E_INVALIDARG;
}

static void STDMETHODCALLTYPE tiled_resource_barrier(ID3D11DeviceContext4 *iface, ID3D11DeviceChild *before,
                                                     ID3D11DeviceChild *after)
{
}

static BOOL STDMETHODCALLTYPE is_annotation_enabled(ID3D11DeviceContext4 *iface) { return FALSE; }

static void STDMETHODCALLTYPE set_marker_int(ID3D11DeviceContext4 *iface, LPCWSTR label, INT data) {}

static void STDMETHODCALLTYPE begin_event_int(ID3D11DeviceContext4 *iface, LPCWSTR label, INT data) {}

static void STDMETHODCALLTYPE end_event(ID3D11DeviceContext4 *iface) {}

static void STDMETHODCALLTYPE flush1(ID3D11DeviceContext4 *iface, D3D11_CONTEXT_TYPE type, HANDLE event)
{
    D3D_SYNC(impl(iface));
    D3dContext *c = impl(iface);
    D3dContextFlush(c);
    if (event) {
        D3dWaitSerial(c->child.device, c->child.device->next_serial - 1);
        SetEvent(event);
    }
}

static void STDMETHODCALLTYPE set_hardware_protection_state(ID3D11DeviceContext4 *iface, BOOL enable) {}

static void STDMETHODCALLTYPE get_hardware_protection_state(ID3D11DeviceContext4 *iface, BOOL *enabled)
{
    if (enabled)
        *enabled = FALSE;
}

static HRESULT STDMETHODCALLTYPE signal_fence(ID3D11DeviceContext4 *iface, ID3D11Fence *fence, UINT64 value)
{
    D3D_SYNC(impl(iface));
    return D3dFenceSignal(impl(iface), fence, value);
}

static HRESULT STDMETHODCALLTYPE wait_fence(ID3D11DeviceContext4 *iface, ID3D11Fence *fence, UINT64 value)
{
    D3D_SYNC(impl(iface));
    return D3dFenceWait(impl(iface), fence, value);
}

/* ------------------------------------------------------------------ IUnknown and ID3D11DeviceChild */

static HRESULT STDMETHODCALLTYPE context_query(ID3D11DeviceContext4 *iface, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    D3dContext *c = impl(iface);
    *out = nullptr;
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_ID3D11DeviceChild) ||
        IsEqualGUID(riid, &IID_ID3D11DeviceContext) || IsEqualGUID(riid, &IID_ID3D11DeviceContext1) ||
        IsEqualGUID(riid, &IID_ID3D11DeviceContext2) || IsEqualGUID(riid, &IID_ID3D11DeviceContext3) ||
        IsEqualGUID(riid, &IID_ID3D11DeviceContext4))
        *out = &c->iface;
    else if (IsEqualGUID(riid, &IID_ID3DUserDefinedAnnotation))
        *out = &c->annotation;
    else if (IsEqualGUID(riid, &IID_ID3D11Multithread))
        *out = D3dMultithreadInterface(c);
    else
        *out = D3dVideoContextInterface(c, riid);
    if (!*out)
        return E_NOINTERFACE;
    iface->lpVtbl->AddRef(iface);
    return S_OK;
}

/* the immediate context shares its device's reference count, deferred ones have their own. */
static ULONG STDMETHODCALLTYPE context_add_ref(ID3D11DeviceContext4 *iface)
{
    D3dContext *c = impl(iface);
    D3dDevice *device = c->child.device;
    if (c->type == D3D11_DEVICE_CONTEXT_DEFERRED)
        return InterlockedIncrement(&c->child.refs);
    return device->iface.lpVtbl->AddRef(&device->iface);
}

static ULONG STDMETHODCALLTYPE context_release(ID3D11DeviceContext4 *iface)
{
    D3dContext *c = impl(iface);
    D3dDevice *device = c->child.device;
    if (c->type == D3D11_DEVICE_CONTEXT_DEFERRED) {
        ULONG refs = InterlockedDecrement(&c->child.refs);
        if (!refs) {
            D3dContextDestroy(c);
            device->iface.lpVtbl->Release(&device->iface);
        }
        return refs;
    }
    return device->iface.lpVtbl->Release(&device->iface);
}

static void STDMETHODCALLTYPE context_get_device(ID3D11DeviceContext4 *iface, ID3D11Device **device)
{
    D3dDevice *d = impl(iface)->child.device;
    d->iface.lpVtbl->AddRef(&d->iface);
    *device = (ID3D11Device *)&d->iface;
}

static HRESULT STDMETHODCALLTYPE context_get_private_data(ID3D11DeviceContext4 *iface, REFGUID guid, UINT *size,
                                                          void *data)
{
    return MimePrivateGet(&impl(iface)->child.data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE context_set_private_data(ID3D11DeviceContext4 *iface, REFGUID guid, UINT size,
                                                          const void *data)
{
    return MimePrivateSet(&impl(iface)->child.data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE context_set_private_data_interface(ID3D11DeviceContext4 *iface, REFGUID guid,
                                                                    const IUnknown *data)
{
    return MimePrivateSetInterface(&impl(iface)->child.data, guid, data);
}

static const ID3D11DeviceContext4Vtbl context_vtbl = {
    context_query,
    context_add_ref,
    context_release,
    context_get_device,
    context_get_private_data,
    context_set_private_data,
    context_set_private_data_interface,
    vs_set_constant_buffers,
    ps_set_shader_resources,
    ps_set_shader,
    ps_set_samplers,
    vs_set_shader,
    draw_indexed,
    draw,
    map,
    map_unmap,
    ps_set_constant_buffers,
    ia_set_input_layout,
    ia_set_vertex_buffers,
    ia_set_index_buffer,
    draw_indexed_instanced,
    draw_instanced,
    gs_set_constant_buffers,
    gs_set_shader,
    ia_set_primitive_topology,
    vs_set_shader_resources,
    vs_set_samplers,
    begin,
    end,
    get_data,
    set_predication,
    gs_set_shader_resources,
    gs_set_samplers,
    om_set_render_targets,
    om_set_render_targets_and_uavs,
    om_set_blend_state,
    om_set_depth_stencil_state,
    so_set_targets,
    draw_auto,
    draw_indexed_instanced_indirect,
    draw_instanced_indirect,
    dispatch,
    dispatch_indirect,
    rs_set_state,
    rs_set_viewports,
    rs_set_scissor_rects,
    copy_subresource_region,
    copy_resource,
    update_subresource,
    copy_structure_count,
    clear_render_target_view,
    clear_uav_uint,
    clear_uav_float,
    clear_depth_stencil_view,
    generate_mips,
    set_resource_min_lod,
    get_resource_min_lod,
    resolve_subresource,
    execute_command_list,
    hs_set_shader_resources,
    hs_set_shader,
    hs_set_samplers,
    hs_set_constant_buffers,
    ds_set_shader_resources,
    ds_set_shader,
    ds_set_samplers,
    ds_set_constant_buffers,
    cs_set_shader_resources,
    cs_set_unordered_access_views,
    cs_set_shader,
    cs_set_samplers,
    cs_set_constant_buffers,
    vs_get_constant_buffers,
    ps_get_shader_resources,
    ps_get_shader,
    ps_get_samplers,
    vs_get_shader,
    ps_get_constant_buffers,
    ia_get_input_layout,
    ia_get_vertex_buffers,
    ia_get_index_buffer,
    gs_get_constant_buffers,
    gs_get_shader,
    ia_get_primitive_topology,
    vs_get_shader_resources,
    vs_get_samplers,
    get_predication,
    gs_get_shader_resources,
    gs_get_samplers,
    om_get_render_targets,
    om_get_render_targets_and_uavs,
    om_get_blend_state,
    om_get_depth_stencil_state,
    so_get_targets,
    rs_get_state,
    rs_get_viewports,
    rs_get_scissor_rects,
    hs_get_shader_resources,
    hs_get_shader,
    hs_get_samplers,
    hs_get_constant_buffers,
    ds_get_shader_resources,
    ds_get_shader,
    ds_get_samplers,
    ds_get_constant_buffers,
    cs_get_shader_resources,
    cs_get_unordered_access_views,
    cs_get_shader,
    cs_get_samplers,
    cs_get_constant_buffers,
    context_clear_state,
    flush,
    get_type,
    get_context_flags,
    finish_command_list,
    copy_subresource_region1,
    update_subresource1,
    discard_resource,
    discard_view,
    vs_set_constant_buffers1,
    hs_set_constant_buffers1,
    ds_set_constant_buffers1,
    gs_set_constant_buffers1,
    ps_set_constant_buffers1,
    cs_set_constant_buffers1,
    vs_get_constant_buffers1,
    hs_get_constant_buffers1,
    ds_get_constant_buffers1,
    gs_get_constant_buffers1,
    ps_get_constant_buffers1,
    cs_get_constant_buffers1,
    swap_device_context_state,
    clear_view,
    discard_view1,
    update_tile_mappings,
    copy_tile_mappings,
    copy_tiles,
    update_tiles,
    resize_tile_pool,
    tiled_resource_barrier,
    is_annotation_enabled,
    set_marker_int,
    begin_event_int,
    end_event,
    flush1,
    set_hardware_protection_state,
    get_hardware_protection_state,
    signal_fence,
    wait_fence,
};

/* ------------------------------------------------------------------ ID3DUserDefinedAnnotation */

static D3dContext *annotation_impl(ID3DUserDefinedAnnotation *iface)
{
    return CONTAINING_RECORD(iface, D3dContext, annotation);
}

static HRESULT STDMETHODCALLTYPE annotation_query(ID3DUserDefinedAnnotation *iface, REFIID riid, void **out)
{
    return context_query(&annotation_impl(iface)->iface, riid, out);
}

static ULONG STDMETHODCALLTYPE annotation_add_ref(ID3DUserDefinedAnnotation *iface)
{
    return context_add_ref(&annotation_impl(iface)->iface);
}

static ULONG STDMETHODCALLTYPE annotation_release(ID3DUserDefinedAnnotation *iface)
{
    return context_release(&annotation_impl(iface)->iface);
}

/* annotations only matter to graphics debuggers, which never attach here, so no event depth is kept. */
static INT STDMETHODCALLTYPE annotation_begin_event(ID3DUserDefinedAnnotation *iface, LPCWSTR name) { return -1; }

static INT STDMETHODCALLTYPE annotation_end_event(ID3DUserDefinedAnnotation *iface) { return -1; }

static void STDMETHODCALLTYPE annotation_set_marker(ID3DUserDefinedAnnotation *iface, LPCWSTR name) {}

static BOOL STDMETHODCALLTYPE annotation_get_status(ID3DUserDefinedAnnotation *iface) { return FALSE; }

static const ID3DUserDefinedAnnotationVtbl annotation_vtbl = {
    annotation_query,       annotation_add_ref,    annotation_release,
    annotation_begin_event, annotation_end_event,  annotation_set_marker,
    annotation_get_status,
};

/* ------------------------------------------------------------------ ID3D11Multithread */

static D3dContext *mt_impl(ID3D11Multithread *iface) { return CONTAINING_RECORD(iface, D3dContext, multithread); }

static HRESULT STDMETHODCALLTYPE mt_query(ID3D11Multithread *iface, REFIID riid, void **out)
{
    return context_query(&mt_impl(iface)->iface, riid, out);
}

static ULONG STDMETHODCALLTYPE mt_add_ref(ID3D11Multithread *iface) { return context_add_ref(&mt_impl(iface)->iface); }

static ULONG STDMETHODCALLTYPE mt_release(ID3D11Multithread *iface) { return context_release(&mt_impl(iface)->iface); }

static void STDMETHODCALLTYPE mt_enter(ID3D11Multithread *iface) { EnterCriticalSection(&mt_impl(iface)->lock); }

static void STDMETHODCALLTYPE mt_leave(ID3D11Multithread *iface) { LeaveCriticalSection(&mt_impl(iface)->lock); }

BOOL D3dSetProtected(D3dContext *c, BOOL protect)
{
    EnterCriticalSection(&c->lock);
    BOOL old = c->protected_;
    __atomic_store_n(&c->protected_, protect != 0, __ATOMIC_RELAXED);
    LeaveCriticalSection(&c->lock);
    return old;
}

static BOOL STDMETHODCALLTYPE mt_set_protected(ID3D11Multithread *iface, BOOL protect)
{
    return D3dSetProtected(mt_impl(iface), protect);
}

static BOOL STDMETHODCALLTYPE mt_get_protected(ID3D11Multithread *iface)
{
    return __atomic_load_n(&mt_impl(iface)->protected_, __ATOMIC_RELAXED) != 0;
}

/* only the immediate context of a device that is not single threaded has one. */
void *D3dMultithreadInterface(D3dContext *c)
{
    if (c->type != D3D11_DEVICE_CONTEXT_IMMEDIATE || (c->child.device->flags & D3D11_CREATE_DEVICE_SINGLETHREADED))
        return nullptr;
    return &c->multithread;
}

static const ID3D11MultithreadVtbl mt_vtbl = {
    mt_query, mt_add_ref, mt_release, mt_enter, mt_leave, mt_set_protected, mt_get_protected,
};

/* ------------------------------------------------------------------ creation */

HRESULT D3dCreateContext(D3dDevice *device, D3D11_DEVICE_CONTEXT_TYPE type, D3dContext **out)
{
    D3dContext *c = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*c));
    if (!c)
        return E_OUTOFMEMORY;
    c->iface.lpVtbl = &context_vtbl;
    c->annotation.lpVtbl = &annotation_vtbl;
    c->multithread.lpVtbl = &mt_vtbl;
    D3dVideoContextInit(c);
    c->type = type;
    /* the immediate context holds no reference on its device; deferred ones do. */
    c->child.device = device;
    c->child.refs = 1;
    if (type == D3D11_DEVICE_CONTEXT_DEFERRED)
        device->iface.lpVtbl->AddRef(&device->iface);
    InitializeCriticalSection(&c->lock);
    VkCommandPoolCreateInfo pool = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = device->queue_family;
    if (device->vk.vkCreateCommandPool(device->vk.device, &pool, nullptr, &c->pool) != VK_SUCCESS) {
        if (type == D3D11_DEVICE_CONTEXT_DEFERRED)
            device->iface.lpVtbl->Release(&device->iface);
        DeleteCriticalSection(&c->lock);
        HeapFree(GetProcessHeap(), 0, c);
        return E_FAIL;
    }
    clear_state(c);
    c->draw_profile = MimeStageProfileCreate("MIME_D3D11_PROFILE");
    *out = c;
    return S_OK;
}

void D3dContextDestroy(D3dContext *c)
{
    MimeStageProfileDestroy(c->draw_profile, "d3d11", c, DRAW_PROFILE_STAGES,
                            RTL_NUMBER_OF(DRAW_PROFILE_STAGES), DRAW_PROFILE_COUNTERS,
                            RTL_NUMBER_OF(DRAW_PROFILE_COUNTERS), D3dLog);
    D3dDevice *device = c->child.device;
    for (UINT i = 0; i < c->pending_clear_count; i++)
        c->pending_clears[i].view->iface.rtv.lpVtbl->Release(&c->pending_clears[i].view->iface.rtv);
    c->pending_clear_count = 0;
    clear_state(c);
    D3dQueriesRelease(c);
    /* an unfinished recording never reached the gpu. */
    if (c->type == D3D11_DEVICE_CONTEXT_DEFERRED)
        discard_deferred_recording(c);
    HeapFree(GetProcessHeap(), 0, c->list_ranges);
    device->vk.vkDestroyCommandPool(device->vk.device, c->pool, nullptr);
    HeapFree(GetProcessHeap(), 0, c->buffers);
    MimePrivateClear(&c->child.data);
    DeleteCriticalSection(&c->lock);
    HeapFree(GetProcessHeap(), 0, c);
}
