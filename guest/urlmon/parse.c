/*
 * url parsing for the protocols urlmon knows: CoInternetParseUrl over shlwapi's url functions,
 * CoInternetCombineUrl through IUri, CoInternetCompareUrl over UrlCompare.
 */
#include "urlmon_private.h"

/* too small a buffer gets the length needed, terminator included. */
static HRESULT ReturnString(LPCWSTR text, LPWSTR result, DWORD size, DWORD *length, HRESULT too_small)
{
    DWORD chars = (DWORD)lstrlenW(text);
    if (chars >= size) {
        *length = chars + 1;
        return too_small;
    }
    memcpy(result, text, (chars + 1) * sizeof(WCHAR));
    *length = chars;
    return S_OK;
}

static BOOL HasServer(LPCWSTR url)
{
    static const LPCWSTR schemes[] = {L"http:", L"https:", L"ftp:", L"news:", L"nntp:", L"telnet:", L"snews:"};
    for (DWORD i = 0; i < ARRAYSIZE(schemes); i++)
        if (!_wcsnicmp(url, schemes[i], lstrlenW(schemes[i])))
            return TRUE;
    return FALSE;
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetParseUrl(LPCWSTR url, PARSEACTION action, DWORD flags, LPWSTR result,
                                                 DWORD size, DWORD *length, DWORD reserved)
{
    if (!url || !result || !length)
        return E_INVALIDARG;
    switch (action) {
    case PARSE_CANONICALIZE:
        *length = size;
        return UrlCanonicalizeW(url, result, length, flags);
    case PARSE_ENCODE_IS_UNESCAPE:
    case PARSE_UNESCAPE:
        *length = size;
        return UrlUnescapeW((LPWSTR)url, result, length, flags);
    case PARSE_DECODE_IS_ESCAPE:
    case PARSE_ESCAPE:
        *length = size;
        return UrlEscapeW(url, result, length, flags);
    case PARSE_PATH_FROM_URL:
        *length = size;
        return PathCreateFromUrlW(url, result, length, flags);
    case PARSE_URL_FROM_PATH:
        *length = size;
        return UrlCreateFromPathW(url, result, length, flags);
    case PARSE_SCHEMA:
        *length = size;
        return UrlGetPartW(url, result, length, URL_PART_SCHEME, 0);
    case PARSE_DOMAIN:
        *length = size;
        return UrlGetPartW(url, result, length, URL_PART_HOSTNAME, 0);
    case PARSE_LOCATION: {
        *length = 0;
        LPCWSTR location = UrlGetLocationW(url);
        if (!location || (DWORD)lstrlenW(location) >= size)
            return E_FAIL;
        lstrcpyW(result, location);
        *length = (DWORD)lstrlenW(location);
        return S_OK;
    }
    case PARSE_ROOTDOCUMENT: {
        if (!HasServer(url))
            return E_FAIL;
        WCHAR scheme[32], host[INTERNET_MAX_HOST_NAME_LENGTH];
        DWORD scheme_length = ARRAYSIZE(scheme), host_length = ARRAYSIZE(host);
        if (FAILED(UrlGetPartW(url, scheme, &scheme_length, URL_PART_SCHEME, 0)) ||
            FAILED(UrlGetPartW(url, host, &host_length, URL_PART_HOSTNAME, 0)))
            return E_FAIL;
        WCHAR root[ARRAYSIZE(scheme) + ARRAYSIZE(host) + 4];
        wsprintfW(root, L"%s://%s", scheme, host);
        return ReturnString(root, result, size, length, E_OUTOFMEMORY);
    }
    case PARSE_DOCUMENT:
    case PARSE_SECURITY_URL: {
        /* a document of a known protocol is its url without the fragment. */
        if (!HasServer(url) && _wcsnicmp(url, L"file:", 5))
            return E_FAIL;
        PWSTR copy = UrlDuplicate(url);
        if (!copy)
            return E_OUTOFMEMORY;
        PWSTR hash = wcschr(copy, '#');
        if (hash)
            *hash = 0;
        HRESULT hr = ReturnString(copy, result, size, length, E_POINTER);
        UrlFree(copy);
        return hr;
    }
    case PARSE_SECURITY_DOMAIN:
    case PARSE_SITE:
    case PARSE_SERVER: {
        *length = size;
        return UrlGetPartW(url, result, length, URL_PART_HOSTNAME, 0);
    }
    case PARSE_FRIENDLY: {
        return ReturnString(url, result, size, length, E_OUTOFMEMORY);
    }
    case PARSE_ANCHOR: {
        LPCWSTR hash = wcschr(url, L'#');
        if (!hash) {
            *length = 0;
            return E_FAIL;
        }
        return ReturnString(hash, result, size, length, E_OUTOFMEMORY);
    }
    case PARSE_MIME: {
        LPWSTR mime = nullptr;
        HRESULT hr = FindMimeFromData(
          nullptr, url, nullptr, 0, nullptr, FMFD_URLASFILENAME, &mime, 0);
        if (FAILED(hr) || !mime) {
            return E_FAIL;
        }
        hr = ReturnString(mime, result, size, length, E_OUTOFMEMORY);
        CoTaskMemFree(mime);
        return hr;
    }
    default:
        return E_FAIL;
    }
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetCombineUrl(LPCWSTR base, LPCWSTR relative, DWORD flags, LPWSTR result,
                                                   DWORD size, DWORD *length, DWORD reserved)
{
    if (length)
        *length = 0;
    IUri *base_uri = nullptr, *relative_uri = nullptr, *combined = nullptr;
    HRESULT hr = CreateUri(base, Uri_CREATE_ALLOW_IMPLICIT_FILE_SCHEME, 0, &base_uri);
    if (SUCCEEDED(hr))
        hr = relative ? CreateUri(relative, Uri_CREATE_ALLOW_RELATIVE, 0, &relative_uri) : E_UNEXPECTED;
    if (SUCCEEDED(hr))
        hr = CoInternetCombineIUri(base_uri, relative_uri, flags, &combined, 0);
    BSTR text = nullptr;
    if (SUCCEEDED(hr)) {
        hr = combined->lpVtbl->GetPropertyBSTR(combined, Uri_PROPERTY_ABSOLUTE_URI, &text, 0);
        if (hr == S_FALSE)
            hr = INET_E_INVALID_URL;
    }
    if (SUCCEEDED(hr)) {
        DWORD chars = SysStringLen(text);
        if (size <= chars) {
            if (length)
                *length = chars + 1;
            hr = E_POINTER;
        } else if (result) {
            memcpy(result, text, (chars + 1) * sizeof(WCHAR));
            if (length)
                *length = chars;
            hr = S_OK;
        } else {
            hr = E_INVALIDARG;
        }
    }
    SysFreeString(text);
    if (combined)
        combined->lpVtbl->Release(combined);
    if (relative_uri)
        relative_uri->lpVtbl->Release(relative_uri);
    if (base_uri)
        base_uri->lpVtbl->Release(base_uri);
    return hr;
}

/* S_OK when the urls match, else S_FALSE. bit 0 of the flags ignores a final slash. */
DECLSPEC_EXPORT HRESULT WINAPI CoInternetCompareUrl(LPCWSTR url1, LPCWSTR url2, DWORD flags)
{
    return UrlCompareW(url1, url2, flags & 1) ? S_FALSE : S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetCanonicalizeIUri(
  IUri *uri, IUri **out, DWORD flags)
{
  if (!out) {
    return E_INVALIDARG;
  }

  *out = nullptr;
  if (!uri) {
    return E_INVALIDARG;
  }

  BSTR raw = nullptr;
  HRESULT hr = uri->lpVtbl->GetRawUri(uri, &raw);
  if (FAILED(hr) || !raw || !*raw) {
    SysFreeString(raw);
    raw = nullptr;
    hr = uri->lpVtbl->GetAbsoluteUri(uri, &raw);
  }

  if (SUCCEEDED(hr) && raw) {
    DWORD create_flags = Uri_CREATE_CANONICALIZE |
      (flags & ~Uri_CREATE_NO_CANONICALIZE);
    hr = CreateUri(raw, create_flags, 0, out);
  }

  SysFreeString(raw);
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetCombineUrlEx(
  IUri *base, LPCWSTR relative, DWORD combine_flags, IUri **combined,
  DWORD_PTR reserved)
{
  if (!combined) {
    return E_INVALIDARG;
  }

  *combined = nullptr;
  if (!base) {
    return E_INVALIDARG;
  }

  if (!relative || !*relative) {
    base->lpVtbl->AddRef(base);
    *combined = base;
    return S_OK;
  }

  IUri *rel_uri = nullptr;
  HRESULT hr = CreateUri(
    relative,
    Uri_CREATE_ALLOW_RELATIVE | Uri_CREATE_ALLOW_IMPLICIT_FILE_SCHEME,
    0, &rel_uri);
  if (FAILED(hr)) {
    return hr;
  }

  hr = CoInternetCombineIUri(base, rel_uri, combine_flags, combined, reserved);
  rel_uri->lpVtbl->Release(rel_uri);
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetParseIUri(
  IUri *uri, PARSEACTION action, DWORD flags, LPWSTR result, DWORD size,
  DWORD *length, DWORD_PTR reserved)
{
  if (!uri || !result || !length) {
    return E_INVALIDARG;
  }

  *length = 0;
  BSTR text = nullptr;
  HRESULT hr = uri->lpVtbl->GetAbsoluteUri(uri, &text);
  if (hr != S_OK || !text || !*text) {
    SysFreeString(text);
    text = nullptr;
    hr = uri->lpVtbl->GetRawUri(uri, &text);
  }

  if (FAILED(hr) || !text) {
    SysFreeString(text);
    return E_FAIL;
  }

  hr = CoInternetParseUrl(
    text, action, flags, result, size, length, (DWORD)reserved);
  SysFreeString(text);
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetGetSecurityUrl(
  LPCWSTR url, LPWSTR *sec_url, DWORD psu_action, DWORD reserved)
{
  (void)psu_action;
  (void)reserved;
  if (!sec_url) {
    return E_INVALIDARG;
  }

  *sec_url = nullptr;
  if (!url) {
    return E_INVALIDARG;
  }

  WCHAR stack[INTERNET_MAX_URL_LENGTH];
  DWORD len = 0;
  HRESULT hr = CoInternetParseUrl(
    url, PARSE_SECURITY_URL, 0, stack, ARRAYSIZE(stack), &len, 0);
  LPCWSTR src = SUCCEEDED(hr) ? stack : url;

  DWORD chars = (DWORD)lstrlenW(src);
  LPWSTR out = CoTaskMemAlloc(((SIZE_T)chars + 1) * sizeof(WCHAR));
  if (!out) {
    return E_OUTOFMEMORY;
  }

  memcpy(out, src, ((SIZE_T)chars + 1) * sizeof(WCHAR));
  *sec_url = out;
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetGetSecurityUrlEx(
  IUri *uri, IUri **sec_uri, DWORD psu_action, DWORD_PTR reserved)
{
  if (!sec_uri) {
    return E_INVALIDARG;
  }

  *sec_uri = nullptr;
  if (!uri) {
    return E_INVALIDARG;
  }

  BSTR raw = nullptr;
  HRESULT hr = uri->lpVtbl->GetAbsoluteUri(uri, &raw);
  if (hr != S_OK || !raw || !*raw) {
    SysFreeString(raw);
    raw = nullptr;
    hr = uri->lpVtbl->GetRawUri(uri, &raw);
  }

  if (FAILED(hr) || !raw) {
    SysFreeString(raw);
    return E_INVALIDARG;
  }

  LPWSTR sec = nullptr;
  hr = CoInternetGetSecurityUrl(raw, &sec, psu_action, (DWORD)reserved);
  SysFreeString(raw);
  if (FAILED(hr)) {
    return hr;
  }

  hr = CreateUri(
    sec, Uri_CREATE_ALLOW_IMPLICIT_FILE_SCHEME | Uri_CREATE_ALLOW_RELATIVE,
    0, sec_uri);
  CoTaskMemFree(sec);
  return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetGetProtocolFlags(
  LPCWSTR url, DWORD *flags, DWORD reserved)
{
  (void)reserved;
  if (!flags) {
    return E_INVALIDARG;
  }

  *flags = 0;
  if (!url) {
    return E_INVALIDARG;
  }

  WCHAR scheme[32];
  DWORD len = ARRAYSIZE(scheme);
  if (FAILED(UrlGetPartW(url, scheme, &len, URL_PART_SCHEME, 0))) {
    return INET_E_UNKNOWN_PROTOCOL;
  }

  if (!_wcsicmp(scheme, L"http") || !_wcsicmp(scheme, L"https") ||
      !_wcsicmp(scheme, L"ftp")) {
    *flags = 0x00000001;
    return S_OK;
  }

  if (!_wcsicmp(scheme, L"file") || !_wcsicmp(scheme, L"res") ||
      !_wcsicmp(scheme, L"about")) {
    *flags = 0x00000002;
    return S_OK;
  }

  WCHAR key[80];
  wsprintfW(key, L"PROTOCOLS\\Handler\\%s", scheme);
  HKEY hk;
  if (!RegOpenKeyExW(HKEY_CLASSES_ROOT, key, 0, KEY_READ, &hk)) {
    RegCloseKey(hk);
    *flags = 0x00000001;
    return S_OK;
  }

  return INET_E_UNKNOWN_PROTOCOL;
}

DECLSPEC_EXPORT HRESULT WINAPI CoInternetQueryInfo(
  LPCWSTR url, DWORD query_option, DWORD query_flags, LPVOID buffer,
  DWORD buffer_size, DWORD *returned, DWORD reserved)
{
  (void)query_flags;
  (void)reserved;
  if (returned) {
    *returned = 0;
  }

  if (!url || !buffer) {
    return E_INVALIDARG;
  }

  WCHAR scheme[32] = L"";
  DWORD slen = ARRAYSIZE(scheme);
  UrlGetPartW(url, scheme, &slen, URL_PART_SCHEME, 0);

  BOOL is_http = !_wcsicmp(scheme, L"http") || !_wcsicmp(scheme, L"https");
  BOOL is_net = is_http || !_wcsicmp(scheme, L"ftp");
  BOOL is_https = !_wcsicmp(scheme, L"https");
  BOOL is_known = is_net || !_wcsicmp(scheme, L"file") ||
    !_wcsicmp(scheme, L"about") || !_wcsicmp(scheme, L"res");

  if (query_option == 4) {
    LPWSTR mime = nullptr;
    HRESULT hr = FindMimeFromData(
      nullptr, url, nullptr, 0, nullptr, FMFD_URLASFILENAME, &mime, 0);
    if (FAILED(hr) || !mime) {
      return INET_E_QUERYOPTION_UNKNOWN;
    }

    DWORD bytes = ((DWORD)lstrlenW(mime) + 1) * sizeof(WCHAR);
    if (returned) {
      *returned = bytes;
    }
    if (buffer_size < bytes) {
      CoTaskMemFree(mime);
      return E_OUTOFMEMORY;
    }

    memcpy(buffer, mime, bytes);
    CoTaskMemFree(mime);
    return S_OK;
  }

  if (buffer_size < sizeof(DWORD)) {
    return E_INVALIDARG;
  }

  DWORD value = 0;
  switch (query_option) {
    case 7:
      value = is_known ? 1 : 0;
      break;
    case 8:
      value = is_net ? 1 : 0;
      break;
    case 9:
    case 10:
    case 11:
      value = 0;
      break;
    case 12:
    case 15:
      value = is_http ? 1 : 0;
      break;
    case 13:
      value = is_https ? 1 : 0;
      break;
    case 14:
      value = is_known ? 1 : 0;
      break;
    default:
      return INET_E_QUERYOPTION_UNKNOWN;
  }

  *(DWORD *)buffer = value;
  if (returned) {
    *returned = sizeof(DWORD);
  }

  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI IsValidURL(
  LPBC pbc, LPCWSTR url, DWORD reserved)
{
  (void)pbc;
  if (!url || reserved) {
    return E_INVALIDARG;
  }

  if (!*url) {
    return S_FALSE;
  }

  IUri *uri = nullptr;
  HRESULT hr = CreateUri(
    url, Uri_CREATE_NO_CANONICALIZE | Uri_CREATE_ALLOW_IMPLICIT_FILE_SCHEME,
    0, &uri);
  if (FAILED(hr) || !uri) {
    return S_FALSE;
  }

  DWORD scheme = URL_SCHEME_UNKNOWN;
  uri->lpVtbl->GetScheme(uri, &scheme);
  BSTR name = nullptr;
  BOOL has_scheme = uri->lpVtbl->GetSchemeName(uri, &name) == S_OK &&
    name && *name;
  SysFreeString(name);
  uri->lpVtbl->Release(uri);
  return (scheme != URL_SCHEME_UNKNOWN || has_scheme) ? S_OK : S_FALSE;
}

HRESULT WINAPI UrlmonOrd601(
  IUri *base, IUri *relative, DWORD flags, IUri **result, DWORD_PTR reserved)
{
  return CoInternetCombineIUri(base, relative, flags, result, reserved);
}

HRESULT WINAPI UrlmonOrd602(
  LPBC pbc, LPCWSTR url, DWORD flags, DWORD reserved)
{
  (void)flags;
  return IsValidURL(pbc, url, reserved);
}

HRESULT WINAPI UrlmonOrd604(
  IUri *uri, PARSEACTION action, DWORD flags, LPWSTR result, DWORD size,
  DWORD *length, DWORD_PTR reserved, DWORD ext_flags)
{
  (void)ext_flags;
  return CoInternetParseIUri(
    uri, action, flags, result, size, length, reserved);
}

HRESULT WINAPI UrlmonOrd605(
  IUri *base, LPCWSTR relative, DWORD flags, IUri **result,
  DWORD_PTR reserved, DWORD ext_flags)
{
  (void)ext_flags;
  return CoInternetCombineUrlEx(base, relative, flags, result, reserved);
}
