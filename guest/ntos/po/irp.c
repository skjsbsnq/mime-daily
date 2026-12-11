#include "../ntos.h"

typedef struct {
    PDEVICE_OBJECT Device;
    PDEVICE_OBJECT Target;
    UCHAR Minor;
    POWER_STATE State;
    PREQUEST_POWER_COMPLETE Complete;
    PVOID Context;
    LIST_ENTRY Link;
    LONG References;
    ULONG Count;
    PDEVICE_OBJECT Stack[];
} POWER_REQUEST;

static LIST_ENTRY requests = {&requests, &requests};

BOOLEAN PopPowerIrpsActive(PDRIVER_OBJECT driver)
{
    BOOLEAN busy = FALSE;
    ULONG64 lock = KiAcquireDispatcherLock();
    for (PLIST_ENTRY e = requests.Flink; e != &requests && !busy; e = e->Flink) {
        POWER_REQUEST *r = CONTAINING_RECORD(e, POWER_REQUEST, Link);
        busy = r->Complete && (ULONG_PTR)r->Complete - (ULONG_PTR)driver->DriverStart < driver->DriverSize;
        for (ULONG i = 0; !busy && i < r->Count; i++)
            busy = r->Stack[i]->DriverObject == driver;
    }
    KiReleaseDispatcherLock(lock);
    return busy;
}

static void release_request(POWER_REQUEST *request)
{
    if (__atomic_sub_fetch(&request->References, 1, __ATOMIC_ACQ_REL))
        return;
    ULONG64 lock = KiAcquireDispatcherLock();
    RemoveEntryList(&request->Link);
    KiReleaseDispatcherLock(lock);
    for (ULONG i = 0; i < request->Count; i++)
        ObDereferenceObject(request->Stack[i]);
    ExFreePool(request);
}

static NTSTATUS NTAPI complete_power_irp(PDEVICE_OBJECT device, PIRP irp, PVOID context)
{
    POWER_REQUEST *request = context;
    if (request->Minor == IRP_MN_SET_POWER && NT_SUCCESS(irp->IoStatus.Status)) {
        DEVICE_POWER_STATE observed;
        NTSTATUS status = IopReadDevicePowerState(request->Device, &observed);
        if (NT_SUCCESS(status) && observed != request->State.DeviceState)
            status = STATUS_DEVICE_NOT_READY;
        if (!NT_SUCCESS(status)) {
            irp->IoStatus.Status = status;
            irp->IoStatus.Information = 0;
        }
    }
    if (request->Complete)
        request->Complete(request->Device, request->Minor, request->State, request->Context, &irp->IoStatus);
    release_request(request);
    IoFreeIrp(irp);
    return (NTSTATUS)0xC0000016L; /* STATUS_MORE_PROCESSING_REQUIRED */
}

NTSTATUS NTAPI PoCallDriver(PDEVICE_OBJECT device, PIRP irp)
{
    return IofCallDriver(device, irp);
}

NTSTATUS NTAPI PoRequestPowerIrp(PDEVICE_OBJECT device, UCHAR minor, POWER_STATE state,
                                 PREQUEST_POWER_COMPLETE complete, PVOID context, PIRP *out)
{
    if (out)
        *out = nullptr;
    if (!device)
        return STATUS_INVALID_PARAMETER;
    if (minor != IRP_MN_WAIT_WAKE && minor != IRP_MN_SET_POWER && minor != IRP_MN_QUERY_POWER)
        return STATUS_INVALID_PARAMETER_2;
    if (minor == IRP_MN_WAIT_WAKE ? (state.SystemState <= PowerSystemUnspecified || state.SystemState >= PowerSystemMaximum)
                                  : (state.DeviceState <= PowerDeviceUnspecified || state.DeviceState >= PowerDeviceMaximum))
        return STATUS_INVALID_PARAMETER;
    if (minor == IRP_MN_SET_POWER && !IopHasDevicePowerReadback(device))
        return STATUS_NOT_SUPPORTED;
    PDEVICE_OBJECT top = IoGetAttachedDeviceReference(device);
    if (!top->DriverObject->MajorFunction[IRP_MJ_POWER] ||
        top->DriverObject->MajorFunction[IRP_MJ_POWER] == IopInvalidDeviceRequest) {
        ObDereferenceObject(top);
        return STATUS_NOT_SUPPORTED;
    }
    if (top->StackSize <= 0 || top->StackSize >= 126) {
        ObDereferenceObject(top);
        return STATUS_INVALID_DEVICE_STATE;
    }
    ULONG capacity = (ULONG)top->StackSize;
    POWER_REQUEST *request = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*request) + capacity * sizeof(PDEVICE_OBJECT), KI_TAG('P', 'o', 'I', 'r'));
    PIRP irp = request ? IoAllocateIrp(top->StackSize + 1, FALSE) : nullptr;
    if (!irp) {
        if (request)
            ExFreePool(request);
        ObDereferenceObject(top);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    request->Device = device;
    request->Target = top;
    request->Minor = minor;
    request->State = state;
    request->Complete = complete;
    request->Context = context;
    request->References = 2; /* Dispatch return and final completion. */
    /* Reserve the issuer's stack location so a forwarding driver can install its own completion. */
    IoSetCompletionRoutine(irp, complete_power_irp, request, TRUE, TRUE, TRUE);
    irp->CurrentLocation--;
    irp->Tail.Overlay.CurrentStackLocation--;
    irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    PIO_STACK_LOCATION next = IoGetNextIrpStackLocation(irp);
    next->MajorFunction = IRP_MJ_POWER;
    next->MinorFunction = minor;
    if (minor == IRP_MN_WAIT_WAKE)
        next->Parameters.WaitWake.PowerState = state.SystemState;
    else {
        next->Parameters.Power.Type = DevicePowerState;
        next->Parameters.Power.State = state;
        next->Parameters.Power.ShutdownType = PowerActionNone;
    }
    /* Admission and the unload scan share a lock. The caller owns the
     * completion routine and must keep it resident through completion. */
    ULONG64 lock = KiAcquireDispatcherLock();
    NTSTATUS status = STATUS_DELETE_PENDING;
    if (!IopDeviceDeleting(device) && !IopDeviceDeleting(top))
        status = IopReferencePowerStack(device, top, request->Stack, capacity, &request->Count);
    if (!NT_SUCCESS(status)) {
        KiReleaseDispatcherLock(lock);
        IoFreeIrp(irp);
        ExFreePool(request);
        ObDereferenceObject(top);
        return status;
    }
    InsertTailList(&requests, &request->Link);
    KiReleaseDispatcherLock(lock);
    if (out)
        __atomic_store_n(out, irp, __ATOMIC_RELEASE);
    IofCallDriver(top, irp);
    release_request(request);
    ObDereferenceObject(top);
    return STATUS_PENDING;
}
