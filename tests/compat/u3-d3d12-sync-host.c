/* The real queue and sparse binding paths submit to a recording Vulkan sink. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "d3d12_private.h"
#include <mime/mvk_wire.h>
#include <mime/u3-queue.inc>
#include "tiled.c"

static D12Device device;
static D12Queue q;
static SRWLOCK native_lock;
static PSRWLOCK locks[3];
static UINT held, submits, binds, waits, commands, signals;
static UINT64 signaled, sparse_wait;
static UINT sweeps;
static BOOL upload, reject;
static HRESULT status;

void AcquireSRWLockExclusive(PSRWLOCK lock)
{
    assert(held < RTL_NUMBER_OF(locks));
    if (held == 0)
        assert(lock == &device.submit_lock);
    if (held == 1)
        assert(lock == &native_lock);
    locks[held++] = lock;
}

void ReleaseSRWLockExclusive(PSRWLOCK lock) { assert(held && locks[--held] == lock); }
ULONGLONG GetTickCount64(void) { return 0; }
BOOL SleepConditionVariableSRW(PCONDITION_VARIABLE cv, PSRWLOCK lock, DWORD ms, ULONG flags) { abort(); }
void WakeAllConditionVariable(PCONDITION_VARIABLE cv) { abort(); }
HANDLE GetProcessHeap(void) { return (HANDLE)1; }
void *HeapAlloc(HANDLE h, DWORD f, SIZE_T n) { return calloc(1, n); }
BOOL HeapFree(HANDLE h, DWORD f, void *p) { free(p); return TRUE; }
HRESULT D12DeviceStatus(D12Device *d, BOOL drain) { return status; }
HRESULT D12DeviceFail(D12Device *d, HRESULT error) { return status = error; }
HRESULT D12VkError(VkResult result) { return E_FAIL; }
void D12Log(const char *fmt, ...) {}
void D12DescriptorsRejectUpload(D12Queue *queue) { abort(); }
void D12DescriptorsSweep(D12Device *d)
{
    assert(d == &device);
    sweeps++;
}
VkCommandBuffer D12DescriptorsUpload(D12Queue *queue, UINT64 serial)
{
    return upload ? (VkCommandBuffer)1 : VK_NULL_HANDLE;
}
VkCommandBuffer D12TakeInitCommands(D12Device *d, UINT64 *serial)
{
    *serial = d->init_serial;
    return VK_NULL_HANDLE;
}
void D12InitDone(D12Device *d) { abort(); }
BOOL D12TileAt(const D12Resource *r, UINT tile, D12TilePlace *place)
{
    *place = (D12TilePlace){.packed = TRUE};
    return TRUE;
}

static VkResult VKAPI_CALL on_submit(VkQueue queue, UINT count, const VkSubmitInfo2 *info, VkFence fence)
{
    assert(held == 2 && count == 1);
    submits++;
    waits = info->waitSemaphoreInfoCount;
    commands = info->commandBufferInfoCount;
    signals = info->signalSemaphoreInfoCount;
    if (waits == 10) {
        const VkSemaphoreSubmitInfo *w = info->pWaitSemaphoreInfos;
        assert(w[0].semaphore == device.init_timeline && w[0].value == device.init_serial);
        for (UINT i = 0; i < 8; i++)
            assert(w[i + 1].semaphore == (VkSemaphore)(uintptr_t)(10 + i) && w[i + 1].value == 1);
        assert(w[9].semaphore == q.timeline && w[9].value == q.bind_serial);
    }
    if (signals) {
        assert(info->pSignalSemaphoreInfos[0].semaphore == q.timeline);
        signaled = info->pSignalSemaphoreInfos[0].value;
    }
    return reject ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}

static VkResult VKAPI_CALL on_bind(VkQueue queue, UINT count, const VkBindSparseInfo *info, VkFence fence)
{
    const VkTimelineSemaphoreSubmitInfo *values = info->pNext;
    assert(held == 2 && count == 1 && !q.unsignaled_work);
    assert(info->waitSemaphoreCount == 1 && info->pWaitSemaphores[0] == q.timeline);
    assert(values->waitSemaphoreValueCount == 1 && values->signalSemaphoreValueCount == 1);
    sparse_wait = values->pWaitSemaphoreValues[0];
    assert(sparse_wait == signaled && values->pSignalSemaphoreValues[0] == signaled + 1);
    binds++;
    return VK_SUCCESS;
}

static void reset_queue(void)
{
    assert(!held);
    sweeps = submits = binds = waits = commands = signals = 0;
    signaled = sparse_wait = 0;
    status = S_OK;
    upload = reject = FALSE;
    device.init_serial = 0;
    q = (D12Queue){.child.device = &device, .queue_lock = &native_lock, .next_serial = 1, .timeline = (VkSemaphore)2};
}

static void execute(void)
{
    VkCommandBuffer cmd = (VkCommandBuffer)3;
    assert(queue_op(&q, OP_EXECUTE, nullptr, 0, &cmd, 1) == S_OK);
}

static void map_tile(void)
{
    D12Tile current = {}, to = {.tile = 7};
    D12Resource resource = {.buffer = (VkBuffer)1, .tiles = &current};
    UINT tile = 0;
    bind_tiles(&q, &resource, &tile, &to, 1);
    assert(!held && current.tile == (reject ? 0 : 7));
}

int main(void)
{
    device.submit_slot = MVK_D12_NO_SLOT;
    device.init_timeline = (VkSemaphore)1;
    device.vk.vkQueueSubmit2 = on_submit;
    device.vk.vkQueueBindSparse = on_bind;
    reset_queue();
    VkCommandBuffer present = (VkCommandBuffer)3;
    assert(D12QueueSubmit(&q, &present, 1, nullptr, 0, nullptr, 0) == 1);
    assert(sweeps == 1 && submits == 1 && commands == 1);
    for (UINT i = 0; i < 2; i++) {
        reset_queue();
        upload = i;
        execute();
        map_tile();
        assert(sweeps == 1 && submits == 1 && commands == 1 + i && signals == 1);
        assert(binds == 1 && sparse_wait == 1 && q.bind_serial == 2 && q.next_serial == 3);
    }

    reset_queue();
    execute();
    D12QueueOp *done = D12QueueLock(&q, FALSE);
    D12QueueUnlock(&q, done);
    assert(submits == 1 && !signals && q.unsignaled_work);
    map_tile();
    assert(sweeps == 1 && submits == 2 && !commands && signals == 1 && sparse_wait == 1);

    for (UINT fail = 0; fail < 2; fail++) {
        reset_queue();
        q.bind_serial = 1;
        q.next_serial = 2;
        device.init_serial = 5;
        for (UINT i = 0; i < 8; i++) {
            D12Fence f = {.queued = 1, .semaphore = (VkSemaphore)(uintptr_t)(10 + i)};
            assert(queue_op(&q, OP_WAIT, &f, 1, nullptr, 0) == S_OK);
        }
        execute();
        reject = fail;
        map_tile();
        assert(submits == 1 && waits == 10 && commands == 1);
        if (fail)
            assert(FAILED(status) && !binds && q.bind_serial == 1 && !q.seen_init_serial && q.next_serial == 2);
        else
            assert(binds == 1 && sparse_wait == 2 && q.bind_serial == 3 && q.seen_init_serial == 5);
    }
    puts("u3-d3d12-sync-host: PASS (sparse ordering, prior flush, ten waits, rejected submit)");
}
