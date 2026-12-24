/*
 * the internet security manager: maps urls to security zones through internet explorer's zone map, and reads the
 * zones' url action policies.
 */
#include "urlmon_private.h"

#define URLZONE_INVALID ((DWORD)-1)
#define URLZONE_LOCAL_MACHINE 0
#define URLZONE_INTRANET 1
#define URLZONE_TRUSTED 2
#define URLZONE_INTERNET 3
#define URLZONE_UNTRUSTED 4

#define URLPOLICY_ALLOW 0x00
#define URLPOLICY_DISALLOW 0x03
#define URLPOLICY_MASK_PERMISSIONS 0x0F

#define FEATURE_ZONE_ELEVATION 1
#define FEATURE_MIME_SNIFFING 3
#define FEATURE_WINDOW_RESTRICTIONS 4
#define URLACTION_FEATURE_MIME_SNIFFING 0x2100
#define URLACTION_FEATURE_ZONE_ELEVATION 0x2101
#define URLACTION_FEATURE_WINDOW_RESTRICTIONS 0x2102
#define PUAF_NOUI 1

#ifndef INET_E_DEFAULT_ACTION
#define INET_E_DEFAULT_ACTION ((HRESULT)0x800C0011L)
#endif
#define MAX_SIZE_SECURITY_ID 512

#define INTERNET_SETTINGS L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings"

typedef struct IInternetSecurityManager IInternetSecurityManager;
typedef struct IInternetSecurityMgrSite IInternetSecurityMgrSite;

typedef struct IInternetSecurityManagerVtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(IInternetSecurityManager *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(IInternetSecurityManager *);
    ULONG(STDMETHODCALLTYPE *Release)(IInternetSecurityManager *);
    HRESULT(STDMETHODCALLTYPE *SetSecuritySite)(IInternetSecurityManager *, IInternetSecurityMgrSite *);
    HRESULT(STDMETHODCALLTYPE *GetSecuritySite)(IInternetSecurityManager *, IInternetSecurityMgrSite **);
    HRESULT(STDMETHODCALLTYPE *MapUrlToZone)(IInternetSecurityManager *, LPCWSTR, DWORD *, DWORD);
    HRESULT(STDMETHODCALLTYPE *GetSecurityId)(IInternetSecurityManager *, LPCWSTR, BYTE *, DWORD *, DWORD_PTR);
    HRESULT(STDMETHODCALLTYPE *ProcessUrlAction)(IInternetSecurityManager *, LPCWSTR, DWORD, BYTE *, DWORD, BYTE *,
                                                 DWORD, DWORD, DWORD);
    HRESULT(STDMETHODCALLTYPE *QueryCustomPolicy)(IInternetSecurityManager *, LPCWSTR, REFGUID, BYTE **, DWORD *,
                                                  BYTE *, DWORD, DWORD);
    HRESULT(STDMETHODCALLTYPE *SetZoneMapping)(IInternetSecurityManager *, DWORD, LPCWSTR, DWORD);
    HRESULT(STDMETHODCALLTYPE *GetZoneMappings)(IInternetSecurityManager *, DWORD, IUnknown **, DWORD);
} IInternetSecurityManagerVtbl;

struct IInternetSecurityManager {
    const IInternetSecurityManagerVtbl *lpVtbl;
};

typedef struct {
    IInternetSecurityManager Interface;
    LONG volatile Refs;
    IInternetSecurityMgrSite *Site;
} SECURITY_MANAGER;

static const IID IID_IInternetSecurityManager = {
    0x79eac9ee, 0xbaf9, 0x11ce, {0x8c, 0x82, 0x00, 0xaa, 0x00, 0x4b, 0xa9, 0x0b}};

static SECURITY_MANAGER *manager_of(IInternetSecurityManager *iface)
{
    return (SECURITY_MANAGER *)iface;
}

static HRESULT STDMETHODCALLTYPE sm_QueryInterface(IInternetSecurityManager *iface, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IInternetSecurityManager)) {
        *out = iface;
        iface->lpVtbl->AddRef(iface);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE sm_AddRef(IInternetSecurityManager *iface)
{
    return (ULONG)InterlockedIncrement(&manager_of(iface)->Refs);
}

static ULONG STDMETHODCALLTYPE sm_Release(IInternetSecurityManager *iface)
{
    SECURITY_MANAGER *manager = manager_of(iface);
    LONG refs = InterlockedDecrement(&manager->Refs);
    if (!refs) {
        if (manager->Site)
            ((IUnknown *)manager->Site)->lpVtbl->Release((IUnknown *)manager->Site);
        HeapFree(GetProcessHeap(), 0, manager);
    }
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE sm_SetSecuritySite(IInternetSecurityManager *iface, IInternetSecurityMgrSite *site)
{
    SECURITY_MANAGER *manager = manager_of(iface);
    if (site)
        ((IUnknown *)site)->lpVtbl->AddRef((IUnknown *)site);
    if (manager->Site)
        ((IUnknown *)manager->Site)->lpVtbl->Release((IUnknown *)manager->Site);
    manager->Site = site;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sm_GetSecuritySite(IInternetSecurityManager *iface, IInternetSecurityMgrSite **site)
{
    if (!site)
        return E_INVALIDARG;
    *site = manager_of(iface)->Site;
    if (*site)
        ((IUnknown *)*site)->lpVtbl->AddRef((IUnknown *)*site);
    return S_OK;
}

typedef struct {
    WCHAR Scheme[32];
    WCHAR Host[256];
    BOOL File;
    BOOL Unc;
} URL_PARTS;

static BOOL is_alpha(WCHAR c)
{
    return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
}

/* a dos or unc path counts as a file url. */
static BOOL split_url(LPCWSTR url, URL_PARTS *parts)
{
    memset(parts, 0, sizeof(*parts));
    if (is_alpha(url[0]) && url[1] == L':' && (url[2] == L'\\' || url[2] == L'/' || !url[2])) {
        wcscpy(parts->Scheme, L"file");
        parts->File = TRUE;
        return TRUE;
    }
    if (url[0] == L'\\' && url[1] == L'\\') {
        wcscpy(parts->Scheme, L"file");
        parts->File = parts->Unc = TRUE;
        url += 2;
    } else {
        size_t n = 0;
        while (url[n] && url[n] != L':' && n < RTL_NUMBER_OF(parts->Scheme) - 1)
            n++;
        if (url[n] != L':' || n < 2)
            return FALSE;
        for (size_t i = 0; i < n; i++)
            parts->Scheme[i] = (WCHAR)(url[i] | 0x20);
        url += n + 1;
        parts->File = !wcscmp(parts->Scheme, L"file");
        if (url[0] != L'/' || url[1] != L'/')
            return TRUE;
        url += 2;
        if (parts->File) {
            if (url[0] == L'/' || (is_alpha(url[0]) && (url[1] == L':' || url[1] == L'|')))
                return TRUE;
            if (!_wcsnicmp(url, L"localhost/", 10))
                return TRUE;
            parts->Unc = TRUE;
        }
    }
    LPCWSTR end = url;
    while (*end && *end != L'/' && *end != L'\\' && *end != L'?' && *end != L'#')
        end++;
    LPCWSTR at = end;
    while (at > url && at[-1] != L'@')
        at--;
    LPCWSTR host = at;
    LPCWSTR colon = host;
    while (colon < end && *colon != L':')
        colon++;
    size_t length = (size_t)(colon - host);
    if (length >= RTL_NUMBER_OF(parts->Host))
        length = RTL_NUMBER_OF(parts->Host) - 1;
    for (size_t i = 0; i < length; i++)
        parts->Host[i] = host[i] >= L'A' && host[i] <= L'Z' ? (WCHAR)(host[i] | 0x20) : host[i];
    return TRUE;
}

static BOOL read_dword(HKEY root, LPCWSTR key, LPCWSTR value, DWORD *out)
{
    DWORD size = sizeof(*out);
    return !RegGetValueW(root, key, value, RRF_RT_REG_DWORD, nullptr, out, &size);
}

/* the scheme's own value first, then the "*" wildcard, user before machine. */
static BOOL mapped_zone(LPCWSTR key, LPCWSTR scheme, DWORD *zone)
{
    static const HKEY roots[] = {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE};
    for (int i = 0; i < 2; i++)
        if (read_dword(roots[i], key, scheme, zone) || read_dword(roots[i], key, L"*", zone))
            return TRUE;
    return FALSE;
}

/*
 * the zone map keys a host by its last two labels, with the labels before them as a subkey:
 * www.example.com is Domains\example.com\www.
 */
static BOOL domain_zone(const URL_PARTS *parts, DWORD *zone)
{
    LPCWSTR host = parts->Host, dot = nullptr, last = nullptr;
    for (LPCWSTR p = host; *p; p++) {
        if (*p == L'.') {
            dot = last;
            last = p;
        }
    }
    LPCWSTR domain = dot ? dot + 1 : host;
    WCHAR key[512];
    if (domain != host) {
        _snwprintf(key, RTL_NUMBER_OF(key), INTERNET_SETTINGS L"\\ZoneMap\\Domains\\%ls\\%.*ls", domain,
                   (int)(domain - host - 1), host);
        if (mapped_zone(key, parts->Scheme, zone))
            return TRUE;
    }
    _snwprintf(key, RTL_NUMBER_OF(key), INTERNET_SETTINGS L"\\ZoneMap\\Domains\\%ls", domain);
    return mapped_zone(key, parts->Scheme, zone);
}

static HRESULT url_zone(LPCWSTR url, DWORD *zone)
{
    URL_PARTS parts;
    if (!split_url(url, &parts))
        return E_INVALIDARG;
    if (parts.File) {
        *zone = parts.Unc ? URLZONE_INTRANET : URLZONE_LOCAL_MACHINE;
        return S_OK;
    }
    if (parts.Host[0] && domain_zone(&parts, zone))
        return S_OK;
    /* like windows' IntranetName default, a plain host name without dots is on the intranet. */
    *zone = parts.Host[0] && !wcschr(parts.Host, L'.') ? URLZONE_INTRANET : URLZONE_INTERNET;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sm_MapUrlToZone(IInternetSecurityManager *iface, LPCWSTR url, DWORD *zone,
                                                 DWORD flags)
{
    if (!zone)
        return E_INVALIDARG;
    *zone = URLZONE_INVALID;
    if (!url)
        return E_INVALIDARG;
    return url_zone(url, zone);
}

/* the ANSI "scheme:host" followed by the zone. */
static HRESULT STDMETHODCALLTYPE sm_GetSecurityId(IInternetSecurityManager *iface, LPCWSTR url, BYTE *id,
                                                  DWORD *size, DWORD_PTR reserved)
{
    if (!url || !id || !size)
        return E_INVALIDARG;
    URL_PARTS parts;
    DWORD zone;
    HRESULT hr = url_zone(url, &zone);
    if (FAILED(hr) || !split_url(url, &parts))
        return FAILED(hr) ? hr : E_INVALIDARG;
    WCHAR text[300];
    _snwprintf(text, RTL_NUMBER_OF(text), L"%ls:%ls", parts.Scheme, parts.Host);
    int length = WideCharToMultiByte(CP_ACP, 0, text, -1, nullptr, 0, nullptr, nullptr) - 1;
    DWORD needed = (DWORD)length + sizeof(DWORD);
    if (*size < needed) {
        *size = needed;
        return E_NOT_SUFFICIENT_BUFFER;
    }
    WideCharToMultiByte(CP_ACP, 0, text, -1, (char *)id, length, nullptr, nullptr);
    memcpy(id + length, &zone, sizeof(zone));
    *size = needed;
    return S_OK;
}

/* some actions share the value of another one. */
static DWORD policy_value_of(DWORD action)
{
    if (action == 0x1202 || action == 0x1203 || action == 0x1204 || action == 0x1401)
        return 0x1201;
    if (action == 0x1602 || action == 0x1603)
        return 0x1601;
    return action;
}

/* the group policy of the zone first, then the zone's own value, the machine before the user. */
static DWORD action_policy(DWORD zone, DWORD action)
{
    static const LPCWSTR keys[] = {
        L"Software\\Policies\\Microsoft\\Windows\\CurrentVersion\\Internet Settings\\Zones\\%lu",
        INTERNET_SETTINGS L"\\Zones\\%lu",
    };
    WCHAR key[160], value[16];
    _snwprintf(value, RTL_NUMBER_OF(value), L"%lX", policy_value_of(action));
    for (int i = 0; i < 2; i++) {
        DWORD policy;
        _snwprintf(key, RTL_NUMBER_OF(key), keys[i], zone);
        if (read_dword(HKEY_LOCAL_MACHINE, key, value, &policy) || read_dword(HKEY_CURRENT_USER, key, value, &policy))
            return policy;
    }
    return zone == URLZONE_UNTRUSTED ? URLPOLICY_DISALLOW : URLPOLICY_ALLOW;
}

static HRESULT STDMETHODCALLTYPE sm_ProcessUrlAction(IInternetSecurityManager *iface, LPCWSTR url, DWORD action,
                                                     BYTE *policy, DWORD policy_size, BYTE *context,
                                                     DWORD context_size, DWORD flags, DWORD reserved)
{
    if (!url)
        return E_INVALIDARG;
    /* a url that is not one, such as the empty name of a document made from a string, is on the internet. */
    DWORD zone;
    if (FAILED(url_zone(url, &zone)))
        zone = URLZONE_INTERNET;
    DWORD value = action_policy(zone, action);
    if (policy && policy_size >= sizeof(DWORD))
        memcpy(policy, &value, sizeof(value));
    return (value & URLPOLICY_MASK_PERMISSIONS) == URLPOLICY_ALLOW ? S_OK : S_FALSE;
}

static HRESULT STDMETHODCALLTYPE sm_QueryCustomPolicy(IInternetSecurityManager *iface, LPCWSTR url, REFGUID key,
                                                      BYTE **policy, DWORD *policy_size, BYTE *context,
                                                      DWORD context_size, DWORD reserved)
{
    return INET_E_DEFAULT_ACTION;
}

static HRESULT STDMETHODCALLTYPE sm_SetZoneMapping(IInternetSecurityManager *iface, DWORD zone, LPCWSTR pattern,
                                                   DWORD flags)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE sm_GetZoneMappings(IInternetSecurityManager *iface, DWORD zone,
                                                    IUnknown **enumerator, DWORD flags)
{
    if (enumerator)
        *enumerator = nullptr;
    return E_NOTIMPL;
}

static const IInternetSecurityManagerVtbl security_manager_vtbl = {
    sm_QueryInterface,  sm_AddRef,           sm_Release,          sm_SetSecuritySite,
    sm_GetSecuritySite, sm_MapUrlToZone,     sm_GetSecurityId,    sm_ProcessUrlAction,
    sm_QueryCustomPolicy, sm_SetZoneMapping, sm_GetZoneMappings,
};

DECLSPEC_EXPORT HRESULT WINAPI CoInternetCreateSecurityManager(IUnknown *provider, IInternetSecurityManager **out,
                                                               DWORD reserved)
{
    if (!out)
        return E_INVALIDARG;
    SECURITY_MANAGER *manager = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*manager));
    if (!manager) {
        *out = nullptr;
        return E_OUTOFMEMORY;
    }
    manager->Interface.lpVtbl = &security_manager_vtbl;
    manager->Refs = 1;
    *out = &manager->Interface;
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetIsFeatureEnabledForUrl(
  DWORD feature, DWORD flags, LPCWSTR url, IInternetSecurityManager *manager)
{
  DWORD action;
  switch (feature) {
    case FEATURE_ZONE_ELEVATION:
      action = URLACTION_FEATURE_ZONE_ELEVATION;
      break;
    case FEATURE_MIME_SNIFFING:
      action = URLACTION_FEATURE_MIME_SNIFFING;
      break;
    case FEATURE_WINDOW_RESTRICTIONS:
      action = URLACTION_FEATURE_WINDOW_RESTRICTIONS;
      break;
    default:
      return E_NOTIMPL;
  }
  if (!url) {
    return E_NOTIMPL;
  }

  BOOL own = !manager;
  if (own) {
    HRESULT hr = CoInternetCreateSecurityManager(nullptr, &manager, 0);
    if (FAILED(hr)) {
      return hr;
    }
  }
  DWORD policy = URLPOLICY_DISALLOW;
  HRESULT hr = manager->lpVtbl->ProcessUrlAction(
    manager, url, action, (BYTE *)&policy, sizeof(policy), nullptr, 0,
    PUAF_NOUI, 0);
  if (own) {
    manager->lpVtbl->Release(manager);
  }
  if (FAILED(hr)) {
    return hr;
  }
  return (policy & URLPOLICY_MASK_PERMISSIONS) == URLPOLICY_ALLOW
    ? S_FALSE : S_OK;
}

/* for IUri::GetZone, URLZONE_INVALID when the url maps to none. */
DWORD UrlZoneOf(LPCWSTR url)
{
    DWORD zone = URLZONE_INVALID;
    if (FAILED(url_zone(url, &zone)))
        zone = URLZONE_INVALID;
    return zone;
}

/* CLSID_InternetSecurityManager, the class programs create instead of calling CoInternetCreateSecurityManager. */
static const CLSID CLSID_InternetSecurityManager = {
    0x7b8a2d94, 0x0ac9, 0x11d1, {0x89, 0x6c, 0x00, 0xc0, 0x4f, 0xb6, 0xbf, 0xc4}};

static HRESULT STDMETHODCALLTYPE sf_QueryInterface(IClassFactory *iface, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IClassFactory)) {
        *out = iface;
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE sf_AddRef(IClassFactory *iface)
{
    return 2;
}

static ULONG STDMETHODCALLTYPE sf_Release(IClassFactory *iface)
{
    return 1;
}

static HRESULT STDMETHODCALLTYPE sf_CreateInstance(IClassFactory *iface, IUnknown *outer, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    IInternetSecurityManager *manager;
    HRESULT hr = CoInternetCreateSecurityManager(nullptr, &manager, 0);
    if (FAILED(hr))
        return hr;
    hr = manager->lpVtbl->QueryInterface(manager, riid, out);
    manager->lpVtbl->Release(manager);
    return hr;
}

static HRESULT STDMETHODCALLTYPE sf_LockServer(IClassFactory *iface, BOOL lock)
{
    return S_OK;
}

static const IClassFactoryVtbl security_factory_vtbl = {
    sf_QueryInterface, sf_AddRef, sf_Release, sf_CreateInstance, sf_LockServer,
};

static IClassFactory g_security_factory = {&security_factory_vtbl};

DECLSPEC_EXPORT HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!IsEqualCLSID(clsid, &CLSID_InternetSecurityManager))
        return CLASS_E_CLASSNOTAVAILABLE;
    return g_security_factory.lpVtbl->QueryInterface(&g_security_factory, riid, out);
}

DECLSPEC_EXPORT HRESULT WINAPI DllCanUnloadNow(void)
{
    return S_FALSE;
}

HRESULT UrlMapUrlToZone(LPCWSTR url, DWORD *zone)
{
  if (!url || !zone) {
    return E_INVALIDARG;
  }

  return url_zone(url, zone);
}

#define FEATURE_ENTRY_COUNT 28

static SRWLOCK g_feature_lock = SRWLOCK_INIT;
static DWORD g_feature_set_mask;
static DWORD g_feature_val_mask;
static DWORD g_feature_cached_mask;
static DWORD g_feature_reg_mask;
static volatile LONG g_feature_gen;
static volatile LONG g_lockdown_mode;

static const LPCWSTR g_feature_names[FEATURE_ENTRY_COUNT] = {
  L"FEATURE_OBJECT_CACHING",
  L"FEATURE_ZONE_ELEVATION",
  L"FEATURE_MIME_HANDLING",
  L"FEATURE_MIME_SNIFFING",
  L"FEATURE_WINDOW_RESTRICTIONS",
  L"FEATURE_WEBOC_POPUPMANAGEMENT",
  L"FEATURE_BEHAVIORS",
  L"FEATURE_DISABLE_MK_PROTOCOL",
  L"FEATURE_LOCALMACHINE_LOCKDOWN",
  L"FEATURE_SECURITYBAND",
  L"FEATURE_RESTRICT_ACTIVEXINSTALL",
  L"FEATURE_VALIDATE_NAVIGATE_URL",
  L"FEATURE_RESTRICT_FILEDOWNLOAD",
  L"FEATURE_ADDON_MANAGEMENT",
  L"FEATURE_PROTOCOL_LOCKDOWN",
  L"FEATURE_HTTP_USERNAME_PASSWORD_DISABLE",
  L"FEATURE_SAFE_BINDTOOBJECT",
  L"FEATURE_UNC_SAVEDFILECHECK",
  L"FEATURE_GET_URL_DOM_FILEPATH_UNENCODED",
  L"FEATURE_TABBED_BROWSING",
  L"FEATURE_SSLUX",
  L"FEATURE_DISABLE_NAVIGATION_SOUNDS",
  L"FEATURE_DISABLE_LEGACY_COMPRESSION",
  L"FEATURE_FORCE_ADDR_AND_STATUS",
  L"FEATURE_XMLHTTP",
  L"FEATURE_DISABLE_TELNET_PROTOCOL",
  L"FEATURE_FEEDS",
  L"FEATURE_BLOCK_INPUT_PROMPTS",
};

static const DWORD g_feature_defaults =
  (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) |
  (1u << 6) | (1u << 7) | (1u << 8) | (1u << 10) | (1u << 11) |
  (1u << 12) | (1u << 14) | (1u << 15) | (1u << 16) | (1u << 17) |
  (1u << 18) | (1u << 20) | (1u << 24) | (1u << 25);

static BOOL query_feature_registry(DWORD feature, BOOL *enabled)
{
  static const LPCWSTR bases[2] = {
    L"Software\\Policies\\Microsoft\\Internet Explorer\\Main\\FeatureControl",
    L"Software\\Microsoft\\Internet Explorer\\Main\\FeatureControl",
  };

  WCHAR mod[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, mod, MAX_PATH);
  LPCWSTR exe = mod;
  for (DWORD i = 0; i < n; i++) {
    if (mod[i] == L'\\' || mod[i] == L'/') {
      exe = mod + i + 1;
    }
  }

  LPCWSTR targets[2] = {exe, L"*"};
  WCHAR key[256];
  for (int t = 0; t < 2; t++) {
    for (int b = 0; b < 2; b++) {
      _snwprintf(
        key, RTL_NUMBER_OF(key), L"%ls\\%ls", bases[b],
        g_feature_names[feature]);
      DWORD val = 0;
      if (read_dword(HKEY_CURRENT_USER, key, targets[t], &val) ||
          read_dword(HKEY_LOCAL_MACHINE, key, targets[t], &val)) {
        *enabled = val != 0;
        return TRUE;
      }
    }
  }

  return FALSE;
}

void UrlFeatureNotifyChange(void)
{
  AcquireSRWLockExclusive(&g_feature_lock);
  g_feature_cached_mask = 0;
  g_feature_reg_mask = 0;
  InterlockedIncrement(&g_feature_gen);
  ReleaseSRWLockExclusive(&g_feature_lock);
}

HRESULT UrlFeatureControl(DWORD feature, DWORD flags, BOOL set, BOOL enable)
{
  (void)flags;
  if (feature >= FEATURE_ENTRY_COUNT) {
    return E_FAIL;
  }

  DWORD bit = 1u << feature;
  if (set) {
    AcquireSRWLockExclusive(&g_feature_lock);
    g_feature_set_mask |= bit;
    if (enable) {
      g_feature_val_mask |= bit;
    }
    else {
      g_feature_val_mask &= ~bit;
    }
    ReleaseSRWLockExclusive(&g_feature_lock);
    return S_OK;
  }

  AcquireSRWLockShared(&g_feature_lock);
  if (g_feature_set_mask & bit) {
    BOOL on = (g_feature_val_mask & bit) != 0;
    ReleaseSRWLockShared(&g_feature_lock);
    return on ? S_OK : S_FALSE;
  }

  if (g_feature_cached_mask & bit) {
    BOOL on = (g_feature_reg_mask & bit) != 0;
    ReleaseSRWLockShared(&g_feature_lock);
    return on ? S_OK : S_FALSE;
  }
  ReleaseSRWLockShared(&g_feature_lock);

  BOOL on = (g_feature_defaults & bit) != 0;
  query_feature_registry(feature, &on);

  AcquireSRWLockExclusive(&g_feature_lock);
  g_feature_cached_mask |= bit;
  if (on) {
    g_feature_reg_mask |= bit;
  }
  else {
    g_feature_reg_mask &= ~bit;
  }
  ReleaseSRWLockExclusive(&g_feature_lock);
  return on ? S_OK : S_FALSE;
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetFeatureSettingsChanged(void)
{
  UrlFeatureNotifyChange();
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetIsFeatureEnabled(
  DWORD feature, DWORD flags)
{
  return UrlFeatureControl(feature, flags, FALSE, FALSE);
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetSetFeatureEnabled(
  DWORD feature, DWORD flags, BOOL enable)
{
  return UrlFeatureControl(feature, flags, TRUE, enable);
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetIsFeatureEnabledForIUri(
  DWORD feature, DWORD flags, IUri *uri, IInternetSecurityManager *manager)
{
  if (!uri) {
    return CoInternetIsFeatureEnabled(feature, flags);
  }

  BSTR url = nullptr;
  HRESULT hr = uri->lpVtbl->GetAbsoluteUri(uri, &url);
  if (hr != S_OK || !url || !*url) {
    SysFreeString(url);
    url = nullptr;
    hr = uri->lpVtbl->GetRawUri(uri, &url);
  }

  if (FAILED(hr) || !url) {
    SysFreeString(url);
    return CoInternetIsFeatureEnabled(feature, flags);
  }

  hr = CoInternetIsFeatureEnabledForUrl(feature, flags, url, manager);
  SysFreeString(url);
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetIsFeatureZoneElevationEnabled(
  LPCWSTR from_url, LPCWSTR to_url, IInternetSecurityManager *manager,
  DWORD flags)
{
  if (!to_url) {
    return E_INVALIDARG;
  }

  if (!from_url) {
    return S_FALSE;
  }

  HRESULT enabled = CoInternetIsFeatureEnabledForUrl(
    FEATURE_ZONE_ELEVATION, flags, from_url, manager);
  if (enabled != S_OK) {
    return S_FALSE;
  }

  DWORD z_from = URLZONE_INTERNET;
  DWORD z_to = URLZONE_INTERNET;
  if (manager) {
    manager->lpVtbl->MapUrlToZone(manager, from_url, &z_from, 0);
    manager->lpVtbl->MapUrlToZone(manager, to_url, &z_to, 0);
  }
  else {
    url_zone(from_url, &z_from);
    url_zone(to_url, &z_to);
  }

  if (z_from == URLZONE_INVALID || z_to == URLZONE_INVALID) {
    return S_FALSE;
  }

  return (z_from > z_to && z_to == URLZONE_LOCAL_MACHINE) ? S_OK : S_FALSE;
}

DECLSPEC_EXPORT HRESULT WINAPI CompareSecurityIds(
  BYTE *sid1, DWORD len1, BYTE *sid2, DWORD len2, DWORD flags)
{
  (void)flags;
  if (!sid1 || !sid2) {
    return E_INVALIDARG;
  }

  if (len1 != len2) {
    return S_FALSE;
  }

  return memcmp(sid1, sid2, len1) == 0 ? S_OK : S_FALSE;
}

static const char *find_motw_prefix(const char *buf, DWORD len)
{
  static const char marker[] = "<!-- saved from url=(";
  DWORD mlen = (DWORD)(sizeof(marker) - 1);
  if (len < mlen) {
    return nullptr;
  }

  for (DWORD i = 0; i + mlen <= len; i++) {
    if (buf[i] == '<' && !_strnicmp(buf + i, marker, mlen)) {
      return buf + i + mlen;
    }
  }

  return nullptr;
}

DECLSPEC_EXPORT BOOL WINAPI FileBearsMarkOfTheWeb(
  LPCWSTR file, LPWSTR *url_out)
{
  if (url_out) {
    *url_out = nullptr;
  }

  if (!file || !*file) {
    return FALSE;
  }

  HANDLE h = CreateFileW(
    file, GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    return FALSE;
  }

  char buf[4096];
  DWORD got = 0;
  BOOL ok = ReadFile(h, buf, sizeof(buf) - 1, &got, nullptr);
  CloseHandle(h);
  if (!ok || !got) {
    return FALSE;
  }

  buf[got] = 0;
  const char *p = find_motw_prefix(buf, got);
  if (!p) {
    return FALSE;
  }

  DWORD url_len = 0;
  while (*p >= '0' && *p <= '9') {
    url_len = url_len * 10 + (DWORD)(*p - '0');
    p++;
  }

  if (*p != ')') {
    return FALSE;
  }

  p++;
  DWORD remain = (DWORD)(got - (DWORD)(p - buf));
  if (!url_len || url_len > remain) {
    return FALSE;
  }

  if (url_out) {
    int wlen = MultiByteToWideChar(CP_UTF8, 0, p, (int)url_len, nullptr, 0);
    if (wlen > 0) {
      LPWSTR out = CoTaskMemAlloc(((SIZE_T)wlen + 1) * sizeof(WCHAR));
      if (out) {
        MultiByteToWideChar(CP_UTF8, 0, p, (int)url_len, out, wlen);
        out[wlen] = 0;
        *url_out = out;
      }
    }
  }

  return TRUE;
}

DECLSPEC_EXPORT HRESULT WINAPI GetMarkOfTheWeb(
  LPCSTR url, LPCSTR file, DWORD flags, LPSTR *mark_out)
{
  (void)file;
  (void)flags;
  if (!mark_out) {
    return E_INVALIDARG;
  }

  *mark_out = nullptr;
  if (!url) {
    return E_INVALIDARG;
  }

  DWORD ulen = (DWORD)strlen(url);
  SIZE_T total = 32 + (SIZE_T)ulen + 8;
  LPSTR out = CoTaskMemAlloc(total);
  if (!out) {
    return E_OUTOFMEMORY;
  }

  wsprintfA(out, "<!-- saved from url=(%04u)%s -->\r\n", ulen, url);
  *mark_out = out;
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI GetZoneFromAlternateDataStreamEx(
  LPCWSTR path, DWORD *zone_out)
{
  if (!zone_out) {
    return E_INVALIDARG;
  }

  *zone_out = URLZONE_INVALID;
  if (!path || !*path) {
    return E_INVALIDARG;
  }

  static const WCHAR suffix[] = L":Zone.Identifier";
  DWORD plen = (DWORD)lstrlenW(path);
  DWORD need = plen + (DWORD)RTL_NUMBER_OF(suffix);
  WCHAR stack[MAX_PATH + 32];
  LPWSTR ads = need <= RTL_NUMBER_OF(stack)
    ? stack : UrlAlloc((SIZE_T)need * sizeof(WCHAR));
  if (!ads) {
    return E_OUTOFMEMORY;
  }

  memcpy(ads, path, (SIZE_T)plen * sizeof(WCHAR));
  memcpy(ads + plen, suffix, sizeof(suffix));

  HANDLE h = CreateFileW(
    ads, GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  DWORD err = GetLastError();
  if (ads != stack) {
    UrlFree(ads);
  }

  if (h == INVALID_HANDLE_VALUE) {
    return HRESULT_FROM_WIN32(err ? err : ERROR_FILE_NOT_FOUND);
  }

  char buf[512];
  DWORD got = 0;
  BOOL ok = ReadFile(h, buf, sizeof(buf) - 1, &got, nullptr);
  CloseHandle(h);
  if (!ok || !got) {
    return E_FAIL;
  }

  buf[got] = 0;
  const char *p = buf;
  while (*p) {
    if (!_strnicmp(p, "ZoneId=", 7)) {
      p += 7;
      DWORD z = 0;
      BOOL digits = FALSE;
      while (*p >= '0' && *p <= '9') {
        z = z * 10 + (DWORD)(*p - '0');
        p++;
        digits = TRUE;
      }
      if (digits) {
        *zone_out = z;
        return S_OK;
      }
      break;
    }

    while (*p && *p != '\n') {
      p++;
    }
    if (*p == '\n') {
      p++;
    }
  }

  return E_FAIL;
}

DECLSPEC_EXPORT HRESULT WINAPI GetAddSitesFileUrl(LPWSTR *url_out)
{
  if (!url_out) {
    return E_INVALIDARG;
  }

  static const WCHAR fallback[] = L"res://ieframe.dll/addsites.htm";
  LPWSTR copy = CoTaskMemAlloc(sizeof(fallback));
  if (!copy) {
    *url_out = nullptr;
    return E_OUTOFMEMORY;
  }

  memcpy(copy, fallback, sizeof(fallback));
  *url_out = copy;
  return S_OK;
}

DECLSPEC_EXPORT BOOL WINAPI IsIntranetAvailable(void)
{
  DWORD val = 1;
  if (read_dword(
        HKEY_CURRENT_USER, INTERNET_SETTINGS L"\\ZoneMap",
        L"IntranetName", &val) ||
      read_dword(
        HKEY_LOCAL_MACHINE, INTERNET_SETTINGS L"\\ZoneMap",
        L"IntranetName", &val)) {
    return val != 0;
  }

  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI ShouldShowIntranetWarningSecband(DWORD reserved)
{
  (void)reserved;
  DWORD val = 0;
  if (read_dword(
        HKEY_CURRENT_USER, INTERNET_SETTINGS L"\\ZoneMap",
        L"ShowIntranetWarning", &val)) {
    return val != 0;
  }

  return FALSE;
}

DECLSPEC_EXPORT HRESULT WINAPI ShowTrustAlertDialog(
  HWND parent, IInternetSecurityManager *manager, IUri *uri, LPCWSTR text)
{
  (void)parent;
  (void)text;
  if (!uri) {
    return E_INVALIDARG;
  }

  DWORD zone = URLZONE_INTERNET;
  BSTR url = nullptr;
  if (manager && uri->lpVtbl->GetAbsoluteUri(uri, &url) == S_OK && url) {
    manager->lpVtbl->MapUrlToZone(manager, url, &zone, 0);
  }
  else {
    uri->lpVtbl->GetZone(uri, &zone);
  }

  SysFreeString(url);
  return zone == URLZONE_UNTRUSTED ? S_FALSE : S_OK;
}

static SRWLOCK g_perm_sm_lock = SRWLOCK_INIT;
static IInternetSecurityManager *g_perm_sm;

DECLSPEC_EXPORT HRESULT WINAPI RegisterWebPlatformPermanentSecurityManager(
  IInternetSecurityManager *manager)
{
  if (!manager) {
    return E_INVALIDARG;
  }

  AcquireSRWLockExclusive(&g_perm_sm_lock);
  if (g_perm_sm) {
    ReleaseSRWLockExclusive(&g_perm_sm_lock);
    return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
  }

  manager->lpVtbl->AddRef(manager);
  g_perm_sm = manager;
  ReleaseSRWLockExclusive(&g_perm_sm_lock);
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI UnregisterWebPlatformPermanentSecurityManager(
  void)
{
  AcquireSRWLockExclusive(&g_perm_sm_lock);
  IInternetSecurityManager *old = g_perm_sm;
  g_perm_sm = nullptr;
  ReleaseSRWLockExclusive(&g_perm_sm_lock);

  if (old) {
    old->lpVtbl->Release(old);
  }

  return S_OK;
}

static const IID IID_IAuthenticate_ = {
  0x79eac9d0, 0xbaf9, 0x11ce,
  {0x8c, 0x82, 0x00, 0xaa, 0x00, 0x4b, 0xa9, 0x0b}
};

typedef struct IAuthenticateObj IAuthenticateObj;
typedef struct IAuthenticateVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(
    IAuthenticateObj *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(IAuthenticateObj *);
  ULONG(STDMETHODCALLTYPE *Release)(IAuthenticateObj *);
  HRESULT(STDMETHODCALLTYPE *Authenticate)(
    IAuthenticateObj *, HWND *, LPWSTR *, LPWSTR *);
} IAuthenticateVtbl;

struct IAuthenticateObj {
  const IAuthenticateVtbl *lpVtbl;
  LONG volatile Refs;
};

static HRESULT STDMETHODCALLTYPE auth_qi(
  IAuthenticateObj *self, REFIID riid, void **out)
{
  if (!out) {
    return E_POINTER;
  }

  if (IsEqualIID(riid, &IID_IUnknown) ||
      IsEqualIID(riid, &IID_IAuthenticate_)) {
    *out = self;
    self->lpVtbl->AddRef(self);
    return S_OK;
  }

  *out = nullptr;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE auth_addref(IAuthenticateObj *self)
{
  return (ULONG)InterlockedIncrement(&self->Refs);
}

static ULONG STDMETHODCALLTYPE auth_release(IAuthenticateObj *self)
{
  LONG refs = InterlockedDecrement(&self->Refs);
  if (!refs) {
    UrlFree(self);
  }

  return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE auth_authenticate(
  IAuthenticateObj *self, HWND *hwnd, LPWSTR *user, LPWSTR *pass)
{
  (void)self;
  if (hwnd) {
    *hwnd = nullptr;
  }
  if (user) {
    *user = nullptr;
  }
  if (pass) {
    *pass = nullptr;
  }

  return S_OK;
}

static const IAuthenticateVtbl g_auth_vtbl = {
  auth_qi, auth_addref, auth_release, auth_authenticate,
};

DECLSPEC_EXPORT HRESULT WINAPI CAuthenticateHostUI_CreateInstance(
  IUnknown *outer, REFIID riid, void **out)
{
  if (!out) {
    return E_POINTER;
  }

  *out = nullptr;
  if (outer) {
    return CLASS_E_NOAGGREGATION;
  }

  IAuthenticateObj *obj = UrlAllocZero(sizeof(*obj));
  if (!obj) {
    return E_OUTOFMEMORY;
  }

  obj->lpVtbl = &g_auth_vtbl;
  obj->Refs = 1;
  HRESULT hr = obj->lpVtbl->QueryInterface(obj, riid, out);
  obj->lpVtbl->Release(obj);
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI CORPolicyProvider(void *prov_data)
{
  if (!prov_data) {
    return E_INVALIDARG;
  }

  DWORD policy = action_policy(URLZONE_INTERNET, 0x2001);
  if ((policy & URLPOLICY_MASK_PERMISSIONS) == URLPOLICY_DISALLOW) {
    return (HRESULT)0x800B0004L;
  }

  return S_OK;
}

BOOL WINAPI UrlmonOrd101(void)
{
  return InterlockedCompareExchange(&g_lockdown_mode, 0, 0) != 0;
}

void WINAPI UrlmonOrd102(void)
{
  if (CoInternetIsFeatureEnabled(13, 2) != S_FALSE) {
    InterlockedExchange(&g_lockdown_mode, 1);
  }
}

HRESULT WINAPI UrlmonOrd103(LPCWSTR url, DWORD *zone)
{
  if (!zone) {
    return E_INVALIDARG;
  }

  *zone = URLZONE_INVALID;
  if (!url) {
    return E_INVALIDARG;
  }

  return url_zone(url, zone);
}

HRESULT WINAPI UrlmonOrd104(
  LPCWSTR url, DWORD action, BYTE *policy, DWORD size, DWORD flags,
  DWORD *reserved)
{
  (void)flags;
  (void)reserved;
  if (!url) {
    return E_INVALIDARG;
  }

  DWORD zone = URLZONE_INTERNET;
  url_zone(url, &zone);
  DWORD val = action_policy(zone, action);
  if (policy && size >= sizeof(DWORD)) {
    memcpy(policy, &val, sizeof(val));
  }

  return (val & URLPOLICY_MASK_PERMISSIONS) == URLPOLICY_ALLOW
    ? S_OK : S_FALSE;
}

HRESULT WINAPI UrlmonOrd105(LPCWSTR url, DWORD flags, DWORD *zone)
{
  (void)flags;
  return UrlmonOrd103(url, zone);
}

HRESULT WINAPI UrlmonOrd111(IUri *uri, DWORD *zone)
{
  if (!uri || !zone) {
    return E_INVALIDARG;
  }

  return uri->lpVtbl->GetZone(uri, zone);
}

HRESULT WINAPI UrlmonOrd112(
  IUri *uri, DWORD action, DWORD flags, DWORD *policy)
{
  (void)flags;
  if (!uri || !policy) {
    return E_INVALIDARG;
  }

  DWORD zone = URLZONE_INTERNET;
  if (FAILED(uri->lpVtbl->GetZone(uri, &zone)) || zone == URLZONE_INVALID) {
    zone = URLZONE_INTERNET;
  }

  *policy = action_policy(zone, action);
  return (*policy & URLPOLICY_MASK_PERMISSIONS) == URLPOLICY_ALLOW
    ? S_OK : S_FALSE;
}

HRESULT WINAPI UrlmonOrd113(LPCWSTR url, BOOL *is_intranet)
{
  if (!url || !is_intranet) {
    return E_INVALIDARG;
  }

  DWORD zone = URLZONE_INVALID;
  HRESULT hr = url_zone(url, &zone);
  *is_intranet = SUCCEEDED(hr) && zone == URLZONE_INTRANET;
  return S_OK;
}

HRESULT WINAPI UrlmonOrd115(DWORD *flags)
{
  if (!flags) {
    return E_INVALIDARG;
  }

  *flags = UrlmonOrd101() ? 1 : 0;
  return S_OK;
}

HRESULT WINAPI UrlmonOrd503(
  LPCWSTR path, DWORD flags, DWORD *zone, LPWSTR host_out, DWORD host_cap)
{
  (void)flags;
  if (host_out && host_cap) {
    host_out[0] = 0;
  }

  if (!zone || !path) {
    return E_INVALIDARG;
  }

  if (SUCCEEDED(GetZoneFromAlternateDataStreamEx(path, zone))) {
    return S_OK;
  }

  return url_zone(path, zone);
}

HRESULT WINAPI UrlmonOrd504(
  LPCWSTR url, LPCWSTR path, DWORD flags, DWORD *zone, void *r1, void *r2)
{
  (void)flags;
  (void)r1;
  (void)r2;
  if (!zone) {
    return E_INVALIDARG;
  }

  *zone = URLZONE_INVALID;
  if (path && *path &&
      SUCCEEDED(GetZoneFromAlternateDataStreamEx(path, zone))) {
    return S_OK;
  }

  if (url && *url) {
    return url_zone(url, zone);
  }

  if (path && *path) {
    return url_zone(path, zone);
  }

  return E_INVALIDARG;
}
