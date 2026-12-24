#include "msi_private.h"

static SRWLOCK source_lock;

static BOOL missing(UINT error)
{
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

static UINT source_product(PCWSTR product, PCWSTR sid, MSIINSTALLCONTEXT context,
                           DWORD options, HKEY *root, WCHAR path[160])
{
    UINT error = MimeMsiCatalogPath(product, path);
    if (error || (context != MSIINSTALLCONTEXT_MACHINE && context != MSIINSTALLCONTEXT_USERMANAGED &&
                  context != MSIINSTALLCONTEXT_USERUNMANAGED) ||
        (context == MSIINSTALLCONTEXT_MACHINE && sid) ||
        (sid && (!wcscmp(sid, L"S-1-5-18") || !wcscmp(sid, L"S-1-1-0"))))
        return ERROR_INVALID_PARAMETER;
    UINT unknown = options & MSICODE_PATCH ? ERROR_UNKNOWN_PATCH : ERROR_UNKNOWN_PRODUCT;
    if (sid) {
        WCHAR current[256];
        error = MimeMsiCurrentSid(current);
        if (error)
            return error;
        if (wcscmp(current, sid))
            return unknown;
    }
    if (context == MSIINSTALLCONTEXT_USERMANAGED || (options & MSICODE_PATCH))
        return unknown;
    *root = context == MSIINSTALLCONTEXT_MACHINE ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
    HKEY key;
    error = RegOpenKeyExW(*root, path, 0, KEY_READ, &key);
    if (missing(error))
        return unknown;
    if (error)
        return error;
    DWORD state, type, bytes = sizeof(state);
    error = RegQueryValueExW(key, L"State", nullptr, &type, (BYTE *)&state, &bytes);
    RegCloseKey(key);
    if (error || type != REG_DWORD || bytes != sizeof(state) ||
        (state != INSTALLSTATE_DEFAULT && state != INSTALLSTATE_ADVERTISED))
        return ERROR_BAD_CONFIGURATION;
    wcscat(path, L"\\SourceList");
    return ERROR_SUCCESS;
}

static UINT write_text(MIME_MSI_PACKAGE *journal, HKEY root, PCWSTR path, PCWSTR name, PCWSTR value)
{
    SIZE_T length = wcslen(value);
    if (length >= 1024 * 1024 / sizeof(WCHAR))
        return ERROR_INVALID_PARAMETER;
    return MimeMsiWriteRegistry(journal, root, path, name, REG_SZ, value, (DWORD)(length + 1) * sizeof(WCHAR));
}

static UINT read_text(HKEY root, PCWSTR path, PCWSTR name, PWSTR *out)
{
    HKEY key;
    UINT error = RegOpenKeyExW(root, path, 0, KEY_READ, &key);
    if (!error) {
        error = MimeMsiRegistryText(key, name, out);
        RegCloseKey(key);
    }
    return error;
}

static UINT copy_text(PCWSTR text, PWSTR out, DWORD *size)
{
    if (out)
        return MimeMsiCopyString(text, out, size);
    if (size)
        *size = (DWORD)wcslen(text);
    return ERROR_SUCCESS;
}

static PWSTR normalize_source(PCWSTR source, DWORD type)
{
    SIZE_T length = wcslen(source);
    if (!length || length > 32767)
        return nullptr;
    PWSTR text = MimeMsiAllocate((length + 2) * sizeof(WCHAR));
    if (!text)
        return nullptr;
    memcpy(text, source, length * sizeof(WCHAR));
    WCHAR separator = type == MSISOURCETYPE_URL ? L'/' : L'\\';
    if (type == MSISOURCETYPE_NETWORK)
        for (SIZE_T i = 0; i < length; i++)
            if (text[i] == L'/')
                text[i] = L'\\';
    if (text[length - 1] != separator)
        text[length++] = separator;
    text[length] = 0;
    return text;
}

static UINT add_source(MIME_MSI_PACKAGE *journal, HKEY root, PCWSTR path, DWORD type,
                       PCWSTR source, BOOL last)
{
    if (!source || !*source || wcslen(source) > 32767)
        return ERROR_INVALID_PARAMETER;
    PWSTR normalized = normalize_source(source, type);
    if (!normalized)
        return ERROR_NOT_ENOUGH_MEMORY;
    WCHAR list[176], name[16];
    _snwprintf(list, RTL_NUMBER_OF(list), L"%s\\%s", path, type == MSISOURCETYPE_URL ? L"URL" : L"Net");
    DWORD index = 1;
    UINT error;
    for (;;) {
        _snwprintf(name, RTL_NUMBER_OF(name), L"%u", index);
        PWSTR existing = nullptr;
        error = read_text(root, list, name, &existing);
        if (missing(error)) {
            error = write_text(journal, root, list, name, normalized);
            break;
        }
        BOOL equal = !error && (type == MSISOURCETYPE_URL ? !wcscmp(existing, normalized) :
                                                         !_wcsicmp(existing, normalized));
        MimeMsiFree(existing);
        if (error || equal)
            break;
        if (++index == 65536) {
            error = ERROR_BAD_CONFIGURATION;
            break;
        }
    }
    if (!error && last) {
        SIZE_T capacity = wcslen(normalized) + 32;
        PWSTR encoded = MimeMsiAllocate(capacity * sizeof(WCHAR));
        if (!encoded)
            error = ERROR_NOT_ENOUGH_MEMORY;
        else {
            _snwprintf(encoded, capacity, L"%c;%u;%s", type == MSISOURCETYPE_URL ? L'u' : L'n', index, normalized);
            error = write_text(journal, root, path, L"LastUsedSource", encoded);
            MimeMsiFree(encoded);
        }
    }
    MimeMsiFree(normalized);
    return error;
}

static UINT finish(MIME_MSI_PACKAGE *journal, UINT error)
{
    UINT cleanup = MimeMsiFinishTransaction(journal, !error);
    return cleanup ? cleanup : error;
}

UINT WINAPI MsiSourceListSetInfoW(LPCWSTR product, LPCWSTR sid, MSIINSTALLCONTEXT context,
                                  DWORD options, LPCWSTR property, LPCWSTR value)
{
    if (!property || !value)
        return ERROR_INVALID_PARAMETER;
    BOOL last = !wcscmp(property, L"LastUsedSource");
    if (!last && wcscmp(property, L"PackageName") && wcscmp(property, L"MediaPackagePath") && wcscmp(property, L"DiskPrompt"))
        return ERROR_UNKNOWN_PROPERTY;
    DWORD type = options & ~MSICODE_PATCH;
    if (last ? type != MSISOURCETYPE_NETWORK && type != MSISOURCETYPE_URL : type != 0)
        return ERROR_INVALID_PARAMETER;
    HKEY root;
    WCHAR path[160];
    AcquireSRWLockExclusive(&source_lock);
    UINT error = source_product(product, sid, context, options, &root, path);
    MIME_MSI_PACKAGE journal = {.TransactionActive = TRUE};
    if (!error)
        error = last && *value ? add_source(&journal, root, path, type, value, TRUE) :
                                write_text(&journal, root, path, property, value);
    error = finish(&journal, error);
    ReleaseSRWLockExclusive(&source_lock);
    return error;
}

UINT WINAPI MsiSourceListGetInfoW(LPCWSTR product, LPCWSTR sid, MSIINSTALLCONTEXT context,
                                  DWORD options, LPCWSTR property, LPWSTR out, LPDWORD size)
{
    if (!property || (out && !size) || (options & ~MSICODE_PATCH))
        return ERROR_INVALID_PARAMETER;
    BOOL last = !wcscmp(property, L"LastUsedSource"), type = !wcscmp(property, L"LastUsedType");
    if (!last && !type && wcscmp(property, L"PackageName") && wcscmp(property, L"MediaPackagePath") && wcscmp(property, L"DiskPrompt"))
        return ERROR_UNKNOWN_PROPERTY;
    HKEY root;
    WCHAR path[160];
    AcquireSRWLockShared(&source_lock);
    UINT error = source_product(product, sid, context, options, &root, path);
    PWSTR text = nullptr;
    if (!error) {
        error = read_text(root, path, type ? L"LastUsedSource" : property, &text);
        if (missing(error))
            error = ERROR_SUCCESS;
    }
    PCWSTR value = text ? text : L"";
    WCHAR kind[2] = {};
    if (!error && (last || type) && *value) {
        PCWSTR separator = wcslen(value) >= 3 && value[1] == L';' ? wcschr(value + 2, L';') : nullptr;
        if (!separator || separator == value + 2 || !wcschr(L"num", value[0]))
            error = ERROR_BAD_CONFIGURATION;
        else {
            for (PCWSTR p = value + 2; p < separator; p++)
                if (*p < L'0' || *p > L'9')
                    error = ERROR_BAD_CONFIGURATION;
            kind[0] = value[0];
            value = type ? kind : separator + 1;
        }
    }
    if (!error)
        error = copy_text(value, out, size);
    MimeMsiFree(text);
    ReleaseSRWLockShared(&source_lock);
    return error;
}

UINT WINAPI MsiSourceListEnumSourcesW(LPCWSTR product, LPCWSTR sid, MSIINSTALLCONTEXT context,
                                      DWORD options, DWORD index, LPWSTR out, LPDWORD size)
{
    DWORD type = options & ~MSICODE_PATCH;
    if ((out && !size) || (type != MSISOURCETYPE_NETWORK && type != MSISOURCETYPE_URL))
        return ERROR_INVALID_PARAMETER;
    HKEY root;
    WCHAR path[160], list[176], name[16];
    AcquireSRWLockShared(&source_lock);
    UINT error = source_product(product, sid, context, options, &root, path);
    PWSTR text = nullptr;
    if (!error && index == UINT32_MAX)
        error = ERROR_NO_MORE_ITEMS;
    if (!error) {
        _snwprintf(list, RTL_NUMBER_OF(list), L"%s\\%s", path, type == MSISOURCETYPE_URL ? L"URL" : L"Net");
        _snwprintf(name, RTL_NUMBER_OF(name), L"%u", index + 1);
        error = read_text(root, list, name, &text);
        if (missing(error))
            error = ERROR_NO_MORE_ITEMS;
    }
    if (!error)
        error = copy_text(text, out, size);
    MimeMsiFree(text);
    ReleaseSRWLockShared(&source_lock);
    return error;
}

UINT WINAPI MsiSourceListAddSourceW(LPCWSTR product, LPCWSTR user, DWORD reserved, LPCWSTR source)
{
    if (reserved || !source || !*source)
        return ERROR_INVALID_PARAMETER;
    MSIINSTALLCONTEXT context = MSIINSTALLCONTEXT_MACHINE;
    if (user && *user) {
        HMODULE module = LoadLibraryW(L"advapi32.dll");
        if (!module)
            return GetLastError();
        BOOL (WINAPI *get_user)(PWSTR, DWORD *) = (void *)GetProcAddress(module, "GetUserNameW");
        WCHAR name[256], computer[256], qualified[514];
        DWORD size = RTL_NUMBER_OF(name), computer_size = RTL_NUMBER_OF(computer);
        BOOL found = get_user && get_user(name, &size) && GetComputerNameW(computer, &computer_size);
        if (found) {
            _snwprintf(qualified, RTL_NUMBER_OF(qualified), L"%s\\%s", computer, name);
            found = !_wcsicmp(user, name) || !_wcsicmp(user, qualified);
        }
        FreeLibrary(module);
        if (!found)
            return ERROR_BAD_USERNAME;
        context = MSIINSTALLCONTEXT_USERUNMANAGED;
    }
    HKEY root;
    WCHAR path[160];
    AcquireSRWLockExclusive(&source_lock);
    UINT error = source_product(product, nullptr, context, 0, &root, path);
    MIME_MSI_PACKAGE journal = {.TransactionActive = TRUE};
    if (!error)
        error = add_source(&journal, root, path, MSISOURCETYPE_NETWORK, source, FALSE);
    error = finish(&journal, error);
    ReleaseSRWLockExclusive(&source_lock);
    return error;
}

/* inserts at the one based index, or appends for zero. a source already in the list is moved. */
UINT WINAPI MsiSourceListAddSourceExW(LPCWSTR product, LPCWSTR sid, MSIINSTALLCONTEXT context,
                                      DWORD options, LPCWSTR source, DWORD index)
{
    DWORD type = options & ~MSICODE_PATCH;
    if (!source || !*source || (type != MSISOURCETYPE_NETWORK && type != MSISOURCETYPE_URL))
        return ERROR_INVALID_PARAMETER;
    HKEY root;
    WCHAR path[160], list[176], name[16];
    AcquireSRWLockExclusive(&source_lock);
    UINT error = source_product(product, sid, context, options, &root, path);
    PWSTR *entries = nullptr;
    DWORD count = 0;
    PWSTR normalized = nullptr;
    if (!error) {
        normalized = normalize_source(source, type);
        entries = MimeMsiAllocate(sizeof(*entries) * 65537);
        if (!normalized || !entries)
            error = ERROR_NOT_ENOUGH_MEMORY;
    }
    if (!error) {
        _snwprintf(list, RTL_NUMBER_OF(list), L"%s\\%s", path, type == MSISOURCETYPE_URL ? L"URL" : L"Net");
        while (count < 65536) {
            _snwprintf(name, RTL_NUMBER_OF(name), L"%u", count + 1);
            error = read_text(root, list, name, &entries[count]);
            if (missing(error)) {
                error = ERROR_SUCCESS;
                break;
            }
            if (error)
                break;
            count++;
        }
    }
    if (!error) {
        DWORD found = count;
        for (DWORD i = 0; i < count; i++)
            if (type == MSISOURCETYPE_URL ? !wcscmp(entries[i], normalized) : !_wcsicmp(entries[i], normalized))
                found = i;
        DWORD place = index && index - 1 < count ? index - 1 : count;
        if (found < count && !index)
            place = found;
        /* the new order, written back from the first position that differs. */
        PWSTR *order = MimeMsiAllocate(sizeof(*order) * 65538);
        if (!order)
            error = ERROR_NOT_ENOUGH_MEMORY;
        else {
            DWORD total = 0;
            for (DWORD i = 0; i < count; i++)
                if (i != found)
                    order[total++] = entries[i];
            if (place > total)
                place = total;
            for (DWORD i = total; i > place; i--)
                order[i] = order[i - 1];
            order[place] = normalized;
            total++;
            if (total > 65536)
                error = ERROR_BAD_CONFIGURATION;
            MIME_MSI_PACKAGE journal = {.TransactionActive = TRUE};
            for (DWORD i = 0; !error && i < total; i++) {
                if (i < count && !wcscmp(order[i], entries[i]))
                    continue;
                _snwprintf(name, RTL_NUMBER_OF(name), L"%u", i + 1);
                error = write_text(&journal, root, list, name, order[i]);
            }
            error = finish(&journal, error);
            MimeMsiFree(order);
        }
    }
    for (DWORD i = 0; i < count; i++)
        MimeMsiFree(entries[i]);
    MimeMsiFree(entries);
    MimeMsiFree(normalized);
    ReleaseSRWLockExclusive(&source_lock);
    return error;
}

UINT MimeMsiRegisterSource(MIME_MSI_PACKAGE *package, HKEY root, PCWSTR product_path)
{
    WCHAR path[160];
    _snwprintf(path, RTL_NUMBER_OF(path), L"%s\\SourceList", product_path);
    PCWSTR filename = wcsrchr(package->Database->Path, L'\\');
    AcquireSRWLockExclusive(&source_lock);
    UINT error = write_text(package, root, path, L"PackageName", filename ? filename + 1 : package->Database->Path);
    if (!error)
        error = add_source(package, root, path, MSISOURCETYPE_NETWORK, MimeMsiGetProperty(package, L"SourceDir"), TRUE);
    ReleaseSRWLockExclusive(&source_lock);
    return error;
}

/* the directories the product can be read from: the last used source, the network list, then where it was installed from. */
static UINT source_directory(PCWSTR product, DWORD index, PWSTR out, DWORD size)
{
    WCHAR type[4];
    DWORD length = RTL_NUMBER_OF(type);
    UINT error = MsiGetProductInfoW(product, L"AssignmentType", type, &length);
    if (error)
        return error;
    MSIINSTALLCONTEXT context = !wcscmp(type, L"1") ? MSIINSTALLCONTEXT_MACHINE : MSIINSTALLCONTEXT_USERUNMANAGED;
    DWORD at = 0;
    WCHAR candidate[MAX_PATH];
    length = RTL_NUMBER_OF(candidate);
    if (!MsiSourceListGetInfoW(product, nullptr, context, 0, L"LastUsedSource", candidate, &length) && *candidate) {
        if (at++ == index)
            return MimeMsiCopyString(candidate, out, &size);
    }
    for (DWORD i = 0;; i++) {
        length = RTL_NUMBER_OF(candidate);
        error = MsiSourceListEnumSourcesW(product, nullptr, context, MSISOURCETYPE_NETWORK, i, candidate, &length);
        if (error)
            break;
        if (at++ == index)
            return MimeMsiCopyString(candidate, out, &size);
    }
    if (error != ERROR_NO_MORE_ITEMS)
        return error;
    length = RTL_NUMBER_OF(candidate);
    if (!MsiGetProductInfoW(product, L"InstallSource", candidate, &length) && *candidate && at == index)
        return MimeMsiCopyString(candidate, out, &size);
    return ERROR_NO_MORE_ITEMS;
}

/* the package file where a source of the product holds it. */
UINT MimeMsiFindPackageSource(PCWSTR product, PWSTR path, DWORD size)
{
    WCHAR name[MAX_PATH];
    DWORD length = RTL_NUMBER_OF(name);
    WCHAR type[4];
    DWORD type_length = RTL_NUMBER_OF(type);
    UINT error = MsiGetProductInfoW(product, L"AssignmentType", type, &type_length);
    if (error)
        return error;
    error = MsiSourceListGetInfoW(product, nullptr, !wcscmp(type, L"1") ? MSIINSTALLCONTEXT_MACHINE : MSIINSTALLCONTEXT_USERUNMANAGED,
                                  0, L"PackageName", name, &length);
    if (error || !*name)
        return ERROR_INSTALL_SOURCE_ABSENT;
    for (DWORD index = 0;; index++) {
        WCHAR directory[MAX_PATH];
        error = source_directory(product, index, directory, RTL_NUMBER_OF(directory));
        if (error)
            return error == ERROR_NO_MORE_ITEMS ? ERROR_INSTALL_SOURCE_ABSENT : error;
        PWSTR full = MimeMsiJoinPath(directory, name);
        if (!full)
            return ERROR_NOT_ENOUGH_MEMORY;
        BOOL found = GetFileAttributesW(full) != INVALID_FILE_ATTRIBUTES && wcslen(full) < size;
        if (found)
            wcscpy(path, full);
        MimeMsiFree(full);
        if (found)
            return ERROR_SUCCESS;
    }
}

/* the file of the package under another source than the one in use, when the source in use lacks it. */
BOOL MimeMsiFindSourceFile(MIME_MSI_PACKAGE *package, PCWSTR relative, PWSTR *full)
{
    PCWSTR product = MimeMsiGetProperty(package, L"ProductCode");
    if (!package->Maintenance || !*product)
        return FALSE;
    for (DWORD index = 0;; index++) {
        WCHAR directory[MAX_PATH];
        if (source_directory(product, index, directory, RTL_NUMBER_OF(directory)))
            return FALSE;
        PWSTR candidate = MimeMsiJoinPath(directory, relative);
        if (!candidate)
            return FALSE;
        if (GetFileAttributesW(candidate) != INVALID_FILE_ATTRIBUTES) {
            *full = candidate;
            return TRUE;
        }
        MimeMsiFree(candidate);
    }
}

/* a file relative to a source, from the first source of the product that has it. */
UINT MimeMsiFindProductSourceFile(PCWSTR product, PCWSTR relative, PWSTR *full)
{
    for (DWORD index = 0;; index++) {
        WCHAR directory[MAX_PATH];
        UINT error = source_directory(product, index, directory, RTL_NUMBER_OF(directory));
        if (error)
            return error == ERROR_NO_MORE_ITEMS ? ERROR_FILE_NOT_FOUND : error;
        PWSTR candidate = MimeMsiJoinPath(directory, relative);
        if (!candidate)
            return ERROR_NOT_ENOUGH_MEMORY;
        if (GetFileAttributesW(candidate) != INVALID_FILE_ATTRIBUTES) {
            *full = candidate;
            return ERROR_SUCCESS;
        }
        MimeMsiFree(candidate);
    }
}

static UINT resolve_user_context(PCWSTR user, MSIINSTALLCONTEXT *context)
{
  *context = MSIINSTALLCONTEXT_MACHINE;
  if (!user || !*user) {
    return ERROR_SUCCESS;
  }

  HMODULE module = LoadLibraryW(L"advapi32.dll");
  if (!module) {
    return GetLastError();
  }

  BOOL (WINAPI *get_user)(PWSTR, DWORD *) =
    (void *)GetProcAddress(module, "GetUserNameW");
  WCHAR name[256], computer[256], qualified[514];
  DWORD size = RTL_NUMBER_OF(name);
  DWORD computer_size = RTL_NUMBER_OF(computer);
  BOOL found = get_user && get_user(name, &size) &&
    GetComputerNameW(computer, &computer_size);

  if (found) {
    _snwprintf(
      qualified,
      RTL_NUMBER_OF(qualified),
      L"%s\\%s",
      computer,
      name
    );
    found = !_wcsicmp(user, name) || !_wcsicmp(user, qualified);
  }

  FreeLibrary(module);
  if (!found) {
    return ERROR_BAD_USERNAME;
  }

  *context = MSIINSTALLCONTEXT_USERUNMANAGED;
  return ERROR_SUCCESS;
}

UINT WINAPI MsiSourceListClearAllExW(
  LPCWSTR product,
  LPCWSTR sid,
  MSIINSTALLCONTEXT context,
  DWORD options
)
{
  DWORD types = options & ~MSICODE_PATCH;
  DWORD allowed =
    MSISOURCETYPE_NETWORK | MSISOURCETYPE_URL | MSISOURCETYPE_MEDIA;

  if (!types || (types & ~allowed)) {
    return ERROR_INVALID_PARAMETER;
  }

  HKEY root;
  WCHAR path[160], sub[176];
  AcquireSRWLockExclusive(&source_lock);
  UINT error = source_product(product, sid, context, options, &root, path);
  MIME_MSI_PACKAGE journal = {.TransactionActive = TRUE};

  if (!error && (types & MSISOURCETYPE_NETWORK)) {
    _snwprintf(sub, RTL_NUMBER_OF(sub), L"%s\\Net", path);
    error = MimeMsiDeleteRegistryTree(&journal, root, sub, 0);
    if (missing(error)) {
      error = ERROR_SUCCESS;
    }
  }

  if (!error && (types & MSISOURCETYPE_URL)) {
    _snwprintf(sub, RTL_NUMBER_OF(sub), L"%s\\URL", path);
    error = MimeMsiDeleteRegistryTree(&journal, root, sub, 0);
    if (missing(error)) {
      error = ERROR_SUCCESS;
    }
  }

  if (!error && (types & MSISOURCETYPE_MEDIA)) {
    _snwprintf(sub, RTL_NUMBER_OF(sub), L"%s\\Media", path);
    error = MimeMsiDeleteRegistryTree(&journal, root, sub, 0);
    if (missing(error)) {
      error = ERROR_SUCCESS;
    }
  }

  if (!error) {
    PWSTR last = nullptr;
    if (!read_text(root, path, L"LastUsedSource", &last) && last && *last) {
      BOOL clear_last =
        (last[0] == L'n' && (types & MSISOURCETYPE_NETWORK)) ||
        (last[0] == L'u' && (types & MSISOURCETYPE_URL)) ||
        (last[0] == L'm' && (types & MSISOURCETYPE_MEDIA));
      if (clear_last) {
        error = MimeMsiDeleteRegistryValue(
          &journal,
          root,
          path,
          L"LastUsedSource"
        );
        if (missing(error)) {
          error = ERROR_SUCCESS;
        }
      }
    }

    MimeMsiFree(last);
  }

  error = finish(&journal, error);
  ReleaseSRWLockExclusive(&source_lock);
  return error;
}

UINT WINAPI MsiSourceListClearAllW(
  LPCWSTR product,
  LPCWSTR user,
  DWORD reserved
)
{
  if (reserved) {
    return ERROR_INVALID_PARAMETER;
  }

  MSIINSTALLCONTEXT context;
  UINT error = resolve_user_context(user, &context);
  if (error) {
    return error;
  }

  DWORD all_types =
    MSISOURCETYPE_NETWORK | MSISOURCETYPE_URL | MSISOURCETYPE_MEDIA;
  return MsiSourceListClearAllExW(product, nullptr, context, all_types);
}

UINT WINAPI MsiSourceListClearSourceW(
  LPCWSTR product,
  LPCWSTR sid,
  MSIINSTALLCONTEXT context,
  DWORD options,
  LPCWSTR source
)
{
  DWORD type = options & ~MSICODE_PATCH;
  if (!source || !*source ||
      (type != MSISOURCETYPE_NETWORK && type != MSISOURCETYPE_URL)) {
    return ERROR_INVALID_PARAMETER;
  }

  HKEY root;
  WCHAR path[160], list[176], name[16];
  AcquireSRWLockExclusive(&source_lock);
  UINT error = source_product(product, sid, context, options, &root, path);

  PWSTR normalized = nullptr;
  PWSTR *entries = nullptr;
  DWORD count = 0;

  if (!error) {
    normalized = normalize_source(source, type);
    entries = MimeMsiAllocate(sizeof(*entries) * 65536);
    if (!normalized || !entries) {
      error = ERROR_NOT_ENOUGH_MEMORY;
    }
  }

  if (!error) {
    _snwprintf(
      list,
      RTL_NUMBER_OF(list),
      L"%s\\%s",
      path,
      type == MSISOURCETYPE_URL ? L"URL" : L"Net"
    );

    while (count < 65536) {
      _snwprintf(name, RTL_NUMBER_OF(name), L"%u", count + 1);
      error = read_text(root, list, name, &entries[count]);
      if (missing(error)) {
        error = ERROR_SUCCESS;
        break;
      }

      if (error) {
        break;
      }

      count++;
    }
  }

  if (!error && count) {
    DWORD found = count;
    for (DWORD i = 0; i < count; i++) {
      BOOL match = type == MSISOURCETYPE_URL ?
        !wcscmp(entries[i], normalized) :
        !_wcsicmp(entries[i], normalized);
      if (match) {
        found = i;
        break;
      }
    }

    if (found < count) {
      MIME_MSI_PACKAGE journal = {.TransactionActive = TRUE};
      for (DWORD i = found; !error && i + 1 < count; i++) {
        _snwprintf(name, RTL_NUMBER_OF(name), L"%u", i + 1);
        error = write_text(&journal, root, list, name, entries[i + 1]);
      }

      if (!error) {
        _snwprintf(name, RTL_NUMBER_OF(name), L"%u", count);
        error = MimeMsiDeleteRegistryValue(&journal, root, list, name);
        if (missing(error)) {
          error = ERROR_SUCCESS;
        }
      }

      error = finish(&journal, error);
    }
  }

  for (DWORD i = 0; i < count; i++) {
    MimeMsiFree(entries[i]);
  }

  MimeMsiFree(entries);
  MimeMsiFree(normalized);
  ReleaseSRWLockExclusive(&source_lock);
  return error;
}

UINT WINAPI MsiSourceListForceResolutionExW(
  LPCWSTR product,
  LPCWSTR sid,
  MSIINSTALLCONTEXT context,
  DWORD options
)
{
  if (options & ~MSICODE_PATCH) {
    return ERROR_INVALID_PARAMETER;
  }

  HKEY root;
  WCHAR path[160];
  AcquireSRWLockExclusive(&source_lock);
  UINT error = source_product(product, sid, context, options, &root, path);
  MIME_MSI_PACKAGE journal = {.TransactionActive = TRUE};

  if (!error) {
    error = MimeMsiDeleteRegistryValue(
      &journal,
      root,
      path,
      L"LastUsedSource"
    );
    if (missing(error)) {
      error = ERROR_SUCCESS;
    }
  }

  error = finish(&journal, error);
  ReleaseSRWLockExclusive(&source_lock);
  return error;
}

UINT WINAPI MsiSourceListForceResolutionW(
  LPCWSTR product,
  LPCWSTR user,
  DWORD reserved
)
{
  if (reserved) {
    return ERROR_INVALID_PARAMETER;
  }

  MSIINSTALLCONTEXT context;
  UINT error = resolve_user_context(user, &context);
  if (error) {
    return error;
  }

  return MsiSourceListForceResolutionExW(product, nullptr, context, 0);
}

UINT WINAPI MsiSourceListAddMediaDiskW(
  LPCWSTR product,
  LPCWSTR sid,
  MSIINSTALLCONTEXT context,
  DWORD options,
  DWORD disk_id,
  LPCWSTR volume_label,
  LPCWSTR disk_prompt
)
{
  if ((options & ~MSICODE_PATCH) || !disk_id ||
      (!volume_label && !disk_prompt)) {
    return ERROR_INVALID_PARAMETER;
  }

  HKEY root;
  WCHAR path[160], media[176], name[16];
  AcquireSRWLockExclusive(&source_lock);
  UINT error = source_product(product, sid, context, options, &root, path);

  PCWSTR vol = volume_label ? volume_label : L"";
  PCWSTR prompt = disk_prompt ? disk_prompt : L"";
  SIZE_T cap = wcslen(vol) + wcslen(prompt) + 2;
  PWSTR combined = error ? nullptr : MimeMsiAllocate(cap * sizeof(WCHAR));
  if (!error && !combined) {
    error = ERROR_NOT_ENOUGH_MEMORY;
  }

  MIME_MSI_PACKAGE journal = {.TransactionActive = TRUE};
  if (!error) {
    _snwprintf(combined, cap, L"%s;%s", vol, prompt);
    _snwprintf(media, RTL_NUMBER_OF(media), L"%s\\Media", path);
    _snwprintf(name, RTL_NUMBER_OF(name), L"%u", disk_id);
    error = write_text(&journal, root, media, name, combined);
  }

  error = finish(&journal, error);
  MimeMsiFree(combined);
  ReleaseSRWLockExclusive(&source_lock);
  return error;
}

UINT WINAPI MsiSourceListClearMediaDiskW(
  LPCWSTR product,
  LPCWSTR sid,
  MSIINSTALLCONTEXT context,
  DWORD options,
  DWORD disk_id
)
{
  if ((options & ~MSICODE_PATCH) || !disk_id) {
    return ERROR_INVALID_PARAMETER;
  }

  HKEY root;
  WCHAR path[160], media[176], name[16];
  AcquireSRWLockExclusive(&source_lock);
  UINT error = source_product(product, sid, context, options, &root, path);
  MIME_MSI_PACKAGE journal = {.TransactionActive = TRUE};

  if (!error) {
    _snwprintf(media, RTL_NUMBER_OF(media), L"%s\\Media", path);
    _snwprintf(name, RTL_NUMBER_OF(name), L"%u", disk_id);
    error = MimeMsiDeleteRegistryValue(&journal, root, media, name);
    if (missing(error)) {
      error = ERROR_SUCCESS;
    }
  }

  error = finish(&journal, error);
  ReleaseSRWLockExclusive(&source_lock);
  return error;
}

static BOOL parse_disk_id(PCWSTR text, DWORD *out)
{
  if (!text || !*text) {
    return FALSE;
  }

  ULONGLONG value = 0;
  for (PCWSTR p = text; *p; p++) {
    if (*p < L'0' || *p > L'9') {
      return FALSE;
    }

    value = value * 10 + (ULONGLONG)(*p - L'0');
    if (value > UINT32_MAX) {
      return FALSE;
    }
  }

  *out = (DWORD)value;
  return value != 0;
}

UINT WINAPI MsiSourceListEnumMediaDisksW(
  LPCWSTR product,
  LPCWSTR sid,
  MSIINSTALLCONTEXT context,
  DWORD options,
  DWORD index,
  LPDWORD disk_id,
  LPWSTR volume_label,
  LPDWORD volume_size,
  LPWSTR disk_prompt,
  LPDWORD prompt_size
)
{
  if ((options & ~MSICODE_PATCH) || (volume_label && !volume_size) ||
      (disk_prompt && !prompt_size)) {
    return ERROR_INVALID_PARAMETER;
  }

  HKEY root;
  WCHAR path[160], media[176];
  AcquireSRWLockShared(&source_lock);
  UINT error = source_product(product, sid, context, options, &root, path);

  HKEY key = nullptr;
  if (!error) {
    _snwprintf(media, RTL_NUMBER_OF(media), L"%s\\Media", path);
    error = RegOpenKeyExW(root, media, 0, KEY_READ, &key);
    if (missing(error)) {
      error = ERROR_NO_MORE_ITEMS;
    }
  }

  DWORD seen = 0;
  DWORD found_id = 0;
  PWSTR raw = nullptr;

  for (DWORD i = 0; !error; i++) {
    WCHAR vname[64];
    DWORD vlen = RTL_NUMBER_OF(vname);
    LSTATUS st = RegEnumValueW(
      key,
      i,
      vname,
      &vlen,
      nullptr,
      nullptr,
      nullptr,
      nullptr
    );
    if (st == ERROR_NO_MORE_ITEMS) {
      error = ERROR_NO_MORE_ITEMS;
      break;
    }

    if (st) {
      error = (UINT)st;
      break;
    }

    DWORD id = 0;
    if (!parse_disk_id(vname, &id)) {
      continue;
    }

    if (seen++ < index) {
      continue;
    }

    found_id = id;
    error = MimeMsiRegistryText(key, vname, &raw);
    break;
  }

  if (key) {
    RegCloseKey(key);
  }

  if (!error) {
    if (disk_id) {
      *disk_id = found_id;
    }

    PWSTR sep = raw ? wcschr(raw, L';') : nullptr;
    PCWSTR vol = raw ? raw : L"";
    PCWSTR prompt = L"";

    if (sep) {
      *sep = 0;
      prompt = sep + 1;
    }

    UINT e1 = copy_text(vol, volume_label, volume_size);
    UINT e2 = copy_text(prompt, disk_prompt, prompt_size);
    error = e1 ? e1 : e2;
  }

  MimeMsiFree(raw);
  ReleaseSRWLockShared(&source_lock);
  return error;
}
