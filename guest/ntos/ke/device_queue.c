#include "../ntos.h"

/*
 * device queues. Busy is the low byte of a word whose upper 56 bits are a hint, the entry before the last one taken by
 * key, which the next search by key starts from.
 */
static PKDEVICE_QUEUE_ENTRY queue_hint(PKDEVICE_QUEUE queue)
{
    return (PKDEVICE_QUEUE_ENTRY)(ULONG_PTR)queue->Hint;
}

static void set_hint(PKDEVICE_QUEUE queue, PKDEVICE_QUEUE_ENTRY hint)
{
    queue->Hint = (LONG64)(ULONG_PTR)hint;
}

/* an entry taken out by any other way must not stay the hint. */
static void unlink_entry(PKDEVICE_QUEUE queue, PKDEVICE_QUEUE_ENTRY entry)
{
    RemoveEntryList(&entry->DeviceListEntry);
    entry->Inserted = FALSE;
    if (queue_hint(queue) == entry)
        set_hint(queue, nullptr);
}

void NTAPI KeInitializeDeviceQueue(PKDEVICE_QUEUE queue)
{
    queue->Type = DeviceQueueObject;
    queue->Size = sizeof(KDEVICE_QUEUE);
    InitializeListHead(&queue->DeviceListHead);
    KeInitializeSpinLock(&queue->Lock);
    queue->Busy = FALSE;
    queue->Hint = 0;
}

/* FALSE when the queue was idle: it is busy now and the caller starts the entry itself. */
BOOLEAN NTAPI KeInsertDeviceQueue(PKDEVICE_QUEUE queue, PKDEVICE_QUEUE_ENTRY entry)
{
    ULONG64 lock = KiAcquireDispatcherLock();
    BOOLEAN inserted = queue->Busy;
    queue->Busy = TRUE;
    if (inserted)
        InsertTailList(&queue->DeviceListHead, &entry->DeviceListEntry);
    entry->Inserted = inserted;
    KiReleaseDispatcherLock(lock);
    return inserted;
}

BOOLEAN NTAPI KeInsertByKeyDeviceQueue(PKDEVICE_QUEUE queue, PKDEVICE_QUEUE_ENTRY entry, ULONG key)
{
    entry->SortKey = key;
    ULONG64 lock = KiAcquireDispatcherLock();
    BOOLEAN inserted = queue->Busy;
    queue->Busy = TRUE;
    if (inserted) {
        /* after every entry of the same or a lower key. */
        PLIST_ENTRY next = &queue->DeviceListHead;
        if (!IsListEmpty(next) &&
            key < CONTAINING_RECORD(next->Blink, KDEVICE_QUEUE_ENTRY, DeviceListEntry)->SortKey) {
            do
                next = next->Flink;
            while (key >= CONTAINING_RECORD(next, KDEVICE_QUEUE_ENTRY, DeviceListEntry)->SortKey);
        }
        InsertTailList(next, &entry->DeviceListEntry);
    }
    entry->Inserted = inserted;
    KiReleaseDispatcherLock(lock);
    return inserted;
}

/* the first entry, or none, and then the queue is no longer busy. */
PKDEVICE_QUEUE_ENTRY NTAPI KeRemoveDeviceQueue(PKDEVICE_QUEUE queue)
{
    ULONG64 lock = KiAcquireDispatcherLock();
    PKDEVICE_QUEUE_ENTRY entry = nullptr;
    if (IsListEmpty(&queue->DeviceListHead)) {
        queue->Busy = FALSE;
    } else {
        entry = CONTAINING_RECORD(queue->DeviceListHead.Flink, KDEVICE_QUEUE_ENTRY, DeviceListEntry);
        unlink_entry(queue, entry);
    }
    KiReleaseDispatcherLock(lock);
    return entry;
}

/* the first entry of a key at or above the given one, or the first of all when every key is below it. */
static PKDEVICE_QUEUE_ENTRY find_by_key(PKDEVICE_QUEUE queue, ULONG key)
{
    PLIST_ENTRY head = &queue->DeviceListHead;
    if (CONTAINING_RECORD(head->Blink, KDEVICE_QUEUE_ENTRY, DeviceListEntry)->SortKey < key)
        return CONTAINING_RECORD(head->Flink, KDEVICE_QUEUE_ENTRY, DeviceListEntry);
    PKDEVICE_QUEUE_ENTRY hint = queue_hint(queue);
    PLIST_ENTRY e = hint && key > hint->SortKey ? &hint->DeviceListEntry : head->Flink;
    while (key > CONTAINING_RECORD(e, KDEVICE_QUEUE_ENTRY, DeviceListEntry)->SortKey)
        e = e->Flink;
    return CONTAINING_RECORD(e, KDEVICE_QUEUE_ENTRY, DeviceListEntry);
}

PKDEVICE_QUEUE_ENTRY NTAPI KeRemoveByKeyDeviceQueue(PKDEVICE_QUEUE queue, ULONG key)
{
    ULONG64 lock = KiAcquireDispatcherLock();
    PKDEVICE_QUEUE_ENTRY entry = nullptr;
    if (IsListEmpty(&queue->DeviceListHead)) {
        queue->Busy = FALSE;
    } else {
        entry = find_by_key(queue, key);
        PLIST_ENTRY before = entry->DeviceListEntry.Blink;
        RemoveEntryList(&entry->DeviceListEntry);
        entry->Inserted = FALSE;
        set_hint(queue, before != &queue->DeviceListHead
                            ? CONTAINING_RECORD(before, KDEVICE_QUEUE_ENTRY, DeviceListEntry)
                            : nullptr);
    }
    KiReleaseDispatcherLock(lock);
    return entry;
}

/* as by key, but nothing at all from a queue that is not busy. */
PKDEVICE_QUEUE_ENTRY NTAPI KeRemoveByKeyDeviceQueueIfBusy(PKDEVICE_QUEUE queue, ULONG key)
{
    ULONG64 lock = KiAcquireDispatcherLock();
    PKDEVICE_QUEUE_ENTRY entry = nullptr;
    if (queue->Busy) {
        if (IsListEmpty(&queue->DeviceListHead)) {
            queue->Busy = FALSE;
        } else {
            PLIST_ENTRY e = queue->DeviceListHead.Flink;
            while (e != &queue->DeviceListHead &&
                   key > CONTAINING_RECORD(e, KDEVICE_QUEUE_ENTRY, DeviceListEntry)->SortKey)
                e = e->Flink;
            if (e == &queue->DeviceListHead)
                e = queue->DeviceListHead.Flink;
            entry = CONTAINING_RECORD(e, KDEVICE_QUEUE_ENTRY, DeviceListEntry);
            unlink_entry(queue, entry);
        }
    }
    KiReleaseDispatcherLock(lock);
    return entry;
}

BOOLEAN NTAPI KeRemoveEntryDeviceQueue(PKDEVICE_QUEUE queue, PKDEVICE_QUEUE_ENTRY entry)
{
    ULONG64 lock = KiAcquireDispatcherLock();
    BOOLEAN inserted = entry->Inserted;
    if (inserted)
        unlink_entry(queue, entry);
    KiReleaseDispatcherLock(lock);
    return inserted;
}
