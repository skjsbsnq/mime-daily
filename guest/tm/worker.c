#include "tm.h"

static LIST_ENTRY queue = {&queue, &queue};
static KSPIN_LOCK lock;
static KSEMAPHORE ready;

static void NTAPI worker(PVOID context)
{
    (void)context;
    for (;;) {
        KeWaitForSingleObject(&ready, Executive, KernelMode, FALSE, nullptr);
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&lock);
        PWORK_QUEUE_ITEM item = CONTAINING_RECORD(RemoveHeadList(&queue), WORK_QUEUE_ITEM, List);
        KeReleaseSpinLock(&lock, irql);
        item->WorkerRoutine(item->Parameter);
    }
}

NTSTATUS TmpStartWorker(void)
{
    KeInitializeSemaphore(&ready, 0, 0x7fffffff);
    return PsCreateSystemThread(nullptr, 0, nullptr, nullptr, nullptr, worker, nullptr);
}

void TmpQueueWorkItem(PWORK_QUEUE_ITEM item, ULONG type)
{
    (void)type;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&lock);
    InsertTailList(&queue, &item->List);
    KeReleaseSpinLock(&lock, irql);
    KeReleaseSemaphore(&ready, 0, 1, FALSE);
}
