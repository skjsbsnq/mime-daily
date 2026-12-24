#include <mime/win32/objbase.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>

#define INTERNET_SETTINGS L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings"
#define POLICY_SETTINGS L"Software\\Policies\\Microsoft\\Windows\\CurrentVersion\\Internet Settings"

#define URLZONEREG_DEFAULT 0
#define URLZONEREG_HKLM 1
#define URLZONEREG_HKCU 2

#define MAX_ZONE_PATH 260
#define MAX_ZONE_DESCRIPTION 200

typedef struct {
    ULONG cbSize;
    WCHAR szDisplayName[MAX_ZONE_PATH];
    WCHAR szDescription[MAX_ZONE_DESCRIPTION];
    WCHAR szIconPath[MAX_ZONE_PATH];
    DWORD dwTemplateMinLevel;
    DWORD dwTemplateRecommended;
    DWORD dwTemplateCurrentLevel;
    DWORD dwFlags;
} ZONEATTRIBUTES;

typedef struct IZoneManager IZoneManager;
typedef struct IZoneManagerVtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(IZoneManager *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(IZoneManager *);
    ULONG(STDMETHODCALLTYPE *Release)(IZoneManager *);
    HRESULT(STDMETHODCALLTYPE *GetZoneAttributes)(IZoneManager *, DWORD, ZONEATTRIBUTES *);
    HRESULT(STDMETHODCALLTYPE *SetZoneAttributes)(IZoneManager *, DWORD, ZONEATTRIBUTES *);
    HRESULT(STDMETHODCALLTYPE *GetZoneCustomPolicy)(IZoneManager *, DWORD, REFGUID, BYTE **, DWORD *, DWORD);
    HRESULT(STDMETHODCALLTYPE *SetZoneCustomPolicy)(IZoneManager *, DWORD, REFGUID, BYTE *, DWORD, DWORD);
    HRESULT(STDMETHODCALLTYPE *GetZoneActionPolicy)(IZoneManager *, DWORD, DWORD, BYTE *, DWORD, DWORD);
    HRESULT(STDMETHODCALLTYPE *SetZoneActionPolicy)(IZoneManager *, DWORD, DWORD, BYTE *, DWORD, DWORD);
    HRESULT(STDMETHODCALLTYPE *PromptAction)(IZoneManager *, DWORD, HWND, LPCWSTR, LPCWSTR, DWORD);
    HRESULT(STDMETHODCALLTYPE *LogAction)(IZoneManager *, DWORD, LPCWSTR, LPCWSTR, DWORD);
    HRESULT(STDMETHODCALLTYPE *CreateZoneEnumerator)(IZoneManager *, DWORD *, DWORD *, DWORD);
    HRESULT(STDMETHODCALLTYPE *GetZoneAt)(IZoneManager *, DWORD, DWORD, DWORD *);
    HRESULT(STDMETHODCALLTYPE *DestroyZoneEnumerator)(IZoneManager *, DWORD);
    HRESULT(STDMETHODCALLTYPE *CopyTemplatePoliciesToZone)(IZoneManager *, DWORD, DWORD, DWORD);
    HRESULT(STDMETHODCALLTYPE *GetZoneActionPolicyEx)(IZoneManager *, DWORD, DWORD, BYTE *, DWORD, DWORD, DWORD);
    HRESULT(STDMETHODCALLTYPE *SetZoneActionPolicyEx)(IZoneManager *, DWORD, DWORD, BYTE *, DWORD, DWORD, DWORD);
    HRESULT(STDMETHODCALLTYPE *GetZoneAttributesEx)(IZoneManager *, DWORD, ZONEATTRIBUTES *, DWORD);
    HRESULT(STDMETHODCALLTYPE *GetZoneSecurityState)(IZoneManager *, DWORD, BOOL, DWORD *, BOOL *);
    HRESULT(STDMETHODCALLTYPE *GetIESecurityState)(IZoneManager *, BOOL, DWORD *, BOOL *, BOOL);
    HRESULT(STDMETHODCALLTYPE *FixUnsecureSettings)(IZoneManager *);
} IZoneManagerVtbl;

struct IZoneManager {
    const IZoneManagerVtbl *lpVtbl;
};

#define ZONE_ENUMERATORS 16
#define ZONES_MAX 64

typedef struct {
    IZoneManager Interface;
    LONG volatile Refs;
    SRWLOCK Lock;
    /* the zones each enumerator saw, a slot per enumerator, which its cookie names. */
    DWORD *Enumerators[ZONE_ENUMERATORS];
    DWORD Counts[ZONE_ENUMERATORS];
} ZONE_MANAGER;

static const IID IID_IInternetZoneManager = {0x79eac9ef, 0xbaf9, 0x11ce, {0x8c, 0x82, 0x00, 0xaa, 0x00, 0x4b, 0xa9, 0x0b}};
static const IID IID_IInternetZoneManagerEx = {0xa4c23339, 0x8e06, 0x431e, {0x9b, 0xf4, 0x7e, 0x71, 0x1c, 0x08, 0x56, 0x48}};
static const IID IID_IInternetZoneManagerEx2 = {
    0xedc17559, 0xdd5d, 0x4846, {0x8e, 0xef, 0x8b, 0xec, 0xba, 0x5a, 0x4a, 0xbf}};

static ZONE_MANAGER *zm_of(IZoneManager *iface)
{
    return (ZONE_MANAGER *)iface;
}

static HRESULT STDMETHODCALLTYPE zm_QueryInterface(IZoneManager *iface, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IInternetZoneManager) ||
        IsEqualIID(riid, &IID_IInternetZoneManagerEx) || IsEqualIID(riid, &IID_IInternetZoneManagerEx2)) {
        *out = iface;
        iface->lpVtbl->AddRef(iface);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE zm_AddRef(IZoneManager *iface)
{
    return (ULONG)InterlockedIncrement(&zm_of(iface)->Refs);
}

static ULONG STDMETHODCALLTYPE zm_Release(IZoneManager *iface)
{
    ZONE_MANAGER *zm = zm_of(iface);
    LONG refs = InterlockedDecrement(&zm->Refs);
    if (!refs) {
        for (int i = 0; i < ZONE_ENUMERATORS; i++)
            HeapFree(GetProcessHeap(), 0, zm->Enumerators[i]);
        HeapFree(GetProcessHeap(), 0, zm);
    }
    return (ULONG)refs;
}

/* the zones the registry has, in their order of number. */
static DWORD list_zones(DWORD *zones, DWORD max)
{
    DWORD count = 0;
    HKEY key;
    for (int r = 0; r < 2 && count < max; r++) {
        if (RegOpenKeyExW(r ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER, INTERNET_SETTINGS L"\\Zones", 0, KEY_READ, &key))
            continue;
        WCHAR name[16];
        for (DWORD i = 0; count < max; i++) {
            DWORD length = RTL_NUMBER_OF(name);
            if (RegEnumKeyExW(key, i, name, &length, nullptr, nullptr, nullptr, nullptr))
                break;
            DWORD zone = 0;
            const WCHAR *c = name;
            for (; *c >= L'0' && *c <= L'9'; c++)
                zone = zone * 10 + (DWORD)(*c - L'0');
            if (*c || c == name)
                continue;
            BOOL duplicate = FALSE;
            for (DWORD j = 0; j < count; j++)
                if (zones[j] == zone)
                    duplicate = TRUE;
            if (duplicate)
                continue;
            DWORD at = count++;
            while (at && zones[at - 1] > zone) {
                zones[at] = zones[at - 1];
                at--;
            }
            zones[at] = zone;
        }
        RegCloseKey(key);
    }
    return count;
}

static BOOL zone_known(DWORD zone)
{
    DWORD zones[ZONES_MAX];
    DWORD count = list_zones(zones, ZONES_MAX);
    for (DWORD i = 0; i < count; i++)
        if (zones[i] == zone)
            return TRUE;
    return FALSE;
}

/* the roots a value of a zone is read from, the user's before the machine's, or the one the caller names. */
static int roots_of(DWORD reg, HKEY *roots)
{
    if (reg == URLZONEREG_HKLM) {
        roots[0] = HKEY_LOCAL_MACHINE;
        return 1;
    }
    if (reg == URLZONEREG_HKCU) {
        roots[0] = HKEY_CURRENT_USER;
        return 1;
    }
    roots[0] = HKEY_CURRENT_USER;
    roots[1] = HKEY_LOCAL_MACHINE;
    return 2;
}

static LONG read_zone_value(DWORD zone, LPCWSTR value, DWORD type, void *data, DWORD *size, DWORD reg)
{
    WCHAR key[160];
    LONG error = ERROR_FILE_NOT_FOUND;
    /* a policy of the zone wins over the zone's own values. */
    if (reg == URLZONEREG_DEFAULT) {
        static const HKEY policy_roots[] = {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER};
        _snwprintf(key, RTL_NUMBER_OF(key), POLICY_SETTINGS L"\\Zones\\%lu", zone);
        for (int i = 0; i < 2; i++) {
            DWORD room = *size;
            if (!(error = RegGetValueW(policy_roots[i], key, value, type, nullptr, data, &room))) {
                *size = room;
                return error;
            }
        }
    }
    HKEY roots[2];
    int count = roots_of(reg, roots);
    _snwprintf(key, RTL_NUMBER_OF(key), INTERNET_SETTINGS L"\\Zones\\%lu", zone);
    for (int i = 0; i < count; i++) {
        DWORD room = *size;
        if (!(error = RegGetValueW(roots[i], key, value, type, nullptr, data, &room))) {
            *size = room;
            return error;
        }
    }
    return error;
}

static LONG write_zone_value(DWORD zone, LPCWSTR value, DWORD type, const void *data, DWORD size, DWORD reg)
{
    WCHAR key[160];
    _snwprintf(key, RTL_NUMBER_OF(key), INTERNET_SETTINGS L"\\Zones\\%lu", zone);
    return RegSetKeyValueW(reg == URLZONEREG_HKLM ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER, key, value, type, data, size);
}

static void read_text(DWORD zone, LPCWSTR value, WCHAR *out, DWORD chars)
{
    DWORD size = chars * sizeof(WCHAR);
    out[0] = 0;
    if (read_zone_value(zone, value, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, out, &size, URLZONEREG_DEFAULT))
        out[0] = 0;
}

static DWORD read_number(DWORD zone, LPCWSTR value)
{
    DWORD number = 0, size = sizeof(number);
    if (read_zone_value(zone, value, RRF_RT_REG_DWORD, &number, &size, URLZONEREG_DEFAULT))
        number = 0;
    return number;
}

extern IMAGE_DOS_HEADER __ImageBase;

/* FEATURE_READ_ZONE_STRINGS_FROM_REGISTRY for this program or for all, off unless a feature key turns it on. */
static BOOL zone_strings_from_registry(void)
{
    static const WCHAR feature[] = L"FEATURE_READ_ZONE_STRINGS_FROM_REGISTRY";
    static const WCHAR *const keys[] = {L"Software\\Policies\\Microsoft\\Internet Explorer\\Main\\FeatureControl",
                                        L"Software\\Microsoft\\Internet Explorer\\Main\\FeatureControl"};
    WCHAR path[MAX_PATH], key[160];
    DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    const WCHAR *exe = path;
    for (DWORD i = 0; i < length; i++)
        if (path[i] == L'\\')
            exe = path + i + 1;
    const WCHAR *names[2] = {exe, L"*"};
    for (int n = 0; n < 2; n++)
        for (int k = 0; k < 2; k++)
            for (int root = 0; root < 2; root++) {
                DWORD value = 0, size = sizeof(value);
                _snwprintf(key, RTL_NUMBER_OF(key), L"%s\\%s", keys[k], feature);
                if (!RegGetValueW(root ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER, key, names[n], RRF_RT_REG_DWORD,
                                  nullptr, &value, &size))
                    return value != 0;
            }
    return FALSE;
}

/* measured on windows 11: a zone that is not one gives E_POINTER. */
static HRESULT STDMETHODCALLTYPE zm_GetZoneAttributesEx(IZoneManager *iface, DWORD zone, ZONEATTRIBUTES *za,
                                                        DWORD flags)
{
    if (!za)
        return E_INVALIDARG;
    if (!zone_known(zone))
        return E_POINTER;
    /* ReadZoneAttributes of genuine takes the names of the five zones from its resources, the registry otherwise. */
    HINSTANCE self = (HINSTANCE)&__ImageBase;
    if (zone_strings_from_registry() || zone > 4 ||
        !LoadStringW(self, 4126 + zone, za->szDisplayName, MAX_ZONE_PATH) ||
        !LoadStringW(self, 4131 + zone, za->szDescription, MAX_ZONE_DESCRIPTION)) {
        read_text(zone, L"DisplayName", za->szDisplayName, MAX_ZONE_PATH);
        read_text(zone, L"Description", za->szDescription, MAX_ZONE_DESCRIPTION);
    }
    read_text(zone, L"Icon", za->szIconPath, MAX_ZONE_PATH);
    za->dwTemplateMinLevel = read_number(zone, L"MinLevel");
    za->dwTemplateRecommended = read_number(zone, L"RecommendedLevel");
    za->dwTemplateCurrentLevel = read_number(zone, L"CurrentLevel");
    za->dwFlags = read_number(zone, L"Flags");
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE zm_GetZoneAttributes(IZoneManager *iface, DWORD zone, ZONEATTRIBUTES *za)
{
    return zm_GetZoneAttributesEx(iface, zone, za, 0);
}

static HRESULT STDMETHODCALLTYPE zm_SetZoneAttributes(IZoneManager *iface, DWORD zone, ZONEATTRIBUTES *za)
{
    if (!za)
        return E_INVALIDARG;
    if (!zone_known(zone))
        return E_POINTER;
    static const LPCWSTR names[3] = {L"DisplayName", L"Description", L"Icon"};
    const WCHAR *texts[3] = {za->szDisplayName, za->szDescription, za->szIconPath};
    for (int i = 0; i < 3; i++)
        write_zone_value(zone, names[i], REG_SZ, texts[i], (DWORD)(wcslen(texts[i]) + 1) * sizeof(WCHAR),
                         URLZONEREG_HKCU);
    static const LPCWSTR levels[4] = {L"MinLevel", L"RecommendedLevel", L"CurrentLevel", L"Flags"};
    DWORD values[4] = {za->dwTemplateMinLevel, za->dwTemplateRecommended, za->dwTemplateCurrentLevel, za->dwFlags};
    for (int i = 0; i < 4; i++)
        write_zone_value(zone, levels[i], REG_DWORD, &values[i], sizeof(DWORD), URLZONEREG_HKCU);
    return S_OK;
}

static void guid_text(REFGUID guid, WCHAR *out)
{
    StringFromGUID2(guid, out, 40);
}

static HRESULT STDMETHODCALLTYPE zm_GetZoneCustomPolicy(IZoneManager *iface, DWORD zone, REFGUID key, BYTE **policy,
                                                        DWORD *size, DWORD reg)
{
    if (!policy || !size)
        return E_INVALIDARG;
    *policy = nullptr;
    *size = 0;
    if (!zone_known(zone))
        return E_INVALIDARG;
    WCHAR name[40];
    guid_text(key, name);
    DWORD needed = 0;
    LONG error = read_zone_value(zone, name, RRF_RT_REG_BINARY, nullptr, &needed, reg);
    if (error)
        return HRESULT_FROM_WIN32(error);
    BYTE *data = CoTaskMemAlloc(needed);
    if (!data)
        return E_OUTOFMEMORY;
    error = read_zone_value(zone, name, RRF_RT_REG_BINARY, data, &needed, reg);
    if (error) {
        CoTaskMemFree(data);
        return HRESULT_FROM_WIN32(error);
    }
    *policy = data;
    *size = needed;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE zm_SetZoneCustomPolicy(IZoneManager *iface, DWORD zone, REFGUID key, BYTE *policy,
                                                        DWORD size, DWORD reg)
{
    if (!policy || !zone_known(zone))
        return E_INVALIDARG;
    WCHAR name[40];
    guid_text(key, name);
    LONG error = write_zone_value(zone, name, REG_BINARY, policy, size, reg);
    return error ? HRESULT_FROM_WIN32(error) : S_OK;
}

/* measured on windows 11: a zone that is not one and a buffer under a dword are E_INVALIDARG, an action none sets E_FAIL. */
static HRESULT STDMETHODCALLTYPE zm_GetZoneActionPolicyEx(IZoneManager *iface, DWORD zone, DWORD action, BYTE *policy,
                                                          DWORD size, DWORD reg, DWORD flags)
{
    if (!policy || size < sizeof(DWORD) || !zone_known(zone))
        return E_INVALIDARG;
    WCHAR name[16];
    _snwprintf(name, RTL_NUMBER_OF(name), L"%lX", action);
    DWORD value = 0, room = sizeof(value);
    if (read_zone_value(zone, name, RRF_RT_REG_DWORD, &value, &room, reg))
        return E_FAIL;
    memcpy(policy, &value, sizeof(value));
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE zm_GetZoneActionPolicy(IZoneManager *iface, DWORD zone, DWORD action, BYTE *policy,
                                                        DWORD size, DWORD reg)
{
    return zm_GetZoneActionPolicyEx(iface, zone, action, policy, size, reg, 0);
}

static HRESULT STDMETHODCALLTYPE zm_SetZoneActionPolicyEx(IZoneManager *iface, DWORD zone, DWORD action, BYTE *policy,
                                                          DWORD size, DWORD reg, DWORD flags)
{
    if (!policy || size < sizeof(DWORD) || !zone_known(zone))
        return E_INVALIDARG;
    WCHAR name[16];
    _snwprintf(name, RTL_NUMBER_OF(name), L"%lX", action);
    LONG error = write_zone_value(zone, name, REG_DWORD, policy, sizeof(DWORD), reg);
    return error ? HRESULT_FROM_WIN32(error) : S_OK;
}

static HRESULT STDMETHODCALLTYPE zm_SetZoneActionPolicy(IZoneManager *iface, DWORD zone, DWORD action, BYTE *policy,
                                                        DWORD size, DWORD reg)
{
    return zm_SetZoneActionPolicyEx(iface, zone, action, policy, size, reg, 0);
}

static HRESULT STDMETHODCALLTYPE zm_PromptAction(IZoneManager *iface, DWORD action, HWND parent, LPCWSTR url,
                                                 LPCWSTR text, DWORD flags)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE zm_LogAction(IZoneManager *iface, DWORD action, LPCWSTR url, LPCWSTR text,
                                              DWORD flags)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE zm_CreateZoneEnumerator(IZoneManager *iface, DWORD *cookie, DWORD *count,
                                                         DWORD flags)
{
    if (!cookie || !count || flags)
        return E_INVALIDARG;
    ZONE_MANAGER *zm = zm_of(iface);
    DWORD *zones = HeapAlloc(GetProcessHeap(), 0, ZONES_MAX * sizeof(DWORD));
    if (!zones)
        return E_OUTOFMEMORY;
    DWORD n = list_zones(zones, ZONES_MAX);
    AcquireSRWLockExclusive(&zm->Lock);
    int slot = -1;
    for (int i = 0; i < ZONE_ENUMERATORS && slot < 0; i++)
        if (!zm->Enumerators[i])
            slot = i;
    if (slot >= 0) {
        zm->Enumerators[slot] = zones;
        zm->Counts[slot] = n;
    }
    ReleaseSRWLockExclusive(&zm->Lock);
    if (slot < 0) {
        HeapFree(GetProcessHeap(), 0, zones);
        return E_OUTOFMEMORY;
    }
    *cookie = (DWORD)slot;
    *count = n;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE zm_GetZoneAt(IZoneManager *iface, DWORD cookie, DWORD index, DWORD *zone)
{
    ZONE_MANAGER *zm = zm_of(iface);
    if (!zone)
        return E_INVALIDARG;
    HRESULT hr = E_INVALIDARG;
    AcquireSRWLockShared(&zm->Lock);
    if (cookie < ZONE_ENUMERATORS && zm->Enumerators[cookie] && index < zm->Counts[cookie]) {
        *zone = zm->Enumerators[cookie][index];
        hr = S_OK;
    }
    ReleaseSRWLockShared(&zm->Lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE zm_DestroyZoneEnumerator(IZoneManager *iface, DWORD cookie)
{
    ZONE_MANAGER *zm = zm_of(iface);
    DWORD *zones = nullptr;
    AcquireSRWLockExclusive(&zm->Lock);
    if (cookie < ZONE_ENUMERATORS) {
        zones = zm->Enumerators[cookie];
        zm->Enumerators[cookie] = nullptr;
    }
    ReleaseSRWLockExclusive(&zm->Lock);
    if (!zones)
        return E_INVALIDARG;
    HeapFree(GetProcessHeap(), 0, zones);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE zm_CopyTemplatePoliciesToZone(IZoneManager *iface, DWORD level, DWORD zone,
                                                               DWORD reserved)
{
    return E_NOTIMPL;
}

/* the zone is as secure as its current level asks when that is not below the recommended one. */
static HRESULT STDMETHODCALLTYPE zm_GetZoneSecurityState(IZoneManager *iface, DWORD zone, BOOL respect_policy,
                                                         DWORD *state, BOOL *policy_set)
{
    if (!state || !policy_set || !zone_known(zone))
        return E_INVALIDARG;
    *state = read_number(zone, L"CurrentLevel") < read_number(zone, L"RecommendedLevel") ? 2 : 0;
    *policy_set = FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE zm_GetIESecurityState(IZoneManager *iface, BOOL respect_policy, DWORD *state,
                                                       BOOL *policy_set, BOOL no_cache)
{
    if (!state || !policy_set)
        return E_INVALIDARG;
    *state = 0;
    *policy_set = FALSE;
    DWORD zones[ZONES_MAX];
    DWORD count = list_zones(zones, ZONES_MAX);
    for (DWORD i = 0; i < count; i++) {
        DWORD zone_state = 0;
        BOOL set = FALSE;
        zm_GetZoneSecurityState(iface, zones[i], respect_policy, &zone_state, &set);
        if (zone_state > *state)
            *state = zone_state;
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE zm_FixUnsecureSettings(IZoneManager *iface)
{
    return E_NOTIMPL;
}

static const IZoneManagerVtbl zone_manager_vtbl = {
    zm_QueryInterface,        zm_AddRef,
    zm_Release,               zm_GetZoneAttributes,
    zm_SetZoneAttributes,     zm_GetZoneCustomPolicy,
    zm_SetZoneCustomPolicy,   zm_GetZoneActionPolicy,
    zm_SetZoneActionPolicy,   zm_PromptAction,
    zm_LogAction,             zm_CreateZoneEnumerator,
    zm_GetZoneAt,             zm_DestroyZoneEnumerator,
    zm_CopyTemplatePoliciesToZone, zm_GetZoneActionPolicyEx,
    zm_SetZoneActionPolicyEx, zm_GetZoneAttributesEx,
    zm_GetZoneSecurityState,  zm_GetIESecurityState,
    zm_FixUnsecureSettings,
};

DECLSPEC_EXPORT HRESULT WINAPI CoInternetCreateZoneManager(IUnknown *provider, IZoneManager **out, DWORD reserved)
{
    if (!out)
        return E_INVALIDARG;
    ZONE_MANAGER *zm = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*zm));
    if (!zm) {
        *out = nullptr;
        return E_OUTOFMEMORY;
    }
    zm->Interface.lpVtbl = &zone_manager_vtbl;
    zm->Refs = 1;
    InitializeSRWLock(&zm->Lock);
    *out = &zm->Interface;
    return S_OK;
}

void UrlFeatureNotifyChange(void);

static volatile LONG g_zones_generation;

DECLSPEC_EXPORT HRESULT WINAPI ZonesReInit(DWORD reserved)
{
  (void)reserved;
  InterlockedIncrement(&g_zones_generation);
  UrlFeatureNotifyChange();
  return S_OK;
}
