/*
 * kernel pool. small allocations come from per size class slabs in physmap pages. allocations above
 * 2 KiB are whole page aligned pages, like on Windows, with their size kept in the pfn.
 */
#include "../ntos.h"

#define POOL_MAGIC 0x504Du
#define POOL_LARGE_MARK 0x4C415247u /* stored in MMPFN.ShareCount of the first page. */

typedef struct POOL_HEADER {
    ULONG Tag;
    USHORT Class;
    USHORT Magic;
    ULONG64 Size;
} POOL_HEADER;
MIME_STATIC_ASSERT(sizeof(POOL_HEADER) == 16, "pool header");

typedef struct POOL_FREE {
    struct POOL_FREE *Next;
} POOL_FREE;

typedef struct DECLSPEC_ALIGN(64) POOL_CLASS {
    volatile LONG Lock;
    POOL_FREE *Free;
} POOL_CLASS;

static constexpr ULONG g_class_size[] = {32, 48, 64, 96, 128, 192, 256, 384, 512, 768, 1024, 1536, 2064};
#define POOL_CLASSES (sizeof(g_class_size) / sizeof(g_class_size[0]))
/* real locks, one cache line per size class: a service without the kernel lock frees and allocates too. */
static POOL_CLASS g_classes[POOL_CLASSES];
static struct DECLSPEC_ALIGN(64) {
    volatile LONG64 Bytes;
} g_pool_cpu[MAXIMUM_PROCESSORS];

static inline void pool_add_bytes(LONG64 delta)
{
    ULONG cpu = KeGetCurrentProcessorNumber();
    if (cpu >= MAXIMUM_PROCESSORS)
        cpu = 0;
    __atomic_add_fetch(&g_pool_cpu[cpu].Bytes, delta, __ATOMIC_RELAXED);
}

static int class_for(SIZE_T total)
{
    for (int i = 0; i < (int)POOL_CLASSES; i++)
        if (total <= g_class_size[i])
            return i;
    return -1;
}

/* the pages come without the class lock held, which the page allocator never sees taken. */
static BOOLEAN refill(int cls)
{
    SIZE_T pages = g_class_size[cls] > 512 ? 4 : 1;
    ULONG64 pa = MmAllocateContiguous(pages);
    if (!pa)
        return FALSE;
    for (SIZE_T i = 0; i < pages; i++) {
        PMMPFN p = MiGetPfn(pa + i * PAGE_SIZE);
        if (p)
            p->Flags |= MM_PFN_POOL;
    }
    PUCHAR base = HalPhysmap(pa);
    SIZE_T count = (pages * PAGE_SIZE) / g_class_size[cls];
    POOL_FREE *first = nullptr, *last = (POOL_FREE *)base;
    for (SIZE_T i = 0; i < count; i++) {
        POOL_FREE *f = (POOL_FREE *)(base + i * g_class_size[cls]);
        f->Next = first;
        first = f;
    }
    ULONG64 state = KiAcquireRawLock(&g_classes[cls].Lock);
    last->Next = g_classes[cls].Free;
    g_classes[cls].Free = first;
    KiReleaseRawLock(&g_classes[cls].Lock, state);
    return TRUE;
}

/* above any real address space, and low enough that adding a header size cannot wrap. */
#define POOL_MAX_REQUEST (1ull << 46)

[[clang::noinline, noreturn]] __attribute__((cold)) static void bad_large_free(PVOID p, PVOID caller)
{
    KiLogPrintf("pool: free of %p, a page aligned address that is not a large block, called from %p", p, caller);
    KeBugCheckEx(0x000000C2, 7, (ULONG_PTR)p, (ULONG_PTR)caller, 0); /* BAD_POOL_CALLER, with the caller. */
    __builtin_unreachable();
}

[[clang::noinline, noreturn]] __attribute__((cold)) static void bad_header(PVOID p, const POOL_HEADER *h, PVOID caller)
{
    KiLogPrintf("pool: free of %p with a damaged header, tag %08x, class %u, magic %04x, size %llu, called from %p", p,
                h->Tag, h->Class, h->Magic, h->Size, caller);
    KeBugCheckEx(0x00000019, 0x20, (ULONG_PTR)p, h->Magic, h->Class); /* BAD_POOL_HEADER. */
    __builtin_unreachable();
}

/* inline, so that the return address of the verifying pool is that of the caller of the exported function. */
[[clang::always_inline]] static inline PVOID pool_alloc(SIZE_T size, ULONG tag, BOOLEAN zero)
{
    if (size > POOL_MAX_REQUEST)
        return nullptr;
    if (__builtin_expect(MmVerifyPool, 0)) {
        PVOID special = MiSpecialPoolAllocate(size, tag, zero, __builtin_return_address(0));
        if (special)
            return special;
    }
    if (size == 0)
        size = 1;
    SIZE_T total = size + sizeof(POOL_HEADER);
    int cls = class_for(total);
    if (cls < 0) {
        SIZE_T pages = BYTES_TO_PAGES(size);
        ULONG64 pa = MmAllocateContiguous(pages);
        if (!pa)
            return nullptr;
        PMMPFN p = MiGetPfn(pa);
        p->ShareCount = POOL_LARGE_MARK;
        p->Order = 0;
        p->Flags |= MM_PFN_POOL;
        /* the pfn list entry holds the page count and the tag. */
        p->ListEntry.Flink = (PLIST_ENTRY)(ULONG_PTR)pages;
        p->ListEntry.Blink = (PLIST_ENTRY)(ULONG_PTR)tag;
        pool_add_bytes((LONG64)(pages * PAGE_SIZE));
        return HalPhysmap(pa);
    }
    POOL_FREE *f;
    for (;;) {
        ULONG64 state = KiAcquireRawLock(&g_classes[cls].Lock);
        f = g_classes[cls].Free;
        if (f)
            g_classes[cls].Free = f->Next;
        KiReleaseRawLock(&g_classes[cls].Lock, state);
        if (f)
            break;
        if (!refill(cls))
            return nullptr;
    }
    pool_add_bytes((LONG64)g_class_size[cls]);
    POOL_HEADER *h = (POOL_HEADER *)f;
    h->Tag = tag;
    h->Class = (USHORT)cls;
    h->Magic = POOL_MAGIC;
    h->Size = size;
    PVOID body = h + 1;
    if (zero)
        memset(body, 0, size);
    return body;
}

[[clang::always_inline]] static inline void pool_free(PVOID p, ULONG tag)
{
    if (!p)
        return;
    if (__builtin_expect(MmVerifyPool, 0) && MiSpecialPoolContains(p)) {
        MiSpecialPoolFree(p, tag, __builtin_return_address(0));
        return;
    }
    if (((ULONG_PTR)p & (PAGE_SIZE - 1)) == 0) {
        ULONG64 pa = HalPhysicalOf(p);
        PMMPFN pfn = MiGetPfn(pa);
        if (!pfn || pfn->ShareCount != POOL_LARGE_MARK)
            bad_large_free(p, __builtin_return_address(0));
        SIZE_T pages = (SIZE_T)(ULONG_PTR)pfn->ListEntry.Flink;
        pfn->ShareCount = 0;
        pool_add_bytes(-(LONG64)(pages * PAGE_SIZE));
        MmFreeContiguous(pa, pages);
        return;
    }
    POOL_HEADER *h = (POOL_HEADER *)p - 1;
    if (h->Magic != POOL_MAGIC || h->Class >= POOL_CLASSES)
        bad_header(p, h, __builtin_return_address(0));
    int cls = h->Class;
    h->Magic = 0;
    POOL_FREE *f = (POOL_FREE *)h;
    ULONG64 state = KiAcquireRawLock(&g_classes[cls].Lock);
    f->Next = g_classes[cls].Free;
    g_classes[cls].Free = f;
    KiReleaseRawLock(&g_classes[cls].Lock, state);
    pool_add_bytes(-(LONG64)g_class_size[cls]);
}

PVOID NTAPI ExAllocatePool2(POOL_FLAGS flags, SIZE_T size, ULONG tag)
{
    PVOID p = pool_alloc(size, tag, !(flags & POOL_FLAG_UNINITIALIZED));
    if (!p && (flags & POOL_FLAG_RAISE_ON_FAILURE))
        KeBugCheckEx(0x00000041, size, 0, 0, 0); /* MUST_SUCCEED_POOL_EMPTY. */
    return p;
}

PVOID NTAPI ExAllocatePoolWithTag(POOL_TYPE type, SIZE_T size, ULONG tag)
{
    return pool_alloc(size, tag, FALSE);
}

PVOID NTAPI ExAllocatePool(POOL_TYPE type, SIZE_T size)
{
    return pool_alloc(size, KI_TAG('N', 'o', 'n', 'e'), FALSE);
}

PVOID NTAPI ExAllocatePoolZero(POOL_TYPE type, SIZE_T size, ULONG tag)
{
    return pool_alloc(size, tag, TRUE);
}

void NTAPI ExFreePoolWithTag(PVOID p, ULONG tag)
{
    pool_free(p, tag);
}

void NTAPI ExFreePool(PVOID p)
{
    pool_free(p, 0);
}

SIZE_T ExQueryPoolUsage(void)
{
    LONG64 sum = 0;
    ULONG n = KeNumberProcessors ? KeNumberProcessors : 1;
    if (n > MAXIMUM_PROCESSORS)
        n = MAXIMUM_PROCESSORS;
    for (ULONG i = 0; i < n; i++)
        sum += __atomic_load_n(&g_pool_cpu[i].Bytes, __ATOMIC_RELAXED);
    return sum > 0 ? (SIZE_T)sum : 0;
}

/* The caller owns the allocation while reading its capacity. The pool
 * records large allocations only on their first physical page. */
SIZE_T MiLargePoolCapacity(PVOID buffer)
{
    if (MmVerifyPool && MiSpecialPoolContains(buffer))
        return MiSpecialPoolCapacity(buffer);
    ULONG_PTR address = (ULONG_PTR)buffer;
    if (address < MIME_KVA_PHYSMAP || BYTE_OFFSET(address))
        return 0;
    PMMPFN pfn = MiGetPfn(address - MIME_KVA_PHYSMAP);
    if (!pfn || !(pfn->Flags & MM_PFN_POOL) || pfn->ShareCount != POOL_LARGE_MARK)
        return 0;
    return (SIZE_T)(ULONG_PTR)pfn->ListEntry.Flink * PAGE_SIZE;
}

PVOID MimeRtlAllocate(SIZE_T size)
{
    return pool_alloc(size, KI_TAG('R', 't', 'l', ' '), TRUE);
}

void MimeRtlFree(PVOID p)
{
    pool_free(p, 0);
}

void ExInitializePool(void)
{
}
