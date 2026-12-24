/*
 * special and known folders, and item id lists.
 *
 * like windows, a user folder's path comes from the user's User Shell Folders key when set, else from its default
 * under the profile. common folders read the same key in HKLM.
 *
 * item id lists live in pidl.c: the desktop is the empty list, a file system object is the items of its path below
 * "This PC", and a virtual folder is one item naming its class.
 */
#include "shell32_private.h"
#include <mime/win32/shlwapi.h>

typedef struct _SH_FOLDER {
    int Csidl;
    const GUID *Id;
    /* the User Shell Folders value that overrides the default, or NULL. */
    LPCWSTR Value;
    BOOL Common;
    /* NULL for a virtual folder without a path. */
    LPCWSTR Default;
    /* the value of the machine's CurrentVersion key that holds the path, or NULL. */
    LPCWSTR Machine;
} SH_FOLDER;

#define NO_CSIDL -1

static const SH_FOLDER g_folders[] = {
    {CSIDL_DESKTOP, &FOLDERID_Desktop, L"Desktop", FALSE, L"%USERPROFILE%\\Desktop"},
    {CSIDL_DESKTOPDIRECTORY, &FOLDERID_Desktop, L"Desktop", FALSE, L"%USERPROFILE%\\Desktop"},
    {CSIDL_PROGRAMS, &FOLDERID_Programs, L"Programs", FALSE,
     L"%USERPROFILE%\\AppData\\Roaming\\Microsoft\\Windows\\Start Menu\\Programs"},
    {CSIDL_PERSONAL, &FOLDERID_Documents, L"Personal", FALSE, L"%USERPROFILE%\\Documents"},
    {CSIDL_FAVORITES, &FOLDERID_Favorites, L"Favorites", FALSE, L"%USERPROFILE%\\Favorites"},
    {CSIDL_STARTUP, &FOLDERID_Startup, L"Startup", FALSE,
     L"%USERPROFILE%\\AppData\\Roaming\\Microsoft\\Windows\\Start Menu\\Programs\\Startup"},
    {CSIDL_RECENT, &FOLDERID_Recent, L"Recent", FALSE, L"%USERPROFILE%\\AppData\\Roaming\\Microsoft\\Windows\\Recent"},
    {CSIDL_SENDTO, &FOLDERID_SendTo, L"SendTo", FALSE, L"%USERPROFILE%\\AppData\\Roaming\\Microsoft\\Windows\\SendTo"},
    {CSIDL_STARTMENU, &FOLDERID_StartMenu, L"Start Menu", FALSE,
     L"%USERPROFILE%\\AppData\\Roaming\\Microsoft\\Windows\\Start Menu"},
    {CSIDL_MYMUSIC, &FOLDERID_Music, L"My Music", FALSE, L"%USERPROFILE%\\Music"},
    {CSIDL_MYVIDEO, &FOLDERID_Videos, L"My Video", FALSE, L"%USERPROFILE%\\Videos"},
    {CSIDL_FONTS, &FOLDERID_Fonts, nullptr, FALSE, L"%SystemRoot%\\Fonts"},
    {CSIDL_TEMPLATES, &FOLDERID_Templates, L"Templates", FALSE,
     L"%USERPROFILE%\\AppData\\Roaming\\Microsoft\\Windows\\Templates"},
    {CSIDL_COMMON_STARTMENU, &FOLDERID_CommonStartMenu, L"Common Start Menu", TRUE,
     L"%ProgramData%\\Microsoft\\Windows\\Start Menu"},
    {CSIDL_COMMON_PROGRAMS, &FOLDERID_CommonPrograms, L"Common Programs", TRUE,
     L"%ProgramData%\\Microsoft\\Windows\\Start Menu\\Programs"},
    {CSIDL_COMMON_STARTUP, &FOLDERID_CommonStartup, L"Common Startup", TRUE,
     L"%ProgramData%\\Microsoft\\Windows\\Start Menu\\Programs\\Startup"},
    {CSIDL_COMMON_DESKTOPDIRECTORY, &FOLDERID_PublicDesktop, L"Common Desktop", TRUE, L"%PUBLIC%\\Desktop"},
    {CSIDL_APPDATA, &FOLDERID_RoamingAppData, L"AppData", FALSE, L"%USERPROFILE%\\AppData\\Roaming"},
    {CSIDL_LOCAL_APPDATA, &FOLDERID_LocalAppData, L"Local AppData", FALSE, L"%USERPROFILE%\\AppData\\Local"},
    {NO_CSIDL, &FOLDERID_LocalAppDataLow, nullptr, FALSE, L"%USERPROFILE%\\AppData\\LocalLow"},
    {NO_CSIDL, &FOLDERID_QuickLaunch, nullptr, FALSE,
     L"%USERPROFILE%\\AppData\\Roaming\\Microsoft\\Internet Explorer\\Quick Launch"},
    {NO_CSIDL, &FOLDERID_ImplicitAppShortcuts, nullptr, FALSE,
     L"%USERPROFILE%\\AppData\\Roaming\\Microsoft\\Internet Explorer\\Quick Launch\\User Pinned\\ImplicitAppShortcuts"},
    {CSIDL_INTERNET_CACHE, &FOLDERID_InternetCache, L"Cache", FALSE,
     L"%USERPROFILE%\\AppData\\Local\\Microsoft\\Windows\\INetCache"},
    {CSIDL_COOKIES, &FOLDERID_Cookies, L"Cookies", FALSE,
     L"%USERPROFILE%\\AppData\\Local\\Microsoft\\Windows\\INetCookies"},
    {CSIDL_HISTORY, &FOLDERID_History, L"History", FALSE,
     L"%USERPROFILE%\\AppData\\Local\\Microsoft\\Windows\\History"},
    {CSIDL_COMMON_APPDATA, &FOLDERID_ProgramData, L"Common AppData", TRUE, L"%ProgramData%"},
    {CSIDL_WINDOWS, &FOLDERID_Windows, nullptr, FALSE, L"%SystemRoot%"},
    {CSIDL_SYSTEM, &FOLDERID_System, nullptr, FALSE, L"%SystemRoot%\\System32"},
    {CSIDL_SYSTEMX86, &FOLDERID_SystemX86, nullptr, FALSE, L"%SystemRoot%\\SysWOW64"},
#ifdef _WIN64
    {CSIDL_PROGRAM_FILES, &FOLDERID_ProgramFiles, nullptr, FALSE, L"%ProgramFiles%", L"ProgramFilesDir"},
#else
    {CSIDL_PROGRAM_FILES, &FOLDERID_ProgramFiles, nullptr, FALSE, L"%ProgramFiles(x86)%", L"ProgramFilesDir"},
#endif
    {NO_CSIDL, &FOLDERID_ProgramFilesX64, nullptr, FALSE, L"%ProgramW6432%", L"ProgramW6432Dir"},
    {CSIDL_PROGRAM_FILESX86, &FOLDERID_ProgramFilesX86, nullptr, FALSE, L"%ProgramFiles(x86)%",
     L"ProgramFilesDir (x86)"},
#ifdef _WIN64
    {CSIDL_PROGRAM_FILES_COMMON, &FOLDERID_ProgramFilesCommon, nullptr, FALSE, L"%CommonProgramFiles%",
     L"CommonFilesDir"},
#else
    {CSIDL_PROGRAM_FILES_COMMON, &FOLDERID_ProgramFilesCommon, nullptr, FALSE, L"%CommonProgramFiles(x86)%",
     L"CommonFilesDir"},
#endif
    {NO_CSIDL, &FOLDERID_ProgramFilesCommonX64, nullptr, FALSE, L"%CommonProgramW6432%", L"CommonW6432Dir"},
    {CSIDL_PROGRAM_FILES_COMMONX86, &FOLDERID_ProgramFilesCommonX86, nullptr, FALSE, L"%CommonProgramFiles(x86)%",
     L"CommonFilesDir (x86)"},
    {CSIDL_MYPICTURES, &FOLDERID_Pictures, L"My Pictures", FALSE, L"%USERPROFILE%\\Pictures"},
    {CSIDL_PROFILE, &FOLDERID_Profile, nullptr, FALSE, L"%USERPROFILE%"},
    {NO_CSIDL, &FOLDERID_UserProfiles, nullptr, FALSE, L"%SystemDrive%\\Users"},
    {NO_CSIDL, &FOLDERID_Public, nullptr, FALSE, L"%PUBLIC%"},
    {CSIDL_COMMON_TEMPLATES, &FOLDERID_CommonTemplates, L"Common Templates", TRUE,
     L"%ProgramData%\\Microsoft\\Windows\\Templates"},
    {CSIDL_COMMON_DOCUMENTS, &FOLDERID_PublicDocuments, L"Common Documents", TRUE, L"%PUBLIC%\\Documents"},
    {NO_CSIDL, &FOLDERID_PublicDownloads, nullptr, FALSE, L"%PUBLIC%\\Downloads"},
    {CSIDL_COMMON_MUSIC, &FOLDERID_PublicMusic, L"CommonMusic", TRUE, L"%PUBLIC%\\Music"},
    {CSIDL_COMMON_PICTURES, &FOLDERID_PublicPictures, L"CommonPictures", TRUE, L"%PUBLIC%\\Pictures"},
    {CSIDL_COMMON_VIDEO, &FOLDERID_PublicVideos, L"CommonVideo", TRUE, L"%PUBLIC%\\Videos"},
    {CSIDL_RESOURCES, &FOLDERID_ResourceDir, nullptr, FALSE, L"%SystemRoot%\\Resources"},
    {CSIDL_CDBURN_AREA, &FOLDERID_CDBurning, L"CD Burning", FALSE,
     L"%USERPROFILE%\\AppData\\Local\\Microsoft\\Windows\\Burn\\Burn"},
    {NO_CSIDL, &FOLDERID_Downloads, L"{374DE290-123F-4565-9164-39C4925E467B}", FALSE, L"%USERPROFILE%\\Downloads"},
    {NO_CSIDL, &FOLDERID_SavedGames, L"{4C5C32FF-BB9D-43B0-B5B4-2D72E54EAAA4}", FALSE,
     L"%USERPROFILE%\\Saved Games"},
    {NO_CSIDL, &FOLDERID_Links, L"{BFB9D5E0-C6A9-404C-B2B2-AE6DB6AF4968}", FALSE, L"%USERPROFILE%\\Links"},
    {CSIDL_DRIVES, &FOLDERID_ComputerFolder, nullptr, FALSE, nullptr},
    {CSIDL_NETWORK, &FOLDERID_NetworkFolder, nullptr, FALSE, nullptr},
    {CSIDL_CONTROLS, &FOLDERID_ControlPanelFolder, nullptr, FALSE, nullptr},
    {CSIDL_PRINTERS, &FOLDERID_PrintersFolder, nullptr, FALSE, nullptr},
    {CSIDL_BITBUCKET, &FOLDERID_RecycleBinFolder, nullptr, FALSE, nullptr},
};

#define SHELL_FOLDERS_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\User Shell Folders"
/* the token value meaning the default user profile. */
#define DEFAULT_USER_TOKEN ((HANDLE)(LONG_PTR)-1)

static const SH_FOLDER *folder_by_csidl(int csidl)
{
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_folders); i++)
        if (g_folders[i].Csidl == csidl)
            return &g_folders[i];
    return nullptr;
}

static const SH_FOLDER *folder_by_id(REFKNOWNFOLDERID id)
{
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_folders); i++)
        if (IsEqualGUID(g_folders[i].Id, id))
            return &g_folders[i];
    return nullptr;
}

LPWSTR ShDuplicate(LPCWSTR text)
{
    SIZE_T bytes = (wcslen(text) + 1) * sizeof(WCHAR);
    LPWSTR copy = ShAlloc(bytes);
    if (copy)
        memcpy(copy, text, bytes);
    return copy;
}

LPWSTR ShWiden(LPCSTR text)
{
    if (!text)
        return nullptr;
    int n = MultiByteToWideChar(CP_ACP, 0, text, -1, nullptr, 0);
    LPWSTR wide = n > 0 ? ShAlloc(n * sizeof(WCHAR)) : nullptr;
    if (wide)
        MultiByteToWideChar(CP_ACP, 0, text, -1, wide, n);
    return wide;
}

/* for the default user, the default profile replaces %USERPROFILE%. */
static BOOL expand(LPCWSTR template, BOOL default_user, LPWSTR out)
{
    WCHAR source[MAX_PATH * 2];
    static const WCHAR profile[] = L"%USERPROFILE%";
    if (default_user && !_wcsnicmp(template, profile, RTL_NUMBER_OF(profile) - 1)) {
        if (wcslen(template) >= MAX_PATH)
            return FALSE;
        _snwprintf(source, RTL_NUMBER_OF(source), L"%%SystemDrive%%\\Users\\Default%ls",
                   template + RTL_NUMBER_OF(profile) - 1);
        source[RTL_NUMBER_OF(source) - 1] = 0;
        template = source;
    }
    DWORD n = ExpandEnvironmentStringsW(template, out, MAX_PATH);
    return n && n <= MAX_PATH && !wcschr(out, L'%');
}

static BOOL read_path(HKEY root, LPCWSTR path, LPCWSTR value, LPWSTR out)
{
    HKEY key;
    if (!value || RegOpenKeyExW(root, path, 0, KEY_READ, &key))
        return FALSE;
    WCHAR raw[MAX_PATH];
    DWORD type, bytes = sizeof(raw) - sizeof(WCHAR);
    LSTATUS status = RegQueryValueExW(key, value, nullptr, &type, (BYTE *)raw, &bytes);
    RegCloseKey(key);
    if (status || (type != REG_SZ && type != REG_EXPAND_SZ) || bytes < 2 * sizeof(WCHAR))
        return FALSE;
    raw[bytes / sizeof(WCHAR)] = 0;
    return expand(raw, FALSE, out);
}

static BOOL read_override(const SH_FOLDER *folder, LPWSTR out)
{
    return read_path(folder->Common ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER, SHELL_FOLDERS_KEY, folder->Value, out);
}

/*
 * windows reads the program folders from the registry and not from the environment, so a program that was handed
 * the variables of a parent of the other kind, or that changed its own, still gets the folders of its own kind.
 */
static BOOL read_machine(const SH_FOLDER *folder, LPWSTR out)
{
    return read_path(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion", folder->Machine, out);
}

static HRESULT create_tree(LPWSTR path)
{
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES)
        return S_OK;
    for (LPWSTR p = wcslen(path) > 3 ? path + 3 : path; *p; p++) {
        if (*p != L'\\')
            continue;
        *p = 0;
        if (!CreateDirectoryW(path, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
            DWORD error = GetLastError();
            *p = L'\\';
            return HRESULT_FROM_WIN32(error);
        }
        *p = L'\\';
    }
    if (!CreateDirectoryW(path, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        return HRESULT_FROM_WIN32(GetLastError());
    return S_OK;
}

/* with KF_FLAG semantics, into a MAX_PATH buffer. */
static HRESULT resolve(const SH_FOLDER *folder, DWORD flags, HANDLE token, LPWSTR out)
{
    out[0] = 0;
    if (!folder->Default)
        return E_FAIL;
    BOOL default_user = token == DEFAULT_USER_TOKEN;
    if ((flags & KF_FLAG_DEFAULT_PATH) || default_user || !read_override(folder, out)) {
        if (!read_machine(folder, out) && !expand(folder->Default, default_user, out)) {
            out[0] = 0;
            return E_FAIL;
        }
    }
    if (flags & KF_FLAG_CREATE)
        return create_tree(out);
    if (!(flags & KF_FLAG_DONT_VERIFY) && GetFileAttributesW(out) == INVALID_FILE_ATTRIBUTES)
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    return S_OK;
}

/* ------------------------------------------------------------------ known folders */

SHSTDAPI HRESULT WINAPI SHGetKnownFolderPath(REFKNOWNFOLDERID id, DWORD flags, HANDLE token, PWSTR *path)
{
    if (!path)
        return E_INVALIDARG;
    *path = nullptr;
    if (!id)
        return E_INVALIDARG;
    const SH_FOLDER *folder = folder_by_id(id);
    if (!folder)
        return E_INVALIDARG;
    WCHAR buffer[MAX_PATH];
    HRESULT hr = resolve(folder, flags, token, buffer);
    if (FAILED(hr))
        return hr;
    *path = ShDuplicate(buffer);
    return *path ? S_OK : E_OUTOFMEMORY;
}

/* ------------------------------------------------------------------ special folders */

static DWORD csidl_flags(int csidl)
{
    DWORD flags = 0;
    if (csidl & CSIDL_FLAG_CREATE)
        flags |= KF_FLAG_CREATE;
    if (csidl & CSIDL_FLAG_DONT_VERIFY)
        flags |= KF_FLAG_DONT_VERIFY;
    return flags;
}

SHSTDAPI HRESULT WINAPI SHGetFolderPathW(HWND hwnd, int csidl, HANDLE token, DWORD flags, LPWSTR path)
{
    if (!path)
        return E_INVALIDARG;
    path[0] = 0;
    const SH_FOLDER *folder = folder_by_csidl(csidl & ~CSIDL_FLAG_MASK);
    if (!folder)
        return E_INVALIDARG;
    if (!folder->Default)
        return E_FAIL;
    DWORD kf = csidl_flags(csidl);
    if (flags == SHGFP_TYPE_DEFAULT)
        kf |= KF_FLAG_DEFAULT_PATH;
    HRESULT hr = resolve(folder, kf, token, path);
    if (FAILED(hr))
        path[0] = 0;
    return hr;
}

SHSTDAPI HRESULT WINAPI SHGetFolderPathA(HWND hwnd, int csidl, HANDLE token, DWORD flags, LPSTR path)
{
    if (!path)
        return E_INVALIDARG;
    WCHAR wide[MAX_PATH];
    HRESULT hr = SHGetFolderPathW(hwnd, csidl, token, flags, wide);
    path[0] = 0;
    if (SUCCEEDED(hr) && !WideCharToMultiByte(CP_ACP, 0, wide, -1, path, MAX_PATH, nullptr, nullptr)) {
        path[0] = 0;
        hr = E_FAIL;
    }
    return hr;
}

WINBASEAPI HRESULT WINAPI PathCchAppend(LPWSTR path, SIZE_T size, LPCWSTR more);

/*
 * the folder must resolve with S_OK. CSIDL_FLAG_CREATE creates the whole path, CSIDL_FLAG_DONT_VERIFY skips the
 * check, otherwise it must be an existing directory: ERROR_PATH_NOT_FOUND when absent, ERROR_FILE_EXISTS when it is
 * a file. any failure leaves an empty path. an empty or absent subdirectory means the folder alone.
 */
SHSTDAPI HRESULT WINAPI SHGetFolderPathAndSubDirW(HWND hwnd, int csidl, HANDLE token, DWORD flags, LPCWSTR subdir,
                                                  LPWSTR path)
{
    HRESULT hr = SHGetFolderPathW(nullptr, csidl, token, flags, path);
    if (hr != S_OK || !subdir || !subdir[0])
        return hr;
    if (FAILED(PathCchAppend(path, MAX_PATH, subdir))) {
        hr = HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
    } else if (csidl & CSIDL_FLAG_CREATE) {
        int error = SHCreateDirectoryExW(nullptr, path, nullptr);
        hr = error == ERROR_ALREADY_EXISTS || !error ? S_OK : HRESULT_FROM_WIN32(error);
    } else if (csidl & CSIDL_FLAG_DONT_VERIFY) {
        return hr;
    } else {
        DWORD attributes = GetFileAttributesW(path);
        if (attributes == INVALID_FILE_ATTRIBUTES)
            hr = HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND);
        else if (attributes & FILE_ATTRIBUTE_DIRECTORY)
            return hr;
        else
            hr = HRESULT_FROM_WIN32(ERROR_FILE_EXISTS);
    }
    if (hr != S_OK)
        path[0] = 0;
    return hr;
}

SHSTDAPI HRESULT WINAPI SHGetFolderPathAndSubDirA(HWND hwnd, int csidl, HANDLE token, DWORD flags, LPCSTR subdir,
                                                  LPSTR path)
{
    if (!path)
        return E_INVALIDARG;
    WCHAR wide_subdir[MAX_PATH] = L"", wide_path[MAX_PATH];
    if (subdir)
        MultiByteToWideChar(CP_ACP, 0, subdir, -1, wide_subdir, MAX_PATH);
    HRESULT hr = SHGetFolderPathAndSubDirW(hwnd, csidl, token, flags, wide_subdir, wide_path);
    if (!WideCharToMultiByte(CP_ACP, 0, wide_path, -1, path, MAX_PATH, nullptr, nullptr))
        path[0] = 0;
    return hr;
}

SHSTDAPI BOOL WINAPI SHGetSpecialFolderPathW(HWND hwnd, LPWSTR path, int csidl, BOOL create)
{
    return SUCCEEDED(SHGetFolderPathW(hwnd, csidl | (create ? CSIDL_FLAG_CREATE : 0), nullptr, SHGFP_TYPE_CURRENT, path));
}

SHSTDAPI BOOL WINAPI SHGetSpecialFolderPathA(HWND hwnd, LPSTR path, int csidl, BOOL create)
{
    return SUCCEEDED(SHGetFolderPathA(hwnd, csidl | (create ? CSIDL_FLAG_CREATE : 0), nullptr, SHGFP_TYPE_CURRENT, path));
}

/* ------------------------------------------------------------------ item id lists */

/* the class ids of the folders without a path, as windows' id lists name them. */
static const struct {
    const GUID *Id;
    BYTE Sort;
    GUID Class;
} g_virtual[] = {
    {&FOLDERID_ComputerFolder, 0x50, {0x20D04FE0, 0x3AEA, 0x1069, {0xA2, 0xD8, 0x08, 0x00, 0x2B, 0x30, 0x30, 0x9D}}},
    {&FOLDERID_NetworkFolder, 0x58, {0xF02C1A0D, 0xBE21, 0x4350, {0x88, 0xB0, 0x73, 0x67, 0xFC, 0x96, 0xEF, 0x3C}}},
    {&FOLDERID_ControlPanelFolder, 0x70, {0x5399E694, 0x6CE5, 0x4D6C, {0x8F, 0xCE, 0x1D, 0x88, 0x70, 0xFD, 0xCB, 0xA0}}},
    {&FOLDERID_PrintersFolder, 0x70, {0x2227A280, 0x3AEA, 0x1069, {0xA2, 0xDE, 0x08, 0x00, 0x2B, 0x30, 0x30, 0x9D}}},
    {&FOLDERID_RecycleBinFolder, 0x78, {0x645FF040, 0x5081, 0x101B, {0x9F, 0x08, 0x00, 0xAA, 0x00, 0x2F, 0x95, 0x4E}}},
};

static PIDLIST_ABSOLUTE virtual_list(const SH_FOLDER *folder)
{
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_virtual); i++)
        if (IsEqualGUID(g_virtual[i].Id, folder->Id))
            return ShClassList(g_virtual[i].Sort, &g_virtual[i].Class);
    return nullptr;
}

static PIDLIST_ABSOLUTE desktop_list(void)
{
    return ShAllocZero(sizeof(USHORT));
}

SHSTDAPI BOOL WINAPI SHGetPathFromIDListEx(PCIDLIST_ABSOLUTE pidl, PWSTR path, DWORD chars, int options)
{
    return ShPathFromIdList(pidl, path, chars);
}

SHSTDAPI BOOL WINAPI SHGetPathFromIDListW(PCIDLIST_ABSOLUTE pidl, LPWSTR path)
{
    return ShPathFromIdList(pidl, path, MAX_PATH);
}

SHSTDAPI BOOL WINAPI SHGetPathFromIDListA(PCIDLIST_ABSOLUTE pidl, LPSTR path)
{
    WCHAR wide[MAX_PATH];
    if (!path)
        return FALSE;
    path[0] = 0;
    if (!ShPathFromIdList(pidl, wide, MAX_PATH))
        return FALSE;
    if (!WideCharToMultiByte(CP_ACP, 0, wide, -1, path, MAX_PATH, nullptr, nullptr)) {
        path[0] = 0;
        return FALSE;
    }
    return TRUE;
}

SHSTDAPI HRESULT WINAPI SHParseDisplayName(PCWSTR name, IBindCtx *context, PIDLIST_ABSOLUTE *pidl, SFGAOF in,
                                           SFGAOF *out)
{
    if (!pidl)
        return E_INVALIDARG;
    *pidl = nullptr;
    if (out)
        *out = 0;
    DWORD attributes;
    HRESULT hr = ShParseName(name, context, pidl, &attributes);
    if (SUCCEEDED(hr) && out)
        *out = ShAttributesFromFile(attributes) & in;
    return hr;
}

SHSTDAPI PIDLIST_ABSOLUTE WINAPI ILCreateFromPathW(PCWSTR path)
{
    PIDLIST_ABSOLUTE pidl;
    return SUCCEEDED(SHParseDisplayName(path, nullptr, &pidl, 0, nullptr)) ? pidl : nullptr;
}

static HRESULT folder_list(const SH_FOLDER *folder, DWORD flags, HANDLE token, PIDLIST_ABSOLUTE *pidl)
{
    if (folder->Csidl == CSIDL_DESKTOP || IsEqualGUID(folder->Id, &FOLDERID_Desktop)) {
        *pidl = desktop_list();
    } else if (!folder->Default) {
        *pidl = virtual_list(folder);
    } else {
        WCHAR path[MAX_PATH];
        HRESULT hr = resolve(folder, flags, token, path);
        if (FAILED(hr))
            return hr;
        *pidl = ShIdListFromPath(path);
    }
    return *pidl ? S_OK : E_OUTOFMEMORY;
}

SHSTDAPI HRESULT WINAPI SHGetFolderLocation(HWND hwnd, int csidl, HANDLE token, DWORD reserved,
                                            PIDLIST_ABSOLUTE *pidl)
{
    if (!pidl)
        return E_INVALIDARG;
    *pidl = nullptr;
    if (reserved)
        return E_INVALIDARG;
    const SH_FOLDER *folder = folder_by_csidl(csidl & ~CSIDL_FLAG_MASK);
    if (!folder)
        return E_INVALIDARG;
    return folder_list(folder, csidl_flags(csidl), token, pidl);
}

SHSTDAPI HRESULT WINAPI SHGetSpecialFolderLocation(HWND hwnd, int csidl, PIDLIST_ABSOLUTE *pidl)
{
    return SHGetFolderLocation(hwnd, csidl, nullptr, 0, pidl);
}

SHSTDAPI HRESULT WINAPI SHGetKnownFolderIDList(REFKNOWNFOLDERID id, DWORD flags, HANDLE token,
                                               PIDLIST_ABSOLUTE *pidl)
{
    if (!pidl)
        return E_INVALIDARG;
    *pidl = nullptr;
    if (!id)
        return E_INVALIDARG;
    const SH_FOLDER *folder = folder_by_id(id);
    if (!folder)
        return E_INVALIDARG;
    return folder_list(folder, flags, token, pidl);
}

/* ------------------------------------------------------------------ IKnownFolder & IKnownFolderManager */

static const GUID CLSID_KnownFolderManager_ = {
    0x4DF0C730, 0xDF9D, 0x4AE3, {0x91, 0x53, 0xAA, 0x6B, 0x82, 0xE9, 0x79, 0x5A}
};
static const GUID IID_IKnownFolderManager_ = {
    0x8BE2D872, 0x86AA, 0x4D47, {0xB7, 0x76, 0x32, 0xCC, 0xA4, 0x0C, 0x70, 0x18}
};
static const GUID IID_IKnownFolder_ = {
    0x3AA7AF7E, 0x9B36, 0x420C, {0xA8, 0xE3, 0xF7, 0x7D, 0x46, 0x74, 0xA4, 0x88}
};

typedef enum KF_CATEGORY_ {
    KF_CATEGORY_VIRTUAL_ = 1,
    KF_CATEGORY_FIXED_ = 2,
    KF_CATEGORY_COMMON_ = 3,
    KF_CATEGORY_PERUSER_ = 4,
} KF_CATEGORY_;

typedef enum FFFP_MODE_ {
    FFFP_EXACTMATCH_ = 0,
    FFFP_NEARESTPARENTMATCH_ = 1,
} FFFP_MODE_;

typedef struct KNOWNFOLDER_DEFINITION_ {
    KF_CATEGORY_ category;
    LPWSTR pszName;
    LPWSTR pszDescription;
    KNOWNFOLDERID fidParent;
    LPWSTR pszRelativePath;
    LPWSTR pszParsingName;
    LPWSTR pszTooltip;
    LPWSTR pszLocalizedName;
    LPWSTR pszIcon;
    LPWSTR pszSecurity;
    DWORD dwAttributes;
    DWORD kfdFlags;
    GUID ftidType;
} KNOWNFOLDER_DEFINITION_;

typedef struct SH_KNOWN_FOLDER SH_KNOWN_FOLDER;

typedef struct IKnownFolderVtbl_ {
    MIME_IUNKNOWN_METHODS(SH_KNOWN_FOLDER)
    HRESULT(STDMETHODCALLTYPE *GetId)(SH_KNOWN_FOLDER *This, KNOWNFOLDERID *pkfid);
    HRESULT(STDMETHODCALLTYPE *GetCategory)(SH_KNOWN_FOLDER *This, KF_CATEGORY_ *pCategory);
    HRESULT(STDMETHODCALLTYPE *GetShellItem)(SH_KNOWN_FOLDER *This, DWORD dwFlags, REFIID riid, void **ppv);
    HRESULT(STDMETHODCALLTYPE *GetPath)(SH_KNOWN_FOLDER *This, DWORD dwFlags, LPWSTR *ppszPath);
    HRESULT(STDMETHODCALLTYPE *SetPath)(SH_KNOWN_FOLDER *This, DWORD dwFlags, LPCWSTR pszPath);
    HRESULT(STDMETHODCALLTYPE *GetIDList)(SH_KNOWN_FOLDER *This, DWORD dwFlags, PIDLIST_ABSOLUTE *ppidl);
    HRESULT(STDMETHODCALLTYPE *GetFolderType)(SH_KNOWN_FOLDER *This, GUID *pftid);
    HRESULT(STDMETHODCALLTYPE *GetRedirectionCapabilities)(SH_KNOWN_FOLDER *This, DWORD *pCapabilities);
    HRESULT(STDMETHODCALLTYPE *GetFolderDefinition)(SH_KNOWN_FOLDER *This, KNOWNFOLDER_DEFINITION_ *pKFD);
} IKnownFolderVtbl_;

struct SH_KNOWN_FOLDER {
    const IKnownFolderVtbl_ *lpVtbl;
    LONG Refs;
    const SH_FOLDER *Folder;
};

static KF_CATEGORY_ folder_category(const SH_FOLDER *folder)
{
    if (!folder->Default)
        return KF_CATEGORY_VIRTUAL_;
    if (folder->Common)
        return KF_CATEGORY_COMMON_;
    if (folder->Value || !_wcsnicmp(folder->Default, L"%USERPROFILE%", 13))
        return KF_CATEGORY_PERUSER_;
    return KF_CATEGORY_FIXED_;
}

static LPCWSTR folder_canonical_name(const SH_FOLDER *folder)
{
    if (folder->Value && folder->Value[0] != L'{')
        return folder->Value;
    if (IsEqualGUID(folder->Id, &FOLDERID_Windows))
        return L"Windows";
    if (IsEqualGUID(folder->Id, &FOLDERID_System))
        return L"System";
    if (IsEqualGUID(folder->Id, &FOLDERID_SystemX86))
        return L"SystemX86";
    if (IsEqualGUID(folder->Id, &FOLDERID_ProgramFiles))
        return L"ProgramFiles";
    if (IsEqualGUID(folder->Id, &FOLDERID_ProgramFilesX64))
        return L"ProgramFilesX64";
    if (IsEqualGUID(folder->Id, &FOLDERID_ProgramFilesX86))
        return L"ProgramFilesX86";
    if (IsEqualGUID(folder->Id, &FOLDERID_ProgramFilesCommon))
        return L"ProgramFilesCommon";
    if (IsEqualGUID(folder->Id, &FOLDERID_ProgramFilesCommonX64))
        return L"ProgramFilesCommonX64";
    if (IsEqualGUID(folder->Id, &FOLDERID_ProgramFilesCommonX86))
        return L"ProgramFilesCommonX86";
    if (IsEqualGUID(folder->Id, &FOLDERID_Fonts))
        return L"Fonts";
    if (IsEqualGUID(folder->Id, &FOLDERID_Profile))
        return L"Profile";
    if (IsEqualGUID(folder->Id, &FOLDERID_UserProfiles))
        return L"UserProfiles";
    if (IsEqualGUID(folder->Id, &FOLDERID_Public))
        return L"Public";
    if (IsEqualGUID(folder->Id, &FOLDERID_LocalAppDataLow))
        return L"LocalAppDataLow";
    if (IsEqualGUID(folder->Id, &FOLDERID_Downloads))
        return L"Downloads";
    if (IsEqualGUID(folder->Id, &FOLDERID_SavedGames))
        return L"SavedGames";
    if (IsEqualGUID(folder->Id, &FOLDERID_Links))
        return L"Links";
    if (IsEqualGUID(folder->Id, &FOLDERID_ResourceDir))
        return L"ResourceDir";
    return L"KnownFolder";
}

static HRESULT STDMETHODCALLTYPE kf_qi(SH_KNOWN_FOLDER *This, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!IsEqualIID(riid, &IID_IUnknown) && !IsEqualIID(riid, &IID_IKnownFolder_))
        return E_NOINTERFACE;
    InterlockedIncrement(&This->Refs);
    *out = This;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE kf_addref(SH_KNOWN_FOLDER *This)
{
    return (ULONG)InterlockedIncrement(&This->Refs);
}

static ULONG STDMETHODCALLTYPE kf_release(SH_KNOWN_FOLDER *This)
{
    LONG refs = InterlockedDecrement(&This->Refs);
    if (refs == 0)
        ShFree(This);
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE kf_get_id(SH_KNOWN_FOLDER *This, KNOWNFOLDERID *pkfid)
{
    if (!pkfid)
        return E_INVALIDARG;
    *pkfid = *This->Folder->Id;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE kf_get_category(SH_KNOWN_FOLDER *This, KF_CATEGORY_ *pCategory)
{
    if (!pCategory)
        return E_INVALIDARG;
    *pCategory = folder_category(This->Folder);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE kf_get_shell_item(SH_KNOWN_FOLDER *This, DWORD dwFlags, REFIID riid, void **ppv)
{
    if (!ppv)
        return E_POINTER;
    *ppv = nullptr;
    PIDLIST_ABSOLUTE pidl = nullptr;
    HRESULT hr = folder_list(This->Folder, dwFlags, nullptr, &pidl);
    if (FAILED(hr))
        return hr;
    hr = ShItemFromList(pidl, riid, ppv);
    ILFree(pidl);
    return hr;
}

static HRESULT STDMETHODCALLTYPE kf_get_path(SH_KNOWN_FOLDER *This, DWORD dwFlags, LPWSTR *ppszPath)
{
    return SHGetKnownFolderPath(This->Folder->Id, dwFlags, nullptr, ppszPath);
}

static HRESULT STDMETHODCALLTYPE kf_set_path(SH_KNOWN_FOLDER *This, DWORD dwFlags, LPCWSTR pszPath)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE kf_get_idlist(SH_KNOWN_FOLDER *This, DWORD dwFlags, PIDLIST_ABSOLUTE *ppidl)
{
    return SHGetKnownFolderIDList(This->Folder->Id, dwFlags, nullptr, ppidl);
}

static HRESULT STDMETHODCALLTYPE kf_get_folder_type(SH_KNOWN_FOLDER *This, GUID *pftid)
{
    if (!pftid)
        return E_INVALIDARG;
    memset(pftid, 0, sizeof(*pftid));
    return E_FAIL;
}

static HRESULT STDMETHODCALLTYPE kf_get_redirection_caps(SH_KNOWN_FOLDER *This, DWORD *pCapabilities)
{
    if (!pCapabilities)
        return E_INVALIDARG;
    *pCapabilities = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE kf_get_definition(SH_KNOWN_FOLDER *This, KNOWNFOLDER_DEFINITION_ *pKFD)
{
    if (!pKFD)
        return E_INVALIDARG;
    memset(pKFD, 0, sizeof(*pKFD));
    pKFD->category = folder_category(This->Folder);
    pKFD->pszName = ShDuplicate(folder_canonical_name(This->Folder));
    if (!pKFD->pszName)
        return E_OUTOFMEMORY;
    pKFD->dwAttributes = FILE_ATTRIBUTE_DIRECTORY;
    return S_OK;
}

static const IKnownFolderVtbl_ g_kf_vtbl = {
    kf_qi,
    kf_addref,
    kf_release,
    kf_get_id,
    kf_get_category,
    kf_get_shell_item,
    kf_get_path,
    kf_set_path,
    kf_get_idlist,
    kf_get_folder_type,
    kf_get_redirection_caps,
    kf_get_definition,
};

static HRESULT kf_create(const SH_FOLDER *folder, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    SH_KNOWN_FOLDER *kf = ShAllocZero(sizeof(*kf));
    if (!kf)
        return E_OUTOFMEMORY;
    kf->lpVtbl = &g_kf_vtbl;
    kf->Refs = 1;
    kf->Folder = folder;
    *out = kf;
    return S_OK;
}

typedef struct SH_KF_MANAGER SH_KF_MANAGER;

typedef struct IKnownFolderManagerVtbl_ {
    MIME_IUNKNOWN_METHODS(SH_KF_MANAGER)
    HRESULT(STDMETHODCALLTYPE *FolderIdFromCsidl)(SH_KF_MANAGER *This, int nCsidl, KNOWNFOLDERID *pfid);
    HRESULT(STDMETHODCALLTYPE *FolderIdToCsidl)(SH_KF_MANAGER *This, REFKNOWNFOLDERID rfid, int *pnCsidl);
    HRESULT(STDMETHODCALLTYPE *GetFolderIds)(SH_KF_MANAGER *This, KNOWNFOLDERID **ppKFId, UINT *pCount);
    HRESULT(STDMETHODCALLTYPE *GetFolder)(SH_KF_MANAGER *This, REFKNOWNFOLDERID rfid, void **ppkf);
    HRESULT(STDMETHODCALLTYPE *GetFolderByName)(SH_KF_MANAGER *This, LPCWSTR pszCanonicalName, void **ppkf);
    HRESULT(STDMETHODCALLTYPE *RegisterFolder)(SH_KF_MANAGER *This, REFKNOWNFOLDERID rfid,
                                               const KNOWNFOLDER_DEFINITION_ *pKFD);
    HRESULT(STDMETHODCALLTYPE *UnregisterFolder)(SH_KF_MANAGER *This, REFKNOWNFOLDERID rfid);
    HRESULT(STDMETHODCALLTYPE *FindFolderFromPath)(SH_KF_MANAGER *This, LPCWSTR pszPath, FFFP_MODE_ mode,
                                                   void **ppkf);
    HRESULT(STDMETHODCALLTYPE *FindFolderFromIDList)(SH_KF_MANAGER *This, PCIDLIST_ABSOLUTE pidl, void **ppkf);
    HRESULT(STDMETHODCALLTYPE *Redirect)(SH_KF_MANAGER *This, REFKNOWNFOLDERID rfid, HWND hwnd, DWORD flags,
                                         LPCWSTR pszTargetPath, UINT cFolders, const KNOWNFOLDERID *pExclusion,
                                         LPWSTR *ppszError);
} IKnownFolderManagerVtbl_;

struct SH_KF_MANAGER {
    const IKnownFolderManagerVtbl_ *lpVtbl;
    LONG Refs;
};

static HRESULT STDMETHODCALLTYPE kfm_qi(SH_KF_MANAGER *This, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!IsEqualIID(riid, &IID_IUnknown) && !IsEqualIID(riid, &IID_IKnownFolderManager_))
        return E_NOINTERFACE;
    InterlockedIncrement(&This->Refs);
    *out = This;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE kfm_addref(SH_KF_MANAGER *This)
{
    return (ULONG)InterlockedIncrement(&This->Refs);
}

static ULONG STDMETHODCALLTYPE kfm_release(SH_KF_MANAGER *This)
{
    LONG refs = InterlockedDecrement(&This->Refs);
    if (refs == 0)
        ShFree(This);
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE kfm_from_csidl(SH_KF_MANAGER *This, int nCsidl, KNOWNFOLDERID *pfid)
{
    if (!pfid)
        return E_INVALIDARG;
    const SH_FOLDER *folder = folder_by_csidl(nCsidl & ~CSIDL_FLAG_MASK);
    if (!folder)
        return E_INVALIDARG;
    *pfid = *folder->Id;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE kfm_to_csidl(SH_KF_MANAGER *This, REFKNOWNFOLDERID rfid, int *pnCsidl)
{
    if (!rfid || !pnCsidl)
        return E_INVALIDARG;
    const SH_FOLDER *folder = folder_by_id(rfid);
    if (!folder || folder->Csidl == NO_CSIDL)
        return E_INVALIDARG;
    *pnCsidl = folder->Csidl;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE kfm_get_folder_ids(SH_KF_MANAGER *This, KNOWNFOLDERID **ppKFId, UINT *pCount)
{
    if (!ppKFId || !pCount)
        return E_INVALIDARG;
    *ppKFId = nullptr;
    *pCount = 0;
    KNOWNFOLDERID *ids = ShAlloc(RTL_NUMBER_OF(g_folders) * sizeof(*ids));
    if (!ids)
        return E_OUTOFMEMORY;
    UINT count = 0;
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_folders); i++) {
        BOOL dup = FALSE;
        for (UINT j = 0; j < count; j++) {
            if (IsEqualGUID(&ids[j], g_folders[i].Id)) {
                dup = TRUE;
                break;
            }
        }
        if (!dup)
            ids[count++] = *g_folders[i].Id;
    }
    *ppKFId = ids;
    *pCount = count;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE kfm_get_folder(SH_KF_MANAGER *This, REFKNOWNFOLDERID rfid, void **ppkf)
{
    if (!ppkf)
        return E_POINTER;
    *ppkf = nullptr;
    if (!rfid)
        return E_INVALIDARG;
    const SH_FOLDER *folder = folder_by_id(rfid);
    if (!folder)
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    return kf_create(folder, ppkf);
}

static HRESULT STDMETHODCALLTYPE kfm_get_folder_by_name(SH_KF_MANAGER *This, LPCWSTR pszCanonicalName, void **ppkf)
{
    if (!ppkf)
        return E_POINTER;
    *ppkf = nullptr;
    if (!pszCanonicalName)
        return E_INVALIDARG;
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_folders); i++) {
        if (!_wcsicmp(folder_canonical_name(&g_folders[i]), pszCanonicalName))
            return kf_create(&g_folders[i], ppkf);
    }
    return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
}

static HRESULT STDMETHODCALLTYPE kfm_register_folder(SH_KF_MANAGER *This, REFKNOWNFOLDERID rfid,
                                                     const KNOWNFOLDER_DEFINITION_ *pKFD)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE kfm_unregister_folder(SH_KF_MANAGER *This, REFKNOWNFOLDERID rfid)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE kfm_find_from_path(SH_KF_MANAGER *This, LPCWSTR pszPath, FFFP_MODE_ mode,
                                                    void **ppkf)
{
    if (!ppkf)
        return E_POINTER;
    *ppkf = nullptr;
    if (!pszPath || !pszPath[0])
        return E_INVALIDARG;
    SIZE_T target_len = wcslen(pszPath);
    while (target_len > 3 && (pszPath[target_len - 1] == L'\\' || pszPath[target_len - 1] == L'/'))
        target_len--;
    const SH_FOLDER *best = nullptr;
    SIZE_T best_len = 0;
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_folders); i++) {
        if (!g_folders[i].Default)
            continue;
        WCHAR buf[MAX_PATH];
        if (FAILED(resolve(&g_folders[i], KF_FLAG_DONT_VERIFY, nullptr, buf)))
            continue;
        SIZE_T len = wcslen(buf);
        while (len > 3 && buf[len - 1] == L'\\')
            len--;
        if (len == target_len && !_wcsnicmp(pszPath, buf, len)) {
            best = &g_folders[i];
            best_len = len;
            break;
        }
        if (mode == FFFP_NEARESTPARENTMATCH_ && len < target_len && len > best_len && !_wcsnicmp(pszPath, buf, len) &&
            (pszPath[len] == L'\\' || pszPath[len] == L'/')) {
            best = &g_folders[i];
            best_len = len;
        }
    }
    if (!best)
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    return kf_create(best, ppkf);
}

static HRESULT STDMETHODCALLTYPE kfm_find_from_idlist(SH_KF_MANAGER *This, PCIDLIST_ABSOLUTE pidl, void **ppkf)
{
    if (!ppkf)
        return E_POINTER;
    *ppkf = nullptr;
    WCHAR path[MAX_PATH];
    if (!pidl || !ShPathFromIdList(pidl, path, MAX_PATH))
        return E_INVALIDARG;
    return kfm_find_from_path(This, path, FFFP_EXACTMATCH_, ppkf);
}

static HRESULT STDMETHODCALLTYPE kfm_redirect(SH_KF_MANAGER *This, REFKNOWNFOLDERID rfid, HWND hwnd, DWORD flags,
                                              LPCWSTR pszTargetPath, UINT cFolders, const KNOWNFOLDERID *pExclusion,
                                              LPWSTR *ppszError)
{
    if (ppszError)
        *ppszError = nullptr;
    return E_NOTIMPL;
}

static const IKnownFolderManagerVtbl_ g_kfm_vtbl = {
    kfm_qi,
    kfm_addref,
    kfm_release,
    kfm_from_csidl,
    kfm_to_csidl,
    kfm_get_folder_ids,
    kfm_get_folder,
    kfm_get_folder_by_name,
    kfm_register_folder,
    kfm_unregister_folder,
    kfm_find_from_path,
    kfm_find_from_idlist,
    kfm_redirect,
};

static HRESULT STDMETHODCALLTYPE kfm_fac_qi(IClassFactory *This, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!IsEqualIID(riid, &IID_IUnknown) && !IsEqualIID(riid, &IID_IClassFactory))
        return E_NOINTERFACE;
    *out = This;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE kfm_fac_addref(IClassFactory *This)
{
    return 2;
}

static ULONG STDMETHODCALLTYPE kfm_fac_release(IClassFactory *This)
{
    return 1;
}

static HRESULT STDMETHODCALLTYPE kfm_fac_create(IClassFactory *This, IUnknown *outer, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    SH_KF_MANAGER *mgr = ShAllocZero(sizeof(*mgr));
    if (!mgr)
        return E_OUTOFMEMORY;
    mgr->lpVtbl = &g_kfm_vtbl;
    mgr->Refs = 1;
    HRESULT hr = kfm_qi(mgr, riid, out);
    kfm_release(mgr);
    return hr;
}

static HRESULT STDMETHODCALLTYPE kfm_fac_lock(IClassFactory *This, BOOL lock)
{
    return S_OK;
}

static const IClassFactoryVtbl g_kfm_factory_vtbl = {
    kfm_fac_qi,
    kfm_fac_addref,
    kfm_fac_release,
    kfm_fac_create,
    kfm_fac_lock,
};
static IClassFactory g_kfm_factory = {&g_kfm_factory_vtbl};

HRESULT ShKnownFolderClassObject(REFCLSID clsid, REFIID riid, void **object)
{
    if (!IsEqualCLSID(clsid, &CLSID_KnownFolderManager_))
        return CLASS_E_CLASSNOTAVAILABLE;
    return g_kfm_factory.lpVtbl->QueryInterface(&g_kfm_factory, riid, object);
}

SHSTDAPI HRESULT WINAPI SHSetKnownFolderPath(
  REFKNOWNFOLDERID id, DWORD flags, HANDLE token, PCWSTR path)
{
  if (!id || !path || !*path || (flags & 0xFF000000u)) {
    return E_INVALIDARG;
  }

  const SH_FOLDER *folder = folder_by_id(id);
  if (!folder || !folder->Value) {
    return E_INVALIDARG;
  }

  WCHAR expanded[MAX_PATH];
  DWORD chars = ExpandEnvironmentStringsW(path, expanded, MAX_PATH);
  if (!chars || chars > MAX_PATH) {
    return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
  }

  HKEY root = folder->Common ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
  HKEY key = nullptr;
  LSTATUS status = RegCreateKeyExW(
    root, SHELL_FOLDERS_KEY, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
    nullptr);
  if (status != ERROR_SUCCESS) {
    return HRESULT_FROM_WIN32((DWORD)status);
  }

  DWORD type = wcschr(path, L'%') ? REG_EXPAND_SZ : REG_SZ;
  DWORD bytes = (DWORD)((wcslen(path) + 1) * sizeof(WCHAR));
  status = RegSetValueExW(
    key, folder->Value, 0, type, (const BYTE *)path, bytes);
  RegCloseKey(key);
  return status == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32((DWORD)status);
}

static volatile LONG g_sf_cache_gen;

SHSTDAPI void WINAPI SHFlushSFCache(void)
{
  InterlockedIncrement(&g_sf_cache_gen);
  SHChangeNotify(0x00001000L, 0, nullptr, nullptr);
}

SHSTDAPI HRESULT WINAPI SHGetFolderPathEx(
  REFKNOWNFOLDERID id, DWORD flags, HANDLE token, LPWSTR path, UINT chars)
{
  if (!id || !path || !chars) {
    return E_INVALIDARG;
  }

  PWSTR known = nullptr;
  HRESULT hr = SHGetKnownFolderPath(id, flags, token, &known);
  if (FAILED(hr)) {
    return hr;
  }

  SIZE_T len = wcslen(known);
  if (len >= chars) {
    CoTaskMemFree(known);
    return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
  }

  memcpy(path, known, (len + 1) * sizeof(WCHAR));
  CoTaskMemFree(known);
  return S_OK;
}

static BOOL localized_ini_path(LPCWSTR path, WCHAR *ini, SIZE_T chars)
{
  if (!path || !path[0]) {
    return FALSE;
  }

  DWORD attr = GetFileAttributesW(path);
  if (attr == INVALID_FILE_ATTRIBUTES) {
    return FALSE;
  }

  SIZE_T len = wcslen(path);
  if (attr & FILE_ATTRIBUTE_DIRECTORY) {
    if (len + 13 >= chars) {
      return FALSE;
    }
    memcpy(ini, path, len * sizeof(WCHAR));
    if (len > 0 && ini[len - 1] != L'\\') {
      ini[len++] = L'\\';
    }
    wcscpy(ini + len, L"desktop.ini");
    return TRUE;
  }

  LPCWSTR slash = wcsrchr(path, L'\\');
  if (!slash) {
    return FALSE;
  }

  SIZE_T dir_len = (SIZE_T)(slash - path);
  if (dir_len + 13 >= chars) {
    return FALSE;
  }
  memcpy(ini, path, dir_len * sizeof(WCHAR));
  ini[dir_len] = L'\\';
  wcscpy(ini + dir_len + 1, L"desktop.ini");
  return TRUE;
}

SHSTDAPI HRESULT WINAPI SHSetLocalizedName(
  PCWSTR path, PCWSTR res_module, int res_id)
{
  if (!path || !res_module) {
    return E_INVALIDARG;
  }

  WCHAR ini[MAX_PATH];
  if (!localized_ini_path(path, ini, MAX_PATH)) {
    return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  }

  DWORD attr = GetFileAttributesW(path);
  LPCWSTR section = L".ShellClassInfo";
  LPCWSTR key = L"LocalizedResourceName";
  if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
    section = L"LocalizedFileNames";
    LPCWSTR base = wcsrchr(path, L'\\');
    key = base ? base + 1 : path;
  }

  WCHAR val[MAX_PATH + 32];
  _snwprintf(val, RTL_NUMBER_OF(val), L"@%ls,-%d", res_module, res_id);
  val[RTL_NUMBER_OF(val) - 1] = 0;

  if (!WritePrivateProfileStringW(section, key, val, ini)) {
    return HRESULT_FROM_WIN32(GetLastError());
  }
  return S_OK;
}

SHSTDAPI HRESULT WINAPI SHRemoveLocalizedName(PCWSTR path)
{
  if (!path) {
    return E_INVALIDARG;
  }

  WCHAR ini[MAX_PATH];
  if (!localized_ini_path(path, ini, MAX_PATH)) {
    return S_OK;
  }

  DWORD attr = GetFileAttributesW(path);
  LPCWSTR section = L".ShellClassInfo";
  LPCWSTR key = L"LocalizedResourceName";
  if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
    section = L"LocalizedFileNames";
    LPCWSTR base = wcsrchr(path, L'\\');
    key = base ? base + 1 : path;
  }

  WritePrivateProfileStringW(section, key, nullptr, ini);
  return S_OK;
}

SHSTDAPI HRESULT WINAPI SHSetFolderPathW(
  int csidl, HANDLE token, DWORD flags, LPCWSTR path)
{
  if (!path || !path[0]) {
    return E_INVALIDARG;
  }

  int folder_id = csidl & ~CSIDL_FLAG_MASK;
  const KNOWNFOLDERID *kf = nullptr;
  switch (folder_id) {
    case CSIDL_DESKTOP:
    case CSIDL_DESKTOPDIRECTORY:
      kf = &FOLDERID_Desktop;
      break;
    case CSIDL_PERSONAL:
      kf = &FOLDERID_Documents;
      break;
    case CSIDL_APPDATA:
      kf = &FOLDERID_RoamingAppData;
      break;
    case CSIDL_LOCAL_APPDATA:
      kf = &FOLDERID_LocalAppData;
      break;
    case CSIDL_MYPICTURES:
      kf = &FOLDERID_Pictures;
      break;
    case CSIDL_MYMUSIC:
      kf = &FOLDERID_Music;
      break;
    case CSIDL_MYVIDEO:
      kf = &FOLDERID_Videos;
      break;
    case CSIDL_FAVORITES:
      kf = &FOLDERID_Favorites;
      break;
    case CSIDL_STARTUP:
      kf = &FOLDERID_Startup;
      break;
    case CSIDL_PROGRAMS:
      kf = &FOLDERID_Programs;
      break;
    case CSIDL_STARTMENU:
      kf = &FOLDERID_StartMenu;
      break;
    default:
      return E_INVALIDARG;
  }

  return SHSetKnownFolderPath(kf, flags, token, path);
}

SHSTDAPI HRESULT WINAPI SHSetFolderPathA(
  int csidl, HANDLE token, DWORD flags, LPCSTR path)
{
  if (!path || !path[0]) {
    return E_INVALIDARG;
  }

  WCHAR wide[MAX_PATH];
  if (MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH) > 0) {
    return SHSetFolderPathW(csidl, token, flags, wide);
  }

  LPWSTR heap = ShWiden(path);
  if (!heap) {
    return E_OUTOFMEMORY;
  }
  HRESULT hr = SHSetFolderPathW(csidl, token, flags, heap);
  ShFree(heap);
  return hr;
}

SHSTDAPI BOOL WINAPI SHGetNewLinkInfoW(
  LPCWSTR link_to, LPCWSTR dir, LPWSTR name, BOOL *must_copy, UINT flags)
{
  if (!link_to || !dir || !name) {
    return FALSE;
  }

  if (must_copy) {
    *must_copy = FALSE;
  }

  WCHAR target[MAX_PATH];
  if (flags & 0x0001u) {
    if (!ShPathFromIdList((PCUIDLIST_ABSOLUTE)link_to, target, MAX_PATH)) {
      if (!ShIdListLastName((PCUIDLIST_ABSOLUTE)link_to, target, MAX_PATH)) {
        lstrcpynW(target, L"Shortcut", MAX_PATH);
      }
    }
  }
  else {
    lstrcpynW(target, link_to, MAX_PATH);
  }

  LPCWSTR base = PathFindFileNameW(target);
  if (!base || !base[0]) {
    base = L"Shortcut";
  }

  WCHAR stem[MAX_PATH];
  lstrcpynW(stem, base, MAX_PATH);
  LPWSTR ext = PathFindExtensionW(stem);
  if (ext && ext[0]) {
    if (_wcsicmp(ext, L".lnk") == 0 && must_copy) {
      *must_copy = TRUE;
    }
    *ext = 0;
  }
  if (!stem[0]) {
    lstrcpynW(stem, L"Shortcut", MAX_PATH);
  }

  WCHAR spec[MAX_PATH];
  PCWSTR suffix = (flags & 0x0008u) ? L"" : L".lnk";
  if (flags & 0x0002u) {
    _snwprintf(spec, MAX_PATH, L"Shortcut to %ls%ls", stem, suffix);
  }
  else {
    _snwprintf(spec, MAX_PATH, L"%ls%ls", stem, suffix);
  }
  spec[MAX_PATH - 1] = 0;

  if (flags & 0x0004u) {
    return SUCCEEDED(PathCchCombine(name, MAX_PATH, dir, spec));
  }

  return PathYetAnotherMakeUniqueName(name, dir, nullptr, spec);
}

SHSTDAPI BOOL WINAPI SHGetNewLinkInfoA(
  LPCSTR link_to, LPCSTR dir, LPSTR name, BOOL *must_copy, UINT flags)
{
  if (!link_to || !dir || !name) {
    return FALSE;
  }

  WCHAR w_dir[MAX_PATH];
  WCHAR w_to[MAX_PATH];
  WCHAR w_name[MAX_PATH];
  if (!MultiByteToWideChar(CP_ACP, 0, dir, -1, w_dir, MAX_PATH)) {
    return FALSE;
  }

  LPCWSTR target_ptr = nullptr;
  if (flags & 0x0001u) {
    target_ptr = (LPCWSTR)link_to;
  }
  else {
    if (!MultiByteToWideChar(CP_ACP, 0, link_to, -1, w_to, MAX_PATH)) {
      return FALSE;
    }
    target_ptr = w_to;
  }

  if (!SHGetNewLinkInfoW(target_ptr, w_dir, w_name, must_copy, flags)) {
    return FALSE;
  }

  return WideCharToMultiByte(
           CP_ACP, 0, w_name, -1, name, MAX_PATH, nullptr, nullptr) > 0;
}

SHSTDAPI HRESULT WINAPI SHResolveLibrary(IShellItem *item)
{
  if (!item) {
    return E_INVALIDARG;
  }

  LPWSTR path = nullptr;
  HRESULT hr = item->lpVtbl->GetDisplayName(item, SIGDN_FILESYSPATH, &path);
  if (SUCCEEDED(hr) && path) {
    DWORD attr = GetFileAttributesW(path);
    CoTaskMemFree(path);
    return attr != INVALID_FILE_ATTRIBUTES
             ? S_OK
             : HRESULT_FROM_WIN32(GetLastError());
  }
  return S_OK;
}

typedef struct _SH_FOLDER_CUSTOM_SETTINGS {
  DWORD dwSize;
  DWORD dwMask;
  GUID *pvid;
  LPWSTR pszWebViewTemplate;
  DWORD cchWebViewTemplate;
  LPWSTR pszWebViewTemplateVersion;
  LPWSTR pszInfoTip;
  DWORD cchInfoTip;
  CLSID *pclsid;
  DWORD dwFlags;
  LPWSTR pszIconFile;
  DWORD cchIconFile;
  int iIconIndex;
  LPWSTR pszLogo;
  DWORD cchLogo;
} SH_FOLDER_CUSTOM_SETTINGS;

SHSTDAPI HRESULT WINAPI SHGetSetFolderCustomSettings(
  SH_FOLDER_CUSTOM_SETTINGS *pfcs, PCWSTR path, DWORD read_write)
{
  if (!pfcs || pfcs->dwSize < sizeof(*pfcs) || !path || !path[0]) {
    return E_INVALIDARG;
  }

  WCHAR ini[MAX_PATH];
  if (FAILED(PathCchCombine(ini, MAX_PATH, path, L"desktop.ini"))) {
    return E_INVALIDARG;
  }

  BOOL is_write = (read_write & 0x00000002u) != 0;
  if (is_write) {
    if ((pfcs->dwMask & 0x00000010u) && pfcs->pszIconFile) {
      WritePrivateProfileStringW(
        L".ShellClassInfo", L"IconFile", pfcs->pszIconFile, ini);
      WCHAR idx_buf[32];
      _snwprintf(idx_buf, 32, L"%d", pfcs->iIconIndex);
      WritePrivateProfileStringW(
        L".ShellClassInfo", L"IconIndex", idx_buf, ini);
    }
    if ((pfcs->dwMask & 0x00000004u) && pfcs->pszInfoTip) {
      WritePrivateProfileStringW(
        L".ShellClassInfo", L"InfoTip", pfcs->pszInfoTip, ini);
    }
    if ((pfcs->dwMask & 0x00000020u) && pfcs->pszLogo) {
      WritePrivateProfileStringW(
        L".ShellClassInfo", L"Logo", pfcs->pszLogo, ini);
    }
    return S_OK;
  }

  if ((pfcs->dwMask & 0x00000010u) && pfcs->pszIconFile && pfcs->cchIconFile) {
    GetPrivateProfileStringW(
      L".ShellClassInfo", L"IconFile", L"", pfcs->pszIconFile,
      pfcs->cchIconFile, ini);
    pfcs->iIconIndex = (int)GetPrivateProfileIntW(
      L".ShellClassInfo", L"IconIndex", 0, ini);
  }
  if ((pfcs->dwMask & 0x00000004u) && pfcs->pszInfoTip && pfcs->cchInfoTip) {
    GetPrivateProfileStringW(
      L".ShellClassInfo", L"InfoTip", L"", pfcs->pszInfoTip, pfcs->cchInfoTip,
      ini);
  }
  if ((pfcs->dwMask & 0x00000020u) && pfcs->pszLogo && pfcs->cchLogo) {
    GetPrivateProfileStringW(
      L".ShellClassInfo", L"Logo", L"", pfcs->pszLogo, pfcs->cchLogo, ini);
  }
  return S_OK;
}
