/*
 * command queues and fences. a queue submits to one of the device's Vulkan queues and a fence is a timeline
 * semaphore. cpu waits are Vulkan's, which the host's watcher serves without blocking the process's other calls,
 * even for values no submission signals yet.
 */
#include "d3d12_private.h"
#include <mime/mvk_wire.h>

/* ------------------------------------------------------------------ fences */

static D12QueueOp *release_held(D12Device *device, D12QueueOp *done);
static void free_ops(D12QueueOp *op);

static D12Fence *fence_impl(ID3D12Fence1 *iface) { return CONTAINING_RECORD(iface, D12Fence, iface); }

D12Fence *D12FenceFrom(ID3D12Fence *iface) { return iface ? CONTAINING_RECORD(iface, D12Fence, iface) : nullptr; }

static UINT64 fence_note_completion(D12Fence *fence, UINT64 value)
{
    UINT64 previous = __atomic_load_n(&fence->completed, __ATOMIC_RELAXED);
    while (value > previous &&
           !__atomic_compare_exchange_n(&fence->completed, &previous, value, FALSE, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        ;
    return D12_MAX(value, previous);
}

static HRESULT fence_error(D12Device *device, VkResult result)
{
    if (result == VK_ERROR_DEVICE_LOST) {
        D12DeviceLost(device, result);
        return D12DeviceStatus(device, FALSE);
    }
    return D12VkError(result);
}

/* Only a successful read can satisfy a wait or establish a shared fence's initial value. */
static HRESULT fence_value(D12Fence *fence, UINT64 *out)
{
    D12Device *device = fence->child.device;
    UINT64 value;
    VkResult result = device->vk.vkGetSemaphoreCounterValue(device->vk.device, fence->semaphore, &value);
    if (result != VK_SUCCESS)
        return fence_error(device, result);
    if (value == UINT64_MAX)
        return E_INVALIDARG;
    *out = fence_note_completion(fence, value);
    return S_OK;
}

static HRESULT fence_block(D12Fence *fence, UINT64 value)
{
    HRESULT hr = D12WaitTimeline(fence->child.device, fence->semaphore, value);
    if (SUCCEEDED(hr))
        fence_note_completion(fence, value);
    return hr;
}

static BOOL grow_array(void **array, UINT *capacity, UINT count, SIZE_T size)
{
    if (count < *capacity)
        return TRUE;
    UINT grown = *capacity ? *capacity * 2 : 8;
    void *larger = *array ? HeapReAlloc(GetProcessHeap(), 0, *array, grown * size) : HeapAlloc(GetProcessHeap(), 0, grown * size);
    if (!larger)
        return FALSE;
    *array = larger;
    *capacity = grown;
    return TRUE;
}

typedef struct FenceGroup {
    struct FenceGroup *next;
    HANDLE event;
    VkSemaphoreWaitInfo wait;
    ID3D12Fence *fences[];
} FenceGroup;

static void finish_groups(FenceGroup *groups, BOOL signal)
{
    while (groups) {
        FenceGroup *group = groups;
        groups = group->next;
        for (UINT i = 0; i < group->wait.semaphoreCount; i++)
            group->fences[i]->lpVtbl->Release(group->fences[i]);
        if (signal)
            SetEvent(group->event);
        CloseHandle(group->event);
        HeapFree(GetProcessHeap(), 0, group);
    }
}

typedef struct WaitTargets {
    VkSemaphore *semaphores;
    UINT64 *values;
    UINT count, capacity;
    BOOL incomplete;
} WaitTargets;

static void watch_target(WaitTargets *targets, VkSemaphore semaphore, UINT64 value)
{
    for (UINT i = 0; i < targets->count; i++) {
        if (targets->semaphores[i] == semaphore) {
            targets->values[i] = D12_MIN(targets->values[i], value);
            return;
        }
    }
    /* Bound the host wait and periodically retry registrations beyond it. */
    if (targets->count == 256) {
        targets->incomplete = TRUE;
        return;
    }
    if (targets->count == targets->capacity) {
        UINT capacity = targets->capacity ? targets->capacity * 2 : 16;
        VkSemaphore *semaphores = HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(*semaphores));
        UINT64 *values = HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(*values));
        if (!semaphores || !values) {
            targets->incomplete = TRUE;
            HeapFree(GetProcessHeap(), 0, semaphores);
            HeapFree(GetProcessHeap(), 0, values);
            return;
        }
        if (targets->count) {
            memcpy(semaphores, targets->semaphores, targets->count * sizeof(*semaphores));
            memcpy(values, targets->values, targets->count * sizeof(*values));
        }
        HeapFree(GetProcessHeap(), 0, targets->semaphores);
        HeapFree(GetProcessHeap(), 0, targets->values);
        targets->semaphores = semaphores;
        targets->values = values;
        targets->capacity = capacity;
    }
    targets->semaphores[targets->count] = semaphore;
    targets->values[targets->count++] = value;
}

static HRESULT read_waiter_value(D12Fence *fence, UINT64 scan)
{
    if (fence->waiter_scan != scan) {
        HRESULT hr = fence_value(fence, &fence->waiter_value);
        if (FAILED(hr))
            return hr;
        fence->waiter_scan = scan;
    }
    return S_OK;
}

static FenceGroup *check_groups(D12Device *device, WaitTargets *targets, UINT64 scan, HRESULT *error)
{
    FenceGroup *ready = nullptr;
    for (FenceGroup **link = &device->waiting_groups; *link;) {
        FenceGroup *group = *link;
        UINT completed = 0;
        for (UINT i = 0; i < group->wait.semaphoreCount; i++) {
            D12Fence *fence = D12FenceFrom(group->fences[i]);
            *error = read_waiter_value(fence, scan);
            if (FAILED(*error))
                return ready;
            completed += fence->waiter_value >= group->wait.pValues[i];
        }
        if (completed == group->wait.semaphoreCount || (group->wait.flags && completed)) {
            *link = group->next;
            group->next = ready;
            ready = group;
        } else {
            for (UINT i = 0; i < group->wait.semaphoreCount; i++) {
                D12Fence *fence = D12FenceFrom(group->fences[i]);
                if (fence->waiter_value < group->wait.pValues[i])
                    watch_target(targets, group->wait.pSemaphores[i], group->wait.pValues[i]);
            }
            link = &group->next;
        }
    }
    return ready;
}

static void cancel_waits(D12Device *device, HRESULT error)
{
    AcquireSRWLockExclusive(&device->fence_lock);
    D12DeviceFail(device, error);
    D12Fence *pending = device->waiting_fences;
    FenceGroup *groups = device->waiting_groups;
    device->waiting_fences = nullptr;
    device->waiting_groups = nullptr;
    ReleaseSRWLockExclusive(&device->fence_lock);
    while (pending) {
        D12Fence *next = pending->next_waiting;
        pending->next_waiting = nullptr;
        for (UINT i = 0; i < pending->wait_count; i++) {
            SetEvent(pending->waits[i].event);
            CloseHandle(pending->waits[i].event);
        }
        pending->wait_count = 0;
        pending->iface.lpVtbl->Release(&pending->iface);
        pending = next;
    }
    finish_groups(groups, TRUE);
}

/*
 * sets the events of satisfied waits, then waits for any fence's next value or for a new registration.
 * A fence nobody waits on any more is let go before the events are set, so a program that
 * wakes on its event and releases its objects finds nothing of the device still held by this thread.
 */
static DWORD WINAPI waiter_main(void *param)
{
    D12Device *device = param;
    WaitTargets targets = {};
    HANDLE *fired = nullptr;
    UINT fired_count = 0, fired_capacity = 0;
    UINT64 scan = 0;
    BOOL gone = FALSE;
    device->waiter_id = GetCurrentThreadId();
    device->waiter_exit = &gone;
    while (!__atomic_load_n(&device->waiter_stop, __ATOMIC_ACQUIRE)) {
        scan++;
        targets.count = 0;
        targets.incomplete = FALSE;
        D12Fence *done = nullptr;
        AcquireSRWLockExclusive(&device->fence_lock);
        HRESULT error = D12DeviceStatus(device, FALSE);
        if (FAILED(error)) {
            ReleaseSRWLockExclusive(&device->fence_lock);
            cancel_waits(device, error);
            break;
        }
        for (D12Fence **link = &device->waiting_fences; *link;) {
            D12Fence *fence = *link;
            error = read_waiter_value(fence, scan);
            if (FAILED(error))
                break;
            UINT64 value = fence->waiter_value, next = UINT64_MAX;
            AcquireSRWLockExclusive(&fence->lock);
            for (UINT i = 0; i < fence->wait_count;) {
                if (fence->waits[i].value <= value) {
                    if (grow_array((void **)&fired, &fired_capacity, fired_count, sizeof(*fired)))
                        fired[fired_count++] = fence->waits[i].event;
                    else {
                        SetEvent(fence->waits[i].event);
                        CloseHandle(fence->waits[i].event);
                    }
                    fence->waits[i] = fence->waits[--fence->wait_count];
                } else {
                    next = D12_MIN(next, fence->waits[i].value);
                    i++;
                }
            }
            BOOL empty = !fence->wait_count;
            ReleaseSRWLockExclusive(&fence->lock);
            if (empty) {
                *link = fence->next_waiting;
                fence->next_waiting = nullptr;
                fence->next_completed = done;
                done = fence;
                continue;
            }
            watch_target(&targets, fence->semaphore, next);
            link = &fence->next_waiting;
        }
        FenceGroup *ready = SUCCEEDED(error) ? check_groups(device, &targets, scan, &error) : nullptr;
        ReleaseSRWLockExclusive(&device->fence_lock);
        /* the last reference of a program that has let go of everything is this one, and ends the device here. */
        while (done) {
            D12Fence *next = done->next_completed;
            done->next_completed = nullptr;
            done->iface.lpVtbl->Release(&done->iface);
            done = next;
        }
        for (UINT i = 0; i < fired_count; i++) {
            SetEvent(fired[i]);
            CloseHandle(fired[i]);
        }
        fired_count = 0;
        finish_groups(ready, TRUE);
        if (gone)
            break;
        if (FAILED(error)) {
            /* Release completed registrations above, then cancel the ones still linked. */
            cancel_waits(device, error);
            break;
        }
        if (!targets.count) {
            WaitForSingleObject(device->waiter_wake, targets.incomplete ? 10 : INFINITE);
            continue;
        }
        VkSemaphoreWaitInfo wait = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        wait.flags = VK_SEMAPHORE_WAIT_ANY_BIT;
        wait.semaphoreCount = targets.count;
        wait.pSemaphores = targets.semaphores;
        wait.pValues = targets.values;
        UINT64 timeout = targets.incomplete ? 10000000ull : 100000000ull;
        VkResult result = device->vk.wait_semaphores(device->vk.device, &wait, timeout, device->waiter_wake);
        if (result != VK_SUCCESS && result != VK_TIMEOUT && result != VK_NOT_READY) {
            cancel_waits(device, D12VkError(result));
            break;
        }
    }
    HeapFree(GetProcessHeap(), 0, targets.semaphores);
    HeapFree(GetProcessHeap(), 0, targets.values);
    HeapFree(GetProcessHeap(), 0, fired);
    return 0;
}

void D12FenceWake(D12Device *device)
{
    if (device->waiter)
        SetEvent(device->waiter_wake);
}

void D12FenceWaiterStop(D12Device *device)
{
    if (!device->waiter)
        return;
    __atomic_store_n(&device->waiter_stop, TRUE, __ATOMIC_RELEASE);
    if (GetCurrentThreadId() == device->waiter_id) {
        /* the waiter let go of the last reference itself, and leaves its loop when this returns. */
        *device->waiter_exit = TRUE;
        CloseHandle(device->waiter);
        device->waiter = nullptr;
        return;
    }
    D12FenceWake(device);
    WaitForSingleObject(device->waiter, INFINITE);
    CloseHandle(device->waiter);
    device->waiter = nullptr;
}

static HRESULT add_wait(D12Fence *fence, UINT64 value, HANDLE event)
{
    D12Device *device = fence->child.device;
    AcquireSRWLockExclusive(&device->fence_lock);
    HRESULT hr = D12DeviceStatus(device, FALSE);
    if (FAILED(hr)) {
        ReleaseSRWLockExclusive(&device->fence_lock);
        return hr;
    }
    if (!device->waiter && !(device->waiter = CreateThread(nullptr, 0, waiter_main, device, 0, nullptr))) {
        ReleaseSRWLockExclusive(&device->fence_lock);
        return E_OUTOFMEMORY;
    }
    AcquireSRWLockExclusive(&fence->lock);
    if (fence->wait_count == fence->wait_capacity) {
        UINT capacity = fence->wait_capacity ? fence->wait_capacity * 2 : 8;
        D12FenceWait *waits = fence->waits ? HeapReAlloc(GetProcessHeap(), 0, fence->waits, capacity * sizeof(*waits))
                                           : HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(*waits));
        if (!waits) {
            ReleaseSRWLockExclusive(&fence->lock);
            ReleaseSRWLockExclusive(&device->fence_lock);
            return E_OUTOFMEMORY;
        }
        fence->waits = waits;
        fence->wait_capacity = capacity;
    }
    fence->waits[fence->wait_count++] = (D12FenceWait){value, event};
    BOOL listed = fence->wait_count > 1 || fence->next_waiting || device->waiting_fences == fence;
    ReleaseSRWLockExclusive(&fence->lock);
    if (!listed) {
        fence->iface.lpVtbl->AddRef(&fence->iface);
        fence->next_waiting = device->waiting_fences;
        device->waiting_fences = fence;
    }
    ReleaseSRWLockExclusive(&device->fence_lock);
    D12FenceWake(device);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE fence_query(ID3D12Fence1 *iface, REFIID riid, void **out)
{
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_ID3D12Object) ||
        IsEqualGUID(riid, &IID_ID3D12DeviceChild) || IsEqualGUID(riid, &IID_ID3D12Pageable) ||
        IsEqualGUID(riid, &IID_ID3D12Fence) || IsEqualGUID(riid, &IID_ID3D12Fence1)) {
        iface->lpVtbl->AddRef(iface);
        *out = iface;
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE fence_add_ref(ID3D12Fence1 *iface) { return InterlockedIncrement(&fence_impl(iface)->child.refs); }

static ULONG STDMETHODCALLTYPE fence_release(ID3D12Fence1 *iface)
{
    D12Fence *fence = fence_impl(iface);
    ULONG refs = InterlockedDecrement(&fence->child.refs);
    if (!refs) {
        D12Device *device = fence->child.device;
        if (fence->entry)
            device->shared.adapter->lpVtbl->ReleaseSemaphore(device->shared.adapter, device->shared.vk, fence->entry);
        else
            device->vk.vkDestroySemaphore(device->vk.device, fence->semaphore, nullptr);
        MimeShareClose(&fence->share);
        HeapFree(GetProcessHeap(), 0, fence->waits);
        D12ChildRelease(&fence->child);
        HeapFree(GetProcessHeap(), 0, fence);
    }
    return refs;
}

static HRESULT STDMETHODCALLTYPE fence_get_private_data(ID3D12Fence1 *iface, REFGUID guid, UINT *size, void *data)
{
    return MimePrivateGet(&fence_impl(iface)->child.data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE fence_set_private_data(ID3D12Fence1 *iface, REFGUID guid, UINT size, const void *data)
{
    return MimePrivateSet(&fence_impl(iface)->child.data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE fence_set_private_data_interface(ID3D12Fence1 *iface, REFGUID guid,
                                                                  const IUnknown *data)
{
    return MimePrivateSetInterface(&fence_impl(iface)->child.data, guid, data);
}

static HRESULT STDMETHODCALLTYPE fence_set_name(ID3D12Fence1 *iface, LPCWSTR name) { return S_OK; }

static HRESULT STDMETHODCALLTYPE fence_get_device(ID3D12Fence1 *iface, REFIID riid, void **device)
{
    return D12ChildGetDevice(&fence_impl(iface)->child, riid, device);
}

static UINT64 STDMETHODCALLTYPE fence_get_completed_value(ID3D12Fence1 *iface)
{
    D12Fence *fence = fence_impl(iface);
    D12Device *device = fence->child.device;
    HRESULT hr = D12DeviceStatus(device, FALSE);
    UINT64 value;
    if (SUCCEEDED(hr)) {
        hr = fence_value(fence, &value);
        if (SUCCEEDED(hr))
            return value;
        /* This API has no HRESULT. Preserve the first error for GetDeviceRemovedReason. */
        hr = D12DeviceFail(device, hr);
    }
    return hr == DXGI_ERROR_DEVICE_REMOVED ? UINT64_MAX : __atomic_load_n(&fence->completed, __ATOMIC_RELAXED);
}

static HRESULT STDMETHODCALLTYPE fence_set_event_on_completion(ID3D12Fence1 *iface, UINT64 value, HANDLE event)
{
    D12Fence *fence = fence_impl(iface);
    HRESULT hr = D12DeviceStatus(fence->child.device, FALSE);
    if (FAILED(hr))
        return hr;
    UINT64 completed;
    hr = fence_value(fence, &completed);
    if (FAILED(hr))
        return hr;
    if (completed >= value)
        return !event || SetEvent(event) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    if (!event)
        return fence_block(fence, value);
    HANDLE owned;
    hr = MimeFenceReferenceEvent(event, &owned);
    if (SUCCEEDED(hr)) {
        hr = add_wait(fence, value, owned);
        if (FAILED(hr))
            CloseHandle(owned);
    }
    return hr;
}

/*
 * Vulkan timelines only go up: a value at or below the current one is not signalled again. queues holding back a
 * wait for the value go on, after the signal so a submission that waits for it under the lock is not held up.
 */
static HRESULT STDMETHODCALLTYPE fence_signal(ID3D12Fence1 *iface, UINT64 value)
{
    D12Fence *fence = fence_impl(iface);
    D12Device *device = fence->child.device;
    HRESULT hr = D12DeviceStatus(device, TRUE);
    if (FAILED(hr))
        return hr;
    if (value == UINT64_MAX)
        return E_INVALIDARG;
    UINT64 completed;
    hr = fence_value(fence, &completed);
    if (FAILED(hr))
        return hr;
    BOOL higher = value > completed;
    if (higher) {
        VkSemaphoreSignalInfo info = {VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
        info.semaphore = fence->semaphore;
        info.value = value;
        VkResult result = device->vk.vkSignalSemaphore(device->vk.device, &info);
        if (result != VK_SUCCESS)
            return fence_error(device, result);
        fence_note_completion(fence, value);
    }
    AcquireSRWLockExclusive(&device->submit_lock);
    if (value > fence->queued)
        fence->queued = value;
    D12QueueOp *done = release_held(device, nullptr);
    ReleaseSRWLockExclusive(&device->submit_lock);
    free_ops(done);
    if (higher)
        D12FenceWake(device);
    return S_OK;
}

static D3D12_FENCE_FLAGS STDMETHODCALLTYPE fence_get_creation_flags(ID3D12Fence1 *iface)
{
    return fence_impl(iface)->flags;
}

static const struct ID3D12Fence1Vtbl g_fence_vtbl = {
    fence_query,
    fence_add_ref,
    fence_release,
    fence_get_private_data,
    fence_set_private_data,
    fence_set_private_data_interface,
    fence_set_name,
    fence_get_device,
    fence_get_completed_value,
    fence_set_event_on_completion,
    fence_signal,
    fence_get_creation_flags,
};

static D12Fence *alloc_fence(D12Device *device, UINT64 value, D3D12_FENCE_FLAGS flags)
{
    D12Fence *fence = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*fence));
    if (!fence)
        return nullptr;
    fence->iface.lpVtbl = &g_fence_vtbl;
    fence->flags = flags;
    fence->completed = fence->queued = value;
    InitializeSRWLock(&fence->lock);
    fence->child.refs = 1;
    D12ChildInit(&fence->child, device);
    return fence;
}

HRESULT D12CreateFence(D12Device *device, UINT64 value, D3D12_FENCE_FLAGS flags, D12Fence **out)
{
    if (value == UINT64_MAX)
        return E_INVALIDARG;
    D12Fence *fence = alloc_fence(device, value, flags);
    if (!fence)
        return E_OUTOFMEMORY;
    /* a shared fence's payload is exported to other devices as a descriptor. */
    VkExportSemaphoreCreateInfo export = {VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO, nullptr,
                                          VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT};
    VkSemaphoreTypeCreateInfo type = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    type.initialValue = value;
    if (flags & D3D12_FENCE_FLAG_SHARED)
        type.pNext = &export;
    VkSemaphoreCreateInfo info = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
    if (device->vk.vkCreateSemaphore(device->vk.device, &info, nullptr, &fence->semaphore) != VK_SUCCESS) {
        D12ChildRelease(&fence->child);
        HeapFree(GetProcessHeap(), 0, fence);
        return E_OUTOFMEMORY;
    }
    *out = fence;
    return S_OK;
}

HRESULT D12SetEventOnFences(D12Device *device, ID3D12Fence *const *fences, const UINT64 *values, UINT count,
                            UINT flags, HANDLE event)
{
    if (!count || !fences || !values || (flags & ~1u))
        return E_INVALIDARG;
    HRESULT removed = D12DeviceStatus(device, FALSE);
    if (FAILED(removed))
        return removed;
    UINT done = 0;
    for (UINT i = 0; i < count; i++) {
        if (!fences[i] || (const void *)fences[i]->lpVtbl != &g_fence_vtbl ||
            D12FenceFrom(fences[i])->child.device != device)
            return E_INVALIDARG;
        UINT64 completed;
        HRESULT hr = fence_value(D12FenceFrom(fences[i]), &completed);
        if (FAILED(hr))
            return hr;
        done += completed >= values[i];
    }
    if (done == count || (flags && done))
        return !event || SetEvent(event) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    if (count == 1)
        return fence_set_event_on_completion(&D12FenceFrom(fences[0])->iface, values[0], event);

    /* Align the Vulkan handles and values even in a 32-bit process. The
     * worker owns the copied targets and a reference to every semaphore owner. */
    SIZE_T item = sizeof(ID3D12Fence *) + sizeof(VkSemaphore) + sizeof(UINT64);
    if (count > ((SIZE_T)-1 - sizeof(FenceGroup) - 7) / item)
        return E_OUTOFMEMORY;
    FenceGroup *group = HeapAlloc(GetProcessHeap(), 0, sizeof(*group) + count * item + 7);
    if (!group)
        return E_OUTOFMEMORY;
    VkSemaphore *sems = (VkSemaphore *)(((ULONG_PTR)(group->fences + count) + 7) & ~(ULONG_PTR)7);
    UINT64 *targets = (UINT64 *)(sems + count);
    for (UINT i = 0; i < count; i++) {
        group->fences[i] = fences[i];
        sems[i] = D12FenceFrom(fences[i])->semaphore;
        targets[i] = values[i];
    }
    group->wait = (VkSemaphoreWaitInfo){VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr,
                                       flags ? VK_SEMAPHORE_WAIT_ANY_BIT : 0, count, sems, targets};
    HRESULT hr;
    if (event) {
        hr = MimeFenceReferenceEvent(event, &group->event);
        if (SUCCEEDED(hr)) {
            AcquireSRWLockExclusive(&device->fence_lock);
            hr = D12DeviceStatus(device, FALSE);
            if (SUCCEEDED(hr) && !device->waiter &&
                !(device->waiter = CreateThread(nullptr, 0, waiter_main, device, 0, nullptr)))
                hr = HRESULT_FROM_WIN32(GetLastError());
            if (SUCCEEDED(hr)) {
                for (UINT i = 0; i < count; i++)
                    fences[i]->lpVtbl->AddRef(fences[i]);
                group->next = device->waiting_groups;
                device->waiting_groups = group;
            }
            ReleaseSRWLockExclusive(&device->fence_lock);
            if (SUCCEEDED(hr)) {
                D12FenceWake(device);
                return S_OK;
            }
            CloseHandle(group->event);
        }
    } else {
        while (SUCCEEDED(hr = D12DeviceStatus(device, FALSE))) {
            VkResult result = device->vk.vkWaitSemaphores(device->vk.device, &group->wait, 100000000ull);
            if (result != VK_TIMEOUT) {
                hr = fence_error(device, result);
                break;
            }
        }
    }
    HeapFree(GetProcessHeap(), 0, group);
    return hr;
}

/* ------------------------------------------------------------------ queues */

static D12Queue *queue_impl(ID3D12CommandQueue *iface) { return CONTAINING_RECORD(iface, D12Queue, iface); }

D12Queue *D12QueueFrom(ID3D12CommandQueue *iface) { return iface ? queue_impl(iface) : nullptr; }

/*
 * submits the device's own commands, if any, in a batch of their own, so they wait for none of the program's fences:
 * every queue's next submission waits for them. then the buffers with the given waits and signals, and optionally
 * the queue's own timeline. submit_lock is held throughout.
 */
static BOOL submit(D12Queue *queue, const VkCommandBuffer *buffers, UINT count, const VkSemaphoreSubmitInfo *waits,
                   UINT wait_count, const VkSemaphoreSubmitInfo *signals, UINT signal_count, BOOL need_serial, BOOL defer,
                   BOOL upload_descriptors, UINT64 *out_serial)
{
    D12Device *device = queue->child.device;
    if (out_serial)
        *out_serial = 0;
    if (FAILED(D12DeviceStatus(device, FALSE)))
        return FALSE;
    /* Reserve separate slots for the descriptor upload, init wait, sparse wait and timeline signal. */
    VkCommandBufferSubmitInfo cmds[RTL_NUMBER_OF(queue->pending_cmds) + 1];
    VkSemaphoreSubmitInfo wait_infos[RTL_NUMBER_OF(queue->pending_waits) + 2], signal_infos[9];
    if (count > RTL_NUMBER_OF(cmds) - 1 || wait_count > RTL_NUMBER_OF(wait_infos) - 2 ||
        signal_count > RTL_NUMBER_OF(signal_infos) - 1) {
        D12DeviceFail(device, E_INVALIDARG);
        return FALSE;
    }
    UINT n = 0, w = 0, s = 0;
    /* The submit lock keeps the queue serial stable across descriptor recording. */
    if (count && __atomic_load_n(&device->graves, __ATOMIC_ACQUIRE))
        D12DescriptorsSweep(device);
    VkCommandBuffer upload = VK_NULL_HANDLE, init;
    UINT64 init_serial;
    if ((count && upload_descriptors && !D12DescriptorsUpload(queue, queue->next_serial, &upload)) ||
        !D12TakeInitCommands(device, &init_serial, &init)) {
        D12DeviceFail(device, DXGI_ERROR_DEVICE_REMOVED);
        if (upload)
            D12DescriptorsRejectUpload(queue);
        return FALSE;
    }
    VkCommandBufferSubmitInfo init_cmd = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, init};
    VkSemaphoreSubmitInfo init_signal = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, device->init_timeline,
                                         init_serial, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
    /* Always submit device init batches on the dedicated init_queue so init_timeline signals strictly in order. */
    if (init && device->init_queue && device->init_queue != queue->queue) {
        VkSubmitInfo2 init_batch = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        init_batch.commandBufferInfoCount = 1;
        init_batch.pCommandBufferInfos = &init_cmd;
        init_batch.signalSemaphoreInfoCount = 1;
        init_batch.pSignalSemaphoreInfos = &init_signal;
        AcquireSRWLockExclusive(device->init_queue_lock);
        VkResult ir = device->submit_slot != MVK_D12_NO_SLOT
            ? device->vk.submit2(device->init_queue, 1, &init_batch, device->submit_slot, FALSE)
            : device->vk.vkQueueSubmit2(device->init_queue, 1, &init_batch, VK_NULL_HANDLE);
        ReleaseSRWLockExclusive(device->init_queue_lock);
        if (ir != VK_SUCCESS) {
            if (device->init_last >= 0)
                device->init_batches[device->init_last].serial = 0;
            D12DeviceFail(device, D12VkError(ir));
            D12Log("d3d12: init vkQueueSubmit2 failed");
            D12InitDone(device);
            if (upload)
                D12DescriptorsRejectUpload(queue);
            if (out_serial)
                *out_serial = 0;
            return FALSE;
        }
        device->init_serial = init_serial;
        D12InitDone(device);
        init = VK_NULL_HANDLE;
    }
    if (upload) {
        cmds[n++] = (VkCommandBufferSubmitInfo){VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, upload};
        need_serial = TRUE;
    }
    for (UINT i = 0; i < count; i++)
        cmds[n++] = (VkCommandBufferSubmitInfo){VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, buffers[i]};
    /* another queue's submission ran the device's commands, so wait once per new init_serial. */
    if (!init && init_serial > queue->seen_init_serial) {
        wait_infos[w] = (VkSemaphoreSubmitInfo){VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        wait_infos[w].semaphore = device->init_timeline;
        wait_infos[w].value = init_serial;
        wait_infos[w++].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    }
    for (UINT i = 0; i < wait_count; i++)
        wait_infos[w++] = waits[i];
    for (UINT i = 0; i < signal_count; i++)
        signal_infos[s++] = signals[i];
    AcquireSRWLockExclusive(queue->queue_lock);
    if (queue->bind_serial) {
        wait_infos[w] = (VkSemaphoreSubmitInfo){VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        wait_infos[w].semaphore = queue->timeline;
        wait_infos[w].value = queue->bind_serial;
        wait_infos[w++].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    }
    UINT64 serial = 0;
    if (need_serial) {
        serial = queue->next_serial;
        signal_infos[s] = (VkSemaphoreSubmitInfo){VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        signal_infos[s].semaphore = queue->timeline;
        signal_infos[s].value = serial;
        signal_infos[s++].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    }
    /* the init batch's closing barrier orders its commands before the next batch's, which comes later on the queue. */
    VkSubmitInfo2 batches[2] = {{VK_STRUCTURE_TYPE_SUBMIT_INFO_2}, {VK_STRUCTURE_TYPE_SUBMIT_INFO_2}};
    UINT b = 0;
    if (init) {
        batches[b].commandBufferInfoCount = 1;
        batches[b].pCommandBufferInfos = &init_cmd;
        batches[b].signalSemaphoreInfoCount = 1;
        batches[b++].pSignalSemaphoreInfos = &init_signal;
    }
    batches[b].waitSemaphoreInfoCount = w;
    batches[b].pWaitSemaphoreInfos = wait_infos;
    batches[b].commandBufferInfoCount = n;
    batches[b].pCommandBufferInfos = cmds;
    batches[b].signalSemaphoreInfoCount = s;
    batches[b++].pSignalSemaphoreInfos = signal_infos;
    /* An initialization serial or descriptor upload is published only after
     * the host accepted the work. Signal and Wait also need the host result. */
    VkResult result = device->submit_slot != MVK_D12_NO_SLOT
        ? device->vk.submit2(queue->queue, b, batches, device->submit_slot, defer && !init && !upload)
        : device->vk.vkQueueSubmit2(queue->queue, b, batches, VK_NULL_HANDLE);
    BOOL ok = result == VK_SUCCESS;
    if (!ok) {
        D12DeviceFail(device, D12VkError(result));
        D12Log("d3d12: vkQueueSubmit2 failed");
        serial = 0;
    } else {
        if (need_serial) {
            queue->next_serial++;
            queue->unsignaled_work = FALSE;
        } else if (n || w || s) {
            queue->unsignaled_work = TRUE;
        }
        queue->seen_init_serial = init_serial;
        queue->bind_serial = 0;
    }
    ReleaseSRWLockExclusive(queue->queue_lock);
    if (init) {
        if (ok)
            device->init_serial = init_serial;
        else if (device->init_last >= 0)
            device->init_batches[device->init_last].serial = 0;
        D12InitDone(device);
    }
    if (!ok && upload)
        D12DescriptorsRejectUpload(queue);
    if (out_serial)
        *out_serial = serial;
    return ok;
}

/* ------------------------------------------------------------------ held back work */

/*
 * Direct3D 12 lets a queue wait for a value nothing signals yet while the other queues run on. a vulkan wait like
 * that holds up what follows it on its vulkan queue, which other queues of the program may share, and the device's
 * own commands when the next submission is that queue's, which every queue then waits for: when the value comes
 * from one of those, nothing moves again. so such a wait and what the queue gets after it are held back here, and
 * go to vulkan in order once a submission or the cpu signals the value. a vulkan wait then only ever waits for work
 * submitted before it, which cannot wait for it in turn.
 */
enum { OP_EXECUTE, OP_SIGNAL, OP_WAIT };

struct D12QueueOp {
    struct D12QueueOp *next;
    UINT kind;
    D12Fence *fence;
    UINT64 value;
    UINT count;
    VkCommandBuffer buffers[];
};

/*
 * a wait for the value ends without more of the program's work: a submission or the cpu signals it already, or the
 * fence is shared and others signal it.
 */
static BOOL reachable(D12Fence *fence, UINT64 value)
{
    return value <= fence->queued || (fence->flags & D3D12_FENCE_FLAG_SHARED);
}

static BOOL flush_pending(D12Queue *queue, const VkSemaphoreSubmitInfo *signals, UINT signal_count, BOOL need_serial)
{
    if (!queue->pending_wait_count && !queue->pending_cmd_count && !signal_count &&
        !(need_serial && queue->unsignaled_work))
        return TRUE;
    BOOL defer = !need_serial && !signal_count && !queue->pending_wait_count;
    BOOL ok = submit(queue, queue->pending_cmds, queue->pending_cmd_count, queue->pending_waits,
                     queue->pending_wait_count, signals, signal_count, need_serial, defer, TRUE, nullptr);
    queue->pending_wait_count = 0;
    queue->pending_cmd_count = 0;
    return ok;
}

static void run_execute(D12Queue *queue, const VkCommandBuffer *buffers, UINT count)
{
    UINT at = 0;
    while (at < count) {
        UINT space = (UINT)RTL_NUMBER_OF(queue->pending_cmds) - queue->pending_cmd_count;
        if (!space) {
            flush_pending(queue, nullptr, 0, FALSE);
            space = (UINT)RTL_NUMBER_OF(queue->pending_cmds);
        }
        UINT take = D12_MIN(count - at, space);
        memcpy(queue->pending_cmds + queue->pending_cmd_count, buffers + at, take * sizeof(*buffers));
        queue->pending_cmd_count += take;
        at += take;
    }
}

/* Vulkan timelines only go up: a value at or below one already signalled is not signalled again. */
static void run_signal(D12Queue *queue, D12Fence *fence, UINT64 value)
{
    if (value <= fence->queued) {
        flush_pending(queue, nullptr, 0, FALSE);
        return;
    }
    UINT64 prior = fence->gpu_queued;
    UINT64 completed = __atomic_load_n(&fence->completed, __ATOMIC_ACQUIRE);
    BOOL cross_queue = fence->last_signal_queue && fence->last_signal_queue != queue->queue && prior > completed;
    VkSemaphoreSubmitInfo signal = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, fence->semaphore, value,
                                    VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
    BOOL accepted;
    if (cross_queue) {
        BOOL already_waited = FALSE;
        for (UINT i = 0; i < queue->pending_wait_count; i++)
            if (queue->pending_waits[i].semaphore == fence->semaphore && queue->pending_waits[i].value >= prior) {
                already_waited = TRUE;
                break;
            }
        if (!already_waited) {
            if (queue->pending_wait_count == RTL_NUMBER_OF(queue->pending_waits) &&
                !flush_pending(queue, nullptr, 0, FALSE))
                return;
            VkSemaphoreSubmitInfo waits[RTL_NUMBER_OF(queue->pending_waits) + 1];
            UINT wait_count = queue->pending_wait_count;
            if (wait_count)
                memcpy(waits, queue->pending_waits, wait_count * sizeof(*waits));
            waits[wait_count++] = (VkSemaphoreSubmitInfo){VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr,
                                                          fence->semaphore, prior,
                                                          VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
            accepted = submit(queue, queue->pending_cmds, queue->pending_cmd_count, waits, wait_count, &signal, 1,
                              FALSE, FALSE, TRUE, nullptr);
        } else {
            accepted = submit(queue, queue->pending_cmds, queue->pending_cmd_count, queue->pending_waits,
                              queue->pending_wait_count, &signal, 1, FALSE, FALSE, TRUE, nullptr);
        }
        queue->pending_wait_count = 0;
        queue->pending_cmd_count = 0;
    } else {
        accepted = submit(queue, queue->pending_cmds, queue->pending_cmd_count, queue->pending_waits,
                          queue->pending_wait_count, &signal, 1, FALSE, FALSE, TRUE, nullptr);
        queue->pending_wait_count = 0;
        queue->pending_cmd_count = 0;
    }
    if (accepted) {
        fence->queued = value;
        fence->gpu_queued = value;
        fence->last_signal_queue = queue->queue;
    }
}

static void run_op(D12Queue *queue, UINT kind, D12Fence *fence, UINT64 value, const VkCommandBuffer *buffers,
                   UINT count)
{
    if (kind == OP_EXECUTE) {
        run_execute(queue, buffers, count);
    } else if (kind == OP_SIGNAL) {
        run_signal(queue, fence, value);
    } else {
        if (queue->pending_cmd_count || queue->pending_wait_count >= RTL_NUMBER_OF(queue->pending_waits))
            flush_pending(queue, nullptr, 0, FALSE);
        queue->pending_waits[queue->pending_wait_count++] = (VkSemaphoreSubmitInfo){
            VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, fence->semaphore, value,
            VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
    }
}

/* runs the queue's first held back operation and puts it on the list of those to free outside the lock. */
static D12QueueOp *run_first(D12Queue *queue, D12QueueOp *done)
{
    D12QueueOp *op = queue->held;
    if (!(queue->held = op->next))
        queue->held_tail = &queue->held;
    run_op(queue, op->kind, op->fence, op->value, op->buffers, op->count);
    op->next = done;
    return op;
}

/* runs what the queues held back that no wait holds up any more, until nothing more is let go. */
static D12QueueOp *release_held(D12Device *device, D12QueueOp *done)
{
    BOOL any = FALSE;
    for (BOOL progress = TRUE; progress;) {
        progress = FALSE;
        for (D12Queue *queue = device->queue_list; queue; queue = queue->next) {
            D12QueueOp *op;
            while ((op = queue->held) && (op->kind != OP_WAIT || reachable(op->fence, op->value))) {
                done = run_first(queue, done);
                progress = any = TRUE;
            }
        }
    }
    if (any)
        WakeAllConditionVariable(&device->released);
    return done;
}

/* runs all the queue holds back, waits for values nothing signals yet included. */
static D12QueueOp *run_held(D12Queue *queue, D12QueueOp *done)
{
    while (queue->held)
        done = run_first(queue, done);
    return release_held(queue->child.device, done);
}

static void free_ops(D12QueueOp *op)
{
    while (op) {
        D12QueueOp *next = op->next;
        if (op->fence)
            op->fence->iface.lpVtbl->Release(&op->fence->iface);
        HeapFree(GetProcessHeap(), 0, op);
        op = next;
    }
}

/* runs an operation of the program's, unless work before it is held back or it waits for what nothing signals yet. */
static HRESULT queue_op(D12Queue *queue, UINT kind, D12Fence *fence, UINT64 value, const VkCommandBuffer *buffers,
                     UINT count)
{
    D12Device *device = queue->child.device;
    D12QueueOp *done = nullptr;
    AcquireSRWLockExclusive(&device->submit_lock);
    HRESULT hr = D12DeviceStatus(device, FALSE);
    if (FAILED(hr)) {
        ReleaseSRWLockExclusive(&device->submit_lock);
        return hr;
    }
    if (queue->held || (kind == OP_WAIT && !reachable(fence, value))) {
        D12QueueOp *op = HeapAlloc(GetProcessHeap(), 0, sizeof(*op) + count * sizeof(*buffers));
        if (op) {
            *op = (D12QueueOp){nullptr, kind, fence, value, count};
            if (count)
                memcpy(op->buffers, buffers, count * sizeof(*buffers));
            if (fence)
                fence->iface.lpVtbl->AddRef(&fence->iface);
            *queue->held_tail = op;
            queue->held_tail = &op->next;
            ReleaseSRWLockExclusive(&device->submit_lock);
            return S_OK;
        }
        ReleaseSRWLockExclusive(&device->submit_lock);
        return E_OUTOFMEMORY;
    }
    run_op(queue, kind, fence, value, buffers, count);
    if (kind == OP_SIGNAL)
        done = release_held(device, done);
    ReleaseSRWLockExclusive(&device->submit_lock);
    free_ops(done);
    return D12DeviceStatus(device, FALSE);
}

/*
 * presents, tile mappings and idle waits go to vulkan at once, so what the queue holds back must go first: they wait
 * a while for another thread to signal what it waits for, then run it as it is.
 */
D12QueueOp *D12QueueLock(D12Queue *queue, BOOL need_serial)
{
    D12Device *device = queue->child.device;
    D12QueueOp *done = nullptr;
    AcquireSRWLockExclusive(&device->submit_lock);
    ULONGLONG start = GetTickCount64();
    while (queue->held && SUCCEEDED(D12DeviceStatus(device, FALSE))) {
        ULONGLONG waited = GetTickCount64() - start;
        if (waited >= 1000 ||
            !SleepConditionVariableSRW(&device->released, &device->submit_lock, (DWORD)(1000 - waited), 0))
            break;
    }
    if (queue->held)
        done = run_held(queue, done);
    /* A sparse bind or idle wait needs a timeline value even after a previously flushed batch. */
    flush_pending(queue, nullptr, 0, need_serial);
    return done;
}

void D12QueueUnlock(D12Queue *queue, D12QueueOp *done)
{
    ReleaseSRWLockExclusive(&queue->child.device->submit_lock);
    free_ops(done);
}

UINT64 D12QueueSubmit(D12Queue *queue, const VkCommandBuffer *buffers, UINT count, const VkSemaphoreSubmitInfo *waits,
                      UINT wait_count, const VkSemaphoreSubmitInfo *signals, UINT signal_count)
{
    D12QueueOp *done = D12QueueLock(queue, FALSE);
    UINT64 serial = 0;
    submit(queue, buffers, count, waits, wait_count, signals, signal_count, TRUE, TRUE, FALSE, &serial);
    D12QueueUnlock(queue, done);
    return serial;
}

VkResult D12QueueWaitIdle(D12Queue *queue)
{
    D12Device *device = queue->child.device;
    D12QueueOp *done = D12QueueLock(queue, TRUE);
    UINT64 serial = queue->next_serial - 1;
    D12QueueUnlock(queue, done);
    if (SUCCEEDED(D12DeviceStatus(device, TRUE)) && SUCCEEDED(D12WaitTimeline(device, queue->timeline, serial)))
        return VK_SUCCESS;
    /* The last serial may never signal. Drain the actual queue before any
     * command buffers, descriptors or synchronization objects are destroyed. */
    AcquireSRWLockExclusive(queue->queue_lock);
    VkResult result = device->vk.vkQueueWaitIdle(queue->queue);
    ReleaseSRWLockExclusive(queue->queue_lock);
    return result == VK_SUCCESS ? VK_ERROR_DEVICE_LOST : result;
}

static HRESULT STDMETHODCALLTYPE queue_query(ID3D12CommandQueue *iface, REFIID riid, void **out)
{
    D12Queue *queue = queue_impl(iface);
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_ID3D12Object) ||
        IsEqualGUID(riid, &IID_ID3D12DeviceChild) || IsEqualGUID(riid, &IID_ID3D12Pageable) ||
        IsEqualGUID(riid, &IID_ID3D12CommandQueue)) {
        *out = &queue->iface;
    } else if (IsEqualGUID(riid, &IID_IMimeDXGIPresenter)) {
        *out = &queue->presenter;
    } else {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&queue->child.refs);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE queue_add_ref(ID3D12CommandQueue *iface)
{
    return InterlockedIncrement(&queue_impl(iface)->child.refs);
}

static ULONG STDMETHODCALLTYPE queue_release(ID3D12CommandQueue *iface)
{
    D12Queue *queue = queue_impl(iface);
    ULONG refs = InterlockedDecrement(&queue->child.refs);
    if (!refs) {
        D12Device *device = queue->child.device;
        D12QueueWaitIdle(queue);
        AcquireSRWLockExclusive(&device->submit_lock);
        for (D12Queue **link = &device->queue_list; *link; link = &(*link)->next)
            if (*link == queue) {
                *link = queue->next;
                break;
            }
        ReleaseSRWLockExclusive(&device->submit_lock);
        D12DescriptorsRemoveQueue(queue);
        device->vk.vkDestroySemaphore(device->vk.device, queue->timeline, nullptr);
        D12ChildRelease(&queue->child);
        HeapFree(GetProcessHeap(), 0, queue);
    }
    return refs;
}

static HRESULT STDMETHODCALLTYPE queue_get_private_data(ID3D12CommandQueue *iface, REFGUID guid, UINT *size,
                                                        void *data)
{
    return MimePrivateGet(&queue_impl(iface)->child.data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE queue_set_private_data(ID3D12CommandQueue *iface, REFGUID guid, UINT size,
                                                        const void *data)
{
    return MimePrivateSet(&queue_impl(iface)->child.data, guid, size, data);
}

static HRESULT STDMETHODCALLTYPE queue_set_private_data_interface(ID3D12CommandQueue *iface, REFGUID guid,
                                                                  const IUnknown *data)
{
    return MimePrivateSetInterface(&queue_impl(iface)->child.data, guid, data);
}

static HRESULT STDMETHODCALLTYPE queue_set_name(ID3D12CommandQueue *iface, LPCWSTR name) { return S_OK; }

static HRESULT STDMETHODCALLTYPE queue_get_device(ID3D12CommandQueue *iface, REFIID riid, void **device)
{
    return D12ChildGetDevice(&queue_impl(iface)->child, riid, device);
}

/* tiled resources are not supported. */
static void STDMETHODCALLTYPE queue_update_tile_mappings(ID3D12CommandQueue *iface, ID3D12Resource *resource,
                                                         UINT region_count,
                                                         const D3D12_TILED_RESOURCE_COORDINATE *region_starts,
                                                         const D3D12_TILE_REGION_SIZE *region_sizes, ID3D12Heap *heap,
                                                         UINT range_count, const D3D12_TILE_RANGE_FLAGS *range_flags,
                                                         const UINT *heap_starts, const UINT *range_tile_counts,
                                                         D3D12_TILE_MAPPING_FLAGS flags)
{
    D12UpdateTileMappings(queue_impl(iface), D12ResourceFrom(resource), region_count, region_starts, region_sizes,
                          D12HeapFrom(heap), range_count, range_flags, heap_starts, range_tile_counts);
}

static void STDMETHODCALLTYPE queue_copy_tile_mappings(ID3D12CommandQueue *iface, ID3D12Resource *dst,
                                                       const D3D12_TILED_RESOURCE_COORDINATE *dst_start,
                                                       ID3D12Resource *src,
                                                       const D3D12_TILED_RESOURCE_COORDINATE *src_start,
                                                       const D3D12_TILE_REGION_SIZE *size,
                                                       D3D12_TILE_MAPPING_FLAGS flags)
{
    D12CopyTileMappings(queue_impl(iface), D12ResourceFrom(dst), dst_start, D12ResourceFrom(src), src_start, size);
}

VkCommandBuffer D12CommandListBuffer(ID3D12CommandList *list);
BOOL D12CommandListNeedsBoundary(ID3D12CommandList *list);

static void STDMETHODCALLTYPE queue_execute_command_lists(ID3D12CommandQueue *iface, UINT count,
                                                          ID3D12CommandList *const *lists)
{
    D12Queue *queue = queue_impl(iface);
    if ((SIZE_T)count > (SIZE_T)-1 - 1 ||
        (SIZE_T)count + 1 > (SIZE_T)-1 / sizeof(VkCommandBuffer)) {
        D12DeviceFail(queue->child.device, E_OUTOFMEMORY);
        return;
    }
    SIZE_T allocation_count = (SIZE_T)count + 1;
    VkCommandBuffer local[64];
    VkCommandBuffer *buffers =
        count < RTL_NUMBER_OF(local) ? local : HeapAlloc(GetProcessHeap(), 0, allocation_count * sizeof(*buffers));
    if (!buffers) {
        D12DeviceFail(queue->child.device, E_OUTOFMEMORY);
        return;
    }
    UINT n = 0;
    BOOL need_before = __atomic_exchange_n(&queue->need_boundary, FALSE, __ATOMIC_ACQ_REL);
    if (need_before)
        buffers[n++] = queue->child.device->boundary_cmd;
    BOOL next_need = FALSE;
    for (UINT i = 0; i < count; i++) {
        VkCommandBuffer cmd = lists[i] ? D12CommandListBuffer(lists[i]) : VK_NULL_HANDLE;
        if (cmd) {
            buffers[n++] = cmd;
            if (D12CommandListNeedsBoundary(lists[i]))
                next_need = TRUE;
        }
    }
    if (next_need)
        __atomic_store_n(&queue->need_boundary, TRUE, __ATOMIC_RELEASE);
    if (n) {
        HRESULT hr = queue_op(queue, OP_EXECUTE, nullptr, 0, buffers, n);
        if (FAILED(hr))
            D12DeviceFail(queue->child.device, hr);
    }
    if (buffers != local)
        HeapFree(GetProcessHeap(), 0, buffers);
}

static void STDMETHODCALLTYPE queue_set_marker(ID3D12CommandQueue *iface, UINT metadata, const void *data, UINT size)
{
}

static void STDMETHODCALLTYPE queue_end_event(ID3D12CommandQueue *iface) {}

static HRESULT STDMETHODCALLTYPE queue_signal(ID3D12CommandQueue *iface, ID3D12Fence *fence_iface, UINT64 value)
{
    D12Queue *queue = queue_impl(iface);
    D12Fence *fence = D12FenceFrom(fence_iface);
    if (!fence || (const void *)fence_iface->lpVtbl != &g_fence_vtbl || fence->child.device != queue->child.device)
        return E_INVALIDARG;
    if (value == UINT64_MAX)
        return E_INVALIDARG;
    /* The native timeline already wakes pending fence registrations when this
     * value completes. Waking the worker here adds a synchronous host call. */
    return queue_op(queue, OP_SIGNAL, fence, value, nullptr, 0);
}

static HRESULT STDMETHODCALLTYPE queue_wait(ID3D12CommandQueue *iface, ID3D12Fence *fence_iface, UINT64 value)
{
    D12Queue *queue = queue_impl(iface);
    D12Fence *fence = D12FenceFrom(fence_iface);
    if (!fence || (const void *)fence_iface->lpVtbl != &g_fence_vtbl || fence->child.device != queue->child.device)
        return E_INVALIDARG;
    return queue_op(queue, OP_WAIT, fence, value, nullptr, 0);
}

static HRESULT STDMETHODCALLTYPE queue_get_timestamp_frequency(ID3D12CommandQueue *iface, UINT64 *frequency)
{
    if (!frequency)
        return E_INVALIDARG;
    FLOAT period = queue_impl(iface)->child.device->properties.limits.timestampPeriod;
    *frequency = (UINT64)(1e9 / (period > 0 ? period : 1.0f));
    return S_OK;
}

/* guessed: Vulkan cannot tie the gpu clock to the cpu's here, so the gpu timestamp is the cpu's in its units. */
static HRESULT STDMETHODCALLTYPE queue_get_clock_calibration(ID3D12CommandQueue *iface, UINT64 *gpu, UINT64 *cpu)
{
    if (!gpu || !cpu)
        return E_INVALIDARG;
    LARGE_INTEGER counter, frequency;
    QueryPerformanceCounter(&counter);
    QueryPerformanceFrequency(&frequency);
    UINT64 gpu_frequency;
    queue_get_timestamp_frequency(iface, &gpu_frequency);
    *cpu = counter.QuadPart;
    *gpu = (UINT64)((double)counter.QuadPart * gpu_frequency / frequency.QuadPart);
    return S_OK;
}

static D3D12_COMMAND_QUEUE_DESC *STDMETHODCALLTYPE queue_get_desc(ID3D12CommandQueue *iface,
                                                                  D3D12_COMMAND_QUEUE_DESC *ret)
{
    *ret = queue_impl(iface)->desc;
    return ret;
}

static const struct ID3D12CommandQueueVtbl g_queue_vtbl = {
    queue_query,
    queue_add_ref,
    queue_release,
    queue_get_private_data,
    queue_set_private_data,
    queue_set_private_data_interface,
    queue_set_name,
    queue_get_device,
    queue_update_tile_mappings,
    queue_copy_tile_mappings,
    queue_execute_command_lists,
    queue_set_marker,
    queue_set_marker,
    queue_end_event,
    queue_signal,
    queue_wait,
    queue_get_timestamp_frequency,
    queue_get_clock_calibration,
    queue_get_desc,
};

/* ------------------------------------------------------------------ IMimeDXGIPresenter */

static D12Queue *presenter_impl(IMimeDXGIPresenter *iface) { return CONTAINING_RECORD(iface, D12Queue, presenter); }

static HRESULT STDMETHODCALLTYPE presenter_query(IMimeDXGIPresenter *iface, REFIID riid, void **out)
{
    return queue_query(&presenter_impl(iface)->iface, riid, out);
}

static ULONG STDMETHODCALLTYPE presenter_add_ref(IMimeDXGIPresenter *iface)
{
    return queue_add_ref(&presenter_impl(iface)->iface);
}

static ULONG STDMETHODCALLTYPE presenter_release(IMimeDXGIPresenter *iface)
{
    return queue_release(&presenter_impl(iface)->iface);
}

static HRESULT STDMETHODCALLTYPE presenter_create_swap_chain(IMimeDXGIPresenter *iface, IDXGIFactory *factory,
                                                             HWND window, const DXGI_SWAP_CHAIN_DESC1 *desc,
                                                             const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *fullscreen,
                                                             IDXGIOutput *restrict_to, IDXGISwapChain1 **swapchain)
{
    D12Queue *queue = presenter_impl(iface);
    if (queue->desc.Type != D3D12_COMMAND_LIST_TYPE_DIRECT)
        return DXGI_ERROR_INVALID_CALL;
    return D12CreateSwapChain(queue, factory, window, desc, fullscreen, swapchain);
}

/* Direct3D 12 swap chains present to windows only. */
static HRESULT STDMETHODCALLTYPE presenter_create_composition_swap_chain(IMimeDXGIPresenter *iface,
                                                                         IDXGIFactory *factory, HANDLE surface,
                                                                         const DXGI_SWAP_CHAIN_DESC1 *desc,
                                                                         IDXGIOutput *restrict_to,
                                                                         IDXGISwapChain1 **swapchain)
{
    return DXGI_ERROR_UNSUPPORTED;
}

static const struct IMimeDXGIPresenterVtbl g_presenter_vtbl = {
    presenter_query,
    presenter_add_ref,
    presenter_release,
    presenter_create_swap_chain,
    presenter_create_composition_swap_chain,
};

HRESULT D12CreateQueue(D12Device *device, const D3D12_COMMAND_QUEUE_DESC *desc, D12Queue **out)
{
    if (desc->Type != D3D12_COMMAND_LIST_TYPE_DIRECT && desc->Type != D3D12_COMMAND_LIST_TYPE_COMPUTE &&
        desc->Type != D3D12_COMMAND_LIST_TYPE_COPY)
        return E_INVALIDARG;
    D12Queue *queue = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*queue));
    if (!queue)
        return E_OUTOFMEMORY;
    queue->iface.lpVtbl = &g_queue_vtbl;
    queue->presenter.lpVtbl = &g_presenter_vtbl;
    queue->desc = *desc;
    if (!queue->desc.NodeMask)
        queue->desc.NodeMask = 1;
    /* round robin over the family's queues so the program's queues run side by side where possible. */
    /* the first queue is left to Direct3D 11, and when >2 queues exist the second is dedicated to D3D12 init batches. */
    UINT base = device->queue_count > 2 ? 2 : (device->queue_count > 1 ? 1 : 0);
    UINT spare = device->queue_count > base ? device->queue_count - base : 1;
    UINT index = (UINT)InterlockedIncrement(&device->next_queue) % spare + base;
    queue->queue = device->queues[index];
    queue->queue_lock = &device->shared.vk->QueueLocks[index];
    queue->family = device->family;
    queue->next_serial = 1;
    VkSemaphoreTypeCreateInfo type = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo info = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
    if (device->vk.vkCreateSemaphore(device->vk.device, &info, nullptr, &queue->timeline) != VK_SUCCESS) {
        HeapFree(GetProcessHeap(), 0, queue);
        return E_OUTOFMEMORY;
    }
    queue->child.refs = 1;
    D12ChildInit(&queue->child, device);
    queue->held_tail = &queue->held;
    D12DescriptorsAddQueue(queue);
    AcquireSRWLockExclusive(&device->submit_lock);
    queue->next = device->queue_list;
    device->queue_list = queue;
    ReleaseSRWLockExclusive(&device->submit_lock);
    *out = queue;
    return S_OK;
}

/* ------------------------------------------------------------------ shared fences */

/*
 * the first handle makes the kernel object and keeps the semaphore payload for other devices. the fence's
 * description is its flags and the adapter.
 */
HRESULT D12FenceShare(D12Fence *fence, const SECURITY_ATTRIBUTES *attributes, LPCWSTR name, HANDLE *out)
{
    D12Device *device = fence->child.device;
    HRESULT hr = S_OK;
    AcquireSRWLockExclusive(&fence->lock);
    if (!fence->share.handle) {
        MimeShareBlob blob = {};
        blob.magic = MIME_SHARE_MAGIC;
        blob.kind = MIME_SHARE_FENCE;
        blob.fence_flags = fence->flags;
        blob.adapter = device->adapter_luid;
        hr = MimeShareCreate(&fence->share, MIME_GFXSHARE_SYNC, &blob, sizeof(blob), 0, name, attributes);
        if (SUCCEEDED(hr) &&
            device->vk.vkMxShareExportSemaphore(device->vk.device, fence->semaphore, fence->share.id) != VK_SUCCESS) {
            MimeShareClose(&fence->share);
            hr = E_FAIL;
        } else if (SUCCEEDED(hr)) {
            /* other devices of this process open the fence without importing it. */
            device->shared.adapter->lpVtbl->PublishSemaphore(device->shared.adapter, device->shared.vk, fence->share.id,
                                                             (void *)fence->semaphore, &fence->entry);
        }
    } else if (name) {
        /* a second name does not make another object. */
        hr = DXGI_ERROR_NAME_ALREADY_EXISTS;
    }
    ReleaseSRWLockExclusive(&fence->lock);
    if (SUCCEEDED(hr))
        hr = MimeShareHandle(&fence->share, MIME_SHARED_READ | MIME_SHARED_WRITE, attributes, out);
    return hr;
}

HRESULT D12FenceOpen(D12Device *device, HANDLE handle, D12Fence **out)
{
    MimeShareBlob blob = {};
    MimeShare own;
    UINT size = 0;
    *out = nullptr;
    HRESULT hr = D12DeviceStatus(device, FALSE);
    if (FAILED(hr))
        return hr;
    hr = MimeShareOpen(handle, MIME_GFXSHARE_SYNC, &own, &blob, sizeof(blob), &size);
    if (FAILED(hr))
        return hr;
    if (size != sizeof(blob) || blob.magic != MIME_SHARE_MAGIC || blob.kind != MIME_SHARE_FENCE) {
        MimeShareClose(&own);
        return E_INVALIDARG;
    }
    D12Fence *fence = alloc_fence(device, 0, (D3D12_FENCE_FLAGS)(blob.fence_flags | D3D12_FENCE_FLAG_SHARED));
    if (!fence) {
        MimeShareClose(&own);
        return E_OUTOFMEMORY;
    }
    void *semaphore = nullptr;
    if (device->shared.adapter->lpVtbl->OpenSemaphore(device->shared.adapter, device->shared.vk, own.id, &semaphore,
                                                      &fence->entry) == S_OK) {
        /* made by a fence of this process: the devices share its semaphore. */
        fence->semaphore = (VkSemaphore)semaphore;
    } else {
        /* another process's fence: a local semaphore imports the payload, which never needs exporting again. */
        VkSemaphoreTypeCreateInfo type = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo info = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
        VkResult result = device->vk.vkCreateSemaphore(device->vk.device, &info, nullptr, &fence->semaphore);
        if (result == VK_SUCCESS) {
            result = device->vk.vkMxShareImportSemaphore(device->vk.device, fence->semaphore, own.id);
            if (result != VK_SUCCESS)
                device->vk.vkDestroySemaphore(device->vk.device, fence->semaphore, nullptr);
        }
        if (result != VK_SUCCESS) {
            hr = fence_error(device, result);
            MimeShareClose(&own);
            D12ChildRelease(&fence->child);
            HeapFree(GetProcessHeap(), 0, fence);
            return hr;
        }
    }
    /* Normal release balances either the local table entry or the imported semaphore. */
    fence->share = own;
    UINT64 value;
    hr = fence_value(fence, &value);
    if (FAILED(hr)) {
        fence->iface.lpVtbl->Release(&fence->iface);
        return hr;
    }
    fence->queued = value;
    *out = fence;
    return S_OK;
}
