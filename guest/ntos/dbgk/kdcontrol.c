#include "../ntos.h"

enum {
    SysDbgGetTriageDump = 0x1d,
    SysDbgGetLiveKernelDump = 0x25,
};

static NTSTATUS system_debug_control(ULONG command, KPROCESSOR_MODE mode)
{
    if ((command == SysDbgGetTriageDump || command == SysDbgGetLiveKernelDump) &&
        mode == UserMode && !SeThreadHasPrivilege(SE_DEBUG_PRIVILEGE))
        return STATUS_ACCESS_DENIED;
    if (command == SysDbgGetLiveKernelDump)
        return DbgkCheckLiveKernelDumpAvailability();
    /* The HAL log is write-only and the guest has no KD packet transport. */
    return STATUS_DEBUGGER_INACTIVE;
}

NTSTATUS NTAPI NtSystemDebugControl(ULONG command, PVOID input, ULONG input_length, PVOID output,
                                   ULONG output_length, PULONG returned)
{
    return system_debug_control(command, KeGetPreviousMode());
}

NTSTATUS NTAPI ZwSystemDebugControl(ULONG command, PVOID input, ULONG input_length, PVOID output,
                                   ULONG output_length, PULONG returned)
{
    return system_debug_control(command, KernelMode);
}
