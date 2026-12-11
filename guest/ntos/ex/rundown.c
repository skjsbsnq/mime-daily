#include "../ntos.h"

/* Bit zero closes admission. Blocking waiters publish their stack events under
 * the dispatcher lock, which also serializes final release and notification. */
typedef struct {
    LIST_ENTRY Link;
    PEX_RUNDOWN_REF Ref;
    KEVENT Event;
} RUNDOWN_WAITER;

static LIST_ENTRY g_waiters = {&g_waiters, &g_waiters};
#define RUNDOWN_ACTIVE ((ULONG_PTR)1)
#define RUNDOWN_INC ((ULONG_PTR)2)

void NTAPI ExInitializeRundownProtection(PEX_RUNDOWN_REF ref)
{
    ref->Count = 0;
}

void NTAPI ExReInitializeRundownProtection(PEX_RUNDOWN_REF ref)
{
    __atomic_store_n(&ref->Count, 0, __ATOMIC_RELEASE);
}

BOOLEAN FASTCALL ExAcquireRundownProtectionEx(PEX_RUNDOWN_REF ref, ULONG count)
{
    ULONG_PTR v = __atomic_load_n(&ref->Count, __ATOMIC_RELAXED);
    for (;;) {
        if ((v & RUNDOWN_ACTIVE) || count > (~(ULONG_PTR)0 - v) / RUNDOWN_INC)
            return FALSE;
        if (__atomic_compare_exchange_n(&ref->Count, &v, v + (ULONG_PTR)count * RUNDOWN_INC, TRUE, __ATOMIC_ACQUIRE,
                                        __ATOMIC_RELAXED))
            return TRUE;
    }
}

BOOLEAN FASTCALL ExAcquireRundownProtection(PEX_RUNDOWN_REF ref)
{
    return ExAcquireRundownProtectionEx(ref, 1);
}

void FASTCALL ExReleaseRundownProtectionEx(PEX_RUNDOWN_REF ref, ULONG count)
{
    ULONG_PTR amount = (ULONG_PTR)count * RUNDOWN_INC;
    ULONG_PTR value = __atomic_load_n(&ref->Count, __ATOMIC_RELAXED);
    while (amount) {
        ASSERT((value & ~RUNDOWN_ACTIVE) >= amount);
        if (value == (amount | RUNDOWN_ACTIVE)) {
            ULONG64 lock = KiAcquireDispatcherLock();
            __atomic_fetch_sub(&ref->Count, amount, __ATOMIC_ACQ_REL);
            PLIST_ENTRY link = g_waiters.Flink;
            while (link != &g_waiters) {
                RUNDOWN_WAITER *waiter = CONTAINING_RECORD(link, RUNDOWN_WAITER, Link);
                link = link->Flink;
                if (waiter->Ref == ref) {
                    RemoveEntryList(&waiter->Link);
                    waiter->Event.Header.SignalState = 1;
                    KiSignalWaiters(&waiter->Event.Header, 0);
                }
            }
            KiReleaseDispatcherLock(lock);
            return;
        }
        if (__atomic_compare_exchange_n(&ref->Count, &value, value - amount, TRUE,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            return;
    }
}

void FASTCALL ExReleaseRundownProtection(PEX_RUNDOWN_REF ref)
{
    ExReleaseRundownProtectionEx(ref, 1);
}

/* no new reference is given from here on, and the call returns once the last one is let go. */
void FASTCALL ExWaitForRundownProtectionRelease(PEX_RUNDOWN_REF ref)
{
    RUNDOWN_WAITER waiter = {.Ref = ref};
    KeInitializeEvent(&waiter.Event, NotificationEvent, FALSE);
    ULONG64 lock = KiAcquireDispatcherLock();
    ULONG_PTR old = __atomic_fetch_or(&ref->Count, RUNDOWN_ACTIVE, __ATOMIC_ACQ_REL);
    if (old > RUNDOWN_ACTIVE)
        InsertTailList(&g_waiters, &waiter.Link);
    KiReleaseDispatcherLock(lock);
    if (old > RUNDOWN_ACTIVE)
        KeWaitForSingleObject(&waiter.Event, Executive, KernelMode, FALSE, nullptr);
}

void FASTCALL ExRundownCompleted(PEX_RUNDOWN_REF ref)
{
    __atomic_store_n(&ref->Count, RUNDOWN_ACTIVE, __ATOMIC_RELEASE);
}

/* A release may run on a different processor. Each stripe is a modular
 * acquire-minus-release balance. Closing freezes every stripe and combines
 * the balances under the dispatcher lock before a late release can proceed. */
typedef struct {
    ULONG_PTR Balance;
    UCHAR Pad[64 - sizeof(ULONG_PTR)];
} RUNDOWN_STRIPE;

struct _EX_RUNDOWN_REF_CACHE_AWARE {
    EX_RUNDOWN_REF Aggregate;
    ULONG Slots;
    BOOLEAN Owned, Closing;
    RUNDOWN_STRIPE Stripes[];
};

SIZE_T NTAPI ExSizeOfRundownProtectionCacheAware(void)
{
    return sizeof(EX_RUNDOWN_REF_CACHE_AWARE) + KeNumberProcessors * sizeof(RUNDOWN_STRIPE);
}

void NTAPI ExInitializeRundownProtectionCacheAware(PEX_RUNDOWN_REF_CACHE_AWARE ref, SIZE_T size)
{
    ASSERT(size >= sizeof(*ref) + sizeof(RUNDOWN_STRIPE));
    memset(ref, 0, size);
    SIZE_T capacity = (size - sizeof(*ref)) / sizeof(RUNDOWN_STRIPE);
    ref->Slots = capacity < KeNumberProcessors ? (ULONG)capacity : KeNumberProcessors;
}

PEX_RUNDOWN_REF_CACHE_AWARE NTAPI ExAllocateCacheAwareRundownProtection(POOL_TYPE pool, ULONG tag)
{
    SIZE_T size = ExSizeOfRundownProtectionCacheAware();
    PEX_RUNDOWN_REF_CACHE_AWARE ref = ExAllocatePoolWithTag(pool, size, tag);
    if (ref) {
        ExInitializeRundownProtectionCacheAware(ref, size);
        ref->Owned = TRUE;
    }
    return ref;
}

void NTAPI ExFreeCacheAwareRundownProtection(PEX_RUNDOWN_REF_CACHE_AWARE ref)
{
    if (ref && ref->Owned)
        ExFreePool(ref);
}

static BOOLEAN adjust_stripe(PEX_RUNDOWN_REF_CACHE_AWARE ref, ULONG_PTR amount)
{
    ULONG cpu = KeGetCurrentProcessorNumber();
    RUNDOWN_STRIPE *stripe = &ref->Stripes[cpu < ref->Slots ? cpu : 0];
    ULONG_PTR old = __atomic_load_n(&stripe->Balance, __ATOMIC_RELAXED);
    while (!(old & RUNDOWN_ACTIVE)) {
        if (__atomic_compare_exchange_n(&stripe->Balance, &old, old + amount, TRUE,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            return TRUE;
    }
    return FALSE;
}

BOOLEAN FASTCALL ExAcquireRundownProtectionCacheAwareEx(PEX_RUNDOWN_REF_CACHE_AWARE ref, ULONG count)
{
    return !__atomic_load_n(&ref->Closing, __ATOMIC_ACQUIRE) && adjust_stripe(ref, (ULONG_PTR)count * RUNDOWN_INC);
}

BOOLEAN FASTCALL ExAcquireRundownProtectionCacheAware(PEX_RUNDOWN_REF_CACHE_AWARE ref)
{
    return ExAcquireRundownProtectionCacheAwareEx(ref, 1);
}

void FASTCALL ExReleaseRundownProtectionCacheAwareEx(PEX_RUNDOWN_REF_CACHE_AWARE ref, ULONG count)
{
    if (!adjust_stripe(ref, 0 - (ULONG_PTR)count * RUNDOWN_INC)) {
        ULONG64 lock = KiAcquireDispatcherLock();
        ExReleaseRundownProtectionEx(&ref->Aggregate, count);
        KiReleaseDispatcherLock(lock);
    }
}

void FASTCALL ExReleaseRundownProtectionCacheAware(PEX_RUNDOWN_REF_CACHE_AWARE ref)
{
    ExReleaseRundownProtectionCacheAwareEx(ref, 1);
}

void FASTCALL ExWaitForRundownProtectionReleaseCacheAware(PEX_RUNDOWN_REF_CACHE_AWARE ref)
{
    ULONG64 lock = KiAcquireDispatcherLock();
    if (!__atomic_exchange_n(&ref->Closing, TRUE, __ATOMIC_ACQ_REL)) {
        ULONG_PTR total = 0;
        for (ULONG i = 0; i < ref->Slots; i++)
            total += __atomic_fetch_or(&ref->Stripes[i].Balance, RUNDOWN_ACTIVE, __ATOMIC_ACQ_REL);
        __atomic_store_n(&ref->Aggregate.Count, total | RUNDOWN_ACTIVE, __ATOMIC_RELEASE);
    }
    KiReleaseDispatcherLock(lock);
    ExWaitForRundownProtectionRelease(&ref->Aggregate);
}

void FASTCALL ExRundownCompletedCacheAware(PEX_RUNDOWN_REF_CACHE_AWARE ref)
{
    /* The caller has already drained the object. Close admission until reinitialization. */
    __atomic_store_n(&ref->Closing, TRUE, __ATOMIC_RELEASE);
    ExRundownCompleted(&ref->Aggregate);
}

void FASTCALL ExReInitializeRundownProtectionCacheAware(PEX_RUNDOWN_REF_CACHE_AWARE ref)
{
    for (ULONG i = 0; i < ref->Slots; i++)
        __atomic_store_n(&ref->Stripes[i].Balance, 0, __ATOMIC_RELAXED);
    ExReInitializeRundownProtection(&ref->Aggregate);
    __atomic_store_n(&ref->Closing, FALSE, __ATOMIC_RELEASE);
}
