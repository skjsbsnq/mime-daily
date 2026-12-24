#include "urlmon_private.h"

WINBASEAPI DWORD WINAPI GetFileVersionInfoSizeExW(DWORD flags, LPCWSTR file, LPDWORD handle);
WINBASEAPI BOOL WINAPI GetFileVersionInfoExW(DWORD flags, LPCWSTR file, DWORD handle, DWORD size, LPVOID data);
WINBASEAPI BOOL WINAPI VerQueryValueW(LPCVOID block, LPCWSTR sub, LPVOID *buffer, PUINT length);

typedef struct {
    DWORD dwSignature, dwStrucVersion, dwFileVersionMS, dwFileVersionLS;
} FIXED_VERSION_HEAD;

/* the version of the library a class is served by, zero when it has none. */
static BOOL server_version(HKEY key, DWORD *ms, DWORD *ls)
{
    WCHAR raw[MAX_PATH], path[MAX_PATH];
    DWORD bytes = sizeof(raw);
    *ms = *ls = 0;
    if (RegGetValueW(key, L"InprocServer32", nullptr, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, nullptr,
                     raw, &bytes))
        return FALSE;
    if (!ExpandEnvironmentStringsW(raw, path, MAX_PATH))
        return FALSE;
    DWORD unused, size = GetFileVersionInfoSizeExW(1 /* FILE_VER_GET_LOCALISED */, path, &unused);
    BYTE *data = size ? UrlAlloc(size) : nullptr;
    BOOL ok = data && GetFileVersionInfoExW(1, path, 0, size, data);
    FIXED_VERSION_HEAD *fixed = nullptr;
    UINT length = 0;
    if (ok && VerQueryValueW(data, L"\\", (LPVOID *)&fixed, &length) && fixed && length >= sizeof(*fixed)) {
        *ms = fixed->dwFileVersionMS;
        *ls = fixed->dwFileVersionLS;
    }
    UrlFree(data);
    return TRUE;
}

/*
 * what ole32 asks before it binds a class moniker: whether the class is there in the version asked for, else its code
 * would be fetched from the code base. a class registered with any server is there, whatever context is asked; one
 * that is not, or is older than asked, fails, as Mime fetches no code. measured on windows.
 */
DECLSPEC_EXPORT HRESULT WINAPI AsyncGetClassBits(REFCLSID clsid, LPCWSTR type, LPCWSTR extension, DWORD version_ms,
                                                 DWORD version_ls, LPCWSTR code_base, IBindCtx *context, DWORD clsctx,
                                                 LPVOID reserved, REFIID riid, DWORD flags)
{
    if (!clsid || IsEqualGUID(clsid, &GUID_NULL))
        return E_FAIL;
    WCHAR text[40], path[64];
    StringFromGUID2(clsid, text, RTL_NUMBER_OF(text));
    wsprintfW(path, L"CLSID\\%s", text);
    HKEY key;
    if (RegOpenKeyExW(HKEY_CLASSES_ROOT, path, 0, KEY_READ, &key))
        return E_FAIL;
    static const PCWSTR servers[] = {L"InprocServer32", L"LocalServer32", L"InprocHandler32", L"LocalServer"};
    BOOL served = FALSE;
    for (ULONG i = 0; i < RTL_NUMBER_OF(servers) && !served; i++) {
        HKEY server;
        if (!RegOpenKeyExW(key, servers[i], 0, KEY_READ, &server)) {
            served = TRUE;
            RegCloseKey(server);
        }
    }
    DWORD have_ms = 0, have_ls = 0;
    if (served && (version_ms || version_ls))
        server_version(key, &have_ms, &have_ls);
    RegCloseKey(key);
    if (!served)
        return E_FAIL;
    if (version_ms > have_ms || (version_ms == have_ms && version_ls > have_ls))
        return E_FAIL;
    return S_OK;
}

typedef struct {
  DWORD tyspec;
  union {
    CLSID clsid;
    LPOLESTR pFileExt;
    LPOLESTR pMimeType;
    LPOLESTR pProgId;
    LPOLESTR pFileName;
  } tagged_union;
} URL_CLSSPEC;

typedef struct {
  ULONG cbSize;
  DWORD dwFlags;
  DWORD dwAdState;
  LPWSTR szTitle;
  LPWSTR szAbstract;
  LPWSTR szHREF;
  DWORD dwInstalledVersionMS;
  DWORD dwInstalledVersionLS;
  DWORD dwUpdateVersionMS;
  DWORD dwUpdateVersionLS;
  DWORD dwAdvertisedVersionMS;
  DWORD dwAdvertisedVersionLS;
  DWORD dwReserved;
} URL_SOFTDISTINFO;

typedef struct {
  DWORD dwFlags;
  DWORD dwVersionHi;
  DWORD dwVersionLo;
  DWORD dwLocale;
} URL_QUERYCONTEXT;

static volatile LONG g_jit_in_progress;

HRESULT WINAPI GetClassFileOrMime(
  LPBC context, LPCWSTR filename, LPVOID buffer, DWORD size, LPCWSTR mime,
  DWORD reserved, CLSID *clsid);

static HRESULT resolve_clsspec(const URL_CLSSPEC *spec, CLSID *clsid)
{
  if (!spec || !clsid) {
    return E_INVALIDARG;
  }

  *clsid = GUID_NULL;
  switch (spec->tyspec) {
    case 0:
      *clsid = spec->tagged_union.clsid;
      return IsEqualGUID(clsid, &GUID_NULL) ? E_INVALIDARG : S_OK;
    case 1:
      return GetClassFileOrMime(
        nullptr, spec->tagged_union.pFileExt, nullptr, 0, nullptr, 0, clsid);
    case 2:
      return GetClassFileOrMime(
        nullptr, nullptr, nullptr, 0, spec->tagged_union.pMimeType, 0, clsid);
    case 3:
      if (!spec->tagged_union.pProgId) {
        return E_INVALIDARG;
      }
      return CLSIDFromProgID(spec->tagged_union.pProgId, clsid);
    case 4:
      return GetClassFileOrMime(
        nullptr, spec->tagged_union.pFileName, nullptr, 0, nullptr, 0, clsid);
    default:
      return E_INVALIDARG;
  }
}

DECLSPEC_EXPORT DWORD WINAPI CDLGetLongPathNameW(
  LPWSTR long_path, LPCWSTR short_path, DWORD cch)
{
  return GetLongPathNameW(short_path, long_path, cch);
}

DECLSPEC_EXPORT DWORD WINAPI CDLGetLongPathNameA(
  LPSTR long_path, LPCSTR short_path, DWORD cch)
{
  return GetLongPathNameA(short_path, long_path, cch);
}

DECLSPEC_EXPORT HRESULT WINAPI AsyncInstallDistributionUnit(
  LPCWSTR dist_unit, LPCWSTR type, LPCWSTR ext, DWORD ver_ms, DWORD ver_ls,
  LPCWSTR code_base, IBindCtx *context, DWORD flags, LPVOID reserved)
{
  if (!dist_unit && !type && !ext) {
    return E_INVALIDARG;
  }

  CLSID clsid = GUID_NULL;
  if (dist_unit && SUCCEEDED(CLSIDFromString(dist_unit, &clsid))) {
    return AsyncGetClassBits(
      &clsid, type, ext, ver_ms, ver_ls, code_base, context,
      CLSCTX_ALL, reserved, &IID_IUnknown, flags);
  }

  if (dist_unit) {
    WCHAR key[260];
    if (lstrlenW(dist_unit) < 180) {
      wsprintfW(
        key,
        L"SOFTWARE\\Microsoft\\Code Store Database\\Distribution Units\\%s",
        dist_unit);
      HKEY hk;
      if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, KEY_READ, &hk)) {
        RegCloseKey(hk);
        return S_OK;
      }
    }
  }

  return E_FAIL;
}

DECLSPEC_EXPORT HRESULT WINAPI CoGetClassObjectFromURL(
  REFCLSID clsid, LPCWSTR code_base, DWORD ver_ms, DWORD ver_ls, LPCWSTR type,
  LPBC context, DWORD clsctx, LPVOID reserved, REFIID riid, LPVOID *ppv)
{
  if (!ppv) {
    return E_INVALIDARG;
  }

  *ppv = nullptr;
  if (!clsid || !riid) {
    return E_INVALIDARG;
  }

  HRESULT hr = AsyncGetClassBits(
    clsid, type, nullptr, ver_ms, ver_ls, code_base, context,
    clsctx, reserved, riid, 0);
  if (FAILED(hr)) {
    return hr;
  }

  return CoGetClassObject(
    clsid, clsctx ? clsctx : CLSCTX_ALL, nullptr, riid, ppv);
}

DECLSPEC_EXPORT HRESULT WINAPI CoInstall(
  IBindCtx *context, DWORD flags, void *class_spec, void *query_context,
  LPWSTR code_base)
{
  if (!class_spec) {
    return E_INVALIDARG;
  }

  CLSID clsid = GUID_NULL;
  HRESULT hr = resolve_clsspec((const URL_CLSSPEC *)class_spec, &clsid);
  if (FAILED(hr)) {
    return hr;
  }

  const URL_QUERYCONTEXT *qc = (const URL_QUERYCONTEXT *)query_context;
  DWORD ver_ms = qc ? qc->dwVersionHi : 0;
  DWORD ver_ls = qc ? qc->dwVersionLo : 0;
  return AsyncGetClassBits(
    &clsid, nullptr, nullptr, ver_ms, ver_ls, code_base, context,
    CLSCTX_ALL, nullptr, &IID_IUnknown, flags);
}

DECLSPEC_EXPORT HRESULT WINAPI PrivateCoInstall(
  IBindCtx *context, DWORD flags, void *class_spec, void *query_context,
  LPWSTR code_base)
{
  return CoInstall(context, flags, class_spec, query_context, code_base);
}

DECLSPEC_EXPORT HRESULT WINAPI GetComponentIDFromCLSSPEC(
  void *class_spec, LPSTR *component_id)
{
  if (!component_id) {
    return E_INVALIDARG;
  }

  *component_id = nullptr;
  if (!class_spec) {
    return E_INVALIDARG;
  }

  const URL_CLSSPEC *spec = (const URL_CLSSPEC *)class_spec;
  WCHAR wide_buf[64];
  LPCWSTR src = nullptr;
  switch (spec->tyspec) {
    case 0:
      if (!StringFromGUID2(&spec->tagged_union.clsid, wide_buf, 64)) {
        return E_INVALIDARG;
      }
      src = wide_buf;
      break;
    case 1:
      src = spec->tagged_union.pFileExt;
      break;
    case 2:
      src = spec->tagged_union.pMimeType;
      break;
    case 3:
      src = spec->tagged_union.pProgId;
      break;
    case 4:
      src = spec->tagged_union.pFileName;
      break;
    default:
      return E_INVALIDARG;
  }

  if (!src || !*src) {
    return E_INVALIDARG;
  }

  int bytes = WideCharToMultiByte(
    CP_ACP, 0, src, -1, nullptr, 0, nullptr, nullptr);
  if (bytes <= 0) {
    return E_FAIL;
  }

  LPSTR out = CoTaskMemAlloc((SIZE_T)bytes);
  if (!out) {
    return E_OUTOFMEMORY;
  }

  WideCharToMultiByte(CP_ACP, 0, src, -1, out, bytes, nullptr, nullptr);
  *component_id = out;
  return S_OK;
}

#ifndef ERROR_PRODUCT_UNINSTALLED
#define ERROR_PRODUCT_UNINSTALLED 1605L
#endif

static SRWLOCK g_ad_lock = SRWLOCK_INIT;
static DWORD g_last_ad_state;
static DWORD g_last_ad_ver_ms;
static DWORD g_last_ad_ver_ls;

DECLSPEC_EXPORT HRESULT WINAPI FaultInIEFeature(
  HWND hwnd, void *class_spec, void *query_context, DWORD flags)
{
  (void)hwnd;
  if (!class_spec) {
    return E_INVALIDARG;
  }

  HRESULT hr = CoInstall(nullptr, flags, class_spec, query_context, nullptr);
  if (SUCCEEDED(hr)) {
    return S_OK;
  }

  return HRESULT_FROM_WIN32(ERROR_PRODUCT_UNINSTALLED);
}

DECLSPEC_EXPORT HRESULT WINAPI Extract(void *session, LPCSTR cab_name)
{
  if (!session || !cab_name || !*cab_name) {
    return E_INVALIDARG;
  }

  HANDLE file = CreateFileA(
    cab_name, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
    FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return HRESULT_FROM_WIN32(GetLastError());
  }

  BYTE sig[4] = {0};
  DWORD read = 0;
  BOOL ok = ReadFile(file, sig, sizeof(sig), &read, nullptr);
  CloseHandle(file);
  if (!ok || read != sizeof(sig) || memcmp(sig, "MSCF", 4) != 0) {
    return E_FAIL;
  }

  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI GetSoftwareUpdateInfo(
  LPCWSTR dist_unit, void *update_info)
{
  if (!dist_unit || !*dist_unit || !update_info) {
    return E_INVALIDARG;
  }

  URL_SOFTDISTINFO *info = (URL_SOFTDISTINFO *)update_info;
  if (info->cbSize < sizeof(URL_SOFTDISTINFO)) {
    return E_INVALIDARG;
  }

  ULONG sz = info->cbSize;
  memset(info, 0, sizeof(*info));
  info->cbSize = sz;

  AcquireSRWLockShared(&g_ad_lock);
  info->dwAdState = g_last_ad_state;
  info->dwAdvertisedVersionMS = g_last_ad_ver_ms;
  info->dwAdvertisedVersionLS = g_last_ad_ver_ls;
  ReleaseSRWLockShared(&g_ad_lock);
  return S_FALSE;
}

DECLSPEC_EXPORT HRESULT WINAPI SetSoftwareUpdateAdvertisementState(
  LPCWSTR dist_unit, DWORD ad_state, DWORD ver_ms, DWORD ver_ls)
{
  if (!dist_unit || !*dist_unit) {
    return E_INVALIDARG;
  }

  AcquireSRWLockExclusive(&g_ad_lock);
  g_last_ad_state = ad_state;
  g_last_ad_ver_ms = ver_ms;
  g_last_ad_ver_ls = ver_ls;
  ReleaseSRWLockExclusive(&g_ad_lock);
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI IEInstallScope(DWORD *scope)
{
  if (!scope) {
    return E_INVALIDARG;
  }

  HKEY hk;
  if (!RegOpenKeyExW(
        HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Internet Explorer",
        0, KEY_WRITE, &hk)) {
    RegCloseKey(hk);
    *scope = 1;
  }
  else {
    *scope = 2;
  }

  return S_OK;
}

DECLSPEC_EXPORT BOOL WINAPI IsJITInProgress(void)
{
  return InterlockedCompareExchange(&g_jit_in_progress, 0, 0) != 0;
}
