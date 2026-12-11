#include "../ntos.h"

#define RESOURCE_NOT_OWNED 0xE3

#define RES_EXCLUSIVE 0x80

#define RESOURCE_OWNER_POINTER_IS_THREAD 0x1

typedef struct _OWNER_ENTRY {
    ULONG_PTR OwnerThread;
    ULONG TableSize; /* the count of an owner above three flag bits, the size of the table in its first entry. */
    ULONG Spare;
} OWNER_ENTRY, *POWNER_ENTRY;
MIME_STATIC_ASSERT(sizeof(OWNER_ENTRY) == 0x10, "OWNER_ENTRY");
MIME_STATIC_ASSERT(sizeof(ERESOURCE) == 0x68, "ERESOURCE");
MIME_STATIC_ASSERT(offsetof(ERESOURCE, Flag) == 0x1a, "ERESOURCE Flag");
MIME_STATIC_ASSERT(offsetof(ERESOURCE, OwnerEntry) == 0x30, "ERESOURCE OwnerEntry");
MIME_STATIC_ASSERT(offsetof(ERESOURCE, SpinLock) == 0x60, "ERESOURCE SpinLock");

#define OWNER_REFERENCED 0x2
#define OWNER_ONE 0x8

typedef struct _RES_WAITER {
    LIST_ENTRY Links;
    KEVENT Event;
    PKTHREAD Thread;
} RES_WAITER;

/* the waiters are a ring without a head, the field of the resource points at the oldest. */
static void ring_push(PVOID *head, RES_WAITER *w)
{
    RES_WAITER *first = *head;
    if (!first) {
        w->Links.Flink = w->Links.Blink = &w->Links;
        *head = w;
        return;
    }
    w->Links.Flink = &first->Links;
    w->Links.Blink = first->Links.Blink;
    first->Links.Blink->Flink = &w->Links;
    first->Links.Blink = &w->Links;
}

static RES_WAITER *ring_pop(PVOID *head)
{
    RES_WAITER *first = *head;
    if (!first)
        return nullptr;
    if (first->Links.Flink == &first->Links) {
        *head = nullptr;
    } else {
        first->Links.Blink->Flink = first->Links.Flink;
        first->Links.Flink->Blink = first->Links.Blink;
        *head = CONTAINING_RECORD(first->Links.Flink, RES_WAITER, Links);
    }
    return first;
}

static void prepare_waiter(RES_WAITER *w)
{
    KeInitializeEvent(&w->Event, NotificationEvent, FALSE);
    w->Thread = KiCurrentThread();
}

/* the thread that hands the resource over has done the bookkeeping of the waiter before it sets the event. */
static void wait_for_grant(RES_WAITER *w)
{
    KeWaitForSingleObject(&w->Event, WrResource, KernelMode, FALSE, nullptr);
}

/* ------------------------------------------------------------------ executive resources */

static POWNER_ENTRY first_entry(PERESOURCE r)
{
    return (POWNER_ENTRY)r->OwnerEntry;
}

/* the table's first entry holds its size, the owners are the others. */
static ULONG table_size(PERESOURCE r)
{
    return r->OwnerTable ? ((POWNER_ENTRY)r->OwnerTable)[0].TableSize : 0;
}

static ULONG entry_count(POWNER_ENTRY e)
{
    return e->TableSize >> 3;
}

static POWNER_ENTRY find_owner(PERESOURCE r, ULONG_PTR owner)
{
    if (first_entry(r)->OwnerThread == owner)
        return first_entry(r);
    POWNER_ENTRY table = r->OwnerTable;
    for (ULONG i = 1; i < table_size(r); i++)
        if (table[i].OwnerThread == owner)
            return &table[i];
    return nullptr;
}

static POWNER_ENTRY find_free(PERESOURCE r)
{
    if (!first_entry(r)->OwnerThread)
        return first_entry(r);
    POWNER_ENTRY table = r->OwnerTable;
    for (ULONG i = 1; i < table_size(r); i++)
        if (!table[i].OwnerThread)
            return &table[i];
    return nullptr;
}

/* called and returns with the lock held, which it lets go meanwhile: the caller looks at the resource again. */
static BOOLEAN grow_table(PERESOURCE r, ULONG64 *h)
{
    ULONG old_size = table_size(r);
    if (old_size > 0x7fffffffu)
        return FALSE;
    ULONG size = old_size ? old_size * 2 : 4;
    KiReleaseDispatcherLock(*h);
    POWNER_ENTRY table = ExAllocatePool2(POOL_FLAG_NON_PAGED, size * sizeof(OWNER_ENTRY), KI_TAG('R', 'e', 's', 'O'));
    *h = KiAcquireDispatcherLock();
    if (!table)
        return FALSE;
    POWNER_ENTRY unused = table;
    if (table_size(r) < size) {
        if (r->OwnerTable)
            memcpy(table, r->OwnerTable, table_size(r) * sizeof(OWNER_ENTRY));
        table[0].OwnerThread = 0;
        table[0].TableSize = size;
        unused = r->OwnerTable;
        r->OwnerTable = table;
    }
    if (unused) {
        KiReleaseDispatcherLock(*h);
        ExFreePoolWithTag(unused, 0);
        *h = KiAcquireDispatcherLock();
    }
    return TRUE;
}

static void take_entry(PERESOURCE r, POWNER_ENTRY e, ULONG_PTR owner)
{
    e->OwnerThread = owner;
    e->TableSize = (e->TableSize & 7) | OWNER_ONE;
    r->ActiveEntries++;
    r->ActiveCount = 1;
}

/* Assign a real owner slot before waking each reader. Under pool pressure a
 * released slot serves the next blocked reader without polling. */
static void signal_grant(RES_WAITER *waiter)
{
    waiter->Event.Header.SignalState = 1;
    KiSignalWaiters(&waiter->Event.Header, 0);
}

static void grant_shared_waiters(PERESOURCE r)
{
    POWNER_ENTRY owner;
    while (r->SharedWaiters && (owner = find_free(r))) {
        RES_WAITER *w = ring_pop((PVOID *)&r->SharedWaiters);
        r->NumberOfSharedWaiters--;
        take_entry(r, owner, (ULONG_PTR)w->Thread);
        signal_grant(w);
    }
}

static void grant_exclusive_waiter(PERESOURCE r)
{
    RES_WAITER *w = ring_pop((PVOID *)&r->ExclusiveWaiters);
    r->NumberOfExclusiveWaiters--;
    r->Flag |= RES_EXCLUSIVE;
    take_entry(r, first_entry(r), (ULONG_PTR)w->Thread);
    signal_grant(w);
}

/*
 * one hold of the entry let go, under the lock. the last owner hands the resource on: the shared waiters first when it
 * was held exclusive, an exclusive waiter first when it was shared. a thread the entry kept a reference on is returned.
 */
static PVOID release_entry(PERESOURCE r, POWNER_ENTRY e)
{
    PVOID referenced = nullptr;
    e->TableSize -= OWNER_ONE;
    if (entry_count(e))
        return nullptr;
    if (e->TableSize & OWNER_REFERENCED)
        referenced = (PVOID)(e->OwnerThread & ~(ULONG_PTR)3);
    e->OwnerThread = 0;
    e->TableSize = 0;
    BOOLEAN exclusive = (r->Flag & RES_EXCLUSIVE) != 0;
    r->Flag &= ~RES_EXCLUSIVE;
    if (--r->ActiveEntries) {
        if (r->SharedWaiters && !r->ExclusiveWaiters)
            grant_shared_waiters(r);
        return referenced;
    }
    r->ActiveCount = 0;
    if (r->SharedWaiters && (exclusive || !r->ExclusiveWaiters))
        grant_shared_waiters(r);
    else if (r->ExclusiveWaiters)
        grant_exclusive_waiter(r);
    return referenced;
}

enum { SHARED_NORMAL, SHARED_STARVE, SHARED_WAIT_EXCLUSIVE };

/*
 * a shared hold: granted beside other shared owners unless a thread waits for it exclusive, which starving ignores. an
 * owner is granted again, but for the waiting kind with an exclusive waiter, and the exclusive owner always is.
 */
static BOOLEAN acquire_shared(PERESOURCE r, BOOLEAN wait, ULONG mode)
{
    PKTHREAD self = KiCurrentThread();
    ULONG64 h = KiAcquireDispatcherLock();
    BOOLEAN out_of_memory = FALSE;
    for (;;) {
        BOOLEAN exclusive = (r->Flag & RES_EXCLUSIVE) != 0;
        BOOLEAN queued_writer = r->NumberOfExclusiveWaiters != 0;
        POWNER_ENTRY owner = find_owner(r, (ULONG_PTR)self);
        if (owner && (exclusive || !queued_writer || mode != SHARED_WAIT_EXCLUSIVE)) {
            owner->TableSize += OWNER_ONE;
            KiReleaseDispatcherLock(h);
            return TRUE;
        }
        if (!exclusive && (!queued_writer || mode == SHARED_STARVE)) {
            POWNER_ENTRY slot = find_free(r);
            if (slot) {
                take_entry(r, slot, (ULONG_PTR)self);
                KiReleaseDispatcherLock(h);
                return TRUE;
            }
        } else if (!wait) {
            break;
        }

        /* Reserve room for all the queued readers before sleeping, so an
         * exclusive release can grant them together without allocating. */
        ULONG capacity = table_size(r);
        if (!capacity)
            capacity = 1;
        if (out_of_memory || r->ActiveEntries + r->NumberOfSharedWaiters < capacity)
            break;
        out_of_memory = !grow_table(r, &h);
    }
    if (!wait) {
        KiReleaseDispatcherLock(h);
        return FALSE;
    }
    RES_WAITER w;
    prepare_waiter(&w);
    r->ContentionCount++;
    r->NumberOfSharedWaiters++;
    ring_push((PVOID *)&r->SharedWaiters, &w);
    KiReleaseDispatcherLock(h);
    wait_for_grant(&w);
    return TRUE;
}

static BOOLEAN acquire_exclusive(PERESOURCE r, BOOLEAN wait)
{
    PKTHREAD self = KiCurrentThread();
    ULONG64 h = KiAcquireDispatcherLock();
    if (!r->ActiveEntries) {
        r->Flag |= RES_EXCLUSIVE;
        take_entry(r, first_entry(r), (ULONG_PTR)self);
        KiReleaseDispatcherLock(h);
        return TRUE;
    }
    if ((r->Flag & RES_EXCLUSIVE) && first_entry(r)->OwnerThread == (ULONG_PTR)self) {
        first_entry(r)->TableSize += OWNER_ONE;
        KiReleaseDispatcherLock(h);
        return TRUE;
    }
    if (!wait) {
        KiReleaseDispatcherLock(h);
        return FALSE;
    }
    RES_WAITER w;
    prepare_waiter(&w);
    r->ContentionCount++;
    r->NumberOfExclusiveWaiters++;
    ring_push((PVOID *)&r->ExclusiveWaiters, &w);
    KiReleaseDispatcherLock(h);
    wait_for_grant(&w);
    return TRUE;
}

static void release_for(PERESOURCE r, ULONG_PTR owner)
{
    ULONG64 h = KiAcquireDispatcherLock();
    POWNER_ENTRY e = (r->Flag & RES_EXCLUSIVE) ? first_entry(r) : find_owner(r, owner);
    if (!e || !owner || e->OwnerThread != owner || !r->ActiveEntries)
        KeBugCheckEx(RESOURCE_NOT_OWNED, (ULONG_PTR)r, owner, (ULONG_PTR)r->OwnerTable, 2);
    PVOID referenced = release_entry(r, e);
    KiReleaseDispatcherLock(h);
    if (referenced)
        ObfDereferenceObject(referenced);
}

/*
 * windows links every resource into a list of the system, which a pool block freed with a live resource in it would
 * leave dangling. nothing here walks the list, so each resource is a list of its own and only counted.
 */
static void initialize(PERESOURCE r, ULONG timeout)
{
    memset(r, 0, sizeof(*r));
    r->SystemResourcesList.Flink = r->SystemResourcesList.Blink = &r->SystemResourcesList;
    /* the deadlock timeout windows keeps in the high half of Reserved2, in periods of four seconds. */
    r->Reserved2 = (PVOID)((ULONG_PTR)timeout << 32);
}

NTSTATUS NTAPI ExInitializeResourceLite(PERESOURCE resource)
{
    initialize(resource, ~0u);
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI ExInitializeResourceLite2(PERESOURCE resource, ULONG timeout_ms)
{
    initialize(resource, timeout_ms == ~0u ? ~0u : (ULONG)(((ULONG64)timeout_ms + 3999) / 4000));
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI ExDeleteResourceLite(PERESOURCE resource)
{
    if (resource->OwnerTable)
        ExFreePoolWithTag(resource->OwnerTable, 0);
    resource->OwnerTable = nullptr;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI ExReinitializeResourceLite(PERESOURCE resource)
{
    ULONG64 h = KiAcquireDispatcherLock();
    ULONG size = table_size(resource) ? table_size(resource) : 1;
    for (ULONG i = 0; i < size; i++) {
        POWNER_ENTRY e = i ? &((POWNER_ENTRY)resource->OwnerTable)[i] : first_entry(resource);
        if (e->OwnerThread && (e->TableSize & OWNER_REFERENCED))
            ObDereferenceObjectDeferDelete((PVOID)(e->OwnerThread & ~(ULONG_PTR)3));
        e->OwnerThread = 0;
        e->TableSize = 0;
    }
    resource->ActiveCount = 0;
    resource->ActiveEntries = 0;
    resource->Flag &= ~RES_EXCLUSIVE;
    resource->ContentionCount = 0;
    resource->NumberOfSharedWaiters = 0;
    resource->NumberOfExclusiveWaiters = 0;
    resource->SharedWaiters = nullptr;
    resource->ExclusiveWaiters = nullptr;
    KiReleaseDispatcherLock(h);
    return STATUS_SUCCESS;
}

BOOLEAN NTAPI ExAcquireResourceExclusiveLite(PERESOURCE resource, BOOLEAN wait)
{
    return acquire_exclusive(resource, wait);
}

BOOLEAN NTAPI ExTryToAcquireResourceExclusiveLite(PERESOURCE resource)
{
    return ExAcquireResourceExclusiveLite(resource, FALSE);
}

BOOLEAN NTAPI ExAcquireResourceSharedLite(PERESOURCE resource, BOOLEAN wait)
{
    return acquire_shared(resource, wait, SHARED_NORMAL);
}

BOOLEAN NTAPI ExAcquireSharedStarveExclusive(PERESOURCE resource, BOOLEAN wait)
{
    return acquire_shared(resource, wait, SHARED_STARVE);
}

BOOLEAN NTAPI ExAcquireSharedWaitForExclusive(PERESOURCE resource, BOOLEAN wait)
{
    return acquire_shared(resource, wait, SHARED_WAIT_EXCLUSIVE);
}

void FASTCALL ExReleaseResourceLite(PERESOURCE resource)
{
    release_for(resource, (ULONG_PTR)KiCurrentThread());
}

void NTAPI ExReleaseResourceForThreadLite(PERESOURCE resource, ULONG_PTR thread)
{
    release_for(resource, thread);
}

/* the forms that enter a region return the win32 thread of the caller. */
static PVOID win32_thread(void)
{
    return KiCurrentThread()->Win32Thread;
}

PVOID NTAPI ExEnterCriticalRegionAndAcquireResourceExclusive(PERESOURCE resource)
{
    KeEnterCriticalRegion();
    ExAcquireResourceExclusiveLite(resource, TRUE);
    return win32_thread();
}

PVOID NTAPI ExEnterCriticalRegionAndAcquireResourceShared(PERESOURCE resource)
{
    KeEnterCriticalRegion();
    ExAcquireResourceSharedLite(resource, TRUE);
    return win32_thread();
}

PVOID NTAPI ExEnterCriticalRegionAndAcquireSharedWaitForExclusive(PERESOURCE resource)
{
    KeEnterCriticalRegion();
    ExAcquireSharedWaitForExclusive(resource, TRUE);
    return win32_thread();
}

void FASTCALL ExReleaseResourceAndLeaveCriticalRegion(PERESOURCE resource)
{
    ExReleaseResourceLite(resource);
    KeLeaveCriticalRegion();
}

/* the exclusive owner keeps its entry as a shared one, and the shared waiters come in beside it. */
void NTAPI ExConvertExclusiveToSharedLite(PERESOURCE resource)
{
    ULONG64 h = KiAcquireDispatcherLock();
    if ((resource->Flag & RES_EXCLUSIVE) && first_entry(resource)->OwnerThread == (ULONG_PTR)KiCurrentThread()) {
        resource->Flag &= ~RES_EXCLUSIVE;
        grant_shared_waiters(resource);
    }
    KiReleaseDispatcherLock(h);
}

BOOLEAN NTAPI ExIsResourceAcquiredExclusiveLite(PERESOURCE resource)
{
    return (resource->Flag & RES_EXCLUSIVE) && first_entry(resource)->OwnerThread == (ULONG_PTR)KiCurrentThread();
}

/* the holds of the caller, the exclusive ones too. */
ULONG NTAPI ExIsResourceAcquiredSharedLite(PERESOURCE resource)
{
    ULONG64 h = KiAcquireDispatcherLock();
    POWNER_ENTRY e = find_owner(resource, (ULONG_PTR)KiCurrentThread());
    ULONG count = e ? entry_count(e) : 0;
    KiReleaseDispatcherLock(h);
    return count;
}

ULONG NTAPI ExGetExclusiveWaiterCount(PERESOURCE resource)
{
    return resource->NumberOfExclusiveWaiters;
}

ULONG NTAPI ExGetSharedWaiterCount(PERESOURCE resource)
{
    return resource->NumberOfSharedWaiters;
}
