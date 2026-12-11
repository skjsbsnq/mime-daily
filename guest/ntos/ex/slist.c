#include "../ntos.h"

/*
 * the interlocked singly linked lists of drivers, with SLIST_HEADER as x64 windows lays it out: the depth in the low
 * 16 bits of the first quadword and a sequence above it, the first entry in the second quadword shifted right by 4.
 * drivers read the depth inline, and code runs at once on every processor without the kernel lock below dispatch
 * level, so each change is one 16 byte compare exchange.
 */
#ifdef __x86_64__
typedef struct _KSLIST_ENTRY {
    struct _KSLIST_ENTRY *Next;
} KSLIST_ENTRY, *PKSLIST_ENTRY;

typedef struct DECLSPEC_ALIGN(16) _KSLIST_HEADER {
    ULONG64 Low;  /* Depth:16, Sequence:48 */
    ULONG64 High; /* Reserved:4, NextEntry:60 */
} KSLIST_HEADER, *PKSLIST_HEADER;

#define DEPTH(low) ((low) & 0xFFFF)
#define SEQUENCE(low) ((low) >> 16)
#define FIRST(high) ((PKSLIST_ENTRY)((high) & ~0xFull))

static BOOLEAN exchange(PKSLIST_HEADER head, KSLIST_HEADER *expected, ULONG64 low, ULONG64 high)
{
    BOOLEAN done;
    __asm__ volatile("lock cmpxchg16b %1"
                     : "=@ccz"(done), "+m"(*head), "+a"(expected->Low), "+d"(expected->High)
                     : "b"(low), "c"(high)
                     : "memory");
    return done;
}

static KSLIST_HEADER read_head(PKSLIST_HEADER head)
{
    KSLIST_HEADER h;
    do {
        h.High = __atomic_load_n(&head->High, __ATOMIC_ACQUIRE);
        h.Low = __atomic_load_n(&head->Low, __ATOMIC_ACQUIRE);
    } while (h.High != __atomic_load_n(&head->High, __ATOMIC_ACQUIRE));
    return h;
}

static ULONG64 next_low(ULONG64 low, LONG depth_change)
{
    return ((DEPTH(low) + depth_change) & 0xFFFF) | ((SEQUENCE(low) + 1) << 16);
}

void NTAPI InitializeSListHead(PKSLIST_HEADER head)
{
    head->Low = 0;
    head->High = 0;
}

PKSLIST_ENTRY FASTCALL ExpInterlockedPushEntrySList(PKSLIST_HEADER head, PKSLIST_ENTRY entry)
{
    KSLIST_HEADER old = read_head(head);
    for (;;) {
        entry->Next = FIRST(old.High);
        if (exchange(head, &old, next_low(old.Low, 1), (ULONG64)entry))
            return FIRST(old.High);
    }
}

PKSLIST_ENTRY FASTCALL ExpInterlockedFlushSList(PKSLIST_HEADER head)
{
    KSLIST_HEADER old = read_head(head);
    for (;;) {
        if (!FIRST(old.High))
            return nullptr;
        if (exchange(head, &old, (SEQUENCE(old.Low) + 1) << 16, 0))
            return FIRST(old.High);
    }
}

/* a chain the caller linked, from list to list_end, of count entries. */
PKSLIST_ENTRY FASTCALL InterlockedPushListSList(PKSLIST_HEADER head, PKSLIST_ENTRY list, PKSLIST_ENTRY list_end, ULONG count)
{
    KSLIST_HEADER old = read_head(head);
    for (;;) {
        list_end->Next = FIRST(old.High);
        if (exchange(head, &old, next_low(old.Low, (LONG)count), (ULONG64)list))
            return FIRST(old.High);
    }
}

USHORT NTAPI ExQueryDepthSList(PKSLIST_HEADER head)
{
    return (USHORT)DEPTH(__atomic_load_n(&head->Low, __ATOMIC_ACQUIRE));
}

PKSLIST_ENTRY NTAPI FirstEntrySList(PKSLIST_HEADER head)
{
    return FIRST(__atomic_load_n(&head->High, __ATOMIC_ACQUIRE));
}
#endif
