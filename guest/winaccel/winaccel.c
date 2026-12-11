/* WinAccel's discovery API uses the enabled kernel PnP interfaces. */
#include <mime/ddk.h>
#include "rtl.h"

NTKERNELAPI NTSTATUS NTAPI IoGetDeviceInterfaces(const GUID *klass, PDEVICE_OBJECT endpoint, ULONG flags, PWSTR *list);

NTSTATUS NTAPI AccelEnumAccelerators(const GUID *klass, PVOID buffer, PULONG size, PULONG count)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_REQUEST;
    if (!klass || !size)
        return STATUS_INVALID_PARAMETER;

    PWSTR interfaces = nullptr;
    NTSTATUS status = IoGetDeviceInterfaces(klass, nullptr, 0, &interfaces);
    if (!NT_SUCCESS(status))
        return status;
    if (!interfaces || !*interfaces) {
        status = (NTSTATUS)0xc00000c0; /* STATUS_DEVICE_DOES_NOT_EXIST */
    } else {
        SIZE_T chars = 1;
        ULONG names = 0;
        for (PCWSTR name = interfaces; *name;) {
            SIZE_T length = wcslen(name) + 1;
            if (length > (SIZE_T)(~0u / sizeof(WCHAR)) - chars) {
                status = STATUS_INTEGER_OVERFLOW;
                break;
            }
            chars += length;
            names++;
            name += length;
        }
        if (NT_SUCCESS(status)) {
            ULONG bytes = (ULONG)(chars * sizeof(WCHAR));
            if (*size < bytes) {
                *size = bytes;
                status = STATUS_BUFFER_TOO_SMALL;
            } else if (!buffer) {
                status = STATUS_INVALID_PARAMETER;
            } else {
                memcpy(buffer, interfaces, bytes);
                *size = bytes;
                if (count)
                    *count = names;
            }
        }
    }
    if (interfaces)
        ExFreePool(interfaces);
    return status;
}

NTSTATUS NTAPI DllInitialize(PUNICODE_STRING registry) { return STATUS_SUCCESS; }
NTSTATUS NTAPI DllUnload(void) { return STATUS_SUCCESS; }
NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry) { return STATUS_SUCCESS; }
