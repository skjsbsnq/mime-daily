#include "shell32_private.h"

WINBASEAPI HRESULT WINAPI AssocGetPerceivedType(LPCWSTR extension, int *type, DWORD *flags, LPWSTR *name);

enum {
    CLASS_NEVER_SHOWS = 1,
    CLASS_ALWAYS_SHOWS = 2,
};

static BOOL has_value(HKEY key, LPCWSTR value)
{
    return !RegQueryValueExW(key, value, nullptr, nullptr, nullptr, nullptr);
}

/* mime's classes root is the machine's alone, so the classes of the user are asked beside it. */
static BOOL class_flags(LPCWSTR name, DWORD *flags)
{
    WCHAR path[MAX_PATH + 32];
    HKEY keys[2];
    UINT count = 0;
    if (wcslen(name) >= MAX_PATH)
        return FALSE;
    _snwprintf(path, RTL_NUMBER_OF(path), L"Software\\Classes\\%ls", name);
    if (!RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_QUERY_VALUE, &keys[count]))
        count++;
    if (!RegOpenKeyExW(HKEY_CLASSES_ROOT, name, 0, KEY_QUERY_VALUE, &keys[count]))
        count++;
    for (UINT i = 0; i < count; i++) {
        if (has_value(keys[i], L"NeverShowExt"))
            *flags |= CLASS_NEVER_SHOWS;
        if (has_value(keys[i], L"AlwaysShowExt"))
            *flags |= CLASS_ALWAYS_SHOWS;
        RegCloseKey(keys[i]);
    }
    return count != 0;
}

static BOOL read_text(HKEY root, LPCWSTR path, LPCWSTR value, LPWSTR text)
{
    DWORD bytes = MAX_PATH * sizeof(WCHAR);
    return !RegGetValueW(root, path, value, RRF_RT_REG_SZ, nullptr, text, &bytes) && text[0];
}

/* the class an extension names, the choice of the user before the default value of its key. */
static BOOL named_class(LPCWSTR extension, DWORD *flags)
{
    WCHAR path[MAX_PATH + 96], name[MAX_PATH];
    _snwprintf(path, RTL_NUMBER_OF(path),
               L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\%ls\\UserChoice", extension);
    if (read_text(HKEY_CURRENT_USER, path, L"ProgId", name) && class_flags(name, flags))
        return TRUE;
    _snwprintf(path, RTL_NUMBER_OF(path), L"Software\\Classes\\%ls", extension);
    if (!read_text(HKEY_CURRENT_USER, path, nullptr, name) && !read_text(HKEY_CLASSES_ROOT, extension, nullptr, name))
        return FALSE;
    return class_flags(name, flags);
}

/*
 * measured on windows 11. the class the extension names decides alone, and its CurVer is not followed. with no such
 * class the key of the extension and the Unknown class decide, which is how an unknown type shows its extension. the
 * SystemFileAssociations keys of the extension and of its perceived type count in both cases. NeverShowExt wins over
 * AlwaysShowExt, and both win over the setting of the user.
 */
static BOOL shows_extension(LPCWSTR extension)
{
    WCHAR path[MAX_PATH + 32];
    DWORD flags = 0;
    if (wcslen(extension) >= MAX_PATH)
        return TRUE;
    if (!named_class(extension, &flags)) {
        class_flags(extension, &flags);
        class_flags(L"Unknown", &flags);
    }
    _snwprintf(path, RTL_NUMBER_OF(path), L"SystemFileAssociations\\%ls", extension);
    class_flags(path, &flags);
    int type;
    DWORD perceived;
    LPWSTR kind = nullptr;
    if (SUCCEEDED(AssocGetPerceivedType(extension, &type, &perceived, &kind)) && kind && wcslen(kind) < MAX_PATH) {
        _snwprintf(path, RTL_NUMBER_OF(path), L"SystemFileAssociations\\%ls", kind);
        class_flags(path, &flags);
    }
    ShFree(kind);
    if (flags & CLASS_NEVER_SHOWS)
        return FALSE;
    return (flags & CLASS_ALWAYS_SHOWS) || ShShowExtensions();
}

/* cuts the extension off the name of a file when its display name does not show it.
   a name that is all extension keeps it. */
void ShDisplayFileName(LPWSTR name)
{
    LPWSTR dot = wcsrchr(name, L'.');
    if (!dot || dot == name || !dot[1] || wcschr(dot, L' '))
        return;
    if (!shows_extension(dot))
        *dot = 0;
}

typedef struct _SH_ASSOC_ELEMENT {
  DWORD ac;
  HKEY hkClass;
  PCWSTR pszClass;
} SH_ASSOC_ELEMENT;

typedef HRESULT(WINAPI *ASSOC_CREATE_FN)(CLSID, REFIID, void **);

static HRESULT sh_assoc_create_and_init(
  PCWSTR cls_name, HKEY cls_key, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!riid) {
    return E_INVALIDARG;
  }

  static const GUID clsid_query_assoc = {
    0xa07034fd, 0x6caa, 0x4954,
    {0xac, 0x3f, 0x97, 0xa2, 0x72, 0x16, 0xf9, 0x8a}};
  static const GUID iid_iquery_assoc = {
    0xc46ca590, 0x3c3f, 0x11d2,
    {0xbe, 0xe6, 0x00, 0x00, 0xf8, 0x05, 0xca, 0x57}};

  typedef struct _QA_VTBL {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(void *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(void *);
    ULONG(STDMETHODCALLTYPE *Release)(void *);
    HRESULT(STDMETHODCALLTYPE *Init)(void *, DWORD, LPCWSTR, HKEY, HWND);
  } QA_VTBL;
  typedef struct _QA_OBJ {
    const QA_VTBL *lpVtbl;
  } QA_OBJ;

  HMODULE shlwapi = LoadLibraryW(L"shlwapi.dll");
  ASSOC_CREATE_FN fn =
    shlwapi ? (ASSOC_CREATE_FN)(void *)GetProcAddress(shlwapi, "AssocCreate")
            : nullptr;
  if (!fn) {
    if (shlwapi) {
      FreeLibrary(shlwapi);
    }
    return E_FAIL;
  }

  QA_OBJ *qa = nullptr;
  HRESULT hr = fn(clsid_query_assoc, &iid_iquery_assoc, (void **)&qa);
  if (SUCCEEDED(hr) && qa) {
    hr = qa->lpVtbl->Init(qa, 0, cls_name, cls_key, nullptr);
    if (SUCCEEDED(hr)) {
      hr = qa->lpVtbl->QueryInterface(qa, riid, ppv);
    }
    qa->lpVtbl->Release(qa);
  }
  FreeLibrary(shlwapi);
  return hr;
}

SHSTDAPI HRESULT WINAPI AssocCreateForClasses(
  const SH_ASSOC_ELEMENT *classes, ULONG count, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!riid || (count && !classes)) {
    return E_INVALIDARG;
  }

  PCWSTR best_str = nullptr;
  HKEY best_key = nullptr;
  for (ULONG i = 0; i < count; i++) {
    if (classes[i].pszClass && classes[i].pszClass[0]) {
      best_str = classes[i].pszClass;
      break;
    }
    if (classes[i].hkClass && !best_key) {
      best_key = classes[i].hkClass;
    }
  }
  if (!best_str && !best_key) {
    best_str = L"*";
  }

  return sh_assoc_create_and_init(best_str, best_key, riid, ppv);
}

SHSTDAPI HRESULT WINAPI AssocElemCreateForKey(
  const CLSID *clsid, PCWSTR key_name, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!riid) {
    return E_INVALIDARG;
  }
  return sh_assoc_create_and_init(
    (key_name && key_name[0]) ? key_name : L"*", nullptr, riid, ppv);
}

SHSTDAPI HRESULT WINAPI AssocGetDetailsOfPropKey(
  IShellFolder *psf, PCUITEMID_CHILD pidl, const PROPERTYKEY *pkey,
  VARIANT *pv, BOOL *found_key)
{
  if (found_key) {
    *found_key = FALSE;
  }
  if (!psf || !pidl || !pkey || !pv) {
    return E_INVALIDARG;
  }
  VariantInit(pv);

  IShellFolder2 *sf2 = nullptr;
  HRESULT hr = psf->lpVtbl->QueryInterface(
    psf, &IID_IShellFolder2, (void **)&sf2);
  if (FAILED(hr) || !sf2) {
    return hr;
  }

  hr = sf2->lpVtbl->GetDetailsEx(sf2, pidl, pkey, pv);
  sf2->lpVtbl->Release(sf2);
  if (SUCCEEDED(hr) && found_key) {
    *found_key = TRUE;
  }
  return hr;
}

SHSTDAPI HRESULT WINAPI SHAssocEnumHandlersForProtocolByApplication(
  PCWSTR protocol, REFIID riid, void **enum_handlers)
{
  if (!enum_handlers) {
    return E_POINTER;
  }
  *enum_handlers = nullptr;
  if (!protocol || !protocol[0] || !riid) {
    return E_INVALIDARG;
  }

  IEnumAssocHandlers *en = nullptr;
  HRESULT hr = SHAssocEnumHandlers(protocol, 0, &en);
  if (FAILED(hr)) {
    return hr;
  }
  hr = en->lpVtbl->QueryInterface(en, riid, enum_handlers);
  en->lpVtbl->Release(en);
  return hr;
}
