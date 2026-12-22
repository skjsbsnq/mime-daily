#include "windows_globalization_private.h"

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(instance);
    return TRUE;
}

static BOOL is(HSTRING class_id, const WCHAR *name)
{
    UINT32 length = 0;
    const WCHAR *text = WindowsGetStringRawBuffer(class_id, &length);
    return text && length == wcslen(name) && !memcmp(text, name, length * sizeof(WCHAR));
}

HRESULT WINAPI DllGetActivationFactory(HSTRING class_id, IActivationFactory **factory)
{
    if (!factory)
        return E_POINTER;
    *factory = nullptr;
    if (is(class_id, L"Windows.System.UserProfile.GlobalizationPreferences"))
        return PreferencesFactory(factory);
    if (is(class_id, L"Windows.Globalization.Calendar"))
        return CalendarFactory(factory);
    if (is(class_id, L"Windows.Globalization.Language"))
        return LanguageFactory(factory);
    RoOriginateError(CLASS_E_CLASSNOTAVAILABLE, class_id);
    return CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI DllCanUnloadNow(void)
{
    return S_FALSE;
}
