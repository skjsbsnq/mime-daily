#include <mime/ddk.h>
#include <mime/ntrtl.h>
#include <mime/pofx.h>

NTKERNELAPI BOOLEAN NTAPI InbvCheckDisplayOwnership(void);
NTKERNELAPI void NTAPI InbvEnableBootDriver(BOOLEAN enable);
NTKERNELAPI NTSTATUS NTAPI InbvNotifyDisplayOwnershipChange(PVOID parameters, ULONG flags);
NTKERNELAPI NTSTATUS NTAPI InbvSetVirtualFrameBuffer(PVOID buffer, ULONG flags);
NTKERNELAPI NTSTATUS NTAPI DbgkWerCaptureLiveKernelDump(PCWSTR, ULONG, ULONG_PTR, ULONG_PTR, ULONG_PTR, ULONG_PTR,
                                                      ULONG_PTR, ULONG_PTR, ULONG);
NTKERNELAPI NTSTATUS NTAPI DbgkWerCaptureLiveKernelDump2(PCWSTR, ULONG, ULONG_PTR, ULONG_PTR, ULONG_PTR, ULONG_PTR,
                                                       PVOID);
NTKERNELAPI NTSTATUS NTAPI ZwSystemDebugControl(ULONG, PVOID, ULONG, PVOID, ULONG, PULONG);
NTKERNELAPI NTSTATUS NTAPI HvlRegisterWheaErrorNotification(PVOID callback);
NTKERNELAPI NTSTATUS NTAPI WheaInitializeRecordHeader(PVOID header);
NTKERNELAPI void NTAPI WheaGetCurrentProcessName(PUCHAR *name, PULONG length);
NTKERNELAPI ULONG NTAPI RtlFindNextForwardRunClear(PRTL_BITMAP bitmap, ULONG from, PULONG start);

typedef struct _CALLBACK_OBJECT CALLBACK_OBJECT;
NTKERNELAPI NTSTATUS NTAPI ExCreateCallback(CALLBACK_OBJECT **object, POBJECT_ATTRIBUTES attributes,
                                            BOOLEAN create, BOOLEAN multiple);
NTKERNELAPI PVOID NTAPI ExRegisterCallback(CALLBACK_OBJECT *object, void (NTAPI *routine)(PVOID, PVOID, PVOID),
                                          PVOID context);
NTKERNELAPI void NTAPI ExNotifyCallback(CALLBACK_OBJECT *object, PVOID arg1, PVOID arg2);
NTKERNELAPI void NTAPI ExUnregisterCallback(PVOID registration);
NTKERNELAPI PVOID NTAPI ExAllocateTimer(void (NTAPI *callback)(PVOID, PVOID), PVOID context, ULONG attributes);
NTKERNELAPI BOOLEAN NTAPI ExSetTimer(PVOID timer, LONGLONG due, LONGLONG period, PVOID params);
NTKERNELAPI BOOLEAN NTAPI ExCancelTimer(PVOID timer, PVOID params);
NTKERNELAPI BOOLEAN NTAPI ExDeleteTimer(PVOID timer, BOOLEAN cancel, BOOLEAN wait, PVOID params);

typedef struct {
    PVOID Registration;
    ULONG Calls;
} CALLBACK_TEST;

static void NTAPI unregister_self(PVOID context, PVOID arg1, PVOID arg2)
{
    CALLBACK_TEST *test = context;
    test->Calls++;
    ExUnregisterCallback(test->Registration);
}

static BOOLEAN callback_contract(void)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Callback\\MimeKernelContract");
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    CALLBACK_OBJECT *object;
    if (!NT_SUCCESS(ExCreateCallback(&object, &attributes, TRUE, FALSE)))
        return FALSE;
    CALLBACK_TEST test = {};
    test.Registration = ExRegisterCallback(object, unregister_self, &test);
    if (test.Registration) {
        ExNotifyCallback(object, nullptr, nullptr);
        ExNotifyCallback(object, nullptr, nullptr);
    }
    ObDereferenceObject(object);
    return test.Calls == 1;
}

static void NTAPI timer_expired(PVOID timer, PVOID context)
{
    KeSetEvent(context, IO_NO_INCREMENT, FALSE);
}

static BOOLEAN timer_contract(void)
{
    KEVENT fired;
    KeInitializeEvent(&fired, SynchronizationEvent, FALSE);
    PVOID timer = ExAllocateTimer(timer_expired, &fired, 0);
    if (!timer)
        return FALSE;
    ExSetTimer(timer, -2500000, 0, nullptr);
    BOOLEAN cancelled = ExCancelTimer(timer, nullptr);
    LARGE_INTEGER deadline = {.QuadPart = -4000000};
    NTSTATUS status = KeWaitForSingleObject(&fired, Executive, KernelMode, FALSE, &deadline);
    ExSetTimer(timer, -10000, 0, nullptr);
    LARGE_INTEGER delivery = {.QuadPart = -30000000};
    NTSTATUS delivered = KeWaitForSingleObject(&fired, Executive, KernelMode, FALSE, &delivery);
    ExDeleteTimer(timer, TRUE, TRUE, nullptr);
    return cancelled && status == STATUS_TIMEOUT && delivered == STATUS_SUCCESS;
}

static BOOLEAN mdl_contract(void)
{
    MDL caller = {.ByteCount = 1};
    if (MmCreateMdl(&caller, (PVOID)(ULONG_PTR)PAGE_SIZE, 8192u * PAGE_SIZE) || caller.ByteCount != 1)
        return FALSE;
    PMDL large = MmCreateMdl(nullptr, (PVOID)(ULONG_PTR)PAGE_SIZE, 8192u * PAGE_SIZE);
    if (!large)
        return FALSE;
    ExFreePool(large);

    PUCHAR buffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, 2 * PAGE_SIZE, 'lMdT');
    if (!buffer)
        return FALSE;
    PMDL mdl = IoAllocateMdl(buffer + PAGE_SIZE - 1, 2, FALSE, FALSE, nullptr);
    BOOLEAN passed = FALSE;
    if (mdl) {
        buffer[PAGE_SIZE - 1] = 0xa5;
        buffer[PAGE_SIZE] = 0x5a;
        MmProbeAndLockPages(mdl, KernelMode, IoReadAccess);
        const UCHAR *alias = MmMapLockedPagesSpecifyCache(mdl, KernelMode, MmCached, nullptr, FALSE,
                                                          MdlMappingNoWrite);
        passed = alias && alias[0] == 0xa5 && alias[1] == 0x5a &&
                 MmProtectMdlSystemAddress(mdl, PAGE_READWRITE) == STATUS_ACCESS_DENIED;
        MmUnlockPages(mdl);
        passed = passed && !mdl->MappedSystemVa && !(mdl->MdlFlags & (MDL_MAPPED_TO_SYSTEM_VA | MDL_PAGES_LOCKED));
        IoFreeMdl(mdl);
    }
    ExFreePool(buffer);
    return passed;
}

static NTSTATUS NTAPI complete_pnp(PDEVICE_OBJECT device, PIRP irp)
{
    irp->IoStatus.Status = STATUS_SUCCESS;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS pnp_request(PDEVICE_OBJECT device, UCHAR minor)
{
    PIRP irp = IoAllocateIrp(device->StackSize, FALSE);
    if (!irp)
        return STATUS_INSUFFICIENT_RESOURCES;
    irp->RequestorMode = KernelMode;
    PIO_STACK_LOCATION next = IoGetNextIrpStackLocation(irp);
    next->MajorFunction = IRP_MJ_PNP;
    next->MinorFunction = minor;
    IoCallDriver(device, irp);
    NTSTATUS status = irp->IoStatus.Status;
    IoFreeIrp(irp);
    return status;
}

static BOOLEAN pofx_contract(PDRIVER_OBJECT driver)
{
    PDEVICE_OBJECT device;
    if (!NT_SUCCESS(IoCreateDevice(driver, 0, nullptr, FILE_DEVICE_UNKNOWN, 0, FALSE, &device)))
        return FALSE;
    device->Flags |= DO_BUS_ENUMERATED_DEVICE;
    PDRIVER_DISPATCH previous = driver->MajorFunction[IRP_MJ_PNP];
    driver->MajorFunction[IRP_MJ_PNP] = complete_pnp;
    PO_FX_DEVICE_V1 description = {.Version = PO_FX_VERSION_V1, .ComponentCount = 1};
    PVOID before = nullptr, started = nullptr, removed = nullptr;
    NTSTATUS before_status = PoFxRegisterDevice(device, &description, &before);
    if (before)
        PoFxUnregisterDevice(before);
    NTSTATUS start_status = pnp_request(device, IRP_MN_START_DEVICE);
    NTSTATUS register_status = PoFxRegisterDevice(device, &description, &started);
    NTSTATUS remove_status = pnp_request(device, IRP_MN_REMOVE_DEVICE);
    NTSTATUS removed_status = PoFxRegisterDevice(device, &description, &removed);
    if (removed)
        PoFxUnregisterDevice(removed);
    if (started)
        PoFxUnregisterDevice(started);
    IoDeleteDevice(device);
    driver->MajorFunction[IRP_MJ_PNP] = previous;
    return before_status == STATUS_NO_SUCH_DEVICE && !before &&
           start_status == STATUS_SUCCESS && register_status == STATUS_SUCCESS && started &&
           remove_status == STATUS_SUCCESS && removed_status == STATUS_NO_SUCH_DEVICE && !removed;
}

static BOOLEAN companion_contract(void)
{
    InbvEnableBootDriver(TRUE);
    if (InbvCheckDisplayOwnership() ||
        InbvNotifyDisplayOwnershipChange(nullptr, 0) != STATUS_NOT_IMPLEMENTED ||
        InbvSetVirtualFrameBuffer(nullptr, 0) != STATUS_NOT_IMPLEMENTED)
        return FALSE;

    if (DbgkWerCaptureLiveKernelDump(L"Batch26C", 0, 0, 0, 0, 0, 0, 0, 0) != STATUS_DEVICE_NOT_READY ||
        DbgkWerCaptureLiveKernelDump2(L"Batch26C", 0, 0, 0, 0, 0, nullptr) != STATUS_DEVICE_NOT_READY ||
        ZwSystemDebugControl(0x25, nullptr, 0, nullptr, 0, nullptr) != STATUS_DEVICE_NOT_READY)
        return FALSE;
    KIRQL saved = KeRaiseIrqlToDpcLevel();
    NTSTATUS raised = DbgkWerCaptureLiveKernelDump2(L"Batch26C", 0, 0, 0, 0, 0, nullptr);
    KeLowerIrql(saved);
    if (raised != STATUS_INVALID_LEVEL)
        return FALSE;

    /* CPER header offsets are public. Preserve the canary immediately after the header. */
    struct {
        ULONG Signature;
        USHORT Revision;
        UCHAR HeaderFields[90];
        ULONG64 RecordId;
        UCHAR Tail[24];
        ULONG Canary;
    } record = {.Canary = 0x11223344};
    MIME_FIELD_AT(typeof(record), RecordId, 96);
    MIME_FIELD_AT(typeof(record), Canary, 128);
    if (HvlRegisterWheaErrorNotification(nullptr) != STATUS_NOT_SUPPORTED ||
        WheaInitializeRecordHeader(nullptr) != STATUS_INVALID_PARAMETER ||
        WheaInitializeRecordHeader(&record) != STATUS_SUCCESS)
        return FALSE;
    ULONG64 first_id = record.RecordId;
    if (WheaInitializeRecordHeader(&record) != STATUS_SUCCESS || record.Signature != 0x52455043 ||
        record.Revision != 0x210 || record.RecordId <= first_id || record.Canary != 0x11223344)
        return FALSE;

    ULONG length = 0;
    PUCHAR name = nullptr;
    WheaGetCurrentProcessName(&name, &length);
    if (!name || !length)
        return FALSE;
    UCHAR bytes[2] = {0, 0xcc};
    PUCHAR output = bytes;
    length = 1;
    WheaGetCurrentProcessName(&output, &length);
    return length == 1 && bytes[0] == name[0] && bytes[1] == 0xcc;
}

static void NTAPI unload(PDRIVER_OBJECT driver)
{
    (void)driver;
    DbgPrint("Mime kernel contract driver unloaded\n");
}

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry_path)
{
    ULONG bits[3] = {~0u, ~0u, 0x5a5a5a5au};
    RTL_BITMAP bitmap;
    RtlInitializeBitMap(&bitmap, bits, 64);
    RtlClearBits(&bitmap, 29, 6);
    if (RtlFindClearBitsAndSet(&bitmap, 6, 29) != 29 ||
        bits[0] != ~0u || bits[1] != ~0u || bits[2] != 0x5a5a5a5au)
        return STATUS_UNSUCCESSFUL;
    ULONG start;
    if (RtlFindNextForwardRunClear(&bitmap, 29, &start) || start != 64 ||
        RtlFindNextForwardRunClear(&bitmap, 80, &start) || start != 80)
        return STATUS_UNSUCCESSFUL;
    ULONG coarsest, finest, current;
    ExQueryTimerResolution(&coarsest, &finest, &current);
    if (!finest || finest > current || current > coarsest)
        return STATUS_UNSUCCESSFUL;
    ULONG requested = ExSetTimerResolution(finest, TRUE);
    ULONG second_vote = ExSetTimerResolution(coarsest, TRUE);
    ULONG remaining_vote = ExSetTimerResolution(0, FALSE);
    ExQueryTimerResolution(&coarsest, &finest, &current);
    ExSetTimerResolution(0, FALSE);
    if (requested != finest || second_vote != finest || remaining_vote != finest || current != finest ||
        !callback_contract() || !timer_contract() || !mdl_contract() || !pofx_contract(driver))
        return STATUS_UNSUCCESSFUL;
    if (!companion_contract()) {
        DbgPrint("Batch 26C kernel companion contract failed\n");
        return STATUS_UNSUCCESSFUL;
    }
    driver->DriverUnload = unload;
    DbgPrint("Mime kernel contract driver initialized\n");
    return STATUS_SUCCESS;
}
