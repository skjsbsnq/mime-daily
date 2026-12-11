#include "appuri.h"
#include <mime/ntapi.h>
#include <mime/ntrtl.h>
#include <mime/win32/bcrypt.h>

static BOOL absent(LSTATUS status)
{
    return status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND;
}

/* RegOpenUserClassesRoot supports both hive layouts. Reject a classes root
 * redirected by a registry link before opening any writable descendants. */
static BOOL own_classes(HKEY classes, PCWSTR sid)
{
    struct {
        ULONG length;
        WCHAR path[256];
    } name;
    ULONG returned;
    if (!NT_SUCCESS(NtQueryKey(classes, 3 /* KeyNameInformation */, &name, sizeof(name), &returned)) ||
        name.length % sizeof(WCHAR) || name.length >= sizeof(name.path))
        return FALSE;
    name.path[name.length / sizeof(WCHAR)] = 0;
    WCHAR expected[256];
    _snwprintf(expected, RTL_NUMBER_OF(expected), L"\\Registry\\User\\%ls_Classes", sid);
    if (!_wcsicmp(name.path, expected))
        return TRUE;
    _snwprintf(expected, RTL_NUMBER_OF(expected), L"\\Registry\\User\\%ls\\Software\\Classes", sid);
    return !_wcsicmp(name.path, expected);
}

static LSTATUS publish_command(HANDLE token, PCWSTR sid, PCWSTR progid, PCWSTR command)
{
    HKEY keys[5] = {};
    LSTATUS status = RegOpenUserClassesRoot(token, 0, KEY_CREATE_SUB_KEY | KEY_WOW64_64KEY, &keys[0]);
    if (!status && !own_classes(keys[0], sid))
        status = ERROR_ACCESS_DENIED;
    const PCWSTR parts[] = {progid, L"shell", L"open", L"command"};
    for (SIZE_T i = 0; !status && i < RTL_NUMBER_OF(parts); i++) {
        REGSAM access = KEY_QUERY_VALUE | KEY_WOW64_64KEY;
        access |= i + 1 == RTL_NUMBER_OF(parts) ? KEY_SET_VALUE : KEY_CREATE_SUB_KEY;
        status = RegCreateKeyExW(keys[i], parts[i], 0, nullptr, REG_OPTION_OPEN_LINK | REG_OPTION_VOLATILE, access,
                                 nullptr, &keys[i + 1], nullptr);
        if (!status) {
            DWORD type;
            LSTATUS link = RegQueryValueExW(keys[i + 1], L"SymbolicLinkValue", nullptr, &type, nullptr, nullptr);
            if (!link && type == REG_LINK)
                status = ERROR_ACCESS_DENIED;
            else if (link && !absent(link))
                status = link;
        }
    }
    if (!status) {
        HKEY key = keys[RTL_NUMBER_OF(keys) - 1];
        LSTATUS delegate = RegQueryValueExW(key, L"DelegateExecute", nullptr, nullptr, nullptr, nullptr);
        if (!absent(delegate))
            status = delegate ? delegate : ERROR_ACCESS_DENIED;
        else {
            WCHAR existing[512];
            DWORD type, bytes = sizeof(existing);
            DWORD expected = (wcslen(command) + 1) * sizeof(WCHAR);
            status = RegQueryValueExW(key, nullptr, nullptr, &type, (BYTE *)existing, &bytes);
            if (absent(status))
                status = RegSetValueExW(key, nullptr, 0, REG_SZ, (const BYTE *)command, expected);
            else if (!status && (type != REG_SZ || bytes != expected || memcmp(existing, command, expected)))
                status = ERROR_ACCESS_DENIED;
        }
    }
    for (SIZE_T i = 0; i < RTL_NUMBER_OF(keys) && keys[i]; i++)
        RegCloseKey(keys[i]);
    return status;
}

static HRESULT class_digest(URI_HANDLER *handler, const void *data, ULONG length)
{
    BYTE digest[32];
    NTSTATUS status = BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, (BYTE *)data, length, digest, sizeof(digest));
    if (!NT_SUCCESS(status))
        return HRESULT_FROM_WIN32(RtlNtStatusToDosError(status));
    static const WCHAR prefix[]=MIME_APP_URI_PROGID_PREFIX;
    static const WCHAR hex[]=L"0123456789abcdef";
    wcscpy(handler->progid,prefix);
    WCHAR *end=handler->progid+RTL_NUMBER_OF(prefix)-1;
    for (unsigned i=0;i<sizeof(digest);i++) {
        *end++=hex[digest[i]>>4];
        *end++=hex[digest[i]&15];
    }
    *end=0;
    return S_OK;
}

HRESULT UriClassName(URI_HANDLER *handler)
{
    WCHAR aumid[160];
    int length = _snwprintf(aumid, RTL_NUMBER_OF(aumid), L"%ls!%ls", handler->family, handler->app);
    if (length < 1 || length >= (int)RTL_NUMBER_OF(aumid))
        return E_INVALIDARG;
    return class_digest(handler, aumid, length * sizeof(WCHAR));
}

HRESULT UriSelectionName(URI_HANDLER *handler, PCWSTR url, PCWSTR sid, HANDLE token)
{
    ULONG64 statistics[7];
    ULONG session, bytes;
    NTSTATUS status = NtQueryInformationToken(token, 10 /* TokenStatistics */, statistics, sizeof(statistics), &bytes);
    if (NT_SUCCESS(status))
        status = NtQueryInformationToken(token, 12 /* TokenSessionId */, &session, sizeof(session), &bytes);
    if (!NT_SUCCESS(status))
        return HRESULT_FROM_WIN32(RtlNtStatusToDosError(status));

    /* The public record still carries a ProgID. Its digest binds it to this
     * login, address and deployment snapshot on both Windows widths. */
    struct {
        BYTE version[4];
        ULONG session;
        ULONG64 authentication;
        FILETIME enrollment, package, location;
        BY_HANDLE_FILE_INFORMATION manifest;
        WCHAR text[4096];
    } *binding = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*binding));
    if (!binding)
        return E_OUTOFMEMORY;
    memcpy(binding->version, "URI1", sizeof(binding->version));
    binding->session = session;
    binding->authentication = statistics[1];
    binding->enrollment = handler->enrollment;
    binding->package = handler->package;
    binding->location = handler->location;
    binding->manifest = handler->manifest;
    binding->manifest.ftLastAccessTime = (FILETIME){};
    WCHAR *out = binding->text;
    const PCWSTR parts[] = {sid, url, handler->full, handler->app, handler->root,
                            handler->authority, handler->executable, handler->desktop ? L"desktop" : L"packaged"};
    for (SIZE_T i = 0; i < RTL_NUMBER_OF(parts); i++) {
        SIZE_T length = wcslen(parts[i]) + 1;
        memcpy(out, parts[i], length * sizeof(WCHAR));
        out += length;
    }
    HRESULT hr = class_digest(handler, binding, (BYTE *)out - (BYTE *)binding);
    HeapFree(GetProcessHeap(), 0, binding);
    return hr;
}

/* Explorer revalidates the selection and website policy when invoked. */
HRESULT UriRegisterClass(HANDLE token, PCWSTR sid, PCWSTR progid)
{
    WCHAR windows[MAX_PATH], command[512], lock_name[320];
    UINT n=GetSystemWindowsDirectoryW(windows,RTL_NUMBER_OF(windows));
    if (!n || n>=RTL_NUMBER_OF(windows)) return E_FAIL;
    _snwprintf(command, RTL_NUMBER_OF(command), MIME_APP_URI_COMMAND, windows, progid);
    _snwprintf(lock_name, RTL_NUMBER_OF(lock_name), L"Global\\Mime.AppUri.%ls", sid);
    HANDLE lock = CreateMutexW(nullptr, FALSE, lock_name);
    if (!lock)
        return HRESULT_FROM_WIN32(GetLastError());
    DWORD wait = WaitForSingleObject(lock, 1000);
    LSTATUS status;
    if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) {
        status = publish_command(token, sid, progid, command);
        ReleaseMutex(lock);
    } else {
        status = wait == WAIT_TIMEOUT ? ERROR_BUSY : GetLastError();
    }
    CloseHandle(lock);
    return HRESULT_FROM_WIN32(status);
}
