/* system virtual address space: kernel stacks, driver images and other mappings outside the physmap. */
#include "../ntos.h"

typedef struct SYSVA_RANGE {
    struct SYSVA_RANGE *Next;
    ULONG_PTR Start;
    SIZE_T Pages;
} SYSVA_RANGE;

static SYSVA_RANGE *g_free_ranges;
static ULONG_PTR g_bump = MIME_KVA_SYSTEM;
static KSPIN_LOCK g_lock;

#define CACHED_STACK_SIZE (64 * 1024)
#define CACHED_STACK_RESERVE (4 * 1024 * 1024)
#define STACK_CACHE_MAX 6

typedef struct CACHED_STACK {
    PVOID Allocation;
    PVOID Limit;
    PVOID Top;
} CACHED_STACK;

static CACHED_STACK g_stack_cache[STACK_CACHE_MAX];
static ULONG g_stack_cache_count;

PVOID MmAllocateSystemVa(SIZE_T pages)
{
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
    SYSVA_RANGE **link = &g_free_ranges;
    for (SYSVA_RANGE *r = g_free_ranges; r; link = &r->Next, r = r->Next) {
        if (r->Pages >= pages) {
            ULONG_PTR va = r->Start;
            r->Start += pages * PAGE_SIZE;
            r->Pages -= pages;
            SYSVA_RANGE *empty = nullptr;
            if (r->Pages == 0) {
                *link = r->Next;
                empty = r;
            }
            KeReleaseSpinLock(&g_lock, irql);
            if (empty)
                ExFreePool(empty);
            return (PVOID)va;
        }
    }
    ULONG_PTR va = g_bump;
    if (va + pages * PAGE_SIZE > MIME_KVA_SYSTEM + MIME_KVA_SYSTEM_SIZE) {
        KeReleaseSpinLock(&g_lock, irql);
        return nullptr;
    }
    g_bump += pages * PAGE_SIZE;
    KeReleaseSpinLock(&g_lock, irql);
    return (PVOID)va;
}

void MmFreeSystemVa(PVOID va, SIZE_T pages)
{
    if (!pages)
        return;
    ULONG_PTR start = (ULONG_PTR)va;
    ULONG_PTR end = start + pages * PAGE_SIZE;
    SYSVA_RANGE *fresh = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*fresh), KI_TAG('M', 'm', 'S', 'v'));
    SYSVA_RANGE *free_a = nullptr, *free_b = nullptr;

    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
    SYSVA_RANGE *prev = nullptr, *cur = g_free_ranges;
    while (cur && cur->Start < start) {
        prev = cur;
        cur = cur->Next;
    }
    BOOLEAN merge_prev = prev && prev->Start + prev->Pages * PAGE_SIZE == start;
    BOOLEAN merge_next = cur && end == cur->Start;
    if (merge_prev && merge_next) {
        prev->Pages += pages + cur->Pages;
        prev->Next = cur->Next;
        free_a = cur;
        free_b = fresh;
    } else if (merge_prev) {
        prev->Pages += pages;
        free_a = fresh;
    } else if (merge_next) {
        cur->Start = start;
        cur->Pages += pages;
        free_a = fresh;
    } else if (fresh) {
        fresh->Start = start;
        fresh->Pages = pages;
        fresh->Next = cur;
        if (prev)
            prev->Next = fresh;
        else
            g_free_ranges = fresh;
    }
    /* reclaim the bump tail when the highest free range reaches g_bump. */
    SYSVA_RANGE **tail_link = &g_free_ranges;
    while (*tail_link && (*tail_link)->Next)
        tail_link = &(*tail_link)->Next;
    if (*tail_link && (*tail_link)->Start + (*tail_link)->Pages * PAGE_SIZE == g_bump) {
        SYSVA_RANGE *tail = *tail_link;
        g_bump = tail->Start;
        *tail_link = nullptr;
        if (!free_a)
            free_a = tail;
        else
            free_b = tail;
    }
    KeReleaseSpinLock(&g_lock, irql);
    if (free_a)
        ExFreePool(free_a);
    if (free_b)
        ExFreePool(free_b);
}

/* A PTE run cannot cross a leaf table. Retire physical pages only after invalidation. */
void MiUnmapSystemPages(PVOID base, SIZE_T pages, BOOLEAN release)
{
    ULONG_PTR va = (ULONG_PTR)base;
    ULONG64 old[64];
    while (pages) {
        SIZE_T n = 512 - ((va >> PAGE_SHIFT) & 511);
        if (n > pages)
            n = pages;
        if (release && n > RTL_NUMBER_OF(old))
            n = RTL_NUMBER_OF(old);
        ULONG64 *pte = MiWalk(MiKernelRoot(), va, FALSE, 3);
        if (pte) {
            MiClearPtes(pte, va, n, 0, release ? old : nullptr);
            if (release)
                for (SIZE_T i = 0; i < n; i++)
                    if (old[i] & MM_PTE_VALID)
                        MmFreePage(old[i] & MM_PTE_ADDR_MASK);
        }
        pages -= n;
        va += n << PAGE_SHIFT;
    }
}

static void unmap_kernel_stack_pages(PVOID allocation, PVOID limit, SIZE_T reserve)
{
    SIZE_T total = BYTES_TO_PAGES(reserve);
    PUCHAR end = (PUCHAR)allocation + (total + 1) * PAGE_SIZE;
    if ((PUCHAR)limit < end)
        MiUnmapSystemPages(limit, (SIZE_T)(end - (PUCHAR)limit) >> PAGE_SHIFT, TRUE);
    MmFreeSystemVa(allocation, total + 1);
}

PVOID MmMapPagesInSystem(const ULONG64 *pages, SIZE_T count, ULONG64 attrs)
{
    PUCHAR va = MmAllocateSystemVa(count);
    if (!va)
        return nullptr;
    for (SIZE_T i = 0; i < count; i++) {
        if (!MiMapPage(MiKernelRoot(), (ULONG_PTR)va + i * PAGE_SIZE, pages[i], attrs)) {
            MiUnmapSystemPages(va, i, FALSE);
            MmFreeSystemVa(va, count);
            return nullptr;
        }
    }
    return va;
}

/* with an unmapped guard page below it. the pages of the top of the reserved room are mapped, the rest when it grows. */
PVOID MmAllocateKernelStack(SIZE_T size, SIZE_T reserve, PVOID *limit, PVOID *top)
{
    if (size == CACHED_STACK_SIZE && reserve == CACHED_STACK_RESERVE) {
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
        if (g_stack_cache_count > 0) {
            CACHED_STACK s = g_stack_cache[--g_stack_cache_count];
            KeReleaseSpinLock(&g_lock, irql);
            if (limit)
                *limit = s.Limit;
            if (top)
                *top = s.Top;
            return s.Allocation;
        }
        KeReleaseSpinLock(&g_lock, irql);
    }
    SIZE_T pages = BYTES_TO_PAGES(size), total = BYTES_TO_PAGES(reserve);
    if (pages > total)
        total = pages;
    PUCHAR va = MmAllocateSystemVa(total + 1);
    if (!va)
        return nullptr;
    SIZE_T first = total - pages + 1;
    for (SIZE_T i = first; i <= total; i++) {
        ULONG64 pa = MmAllocatePage();
        if (!pa || !MiMapPage(MiKernelRoot(), (ULONG_PTR)va + i * PAGE_SIZE, pa, MM_KERNEL_RW)) {
            if (pa)
                MmFreePage(pa);
            MiUnmapSystemPages(va + first * PAGE_SIZE, i - first, TRUE);
            MmFreeSystemVa(va, total + 1);
            return nullptr;
        }
    }
    if (limit)
        *limit = va + first * PAGE_SIZE;
    if (top)
        *top = va + (total + 1) * PAGE_SIZE;
    return va;
}

/* maps more pages below the lowest one the thread has, up to the room that was reserved. */
BOOLEAN MmGrowKernelStack(PKTHREAD thread, SIZE_T bytes)
{
    PUCHAR floor = (PUCHAR)thread->StackAllocation + PAGE_SIZE, limit = thread->StackLimit;
    SIZE_T pages = BYTES_TO_PAGES(bytes), room = (SIZE_T)(limit - floor) / PAGE_SIZE;
    if (pages > room)
        pages = room;
    if (!pages)
        return FALSE;
    for (SIZE_T i = 1; i <= pages; i++) {
        ULONG64 pa = MmAllocatePage();
        if (!pa || !MiMapPage(MiKernelRoot(), (ULONG_PTR)limit - i * PAGE_SIZE, pa, MM_KERNEL_RW)) {
            if (pa)
                MmFreePage(pa);
            MiUnmapSystemPages(limit - (i - 1) * PAGE_SIZE, i - 1, TRUE);
            return FALSE;
        }
    }
    thread->StackLimit = limit - pages * PAGE_SIZE;
    return TRUE;
}

void MmFreeKernelStack(PVOID allocation, PVOID limit, SIZE_T reserve)
{
    SIZE_T total = BYTES_TO_PAGES(reserve);
    PUCHAR top = (PUCHAR)allocation + (total + 1) * PAGE_SIZE;
    if (reserve == CACHED_STACK_RESERVE && (SIZE_T)(top - (PUCHAR)limit) == CACHED_STACK_SIZE) {
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
        if (g_stack_cache_count < STACK_CACHE_MAX) {
            g_stack_cache[g_stack_cache_count++] = (CACHED_STACK){allocation, limit, top};
            KeReleaseSpinLock(&g_lock, irql);
            return;
        }
        KeReleaseSpinLock(&g_lock, irql);
    }
    unmap_kernel_stack_pages(allocation, limit, reserve);
}

void MmDrainKernelStackCache(void)
{
    CACHED_STACK local[STACK_CACHE_MAX];
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
    ULONG count = g_stack_cache_count;
    for (ULONG i = 0; i < count; i++)
        local[i] = g_stack_cache[i];
    g_stack_cache_count = 0;
    KeReleaseSpinLock(&g_lock, irql);
    for (ULONG i = 0; i < count; i++)
        unmap_kernel_stack_pages(local[i].Allocation, local[i].Limit, CACHED_STACK_RESERVE);
}
