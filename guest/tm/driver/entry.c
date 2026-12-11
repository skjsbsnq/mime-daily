#include <mime/ddk.h>

NTKERNELAPI NTSTATUS NTAPI TmDriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry);

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    return TmDriverEntry(driver, registry);
}
