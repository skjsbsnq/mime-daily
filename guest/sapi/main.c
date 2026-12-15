#include <mime/win32/objbase.h>
#include <mime/win32/winbase.h>

#define SPERR_NOT_FOUND ((HRESULT)0x8004503A)
#define SPERR_NO_MORE_ITEMS ((HRESULT)0x80045039)
#define SPERR_UNINITIALIZED ((HRESULT)0x80045001)
#define SPERR_ALREADY_INITIALIZED ((HRESULT)0x80045002)

MIME_DEFINE_GUID(CLSID_SpObjectTokenCategory, 0xA910187F, 0x0C7A, 0x45AC, 0x92, 0xCC, 0x59, 0xED, 0xAF, 0xB7, 0x7B,
                 0x53);
MIME_DEFINE_GUID(CLSID_SpVoice, 0x96749377, 0x3391, 0x11D2, 0x9E, 0xE3, 0x00, 0xC0, 0x4F, 0x79, 0x73, 0x96);

MIME_DEFINE_GUID(IID_ISpDataKey, 0x14056581, 0xE16C, 0x11D2, 0xBB, 0x90, 0x00, 0xC0, 0x4F, 0x8E, 0xE6, 0xC0);
MIME_DEFINE_GUID(IID_ISpObjectTokenCategory, 0x2D3D3845, 0x39AF, 0x4850, 0xBB, 0xF9, 0x40, 0xB4, 0x97, 0x80, 0x01,
                 0x1D);
MIME_DEFINE_GUID(IID_ISpObjectToken, 0x14056589, 0xE16C, 0x11D2, 0xBB, 0x90, 0x00, 0xC0, 0x4F, 0x8E, 0xE6, 0xC0);
MIME_DEFINE_GUID(IID_IEnumSpObjectTokens, 0x06B64F9E, 0x7FDA, 0x11D2, 0xB4, 0xF2, 0x00, 0xC0, 0x4F, 0x79, 0x73, 0x96);
MIME_DEFINE_GUID(IID_ISpNotifySource, 0x5EFF4AEF, 0x8487, 0x11D2, 0x96, 0x1C, 0x00, 0xC0, 0x4F, 0x8E, 0xE6, 0x28);
MIME_DEFINE_GUID(IID_ISpEventSource, 0xBE7A9CCE, 0x5F9E, 0x11D2, 0x96, 0x0F, 0x00, 0xC0, 0x4F, 0x8E, 0xE6, 0x28);
MIME_DEFINE_GUID(IID_ISpVoice, 0x6C44DF74, 0x72B9, 0x4992, 0xA1, 0xEC, 0xEF, 0x99, 0x6E, 0x04, 0x22, 0xD4);

typedef struct ISpDataKey ISpDataKey;
typedef struct ISpObjectTokenCategory ISpObjectTokenCategory;
typedef struct ISpObjectToken ISpObjectToken;
typedef struct IEnumSpObjectTokens IEnumSpObjectTokens;
typedef struct ISpVoice ISpVoice;

typedef struct ISpDataKeyVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(ISpDataKey *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(ISpDataKey *);
  ULONG(STDMETHODCALLTYPE *Release)(ISpDataKey *);
  HRESULT(STDMETHODCALLTYPE *SetData)(ISpDataKey *, LPCWSTR, ULONG, const BYTE *);
  HRESULT(STDMETHODCALLTYPE *GetData)(ISpDataKey *, LPCWSTR, ULONG *, BYTE *);
  HRESULT(STDMETHODCALLTYPE *SetStringValue)(ISpDataKey *, LPCWSTR, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *GetStringValue)(ISpDataKey *, LPCWSTR, LPWSTR *);
  HRESULT(STDMETHODCALLTYPE *SetDWORD)(ISpDataKey *, LPCWSTR, DWORD);
  HRESULT(STDMETHODCALLTYPE *GetDWORD)(ISpDataKey *, LPCWSTR, DWORD *);
  HRESULT(STDMETHODCALLTYPE *OpenKey)(ISpDataKey *, LPCWSTR, ISpDataKey **);
  HRESULT(STDMETHODCALLTYPE *CreateKey)(ISpDataKey *, LPCWSTR, ISpDataKey **);
  HRESULT(STDMETHODCALLTYPE *DeleteKey)(ISpDataKey *, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *DeleteValue)(ISpDataKey *, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *EnumKeys)(ISpDataKey *, ULONG, LPWSTR *);
  HRESULT(STDMETHODCALLTYPE *EnumValues)(ISpDataKey *, ULONG, LPWSTR *);
} ISpDataKeyVtbl;

struct ISpDataKey {
  const ISpDataKeyVtbl *lpVtbl;
};

typedef struct ISpObjectTokenCategoryVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(ISpObjectTokenCategory *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(ISpObjectTokenCategory *);
  ULONG(STDMETHODCALLTYPE *Release)(ISpObjectTokenCategory *);
  HRESULT(STDMETHODCALLTYPE *SetData)(ISpObjectTokenCategory *, LPCWSTR, ULONG, const BYTE *);
  HRESULT(STDMETHODCALLTYPE *GetData)(ISpObjectTokenCategory *, LPCWSTR, ULONG *, BYTE *);
  HRESULT(STDMETHODCALLTYPE *SetStringValue)(ISpObjectTokenCategory *, LPCWSTR, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *GetStringValue)(ISpObjectTokenCategory *, LPCWSTR, LPWSTR *);
  HRESULT(STDMETHODCALLTYPE *SetDWORD)(ISpObjectTokenCategory *, LPCWSTR, DWORD);
  HRESULT(STDMETHODCALLTYPE *GetDWORD)(ISpObjectTokenCategory *, LPCWSTR, DWORD *);
  HRESULT(STDMETHODCALLTYPE *OpenKey)(ISpObjectTokenCategory *, LPCWSTR, ISpDataKey **);
  HRESULT(STDMETHODCALLTYPE *CreateKey)(ISpObjectTokenCategory *, LPCWSTR, ISpDataKey **);
  HRESULT(STDMETHODCALLTYPE *DeleteKey)(ISpObjectTokenCategory *, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *DeleteValue)(ISpObjectTokenCategory *, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *EnumKeys)(ISpObjectTokenCategory *, ULONG, LPWSTR *);
  HRESULT(STDMETHODCALLTYPE *EnumValues)(ISpObjectTokenCategory *, ULONG, LPWSTR *);
  HRESULT(STDMETHODCALLTYPE *SetId)(ISpObjectTokenCategory *, LPCWSTR, BOOL);
  HRESULT(STDMETHODCALLTYPE *GetId)(ISpObjectTokenCategory *, LPWSTR *);
  HRESULT(STDMETHODCALLTYPE *GetDataKey)(ISpObjectTokenCategory *, int, ISpDataKey **);
  HRESULT(STDMETHODCALLTYPE *EnumTokens)(ISpObjectTokenCategory *, LPCWSTR, LPCWSTR, IEnumSpObjectTokens **);
  HRESULT(STDMETHODCALLTYPE *SetDefaultTokenId)(ISpObjectTokenCategory *, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *GetDefaultTokenId)(ISpObjectTokenCategory *, LPWSTR *);
} ISpObjectTokenCategoryVtbl;

struct ISpObjectTokenCategory {
  const ISpObjectTokenCategoryVtbl *lpVtbl;
};

typedef struct ISpObjectTokenVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(ISpObjectToken *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(ISpObjectToken *);
  ULONG(STDMETHODCALLTYPE *Release)(ISpObjectToken *);
  HRESULT(STDMETHODCALLTYPE *SetData)(ISpObjectToken *, LPCWSTR, ULONG, const BYTE *);
  HRESULT(STDMETHODCALLTYPE *GetData)(ISpObjectToken *, LPCWSTR, ULONG *, BYTE *);
  HRESULT(STDMETHODCALLTYPE *SetStringValue)(ISpObjectToken *, LPCWSTR, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *GetStringValue)(ISpObjectToken *, LPCWSTR, LPWSTR *);
  HRESULT(STDMETHODCALLTYPE *SetDWORD)(ISpObjectToken *, LPCWSTR, DWORD);
  HRESULT(STDMETHODCALLTYPE *GetDWORD)(ISpObjectToken *, LPCWSTR, DWORD *);
  HRESULT(STDMETHODCALLTYPE *OpenKey)(ISpObjectToken *, LPCWSTR, ISpDataKey **);
  HRESULT(STDMETHODCALLTYPE *CreateKey)(ISpObjectToken *, LPCWSTR, ISpDataKey **);
  HRESULT(STDMETHODCALLTYPE *DeleteKey)(ISpObjectToken *, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *DeleteValue)(ISpObjectToken *, LPCWSTR);
  HRESULT(STDMETHODCALLTYPE *EnumKeys)(ISpObjectToken *, ULONG, LPWSTR *);
  HRESULT(STDMETHODCALLTYPE *EnumValues)(ISpObjectToken *, ULONG, LPWSTR *);
  HRESULT(STDMETHODCALLTYPE *SetId)(ISpObjectToken *, LPCWSTR, LPCWSTR, BOOL);
  HRESULT(STDMETHODCALLTYPE *GetId)(ISpObjectToken *, LPWSTR *);
  HRESULT(STDMETHODCALLTYPE *GetCategory)(ISpObjectToken *, ISpObjectTokenCategory **);
  HRESULT(STDMETHODCALLTYPE *CreateInstance)(ISpObjectToken *, IUnknown *, DWORD, REFIID, void **);
  HRESULT(STDMETHODCALLTYPE *GetStorageFileName)(ISpObjectToken *, REFCLSID, LPCWSTR, LPCWSTR, ULONG, LPWSTR *);
  HRESULT(STDMETHODCALLTYPE *RemoveStorageFileName)(ISpObjectToken *, REFCLSID, LPCWSTR, BOOL);
  HRESULT(STDMETHODCALLTYPE *Remove)(ISpObjectToken *, const CLSID *);
  HRESULT(STDMETHODCALLTYPE *IsUISupported)(ISpObjectToken *, LPCWSTR, void *, ULONG, IUnknown *, BOOL *);
  HRESULT(STDMETHODCALLTYPE *DisplayUI)(ISpObjectToken *, HWND, LPCWSTR, LPCWSTR, void *, ULONG, IUnknown *);
  HRESULT(STDMETHODCALLTYPE *MatchesAttributes)(ISpObjectToken *, LPCWSTR, BOOL *);
} ISpObjectTokenVtbl;

struct ISpObjectToken {
  const ISpObjectTokenVtbl *lpVtbl;
};

typedef struct IEnumSpObjectTokensVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(IEnumSpObjectTokens *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(IEnumSpObjectTokens *);
  ULONG(STDMETHODCALLTYPE *Release)(IEnumSpObjectTokens *);
  HRESULT(STDMETHODCALLTYPE *Next)(IEnumSpObjectTokens *, ULONG, ISpObjectToken **, ULONG *);
  HRESULT(STDMETHODCALLTYPE *Skip)(IEnumSpObjectTokens *, ULONG);
  HRESULT(STDMETHODCALLTYPE *Reset)(IEnumSpObjectTokens *);
  HRESULT(STDMETHODCALLTYPE *Clone)(IEnumSpObjectTokens *, IEnumSpObjectTokens **);
  HRESULT(STDMETHODCALLTYPE *Item)(IEnumSpObjectTokens *, ULONG, ISpObjectToken **);
  HRESULT(STDMETHODCALLTYPE *GetCount)(IEnumSpObjectTokens *, ULONG *);
} IEnumSpObjectTokensVtbl;

struct IEnumSpObjectTokens {
  const IEnumSpObjectTokensVtbl *lpVtbl;
};

typedef struct ISpVoiceVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(ISpVoice *, REFIID, void **);
  ULONG(STDMETHODCALLTYPE *AddRef)(ISpVoice *);
  ULONG(STDMETHODCALLTYPE *Release)(ISpVoice *);
  HRESULT(STDMETHODCALLTYPE *SetNotifySink)(ISpVoice *, void *);
  HRESULT(STDMETHODCALLTYPE *SetNotifyWindowMessage)(ISpVoice *, HWND, UINT, WPARAM, LPARAM);
  HRESULT(STDMETHODCALLTYPE *SetNotifyCallbackFunction)(ISpVoice *, void *, WPARAM, LPARAM);
  HRESULT(STDMETHODCALLTYPE *SetNotifyCallbackInterface)(ISpVoice *, void *, WPARAM, LPARAM);
  HRESULT(STDMETHODCALLTYPE *SetNotifyWin32Event)(ISpVoice *);
  HRESULT(STDMETHODCALLTYPE *WaitForNotifyEvent)(ISpVoice *, DWORD);
  HANDLE(STDMETHODCALLTYPE *GetNotifyEventHandle)(ISpVoice *);
  HRESULT(STDMETHODCALLTYPE *SetInterest)(ISpVoice *, ULONGLONG, ULONGLONG);
  HRESULT(STDMETHODCALLTYPE *GetEvents)(ISpVoice *, ULONG, void *, ULONG *);
  HRESULT(STDMETHODCALLTYPE *GetInfo)(ISpVoice *, void *);
  HRESULT(STDMETHODCALLTYPE *SetOutput)(ISpVoice *, IUnknown *, BOOL);
  HRESULT(STDMETHODCALLTYPE *GetOutputObjectToken)(ISpVoice *, ISpObjectToken **);
  HRESULT(STDMETHODCALLTYPE *GetOutputStream)(ISpVoice *, void **);
  HRESULT(STDMETHODCALLTYPE *Pause)(ISpVoice *);
  HRESULT(STDMETHODCALLTYPE *Resume)(ISpVoice *);
  HRESULT(STDMETHODCALLTYPE *SetVoice)(ISpVoice *, ISpObjectToken *);
  HRESULT(STDMETHODCALLTYPE *GetVoice)(ISpVoice *, ISpObjectToken **);
  HRESULT(STDMETHODCALLTYPE *Speak)(ISpVoice *, LPCWSTR, DWORD, ULONG *);
  HRESULT(STDMETHODCALLTYPE *SpeakStream)(ISpVoice *, void *, DWORD, ULONG *);
  HRESULT(STDMETHODCALLTYPE *GetStatus)(ISpVoice *, void *, LPWSTR *);
  HRESULT(STDMETHODCALLTYPE *Skip)(ISpVoice *, LPCWSTR, LONG, ULONG *);
  HRESULT(STDMETHODCALLTYPE *SetPriority)(ISpVoice *, int);
  HRESULT(STDMETHODCALLTYPE *GetPriority)(ISpVoice *, int *);
  HRESULT(STDMETHODCALLTYPE *SetAlertBoundary)(ISpVoice *, int);
  HRESULT(STDMETHODCALLTYPE *GetAlertBoundary)(ISpVoice *, int *);
  HRESULT(STDMETHODCALLTYPE *SetRate)(ISpVoice *, LONG);
  HRESULT(STDMETHODCALLTYPE *GetRate)(ISpVoice *, LONG *);
  HRESULT(STDMETHODCALLTYPE *SetVolume)(ISpVoice *, USHORT);
  HRESULT(STDMETHODCALLTYPE *GetVolume)(ISpVoice *, USHORT *);
  HRESULT(STDMETHODCALLTYPE *WaitUntilDone)(ISpVoice *, ULONG);
  HRESULT(STDMETHODCALLTYPE *SetSyncSpeakTimeout)(ISpVoice *, ULONG);
  HRESULT(STDMETHODCALLTYPE *GetSyncSpeakTimeout)(ISpVoice *, ULONG *);
  HANDLE(STDMETHODCALLTYPE *SpeakCompleteEvent)(ISpVoice *);
  HRESULT(STDMETHODCALLTYPE *IsUISupported)(ISpVoice *, LPCWSTR, void *, ULONG, BOOL *);
  HRESULT(STDMETHODCALLTYPE *DisplayUI)(ISpVoice *, HWND, LPCWSTR, LPCWSTR, void *, ULONG);
} ISpVoiceVtbl;

struct ISpVoice {
  const ISpVoiceVtbl *lpVtbl;
};

static LONG g_objects;
static LONG g_locks;

static void *sapi_alloc(SIZE_T size) {
  return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size ? size : 1);
}

static void sapi_free(void *ptr) {
  if (ptr)
    HeapFree(GetProcessHeap(), 0, ptr);
}

static SIZE_T wlen(LPCWSTR s) {
  SIZE_T n = 0;
  if (!s)
    return 0;
  while (s[n])
    n++;
  return n;
}

static WCHAR wlower(WCHAR c) {
  return (c >= L'A' && c <= L'Z') ? (WCHAR)(c + (L'a' - L'A')) : c;
}

static BOOL wprefix_ci(LPCWSTR s, LPCWSTR prefix, LPCWSTR *rest) {
  while (*prefix) {
    if (wlower(*s) != wlower(*prefix))
      return FALSE;
    s++;
    prefix++;
  }
  if (rest)
    *rest = s;
  return TRUE;
}

static LPWSTR dup_cotask(LPCWSTR s) {
  if (!s)
    return nullptr;
  SIZE_T n = wlen(s) + 1;
  LPWSTR out = (LPWSTR)CoTaskMemAlloc(n * sizeof(WCHAR));
  if (!out)
    return nullptr;
  for (SIZE_T i = 0; i < n; i++)
    out[i] = s[i];
  return out;
}

static LPWSTR dup_heap(LPCWSTR s) {
  if (!s)
    return nullptr;
  SIZE_T n = wlen(s) + 1;
  LPWSTR out = (LPWSTR)sapi_alloc(n * sizeof(WCHAR));
  if (!out)
    return nullptr;
  for (SIZE_T i = 0; i < n; i++)
    out[i] = s[i];
  return out;
}

static BOOL parse_reg_root(LPCWSTR path, HKEY *root, LPCWSTR *subkey) {
  if (!path)
    return FALSE;
  if (wprefix_ci(path, L"HKEY_LOCAL_MACHINE\\", subkey) || wprefix_ci(path, L"HKLM\\", subkey)) {
    *root = HKEY_LOCAL_MACHINE;
    return TRUE;
  }
  if (wprefix_ci(path, L"HKEY_CURRENT_USER\\", subkey) || wprefix_ci(path, L"HKCU\\", subkey)) {
    *root = HKEY_CURRENT_USER;
    return TRUE;
  }
  if (wprefix_ci(path, L"HKEY_CLASSES_ROOT\\", subkey) || wprefix_ci(path, L"HKCR\\", subkey)) {
    *root = HKEY_CLASSES_ROOT;
    return TRUE;
  }
  return FALSE;
}

/* ------------------------------------------------------------------ reg helpers */

static HRESULT reg_get_data(HKEY hkey, LPCWSTR name, ULONG *cb, BYTE *data) {
  if (!hkey)
    return SPERR_UNINITIALIZED;
  if (!cb)
    return E_POINTER;
  DWORD type = 0;
  DWORD size = *cb;
  LSTATUS st = RegQueryValueExW(hkey, (name && !name[0]) ? nullptr : name, nullptr, &type, data, &size);
  if (st == ERROR_FILE_NOT_FOUND)
    return SPERR_NOT_FOUND;
  if (st != ERROR_SUCCESS)
    return HRESULT_FROM_WIN32(st);
  *cb = size;
  return S_OK;
}

static HRESULT reg_get_string(HKEY hkey, LPCWSTR name, LPWSTR *out) {
  if (!out)
    return E_POINTER;
  *out = nullptr;
  if (!hkey)
    return SPERR_UNINITIALIZED;
  LPCWSTR qname = (name && !name[0]) ? nullptr : name;
  DWORD type = 0;
  DWORD bytes = 0;
  LSTATUS st = RegQueryValueExW(hkey, qname, nullptr, &type, nullptr, &bytes);
  if (st == ERROR_FILE_NOT_FOUND)
    return SPERR_NOT_FOUND;
  if (st != ERROR_SUCCESS)
    return HRESULT_FROM_WIN32(st);
  if (type != REG_SZ && type != REG_EXPAND_SZ)
    return SPERR_NOT_FOUND;
  SIZE_T chars = (bytes / sizeof(WCHAR)) + 2;
  LPWSTR buf = (LPWSTR)CoTaskMemAlloc(chars * sizeof(WCHAR));
  if (!buf)
    return E_OUTOFMEMORY;
  buf[0] = 0;
  st = RegQueryValueExW(hkey, qname, nullptr, &type, (BYTE *)buf, &bytes);
  if (st != ERROR_SUCCESS) {
    CoTaskMemFree(buf);
    return HRESULT_FROM_WIN32(st);
  }
  buf[bytes / sizeof(WCHAR)] = 0;
  *out = buf;
  return S_OK;
}

static HRESULT reg_get_dword(HKEY hkey, LPCWSTR name, DWORD *out) {
  if (!out)
    return E_POINTER;
  if (!hkey)
    return SPERR_UNINITIALIZED;
  DWORD type = 0;
  DWORD val = 0;
  DWORD bytes = sizeof(val);
  LSTATUS st = RegQueryValueExW(hkey, (name && !name[0]) ? nullptr : name, nullptr, &type, (BYTE *)&val, &bytes);
  if (st == ERROR_FILE_NOT_FOUND)
    return SPERR_NOT_FOUND;
  if (st != ERROR_SUCCESS)
    return HRESULT_FROM_WIN32(st);
  if (type != REG_DWORD)
    return SPERR_NOT_FOUND;
  *out = val;
  return S_OK;
}

static HRESULT reg_enum_keys(HKEY hkey, ULONG index, LPWSTR *out) {
  if (!out)
    return E_POINTER;
  *out = nullptr;
  if (!hkey)
    return SPERR_UNINITIALIZED;
  WCHAR buf[256];
  DWORD len = 256;
  LSTATUS st = RegEnumKeyExW(hkey, index, buf, &len, nullptr, nullptr, nullptr, nullptr);
  if (st == ERROR_NO_MORE_ITEMS)
    return SPERR_NO_MORE_ITEMS;
  if (st != ERROR_SUCCESS)
    return HRESULT_FROM_WIN32(st);
  *out = dup_cotask(buf);
  return *out ? S_OK : E_OUTOFMEMORY;
}

static HRESULT reg_enum_values(HKEY hkey, ULONG index, LPWSTR *out) {
  if (!out)
    return E_POINTER;
  *out = nullptr;
  if (!hkey)
    return SPERR_UNINITIALIZED;
  WCHAR buf[256];
  DWORD len = 256;
  LSTATUS st = RegEnumValueW(hkey, index, buf, &len, nullptr, nullptr, nullptr, nullptr);
  if (st == ERROR_NO_MORE_ITEMS)
    return SPERR_NO_MORE_ITEMS;
  if (st != ERROR_SUCCESS)
    return HRESULT_FROM_WIN32(st);
  *out = dup_cotask(buf);
  return *out ? S_OK : E_OUTOFMEMORY;
}

/* ------------------------------------------------------------------ ISpDataKey */

typedef struct SpDataKeyObj {
  ISpDataKey iface;
  LONG ref;
  HKEY hkey;
} SpDataKeyObj;

static HRESULT create_data_key(HKEY hkey, ISpDataKey **out);

static HRESULT STDMETHODCALLTYPE dk_query(ISpDataKey *self, REFIID riid, void **out) {
  if (!out)
    return E_POINTER;
  if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_ISpDataKey)) {
    *out = self;
    self->lpVtbl->AddRef(self);
    return S_OK;
  }
  *out = nullptr;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE dk_addref(ISpDataKey *self) {
  SpDataKeyObj *obj = (SpDataKeyObj *)self;
  return (ULONG)InterlockedIncrement(&obj->ref);
}

static ULONG STDMETHODCALLTYPE dk_release(ISpDataKey *self) {
  SpDataKeyObj *obj = (SpDataKeyObj *)self;
  LONG r = InterlockedDecrement(&obj->ref);
  if (r == 0) {
    if (obj->hkey)
      RegCloseKey(obj->hkey);
    sapi_free(obj);
    InterlockedDecrement(&g_objects);
  }
  return (ULONG)r;
}

static HRESULT STDMETHODCALLTYPE dk_set_data(ISpDataKey *self, LPCWSTR name, ULONG cb, const BYTE *data) {
  (void)self;
  (void)name;
  (void)cb;
  (void)data;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE dk_get_data(ISpDataKey *self, LPCWSTR name, ULONG *cb, BYTE *data) {
  return reg_get_data(((SpDataKeyObj *)self)->hkey, name, cb, data);
}

static HRESULT STDMETHODCALLTYPE dk_set_str(ISpDataKey *self, LPCWSTR name, LPCWSTR val) {
  (void)self;
  (void)name;
  (void)val;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE dk_get_str(ISpDataKey *self, LPCWSTR name, LPWSTR *out) {
  return reg_get_string(((SpDataKeyObj *)self)->hkey, name, out);
}

static HRESULT STDMETHODCALLTYPE dk_set_dword(ISpDataKey *self, LPCWSTR name, DWORD val) {
  (void)self;
  (void)name;
  (void)val;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE dk_get_dword(ISpDataKey *self, LPCWSTR name, DWORD *out) {
  return reg_get_dword(((SpDataKeyObj *)self)->hkey, name, out);
}

static HRESULT STDMETHODCALLTYPE dk_open_key(ISpDataKey *self, LPCWSTR subkey, ISpDataKey **out) {
  SpDataKeyObj *obj = (SpDataKeyObj *)self;
  if (!out)
    return E_POINTER;
  *out = nullptr;
  if (!obj->hkey)
    return SPERR_UNINITIALIZED;
  HKEY sub = nullptr;
  LSTATUS st = RegOpenKeyExW(obj->hkey, subkey, 0, KEY_READ, &sub);
  if (st == ERROR_FILE_NOT_FOUND)
    return SPERR_NOT_FOUND;
  if (st != ERROR_SUCCESS)
    return HRESULT_FROM_WIN32(st);
  HRESULT hr = create_data_key(sub, out);
  if (FAILED(hr))
    RegCloseKey(sub);
  return hr;
}

static HRESULT STDMETHODCALLTYPE dk_create_key(ISpDataKey *self, LPCWSTR subkey, ISpDataKey **out) {
  (void)self;
  (void)subkey;
  if (out)
    *out = nullptr;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE dk_delete_key(ISpDataKey *self, LPCWSTR subkey) {
  (void)self;
  (void)subkey;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE dk_delete_val(ISpDataKey *self, LPCWSTR name) {
  (void)self;
  (void)name;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE dk_enum_keys(ISpDataKey *self, ULONG index, LPWSTR *out) {
  return reg_enum_keys(((SpDataKeyObj *)self)->hkey, index, out);
}

static HRESULT STDMETHODCALLTYPE dk_enum_vals(ISpDataKey *self, ULONG index, LPWSTR *out) {
  return reg_enum_values(((SpDataKeyObj *)self)->hkey, index, out);
}

static const ISpDataKeyVtbl g_dk_vtbl = {
  dk_query,   dk_addref,    dk_release,  dk_set_data,   dk_get_data,   dk_set_str,   dk_get_str,
  dk_set_dword, dk_get_dword, dk_open_key, dk_create_key, dk_delete_key, dk_delete_val, dk_enum_keys,
  dk_enum_vals,
};

static HRESULT create_data_key(HKEY hkey, ISpDataKey **out) {
  SpDataKeyObj *obj = (SpDataKeyObj *)sapi_alloc(sizeof(*obj));
  if (!obj)
    return E_OUTOFMEMORY;
  obj->iface.lpVtbl = &g_dk_vtbl;
  obj->ref = 1;
  obj->hkey = hkey;
  InterlockedIncrement(&g_objects);
  *out = &obj->iface;
  return S_OK;
}

/* ------------------------------------------------------------------ ISpObjectToken */

typedef struct SpTokenObj {
  ISpObjectToken iface;
  LONG ref;
  HKEY hkey;
  LPWSTR id;
  LPWSTR cat_id;
} SpTokenObj;

static HRESULT create_token(LPCWSTR cat_id, LPCWSTR token_id, HKEY hkey, ISpObjectToken **out);
static HRESULT create_category(REFIID riid, void **out);

static HRESULT STDMETHODCALLTYPE tok_query(ISpObjectToken *self, REFIID riid, void **out) {
  if (!out)
    return E_POINTER;
  if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_ISpDataKey) || IsEqualGUID(riid, &IID_ISpObjectToken)) {
    *out = self;
    self->lpVtbl->AddRef(self);
    return S_OK;
  }
  *out = nullptr;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE tok_addref(ISpObjectToken *self) {
  SpTokenObj *obj = (SpTokenObj *)self;
  return (ULONG)InterlockedIncrement(&obj->ref);
}

static ULONG STDMETHODCALLTYPE tok_release(ISpObjectToken *self) {
  SpTokenObj *obj = (SpTokenObj *)self;
  LONG r = InterlockedDecrement(&obj->ref);
  if (r == 0) {
    if (obj->hkey)
      RegCloseKey(obj->hkey);
    sapi_free(obj->id);
    sapi_free(obj->cat_id);
    sapi_free(obj);
    InterlockedDecrement(&g_objects);
  }
  return (ULONG)r;
}

static HRESULT STDMETHODCALLTYPE tok_set_data(ISpObjectToken *self, LPCWSTR name, ULONG cb, const BYTE *data) {
  (void)self;
  (void)name;
  (void)cb;
  (void)data;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE tok_get_data(ISpObjectToken *self, LPCWSTR name, ULONG *cb, BYTE *data) {
  return reg_get_data(((SpTokenObj *)self)->hkey, name, cb, data);
}

static HRESULT STDMETHODCALLTYPE tok_set_str(ISpObjectToken *self, LPCWSTR name, LPCWSTR val) {
  (void)self;
  (void)name;
  (void)val;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE tok_get_str(ISpObjectToken *self, LPCWSTR name, LPWSTR *out) {
  return reg_get_string(((SpTokenObj *)self)->hkey, name, out);
}

static HRESULT STDMETHODCALLTYPE tok_set_dword(ISpObjectToken *self, LPCWSTR name, DWORD val) {
  (void)self;
  (void)name;
  (void)val;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE tok_get_dword(ISpObjectToken *self, LPCWSTR name, DWORD *out) {
  return reg_get_dword(((SpTokenObj *)self)->hkey, name, out);
}

static HRESULT STDMETHODCALLTYPE tok_open_key(ISpObjectToken *self, LPCWSTR subkey, ISpDataKey **out) {
  SpTokenObj *obj = (SpTokenObj *)self;
  if (!out)
    return E_POINTER;
  *out = nullptr;
  if (!obj->hkey)
    return SPERR_UNINITIALIZED;
  HKEY sub = nullptr;
  LSTATUS st = RegOpenKeyExW(obj->hkey, subkey, 0, KEY_READ, &sub);
  if (st == ERROR_FILE_NOT_FOUND)
    return SPERR_NOT_FOUND;
  if (st != ERROR_SUCCESS)
    return HRESULT_FROM_WIN32(st);
  HRESULT hr = create_data_key(sub, out);
  if (FAILED(hr))
    RegCloseKey(sub);
  return hr;
}

static HRESULT STDMETHODCALLTYPE tok_create_key(ISpObjectToken *self, LPCWSTR subkey, ISpDataKey **out) {
  (void)self;
  (void)subkey;
  if (out)
    *out = nullptr;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE tok_delete_key(ISpObjectToken *self, LPCWSTR subkey) {
  (void)self;
  (void)subkey;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE tok_delete_val(ISpObjectToken *self, LPCWSTR name) {
  (void)self;
  (void)name;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE tok_enum_keys(ISpObjectToken *self, ULONG index, LPWSTR *out) {
  return reg_enum_keys(((SpTokenObj *)self)->hkey, index, out);
}

static HRESULT STDMETHODCALLTYPE tok_enum_vals(ISpObjectToken *self, ULONG index, LPWSTR *out) {
  return reg_enum_values(((SpTokenObj *)self)->hkey, index, out);
}

static HRESULT STDMETHODCALLTYPE tok_set_id(ISpObjectToken *self, LPCWSTR cat_id, LPCWSTR token_id, BOOL create) {
  SpTokenObj *obj = (SpTokenObj *)self;
  (void)create;
  if (obj->hkey)
    return SPERR_ALREADY_INITIALIZED;
  HKEY root = nullptr;
  LPCWSTR sub = nullptr;
  if (!parse_reg_root(token_id, &root, &sub))
    return E_INVALIDARG;
  HKEY hk = nullptr;
  LSTATUS st = RegOpenKeyExW(root, sub, 0, KEY_READ, &hk);
  if (st == ERROR_FILE_NOT_FOUND)
    return SPERR_NOT_FOUND;
  if (st != ERROR_SUCCESS)
    return HRESULT_FROM_WIN32(st);
  obj->hkey = hk;
  obj->id = dup_heap(token_id);
  obj->cat_id = cat_id ? dup_heap(cat_id) : nullptr;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE tok_get_id(ISpObjectToken *self, LPWSTR *out) {
  SpTokenObj *obj = (SpTokenObj *)self;
  if (!out)
    return E_POINTER;
  if (!obj->id)
    return SPERR_UNINITIALIZED;
  *out = dup_cotask(obj->id);
  return *out ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE tok_get_category(ISpObjectToken *self, ISpObjectTokenCategory **out) {
  SpTokenObj *obj = (SpTokenObj *)self;
  if (!out)
    return E_POINTER;
  *out = nullptr;
  if (!obj->cat_id)
    return SPERR_UNINITIALIZED;
  ISpObjectTokenCategory *cat = nullptr;
  HRESULT hr = create_category(&IID_ISpObjectTokenCategory, (void **)&cat);
  if (FAILED(hr))
    return hr;
  hr = cat->lpVtbl->SetId(cat, obj->cat_id, FALSE);
  if (FAILED(hr)) {
    cat->lpVtbl->Release(cat);
    return hr;
  }
  *out = cat;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE tok_create_instance(ISpObjectToken *self, IUnknown *outer, DWORD clsctx, REFIID riid,
                                                     void **out) {
  (void)self;
  (void)outer;
  (void)clsctx;
  (void)riid;
  if (out)
    *out = nullptr;
  return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE tok_get_storage(ISpObjectToken *self, REFCLSID clsid, LPCWSTR val, LPCWSTR spec,
                                                 ULONG folder, LPWSTR *out) {
  (void)self;
  (void)clsid;
  (void)val;
  (void)spec;
  (void)folder;
  if (out)
    *out = nullptr;
  return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE tok_rem_storage(ISpObjectToken *self, REFCLSID clsid, LPCWSTR key, BOOL del) {
  (void)self;
  (void)clsid;
  (void)key;
  (void)del;
  return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE tok_remove(ISpObjectToken *self, const CLSID *clsid) {
  (void)self;
  (void)clsid;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE tok_is_ui_sup(ISpObjectToken *self, LPCWSTR type, void *extra, ULONG cb,
                                               IUnknown *obj, BOOL *sup) {
  (void)self;
  (void)type;
  (void)extra;
  (void)cb;
  (void)obj;
  if (sup)
    *sup = FALSE;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE tok_display_ui(ISpObjectToken *self, HWND hwnd, LPCWSTR title, LPCWSTR type,
                                                void *extra, ULONG cb, IUnknown *obj) {
  (void)self;
  (void)hwnd;
  (void)title;
  (void)type;
  (void)extra;
  (void)cb;
  (void)obj;
  return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE tok_matches_attribs(ISpObjectToken *self, LPCWSTR attribs, BOOL *matches) {
  (void)self;
  if (!matches)
    return E_POINTER;
  *matches = (!attribs || !attribs[0]) ? TRUE : TRUE;
  return S_OK;
}

static const ISpObjectTokenVtbl g_tok_vtbl = {
  tok_query,      tok_addref,        tok_release,        tok_set_data,      tok_get_data,
  tok_set_str,    tok_get_str,       tok_set_dword,      tok_get_dword,     tok_open_key,
  tok_create_key, tok_delete_key,    tok_delete_val,     tok_enum_keys,     tok_enum_vals,
  tok_set_id,     tok_get_id,        tok_get_category,   tok_create_instance, tok_get_storage,
  tok_rem_storage, tok_remove,       tok_is_ui_sup,      tok_display_ui,    tok_matches_attribs,
};

static HRESULT create_token(LPCWSTR cat_id, LPCWSTR token_id, HKEY hkey, ISpObjectToken **out) {
  SpTokenObj *obj = (SpTokenObj *)sapi_alloc(sizeof(*obj));
  if (!obj)
    return E_OUTOFMEMORY;
  obj->iface.lpVtbl = &g_tok_vtbl;
  obj->ref = 1;
  obj->hkey = hkey;
  obj->id = dup_heap(token_id);
  obj->cat_id = dup_heap(cat_id);
  InterlockedIncrement(&g_objects);
  *out = &obj->iface;
  return S_OK;
}

/* ------------------------------------------------------------------ IEnumSpObjectTokens */

typedef struct SpEnumObj {
  IEnumSpObjectTokens iface;
  LONG ref;
  ULONG count;
  ULONG index;
  ISpObjectToken **items;
} SpEnumObj;

static HRESULT STDMETHODCALLTYPE enum_query(IEnumSpObjectTokens *self, REFIID riid, void **out) {
  if (!out)
    return E_POINTER;
  if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IEnumSpObjectTokens)) {
    *out = self;
    self->lpVtbl->AddRef(self);
    return S_OK;
  }
  *out = nullptr;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE enum_addref(IEnumSpObjectTokens *self) {
  SpEnumObj *obj = (SpEnumObj *)self;
  return (ULONG)InterlockedIncrement(&obj->ref);
}

static ULONG STDMETHODCALLTYPE enum_release(IEnumSpObjectTokens *self) {
  SpEnumObj *obj = (SpEnumObj *)self;
  LONG r = InterlockedDecrement(&obj->ref);
  if (r == 0) {
    for (ULONG i = 0; i < obj->count; i++)
      if (obj->items[i])
        obj->items[i]->lpVtbl->Release(obj->items[i]);
    sapi_free(obj->items);
    sapi_free(obj);
    InterlockedDecrement(&g_objects);
  }
  return (ULONG)r;
}

static HRESULT STDMETHODCALLTYPE enum_next(IEnumSpObjectTokens *self, ULONG celt, ISpObjectToken **pelt,
                                           ULONG *fetched) {
  SpEnumObj *obj = (SpEnumObj *)self;
  if (!pelt)
    return E_POINTER;
  ULONG n = 0;
  while (n < celt && obj->index < obj->count) {
    ISpObjectToken *tok = obj->items[obj->index++];
    tok->lpVtbl->AddRef(tok);
    pelt[n++] = tok;
  }
  if (fetched)
    *fetched = n;
  return (n == celt) ? S_OK : S_FALSE;
}

static HRESULT STDMETHODCALLTYPE enum_skip(IEnumSpObjectTokens *self, ULONG celt) {
  SpEnumObj *obj = (SpEnumObj *)self;
  if (obj->index + celt > obj->count) {
    obj->index = obj->count;
    return S_FALSE;
  }
  obj->index += celt;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE enum_reset(IEnumSpObjectTokens *self) {
  ((SpEnumObj *)self)->index = 0;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE enum_clone(IEnumSpObjectTokens *self, IEnumSpObjectTokens **out) {
  SpEnumObj *obj = (SpEnumObj *)self;
  if (!out)
    return E_POINTER;
  SpEnumObj *copy = (SpEnumObj *)sapi_alloc(sizeof(*copy));
  if (!copy)
    return E_OUTOFMEMORY;
  copy->iface.lpVtbl = self->lpVtbl;
  copy->ref = 1;
  copy->count = obj->count;
  copy->index = obj->index;
  if (obj->count) {
    copy->items = (ISpObjectToken **)sapi_alloc(obj->count * sizeof(ISpObjectToken *));
    if (!copy->items) {
      sapi_free(copy);
      return E_OUTOFMEMORY;
    }
    for (ULONG i = 0; i < obj->count; i++) {
      copy->items[i] = obj->items[i];
      copy->items[i]->lpVtbl->AddRef(copy->items[i]);
    }
  }
  InterlockedIncrement(&g_objects);
  *out = &copy->iface;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE enum_item(IEnumSpObjectTokens *self, ULONG index, ISpObjectToken **out) {
  SpEnumObj *obj = (SpEnumObj *)self;
  if (!out)
    return E_POINTER;
  *out = nullptr;
  if (index >= obj->count)
    return SPERR_NO_MORE_ITEMS;
  obj->items[index]->lpVtbl->AddRef(obj->items[index]);
  *out = obj->items[index];
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE enum_get_count(IEnumSpObjectTokens *self, ULONG *out) {
  if (!out)
    return E_POINTER;
  *out = ((SpEnumObj *)self)->count;
  return S_OK;
}

static const IEnumSpObjectTokensVtbl g_enum_vtbl = {
  enum_query, enum_addref, enum_release, enum_next, enum_skip, enum_reset, enum_clone, enum_item, enum_get_count,
};

/* ------------------------------------------------------------------ ISpObjectTokenCategory */

typedef struct SpCategoryObj {
  ISpObjectTokenCategory iface;
  LONG ref;
  HKEY hkey;
  LPWSTR id;
} SpCategoryObj;

static HRESULT STDMETHODCALLTYPE cat_query(ISpObjectTokenCategory *self, REFIID riid, void **out) {
  if (!out)
    return E_POINTER;
  if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_ISpDataKey) ||
      IsEqualGUID(riid, &IID_ISpObjectTokenCategory)) {
    *out = self;
    self->lpVtbl->AddRef(self);
    return S_OK;
  }
  *out = nullptr;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE cat_addref(ISpObjectTokenCategory *self) {
  return (ULONG)InterlockedIncrement(&((SpCategoryObj *)self)->ref);
}

static ULONG STDMETHODCALLTYPE cat_release(ISpObjectTokenCategory *self) {
  SpCategoryObj *obj = (SpCategoryObj *)self;
  LONG r = InterlockedDecrement(&obj->ref);
  if (r == 0) {
    if (obj->hkey)
      RegCloseKey(obj->hkey);
    sapi_free(obj->id);
    sapi_free(obj);
    InterlockedDecrement(&g_objects);
  }
  return (ULONG)r;
}

static HRESULT STDMETHODCALLTYPE cat_set_data(ISpObjectTokenCategory *self, LPCWSTR name, ULONG cb, const BYTE *data) {
  (void)self;
  (void)name;
  (void)cb;
  (void)data;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE cat_get_data(ISpObjectTokenCategory *self, LPCWSTR name, ULONG *cb, BYTE *data) {
  return reg_get_data(((SpCategoryObj *)self)->hkey, name, cb, data);
}

static HRESULT STDMETHODCALLTYPE cat_set_str(ISpObjectTokenCategory *self, LPCWSTR name, LPCWSTR val) {
  (void)self;
  (void)name;
  (void)val;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE cat_get_str(ISpObjectTokenCategory *self, LPCWSTR name, LPWSTR *out) {
  return reg_get_string(((SpCategoryObj *)self)->hkey, name, out);
}

static HRESULT STDMETHODCALLTYPE cat_set_dword(ISpObjectTokenCategory *self, LPCWSTR name, DWORD val) {
  (void)self;
  (void)name;
  (void)val;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE cat_get_dword(ISpObjectTokenCategory *self, LPCWSTR name, DWORD *out) {
  return reg_get_dword(((SpCategoryObj *)self)->hkey, name, out);
}

static HRESULT STDMETHODCALLTYPE cat_open_key(ISpObjectTokenCategory *self, LPCWSTR subkey, ISpDataKey **out) {
  SpCategoryObj *obj = (SpCategoryObj *)self;
  if (!out)
    return E_POINTER;
  *out = nullptr;
  if (!obj->hkey)
    return SPERR_UNINITIALIZED;
  HKEY sub = nullptr;
  LSTATUS st = RegOpenKeyExW(obj->hkey, subkey, 0, KEY_READ, &sub);
  if (st == ERROR_FILE_NOT_FOUND)
    return SPERR_NOT_FOUND;
  if (st != ERROR_SUCCESS)
    return HRESULT_FROM_WIN32(st);
  HRESULT hr = create_data_key(sub, out);
  if (FAILED(hr))
    RegCloseKey(sub);
  return hr;
}

static HRESULT STDMETHODCALLTYPE cat_create_key(ISpObjectTokenCategory *self, LPCWSTR subkey, ISpDataKey **out) {
  (void)self;
  (void)subkey;
  if (out)
    *out = nullptr;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE cat_delete_key(ISpObjectTokenCategory *self, LPCWSTR subkey) {
  (void)self;
  (void)subkey;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE cat_delete_val(ISpObjectTokenCategory *self, LPCWSTR name) {
  (void)self;
  (void)name;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE cat_enum_keys(ISpObjectTokenCategory *self, ULONG index, LPWSTR *out) {
  return reg_enum_keys(((SpCategoryObj *)self)->hkey, index, out);
}

static HRESULT STDMETHODCALLTYPE cat_enum_vals(ISpObjectTokenCategory *self, ULONG index, LPWSTR *out) {
  return reg_enum_values(((SpCategoryObj *)self)->hkey, index, out);
}

static HRESULT STDMETHODCALLTYPE cat_set_id(ISpObjectTokenCategory *self, LPCWSTR cat_id, BOOL create) {
  SpCategoryObj *obj = (SpCategoryObj *)self;
  (void)create;
  if (obj->hkey)
    return SPERR_ALREADY_INITIALIZED;
  HKEY root = nullptr;
  LPCWSTR sub = nullptr;
  if (!parse_reg_root(cat_id, &root, &sub))
    return E_INVALIDARG;
  HKEY hk = nullptr;
  LSTATUS st = RegOpenKeyExW(root, sub, 0, KEY_READ, &hk);
  if (st == ERROR_FILE_NOT_FOUND)
    return SPERR_NOT_FOUND;
  if (st != ERROR_SUCCESS)
    return HRESULT_FROM_WIN32(st);
  obj->hkey = hk;
  obj->id = dup_heap(cat_id);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cat_get_id(ISpObjectTokenCategory *self, LPWSTR *out) {
  SpCategoryObj *obj = (SpCategoryObj *)self;
  if (!out)
    return E_POINTER;
  if (!obj->id)
    return SPERR_UNINITIALIZED;
  *out = dup_cotask(obj->id);
  return *out ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE cat_get_data_key(ISpObjectTokenCategory *self, int loc, ISpDataKey **out) {
  (void)loc;
  return cat_open_key(self, L"", out);
}

static HRESULT STDMETHODCALLTYPE cat_enum_tokens(ISpObjectTokenCategory *self, LPCWSTR req, LPCWSTR opt,
                                                 IEnumSpObjectTokens **out) {
  SpCategoryObj *obj = (SpCategoryObj *)self;
  (void)req;
  (void)opt;
  if (!out)
    return E_POINTER;
  *out = nullptr;
  if (!obj->hkey || !obj->id)
    return SPERR_UNINITIALIZED;

  SpEnumObj *en = (SpEnumObj *)sapi_alloc(sizeof(*en));
  if (!en)
    return E_OUTOFMEMORY;
  en->iface.lpVtbl = &g_enum_vtbl;
  en->ref = 1;
  InterlockedIncrement(&g_objects);

  HKEY tokens_key = nullptr;
  if (RegOpenKeyExW(obj->hkey, L"Tokens", 0, KEY_READ, &tokens_key) == ERROR_SUCCESS) {
    DWORD sub_count = 0;
    RegQueryInfoKeyW(tokens_key, nullptr, nullptr, nullptr, &sub_count, nullptr, nullptr, nullptr, nullptr, nullptr,
                     nullptr, nullptr);
    if (sub_count > 0) {
      en->items = (ISpObjectToken **)sapi_alloc(sub_count * sizeof(ISpObjectToken *));
      if (en->items) {
        SIZE_T cat_len = wlen(obj->id);
        for (DWORD i = 0; i < sub_count; i++) {
          WCHAR name[256];
          DWORD name_len = 256;
          if (RegEnumKeyExW(tokens_key, i, name, &name_len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
            continue;
          HKEY tk = nullptr;
          if (RegOpenKeyExW(tokens_key, name, 0, KEY_READ, &tk) != ERROR_SUCCESS)
            continue;
          SIZE_T full_len = cat_len + 8 + name_len + 1;
          LPWSTR full_id = (LPWSTR)sapi_alloc(full_len * sizeof(WCHAR));
          if (!full_id) {
            RegCloseKey(tk);
            continue;
          }
          SIZE_T p = 0;
          for (SIZE_T k = 0; k < cat_len; k++)
            full_id[p++] = obj->id[k];
          static const WCHAR mid[] = L"\\Tokens\\";
          for (SIZE_T k = 0; k < 8; k++)
            full_id[p++] = mid[k];
          for (DWORD k = 0; k < name_len; k++)
            full_id[p++] = name[k];
          full_id[p] = 0;
          ISpObjectToken *tok = nullptr;
          if (SUCCEEDED(create_token(obj->id, full_id, tk, &tok)))
            en->items[en->count++] = tok;
          else
            RegCloseKey(tk);
          sapi_free(full_id);
        }
      }
    }
    RegCloseKey(tokens_key);
  }
  *out = &en->iface;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cat_set_default(ISpObjectTokenCategory *self, LPCWSTR token_id) {
  (void)self;
  (void)token_id;
  return E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE cat_get_default(ISpObjectTokenCategory *self, LPWSTR *out) {
  SpCategoryObj *obj = (SpCategoryObj *)self;
  if (!out)
    return E_POINTER;
  *out = nullptr;
  if (!obj->hkey)
    return SPERR_UNINITIALIZED;
  HRESULT hr = reg_get_string(obj->hkey, L"DefaultTokenId", out);
  if (SUCCEEDED(hr))
    return S_OK;
  IEnumSpObjectTokens *en = nullptr;
  hr = cat_enum_tokens(self, nullptr, nullptr, &en);
  if (FAILED(hr))
    return hr;
  ISpObjectToken *first = nullptr;
  hr = en->lpVtbl->Item(en, 0, &first);
  en->lpVtbl->Release(en);
  if (FAILED(hr))
    return SPERR_NOT_FOUND;
  hr = first->lpVtbl->GetId(first, out);
  first->lpVtbl->Release(first);
  return hr;
}

static const ISpObjectTokenCategoryVtbl g_cat_vtbl = {
  cat_query,      cat_addref,      cat_release,      cat_set_data,    cat_get_data,
  cat_set_str,    cat_get_str,     cat_set_dword,    cat_get_dword,   cat_open_key,
  cat_create_key, cat_delete_key,  cat_delete_val,   cat_enum_keys,   cat_enum_vals,
  cat_set_id,     cat_get_id,      cat_get_data_key, cat_enum_tokens, cat_set_default,
  cat_get_default,
};

static HRESULT create_category(REFIID riid, void **out) {
  SpCategoryObj *obj = (SpCategoryObj *)sapi_alloc(sizeof(*obj));
  if (!obj)
    return E_OUTOFMEMORY;
  obj->iface.lpVtbl = &g_cat_vtbl;
  obj->ref = 1;
  InterlockedIncrement(&g_objects);
  HRESULT hr = cat_query(&obj->iface, riid, out);
  cat_release(&obj->iface);
  return hr;
}

/* ------------------------------------------------------------------ ISpVoice */

typedef struct SpVoiceObj {
  ISpVoice iface;
  LONG ref;
  ISpObjectToken *voice;
  LONG rate;
  USHORT volume;
  int priority;
  int boundary;
  ULONG sync_timeout;
} SpVoiceObj;

static HRESULT STDMETHODCALLTYPE voice_query(ISpVoice *self, REFIID riid, void **out) {
  if (!out)
    return E_POINTER;
  if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_ISpNotifySource) ||
      IsEqualGUID(riid, &IID_ISpEventSource) || IsEqualGUID(riid, &IID_ISpVoice)) {
    *out = self;
    self->lpVtbl->AddRef(self);
    return S_OK;
  }
  *out = nullptr;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE voice_addref(ISpVoice *self) {
  return (ULONG)InterlockedIncrement(&((SpVoiceObj *)self)->ref);
}

static ULONG STDMETHODCALLTYPE voice_release(ISpVoice *self) {
  SpVoiceObj *obj = (SpVoiceObj *)self;
  LONG r = InterlockedDecrement(&obj->ref);
  if (r == 0) {
    if (obj->voice)
      obj->voice->lpVtbl->Release(obj->voice);
    sapi_free(obj);
    InterlockedDecrement(&g_objects);
  }
  return (ULONG)r;
}

static HRESULT STDMETHODCALLTYPE voice_set_notify_sink(ISpVoice *s, void *p) {
  (void)s;
  (void)p;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_set_notify_wnd(ISpVoice *s, HWND h, UINT m, WPARAM w, LPARAM l) {
  (void)s;
  (void)h;
  (void)m;
  (void)w;
  (void)l;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_set_notify_fn(ISpVoice *s, void *fn, WPARAM w, LPARAM l) {
  (void)s;
  (void)fn;
  (void)w;
  (void)l;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_set_notify_if(ISpVoice *s, void *cb, WPARAM w, LPARAM l) {
  (void)s;
  (void)cb;
  (void)w;
  (void)l;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_set_notify_ev(ISpVoice *s) {
  (void)s;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_wait_notify(ISpVoice *s, DWORD ms) {
  (void)s;
  (void)ms;
  return S_OK;
}
static HANDLE STDMETHODCALLTYPE voice_get_notify_ev(ISpVoice *s) {
  (void)s;
  return nullptr;
}
static HRESULT STDMETHODCALLTYPE voice_set_interest(ISpVoice *s, ULONGLONG e, ULONGLONG q) {
  (void)s;
  (void)e;
  (void)q;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_get_events(ISpVoice *s, ULONG c, void *arr, ULONG *fetched) {
  (void)s;
  (void)c;
  (void)arr;
  if (fetched)
    *fetched = 0;
  return S_FALSE;
}
static HRESULT STDMETHODCALLTYPE voice_get_info(ISpVoice *s, void *info) {
  (void)s;
  (void)info;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_set_output(ISpVoice *s, IUnknown *u, BOOL allow) {
  (void)s;
  (void)u;
  (void)allow;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_get_out_tok(ISpVoice *s, ISpObjectToken **out) {
  (void)s;
  if (out)
    *out = nullptr;
  return SPERR_NOT_FOUND;
}
static HRESULT STDMETHODCALLTYPE voice_get_out_stream(ISpVoice *s, void **out) {
  (void)s;
  if (out)
    *out = nullptr;
  return SPERR_NOT_FOUND;
}
static HRESULT STDMETHODCALLTYPE voice_pause(ISpVoice *s) {
  (void)s;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_resume(ISpVoice *s) {
  (void)s;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_set_voice(ISpVoice *self, ISpObjectToken *tok) {
  SpVoiceObj *obj = (SpVoiceObj *)self;
  if (tok)
    tok->lpVtbl->AddRef(tok);
  if (obj->voice)
    obj->voice->lpVtbl->Release(obj->voice);
  obj->voice = tok;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_get_voice(ISpVoice *self, ISpObjectToken **out) {
  SpVoiceObj *obj = (SpVoiceObj *)self;
  if (!out)
    return E_POINTER;
  *out = nullptr;
  if (!obj->voice)
    return SPERR_NOT_FOUND;
  obj->voice->lpVtbl->AddRef(obj->voice);
  *out = obj->voice;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_speak(ISpVoice *s, LPCWSTR text, DWORD flags, ULONG *stream) {
  (void)s;
  (void)text;
  (void)flags;
  if (stream)
    *stream = 1;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_speak_stream(ISpVoice *s, void *st, DWORD flags, ULONG *stream) {
  (void)s;
  (void)st;
  (void)flags;
  if (stream)
    *stream = 1;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_get_status(ISpVoice *s, void *status, LPWSTR *bookmark) {
  (void)s;
  (void)status;
  if (bookmark)
    *bookmark = nullptr;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_skip(ISpVoice *s, LPCWSTR type, LONG n, ULONG *skipped) {
  (void)s;
  (void)type;
  (void)n;
  if (skipped)
    *skipped = 0;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_set_prio(ISpVoice *self, int p) {
  ((SpVoiceObj *)self)->priority = p;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_get_prio(ISpVoice *self, int *p) {
  if (!p)
    return E_POINTER;
  *p = ((SpVoiceObj *)self)->priority;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_set_bound(ISpVoice *self, int b) {
  ((SpVoiceObj *)self)->boundary = b;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_get_bound(ISpVoice *self, int *b) {
  if (!b)
    return E_POINTER;
  *b = ((SpVoiceObj *)self)->boundary;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_set_rate(ISpVoice *self, LONG r) {
  ((SpVoiceObj *)self)->rate = r;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_get_rate(ISpVoice *self, LONG *r) {
  if (!r)
    return E_POINTER;
  *r = ((SpVoiceObj *)self)->rate;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_set_vol(ISpVoice *self, USHORT v) {
  ((SpVoiceObj *)self)->volume = v;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_get_vol(ISpVoice *self, USHORT *v) {
  if (!v)
    return E_POINTER;
  *v = ((SpVoiceObj *)self)->volume;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_wait_done(ISpVoice *s, ULONG ms) {
  (void)s;
  (void)ms;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_set_timeout(ISpVoice *self, ULONG ms) {
  ((SpVoiceObj *)self)->sync_timeout = ms;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_get_timeout(ISpVoice *self, ULONG *ms) {
  if (!ms)
    return E_POINTER;
  *ms = ((SpVoiceObj *)self)->sync_timeout;
  return S_OK;
}
static HANDLE STDMETHODCALLTYPE voice_complete_ev(ISpVoice *s) {
  (void)s;
  return nullptr;
}
static HRESULT STDMETHODCALLTYPE voice_is_ui_sup(ISpVoice *s, LPCWSTR t, void *e, ULONG cb, BOOL *sup) {
  (void)s;
  (void)t;
  (void)e;
  (void)cb;
  if (sup)
    *sup = FALSE;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE voice_display_ui(ISpVoice *s, HWND h, LPCWSTR ti, LPCWSTR ty, void *e, ULONG cb) {
  (void)s;
  (void)h;
  (void)ti;
  (void)ty;
  (void)e;
  (void)cb;
  return E_NOTIMPL;
}

static const ISpVoiceVtbl g_voice_vtbl = {
  voice_query,       voice_addref,       voice_release,     voice_set_notify_sink, voice_set_notify_wnd,
  voice_set_notify_fn, voice_set_notify_if, voice_set_notify_ev, voice_wait_notify, voice_get_notify_ev,
  voice_set_interest, voice_get_events,  voice_get_info,    voice_set_output,      voice_get_out_tok,
  voice_get_out_stream, voice_pause,     voice_resume,      voice_set_voice,       voice_get_voice,
  voice_speak,       voice_speak_stream, voice_get_status,  voice_skip,            voice_set_prio,
  voice_get_prio,    voice_set_bound,    voice_get_bound,   voice_set_rate,        voice_get_rate,
  voice_set_vol,     voice_get_vol,      voice_wait_done,   voice_set_timeout,     voice_get_timeout,
  voice_complete_ev, voice_is_ui_sup,    voice_display_ui,
};

static HRESULT create_voice(REFIID riid, void **out) {
  SpVoiceObj *obj = (SpVoiceObj *)sapi_alloc(sizeof(*obj));
  if (!obj)
    return E_OUTOFMEMORY;
  obj->iface.lpVtbl = &g_voice_vtbl;
  obj->ref = 1;
  obj->volume = 100;
  obj->sync_timeout = 10000;
  InterlockedIncrement(&g_objects);
  HRESULT hr = voice_query(&obj->iface, riid, out);
  voice_release(&obj->iface);
  return hr;
}

/* ------------------------------------------------------------------ class factory */

typedef HRESULT (*SapiCreateFn)(REFIID riid, void **out);

typedef struct SapiFactory {
  IClassFactory iface;
  const CLSID *clsid;
  SapiCreateFn create;
} SapiFactory;

static HRESULT STDMETHODCALLTYPE fac_query(IClassFactory *self, REFIID riid, void **out) {
  if (!out)
    return E_POINTER;
  if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IClassFactory)) {
    *out = self;
    return S_OK;
  }
  *out = nullptr;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE fac_addref(IClassFactory *self) {
  (void)self;
  return 2;
}

static ULONG STDMETHODCALLTYPE fac_release(IClassFactory *self) {
  (void)self;
  return 1;
}

static HRESULT STDMETHODCALLTYPE fac_create(IClassFactory *self, IUnknown *outer, REFIID riid, void **out) {
  SapiFactory *fac = (SapiFactory *)self;
  if (!out)
    return E_POINTER;
  *out = nullptr;
  if (outer)
    return CLASS_E_NOAGGREGATION;
  return fac->create(riid, out);
}

static HRESULT STDMETHODCALLTYPE fac_lock(IClassFactory *self, BOOL lock) {
  (void)self;
  InterlockedExchangeAdd(&g_locks, lock ? 1 : -1);
  return S_OK;
}

static const IClassFactoryVtbl g_fac_vtbl = {
  fac_query, fac_addref, fac_release, fac_create, fac_lock,
};

static SapiFactory g_factories[] = {
  {{&g_fac_vtbl}, &CLSID_SpObjectTokenCategory, create_category},
  {{&g_fac_vtbl}, &CLSID_SpVoice, create_voice},
};

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void *reserved) {
  (void)reserved;
  if (reason == DLL_PROCESS_ATTACH)
    DisableThreadLibraryCalls(instance);
  return TRUE;
}

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void **out) {
  if (!out)
    return E_POINTER;
  *out = nullptr;
  for (UINT i = 0; i < ARRAYSIZE(g_factories); i++)
    if (IsEqualGUID(clsid, g_factories[i].clsid))
      return fac_query(&g_factories[i].iface, riid, out);
  return CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI DllCanUnloadNow(void) {
  return (g_objects || g_locks) ? S_FALSE : S_OK;
}
