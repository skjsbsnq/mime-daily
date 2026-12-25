/*
 * i/o manager core: drivers, devices, irps and the device parse routine
 * that turns object namespace lookups into IRP_MJ_CREATE requests.
 */
#include "../ntos.h"
#include <mime/ntse.h>

POBJECT_TYPE IoDeviceObjectType;
POBJECT_TYPE IoDriverObjectType;
POBJECT_TYPE IoFileObjectTypeObject;

/* carried through ObLookupObjectName into IopParseDevice. */
typedef struct _OPEN_PACKET {
    ULONG Magic;
    ACCESS_MASK DesiredAccess;
    ULONG Disposition;
    ULONG Options;
    ULONG FileAttributes;
    ULONG ShareAccess;
    PFILE_OBJECT RelatedFile;
    IO_STATUS_BLOCK Iosb;
    BOOLEAN StatOnly; /* only the attributes of the name are wanted, see SL_OPEN_STAT_ONLY. */
    SD_BLOB *Creator; /* the creator's descriptor, given to a file the open creates. */
    BOOLEAN UserMode; /* a program asked, so the file system enforces the descriptors. */
    BOOLEAN Checked;  /* the file system checked access and GrantedAccess is what the handle gets. */
    ACCESS_MASK GrantedAccess;
} OPEN_PACKET, *POPEN_PACKET;

#define OPEN_PACKET_MAGIC 0x4F50454Eu

NTSTATUS NTAPI IopInvalidDeviceRequest(PDEVICE_OBJECT device, PIRP irp)
{
    irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
    irp->IoStatus.Information = 0;
    IofCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_INVALID_DEVICE_REQUEST;
}

NTSTATUS IoCreateDriver(PCWSTR name, PDRIVER_INITIALIZE init, PDRIVER_OBJECT *out)
{
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, name);
    if (n.Length > 0xfffcu)
        return STATUS_NAME_TOO_LONG;
    PDRIVER_OBJECT driver;
    NTSTATUS status = ObCreateObject(IoDriverObjectType, nullptr, KernelMode,
                                     sizeof(DRIVER_OBJECT) + sizeof(DRIVER_EXTENSION) + n.Length + sizeof(WCHAR),
                                     (PVOID *)&driver);
    if (!NT_SUCCESS(status))
        return status;
    memset(driver, 0, sizeof(DRIVER_OBJECT) + sizeof(DRIVER_EXTENSION));
    driver->Type = IO_TYPE_DRIVER;
    driver->Size = sizeof(DRIVER_OBJECT);
    driver->DriverExtension = (PDRIVER_EXTENSION)(driver + 1);
    driver->DriverExtension->DriverObject = driver;
    driver->DriverInit = init;
    for (int i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
        driver->MajorFunction[i] = IopInvalidDeviceRequest;
    driver->DriverName.Buffer = (PWSTR)(driver->DriverExtension + 1);
    memcpy(driver->DriverName.Buffer, n.Buffer, n.Length);
    driver->DriverName.Buffer[n.Length / sizeof(WCHAR)] = 0;
    driver->DriverName.Length = n.Length;
    driver->DriverName.MaximumLength = n.Length + sizeof(WCHAR);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &n, OBJ_PERMANENT | OBJ_KERNEL_HANDLE, nullptr, nullptr);
    ObReferenceObject(driver);
    status = ObInsertObjectNamed(driver, &oa, 0, KernelMode, nullptr);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(driver);
        return status;
    }
    UNICODE_STRING registry = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Services");
    status = init(driver, &registry);
    if (!NT_SUCCESS(status)) {
        __atomic_fetch_or(&driver->Flags, 1, __ATOMIC_ACQ_REL);
        PopDrainFxDriver(driver);
        IopDrainWmiDriver(driver);
        while (driver->DeviceObject)
            IoDeleteDevice(driver->DeviceObject);
        ObMakeTemporaryObject(driver);
        ObDereferenceObject(driver);
        return status;
    }
    if (out)
        *out = driver;
    else
        ObDereferenceObject(driver);
    return STATUS_SUCCESS;
}

typedef struct {
    CSHORT Type;
    USHORT Size;
    PDEVICE_OBJECT DeviceObject;
    BOOLEAN Started;
    BOOLEAN Removed;
    BOOLEAN Deleting;
    IOP_POWER_READBACK ReadPower;
    PVOID DeviceNode;
} IOP_DEVICE_EXTENSION;

static IOP_DEVICE_EXTENSION *device_extension(PDEVICE_OBJECT device)
{
    return device->DeviceObjectExtension;
}

PVOID IopDeviceGetPnpNode(PDEVICE_OBJECT device)
{
    return device && device->DeviceObjectExtension ? device_extension(device)->DeviceNode : nullptr;
}

void IopDeviceSetPnpNode(PDEVICE_OBJECT device, PVOID node)
{
    if (device && device->DeviceObjectExtension)
        device_extension(device)->DeviceNode = node;
}

/* The dispatcher lock protects the PnP lifecycle and PoFx admission. */
BOOLEAN IopPdoStarted(PDEVICE_OBJECT device)
{
    return (device->Flags & DO_BUS_ENUMERATED_DEVICE) && device_extension(device)->Started;
}

BOOLEAN IopDeviceDeleting(PDEVICE_OBJECT device)
{
    IOP_DEVICE_EXTENSION *ext = device_extension(device);
    return ext->Deleting || ext->Removed;
}

/* The bus sets this before it publishes the PDO and keeps the reader resident
 * through power completion. The power request holds the device stack alive. */
void IopSetDevicePowerReadback(PDEVICE_OBJECT device, IOP_POWER_READBACK readback)
{
    device_extension(device)->ReadPower = readback;
}

BOOLEAN IopHasDevicePowerReadback(PDEVICE_OBJECT device)
{
    return device_extension(device)->ReadPower != nullptr;
}

NTSTATUS IopReadDevicePowerState(PDEVICE_OBJECT device, DEVICE_POWER_STATE *state)
{
    IOP_POWER_READBACK readback = device_extension(device)->ReadPower;
    return readback ? readback(device, state) : STATUS_NOT_SUPPORTED;
}

NTSTATUS NTAPI IoCreateDevice(PDRIVER_OBJECT driver, ULONG extension_size, PUNICODE_STRING name, ULONG type,
                              ULONG characteristics, BOOLEAN exclusive, PDEVICE_OBJECT *out)
{
    if (!out || !driver)
        return STATUS_INVALID_PARAMETER;
    *out = nullptr;
    if (extension_size > 0xffffu - sizeof(DEVICE_OBJECT))
        return STATUS_INVALID_PARAMETER;
    PDEVICE_OBJECT device;
    ULONG size = sizeof(DEVICE_OBJECT) + ((extension_size + 15) & ~15u);
    NTSTATUS status = ObCreateObject(IoDeviceObjectType, nullptr, KernelMode, size + sizeof(IOP_DEVICE_EXTENSION),
                                     (PVOID *)&device);
    if (!NT_SUCCESS(status))
        return status;
    memset(device, 0, size + sizeof(IOP_DEVICE_EXTENSION));
    IOP_DEVICE_EXTENSION *extension = (PVOID)((PUCHAR)device + size);
    extension->Type = 0x000d; /* IO_TYPE_DEVICE_OBJECT_EXTENSION */
    extension->Size = sizeof(*extension);
    extension->DeviceObject = device;
    device->DeviceObjectExtension = extension;
    device->Type = IO_TYPE_DEVICE;
    device->Size = (USHORT)(sizeof(DEVICE_OBJECT) + extension_size);
    device->ReferenceCount = 0;
    ObReferenceObject(driver);
    device->DriverObject = driver;
    device->DeviceType = type;
    device->Characteristics = characteristics;
    device->StackSize = 1;
    device->Flags = DO_DEVICE_INITIALIZING | (exclusive ? DO_EXCLUSIVE : 0);
    device->AlignmentRequirement = 0;
    device->SectorSize = 512;
    if (extension_size)
        device->DeviceExtension = device + 1;
    KeInitializeDeviceQueue(&device->DeviceQueue);
    KeInitializeEvent(&device->DeviceLock, SynchronizationEvent, TRUE);
    if (name && name->Length) {
        OBJECT_ATTRIBUTES oa;
        InitializeObjectAttributes(&oa, name, OBJ_PERMANENT | OBJ_KERNEL_HANDLE, nullptr, nullptr);
        ObReferenceObject(device);
        status = ObInsertObjectNamed(device, &oa, 0, KernelMode, nullptr);
        if (!NT_SUCCESS(status)) {
            ObDereferenceObject(device);
            return status;
        }
    }
    device->NextDevice = driver->DeviceObject;
    driver->DeviceObject = device;
    *out = device;
    return STATUS_SUCCESS;
}

void NTAPI IoDeleteDevice(PDEVICE_OBJECT device)
{
    IopPnpDetachDeviceNode(device);
    ULONG64 lock = KiAcquireDispatcherLock();
    device_extension(device)->Deleting = TRUE;
    PopRemoveFxEndpoint(device);
    KiReleaseDispatcherLock(lock);
    PDRIVER_OBJECT driver = device->DriverObject;
    PDEVICE_OBJECT *link = &driver->DeviceObject;
    while (*link && *link != device)
        link = &(*link)->NextDevice;
    if (*link)
        *link = device->NextDevice;
    /* a named device leaves the namespace with its last reference, as on windows. */
    ObMakeTemporaryObject(device);
    ObDereferenceObject(device);
}

PDEVICE_OBJECT NTAPI IoGetAttachedDevice(PDEVICE_OBJECT device)
{
    PDEVICE_OBJECT next;
    while ((next = __atomic_load_n(&device->AttachedDevice, __ATOMIC_ACQUIRE)))
        device = next;
    return device;
}

static KSPIN_LOCK g_attachment_lock;

PDEVICE_OBJECT NTAPI IoGetAttachedDeviceReference(PDEVICE_OBJECT device)
{
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_attachment_lock);
    PDEVICE_OBJECT top = IoGetAttachedDevice(device);
    ObReferenceObject(top);
    KeReleaseSpinLock(&g_attachment_lock, irql);
    return top;
}

NTSTATUS IopReferencePowerStack(PDEVICE_OBJECT device, PDEVICE_OBJECT top, PDEVICE_OBJECT *stack,
                                ULONG capacity, PULONG count)
{
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_attachment_lock);
    ULONG n = 0;
    NTSTATUS status = STATUS_SUCCESS;
    for (PDEVICE_OBJECT p = device; p; p = p->AttachedDevice) {
        if (n == capacity || (__atomic_load_n(&p->DriverObject->Flags, __ATOMIC_ACQUIRE) & 1)) {
            status = STATUS_DELETE_PENDING;
            break;
        }
        stack[n++] = p;
    }
    if (!n || stack[n - 1] != top)
        status = STATUS_INVALID_DEVICE_STATE;
    if (NT_SUCCESS(status)) {
        for (ULONG i = 0; i < n; i++)
            ObReferenceObject(stack[i]);
        *count = n;
    }
    KeReleaseSpinLock(&g_attachment_lock, irql);
    return status;
}

struct IOP_STACK_REFERENCE {
    LIST_ENTRY Links;
    ULONG Count;
    PDEVICE_OBJECT Devices[];
};

static LIST_ENTRY g_stack_users = {&g_stack_users, &g_stack_users};

NTSTATUS IopHoldDeviceStack(PDEVICE_OBJECT base, PDEVICE_OBJECT top, IOP_STACK_REFERENCE **held)
{
    *held = nullptr;
    ULONG capacity = (UCHAR)top->StackSize;
    if (!capacity || capacity >= 127)
        return STATUS_INVALID_DEVICE_STATE;
    IOP_STACK_REFERENCE *s = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*s) + capacity * sizeof(PDEVICE_OBJECT),
                                             KI_TAG('I','o','S','r'));
    if (!s)
        return STATUS_INSUFFICIENT_RESOURCES;
    ULONG64 lock = KiAcquireDispatcherLock();
    NTSTATUS status = IopReferencePowerStack(base, top, s->Devices, capacity, &s->Count);
    if (NT_SUCCESS(status)) {
        InsertTailList(&g_stack_users, &s->Links);
        *held = s;
    }
    KiReleaseDispatcherLock(lock);
    if (!NT_SUCCESS(status))
        ExFreePool(s);
    return status;
}

void IopDropDeviceStack(IOP_STACK_REFERENCE *s)
{
    if (!s)
        return;
    ULONG64 lock = KiAcquireDispatcherLock();
    RemoveEntryList(&s->Links);
    KiReleaseDispatcherLock(lock);
    for (ULONG i = 0; i < s->Count; i++)
        ObDereferenceObject(s->Devices[i]);
    ExFreePool(s);
}

BOOLEAN IopDriverStackBusy(PDRIVER_OBJECT driver)
{
    ULONG64 lock = KiAcquireDispatcherLock();
    BOOLEAN found = FALSE;
    for (PLIST_ENTRY e = g_stack_users.Flink; e != &g_stack_users && !found; e = e->Flink) {
        IOP_STACK_REFERENCE *s = CONTAINING_RECORD(e, IOP_STACK_REFERENCE, Links);
        for (ULONG i = 0; i < s->Count && !found; i++)
            found = s->Devices[i]->DriverObject == driver;
    }
    KiReleaseDispatcherLock(lock);
    return found;
}

PDEVICE_OBJECT NTAPI IoAttachDeviceToDeviceStack(PDEVICE_OBJECT source, PDEVICE_OBJECT target)
{
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_attachment_lock);
    PDEVICE_OBJECT top = IoGetAttachedDevice(target);
    if (source == top || source->AttachedDevice || top->StackSize >= 126) {
        KeReleaseSpinLock(&g_attachment_lock, irql);
        return nullptr;
    }
    ObReferenceObject(source);
    source->StackSize = (CCHAR)(top->StackSize + 1);
    __atomic_store_n(&top->AttachedDevice, source, __ATOMIC_RELEASE);
    KeReleaseSpinLock(&g_attachment_lock, irql);
    return top;
}

void NTAPI IoDetachDevice(PDEVICE_OBJECT target)
{
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_attachment_lock);
    PDEVICE_OBJECT source = target->AttachedDevice;
    __atomic_store_n(&target->AttachedDevice, nullptr, __ATOMIC_RELEASE);
    KeReleaseSpinLock(&g_attachment_lock, irql);
    if (source)
        ObDereferenceObject(source);
}

PDEVICE_OBJECT NTAPI IoGetRelatedDeviceObject(PFILE_OBJECT file)
{
    return IoGetAttachedDevice(file->DeviceObject);
}

#define IRP_LOOKASIDE_MAX_STACK 8
#define IRP_LOOKASIDE_DEPTH 8
#define IRP_LOOKASIDE_OWNED 0x80

typedef struct {
    void *Head[IRP_LOOKASIDE_MAX_STACK + 1];
    UCHAR Count[IRP_LOOKASIDE_MAX_STACK + 1];
} IOP_IRP_LOOKASIDE;

static IOP_IRP_LOOKASIDE g_irp_lookaside[MAXIMUM_PROCESSORS] __attribute__((aligned(64)));

PIRP NTAPI IoAllocateIrp(CCHAR stack_size, BOOLEAN charge_quota)
{
    if (stack_size <= 0 || stack_size >= 127)
        return nullptr;
    ULONG size = sizeof(IRP) + (ULONG)stack_size * sizeof(IO_STACK_LOCATION);
    PIRP irp = nullptr;
    if (stack_size <= IRP_LOOKASIDE_MAX_STACK && !MmVerifyPool) {
        ULONG64 state = KiDisableInterrupts();
        IOP_IRP_LOOKASIDE *la = &g_irp_lookaside[KeGetCurrentPrcb()->Number];
        void *head = la->Head[stack_size];
        if (head) {
            la->Head[stack_size] = *(void **)head;
            la->Count[stack_size]--;
            irp = head;
        }
        KiRestoreInterrupts(state);
        if (irp)
            memset(irp, 0, size);
    }
    if (!irp) {
        irp = ExAllocatePool2(POOL_FLAG_NON_PAGED, size, KI_TAG('I', 'r', 'p', ' '));
        if (!irp)
            return nullptr;
    }
    irp->Type = IO_TYPE_IRP;
    irp->Size = (USHORT)size;
    irp->StackCount = stack_size;
    irp->CurrentLocation = (CHAR)(stack_size + 1);
    if (stack_size <= IRP_LOOKASIDE_MAX_STACK && !MmVerifyPool)
        irp->AllocationFlags = IRP_LOOKASIDE_OWNED;
    InitializeListHead(&irp->ThreadListEntry);
    irp->Tail.Overlay.CurrentStackLocation = (PIO_STACK_LOCATION)(irp + 1) + stack_size;
    return irp;
}

/* Only attached submitters need a snapshot. The driver can use the IRP's
   overlays regardless of when the issuer detaches. */
typedef struct {
    LIST_ENTRY Links;
    WORK_QUEUE_ITEM ReleaseWork;
    PIRP Irp;
    PEPROCESS Process;
} IOP_IRP_REQUESTOR;

static LIST_ENTRY g_irp_requestors = {&g_irp_requestors, &g_irp_requestors};
static KSPIN_LOCK g_irp_requestor_lock;
static ULONG g_irp_requestor_count;

static IOP_IRP_REQUESTOR *find_irp_requestor(PIRP irp)
{
    for (PLIST_ENTRY e = g_irp_requestors.Flink; e != &g_irp_requestors; e = e->Flink) {
        IOP_IRP_REQUESTOR *requestor = CONTAINING_RECORD(e, IOP_IRP_REQUESTOR, Links);
        if (requestor->Irp == irp)
            return requestor;
    }
    return nullptr;
}

static BOOLEAN capture_irp_process(PIRP irp, PETHREAD thread, PEPROCESS process)
{
    irp->Tail.Overlay.Thread = thread;
    if (!process || (thread && process == (PEPROCESS)thread->Tcb.Process))
        return TRUE;
    IOP_IRP_REQUESTOR *requestor =
        ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*requestor), KI_TAG('I', 'r', 'P', 's'));
    if (!requestor)
        return FALSE;
    requestor->Irp = irp;
    requestor->Process = process;
    ObReferenceObject(process);
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_irp_requestor_lock);
    InsertTailList(&g_irp_requestors, &requestor->Links);
    __atomic_add_fetch(&g_irp_requestor_count, 1, __ATOMIC_RELEASE);
    KeReleaseSpinLock(&g_irp_requestor_lock, irql);
    return TRUE;
}

PIRP IopAllocateRequestIrp(CCHAR stack_size)
{
    PIRP irp = IoAllocateIrp(stack_size, FALSE);
    PETHREAD thread = PsCurrentThread();
    if (irp && !capture_irp_process(irp, thread, (PEPROCESS)thread->Tcb.ApcStateProcess)) {
        IoFreeIrp(irp);
        return nullptr;
    }
    return irp;
}

PEPROCESS NTAPI IoGetRequestorProcess(PIRP irp)
{
    if (__atomic_load_n(&g_irp_requestor_count, __ATOMIC_ACQUIRE)) {
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_irp_requestor_lock);
        IOP_IRP_REQUESTOR *requestor = find_irp_requestor(irp);
        PEPROCESS process = requestor ? requestor->Process : nullptr;
        KeReleaseSpinLock(&g_irp_requestor_lock, irql);
        if (process)
            return process;
    }
    PETHREAD thread = irp->Tail.Overlay.Thread;
    if (!thread)
        return nullptr;
    return (PEPROCESS)(irp->ApcEnvironment == AttachedApcEnvironment ? thread->Tcb.ApcStateProcess :
                                                                     thread->Tcb.Process);
}

ULONG NTAPI IoGetRequestorProcessId(PIRP irp)
{
    PEPROCESS process = IoGetRequestorProcess(irp);
    return process ? (ULONG)(ULONG_PTR)process->UniqueProcessId : 0;
}

NTSTATUS NTAPI IoGetRequestorSessionId(PIRP irp, PULONG session_id)
{
    PEPROCESS process = IoGetRequestorProcess(irp);
    if (!process)
        return STATUS_UNSUCCESSFUL;
    *session_id = process->SessionId;
    return STATUS_SUCCESS;
}

BOOLEAN NTAPI IoIs32bitProcess(PIRP irp)
{
    if ((irp ? irp->RequestorMode : KeGetPreviousMode()) != UserMode)
        return FALSE;
    PEPROCESS process = irp ? IoGetRequestorProcess(irp) : (PEPROCESS)KiCurrentThread()->ApcStateProcess;
    return process && PspIsWow64Process(process);
}

PIRP NTAPI IoMakeAssociatedIrp(PIRP master, CCHAR stack_size)
{
    PIRP child = IoAllocateIrp(stack_size, FALSE);
    if (child) {
        child->Flags = IRP_ASSOCIATED_IRP | (master->Flags & 0xe0000u);
        child->AssociatedIrp.MasterIrp = master;
        child->RequestorMode = master->RequestorMode;
        child->Tail.Overlay.OriginalFileObject = master->Tail.Overlay.OriginalFileObject;
        if (!capture_irp_process(child, master->Tail.Overlay.Thread, IoGetRequestorProcess(master))) {
            IoFreeIrp(child);
            return nullptr;
        }
    }
    return child;
}

static void NTAPI release_irp_requestor(PVOID context)
{
    IOP_IRP_REQUESTOR *requestor = context;
    ObDereferenceObject(requestor->Process);
    ExFreePool(requestor);
}

void NTAPI IoFreeIrp(PIRP irp)
{
    if (__atomic_load_n(&g_irp_requestor_count, __ATOMIC_ACQUIRE)) {
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_irp_requestor_lock);
        IOP_IRP_REQUESTOR *requestor = find_irp_requestor(irp);
        if (requestor) {
            RemoveEntryList(&requestor->Links);
            __atomic_sub_fetch(&g_irp_requestor_count, 1, __ATOMIC_RELEASE);
        }
        KeReleaseSpinLock(&g_irp_requestor_lock, irql);
        if (requestor) {
            if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
                release_irp_requestor(requestor);
            } else if (ObDereferenceObjectFast(requestor->Process)) {
                ExFreePool(requestor);
            } else {
                requestor->ReleaseWork.Routine = release_irp_requestor;
                requestor->ReleaseWork.Parameter = requestor;
                ExQueueWorkItem(&requestor->ReleaseWork, 1);
            }
        }
    }
    if (!MmVerifyPool && (irp->AllocationFlags & IRP_LOOKASIDE_OWNED) &&
        irp->Type == IO_TYPE_IRP && irp->StackCount >= 1 && irp->StackCount <= IRP_LOOKASIDE_MAX_STACK &&
        irp->Size == (USHORT)(sizeof(IRP) + (ULONG)irp->StackCount * sizeof(IO_STACK_LOCATION))) {
        CCHAR s = irp->StackCount;
        ULONG64 state = KiDisableInterrupts();
        IOP_IRP_LOOKASIDE *la = &g_irp_lookaside[KeGetCurrentPrcb()->Number];
        if (la->Count[s] < IRP_LOOKASIDE_DEPTH) {
            *(void **)irp = la->Head[s];
            la->Head[s] = irp;
            la->Count[s]++;
            KiRestoreInterrupts(state);
            return;
        }
        KiRestoreInterrupts(state);
    }
    ExFreePool(irp);
}

NTSTATUS FASTCALL IofCallDriver(PDEVICE_OBJECT device, PIRP irp)
{
    irp->CurrentLocation--;
    if (irp->CurrentLocation <= 0)
        KeBugCheckEx(0x00000035, (ULONG_PTR)irp, 0, 0, 0); /* NO_MORE_IRP_STACK_LOCATIONS. */
    PIO_STACK_LOCATION stack = --irp->Tail.Overlay.CurrentStackLocation;
    stack->DeviceObject = device;
    if (stack->MajorFunction == IRP_MJ_PNP && irp->RequestorMode == KernelMode &&
        (device->Flags & DO_BUS_ENUMERATED_DEVICE) &&
        (stack->MinorFunction == IRP_MN_REMOVE_DEVICE || stack->MinorFunction == IRP_MN_SURPRISE_REMOVAL)) {
        ULONG64 lock = KiAcquireDispatcherLock();
        device_extension(device)->Started = FALSE;
        device_extension(device)->Removed = TRUE;
        PopRemoveFxEndpoint(device);
        KiReleaseDispatcherLock(lock);
    }
    return device->DriverObject->MajorFunction[stack->MajorFunction](device, irp);
}

#define STATUS_MORE_PROCESSING_REQUIRED ((NTSTATUS)0xC0000016L)

void FASTCALL IofCompleteRequest(PIRP irp, CCHAR boost)
{
    PIO_STACK_LOCATION top = (PIO_STACK_LOCATION)(irp + 1) + irp->StackCount;
    while (irp->Tail.Overlay.CurrentStackLocation < top) {
        PIO_STACK_LOCATION stack = irp->Tail.Overlay.CurrentStackLocation;
        irp->PendingReturned = (stack->Control & SL_PENDING_RETURNED) != 0;
        irp->CurrentLocation++;
        irp->Tail.Overlay.CurrentStackLocation++;
        BOOLEAN ok = NT_SUCCESS(irp->IoStatus.Status);
        PDEVICE_OBJECT pdo = stack->DeviceObject;
        if (ok && pdo && stack->MajorFunction == IRP_MJ_PNP && irp->RequestorMode == KernelMode &&
            (stack->MinorFunction == IRP_MN_START_DEVICE || stack->MinorFunction == IRP_MN_STOP_DEVICE) &&
            (pdo->Flags & DO_BUS_ENUMERATED_DEVICE)) {
            ULONG64 lock = KiAcquireDispatcherLock();
            if (!IopDeviceDeleting(pdo)) {
                device_extension(pdo)->Started = stack->MinorFunction == IRP_MN_START_DEVICE;
                if (stack->MinorFunction == IRP_MN_STOP_DEVICE)
                    PopRemoveFxEndpoint(pdo);
            }
            KiReleaseDispatcherLock(lock);
        }
        if (stack->CompletionRoutine &&
            ((ok && (stack->Control & SL_INVOKE_ON_SUCCESS)) || (!ok && (stack->Control & SL_INVOKE_ON_ERROR)) ||
             (irp->Cancel && (stack->Control & SL_INVOKE_ON_CANCEL)))) {
            PDEVICE_OBJECT dev = irp->Tail.Overlay.CurrentStackLocation < top
                                     ? irp->Tail.Overlay.CurrentStackLocation->DeviceObject
                                     : nullptr;
            if (stack->CompletionRoutine(dev, irp, stack->Context) == STATUS_MORE_PROCESSING_REQUIRED)
                return;
        } else if (irp->PendingReturned && irp->Tail.Overlay.CurrentStackLocation < top) {
            IoMarkIrpPending(irp);
        }
    }
    if (irp->Flags & IRP_ASSOCIATED_IRP) {
        PIRP master = irp->AssociatedIrp.MasterIrp;
        for (PMDL mdl = irp->MdlAddress; mdl;) {
            PMDL next = mdl->Next;
            if (mdl->MdlFlags & MDL_PAGES_LOCKED)
                MmUnlockPages(mdl);
            IoFreeMdl(mdl);
            mdl = next;
        }
        IoFreeIrp(irp);
        if (!__atomic_sub_fetch(&master->AssociatedIrp.IrpCount, 1, __ATOMIC_ACQ_REL))
            IofCompleteRequest(master, boost);
        return;
    }
    if (irp->UserIosb)
        *irp->UserIosb = irp->IoStatus;
    if (irp->UserEvent)
        KeSetEvent(irp->UserEvent, boost, FALSE);
}

/* One private frame separates final ownership from a filter's completion slot. */
void IopSetFinalCompletion(PIO_STACK_LOCATION owner, PIO_COMPLETION_ROUTINE completion, PVOID context)
{
    owner->CompletionRoutine = completion;
    owner->Context = context;
    owner->Control = SL_INVOKE_ON_SUCCESS | SL_INVOKE_ON_ERROR | SL_INVOKE_ON_CANCEL;
}

typedef struct {
    LIST_ENTRY Links;
    KEVENT Done;
    PIRP Irp;
    PETHREAD Thread;
    PVOID Iosb;
    BOOLEAN Completed, Cancelled, Cancelling;
} IOP_WAIT_REQUEST;

static KSPIN_LOCK g_wait_lock;
static LIST_ENTRY g_wait_requests = {&g_wait_requests, &g_wait_requests};

static NTSTATUS NTAPI wait_complete(PDEVICE_OBJECT device, PIRP irp, PVOID context)
{
    IOP_WAIT_REQUEST *request = context;
    if (!request->Iosb) {
        KeSetEvent(&request->Done, IO_NO_INCREMENT, FALSE);
        return STATUS_MORE_PROCESSING_REQUIRED;
    }
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_wait_lock);
    request->Completed = TRUE;
    BOOLEAN ready = !request->Cancelling;
    KeReleaseSpinLock(&g_wait_lock, irql);
    if (ready)
        KeSetEvent(&request->Done, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

NTSTATUS IopCancelWaitRequests(PETHREAD thread, PVOID iosb)
{
    NTSTATUS status = STATUS_NOT_FOUND;
    for (;;) {
        IOP_WAIT_REQUEST *target = nullptr;
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_wait_lock);
        for (PLIST_ENTRY e = g_wait_requests.Flink; e != &g_wait_requests; e = e->Flink) {
            IOP_WAIT_REQUEST *r = CONTAINING_RECORD(e, IOP_WAIT_REQUEST, Links);
            if (r->Thread == thread && !r->Completed && !r->Cancelled &&
                (!iosb || ((ULONG_PTR)iosb >> 1) == ((ULONG_PTR)r->Iosb >> 1))) {
                r->Cancelled = r->Cancelling = TRUE;
                target = r;
                break;
            }
        }
        KeReleaseSpinLock(&g_wait_lock, irql);
        if (!target)
            return status;
        IoCancelIrp(target->Irp);
        irql = KeAcquireSpinLockRaiseToDpc(&g_wait_lock);
        target->Cancelling = FALSE;
        BOOLEAN ready = target->Completed;
        KeReleaseSpinLock(&g_wait_lock, irql);
        if (ready)
            KeSetEvent(&target->Done, IO_NO_INCREMENT, FALSE);
        status = STATUS_SUCCESS;
    }
}

PIRP IopAllocateWaitIrp(PDEVICE_OBJECT device)
{
    if (device->StackSize <= 0 || device->StackSize >= 126)
        return nullptr;
    PIRP irp = IopAllocateRequestIrp(device->StackSize + 1);
    if (irp) {
        irp->CurrentLocation--;
        irp->Tail.Overlay.CurrentStackLocation--;
    }
    return irp;
}

NTSTATUS IopCallAndWait(PDEVICE_OBJECT device, PIRP irp, PIO_STATUS_BLOCK user_iosb)
{
    IOP_WAIT_REQUEST request = {.Irp = irp, .Thread = PsCurrentThread(), .Iosb = user_iosb};
    KeInitializeEvent(&request.Done, NotificationEvent, FALSE);
    IopSetFinalCompletion(IoGetCurrentIrpStackLocation(irp), wait_complete, &request);
    if (user_iosb) {
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_wait_lock);
        InsertTailList(&g_wait_requests, &request.Links);
        KeReleaseSpinLock(&g_wait_lock, irql);
    }
    IofCallDriver(device, irp);
    if (user_iosb) {
        if (KeWaitForSingleObject(&request.Done, UserRequest, UserMode, FALSE, nullptr) != STATUS_WAIT_0) {
            IopCancelWaitRequests(request.Thread, user_iosb);
            KeWaitForSingleObject(&request.Done, Executive, KernelMode, FALSE, nullptr);
        }
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_wait_lock);
        RemoveEntryList(&request.Links);
        KeReleaseSpinLock(&g_wait_lock, irql);
    } else if (!KeReadStateEvent(&request.Done)) {
        KeWaitForSingleObject(&request.Done, Executive, KernelMode, FALSE, nullptr);
    }
    return irp->IoStatus.Status;
}

NTSTATUS IopSynchronousRequest(PFILE_OBJECT file, UCHAR major, UCHAR minor, PVOID buffer, ULONG length,
                               PIO_STACK_LOCATION params, PIO_STATUS_BLOCK iosb)
{
    PDEVICE_OBJECT base = file->DeviceObject;
    /* A file already pins its built-in device. A concurrent attach after this
     * lookup affects subsequent requests, like an attach after a locked lookup. */
    BOOLEAN borrowed = !base->DriverObject->DriverStart &&
                       !__atomic_load_n(&base->AttachedDevice, __ATOMIC_ACQUIRE);
    PDEVICE_OBJECT device = borrowed ? base : IoGetAttachedDeviceReference(base);
    IOP_STACK_REFERENCE *held = nullptr;
    /* The file already pins a standalone built-in device. */
    NTSTATUS status = device == base && !base->DriverObject->DriverStart ? STATUS_SUCCESS :
                      IopHoldDeviceStack(base, device, &held);
    PIRP irp = NT_SUCCESS(status) ? IopAllocateWaitIrp(device) : nullptr;
    if (!irp) {
        if (NT_SUCCESS(status))
            status = STATUS_INSUFFICIENT_RESOURCES;
        if (iosb)
            *iosb = (IO_STATUS_BLOCK){{status}, 0};
        IopDropDeviceStack(held);
        if (!borrowed)
            ObDereferenceObject(device);
        return status;
    }
    irp->UserBuffer = buffer;
    irp->AssociatedIrp.SystemBuffer = buffer;
    irp->RequestorMode = KernelMode;
    irp->Tail.Overlay.OriginalFileObject = file;
    irp->Flags = IRP_SYNCHRONOUS_API;
    PIO_STACK_LOCATION stack = IoGetNextIrpStackLocation(irp);
    if (params)
        *stack = *params;
    else
        memset(stack, 0, sizeof(*stack));
    stack->MajorFunction = major;
    stack->MinorFunction = minor;
    stack->FileObject = file;
    status = IopCallAndWait(device, irp, nullptr);
    if (iosb)
        *iosb = irp->IoStatus;
    IoFreeIrp(irp);
    IopDropDeviceStack(held);
    if (!borrowed)
        ObDereferenceObject(device);
    return status;
}

/* a device of a driver loaded from a file, which gets its buffers the way windows hands them over. */
BOOLEAN IopIsLoadedDriverDevice(PFILE_OBJECT file)
{
    PDEVICE_OBJECT device = IoGetAttachedDeviceReference(file->DeviceObject);
    PVOID driver_start = device->DriverObject->DriverStart;
    PKLDR_DATA_TABLE_ENTRY module = driver_start ? MiLookupModule((ULONG_PTR)driver_start) : nullptr;
    ObDereferenceObject(device);
    return module && module != MiKernelModule();
}

/*
 * an mdl of the caller's buffer with its pages locked, like the one IoAllocateMdl and MmProbeAndLockPages make for
 * direct i/o. failure is returned to the issuing system call.
 */
static PMDL lock_buffer(PVOID buffer, ULONG length, KPROCESSOR_MODE mode, LOCK_OPERATION operation, NTSTATUS *status)
{
    PMDL mdl = IoAllocateMdl(buffer, length, FALSE, FALSE, nullptr);
    if (!mdl) {
        *status = STATUS_INSUFFICIENT_RESOURCES;
        return nullptr;
    }
    *status = MiProbeAndLockMdl(mdl, mode, operation);
    if (!NT_SUCCESS(*status)) {
        IoFreeMdl(mdl);
        return nullptr;
    }
    return mdl;
}

/*
 * like IopSynchronousServiceTail: the request goes down in the caller's mode with the buffers set up for it, and is
 * waited for when the driver leaves it pending. a buffered answer is copied back to the caller's buffer here, and the
 * pool and the locked pages are let go, as the completion of windows does in the caller's context.
 */
static NTSTATUS driver_request(PDEVICE_OBJECT device, PFILE_OBJECT file, PIO_STACK_LOCATION params,
                               ULONG flags, PUCHAR system, PMDL mdl, PVOID user_buffer, ULONG copy_back,
                               KPROCESSOR_MODE mode, PIO_STATUS_BLOCK user_iosb, PIO_STATUS_BLOCK iosb)
{
    IOP_STACK_REFERENCE *held;
    NTSTATUS status = IopHoldDeviceStack(file->DeviceObject, device, &held);
    PIRP irp = NT_SUCCESS(status) ? IopAllocateWaitIrp(device) : nullptr;
    IO_STATUS_BLOCK local = {};
    if (irp) {
        irp->UserBuffer = user_buffer;
        irp->AssociatedIrp.SystemBuffer = system;
        irp->MdlAddress = mdl;
        irp->RequestorMode = mode;
        irp->Tail.Overlay.OriginalFileObject = file;
        irp->Flags = flags | ((file->Flags & FO_SYNCHRONOUS_IO) ? IRP_SYNCHRONOUS_API : 0);
        PIO_STACK_LOCATION stack = IoGetNextIrpStackLocation(irp);
        *stack = *params;
        stack->FileObject = file;
        status = IopCallAndWait(device, irp, user_iosb);
        local = irp->IoStatus;
        IoFreeIrp(irp);
    } else if (NT_SUCCESS(status)) {
        status = STATUS_INSUFFICIENT_RESOURCES;
    }
    IopDropDeviceStack(held);
    if ((flags & IRP_INPUT_OPERATION) && !NT_ERROR(status) && local.Information) {
        ULONG n = local.Information < copy_back ? (ULONG)local.Information : copy_back;
        local.Information = n;
        if (n && mode == UserMode) {
            status = KiCopyToUser(user_buffer, system, n);
            if (NT_SUCCESS(status))
                status = local.Status;
            else
                local.Information = 0;
        } else if (n) {
            memcpy(user_buffer, system, n);
        }
    }
    if (mdl) {
        if (mdl->MdlFlags & MDL_PAGES_LOCKED)
            MmUnlockPages(mdl);
        IoFreeMdl(mdl);
    }
    if (system)
        ExFreePool(system);
    local.Status = status;
    *iosb = local;
    return status;
}

/*
 * a read or a write of a loaded driver's device, set up like IopReadFile and NtWriteFile: a buffered device gets a copy
 * in pool, a direct one an mdl of the caller's pages, and the others the caller's own buffer.
 */
NTSTATUS IopDriverReadWrite(PFILE_OBJECT file, BOOLEAN write, PVOID buffer, ULONG length, LONGLONG offset, ULONG key,
                            KPROCESSOR_MODE mode, PIO_STATUS_BLOCK user_iosb, PIO_STATUS_BLOCK iosb)
{
    PDEVICE_OBJECT device = IoGetAttachedDeviceReference(file->DeviceObject);
    PUCHAR system = nullptr;
    PMDL mdl = nullptr;
    ULONG flags = write ? IRP_WRITE_OPERATION : IRP_READ_OPERATION;
    NTSTATUS status = STATUS_SUCCESS;
    if (length && (device->Flags & DO_BUFFERED_IO)) {
        system = ExAllocatePool2(POOL_FLAG_NON_PAGED, length, KI_TAG('I', 'o', 'S', 'b'));
        if (!system)
            status = STATUS_INSUFFICIENT_RESOURCES;
        else if (write)
            status = mode == UserMode ? KiCopyFromUser(system, buffer, length) : (memcpy(system, buffer, length), STATUS_SUCCESS);
        flags |= IRP_BUFFERED_IO | IRP_DEALLOCATE_BUFFER | (write ? 0 : IRP_INPUT_OPERATION);
    } else if (length && (device->Flags & DO_DIRECT_IO)) {
        mdl = lock_buffer(buffer, length, mode, write ? IoReadAccess : IoWriteAccess, &status);
    }
    if (!NT_SUCCESS(status)) {
        if (system)
            ExFreePool(system);
        iosb->Status = status;
        iosb->Information = 0;
        ObDereferenceObject(device);
        return status;
    }
    IO_STACK_LOCATION params;
    memset(&params, 0, sizeof(params));
    params.MajorFunction = write ? IRP_MJ_WRITE : IRP_MJ_READ;
    params.Parameters.Read.Length = length;
    params.Parameters.Read.Key = key;
    params.Parameters.Read.ByteOffset.QuadPart = offset;
    status = driver_request(device, file, &params, flags, system, mdl, buffer, write ? 0 : length, mode,
                            user_iosb, iosb);
    ObDereferenceObject(device);
    return status;
}

/*
 * a control request of a loaded driver's device, with the buffers of its transfer method as IopXxxControlFile sets them:
 * buffered requests share one pool copy, direct ones copy the input and lock the output, and the rest pass the
 * caller's pointers.
 */
NTSTATUS IopDriverControl(PFILE_OBJECT file, UCHAR major, ULONG code, PVOID input, ULONG in_len, PVOID output,
                          ULONG out_len, KPROCESSOR_MODE mode, PIO_STATUS_BLOCK iosb)
{
    ULONG method = code & 3, flags = 0, copy_back = 0;
    PUCHAR system = nullptr;
    PMDL mdl = nullptr;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG size = method == METHOD_BUFFERED ? (in_len > out_len ? in_len : out_len) : method == METHOD_NEITHER ? 0 : in_len;
    if (size) {
        system = ExAllocatePool2(POOL_FLAG_NON_PAGED, size, KI_TAG('I', 'o', 'S', 'b'));
        if (!system)
            status = STATUS_INSUFFICIENT_RESOURCES;
        else if (in_len)
            status = mode == UserMode ? KiCopyFromUser(system, input, in_len) : (memcpy(system, input, in_len), STATUS_SUCCESS);
        flags |= IRP_BUFFERED_IO | IRP_DEALLOCATE_BUFFER;
        if (method == METHOD_BUFFERED && out_len) {
            flags |= IRP_INPUT_OPERATION;
            copy_back = out_len;
        }
    }
    if (NT_SUCCESS(status) && out_len && (method == METHOD_IN_DIRECT || method == METHOD_OUT_DIRECT))
        mdl = lock_buffer(output, out_len, mode, method == METHOD_IN_DIRECT ? IoReadAccess : IoWriteAccess, &status);
    if (!NT_SUCCESS(status)) {
        if (system)
            ExFreePool(system);
        iosb->Status = status;
        iosb->Information = 0;
        return status;
    }
    IO_STACK_LOCATION params;
    memset(&params, 0, sizeof(params));
    params.MajorFunction = major;
    params.Parameters.DeviceIoControl.IoControlCode = code;
    params.Parameters.DeviceIoControl.InputBufferLength = in_len;
    params.Parameters.DeviceIoControl.OutputBufferLength = out_len;
    if (method == METHOD_NEITHER)
        params.Parameters.DeviceIoControl.Type3InputBuffer = input;
    PDEVICE_OBJECT device = IoGetAttachedDeviceReference(file->DeviceObject);
    status = driver_request(device, file, &params, flags, system, mdl, output, copy_back, mode, nullptr, iosb);
    ObDereferenceObject(device);
    return status;
}

NTSTATUS IoReadFileObject(PFILE_OBJECT file, PVOID buffer, ULONG length, ULONG64 offset, PULONG read)
{
    IO_STACK_LOCATION params;
    memset(&params, 0, sizeof(params));
    params.Parameters.Read.Length = length;
    params.Parameters.Read.ByteOffset.QuadPart = (LONGLONG)offset;
    IO_STATUS_BLOCK iosb;
    NTSTATUS status = IopSynchronousRequest(file, IRP_MJ_READ, 0, buffer, length, &params, &iosb);
    if (read)
        *read = NT_SUCCESS(status) ? (ULONG)iosb.Information : 0;
    return status;
}

NTSTATUS IoWriteFileObject(PFILE_OBJECT file, const void *buffer, ULONG length, ULONG64 offset, PULONG written)
{
    IO_STACK_LOCATION params;
    memset(&params, 0, sizeof(params));
    params.Parameters.Write.Length = length;
    params.Parameters.Write.ByteOffset.QuadPart = (LONGLONG)offset;
    IO_STATUS_BLOCK iosb;
    NTSTATUS status = IopSynchronousRequest(file, IRP_MJ_WRITE, 0, (PVOID)buffer, length, &params, &iosb);
    if (written)
        *written = (ULONG)iosb.Information;
    return status;
}

NTSTATUS IoQueryFileSize(PFILE_OBJECT file, ULONG64 *size)
{
    FILE_STANDARD_INFORMATION info;
    IO_STACK_LOCATION params;
    memset(&params, 0, sizeof(params));
    params.Parameters.QueryFile.Length = sizeof(info);
    params.Parameters.QueryFile.FileInformationClass = FileStandardInformation;
    NTSTATUS status = IopSynchronousRequest(file, IRP_MJ_QUERY_INFORMATION, 0, &info, sizeof(info), &params, nullptr);
    if (NT_SUCCESS(status))
        *size = (ULONG64)info.EndOfFile.QuadPart;
    return status;
}

static NTSTATUS create_on_driver(PFILE_OBJECT file, PETHREAD thread, PIO_STACK_LOCATION params,
                                 PIO_SECURITY_CONTEXT security, PIO_STATUS_BLOCK iosb)
{
    ACCESS_STATE state;
    AUX_ACCESS_DATA aux;
    GENERIC_MAPPING mapping = {FILE_GENERIC_READ, FILE_GENERIC_WRITE, FILE_GENERIC_EXECUTE, FILE_ALL_ACCESS};
    NTSTATUS status = SeCreateAccessState(&state, &aux, security->DesiredAccess, &mapping);
    if (!NT_SUCCESS(status))
        return status;
    security->AccessState = &state;
    status = IopSynchronousRequest(file, IRP_MJ_CREATE, 0, thread->CreateEa, thread->CreateEaLength, params, iosb);
    security->AccessState = nullptr;
    SeDeleteAccessState(&state);
    return status;
}

static NTSTATUS parse_device(PVOID object, PVOID type, ULONG attributes, PUNICODE_STRING complete,
                             PUNICODE_STRING remaining, PVOID context, PVOID *found)
{
    PDEVICE_OBJECT device = object;
    POPEN_PACKET op = context;
    if (!op || op->Magic != OPEN_PACKET_MAGIC) {
        if (remaining->Length)
            return STATUS_OBJECT_PATH_NOT_FOUND;
        ObReferenceObject(device);
        *found = device;
        return STATUS_SUCCESS;
    }
    PFILE_OBJECT file;
    NTSTATUS status = ObCreateObject(IoFileObjectTypeObject, nullptr, KernelMode, sizeof(FILE_OBJECT), (PVOID *)&file);
    if (!NT_SUCCESS(status))
        return status;
    memset(file, 0, sizeof(*file));
    file->Type = IO_TYPE_FILE;
    file->Size = sizeof(FILE_OBJECT);
    file->DeviceObject = device;
    file->RelatedFileObject = op->RelatedFile;
    KeInitializeEvent(&file->Lock, SynchronizationEvent, FALSE);
    KeInitializeEvent(&file->Event, NotificationEvent, FALSE);
    if (op->Options & (FILE_SYNCHRONOUS_IO_ALERT | FILE_SYNCHRONOUS_IO_NONALERT))
        file->Flags |= FO_SYNCHRONOUS_IO;
    if (op->Options & FILE_NO_INTERMEDIATE_BUFFERING)
        file->Flags |= FO_NO_INTERMEDIATE_BUFFERING;
    if (op->Options & FILE_DELETE_ON_CLOSE)
        file->Flags |= FO_DELETE_ON_CLOSE;
    file->ReadAccess = (op->DesiredAccess & (FILE_READ_DATA | GENERIC_READ | GENERIC_ALL | MAXIMUM_ALLOWED)) != 0;
    file->WriteAccess = (op->DesiredAccess & (FILE_WRITE_DATA | FILE_APPEND_DATA | GENERIC_WRITE | GENERIC_ALL)) != 0;
    file->DeleteAccess = (op->DesiredAccess & DELETE) != 0;
    /* an append-only handle writes at the end of the file, whatever offset the write names. */
    if ((op->DesiredAccess & FILE_APPEND_DATA) &&
        !(op->DesiredAccess & (FILE_WRITE_DATA | GENERIC_WRITE | GENERIC_ALL | MAXIMUM_ALLOWED)))
        file->Flags |= FO_APPEND_ONLY;
    if (remaining->Length) {
        file->FileName.Buffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, remaining->Length + sizeof(WCHAR), KI_TAG('I', 'o', 'F', 'n'));
        if (!file->FileName.Buffer) {
            ObDereferenceObject(file);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        memcpy(file->FileName.Buffer, remaining->Buffer, remaining->Length);
        file->FileName.Buffer[remaining->Length / sizeof(WCHAR)] = 0;
        file->FileName.Length = remaining->Length;
        file->FileName.MaximumLength = (USHORT)(remaining->Length + sizeof(WCHAR));
    }

    IO_SECURITY_CONTEXT security = {};
    security.DesiredAccess = op->DesiredAccess;
    security.SecurityDescriptor = op->Creator;
    IO_STACK_LOCATION params;
    memset(&params, 0, sizeof(params));
    params.Parameters.Create.SecurityContext = &security;
    params.Parameters.Create.Options = (op->Disposition << 24) | (op->Options & 0x00FFFFFF);
    params.Parameters.Create.FileAttributes = (USHORT)op->FileAttributes;
    params.Parameters.Create.ShareAccess = (USHORT)op->ShareAccess;
    if (op->StatOnly)
        params.Flags |= SL_OPEN_STAT_ONLY;
    if (op->UserMode)
        params.Flags |= SL_FORCE_ACCESS_CHECK;
    /* extended attributes travel as the system buffer of the request, the way they do in windows. */
    PETHREAD creator_thread = PsCurrentThread();
    params.Parameters.Create.EaLength = creator_thread->CreateEaLength;
    if (IopIsLoadedDriverDevice(file))
        status = create_on_driver(file, creator_thread, &params, &security, &op->Iosb);
    else
        status = IopSynchronousRequest(file, IRP_MJ_CREATE, 0, creator_thread->CreateEa, creator_thread->CreateEaLength,
                                       &params, &op->Iosb);
    op->Checked = security.Checked;
    op->GrantedAccess = security.GrantedAccess;
    if (status == STATUS_REPARSE) {
        /* a link on the way: the file system put the whole name that the open goes on with in the file object. */
        PWSTR text = file->FileName.Buffer;
        USHORT length = file->FileName.Length;
        file->FileName.Buffer = nullptr;
        file->FileName.Length = file->FileName.MaximumLength = 0;
        file->DeviceObject = nullptr; /* never opened, no close irp. */
        ObDereferenceObject(file);
        complete->Buffer = text;
        complete->Length = length;
        complete->MaximumLength = (USHORT)(length + sizeof(WCHAR));
        return STATUS_REPARSE;
    }
    if (!NT_SUCCESS(status)) {
        file->DeviceObject = nullptr; /* never opened, no close irp. */
        ObDereferenceObject(file);
        return status;
    }
    ObReferenceObject(device);
    file->Flags |= FO_HANDLE_CREATED;
    *found = file;
    return STATUS_SUCCESS;
}

static void file_close(PEPROCESS process, PVOID object, ULONG handle_count)
{
    PFILE_OBJECT file = object;
    FsLocksCleanup(file, process);
    /* the last handle's cleanup is an operation of the thread that closes it. */
    if (handle_count == 1)
        IopCountProcessOperation(PsCurrentProcess(), IO_COUNT_OTHER);
    if (handle_count == 1 && file->DeviceObject)
        IopSynchronousRequest(file, IRP_MJ_CLEANUP, 0, nullptr, 0, nullptr, nullptr);
}

static void file_delete(PVOID object)
{
    PFILE_OBJECT file = object;
    if (file->DeviceObject && (file->Flags & FO_HANDLE_CREATED)) {
        IopSynchronousRequest(file, IRP_MJ_CLOSE, 0, nullptr, 0, nullptr, nullptr);
        ObDereferenceObject(file->DeviceObject);
    }
    if (file->FileName.Buffer)
        ExFreePool(file->FileName.Buffer);
    FsRtlpFreeFileObjectExtension(file);
    IopReleaseCompletion(file);
}

static PVOID file_wait_object(PVOID object)
{
    return &((PFILE_OBJECT)object)->Event;
}

/*
 * a file's descriptor belongs to its file system: a query returns the whole descriptor as a reference in the status
 * block's information, a set passes the whole new one as the first argument. for a device that does not answer, the
 * object manager keeps the descriptor on the file object.
 */
static NTSTATUS file_get_security(PVOID object, PVOID *blob)
{
    PFILE_OBJECT file = object;
    *blob = nullptr;
    if (!file->DeviceObject)
        return STATUS_INVALID_DEVICE_REQUEST;
    IO_STATUS_BLOCK io = {};
    NTSTATUS status = IopSynchronousRequest(file, IRP_MJ_QUERY_SECURITY, 0, nullptr, 0, nullptr, &io);
    if (NT_SUCCESS(status))
        *blob = (PVOID)io.Information;
    return status;
}

static NTSTATUS file_put_security(PVOID object, PVOID blob)
{
    PFILE_OBJECT file = object;
    if (!file->DeviceObject)
        return STATUS_INVALID_DEVICE_REQUEST;
    IO_STACK_LOCATION params;
    memset(&params, 0, sizeof(params));
    params.Parameters.Others.Argument1 = blob;
    return IopSynchronousRequest(file, IRP_MJ_SET_SECURITY, 0, nullptr, 0, &params, nullptr);
}

/* the open goes on with the name that a link gave, which is a whole one. */
static NTSTATUS follow_reparse(PUNICODE_STRING name, ULONG attributes, KPROCESSOR_MODE mode, POPEN_PACKET op, PVOID *found)
{
    NTSTATUS status = ObLookupObjectName(name, nullptr, attributes, nullptr, mode, op, found);
    ExFreePool(name->Buffer);
    return status;
}

static NTSTATUS create_file(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PIO_STATUS_BLOCK iosb,
                            ULONG file_attributes, ULONG share, ULONG disposition, ULONG options, KPROCESSOR_MODE mode,
                            SD_BLOB *creator, BOOLEAN stat_only, BOOLEAN force_check)
{
    OPEN_PACKET op;
    memset(&op, 0, sizeof(op));
    op.Magic = OPEN_PACKET_MAGIC;
    op.StatOnly = stat_only;
    op.Creator = creator;
    op.DesiredAccess = access;
    op.Disposition = disposition;
    op.Options = options;
    op.FileAttributes = file_attributes;
    op.ShareAccess = share;
    op.UserMode = mode == UserMode || force_check;
    PFILE_OBJECT related = nullptr;
    if (attributes->RootDirectory) {
        NTSTATUS st = ObReferenceHandle(attributes->RootDirectory, nullptr, mode, (PVOID *)&related, nullptr);
        if (!NT_SUCCESS(st))
            return st;
        if (OBJECT_TO_HEADER(related)->Type == IoFileObjectTypeObject && (options & FILE_OPEN_BY_FILE_ID) &&
            attributes->ObjectName) {
            /* a file id is not a path: the file system gets it as it is, and the related file only names the volume. */
            UNICODE_STRING remaining = *attributes->ObjectName;
            PVOID found;
            NTSTATUS st = parse_device(related->DeviceObject, nullptr, attributes->Attributes, &remaining, &remaining, &op, &found);
            ObDereferenceObject(related);
            if (iosb)
                *iosb = op.Iosb;
            if (!NT_SUCCESS(st))
                return st;
            return ObInsertObject(found, op.Checked ? op.GrantedAccess : access,
                                  mode == UserMode ? (attributes->Attributes & ~OBJ_KERNEL_HANDLE) : attributes->Attributes, handle);
        }
        if (OBJECT_TO_HEADER(related)->Type == IoFileObjectTypeObject) {
            /* relative opens: prepend the related file name and open on its device. */
            PFILE_OBJECT rel = related;
            UNICODE_STRING *name = attributes->ObjectName;
            ULONG total = rel->FileName.Length + sizeof(WCHAR) + (name ? name->Length : 0);
            PWSTR buf = ExAllocatePool2(POOL_FLAG_PAGED, total + sizeof(WCHAR), KI_TAG('I', 'o', 'R', 'l'));
            if (!buf) {
                ObDereferenceObject(related);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            ULONG n = rel->FileName.Length / sizeof(WCHAR);
            memcpy(buf, rel->FileName.Buffer, rel->FileName.Length);
            if (name && name->Length) {
                if (n == 0 || buf[n - 1] != '\\')
                    buf[n++] = '\\';
                memcpy(buf + n, name->Buffer, name->Length);
                n += name->Length / sizeof(WCHAR);
            }
            buf[n] = 0;
            UNICODE_STRING remaining = {(USHORT)(n * 2), (USHORT)(n * 2 + 2), buf};
            PVOID found;
            NTSTATUS st = parse_device(rel->DeviceObject, nullptr, attributes->Attributes, &remaining, &remaining, &op, &found);
            ExFreePool(buf);
            if (st == STATUS_REPARSE)
                st = follow_reparse(&remaining, attributes->Attributes, mode, &op, &found);
            ObDereferenceObject(related);
            if (iosb)
                *iosb = op.Iosb;
            if (!NT_SUCCESS(st))
                return st;
            return ObInsertObject(found, op.Checked ? op.GrantedAccess : access,
                                  mode == UserMode ? (attributes->Attributes & ~OBJ_KERNEL_HANDLE) : attributes->Attributes, handle);
        }
        ObDereferenceObject(related);
    }
    PVOID found;
    NTSTATUS status = ObLookupObjectName(attributes->ObjectName, attributes->RootDirectory, attributes->Attributes,
                                         nullptr, mode, &op, &found);
    if (iosb)
        *iosb = op.Iosb;
    if (!NT_SUCCESS(status))
        return status;
    if (OBJECT_TO_HEADER(found)->Type != IoFileObjectTypeObject) {
        /* a query of attributes at a directory of the object namespace, such as \??\, names no file: the programs that
           walk a path up to its root, as the sandbox of chromium does, expect a name error from it. */
        NTSTATUS mismatch = stat_only && OBJECT_TO_HEADER(found)->Type == ObDirectoryType ? STATUS_OBJECT_NAME_INVALID
                                                                                          : STATUS_OBJECT_TYPE_MISMATCH;
        ObDereferenceObject(found);
        return mismatch;
    }
    ULONG attrs = attributes->Attributes;
    if (mode == UserMode)
        attrs &= ~OBJ_KERNEL_HANDLE;
    return ObInsertObject(found, op.Checked ? op.GrantedAccess : access, attrs, handle);
}

static NTSTATUS create_file_captured(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes,
                                     PIO_STATUS_BLOCK iosb, ULONG file_attributes, ULONG share, ULONG disposition,
                                     ULONG options, KPROCESSOR_MODE mode, BOOLEAN stat_only, BOOLEAN force_check)
{
    IopCountOperation(IO_COUNT_OTHER, FALSE);
    SD_BLOB *creator = nullptr;
    if (attributes->SecurityDescriptor) {
        NTSTATUS status = SeSdCapture(attributes->SecurityDescriptor, mode, &creator);
        if (!NT_SUCCESS(status))
            return status;
    }
    NTSTATUS status = create_file(handle, access, attributes, iosb, file_attributes, share, disposition, options, mode,
                                  creator, stat_only, force_check);
    if (creator)
        SeSdDereference(creator);
    return status;
}

NTSTATUS IopCreateFileEx(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PIO_STATUS_BLOCK iosb,
                         ULONG file_attributes, ULONG share, ULONG disposition, ULONG options, KPROCESSOR_MODE mode,
                         BOOLEAN stat_only)
{
    return create_file_captured(handle, access, attributes, iosb, file_attributes, share, disposition, options, mode,
                                stat_only, FALSE);
}

/* a kernel mode open that the file system holds to the descriptors, for the opens made on a program's behalf. */
NTSTATUS IopCreateFileChecked(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PIO_STATUS_BLOCK iosb,
                              ULONG share, ULONG disposition, ULONG options)
{
    return create_file_captured(handle, access, attributes, iosb, 0, share, disposition, options, KernelMode, FALSE, TRUE);
}

NTSTATUS IopCreateFile(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PIO_STATUS_BLOCK iosb,
                       ULONG file_attributes, ULONG share, ULONG disposition, ULONG options, KPROCESSOR_MODE mode)
{
    return IopCreateFileEx(handle, access, attributes, iosb, file_attributes, share, disposition, options, mode, FALSE);
}

NTSTATUS IopOpenFileObject(PCUNICODE_STRING path, ACCESS_MASK access, ULONG options, PFILE_OBJECT *out)
{
    OPEN_PACKET op;
    memset(&op, 0, sizeof(op));
    op.Magic = OPEN_PACKET_MAGIC;
    op.DesiredAccess = access;
    op.Disposition = FILE_OPEN;
    op.Options = options | FILE_SYNCHRONOUS_IO_NONALERT;
    op.ShareAccess = FILE_SHARE_READ | FILE_SHARE_DELETE;
    UNICODE_STRING p = *path;
    PVOID found;
    NTSTATUS status = ObLookupObjectName(&p, nullptr, OBJ_CASE_INSENSITIVE, nullptr, KernelMode, &op, &found);
    if (!NT_SUCCESS(status))
        return status;
    if (OBJECT_TO_HEADER(found)->Type != IoFileObjectTypeObject) {
        ObDereferenceObject(found);
        return STATUS_OBJECT_TYPE_MISMATCH;
    }
    *out = found;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI IoGetDeviceObjectPointer(PUNICODE_STRING name, ACCESS_MASK access, PFILE_OBJECT *file,
                                        PDEVICE_OBJECT *device)
{
    PFILE_OBJECT f;
    NTSTATUS status = IopOpenFileObject(name, access, 0, &f);
    if (!NT_SUCCESS(status))
        return status;
    *file = f;
    *device = IoGetRelatedDeviceObject(f);
    return STATUS_SUCCESS;
}

/* The builder owns the allocations recorded in its upper stack frame. Lower drivers may
   replace the IRP buffer pointers or pause unwinding with STATUS_MORE_PROCESSING_REQUIRED. */
static NTSTATUS NTAPI built_request_complete(PDEVICE_OBJECT device, PIRP irp, PVOID context)
{
    (void)device;
    PIO_STACK_LOCATION owner = context;
    PVOID system = owner->Parameters.Others.Argument1;
    PMDL mdl = owner->Parameters.Others.Argument2;
    ULONG limit = (ULONG)(ULONG_PTR)owner->Parameters.Others.Argument4;
    if (!NT_ERROR(irp->IoStatus.Status) && owner->MajorFunction != IRP_MJ_PNP && owner->MajorFunction != IRP_MJ_POWER) {
        if (irp->IoStatus.Information > limit)
            irp->IoStatus.Information = limit;
        if (owner->Flags && irp->IoStatus.Information)
            memcpy(owner->Parameters.Others.Argument3, system, irp->IoStatus.Information);
    }
    if (mdl) {
        if (mdl->MdlFlags & MDL_PAGES_LOCKED)
            MmUnlockPages(mdl);
        IoFreeMdl(mdl);
    }
    if (system)
        ExFreePool(system);
    if (irp->UserIosb)
        *irp->UserIosb = irp->IoStatus;
    if (irp->UserEvent)
        KeSetEvent(irp->UserEvent, 0, FALSE);
    IoFreeIrp(irp);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static void own_built_request(PIRP irp, BOOLEAN copy_back, PVOID output, ULONG limit)
{
    /* Reserve an upper location for final copy-back and cleanup without using a caller's completion slot. */
    irp->CurrentLocation--;
    PIO_STACK_LOCATION owner = --irp->Tail.Overlay.CurrentStackLocation;
    owner->CompletionRoutine = built_request_complete;
    owner->Context = owner;
    owner->Flags = copy_back;
    owner->Parameters.Others.Argument1 = irp->AssociatedIrp.SystemBuffer;
    owner->Parameters.Others.Argument2 = irp->MdlAddress;
    owner->Parameters.Others.Argument3 = output;
    owner->Parameters.Others.Argument4 = (PVOID)(ULONG_PTR)limit;
    owner->Control = SL_INVOKE_ON_SUCCESS | SL_INVOKE_ON_ERROR | SL_INVOKE_ON_CANCEL;
}

static PIRP build_fsd(ULONG major, PDEVICE_OBJECT device, PVOID buffer, ULONG length,
                      PLARGE_INTEGER offset, PIO_STATUS_BLOCK iosb, PKEVENT event, BOOLEAN synchronous)
{
    BOOLEAN transfer = major == IRP_MJ_READ || major == IRP_MJ_WRITE;
    if (!device || device->StackSize <= 0 || device->StackSize + synchronous >= 127 ||
        (!transfer && major != IRP_MJ_PNP && major != IRP_MJ_POWER && major != IRP_MJ_FLUSH_BUFFERS &&
         major != IRP_MJ_SHUTDOWN) || (transfer && length && !buffer))
        return nullptr;
    PIRP irp = IopAllocateRequestIrp((CCHAR)(device->StackSize + synchronous));
    if (!irp)
        return nullptr;
    BOOLEAN buffered = transfer && (device->Flags & DO_BUFFERED_IO);
    if (buffered && length) {
        irp->AssociatedIrp.SystemBuffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, length, KI_TAG('I', 'o', 'F', 'b'));
        if (!irp->AssociatedIrp.SystemBuffer) {
            IoFreeIrp(irp);
            return nullptr;
        }
        irp->Flags = IRP_BUFFERED_IO | IRP_DEALLOCATE_BUFFER;
        if (major == IRP_MJ_WRITE)
            memcpy(irp->AssociatedIrp.SystemBuffer, buffer, length);
        else
            irp->Flags |= IRP_INPUT_OPERATION;
    } else if (transfer && length && (device->Flags & DO_DIRECT_IO)) {
        NTSTATUS status;
        irp->MdlAddress = lock_buffer(buffer, length, KernelMode, major == IRP_MJ_READ ? IoWriteAccess : IoReadAccess, &status);
        if (!irp->MdlAddress) {
            IoFreeIrp(irp);
            return nullptr;
        }
    }
    irp->RequestorMode = KernelMode;
    irp->UserBuffer = buffer;
    irp->UserIosb = iosb;
    irp->UserEvent = event;
    if (synchronous) {
        irp->Flags |= IRP_SYNCHRONOUS_API;
        own_built_request(irp, buffered && major == IRP_MJ_READ, buffer, length);
        IoGetCurrentIrpStackLocation(irp)->MajorFunction = (UCHAR)major;
    }
    PIO_STACK_LOCATION stack = IoGetNextIrpStackLocation(irp);
    stack->MajorFunction = (UCHAR)major;
    if (transfer) {
        stack->Parameters.Read.Length = length;
        if (offset)
            stack->Parameters.Read.ByteOffset = *offset;
    }
    return irp;
}

PIRP NTAPI IoBuildSynchronousFsdRequest(ULONG major, PDEVICE_OBJECT device, PVOID buffer, ULONG length,
                                        PLARGE_INTEGER offset, PKEVENT event, PIO_STATUS_BLOCK iosb)
{
    return build_fsd(major, device, buffer, length, offset, iosb, event, TRUE);
}

PIRP NTAPI IoBuildAsynchronousFsdRequest(ULONG major, PDEVICE_OBJECT device, PVOID buffer, ULONG length,
                                         PLARGE_INTEGER offset, PIO_STATUS_BLOCK iosb)
{
    return build_fsd(major, device, buffer, length, offset, iosb, nullptr, FALSE);
}

PIRP NTAPI IoBuildDeviceIoControlRequest(ULONG code, PDEVICE_OBJECT device, PVOID input, ULONG in_len, PVOID output,
                                         ULONG out_len, BOOLEAN internal, PKEVENT event, PIO_STATUS_BLOCK iosb)
{
    if (!device || device->StackSize <= 0 || device->StackSize >= 127 || (in_len && !input) || (out_len && !output))
        return nullptr;
    PIRP irp = IopAllocateRequestIrp((CCHAR)(device->StackSize + 1));
    if (!irp)
        return nullptr;
    ULONG method = code & 3;
    ULONG size = method == METHOD_BUFFERED ? (in_len > out_len ? in_len : out_len)
                                         : method == METHOD_NEITHER ? 0 : in_len;
    if (size) {
        irp->AssociatedIrp.SystemBuffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, size, KI_TAG('I', 'o', 'C', 'b'));
        if (!irp->AssociatedIrp.SystemBuffer) {
            IoFreeIrp(irp);
            return nullptr;
        }
        if (in_len)
            memcpy(irp->AssociatedIrp.SystemBuffer, input, in_len);
        irp->Flags |= IRP_BUFFERED_IO | IRP_DEALLOCATE_BUFFER;
    }
    if ((method == METHOD_IN_DIRECT || method == METHOD_OUT_DIRECT) && out_len) {
        NTSTATUS status;
        irp->MdlAddress = lock_buffer(output, out_len, KernelMode,
                                     method == METHOD_IN_DIRECT ? IoReadAccess : IoWriteAccess, &status);
        if (!irp->MdlAddress) {
            if (irp->AssociatedIrp.SystemBuffer)
                ExFreePool(irp->AssociatedIrp.SystemBuffer);
            IoFreeIrp(irp);
            return nullptr;
        }
    }
    if (method == METHOD_BUFFERED && out_len)
        irp->Flags |= IRP_INPUT_OPERATION;
    irp->Flags |= IRP_SYNCHRONOUS_API;
    irp->RequestorMode = KernelMode;
    irp->UserBuffer = output;
    irp->UserEvent = event;
    irp->UserIosb = iosb;
    own_built_request(irp, method == METHOD_BUFFERED, output, out_len);
    PIO_STACK_LOCATION stack = IoGetNextIrpStackLocation(irp);
    stack->MajorFunction = internal ? IRP_MJ_INTERNAL_DEVICE_CONTROL : IRP_MJ_DEVICE_CONTROL;
    stack->Parameters.DeviceIoControl.IoControlCode = code;
    stack->Parameters.DeviceIoControl.InputBufferLength = in_len;
    stack->Parameters.DeviceIoControl.OutputBufferLength = out_len;
    if (method == METHOD_NEITHER)
        stack->Parameters.DeviceIoControl.Type3InputBuffer = input;
    return irp;
}

static void device_delete(PVOID object)
{
    PDEVICE_OBJECT device = object;
    if (device->AttachedDevice)
        IoDetachDevice(device);
    ObDereferenceObject(device->DriverObject);
}

void IoInitialize(void)
{
    OBJECT_TYPE_INITIALIZER init = {};
    init.ValidAccessMask = FILE_ALL_ACCESS;
    init.ParseProcedure = parse_device;
    init.DeleteProcedure = device_delete;
    IoDeviceObjectType = ObCreateObjectType(L"Device", &init);
    memset(&init, 0, sizeof(init));
    init.DeleteProcedure = IopDeleteDriverObject;
    IoDriverObjectType = ObCreateObjectType(L"Driver", &init);
    init.ValidAccessMask = FILE_ALL_ACCESS;
    init.CloseProcedure = file_close;
    init.DeleteProcedure = file_delete;
    init.WaitObject = file_wait_object;
    ObSetGenericMapping(&init, 0x120089, 0x120116, 0x1200A0, 0x1F01FF);
    init.GetSecurity = file_get_security;
    init.PutSecurity = file_put_security;
    IoFileObjectTypeObject = ObCreateObjectType(L"File", &init);
    IopInitializePnpTree();
    IopInitializeWmi();
    IopInitializeCompletion();
    IopInitializeWaitPackets();
    IopInitializeNull();
    IopInitializeBluetooth();
    IopInitializeTpm();
    IopInitializeNamedPipes();
    IopInitializeConsole();
    IopInitializeAfd();
    IopInitializeHttp();
    IopInitializeRedirector();
    IopInitializePads();
    IopInitializeCameras();
    IopInitializeCodec();
    IoCreateMmcssDevice();

    NTSTATUS status = IoCreateDriver(L"\\FileSystem\\Ntfs", MimeFsDriverEntry, nullptr);
    if (!NT_SUCCESS(status))
        KiLogPrintf("file system failed to start: %08x", status);
    ObCreateSymbolicLink(L"\\GLOBAL??\\C:", L"\\Device\\HarddiskVolume1");
    ObCreateSymbolicLink(L"\\GLOBAL??\\Z:", L"\\Device\\HarddiskVolume2");
    ObCreateSymbolicLink(L"\\GLOBAL??\\PhysicalDrive0", L"\\Device\\Harddisk0");
    ObCreateSymbolicLink(L"\\GLOBAL??\\SystemRoot", L"\\Device\\HarddiskVolume1\\Windows");
    IopInitializeDrives();
}
