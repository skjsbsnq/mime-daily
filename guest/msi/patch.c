#include "msi_private.h"

static UINT summary_text(MSIHANDLE summary, UINT property, PWSTR *out)
{
    UINT type;
    DWORD size = 0;
    WCHAR empty[1];
    *out = nullptr;
    UINT error = MsiSummaryInfoGetPropertyW(summary, property, &type, nullptr, nullptr, empty, &size);
    if ((error && error != ERROR_MORE_DATA) || type != 30 || !size)
        return ERROR_PATCH_PACKAGE_INVALID;
    *out = MimeMsiAllocate(((SIZE_T)size + 1) * sizeof(WCHAR));
    if (!*out)
        return ERROR_NOT_ENOUGH_MEMORY;
    size++;
    error = MsiSummaryInfoGetPropertyW(summary, property, &type, nullptr, nullptr, *out, &size);
    return error ? ERROR_PATCH_PACKAGE_INVALID : ERROR_SUCCESS;
}

static BOOL guid_list(PCWSTR text, BOOL separated)
{
    SIZE_T length = wcslen(text);
    if (!length)
        return FALSE;
    while (length) {
        if (length < 38)
            return FALSE;
        WCHAR guid[39], packed[33];
        memcpy(guid, text, 38 * sizeof(WCHAR));
        guid[38] = 0;
        if (!MimeMsiPackGuid(guid, packed))
            return FALSE;
        text += 38;
        length -= 38;
        if (separated && length) {
            if (*text++ != L';' || !--length)
                return FALSE;
        }
    }
    return TRUE;
}

/* the patch is applied to the image as an administrative installation of it with the patch named. */
static UINT patch_image(PCWSTR patch, PCWSTR image, PCWSTR command)
{
    DWORD characters = GetFullPathNameW(patch, 0, nullptr, nullptr);
    PWSTR full = characters ? MimeMsiAllocate((SIZE_T)characters * sizeof(WCHAR)) : nullptr;
    if (!full || !GetFullPathNameW(patch, characters, full, nullptr)) {
        MimeMsiFree(full);
        return full ? ERROR_PATCH_PACKAGE_OPEN_FAILED : ERROR_NOT_ENOUGH_MEMORY;
    }
    SIZE_T capacity = wcslen(full) + (command ? wcslen(command) : 0) + 48;
    PWSTR line = MimeMsiAllocate(capacity * sizeof(WCHAR));
    UINT error = ERROR_NOT_ENOUGH_MEMORY;
    if (line) {
        _snwprintf(line, capacity, L"%s ACTION=ADMIN PATCH=\"%s\"", command ? command : L"", full);
        error = MsiInstallProductW(image, line);
        MimeMsiFree(line);
    }
    MimeMsiFree(full);
    return error;
}

/* each installed product the patch is for is reinstalled with it, those it is not for are passed over. */
static UINT patch_products(PCWSTR patches, PCWSTR single, PCWSTR targets, PCWSTR command)
{
    /* the engine reads the patches from wherever the caller is not. */
    SIZE_T capacity = wcslen(patches) + (command ? wcslen(command) : 0) + 32 + 260 * 8;
    PWSTR line = MimeMsiAllocate(capacity * sizeof(WCHAR));
    if (!line)
        return ERROR_NOT_ENOUGH_MEMORY;
    SIZE_T at = (SIZE_T)_snwprintf(line, capacity, L"%s PATCH=\"", command ? command : L"");
    for (PCWSTR cursor = patches; *cursor;) {
        PCWSTR end = wcschr(cursor, L';');
        WCHAR one[MAX_PATH], full[MAX_PATH];
        SIZE_T length = end ? (SIZE_T)(end - cursor) : wcslen(cursor);
        if (length >= RTL_NUMBER_OF(one)) {
            MimeMsiFree(line);
            return ERROR_PATCH_PACKAGE_OPEN_FAILED;
        }
        memcpy(one, cursor, length * sizeof(WCHAR));
        one[length] = 0;
        if (length && GetFullPathNameW(one, RTL_NUMBER_OF(full), full, nullptr) && wcslen(full) + at + 8 < capacity) {
            at += (SIZE_T)_snwprintf(line + at, capacity - at, L"%s%s", line[at - 1] == L'"' ? L"" : L";", full);
        }
        cursor = end ? end + 1 : cursor + length;
    }
    line[at++] = L'"';
    line[at] = 0;
    BOOL matched = FALSE;
    UINT error = ERROR_SUCCESS;
    for (PCWSTR cursor = targets; !error && *cursor; cursor += *cursor == L';' ? 1 : 38) {
        if (*cursor == L';')
            continue;
        WCHAR code[39];
        memcpy(code, cursor, 38 * sizeof(WCHAR));
        code[38] = 0;
        if (single && _wcsicmp(single, code))
            continue;
        INSTALLSTATE state = MsiQueryProductStateW(code);
        if (state == INSTALLSTATE_DEFAULT) {
            matched = TRUE;
            error = MsiConfigureProductExW(code, 0, INSTALLSTATE_DEFAULT, line);
        } else if (state == INSTALLSTATE_ADVERTISED) {
            matched = TRUE;
            error = ERROR_CALL_NOT_IMPLEMENTED;
        }
        /* a product the patch does not fit is not the end of the others. */
        if (error == ERROR_PATCH_TARGET_NOT_FOUND)
            error = ERROR_SUCCESS;
    }
    MimeMsiFree(line);
    return error ? error : matched ? ERROR_SUCCESS : ERROR_PATCH_TARGET_NOT_FOUND;
}

UINT WINAPI MsiApplyPatchW(LPCWSTR path, LPCWSTR package, INSTALLTYPE type, LPCWSTR command)
{
    WCHAR packed[33];
    if (!path || !*path || type < INSTALLTYPE_DEFAULT || type > INSTALLTYPE_SINGLE_INSTANCE ||
        (type == INSTALLTYPE_DEFAULT && package) ||
        (type == INSTALLTYPE_NETWORK_IMAGE && (!package || !*package)) ||
        (type == INSTALLTYPE_SINGLE_INSTANCE && !MimeMsiPackGuid(package, packed)))
        return ERROR_INVALID_PARAMETER;
    MIME_MSI_DATABASE *storage;
    UINT error = MimeMsiOpenStorageFile(path, 0x86, &storage);
    if (error) {
        if (error == ERROR_NOT_ENOUGH_MEMORY)
            return error;
        return error == ERROR_INSTALL_PACKAGE_INVALID ? ERROR_PATCH_PACKAGE_INVALID : ERROR_PATCH_PACKAGE_OPEN_FAILED;
    }
    MSIHANDLE summary = 0;
    AcquireSRWLockExclusive(&MimeMsiLock);
    error = MimeMsiCreateSummary(storage, &summary);
    ReleaseSRWLockExclusive(&MimeMsiLock);
    storage->Object.Destroy(&storage->Object);
    if (error)
        return error == ERROR_NOT_ENOUGH_MEMORY ? error : ERROR_PATCH_PACKAGE_INVALID;
    PWSTR revision = nullptr, targets = nullptr;
    error = summary_text(summary, 9, &revision);
    if (!error)
        error = summary_text(summary, 7, &targets);
    if (!error && (!guid_list(revision, FALSE) || !guid_list(targets, TRUE)))
        error = ERROR_PATCH_PACKAGE_INVALID;
    MimeMsiFree(revision);
    MsiCloseHandle(summary);
    if (!error && type == INSTALLTYPE_NETWORK_IMAGE)
        error = patch_image(path, package, command);
    else if (!error)
        error = patch_products(path, type == INSTALLTYPE_SINGLE_INSTANCE ? package : nullptr, targets, command);
    MimeMsiFree(targets);
    return error;
}

UINT WINAPI MsiApplyMultiplePatchesW(LPCWSTR patches, LPCWSTR product, LPCWSTR command)
{
    if (!patches || !*patches)
        return ERROR_INVALID_PARAMETER;
    WCHAR packed[33];
    if (product && *product && !MimeMsiPackGuid(product, packed))
        return ERROR_INVALID_PARAMETER;
    PWSTR copy = MimeMsiDuplicate(patches);
    if (!copy)
        return ERROR_NOT_ENOUGH_MEMORY;
    /* every patch must be one of the installer, and the first says which products are to have them. */
    PWSTR targets = nullptr;
    UINT error = ERROR_SUCCESS;
    for (PWSTR cursor = copy; !error && cursor;) {
        PWSTR end = wcschr(cursor, L';');
        if (end)
            *end = 0;
        if (*cursor) {
            MIME_MSI_DATABASE *storage;
            error = MimeMsiOpenStorageFile(cursor, 0x86, &storage);
            MSIHANDLE summary = 0;
            if (error)
                error = error == ERROR_NOT_ENOUGH_MEMORY ? error :
                        error == ERROR_INSTALL_PACKAGE_INVALID ? ERROR_PATCH_PACKAGE_INVALID : ERROR_PATCH_PACKAGE_OPEN_FAILED;
            else {
                AcquireSRWLockExclusive(&MimeMsiLock);
                error = MimeMsiCreateSummary(storage, &summary);
                ReleaseSRWLockExclusive(&MimeMsiLock);
                storage->Object.Destroy(&storage->Object);
                error = error ? (error == ERROR_NOT_ENOUGH_MEMORY ? error : ERROR_PATCH_PACKAGE_INVALID) : ERROR_SUCCESS;
            }
            PWSTR list = nullptr;
            if (!error)
                error = summary_text(summary, 7, &list);
            if (!error && !guid_list(list, TRUE))
                error = ERROR_PATCH_PACKAGE_INVALID;
            if (summary)
                MsiCloseHandle(summary);
            if (!targets)
                targets = list;
            else
                MimeMsiFree(list);
        }
        cursor = end ? end + 1 : nullptr;
    }
    if (!error)
        error = patch_products(patches, product && *product ? product : nullptr, targets, command);
    MimeMsiFree(targets);
    MimeMsiFree(copy);
    return error;
}

/*
 * the patches of an installation's PATCH property. each is a patch class file whose summary names the products it
 * applies to in the template, and the transforms it holds in the last author, as storages written with a leading
 * colon. the transforms apply to the package database in that order, and the file stays with the database since the
 * transforms' Media cabinet is a stream of it.
 */
static BOOL listed(PCWSTR list, PCWSTR code)
{
    SIZE_T length = wcslen(code);
    while (*list) {
        PCWSTR end = wcschr(list, L';');
        SIZE_T part = end ? (SIZE_T)(end - list) : wcslen(list);
        if (part == length && !_wcsnicmp(list, code, length))
            return TRUE;
        if (!end)
            break;
        list = end + 1;
    }
    return FALSE;
}

static UINT apply_one(MIME_MSI_DATABASE *database, PCWSTR product, PCWSTR path)
{
    MIME_MSI_DATABASE *patch;
    UINT error = MimeMsiOpenStorageFile(path, 0x86, &patch);
    if (error)
        return error == ERROR_INSTALL_PACKAGE_INVALID ? ERROR_PATCH_PACKAGE_INVALID : ERROR_PATCH_PACKAGE_OPEN_FAILED;
    MIME_MSI_SUMMARY_VALUE targets = {}, transforms = {};
    error = MimeMsiSummaryProperty(patch, 7, &targets);
    if (!error)
        error = MimeMsiSummaryProperty(patch, 8, &transforms);
    if (error || targets.Type != 30 || transforms.Type != 30 || !targets.Text || !transforms.Text) {
        MimeMsiFree(targets.Text);
        MimeMsiFree(transforms.Text);
        patch->Object.Destroy(&patch->Object);
        return ERROR_PATCH_PACKAGE_INVALID;
    }
    /* held while the transforms are open, since they need the file. */
    patch->Object.References++;
    if (product && !listed(targets.Text, product))
        error = ERROR_PATCH_TARGET_NOT_FOUND;
    PWSTR cursor = transforms.Text;
    while (!error && *cursor) {
        PWSTR end = wcschr(cursor, L';');
        if (end)
            *end = 0;
        /* only transforms stored inside the patch are supported. */
        if (*cursor != L':' || !cursor[1]) {
            error = ERROR_CALL_NOT_IMPLEMENTED;
            break;
        }
        MIME_MSI_DATABASE *transform;
        error = MimeMsiOpenSubStorage(patch, cursor + 1, &transform);
        if (error == ERROR_FILE_NOT_FOUND)
            error = ERROR_PATCH_PACKAGE_INVALID;
        if (!error) {
            transform->Object.References++;
            error = MimeMsiApplyTransformStorage(database, transform, 0x3f);
            if (!error)
                database->PatchTransforms++;
            MimeMsiRelease(&transform->Object);
        }
        if (!end)
            break;
        cursor = end + 1;
    }
    MimeMsiFree(targets.Text);
    MimeMsiFree(transforms.Text);
    if (!error) {
        MIME_MSI_DATABASE **patches = MimeMsiAllocate(((SIZE_T)database->PatchCount + 1) * sizeof(*patches));
        if (!patches)
            error = ERROR_NOT_ENOUGH_MEMORY;
        else {
            memcpy(patches, database->Patches, (SIZE_T)database->PatchCount * sizeof(*patches));
            MimeMsiFree(database->Patches);
            database->Patches = patches;
            patches[database->PatchCount++] = patch;
            patch->Object.References++;
        }
    }
    MimeMsiRelease(&patch->Object);
    return error;
}

UINT MimeMsiApplyPatches(MSIHANDLE handle, PCWSTR product, PCWSTR list)
{
    PWSTR copy = MimeMsiDuplicate(list);
    if (!copy)
        return ERROR_NOT_ENOUGH_MEMORY;
    UINT error = ERROR_SUCCESS;
    AcquireSRWLockExclusive(&MimeMsiLock);
    MIME_MSI_DATABASE *database = (void *)MimeMsiGetHandle(handle, MIME_MSI_KIND_DATABASE);
    PWSTR directory = database ? MimeMsiDuplicate(database->Path) : nullptr;
    if (!database)
        error = ERROR_INVALID_HANDLE;
    else if (!directory)
        error = ERROR_NOT_ENOUGH_MEMORY;
    else {
        PWSTR separator = wcsrchr(directory, L'\\');
        if (separator)
            separator[1] = 0;
    }
    for (PWSTR cursor = copy; !error && *cursor;) {
        PWSTR end = wcschr(cursor, L';');
        if (end)
            *end = 0;
        if (*cursor) {
            SIZE_T length = wcslen(cursor);
            BOOL absolute = (length > 2 && cursor[1] == L':' && (cursor[2] == L'\\' || cursor[2] == L'/')) ||
                            (length > 1 && cursor[0] == L'\\' && cursor[1] == L'\\');
            PWSTR path = absolute ? MimeMsiDuplicate(cursor) : MimeMsiJoinPath(directory, cursor);
            if (!path)
                error = ERROR_NOT_ENOUGH_MEMORY;
            else {
                error = apply_one(database, product, path);
                MimeMsiFree(path);
            }
        }
        if (!end)
            break;
        cursor = end + 1;
    }
    ReleaseSRWLockExclusive(&MimeMsiLock);
    MimeMsiFree(directory);
    MimeMsiFree(copy);
    return error;
}

static UINT read_xml_file(PCWSTR path, PWSTR *out)
{
  *out = nullptr;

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

  LARGE_INTEGER size;
  if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 ||
      size.QuadPart > 16 * 1024 * 1024) {
    CloseHandle(file);
    return ERROR_PATCH_PACKAGE_INVALID;
  }

  SIZE_T bytes = (SIZE_T)size.QuadPart;
  BYTE *raw = MimeMsiAllocate(bytes + 2);
  if (!raw) {
    CloseHandle(file);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  DWORD got = 0;
  BOOL ok = ReadFile(file, raw, (DWORD)bytes, &got, nullptr) && got == bytes;
  CloseHandle(file);

  if (!ok) {
    MimeMsiFree(raw);
    return ERROR_PATCH_PACKAGE_OPEN_FAILED;
  }

  if (bytes >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
    SIZE_T wchars = (bytes - 2) / sizeof(WCHAR);
    *out = MimeMsiAllocate((wchars + 1) * sizeof(WCHAR));
    if (*out) {
      memcpy(*out, raw + 2, wchars * sizeof(WCHAR));
    }

    MimeMsiFree(raw);
    return *out ? ERROR_SUCCESS : ERROR_NOT_ENOUGH_MEMORY;
  }

  PCSTR utf8 = (PCSTR)raw;
  SIZE_T len = bytes;
  if (len >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) {
    utf8 += 3;
    len -= 3;
  }

  int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8, (int)len, nullptr, 0);
  *out = wlen > 0 ?
    MimeMsiAllocate(((SIZE_T)wlen + 1) * sizeof(WCHAR)) : nullptr;
  if (*out) {
    MultiByteToWideChar(CP_UTF8, 0, utf8, (int)len, *out, wlen);
  }

  MimeMsiFree(raw);
  return *out ? ERROR_SUCCESS : ERROR_PATCH_PACKAGE_INVALID;
}

static BOOL xml_contains_code(PCWSTR xml, PCWSTR code)
{
  SIZE_T clen = wcslen(code);
  for (PCWSTR p = xml; *p; p++) {
    if (!_wcsnicmp(p, code, clen)) {
      return TRUE;
    }
  }

  return FALSE;
}

UINT WINAPI MsiDetermineApplicablePatchesW(
  LPCWSTR package_path,
  DWORD count,
  MSIPATCHSEQUENCEINFOW *patches
)
{
  if (!package_path || !*package_path || !count || !patches) {
    return ERROR_INVALID_PARAMETER;
  }

  MIME_MSI_DATABASE *db = nullptr;
  UINT error = MimeMsiOpenDatabaseFile(package_path, FALSE, &db);
  if (error) {
    return error == ERROR_NOT_ENOUGH_MEMORY ? error :
      error == ERROR_INSTALL_PACKAGE_INVALID ? error :
      ERROR_INSTALL_PACKAGE_OPEN_FAILED;
  }

  WCHAR product_code[39] = {};
  MIME_MSI_TABLE *prop = nullptr;
  if (!MimeMsiLoadTable(db, L"Property", &prop)) {
    ULONG kcol = MimeMsiColumn(prop, L"Property", TRUE);
    ULONG vcol = MimeMsiColumn(prop, L"Value", TRUE);

    if (kcol != UINT32_MAX && vcol != UINT32_MAX) {
      for (ULONG r = 0; r < prop->Rows; r++) {
        PCWSTR k = MimeMsiText(db, prop, r, kcol);
        PCWSTR v = MimeMsiText(db, prop, r, vcol);
        if (k && v && !wcscmp(k, L"ProductCode")) {
          lstrcpynW(product_code, v, RTL_NUMBER_OF(product_code));
          break;
        }
      }
    }
  }

  db->Object.Destroy(&db->Object);

  WCHAR packed[33];
  if (!MimeMsiPackGuid(product_code, packed)) {
    return ERROR_INSTALL_PACKAGE_INVALID;
  }

  DWORD order = 0;
  for (DWORD i = 0; i < count; i++) {
    patches[i].dwOrder = (DWORD)-1;
    patches[i].uStatus = ERROR_PATCH_TARGET_NOT_FOUND;

    if (!patches[i].szPatchData || !*patches[i].szPatchData) {
      patches[i].uStatus = ERROR_INVALID_PARAMETER;
      continue;
    }

    if (patches[i].ePatchDataType == MSIPATCH_DATATYPE_PATCHFILE) {
      MIME_MSI_DATABASE *patch = nullptr;
      UINT perr = MimeMsiOpenStorageFile(patches[i].szPatchData, 0x86, &patch);
      if (perr) {
        patches[i].uStatus = perr == ERROR_INSTALL_PACKAGE_INVALID ?
          ERROR_PATCH_PACKAGE_INVALID : ERROR_PATCH_PACKAGE_OPEN_FAILED;
        continue;
      }

      MIME_MSI_SUMMARY_VALUE targets = {};
      perr = MimeMsiSummaryProperty(patch, 7, &targets);
      patch->Object.Destroy(&patch->Object);

      if (perr || targets.Type != 30 || !targets.Text) {
        patches[i].uStatus = ERROR_PATCH_PACKAGE_INVALID;
      }
      else if (listed(targets.Text, product_code)) {
        patches[i].dwOrder = order++;
        patches[i].uStatus = ERROR_SUCCESS;
      }

      MimeMsiFree(targets.Text);
    }
    else if (patches[i].ePatchDataType == MSIPATCH_DATATYPE_XMLPATH) {
      PWSTR xml = nullptr;
      UINT xerr = read_xml_file(patches[i].szPatchData, &xml);
      if (xerr) {
        patches[i].uStatus = xerr;
      }
      else if (xml_contains_code(xml, product_code)) {
        patches[i].dwOrder = order++;
        patches[i].uStatus = ERROR_SUCCESS;
      }

      MimeMsiFree(xml);
    }
    else if (patches[i].ePatchDataType == MSIPATCH_DATATYPE_XMLBLOB) {
      if (xml_contains_code(patches[i].szPatchData, product_code)) {
        patches[i].dwOrder = order++;
        patches[i].uStatus = ERROR_SUCCESS;
      }
    }
    else {
      patches[i].uStatus = ERROR_INVALID_PARAMETER;
    }
  }

  return ERROR_SUCCESS;
}

static UINT append_file_record(
  MSIHANDLE **list,
  DWORD *count,
  DWORD *capacity,
  PCWSTR path
)
{
  for (DWORD i = 0; i < *count; i++) {
    WCHAR existing[MAX_PATH];
    DWORD len = RTL_NUMBER_OF(existing);
    if (!MsiRecordGetStringW((*list)[i], 1, existing, &len) &&
        !_wcsicmp(existing, path)) {
      return ERROR_SUCCESS;
    }
  }

  if (*count == *capacity) {
    DWORD next_cap = *capacity ? *capacity * 2 : 16;
    MSIHANDLE *grown = GlobalAlloc(GPTR, (SIZE_T)next_cap * sizeof(MSIHANDLE));
    if (!grown) {
      return ERROR_NOT_ENOUGH_MEMORY;
    }

    if (*list) {
      memcpy(grown, *list, (SIZE_T)(*count) * sizeof(MSIHANDLE));
      GlobalFree(*list);
    }

    *list = grown;
    *capacity = next_cap;
  }

  MSIHANDLE rec = MsiCreateRecord(1);
  if (!rec) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  UINT error = MsiRecordSetStringW(rec, 1, path);
  if (error) {
    MsiCloseHandle(rec);
    return error;
  }

  (*list)[(*count)++] = rec;
  return ERROR_SUCCESS;
}

UINT WINAPI MsiGetPatchFileListW(
  LPCWSTR product,
  LPCWSTR patch_packages,
  LPDWORD count_out,
  MSIHANDLE **records_out
)
{
  WCHAR packed[33];
  if (!product || !MimeMsiPackGuid(product, packed) || !patch_packages ||
      !*patch_packages || !count_out || !records_out) {
    return ERROR_INVALID_PARAMETER;
  }

  *count_out = 0;
  *records_out = nullptr;

  MSIHANDLE session = 0;
  UINT error = MsiOpenProductW(product, &session);
  if (error) {
    return error;
  }

  MSIHANDLE db = MsiGetActiveDatabase(session);
  if (!db) {
    MsiCloseHandle(session);
    return ERROR_INSTALL_FAILURE;
  }

  error = MimeMsiApplyPatches(db, product, patch_packages);

  MSIHANDLE *list = nullptr;
  DWORD count = 0, capacity = 0;

  if (!error) {
    AcquireSRWLockShared(&MimeMsiLock);
    MIME_MSI_PACKAGE *pkg =
      (void *)MimeMsiGetHandle(session, MIME_MSI_KIND_PACKAGE);
    MIME_MSI_DATABASE *raw =
      (void *)MimeMsiGetHandle(db, MIME_MSI_KIND_DATABASE);

    if (pkg && raw) {
      MIME_MSI_TABLE *files = nullptr;
      if (!MimeMsiLoadTable(raw, L"File", &files)) {
        ULONG fcol = MimeMsiColumn(files, L"File", TRUE);
        ULONG ncol = MimeMsiColumn(files, L"FileName", TRUE);

        for (ULONG r = 0; !error && r < files->Rows; r++) {
          PCWSTR key = fcol != UINT32_MAX ?
            MimeMsiText(raw, files, r, fcol) : nullptr;
          if (!key) {
            continue;
          }

          PWSTR target = nullptr;
          if (!MimeMsiFileTargetPath(pkg, key, &target) && target) {
            error = append_file_record(&list, &count, &capacity, target);
            MimeMsiFree(target);
          }
          else if (ncol != UINT32_MAX) {
            PCWSTR fname = MimeMsiText(raw, files, r, ncol);
            if (fname) {
              PCWSTR sep = wcsrchr(fname, L'|');
              error = append_file_record(
                &list,
                &count,
                &capacity,
                sep ? sep + 1 : fname
              );
            }
          }
        }
      }
    }

    ReleaseSRWLockShared(&MimeMsiLock);
  }

  MsiCloseHandle(db);
  MsiCloseHandle(session);

  if (error) {
    for (DWORD i = 0; i < count; i++) {
      MsiCloseHandle(list[i]);
    }

    if (list) {
      GlobalFree(list);
    }

    return error;
  }

  *count_out = count;
  *records_out = list;
  return ERROR_SUCCESS;
}
