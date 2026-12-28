#include "wts_private.h"
#include <mime/win32/winuser.h>

static SRWLOCK server_lock;
static CONDITION_VARIABLE server_event_cv;
static ULONG local_flush_generation;
static struct {
    USHORT Generation;
    BOOL Active;
    ULONG FlushGeneration;
} servers[128];

static ULONG server_index(HANDLE server)
{
    ULONG_PTR value = (ULONG_PTR)server;
    if ((value & ~(ULONG_PTR)0xffffff) != 0x57000000 || !(value & 0xff) || (value & 0xff) > RTL_NUMBER_OF(servers))
        return RTL_NUMBER_OF(servers);
    ULONG index = (value & 0xff) - 1;
    return servers[index].Active && servers[index].Generation == ((value >> 8) & 0xffff) ? index : RTL_NUMBER_OF(servers);
}

BOOL MimeWtsServerValid(HANDLE server)
{
    if (!server)
        return TRUE;
    AcquireSRWLockShared(&server_lock);
    BOOL valid = server_index(server) < RTL_NUMBER_OF(servers);
    ReleaseSRWLockShared(&server_lock);
    return valid;
}

DECLSPEC_EXPORT HANDLE WINAPI WTSOpenServerW(LPWSTR name)
{
    if (name) {
        while (*name == L'\\')
            name++;
    }
    WCHAR computer[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD size = RTL_NUMBER_OF(computer);
    if (name && *name && _wcsicmp(name, L".") && _wcsicmp(name, L"localhost") &&
        (!GetComputerNameW(computer, &size) || _wcsicmp(name, computer))) {
        SetLastError(ERROR_BAD_NETPATH);
        return INVALID_HANDLE_VALUE;
    }
    HANDLE result = INVALID_HANDLE_VALUE;
    AcquireSRWLockExclusive(&server_lock);
    for (ULONG i = 0; i < RTL_NUMBER_OF(servers); i++) {
        if (servers[i].Active)
            continue;
        if (!++servers[i].Generation)
            servers[i].Generation++;
        servers[i].Active = TRUE;
        result = (HANDLE)(ULONG_PTR)(0x57000000u | (ULONG)servers[i].Generation << 8 | (i + 1));
        break;
    }
    ReleaseSRWLockExclusive(&server_lock);
    if (result == INVALID_HANDLE_VALUE)
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return result;
}

DECLSPEC_EXPORT HANDLE WINAPI WTSOpenServerA(LPSTR name)
{
    if (!name)
        return WTSOpenServerW(nullptr);
    while (*name == '\\')
        name++;
    WCHAR computer[MAX_COMPUTERNAME_LENGTH + 1];
    if (!MultiByteToWideChar(CP_ACP, 0, name, -1, computer, RTL_NUMBER_OF(computer))) {
        SetLastError(ERROR_BAD_NETPATH);
        return INVALID_HANDLE_VALUE;
    }
    return WTSOpenServerW(computer);
}

DECLSPEC_EXPORT HANDLE WINAPI WTSOpenServerExA(LPSTR name)
{
    return WTSOpenServerA(name);
}

DECLSPEC_EXPORT HANDLE WINAPI WTSOpenServerExW(LPWSTR name)
{
    return WTSOpenServerW(name);
}

DECLSPEC_EXPORT void WINAPI WTSCloseServer(HANDLE server)
{
    AcquireSRWLockExclusive(&server_lock);
    ULONG index = server_index(server);
    if (index < RTL_NUMBER_OF(servers)) {
        servers[index].Active = FALSE;
        WakeAllConditionVariable(&server_event_cv);
    }
    ReleaseSRWLockExclusive(&server_lock);
}

#define WTS_EVENT_NONE 0x00000000u
#define WTS_EVENT_ALL 0x7FFFFFFFu
#define WTS_EVENT_FLUSH 0x80000000u

DECLSPEC_EXPORT BOOL WINAPI WTSWaitSystemEvent(HANDLE server, DWORD event_mask, DWORD *event_flags)
{
    if (!event_flags) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *event_flags = WTS_EVENT_NONE;
    AcquireSRWLockExclusive(&server_lock);
    ULONG index = RTL_NUMBER_OF(servers);
    ULONG *flush_gen = &local_flush_generation;
    if (server) {
        index = server_index(server);
        if (index >= RTL_NUMBER_OF(servers)) {
            ReleaseSRWLockExclusive(&server_lock);
            SetLastError(ERROR_INVALID_HANDLE);
            return FALSE;
        }
        flush_gen = &servers[index].FlushGeneration;
    }
    if (event_mask & WTS_EVENT_FLUSH) {
        (*flush_gen)++;
        WakeAllConditionVariable(&server_event_cv);
        ReleaseSRWLockExclusive(&server_lock);
        return TRUE;
    }
    if (event_mask != WTS_EVENT_ALL && (event_mask & 0xFBu) == 0) {
        ReleaseSRWLockExclusive(&server_lock);
        return TRUE;
    }
    ULONG seen_gen = *flush_gen;
    for (;;) {
        if (server && server_index(server) != index) {
            ReleaseSRWLockExclusive(&server_lock);
            SetLastError(ERROR_INVALID_HANDLE);
            return FALSE;
        }
        if (*flush_gen != seen_gen) {
            ReleaseSRWLockExclusive(&server_lock);
            *event_flags = WTS_EVENT_NONE;
            return TRUE;
        }
        SleepConditionVariableSRW(&server_event_cv, &server_lock, INFINITE, 0);
    }
}
