#include "windows_globalization_private.h"

/*
 * Windows.System.UserProfile.GlobalizationPreferences: what the user chose for languages, region, calendar, clock,
 * currency and the first day of the week. each list is built when it is asked for, as Windows does.
 */

#define MAX_LANGUAGES 32

static const WCHAR g_profile[] = L"Control Panel\\International\\User Profile";

/*
 * the languages of the user, in their order: the Languages value of the profile, which is what GetUserLanguages of
 * Bcp47Langs hands to Windows.Globalization. a profile without it has the display language alone.
 */
static HRESULT STDMETHODCALLTYPE get_languages(void *This, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    WCHAR text[1024] = {}, fallback[LOCALE_NAME_MAX_LENGTH] = {};
    const WCHAR *items[MAX_LANGUAGES];
    UINT32 count = 0;
    DWORD size = sizeof(text) - 2 * sizeof(WCHAR);
    if (RegGetValueW(HKEY_CURRENT_USER, g_profile, L"Languages", RRF_RT_REG_MULTI_SZ, nullptr, text, &size) ==
        ERROR_SUCCESS)
        for (const WCHAR *p = text; *p && count < MAX_LANGUAGES; p += wcslen(p) + 1)
            items[count++] = p;
    if (!count && LCIDToLocaleName(GetUserDefaultUILanguage(), fallback, LOCALE_NAME_MAX_LENGTH, 0) > 1)
        items[count++] = fallback;
    if (!count && GetUserDefaultLocaleName(fallback, LOCALE_NAME_MAX_LENGTH) > 1)
        items[count++] = fallback;
    return StringsView(items, count, out);
}

/* CalendarHelpers::StringIdFromCalendarId of Windows.Globalization: the Gregorian variants share one name. */
static const WCHAR *calendar_name(DWORD id)
{
    switch (id) {
    case 3:
        return L"JapaneseCalendar";
    case 4:
        return L"TaiwanCalendar";
    case 5:
        return L"KoreanCalendar";
    case 6:
        return L"HijriCalendar";
    case 7:
        return L"ThaiCalendar";
    case 8:
        return L"HebrewCalendar";
    case 13:
        return L"JulianCalendar";
    case 15:
        return L"ChineseLunarCalendar";
    case 22:
        return L"PersianCalendar";
    case 23:
        return L"UmAlQuraCalendar";
    default:
        return L"GregorianCalendar";
    }
}

static HRESULT STDMETHODCALLTYPE get_calendars(void *This, void **out)
{
    if (!out)
        return E_POINTER;
    DWORD id = 1;
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_ICALENDARTYPE | LOCALE_RETURN_NUMBER, (WCHAR *)&id,
                    sizeof(id) / sizeof(WCHAR));
    const WCHAR *items[] = {calendar_name(id)};
    return StringsView(items, 1, out);
}

/* a time format counts hours to 24 when it has an H outside its quoted text. */
static const WCHAR *clock_of(LCTYPE type)
{
    WCHAR format[96] = {};
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, type, format, RTL_NUMBER_OF(format));
    BOOL quoted = FALSE;
    for (const WCHAR *p = format; *p; p++) {
        if (*p == L'\'')
            quoted = !quoted;
        else if (*p == L'H' && !quoted)
            return L"24HourClock";
    }
    return L"12HourClock";
}

/* the clock of the long time format, then that of the short one when it differs. */
static HRESULT STDMETHODCALLTYPE get_clocks(void *This, void **out)
{
    if (!out)
        return E_POINTER;
    const WCHAR *items[2] = {clock_of(LOCALE_STIMEFORMAT), clock_of(LOCALE_SSHORTTIME)};
    return StringsView(items, items[0] == items[1] ? 1 : 2, out);
}

static HRESULT STDMETHODCALLTYPE get_currencies(void *This, void **out)
{
    if (!out)
        return E_POINTER;
    WCHAR code[16] = {};
    if (GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SINTLSYMBOL, code, RTL_NUMBER_OF(code)) <= 1)
        return HRESULT_FROM_WIN32(GetLastError());
    const WCHAR *items[] = {code};
    return StringsView(items, 1, out);
}

/* the two letters of the user's home location, which the Geo key names since Windows 10. */
static HRESULT STDMETHODCALLTYPE get_home_region(void *This, HSTRING *out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    WCHAR name[16] = {};
    DWORD size = sizeof(name) - sizeof(WCHAR);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\International\\Geo", L"Name", RRF_RT_REG_SZ, nullptr, name,
                     &size) != ERROR_SUCCESS ||
        !name[0])
        GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SISO3166CTRYNAME, name, RTL_NUMBER_OF(name));
    return WindowsCreateString(name, (UINT32)wcslen(name), out);
}

/* LOCALE_IFIRSTDAYOFWEEK counts from Monday, DayOfWeek from Sunday. */
static HRESULT STDMETHODCALLTYPE get_week_starts_on(void *This, INT32 *out)
{
    if (!out)
        return E_POINTER;
    DWORD first = 0;
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_IFIRSTDAYOFWEEK | LOCALE_RETURN_NUMBER, (WCHAR *)&first,
                    sizeof(first) / sizeof(WCHAR));
    if (first > 6)
        return E_UNEXPECTED;
    *out = first == 6 ? 0 : (INT32)first + 1;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE activate_instance(void *This, IInspectable **instance)
{
    if (instance)
        *instance = nullptr;
    return E_NOTIMPL;
}

static const void *const g_factory_vtbl[] = {WRT_SLOTS_INSPECTABLE, activate_instance};
static const void *const g_statics_vtbl[] = {WRT_SLOTS_INSPECTABLE, get_calendars,  get_clocks,
                                             get_currencies,        get_languages,  get_home_region,
                                             get_week_starts_on};
/* measured on windows 11: a program that is not packaged may not change the region or the languages. */
static HRESULT STDMETHODCALLTYPE try_set(void *This, void *value, BOOLEAN *out)
{
    if (!out)
        return E_POINTER;
    *out = FALSE;
    return E_ACCESSDENIED;
}

/* the preferences of another user are not served; no user at all is refused as windows refuses it. */
static HRESULT STDMETHODCALLTYPE get_for_user(void *This, IInspectable *user, IInspectable **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    return user ? E_NOTIMPL : E_INVALIDARG;
}

static const void *const g_statics2_vtbl[] = {WRT_SLOTS_INSPECTABLE, try_set, try_set};
static const void *const g_statics3_vtbl[] = {WRT_SLOTS_INSPECTABLE, get_for_user};

static void factory_destroy(WRT_OBJECT *object)
{
    HeapFree(GetProcessHeap(), 0, object);
}

/* measured on windows 11: the factory has no class name and no weak references. */
static const WRT_CLASS g_factory_class = {nullptr,
                                          4,
                                          {&IID_IActivationFactory, &IID_IGlobalizationPreferencesStatics,
                                           &IID_IGlobalizationPreferencesStatics2,
                                           &IID_IGlobalizationPreferencesStatics3},
                                          0,
                                          factory_destroy};

HRESULT PreferencesFactory(IActivationFactory **out)
{
    WRT_AGILE *f = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*f));
    if (!f)
        return E_OUTOFMEMORY;
    const void *vtables[] = {g_factory_vtbl, g_statics_vtbl, g_statics2_vtbl, g_statics3_vtbl};
    WrtAgileInit(f, &g_factory_class, vtables);
    *out = (IActivationFactory *)WrtAgileIface(f);
    return S_OK;
}
