#include "appuri.h"
#include <mime/win32/objidl.h>
#include <mime/ntapi.h>
#include <mime/ntrtl.h>

DECLSPEC_IMPORT HRESULT WINAPI SHCreateStreamOnFileEx(PCWSTR, DWORD, DWORD, BOOL, IStream *, IStream **);
WINBASEAPI LONG WINAPI PackageFamilyNameFromFullName(PCWSTR, UINT32 *, PWSTR);
NTSYSAPI NTSTATUS NTAPI RtlConvertSidToUnicodeString(PUNICODE_STRING, PVOID, BOOLEAN);

#define REPOSITORY L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages"
#define MACHINE_STORE L"Software\\Microsoft\\Windows\\CurrentVersion\\Appx\\AppxAllUserStore\\Applications"
#define CACHE L"Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\StateRepository\\Cache\\"

static BOOL absent(LSTATUS s) { return s == ERROR_FILE_NOT_FOUND || s == ERROR_PATH_NOT_FOUND; }
static HRESULT caller(HANDLE *effective, HKEY *user, PCWSTR requested, WCHAR sid_text[192])
{
    HANDLE token;
    NTSTATUS st = NtOpenThreadToken(NtCurrentThread(), 8, TRUE, &token);
    if (st == STATUS_NO_TOKEN)
        st = NtOpenProcessToken(NtCurrentProcess(), 8, &token);
    if (!NT_SUCCESS(st))
        return HRESULT_FROM_WIN32(RtlNtStatusToDosError(st));
    ULONG_PTR info[48];
    ULONG bytes;
    st = NtQueryInformationToken(token, 1, info, sizeof(info), &bytes);
    WCHAR *text=sid_text;
    UNICODE_STRING sid = {.Buffer = text, .MaximumLength = 192*sizeof(WCHAR)};
    if (NT_SUCCESS(st))
        st = RtlConvertSidToUnicodeString(&sid, (PVOID)info[0], FALSE);
    HRESULT hr;
    if (!NT_SUCCESS(st))
        hr = HRESULT_FROM_WIN32(RtlNtStatusToDosError(st));
    else if (requested && *requested && _wcsicmp(requested, text))
        hr = E_ACCESSDENIED;
    else {
        LSTATUS s = RegOpenKeyExW(HKEY_USERS, text, 0, KEY_READ | KEY_WOW64_64KEY, user);
        hr = absent(s) ? S_FALSE : HRESULT_FROM_WIN32(s);
    }
    if (hr == S_OK)
        *effective = token;
    else
        NtClose(token);
    return hr;
}

static BOOL dnschar(WCHAR c)
{
    return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'-';
}

/* Leave authorities and paths we cannot compare unambiguously to the browser. */
static HRESULT parse_address(PCWSTR url, URI_ADDRESS *a)
{
    if (!url || wcsnlen(url, MIME_APP_URI_URL_CHARS) >= MIME_APP_URI_URL_CHARS)
        return E_INVALIDARG;
    BOOL secure = !_wcsnicmp(url, L"https://", 8);
    if (!secure && _wcsnicmp(url, L"http://", 7))
        return E_INVALIDARG;
    PCWSTR host = url + (secure ? 8 : 7), p = host;
    UINT label = 0;
    for (; dnschar(*p) || *p == L'.'; p++) {
        if (*p == L'.') {
            if (!label || p[-1] == L'-') return S_FALSE;
            label = 0;
        } else if ((!label && *p == L'-') || ++label > 63)
            return S_FALSE;
    }
    if (!label || p[-1] == L'-' || (SIZE_T)(p-host) >= RTL_NUMBER_OF(a->host))
        return S_FALSE;
    memcpy(a->host, host, (p-host)*sizeof(WCHAR));
    a->host[p-host] = 0;
    if (*p == L':') {
        PCWSTR port = secure ? L":443" : L":80";
        if (wcsncmp(p, port, wcslen(port))) return S_FALSE;
        p += wcslen(port);
    }
    if (*p && *p != L'/' && *p != L'?' && *p != L'#') return S_FALSE;
    for (PCWSTR q = p; *q; q++) {
        if (*q <= 0x20 || *q == 0x7f || *q == L'"' || *q == L'\\') return S_FALSE;
        if (*q >= 0xd800 && *q <= 0xdbff) {
            q++;
            if (*q < 0xdc00 || *q > 0xdfff) return S_FALSE;
        } else if (*q >= 0xdc00 && *q <= 0xdfff)
            return S_FALSE;
    }
    if (*p != L'/') {
        a->path = L"/";
        a->path_length = 1;
        return S_OK;
    }
    a->path = p;
    while (*p && *p != L'?' && *p != L'#') {
        if (*p == L'%' || (*p == L'/' && p[1] == L'.' &&
            (p[2] == 0 || wcschr(L"/?#", p[2]) || (p[2] == L'.' && wcschr(L"/?#", p[3])))))
            return S_FALSE;
        p++;
    }
    a->path_length = (UINT32)(p - a->path);
    return S_OK;
}

static LSTATUS registration_path(HKEY root, PCWSTR key, PCWSTR name, WCHAR *path, DWORD *bytes, FILETIME *generation)
{
    HKEY registration;
    LSTATUS status = RegOpenKeyExW(root, key, 0, KEY_READ | KEY_WOW64_64KEY, &registration);
    if (status)
        return status;
    status = RegGetValueW(registration, nullptr, name, RRF_RT_REG_SZ | RRF_NOEXPAND, nullptr, path, bytes);
    if (!status)
        status = RegQueryInfoKeyW(registration, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                  nullptr, nullptr, nullptr, generation);
    RegCloseKey(registration);
    return status;
}

static HRESULT load_package(HKEY machine, PCWSTR installed, const URI_ADDRESS *address, URI_HANDLER *h, URI_HANDLERS *list)
{
    WCHAR path[550];
    DWORD bytes = sizeof(path);
    LSTATUS s = machine ? registration_path(machine, h->full, L"Path", path, &bytes, &h->location)
                        : ERROR_FILE_NOT_FOUND;
    if (absent(s) && installed && *installed) {
        bytes=(wcslen(installed)+1)*sizeof(WCHAR);
        if (bytes>sizeof(path)) return HRESULT_FROM_WIN32(ERROR_MORE_DATA);
        memcpy(path,installed,bytes);
        s=ERROR_SUCCESS;
    }
    if (absent(s)) {
        WCHAR key[240];
        _snwprintf(key,RTL_NUMBER_OF(key),L"Software\\Classes\\ActivatableClasses\\Package\\%ls",h->full);
        bytes = sizeof(path);
        s = registration_path(HKEY_LOCAL_MACHINE, key, L"PackageRootFolder", path, &bytes, &h->location);
        if (absent(s)) return S_FALSE;
    }
    if (s) return HRESULT_FROM_WIN32(s);
    PCWSTR suffix = L"\\AppxManifest.xml";
    SIZE_T n=wcslen(path), tail=wcslen(suffix);
    if (n<3 || path[1]!=L':' || path[2]!=L'\\' || bytes!=(n+1)*sizeof(WCHAR))
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    if (n>tail && !_wcsicmp(path+n-tail,suffix)) n-=tail;
    while (n > 3 && path[n - 1] == L'\\') n--;
    if (n <= 3) return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    if (n>=RTL_NUMBER_OF(h->root)) return HRESULT_FROM_WIN32(ERROR_MORE_DATA);
    memcpy(h->root,path,n*sizeof(WCHAR));
    h->root[n]=0;
    wcscpy(path+n,suffix);
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        return absent(error) ? S_FALSE : HRESULT_FROM_WIN32(error);
    }
    if (!GetFileInformationByHandle(file, &h->manifest) ||
        (h->manifest.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
        CloseHandle(file);
        return E_ACCESSDENIED;
    }
    IStream *stream;
    HRESULT hr = SHCreateStreamOnFileEx(path,STGM_READ|STGM_SHARE_DENY_WRITE,0,FALSE,nullptr,&stream);
    if (SUCCEEDED(hr)) {
        hr = UriReadManifest(stream,address,h,list);
        stream->lpVtbl->Release(stream);
    }
    CloseHandle(file);
    return hr;
}

/* Follow the machine cache's foreign keys. An index hit or a mutable HKCU
 * AppUserModelID value by itself does not identify the owning application. */
static LSTATUS cache_value(PCWSTR entity, ULONGLONG id, PCWSTR name, DWORD type, void *out, DWORD bytes)
{
    WCHAR key[240];
    _snwprintf(key,RTL_NUMBER_OF(key),CACHE L"%ls\\Data\\%llx",entity,id);
    return RegGetValueW(HKEY_LOCAL_MACHINE,key,name,type|RRF_SUBKEY_WOW6464KEY|RRF_NOEXPAND,nullptr,out,&bytes);
}

static HRESULT association(const URI_HANDLER *h, WCHAR native[128])
{
    WCHAR aumid[160];
    _snwprintf(aumid,RTL_NUMBER_OF(aumid),L"%ls!%ls",h->family,h->app);
    HKEY records;
    LSTATUS s=RegOpenKeyExW(HKEY_LOCAL_MACHINE,CACHE L"AppUriHandler\\Data",0,KEY_READ|KEY_WOW64_64KEY,&records);
    if (absent(s)) return S_FALSE;
    if (s) return HRESULT_FROM_WIN32(s);
    HRESULT hr=S_FALSE;
    for (DWORD i=0;;i++) {
        WCHAR id[64], actual[160], progid[128];
        DWORD n=RTL_NUMBER_OF(id);
        s=RegEnumKeyExW(records,i,id,&n,nullptr,nullptr,nullptr,nullptr);
        if (s==ERROR_NO_MORE_ITEMS) break;
        if (s) { hr=HRESULT_FROM_WIN32(s); break; }
        ULONGLONG extension=0, app=0, package=0;
        DWORD bytes=sizeof(extension);
        s=RegGetValueW(records,id,L"ApplicationExtension",RRF_RT_REG_QWORD,nullptr,&extension,&bytes);
        if (!s) s=cache_value(L"ApplicationExtension",extension,L"Application",RRF_RT_REG_QWORD,&app,sizeof(app));
        if (!s) s=cache_value(L"Application",app,L"ApplicationUserModelId",RRF_RT_REG_SZ,actual,sizeof(actual));
        if (absent(s)) continue;
        if (s) { hr=HRESULT_FROM_WIN32(s); break; }
        if (_wcsicmp(actual,aumid)) continue;
        s=cache_value(L"Application",app,L"Package",RRF_RT_REG_QWORD,&package,sizeof(package));
        if (!s) s=cache_value(L"Package",package,L"PackageFullName",RRF_RT_REG_SZ,actual,sizeof(actual));
        if (absent(s)) continue;
        if (s) { hr=HRESULT_FROM_WIN32(s); break; }
        if (_wcsicmp(actual,h->full)) continue;
        bytes=sizeof(progid);
        s=RegGetValueW(records,id,L"ProgID",RRF_RT_REG_SZ|RRF_NOEXPAND,nullptr,progid,&bytes);
        if (absent(s)) continue;
        if (s) { hr=HRESULT_FROM_WIN32(s); break; }
        if (_wcsnicmp(progid,L"AppX",4) || !UriValidId(progid)) continue;
        /* An ambiguous application with multiple extension ProgIDs needs our
         * own command, whose activation checks the URL again. */
        if (hr==S_OK && _wcsicmp(native,progid)) { hr=S_FALSE; break; }
        wcscpy(native,progid);
        hr=S_OK;
    }
    RegCloseKey(records);
    return hr;
}

static HRESULT preference(HKEY user, URI_HANDLER *h, PCWSTR stable, PCWSTR native)
{
    WCHAR key[600];
    static const WCHAR base[]=L"Software\\Microsoft\\Windows\\Shell\\Associations\\AppUrlAssociations";
    const PCWSTR names[] = {stable, h->progid, native};
    for (SIZE_T i = 0; i < RTL_NUMBER_OF(names) && names[i]; i++) {
        _snwprintf(key, RTL_NUMBER_OF(key), L"%ls\\%ls\\%ls", base, h->host, names[i]);
        DWORD enabled = 0, bytes = sizeof(enabled);
        LSTATUS s = RegGetValueW(user, key, L"Enabled", RRF_RT_REG_DWORD, nullptr, &enabled, &bytes);
        if (s && !absent(s)) return HRESULT_FROM_WIN32(s);
        if (!s && !enabled) return S_FALSE;
    }
    _snwprintf(key,RTL_NUMBER_OF(key),L"%ls\\%ls\\UserChoice",base,h->host);
    WCHAR chosen[128];
    DWORD bytes=sizeof(chosen);
    LSTATUS s=RegGetValueW(user,key,L"ProgId",RRF_RT_REG_SZ,nullptr,chosen,&bytes);
    if (s && !absent(s)) return HRESULT_FROM_WIN32(s);
    h->preferred = FALSE;
    for (SIZE_T i = 0; !s && i < RTL_NUMBER_OF(names) && names[i]; i++)
        h->preferred |= !_wcsicmp(chosen, names[i]);
    return S_OK;
}

static HRESULT read_enrolled(HKEY machine, PCWSTR full, PCWSTR installed, FILETIME enrollment, FILETIME package,
                             const URI_ADDRESS *address, URI_HANDLERS *result)
{
    URI_HANDLER h={.enrollment = enrollment, .package = package};
    if (wcslen(full)>=RTL_NUMBER_OF(h.full)) return S_FALSE;
    wcscpy(h.full,full);
    wcscpy(h.host,address->host);
    UINT32 n=RTL_NUMBER_OF(h.family);
    if (PackageFamilyNameFromFullName(full,&n,h.family)) return S_FALSE;
    UINT32 prior=result->count;
    HRESULT hr=load_package(machine,installed,address,&h,result);
    if (hr!=S_OK) result->count=prior;
    return hr;
}

static HRESULT legacy_packages(HKEY machine, HKEY enrolled, const URI_ADDRESS *address, URI_HANDLERS *result)
{
    if (!enrolled) return S_OK;
    for (DWORD i=0;;i++) {
        WCHAR full[160];
        DWORD n=RTL_NUMBER_OF(full);
        FILETIME generation;
        LSTATUS s=RegEnumKeyExW(enrolled,i,full,&n,nullptr,nullptr,nullptr,&generation);
        if (s==ERROR_NO_MORE_ITEMS) return S_OK;
        if (s==ERROR_MORE_DATA) continue;
        if (s) return HRESULT_FROM_WIN32(s);
        HRESULT hr=read_enrolled(machine,full,nullptr,generation,(FILETIME){},address,result);
        if (FAILED(hr)) return hr;
    }
}

/* PackageUser rows bind a Package row to a User row. Join on the token SID
 * before opening a package. Merely being staged for some other user is
 * insufficient. Both registry views read the native deployment cache. */
static HRESULT repository_packages(HKEY machine, HKEY rows, HKEY packages, PCWSTR sid, const URI_ADDRESS *address,
                                   URI_HANDLERS *result)
{
    if (!rows) return S_OK;
    for (DWORD i=0;;i++) {
        WCHAR row[32];
        DWORD n=RTL_NUMBER_OF(row);
        FILETIME enrollment, package;
        LSTATUS s=RegEnumKeyExW(rows,i,row,&n,nullptr,nullptr,nullptr,&enrollment);
        if (s==ERROR_NO_MORE_ITEMS) return S_OK;
        if (s) return HRESULT_FROM_WIN32(s);
        ULONGLONG user_id=0,package_id=0;
        DWORD bytes=sizeof(user_id);
        s=RegGetValueW(rows,row,L"User",RRF_RT_REG_QWORD,nullptr,&user_id,&bytes);
        if (absent(s)) continue;
        if (s) return HRESULT_FROM_WIN32(s);
        WCHAR user_key[192], text[192];
        _snwprintf(user_key,RTL_NUMBER_OF(user_key),CACHE L"User\\Data\\%llx",user_id);
        DWORD type=0;
        union { ULONG aligned; BYTE raw[384]; WCHAR string[192]; } value={};
        bytes=sizeof(value);
        s=RegGetValueW(HKEY_LOCAL_MACHINE,user_key,L"UserSid",RRF_RT_REG_BINARY|RRF_RT_REG_SZ|
            RRF_NOEXPAND|RRF_SUBKEY_WOW6464KEY,&type,&value,&bytes);
        if (absent(s)) continue;
        if (s) return HRESULT_FROM_WIN32(s);
        if (type==REG_BINARY) {
            UNICODE_STRING user_sid={.Buffer=text,.MaximumLength=sizeof(text)};
            if (bytes<8 || bytes!=8u+4u*value.raw[1] ||
                !NT_SUCCESS(RtlConvertSidToUnicodeString(&user_sid,value.raw,FALSE)))
                return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        } else wcscpy(text,value.string);
        if (_wcsicmp(sid,text)) continue;
        bytes=sizeof(package_id);
        s=RegGetValueW(rows,row,L"Package",RRF_RT_REG_QWORD,nullptr,&package_id,&bytes);
        WCHAR full[160], installed[520]={};
        if (!s) s=cache_value(L"Package",package_id,L"PackageFullName",RRF_RT_REG_SZ,full,sizeof(full));
        if (absent(s)) continue;
        if (s) return HRESULT_FROM_WIN32(s);
        if (packages) {
            HKEY registration;
            s=RegOpenKeyExW(packages,full,0,KEY_READ,&registration);
            if (absent(s)) continue;
            if (s) return HRESULT_FROM_WIN32(s);
            RegCloseKey(registration);
        }
        s=cache_value(L"Package",package_id,L"InstalledLocation",RRF_RT_REG_SZ,installed,sizeof(installed));
        if (s && !absent(s)) return HRESULT_FROM_WIN32(s);
        WCHAR package_key[240];
        _snwprintf(package_key, RTL_NUMBER_OF(package_key), CACHE L"Package\\Data\\%llx", package_id);
        HKEY record;
        s = RegOpenKeyExW(HKEY_LOCAL_MACHINE, package_key, 0, KEY_READ | KEY_WOW64_64KEY, &record);
        if (absent(s)) continue;
        if (s) return HRESULT_FROM_WIN32(s);
        s = RegQueryInfoKeyW(record, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                            nullptr, nullptr, nullptr, &package);
        RegCloseKey(record);
        if (s) return HRESULT_FROM_WIN32(s);
        HRESULT hr=read_enrolled(machine,full,installed,enrollment,package,address,result);
        if (FAILED(hr)) return hr;
    }
}

static HRESULT deployed(HKEY user, PCWSTR sid, const URI_ADDRESS *address, URI_HANDLERS *result)
{
    HKEY machine=nullptr,enrolled=nullptr,rows=nullptr,packages=nullptr;
    const REGSAM read=KEY_READ|KEY_WOW64_64KEY;
    WCHAR enrollment[300];
    _snwprintf(enrollment,RTL_NUMBER_OF(enrollment),
               L"Software\\Microsoft\\Windows\\CurrentVersion\\Appx\\AppxAllUserStore\\%ls",sid);
    LSTATUS legacy=RegOpenKeyExW(HKEY_LOCAL_MACHINE,enrollment,0,read,&enrolled);
    LSTATUS cache=RegOpenKeyExW(HKEY_LOCAL_MACHINE,CACHE L"PackageUser\\Data",0,read,&rows);
    LSTATUS s=RegOpenKeyExW(HKEY_LOCAL_MACHINE,MACHINE_STORE,0,read,&machine);
    HRESULT hr=S_OK;
    if (s && !absent(s) && !(s==ERROR_ACCESS_DENIED && rows)) hr=HRESULT_FROM_WIN32(s);
    if (cache && !absent(cache) && !(cache==ERROR_ACCESS_DENIED && enrolled)) hr=HRESULT_FROM_WIN32(cache);
    if (legacy && !absent(legacy) && !(legacy==ERROR_ACCESS_DENIED && rows)) hr=HRESULT_FROM_WIN32(legacy);
    s=RegOpenKeyExW(user,REPOSITORY,0,read,&packages);
    if (s && !absent(s)) hr=HRESULT_FROM_WIN32(s);
    if (SUCCEEDED(hr)) hr=repository_packages(machine,rows,packages,sid,address,result);
    if (SUCCEEDED(hr)) hr=legacy_packages(machine,enrolled,address,result);
    if (packages) RegCloseKey(packages);
    if (rows) RegCloseKey(rows);
    if (enrolled) RegCloseKey(enrolled);
    if (machine) RegCloseKey(machine);
    return hr;
}

HRESULT UriDiscover(PCWSTR url, PCWSTR requested_user, BOOL publish, URI_HANDLERS *result)
{
    *result=(URI_HANDLERS){};
    URI_ADDRESS address={};
    HRESULT hr=parse_address(url,&address);
    if (FAILED(hr) || (hr == S_FALSE && (!requested_user || !*requested_user)))
        return FAILED(hr) ? hr : S_OK;
    BOOL supported = hr == S_OK;
    HANDLE effective;
    HKEY user;
    WCHAR sid[192];
    hr=caller(&effective,&user,requested_user,sid);
    if (hr!=S_OK) return hr==S_FALSE ? S_OK : hr;
    if (!supported) {
        RegCloseKey(user);
        NtClose(effective);
        return S_OK;
    }
    hr=deployed(user,sid,&address,result);
    if (FAILED(hr) || !result->count) {
        RegCloseKey(user);
        NtClose(effective);
        UriClear(result);
        return hr;
    }
    HSTRING documents[RTL_NUMBER_OF(address.host)] = {};
    BOOL read_policy[RTL_NUMBER_OF(address.host)] = {};
    HRESULT policy_status[RTL_NUMBER_OF(address.host)] = {};
    HRESULT first_error = S_OK;
    UINT32 kept = 0;
    SIZE_T host_length = wcslen(address.host);
    for (UINT32 i = 0; i < result->count; i++) {
        URI_HANDLER *h=&result->items[i];
        BOOL duplicate = FALSE;
        for (UINT32 j = 0; j < kept && !duplicate; j++)
            duplicate = !_wcsicmp(h->full, result->items[j].full) && !_wcsicmp(h->app, result->items[j].app);
        if (duplicate)
            continue;

        /* Every authority is a suffix of the request host. Fetch each grant
         * once even if several packages declare it in a different order. */
        SIZE_T suffix = host_length - wcslen(h->authority);
        HRESULT entry = UriCheckBackend(h);
        if (entry == S_OK && !read_policy[suffix]) {
            read_policy[suffix] = TRUE;
            policy_status[suffix] = UriReadPolicy(h->authority, &documents[suffix]);
        }
        if (entry == S_OK)
            entry = policy_status[suffix];
        if (entry == S_OK)
            entry = documents[suffix] ? UriAuthorizePolicy(&address, h->family, documents[suffix], suffix != 0)
                                      : S_FALSE;
        if (entry == S_OK) {
            WCHAR native[128], stable[128];
            HRESULT projected = association(h, native);
            entry = FAILED(projected) ? projected : UriClassName(h);
            if (entry == S_OK) {
                wcscpy(stable, h->progid);
                entry = UriSelectionName(h, url, sid, effective);
            }
            if (entry == S_OK) entry = preference(user, h, stable, projected == S_OK ? native : nullptr);
            if (entry == S_OK && publish) entry = UriRegisterClass(effective, sid, h->progid);
        }
        if (entry == S_OK)
            result->items[kept++] = *h;
        else if (FAILED(entry) && SUCCEEDED(first_error))
            first_error = entry;
    }
    for (SIZE_T i = 0; i < host_length; i++)
        if (documents[i])
            WindowsDeleteString(documents[i]);
    RegCloseKey(user);
    NtClose(effective);
    result->count = kept;
    if (kept)
        return S_OK;
    UriClear(result);
    return first_error;
}
