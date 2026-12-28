/* shell helpers outside the namespace: directories, icons, recent documents and the admin check. */
#include "shell32_private.h"

typedef BOOL(WINAPI *CHECK_MEMBERSHIP)(HANDLE, PVOID, PBOOL);

/* the token must hold the administrators group, enabled. */
SHSTDAPI BOOL WINAPI IsUserAnAdmin(void)
{
    static const BYTE admins[16] = {1, 2, 0, 0, 0, 0, 0, 5, 32, 0, 0, 0, 0x20, 2, 0, 0};
    HMODULE advapi32 = LoadLibraryW(L"advapi32.dll");
    CHECK_MEMBERSHIP check =
        advapi32 ? (CHECK_MEMBERSHIP)(void *)GetProcAddress(advapi32, "CheckTokenMembership") : nullptr;
    BOOL member = FALSE;
    if (check && !check(nullptr, (PVOID)admins, &member))
        member = FALSE;
    if (advapi32)
        FreeLibrary(advapi32);
    return member;
}

SHSTDAPI int WINAPI SHCreateDirectoryExW(HWND hwnd, LPCWSTR path, const SECURITY_ATTRIBUTES *attributes)
{
    if (!path || !path[0])
        return ERROR_BAD_PATHNAME;
    WCHAR full[MAX_PATH];
    if (path[0] != L'\\' && path[1] != L':')
        return ERROR_BAD_PATHNAME;
    DWORD n = GetFullPathNameW(path, MAX_PATH, full, nullptr);
    if (!n || n >= MAX_PATH)
        return ERROR_FILENAME_EXCED_RANGE;
    if (GetFileAttributesW(full) != INVALID_FILE_ATTRIBUTES)
        return ERROR_ALREADY_EXISTS;
    SIZE_T length = wcslen(full);
    if (length > 3 && full[length - 1] == L'\\')
        full[--length] = 0;
    /* skip the drive, or the UNC server and share, which cannot be created. */
    LPWSTR p = full[0] == L'\\' && full[1] == L'\\' ? wcschr(full + 2, L'\\') : full + 2;
    if (p && full[0] == L'\\' && full[1] == L'\\')
        p = wcschr(p + 1, L'\\');
    for (; p && *p; p++) {
        if (*p != L'\\' || p == full + 2)
            continue;
        *p = 0;
        if (!CreateDirectoryW(full, (SECURITY_ATTRIBUTES *)attributes) && GetLastError() != ERROR_ALREADY_EXISTS) {
            DWORD error = GetLastError();
            *p = L'\\';
            return error;
        }
        *p = L'\\';
    }
    if (!CreateDirectoryW(full, (SECURITY_ATTRIBUTES *)attributes))
        return GetLastError();
    return ERROR_SUCCESS;
}

SHSTDAPI int WINAPI SHCreateDirectoryExA(HWND hwnd, LPCSTR path, const SECURITY_ATTRIBUTES *attributes)
{
    LPWSTR wide = ShWiden(path);
    if (path && !wide)
        return ERROR_NOT_ENOUGH_MEMORY;
    int result = SHCreateDirectoryExW(hwnd, wide, attributes);
    ShFree(wide);
    return result;
}

SHSTDAPI int WINAPI SHCreateDirectory(HWND hwnd, LPCWSTR path)
{
    return SHCreateDirectoryExW(hwnd, path, nullptr);
}

static SRWLOCK g_recent_lock = SRWLOCK_INIT;
static LPWSTR g_recent_docs[32];
static UINT g_recent_count;

SHSTDAPI void WINAPI SHAddToRecentDocs(UINT flags, LPCVOID data)
{
  AcquireSRWLockExclusive(&g_recent_lock);
  if (!data) {
    for (UINT i = 0; i < g_recent_count; i++) {
      ShFree(g_recent_docs[i]);
      g_recent_docs[i] = nullptr;
    }
    g_recent_count = 0;
    ReleaseSRWLockExclusive(&g_recent_lock);
    return;
  }

  LPWSTR entry = nullptr;
  UINT kind = flags & 0xFFFFu;
  if (kind == 3u) {
    entry = ShDuplicate((LPCWSTR)data);
  }
  else if (kind == 2u) {
    entry = ShWiden((LPCSTR)data);
  }
  else if (kind == 1u) {
    WCHAR path[MAX_PATH];
    if (ShPathFromIdList((PCUIDLIST_ABSOLUTE)data, path, MAX_PATH)) {
      entry = ShDuplicate(path);
    }
  }

  if (entry) {
    if (g_recent_count == RTL_NUMBER_OF(g_recent_docs)) {
      ShFree(g_recent_docs[0]);
      memmove(&g_recent_docs[0], &g_recent_docs[1],
              (g_recent_count - 1) * sizeof(LPWSTR));
      g_recent_count--;
    }
    g_recent_docs[g_recent_count++] = entry;
  }
  ReleaseSRWLockExclusive(&g_recent_lock);
}

SHSTDAPI HRESULT WINAPI SHCreateItemInKnownFolder(REFKNOWNFOLDERID folder, DWORD flags, PCWSTR name, REFIID riid,
                                                  void **object)
{
    if (!object)
        return E_INVALIDARG;
    *object = nullptr;
    PWSTR base;
    HRESULT hr = SHGetKnownFolderPath(folder, flags, nullptr, &base);
    if (FAILED(hr))
        return hr;
    WCHAR path[MAX_PATH];
    if (wcslen(base) + (name ? wcslen(name) + 1 : 0) >= MAX_PATH) {
        ShFree(base);
        return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
    }
    if (name && name[0])
        _snwprintf(path, MAX_PATH, L"%ls\\%ls", base, name);
    else
        wcscpy(path, base);
    path[MAX_PATH - 1] = 0;
    ShFree(base);
    return SHCreateItemFromParsingName(path, nullptr, riid, object);
}

/*
 * loads at the system's large icon size. a negative index names a resource id and -1 asks for the icon count. like
 * windows, a file without icon resources gives 1.
 */
SHSTDAPI HICON WINAPI ExtractIconW(HINSTANCE instance, LPCWSTR file, UINT index)
{
    if (!file)
        return nullptr;
    WCHAR path[MAX_PATH];
    if (!ShIconFindFile(file, path))
        return nullptr;
    UINT count = ShIconCount(path);
    if (index == (UINT)-1)
        return (HICON)(UINT_PTR)count;
    if (!count)
        return (HICON)1;
    if ((int)index >= 0 && index >= count)
        return nullptr;
    return ShIconLoad(path, (int)index, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
}

/*
 * the icon in the file, else the one of its type, else windows' generic one: imageres.dll's icon 2, whose path and
 * index replace the ones given.
 */
SHSTDAPI HICON WINAPI ExtractAssociatedIconW(HINSTANCE instance, LPWSTR path, WORD *index)
{
    HICON icon = ExtractIconW(instance, path, *index);
    if (icon && icon != (HICON)1)
        return icon;
    SHFILEINFOW info = {};
    if (SHGetFileInfoW(path, 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON) && info.hIcon)
        return info.hIcon;
    static HMODULE imageres;
    if (!imageres)
        imageres = LoadLibraryExW(L"imageres.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    *index = 2;
    GetModuleFileNameW(imageres, path, 128);
    return LoadIconW(imageres, MAKEINTRESOURCEW(2));
}

SHSTDAPI HICON WINAPI ExtractAssociatedIconA(HINSTANCE instance, LPSTR path, WORD *index)
{
    WCHAR wide[128];
    if (!MultiByteToWideChar(CP_ACP, 0, path, -1, wide, RTL_NUMBER_OF(wide)))
        return nullptr;
    HICON icon = ExtractAssociatedIconW(instance, wide, index);
    WideCharToMultiByte(CP_ACP, 0, wide, -1, path, 128, nullptr, nullptr);
    return icon;
}

/*
 * with no arrays it returns the icon count. a negative index names a resource id and loads one icon. the result
 * counts large and small icons separately, so one icon of both sizes gives 2: a guess from how programs use it.
 */
SHSTDAPI UINT WINAPI ExtractIconExW(LPCWSTR file, int index, HICON *large, HICON *small, UINT count)
{
    if (large)
        for (UINT i = 0; i < count; i++)
            large[i] = nullptr;
    if (small)
        for (UINT i = 0; i < count; i++)
            small[i] = nullptr;
    if (!file)
        return 0;
    WCHAR path[MAX_PATH];
    if (!ShIconFindFile(file, path))
        return 0;
    int lx = GetSystemMetrics(SM_CXICON), ly = GetSystemMetrics(SM_CYICON);
    int sx = GetSystemMetrics(SM_CXSMICON), sy = GetSystemMetrics(SM_CYSMICON);
    UINT groups = ShIconCount(path);
    if (!large && !small)
        return groups;
    UINT made = 0;
    if (index < 0) {
        count = 1;
    } else if ((UINT)index >= groups) {
        count = 0;
    } else if (count > groups - (UINT)index) {
        count = groups - (UINT)index;
    }
    for (UINT i = 0; i < count; i++) {
        int which = index < 0 ? index : index + (int)i;
        HICON big = large ? ShIconLoad(path, which, lx, ly) : nullptr;
        HICON little = small ? ShIconLoad(path, which, sx, sy) : nullptr;
        if (large && big) {
            large[i] = big;
            made++;
        }
        if (small && little) {
            small[i] = little;
            made++;
        }
    }
    return made;
}

SHSTDAPI UINT WINAPI ExtractIconExA(LPCSTR file, int index, HICON *large, HICON *small, UINT count)
{
    LPWSTR wide = ShWiden(file);
    UINT made = wide ? ExtractIconExW(wide, index, large, small, count) : 0;
    ShFree(wide);
    return made;
}

SHSTDAPI HICON WINAPI ExtractIconA(HINSTANCE instance, LPCSTR file, UINT index)
{
    LPWSTR wide = ShWiden(file);
    HICON icon = wide ? ExtractIconW(instance, wide, index) : nullptr;
    ShFree(wide);
    return icon;
}

/* there is no program chooser, so this fails as if the user cancelled. */
SHSTDAPI HRESULT WINAPI SHOpenWithDialog(HWND parent, const OPENASINFO *info)
{
    if (!info || (!info->pcszFile && !info->pcszClass))
        return E_INVALIDARG;
    return HRESULT_FROM_WIN32(ERROR_CANCELLED);
}

typedef struct SH_DLLVERSIONINFO {
  DWORD cbSize;
  DWORD dwMajorVersion;
  DWORD dwMinorVersion;
  DWORD dwBuildNumber;
  DWORD dwPlatformID;
} SH_DLLVERSIONINFO;

typedef struct SH_DLLVERSIONINFO2 {
  SH_DLLVERSIONINFO info1;
  DWORD dwFlags;
  ULONGLONG ullVersion;
} SH_DLLVERSIONINFO2;

SHSTDAPI HRESULT WINAPI DllGetVersion(SH_DLLVERSIONINFO *dvi)
{
  if (!dvi) {
    return E_INVALIDARG;
  }

  if (dvi->cbSize != sizeof(SH_DLLVERSIONINFO) &&
      dvi->cbSize != sizeof(SH_DLLVERSIONINFO2)) {
    return E_INVALIDARG;
  }

  dvi->dwMajorVersion = MIME_NT_MAJOR_VERSION;
  dvi->dwMinorVersion = MIME_NT_MINOR_VERSION;
  dvi->dwBuildNumber = MIME_NT_BUILD_NUMBER;
  dvi->dwPlatformID = 2;

  if (dvi->cbSize == sizeof(SH_DLLVERSIONINFO2)) {
    SH_DLLVERSIONINFO2 *dvi2 = (SH_DLLVERSIONINFO2 *)dvi;
    dvi2->dwFlags = 0;
    dvi2->ullVersion = ((ULONGLONG)MIME_NT_MAJOR_VERSION << 48) |
                       ((ULONGLONG)MIME_NT_MINOR_VERSION << 32) |
                       ((ULONGLONG)MIME_NT_BUILD_NUMBER << 16);
  }

  return S_OK;
}

SHSTDAPI PVOID WINAPI SHAlloc(SIZE_T size)
{
  return CoTaskMemAlloc(size);
}

SHSTDAPI void WINAPI SHFree(PVOID mem)
{
  CoTaskMemFree(mem);
}

static SRWLOCK g_explorer_lock = SRWLOCK_INIT;
static IUnknown *g_instance_explorer;

SHSTDAPI HRESULT WINAPI SHGetInstanceExplorer(IUnknown **explorer)
{
  if (!explorer) {
    return E_INVALIDARG;
  }

  AcquireSRWLockShared(&g_explorer_lock);
  IUnknown *obj = g_instance_explorer;
  if (obj) {
    obj->lpVtbl->AddRef(obj);
  }
  ReleaseSRWLockShared(&g_explorer_lock);

  *explorer = obj;
  return obj ? S_OK : E_FAIL;
}

SHSTDAPI void WINAPI SHSetInstanceExplorer(IUnknown *explorer)
{
  if (explorer) {
    explorer->lpVtbl->AddRef(explorer);
  }

  AcquireSRWLockExclusive(&g_explorer_lock);
  IUnknown *old = g_instance_explorer;
  g_instance_explorer = explorer;
  ReleaseSRWLockExclusive(&g_explorer_lock);

  if (old) {
    old->lpVtbl->Release(old);
  }
}

SHSTDAPI BOOL WINAPI SHTestTokenMembership(HANDLE token, ULONG rid)
{
  BYTE sid[16] = {
    1, 2, 0, 0, 0, 0, 0, 5, 32, 0, 0, 0,
    (BYTE)(rid & 0xFFu), (BYTE)((rid >> 8) & 0xFFu),
    (BYTE)((rid >> 16) & 0xFFu), (BYTE)((rid >> 24) & 0xFFu),
  };
  HMODULE advapi32 = LoadLibraryW(L"advapi32.dll");
  CHECK_MEMBERSHIP check =
    advapi32 ? (CHECK_MEMBERSHIP)(void *)GetProcAddress(
                 advapi32, "CheckTokenMembership")
             : nullptr;
  BOOL member = FALSE;
  if (check && !check(token, sid, &member)) {
    member = FALSE;
  }
  if (advapi32) {
    FreeLibrary(advapi32);
  }
  return member;
}

SHSTDAPI HRESULT WINAPI SHCLSIDFromString(PCWSTR str, CLSID *clsid)
{
  if (!str || !clsid) {
    return E_INVALIDARG;
  }
  return CLSIDFromString(str, clsid);
}

SHSTDAPI HRESULT WINAPI DllGetClassObject(
  REFCLSID clsid, REFIID riid, void **ppv);

SHSTDAPI HRESULT WINAPI SHCoCreateInstance(
  PCWSTR clsid_text, const CLSID *clsid, IUnknown *outer, REFIID riid,
  void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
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

  IClassFactory *cf = nullptr;
  if (SUCCEEDED(DllGetClassObject(clsid, &IID_IClassFactory, (void **)&cf)) &&
      cf) {
    HRESULT hr = cf->lpVtbl->CreateInstance(cf, outer, riid, ppv);
    cf->lpVtbl->Release(cf);
    return hr;
  }

  return CoCreateInstance(
    clsid, outer, CLSCTX_INPROC_SERVER | CLSCTX_LOCAL_SERVER, riid, ppv);
}

SHSTDAPI HRESULT WINAPI SHLoadInProc(REFCLSID rclsid)
{
  if (!rclsid) {
    return E_INVALIDARG;
  }

  IUnknown *unk = nullptr;
  HRESULT hr = CoCreateInstance(
    rclsid, nullptr, CLSCTX_INPROC_SERVER, &IID_IUnknown, (void **)&unk);
  if (SUCCEEDED(hr) && unk) {
    unk->lpVtbl->Release(unk);
  }
  return hr;
}

SHSTDAPI HRESULT WINAPI DllRegisterServer(void)
{
  SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
  return S_OK;
}

SHSTDAPI HRESULT WINAPI DllUnregisterServer(void)
{
  SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
  return S_OK;
}

SHSTDAPI HRESULT WINAPI DllInstall(BOOL install, PCWSTR cmdline)
{
  (void)cmdline;
  return install ? DllRegisterServer() : DllUnregisterServer();
}

SHSTDAPI HRESULT WINAPI DllGetActivationFactory(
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

SHSTDAPI BOOL WINAPI IsProcessAnExplorer(void)
{
  WCHAR exe[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
  if (!n || n >= MAX_PATH) {
    return FALSE;
  }
  LPCWSTR base = wcsrchr(exe, L'\\');
  base = base ? base + 1 : exe;
  return _wcsicmp(base, L"explorer.exe") == 0;
}

SHSTDAPI BOOL WINAPI IsDesktopExplorerProcess(void)
{
  return IsProcessAnExplorer();
}

static LPCWSTR unread_mail_root(void)
{
  return L"Software\\Microsoft\\Windows\\CurrentVersion\\UnreadMail";
}

SHSTDAPI HRESULT WINAPI SHEnumerateUnreadMailAccountsW(
  HKEY user_key, DWORD idx, LPWSTR mail_address, int mail_address_chars)
{
  if (!mail_address || mail_address_chars <= 0) {
    return E_INVALIDARG;
  }

  HKEY root = user_key ? user_key : HKEY_CURRENT_USER;
  HKEY key = nullptr;
  LONG err = RegOpenKeyExW(
    root, unread_mail_root(), 0, KEY_ENUMERATE_SUB_KEYS, &key);
  if (err != ERROR_SUCCESS) {
    return HRESULT_FROM_WIN32((DWORD)err);
  }

  DWORD len = (DWORD)mail_address_chars;
  err = RegEnumKeyExW(
    key, idx, mail_address, &len, nullptr, nullptr, nullptr, nullptr);
  RegCloseKey(key);
  return err == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32((DWORD)err);
}

SHSTDAPI HRESULT WINAPI SHGetUnreadMailCountW(
  HKEY user_key, LPCWSTR mail_address, DWORD *count, FILETIME *file_time,
  LPWSTR app_name, int app_name_chars)
{
  if (!count) {
    return E_INVALIDARG;
  }
  *count = 0;

  HKEY root = user_key ? user_key : HKEY_CURRENT_USER;
  WCHAR path[MAX_PATH];
  if (mail_address && mail_address[0]) {
    _snwprintf(path, MAX_PATH, L"%ls\\%ls", unread_mail_root(), mail_address);
  }
  else {
    lstrcpynW(path, unread_mail_root(), MAX_PATH);
  }
  path[MAX_PATH - 1] = 0;

  HKEY key = nullptr;
  LONG err = RegOpenKeyExW(root, path, 0, KEY_QUERY_VALUE, &key);
  if (err != ERROR_SUCCESS) {
    return HRESULT_FROM_WIN32((DWORD)err);
  }

  DWORD sz = sizeof(*count);
  RegQueryValueExW(key, L"MessageCount", nullptr, nullptr, (BYTE *)count, &sz);
  if (file_time) {
    sz = sizeof(*file_time);
    RegQueryValueExW(
      key, L"TimeStamp", nullptr, nullptr, (BYTE *)file_time, &sz);
  }
  if (app_name && app_name_chars > 0) {
    sz = (DWORD)app_name_chars * sizeof(WCHAR);
    if (RegQueryValueExW(
          key, L"Application", nullptr, nullptr, (BYTE *)app_name, &sz) !=
        ERROR_SUCCESS) {
      app_name[0] = 0;
    }
  }
  RegCloseKey(key);
  return S_OK;
}

SHSTDAPI HRESULT WINAPI SHSetUnreadMailCountW(
  LPCWSTR mail_address, DWORD count, LPCWSTR app_name)
{
  if (!mail_address || !mail_address[0] || !app_name) {
    return E_INVALIDARG;
  }

  WCHAR path[MAX_PATH];
  _snwprintf(path, MAX_PATH, L"%ls\\%ls", unread_mail_root(), mail_address);
  path[MAX_PATH - 1] = 0;

  HKEY key = nullptr;
  LONG err = RegCreateKeyExW(
    HKEY_CURRENT_USER, path, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
    nullptr);
  if (err != ERROR_SUCCESS) {
    return HRESULT_FROM_WIN32((DWORD)err);
  }

  FILETIME now;
  GetSystemTimeAsFileTime(&now);
  RegSetValueExW(
    key, L"MessageCount", 0, REG_DWORD, (const BYTE *)&count, sizeof(count));
  RegSetValueExW(
    key, L"TimeStamp", 0, REG_BINARY, (const BYTE *)&now, sizeof(now));
  RegSetValueExW(
    key, L"Application", 0, REG_SZ, (const BYTE *)app_name,
    (DWORD)((wcslen(app_name) + 1) * sizeof(WCHAR)));
  RegCloseKey(key);
  return S_OK;
}

SHSTDAPI BOOL WINAPI RegenerateUserEnvironment(void **env_out, BOOL set_current)
{
  if (env_out) {
    *env_out = nullptr;
  }

  HKEY key = nullptr;
  if (RegOpenKeyExW(
        HKEY_CURRENT_USER, L"Environment", 0, KEY_QUERY_VALUE, &key) ==
      ERROR_SUCCESS) {
    WCHAR name[256];
    WCHAR val[1024];
    DWORD idx = 0;
    for (;;) {
      DWORD name_len = RTL_NUMBER_OF(name);
      DWORD val_bytes = sizeof(val);
      DWORD type = 0;
      if (RegEnumValueW(
            key, idx++, name, &name_len, nullptr, &type, (BYTE *)val,
            &val_bytes) != ERROR_SUCCESS) {
        break;
      }
      if (set_current && (type == REG_SZ || type == REG_EXPAND_SZ)) {
        if (type == REG_EXPAND_SZ) {
          WCHAR exp[1024];
          if (ExpandEnvironmentStringsW(val, exp, RTL_NUMBER_OF(exp))) {
            SetEnvironmentVariableW(name, exp);
            continue;
          }
        }
        SetEnvironmentVariableW(name, val);
      }
    }
    RegCloseKey(key);
  }
  return TRUE;
}

SHSTDAPI BOOL WINAPI SHELL32_RegenerateUserEnvironment(
  void **env_out, BOOL set_current)
{
  return RegenerateUserEnvironment(env_out, set_current);
}

SHSTDAPI BOOL WINAPI InitNetworkAddressControl(void)
{
  WNDCLASSW wc;
  if (GetClassInfoW(g_shell32, L"msctls_netaddress", &wc)) {
    return TRUE;
  }
  if (!GetClassInfoW(nullptr, L"Edit", &wc)) {
    return FALSE;
  }
  wc.lpszClassName = L"msctls_netaddress";
  wc.hInstance = g_shell32;
  return RegisterClassW(&wc) != 0 ||
         GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

SHSTDAPI HRESULT WINAPI SHLimitInputEdit(HWND hwnd_edit, IShellFolder *psf)
{
  if (!hwnd_edit || !psf) {
    return E_INVALIDARG;
  }
  SendMessageW(hwnd_edit, EM_SETLIMITTEXT, MAX_PATH - 1, 0);
  return S_OK;
}

SHSTDAPI HRESULT WINAPI SHCreateQueryCancelAutoPlayMoniker(IMoniker **ppmk)
{
  if (!ppmk) {
    return E_POINTER;
  }
  *ppmk = nullptr;

  typedef HRESULT(WINAPI *CREATE_CLASS_MONIKER)(REFCLSID, IMoniker **);
  HMODULE ole = LoadLibraryW(L"ole32.dll");
  CREATE_CLASS_MONIKER fn =
    ole ? (CREATE_CLASS_MONIKER)(void *)GetProcAddress(
            ole, "CreateClassMoniker")
        : nullptr;
  if (!fn) {
    if (ole) {
      FreeLibrary(ole);
    }
    return E_NOTIMPL;
  }

  static const GUID clsid_qcap = {
    0x331f1768, 0x05a9, 0x4ddd,
    {0xb8, 0x6e, 0xda, 0x34, 0xdd, 0xc9, 0x10, 0xef}};
  HRESULT hr = fn(&clsid_qcap, ppmk);
  FreeLibrary(ole);
  return hr;
}

SHSTDAPI HRESULT WINAPI SHEnableServiceObject(REFCLSID clsid, BOOL enable)
{
  if (!clsid) {
    return E_INVALIDARG;
  }
  return S_OK;
}

SHSTDAPI LRESULT WINAPI ShellHookProc(int code, WPARAM wparam, LPARAM lparam)
{
  return CallNextHookEx(nullptr, code, wparam, lparam);
}

SHSTDAPI void WINAPI WaitForExplorerRestartW(
  HWND hwnd, HINSTANCE inst, LPCWSTR cmdline, int show_cmd)
{
  Sleep(50);
}

typedef struct _PIF_HANDLE {
  WCHAR Path[MAX_PATH];
  BYTE Data[512];
} PIF_HANDLE;

SHSTDAPI HANDLE WINAPI PifMgr_OpenProperties(
  PCWSTR app_path, PCWSTR pif_path, UINT inf_opts, UINT flags)
{
  if (!app_path || !app_path[0]) {
    return nullptr;
  }

  PIF_HANDLE *h = ShAllocZero(sizeof(*h));
  if (!h) {
    return nullptr;
  }
  lstrcpynW(h->Path, (pif_path && pif_path[0]) ? pif_path : app_path, MAX_PATH);
  return (HANDLE)h;
}

SHSTDAPI int WINAPI PifMgr_GetProperties(
  HANDLE props, PCSTR group, void *out, int out_size, UINT flags)
{
  if (!props || !out || out_size <= 0) {
    return 0;
  }
  PIF_HANDLE *h = (PIF_HANDLE *)props;
  int copy = out_size < (int)sizeof(h->Data) ? out_size : (int)sizeof(h->Data);
  memcpy(out, h->Data, (SIZE_T)copy);
  return copy;
}

SHSTDAPI int WINAPI PifMgr_SetProperties(
  HANDLE props, PCSTR group, const void *in, int in_size, UINT flags)
{
  if (!props || !in || in_size <= 0) {
    return 0;
  }
  PIF_HANDLE *h = (PIF_HANDLE *)props;
  int copy = in_size < (int)sizeof(h->Data) ? in_size : (int)sizeof(h->Data);
  memcpy(h->Data, in, (SIZE_T)copy);
  return copy;
}

SHSTDAPI HANDLE WINAPI PifMgr_CloseProperties(HANDLE props, UINT flags)
{
  ShFree(props);
  return nullptr;
}

SHSTDAPI HANDLE WINAPI SHELL32_PifMgr_OpenProperties(
  PCWSTR app_path, PCWSTR pif_path, UINT inf_opts, UINT flags)
{
  return PifMgr_OpenProperties(app_path, pif_path, inf_opts, flags);
}

SHSTDAPI int WINAPI SHELL32_PifMgr_GetProperties(
  HANDLE props, PCSTR group, void *out, int out_size, UINT flags)
{
  return PifMgr_GetProperties(props, group, out, out_size, flags);
}

SHSTDAPI int WINAPI SHELL32_PifMgr_SetProperties(
  HANDLE props, PCSTR group, const void *in, int in_size, UINT flags)
{
  return PifMgr_SetProperties(props, group, in, in_size, flags);
}

SHSTDAPI HANDLE WINAPI SHELL32_PifMgr_CloseProperties(HANDLE props, UINT flags)
{
  return PifMgr_CloseProperties(props, flags);
}

SHSTDAPI HRESULT WINAPI SHCreateCategoryEnum(
  const GUID *guids, UINT count, DWORD flags, const CLSID *def_cat,
  IUnknown *site, DWORD reserved1, DWORD reserved2, DWORD reserved3,
  DWORD reserved4, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  return E_NOINTERFACE;
}

SHSTDAPI HRESULT WINAPI SHELL32_SHCreateLocalServer(
  REFCLSID clsid, DWORD flags, REFIID riid, void **ppv)
{
  return SHCoCreateInstance(nullptr, clsid, nullptr, riid, ppv);
}

SHSTDAPI int WINAPI SHELL32_GetDPIAdjustedLogicalSize(
  HWND hwnd, int logical_size, int flags)
{
  HDC dc = GetDC(hwnd);
  int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
  if (dc) {
    ReleaseDC(hwnd, dc);
  }
  if (dpi <= 0) {
    dpi = 96;
  }
  return MulDiv(logical_size, dpi, 96);
}

SHSTDAPI HRESULT WINAPI SHELL32_NormalizeRating(UINT rating, UINT *normalized)
{
  if (!normalized) {
    return E_INVALIDARG;
  }
  if (rating == 0) {
    *normalized = 0;
  }
  else if (rating <= 12) {
    *normalized = 1;
  }
  else if (rating <= 37) {
    *normalized = 25;
  }
  else if (rating <= 62) {
    *normalized = 50;
  }
  else if (rating <= 87) {
    *normalized = 75;
  }
  else {
    *normalized = 99;
  }
  return S_OK;
}

SHSTDAPI HRESULT WINAPI SHELL32_GetRatingBucket(UINT rating, UINT *bucket)
{
  if (!bucket) {
    return E_INVALIDARG;
  }
  if (rating == 0) {
    *bucket = 0;
  }
  else if (rating <= 12) {
    *bucket = 1;
  }
  else if (rating <= 37) {
    *bucket = 2;
  }
  else if (rating <= 62) {
    *bucket = 3;
  }
  else if (rating <= 87) {
    *bucket = 4;
  }
  else {
    *bucket = 5;
  }
  return S_OK;
}

SHSTDAPI BOOL WINAPI SHELL32_IsGetKeyboardLayoutPresent(void)
{
  return GetKeyboardLayout(0) != nullptr;
}

SHSTDAPI BOOL WINAPI SHELL32_IsSystemUpgradeInProgress(void)
{
  DWORD val = 0;
  DWORD sz = sizeof(val);
  if (RegGetValueW(
        HKEY_LOCAL_MACHINE, L"SYSTEM\\Setup", L"SystemSetupInProgress",
        RRF_RT_REG_DWORD, nullptr, &val, &sz) == ERROR_SUCCESS) {
    return val != 0;
  }
  return FALSE;
}

SHSTDAPI BOOL WINAPI SHELL32_SHIsVirtualDevice(PCWSTR path)
{
  if (!path || !path[0]) {
    return FALSE;
  }
  return path[0] == L':' && path[1] == L':';
}

typedef struct _SH_LINKINFO {
  DWORD Size;
  WCHAR Path[MAX_PATH];
} SH_LINKINFO;

SHSTDAPI BOOL WINAPI SHELL32_CreateLinkInfoW(
  PCWSTR path, SH_LINKINFO **out_info)
{
  if (!out_info) {
    return FALSE;
  }
  *out_info = nullptr;
  if (!path || !path[0]) {
    return FALSE;
  }

  SH_LINKINFO *info = ShAllocZero(sizeof(*info));
  if (!info) {
    return FALSE;
  }
  info->Size = sizeof(*info);
  lstrcpynW(info->Path, path, MAX_PATH);
  *out_info = info;
  return TRUE;
}

SHSTDAPI void WINAPI SHELL32_DestroyLinkInfo(SH_LINKINFO *info)
{
  ShFree(info);
}

SHSTDAPI BOOL WINAPI SHELL32_IsValidLinkInfo(const SH_LINKINFO *info)
{
  return info && info->Size >= sizeof(*info) &&
         wcsnlen(info->Path, MAX_PATH) < MAX_PATH;
}

SHSTDAPI BOOL WINAPI SHELL32_GetLinkInfoData(
  const SH_LINKINFO *info, DWORD type, const void **data_out)
{
  if (!data_out || !SHELL32_IsValidLinkInfo(info)) {
    return FALSE;
  }
  *data_out = info->Path;
  return TRUE;
}

SHSTDAPI BOOL WINAPI SHELL32_ResolveLinkInfoW(
  const SH_LINKINFO *info, PWSTR resolved, DWORD flags, HWND hwnd,
  DWORD *out_flags, SH_LINKINFO **updated)
{
  if (updated) {
    *updated = nullptr;
  }
  if (out_flags) {
    *out_flags = 0;
  }
  if (!resolved || !SHELL32_IsValidLinkInfo(info)) {
    return FALSE;
  }
  lstrcpynW(resolved, info->Path, MAX_PATH);
  return GetFileAttributesW(resolved) != INVALID_FILE_ATTRIBUTES;
}

static volatile LONG g_new_menu_cache_gen;

SHSTDAPI HRESULT WINAPI StateRepoNewMenuCache_EnsureCacheAsync(void)
{
  if (InterlockedCompareExchange(&g_new_menu_cache_gen, 1, 0) == 0) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(
          HKEY_CLASSES_ROOT, L".txt\\ShellNew", 0, KEY_QUERY_VALUE, &key) ==
        ERROR_SUCCESS) {
      RegCloseKey(key);
    }
  }
  return S_OK;
}

SHSTDAPI HRESULT WINAPI StateRepoNewMenuCache_RebuildCacheAsync(void)
{
  InterlockedIncrement(&g_new_menu_cache_gen);
  SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
  return S_OK;
}

SHSTDAPI HRESULT WINAPI UsersLibrariesFolderUI_CreateInstance(
  IUnknown *outer, PCIDLIST_ABSOLUTE pidl, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!riid) {
    return E_INVALIDARG;
  }
  IShellFolder *desktop = nullptr;
  HRESULT hr = SHGetDesktopFolder(&desktop);
  if (FAILED(hr)) {
    return hr;
  }
  hr = desktop->lpVtbl->QueryInterface(desktop, riid, ppv);
  desktop->lpVtbl->Release(desktop);
  return hr;
}
