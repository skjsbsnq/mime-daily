/* Host-backed devices have no Windows PnP driver installation provider.
 * Reject updates explicitly; never claim to install or request a reboot. */
#include <mime/win32/winbase.h>
DECLSPEC_EXPORT BOOL WINAPI UpdateDriverForPlugAndPlayDevicesW(HWND parent, LPCWSTR hardware,
    LPCWSTR inf, DWORD flags, PBOOL reboot)
{
    SetLastError((flags & ~7u) ? ERROR_INVALID_FLAGS : (!hardware || !inf) ? ERROR_INVALID_PARAMETER : ERROR_NOT_SUPPORTED);
    return FALSE;
}
DECLSPEC_EXPORT BOOL WINAPI UpdateDriverForPlugAndPlayDevicesA(HWND parent, LPCSTR hardware,
    LPCSTR inf, DWORD flags, PBOOL reboot)
{
    SetLastError((flags & ~7u) ? ERROR_INVALID_FLAGS : (!hardware || !inf) ? ERROR_INVALID_PARAMETER : ERROR_NOT_SUPPORTED);
    return FALSE;
}
BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved)
{
    return TRUE;
}
