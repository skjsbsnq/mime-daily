#include "appuri.h"
#include <mime/ntapi.h>
#include <mime/win32/winuser.h>

DECLSPEC_IMPORT DWORD WINAPI LaunchUnelevated(PCWSTR,PCWSTR,PCWSTR,DWORD,const STARTUPINFOW *,PROCESS_INFORMATION *,DWORD *);

typedef struct {
    HANDLE handles[400];
    SIZE_T count;
} PACKAGE_FILES;

static void close_files(PACKAGE_FILES *files)
{
    while (files->count)
        CloseHandle(files->handles[--files->count]);
}

/* Keep every component and the final file stable until the caller is done
 * with the pathname. Directory contents remain writable by their owners. */
static HRESULT hold_package_file(const URI_HANDLER *h, PCWSTR relative, PACKAGE_FILES *files, WCHAR path[800])
{
    SIZE_T root = wcslen(h->root);
    if (root < 4 || h->root[1] != L':' || h->root[2] != L'\\' || !*relative ||
        root + wcslen(relative) + 2 > 800 || h->root[root - 1] == L'\\' || h->root[root - 1] == L'/')
        return E_ACCESSDENIED;
    _snwprintf(path, 800, L"%ls\\%ls", h->root, relative);
    for (WCHAR *component = path + 3;;) {
        WCHAR *end = component;
        while (*end && *end != L'\\' && *end != L'/') {
            if (*end < L' ' || wcschr(L":\"<>|?*", *end))
                return E_ACCESSDENIED;
            end++;
        }
        if (end == component || end[-1] == L'.' || end[-1] == L' ' ||
            files->count == RTL_NUMBER_OF(files->handles))
            return E_ACCESSDENIED;

        BOOL directory = *end != 0;
        *end = 0;
        HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
                                  nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return HRESULT_FROM_WIN32(GetLastError());
        files->handles[files->count++] = file;
        BY_HANDLE_FILE_INFORMATION info;
        if (!GetFileInformationByHandle(file, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
            !!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory)
            return E_ACCESSDENIED;
        if (!directory)
            return S_OK;
        *end = L'\\';
        component = end + 1;
    }
}

static HRESULT desktop_file(const URI_HANDLER *h, PACKAGE_FILES *files, WCHAR path[800])
{
    SIZE_T n = wcslen(h->executable);
    if (n < 5 || _wcsicmp(h->executable + n - 4, L".exe"))
        return E_ACCESSDENIED;
    return hold_package_file(h, h->executable, files, path);
}

static HRESULT desktop_activation(const URI_HANDLER *h, PCWSTR url, HANDLE *process)
{
    PACKAGE_FILES files = {};
    WCHAR path[800];
    HRESULT hr = desktop_file(h, &files, path);
    if (SUCCEEDED(hr)) {
        SIZE_T chars = wcslen(path) + wcslen(url) + 6;
        WCHAR *command = HeapAlloc(GetProcessHeap(), 0, chars * sizeof(WCHAR));
        if (!command)
            hr = E_OUTOFMEMORY;
        else {
            _snwprintf(command, chars, L"\"%ls\" \"%ls\"", path, url);
            STARTUPINFOW si = {.cb = sizeof(si)};
            PROCESS_INFORMATION pi;
            DWORD error = LaunchUnelevated(path, command, h->root, 0, &si, &pi, nullptr);
            if (!error) {
                CloseHandle(pi.hThread);
                if (process)
                    *process = pi.hProcess;
                else
                    CloseHandle(pi.hProcess);
            } else {
                hr = HRESULT_FROM_WIN32(error);
            }
            HeapFree(GetProcessHeap(), 0, command);
        }
    }
    close_files(&files);
    return hr;
}

HRESULT UriCheckBackend(const URI_HANDLER *handler)
{
    /* The ROM has a full-trust desktop launcher. A packaged entry point
     * requires a package activation service that the ROM does not ship. */
    if (!handler->desktop)
        return S_FALSE;
    PACKAGE_FILES files = {};
    WCHAR path[800];
    HRESULT hr = desktop_file(handler, &files, path);
    close_files(&files);
    return hr;
}

HRESULT UriActivate(PCWSTR url, PCWSTR progid, HANDLE *process)
{
    if (process)
        *process = nullptr;
    /* Process activation cannot inherit a thread-only caller identity. */
    HANDLE token;
    NTSTATUS st=NtOpenThreadToken(NtCurrentThread(),8 /* TOKEN_QUERY */,TRUE,&token);
    if (NT_SUCCESS(st)) NtClose(token);
    if (st!=STATUS_NO_TOKEN) return E_ACCESSDENIED;
    if (progid && (!*progid || wcsnlen(progid, RTL_NUMBER_OF(((URI_HANDLER *)0)->progid)) ==
                                   RTL_NUMBER_OF(((URI_HANDLER *)0)->progid)))
        return E_INVALIDARG;
    URI_HANDLERS before={}, after={};
    HRESULT hr=UriDiscover(url,nullptr,FALSE,&before);
    if (FAILED(hr)) return hr;
    UINT32 selected=0;
    BOOL picked=FALSE;
    if (progid) {
        for (;selected<before.count;selected++)
            if (!_wcsicmp(before.items[selected].progid,progid)) break;
        if (selected==before.count) hr=HRESULT_FROM_WIN32(1237 /* ERROR_RETRY */);
        picked=TRUE;
    } else {
        UINT32 preferred=0;
        for (UINT32 i=0;i<before.count;i++)
            if (before.items[i].preferred) { selected=i; preferred++; }
        picked=preferred==1;
        if (!picked) selected=0;
    }
    if (!picked && before.count>1) {
        for (;selected<before.count;selected++) {
            const URI_HANDLER *h=&before.items[selected];
            WCHAR question[384];
            _snwprintf(question,RTL_NUMBER_OF(question),L"Open this link with %ls!%ls?",h->family,h->app);
            int choice=MessageBoxW(nullptr,question,L"Open web link",MB_YESNOCANCEL);
            if (choice==IDYES) break;
            if (!choice) { hr=E_FAIL; break; }
            if (choice!=IDNO) { hr=HRESULT_FROM_WIN32(ERROR_CANCELLED); break; }
        }
    }
    if (SUCCEEDED(hr) && selected>=before.count) hr=MIME_APP_URI_USE_BROWSER;
    if (hr == S_OK) {
        const URI_HANDLER *chosen = &before.items[selected];
        PACKAGE_FILES files = {};
        WCHAR manifest[800];
        hr = hold_package_file(chosen, L"AppxManifest.xml", &files, manifest);
        if (SUCCEEDED(hr))
            hr = UriDiscover(url, nullptr, FALSE, &after);
        if (hr == S_OK) {
            const URI_HANDLER *handler = nullptr;
            hr = HRESULT_FROM_WIN32(1237 /* ERROR_RETRY */);
            for (UINT32 i = 0; i < after.count; i++) {
                const URI_HANDLER *h = &after.items[i];
                if (_wcsicmp(h->progid, chosen->progid))
                    continue;
                /* A selection must identify exactly one current handler. */
                if (handler) {
                    handler = nullptr;
                    break;
                }
                handler = h;
            }
            if (handler) {
                const URI_HANDLER *h = handler;
                if (!_wcsicmp(h->full, chosen->full) && !wcscmp(h->app, chosen->app) &&
                    !_wcsicmp(h->root, chosen->root) && !_wcsicmp(h->authority, chosen->authority) &&
                    !wcscmp(h->executable, chosen->executable) && h->desktop == chosen->desktop)
                    hr = desktop_activation(h, url, process);
            }
        }
        close_files(&files);
    }
    UriClear(&before);
    UriClear(&after);
    return hr;
}
