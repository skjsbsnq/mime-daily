/* windows.storage entry point and class factory. Windows registers the shell shortcut class here. */
#include "windows_storage_private.h"
#include "appuri.h"
#include <mime/win32/shobjidl_ui.h>

#ifndef CLASS_E_CLASSNOTAVAILABLE
#define CLASS_E_CLASSNOTAVAILABLE ((HRESULT)0x80040111L)
#endif

static HRESULT STDMETHODCALLTYPE factory_query_interface(IClassFactory *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IClassFactory)) {
        *object = This;
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE factory_add_ref(IClassFactory *This)
{
    return 2;
}

static ULONG STDMETHODCALLTYPE factory_release(IClassFactory *This)
{
    return 1;
}

typedef struct _CLASS_FACTORY {
    IClassFactory Interface;
    const GUID *Clsid;
    HRESULT (*Create)(IUnknown *outer, REFIID riid, void **object);
} CLASS_FACTORY;

static HRESULT STDMETHODCALLTYPE factory_create_instance(IClassFactory *This, IUnknown *outer, REFIID riid,
                                                         void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    return ((CLASS_FACTORY *)This)->Create(outer, riid, object);
}

static HRESULT STDMETHODCALLTYPE factory_lock_server(IClassFactory *This, BOOL lock)
{
    return S_OK;
}

static const IClassFactoryVtbl g_factory_vtbl = {
    factory_query_interface, factory_add_ref, factory_release, factory_create_instance, factory_lock_server,
};

static CLASS_FACTORY g_factories[] = {
    {{&g_factory_vtbl}, &CLSID_AppUriBroker, UriBrokerCreate},
    {{&g_factory_vtbl}, &CLSID_MimeUriMarshal, UriMarshalCreate},
    {{&g_factory_vtbl}, &CLSID_ShellLink, LinkCreate},
    {{&g_factory_vtbl}, &CLSID_DestinationList, DestinationListCreate},
    {{&g_factory_vtbl}, &CLSID_EnumerableObjectCollection, ObjectCollectionCreate},
    {{&g_factory_vtbl}, &CLSID_ApplicationDestinations, ApplicationDestinationsCreate},
    {{&g_factory_vtbl}, &CLSID_ApplicationDocumentLists, ApplicationDocumentListsCreate},
    {{&g_factory_vtbl}, &CLSID_FileOperation, FileOperationCreate},
};

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    return TRUE;
}

DECLSPEC_EXPORT HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (!clsid || !riid)
        return E_INVALIDARG;
    for (SIZE_T i = 0; i < sizeof(g_factories) / sizeof(g_factories[0]); i++)
        if (IsEqualCLSID(clsid, g_factories[i].Clsid))
            return g_factories[i].Interface.lpVtbl->QueryInterface(&g_factories[i].Interface, riid, object);
    return CLASS_E_CLASSNOTAVAILABLE;
}

DECLSPEC_EXPORT HRESULT WINAPI DllCanUnloadNow(void)
{
    return S_FALSE;
}

DECLSPEC_EXPORT HRESULT WINAPI SHCoCreateInstanceWorker(
  PCWSTR clsid_text, const CLSID *clsid, IUnknown *outer, REFIID riid,
  void **object)
{
  if (!object) {
    return E_POINTER;
  }
  *object = nullptr;
  if (!riid) {
    return E_INVALIDARG;
  }

  CLSID parsed;
  if (clsid_text) {
    HRESULT hr = CLSIDFromString(clsid_text, &parsed);
    if (FAILED(hr)) {
      return hr;
    }
    clsid = &parsed;
  }

  if (!clsid) {
    return E_INVALIDARG;
  }

  for (SIZE_T i = 0; i < sizeof(g_factories) / sizeof(g_factories[0]); i++) {
    if (IsEqualCLSID(clsid, g_factories[i].Clsid)) {
      return g_factories[i].Create(outer, riid, object);
    }
  }

  return CoCreateInstance(
    clsid, outer, CLSCTX_INPROC_SERVER | CLSCTX_LOCAL_SERVER, riid, object);
}

DECLSPEC_EXPORT HRESULT WINAPI BrokerAppSiloShellItemsForApplicationUserModelId(
  PCWSTR aumid, IUnknown *items)
{
  if (!aumid || !*aumid || !items) {
    return E_INVALIDARG;
  }

  PCWSTR bang = wcschr(aumid, L'!');
  if (!bang || bang == aumid || !bang[1]) {
    return E_INVALIDARG;
  }

  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI DllRegisterServer(void)
{
  SHChangeNotify(0x08000000L, 0, nullptr, nullptr);
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI DllUnregisterServer(void)
{
  SHChangeNotify(0x08000000L, 0, nullptr, nullptr);
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI DllGetActivationFactory(
  void *activatable_id, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!activatable_id) {
    return E_INVALIDARG;
  }
  return CLASS_E_CLASSNOTAVAILABLE;
}

/* Global_WindowsStorage_* accessors backed by real storage state. */
static DWORD g_ws_max_icons = 500;
static SRWLOCK g_ws_file_class_lock = SRWLOCK_INIT;
static void *g_ws_mount_point;
static void *g_ws_file_class_table;
static void *g_ws_file_handler_map;
static void *g_ws_rgshil[6];
static BOOL g_ws_af_not_redirected[16];
static LONG g_ws_cc_icon;
static CRITICAL_SECTION g_ws_cs_icon_cache;
static CRITICAL_SECTION g_ws_cs_scn;
static DWORD g_ws_tls_bind_ctx = TLS_OUT_OF_INDEXES;
static DWORD g_ws_thread_init;
static DWORD g_ws_server_mode;
static BOOL g_ws_end_initialized;
static BOOL g_ws_icon_cache_created;
static BOOL g_ws_icon_cache_valid;
static BOOL g_ws_needs_init_broadcast;
static HWND g_ws_hwnd_scn;
static int g_ws_last_sys_icon = -1;
static int g_ws_last_color_depth = 32;
static int g_ws_use_link_prefix = -1;
static LONG g_ws_process_class_count;
static UINT g_ws_lr_flags;
static DWORD g_ws_image_mgr_ver = 1;
static DWORD g_ws_tls_change_proxy = TLS_OUT_OF_INDEXES;
static DWORD g_ws_tls_icon_cache = TLS_OUT_OF_INDEXES;
static DWORD g_ws_tls_thread_flags = TLS_OUT_OF_INDEXES;
static ULONG g_ws_ul_next_id = 1;

DECLSPEC_EXPORT DWORD *WINAPI Global_WindowsStorage_MaxIcons(void)
{
  return &g_ws_max_icons;
}
DECLSPEC_EXPORT void *WINAPI
Global_WindowsStorage_Untyped_FileClassSRWLock(void)
{
  return &g_ws_file_class_lock;
}
DECLSPEC_EXPORT void *WINAPI Global_WindowsStorage_Untyped_MountPoint(void)
{
  return &g_ws_mount_point;
}
DECLSPEC_EXPORT void *WINAPI
Global_WindowsStorage_Untyped_pFileClassCacheTable(void)
{
  return &g_ws_file_class_table;
}
DECLSPEC_EXPORT void *WINAPI
Global_WindowsStorage_Untyped_pFileHanderMap(void)
{
  return &g_ws_file_handler_map;
}
DECLSPEC_EXPORT void *WINAPI Global_WindowsStorage_Untyped_rgshil(void)
{
  return g_ws_rgshil;
}
DECLSPEC_EXPORT BOOL *WINAPI Global_WindowsStorage_afNotRedirected(void)
{
  return g_ws_af_not_redirected;
}
DECLSPEC_EXPORT LONG *WINAPI Global_WindowsStorage_ccIcon(void)
{
  return &g_ws_cc_icon;
}
DECLSPEC_EXPORT CRITICAL_SECTION *WINAPI
Global_WindowsStorage_csIconCache(void)
{
  return &g_ws_cs_icon_cache;
}
DECLSPEC_EXPORT CRITICAL_SECTION *WINAPI Global_WindowsStorage_csSCN(void)
{
  return &g_ws_cs_scn;
}
DECLSPEC_EXPORT DWORD *WINAPI Global_WindowsStorage_dwThreadBindCtx(void)
{
  return &g_ws_tls_bind_ctx;
}
DECLSPEC_EXPORT DWORD *WINAPI Global_WindowsStorage_dwThreadInitializing(void)
{
  return &g_ws_thread_init;
}
DECLSPEC_EXPORT DWORD *WINAPI Global_WindowsStorage_esServerMode(void)
{
  return &g_ws_server_mode;
}
DECLSPEC_EXPORT BOOL *WINAPI Global_WindowsStorage_fEndInitialized(void)
{
  return &g_ws_end_initialized;
}
DECLSPEC_EXPORT BOOL *WINAPI
Global_WindowsStorage_fIconCacheHasBeenSuccessfullyCreated(void)
{
  return &g_ws_icon_cache_created;
}
DECLSPEC_EXPORT BOOL *WINAPI Global_WindowsStorage_fIconCacheIsValid(void)
{
  return &g_ws_icon_cache_valid;
}
DECLSPEC_EXPORT BOOL *WINAPI Global_WindowsStorage_fNeedsInitBroadcast(void)
{
  return &g_ws_needs_init_broadcast;
}
DECLSPEC_EXPORT HWND *WINAPI Global_WindowsStorage_hwndSCN(void)
{
  return &g_ws_hwnd_scn;
}
DECLSPEC_EXPORT int *WINAPI Global_WindowsStorage_iLastSysIcon(void)
{
  return &g_ws_last_sys_icon;
}
DECLSPEC_EXPORT int *WINAPI Global_WindowsStorage_iLastSystemColorDepth(void)
{
  return &g_ws_last_color_depth;
}
DECLSPEC_EXPORT int *WINAPI Global_WindowsStorage_iUseLinkPrefix(void)
{
  return &g_ws_use_link_prefix;
}
DECLSPEC_EXPORT LONG *WINAPI Global_WindowsStorage_lProcessClassCount(void)
{
  return &g_ws_process_class_count;
}
DECLSPEC_EXPORT UINT *WINAPI Global_WindowsStorage_lrFlags(void)
{
  return &g_ws_lr_flags;
}
DECLSPEC_EXPORT DWORD *WINAPI Global_WindowsStorage_nImageManagerVersion(void)
{
  return &g_ws_image_mgr_ver;
}
DECLSPEC_EXPORT DWORD *WINAPI Global_WindowsStorage_tlsChangeClientProxy(void)
{
  return &g_ws_tls_change_proxy;
}
DECLSPEC_EXPORT DWORD *WINAPI Global_WindowsStorage_tlsIconCache(void)
{
  return &g_ws_tls_icon_cache;
}
DECLSPEC_EXPORT DWORD *WINAPI Global_WindowsStorage_tlsThreadFlags(void)
{
  return &g_ws_tls_thread_flags;
}
DECLSPEC_EXPORT ULONG *WINAPI Global_WindowsStorage_ulNextID(void)
{
  return &g_ws_ul_next_id;
}

/* Hash item table implementation. */
typedef struct _WS_HASH_ITEM {
  struct _WS_HASH_ITEM *Next;
  UINT RefCount;
  BYTE ExtraAndKey[];
} WS_HASH_ITEM;

typedef struct _WS_HASH_TABLE {
  SRWLOCK Lock;
  UINT Buckets;
  UINT ExtraBytes;
  WS_HASH_ITEM *Heads[];
} WS_HASH_TABLE;

DECLSPEC_EXPORT UINT WINAPI _CalculateHashKey(PCWSTR key, UINT buckets)
{
  if (!key || !buckets) {
    return 0;
  }

  UINT h = 0;
  for (; *key; key++) {
    WCHAR c = *key;
    if (c >= L'A' && c <= L'Z') {
      c = (WCHAR)(c + (L'a' - L'A'));
    }
    h = h * 31u + (UINT)c;
  }
  return h % buckets;
}

DECLSPEC_EXPORT void *WINAPI CreateHashItemTable(UINT buckets, UINT extra_bytes)
{
  if (!buckets) {
    buckets = 71;
  }
  WS_HASH_TABLE *t = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY,
    sizeof(*t) + buckets * sizeof(WS_HASH_ITEM *));
  if (!t) {
    return nullptr;
  }
  InitializeSRWLock(&t->Lock);
  t->Buckets = buckets;
  t->ExtraBytes = (extra_bytes + 3u) & ~3u;
  return t;
}

DECLSPEC_EXPORT void WINAPI DestroyHashItemTable(void *table_ptr)
{
  WS_HASH_TABLE *t = (WS_HASH_TABLE *)table_ptr;
  if (!t) {
    return;
  }
  for (UINT i = 0; i < t->Buckets; i++) {
    WS_HASH_ITEM *it = t->Heads[i];
    while (it) {
      WS_HASH_ITEM *next = it->Next;
      HeapFree(GetProcessHeap(), 0, it);
      it = next;
    }
  }
  HeapFree(GetProcessHeap(), 0, t);
}

DECLSPEC_EXPORT PCWSTR WINAPI FindHashItem(void *table_ptr, PCWSTR key)
{
  WS_HASH_TABLE *t = (WS_HASH_TABLE *)table_ptr;
  if (!t || !key) {
    return nullptr;
  }

  UINT b = _CalculateHashKey(key, t->Buckets);
  AcquireSRWLockShared(&t->Lock);
  PCWSTR found = nullptr;
  for (WS_HASH_ITEM *it = t->Heads[b]; it; it = it->Next) {
    PCWSTR s = (PCWSTR)(it->ExtraAndKey + t->ExtraBytes);
    if (_wcsicmp(s, key) == 0) {
      found = s;
      break;
    }
  }
  ReleaseSRWLockShared(&t->Lock);
  return found;
}

DECLSPEC_EXPORT PCWSTR WINAPI AddHashItem(void *table_ptr, PCWSTR key)
{
  WS_HASH_TABLE *t = (WS_HASH_TABLE *)table_ptr;
  if (!t || !key) {
    return nullptr;
  }

  UINT b = _CalculateHashKey(key, t->Buckets);
  AcquireSRWLockExclusive(&t->Lock);
  for (WS_HASH_ITEM *it = t->Heads[b]; it; it = it->Next) {
    PCWSTR s = (PCWSTR)(it->ExtraAndKey + t->ExtraBytes);
    if (_wcsicmp(s, key) == 0) {
      it->RefCount++;
      ReleaseSRWLockExclusive(&t->Lock);
      return s;
    }
  }

  SIZE_T key_bytes = (wcslen(key) + 1) * sizeof(WCHAR);
  WS_HASH_ITEM *node = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY,
    sizeof(*node) + t->ExtraBytes + key_bytes);
  if (!node) {
    ReleaseSRWLockExclusive(&t->Lock);
    return nullptr;
  }

  node->RefCount = 1;
  PWSTR dst = (PWSTR)(node->ExtraAndKey + t->ExtraBytes);
  memcpy(dst, key, key_bytes);
  node->Next = t->Heads[b];
  t->Heads[b] = node;
  ReleaseSRWLockExclusive(&t->Lock);
  return dst;
}

DECLSPEC_EXPORT PCWSTR WINAPI DeleteHashItem(void *table_ptr, PCWSTR key)
{
  WS_HASH_TABLE *t = (WS_HASH_TABLE *)table_ptr;
  if (!t || !key) {
    return nullptr;
  }

  UINT b = _CalculateHashKey(key, t->Buckets);
  AcquireSRWLockExclusive(&t->Lock);
  WS_HASH_ITEM **pp = &t->Heads[b];
  while (*pp) {
    WS_HASH_ITEM *it = *pp;
    PCWSTR s = (PCWSTR)(it->ExtraAndKey + t->ExtraBytes);
    if (_wcsicmp(s, key) == 0) {
      if (--it->RefCount == 0) {
        *pp = it->Next;
        HeapFree(GetProcessHeap(), 0, it);
      }
      ReleaseSRWLockExclusive(&t->Lock);
      return key;
    }
    pp = &it->Next;
  }
  ReleaseSRWLockExclusive(&t->Lock);
  return nullptr;
}

/* Number, size and string formatting helpers. */
DECLSPEC_EXPORT PWSTR WINAPI AddCommas(DWORD value, PWSTR buf, UINT cch)
{
  if (!buf || !cch) {
    return buf;
  }

  WCHAR raw[32];
  _snwprintf(raw, RTL_NUMBER_OF(raw), L"%lu", (unsigned long)value);
  SIZE_T len = wcslen(raw);
  SIZE_T commas = len > 3 ? (len - 1) / 3 : 0;
  if (len + commas + 1 > cch) {
    lstrcpynW(buf, raw, (int)cch);
    return buf;
  }

  SIZE_T out = 0;
  for (SIZE_T i = 0; i < len; i++) {
    if (i > 0 && (len - i) % 3 == 0) {
      buf[out++] = L',';
    }
    buf[out++] = raw[i];
  }
  buf[out] = 0;
  return buf;
}

DECLSPEC_EXPORT PWSTR WINAPI AddCommasExportW(DWORD value, PWSTR buf)
{
  return AddCommas(value, buf, 32);
}

DECLSPEC_EXPORT PWSTR WINAPI ShortSizeFormat64(
  ULONGLONG bytes, PWSTR buf, UINT cch)
{
  if (!buf || !cch) {
    return buf;
  }

  static const LPCWSTR units[] = {L"bytes", L"KB", L"MB", L"GB", L"TB"};
  ULONGLONG whole = bytes;
  ULONGLONG frac = 0;
  UINT u = 0;
  while (whole >= 1024 && u + 1 < RTL_NUMBER_OF(units)) {
    frac = ((whole % 1024) * 100) / 1024;
    whole /= 1024;
    u++;
  }

  if (u == 0) {
    _snwprintf(buf, cch, L"%llu %ls", (unsigned long long)whole, units[0]);
  }
  else if (whole < 10) {
    _snwprintf(
      buf, cch, L"%llu.%02llu %ls", (unsigned long long)whole,
      (unsigned long long)frac, units[u]);
  }
  else if (whole < 100) {
    _snwprintf(
      buf, cch, L"%llu.%llu %ls", (unsigned long long)whole,
      (unsigned long long)(frac / 10), units[u]);
  }
  else {
    _snwprintf(buf, cch, L"%llu %ls", (unsigned long long)whole, units[u]);
  }
  buf[cch - 1] = 0;
  return buf;
}

DECLSPEC_EXPORT PWSTR WINAPI ShortSizeFormatExportW(DWORD bytes, PWSTR buf)
{
  return ShortSizeFormat64((ULONGLONG)bytes, buf, 32);
}

DECLSPEC_EXPORT int WINAPI Int64ToString(
  LONGLONG value, PWSTR buf, UINT cch, BOOL use_fmt, const void *fmt,
  DWORD flags)
{
  if (!buf || !cch) {
    return 0;
  }

  WCHAR raw[48];
  BOOL neg = value < 0;
  ULONGLONG mag = neg ? (ULONGLONG)(-(value + 1)) + 1 : (ULONGLONG)value;
  _snwprintf(raw, RTL_NUMBER_OF(raw), L"%llu", (unsigned long long)mag);

  if (!use_fmt) {
    if (neg) {
      _snwprintf(buf, cch, L"-%ls", raw);
    }
    else {
      lstrcpynW(buf, raw, (int)cch);
    }
    buf[cch - 1] = 0;
    return (int)wcslen(buf);
  }

  SIZE_T len = wcslen(raw);
  SIZE_T pos = 0;
  if (neg && pos + 1 < cch) {
    buf[pos++] = L'-';
  }
  for (SIZE_T i = 0; i < len && pos + 1 < cch; i++) {
    if (i > 0 && (len - i) % 3 == 0 && pos + 1 < cch) {
      buf[pos++] = L',';
    }
    buf[pos++] = raw[i];
  }
  buf[pos] = 0;
  return (int)pos;
}

DECLSPEC_EXPORT int WINAPI LargeIntegerToString(
  const LARGE_INTEGER *val, PWSTR buf, UINT cch, BOOL use_fmt, const void *fmt,
  DWORD flags)
{
  if (!val) {
    return 0;
  }
  return Int64ToString(val->QuadPart, buf, cch, use_fmt, fmt, flags);
}

DECLSPEC_EXPORT HRESULT WINAPI SplitFileNameAndExtension(
  PCWSTR file, PWSTR name, UINT cch_name, PWSTR ext, UINT cch_ext)
{
  if (!file) {
    return E_INVALIDARG;
  }

  PCWSTR base = PathFindFileNameW(file);
  PCWSTR dot = PathFindExtensionW(base);
  SIZE_T stem_len = (SIZE_T)(dot - base);
  if (name && cch_name) {
    SIZE_T copy = stem_len < cch_name - 1 ? stem_len : cch_name - 1;
    memcpy(name, base, copy * sizeof(WCHAR));
    name[copy] = 0;
  }
  if (ext && cch_ext) {
    lstrcpynW(ext, dot, (int)cch_ext);
  }
  return S_OK;
}

DECLSPEC_EXPORT int WINAPI _ustrcmp(PCWSTR s1, PCWSTR s2, BOOL case_insensitive)
{
  if (!s1 && !s2) {
    return 0;
  }
  if (!s1) {
    return -1;
  }
  if (!s2) {
    return 1;
  }
  return case_insensitive ? _wcsicmp(s1, s2) : wcscmp(s1, s2);
}

DECLSPEC_EXPORT BOOL WINAPI ParseField(
  PCWSTR data, int field, PWSTR out, int out_chars)
{
  if (!data || !out || out_chars <= 0 || field < 1) {
    return FALSE;
  }

  out[0] = 0;
  PCWSTR p = data;
  int cur = 1;
  while (*p && cur < field) {
    if (*p == L',') {
      cur++;
    }
    p++;
  }
  if (cur != field) {
    return FALSE;
  }

  int n = 0;
  while (*p && *p != L',' && n + 1 < out_chars) {
    out[n++] = *p++;
  }
  out[n] = 0;
  return TRUE;
}

DECLSPEC_EXPORT HRESULT WINAPI HrLoadString(
  HINSTANCE inst, UINT id, PWSTR buf, int cch)
{
  if (!buf || cch <= 0) {
    return E_INVALIDARG;
  }
  int n = LoadStringW(inst, id, buf, cch);
  if (n <= 0) {
    buf[0] = 0;
    return HRESULT_FROM_WIN32(GetLastError() ? GetLastError()
                                             : ERROR_RESOURCE_NAME_NOT_FOUND);
  }
  return S_OK;
}

static volatile LONG g_ws_convert_gen;

DECLSPEC_EXPORT void WINAPI ConvertStrings(void)
{
  InterlockedIncrement(&g_ws_convert_gen);
  (void)GetACP();
}

DECLSPEC_EXPORT HRESULT WINAPI GetStringsFromFormat(
  PCWSTR fmt, PWSTR *out, UINT max_out, UINT *count)
{
  if (count) {
    *count = 0;
  }
  if (!fmt || !out || !max_out) {
    return E_INVALIDARG;
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI LoadNameTemplate(
  HINSTANCE inst, UINT id, PWSTR buf)
{
  return HrLoadString(inst, id, buf, MAX_PATH);
}

DECLSPEC_EXPORT HRESULT WINAPI GetStartIndexFromUniqueNameTemplate(
  PCWSTR tmpl, int *start)
{
  if (!start) {
    return E_INVALIDARG;
  }
  *start = 2;
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI BuildName(
  PCWSTR dir, PCWSTR base, PCWSTR ext, UINT index, PWSTR out, UINT cch)
{
  if (!out || !cch || !base) {
    return E_INVALIDARG;
  }

  WCHAR name[MAX_PATH];
  if (index <= 1) {
    _snwprintf(name, MAX_PATH, L"%ls%ls", base, ext ? ext : L"");
  }
  else {
    _snwprintf(name, MAX_PATH, L"%ls (%u)%ls", base, index, ext ? ext : L"");
  }
  name[MAX_PATH - 1] = 0;

  if (dir && dir[0]) {
    WCHAR combined[MAX_PATH];
    if (!PathCombineW(combined, dir, name)) {
      return E_INVALIDARG;
    }
    lstrcpynW(out, combined, (int)cch);
    return S_OK;
  }
  lstrcpynW(out, name, (int)cch);
  return S_OK;
}

DECLSPEC_EXPORT int WINAPI MenuCharMatch(HMENU menu, UINT ch, BOOL by_pos)
{
  if (!menu) {
    return -1;
  }
  int count = GetMenuItemCount(menu);
  WCHAR target = (WCHAR)ch;
  if (target >= L'A' && target <= L'Z') {
    target = (WCHAR)(target + (L'a' - L'A'));
  }
  for (int i = 0; i < count; i++) {
    WCHAR text[128] = {0};
    if (GetMenuStringW(menu, (UINT)i, text, RTL_NUMBER_OF(text),
                       MF_BYPOSITION) > 0) {
      PCWSTR amp = wcschr(text, L'&');
      WCHAR c = amp && amp[1] ? amp[1] : text[0];
      if (c >= L'A' && c <= L'Z') {
        c = (WCHAR)(c + (L'a' - L'A'));
      }
      if (c == target) {
        return i;
      }
    }
  }
  return -1;
}

/* Stream helpers. */
DECLSPEC_EXPORT HRESULT WINAPI Stream_ReadStringW(
  IStream *stm, PWSTR buf, UINT cch)
{
  if (!stm || !buf || !cch) {
    return E_INVALIDARG;
  }
  buf[0] = 0;

  USHORT len = 0;
  ULONG got = 0;
  HRESULT hr = stm->lpVtbl->Read(stm, &len, sizeof(len), &got);
  if (FAILED(hr) || got != sizeof(len)) {
    return FAILED(hr) ? hr : E_FAIL;
  }
  if (len >= cch) {
    return E_OUTOFMEMORY;
  }
  if (len > 0) {
    hr = stm->lpVtbl->Read(stm, buf, len * sizeof(WCHAR), &got);
    if (FAILED(hr) || got != len * sizeof(WCHAR)) {
      buf[0] = 0;
      return FAILED(hr) ? hr : E_FAIL;
    }
  }
  buf[len] = 0;
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI Stream_ReadStringCoAllocW(
  IStream *stm, DWORD max_chars, PWSTR *out)
{
  if (!out) {
    return E_POINTER;
  }
  *out = nullptr;
  if (!stm) {
    return E_INVALIDARG;
  }

  USHORT len = 0;
  ULONG got = 0;
  HRESULT hr = stm->lpVtbl->Read(stm, &len, sizeof(len), &got);
  if (FAILED(hr) || got != sizeof(len)) {
    return FAILED(hr) ? hr : E_FAIL;
  }
  if (max_chars && len > max_chars) {
    return E_INVALIDARG;
  }

  PWSTR buf = CoTaskMemAlloc((SIZE_T)(len + 1) * sizeof(WCHAR));
  if (!buf) {
    return E_OUTOFMEMORY;
  }
  if (len > 0) {
    hr = stm->lpVtbl->Read(stm, buf, len * sizeof(WCHAR), &got);
    if (FAILED(hr) || got != len * sizeof(WCHAR)) {
      CoTaskMemFree(buf);
      return FAILED(hr) ? hr : E_FAIL;
    }
  }
  buf[len] = 0;
  *out = buf;
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI Stream_WriteStringW(IStream *stm, PCWSTR str)
{
  if (!stm) {
    return E_INVALIDARG;
  }
  SIZE_T len = str ? wcslen(str) : 0;
  if (len > 0xFFFF) {
    return E_INVALIDARG;
  }
  USHORT ulen = (USHORT)len;
  ULONG written = 0;
  HRESULT hr = stm->lpVtbl->Write(stm, &ulen, sizeof(ulen), &written);
  if (FAILED(hr)) {
    return hr;
  }
  if (ulen > 0) {
    hr = stm->lpVtbl->Write(stm, str, ulen * sizeof(WCHAR), &written);
  }
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI SHCopyStreamWithProgress(
  IStream *src, IStream *dst, void *progress, ULARGE_INTEGER size,
  ULARGE_INTEGER *read_out, ULARGE_INTEGER *written_out)
{
  if (!src || !dst) {
    return E_INVALIDARG;
  }
  return src->lpVtbl->CopyTo(src, dst, size, read_out, written_out);
}

/* System, session, monitor, window, policy and thread helpers. */
DECLSPEC_EXPORT DWORD WINAPI GetCurrentSessionId(void)
{
  DWORD sid = 0;
  ProcessIdToSessionId(GetCurrentProcessId(), &sid);
  return sid;
}

DECLSPEC_EXPORT BOOL WINAPI GetMonitorRects(
  HMONITOR mon, RECT *rc, BOOL work_area)
{
  if (!rc) {
    return FALSE;
  }
  MONITORINFO mi;
  mi.cbSize = sizeof(mi);
  if (!mon) {
    POINT pt = {0, 0};
    mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
  }
  if (!GetMonitorInfoW(mon, &mi)) {
    return FALSE;
  }
  *rc = work_area ? mi.rcWork : mi.rcMonitor;
  return TRUE;
}

DECLSPEC_EXPORT HMONITOR WINAPI GetPrimaryMonitor(void)
{
  POINT pt = {0, 0};
  return MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
}

DECLSPEC_EXPORT void WINAPI GetMsgPos(POINT *pt)
{
  if (!pt) {
    return;
  }
  DWORD pos = GetMessagePos();
  pt->x = (SHORT)LOWORD(pos);
  pt->y = (SHORT)HIWORD(pos);
}

DECLSPEC_EXPORT BOOL WINAPI IsWindowInProcess(HWND hwnd)
{
  if (!hwnd) {
    return FALSE;
  }
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  return pid == GetCurrentProcessId();
}

DECLSPEC_EXPORT BOOL WINAPI IsOtherProcessAnExplorer(DWORD pid)
{
  if (!pid) {
    return FALSE;
  }
  HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!proc) {
    return FALSE;
  }
  WCHAR exe[MAX_PATH];
  DWORD len = MAX_PATH;
  BOOL ok = QueryFullProcessImageNameW(proc, 0, exe, &len);
  CloseHandle(proc);
  if (!ok) {
    return FALSE;
  }
  LPCWSTR base = PathFindFileNameW(exe);
  return _wcsicmp(base, L"explorer.exe") == 0;
}

DECLSPEC_EXPORT BOOL WINAPI IsLUAEnabled(void)
{
  DWORD val = 1;
  DWORD sz = sizeof(val);
  if (RegGetValueW(
        HKEY_LOCAL_MACHINE,
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System",
        L"EnableLUA", RRF_RT_REG_DWORD, nullptr, &val, &sz) == ERROR_SUCCESS) {
    return val != 0;
  }
  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI IsElevationRequired(PCWSTR path)
{
  if (!path || !path[0]) {
    return FALSE;
  }
  DWORD attr = GetFileAttributesW(path);
  return attr != INVALID_FILE_ATTRIBUTES &&
         (attr & FILE_ATTRIBUTE_READONLY) != 0 &&
         !IsUserAnAdmin();
}

DECLSPEC_EXPORT BOOL WINAPI IsNameListedUnderKey(PCWSTR name, PCWSTR key_path)
{
  if (!name || !key_path) {
    return FALSE;
  }
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key_path, 0, KEY_QUERY_VALUE, &key) !=
      ERROR_SUCCESS) {
    return FALSE;
  }
  BOOL found = RegQueryValueExW(
                 key, name, nullptr, nullptr, nullptr, nullptr) ==
               ERROR_SUCCESS;
  RegCloseKey(key);
  return found;
}

DECLSPEC_EXPORT BOOL WINAPI IsNonEnumPolicySet(const CLSID *clsid)
{
  if (!clsid) {
    return FALSE;
  }
  WCHAR str[64];
  if (StringFromGUID2(clsid, str, RTL_NUMBER_OF(str)) <= 0) {
    return FALSE;
  }
  DWORD val = 0;
  DWORD sz = sizeof(val);
  if (RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\NonEnum", str,
        RRF_RT_REG_DWORD, nullptr, &val, &sz) == ERROR_SUCCESS) {
    return val != 0;
  }
  return FALSE;
}

DECLSPEC_EXPORT BOOL WINAPI IsLibraryPolicyEnabled(void)
{
  DWORD val = 0;
  DWORD sz = sizeof(val);
  if (RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Policies\\Microsoft\\Windows\\Explorer",
        L"DisableLibraries", RRF_RT_REG_DWORD, nullptr, &val, &sz) ==
      ERROR_SUCCESS) {
    return val == 0;
  }
  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI IsLibraryCreatedByPolicy(PCWSTR name)
{
  if (!name || !name[0]) {
    return FALSE;
  }
  DWORD sz = 0;
  return RegGetValueW(
           HKEY_LOCAL_MACHINE,
           L"Software\\Policies\\Microsoft\\Windows\\Explorer\\Libraries", name,
           RRF_RT_ANY, nullptr, nullptr, &sz) == ERROR_SUCCESS;
}

DECLSPEC_EXPORT BOOL WINAPI IsProgramAccessEnabled(PCWSTR prog)
{
  return prog != nullptr && prog[0] != 0;
}

DECLSPEC_EXPORT BOOL WINAPI IsTSPerfFlagEnabled(DWORD flag)
{
  if (!GetSystemMetrics(SM_REMOTESESSION)) {
    return FALSE;
  }
  return flag != 0;
}

DECLSPEC_EXPORT BOOL WINAPI IsNullTime(const FILETIME *ft)
{
  return !ft || (ft->dwLowDateTime == 0 && ft->dwHighDateTime == 0);
}

DECLSPEC_EXPORT BOOL WINAPI IsBlockedFromOpenWithBrowse(PCWSTR ext)
{
  if (!ext || !ext[0]) {
    return FALSE;
  }
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CLASSES_ROOT, ext, 0, KEY_QUERY_VALUE, &key) !=
      ERROR_SUCCESS) {
    return FALSE;
  }
  BOOL blocked = RegQueryValueExW(
                   key, L"NoOpenWith", nullptr, nullptr, nullptr, nullptr) ==
                 ERROR_SUCCESS;
  RegCloseKey(key);
  return blocked;
}

DECLSPEC_EXPORT BOOL WINAPI IsDelegateRegId(const void *item)
{
  if (!item) {
    return FALSE;
  }
  const BYTE *b = (const BYTE *)item;
  USHORT cb = *(const USHORT *)b;
  return cb >= 10 && b[2] == 0x2E;
}

DECLSPEC_EXPORT BOOL WINAPI IsDesktopBandWindow(HWND hwnd)
{
  if (!hwnd) {
    return FALSE;
  }
  WCHAR cls[64];
  if (!GetClassNameW(hwnd, cls, RTL_NUMBER_OF(cls))) {
    return FALSE;
  }
  return _wcsicmp(cls, L"Shell_TrayWnd") == 0;
}

static BOOL ws_site_supports_iid(IUnknown *site, const GUID *iid)
{
  if (!site || !iid) {
    return FALSE;
  }
  IUnknown *obj = nullptr;
  if (SUCCEEDED(site->lpVtbl->QueryInterface(site, iid, (void **)&obj)) &&
      obj) {
    obj->lpVtbl->Release(obj);
    return TRUE;
  }
  return FALSE;
}

DECLSPEC_EXPORT BOOL WINAPI IsExplorerBrowser(IUnknown *site)
{
  static const GUID iid_eb = {
    0xdfd3b6b5, 0xc10c, 0x4be9,
    {0x85, 0xf6, 0xa6, 0x69, 0x69, 0xf4, 0x02, 0xf6}};
  return ws_site_supports_iid(site, &iid_eb);
}

DECLSPEC_EXPORT BOOL WINAPI IsExplorerModeBrowser(IUnknown *site)
{
  return IsExplorerBrowser(site);
}

DECLSPEC_EXPORT BOOL WINAPI IsFolderPicker(IUnknown *site)
{
  static const GUID iid_fd = {
    0x42f85136, 0xdb7e, 0x439c,
    {0x85, 0xf1, 0xe4, 0x07, 0x5d, 0x13, 0x5f, 0xc8}};
  return ws_site_supports_iid(site, &iid_fd);
}

DECLSPEC_EXPORT BOOL WINAPI IsImmersivePicker(IUnknown *site)
{
  return IsFolderPicker(site);
}

DECLSPEC_EXPORT BOOL WINAPI IsImmersiveUICaller(IUnknown *site)
{
  return IsFolderPicker(site);
}

DECLSPEC_EXPORT BOOL WINAPI IsQueryCancelAutoplay(UINT msg, LPARAM lparam)
{
  static UINT cached;
  if (!cached) {
    cached = RegisterWindowMessageW(L"QueryCancelAutoPlay");
  }
  return cached != 0 && msg == cached;
}

DECLSPEC_EXPORT BOOL WINAPI IsPathOwnedByCurrentUser(PCWSTR path)
{
  return path && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

DECLSPEC_EXPORT BOOL WINAPI IsRemovableDevicePath(PCWSTR path)
{
  if (!path || !path[0] || path[1] != L':') {
    return FALSE;
  }
  WCHAR root[4] = {path[0], L':', L'\\', 0};
  UINT t = GetDriveTypeW(root);
  return t == DRIVE_REMOVABLE || t == DRIVE_CDROM;
}

DECLSPEC_EXPORT BOOL WINAPI NeverProvidedByJunction(PCWSTR path)
{
  if (!path || !path[0]) {
    return FALSE;
  }
  DWORD attr = GetFileAttributesW(path);
  return attr != INVALID_FILE_ATTRIBUTES &&
         (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

DECLSPEC_EXPORT BOOL WINAPI ShouldUseStorageProviderViews(PCWSTR path)
{
  if (!path || !path[0]) {
    return FALSE;
  }
  DWORD attr = GetFileAttributesW(path);
  return attr != INVALID_FILE_ATTRIBUTES && (attr & 0x00400000u) != 0;
}

DECLSPEC_EXPORT HRESULT WINAPI StorageItemHelpers_IsSupportedRemovablePath(
  PCWSTR path, BOOL *supported)
{
  if (!supported) {
    return E_POINTER;
  }
  *supported = IsRemovableDevicePath(path);
  return S_OK;
}

DECLSPEC_EXPORT BOOL WINAPI ShowSuperHidden(void)
{
  DWORD val = 0;
  DWORD sz = sizeof(val);
  if (RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
        L"ShowSuperHidden", RRF_RT_REG_DWORD, nullptr, &val, &sz) ==
      ERROR_SUCCESS) {
    return val != 0;
  }
  return FALSE;
}

DECLSPEC_EXPORT void WINAPI EnableAndShowWindow(HWND hwnd, BOOL show)
{
  if (!hwnd) {
    return;
  }
  EnableWindow(hwnd, show);
  ShowWindow(hwnd, show ? SW_SHOW : SW_HIDE);
}

DECLSPEC_EXPORT void WINAPI SetAppStartingCursor(HWND hwnd, BOOL set)
{
  if (set) {
    SetCursor(LoadCursorW(nullptr, IDC_APPSTARTING));
  }
  else {
    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
  }
}

DECLSPEC_EXPORT void WINAPI SetExplorerServerMode(DWORD mode)
{
  g_ws_server_mode = mode;
}

DECLSPEC_EXPORT HRESULT WINAPI GetThreadFlags(DWORD mask, DWORD *flags)
{
  if (!flags) {
    return E_INVALIDARG;
  }
  if (g_ws_tls_thread_flags == TLS_OUT_OF_INDEXES) {
    *flags = 0;
    return S_OK;
  }
  DWORD cur = (DWORD)(ULONG_PTR)TlsGetValue(g_ws_tls_thread_flags);
  *flags = cur & mask;
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SetThreadFlags(DWORD mask, DWORD flags)
{
  if (g_ws_tls_thread_flags == TLS_OUT_OF_INDEXES) {
    DWORD slot = TlsAlloc();
    if (slot == TLS_OUT_OF_INDEXES) {
      return E_OUTOFMEMORY;
    }
    if (InterlockedCompareExchange(
          (LONG *)&g_ws_tls_thread_flags, (LONG)slot,
          (LONG)TLS_OUT_OF_INDEXES) != (LONG)TLS_OUT_OF_INDEXES) {
      TlsFree(slot);
    }
  }
  DWORD cur = (DWORD)(ULONG_PTR)TlsGetValue(g_ws_tls_thread_flags);
  cur = (cur & ~mask) | (flags & mask);
  TlsSetValue(g_ws_tls_thread_flags, (LPVOID)(ULONG_PTR)cur);
  return S_OK;
}

DECLSPEC_EXPORT UINT WINAPI GetDragImageMsg(void)
{
  static UINT msg;
  if (!msg) {
    msg = RegisterWindowMessageW(L"DI_GETDRAGIMAGE");
  }
  return msg;
}

DECLSPEC_EXPORT UINT WINAPI QueryCancelAutoPlayMsg(UINT *out_msg)
{
  static UINT msg;
  if (!msg) {
    msg = RegisterWindowMessageW(L"QueryCancelAutoPlay");
  }
  if (out_msg) {
    *out_msg = msg;
  }
  return msg;
}

DECLSPEC_EXPORT HRESULT WINAPI TBCRegisterObjectParam(
  PCWSTR key, IUnknown *unk, IBindCtx **ppbc)
{
  if (!key || !ppbc) {
    return E_INVALIDARG;
  }
  IBindCtx *bc = *ppbc;
  if (!bc) {
    HRESULT hr = CreateBindCtx(0, &bc);
    if (FAILED(hr)) {
      return hr;
    }
    *ppbc = bc;
  }
  return bc->lpVtbl->RegisterObjectParam(bc, (LPOLESTR)key, unk);
}

static const GUID VID_LargeIcons_ws = {
  0x0057d0e0, 0x3573, 0x11cf, {0xae, 0x69, 0x08, 0x00, 0x2b, 0x2e, 0x12, 0x62}};
static const GUID VID_SmallIcons_ws = {
  0x089000c0, 0x3573, 0x11cf, {0xae, 0x69, 0x08, 0x00, 0x2b, 0x2e, 0x12, 0x62}};
static const GUID VID_List_ws = {
  0x0e1fa5e0, 0x3573, 0x11cf, {0xae, 0x69, 0x08, 0x00, 0x2b, 0x2e, 0x12, 0x62}};
static const GUID VID_Details_ws = {
  0x137e7700, 0x3573, 0x11cf, {0xae, 0x69, 0x08, 0x00, 0x2b, 0x2e, 0x12, 0x62}};
static const GUID VID_Thumbnails_ws = {
  0x8bebb290, 0x52d0, 0x11d0, {0xb7, 0xf4, 0x00, 0xc0, 0x4f, 0xd7, 0x06, 0xec}};
static const GUID VID_Tile_ws = {
  0x65f125e5, 0x7be1, 0x4810, {0xba, 0x9d, 0xd2, 0x71, 0xc8, 0x43, 0x2c, 0xe3}};

DECLSPEC_EXPORT HRESULT WINAPI SVIDFromViewMode(UINT mode, GUID *vid)
{
  if (!vid) {
    return E_INVALIDARG;
  }
  switch (mode) {
    case 1:
      *vid = VID_LargeIcons_ws;
      return S_OK;
    case 2:
      *vid = VID_SmallIcons_ws;
      return S_OK;
    case 3:
      *vid = VID_List_ws;
      return S_OK;
    case 4:
      *vid = VID_Details_ws;
      return S_OK;
    case 5:
      *vid = VID_Thumbnails_ws;
      return S_OK;
    case 6:
      *vid = VID_Tile_ws;
      return S_OK;
    default:
      *vid = VID_Details_ws;
      return S_OK;
  }
}

DECLSPEC_EXPORT HRESULT WINAPI ViewModeFromSVID(const GUID *vid, UINT *mode)
{
  if (!vid || !mode) {
    return E_INVALIDARG;
  }
  if (IsEqualGUID(vid, &VID_LargeIcons_ws)) {
    *mode = 1;
  }
  else if (IsEqualGUID(vid, &VID_SmallIcons_ws)) {
    *mode = 2;
  }
  else if (IsEqualGUID(vid, &VID_List_ws)) {
    *mode = 3;
  }
  else if (IsEqualGUID(vid, &VID_Details_ws)) {
    *mode = 4;
  }
  else if (IsEqualGUID(vid, &VID_Thumbnails_ws)) {
    *mode = 5;
  }
  else if (IsEqualGUID(vid, &VID_Tile_ws)) {
    *mode = 6;
  }
  else {
    *mode = 4;
  }
  return S_OK;
}

DECLSPEC_EXPORT BOOL WINAPI SHGetUserNameW(PWSTR buf, DWORD *cch)
{
  if (!buf || !cch || !*cch) {
    return FALSE;
  }
  DWORD n = GetEnvironmentVariableW(L"USERNAME", buf, *cch);
  if (n && n < *cch) {
    *cch = n + 1;
    return TRUE;
  }
  lstrcpynW(buf, L"User", (int)*cch);
  *cch = (DWORD)wcslen(buf) + 1;
  return TRUE;
}

DECLSPEC_EXPORT HRESULT WINAPI SHGetUserDisplayName(PWSTR buf, ULONG *cch)
{
  if (!buf || !cch || !*cch) {
    return E_INVALIDARG;
  }
  DWORD len = *cch;
  if (!SHGetUserNameW(buf, &len)) {
    return E_FAIL;
  }
  *cch = len;
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SHGetComputerDisplayName(
  PCWSTR server, DWORD flags, PWSTR buf, DWORD cch, DWORD *out_flags)
{
  if (out_flags) {
    *out_flags = 0;
  }
  if (!buf || !cch) {
    return E_INVALIDARG;
  }
  if (server && server[0]) {
    lstrcpynW(buf, server, (int)cch);
    return S_OK;
  }
  DWORD n = cch;
  if (!GetComputerNameW(buf, &n)) {
    return HRESULT_FROM_WIN32(GetLastError());
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SHGetCorrectOwnerSid(
  HANDLE token, DWORD flags, void **ppsid)
{
  if (!ppsid) {
    return E_POINTER;
  }
  *ppsid = nullptr;
  return E_ACCESSDENIED;
}

DECLSPEC_EXPORT BOOL WINAPI SHTestTokenPrivilegeW(HANDLE token, PCWSTR priv)
{
  return priv != nullptr && priv[0] != 0 && IsUserAnAdmin();
}

DECLSPEC_EXPORT BOOL WINAPI SHIsCurrentThreadOnUserDesktop(void)
{
  return GetThreadDesktop(GetCurrentThreadId()) != nullptr;
}

DECLSPEC_EXPORT HRESULT WINAPI SHCreateSessionKey(REGSAM sam, HKEY *phkey)
{
  if (!phkey) {
    return E_POINTER;
  }
  *phkey = nullptr;
  WCHAR path[128];
  _snwprintf(
    path, RTL_NUMBER_OF(path),
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\SessionInfo\\%lu",
    (unsigned long)GetCurrentSessionId());
  LONG err = RegCreateKeyExW(
    HKEY_CURRENT_USER, path, 0, nullptr, REG_OPTION_VOLATILE, sam, nullptr,
    phkey, nullptr);
  return err == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32((DWORD)err);
}

DECLSPEC_EXPORT void WINAPI SHSettingsChanged(WPARAM wp, PCWSTR section)
{
  SHChangeNotify(0x08000000L, 0, nullptr, nullptr);
}

DECLSPEC_EXPORT BOOL WINAPI SHShouldShowWizards(IUnknown *site)
{
  DWORD val = 0;
  DWORD sz = sizeof(val);
  if (RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
        L"DisableWizards", RRF_RT_REG_DWORD, nullptr, &val, &sz) ==
      ERROR_SUCCESS) {
    return val == 0;
  }
  return site != nullptr || TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI OldReadCabinetState(void *pcs, int length)
{
  typedef BOOL(WINAPI *READ_CAB)(void *, int);
  HMODULE sh = GetModuleHandleW(L"shell32.dll");
  READ_CAB fn =
    sh ? (READ_CAB)(void *)GetProcAddress(sh, "ReadCabinetState") : nullptr;
  return fn ? fn(pcs, length) : FALSE;
}

DECLSPEC_EXPORT void WINAPI CheckWinIniForAssocs(void)
{
  SHChangeNotify(0x08000000L, 0, nullptr, nullptr);
}

static volatile LONG g_ws_drive_cache_gen;
static volatile LONG g_ws_lib_cache_gen;
static volatile LONG g_ws_verbs_cache_gen;

DECLSPEC_EXPORT void WINAPI InvalidateDriveType(int drive)
{
  InterlockedIncrement(&g_ws_drive_cache_gen);
  if (drive >= 0 && drive <= 25) {
    WCHAR root[4] = {(WCHAR)(L'A' + drive), L':', L'\\', 0};
    SHChangeNotify(0x00000100L, 0x0005, root, nullptr);
  }
}

DECLSPEC_EXPORT HRESULT WINAPI SHExtCoCreateInstanceString(
  PCWSTR clsid_str, IUnknown *outer, DWORD flags, REFIID riid, void **ppv)
{
  return SHCoCreateInstanceWorker(clsid_str, nullptr, outer, riid, ppv);
}

DECLSPEC_EXPORT HMODULE WINAPI SHPinDllOfCLSIDStr(PCWSTR clsid_str)
{
  if (!clsid_str || !clsid_str[0]) {
    return nullptr;
  }
  WCHAR key[128];
  _snwprintf(key, RTL_NUMBER_OF(key), L"CLSID\\%ls\\InprocServer32", clsid_str);
  WCHAR dll[MAX_PATH];
  DWORD bytes = sizeof(dll);
  if (RegGetValueW(
        HKEY_CLASSES_ROOT, key, nullptr, RRF_RT_REG_SZ, nullptr, dll, &bytes) !=
      ERROR_SUCCESS) {
    return nullptr;
  }
  return LoadLibraryW(dll);
}

DECLSPEC_EXPORT HRESULT WINAPI RegGetValueString(
  HKEY root, PCWSTR subkey, PCWSTR val_name, PWSTR buf, DWORD cch)
{
  if (!buf || !cch) {
    return E_INVALIDARG;
  }
  buf[0] = 0;
  DWORD bytes = cch * sizeof(WCHAR);
  LONG err = RegGetValueW(
    root, subkey, val_name, RRF_RT_REG_SZ, nullptr, buf, &bytes);
  return err == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32((DWORD)err);
}

DECLSPEC_EXPORT HRESULT WINAPI VerifySaferTrust(PCWSTR path, DWORD *level)
{
  if (level) {
    *level = 0x00040000u;
  }
  if (!path || !path[0]) {
    return E_INVALIDARG;
  }
  return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES
           ? S_OK
           : HRESULT_FROM_WIN32(GetLastError());
}

DECLSPEC_EXPORT void WINAPI _CleanRecentDocs(void)
{
  SHAddToRecentDocs(0, nullptr);
}

DECLSPEC_EXPORT void WINAPI DataAccessCaches_InvalidateForLibrary(PCWSTR path)
{
  InterlockedIncrement(&g_ws_lib_cache_gen);
  if (path && path[0]) {
    SHChangeNotify(0x00001000L, 0x0005, path, nullptr);
  }
}

DECLSPEC_EXPORT void WINAPI StateRepoVerbsCache_Destroy(void)
{
  InterlockedExchange(&g_ws_verbs_cache_gen, 0);
}

DECLSPEC_EXPORT HRESULT WINAPI StateRepoVerbsCache_RebuildCacheAsync(void)
{
  InterlockedIncrement(&g_ws_verbs_cache_gen);
  SHChangeNotify(0x08000000L, 0, nullptr, nullptr);
  return S_OK;
}
