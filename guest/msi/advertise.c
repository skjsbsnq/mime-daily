/* advertising a product: MsiAdvertiseProduct and the installation with ACTION=ADVERTISE that it runs. */
#include "msi_private.h"

/* the text of an installation that advertises, for the package and the options the caller gave. */
static UINT advertise_command(DWORD context, PCWSTR transforms, LANGID language, DWORD options, PWSTR *out)
{
    SIZE_T capacity = (transforms ? wcslen(transforms) : 0) + 128;
    PWSTR command = MimeMsiAllocate(capacity * sizeof(WCHAR));
    if (!command)
        return ERROR_NOT_ENOUGH_MEMORY;
    SIZE_T at = (SIZE_T)_snwprintf(command, capacity, L"ACTION=ADVERTISE ALLUSERS=%s", context == 0 ? L"1" : L"\"\"");
    if (language)
        at += (SIZE_T)_snwprintf(command + at, capacity - at, L" PRODUCTLANGUAGE=%u", language);
    if (options & 1)
        at += (SIZE_T)_snwprintf(command + at, capacity - at, L" MSINEWINSTANCE=1");
    if (transforms && *transforms)
        _snwprintf(command + at, capacity - at, L" TRANSFORMS=\"%s\"", transforms);
    *out = command;
    return ERROR_SUCCESS;
}

/* the script argument is a path, or a small number that says who the product is advertised to. */
UINT WINAPI MsiAdvertiseProductExW(LPCWSTR package, LPCWSTR script, LPCWSTR transforms, LANGID language, DWORD platform,
                                   DWORD options)
{
    if (!package || wcslen(package) > MAX_PATH || ((UINT_PTR)script > 1 && wcslen(script) > MAX_PATH) ||
        (platform & ~0xfu) || (options & ~1u) || ((options & 1) && (!transforms || !*transforms)))
        return ERROR_INVALID_PARAMETER;
    if ((UINT_PTR)script > 1)
        return MimeMsiAdvertiseScriptFile(package, script, transforms, language, platform, options);
    if (platform & 7)
        return ERROR_INVALID_PARAMETER;
    PWSTR command;
    UINT error = advertise_command((DWORD)(UINT_PTR)script, transforms, language, options, &command);
    if (!error) {
        error = MsiInstallProductW(package, command);
        MimeMsiFree(command);
    }
    return error;
}

UINT WINAPI MsiAdvertiseProductW(LPCWSTR package, LPCWSTR script, LPCWSTR transforms, LANGID language)
{
    return MsiAdvertiseProductExW(package, script, transforms, language, 0, 0);
}

UINT MimeMsiAdvertiseScriptFile(
  PCWSTR package,
  PCWSTR script,
  PCWSTR transforms,
  LANGID language,
  DWORD platform,
  DWORD options
)
{
  MSIHANDLE db = 0;
  UINT error = MsiOpenDatabaseW(package, MSIDBOPEN_READONLY, &db);
  if (error) {
    return error;
  }

  if (transforms && *transforms) {
    error = MimeMsiApplyTransformList(db, transforms, nullptr, FALSE, FALSE);
    if (error) {
      MsiCloseHandle(db);
      return error;
    }
  }

  WCHAR product_code[39] = {};
  WCHAR product_name[256] = {};
  WCHAR version_str[64] = {};
  WCHAR lang_str[32] = {};

  AcquireSRWLockShared(&MimeMsiLock);
  MIME_MSI_DATABASE *raw = (void *)MimeMsiGetHandle(db, MIME_MSI_KIND_DATABASE);
  if (raw) {
    MIME_MSI_TABLE *prop = nullptr;
    if (!MimeMsiLoadTable(raw, L"Property", &prop)) {
      ULONG kcol = MimeMsiColumn(prop, L"Property", TRUE);
      ULONG vcol = MimeMsiColumn(prop, L"Value", TRUE);

      if (kcol != UINT32_MAX && vcol != UINT32_MAX) {
        for (ULONG r = 0; r < prop->Rows; r++) {
          PCWSTR k = MimeMsiText(raw, prop, r, kcol);
          PCWSTR v = MimeMsiText(raw, prop, r, vcol);
          if (!k || !v) {
            continue;
          }

          if (!wcscmp(k, L"ProductCode")) {
            lstrcpynW(product_code, v, RTL_NUMBER_OF(product_code));
          }
          else if (!wcscmp(k, L"ProductName")) {
            lstrcpynW(product_name, v, RTL_NUMBER_OF(product_name));
          }
          else if (!wcscmp(k, L"ProductVersion")) {
            lstrcpynW(version_str, v, RTL_NUMBER_OF(version_str));
          }
          else if (!wcscmp(k, L"ProductLanguage")) {
            lstrcpynW(lang_str, v, RTL_NUMBER_OF(lang_str));
          }
        }
      }
    }
  }

  ReleaseSRWLockShared(&MimeMsiLock);
  MsiCloseHandle(db);

  WCHAR packed[33];
  if (!MimeMsiPackGuid(product_code, packed)) {
    return ERROR_INSTALL_PACKAGE_INVALID;
  }

  LANGID lang_id = language;
  if (!lang_id && lang_str[0]) {
    ULONG val = 0;
    for (PCWSTR p = lang_str; *p >= L'0' && *p <= L'9'; p++) {
      val = val * 10 + (ULONG)(*p - L'0');
    }

    lang_id = (LANGID)val;
  }

  DWORD hi = 0, lo = 0;
  DWORD packed_version = 0;
  if (version_str[0] && MimeMsiParseVersion(version_str, &hi, &lo)) {
    packed_version = ((hi >> 16) & 0xFF) << 24 |
      (hi & 0xFF) << 16 | ((lo >> 16) & 0xFFFF);
  }

  PCWSTR slash = wcsrchr(package, L'\\');
  PCWSTR pkg_name = slash ? slash + 1 : package;

  WCHAR full_pkg[MAX_PATH] = {};
  if (!GetFullPathNameW(package, RTL_NUMBER_OF(full_pkg), full_pkg, nullptr)) {
    lstrcpynW(full_pkg, package, RTL_NUMBER_OF(full_pkg));
  }

  PCWSTR xforms = transforms ? transforms : L"";
  struct {
    DWORD Magic;
    DWORD FormatVersion;
    DWORD Version;
    DWORD Platform;
    DWORD Options;
    WORD Language;
    WORD Reserved;
    DWORD Lengths[5];
  } header = {
    0x49534D41u,
    1,
    packed_version,
    platform,
    options,
    lang_id,
    0,
    {
      (DWORD)wcslen(product_code),
      (DWORD)wcslen(product_name),
      (DWORD)wcslen(pkg_name),
      (DWORD)wcslen(full_pkg),
      (DWORD)wcslen(xforms)
    }
  };

  HANDLE file = CreateFileW(
    script,
    GENERIC_WRITE,
    0,
    nullptr,
    CREATE_ALWAYS,
    FILE_ATTRIBUTE_NORMAL,
    nullptr
  );
  if (file == INVALID_HANDLE_VALUE) {
    return GetLastError();
  }

  PCWSTR parts[5] = {product_code, product_name, pkg_name, full_pkg, xforms};
  DWORD written = 0;
  BOOL ok = WriteFile(file, &header, sizeof(header), &written, nullptr) &&
    written == sizeof(header);

  for (ULONG i = 0; ok && i < 5; i++) {
    DWORD bytes = header.Lengths[i] * sizeof(WCHAR);
    if (bytes) {
      ok = WriteFile(file, parts[i], bytes, &written, nullptr) &&
        written == bytes;
    }
  }

  error = ok ? ERROR_SUCCESS : GetLastError();
  CloseHandle(file);
  if (error) {
    DeleteFileW(script);
  }

  return error;
}

typedef struct ADVERTISE_SCRIPT {
  DWORD Version;
  DWORD Platform;
  DWORD Options;
  LANGID Language;
  WCHAR ProductCode[39];
  PWSTR ProductName;
  PWSTR PackageName;
  PWSTR PackagePath;
  PWSTR Transforms;
} ADVERTISE_SCRIPT;

static void free_script(ADVERTISE_SCRIPT *info)
{
  MimeMsiFree(info->ProductName);
  MimeMsiFree(info->PackageName);
  MimeMsiFree(info->PackagePath);
  MimeMsiFree(info->Transforms);
}

static UINT read_script_file(PCWSTR path, ADVERTISE_SCRIPT *info)
{
  memset(info, 0, sizeof(*info));

  HANDLE file = CreateFileW(
    path,
    GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_DELETE,
    nullptr,
    OPEN_EXISTING,
    0,
    nullptr
  );
  if (file == INVALID_HANDLE_VALUE) {
    return GetLastError();
  }

  struct {
    DWORD Magic;
    DWORD FormatVersion;
    DWORD Version;
    DWORD Platform;
    DWORD Options;
    WORD Language;
    WORD Reserved;
    DWORD Lengths[5];
  } header = {};

  DWORD got = 0;
  BOOL ok = ReadFile(file, &header, sizeof(header), &got, nullptr) &&
    got == sizeof(header);
  if (!ok || header.Magic != 0x49534D41u || header.FormatVersion != 1 ||
      header.Lengths[0] != 38) {
    CloseHandle(file);
    return ERROR_INSTALL_PACKAGE_INVALID;
  }

  for (ULONG i = 0; i < 5; i++) {
    if (header.Lengths[i] > 32768) {
      CloseHandle(file);
      return ERROR_INSTALL_PACKAGE_INVALID;
    }
  }

  PWSTR texts[5] = {};
  UINT error = ERROR_SUCCESS;

  for (ULONG i = 0; !error && i < 5; i++) {
    texts[i] = MimeMsiAllocate(((SIZE_T)header.Lengths[i] + 1) * sizeof(WCHAR));
    if (!texts[i]) {
      error = ERROR_NOT_ENOUGH_MEMORY;
      break;
    }

    DWORD bytes = header.Lengths[i] * sizeof(WCHAR);
    if (bytes && (!ReadFile(file, texts[i], bytes, &got, nullptr) ||
                  got != bytes)) {
      error = ERROR_INSTALL_PACKAGE_INVALID;
      break;
    }
  }

  CloseHandle(file);

  WCHAR packed[33];
  if (!error && !MimeMsiPackGuid(texts[0], packed)) {
    error = ERROR_INSTALL_PACKAGE_INVALID;
  }

  if (error) {
    for (ULONG i = 0; i < 5; i++) {
      MimeMsiFree(texts[i]);
    }

    return error;
  }

  info->Version = header.Version;
  info->Platform = header.Platform;
  info->Options = header.Options;
  info->Language = header.Language;
  wcscpy(info->ProductCode, texts[0]);
  MimeMsiFree(texts[0]);
  info->ProductName = texts[1];
  info->PackageName = texts[2];
  info->PackagePath = texts[3];
  info->Transforms = texts[4];
  return ERROR_SUCCESS;
}

static UINT copy_script_text(PCWSTR text, LPWSTR out, LPDWORD size)
{
  if (out) {
    return MimeMsiCopyString(text, out, size);
  }

  if (size) {
    *size = (DWORD)wcslen(text);
  }

  return ERROR_SUCCESS;
}

UINT WINAPI MsiGetProductInfoFromScriptW(
  LPCWSTR script,
  LPWSTR product,
  LANGID *language,
  LPDWORD version,
  LPWSTR name,
  LPDWORD name_size,
  LPWSTR package,
  LPDWORD package_size
)
{
  if (!script || !*script || (name && !name_size) ||
      (package && !package_size)) {
    return ERROR_INVALID_PARAMETER;
  }

  ADVERTISE_SCRIPT info;
  UINT error = read_script_file(script, &info);
  if (error) {
    return error;
  }

  if (product) {
    wcscpy(product, info.ProductCode);
  }

  if (language) {
    *language = info.Language;
  }

  if (version) {
    *version = info.Version;
  }

  UINT e1 = copy_script_text(info.ProductName, name, name_size);
  UINT e2 = copy_script_text(info.PackageName, package, package_size);
  free_script(&info);
  return e1 ? e1 : e2;
}

static UINT apply_advertise_script(
  PCWSTR script,
  DWORD flags,
  HKEY reg_data,
  BOOL remove_items
)
{
  ADVERTISE_SCRIPT info;
  UINT error = read_script_file(script, &info);
  if (error) {
    return error;
  }

  if (remove_items) {
    WCHAR path[96];
    error = MimeMsiCatalogPath(info.ProductCode, path);
    if (!error) {
      HKEY root = (flags & SCRIPTFLAGS_MACHINEASSIGN) ?
        HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
      MIME_MSI_PACKAGE journal = {.TransactionActive = TRUE};
      error = MimeMsiDeleteRegistryTree(&journal, root, path, 0);
      if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
        error = ERROR_SUCCESS;
      }

      UINT cleanup = MimeMsiFinishTransaction(&journal, !error);
      if (cleanup) {
        error = cleanup;
      }
    }

    free_script(&info);
    return error;
  }

  if (reg_data) {
    RegSetValueExW(
      reg_data,
      L"ProductName",
      0,
      REG_SZ,
      (const BYTE *)info.ProductName,
      (DWORD)((wcslen(info.ProductName) + 1) * sizeof(WCHAR))
    );
    RegSetValueExW(
      reg_data,
      L"PackageName",
      0,
      REG_SZ,
      (const BYTE *)info.PackageName,
      (DWORD)((wcslen(info.PackageName) + 1) * sizeof(WCHAR))
    );
  }

  if (info.PackagePath && *info.PackagePath &&
      GetFileAttributesW(info.PackagePath) != INVALID_FILE_ATTRIBUTES) {
    DWORD target = (flags & SCRIPTFLAGS_MACHINEASSIGN) ?
      ADVERTISEFLAGS_MACHINEASSIGN : ADVERTISEFLAGS_USERASSIGN;
    error = MsiAdvertiseProductExW(
      info.PackagePath,
      (LPCWSTR)(UINT_PTR)target,
      info.Transforms && *info.Transforms ? info.Transforms : nullptr,
      info.Language,
      info.Platform,
      info.Options
    );
  }
  else {
    WCHAR path[96];
    error = MimeMsiCatalogPath(info.ProductCode, path);
    if (!error) {
      HKEY root = (flags & SCRIPTFLAGS_MACHINEASSIGN) ?
        HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
      MIME_MSI_PACKAGE journal = {.TransactionActive = TRUE};
      DWORD state = INSTALLSTATE_ADVERTISED;
      error = MimeMsiWriteRegistry(
        &journal,
        root,
        path,
        L"ProductName",
        REG_SZ,
        info.ProductName,
        (DWORD)((wcslen(info.ProductName) + 1) * sizeof(WCHAR))
      );
      if (!error) {
        error = MimeMsiWriteRegistry(
          &journal,
          root,
          path,
          L"PackageName",
          REG_SZ,
          info.PackageName,
          (DWORD)((wcslen(info.PackageName) + 1) * sizeof(WCHAR))
        );
      }

      if (!error) {
        error = MimeMsiWriteRegistry(
          &journal,
          root,
          path,
          L"State",
          REG_DWORD,
          &state,
          sizeof(state)
        );
      }

      UINT cleanup = MimeMsiFinishTransaction(&journal, !error);
      if (cleanup) {
        error = cleanup;
      }
    }
  }

  free_script(&info);
  return error;
}

UINT WINAPI MsiAdvertiseScriptW(
  LPCWSTR script,
  DWORD flags,
  HKEY *reg_data,
  BOOL remove_items
)
{
  if (!script || !*script) {
    return ERROR_INVALID_PARAMETER;
  }

  return apply_advertise_script(
    script,
    flags,
    reg_data ? *reg_data : nullptr,
    remove_items
  );
}

UINT WINAPI MsiProcessAdvertiseScriptW(
  LPCWSTR script,
  LPCWSTR icon_folder,
  HKEY reg_data,
  BOOL shortcuts,
  BOOL remove_items
)
{
  (void)icon_folder;

  if (!script || !*script) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD flags = (shortcuts ? SCRIPTFLAGS_SHORTCUTS : 0) |
    (reg_data ? SCRIPTFLAGS_REGDATA : 0);
  return apply_advertise_script(script, flags, reg_data, remove_items);
}
