/*
 * the session of the process, made by CoInternetGetSession, the check for monikers that bind asynchronously, and
 * navigation to an address. the session keeps the options of urlmon and takes no protocol handlers or filters, since
 * binding goes to the protocols of wininet only. navigation is done by the shell, which opens the address in its
 * default program.
 */
#include "urlmon_private.h"

HRESULT WINAPI UrlMkGetSessionOption(DWORD option, LPVOID buffer, DWORD length, DWORD *length_out, DWORD reserved);
HRESULT WINAPI UrlMkSetSessionOption(DWORD option, LPVOID buffer, DWORD length, DWORD reserved);

/* ------------------------------------------------------------------ the session */

typedef struct IInternetSessionVtbl IInternetSessionVtbl;
typedef struct IInternetSession {
    const IInternetSessionVtbl *lpVtbl;
} IInternetSession;

struct IInternetSessionVtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(IInternetSession *This, REFIID iid, void **object);
    ULONG(STDMETHODCALLTYPE *AddRef)(IInternetSession *This);
    ULONG(STDMETHODCALLTYPE *Release)(IInternetSession *This);
    HRESULT(STDMETHODCALLTYPE *RegisterNameSpace)(IInternetSession *This, IClassFactory *factory, REFCLSID clsid,
                                                  LPCWSTR protocol, ULONG count, const LPCWSTR *patterns,
                                                  DWORD reserved);
    HRESULT(STDMETHODCALLTYPE *UnregisterNameSpace)(IInternetSession *This, IClassFactory *factory, LPCWSTR protocol);
    HRESULT(STDMETHODCALLTYPE *RegisterMimeFilter)(IInternetSession *This, IClassFactory *factory, REFCLSID clsid,
                                                   LPCWSTR mime);
    HRESULT(STDMETHODCALLTYPE *UnregisterMimeFilter)(IInternetSession *This, IClassFactory *factory, LPCWSTR mime);
    HRESULT(STDMETHODCALLTYPE *CreateBinding)(IInternetSession *This, IBindCtx *context, LPCWSTR url, IUnknown *outer,
                                              IUnknown **unknown, void **protocol, DWORD options);
    HRESULT(STDMETHODCALLTYPE *SetSessionOption)(IInternetSession *This, DWORD option, LPVOID buffer, DWORD length,
                                                 DWORD reserved);
    HRESULT(STDMETHODCALLTYPE *GetSessionOption)(IInternetSession *This, DWORD option, LPVOID buffer, DWORD *length,
                                                 DWORD reserved);
};

MIME_DEFINE_GUID(IID_IInternetSession_, 0x79eac9e7, 0xbaf9, 0x11ce, 0x8c, 0x82, 0x00, 0xaa, 0x00, 0x4b, 0xa9, 0x0b);

static HRESULT STDMETHODCALLTYPE session_query(IInternetSession *self, REFIID iid, void **object)
{
    if (!object)
        return E_POINTER;
    if (!memcmp(iid, &IID_IUnknown, sizeof(GUID)) || !memcmp(iid, &IID_IInternetSession_, sizeof(GUID))) {
        *object = self;
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

/* one session lives as long as the process does. */
static ULONG STDMETHODCALLTYPE session_addref(IInternetSession *self)
{
    return 2;
}

static ULONG STDMETHODCALLTYPE session_release(IInternetSession *self)
{
    return 1;
}

static HRESULT STDMETHODCALLTYPE session_register_namespace(IInternetSession *self, IClassFactory *factory,
                                                            REFCLSID clsid, LPCWSTR protocol, ULONG count,
                                                            const LPCWSTR *patterns, DWORD reserved)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE session_unregister_namespace(IInternetSession *self, IClassFactory *factory,
                                                              LPCWSTR protocol)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE session_register_filter(IInternetSession *self, IClassFactory *factory,
                                                         REFCLSID clsid, LPCWSTR mime)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE session_unregister_filter(IInternetSession *self, IClassFactory *factory,
                                                           LPCWSTR mime)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE session_create_binding(IInternetSession *self, IBindCtx *context, LPCWSTR url,
                                                        IUnknown *outer, IUnknown **unknown, void **protocol,
                                                        DWORD options)
{
    if (unknown)
        *unknown = nullptr;
    if (protocol)
        *protocol = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE session_set_option(IInternetSession *self, DWORD option, LPVOID buffer, DWORD length,
                                                    DWORD reserved)
{
    return UrlMkSetSessionOption(option, buffer, length, reserved);
}

static HRESULT STDMETHODCALLTYPE session_get_option(IInternetSession *self, DWORD option, LPVOID buffer, DWORD *length,
                                                    DWORD reserved)
{
    if (!length)
        return E_INVALIDARG;
    DWORD returned = 0;
    HRESULT hr = UrlMkGetSessionOption(option, buffer, *length, &returned, reserved);
    *length = returned;
    return hr;
}

static const IInternetSessionVtbl session_vtable = {
    session_query,
    session_addref,
    session_release,
    session_register_namespace,
    session_unregister_namespace,
    session_register_filter,
    session_unregister_filter,
    session_create_binding,
    session_set_option,
    session_get_option,
};

static IInternetSession g_session = {&session_vtable};

DECLSPEC_EXPORT HRESULT WINAPI CoInternetGetSession(DWORD mode, IInternetSession **session, DWORD reserved)
{
    if (!session)
        return E_INVALIDARG;
    *session = &g_session;
    return S_OK;
}

/* ------------------------------------------------------------------ monikers */

DECLSPEC_EXPORT HRESULT WINAPI IsAsyncMoniker(IMoniker *moniker)
{
    if (!moniker)
        return E_INVALIDARG;
    IUnknown *async = nullptr;
    if (FAILED(moniker->lpVtbl->QueryInterface(moniker, &IID_IAsyncMoniker, (void **)&async)))
        return S_FALSE;
    async->lpVtbl->Release(async);
    return S_OK;
}

/* ------------------------------------------------------------------ navigation */

static HRESULT navigate(LPCWSTR address, LPCWSTR location)
{
    if (!address || !*address)
        return E_FAIL;
    SIZE_T length = lstrlenW(address) + (location && *location ? lstrlenW(location) + 1 : 0);
    PWSTR target = UrlAlloc((length + 1) * sizeof(WCHAR));
    if (!target)
        return E_OUTOFMEMORY;
    lstrcpyW(target, address);
    if (location && *location) {
        lstrcatW(target, L"#");
        lstrcatW(target, location);
    }
    HMODULE shell = LoadLibraryW(L"shell32.dll");
    typedef HINSTANCE(WINAPI * EXECUTE)(HWND, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, INT);
    EXECUTE execute = shell ? (EXECUTE)(void *)GetProcAddress(shell, "ShellExecuteW") : nullptr;
    HRESULT hr = E_FAIL;
    if (execute) {
        ULONG_PTR result = (ULONG_PTR)execute(nullptr, L"open", target, nullptr, nullptr, SW_SHOWNORMAL);
        hr = result > 32 ? S_OK : HRESULT_FROM_WIN32((DWORD)result ? (DWORD)result : ERROR_FILE_NOT_FOUND);
    }
    UrlFree(target);
    return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI HlinkSimpleNavigateToString(LPCWSTR target, LPCWSTR location, LPCWSTR frame,
                                                           IUnknown *site, IBindCtx *context,
                                                           IBindStatusCallback *callback, DWORD flags, DWORD reserved)
{
    if (reserved)
        return E_INVALIDARG;
    return navigate(target, location);
}

DECLSPEC_EXPORT HRESULT WINAPI HlinkSimpleNavigateToMoniker(IMoniker *target, LPCWSTR location, LPCWSTR frame,
                                                            IUnknown *site, IBindCtx *context,
                                                            IBindStatusCallback *callback, DWORD flags, DWORD reserved)
{
    if (reserved)
        return E_INVALIDARG;
    LPOLESTR name = nullptr;
    if (!target || FAILED(target->lpVtbl->GetDisplayName(target, context, nullptr, &name)))
        return E_FAIL;
    HRESULT hr = navigate(name, location);
    CoTaskMemFree(name);
    return hr;
}

static const IID IID_IHlinkFrame_ = {
  0x79eac9c5, 0xbaf9, 0x11ce,
  {0x8c, 0x82, 0x00, 0xaa, 0x00, 0x4b, 0xa9, 0x0b}
};

typedef struct IHlinkFrameObj IHlinkFrameObj;
typedef struct IHlinkFrameVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(
    IHlinkFrameObj *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(IHlinkFrameObj *);
  ULONG(STDMETHODCALLTYPE *Release)(IHlinkFrameObj *);
  HRESULT(STDMETHODCALLTYPE *SetBrowseContext)(IHlinkFrameObj *, void *);
  HRESULT(STDMETHODCALLTYPE *GetBrowseContext)(IHlinkFrameObj *, void **);
  HRESULT(STDMETHODCALLTYPE *Navigate)(
    IHlinkFrameObj *, DWORD, LPBC, IBindStatusCallback *, void *);
  HRESULT(STDMETHODCALLTYPE *OnNavigate)(
    IHlinkFrameObj *, DWORD, IMoniker *, LPCWSTR, LPCWSTR, ULONG);
  HRESULT(STDMETHODCALLTYPE *UpdateHlink)(
    IHlinkFrameObj *, ULONG, IMoniker *, LPCWSTR, LPCWSTR);
} IHlinkFrameVtbl;

struct IHlinkFrameObj {
  const IHlinkFrameVtbl *lpVtbl;
};

static HRESULT hlink_go_dir(IUnknown *unknown, DWORD nav_flag)
{
  if (!unknown) {
    return E_INVALIDARG;
  }

  IHlinkFrameObj *frame = nullptr;
  HRESULT hr = unknown->lpVtbl->QueryInterface(
    unknown, &IID_IHlinkFrame_, (void **)&frame);
  if (FAILED(hr) || !frame) {
    return hr;
  }

  hr = frame->lpVtbl->Navigate(frame, nav_flag, nullptr, nullptr, nullptr);
  frame->lpVtbl->Release(frame);
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI HlinkGoBack(IUnknown *unknown)
{
  return hlink_go_dir(unknown, 0x00000001);
}

DECLSPEC_EXPORT HRESULT WINAPI HlinkGoForward(IUnknown *unknown)
{
  return hlink_go_dir(unknown, 0x00000002);
}

DECLSPEC_EXPORT HRESULT WINAPI HlinkNavigateMoniker(
  IUnknown *unknown, IMoniker *moniker)
{
  return HlinkSimpleNavigateToMoniker(
    moniker, nullptr, nullptr, unknown, nullptr, nullptr, 0, 0);
}

DECLSPEC_EXPORT HRESULT WINAPI HlinkNavigateString(
  IUnknown *unknown, LPCWSTR url)
{
  return HlinkSimpleNavigateToString(
    url, nullptr, nullptr, unknown, nullptr, nullptr, 0, 0);
}

typedef struct {
  DWORD dwStructSize;
  LPSTR lpszLoggedUrlName;
  SYSTEMTIME StartTime;
  SYSTEMTIME EndTime;
  LPSTR lpszExtendedInfo;
} HIT_LOGGING_INFO_A;

static volatile LONG g_hit_log_count;

DECLSPEC_EXPORT BOOL WINAPI IsLoggingEnabledW(LPCWSTR url)
{
  if (!url || !*url) {
    return FALSE;
  }

  DWORD enabled = 0;
  DWORD size = sizeof(enabled);
  if (!RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings",
        L"EnableHitLogging", RRF_RT_REG_DWORD, nullptr, &enabled, &size)) {
    return enabled != 0;
  }

  return FALSE;
}

DECLSPEC_EXPORT BOOL WINAPI IsLoggingEnabledA(LPCSTR url)
{
  if (!url || !*url) {
    return FALSE;
  }

  WCHAR buf[260];
  LPWSTR wide = url_widen_stack(url, buf, ARRAYSIZE(buf));
  if (!wide) {
    return FALSE;
  }

  BOOL res = IsLoggingEnabledW(wide);
  url_widen_free(wide, buf);
  return res;
}

DECLSPEC_EXPORT BOOL WINAPI WriteHitLogging(LPVOID logging_info)
{
  HIT_LOGGING_INFO_A *info = (HIT_LOGGING_INFO_A *)logging_info;
  if (!info || !info->lpszLoggedUrlName || !*info->lpszLoggedUrlName) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  InterlockedIncrement(&g_hit_log_count);
  return TRUE;
}

static volatile LONG g_restrict_http2;
static SRWLOCK g_mobile_lock = SRWLOCK_INIT;
static DWORD g_mobile_compat_mode;
static BOOL g_mobile_force_desktop;

DECLSPEC_EXPORT HRESULT WINAPI RestrictHTTP2(BOOL restrict_h2)
{
  InterlockedExchange(&g_restrict_http2, restrict_h2 ? 1 : 0);
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetGetMobileBrowserAppCompatMode(
  DWORD *mode)
{
  if (!mode) {
    return E_INVALIDARG;
  }

  AcquireSRWLockShared(&g_mobile_lock);
  *mode = g_mobile_compat_mode;
  ReleaseSRWLockShared(&g_mobile_lock);
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetSetMobileBrowserAppCompatMode(
  DWORD mode)
{
  AcquireSRWLockExclusive(&g_mobile_lock);
  g_mobile_compat_mode = mode;
  ReleaseSRWLockExclusive(&g_mobile_lock);
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetGetMobileBrowserForceDesktopMode(
  BOOL *force)
{
  if (!force) {
    return E_INVALIDARG;
  }

  AcquireSRWLockShared(&g_mobile_lock);
  *force = g_mobile_force_desktop;
  ReleaseSRWLockShared(&g_mobile_lock);
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetSetMobileBrowserForceDesktopMode(
  BOOL force)
{
  AcquireSRWLockExclusive(&g_mobile_lock);
  g_mobile_force_desktop = force != 0;
  ReleaseSRWLockExclusive(&g_mobile_lock);
  return S_OK;
}
