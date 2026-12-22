/*
 * explorer.exe: the machine has no file manager and no desktop of its own, so a folder is shown by the file manager
 * of the host. it takes what programs give Windows': a path, /select with the item to show in its folder, /root, and
 * /n and /e which change nothing here. a file is opened as the shell opens it, like Windows' does. the machine has
 * no browser either: a web address is opened by the browser of the host.
 */
#include <mime/abi.h>
#include <mime/ntuser.h>
#include <mime/ntapi.h>
#include <mime/ntrtl.h>
#include <mime/win32/winbase.h>
#include <mime/win32/shellapi.h>
#include <mime/win32/winver.h>
#include <mime/win32/appuribroker.h>
#include <rtl.h>

#define PATH_CHARS 520
#define URL_CHARS RTL_NUMBER_OF(((MimeShellUrl *)0)->url)

static_assert(MIME_APP_URI_URL_CHARS <= URL_CHARS);

static const WCHAR *skip_program(const WCHAR *line)
{
    if (*line == L'"') {
        for (line++; *line && *line != L'"'; line++) {}
        if (*line)
            line++;
    } else {
        while (*line && *line != L' ' && *line != L'\t')
            line++;
    }
    return line;
}

/* the object of the command line, the last one named, and whether it is to be selected. */
static BOOL parse(const WCHAR *line, WCHAR *object, BOOL *select)
{
    object[0] = 0;
    *select = FALSE;
    for (;;) {
        while (*line == L' ' || *line == L'\t' || *line == L',')
            line++;
        /* a program that quotes the whole argument gives "/select,\"path\"". */
        if (*line == L'\\' && line[1] == L'"')
            line++;
        if (*line == L'"' && line[1] == L'/')
            line++;
        if (!*line)
            break;
        if (*line == L'/') {
            WCHAR name[16];
            SIZE_T n = 0;
            for (line++; *line && *line != L',' && *line != L' ' && *line != L'\t' && *line != L'"'; line++)
                if (n + 1 < RTL_NUMBER_OF(name))
                    name[n++] = *line;
            name[n] = 0;
            if (!_wcsicmp(name, L"select"))
                *select = TRUE;
            continue;
        }
        WCHAR value[PATH_CHARS];
        SIZE_T n = 0;
        if (*line == L'"') {
            for (line++; *line && *line != L'"'; line++)
                if (n + 1 < PATH_CHARS)
                    value[n++] = *line;
            if (*line)
                line++;
            if (n && value[n - 1] == L'\\' && *line == L'"')
                n--;
        } else {
            /* a path without quotes goes to the end of the line, spaces and all. */
            for (; *line; line++)
                if (n + 1 < PATH_CHARS)
                    value[n++] = *line;
            while (n && (value[n - 1] == L' ' || value[n - 1] == L'\t' || value[n - 1] == L'"'))
                n--;
        }
        if (n) {
            memcpy(object, value, n * sizeof(WCHAR));
            object[n] = 0;
        }
    }
    return object[0] != 0;
}

/* the path with the names as the drive has them, which is what the host can find. */
static BOOL real_path(const WCHAR *path, WCHAR *out)
{
    HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    WCHAR full[PATH_CHARS + 8];
    DWORD n = GetFinalPathNameByHandleW(h, full, RTL_NUMBER_OF(full), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(h);
    if (!n || n >= RTL_NUMBER_OF(full))
        return FALSE;
    const WCHAR *start = !wcsncmp(full, L"\\\\?\\", 4) ? full + 4 : full;
    if (wcslen(start) >= PATH_CHARS)
        return FALSE;
    wcscpy(out, start);
    return TRUE;
}

static void show(const WCHAR *path, BOOL select)
{
    MimeShellFolder folder = {.op = MIME_SHELL_FOLDER, .select = select ? 1u : 0u};
    WCHAR real[PATH_CHARS];
    if (!real_path(path, real))
        return;
    memcpy(folder.path, real, (wcslen(real) + 1) * sizeof(WCHAR));
    NtUserMimeShell(MIME_SHELLOP_COMMAND, 0, (PUCHAR)&folder, sizeof(folder));
}

/* a web address is longer than a path, so it is read apart: the whole argument, in quotes or not. */
static int web_address(const WCHAR *line, WCHAR *url, BOOL strict)
{
    while (*line == L' ' || *line == L'\t')
        line++;
    BOOL quoted = *line == L'"';
    if (quoted)
        line++;
    if (_wcsnicmp(line, L"http://", 7) && _wcsnicmp(line, L"https://", 8))
        return FALSE;
    SIZE_T n = 0;
    for (; *line && (quoted ? *line != L'"' : *line != L' ' && *line != L'\t'); line++) {
        if (n + 1 >= URL_CHARS)
            return -1;
        url[n++] = *line;
    }
    if (strict) {
        if (quoted && *line++ != L'"')
            return -1;
        while (*line == L' ' || *line == L'\t')
            line++;
        if (*line)
            return -1;
    }
    url[n] = 0;
    return TRUE;
}

static BOOL scheme_name(const WCHAR *name)
{
    SIZE_T n = 0;
    for (; name[n]; n++)
        if (!((name[n] | 0x20) >= L'a' && (name[n] | 0x20) <= L'z') && !(n && name[n] >= L'0' && name[n] <= L'9') &&
            !(n && (name[n] == L'+' || name[n] == L'-' || name[n] == L'.')))
            return FALSE;
    return n >= 2 && n < RTL_NUMBER_OF(((MimeShellProtocols *)0)->scheme[0]);
}

/* the program of an open command: the first word, in quotes or up to the end of its .exe. */
static void command_program(HKEY key, uint16_t *out, SIZE_T chars)
{
    static WCHAR raw[1024], line[1024];
    DWORD type, bytes = sizeof(raw) - sizeof(WCHAR);
    out[0] = 0;
    if (RegQueryValueExW(key, nullptr, nullptr, &type, (BYTE *)raw, &bytes) || (type != REG_SZ && type != REG_EXPAND_SZ))
        return;
    raw[bytes / sizeof(WCHAR)] = 0;
    DWORD n = ExpandEnvironmentStringsW(raw, line, RTL_NUMBER_OF(line));
    if (!n || n > RTL_NUMBER_OF(line))
        return;
    const WCHAR *start = line, *end;
    while (*start == L' ')
        start++;
    if (*start == L'"') {
        end = wcschr(++start, L'"');
    } else {
        for (end = start; *end && _wcsnicmp(end, L".exe", 4); end++) {}
        end = *end ? end + 4 : nullptr;
    }
    if (!end || end == start || (SIZE_T)(end - start) >= chars)
        return;
    memcpy(out, start, (SIZE_T)(end - start) * sizeof(WCHAR));
    out[end - start] = 0;
}

/* the description of the program in its version resource, in its first language, else the name of its product. */
static void program_name(const uint16_t *program, uint16_t *out, SIZE_T chars)
{
    static BYTE info[16384];
    out[0] = 0;
    DWORD size = program[0] ? GetFileVersionInfoSizeW((const WCHAR *)program, nullptr) : 0;
    if (!size || size > sizeof(info) || !GetFileVersionInfoW((const WCHAR *)program, 0, size, info))
        return;
    WORD *language;
    UINT length;
    if (!VerQueryValueW(info, L"\\VarFileInfo\\Translation", (void **)&language, &length) || length < 4)
        return;
    static const WCHAR *const values[] = {L"FileDescription", L"ProductName"};
    for (SIZE_T i = 0; i < RTL_NUMBER_OF(values) && !out[0]; i++) {
        WCHAR path[80], *text;
        _snwprintf(path, RTL_NUMBER_OF(path), L"\\StringFileInfo\\%04x%04x\\%ls", language[0], language[1], values[i]);
        if (VerQueryValueW(info, path, (void **)&text, &length) && length > 1 && wcslen(text) < chars)
            wcscpy((WCHAR *)out, text);
    }
}

/* a class is a protocol when it has the URL Protocol value, and is answered when it has a command to open. */
static BOOL add_protocols(MimeShellProtocols *list, HKEY root)
{
    HKEY classes;
    LSTATUS status = RegOpenKeyExW(root, L"Software\\Classes", 0, KEY_READ, &classes);
    if (status)
        return status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND;
    BOOL complete = TRUE;
    for (DWORD i = 0;; i++) {
        WCHAR name[256], command[320];
        DWORD chars = RTL_NUMBER_OF(name);
        status = RegEnumKeyExW(classes, i, name, &chars, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS)
            break;
        if (status == ERROR_MORE_DATA)
            continue; /* too long to be a supported scheme */
        if (status) {
            complete = FALSE;
            break;
        }
        if (!scheme_name(name) || !_wcsicmp(name, L"http") || !_wcsicmp(name, L"https"))
            continue;
        HKEY key;
        if (RegOpenKeyExW(classes, name, 0, KEY_READ, &key)) {
            complete = FALSE;
            break;
        }
        status = RegQueryValueExW(key, L"URL Protocol", nullptr, nullptr, nullptr, nullptr);
        RegCloseKey(key);
        if (status == ERROR_FILE_NOT_FOUND)
            continue;
        if (!status) {
            _snwprintf(command, RTL_NUMBER_OF(command), L"%ls\\shell\\open\\command", name);
            status = RegOpenKeyExW(classes, command, 0, KEY_READ, &key);
        }
        if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND)
            continue;
        if (status) {
            complete = FALSE;
            break;
        }
        BOOL known = FALSE;
        for (DWORD k = 0; k < list->count && !known; k++)
            known = !_wcsicmp((const WCHAR *)list->scheme[k], name);
        if (!known && list->count < MIME_PROTOCOLS) {
            for (SIZE_T c = 0; name[c]; c++)
                list->scheme[list->count][c] = name[c] >= L'A' && name[c] <= L'Z' ? name[c] | 0x20 : name[c];
            command_program(key, list->program[list->count], RTL_NUMBER_OF(list->program[0]));
            program_name(list->program[list->count], list->name[list->count], RTL_NUMBER_OF(list->name[0]));
            list->count++;
        }
        RegCloseKey(key);
    }
    RegCloseKey(classes);
    return complete;
}

/*
 * the page that the browser shows may end by opening an address of a protocol that a program of the machine
 * registered, as a sign in does. the host is told of them first, so that it can bring such an address back.
 */
static DWORD open_web_address(const WCHAR *address, const WCHAR *progid)
{
    HRESULT hr = RoInitialize(RO_INIT_MULTITHREADED);
    if (SUCCEEDED(hr)) {
        HMODULE module;
        IMimeUriActivation *broker;
        hr = MimeOpenUriActivation(&module, &broker);
        if (hr == S_OK) {
            hr = broker->lpVtbl->Activate(broker, address, progid);
            broker->lpVtbl->Release(broker);
            FreeLibrary(module);
        }
        RoUninitialize();
    }
    if (hr == S_OK)
        return ERROR_SUCCESS;
    if (hr != MIME_APP_URI_USE_BROWSER || progid)
        return HRESULT_FACILITY(hr) == FACILITY_WIN32 ? HRESULT_CODE(hr) : ERROR_GEN_FAILURE;

    static MimeShellProtocols protocols;
    static MimeShellUrl url;
    protocols.op = MIME_SHELL_PROTOCOLS;
    if (!add_protocols(&protocols, HKEY_CURRENT_USER) || !add_protocols(&protocols, HKEY_LOCAL_MACHINE))
        return ERROR_GEN_FAILURE;
    NTSTATUS registered = NtUserMimeShell(MIME_SHELLOP_COMMAND, 0, (PUCHAR)&protocols, sizeof(protocols));
    /* Hosts without callback integration and users who disabled it can still browse. */
    if (registered != STATUS_SUCCESS && registered != STATUS_NOT_SUPPORTED)
        return RtlNtStatusToDosError(registered);
    url.op = MIME_SHELL_URL;
    memcpy(url.url, address, (wcslen(address) + 1) * sizeof(WCHAR));
    return RtlNtStatusToDosError(NtUserMimeShell(MIME_SHELLOP_COMMAND, 0, (PUCHAR)&url, sizeof(url)));
}

void ShellRunStartupSync(HWND tray_window);

static BOOL has_startup_flag(const WCHAR *line)
{
    for (; *line; line++) {
        if (*line == L'/' && !_wcsnicmp(line + 1, L"startup", 7) &&
            (!line[8] || line[8] == L' ' || line[8] == L'\t'))
            return TRUE;
    }
    return FALSE;
}

void entry(void)
{
    if (has_startup_flag(GetCommandLineW())) {
        ShellRunStartupSync(nullptr);
        ExitProcess(0);
    }
    WCHAR object[PATH_CHARS], full[PATH_CHARS];
    static WCHAR address[URL_CHARS];
    BOOL select;
    const WCHAR *line=skip_program(GetCommandLineW());
    while (*line==L' ' || *line==L'\t') line++;
    WCHAR id[128];
    const WCHAR *progid=nullptr;
    if (!_wcsnicmp(line,L"/appurihandler ",15)) {
        line+=15;
        SIZE_T length=0;
        while (*line && *line!=L' ') {
            if (length+1>=RTL_NUMBER_OF(id)) ExitProcess(1);
            id[length++]=*line++;
        }
        id[length]=0;
        if (!length) ExitProcess(1);
        progid=id;
    }
    int web = web_address(line, address, progid != nullptr);
    if (progid && web<=0) ExitProcess(1);
    if (web)
        ExitProcess(web > 0 ? open_web_address(address, progid) : ERROR_INVALID_NAME);
    if (!parse(skip_program(GetCommandLineW()), object, &select)) {
        /* Windows' opens its home, the nearest here is the folder of the user. */
        DWORD n = GetEnvironmentVariableW(L"USERPROFILE", object, PATH_CHARS);
        if (!n || n >= PATH_CHARS)
            wcscpy(object, L"C:\\");
        select = FALSE;
    }
    DWORD n = GetFullPathNameW(object, PATH_CHARS, full, nullptr);
    DWORD attributes = n && n < PATH_CHARS ? GetFileAttributesW(full) : INVALID_FILE_ATTRIBUTES;
    if (attributes != INVALID_FILE_ATTRIBUTES && (select || (attributes & FILE_ATTRIBUTE_DIRECTORY))) {
        show(full, select);
    } else if (attributes != INVALID_FILE_ATTRIBUTES || wcschr(object, L':') > object + 1) {
        /* a file, or an address with a scheme. */
        SHELLEXECUTEINFOW info = {.cbSize = sizeof(info), .fMask = SEE_MASK_FLAG_NO_UI, .lpVerb = L"open",
                                  .lpFile = attributes != INVALID_FILE_ATTRIBUTES ? full : object, .nShow = SW_SHOWNORMAL};
        ShellExecuteExW(&info);
    }
    /* as Windows' does when it hands the folder to the explorer that is running. */
    ExitProcess(1);
}
