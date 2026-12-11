#include <mime/ddk.h>
#include <mime/ntrtl.h>

/* The kernel's imported entry uses SymCrypt's 103.12 module ABI. Incompatible
 * clients are fatal under that ABI; the routine has no status return. */
void SymCryptModuleInit(ULONG api, ULONG minor)
{
    if (api != 103 || minor > 12)
        KeBugCheckEx(0x171, 0x76657273, 0, 0, 0);
    static LONG initialized;
    if (__atomic_load_n(&initialized, __ATOMIC_ACQUIRE))
        return;
    RTL_OSVERSIONINFOEXW version = {.dwOSVersionInfoSize = sizeof(version)};
    if (!NT_SUCCESS(RtlGetVersion(&version)) || version.dwMajorVersion < 6 ||
        (version.dwMajorVersion == 6 && version.dwMinorVersion < 3))
        KeBugCheckEx(0x171, 0x6e736f76, 0, 0, 0);
    __atomic_store_n(&initialized, 1, __ATOMIC_RELEASE);
}

NTSTATUS NTAPI DllInitialize(PUNICODE_STRING registry)
{
    SymCryptModuleInit(103, 12);
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI DllUnload(void)
{
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    return STATUS_NOT_SUPPORTED;
}
