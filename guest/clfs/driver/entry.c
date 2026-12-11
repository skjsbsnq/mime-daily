#include <mime/ddk.h>

NTKERNELAPI NTSTATUS NTAPI ClfsDriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry);

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    return ClfsDriverEntry(driver, registry);
}
