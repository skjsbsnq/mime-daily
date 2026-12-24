/* PathResolve: finds a program or file from a bare name, a relative path or a quoted path. */
#include "shell32_private.h"
#include <mime/win32/shlwapi.h>

#define PRF_VERIFYEXISTS 0x0001
#define PRF_TRYPROGRAMEXTENSIONS 0x0003
#define PRF_FIRSTDIRDEF 0x0004
#define PRF_DONTFINDLNK 0x0008
#define PRF_REQUIREABSOLUTE 0x0010

/* the extensions to try, all of them or all but .lnk. */
#define RESOLVE_ALL_EXTENSIONS 0x3F
#define RESOLVE_NO_LNK 0x0F

static BOOL resolve_is_absolute(LPCWSTR path)
{
    return PathIsUNCW(path) || (PathGetDriveNumberW(path) != -1 && path[2] == L'\\');
}

/* a path without a drive takes the root of the directory, else the root of the windows directory. */
static void resolve_qualify(LPWSTR path, LPCWSTR directory, BOOL keep_dot)
{
    WCHAR source[MAX_PATH], root[MAX_PATH];
    if (wcslen(path) >= MAX_PATH)
        return;
    wcscpy(source, path);
    for (LPWSTR s = source; *s; s++)
        if (*s == L'/')
            *s = L'\\';
    LPCWSTR in = source;
    LPCWSTR server = nullptr;
    if (PathIsUNCEx(source, &server)) {
        in = server;
        SIZE_T prefix = (SIZE_T)(server - source);
        memcpy(path, source, prefix * sizeof(WCHAR));
        path[prefix] = 0;
    } else {
        int drive = PathGetDriveNumberW(source);
        if (drive != -1) {
            PathBuildRootW(root, drive);
            in = source + 2;
            if (*in == L'\\')
                in++;
        } else {
            if (!directory || wcslen(directory) >= MAX_PATH) {
                root[0] = 0;
                UINT n = GetWindowsDirectoryW(root, MAX_PATH);
                if (!n || n >= MAX_PATH)
                    return;
                PathStripToRootW(root);
            } else {
                wcscpy(root, directory);
            }
            if (source[0] == L'\\')
                PathStripToRootW(root);
        }
        wcscpy(path, root);
    }
    LPWSTR end = path + wcslen(path);
    LPWSTR limit = path + MAX_PATH;
    while (*in) {
        if (end >= limit)
            break;
        if (in[0] == L'.' && (in[1] == 0 || in[1] == L'\\')) {
            /* the current directory. */
        } else if (in[0] == L'.' && in[1] == L'.' && (in[2] == 0 || in[2] == L'\\')) {
            *end = 0;
            PathRemoveFileSpecW(path);
            end = path + wcslen(path);
        } else {
            if (end > path && end[-1] != L'\\')
                *end++ = L'\\';
            while (*in && *in != L'\\' && end < limit)
                *end++ = *in++;
        }
        while (*in && *in != L'\\')
            in++;
        if (*in)
            in++;
    }
    if (end >= limit)
        end = limit - 1;
    *end = 0;
    PathRemoveBackslashW(path);
    if (!keep_dot && path[0]) {
        SIZE_T length = wcslen(path);
        if (path[length - 1] == L'.')
            path[length - 1] = 0;
    }
}

static BOOL resolve_extensions(LPWSTR path, LPCWSTR *directories, BOOL search, DWORD which)
{
    if (*PathFindExtensionW(path))
        return FALSE;
    return search ? PathFindOnPathExW(path, directories, which) : PathFileExistsDefExtW(path, which);
}

static BOOL resolve_make_absolute(LPWSTR path)
{
    WCHAR current[MAX_PATH];
    DWORD n = GetCurrentDirectoryW(MAX_PATH, current);
    return n && n < MAX_PATH && SUCCEEDED(PathCchCombine(path, MAX_PATH, current, path));
}

SHSTDAPI BOOL WINAPI PathResolve(LPWSTR path, LPCWSTR *directories, UINT flags)
{
    DWORD which = flags & PRF_DONTFINDLNK ? RESOLVE_NO_LNK : RESOLVE_ALL_EXTENSIONS;
    BOOL verify = flags & PRF_VERIFYEXISTS;
    LPCWSTR first = (flags & PRF_FIRSTDIRDEF) && directories ? directories[0] : nullptr;
    if (verify)
        SetLastError(ERROR_FILE_NOT_FOUND);
    PathUnquoteSpacesW(path);
    if (PathIsRootW(path)) {
        if (!PathIsUNCServerW(path) && !PathIsUNCServerShareW(path) && path[0] == L'\\' && !path[1])
            resolve_qualify(path, first, FALSE);
        return !verify || PathFileExistsAndAttributesW(path, nullptr);
    }
    if (PathIsFileSpecW(path)) {
        if ((flags & PRF_TRYPROGRAMEXTENSIONS) && resolve_extensions(path, directories, TRUE, which))
            return TRUE;
        if (!PathFindOnPathW(path, directories))
            return FALSE;
        if (!(flags & PRF_REQUIREABSOLUTE) || resolve_is_absolute(path))
            return TRUE;
        return resolve_make_absolute(path) && PathFileExistsAndAttributesW(path, nullptr);
    }
    if (PathIsURLW(path))
        return FALSE;
    resolve_qualify(path, first, TRUE);
    if (!verify)
        return TRUE;
    BOOL found = ((flags & PRF_TRYPROGRAMEXTENSIONS) && resolve_extensions(path, directories, FALSE, which)) ||
                 PathFileExistsAndAttributesW(path, nullptr);
    if (found && (flags & PRF_REQUIREABSOLUTE) && !resolve_is_absolute(path))
        return resolve_make_absolute(path) && PathFileExistsAndAttributesW(path, nullptr);
    return found;
}

SHSTDAPI BOOL WINAPI PathIsExe(PCWSTR path)
{
  if (!path) {
    return FALSE;
  }

  LPCWSTR ext = PathFindExtensionW(path);
  if (!ext || !ext[0]) {
    return FALSE;
  }

  return _wcsicmp(ext, L".exe") == 0 || _wcsicmp(ext, L".bat") == 0 ||
         _wcsicmp(ext, L".cmd") == 0 || _wcsicmp(ext, L".com") == 0 ||
         _wcsicmp(ext, L".pif") == 0 || _wcsicmp(ext, L".scr") == 0;
}

SHSTDAPI BOOL WINAPI PathIsSlowW(LPCWSTR file, DWORD attr)
{
  if (!file || !file[0]) {
    return FALSE;
  }

  if (file[0] == L'\\' && file[1] == L'\\') {
    return TRUE;
  }

  if (file[1] == L':') {
    WCHAR root[4] = {file[0], L':', L'\\', 0};
    return GetDriveTypeW(root) == DRIVE_REMOTE;
  }

  return FALSE;
}

SHSTDAPI BOOL WINAPI PathIsSlowA(LPCSTR file, DWORD attr)
{
  if (!file || !file[0]) {
    return FALSE;
  }

  WCHAR wide[MAX_PATH];
  int len = MultiByteToWideChar(CP_ACP, 0, file, -1, wide, MAX_PATH);
  if (len > 0) {
    return PathIsSlowW(wide, attr);
  }

  LPWSTR heap = ShWiden(file);
  if (!heap) {
    return FALSE;
  }

  BOOL slow = PathIsSlowW(heap, attr);
  ShFree(heap);
  return slow;
}

SHSTDAPI void WINAPI PathQualify(LPWSTR path)
{
  if (!path || !path[0]) {
    return;
  }

  WCHAR cwd[MAX_PATH];
  DWORD n = GetCurrentDirectoryW(MAX_PATH, cwd);
  resolve_qualify(path, (n && n < MAX_PATH) ? cwd : nullptr, TRUE);
}

SHSTDAPI void WINAPI PathGetShortPath(LPWSTR path)
{
  if (!path || !path[0]) {
    return;
  }

  WCHAR tmp[MAX_PATH];
  DWORD n = GetShortPathNameW(path, tmp, MAX_PATH);
  if (n && n < MAX_PATH) {
    memcpy(path, tmp, (n + 1) * sizeof(WCHAR));
  }
}

SHSTDAPI BOOL WINAPI PathYetAnotherMakeUniqueName(
  PWSTR unique_name, PCWSTR path, PCWSTR short_name, PCWSTR file_spec)
{
  if (!unique_name || !path) {
    return FALSE;
  }

  PCWSTR name = (file_spec && file_spec[0]) ? file_spec : short_name;
  if (!name || !name[0]) {
    return FALSE;
  }

  WCHAR clean[MAX_PATH];
  lstrcpynW(clean, name, MAX_PATH);
  PathCleanupSpec(path, clean);
  if (!clean[0]) {
    return FALSE;
  }

  WCHAR candidate[MAX_PATH];
  if (FAILED(PathCchCombine(candidate, MAX_PATH, path, clean))) {
    return FALSE;
  }

  if (GetFileAttributesW(candidate) == INVALID_FILE_ATTRIBUTES) {
    lstrcpynW(unique_name, candidate, MAX_PATH);
    return TRUE;
  }

  PCWSTR ext = PathFindExtensionW(clean);
  SIZE_T stem_len = (SIZE_T)(ext - clean);
  WCHAR stem[MAX_PATH];
  if (stem_len >= MAX_PATH) {
    stem_len = MAX_PATH - 1;
  }
  memcpy(stem, clean, stem_len * sizeof(WCHAR));
  stem[stem_len] = 0;

  for (UINT i = 2; i < 10000; i++) {
    WCHAR numbered[MAX_PATH];
    _snwprintf(numbered, MAX_PATH, L"%ls (%u)%ls", stem, i, ext);
    numbered[MAX_PATH - 1] = 0;

    if (FAILED(PathCchCombine(candidate, MAX_PATH, path, numbered))) {
      return FALSE;
    }

    if (GetFileAttributesW(candidate) == INVALID_FILE_ATTRIBUTES) {
      lstrcpynW(unique_name, candidate, MAX_PATH);
      return TRUE;
    }
  }

  return FALSE;
}

SHSTDAPI void WINAPI CheckEscapesW(LPWSTR file, DWORD max_chars)
{
  if (!file || !file[0] || max_chars < 4) {
    return;
  }

  if (file[0] == L'"') {
    return;
  }

  BOOL need = FALSE;
  SIZE_T len = 0;
  for (; file[len]; len++) {
    WCHAR ch = file[len];
    if (ch == L' ' || ch == L',' || ch == L';' || ch == L'^' || ch == L'"') {
      need = TRUE;
    }
  }

  if (!need || len + 3 > max_chars) {
    return;
  }

  memmove(file + 1, file, len * sizeof(WCHAR));
  file[0] = L'"';
  file[len + 1] = L'"';
  file[len + 2] = 0;
}

SHSTDAPI BOOL WINAPI IsLFNDriveW(LPCWSTR path)
{
  WCHAR root[MAX_PATH];
  if (path && path[0]) {
    lstrcpynW(root, path, MAX_PATH);
    PathStripToRootW(root);
    PathAddBackslashW(root);
  }
  else {
    DWORD n = GetCurrentDirectoryW(MAX_PATH, root);
    if (!n || n >= MAX_PATH) {
      return TRUE;
    }
    PathStripToRootW(root);
    PathAddBackslashW(root);
  }

  DWORD max_comp = 0;
  if (!GetVolumeInformationW(
        root, nullptr, 0, nullptr, &max_comp, nullptr, nullptr, 0)) {
    return TRUE;
  }

  return max_comp > 12;
}

SHSTDAPI BOOL WINAPI IsLFNDriveA(LPCSTR path)
{
  if (!path || !path[0]) {
    return IsLFNDriveW(nullptr);
  }

  WCHAR wide[MAX_PATH];
  if (MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH) > 0) {
    return IsLFNDriveW(wide);
  }

  LPWSTR heap = ShWiden(path);
  if (!heap) {
    return FALSE;
  }

  BOOL res = IsLFNDriveW(heap);
  ShFree(heap);
  return res;
}

SHSTDAPI int WINAPI IsNetDrive(int drive)
{
  if (drive < 0 || drive > 25) {
    return 0;
  }

  WCHAR root[4] = {(WCHAR)(L'A' + drive), L':', L'\\', 0};
  return GetDriveTypeW(root) == DRIVE_REMOTE ? 1 : 0;
}

SHSTDAPI BOOL WINAPI SHValidateUNC(HWND owner, PWSTR file, UINT flags)
{
  if (!file || !PathIsUNCW(file)) {
    SetLastError(ERROR_BAD_NETPATH);
    return FALSE;
  }

  if (flags & 0x0004u) {
    return TRUE;
  }

  DWORD attr = GetFileAttributesW(file);
  if (attr != INVALID_FILE_ATTRIBUTES) {
    return TRUE;
  }

  if (GetLastError() == ERROR_FILE_NOT_FOUND ||
      GetLastError() == ERROR_PATH_NOT_FOUND) {
    return FALSE;
  }

  return FALSE;
}

SHSTDAPI LPSTR WINAPI StrRStrA(LPCSTR source, LPCSTR last, LPCSTR search)
{
  if (!source || !search || !search[0]) {
    return nullptr;
  }

  SIZE_T srch_len = strlen(search);
  LPCSTR end = last ? last : source + strlen(source);
  if (end < source || (SIZE_T)(end - source) < srch_len) {
    return nullptr;
  }

  for (LPCSTR p = end - srch_len;; p--) {
    if (memcmp(p, search, srch_len) == 0) {
      return (LPSTR)p;
    }
    if (p == source) {
      break;
    }
  }

  return nullptr;
}

SHSTDAPI LPWSTR WINAPI StrRStrW(LPCWSTR source, LPCWSTR last, LPCWSTR search)
{
  if (!source || !search || !search[0]) {
    return nullptr;
  }

  SIZE_T srch_len = wcslen(search);
  LPCWSTR end = last ? last : source + wcslen(source);
  if (end < source || (SIZE_T)(end - source) < srch_len) {
    return nullptr;
  }

  for (LPCWSTR p = end - srch_len;; p--) {
    if (memcmp(p, search, srch_len * sizeof(WCHAR)) == 0) {
      return (LPWSTR)p;
    }
    if (p == source) {
      break;
    }
  }

  return nullptr;
}
