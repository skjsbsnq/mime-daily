/*
 * the call the shell makes to start a program from a descriptor of the installer. the descriptor names a feature and
 * a component of a product, which the installer checks, installs or repairs before it answers with the command line.
 */
#include "advapi32_private.h"

#define INSTALLUILEVEL_NOCHANGE 0
#define INSTALLUILEVEL_NONE 2

typedef INT(WINAPI *MSI_SET_INTERNAL_UI)(INT level, HWND *window);
typedef UINT(WINAPI *MSI_DECOMPOSE_DESCRIPTOR)(LPCWSTR descriptor, LPWSTR product, LPWSTR feature, LPWSTR component,
                                               LPDWORD used);
typedef UINT(WINAPI *MSI_PROVIDE_FROM_DESCRIPTOR)(LPCWSTR descriptor, LPWSTR path, LPDWORD size, LPDWORD args);
typedef HANDLE(WINAPI *GET_PROCESS_WINDOW_STATION)(void);
typedef BOOL(WINAPI *GET_USER_OBJECT_INFORMATION)(HANDLE object, int index, PVOID info, DWORD length, LPDWORD needed);

/* a desktop session is the one of the window station WinSta0, anything else has nobody to ask. */
static BOOL interactive_station(DWORD *error)
{
    HMODULE user32 = LoadLibraryW(L"user32.dll");
    GET_PROCESS_WINDOW_STATION get_station =
        user32 ? (GET_PROCESS_WINDOW_STATION)(void *)GetProcAddress(user32, "GetProcessWindowStation") : nullptr;
    GET_USER_OBJECT_INFORMATION get_name =
        user32 ? (GET_USER_OBJECT_INFORMATION)(void *)GetProcAddress(user32, "GetUserObjectInformationW") : nullptr;
    if (!get_station || !get_name) {
        *error = ERROR_OUTOFMEMORY;
        return FALSE;
    }
    WCHAR name[64] = L"";
    HANDLE station = get_station();
    if (station)
        get_name(station, 2, name, sizeof(name), nullptr);
    *error = ERROR_SUCCESS;
    return !wcscmp(name, L"WinSta0");
}

ADVAPI DWORD WINAPI CommandLineFromMsiDescriptor(LPWSTR descriptor, LPWSTR command_line, DWORD *length)
{
    HMODULE msi = LoadLibraryW(L"msi.dll");
    if (!msi)
        return GetLastError();
    MSI_SET_INTERNAL_UI set_ui = (MSI_SET_INTERNAL_UI)(void *)GetProcAddress(msi, "MsiSetInternalUI");
    MSI_DECOMPOSE_DESCRIPTOR decompose =
        (MSI_DECOMPOSE_DESCRIPTOR)(void *)GetProcAddress(msi, "MsiDecomposeDescriptorW");
    MSI_PROVIDE_FROM_DESCRIPTOR provide =
        (MSI_PROVIDE_FROM_DESCRIPTOR)(void *)GetProcAddress(msi, "MsiProvideComponentFromDescriptorW");
    if (!set_ui || !decompose || !provide)
        return ERROR_PROC_NOT_FOUND;
    DWORD error;
    BOOL interactive = interactive_station(&error);
    if (error)
        return error;
    if (!interactive)
        set_ui(INSTALLUILEVEL_NONE, nullptr);
    INT level = set_ui(INSTALLUILEVEL_NOCHANGE, nullptr);
    if (level != INSTALLUILEVEL_NONE) {
        /* the policy of the user for the product sets how much the installer shows. */
        WCHAR product[39];
        error = decompose(descriptor, product, nullptr, nullptr, nullptr);
        if (error)
            return error;
        HKEY key;
        DWORD policy, size = sizeof(policy);
        if (!RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Group Policy\\Appmgmt",
                           0, KEY_READ, &key)) {
            LSTATUS status = RegQueryValueExW(key, product, nullptr, nullptr, (BYTE *)&policy, &size);
            RegCloseKey(key);
            if (!status)
                set_ui((INT)policy, nullptr);
        }
    }
    error = provide(descriptor, command_line, length, nullptr);
    /* a reboot that is under way or due, or an installation that was suspended, is no failure of the command line. */
    if (error == 1641 || error == 3010 || error == 1604)
        error = ERROR_SUCCESS;
    set_ui(level, nullptr);
    return error;
}

typedef struct INSTALLDATA_RAW {
  DWORD Type;
  union {
    struct {
      LPWSTR Name;
      GUID GPOId;
    } AppName;
    GUID COMClass;
    LPWSTR FileExt;
    LPWSTR ProgId;
  } Spec;
} INSTALLDATA_RAW;

ADVAPI DWORD WINAPI InstallApplication(PVOID install_info)
{
  if (!install_info) {
    return ERROR_INVALID_PARAMETER;
  }

  const INSTALLDATA_RAW *info = (const INSTALLDATA_RAW *)install_info;
  if (info->Type < 1 || info->Type > 4) {
    return ERROR_INVALID_PARAMETER;
  }

  HKEY key = nullptr;
  if (RegOpenKeyExW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Group Policy\\Appmgmt",
        0, KEY_READ, &key) == ERROR_SUCCESS) {
    RegCloseKey(key);
  }
  return ERROR_NOT_FOUND;
}

typedef struct APPCATEGORYINFOLIST_RAW {
  DWORD CategoryCount;
  PVOID CategoryInfo;
} APPCATEGORYINFOLIST_RAW;

ADVAPI DWORD WINAPI GetLocalManagedApplicationData(
  LPWSTR product_code, LPWSTR *display_name, LPWSTR *support_url)
{
  if (!product_code || !*product_code || !display_name || !support_url) {
    return ERROR_INVALID_PARAMETER;
  }
  *display_name = nullptr;
  *support_url = nullptr;

  WCHAR path[260];
  static const WCHAR prefix[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Group Policy\\Appmgmt\\";
  SIZE_T plen = wcslen(prefix);
  SIZE_T clen = wcslen(product_code);
  if (plen + clen >= RTL_NUMBER_OF(path)) {
    return ERROR_INVALID_PARAMETER;
  }
  memcpy(path, prefix, plen * sizeof(WCHAR));
  memcpy(path + plen, product_code, (clen + 1) * sizeof(WCHAR));

  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_READ, &key) !=
      ERROR_SUCCESS) {
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &key) !=
        ERROR_SUCCESS) {
      return ERROR_NOT_FOUND;
    }
  }

  WCHAR name_buf[260] = {};
  DWORD nb = sizeof(name_buf);
  if (RegQueryValueExW(
        key, L"DisplayName", nullptr, nullptr, (BYTE *)name_buf, &nb) ==
      ERROR_SUCCESS) {
    SIZE_T sz = (wcslen(name_buf) + 1) * sizeof(WCHAR);
    *display_name = LocalAlloc(LMEM_FIXED, sz);
    if (*display_name) {
      memcpy(*display_name, name_buf, sz);
    }
  }
  WCHAR url_buf[260] = {};
  DWORD ub = sizeof(url_buf);
  if (RegQueryValueExW(
        key, L"SupportUrl", nullptr, nullptr, (BYTE *)url_buf, &ub) ==
      ERROR_SUCCESS) {
    SIZE_T sz = (wcslen(url_buf) + 1) * sizeof(WCHAR);
    *support_url = LocalAlloc(LMEM_FIXED, sz);
    if (*support_url) {
      memcpy(*support_url, url_buf, sz);
    }
  }
  RegCloseKey(key);
  return ERROR_SUCCESS;
}

ADVAPI DWORD WINAPI GetLocalManagedApplications(
  BOOL user_apps, LPDWORD apps_count, PVOID *local_apps)
{
  if (!apps_count || !local_apps) {
    return ERROR_INVALID_PARAMETER;
  }
  *apps_count = 0;
  *local_apps = nullptr;

  HKEY root = user_apps ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
  HKEY key = nullptr;
  if (RegOpenKeyExW(
        root,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Group Policy\\Appmgmt",
        0, KEY_READ, &key) == ERROR_SUCCESS) {
    RegCloseKey(key);
  }
  return ERROR_SUCCESS;
}

ADVAPI DWORD WINAPI GetManagedApplicationCategories(
  DWORD reserved, APPCATEGORYINFOLIST_RAW *categories)
{
  if (reserved || !categories) {
    return ERROR_INVALID_PARAMETER;
  }
  categories->CategoryCount = 0;
  categories->CategoryInfo = nullptr;
  return ERROR_SUCCESS;
}

ADVAPI DWORD WINAPI GetManagedApplications(
  GUID *category, DWORD query_flags, DWORD info_level, LPDWORD apps_count,
  PVOID *apps)
{
  (void)category;
  (void)query_flags;
  if (!apps_count || !apps || info_level != 1) {
    return ERROR_INVALID_PARAMETER;
  }
  *apps_count = 0;
  *apps = nullptr;
  return ERROR_SUCCESS;
}

typedef UINT(WINAPI *MSI_CONFIGURE_PRODUCTW)(
  LPCWSTR product, int install_level, int install_state);

ADVAPI DWORD WINAPI UninstallApplication(LPWSTR product_code, DWORD status)
{
  (void)status;
  if (!product_code || !*product_code) {
    return ERROR_INVALID_PARAMETER;
  }
  HMODULE msi = LoadLibraryW(L"msi.dll");
  if (msi) {
    MSI_CONFIGURE_PRODUCTW cfg = (MSI_CONFIGURE_PRODUCTW)(void *)GetProcAddress(
      msi, "MsiConfigureProductW");
    if (cfg) {
      return (DWORD)cfg(product_code, 0, 2 /* INSTALLSTATE_ABSENT */);
    }
  }
  return ERROR_NOT_FOUND;
}
