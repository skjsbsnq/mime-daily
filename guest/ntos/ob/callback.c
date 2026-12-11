#include "../ntos.h"

/*
 * ObRegisterCallbacks: drivers see each handle to a process or a thread being created or duplicated, before and
 * after, and may take access away from it before. as on windows, only an integrity-verified driver image
 * may register, an altitude belongs to one registration, and the callbacks run by altitude.
 */

#define OB_OPERATION_HANDLE_CREATE 1
#define OB_OPERATION_HANDLE_DUPLICATE 2
#define OB_FLT_REGISTRATION_VERSION 0x0100
#define STATUS_FLT_INSTANCE_ALTITUDE_COLLISION ((NTSTATUS)0xC01C0011L)

typedef struct {
    ACCESS_MASK DesiredAccess;
    ACCESS_MASK OriginalDesiredAccess;
    PVOID SourceProcess;
    PVOID TargetProcess;
} OB_PRE_PARAMETERS;

typedef struct {
    ULONG Operation;
    ULONG Flags;
    PVOID Object;
    POBJECT_TYPE ObjectType;
    PVOID CallContext;
    OB_PRE_PARAMETERS *Parameters;
} OB_PRE_OPERATION_INFORMATION;

typedef struct {
    ACCESS_MASK GrantedAccess;
} OB_POST_PARAMETERS;

typedef struct {
    ULONG Operation;
    ULONG Flags;
    PVOID Object;
    POBJECT_TYPE ObjectType;
    PVOID CallContext;
    NTSTATUS ReturnStatus;
    OB_POST_PARAMETERS *Parameters;
} OB_POST_OPERATION_INFORMATION;

typedef ULONG(NTAPI *OB_PRE_CALLBACK)(PVOID context, OB_PRE_OPERATION_INFORMATION *info);
typedef void(NTAPI *OB_POST_CALLBACK)(PVOID context, OB_POST_OPERATION_INFORMATION *info);

typedef struct {
    POBJECT_TYPE *ObjectType;
    ULONG Operations;
    OB_PRE_CALLBACK PreOperation;
    OB_POST_CALLBACK PostOperation;
} OB_OPERATION_REGISTRATION;

typedef struct {
    USHORT Version;
    USHORT OperationRegistrationCount;
    UNICODE_STRING Altitude;
    PVOID RegistrationContext;
    OB_OPERATION_REGISTRATION *OperationRegistration;
} OB_CALLBACK_REGISTRATION;

typedef struct OB_CALLBACK_ENTRY {
    struct OB_CALLBACK_ENTRY *Next;
    WCHAR Altitude[64];
    USHORT AltitudeLength;
    PVOID Context;
    PVOID Handle;
    ULONG Count;
    OB_OPERATION_REGISTRATION Operations[];
} OB_CALLBACK_ENTRY;

static OB_CALLBACK_ENTRY *g_callbacks;
static ERESOURCE g_resource;
static LONG g_ready;

static void ensure_ready(void)
{
    if (__atomic_load_n(&g_ready, __ATOMIC_ACQUIRE) == 2)
        return;
    LONG expected = 0;
    if (__atomic_compare_exchange_n(&g_ready, &expected, 1, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        ExInitializeResourceLite(&g_resource);
        __atomic_store_n(&g_ready, 2, __ATOMIC_RELEASE);
    }
    while (__atomic_load_n(&g_ready, __ATOMIC_ACQUIRE) != 2)
        KiPause();
}

static ULONG_PTR next_handle = 1;

NTSTATUS NTAPI ObRegisterCallbacks(OB_CALLBACK_REGISTRATION *registration, PVOID *handle)
{
    if (!registration || !handle || (registration->Version & 0xFF00) != OB_FLT_REGISTRATION_VERSION ||
        !registration->OperationRegistrationCount || !registration->Altitude.Length ||
        registration->Altitude.Length > 63 * sizeof(WCHAR))
        return STATUS_INVALID_PARAMETER;
    *handle = nullptr;
    if (!registration->OperationRegistration || !registration->Altitude.Buffer || (registration->Altitude.Length & 1))
        return STATUS_INVALID_PARAMETER;
    ULONG count = registration->OperationRegistrationCount;
    for (ULONG i = 0; i < count; i++) {
        OB_OPERATION_REGISTRATION *op = &registration->OperationRegistration[i];
        if (!op->ObjectType || (*op->ObjectType != PsProcessTypeObject && *op->ObjectType != PsThreadTypeObject) ||
            !op->Operations || (op->Operations & ~(OB_OPERATION_HANDLE_CREATE | OB_OPERATION_HANDLE_DUPLICATE)) ||
            (!op->PreOperation && !op->PostOperation))
            return STATUS_INVALID_PARAMETER;
    }
    OB_CALLBACK_ENTRY *entry = ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                               sizeof(*entry) + count * sizeof(OB_OPERATION_REGISTRATION),
                                               KI_TAG('O', 'b', 'C', 'b'));
    if (!entry)
        return STATUS_INSUFFICIENT_RESOURCES;
    memset(entry, 0, sizeof(*entry));
    memcpy(entry->Altitude, registration->Altitude.Buffer, registration->Altitude.Length);
    entry->AltitudeLength = registration->Altitude.Length;
    entry->Context = registration->RegistrationContext;
    entry->Count = count;
    memcpy(entry->Operations, registration->OperationRegistration, count * sizeof(OB_OPERATION_REGISTRATION));
    ensure_ready();
    KeEnterCriticalRegion();
    ExAcquireResourceExclusiveLite(&g_resource, TRUE);
    NTSTATUS status = next_handle ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
    for (ULONG i = 0; NT_SUCCESS(status) && i < count; i++) {
        OB_OPERATION_REGISTRATION *op = &entry->Operations[i];
        op->ObjectType = *op->ObjectType == PsProcessTypeObject ? &PsProcessTypeObject : &PsThreadTypeObject;
        if (!MiVerifiedCallbackAddress((PVOID)op->PreOperation) || !MiVerifiedCallbackAddress((PVOID)op->PostOperation))
            status = STATUS_ACCESS_DENIED;
    }
    if (!NT_SUCCESS(status)) {
        ExReleaseResourceLite(&g_resource);
        KeLeaveCriticalRegion();
        ExFreePool(entry);
        return status;
    }
    UNICODE_STRING mine = {entry->AltitudeLength, entry->AltitudeLength, entry->Altitude};
    OB_CALLBACK_ENTRY **at = &g_callbacks;
    for (; *at; at = &(*at)->Next) {
        UNICODE_STRING theirs = {(*at)->AltitudeLength, (*at)->AltitudeLength, (*at)->Altitude};
        LONG order = RtlCompareUnicodeString(&mine, &theirs, TRUE);
        if (!order) {
            ExReleaseResourceLite(&g_resource);
            KeLeaveCriticalRegion();
            ExFreePool(entry);
            return STATUS_FLT_INSTANCE_ALTITUDE_COLLISION;
        }
        if (order > 0)
            break;
    }
    entry->Handle = (PVOID)next_handle++;
    *handle = entry->Handle;
    entry->Next = *at;
    __atomic_store_n(at, entry, __ATOMIC_RELEASE);
    ExReleaseResourceLite(&g_resource);
    KeLeaveCriticalRegion();
    return STATUS_SUCCESS;
}

void NTAPI ObUnRegisterCallbacks(PVOID handle)
{
    ensure_ready();
    KeEnterCriticalRegion();
    ExAcquireResourceExclusiveLite(&g_resource, TRUE);
    OB_CALLBACK_ENTRY *removed = nullptr;
    for (OB_CALLBACK_ENTRY **at = &g_callbacks; *at; at = &(*at)->Next) {
        if ((*at)->Handle == handle) {
            removed = *at;
            *at = (*at)->Next;
            break;
        }
    }
    ExReleaseResourceLite(&g_resource);
    KeLeaveCriticalRegion();
    if (removed)
        ExFreePool(removed);
}

USHORT NTAPI ObGetFilterVersion(void)
{
    return OB_FLT_REGISTRATION_VERSION;
}

BOOLEAN ObpObjectCallbacksPresent(PVOID object)
{
    if (!__atomic_load_n(&g_callbacks, __ATOMIC_ACQUIRE))
        return FALSE;
    POBJECT_TYPE type = OBJECT_TO_HEADER(object)->Type;
    return type == PsProcessTypeObject || type == PsThreadTypeObject;
}

typedef struct {
    OB_CALLBACK_ENTRY *Entry;
    OB_OPERATION_REGISTRATION *Operation;
    PVOID Context;
} OB_CALL;

struct OB_CALLS {
    SIZE_T Count;
    OB_CALL Items[];
};

/* Hold the registration read lock across one handle operation. That pairs every
 * post callback with its pre callback and keeps unload out until the last post. */
NTSTATUS ObpCallPreCallbacks(PVOID object, ACCESS_MASK *access, BOOLEAN duplicate, BOOLEAN kernel_handle,
                             PEPROCESS source, PEPROCESS target, struct OB_CALLS **out)
{
    POBJECT_TYPE type = OBJECT_TO_HEADER(object)->Type;
    ULONG operation = duplicate ? OB_OPERATION_HANDLE_DUPLICATE : OB_OPERATION_HANDLE_CREATE;
    SIZE_T count = 0;
    *out = nullptr;
    KeEnterCriticalRegion();
    ExAcquireResourceSharedLite(&g_resource, TRUE);
    for (OB_CALLBACK_ENTRY *e = g_callbacks; e; e = e->Next)
        for (ULONG i = 0; i < e->Count; i++)
            if (*e->Operations[i].ObjectType == type && (e->Operations[i].Operations & operation))
                count++;
    if (!count) {
        ExReleaseResourceLite(&g_resource);
        KeLeaveCriticalRegion();
        return STATUS_SUCCESS;
    }
    struct OB_CALLS *calls = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*calls) + count * sizeof(OB_CALL),
                                             KI_TAG('O','b','C','x'));
    if (!calls) {
        ExReleaseResourceLite(&g_resource);
        KeLeaveCriticalRegion();
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    ACCESS_MASK original = *access;
    for (OB_CALLBACK_ENTRY *e = g_callbacks; e; e = e->Next) {
        for (ULONG i = 0; i < e->Count; i++) {
            OB_OPERATION_REGISTRATION *op = &e->Operations[i];
            if (*op->ObjectType != type || !(op->Operations & operation))
                continue;
            OB_PRE_PARAMETERS parameters = {*access, original, source, target};
            OB_PRE_OPERATION_INFORMATION info = {operation, kernel_handle, object, type, nullptr, &parameters};
            if (op->PreOperation) {
                op->PreOperation(e->Context, &info);
                *access &= parameters.DesiredAccess;
            }
            if (op->PostOperation)
                calls->Items[calls->Count++] = (OB_CALL){e, op, info.CallContext};
        }
    }
    *out = calls;
    return STATUS_SUCCESS;
}

void ObpCallPostCallbacks(struct OB_CALLS *calls, PVOID object, ACCESS_MASK granted, NTSTATUS result,
                          BOOLEAN duplicate, BOOLEAN kernel_handle)
{
    if (!calls)
        return;
    ULONG operation = duplicate ? OB_OPERATION_HANDLE_DUPLICATE : OB_OPERATION_HANDLE_CREATE;
    OB_POST_PARAMETERS parameters = {NT_SUCCESS(result) ? granted : 0};
    while (calls->Count) {
        OB_CALL *call = &calls->Items[--calls->Count];
        OB_POST_OPERATION_INFORMATION info = {operation, kernel_handle, object, OBJECT_TO_HEADER(object)->Type,
                                              call->Context, result, &parameters};
        call->Operation->PostOperation(call->Entry->Context, &info);
    }
    ExReleaseResourceLite(&g_resource);
    KeLeaveCriticalRegion();
    ExFreePool(calls);
}

void ObpDrainImageCallbacks(PKLDR_DATA_TABLE_ENTRY module)
{
    if (__atomic_load_n(&g_ready, __ATOMIC_ACQUIRE) != 2)
        return;
    ULONG_PTR base = (ULONG_PTR)module->DllBase;
    KeEnterCriticalRegion();
    ExAcquireResourceExclusiveLite(&g_resource, TRUE);
    OB_CALLBACK_ENTRY **link = &g_callbacks;
    while (*link) {
        OB_CALLBACK_ENTRY *e = *link;
        BOOLEAN owned = FALSE;
        for (ULONG i = 0; !owned && i < e->Count; i++)
            owned = (ULONG_PTR)e->Operations[i].PreOperation - base < module->SizeOfImage ||
                    (ULONG_PTR)e->Operations[i].PostOperation - base < module->SizeOfImage;
        if (owned) {
            *link = e->Next;
            ExFreePool(e);
        } else {
            link = &e->Next;
        }
    }
    ExReleaseResourceLite(&g_resource);
    KeLeaveCriticalRegion();
}
