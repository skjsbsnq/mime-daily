/*
 * file information and dropped file lists. SHGetFileInfo's icons come from icons.c, the system image lists from
 * sysimagelist.c.
 */
#include "shell32_private.h"

/* ------------------------------------------------------------------ dropped files */

/* the index-th name of a DROPFILES list, or the count when index is ~0. */
static UINT query_drop(HDROP drop, UINT index, LPWSTR wide, LPSTR ansi, UINT chars)
{
    DROPFILES *files = drop ? GlobalLock((HGLOBAL)drop) : nullptr;
    if (!files)
        return 0;
    SIZE_T size = GlobalSize((HGLOBAL)drop);
    if (files->pFiles >= size) {
        GlobalUnlock((HGLOBAL)drop);
        return 0;
    }
    const BYTE *start = (const BYTE *)files + files->pFiles, *end = (const BYTE *)files + size;
    UINT count = 0, result = 0;
    WCHAR name[MAX_PATH * 4];
    for (const BYTE *p = start; p < end;) {
        SIZE_T length = 0;
        if (files->fWide) {
            const WCHAR *s = (const WCHAR *)p;
            while ((const BYTE *)(s + length) < end && s[length])
                length++;
            if (!length)
                break;
            if (count == index) {
                SIZE_T n = length < RTL_NUMBER_OF(name) - 1 ? length : RTL_NUMBER_OF(name) - 1;
                memcpy(name, s, n * sizeof(WCHAR));
                name[n] = 0;
            }
            p += (length + 1) * sizeof(WCHAR);
        } else {
            const char *s = (const char *)p;
            while ((const BYTE *)(s + length) < end && s[length])
                length++;
            if (!length)
                break;
            if (count == index) {
                int n = MultiByteToWideChar(CP_ACP, 0, s, (int)length, name, RTL_NUMBER_OF(name) - 1);
                name[n > 0 ? n : 0] = 0;
            }
            p += length + 1;
        }
        if (count++ != index)
            continue;
        if (ansi) {
            int needed = WideCharToMultiByte(CP_ACP, 0, name, -1, nullptr, 0, nullptr, nullptr);
            if (needed <= 0) {
                result = 0;
            } else if (!chars) {
                result = (UINT)needed - 1;
            } else {
                int n = WideCharToMultiByte(CP_ACP, 0, name, -1, ansi, (int)chars, nullptr, nullptr);
                ansi[chars - 1] = 0;
                result = n > 0 ? (UINT)n - 1 : (UINT)strlen(ansi);
            }
        } else {
            UINT n = (UINT)wcslen(name);
            if (!wide || !chars) {
                result = n;
            } else {
                if (n >= chars)
                    n = chars - 1;
                memcpy(wide, name, n * sizeof(WCHAR));
                wide[n] = 0;
                result = n;
            }
        }
        break;
    }
    GlobalUnlock((HGLOBAL)drop);
    return index == 0xFFFFFFFF ? count : result;
}

SHSTDAPI UINT WINAPI DragQueryFileW(HDROP drop, UINT index, LPWSTR file, UINT chars)
{
    return query_drop(drop, index, file, nullptr, file ? chars : 0);
}

SHSTDAPI UINT WINAPI DragQueryFileA(HDROP drop, UINT index, LPSTR file, UINT chars)
{
    char none;
    return query_drop(drop, index, nullptr, file ? file : &none, file ? chars : 0);
}

SHSTDAPI BOOL WINAPI DragQueryPoint(HDROP drop, POINT *pt)
{
    DROPFILES *files = drop ? GlobalLock((HGLOBAL)drop) : nullptr;
    if (!files)
        return FALSE;
    if (pt)
        *pt = files->pt;
    BOOL client = !files->fNC;
    GlobalUnlock((HGLOBAL)drop);
    return client;
}

SHSTDAPI void WINAPI DragFinish(HDROP drop)
{
    if (drop)
        GlobalFree((HGLOBAL)drop);
}

SHSTDAPI void WINAPI DragAcceptFiles(HWND hwnd, BOOL accept)
{
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (accept)
        style |= WS_EX_ACCEPTFILES;
    else
        style &= ~(LONG_PTR)WS_EX_ACCEPTFILES;
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style);
}

/* ------------------------------------------------------------------ SHGetFileInfo */

/* a name with no drive and no leading separator. */
static BOOL is_relative(LPCWSTR path)
{
    return path[0] != L'\\' && !(path[0] && path[1] == L':');
}

static BOOL is_root(LPCWSTR path)
{
    return path[0] && path[1] == L':' && (!path[2] || (path[2] == L'\\' && !path[3]));
}

static BOOL class_string(LPCWSTR subkey, LPWSTR out, DWORD chars)
{
    HKEY key;
    if (RegOpenKeyExW(HKEY_CLASSES_ROOT, subkey, 0, KEY_READ, &key))
        return FALSE;
    DWORD type, bytes = (chars - 1) * sizeof(WCHAR);
    LSTATUS status = RegQueryValueExW(key, nullptr, nullptr, &type, (BYTE *)out, &bytes);
    RegCloseKey(key);
    if (status || type != REG_SZ || bytes < 2 * sizeof(WCHAR))
        return FALSE;
    out[bytes / sizeof(WCHAR)] = 0;
    return TRUE;
}

/* the friendly type of the file's class, else "EXT File" like windows, or "File". */
static void type_name(LPCWSTR path, DWORD attributes, LPWSTR out)
{
    if (is_root(path)) {
        wcscpy(out, L"Local Disk");
        return;
    }
    if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
        wcscpy(out, L"File folder");
        return;
    }
    LPCWSTR dot = wcsrchr(path, L'.');
    if (!dot || wcschr(dot, L'\\') || !dot[1]) {
        wcscpy(out, L"File");
        return;
    }
    WCHAR progid[MAX_PATH], name[80];
    if (class_string(dot, progid, RTL_NUMBER_OF(progid)) && class_string(progid, name, RTL_NUMBER_OF(name))) {
        wcscpy(out, name);
        return;
    }
    SIZE_T n = 0;
    for (LPCWSTR p = dot + 1; *p && n < 70; p++)
        out[n++] = towupper(*p);
    wcscpy(out + n, L" File");
}

/* SHGFI_EXETYPE: "PE" or "MZ" in the low word, the subsystem version for windows programs in the high word. */
static DWORD_PTR exe_type(LPCWSTR path)
{
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return 0;
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS64 nt;
    DWORD read;
    DWORD_PTR result = 0;
    if (ReadFile(file, &dos, sizeof(dos), &read, nullptr) && read == sizeof(dos) && dos.e_magic == 0x5A4D) {
        result = 0x5A4D;
        LARGE_INTEGER offset = {.QuadPart = dos.e_lfanew};
        if (SetFilePointerEx(file, offset, nullptr, FILE_BEGIN) && ReadFile(file, &nt, sizeof(nt), &read, nullptr) &&
            read >= offsetof(IMAGE_NT_HEADERS64, OptionalHeader.Subsystem) + sizeof(USHORT) &&
            nt.Signature == IMAGE_NT_SIGNATURE) {
            result = 0x4550;
            if (nt.OptionalHeader.Subsystem == IMAGE_SUBSYSTEM_WINDOWS_GUI)
                result |= (DWORD_PTR)(nt.OptionalHeader.MajorSubsystemVersion << 8 |
                                      (nt.OptionalHeader.MinorSubsystemVersion & 0xFF))
                          << 16;
        }
    }
    CloseHandle(file);
    return result;
}

enum {
    KIND_PATH,
    KIND_DESKTOP,
    KIND_COMPUTER,
    KIND_NETWORK,
    KIND_VIRTUAL,
};

static DWORD_PTR icon_sections(LPCWSTR path, DWORD attributes, UINT flags, int kind, SHFILEINFOW *info)
{
    static const int stock[] = {0, SH_STOCK_DESKTOP, SH_STOCK_COMPUTER, SIID_MYNETWORK, SIID_FOLDER};
    SH_ICON_SOURCE source;
    UINT small = flags & SHGFI_SMALLICON;
    if (kind)
        ShIconSourceStock(stock[kind], &source);
    else
        ShIconSourceForPath(path, attributes, !(flags & SHGFI_USEFILEATTRIBUTES), (flags & SHGFI_OPENICON) != 0,
                            &source);
    DWORD_PTR result = 1;
    if (flags & SHGFI_ICONLOCATION) {
        WCHAR location[MAX_PATH];
        int index;
        if (ShIconSourceLocation(&source, location, &index)) {
            wcscpy(info->szDisplayName, location);
            info->iIcon = index;
        } else {
            /* a picture that is not a file is named by its system image list index. */
            info->szDisplayName[0] = 0;
            info->iIcon = ShSystemIconIndex(&source, small);
        }
    }
    if (flags & SHGFI_SYSICONINDEX) {
        int index = ShSystemIconIndex(&source, small);
        if (index < 0)
            return 0;
        if ((flags & SHGFI_OVERLAYINDEX) && (flags & SHGFI_LINKOVERLAY))
            index |= 1 << 24;
        info->iIcon = index;
        result = (DWORD_PTR)ShSystemList(small ? ((flags & SHGFI_SHELLICONSIZE) ? SHIL_SMALL : SHIL_SYSSMALL)
                                               : SHIL_LARGE);
        if (!result)
            return 0;
    }
    if (flags & SHGFI_ICON) {
        info->hIcon = ShIconForRequest(&source, flags);
        if (!info->hIcon)
            return 0;
    }
    return result;
}

SHSTDAPI DWORD_PTR WINAPI SHGetFileInfoW(LPCWSTR path, DWORD attributes, SHFILEINFOW *info, UINT size, UINT flags)
{
    WCHAR full[MAX_PATH];
    int kind = 0;
    BOOL missing = FALSE;
    if (!path)
        return 0;
    if (flags & SHGFI_PIDL) {
        PCIDLIST_ABSOLUTE pidl = (PCIDLIST_ABSOLUTE)path;
        /* the desktop is itself and not its directory. the virtual folders have no path at all. */
        if (!pidl->mkid.cb) {
            kind = KIND_DESKTOP;
        } else if (!ShPathFromIdList(pidl, full, MAX_PATH)) {
            switch (ShItemKind((const BYTE *)ILFindLastID(pidl), nullptr)) {
            case SH_ITEM_COMPUTER:
                kind = KIND_COMPUTER;
                break;
            case SH_ITEM_NETWORK:
                kind = KIND_NETWORK;
                break;
            case SH_ITEM_CLASS:
                kind = KIND_VIRTUAL;
                break;
            default:
                return 0;
            }
        }
        if (kind) {
            if ((flags & SHGFI_EXETYPE) || !info || size < sizeof(*info))
                return 0;
            full[0] = 0;
        }
    } else if ((flags & SHGFI_USEFILEATTRIBUTES) && is_relative(path)) {
        /* a name that is not a place is taken from the system drive's root. */
        WCHAR root[MAX_PATH];
        if (!GetWindowsDirectoryW(root, MAX_PATH) || wcslen(root) < 3 || wcslen(root) + wcslen(path) + 2 >= MAX_PATH)
            return 0;
        root[3] = 0;
        wcscat(root, path);
        DWORD n = GetFullPathNameW(root, MAX_PATH, full, nullptr);
        if (!n || n >= MAX_PATH)
            return 0;
    } else {
        DWORD n = GetFullPathNameW(path, MAX_PATH, full, nullptr);
        if (!n || n >= MAX_PATH)
            return 0;
    }
    if (!kind) {
        /* a hidden root or folder is examined even when attributes were given. */
        if ((flags & SHGFI_ATTRIBUTES) && (flags & SHGFI_USEFILEATTRIBUTES) &&
            (((attributes & 5) && (attributes & FILE_ATTRIBUTE_DIRECTORY)) || is_root(full)))
            flags &= ~SHGFI_USEFILEATTRIBUTES;
        if (!(flags & SHGFI_USEFILEATTRIBUTES)) {
            attributes = GetFileAttributesW(full);
            if (attributes == INVALID_FILE_ATTRIBUTES) {
                /*
                 * the list of a file that is not there answers its name and type from what it holds, and no attributes.
                 * measured on windows 11.
                 */
                BOOL folder;
                if (!(flags & SHGFI_PIDL) || !ShIdListLastFile((PCIDLIST_ABSOLUTE)path, &folder, &attributes))
                    return 0;
                if (folder)
                    attributes |= FILE_ATTRIBUTE_DIRECTORY;
                flags |= SHGFI_USEFILEATTRIBUTES;
                missing = TRUE;
            }
        }
        if (flags & SHGFI_EXETYPE)
            return (attributes & FILE_ATTRIBUTE_DIRECTORY) ? 0 : exe_type(full);
    }
    if (!info || size < sizeof(*info))
        return 0;
    info->hIcon = nullptr;
    info->szDisplayName[0] = 0;
    info->szTypeName[0] = 0;
    DWORD_PTR result = 1;
    if (flags & (SHGFI_ICON | SHGFI_SYSICONINDEX | SHGFI_ICONLOCATION)) {
        result = icon_sections(full, attributes, flags, kind, info);
        if (!result)
            return result;
    }
    if (kind) {
        if ((flags & SHGFI_DISPLAYNAME) && !(flags & SHGFI_ICONLOCATION))
            ShListDisplayName((PCIDLIST_ABSOLUTE)path, info->szDisplayName);
        if (flags & SHGFI_TYPENAME)
            wcscpy(info->szTypeName, L"System Folder");
        if (flags & SHGFI_ATTRIBUTES) {
            SFGAOF value = SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_CANLINK;
            if (kind == KIND_DESKTOP || kind == KIND_COMPUTER)
                value |= SFGAO_FILESYSANCESTOR | SFGAO_STORAGEANCESTOR;
            if (kind == KIND_DESKTOP)
                value |= SFGAO_FILESYSTEM;
            if (flags & SHGFI_ATTR_SPECIFIED)
                value &= info->dwAttributes;
            info->dwAttributes = value;
        }
        return result;
    }
    if (flags & SHGFI_DISPLAYNAME) {
        if (is_root(full)) {
            _snwprintf(info->szDisplayName, MAX_PATH, L"Local Disk (%lc:)", full[0]);
        } else {
            SIZE_T length = wcslen(full);
            if (length > 3 && full[length - 1] == L'\\')
                full[--length] = 0;
            LPCWSTR slash = wcsrchr(full, L'\\');
            wcscpy(info->szDisplayName, slash ? slash + 1 : full);
            if (!(attributes & FILE_ATTRIBUTE_DIRECTORY))
                ShDisplayFileName(info->szDisplayName);
        }
    }
    if (flags & SHGFI_TYPENAME)
        type_name(full, attributes, info->szTypeName);
    if (flags & SHGFI_ATTRIBUTES) {
        SFGAOF value = missing ? 0 : ShAttributesFromFile(attributes);
        if (flags & SHGFI_ATTR_SPECIFIED)
            value &= info->dwAttributes;
        info->dwAttributes = value;
    }
    return result;
}

SHSTDAPI DWORD_PTR WINAPI SHGetFileInfoA(LPCSTR path, DWORD attributes, SHFILEINFOA *info, UINT size, UINT flags)
{
    SHFILEINFOW wide = {};
    LPWSTR wide_path = (flags & SHGFI_PIDL) ? (LPWSTR)path : ShWiden(path);
    if (!wide_path)
        return 0;
    if (info && size >= sizeof(*info))
        wide.dwAttributes = info->dwAttributes;
    DWORD_PTR result = SHGetFileInfoW(wide_path, attributes, info ? &wide : nullptr, sizeof(wide), flags);
    if (!(flags & SHGFI_PIDL))
        ShFree(wide_path);
    if (info && size >= sizeof(*info) && !(flags & SHGFI_EXETYPE)) {
        info->hIcon = wide.hIcon;
        info->iIcon = wide.iIcon;
        info->dwAttributes = wide.dwAttributes;
        WideCharToMultiByte(CP_ACP, 0, wide.szDisplayName, -1, info->szDisplayName, MAX_PATH, nullptr, nullptr);
        WideCharToMultiByte(CP_ACP, 0, wide.szTypeName, -1, info->szTypeName, 80, nullptr, nullptr);
    }
    return result;
}

SHSTDAPI HRESULT WINAPI SHGetLocalizedName(PCWSTR path, PWSTR module, UINT chars, int *id)
{
    if (!path || !*path || !module || !chars || !id)
        return E_INVALIDARG;

    WCHAR full[MAX_PATH], ini[MAX_PATH], entry[MAX_PATH * 2];
    DWORD len = GetFullPathNameW(path, RTL_NUMBER_OF(full), full, nullptr);
    if (!len)
        return HRESULT_FROM_WIN32(GetLastError());
    if (len >= RTL_NUMBER_OF(full))
        return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
    DWORD attributes = GetFileAttributesW(full);
    if (attributes == INVALID_FILE_ATTRIBUTES)
        return HRESULT_FROM_WIN32(GetLastError());

    DWORD read = 0;
    if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
        const WCHAR *suffix = full[len - 1] == L'\\' ? L"desktop.ini" : L"\\desktop.ini";
        if (len + wcslen(suffix) < RTL_NUMBER_OF(ini)) {
            wcscpy(ini, full);
            wcscat(ini, suffix);
            read = GetPrivateProfileStringW(L".ShellClassInfo", L"LocalizedResourceName", L"", entry,
                                            RTL_NUMBER_OF(entry), ini);
        }
        if (len > 3 && full[len - 1] == L'\\')
            full[--len] = 0;
    }
    if (!read) {
        const WCHAR *name = wcsrchr(full, L'\\');
        if (name && name[1]) {
            name++;
            SIZE_T parent = name - full;
            if (parent + RTL_NUMBER_OF(L"desktop.ini") <= RTL_NUMBER_OF(ini)) {
                memcpy(ini, full, parent * sizeof(WCHAR));
                wcscpy(ini + parent, L"desktop.ini");
                read = GetPrivateProfileStringW(L"LocalizedFileNames", name, L"", entry,
                                                RTL_NUMBER_OF(entry), ini);
            }
        }
    }
    if (!read || read == RTL_NUMBER_OF(entry) - 1 || entry[0] != L'@')
        return HRESULT_FROM_WIN32(ERROR_RESOURCE_NAME_NOT_FOUND);

    /* The INI stores an indirect string (@module,-id), not the localized text. */
    WCHAR *comma = wcsrchr(entry, L',');
    if (!comma || comma <= entry + 1 || comma[1] != L'-' || !comma[2])
        return HRESULT_FROM_WIN32(ERROR_RESOURCE_NAME_NOT_FOUND);
    unsigned number = 0;
    for (const WCHAR *p = comma + 2; *p; p++) {
        if (*p < L'0' || *p > L'9' || number > (0x7fffffffU - (*p - L'0')) / 10)
            return HRESULT_FROM_WIN32(ERROR_RESOURCE_NAME_NOT_FOUND);
        number = number * 10 + (*p - L'0');
    }
    SIZE_T module_len = comma - (entry + 1);
    if (module_len >= chars)
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    memcpy(module, entry + 1, module_len * sizeof(WCHAR));
    module[module_len] = 0;
    *id = (int)number;
    return S_OK;
}

/* No Windows recycle-bin provider exists. In particular, do not empty any
 * host trash or report that discarded user files were deleted. */
DECLSPEC_EXPORT HRESULT WINAPI SHEmptyRecycleBinW(HWND owner, LPCWSTR root, DWORD flags)
{
    return flags & ~7u ? E_INVALIDARG : E_NOTIMPL;
}
DECLSPEC_EXPORT HRESULT WINAPI SHEmptyRecycleBinA(HWND owner, LPCSTR root, DWORD flags)
{
    return flags & ~7u ? E_INVALIDARG : E_NOTIMPL;
}

/* shellapi.h packs it to a byte on x86. */
#ifndef _WIN64
#pragma pack(push, 1)
#endif
typedef struct _SHQUERYRBINFO {
    DWORD cbSize;
    __int64 i64Size;
    __int64 i64NumItems;
} SHQUERYRBINFO;
#ifndef _WIN64
#pragma pack(pop)
#endif

SHSTDAPI HRESULT WINAPI SHQueryRecycleBinW(LPCWSTR root, SHQUERYRBINFO *info)
{
    if (!info || info->cbSize != sizeof(*info))
        return E_INVALIDARG;
    info->i64Size = 0;
    info->i64NumItems = 0;
    return S_OK;
}

SHSTDAPI HRESULT WINAPI SHQueryRecycleBinA(LPCSTR root, SHQUERYRBINFO *info)
{
    return SHQueryRecycleBinW(nullptr, info);
}

SHSTDAPI BOOL WINAPI SHGetDiskFreeSpaceExW(
  LPCWSTR dir, PULARGE_INTEGER avail, PULARGE_INTEGER total,
  PULARGE_INTEGER free_bytes)
{
  return GetDiskFreeSpaceExW(dir, avail, total, free_bytes);
}

SHSTDAPI BOOL WINAPI SHGetDiskFreeSpaceExA(
  LPCSTR dir, PULARGE_INTEGER avail, PULARGE_INTEGER total,
  PULARGE_INTEGER free_bytes)
{
  return GetDiskFreeSpaceExA(dir, avail, total, free_bytes);
}

SHSTDAPI BOOL WINAPI SHGetDiskFreeSpaceA(
  LPCSTR dir, PULARGE_INTEGER avail, PULARGE_INTEGER total,
  PULARGE_INTEGER free_bytes)
{
  return GetDiskFreeSpaceExA(dir, avail, total, free_bytes);
}

SHSTDAPI DWORD WINAPI DoEnvironmentSubstW(LPWSTR src, UINT chars)
{
  if (!src || !chars) {
    return MAKELONG(chars, FALSE);
  }

  LPWSTR tmp = ShAlloc(chars * sizeof(WCHAR));
  if (!tmp) {
    return MAKELONG(chars, FALSE);
  }

  DWORD need = ExpandEnvironmentStringsW(src, tmp, chars);
  if (!need || need > chars) {
    ShFree(tmp);
    return MAKELONG(chars, FALSE);
  }

  memcpy(src, tmp, need * sizeof(WCHAR));
  ShFree(tmp);
  return MAKELONG(need, TRUE);
}

SHSTDAPI DWORD WINAPI DoEnvironmentSubstA(LPSTR src, UINT chars)
{
  if (!src || !chars) {
    return MAKELONG(chars, FALSE);
  }

  LPSTR tmp = ShAlloc(chars);
  if (!tmp) {
    return MAKELONG(chars, FALSE);
  }

  DWORD need = ExpandEnvironmentStringsA(src, tmp, chars);
  if (!need || need > chars) {
    ShFree(tmp);
    return MAKELONG(chars, FALSE);
  }

  memcpy(src, tmp, need);
  ShFree(tmp);
  return MAKELONG(need, TRUE);
}

SHSTDAPI int WINAPI DriveType(int drive)
{
  if (drive < 0 || drive > 25) {
    return DRIVE_NO_ROOT_DIR;
  }

  WCHAR root[4] = {(WCHAR)(L'A' + drive), L':', L'\\', 0};
  return (int)GetDriveTypeW(root);
}

SHSTDAPI int WINAPI RealDriveType(int drive, BOOL hit_net)
{
  return DriveType(drive);
}

SHSTDAPI HRESULT WINAPI SHGetDriveMedia(PCWSTR drive, DWORD *content)
{
  if (!drive || !content) {
    return E_INVALIDARG;
  }

  UINT type = GetDriveTypeW(drive);
  switch (type) {
    case DRIVE_FIXED:
    case DRIVE_REMOVABLE:
    case DRIVE_RAMDISK:
      *content = 0x00000001u;
      return S_OK;
    case DRIVE_CDROM:
      *content = 0x00000004u;
      return S_OK;
    case DRIVE_REMOTE:
      *content = 0x00000001u;
      return S_OK;
    default:
      *content = 0;
      return HRESULT_FROM_WIN32(ERROR_NOT_READY);
  }
}

SHSTDAPI HRESULT WINAPI SHPathPrepareForWriteW(
  HWND hwnd, IUnknown *enable_modeless, LPCWSTR path, DWORD flags)
{
  if (!path || !path[0]) {
    return E_INVALIDARG;
  }

  DWORD attr = GetFileAttributesW(path);
  if (attr != INVALID_FILE_ATTRIBUTES) {
    return S_OK;
  }

  if (flags & 0x00000001u) {
    int err = SHCreateDirectoryExW(hwnd, path, nullptr);
    if (err == ERROR_SUCCESS || err == ERROR_ALREADY_EXISTS) {
      return S_OK;
    }
    return HRESULT_FROM_WIN32((DWORD)err);
  }

  return HRESULT_FROM_WIN32(GetLastError());
}

SHSTDAPI HRESULT WINAPI SHPathPrepareForWriteA(
  HWND hwnd, IUnknown *enable_modeless, LPCSTR path, DWORD flags)
{
  LPWSTR wide = ShWiden(path);
  if (path && !wide) {
    return E_OUTOFMEMORY;
  }

  HRESULT hr = SHPathPrepareForWriteW(hwnd, enable_modeless, wide, flags);
  ShFree(wide);
  return hr;
}

SHSTDAPI HRESULT WINAPI SHIsFileAvailableOffline(
  PCWSTR path, DWORD *status)
{
  if (!path) {
    return E_INVALIDARG;
  }

  if (status) {
    *status = 0;
  }

  DWORD attr = GetFileAttributesW(path);
  if (attr == INVALID_FILE_ATTRIBUTES) {
    return HRESULT_FROM_WIN32(GetLastError());
  }

  return S_OK;
}

SHSTDAPI BOOL WINAPI Win32DeleteFile(PCWSTR path)
{
  if (!path || !path[0]) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  BOOL ok = DeleteFileW(path);
  if (ok) {
    SHChangeNotify(SHCNE_DELETE, SHCNF_PATHW, path, nullptr);
  }
  return ok;
}

SHSTDAPI BOOL WINAPI Win32CreateDirectory(
  PCWSTR path, LPSECURITY_ATTRIBUTES sa)
{
  if (!path || !path[0]) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  BOOL ok = CreateDirectoryW(path, sa);
  if (ok) {
    SHChangeNotify(SHCNE_MKDIR, SHCNF_PATHW, path, nullptr);
  }
  return ok;
}

SHSTDAPI HRESULT WINAPI StgMakeUniqueName(
  IStorage *parent, PCWSTR file_spec, DWORD grf_mode, REFIID riid, void **ppv)
{
  if (!ppv) {
    return E_POINTER;
  }
  *ppv = nullptr;
  if (!parent || !file_spec || !file_spec[0] || !riid) {
    return E_INVALIDARG;
  }

  BOOL want_stream = IsEqualIID(riid, &IID_IStream);
  BOOL want_storage = IsEqualIID(riid, &IID_IStorage);
  if (!want_stream && !want_storage) {
    return E_NOINTERFACE;
  }

  WCHAR name[64];
  lstrcpynW(name, file_spec, 32);
  for (UINT i = 0; i < 1000; i++) {
    WCHAR cand[64];
    if (i == 0) {
      lstrcpynW(cand, name, 32);
    }
    else {
      _snwprintf(cand, 32, L"%ls (%u)", name, i + 1);
      cand[31] = 0;
    }

    HRESULT hr;
    if (want_stream) {
      IStream *stm = nullptr;
      hr = parent->lpVtbl->CreateStream(parent, cand, grf_mode, 0, 0, &stm);
      if (SUCCEEDED(hr)) {
        *ppv = stm;
        return S_OK;
      }
    }
    else {
      IStorage *stg = nullptr;
      hr = parent->lpVtbl->CreateStorage(parent, cand, grf_mode, 0, 0, &stg);
      if (SUCCEEDED(hr)) {
        *ppv = stg;
        return S_OK;
      }
    }

    if (hr != STG_E_FILEALREADYEXISTS) {
      return hr;
    }
  }

  return STG_E_FILEALREADYEXISTS;
}

SHSTDAPI DWORD WINAPI SheChangeDirA(LPSTR path)
{
  if (!path || !path[0]) {
    return ERROR_INVALID_PARAMETER;
  }

  return SetCurrentDirectoryA(path) ? ERROR_SUCCESS : GetLastError();
}

SHSTDAPI DWORD WINAPI SheChangeDirExW(LPWSTR path)
{
  if (!path || !path[0]) {
    return ERROR_INVALID_PARAMETER;
  }

  if (!SetCurrentDirectoryW(path)) {
    return GetLastError();
  }

  WCHAR full[MAX_PATH];
  DWORD n = GetCurrentDirectoryW(MAX_PATH, full);
  if (n >= 2 && full[1] == L':') {
    WCHAR env_name[4] = {L'=', full[0], L':', 0};
    SetEnvironmentVariableW(env_name, full);
  }
  return ERROR_SUCCESS;
}

SHSTDAPI DWORD WINAPI SheGetDirA(DWORD drive, LPSTR buffer)
{
  if (!buffer) {
    return ERROR_INVALID_PARAMETER;
  }

  if (drive == 0) {
    return GetCurrentDirectoryA(MAX_PATH, buffer) ? ERROR_SUCCESS
                                                  : GetLastError();
  }

  if (drive > 26) {
    return ERROR_INVALID_DRIVE;
  }

  CHAR env_name[4] = {'=', (CHAR)('A' + drive - 1), ':', 0};
  DWORD n = GetEnvironmentVariableA(env_name, buffer, MAX_PATH);
  if (n && n < MAX_PATH) {
    return ERROR_SUCCESS;
  }

  buffer[0] = (CHAR)('A' + drive - 1);
  buffer[1] = ':';
  buffer[2] = '\\';
  buffer[3] = 0;
  return ERROR_SUCCESS;
}

SHSTDAPI DWORD WINAPI SheSetCurDrive(DWORD drive)
{
  if (drive > 25) {
    return ERROR_INVALID_DRIVE;
  }

  WCHAR dir[MAX_PATH];
  WCHAR env_name[4] = {L'=', (WCHAR)(L'A' + drive), L':', 0};
  DWORD n = GetEnvironmentVariableW(env_name, dir, MAX_PATH);
  if (!n || n >= MAX_PATH) {
    dir[0] = (WCHAR)(L'A' + drive);
    dir[1] = L':';
    dir[2] = L'\\';
    dir[3] = 0;
  }

  return SetCurrentDirectoryW(dir) ? ERROR_SUCCESS : GetLastError();
}

SHSTDAPI HRESULT WINAPI SHUpdateRecycleBinIcon(void)
{
  PIDLIST_ABSOLUTE pidl = nullptr;
  if (SUCCEEDED(SHGetSpecialFolderLocation(nullptr, CSIDL_BITBUCKET, &pidl)) &&
      pidl) {
    SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_IDLIST, pidl, nullptr);
    ILFree(pidl);
  }
  return S_OK;
}

SHSTDAPI UINT WINAPI CallFileCopyHook(
  HWND hwnd, UINT func, UINT flags, PCWSTR src_file, DWORD src_att,
  PCWSTR dst_file, DWORD dst_att, DWORD reserved)
{
  if (!src_file || !src_file[0]) {
    return IDYES;
  }

  HKEY handlers = nullptr;
  if (RegOpenKeyExW(
        HKEY_CLASSES_ROOT, L"Directory\\shellex\\CopyHookHandlers", 0,
        KEY_ENUMERATE_SUB_KEYS, &handlers) != ERROR_SUCCESS) {
    return IDYES;
  }

  WCHAR sub[128];
  DWORD idx = 0;
  UINT verdict = IDYES;
  while (verdict == IDYES) {
    DWORD sub_len = RTL_NUMBER_OF(sub);
    if (RegEnumKeyExW(
          handlers, idx++, sub, &sub_len, nullptr, nullptr, nullptr, nullptr) !=
        ERROR_SUCCESS) {
      break;
    }

    WCHAR clsid_str[64];
    DWORD bytes = sizeof(clsid_str);
    if (RegGetValueW(
          handlers, sub, nullptr, RRF_RT_REG_SZ, nullptr, clsid_str, &bytes) !=
        ERROR_SUCCESS) {
      continue;
    }

    CLSID clsid;
    if (FAILED(CLSIDFromString(clsid_str, &clsid))) {
      continue;
    }

    static const GUID iid_copy_hook_w = {
      0x000214fc, 0x0000, 0x0000,
      {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
    typedef struct _COPY_HOOK_VTBL {
      HRESULT(STDMETHODCALLTYPE *QueryInterface)(void *, REFIID, void **);
      ULONG(STDMETHODCALLTYPE *AddRef)(void *);
      ULONG(STDMETHODCALLTYPE *Release)(void *);
      UINT(STDMETHODCALLTYPE *CopyCallback)(
        void *, HWND, UINT, UINT, PCWSTR, DWORD, PCWSTR, DWORD);
    } COPY_HOOK_VTBL;
    typedef struct _COPY_HOOK_OBJ {
      const COPY_HOOK_VTBL *lpVtbl;
    } COPY_HOOK_OBJ;

    COPY_HOOK_OBJ *hook = nullptr;
    if (SUCCEEDED(CoCreateInstance(
          &clsid, nullptr, CLSCTX_INPROC_SERVER, &iid_copy_hook_w,
          (void **)&hook)) &&
        hook) {
      UINT res = hook->lpVtbl->CopyCallback(
        hook, hwnd, func, flags, src_file, src_att, dst_file, dst_att);
      hook->lpVtbl->Release(hook);
      if (res != IDYES) {
        verdict = res;
      }
    }
  }

  RegCloseKey(handlers);
  return verdict;
}

SHSTDAPI UINT WINAPI SHELL32_CallFileCopyHooks(
  HWND hwnd, UINT func, UINT flags, PCWSTR src_file, DWORD src_att,
  PCWSTR dst_file, DWORD dst_att)
{
  return CallFileCopyHook(
    hwnd, func, flags, src_file, src_att, dst_file, dst_att, 0);
}
