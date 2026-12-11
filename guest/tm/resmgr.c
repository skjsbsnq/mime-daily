#include "journal.h"
#include <mime/ktm.h>

typedef struct {
    ULONG Key;
    ULONG Code;
    LARGE_INTEGER Clock;
    ULONG ArgumentLength;
    ULONG Padding;
} TM_NOTIFICATION32;
MIME_FIELD_AT(TM_NOTIFICATION32, Clock, 8);
MIME_FIELD_AT(TM_NOTIFICATION32, ArgumentLength, 16);
MIME_STATIC_ASSERT(sizeof(TM_NOTIFICATION32) == 24, "x86 KTM notification header");

BOOLEAN TmpNotificationUserRange32(const void *pointer, SIZE_T size);

KMUTANT TmpAllCRMListMutex;
LIST_ENTRY TmpAllCRMList;

/* a request for the next notification that waits for one, answered through the completion port. */
typedef struct TM_NOTIFICATION_REQUEST {
    LIST_ENTRY Entry;
    PVOID Buffer;
    ULONG Length;
    NTSTATUS Status;
    ULONG Information;
    PKTHREAD Thread;
    PVOID Port;
    KAPC Apc;
    ULONG_PTR Key;
    ULONG_PTR Context;
    BOOLEAN Wow32;
} TM_NOTIFICATION_REQUEST;

#define IO_COMPLETION_QUERY_STATE 0x0001
#define IO_COMPLETION_MODIFY_STATE 0x0002

static ULONG packet_size(const KTMNOTIFICATION_PACKET *packet, BOOLEAN wow32)
{
    return (wow32 ? sizeof(TM_NOTIFICATION32) : sizeof(TRANSACTION_NOTIFICATION)) +
           packet->Notification.ArgumentLength;
}

static NTSTATUS store_notification(KPROCESSOR_MODE mode, PVOID buffer, const KTMNOTIFICATION_PACKET *packet,
                                   BOOLEAN wow32)
{
    const TRANSACTION_NOTIFICATION *notice = &packet->Notification;
    if (!wow32)
        return TmpStore(mode, buffer, notice, packet_size(packet, FALSE));
    TM_NOTIFICATION32 narrow = {
        .Key = (ULONG)(ULONG_PTR)notice->TransactionKey,
        .Code = notice->TransactionNotification,
        .Clock = notice->TmVirtualClock,
        .ArgumentLength = notice->ArgumentLength,
    };
    NTSTATUS status = TmpStore(mode, buffer, &narrow, sizeof(narrow));
    if (NT_SUCCESS(status) && narrow.ArgumentLength)
        status = TmpStore(mode, (PUCHAR)buffer + sizeof(narrow), packet->Argument, narrow.ArgumentLength);
    return status;
}

static void free_packet(KTMNOTIFICATION_PACKET *packet)
{
    if (packet->Enlistment)
        ObDereferenceObject(packet->Enlistment);
    TmpFree(packet);
}

static void free_packets(PLIST_ENTRY list)
{
    while (!IsListEmpty(list))
        free_packet(CONTAINING_RECORD(RemoveHeadList(list), KTMNOTIFICATION_PACKET, Entry));
}

/* takes every notification out of the queue, which is empty and unsignaled after. the caller holds its mutex. */
static void rundown_queue(PKRESOURCEMANAGER rm, PLIST_ENTRY list)
{
    InitializeListHead(list);
    while (!IsListEmpty(&rm->NotificationQueue.EntryListHead))
        InsertTailList(list, RemoveHeadList(&rm->NotificationQueue.EntryListHead));
    rm->NotificationQueue.Count = 0;
    KeResetEvent(&rm->NotificationAvailable);
}

/* ------------------------------------------------------------ requests through a completion port */

/* the port is the one the resource manager was bound to. the answer is the packet a wait on the port takes. */
static void complete_request(TM_NOTIFICATION_REQUEST *request, const KTMNOTIFICATION_PACKET *packet)
{
    if (request->Status == STATUS_SUCCESS && packet) {
        NTSTATUS copied = store_notification(UserMode, request->Buffer, packet, request->Wow32);
        if (!NT_SUCCESS(copied))
            request->Status = copied;
    }
    IopQueueCompletion(request->Port, (PVOID)request->Key, (PVOID)request->Context,
                       request->Status, request->Information);
    ObDereferenceObject(request->Port);
    ObDereferenceObject(request->Thread);
    TmpFree(request);
}

/* runs in the thread that asked, whose buffer the notification goes to. */
static void NTAPI complete_request_apc(PKAPC apc, PKNORMAL_ROUTINE *normal, PVOID *context, PVOID *argument1,
                                       PVOID *argument2)
{
    (void)normal, (void)context, (void)argument2;
    KTMNOTIFICATION_PACKET *packet = *argument1;
    complete_request(CONTAINING_RECORD(apc, TM_NOTIFICATION_REQUEST, Apc), packet);
    if (packet)
        free_packet(packet);
}

static BOOLEAN queue_request_completion(TM_NOTIFICATION_REQUEST *request, NTSTATUS status,
                                        KTMNOTIFICATION_PACKET *packet, ULONG needed)
{
    request->Status = status;
    request->Information = needed;
    KeInitializeApc(&request->Apc, request->Thread, OriginalApcEnvironment, complete_request_apc, nullptr, nullptr,
                    KernelMode, nullptr);
    return KeInsertQueueApc(&request->Apc, packet, nullptr, 0);
}

static void rundown_requests(PKRESOURCEMANAGER rm)
{
    TmpLock(&rm->NotificationMutex);
    while (!IsListEmpty(&rm->CompletionBinding.NotificationListHead)) {
        TM_NOTIFICATION_REQUEST *request = CONTAINING_RECORD(
            RemoveHeadList(&rm->CompletionBinding.NotificationListHead), TM_NOTIFICATION_REQUEST, Entry);
        request->Status = STATUS_CANCELLED_;
        complete_request(request, nullptr);
    }
    TmpUnlock(&rm->NotificationMutex);
}

/*
 * a notification for the requests that wait: the first one whose buffer holds it takes it. when none does, the
 * first one fails with the size it takes and the notification is left for the queue. returns whether it was taken.
 */
static BOOLEAN hand_to_request(PKRESOURCEMANAGER rm, KTMNOTIFICATION_PACKET *packet)
{
    PLIST_ENTRY head = &rm->CompletionBinding.NotificationListHead;
    if (!(rm->Flags & KRM_FLAG_PORT_BOUND))
        return FALSE;
    ULONG native_size = packet_size(packet, FALSE);
    ULONG x86_size = packet_size(packet, TRUE);
    while (!IsListEmpty(head)) {
        TM_NOTIFICATION_REQUEST *request = nullptr;
        for (PLIST_ENTRY entry = head->Flink; entry != head; entry = entry->Flink) {
            TM_NOTIFICATION_REQUEST *candidate = CONTAINING_RECORD(entry, TM_NOTIFICATION_REQUEST, Entry);
            if (candidate->Length >= (candidate->Wow32 ? x86_size : native_size)) {
                request = candidate;
                break;
            }
        }
        BOOLEAN fits = request != nullptr;
        if (!fits)
            request = CONTAINING_RECORD(head->Flink, TM_NOTIFICATION_REQUEST, Entry);
        RemoveEntryList(&request->Entry);
        if (queue_request_completion(request, fits ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL,
                                     fits ? packet : nullptr, request->Wow32 ? x86_size : native_size))
            return fits;
        /* the thread that asked is gone. */
        request->Status = STATUS_CANCELLED_;
        complete_request(request, nullptr);
    }
    return FALSE;
}

/* ------------------------------------------------------------ notifications */

/*
 * TmpSetNotificationResourceManager of tm.sys 26300. a resource manager of the kernel is called at once and its
 * answer returned. any other gets the notification in its queue, and the answer is STATUS_PENDING.
 */
NTSTATUS TmpSetNotificationResourceManager(PKRESOURCEMANAGER rm, PKENLISTMENT enlistment, PVOID key, ULONG notification,
                                           ULONG argument_length, const void *argument)
{
    TmpLock(&rm->Mutex);
    PKTM tm = rm->Tm;
    if (!tm) {
        TmpUnlock(&rm->Mutex);
        return STATUS_TRANSACTIONMANAGER_NOT_FOUND_;
    }
    LARGE_INTEGER clock = TmpReadVirtualClock(tm);
    TmpUnlock(&rm->Mutex);

    PTM_RM_NOTIFICATION routine = rm->NotificationRoutine;
    if (routine && !(rm->Flags & KRM_FLAG_NO_CALLBACK)) {
        LARGE_INTEGER told = clock;
        NTSTATUS status = routine(enlistment, rm->Key, key, notification, &told, argument_length, (PVOID)argument);
        if (told.QuadPart != clock.QuadPart) {
            TmpLock(&rm->Mutex);
            TmpAdjustVirtualClock(rm->Tm, &told);
            TmpUnlock(&rm->Mutex);
        }
        return status;
    }

    if (argument_length >= 0xFFFFDFFF)
        return STATUS_INVALID_PARAMETER;
    /* the notifications that end an enlistment must not fail for want of memory: they use the packet it keeps. */
    KTMNOTIFICATION_PACKET *packet = nullptr;
    if (enlistment && !argument_length &&
        (enlistment->Flags & KEN_FLAG_SUPERIOR
             ? notification == TRANSACTION_NOTIFY_COMMIT_COMPLETE || notification == TRANSACTION_NOTIFY_ROLLBACK
             : notification == TRANSACTION_NOTIFY_COMMIT || notification == TRANSACTION_NOTIFY_ROLLBACK)) {
        TmpLock(&enlistment->Mutex);
        if (!(enlistment->Flags & KEN_FLAG_FINAL_NOTIFICATION_USED)) {
            packet = enlistment->FinalNotification;
            __atomic_or_fetch(&enlistment->Flags, KEN_FLAG_FINAL_NOTIFICATION_USED, __ATOMIC_SEQ_CST);
        }
        TmpUnlock(&enlistment->Mutex);
    }
    if (!packet) {
        packet = TmpAllocate(sizeof(*packet) + argument_length, TM_TAG('N', 'o'));
        if (!packet)
            return STATUS_INSUFFICIENT_RESOURCES;
    }
    /* kept for the routine a kernel resource manager enables later, which gets what was queued meanwhile. */
    packet->Enlistment = nullptr;
    if (enlistment && routine) {
        packet->Enlistment = enlistment;
        ObReferenceObject(enlistment);
    }
    packet->Notification.TransactionKey = key;
    packet->Notification.TransactionNotification = notification;
    packet->Notification.TmVirtualClock = clock;
    packet->Notification.ArgumentLength = argument_length;
    if (argument_length)
        memcpy(packet->Argument, argument, argument_length);

    TmpLock(&rm->NotificationMutex);
    if (!hand_to_request(rm, packet)) {
        InsertTailList(&rm->NotificationQueue.EntryListHead, &packet->Entry);
        rm->NotificationQueue.Count++;
        KeSetEvent(&rm->NotificationAvailable, 0, FALSE);
    }
    TmpUnlock(&rm->NotificationMutex);
    return STATUS_PENDING;
}

/* the notification into the caller's buffer, or back to the head of the queue when it does not fit. */
static NTSTATUS capture_or_requeue(PKRESOURCEMANAGER rm, KPROCESSOR_MODE mode, KTMNOTIFICATION_PACKET *packet,
                                   PVOID buffer, ULONG length, PULONG return_length, BOOLEAN wow32)
{
    ULONG needed = packet_size(packet, wow32);
    NTSTATUS status = needed <= length ? store_notification(mode, buffer, packet, wow32)
                                       : STATUS_BUFFER_TOO_SMALL;
    if (return_length) {
        NTSTATUS stored = TmpStore(mode, return_length, &needed, sizeof(needed));
        if (NT_SUCCESS(status) && !NT_SUCCESS(stored))
            status = stored;
    }
    if (!NT_SUCCESS(status)) {
        InsertHeadList(&rm->NotificationQueue.EntryListHead, &packet->Entry);
        rm->NotificationQueue.Count++;
        KeSetEvent(&rm->NotificationAvailable, 0, FALSE);
    }
    return status;
}

static KTMNOTIFICATION_PACKET *take_packet(PKRESOURCEMANAGER rm)
{
    KTMNOTIFICATION_PACKET *packet = nullptr;
    if (!IsListEmpty(&rm->NotificationQueue.EntryListHead)) {
        packet = CONTAINING_RECORD(RemoveHeadList(&rm->NotificationQueue.EntryListHead), KTMNOTIFICATION_PACKET,
                                   Entry);
        rm->NotificationQueue.Count--;
    }
    if (IsListEmpty(&rm->NotificationQueue.EntryListHead))
        KeResetEvent(&rm->NotificationAvailable);
    return packet;
}

/*
 * windows waits on a kernel queue here. the resource manager is signaled while it has notifications, so a wait
 * for the object and a look under the mutex does the same; another thread may have taken what woke this one.
 */
static NTSTATUS get_notification(PKRESOURCEMANAGER rm, KPROCESSOR_MODE mode, PVOID buffer, ULONG length,
                                 PLARGE_INTEGER timeout, PULONG return_length, BOOLEAN wow32)
{
    LARGE_INTEGER deadline;
    if (timeout && timeout->QuadPart < 0) {
        KeQuerySystemTime(&deadline);
        deadline.QuadPart -= timeout->QuadPart;
        timeout = &deadline;
    }
    for (;;) {
        NTSTATUS status = KeWaitForSingleObject(&rm->NotificationAvailable, WrQueue, mode, FALSE, timeout);
        if (status != STATUS_SUCCESS)
            return status;
        TmpLock(&rm->NotificationMutex);
        KTMNOTIFICATION_PACKET *packet = take_packet(rm);
        if (packet)
            status = capture_or_requeue(rm, mode, packet, buffer, length, return_length, wow32);
        TmpUnlock(&rm->NotificationMutex);
        if (!packet)
            continue;
        if (NT_SUCCESS(status))
            free_packet(packet);
        return status;
    }
}

static NTSTATUS get_notification_async(PKRESOURCEMANAGER rm, KPROCESSOR_MODE mode, ULONG_PTR context, PVOID buffer,
                                       ULONG length, PULONG return_length, BOOLEAN wow32)
{
    TmpLock(&rm->Mutex);
    TmpLock(&rm->NotificationMutex);
    if (!(rm->Flags & KRM_FLAG_PORT_BOUND) || PsGetCurrentProcess() != rm->CompletionBinding.BindingProcess) {
        TmpUnlock(&rm->NotificationMutex);
        TmpUnlock(&rm->Mutex);
        return STATUS_INVALID_DEVICE_STATE;
    }
    PVOID port = rm->CompletionBinding.Port;
    ULONG_PTR key = rm->CompletionBinding.Key;
    ObReferenceObject(port);
    TmpUnlock(&rm->Mutex);

    NTSTATUS status;
    KTMNOTIFICATION_PACKET *packet = take_packet(rm);
    if (packet) {
        status = capture_or_requeue(rm, mode, packet, buffer, length, return_length, wow32);
        if (NT_SUCCESS(status))
            free_packet(packet);
        ObDereferenceObject(port);
    } else {
        TM_NOTIFICATION_REQUEST *request = TmpAllocate(sizeof(*request), TM_TAG('N', 'R'));
        if (!request) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            ObDereferenceObject(port);
        } else {
            request->Context = context;
            request->Key = key;
            request->Buffer = buffer;
            request->Length = length;
            request->Thread = KeGetCurrentThread();
            ObReferenceObject(request->Thread);
            request->Port = port;
            request->Wow32 = wow32;
            InsertHeadList(&rm->CompletionBinding.NotificationListHead, &request->Entry);
            status = STATUS_PENDING;
        }
    }
    TmpUnlock(&rm->NotificationMutex);
    return status;
}

NTSTATUS NTAPI NtGetNotificationResourceManager(HANDLE handle, PVOID notification, ULONG length,
                                                PLARGE_INTEGER timeout, PULONG return_length, ULONG asynchronous,
                                                ULONG_PTR context)
{
    KPROCESSOR_MODE mode = ExGetPreviousMode();
    LARGE_INTEGER time = {};
    ULONG_PTR address = (ULONG_PTR)notification;
    BOOLEAN wow32 = mode == UserMode && (address & ~0xffffffffull) == MIME_KTM_WOW_POINTER;
    if (wow32) {
        notification = (PVOID)(ULONG_PTR)(ULONG)address;
        if ((length && !notification) || !TmpNotificationUserRange32(notification, length) ||
            (timeout && !TmpNotificationUserRange32(timeout, sizeof(*timeout))) ||
            (return_length && !TmpNotificationUserRange32(return_length, sizeof(*return_length))) ||
            context > 0xffffffffull)
            return STATUS_ACCESS_VIOLATION;
    }
    NTSTATUS status = TmpProbeWrite(mode, notification, length, 8);
    if (NT_SUCCESS(status) && timeout)
        status = TmpCaptureValue(mode, timeout, &time, sizeof(time), 1);
    if (NT_SUCCESS(status))
        status = TmpProbeUlong(mode, return_length);
    if (!NT_SUCCESS(status))
        return status;
    PKRESOURCEMANAGER rm;
    status = ObReferenceObjectByHandle(handle, RESOURCEMANAGER_GET_NOTIFICATION, TmResourceManagerObjectType, mode,
                                       (PVOID *)&rm, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    if (asynchronous)
        status = get_notification_async(rm, mode, context, notification, length, return_length, wow32);
    else
        status = get_notification(rm, mode, notification, length, timeout ? &time : nullptr, return_length, wow32);
    ObDereferenceObject(rm);
    return status;
}

/*
 * a resource manager of the kernel gets its notifications through a routine. what queued up before is handed to
 * it now.
 */
NTSTATUS NTAPI TmEnableCallbacks(PKRESOURCEMANAGER rm, PTM_RM_NOTIFICATION routine, PVOID key)
{
    NTSTATUS status = STATUS_SUCCESS;
    LIST_ENTRY queued;
    if (!routine)
        return STATUS_UNSUCCESSFUL;
    TmpLock(&rm->Mutex);
    rm->NotificationRoutine = routine;
    if (key)
        rm->Key = key;
    rm->Flags &= ~(ULONG)KRM_FLAG_NO_CALLBACK;
    TmpLock(&rm->NotificationMutex);
    rundown_queue(rm, &queued);
    TmpUnlock(&rm->Mutex);
    TmpUnlock(&rm->NotificationMutex);
    while (!IsListEmpty(&queued)) {
        KTMNOTIFICATION_PACKET *packet = CONTAINING_RECORD(RemoveHeadList(&queued), KTMNOTIFICATION_PACKET, Entry);
        status = TmpSetNotificationResourceManager(rm, packet->Enlistment, packet->Notification.TransactionKey,
                                                   packet->Notification.TransactionNotification,
                                                   packet->Notification.ArgumentLength, packet->Argument);
        free_packet(packet);
    }
    return status;
}

/* ------------------------------------------------------------ the object */

/* TmInitializeResourceManager of tm.sys 26300. the object is clear. */
static NTSTATUS initialize_rm(PKRESOURCEMANAGER rm, const GUID *id, ULONG options, PKTM tm,
                              PCUNICODE_STRING description)
{
    rm->cookie = 0xB00B0002;
    rm->Flags = KRM_FLAG_NO_CALLBACK;
    if (options & RESOURCE_MANAGER_VOLATILE) {
        rm->Flags |= KRM_FLAG_VOLATILE;
    } else if (tm) {
        /* a resource manager that recovers needs a transaction manager with a log. */
        TmpLock(&tm->Mutex);
        ULONG flags = tm->Flags;
        TmpUnlock(&tm->Mutex);
        if (flags & KTM_FLAG_VOLATILE)
            return STATUS_TM_VOLATILE_;
    }
    TmpNamespaceInitialize(&rm->Enlistments, offsetof(KENLISTMENT, NamespaceLink), offsetof(KENLISTMENT, EnlistmentId));
    if (id)
        rm->RmId = *id;
    else
        TmpCreateGuid(&rm->RmId);
    KeInitializeEvent(&rm->NotificationAvailable, NotificationEvent, FALSE);
    InitializeListHead(&rm->NotificationQueue.EntryListHead);
    KeInitializeMutex(&rm->NotificationMutex, 0);
    KeInitializeMutex(&rm->Mutex, 0);
    InitializeListHead(&rm->EnlistmentHead);
    InitializeListHead(&rm->ProtocolListHead);
    InitializeListHead(&rm->PendingPropReqListHead);
    InitializeListHead(&rm->CompletionBinding.NotificationListHead);
    if (tm) {
        rm->Tm = tm;
        NTSTATUS status = TmpNamespaceInsert(&tm->ResourceManagers, tm, rm);
        if (!NT_SUCCESS(status)) {
            rm->Tm = nullptr;
            return status;
        }
    }
    if (options & RESOURCE_MANAGER_COMMUNICATION) {
        rm->Flags |= KRM_FLAG_COMMUNICATION;
        TmpLock(&TmpAllCRMListMutex);
        InsertTailList(&TmpAllCRMList, &rm->CRMListEntry);
        TmpUnlock(&TmpAllCRMListMutex);
    }
    rm->State = KResourceManagerOnline;
    return TmpDuplicateString(description, &rm->Description);
}

NTSTATUS TmpRestoreRm(PKTM tm, const GUID *id, ULONG options, PCUNICODE_STRING description, PKRESOURCEMANAGER *result)
{
    NTSTATUS status = TmpNamespaceLookup(&tm->ResourceManagers, id, (PVOID *)result);
    if (status != STATUS_OBJECT_NAME_NOT_FOUND)
        return status;
    PKRESOURCEMANAGER rm;
    status = ObCreateObject(TmResourceManagerObjectType, nullptr, KernelMode, sizeof(*rm), (PVOID *)&rm);
    if (!NT_SUCCESS(status))
        return status;
    memset(rm, 0, sizeof(*rm));
    status = ObAssignSecurity(rm, nullptr, tm, KernelMode);
    if (NT_SUCCESS(status))
        status = initialize_rm(rm, id, options, tm, description);
    if (!NT_SUCCESS(status))
        ObDereferenceObject(rm);
    else
        *result = rm;
    return status;
}

/*
 * what windows does in the open procedure of the type, called here for each handle this module makes: a resource
 * manager that was closed starts over with an empty queue, and one for communication hears of the transaction
 * managers that are online.
 */
static void rm_opened(PKRESOURCEMANAGER rm)
{
    LIST_ENTRY stale;
    InitializeListHead(&stale);
    TmpLock(&rm->Mutex);
    if (rm->State == KResourceManagerOffline) {
        TmpLock(&rm->NotificationMutex);
        rundown_queue(rm, &stale);
        TmpUnlock(&rm->NotificationMutex);
        TmpNamespaceActivate(&rm->Enlistments);
        rm->State = KResourceManagerOnline;
    }
    ULONG flags = rm->Flags;
    TmpUnlock(&rm->Mutex);
    if (flags & KRM_FLAG_COMMUNICATION)
        TmpNamespaceForEach(&TmpTmNamespace, TmpNotifyResourceManagerTmOnline, rm);
    free_packets(&stale);
}

NTSTATUS TmpExpireNamespaceResourceManager(PVOID rm, PVOID context)
{
    (void)context;
    TmpNamespaceExpire(&((PKRESOURCEMANAGER)rm)->Enlistments);
    return STATUS_SUCCESS;
}

/*
 * the last handle is gone: every enlistment loses its resource manager, which rolls back the transactions it can
 * still roll back. the resource manager stays with its transaction manager while enlistments are left, to be
 * opened again. the caller holds the mutex. returns the transaction manager to take it out of.
 */
static PKTM rm_last_close(PKRESOURCEMANAGER rm)
{
    PKENLISTMENT anchor = nullptr;
    for (PLIST_ENTRY entry = rm->EnlistmentHead.Flink; entry != &rm->EnlistmentHead;) {
        PKENLISTMENT enlistment = CONTAINING_RECORD(entry, KENLISTMENT, NextSameRm);
        if (enlistment->Flags & KEN_FLAG_FINALIZED) {
            entry = entry->Flink;
            continue;
        }
        ObReferenceObject(enlistment);
        TmpUnlock(&rm->Mutex);
        TmpRmDisconnectTransaction(enlistment);
        TmpLock(&rm->Mutex);
        /* the list changed meanwhile. the walk goes on after the last enlistment that is still in it. */
        if (anchor && (anchor->Flags & KEN_FLAG_FINALIZED)) {
            ObDereferenceObject(anchor);
            anchor = nullptr;
        }
        if (!(enlistment->Flags & KEN_FLAG_FINALIZED)) {
            if (anchor)
                ObDereferenceObject(anchor);
            anchor = enlistment;
            ObReferenceObject(anchor);
        }
        entry = anchor ? anchor->NextSameRm.Flink : rm->EnlistmentHead.Flink;
        ObDereferenceObject(enlistment);
    }
    if (anchor)
        ObDereferenceObject(anchor);

    PKTM tm = nullptr;
    rm->State = KResourceManagerOffline;
    __atomic_and_fetch(&rm->Flags, ~(ULONG)KRM_FLAG_RECOVERY_STARTED, __ATOMIC_SEQ_CST);
    TmpNamespaceExpire(&rm->Enlistments);
    if (!(rm->Flags & KRM_FLAG_JOURNALED) && TmpNamespaceIsEmpty(&rm->Enlistments)) {
        rm->NamespaceLink.Expired = TRUE;
        tm = rm->Tm;
        rm->Tm = nullptr;
    }
    rm->Flags |= KRM_FLAG_NO_CALLBACK;
    rm->NotificationRoutine = nullptr;
    rm->Key = nullptr;
    TmpDeleteProtocolsResourceManager(rm);
    return tm;
}

static void unbind_port(PKRESOURCEMANAGER rm)
{
    rundown_requests(rm);
    ObDereferenceObject(rm->CompletionBinding.Port);
    rm->CompletionBinding.Port = nullptr;
    __atomic_and_fetch(&rm->Flags, ~(ULONG)KRM_FLAG_PORT_BOUND, __ATOMIC_SEQ_CST);
}

static void close_rm(PEPROCESS process, PVOID object, ULONG handle_count)
{
    PKRESOURCEMANAGER rm = object;
    PKTM tm = nullptr;
    TmpLock(&rm->Mutex);
    /* the process the port was bound for closed its last handle: nothing of it waits any longer. */
    if ((rm->Flags & KRM_FLAG_PORT_BOUND) && rm->CompletionBinding.BindingProcess == process &&
        (handle_count == 1 || !MimeTmHasHandle(process, rm)))
        unbind_port(rm);
    if (handle_count == 1)
        tm = rm_last_close(rm);
    TmpUnlock(&rm->Mutex);
    if (tm)
        TmpNamespaceRemove(&tm->ResourceManagers, tm, rm);
}

static void delete_rm(PVOID object)
{
    PKRESOURCEMANAGER rm = object;
    LIST_ENTRY queued;
    if (rm->State == KResourceManagerUninitialized)
        return;
    TmpLock(&rm->Mutex);
    if (rm->Flags & KRM_FLAG_COMMUNICATION) {
        TmpLock(&TmpAllCRMListMutex);
        RemoveEntryList(&rm->CRMListEntry);
        TmpUnlock(&TmpAllCRMListMutex);
        __atomic_and_fetch(&rm->Flags, ~(ULONG)KRM_FLAG_COMMUNICATION, __ATOMIC_SEQ_CST);
    }
    if (rm->Flags & KRM_FLAG_PORT_BOUND)
        unbind_port(rm);
    TmpLock(&rm->NotificationMutex);
    rundown_queue(rm, &queued);
    TmpUnlock(&rm->NotificationMutex);
    PKTM tm = rm->Tm;
    rm->Tm = nullptr;
    TmpFreeString(&rm->Description);
    TmpUnlock(&rm->Mutex);
    if (tm)
        TmpNamespaceRemove(&tm->ResourceManagers, tm, rm);
    free_packets(&queued);
}

void TmpInitializeResourceManagerType(void)
{
    OBJECT_TYPE_INITIALIZER init = {};
    init.PoolType = NonPagedPoolNx;
    init.ValidAccessMask = RESOURCEMANAGER_ALL_ACCESS;
    init.DefaultObjectSize = sizeof(KRESOURCEMANAGER);
    /* a resource manager is signaled while it has notifications to read. */
    init.Waitable = TRUE;
    init.PutSecurity = TmpPutSecurity;
    init.CloseProcedure = close_rm;
    init.DeleteProcedure = delete_rm;
    ObSetGenericMapping(&init, 0x120001, 0x12007E, 0x12005C, 0x1F007F);
    TmResourceManagerObjectType = ObCreateObjectType(L"TmRm", &init);
    KeInitializeMutex(&TmpAllCRMListMutex, 0);
    InitializeListHead(&TmpAllCRMList);
}

/* the attributes are the caller's own for kernel mode and captured ones for user mode. */
NTSTATUS TmpCreateResourceManager(KPROCESSOR_MODE mode, ACCESS_MASK access, PKTM tm, const GUID *id,
                                  POBJECT_ATTRIBUTES attributes, ULONG options, PCUNICODE_STRING description,
                                  PHANDLE handle)
{
    PKRESOURCEMANAGER rm;
    NTSTATUS status = ObCreateObject(TmResourceManagerObjectType, attributes, mode, sizeof(*rm), (PVOID *)&rm);
    if (!NT_SUCCESS(status))
        return status;
    memset(rm, 0, sizeof(*rm));
    status = initialize_rm(rm, id, options, tm, description);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(rm);
        return status;
    }
    ObReferenceObject(rm);
    status = ObInsertObjectNamed(rm, attributes, access, mode, handle);
    if (!NT_SUCCESS(status) || status == STATUS_OBJECT_NAME_EXISTS_) {
        /* no handle to this one came to be, so none will be closed: what the close of the last one does is done here. */
        TmpLock(&rm->Mutex);
        PKTM removed = rm_last_close(rm);
        TmpUnlock(&rm->Mutex);
        if (removed)
            TmpNamespaceRemove(&removed->ResourceManagers, removed, rm);
    } else {
        status = TmpJournalRegisterRm(tm, rm, options);
        if (NT_SUCCESS(status))
            rm_opened(rm);
        else
            ZwClose(*handle);
    }
    ObDereferenceObject(rm);
    return status;
}

/* ------------------------------------------------------------ services */

NTSTATUS NTAPI NtCreateResourceManager(PHANDLE handle, ACCESS_MASK access, HANDLE tm_handle, LPGUID rm_guid,
                                       POBJECT_ATTRIBUTES attributes, ULONG options, PUNICODE_STRING description)
{
    KPROCESSOR_MODE mode = ExGetPreviousMode();
    UNICODE_STRING text = {};
    BOOLEAN has_text = FALSE;
    GUID id;
    TM_ATTRIBUTES captured = {};
    PKTM tm = nullptr;
    if (mode == KernelMode && !rm_guid)
        return STATUS_INVALID_PARAMETER;
    NTSTATUS status = TmpProbeHandle(mode, handle);
    if (NT_SUCCESS(status))
        status = TmpCaptureString(mode, description, &text, &has_text);
    if (NT_SUCCESS(status))
        status = TmpCaptureValue(mode, rm_guid, &id, sizeof(id), 4);
    if (!NT_SUCCESS(status))
        goto done;
    /* the handle of no transaction manager is the kernel's alone to give. */
    BOOLEAN no_tm = tm_handle == (HANDLE)(LONG_PTR)-2;
    if (options > RESOURCE_MANAGER_MAXIMUM_OPTION || (has_text && text.Length > MAX_DESCRIPTION_BYTES)) {
        status = STATUS_INVALID_PARAMETER;
        goto done;
    }
    if (no_tm && mode != KernelMode) {
        status = STATUS_INVALID_HANDLE;
        goto done;
    }
    if (!no_tm) {
        status = ObReferenceObjectByHandle(tm_handle, TRANSACTIONMANAGER_CREATE_RM, TmTransactionManagerObjectType,
                                           mode, (PVOID *)&tm, nullptr);
        if (!NT_SUCCESS(status))
            goto done;
    }
    status = TmpCaptureAttributes(mode, attributes, &captured);
    if (!NT_SUCCESS(status))
        goto done;
    HANDLE h;
    status = TmpCreateResourceManager(mode, access, tm, &id, captured.Use, options, has_text ? &text : nullptr, &h);
    if (NT_SUCCESS(status)) {
        NTSTATUS stored = TmpStoreHandle(mode, handle, h);
        if (!NT_SUCCESS(stored))
            status = stored;
    }
done:
    if (tm)
        ObDereferenceObject(tm);
    TmpReleaseAttributes(&captured);
    TmpFreeString(&text);
    return status;
}

NTSTATUS NTAPI NtOpenResourceManager(PHANDLE handle, ACCESS_MASK access, HANDLE tm_handle, LPGUID rm_guid,
                                     POBJECT_ATTRIBUTES attributes)
{
    KPROCESSOR_MODE mode = ExGetPreviousMode();
    GUID id;
    if (!access || !rm_guid)
        return STATUS_INVALID_PARAMETER;
    NTSTATUS status = TmpProbeHandle(mode, handle);
    if (NT_SUCCESS(status))
        status = TmpCaptureValue(mode, rm_guid, &id, sizeof(id), 4);
    if (!NT_SUCCESS(status))
        return status;
    ULONG flags = mode == KernelMode && attributes ? attributes->Attributes : 0;
    PKTM tm;
    status = ObReferenceObjectByHandle(tm_handle, TRANSACTIONMANAGER_QUERY_INFORMATION, TmTransactionManagerObjectType,
                                       mode, (PVOID *)&tm, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    if (tm->State != KKtmOnline) {
        status = STATUS_TRANSACTIONMANAGER_NOT_ONLINE_;
    } else {
        PVOID rm;
        status = TmpNamespaceLookup(&tm->ResourceManagers, &id, &rm);
        if (status == STATUS_OBJECT_NAME_NOT_FOUND)
            status = STATUS_RESOURCEMANAGER_NOT_FOUND_;
        if (NT_SUCCESS(status)) {
            HANDLE h;
            status = TmpOpenByPointer(rm, flags, access, mode, &h);
            if (NT_SUCCESS(status)) {
                rm_opened(rm);
                status = TmpStoreHandle(mode, handle, h);
            }
            ObDereferenceObject(rm);
        }
    }
    ObDereferenceObject(tm);
    return status;
}

NTSTATUS NTAPI NtQueryInformationResourceManager(HANDLE handle, ULONG klass, PVOID information, ULONG length,
                                                 PULONG return_length)
{
    KPROCESSOR_MODE mode = ExGetPreviousMode();
    if (klass != 0)
        return STATUS_INVALID_INFO_CLASS;
    NTSTATUS status = TmpProbeWrite(mode, information, length, 4);
    if (NT_SUCCESS(status))
        status = TmpProbeUlong(mode, return_length);
    if (!NT_SUCCESS(status))
        return status;
    PKRESOURCEMANAGER rm;
    status = ObReferenceObjectByHandle(handle, RESOURCEMANAGER_QUERY_INFORMATION, TmResourceManagerObjectType, mode,
                                       (PVOID *)&rm, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    /* RESOURCEMANAGER_BASIC_INFORMATION: the identifier, the bytes of the description and the description. */
    ULONG written = 0, copy = 0;
    PUCHAR answer = nullptr;
    TmpLock(&rm->Mutex);
    if (length < 24) {
        status = STATUS_BUFFER_TOO_SMALL;
    } else {
        ULONG text = rm->Description.Length, needed = 20 + text;
        answer = TmpAllocate(needed > 24 ? needed : 24, TM_TAG('Q', 'i'));
        if (!answer) {
            status = STATUS_INSUFFICIENT_RESOURCES;
        } else {
            memcpy(answer, &rm->RmId, sizeof(GUID));
            memcpy(answer + 16, &text, sizeof(text));
            if (text)
                memcpy(answer + 20, rm->Description.Buffer, text);
            written = needed > 24 ? needed : 24;
            copy = length < written ? length : written;
            if (length < needed)
                status = STATUS_BUFFER_OVERFLOW;
        }
    }
    TmpUnlock(&rm->Mutex);
    if (answer) {
        NTSTATUS stored = TmpStore(mode, information, answer, copy);
        if (!NT_SUCCESS(stored))
            status = stored;
        TmpFree(answer);
    }
    ObDereferenceObject(rm);
    if (return_length)
        TmpStore(mode, return_length, &written, sizeof(written));
    return status;
}

/* the one class binds a completion port, through which notifications are then asked for without a waiting thread. */
NTSTATUS NTAPI NtSetInformationResourceManager(HANDLE handle, ULONG klass, PVOID information, ULONG length)
{
    KPROCESSOR_MODE mode = ExGetPreviousMode();
    struct {
        HANDLE Port;
        ULONG_PTR Key;
    } binding;
    if (klass != 1)
        return STATUS_INVALID_INFO_CLASS;
    if (length != sizeof(binding))
        return STATUS_INFO_LENGTH_MISMATCH;
    NTSTATUS status = TmpCaptureValue(mode, information, &binding, sizeof(binding), 1);
    if (!NT_SUCCESS(status))
        return status;
    PKRESOURCEMANAGER rm, again;
    status = ObReferenceObjectByHandle(handle, RESOURCEMANAGER_GET_NOTIFICATION, TmResourceManagerObjectType, mode,
                                       (PVOID *)&rm, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    TmpLock(&rm->Mutex);
    /* the handle must still name this resource manager once its mutex is held. */
    status = ObReferenceObjectByHandle(handle, RESOURCEMANAGER_GET_NOTIFICATION, TmResourceManagerObjectType, mode,
                                       (PVOID *)&again, nullptr);
    if (NT_SUCCESS(status)) {
        PVOID port;
        if (again != rm) {
            status = STATUS_INVALID_HANDLE;
        } else if (NT_SUCCESS(status = ObReferenceObjectByHandle(binding.Port, IO_COMPLETION_QUERY_STATE,
                                                                 IoCompletionObjectType, mode, &port, nullptr))) {
            if (rm->Flags & KRM_FLAG_PORT_BOUND) {
                ObDereferenceObject(port);
                status = STATUS_INVALID_DEVICE_STATE;
            } else {
                rm->CompletionBinding.Port = port;
                rm->CompletionBinding.BindingProcess = PsGetCurrentProcess();
                rm->CompletionBinding.Key = binding.Key;
                InitializeListHead(&rm->CompletionBinding.NotificationListHead);
                __atomic_or_fetch(&rm->Flags, KRM_FLAG_PORT_BOUND, __ATOMIC_SEQ_CST);
            }
        }
        ObDereferenceObject(again);
    }
    TmpUnlock(&rm->Mutex);
    ObDereferenceObject(rm);
    return status;
}

/* TRANSACTION_NOTIFICATION_RECOVERY_ARGUMENT of ktmtypes.h. */
typedef struct TM_RECOVERY_ARGUMENT {
    GUID EnlistmentId;
    GUID UOW;
} TM_RECOVERY_ARGUMENT;

/*
 * a resource manager that came back asks what is left of its work: a notification for each enlistment whose
 * transaction stopped between prepare and the end, then one that says there are no more.
 */
NTSTATUS NTAPI TmRecoverResourceManager(PKRESOURCEMANAGER rm)
{
    NTSTATUS status;
    TmpLock(&rm->Mutex);
    if (rm->Flags & KRM_FLAG_RECOVERY_ACTIVE) {
        status = STATUS_DEVICE_BUSY;
        goto done;
    }
    if (!rm->Tm || rm->Tm->State != KKtmOnline) {
        status = STATUS_TRANSACTIONMANAGER_NOT_ONLINE_;
        goto done;
    }
    status = __atomic_load_n(&rm->Tm->RecoveryStatus, __ATOMIC_ACQUIRE);
    if (!NT_SUCCESS(status))
        goto done;
    if (rm->State == KResourceManagerOffline)
        rm->State = KResourceManagerOnline;
    __atomic_or_fetch(&rm->Flags, KRM_FLAG_RECOVERY_ACTIVE, __ATOMIC_SEQ_CST);
    if (!(rm->Flags & KRM_FLAG_RECOVERY_STARTED)) {
        for (PLIST_ENTRY entry = rm->EnlistmentHead.Flink; entry != &rm->EnlistmentHead; entry = entry->Flink) {
            PKENLISTMENT enlistment = CONTAINING_RECORD(entry, KENLISTMENT, NextSameRm);
            __atomic_or_fetch(&enlistment->Flags, KEN_FLAG_RECOVER_PENDING, __ATOMIC_SEQ_CST);
        }
        __atomic_or_fetch(&rm->Flags, KRM_FLAG_RECOVERY_STARTED, __ATOMIC_SEQ_CST);
    }
    for (PLIST_ENTRY entry = rm->EnlistmentHead.Flink; entry != &rm->EnlistmentHead;) {
        PKENLISTMENT enlistment = CONTAINING_RECORD(entry, KENLISTMENT, NextSameRm);
        if (enlistment->Flags & KEN_FLAG_FINALIZED) {
            entry = entry->Flink;
            continue;
        }
        ULONG notification = 0;
        ObReferenceObject(enlistment);
        TmpLock(&enlistment->Mutex);
        if (enlistment->Flags & KEN_FLAG_RECOVER_PENDING) {
            ULONG state = enlistment->Transaction->State;
            BOOLEAN superior = (enlistment->Flags & KEN_FLAG_SUPERIOR) != 0;
            BOOLEAN in_doubt = state == KTransactionPrepared || state == KTransactionInDoubt;
            if (superior && in_doubt)
                notification = TRANSACTION_NOTIFY_RECOVER_QUERY;
            else if (state == KTransactionCommitted || state == KTransactionAborted || in_doubt)
                notification = TRANSACTION_NOTIFY_RECOVER;
            if (!notification)
                __atomic_and_fetch(&enlistment->Flags, ~(ULONG)KEN_FLAG_RECOVER_PENDING, __ATOMIC_SEQ_CST);
        }
        TM_RECOVERY_ARGUMENT argument = {enlistment->EnlistmentId, enlistment->Transaction->UOW};
        TmpUnlock(&enlistment->Mutex);
        if (!notification) {
            entry = entry->Flink;
            ObDereferenceObject(enlistment);
            continue;
        }
        TmpUnlock(&rm->Mutex);
        status = TmpSetNotificationResourceManager(rm, enlistment, nullptr, notification, sizeof(argument), &argument);
        if (NT_SUCCESS(status))
            __atomic_and_fetch(&enlistment->Flags, ~(ULONG)KEN_FLAG_RECOVER_PENDING, __ATOMIC_SEQ_CST);
        ObDereferenceObject(enlistment);
        TmpLock(&rm->Mutex);
        if (!NT_SUCCESS(status))
            goto end_recovery;
        if (rm->State != KResourceManagerOnline || !rm->Tm || rm->Tm->State != KKtmOnline) {
            status = STATUS_TRANSACTIONMANAGER_NOT_ONLINE_;
            goto end_recovery;
        }
        status = __atomic_load_n(&rm->Tm->RecoveryStatus, __ATOMIC_ACQUIRE);
        if (!NT_SUCCESS(status))
            goto end_recovery;
        entry = rm->EnlistmentHead.Flink;
    }
    TmpUnlock(&rm->Mutex);
    status = TmpSetNotificationResourceManager(rm, nullptr, nullptr, TRANSACTION_NOTIFY_LAST_RECOVER, 0, nullptr);
    TmpLock(&rm->Mutex);
    if (NT_SUCCESS(status))
        __atomic_and_fetch(&rm->Flags, ~(ULONG)KRM_FLAG_RECOVERY_STARTED, __ATOMIC_SEQ_CST);
end_recovery:
    __atomic_and_fetch(&rm->Flags, ~(ULONG)KRM_FLAG_RECOVERY_ACTIVE, __ATOMIC_SEQ_CST);
done:
    TmpUnlock(&rm->Mutex);
    return status;
}

NTSTATUS NTAPI NtRecoverResourceManager(HANDLE handle)
{
    PKRESOURCEMANAGER rm;
    NTSTATUS status = ObReferenceObjectByHandle(handle, RESOURCEMANAGER_RECOVER, TmResourceManagerObjectType,
                                                ExGetPreviousMode(), (PVOID *)&rm, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    status = TmRecoverResourceManager(rm);
    ObDereferenceObject(rm);
    return status;
}
