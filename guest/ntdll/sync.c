/*
 * critical sections, slim reader/writer locks, condition variables,
 * one-time initialization and interlocked singly linked lists.
 */
#include "ntdll_private.h"

BOOLEAN NTAPI RtlDllShutdownInProgress(void);

/* ------------------------------------------------------------------ critical sections */

/*
 * LockCount is -1 when free and counts the owner plus waiters otherwise.
 * contended threads spin a while, then sleep on an auto-reset event created
 * on first need. without a spin count, a section spins as long as windows'
 * heap and c library locks do: most holds are shorter than a kernel round
 * trip.
 */
#define DEFAULT_SPIN 4000
static void drop_cs_reference(PRTL_CRITICAL_SECTION cs, BOOLEAN cancel);

static HANDLE get_event(PRTL_CRITICAL_SECTION cs)
{
    HANDLE ev = __atomic_load_n(&cs->LockSemaphore, __ATOMIC_ACQUIRE);
    if (ev)
        return ev;
    HANDLE fresh;
    NTSTATUS status = NtCreateEvent(&fresh, EVENT_ALL_ACCESS, nullptr, SynchronizationEvent, FALSE);
    if (!NT_SUCCESS(status)) {
        ev = __atomic_load_n(&cs->LockSemaphore, __ATOMIC_ACQUIRE);
        if (ev)
            return ev;
        RtlRaiseStatus(status);
    }
    HANDLE expected = nullptr;
    if (!__atomic_compare_exchange_n(&cs->LockSemaphore, &expected, fresh, FALSE, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE)) {
        NtClose(fresh);
        return expected;
    }
    return fresh;
}

/*
 * like windows 11: DebugInfo is -1 unless the process asks for it with a flag or a global flag. the spin count
 * is 24 bits with the section flags above. a single processor never spins, otherwise the default is 2000.
 * crash reporters follow DebugInfo of the loader and PEB sections when it is a pointer and skip -1. a null there
 * showed up as an unreadable range at address 0 in every minidump.
 */
#define CS_DEFAULT_SPIN 0x20007D0
#define CS_NOT_A_POINTER ((PRTL_CRITICAL_SECTION_DEBUG)(LONG_PTR)-1)

static LIST_ENTRY g_cs_list = {&g_cs_list, &g_cs_list};
static RTL_SRWLOCK g_cs_list_lock;

#ifndef _WIN64
/* Best-effort diagnostic: no heap allocation on the heap lock's contention path and no links to a stack that
 * can disappear on NtTerminateThread. A hash collision can hide an edge, but cannot report the wrong waiter. */
static DECLSPEC_ALIGN(8) ULONG64 g_cs_waits[1024];

static ULONG64 *wait_slot(HANDLE tid)
{
    return &g_cs_waits[((ULONG_PTR)tid >> 2) % RTL_NUMBER_OF(g_cs_waits)];
}

HANDLE NTAPI MimeGetCriticalSectionOwner(HANDLE tid, HANDLE event)
{
    ULONG64 *slot = wait_slot(tid);
    ULONG64 wait = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    PVOID section = (PVOID)(ULONG_PTR)(wait >> 32);
    if ((ULONG)wait != (ULONG_PTR)tid || !section)
        return nullptr;
    RTL_CRITICAL_SECTION cs;
    SIZE_T read;
    if (!NT_SUCCESS(NtReadVirtualMemory(NtCurrentProcess(), section, &cs, sizeof(cs), &read)) ||
        read != sizeof(cs) || cs.LockSemaphore != event || cs.LockCount <= 0 || cs.RecursionCount <= 0 ||
        __atomic_load_n(slot, __ATOMIC_ACQUIRE) != wait)
        return nullptr;
    return cs.OwningThread;
}
#endif

/* linked in the process list. without memory the section simply gets none. */
static void add_debug_info(PRTL_CRITICAL_SECTION cs)
{
    PRTL_CRITICAL_SECTION_DEBUG debug = RtlAllocateHeap(NtCurrentPeb()->ProcessHeap, HEAP_ZERO_MEMORY, sizeof(*debug));
    if (!debug) {
        cs->SpinCount |= RTL_CRITICAL_SECTION_FLAG_NO_DEBUG_INFO;
        return;
    }
    debug->Type = (cs->SpinCount & RTL_CRITICAL_SECTION_FLAG_RESOURCE_TYPE) ? 1 : 0;
    debug->CriticalSection = cs;
    debug->Identifier = 0x4353;
    RtlAcquireSRWLockExclusive(&g_cs_list_lock);
    InsertTailList(&g_cs_list, &debug->ProcessLocksList);
    RtlReleaseSRWLockExclusive(&g_cs_list_lock);
    cs->DebugInfo = debug;
}

static void initialize(PRTL_CRITICAL_SECTION cs, ULONG_PTR spin_count)
{
    cs->LockCount = -1;
    cs->RecursionCount = 0;
    cs->OwningThread = nullptr;
    cs->LockSemaphore = nullptr;
    cs->SpinCount = NtCurrentPeb()->NumberOfProcessors <= 1 ? (spin_count & 0xFF000000) : spin_count;
    cs->DebugInfo = CS_NOT_A_POINTER;
}

NTDLL_EXPORT NTSTATUS NTAPI RtlInitializeCriticalSectionEx(PRTL_CRITICAL_SECTION cs, ULONG spin, ULONG flags)
{
    if ((flags & 0xE0000000) || (flags & (RTL_CRITICAL_SECTION_FLAG_NO_DEBUG_INFO | RTL_CRITICAL_SECTION_FLAG_FORCE_DEBUG_INFO)) ==
                                    (RTL_CRITICAL_SECTION_FLAG_NO_DEBUG_INFO | RTL_CRITICAL_SECTION_FLAG_FORCE_DEBUG_INFO))
        return STATUS_INVALID_PARAMETER_3;
    if (spin & 0xFF000000)
        return STATUS_INVALID_PARAMETER_2;
    /* a statically initialized, all zero section is left as is. */
    if (flags & RTL_CRITICAL_SECTION_FLAG_STATIC_INIT)
        return STATUS_SUCCESS;
    ULONG_PTR count = (flags & RTL_CRITICAL_SECTION_FLAG_DYNAMIC_SPIN) || !spin ? CS_DEFAULT_SPIN : spin;
    initialize(cs, count | (flags & (RTL_CRITICAL_SECTION_FLAG_NO_DEBUG_INFO | RTL_CRITICAL_SECTION_FLAG_RESOURCE_TYPE)));
    if (flags & RTL_CRITICAL_SECTION_FLAG_FORCE_DEBUG_INFO)
        add_debug_info(cs);
    return STATUS_SUCCESS;
}

NTDLL_EXPORT NTSTATUS NTAPI RtlInitializeCriticalSectionAndSpinCount(PRTL_CRITICAL_SECTION cs, ULONG spin)
{
    initialize(cs, (spin & 0x00FFFFFF) ? (spin & 0x00FFFFFF) : CS_DEFAULT_SPIN);
    return STATUS_SUCCESS;
}

NTDLL_EXPORT NTSTATUS NTAPI RtlInitializeCriticalSection(PRTL_CRITICAL_SECTION cs)
{
    initialize(cs, CS_DEFAULT_SPIN);
    return STATUS_SUCCESS;
}

/* only the low 24 bits change, the flags above stay. a single processor keeps only the flags. */
NTDLL_EXPORT ULONG NTAPI RtlSetCriticalSectionSpinCount(PRTL_CRITICAL_SECTION cs, ULONG spin)
{
    ULONG old = (ULONG)cs->SpinCount;
    ULONG updated = old ^ ((spin ^ old) & 0x00FFFFFF);
    cs->SpinCount = NtCurrentPeb()->NumberOfProcessors == 1 ? (updated & 0xFF000000) : updated;
    return old & 0x00FFFFFF;
}

NTDLL_EXPORT NTSTATUS NTAPI RtlDeleteCriticalSection(PRTL_CRITICAL_SECTION cs)
{
    NTSTATUS status = STATUS_SUCCESS;
    if ((ULONG_PTR)cs->LockSemaphore - 1 <= (ULONG_PTR)-3)
        status = NtClose(cs->LockSemaphore);
    PRTL_CRITICAL_SECTION_DEBUG debug = cs->DebugInfo;
    if ((ULONG_PTR)debug - 1 <= (ULONG_PTR)-3) {
        RtlAcquireSRWLockExclusive(&g_cs_list_lock);
        if (debug->ProcessLocksList.Flink)
            RemoveEntryList(&debug->ProcessLocksList);
        RtlReleaseSRWLockExclusive(&g_cs_list_lock);
        /* a never initialized section has no heap block behind it. */
        if (!(cs->SpinCount & RTL_CRITICAL_SECTION_FLAG_STATIC_INIT))
            RtlFreeHeap(NtCurrentPeb()->ProcessHeap, 0, debug);
    }
    cs->DebugInfo = nullptr;
    cs->LockCount = 0;
    cs->RecursionCount = 0;
    cs->OwningThread = nullptr;
    cs->LockSemaphore = nullptr;
    cs->SpinCount = 0;
    return status;
}

NTDLL_EXPORT NTSTATUS NTAPI RtlEnterCriticalSection(PRTL_CRITICAL_SECTION cs)
{
    HANDLE self = NtCurrentThreadId();
    if (cs->OwningThread == self) {
        cs->RecursionCount++;
        return STATUS_SUCCESS;
    }
    ULONG spin = (ULONG)cs->SpinCount & 0x00FFFFFF;
    if ((!spin || (cs->SpinCount & RTL_CRITICAL_SECTION_FLAG_DYNAMIC_SPIN)) && NtCurrentPeb()->NumberOfProcessors > 1)
        spin = DEFAULT_SPIN;
    for (; spin; spin--) {
        LONG expected = -1;
        if (__atomic_load_n(&cs->LockCount, __ATOMIC_RELAXED) == -1 &&
            __atomic_compare_exchange_n(&cs->LockCount, &expected, 0, FALSE, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            goto owned;
        YieldProcessor();
    }
    LONG expected = -1;
    if (!__atomic_compare_exchange_n(&cs->LockCount, &expected, 0, FALSE, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        /* A contended lock during process detach must not hold ExitProcess open. The loader is already
         * detaching, so RtlExitUserProcess skips callbacks; the kernel retains the original process exit status. */
        if (RtlDllShutdownInProgress())
            RtlExitUserProcess(STATUS_SUCCESS);
        /* Publish the event before counting a waiter. Creation can raise. */
        HANDLE event = get_event(cs);
        if (__atomic_add_fetch(&cs->LockCount, 1, __ATOMIC_ACQ_REL) == 0)
            goto owned;
#ifndef _WIN64
        ULONG64 *slot = wait_slot(self);
        ULONG64 wait = ((ULONG64)(ULONG_PTR)cs << 32) | (ULONG_PTR)self;
        __atomic_store_n(slot, wait, __ATOMIC_RELEASE);
#endif
        NTSTATUS status = NtWaitForSingleObject(event, FALSE, nullptr);
#ifndef _WIN64
        __atomic_compare_exchange_n(slot, &wait, 0, FALSE, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
#endif
        if (status != STATUS_WAIT_0) {
            drop_cs_reference(cs, TRUE);
            RtlRaiseStatus(NT_SUCCESS(status) ? STATUS_UNSUCCESSFUL : status);
        }
    }
owned:
    cs->OwningThread = self;
    cs->RecursionCount = 1;
    return STATUS_SUCCESS;
}

NTDLL_EXPORT BOOLEAN NTAPI RtlTryEnterCriticalSection(PRTL_CRITICAL_SECTION cs)
{
    HANDLE self = NtCurrentThreadId();
    if (cs->OwningThread == self) {
        cs->RecursionCount++;
        return TRUE;
    }
    LONG expected = -1;
    if (!__atomic_compare_exchange_n(&cs->LockCount, &expected, 0, FALSE, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return FALSE;
    cs->OwningThread = self;
    cs->RecursionCount = 1;
    return TRUE;
}

NTDLL_EXPORT NTSTATUS NTAPI RtlLeaveCriticalSection(PRTL_CRITICAL_SECTION cs)
{
    /* Windows' fast path checks --RecursionCount != 0 (dec + jnz), so an unbalanced extra
     * LeaveCriticalSection on an unowned section never underflows LockCount below -1 and
     * cannot wedge subsequent EnterCriticalSection callers. Guard RecursionCount <= 0 here
     * to keep both RecursionCount and LockCount intact. */
    if (cs->RecursionCount <= 0)
        return STATUS_SUCCESS;
    if (--cs->RecursionCount > 0)
        return STATUS_SUCCESS;
    cs->OwningThread = nullptr;
    LONG expected = 0;
    /* On contention, acquire the event published before the waiter increment. */
    if (!__atomic_compare_exchange_n(&cs->LockCount, &expected, -1, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        drop_cs_reference(cs, FALSE);
    return STATUS_SUCCESS;
}

NTDLL_EXPORT ULONG NTAPI RtlIsCriticalSectionLocked(PRTL_CRITICAL_SECTION cs)
{
    return cs->RecursionCount != 0;
}

NTDLL_EXPORT ULONG NTAPI RtlIsCriticalSectionLockedByThread(PRTL_CRITICAL_SECTION cs)
{
    return cs->OwningThread == NtCurrentThreadId() && cs->RecursionCount;
}

/* ------------------------------------------------------------------ wait on address */

/*
 * like windows, waiters park in a table keyed by address: a waker unlinks
 * them and alerts each by thread id, so only a wake that finds a waiter
 * enters the kernel. the kernel keeps an alert sent before its thread
 * sleeps, the extra wake it may cause later is allowed.
 */
typedef struct ADDRESS_WAITER {
    struct ADDRESS_WAITER *Next;
    const volatile void *Address;
    HANDLE Thread;
    volatile LONG Queued;
} ADDRESS_WAITER;

#define WAIT_BUCKETS 128
#define BUCKET_WAIT_NODES 32
#define OVERFLOW_WAIT_NODES 256

static struct {
    volatile LONG Lock;
    volatile LONG HandoffLock;
    BOOLEAN Ready;
    ADDRESS_WAITER *Head;
    ADDRESS_WAITER *Free;
} __attribute__((aligned(64))) g_wait_buckets[WAIT_BUCKETS];

/*
 * the nodes of waiting threads are kept apart from their stacks: a thread that is ended while it waits, as ExitProcess ends
 * the others before the libraries are told, leaves its node in the list, and the stack it was on is gone by then. the pool is
 * not given back, a node that is left over only costs a useless alert of a thread that is gone.
 */
static ADDRESS_WAITER g_bucket_nodes[WAIT_BUCKETS][BUCKET_WAIT_NODES];
static ADDRESS_WAITER g_overflow_nodes[OVERFLOW_WAIT_NODES];
static ADDRESS_WAITER *g_free_overflow;
static volatile LONG g_overflow_lock;
static BOOLEAN g_overflow_ready;

static void bucket_lock(volatile LONG *lock);
static void bucket_unlock(volatile LONG *lock);

static ADDRESS_WAITER *take_overflow_node(void)
{
    bucket_lock(&g_overflow_lock);
    if (!g_overflow_ready) {
        for (ULONG i = 0; i < OVERFLOW_WAIT_NODES; i++) {
            g_overflow_nodes[i].Next = g_free_overflow;
            g_free_overflow = &g_overflow_nodes[i];
        }
        g_overflow_ready = TRUE;
    }
    ADDRESS_WAITER *node = g_free_overflow;
    if (node)
        g_free_overflow = node->Next;
    bucket_unlock(&g_overflow_lock);
    return node;
}

static void give_overflow_node(ADDRESS_WAITER *node)
{
    bucket_lock(&g_overflow_lock);
    node->Next = g_free_overflow;
    g_free_overflow = node;
    bucket_unlock(&g_overflow_lock);
}

static ADDRESS_WAITER *take_bucket_node_locked(ULONG b, BOOLEAN *owned)
{
    if (!g_wait_buckets[b].Ready) {
        for (ULONG i = 0; i < BUCKET_WAIT_NODES; i++) {
            g_bucket_nodes[b][i].Next = g_wait_buckets[b].Free;
            g_wait_buckets[b].Free = &g_bucket_nodes[b][i];
        }
        g_wait_buckets[b].Ready = TRUE;
    }
    ADDRESS_WAITER *node = g_wait_buckets[b].Free;
    *owned = node != nullptr;
    if (node) {
        g_wait_buckets[b].Free = node->Next;
        return node;
    }
    return take_overflow_node();
}

static ULONG bucket_of(const volatile void *address)
{
    return (ULONG)(((ULONG_PTR)address * 0x9E3779B97F4A7C15ull) >> 57) % WAIT_BUCKETS;
}

/* held for a few instructions, a preempted owner gets the processor back by yielding. */
static void bucket_lock(volatile LONG *lock)
{
    ULONG spins = 0;
    while (__atomic_exchange_n(lock, 1, __ATOMIC_SEQ_CST)) {
        while (__atomic_load_n(lock, __ATOMIC_RELAXED)) {
            if (++spins < 128 || !USER_SHARED_DATA->MimeReadyThreads) {
                YieldProcessor();
            } else {
                spins = 0;
                NtYieldExecution();
            }
        }
    }
}

static void bucket_unlock(volatile LONG *lock)
{
    __atomic_store_n(lock, 0, __ATOMIC_RELEASE);
}

/* Serialize a contended release with cancellation of the last waiter. If the
 * owner already signaled, consume that grant or pass it to a new waiter. */
static void drop_cs_reference(PRTL_CRITICAL_SECTION cs, BOOLEAN cancel)
{
    volatile LONG *lock = &g_wait_buckets[bucket_of(cs)].HandoffLock;
    bucket_lock(lock);
    HANDLE event = __atomic_load_n(&cs->LockSemaphore, __ATOMIC_ACQUIRE);
    NTSTATUS status = STATUS_SUCCESS;
    LONG signal = !cancel;
    if (cancel && !__atomic_load_n(&cs->LockCount, __ATOMIC_ACQUIRE))
        status = NtResetEvent(event, &signal);
    if (__atomic_sub_fetch(&cs->LockCount, 1, __ATOMIC_RELEASE) >= 0 && signal)
        status = NtSetEvent(event, nullptr);
    bucket_unlock(lock);
    if (!NT_SUCCESS(status))
        RtlRaiseStatus(status);
}

static BOOLEAN same_value(const volatile void *address, const void *compare, SIZE_T size)
{
    switch (size) {
    case 1:
        return *(const volatile UCHAR *)address == *(const UCHAR *)compare;
    case 2:
        return *(const volatile USHORT *)address == *(const USHORT *)compare;
    case 4:
        return *(const volatile ULONG *)address == *(const ULONG *)compare;
    default:
        return *(const volatile ULONG64 *)address == *(const ULONG64 *)compare;
    }
}

NTDLL_EXPORT NTSTATUS NTAPI RtlWaitOnAddress(const void *address, const void *compare, SIZE_T size,
                                             const LARGE_INTEGER *timeout)
{
    if (size != 1 && size != 2 && size != 4 && size != 8)
        return STATUS_INVALID_PARAMETER;
    BOOLEAN owned;
    ULONG b = bucket_of(address);
    bucket_lock(&g_wait_buckets[b].Lock);
    ADDRESS_WAITER *w = take_bucket_node_locked(b, &owned);
    if (!w) {
        bucket_unlock(&g_wait_buckets[b].Lock);
        if (!same_value(address, compare, size))
            return STATUS_SUCCESS;
        return timeout && !timeout->QuadPart ? STATUS_TIMEOUT : STATUS_NO_MEMORY;
    }
    *w = (ADDRESS_WAITER){g_wait_buckets[b].Head, address, NtCurrentThreadId(), 1};
    /* queue before comparing: a waker stores the value, then looks for waiters. */
    g_wait_buckets[b].Head = w;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (!same_value(address, compare, size)) {
        g_wait_buckets[b].Head = w->Next;
        if (owned) {
            w->Next = g_wait_buckets[b].Free;
            g_wait_buckets[b].Free = w;
        }
        bucket_unlock(&g_wait_buckets[b].Lock);
        if (!owned)
            give_overflow_node(w);
        return STATUS_SUCCESS;
    }
    bucket_unlock(&g_wait_buckets[b].Lock);

    NTSTATUS status = STATUS_TIMEOUT;
    if (!timeout || timeout->QuadPart)
        status = NtWaitForAlertByThreadId((PVOID)address, (PLARGE_INTEGER)timeout);
    if (__atomic_load_n(&w->Queued, __ATOMIC_ACQUIRE) || owned) {
        bucket_lock(&g_wait_buckets[b].Lock);
        if (__atomic_load_n(&w->Queued, __ATOMIC_RELAXED)) {
            for (ADDRESS_WAITER **p = &g_wait_buckets[b].Head; *p; p = &(*p)->Next) {
                if (*p == w) {
                    *p = w->Next;
                    break;
                }
            }
        }
        if (owned) {
            w->Next = g_wait_buckets[b].Free;
            g_wait_buckets[b].Free = w;
        }
        bucket_unlock(&g_wait_buckets[b].Lock);
    }
    if (!owned)
        give_overflow_node(w);
    return status == STATUS_ALERTED ? STATUS_SUCCESS : status;
}

static void wake_address(const void *address, BOOLEAN all)
{
    ULONG b = bucket_of(address);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&g_wait_buckets[b].Head, __ATOMIC_RELAXED))
        return;
    HANDLE threads[64];
    for (;;) {
        ULONG count = 0;
        bucket_lock(&g_wait_buckets[b].Lock);
        ADDRESS_WAITER **p = &g_wait_buckets[b].Head;
        while (*p && count < RTL_NUMBER_OF(threads)) {
            ADDRESS_WAITER *w = *p;
            if (w->Address != address) {
                p = &w->Next;
                continue;
            }
            *p = w->Next;
            threads[count++] = w->Thread;
            /* The waiter may recycle its node as soon as it sees this. */
            __atomic_store_n(&w->Queued, 0, __ATOMIC_RELEASE);
            if (!all)
                break;
        }
        bucket_unlock(&g_wait_buckets[b].Lock);
        BOOLEAN gone = FALSE;
        for (ULONG i = 0; i < count; i++)
            gone = !NT_SUCCESS(NtAlertThreadByThreadId(threads[i]));
        /* a single wake meant for a thread that was ended while it waited goes on to the next one. */
        if (all ? count < RTL_NUMBER_OF(threads) : !(count == 1 && gone))
            break;
    }
}

NTDLL_EXPORT void NTAPI RtlWakeAddressSingle(const void *address)
{
    wake_address(address, FALSE);
}

NTDLL_EXPORT void NTAPI RtlWakeAddressAll(const void *address)
{
    wake_address(address, TRUE);
}

/* ------------------------------------------------------------------ srw locks */

/*
 * the word holds an exclusive bit, a waiters bit, a shared-waiters bit and a
 * reader count. contention spins briefly, then sets the waiter bits and sleeps
 * on the word. releasing an exclusive lock with only exclusive waiters wakes
 * one waiter and keeps SRW_WAITING set while more remain, avoiding O(N^2)
 * thundering herds on contended locks.
 */
#define SRW_EXCLUSIVE ((ULONG_PTR)1)
#define SRW_WAITING ((ULONG_PTR)2)
#define SRW_SHARED_WAIT ((ULONG_PTR)4)
#define SRW_WAIT_BITS (SRW_WAITING | SRW_SHARED_WAIT)
#define SRW_READER ((ULONG_PTR)8)
#define SRW_SPINS 512

static ULONG srw_spin_limit(void)
{
    return NtCurrentPeb()->NumberOfProcessors > 1 ? SRW_SPINS : 0;
}

/* sleeps until the word changes, as long as the busy bits still block the caller. */
static void srw_sleep(PRTL_SRWLOCK lock, ULONG_PTR busy, ULONG_PTR wait_bits)
{
    ULONG_PTR v = __atomic_load_n((ULONG_PTR *)&lock->Ptr, __ATOMIC_RELAXED);
    if (!(v & busy))
        return;
    if ((v & wait_bits) == wait_bits ||
        __atomic_compare_exchange_n((ULONG_PTR *)&lock->Ptr, &v, v | wait_bits, FALSE, __ATOMIC_RELAXED,
                                    __ATOMIC_RELAXED)) {
        v |= wait_bits;
        if (RtlWaitOnAddress(&lock->Ptr, &v, sizeof(v), nullptr) == STATUS_NO_MEMORY)
            NtYieldExecution();
    }
}

/*
 * Wakes one exclusive waiter (or all waiters when shared readers may be parked).
 * Wait bits are cleared only while holding the wait-bucket lock once no waiters
 * remain for &lock->Ptr, so any racing sleeper in RtlWaitOnAddress either fails
 * its value check under the same bucket lock or re-sets wait bits afterwards.
 */
static void srw_wake(PRTL_SRWLOCK lock, BOOLEAN all)
{
    const void *address = &lock->Ptr;
    ULONG b = bucket_of(address);
    HANDLE threads[64];
    for (;;) {
        ULONG count = 0;
        BOOLEAN more = FALSE;
        bucket_lock(&g_wait_buckets[b].Lock);
        ADDRESS_WAITER **p = &g_wait_buckets[b].Head;
        while (*p) {
            ADDRESS_WAITER *w = *p;
            if (w->Address != address) {
                p = &w->Next;
                continue;
            }
            if (count < (all ? RTL_NUMBER_OF(threads) : 1u)) {
                *p = w->Next;
                threads[count++] = w->Thread;
                /* The waiter may recycle its node as soon as it sees this. */
                __atomic_store_n(&w->Queued, 0, __ATOMIC_RELEASE);
            } else {
                more = TRUE;
                break;
            }
        }
        if (!more)
            __atomic_fetch_and((ULONG_PTR *)&lock->Ptr, ~SRW_WAIT_BITS, __ATOMIC_RELEASE);
        bucket_unlock(&g_wait_buckets[b].Lock);
        BOOLEAN gone = FALSE;
        for (ULONG i = 0; i < count; i++)
            gone = !NT_SUCCESS(NtAlertThreadByThreadId(threads[i]));
        if (all ? !more : !(count == 1 && gone && more))
            break;
    }
}

NTDLL_EXPORT void NTAPI RtlInitializeSRWLock(PRTL_SRWLOCK lock)
{
    lock->Ptr = nullptr;
}

NTDLL_EXPORT BOOLEAN NTAPI RtlTryAcquireSRWLockExclusive(PRTL_SRWLOCK lock)
{
    ULONG_PTR v = __atomic_load_n((ULONG_PTR *)&lock->Ptr, __ATOMIC_RELAXED);
    while (!(v & ~SRW_WAIT_BITS)) {
        if (__atomic_compare_exchange_n((ULONG_PTR *)&lock->Ptr, &v, v | SRW_EXCLUSIVE, TRUE, __ATOMIC_ACQUIRE,
                                        __ATOMIC_RELAXED))
            return TRUE;
    }
    return FALSE;
}

NTDLL_EXPORT void NTAPI RtlAcquireSRWLockExclusive(PRTL_SRWLOCK lock)
{
    if (RtlTryAcquireSRWLockExclusive(lock))
        return;
    ULONG limit = srw_spin_limit();
    for (ULONG spins = 0;; spins++) {
        if (spins < limit)
            YieldProcessor();
        else
            srw_sleep(lock, ~SRW_WAIT_BITS, SRW_WAITING);
        if (RtlTryAcquireSRWLockExclusive(lock))
            return;
    }
}

NTDLL_EXPORT void NTAPI RtlReleaseSRWLockExclusive(PRTL_SRWLOCK lock)
{
    ULONG_PTR expected = SRW_EXCLUSIVE;
    if (__atomic_compare_exchange_n((ULONG_PTR *)&lock->Ptr, &expected, 0, FALSE, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
        return;
    ULONG_PTR prev = __atomic_fetch_and((ULONG_PTR *)&lock->Ptr, ~SRW_EXCLUSIVE, __ATOMIC_RELEASE);
    if (prev & SRW_WAIT_BITS)
        srw_wake(lock, (prev & SRW_SHARED_WAIT) != 0);
}

NTDLL_EXPORT BOOLEAN NTAPI RtlTryAcquireSRWLockShared(PRTL_SRWLOCK lock)
{
    ULONG_PTR v = __atomic_load_n((ULONG_PTR *)&lock->Ptr, __ATOMIC_RELAXED);
    while (!(v & SRW_EXCLUSIVE)) {
        if (__atomic_compare_exchange_n((ULONG_PTR *)&lock->Ptr, &v, v + SRW_READER, TRUE, __ATOMIC_ACQUIRE,
                                        __ATOMIC_RELAXED))
            return TRUE;
    }
    return FALSE;
}

NTDLL_EXPORT void NTAPI RtlAcquireSRWLockShared(PRTL_SRWLOCK lock)
{
    if (RtlTryAcquireSRWLockShared(lock))
        return;
    ULONG limit = srw_spin_limit();
    for (ULONG spins = 0;; spins++) {
        if (spins < limit)
            YieldProcessor();
        else
            srw_sleep(lock, SRW_EXCLUSIVE, SRW_WAIT_BITS);
        if (RtlTryAcquireSRWLockShared(lock))
            return;
    }
}

NTDLL_EXPORT void NTAPI RtlReleaseSRWLockShared(PRTL_SRWLOCK lock)
{
    ULONG_PTR v = __atomic_sub_fetch((ULONG_PTR *)&lock->Ptr, SRW_READER, __ATOMIC_RELEASE);
    /* the last reader out hands the lock to the sleepers. */
    if ((v & ~SRW_WAIT_BITS) == 0 && (v & SRW_WAIT_BITS))
        srw_wake(lock, (v & SRW_SHARED_WAIT) != 0);
}

/* ------------------------------------------------------------------ condition variables */

/* waiters sleep until the generation counter moves past the value they saw. */
NTDLL_EXPORT void NTAPI RtlInitializeConditionVariable(PRTL_CONDITION_VARIABLE cv)
{
    cv->Ptr = nullptr;
}

NTDLL_EXPORT void NTAPI RtlWakeConditionVariable(PRTL_CONDITION_VARIABLE cv)
{
    __atomic_add_fetch((ULONG_PTR *)&cv->Ptr, 1, __ATOMIC_RELEASE);
    RtlWakeAddressSingle(&cv->Ptr);
}

NTDLL_EXPORT void NTAPI RtlWakeAllConditionVariable(PRTL_CONDITION_VARIABLE cv)
{
    __atomic_add_fetch((ULONG_PTR *)&cv->Ptr, 1, __ATOMIC_RELEASE);
    RtlWakeAddressAll(&cv->Ptr);
}

/* condition variables may wake spuriously, so one wait is enough. */
static NTSTATUS wait_generation(PRTL_CONDITION_VARIABLE cv, ULONG_PTR seen, const LARGE_INTEGER *timeout)
{
    return RtlWaitOnAddress(&cv->Ptr, &seen, sizeof(seen), timeout);
}

NTDLL_EXPORT NTSTATUS NTAPI RtlSleepConditionVariableCS(PRTL_CONDITION_VARIABLE cv, PRTL_CRITICAL_SECTION cs,
                                                       const LARGE_INTEGER *timeout)
{
    ULONG_PTR seen = __atomic_load_n((ULONG_PTR *)&cv->Ptr, __ATOMIC_ACQUIRE);
    LONG recursion = cs->RecursionCount;
    cs->RecursionCount = 1;
    RtlLeaveCriticalSection(cs);
    NTSTATUS status = wait_generation(cv, seen, timeout);
    RtlEnterCriticalSection(cs);
    cs->RecursionCount = recursion;
    return status;
}

NTDLL_EXPORT NTSTATUS NTAPI RtlSleepConditionVariableSRW(PRTL_CONDITION_VARIABLE cv, PRTL_SRWLOCK lock,
                                                        const LARGE_INTEGER *timeout, ULONG flags)
{
    ULONG_PTR seen = __atomic_load_n((ULONG_PTR *)&cv->Ptr, __ATOMIC_ACQUIRE);
    BOOLEAN shared = flags & 1; /* CONDITION_VARIABLE_LOCKMODE_SHARED */
    if (shared)
        RtlReleaseSRWLockShared(lock);
    else
        RtlReleaseSRWLockExclusive(lock);
    NTSTATUS status = wait_generation(cv, seen, timeout);
    if (shared)
        RtlAcquireSRWLockShared(lock);
    else
        RtlAcquireSRWLockExclusive(lock);
    return status;
}

/* ------------------------------------------------------------------ run once */

#define RUN_ONCE_DONE ((ULONG_PTR)2)
#define RUN_ONCE_BUSY ((ULONG_PTR)1)
#define RTL_RUN_ONCE_CHECK_ONLY 1
#define RTL_RUN_ONCE_ASYNC 2

NTDLL_EXPORT void NTAPI RtlRunOnceInitialize(PRTL_RUN_ONCE once)
{
    once->Ptr = nullptr;
}

NTDLL_EXPORT NTSTATUS NTAPI RtlRunOnceBeginInitialize(PRTL_RUN_ONCE once, ULONG flags, PVOID *context)
{
    ULONG spins = 0;
    for (;;) {
        ULONG_PTR v = __atomic_load_n((ULONG_PTR *)&once->Ptr, __ATOMIC_ACQUIRE);
        if ((v & 3) == RUN_ONCE_DONE) {
            if (context)
                *context = (PVOID)(v & ~(ULONG_PTR)3);
            return STATUS_SUCCESS;
        }
        if (flags & RTL_RUN_ONCE_CHECK_ONLY)
            return STATUS_UNSUCCESSFUL;
        if (v == 0) {
            ULONG_PTR expected = 0;
            if (__atomic_compare_exchange_n((ULONG_PTR *)&once->Ptr, &expected, RUN_ONCE_BUSY, FALSE,
                                            __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
                return STATUS_PENDING;
            continue;
        }
        if (++spins < SRW_SPINS)
            YieldProcessor();
        else if (RtlWaitOnAddress(&once->Ptr, &v, sizeof(v), nullptr) == STATUS_NO_MEMORY)
            NtYieldExecution();
    }
}

NTDLL_EXPORT NTSTATUS NTAPI RtlRunOnceComplete(PRTL_RUN_ONCE once, ULONG flags, PVOID context)
{
    if (flags & 4) /* RTL_RUN_ONCE_INIT_FAILED */
        __atomic_store_n((ULONG_PTR *)&once->Ptr, 0, __ATOMIC_RELEASE);
    else
        __atomic_store_n((ULONG_PTR *)&once->Ptr, ((ULONG_PTR)context & ~(ULONG_PTR)3) | RUN_ONCE_DONE,
                         __ATOMIC_RELEASE);
    RtlWakeAddressAll(&once->Ptr);
    return STATUS_SUCCESS;
}

NTDLL_EXPORT NTSTATUS NTAPI RtlRunOnceExecuteOnce(PRTL_RUN_ONCE once, PRTL_RUN_ONCE_INIT_FN fn, PVOID parameter,
                                                  PVOID *context)
{
    NTSTATUS status = RtlRunOnceBeginInitialize(once, 0, context);
    if (status != STATUS_PENDING)
        return status;
    PVOID ctx = nullptr;
    if (!fn(once, parameter, &ctx)) {
        RtlRunOnceComplete(once, 4, nullptr);
        return STATUS_UNSUCCESSFUL;
    }
    RtlRunOnceComplete(once, 0, ctx);
    if (context)
        *context = ctx;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ slists */

NTDLL_EXPORT void NTAPI RtlInitializeSListHead(PSLIST_HEADER head)
{
    head->Whole = 0;
}

static BOOLEAN cas_header(PSLIST_HEADER head, SLIST_HEADER *expected, SLIST_HEADER desired)
{
    return __atomic_compare_exchange_n(&head->Whole, &expected->Whole, desired.Whole, FALSE, __ATOMIC_ACQ_REL,
                                       __ATOMIC_ACQUIRE);
}

NTDLL_EXPORT PSLIST_ENTRY NTAPI RtlInterlockedPushEntrySList(PSLIST_HEADER head, PSLIST_ENTRY entry)
{
    SLIST_HEADER old, next;
    old.Whole = __atomic_load_n(&head->Whole, __ATOMIC_ACQUIRE);
    do {
        entry->Next = old.S.Next;
        next.S.Next = entry;
        next.S.DepthSequence = ((old.S.DepthSequence + 1) & 0xFFFF) | ((old.S.DepthSequence + 0x10000) & ~0xFFFFull);
    } while (!cas_header(head, &old, next));
    return old.S.Next;
}

NTDLL_EXPORT PSLIST_ENTRY NTAPI RtlInterlockedPopEntrySList(PSLIST_HEADER head)
{
    SLIST_HEADER old, next;
    old.Whole = __atomic_load_n(&head->Whole, __ATOMIC_ACQUIRE);
    do {
        if (!old.S.Next)
            return nullptr;
        next.S.Next = old.S.Next->Next;
        next.S.DepthSequence = ((old.S.DepthSequence - 1) & 0xFFFF) | ((old.S.DepthSequence + 0x10000) & ~0xFFFFull);
    } while (!cas_header(head, &old, next));
    return old.S.Next;
}

NTDLL_EXPORT PSLIST_ENTRY NTAPI RtlInterlockedFlushSList(PSLIST_HEADER head)
{
    SLIST_HEADER old, next;
    old.Whole = __atomic_load_n(&head->Whole, __ATOMIC_ACQUIRE);
    do {
        if (!old.S.Next)
            return nullptr;
        next.S.Next = nullptr;
        next.S.DepthSequence = (old.S.DepthSequence + 0x10000) & ~0xFFFFull;
    } while (!cas_header(head, &old, next));
    return old.S.Next;
}

NTDLL_EXPORT USHORT NTAPI RtlQueryDepthSList(PSLIST_HEADER head)
{
    return (USHORT)(head->S.DepthSequence & 0xFFFF);
}

NTDLL_EXPORT PSLIST_ENTRY NTAPI RtlFirstEntrySList(const SLIST_HEADER *head)
{
    return head->S.Next;
}
