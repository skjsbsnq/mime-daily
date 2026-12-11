#include "../ntos.h"

typedef struct IO_WORKITEM IO_WORKITEM;
typedef void (NTAPI *IO_ROUTINE)(PDEVICE_OBJECT object, PVOID context);
typedef void (NTAPI *IO_ROUTINE_EX)(PVOID object, PVOID context, IO_WORKITEM *item);
struct IO_WORKITEM {
    WORK_QUEUE_ITEM Work;
    PVOID Object, Routine, Context;
    BOOLEAN Extended;
};

/* Critical, delayed and hypercritical queues share idle system workers. */
static LIST_ENTRY g_queues[3];
static KSEMAPHORE g_ready;
static ULONG g_workers, g_busy;

static void NTAPI worker(PVOID parameter)
{
    static const UCHAR order[] = {2, 0, 1};
    static const UCHAR priority[] = {13, 12, 15};
    for (;;) {
        KeWaitForSingleObject(&g_ready, Executive, KernelMode, FALSE, nullptr);
        ULONG64 lock = KiAcquireDispatcherLock();
        ULONG type = 0;
        for (ULONG i = 0; i < RTL_NUMBER_OF(order); i++) {
            type = order[i];
            if (!IsListEmpty(&g_queues[type]))
                break;
        }
        ASSERT(!IsListEmpty(&g_queues[type]));
        WORK_QUEUE_ITEM *item = CONTAINING_RECORD(RemoveHeadList(&g_queues[type]), WORK_QUEUE_ITEM, List);
        WORK_ROUTINE routine = item->Routine;
        PVOID arg = item->Parameter;
        /* For I/O work, snapshot the invocation before permitting another enqueue.
         * The routine can free or requeue its own item. */
        IO_WORKITEM io;
        if (!routine)
            io = *(IO_WORKITEM *)item;
        item->List.Flink = nullptr;
        ++g_busy;
        BOOLEAN grow = g_busy == g_workers && g_workers < 16;
        if (grow)
            ++g_workers;
        KiReleaseDispatcherLock(lock);
        if (grow && !NT_SUCCESS(PsCreateSystemThread(nullptr, 0, nullptr, nullptr, nullptr, worker, nullptr))) {
            lock = KiAcquireDispatcherLock();
            --g_workers;
            KiReleaseDispatcherLock(lock);
        }
        KiSetPriorityThread(KiCurrentThread(), priority[type]);
        if (routine) {
            routine(arg);
        } else {
            if (io.Extended)
                ((IO_ROUTINE_EX)io.Routine)(io.Object, io.Context, (IO_WORKITEM *)item);
            else
                ((IO_ROUTINE)io.Routine)(io.Object, io.Context);
            ObDereferenceObject(io.Object);
        }
        lock = KiAcquireDispatcherLock();
        --g_busy;
        KiReleaseDispatcherLock(lock);
    }
}

NTSTATUS ExpInitializeWorkQueues(void)
{
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_queues); i++)
        InitializeListHead(&g_queues[i]);
    KeInitializeSemaphore(&g_ready, 0, 0x7fffffff);
    g_workers = 1;
    return PsCreateSystemThread(nullptr, 0, nullptr, nullptr, nullptr, worker, nullptr);
}

static void publish(WORK_QUEUE_ITEM *item, ULONG type)
{
    ASSERT(type < RTL_NUMBER_OF(g_queues) && !item->List.Flink);
    InsertTailList(&g_queues[type], &item->List);
    KeReleaseSemaphore(&g_ready, 0, 1, FALSE);
}

void NTAPI ExQueueWorkItem(WORK_QUEUE_ITEM *item, ULONG type)
{
    ASSERT(item->Routine);
    ULONG64 lock = KiAcquireDispatcherLock();
    publish(item, type);
    KiReleaseDispatcherLock(lock);
}

ULONG NTAPI IoSizeofWorkItem(void)
{
    return sizeof(IO_WORKITEM);
}

void NTAPI IoInitializeWorkItem(PVOID object, IO_WORKITEM *item)
{
    memset(item, 0, sizeof(*item));
    item->Object = object;
}

void NTAPI IoUninitializeWorkItem(IO_WORKITEM *item)
{
    ASSERT(!item->Work.List.Flink);
    item->Object = nullptr;
}

IO_WORKITEM *NTAPI IoAllocateWorkItem(PDEVICE_OBJECT device)
{
    IO_WORKITEM *item = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*item), KI_TAG('I','o','W','k'));
    if (item)
        IoInitializeWorkItem(device, item);
    return item;
}

void NTAPI IoFreeWorkItem(IO_WORKITEM *item)
{
    IoUninitializeWorkItem(item);
    ExFreePool(item);
}

static BOOLEAN queue_io(IO_WORKITEM *item, PVOID routine, BOOLEAN extended, ULONG type, PVOID context)
{
    ASSERT(item->Object && routine);
    ULONG64 lock = KiAcquireDispatcherLock();
    if (item->Work.List.Flink) {
        KiReleaseDispatcherLock(lock);
        return FALSE;
    }
    ObReferenceObject(item->Object);
    item->Routine = routine;
    item->Extended = extended;
    item->Context = context;
    publish(&item->Work, type);
    KiReleaseDispatcherLock(lock);
    return TRUE;
}

void NTAPI IoQueueWorkItem(IO_WORKITEM *item, IO_ROUTINE routine, ULONG type, PVOID context)
{
    ASSERT(queue_io(item, (PVOID)routine, FALSE, type, context));
}

void NTAPI IoQueueWorkItemEx(IO_WORKITEM *item, IO_ROUTINE_EX routine, ULONG type, PVOID context)
{
    ASSERT(queue_io(item, (PVOID)routine, TRUE, type, context));
}

BOOLEAN NTAPI IoTryQueueWorkItem(IO_WORKITEM *item, IO_ROUTINE_EX routine, ULONG type, PVOID context)
{
    return queue_io(item, (PVOID)routine, TRUE, type, context);
}
