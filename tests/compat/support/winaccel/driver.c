#include <mime/ddk.h>

NTKERNELAPI NTSTATUS NTAPI AccelEnumAccelerators(const GUID *, PVOID, PULONG, PULONG);

static void NTAPI unload(PDRIVER_OBJECT driver)
{
    (void)driver;
}

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    (void)registry;
    ULONG bytes = 0;
    if (AccelEnumAccelerators(nullptr, nullptr, &bytes, nullptr) != STATUS_INVALID_PARAMETER)
        return STATUS_UNSUCCESSFUL;
    const GUID unknown = {0x25835938, 0x429a, 0x4aef, {0xbe, 0xa3, 0x4f, 0xf1, 0x10, 0x9e, 0xc5, 0xa1}};
    ULONG count = 0xbeef;
    NTSTATUS status = AccelEnumAccelerators(&unknown, nullptr, &bytes, &count);
    if (status != (NTSTATUS)0xc00000c0 || bytes || count != 0xbeef)
        return STATUS_UNSUCCESSFUL;
    driver->DriverUnload = unload;
    return STATUS_SUCCESS;
}
