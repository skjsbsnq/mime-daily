#include <mime/ddk.h>
#include <mime/ntrtl.h>
#include "contract.h"

static REGHANDLE registration, self_registration;
static ULONG callbacks;
static UNICODE_STRING link_name;

static void NTAPI enabled(const GUID *source, ULONG control, UCHAR level, ULONGLONG any, ULONGLONG all,
                          PEVENT_FILTER_DESCRIPTOR filter, PVOID context)
{
    ULONG flag = control == 1 ? SEEN_ENABLE : control == 2 ? SEEN_CAPTURE : SEEN_DISABLE;
    __atomic_fetch_or(&callbacks, flag, __ATOMIC_RELEASE);
}

static void NTAPI self_unregister(const GUID *source, ULONG control, UCHAR level, ULONGLONG any,
                                  ULONGLONG all, PEVENT_FILTER_DESCRIPTOR filter, PVOID context)
{
    if (control != 2)
        return;
    REGHANDLE old = self_registration;
    if (old && NT_SUCCESS(EtwUnregister(old)) && !EtwProviderEnabled(old, 4, 5))
        __atomic_fetch_or(&callbacks, SEEN_SELF_REMOVED, __ATOMIC_RELEASE);
}

static void unregister_self_provider(void)
{
    if (self_registration)
        EtwUnregister(self_registration);
}

static NTSTATUS write_events(ETW_TEST_RESULT *result)
{
    ULONG marker = ETW_TEST_MARKER;
    EVENT_DATA_DESCRIPTOR data = {.Ptr = (ULONG_PTR)&marker, .Size = sizeof(marker)};
    const EVENT_DESCRIPTOR events[] = {
        {.Id = 31, .Level = 4, .Keyword = 5},
        {.Id = 32, .Level = 4, .Keyword = 5}, /* event ID */
        {.Id = 31, .Level = 6, .Keyword = 5}, /* level */
        {.Id = 31, .Level = 4, .Keyword = 4}, /* match-all */
        {.Id = 31, .Level = 4, .Keyword = 1}, /* match-any */
        {.Id = 31, .Level = 4, .Keyword = 0}, /* ignore keyword zero */
    };
    result->Accepted = EtwEventEnabled(registration, &events[0]);
    for (ULONG i = 1; i < RTL_NUMBER_OF(events); ++i)
        result->Rejected += !EtwEventEnabled(registration, &events[i]);
    for (ULONG i = 0; i < RTL_NUMBER_OF(events); ++i) {
        NTSTATUS status = i ? EtwWrite(registration, &events[i], &test_activity, 1, &data)
                            : EtwWriteTransfer(registration, &events[i], &test_activity, &test_related, 1, &data);
        if (!NT_SUCCESS(status))
            return status;
    }
    if (result->Accepted) {
        data.Size = 0xffffffffu;
        result->BoundsChecked += EtwWrite(registration, &events[0], nullptr, 1, &data) == STATUS_BUFFER_OVERFLOW;
        data.Ptr = 0x10000;
        data.Size = sizeof(marker);
        result->BoundsChecked += EtwWrite(registration, &events[0], nullptr, 1, &data) == STATUS_INVALID_PARAMETER;
        result->BoundsChecked += EtwWrite(registration, &events[0], nullptr, 129, &data) == STATUS_INVALID_PARAMETER;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI dispatch(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    NTSTATUS status = STATUS_SUCCESS;
    ULONG_PTR bytes = 0;
    if (stack->MajorFunction == IRP_MJ_DEVICE_CONTROL) {
        status = STATUS_INVALID_PARAMETER;
        if (stack->Parameters.DeviceIoControl.IoControlCode == ETW_TEST_IOCTL &&
            stack->Parameters.DeviceIoControl.InputBufferLength == sizeof(ULONG) &&
            stack->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(ETW_TEST_RESULT)) {
            ULONG command = *(ULONG *)irp->AssociatedIrp.SystemBuffer;
            ETW_TEST_RESULT result = {.Callbacks = __atomic_load_n(&callbacks, __ATOMIC_ACQUIRE)};
            if (command == TEST_WRITE && registration)
                status = write_events(&result);
            else if (command == TEST_QUERY)
                status = STATUS_SUCCESS;
            else if (command == TEST_REMOVE && registration) {
                REGHANDLE old = registration;
                status = EtwUnregister(old);
                if (NT_SUCCESS(status)) {
                    registration = 0;
                    const EVENT_DESCRIPTOR event = {.Id = 31, .Level = 4, .Keyword = 5};
                    result.StaleRejected = !EtwProviderEnabled(old, 4, 5) &&
                                           EtwWrite(old, &event, nullptr, 0, nullptr) == STATUS_INVALID_HANDLE &&
                                           EtwUnregister(old) == STATUS_INVALID_HANDLE;
                }
            }
            if (NT_SUCCESS(status)) {
                *(ETW_TEST_RESULT *)irp->AssociatedIrp.SystemBuffer = result;
                bytes = sizeof(result);
            }
        }
    }
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = bytes;
    IoCompleteRequest(irp, 0);
    return status;
}

static void NTAPI unload(PDRIVER_OBJECT driver)
{
    if (registration)
        EtwUnregister(registration);
    unregister_self_provider();
    IoDeleteSymbolicLink(&link_name);
    IoDeleteDevice(driver->DeviceObject);
}

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry_path)
{
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, L"\\Device\\MimeKernelEtwContract");
    RtlInitUnicodeString(&link_name, L"\\DosDevices\\MimeKernelEtwContract");
    NTSTATUS status = EtwRegister(&test_provider, enabled, nullptr, &registration);
    if (!NT_SUCCESS(status))
        return status;
    status = EtwRegister(&test_provider, self_unregister, nullptr, &self_registration);
    if (!NT_SUCCESS(status)) {
        EtwUnregister(registration);
        return status;
    }
    PDEVICE_OBJECT device;
    status = IoCreateDevice(driver, 0, &name, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &device);
    if (NT_SUCCESS(status)) {
        driver->DriverUnload = unload;
        driver->MajorFunction[IRP_MJ_CREATE] = dispatch;
        driver->MajorFunction[IRP_MJ_CLOSE] = dispatch;
        driver->MajorFunction[IRP_MJ_CLEANUP] = dispatch;
        driver->MajorFunction[IRP_MJ_DEVICE_CONTROL] = dispatch;
        status = IoCreateSymbolicLink(&link_name, &name);
        if (NT_SUCCESS(status)) {
            device->Flags &= ~DO_DEVICE_INITIALIZING;
            return status;
        }
        IoDeleteDevice(device);
    }
    unregister_self_provider();
    EtwUnregister(registration);
    return status;
}
