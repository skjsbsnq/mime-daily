/*
 * win event hooks. hooks are kept by win32k so that events raised in any process reach the hooks registered for it;
 * the owner thread runs each callback when it next looks at its queue. providers must see remote listeners too.
 */
#include "user32_private.h"

typedef void(CALLBACK *WINEVENTPROC)(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG object, LONG child,
                                     DWORD thread, DWORD time);

#define WINEVENT_SKIPOWNTHREAD 0x1
#define WINEVENT_SKIPOWNPROCESS 0x2
#define WINEVENT_INCONTEXT 0x4
#define WINEVENT_ALL_FLAGS (WINEVENT_SKIPOWNTHREAD | WINEVENT_SKIPOWNPROCESS | WINEVENT_INCONTEXT)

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
    return (HWINEVENTHOOK)NtUserSetWinEventHook(min, max, module, nullptr, (PVOID)proc, process, thread, flags);
}

WINUSERAPI BOOL WINAPI UnhookWinEvent(HWINEVENTHOOK hook)
{
    return NtUserUnhookWinEvent((HANDLE)hook);
}

WINUSERAPI void WINAPI NotifyWinEvent(DWORD event, HWND hwnd, LONG object, LONG child)
{
    NtUserNotifyWinEvent(event, hwnd, object, child);
}

WINUSERAPI BOOL WINAPI IsWinEventHookInstalled(DWORD event)
{
    return (BOOL)NtUserCallOneParam(event, MIME_ONEPARAM_ISWINEVENTHOOKINSTALLED);
}
