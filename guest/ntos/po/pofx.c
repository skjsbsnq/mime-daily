#include "../ntos.h"
#include <mime/pofx.h>

/* A registration supplies component conditions at F0. The endpoint layer
 * admits only a started device. Deeper states need a platform power backend. */
typedef struct IO_WORKITEM IO_WORKITEM;
IO_WORKITEM *NTAPI IoAllocateWorkItem(PDEVICE_OBJECT device);
void NTAPI IoFreeWorkItem(IO_WORKITEM *item);
void NTAPI IoQueueWorkItem(IO_WORKITEM *item, void (NTAPI *routine)(PDEVICE_OBJECT, PVOID), ULONG type, PVOID context);

typedef enum { FxActive, FxNotifyingActive, FxIdlePending, FxIdle } FX_CONDITION;
typedef struct {
    ULONG References;
    FX_CONDITION Condition;
} FX_COMPONENT;
typedef struct {
    LIST_ENTRY Link;
    ULONG Component;
    BOOLEAN Active;
    KEVENT Event;
} FX_WAITER;
typedef struct FX_DEVICE {
    LIST_ENTRY Link, Waiters;
    PDEVICE_OBJECT Pdo, Top;
    IO_WORKITEM *Work;
    PVOID Handle, Context;
    PETHREAD WorkerThread;
    PPO_FX_COMPONENT_ACTIVE_CONDITION_CALLBACK Active;
    PPO_FX_COMPONENT_IDLE_CONDITION_CALLBACK Idle;
    BOOLEAN Started, Closing, Queued;
    ULONG Count, Next;
    LONG Users;
    KEVENT Closed;
    FX_COMPONENT Components[];
} FX_DEVICE;

static LIST_ENTRY devices = {&devices, &devices};
static ULONG_PTR next_handle = 1;

static void release(FX_DEVICE *d)
{
    if (__atomic_sub_fetch(&d->Users, 1, __ATOMIC_ACQ_REL))
        return;
    IoFreeWorkItem(d->Work);
    ObDereferenceObject(d->Top);
    ObDereferenceObject(d->Pdo);
    ExFreePool(d);
}

/* The dispatcher lock protects handles, component state and queue admission. */
static FX_DEVICE *lookup(PVOID handle)
{
    for (PLIST_ENTRY e = devices.Flink; e != &devices; e = e->Flink) {
        FX_DEVICE *d = CONTAINING_RECORD(e, FX_DEVICE, Link);
        if (d->Handle == handle)
            return d;
    }
    return nullptr;
}

static void wake(FX_DEVICE *d, ULONG component, BOOLEAN active)
{
    PLIST_ENTRY e = d->Waiters.Flink;
    while (e != &d->Waiters) {
        FX_WAITER *w = CONTAINING_RECORD(e, FX_WAITER, Link);
        e = e->Flink;
        if (d->Closing || (w->Component == component && w->Active == active)) {
            RemoveEntryList(&w->Link);
            KeSetEvent(&w->Event, IO_NO_INCREMENT, FALSE);
        }
    }
}

static void NTAPI drain(PDEVICE_OBJECT device, PVOID context)
{
    FX_DEVICE *d = context;
    ULONG64 lock = KiAcquireDispatcherLock();
    d->WorkerThread = PsCurrentThread();
    for (;;) {
        BOOLEAN busy = FALSE;
        ULONG i = d->Next, scanned = 0;
        for (; scanned < d->Count; scanned++) {
            FX_COMPONENT *c = &d->Components[i];
            busy |= c->References != 0 || c->Condition == FxIdlePending;
            if (!d->Closing && d->Started &&
                ((!c->References && c->Condition == FxActive) || (c->References && c->Condition == FxIdle)))
                break;
            if (++i == d->Count)
                i = 0;
        }
        if (scanned == d->Count) {
            d->WorkerThread = nullptr;
            d->Queued = FALSE;
            BOOLEAN finished = d->Closing && !busy;
            if (finished) {
                RemoveEntryList(&d->Link);
                KeSetEvent(&d->Closed, IO_NO_INCREMENT, FALSE);
            }
            KiReleaseDispatcherLock(lock);
            if (finished)
                release(d);
            return;
        }
        d->Next = i + 1 == d->Count ? 0 : i + 1;
        FX_COMPONENT *c = &d->Components[i];
        BOOLEAN active = c->References != 0;
        c->Condition = active ? FxNotifyingActive : FxIdlePending;
        KiReleaseDispatcherLock(lock);
        if (active && d->Active)
            d->Active(d->Context, i);
        else if (!active && d->Idle)
            d->Idle(d->Context, i);
        lock = KiAcquireDispatcherLock();
        if (active || !d->Idle) {
            c->Condition = active ? FxActive : FxIdle;
            wake(d, i, active);
        }
    }
}

static void queue(FX_DEVICE *d)
{
    if (!d->Queued) {
        d->Queued = TRUE;
        IoQueueWorkItem(d->Work, drain, 1, d);
    }
}

NTSTATUS PopPublishFxDevice(FX_DEVICE *d)
{
    ULONG64 lock = KiAcquireDispatcherLock();
    NTSTATUS status = STATUS_SUCCESS;
    if (!next_handle || IopDeviceDeleting(d->Pdo) || IopDeviceDeleting(d->Top) ||
        ((__atomic_load_n(&d->Top->DriverObject->Flags, __ATOMIC_ACQUIRE) |
                          __atomic_load_n(&d->Pdo->DriverObject->Flags, __ATOMIC_ACQUIRE)) & 1))
        status = STATUS_DELETE_PENDING;
    for (PLIST_ENTRY e = devices.Flink; NT_SUCCESS(status) && e != &devices; e = e->Flink) {
        if (CONTAINING_RECORD(e, FX_DEVICE, Link)->Pdo == d->Pdo)
            status = STATUS_OBJECT_NAME_COLLISION;
    }
    if (NT_SUCCESS(status)) {
        d->Handle = (PVOID)next_handle++;
        __atomic_add_fetch(&d->Users, 1, __ATOMIC_RELAXED);
        InsertTailList(&devices, &d->Link);
    }
    KiReleaseDispatcherLock(lock);
    return status;
}

static BOOLEAN owned_callback(PDRIVER_OBJECT driver, PVOID callback)
{
    if (!callback)
        return TRUE;
    PKLDR_DATA_TABLE_ENTRY m = driver->DriverSection ? driver->DriverSection : MiKernelModule();
    if (!m || !m->DllBase || (ULONG_PTR)callback - (ULONG_PTR)m->DllBase >= m->SizeOfImage)
        return FALSE;
    PUCHAR base = m->DllBase;
    PIMAGE_NT_HEADERS64 nt = (PIMAGE_NT_HEADERS64)(base + ((PIMAGE_DOS_HEADER)base)->e_lfanew);
    PIMAGE_SECTION_HEADER s = IMAGE_FIRST_SECTION(nt);
    ULONG rva = (ULONG)((ULONG_PTR)callback - (ULONG_PTR)base);
    for (ULONG i = 0; i < nt->FileHeader.NumberOfSections; i++)
        if (rva >= s[i].VirtualAddress && rva - s[i].VirtualAddress < s[i].Misc.VirtualSize)
            return (s[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
    return FALSE;
}

NTSTATUS NTAPI PoFxRegisterDevice(PDEVICE_OBJECT pdo, PVOID description, PVOID *out)
{
    if (!out)
        return STATUS_INVALID_PARAMETER;
    *out = nullptr;
    if (!pdo || !description || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    PPO_FX_DEVICE_V1 v1 = description;
    PPO_FX_DEVICE_V2 v2 = description;
    PPO_FX_DEVICE_V3 v3 = description;
    ULONG version = v1->Version;
    if (version < 1 || version > 3)
        return STATUS_INVALID_PARAMETER;
    ULONG count = version == 1 ? v1->ComponentCount : version == 2 ? v2->ComponentCount : v3->ComponentCount;
    if (!count || count > 4096)
        return STATUS_INVALID_PARAMETER;
    if ((version > 1 && v2->Flags) ||
        (version == 3 && (v3->DirectedPowerDownCallback || v3->DirectedPowerUpCallback)) ||
        (version == 1 ? (v1->DevicePowerRequiredCallback || v1->DevicePowerNotRequiredCallback || v1->PowerControlCallback)
                      : (v2->DevicePowerRequiredCallback || v2->DevicePowerNotRequiredCallback || v2->PowerControlCallback)))
        return STATUS_NOT_SUPPORTED;
    for (ULONG i = 0; i < count; i++) {
        PPO_FX_COMPONENT_V2 c = version == 1 ? nullptr : version == 2 ? &v2->Components[i] : &v3->Components[i];
        if ((c && (c->Flags || c->ProviderCount || c->DeepestWakeableIdleState)) ||
            (!c && v1->Components[i].DeepestWakeableIdleState) ||
            (c ? c->IdleStateCount : v1->Components[i].IdleStateCount) > 1)
            return STATUS_NOT_SUPPORTED;
    }
    FX_DEVICE *d = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*d) + count * sizeof(FX_COMPONENT), KI_TAG('P','o','F','x'));
    if (!d)
        return STATUS_INSUFFICIENT_RESOURCES;
    d->Pdo = pdo;
    d->Top = IoGetAttachedDeviceReference(pdo);
    d->Active = version == 1 ? v1->ComponentActiveConditionCallback : v2->ComponentActiveConditionCallback;
    d->Idle = version == 1 ? v1->ComponentIdleConditionCallback : v2->ComponentIdleConditionCallback;
    d->Context = version == 1 ? v1->DeviceContext : version == 2 ? v2->DeviceContext : v3->DeviceContext;
    d->Count = count;
    d->Users = 1;
    ObReferenceObject(pdo);
    InitializeListHead(&d->Waiters);
    KeInitializeEvent(&d->Closed, NotificationEvent, FALSE);
    d->Work = IoAllocateWorkItem(d->Top);
    if (!d->Work) {
        ObDereferenceObject(d->Top);
        ObDereferenceObject(pdo);
        ExFreePool(d);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    if (owned_callback(d->Top->DriverObject, (PVOID)d->Active) && owned_callback(d->Top->DriverObject, (PVOID)d->Idle))
        status = IopPnpRegisterPowerFramework(pdo, d);
    if (NT_SUCCESS(status))
        *out = d->Handle;
    release(d);
    return status;
}

void NTAPI PoFxStartDevicePowerManagement(PVOID handle)
{
    ULONG64 lock = KiAcquireDispatcherLock();
    FX_DEVICE *d = lookup(handle);
    if (d && !d->Closing && !d->Started) {
        d->Started = TRUE;
        queue(d);
    }
    KiReleaseDispatcherLock(lock);
}

static void reference_component(PVOID handle, ULONG component, ULONG flags, BOOLEAN active)
{
    FX_WAITER waiter;
    BOOLEAN wait = FALSE;
    ULONG64 lock = KiAcquireDispatcherLock();
    FX_DEVICE *d = lookup(handle);
    if (d && component < d->Count && !(flags & ~(PO_FX_FLAG_BLOCKING | PO_FX_FLAG_ASYNC_ONLY)) &&
        flags != (PO_FX_FLAG_BLOCKING | PO_FX_FLAG_ASYNC_ONLY) &&
        (!(flags & PO_FX_FLAG_BLOCKING) || KeGetCurrentIrql() <= APC_LEVEL)) {
        FX_COMPONENT *c = &d->Components[component];
        if (active ? !d->Closing && c->References < 0xffffffffu : c->References > 0) {
            if (active)
                c->References++;
            else
                c->References--;
            if ((active && c->References == 1) || (!active && !c->References)) {
                /* This idle request has no notification to acknowledge if
                 * a new reference arrives while the active callback runs. */
                if (active && (c->Condition == FxActive || c->Condition == FxNotifyingActive))
                    wake(d, component, FALSE);
                if (!active && !c->References)
                    wake(d, component, TRUE);
                if (d->Started || d->Closing)
                    queue(d);
            }
            wait = (flags & PO_FX_FLAG_BLOCKING) && d->Started && !d->Closing &&
                   d->WorkerThread != PsCurrentThread() &&
                   (active ? c->Condition != FxActive : (!c->References && c->Condition != FxIdle));
            if (wait) {
                waiter.Component = component;
                waiter.Active = active;
                KeInitializeEvent(&waiter.Event, NotificationEvent, FALSE);
                InsertTailList(&d->Waiters, &waiter.Link);
            }
        }
    }
    KiReleaseDispatcherLock(lock);
    if (wait)
        KeWaitForSingleObject(&waiter.Event, Executive, KernelMode, FALSE, nullptr);
}

void NTAPI PoFxActivateComponent(PVOID handle, ULONG component, ULONG flags)
{
    reference_component(handle, component, flags, TRUE);
}

void NTAPI PoFxIdleComponent(PVOID handle, ULONG component, ULONG flags)
{
    reference_component(handle, component, flags, FALSE);
}

void NTAPI PoFxCompleteIdleCondition(PVOID handle, ULONG component)
{
    ULONG64 lock = KiAcquireDispatcherLock();
    FX_DEVICE *d = lookup(handle);
    /* The public ABI requires exactly one acknowledgement per notification. */
    if (d && component < d->Count && d->Components[component].Condition == FxIdlePending) {
        d->Components[component].Condition = FxIdle;
        wake(d, component, FALSE);
        queue(d);
    }
    KiReleaseDispatcherLock(lock);
}

static void close_device(FX_DEVICE *d)
{
    if (!d->Closing) {
        d->Closing = TRUE;
        wake(d, 0, FALSE);
        queue(d);
    }
}

void PopRemoveFxEndpoint(PDEVICE_OBJECT endpoint)
{
    ULONG64 lock = KiAcquireDispatcherLock();
    for (PLIST_ENTRY e = devices.Flink; e != &devices; e = e->Flink) {
        FX_DEVICE *d = CONTAINING_RECORD(e, FX_DEVICE, Link);
        if (d->Pdo == endpoint || d->Top == endpoint)
            close_device(d);
    }
    KiReleaseDispatcherLock(lock);
}

void NTAPI PoFxUnregisterDevice(PVOID handle)
{
    ULONG64 lock = KiAcquireDispatcherLock();
    FX_DEVICE *d = lookup(handle);
    if (d)
        close_device(d);
    BOOLEAN wait = d && d->WorkerThread != PsCurrentThread();
    if (wait)
        __atomic_add_fetch(&d->Users, 1, __ATOMIC_RELAXED);
    KiReleaseDispatcherLock(lock);
    if (wait) {
        KeWaitForSingleObject(&d->Closed, Executive, KernelMode, FALSE, nullptr);
        release(d);
    }
}

void PopDrainFxDriver(PDRIVER_OBJECT driver)
{
    for (;;) {
        ULONG64 lock = KiAcquireDispatcherLock();
        PVOID handle = nullptr;
        for (PLIST_ENTRY e = devices.Flink; e != &devices; e = e->Flink) {
            FX_DEVICE *d = CONTAINING_RECORD(e, FX_DEVICE, Link);
            if (d->Top->DriverObject == driver || d->Pdo->DriverObject == driver) {
                handle = d->Handle;
                break;
            }
        }
        KiReleaseDispatcherLock(lock);
        if (!handle)
            return;
        PoFxUnregisterDevice(handle);
    }
}


/* DriverUnload may itself release component references. Refuse admission to
 * unload if draining now would depend on that routine running first. */
BOOLEAN PopCanUnloadDriver(PDRIVER_OBJECT driver)
{
    BOOLEAN ready = TRUE;
    ULONG64 lock = KiAcquireDispatcherLock();
    for (PLIST_ENTRY e = devices.Flink; e != &devices && ready; e = e->Flink) {
        FX_DEVICE *d = CONTAINING_RECORD(e, FX_DEVICE, Link);
        if (d->Top->DriverObject != driver && d->Pdo->DriverObject != driver)
            continue;
        ready = !d->Queued;
        for (ULONG i = 0; i < d->Count && ready; i++)
            ready = !d->Components[i].References && d->Components[i].Condition != FxIdlePending;
    }
    if (ready) {
        for (PLIST_ENTRY e = devices.Flink; e != &devices; e = e->Flink) {
            FX_DEVICE *d = CONTAINING_RECORD(e, FX_DEVICE, Link);
            if (d->Top->DriverObject == driver || d->Pdo->DriverObject == driver)
                close_device(d);
        }
    }
    KiReleaseDispatcherLock(lock);
    return ready;
}
