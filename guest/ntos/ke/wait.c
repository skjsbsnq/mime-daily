/*
 * dispatcher objects and waits.
 */
#include "../ntos.h"
#include "../ex/keyed.h"

/* ------------------------------------------------------------ objects */

void NTAPI KeInitializeEvent(PRKEVENT event, EVENT_TYPE type, BOOLEAN state)
{
    event->Header.Type = type == NotificationEvent ? EventNotificationObject : EventSynchronizationObject;
    event->Header.Size = sizeof(KEVENT) / 8;
    event->Header.Signalling = 0;
    event->Header.SignalState = state ? 1 : 0;
    InitializeListHead(&event->Header.WaitListHead);
}

LONG NTAPI KeSetEvent(PRKEVENT event, KPRIORITY increment, BOOLEAN wait)
{
    ULONG64 s = KiAcquireDispatcherLock();
    LONG old = event->Header.SignalState;
    if (!old) {
        event->Header.SignalState = 1;
        KiSignalWaiters(&event->Header, increment);
    }
    KiReleaseDispatcherLock(s);
    if (!wait)
        KiCheckPreemption();
    return old;
}

LONG NTAPI KePulseEvent(PRKEVENT event, KPRIORITY increment, BOOLEAN wait)
{
    ULONG64 s = KiAcquireDispatcherLock();
    LONG old = event->Header.SignalState;
    event->Header.SignalState = 1;
    KiSignalWaiters(&event->Header, increment);
    event->Header.SignalState = 0;
    KiReleaseDispatcherLock(s);
    return old;
}

LONG NTAPI KeResetEvent(PRKEVENT event)
{
    ULONG64 s = KiAcquireDispatcherLock();
    LONG old = event->Header.SignalState;
    event->Header.SignalState = 0;
    KiReleaseDispatcherLock(s);
    return old;
}

void NTAPI KeClearEvent(PRKEVENT event)
{
    event->Header.SignalState = 0;
}

LONG NTAPI KeReadStateEvent(PRKEVENT event)
{
    return event->Header.SignalState;
}

void NTAPI KeInitializeSemaphore(PRKSEMAPHORE sem, LONG count, LONG limit)
{
    sem->Header.Type = SemaphoreObject;
    sem->Header.Size = sizeof(KSEMAPHORE) / 8;
    sem->Header.SignalState = count;
    InitializeListHead(&sem->Header.WaitListHead);
    sem->Limit = limit;
}

LONG NTAPI KeReleaseSemaphore(PRKSEMAPHORE sem, KPRIORITY increment, LONG adjustment, BOOLEAN wait)
{
    ULONG64 s = KiAcquireDispatcherLock();
    LONG old = sem->Header.SignalState;
    if (adjustment <= 0 || old + adjustment > sem->Limit || old + adjustment < old) {
        KiReleaseDispatcherLock(s);
        return -1;
    }
    sem->Header.SignalState = old + adjustment;
    if (!old)
        KiSignalWaiters(&sem->Header, increment);
    KiReleaseDispatcherLock(s);
    return old;
}

void NTAPI KeInitializeMutant(PRKMUTANT mutant, BOOLEAN initial_owner)
{
    mutant->Header.Type = MutantObject;
    mutant->Header.Size = sizeof(KMUTANT) / 8;
    InitializeListHead(&mutant->Header.WaitListHead);
    mutant->Abandoned = FALSE;
    mutant->ApcDisable = 0;
    if (initial_owner) {
        PKTHREAD self = KiCurrentThread();
        mutant->Header.SignalState = 0;
        mutant->OwnerThread = self;
        ULONG64 s = KiAcquireDispatcherLock();
        InsertHeadList(&self->MutantListHead, &mutant->MutantListEntry);
        KiReleaseDispatcherLock(s);
    } else {
        mutant->Header.SignalState = 1;
        mutant->OwnerThread = nullptr;
    }
}

void NTAPI KeInitializeMutex(PRKMUTEX mutex, ULONG level)
{
    KeInitializeMutant(mutex, FALSE);
    mutex->ApcDisable = 1;
}

LONG NTAPI KeReleaseMutant(PRKMUTANT mutant, KPRIORITY increment, BOOLEAN abandoned, BOOLEAN wait)
{
    ULONG64 s = KiAcquireDispatcherLock();
    PKTHREAD owner = mutant->OwnerThread;
    LONG old = mutant->Header.SignalState;
    if (!abandoned && mutant->OwnerThread != KiCurrentThread()) {
        KiReleaseDispatcherLock(s);
        return (LONG)0x80000000; /* the caller maps this to STATUS_MUTANT_NOT_OWNED. */
    }
    if (abandoned) {
        mutant->Header.SignalState = 1;
        mutant->Abandoned = TRUE;
    } else {
        mutant->Header.SignalState++;
    }
    if (mutant->Header.SignalState == 1) {
        if (owner) {
            RemoveEntryList(&mutant->MutantListEntry);
            owner->KernelApcDisable += mutant->ApcDisable;
        }
        mutant->OwnerThread = nullptr;
        KiSignalWaiters(&mutant->Header, increment);
    }
    KiReleaseDispatcherLock(s);
    if (owner == KiCurrentThread() && !owner->KernelApcDisable && !owner->SpecialApcDisable &&
        owner->KernelApcPending && KeGetPcr()->Irql == PASSIVE_LEVEL)
        KiDeliverApcs(KernelMode, nullptr);
    return old;
}

LONG NTAPI KeReleaseMutex(PRKMUTEX mutex, BOOLEAN wait)
{
    return KeReleaseMutant(mutex, 1, FALSE, wait);
}

/* -------------------------------------------------------------- waits */

static BOOLEAN is_signaled(PDISPATCHER_HEADER h, PKTHREAD thread)
{
    if (h->Type == MutantObject)
        return h->SignalState > 0 || ((PKMUTANT)h)->OwnerThread == thread;
    return h->SignalState > 0;
}

/* consumes the signal of a satisfied wait. returns whether it took a mutant its owner ended without releasing. */
static BOOLEAN acquire_object(PDISPATCHER_HEADER h, PKTHREAD thread)
{
    switch (h->Type) {
    case EventSynchronizationObject:
    case KI_TIMER2_SYNCHRONIZATION_OBJECT:
    case TimerSynchronizationObject:
        h->SignalState = 0;
        break;
    case SemaphoreObject:
        h->SignalState--;
        break;
    case MutantObject: {
        PKMUTANT m = (PKMUTANT)h;
        h->SignalState--;
        if (h->SignalState == 0) {
            m->OwnerThread = thread;
            thread->KernelApcDisable -= m->ApcDisable;
            InsertHeadList(&thread->MutantListHead, &m->MutantListEntry);
        }
        /* the abandoned state is told once, to the wait that takes the mutant. */
        BOOLEAN abandoned = m->Abandoned;
        m->Abandoned = FALSE;
        return abandoned;
    }
    default:
        break;
    }
    return FALSE;
}

/* dispatcher lock held. an object that would satisfy the thread's wait right now, a sign of a lost wake, or null. */
PVOID KiSatisfiedWaitObject(PKTHREAD thread)
{
    if (thread->State != Waiting || !thread->WaitBlockList)
        return nullptr;
    BOOLEAN all = thread->WaitBlockList->WaitType == WaitAll;
    PVOID first = nullptr;
    for (PKWAIT_BLOCK b = thread->WaitBlockList; b; b = b->NextWaitBlock) {
        if (b->WaitKey == STATUS_TIMEOUT)
            continue;
        BOOLEAN signaled = is_signaled(b->Object, thread);
        if (all && !signaled)
            return nullptr;
        if (signaled && !first)
            first = b->Object;
    }
    return first;
}

static BOOLEAN thread_all_signaled(PKTHREAD thread)
{
    for (PKWAIT_BLOCK b = thread->WaitBlockList; b; b = b->NextWaitBlock) {
        if (b->WaitKey == STATUS_TIMEOUT)
            continue;
        if (!is_signaled(b->Object, thread))
            return FALSE;
    }
    return TRUE;
}

static void cancel_thread_timer(PKTHREAD thread);

/* A queue removal owns its output and wait block until dispatcher completion. */
typedef struct {
    KWAIT_BLOCK Block;
    PKQUEUE Queue;
    LIST_ENTRY Removed;
    ULONG Capacity, Count;
} QUEUE_REMOVAL;

static BOOLEAN take_queue_entries(PETHREAD thread, QUEUE_REMOVAL *request)
{
    PKQUEUE queue = request->Queue;
    if (IsListEmpty(&queue->EntryListHead) || (!thread->KernelQueueActive && queue->CurrentCount >= queue->MaximumCount))
        return FALSE;
    if (!thread->KernelQueueActive) {
        ++queue->CurrentCount;
        thread->KernelQueueActive = TRUE;
    }
    do {
        PLIST_ENTRY entry = RemoveHeadList(&queue->EntryListHead);
        InsertTailList(&request->Removed, entry);
        ++request->Count;
        --queue->Header.SignalState;
    } while (request->Count < request->Capacity && !IsListEmpty(&queue->EntryListHead));
    return TRUE;
}

static void wake_queue(PKQUEUE queue)
{
    for (PLIST_ENTRY link = queue->Header.WaitListHead.Flink; link != &queue->Header.WaitListHead;) {
        PKWAIT_BLOCK block = CONTAINING_RECORD(link, KWAIT_BLOCK, WaitListEntry);
        link = link->Flink;
        if (block->BlockState != 3)
            continue;
        QUEUE_REMOVAL *request = CONTAINING_RECORD(block, QUEUE_REMOVAL, Block);
        if (!take_queue_entries((PETHREAD)block->Thread, request))
            break;
        KiUnwaitThread(block->Thread, STATUS_SUCCESS);
    }
}

/* Called under the dispatcher lock on exit or when switching queues. */
void KiLeaveKernelQueue(PETHREAD thread)
{
    PKQUEUE queue = thread->KernelQueue;
    if (!queue)
        return;
    RemoveEntryList(&thread->KernelQueueLink);
    thread->KernelQueue = nullptr;
    thread->ResumeQueueSlot = FALSE;
    if (thread->KernelQueueActive) {
        thread->KernelQueueActive = FALSE;
        --queue->CurrentCount;
        wake_queue(queue);
    }
}

/* dispatcher lock held. */
void KiUnwaitThread(PKTHREAD thread, LONG_PTR status)
{
    KI_ASSERT_DISPATCHER_LOCK("a wait ended");
    for (PKWAIT_BLOCK b = thread->WaitBlockList; b; b = b->NextWaitBlock) {
        /* A keyed wait owns both links until this single completion point. */
        if (b->BlockState == 2) {
            EXP_KEYED_PARTICIPANT *entry = CONTAINING_RECORD((PKEVENT)b->Object, EXP_KEYED_PARTICIPANT, Event);
            RemoveEntryList(&entry->Link);
        }
        if (b->BlockState) {
            RemoveEntryList(&b->WaitListEntry);
            b->BlockState = 0;
            b->WaitListEntry.Flink = nullptr;
            b->WaitListEntry.Blink = nullptr;
            b->Object = nullptr;
        }
    }
    cancel_thread_timer(thread);
    thread->Alertable = FALSE;
    PETHREAD worker = (PETHREAD)thread;
    if (worker->ResumeQueueSlot) {
        worker->ResumeQueueSlot = FALSE;
        if (!worker->KernelQueueActive) {
            worker->KernelQueueActive = TRUE;
            ++worker->KernelQueue->CurrentCount;
        }
    }
    thread->WaitBlockList = nullptr;
    thread->WaitStatus = status;
    KiReadyThread(thread);
}

/* dispatcher lock held. wakes threads whose wait the object now satisfies. */
void KiSignalWaiters(PDISPATCHER_HEADER object, KPRIORITY increment)
{
    KI_ASSERT_DISPATCHER_LOCK("an object signaled");
    /* Waking one thread can unlink several waits on the same object.
     * Keep the predecessor so the next link survives the wake. */
    PLIST_ENTRY head = &object->WaitListHead;
    PLIST_ENTRY prev = head;
    while (prev->Flink != head && object->SignalState > 0) {
        PKWAIT_BLOCK b = CONTAINING_RECORD(prev->Flink, KWAIT_BLOCK, WaitListEntry);
        PKTHREAD thread = b->Thread;
        if (thread->State != Waiting || (b->WaitType != WaitAny && !thread_all_signaled(thread))) {
            prev = &b->WaitListEntry;
            continue;
        }
        LONG_PTR status = STATUS_WAIT_0;
        if (b->WaitType == WaitAny) {
            status = b->WaitKey;
            if (b->WaitKey != STATUS_TIMEOUT && acquire_object(object, thread))
                status += STATUS_ABANDONED;
        } else {
            for (PKWAIT_BLOCK w = thread->WaitBlockList; w; w = w->NextWaitBlock)
                if (w->WaitKey != STATUS_TIMEOUT && acquire_object(w->Object, thread))
                    status = STATUS_ABANDONED;
        }
        KiUnwaitThread(thread, status);
    }
}

static void cancel_thread_timer(PKTHREAD thread)
{
    if (thread->Timer.TimerListEntry.Flink) {
        RemoveEntryList(&thread->Timer.TimerListEntry);
        thread->Timer.TimerListEntry.Flink = nullptr;
    }
}

void KiInsertTimer(PKTIMER timer, ULONG64 due_interrupt_time);

/*
 * a process that never asked for a finer timer resolution has the waits of its user mode threads end on the clock
 * tick, 15.625 ms, whatever the other processes asked for. a one millisecond sleep lasts until the next tick, as on
 * Windows since version 2004, where the resolution a process asked for is its own and not the system's. with a
 * finer resolution, round the relative interval so work between waits does not cost another tick.
 */
static ULONG64 wait_deadline(PKTHREAD thread, KPROCESSOR_MODE mode, LONGLONG timeout)
{
    ULONG64 start = 0;
    ULONG64 due;
    if (timeout < 0) {
        start = KiQueryInterruptTime();
        due = 0 - (ULONG64)timeout;
    } else {
        due = (ULONG64)timeout > KeBootFiletime ? (ULONG64)timeout - KeBootFiletime : 1;
    }
    if (mode != UserMode || (KiOptions & KI_OPT_PRECISE_TIMERS))
        return start + due;
    ULONG res = __atomic_load_n(&((PEPROCESS)thread->Process)->TimerResolution, __ATOMIC_RELAXED);
    if (!res || res == KI_CLOCK_TICK_HNS) {
        res = KI_CLOCK_TICK_HNS;
        due += start;
        start = 0;
    }
    return start + (due + res - 1) / res * res;
}

static BOOLEAN match_keyed_wait(EXP_KEYED_PARTICIPANT *entry)
{
    PLIST_ENTRY head = &entry->Queues[!entry->WantsWait];
    for (PLIST_ENTRY link = head->Flink; link != head; link = link->Flink) {
        EXP_KEYED_PARTICIPANT *peer = CONTAINING_RECORD(link, EXP_KEYED_PARTICIPANT, Link);
        if (peer->Process == entry->Process && peer->Key == entry->Key) {
            peer->Event.Header.SignalState = 1;
            KiSignalWaiters(&peer->Event.Header, 0);
            return TRUE;
        }
    }
    return FALSE;
}

/* Each entry point supplies its wait kind so ordinary waits can omit the keyed and queue-removal branches. */
FORCEINLINE NTSTATUS wait_objects(ULONG count, PVOID objects[], WAIT_TYPE type, KWAIT_REASON reason,
                                  KPROCESSOR_MODE mode, BOOLEAN alertable, PLARGE_INTEGER timeout,
                                  PKWAIT_BLOCK blocks, EXP_KEYED_PARTICIPANT *keyed, QUEUE_REMOVAL *removal)
{
    PKTHREAD thread = KiCurrentThread();
    KIRQL irql = KiCurrentIrql();
    if (irql > DISPATCH_LEVEL || (irql == DISPATCH_LEVEL && (!timeout || timeout->QuadPart != 0)))
        KeBugCheckEx(0x0000000A, (ULONG_PTR)objects, irql, 0, 0);
    if (count > MAXIMUM_WAIT_OBJECTS)
        return STATUS_INVALID_PARAMETER;
    if (type == WaitAll) {
        /* distinct handles can resolve to the same object, which must not be acquired twice. */
        for (ULONG i = 1; i < count; i++)
            for (ULONG j = 0; j < i; j++)
                if (objects[i] == objects[j])
                    return STATUS_INVALID_PARAMETER_MIX;
    }
    if (!blocks)
        blocks = thread->WaitBlock;
    /* an idle thread has nothing to give its processor to, so its wait would return as if satisfied. */
    if (thread->IdleThread) {
        static BOOLEAN said;
        if (!said) {
            said = TRUE;
            KiLogPrintf("an idle thread waits, from %p", __builtin_return_address(0));
        }
    }

    ULONG64 due = 0;
    if (timeout && timeout->QuadPart != 0)
        due = wait_deadline(thread, mode, timeout->QuadPart);

    for (;;) {
        ULONG64 s = KiAcquireDispatcherLock();

        if (keyed && match_keyed_wait(keyed)) {
            KiReleaseDispatcherLock(s);
            KiCheckPreemption();
            return STATUS_SUCCESS;
        }

        if (KiHasDeliverableKernelApc(thread) && KeGetPcr()->Irql == PASSIVE_LEVEL) {
            KiReleaseDispatcherLock(s);
#ifdef __x86_64__
            /* a service that came without the kernel lock takes it for the apc, and waits on as any other. */
            if (thread->FastService)
                KiLeaveFastService(thread);
#endif
            KiDeliverApcs(KernelMode, nullptr);
            continue;
        }

        if (removal) {
            if (((PETHREAD)thread)->KernelQueue != removal->Queue) {
                KiReleaseDispatcherLock(s);
                return STATUS_ABANDONED;
            }
            if (take_queue_entries((PETHREAD)thread, removal)) {
                KiReleaseDispatcherLock(s);
                return STATUS_SUCCESS;
            }
        } else if (type == WaitAny) {
            for (ULONG i = 0; i < count; i++) {
                PDISPATCHER_HEADER h = objects[i];
                if (is_signaled(h, thread)) {
                    BOOLEAN abandoned = acquire_object(h, thread);
                    KiReleaseDispatcherLock(s);
                    return (abandoned ? STATUS_ABANDONED : STATUS_WAIT_0) + (NTSTATUS)i;
                }
            }
        } else {
            BOOLEAN all = TRUE;
            for (ULONG i = 0; i < count && all; i++)
                all = is_signaled(objects[i], thread);
            if (all) {
                BOOLEAN abandoned = FALSE;
                for (ULONG i = 0; i < count; i++)
                    abandoned |= acquire_object(objects[i], thread);
                KiReleaseDispatcherLock(s);
                return abandoned ? STATUS_ABANDONED : STATUS_WAIT_0;
            }
        }

        /* user apcs queued while the thread was running are delivered by the first alertable wait. */
        if (mode == UserMode && alertable && !IsListEmpty(&thread->ApcListHead[UserMode]))
            thread->UserApcPending = TRUE;
        if (mode == UserMode && alertable && (thread->UserApcPending || thread->Alerted[UserMode])) {
            thread->Alerted[UserMode] = FALSE;
            KiReleaseDispatcherLock(s);
            return thread->UserApcPending ? STATUS_USER_APC : STATUS_ALERTED;
        }
        if (thread->Terminating && mode == UserMode) {
            KiReleaseDispatcherLock(s);
            return STATUS_THREAD_IS_TERMINATING;
        }
        if (timeout && (timeout->QuadPart == 0 || (due && KiQueryInterruptTime() >= due))) {
            KiReleaseDispatcherLock(s);
            return STATUS_TIMEOUT;
        }

        PETHREAD worker = (PETHREAD)thread;
        if (worker->KernelQueueActive) {
            worker->KernelQueueActive = FALSE;
            worker->ResumeQueueSlot = !removal;
            --worker->KernelQueue->CurrentCount;
            wake_queue(worker->KernelQueue);
        }
        if (keyed)
            InsertTailList(&keyed->Queues[keyed->WantsWait], &keyed->Link);

        PKWAIT_BLOCK prev = nullptr;
        thread->WaitBlockList = nullptr;
        for (ULONG i = 0; i < count; i++) {
            PKWAIT_BLOCK b = &blocks[i];
            b->Thread = thread;
            b->Object = objects[i];
            b->WaitKey = (USHORT)i;
            b->WaitType = (UCHAR)type;
            b->BlockState = removal ? 3 : keyed ? 2 : 1;
            b->NextWaitBlock = nullptr;
            PLIST_ENTRY list = &((PDISPATCHER_HEADER)objects[i])->WaitListHead;
            if (removal)
                InsertHeadList(list, &b->WaitListEntry);
            else
                InsertTailList(list, &b->WaitListEntry);
            if (prev)
                prev->NextWaitBlock = b;
            else
                thread->WaitBlockList = b;
            prev = b;
        }
        if (due) {
            PKWAIT_BLOCK tb = &thread->WaitBlock[TIMER_WAIT_BLOCK];
            tb->Thread = thread;
            tb->Object = &thread->Timer;
            tb->WaitKey = (USHORT)STATUS_TIMEOUT;
            tb->WaitType = WaitAny;
            tb->BlockState = 1;
            tb->NextWaitBlock = nullptr;
            thread->Timer.Header.SignalState = 0;
            InsertTailList(&thread->Timer.Header.WaitListHead, &tb->WaitListEntry);
            if (prev)
                prev->NextWaitBlock = tb;
            else
                thread->WaitBlockList = tb;
            KiInsertTimer(&thread->Timer, due);
        }

        thread->WaitMode = mode;
        thread->Alertable = alertable;
        thread->WaitReason = (UCHAR)reason;
        thread->WaitStatus = 0;
        thread->WaitTime = *(volatile ULONG *)&SharedUserData->TickCount.LowPart;
        thread->State = Waiting;
        KiSwapThread();
        LONG_PTR status = thread->WaitStatus;
        KiReleaseDispatcherLock(s);

        if (status == STATUS_KERNEL_APC)
            continue;
        return (NTSTATUS)status;
    }
}

NTSTATUS KiWaitObjects(ULONG count, PVOID objects[], WAIT_TYPE type, KWAIT_REASON reason, KPROCESSOR_MODE mode,
                       BOOLEAN alertable, PLARGE_INTEGER timeout, PKWAIT_BLOCK blocks)
{
    return wait_objects(count, objects, type, reason, mode, alertable, timeout, blocks, nullptr, nullptr);
}

NTSTATUS KiWaitForKeyedEvent(EXP_KEYED_PARTICIPANT *entry, KPROCESSOR_MODE mode, BOOLEAN alertable,
                             PLARGE_INTEGER timeout)
{
    PVOID object = &entry->Event;
    return wait_objects(1, &object, WaitAny, WrKeyedEvent, mode, alertable, timeout, nullptr, entry, nullptr);
}

NTSTATUS NTAPI KeWaitForSingleObject(PVOID object, KWAIT_REASON reason, KPROCESSOR_MODE mode, BOOLEAN alertable,
                                     PLARGE_INTEGER timeout)
{
    PVOID objects[1] = {object};
    return KiWaitObjects(1, objects, WaitAny, reason, mode, alertable, timeout, nullptr);
}

NTSTATUS NTAPI KeWaitForMultipleObjects(ULONG count, PVOID objects[], WAIT_TYPE type, KWAIT_REASON reason,
                                        KPROCESSOR_MODE mode, BOOLEAN alertable, PLARGE_INTEGER timeout,
                                        PVOID wait_blocks)
{
    if (count > THREAD_WAIT_OBJECTS && !wait_blocks)
        return STATUS_INVALID_PARAMETER;
    return KiWaitObjects(count, objects, type, reason, mode, alertable, timeout, wait_blocks);
}

NTSTATUS NTAPI KeDelayExecutionThread(KPROCESSOR_MODE mode, BOOLEAN alertable, PLARGE_INTEGER interval)
{
    PKTHREAD thread = KiCurrentThread();
    if (interval && interval->QuadPart == 0) {
        /* a zero delay yields to threads of equal or higher priority, or delivers pending user apcs when alertable. */
        if (!alertable && !(__atomic_load_n(&KiReadySummary, __ATOMIC_RELAXED) >> thread->Priority))
            return STATUS_NO_YIELD_PERFORMED;
        ULONG64 s = KiAcquireDispatcherLock();
        if (mode == UserMode && alertable && (!IsListEmpty(&thread->ApcListHead[UserMode]) || thread->Alerted[UserMode])) {
            BOOLEAN apc = !IsListEmpty(&thread->ApcListHead[UserMode]);
            if (apc)
                thread->UserApcPending = TRUE;
            thread->Alerted[UserMode] = FALSE;
            KiReleaseDispatcherLock(s);
            return apc ? STATUS_USER_APC : STATUS_ALERTED;
        }
        BOOLEAN yielded = KiShouldYield(KeGetCurrentPrcb(), thread);
        if (yielded) {
            KiInsertReadyThread(thread);
            KiSwapThread();
        }
        KiReleaseDispatcherLock(s);
        return yielded ? STATUS_SUCCESS : STATUS_NO_YIELD_PERFORMED;
    }
    NTSTATUS status = KiWaitObjects(0, nullptr, WaitAny, DelayExecution, mode, alertable, interval, nullptr);
    return status == STATUS_TIMEOUT ? STATUS_SUCCESS : status;
}

void NTAPI KeInitializeQueue(PRKQUEUE queue, ULONG count)
{
    memset(queue, 0, sizeof(*queue));
    queue->Header.Type = QueueObject;
    queue->Header.Size = sizeof(*queue) / sizeof(LONG);
    InitializeListHead(&queue->Header.WaitListHead);
    InitializeListHead(&queue->EntryListHead);
    InitializeListHead(&queue->ThreadListHead);
    queue->MaximumCount = count ? count : KeNumberProcessors;
}

LONG NTAPI KeReadStateQueue(PRKQUEUE queue)
{
    ULONG64 lock = KiAcquireDispatcherLock();
    LONG count = queue->Header.SignalState;
    KiReleaseDispatcherLock(lock);
    return count;
}

static LONG insert_queue(PRKQUEUE queue, PLIST_ENTRY entry, BOOLEAN head)
{
    ULONG64 lock = KiAcquireDispatcherLock();
    LONG before = queue->Header.SignalState++;
    if (head)
        InsertHeadList(&queue->EntryListHead, entry);
    else
        InsertTailList(&queue->EntryListHead, entry);
    wake_queue(queue);
    KiReleaseDispatcherLock(lock);
    return before;
}

LONG NTAPI KeInsertQueue(PRKQUEUE queue, PLIST_ENTRY entry)
{
    return insert_queue(queue, entry, FALSE);
}

LONG NTAPI KeInsertHeadQueue(PRKQUEUE queue, PLIST_ENTRY entry)
{
    return insert_queue(queue, entry, TRUE);
}

ULONG NTAPI KeRemoveQueueEx(PRKQUEUE queue, KPROCESSOR_MODE mode, BOOLEAN alertable, PLARGE_INTEGER timeout,
                            PLIST_ENTRY *entries, ULONG count)
{
    if (!count)
        return 0;
    PETHREAD thread = PsCurrentThread();
    ULONG64 lock = KiAcquireDispatcherLock();
    if (thread->KernelQueue != queue) {
        KiLeaveKernelQueue(thread);
        InsertTailList(&queue->ThreadListHead, &thread->KernelQueueLink);
        thread->KernelQueue = queue;
    }
    KiReleaseDispatcherLock(lock);
    QUEUE_REMOVAL removal = {.Queue = queue, .Capacity = count};
    InitializeListHead(&removal.Removed);
    PVOID object = queue;
    NTSTATUS status = wait_objects(1, &object, WaitAny, WrQueue, mode, alertable, timeout,
                                   &removal.Block, nullptr, &removal);
    if (status == STATUS_SUCCESS) {
        for (ULONG i = 0; i < removal.Count; i++)
            entries[i] = RemoveHeadList(&removal.Removed);
        return removal.Count;
    }
    entries[0] = (PLIST_ENTRY)(ULONG_PTR)(ULONG)status;
    return 1;
}

PLIST_ENTRY NTAPI KeRemoveQueue(PRKQUEUE queue, KPROCESSOR_MODE mode, PLARGE_INTEGER timeout)
{
    PLIST_ENTRY entry;
    KeRemoveQueueEx(queue, mode, FALSE, timeout, &entry, 1);
    return entry;
}

PLIST_ENTRY NTAPI KeRundownQueue(PRKQUEUE queue)
{
    ULONG64 lock = KiAcquireDispatcherLock();
    PLIST_ENTRY first = nullptr;
    if (!IsListEmpty(&queue->EntryListHead)) {
        first = queue->EntryListHead.Flink;
        first->Blink = queue->EntryListHead.Blink;
        first->Blink->Flink = first;
        InitializeListHead(&queue->EntryListHead);
    }
    queue->Header.SignalState = 0;
    while (!IsListEmpty(&queue->ThreadListHead)) {
        PETHREAD thread = CONTAINING_RECORD(queue->ThreadListHead.Flink, ETHREAD, KernelQueueLink);
        KiLeaveKernelQueue(thread);
    }
    while (!IsListEmpty(&queue->Header.WaitListHead)) {
        PKWAIT_BLOCK block = CONTAINING_RECORD(queue->Header.WaitListHead.Flink, KWAIT_BLOCK, WaitListEntry);
        KiUnwaitThread(block->Thread, STATUS_ABANDONED);
    }
    KiReleaseDispatcherLock(lock);
    return first;
}
