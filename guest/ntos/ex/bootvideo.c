#include "../ntos.h"

/* The virtual machine has no boot scanout. The session compositor owns its displays. */
BOOLEAN NTAPI InbvCheckDisplayOwnership(void)
{
    return FALSE;
}

void NTAPI InbvEnableBootDriver(BOOLEAN enable)
{
}

NTSTATUS NTAPI InbvNotifyDisplayOwnershipChange(PVOID parameters, ULONG flags)
{
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS NTAPI InbvSetVirtualFrameBuffer(PVOID buffer, ULONG flags)
{
    return STATUS_NOT_IMPLEMENTED;
}
