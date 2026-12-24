/*
 * Windows.Foundation.Uri: a string parsed into its parts once, then each part handed out. the parts are put back
 * together as the absolute form, as measured on windows 11: the scheme and the host in lower case, a default port
 * left out, an empty path of a server made "/", dot segments removed, spaces and controls of the path and the host
 * escaped, escapes of unreserved characters decoded and the others in upper case hex. the query, the fragment and
 * characters outside ascii stay as they are.
 */
#include "iertutil_private.h"
#include <rtl.h>

typedef struct URI {
    WRT_AGILE Object;
    WCHAR *Raw, *Scheme, *User, *Password, *Host, *Path, *Query, *Fragment;
    WCHAR *Absolute, *Display, *Domain, *Extension;
    INT32 Port;
    BOOL HasAuthority, HasUser, HasPassword, HasPort;
} URI;

static const WCHAR g_uri_class[] = L"Windows.Foundation.Uri";

/* ------------------------------------------------------------------ strings */

typedef struct BUILDER {
    WCHAR *Data;
    SIZE_T Length, Capacity;
    BOOL Failed;
} BUILDER;

static void put_chars(BUILDER *b, const WCHAR *text, SIZE_T length)
{
    if (b->Failed)
        return;
    if (b->Length + length + 1 > b->Capacity) {
        SIZE_T capacity = b->Capacity ? b->Capacity * 2 : 64;
        while (capacity < b->Length + length + 1)
            capacity *= 2;
        WCHAR *grown = b->Data ? HeapReAlloc(GetProcessHeap(), 0, b->Data, capacity * sizeof(WCHAR))
                               : HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(WCHAR));
        if (!grown) {
            b->Failed = TRUE;
            return;
        }
        b->Data = grown;
        b->Capacity = capacity;
    }
    memcpy(b->Data + b->Length, text, length * sizeof(WCHAR));
    b->Length += length;
    b->Data[b->Length] = 0;
}

static void put_text(BUILDER *b, const WCHAR *text)
{
    if (text)
        put_chars(b, text, wcslen(text));
}

static void put_char(BUILDER *b, WCHAR c)
{
    put_chars(b, &c, 1);
}

/* the finished text, an empty string for nothing written; nullptr only when memory ran out. */
static WCHAR *finish(BUILDER *b)
{
    if (b->Failed) {
        HeapFree(GetProcessHeap(), 0, b->Data);
        return nullptr;
    }
    if (!b->Data)
        put_chars(b, L"", 0);
    return b->Failed ? nullptr : b->Data;
}

static WCHAR *copy_range(const WCHAR *start, SIZE_T length)
{
    BUILDER b = {};
    put_chars(&b, start, length);
    return finish(&b);
}

static void put_escaped_byte(BUILDER *b, BYTE value)
{
    static const WCHAR hex[] = L"0123456789ABCDEF";
    WCHAR text[3] = {L'%', hex[value >> 4], hex[value & 15]};
    put_chars(b, text, 3);
}

/* a character as utf-8 percent escapes, a surrogate pair as one character. */
static SIZE_T put_escaped_char(BUILDER *b, const WCHAR *text, SIZE_T available)
{
    UINT32 c = text[0];
    SIZE_T used = 1;
    if (c >= 0xD800 && c < 0xDC00 && available > 1 && text[1] >= 0xDC00 && text[1] < 0xE000) {
        c = 0x10000 + ((c - 0xD800) << 10) + (text[1] - 0xDC00);
        used = 2;
    }
    if (c < 0x80) {
        put_escaped_byte(b, (BYTE)c);
    } else if (c < 0x800) {
        put_escaped_byte(b, (BYTE)(0xC0 | c >> 6));
        put_escaped_byte(b, (BYTE)(0x80 | (c & 0x3F)));
    } else if (c < 0x10000) {
        put_escaped_byte(b, (BYTE)(0xE0 | c >> 12));
        put_escaped_byte(b, (BYTE)(0x80 | (c >> 6 & 0x3F)));
        put_escaped_byte(b, (BYTE)(0x80 | (c & 0x3F)));
    } else {
        put_escaped_byte(b, (BYTE)(0xF0 | c >> 18));
        put_escaped_byte(b, (BYTE)(0x80 | (c >> 12 & 0x3F)));
        put_escaped_byte(b, (BYTE)(0x80 | (c >> 6 & 0x3F)));
        put_escaped_byte(b, (BYTE)(0x80 | (c & 0x3F)));
    }
    return used;
}

static int hex_value(WCHAR c)
{
    if (c >= L'0' && c <= L'9')
        return c - L'0';
    if (c >= L'a' && c <= L'f')
        return c - L'a' + 10;
    if (c >= L'A' && c <= L'F')
        return c - L'A' + 10;
    return -1;
}

static BOOL unreserved(WCHAR c)
{
    return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'-' ||
           c == L'.' || c == L'_' || c == L'~';
}

/* a path or a host with spaces and controls escaped, and its escapes made canonical. */
static WCHAR *escaped_part(const WCHAR *start, SIZE_T length)
{
    static const WCHAR hex[] = L"0123456789ABCDEF";
    BUILDER b = {};
    for (SIZE_T i = 0; i < length;) {
        WCHAR c = start[i];
        if (c == L'%' && i + 2 < length && hex_value(start[i + 1]) >= 0 && hex_value(start[i + 2]) >= 0) {
            WCHAR value = (WCHAR)(hex_value(start[i + 1]) << 4 | hex_value(start[i + 2]));
            if (unreserved(value)) {
                put_char(&b, value);
            } else {
                WCHAR text[3] = {L'%', hex[value >> 4], hex[value & 15]};
                put_chars(&b, text, 3);
            }
            i += 3;
        } else if (c <= 0x20 || c == 0x7F) {
            i += put_escaped_char(&b, start + i, length - i);
        } else {
            put_char(&b, start[i++]);
        }
    }
    return finish(&b);
}

static WCHAR lower(WCHAR c)
{
    return c >= L'A' && c <= L'Z' ? (WCHAR)(c + 32) : c;
}

static WCHAR *lower_range(const WCHAR *start, SIZE_T length)
{
    WCHAR *text = copy_range(start, length);
    if (text)
        for (WCHAR *p = text; *p; p++)
            *p = lower(*p);
    return text;
}

/* ------------------------------------------------------------------ parsing */

static INT32 default_port(const WCHAR *scheme)
{
    if (!wcscmp(scheme, L"http") || !wcscmp(scheme, L"ws"))
        return 80;
    if (!wcscmp(scheme, L"https") || !wcscmp(scheme, L"wss"))
        return 443;
    if (!wcscmp(scheme, L"ftp"))
        return 21;
    return -1;
}

static BOOL backslash_is_slash(const WCHAR *scheme)
{
    return !wcscmp(scheme, L"http") || !wcscmp(scheme, L"https") || !wcscmp(scheme, L"ftp") ||
           !wcscmp(scheme, L"file") || !wcscmp(scheme, L"ws") || !wcscmp(scheme, L"wss");
}

/* the path without "." and ".." segments, as RFC 3986 removes them. */
static WCHAR *without_dots(const WCHAR *path)
{
    SIZE_T length = wcslen(path);
    WCHAR *out = HeapAlloc(GetProcessHeap(), 0, (length + 2) * sizeof(WCHAR));
    if (!out)
        return nullptr;
    SIZE_T n = 0;
    const WCHAR *in = path;
    while (*in) {
        if (!wcsncmp(in, L"../", 3)) {
            in += 3;
        } else if (!wcsncmp(in, L"./", 2)) {
            in += 2;
        } else if (!wcsncmp(in, L"/./", 3)) {
            in += 2;
        } else if (!wcscmp(in, L"/.")) {
            in += 1;
            out[n++] = L'/';
            break;
        } else if (!wcsncmp(in, L"/../", 4) || !wcscmp(in, L"/..")) {
            BOOL end = !in[3];
            in += 3;
            while (n && out[n - 1] != L'/')
                n--;
            if (n)
                n--;
            if (end) {
                out[n++] = L'/';
                break;
            }
        } else if (!wcscmp(in, L".") || !wcscmp(in, L"..")) {
            break;
        } else {
            do
                out[n++] = *in++;
            while (*in && *in != L'/');
        }
    }
    out[n] = 0;
    return out;
}

static void uri_free_parts(URI *u)
{
    WCHAR **parts[] = {&u->Raw,      &u->Scheme,  &u->User,   &u->Password, &u->Host,   &u->Path,
                       &u->Query,    &u->Fragment, &u->Absolute, &u->Display, &u->Domain, &u->Extension};
    for (ULONG i = 0; i < RTL_NUMBER_OF(parts); i++) {
        HeapFree(GetProcessHeap(), 0, *parts[i]);
        *parts[i] = nullptr;
    }
}

static BOOL is_ip_literal(const WCHAR *host)
{
    if (host[0] == L'[')
        return TRUE;
    for (const WCHAR *p = host; *p; p++)
        if ((*p < L'0' || *p > L'9') && *p != L'.')
            return FALSE;
    return *host != 0;
}

/*
 * the last two labels of a name, three when the top one is a country of two letters under a short label like
 * "co.uk", nothing for an address or a single label.
 */
static WCHAR *domain_of(const WCHAR *host)
{
    if (!*host || is_ip_literal(host) || !wcschr(host, L'.'))
        return copy_range(L"", 0);
    const WCHAR *end = host + wcslen(host), *dots[3] = {};
    int count = 0;
    for (const WCHAR *p = end; p > host && count < 3; p--)
        if (p[-1] == L'.')
            dots[count++] = p - 1;
    int labels = 2;
    if (count >= 2 && end - dots[0] - 1 == 2 && dots[0] - dots[1] - 1 <= 3)
        labels = 3;
    const WCHAR *start = count >= labels ? dots[labels - 1] + 1 : host;
    return copy_range(start, (SIZE_T)(end - start));
}

static WCHAR *extension_of(const WCHAR *path)
{
    const WCHAR *segment = wcsrchr(path, L'/');
    segment = segment ? segment + 1 : path;
    const WCHAR *dot = wcsrchr(segment, L'.');
    return dot && dot[1] ? copy_range(dot, wcslen(dot)) : copy_range(L"", 0);
}

static HRESULT compose(URI *u)
{
    BUILDER whole = {}, shown = {};
    BUILDER *both[] = {&whole, &shown};
    for (ULONG i = 0; i < 2; i++) {
        BUILDER *b = both[i];
        put_text(b, u->Scheme);
        put_char(b, L':');
        if (u->HasAuthority) {
            put_text(b, L"//");
            if (i == 0 && u->HasUser) {
                put_text(b, u->User);
                if (u->HasPassword) {
                    put_char(b, L':');
                    put_text(b, u->Password);
                }
                put_char(b, L'@');
            }
            put_text(b, u->Host);
            if (u->HasPort && u->Port != default_port(u->Scheme)) {
                WCHAR port[16];
                _snwprintf(port, RTL_NUMBER_OF(port), L":%d", u->Port);
                put_text(b, port);
            }
        }
        put_text(b, u->Path);
        put_text(b, u->Query);
        put_text(b, u->Fragment);
    }
    u->Absolute = finish(&whole);
    u->Display = finish(&shown);
    u->Domain = domain_of(u->Host);
    u->Extension = extension_of(u->Path);
    return u->Absolute && u->Display && u->Domain && u->Extension ? S_OK : E_OUTOFMEMORY;
}

static HRESULT parse(URI *u, const WCHAR *text, SIZE_T length)
{
    if (!length)
        return E_POINTER;
    while (length && text[0] <= 0x20) {
        text++;
        length--;
    }
    while (length && text[length - 1] <= 0x20)
        length--;
    if (!(u->Raw = copy_range(text, length)))
        return E_OUTOFMEMORY;
    const WCHAR *p = text, *end = text + length;
    if (p == end || !((*p >= L'a' && *p <= L'z') || (*p >= L'A' && *p <= L'Z')))
        return E_INVALIDARG;
    while (p < end && ((*p >= L'a' && *p <= L'z') || (*p >= L'A' && *p <= L'Z') || (*p >= L'0' && *p <= L'9') ||
                       *p == L'+' || *p == L'-' || *p == L'.'))
        p++;
    if (p == end || *p != L':')
        return E_INVALIDARG;
    if (!(u->Scheme = lower_range(text, (SIZE_T)(p - text))))
        return E_OUTOFMEMORY;
    p++;
    BOOL slashes = backslash_is_slash(u->Scheme);
    u->Port = default_port(u->Scheme) < 0 ? 0 : default_port(u->Scheme);
    if (end - p >= 2 && (p[0] == L'/' || (slashes && p[0] == L'\\')) && (p[1] == L'/' || (slashes && p[1] == L'\\'))) {
        p += 2;
        const WCHAR *authority = p;
        while (p < end && *p != L'/' && *p != L'?' && *p != L'#' && !(slashes && *p == L'\\'))
            p++;
        const WCHAR *authority_end = p, *host = authority;
        for (const WCHAR *q = authority_end; q > authority; q--)
            if (q[-1] == L'@') {
                host = q;
                break;
            }
        u->HasAuthority = TRUE;
        if (host != authority) {
            const WCHAR *info_end = host - 1, *colon = authority;
            while (colon < info_end && *colon != L':')
                colon++;
            u->HasUser = TRUE;
            if (!(u->User = escaped_part(authority, (SIZE_T)(colon - authority))))
                return E_OUTOFMEMORY;
            if (colon < info_end) {
                u->HasPassword = TRUE;
                if (!(u->Password = escaped_part(colon + 1, (SIZE_T)(info_end - colon - 1))))
                    return E_OUTOFMEMORY;
            }
        }
        const WCHAR *host_end = authority_end;
        if (host < authority_end && *host == L'[') {
            const WCHAR *close = host;
            while (close < authority_end && *close != L']')
                close++;
            if (close == authority_end)
                return E_INVALIDARG;
            host_end = close + 1;
        } else {
            for (const WCHAR *q = host; q < authority_end; q++)
                if (*q == L':') {
                    host_end = q;
                    break;
                }
        }
        if (host_end < authority_end) {
            if (*host_end != L':')
                return E_INVALIDARG;
            const WCHAR *digits = host_end + 1;
            if (digits < authority_end) {
                INT64 port = 0;
                for (const WCHAR *q = digits; q < authority_end; q++) {
                    if (*q < L'0' || *q > L'9')
                        return E_INVALIDARG;
                    port = port * 10 + (*q - L'0');
                    if (port > 65535)
                        return E_INVALIDARG;
                }
                u->Port = (INT32)port;
                u->HasPort = TRUE;
            }
        }
        if (!(u->Host = escaped_part(host, (SIZE_T)(host_end - host))))
            return E_OUTOFMEMORY;
        for (WCHAR *q = u->Host; *q; q++)
            *q = lower(*q);
    } else if (!(u->Host = copy_range(L"", 0))) {
        return E_OUTOFMEMORY;
    }
    const WCHAR *path = p;
    while (p < end && *p != L'?' && *p != L'#')
        p++;
    WCHAR *raw_path = escaped_part(path, (SIZE_T)(p - path));
    if (!raw_path)
        return E_OUTOFMEMORY;
    if (slashes)
        for (WCHAR *q = raw_path; *q; q++)
            if (*q == L'\\')
                *q = L'/';
    if (u->HasAuthority && !*raw_path) {
        HeapFree(GetProcessHeap(), 0, raw_path);
        raw_path = copy_range(L"/", 1);
        if (!raw_path)
            return E_OUTOFMEMORY;
    }
    u->Path = u->HasAuthority || raw_path[0] == L'/' ? without_dots(raw_path) : copy_range(raw_path, wcslen(raw_path));
    HeapFree(GetProcessHeap(), 0, raw_path);
    if (!u->Path)
        return E_OUTOFMEMORY;
    const WCHAR *query = p;
    if (p < end && *p == L'?')
        while (p < end && *p != L'#')
            p++;
    if (!(u->Query = copy_range(query, (SIZE_T)(p - query))))
        return E_OUTOFMEMORY;
    if (!(u->Fragment = copy_range(p, (SIZE_T)(end - p))))
        return E_OUTOFMEMORY;
    if (!u->User && !(u->User = copy_range(L"", 0)))
        return E_OUTOFMEMORY;
    if (!u->Password && !(u->Password = copy_range(L"", 0)))
        return E_OUTOFMEMORY;
    return compose(u);
}

/* ------------------------------------------------------------------ the object */

static URI *uri_of(void *iface)
{
    return (URI *)((WRT_IFACE *)iface)->Owner;
}

static HRESULT give(const WCHAR *text, HSTRING *out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    return WindowsCreateString(text, (UINT32)wcslen(text), out);
}

static HRESULT STDMETHODCALLTYPE get_absolute(void *This, HSTRING *out) { return give(uri_of(This)->Absolute, out); }
static HRESULT STDMETHODCALLTYPE get_display(void *This, HSTRING *out) { return give(uri_of(This)->Display, out); }
static HRESULT STDMETHODCALLTYPE get_domain(void *This, HSTRING *out) { return give(uri_of(This)->Domain, out); }
static HRESULT STDMETHODCALLTYPE get_extension(void *This, HSTRING *out) { return give(uri_of(This)->Extension, out); }
static HRESULT STDMETHODCALLTYPE get_fragment(void *This, HSTRING *out) { return give(uri_of(This)->Fragment, out); }
/* an address of ipv6 without its brackets. */
static HRESULT STDMETHODCALLTYPE get_host(void *This, HSTRING *out)
{
    const WCHAR *host = uri_of(This)->Host;
    SIZE_T length = wcslen(host);
    if (!out)
        return E_POINTER;
    if (length >= 2 && host[0] == L'[' && host[length - 1] == L']')
        return WindowsCreateString(host + 1, (UINT32)(length - 2), out);
    return give(host, out);
}
static HRESULT STDMETHODCALLTYPE get_password(void *This, HSTRING *out) { return give(uri_of(This)->Password, out); }
static HRESULT STDMETHODCALLTYPE get_path(void *This, HSTRING *out) { return give(uri_of(This)->Path, out); }
static HRESULT STDMETHODCALLTYPE get_query(void *This, HSTRING *out) { return give(uri_of(This)->Query, out); }
static HRESULT STDMETHODCALLTYPE get_raw(void *This, HSTRING *out) { return give(uri_of(This)->Raw, out); }
static HRESULT STDMETHODCALLTYPE get_scheme(void *This, HSTRING *out) { return give(uri_of(This)->Scheme, out); }
static HRESULT STDMETHODCALLTYPE get_user(void *This, HSTRING *out) { return give(uri_of(This)->User, out); }

static HRESULT STDMETHODCALLTYPE get_query_parsed(void *This, void **out)
{
    if (!out)
        return E_POINTER;
    const WCHAR *query = uri_of(This)->Query;
    return IeDecoderNew(query, wcslen(query), out);
}

static HRESULT STDMETHODCALLTYPE get_port(void *This, INT32 *out)
{
    if (!out)
        return E_POINTER;
    *out = uri_of(This)->Port;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE get_suspicious(void *This, BOOLEAN *out)
{
    if (!out)
        return E_POINTER;
    *out = FALSE;
    return S_OK;
}

typedef HRESULT(STDMETHODCALLTYPE *URI_GET_STRING)(void *, HSTRING *);

/* the absolute form of any uri object, through slot 6 of its IUriRuntimeClass. */
static HRESULT absolute_of(IUnknown *other, HSTRING *out)
{
    *out = nullptr;
    void *uri = nullptr;
    HRESULT hr = other->lpVtbl->QueryInterface(other, &IID_IUriRuntimeClass, &uri);
    if (FAILED(hr))
        return hr;
    hr = ((URI_GET_STRING)(*(void ***)uri)[6])(uri, out);
    ((IUnknown *)uri)->lpVtbl->Release(uri);
    return hr;
}

static HRESULT STDMETHODCALLTYPE equals(void *This, IUnknown *other, BOOLEAN *out)
{
    if (!out)
        return E_POINTER;
    *out = FALSE;
    if (!other)
        return S_OK;
    HSTRING text;
    HRESULT hr = absolute_of(other, &text);
    if (FAILED(hr))
        return hr;
    UINT32 length;
    const WCHAR *raw = WindowsGetStringRawBuffer(text, &length);
    const WCHAR *mine = uri_of(This)->Absolute;
    *out = wcslen(mine) == length && !memcmp(mine, raw, length * sizeof(WCHAR));
    WindowsDeleteString(text);
    return S_OK;
}

static HRESULT uri_create(const WCHAR *text, SIZE_T length, void **out);

/* a reference resolved against this uri as RFC 3986 does, then parsed like any other text. */
static HRESULT combine(URI *base, const WCHAR *relative, SIZE_T length, void **out)
{
    const WCHAR *p = relative;
    while (p < relative + length && ((*p >= L'a' && *p <= L'z') || (*p >= L'A' && *p <= L'Z') ||
                                     (*p >= L'0' && *p <= L'9') || *p == L'+' || *p == L'-' || *p == L'.'))
        p++;
    if (p > relative && p < relative + length && *p == L':' &&
        ((*relative >= L'a' && *relative <= L'z') || (*relative >= L'A' && *relative <= L'Z')))
        return uri_create(relative, length, out);
    BUILDER b = {};
    put_text(&b, base->Scheme);
    put_char(&b, L':');
    if (length >= 2 && relative[0] == L'/' && relative[1] == L'/') {
        put_chars(&b, relative, length);
    } else {
        if (base->HasAuthority) {
            put_text(&b, L"//");
            if (base->HasUser) {
                put_text(&b, base->User);
                if (base->HasPassword) {
                    put_char(&b, L':');
                    put_text(&b, base->Password);
                }
                put_char(&b, L'@');
            }
            put_text(&b, base->Host);
            if (base->HasPort) {
                WCHAR port[16];
                _snwprintf(port, RTL_NUMBER_OF(port), L":%d", base->Port);
                put_text(&b, port);
            }
        }
        if (!length) {
            put_text(&b, base->Path);
            put_text(&b, base->Query);
        } else if (relative[0] == L'/') {
            put_chars(&b, relative, length);
        } else if (relative[0] == L'?') {
            put_text(&b, base->Path);
            put_chars(&b, relative, length);
        } else if (relative[0] == L'#') {
            put_text(&b, base->Path);
            put_text(&b, base->Query);
            put_chars(&b, relative, length);
        } else {
            const WCHAR *slash = wcsrchr(base->Path, L'/');
            if (slash)
                put_chars(&b, base->Path, (SIZE_T)(slash - base->Path) + 1);
            else if (base->HasAuthority)
                put_char(&b, L'/');
            put_chars(&b, relative, length);
        }
    }
    WCHAR *text = finish(&b);
    if (!text)
        return E_OUTOFMEMORY;
    HRESULT hr = uri_create(text, wcslen(text), out);
    HeapFree(GetProcessHeap(), 0, text);
    return hr;
}

static HRESULT STDMETHODCALLTYPE combine_uri(void *This, HSTRING relative, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    UINT32 length;
    const WCHAR *text = WindowsGetStringRawBuffer(relative, &length);
    if (!length)
        return E_POINTER;
    return combine(uri_of(This), text, length, out);
}

static HRESULT STDMETHODCALLTYPE to_string(void *This, HSTRING *out)
{
    return give(uri_of(This)->Absolute, out);
}

static const void *const g_uri_vtbl[] = {
    WRT_SLOTS_INSPECTABLE, get_absolute, get_display, get_domain,     get_extension, get_fragment, get_host,
    get_password,          get_path,     get_query,   get_query_parsed, get_raw,     get_scheme,   get_user,
    get_port,              get_suspicious, equals,    combine_uri};
static const void *const g_canonical_vtbl[] = {WRT_SLOTS_INSPECTABLE, get_absolute, get_display};
static const void *const g_stringable_vtbl[] = {WRT_SLOTS_INSPECTABLE, to_string};

static void uri_destroy(WRT_OBJECT *object)
{
    URI *u = (URI *)object;
    uri_free_parts(u);
    HeapFree(GetProcessHeap(), 0, u);
}

static const WRT_CLASS g_uri = {g_uri_class,
                                4,
                                {&IID_IUriRuntimeClass, &IID_IUriRuntimeClassWithAbsoluteCanonicalUri,
                                 &IID_IWrtStringable, &IID_IWeakReferenceSource},
                                1u << 3,
                                uri_destroy};

static HRESULT uri_create(const WCHAR *text, SIZE_T length, void **out)
{
    *out = nullptr;
    URI *u = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*u));
    if (!u)
        return E_OUTOFMEMORY;
    const void *vtables[] = {g_uri_vtbl, g_canonical_vtbl, g_stringable_vtbl, &WrtWeakSourceVtbl};
    WrtAgileInit(&u->Object, &g_uri, vtables);
    HRESULT hr = parse(u, text, length);
    if (FAILED(hr)) {
        WrtAgileRelease((WRT_IFACE *)WrtAgileIface(&u->Object));
        return hr;
    }
    *out = WrtAgileIface(&u->Object);
    return S_OK;
}

/* ------------------------------------------------------------------ the factory */

static HRESULT STDMETHODCALLTYPE factory_activate(void *This, IInspectable **out)
{
    if (out)
        *out = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE factory_create(void *This, HSTRING text, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    UINT32 length;
    const WCHAR *raw = WindowsGetStringRawBuffer(text, &length);
    return uri_create(raw, length, out);
}

static HRESULT STDMETHODCALLTYPE factory_create_relative(void *This, HSTRING base, HSTRING relative, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    void *first;
    HRESULT hr = factory_create(This, base, &first);
    if (FAILED(hr))
        return hr;
    UINT32 length;
    const WCHAR *text = WindowsGetStringRawBuffer(relative, &length);
    hr = combine(uri_of(first), text, length, out);
    WrtAgileRelease(first);
    return hr;
}

static HRESULT STDMETHODCALLTYPE unescape_component(
  void *This,
  HSTRING text,
  HSTRING *out
) {
  (void)This;
  if (!out) {
    return E_POINTER;
  }

  *out = nullptr;
  UINT32 length;
  const WCHAR *in = WindowsGetStringRawBuffer(text, &length);

  BYTE stack_bytes[256];
  WCHAR stack_res[256];
  BYTE *bytes = stack_bytes;
  WCHAR *result = stack_res;

  if (length >= RTL_NUMBER_OF(stack_bytes)) {
    bytes = HeapAlloc(GetProcessHeap(), 0, length + 1);
    result = HeapAlloc(GetProcessHeap(), 0, (length + 1) * sizeof(WCHAR));
    if (!bytes || !result) {
      HeapFree(GetProcessHeap(), 0, bytes);
      HeapFree(GetProcessHeap(), 0, result);
      return E_OUTOFMEMORY;
    }
  }

  UINT32 n = 0;
  for (UINT32 i = 0; i < length;) {
    UINT32 count = 0;
    UINT32 j = i;
    while (j + 2 < length && in[j] == L'%' &&
           hex_value(in[j + 1]) >= 0 && hex_value(in[j + 2]) >= 0) {
      bytes[count++] = (BYTE)(hex_value(in[j + 1]) << 4 | hex_value(in[j + 2]));
      j += 3;
    }
    int wide = count ? MultiByteToWideChar(
                         CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)bytes,
                         (int)count, result + n, (int)(length + 1 - n)
                       )
                     : 0;
    if (wide > 0) {
      n += (UINT32)wide;
      i = j;
    }
    else {
      result[n++] = in[i++];
    }
  }

  HRESULT hr = WindowsCreateString(result, n, out);
  if (bytes != stack_bytes) {
    HeapFree(GetProcessHeap(), 0, bytes);
    HeapFree(GetProcessHeap(), 0, result);
  }
  return hr;
}

/* everything but the unreserved characters of RFC 3986, as utf-8 escapes. */
static HRESULT STDMETHODCALLTYPE escape_component(void *This, HSTRING text, HSTRING *out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    UINT32 length;
    const WCHAR *in = WindowsGetStringRawBuffer(text, &length);
    BUILDER b = {};
    for (UINT32 i = 0; i < length;) {
        WCHAR c = in[i];
        if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'-' ||
            c == L'_' || c == L'.' || c == L'~')
            put_char(&b, in[i++]);
        else
            i += (UINT32)put_escaped_char(&b, in + i, length - i);
    }
    WCHAR *result = finish(&b);
    if (!result)
        return E_OUTOFMEMORY;
    HRESULT hr = WindowsCreateString(result, (UINT32)wcslen(result), out);
    HeapFree(GetProcessHeap(), 0, result);
    return hr;
}

static const void *const g_factory_vtbl[] = {WRT_SLOTS_INSPECTABLE, factory_activate};
static const void *const g_factory_create_vtbl[] = {WRT_SLOTS_INSPECTABLE, factory_create, factory_create_relative};
static const void *const g_escape_vtbl[] = {WRT_SLOTS_INSPECTABLE, unescape_component, escape_component};

static void factory_destroy(WRT_OBJECT *object)
{
    HeapFree(GetProcessHeap(), 0, object);
}

static const WRT_CLASS g_factory = {nullptr,
                                    3,
                                    {&IID_IActivationFactory, &IID_IUriRuntimeClassFactory, &IID_IUriEscapeStatics},
                                    0,
                                    factory_destroy};

HRESULT IeUriFactory(IActivationFactory **out)
{
  WRT_AGILE *f = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*f));
  if (!f) {
    return E_OUTOFMEMORY;
  }

  const void *vtables[] = {
    g_factory_vtbl, g_factory_create_vtbl, g_escape_vtbl
  };
  WrtAgileInit(f, &g_factory, vtables);
  *out = (IActivationFactory *)WrtAgileIface(f);
  return S_OK;
}

typedef BSTR(WINAPI *PFN_SYS_ALLOC_STRING_LEN)(const WCHAR *, UINT);
typedef void(WINAPI *PFN_SYS_FREE_STRING)(BSTR);

static HMODULE volatile g_oleaut32;
static PFN_SYS_ALLOC_STRING_LEN volatile g_sys_alloc_len;
static PFN_SYS_FREE_STRING volatile g_sys_free;

static void init_bstr_procs(void)
{
  if (g_sys_alloc_len) {
    return;
  }

  HMODULE mod = g_oleaut32;
  if (!mod) {
    mod = LoadLibraryW(L"oleaut32.dll");
    if (mod) {
      InterlockedCompareExchangePointer(
        (void *volatile *)&g_oleaut32, mod, nullptr
      );
    }
  }

  if (mod) {
    PFN_SYS_ALLOC_STRING_LEN alloc_fn =
      (PFN_SYS_ALLOC_STRING_LEN)GetProcAddress(mod, "SysAllocStringLen");
    PFN_SYS_FREE_STRING free_fn =
      (PFN_SYS_FREE_STRING)GetProcAddress(mod, "SysFreeString");
    if (free_fn) {
      InterlockedCompareExchangePointer(
        (void *volatile *)&g_sys_free, (void *)free_fn, nullptr
      );
    }
    if (alloc_fn) {
      InterlockedCompareExchangePointer(
        (void *volatile *)&g_sys_alloc_len, (void *)alloc_fn, nullptr
      );
    }
  }
}

BSTR IeBstrAllocLen(const WCHAR *text, UINT len)
{
  init_bstr_procs();
  if (g_sys_alloc_len) {
    return g_sys_alloc_len(text, len);
  }

  SIZE_T bytes = (SIZE_T)len * sizeof(WCHAR);
  BYTE *raw = CoTaskMemAlloc(sizeof(UINT32) + bytes + sizeof(WCHAR));
  if (!raw) {
    return nullptr;
  }

  *(UINT32 *)raw = (UINT32)bytes;
  WCHAR *str = (WCHAR *)(raw + sizeof(UINT32));
  if (text && len) {
    memcpy(str, text, bytes);
  }
  str[len] = 0;
  return str;
}

void IeBstrFree(BSTR bstr)
{
  if (!bstr) {
    return;
  }

  init_bstr_procs();
  if (g_sys_free) {
    g_sys_free(bstr);
    return;
  }

  CoTaskMemFree((BYTE *)bstr - sizeof(UINT32));
}

static const BYTE g_hash_table[256] = {
  0x01, 0x0E, 0x6E, 0x19, 0x61, 0xAE, 0x84, 0x77, 0x8A, 0xAA, 0x7D, 0x76,
  0x1B, 0xE9, 0x8C, 0x33, 0x57, 0xC5, 0xB1, 0x6B, 0xEA, 0xA9, 0x38, 0x44,
  0x1E, 0x07, 0xAD, 0x49, 0xBC, 0x28, 0x24, 0x41, 0x31, 0xD5, 0x68, 0xBE,
  0x39, 0xD3, 0x94, 0xDF, 0x30, 0x73, 0x0F, 0x02, 0x43, 0xBA, 0xD2, 0x1C,
  0x0C, 0xB5, 0x67, 0x46, 0x16, 0x3A, 0x4B, 0x4E, 0xB7, 0xA7, 0xEE, 0x9D,
  0x7C, 0x93, 0xAC, 0x90, 0xB0, 0xA1, 0x8D, 0x56, 0x3C, 0x42, 0x80, 0x53,
  0x9C, 0xF1, 0x4F, 0x2E, 0xA8, 0xC6, 0x29, 0xFE, 0xB2, 0x55, 0xFD, 0xED,
  0xFA, 0x9A, 0x85, 0x58, 0x23, 0xCE, 0x5F, 0x74, 0xFC, 0xC0, 0x36, 0xDD,
  0x66, 0xDA, 0xFF, 0xF0, 0x52, 0x6A, 0x9E, 0xC9, 0x3D, 0x03, 0x59, 0x09,
  0x2A, 0x9B, 0x9F, 0x5D, 0xA6, 0x50, 0x32, 0x22, 0xAF, 0xC3, 0x64, 0x63,
  0x1A, 0x96, 0x10, 0x91, 0x04, 0x21, 0x08, 0xBD, 0x79, 0x40, 0x4D, 0x48,
  0xD0, 0xF5, 0x82, 0x7A, 0x8F, 0x37, 0x69, 0x86, 0x1D, 0xA4, 0xB9, 0xC2,
  0xC1, 0xEF, 0x65, 0xF2, 0x05, 0xAB, 0x7E, 0x0B, 0x4A, 0x3B, 0x89, 0xE4,
  0x6C, 0xBF, 0xE8, 0x8B, 0x06, 0x18, 0x51, 0x14, 0x7F, 0x11, 0x5B, 0x5C,
  0xFB, 0x97, 0xE1, 0xCF, 0x15, 0x62, 0x71, 0x70, 0x54, 0xE2, 0x12, 0xD6,
  0xC7, 0xBB, 0x0D, 0x20, 0x5E, 0xDC, 0xE0, 0xD4, 0xF7, 0xCC, 0xC4, 0x2B,
  0xF9, 0xEC, 0x2D, 0xF4, 0x6F, 0xB6, 0x99, 0x88, 0x81, 0x5A, 0xD9, 0xCA,
  0x13, 0xA5, 0xE7, 0x47, 0xE6, 0x8E, 0x60, 0xE3, 0x3E, 0xB3, 0xF6, 0x72,
  0xA2, 0x35, 0xA0, 0xD7, 0xCD, 0xB4, 0x2F, 0x6D, 0x2C, 0x26, 0x1F, 0x95,
  0x87, 0x00, 0xD8, 0x34, 0x3F, 0x17, 0x25, 0x45, 0x27, 0x75, 0x92, 0xB8,
  0xA3, 0xC8, 0xDE, 0xEB, 0xF8, 0xF3, 0xDB, 0x0A, 0x98, 0x83, 0x7B, 0xE5,
  0xCB, 0x4C, 0x78, 0xD1,
};

DWORD WINAPI CreateStringHashN(const BYTE *data, DWORD len)
{
  if (!data || !len) {
    return 0;
  }

  BYTE b0 = data[0];
  BYTE h0 = g_hash_table[b0];
  BYTE h1 = len > 1 ? g_hash_table[(BYTE)(b0 + 1)] : 0;
  BYTE h2 = len > 2 ? g_hash_table[(BYTE)(b0 + 2)] : 0;
  BYTE h3 = len > 3 ? g_hash_table[(BYTE)(b0 + 3)] : 0;

  for (DWORD i = 1; i < len; i++) {
    BYTE b = data[i];
    h0 = g_hash_table[h0 ^ b];
    h1 = g_hash_table[h1 ^ b];
    h2 = g_hash_table[h2 ^ b];
    h3 = g_hash_table[h3 ^ b];
  }

  return (DWORD)h0 | ((DWORD)h1 << 8) | ((DWORD)h2 << 16) | ((DWORD)h3 << 24);
}

static const LPCWSTR g_uri_prop_names[19] = {
  L"Uri_PROPERTY_ABSOLUTE_URI",
  L"Uri_PROPERTY_AUTHORITY",
  L"Uri_PROPERTY_DISPLAY_URI",
  L"Uri_PROPERTY_DOMAIN",
  L"Uri_PROPERTY_EXTENSION",
  L"Uri_PROPERTY_FRAGMENT",
  L"Uri_PROPERTY_HOST",
  L"Uri_PROPERTY_PASSWORD",
  L"Uri_PROPERTY_PATH",
  L"Uri_PROPERTY_PATH_AND_QUERY",
  L"Uri_PROPERTY_QUERY",
  L"Uri_PROPERTY_RAW_URI",
  L"Uri_PROPERTY_SCHEME_NAME",
  L"Uri_PROPERTY_USER_INFO",
  L"Uri_PROPERTY_USER_NAME",
  L"Uri_PROPERTY_HOST_TYPE",
  L"Uri_PROPERTY_PORT",
  L"Uri_PROPERTY_SCHEME",
  L"Uri_PROPERTY_ZONE",
};

LPCWSTR WINAPI GetPropertyName(IE_URI_PROPERTY prop)
{
  if ((DWORD)prop > IE_URI_PROP_DWORD_LAST) {
    return nullptr;
  }
  return g_uri_prop_names[prop];
}

BOOL WINAPI GetPropertyFromName(LPCWSTR name, IE_URI_PROPERTY *prop)
{
  if (!prop) {
    return FALSE;
  }

  *prop = IE_URI_PROP_ABSOLUTE_URI;
  if (!name) {
    return FALSE;
  }

  for (DWORD i = 0; i < RTL_NUMBER_OF(g_uri_prop_names); i++) {
    if (!wcscmp(name, g_uri_prop_names[i])) {
      *prop = (IE_URI_PROPERTY)i;
      return TRUE;
    }
  }

  return FALSE;
}

BOOL WINAPI IsDWORDProperty(IE_URI_PROPERTY prop)
{
  return (DWORD)prop >= IE_URI_PROP_DWORD_START &&
         (DWORD)prop <= IE_URI_PROP_DWORD_LAST;
}

BOOL WINAPI IsStringProperty(IE_URI_PROPERTY prop)
{
  return (DWORD)prop <= IE_URI_PROP_STRING_LAST;
}

BOOL WINAPI GetPortFromUrlScheme(DWORD scheme, DWORD *port)
{
  if (!port) {
    return FALSE;
  }

  *port = 0;
  static const struct {
    BOOL HasPort;
    DWORD Port;
  } table[24] = {
    {FALSE, 0},
    {TRUE, 21},
    {TRUE, 80},
    {TRUE, 70},
    {FALSE, 0},
    {FALSE, 0},
    {TRUE, 119},
    {TRUE, 23},
    {TRUE, 210},
    {FALSE, 0},
    {FALSE, 0},
    {TRUE, 443},
    {FALSE, 0},
    {FALSE, 0},
    {FALSE, 0},
    {FALSE, 0},
    {FALSE, 0},
    {FALSE, 0},
    {FALSE, 0},
    {FALSE, 0},
    {FALSE, 0},
    {FALSE, 0},
    {FALSE, 0},
    {FALSE, 0},
  };

  if (scheme >= RTL_NUMBER_OF(table) || !table[scheme].HasPort) {
    return FALSE;
  }

  *port = table[scheme].Port;
  return TRUE;
}

static BOOL is_ipv6_chars(const WCHAR *s, DWORD len)
{
  if (len < 2) {
    return FALSE;
  }

  DWORD colons = 0;
  for (DWORD i = 0; i < len; i++) {
    WCHAR c = s[i];
    if (c == L':') {
      colons++;
    }
    else if (hex_value(c) < 0 && c != L'.') {
      return FALSE;
    }
  }

  return colons >= 2;
}

BOOL WINAPI IsDriveAndNotIPv6(LPCWSTR str)
{
  if (!str || !*str) {
    return FALSE;
  }

  DWORD len = 0;
  while (str[len] && str[len] != L'/' && str[len] != L'\\' &&
         str[len] != L'%') {
    len++;
  }

  if (len && is_ipv6_chars(str, len)) {
    return FALSE;
  }

  WCHAR c0 = str[0];
  BOOL is_letter = (c0 >= L'a' && c0 <= L'z') || (c0 >= L'A' && c0 <= L'Z');
  if (!is_letter) {
    return FALSE;
  }

  if (str[1] != L':' && str[1] != L'|') {
    return FALSE;
  }

  return str[2] == 0 || str[2] == L'\\' || str[2] == L'/';
}

HRESULT WINAPI IUriBuilderInternalCreateDomain(
  DWORD scheme,
  LPCWSTR host,
  DWORD host_len,
  DWORD host_type,
  DWORD flags,
  LPCWSTR *out_domain,
  DWORD *out_len
) {
  (void)scheme;
  (void)flags;

  if (!out_domain || !out_len) {
    return E_POINTER;
  }

  *out_domain = nullptr;
  *out_len = 0;

  if (!host || !host_len) {
    return S_FALSE;
  }

  if (host_type == IE_URI_HOST_IPV4 || host_type == IE_URI_HOST_IPV6) {
    return S_FALSE;
  }

  return IeFindDomainInHost(host, host_len, out_domain, out_len);
}

HRESULT WINAPI IntlPercentEncodeNormalize(
  LPCWSTR input,
  DWORD len,
  BSTR *out,
  DWORD flags
) {
  (void)flags;
  if (!out) {
    return E_INVALIDARG;
  }

  *out = nullptr;
  if (!input) {
    return E_POINTER;
  }

  static const WCHAR hex[] = L"0123456789ABCDEF";
  WCHAR stack_buf[512];
  BUILDER b = {0};
  WCHAR *dst = stack_buf;
  SIZE_T dst_len = 0;
  BOOL use_builder = FALSE;

  for (DWORD i = 0; i < len;) {
    WCHAR c = input[i];
    if (c == L'%' && i + 2 < len &&
        hex_value(input[i + 1]) >= 0 && hex_value(input[i + 2]) >= 0) {
      BYTE val = (BYTE)(hex_value(input[i + 1]) << 4 | hex_value(input[i + 2]));
      if (unreserved((WCHAR)val)) {
        if (!use_builder && dst_len + 1 < RTL_NUMBER_OF(stack_buf)) {
          dst[dst_len++] = (WCHAR)val;
        }
        else {
          if (!use_builder) {
            put_chars(&b, dst, dst_len);
            use_builder = TRUE;
          }
          put_char(&b, (WCHAR)val);
        }
      }
      else {
        WCHAR esc[3] = {L'%', hex[val >> 4], hex[val & 15]};
        if (!use_builder && dst_len + 3 < RTL_NUMBER_OF(stack_buf)) {
          memcpy(dst + dst_len, esc, sizeof(esc));
          dst_len += 3;
        }
        else {
          if (!use_builder) {
            put_chars(&b, dst, dst_len);
            use_builder = TRUE;
          }
          put_chars(&b, esc, 3);
        }
      }
      i += 3;
    }
    else if (c <= 0x20 || c == 0x7F) {
      if (!use_builder) {
        put_chars(&b, dst, dst_len);
        use_builder = TRUE;
      }
      i += (DWORD)put_escaped_char(&b, input + i, len - i);
    }
    else {
      if (!use_builder && dst_len + 1 < RTL_NUMBER_OF(stack_buf)) {
        dst[dst_len++] = c;
      }
      else {
        if (!use_builder) {
          put_chars(&b, dst, dst_len);
          use_builder = TRUE;
        }
        put_char(&b, c);
      }
      i++;
    }
  }

  if (!use_builder) {
    *out = IeBstrAllocLen(dst, (UINT)dst_len);
    return *out ? S_OK : E_OUTOFMEMORY;
  }

  WCHAR *res = finish(&b);
  if (!res) {
    return E_OUTOFMEMORY;
  }

  *out = IeBstrAllocLen(res, (UINT)wcslen(res));
  HeapFree(GetProcessHeap(), 0, res);
  return *out ? S_OK : E_OUTOFMEMORY;
}

typedef struct IE_SCHEME_DEF {
  LPCWSTR Name;
  DWORD Scheme;
  DWORD DefaultPort;
  BOOL Hierarchical;
  BOOL BackslashSlash;
} IE_SCHEME_DEF;

static const IE_SCHEME_DEF g_schemes[] = {
  {L"ftp", IE_SCHEME_FTP, 21, TRUE, TRUE},
  {L"http", IE_SCHEME_HTTP, 80, TRUE, TRUE},
  {L"gopher", IE_SCHEME_GOPHER, 70, TRUE, FALSE},
  {L"mailto", IE_SCHEME_MAILTO, 0, FALSE, FALSE},
  {L"news", IE_SCHEME_NEWS, 0, TRUE, FALSE},
  {L"nntp", IE_SCHEME_NNTP, 119, TRUE, FALSE},
  {L"telnet", IE_SCHEME_TELNET, 23, TRUE, FALSE},
  {L"wais", IE_SCHEME_WAIS, 210, TRUE, FALSE},
  {L"file", IE_SCHEME_FILE, 0, TRUE, TRUE},
  {L"mk", IE_SCHEME_MK, 0, FALSE, FALSE},
  {L"https", IE_SCHEME_HTTPS, 443, TRUE, TRUE},
  {L"shell", IE_SCHEME_SHELL, 0, FALSE, FALSE},
  {L"snews", IE_SCHEME_SNEWS, 0, TRUE, FALSE},
  {L"local", IE_SCHEME_LOCAL, 0, TRUE, FALSE},
  {L"javascript", IE_SCHEME_JAVASCRIPT, 0, FALSE, FALSE},
  {L"vbscript", IE_SCHEME_VBSCRIPT, 0, FALSE, FALSE},
  {L"about", IE_SCHEME_ABOUT, 0, FALSE, FALSE},
  {L"res", IE_SCHEME_RES, 0, TRUE, FALSE},
  {L"ms-shell-rooted", IE_SCHEME_MSSHELLROOTED, 0, TRUE, FALSE},
  {L"ms-shell-idlist", IE_SCHEME_MSSHELLIDLIST, 0, TRUE, FALSE},
  {L"hcp", IE_SCHEME_MSHELP, 0, TRUE, FALSE},
  {L"*", IE_SCHEME_WILDCARD, 0, FALSE, FALSE},
};

static const IE_SCHEME_DEF *lookup_scheme(LPCWSTR name)
{
  if (!name || !*name) {
    return nullptr;
  }

  for (DWORD i = 0; i < RTL_NUMBER_OF(g_schemes); i++) {
    if (!wcscmp(name, g_schemes[i].Name)) {
      return &g_schemes[i];
    }
  }

  return nullptr;
}

static DWORD detect_host_type(LPCWSTR host)
{
  if (!host || !*host) {
    return IE_URI_HOST_UNKNOWN;
  }

  if (host[0] == L'[') {
    return IE_URI_HOST_IPV6;
  }

  BOOL has_non_ascii = FALSE;
  BOOL is_ipv4 = TRUE;
  DWORD dots = 0;
  DWORD part = 0;
  DWORD digits = 0;

  for (const WCHAR *p = host; *p; p++) {
    WCHAR c = *p;
    if (c > 0x7F) {
      has_non_ascii = TRUE;
      is_ipv4 = FALSE;
    }
    else if (c == L'.') {
      if (!digits || part > 255) {
        is_ipv4 = FALSE;
      }
      dots++;
      part = 0;
      digits = 0;
    }
    else if (c >= L'0' && c <= L'9') {
      part = part * 10 + (DWORD)(c - L'0');
      digits++;
      if (digits > 3) {
        is_ipv4 = FALSE;
      }
    }
    else {
      is_ipv4 = FALSE;
    }
  }

  if (is_ipv4 && dots == 3 && digits > 0 && part <= 255) {
    return IE_URI_HOST_IPV4;
  }

  return has_non_ascii ? IE_URI_HOST_IDN : IE_URI_HOST_DNS;
}

typedef struct COM_URI {
  IE_IURI Interface;
  LONG volatile Refs;
  DWORD Flags;
  DWORD Scheme;
  DWORD HostType;
  DWORD Port;
  DWORD Zone;
  DWORD Hash;
  BOOL HasAuthority;
  BOOL HasUser;
  BOOL HasPassword;
  BOOL HasPort;
  BOOL PortExplicit;
  BOOL IsRelative;
  BOOL IsHierarchical;
  WCHAR *Props[15];
} COM_URI;

static COM_URI *com_uri_of(IE_IURI *iface)
{
  return (COM_URI *)iface;
}

static void com_uri_free(COM_URI *u)
{
  for (DWORD i = 0; i < 15; i++) {
    HeapFree(GetProcessHeap(), 0, u->Props[i]);
  }
  HeapFree(GetProcessHeap(), 0, u);
}

static BOOL com_uri_has_string(COM_URI *u, IE_URI_PROPERTY prop)
{
  if ((DWORD)prop > IE_URI_PROP_STRING_LAST) {
    return FALSE;
  }

  if (!u->Props[prop]) {
    return FALSE;
  }

  if (prop == IE_URI_PROP_ABSOLUTE_URI || prop == IE_URI_PROP_DISPLAY_URI) {
    return !u->IsRelative && u->Props[prop][0] != 0;
  }

  if (prop == IE_URI_PROP_PATH || prop == IE_URI_PROP_PATH_AND_QUERY ||
      prop == IE_URI_PROP_RAW_URI) {
    return TRUE;
  }

  return u->Props[prop][0] != 0;
}

static HRESULT STDMETHODCALLTYPE com_uri_qi(
  IE_IURI *iface,
  REFIID riid,
  void **out
) {
  if (!out) {
    return E_POINTER;
  }

  if (!riid) {
    *out = nullptr;
    return E_INVALIDARG;
  }

  if (!memcmp(riid, &IID_IUnknown, sizeof(GUID)) ||
      !memcmp(riid, &IID_IUri, sizeof(GUID)) ||
      !memcmp(riid, &IID_IUriPriv, sizeof(GUID)) ||
      !memcmp(riid, &IID_IUriPriv2, sizeof(GUID))) {
    *out = iface;
    iface->lpVtbl->AddRef(iface);
    return S_OK;
  }

  *out = nullptr;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE com_uri_addref(IE_IURI *iface)
{
  return (ULONG)InterlockedIncrement(&com_uri_of(iface)->Refs);
}

static ULONG STDMETHODCALLTYPE com_uri_release(IE_IURI *iface)
{
  COM_URI *u = com_uri_of(iface);
  LONG refs = InterlockedDecrement(&u->Refs);
  if (!refs) {
    com_uri_free(u);
  }
  return (ULONG)refs;
}

static BOOL com_uri_valid_flags(IE_URI_PROPERTY prop, DWORD flags)
{
  DWORD allowed = 0;
  if (prop == IE_URI_PROP_DISPLAY_URI) {
    allowed = IE_URI_DISPLAY_NO_FRAGMENT | IE_URI_PUNYCODE_IDN_HOST |
              IE_URI_DISPLAY_IDN_HOST | IE_URI_DISPLAY_NO_PUNYCODE;
  }
  else if (prop == IE_URI_PROP_ABSOLUTE_URI || prop == IE_URI_PROP_DOMAIN ||
           prop == IE_URI_PROP_HOST) {
    allowed = IE_URI_PUNYCODE_IDN_HOST | IE_URI_DISPLAY_IDN_HOST;
  }
  return !(flags & ~allowed);
}

static HRESULT STDMETHODCALLTYPE com_uri_get_bstr(
  IE_IURI *iface,
  IE_URI_PROPERTY prop,
  BSTR *value,
  DWORD flags
) {
  if (!value) {
    return E_POINTER;
  }

  *value = nullptr;
  if ((DWORD)prop > IE_URI_PROP_STRING_LAST ||
      !com_uri_valid_flags(prop, flags)) {
    return E_INVALIDARG;
  }

  COM_URI *u = com_uri_of(iface);
  if (!com_uri_has_string(u, prop)) {
    *value = IeBstrAllocLen(L"", 0);
    return *value ? S_FALSE : E_OUTOFMEMORY;
  }

  LPCWSTR src = u->Props[prop];
  DWORD len = (DWORD)wcslen(src);
  if (prop == IE_URI_PROP_DISPLAY_URI && (flags & IE_URI_DISPLAY_NO_FRAGMENT)) {
    LPCWSTR hash = wcschr(src, L'#');
    if (hash) {
      len = (DWORD)(hash - src);
    }
  }

  *value = IeBstrAllocLen(src, (UINT)len);
  return *value ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE com_uri_get_length(
  IE_IURI *iface,
  IE_URI_PROPERTY prop,
  DWORD *length,
  DWORD flags
) {
  if (!length) {
    return E_POINTER;
  }

  *length = 0;
  if ((DWORD)prop > IE_URI_PROP_STRING_LAST ||
      !com_uri_valid_flags(prop, flags)) {
    return E_INVALIDARG;
  }

  COM_URI *u = com_uri_of(iface);
  if (!com_uri_has_string(u, prop)) {
    return S_FALSE;
  }

  LPCWSTR src = u->Props[prop];
  DWORD len = (DWORD)wcslen(src);
  if (prop == IE_URI_PROP_DISPLAY_URI && (flags & IE_URI_DISPLAY_NO_FRAGMENT)) {
    LPCWSTR hash = wcschr(src, L'#');
    if (hash) {
      len = (DWORD)(hash - src);
    }
  }

  *length = len;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE com_uri_get_dword(
  IE_IURI *iface,
  IE_URI_PROPERTY prop,
  DWORD *value,
  DWORD flags
) {
  if (!value) {
    return E_POINTER;
  }

  *value = 0;
  if (!IsDWORDProperty(prop) || flags) {
    return E_INVALIDARG;
  }

  COM_URI *u = com_uri_of(iface);
  switch (prop) {
  case IE_URI_PROP_HOST_TYPE:
    *value = u->HostType;
    return S_OK;
  case IE_URI_PROP_PORT:
    if (!u->HasPort) {
      return S_FALSE;
    }
    *value = u->Port;
    return S_OK;
  case IE_URI_PROP_SCHEME:
    *value = u->Scheme;
    return S_OK;
  case IE_URI_PROP_ZONE:
    *value = u->Zone;
    return S_OK;
  default:
    return E_INVALIDARG;
  }
}

static HRESULT STDMETHODCALLTYPE com_uri_has_prop(
  IE_IURI *iface,
  IE_URI_PROPERTY prop,
  BOOL *has
) {
  if (!has) {
    return E_POINTER;
  }

  COM_URI *u = com_uri_of(iface);
  if ((DWORD)prop <= IE_URI_PROP_STRING_LAST) {
    *has = com_uri_has_string(u, prop);
  }
  else if (prop == IE_URI_PROP_PORT) {
    *has = u->HasPort;
  }
  else if ((DWORD)prop <= IE_URI_PROP_DWORD_LAST) {
    *has = TRUE;
  }
  else {
    *has = FALSE;
  }

  return S_OK;
}

#define COM_URI_BSTR_GET(fn, p)                                              \
  static HRESULT STDMETHODCALLTYPE com_uri_##fn(IE_IURI *i, BSTR *v)         \
  {                                                                          \
    return com_uri_get_bstr(i, p, v, 0);                                     \
  }

COM_URI_BSTR_GET(abs, IE_URI_PROP_ABSOLUTE_URI)
COM_URI_BSTR_GET(auth, IE_URI_PROP_AUTHORITY)
COM_URI_BSTR_GET(disp, IE_URI_PROP_DISPLAY_URI)
COM_URI_BSTR_GET(dom, IE_URI_PROP_DOMAIN)
COM_URI_BSTR_GET(ext, IE_URI_PROP_EXTENSION)
COM_URI_BSTR_GET(frag, IE_URI_PROP_FRAGMENT)
COM_URI_BSTR_GET(host, IE_URI_PROP_HOST)
COM_URI_BSTR_GET(pass, IE_URI_PROP_PASSWORD)
COM_URI_BSTR_GET(path, IE_URI_PROP_PATH)
COM_URI_BSTR_GET(pq, IE_URI_PROP_PATH_AND_QUERY)
COM_URI_BSTR_GET(query, IE_URI_PROP_QUERY)
COM_URI_BSTR_GET(raw, IE_URI_PROP_RAW_URI)
COM_URI_BSTR_GET(scheme_name, IE_URI_PROP_SCHEME_NAME)
COM_URI_BSTR_GET(userinfo, IE_URI_PROP_USER_INFO)
COM_URI_BSTR_GET(username, IE_URI_PROP_USER_NAME)

static HRESULT STDMETHODCALLTYPE com_uri_host_type(IE_IURI *i, DWORD *v)
{
  return com_uri_get_dword(i, IE_URI_PROP_HOST_TYPE, v, 0);
}

static HRESULT STDMETHODCALLTYPE com_uri_port(IE_IURI *i, DWORD *v)
{
  return com_uri_get_dword(i, IE_URI_PROP_PORT, v, 0);
}

static HRESULT STDMETHODCALLTYPE com_uri_scheme(IE_IURI *i, DWORD *v)
{
  return com_uri_get_dword(i, IE_URI_PROP_SCHEME, v, 0);
}

static HRESULT STDMETHODCALLTYPE com_uri_zone(IE_IURI *i, DWORD *v)
{
  return com_uri_get_dword(i, IE_URI_PROP_ZONE, v, 0);
}

static HRESULT STDMETHODCALLTYPE com_uri_props(IE_IURI *iface, DWORD *flags)
{
  if (!flags) {
    return E_INVALIDARG;
  }

  DWORD mask = 0;
  for (DWORD p = 0; p <= IE_URI_PROP_DWORD_LAST; p++) {
    BOOL has = FALSE;
    com_uri_has_prop(iface, (IE_URI_PROPERTY)p, &has);
    if (has) {
      mask |= 1u << p;
    }
  }
  *flags = mask;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE com_uri_is_equal(
  IE_IURI *iface,
  IE_IURI *other,
  BOOL *equal
) {
  if (!equal || !other) {
    return E_POINTER;
  }

  *equal = FALSE;
  if (iface == other) {
    *equal = TRUE;
    return S_OK;
  }

  BSTR a = nullptr;
  BSTR b = nullptr;
  HRESULT hr = com_uri_get_bstr(iface, IE_URI_PROP_ABSOLUTE_URI, &a, 0);
  if (SUCCEEDED(hr)) {
    hr = other->lpVtbl->GetPropertyBSTR(
      other, IE_URI_PROP_ABSOLUTE_URI, &b, 0
    );
  }
  if (SUCCEEDED(hr)) {
    *equal = a && b && !wcscmp(a, b);
    hr = S_OK;
  }
  IeBstrFree(a);
  IeBstrFree(b);
  return hr;
}

static HRESULT STDMETHODCALLTYPE com_uri_get_raw_prop(
  IE_IURI *iface,
  IE_URI_PROPERTY prop,
  LPCWSTR *val,
  DWORD *len
) {
  if (!val || !len) {
    return E_INVALIDARG;
  }

  *val = nullptr;
  *len = 0;
  if ((DWORD)prop > IE_URI_PROP_STRING_LAST) {
    return E_INVALIDARG;
  }

  COM_URI *u = com_uri_of(iface);
  if (!com_uri_has_string(u, prop)) {
    return S_FALSE;
  }

  *val = u->Props[prop];
  *len = (DWORD)wcslen(*val);
  return S_OK;
}

#define COM_URI_RAW_GET(fn, p)                                               \
  static HRESULT STDMETHODCALLTYPE com_uri_raw_##fn(                         \
    IE_IURI *i, LPCWSTR *v, DWORD *l                                         \
  ) {                                                                        \
    return com_uri_get_raw_prop(i, p, v, l);                                 \
  }

COM_URI_RAW_GET(abs, IE_URI_PROP_ABSOLUTE_URI)
COM_URI_RAW_GET(auth, IE_URI_PROP_AUTHORITY)
COM_URI_RAW_GET(disp, IE_URI_PROP_DISPLAY_URI)
COM_URI_RAW_GET(dom, IE_URI_PROP_DOMAIN)
COM_URI_RAW_GET(ext, IE_URI_PROP_EXTENSION)
COM_URI_RAW_GET(frag, IE_URI_PROP_FRAGMENT)
COM_URI_RAW_GET(host, IE_URI_PROP_HOST)
COM_URI_RAW_GET(pass, IE_URI_PROP_PASSWORD)
COM_URI_RAW_GET(path, IE_URI_PROP_PATH)
COM_URI_RAW_GET(pq, IE_URI_PROP_PATH_AND_QUERY)
COM_URI_RAW_GET(query, IE_URI_PROP_QUERY)
COM_URI_RAW_GET(raw, IE_URI_PROP_RAW_URI)
COM_URI_RAW_GET(scheme, IE_URI_PROP_SCHEME_NAME)
COM_URI_RAW_GET(userinfo, IE_URI_PROP_USER_INFO)
COM_URI_RAW_GET(username, IE_URI_PROP_USER_NAME)

static HRESULT STDMETHODCALLTYPE com_uri_get_create_flags(
  IE_IURI *iface,
  DWORD *flags
) {
  if (!flags) {
    return E_INVALIDARG;
  }
  *flags = com_uri_of(iface)->Flags;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE com_uri_get_hash(IE_IURI *iface, DWORD *hash)
{
  if (!hash) {
    return E_INVALIDARG;
  }

  COM_URI *u = com_uri_of(iface);
  if (!u->Hash) {
    LPCWSTR text = u->Props[IE_URI_PROP_ABSOLUTE_URI];
    if (!text || !*text) {
      text = u->Props[IE_URI_PROP_RAW_URI];
    }
    if (text && *text) {
      u->Hash = CreateStringHashN(
        (const BYTE *)text, (DWORD)(wcslen(text) * sizeof(WCHAR))
      );
    }
  }
  *hash = u->Hash;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE com_uri_get_context(
  IE_IURI *iface,
  DWORD *out1,
  DWORD *out2
) {
  (void)iface;
  if (out1) {
    *out1 = 0;
  }
  if (out2) {
    *out2 = 0;
  }
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE com_uri_get_type(IE_IURI *iface, DWORD *type)
{
  if (!type) {
    return E_INVALIDARG;
  }
  *type = com_uri_of(iface)->Scheme;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE com_uri_is_rel(IE_IURI *iface, BOOL *rel)
{
  if (!rel) {
    return E_INVALIDARG;
  }
  *rel = com_uri_of(iface)->IsRelative;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE com_uri_is_hier(IE_IURI *iface, BOOL *hier)
{
  if (!hier) {
    return E_INVALIDARG;
  }
  *hier = com_uri_of(iface)->IsHierarchical;
  return S_OK;
}

static const IE_IURI_VTBL g_com_uri_vtbl = {
  com_uri_qi,
  com_uri_addref,
  com_uri_release,
  com_uri_get_bstr,
  com_uri_get_length,
  com_uri_get_dword,
  com_uri_has_prop,
  com_uri_abs,
  com_uri_auth,
  com_uri_disp,
  com_uri_dom,
  com_uri_ext,
  com_uri_frag,
  com_uri_host,
  com_uri_pass,
  com_uri_path,
  com_uri_pq,
  com_uri_query,
  com_uri_raw,
  com_uri_scheme_name,
  com_uri_userinfo,
  com_uri_username,
  com_uri_host_type,
  com_uri_port,
  com_uri_scheme,
  com_uri_zone,
  com_uri_props,
  com_uri_is_equal,
  com_uri_get_raw_prop,
  com_uri_raw_abs,
  com_uri_raw_auth,
  com_uri_raw_disp,
  com_uri_raw_dom,
  com_uri_raw_ext,
  com_uri_raw_frag,
  com_uri_raw_host,
  com_uri_raw_pass,
  com_uri_raw_path,
  com_uri_raw_pq,
  com_uri_raw_query,
  com_uri_raw_raw,
  com_uri_raw_scheme,
  com_uri_raw_userinfo,
  com_uri_raw_username,
  com_uri_raw_host,
  com_uri_get_create_flags,
  com_uri_get_hash,
  com_uri_props,
  com_uri_is_equal,
  com_uri_get_context,
  com_uri_get_type,
  com_uri_raw_dom,
  com_uri_is_rel,
  com_uri_is_hier,
};

static HRESULT check_create_flags(DWORD *flags)
{
  static const DWORD pairs[5][2] = {
    {IE_URI_CREATE_CANONICALIZE, IE_URI_CREATE_NO_CANONICALIZE},
    {IE_URI_CREATE_DECODE_EXTRA_INFO, IE_URI_CREATE_NO_DECODE_EXTRA_INFO},
    {IE_URI_CREATE_CRACK_UNKNOWN, IE_URI_CREATE_NO_CRACK_UNKNOWN},
    {IE_URI_CREATE_PRE_PROCESS_HTML, IE_URI_CREATE_NO_PRE_PROCESS_HTML},
    {IE_URI_CREATE_IE_SETTINGS, IE_URI_CREATE_NO_IE_SETTINGS},
  };

  if (*flags & 0xFFFC0000u) {
    return E_INVALIDARG;
  }

  for (DWORD i = 0; i < RTL_NUMBER_OF(pairs); i++) {
    if ((*flags & pairs[i][0]) && (*flags & pairs[i][1])) {
      return E_INVALIDARG;
    }
    if (!(*flags & (pairs[i][0] | pairs[i][1]))) {
      *flags |= i == 4 ? pairs[i][1] : pairs[i][0];
    }
  }

  return S_OK;
}

static HRESULT com_uri_compose_derived(COM_URI *u)
{
  LPCWSTR scheme = u->Props[IE_URI_PROP_SCHEME_NAME];
  LPCWSTR user = u->Props[IE_URI_PROP_USER_NAME];
  LPCWSTR pass = u->Props[IE_URI_PROP_PASSWORD];
  LPCWSTR host = u->Props[IE_URI_PROP_HOST];
  LPCWSTR path = u->Props[IE_URI_PROP_PATH];
  LPCWSTR query = u->Props[IE_URI_PROP_QUERY];
  LPCWSTR frag = u->Props[IE_URI_PROP_FRAGMENT];

  DWORD def_port = 0;
  BOOL has_def = GetPortFromUrlScheme(u->Scheme, &def_port);

  BUILDER ui = {0};
  if (u->HasUser) {
    put_text(&ui, user);
    if (u->HasPassword) {
      put_char(&ui, L':');
      put_text(&ui, pass);
    }
  }
  u->Props[IE_URI_PROP_USER_INFO] = finish(&ui);

  BUILDER auth = {0};
  if (u->HasAuthority) {
    if (u->HasUser) {
      put_text(&auth, u->Props[IE_URI_PROP_USER_INFO]);
      put_char(&auth, L'@');
    }
    put_text(&auth, host);
    if (u->HasPort && (!has_def || u->Port != def_port)) {
      WCHAR pbuf[16];
      _snwprintf(pbuf, RTL_NUMBER_OF(pbuf), L":%u", u->Port);
      put_text(&auth, pbuf);
    }
  }
  u->Props[IE_URI_PROP_AUTHORITY] = finish(&auth);

  BUILDER pq = {0};
  put_text(&pq, path);
  put_text(&pq, query);
  u->Props[IE_URI_PROP_PATH_AND_QUERY] = finish(&pq);

  BUILDER abs = {0};
  BUILDER disp = {0};
  if (!u->IsRelative && scheme && *scheme) {
    put_text(&abs, scheme);
    put_char(&abs, L':');
    put_text(&disp, scheme);
    put_char(&disp, L':');
    if (u->HasAuthority) {
      put_text(&abs, L"//");
      put_text(&abs, u->Props[IE_URI_PROP_AUTHORITY]);
      put_text(&disp, L"//");
      put_text(&disp, host);
      if (u->HasPort && (!has_def || u->Port != def_port)) {
        WCHAR pbuf[16];
        _snwprintf(pbuf, RTL_NUMBER_OF(pbuf), L":%u", u->Port);
        put_text(&disp, pbuf);
      }
    }
    put_text(&abs, u->Props[IE_URI_PROP_PATH_AND_QUERY]);
    put_text(&abs, frag);
    put_text(&disp, u->Props[IE_URI_PROP_PATH_AND_QUERY]);
    put_text(&disp, frag);
  }
  u->Props[IE_URI_PROP_ABSOLUTE_URI] = finish(&abs);
  u->Props[IE_URI_PROP_DISPLAY_URI] = finish(&disp);

  LPCWSTR dom_ptr = nullptr;
  DWORD dom_len = 0;
  if (host && *host && u->HostType != IE_URI_HOST_IPV4 &&
      u->HostType != IE_URI_HOST_IPV6 &&
      IeFindDomainInHost(host, (DWORD)wcslen(host), &dom_ptr, &dom_len) ==
        S_OK) {
    u->Props[IE_URI_PROP_DOMAIN] = copy_range(dom_ptr, dom_len);
  }
  else {
    u->Props[IE_URI_PROP_DOMAIN] = copy_range(L"", 0);
  }

  u->Props[IE_URI_PROP_EXTENSION] = extension_of(path ? path : L"");

  if (u->Scheme == IE_SCHEME_FILE) {
    u->Zone = 0;
  }
  else if (host && (!wcscmp(host, L"localhost") ||
                    !wcscmp(host, L"127.0.0.1"))) {
    u->Zone = 1;
  }
  else {
    u->Zone = 3;
  }

  for (DWORD i = 0; i < 15; i++) {
    if (!u->Props[i]) {
      return E_OUTOFMEMORY;
    }
  }
  return S_OK;
}

static HRESULT com_uri_parse(COM_URI *u, LPCWSTR raw, SIZE_T len)
{
  while (len && raw[0] <= 0x20) {
    raw++;
    len--;
  }
  while (len && raw[len - 1] <= 0x20) {
    len--;
  }

  u->Props[IE_URI_PROP_RAW_URI] = copy_range(raw, len);
  if (!u->Props[IE_URI_PROP_RAW_URI]) {
    return E_OUTOFMEMORY;
  }

  if ((u->Flags & IE_URI_CREATE_ALLOW_IMPLICIT_FILE) && len >= 2 &&
      ((IsDriveAndNotIPv6(raw)) || (raw[0] == L'\\' && raw[1] == L'\\'))) {
    BUILDER fb = {0};
    put_text(&fb, L"file://");
    if (raw[0] == L'\\' && raw[1] == L'\\') {
      put_chars(&fb, raw + 2, len - 2);
    }
    else {
      put_char(&fb, L'/');
      put_chars(&fb, raw, len);
    }
    WCHAR *file_url = finish(&fb);
    if (!file_url) {
      return E_OUTOFMEMORY;
    }
    for (WCHAR *q = file_url; *q; q++) {
      if (*q == L'\\') {
        *q = L'/';
      }
    }
    SIZE_T flen = wcslen(file_url);
    WCHAR *saved_raw = u->Props[IE_URI_PROP_RAW_URI];
    u->Props[IE_URI_PROP_RAW_URI] = nullptr;
    HRESULT hr = com_uri_parse(u, file_url, flen);
    HeapFree(GetProcessHeap(), 0, file_url);
    if (SUCCEEDED(hr)) {
      HeapFree(GetProcessHeap(), 0, u->Props[IE_URI_PROP_RAW_URI]);
      u->Props[IE_URI_PROP_RAW_URI] = saved_raw;
    }
    else {
      HeapFree(GetProcessHeap(), 0, saved_raw);
    }
    return hr;
  }

  const WCHAR *p = raw;
  const WCHAR *end = raw + len;
  BOOL has_scheme = FALSE;

  if (p < end && ((*p >= L'a' && *p <= L'z') || (*p >= L'A' && *p <= L'Z'))) {
    const WCHAR *s = p;
    while (s < end &&
           ((*s >= L'a' && *s <= L'z') || (*s >= L'A' && *s <= L'Z') ||
            (*s >= L'0' && *s <= L'9') || *s == L'+' || *s == L'-' ||
            *s == L'.')) {
      s++;
    }
    if (s < end && *s == L':') {
      has_scheme = TRUE;
      u->Props[IE_URI_PROP_SCHEME_NAME] = lower_range(p, (SIZE_T)(s - p));
      if (!u->Props[IE_URI_PROP_SCHEME_NAME]) {
        return E_OUTOFMEMORY;
      }
      p = s + 1;
    }
  }

  if (!has_scheme) {
    if (!(u->Flags & IE_URI_CREATE_ALLOW_RELATIVE)) {
      return E_INVALIDARG;
    }
    u->IsRelative = TRUE;
    u->Scheme = IE_SCHEME_UNKNOWN;
    u->Props[IE_URI_PROP_SCHEME_NAME] = copy_range(L"", 0);
  }
  else {
    const IE_SCHEME_DEF *def = lookup_scheme(u->Props[IE_URI_PROP_SCHEME_NAME]);
    if (def) {
      u->Scheme = def->Scheme;
      u->IsHierarchical = def->Hierarchical;
      if (def->DefaultPort) {
        u->Port = def->DefaultPort;
        u->HasPort = TRUE;
      }
    }
    else {
      u->Scheme = IE_SCHEME_UNKNOWN;
      u->IsHierarchical = (u->Flags & IE_URI_CREATE_CRACK_UNKNOWN) != 0;
    }
  }

  BOOL slashes = u->Scheme == IE_SCHEME_HTTP || u->Scheme == IE_SCHEME_HTTPS ||
                 u->Scheme == IE_SCHEME_FTP || u->Scheme == IE_SCHEME_FILE;

  if (end - p >= 2 &&
      (p[0] == L'/' || (slashes && p[0] == L'\\')) &&
      (p[1] == L'/' || (slashes && p[1] == L'\\'))) {
    p += 2;
    u->HasAuthority = TRUE;
    u->IsHierarchical = TRUE;
    const WCHAR *auth = p;
    while (p < end && *p != L'/' && *p != L'?' && *p != L'#' &&
           !(slashes && *p == L'\\')) {
      p++;
    }
    const WCHAR *auth_end = p;
    const WCHAR *host = auth;
    for (const WCHAR *q = auth_end; q > auth; q--) {
      if (q[-1] == L'@') {
        host = q;
        break;
      }
    }

    if (host != auth) {
      const WCHAR *info_end = host - 1;
      const WCHAR *colon = auth;
      while (colon < info_end && *colon != L':') {
        colon++;
      }
      u->HasUser = TRUE;
      u->Props[IE_URI_PROP_USER_NAME] =
        escaped_part(auth, (SIZE_T)(colon - auth));
      if (!u->Props[IE_URI_PROP_USER_NAME]) {
        return E_OUTOFMEMORY;
      }
      if (colon < info_end) {
        u->HasPassword = TRUE;
        u->Props[IE_URI_PROP_PASSWORD] =
          escaped_part(colon + 1, (SIZE_T)(info_end - colon - 1));
        if (!u->Props[IE_URI_PROP_PASSWORD]) {
          return E_OUTOFMEMORY;
        }
      }
    }

    const WCHAR *host_end = auth_end;
    if (host < auth_end && *host == L'[') {
      const WCHAR *close = host;
      while (close < auth_end && *close != L']') {
        close++;
      }
      if (close == auth_end) {
        return E_INVALIDARG;
      }
      host_end = close + 1;
    }
    else {
      for (const WCHAR *q = host; q < auth_end; q++) {
        if (*q == L':') {
          host_end = q;
          break;
        }
      }
    }

    if (host_end < auth_end) {
      if (*host_end != L':') {
        return E_INVALIDARG;
      }
      const WCHAR *digits = host_end + 1;
      if (digits < auth_end) {
        DWORD port = 0;
        for (const WCHAR *q = digits; q < auth_end; q++) {
          if (*q < L'0' || *q > L'9') {
            return E_INVALIDARG;
          }
          port = port * 10 + (DWORD)(*q - L'0');
          if (port > 65535) {
            return E_INVALIDARG;
          }
        }
        u->Port = port;
        u->HasPort = TRUE;
        u->PortExplicit = TRUE;
      }
    }

    u->Props[IE_URI_PROP_HOST] = escaped_part(host, (SIZE_T)(host_end - host));
    if (!u->Props[IE_URI_PROP_HOST]) {
      return E_OUTOFMEMORY;
    }
    if (!(u->Flags & IE_URI_CREATE_NO_CANONICALIZE)) {
      for (WCHAR *q = u->Props[IE_URI_PROP_HOST]; *q; q++) {
        *q = lower(*q);
      }
    }
    u->HostType = detect_host_type(u->Props[IE_URI_PROP_HOST]);
  }
  else {
    u->Props[IE_URI_PROP_HOST] = copy_range(L"", 0);
    if (!u->Props[IE_URI_PROP_HOST]) {
      return E_OUTOFMEMORY;
    }
  }

  const WCHAR *path = p;
  while (p < end && *p != L'?' && *p != L'#') {
    p++;
  }
  WCHAR *raw_path = (u->Flags & IE_URI_CREATE_NO_CANONICALIZE)
                      ? copy_range(path, (SIZE_T)(p - path))
                      : escaped_part(path, (SIZE_T)(p - path));
  if (!raw_path) {
    return E_OUTOFMEMORY;
  }

  if (slashes) {
    for (WCHAR *q = raw_path; *q; q++) {
      if (*q == L'\\') {
        *q = L'/';
      }
    }
  }

  if (u->HasAuthority && !*raw_path &&
      !(u->Flags & IE_URI_CREATE_NO_CANONICALIZE)) {
    HeapFree(GetProcessHeap(), 0, raw_path);
    raw_path = copy_range(L"/", 1);
    if (!raw_path) {
      return E_OUTOFMEMORY;
    }
  }

  if (!(u->Flags & IE_URI_CREATE_NO_CANONICALIZE) &&
      (u->HasAuthority || raw_path[0] == L'/')) {
    u->Props[IE_URI_PROP_PATH] = without_dots(raw_path);
    HeapFree(GetProcessHeap(), 0, raw_path);
  }
  else {
    u->Props[IE_URI_PROP_PATH] = raw_path;
  }
  if (!u->Props[IE_URI_PROP_PATH]) {
    return E_OUTOFMEMORY;
  }

  const WCHAR *query = p;
  if (p < end && *p == L'?') {
    while (p < end && *p != L'#') {
      p++;
    }
  }
  u->Props[IE_URI_PROP_QUERY] = copy_range(query, (SIZE_T)(p - query));
  if (!u->Props[IE_URI_PROP_QUERY]) {
    return E_OUTOFMEMORY;
  }

  if (u->Flags & IE_URI_CREATE_NOFRAG) {
    u->Props[IE_URI_PROP_FRAGMENT] = copy_range(L"", 0);
  }
  else {
    u->Props[IE_URI_PROP_FRAGMENT] = copy_range(p, (SIZE_T)(end - p));
  }
  if (!u->Props[IE_URI_PROP_FRAGMENT]) {
    return E_OUTOFMEMORY;
  }

  if (!u->Props[IE_URI_PROP_USER_NAME]) {
    u->Props[IE_URI_PROP_USER_NAME] = copy_range(L"", 0);
  }
  if (!u->Props[IE_URI_PROP_PASSWORD]) {
    u->Props[IE_URI_PROP_PASSWORD] = copy_range(L"", 0);
  }

  return com_uri_compose_derived(u);
}

HRESULT WINAPI CreateUriPriv(
  LPCWSTR uri,
  LPCWSTR fragment,
  DWORD flags,
  DWORD_PTR reserved1,
  DWORD_PTR reserved2,
  DWORD_PTR reserved3,
  IE_IURI **out,
  void **out_priv
) {
  (void)reserved1;
  (void)reserved2;
  (void)reserved3;

  if (out) {
    *out = nullptr;
  }
  if (out_priv) {
    *out_priv = nullptr;
  }
  if (!out && !out_priv) {
    return E_INVALIDARG;
  }
  if (!uri) {
    return E_INVALIDARG;
  }

  HRESULT hr = check_create_flags(&flags);
  if (FAILED(hr)) {
    return hr;
  }

  WCHAR stack_join[512];
  WCHAR *heap_join = nullptr;
  LPCWSTR full = uri;
  SIZE_T full_len = wcslen(uri);

  if (fragment && *fragment) {
    if (wcschr(uri, L'#')) {
      return E_INVALIDARG;
    }
    SIZE_T frag_len = wcslen(fragment);
    BOOL need_hash = fragment[0] != L'#';
    SIZE_T total = full_len + (need_hash ? 1 : 0) + frag_len;
    WCHAR *buf = stack_join;
    if (total >= RTL_NUMBER_OF(stack_join)) {
      heap_join = HeapAlloc(GetProcessHeap(), 0, (total + 1) * sizeof(WCHAR));
      if (!heap_join) {
        return E_OUTOFMEMORY;
      }
      buf = heap_join;
    }
    memcpy(buf, uri, full_len * sizeof(WCHAR));
    SIZE_T pos = full_len;
    if (need_hash) {
      buf[pos++] = L'#';
    }
    memcpy(buf + pos, fragment, frag_len * sizeof(WCHAR));
    buf[total] = 0;
    full = buf;
    full_len = total;
  }

  COM_URI *u = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*u));
  if (!u) {
    HeapFree(GetProcessHeap(), 0, heap_join);
    return E_OUTOFMEMORY;
  }

  u->Interface.lpVtbl = &g_com_uri_vtbl;
  u->Refs = 1;
  u->Flags = flags;

  hr = com_uri_parse(u, full, full_len);
  HeapFree(GetProcessHeap(), 0, heap_join);
  if (FAILED(hr)) {
    com_uri_free(u);
    return hr;
  }

  if (out) {
    *out = &u->Interface;
    if (out_priv) {
      com_uri_addref(&u->Interface);
      *out_priv = &u->Interface;
    }
  }
  else if (out_priv) {
    *out_priv = &u->Interface;
  }

  return S_OK;
}

HRESULT WINAPI CreateUri(
  LPCWSTR uri,
  DWORD flags,
  DWORD_PTR reserved,
  IE_IURI **out
) {
  return CreateUriPriv(
    uri, nullptr, flags, 0, 0, reserved, out, nullptr
  );
}

HRESULT WINAPI CreateUriWithFragment(
  LPCWSTR uri,
  LPCWSTR fragment,
  DWORD flags,
  DWORD_PTR reserved,
  IE_IURI **out
) {
  return CreateUriPriv(
    uri, fragment, flags, 0, 0, reserved, out, nullptr
  );
}

HRESULT WINAPI CreateUriFromMultiByteString(
  LPCSTR input,
  DWORD encoding_flags,
  DWORD code_page,
  DWORD create_flags,
  DWORD_PTR reserved,
  IE_IURI **out
) {
  (void)encoding_flags;
  if (!out) {
    return E_POINTER;
  }

  *out = nullptr;
  if (!input) {
    return E_INVALIDARG;
  }

  UINT cp = code_page ? code_page : CP_UTF8;
  WCHAR stack_wide[512];
  WCHAR *wide = stack_wide;
  int len = MultiByteToWideChar(
    cp, 0, input, -1, stack_wide, (int)RTL_NUMBER_OF(stack_wide)
  );
  if (!len) {
    int need = MultiByteToWideChar(cp, 0, input, -1, nullptr, 0);
    if (need <= 0) {
      cp = CP_ACP;
      need = MultiByteToWideChar(cp, 0, input, -1, nullptr, 0);
      if (need <= 0) {
        return E_INVALIDARG;
      }
    }
    wide = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)need * sizeof(WCHAR));
    if (!wide) {
      return E_OUTOFMEMORY;
    }
    if (!MultiByteToWideChar(cp, 0, input, -1, wide, need)) {
      HeapFree(GetProcessHeap(), 0, wide);
      return E_INVALIDARG;
    }
  }

  HRESULT hr = CreateUri(wide, create_flags, reserved, out);
  if (wide != stack_wide) {
    HeapFree(GetProcessHeap(), 0, wide);
  }
  return hr;
}

HRESULT WINAPI UriFromHostAndScheme(
  LPCWSTR host,
  DWORD host_len,
  LPCWSTR scheme,
  DWORD scheme_len,
  DWORD scheme_type,
  DWORD flags,
  DWORD_PTR reserved,
  IE_IURI **out
) {
  (void)scheme_type;
  if (!out) {
    return E_POINTER;
  }

  *out = nullptr;
  if (!host || !host_len || !scheme || !scheme_len) {
    return E_INVALIDARG;
  }

  SIZE_T total = (SIZE_T)scheme_len + 3 + (SIZE_T)host_len + 1;
  WCHAR stack_buf[512];
  WCHAR *buf = stack_buf;
  if (total >= RTL_NUMBER_OF(stack_buf)) {
    buf = HeapAlloc(GetProcessHeap(), 0, (total + 1) * sizeof(WCHAR));
    if (!buf) {
      return E_OUTOFMEMORY;
    }
  }

  SIZE_T pos = 0;
  memcpy(buf + pos, scheme, (SIZE_T)scheme_len * sizeof(WCHAR));
  pos += scheme_len;
  buf[pos++] = L':';
  buf[pos++] = L'/';
  buf[pos++] = L'/';
  memcpy(buf + pos, host, (SIZE_T)host_len * sizeof(WCHAR));
  pos += host_len;
  buf[pos++] = L'/';
  buf[pos] = 0;

  HRESULT hr = CreateUri(buf, flags, reserved, out);
  if (buf != stack_buf) {
    HeapFree(GetProcessHeap(), 0, buf);
  }
  return hr;
}

HRESULT WINAPI GetIUriPriv(IE_IURI *uri, void **out_priv)
{
  if (!uri || !out_priv) {
    return E_INVALIDARG;
  }

  *out_priv = nullptr;
  return uri->lpVtbl->QueryInterface(uri, &IID_IUriPriv, out_priv);
}

HRESULT WINAPI GetIUriPriv2(IE_IURI *uri, void **out_priv2)
{
  if (!uri || !out_priv2) {
    return E_INVALIDARG;
  }

  *out_priv2 = nullptr;
  return uri->lpVtbl->QueryInterface(uri, &IID_IUriPriv2, out_priv2);
}

typedef struct COM_URI_BUILDER {
  IE_IURI_BUILDER Interface;
  LONG volatile Refs;
  IE_IURI *BaseUri;
  WCHAR *Scheme;
  WCHAR *UserName;
  WCHAR *Password;
  WCHAR *Host;
  WCHAR *Path;
  WCHAR *Query;
  WCHAR *Fragment;
  BOOL HasPort;
  DWORD Port;
  BOOL Modified;
} COM_URI_BUILDER;

static COM_URI_BUILDER *builder_of(IE_IURI_BUILDER *iface)
{
  return (COM_URI_BUILDER *)iface;
}

static void builder_clear_fields(COM_URI_BUILDER *b)
{
  HeapFree(GetProcessHeap(), 0, b->Scheme);
  HeapFree(GetProcessHeap(), 0, b->UserName);
  HeapFree(GetProcessHeap(), 0, b->Password);
  HeapFree(GetProcessHeap(), 0, b->Host);
  HeapFree(GetProcessHeap(), 0, b->Path);
  HeapFree(GetProcessHeap(), 0, b->Query);
  HeapFree(GetProcessHeap(), 0, b->Fragment);
  b->Scheme = nullptr;
  b->UserName = nullptr;
  b->Password = nullptr;
  b->Host = nullptr;
  b->Path = nullptr;
  b->Query = nullptr;
  b->Fragment = nullptr;
  b->HasPort = FALSE;
  b->Port = 0;
}

static WCHAR *dup_bstr_prop(IE_IURI *uri, IE_URI_PROPERTY prop)
{
  BSTR val = nullptr;
  HRESULT hr = uri->lpVtbl->GetPropertyBSTR(uri, prop, &val, 0);
  if (hr != S_OK || !val) {
    IeBstrFree(val);
    return nullptr;
  }
  WCHAR *copy = copy_range(val, wcslen(val));
  IeBstrFree(val);
  return copy;
}

static HRESULT builder_load_uri(COM_URI_BUILDER *b, IE_IURI *uri)
{
  builder_clear_fields(b);
  if (b->BaseUri) {
    b->BaseUri->lpVtbl->Release(b->BaseUri);
    b->BaseUri = nullptr;
  }

  if (!uri) {
    b->Modified = FALSE;
    return S_OK;
  }

  uri->lpVtbl->AddRef(uri);
  b->BaseUri = uri;
  b->Scheme = dup_bstr_prop(uri, IE_URI_PROP_SCHEME_NAME);
  b->UserName = dup_bstr_prop(uri, IE_URI_PROP_USER_NAME);
  b->Password = dup_bstr_prop(uri, IE_URI_PROP_PASSWORD);
  b->Host = dup_bstr_prop(uri, IE_URI_PROP_HOST);
  b->Path = dup_bstr_prop(uri, IE_URI_PROP_PATH);
  b->Query = dup_bstr_prop(uri, IE_URI_PROP_QUERY);
  b->Fragment = dup_bstr_prop(uri, IE_URI_PROP_FRAGMENT);

  DWORD port = 0;
  if (uri->lpVtbl->GetPort(uri, &port) == S_OK) {
    b->HasPort = TRUE;
    b->Port = port;
  }

  b->Modified = FALSE;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE bld_qi(
  IE_IURI_BUILDER *iface,
  REFIID riid,
  void **out
) {
  if (!out) {
    return E_POINTER;
  }
  if (!riid) {
    *out = nullptr;
    return E_INVALIDARG;
  }
  if (!memcmp(riid, &IID_IUnknown, sizeof(GUID)) ||
      !memcmp(riid, &IID_IUriBuilder, sizeof(GUID))) {
    *out = iface;
    iface->lpVtbl->AddRef(iface);
    return S_OK;
  }
  *out = nullptr;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE bld_addref(IE_IURI_BUILDER *iface)
{
  return (ULONG)InterlockedIncrement(&builder_of(iface)->Refs);
}

static ULONG STDMETHODCALLTYPE bld_release(IE_IURI_BUILDER *iface)
{
  COM_URI_BUILDER *b = builder_of(iface);
  LONG refs = InterlockedDecrement(&b->Refs);
  if (!refs) {
    builder_clear_fields(b);
    if (b->BaseUri) {
      b->BaseUri->lpVtbl->Release(b->BaseUri);
    }
    HeapFree(GetProcessHeap(), 0, b);
  }
  return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE bld_create_uri_flags(
  IE_IURI_BUILDER *iface,
  DWORD create_flags,
  DWORD allow_encoding,
  DWORD create_flags_ex,
  DWORD_PTR reserved,
  IE_IURI **out
) {
  (void)allow_encoding;
  (void)create_flags_ex;
  if (!out) {
    return E_POINTER;
  }

  *out = nullptr;
  COM_URI_BUILDER *b = builder_of(iface);

  if (!b->Modified && b->BaseUri && !create_flags) {
    b->BaseUri->lpVtbl->AddRef(b->BaseUri);
    *out = b->BaseUri;
    return S_OK;
  }

  BUILDER text = {0};
  if (b->Scheme && *b->Scheme) {
    put_text(&text, b->Scheme);
    put_char(&text, L':');
  }
  if ((b->Host && *b->Host) || (b->UserName && *b->UserName) || b->HasPort) {
    put_text(&text, L"//");
    if (b->UserName && *b->UserName) {
      put_text(&text, b->UserName);
      if (b->Password && *b->Password) {
        put_char(&text, L':');
        put_text(&text, b->Password);
      }
      put_char(&text, L'@');
    }
    if (b->Host) {
      put_text(&text, b->Host);
    }
    if (b->HasPort) {
      WCHAR pbuf[16];
      _snwprintf(pbuf, RTL_NUMBER_OF(pbuf), L":%u", b->Port);
      put_text(&text, pbuf);
    }
  }
  if (b->Path && *b->Path) {
    put_text(&text, b->Path);
  }
  if (b->Query && *b->Query) {
    if (b->Query[0] != L'?') {
      put_char(&text, L'?');
    }
    put_text(&text, b->Query);
  }
  if (b->Fragment && *b->Fragment) {
    if (b->Fragment[0] != L'#') {
      put_char(&text, L'#');
    }
    put_text(&text, b->Fragment);
  }

  WCHAR *composed = finish(&text);
  if (!composed) {
    return E_OUTOFMEMORY;
  }

  DWORD effective_flags = create_flags;
  if (!b->Scheme || !*b->Scheme) {
    effective_flags |= IE_URI_CREATE_ALLOW_RELATIVE;
  }

  HRESULT hr = CreateUri(composed, effective_flags, reserved, out);
  HeapFree(GetProcessHeap(), 0, composed);
  return hr;
}

static HRESULT STDMETHODCALLTYPE bld_create_uri(
  IE_IURI_BUILDER *iface,
  DWORD create_flags,
  DWORD allow_encoding,
  DWORD_PTR reserved,
  IE_IURI **out
) {
  return bld_create_uri_flags(
    iface, create_flags, allow_encoding, 0, reserved, out
  );
}

static HRESULT STDMETHODCALLTYPE bld_create_simple(
  IE_IURI_BUILDER *iface,
  DWORD allow_encoding,
  DWORD_PTR reserved,
  IE_IURI **out
) {
  return bld_create_uri_flags(iface, 0, allow_encoding, 0, reserved, out);
}

static HRESULT STDMETHODCALLTYPE bld_get_iuri(
  IE_IURI_BUILDER *iface,
  IE_IURI **out
) {
  if (!out) {
    return E_POINTER;
  }
  COM_URI_BUILDER *b = builder_of(iface);
  *out = b->BaseUri;
  if (b->BaseUri) {
    b->BaseUri->lpVtbl->AddRef(b->BaseUri);
    return S_OK;
  }
  return S_FALSE;
}

static HRESULT STDMETHODCALLTYPE bld_set_iuri(
  IE_IURI_BUILDER *iface,
  IE_IURI *uri
) {
  return builder_load_uri(builder_of(iface), uri);
}

static HRESULT bld_get_str(WCHAR *field, DWORD *len, LPCWSTR *val)
{
  if (!len || !val) {
    return E_POINTER;
  }
  if (!field) {
    *len = 0;
    *val = nullptr;
    return S_FALSE;
  }
  *val = field;
  *len = (DWORD)wcslen(field);
  return S_OK;
}

static HRESULT bld_set_str(COM_URI_BUILDER *b, WCHAR **field, LPCWSTR val)
{
  WCHAR *copy = val ? copy_range(val, wcslen(val)) : nullptr;
  if (val && !copy) {
    return E_OUTOFMEMORY;
  }
  HeapFree(GetProcessHeap(), 0, *field);
  *field = copy;
  b->Modified = TRUE;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE bld_get_frag(
  IE_IURI_BUILDER *i, DWORD *l, LPCWSTR *v
) {
  return bld_get_str(builder_of(i)->Fragment, l, v);
}

static HRESULT STDMETHODCALLTYPE bld_get_host(
  IE_IURI_BUILDER *i, DWORD *l, LPCWSTR *v
) {
  return bld_get_str(builder_of(i)->Host, l, v);
}

static HRESULT STDMETHODCALLTYPE bld_get_pass(
  IE_IURI_BUILDER *i, DWORD *l, LPCWSTR *v
) {
  return bld_get_str(builder_of(i)->Password, l, v);
}

static HRESULT STDMETHODCALLTYPE bld_get_path(
  IE_IURI_BUILDER *i, DWORD *l, LPCWSTR *v
) {
  return bld_get_str(builder_of(i)->Path, l, v);
}

static HRESULT STDMETHODCALLTYPE bld_get_port(
  IE_IURI_BUILDER *i, BOOL *has, DWORD *port
) {
  if (!has || !port) {
    return E_POINTER;
  }
  COM_URI_BUILDER *b = builder_of(i);
  *has = b->HasPort;
  *port = b->HasPort ? b->Port : 0;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE bld_get_query(
  IE_IURI_BUILDER *i, DWORD *l, LPCWSTR *v
) {
  return bld_get_str(builder_of(i)->Query, l, v);
}

static HRESULT STDMETHODCALLTYPE bld_get_scheme(
  IE_IURI_BUILDER *i, DWORD *l, LPCWSTR *v
) {
  return bld_get_str(builder_of(i)->Scheme, l, v);
}

static HRESULT STDMETHODCALLTYPE bld_get_user(
  IE_IURI_BUILDER *i, DWORD *l, LPCWSTR *v
) {
  return bld_get_str(builder_of(i)->UserName, l, v);
}

static HRESULT STDMETHODCALLTYPE bld_set_frag(IE_IURI_BUILDER *i, LPCWSTR v)
{
  return bld_set_str(builder_of(i), &builder_of(i)->Fragment, v);
}

static HRESULT STDMETHODCALLTYPE bld_set_host(IE_IURI_BUILDER *i, LPCWSTR v)
{
  return bld_set_str(builder_of(i), &builder_of(i)->Host, v);
}

static HRESULT STDMETHODCALLTYPE bld_set_pass(IE_IURI_BUILDER *i, LPCWSTR v)
{
  return bld_set_str(builder_of(i), &builder_of(i)->Password, v);
}

static HRESULT STDMETHODCALLTYPE bld_set_path(IE_IURI_BUILDER *i, LPCWSTR v)
{
  return bld_set_str(builder_of(i), &builder_of(i)->Path, v);
}

static HRESULT STDMETHODCALLTYPE bld_set_port(
  IE_IURI_BUILDER *i, BOOL has, DWORD port
) {
  COM_URI_BUILDER *b = builder_of(i);
  b->HasPort = has != 0;
  b->Port = has ? port : 0;
  b->Modified = TRUE;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE bld_set_query(IE_IURI_BUILDER *i, LPCWSTR v)
{
  return bld_set_str(builder_of(i), &builder_of(i)->Query, v);
}

static HRESULT STDMETHODCALLTYPE bld_set_scheme(IE_IURI_BUILDER *i, LPCWSTR v)
{
  return bld_set_str(builder_of(i), &builder_of(i)->Scheme, v);
}

static HRESULT STDMETHODCALLTYPE bld_set_user(IE_IURI_BUILDER *i, LPCWSTR v)
{
  return bld_set_str(builder_of(i), &builder_of(i)->UserName, v);
}

static HRESULT STDMETHODCALLTYPE bld_remove_props(
  IE_IURI_BUILDER *iface,
  DWORD mask
) {
  COM_URI_BUILDER *b = builder_of(iface);
  if (mask & (1u << IE_URI_PROP_FRAGMENT)) {
    bld_set_str(b, &b->Fragment, nullptr);
  }
  if (mask & (1u << IE_URI_PROP_HOST)) {
    bld_set_str(b, &b->Host, nullptr);
  }
  if (mask & (1u << IE_URI_PROP_PASSWORD)) {
    bld_set_str(b, &b->Password, nullptr);
  }
  if (mask & (1u << IE_URI_PROP_PATH)) {
    bld_set_str(b, &b->Path, nullptr);
  }
  if (mask & (1u << IE_URI_PROP_PORT)) {
    b->HasPort = FALSE;
    b->Port = 0;
    b->Modified = TRUE;
  }
  if (mask & (1u << IE_URI_PROP_QUERY)) {
    bld_set_str(b, &b->Query, nullptr);
  }
  if (mask & (1u << IE_URI_PROP_SCHEME_NAME)) {
    bld_set_str(b, &b->Scheme, nullptr);
  }
  if (mask & (1u << IE_URI_PROP_USER_NAME)) {
    bld_set_str(b, &b->UserName, nullptr);
  }
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE bld_has_modified(
  IE_IURI_BUILDER *iface,
  BOOL *modified
) {
  if (!modified) {
    return E_POINTER;
  }
  *modified = builder_of(iface)->Modified;
  return S_OK;
}

static const IE_IURI_BUILDER_VTBL g_com_builder_vtbl = {
  bld_qi,
  bld_addref,
  bld_release,
  bld_create_simple,
  bld_create_uri,
  bld_create_uri_flags,
  bld_get_iuri,
  bld_set_iuri,
  bld_get_frag,
  bld_get_host,
  bld_get_pass,
  bld_get_path,
  bld_get_port,
  bld_get_query,
  bld_get_scheme,
  bld_get_user,
  bld_set_frag,
  bld_set_host,
  bld_set_pass,
  bld_set_path,
  bld_set_port,
  bld_set_query,
  bld_set_scheme,
  bld_set_user,
  bld_remove_props,
  bld_has_modified,
};

HRESULT WINAPI CreateIUriBuilder(
  IE_IURI *uri,
  DWORD flags,
  DWORD_PTR reserved,
  void **out
) {
  (void)flags;
  (void)reserved;
  if (!out) {
    return E_POINTER;
  }

  *out = nullptr;
  COM_URI_BUILDER *b = HeapAlloc(
      GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*b));
  if (!b) {
    return E_OUTOFMEMORY;
  }

  b->Interface.lpVtbl = &g_com_builder_vtbl;
  b->Refs = 1;

  HRESULT hr = builder_load_uri(b, uri);
  if (FAILED(hr)) {
    bld_release(&b->Interface);
    return hr;
  }

  *out = &b->Interface;
  return S_OK;
}

HRESULT WINAPI PrivateCoInternetCanonicalizeIUri(
  IE_IURI *uri,
  DWORD flags,
  IE_IURI **out,
  DWORD_PTR reserved,
  DWORD priv_flags
) {
  (void)priv_flags;
  if (!out) {
    return E_POINTER;
  }

  *out = nullptr;
  if (!uri) {
    return E_INVALIDARG;
  }

  BSTR text = nullptr;
  HRESULT hr = uri->lpVtbl->GetAbsoluteUri(uri, &text);
  if (hr != S_OK || !text || !*text) {
    IeBstrFree(text);
    text = nullptr;
    hr = uri->lpVtbl->GetRawUri(uri, &text);
  }
  if (FAILED(hr) || !text) {
    IeBstrFree(text);
    return FAILED(hr) ? hr : E_INVALIDARG;
  }

  DWORD create_flags = IE_URI_CREATE_CANONICALIZE;
  if (flags & 0x04000000u) {
    create_flags |= IE_URI_CREATE_NO_CANONICALIZE;
    create_flags &= ~IE_URI_CREATE_CANONICALIZE;
  }

  hr = CreateUri(text, create_flags, reserved, out);
  IeBstrFree(text);
  return hr;
}

HRESULT WINAPI PrivateCoInternetCombineIUri(
  IE_IURI *base,
  IE_IURI *rel,
  DWORD combine_flags,
  IE_IURI **out,
  DWORD_PTR reserved,
  DWORD priv_flags,
  void *base_priv,
  void *rel_priv
) {
  (void)combine_flags;
  (void)priv_flags;
  (void)base_priv;
  (void)rel_priv;

  if (!out) {
    return E_POINTER;
  }

  *out = nullptr;
  if (!base || !rel) {
    return E_INVALIDARG;
  }

  BSTR rel_scheme = nullptr;
  HRESULT rs_hr = rel->lpVtbl->GetSchemeName(rel, &rel_scheme);
  if (rs_hr == S_OK && rel_scheme && *rel_scheme) {
    IeBstrFree(rel_scheme);
    BSTR rel_abs = nullptr;
    HRESULT hr = rel->lpVtbl->GetAbsoluteUri(rel, &rel_abs);
    if (hr != S_OK || !rel_abs || !*rel_abs) {
      IeBstrFree(rel_abs);
      rel_abs = nullptr;
      hr = rel->lpVtbl->GetRawUri(rel, &rel_abs);
    }
    if (SUCCEEDED(hr) && rel_abs) {
      hr = CreateUri(rel_abs, IE_URI_CREATE_CANONICALIZE, reserved, out);
    }
    IeBstrFree(rel_abs);
    return hr;
  }
  IeBstrFree(rel_scheme);

  BSTR base_scheme = nullptr;
  BSTR base_auth = nullptr;
  BSTR base_path = nullptr;
  BSTR base_query = nullptr;
  BSTR rel_raw = nullptr;

  base->lpVtbl->GetSchemeName(base, &base_scheme);
  base->lpVtbl->GetAuthority(base, &base_auth);
  base->lpVtbl->GetPath(base, &base_path);
  base->lpVtbl->GetQuery(base, &base_query);
  rel->lpVtbl->GetRawUri(rel, &rel_raw);

  BUILDER b = {0};
  if (base_scheme && *base_scheme) {
    put_text(&b, base_scheme);
    put_char(&b, L':');
  }

  LPCWSTR r = rel_raw ? rel_raw : L"";
  SIZE_T rlen = wcslen(r);

  if (rlen >= 2 && r[0] == L'/' && r[1] == L'/') {
    put_chars(&b, r, rlen);
  }
  else {
    if (base_auth && *base_auth) {
      put_text(&b, L"//");
      put_text(&b, base_auth);
    }
    if (!rlen) {
      if (base_path) {
        put_text(&b, base_path);
      }
      if (base_query) {
        put_text(&b, base_query);
      }
    }
    else if (r[0] == L'/') {
      put_chars(&b, r, rlen);
    }
    else if (r[0] == L'?') {
      if (base_path) {
        put_text(&b, base_path);
      }
      put_chars(&b, r, rlen);
    }
    else if (r[0] == L'#') {
      if (base_path) {
        put_text(&b, base_path);
      }
      if (base_query) {
        put_text(&b, base_query);
      }
      put_chars(&b, r, rlen);
    }
    else {
      LPCWSTR bp = base_path ? base_path : L"";
      LPCWSTR slash = wcsrchr(bp, L'/');
      if (slash) {
        put_chars(&b, bp, (SIZE_T)(slash - bp) + 1);
      }
      else if (base_auth && *base_auth) {
        put_char(&b, L'/');
      }
      put_chars(&b, r, rlen);
    }
  }

  IeBstrFree(base_scheme);
  IeBstrFree(base_auth);
  IeBstrFree(base_path);
  IeBstrFree(base_query);
  IeBstrFree(rel_raw);

  WCHAR *joined = finish(&b);
  if (!joined) {
    return E_OUTOFMEMORY;
  }

  HRESULT hr = CreateUri(joined, IE_URI_CREATE_CANONICALIZE, reserved, out);
  HeapFree(GetProcessHeap(), 0, joined);
  return hr;
}

static HRESULT copy_parse_out(
  LPCWSTR src,
  LPWSTR dst,
  DWORD cch_dst,
  DWORD *pcch_out
) {
  DWORD len = src ? (DWORD)wcslen(src) : 0;
  if (pcch_out) {
    *pcch_out = len;
  }
  if (!dst || cch_dst <= len) {
    return E_POINTER;
  }
  if (len) {
    memcpy(dst, src, len * sizeof(WCHAR));
  }
  dst[len] = 0;
  return S_OK;
}

HRESULT WINAPI PrivateCoInternetParseIUri(
  IE_IURI *uri,
  DWORD action,
  DWORD flags,
  LPWSTR result,
  DWORD cch_result,
  DWORD *pcch_result,
  DWORD_PTR reserved,
  DWORD priv_flags,
  void *uri_priv
) {
  (void)flags;
  (void)reserved;
  (void)priv_flags;
  (void)uri_priv;

  if (!uri || !result || !cch_result) {
    return E_INVALIDARG;
  }

  result[0] = 0;
  if (pcch_result) {
    *pcch_result = 0;
  }

  BSTR val = nullptr;
  HRESULT hr = S_OK;

  switch (action) {
  case 1:
  case 2:
    hr = uri->lpVtbl->GetAbsoluteUri(uri, &val);
    break;
  case 3:
  case 16: {
    BSTR sch = nullptr;
    BSTR host = nullptr;
    uri->lpVtbl->GetSchemeName(uri, &sch);
    uri->lpVtbl->GetHost(uri, &host);
    BUILDER b = {0};
    if (sch && *sch) {
      put_text(&b, sch);
      put_char(&b, L':');
    }
    if (host && *host) {
      put_text(&b, host);
    }
    IeBstrFree(sch);
    IeBstrFree(host);
    WCHAR *sec = finish(&b);
    if (!sec) {
      return E_OUTOFMEMORY;
    }
    hr = copy_parse_out(sec, result, cch_result, pcch_result);
    HeapFree(GetProcessHeap(), 0, sec);
    return hr;
  }
  case 4: {
    BSTR sch = nullptr;
    BSTR auth = nullptr;
    uri->lpVtbl->GetSchemeName(uri, &sch);
    uri->lpVtbl->GetAuthority(uri, &auth);
    BUILDER b = {0};
    if (sch && *sch) {
      put_text(&b, sch);
      put_text(&b, L"://");
    }
    if (auth && *auth) {
      put_text(&b, auth);
    }
    IeBstrFree(sch);
    IeBstrFree(auth);
    WCHAR *root = finish(&b);
    if (!root) {
      return E_OUTOFMEMORY;
    }
    hr = copy_parse_out(root, result, cch_result, pcch_result);
    HeapFree(GetProcessHeap(), 0, root);
    return hr;
  }
  case 5:
    hr = uri->lpVtbl->GetPropertyBSTR(
      uri, IE_URI_PROP_DISPLAY_URI, &val, IE_URI_DISPLAY_NO_FRAGMENT
    );
    break;
  case 6:
  case 15:
    hr = uri->lpVtbl->GetFragment(uri, &val);
    break;
  case 9:
    hr = uri->lpVtbl->GetPath(uri, &val);
    if (SUCCEEDED(hr) && val) {
      WCHAR *p = val;
      if (p[0] == L'/' && p[1] && p[2] == L':') {
        p++;
      }
      BUILDER pb = {0};
      for (; *p; p++) {
        put_char(&pb, *p == L'/' ? L'\\' : *p);
      }
      IeBstrFree(val);
      WCHAR *dos = finish(&pb);
      if (!dos) {
        return E_OUTOFMEMORY;
      }
      hr = copy_parse_out(dos, result, cch_result, pcch_result);
      HeapFree(GetProcessHeap(), 0, dos);
      return hr;
    }
    break;
  case 12:
  case 14:
    hr = uri->lpVtbl->GetHost(uri, &val);
    break;
  case 13:
    hr = uri->lpVtbl->GetSchemeName(uri, &val);
    break;
  case 17:
    hr = uri->lpVtbl->GetDomain(uri, &val);
    break;
  default:
    hr = uri->lpVtbl->GetAbsoluteUri(uri, &val);
    break;
  }

  if (FAILED(hr)) {
    IeBstrFree(val);
    return hr;
  }

  hr = copy_parse_out(val ? val : L"", result, cch_result, pcch_result);
  IeBstrFree(val);
  return hr;
}
