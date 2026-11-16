/*
 * UMS is not implemented. Keep its x64 discovery surface available, but reject actual scheduling operations,
 * as Windows 11 does, with ERROR_NOT_SUPPORTED. In particular, do not manufacture contexts, events or workers.
 * Older ConCRT discovers all of these before initializing its ordinary Windows-thread scheduler.
 */
#include "kernelbase_private.h"

#if defined(__x86_64__)
static BOOL ums_unavailable(void)
{
    KbSetError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

WINBASEAPI BOOL WINAPI CreateUmsCompletionList(PVOID *list) { return ums_unavailable(); }
WINBASEAPI BOOL WINAPI CreateUmsThreadContext(PVOID *context) { return ums_unavailable(); }
WINBASEAPI BOOL WINAPI DeleteUmsCompletionList(PVOID list) { return ums_unavailable(); }
WINBASEAPI BOOL WINAPI DeleteUmsThreadContext(PVOID context) { return ums_unavailable(); }
WINBASEAPI BOOL WINAPI DequeueUmsCompletionListItems(PVOID list, DWORD timeout, PVOID *contexts)
{
    return ums_unavailable();
}
WINBASEAPI BOOL WINAPI EnterUmsSchedulingMode(PVOID startup) { return ums_unavailable(); }
WINBASEAPI BOOL WINAPI ExecuteUmsThread(PVOID context) { return ums_unavailable(); }
WINBASEAPI PVOID WINAPI GetCurrentUmsThread(void)
{
    ums_unavailable();
    return nullptr;
}
WINBASEAPI PVOID WINAPI GetNextUmsListItem(PVOID context)
{
    ums_unavailable();
    return nullptr;
}
WINBASEAPI BOOL WINAPI GetUmsCompletionListEvent(PVOID list, PHANDLE event) { return ums_unavailable(); }
WINBASEAPI BOOL WINAPI GetUmsSystemThreadInformation(HANDLE thread, PVOID information) { return ums_unavailable(); }
WINBASEAPI BOOL WINAPI QueryUmsThreadInformation(PVOID context, ULONG klass, PVOID buffer, ULONG length, PULONG returned)
{
    return ums_unavailable();
}
WINBASEAPI BOOL WINAPI SetUmsThreadInformation(PVOID context, ULONG klass, PVOID buffer, ULONG length)
{
    return ums_unavailable();
}
WINBASEAPI BOOL WINAPI UmsThreadYield(PVOID parameter) { return ums_unavailable(); }
#endif
