#include "../ntos.h"

#ifdef __x86_64__
/* the SLIST_HEADER and SLIST_ENTRY of x64, which ex/slist.c works on. */
typedef struct DECLSPEC_ALIGN(16) _SLIST_HEADER {
    ULONG64 Low;
    ULONG64 High;
} SLIST_HEADER, *PSLIST_HEADER;
typedef struct _SLIST_ENTRY {
    struct _SLIST_ENTRY *Next;
} SLIST_ENTRY, *PSLIST_ENTRY;

typedef PVOID(NTAPI *PALLOCATE_FUNCTION)(POOL_TYPE type, SIZE_T size, ULONG tag);
typedef void(NTAPI *PFREE_FUNCTION)(PVOID buffer);
typedef struct _GENERAL_LOOKASIDE GENERAL_LOOKASIDE;
typedef PVOID(NTAPI *PALLOCATE_FUNCTION_EX)(POOL_TYPE type, SIZE_T size, ULONG tag, GENERAL_LOOKASIDE *lookaside);
typedef void(NTAPI *PFREE_FUNCTION_EX)(PVOID buffer, GENERAL_LOOKASIDE *lookaside);

/* GENERAL_LOOKASIDE_POOL of the wdk, which the three list types of drivers start with. */
struct _GENERAL_LOOKASIDE {
    SLIST_HEADER ListHead;
    USHORT Depth;
    USHORT MaximumDepth;
    ULONG TotalAllocates;
    ULONG AllocateMisses;
    ULONG TotalFrees;
    ULONG FreeMisses;
    ULONG Type;
    ULONG Tag;
    ULONG Size;
    union {
        PALLOCATE_FUNCTION_EX AllocateEx;
        PALLOCATE_FUNCTION Allocate;
    };
    union {
        PFREE_FUNCTION_EX FreeEx;
        PFREE_FUNCTION Free;
    };
    LIST_ENTRY ListEntry;
    ULONG LastTotalAllocates;
    ULONG LastAllocateMisses;
    ULONG Future[2];
};
MIME_FIELD_AT(GENERAL_LOOKASIDE, Depth, 0x10);
MIME_FIELD_AT(GENERAL_LOOKASIDE, Type, 0x24);
MIME_FIELD_AT(GENERAL_LOOKASIDE, Allocate, 0x30);
MIME_FIELD_AT(GENERAL_LOOKASIDE, ListEntry, 0x40);
MIME_FIELD_AT(GENERAL_LOOKASIDE, LastTotalAllocates, 0x50);
static_assert(sizeof(GENERAL_LOOKASIDE) == 0x60);

#define POOL_QUOTA_FAIL_INSTEAD_OF_RAISE 8
#define POOL_RAISE_IF_ALLOCATION_FAILURE 16
#define EX_LOOKASIDE_LIST_EX_FLAGS_RAISE_ON_FAIL 1
#define EX_LOOKASIDE_LIST_EX_FLAGS_FAIL_NO_RAISE 2
#define EX_MINIMUM_LOOKASIDE_DEPTH 4
#ifndef STATUS_INVALID_PARAMETER_8
#define STATUS_INVALID_PARAMETER_8 ((NTSTATUS)0xC00000F6L)
#endif

PSLIST_ENTRY FASTCALL ExpInterlockedPushEntrySList(PSLIST_HEADER head, PSLIST_ENTRY entry);
PSLIST_ENTRY FASTCALL ExpInterlockedPopEntrySList(PSLIST_HEADER head);
PSLIST_ENTRY FASTCALL ExpInterlockedFlushSList(PSLIST_HEADER head);
USHORT NTAPI ExQueryDepthSList(PSLIST_HEADER head);
void NTAPI InitializeSListHead(PSLIST_HEADER head);

static LIST_ENTRY g_npaged_lists = {&g_npaged_lists, &g_npaged_lists};
static LIST_ENTRY g_paged_lists = {&g_paged_lists, &g_paged_lists};
static KSPIN_LOCK g_npaged_lock, g_paged_lock;

static void link_list(GENERAL_LOOKASIDE *l, PLIST_ENTRY head, PKSPIN_LOCK lock)
{
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(lock);
    InsertTailList(head, &l->ListEntry);
    KeReleaseSpinLock(lock, irql);
}

static void unlink_list(GENERAL_LOOKASIDE *l, PKSPIN_LOCK lock)
{
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(lock);
    RemoveEntryList(&l->ListEntry);
    KeReleaseSpinLock(lock, irql);
    l->Depth = 0;
}

DECLSPEC_NORETURN void NTAPI RtlRaiseStatus(NTSTATUS status);

static PVOID NTAPI allocate_entry(POOL_TYPE type, SIZE_T size, ULONG tag)
{
    PVOID entry = ExAllocatePoolZero(type, size, tag);
    if (!entry && (type & POOL_RAISE_IF_ALLOCATION_FAILURE))
        RtlRaiseStatus(STATUS_INSUFFICIENT_RESOURCES);
    return entry;
}

static PVOID NTAPI allocate_ex(POOL_TYPE type, SIZE_T size, ULONG tag, GENERAL_LOOKASIDE *lookaside)
{
    return allocate_entry(type, size, tag);
}

static void NTAPI free_ex(PVOID entry, GENERAL_LOOKASIDE *lookaside)
{
    ExFreePool(entry);
}

/* ExInitializeNPagedLookasideListInternal: the counters zero, depth from the minimum, up to 256. */
static void init_legacy(GENERAL_LOOKASIDE *l, PALLOCATE_FUNCTION allocate, PFREE_FUNCTION free, ULONG type,
                        SIZE_T size, ULONG tag)
{
    InitializeSListHead(&l->ListHead);
    l->Depth = EX_MINIMUM_LOOKASIDE_DEPTH;
    l->MaximumDepth = 256;
    l->TotalAllocates = l->AllocateMisses = l->TotalFrees = l->FreeMisses = 0;
    l->Type = type;
    l->Tag = tag;
    l->Size = (ULONG)size;
    l->Allocate = allocate ? allocate : allocate_entry;
    l->Free = free ? free : ExFreePool;
    l->LastTotalAllocates = 0;
}

void NTAPI ExInitializeNPagedLookasideList(GENERAL_LOOKASIDE *l, PALLOCATE_FUNCTION allocate, PFREE_FUNCTION free,
                                           ULONG flags, SIZE_T size, ULONG tag, USHORT depth)
{
    init_legacy(l, allocate, free, NonPagedPool | flags, size, tag);
    link_list(l, &g_npaged_lists, &g_npaged_lock);
}

void NTAPI ExInitializePagedLookasideList(GENERAL_LOOKASIDE *l, PALLOCATE_FUNCTION allocate, PFREE_FUNCTION free,
                                          ULONG flags, SIZE_T size, ULONG tag, USHORT depth)
{
    init_legacy(l, allocate, free, PagedPool | flags, size, tag);
    link_list(l, &g_paged_lists, &g_paged_lock);
}

static PVOID pop(GENERAL_LOOKASIDE *l)
{
    __atomic_fetch_add(&l->TotalAllocates, 1, __ATOMIC_RELAXED);
    return ExpInterlockedPopEntrySList(&l->ListHead);
}

/* false when the list holds its depth already and the entry goes back to its owner. */
static BOOLEAN push(GENERAL_LOOKASIDE *l, PVOID entry)
{
    __atomic_fetch_add(&l->TotalFrees, 1, __ATOMIC_RELAXED);
    if (ExQueryDepthSList(&l->ListHead) >= l->Depth) {
        __atomic_fetch_add(&l->FreeMisses, 1, __ATOMIC_RELAXED);
        return FALSE;
    }
    ExpInterlockedPushEntrySList(&l->ListHead, entry);
    return TRUE;
}

PVOID NTAPI ExAllocateFromNPagedLookasideList(GENERAL_LOOKASIDE *l)
{
    PVOID entry = pop(l);
    if (entry)
        return entry;
    __atomic_fetch_add(&l->AllocateMisses, 1, __ATOMIC_RELAXED);
    return l->Allocate((POOL_TYPE)l->Type, l->Size, l->Tag);
}

void NTAPI ExFreeToNPagedLookasideList(GENERAL_LOOKASIDE *l, PVOID entry)
{
    if (!push(l, entry))
        l->Free(entry);
}

PVOID NTAPI ExAllocateFromPagedLookasideList(GENERAL_LOOKASIDE *l)
{
    return ExAllocateFromNPagedLookasideList(l);
}

void NTAPI ExFreeToPagedLookasideList(GENERAL_LOOKASIDE *l, PVOID entry)
{
    ExFreeToNPagedLookasideList(l, entry);
}

static void flush_legacy(GENERAL_LOOKASIDE *l)
{
    for (PSLIST_ENTRY e = ExpInterlockedFlushSList(&l->ListHead); e;) {
        PSLIST_ENTRY next = e->Next;
        l->Free(e);
        e = next;
    }
}

void NTAPI ExDeleteNPagedLookasideList(GENERAL_LOOKASIDE *l)
{
    unlink_list(l, &g_npaged_lock);
    flush_legacy(l);
}

void NTAPI ExDeletePagedLookasideList(GENERAL_LOOKASIDE *l)
{
    unlink_list(l, &g_paged_lock);
    flush_legacy(l);
}

/*
 * ExInitializeLookasideListExInternal: a depth of drivers must be zero or 256 to 1024, the flags one of the two, the
 * pool type paged or not with the modifiers the pool takes. a size under 8 holds the list entry still.
 */
NTSTATUS NTAPI ExInitializeLookasideListEx(GENERAL_LOOKASIDE *l, PALLOCATE_FUNCTION_EX allocate,
                                           PFREE_FUNCTION_EX free, POOL_TYPE type, ULONG flags, SIZE_T size, ULONG tag,
                                           USHORT depth)
{
    if (size > 0xffffffffu)
        return STATUS_INVALID_PARAMETER_6;
    USHORT maximum = depth ? depth : 256;
    if (depth && (USHORT)(depth - 256) > 0x300)
        return STATUS_INVALID_PARAMETER_8;
    if ((flags & (flags - 1)) || (flags & ~3u))
        return STATUS_INVALID_PARAMETER_5;
    if (((ULONG)type & 0xFFFFFC18) || ((ULONG)type & 3) == 3)
        return STATUS_INVALID_PARAMETER_4;
    ULONG modifiers = flags & EX_LOOKASIDE_LIST_EX_FLAGS_RAISE_ON_FAIL ? POOL_RAISE_IF_ALLOCATION_FAILURE
                      : flags                                         ? POOL_QUOTA_FAIL_INSTEAD_OF_RAISE
                                                                      : 0;
    BOOLEAN paged = (ULONG)type & 1;
    InitializeSListHead(&l->ListHead);
    l->Depth = EX_MINIMUM_LOOKASIDE_DEPTH;
    l->MaximumDepth = maximum;
    l->TotalAllocates = l->AllocateMisses = l->TotalFrees = l->FreeMisses = 0;
    l->Type = (ULONG)type | modifiers;
    l->Tag = tag;
    l->Size = size > 8 ? (ULONG)size : 8;
    l->AllocateEx = allocate ? allocate : allocate_ex;
    l->FreeEx = free ? free : free_ex;
    l->LastTotalAllocates = 0;
    link_list(l, paged ? &g_paged_lists : &g_npaged_lists, paged ? &g_paged_lock : &g_npaged_lock);
    return STATUS_SUCCESS;
}

PVOID NTAPI ExAllocateFromLookasideListEx(GENERAL_LOOKASIDE *l)
{
    PVOID entry = pop(l);
    if (entry)
        return entry;
    __atomic_fetch_add(&l->AllocateMisses, 1, __ATOMIC_RELAXED);
    return l->AllocateEx((POOL_TYPE)l->Type, l->Size, l->Tag, l);
}

void NTAPI ExFreeToLookasideListEx(GENERAL_LOOKASIDE *l, PVOID entry)
{
    if (!push(l, entry))
        l->FreeEx(entry, l);
}

void NTAPI ExFlushLookasideListEx(GENERAL_LOOKASIDE *l)
{
    for (PSLIST_ENTRY e = ExpInterlockedFlushSList(&l->ListHead); e;) {
        PSLIST_ENTRY next = e->Next;
        l->FreeEx(e, l);
        e = next;
    }
}

void NTAPI ExDeleteLookasideListEx(GENERAL_LOOKASIDE *l)
{
    unlink_list(l, l->Type & 1 ? &g_paged_lock : &g_npaged_lock);
    ExFlushLookasideListEx(l);
}
#endif
