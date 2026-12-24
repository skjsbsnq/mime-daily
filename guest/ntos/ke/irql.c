/*
 * irql, spin locks and fast mutexes.
 *
 * irql up to DISPATCH_LEVEL is a per processor software value that only
 * defers dispatching and dpcs. higher levels also mask interrupts.
 */
#include "../ntos.h"

KIRQL NTAPI KeGetCurrentIrql(void)
{
    return KiCurrentIrql();
}

/*
 * code below dispatch level can be preempted and moved to another processor, so the level is read and written with
 * interrupts off: otherwise a move between the two raises the processor the thread left.
 */
KIRQL NTAPI KfRaiseIrql(KIRQL irql)
{
    ULONG64 state = KiDisableInterrupts();
    PKPCR pcr = KeGetPcr();
    KIRQL old = pcr->Irql;
    if (irql < old)
        KeBugCheckEx(0x00000009, old, irql, 0, 0); /* IRQL_NOT_GREATER_OR_EQUAL. */
    pcr->Irql = irql;
    if (irql > DISPATCH_LEVEL && old <= DISPATCH_LEVEL)
        pcr->SavedInterruptState = state;
    else
        KiRestoreInterrupts(state);
    return old;
}

KIRQL NTAPI KeRaiseIrqlToDpcLevel(void)
{
    return KfRaiseIrql(DISPATCH_LEVEL);
}

void NTAPI KeLowerIrql(KIRQL irql)
{
    ULONG64 state = KiDisableInterrupts();
    PKPCR pcr = KeGetPcr();
    KIRQL old = pcr->Irql;
    if (irql > old)
        KeBugCheckEx(0x0000000A, old, irql, 0, 0); /* IRQL_NOT_LESS_OR_EQUAL. */
    pcr->Irql = irql;
    if (old > DISPATCH_LEVEL && irql <= DISPATCH_LEVEL)
        KiRestoreInterrupts(pcr->SavedInterruptState);
    else if (old <= DISPATCH_LEVEL)
        KiRestoreInterrupts(state);
    if (irql < DISPATCH_LEVEL && (pcr->CurrentPrcb->DpcPending || pcr->CurrentPrcb->DispatchPending) &&
        KiInterruptsEnabled())
        KiDispatchPendingWork();
    if (irql == PASSIVE_LEVEL && KiInterruptsEnabled() && !KeGetCurrentPrcb()->DispatcherDepth) {
        PKTHREAD thread = KiCurrentThread();
        if (thread && KiHasDeliverableKernelApc(thread))
            KiDeliverApcs(KernelMode, nullptr);
    }
}

/* spin locks: the kernel lock already excludes other processors, raising irql covers this one. */
KIRQL NTAPI KeAcquireSpinLockRaiseToDpc(PKSPIN_LOCK lock)
{
    KIRQL old = KfRaiseIrql(DISPATCH_LEVEL);
    *lock = 1;
    return old;
}

void NTAPI KeReleaseSpinLock(PKSPIN_LOCK lock, KIRQL irql)
{
    *lock = 0;
    KeLowerIrql(irql);
}

void NTAPI KeAcquireSpinLockAtDpcLevel(PKSPIN_LOCK lock)
{
    *lock = 1;
}

void NTAPI KeReleaseSpinLockFromDpcLevel(PKSPIN_LOCK lock)
{
    *lock = 0;
}

void NTAPI KeEnterCriticalRegion(void)
{
    KiCurrentThread()->KernelApcDisable--;
}

void NTAPI KeLeaveCriticalRegion(void)
{
    PKTHREAD t = KiCurrentThread();
    if (++t->KernelApcDisable == 0 && t->KernelApcPending && KeGetPcr()->Irql == PASSIVE_LEVEL)
        KiDeliverApcs(KernelMode, nullptr);
}

void NTAPI KeEnterGuardedRegion(void)
{
    KiCurrentThread()->SpecialApcDisable--;
}

void NTAPI KeLeaveGuardedRegion(void)
{
    PKTHREAD t = KiCurrentThread();
    if (++t->SpecialApcDisable == 0 && t->KernelApcPending && KeGetPcr()->Irql == PASSIVE_LEVEL)
        KiDeliverApcs(KernelMode, nullptr);
}

/* fast mutexes are a count backed by a synchronization event. */
void NTAPI ExInitializeFastMutex(PFAST_MUTEX mutex)
{
    mutex->Count = 1;
    mutex->Owner = nullptr;
    mutex->Contention = 0;
    KeInitializeEvent(&mutex->Event, SynchronizationEvent, FALSE);
}

void FASTCALL ExAcquireFastMutexUnsafe(PFAST_MUTEX mutex)
{
    PKTHREAD self = KiCurrentThread();
    if (mutex->Owner == self)
        KeBugCheckEx(0x000000E5, (ULONG_PTR)mutex, 0, 0, 0); /* recursive acquisition. */
    if (__atomic_sub_fetch(&mutex->Count, 1, __ATOMIC_ACQUIRE) != 0) {
        mutex->Contention++;
        while (KeWaitForSingleObject(&mutex->Event, WrFastMutex, KernelMode, FALSE, nullptr) != STATUS_WAIT_0)
            ;
    }
    mutex->Owner = self;
}

void FASTCALL ExReleaseFastMutexUnsafe(PFAST_MUTEX mutex)
{
    mutex->Owner = nullptr;
    if (__atomic_add_fetch(&mutex->Count, 1, __ATOMIC_RELEASE) != 1)
        KeSetEvent(&mutex->Event, 0, FALSE);
}

void FASTCALL ExAcquireFastMutex(PFAST_MUTEX mutex)
{
    KeEnterCriticalRegion();
    ExAcquireFastMutexUnsafe(mutex);
}

void FASTCALL ExReleaseFastMutex(PFAST_MUTEX mutex)
{
    ExReleaseFastMutexUnsafe(mutex);
    KeLeaveCriticalRegion();
}

void NTAPI KeInitializeGuardedMutex(PKGUARDED_MUTEX mutex)
{
    ExInitializeFastMutex(mutex);
}

void NTAPI KeAcquireGuardedMutex(PKGUARDED_MUTEX mutex)
{
    KeEnterGuardedRegion();
    ExAcquireFastMutexUnsafe(mutex);
}

void NTAPI KeReleaseGuardedMutex(PKGUARDED_MUTEX mutex)
{
    ExReleaseFastMutexUnsafe(mutex);
    KeLeaveGuardedRegion();
}

/* A contended word points at the oldest waiter. The head holds the number
 * of remaining shared owners and the FIFO tail until they hand off. */
typedef struct _EX_PUSH_LOCK_WAIT_BLOCK {
    struct _EX_PUSH_LOCK_WAIT_BLOCK *Next, *Tail;
    ULONG_PTR Readers;
    BOOLEAN Shared;
    KEVENT Event;
} __attribute__((aligned(16))) EX_PUSH_LOCK_WAIT_BLOCK;

#define PUSH_WAITING 2
#define PUSH_SHARED_INC ((ULONG_PTR)16)

void NTAPI ExInitializePushLock(PEX_PUSH_LOCK lock)
{
    lock->Value = 0;
}

static BOOLEAN try_push(PEX_PUSH_LOCK lock, BOOLEAN shared, ULONG_PTR *value)
{
    for (;;) {
        if (*value && (!shared || (*value & PUSH_WAITING) || *value == 1))
            return FALSE;
        ULONG_PTR next = shared ? (*value | 1) + PUSH_SHARED_INC : 1;
        if (__atomic_compare_exchange_n(&lock->Value, value, next, FALSE, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return TRUE;
    }
}

static void acquire_push(PEX_PUSH_LOCK lock, BOOLEAN shared)
{
    ULONG_PTR value = __atomic_load_n(&lock->Value, __ATOMIC_RELAXED);
    if (try_push(lock, shared, &value))
        return;
    EX_PUSH_LOCK_WAIT_BLOCK waiter = {.Shared = shared};
    waiter.Tail = &waiter;
    KeInitializeEvent(&waiter.Event, SynchronizationEvent, FALSE);
    ULONG64 state = KiAcquireDispatcherLock();
    value = __atomic_load_n(&lock->Value, __ATOMIC_ACQUIRE);
    for (;;) {
        if (try_push(lock, shared, &value)) {
            KiReleaseDispatcherLock(state);
            return;
        }
        if (value & PUSH_WAITING) {
            EX_PUSH_LOCK_WAIT_BLOCK *head = (PVOID)(value & ~(ULONG_PTR)15);
            head->Tail->Next = &waiter;
            head->Tail = &waiter;
            break;
        }
        waiter.Readers = value >> 4;
        if (__atomic_compare_exchange_n(&lock->Value, &value, (ULONG_PTR)&waiter | 3, FALSE,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            break;
    }
    KiReleaseDispatcherLock(state);
    while (KeWaitForSingleObject(&waiter.Event, Executive, KernelMode, FALSE, nullptr) != STATUS_WAIT_0)
        ;
}

static void release_push(PEX_PUSH_LOCK lock, BOOLEAN shared)
{
    ULONG_PTR value = __atomic_load_n(&lock->Value, __ATOMIC_ACQUIRE);
    while (!(value & PUSH_WAITING)) {
        ULONG_PTR next = shared && value > (PUSH_SHARED_INC | 1) ? value - PUSH_SHARED_INC : 0;
        if (__atomic_compare_exchange_n(&lock->Value, &value, next, FALSE, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
            return;
    }
    ULONG64 state = KiAcquireDispatcherLock();
    value = __atomic_load_n(&lock->Value, __ATOMIC_ACQUIRE);
    EX_PUSH_LOCK_WAIT_BLOCK *head = (PVOID)(value & ~(ULONG_PTR)15);
    if (shared && --head->Readers) {
        KiReleaseDispatcherLock(state);
        return;
    }
    EX_PUSH_LOCK_WAIT_BLOCK *rest = head->Next;
    ULONG_PTR readers = 0;
    if (head->Shared) {
        readers = 1;
        while (rest && rest->Shared) {
            ++readers;
            rest = rest->Next;
        }
    }
    ULONG_PTR next = readers * PUSH_SHARED_INC + 1;
    if (rest) {
        rest->Readers = readers;
        rest->Tail = head->Tail;
        next = (ULONG_PTR)rest | 3;
    }
    __atomic_store_n(&lock->Value, next, __ATOMIC_RELEASE);
    while (head != rest) {
        EX_PUSH_LOCK_WAIT_BLOCK *woken = head;
        head = head->Next;
        woken->Event.Header.SignalState = 1;
        KiSignalWaiters(&woken->Event.Header, 0);
    }
    KiReleaseDispatcherLock(state);
}

void FASTCALL ExfAcquirePushLockExclusive(PEX_PUSH_LOCK lock)
{
    acquire_push(lock, FALSE);
}

void FASTCALL ExfReleasePushLockExclusive(PEX_PUSH_LOCK lock)
{
    release_push(lock, FALSE);
}

void FASTCALL ExfAcquirePushLockShared(PEX_PUSH_LOCK lock)
{
    acquire_push(lock, TRUE);
}

void FASTCALL ExfReleasePushLockShared(PEX_PUSH_LOCK lock)
{
    release_push(lock, TRUE);
}
