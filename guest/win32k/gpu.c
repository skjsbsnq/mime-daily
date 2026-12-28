/*
 * gpu channels, see mime/gpu.h. a process that renders through the gpu gets one block of physically contiguous
 * memory, mapped in the process and handed to the host, which runs the commands written there on metal. the
 * process can add heap blocks for buffers and textures. nothing here takes part in rendering: waiting and kicking
 * are the only per frame calls, and only when the host or the gpu is behind.
 */
#include "win32k.h"

#include <mime/gpu.h>

NTKERNELAPI PVOID NTAPI PsGetProcessWow64Process(PEPROCESS process);

typedef struct GPU_BLOCK {
    PVOID Kernel;
    ULONG64 Pa;
    SIZE_T Size;
    PVOID Section;
    PVOID User;
    struct GPU_BLOCK *Next;
    W32PROCESS *Owner;
} GPU_BLOCK;

/* Protected by USER. A failed unmap must keep its backing until address-space teardown. */
static GPU_BLOCK *g_deferred_blocks;

typedef struct W32GPU {
    ULONG Channel;
    ULONG BlockCount;
    MimeGpuHeader *Header;
    GPU_BLOCK *Blocks[MIME_GPU_MAX_BLOCKS];
} W32GPU;

static void free_block(GPU_BLOCK *b)
{
    if (b->Section)
        ObDereferenceObject(b->Section);
    if (b->Kernel)
        MmFreeContiguousPages(b->Kernel, b->Size);
    W32Free(b);
}

static void rollback_block(W32PROCESS *p, GPU_BLOCK *b)
{
    if (!b)
        return;
    if (b->User && !NT_SUCCESS(ZwUnmapViewOfSection(NtCurrentProcess(), b->User))) {
        b->Owner = p;
        b->Next = g_deferred_blocks;
        g_deferred_blocks = b;
        return;
    }
    free_block(b);
}

/*
 * aligned to its power of two size, so to the host's 16K pages too. made before the user lock is taken, and cleared
 * without the kernel lock, as the blocks of vulkan.c.
 */
static NTSTATUS alloc_block(GPU_BLOCK **out, SIZE_T size)
{
    GPU_BLOCK *b = *out = W32Alloc(sizeof(*b));
    if (!b)
        return STATUS_NO_MEMORY;
    b->Size = size;
    b->Kernel = MmAllocateContiguousPagesUnlocked(size);
    if (!b->Kernel)
        return STATUS_NO_MEMORY;
    b->Pa = (ULONG64)MmGetPhysicalAddress(b->Kernel).QuadPart;
    NTSTATUS status = MmCreatePhysicalSection(b->Pa, size, &b->Section);
    if (NT_SUCCESS(status))
        status = MmMapSharedSectionUser(b->Section, PsGetCurrentProcess(), &b->User, TRUE);
    return status;
}

static W32GPU *process_gpu(void)
{
    W32PROCESS *p = PsGetProcessWin32Process(PsGetCurrentProcess());
    return p ? p->Gpu : nullptr;
}

static NTSTATUS copy_user_ptr(PVOID *dst, PVOID value)
{
    if (PsGetProcessWow64Process(PsGetCurrentProcess())) {
        ULONG v32 = (ULONG)(ULONG_PTR)value;
        return MimeCopyToUser(dst, &v32, sizeof(v32));
    }
    return MimeCopyToUser(dst, &value, sizeof(value));
}

NTSTATUS NTAPI NtGdiMimeGpuOpen(PVOID *base, PULONG size)
{
    NTSTATUS status = STATUS_SUCCESS;
    UserEnter();
    W32PROCESS *p = W32GetProcess();
    W32GPU *g = p ? p->Gpu : nullptr, *made = nullptr;
    if (p && !g) {
        UserLeave();
        made = W32Alloc(sizeof(W32GPU));
        NTSTATUS allocated = made ? alloc_block(&made->Blocks[0], MIME_GPU_CHANNEL_SIZE) : STATUS_NO_MEMORY;
        UserEnter();
        g = p->Gpu;
        /* another thread of the process opened the channel meanwhile. */
        if (g || !NT_SUCCESS(allocated)) {
            if (made) {
                rollback_block(p, made->Blocks[0]);
                W32Free(made);
            }
            made = nullptr;
            if (!g)
                status = allocated;
        } else {
            g = made;
        }
    } else if (!p) {
        status = STATUS_NO_MEMORY;
    }
    if (made) {
        ULONG64 channel = 0;
        if (HalMimeHypercall(MIME_HC_GPU_OPEN, g->Blocks[0]->Pa, MIME_GPU_CHANNEL_SIZE, 0, 0, 0, 0, &channel) !=
            MIME_HC_STATUS_OK)
            status = STATUS_DEVICE_NOT_READY;
        if (NT_SUCCESS(status)) {
            g->Channel = (ULONG)channel;
            g->BlockCount = 1;
            g->Header = g->Blocks[0]->Kernel;
            /* the kick reads it without any lock, see GpuFastKick. */
            __atomic_store_n(&p->Gpu, g, __ATOMIC_RELEASE);
            /* what an OpenGL program presents reaches the host as an image too, which captures read back. */
            __atomic_add_fetch(&VkProcessCount, 1, __ATOMIC_RELAXED);
        } else {
            rollback_block(p, g->Blocks[0]);
            W32Free(g);
            g = nullptr;
        }
    }
    PVOID user = g ? g->Blocks[0]->User : nullptr;
    UserLeave();
    if (!NT_SUCCESS(status))
        return status;
    ULONG bytes = MIME_GPU_CHANNEL_SIZE;
    if (!NT_SUCCESS(copy_user_ptr(base, user)) || !NT_SUCCESS(MimeCopyToUser(size, &bytes, sizeof(bytes))))
        return STATUS_ACCESS_VIOLATION;
    return STATUS_SUCCESS;
}

/* size is a power of two from 64K to MIME_GPU_MAX_BLOCK_SIZE. */
NTSTATUS NTAPI NtGdiMimeGpuAddBlock(ULONG size, PVOID *base, PULONG index)
{
    if (size < 0x10000 || size > MIME_GPU_MAX_BLOCK_SIZE || (size & (size - 1)))
        return STATUS_INVALID_PARAMETER;
    W32PROCESS *p = PsGetProcessWin32Process(PsGetCurrentProcess());
    if (!p || !__atomic_load_n(&p->Gpu, __ATOMIC_ACQUIRE))
        return STATUS_INVALID_DEVICE_STATE;
    GPU_BLOCK *block;
    NTSTATUS status = alloc_block(&block, size);
    UserEnter();
    W32GPU *g = p->Gpu;
    ULONG i = g ? g->BlockCount : 0;
    if (NT_SUCCESS(status) && (!g || i >= MIME_GPU_MAX_BLOCKS))
        status = g ? STATUS_INSUFFICIENT_RESOURCES : STATUS_INVALID_DEVICE_STATE;
    if (NT_SUCCESS(status) &&
        HalMimeHypercall(MIME_HC_GPU_BLOCK, g->Channel, i, block->Pa, size, 0, 0, nullptr) != MIME_HC_STATUS_OK)
        status = STATUS_INSUFFICIENT_RESOURCES;
    PVOID user = nullptr;
    if (NT_SUCCESS(status)) {
        user = block->User;
        g->Blocks[g->BlockCount++] = block;
    } else {
        rollback_block(p, block);
    }
    UserLeave();
    if (!NT_SUCCESS(status))
        return status;
    if (!NT_SUCCESS(copy_user_ptr(base, user)) || !NT_SUCCESS(MimeCopyToUser(index, &i, sizeof(i))))
        return STATUS_ACCESS_VIOLATION;
    return STATUS_SUCCESS;
}

/* like VkFastKick, before any lock. */
BOOLEAN GpuFastKick(ULONG64 *result)
{
    W32PROCESS *p = PsGetProcessWin32Process(PsGetCurrentProcess());
    W32GPU *g = p ? __atomic_load_n(&p->Gpu, __ATOMIC_ACQUIRE) : nullptr;
    if (!g)
        return FALSE;
    HalMimeHypercall(MIME_HC_GPU_KICK, g->Channel, 0, 0, 0, 0, 0, nullptr);
    *result = STATUS_SUCCESS;
    return TRUE;
}

NTSTATUS NTAPI NtGdiMimeGpuKick(void)
{
    W32GPU *g = process_gpu();
    if (!g)
        return STATUS_INVALID_DEVICE_STATE;
    /* the host only wakes its thread for the channel, which needs nothing the kernel lock guards. */
    HalMimeHypercallUnlocked(MIME_HC_GPU_KICK, g->Channel, 0, 0, 0, 0, 0, nullptr);
    return STATUS_SUCCESS;
}

/*
 * Waits up to deadline for the GPU event (or the local registration event used by the D3D12 waiter path).
 * The first four sleeps are short so a reply arriving during the spin is not missed; later waits back off.
 * The kernel-mode wait is rounded to the process clock tick by the scheduler.
 */
NTSTATUS GpuWaitEvent(PKEVENT event, PKEVENT interrupt, ULONG64 deadline, ULONG *sleeps)
{
    ULONG64 now = W32InterruptTime();
    if (now >= deadline)
        return STATUS_TIMEOUT;
    ULONG64 delay = *sleeps < 4 ? 5000 : 100000;
    if (delay > deadline - now)
        delay = deadline - now;
    if (PsIsThreadTerminating(PsGetCurrentThread()))
        return STATUS_THREAD_IS_TERMINATING;
    LARGE_INTEGER t = {.QuadPart = -(LONGLONG)delay};
    NTSTATUS s;
    if (interrupt) {
        PVOID objects[] = {event, interrupt};
        s = KeWaitForMultipleObjects(2, objects, WaitAny, Executive, KernelMode, FALSE, &t, nullptr);
        if (s == STATUS_WAIT_0 + 1)
            return STATUS_ALERTED;
    } else {
        s = KeWaitForSingleObject(event, Executive, KernelMode, FALSE, &t);
    }
    if (s == STATUS_TIMEOUT) {
        (*sleeps)++;
        return STATUS_SUCCESS;
    }
    return s;
}

/*
 * the host raises its interrupt when done_fence passes wait_fence. timeout_100ns is in 100 ns units; the legacy
 * 0xFFFFFFFF value means no deadline.
 */
NTSTATUS NTAPI NtGdiMimeGpuWait(ULONG64 fence, ULONG timeout_100ns)
{
    W32GPU *g = process_gpu();
    if (!g)
        return STATUS_INVALID_DEVICE_STATE;
    MimeGpuHeader *h = g->Header;
    PKEVENT event = HalMimeGetGpuEvent();
    ULONG64 deadline = timeout_100ns == 0xFFFFFFFF ? UINT64_MAX : W32InterruptTime() + timeout_100ns;
    ULONG sleeps = 0;
    NTSTATUS status = STATUS_SUCCESS;
    while (__atomic_load_n(&h->done_fence, __ATOMIC_ACQUIRE) < fence) {
        if (h->lost) {
            status = STATUS_DEVICE_REMOVED;
            break;
        }
        KeClearEvent(event);
        __atomic_store_n(&h->wait_fence, fence, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&h->done_fence, __ATOMIC_SEQ_CST) >= fence)
            break;
        status = GpuWaitEvent(event, nullptr, deadline, &sleeps);
        if (status != STATUS_SUCCESS)
            break;
    }
    ULONG64 expected = fence;
    __atomic_compare_exchange_n(&h->wait_fence, &expected, 0, FALSE, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return status;
}

/* the host window and the part of its surface the dc's window covers, nothing while hidden. */
BOOL NTAPI NtGdiMimeGpuGetSurface(HDC hdc, MIME_GPU_SURFACE *user_surface)
{
    MIME_GPU_SURFACE s = {};
    MIME_PRESENT_LAYER layer = {};
    UserEnter();
    DC *dc = DcLookup(hdc);
    WND *w = dc ? dc->Window : nullptr;
    if (w) {
        s.Window = WndHandle(w);
        s.Width = (ULONG)(w->ClientRect.right - w->ClientRect.left);
        s.Height = (ULONG)(w->ClientRect.bottom - w->ClientRect.top);
        w->Flags |= WNDF_PRESENTS;
        if (WndIsFullscreen(w))
            s.Flags |= MIME_GPU_SURFACE_FULLSCREEN;
        ScreenLayer(w, &layer);
        s.Stamp = ScreenLayerStamp;
        /* a window that is hidden has no host window to draw in. */
        if (layer.Window && WndIsVisible(w) && !(WndTopLevel(w)->Style & WS_MINIMIZE)) {
            s.HostWindow = layer.Window;
            s.X = layer.Client.left;
            s.Y = layer.Client.top;
            s.Order = layer.Order;
            s.Visible = layer.Visible;
        }
    }
    UserLeave();
    if (!w) {
        W32SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    return NT_SUCCESS(MimeCopyToUser(user_surface, &s, sizeof(s)));
}

/* the host is done with the memory once the close returns. */
void GpuFreeProcess(W32PROCESS *p)
{
    /* The process views are gone, including those from unsuccessful opens. */
    GPU_BLOCK **link = &g_deferred_blocks;
    while (*link) {
        GPU_BLOCK *b = *link;
        if (b->Owner != p) {
            link = &b->Next;
            continue;
        }
        *link = b->Next;
        free_block(b);
    }
    W32GPU *g = p->Gpu;
    if (!g)
        return;
    HalMimeHypercallUnlocked(MIME_HC_GPU_CLOSE, g->Channel, 0, 0, 0, 0, 0, nullptr);
    for (ULONG i = 0; i < g->BlockCount; i++)
        free_block(g->Blocks[i]);
    p->Gpu = nullptr;
    __atomic_sub_fetch(&VkProcessCount, 1, __ATOMIC_RELAXED);
    W32Free(g);
}
