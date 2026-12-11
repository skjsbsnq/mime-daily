#include "../ntos.h"

typedef struct {
    ULONG Signature;
    KSPIN_LOCK Lock;
    LIST_ENTRY Registrations;
    BOOLEAN Multiple;
    LIST_ENTRY Entry;
} CALLBACK_OBJECT;

typedef void (NTAPI *CALLBACK_FUNCTION)(PVOID, PVOID, PVOID);

typedef struct {
    LIST_ENTRY Link;
    CALLBACK_OBJECT *Object;
    CALLBACK_FUNCTION Routine;
    PVOID Context;
    EX_RUNDOWN_REF Active;
    LIST_ENTRY Invocations;
    BOOLEAN Closing;
    BOOLEAN ReclaimOnReturn;
    ULONG64 Sequence;
} CALLBACK_REGISTRATION;

typedef struct {
    LIST_ENTRY Link;
    PKTHREAD Thread;
} CALLBACK_INVOCATION;

static ULONG64 g_sequence;
POBJECT_TYPE ExCallbackObjectType;

void ExpInitializeCallbacks(void)
{
    OBJECT_TYPE_INITIALIZER init = {};
    init.ValidAccessMask = 0x1f0001;
    ObSetGenericMapping(&init, 0x20001, 0x120000, 0x20000, init.ValidAccessMask);
    ExCallbackObjectType = ObCreateObjectType(L"Callback", &init);
}

NTSTATUS NTAPI ExCreateCallback(CALLBACK_OBJECT **result, POBJECT_ATTRIBUTES attributes, BOOLEAN create,
                                BOOLEAN multiple)
{
    if (!attributes || !result)
        return STATUS_INVALID_PARAMETER;
    if (!ExCallbackObjectType)
        return STATUS_INSUFFICIENT_RESOURCES;
    OBJECT_ATTRIBUTES oa = *attributes;
    oa.Attributes |= OBJ_KERNEL_HANDLE;
    HANDLE handle;
    NTSTATUS status = STATUS_OBJECT_NAME_NOT_FOUND;
    if (oa.ObjectName)
        status = ObOpenObjectByName(&oa, ExCallbackObjectType, KernelMode, nullptr, 1, nullptr, &handle);
    if (create && status == STATUS_OBJECT_NAME_NOT_FOUND) {
        CALLBACK_OBJECT *object;
        status = ObCreateObject(ExCallbackObjectType, &oa, KernelMode, sizeof(*object), (PVOID *)&object);
        if (!NT_SUCCESS(status))
            return status;
        memset(object, 0, sizeof(*object));
        object->Signature = 0x6c6c6143;
        object->Multiple = multiple;
        InitializeListHead(&object->Registrations);
        oa.Attributes |= OBJ_OPENIF;
        status = ObInsertObjectNamed(object, &oa, 1, KernelMode, &handle);
    }
    if (!NT_SUCCESS(status))
        return status;
    status = ObReferenceHandle(handle, ExCallbackObjectType, KernelMode, (PVOID *)result, nullptr);
    ObCloseHandle(handle, KernelMode);
    return status;
}

PVOID NTAPI ExRegisterCallback(CALLBACK_OBJECT *object, CALLBACK_FUNCTION routine, PVOID context)
{
    if (!object || !routine)
        return nullptr;
    CALLBACK_REGISTRATION *entry = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*entry), KI_TAG('E','x','C','b'));
    if (!entry)
        return nullptr;
    entry->Object = object;
    entry->Routine = routine;
    entry->Context = context;
    ExInitializeRundownProtection(&entry->Active);
    InitializeListHead(&entry->Invocations);
    entry->Closing = FALSE;
    entry->ReclaimOnReturn = FALSE;
    ObReferenceObject(object);
    ULONG64 state = KiAcquireDispatcherLock();
    if (object->Multiple || IsListEmpty(&object->Registrations)) {
        entry->Sequence = ++g_sequence;
        InsertTailList(&object->Registrations, &entry->Link);
        KiReleaseDispatcherLock(state);
        return entry;
    }
    KiReleaseDispatcherLock(state);
    ObDereferenceObject(object);
    ExFreePool(entry);
    return nullptr;
}

static void free_registration(CALLBACK_REGISTRATION *entry)
{
    ObDereferenceObject(entry->Object);
    ExFreePool(entry);
}

void NTAPI ExUnregisterCallback(PVOID registration)
{
    CALLBACK_REGISTRATION *entry = registration;
    ULONG64 state = KiAcquireDispatcherLock();
    PKTHREAD thread = KiCurrentThread();
    for (PLIST_ENTRY link = entry->Invocations.Flink; link != &entry->Invocations; link = link->Flink) {
        if (CONTAINING_RECORD(link, CALLBACK_INVOCATION, Link)->Thread == thread) {
            if (!entry->Closing) {
                entry->Closing = TRUE;
                entry->ReclaimOnReturn = TRUE;
            }
            KiReleaseDispatcherLock(state);
            return;
        }
    }
    if (entry->Closing && !entry->ReclaimOnReturn) {
        KiReleaseDispatcherLock(state);
        return;
    }
    entry->Closing = TRUE;
    entry->ReclaimOnReturn = FALSE;
    KiReleaseDispatcherLock(state);
    ExWaitForRundownProtectionRelease(&entry->Active);
    state = KiAcquireDispatcherLock();
    RemoveEntryList(&entry->Link);
    KiReleaseDispatcherLock(state);
    free_registration(entry);
}

void NTAPI ExNotifyCallback(CALLBACK_OBJECT *object, PVOID arg1, PVOID arg2)
{
    if (!object)
        return;
    LIST_ENTRY retired;
    InitializeListHead(&retired);
    ULONG64 state = KiAcquireDispatcherLock();
    ULONG64 last = g_sequence;
    PLIST_ENTRY link = object->Registrations.Flink;
    while (link != &object->Registrations) {
        CALLBACK_REGISTRATION *entry = CONTAINING_RECORD(link, CALLBACK_REGISTRATION, Link);
        if (entry->Sequence > last)
            break;
        if (entry->Closing || !ExAcquireRundownProtection(&entry->Active)) {
            link = link->Flink;
            continue;
        }
        CALLBACK_INVOCATION invocation = {.Thread = KiCurrentThread()};
        InsertTailList(&entry->Invocations, &invocation.Link);
        KiReleaseDispatcherLock(state);
        entry->Routine(entry->Context, arg1, arg2);
        state = KiAcquireDispatcherLock();
        /* The active reference keeps this link in the list through the callback. */
        link = entry->Link.Flink;
        RemoveEntryList(&invocation.Link);
        if (entry->ReclaimOnReturn && IsListEmpty(&entry->Invocations)) {
            RemoveEntryList(&entry->Link);
            InsertTailList(&retired, &entry->Link);
        }
        ExReleaseRundownProtection(&entry->Active);
    }
    KiReleaseDispatcherLock(state);
    while (!IsListEmpty(&retired))
        free_registration(CONTAINING_RECORD(RemoveHeadList(&retired), CALLBACK_REGISTRATION, Link));
}
