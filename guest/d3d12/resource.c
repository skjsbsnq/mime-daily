/*
 * a heap is one Vulkan allocation with, unless it denies buffers, a buffer over all of it. a placed buffer is a
 * range of that buffer, its gpu virtual address the buffer's device address plus the offset. committed resources
 * are ranges of internal heaps. textures are Vulkan images bound to heap memory, in the general layout from their
 * first commands on.
 */
#include "d3d12_private.h"

#define INTERNAL_HEAP_SIZE (64ull << 20)

typedef struct D12Range {
    UINT64 offset, size;
} D12Range;

/* ------------------------------------------------------------------ memory types */

static int pick_type(D12Device *device, D12MemoryKind kind, UINT allowed)
{
    static const VkMemoryPropertyFlags wanted[D12_MEMORY_KINDS][3] = {
        [D12_MEMORY_DEVICE] = {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, 0},
        [D12_MEMORY_UPLOAD] = {VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, 0},
        [D12_MEMORY_READBACK] = {VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                     VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0},
    };
    /* Ordinary mapped heaps prefer system memory, including uncached system
     * readback over cached local memory. Keep a compatible UMA fallback. */
    int local = -1;
    for (UINT w = 0; w < 3 && wanted[kind][w]; w++)
        for (UINT i = 0; i < device->memory.memoryTypeCount; i++) {
            VkMemoryPropertyFlags flags = device->memory.memoryTypes[i].propertyFlags;
            if (!(allowed & (1u << i)) || (flags & wanted[kind][w]) != wanted[kind][w])
                continue;
            if (kind == D12_MEMORY_DEVICE || !(flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
                return (int)i;
            if (local < 0)
                local = (int)i;
        }
    if (kind == D12_MEMORY_DEVICE)
        for (UINT i = 0; i < device->memory.memoryTypeCount; i++)
            if (allowed & (1u << i))
                return (int)i;
    return local;
}

/* A previous probe may have allowed only local memory. Reconsider that
 * fallback when choosing an ordinary mapped type for a new allocation. */
static BOOL use_cached_type(D12Device *device, D12MemoryKind kind, UINT allowed)
{
    UINT type = device->buffer_types[kind];
    return type < device->memory.memoryTypeCount && (allowed & (1u << type)) &&
           (kind == D12_MEMORY_DEVICE ||
            !(device->memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT));
}

/* a type of the allowed ones in system memory the gpu reaches, one the cpu does not map when there is one. */
static int system_type(D12Device *device, UINT allowed)
{
    int found = -1;
    for (UINT i = 0; i < device->memory.memoryTypeCount; i++) {
        const VkMemoryType *t = &device->memory.memoryTypes[i];
        BOOL local = (device->memory.memoryHeaps[t->heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;
        if (!(allowed & (1u << i)) || local)
            continue;
        if (found < 0 || !(t->propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
            found = (int)i;
        if (!(t->propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
            break;
    }
    return found;
}

/* Only a separate coherent system type can back the fallback. Keep mandatory choices intact. */
static int local_upload_type(D12Device *device, UINT allowed, UINT64 size, int *fallback)
{
    const VkMemoryPropertyFlags mapped = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    int system = -1;
    UINT local = 0;
    for (UINT i = 0; i < device->memory.memoryTypeCount; i++) {
        const VkMemoryType *t = &device->memory.memoryTypes[i];
        const VkMemoryHeap *h = &device->memory.memoryHeaps[t->heapIndex];
        if (!(allowed & (1u << i)) || (t->propertyFlags & mapped) != mapped)
            continue;
        if (h->flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
            if (t->propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
                local |= 1u << i;
        } else if (system < 0 && !(t->propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            system = (int)i;
    }
    if (!local || system < 0)
        return -1;

    /* A cached local type must not bypass an exhausted cap. The host budget can still refuse the allocation. */
    *fallback = system;
    for (UINT i = 0; i < device->memory.memoryTypeCount; i++) {
        if (!(local & (1u << i)))
            continue;
        UINT index = device->memory.memoryTypes[i].heapIndex;
        UINT64 cap = device->memory.memoryHeaps[index].size / 16;
        volatile UINT64 *used = &device->upload_budget->used[index];
        UINT64 current = __atomic_load_n(used, __ATOMIC_ACQUIRE);
        while (current <= cap && size <= cap - current) {
            if (__atomic_compare_exchange_n(used, &current, current + size, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
                return (int)i;
        }
    }
    return -1;
}

/* Mandatory types and fallbacks may also be local, without an upload reservation. */
static BOOL mapped_system_memory(D12Device *device, D12Heap *heap)
{
    const VkMemoryType *t = &device->memory.memoryTypes[heap->type];
    return heap->mapped && !(t->propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) &&
           !(device->memory.memoryHeaps[t->heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT);
}

static BOOL ordinary_upload(D12Device *device, const D3D12_HEAP_PROPERTIES *props, D3D12_HEAP_FLAGS flags)
{
    return device->upload_budget && props->Type == D3D12_HEAP_TYPE_UPLOAD &&
           !(flags & (D3D12_HEAP_FLAG_SHARED | D3D12_HEAP_FLAG_SHARED_CROSS_ADAPTER |
                      D3D12_HEAP_FLAG_HARDWARE_PROTECTED | D3D12_HEAP_FLAG_DENY_BUFFERS));
}

static BOOL align_u64(UINT64 value, UINT64 alignment, UINT64 *out)
{
    if (!alignment || value > UINT64_MAX - (alignment - 1))
        return FALSE;
    *out = (value + alignment - 1) & ~(alignment - 1);
    return TRUE;
}

/* custom heaps go by their cpu page property. */
D12MemoryKind D12HeapKind(D12Device *device, const D3D12_HEAP_PROPERTIES *props)
{
    switch (props->Type) {
    case D3D12_HEAP_TYPE_UPLOAD:
    case D3D12_HEAP_TYPE_GPU_UPLOAD:
        return D12_MEMORY_UPLOAD;
    case D3D12_HEAP_TYPE_READBACK:
        return D12_MEMORY_READBACK;
    case D3D12_HEAP_TYPE_CUSTOM:
        if (props->CPUPageProperty == D3D12_CPU_PAGE_PROPERTY_WRITE_COMBINE)
            return D12_MEMORY_UPLOAD;
        if (props->CPUPageProperty == D3D12_CPU_PAGE_PROPERTY_WRITE_BACK)
            return D12_MEMORY_READBACK;
        return D12_MEMORY_DEVICE;
    default:
        return D12_MEMORY_DEVICE;
    }
}

static VkBufferUsageFlags buffer_usage(D12Device *device)
{
    VkBufferUsageFlags usage =
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |
        VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
        VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (device->has_transform_feedback)
        usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT;
    if (device->has_conditional)
        usage |= VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT;
    if (device->has_rt)
        usage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                 VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    if (device->has_rt_pipeline)
        usage |= VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR;
    return usage;
}

/* ------------------------------------------------------------------ gpu virtual addresses */

/* heaps with buffers, sorted so an address finds its buffer by bisection. */
BOOL D12AddressAdd(D12Device *device, D12Heap *heap)
{
    AcquireSRWLockExclusive(&device->address_lock);
    if (device->address_count == device->address_capacity) {
        UINT capacity = device->address_capacity ? device->address_capacity * 2 : 64;
        D12Heap **list = device->address_heaps
                             ? HeapReAlloc(GetProcessHeap(), 0, device->address_heaps, capacity * sizeof(*list))
                             : HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(*list));
        if (!list) {
            ReleaseSRWLockExclusive(&device->address_lock);
            return FALSE;
        }
        device->address_heaps = list;
        device->address_capacity = capacity;
    }
    UINT at = device->address_count;
    while (at && device->address_heaps[at - 1]->va > heap->va) {
        device->address_heaps[at] = device->address_heaps[at - 1];
        at--;
    }
    device->address_heaps[at] = heap;
    device->address_count++;
    ReleaseSRWLockExclusive(&device->address_lock);
    return TRUE;
}

void D12AddressRemove(D12Device *device, D12Heap *heap)
{
    AcquireSRWLockExclusive(&device->address_lock);
    for (UINT i = 0; i < device->address_count; i++)
        if (device->address_heaps[i] == heap) {
            memmove(&device->address_heaps[i], &device->address_heaps[i + 1],
                    (device->address_count - i - 1) * sizeof(D12Heap *));
            device->address_count--;
            __atomic_add_fetch(&device->address_gen, 1, __ATOMIC_RELEASE);
            break;
        }
    ReleaseSRWLockExclusive(&device->address_lock);
}

BOOL D12AddressLookupRange(D12Device *device, D3D12_GPU_VIRTUAL_ADDRESS va, VkBuffer *buffer,
                           D3D12_GPU_VIRTUAL_ADDRESS *va_base, UINT64 *heap_size)
{
    BOOL found = FALSE;
    AcquireSRWLockShared(&device->address_lock);
    UINT lo = 0, hi = device->address_count;
    while (lo < hi) {
        UINT mid = (lo + hi) / 2;
        D12Heap *h = device->address_heaps[mid];
        if (va < h->va)
            hi = mid;
        else if (va >= h->va + h->desc.SizeInBytes)
            lo = mid + 1;
        else {
            *buffer = h->buffer;
            *va_base = h->va;
            *heap_size = h->desc.SizeInBytes;
            found = TRUE;
            break;
        }
    }
    ReleaseSRWLockShared(&device->address_lock);
    return found;
}

BOOL D12AddressLookup(D12Device *device, D3D12_GPU_VIRTUAL_ADDRESS va, VkBuffer *buffer, VkDeviceSize *offset,
                      UINT64 *available)
{
    D3D12_GPU_VIRTUAL_ADDRESS base = 0;
    UINT64 size = 0;
    if (!D12AddressLookupRange(device, va, buffer, &base, &size))
        return FALSE;
    *offset = va - base;
    if (available)
        *available = size - *offset;
    return TRUE;
}

/* ------------------------------------------------------------------ heaps */

D12Heap *D12HeapFrom(ID3D12Heap *iface) { return iface ? CONTAINING_RECORD(iface, D12Heap, iface) : nullptr; }
static D12Heap *heap_impl(ID3D12Heap1 *iface) { return CONTAINING_RECORD(iface, D12Heap, iface); }

static void heap_destroy(D12Heap *heap)
{
    D12Device *device = heap->child.device;
    if (heap->buffer) {
        D12AccelerationStructuresForget(device, heap->va, heap->desc.SizeInBytes);
        D12TexelsForget(device, heap->va, heap->desc.SizeInBytes);
        D12AddressRemove(device, heap);
    }
    if (heap->upload) {
        /* Charged heaps always have a mapped buffer and never need a zero buffer. */
        D12DeferCharged(device, heap->upload);
    } else {
        D12Defer(device, VK_OBJECT_TYPE_BUFFER, (UINT64)heap->buffer);
        D12Defer(device, VK_OBJECT_TYPE_BUFFER, (UINT64)heap->zero_buffer);
        D12Defer(device, VK_OBJECT_TYPE_DEVICE_MEMORY, (UINT64)heap->memory);
    }
    HeapFree(GetProcessHeap(), 0, heap->free);
}

static HRESULT STDMETHODCALLTYPE heap_query(ID3D12Heap1 *iface, REFIID riid, void **out)
{
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_ID3D12Object) ||
        IsEqualGUID(riid, &IID_ID3D12DeviceChild) || IsEqualGUID(riid, &IID_ID3D12Pageable) ||
        IsEqualGUID(riid, &IID_ID3D12Heap) || IsEqualGUID(riid, &IID_ID3D12Heap1)) {
        iface->lpVtbl->AddRef(iface);
        *out = iface;
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE heap_add_ref(ID3D12Heap1 *iface) { return InterlockedIncrement(&heap_impl(iface)->child.refs); }

static ULONG STDMETHODCALLTYPE heap_release(ID3D12Heap1 *iface)
{
    D12Heap *heap = heap_impl(iface);
    ULONG refs = InterlockedDecrement(&heap->child.refs);
    if (!refs) {
        heap_destroy(heap);
        D12ChildRelease(&heap->child);
        HeapFree(GetProcessHeap(), 0, heap);
    }
    return refs;
}

static HRESULT STDMETHODCALLTYPE heap_get_private_data(ID3D12Heap1 *iface, REFGUID guid, UINT *size, void *data)
{
    return MimePrivateGet(&heap_impl(iface)->child.data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE heap_set_private_data(ID3D12Heap1 *iface, REFGUID guid, UINT size, const void *data)
{
    return MimePrivateSet(&heap_impl(iface)->child.data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE heap_set_private_data_interface(ID3D12Heap1 *iface, REFGUID guid,
                                                                 const IUnknown *data)
{
    return MimePrivateSetInterface(&heap_impl(iface)->child.data, guid, data);
}

static HRESULT STDMETHODCALLTYPE heap_set_name(ID3D12Heap1 *iface, LPCWSTR name) { return S_OK; }

static HRESULT STDMETHODCALLTYPE heap_get_device(ID3D12Heap1 *iface, REFIID riid, void **device)
{
    return D12ChildGetDevice(&heap_impl(iface)->child, riid, device);
}

static D3D12_HEAP_DESC *STDMETHODCALLTYPE heap_get_desc(ID3D12Heap1 *iface, D3D12_HEAP_DESC *ret)
{
    *ret = heap_impl(iface)->desc;
    return ret;
}

static HRESULT STDMETHODCALLTYPE heap_get_protected_session(ID3D12Heap1 *iface, REFIID riid, void **session)
{
    if (session)
        *session = nullptr;
    return DXGI_ERROR_NOT_FOUND;
}

static const struct ID3D12Heap1Vtbl g_heap_vtbl = {
    heap_query,
    heap_add_ref,
    heap_release,
    heap_get_private_data,
    heap_set_private_data,
    heap_set_private_data_interface,
    heap_set_name,
    heap_get_device,
    heap_get_desc,
    heap_get_protected_session,
};

/*
 * the heap's memory, of the given type or one picked for buffers. windows moves what video memory has no room for to
 * system memory, where the gpu still reaches it: when demote is set, a device heap the budget refuses goes there, so
 * the program gets its memory and the driver keeps the room it needs.
 */
/* vulkan-1 rounds host-visible spans to 64 KiB before narrowing to SIZE_T. */
static BOOL fits_mapping(UINT64 size)
{
    return size <= ((UINT64)(SIZE_T)-1 & ~0xffffull);
}

/* Use fresh allocation arguments on each attempt. Failed Vulkan outputs never become owned handles. */
static HRESULT try_heap_memory(D12Device *device, D12Heap *heap, UINT type, BOOL demote, UINT allowed)
{
    D12Vk *vk = &device->vk;
    VkMemoryAllocateFlagsInfo flags = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo alloc = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &flags};
    alloc.allocationSize = heap->upload ? heap->upload->bytes : heap->desc.SizeInBytes;
    alloc.memoryTypeIndex = type;
    VkDeviceMemory memory;
    VkResult result;
    if ((device->memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) &&
        !fits_mapping(alloc.allocationSize))
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
    else
        result = vk->vkAllocateMemory(vk->device, &alloc, nullptr, &memory);
    if (result != VK_SUCCESS) {
        int system = demote && heap->kind == D12_MEMORY_DEVICE ? system_type(device, allowed) : -1;
        if (system < 0)
            return D12VkError(result);
        HRESULT hr = try_heap_memory(device, heap, (UINT)system, FALSE, allowed);
        heap->demoted = SUCCEEDED(hr);
        return hr;
    }

    void *mapped = nullptr;
    if (heap->kind != D12_MEMORY_DEVICE) {
        result = vk->vkMapMemory(vk->device, memory, 0, VK_WHOLE_SIZE, 0, &mapped);
        if (result != VK_SUCCESS || !mapped) {
            vk->vkFreeMemory(vk->device, memory, nullptr);
            return result == VK_ERROR_DEVICE_LOST ? DXGI_ERROR_DEVICE_REMOVED : E_OUTOFMEMORY;
        }
    }

    VkBuffer buffer = VK_NULL_HANDLE;
    if (!(heap->desc.Flags & D3D12_HEAP_FLAG_DENY_BUFFERS)) {
        VkBufferCreateInfo info = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = heap->desc.SizeInBytes;
        info.usage = buffer_usage(device);
        result = vk->vkCreateBuffer(vk->device, &info, nullptr, &buffer);
        if (result != VK_SUCCESS) {
            vk->vkFreeMemory(vk->device, memory, nullptr);
            return D12VkError(result);
        }
        result = vk->vkBindBufferMemory(vk->device, buffer, memory, 0);
        if (result != VK_SUCCESS) {
            vk->vkDestroyBuffer(vk->device, buffer, nullptr);
            vk->vkFreeMemory(vk->device, memory, nullptr);
            return D12VkError(result);
        }
        VkBufferDeviceAddressInfo address = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
        address.buffer = buffer;
        heap->va = vk->vkGetBufferDeviceAddress(vk->device, &address);
    }
    heap->type = type;
    heap->memory = memory;
    heap->mapped = mapped;
    heap->buffer = buffer;
    /* Registration is the last fallible operation. No init commands can reference a failed attempt. */
    if (buffer && (!heap->va || !D12AddressAdd(device, heap))) {
        vk->vkDestroyBuffer(vk->device, buffer, nullptr);
        vk->vkFreeMemory(vk->device, memory, nullptr); /* implicitly unmaps */
        heap->memory = VK_NULL_HANDLE;
        heap->buffer = VK_NULL_HANDLE;
        heap->mapped = nullptr;
        heap->va = 0;
        return E_OUTOFMEMORY;
    }
    return S_OK;
}

static HRESULT heap_init(D12Device *device, D12Heap *heap, D12MemoryKind kind, int type, UINT allowed, BOOL demote,
                         BOOL allow_local_upload)
{
    D12Vk *vk = &device->vk;
    heap->kind = kind;
    heap->upload_policy = allow_local_upload && kind == D12_MEMORY_UPLOAD &&
                          !(heap->desc.Flags & D3D12_HEAP_FLAG_DENY_BUFFERS);
    UINT64 span = 0;
    if (kind != D12_MEMORY_DEVICE &&
        (!align_u64(heap->desc.SizeInBytes, 65536, &span) || span > (SIZE_T)-1))
        return E_OUTOFMEMORY;

    if (type < 0 || heap->upload_policy) {
        VkBufferCreateInfo info = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = heap->desc.SizeInBytes;
        info.usage = buffer_usage(device);
        VkBuffer probe;
        VkResult result = vk->vkCreateBuffer(vk->device, &info, nullptr, &probe);
        if (result != VK_SUCCESS)
            return D12VkError(result);
        VkMemoryRequirements req;
        vk->vkGetBufferMemoryRequirements(vk->device, probe, &req);
        vk->vkDestroyBuffer(vk->device, probe, nullptr);
        allowed &= req.memoryTypeBits;
        if (heap->upload_policy && req.size > heap->desc.SizeInBytes)
            return E_INVALIDARG;
        type = use_cached_type(device, kind, allowed) ? (int)device->buffer_types[kind] : pick_type(device, kind, allowed);
        if (type < 0)
            return E_OUTOFMEMORY;
        /* An image-only type or an optional preference must not replace the ordinary buffer choice. */
        device->buffer_types[kind] = (UINT)type;
    }

    int fallback = type;
    int local = heap->upload_policy ? local_upload_type(device, allowed, span, &fallback) : -1;
    HRESULT first = S_OK;
    if (local >= 0) {
        UINT index = device->memory.memoryTypes[local].heapIndex;
        heap->upload = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*heap->upload));
        if (heap->upload) {
            heap->upload->heap_index = index;
            heap->upload->bytes = span;
            first = try_heap_memory(device, heap, (UINT)local, FALSE, allowed);
            if (SUCCEEDED(first)) {
                heap->upload->memory = heap->memory;
                heap->upload->buffer = heap->buffer;
                return first;
            }
            HeapFree(GetProcessHeap(), 0, heap->upload);
            heap->upload = nullptr;
        }
        __atomic_sub_fetch(&device->upload_budget->used[index], span, __ATOMIC_ACQ_REL);
    }
    HRESULT hr = try_heap_memory(device, heap, (UINT)fallback, demote, allowed);
    return FAILED(hr) && first == DXGI_ERROR_DEVICE_REMOVED ? first : hr;
}

static HRESULT heap_create(D12Device *device, const D3D12_HEAP_DESC *desc, BOOL internal, int type, UINT allowed,
                           BOOL demote, BOOL allow_local_upload, D12Heap **out)
{
    D12Heap *heap = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*heap));
    if (!heap)
        return E_OUTOFMEMORY;
    heap->iface.lpVtbl = &g_heap_vtbl;
    heap->child.refs = 1;
    heap->child.device = device;
    heap->desc = *desc;
    heap->internal = internal;
    if (!heap->desc.Alignment)
        heap->desc.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    if (!heap->desc.Properties.CreationNodeMask)
        heap->desc.Properties.CreationNodeMask = 1;
    if (!heap->desc.Properties.VisibleNodeMask)
        heap->desc.Properties.VisibleNodeMask = 1;
    HRESULT hr = heap_init(device, heap, D12HeapKind(device, &desc->Properties), type, allowed, demote,
                           allow_local_upload);
    if (FAILED(hr)) {
        heap_destroy(heap);
        HeapFree(GetProcessHeap(), 0, heap);
        return hr;
    }
    if (!internal)
        D12ChildInit(&heap->child, device);
    *out = heap;
    return S_OK;
}

/*
 * a new heap starts zeroed, and windows' drivers clear it even when the program says it need not be: programs read
 * what they never wrote there, and memory the driver hands out again holds what was there before. only mapped
 * system pages start zeroed. the device clears unmapped memory before any queue uses the heap.
 */
static void zero_heap(D12Device *device, D12Heap *heap)
{
    D12Vk *vk = &device->vk;
    if (heap->mapped) {
        if (!mapped_system_memory(device, heap))
            memset(heap->mapped, 0, (SIZE_T)heap->desc.SizeInBytes);
        return;
    }
    VkBuffer buffer = heap->buffer;
    if (!buffer) {
        VkBufferCreateInfo info = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = heap->desc.SizeInBytes;
        info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (vk->vkCreateBuffer(vk->device, &info, nullptr, &heap->zero_buffer) != VK_SUCCESS) {
            heap->zero_buffer = VK_NULL_HANDLE;
            return;
        }
        VkMemoryRequirements req;
        vk->vkGetBufferMemoryRequirements(vk->device, heap->zero_buffer, &req);
        if (!(req.memoryTypeBits & (1u << heap->type)) ||
            vk->vkBindBufferMemory(vk->device, heap->zero_buffer, heap->memory, 0) != VK_SUCCESS)
            return;
        buffer = heap->zero_buffer;
    }
    VkCommandBuffer cmd = D12InitCommands(device);
    if (cmd)
        vk->vkCmdFillBuffer(cmd, buffer, 0, VK_WHOLE_SIZE, 0);
    D12InitDone(device);
}

HRESULT D12CreateHeap(D12Device *device, const D3D12_HEAP_DESC *desc, D12Heap **out)
{
    if (!desc->SizeInBytes)
        return E_INVALIDARG;
    if (desc->Properties.Type == D3D12_HEAP_TYPE_CUSTOM &&
        desc->Properties.CPUPageProperty == D3D12_CPU_PAGE_PROPERTY_UNKNOWN)
        return E_INVALIDARG;
    BOOL allow_local_upload = ordinary_upload(device, &desc->Properties, desc->Flags);
    AcquireSRWLockExclusive(&device->memory_lock);
    HRESULT hr = heap_create(device, desc, FALSE, -1, ~0u, TRUE, allow_local_upload, out);
    ReleaseSRWLockExclusive(&device->memory_lock);
    if (SUCCEEDED(hr))
        zero_heap(device, *out);
    return hr;
}

/* ------------------------------------------------------------------ internal heaps */

static BOOL add_free(D12Heap *heap, UINT64 offset, UINT64 size)
{
    if (heap->free_count == heap->free_capacity) {
        UINT capacity = heap->free_capacity ? heap->free_capacity * 2 : 16;
        D12Range *ranges = heap->free ? HeapReAlloc(GetProcessHeap(), 0, heap->free, capacity * sizeof(*ranges))
                                      : HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(*ranges));
        if (!ranges)
            return FALSE;
        heap->free = ranges;
        heap->free_capacity = capacity;
    }
    UINT at = 0;
    while (at < heap->free_count && heap->free[at].offset < offset)
        at++;
    if (at && heap->free[at - 1].offset + heap->free[at - 1].size == offset) {
        heap->free[at - 1].size += size;
        if (at < heap->free_count && offset + size == heap->free[at].offset) {
            heap->free[at - 1].size += heap->free[at].size;
            memmove(&heap->free[at], &heap->free[at + 1], (heap->free_count - at - 1) * sizeof(D12Range));
            heap->free_count--;
        }
        return TRUE;
    }
    if (at < heap->free_count && offset + size == heap->free[at].offset) {
        heap->free[at].offset = offset;
        heap->free[at].size += size;
        return TRUE;
    }
    memmove(&heap->free[at + 1], &heap->free[at], (heap->free_count - at) * sizeof(D12Range));
    heap->free[at].offset = offset;
    heap->free[at].size = size;
    heap->free_count++;
    return TRUE;
}

static BOOL take_range(D12Heap *heap, UINT64 size, UINT64 align, UINT64 *out)
{
    if (!align || (align & (align - 1)))
        return FALSE;
    for (UINT i = 0; i < heap->free_count; i++) {
        D12Range r = heap->free[i];
        UINT64 start, end;
        if (!align_u64(r.offset, align, &start) || r.offset > UINT64_MAX - r.size)
            continue;
        end = r.offset + r.size;
        if (start > end || size > end - start)
            continue;
        UINT64 tail = end - start - size;
        if (start == r.offset) {
            heap->free[i].offset += size;
            heap->free[i].size -= size;
            if (!heap->free[i].size) {
                memmove(&heap->free[i], &heap->free[i + 1], (heap->free_count - i - 1) * sizeof(D12Range));
                heap->free_count--;
            }
        } else {
            heap->free[i].size = start - r.offset;
            if (tail && !add_free(heap, start + size, tail))
                return FALSE;
        }
        *out = start;
        return TRUE;
    }
    return FALSE;
}

/* takes a range of an internal heap with room, of video memory or of system memory a refused heap went to. */
static BOOL take_internal(D12Device *device, D12MemoryKind kind, UINT type_bits, UINT64 size, UINT64 align, BOOL image,
                          BOOL demoted, BOOL allow_local_upload, D12Allocation *out)
{
    for (D12Heap *heap = device->internal_heaps; heap; heap = heap->next) {
        if (heap->kind != kind || heap->demoted != demoted || !(type_bits & (1u << heap->type)) ||
            (!image && !heap->buffer) ||
            (kind == D12_MEMORY_UPLOAD && heap->upload_policy != allow_local_upload))
            continue;
        UINT64 offset;
        if (take_range(heap, size, align, &offset)) {
            *out = (D12Allocation){heap, offset, size, mapped_system_memory(device, heap) && offset >= heap->handed_out};
            heap->handed_out = D12_MAX(heap->handed_out, offset + size);
            return TRUE;
        }
    }
    return FALSE;
}

/* a range of an internal heap of a kind, in a memory type the resource allows. */
static HRESULT d12_alloc(D12Device *device, D12MemoryKind kind, UINT type_bits, UINT64 size, UINT64 align, BOOL image,
                         BOOL allow_local_upload, D12Allocation *out)
{
    memset(out, 0, sizeof(*out));
    if (!align || (align & (align - 1)) || !align_u64(size, 256, &size))
        return E_OUTOFMEMORY;
    AcquireSRWLockExclusive(&device->memory_lock);
    if (take_internal(device, kind, type_bits, size, align, image, FALSE, allow_local_upload, out)) {
        ReleaseSRWLockExclusive(&device->memory_lock);
        return S_OK;
    }
    D3D12_HEAP_DESC desc = {};
    UINT64 heap_size;
    if (!align_u64(size, 1 << 20, &heap_size)) {
        ReleaseSRWLockExclusive(&device->memory_lock);
        return E_OUTOFMEMORY;
    }
    desc.SizeInBytes = D12_MAX(INTERNAL_HEAP_SIZE, heap_size);
    desc.Properties.Type = kind == D12_MEMORY_UPLOAD     ? D3D12_HEAP_TYPE_UPLOAD
                           : kind == D12_MEMORY_READBACK ? D3D12_HEAP_TYPE_READBACK
                                                         : D3D12_HEAP_TYPE_DEFAULT;
    /* the buffer memory type, unless the resource needs another. */
    UINT buffer_type = device->buffer_types[kind];
    int type = use_cached_type(device, kind, type_bits) ? (int)buffer_type
               : type_bits == ~0u                      ? -1
                                                       : pick_type(device, kind, type_bits);
    if (type >= 0 && (UINT)type != buffer_type)
        desc.Flags = D3D12_HEAP_FLAG_DENY_BUFFERS;
    /* a heap of video memory, else room left in system memory, else a new heap there. */
    D12Heap *heap;
    HRESULT hr = heap_create(device, &desc, TRUE, type, type_bits, FALSE, allow_local_upload, &heap);
    if (FAILED(hr) && allow_local_upload) {
        ReleaseSRWLockExclusive(&device->memory_lock);
        return hr;
    }
    if (FAILED(hr) && take_internal(device, kind, type_bits, size, align, image, TRUE, allow_local_upload, out)) {
        ReleaseSRWLockExclusive(&device->memory_lock);
        return S_OK;
    }
    if (FAILED(hr))
        hr = heap_create(device, &desc, TRUE, type, type_bits, TRUE, allow_local_upload, &heap);
    if (FAILED(hr)) {
        ReleaseSRWLockExclusive(&device->memory_lock);
        return hr;
    }
    add_free(heap, 0, heap->desc.SizeInBytes);
    heap->next = device->internal_heaps;
    device->internal_heaps = heap;
    UINT64 offset = 0;
    take_range(heap, size, align, &offset);
    *out = (D12Allocation){heap, offset, size, mapped_system_memory(device, heap) && offset >= heap->handed_out};
    heap->handed_out = D12_MAX(heap->handed_out, offset + size);
    ReleaseSRWLockExclusive(&device->memory_lock);
    return S_OK;
}

HRESULT D12Alloc(D12Device *device, D12MemoryKind kind, UINT type_bits, UINT64 size, UINT64 align, BOOL image,
                 D12Allocation *out)
{
    return d12_alloc(device, kind, type_bits, size, align, image, FALSE, out);
}

void D12Free(D12Device *device, D12Allocation *alloc)
{
    if (!alloc->heap)
        return;
    D12Heap *reclaim = nullptr;
    AcquireSRWLockExclusive(&device->memory_lock);
    D12Heap *heap = alloc->heap;
    add_free(heap, alloc->offset, alloc->size);
    if (heap->internal && heap->free_count == 1 && heap->free[0].offset == 0 && heap->free[0].size == heap->desc.SizeInBytes) {
        BOOL has_warm = FALSE;
        for (D12Heap *o = device->internal_heaps; o; o = o->next) {
            if (o != heap && o->kind == heap->kind && o->type == heap->type && o->demoted == heap->demoted &&
                o->upload_policy == heap->upload_policy &&
                (o->buffer != VK_NULL_HANDLE) == (heap->buffer != VK_NULL_HANDLE)) {
                has_warm = TRUE;
                break;
            }
        }
        if (has_warm || heap->desc.SizeInBytes > INTERNAL_HEAP_SIZE) {
            for (D12Heap **link = &device->internal_heaps; *link; link = &(*link)->next) {
                if (*link == heap) {
                    *link = heap->next;
                    reclaim = heap;
                    break;
                }
            }
        }
    }
    ReleaseSRWLockExclusive(&device->memory_lock);
    if (reclaim) {
        heap_destroy(reclaim);
        HeapFree(GetProcessHeap(), 0, reclaim);
    }
    memset(alloc, 0, sizeof(*alloc));
}

void D12MemoryDestroy(D12Device *device)
{
    for (D12Heap *heap = device->internal_heaps, *next; heap; heap = next) {
        next = heap->next;
        heap_destroy(heap);
        HeapFree(GetProcessHeap(), 0, heap);
    }
    device->internal_heaps = nullptr;
    HeapFree(GetProcessHeap(), 0, device->infos);
    device->infos = nullptr;
    device->info_count = device->info_capacity = 0;
}

/* ------------------------------------------------------------------ images */

VkImageUsageFlags D12ImageUsage(D3D12_RESOURCE_FLAGS flags, const D3dFormat *fmt)
{
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!(flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE))
        usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)
        usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)
        usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)
        usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    return usage;
}

BOOL D12IsFeedback(DXGI_FORMAT format)
{
    return format == DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE ||
           format == DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE;
}

/* in regions of the texture's first mip, 4x4 texels when the description gives none. */
VkExtent2D D12FeedbackExtent(const D3D12_RESOURCE_DESC1 *desc)
{
    UINT rw = desc->SamplerFeedbackMipRegion.Width ? desc->SamplerFeedbackMipRegion.Width : 4;
    UINT rh = desc->SamplerFeedbackMipRegion.Height ? desc->SamplerFeedbackMipRegion.Height : 4;
    return (VkExtent2D){(UINT)(desc->Width / rw + !!(desc->Width % rw)),
                        desc->Height / rh + !!(desc->Height % rh)};
}

/*
 * a feedback map is an image of 32-bit words, one per region: the lowest mip sampled for min mip maps, 0xFF when
 * none, or a bit per mip for mip region used maps. shaders reach it as a storage image.
 */
static BOOL feedback_info(const D3D12_RESOURCE_DESC1 *desc, VkImageCreateInfo *info)
{
    if (desc->Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || !desc->Height)
        return FALSE;
    VkExtent2D e = D12FeedbackExtent(desc);
    memset(info, 0, sizeof(*info));
    info->sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info->imageType = VK_IMAGE_TYPE_2D;
    info->format = VK_FORMAT_R32_UINT;
    info->extent = (VkExtent3D){e.width, e.height, 1};
    info->mipLevels = 1;
    info->arrayLayers = desc->DepthOrArraySize ? desc->DepthOrArraySize : 1;
    info->samples = VK_SAMPLE_COUNT_1_BIT;
    info->tiling = VK_IMAGE_TILING_OPTIMAL;
    info->usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                  VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info->sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info->initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    return TRUE;
}

static BOOL image_info(D12Device *device, const D3D12_RESOURCE_DESC1 *desc, VkImageCreateInfo *info,
                       VkImageFormatListCreateInfo *fmt_list, VkFormat fmt_pair[2])
{
    if (!desc->Width || desc->Width > UINT32_MAX)
        return FALSE;
    if (D12IsFeedback(desc->Format))
        return feedback_info(desc, info);
    const D3dFormat *f = D3dGetFormat(desc->Format);
    if (f->vk == VK_FORMAT_UNDEFINED)
        return FALSE;
    memset(info, 0, sizeof(*info));
    info->sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    BOOL depth = (desc->Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) && f->depth;
    info->format = depth ? f->depth : f->vk;
    info->extent.width = (UINT)desc->Width;
    info->extent.height = desc->Height ? desc->Height : 1;
    info->extent.depth = 1;
    info->arrayLayers = 1;
    switch (desc->Dimension) {
    case D3D12_RESOURCE_DIMENSION_TEXTURE1D:
        info->imageType = VK_IMAGE_TYPE_1D;
        info->extent.height = 1;
        info->arrayLayers = desc->DepthOrArraySize ? desc->DepthOrArraySize : 1;
        break;
    case D3D12_RESOURCE_DIMENSION_TEXTURE2D:
        info->imageType = VK_IMAGE_TYPE_2D;
        info->arrayLayers = desc->DepthOrArraySize ? desc->DepthOrArraySize : 1;
        if (info->arrayLayers >= 6 && info->extent.width == info->extent.height && desc->SampleDesc.Count <= 1)
            info->flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        break;
    case D3D12_RESOURCE_DIMENSION_TEXTURE3D:
        info->imageType = VK_IMAGE_TYPE_3D;
        info->extent.depth = desc->DepthOrArraySize ? desc->DepthOrArraySize : 1;
        info->flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
        break;
    default:
        return FALSE;
    }
    UINT max_mips = 1, largest = D12_MAX(D12_MAX(info->extent.width, info->extent.height), info->extent.depth);
    while (max_mips < 32 && (largest >> max_mips))
        max_mips++;
    info->mipLevels = desc->MipLevels ? D12_MIN(desc->MipLevels, max_mips) : max_mips;
    info->samples = desc->SampleDesc.Count > 1 ? desc->SampleDesc.Count : VK_SAMPLE_COUNT_1_BIT;
    info->tiling = VK_IMAGE_TILING_OPTIMAL;
    info->usage = D12ImageUsage(desc->Flags, f);
    if (depth)
        info->usage &= ~VK_IMAGE_USAGE_STORAGE_BIT;
    /* any 2D texture of R8_UINT may be a shading rate image. */
    if (device->vrs_tier >= D3D12_VARIABLE_SHADING_RATE_TIER_2 && desc->Format == DXGI_FORMAT_R8_UINT &&
        info->imageType == VK_IMAGE_TYPE_2D && info->samples == VK_SAMPLE_COUNT_1_BIT)
        info->usage |= VK_IMAGE_USAGE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR;
    /* views in other formats of the same size: typeless formats and SRGB/block casting Direct3D 12 allows. */
    BOOL is_rgba8 = desc->Format == DXGI_FORMAT_R8G8B8A8_UNORM || desc->Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    BOOL is_bgra8 = desc->Format == DXGI_FORMAT_B8G8R8A8_UNORM || desc->Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
                    desc->Format == DXGI_FORMAT_B8G8R8X8_UNORM || desc->Format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
    BOOL srgb_castable = is_rgba8 || is_bgra8;
    /* Atomic operations use a single 64-bit view of two 32-bit channels. */
    if (device->atomic_stride && (info->usage & VK_IMAGE_USAGE_STORAGE_BIT) &&
        (info->format == VK_FORMAT_R32G32_UINT || info->format == VK_FORMAT_R32G32_SINT))
        info->flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    if ((!(f->flags & (D3D_FORMAT_DEPTH | D3D_FORMAT_STENCIL)) || !depth) &&
        ((f->flags & D3D_FORMAT_TYPELESS) || srgb_castable || f->block > 1)) {
        info->flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        if ((f->flags & D3D_FORMAT_TYPELESS) || f->block > 1) {
            info->flags |= VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
            if (f->block > 1)
                info->flags |= VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
        } else if (fmt_list && fmt_pair) {
            /* narrow format list keeps hardware color compression active on RGBA8/BGRA8 render targets. */
            fmt_pair[0] = is_rgba8 ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_B8G8R8A8_UNORM;
            fmt_pair[1] = is_rgba8 ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_B8G8R8A8_SRGB;
            *fmt_list = (VkImageFormatListCreateInfo){VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, nullptr, 2, fmt_pair};
            info->pNext = fmt_list;
        }
    }
    info->sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info->initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    return TRUE;
}

/* Ignore structure padding. A feedback map retains the logical texture dimensions. */
static BOOL same_desc(const D3D12_RESOURCE_DESC1 *a, const D3D12_RESOURCE_DESC1 *b)
{
    return a->Dimension == b->Dimension && a->Alignment == b->Alignment &&
           a->Width == b->Width && a->Height == b->Height &&
           a->DepthOrArraySize == b->DepthOrArraySize && a->MipLevels == b->MipLevels && a->Format == b->Format &&
           a->SampleDesc.Count == b->SampleDesc.Count && a->SampleDesc.Quality == b->SampleDesc.Quality &&
           a->Layout == b->Layout && a->Flags == b->Flags &&
           a->SamplerFeedbackMipRegion.Width == b->SamplerFeedbackMipRegion.Width &&
           a->SamplerFeedbackMipRegion.Height == b->SamplerFeedbackMipRegion.Height &&
           a->SamplerFeedbackMipRegion.Depth == b->SamplerFeedbackMipRegion.Depth;
}

/* Cache only allocation queries. An actual placement uses the image's own requirements. */
typedef struct D12InfoEntry {
    D3D12_RESOURCE_DESC1 desc;
    D3D12_RESOURCE_ALLOCATION_INFO info;
} D12InfoEntry;

static D12InfoEntry *info_slot(D12InfoEntry *table, UINT capacity, const D3D12_RESOURCE_DESC1 *d)
{
    const UINT64 fields[] = {d->Dimension, d->Alignment, d->Width, d->Height, d->DepthOrArraySize,
                             d->MipLevels, d->Format, d->SampleDesc.Count, d->SampleDesc.Quality,
                             d->Layout, d->Flags, d->SamplerFeedbackMipRegion.Width,
                             d->SamplerFeedbackMipRegion.Height, d->SamplerFeedbackMipRegion.Depth};
    UINT hash = 2166136261u;
    for (UINT i = 0; i < RTL_NUMBER_OF(fields); i++)
        hash = (hash ^ (UINT)fields[i] ^ (UINT)(fields[i] >> 32)) * 16777619u;
    UINT slot = hash & (capacity - 1);
    while (table[slot].desc.Dimension && !same_desc(&table[slot].desc, d))
        slot = (slot + 1) & (capacity - 1);
    return &table[slot];
}

static void add_info(D12Device *device, const D3D12_RESOURCE_DESC1 *desc, D3D12_RESOURCE_ALLOCATION_INFO info)
{
    AcquireSRWLockExclusive(&device->info_lock);
    if (device->info_count >= device->info_capacity / 2) {
        UINT capacity = device->info_capacity ? device->info_capacity * 2 : 256;
        D12InfoEntry *table = nullptr;
        if (capacity && (UINT64)capacity * sizeof(*table) <= (SIZE_T)-1)
            table = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, capacity * sizeof(*table));
        if (!table) {
            ReleaseSRWLockExclusive(&device->info_lock);
            return;
        }
        for (UINT i = 0; i < device->info_capacity; i++) {
            D12InfoEntry *old = &device->infos[i];
            if (old->desc.Dimension)
                *info_slot(table, capacity, &old->desc) = *old;
        }
        HeapFree(GetProcessHeap(), 0, device->infos);
        device->infos = table;
        device->info_capacity = capacity;
    }
    D12InfoEntry *entry = info_slot(device->infos, device->info_capacity, desc);
    if (!entry->desc.Dimension) {
        *entry = (D12InfoEntry){*desc, info};
        device->info_count++;
    }
    ReleaseSRWLockExclusive(&device->info_lock);
}

static D3D12_RESOURCE_ALLOCATION_INFO image_allocation(const D3D12_RESOURCE_DESC1 *desc,
                                                      const VkMemoryRequirements *req)
{
    UINT64 align = desc->SampleDesc.Count > 1 ? D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT
                                              : D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    if (!req->size || !req->alignment || (req->alignment & (req->alignment - 1)) || !req->memoryTypeBits)
        return (D3D12_RESOURCE_ALLOCATION_INFO){UINT64_MAX, align};
    UINT64 small = desc->SampleDesc.Count > 1 ? D3D12_SMALL_MSAA_RESOURCE_PLACEMENT_ALIGNMENT
                                              : D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT;
    if (desc->Alignment == small && req->alignment <= small &&
        !(desc->Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)))
        align = small;
    align = D12_MAX(align, req->alignment);
    if ((align & (align - 1)) || req->size > UINT64_MAX - (align - 1))
        return (D3D12_RESOURCE_ALLOCATION_INFO){UINT64_MAX, align};
    return (D3D12_RESOURCE_ALLOCATION_INFO){D12_ALIGN(req->size, align), align};
}

D3D12_RESOURCE_ALLOCATION_INFO D12AllocationInfo(D12Device *device, const D3D12_RESOURCE_DESC1 *desc)
{
    D3D12_RESOURCE_ALLOCATION_INFO info = {UINT64_MAX, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT};
    if (desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        if (desc->Width && desc->Height == 1 && desc->DepthOrArraySize == 1 && desc->MipLevels == 1 &&
            desc->Width <= UINT64_MAX - (info.Alignment - 1))
            info.SizeInBytes = D12_ALIGN(desc->Width, info.Alignment);
        return info;
    }

    AcquireSRWLockShared(&device->info_lock);
    if (device->info_capacity) {
        D12InfoEntry *entry = info_slot(device->infos, device->info_capacity, desc);
        if (entry->desc.Dimension)
            info = entry->info;
    }
    ReleaseSRWLockShared(&device->info_lock);
    if (info.SizeInBytes != UINT64_MAX)
        return info;

    VkImageCreateInfo image;
    VkImageFormatListCreateInfo fmt_list;
    VkFormat fmt_pair[2];
    if (!image_info(device, desc, &image, &fmt_list, fmt_pair))
        return info;
    image.flags |= VK_IMAGE_CREATE_ALIAS_BIT;
    VkDeviceImageMemoryRequirements req = {VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS};
    req.pCreateInfo = &image;
    VkMemoryRequirements2 out = {VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
    device->vk.vkGetDeviceImageMemoryRequirements(device->vk.device, &req, &out);
    info = image_allocation(desc, &out.memoryRequirements);
    if (info.SizeInBytes != UINT64_MAX)
        add_info(device, desc, info);
    return info;
}

/* ------------------------------------------------------------------ subresources */

UINT D12SubresourceCount(const D12Resource *resource)
{
    if (resource->desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER)
        return 1;
    UINT planes = (resource->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) && (resource->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ? 2 : 1;
    return resource->mips * resource->layers * planes;
}

void D12SubresourceDecompose(const D12Resource *resource, UINT index, UINT *mip, UINT *layer, UINT *plane)
{
    UINT mips = resource->mips ? resource->mips : 1, layers = resource->layers ? resource->layers : 1;
    *mip = index % mips;
    *layer = (index / mips) % layers;
    if (plane)
        *plane = index / (mips * layers);
}

VkExtent3D D12MipExtent(const D12Resource *resource, UINT mip)
{
    VkExtent3D e = {D12_MAX((UINT)(resource->desc.Width >> mip), 1u), D12_MAX(resource->desc.Height >> mip, 1u), 1};
    if (resource->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D)
        e.depth = D12_MAX((UINT)resource->desc.DepthOrArraySize >> mip, 1u);
    if (resource->desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE1D)
        e.height = 1;
    return e;
}

/* depth then stencil for depth stencil formats. */
VkImageAspectFlags D12PlaneAspect(const D12Resource *resource, UINT plane)
{
    if (resource->aspect == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))
        return plane ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
    return resource->aspect;
}

/* ------------------------------------------------------------------ copyable footprints */

/* depth stencil formats, whose two planes copy as R32 or R16, and R8. */
static BOOL planar_format(DXGI_FORMAT format)
{
    switch (format) {
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
    case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
    case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
        return TRUE;
    default:
        return FALSE;
    }
}

void D12Footprints(D12Device *device, const D3D12_RESOURCE_DESC1 *desc, UINT first, UINT count, UINT64 base,
                   D3D12_PLACED_SUBRESOURCE_FOOTPRINT *layouts, UINT *rows, UINT64 *row_size, UINT64 *total)
{
    UINT64 offset = ~0ull;
    UINT done = 0;
    const D3dFormat *f = D3dGetFormat(desc->Format);
    BOOL buffer = desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER;
    BOOL planar = !buffer && planar_format(desc->Format);
    UINT mips = desc->MipLevels ? desc->MipLevels : 1;
    if (!buffer && !desc->MipLevels) {
        UINT64 largest = D12_MAX(desc->Width, desc->Height);
        if (desc->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D)
            largest = D12_MAX(largest, desc->DepthOrArraySize);
        while (largest >> mips)
            mips++;
    }
    UINT layers = buffer || desc->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1 : desc->DepthOrArraySize;
    UINT subresources = mips * layers * (planar ? 2 : 1);
    BOOL valid = desc->Dimension >= D3D12_RESOURCE_DIMENSION_BUFFER &&
                 desc->Dimension <= D3D12_RESOURCE_DIMENSION_TEXTURE3D && first < subresources &&
                 count <= subresources - first && (buffer || f->vk != VK_FORMAT_UNDEFINED) && layers;
    if (valid) {
        offset = 0;
        UINT block = buffer ? 1 : f->block, block_bytes = buffer ? 1 : f->block_bytes;
        for (; done < count; done++) {
            UINT sub = first + done, mip = sub % mips, plane = sub / (mips * layers);
            offset = D12_ALIGN(offset, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
            UINT width = buffer ? (UINT)desc->Width : D12_MAX((UINT)(desc->Width >> mip), 1u);
            UINT height = buffer ? 1 : D12_MAX(desc->Height >> mip, 1u);
            UINT depth = desc->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D
                             ? D12_MAX((UINT)desc->DepthOrArraySize >> mip, 1u)
                             : 1;
            width = (UINT)D12_ALIGN(width, block);
            height = (UINT)D12_ALIGN(height, block);
            DXGI_FORMAT format = desc->Format;
            UINT texel_bytes = block_bytes;
            if (planar) {
                format = plane ? DXGI_FORMAT_R8_TYPELESS : DXGI_FORMAT_R32_TYPELESS;
                texel_bytes = plane ? 1 : 4;
            }
            UINT min_pitch = width / block * texel_bytes;
            UINT pitch = (UINT)D12_ALIGN(min_pitch, planar ? 512 : D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
            UINT row_count = height / block;
            if (layouts) {
                layouts[done].Offset = base + offset;
                layouts[done].Footprint.Format = buffer ? DXGI_FORMAT_UNKNOWN : format;
                layouts[done].Footprint.Width = width;
                layouts[done].Footprint.Height = height;
                layouts[done].Footprint.Depth = depth;
                layouts[done].Footprint.RowPitch = buffer ? (UINT)D12_ALIGN(desc->Width, 256) : pitch;
            }
            if (rows)
                rows[done] = row_count;
            if (row_size)
                row_size[done] = buffer ? desc->Width : min_pitch;
            offset += buffer ? desc->Width : (UINT64)pitch * (row_count * depth - 1) + min_pitch;
        }
    }
    for (UINT i = done; i < count; i++) {
        if (layouts)
            memset(&layouts[i], 0xFF, sizeof(layouts[i]));
        if (rows)
            rows[i] = ~0u;
        if (row_size)
            row_size[i] = ~0ull;
    }
    if (total)
        *total = offset;
}

/* ------------------------------------------------------------------ image views */

/* made once per description and kept with the texture. */
D12ImageView *D12ResourceView(D12Resource *resource, const VkImageViewCreateInfo *info, VkImageUsageFlags usage)
{
    D12Device *device = resource->child.device;
    SRWLOCK *lock = resource->shared_image ? &resource->shared_image->views_lock : &resource->views_lock;
    D12ImageView **views = resource->shared_image ? &resource->shared_image->views : &resource->views;
    AcquireSRWLockShared(lock);
    for (D12ImageView *v = *views; v; v = v->next)
        if (v->usage.usage == usage && v->info.viewType == info->viewType && v->info.format == info->format &&
            !memcmp(&v->info.components, &info->components, sizeof(info->components)) &&
            !memcmp(&v->info.subresourceRange, &info->subresourceRange, sizeof(info->subresourceRange))) {
            ReleaseSRWLockShared(lock);
            return v;
        }
    ReleaseSRWLockShared(lock);

    D12ImageView *view = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*view));
    if (!view)
        return nullptr;
    view->info = *info;
    view->info.image = resource->image;
    view->usage.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO;
    view->usage.usage = usage;
    VkImageViewCreateInfo create = view->info;
    create.pNext = &view->usage;
    if (device->vk.vkCreateImageView(device->vk.device, &create, nullptr, &view->view) != VK_SUCCESS) {
        HeapFree(GetProcessHeap(), 0, view);
        return nullptr;
    }
    view->info.pNext = nullptr;
    AcquireSRWLockExclusive(lock);
    view->next = *views;
    *views = view;
    ReleaseSRWLockExclusive(lock);
    return view;
}

/* ------------------------------------------------------------------ ID3D12Resource2 */

static void destroy_views(D12Device *device, D12ImageView *views)
{
    for (D12ImageView *v = views, *next; v; v = next) {
        next = v->next;
        device->vk.vkDestroyImageView(device->vk.device, v->view, nullptr);
        HeapFree(GetProcessHeap(), 0, v);
    }
}

D12Resource *D12ResourceFrom(ID3D12Resource *iface)
{
    return iface ? CONTAINING_RECORD(iface, D12Resource, iface) : nullptr;
}

static D12Resource *impl(ID3D12Resource2 *iface) { return CONTAINING_RECORD(iface, D12Resource, iface); }

static BOOL release_image(D12Resource *resource);

static void resource_destroy(D12Resource *resource)
{
    D12Device *device = resource->child.device;
    destroy_views(device, resource->views);
    if (resource->image && !resource->swapchain && release_image(resource))
        D12Defer(device, VK_OBJECT_TYPE_IMAGE, (UINT64)resource->image);
    if (resource->buffer) {
        D12AccelerationStructuresForget(device, resource->va, resource->desc.Width);
        D12TexelsForget(device, resource->va, resource->desc.Width);
    }
    if (resource->reserved)
        D12FreeTiles(resource);
    if (resource->committed)
        D12Free(device, &resource->alloc);
    if (resource->own_memory)
        D12Defer(device, VK_OBJECT_TYPE_DEVICE_MEMORY, (UINT64)resource->own_memory);
    D12ShareDestroy(resource);
    if (resource->heap && !resource->committed)
        resource->heap->iface.lpVtbl->Release(&resource->heap->iface);
}

static HRESULT STDMETHODCALLTYPE resource_query(ID3D12Resource2 *iface, REFIID riid, void **out)
{
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_ID3D12Object) ||
        IsEqualGUID(riid, &IID_ID3D12DeviceChild) || IsEqualGUID(riid, &IID_ID3D12Pageable) ||
        IsEqualGUID(riid, &IID_ID3D12Resource) || IsEqualGUID(riid, &IID_ID3D12Resource1) ||
        IsEqualGUID(riid, &IID_ID3D12Resource2)) {
        iface->lpVtbl->AddRef(iface);
        *out = iface;
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE resource_add_ref(ID3D12Resource2 *iface)
{
    return InterlockedIncrement(&impl(iface)->child.refs);
}

static ULONG STDMETHODCALLTYPE resource_release(ID3D12Resource2 *iface)
{
    D12Resource *resource = impl(iface);
    ULONG refs = InterlockedDecrement(&resource->child.refs);
    if (!refs) {
        resource_destroy(resource);
        D12ChildRelease(&resource->child);
        HeapFree(GetProcessHeap(), 0, resource);
    }
    return refs;
}

static HRESULT STDMETHODCALLTYPE resource_get_private_data(ID3D12Resource2 *iface, REFGUID guid, UINT *size,
                                                           void *data)
{
    return MimePrivateGet(&impl(iface)->child.data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE resource_set_private_data(ID3D12Resource2 *iface, REFGUID guid, UINT size,
                                                           const void *data)
{
    return MimePrivateSet(&impl(iface)->child.data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE resource_set_private_data_interface(ID3D12Resource2 *iface, REFGUID guid,
                                                                     const IUnknown *data)
{
    return MimePrivateSetInterface(&impl(iface)->child.data, guid, data);
}

static HRESULT STDMETHODCALLTYPE resource_set_name(ID3D12Resource2 *iface, LPCWSTR name) { return S_OK; }

static HRESULT STDMETHODCALLTYPE resource_get_device(ID3D12Resource2 *iface, REFIID riid, void **device)
{
    return D12ChildGetDevice(&impl(iface)->child, riid, device);
}

/* buffers in cpu visible heaps map the guest memory the gpu reads; nothing is copied. */
static HRESULT STDMETHODCALLTYPE resource_map(ID3D12Resource2 *iface, UINT subresource, const D3D12_RANGE *read_range,
                                              void **data)
{
    D12Resource *resource = impl(iface);
    if (!resource->mapped) {
        if (data)
            *data = nullptr;
        return E_INVALIDARG;
    }
    if (subresource)
        return E_INVALIDARG;
    InterlockedIncrement(&resource->map_count);
    if (data)
        *data = resource->mapped;
    return S_OK;
}

static void STDMETHODCALLTYPE resource_unmap(ID3D12Resource2 *iface, UINT subresource,
                                             const D3D12_RANGE *written_range)
{
    D12Resource *resource = impl(iface);
    if (resource->map_count > 0)
        InterlockedDecrement(&resource->map_count);
}

static D3D12_RESOURCE_DESC *STDMETHODCALLTYPE resource_get_desc(ID3D12Resource2 *iface, D3D12_RESOURCE_DESC *ret)
{
    memcpy(ret, &impl(iface)->desc, sizeof(*ret));
    return ret;
}

static D3D12_RESOURCE_DESC1 *STDMETHODCALLTYPE resource_get_desc1(ID3D12Resource2 *iface, D3D12_RESOURCE_DESC1 *ret)
{
    *ret = impl(iface)->desc;
    return ret;
}

static D3D12_GPU_VIRTUAL_ADDRESS STDMETHODCALLTYPE resource_get_gpu_virtual_address(ID3D12Resource2 *iface)
{
    return impl(iface)->va;
}

/* cpu access to textures would need linear images, which are not made. */
static HRESULT STDMETHODCALLTYPE resource_write_to_subresource(ID3D12Resource2 *iface, UINT dst_subresource,
                                                               const D3D12_BOX *dst_box, const void *src,
                                                               UINT src_row_pitch, UINT src_depth_pitch)
{
    return E_INVALIDARG;
}

static HRESULT STDMETHODCALLTYPE resource_read_from_subresource(ID3D12Resource2 *iface, void *dst, UINT dst_row_pitch,
                                                                UINT dst_depth_pitch, UINT src_subresource,
                                                                const D3D12_BOX *src_box)
{
    return E_INVALIDARG;
}

static HRESULT STDMETHODCALLTYPE resource_get_heap_properties(ID3D12Resource2 *iface, D3D12_HEAP_PROPERTIES *props,
                                                              D3D12_HEAP_FLAGS *flags)
{
    D12Resource *resource = impl(iface);
    if (resource->swapchain)
        return E_FAIL;
    if (!resource->committed && !resource->heap)
        return E_INVALIDARG;
    if (props)
        *props = resource->heap_props;
    if (flags)
        *flags = resource->heap_flags;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE resource_get_protected_session(ID3D12Resource2 *iface, REFIID riid, void **session)
{
    if (session)
        *session = nullptr;
    return DXGI_ERROR_NOT_FOUND;
}

static const struct ID3D12Resource2Vtbl g_resource_vtbl = {
    resource_query,
    resource_add_ref,
    resource_release,
    resource_get_private_data,
    resource_set_private_data,
    resource_set_private_data_interface,
    resource_set_name,
    resource_get_device,
    resource_map,
    resource_unmap,
    resource_get_desc,
    resource_get_gpu_virtual_address,
    resource_write_to_subresource,
    resource_read_from_subresource,
    resource_get_heap_properties,
    resource_get_protected_session,
    resource_get_desc1,
};

/* moves a new image into the general layout, zeroed when it is a target. */
static HRESULT init_image(D12Device *device, D12Resource *resource, BOOL clear)
{
    VkCommandBuffer cmd = D12InitCommands(device);
    if (cmd) {
        VkImageSubresourceRange range = {resource->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
        VkImageMemoryBarrier2 barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        barrier.srcAccessMask = resource->import_blob ? VK_ACCESS_2_MEMORY_WRITE_BIT : 0;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        barrier.oldLayout = resource->import_blob ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = resource->image;
        barrier.subresourceRange = range;
        VkDependencyInfo dep = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &barrier;
        device->vk.vkCmdPipelineBarrier2(cmd, &dep);
        if (clear) {
            if (resource->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) {
                VkClearDepthStencilValue zero = {};
                device->vk.vkCmdClearDepthStencilImage(cmd, resource->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
            } else {
                VkClearColorValue zero = {};
                device->vk.vkCmdClearColorImage(cmd, resource->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
            }
        }
    }
    D12InitDone(device);
    if (!cmd) {
        HRESULT hr = D12DeviceStatus(device, FALSE);
        return FAILED(hr) ? hr : E_FAIL;
    }
    return S_OK;
}

static VkImageAspectFlags format_aspect(VkFormat format)
{
    switch (format) {
    case VK_FORMAT_D16_UNORM:
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_X8_D24_UNORM_PACK32:
        return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_D16_UNORM_S8_UINT:
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
        return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    case VK_FORMAT_S8_UINT:
        return VK_IMAGE_ASPECT_STENCIL_BIT;
    default:
        return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}

static BOOL image_fits(const D12Heap *heap, UINT64 offset, const D3D12_RESOURCE_DESC1 *desc,
                       const VkMemoryRequirements *req)
{
    D3D12_RESOURCE_ALLOCATION_INFO info = image_allocation(desc, req);
    return info.SizeInBytes != UINT64_MAX && (!desc->Alignment || desc->Alignment == info.Alignment) &&
           !(offset % info.Alignment) && heap->type < 32 && (req->memoryTypeBits & (1u << heap->type)) &&
           offset <= heap->desc.SizeInBytes && info.SizeInBytes <= heap->desc.SizeInBytes - offset;
}

/* Serialize lookup through initialization so a concurrent placement cannot
 * see an uninitialized image or publish a second image for the same key. */
static HRESULT place_image_locked(D12Device *device, D12Resource *resource, D12Heap *heap, UINT64 offset,
                                  const VkImageCreateInfo *info)
{
    for (D12SharedImage *s = heap->images; s; s = s->next) {
        if (s->offset != offset || !same_desc(&s->desc, &resource->desc))
            continue;
        if (!image_fits(heap, offset, &resource->desc, &s->requirements))
            return E_INVALIDARG;
        s->refs++;
        resource->image = s->image;
        resource->shared_image = s;
        return S_OK;
    }

    D12Vk *vk = &device->vk;
    VkResult result = vk->vkCreateImage(vk->device, info, nullptr, &resource->image);
    if (result != VK_SUCCESS)
        return D12VkError(result);
    VkMemoryRequirements req = {};
    vk->vkGetImageMemoryRequirements(vk->device, resource->image, &req);
    if (!image_fits(heap, offset, &resource->desc, &req))
        return E_INVALIDARG;
    result = vk->vkBindImageMemory(vk->device, resource->image, heap->memory, offset);
    if (result != VK_SUCCESS)
        return D12VkError(result);

    D12SharedImage *s = HeapAlloc(GetProcessHeap(), 0, sizeof(*s));
    if (!s)
        return E_OUTOFMEMORY;
    HRESULT hr = init_image(device, resource, FALSE);
    if (FAILED(hr)) {
        HeapFree(GetProcessHeap(), 0, s);
        return hr;
    }
    *s = (D12SharedImage){
        heap->images, heap, offset, req, resource->desc, resource->image, 1, heap->buffer != VK_NULL_HANDLE,
        SRWLOCK_INIT, nullptr
    };
    for (D12SharedImage *o = heap->images; o; o = o->next) {
        BOOL overlap = offset < o->offset ? o->offset - offset < req.size : offset - o->offset < o->requirements.size;
        if (overlap) {
            s->aliased = TRUE;
            __atomic_store_n(&o->aliased, TRUE, __ATOMIC_RELEASE);
        }
    }
    heap->images = s;
    resource->shared_image = s;
    return S_OK;
}

/* the image goes with the last texture that shares it. */
static BOOL release_image(D12Resource *resource)
{
    D12SharedImage *s = resource->shared_image;
    if (!s)
        return TRUE;
    D12Heap *heap = s->heap;
    AcquireSRWLockExclusive(&heap->images_lock);
    BOOL last = --s->refs == 0;
    if (last)
        for (D12SharedImage **at = &heap->images; *at; at = &(*at)->next)
            if (*at == s) {
                *at = s->next;
                break;
            }
    ReleaseSRWLockExclusive(&heap->images_lock);
    if (last) {
        destroy_views(resource->child.device, s->views);
        HeapFree(GetProcessHeap(), 0, s);
    }
    return last;
}

static HRESULT create_texture(D12Device *device, D12Resource *resource, D12Heap *heap, UINT64 offset)
{
    D12Vk *vk = &device->vk;
    const D3D12_RESOURCE_DESC1 *desc = &resource->desc;
    VkImageCreateInfo info;
    VkImageFormatListCreateInfo fmt_list;
    VkFormat fmt_pair[2];
    if (!image_info(device, desc, &info, &fmt_list, fmt_pair))
        return E_INVALIDARG;
    BOOL feedback = D12IsFeedback(desc->Format);
    resource->fmt = D3dGetFormat(feedback ? DXGI_FORMAT_R32_UINT : desc->Format);
    resource->mips = info.mipLevels;
    resource->layers = info.arrayLayers;
    resource->samples = info.samples;
    resource->usage = info.usage;
    /* a feedback map keeps its texture's mips in its description. */
    if (!feedback)
        resource->desc.MipLevels = (UINT16)info.mipLevels;
    /* a shareable committed texture, or one opened from another, owns its memory. */
    BOOL shared = !heap && ((resource->heap_flags & D3D12_HEAP_FLAG_SHARED) || resource->import_blob);
    VkExternalMemoryImageCreateInfo external = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, nullptr,
                                                VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
    if (shared) {
        /* MimeShareBlob has no feedback region or version to identify an implicit region. */
        if (feedback)
            return E_INVALIDARG;
        if (resource->import_blob) {
            info.format = (VkFormat)resource->import_blob->vk_format;
            info.usage = resource->import_blob->vk_usage;
            info.flags = resource->import_blob->vk_flags;
            info.arrayLayers = resource->import_blob->vk_layers;
            info.pNext = nullptr;
        }
        info.flags |= VK_IMAGE_CREATE_ALIAS_BIT;
        external.pNext = info.pNext;
        info.pNext = &external;
    }
    resource->aspect = format_aspect(info.format);
    if (heap) {
        if (heap->child.device != device || offset >= heap->desc.SizeInBytes)
            return E_INVALIDARG;
        info.flags |= VK_IMAGE_CREATE_ALIAS_BIT;
        AcquireSRWLockExclusive(&heap->images_lock);
        HRESULT hr = place_image_locked(device, resource, heap, offset, &info);
        ReleaseSRWLockExclusive(&heap->images_lock);
        return hr;
    }

    if (vk->vkCreateImage(vk->device, &info, nullptr, &resource->image) != VK_SUCCESS)
        return E_OUTOFMEMORY;
    VkMemoryRequirements req = {};
    vk->vkGetImageMemoryRequirements(vk->device, resource->image, &req);
    if (!req.size || !req.alignment || !req.memoryTypeBits)
        return E_INVALIDARG;
    if (shared) {
        UINT type = 0;
        VkDeviceSize size = req.size;
        if (resource->import_blob) {
            type = resource->import_blob->type_index;
            size = resource->import_blob->memory_size;
            if (size < req.size || type >= 32 || !(req.memoryTypeBits & (1u << type)))
                return E_INVALIDARG;
            if (vk->vkMxShareImportMemory(vk->device, resource->import_id, resource->image, size, type,
                                            &resource->own_memory) != VK_SUCCESS)
                return E_FAIL;
        } else {
            int picked = pick_type(device, D12HeapKind(device, &resource->heap_props), req.memoryTypeBits);
            if (picked < 0)
                return E_OUTOFMEMORY;
            type = (UINT)picked;
            VkMemoryDedicatedAllocateInfo dedicated = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr,
                                                       resource->image};
            VkExportMemoryAllocateInfo export = {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, &dedicated,
                                                 VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
            VkMemoryAllocateInfo alloc = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &export, size, type};
            if (vk->vkAllocateMemory(vk->device, &alloc, nullptr, &resource->own_memory) != VK_SUCCESS)
                return E_OUTOFMEMORY;
        }
        resource->committed = TRUE;
        if (vk->vkBindImageMemory(vk->device, resource->image, resource->own_memory, 0) != VK_SUCCESS)
            return E_OUTOFMEMORY;
        if (resource->import_blob) {
            resource->share_blob = HeapAlloc(GetProcessHeap(), 0, sizeof(*resource->share_blob));
            if (!resource->share_blob)
                return E_OUTOFMEMORY;
            *resource->share_blob = *resource->import_blob;
        } else {
            info.pNext = nullptr;
            HRESULT hr = D12ShareDescribe(resource, &info, type, size);
            if (FAILED(hr))
                return hr;
        }
        return init_image(device, resource,
                          !resource->import_blob && !(resource->heap_flags & D3D12_HEAP_FLAG_CREATE_NOT_ZEROED));
    }

    HRESULT hr = D12Alloc(device, D12HeapKind(device, &resource->heap_props), req.memoryTypeBits, req.size,
                          req.alignment, TRUE, &resource->alloc);
    if (FAILED(hr))
        return hr;
    resource->committed = TRUE;
    if (vk->vkBindImageMemory(vk->device, resource->image, resource->alloc.heap->memory, resource->alloc.offset) != VK_SUCCESS)
        return E_OUTOFMEMORY;
    /* committed targets start cleared even when the program says they need not: windows' drivers clear them too. */
    BOOL clear = !feedback && (desc->Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
                                               D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL |
                                               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
    return init_image(device, resource, clear);
}

static HRESULT create_buffer(D12Device *device, D12Resource *resource, D12Heap *heap, UINT64 offset)
{
    UINT64 size = resource->desc.Width;
    if (heap) {
        if (!heap->buffer || offset > heap->desc.SizeInBytes || size > heap->desc.SizeInBytes - offset ||
            (heap->mapped && !fits_mapping(heap->desc.SizeInBytes)))
            return E_INVALIDARG;
        resource->buffer = heap->buffer;
        resource->offset = offset;
        resource->va = heap->va + offset;
        resource->mapped = heap->mapped ? heap->mapped + offset : nullptr;
        return S_OK;
    }
    /* committed buffers are aligned as on windows, small ones like small resources. */
    UINT64 align = size <= D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT ? D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT
                                                                      : D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    D12MemoryKind kind = D12HeapKind(device, &resource->heap_props);
    BOOL allow_local = ordinary_upload(device, &resource->heap_props, resource->heap_flags) &&
                       !resource->import_blob && !resource->import_id;
    HRESULT hr = d12_alloc(device, kind, ~0u, size, align, FALSE, allow_local, &resource->alloc);
    if (FAILED(hr))
        return hr;
    resource->committed = TRUE;
    D12Heap *h = resource->alloc.heap;
    resource->buffer = h->buffer;
    resource->offset = resource->alloc.offset;
    resource->va = h->va + resource->alloc.offset;
    resource->mapped = h->mapped ? h->mapped + resource->alloc.offset : nullptr;
    /*
     * committed resources start zeroed like on windows, even in reused memory. mapped memory no resource had before
     * is already zero, since vulkan-1.dll makes it from new pages, and clearing it would fault in pages the program
     * may overwrite at once, as a 64 MiB upload does. D3D12_HEAP_FLAG_CREATE_NOT_ZEROED skips the clear of mapped
     * memory only: windows' drivers clear video memory anyway, and programs read what they never wrote there.
     */
    if (resource->mapped && (resource->alloc.fresh || (resource->heap_flags & D3D12_HEAP_FLAG_CREATE_NOT_ZEROED)))
        ;
    else if (resource->mapped)
        memset(resource->mapped, 0, (SIZE_T)size);
    else {
        VkCommandBuffer cmd = D12InitCommands(device);
        if (cmd)
            device->vk.vkCmdFillBuffer(cmd, resource->buffer, resource->offset, D12_ALIGN(size, 4), 0);
        D12InitDone(device);
    }
    return S_OK;
}

static D12Resource *new_resource(D12Device *device, const D3D12_RESOURCE_DESC1 *desc)
{
    D12Resource *resource = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*resource));
    if (!resource)
        return nullptr;
    resource->iface.lpVtbl = &g_resource_vtbl;
    resource->child.refs = 1;
    resource->child.device = device;
    resource->desc = *desc;
    InitializeSRWLock(&resource->views_lock);
    return resource;
}

static HRESULT create_resource(D12Device *device, const D3D12_HEAP_PROPERTIES *props, D3D12_HEAP_FLAGS flags,
                               const D3D12_RESOURCE_DESC1 *desc, D12Heap *heap, UINT64 offset,
                               D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE *clear,
                               const MimeShareBlob *import_blob, MimeShare *import_share, D12Resource **out)
{
    *out = nullptr;
    if (desc->Dimension < D3D12_RESOURCE_DIMENSION_BUFFER || desc->Dimension > D3D12_RESOURCE_DIMENSION_TEXTURE3D)
        return E_INVALIDARG;
    if (desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER &&
        (!desc->Width || desc->Height != 1 || desc->DepthOrArraySize != 1 || desc->MipLevels != 1 ||
         desc->Format != DXGI_FORMAT_UNKNOWN || desc->Layout != D3D12_TEXTURE_LAYOUT_ROW_MAJOR))
        return E_INVALIDARG;
    if (heap && offset % (desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER ? D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT
                                                                              : D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT))
        return E_INVALIDARG;
    D12Resource *resource = new_resource(device, desc);
    if (!resource)
        return E_OUTOFMEMORY;
    resource->heap_props = *props;
    if (!resource->heap_props.CreationNodeMask)
        resource->heap_props.CreationNodeMask = 1;
    if (!resource->heap_props.VisibleNodeMask)
        resource->heap_props.VisibleNodeMask = 1;
    resource->heap_flags = flags;
    resource->initial_state = state;
    resource->heap = heap;
    resource->heap_offset = offset;
    resource->import_blob = import_blob;
    if (import_share)
        resource->import_id = import_share->id;
    if (resource->desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && !resource->desc.Alignment)
        resource->desc.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    HRESULT hr = desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER ? create_buffer(device, resource, heap, offset)
                                                                    : create_texture(device, resource, heap, offset);
    if (FAILED(hr)) {
        resource->heap = nullptr;
        resource_destroy(resource);
        HeapFree(GetProcessHeap(), 0, resource);
        return hr;
    }
    resource->import_blob = nullptr;
    resource->import_id = 0;
    if (import_share) {
        /* Binding, metadata allocation and initialization have all succeeded. */
        resource->share = *import_share;
        *import_share = (MimeShare){};
    }
    if (heap)
        heap->iface.lpVtbl->AddRef(&heap->iface);
    /* Direct3D puts acceleration structures in resources of their own, in their own state. */
    if (resource->buffer && device->has_rt &&
        (state == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE ||
         (desc->Flags & D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE)))
        D12AccelerationRegionAdd(device, resource->va, desc->Width);
    D12ChildInit(&resource->child, device);
    *out = resource;
    return S_OK;
}

HRESULT D12CreateResource(D12Device *device, const D3D12_HEAP_PROPERTIES *props, D3D12_HEAP_FLAGS flags,
                          const D3D12_RESOURCE_DESC1 *desc, D12Heap *heap, UINT64 offset,
                          D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE *clear, D12Resource **out)
{
    return create_resource(device, props, flags, desc, heap, offset, state, clear, nullptr, nullptr, out);
}

HRESULT D12CreateResourceImported(D12Device *device, const D3D12_HEAP_PROPERTIES *props, D3D12_HEAP_FLAGS flags,
                                  const D3D12_RESOURCE_DESC1 *desc, const MimeShareBlob *blob, MimeShare *share,
                                  D12Resource **out)
{
    return create_resource(device, props, flags, desc, nullptr, 0, D3D12_RESOURCE_STATE_COMMON, nullptr, blob, share,
                           out);
}

/* owned by the swap chain and already in the general layout once acquired. */
HRESULT D12CreateSwapchainResource(D12Device *device, VkImage image, const D3D12_RESOURCE_DESC1 *desc,
                                   D12Resource **out)
{
    D12Resource *resource = new_resource(device, desc);
    if (!resource)
        return E_OUTOFMEMORY;
    resource->swapchain = TRUE;
    resource->image = image;
    resource->fmt = D3dGetFormat(desc->Format);
    resource->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    resource->mips = resource->layers = resource->samples = 1;
    resource->usage = D12ImageUsage(desc->Flags, resource->fmt);
    resource->heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;
    D12ChildInit(&resource->child, device);
    *out = resource;
    return S_OK;
}

/* ------------------------------------------------------------------ reserved resources */

/*
 * a reserved resource is a sparse Vulkan buffer or image whose 64 KiB tiles map heap memory through
 * vkQueueBindSparse. texture tiles are numbered like Direct3D: layer after layer, each layer's standard mips in
 * order and in rows of tiles, then its packed mips, which are Vulkan's mip tail. a mip tail shared by all layers
 * belongs to the first layer.
 */
#define TILE_SIZE 65536u

static UINT tiles_of(UINT texels, UINT shape) { return (texels + shape - 1) / shape; }

/* a standard mip's size in tiles. */
static UINT mip_tiles(const D12Resource *r, UINT mip, UINT *w, UINT *h, UINT *d)
{
    VkExtent3D e = D12MipExtent(r, mip);
    *w = tiles_of(e.width, r->tile_shape.width);
    *h = tiles_of(e.height, r->tile_shape.height);
    *d = tiles_of(e.depth, r->tile_shape.depth);
    return *w * *h * *d;
}

static UINT standard_tiles(const D12Resource *r)
{
    UINT n = 0, w, h, d;
    for (UINT m = 0; m < r->standard_mips; m++)
        n += mip_tiles(r, m, &w, &h, &d);
    return n;
}

static UINT layer_packed(const D12Resource *r, UINT layer)
{
    return r->single_tail && layer ? 0 : r->packed_tiles;
}

static UINT layer_start(const D12Resource *r, UINT layer)
{
    UINT packed = r->single_tail ? (layer ? r->packed_tiles : 0) : layer * r->packed_tiles;
    return layer * standard_tiles(r) + packed;
}

UINT D12TileIndex(const D12Resource *r, const D3D12_TILED_RESOURCE_COORDINATE *at)
{
    if (r->desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER)
        return at->X < r->tile_count ? at->X : ~0u;
    UINT mip, layer, w, h, d;
    D12SubresourceDecompose(r, at->Subresource, &mip, &layer, nullptr);
    if (layer >= r->layers)
        return ~0u;
    UINT start = layer_start(r, layer);
    if (mip >= r->standard_mips)
        return at->X < layer_packed(r, layer) ? start + standard_tiles(r) + at->X : ~0u;
    for (UINT m = 0; m < mip; m++)
        start += mip_tiles(r, m, &w, &h, &d);
    mip_tiles(r, mip, &w, &h, &d);
    if (at->X >= w || at->Y >= h || at->Z >= d)
        return ~0u;
    return start + at->X + at->Y * w + at->Z * w * h;
}

BOOL D12TileAt(const D12Resource *r, UINT tile, D12TilePlace *place)
{
    memset(place, 0, sizeof(*place));
    if (tile >= r->tile_count)
        return FALSE;
    if (r->desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        place->packed = TRUE;
        place->opaque = (VkDeviceSize)tile * TILE_SIZE;
        return TRUE;
    }
    UINT standard = standard_tiles(r), layer = 0;
    while (layer + 1 < r->layers && layer_start(r, layer + 1) <= tile)
        layer++;
    UINT rest = tile - layer_start(r, layer), w, h, d;
    place->layer = layer;
    if (rest >= standard) {
        place->packed = TRUE;
        place->mip = r->standard_mips;
        place->opaque = r->tail_offset + (r->single_tail ? 0 : layer * r->tail_stride) +
                        (VkDeviceSize)(rest - standard) * TILE_SIZE;
        return TRUE;
    }
    UINT mip = 0;
    for (UINT n; rest >= (n = mip_tiles(r, mip, &w, &h, &d)); mip++)
        rest -= n;
    mip_tiles(r, mip, &w, &h, &d);
    VkExtent3D e = D12MipExtent(r, mip);
    place->mip = mip;
    place->at = (VkOffset3D){(INT)((rest % w) * r->tile_shape.width), (INT)((rest / w % h) * r->tile_shape.height),
                             (INT)((rest / (w * h)) * r->tile_shape.depth)};
    place->extent = (VkExtent3D){D12_MIN(r->tile_shape.width, e.width - (UINT)place->at.x),
                                 D12_MIN(r->tile_shape.height, e.height - (UINT)place->at.y),
                                 D12_MIN(r->tile_shape.depth, e.depth - (UINT)place->at.z)};
    return TRUE;
}

UINT D12RegionTiles(const D12Resource *r, const D3D12_TILED_RESOURCE_COORDINATE *start,
                    const D3D12_TILE_REGION_SIZE *size, UINT *tiles, UINT max)
{
    D3D12_TILED_RESOURCE_COORDINATE zero = {};
    D3D12_TILE_REGION_SIZE one = {1};
    start = start ? start : &zero;
    size = size ? size : &one;
    UINT n = 0;
    if (size->UseBox) {
        for (UINT z = 0; z < size->Depth; z++)
            for (UINT y = 0; y < size->Height; y++)
                for (UINT x = 0; x < size->Width && n < max; x++) {
                    D3D12_TILED_RESOURCE_COORDINATE at = {start->X + x, start->Y + y, start->Z + z, start->Subresource};
                    UINT tile = D12TileIndex(r, &at);
                    if (tile != ~0u)
                        tiles[n++] = tile;
                }
        return n;
    }
    UINT first = D12TileIndex(r, start);
    for (UINT i = 0; first != ~0u && i < size->NumTiles && first + i < r->tile_count && n < max; i++)
        tiles[n++] = first + i;
    return n;
}

void D12ResourceTiling(D12Resource *r, UINT *tile_count, D3D12_PACKED_MIP_INFO *packed, D3D12_TILE_SHAPE *shape,
                       UINT *subresource_count, UINT first, D3D12_SUBRESOURCE_TILING *tilings)
{
    BOOL buffer = r->desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER;
    if (tile_count)
        *tile_count = r->reserved ? r->tile_count : 0;
    if (packed) {
        memset(packed, 0, sizeof(*packed));
        if (r->reserved && !buffer) {
            packed->NumStandardMips = (UINT8)r->standard_mips;
            packed->NumPackedMips = (UINT8)(r->mips - r->standard_mips);
            packed->NumTilesForPackedMips = r->packed_tiles;
            packed->StartTileIndexInOverallResource = r->packed_tiles ? standard_tiles(r) : 0;
        }
    }
    if (shape) {
        *shape = (D3D12_TILE_SHAPE){0};
        if (r->reserved)
            *shape = buffer ? (D3D12_TILE_SHAPE){TILE_SIZE, 1, 1}
                            : (D3D12_TILE_SHAPE){r->tile_shape.width, r->tile_shape.height, r->tile_shape.depth};
    }
    if (!subresource_count)
        return;
    UINT count = buffer ? 1 : r->mips * r->layers;
    UINT n = first < count ? D12_MIN(*subresource_count, count - first) : 0;
    for (UINT i = 0; tilings && i < n; i++) {
        UINT sub = first + i, mip, layer, w = 0, h = 0, d = 0;
        D12SubresourceDecompose(r, sub, &mip, &layer, nullptr);
        D3D12_SUBRESOURCE_TILING *t = &tilings[i];
        *t = (D3D12_SUBRESOURCE_TILING){0};
        if (!r->reserved)
            continue;
        if (buffer) {
            *t = (D3D12_SUBRESOURCE_TILING){r->tile_count, 1, 1, 0};
        } else if (mip >= r->standard_mips) {
            t->StartTileIndexInOverallResource = 0xFFFFFFFF;
        } else {
            D3D12_TILED_RESOURCE_COORDINATE at = {0, 0, 0, sub};
            mip_tiles(r, mip, &w, &h, &d);
            *t = (D3D12_SUBRESOURCE_TILING){w, (UINT16)h, (UINT16)d, D12TileIndex(r, &at)};
        }
    }
    *subresource_count = n;
}

void D12FreeTiles(D12Resource *r)
{
    D12Device *device = r->child.device;
    if (r->sparse) {
        D12AddressRemove(device, r->sparse);
        HeapFree(GetProcessHeap(), 0, r->sparse);
        r->sparse = nullptr;
    }
    if (r->reserved && r->buffer)
        device->vk.vkDestroyBuffer(device->vk.device, r->buffer, nullptr);
    r->buffer = VK_NULL_HANDLE;
    HeapFree(GetProcessHeap(), 0, r->tiles);
    r->tiles = nullptr;
}

/* a sparse buffer with its own addresses, looked up like a heap's. */
static HRESULT create_reserved_buffer(D12Device *device, D12Resource *r)
{
    D12Vk *vk = &device->vk;
    VkBufferCreateInfo info = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT |
                 VK_BUFFER_CREATE_SPARSE_ALIASED_BIT;
    info.size = D12_ALIGN(r->desc.Width, TILE_SIZE);
    info.usage = buffer_usage(device);
    if (vk->vkCreateBuffer(vk->device, &info, nullptr, &r->buffer) != VK_SUCCESS)
        return E_OUTOFMEMORY;
    VkMemoryRequirements req;
    vk->vkGetBufferMemoryRequirements(vk->device, r->buffer, &req);
    if (TILE_SIZE % req.alignment)
        return E_INVALIDARG;
    D12Heap *h = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*h));
    if (!h)
        return E_OUTOFMEMORY;
    h->child.device = device;
    h->desc.SizeInBytes = info.size;
    h->internal = TRUE;
    h->buffer = r->buffer;
    VkBufferDeviceAddressInfo address = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    address.buffer = r->buffer;
    h->va = vk->vkGetBufferDeviceAddress(vk->device, &address);
    r->sparse = h;
    r->va = h->va;
    r->tile_count = (UINT)(info.size / TILE_SIZE);
    return D12AddressAdd(device, h) ? S_OK : E_OUTOFMEMORY;
}

/* a sparse image in Direct3D's tile shapes, which are Vulkan's standard block shapes. */
static HRESULT create_reserved_texture(D12Device *device, D12Resource *r)
{
    D12Vk *vk = &device->vk;
    VkImageCreateInfo info;
    VkImageFormatListCreateInfo fmt_list;
    VkFormat fmt_pair[2];
    if (!image_info(device, &r->desc, &info, &fmt_list, fmt_pair))
        return E_INVALIDARG;
    info.flags |= VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT |
                  VK_IMAGE_CREATE_SPARSE_ALIASED_BIT;
    r->fmt = D3dGetFormat(r->desc.Format);
    r->aspect = format_aspect(info.format);
    if (r->aspect != VK_IMAGE_ASPECT_COLOR_BIT || info.samples != VK_SAMPLE_COUNT_1_BIT)
        return E_INVALIDARG;
    VkSparseImageFormatProperties props[4];
    UINT count = RTL_NUMBER_OF(props);
    vk->vkGetPhysicalDeviceSparseImageFormatProperties(vk->physical, info.format, info.imageType, info.samples,
                                                       info.usage, info.tiling, &count, props);
    if (!count || (props[0].flags & VK_SPARSE_IMAGE_FORMAT_NONSTANDARD_BLOCK_SIZE_BIT))
        return E_INVALIDARG;
    r->mips = info.mipLevels;
    r->layers = info.arrayLayers;
    r->samples = info.samples;
    r->usage = info.usage;
    r->desc.MipLevels = (UINT16)info.mipLevels;
    if (vk->vkCreateImage(vk->device, &info, nullptr, &r->image) != VK_SUCCESS)
        return E_OUTOFMEMORY;
    VkMemoryRequirements req;
    vk->vkGetImageMemoryRequirements(vk->device, r->image, &req);
    VkSparseImageMemoryRequirements sparse[4];
    count = RTL_NUMBER_OF(sparse);
    vk->vkGetImageSparseMemoryRequirements(vk->device, r->image, &count, sparse);
    if (!count || TILE_SIZE % req.alignment || req.alignment != TILE_SIZE)
        return E_INVALIDARG;
    const VkSparseImageMemoryRequirements *s = &sparse[0];
    r->tile_shape = s->formatProperties.imageGranularity;
    r->standard_mips = D12_MIN(s->imageMipTailFirstLod, r->mips);
    r->packed_tiles = r->standard_mips < r->mips ? (UINT)((s->imageMipTailSize + TILE_SIZE - 1) / TILE_SIZE) : 0;
    r->tail_offset = s->imageMipTailOffset;
    r->tail_stride = s->imageMipTailStride;
    r->single_tail = (s->formatProperties.flags & VK_SPARSE_IMAGE_FORMAT_SINGLE_MIPTAIL_BIT) != 0;
    r->tile_count = layer_start(r, r->layers);
    return init_image(device, r, FALSE);
}

HRESULT D12CreateReservedResource(D12Device *device, const D3D12_RESOURCE_DESC1 *desc, D3D12_RESOURCE_STATES state,
                                  D12Resource **out)
{
    if (!device->tiled_tier || desc->Dimension < D3D12_RESOURCE_DIMENSION_BUFFER ||
        desc->Dimension > D3D12_RESOURCE_DIMENSION_TEXTURE3D || desc->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE1D ||
        (desc->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D && device->tiled_tier < D3D12_TILED_RESOURCES_TIER_3))
        return E_INVALIDARG;
    BOOL buffer = desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER;
    if (buffer && (!desc->Width || desc->Height != 1 || desc->DepthOrArraySize != 1 || desc->MipLevels != 1 ||
                   desc->Layout != D3D12_TEXTURE_LAYOUT_ROW_MAJOR))
        return E_INVALIDARG;
    D12Resource *r = new_resource(device, desc);
    if (!r)
        return E_OUTOFMEMORY;
    r->reserved = TRUE;
    InitializeSRWLock(&r->tiles_lock);
    r->heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;
    r->heap_props.CreationNodeMask = r->heap_props.VisibleNodeMask = 1;
    r->initial_state = state;
    if (buffer && !r->desc.Alignment)
        r->desc.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    HRESULT hr = buffer ? create_reserved_buffer(device, r) : create_reserved_texture(device, r);
    if (SUCCEEDED(hr) && !(r->tiles = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)r->tile_count * sizeof(D12Tile))))
        hr = E_OUTOFMEMORY;
    if (FAILED(hr)) {
        resource_destroy(r);
        HeapFree(GetProcessHeap(), 0, r);
        return hr;
    }
    D12ChildInit(&r->child, device);
    *out = r;
    return S_OK;
}
