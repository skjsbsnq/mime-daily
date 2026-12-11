#include "appuri.h"
#include <mime/win32/winhttp.h>
#include <mime/win32/winnls.h>

/* Windows.Data.Json supplies the parser. The JSON document is fetched only after
 * finding an installed application declaring this exact DNS host. */
MIME_DEFINE_GUID(IID_UriJsonArrayStatics,0xdb1434a9,0xe164,0x499f,0x93,0xe2,0x8a,0x8f,0x49,0xbb,0x90,0xba);
MIME_DEFINE_GUID(IID_UriJsonVector,0xd44662bc,0xdce3,0x59a8,0x92,0x72,0x4b,0x21,0x0f,0x33,0x90,0x8b);
typedef HRESULT (STDMETHODCALLTYPE *JsonMember)(void *, HSTRING, void *);
typedef HRESULT (STDMETHODCALLTYPE *JsonElement)(void *, UINT32, void *);
typedef HRESULT (STDMETHODCALLTYPE *JsonSize)(void *, UINT32 *);
#define METHOD(t,p,i) ((t)((*(void ***)(p))[i]))
#define NO_MEMBER ((HRESULT)0x83750009L)
#define MAX_POLICY 65536

static void drop(IUnknown *p)
{
    if (p)
        p->lpVtbl->Release(p);
}

static HRESULT member(IUnknown *object, unsigned method, PCWSTR key, void *out)
{
    HSTRING_HEADER header;
    HSTRING name;
    HRESULT hr = WindowsCreateStringReference(key, wcslen(key), &header, &name);
    return FAILED(hr) ? hr : METHOD(JsonMember, object, method)(object, name, out);
}

static HRESULT count(IUnknown *array, UINT32 *n)
{
    IUnknown *vector;
    HRESULT hr = array->lpVtbl->QueryInterface(array, &IID_UriJsonVector, (void **)&vector);
    if (SUCCEEDED(hr)) {
        hr = METHOD(JsonSize, vector, 7)(vector, n);
        drop(vector);
    }
    return hr;
}

/* Match against the path alone. '*' may span path components. */
static BOOL matches(PCWSTR pattern, UINT32 n, const URI_ADDRESS *address)
{
    UINT32 p = 0, i = 0, star = ~0u, retry = 0;
    while (i < address->path_length) {
        if (p < n && pattern[p] == L'*') {
            star = ++p;
            retry = i;
        } else if (p < n && pattern[p] == address->path[i]) {
            p++;
            i++;
        } else if (star != ~0u) {
            p = star;
            i = ++retry;
        } else {
            return FALSE;
        }
    }
    while (p < n && pattern[p] == L'*')
        p++;
    return p == n;
}

static HRESULT path_list(IUnknown *object, PCWSTR key, const URI_ADDRESS *address, BOOL absent, BOOL *match)
{
    IUnknown *array = nullptr;
    HRESULT hr = member(object, 9, key, &array);
    *match = FALSE;
    if (hr == NO_MEMBER) {
        *match = absent;
        return S_OK;
    }
    UINT32 n = 0;
    if (SUCCEEDED(hr))
        hr = count(array, &n);
    for (UINT32 i = 0; SUCCEEDED(hr) && i < n; i++) {
        HSTRING pattern = nullptr;
        hr = METHOD(JsonElement, array, 8)(array, i, &pattern);
        if (SUCCEEDED(hr)) {
            UINT32 length;
            PCWSTR text = WindowsGetStringRawBuffer(pattern, &length);
            *match |= matches(text, length, address);
        }
        WindowsDeleteString(pattern);
    }
    drop(array);
    return hr;
}

HRESULT UriAuthorizePolicy(const URI_ADDRESS *address, PCWSTR family, HSTRING text, BOOL subdomain)
{
    HSTRING_HEADER header;
    HSTRING name;
    static const WCHAR class_name[] = L"Windows.Data.Json.JsonArray";
    IUnknown *factory = nullptr, *array = nullptr;
    HRESULT hr = WindowsCreateStringReference(class_name, RTL_NUMBER_OF(class_name)-1, &header, &name);
    if (SUCCEEDED(hr))
        hr = RoGetActivationFactory(name, &IID_UriJsonArrayStatics, (void **)&factory);
    if (SUCCEEDED(hr))
        hr = METHOD(JsonMember, factory, 6)(factory, text, &array);
    UINT32 n = 0;
    if (SUCCEEDED(hr))
        hr = count(array, &n);
    BOOL allowed = FALSE, denied = FALSE;
    for (UINT32 i = 0; SUCCEEDED(hr) && i < n; i++) {
        IUnknown *object = nullptr;
        HSTRING identity = nullptr;
        hr = METHOD(JsonElement, array, 6)(array, i, &object);
        if (SUCCEEDED(hr))
            hr = member(object, 10, L"packageFamilyName", &identity);
        UINT32 length;
        PCWSTR id = WindowsGetStringRawBuffer(identity, &length);
        if (SUCCEEDED(hr) && wcslen(family) == length && !_wcsnicmp(id, family, length)) {
            BOOL include = FALSE, exclude = FALSE;
            hr = path_list(object, L"paths", address, TRUE, &include);
            if (SUCCEEDED(hr))
                hr = path_list(object, L"excludePaths", address, FALSE, &exclude);
            BOOLEAN allow_subdomains=FALSE;
            if (subdomain && SUCCEEDED(hr)) {
                hr=member(object,12,L"allowSubdomains",&allow_subdomains);
                if (hr==NO_MEMBER) hr=S_OK;
            }
            allowed |= include && (!subdomain || allow_subdomains);
            denied |= exclude;
        }
        WindowsDeleteString(identity);
        drop(object);
    }
    drop(array);
    drop(factory);
    return FAILED(hr) ? hr : allowed && !denied ? S_OK : S_FALSE;
}

static HRESULT fetch(HINTERNET connection, PCWSTR location, HSTRING *document)
{
    HINTERNET request = WinHttpOpenRequest(connection, L"GET", location, nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE);
    if (!request)
        return HRESULT_FROM_WIN32(GetLastError());
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER, status = 0, bytes = sizeof(status);
    HRESULT hr = S_OK;
    if (!WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy)) ||
        !WinHttpSendRequest(request, nullptr, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse(request, nullptr) ||
        !WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr,
                             &status, &bytes, nullptr))
        hr = HRESULT_FROM_WIN32(GetLastError());
    else if (status != 200)
        hr = status == 404 || status == 410 ? S_FALSE : E_ACCESSDENIED;

    char *body = nullptr;
    DWORD used = 0;
    if (hr == S_OK && !(body = HeapAlloc(GetProcessHeap(), 0, MAX_POLICY + 1)))
        hr = E_OUTOFMEMORY;
    while (hr == S_OK) {
        DWORD read = 0;
        if (!WinHttpReadData(request, body + used, MAX_POLICY + 1 - used, &read))
            hr = HRESULT_FROM_WIN32(GetLastError());
        if (!read)
            break;
        used += read;
        if (used > MAX_POLICY)
            hr = E_INVALIDARG;
    }
    if (hr == S_OK) {
        int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, body, used, nullptr, 0);
        WCHAR *wide = n ? HeapAlloc(GetProcessHeap(), 0, n * sizeof(WCHAR)) : nullptr;
        if (!n)
            hr = E_INVALIDARG;
        else if (!wide)
            hr = E_OUTOFMEMORY;
        else if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, body, used, wide, n) != n)
            hr = E_INVALIDARG;
        else
            hr = WindowsCreateString(wide, n, document);
        if (wide)
            HeapFree(GetProcessHeap(), 0, wide);
    }
    if (body)
        HeapFree(GetProcessHeap(), 0, body);
    WinHttpCloseHandle(request);
    return hr;
}

HRESULT UriReadPolicy(PCWSTR host, HSTRING *document)
{
    *document=nullptr;
    HINTERNET session = WinHttpOpen(L"Mime AppUriHandler", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0);
    if (!session)
        return HRESULT_FROM_WIN32(GetLastError());
    WinHttpSetTimeouts(session, 5000, 5000, 5000, 5000);
    HINTERNET connection = WinHttpConnect(session, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    HRESULT hr = connection ? fetch(connection, L"/windows-app-web-link", document) : HRESULT_FROM_WIN32(GetLastError());
    if (hr == S_FALSE)
        hr = fetch(connection, L"/.well-known/windows-app-web-link", document);
    if (connection)
        WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return hr;
}
