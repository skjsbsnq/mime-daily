#include "../ntos.h"

#define MIME_RTL_STATUS_API
#include "../../rtl/status.inc"

ULONG NTAPI RtlNtStatusToDosError(NTSTATUS status)
{
    return RtlNtStatusToDosErrorNoTeb(status);
}
