/*
 * win event hooks. hooks are kept by win32k so that events raised in any process reach the hooks registered for it;
 * the owner thread runs each callback when it next looks at its queue. a small local list tells user32 whether a
 * hook is installed for an event, for IsWinEventHookInstalled and the controls that skip notices nobody listens to.
 */
#include "user32_private.h"

typedef void(CALLBACK *WINEVENTPROC)(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG object, LONG child,
                                     DWORD thread, DWORD time);

#define WINEVENT_SKIPOWNTHREAD 0x1
#define WINEVENT_SKIPOWNPROCESS 0x2
#define WINEVENT_INCONTEXT 0x4
#define WINEVENT_ALL_FLAGS (WINEVENT_SKIPOWNTHREAD | WINEVENT_SKIPOWNPROCESS | WINEVENT_INCONTEXT)

typedef struct WIN_EVENT_HOOK {
    struct WIN_EVENT_HOOK *Next;
    ULONG_PTR Handle;
    DWORD Min, Max;
} WIN_EVENT_HOOK;

static SRWLOCK g_hooks_lock = SRWLOCK_INIT;
static WIN_EVENT_HOOK *g_hooks;

WINUSERAPI HWINEVENTHOOK WINAPI SetWinEventHook(DWORD min, DWORD max, HMODULE module, WINEVENTPROC proc,
                                                DWORD process, DWORD thread, DWORD flags)
{
    if (!proc) {
        SetLastError(ERROR_INVALID_FILTER_PROC);
        return nullptr;
    }
    if (min > max) {
        SetLastError(ERROR_INVALID_HOOK_FILTER);
        return nullptr;
    }
    if (flags & ~WINEVENT_ALL_FLAGS) {
        SetLastError(ERROR_INVALID_FLAGS);
        return nullptr;
    }
    if ((flags & WINEVENT_INCONTEXT) && !module) {
        SetLastError(ERROR_HOOK_NEEDS_HMOD);
        return nullptr;
    }
    HANDLE handle = NtUserSetWinEventHook(min, max, module, nullptr, (PVOID)proc, process, thread, flags);
    if (!handle)
        return nullptr;
    WIN_EVENT_HOOK *h = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*h));
    if (!h) {
        NtUserUnhookWinEvent(handle);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    h->Handle = (ULONG_PTR)handle;
    h->Min = min;
    h->Max = max;
    AcquireSRWLockExclusive(&g_hooks_lock);
    h->Next = g_hooks;
    g_hooks = h;
    ReleaseSRWLockExclusive(&g_hooks_lock);
    return (HWINEVENTHOOK)handle;
}

WINUSERAPI BOOL WINAPI UnhookWinEvent(HWINEVENTHOOK hook)
{
    if (!NtUserUnhookWinEvent((HANDLE)hook))
        return FALSE;
    WIN_EVENT_HOOK *found = nullptr;
    AcquireSRWLockExclusive(&g_hooks_lock);
    for (WIN_EVENT_HOOK **p = &g_hooks; *p; p = &(*p)->Next) {
        if ((*p)->Handle == (ULONG_PTR)hook) {
            found = *p;
            *p = found->Next;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_hooks_lock);
    if (found)
        HeapFree(GetProcessHeap(), 0, found);
    return TRUE;
}

WINUSERAPI void WINAPI NotifyWinEvent(DWORD event, HWND hwnd, LONG object, LONG child)
{
    NtUserNotifyWinEvent(event, hwnd, object, child);
}

WINUSERAPI BOOL WINAPI IsWinEventHookInstalled(DWORD event)
{
    BOOL found = FALSE;
    AcquireSRWLockShared(&g_hooks_lock);
    for (WIN_EVENT_HOOK *h = g_hooks; h && !found; h = h->Next)
        found = event >= h->Min && event <= h->Max;
    ReleaseSRWLockShared(&g_hooks_lock);
    return found;
}
