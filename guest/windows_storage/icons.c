#include "windows_storage_private.h"
#include "../shell32/stockicons.h"

UINT WINAPI PrivateExtractIconsW(LPCWSTR file, int index, int cx, int cy, HICON *icons, UINT *ids, UINT count, UINT flags);

/* a module of the system named as windows names it, C:\WINDOWS\system32\imageres.dll. */
static void system_path(LPCWSTR name, WCHAR *path, UINT chars)
{
    UINT n = GetSystemDirectoryW(path, chars);
    if (!n || n + 1 + lstrlenW(name) >= chars) {
        lstrcpynW(path, name, chars);
        return;
    }
    path[n] = L'\\';
    lstrcpynW(path + n + 1, name, chars - n - 1);
}

static void find_file(LPCWSTR file, WCHAR *path, UINT chars)
{
    if (!SearchPathW(nullptr, file, nullptr, chars, path, nullptr))
        lstrcpynW(path, file, chars);
}

static HICON extract_one(LPCWSTR path, int index, int cx, int cy)
{
    HICON icon = nullptr;
    UINT id;
    if (PrivateExtractIconsW(path, index, cx, cy, &icon, &id, 1, 0) != 1)
        return nullptr;
    return icon;
}

/*
 * genuine shell32 of windows 11 takes the stock icons and the icons of files from windows.storage. the pictures are
 * microsoft's, by the ids windows gives them, which the loader finds in the .mun files of SystemResources.
 */
HRESULT WINAPI StorageGetStockIconInfo(SHSTOCKICONID id, UINT flags, SHSTOCKICONINFO *info)
{
    if (!info || info->cbSize != sizeof(*info))
        return E_INVALIDARG;
    if ((UINT)id >= RTL_NUMBER_OF(g_stock_icons)) {
        info->iIcon = -1;
        return E_INVALIDARG;
    }
    system_path(g_stock_modules[g_stock_icons[id].Module], info->szPath, RTL_NUMBER_OF(info->szPath));
    info->iIcon = -(int)g_stock_icons[id].Resource;
    info->hIcon = nullptr;
    if (flags & SHGSI_ICON) {
        BOOL small = (flags & SHGSI_SMALLICON) != 0;
        int cx = GetSystemMetrics(small ? SM_CXSMICON : SM_CXICON), cy = GetSystemMetrics(small ? SM_CYSMICON : SM_CYICON);
        info->hIcon = extract_one(info->szPath, info->iIcon, cx, cy);
        if (!info->hIcon)
            return HRESULT_FROM_WIN32(GetLastError() ? GetLastError() : ERROR_RESOURCE_TYPE_NOT_FOUND);
    }
    return S_OK;
}

UINT WINAPI StorageExtractIconExW(LPCWSTR file, int index, HICON *large, HICON *small, UINT count)
{
    WCHAR path[MAX_PATH];
    if (!file)
        return 0;
    find_file(file, path, RTL_NUMBER_OF(path));
    if (index == -1 && !large && !small)
        return PrivateExtractIconsW(path, 0, 0, 0, nullptr, nullptr, 0, 0);
    UINT done = 0;
    if (large)
        for (UINT i = 0; i < count; i++)
            done += (large[i] = extract_one(path, index < 0 ? index : index + (int)i, GetSystemMetrics(SM_CXICON),
                                            GetSystemMetrics(SM_CYICON))) != nullptr;
    if (small)
        for (UINT i = 0; i < count; i++)
            done += (small[i] = extract_one(path, index < 0 ? index : index + (int)i, GetSystemMetrics(SM_CXSMICON),
                                            GetSystemMetrics(SM_CYSMICON))) != nullptr;
    return done;
}

static WCHAR *wide_of(LPCSTR text, WCHAR *out, UINT chars)
{
    if (!text || !MultiByteToWideChar(CP_ACP, 0, text, -1, out, (int)chars))
        return nullptr;
    return out;
}

UINT WINAPI StorageExtractIconExA(LPCSTR file, int index, HICON *large, HICON *small, UINT count)
{
    WCHAR wide[MAX_PATH];
    return StorageExtractIconExW(wide_of(file, wide, MAX_PATH), index, large, small, count);
}

/* an index of -1 asks how many icons the file has, given back as the handle. */
HICON WINAPI StorageExtractIconW(HINSTANCE instance, LPCWSTR file, UINT index)
{
    if ((int)index == -1)
        return (HICON)(ULONG_PTR)StorageExtractIconExW(file, -1, nullptr, nullptr, 0);
    HICON icon = nullptr;
    return StorageExtractIconExW(file, (int)index, &icon, nullptr, 1) ? icon : nullptr;
}

HICON WINAPI StorageExtractIconA(HINSTANCE instance, LPCSTR file, UINT index)
{
    WCHAR wide[MAX_PATH];
    return StorageExtractIconW(instance, wide_of(file, wide, MAX_PATH), index);
}

static volatile LONG g_ws_shil_inited;
static SRWLOCK g_ws_adorner_lock = SRWLOCK_INIT;

DECLSPEC_EXPORT BOOL WINAPI FileIconInitIfNeeded(void)
{
  if (InterlockedCompareExchange(&g_ws_shil_inited, 1, 0) == 0) {
    typedef BOOL(WINAPI *FILE_ICON_INIT)(BOOL);
    HMODULE sh = GetModuleHandleW(L"shell32.dll");
    FILE_ICON_INIT fn =
      sh ? (FILE_ICON_INIT)(void *)GetProcAddress(sh, "FileIconInit") : nullptr;
    if (fn && !fn(FALSE)) {
      InterlockedExchange(&g_ws_shil_inited, 0);
      return FALSE;
    }
  }
  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI _IsSHILInited(void)
{
  return g_ws_shil_inited != 0;
}

DECLSPEC_EXPORT void WINAPI FreeThreadIconCache(void)
{
  DWORD *slot_ptr = Global_WindowsStorage_tlsIconCache();
  if (slot_ptr && *slot_ptr != TLS_OUT_OF_INDEXES) {
    TlsSetValue(*slot_ptr, nullptr);
  }
}

DECLSPEC_EXPORT HRESULT WINAPI GetThreadIconCache(REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  return E_NOINTERFACE;
}

DECLSPEC_EXPORT UINT WINAPI GetSystemImageListBitDepth(void)
{
  HDC dc = GetDC(nullptr);
  UINT depth = dc ? (UINT)GetDeviceCaps(dc, BITSPIXEL) : 32;
  if (dc) {
    ReleaseDC(nullptr, dc);
  }
  return depth ? depth : 32;
}

DECLSPEC_EXPORT int WINAPI Shell_GetStockImageIndex(SHSTOCKICONID siid)
{
  SHSTOCKICONINFO info;
  memset(&info, 0, sizeof(info));
  info.cbSize = sizeof(info);
  if (FAILED(StorageGetStockIconInfo(siid, SHGSI_SYSICONINDEX, &info))) {
    return -1;
  }
  return info.iSysImageIndex >= 0 ? info.iSysImageIndex : (int)siid;
}

DECLSPEC_EXPORT HRESULT WINAPI GetStockIcon(
  SHSTOCKICONID siid, UINT flags, HICON *icon_out)
{
  if (!icon_out) {
    return E_POINTER;
  }
  *icon_out = nullptr;
  SHSTOCKICONINFO info;
  memset(&info, 0, sizeof(info));
  info.cbSize = sizeof(info);
  HRESULT hr = StorageGetStockIconInfo(siid, flags | SHGSI_ICON, &info);
  if (SUCCEEDED(hr)) {
    *icon_out = info.hIcon;
  }
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI GetStockIconIndexAndSystemIL(
  SHSTOCKICONID siid, UINT flags, int *idx, REFIID riid, void **ppv)
{
  if (idx) {
    *idx = Shell_GetStockImageIndex(siid);
  }
  if (ppv) {
    *ppv = nullptr;
    if (riid) {
      return SHGetImageList(0, riid, ppv);
    }
  }
  return S_OK;
}

DECLSPEC_EXPORT BOOL WINAPI IsShell32IconStock(int icon_index)
{
  return icon_index >= 0 && icon_index < (int)RTL_NUMBER_OF(g_stock_icons);
}

DECLSPEC_EXPORT BOOL WINAPI IsIconResourcePath(PCWSTR path, int *index_out)
{
  if (!path || !path[0]) {
    return FALSE;
  }
  PCWSTR comma = wcsrchr(path, L',');
  if (!comma) {
    return FALSE;
  }
  if (index_out) {
    *index_out = StrToIntW(comma + 1);
  }
  return TRUE;
}

DECLSPEC_EXPORT int WINAPI Shell32IconToShell32ExtractIconParameter(int idx)
{
  return idx;
}

DECLSPEC_EXPORT HRESULT WINAPI GetShellIconLocationParts(
  SHSTOCKICONID siid, PWSTR path, UINT cch, int *index)
{
  if (!path || !cch || !index) {
    return E_INVALIDARG;
  }
  SHSTOCKICONINFO info;
  memset(&info, 0, sizeof(info));
  info.cbSize = sizeof(info);
  HRESULT hr = StorageGetStockIconInfo(siid, SHGSI_ICONLOCATION, &info);
  if (FAILED(hr)) {
    return hr;
  }
  lstrcpynW(path, info.szPath, (int)cch);
  *index = info.iIcon;
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI GetShellIconLocationCommaIndex(
  SHSTOCKICONID siid, PWSTR buf, UINT cch)
{
  if (!buf || !cch) {
    return E_INVALIDARG;
  }
  WCHAR path[MAX_PATH];
  int idx = 0;
  HRESULT hr = GetShellIconLocationParts(siid, path, MAX_PATH, &idx);
  if (FAILED(hr)) {
    return hr;
  }
  _snwprintf(buf, cch, L"%ls,%d", path, idx);
  buf[cch - 1] = 0;
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI GetShellIconLocation(
  SHSTOCKICONID siid, PWSTR *out_loc)
{
  if (!out_loc) {
    return E_POINTER;
  }
  *out_loc = nullptr;
  WCHAR buf[MAX_PATH + 16];
  HRESULT hr = GetShellIconLocationCommaIndex(siid, buf, RTL_NUMBER_OF(buf));
  if (FAILED(hr)) {
    return hr;
  }
  SIZE_T bytes = (wcslen(buf) + 1) * sizeof(WCHAR);
  *out_loc = CoTaskMemAlloc(bytes);
  if (!*out_loc) {
    return E_OUTOFMEMORY;
  }
  memcpy(*out_loc, buf, bytes);
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI GetIconLocationFromExt(
  PCWSTR ext, PWSTR buf, UINT cch, int *index)
{
  if (!ext || !buf || !cch || !index) {
    return E_INVALIDARG;
  }
  buf[0] = 0;
  *index = 0;

  WCHAR progid[MAX_PATH] = {0};
  DWORD bytes = sizeof(progid);
  if (RegGetValueW(
        HKEY_CLASSES_ROOT, ext, nullptr, RRF_RT_REG_SZ, nullptr, progid,
        &bytes) == ERROR_SUCCESS &&
      progid[0]) {
    WCHAR key[MAX_PATH + 32];
    _snwprintf(key, RTL_NUMBER_OF(key), L"%ls\\DefaultIcon", progid);
    WCHAR loc[MAX_PATH + 16] = {0};
    bytes = sizeof(loc);
    if (RegGetValueW(
          HKEY_CLASSES_ROOT, key, nullptr, RRF_RT_REG_SZ, nullptr, loc,
          &bytes) == ERROR_SUCCESS &&
        loc[0]) {
      *index = PathParseIconLocationW(loc);
      lstrcpynW(buf, loc, (int)cch);
      return S_OK;
    }
  }

  return GetShellIconLocationParts(SIID_DOCNOASSOC, buf, cch, index);
}

DECLSPEC_EXPORT int WINAPI SHGetNoAssocIconIndex(void)
{
  return Shell_GetStockImageIndex(SIID_DOCNOASSOC);
}

DECLSPEC_EXPORT HRESULT WINAPI SHGetFileIcon(
  PCWSTR path, DWORD attrs, UINT flags, HICON *icon_out)
{
  if (!icon_out) {
    return E_POINTER;
  }
  *icon_out = nullptr;
  if (!path) {
    return E_INVALIDARG;
  }
  SHFILEINFOW sfi;
  memset(&sfi, 0, sizeof(sfi));
  if (!SHGetFileInfoW(path, attrs, &sfi, sizeof(sfi), flags | SHGFI_ICON)) {
    return E_FAIL;
  }
  *icon_out = sfi.hIcon;
  return sfi.hIcon ? S_OK : E_FAIL;
}

DECLSPEC_EXPORT HRESULT WINAPI SHMapIDListToSystemImageListIndex(
  IShellFolder *psf, PCUITEMID_CHILD pidl, int *normal_idx, int *open_idx)
{
  typedef int(WINAPI *MAP_FN)(IShellFolder *, PCUITEMID_CHILD, int *);
  HMODULE sh = GetModuleHandleW(L"shell32.dll");
  MAP_FN fn =
    sh ? (MAP_FN)(void *)GetProcAddress(sh, "SHMapPIDLToSystemImageListIndex")
       : nullptr;
  int sel = 0;
  int idx = fn ? fn(psf, pidl, open_idx ? &sel : nullptr) : 0;
  if (normal_idx) {
    *normal_idx = idx;
  }
  if (open_idx) {
    *open_idx = sel;
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SHMapIDListToSystemImageListIndexAsync(
  IUnknown *task_sched, IShellFolder *psf, PCUITEMID_CHILD pidl,
  void *callback, void *ctx, int *normal_idx, int *open_idx, DWORD *cookie)
{
  if (cookie) {
    *cookie = 0;
  }
  return SHMapIDListToSystemImageListIndex(psf, pidl, normal_idx, open_idx);
}

DECLSPEC_EXPORT HRESULT WINAPI SHMapIDListToSystemImageListIndexAsync2(
  IShellFolder *psf, PCUITEMID_CHILD pidl, int *normal_idx)
{
  return SHMapIDListToSystemImageListIndex(psf, pidl, normal_idx, nullptr);
}

DECLSPEC_EXPORT int WINAPI MapIDListToIconILIndex(
  IShellFolder *psf, PCUITEMID_CHILD pidl, UINT flags, int *open_idx)
{
  int idx = 0;
  SHMapIDListToSystemImageListIndex(psf, pidl, &idx, open_idx);
  return idx;
}

DECLSPEC_EXPORT void WINAPI Shell_SysColorChange(void)
{
  SHChangeNotify(0x08000000L, 0, nullptr, nullptr);
}

DECLSPEC_EXPORT DWORD WINAPI QueryNewMaxIcons(void)
{
  DWORD val = 500;
  DWORD sz = sizeof(val);
  RegGetValueW(
    HKEY_LOCAL_MACHINE,
    L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer",
    L"Max Cached Icons", RRF_RT_REG_DWORD, nullptr, &val, &sz);
  return val;
}

DECLSPEC_EXPORT HRESULT WINAPI SHAddIconsToCache(void *info)
{
  FileIconInitIfNeeded();
  return S_OK;
}

DECLSPEC_EXPORT DWORD WINAPI LookupFileClassAdorner(PCWSTR ext)
{
  AcquireSRWLockShared(&g_ws_adorner_lock);
  ReleaseSRWLockShared(&g_ws_adorner_lock);
  return 0;
}

DECLSPEC_EXPORT void WINAPI SetFileClassAdorner(PCWSTR ext, DWORD adorner)
{
  AcquireSRWLockExclusive(&g_ws_adorner_lock);
  ReleaseSRWLockExclusive(&g_ws_adorner_lock);
}

typedef struct _WS_EXT_OVERLAY {
  WCHAR Ext[32];
  int Overlay;
} WS_EXT_OVERLAY;

static WS_EXT_OVERLAY g_ws_ext_overlays[32];
static UINT g_ws_ext_overlay_count;

DECLSPEC_EXPORT int WINAPI LookupFileClassTypeOverlay(PCWSTR ext)
{
  if (!ext || !ext[0]) {
    return -1;
  }
  int found = -1;
  AcquireSRWLockShared(&g_ws_adorner_lock);
  for (UINT i = 0; i < g_ws_ext_overlay_count; i++) {
    if (_wcsicmp(g_ws_ext_overlays[i].Ext, ext) == 0) {
      found = g_ws_ext_overlays[i].Overlay;
      break;
    }
  }
  ReleaseSRWLockShared(&g_ws_adorner_lock);
  return found;
}

DECLSPEC_EXPORT void WINAPI SetFileClassTypeOverlay(PCWSTR ext, int overlay)
{
  if (!ext || !ext[0]) {
    return;
  }
  AcquireSRWLockExclusive(&g_ws_adorner_lock);
  for (UINT i = 0; i < g_ws_ext_overlay_count; i++) {
    if (_wcsicmp(g_ws_ext_overlays[i].Ext, ext) == 0) {
      g_ws_ext_overlays[i].Overlay = overlay;
      ReleaseSRWLockExclusive(&g_ws_adorner_lock);
      return;
    }
  }
  if (g_ws_ext_overlay_count < RTL_NUMBER_OF(g_ws_ext_overlays)) {
    lstrcpynW(g_ws_ext_overlays[g_ws_ext_overlay_count].Ext, ext, 32);
    g_ws_ext_overlays[g_ws_ext_overlay_count].Overlay = overlay;
    g_ws_ext_overlay_count++;
  }
  ReleaseSRWLockExclusive(&g_ws_adorner_lock);
}

DECLSPEC_EXPORT void WINAPI ResetFileClassIcon(PCWSTR ext)
{
  SHChangeNotify(0x08000000L, 0, nullptr, nullptr);
}

DECLSPEC_EXPORT UINT WINAPI GetThumbnailCutoffFromType(PCWSTR ext)
{
  DWORD val = 20;
  if (ext && ext[0]) {
    DWORD sz = sizeof(val);
    RegGetValueW(
      HKEY_CLASSES_ROOT, ext, L"ThumbnailCutoff", RRF_RT_REG_DWORD, nullptr,
      &val, &sz);
  }
  return (UINT)val;
}

DECLSPEC_EXPORT BOOL WINAPI DrawTransparentBackground(HDC dc, const RECT *rc)
{
  if (!dc || !rc) {
    return FALSE;
  }
  return PatBlt(
    dc, rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top,
    PATCOPY);
}

DECLSPEC_EXPORT void *WINAPI ImageList_GetMirrored(void *himl, BOOL create)
{
  return himl;
}

DECLSPEC_EXPORT BOOL WINAPI ImageList_MirroredDraw(
  void *himl, int index, HDC dc, int x, int y, UINT style)
{
  typedef BOOL(WINAPI *IL_DRAW)(void *, int, HDC, int, int, UINT);
  HMODULE cc = LoadLibraryW(L"comctl32.dll");
  IL_DRAW fn = cc ? (IL_DRAW)(void *)GetProcAddress(cc, "ImageList_Draw")
                  : nullptr;
  BOOL ok = fn ? fn(himl, index, dc, x, y, style) : FALSE;
  if (cc) {
    FreeLibrary(cc);
  }
  return ok;
}
