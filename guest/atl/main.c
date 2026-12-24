#include <mime/win32/objbase.h>
#include <mime/win32/objidl.h>
#include <mime/win32/ocidl.h>
#include <mime/win32/oleauto.h>
#include <mime/win32/olectl.h>
#include <mime/win32/oleidl.h>
#include <mime/win32/winspool.h>

#ifdef _WIN64
#define ATL_BUILD_VER 0x0301u
#else
#define ATL_BUILD_VER 0x0300u
#endif

static HINSTANCE g_atl_module;
static DWORD g_atl_version = ATL_BUILD_VER;
static volatile LONG g_atl_objects;
static volatile LONG g_atl_locks;
static volatile LONG g_atl_ax_inited;
static volatile LONG g_atl_class_seq;

static SRWLOCK g_dyn_lock = SRWLOCK_INIT;
static HMODULE g_user32_mod;
static HMODULE g_gdi32_mod;
static HMODULE g_ole32_mod;
static HMODULE g_oleaut32_mod;

/* ------------------------------------------------------------------ dyn fn */

typedef HDC(WINAPI *PFN_GetDC)(HWND);
typedef int(WINAPI *PFN_ReleaseDC)(HWND, HDC);
typedef DWORD(WINAPI *PFN_MsgWaitForMultipleObjects)(
  DWORD, const HANDLE *, BOOL, DWORD, DWORD);
typedef BOOL(WINAPI *PFN_PeekMessageW)(LPMSG, HWND, UINT, UINT, UINT);
typedef BOOL(WINAPI *PFN_TranslateMessage)(const MSG *);
typedef LRESULT(WINAPI *PFN_DispatchMessageW)(const MSG *);
typedef void(WINAPI *PFN_PostQuitMessage)(int);
typedef int(WINAPI *PFN_LoadStringW)(HINSTANCE, UINT, LPWSTR, int);
typedef HCURSOR(WINAPI *PFN_LoadCursorA)(HINSTANCE, LPCSTR);
typedef HCURSOR(WINAPI *PFN_LoadCursorW)(HINSTANCE, LPCWSTR);
typedef BOOL(WINAPI *PFN_GetClassInfoExA)(HINSTANCE, LPCSTR, LPWNDCLASSEXA);
typedef BOOL(WINAPI *PFN_GetClassInfoExW)(HINSTANCE, LPCWSTR, LPWNDCLASSEXW);
typedef ATOM(WINAPI *PFN_RegisterClassExA)(const WNDCLASSEXA *);
typedef ATOM(WINAPI *PFN_RegisterClassExW)(const WNDCLASSEXW *);
typedef LRESULT(WINAPI *PFN_DefWindowProcW)(HWND, UINT, WPARAM, LPARAM);
typedef HANDLE(WINAPI *PFN_GetPropW)(HWND, LPCWSTR);
typedef BOOL(WINAPI *PFN_SetPropW)(HWND, LPCWSTR, HANDLE);
typedef HANDLE(WINAPI *PFN_RemovePropW)(HWND, LPCWSTR);
typedef BOOL(WINAPI *PFN_IsWindow)(HWND);
typedef BOOL(WINAPI *PFN_GetClientRect)(HWND, LPRECT);
typedef HWND(WINAPI *PFN_CreateDialogParamW)(
  HINSTANCE, LPCWSTR, HWND, DLGPROC, LPARAM);
typedef HWND(WINAPI *PFN_CreateDialogParamA)(
  HINSTANCE, LPCSTR, HWND, DLGPROC, LPARAM);
typedef INT_PTR(WINAPI *PFN_DialogBoxParamW)(
  HINSTANCE, LPCWSTR, HWND, DLGPROC, LPARAM);
typedef INT_PTR(WINAPI *PFN_DialogBoxParamA)(
  HINSTANCE, LPCSTR, HWND, DLGPROC, LPARAM);

typedef int(WINAPI *PFN_GetDeviceCaps)(HDC, int);
typedef HDC(WINAPI *PFN_CreateDCW)(
  LPCWSTR, LPCWSTR, LPCWSTR, const DEVMODEW *);

typedef HRESULT(WINAPI *PFN_CoMarshalInterThreadInterfaceInStream)(
  REFIID, IUnknown *, IStream **);
typedef HRESULT(WINAPI *PFN_CoGetInterfaceAndReleaseStream)(
  IStream *, REFIID, void **);
typedef HRESULT(WINAPI *PFN_CoReleaseMarshalData)(IStream *);
typedef HRESULT(WINAPI *PFN_CoRegisterClassObject)(
  REFCLSID, IUnknown *, DWORD, DWORD, LPDWORD);
typedef HRESULT(WINAPI *PFN_CoRevokeClassObject)(DWORD);
typedef HRESULT(WINAPI *PFN_CoCreateInstance)(
  REFCLSID, IUnknown *, DWORD, REFIID, void **);
typedef void(WINAPI *PFN_CoTaskMemFree)(LPVOID);
typedef HRESULT(WINAPI *PFN_CLSIDFromString)(LPCOLESTR, LPCLSID);
typedef HRESULT(WINAPI *PFN_CLSIDFromProgID)(LPCOLESTR, LPCLSID);
typedef HRESULT(WINAPI *PFN_ProgIDFromCLSID)(REFCLSID, LPOLESTR *);

typedef HRESULT(WINAPI *PFN_CreateErrorInfo)(ICreateErrorInfo **);
typedef HRESULT(WINAPI *PFN_SetErrorInfo)(ULONG, IErrorInfo *);
typedef HRESULT(WINAPI *PFN_LoadTypeLib)(LPCOLESTR, ITypeLib **);
typedef HRESULT(WINAPI *PFN_RegisterTypeLib)(ITypeLib *, LPCOLESTR, LPCOLESTR);
typedef HRESULT(WINAPI *PFN_UnRegisterTypeLib)(
  REFGUID, WORD, WORD, LCID, SYSKIND);
typedef BSTR(WINAPI *PFN_SysAllocString)(const OLECHAR *);
typedef void(WINAPI *PFN_SysFreeString)(BSTR);
typedef HRESULT(WINAPI *PFN_VariantClear)(VARIANT *);

static PFN_GetDC g_pGetDC;
static PFN_ReleaseDC g_pReleaseDC;
static PFN_MsgWaitForMultipleObjects g_pMsgWaitForMultipleObjects;
static PFN_PeekMessageW g_pPeekMessageW;
static PFN_TranslateMessage g_pTranslateMessage;
static PFN_DispatchMessageW g_pDispatchMessageW;
static PFN_PostQuitMessage g_pPostQuitMessage;
static PFN_LoadStringW g_pLoadStringW;
static PFN_LoadCursorA g_pLoadCursorA;
static PFN_LoadCursorW g_pLoadCursorW;
static PFN_GetClassInfoExA g_pGetClassInfoExA;
static PFN_GetClassInfoExW g_pGetClassInfoExW;
static PFN_RegisterClassExA g_pRegisterClassExA;
static PFN_RegisterClassExW g_pRegisterClassExW;
static PFN_DefWindowProcW g_pDefWindowProcW;
static PFN_GetPropW g_pGetPropW;
static PFN_SetPropW g_pSetPropW;
static PFN_RemovePropW g_pRemovePropW;
static PFN_IsWindow g_pIsWindow;
static PFN_GetClientRect g_pGetClientRect;
static PFN_CreateDialogParamW g_pCreateDialogParamW;
static PFN_CreateDialogParamA g_pCreateDialogParamA;
static PFN_DialogBoxParamW g_pDialogBoxParamW;
static PFN_DialogBoxParamA g_pDialogBoxParamA;

static PFN_GetDeviceCaps g_pGetDeviceCaps;
static PFN_CreateDCW g_pCreateDCW;

static PFN_CoMarshalInterThreadInterfaceInStream g_pCoMarshalIT;
static PFN_CoGetInterfaceAndReleaseStream g_pCoUnmarshalIT;
static PFN_CoReleaseMarshalData g_pCoReleaseMarshalData;
static PFN_CoRegisterClassObject g_pCoRegisterClassObject;
static PFN_CoRevokeClassObject g_pCoRevokeClassObject;
static PFN_CoCreateInstance g_pCoCreateInstance;
static PFN_CoTaskMemFree g_pCoTaskMemFree;
static PFN_CLSIDFromString g_pCLSIDFromString;
static PFN_CLSIDFromProgID g_pCLSIDFromProgID;
static PFN_ProgIDFromCLSID g_pProgIDFromCLSID;

static PFN_CreateErrorInfo g_pCreateErrorInfo;
static PFN_SetErrorInfo g_pSetErrorInfo;
static PFN_LoadTypeLib g_pLoadTypeLib;
static PFN_RegisterTypeLib g_pRegisterTypeLib;
static PFN_UnRegisterTypeLib g_pUnRegisterTypeLib;
static PFN_SysAllocString g_pSysAllocString;
static PFN_SysFreeString g_pSysFreeString;
static PFN_VariantClear g_pVariantClear;

static void atl_ensure_user32(void)
{
  if (g_user32_mod) {
    return;
  }

  AcquireSRWLockExclusive(&g_dyn_lock);
  if (!g_user32_mod) {
    HMODULE m = LoadLibraryW(L"user32.dll");
    if (m) {
      g_pGetDC = (PFN_GetDC)GetProcAddress(m, "GetDC");
      g_pReleaseDC = (PFN_ReleaseDC)GetProcAddress(m, "ReleaseDC");
      g_pMsgWaitForMultipleObjects = (PFN_MsgWaitForMultipleObjects)
        GetProcAddress(m, "MsgWaitForMultipleObjects");
      g_pPeekMessageW = (PFN_PeekMessageW)GetProcAddress(m, "PeekMessageW");
      g_pTranslateMessage =
        (PFN_TranslateMessage)GetProcAddress(m, "TranslateMessage");
      g_pDispatchMessageW =
        (PFN_DispatchMessageW)GetProcAddress(m, "DispatchMessageW");
      g_pPostQuitMessage =
        (PFN_PostQuitMessage)GetProcAddress(m, "PostQuitMessage");
      g_pLoadStringW = (PFN_LoadStringW)GetProcAddress(m, "LoadStringW");
      g_pLoadCursorA = (PFN_LoadCursorA)GetProcAddress(m, "LoadCursorA");
      g_pLoadCursorW = (PFN_LoadCursorW)GetProcAddress(m, "LoadCursorW");
      g_pGetClassInfoExA =
        (PFN_GetClassInfoExA)GetProcAddress(m, "GetClassInfoExA");
      g_pGetClassInfoExW =
        (PFN_GetClassInfoExW)GetProcAddress(m, "GetClassInfoExW");
      g_pRegisterClassExA =
        (PFN_RegisterClassExA)GetProcAddress(m, "RegisterClassExA");
      g_pRegisterClassExW =
        (PFN_RegisterClassExW)GetProcAddress(m, "RegisterClassExW");
      g_pDefWindowProcW =
        (PFN_DefWindowProcW)GetProcAddress(m, "DefWindowProcW");
      g_pGetPropW = (PFN_GetPropW)GetProcAddress(m, "GetPropW");
      g_pSetPropW = (PFN_SetPropW)GetProcAddress(m, "SetPropW");
      g_pRemovePropW = (PFN_RemovePropW)GetProcAddress(m, "RemovePropW");
      g_pIsWindow = (PFN_IsWindow)GetProcAddress(m, "IsWindow");
      g_pGetClientRect =
        (PFN_GetClientRect)GetProcAddress(m, "GetClientRect");
      g_pCreateDialogParamW =
        (PFN_CreateDialogParamW)GetProcAddress(m, "CreateDialogParamW");
      g_pCreateDialogParamA =
        (PFN_CreateDialogParamA)GetProcAddress(m, "CreateDialogParamA");
      g_pDialogBoxParamW =
        (PFN_DialogBoxParamW)GetProcAddress(m, "DialogBoxParamW");
      g_pDialogBoxParamA =
        (PFN_DialogBoxParamA)GetProcAddress(m, "DialogBoxParamA");
      InterlockedExchangePointer((void *volatile *)&g_user32_mod, m);
    }
  }
  ReleaseSRWLockExclusive(&g_dyn_lock);
}

static void atl_ensure_gdi32(void)
{
  if (g_gdi32_mod) {
    return;
  }

  AcquireSRWLockExclusive(&g_dyn_lock);
  if (!g_gdi32_mod) {
    HMODULE m = LoadLibraryW(L"gdi32.dll");
    if (m) {
      g_pGetDeviceCaps = (PFN_GetDeviceCaps)GetProcAddress(m, "GetDeviceCaps");
      g_pCreateDCW = (PFN_CreateDCW)GetProcAddress(m, "CreateDCW");
      InterlockedExchangePointer((void *volatile *)&g_gdi32_mod, m);
    }
  }
  ReleaseSRWLockExclusive(&g_dyn_lock);
}

static void atl_ensure_ole32(void)
{
  if (g_ole32_mod) {
    return;
  }

  AcquireSRWLockExclusive(&g_dyn_lock);
  if (!g_ole32_mod) {
    HMODULE m = LoadLibraryW(L"ole32.dll");
    if (m) {
      g_pCoMarshalIT = (PFN_CoMarshalInterThreadInterfaceInStream)
        GetProcAddress(m, "CoMarshalInterThreadInterfaceInStream");
      g_pCoUnmarshalIT = (PFN_CoGetInterfaceAndReleaseStream)
        GetProcAddress(m, "CoGetInterfaceAndReleaseStream");
      g_pCoReleaseMarshalData =
        (PFN_CoReleaseMarshalData)GetProcAddress(m, "CoReleaseMarshalData");
      g_pCoRegisterClassObject =
        (PFN_CoRegisterClassObject)GetProcAddress(m, "CoRegisterClassObject");
      g_pCoRevokeClassObject =
        (PFN_CoRevokeClassObject)GetProcAddress(m, "CoRevokeClassObject");
      g_pCoCreateInstance =
        (PFN_CoCreateInstance)GetProcAddress(m, "CoCreateInstance");
      g_pCoTaskMemFree = (PFN_CoTaskMemFree)GetProcAddress(m, "CoTaskMemFree");
      g_pCLSIDFromString =
        (PFN_CLSIDFromString)GetProcAddress(m, "CLSIDFromString");
      g_pCLSIDFromProgID =
        (PFN_CLSIDFromProgID)GetProcAddress(m, "CLSIDFromProgID");
      g_pProgIDFromCLSID =
        (PFN_ProgIDFromCLSID)GetProcAddress(m, "ProgIDFromCLSID");
      InterlockedExchangePointer((void *volatile *)&g_ole32_mod, m);
    }
  }
  ReleaseSRWLockExclusive(&g_dyn_lock);
}

static void atl_ensure_oleaut32(void)
{
  if (g_oleaut32_mod) {
    return;
  }

  AcquireSRWLockExclusive(&g_dyn_lock);
  if (!g_oleaut32_mod) {
    HMODULE m = LoadLibraryW(L"oleaut32.dll");
    if (m) {
      g_pCreateErrorInfo =
        (PFN_CreateErrorInfo)GetProcAddress(m, "CreateErrorInfo");
      g_pSetErrorInfo = (PFN_SetErrorInfo)GetProcAddress(m, "SetErrorInfo");
      g_pLoadTypeLib = (PFN_LoadTypeLib)GetProcAddress(m, "LoadTypeLib");
      g_pRegisterTypeLib =
        (PFN_RegisterTypeLib)GetProcAddress(m, "RegisterTypeLib");
      g_pUnRegisterTypeLib =
        (PFN_UnRegisterTypeLib)GetProcAddress(m, "UnRegisterTypeLib");
      g_pSysAllocString =
        (PFN_SysAllocString)GetProcAddress(m, "SysAllocString");
      g_pSysFreeString = (PFN_SysFreeString)GetProcAddress(m, "SysFreeString");
      g_pVariantClear = (PFN_VariantClear)GetProcAddress(m, "VariantClear");
      InterlockedExchangePointer((void *volatile *)&g_oleaut32_mod, m);
    }
  }
  ReleaseSRWLockExclusive(&g_dyn_lock);
}

static void *atl_alloc(SIZE_T cb)
{
  return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, cb);
}

static void atl_free(void *p)
{
  if (p) {
    HeapFree(GetProcessHeap(), 0, p);
  }
}

static LPWSTR atl_strdup(LPCWSTR s)
{
  if (!s) {
    return nullptr;
  }

  SIZE_T n = (SIZE_T)lstrlenW(s) + 1;
  LPWSTR out = atl_alloc(n * sizeof(WCHAR));
  if (out) {
    memcpy(out, s, n * sizeof(WCHAR));
  }

  return out;
}

/* ------------------------------------------------------------------ GUIDs */

MIME_DEFINE_GUID(CLSID_Registrar_, 0x44ec053a, 0x400f, 0x11d0, 0x9d, 0xcd, 0x00,
                 0xa0, 0xc9, 0x03, 0x91, 0xd3);
MIME_DEFINE_GUID(IID_IRegistrar_, 0x44ec053b, 0x400f, 0x11d0, 0x9d, 0xcd, 0x00,
                 0xa0, 0xc9, 0x03, 0x91, 0xd3);
MIME_DEFINE_GUID(CLSID_StdComponentCategoriesMgr_, 0x0002e005, 0x0000, 0x0000,
                 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46);
MIME_DEFINE_GUID(IID_ICatRegister_, 0x0002e012, 0x0000, 0x0000, 0xc0, 0x00,
                 0x00, 0x00, 0x00, 0x00, 0x00, 0x46);
MIME_DEFINE_GUID(IID_IProvideClassInfo_, 0xb196b283, 0xbab4, 0x101a, 0xb6, 0x9c,
                 0x00, 0xaa, 0x00, 0x34, 0x1d, 0x07);
MIME_DEFINE_GUID(IID_IProvideClassInfo2_, 0xa6bc3ac0, 0xdbaa, 0x11ce, 0x9d,
                 0xe3, 0x00, 0xaa, 0x00, 0x4b, 0xb8, 0x51);
MIME_DEFINE_GUID(IID_IPersistStreamInit_, 0x7fd52380, 0x4e07, 0x101b, 0xae,
                 0x2d, 0x08, 0x00, 0x2b, 0x2e, 0xc7, 0x13);
MIME_DEFINE_GUID(IID_IOleObject_, 0x00000112, 0x0000, 0x0000, 0xc0, 0x00, 0x00,
                 0x00, 0x00, 0x00, 0x00, 0x46);
MIME_DEFINE_GUID(IID_IOleClientSite_, 0x00000118, 0x0000, 0x0000, 0xc0, 0x00,
                 0x00, 0x00, 0x00, 0x00, 0x00, 0x46);
MIME_DEFINE_GUID(IID_IOleInPlaceSite_, 0x00000119, 0x0000, 0x0000, 0xc0, 0x00,
                 0x00, 0x00, 0x00, 0x00, 0x00, 0x46);

/* ------------------------------------------------------------------ types */

typedef GUID CATID;

typedef struct ICatRegister ICatRegister;
typedef struct ICatRegisterVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(ICatRegister *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(ICatRegister *);
  ULONG(STDMETHODCALLTYPE *Release)(ICatRegister *);
  HRESULT(STDMETHODCALLTYPE *RegisterCategories)(
    ICatRegister *, ULONG, void *);
  HRESULT(STDMETHODCALLTYPE *UnRegisterCategories)(
    ICatRegister *, ULONG, CATID *);
  HRESULT(STDMETHODCALLTYPE *RegisterClassImplCategories)(
    ICatRegister *, REFCLSID, ULONG, CATID *);
  HRESULT(STDMETHODCALLTYPE *UnRegisterClassImplCategories)(
    ICatRegister *, REFCLSID, ULONG, CATID *);
  HRESULT(STDMETHODCALLTYPE *RegisterClassReqCategories)(
    ICatRegister *, REFCLSID, ULONG, CATID *);
  HRESULT(STDMETHODCALLTYPE *UnRegisterClassReqCategories)(
    ICatRegister *, REFCLSID, ULONG, CATID *);
} ICatRegisterVtbl;

struct ICatRegister {
  const ICatRegisterVtbl *lpVtbl;
};

typedef struct IProvideClassInfo IProvideClassInfo;
typedef struct IProvideClassInfoVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(
    IProvideClassInfo *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(IProvideClassInfo *);
  ULONG(STDMETHODCALLTYPE *Release)(IProvideClassInfo *);
  HRESULT(STDMETHODCALLTYPE *GetClassInfo)(IProvideClassInfo *, ITypeInfo **);
} IProvideClassInfoVtbl;

struct IProvideClassInfo {
  const IProvideClassInfoVtbl *lpVtbl;
};

typedef struct IErrorLog IErrorLog;
typedef struct IErrorLogVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IErrorLog *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(IErrorLog *);
  ULONG(STDMETHODCALLTYPE *Release)(IErrorLog *);
  HRESULT(STDMETHODCALLTYPE *AddError)(IErrorLog *, LPCOLESTR, EXCEPINFO *);
} IErrorLogVtbl;

struct IErrorLog {
  const IErrorLogVtbl *lpVtbl;
};

typedef struct IPropertyBag IPropertyBag;
typedef struct IPropertyBagVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IPropertyBag *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(IPropertyBag *);
  ULONG(STDMETHODCALLTYPE *Release)(IPropertyBag *);
  HRESULT(STDMETHODCALLTYPE *Read)(
    IPropertyBag *, LPCOLESTR, VARIANT *, IErrorLog *);
  HRESULT(STDMETHODCALLTYPE *Write)(IPropertyBag *, LPCOLESTR, VARIANT *);
} IPropertyBagVtbl;

struct IPropertyBag {
  const IPropertyBagVtbl *lpVtbl;
};

typedef struct IRegistrar IRegistrar;
typedef struct IRegistrarVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IRegistrar *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(IRegistrar *);
  ULONG(STDMETHODCALLTYPE *Release)(IRegistrar *);
  HRESULT(STDMETHODCALLTYPE *AddReplacement)(
    IRegistrar *, LPCOLESTR, LPCOLESTR);
  HRESULT(STDMETHODCALLTYPE *ClearReplacements)(IRegistrar *);
  HRESULT(STDMETHODCALLTYPE *ResourceRegisterSz)(
    IRegistrar *, LPCOLESTR, LPCOLESTR, LPCOLESTR);
  HRESULT(STDMETHODCALLTYPE *ResourceUnregisterSz)(
    IRegistrar *, LPCOLESTR, LPCOLESTR, LPCOLESTR);
  HRESULT(STDMETHODCALLTYPE *FileRegister)(IRegistrar *, LPCOLESTR);
  HRESULT(STDMETHODCALLTYPE *FileUnregister)(IRegistrar *, LPCOLESTR);
  HRESULT(STDMETHODCALLTYPE *StringRegister)(IRegistrar *, LPCOLESTR);
  HRESULT(STDMETHODCALLTYPE *StringUnregister)(IRegistrar *, LPCOLESTR);
  HRESULT(STDMETHODCALLTYPE *ResourceRegister)(
    IRegistrar *, LPCOLESTR, UINT, LPCOLESTR);
  HRESULT(STDMETHODCALLTYPE *ResourceUnregister)(
    IRegistrar *, LPCOLESTR, UINT, LPCOLESTR);
} IRegistrarVtbl;

struct IRegistrar {
  const IRegistrarVtbl *lpVtbl;
};

typedef struct ATL_INTMAP_ENTRY {
  const IID *Iid;
  ULONG_PTR Offset;
  ULONG_PTR Function;
} ATL_INTMAP_ENTRY;

typedef struct _AtlCreateWndData {
  void *m_pThis;
  DWORD m_dwThreadID;
  struct _AtlCreateWndData *m_pNext;
} _AtlCreateWndData;

typedef void(WINAPI _ATL_TERMFUNC)(ULONG_PTR dw);

typedef struct _ATL_TERMFUNC_ELEM {
  _ATL_TERMFUNC *pFunc;
  ULONG_PTR dw;
  struct _ATL_TERMFUNC_ELEM *pNext;
} _ATL_TERMFUNC_ELEM;

typedef struct _ATL_CATMAP_ENTRY {
  int iType;
  const CATID *pcatid;
} _ATL_CATMAP_ENTRY;

typedef HRESULT(WINAPI _ATL_CREATORFUNC)(void *pv, REFIID riid, LPVOID *ppv);
typedef HRESULT(WINAPI _ATL_UPDATE_REGISTRY)(BOOL bRegister);
typedef const _ATL_CATMAP_ENTRY *(WINAPI _ATL_CATMAPFUNC)(void);
typedef void(WINAPI _ATL_OBJECTMAINFUNC)(BOOL bStarting);

typedef struct _ATL_OBJMAP_ENTRY {
  const CLSID *pclsid;
  _ATL_UPDATE_REGISTRY *pfnUpdateRegistry;
  _ATL_CREATORFUNC *pfnGetClassObject;
  _ATL_CREATORFUNC *pfnCreateInstance;
  IUnknown *pCF;
  DWORD dwRegister;
  LPCWSTR(WINAPI *pfnGetObjectDescription)(void);
  _ATL_CATMAPFUNC *pfnGetCategoryMap;
  _ATL_OBJECTMAINFUNC *pfnObjectMain;
} _ATL_OBJMAP_ENTRY;

typedef struct _ATL_MODULE {
  UINT cbSize;
  HINSTANCE m_hInst;
  HINSTANCE m_hInstResource;
  HINSTANCE m_hInstTypeLib;
  _ATL_OBJMAP_ENTRY *m_pObjMap;
  LONG m_nLockCnt;
  HANDLE m_hHeap;
  CRITICAL_SECTION m_csTypeInfoHolder;
  CRITICAL_SECTION m_csWindowCreate;
  CRITICAL_SECTION m_csObjMap;
  DWORD dwAtlBuildVer;
  _AtlCreateWndData *m_pCreateWndList;
  BOOL m_bDestroyHeap;
  GUID *pguidVer;
  DWORD m_dwHeaps;
  HANDLE *m_phHeaps;
  int m_nHeap;
  _ATL_TERMFUNC_ELEM *m_pTermFuncs;
} _ATL_MODULE;

typedef struct _ATL_REGMAP_ENTRY {
  LPCOLESTR szKey;
  LPCOLESTR szData;
} _ATL_REGMAP_ENTRY;

typedef struct _ATL_WNDCLASSINFOA {
  WNDCLASSEXA m_wc;
  LPCSTR m_lpszOrigName;
  WNDPROC pWndProc;
  LPCSTR m_lpszCursorID;
  BOOL m_bSystemCursor;
  ATOM m_atom;
  CHAR m_szAutoName[13];
} _ATL_WNDCLASSINFOA;

typedef struct _ATL_WNDCLASSINFOW {
  WNDCLASSEXW m_wc;
  LPCWSTR m_lpszOrigName;
  WNDPROC pWndProc;
  LPCWSTR m_lpszCursorID;
  BOOL m_bSystemCursor;
  ATOM m_atom;
  WCHAR m_szAutoName[13];
} _ATL_WNDCLASSINFOW;

typedef struct ATL_PROPMAP_ENTRY {
  LPCOLESTR szDesc;
  DISPID dispid;
  const CLSID *pclsidPropPage;
  const IID *piidDispatch;
  DWORD dwOffsetData;
  DWORD dwSizeData;
  VARTYPE vt;
} ATL_PROPMAP_ENTRY;

/* ------------------------------------------------------------------ Reg */

static HRESULT atl_reg_set_str(
  LPCWSTR key_path, LPCWSTR val_name, LPCWSTR data)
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

static void atl_reg_delete_key(LPCWSTR key_path)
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

static void atl_format_guid(REFGUID g, WCHAR out[40])
{
  static const WCHAR hex[] = L"0123456789ABCDEF";
  WCHAR *p = out;
  *p++ = L'{';
  for (int i = 7; i >= 0; i--) {
    *p++ = hex[(g->Data1 >> (i * 4)) & 0xFu];
  }

  *p++ = L'-';
  for (int i = 3; i >= 0; i--) {
    *p++ = hex[(g->Data2 >> (i * 4)) & 0xFu];
  }

  *p++ = L'-';
  for (int i = 3; i >= 0; i--) {
    *p++ = hex[(g->Data3 >> (i * 4)) & 0xFu];
  }

  *p++ = L'-';
  for (int i = 0; i < 2; i++) {
    *p++ = hex[(g->Data4[i] >> 4) & 0xFu];
    *p++ = hex[g->Data4[i] & 0xFu];
  }

  *p++ = L'-';
  for (int i = 2; i < 8; i++) {
    *p++ = hex[(g->Data4[i] >> 4) & 0xFu];
    *p++ = hex[g->Data4[i] & 0xFu];
  }

  *p++ = L'}';
  *p = 0;
}

/* ---------------------------------------------------------------- Registrar */

typedef struct ATL_REPL {
  LPWSTR Key;
  LPWSTR Data;
} ATL_REPL;

typedef struct ATL_REGISTRAR {
  IRegistrar Iface;
  LONG Refs;
  SRWLOCK Lock;
  ATL_REPL *Repls;
  ULONG Count;
  ULONG Cap;
} ATL_REGISTRAR;

static HRESULT STDMETHODCALLTYPE reg_qi(
  IRegistrar *This, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }

  *ppv = nullptr;
  if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IRegistrar_)) {
    *ppv = This;
    InterlockedIncrement(&CONTAINING_RECORD(This, ATL_REGISTRAR, Iface)->Refs);
    return S_OK;
  }

  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE reg_addref(IRegistrar *This)
{
  return (ULONG)InterlockedIncrement(
    &CONTAINING_RECORD(This, ATL_REGISTRAR, Iface)->Refs);
}

static void reg_clear_locked(ATL_REGISTRAR *r)
{
  for (ULONG i = 0; i < r->Count; i++) {
    atl_free(r->Repls[i].Key);
    atl_free(r->Repls[i].Data);
  }

  atl_free(r->Repls);
  r->Repls = nullptr;
  r->Count = 0;
  r->Cap = 0;
}

static ULONG STDMETHODCALLTYPE reg_release(IRegistrar *This)
{
  ATL_REGISTRAR *r = CONTAINING_RECORD(This, ATL_REGISTRAR, Iface);
  LONG refs = InterlockedDecrement(&r->Refs);
  if (refs == 0) {
    reg_clear_locked(r);
    atl_free(r);
    InterlockedDecrement(&g_atl_objects);
  }

  return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE reg_add_repl(
  IRegistrar *This, LPCOLESTR key, LPCOLESTR data)
{
  if (!key || !data) {
    return E_INVALIDARG;
  }

  ATL_REGISTRAR *r = CONTAINING_RECORD(This, ATL_REGISTRAR, Iface);
  AcquireSRWLockExclusive(&r->Lock);
  for (ULONG i = 0; i < r->Count; i++) {
    if (CompareStringOrdinal(r->Repls[i].Key, -1, key, -1, TRUE) ==
        CSTR_EQUAL) {
      LPWSTR copy = atl_strdup(data);
      if (!copy) {
        ReleaseSRWLockExclusive(&r->Lock);
        return E_OUTOFMEMORY;
      }

      atl_free(r->Repls[i].Data);
      r->Repls[i].Data = copy;
      ReleaseSRWLockExclusive(&r->Lock);
      return S_OK;
    }
  }

  if (r->Count == r->Cap) {
    ULONG cap = r->Cap ? r->Cap * 2u : 8u;
    ATL_REPL *arr = atl_alloc(cap * sizeof(*arr));
    if (!arr) {
      ReleaseSRWLockExclusive(&r->Lock);
      return E_OUTOFMEMORY;
    }

    if (r->Repls) {
      memcpy(arr, r->Repls, r->Count * sizeof(*arr));
      atl_free(r->Repls);
    }

    r->Repls = arr;
    r->Cap = cap;
  }

  r->Repls[r->Count].Key = atl_strdup(key);
  r->Repls[r->Count].Data = atl_strdup(data);
  r->Count++;
  ReleaseSRWLockExclusive(&r->Lock);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE reg_clear_repl(IRegistrar *This)
{
  ATL_REGISTRAR *r = CONTAINING_RECORD(This, ATL_REGISTRAR, Iface);
  AcquireSRWLockExclusive(&r->Lock);
  reg_clear_locked(r);
  ReleaseSRWLockExclusive(&r->Lock);
  return S_OK;
}

static void reg_expand_token(
  ATL_REGISTRAR *r, LPCWSTR src, WCHAR *dst, SIZE_T cap)
{
  SIZE_T pos = 0;
  for (LPCWSTR p = src; *p && pos + 1 < cap;) {
    if (*p == L'%') {
      LPCWSTR end = p + 1;
      while (*end && *end != L'%') {
        end++;
      }

      if (*end == L'%' && end > p + 1) {
        WCHAR var[64];
        SIZE_T vlen = (SIZE_T)(end - (p + 1));
        if (vlen < 64) {
          memcpy(var, p + 1, vlen * sizeof(WCHAR));
          var[vlen] = 0;
          LPCWSTR val = nullptr;
          AcquireSRWLockShared(&r->Lock);
          for (ULONG i = 0; i < r->Count; i++) {
            if (CompareStringOrdinal(r->Repls[i].Key, -1, var, -1, TRUE) ==
                CSTR_EQUAL) {
              val = r->Repls[i].Data;
              break;
            }
          }
          ReleaseSRWLockShared(&r->Lock);
          if (val) {
            while (*val && pos + 1 < cap) {
              dst[pos++] = *val++;
            }

            p = end + 1;
            continue;
          }
        }
      }
    }

    dst[pos++] = *p++;
  }

  dst[pos] = 0;
}

static HRESULT reg_run_script(
  ATL_REGISTRAR *r, LPCWSTR script, BOOL do_register)
{
  if (!script) {
    return E_INVALIDARG;
  }

  WCHAR stack[16][260];
  int depth = 0;
  LPCWSTR p = script;

  while (*p) {
    while (*p == L' ' || *p == L'\t' || *p == L'\r' || *p == L'\n') {
      p++;
    }

    if (!*p) {
      break;
    }

    if (*p == L'}') {
      if (depth > 0) {
        depth--;
      }

      p++;
      continue;
    }

    if (*p == L'{') {
      p++;
      continue;
    }

    WCHAR line[512];
    int llen = 0;
    while (*p && *p != L'\r' && *p != L'\n' && *p != L'{' && *p != L'}' &&
           llen < 511) {
      line[llen++] = *p++;
    }

    while (llen > 0 && (line[llen - 1] == L' ' || line[llen - 1] == L'\t')) {
      llen--;
    }

    line[llen] = 0;
    if (!llen) {
      continue;
    }

    WCHAR expanded[512];
    reg_expand_token(r, line, expanded, 512);

    LPCWSTR tok = expanded;
    BOOL is_val = FALSE;
    if (CompareStringOrdinal(tok, 12, L"ForceRemove ", 12, TRUE) ==
        CSTR_EQUAL) {
      tok += 12;
    }
    else if (CompareStringOrdinal(tok, 9, L"NoRemove ", 9, TRUE) ==
             CSTR_EQUAL) {
      tok += 9;
    }
    else if (CompareStringOrdinal(tok, 4, L"val ", 4, TRUE) == CSTR_EQUAL) {
      is_val = TRUE;
      tok += 4;
    }

    while (*tok == L' ' || *tok == L'\t') {
      tok++;
    }

    LPCWSTR eq = nullptr;
    for (LPCWSTR q = tok; *q; q++) {
      if (*q == L'=') {
        eq = q;
        break;
      }
    }

    WCHAR name[260];
    WCHAR val[260];
    name[0] = 0;
    val[0] = 0;

    if (eq) {
      SIZE_T nlen = (SIZE_T)(eq - tok);
      while (nlen > 0 && (tok[nlen - 1] == L' ' || tok[nlen - 1] == L'\t')) {
        nlen--;
      }

      if (nlen >= 2 && tok[0] == L'\'' && tok[nlen - 1] == L'\'') {
        tok++;
        nlen -= 2;
      }

      if (nlen >= 260) {
        nlen = 259;
      }

      memcpy(name, tok, nlen * sizeof(WCHAR));
      name[nlen] = 0;

      LPCWSTR v = eq + 1;
      while (*v == L' ' || *v == L'\t') {
        v++;
      }

      if ((v[0] == L's' || v[0] == L'S') && (v[1] == L' ' || v[1] == L'\t')) {
        v += 2;
        while (*v == L' ' || *v == L'\t') {
          v++;
        }
      }

      SIZE_T vlen = (SIZE_T)lstrlenW(v);
      if (vlen >= 2 && v[0] == L'\'' && v[vlen - 1] == L'\'') {
        v++;
        vlen -= 2;
      }

      if (vlen >= 260) {
        vlen = 259;
      }

      memcpy(val, v, vlen * sizeof(WCHAR));
      val[vlen] = 0;
    }
    else {
      SIZE_T nlen = (SIZE_T)lstrlenW(tok);
      if (nlen >= 2 && tok[0] == L'\'' && tok[nlen - 1] == L'\'') {
        tok++;
        nlen -= 2;
      }

      if (nlen >= 260) {
        nlen = 259;
      }

      memcpy(name, tok, nlen * sizeof(WCHAR));
      name[nlen] = 0;
    }

    if (is_val) {
      if (do_register && depth > 0) {
        atl_reg_set_str(stack[depth - 1], name, val);
      }

      continue;
    }

    WCHAR full[260];
    if (depth == 0) {
      if (CompareStringOrdinal(name, -1, L"HKCR", -1, TRUE) == CSTR_EQUAL) {
        lstrcpyW(full, L"\\Registry\\Machine\\SOFTWARE\\Classes");
      }
      else if (CompareStringOrdinal(name, -1, L"HKLM", -1, TRUE) ==
               CSTR_EQUAL) {
        lstrcpyW(full, L"\\Registry\\Machine");
      }
      else {
        lstrcpyW(full, L"\\Registry\\Machine\\SOFTWARE\\Classes");
      }
    }
    else {
      SIZE_T base_len = (SIZE_T)lstrlenW(stack[depth - 1]);
      SIZE_T add_len = (SIZE_T)lstrlenW(name);
      if (base_len + 1 + add_len < 260) {
        memcpy(full, stack[depth - 1], base_len * sizeof(WCHAR));
        full[base_len] = L'\\';
        memcpy(full + base_len + 1, name, (add_len + 1) * sizeof(WCHAR));
      }
      else {
        lstrcpynW(full, stack[depth - 1], 260);
      }
    }

    if (do_register) {
      if (eq) {
        atl_reg_set_str(full, nullptr, val);
      }
    }
    else if (depth > 0) {
      atl_reg_delete_key(full);
    }

    while (*p == L' ' || *p == L'\t' || *p == L'\r' || *p == L'\n') {
      p++;
    }

    if (*p == L'{') {
      if (depth < 16) {
        lstrcpynW(stack[depth], full, 260);
        depth++;
      }

      p++;
    }
  }

  return S_OK;
}

static HRESULT reg_exec_res(
  IRegistrar *This, LPCOLESTR path, LPCWSTR res_id, LPCOLESTR res_type,
  BOOL do_register)
{
  if (!path || !res_type) {
    return E_INVALIDARG;
  }

  HMODULE mod = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_AS_DATAFILE);
  if (!mod) {
    return HRESULT_FROM_WIN32(GetLastError());
  }

  HRSRC hrsrc = FindResourceW(mod, res_id, res_type);
  if (!hrsrc) {
    FreeLibrary(mod);
    return HRESULT_FROM_WIN32(GetLastError());
  }

  HGLOBAL hglob = LoadResource(mod, hrsrc);
  DWORD sz = SizeofResource(mod, hrsrc);
  const CHAR *raw = hglob ? (const CHAR *)LockResource(hglob) : nullptr;
  HRESULT hr = E_FAIL;

  if (raw && sz > 0) {
    int wlen = MultiByteToWideChar(CP_ACP, 0, raw, (int)sz, nullptr, 0);
    if (wlen > 0) {
      LPWSTR script = atl_alloc(((SIZE_T)wlen + 1) * sizeof(WCHAR));
      if (script) {
        MultiByteToWideChar(CP_ACP, 0, raw, (int)sz, script, wlen);
        script[wlen] = 0;
        hr = reg_run_script(
          CONTAINING_RECORD(This, ATL_REGISTRAR, Iface), script, do_register);
        atl_free(script);
      }
      else {
        hr = E_OUTOFMEMORY;
      }
    }
  }

  FreeLibrary(mod);
  return hr;
}

static HRESULT STDMETHODCALLTYPE reg_res_reg_sz(
  IRegistrar *This, LPCOLESTR path, LPCOLESTR id, LPCOLESTR type)
{
  return reg_exec_res(This, path, id, type, TRUE);
}

static HRESULT STDMETHODCALLTYPE reg_res_unreg_sz(
  IRegistrar *This, LPCOLESTR path, LPCOLESTR id, LPCOLESTR type)
{
  return reg_exec_res(This, path, id, type, FALSE);
}

static HRESULT reg_exec_file(
  IRegistrar *This, LPCOLESTR path, BOOL do_register)
{
  if (!path) {
    return E_INVALIDARG;
  }

  HANDLE hf = CreateFileW(
    path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
    FILE_ATTRIBUTE_NORMAL, nullptr);
  if (hf == INVALID_HANDLE_VALUE) {
    return HRESULT_FROM_WIN32(GetLastError());
  }

  DWORD sz = GetFileSize(hf, nullptr);
  if (sz == INVALID_FILE_SIZE || sz > 262144u) {
    CloseHandle(hf);
    return E_FAIL;
  }

  CHAR *raw = atl_alloc((SIZE_T)sz + 1);
  if (!raw) {
    CloseHandle(hf);
    return E_OUTOFMEMORY;
  }

  DWORD got = 0;
  BOOL ok = ReadFile(hf, raw, sz, &got, nullptr);
  CloseHandle(hf);

  HRESULT hr = E_FAIL;
  if (ok && got > 0) {
    int wlen = MultiByteToWideChar(CP_ACP, 0, raw, (int)got, nullptr, 0);
    if (wlen > 0) {
      LPWSTR script = atl_alloc(((SIZE_T)wlen + 1) * sizeof(WCHAR));
      if (script) {
        MultiByteToWideChar(CP_ACP, 0, raw, (int)got, script, wlen);
        script[wlen] = 0;
        hr = reg_run_script(
          CONTAINING_RECORD(This, ATL_REGISTRAR, Iface), script, do_register);
        atl_free(script);
      }
    }
  }

  atl_free(raw);
  return hr;
}

static HRESULT STDMETHODCALLTYPE reg_file_reg(IRegistrar *This, LPCOLESTR path)
{
  return reg_exec_file(This, path, TRUE);
}

static HRESULT STDMETHODCALLTYPE reg_file_unreg(
  IRegistrar *This, LPCOLESTR path)
{
  return reg_exec_file(This, path, FALSE);
}

static HRESULT STDMETHODCALLTYPE reg_str_reg(IRegistrar *This, LPCOLESTR data)
{
  return reg_run_script(
    CONTAINING_RECORD(This, ATL_REGISTRAR, Iface), data, TRUE);
}

static HRESULT STDMETHODCALLTYPE reg_str_unreg(
  IRegistrar *This, LPCOLESTR data)
{
  return reg_run_script(
    CONTAINING_RECORD(This, ATL_REGISTRAR, Iface), data, FALSE);
}

static HRESULT STDMETHODCALLTYPE reg_res_reg(
  IRegistrar *This, LPCOLESTR path, UINT id, LPCOLESTR type)
{
  return reg_exec_res(
    This, path, (LPCWSTR)(ULONG_PTR)(WORD)id, type, TRUE);
}

static HRESULT STDMETHODCALLTYPE reg_res_unreg(
  IRegistrar *This, LPCOLESTR path, UINT id, LPCOLESTR type)
{
  return reg_exec_res(
    This, path, (LPCWSTR)(ULONG_PTR)(WORD)id, type, FALSE);
}

static const IRegistrarVtbl g_reg_vtbl = {
  reg_qi,
  reg_addref,
  reg_release,
  reg_add_repl,
  reg_clear_repl,
  reg_res_reg_sz,
  reg_res_unreg_sz,
  reg_file_reg,
  reg_file_unreg,
  reg_str_reg,
  reg_str_unreg,
  reg_res_reg,
  reg_res_unreg,
};

static HRESULT atl_registrar_create(REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }

  *ppv = nullptr;
  ATL_REGISTRAR *r = atl_alloc(sizeof(*r));
  if (!r) {
    return E_OUTOFMEMORY;
  }

  r->Iface.lpVtbl = &g_reg_vtbl;
  r->Refs = 1;
  InitializeSRWLock(&r->Lock);
  InterlockedIncrement(&g_atl_objects);

  HRESULT hr = reg_qi(&r->Iface, riid, ppv);
  reg_release(&r->Iface);
  return hr;
}

/* ------------------------------------------------------------------ Factory */

static HRESULT STDMETHODCALLTYPE reg_cf_qi(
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

static ULONG STDMETHODCALLTYPE reg_cf_addref(IClassFactory *This)
{
  return 2;
}

static ULONG STDMETHODCALLTYPE reg_cf_release(IClassFactory *This)
{
  return 1;
}

static HRESULT STDMETHODCALLTYPE reg_cf_create(
  IClassFactory *This, IUnknown *outer, REFIID riid, void **ppv)
{
  if (outer) {
    return CLASS_E_NOAGGREGATION;
  }

  return atl_registrar_create(riid, ppv);
}

static HRESULT STDMETHODCALLTYPE reg_cf_lock(IClassFactory *This, BOOL lock)
{
  if (lock) {
    InterlockedIncrement(&g_atl_locks);
  }
  else {
    InterlockedDecrement(&g_atl_locks);
  }

  return S_OK;
}

static const IClassFactoryVtbl g_reg_cf_vtbl = {
  reg_cf_qi,
  reg_cf_addref,
  reg_cf_release,
  reg_cf_create,
  reg_cf_lock,
};

static IClassFactory g_reg_cf = {&g_reg_cf_vtbl};

/* ------------------------------------------------------------------ AxHost */

typedef struct ATL_AX_HOST {
  IOleClientSite ClientSite;
  IOleInPlaceSite InPlaceSite;
  LONG Refs;
  HWND Hwnd;
  IUnknown *Control;
} ATL_AX_HOST;

static ATL_AX_HOST *ax_from_cs(IOleClientSite *p)
{
  return CONTAINING_RECORD(p, ATL_AX_HOST, ClientSite);
}

static ATL_AX_HOST *ax_from_ips(IOleInPlaceSite *p)
{
  return CONTAINING_RECORD(p, ATL_AX_HOST, InPlaceSite);
}

static HRESULT STDMETHODCALLTYPE ax_cs_qi(
  IOleClientSite *This, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }

  *ppv = nullptr;
  ATL_AX_HOST *h = ax_from_cs(This);
  if (IsEqualIID(riid, &IID_IUnknown) ||
      IsEqualIID(riid, &IID_IOleClientSite_)) {
    *ppv = &h->ClientSite;
  }
  else if (IsEqualIID(riid, &IID_IOleInPlaceSite_)) {
    *ppv = &h->InPlaceSite;
  }
  else {
    return E_NOINTERFACE;
  }

  InterlockedIncrement(&h->Refs);
  return S_OK;
}

static ULONG STDMETHODCALLTYPE ax_cs_addref(IOleClientSite *This)
{
  return (ULONG)InterlockedIncrement(&ax_from_cs(This)->Refs);
}

static ULONG STDMETHODCALLTYPE ax_cs_release(IOleClientSite *This)
{
  ATL_AX_HOST *h = ax_from_cs(This);
  LONG refs = InterlockedDecrement(&h->Refs);
  if (refs == 0) {
    if (h->Control) {
      h->Control->lpVtbl->Release(h->Control);
    }

    atl_free(h);
    InterlockedDecrement(&g_atl_objects);
  }

  return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE ax_cs_save(IOleClientSite *This)
{
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE ax_cs_get_moniker(
  IOleClientSite *This, DWORD assign, DWORD which, IMoniker **mk)
{
  if (mk) {
    *mk = nullptr;
  }

  return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE ax_cs_get_container(
  IOleClientSite *This, void **container)
{
  if (container) {
    *container = nullptr;
  }

  return E_NOINTERFACE;
}

static HRESULT STDMETHODCALLTYPE ax_cs_show_obj(IOleClientSite *This)
{
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE ax_cs_on_show(IOleClientSite *This, BOOL show)
{
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE ax_cs_req_layout(IOleClientSite *This)
{
  return E_NOTIMPL;
}

static const IOleClientSiteVtbl g_ax_cs_vtbl = {
  ax_cs_qi,
  ax_cs_addref,
  ax_cs_release,
  ax_cs_save,
  ax_cs_get_moniker,
  ax_cs_get_container,
  ax_cs_show_obj,
  ax_cs_on_show,
  ax_cs_req_layout,
};

static HRESULT STDMETHODCALLTYPE ax_ips_qi(
  IOleInPlaceSite *This, REFIID riid, void **ppv)
{
  return ax_cs_qi(&ax_from_ips(This)->ClientSite, riid, ppv);
}

static ULONG STDMETHODCALLTYPE ax_ips_addref(IOleInPlaceSite *This)
{
  return ax_cs_addref(&ax_from_ips(This)->ClientSite);
}

static ULONG STDMETHODCALLTYPE ax_ips_release(IOleInPlaceSite *This)
{
  return ax_cs_release(&ax_from_ips(This)->ClientSite);
}

static HRESULT STDMETHODCALLTYPE ax_ips_get_window(
  IOleInPlaceSite *This, HWND *hwnd)
{
  if (!hwnd) {
    return E_POINTER;
  }

  *hwnd = ax_from_ips(This)->Hwnd;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE ax_ips_ctx_help(
  IOleInPlaceSite *This, BOOL enter)
{
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE ax_ips_can_activate(IOleInPlaceSite *This)
{
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE ax_ips_on_activate(IOleInPlaceSite *This)
{
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE ax_ips_on_ui_activate(IOleInPlaceSite *This)
{
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE ax_ips_get_win_ctx(
  IOleInPlaceSite *This, IOleInPlaceFrame **frame, void **doc, LPRECT pos,
  LPRECT clip, LPOLEINPLACEFRAMEINFO info)
{
  ATL_AX_HOST *h = ax_from_ips(This);
  if (frame) {
    *frame = nullptr;
  }

  if (doc) {
    *doc = nullptr;
  }

  RECT rc = {0, 0, 0, 0};
  atl_ensure_user32();
  if (g_pGetClientRect && h->Hwnd) {
    g_pGetClientRect(h->Hwnd, &rc);
  }

  if (pos) {
    *pos = rc;
  }

  if (clip) {
    *clip = rc;
  }

  if (info) {
    memset(info, 0, sizeof(*info));
    info->cb = sizeof(*info);
    info->hwndFrame = h->Hwnd;
  }

  return S_OK;
}

static HRESULT STDMETHODCALLTYPE ax_ips_scroll(
  IOleInPlaceSite *This, SIZE extent)
{
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE ax_ips_on_ui_deactivate(
  IOleInPlaceSite *This, BOOL undoable)
{
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE ax_ips_on_deactivate(IOleInPlaceSite *This)
{
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE ax_ips_discard_undo(IOleInPlaceSite *This)
{
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE ax_ips_deactivate_undo(IOleInPlaceSite *This)
{
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE ax_ips_on_pos_change(
  IOleInPlaceSite *This, LPCRECT pos)
{
  return S_OK;
}

static const IOleInPlaceSiteVtbl g_ax_ips_vtbl = {
  ax_ips_qi,
  ax_ips_addref,
  ax_ips_release,
  ax_ips_get_window,
  ax_ips_ctx_help,
  ax_ips_can_activate,
  ax_ips_on_activate,
  ax_ips_on_ui_activate,
  ax_ips_get_win_ctx,
  ax_ips_scroll,
  ax_ips_on_ui_deactivate,
  ax_ips_on_deactivate,
  ax_ips_discard_undo,
  ax_ips_deactivate_undo,
  ax_ips_on_pos_change,
};

/* ------------------------------------------------------------------ Core */

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, PVOID reserved)
{
  if (reason == DLL_PROCESS_ATTACH) {
    g_atl_module = instance;
    g_atl_version = ATL_BUILD_VER;
    DisableThreadLibraryCalls(instance);
  }

  return TRUE;
}

DWORD WINAPI AtlGetVersion(void *pReserved)
{
  if (pReserved) {
    return g_atl_version;
  }

  return g_atl_version;
}

HRESULT WINAPI DllCanUnloadNow(void)
{
  LONG objs = InterlockedCompareExchange(&g_atl_objects, 0, 0);
  LONG locks = InterlockedCompareExchange(&g_atl_locks, 0, 0);
  return (objs == 0 && locks == 0) ? S_OK : S_FALSE;
}

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void **result)
{
  if (!result) {
    return E_POINTER;
  }

  *result = nullptr;
  if (!clsid || !riid) {
    return E_INVALIDARG;
  }

  if (IsEqualCLSID(clsid, &CLSID_Registrar_)) {
    return reg_cf_qi(&g_reg_cf, riid, result);
  }

  return CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI DllRegisterServer(void)
{
  WCHAR dll_path[260];
  DWORD len = GetModuleFileNameW(g_atl_module, dll_path, 260);
  if (!len || len >= 260) {
    lstrcpyW(dll_path, L"atl.dll");
  }

  static const WCHAR clsid_k[] =
    L"\\Registry\\Machine\\SOFTWARE\\Classes\\CLSID\\"
    L"{44EC053A-400F-11D0-9DCD-00A0C90391D3}";
  static const WCHAR ip_k[] =
    L"\\Registry\\Machine\\SOFTWARE\\Classes\\CLSID\\"
    L"{44EC053A-400F-11D0-9DCD-00A0C90391D3}\\InprocServer32";
  static const WCHAR prog_k[] =
    L"\\Registry\\Machine\\SOFTWARE\\Classes\\ATL.Registrar";

  atl_reg_set_str(clsid_k, nullptr, L"Registrar Class");
  atl_reg_set_str(ip_k, nullptr, dll_path);
  atl_reg_set_str(ip_k, L"ThreadingModel", L"Both");
  atl_reg_set_str(prog_k, nullptr, L"Registrar Class");
  return S_OK;
}

HRESULT WINAPI DllUnregisterServer(void)
{
  atl_reg_delete_key(
    L"\\Registry\\Machine\\SOFTWARE\\Classes\\CLSID\\"
    L"{44EC053A-400F-11D0-9DCD-00A0C90391D3}\\InprocServer32");
  atl_reg_delete_key(
    L"\\Registry\\Machine\\SOFTWARE\\Classes\\CLSID\\"
    L"{44EC053A-400F-11D0-9DCD-00A0C90391D3}");
  atl_reg_delete_key(L"\\Registry\\Machine\\SOFTWARE\\Classes\\ATL.Registrar");
  return S_OK;
}

IUnknown *WINAPI AtlComPtrAssign(IUnknown **pointer, IUnknown *value)
{
  if (!pointer) {
    return nullptr;
  }

  if (value) {
    value->lpVtbl->AddRef(value);
  }

  if (*pointer) {
    (*pointer)->lpVtbl->Release(*pointer);
  }

  *pointer = value;
  return value;
}

IUnknown *WINAPI AtlComQIPtrAssign(
  IUnknown **pointer, IUnknown *value, REFIID riid)
{
  if (!pointer) {
    return nullptr;
  }

  IUnknown *asked = nullptr;
  if (value) {
    value->lpVtbl->QueryInterface(value, riid, (void **)&asked);
  }

  if (*pointer) {
    (*pointer)->lpVtbl->Release(*pointer);
  }

  *pointer = asked;
  return asked;
}

HRESULT WINAPI AtlInternalQueryInterface(
  void *object, const ATL_INTMAP_ENTRY *entries, REFIID riid, void **result)
{
  if (!result) {
    return E_POINTER;
  }

  *result = nullptr;
  if (!object || !entries || !riid) {
    return E_INVALIDARG;
  }

  if (IsEqualIID(riid, &IID_IUnknown)) {
    for (const ATL_INTMAP_ENTRY *e = entries; e->Function; e++) {
      if (e->Function == 1) {
        IUnknown *unknown = (IUnknown *)((BYTE *)object + e->Offset);
        unknown->lpVtbl->AddRef(unknown);
        *result = unknown;
        return S_OK;
      }
    }

    return E_NOINTERFACE;
  }

  for (const ATL_INTMAP_ENTRY *e = entries; e->Function; e++) {
    BOOL match = (!e->Iid) || IsEqualIID(e->Iid, riid);
    if (!match) {
      continue;
    }

    if (e->Function == 1) {
      IUnknown *unknown = (IUnknown *)((BYTE *)object + e->Offset);
      unknown->lpVtbl->AddRef(unknown);
      *result = unknown;
      return S_OK;
    }

    typedef HRESULT(WINAPI *PFN_QI_ENTRY)(void *, REFIID, void **, ULONG_PTR);
    HRESULT hr = ((PFN_QI_ENTRY)e->Function)(object, riid, result, e->Offset);
    if (hr == S_OK || (!e->Iid && FAILED(hr) && hr != E_NOINTERFACE)) {
      return hr;
    }
  }

  return E_NOINTERFACE;
}

/* ------------------------------------------------------------------ Advise */

HRESULT WINAPI AtlAdvise(
  IUnknown *pUnkCP, IUnknown *pUnk, const IID *iid, LPDWORD pdw)
{
  if (!pUnkCP || !pUnk || !iid || !pdw) {
    return E_INVALIDARG;
  }

  *pdw = 0;
  IConnectionPointContainer *cpc = nullptr;
  HRESULT hr = pUnkCP->lpVtbl->QueryInterface(
    pUnkCP, &IID_IConnectionPointContainer, (void **)&cpc);
  if (FAILED(hr) || !cpc) {
    return FAILED(hr) ? hr : E_NOINTERFACE;
  }

  IConnectionPoint *cp = nullptr;
  hr = cpc->lpVtbl->FindConnectionPoint(cpc, iid, &cp);
  cpc->lpVtbl->Release(cpc);
  if (FAILED(hr) || !cp) {
    return FAILED(hr) ? hr : CONNECT_E_NOCONNECTION;
  }

  hr = cp->lpVtbl->Advise(cp, pUnk, pdw);
  cp->lpVtbl->Release(cp);
  return hr;
}

HRESULT WINAPI AtlUnadvise(IUnknown *pUnkCP, const IID *iid, DWORD dw)
{
  if (!pUnkCP || !iid) {
    return E_INVALIDARG;
  }

  IConnectionPointContainer *cpc = nullptr;
  HRESULT hr = pUnkCP->lpVtbl->QueryInterface(
    pUnkCP, &IID_IConnectionPointContainer, (void **)&cpc);
  if (FAILED(hr) || !cpc) {
    return FAILED(hr) ? hr : E_NOINTERFACE;
  }

  IConnectionPoint *cp = nullptr;
  hr = cpc->lpVtbl->FindConnectionPoint(cpc, iid, &cp);
  cpc->lpVtbl->Release(cpc);
  if (FAILED(hr) || !cp) {
    return FAILED(hr) ? hr : CONNECT_E_NOCONNECTION;
  }

  hr = cp->lpVtbl->Unadvise(cp, dw);
  cp->lpVtbl->Release(cp);
  return hr;
}

/* ------------------------------------------------------------------ Marshal */

HRESULT WINAPI AtlFreeMarshalStream(IStream *pStream)
{
  if (!pStream) {
    return S_OK;
  }

  atl_ensure_ole32();
  LARGE_INTEGER zero = {.QuadPart = 0};
  pStream->lpVtbl->Seek(pStream, zero, STREAM_SEEK_SET, nullptr);
  if (g_pCoReleaseMarshalData) {
    g_pCoReleaseMarshalData(pStream);
  }

  pStream->lpVtbl->Release(pStream);
  return S_OK;
}

HRESULT WINAPI AtlMarshalPtrInProc(
  IUnknown *pUnk, const IID *iid, IStream **ppStream)
{
  if (!iid || !ppStream) {
    return E_INVALIDARG;
  }

  *ppStream = nullptr;
  atl_ensure_ole32();
  if (!g_pCoMarshalIT) {
    return E_FAIL;
  }

  return g_pCoMarshalIT(iid, pUnk, ppStream);
}

HRESULT WINAPI AtlUnmarshalPtr(
  IStream *pStream, const IID *iid, IUnknown **ppUnk)
{
  if (!pStream || !iid || !ppUnk) {
    return E_INVALIDARG;
  }

  *ppUnk = nullptr;
  atl_ensure_ole32();
  if (!g_pCoUnmarshalIT) {
    return E_FAIL;
  }

  return g_pCoUnmarshalIT(pStream, iid, (void **)ppUnk);
}

/* ------------------------------------------------------------------ GDI/UI */

static void atl_get_screen_dpi(LONG *dpi_x, LONG *dpi_y)
{
  *dpi_x = 96;
  *dpi_y = 96;
  atl_ensure_user32();
  atl_ensure_gdi32();
  if (g_pGetDC && g_pReleaseDC && g_pGetDeviceCaps) {
    HDC hdc = g_pGetDC(nullptr);
    if (hdc) {
      int lx = g_pGetDeviceCaps(hdc, LOGPIXELSX);
      int ly = g_pGetDeviceCaps(hdc, LOGPIXELSY);
      g_pReleaseDC(nullptr, hdc);
      if (lx > 0) {
        *dpi_x = lx;
      }

      if (ly > 0) {
        *dpi_y = ly;
      }
    }
  }
}

void WINAPI AtlHiMetricToPixel(
  const SIZEL *lpSizeInHiMetric, LPSIZEL lpSizeInPix)
{
  if (!lpSizeInHiMetric || !lpSizeInPix) {
    return;
  }

  LONG dx = 96;
  LONG dy = 96;
  atl_get_screen_dpi(&dx, &dy);
  LONGLONG cx = (LONGLONG)lpSizeInHiMetric->cx * dx;
  LONGLONG cy = (LONGLONG)lpSizeInHiMetric->cy * dy;
  lpSizeInPix->cx = (LONG)((cx >= 0 ? cx + 1270 : cx - 1270) / 2540);
  lpSizeInPix->cy = (LONG)((cy >= 0 ? cy + 1270 : cy - 1270) / 2540);
}

void WINAPI AtlPixelToHiMetric(
  const SIZEL *lpSizeInPix, LPSIZEL lpSizeInHiMetric)
{
  if (!lpSizeInPix || !lpSizeInHiMetric) {
    return;
  }

  LONG dx = 96;
  LONG dy = 96;
  atl_get_screen_dpi(&dx, &dy);
  LONGLONG cx = (LONGLONG)lpSizeInPix->cx * 2540;
  LONGLONG cy = (LONGLONG)lpSizeInPix->cy * 2540;
  lpSizeInHiMetric->cx = (LONG)((cx >= 0 ? cx + dx / 2 : cx - dx / 2) / dx);
  lpSizeInHiMetric->cy = (LONG)((cy >= 0 ? cy + dy / 2 : cy - dy / 2) / dy);
}

LPDEVMODEA WINAPI AtlDevModeW2A(
  LPDEVMODEA lpDevModeA, const DEVMODEW *lpDevModeW)
{
  if (!lpDevModeA || !lpDevModeW) {
    return nullptr;
  }

  memset(lpDevModeA, 0, sizeof(*lpDevModeA));
  WideCharToMultiByte(
    CP_ACP, 0, lpDevModeW->dmDeviceName, CCHDEVICENAME,
    (LPSTR)lpDevModeA->dmDeviceName, CCHDEVICENAME, nullptr, nullptr);
  lpDevModeA->dmDeviceName[CCHDEVICENAME - 1] = 0;

  lpDevModeA->dmSpecVersion = lpDevModeW->dmSpecVersion;
  lpDevModeA->dmDriverVersion = lpDevModeW->dmDriverVersion;
  lpDevModeA->dmSize = sizeof(DEVMODEA);
  lpDevModeA->dmDriverExtra = lpDevModeW->dmDriverExtra;
  lpDevModeA->dmFields = lpDevModeW->dmFields;
  lpDevModeA->dmPosition = lpDevModeW->dmPosition;
  lpDevModeA->dmDisplayOrientation = lpDevModeW->dmDisplayOrientation;
  lpDevModeA->dmDisplayFixedOutput = lpDevModeW->dmDisplayFixedOutput;
  lpDevModeA->dmColor = lpDevModeW->dmColor;
  lpDevModeA->dmDuplex = lpDevModeW->dmDuplex;
  lpDevModeA->dmYResolution = lpDevModeW->dmYResolution;
  lpDevModeA->dmTTOption = lpDevModeW->dmTTOption;
  lpDevModeA->dmCollate = lpDevModeW->dmCollate;

  WideCharToMultiByte(
    CP_ACP, 0, lpDevModeW->dmFormName, CCHFORMNAME,
    (LPSTR)lpDevModeA->dmFormName, CCHFORMNAME, nullptr, nullptr);
  lpDevModeA->dmFormName[CCHFORMNAME - 1] = 0;

  lpDevModeA->dmLogPixels = lpDevModeW->dmLogPixels;
  lpDevModeA->dmBitsPerPel = lpDevModeW->dmBitsPerPel;
  lpDevModeA->dmPelsWidth = lpDevModeW->dmPelsWidth;
  lpDevModeA->dmPelsHeight = lpDevModeW->dmPelsHeight;
  lpDevModeA->dmDisplayFlags = lpDevModeW->dmDisplayFlags;
  lpDevModeA->dmDisplayFrequency = lpDevModeW->dmDisplayFrequency;
  lpDevModeA->dmICMMethod = lpDevModeW->dmICMMethod;
  lpDevModeA->dmICMIntent = lpDevModeW->dmICMIntent;
  lpDevModeA->dmMediaType = lpDevModeW->dmMediaType;
  lpDevModeA->dmDitherType = lpDevModeW->dmDitherType;
  lpDevModeA->dmReserved1 = lpDevModeW->dmReserved1;
  lpDevModeA->dmReserved2 = lpDevModeW->dmReserved2;
  lpDevModeA->dmPanningWidth = lpDevModeW->dmPanningWidth;
  lpDevModeA->dmPanningHeight = lpDevModeW->dmPanningHeight;

  if (lpDevModeW->dmDriverExtra > 0 && lpDevModeW->dmSize >= sizeof(DEVMODEW)) {
    memcpy(
      (BYTE *)lpDevModeA + sizeof(DEVMODEA),
      (const BYTE *)lpDevModeW + lpDevModeW->dmSize,
      lpDevModeW->dmDriverExtra);
  }

  return lpDevModeA;
}

HDC WINAPI AtlCreateTargetDC(HDC hdc, DVTARGETDEVICE *ptd)
{
  atl_ensure_gdi32();
  if (!g_pCreateDCW) {
    return nullptr;
  }

  if (ptd && ptd->tdDriverNameOffset) {
    const BYTE *base = (const BYTE *)ptd;
    LPCWSTR driver = (LPCWSTR)(base + ptd->tdDriverNameOffset);
    LPCWSTR device = ptd->tdDeviceNameOffset
                       ? (LPCWSTR)(base + ptd->tdDeviceNameOffset)
                       : nullptr;
    LPCWSTR port = ptd->tdPortNameOffset
                     ? (LPCWSTR)(base + ptd->tdPortNameOffset)
                     : nullptr;
    const DEVMODEW *dm = ptd->tdExtDevmodeOffset
                           ? (const DEVMODEW *)(base + ptd->tdExtDevmodeOffset)
                           : nullptr;
    return g_pCreateDCW(driver, device, port, dm);
  }

  return g_pCreateDCW(L"DISPLAY", nullptr, nullptr, nullptr);
}

BOOL WINAPI AtlWaitWithMessageLoop(HANDLE hEvent)
{
  atl_ensure_user32();
  if (!g_pMsgWaitForMultipleObjects || !g_pPeekMessageW ||
      !g_pTranslateMessage || !g_pDispatchMessageW) {
    return WaitForSingleObject(hEvent, INFINITE) == WAIT_OBJECT_0;
  }

  for (;;) {
    DWORD ret = g_pMsgWaitForMultipleObjects(
      1, &hEvent, FALSE, INFINITE, QS_ALLINPUT);
    if (ret == WAIT_OBJECT_0) {
      return TRUE;
    }

    if (ret != WAIT_OBJECT_0 + 1) {
      return FALSE;
    }

    MSG msg;
    while (g_pPeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      if (msg.message == WM_QUIT) {
        if (g_pPostQuitMessage) {
          g_pPostQuitMessage((int)msg.wParam);
        }

        return FALSE;
      }

      g_pTranslateMessage(&msg);
      g_pDispatchMessageW(&msg);
    }
  }
}

/* ------------------------------------------------------------------ ErrInfo */

static HRESULT atl_set_error_info_impl(
  const CLSID *clsid, LPCOLESTR desc, DWORD help_id, LPCOLESTR help_file,
  const IID *iid, HRESULT hres)
{
  atl_ensure_ole32();
  atl_ensure_oleaut32();
  if (g_pCreateErrorInfo && g_pSetErrorInfo) {
    ICreateErrorInfo *cei = nullptr;
    if (SUCCEEDED(g_pCreateErrorInfo(&cei)) && cei) {
      if (iid) {
        cei->lpVtbl->SetGUID(cei, iid);
      }

      if (clsid && g_pProgIDFromCLSID) {
        LPOLESTR progid = nullptr;
        if (SUCCEEDED(g_pProgIDFromCLSID(clsid, &progid)) && progid) {
          cei->lpVtbl->SetSource(cei, progid);
          if (g_pCoTaskMemFree) {
            g_pCoTaskMemFree(progid);
          }
        }
      }

      if (desc && *desc) {
        cei->lpVtbl->SetDescription(cei, (LPOLESTR)desc);
      }

      if (help_file && *help_file) {
        cei->lpVtbl->SetHelpFile(cei, (LPOLESTR)help_file);
      }

      cei->lpVtbl->SetHelpContext(cei, help_id);

      IErrorInfo *ei = nullptr;
      if (SUCCEEDED(cei->lpVtbl->QueryInterface(
            cei, &IID_IErrorInfo, (void **)&ei)) &&
          ei) {
        g_pSetErrorInfo(0, ei);
        ei->lpVtbl->Release(ei);
      }

      cei->lpVtbl->Release(cei);
    }
  }

  return hres ? hres : DISP_E_EXCEPTION;
}

HRESULT WINAPI AtlSetErrorInfo(
  const CLSID *clsid, LPCOLESTR lpszDesc, DWORD dwHelpID,
  LPCOLESTR lpszHelpFile, const IID *iid, HRESULT hRes, HINSTANCE hInst)
{
  WCHAR buf[1024];
  LPCOLESTR use_desc = lpszDesc;
  if (lpszDesc && (((ULONG_PTR)lpszDesc >> 16) == 0)) {
    buf[0] = 0;
    atl_ensure_user32();
    if (g_pLoadStringW) {
      g_pLoadStringW(hInst, (UINT)(ULONG_PTR)lpszDesc, buf, 1024);
    }

    use_desc = buf;
  }

  return atl_set_error_info_impl(
    clsid, use_desc, dwHelpID, lpszHelpFile, iid, hRes);
}

HRESULT WINAPI AtlSetErrorInfo2(
  const CLSID *clsid, UINT nID, DWORD dwHelpID, LPCOLESTR lpszHelpFile,
  const IID *iid, HRESULT hRes, HINSTANCE hInst, LPCOLESTR lpszDesc)
{
  WCHAR buf[1024];
  buf[0] = 0;
  atl_ensure_user32();
  int got = 0;
  if (g_pLoadStringW && nID) {
    got = g_pLoadStringW(hInst, nID, buf, 1024);
  }

  LPCOLESTR use_desc = (got > 0) ? buf : lpszDesc;
  return atl_set_error_info_impl(
    clsid, use_desc, dwHelpID, lpszHelpFile, iid, hRes);
}

/* ------------------------------------------------------------------ Module */

HRESULT WINAPI AtlModuleInit(
  _ATL_MODULE *pM, _ATL_OBJMAP_ENTRY *p, HINSTANCE h)
{
  if (!pM) {
    return E_INVALIDARG;
  }

  if (pM->cbSize < offsetof(_ATL_MODULE, dwAtlBuildVer)) {
    return E_INVALIDARG;
  }

  pM->m_pObjMap = p;
  pM->m_hInst = h;
  pM->m_hInstResource = h;
  pM->m_hInstTypeLib = h;
  pM->m_nLockCnt = 0;
  pM->m_hHeap = nullptr;
  InitializeCriticalSection(&pM->m_csTypeInfoHolder);
  InitializeCriticalSection(&pM->m_csWindowCreate);
  InitializeCriticalSection(&pM->m_csObjMap);

  if (pM->cbSize >= offsetof(_ATL_MODULE, m_bDestroyHeap)) {
    pM->dwAtlBuildVer = g_atl_version;
    pM->m_pCreateWndList = nullptr;
  }

  if (pM->cbSize >= offsetof(_ATL_MODULE, pguidVer)) {
    pM->m_bDestroyHeap = FALSE;
  }

  if (pM->cbSize >= offsetof(_ATL_MODULE, m_pTermFuncs) +
                      sizeof(pM->m_pTermFuncs)) {
    pM->m_pTermFuncs = nullptr;
  }

  if (p) {
    for (_ATL_OBJMAP_ENTRY *e = p; e->pclsid; e++) {
      if (e->pfnObjectMain) {
        e->pfnObjectMain(TRUE);
      }
    }
  }

  return S_OK;
}

HRESULT WINAPI AtlModuleAddTermFunc(
  _ATL_MODULE *pM, _ATL_TERMFUNC *pFunc, ULONG_PTR dw)
{
  if (!pM || !pFunc) {
    return E_INVALIDARG;
  }

  if (pM->cbSize < offsetof(_ATL_MODULE, m_pTermFuncs) +
                     sizeof(pM->m_pTermFuncs)) {
    return E_INVALIDARG;
  }

  _ATL_TERMFUNC_ELEM *elem = atl_alloc(sizeof(*elem));
  if (!elem) {
    return E_OUTOFMEMORY;
  }

  elem->pFunc = pFunc;
  elem->dw = dw;

  EnterCriticalSection(&pM->m_csTypeInfoHolder);
  elem->pNext = pM->m_pTermFuncs;
  pM->m_pTermFuncs = elem;
  LeaveCriticalSection(&pM->m_csTypeInfoHolder);
  return S_OK;
}

HRESULT WINAPI AtlModuleTerm(_ATL_MODULE *pM)
{
  if (!pM) {
    return E_INVALIDARG;
  }

  if (pM->cbSize >= offsetof(_ATL_MODULE, m_pTermFuncs) +
                      sizeof(pM->m_pTermFuncs)) {
    _ATL_TERMFUNC_ELEM *cur = pM->m_pTermFuncs;
    pM->m_pTermFuncs = nullptr;
    while (cur) {
      _ATL_TERMFUNC_ELEM *next = cur->pNext;
      if (cur->pFunc) {
        cur->pFunc(cur->dw);
      }

      atl_free(cur);
      cur = next;
    }
  }

  if (pM->m_pObjMap) {
    for (_ATL_OBJMAP_ENTRY *e = pM->m_pObjMap; e->pclsid; e++) {
      if (e->pCF) {
        e->pCF->lpVtbl->Release(e->pCF);
        e->pCF = nullptr;
      }

      if (e->pfnObjectMain) {
        e->pfnObjectMain(FALSE);
      }
    }
  }

  DeleteCriticalSection(&pM->m_csTypeInfoHolder);
  DeleteCriticalSection(&pM->m_csWindowCreate);
  DeleteCriticalSection(&pM->m_csObjMap);

  if (pM->cbSize >= offsetof(_ATL_MODULE, pguidVer) && pM->m_bDestroyHeap &&
      pM->m_hHeap) {
    HeapDestroy(pM->m_hHeap);
    pM->m_hHeap = nullptr;
  }

  return S_OK;
}

void WINAPI AtlModuleAddCreateWndData(
  _ATL_MODULE *pM, _AtlCreateWndData *pData, void *pObject)
{
  if (!pM || !pData) {
    return;
  }

  pData->m_pThis = pObject;
  pData->m_dwThreadID = GetCurrentThreadId();
  EnterCriticalSection(&pM->m_csWindowCreate);
  pData->m_pNext = pM->m_pCreateWndList;
  pM->m_pCreateWndList = pData;
  LeaveCriticalSection(&pM->m_csWindowCreate);
}

void *WINAPI AtlModuleExtractCreateWndData(_ATL_MODULE *pM)
{
  if (!pM) {
    return nullptr;
  }

  DWORD tid = GetCurrentThreadId();
  void *found = nullptr;
  EnterCriticalSection(&pM->m_csWindowCreate);
  _AtlCreateWndData **pp = &pM->m_pCreateWndList;
  while (*pp) {
    if ((*pp)->m_dwThreadID == tid) {
      _AtlCreateWndData *node = *pp;
      *pp = node->m_pNext;
      found = node->m_pThis;
      break;
    }

    pp = &(*pp)->m_pNext;
  }
  LeaveCriticalSection(&pM->m_csWindowCreate);
  return found;
}

HRESULT WINAPI AtlModuleGetClassObject(
  _ATL_MODULE *pM, REFCLSID rclsid, REFIID riid, LPVOID *ppv)
{
  if (!ppv) {
    return E_POINTER;
  }

  *ppv = nullptr;
  if (!pM || !rclsid || !riid) {
    return E_INVALIDARG;
  }

  if (!pM->m_pObjMap) {
    return CLASS_E_CLASSNOTAVAILABLE;
  }

  for (_ATL_OBJMAP_ENTRY *e = pM->m_pObjMap; e->pclsid; e++) {
    if (e->pfnGetClassObject && IsEqualCLSID(rclsid, e->pclsid)) {
      if (!e->pCF) {
        EnterCriticalSection(&pM->m_csObjMap);
        HRESULT hr = S_OK;
        if (!e->pCF) {
          hr = e->pfnGetClassObject(
            (void *)e->pfnCreateInstance, &IID_IUnknown, (void **)&e->pCF);
        }
        LeaveCriticalSection(&pM->m_csObjMap);
        if (FAILED(hr)) {
          return hr;
        }
      }

      if (e->pCF) {
        return e->pCF->lpVtbl->QueryInterface(e->pCF, riid, ppv);
      }
    }
  }

  return CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI AtlModuleRegisterClassObjects(
  _ATL_MODULE *pM, DWORD dwClsContext, DWORD dwFlags)
{
  if (!pM || !pM->m_pObjMap) {
    return E_INVALIDARG;
  }

  atl_ensure_ole32();
  if (!g_pCoRegisterClassObject) {
    return E_FAIL;
  }

  HRESULT hr = S_OK;
  for (_ATL_OBJMAP_ENTRY *e = pM->m_pObjMap; e->pclsid; e++) {
    if (!e->pfnGetClassObject) {
      continue;
    }

    IUnknown *unk = nullptr;
    hr = e->pfnGetClassObject(
      (void *)e->pfnCreateInstance, &IID_IUnknown, (void **)&unk);
    if (FAILED(hr)) {
      break;
    }

    hr = g_pCoRegisterClassObject(
      e->pclsid, unk, dwClsContext, dwFlags, &e->dwRegister);
    if (SUCCEEDED(hr)) {
      e->pCF = unk;
    }
    else {
      unk->lpVtbl->Release(unk);
      break;
    }
  }

  return hr;
}

HRESULT WINAPI AtlModuleRevokeClassObjects(_ATL_MODULE *pM)
{
  if (!pM || !pM->m_pObjMap) {
    return E_INVALIDARG;
  }

  atl_ensure_ole32();
  HRESULT hr = S_OK;
  for (_ATL_OBJMAP_ENTRY *e = pM->m_pObjMap; e->pclsid; e++) {
    if (e->dwRegister && g_pCoRevokeClassObject) {
      HRESULT r = g_pCoRevokeClassObject(e->dwRegister);
      e->dwRegister = 0;
      if (FAILED(r) && SUCCEEDED(hr)) {
        hr = r;
      }
    }

    if (e->pCF) {
      e->pCF->lpVtbl->Release(e->pCF);
      e->pCF = nullptr;
    }
  }

  return hr;
}

HRESULT WINAPI AtlModuleLoadTypeLib(
  _ATL_MODULE *pM, LPCOLESTR lpszIndex, BSTR *pbstrPath, ITypeLib **ppTypeLib)
{
  if (!pM || !pbstrPath || !ppTypeLib) {
    return E_INVALIDARG;
  }

  *pbstrPath = nullptr;
  *ppTypeLib = nullptr;
  atl_ensure_oleaut32();
  if (!g_pLoadTypeLib || !g_pSysAllocString) {
    return E_FAIL;
  }

  WCHAR path[300];
  DWORD len = GetModuleFileNameW(pM->m_hInstTypeLib, path, 260);
  if (!len || len >= 260) {
    return HRESULT_FROM_WIN32(GetLastError());
  }

  if (lpszIndex && *lpszIndex) {
    int ilen = lstrlenW(lpszIndex);
    if (len + (DWORD)ilen < 299) {
      memcpy(path + len, lpszIndex, ((SIZE_T)ilen + 1) * sizeof(WCHAR));
    }
  }

  HRESULT hr = g_pLoadTypeLib(path, ppTypeLib);
  if (FAILED(hr)) {
    WCHAR *dot = nullptr;
    for (WCHAR *q = path; *q; q++) {
      if (*q == L'.') {
        dot = q;
      }
      else if (*q == L'\\' || *q == L'/') {
        dot = nullptr;
      }
    }

    if (dot && (dot - path) < 290) {
      lstrcpyW(dot, L".tlb");
      hr = g_pLoadTypeLib(path, ppTypeLib);
    }
  }

  if (SUCCEEDED(hr)) {
    *pbstrPath = g_pSysAllocString(path);
  }

  return hr;
}

HRESULT WINAPI AtlModuleRegisterTypeLib(
  _ATL_MODULE *pM, LPCOLESTR lpszIndex)
{
  if (!pM) {
    return E_INVALIDARG;
  }

  atl_ensure_oleaut32();
  if (!g_pRegisterTypeLib) {
    return E_FAIL;
  }

  BSTR path = nullptr;
  ITypeLib *tl = nullptr;
  HRESULT hr = AtlModuleLoadTypeLib(pM, lpszIndex, &path, &tl);
  if (SUCCEEDED(hr) && tl) {
    WCHAR dir[300];
    dir[0] = 0;
    if (path) {
      lstrcpynW(dir, path, 300);
      for (int i = lstrlenW(dir) - 1; i >= 0; i--) {
        if (dir[i] == L'\\' || dir[i] == L'/') {
          dir[i + 1] = 0;
          break;
        }
      }
    }

    hr = g_pRegisterTypeLib(tl, path, dir[0] ? dir : nullptr);
    tl->lpVtbl->Release(tl);
  }

  if (path && g_pSysFreeString) {
    g_pSysFreeString(path);
  }

  return hr;
}

HRESULT WINAPI AtlModuleUnRegisterTypeLib(
  _ATL_MODULE *pM, LPCOLESTR lpszIndex)
{
  if (!pM) {
    return E_INVALIDARG;
  }

  atl_ensure_oleaut32();
  if (!g_pUnRegisterTypeLib) {
    return E_FAIL;
  }

  BSTR path = nullptr;
  ITypeLib *tl = nullptr;
  HRESULT hr = AtlModuleLoadTypeLib(pM, lpszIndex, &path, &tl);
  if (SUCCEEDED(hr) && tl) {
    TLIBATTR *attr = nullptr;
    hr = tl->lpVtbl->GetLibAttr(tl, &attr);
    if (SUCCEEDED(hr) && attr) {
      hr = g_pUnRegisterTypeLib(
        &attr->guid, attr->wMajorVerNum, attr->wMinorVerNum, attr->lcid,
        attr->syskind);
      tl->lpVtbl->ReleaseTLibAttr(tl, attr);
    }

    tl->lpVtbl->Release(tl);
  }

  if (path && g_pSysFreeString) {
    g_pSysFreeString(path);
  }

  return hr;
}

HRESULT WINAPI AtlRegisterClassCategoriesHelper(
  REFCLSID clsid, const _ATL_CATMAP_ENTRY *pCatMap, BOOL bRegister)
{
  if (!pCatMap) {
    return S_OK;
  }

  if (!clsid) {
    return E_INVALIDARG;
  }

  atl_ensure_ole32();
  ICatRegister *cat = nullptr;
  if (g_pCoCreateInstance) {
    g_pCoCreateInstance(
      &CLSID_StdComponentCategoriesMgr_, nullptr, CLSCTX_INPROC_SERVER,
      &IID_ICatRegister_, (void **)&cat);
  }

  WCHAR clsid_str[40];
  atl_format_guid(clsid, clsid_str);

  HRESULT hr = S_OK;
  for (const _ATL_CATMAP_ENTRY *e = pCatMap; e->iType != 0; e++) {
    if (!e->pcatid) {
      continue;
    }

    CATID cid = *e->pcatid;
    if (cat) {
      if (e->iType == 1) {
        hr = bRegister
               ? cat->lpVtbl->RegisterClassImplCategories(cat, clsid, 1, &cid)
               : cat->lpVtbl->UnRegisterClassImplCategories(
                   cat, clsid, 1, &cid);
      }
      else if (e->iType == 2) {
        hr = bRegister
               ? cat->lpVtbl->RegisterClassReqCategories(cat, clsid, 1, &cid)
               : cat->lpVtbl->UnRegisterClassReqCategories(
                   cat, clsid, 1, &cid);
      }
    }
    else {
      WCHAR cat_str[40];
      atl_format_guid(&cid, cat_str);
      WCHAR key[260];
      LPCWSTR sub = (e->iType == 1) ? L"\\Implemented Categories\\"
                                    : L"\\Required Categories\\";
      lstrcpyW(key, L"\\Registry\\Machine\\SOFTWARE\\Classes\\CLSID\\");
      lstrcatW(key, clsid_str);
      lstrcatW(key, sub);
      lstrcatW(key, cat_str);
      if (bRegister) {
        atl_reg_set_str(key, nullptr, L"");
      }
      else {
        atl_reg_delete_key(key);
      }
    }
  }

  if (cat) {
    cat->lpVtbl->Release(cat);
  }

  return hr;
}

HRESULT WINAPI AtlModuleRegisterServer(
  _ATL_MODULE *pM, BOOL bRegTypeLib, const CLSID *pCLSID)
{
  if (!pM) {
    return E_INVALIDARG;
  }

  HRESULT hr = S_OK;
  if (pM->m_pObjMap) {
    for (_ATL_OBJMAP_ENTRY *e = pM->m_pObjMap; e->pclsid; e++) {
      if (pCLSID && !IsEqualCLSID(pCLSID, e->pclsid)) {
        continue;
      }

      if (e->pfnUpdateRegistry) {
        hr = e->pfnUpdateRegistry(TRUE);
        if (FAILED(hr)) {
          break;
        }
      }

      if (e->pfnGetCategoryMap) {
        const _ATL_CATMAP_ENTRY *cm = e->pfnGetCategoryMap();
        if (cm) {
          AtlRegisterClassCategoriesHelper(e->pclsid, cm, TRUE);
        }
      }
    }
  }

  if (SUCCEEDED(hr) && bRegTypeLib) {
    hr = AtlModuleRegisterTypeLib(pM, nullptr);
  }

  return hr;
}

HRESULT WINAPI AtlModuleUnregisterServerEx(
  _ATL_MODULE *pM, BOOL bUnRegTypeLib, const CLSID *pCLSID)
{
  if (!pM) {
    return E_INVALIDARG;
  }

  HRESULT hr = S_OK;
  if (pM->m_pObjMap) {
    for (_ATL_OBJMAP_ENTRY *e = pM->m_pObjMap; e->pclsid; e++) {
      if (pCLSID && !IsEqualCLSID(pCLSID, e->pclsid)) {
        continue;
      }

      if (e->pfnGetCategoryMap) {
        const _ATL_CATMAP_ENTRY *cm = e->pfnGetCategoryMap();
        if (cm) {
          AtlRegisterClassCategoriesHelper(e->pclsid, cm, FALSE);
        }
      }

      if (e->pfnUpdateRegistry) {
        HRESULT r = e->pfnUpdateRegistry(FALSE);
        if (FAILED(r) && SUCCEEDED(hr)) {
          hr = r;
        }
      }
    }
  }

  if (SUCCEEDED(hr) && bUnRegTypeLib) {
    hr = AtlModuleUnRegisterTypeLib(pM, nullptr);
  }

  return hr;
}

HRESULT WINAPI AtlModuleUnregisterServer(
  _ATL_MODULE *pM, const CLSID *pCLSID)
{
  return AtlModuleUnregisterServerEx(pM, FALSE, pCLSID);
}

HRESULT WINAPI AtlModuleUpdateRegistryFromResourceD(
  _ATL_MODULE *pM, LPCOLESTR lpszRes, BOOL bRegister,
  _ATL_REGMAP_ENTRY *pMapEntries, IRegistrar *pReg)
{
  if (!pM || !lpszRes) {
    return E_INVALIDARG;
  }

  IRegistrar *reg = pReg;
  BOOL created = FALSE;
  if (!reg) {
    HRESULT hr = atl_registrar_create(&IID_IRegistrar_, (void **)&reg);
    if (FAILED(hr)) {
      return hr;
    }

    created = TRUE;
  }

  WCHAR mod_path[260];
  DWORD len = GetModuleFileNameW(pM->m_hInst, mod_path, 260);
  if (len && len < 260) {
    reg->lpVtbl->AddReplacement(reg, L"MODULE", mod_path);
  }

  if (pMapEntries) {
    for (_ATL_REGMAP_ENTRY *m = pMapEntries; m->szKey; m++) {
      reg->lpVtbl->AddReplacement(
        reg, m->szKey, m->szData ? m->szData : L"");
    }
  }

  HRESULT hr = E_FAIL;
  if (((ULONG_PTR)lpszRes >> 16) == 0) {
    UINT id = (UINT)(ULONG_PTR)lpszRes;
    hr = bRegister
           ? reg->lpVtbl->ResourceRegister(reg, mod_path, id, L"REGISTRY")
           : reg->lpVtbl->ResourceUnregister(reg, mod_path, id, L"REGISTRY");
  }
  else {
    hr = bRegister
           ? reg->lpVtbl->ResourceRegisterSz(
               reg, mod_path, lpszRes, L"REGISTRY")
           : reg->lpVtbl->ResourceUnregisterSz(
               reg, mod_path, lpszRes, L"REGISTRY");
  }

  if (created) {
    reg->lpVtbl->Release(reg);
  }

  return hr;
}

/* ------------------------------------------------------------------ WndCls */

static void atl_gen_class_name_a(CHAR out[13])
{
  LONG n = InterlockedIncrement(&g_atl_class_seq);
  static const CHAR hex[] = "0123456789ABCDEF";
  out[0] = 'A';
  out[1] = 'T';
  out[2] = 'L';
  out[3] = ':';
  for (int i = 0; i < 8; i++) {
    out[4 + i] = hex[((DWORD)n >> ((7 - i) * 4)) & 0xFu];
  }

  out[12] = 0;
}

static void atl_gen_class_name_w(WCHAR out[13])
{
  LONG n = InterlockedIncrement(&g_atl_class_seq);
  static const WCHAR hex[] = L"0123456789ABCDEF";
  out[0] = L'A';
  out[1] = L'T';
  out[2] = L'L';
  out[3] = L':';
  for (int i = 0; i < 8; i++) {
    out[4 + i] = hex[((DWORD)n >> ((7 - i) * 4)) & 0xFu];
  }

  out[12] = 0;
}

ATOM WINAPI AtlModuleRegisterWndClassInfoA(
  _ATL_MODULE *pM, _ATL_WNDCLASSINFOA *p, WNDPROC *pProc)
{
  if (!pM || !p || !pProc) {
    return 0;
  }

  atl_ensure_user32();
  if (!p->m_atom) {
    EnterCriticalSection(&pM->m_csWindowCreate);
    if (!p->m_atom) {
      if (p->m_lpszOrigName && g_pGetClassInfoExA) {
        WNDCLASSEXA orig;
        memset(&orig, 0, sizeof(orig));
        orig.cbSize = sizeof(orig);
        if (g_pGetClassInfoExA(pM->m_hInst, p->m_lpszOrigName, &orig) ||
            g_pGetClassInfoExA(nullptr, p->m_lpszOrigName, &orig)) {
          WNDPROC lpfn = p->m_wc.lpfnWndProc;
          LPCSTR cname = p->m_wc.lpszClassName;
          p->pWndProc = orig.lpfnWndProc;
          p->m_wc = orig;
          p->m_wc.lpfnWndProc = lpfn;
          p->m_wc.lpszClassName = cname;
        }
      }

      p->m_wc.hInstance = pM->m_hInst;
      p->m_wc.style &= ~CS_GLOBALCLASS;
      if (!p->m_wc.lpszClassName) {
        atl_gen_class_name_a(p->m_szAutoName);
        p->m_wc.lpszClassName = p->m_szAutoName;
      }

      if (p->m_lpszCursorID && g_pLoadCursorA) {
        p->m_wc.hCursor = g_pLoadCursorA(
          p->m_bSystemCursor ? nullptr : pM->m_hInstResource,
          p->m_lpszCursorID);
      }

      if (g_pRegisterClassExA) {
        WNDCLASSEXA existing;
        memset(&existing, 0, sizeof(existing));
        existing.cbSize = sizeof(existing);
        if (g_pGetClassInfoExA &&
            g_pGetClassInfoExA(pM->m_hInst, p->m_wc.lpszClassName, &existing)) {
          p->m_atom = (ATOM)1;
        }
        else {
          p->m_atom = g_pRegisterClassExA(&p->m_wc);
        }
      }
    }
    LeaveCriticalSection(&pM->m_csWindowCreate);
  }

  if (p->m_lpszOrigName) {
    *pProc = p->pWndProc;
  }

  return p->m_atom;
}

ATOM WINAPI AtlModuleRegisterWndClassInfoW(
  _ATL_MODULE *pM, _ATL_WNDCLASSINFOW *p, WNDPROC *pProc)
{
  if (!pM || !p || !pProc) {
    return 0;
  }

  atl_ensure_user32();
  if (!p->m_atom) {
    EnterCriticalSection(&pM->m_csWindowCreate);
    if (!p->m_atom) {
      if (p->m_lpszOrigName && g_pGetClassInfoExW) {
        WNDCLASSEXW orig;
        memset(&orig, 0, sizeof(orig));
        orig.cbSize = sizeof(orig);
        if (g_pGetClassInfoExW(pM->m_hInst, p->m_lpszOrigName, &orig) ||
            g_pGetClassInfoExW(nullptr, p->m_lpszOrigName, &orig)) {
          WNDPROC lpfn = p->m_wc.lpfnWndProc;
          LPCWSTR cname = p->m_wc.lpszClassName;
          p->pWndProc = orig.lpfnWndProc;
          p->m_wc = orig;
          p->m_wc.lpfnWndProc = lpfn;
          p->m_wc.lpszClassName = cname;
        }
      }

      p->m_wc.hInstance = pM->m_hInst;
      p->m_wc.style &= ~CS_GLOBALCLASS;
      if (!p->m_wc.lpszClassName) {
        atl_gen_class_name_w(p->m_szAutoName);
        p->m_wc.lpszClassName = p->m_szAutoName;
      }

      if (p->m_lpszCursorID && g_pLoadCursorW) {
        p->m_wc.hCursor = g_pLoadCursorW(
          p->m_bSystemCursor ? nullptr : pM->m_hInstResource,
          p->m_lpszCursorID);
      }

      if (g_pRegisterClassExW) {
        WNDCLASSEXW existing;
        memset(&existing, 0, sizeof(existing));
        existing.cbSize = sizeof(existing);
        if (g_pGetClassInfoExW &&
            g_pGetClassInfoExW(pM->m_hInst, p->m_wc.lpszClassName, &existing)) {
          p->m_atom = (ATOM)1;
        }
        else {
          p->m_atom = g_pRegisterClassExW(&p->m_wc);
        }
      }
    }
    LeaveCriticalSection(&pM->m_csWindowCreate);
  }

  if (p->m_lpszOrigName) {
    *pProc = p->pWndProc;
  }

  return p->m_atom;
}

/* ------------------------------------------------------------------ AxWin */

HRESULT WINAPI AtlAxCreateControlEx(
  LPCOLESTR lpszName, HWND hWnd, IStream *pStream, IUnknown **ppUnkContainer,
  IUnknown **ppUnkControl, REFIID iidSink, IUnknown *punkSink);

static const WCHAR g_ax_host_prop[] = L"ATL_AxHost";
static const WCHAR g_ax_ctrl_prop[] = L"ATL_AxControl";

static LRESULT CALLBACK atl_ax_wndproc(
  HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
  atl_ensure_user32();
  if (msg == WM_CREATE) {
    CREATESTRUCTW *cs = (CREATESTRUCTW *)lparam;
    if (cs && cs->lpszName && cs->lpszName[0]) {
      AtlAxCreateControlEx(
        cs->lpszName, hwnd, nullptr, nullptr, nullptr, nullptr, nullptr);
    }

    return 0;
  }

  if (msg == WM_SIZE && g_pGetPropW && g_pGetClientRect) {
    IUnknown *ctrl = (IUnknown *)g_pGetPropW(hwnd, g_ax_ctrl_prop);
    if (ctrl) {
      IOleInPlaceObject *ipo = nullptr;
      if (SUCCEEDED(ctrl->lpVtbl->QueryInterface(
            ctrl, &IID_IOleInPlaceObject, (void **)&ipo)) &&
          ipo) {
        RECT rc = {0, 0, 0, 0};
        g_pGetClientRect(hwnd, &rc);
        ipo->lpVtbl->SetObjectRects(ipo, &rc, &rc);
        ipo->lpVtbl->Release(ipo);
      }
    }

    return 0;
  }

  if (msg == WM_DESTROY && g_pRemovePropW) {
    IUnknown *ctrl = (IUnknown *)g_pRemovePropW(hwnd, g_ax_ctrl_prop);
    IUnknown *host = (IUnknown *)g_pRemovePropW(hwnd, g_ax_host_prop);
    if (ctrl) {
      IOleObject *oo = nullptr;
      if (SUCCEEDED(ctrl->lpVtbl->QueryInterface(
            ctrl, &IID_IOleObject_, (void **)&oo)) &&
          oo) {
        oo->lpVtbl->Close(oo, 1);
        oo->lpVtbl->SetClientSite(oo, nullptr);
        oo->lpVtbl->Release(oo);
      }

      ctrl->lpVtbl->Release(ctrl);
    }

    if (host) {
      host->lpVtbl->Release(host);
    }

    return 0;
  }

  return g_pDefWindowProcW ? g_pDefWindowProcW(hwnd, msg, wparam, lparam) : 0;
}

BOOL WINAPI AtlAxWinInit(void)
{
  if (InterlockedCompareExchange(&g_atl_ax_inited, 0, 0)) {
    return TRUE;
  }

  atl_ensure_user32();
  if (!g_pRegisterClassExW) {
    return FALSE;
  }

  WNDCLASSEXW wc;
  memset(&wc, 0, sizeof(wc));
  wc.cbSize = sizeof(wc);
  wc.style = CS_DBLCLKS | CS_GLOBALCLASS;
  wc.lpfnWndProc = atl_ax_wndproc;
  wc.hInstance = g_atl_module;
  wc.lpszClassName = L"AtlAxWin";

  ATOM a = g_pRegisterClassExW(&wc);
  if (!a && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    return FALSE;
  }

  InterlockedExchange(&g_atl_ax_inited, 1);
  return TRUE;
}

HRESULT WINAPI AtlAxAttachControl(
  IUnknown *pControl, HWND hWnd, IUnknown **ppUnkContainer)
{
  if (ppUnkContainer) {
    *ppUnkContainer = nullptr;
  }

  atl_ensure_user32();
  if (!hWnd || (g_pIsWindow && !g_pIsWindow(hWnd))) {
    return E_INVALIDARG;
  }

  ATL_AX_HOST *host = atl_alloc(sizeof(*host));
  if (!host) {
    return E_OUTOFMEMORY;
  }

  host->ClientSite.lpVtbl = &g_ax_cs_vtbl;
  host->InPlaceSite.lpVtbl = &g_ax_ips_vtbl;
  host->Refs = 1;
  host->Hwnd = hWnd;
  InterlockedIncrement(&g_atl_objects);

  if (pControl) {
    pControl->lpVtbl->AddRef(pControl);
    host->Control = pControl;
    IOleObject *oo = nullptr;
    if (SUCCEEDED(pControl->lpVtbl->QueryInterface(
          pControl, &IID_IOleObject_, (void **)&oo)) &&
        oo) {
      oo->lpVtbl->SetClientSite(oo, &host->ClientSite);
      RECT rc = {0, 0, 0, 0};
      if (g_pGetClientRect) {
        g_pGetClientRect(hWnd, &rc);
      }

      oo->lpVtbl->DoVerb(oo, -5, nullptr, &host->ClientSite, 0, hWnd, &rc);
      oo->lpVtbl->Release(oo);
    }
  }

  if (g_pSetPropW) {
    IUnknown *old_host = g_pRemovePropW
                           ? (IUnknown *)g_pRemovePropW(hWnd, g_ax_host_prop)
                           : nullptr;
    IUnknown *old_ctrl = g_pRemovePropW
                           ? (IUnknown *)g_pRemovePropW(hWnd, g_ax_ctrl_prop)
                           : nullptr;
    if (old_ctrl) {
      old_ctrl->lpVtbl->Release(old_ctrl);
    }

    if (old_host) {
      old_host->lpVtbl->Release(old_host);
    }

    g_pSetPropW(hWnd, g_ax_host_prop, (HANDLE)&host->ClientSite);
    if (pControl) {
      pControl->lpVtbl->AddRef(pControl);
      g_pSetPropW(hWnd, g_ax_ctrl_prop, (HANDLE)pControl);
    }
  }

  if (ppUnkContainer) {
    host->ClientSite.lpVtbl->AddRef(&host->ClientSite);
    *ppUnkContainer = (IUnknown *)&host->ClientSite;
  }

  return S_OK;
}

HRESULT WINAPI AtlAxCreateControlEx(
  LPCOLESTR lpszName, HWND hWnd, IStream *pStream, IUnknown **ppUnkContainer,
  IUnknown **ppUnkControl, REFIID iidSink, IUnknown *punkSink)
{
  if (ppUnkContainer) {
    *ppUnkContainer = nullptr;
  }

  if (ppUnkControl) {
    *ppUnkControl = nullptr;
  }

  if (!hWnd) {
    return E_INVALIDARG;
  }

  AtlAxWinInit();
  atl_ensure_ole32();

  IUnknown *ctrl = nullptr;
  HRESULT hr = S_OK;
  if (lpszName && *lpszName) {
    CLSID clsid;
    memset(&clsid, 0, sizeof(clsid));
    if (lpszName[0] == L'{' && g_pCLSIDFromString) {
      hr = g_pCLSIDFromString(lpszName, &clsid);
    }
    else if (g_pCLSIDFromProgID) {
      hr = g_pCLSIDFromProgID(lpszName, &clsid);
    }
    else {
      hr = E_FAIL;
    }

    if (SUCCEEDED(hr) && g_pCoCreateInstance) {
      hr = g_pCoCreateInstance(
        &clsid, nullptr, CLSCTX_INPROC_SERVER | CLSCTX_LOCAL_SERVER,
        &IID_IUnknown, (void **)&ctrl);
    }

    if (FAILED(hr)) {
      return hr;
    }

    if (ctrl) {
      IPersistStreamInit *psi = nullptr;
      if (SUCCEEDED(ctrl->lpVtbl->QueryInterface(
            ctrl, &IID_IPersistStreamInit_, (void **)&psi)) &&
          psi) {
        if (pStream) {
          psi->lpVtbl->Load(psi, pStream);
        }
        else {
          psi->lpVtbl->InitNew(psi);
        }

        psi->lpVtbl->Release(psi);
      }
    }
  }

  hr = AtlAxAttachControl(ctrl, hWnd, ppUnkContainer);
  if (SUCCEEDED(hr) && ctrl && iidSink && punkSink) {
    DWORD cookie = 0;
    AtlAdvise(ctrl, punkSink, iidSink, &cookie);
  }

  if (SUCCEEDED(hr) && ppUnkControl && ctrl) {
    ctrl->lpVtbl->AddRef(ctrl);
    *ppUnkControl = ctrl;
  }

  if (ctrl) {
    ctrl->lpVtbl->Release(ctrl);
  }

  return hr;
}

HRESULT WINAPI AtlAxCreateControl(
  LPCOLESTR lpszName, HWND hWnd, IStream *pStream, IUnknown **ppUnkContainer)
{
  return AtlAxCreateControlEx(
    lpszName, hWnd, pStream, ppUnkContainer, nullptr, nullptr, nullptr);
}

HRESULT WINAPI AtlAxGetControl(HWND h, IUnknown **pp)
{
  if (!pp) {
    return E_POINTER;
  }

  *pp = nullptr;
  atl_ensure_user32();
  if (!h || !g_pGetPropW) {
    return E_FAIL;
  }

  IUnknown *ctrl = (IUnknown *)g_pGetPropW(h, g_ax_ctrl_prop);
  if (!ctrl) {
    return E_FAIL;
  }

  ctrl->lpVtbl->AddRef(ctrl);
  *pp = ctrl;
  return S_OK;
}

HRESULT WINAPI AtlAxGetHost(HWND h, IUnknown **pp)
{
  if (!pp) {
    return E_POINTER;
  }

  *pp = nullptr;
  atl_ensure_user32();
  if (!h || !g_pGetPropW) {
    return E_FAIL;
  }

  IUnknown *host = (IUnknown *)g_pGetPropW(h, g_ax_host_prop);
  if (!host) {
    return E_FAIL;
  }

  host->lpVtbl->AddRef(host);
  *pp = host;
  return S_OK;
}

HWND WINAPI AtlAxCreateDialogW(
  HINSTANCE hInstance, LPCWSTR lpTemplateName, HWND hWndParent,
  DLGPROC lpDialogProc, LPARAM dwInitParam)
{
  AtlAxWinInit();
  atl_ensure_user32();
  if (!g_pCreateDialogParamW) {
    return nullptr;
  }

  return g_pCreateDialogParamW(
    hInstance, lpTemplateName, hWndParent, lpDialogProc, dwInitParam);
}

HWND WINAPI AtlAxCreateDialogA(
  HINSTANCE hInstance, LPCSTR lpTemplateName, HWND hWndParent,
  DLGPROC lpDialogProc, LPARAM dwInitParam)
{
  AtlAxWinInit();
  atl_ensure_user32();
  if (!g_pCreateDialogParamA) {
    return nullptr;
  }

  return g_pCreateDialogParamA(
    hInstance, lpTemplateName, hWndParent, lpDialogProc, dwInitParam);
}

INT_PTR WINAPI AtlAxDialogBoxW(
  HINSTANCE hInstance, LPCWSTR lpTemplateName, HWND hWndParent,
  DLGPROC lpDialogProc, LPARAM dwInitParam)
{
  AtlAxWinInit();
  atl_ensure_user32();
  if (!g_pDialogBoxParamW) {
    return -1;
  }

  return g_pDialogBoxParamW(
    hInstance, lpTemplateName, hWndParent, lpDialogProc, dwInitParam);
}

INT_PTR WINAPI AtlAxDialogBoxA(
  HINSTANCE hInstance, LPCSTR lpTemplateName, HWND hWndParent,
  DLGPROC lpDialogProc, LPARAM dwInitParam)
{
  AtlAxWinInit();
  atl_ensure_user32();
  if (!g_pDialogBoxParamA) {
    return -1;
  }

  return g_pDialogBoxParamA(
    hInstance, lpTemplateName, hWndParent, lpDialogProc, dwInitParam);
}

/* ------------------------------------------------------------------ Persist */

static HRESULT atl_disp_get_prop(
  IDispatch *disp, DISPID id, VARIANT *out_var)
{
  DISPPARAMS dp;
  memset(&dp, 0, sizeof(dp));
  return disp->lpVtbl->Invoke(
    disp, id, &IID_NULL, 0, DISPATCH_PROPERTYGET, &dp, out_var, nullptr,
    nullptr);
}

static HRESULT atl_disp_put_prop(
  IDispatch *disp, DISPID id, VARIANT *val)
{
  DISPID put_id = DISPID_PROPERTYPUT;
  DISPPARAMS dp;
  dp.rgvarg = val;
  dp.rgdispidNamedArgs = &put_id;
  dp.cArgs = 1;
  dp.cNamedArgs = 1;
  return disp->lpVtbl->Invoke(
    disp, id, &IID_NULL, 0, DISPATCH_PROPERTYPUT, &dp, nullptr, nullptr,
    nullptr);
}

static HRESULT atl_read_var_stream(IStream *stm, VARIANT *v)
{
  VARTYPE vt = VT_EMPTY;
  ULONG got = 0;
  HRESULT hr = stm->lpVtbl->Read(stm, &vt, sizeof(vt), &got);
  if (FAILED(hr) || got != sizeof(vt)) {
    return FAILED(hr) ? hr : E_FAIL;
  }

  v->vt = vt;
  switch (vt) {
    case VT_EMPTY:
    case VT_NULL:
      return S_OK;
    case VT_I2:
    case VT_UI2:
    case VT_BOOL:
      return stm->lpVtbl->Read(stm, &v->iVal, 2, &got);
    case VT_I4:
    case VT_UI4:
    case VT_R4:
    case VT_INT:
    case VT_UINT:
    case VT_ERROR:
      return stm->lpVtbl->Read(stm, &v->lVal, 4, &got);
    case VT_I8:
    case VT_UI8:
    case VT_R8:
    case VT_CY:
    case VT_DATE:
      return stm->lpVtbl->Read(stm, &v->dblVal, 8, &got);
    case VT_I1:
    case VT_UI1:
      return stm->lpVtbl->Read(stm, &v->bVal, 1, &got);
    case VT_BSTR: {
      ULONG cb = 0;
      hr = stm->lpVtbl->Read(stm, &cb, sizeof(cb), &got);
      if (FAILED(hr) || got != sizeof(cb)) {
        return FAILED(hr) ? hr : E_FAIL;
      }

      if (!cb) {
        v->bstrVal = nullptr;
        return S_OK;
      }

      if (cb > 65536u) {
        return E_FAIL;
      }

      WCHAR *buf = atl_alloc((SIZE_T)cb + sizeof(WCHAR));
      if (!buf) {
        return E_OUTOFMEMORY;
      }

      hr = stm->lpVtbl->Read(stm, buf, cb, &got);
      if (SUCCEEDED(hr) && g_pSysAllocString) {
        v->bstrVal = g_pSysAllocString(buf);
      }

      atl_free(buf);
      return hr;
    }
    default:
      return E_FAIL;
  }
}

static HRESULT atl_write_var_stream(IStream *stm, const VARIANT *v)
{
  ULONG written = 0;
  HRESULT hr = stm->lpVtbl->Write(stm, &v->vt, sizeof(v->vt), &written);
  if (FAILED(hr)) {
    return hr;
  }

  switch (v->vt) {
    case VT_EMPTY:
    case VT_NULL:
      return S_OK;
    case VT_I2:
    case VT_UI2:
    case VT_BOOL:
      return stm->lpVtbl->Write(stm, &v->iVal, 2, &written);
    case VT_I4:
    case VT_UI4:
    case VT_R4:
    case VT_INT:
    case VT_UINT:
    case VT_ERROR:
      return stm->lpVtbl->Write(stm, &v->lVal, 4, &written);
    case VT_I8:
    case VT_UI8:
    case VT_R8:
    case VT_CY:
    case VT_DATE:
      return stm->lpVtbl->Write(stm, &v->dblVal, 8, &written);
    case VT_I1:
    case VT_UI1:
      return stm->lpVtbl->Write(stm, &v->bVal, 1, &written);
    case VT_BSTR: {
      ULONG cb = v->bstrVal
                   ? (ULONG)((lstrlenW(v->bstrVal) + 1) * sizeof(WCHAR))
                   : 0u;
      hr = stm->lpVtbl->Write(stm, &cb, sizeof(cb), &written);
      if (SUCCEEDED(hr) && cb) {
        hr = stm->lpVtbl->Write(stm, v->bstrVal, cb, &written);
      }

      return hr;
    }
    default:
      return E_FAIL;
  }
}

HRESULT WINAPI AtlIPersistStreamInit_Load(
  IStream *pStm, ATL_PROPMAP_ENTRY *pMap, void *pThis, IUnknown *pUnk)
{
  if (!pStm || !pMap || !pThis || !pUnk) {
    return E_INVALIDARG;
  }

  atl_ensure_oleaut32();
  IDispatch *disp = nullptr;
  pUnk->lpVtbl->QueryInterface(pUnk, &IID_IDispatch, (void **)&disp);

  HRESULT hr = S_OK;
  for (ATL_PROPMAP_ENTRY *e = pMap; e->pclsidPropPage != nullptr; e++) {
    if (!e->szDesc) {
      continue;
    }

    if (e->dwSizeData != 0) {
      ULONG got = 0;
      hr = pStm->lpVtbl->Read(
        pStm, (BYTE *)pThis + e->dwOffsetData, e->dwSizeData, &got);
      if (FAILED(hr)) {
        break;
      }
    }
    else if (disp) {
      VARIANT v;
      memset(&v, 0, sizeof(v));
      hr = atl_read_var_stream(pStm, &v);
      if (FAILED(hr)) {
        break;
      }

      hr = atl_disp_put_prop(disp, e->dispid, &v);
      if (g_pVariantClear) {
        g_pVariantClear(&v);
      }

      if (FAILED(hr)) {
        break;
      }
    }
  }

  if (disp) {
    disp->lpVtbl->Release(disp);
  }

  return hr;
}

HRESULT WINAPI AtlIPersistStreamInit_Save(
  IStream *pStm, BOOL fClearDirty, ATL_PROPMAP_ENTRY *pMap, void *pThis,
  IUnknown *pUnk)
{
  if (!pStm || !pMap || !pThis || !pUnk) {
    return E_INVALIDARG;
  }

  atl_ensure_oleaut32();
  IDispatch *disp = nullptr;
  pUnk->lpVtbl->QueryInterface(pUnk, &IID_IDispatch, (void **)&disp);

  HRESULT hr = S_OK;
  for (ATL_PROPMAP_ENTRY *e = pMap; e->pclsidPropPage != nullptr; e++) {
    if (!e->szDesc) {
      continue;
    }

    if (e->dwSizeData != 0) {
      ULONG written = 0;
      hr = pStm->lpVtbl->Write(
        pStm, (BYTE *)pThis + e->dwOffsetData, e->dwSizeData, &written);
      if (FAILED(hr)) {
        break;
      }
    }
    else if (disp) {
      VARIANT v;
      memset(&v, 0, sizeof(v));
      hr = atl_disp_get_prop(disp, e->dispid, &v);
      if (SUCCEEDED(hr)) {
        hr = atl_write_var_stream(pStm, &v);
        if (g_pVariantClear) {
          g_pVariantClear(&v);
        }
      }

      if (FAILED(hr)) {
        break;
      }
    }
  }

  if (disp) {
    disp->lpVtbl->Release(disp);
  }

  return hr;
}

HRESULT WINAPI AtlIPersistStreamInit_GetSizeMax(
  ATL_PROPMAP_ENTRY *pMap, void *pThis, IUnknown *pUnk,
  ULARGE_INTEGER *pCbSize)
{
  if (!pMap || !pCbSize) {
    return E_INVALIDARG;
  }

  ULONGLONG total = sizeof(DWORD);
  for (ATL_PROPMAP_ENTRY *e = pMap; e->pclsidPropPage != nullptr; e++) {
    if (!e->szDesc) {
      continue;
    }

    total += e->dwSizeData ? (ULONGLONG)e->dwSizeData : 32u;
  }

  pCbSize->QuadPart = total;
  return S_OK;
}

HRESULT WINAPI AtlIPersistPropertyBag_Load(
  IPropertyBag *pPropBag, IErrorLog *pErrorLog, ATL_PROPMAP_ENTRY *pMap,
  void *pThis, IUnknown *pUnk)
{
  if (!pPropBag || !pMap || !pThis || !pUnk) {
    return E_INVALIDARG;
  }

  atl_ensure_oleaut32();
  IDispatch *disp = nullptr;
  pUnk->lpVtbl->QueryInterface(pUnk, &IID_IDispatch, (void **)&disp);

  for (ATL_PROPMAP_ENTRY *e = pMap; e->pclsidPropPage != nullptr; e++) {
    if (!e->szDesc) {
      continue;
    }

    VARIANT v;
    memset(&v, 0, sizeof(v));
    v.vt = e->vt;
    HRESULT hr = pPropBag->lpVtbl->Read(pPropBag, e->szDesc, &v, pErrorLog);
    if (SUCCEEDED(hr)) {
      if (e->dwSizeData != 0) {
        if (e->dwSizeData <= sizeof(v.dblVal)) {
          memcpy((BYTE *)pThis + e->dwOffsetData, &v.lVal, e->dwSizeData);
        }
      }
      else if (disp) {
        atl_disp_put_prop(disp, e->dispid, &v);
      }

      if (g_pVariantClear) {
        g_pVariantClear(&v);
      }
    }
  }

  if (disp) {
    disp->lpVtbl->Release(disp);
  }

  return S_OK;
}

HRESULT WINAPI AtlIPersistPropertyBag_Save(
  IPropertyBag *pPropBag, BOOL fClearDirty, BOOL fSaveAllProperties,
  ATL_PROPMAP_ENTRY *pMap, void *pThis, IUnknown *pUnk)
{
  if (!pPropBag || !pMap || !pThis || !pUnk) {
    return E_INVALIDARG;
  }

  atl_ensure_oleaut32();
  IDispatch *disp = nullptr;
  pUnk->lpVtbl->QueryInterface(pUnk, &IID_IDispatch, (void **)&disp);

  HRESULT hr = S_OK;
  for (ATL_PROPMAP_ENTRY *e = pMap; e->pclsidPropPage != nullptr; e++) {
    if (!e->szDesc) {
      continue;
    }

    VARIANT v;
    memset(&v, 0, sizeof(v));
    if (e->dwSizeData != 0) {
      v.vt = e->vt;
      if (e->dwSizeData <= sizeof(v.dblVal)) {
        memcpy(&v.lVal, (BYTE *)pThis + e->dwOffsetData, e->dwSizeData);
      }

      hr = pPropBag->lpVtbl->Write(pPropBag, e->szDesc, &v);
    }
    else if (disp) {
      hr = atl_disp_get_prop(disp, e->dispid, &v);
      if (SUCCEEDED(hr)) {
        hr = pPropBag->lpVtbl->Write(pPropBag, e->szDesc, &v);
        if (g_pVariantClear) {
          g_pVariantClear(&v);
        }
      }
    }

    if (FAILED(hr)) {
      break;
    }
  }

  if (disp) {
    disp->lpVtbl->Release(disp);
  }

  return hr;
}

/* ------------------------------------------------------------------ SrcIID */

HRESULT WINAPI AtlGetObjectSourceInterface(
  IUnknown *punkObj, GUID *plibid, IID *piid, unsigned short *pdwMajor,
  unsigned short *pdwMinor)
{
  if (!plibid || !piid || !pdwMajor || !pdwMinor) {
    return E_POINTER;
  }

  memset(plibid, 0, sizeof(*plibid));
  memset(piid, 0, sizeof(*piid));
  *pdwMajor = 0;
  *pdwMinor = 0;

  if (!punkObj) {
    return E_INVALIDARG;
  }

  ITypeInfo *ti = nullptr;
  IProvideClassInfo2 *pci2 = nullptr;
  HRESULT hr = punkObj->lpVtbl->QueryInterface(
    punkObj, &IID_IProvideClassInfo2_, (void **)&pci2);
  if (SUCCEEDED(hr) && pci2) {
    hr = pci2->lpVtbl->GetGUID(pci2, 1, piid);
    if (SUCCEEDED(hr)) {
      pci2->lpVtbl->GetClassInfo(pci2, &ti);
    }

    pci2->lpVtbl->Release(pci2);
  }
  else {
    IProvideClassInfo *pci = nullptr;
    hr = punkObj->lpVtbl->QueryInterface(
      punkObj, &IID_IProvideClassInfo_, (void **)&pci);
    if (SUCCEEDED(hr) && pci) {
      hr = pci->lpVtbl->GetClassInfo(pci, &ti);
      pci->lpVtbl->Release(pci);
    }
  }

  if (!ti) {
    return FAILED(hr) ? hr : E_FAIL;
  }

  ITypeLib *tl = nullptr;
  UINT idx = 0;
  hr = ti->lpVtbl->GetContainingTypeLib(ti, &tl, &idx);
  if (SUCCEEDED(hr) && tl) {
    TLIBATTR *attr = nullptr;
    if (SUCCEEDED(tl->lpVtbl->GetLibAttr(tl, &attr)) && attr) {
      *plibid = attr->guid;
      *pdwMajor = attr->wMajorVerNum;
      *pdwMinor = attr->wMinorVerNum;
      tl->lpVtbl->ReleaseTLibAttr(tl, attr);
    }

    tl->lpVtbl->Release(tl);
  }

  if (IsEqualIID(piid, &IID_NULL)) {
    TYPEATTR *ta = nullptr;
    if (SUCCEEDED(ti->lpVtbl->GetTypeAttr(ti, &ta)) && ta) {
      for (UINT i = 0; i < ta->cImplTypes; i++) {
        INT flags = 0;
        if (SUCCEEDED(ti->lpVtbl->GetImplTypeFlags(ti, i, &flags)) &&
            (flags & (IMPLTYPEFLAG_FSOURCE | IMPLTYPEFLAG_FDEFAULT)) ==
              (IMPLTYPEFLAG_FSOURCE | IMPLTYPEFLAG_FDEFAULT)) {
          HREFTYPE href = 0;
          ITypeInfo *src_ti = nullptr;
          if (SUCCEEDED(ti->lpVtbl->GetRefTypeOfImplType(ti, i, &href)) &&
              SUCCEEDED(ti->lpVtbl->GetRefTypeInfo(ti, href, &src_ti)) &&
              src_ti) {
            TYPEATTR *sta = nullptr;
            if (SUCCEEDED(src_ti->lpVtbl->GetTypeAttr(src_ti, &sta)) && sta) {
              *piid = sta->guid;
              src_ti->lpVtbl->ReleaseTypeAttr(src_ti, sta);
            }

            src_ti->lpVtbl->Release(src_ti);
            break;
          }
        }
      }

      ti->lpVtbl->ReleaseTypeAttr(ti, ta);
    }
  }

  ti->lpVtbl->Release(ti);
  return IsEqualIID(piid, &IID_NULL) ? E_FAIL : S_OK;
}
