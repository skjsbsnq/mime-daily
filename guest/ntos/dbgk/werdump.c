#include "../ntos.h"

NTSTATUS DbgkCheckLiveKernelDumpAvailability(void)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_LEVEL;
    /* Live captures require a dump stack and a memory snapshot provider. */
    return STATUS_DEVICE_NOT_READY;
}

NTSTATUS NTAPI DbgkWerCaptureLiveKernelDump2(PCWSTR component, ULONG bug_check_code, ULONG_PTR p1, ULONG_PTR p2,
                                             ULONG_PTR p3, ULONG_PTR p4, PVOID dump_control)
{
    return DbgkCheckLiveKernelDumpAvailability();
}

/* the first form: its flags and buffers make the dump control the second takes. */
NTSTATUS NTAPI DbgkWerCaptureLiveKernelDump(PCWSTR component, ULONG bug_check_code, ULONG_PTR p1, ULONG_PTR p2,
                                            ULONG_PTR p3, ULONG_PTR p4, ULONG_PTR seventh, ULONG_PTR eighth,
                                            ULONG flags)
{
    struct {
        ULONG Version;
        ULONG Size;
        ULONG_PTR Eighth;
        ULONG_PTR Seventh;
        ULONG Flags;
        ULONG Reserved[3];
    } control = {1, 40, eighth, seventh, flags, {}};
    return DbgkWerCaptureLiveKernelDump2(component, bug_check_code, p1, p2, p3, p4, &control);
}
