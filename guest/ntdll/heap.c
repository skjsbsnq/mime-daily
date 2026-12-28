/*
 * process heaps.
 *
 * small and medium blocks live in segments carved with boundary tags, so
 * neighbours coalesce on free. free blocks sit in segregated bins: exact
 * 16 byte classes up to 1 KiB, then power of two classes. requests above
 * the segment threshold get their own virtual allocation.
 */
#include "ntdll_private.h"

#define HEAP_SIGNATURE 0x50414548u /* "HEAP" */
#define HEAP_GRANULE 16
#define HEAP_SEGMENT_SIZE (1u << 20)
#define HEAP_LARGE_THRESHOLD (HEAP_SEGMENT_SIZE / 2)
#define HEAP_MAX_ALLOCATION (sizeof(SIZE_T) == 4 ? 0x7FFFFFFFull : 1ull << 46)
#define HEAP_SMALL_BINS 64 /* 16 .. 1024 bytes */
#define HEAP_BINS (HEAP_SMALL_BINS + 24)

#define BLOCK_BUSY 0x01
#define BLOCK_LAST 0x02     /* last block of its segment */
#define BLOCK_LARGE 0x04    /* standalone virtual allocation */
#define BLOCK_DEFERRED 0x08 /* freed small block held off bins so payload stays intact */
#define BLOCK_MAGIC 0xB10Cu

/*
 * Hold recently freed small blocks in a per-arena FIFO ring before linking
 * them into bins or coalescing. Windows' LFH tracks free slots out-of-band
 * without modifying payload bytes and avoids immediate LIFO reuse; keeping
 * small freed payloads untouched prevents crashes in applications (such as
 * EU4's 32-byte list node traversal) that read next-pointers immediately
 * after freeing a node.
 */
#define HEAP_DEFER_SLOTS 128
#define HEAP_DEFER_MAX_GRANULES 17 /* header + up to 256 byte payload */

/* every block starts with this 16 byte header; sizes count granules. */
typedef struct HEAP_BLOCK {
    ULONG PrevSize;  /* granules of the previous block in the segment, 0 for the first */
    ULONG Size;      /* granules of this block, header included */
    USHORT Unused;   /* bytes past the requested size, for RtlSizeHeap */
    UCHAR Flags;
    UCHAR Arena;
    USHORT Magic;
    USHORT Pad2;
} HEAP_BLOCK;
MIME_STATIC_ASSERT(sizeof(HEAP_BLOCK) == HEAP_GRANULE, "HEAP_BLOCK");

/*
 * free blocks link through the last bytes of their payload, where the used part of a block is the least likely to end.
 * a program that reads a block it freed, which Windows' heap lets it do for a small block, then finds what it wrote
 * in the first bytes: the std::map node that its own callback erased, read to find the next one, is such a read.
 */
typedef struct HEAP_FREE_LINKS {
    struct HEAP_BLOCK *Next;
    struct HEAP_BLOCK *Prev;
} HEAP_FREE_LINKS;

typedef struct DECLSPEC_ALIGN(16) HEAP_SEGMENT {
    LIST_ENTRY Links;
    SIZE_T Size;
#define SEGMENT_SEPARATE 0x1u
#define SEGMENT_SPARE    0x2u
#define HEAP_SPARE_SEGMENTS_MAX 1

    ULONG Separate; /* SEGMENT_SEPARATE | SEGMENT_SPARE */
    ULONG Pad;
} HEAP_SEGMENT;
MIME_STATIC_ASSERT(sizeof(HEAP_SEGMENT) % HEAP_GRANULE == 0, "HEAP_SEGMENT");

/* large allocations: this header, then a block header with BLOCK_LARGE. */
typedef struct HEAP_LARGE {
    LIST_ENTRY Links;
    SIZE_T Reserved;
    SIZE_T Requested;
} HEAP_LARGE;
MIME_STATIC_ASSERT(sizeof(HEAP_LARGE) % HEAP_GRANULE == 0, "HEAP_LARGE");

typedef struct DECLSPEC_ALIGN(64) HEAP {
    ULONG Signature;
    ULONG Flags;
    RTL_CRITICAL_SECTION Lock;
    LIST_ENTRY Segments;
    LIST_ENTRY LargeBlocks;
    HEAP_BLOCK *Bins[HEAP_BINS];
    ULONG64 BinMask[(HEAP_BINS + 63) / 64];
    BOOLEAN Growable;
    BOOLEAN External; /* memory supplied by the caller */
    SIZE_T TotalSegments;
    struct HEAP *Parent;
    struct HEAP *Additional;
    RTL_CRITICAL_SECTION RegionLock;
    UCHAR ArenaIndex;
    BOOLEAN TriedArenas;
    BOOLEAN AllowArenas;
    HEAP_BLOCK *DeferRing[HEAP_DEFER_SLOTS];
    ULONG DeferHead;
    ULONG EmptySeparateCount;
    volatile LONG SpareSegments;
} HEAP, *PHEAP;

/* Enabled by default so multi-threaded processes avoid single-lock heap contention;
 * extra arenas are still created lazily on first actual lock contention. */
static BOOLEAN g_allow_arenas = TRUE;
static PHEAP g_heaps[64];
static ULONG g_heap_count;
static RTL_CRITICAL_SECTION g_heap_list_lock = {nullptr, -1, 0, nullptr, nullptr, 0};

static ULONG bin_index(ULONG granules)
{
    if (granules <= HEAP_SMALL_BINS)
        return granules - 1;
    ULONG bin = HEAP_SMALL_BINS + (31 - (ULONG)__builtin_clz(granules)) - 6;
    return bin < HEAP_BINS ? bin : HEAP_BINS - 1;
}

static HEAP_BLOCK *next_block(HEAP_BLOCK *b)
{
    return (b->Flags & BLOCK_LAST) ? nullptr : (HEAP_BLOCK *)((PUCHAR)b + (SIZE_T)b->Size * HEAP_GRANULE);
}

static HEAP_BLOCK *prev_block(HEAP_BLOCK *b)
{
    return b->PrevSize ? (HEAP_BLOCK *)((PUCHAR)b - (SIZE_T)b->PrevSize * HEAP_GRANULE) : nullptr;
}

/* the links follow the size of the block, so a block leaves its bin before its size changes. */
static HEAP_FREE_LINKS *free_links(HEAP_BLOCK *b)
{
    return (HEAP_FREE_LINKS *)((PUCHAR)b + (SIZE_T)b->Size * HEAP_GRANULE - sizeof(HEAP_FREE_LINKS));
}

static void insert_free(PHEAP heap, HEAP_BLOCK *b)
{
    ULONG bin = bin_index(b->Size);
    b->Flags &= (UCHAR)~BLOCK_BUSY;
    HEAP_FREE_LINKS *links = free_links(b);
    links->Prev = nullptr;
    links->Next = heap->Bins[bin];
    if (links->Next)
        free_links(links->Next)->Prev = b;
    heap->Bins[bin] = b;
    heap->BinMask[bin / 64] |= 1ull << (bin % 64);
}

static void remove_free(PHEAP heap, HEAP_BLOCK *b)
{
    ULONG bin = bin_index(b->Size);
    HEAP_FREE_LINKS *links = free_links(b);
    if (links->Prev)
        free_links(links->Prev)->Next = links->Next;
    else
        heap->Bins[bin] = links->Next;
    if (links->Next)
        free_links(links->Next)->Prev = links->Prev;
    if (!heap->Bins[bin])
        heap->BinMask[bin / 64] &= ~(1ull << (bin % 64));
}

static void set_size(HEAP_BLOCK *b, ULONG granules)
{
    b->Size = granules;
    HEAP_BLOCK *n = next_block(b);
    if (n)
        n->PrevSize = granules;
}

static void lock_heap(PHEAP heap, ULONG flags)
{
    if (!((heap->Flags | flags) & HEAP_NO_SERIALIZE))
        RtlEnterCriticalSection(&heap->Lock);
}

static void unlock_heap(PHEAP heap, ULONG flags)
{
    if (!((heap->Flags | flags) & HEAP_NO_SERIALIZE))
        RtlLeaveCriticalSection(&heap->Lock);
}

/* Keep one public heap and one walk order. Only bins and their segment
 * boundary tags are private to an arena. RegionLock protects the shared
 * lists while a grow or a large allocation holds an individual arena. */
#define HEAP_ARENAS 16

static PHEAP region_owner(PHEAP arena)
{
    return arena->Parent ? arena->Parent : arena;
}

static void lock_regions(PHEAP root)
{
    if (__atomic_load_n(&root->Additional, __ATOMIC_ACQUIRE))
        RtlEnterCriticalSection(&root->RegionLock);
}

static void unlock_regions(PHEAP root)
{
    if (__atomic_load_n(&root->Additional, __ATOMIC_RELAXED))
        RtlLeaveCriticalSection(&root->RegionLock);
}

/* Called with the primary lock held. Heaps with no actual contention
 * allocate no additional bins or segments. Allocation failure keeps the
 * original arena usable. */
static void create_arenas(PHEAP root)
{
    if (root->TriedArenas || !root->Growable || root->External ||
        NtCurrentPeb()->NumberOfProcessors <= 1 || root->Lock.RecursionCount != 1)
        return;
    root->TriedArenas = TRUE;
    PVOID base = nullptr;
    SIZE_T size = (HEAP_ARENAS - 1) * sizeof(HEAP);
    if (!NT_SUCCESS(NtAllocateVirtualMemory(NtCurrentProcess(), &base, 0, &size, MEM_RESERVE | MEM_COMMIT,
                                             PAGE_READWRITE)))
        return;
    PHEAP extra = base;
    RtlInitializeCriticalSection(&root->RegionLock);
    for (ULONG i = 0; i < HEAP_ARENAS - 1; ++i) {
        extra[i].Flags = root->Flags;
        extra[i].Growable = TRUE;
        extra[i].Parent = root;
        extra[i].ArenaIndex = (UCHAR)(i + 1);
        RtlInitializeCriticalSection(&extra[i].Lock);
    }
    __atomic_store_n(&root->Additional, extra, __ATOMIC_RELEASE);
}

static PHEAP lock_allocation_arena(PHEAP root, ULONG flags)
{
    if (!root->AllowArenas) {
        lock_heap(root, flags);
        return root;
    }
    if ((flags | root->Flags) & HEAP_NO_SERIALIZE)
        return root;
    PHEAP extra = __atomic_load_n(&root->Additional, __ATOMIC_ACQUIRE);
    if (!extra) {
        if (RtlTryEnterCriticalSection(&root->Lock))
            return root;
        RtlEnterCriticalSection(&root->Lock);
        if (!root->Additional)
            create_arenas(root);
        return root;
    }
    ULONG index = ((ULONG_PTR)NtCurrentThreadId() >> 2) % HEAP_ARENAS;
    PHEAP arena = index ? &extra[index - 1] : root;
    RtlEnterCriticalSection(&arena->Lock);
    return arena;
}

static PHEAP block_arena(PHEAP root, const HEAP_BLOCK *b)
{
    if (!b->Arena)
        return root;
    PHEAP extra = __atomic_load_n(&root->Additional, __ATOMIC_ACQUIRE);
    return extra && b->Arena < HEAP_ARENAS ? &extra[b->Arena - 1] : nullptr;
}

static void add_region(PHEAP heap, PVOID base, SIZE_T size, BOOLEAN separate)
{
    HEAP_SEGMENT *seg = base;
    seg->Size = size;
    seg->Separate = separate ? SEGMENT_SEPARATE : 0;
    PHEAP root = region_owner(heap);
    lock_regions(root);
    InsertTailList(&root->Segments, &seg->Links);
    root->TotalSegments += size;
    unlock_regions(root);
    HEAP_BLOCK *b = (HEAP_BLOCK *)(seg + 1);
    memset(b, 0, sizeof(*b));
    b->Size = (ULONG)((size - sizeof(HEAP_SEGMENT)) / HEAP_GRANULE);
    b->Flags = BLOCK_LAST;
    b->Magic = BLOCK_MAGIC;
    insert_free(heap, b);
}

static BOOLEAN grow(PHEAP heap, ULONG granules)
{
    if (!heap->Growable)
        return FALSE;
    SIZE_T size = HEAP_SEGMENT_SIZE;
    SIZE_T need = (SIZE_T)granules * HEAP_GRANULE + sizeof(HEAP_SEGMENT);
    while (size < need)
        size *= 2;
    PVOID base = nullptr;
    ULONG protect = (heap->Flags & HEAP_CREATE_ENABLE_EXECUTE) ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
    if (!NT_SUCCESS(NtAllocateVirtualMemory(NtCurrentProcess(), &base, 0, &size, MEM_RESERVE | MEM_COMMIT, protect)))
        return FALSE;
    add_region(heap, base, size, TRUE);
    return TRUE;
}

static HEAP_BLOCK *find_free(PHEAP heap, ULONG granules)
{
    ULONG bin = bin_index(granules);
    /* exact small bins hold blocks of one size only. */
    if (bin < HEAP_SMALL_BINS && heap->Bins[bin])
        return heap->Bins[bin];
    for (ULONG word = bin / 64; word < RTL_NUMBER_OF(heap->BinMask); word++) {
        ULONG64 mask = heap->BinMask[word];
        if (word == bin / 64)
            mask &= ~0ull << (bin % 64);
        while (mask) {
            ULONG b = word * 64 + (ULONG)__builtin_ctzll(mask);
            mask &= mask - 1;
            BOOLEAN has_higher = mask != 0;
            if (!has_higher) {
                for (ULONG w2 = word + 1; w2 < RTL_NUMBER_OF(heap->BinMask); w2++) {
                    if (heap->BinMask[w2]) {
                        has_higher = TRUE;
                        break;
                    }
                }
            }
            ULONG limit = (b == bin && b >= HEAP_SMALL_BINS && b < HEAP_BINS - 1 && has_higher) ? 32 : ~0u;
            ULONG scanned = 0;
            for (HEAP_BLOCK *blk = heap->Bins[b]; blk && scanned < limit; blk = free_links(blk)->Next, scanned++) {
                if (blk->Size >= granules)
                    return blk;
            }
        }
    }
    return nullptr;
}

static PVOID allocate_large(PHEAP heap, SIZE_T size)
{
    SIZE_T total = sizeof(HEAP_LARGE) + sizeof(HEAP_BLOCK) + size;
    PVOID base = nullptr;
    ULONG protect = (heap->Flags & HEAP_CREATE_ENABLE_EXECUTE) ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
    if (!NT_SUCCESS(NtAllocateVirtualMemory(NtCurrentProcess(), &base, 0, &total, MEM_RESERVE | MEM_COMMIT, protect)))
        return nullptr;
    HEAP_LARGE *large = base;
    large->Reserved = total;
    large->Requested = size;
    PHEAP root = region_owner(heap);
    lock_regions(root);
    InsertTailList(&root->LargeBlocks, &large->Links);
    unlock_regions(root);
    HEAP_BLOCK *b = (HEAP_BLOCK *)(large + 1);
    b->Arena = heap->ArenaIndex;
    b->Flags = BLOCK_BUSY | BLOCK_LARGE | BLOCK_LAST;
    b->Magic = BLOCK_MAGIC;
    return b + 1;
}

static void free_locked(PHEAP heap, HEAP_BLOCK *b);

static void flush_deferred(PHEAP heap)
{
    for (ULONG i = 0; i < HEAP_DEFER_SLOTS; i++) {
        HEAP_BLOCK *b = heap->DeferRing[i];
        if (b) {
            heap->DeferRing[i] = nullptr;
            b->Flags &= (UCHAR)~BLOCK_DEFERRED;
            free_locked(heap, b);
        }
    }
    heap->DeferHead = 0;
}

static PVOID allocate_locked(PHEAP heap, SIZE_T size, BOOLEAN *already_zero)
{
    if (already_zero)
        *already_zero = FALSE;
    if (size >= HEAP_LARGE_THRESHOLD) {
        PVOID p = allocate_large(heap, size);
        if (p && already_zero)
            *already_zero = TRUE;
        return p;
    }
    SIZE_T bytes = size ? size : 1;
    ULONG granules = (ULONG)((bytes + sizeof(HEAP_BLOCK) + HEAP_GRANULE - 1) / HEAP_GRANULE);
    if (granules < 2)
        granules = 2; /* room for the free list links once freed */
    HEAP_BLOCK *b = find_free(heap, granules);
    if (!b) {
        if (!heap->Growable) {
            flush_deferred(heap);
            b = find_free(heap, granules);
        }
        if (!b && grow(heap, granules))
            b = find_free(heap, granules);
        if (!b && heap->Growable) {
            flush_deferred(heap);
            b = find_free(heap, granules);
        }
        if (!b)
            return nullptr;
    }
    remove_free(heap, b);
    if (b->PrevSize == 0 && (b->Flags & BLOCK_LAST)) {
        HEAP_SEGMENT *seg = (HEAP_SEGMENT *)b - 1;
        if ((seg->Separate & (SEGMENT_SEPARATE | SEGMENT_SPARE)) == (SEGMENT_SEPARATE | SEGMENT_SPARE)) {
            seg->Separate &= ~SEGMENT_SPARE;
            PHEAP root = region_owner(heap);
            __atomic_sub_fetch(&root->SpareSegments, 1, __ATOMIC_RELAXED);
        }
    }
    if (b->Size >= granules + 2) {
        /* split: the tail stays free. */
        ULONG rest = b->Size - granules;
        UCHAR last = b->Flags & BLOCK_LAST;
        b->Flags &= (UCHAR)~BLOCK_LAST;
        b->Size = granules;
        HEAP_BLOCK *t = (HEAP_BLOCK *)((PUCHAR)b + (SIZE_T)granules * HEAP_GRANULE);
        memset(t, 0, sizeof(*t));
        t->PrevSize = granules;
        t->Flags = last;
        t->Magic = BLOCK_MAGIC;
        set_size(t, rest);
        insert_free(heap, t);
    }
    b->Arena = heap->ArenaIndex;
    b->Flags |= BLOCK_BUSY;
    b->Unused = (USHORT)((SIZE_T)b->Size * HEAP_GRANULE - sizeof(HEAP_BLOCK) - size);
    return b + 1;
}

static HEAP_BLOCK *block_of(PVOID p)
{
    HEAP_BLOCK *b = (HEAP_BLOCK *)p - 1;
    if (((ULONG_PTR)p & (HEAP_GRANULE - 1)) || b->Magic != BLOCK_MAGIC || !(b->Flags & BLOCK_BUSY))
        return nullptr;
    return b;
}

static void free_locked(PHEAP heap, HEAP_BLOCK *b)
{
    if (b->Flags & BLOCK_LARGE) {
        HEAP_LARGE *large = (HEAP_LARGE *)b - 1;
        PHEAP root = region_owner(heap);
        lock_regions(root);
        RemoveEntryList(&large->Links);
        unlock_regions(root);
        PVOID base = large;
        SIZE_T size = 0;
        NtFreeVirtualMemory(NtCurrentProcess(), &base, &size, MEM_RELEASE);
        return;
    }
    b->Flags &= (UCHAR)~BLOCK_BUSY;
    HEAP_BLOCK *n = next_block(b);
    if (n && !(n->Flags & (BLOCK_BUSY | BLOCK_DEFERRED))) {
        remove_free(heap, n);
        b->Flags |= n->Flags & BLOCK_LAST;
        n->Magic = 0;
        set_size(b, b->Size + n->Size);
    }
    HEAP_BLOCK *p = prev_block(b);
    if (p && !(p->Flags & (BLOCK_BUSY | BLOCK_DEFERRED))) {
        remove_free(heap, p);
        p->Flags |= b->Flags & BLOCK_LAST;
        b->Magic = 0;
        set_size(p, p->Size + b->Size);
        b = p;
    }
    if (b->PrevSize == 0 && (b->Flags & BLOCK_LAST)) {
        HEAP_SEGMENT *seg = (HEAP_SEGMENT *)b - 1;
        if (seg->Separate & SEGMENT_SEPARATE) {
            PHEAP root = region_owner(heap);
            BOOLEAN claimed = FALSE;
            if (!(seg->Separate & SEGMENT_SPARE)) {
                LONG cur = __atomic_load_n(&root->SpareSegments, __ATOMIC_RELAXED);
                while (cur < HEAP_SPARE_SEGMENTS_MAX) {
                    if (__atomic_compare_exchange_n(&root->SpareSegments, &cur, cur + 1, FALSE,
                                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
                        seg->Separate |= SEGMENT_SPARE;
                        claimed = TRUE;
                        break;
                    }
                }
            } else {
                seg->Separate &= ~SEGMENT_SPARE;
                __atomic_sub_fetch(&root->SpareSegments, 1, __ATOMIC_RELAXED);
            }
            if (!claimed) {
                lock_regions(root);
                RemoveEntryList(&seg->Links);
                if (root->TotalSegments >= seg->Size)
                    root->TotalSegments -= seg->Size;
                unlock_regions(root);
                PVOID base = seg;
                SIZE_T sz = 0;
                NtFreeVirtualMemory(NtCurrentProcess(), &base, &sz, MEM_RELEASE);
                return;
            }
        }
    }
    insert_free(heap, b);
}

static void defer_free_locked(PHEAP heap, HEAP_BLOCK *b)
{
    if ((b->Flags & BLOCK_LARGE) || b->Size > HEAP_DEFER_MAX_GRANULES) {
        free_locked(heap, b);
        return;
    }
    b->Flags = (UCHAR)((b->Flags & ~BLOCK_BUSY) | BLOCK_DEFERRED);
    ULONG slot = heap->DeferHead;
    HEAP_BLOCK *evict = heap->DeferRing[slot];
    heap->DeferRing[slot] = b;
    heap->DeferHead = (slot + 1) & (HEAP_DEFER_SLOTS - 1);
    if (evict) {
        evict->Flags &= (UCHAR)~BLOCK_DEFERRED;
        free_locked(heap, evict);
    }
}

NTDLL_EXPORT PVOID NTAPI RtlCreateHeap(ULONG flags, PVOID base, SIZE_T reserve, SIZE_T commit, PVOID lock,
                                       PVOID parameters)
{
    SIZE_T size = reserve ? reserve : (g_heap_count ? (commit > 0x10000 ? commit : 0x10000) : HEAP_SEGMENT_SIZE);
    size = (size + 0xFFFF) & ~(SIZE_T)0xFFFF;
    BOOLEAN external = base != nullptr;
    if (!base) {
        ULONG protect = (flags & HEAP_CREATE_ENABLE_EXECUTE) ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
        if (!NT_SUCCESS(NtAllocateVirtualMemory(NtCurrentProcess(), &base, 0, &size, MEM_RESERVE | MEM_COMMIT, protect)))
            return nullptr;
    }
    PHEAP heap = base;
    memset(heap, 0, sizeof(*heap));
    heap->Signature = HEAP_SIGNATURE;
    heap->Flags = flags;
    heap->Growable = !reserve || (flags & HEAP_GROWABLE);
    heap->External = external;
    heap->AllowArenas = g_allow_arenas && heap->Growable && !external && !(flags & HEAP_NO_SERIALIZE);
    RtlInitializeCriticalSection(&heap->Lock);
    InitializeListHead(&heap->Segments);
    InitializeListHead(&heap->LargeBlocks);
    /* the rest of the first region becomes the first segment. */
    SIZE_T header = (sizeof(HEAP) + HEAP_GRANULE - 1) & ~(SIZE_T)(HEAP_GRANULE - 1);
    if (size > header + sizeof(HEAP_SEGMENT) + 4 * HEAP_GRANULE)
        add_region(heap, (PUCHAR)base + header, size - header, FALSE);

    RtlEnterCriticalSection(&g_heap_list_lock);
    if (g_heap_count < RTL_NUMBER_OF(g_heaps))
        g_heaps[g_heap_count++] = heap;
    PPEB peb = NtCurrentPeb();
    peb->NumberOfHeaps = g_heap_count;
    peb->ProcessHeaps = (PVOID *)g_heaps;
    RtlLeaveCriticalSection(&g_heap_list_lock);
    return heap;
}

NTDLL_EXPORT PVOID NTAPI RtlDestroyHeap(PVOID handle)
{
    PHEAP heap = handle;
    if (!heap || heap->Signature != HEAP_SIGNATURE || heap == NtCurrentPeb()->ProcessHeap)
        return handle;
    RtlEnterCriticalSection(&g_heap_list_lock);
    for (ULONG i = 0; i < g_heap_count; i++) {
        if (g_heaps[i] == heap) {
            g_heaps[i] = g_heaps[--g_heap_count];
            break;
        }
    }
    NtCurrentPeb()->NumberOfHeaps = g_heap_count;
    RtlLeaveCriticalSection(&g_heap_list_lock);

    while (!IsListEmpty(&heap->LargeBlocks)) {
        PVOID base = RemoveHeadList(&heap->LargeBlocks);
        SIZE_T size = 0;
        NtFreeVirtualMemory(NtCurrentProcess(), &base, &size, MEM_RELEASE);
    }
    /* the first segment lives inside the heap allocation itself. */
    PLIST_ENTRY e = heap->Segments.Flink;
    while (e != &heap->Segments) {
        PLIST_ENTRY next = e->Flink;
        if (((HEAP_SEGMENT *)e)->Separate) {
            PVOID base = e;
            SIZE_T size = 0;
            NtFreeVirtualMemory(NtCurrentProcess(), &base, &size, MEM_RELEASE);
        }
        e = next;
    }
    if (heap->Additional) {
        for (ULONG i = 0; i < HEAP_ARENAS - 1; ++i)
            RtlDeleteCriticalSection(&heap->Additional[i].Lock);
        RtlDeleteCriticalSection(&heap->RegionLock);
        PVOID base = heap->Additional;
        SIZE_T size = 0;
        NtFreeVirtualMemory(NtCurrentProcess(), &base, &size, MEM_RELEASE);
    }
    RtlDeleteCriticalSection(&heap->Lock);
    heap->Signature = 0;
    if (!heap->External) {
        PVOID base = heap;
        SIZE_T size = 0;
        NtFreeVirtualMemory(NtCurrentProcess(), &base, &size, MEM_RELEASE);
    }
    return nullptr;
}

static void heap_failure(ULONG flags, NTSTATUS status)
{
    if (flags & HEAP_GENERATE_EXCEPTIONS)
        RtlRaiseStatus(status);
}

NTDLL_EXPORT PVOID NTAPI RtlAllocateHeap(PVOID handle, ULONG flags, SIZE_T size)
{
    PHEAP heap = handle;
    if (!heap || heap->Signature != HEAP_SIGNATURE)
        return nullptr;
    if (size > HEAP_MAX_ALLOCATION) {
        heap_failure(flags | heap->Flags, STATUS_NO_MEMORY);
        return nullptr;
    }
    BOOLEAN already_zero = FALSE;
    heap = lock_allocation_arena(heap, flags);
    PVOID p = allocate_locked(heap, size, &already_zero);
    unlock_heap(heap, flags);
    if (!p) {
        heap_failure(flags | heap->Flags, STATUS_NO_MEMORY);
        return nullptr;
    }
    if ((flags & HEAP_ZERO_MEMORY) && !already_zero)
        memset(p, 0, size);
    return p;
}

/* a free of something that is not a busy block, with the callers that did it, as a bug of the program to find. */
static void report_invalid_free(PVOID p, PHEAP heap)
{
    PVOID frames[6];
    USHORT n = RtlCaptureStackBackTrace(0, RTL_NUMBER_OF(frames), frames, nullptr);
    char text[320];
    ULONG used = 0;
    for (USHORT i = 0; i < n && used + 48 < sizeof(text); i++) {
        PLDR_DATA_TABLE_ENTRY entry;
        if (!NT_SUCCESS(LdrFindEntryForAddress(frames[i], &entry)))
            continue;
        ULONG k = 0;
        char name[24];
        for (; k < sizeof(name) - 1 && k < entry->BaseDllName.Length / sizeof(WCHAR); k++)
            name[k] = (char)entry->BaseDllName.Buffer[k];
        name[k] = 0;
        used += (ULONG)_snprintf(text + used, sizeof(text) - used, " %s+0x%x", name,
                                 (ULONG)((ULONG_PTR)frames[i] - (ULONG_PTR)entry->DllBase));
    }
    text[used] = 0;
    DbgPrint("heap: invalid free of %p in heap %p, called from%s\n", p, heap, text);
}

NTDLL_EXPORT BOOLEAN NTAPI RtlFreeHeap(PVOID handle, ULONG flags, PVOID p)
{
    PHEAP heap = handle;
    if (!p)
        return TRUE;
    if (!heap || heap->Signature != HEAP_SIGNATURE)
        return FALSE;
    HEAP_BLOCK *b = block_of(p);
    if (!b) {
        report_invalid_free(p, heap);
        return FALSE;
    }
    heap = block_arena(heap, b);
    if (!heap)
        return FALSE;
    lock_heap(heap, flags);
    if (!(b->Flags & BLOCK_BUSY)) {
        unlock_heap(heap, flags);
        report_invalid_free(p, heap);
        return FALSE;
    }
    defer_free_locked(heap, b);
    unlock_heap(heap, flags);
    return TRUE;
}

static SIZE_T usable_size(HEAP_BLOCK *b)
{
    if (b->Flags & BLOCK_LARGE)
        return ((HEAP_LARGE *)b - 1)->Requested;
    return (SIZE_T)b->Size * HEAP_GRANULE - sizeof(HEAP_BLOCK) - b->Unused;
}

NTDLL_EXPORT SIZE_T NTAPI RtlSizeHeap(PVOID handle, ULONG flags, const void *p)
{
    HEAP_BLOCK *b = block_of((PVOID)p);
    return b ? usable_size(b) : (SIZE_T)-1;
}

NTDLL_EXPORT PVOID NTAPI RtlReAllocateHeap(PVOID handle, ULONG flags, PVOID p, SIZE_T size)
{
    PHEAP heap = handle;
    if (!p)
        return nullptr;
    if (!heap || heap->Signature != HEAP_SIGNATURE)
        return nullptr;
    HEAP_BLOCK *b = block_of(p);
    if (!b)
        return nullptr;
    heap = block_arena(heap, b);
    if (!heap)
        return nullptr;
    SIZE_T old = usable_size(b);
    lock_heap(heap, flags);
    PVOID result = nullptr;
    if (!(b->Flags & BLOCK_LARGE) && size < HEAP_LARGE_THRESHOLD) {
        ULONG granules = (ULONG)(((size ? size : 1) + sizeof(HEAP_BLOCK) + HEAP_GRANULE - 1) / HEAP_GRANULE);
        if (granules < 2)
            granules = 2;
        HEAP_BLOCK *n = next_block(b);
        if (granules > b->Size && n && !(n->Flags & (BLOCK_BUSY | BLOCK_DEFERRED)) && b->Size + n->Size >= granules) {
            /* grow in place into the free next block. */
            remove_free(heap, n);
            b->Flags |= n->Flags & BLOCK_LAST;
            n->Magic = 0;
            set_size(b, b->Size + n->Size);
        }
        if (granules <= b->Size) {
            if (b->Size >= granules + 2) {
                ULONG rest = b->Size - granules;
                UCHAR last = b->Flags & BLOCK_LAST;
                b->Flags &= (UCHAR)~BLOCK_LAST;
                b->Size = granules;
                HEAP_BLOCK *t = (HEAP_BLOCK *)((PUCHAR)b + (SIZE_T)granules * HEAP_GRANULE);
                memset(t, 0, sizeof(*t));
                t->PrevSize = granules;
                t->Flags = last | BLOCK_BUSY;
                t->Magic = BLOCK_MAGIC;
                set_size(t, rest);
                free_locked(heap, t);
            }
            b->Unused = (USHORT)((SIZE_T)b->Size * HEAP_GRANULE - sizeof(HEAP_BLOCK) - size);
            result = p;
        }
    }
    BOOLEAN already_zero = FALSE;
    if (!result && !(flags & HEAP_REALLOC_IN_PLACE_ONLY) && size <= HEAP_MAX_ALLOCATION) {
        result = allocate_locked(heap, size, &already_zero);
        if (result) {
            memcpy(result, p, old < size ? old : size);
            free_locked(heap, b);
        }
    }
    unlock_heap(heap, flags);
    if (!result) {
        heap_failure(flags | heap->Flags, STATUS_NO_MEMORY);
        return nullptr;
    }
    if ((flags & HEAP_ZERO_MEMORY) && !already_zero && size > old)
        memset((PUCHAR)result + old, 0, size - old);
    return result;
}

NTDLL_EXPORT BOOLEAN NTAPI RtlLockHeap(PVOID handle)
{
    PHEAP root = handle;
    RtlEnterCriticalSection(&root->Lock);
    if (root->Additional)
        for (ULONG i = 0; i < HEAP_ARENAS - 1; ++i)
            RtlEnterCriticalSection(&root->Additional[i].Lock);
    return TRUE;
}

NTDLL_EXPORT BOOLEAN NTAPI RtlUnlockHeap(PVOID handle)
{
    PHEAP root = handle;
    if (root->Additional)
        for (ULONG i = HEAP_ARENAS - 1; i; --i)
            RtlLeaveCriticalSection(&root->Additional[i - 1].Lock);
    RtlLeaveCriticalSection(&root->Lock);
    return TRUE;
}

/*
 * the walk: every segment with its blocks, free ones included, then the blocks that have their own region. the
 * entry holds the position as the address and flags of the last entry returned. a segment entry has RTL_HEAP_SEGMENT
 * and its start as address, a block entry its data.
 */
#define WALK_BUSY 0x0001
#define WALK_SEGMENT 0x0002

typedef struct {
    PVOID DataAddress;
    SIZE_T DataSize;
    UCHAR OverheadBytes;
    UCHAR SegmentIndex;
    USHORT Flags;
    union {
        struct {
            SIZE_T Settable;
            USHORT TagIndex;
            USHORT AllocatorBackTraceIndex;
            ULONG Reserved[2];
        } Block;
        struct {
            ULONG CommittedSize;
            ULONG UnCommittedSize;
            PVOID FirstEntry;
            PVOID LastEntry;
        } Segment;
    };
} HEAP_WALK_ENTRY;

static void walk_segment(PHEAP heap, HEAP_SEGMENT *seg, HEAP_WALK_ENTRY *entry)
{
    ULONG index = 0;
    for (PLIST_ENTRY e = heap->Segments.Flink; e != &heap->Segments && e != &seg->Links; e = e->Flink)
        index++;
    memset(entry, 0, sizeof(*entry));
    entry->DataAddress = seg;
    entry->DataSize = seg->Size;
    entry->OverheadBytes = sizeof(HEAP_SEGMENT);
    entry->SegmentIndex = (UCHAR)index;
    entry->Flags = WALK_SEGMENT;
    entry->Segment.CommittedSize = (ULONG)seg->Size;
    entry->Segment.FirstEntry = seg + 1;
    entry->Segment.LastEntry = (PUCHAR)seg + seg->Size;
}

static void walk_block(PHEAP heap, HEAP_SEGMENT *seg, HEAP_BLOCK *b, HEAP_WALK_ENTRY *entry)
{
    ULONG index = 0;
    if (seg)
        for (PLIST_ENTRY e = heap->Segments.Flink; e != &heap->Segments && e != &seg->Links; e = e->Flink)
            index++;
    memset(entry, 0, sizeof(*entry));
    entry->DataAddress = b + 1;
    entry->OverheadBytes = sizeof(HEAP_BLOCK);
    entry->SegmentIndex = (UCHAR)index;
    if (b->Flags & BLOCK_BUSY) {
        entry->Flags = WALK_BUSY;
        entry->DataSize = usable_size(b);
        entry->OverheadBytes += (UCHAR)(b->Unused < 0x40 ? b->Unused : 0x40);
    } else {
        entry->DataSize = (SIZE_T)b->Size * HEAP_GRANULE - sizeof(HEAP_BLOCK);
    }
}

static HEAP_SEGMENT *segment_of(PHEAP heap, PVOID address)
{
    for (PLIST_ENTRY e = heap->Segments.Flink; e != &heap->Segments; e = e->Flink) {
        HEAP_SEGMENT *seg = CONTAINING_RECORD(e, HEAP_SEGMENT, Links);
        if ((PUCHAR)address > (PUCHAR)seg && (PUCHAR)address < (PUCHAR)seg + seg->Size)
            return seg;
    }
    return nullptr;
}

/* the first entry after the segment, or the first of the large blocks. */
static NTSTATUS walk_from_segment_end(PHEAP heap, PLIST_ENTRY next_segment, HEAP_WALK_ENTRY *entry)
{
    if (next_segment != &heap->Segments) {
        walk_segment(heap, CONTAINING_RECORD(next_segment, HEAP_SEGMENT, Links), entry);
        return STATUS_SUCCESS;
    }
    if (!IsListEmpty(&heap->LargeBlocks)) {
        HEAP_LARGE *large = CONTAINING_RECORD(heap->LargeBlocks.Flink, HEAP_LARGE, Links);
        walk_block(heap, nullptr, (HEAP_BLOCK *)(large + 1), entry);
        return STATUS_SUCCESS;
    }
    return STATUS_NO_MORE_ENTRIES;
}

NTDLL_EXPORT NTSTATUS NTAPI RtlWalkHeap(PVOID handle, PVOID walk)
{
    PHEAP heap = handle;
    HEAP_WALK_ENTRY *entry = walk;
    if (!heap || heap->Signature != HEAP_SIGNATURE || !entry)
        return STATUS_INVALID_PARAMETER;
    NTSTATUS status = STATUS_SUCCESS;
    if (heap->AllowArenas)
        RtlLockHeap(heap);
    else
        lock_heap(heap, 0);
    if (!entry->DataAddress) {
        if (!IsListEmpty(&heap->Segments))
            walk_segment(heap, CONTAINING_RECORD(heap->Segments.Flink, HEAP_SEGMENT, Links), entry);
        else
            status = walk_from_segment_end(heap, &heap->Segments, entry);
    } else if (entry->Flags & WALK_SEGMENT) {
        HEAP_SEGMENT *seg = entry->DataAddress;
        PLIST_ENTRY e = heap->Segments.Flink;
        while (e != &heap->Segments && e != &seg->Links)
            e = e->Flink;
        if (e == &heap->Segments) {
            status = STATUS_INVALID_PARAMETER;
        } else {
            walk_block(heap, seg, (HEAP_BLOCK *)(seg + 1), entry);
        }
    } else {
        HEAP_BLOCK *b = (HEAP_BLOCK *)entry->DataAddress - 1;
        if (((ULONG_PTR)entry->DataAddress & (HEAP_GRANULE - 1)) || b->Magic != BLOCK_MAGIC) {
            status = STATUS_INVALID_PARAMETER;
        } else if (b->Flags & BLOCK_LARGE) {
            HEAP_LARGE *large = (HEAP_LARGE *)b - 1;
            if (large->Links.Flink == &heap->LargeBlocks)
                status = STATUS_NO_MORE_ENTRIES;
            else
                walk_block(heap, nullptr, (HEAP_BLOCK *)(CONTAINING_RECORD(large->Links.Flink, HEAP_LARGE, Links) + 1),
                           entry);
        } else {
            HEAP_SEGMENT *seg = segment_of(heap, b);
            HEAP_BLOCK *n = next_block(b);
            if (!seg)
                status = STATUS_INVALID_PARAMETER;
            else if (n)
                walk_block(heap, seg, n, entry);
            else
                status = walk_from_segment_end(heap, seg->Links.Flink, entry);
        }
    }
    if (heap->AllowArenas)
        RtlUnlockHeap(heap);
    else
        unlock_heap(heap, 0);
    return status;
}

NTDLL_EXPORT BOOLEAN NTAPI RtlValidateHeap(PVOID handle, ULONG flags, PVOID p)
{
    PHEAP heap = handle;
    if (!heap || heap->Signature != HEAP_SIGNATURE)
        return FALSE;
    return p ? block_of(p) != nullptr : TRUE;
}

NTDLL_EXPORT SIZE_T NTAPI RtlCompactHeap(PVOID handle, ULONG flags)
{
    return HEAP_SEGMENT_SIZE;
}

NTDLL_EXPORT ULONG NTAPI RtlGetProcessHeaps(ULONG count, PVOID *heaps)
{
    RtlEnterCriticalSection(&g_heap_list_lock);
    ULONG n = g_heap_count;
    for (ULONG i = 0; i < count && i < n; i++)
        heaps[i] = g_heaps[i];
    RtlLeaveCriticalSection(&g_heap_list_lock);
    return n;
}

NTDLL_EXPORT NTSTATUS NTAPI RtlSetHeapInformation(PVOID heap, ULONG klass, PVOID info, SIZE_T length)
{
    return STATUS_SUCCESS;
}

NTDLL_EXPORT NTSTATUS NTAPI RtlQueryHeapInformation(PVOID heap, ULONG klass, PVOID info, SIZE_T length,
                                                    PSIZE_T returned)
{
    /* HeapCompatibilityInformation: report the low fragmentation heap. */
    if (klass != 0)
        return STATUS_INVALID_PARAMETER;
    if (returned)
        *returned = sizeof(ULONG);
    if (length < sizeof(ULONG))
        return STATUS_BUFFER_TOO_SMALL;
    if (!info)
        return STATUS_INVALID_PARAMETER;
    *(PULONG)info = 2;
    return STATUS_SUCCESS;
}

/* Called once by the loader, after normalizing the image path and environment. */
void LdrpEnableHeapArenas(void)
{
    g_allow_arenas = TRUE;
    ((PHEAP)NtCurrentPeb()->ProcessHeap)->AllowArenas = TRUE;
}

void LdrpInitializeProcessHeap(void)
{
    PPEB peb = NtCurrentPeb();
    peb->ProcessHeap = RtlCreateHeap(HEAP_GROWABLE, nullptr, 0, 0, nullptr, nullptr);
}

PVOID MimeRtlAllocate(SIZE_T size)
{
    return RtlAllocateHeap(NtCurrentPeb()->ProcessHeap, 0, size);
}

void MimeRtlFree(PVOID p)
{
    RtlFreeHeap(NtCurrentPeb()->ProcessHeap, 0, p);
}
