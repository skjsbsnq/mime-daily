#include <mime/win32/objbase.h>
#include <mime/win32/objidl.h>
#include <mime/win32/oleidl.h>
#include <mime/win32/shellapi.h>
#include <mime/win32/urlmon.h>

static HINSTANCE g_hlink_module;
static volatile LONG g_hlink_objects;
static volatile LONG g_hlink_locks;

static SRWLOCK g_special_lock = SRWLOCK_INIT;
static LPWSTR g_special_refs[3];

static SRWLOCK g_dyn_lock = SRWLOCK_INIT;
static HMODULE g_ole32_mod;
static HMODULE g_urlmon_mod;

typedef LPVOID(WINAPI *PFN_CoTaskMemAlloc)(SIZE_T);
typedef void(WINAPI *PFN_CoTaskMemFree)(LPVOID);
typedef HRESULT(WINAPI *PFN_CreateBindCtx)(DWORD, IBindCtx **);
typedef HRESULT(WINAPI *PFN_CreateFileMoniker)(LPCOLESTR, IMoniker **);
typedef HRESULT(WINAPI *PFN_MkParseDisplayName)(
  IBindCtx *, LPCOLESTR, ULONG *, IMoniker **);
typedef HRESULT(WINAPI *PFN_WriteClassStm)(IStream *, REFCLSID);
typedef HRESULT(WINAPI *PFN_CreateStreamOnHGlobal)(HGLOBAL, BOOL, IStream **);
typedef void(WINAPI *PFN_ReleaseStgMedium)(STGMEDIUM *);
typedef HRESULT(WINAPI *PFN_CreateURLMoniker)(
  IMoniker *, LPCWSTR, IMoniker **);
typedef HRESULT(WINAPI *PFN_RegisterBindStatusCallback)(
  IBindCtx *, IBindStatusCallback *, IBindStatusCallback **, DWORD);
typedef HRESULT(WINAPI *PFN_RevokeBindStatusCallback)(
  IBindCtx *, IBindStatusCallback *);

static PFN_CoTaskMemAlloc g_pCoTaskMemAlloc;
static PFN_CoTaskMemFree g_pCoTaskMemFree;
static PFN_CreateBindCtx g_pCreateBindCtx;
static PFN_CreateFileMoniker g_pCreateFileMoniker;
static PFN_MkParseDisplayName g_pMkParseDisplayName;
static PFN_WriteClassStm g_pWriteClassStm;
static PFN_CreateStreamOnHGlobal g_pCreateStreamOnHGlobal;
static PFN_ReleaseStgMedium g_pReleaseStgMedium;
static PFN_CreateURLMoniker g_pCreateURLMoniker;
static PFN_RegisterBindStatusCallback g_pRegisterBSC;
static PFN_RevokeBindStatusCallback g_pRevokeBSC;

static void hlink_ensure_ole32(void)
{
  if (g_ole32_mod) {
    return;
  }

  AcquireSRWLockExclusive(&g_dyn_lock);
  if (!g_ole32_mod) {
    HMODULE m = LoadLibraryW(L"ole32.dll");
    if (m) {
      g_pCoTaskMemAlloc =
        (PFN_CoTaskMemAlloc)GetProcAddress(m, "CoTaskMemAlloc");
      g_pCoTaskMemFree = (PFN_CoTaskMemFree)GetProcAddress(m, "CoTaskMemFree");
      g_pCreateBindCtx = (PFN_CreateBindCtx)GetProcAddress(m, "CreateBindCtx");
      g_pCreateFileMoniker =
        (PFN_CreateFileMoniker)GetProcAddress(m, "CreateFileMoniker");
      g_pMkParseDisplayName =
        (PFN_MkParseDisplayName)GetProcAddress(m, "MkParseDisplayName");
      g_pWriteClassStm = (PFN_WriteClassStm)GetProcAddress(m, "WriteClassStm");
      g_pCreateStreamOnHGlobal = (PFN_CreateStreamOnHGlobal)GetProcAddress(
        m, "CreateStreamOnHGlobal");
      g_pReleaseStgMedium =
        (PFN_ReleaseStgMedium)GetProcAddress(m, "ReleaseStgMedium");
      InterlockedExchangePointer((void *volatile *)&g_ole32_mod, m);
    }
  }
  ReleaseSRWLockExclusive(&g_dyn_lock);
}

static void hlink_ensure_urlmon(void)
{
  if (g_urlmon_mod) {
    return;
  }

  AcquireSRWLockExclusive(&g_dyn_lock);
  if (!g_urlmon_mod) {
    HMODULE m = LoadLibraryW(L"urlmon.dll");
    if (m) {
      g_pCreateURLMoniker =
        (PFN_CreateURLMoniker)GetProcAddress(m, "CreateURLMoniker");
      g_pRegisterBSC = (PFN_RegisterBindStatusCallback)GetProcAddress(
        m, "RegisterBindStatusCallback");
      g_pRevokeBSC = (PFN_RevokeBindStatusCallback)GetProcAddress(
        m, "RevokeBindStatusCallback");
      InterlockedExchangePointer((void *volatile *)&g_urlmon_mod, m);
    }
  }
  ReleaseSRWLockExclusive(&g_dyn_lock);
}

static void *hl_alloc(SIZE_T cb)
{
  return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, cb);
}

static void hl_free(void *p)
{
  if (p) {
    HeapFree(GetProcessHeap(), 0, p);
  }
}

static void *hl_coalloc(SIZE_T cb)
{
  hlink_ensure_ole32();
  if (g_pCoTaskMemAlloc) {
    return g_pCoTaskMemAlloc(cb);
  }

  return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, cb);
}

static void hl_cofree(void *p)
{
  if (!p) {
    return;
  }

  hlink_ensure_ole32();
  if (g_pCoTaskMemFree) {
    g_pCoTaskMemFree(p);
    return;
  }

  HeapFree(GetProcessHeap(), 0, p);
}

static LPWSTR hl_strdup(LPCWSTR src)
{
  if (!src) {
    return nullptr;
  }

  SIZE_T n = (SIZE_T)lstrlenW(src) + 1;
  LPWSTR dst = hl_alloc(n * sizeof(WCHAR));
  if (dst) {
    memcpy(dst, src, n * sizeof(WCHAR));
  }

  return dst;
}

static LPWSTR hl_costrdup(LPCWSTR src)
{
  if (!src) {
    return nullptr;
  }

  SIZE_T n = (SIZE_T)lstrlenW(src) + 1;
  LPWSTR dst = hl_coalloc(n * sizeof(WCHAR));
  if (dst) {
    memcpy(dst, src, n * sizeof(WCHAR));
  }

  return dst;
}

static WCHAR hl_tolower(WCHAR c)
{
  if (c >= L'A' && c <= L'Z') {
    return (WCHAR)(c + (L'a' - L'A'));
  }

  return c;
}

static BOOL hl_wcsnicmp(LPCWSTR a, LPCWSTR b, SIZE_T n)
{
  for (SIZE_T i = 0; i < n; i++) {
    WCHAR ca = hl_tolower(a[i]);
    WCHAR cb = hl_tolower(b[i]);
    if (ca != cb) {
      return FALSE;
    }

    if (!ca) {
      return TRUE;
    }
  }

  return TRUE;
}

static BOOL hl_wcsicmp(LPCWSTR a, LPCWSTR b)
{
  if (!a || !b) {
    return a == b;
  }

  while (*a && *b) {
    if (hl_tolower(*a) != hl_tolower(*b)) {
      return FALSE;
    }

    a++;
    b++;
  }

  return *a == *b;
}

static BOOL hl_has_scheme(LPCWSTR s)
{
  if (!s || !*s) {
    return FALSE;
  }

  for (SIZE_T i = 0; s[i]; i++) {
    WCHAR c = s[i];
    if (c == L':') {
      return i >= 2;
    }

    BOOL ok = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
              (i > 0 && ((c >= L'0' && c <= L'9') || c == L'+' || c == L'-' ||
                         c == L'.'));
    if (!ok) {
      return FALSE;
    }
  }

  return FALSE;
}

static BOOL hl_is_drive_path(LPCWSTR s)
{
  if (!s || !s[0] || !s[1]) {
    return FALSE;
  }

  BOOL alpha = (s[0] >= L'a' && s[0] <= L'z') ||
               (s[0] >= L'A' && s[0] <= L'Z');
  return alpha && s[1] == L':';
}

/* ------------------------------------------------------------------ GUIDs */

MIME_DEFINE_GUID(CLSID_StdHlink, 0x79eac9d0, 0xbaf9, 0x11ce, 0x8c, 0x82, 0x00,
                 0xaa, 0x00, 0x4b, 0xa9, 0x0b);
MIME_DEFINE_GUID(CLSID_StdHlinkBrowseContext, 0x79eac9d1, 0xbaf9, 0x11ce, 0x8c,
                 0x82, 0x00, 0xaa, 0x00, 0x4b, 0xa9, 0x0b);
MIME_DEFINE_GUID(IID_IHlinkSite, 0x79eac9c2, 0xbaf9, 0x11ce, 0x8c, 0x82, 0x00,
                 0xaa, 0x00, 0x4b, 0xa9, 0x0b);
MIME_DEFINE_GUID(IID_IHlink, 0x79eac9c3, 0xbaf9, 0x11ce, 0x8c, 0x82, 0x00, 0xaa,
                 0x00, 0x4b, 0xa9, 0x0b);
MIME_DEFINE_GUID(IID_IHlinkTarget, 0x79eac9c4, 0xbaf9, 0x11ce, 0x8c, 0x82, 0x00,
                 0xaa, 0x00, 0x4b, 0xa9, 0x0b);
MIME_DEFINE_GUID(IID_IHlinkFrame, 0x79eac9c5, 0xbaf9, 0x11ce, 0x8c, 0x82, 0x00,
                 0xaa, 0x00, 0x4b, 0xa9, 0x0b);
MIME_DEFINE_GUID(IID_IEnumHLITEM, 0x79eac9c6, 0xbaf9, 0x11ce, 0x8c, 0x82, 0x00,
                 0xaa, 0x00, 0x4b, 0xa9, 0x0b);
MIME_DEFINE_GUID(IID_IHlinkBrowseContext, 0x79eac9c7, 0xbaf9, 0x11ce, 0x8c,
                 0x82, 0x00, 0xaa, 0x00, 0x4b, 0xa9, 0x0b);
MIME_DEFINE_GUID(IID_IExtensionServices, 0x79eac9cb, 0xbaf9, 0x11ce, 0x8c, 0x82,
                 0x00, 0xaa, 0x00, 0x4b, 0xa9, 0x0b);
MIME_DEFINE_GUID(IID_IAuthenticate, 0x79eac9d0, 0xbaf9, 0x11ce, 0x8c, 0x82,
                 0x00, 0xaa, 0x00, 0x4b, 0xa9, 0x0b);
MIME_DEFINE_GUID(IID_IHttpNegotiate, 0x79eac9d2, 0xbaf9, 0x11ce, 0x8c, 0x82,
                 0x00, 0xaa, 0x00, 0x4b, 0xa9, 0x0b);

/* ------------------------------------------------------------------ types */

#define HLNF_INTERNALJUMP 0x00000001u
#define HLNF_OPENINNEWWINDOW 0x00000002u
#define HLNF_NAVIGATINGBACK 0x00000004u
#define HLNF_NAVIGATINGFORWARD 0x00000008u
#define HLNF_NAVIGATINGTOSTACKITEM 0x00000010u

#define HLINKGETREF_DEFAULT 0u
#define HLINKGETREF_ABSOLUTE 1u
#define HLINKGETREF_RELATIVE 2u

#define HLINKSETF_TARGET 1u
#define HLINKSETF_LOCATION 2u

#define HLID_INVALID 0x0u
#define HLID_PREVIOUS 0xFFFFFFFFu
#define HLID_NEXT 0xFFFFFFFEu
#define HLID_CURRENT 0xFFFFFFFDu
#define HLID_STACKBOTTOM 0xFFFFFFFCu
#define HLID_STACKTOP 0xFFFFFFFBu

#define HLQF_ISVALID 0x00000001u
#define HLQF_ISCURRENT 0x00000002u

#define HLSHORTCUTF_DEFAULT 0x00000000u
#define HLSHORTCUTF_DONTACTUALLYCREATE 0x00000001u
#define HLSHORTCUTF_USEFILENAMEFROMFRIENDLYNAME 0x00000002u
#define HLSHORTCUTF_USEUNIQUEFILENAME 0x00000004u
#define HLSHORTCUTF_MAYUSEEXISTINGSHORTCUT 0x00000008u

#define HLTRANSLATEF_DEFAULT 0x00000000u
#define HLTRANSLATEF_DONTAPPLYDEFAULTPREFIX 0x00000001u

typedef struct IHlink IHlink;
typedef struct IHlinkSite IHlinkSite;
typedef struct IHlinkTarget IHlinkTarget;
typedef struct IHlinkFrame IHlinkFrame;
typedef struct IEnumHLITEM IEnumHLITEM;
typedef struct IHlinkBrowseContext IHlinkBrowseContext;
typedef struct IExtensionServices IExtensionServices;
typedef struct IAuthenticate IAuthenticate;
typedef struct IHttpNegotiate IHttpNegotiate;

typedef struct tagHLITEM {
  ULONG uHLID;
  LPWSTR pwzFriendlyName;
} HLITEM;

typedef struct tagHLBWINFO {
  ULONG cbSize;
  DWORD grfHLBWIF;
  RECT rcFramePos;
  RECT rcDocPos;
  ULONG uFrameWidth;
  ULONG uFrameHeight;
} HLBWINFO;

typedef struct IHlinkVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IHlink *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(IHlink *);
  ULONG(STDMETHODCALLTYPE *Release)(IHlink *);
  HRESULT(STDMETHODCALLTYPE *SetHlinkSite)(IHlink *, IHlinkSite *, DWORD);
  HRESULT(STDMETHODCALLTYPE *GetHlinkSite)(IHlink *, IHlinkSite **, DWORD *);
  HRESULT(STDMETHODCALLTYPE *SetMonikerReference)(
    IHlink *, DWORD, IMoniker *, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *GetMonikerReference)(
    IHlink *, DWORD, IMoniker **, LPWSTR *);
  HRESULT(STDMETHODCALLTYPE *SetStringReference)(
    IHlink *, DWORD, LPCWSTR, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *GetStringReference)(
    IHlink *, DWORD, LPWSTR *, LPWSTR *);
  HRESULT(STDMETHODCALLTYPE *SetFriendlyName)(IHlink *, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *GetFriendlyName)(IHlink *, DWORD, LPWSTR *);
  HRESULT(STDMETHODCALLTYPE *SetTargetFrameName)(IHlink *, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *GetTargetFrameName)(IHlink *, LPWSTR *);
  HRESULT(STDMETHODCALLTYPE *GetMiscStatus)(IHlink *, DWORD *);
  HRESULT(STDMETHODCALLTYPE *Navigate)(
    IHlink *, DWORD, IBindCtx *, IBindStatusCallback *, IHlinkBrowseContext *);
  HRESULT(STDMETHODCALLTYPE *SetAdditionalParams)(IHlink *, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *GetAdditionalParams)(IHlink *, LPWSTR *);
} IHlinkVtbl;

struct IHlink {
  const IHlinkVtbl *lpVtbl;
};

typedef struct IHlinkSiteVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IHlinkSite *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(IHlinkSite *);
  ULONG(STDMETHODCALLTYPE *Release)(IHlinkSite *);
  HRESULT(STDMETHODCALLTYPE *QueryService)(
    IHlinkSite *, DWORD, REFGUID, REFIID, IUnknown **);
  HRESULT(STDMETHODCALLTYPE *GetMoniker)(
    IHlinkSite *, DWORD, DWORD, DWORD, IMoniker **);
  HRESULT(STDMETHODCALLTYPE *ReadyToNavigate)(IHlinkSite *, DWORD, DWORD);
  HRESULT(STDMETHODCALLTYPE *OnNavigationComplete)(
    IHlinkSite *, DWORD, DWORD, HRESULT, LPCWSTR);
} IHlinkSiteVtbl;

struct IHlinkSite {
  const IHlinkSiteVtbl *lpVtbl;
};

typedef struct IHlinkTargetVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IHlinkTarget *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(IHlinkTarget *);
  ULONG(STDMETHODCALLTYPE *Release)(IHlinkTarget *);
  HRESULT(STDMETHODCALLTYPE *SetBrowseContext)(
    IHlinkTarget *, IHlinkBrowseContext *);
  HRESULT(STDMETHODCALLTYPE *GetBrowseContext)(
    IHlinkTarget *, IHlinkBrowseContext **);
  HRESULT(STDMETHODCALLTYPE *Navigate)(IHlinkTarget *, DWORD, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *GetMoniker)(
    IHlinkTarget *, LPCWSTR, DWORD, IMoniker **);
  HRESULT(STDMETHODCALLTYPE *GetFriendlyName)(
    IHlinkTarget *, LPCWSTR, LPWSTR *);
} IHlinkTargetVtbl;

struct IHlinkTarget {
  const IHlinkTargetVtbl *lpVtbl;
};

typedef struct IHlinkFrameVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IHlinkFrame *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(IHlinkFrame *);
  ULONG(STDMETHODCALLTYPE *Release)(IHlinkFrame *);
  HRESULT(STDMETHODCALLTYPE *SetBrowseContext)(
    IHlinkFrame *, IHlinkBrowseContext *);
  HRESULT(STDMETHODCALLTYPE *GetBrowseContext)(
    IHlinkFrame *, IHlinkBrowseContext **);
  HRESULT(STDMETHODCALLTYPE *Navigate)(
    IHlinkFrame *, DWORD, IBindCtx *, IBindStatusCallback *, IHlink *);
  HRESULT(STDMETHODCALLTYPE *OnNavigate)(
    IHlinkFrame *, DWORD, IMoniker *, LPCWSTR, LPCWSTR, DWORD);
  HRESULT(STDMETHODCALLTYPE *UpdateHlink)(
    IHlinkFrame *, ULONG, IMoniker *, LPCWSTR, LPCWSTR);
} IHlinkFrameVtbl;

struct IHlinkFrame {
  const IHlinkFrameVtbl *lpVtbl;
};

typedef struct IEnumHLITEMVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IEnumHLITEM *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(IEnumHLITEM *);
  ULONG(STDMETHODCALLTYPE *Release)(IEnumHLITEM *);
  HRESULT(STDMETHODCALLTYPE *Next)(IEnumHLITEM *, ULONG, HLITEM *, ULONG *);
  HRESULT(STDMETHODCALLTYPE *Skip)(IEnumHLITEM *, ULONG);
  HRESULT(STDMETHODCALLTYPE *Reset)(IEnumHLITEM *);
  HRESULT(STDMETHODCALLTYPE *Clone)(IEnumHLITEM *, IEnumHLITEM **);
} IEnumHLITEMVtbl;

struct IEnumHLITEM {
  const IEnumHLITEMVtbl *lpVtbl;
};

typedef struct IHlinkBrowseContextVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(
    IHlinkBrowseContext *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(IHlinkBrowseContext *);
  ULONG(STDMETHODCALLTYPE *Release)(IHlinkBrowseContext *);
  HRESULT(STDMETHODCALLTYPE *Register)(
    IHlinkBrowseContext *, DWORD, IUnknown *, IMoniker *, DWORD *);
  HRESULT(STDMETHODCALLTYPE *GetObject)(
    IHlinkBrowseContext *, IMoniker *, BOOL, IUnknown **);
  HRESULT(STDMETHODCALLTYPE *Revoke)(IHlinkBrowseContext *, DWORD);
  HRESULT(STDMETHODCALLTYPE *SetBrowseWindowInfo)(
    IHlinkBrowseContext *, HLBWINFO *);
  HRESULT(STDMETHODCALLTYPE *GetBrowseWindowInfo)(
    IHlinkBrowseContext *, HLBWINFO *);
  HRESULT(STDMETHODCALLTYPE *SetInitialHlink)(
    IHlinkBrowseContext *, IMoniker *, LPCWSTR, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *OnNavigateHlink)(
    IHlinkBrowseContext *, DWORD, IMoniker *, LPCWSTR, LPCWSTR, ULONG *);
  HRESULT(STDMETHODCALLTYPE *UpdateHlink)(
    IHlinkBrowseContext *, ULONG, IMoniker *, LPCWSTR, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *EnumNavigationStack)(
    IHlinkBrowseContext *, DWORD, DWORD, IEnumHLITEM **);
  HRESULT(STDMETHODCALLTYPE *QueryHlink)(
    IHlinkBrowseContext *, DWORD, ULONG);
  HRESULT(STDMETHODCALLTYPE *GetHlink)(
    IHlinkBrowseContext *, ULONG, IHlink **);
  HRESULT(STDMETHODCALLTYPE *SetCurrentHlink)(IHlinkBrowseContext *, ULONG);
  HRESULT(STDMETHODCALLTYPE *Clone)(
    IHlinkBrowseContext *, IUnknown *, REFIID, IUnknown **);
  HRESULT(STDMETHODCALLTYPE *Close)(IHlinkBrowseContext *, DWORD);
} IHlinkBrowseContextVtbl;

struct IHlinkBrowseContext {
  const IHlinkBrowseContextVtbl *lpVtbl;
};

typedef struct IExtensionServicesVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(
    IExtensionServices *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(IExtensionServices *);
  ULONG(STDMETHODCALLTYPE *Release)(IExtensionServices *);
  HRESULT(STDMETHODCALLTYPE *SetAdditionalHeaders)(
    IExtensionServices *, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *SetAuthenticateData)(
    IExtensionServices *, HWND, LPCWSTR, LPCWSTR);
} IExtensionServicesVtbl;

struct IExtensionServices {
  const IExtensionServicesVtbl *lpVtbl;
};

typedef struct IAuthenticateVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IAuthenticate *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(IAuthenticate *);
  ULONG(STDMETHODCALLTYPE *Release)(IAuthenticate *);
  HRESULT(STDMETHODCALLTYPE *Authenticate)(
    IAuthenticate *, HWND *, LPWSTR *, LPWSTR *);
} IAuthenticateVtbl;

struct IAuthenticate {
  const IAuthenticateVtbl *lpVtbl;
};

typedef struct IHttpNegotiateVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IHttpNegotiate *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(IHttpNegotiate *);
  ULONG(STDMETHODCALLTYPE *Release)(IHttpNegotiate *);
  HRESULT(STDMETHODCALLTYPE *BeginningTransaction)(
    IHttpNegotiate *, LPCWSTR, LPCWSTR, DWORD, LPWSTR *);
  HRESULT(STDMETHODCALLTYPE *OnResponse)(
    IHttpNegotiate *, DWORD, LPCWSTR, LPCWSTR, LPWSTR *);
} IHttpNegotiateVtbl;

struct IHttpNegotiate {
  const IHttpNegotiateVtbl *lpVtbl;
};

/* ------------------------------------------------------------------ forward */

HRESULT WINAPI HlinkParseDisplayName(
  IBindCtx *pibc, LPCWSTR pwzDisplayName, BOOL fNoForceAbs, ULONG *pcchEaten,
  IMoniker **ppimk);
HRESULT WINAPI HlinkCreateFromMoniker(
  IMoniker *pimkTrgt, LPCWSTR pwzLocation, LPCWSTR pwzFriendlyName,
  IHlinkSite *pihlsite, DWORD dwSiteData, IUnknown *piunkOuter, REFIID riid,
  void **ppvObj);
HRESULT WINAPI HlinkCreateFromString(
  LPCWSTR pwzTarget, LPCWSTR pwzLocation, LPCWSTR pwzFriendlyName,
  IHlinkSite *pihlsite, DWORD dwSiteData, IUnknown *piunkOuter, REFIID riid,
  void **ppvObj);
HRESULT WINAPI HlinkTranslateURL(
  LPCWSTR pwzURL, DWORD grfFlags, LPWSTR *ppwzTranslatedURL);

static HRESULT hl_moniker_display_name(IMoniker *mk, LPWSTR *out_name)
{
  *out_name = nullptr;
  if (!mk) {
    return E_INVALIDARG;
  }

  hlink_ensure_ole32();
  IBindCtx *bc = nullptr;
  if (g_pCreateBindCtx) {
    g_pCreateBindCtx(0, &bc);
  }

  LPOLESTR raw = nullptr;
  HRESULT hr = mk->lpVtbl->GetDisplayName(mk, bc, nullptr, &raw);
  if (bc) {
    bc->lpVtbl->Release(bc);
  }

  if (FAILED(hr) || !raw) {
    return FAILED(hr) ? hr : E_FAIL;
  }

  *out_name = raw;
  return S_OK;
}

static HRESULT hl_stream_write_str(IStream *stm, LPCWSTR s)
{
  ULONG len = s ? (ULONG)lstrlenW(s) + 1u : 0u;
  ULONG written = 0;
  HRESULT hr = stm->lpVtbl->Write(stm, &len, sizeof(len), &written);
  if (FAILED(hr)) {
    return hr;
  }

  if (len) {
    hr = stm->lpVtbl->Write(stm, s, len * sizeof(WCHAR), &written);
  }

  return hr;
}

static HRESULT hl_stream_read_str(IStream *stm, LPWSTR *out)
{
  *out = nullptr;
  ULONG len = 0;
  ULONG got = 0;
  HRESULT hr = stm->lpVtbl->Read(stm, &len, sizeof(len), &got);
  if (FAILED(hr) || got != sizeof(len)) {
    return FAILED(hr) ? hr : E_FAIL;
  }

  if (!len) {
    return S_OK;
  }

  if (len > 32768u) {
    return E_FAIL;
  }

  LPWSTR buf = hl_alloc((SIZE_T)len * sizeof(WCHAR));
  if (!buf) {
    return E_OUTOFMEMORY;
  }

  hr = stm->lpVtbl->Read(stm, buf, len * sizeof(WCHAR), &got);
  if (FAILED(hr) || got != len * sizeof(WCHAR)) {
    hl_free(buf);
    return FAILED(hr) ? hr : E_FAIL;
  }

  buf[len - 1] = 0;
  *out = buf;
  return S_OK;
}

/* ---------------------------------------------------------------- StdHlink */

typedef struct STD_HLINK {
  IHlink Hlink;
  IPersistStream Persist;
  IDataObject Data;
  LONG Refs;
  SRWLOCK Lock;
  IHlinkSite *Site;
  DWORD SiteData;
  IMoniker *Moniker;
  LPWSTR Target;
  LPWSTR Location;
  LPWSTR FriendlyName;
  LPWSTR TargetFrame;
  LPWSTR AdditionalParams;
  BOOL Dirty;
} STD_HLINK;

static STD_HLINK *hl_from_iface(IHlink *p)
{
  return CONTAINING_RECORD(p, STD_HLINK, Hlink);
}

static STD_HLINK *hl_from_persist(IPersistStream *p)
{
  return CONTAINING_RECORD(p, STD_HLINK, Persist);
}

static STD_HLINK *hl_from_data(IDataObject *p)
{
  return CONTAINING_RECORD(p, STD_HLINK, Data);
}

static HRESULT STDMETHODCALLTYPE std_hlink_qi(
  IHlink *This, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }

  *ppv = nullptr;
  STD_HLINK *obj = hl_from_iface(This);
  if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IHlink)) {
    *ppv = &obj->Hlink;
  }
  else if (IsEqualIID(riid, &IID_IPersist) ||
           IsEqualIID(riid, &IID_IPersistStream)) {
    *ppv = &obj->Persist;
  }
  else if (IsEqualIID(riid, &IID_IDataObject)) {
    *ppv = &obj->Data;
  }
  else {
    return E_NOINTERFACE;
  }

  InterlockedIncrement(&obj->Refs);
  return S_OK;
}

static ULONG STDMETHODCALLTYPE std_hlink_addref(IHlink *This)
{
  return (ULONG)InterlockedIncrement(&hl_from_iface(This)->Refs);
}

static ULONG STDMETHODCALLTYPE std_hlink_release(IHlink *This)
{
  STD_HLINK *obj = hl_from_iface(This);
  LONG refs = InterlockedDecrement(&obj->Refs);
  if (refs == 0) {
    if (obj->Site) {
      obj->Site->lpVtbl->Release(obj->Site);
    }

    if (obj->Moniker) {
      obj->Moniker->lpVtbl->Release(obj->Moniker);
    }

    hl_free(obj->Target);
    hl_free(obj->Location);
    hl_free(obj->FriendlyName);
    hl_free(obj->TargetFrame);
    hl_free(obj->AdditionalParams);
    hl_free(obj);
    InterlockedDecrement(&g_hlink_objects);
  }

  return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE std_hlink_set_site(
  IHlink *This, IHlinkSite *site, DWORD data)
{
  STD_HLINK *obj = hl_from_iface(This);
  if (site) {
    site->lpVtbl->AddRef(site);
  }

  AcquireSRWLockExclusive(&obj->Lock);
  IHlinkSite *old = obj->Site;
  obj->Site = site;
  obj->SiteData = data;
  ReleaseSRWLockExclusive(&obj->Lock);

  if (old) {
    old->lpVtbl->Release(old);
  }

  return S_OK;
}

static HRESULT STDMETHODCALLTYPE std_hlink_get_site(
  IHlink *This, IHlinkSite **site, DWORD *data)
{
  if (!site || !data) {
    return E_POINTER;
  }

  STD_HLINK *obj = hl_from_iface(This);
  AcquireSRWLockShared(&obj->Lock);
  *site = obj->Site;
  *data = obj->SiteData;
  if (*site) {
    (*site)->lpVtbl->AddRef(*site);
  }
  ReleaseSRWLockShared(&obj->Lock);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE std_hlink_set_moniker_ref(
  IHlink *This, DWORD flags, IMoniker *mk, LPCWSTR loc)
{
  if (flags && !(flags & (HLINKSETF_TARGET | HLINKSETF_LOCATION))) {
    return E_INVALIDARG;
  }

  STD_HLINK *obj = hl_from_iface(This);
  IMoniker *old_mk = nullptr;
  LPWSTR old_target = nullptr;
  LPWSTR old_loc = nullptr;

  if (flags & HLINKSETF_TARGET) {
    if (mk) {
      mk->lpVtbl->AddRef(mk);
    }
  }

  LPWSTR new_loc = (flags & HLINKSETF_LOCATION) ? hl_strdup(loc) : nullptr;

  AcquireSRWLockExclusive(&obj->Lock);
  if (flags & HLINKSETF_TARGET) {
    old_mk = obj->Moniker;
    old_target = obj->Target;
    obj->Moniker = mk;
    obj->Target = nullptr;
    obj->Dirty = TRUE;
  }

  if (flags & HLINKSETF_LOCATION) {
    old_loc = obj->Location;
    obj->Location = new_loc;
    obj->Dirty = TRUE;
  }
  ReleaseSRWLockExclusive(&obj->Lock);

  if (old_mk) {
    old_mk->lpVtbl->Release(old_mk);
  }

  hl_free(old_target);
  hl_free(old_loc);
  return S_OK;
}

static HRESULT hl_resolve_target_moniker(
  STD_HLINK *obj, DWORD which, IMoniker **out_mk)
{
  *out_mk = nullptr;
  IMoniker *mk = nullptr;
  LPWSTR target = nullptr;
  IHlinkSite *site = nullptr;
  DWORD site_data = 0;

  AcquireSRWLockShared(&obj->Lock);
  mk = obj->Moniker;
  if (mk) {
    mk->lpVtbl->AddRef(mk);
  }
  else if (obj->Target) {
    target = hl_strdup(obj->Target);
  }

  site = obj->Site;
  site_data = obj->SiteData;
  if (site) {
    site->lpVtbl->AddRef(site);
  }
  ReleaseSRWLockShared(&obj->Lock);

  if (!mk && target) {
    ULONG eaten = 0;
    HlinkParseDisplayName(nullptr, target, FALSE, &eaten, &mk);
    hl_free(target);
  }

  if (mk && which == HLINKGETREF_ABSOLUTE && site) {
    IMoniker *base = nullptr;
    if (SUCCEEDED(site->lpVtbl->GetMoniker(site, site_data, 1, 1, &base)) &&
        base) {
      IMoniker *comp = nullptr;
      if (SUCCEEDED(base->lpVtbl->ComposeWith(base, mk, FALSE, &comp)) &&
          comp) {
        mk->lpVtbl->Release(mk);
        mk = comp;
      }

      base->lpVtbl->Release(base);
    }
  }

  if (site) {
    site->lpVtbl->Release(site);
  }

  *out_mk = mk;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE std_hlink_get_moniker_ref(
  IHlink *This, DWORD which, IMoniker **mk_out, LPWSTR *loc_out)
{
  STD_HLINK *obj = hl_from_iface(This);
  if (mk_out) {
    *mk_out = nullptr;
    hl_resolve_target_moniker(obj, which, mk_out);
  }

  if (loc_out) {
    AcquireSRWLockShared(&obj->Lock);
    *loc_out = obj->Location ? hl_costrdup(obj->Location) : nullptr;
    ReleaseSRWLockShared(&obj->Lock);
  }

  return S_OK;
}

static HRESULT STDMETHODCALLTYPE std_hlink_set_string_ref(
  IHlink *This, DWORD flags, LPCWSTR target, LPCWSTR loc)
{
  if (flags && !(flags & (HLINKSETF_TARGET | HLINKSETF_LOCATION))) {
    return E_INVALIDARG;
  }

  STD_HLINK *obj = hl_from_iface(This);
  IMoniker *old_mk = nullptr;
  LPWSTR old_target = nullptr;
  LPWSTR old_loc = nullptr;
  LPWSTR new_target = (flags & HLINKSETF_TARGET) ? hl_strdup(target) : nullptr;
  LPWSTR new_loc = (flags & HLINKSETF_LOCATION) ? hl_strdup(loc) : nullptr;

  AcquireSRWLockExclusive(&obj->Lock);
  if (flags & HLINKSETF_TARGET) {
    old_mk = obj->Moniker;
    old_target = obj->Target;
    obj->Moniker = nullptr;
    obj->Target = new_target;
    obj->Dirty = TRUE;
  }

  if (flags & HLINKSETF_LOCATION) {
    old_loc = obj->Location;
    obj->Location = new_loc;
    obj->Dirty = TRUE;
  }
  ReleaseSRWLockExclusive(&obj->Lock);

  if (old_mk) {
    old_mk->lpVtbl->Release(old_mk);
  }

  hl_free(old_target);
  hl_free(old_loc);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE std_hlink_get_string_ref(
  IHlink *This, DWORD which, LPWSTR *target_out, LPWSTR *loc_out)
{
  STD_HLINK *obj = hl_from_iface(This);
  if (target_out) {
    *target_out = nullptr;
    IMoniker *mk = nullptr;
    LPWSTR str = nullptr;

    AcquireSRWLockShared(&obj->Lock);
    if (obj->Target && which != HLINKGETREF_ABSOLUTE) {
      str = hl_costrdup(obj->Target);
    }
    else if (obj->Moniker) {
      mk = obj->Moniker;
      mk->lpVtbl->AddRef(mk);
    }
    else if (obj->Target) {
      str = hl_costrdup(obj->Target);
    }
    ReleaseSRWLockShared(&obj->Lock);

    if (mk) {
      hl_moniker_display_name(mk, &str);
      mk->lpVtbl->Release(mk);
    }

    *target_out = str;
  }

  if (loc_out) {
    AcquireSRWLockShared(&obj->Lock);
    *loc_out = obj->Location ? hl_costrdup(obj->Location) : nullptr;
    ReleaseSRWLockShared(&obj->Lock);
  }

  return S_OK;
}

static HRESULT STDMETHODCALLTYPE std_hlink_set_friendly_name(
  IHlink *This, LPCWSTR name)
{
  STD_HLINK *obj = hl_from_iface(This);
  LPWSTR copy = hl_strdup(name);
  AcquireSRWLockExclusive(&obj->Lock);
  LPWSTR old = obj->FriendlyName;
  obj->FriendlyName = copy;
  obj->Dirty = TRUE;
  ReleaseSRWLockExclusive(&obj->Lock);
  hl_free(old);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE std_hlink_get_friendly_name(
  IHlink *This, DWORD flags, LPWSTR *out_name)
{
  if (!out_name) {
    return E_POINTER;
  }

  STD_HLINK *obj = hl_from_iface(This);
  AcquireSRWLockShared(&obj->Lock);
  LPWSTR copy = obj->FriendlyName ? hl_costrdup(obj->FriendlyName) : nullptr;
  ReleaseSRWLockShared(&obj->Lock);

  if (!copy) {
    LPWSTR target = nullptr;
    LPWSTR loc = nullptr;
    std_hlink_get_string_ref(This, HLINKGETREF_DEFAULT, &target, &loc);
    if (target) {
      copy = target;
      hl_cofree(loc);
    }
    else if (loc) {
      copy = loc;
    }
  }

  *out_name = copy;
  return copy ? S_OK : S_FALSE;
}

static HRESULT STDMETHODCALLTYPE std_hlink_set_target_frame(
  IHlink *This, LPCWSTR frame)
{
  STD_HLINK *obj = hl_from_iface(This);
  LPWSTR copy = hl_strdup(frame);
  AcquireSRWLockExclusive(&obj->Lock);
  LPWSTR old = obj->TargetFrame;
  obj->TargetFrame = copy;
  obj->Dirty = TRUE;
  ReleaseSRWLockExclusive(&obj->Lock);
  hl_free(old);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE std_hlink_get_target_frame(
  IHlink *This, LPWSTR *out_frame)
{
  if (!out_frame) {
    return E_POINTER;
  }

  STD_HLINK *obj = hl_from_iface(This);
  AcquireSRWLockShared(&obj->Lock);
  *out_frame = obj->TargetFrame ? hl_costrdup(obj->TargetFrame) : nullptr;
  ReleaseSRWLockShared(&obj->Lock);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE std_hlink_get_misc_status(
  IHlink *This, DWORD *status)
{
  if (!status) {
    return E_POINTER;
  }

  *status = 0;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE std_hlink_navigate(
  IHlink *This, DWORD flags, IBindCtx *bc, IBindStatusCallback *bsc,
  IHlinkBrowseContext *browse)
{
  STD_HLINK *obj = hl_from_iface(This);
  IHlinkSite *site = nullptr;
  DWORD site_data = 0;

  AcquireSRWLockShared(&obj->Lock);
  site = obj->Site;
  site_data = obj->SiteData;
  if (site) {
    site->lpVtbl->AddRef(site);
  }
  ReleaseSRWLockShared(&obj->Lock);

  if (site) {
    HRESULT ready = site->lpVtbl->ReadyToNavigate(site, site_data, 0);
    if (FAILED(ready)) {
      site->lpVtbl->Release(site);
      return ready;
    }
  }

  IMoniker *mk = nullptr;
  LPWSTR loc = nullptr;
  std_hlink_get_moniker_ref(This, HLINKGETREF_ABSOLUTE, &mk, &loc);

  HRESULT hr = E_FAIL;
  if (mk) {
    IBindCtx *local_bc = bc;
    if (!local_bc) {
      hlink_ensure_ole32();
      if (g_pCreateBindCtx) {
        g_pCreateBindCtx(0, &local_bc);
      }
    }

    if (local_bc) {
      IHlinkTarget *target = nullptr;
      hr = mk->lpVtbl->BindToObject(
        mk, local_bc, nullptr, &IID_IHlinkTarget, (void **)&target);
      if (SUCCEEDED(hr) && target) {
        if (browse) {
          target->lpVtbl->SetBrowseContext(target, browse);
        }

        hr = target->lpVtbl->Navigate(target, flags, loc);
        target->lpVtbl->Release(target);
      }

      if (local_bc != bc) {
        local_bc->lpVtbl->Release(local_bc);
      }
    }
  }

  if (FAILED(hr)) {
    LPWSTR target_str = nullptr;
    std_hlink_get_string_ref(This, HLINKGETREF_ABSOLUTE, &target_str, nullptr);
    if (target_str && target_str[0]) {
      WCHAR full[2048];
      int n = 0;
      for (; target_str[n] && n < 2000; n++) {
        full[n] = target_str[n];
      }

      if (loc && loc[0]) {
        full[n++] = L'#';
        for (int i = 0; loc[i] && n < 2040; i++) {
          full[n++] = loc[i];
        }
      }

      full[n] = 0;
      HINSTANCE res = ShellExecuteW(
        nullptr, L"open", full, nullptr, nullptr, SW_SHOWNORMAL);
      hr = ((ULONG_PTR)res > 32) ? S_OK : E_FAIL;
    }

    hl_cofree(target_str);
  }

  if (SUCCEEDED(hr) && browse && mk) {
    LPWSTR fname = nullptr;
    std_hlink_get_friendly_name(This, 0, &fname);
    ULONG hlid = 0;
    browse->lpVtbl->OnNavigateHlink(browse, flags, mk, loc, fname, &hlid);
    hl_cofree(fname);
  }

  if (site) {
    site->lpVtbl->OnNavigationComplete(site, site_data, 0, hr, nullptr);
    site->lpVtbl->Release(site);
  }

  if (mk) {
    mk->lpVtbl->Release(mk);
  }

  hl_cofree(loc);
  return hr;
}

static HRESULT STDMETHODCALLTYPE std_hlink_set_params(
  IHlink *This, LPCWSTR params)
{
  STD_HLINK *obj = hl_from_iface(This);
  LPWSTR copy = hl_strdup(params);
  AcquireSRWLockExclusive(&obj->Lock);
  LPWSTR old = obj->AdditionalParams;
  obj->AdditionalParams = copy;
  obj->Dirty = TRUE;
  ReleaseSRWLockExclusive(&obj->Lock);
  hl_free(old);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE std_hlink_get_params(
  IHlink *This, LPWSTR *out_params)
{
  if (!out_params) {
    return E_POINTER;
  }

  STD_HLINK *obj = hl_from_iface(This);
  AcquireSRWLockShared(&obj->Lock);
  *out_params = obj->AdditionalParams
                  ? hl_costrdup(obj->AdditionalParams)
                  : nullptr;
  ReleaseSRWLockShared(&obj->Lock);
  return S_OK;
}

static const IHlinkVtbl g_std_hlink_vtbl = {
  std_hlink_qi,
  std_hlink_addref,
  std_hlink_release,
  std_hlink_set_site,
  std_hlink_get_site,
  std_hlink_set_moniker_ref,
  std_hlink_get_moniker_ref,
  std_hlink_set_string_ref,
  std_hlink_get_string_ref,
  std_hlink_set_friendly_name,
  std_hlink_get_friendly_name,
  std_hlink_set_target_frame,
  std_hlink_get_target_frame,
  std_hlink_get_misc_status,
  std_hlink_navigate,
  std_hlink_set_params,
  std_hlink_get_params,
};

/* IPersistStream on StdHlink */

static HRESULT STDMETHODCALLTYPE hl_ps_qi(
  IPersistStream *This, REFIID riid, void **ppv)
{
  return std_hlink_qi(&hl_from_persist(This)->Hlink, riid, ppv);
}

static ULONG STDMETHODCALLTYPE hl_ps_addref(IPersistStream *This)
{
  return std_hlink_addref(&hl_from_persist(This)->Hlink);
}

static ULONG STDMETHODCALLTYPE hl_ps_release(IPersistStream *This)
{
  return std_hlink_release(&hl_from_persist(This)->Hlink);
}

static HRESULT STDMETHODCALLTYPE hl_ps_get_clsid(
  IPersistStream *This, CLSID *clsid)
{
  if (!clsid) {
    return E_POINTER;
  }

  *clsid = CLSID_StdHlink;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE hl_ps_is_dirty(IPersistStream *This)
{
  STD_HLINK *obj = hl_from_persist(This);
  AcquireSRWLockShared(&obj->Lock);
  BOOL dirty = obj->Dirty;
  ReleaseSRWLockShared(&obj->Lock);
  return dirty ? S_OK : S_FALSE;
}

static HRESULT STDMETHODCALLTYPE hl_ps_load(
  IPersistStream *This, IStream *stm)
{
  if (!stm) {
    return E_INVALIDARG;
  }

  DWORD header[2] = {0, 0};
  ULONG got = 0;
  HRESULT hr = stm->lpVtbl->Read(stm, header, sizeof(header), &got);
  if (FAILED(hr) || got != sizeof(header)) {
    return FAILED(hr) ? hr : E_FAIL;
  }

  LPWSTR target = nullptr;
  LPWSTR loc = nullptr;
  LPWSTR fname = nullptr;
  LPWSTR frame = nullptr;
  LPWSTR params = nullptr;

  hr = hl_stream_read_str(stm, &target);
  if (SUCCEEDED(hr)) {
    hr = hl_stream_read_str(stm, &loc);
  }

  if (SUCCEEDED(hr)) {
    hr = hl_stream_read_str(stm, &fname);
  }

  if (SUCCEEDED(hr)) {
    hr = hl_stream_read_str(stm, &frame);
  }

  if (SUCCEEDED(hr)) {
    hr = hl_stream_read_str(stm, &params);
  }

  if (FAILED(hr)) {
    hl_free(target);
    hl_free(loc);
    hl_free(fname);
    hl_free(frame);
    hl_free(params);
    return hr;
  }

  STD_HLINK *obj = hl_from_persist(This);
  AcquireSRWLockExclusive(&obj->Lock);
  IMoniker *old_mk = obj->Moniker;
  obj->Moniker = nullptr;
  hl_free(obj->Target);
  hl_free(obj->Location);
  hl_free(obj->FriendlyName);
  hl_free(obj->TargetFrame);
  hl_free(obj->AdditionalParams);
  obj->Target = target;
  obj->Location = loc;
  obj->FriendlyName = fname;
  obj->TargetFrame = frame;
  obj->AdditionalParams = params;
  obj->Dirty = FALSE;
  ReleaseSRWLockExclusive(&obj->Lock);

  if (old_mk) {
    old_mk->lpVtbl->Release(old_mk);
  }

  return S_OK;
}

static HRESULT STDMETHODCALLTYPE hl_ps_save(
  IPersistStream *This, IStream *stm, BOOL clear_dirty)
{
  if (!stm) {
    return E_INVALIDARG;
  }

  STD_HLINK *obj = hl_from_persist(This);
  LPWSTR target = nullptr;
  LPWSTR loc = nullptr;
  std_hlink_get_string_ref(&obj->Hlink, HLINKGETREF_DEFAULT, &target, &loc);

  DWORD header[2] = {2u, 0u};
  if (target) {
    header[1] |= 0x01u;
  }

  if (loc) {
    header[1] |= 0x08u;
  }

  ULONG written = 0;
  HRESULT hr = stm->lpVtbl->Write(stm, header, sizeof(header), &written);
  if (SUCCEEDED(hr)) {
    hr = hl_stream_write_str(stm, target);
  }

  if (SUCCEEDED(hr)) {
    hr = hl_stream_write_str(stm, loc);
  }

  AcquireSRWLockShared(&obj->Lock);
  LPWSTR fname = hl_strdup(obj->FriendlyName);
  LPWSTR frame = hl_strdup(obj->TargetFrame);
  LPWSTR params = hl_strdup(obj->AdditionalParams);
  ReleaseSRWLockShared(&obj->Lock);

  if (SUCCEEDED(hr)) {
    hr = hl_stream_write_str(stm, fname);
  }

  if (SUCCEEDED(hr)) {
    hr = hl_stream_write_str(stm, frame);
  }

  if (SUCCEEDED(hr)) {
    hr = hl_stream_write_str(stm, params);
  }

  hl_cofree(target);
  hl_cofree(loc);
  hl_free(fname);
  hl_free(frame);
  hl_free(params);

  if (SUCCEEDED(hr) && clear_dirty) {
    AcquireSRWLockExclusive(&obj->Lock);
    obj->Dirty = FALSE;
    ReleaseSRWLockExclusive(&obj->Lock);
  }

  return hr;
}

static HRESULT STDMETHODCALLTYPE hl_ps_get_size_max(
  IPersistStream *This, ULARGE_INTEGER *size)
{
  if (!size) {
    return E_POINTER;
  }

  STD_HLINK *obj = hl_from_persist(This);
  ULONGLONG total = 8u + 5u * sizeof(ULONG);
  AcquireSRWLockShared(&obj->Lock);
  if (obj->Target) {
    total += ((ULONGLONG)lstrlenW(obj->Target) + 1u) * sizeof(WCHAR);
  }

  if (obj->Location) {
    total += ((ULONGLONG)lstrlenW(obj->Location) + 1u) * sizeof(WCHAR);
  }

  if (obj->FriendlyName) {
    total += ((ULONGLONG)lstrlenW(obj->FriendlyName) + 1u) * sizeof(WCHAR);
  }

  if (obj->TargetFrame) {
    total += ((ULONGLONG)lstrlenW(obj->TargetFrame) + 1u) * sizeof(WCHAR);
  }

  if (obj->AdditionalParams) {
    total += ((ULONGLONG)lstrlenW(obj->AdditionalParams) + 1u) * sizeof(WCHAR);
  }
  ReleaseSRWLockShared(&obj->Lock);

  size->QuadPart = total + 512u;
  return S_OK;
}

static const IPersistStreamVtbl g_hl_ps_vtbl = {
  hl_ps_qi,
  hl_ps_addref,
  hl_ps_release,
  hl_ps_get_clsid,
  hl_ps_is_dirty,
  hl_ps_load,
  hl_ps_save,
  hl_ps_get_size_max,
};

/* IDataObject on StdHlink */

static CLIPFORMAT hl_cf_hyperlink(void)
{
  static CLIPFORMAT cf;
  if (!cf) {
    cf = (CLIPFORMAT)RegisterClipboardFormatW(L"Hyperlink");
  }

  return cf;
}

static HRESULT STDMETHODCALLTYPE hl_do_qi(
  IDataObject *This, REFIID riid, void **ppv)
{
  return std_hlink_qi(&hl_from_data(This)->Hlink, riid, ppv);
}

static ULONG STDMETHODCALLTYPE hl_do_addref(IDataObject *This)
{
  return std_hlink_addref(&hl_from_data(This)->Hlink);
}

static ULONG STDMETHODCALLTYPE hl_do_release(IDataObject *This)
{
  return std_hlink_release(&hl_from_data(This)->Hlink);
}

static HRESULT STDMETHODCALLTYPE hl_do_get_data(
  IDataObject *This, FORMATETC *fmt, STGMEDIUM *med)
{
  if (!fmt || !med) {
    return E_INVALIDARG;
  }

  memset(med, 0, sizeof(*med));
  STD_HLINK *obj = hl_from_data(This);

  if (fmt->cfFormat == CF_UNICODETEXT && (fmt->tymed & TYMED_HGLOBAL)) {
    LPWSTR target = nullptr;
    LPWSTR loc = nullptr;
    std_hlink_get_string_ref(&obj->Hlink, HLINKGETREF_DEFAULT, &target, &loc);
    SIZE_T tlen = target ? (SIZE_T)lstrlenW(target) : 0;
    SIZE_T llen = loc ? (SIZE_T)lstrlenW(loc) : 0;
    SIZE_T total = tlen + (llen ? llen + 1 : 0) + 1;

    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, total * sizeof(WCHAR));
    if (!hg) {
      hl_cofree(target);
      hl_cofree(loc);
      return E_OUTOFMEMORY;
    }

    LPWSTR buf = (LPWSTR)GlobalLock(hg);
    if (buf) {
      if (tlen) {
        memcpy(buf, target, tlen * sizeof(WCHAR));
      }

      if (llen) {
        buf[tlen] = L'#';
        memcpy(buf + tlen + 1, loc, llen * sizeof(WCHAR));
        buf[tlen + 1 + llen] = 0;
      }
      else {
        buf[tlen] = 0;
      }

      GlobalUnlock(hg);
    }

    hl_cofree(target);
    hl_cofree(loc);
    med->tymed = TYMED_HGLOBAL;
    med->hGlobal = hg;
    return S_OK;
  }

  if (fmt->cfFormat == hl_cf_hyperlink() && (fmt->tymed & TYMED_ISTREAM)) {
    hlink_ensure_ole32();
    if (!g_pCreateStreamOnHGlobal) {
      return E_FAIL;
    }

    IStream *stm = nullptr;
    HRESULT hr = g_pCreateStreamOnHGlobal(nullptr, TRUE, &stm);
    if (FAILED(hr)) {
      return hr;
    }

    hr = hl_ps_save(&obj->Persist, stm, FALSE);
    if (FAILED(hr)) {
      stm->lpVtbl->Release(stm);
      return hr;
    }

    LARGE_INTEGER zero = {.QuadPart = 0};
    stm->lpVtbl->Seek(stm, zero, STREAM_SEEK_SET, nullptr);
    med->tymed = TYMED_ISTREAM;
    med->pstm = stm;
    return S_OK;
  }

  return DV_E_FORMATETC;
}

static HRESULT STDMETHODCALLTYPE hl_do_get_data_here(
  IDataObject *This, FORMATETC *fmt, STGMEDIUM *med)
{
  if (!fmt || !med) {
    return E_INVALIDARG;
  }

  if (fmt->cfFormat == hl_cf_hyperlink() && med->tymed == TYMED_ISTREAM &&
      med->pstm) {
    return hl_ps_save(&hl_from_data(This)->Persist, med->pstm, FALSE);
  }

  return DV_E_FORMATETC;
}

static HRESULT STDMETHODCALLTYPE hl_do_query_get_data(
  IDataObject *This, FORMATETC *fmt)
{
  if (!fmt) {
    return E_INVALIDARG;
  }

  if (fmt->cfFormat == CF_UNICODETEXT && (fmt->tymed & TYMED_HGLOBAL)) {
    return S_OK;
  }

  if (fmt->cfFormat == hl_cf_hyperlink() && (fmt->tymed & TYMED_ISTREAM)) {
    return S_OK;
  }

  return DV_E_FORMATETC;
}

static HRESULT STDMETHODCALLTYPE hl_do_canonical(
  IDataObject *This, FORMATETC *in, FORMATETC *out)
{
  if (!out) {
    return E_POINTER;
  }

  if (in) {
    *out = *in;
    out->ptd = nullptr;
  }

  return DATA_S_SAMEFORMATETC;
}

static HRESULT STDMETHODCALLTYPE hl_do_set_data(
  IDataObject *This, FORMATETC *fmt, STGMEDIUM *med, BOOL release)
{
  return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE hl_do_enum_fmt(
  IDataObject *This, DWORD dir, IEnumFORMATETC **out)
{
  if (!out) {
    return E_POINTER;
  }

  *out = nullptr;
  return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE hl_do_advise(
  IDataObject *This, FORMATETC *fmt, DWORD advf, IAdviseSink *sink,
  DWORD *conn)
{
  return OLE_E_ADVISENOTSUPPORTED;
}

static HRESULT STDMETHODCALLTYPE hl_do_unadvise(
  IDataObject *This, DWORD conn)
{
  return OLE_E_ADVISENOTSUPPORTED;
}

static HRESULT STDMETHODCALLTYPE hl_do_enum_advise(
  IDataObject *This, IEnumSTATDATA **out)
{
  if (out) {
    *out = nullptr;
  }

  return OLE_E_ADVISENOTSUPPORTED;
}

static const IDataObjectVtbl g_hl_do_vtbl = {
  hl_do_qi,
  hl_do_addref,
  hl_do_release,
  hl_do_get_data,
  hl_do_get_data_here,
  hl_do_query_get_data,
  hl_do_canonical,
  hl_do_set_data,
  hl_do_enum_fmt,
  hl_do_advise,
  hl_do_unadvise,
  hl_do_enum_advise,
};

static HRESULT std_hlink_create(REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }

  *ppv = nullptr;
  STD_HLINK *obj = hl_alloc(sizeof(*obj));
  if (!obj) {
    return E_OUTOFMEMORY;
  }

  obj->Hlink.lpVtbl = &g_std_hlink_vtbl;
  obj->Persist.lpVtbl = &g_hl_ps_vtbl;
  obj->Data.lpVtbl = &g_hl_do_vtbl;
  obj->Refs = 1;
  InitializeSRWLock(&obj->Lock);
  InterlockedIncrement(&g_hlink_objects);

  HRESULT hr = std_hlink_qi(&obj->Hlink, riid, ppv);
  std_hlink_release(&obj->Hlink);
  return hr;
}

/* --------------------------------------------------------------- BrowseCtx */

typedef struct HL_STACK_ITEM {
  ULONG Id;
  IMoniker *Moniker;
  LPWSTR Location;
  LPWSTR FriendlyName;
} HL_STACK_ITEM;

typedef struct HL_REG_ITEM {
  DWORD Cookie;
  IUnknown *Object;
  IMoniker *Moniker;
} HL_REG_ITEM;

typedef struct STD_BROWSE_CTX {
  IHlinkBrowseContext Iface;
  LONG Refs;
  SRWLOCK Lock;
  HLBWINFO Info;
  HL_STACK_ITEM *Stack;
  ULONG StackCount;
  ULONG StackCap;
  ULONG CurrentIdx;
  ULONG NextId;
  HL_REG_ITEM *Regs;
  ULONG RegCount;
  ULONG RegCap;
  DWORD NextCookie;
} STD_BROWSE_CTX;

typedef struct HL_ENUM_ITEMS {
  IEnumHLITEM Iface;
  LONG Refs;
  HLITEM *Items;
  ULONG Count;
  ULONG Index;
} HL_ENUM_ITEMS;

static HRESULT STDMETHODCALLTYPE enum_hl_qi(
  IEnumHLITEM *This, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }

  *ppv = nullptr;
  if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IEnumHLITEM)) {
    *ppv = This;
    InterlockedIncrement(&CONTAINING_RECORD(This, HL_ENUM_ITEMS, Iface)->Refs);
    return S_OK;
  }

  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE enum_hl_addref(IEnumHLITEM *This)
{
  return (ULONG)InterlockedIncrement(
    &CONTAINING_RECORD(This, HL_ENUM_ITEMS, Iface)->Refs);
}

static ULONG STDMETHODCALLTYPE enum_hl_release(IEnumHLITEM *This)
{
  HL_ENUM_ITEMS *en = CONTAINING_RECORD(This, HL_ENUM_ITEMS, Iface);
  LONG refs = InterlockedDecrement(&en->Refs);
  if (refs == 0) {
    for (ULONG i = 0; i < en->Count; i++) {
      hl_free(en->Items[i].pwzFriendlyName);
    }

    hl_free(en->Items);
    hl_free(en);
    InterlockedDecrement(&g_hlink_objects);
  }

  return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE enum_hl_next(
  IEnumHLITEM *This, ULONG celt, HLITEM *rgelt, ULONG *fetched)
{
  if (!rgelt) {
    return E_POINTER;
  }

  HL_ENUM_ITEMS *en = CONTAINING_RECORD(This, HL_ENUM_ITEMS, Iface);
  ULONG got = 0;
  while (got < celt && en->Index < en->Count) {
    rgelt[got].uHLID = en->Items[en->Index].uHLID;
    rgelt[got].pwzFriendlyName =
      hl_costrdup(en->Items[en->Index].pwzFriendlyName);
    en->Index++;
    got++;
  }

  if (fetched) {
    *fetched = got;
  }

  return got == celt ? S_OK : S_FALSE;
}

static HRESULT STDMETHODCALLTYPE enum_hl_skip(IEnumHLITEM *This, ULONG celt)
{
  HL_ENUM_ITEMS *en = CONTAINING_RECORD(This, HL_ENUM_ITEMS, Iface);
  if (en->Index + celt <= en->Count) {
    en->Index += celt;
    return S_OK;
  }

  en->Index = en->Count;
  return S_FALSE;
}

static HRESULT STDMETHODCALLTYPE enum_hl_reset(IEnumHLITEM *This)
{
  CONTAINING_RECORD(This, HL_ENUM_ITEMS, Iface)->Index = 0;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE enum_hl_clone(
  IEnumHLITEM *This, IEnumHLITEM **out)
{
  if (!out) {
    return E_POINTER;
  }

  *out = nullptr;
  HL_ENUM_ITEMS *src = CONTAINING_RECORD(This, HL_ENUM_ITEMS, Iface);
  HL_ENUM_ITEMS *dst = hl_alloc(sizeof(*dst));
  if (!dst) {
    return E_OUTOFMEMORY;
  }

  dst->Iface.lpVtbl = src->Iface.lpVtbl;
  dst->Refs = 1;
  dst->Count = src->Count;
  dst->Index = src->Index;
  if (src->Count) {
    dst->Items = hl_alloc(src->Count * sizeof(HLITEM));
    if (!dst->Items) {
      hl_free(dst);
      return E_OUTOFMEMORY;
    }

    for (ULONG i = 0; i < src->Count; i++) {
      dst->Items[i].uHLID = src->Items[i].uHLID;
      dst->Items[i].pwzFriendlyName = hl_strdup(src->Items[i].pwzFriendlyName);
    }
  }

  InterlockedIncrement(&g_hlink_objects);
  *out = &dst->Iface;
  return S_OK;
}

static const IEnumHLITEMVtbl g_enum_hl_vtbl = {
  enum_hl_qi,
  enum_hl_addref,
  enum_hl_release,
  enum_hl_next,
  enum_hl_skip,
  enum_hl_reset,
  enum_hl_clone,
};

static STD_BROWSE_CTX *bc_from_iface(IHlinkBrowseContext *p)
{
  return CONTAINING_RECORD(p, STD_BROWSE_CTX, Iface);
}

static BOOL bc_resolve_hlid_locked(
  STD_BROWSE_CTX *bc, ULONG hlid, ULONG *out_idx)
{
  if (!bc->StackCount) {
    return FALSE;
  }

  if (hlid == HLID_CURRENT) {
    if (bc->CurrentIdx < bc->StackCount) {
      *out_idx = bc->CurrentIdx;
      return TRUE;
    }

    return FALSE;
  }

  if (hlid == HLID_PREVIOUS) {
    if (bc->CurrentIdx > 0) {
      *out_idx = bc->CurrentIdx - 1;
      return TRUE;
    }

    return FALSE;
  }

  if (hlid == HLID_NEXT) {
    if (bc->CurrentIdx + 1 < bc->StackCount) {
      *out_idx = bc->CurrentIdx + 1;
      return TRUE;
    }

    return FALSE;
  }

  if (hlid == HLID_STACKBOTTOM) {
    *out_idx = 0;
    return TRUE;
  }

  if (hlid == HLID_STACKTOP) {
    *out_idx = bc->StackCount - 1;
    return TRUE;
  }

  for (ULONG i = 0; i < bc->StackCount; i++) {
    if (bc->Stack[i].Id == hlid) {
      *out_idx = i;
      return TRUE;
    }
  }

  return FALSE;
}

static void bc_clear_locked(STD_BROWSE_CTX *bc)
{
  for (ULONG i = 0; i < bc->StackCount; i++) {
    if (bc->Stack[i].Moniker) {
      bc->Stack[i].Moniker->lpVtbl->Release(bc->Stack[i].Moniker);
    }

    hl_free(bc->Stack[i].Location);
    hl_free(bc->Stack[i].FriendlyName);
  }

  hl_free(bc->Stack);
  bc->Stack = nullptr;
  bc->StackCount = 0;
  bc->StackCap = 0;
  bc->CurrentIdx = 0;

  for (ULONG i = 0; i < bc->RegCount; i++) {
    if (bc->Regs[i].Object) {
      bc->Regs[i].Object->lpVtbl->Release(bc->Regs[i].Object);
    }

    if (bc->Regs[i].Moniker) {
      bc->Regs[i].Moniker->lpVtbl->Release(bc->Regs[i].Moniker);
    }
  }

  hl_free(bc->Regs);
  bc->Regs = nullptr;
  bc->RegCount = 0;
  bc->RegCap = 0;
}

static HRESULT STDMETHODCALLTYPE bc_qi(
  IHlinkBrowseContext *This, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }

  *ppv = nullptr;
  if (IsEqualIID(riid, &IID_IUnknown) ||
      IsEqualIID(riid, &IID_IHlinkBrowseContext)) {
    *ppv = This;
    InterlockedIncrement(&bc_from_iface(This)->Refs);
    return S_OK;
  }

  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE bc_addref(IHlinkBrowseContext *This)
{
  return (ULONG)InterlockedIncrement(&bc_from_iface(This)->Refs);
}

static ULONG STDMETHODCALLTYPE bc_release(IHlinkBrowseContext *This)
{
  STD_BROWSE_CTX *bc = bc_from_iface(This);
  LONG refs = InterlockedDecrement(&bc->Refs);
  if (refs == 0) {
    bc_clear_locked(bc);
    hl_free(bc);
    InterlockedDecrement(&g_hlink_objects);
  }

  return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE bc_register(
  IHlinkBrowseContext *This, DWORD reserved, IUnknown *unk, IMoniker *mk,
  DWORD *cookie)
{
  if (!unk || !mk || !cookie) {
    return E_INVALIDARG;
  }

  STD_BROWSE_CTX *bc = bc_from_iface(This);
  AcquireSRWLockExclusive(&bc->Lock);
  if (bc->RegCount == bc->RegCap) {
    ULONG cap = bc->RegCap ? bc->RegCap * 2u : 8u;
    HL_REG_ITEM *arr = hl_alloc(cap * sizeof(*arr));
    if (!arr) {
      ReleaseSRWLockExclusive(&bc->Lock);
      return E_OUTOFMEMORY;
    }

    if (bc->Regs) {
      memcpy(arr, bc->Regs, bc->RegCount * sizeof(*arr));
      hl_free(bc->Regs);
    }

    bc->Regs = arr;
    bc->RegCap = cap;
  }

  DWORD id = ++bc->NextCookie;
  unk->lpVtbl->AddRef(unk);
  mk->lpVtbl->AddRef(mk);
  bc->Regs[bc->RegCount].Cookie = id;
  bc->Regs[bc->RegCount].Object = unk;
  bc->Regs[bc->RegCount].Moniker = mk;
  bc->RegCount++;
  *cookie = id;
  ReleaseSRWLockExclusive(&bc->Lock);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE bc_get_object(
  IHlinkBrowseContext *This, IMoniker *mk, BOOL bind_if_root, IUnknown **out)
{
  if (!mk || !out) {
    return E_INVALIDARG;
  }

  *out = nullptr;
  STD_BROWSE_CTX *bc = bc_from_iface(This);
  AcquireSRWLockShared(&bc->Lock);
  for (ULONG i = 0; i < bc->RegCount; i++) {
    if (bc->Regs[i].Moniker &&
        bc->Regs[i].Moniker->lpVtbl->IsEqual(bc->Regs[i].Moniker, mk) == S_OK) {
      *out = bc->Regs[i].Object;
      (*out)->lpVtbl->AddRef(*out);
      ReleaseSRWLockShared(&bc->Lock);
      return S_OK;
    }
  }
  ReleaseSRWLockShared(&bc->Lock);
  return MK_E_UNAVAILABLE;
}

static HRESULT STDMETHODCALLTYPE bc_revoke(
  IHlinkBrowseContext *This, DWORD cookie)
{
  STD_BROWSE_CTX *bc = bc_from_iface(This);
  IUnknown *old_unk = nullptr;
  IMoniker *old_mk = nullptr;

  AcquireSRWLockExclusive(&bc->Lock);
  for (ULONG i = 0; i < bc->RegCount; i++) {
    if (bc->Regs[i].Cookie == cookie) {
      old_unk = bc->Regs[i].Object;
      old_mk = bc->Regs[i].Moniker;
      bc->RegCount--;
      if (i < bc->RegCount) {
        bc->Regs[i] = bc->Regs[bc->RegCount];
      }

      break;
    }
  }
  ReleaseSRWLockExclusive(&bc->Lock);

  if (!old_unk && !old_mk) {
    return E_INVALIDARG;
  }

  if (old_unk) {
    old_unk->lpVtbl->Release(old_unk);
  }

  if (old_mk) {
    old_mk->lpVtbl->Release(old_mk);
  }

  return S_OK;
}

static HRESULT STDMETHODCALLTYPE bc_set_win_info(
  IHlinkBrowseContext *This, HLBWINFO *info)
{
  if (!info || info->cbSize < sizeof(HLBWINFO)) {
    return E_INVALIDARG;
  }

  STD_BROWSE_CTX *bc = bc_from_iface(This);
  AcquireSRWLockExclusive(&bc->Lock);
  bc->Info = *info;
  ReleaseSRWLockExclusive(&bc->Lock);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE bc_get_win_info(
  IHlinkBrowseContext *This, HLBWINFO *info)
{
  if (!info || info->cbSize < sizeof(HLBWINFO)) {
    return E_INVALIDARG;
  }

  STD_BROWSE_CTX *bc = bc_from_iface(This);
  AcquireSRWLockShared(&bc->Lock);
  *info = bc->Info;
  ReleaseSRWLockShared(&bc->Lock);
  return S_OK;
}

static HRESULT bc_push_item_locked(
  STD_BROWSE_CTX *bc, IMoniker *mk, LPCWSTR loc, LPCWSTR fname, ULONG *out_id)
{
  if (bc->StackCount == bc->StackCap) {
    ULONG cap = bc->StackCap ? bc->StackCap * 2u : 16u;
    HL_STACK_ITEM *arr = hl_alloc(cap * sizeof(*arr));
    if (!arr) {
      return E_OUTOFMEMORY;
    }

    if (bc->Stack) {
      memcpy(arr, bc->Stack, bc->StackCount * sizeof(*arr));
      hl_free(bc->Stack);
    }

    bc->Stack = arr;
    bc->StackCap = cap;
  }

  ULONG id = ++bc->NextId;
  if (mk) {
    mk->lpVtbl->AddRef(mk);
  }

  HL_STACK_ITEM *slot = &bc->Stack[bc->StackCount];
  slot->Id = id;
  slot->Moniker = mk;
  slot->Location = hl_strdup(loc);
  slot->FriendlyName = hl_strdup(fname);
  bc->CurrentIdx = bc->StackCount;
  bc->StackCount++;
  if (out_id) {
    *out_id = id;
  }

  return S_OK;
}

static HRESULT STDMETHODCALLTYPE bc_set_initial(
  IHlinkBrowseContext *This, IMoniker *mk, LPCWSTR loc, LPCWSTR fname)
{
  STD_BROWSE_CTX *bc = bc_from_iface(This);
  AcquireSRWLockExclusive(&bc->Lock);
  HRESULT hr = S_OK;
  if (bc->StackCount == 0) {
    hr = bc_push_item_locked(bc, mk, loc, fname, nullptr);
  }
  ReleaseSRWLockExclusive(&bc->Lock);
  return hr;
}

static HRESULT STDMETHODCALLTYPE bc_on_navigate(
  IHlinkBrowseContext *This, DWORD flags, IMoniker *mk, LPCWSTR loc,
  LPCWSTR fname, ULONG *out_id)
{
  STD_BROWSE_CTX *bc = bc_from_iface(This);
  AcquireSRWLockExclusive(&bc->Lock);

  if ((flags & HLNF_NAVIGATINGBACK) && bc->CurrentIdx > 0) {
    bc->CurrentIdx--;
    if (out_id) {
      *out_id = bc->Stack[bc->CurrentIdx].Id;
    }

    ReleaseSRWLockExclusive(&bc->Lock);
    return S_OK;
  }

  if ((flags & HLNF_NAVIGATINGFORWARD) && bc->CurrentIdx + 1 < bc->StackCount) {
    bc->CurrentIdx++;
    if (out_id) {
      *out_id = bc->Stack[bc->CurrentIdx].Id;
    }

    ReleaseSRWLockExclusive(&bc->Lock);
    return S_OK;
  }

  if (bc->StackCount && bc->CurrentIdx + 1 < bc->StackCount) {
    for (ULONG i = bc->CurrentIdx + 1; i < bc->StackCount; i++) {
      if (bc->Stack[i].Moniker) {
        bc->Stack[i].Moniker->lpVtbl->Release(bc->Stack[i].Moniker);
      }

      hl_free(bc->Stack[i].Location);
      hl_free(bc->Stack[i].FriendlyName);
    }

    bc->StackCount = bc->CurrentIdx + 1;
  }

  HRESULT hr = bc_push_item_locked(bc, mk, loc, fname, out_id);
  ReleaseSRWLockExclusive(&bc->Lock);
  return hr;
}

static HRESULT STDMETHODCALLTYPE bc_update_hlink(
  IHlinkBrowseContext *This, ULONG hlid, IMoniker *mk, LPCWSTR loc,
  LPCWSTR fname)
{
  STD_BROWSE_CTX *bc = bc_from_iface(This);
  IMoniker *old_mk = nullptr;
  LPWSTR old_loc = nullptr;
  LPWSTR old_name = nullptr;

  AcquireSRWLockExclusive(&bc->Lock);
  ULONG idx = 0;
  if (!bc_resolve_hlid_locked(bc, hlid, &idx)) {
    ReleaseSRWLockExclusive(&bc->Lock);
    return E_INVALIDARG;
  }

  if (mk) {
    mk->lpVtbl->AddRef(mk);
    old_mk = bc->Stack[idx].Moniker;
    bc->Stack[idx].Moniker = mk;
  }

  if (loc) {
    old_loc = bc->Stack[idx].Location;
    bc->Stack[idx].Location = hl_strdup(loc);
  }

  if (fname) {
    old_name = bc->Stack[idx].FriendlyName;
    bc->Stack[idx].FriendlyName = hl_strdup(fname);
  }
  ReleaseSRWLockExclusive(&bc->Lock);

  if (old_mk) {
    old_mk->lpVtbl->Release(old_mk);
  }

  hl_free(old_loc);
  hl_free(old_name);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE bc_enum_stack(
  IHlinkBrowseContext *This, DWORD reserved, DWORD fname_flags,
  IEnumHLITEM **out)
{
  if (!out) {
    return E_POINTER;
  }

  *out = nullptr;
  STD_BROWSE_CTX *bc = bc_from_iface(This);
  HL_ENUM_ITEMS *en = hl_alloc(sizeof(*en));
  if (!en) {
    return E_OUTOFMEMORY;
  }

  en->Iface.lpVtbl = &g_enum_hl_vtbl;
  en->Refs = 1;

  AcquireSRWLockShared(&bc->Lock);
  if (bc->StackCount) {
    en->Items = hl_alloc(bc->StackCount * sizeof(HLITEM));
    if (!en->Items) {
      ReleaseSRWLockShared(&bc->Lock);
      hl_free(en);
      return E_OUTOFMEMORY;
    }

    en->Count = bc->StackCount;
    for (ULONG i = 0; i < bc->StackCount; i++) {
      en->Items[i].uHLID = bc->Stack[i].Id;
      en->Items[i].pwzFriendlyName = hl_strdup(bc->Stack[i].FriendlyName);
    }
  }
  ReleaseSRWLockShared(&bc->Lock);

  InterlockedIncrement(&g_hlink_objects);
  *out = &en->Iface;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE bc_query_hlink(
  IHlinkBrowseContext *This, DWORD flags, ULONG hlid)
{
  STD_BROWSE_CTX *bc = bc_from_iface(This);
  AcquireSRWLockShared(&bc->Lock);
  ULONG idx = 0;
  BOOL valid = bc_resolve_hlid_locked(bc, hlid, &idx);
  BOOL current = valid && (idx == bc->CurrentIdx);
  ReleaseSRWLockShared(&bc->Lock);

  if (!valid) {
    return S_FALSE;
  }

  if ((flags & HLQF_ISCURRENT) && !current) {
    return S_FALSE;
  }

  return S_OK;
}

static HRESULT STDMETHODCALLTYPE bc_get_hlink(
  IHlinkBrowseContext *This, ULONG hlid, IHlink **out)
{
  if (!out) {
    return E_POINTER;
  }

  *out = nullptr;
  STD_BROWSE_CTX *bc = bc_from_iface(This);
  IMoniker *mk = nullptr;
  LPWSTR loc = nullptr;
  LPWSTR fname = nullptr;

  AcquireSRWLockShared(&bc->Lock);
  ULONG idx = 0;
  if (!bc_resolve_hlid_locked(bc, hlid, &idx)) {
    ReleaseSRWLockShared(&bc->Lock);
    return E_FAIL;
  }

  mk = bc->Stack[idx].Moniker;
  if (mk) {
    mk->lpVtbl->AddRef(mk);
  }

  loc = hl_strdup(bc->Stack[idx].Location);
  fname = hl_strdup(bc->Stack[idx].FriendlyName);
  ReleaseSRWLockShared(&bc->Lock);

  HRESULT hr = HlinkCreateFromMoniker(
    mk, loc, fname, nullptr, 0, nullptr, &IID_IHlink, (void **)out);
  if (mk) {
    mk->lpVtbl->Release(mk);
  }

  hl_free(loc);
  hl_free(fname);
  return hr;
}

static HRESULT STDMETHODCALLTYPE bc_set_current(
  IHlinkBrowseContext *This, ULONG hlid)
{
  STD_BROWSE_CTX *bc = bc_from_iface(This);
  AcquireSRWLockExclusive(&bc->Lock);
  ULONG idx = 0;
  BOOL ok = bc_resolve_hlid_locked(bc, hlid, &idx);
  if (ok) {
    bc->CurrentIdx = idx;
  }
  ReleaseSRWLockExclusive(&bc->Lock);
  return ok ? S_OK : E_INVALIDARG;
}

static HRESULT std_browse_ctx_create(REFIID riid, void **ppv);

static HRESULT STDMETHODCALLTYPE bc_clone(
  IHlinkBrowseContext *This, IUnknown *outer, REFIID riid, IUnknown **out)
{
  if (!out) {
    return E_POINTER;
  }

  *out = nullptr;
  if (outer) {
    return CLASS_E_NOAGGREGATION;
  }

  IHlinkBrowseContext *clone = nullptr;
  HRESULT hr = std_browse_ctx_create(&IID_IHlinkBrowseContext, (void **)&clone);
  if (FAILED(hr)) {
    return hr;
  }

  STD_BROWSE_CTX *src = bc_from_iface(This);
  STD_BROWSE_CTX *dst = bc_from_iface(clone);
  AcquireSRWLockShared(&src->Lock);
  dst->Info = src->Info;
  for (ULONG i = 0; i < src->StackCount; i++) {
    bc_push_item_locked(
      dst, src->Stack[i].Moniker, src->Stack[i].Location,
      src->Stack[i].FriendlyName, nullptr);
  }

  dst->CurrentIdx = src->CurrentIdx;
  ReleaseSRWLockShared(&src->Lock);

  hr = clone->lpVtbl->QueryInterface(clone, riid, (void **)out);
  clone->lpVtbl->Release(clone);
  return hr;
}

static HRESULT STDMETHODCALLTYPE bc_close(
  IHlinkBrowseContext *This, DWORD reserved)
{
  STD_BROWSE_CTX *bc = bc_from_iface(This);
  AcquireSRWLockExclusive(&bc->Lock);
  bc_clear_locked(bc);
  ReleaseSRWLockExclusive(&bc->Lock);
  return S_OK;
}

static const IHlinkBrowseContextVtbl g_browse_ctx_vtbl = {
  bc_qi,
  bc_addref,
  bc_release,
  bc_register,
  bc_get_object,
  bc_revoke,
  bc_set_win_info,
  bc_get_win_info,
  bc_set_initial,
  bc_on_navigate,
  bc_update_hlink,
  bc_enum_stack,
  bc_query_hlink,
  bc_get_hlink,
  bc_set_current,
  bc_clone,
  bc_close,
};

static HRESULT std_browse_ctx_create(REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }

  *ppv = nullptr;
  STD_BROWSE_CTX *bc = hl_alloc(sizeof(*bc));
  if (!bc) {
    return E_OUTOFMEMORY;
  }

  bc->Iface.lpVtbl = &g_browse_ctx_vtbl;
  bc->Refs = 1;
  bc->Info.cbSize = sizeof(HLBWINFO);
  InitializeSRWLock(&bc->Lock);
  InterlockedIncrement(&g_hlink_objects);

  HRESULT hr = bc_qi(&bc->Iface, riid, ppv);
  bc_release(&bc->Iface);
  return hr;
}

/* ------------------------------------------------------------------ ExtSvc */

typedef struct EXT_SERVICES {
  IExtensionServices Ext;
  IAuthenticate Auth;
  IHttpNegotiate Http;
  LONG Refs;
  SRWLOCK Lock;
  HWND Hwnd;
  LPWSTR Headers;
  LPWSTR Username;
  LPWSTR Password;
} EXT_SERVICES;

static HRESULT STDMETHODCALLTYPE ext_qi(
  IExtensionServices *This, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }

  *ppv = nullptr;
  EXT_SERVICES *svc = CONTAINING_RECORD(This, EXT_SERVICES, Ext);
  if (IsEqualIID(riid, &IID_IUnknown) ||
      IsEqualIID(riid, &IID_IExtensionServices)) {
    *ppv = &svc->Ext;
  }
  else if (IsEqualIID(riid, &IID_IAuthenticate)) {
    *ppv = &svc->Auth;
  }
  else if (IsEqualIID(riid, &IID_IHttpNegotiate)) {
    *ppv = &svc->Http;
  }
  else {
    return E_NOINTERFACE;
  }

  InterlockedIncrement(&svc->Refs);
  return S_OK;
}

static ULONG STDMETHODCALLTYPE ext_addref(IExtensionServices *This)
{
  return (ULONG)InterlockedIncrement(
    &CONTAINING_RECORD(This, EXT_SERVICES, Ext)->Refs);
}

static ULONG STDMETHODCALLTYPE ext_release(IExtensionServices *This)
{
  EXT_SERVICES *svc = CONTAINING_RECORD(This, EXT_SERVICES, Ext);
  LONG refs = InterlockedDecrement(&svc->Refs);
  if (refs == 0) {
    hl_free(svc->Headers);
    hl_free(svc->Username);
    hl_free(svc->Password);
    hl_free(svc);
    InterlockedDecrement(&g_hlink_objects);
  }

  return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE ext_set_headers(
  IExtensionServices *This, LPCWSTR headers)
{
  EXT_SERVICES *svc = CONTAINING_RECORD(This, EXT_SERVICES, Ext);
  LPWSTR copy = hl_strdup(headers);
  AcquireSRWLockExclusive(&svc->Lock);
  LPWSTR old = svc->Headers;
  svc->Headers = copy;
  ReleaseSRWLockExclusive(&svc->Lock);
  hl_free(old);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE ext_set_auth(
  IExtensionServices *This, HWND hwnd, LPCWSTR user, LPCWSTR pass)
{
  EXT_SERVICES *svc = CONTAINING_RECORD(This, EXT_SERVICES, Ext);
  LPWSTR ucopy = hl_strdup(user);
  LPWSTR pcopy = hl_strdup(pass);
  AcquireSRWLockExclusive(&svc->Lock);
  LPWSTR old_u = svc->Username;
  LPWSTR old_p = svc->Password;
  svc->Hwnd = hwnd;
  svc->Username = ucopy;
  svc->Password = pcopy;
  ReleaseSRWLockExclusive(&svc->Lock);
  hl_free(old_u);
  hl_free(old_p);
  return S_OK;
}

static const IExtensionServicesVtbl g_ext_vtbl = {
  ext_qi,
  ext_addref,
  ext_release,
  ext_set_headers,
  ext_set_auth,
};

static HRESULT STDMETHODCALLTYPE auth_qi(
  IAuthenticate *This, REFIID riid, void **ppv)
{
  return ext_qi(&CONTAINING_RECORD(This, EXT_SERVICES, Auth)->Ext, riid, ppv);
}

static ULONG STDMETHODCALLTYPE auth_addref(IAuthenticate *This)
{
  return ext_addref(&CONTAINING_RECORD(This, EXT_SERVICES, Auth)->Ext);
}

static ULONG STDMETHODCALLTYPE auth_release(IAuthenticate *This)
{
  return ext_release(&CONTAINING_RECORD(This, EXT_SERVICES, Auth)->Ext);
}

static HRESULT STDMETHODCALLTYPE auth_authenticate(
  IAuthenticate *This, HWND *hwnd, LPWSTR *user, LPWSTR *pass)
{
  if (!hwnd || !user || !pass) {
    return E_INVALIDARG;
  }

  EXT_SERVICES *svc = CONTAINING_RECORD(This, EXT_SERVICES, Auth);
  AcquireSRWLockShared(&svc->Lock);
  *hwnd = svc->Hwnd;
  *user = svc->Username ? hl_costrdup(svc->Username) : nullptr;
  *pass = svc->Password ? hl_costrdup(svc->Password) : nullptr;
  ReleaseSRWLockShared(&svc->Lock);
  return S_OK;
}

static const IAuthenticateVtbl g_auth_vtbl = {
  auth_qi,
  auth_addref,
  auth_release,
  auth_authenticate,
};

static HRESULT STDMETHODCALLTYPE http_qi(
  IHttpNegotiate *This, REFIID riid, void **ppv)
{
  return ext_qi(&CONTAINING_RECORD(This, EXT_SERVICES, Http)->Ext, riid, ppv);
}

static ULONG STDMETHODCALLTYPE http_addref(IHttpNegotiate *This)
{
  return ext_addref(&CONTAINING_RECORD(This, EXT_SERVICES, Http)->Ext);
}

static ULONG STDMETHODCALLTYPE http_release(IHttpNegotiate *This)
{
  return ext_release(&CONTAINING_RECORD(This, EXT_SERVICES, Http)->Ext);
}

static HRESULT STDMETHODCALLTYPE http_begin(
  IHttpNegotiate *This, LPCWSTR url, LPCWSTR headers, DWORD reserved,
  LPWSTR *out_headers)
{
  if (!out_headers) {
    return E_INVALIDARG;
  }

  EXT_SERVICES *svc = CONTAINING_RECORD(This, EXT_SERVICES, Http);
  AcquireSRWLockShared(&svc->Lock);
  *out_headers = svc->Headers ? hl_costrdup(svc->Headers) : nullptr;
  ReleaseSRWLockShared(&svc->Lock);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE http_response(
  IHttpNegotiate *This, DWORD code, LPCWSTR resp_headers, LPCWSTR req_headers,
  LPWSTR *out_headers)
{
  if (out_headers) {
    *out_headers = nullptr;
  }

  return S_OK;
}

static const IHttpNegotiateVtbl g_http_vtbl = {
  http_qi,
  http_addref,
  http_release,
  http_begin,
  http_response,
};

/* ------------------------------------------------------------------ Factory */

typedef struct HLINK_CF {
  IClassFactory Iface;
  BOOL IsBrowseCtx;
} HLINK_CF;

static HRESULT STDMETHODCALLTYPE cf_qi(
  IClassFactory *This, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }

  *ppv = nullptr;
  if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IClassFactory)) {
    *ppv = This;
    return S_OK;
  }

  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE cf_addref(IClassFactory *This)
{
  return 2;
}

static ULONG STDMETHODCALLTYPE cf_release(IClassFactory *This)
{
  return 1;
}

static HRESULT STDMETHODCALLTYPE cf_create(
  IClassFactory *This, IUnknown *outer, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }

  *ppv = nullptr;
  if (outer) {
    return CLASS_E_NOAGGREGATION;
  }

  HLINK_CF *cf = CONTAINING_RECORD(This, HLINK_CF, Iface);
  if (cf->IsBrowseCtx) {
    return std_browse_ctx_create(riid, ppv);
  }

  return std_hlink_create(riid, ppv);
}

static HRESULT STDMETHODCALLTYPE cf_lock(IClassFactory *This, BOOL lock)
{
  if (lock) {
    InterlockedIncrement(&g_hlink_locks);
  }
  else {
    InterlockedDecrement(&g_hlink_locks);
  }

  return S_OK;
}

static const IClassFactoryVtbl g_cf_vtbl = {
  cf_qi,
  cf_addref,
  cf_release,
  cf_create,
  cf_lock,
};

static HLINK_CF g_cf_hlink = {{&g_cf_vtbl}, FALSE};
static HLINK_CF g_cf_browse = {{&g_cf_vtbl}, TRUE};

/* ------------------------------------------------------------------ Reg */

static HRESULT hl_reg_set_str(LPCWSTR key_path, LPCWSTR val_name, LPCWSTR data)
{
  UNICODE_STRING kn;
  RtlInitUnicodeString(&kn, key_path);
  OBJECT_ATTRIBUTES oa;
  InitializeObjectAttributes(&oa, &kn, OBJ_CASE_INSENSITIVE, nullptr, nullptr);

  HANDLE hk = nullptr;
  ULONG disp = 0;
  NTSTATUS st = NtCreateKey(&hk, 0x20006u, &oa, 0, nullptr, 0, &disp);
  if (!NT_SUCCESS(st)) {
    return E_ACCESSDENIED;
  }

  UNICODE_STRING vn;
  RtlInitUnicodeString(&vn, val_name ? val_name : L"");
  ULONG cb = (ULONG)((lstrlenW(data) + 1) * sizeof(WCHAR));
  st = NtSetValueKey(hk, &vn, 0, REG_SZ, (PVOID)data, cb);
  NtClose(hk);
  return NT_SUCCESS(st) ? S_OK : E_FAIL;
}

static void hl_reg_delete_key(LPCWSTR key_path)
{
  UNICODE_STRING kn;
  RtlInitUnicodeString(&kn, key_path);
  OBJECT_ATTRIBUTES oa;
  InitializeObjectAttributes(&oa, &kn, OBJ_CASE_INSENSITIVE, nullptr, nullptr);

  HANDLE hk = nullptr;
  if (NT_SUCCESS(NtOpenKey(&hk, 0x10000u, &oa))) {
    NtDeleteKey(hk);
    NtClose(hk);
  }
}

/* ------------------------------------------------------------------ Exports */

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, PVOID reserved)
{
  if (reason == DLL_PROCESS_ATTACH) {
    g_hlink_module = instance;
    DisableThreadLibraryCalls(instance);
  }
  else if (reason == DLL_PROCESS_DETACH && !reserved) {
    for (int i = 0; i < 3; i++) {
      hl_free(g_special_refs[i]);
      g_special_refs[i] = nullptr;
    }
  }

  return TRUE;
}

HRESULT WINAPI DllCanUnloadNow(void)
{
  LONG objs = InterlockedCompareExchange(&g_hlink_objects, 0, 0);
  LONG locks = InterlockedCompareExchange(&g_hlink_locks, 0, 0);
  return (objs == 0 && locks == 0) ? S_OK : S_FALSE;
}

HRESULT WINAPI DllGetClassObject(
  REFCLSID clsid, REFIID riid, void **object)
{
  if (!object) {
    return E_POINTER;
  }

  *object = nullptr;
  if (!clsid || !riid) {
    return E_INVALIDARG;
  }

  if (IsEqualCLSID(clsid, &CLSID_StdHlink)) {
    return cf_qi(&g_cf_hlink.Iface, riid, object);
  }

  if (IsEqualCLSID(clsid, &CLSID_StdHlinkBrowseContext)) {
    return cf_qi(&g_cf_browse.Iface, riid, object);
  }

  return CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI DllRegisterServer(void)
{
  WCHAR dll_path[260];
  DWORD len = GetModuleFileNameW(g_hlink_module, dll_path, 260);
  if (!len || len >= 260) {
    lstrcpyW(dll_path, L"hlink.dll");
  }

  static const WCHAR k1[] =
    L"\\Registry\\Machine\\SOFTWARE\\Classes\\CLSID\\"
    L"{79EAC9D0-BAF9-11CE-8C82-00AA004BA90B}";
  static const WCHAR k1_ip[] =
    L"\\Registry\\Machine\\SOFTWARE\\Classes\\CLSID\\"
    L"{79EAC9D0-BAF9-11CE-8C82-00AA004BA90B}\\InprocServer32";
  static const WCHAR k2[] =
    L"\\Registry\\Machine\\SOFTWARE\\Classes\\CLSID\\"
    L"{79EAC9D1-BAF9-11CE-8C82-00AA004BA90B}";
  static const WCHAR k2_ip[] =
    L"\\Registry\\Machine\\SOFTWARE\\Classes\\CLSID\\"
    L"{79EAC9D1-BAF9-11CE-8C82-00AA004BA90B}\\InprocServer32";

  hl_reg_set_str(k1, nullptr, L"StdHlink");
  hl_reg_set_str(k1_ip, nullptr, dll_path);
  hl_reg_set_str(k1_ip, L"ThreadingModel", L"Apartment");

  hl_reg_set_str(k2, nullptr, L"StdHlinkBrowseContext");
  hl_reg_set_str(k2_ip, nullptr, dll_path);
  hl_reg_set_str(k2_ip, L"ThreadingModel", L"Apartment");
  return S_OK;
}

HRESULT WINAPI DllUnregisterServer(void)
{
  hl_reg_delete_key(
    L"\\Registry\\Machine\\SOFTWARE\\Classes\\CLSID\\"
    L"{79EAC9D0-BAF9-11CE-8C82-00AA004BA90B}\\InprocServer32");
  hl_reg_delete_key(
    L"\\Registry\\Machine\\SOFTWARE\\Classes\\CLSID\\"
    L"{79EAC9D0-BAF9-11CE-8C82-00AA004BA90B}");
  hl_reg_delete_key(
    L"\\Registry\\Machine\\SOFTWARE\\Classes\\CLSID\\"
    L"{79EAC9D1-BAF9-11CE-8C82-00AA004BA90B}\\InprocServer32");
  hl_reg_delete_key(
    L"\\Registry\\Machine\\SOFTWARE\\Classes\\CLSID\\"
    L"{79EAC9D1-BAF9-11CE-8C82-00AA004BA90B}");
  return S_OK;
}

HRESULT WINAPI HlinkCreateFromMoniker(
  IMoniker *pimkTrgt, LPCWSTR pwzLocation, LPCWSTR pwzFriendlyName,
  IHlinkSite *pihlsite, DWORD dwSiteData, IUnknown *piunkOuter, REFIID riid,
  void **ppvObj)
{
  if (!ppvObj) {
    return E_POINTER;
  }

  *ppvObj = nullptr;
  if (piunkOuter) {
    return CLASS_E_NOAGGREGATION;
  }

  IHlink *hl = nullptr;
  HRESULT hr = std_hlink_create(&IID_IHlink, (void **)&hl);
  if (FAILED(hr)) {
    return hr;
  }

  if (pihlsite) {
    hl->lpVtbl->SetHlinkSite(hl, pihlsite, dwSiteData);
  }

  DWORD setf = 0;
  if (pimkTrgt) {
    setf |= HLINKSETF_TARGET;
  }

  if (pwzLocation) {
    setf |= HLINKSETF_LOCATION;
  }

  if (setf) {
    hl->lpVtbl->SetMonikerReference(hl, setf, pimkTrgt, pwzLocation);
  }

  if (pwzFriendlyName) {
    hl->lpVtbl->SetFriendlyName(hl, pwzFriendlyName);
  }

  hr = hl->lpVtbl->QueryInterface(hl, riid, ppvObj);
  hl->lpVtbl->Release(hl);
  return hr;
}

HRESULT WINAPI HlinkCreateFromString(
  LPCWSTR pwzTarget, LPCWSTR pwzLocation, LPCWSTR pwzFriendlyName,
  IHlinkSite *pihlsite, DWORD dwSiteData, IUnknown *piunkOuter, REFIID riid,
  void **ppvObj)
{
  if (!ppvObj) {
    return E_POINTER;
  }

  *ppvObj = nullptr;
  if (piunkOuter) {
    return CLASS_E_NOAGGREGATION;
  }

  IHlink *hl = nullptr;
  HRESULT hr = std_hlink_create(&IID_IHlink, (void **)&hl);
  if (FAILED(hr)) {
    return hr;
  }

  if (pihlsite) {
    hl->lpVtbl->SetHlinkSite(hl, pihlsite, dwSiteData);
  }

  DWORD setf = 0;
  if (pwzTarget) {
    setf |= HLINKSETF_TARGET;
  }

  if (pwzLocation) {
    setf |= HLINKSETF_LOCATION;
  }

  if (setf) {
    hl->lpVtbl->SetStringReference(hl, setf, pwzTarget, pwzLocation);
  }

  if (pwzFriendlyName) {
    hl->lpVtbl->SetFriendlyName(hl, pwzFriendlyName);
  }

  hr = hl->lpVtbl->QueryInterface(hl, riid, ppvObj);
  hl->lpVtbl->Release(hl);
  return hr;
}

HRESULT WINAPI HlinkQueryCreateFromData(IDataObject *piDataObj)
{
  if (!piDataObj) {
    return E_INVALIDARG;
  }

  FORMATETC fmt;
  memset(&fmt, 0, sizeof(fmt));
  fmt.dwAspect = DVASPECT_CONTENT;
  fmt.lindex = -1;

  fmt.cfFormat = hl_cf_hyperlink();
  fmt.tymed = TYMED_ISTREAM;
  if (piDataObj->lpVtbl->QueryGetData(piDataObj, &fmt) == S_OK) {
    return S_OK;
  }

  fmt.cfFormat = CF_UNICODETEXT;
  fmt.tymed = TYMED_HGLOBAL;
  if (piDataObj->lpVtbl->QueryGetData(piDataObj, &fmt) == S_OK) {
    return S_OK;
  }

  return S_FALSE;
}

HRESULT WINAPI HlinkCreateFromData(
  IDataObject *piDataObj, IHlinkSite *pihlsite, DWORD dwSiteData,
  IUnknown *piunkOuter, REFIID riid, void **ppvObj)
{
  if (!ppvObj) {
    return E_POINTER;
  }

  *ppvObj = nullptr;
  if (!piDataObj) {
    return E_INVALIDARG;
  }

  if (piunkOuter) {
    return CLASS_E_NOAGGREGATION;
  }

  FORMATETC fmt;
  STGMEDIUM med;
  memset(&fmt, 0, sizeof(fmt));
  memset(&med, 0, sizeof(med));
  fmt.dwAspect = DVASPECT_CONTENT;
  fmt.lindex = -1;
  fmt.cfFormat = hl_cf_hyperlink();
  fmt.tymed = TYMED_ISTREAM;

  if (SUCCEEDED(piDataObj->lpVtbl->GetData(piDataObj, &fmt, &med)) &&
      med.tymed == TYMED_ISTREAM && med.pstm) {
    IHlink *hl = nullptr;
    HRESULT hr = std_hlink_create(&IID_IHlink, (void **)&hl);
    if (SUCCEEDED(hr)) {
      IPersistStream *ps = nullptr;
      if (SUCCEEDED(hl->lpVtbl->QueryInterface(
            hl, &IID_IPersistStream, (void **)&ps))) {
        hr = ps->lpVtbl->Load(ps, med.pstm);
        ps->lpVtbl->Release(ps);
      }

      if (SUCCEEDED(hr) && pihlsite) {
        hl->lpVtbl->SetHlinkSite(hl, pihlsite, dwSiteData);
      }

      if (SUCCEEDED(hr)) {
        hr = hl->lpVtbl->QueryInterface(hl, riid, ppvObj);
      }

      hl->lpVtbl->Release(hl);
    }

    hlink_ensure_ole32();
    if (g_pReleaseStgMedium) {
      g_pReleaseStgMedium(&med);
    }
    else {
      med.pstm->lpVtbl->Release(med.pstm);
    }

    return hr;
  }

  fmt.cfFormat = CF_UNICODETEXT;
  fmt.tymed = TYMED_HGLOBAL;
  if (SUCCEEDED(piDataObj->lpVtbl->GetData(piDataObj, &fmt, &med)) &&
      med.tymed == TYMED_HGLOBAL && med.hGlobal) {
    LPCWSTR text = (LPCWSTR)GlobalLock(med.hGlobal);
    HRESULT hr = E_FAIL;
    if (text) {
      LPCWSTR hash = nullptr;
      for (LPCWSTR p = text; *p; p++) {
        if (*p == L'#') {
          hash = p;
          break;
        }
      }

      if (hash) {
        WCHAR tbuf[512];
        SIZE_T n = (SIZE_T)(hash - text);
        if (n >= 512) {
          n = 511;
        }

        memcpy(tbuf, text, n * sizeof(WCHAR));
        tbuf[n] = 0;
        hr = HlinkCreateFromString(
          tbuf, hash + 1, nullptr, pihlsite, dwSiteData, nullptr, riid, ppvObj);
      }
      else {
        hr = HlinkCreateFromString(
          text, nullptr, nullptr, pihlsite, dwSiteData, nullptr, riid, ppvObj);
      }

      GlobalUnlock(med.hGlobal);
    }

    hlink_ensure_ole32();
    if (g_pReleaseStgMedium) {
      g_pReleaseStgMedium(&med);
    }
    else {
      GlobalFree(med.hGlobal);
    }

    return hr;
  }

  return DV_E_FORMATETC;
}

HRESULT WINAPI HlinkCreateBrowseContext(
  IUnknown *piunkOuter, REFIID riid, void **ppvObj)
{
  if (!ppvObj) {
    return E_POINTER;
  }

  *ppvObj = nullptr;
  if (piunkOuter) {
    return CLASS_E_NOAGGREGATION;
  }

  return std_browse_ctx_create(riid, ppvObj);
}

HRESULT WINAPI HlinkClone(
  IHlink *pihl, REFIID riid, IHlinkSite *pihlsiteForClone, DWORD dwSiteData,
  void **ppvObj)
{
  if (!pihl || !ppvObj) {
    return E_INVALIDARG;
  }

  *ppvObj = nullptr;
  IMoniker *mk = nullptr;
  LPWSTR target = nullptr;
  LPWSTR loc = nullptr;
  LPWSTR fname = nullptr;
  LPWSTR frame = nullptr;
  LPWSTR params = nullptr;

  pihl->lpVtbl->GetMonikerReference(pihl, HLINKGETREF_DEFAULT, &mk, &loc);
  if (!mk) {
    pihl->lpVtbl->GetStringReference(
      pihl, HLINKGETREF_DEFAULT, &target, nullptr);
  }

  pihl->lpVtbl->GetFriendlyName(pihl, 0, &fname);
  pihl->lpVtbl->GetTargetFrameName(pihl, &frame);
  pihl->lpVtbl->GetAdditionalParams(pihl, &params);

  IHlink *clone = nullptr;
  HRESULT hr = mk
                 ? HlinkCreateFromMoniker(
                     mk, loc, fname, pihlsiteForClone, dwSiteData, nullptr,
                     &IID_IHlink, (void **)&clone)
                 : HlinkCreateFromString(
                     target, loc, fname, pihlsiteForClone, dwSiteData, nullptr,
                     &IID_IHlink, (void **)&clone);
  if (SUCCEEDED(hr) && clone) {
    if (frame) {
      clone->lpVtbl->SetTargetFrameName(clone, frame);
    }

    if (params) {
      clone->lpVtbl->SetAdditionalParams(clone, params);
    }

    hr = clone->lpVtbl->QueryInterface(clone, riid, ppvObj);
    clone->lpVtbl->Release(clone);
  }

  if (mk) {
    mk->lpVtbl->Release(mk);
  }

  hl_cofree(target);
  hl_cofree(loc);
  hl_cofree(fname);
  hl_cofree(frame);
  hl_cofree(params);
  return hr;
}

HRESULT WINAPI HlinkNavigateToStringReference(
  LPCWSTR target, LPCWSTR location, IHlinkSite *site, DWORD site_data,
  IHlinkFrame *frame, DWORD flags, IBindCtx *context,
  IBindStatusCallback *callback, IHlinkBrowseContext *browse_context)
{
  if (!target && !location) {
    return E_INVALIDARG;
  }

  IHlink *hl = nullptr;
  HRESULT hr = HlinkCreateFromString(
    target, location, nullptr, site, site_data, nullptr, &IID_IHlink,
    (void **)&hl);
  if (FAILED(hr)) {
    return hr;
  }

  if (frame) {
    hr = frame->lpVtbl->Navigate(frame, flags, context, callback, hl);
  }
  else {
    hr = hl->lpVtbl->Navigate(hl, flags, context, callback, browse_context);
  }

  hl->lpVtbl->Release(hl);
  return hr;
}

HRESULT WINAPI HlinkNavigate(
  IHlink *pihl, IHlinkFrame *pihlframe, DWORD grfHLNF, IBindCtx *pbc,
  IBindStatusCallback *pibsc, IHlinkBrowseContext *pihlbc)
{
  if (!pihl) {
    return E_INVALIDARG;
  }

  if (pihlframe) {
    return pihlframe->lpVtbl->Navigate(pihlframe, grfHLNF, pbc, pibsc, pihl);
  }

  return pihl->lpVtbl->Navigate(pihl, grfHLNF, pbc, pibsc, pihlbc);
}

HRESULT WINAPI HlinkOnNavigate(
  IHlinkFrame *pihlframe, IHlinkBrowseContext *pihlbc, DWORD grfHLNF,
  IMoniker *pimkTarget, LPCWSTR pwzLocation, LPCWSTR pwzFriendlyName,
  ULONG *puHLID)
{
  HRESULT hr = S_OK;
  if (pihlbc) {
    hr = pihlbc->lpVtbl->OnNavigateHlink(
      pihlbc, grfHLNF, pimkTarget, pwzLocation, pwzFriendlyName, puHLID);
  }

  if (pihlframe) {
    HRESULT fhr = pihlframe->lpVtbl->OnNavigate(
      pihlframe, grfHLNF, pimkTarget, pwzLocation, pwzFriendlyName, 0);
    if (SUCCEEDED(hr)) {
      hr = fhr;
    }
  }

  return hr;
}

HRESULT WINAPI HlinkUpdateStackItem(
  IHlinkFrame *pihlframe, IHlinkBrowseContext *pihlbc, ULONG uHLID,
  IMoniker *pimkTrgt, LPCWSTR pwzLocation, LPCWSTR pwzFriendlyName)
{
  if (pihlframe) {
    return pihlframe->lpVtbl->UpdateHlink(
      pihlframe, uHLID, pimkTrgt, pwzLocation, pwzFriendlyName);
  }

  if (pihlbc) {
    return pihlbc->lpVtbl->UpdateHlink(
      pihlbc, uHLID, pimkTrgt, pwzLocation, pwzFriendlyName);
  }

  return E_INVALIDARG;
}

HRESULT WINAPI HlinkOnRenameDocument(
  DWORD dwReserved, IHlinkBrowseContext *pihlbc, IMoniker *pimkOld,
  IMoniker *pimkNew)
{
  if (!pihlbc || !pimkOld || !pimkNew) {
    return E_INVALIDARG;
  }

  IUnknown *obj = nullptr;
  HRESULT hr = pihlbc->lpVtbl->GetObject(pihlbc, pimkOld, FALSE, &obj);
  if (SUCCEEDED(hr) && obj) {
    DWORD cookie = 0;
    hr = pihlbc->lpVtbl->Register(pihlbc, dwReserved, obj, pimkNew, &cookie);
    obj->lpVtbl->Release(obj);
    return hr;
  }

  return S_OK;
}

HRESULT WINAPI HlinkParseDisplayName(
  IBindCtx *pibc, LPCWSTR pwzDisplayName, BOOL fNoForceAbs, ULONG *pcchEaten,
  IMoniker **ppimk)
{
  if (!pwzDisplayName || !pcchEaten || !ppimk) {
    return E_INVALIDARG;
  }

  *pcchEaten = 0;
  *ppimk = nullptr;

  hlink_ensure_ole32();
  hlink_ensure_urlmon();

  IBindCtx *bc = pibc;
  if (!bc && g_pCreateBindCtx) {
    g_pCreateBindCtx(0, &bc);
  }

  HRESULT hr = E_FAIL;
  if (hl_has_scheme(pwzDisplayName) && g_pCreateURLMoniker) {
    hr = g_pCreateURLMoniker(nullptr, pwzDisplayName, ppimk);
    if (SUCCEEDED(hr)) {
      *pcchEaten = (ULONG)lstrlenW(pwzDisplayName);
    }
  }

  if (FAILED(hr) && g_pMkParseDisplayName && bc) {
    hr = g_pMkParseDisplayName(bc, pwzDisplayName, pcchEaten, ppimk);
  }

  if (FAILED(hr) && g_pCreateFileMoniker &&
      (hl_is_drive_path(pwzDisplayName) || pwzDisplayName[0] == L'\\')) {
    hr = g_pCreateFileMoniker(pwzDisplayName, ppimk);
    if (SUCCEEDED(hr)) {
      *pcchEaten = (ULONG)lstrlenW(pwzDisplayName);
    }
  }

  if (FAILED(hr) && !fNoForceAbs && g_pCreateURLMoniker) {
    LPWSTR translated = nullptr;
    if (SUCCEEDED(HlinkTranslateURL(
          pwzDisplayName, HLTRANSLATEF_DEFAULT, &translated)) &&
        translated) {
      hr = g_pCreateURLMoniker(nullptr, translated, ppimk);
      if (SUCCEEDED(hr)) {
        *pcchEaten = (ULONG)lstrlenW(pwzDisplayName);
      }

      hl_cofree(translated);
    }
  }

  if (bc && bc != pibc) {
    bc->lpVtbl->Release(bc);
  }

  return hr;
}

HRESULT WINAPI HlinkPreprocessMoniker(
  IBindCtx *pibc, IMoniker *pimkIn, IMoniker **ppimkOut)
{
  if (!pimkIn || !ppimkOut) {
    return E_INVALIDARG;
  }

  *ppimkOut = nullptr;
  hlink_ensure_ole32();
  IBindCtx *bc = pibc;
  if (!bc && g_pCreateBindCtx) {
    g_pCreateBindCtx(0, &bc);
  }

  IMoniker *reduced = nullptr;
  HRESULT hr = bc ? pimkIn->lpVtbl->Reduce(pimkIn, bc, 0xFFFFu, nullptr,
                                           &reduced)
                  : E_FAIL;
  if (bc && bc != pibc) {
    bc->lpVtbl->Release(bc);
  }

  if (SUCCEEDED(hr) && reduced) {
    *ppimkOut = reduced;
    return S_OK;
  }

  pimkIn->lpVtbl->AddRef(pimkIn);
  *ppimkOut = pimkIn;
  return S_OK;
}

HRESULT WINAPI HlinkResolveMonikerForData(
  IMoniker *pimkReference, DWORD reserved, IBindCtx *pibc, ULONG cFmtetc,
  FORMATETC *rgFmtetc, IBindStatusCallback *pibsc, IMoniker *pimkBase)
{
  if (!pimkReference) {
    return E_INVALIDARG;
  }

  hlink_ensure_ole32();
  hlink_ensure_urlmon();

  IBindCtx *bc = pibc;
  if (!bc && g_pCreateBindCtx) {
    HRESULT bhr = g_pCreateBindCtx(0, &bc);
    if (FAILED(bhr)) {
      return bhr;
    }
  }

  if (!bc) {
    return E_FAIL;
  }

  IBindStatusCallback *prev_bsc = nullptr;
  BOOL registered = FALSE;
  if (pibsc && g_pRegisterBSC) {
    if (SUCCEEDED(g_pRegisterBSC(bc, pibsc, &prev_bsc, 0))) {
      registered = TRUE;
    }
  }

  IMoniker *mk = pimkReference;
  mk->lpVtbl->AddRef(mk);
  if (pimkBase) {
    IMoniker *comp = nullptr;
    if (SUCCEEDED(pimkBase->lpVtbl->ComposeWith(pimkBase, mk, FALSE, &comp)) &&
        comp) {
      mk->lpVtbl->Release(mk);
      mk = comp;
    }
  }

  IStream *stm = nullptr;
  HRESULT hr = mk->lpVtbl->BindToStorage(
    mk, bc, nullptr, &IID_IStream, (void **)&stm);
  if (SUCCEEDED(hr) && stm) {
    stm->lpVtbl->Release(stm);
  }

  mk->lpVtbl->Release(mk);
  if (registered && g_pRevokeBSC) {
    g_pRevokeBSC(bc, pibsc);
  }

  if (prev_bsc) {
    prev_bsc->lpVtbl->Release(prev_bsc);
  }

  if (bc != pibc) {
    bc->lpVtbl->Release(bc);
  }

  return hr;
}

HRESULT WINAPI HlinkResolveStringForData(
  LPCWSTR pwzReference, DWORD reserved, IBindCtx *pibc, ULONG cFmtetc,
  FORMATETC *rgFmtetc, IBindStatusCallback *pibsc, IMoniker *pimkBase)
{
  if (!pwzReference) {
    return E_INVALIDARG;
  }

  IMoniker *mk = nullptr;
  ULONG eaten = 0;
  HRESULT hr = HlinkParseDisplayName(pibc, pwzReference, FALSE, &eaten, &mk);
  if (FAILED(hr) || !mk) {
    return FAILED(hr) ? hr : E_FAIL;
  }

  hr = HlinkResolveMonikerForData(
    mk, reserved, pibc, cFmtetc, rgFmtetc, pibsc, pimkBase);
  mk->lpVtbl->Release(mk);
  return hr;
}

HRESULT WINAPI OleSaveToStreamEx(
  IUnknown *pIUnknown, IStream *pStm, BOOL fClearDirty)
{
  if (!pIUnknown || !pStm) {
    return E_INVALIDARG;
  }

  IPersistStream *ps = nullptr;
  HRESULT hr = pIUnknown->lpVtbl->QueryInterface(
    pIUnknown, &IID_IPersistStream, (void **)&ps);
  if (FAILED(hr) || !ps) {
    return FAILED(hr) ? hr : E_NOINTERFACE;
  }

  CLSID clsid;
  memset(&clsid, 0, sizeof(clsid));
  hr = ps->lpVtbl->GetClassID(ps, &clsid);
  if (SUCCEEDED(hr)) {
    hlink_ensure_ole32();
    if (g_pWriteClassStm) {
      hr = g_pWriteClassStm(pStm, &clsid);
    }
    else {
      ULONG written = 0;
      hr = pStm->lpVtbl->Write(pStm, &clsid, sizeof(clsid), &written);
    }
  }

  if (SUCCEEDED(hr)) {
    hr = ps->lpVtbl->Save(ps, pStm, fClearDirty);
  }

  ps->lpVtbl->Release(ps);
  return hr;
}

HRESULT WINAPI HlinkSetSpecialReference(
  ULONG uReference, LPCWSTR pwzReference)
{
  if (uReference >= 3u) {
    return E_INVALIDARG;
  }

  LPWSTR copy = hl_strdup(pwzReference);
  AcquireSRWLockExclusive(&g_special_lock);
  LPWSTR old = g_special_refs[uReference];
  g_special_refs[uReference] = copy;
  ReleaseSRWLockExclusive(&g_special_lock);
  hl_free(old);
  return S_OK;
}

HRESULT WINAPI HlinkGetSpecialReference(
  ULONG uReference, LPWSTR *ppwzReference)
{
  if (!ppwzReference) {
    return E_POINTER;
  }

  *ppwzReference = nullptr;
  if (uReference >= 3u) {
    return E_INVALIDARG;
  }

  AcquireSRWLockShared(&g_special_lock);
  LPWSTR cur = g_special_refs[uReference]
                 ? hl_costrdup(g_special_refs[uReference])
                 : nullptr;
  ReleaseSRWLockShared(&g_special_lock);

  if (!cur) {
    LPCWSTR def = (uReference == 0u)   ? L"about:blank"
                  : (uReference == 1u) ? L"about:blank"
                                       : L"";
    cur = hl_costrdup(def);
  }

  *ppwzReference = cur;
  return cur ? S_OK : E_OUTOFMEMORY;
}

BOOL WINAPI HlinkIsShortcut(LPCWSTR file_name)
{
  if (!file_name) {
    return FALSE;
  }

  int n = lstrlenW(file_name);
  if (n < 4 || file_name[n - 4] != L'.') {
    return FALSE;
  }

  return CompareStringOrdinal(file_name + n - 4, 4, L".url", 4, TRUE) ==
         CSTR_EQUAL;
}

static HRESULT hl_build_shortcut_path(
  DWORD flags, LPCWSTR dir, LPCWSTR fname, WCHAR *out_path, DWORD cap)
{
  if (!fname || !*fname) {
    return E_INVALIDARG;
  }

  WCHAR base[520];
  int pos = 0;
  if (dir && *dir) {
    int dlen = lstrlenW(dir);
    if (dlen >= 400) {
      return E_INVALIDARG;
    }

    memcpy(base, dir, (SIZE_T)dlen * sizeof(WCHAR));
    pos = dlen;
    if (base[pos - 1] != L'\\' && base[pos - 1] != L'/') {
      base[pos++] = L'\\';
    }
  }

  int flen = lstrlenW(fname);
  if (pos + flen + 16 >= 520) {
    return E_INVALIDARG;
  }

  memcpy(base + pos, fname, (SIZE_T)flen * sizeof(WCHAR));
  pos += flen;
  base[pos] = 0;

  if (!HlinkIsShortcut(base)) {
    memcpy(base + pos, L".url", 5 * sizeof(WCHAR));
    pos += 4;
  }

  if ((flags & HLSHORTCUTF_USEUNIQUEFILENAME) &&
      GetFileAttributesW(base) != INVALID_FILE_ATTRIBUTES) {
    WCHAR stem[512];
    int stem_len = pos - 4;
    memcpy(stem, base, (SIZE_T)stem_len * sizeof(WCHAR));
    stem[stem_len] = 0;

    for (int i = 1; i < 1000; i++) {
      WCHAR cand[520];
      int k = stem_len;
      memcpy(cand, stem, (SIZE_T)stem_len * sizeof(WCHAR));
      cand[k++] = L'_';
      int v = i;
      WCHAR digits[8];
      int d = 0;
      while (v > 0) {
        digits[d++] = (WCHAR)(L'0' + (v % 10));
        v /= 10;
      }

      while (d > 0) {
        cand[k++] = digits[--d];
      }

      memcpy(cand + k, L".url", 5 * sizeof(WCHAR));
      if (GetFileAttributesW(cand) == INVALID_FILE_ATTRIBUTES) {
        lstrcpynW(out_path, cand, (int)cap);
        return S_OK;
      }
    }
  }

  lstrcpynW(out_path, base, (int)cap);
  return S_OK;
}

HRESULT WINAPI HlinkCreateShortcutFromString(
  DWORD grfHLSHORTCUTF, LPCWSTR pwzTarget, LPCWSTR pwzLocation, LPCWSTR pwzDir,
  LPCWSTR pwzFileName, LPWSTR *ppwzShortcutFile, DWORD dwReserved)
{
  if (!pwzTarget || !pwzFileName) {
    return E_INVALIDARG;
  }

  WCHAR path[520];
  HRESULT hr = hl_build_shortcut_path(
    grfHLSHORTCUTF, pwzDir, pwzFileName, path, 520);
  if (FAILED(hr)) {
    return hr;
  }

  if (ppwzShortcutFile) {
    *ppwzShortcutFile = hl_costrdup(path);
    if (!*ppwzShortcutFile) {
      return E_OUTOFMEMORY;
    }
  }

  if (grfHLSHORTCUTF & HLSHORTCUTF_DONTACTUALLYCREATE) {
    return S_OK;
  }

  if ((grfHLSHORTCUTF & HLSHORTCUTF_MAYUSEEXISTINGSHORTCUT) &&
      GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) {
    return S_OK;
  }

  WCHAR full[2048];
  int n = 0;
  for (; pwzTarget[n] && n < 2000; n++) {
    full[n] = pwzTarget[n];
  }

  if (pwzLocation && pwzLocation[0]) {
    full[n++] = L'#';
    for (int i = 0; pwzLocation[i] && n < 2040; i++) {
      full[n++] = pwzLocation[i];
    }
  }

  full[n] = 0;

  CHAR utf8[4096];
  int ulen = WideCharToMultiByte(
    CP_UTF8, 0, full, n, utf8, sizeof(utf8) - 1, nullptr, nullptr);
  if (ulen < 0) {
    ulen = 0;
  }

  HANDLE hf = CreateFileW(
    path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
    nullptr);
  if (hf == INVALID_HANDLE_VALUE) {
    return HRESULT_FROM_WIN32(GetLastError());
  }

  static const CHAR hdr[] = "[InternetShortcut]\r\nURL=";
  static const CHAR crlf[] = "\r\n";
  DWORD written = 0;
  WriteFile(hf, hdr, (DWORD)(sizeof(hdr) - 1), &written, nullptr);
  if (ulen > 0) {
    WriteFile(hf, utf8, (DWORD)ulen, &written, nullptr);
  }

  WriteFile(hf, crlf, 2, &written, nullptr);
  CloseHandle(hf);
  return S_OK;
}

HRESULT WINAPI HlinkCreateShortcutFromMoniker(
  DWORD grfHLSHORTCUTF, IMoniker *pimkTarget, LPCWSTR pwzLocation,
  LPCWSTR pwzDir, LPCWSTR pwzFileName, LPWSTR *ppwzShortcutFile,
  DWORD dwReserved)
{
  if (!pimkTarget || !pwzFileName) {
    return E_INVALIDARG;
  }

  LPWSTR target = nullptr;
  HRESULT hr = hl_moniker_display_name(pimkTarget, &target);
  if (FAILED(hr) || !target) {
    return FAILED(hr) ? hr : E_FAIL;
  }

  hr = HlinkCreateShortcutFromString(
    grfHLSHORTCUTF, target, pwzLocation, pwzDir, pwzFileName, ppwzShortcutFile,
    dwReserved);
  hl_cofree(target);
  return hr;
}

HRESULT WINAPI HlinkCreateShortcut(
  DWORD grfHLSHORTCUTF, IHlink *pihl, LPCWSTR pwzDir, LPCWSTR pwzFileName,
  LPWSTR *ppwzShortcutFile, DWORD dwReserved)
{
  if (!pihl) {
    return E_INVALIDARG;
  }

  LPWSTR target = nullptr;
  LPWSTR loc = nullptr;
  LPWSTR fname = nullptr;
  pihl->lpVtbl->GetStringReference(pihl, HLINKGETREF_ABSOLUTE, &target, &loc);
  if (!target) {
    hl_cofree(loc);
    return E_FAIL;
  }

  LPCWSTR use_name = pwzFileName;
  BOOL from_name =
    (grfHLSHORTCUTF & HLSHORTCUTF_USEFILENAMEFROMFRIENDLYNAME) != 0;
  if ((!use_name || from_name) &&
      SUCCEEDED(pihl->lpVtbl->GetFriendlyName(pihl, 0, &fname)) && fname &&
      *fname) {
    use_name = fname;
  }

  HRESULT hr = HlinkCreateShortcutFromString(
    grfHLSHORTCUTF, target, loc, pwzDir, use_name, ppwzShortcutFile,
    dwReserved);
  hl_cofree(target);
  hl_cofree(loc);
  hl_cofree(fname);
  return hr;
}

HRESULT WINAPI HlinkResolveShortcutToString(
  LPCWSTR pwzShortcutFileName, LPWSTR *ppwzTarget, LPWSTR *ppwzLocation)
{
  if (ppwzTarget) {
    *ppwzTarget = nullptr;
  }

  if (ppwzLocation) {
    *ppwzLocation = nullptr;
  }

  if (!pwzShortcutFileName) {
    return E_INVALIDARG;
  }

  HANDLE hf = CreateFileW(
    pwzShortcutFileName, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
    FILE_ATTRIBUTE_NORMAL, nullptr);
  if (hf == INVALID_HANDLE_VALUE) {
    return HRESULT_FROM_WIN32(GetLastError());
  }

  CHAR buf[4096];
  DWORD got = 0;
  BOOL ok = ReadFile(hf, buf, sizeof(buf) - 1, &got, nullptr);
  CloseHandle(hf);
  if (!ok || !got) {
    return E_FAIL;
  }

  buf[got] = 0;
  const CHAR *url_start = nullptr;
  const CHAR *p = buf;
  while (*p) {
    while (*p == ' ' || *p == '\t') {
      p++;
    }

    if ((p[0] == 'U' || p[0] == 'u') && (p[1] == 'R' || p[1] == 'r') &&
        (p[2] == 'L' || p[2] == 'l') && p[3] == '=') {
      url_start = p + 4;
      break;
    }

    while (*p && *p != '\n') {
      p++;
    }

    if (*p == '\n') {
      p++;
    }
  }

  if (!url_start) {
    return E_FAIL;
  }

  const CHAR *url_end = url_start;
  while (*url_end && *url_end != '\r' && *url_end != '\n') {
    url_end++;
  }

  WCHAR wurl[2048];
  int wlen = MultiByteToWideChar(
    CP_UTF8, 0, url_start, (int)(url_end - url_start), wurl, 2047);
  if (wlen <= 0) {
    return E_FAIL;
  }

  wurl[wlen] = 0;
  LPWSTR hash = nullptr;
  for (int i = 0; i < wlen; i++) {
    if (wurl[i] == L'#') {
      hash = &wurl[i];
      break;
    }
  }

  if (hash) {
    *hash = 0;
    if (ppwzLocation) {
      *ppwzLocation = hl_costrdup(hash + 1);
    }
  }

  if (ppwzTarget) {
    *ppwzTarget = hl_costrdup(wurl);
  }

  return S_OK;
}

HRESULT WINAPI HlinkResolveShortcutToMoniker(
  LPCWSTR pwzShortcutFileName, IMoniker **ppimkTarget, LPWSTR *ppwzLocation)
{
  if (ppimkTarget) {
    *ppimkTarget = nullptr;
  }

  if (ppwzLocation) {
    *ppwzLocation = nullptr;
  }

  LPWSTR target = nullptr;
  HRESULT hr = HlinkResolveShortcutToString(
    pwzShortcutFileName, &target, ppwzLocation);
  if (FAILED(hr) || !target) {
    return FAILED(hr) ? hr : E_FAIL;
  }

  if (ppimkTarget) {
    ULONG eaten = 0;
    hr = HlinkParseDisplayName(nullptr, target, FALSE, &eaten, ppimkTarget);
  }

  hl_cofree(target);
  return hr;
}

HRESULT WINAPI HlinkResolveShortcut(
  LPCWSTR pwzShortcutFileName, IHlinkSite *pihlsite, DWORD dwSiteData,
  IUnknown *piunkOuter, REFIID riid, void **ppvObj)
{
  if (!ppvObj) {
    return E_POINTER;
  }

  *ppvObj = nullptr;
  LPWSTR target = nullptr;
  LPWSTR loc = nullptr;
  HRESULT hr = HlinkResolveShortcutToString(
    pwzShortcutFileName, &target, &loc);
  if (FAILED(hr)) {
    return hr;
  }

  hr = HlinkCreateFromString(
    target, loc, nullptr, pihlsite, dwSiteData, piunkOuter, riid, ppvObj);
  hl_cofree(target);
  hl_cofree(loc);
  return hr;
}

HRESULT WINAPI HlinkGetValueFromParams(
  LPCWSTR pwzParams, LPCWSTR pwzName, LPWSTR *ppwzValue)
{
  if (!ppwzValue) {
    return E_POINTER;
  }

  *ppwzValue = nullptr;
  if (!pwzParams || !pwzName || !*pwzName) {
    return E_INVALIDARG;
  }

  SIZE_T name_len = (SIZE_T)lstrlenW(pwzName);
  LPCWSTR p = pwzParams;

  while (*p) {
    while (*p == L' ' || *p == L'\t' || *p == L'&' || *p == L';') {
      p++;
    }

    if (!*p) {
      break;
    }

    LPCWSTR key_start = p;
    while (*p && *p != L'=' && *p != L'&' && *p != L';') {
      p++;
    }

    SIZE_T key_len = (SIZE_T)(p - key_start);
    while (key_len > 0 &&
           (key_start[key_len - 1] == L' ' ||
            key_start[key_len - 1] == L'\t')) {
      key_len--;
    }

    LPCWSTR val_start = nullptr;
    SIZE_T val_len = 0;
    if (*p == L'=') {
      p++;
      while (*p == L' ' || *p == L'\t') {
        p++;
      }

      if (*p == L'"') {
        p++;
        val_start = p;
        while (*p && *p != L'"') {
          p++;
        }

        val_len = (SIZE_T)(p - val_start);
        if (*p == L'"') {
          p++;
        }
      }
      else {
        val_start = p;
        while (*p && *p != L'&' && *p != L';') {
          p++;
        }

        val_len = (SIZE_T)(p - val_start);
      }
    }

    if (key_len == name_len && hl_wcsnicmp(key_start, pwzName, name_len)) {
      LPWSTR out = hl_coalloc((val_len + 1) * sizeof(WCHAR));
      if (!out) {
        return E_OUTOFMEMORY;
      }

      if (val_len && val_start) {
        memcpy(out, val_start, val_len * sizeof(WCHAR));
      }

      out[val_len] = 0;
      *ppwzValue = out;
      return S_OK;
    }

    while (*p && *p != L'&' && *p != L';') {
      p++;
    }
  }

  return S_FALSE;
}

HRESULT WINAPI HlinkTranslateURL(
  LPCWSTR pwzURL, DWORD grfFlags, LPWSTR *ppwzTranslatedURL)
{
  if (!ppwzTranslatedURL) {
    return E_POINTER;
  }

  *ppwzTranslatedURL = nullptr;
  if (!pwzURL) {
    return E_INVALIDARG;
  }

  if (hl_has_scheme(pwzURL) ||
      (grfFlags & HLTRANSLATEF_DONTAPPLYDEFAULTPREFIX)) {
    return S_FALSE;
  }

  LPCWSTR prefix = nullptr;
  if (hl_is_drive_path(pwzURL) || pwzURL[0] == L'\\') {
    prefix = L"file:///";
  }
  else if (hl_wcsnicmp(pwzURL, L"ftp.", 4)) {
    prefix = L"ftp://";
  }
  else if (hl_wcsnicmp(pwzURL, L"www.", 4)) {
    prefix = L"http://";
  }
  else {
    BOOL has_dot = FALSE;
    for (LPCWSTR p = pwzURL; *p && *p != L'/'; p++) {
      if (*p == L'.') {
        has_dot = TRUE;
        break;
      }
    }

    if (!has_dot) {
      return S_FALSE;
    }

    prefix = L"http://";
  }

  SIZE_T plen = (SIZE_T)lstrlenW(prefix);
  SIZE_T ulen = (SIZE_T)lstrlenW(pwzURL);
  LPWSTR out = hl_coalloc((plen + ulen + 1) * sizeof(WCHAR));
  if (!out) {
    return E_OUTOFMEMORY;
  }

  memcpy(out, prefix, plen * sizeof(WCHAR));
  memcpy(out + plen, pwzURL, (ulen + 1) * sizeof(WCHAR));
  if (hl_wcsicmp(prefix, L"file:///")) {
    for (SIZE_T i = plen; i < plen + ulen; i++) {
      if (out[i] == L'\\') {
        out[i] = L'/';
      }
    }
  }

  *ppwzTranslatedURL = out;
  return S_OK;
}

HRESULT WINAPI HlinkCreateExtensionServices(
  LPCWSTR pwzAdditionalHeaders, HWND phwnd, LPCWSTR pszUsername,
  LPCWSTR pszPassword, IUnknown *piunkOuter, REFIID riid, void **ppvObj)
{
  if (!ppvObj) {
    return E_POINTER;
  }

  *ppvObj = nullptr;
  if (piunkOuter) {
    return CLASS_E_NOAGGREGATION;
  }

  EXT_SERVICES *svc = hl_alloc(sizeof(*svc));
  if (!svc) {
    return E_OUTOFMEMORY;
  }

  svc->Ext.lpVtbl = &g_ext_vtbl;
  svc->Auth.lpVtbl = &g_auth_vtbl;
  svc->Http.lpVtbl = &g_http_vtbl;
  svc->Refs = 1;
  svc->Hwnd = phwnd;
  svc->Headers = hl_strdup(pwzAdditionalHeaders);
  svc->Username = hl_strdup(pszUsername);
  svc->Password = hl_strdup(pszPassword);
  InitializeSRWLock(&svc->Lock);
  InterlockedIncrement(&g_hlink_objects);

  HRESULT hr = ext_qi(&svc->Ext, riid, ppvObj);
  ext_release(&svc->Ext);
  return hr;
}
