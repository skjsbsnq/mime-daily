typedef struct STATUS_MAP {
    NTSTATUS Status;
    ULONG Error;
} STATUS_MAP;

/* sorted by status for binary search. */
static const STATUS_MAP g_status_map[] = {
#include "../ntdll/statuses.inc"
};

/*
 * like windows: STATUS_PENDING is ERROR_IO_PENDING, a status with the customer bit is its own error, facility 7
 * carries a win32 error in its low word, and a status made from an hresult is looked up with those bits cleared.
 */
MIME_RTL_STATUS_API ULONG NTAPI RtlNtStatusToDosErrorNoTeb(NTSTATUS status)
{
    ULONG value = (ULONG)status;
    if (!value)
        return 0;
    if (value == 259)
        return 997;
    if (value & 0x20000000)
        return value;
    if ((value & 0xFF0000) == 0x70000 && ((value >> 24) == 0xC0 || (value >> 24) == 0x80))
        return value & 0xFFFF;
    if ((value & 0xF0000000) == 0xD0000000)
        value &= 0xCFFFFFFF;
    ULONG lo = 0, hi = RTL_NUMBER_OF(g_status_map);
    while (lo < hi) {
        ULONG mid = (lo + hi) / 2;
        if ((ULONG)g_status_map[mid].Status == value)
            return g_status_map[mid].Error;
        if ((ULONG)g_status_map[mid].Status < value)
            lo = mid + 1;
        else
            hi = mid;
    }
    /* unlisted facility 1 statuses carry a win32 error in the low word. */
    if ((value & 0xFFFF0000) == 0xC0010000)
        return value & 0xFFFF;
    return 317; /* ERROR_MR_MID_NOT_FOUND */
}
