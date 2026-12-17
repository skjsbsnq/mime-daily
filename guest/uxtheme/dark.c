/*
 * the dark mode entry points of uxtheme that windows exports by ordinal only.
 * apps and SDL resolve them with GetProcAddress(h, MAKEINTRESOURCEA(104)) and
 * friends; SDL formats the failed lookup as a string and crashes on the ordinal
 * when they are missing.
 */
#include "uxtheme_private.h"

/* PreferredAppMode of the Windows 11 dark mode interface. */
#define UX_APP_MODE_DEFAULT 0
#define UX_APP_MODE_ALLOW_DARK 1
#define UX_APP_MODE_FORCE_DARK 2
#define UX_APP_MODE_FORCE_LIGHT 3
#define UX_APP_MODE_MAX 4

static LONG volatile g_preferred_app_mode = UX_APP_MODE_DEFAULT;

/* the user's apps setting, as combase and the shell read it: apps use light unless it is zero. */
static BOOL apps_use_dark_mode(void)
{
    DWORD value = 1, type = 0, size = sizeof(value);
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0,
                      KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return FALSE;
    LSTATUS status = RegQueryValueExW(key, L"AppsUseLightTheme", nullptr, &type, (BYTE *)&value, &size);
    RegCloseKey(key);
    if (status != ERROR_SUCCESS || type != REG_DWORD || size != sizeof(value))
        return FALSE;
    return value == 0;
}

/* ordinal 104: refresh the cached dark mode policy after a settings change. */
void WINAPI UxRefreshImmersiveColorPolicyState(void)
{
}

/* ordinal 132: whether apps should draw themselves dark. */
BOOL WINAPI UxShouldAppsUseDarkMode(void)
{
    LONG mode = g_preferred_app_mode;
    if (mode == UX_APP_MODE_FORCE_DARK)
        return TRUE;
    if (mode == UX_APP_MODE_FORCE_LIGHT)
        return FALSE;
    return apps_use_dark_mode();
}

/* ordinal 133: let a window take dark mode variants of its frame and controls. */
BOOL WINAPI UxAllowDarkModeForWindow(HWND hwnd, BOOL allow)
{
    if (!IsWindow(hwnd)) {
        SetLastError((DWORD)E_HANDLE);
        return FALSE;
    }
    if (allow)
        SetPropW(hwnd, L"UxDarkModeAllowed", (HANDLE)(ULONG_PTR)1);
    else
        RemovePropW(hwnd, L"UxDarkModeAllowed");
    return TRUE;
}

/* ordinal 135: choose the app dark mode policy and return the previous one. */
int WINAPI UxSetPreferredAppMode(int mode)
{
    if (mode < UX_APP_MODE_DEFAULT || mode > UX_APP_MODE_MAX)
        mode = UX_APP_MODE_DEFAULT;
    return (int)InterlockedExchange(&g_preferred_app_mode, mode);
}
