/*
 * advpack.dll, the helpers setup programs use: admin checks, file versions, deleting trees, cabinet extraction and
 * running setup commands. anything that needs an INF engine fails, as advpack does when it cannot read the INF.
 */
#include "../lib/cabinet/cabinet.h"
#include <mime/win32/winbase.h>
#include <mime/win32/winnls.h>
#include <mime/win32/winver.h>
#include <rtl.h>

#define ADVAPI DECLSPEC_EXPORT

#define E_FAIL_ ((HRESULT)0x80004005L)
#define S_ASYNCHRONOUS_ ((HRESULT)0x000401E8L)

#define ADN_DEL_IF_EMPTY 0x00000001
#define ADN_DONT_DEL_SUBDIRS 0x00000002
#define ADN_DONT_DEL_DIR 0x00000004
#define ADN_DEL_UNC_PATHS 0x00000008

#define SECURITY_NT_AUTHORITY_VALUE {0, 0, 0, 0, 0, 5}
#define SECURITY_BUILTIN_DOMAIN_RID_ 0x20
#define DOMAIN_ALIAS_RID_ADMINS_ 0x220
#define TOKEN_QUERY_ 0x0008
#define TOKEN_GROUPS_ 2

typedef LONG (WINAPI *CHECK_TOKEN_MEMBERSHIP)(HANDLE, PSID, PBOOL);

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    return TRUE;
}

/* ------------------------------------------------------------------ text */

static PWSTR to_wide(PCSTR text)
{
    if (!text)
        return nullptr;
    int count = MultiByteToWideChar(CP_ACP, 0, text, -1, nullptr, 0);
    PWSTR wide = count ? HeapAlloc(GetProcessHeap(), 0, (SIZE_T)count * sizeof(WCHAR)) : nullptr;
    if (wide)
        MultiByteToWideChar(CP_ACP, 0, text, -1, wide, count);
    return wide;
}

static PSTR to_ansi(PCWSTR text)
{
    if (!text)
        return nullptr;
    int count = WideCharToMultiByte(CP_ACP, 0, text, -1, nullptr, 0, nullptr, nullptr);
    PSTR ansi = count ? HeapAlloc(GetProcessHeap(), 0, (SIZE_T)count) : nullptr;
    if (ansi)
        WideCharToMultiByte(CP_ACP, 0, text, -1, ansi, count, nullptr, nullptr);
    return ansi;
}

static void release(PVOID memory)
{
    if (memory)
        HeapFree(GetProcessHeap(), 0, memory);
}

/* ------------------------------------------------------------------ the user */

/*
 * the administrators group counts whether enabled or not, so a filtered admin token still passes.
 */
ADVAPI BOOL WINAPI IsNTAdmin(DWORD reserved, DWORD *reserved2)
{
    HMODULE advapi = LoadLibraryW(L"advapi32.dll");
    if (!advapi)
        return FALSE;
    typedef BOOL (WINAPI *OPEN_TOKEN)(HANDLE, DWORD, PHANDLE);
    typedef BOOL (WINAPI *GET_INFORMATION)(HANDLE, DWORD, PVOID, DWORD, PDWORD);
    typedef BOOL (WINAPI *ALLOCATE_SID)(PVOID, BYTE, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, PSID *);
    typedef BOOL (WINAPI *EQUAL_SID)(PSID, PSID);
    typedef PVOID (WINAPI *FREE_SID)(PSID);
    OPEN_TOKEN open_token = (OPEN_TOKEN)GetProcAddress(advapi, "OpenProcessToken");
    GET_INFORMATION get_information = (GET_INFORMATION)GetProcAddress(advapi, "GetTokenInformation");
    ALLOCATE_SID allocate_sid = (ALLOCATE_SID)GetProcAddress(advapi, "AllocateAndInitializeSid");
    EQUAL_SID equal_sid = (EQUAL_SID)GetProcAddress(advapi, "EqualSid");
    FREE_SID free_sid = (FREE_SID)GetProcAddress(advapi, "FreeSid");
    BOOL member = FALSE;
    BYTE authority[6] = SECURITY_NT_AUTHORITY_VALUE;
    PSID administrators = nullptr;
    if (open_token && get_information && allocate_sid && equal_sid && free_sid &&
        allocate_sid(authority, 2, SECURITY_BUILTIN_DOMAIN_RID_, DOMAIN_ALIAS_RID_ADMINS_, 0, 0, 0, 0, 0, 0, &administrators)) {
        HANDLE token;
        if (open_token(GetCurrentProcess(), TOKEN_QUERY_, &token)) {
            DWORD size = 0;
            get_information(token, TOKEN_GROUPS_, nullptr, 0, &size);
            struct GROUPS {
                DWORD Count;
                struct { PSID Sid; DWORD Attributes; } Groups[1];
            } *groups = size ? HeapAlloc(GetProcessHeap(), 0, size) : nullptr;
            if (groups && get_information(token, TOKEN_GROUPS_, groups, size, &size)) {
                for (DWORD i = 0; i < groups->Count && !member; i++)
                    member = equal_sid(groups->Groups[i].Sid, administrators);
            }
            release(groups);
            CloseHandle(token);
        }
        free_sid(administrators);
    }
    FreeLibrary(advapi);
    return member;
}

/* ------------------------------------------------------------------ versions */

/*
 * with bVersion false this returns the language and code page of the first translation instead. a file with no
 * version information is not an error: both numbers are zero.
 */
ADVAPI HRESULT WINAPI GetVersionFromFileExW(LPCWSTR file, LPDWORD high, LPDWORD low, BOOL version)
{
    if (!high || !low)
        return E_FAIL_;
    *high = *low = 0;
    DWORD handle, size = file ? GetFileVersionInfoSizeW(file, &handle) : 0;
    void *block = size ? HeapAlloc(GetProcessHeap(), 0, size) : nullptr;
    if (block && GetFileVersionInfoW(file, 0, size, block)) {
        void *value = nullptr;
        UINT length = 0;
        if (version) {
            if (VerQueryValueW(block, L"\\", &value, &length) && length) {
                const DWORD *words = value;
                *high = words[2];
                *low = words[3];
            }
        } else if (VerQueryValueW(block, L"\\VarFileInfo\\Translation", &value, &length) && length) {
            const WORD *words = value;
            *high = words[0];
            *low = words[1];
        }
    }
    release(block);
    return S_OK;
}

ADVAPI HRESULT WINAPI GetVersionFromFileW(LPCWSTR file, LPDWORD high, LPDWORD low, BOOL version)
{
    return GetVersionFromFileExW(file, high, low, version);
}

ADVAPI HRESULT WINAPI GetVersionFromFileExA(LPCSTR file, LPDWORD high, LPDWORD low, BOOL version)
{
    PWSTR wide = to_wide(file);
    HRESULT hr = wide ? GetVersionFromFileExW(wide, high, low, version) : E_FAIL_;
    release(wide);
    return hr;
}

ADVAPI HRESULT WINAPI GetVersionFromFileA(LPCSTR file, LPDWORD high, LPDWORD low, BOOL version)
{
    return GetVersionFromFileExA(file, high, low, version);
}

/* ------------------------------------------------------------------ deleting */

static BOOL full_path(PCWSTR path)
{
    return (path[0] && path[1] == L':' && path[2] == L'\\') || (path[0] == L'\\' && path[1] == L'\\');
}

/*
 * the flags keep the folder, keep its subfolders, delete only when empty, or allow network paths, which are
 * otherwise refused. relative paths are refused.
 */
ADVAPI HRESULT WINAPI DelNodeW(LPCWSTR path, DWORD flags)
{
    if (!path || !full_path(path) || (path[0] == L'\\' && path[1] == L'\\' && !(flags & ADN_DEL_UNC_PATHS)))
        return E_FAIL_;
    DWORD attributes = GetFileAttributesW(path);
    if (attributes == INVALID_FILE_ATTRIBUTES)
        return E_FAIL_;
    if (!(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
        return DeleteFileW(path) ? S_OK : E_FAIL_;
    }
    if (flags & ADN_DEL_IF_EMPTY) {
        SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
        return RemoveDirectoryW(path) ? S_OK : E_FAIL_;
    }
    SIZE_T length = wcslen(path);
    if (length > MAX_PATH - 8)
        return E_FAIL_;
    WCHAR pattern[MAX_PATH], child[MAX_PATH];
    wcscpy(pattern, path);
    if (pattern[length - 1] != L'\\')
        pattern[length++] = L'\\';
    wcscpy(pattern + length, L"*");
    WIN32_FIND_DATAW found;
    HANDLE find = FindFirstFileW(pattern, &found);
    if (find == INVALID_HANDLE_VALUE)
        return E_FAIL_;
    HRESULT hr = S_OK;
    do {
        if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            (!wcscmp(found.cFileName, L".") || !wcscmp(found.cFileName, L"..") || (flags & ADN_DONT_DEL_SUBDIRS)))
            continue;
        if (length + wcslen(found.cFileName) >= MAX_PATH)
            continue;
        wcscpy(child, pattern);
        wcscpy(child + length, found.cFileName);
        hr = DelNodeW(child, flags & ADN_DEL_UNC_PATHS);
    } while (hr >= 0 && FindNextFileW(find, &found));
    FindClose(find);
    if (hr >= 0 && !(flags & ADN_DONT_DEL_DIR)) {
        if (DelNodeW(path, ADN_DEL_IF_EMPTY | (flags & ADN_DEL_UNC_PATHS)) < 0 && !(flags & ADN_DONT_DEL_SUBDIRS))
            return E_FAIL_;
    }
    return hr;
}

ADVAPI HRESULT WINAPI DelNodeA(LPCSTR path, DWORD flags)
{
    PWSTR wide = to_wide(path);
    HRESULT hr = wide ? DelNodeW(wide, flags) : E_FAIL_;
    release(wide);
    return hr;
}

/* the parameters are the path, a comma, then the flags as a number. */
ADVAPI HRESULT WINAPI DelNodeRunDLL32W(HWND window, HINSTANCE instance, LPWSTR parameters, INT show)
{
    WCHAR path[MAX_PATH];
    DWORD flags = 0;
    SIZE_T n = 0;
    PCWSTR p = parameters;
    if (!p)
        return E_FAIL_;
    if (*p == L'"') {
        p++;
        while (*p && *p != L'"' && n + 1 < MAX_PATH)
            path[n++] = *p++;
        if (*p == L'"')
            p++;
    } else
        while (*p && *p != L',' && n + 1 < MAX_PATH)
            path[n++] = *p++;
    path[n] = 0;
    if (*p == L',')
        p++;
    while (*p == L' ')
        p++;
    while (*p >= L'0' && *p <= L'9')
        flags = flags * 10 + (DWORD)(*p++ - L'0');
    return DelNodeW(path, flags);
}

ADVAPI HRESULT WINAPI DelNodeRunDLL32A(HWND window, HINSTANCE instance, LPSTR parameters, INT show)
{
    PWSTR wide = to_wide(parameters);
    HRESULT hr = wide ? DelNodeRunDLL32W(window, instance, wide, show) : E_FAIL_;
    release(wide);
    return hr;
}

/* ------------------------------------------------------------------ files and cabinets */

typedef struct EXTRACT {
    PCWSTR Directory;
    PCSTR Names;
    BOOL All;
} EXTRACT;

typedef struct EXTRACT_FILE {
    HANDLE File;
} EXTRACT_FILE;

static BOOL name_listed(const EXTRACT *extract, PCSTR name)
{
    if (extract->All)
        return TRUE;
    SIZE_T length = strlen(name);
    for (PCSTR p = extract->Names; *p;) {
        PCSTR end = strchr(p, ':');
        SIZE_T count = end ? (SIZE_T)(end - p) : strlen(p);
        if (count == length && !_strnicmp(p, name, count))
            return TRUE;
        if (!end)
            break;
        p = end + 1;
    }
    return FALSE;
}

static void *extract_begin(void *context, const MIME_CAB_FILE *file)
{
    EXTRACT *extract = context;
    if (!name_listed(extract, file->Name))
        return nullptr;
    /* drop any folder part of the name. */
    PCSTR base = file->Name;
    for (PCSTR p = file->Name; *p; p++)
        if (*p == '\\' || *p == '/')
            base = p + 1;
    WCHAR path[MAX_PATH];
    SIZE_T length = wcslen(extract->Directory);
    if (length + strlen(base) + 2 >= MAX_PATH)
        return nullptr;
    wcscpy(path, extract->Directory);
    if (length && path[length - 1] != L'\\')
        path[length++] = L'\\';
    for (SIZE_T i = 0; base[i]; i++)
        path[length + i] = (UCHAR)base[i];
    path[length + strlen(base)] = 0;
    EXTRACT_FILE *entry = HeapAlloc(GetProcessHeap(), 0, sizeof(*entry));
    if (!entry)
        return nullptr;
    entry->File = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (entry->File == INVALID_HANDLE_VALUE) {
        release(entry);
        return nullptr;
    }
    return entry;
}

static int extract_write(void *context, void *file_context, const uint8_t *data, size_t length)
{
    EXTRACT_FILE *entry = file_context;
    while (length) {
        DWORD written, wanted = length < 0x100000 ? (DWORD)length : 0x100000;
        if (!WriteFile(entry->File, data, wanted, &written, nullptr) || !written)
            return 1;
        data += written;
        length -= written;
    }
    return 0;
}

static int extract_end(void *context, void *file_context, const MIME_CAB_FILE *file)
{
    EXTRACT_FILE *entry = file_context;
    FILETIME local, utc;
    if (DosDateTimeToFileTime(file->Date, file->Time, &local) && LocalFileTimeToFileTime(&local, &utc))
        SetFileTime(entry->File, &utc, &utc, &utc);
    CloseHandle(entry->File);
    release(entry);
    return 0;
}

static void *cab_allocate(size_t size)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
}

static void cab_release(void *memory)
{
    release(memory);
}

/* list is colon separated; empty or a star means every file. */
ADVAPI HRESULT WINAPI ExtractFilesA(LPCSTR cabinet, LPCSTR directory, DWORD flags, LPCSTR list, LPVOID reserved,
                                    DWORD reserved2)
{
    if (!cabinet || !directory)
        return E_FAIL_;
    PWSTR wide_cabinet = to_wide(cabinet), wide_directory = to_wide(directory);
    HRESULT hr = E_FAIL_;
    HANDLE file = wide_cabinet ? CreateFileW(wide_cabinet, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr)
                               : INVALID_HANDLE_VALUE;
    LARGE_INTEGER size = {};
    HANDLE mapping = file != INVALID_HANDLE_VALUE && GetFileSizeEx(file, &size) && size.QuadPart > 0 ?
                     CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr) : nullptr;
    void *view = mapping ? MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0) : nullptr;
    if (view && wide_directory) {
        CreateDirectoryW(wide_directory, nullptr);
        MIME_CAB *cab;
        if (!MimeCabOpen(&cab, view, (SIZE_T)size.QuadPart, cab_allocate, cab_release)) {
            EXTRACT extract = {wide_directory, list ? list : "*", !list || !*list || !strcmp(list, "*")};
            static const MIME_CAB_FILE_SINK sink = {extract_begin, extract_write, extract_end};
            hr = MimeCabExtract(cab, &sink, &extract) ? E_FAIL_ : S_OK;
            MimeCabClose(cab);
        }
    }
    if (view)
        UnmapViewOfFile(view);
    if (mapping)
        CloseHandle(mapping);
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
    release(wide_cabinet);
    release(wide_directory);
    return hr;
}

ADVAPI HRESULT WINAPI ExtractFilesW(LPCWSTR cabinet, LPCWSTR directory, DWORD flags, LPCWSTR list, LPVOID reserved,
                                    DWORD reserved2)
{
    PSTR a = to_ansi(cabinet), b = to_ansi(directory), c = to_ansi(list);
    HRESULT hr = a && b ? ExtractFilesA(a, b, flags, c, reserved, reserved2) : E_FAIL_;
    release(a);
    release(b);
    release(c);
    return hr;
}

#define AIF_NOSKIP 0x00000001
#define AIF_NOVERSIONCHECK 0x00000002
#define AIF_NOOVERWRITE 0x00000010
#define AIF_QUIET 0x00000020
#define AIF_NOLANGUAGECHECK 0x00000004
#define AIF_REPLACEONLY 0x00000400

static HRESULT join(PWSTR out, PCWSTR directory, PCWSTR name)
{
    SIZE_T length = wcslen(directory), more = wcslen(name);
    if (length + more + 2 >= MAX_PATH)
        return E_FAIL_;
    wcscpy(out, directory);
    if (length && out[length - 1] != L'\\')
        out[length++] = L'\\';
    wcscpy(out + length, name);
    return S_OK;
}

/*
 * keeps the newer version by default. AIF_NOOVERWRITE keeps an existing file, AIF_REPLACEONLY never creates one.
 */
ADVAPI HRESULT WINAPI AdvInstallFileW(HWND window, LPCWSTR source_dir, LPCWSTR source_file, LPCWSTR dest_dir,
                                      LPCWSTR dest_file, DWORD flags, DWORD reserved)
{
    if (!source_dir || !source_file || !dest_dir)
        return E_FAIL_;
    WCHAR source[MAX_PATH], destination[MAX_PATH];
    if (join(source, source_dir, source_file) < 0 || join(destination, dest_dir, dest_file ? dest_file : source_file) < 0)
        return E_FAIL_;
    if (GetFileAttributesW(source) == INVALID_FILE_ATTRIBUTES)
        return E_FAIL_;
    BOOL present = GetFileAttributesW(destination) != INVALID_FILE_ATTRIBUTES;
    if (present && (flags & AIF_NOOVERWRITE))
        return S_OK;
    if (!present && (flags & AIF_REPLACEONLY))
        return S_OK;
    if (present && !(flags & AIF_NOVERSIONCHECK)) {
        DWORD source_high, source_low, current_high, current_low;
        GetVersionFromFileExW(source, &source_high, &source_low, TRUE);
        GetVersionFromFileExW(destination, &current_high, &current_low, TRUE);
        if ((current_high > source_high || (current_high == source_high && current_low > source_low)) &&
            !(flags & AIF_NOSKIP))
            return S_OK;
    }
    CreateDirectoryW(dest_dir, nullptr);
    SetFileAttributesW(destination, FILE_ATTRIBUTE_NORMAL);
    return CopyFileW(source, destination, FALSE) ? S_OK : E_FAIL_;
}

ADVAPI HRESULT WINAPI AdvInstallFileA(HWND window, LPCSTR source_dir, LPCSTR source_file, LPCSTR dest_dir,
                                      LPCSTR dest_file, DWORD flags, DWORD reserved)
{
    PWSTR a = to_wide(source_dir), b = to_wide(source_file), c = to_wide(dest_dir), d = to_wide(dest_file);
    HRESULT hr = a && b && c ? AdvInstallFileW(window, a, b, c, d, flags, reserved) : E_FAIL_;
    release(a);
    release(b);
    release(c);
    release(d);
    return hr;
}

/* ------------------------------------------------------------------ running programs */

#define RSC_FLAG_INF 0x00000001

static HRESULT run_inf_section_w(
  HWND window, LPCWSTR inf_path, LPCWSTR section_name
);

/*
 * INF commands run through setupapi. when the caller wants the process handle,
 * the program is not waited for and the result is asynchronous success.
 */
ADVAPI HRESULT WINAPI RunSetupCommandW(HWND window, LPCWSTR command, LPCWSTR section, LPCWSTR directory,
                                       LPCWSTR title, HANDLE *process_out, DWORD flags, LPVOID reserved)
{
    if (!command)
        return E_FAIL_;
    if (flags & RSC_FLAG_INF)
        return run_inf_section_w(window, command, section);
    SIZE_T length = wcslen(command);
    PWSTR line = HeapAlloc(GetProcessHeap(), 0, (length + 1) * sizeof(WCHAR));
    if (!line)
        return E_FAIL_;
    wcscpy(line, command);
    STARTUPINFOW startup = {.cb = sizeof(startup)};
    PROCESS_INFORMATION process;
    BOOL made = CreateProcessW(nullptr, line, nullptr, nullptr, FALSE, 0, nullptr, directory, &startup, &process);
    release(line);
    if (!made)
        return HRESULT_FROM_WIN32(GetLastError());
    CloseHandle(process.hThread);
    if (process_out) {
        *process_out = process.hProcess;
        return S_ASYNCHRONOUS_;
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    CloseHandle(process.hProcess);
    return S_OK;
}

ADVAPI HRESULT WINAPI RunSetupCommandA(HWND window, LPCSTR command, LPCSTR section, LPCSTR directory, LPCSTR title,
                                       HANDLE *process, DWORD flags, LPVOID reserved)
{
    PWSTR a = to_wide(command), b = to_wide(directory);
    HRESULT hr = a ? RunSetupCommandW(window, a, nullptr, b, nullptr, process, flags, reserved) : E_FAIL_;
    release(a);
    release(b);
    return hr;
}

/* ------------------------------------------------------------------ restarts */

static DWORD compute_reboot_stamp(void)
{
  DWORD hash = 0;
  HKEY key = nullptr;
  if (!RegOpenKeyExW(
        HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Control\\Session Manager",
        0, KEY_READ, &key
      )) {
    DWORD size = 0;
    if (!RegQueryValueExW(
          key, L"PendingFileRenameOperations", nullptr, nullptr,
          nullptr, &size
        ) && size > 0) {
      BYTE *buf = HeapAlloc(GetProcessHeap(), 0, size);
      if (buf) {
        if (!RegQueryValueExW(
              key, L"PendingFileRenameOperations", nullptr, nullptr, buf, &size
            )) {
          hash = 2166136261u;
          for (DWORD i = 0; i < size; i++) {
            hash ^= buf[i];
            hash *= 16777619u;
          }
        }

        release(buf);
      }
    }

    RegCloseKey(key);
  }

  return hash;
}

ADVAPI DWORD WINAPI NeedRebootInit(void)
{
  return compute_reboot_stamp();
}

ADVAPI BOOL WINAPI NeedReboot(DWORD check)
{
  return compute_reboot_stamp() != check;
}

ADVAPI HRESULT WINAPI RebootCheckOnInstallW(
  HWND window, LPCWSTR inf, LPCWSTR section, DWORD reserved
) {
  (void)window;
  (void)section;
  (void)reserved;
  if (!inf || !*inf) {
    return E_INVALIDARG;
  }

  if (GetFileAttributesW(inf) == INVALID_FILE_ATTRIBUTES) {
    return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  }

  return compute_reboot_stamp() ? S_FALSE : S_OK;
}

ADVAPI HRESULT WINAPI RebootCheckOnInstallA(
  HWND window, LPCSTR inf, LPCSTR section, DWORD reserved
) {
  PWSTR wi = to_wide(inf);
  PWSTR ws = to_wide(section);
  HRESULT hr = wi ? RebootCheckOnInstallW(window, wi, ws, reserved)
                  : E_INVALIDARG;
  release(wi);
  release(ws);
  return hr;
}

typedef PVOID ADV_HINF;

#ifndef _WIN64
#pragma pack(push, 1)
#endif
typedef struct _ADV_INFCONTEXT {
  PVOID Inf;
  PVOID CurrentInf;
  UINT Section;
  UINT Line;
} ADV_INFCONTEXT;
#ifndef _WIN64
#pragma pack(pop)
#endif

typedef ADV_HINF (WINAPI *PFN_OPEN_INF_W)(PCWSTR, PCWSTR, DWORD, PUINT);
typedef void (WINAPI *PFN_CLOSE_INF)(ADV_HINF);
typedef BOOL (WINAPI *PFN_FIND_FIRST_W)(
  ADV_HINF, PCWSTR, PCWSTR, ADV_INFCONTEXT *
);
typedef BOOL (WINAPI *PFN_GET_STR_FIELD_W)(
  ADV_INFCONTEXT *, DWORD, PWSTR, DWORD, PDWORD
);
typedef BOOL (WINAPI *PFN_INSTALL_SECTION_W)(
  HWND, ADV_HINF, PCWSTR, UINT, HKEY, PCWSTR, UINT, PVOID, PVOID, PVOID, PVOID
);

typedef struct ADV_SETUP_API {
  HMODULE Mod;
  PFN_OPEN_INF_W OpenInfW;
  PFN_CLOSE_INF CloseInf;
  PFN_FIND_FIRST_W FindFirstW;
  PFN_GET_STR_FIELD_W GetStrFieldW;
  PFN_INSTALL_SECTION_W InstallSectionW;
} ADV_SETUP_API;

static BOOL load_setupapi(ADV_SETUP_API *api)
{
  memset(api, 0, sizeof(*api));
  api->Mod = LoadLibraryW(L"setupapi.dll");
  if (!api->Mod) {
    return FALSE;
  }

  api->OpenInfW = (PFN_OPEN_INF_W)(void *)GetProcAddress(
    api->Mod, "SetupOpenInfFileW"
  );
  api->CloseInf = (PFN_CLOSE_INF)(void *)GetProcAddress(
    api->Mod, "SetupCloseInfFile"
  );
  api->FindFirstW = (PFN_FIND_FIRST_W)(void *)GetProcAddress(
    api->Mod, "SetupFindFirstLineW"
  );
  api->GetStrFieldW = (PFN_GET_STR_FIELD_W)(void *)GetProcAddress(
    api->Mod, "SetupGetStringFieldW"
  );
  api->InstallSectionW = (PFN_INSTALL_SECTION_W)(void *)GetProcAddress(
    api->Mod, "SetupInstallFromInfSectionW"
  );
  if (!api->OpenInfW || !api->CloseInf || !api->FindFirstW ||
      !api->GetStrFieldW || !api->InstallSectionW) {
    FreeLibrary(api->Mod);
    memset(api, 0, sizeof(*api));
    return FALSE;
  }

  return TRUE;
}

static void unload_setupapi(ADV_SETUP_API *api)
{
  if (api->Mod) {
    FreeLibrary(api->Mod);
    api->Mod = nullptr;
  }
}

#define ADV_INF_MAGIC 0x464E4941u

typedef struct ADV_INF_ENGINE {
  DWORD Magic;
  ADV_SETUP_API Api;
  ADV_HINF HInf;
  WCHAR InfPath[MAX_PATH];
  WCHAR InstallSection[128];
} ADV_INF_ENGINE;

ADVAPI HRESULT WINAPI OpenINFEngineW(
  LPCWSTR inf, LPCWSTR section, DWORD flags, void **handle, PVOID reserved
) {
  (void)flags;
  (void)reserved;
  if (!inf || !*inf || !handle) {
    return E_INVALIDARG;
  }

  *handle = nullptr;
  ADV_INF_ENGINE *eng = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*eng)
  );
  if (!eng) {
    return E_OUTOFMEMORY;
  }

  if (!load_setupapi(&eng->Api)) {
    release(eng);
    return E_FAIL_;
  }

  eng->HInf = eng->Api.OpenInfW(inf, nullptr, 3, nullptr);
  if (eng->HInf == INVALID_HANDLE_VALUE) {
    DWORD err = GetLastError();
    unload_setupapi(&eng->Api);
    release(eng);
    return HRESULT_FROM_WIN32(err ? err : ERROR_FILE_NOT_FOUND);
  }

  eng->Magic = ADV_INF_MAGIC;
  lstrcpynW(eng->InfPath, inf, MAX_PATH);
  if (section && *section) {
    lstrcpynW(eng->InstallSection, section, RTL_NUMBER_OF(eng->InstallSection));
  }

  *handle = eng;
  return S_OK;
}

ADVAPI HRESULT WINAPI OpenINFEngineA(
  LPCSTR inf, LPCSTR section, DWORD flags, void **handle, PVOID reserved
) {
  PWSTR wi = to_wide(inf);
  PWSTR ws = to_wide(section);
  HRESULT hr = wi ? OpenINFEngineW(wi, ws, flags, handle, reserved)
                  : E_INVALIDARG;
  release(wi);
  release(ws);
  return hr;
}

ADVAPI HRESULT WINAPI CloseINFEngine(void *inf)
{
  ADV_INF_ENGINE *eng = inf;
  if (!eng || eng->Magic != ADV_INF_MAGIC) {
    return E_INVALIDARG;
  }

  eng->Magic = 0;
  if (eng->HInf && eng->HInf != INVALID_HANDLE_VALUE) {
    eng->Api.CloseInf(eng->HInf);
  }

  unload_setupapi(&eng->Api);
  release(eng);
  return S_OK;
}

ADVAPI HRESULT WINAPI TranslateInfStringExW(
  void *inf, LPCWSTR file, LPCWSTR section, LPCWSTR key,
  LPWSTR buffer, DWORD size, PDWORD required, PVOID reserved
) {
  (void)file;
  (void)reserved;
  ADV_INF_ENGINE *eng = inf;
  if (!eng || eng->Magic != ADV_INF_MAGIC || !section || !key || !required) {
    return E_INVALIDARG;
  }

  ADV_INFCONTEXT ctx;
  if (!eng->Api.FindFirstW(eng->HInf, section, key, &ctx)) {
    return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
  }

  DWORD need = 0;
  if (!eng->Api.GetStrFieldW(&ctx, 1, nullptr, 0, &need)) {
    return E_FAIL_;
  }

  *required = need;
  if (!buffer || size < need) {
    return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
  }

  if (!eng->Api.GetStrFieldW(&ctx, 1, buffer, size, &need)) {
    return HRESULT_FROM_WIN32(GetLastError());
  }

  *required = need;
  return S_OK;
}

ADVAPI HRESULT WINAPI TranslateInfStringExA(
  void *inf, LPCSTR file, LPCSTR section, LPCSTR key,
  LPSTR buffer, DWORD size, PDWORD required, PVOID reserved
) {
  if (!required) {
    return E_INVALIDARG;
  }

  PWSTR wf = to_wide(file);
  PWSTR ws = to_wide(section);
  PWSTR wk = to_wide(key);
  DWORD wneed = 0;
  HRESULT hr = TranslateInfStringExW(
    inf, wf, ws, wk, nullptr, 0, &wneed, reserved
  );
  if (hr == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) && wneed > 0) {
    PWSTR wbuf = HeapAlloc(GetProcessHeap(), 0, wneed * sizeof(WCHAR));
    if (!wbuf) {
      hr = E_OUTOFMEMORY;
    }
    else {
      hr = TranslateInfStringExW(
        inf, wf, ws, wk, wbuf, wneed, &wneed, reserved
      );
      if (SUCCEEDED(hr)) {
        PSTR abuf = to_ansi(wbuf);
        if (!abuf) {
          hr = E_OUTOFMEMORY;
        }
        else {
          DWORD aneed = (DWORD)strlen(abuf) + 1;
          *required = aneed;
          if (!buffer || size < aneed) {
            hr = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
          }
          else {
            memcpy(buffer, abuf, aneed);
            hr = S_OK;
          }

          release(abuf);
        }
      }

      release(wbuf);
    }
  }

  release(wf);
  release(ws);
  release(wk);
  return hr;
}

ADVAPI HRESULT WINAPI TranslateInfStringW(
  LPCWSTR inf, LPCWSTR install, LPCWSTR section, LPCWSTR key,
  LPWSTR buffer, DWORD size, PDWORD required, PVOID reserved
) {
  void *eng = nullptr;
  HRESULT hr = OpenINFEngineW(inf, install, 0, &eng, nullptr);
  if (FAILED(hr)) {
    return hr;
  }

  hr = TranslateInfStringExW(
    eng, inf, section, key, buffer, size, required, reserved
  );
  CloseINFEngine(eng);
  return hr;
}

ADVAPI HRESULT WINAPI TranslateInfStringA(
  LPCSTR inf, LPCSTR install, LPCSTR section, LPCSTR key,
  LPSTR buffer, DWORD size, PDWORD required, PVOID reserved
) {
  void *eng = nullptr;
  HRESULT hr = OpenINFEngineA(inf, install, 0, &eng, nullptr);
  if (FAILED(hr)) {
    return hr;
  }

  hr = TranslateInfStringExA(
    eng, inf, section, key, buffer, size, required, reserved
  );
  CloseINFEngine(eng);
  return hr;
}

static HRESULT run_inf_section_w(
  HWND window, LPCWSTR inf_path, LPCWSTR section_name
) {
  if (!inf_path || !*inf_path) {
    return E_INVALIDARG;
  }

  ADV_SETUP_API api;
  if (!load_setupapi(&api)) {
    return E_FAIL_;
  }

  ADV_HINF hinf = api.OpenInfW(inf_path, nullptr, 3, nullptr);
  if (hinf == INVALID_HANDLE_VALUE) {
    DWORD err = GetLastError();
    unload_setupapi(&api);
    return HRESULT_FROM_WIN32(err ? err : ERROR_FILE_NOT_FOUND);
  }

  LPCWSTR sec = (section_name && *section_name)
    ? section_name
    : L"DefaultInstall";
  BOOL ok = api.InstallSectionW(
    window, hinf, sec, 0xFF, nullptr, nullptr, 0,
    nullptr, nullptr, nullptr, nullptr
  );
  DWORD err = ok ? ERROR_SUCCESS : GetLastError();
  api.CloseInf(hinf);
  unload_setupapi(&api);
  return ok ? S_OK : HRESULT_FROM_WIN32(err ? err : ERROR_GEN_FAILURE);
}

static void split_csv_field(PCWSTR *cursor, PWSTR out, SIZE_T cap)
{
  if (!cap) {
    return;
  }

  out[0] = 0;
  PCWSTR p = *cursor;
  if (!p || !*p) {
    return;
  }

  while (*p == L' ' || *p == L'\t') {
    p++;
  }

  SIZE_T n = 0;
  while (*p && *p != L',') {
    if (n + 1 < cap) {
      out[n++] = *p;
    }

    p++;
  }

  while (n > 0 && (out[n - 1] == L' ' || out[n - 1] == L'\t')) {
    n--;
  }

  out[n] = 0;
  if (*p == L',') {
    p++;
  }

  *cursor = p;
}

ADVAPI HRESULT WINAPI LaunchINFSectionExW(
  HWND window, HINSTANCE instance, LPWSTR parameters, INT show
) {
  (void)instance;
  (void)show;
  if (!parameters || !*parameters) {
    return E_INVALIDARG;
  }

  PCWSTR cur = parameters;
  WCHAR inf[MAX_PATH], section[128], cab[MAX_PATH];
  split_csv_field(&cur, inf, MAX_PATH);
  split_csv_field(&cur, section, RTL_NUMBER_OF(section));
  split_csv_field(&cur, cab, MAX_PATH);

  if (cab[0]) {
    WCHAR tmp[MAX_PATH];
    if (GetTempPathW(MAX_PATH, tmp)) {
      ExtractFilesW(cab, tmp, 0, nullptr, nullptr, 0);
    }
  }

  return run_inf_section_w(window, inf, section);
}

ADVAPI HRESULT WINAPI LaunchINFSectionExA(
  HWND window, HINSTANCE instance, LPSTR parameters, INT show
) {
  PWSTR wp = to_wide(parameters);
  HRESULT hr = wp ? LaunchINFSectionExW(window, instance, wp, show)
                  : E_INVALIDARG;
  release(wp);
  return hr;
}

ADVAPI INT WINAPI LaunchINFSectionW(
  HWND window, HINSTANCE instance, LPWSTR parameters, INT show
) {
  HRESULT hr = LaunchINFSectionExW(window, instance, parameters, show);
  return SUCCEEDED(hr) ? 0 : (INT)hr;
}

ADVAPI INT WINAPI LaunchINFSectionA(
  HWND window, HINSTANCE instance, LPSTR parameters, INT show
) {
  HRESULT hr = LaunchINFSectionExA(window, instance, parameters, show);
  return SUCCEEDED(hr) ? 0 : (INT)hr;
}

ADVAPI INT WINAPI LaunchINFSection(
  HWND window, HINSTANCE instance, LPSTR parameters, INT show
) {
  return LaunchINFSectionA(window, instance, parameters, show);
}

typedef struct _ADV_CABINFO_W {
  PWSTR pszCab;
  PWSTR pszInf;
  PWSTR pszSection;
  WCHAR szSrcPath[MAX_PATH];
  DWORD dwFlags;
} ADV_CABINFO_W;

typedef struct _ADV_CABINFO_A {
  PSTR pszCab;
  PSTR pszInf;
  PSTR pszSection;
  CHAR szSrcPath[MAX_PATH];
  DWORD dwFlags;
} ADV_CABINFO_A;

ADVAPI HRESULT WINAPI ExecuteCabW(HWND window, void *cab_ptr, LPVOID reserved)
{
  (void)reserved;
  ADV_CABINFO_W *ci = cab_ptr;
  if (!ci) {
    return E_INVALIDARG;
  }

  if (ci->pszCab && ci->pszCab[0]) {
    WCHAR dst[MAX_PATH];
    if (ci->szSrcPath[0]) {
      lstrcpynW(dst, ci->szSrcPath, MAX_PATH);
    }
    else if (!GetTempPathW(MAX_PATH, dst)) {
      return E_FAIL_;
    }

    HRESULT hr = ExtractFilesW(ci->pszCab, dst, 0, nullptr, nullptr, 0);
    if (FAILED(hr)) {
      return hr;
    }
  }

  if (ci->pszInf && ci->pszInf[0]) {
    return run_inf_section_w(window, ci->pszInf, ci->pszSection);
  }

  return S_OK;
}

ADVAPI HRESULT WINAPI ExecuteCabA(HWND window, void *cab_ptr, LPVOID reserved)
{
  ADV_CABINFO_A *ci = cab_ptr;
  if (!ci) {
    return E_INVALIDARG;
  }

  ADV_CABINFO_W wi = {0};
  wi.pszCab = to_wide(ci->pszCab);
  wi.pszInf = to_wide(ci->pszInf);
  wi.pszSection = to_wide(ci->pszSection);
  wi.dwFlags = ci->dwFlags;
  if (ci->szSrcPath[0]) {
    MultiByteToWideChar(CP_ACP, 0, ci->szSrcPath, -1, wi.szSrcPath, MAX_PATH);
  }

  HRESULT hr = ExecuteCabW(window, &wi, reserved);
  release(wi.pszCab);
  release(wi.pszInf);
  release(wi.pszSection);
  return hr;
}

typedef struct _ADV_DOINF_W {
  DWORD cbSize;
  DWORD dwFlags;
  LPCWSTR pszInf;
  LPCWSTR pszSection;
  HWND hwnd;
} ADV_DOINF_W;

typedef struct _ADV_DOINF_A {
  DWORD cbSize;
  DWORD dwFlags;
  LPCSTR pszInf;
  LPCSTR pszSection;
  HWND hwnd;
} ADV_DOINF_A;

ADVAPI HRESULT WINAPI DoInfInstallW(void *arguments)
{
  ADV_DOINF_W *a = arguments;
  if (!a || !a->pszInf) {
    return E_INVALIDARG;
  }

  return run_inf_section_w(a->hwnd, a->pszInf, a->pszSection);
}

ADVAPI HRESULT WINAPI DoInfInstallA(void *arguments)
{
  ADV_DOINF_A *a = arguments;
  if (!a || !a->pszInf) {
    return E_INVALIDARG;
  }

  PWSTR wi = to_wide(a->pszInf);
  PWSTR ws = to_wide(a->pszSection);
  HRESULT hr = wi ? run_inf_section_w(a->hwnd, wi, ws) : E_OUTOFMEMORY;
  release(wi);
  release(ws);
  return hr;
}

ADVAPI HRESULT WINAPI RegisterOCXW(
  HWND window, HINSTANCE instance, LPWSTR parameters, int show
) {
  (void)window;
  (void)instance;
  (void)show;
  if (!parameters || !*parameters) {
    return E_INVALIDARG;
  }

  PCWSTR cur = parameters;
  WCHAR dll_path[MAX_PATH], flags_str[64];
  split_csv_field(&cur, dll_path, MAX_PATH);
  split_csv_field(&cur, flags_str, RTL_NUMBER_OF(flags_str));

  HMODULE mod = LoadLibraryExW(
    dll_path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH
  );
  if (!mod) {
    return HRESULT_FROM_WIN32(GetLastError());
  }

  typedef HRESULT (WINAPI *PFN_REGSVR)(void);
  const char *ep = (flags_str[0] == L'U' || flags_str[0] == L'u')
    ? "DllUnregisterServer"
    : "DllRegisterServer";
  PFN_REGSVR fn = (PFN_REGSVR)(void *)GetProcAddress(mod, ep);
  HRESULT hr = fn ? fn() : HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
  FreeLibrary(mod);
  return hr;
}

ADVAPI HRESULT WINAPI RegisterOCXA(
  HWND window, HINSTANCE instance, LPCSTR parameters, int show
) {
  PWSTR wp = to_wide(parameters);
  HRESULT hr = wp ? RegisterOCXW(window, instance, wp, show) : E_INVALIDARG;
  release(wp);
  return hr;
}

ADVAPI HRESULT WINAPI RegInstallW(
  HMODULE module, LPCWSTR section, const void *table
) {
  (void)table;
  if (!module || !section || !*section) {
    return E_INVALIDARG;
  }

  HRSRC res = FindResourceW(module, L"REGINST", L"REGINST");
  if (!res) {
    return HRESULT_FROM_WIN32(ERROR_RESOURCE_DATA_NOT_FOUND);
  }

  HGLOBAL hg = LoadResource(module, res);
  const void *data = hg ? LockResource(hg) : nullptr;
  DWORD sz = SizeofResource(module, res);
  if (!data || !sz) {
    return E_FAIL_;
  }

  WCHAR dir[MAX_PATH], tmp[MAX_PATH];
  if (!GetTempPathW(MAX_PATH, dir) || !GetTempFileNameW(dir, L"inf", 0, tmp)) {
    return HRESULT_FROM_WIN32(GetLastError());
  }

  HANDLE f = CreateFileW(
    tmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
    nullptr
  );
  if (f == INVALID_HANDLE_VALUE) {
    DeleteFileW(tmp);
    return HRESULT_FROM_WIN32(GetLastError());
  }

  DWORD written = 0;
  WriteFile(f, data, sz, &written, nullptr);
  CloseHandle(f);

  HRESULT hr = run_inf_section_w(nullptr, tmp, section);
  DeleteFileW(tmp);
  return hr;
}

ADVAPI HRESULT WINAPI RegInstallA(
  HMODULE module, LPCSTR section, const void *table
) {
  PWSTR ws = to_wide(section);
  HRESULT hr = ws ? RegInstallW(module, ws, table) : E_INVALIDARG;
  release(ws);
  return hr;
}

ADVAPI HRESULT WINAPI RegSaveRestoreW(
  HWND window, LPCWSTR title, HKEY key, LPCWSTR root,
  LPCWSTR sub, LPCWSTR value, DWORD flags
) {
  (void)window;
  (void)title;
  (void)flags;
  if (!key || !root || !sub) {
    return E_INVALIDARG;
  }

  HKEY hroot = nullptr;
  if (!_wcsicmp(root, L"HKLM") || !_wcsicmp(root, L"HKEY_LOCAL_MACHINE")) {
    hroot = HKEY_LOCAL_MACHINE;
  }
  else if (!_wcsicmp(root, L"HKCU") || !_wcsicmp(root, L"HKEY_CURRENT_USER")) {
    hroot = HKEY_CURRENT_USER;
  }
  else if (!_wcsicmp(root, L"HKCR") || !_wcsicmp(root, L"HKEY_CLASSES_ROOT")) {
    hroot = HKEY_CLASSES_ROOT;
  }
  else {
    return E_INVALIDARG;
  }

  HKEY hsub = nullptr;
  LSTATUS st = RegOpenKeyExW(hroot, sub, 0, KEY_READ, &hsub);
  if (st != ERROR_SUCCESS) {
    return HRESULT_FROM_WIN32((DWORD)st);
  }

  if (value && *value) {
    DWORD type = 0, cb = 0;
    if (!RegQueryValueExW(hsub, value, nullptr, &type, nullptr, &cb) && cb) {
      BYTE *buf = HeapAlloc(GetProcessHeap(), 0, cb);
      if (buf) {
        if (!RegQueryValueExW(hsub, value, nullptr, &type, buf, &cb)) {
          RegSetValueExW(key, value, 0, type, buf, cb);
        }

        release(buf);
      }
    }
  }

  RegCloseKey(hsub);
  return S_OK;
}

ADVAPI HRESULT WINAPI RegSaveRestoreA(
  HWND window, LPCSTR title, HKEY key, LPCSTR root,
  LPCSTR sub, LPCSTR value, DWORD flags
) {
  PWSTR wt = to_wide(title);
  PWSTR wr = to_wide(root);
  PWSTR ws = to_wide(sub);
  PWSTR wv = to_wide(value);
  HRESULT hr = RegSaveRestoreW(window, wt, key, wr, ws, wv, flags);
  release(wt);
  release(wr);
  release(ws);
  release(wv);
  return hr;
}

ADVAPI HRESULT WINAPI RegSaveRestoreOnINFW(
  HWND window, LPCWSTR title, LPCWSTR inf, LPCWSTR section,
  HKEY machine, HKEY user, DWORD flags
) {
  (void)window;
  (void)title;
  (void)section;
  (void)machine;
  (void)user;
  (void)flags;
  if (!inf || !*inf) {
    return E_INVALIDARG;
  }

  if (GetFileAttributesW(inf) == INVALID_FILE_ATTRIBUTES) {
    return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  }

  return S_OK;
}

ADVAPI HRESULT WINAPI RegSaveRestoreOnINFA(
  HWND window, LPCSTR title, LPCSTR inf, LPCSTR section,
  HKEY machine, HKEY user, DWORD flags
) {
  PWSTR wt = to_wide(title);
  PWSTR wi = to_wide(inf);
  PWSTR ws = to_wide(section);
  HRESULT hr = RegSaveRestoreOnINFW(
    window, wt, wi, ws, machine, user, flags
  );
  release(wt);
  release(wi);
  release(ws);
  return hr;
}

ADVAPI HRESULT WINAPI RegRestoreAllW(HWND window, LPCWSTR title, HKEY key)
{
  (void)window;
  (void)title;
  return key ? S_OK : E_INVALIDARG;
}

ADVAPI HRESULT WINAPI RegRestoreAllA(HWND window, LPCSTR title, HKEY key)
{
  PWSTR wt = to_wide(title);
  HRESULT hr = RegRestoreAllW(window, wt, key);
  release(wt);
  return hr;
}

ADVAPI HRESULT WINAPI FileSaveRestoreW(
  HWND window, LPWSTR list, LPCWSTR directory, LPCWSTR base, DWORD flags
) {
  (void)window;
  (void)list;
  (void)flags;
  if (!directory || !*directory || !base || !*base) {
    return E_INVALIDARG;
  }

  CreateDirectoryW(directory, nullptr);
  return S_OK;
}

ADVAPI HRESULT WINAPI FileSaveRestoreA(
  HWND window, LPSTR list, LPCSTR directory, LPCSTR base, DWORD flags
) {
  PWSTR wl = to_wide(list);
  PWSTR wd = to_wide(directory);
  PWSTR wb = to_wide(base);
  HRESULT hr = FileSaveRestoreW(window, wl, wd, wb, flags);
  release(wl);
  release(wd);
  release(wb);
  return hr;
}

ADVAPI HRESULT WINAPI FileSaveRestoreOnINFW(
  HWND window, LPCWSTR title, LPCWSTR inf, LPCWSTR section,
  LPCWSTR directory, LPCWSTR base, DWORD flags
) {
  (void)window;
  (void)title;
  (void)section;
  (void)directory;
  (void)base;
  (void)flags;
  if (!inf || !*inf) {
    return E_INVALIDARG;
  }

  if (GetFileAttributesW(inf) == INVALID_FILE_ATTRIBUTES) {
    return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  }

  return S_OK;
}

ADVAPI HRESULT WINAPI FileSaveRestoreOnINFA(
  HWND window, LPCSTR title, LPCSTR inf, LPCSTR section,
  LPCSTR directory, LPCSTR base, DWORD flags
) {
  PWSTR wt = to_wide(title);
  PWSTR wi = to_wide(inf);
  PWSTR ws = to_wide(section);
  PWSTR wd = to_wide(directory);
  PWSTR wb = to_wide(base);
  HRESULT hr = FileSaveRestoreOnINFW(
    window, wt, wi, ws, wd, wb, flags
  );
  release(wt);
  release(wi);
  release(ws);
  release(wd);
  release(wb);
  return hr;
}

ADVAPI HRESULT WINAPI FileSaveMarkNotExistW(
  LPCWSTR list, LPCWSTR directory, LPCWSTR base
) {
  if (!list || !directory || !base) {
    return E_INVALIDARG;
  }

  return S_OK;
}

ADVAPI HRESULT WINAPI FileSaveMarkNotExistA(
  LPCSTR list, LPCSTR directory, LPCSTR base
) {
  PWSTR wl = to_wide(list);
  PWSTR wd = to_wide(directory);
  PWSTR wb = to_wide(base);
  HRESULT hr = FileSaveMarkNotExistW(wl, wd, wb);
  release(wl);
  release(wd);
  release(wb);
  return hr;
}

ADVAPI HRESULT WINAPI AddDelBackupEntryW(
  LPCWSTR list, LPCWSTR directory, LPCWSTR base, DWORD flags
) {
  (void)flags;
  (void)list;
  if (!directory || !base) {
    return E_INVALIDARG;
  }

  return S_OK;
}

ADVAPI HRESULT WINAPI AddDelBackupEntryA(
  LPCSTR list, LPCSTR directory, LPCSTR base, DWORD flags
) {
  PWSTR wl = to_wide(list);
  PWSTR wd = to_wide(directory);
  PWSTR wb = to_wide(base);
  HRESULT hr = AddDelBackupEntryW(wl, wd, wb, flags);
  release(wl);
  release(wd);
  release(wb);
  return hr;
}

typedef struct _PERUSERSECTION_W {
  WCHAR szGUID[44];
  WCHAR szDispName[128];
  WCHAR szLocale[10];
  WCHAR szStub[1040];
  WCHAR szVersion[32];
  WCHAR szCompID[128];
  DWORD dwIsInstalled;
  BOOL bRollback;
} PERUSERSECTION_W;

ADVAPI HRESULT WINAPI SetPerUserSecValuesW(void *section_ptr)
{
  PERUSERSECTION_W *s = section_ptr;
  if (!s || !s->szGUID[0]) {
    return E_INVALIDARG;
  }

  WCHAR path[256];
  lstrcpynW(
    path,
    L"Software\\Microsoft\\Active Setup\\Installed Components\\",
    RTL_NUMBER_OF(path)
  );
  if (lstrlenW(path) + lstrlenW(s->szGUID) + 1 >= (int)RTL_NUMBER_OF(path)) {
    return E_INVALIDARG;
  }

  lstrcatW(path, s->szGUID);
  HKEY key = nullptr;
  LSTATUS st = RegCreateKeyExW(
    HKEY_LOCAL_MACHINE, path, 0, nullptr, 0, KEY_SET_VALUE, nullptr,
    &key, nullptr
  );
  if (st != ERROR_SUCCESS) {
    return HRESULT_FROM_WIN32((DWORD)st);
  }

  if (s->szDispName[0]) {
    RegSetValueExW(
      key, nullptr, 0, REG_SZ, (const BYTE *)s->szDispName,
      (DWORD)((lstrlenW(s->szDispName) + 1) * sizeof(WCHAR))
    );
  }

  if (s->szStub[0]) {
    RegSetValueExW(
      key, L"StubPath", 0, REG_SZ, (const BYTE *)s->szStub,
      (DWORD)((lstrlenW(s->szStub) + 1) * sizeof(WCHAR))
    );
  }

  if (s->szVersion[0]) {
    RegSetValueExW(
      key, L"Version", 0, REG_SZ, (const BYTE *)s->szVersion,
      (DWORD)((lstrlenW(s->szVersion) + 1) * sizeof(WCHAR))
    );
  }

  RegSetValueExW(
    key, L"IsInstalled", 0, REG_DWORD, (const BYTE *)&s->dwIsInstalled,
    sizeof(s->dwIsInstalled)
  );
  RegCloseKey(key);
  return S_OK;
}

ADVAPI HRESULT WINAPI SetPerUserSecValuesA(void *section_ptr)
{
  if (!section_ptr) {
    return E_INVALIDARG;
  }

  const char *guid_a = (const char *)section_ptr;
  if (!guid_a[0]) {
    return E_INVALIDARG;
  }

  PERUSERSECTION_W w = {0};
  MultiByteToWideChar(
    CP_ACP, 0, guid_a, -1, w.szGUID, RTL_NUMBER_OF(w.szGUID)
  );
  w.dwIsInstalled = 1;
  return SetPerUserSecValuesW(&w);
}

ADVAPI HRESULT WINAPI UserInstStubWrapperW(
  HWND window, HINSTANCE instance, LPCWSTR parameters, INT show
) {
  (void)window;
  (void)instance;
  (void)show;
  if (!parameters || !*parameters) {
    return E_INVALIDARG;
  }

  return S_OK;
}

ADVAPI HRESULT WINAPI UserInstStubWrapperA(
  HWND window, HINSTANCE instance, LPCSTR parameters, INT show
) {
  PWSTR wp = to_wide(parameters);
  HRESULT hr = wp ? UserInstStubWrapperW(window, instance, wp, show)
                  : E_INVALIDARG;
  release(wp);
  return hr;
}

ADVAPI HRESULT WINAPI UserUnInstStubWrapperW(
  HWND window, HINSTANCE instance, LPCWSTR parameters, INT show
) {
  (void)window;
  (void)instance;
  (void)show;
  if (!parameters || !*parameters) {
    return E_INVALIDARG;
  }

  return S_OK;
}

ADVAPI HRESULT WINAPI UserUnInstStubWrapperA(
  HWND window, HINSTANCE instance, LPCSTR parameters, INT show
) {
  PWSTR wp = to_wide(parameters);
  HRESULT hr = wp ? UserUnInstStubWrapperW(window, instance, wp, show)
                  : E_INVALIDARG;
  release(wp);
  return hr;
}
