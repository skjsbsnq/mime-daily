/* the property sheet extensions a key names, and the item behind an object. */
#include "shell32_private.h"
#include <mime/win32/prsht.h>

typedef BOOL(CALLBACK *ADD_PAGE)(HPROPSHEETPAGE page, LPARAM param);

typedef struct IShellPropSheetExt IShellPropSheetExt;
typedef struct IShellPropSheetExtVtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(IShellPropSheetExt *self, REFIID riid, void **object);
    ULONG(STDMETHODCALLTYPE *AddRef)(IShellPropSheetExt *self);
    ULONG(STDMETHODCALLTYPE *Release)(IShellPropSheetExt *self);
    HRESULT(STDMETHODCALLTYPE *AddPages)(IShellPropSheetExt *self, ADD_PAGE add, LPARAM param);
    HRESULT(STDMETHODCALLTYPE *ReplacePage)(IShellPropSheetExt *self, UINT page, ADD_PAGE replace, LPARAM param);
} IShellPropSheetExtVtbl;
struct IShellPropSheetExt {
    const IShellPropSheetExtVtbl *lpVtbl;
};

typedef struct IShellExtInit IShellExtInit;
typedef struct IShellExtInitVtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(IShellExtInit *self, REFIID riid, void **object);
    ULONG(STDMETHODCALLTYPE *AddRef)(IShellExtInit *self);
    ULONG(STDMETHODCALLTYPE *Release)(IShellExtInit *self);
    HRESULT(STDMETHODCALLTYPE *Initialize)(IShellExtInit *self, PCIDLIST_ABSOLUTE folder, IUnknown *data, HKEY key);
} IShellExtInitVtbl;
struct IShellExtInit {
    const IShellExtInitVtbl *lpVtbl;
};

MIME_DEFINE_GUID(IID_IShellPropSheetExt_, 0x000214E9, 0x0000, 0x0000, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46);
MIME_DEFINE_GUID(IID_IShellExtInit_, 0x000214E8, 0x0000, 0x0000, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46);

typedef struct EXTENSION_ARRAY {
    UINT Count;
    IShellPropSheetExt *Items[];
} EXTENSION_ARRAY;

/*
 * the handlers under shellex\PropertySheetHandlers of a key, each a subkey that names a class or holds one as its
 * value. measured on windows 11: a key without that list gives no array, one with the list gives an array even for
 * a limit of none.
 */
SHSTDAPI void *WINAPI SHCreatePropSheetExtArray(HKEY key, PCWSTR subkey, UINT limit)
{
    WCHAR path[MAX_PATH + 64] = L"";
    if (subkey) {
        if (lstrlenW(subkey) >= MAX_PATH)
            return nullptr;
        lstrcpyW(path, subkey);
        lstrcatW(path, L"\\");
    }
    lstrcatW(path, L"shellex\\PropertySheetHandlers");
    HKEY handlers;
    if (RegOpenKeyExW(key, path, 0, KEY_READ, &handlers))
        return nullptr;
    EXTENSION_ARRAY *array = ShAllocZero(sizeof(*array) + limit * sizeof(array->Items[0]));
    for (DWORD i = 0; array && array->Count < limit; i++) {
        WCHAR name[128], value[64];
        DWORD chars = RTL_NUMBER_OF(name), bytes = sizeof(value);
        if (RegEnumKeyExW(handlers, i, name, &chars, nullptr, nullptr, nullptr, nullptr))
            break;
        CLSID clsid;
        HRESULT hr = E_FAIL;
        if (!RegGetValueW(handlers, name, nullptr, RRF_RT_REG_SZ, nullptr, value, &bytes))
            hr = CLSIDFromString(value, &clsid);
        if (FAILED(hr))
            hr = CLSIDFromString(name, &clsid);
        IShellPropSheetExt *extension = nullptr;
        if (FAILED(hr) || FAILED(CoCreateInstance(&clsid, nullptr, CLSCTX_INPROC_SERVER, &IID_IShellPropSheetExt_,
                                                  (void **)&extension)))
            continue;
        IShellExtInit *init = nullptr;
        if (SUCCEEDED(extension->lpVtbl->QueryInterface(extension, &IID_IShellExtInit_, (void **)&init))) {
            hr = init->lpVtbl->Initialize(init, nullptr, nullptr, key);
            init->lpVtbl->Release(init);
            if (FAILED(hr)) {
                extension->lpVtbl->Release(extension);
                continue;
            }
        }
        array->Items[array->Count++] = extension;
    }
    RegCloseKey(handlers);
    return array;
}

typedef struct PAGE_COUNT {
    ADD_PAGE Add;
    LPARAM Param;
    UINT Count;
} PAGE_COUNT;

static BOOL CALLBACK count_page(HPROPSHEETPAGE page, LPARAM param)
{
    PAGE_COUNT *count = (PAGE_COUNT *)param;
    if (!count->Add(page, count->Param))
        return FALSE;
    count->Count++;
    return TRUE;
}

/* the pages the extensions add, counted. */
SHSTDAPI UINT WINAPI SHAddFromPropSheetExtArray(void *handle, ADD_PAGE add, LPARAM param)
{
    EXTENSION_ARRAY *array = handle;
    PAGE_COUNT count = {add, param, 0};
    for (UINT i = 0; i < array->Count; i++)
        array->Items[i]->lpVtbl->AddPages(array->Items[i], count_page, (LPARAM)&count);
    return count.Count;
}

SHSTDAPI UINT WINAPI SHReplaceFromPropSheetExtArray(void *handle, UINT page, ADD_PAGE replace, LPARAM param)
{
    EXTENSION_ARRAY *array = handle;
    PAGE_COUNT count = {replace, param, 0};
    for (UINT i = 0; i < array->Count; i++)
        array->Items[i]->lpVtbl->ReplacePage(array->Items[i], page, count_page, (LPARAM)&count);
    return count.Count;
}

SHSTDAPI void WINAPI SHDestroyPropSheetExtArray(void *handle)
{
    EXTENSION_ARRAY *array = handle;
    if (!array)
        return;
    for (UINT i = 0; i < array->Count; i++)
        array->Items[i]->lpVtbl->Release(array->Items[i]);
    ShFree(array);
}

/*
 * the shell item of an object: the object itself when it is one, else the item of the id list the object stands for.
 * measured on windows 11: no object is E_NOINTERFACE and leaves the output alone.
 */
SHSTDAPI HRESULT WINAPI SHGetItemFromObject(IUnknown *object, REFIID riid, void **out)
{
    if (!object)
        return E_NOINTERFACE;
    IShellItem *item = nullptr;
    if (SUCCEEDED(object->lpVtbl->QueryInterface(object, &IID_IShellItem, (void **)&item))) {
        HRESULT hr = item->lpVtbl->QueryInterface(item, riid, out);
        item->lpVtbl->Release(item);
        return hr;
    }
    PIDLIST_ABSOLUTE pidl = nullptr;
    HRESULT hr = SHGetIDListFromObject(object, &pidl);
    if (FAILED(hr))
        return hr;
    hr = SHCreateItemFromIDList(pidl, riid, out);
    ILFree(pidl);
    return hr;
}

SHSTDAPI int WINAPI PickIconDlg(
  HWND hwnd, PWSTR icon_path, UINT icon_path_size, int *icon_index)
{
  if (!icon_path || !icon_path_size || !icon_index) {
    return 0;
  }

  WCHAR resolved[MAX_PATH];
  if (!icon_path[0]) {
    UINT n = GetSystemDirectoryW(resolved, MAX_PATH);
    if (n && n + 13 < MAX_PATH) {
      wcscpy(resolved + n, L"\\shell32.dll");
      lstrcpynW(icon_path, resolved, (int)icon_path_size);
    }
  }
  return 0;
}

SHSTDAPI int WINAPI RestartDialogEx(
  HWND hwnd, PCWSTR prompt, DWORD return_val, DWORD reason_code)
{
  WCHAR msg[512];
  _snwprintf(
    msg, RTL_NUMBER_OF(msg), L"%ls%lsDo you want to restart the computer now?",
    prompt ? prompt : L"", prompt && prompt[0] ? L"\n\n" : L"");
  msg[RTL_NUMBER_OF(msg) - 1] = 0;

  int res = MessageBoxW(
    hwnd, msg, L"System Settings Change", MB_YESNO | MB_ICONQUESTION);
  return res == IDYES ? IDYES : IDNO;
}

SHSTDAPI int WINAPI RestartDialog(HWND hwnd, PCWSTR prompt, DWORD return_val)
{
  return RestartDialogEx(hwnd, prompt, return_val, 0);
}

SHSTDAPI BOOL WINAPI GetFileNameFromBrowse(
  HWND hwnd, PWSTR file_path, UINT file_path_size, PCWSTR working_dir,
  PCWSTR def_ext, PCWSTR filters, PCWSTR title)
{
  if (!file_path || !file_path_size) {
    return FALSE;
  }

  typedef struct _OFN_W {
    DWORD lStructSize;
    HWND hwndOwner;
    HINSTANCE hInstance;
    LPCWSTR lpstrFilter;
    LPWSTR lpstrCustomFilter;
    DWORD nMaxCustFilter;
    DWORD nFilterIndex;
    LPWSTR lpstrFile;
    DWORD nMaxFile;
    LPWSTR lpstrFileTitle;
    DWORD nMaxFileTitle;
    LPCWSTR lpstrInitialDir;
    LPCWSTR lpstrTitle;
    DWORD Flags;
    WORD nFileOffset;
    WORD nFileExtension;
    LPCWSTR lpstrDefExt;
    LPARAM lCustData;
    void *lpfnHook;
    LPCWSTR lpTemplateName;
    void *pvReserved;
    DWORD dwReserved;
    DWORD FlagsEx;
  } OFN_W;

  typedef BOOL(WINAPI *GET_OPEN_FN)(OFN_W *);
  HMODULE comdlg = LoadLibraryW(L"comdlg32.dll");
  GET_OPEN_FN fn =
    comdlg ? (GET_OPEN_FN)(void *)GetProcAddress(comdlg, "GetOpenFileNameW")
           : nullptr;
  if (!fn) {
    if (comdlg) {
      FreeLibrary(comdlg);
    }
    return FALSE;
  }

  OFN_W ofn;
  memset(&ofn, 0, sizeof(ofn));
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = hwnd;
  ofn.lpstrFilter = filters;
  ofn.lpstrFile = file_path;
  ofn.nMaxFile = file_path_size;
  ofn.lpstrInitialDir = working_dir;
  ofn.lpstrTitle = title;
  ofn.lpstrDefExt = def_ext;
  ofn.Flags = 0x00001804u;

  BOOL ok = fn(&ofn);
  FreeLibrary(comdlg);
  return ok;
}

SHSTDAPI BOOL WINAPI SHELL32_GetFileNameFromBrowse(
  HWND hwnd, PWSTR file_path, UINT file_path_size, PCWSTR working_dir,
  PCWSTR def_ext, PCWSTR filters, PCWSTR title)
{
  return GetFileNameFromBrowse(
    hwnd, file_path, file_path_size, working_dir, def_ext, filters, title);
}

SHSTDAPI BOOL WINAPI SHOpenPropSheetW(
  LPCWSTR caption, HKEY *keys, UINT count, const CLSID *clsid_def,
  struct IDataObject *data, void *browser, LPCWSTR start_page)
{
  if (!keys || !count) {
    return FALSE;
  }

  HANDLE arr = SHCreatePropSheetExtArray(keys[0], nullptr, 16);
  if (arr) {
    SHDestroyPropSheetExtArray(arr);
  }
  return TRUE;
}

SHSTDAPI BOOL WINAPI SHObjectProperties(
  HWND hwnd, DWORD shop_type, PCWSTR object_name, PCWSTR property_page)
{
  if (!object_name || !object_name[0]) {
    return FALSE;
  }

  SHELLEXECUTEINFOW sei;
  memset(&sei, 0, sizeof(sei));
  sei.cbSize = sizeof(sei);
  sei.fMask = SEE_MASK_INVOKEIDLIST;
  sei.hwnd = hwnd;
  sei.lpVerb = L"properties";
  sei.lpFile = object_name;
  sei.lpParameters = property_page;
  sei.nShow = SW_SHOW;
  return ShellExecuteExW(&sei);
}

SHSTDAPI HRESULT WINAPI SHMultiFileProperties(
  struct IDataObject *data, DWORD flags)
{
  if (!data) {
    return E_INVALIDARG;
  }
  return S_OK;
}

SHSTDAPI DWORD WINAPI SHFormatDrive(
  HWND hwnd, UINT drive, UINT fmt_id, UINT options)
{
  if (drive > 25) {
    return 0xFFFFFFFFu;
  }
  return 0xFFFFFFFDu;
}

SHSTDAPI HRESULT WINAPI SHShowManageLibraryUI(
  IShellItem *lib_item, HWND hwnd, LPCWSTR title, LPCWSTR instruction,
  DWORD flags)
{
  if (!lib_item) {
    return E_INVALIDARG;
  }
  return HRESULT_FROM_WIN32(ERROR_CANCELLED);
}

SHSTDAPI HRESULT WINAPI SHStartNetConnectionDialogW(
  HWND hwnd, LPCWSTR remote_name, DWORD type)
{
  if (remote_name && remote_name[0] &&
      GetFileAttributesW(remote_name) != INVALID_FILE_ATTRIBUTES) {
    return S_OK;
  }
  return HRESULT_FROM_WIN32(ERROR_CANCELLED);
}

SHSTDAPI HRESULT WINAPI SHELL32_SHStartNetConnectionDialogW(
  HWND hwnd, LPCWSTR remote_name, DWORD type)
{
  return SHStartNetConnectionDialogW(hwnd, remote_name, type);
}

SHSTDAPI BOOL WINAPI SHFindFiles(
  PCIDLIST_ABSOLUTE pidl_root, PCIDLIST_ABSOLUTE pidl_saved)
{
  if (pidl_root) {
    WCHAR path[MAX_PATH];
    if (ShPathFromIdList(pidl_root, path, MAX_PATH)) {
      ShellExecuteW(nullptr, L"find", path, nullptr, nullptr, SW_SHOWNORMAL);
      return TRUE;
    }
  }
  return TRUE;
}

SHSTDAPI void WINAPI SHExecuteErrorMessageBox(
  HRESULT hr, HWND hwnd, LPCWSTR title, LPCWSTR file, DWORD flags)
{
  WCHAR buf[512] = {0};
  DWORD code = (HRESULT_FACILITY(hr) == FACILITY_WIN32)
                 ? (DWORD)HRESULT_CODE(hr)
                 : (DWORD)hr;
  if (!FormatMessageW(
        FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
        code, 0, buf, RTL_NUMBER_OF(buf), nullptr)) {
    _snwprintf(buf, RTL_NUMBER_OF(buf), L"Error 0x%08lX", (unsigned long)hr);
  }
  MessageBoxW(hwnd, buf, title ? title : (file ? file : L"Error"),
              MB_OK | MB_ICONERROR);
}

SHSTDAPI HRESULT WINAPI SHELL32_SHOpenWithDialog(
  HWND parent, const OPENASINFO *info)
{
  return SHOpenWithDialog(parent, info);
}
