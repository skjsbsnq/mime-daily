/* Contract test for 17355fde: weak references, Windows interfaces, HTTP/2 ALPN+HPACK+framing+codings+cert retries. */
#include <mime/win32/roapi.h>
#include <mime/win32/winbase.h>
#include <mime/win32/wincrypt.h>
#include <mime/win32/wininet.h>
#include <mime/win32/objbase.h>

#include "batch9c-test-root.h"

static const WCHAR *const fixture_roots[] = {L"server.der"};
static unsigned failures;

static void check(BOOL ok, const char *message)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, message, lstrlenA(message), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static const IID iid_weak_source = {0x00000038, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const IID iid_inspectable = {0xAF86E2E0, 0xB12D, 0x4C6A, {0x9C, 0x5A, 0xD7, 0xAA, 0x65, 0x10, 0x1E, 0x90}};
static const IID iid_closable = {0x30D5A829, 0x7FA4, 0x4026, {0x83, 0xBB, 0xD7, 0x5B, 0xAE, 0x4E, 0xA9, 0x9E}};
static const IID iid_stringable = {0x96369F54, 0x8EB6, 0x48F0, {0xAB, 0xCE, 0xC1, 0xB2, 0x11, 0xE6, 0x27, 0xC3}};
static const IID iid_init_window = {0x3E68D4BD, 0x7135, 0x4D10, {0x80, 0x18, 0x9F, 0xB6, 0xD9, 0xF3, 0x3F, 0xA1}};
static const IID iid_init_core_window = {0x188F20D6, 0x9873, 0x464A, {0xAC, 0xE5, 0x57, 0xE0, 0x10, 0xF4, 0x65, 0xE6}};
static const IID iid_core_window_interop = {0x45D64A29, 0xA63E, 0x4CB6, {0xB4, 0x98, 0x57, 0x81, 0xD2, 0x98, 0xCB, 0x4F}};
static const IID iid_http_client = {0x7FDA1151, 0x3574, 0x4880, {0xA8, 0xBA, 0xE6, 0xB1, 0xE0, 0x06, 0x1F, 0x3D}};
static const IID iid_http_client_factory = {0xC30C4ECA, 0xE3FA, 0x4F99, {0xAF, 0xB4, 0x63, 0xCC, 0x65, 0x00, 0x94, 0x62}};
static const IID iid_http_filter = {0x71C89B09, 0xE131, 0x4B54, {0xA5, 0x3C, 0xEB, 0x43, 0xFF, 0x37, 0xE9, 0xBB}};
static const IID iid_http_filter2 = {0x2EC30013, 0x9427, 0x4900, {0xA0, 0x17, 0xFA, 0x7D, 0xA3, 0xB5, 0xC9, 0xAE}};
static const IID iid_http_string_factory = {0x46649D5B, 0x2E93, 0x48EB, {0x8E, 0x61, 0x19, 0x67, 0x78, 0x78, 0xE5, 0x7F}};
static const IID iid_http_form_factory = {0x43F0138C, 0x2F73, 0x4302, {0xB5, 0xF3, 0xEA, 0xE9, 0x23, 0x8A, 0x5E, 0x01}};
static const IID iid_uri_factory = {0x44A9796F, 0x723E, 0x4FDF, {0xA2, 0x18, 0x03, 0x3E, 0x75, 0xB0, 0xC0, 0x84}};
static const IID iid_async_info = {0x00000036, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

#define SLOT(obj, idx) ((*(void ***)(obj))[idx])

static HSTRING hs(LPCWSTR text)
{
    HSTRING s = nullptr;
    WindowsCreateString(text, lstrlenW(text), &s);
    return s;
}

static void rel(void *obj)
{
    if (obj)
        ((ULONG(STDMETHODCALLTYPE *)(void *))SLOT(obj, 2))(obj);
}

static void *qi(void *obj, const IID *iid)
{
    void *out = nullptr;
    if (obj && SUCCEEDED(((HRESULT(STDMETHODCALLTYPE *)(void *, const IID *, void **))SLOT(obj, 0))(obj, iid, &out)))
        return out;
    return nullptr;
}

static void *activate_default(LPCWSTR name)
{
    HSTRING cls = hs(name);
    IInspectable *inst = nullptr;
    HRESULT hr = RoActivateInstance(cls, &inst);
    WindowsDeleteString(cls);
    return SUCCEEDED(hr) ? inst : nullptr;
}

static void *get_factory(LPCWSTR name, const IID *iid)
{
    HSTRING cls = hs(name);
    void *f = nullptr;
    HRESULT hr = RoGetActivationFactory(cls, iid, &f);
    WindowsDeleteString(cls);
    return SUCCEEDED(hr) ? f : nullptr;
}

static void *make_uri(LPCWSTR url)
{
    void *f = get_factory(L"Windows.Foundation.Uri", &iid_uri_factory);
    if (!f)
        return nullptr;
    HSTRING s = hs(url);
    void *uri = nullptr;
    ((HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, void **))SLOT(f, 6))(f, s, &uri);
    WindowsDeleteString(s);
    rel(f);
    return uri;
}

static HRESULT wait_op(void *op)
{
    void *info = qi(op, &iid_async_info);
    if (!info)
        return E_NOINTERFACE;
    UINT32 status = 0;
    for (int i = 0; i < 600; i++) {
        if (FAILED(((HRESULT(STDMETHODCALLTYPE *)(void *, UINT32 *))SLOT(info, 7))(info, &status)))
            break;
        if (status != 0)
            break;
        Sleep(15);
    }
    HRESULT err = E_FAIL;
    if (status == 1)
        err = S_OK;
    else if (status == 3)
        ((HRESULT(STDMETHODCALLTYPE *)(void *, HRESULT *))SLOT(info, 8))(info, &err);
    else if (status == 2)
        err = HRESULT_FROM_WIN32(ERROR_CANCELLED);
    rel(info);
    return err;
}

/* Mock ICoreWindowInterop for IInitializeWithCoreWindow */
typedef struct {
    const void *Vtbl;
    LONG Refs;
    HWND Window;
} MOCK_CORE_WINDOW;

static HRESULT STDMETHODCALLTYPE mock_cw_qi(void *This, const IID *iid, void **out)
{
    if (!memcmp(iid, &iid_core_window_interop, sizeof(IID))) {
        InterlockedIncrement(&((MOCK_CORE_WINDOW *)This)->Refs);
        *out = This;
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE mock_cw_addref(void *This) { return InterlockedIncrement(&((MOCK_CORE_WINDOW *)This)->Refs); }
static ULONG STDMETHODCALLTYPE mock_cw_release(void *This) { return InterlockedDecrement(&((MOCK_CORE_WINDOW *)This)->Refs); }
static HRESULT STDMETHODCALLTYPE mock_cw_hwnd(void *This, HWND *out)
{
    *out = ((MOCK_CORE_WINDOW *)This)->Window;
    return S_OK;
}
static const void *const mock_cw_vtbl[] = {mock_cw_qi, mock_cw_addref, mock_cw_release, mock_cw_hwnd};

/* Mock IIterable<IKeyValuePair<String,String>> that refuses QI for IIterable (proving form_create takes it directly) */
typedef struct {
    const void *Vtbl;
    LONG Refs;
} MOCK_ITER;
static HRESULT STDMETHODCALLTYPE mock_it_qi(void *This, const IID *iid, void **out) { *out = nullptr; return E_NOINTERFACE; }
static ULONG STDMETHODCALLTYPE mock_it_addref(void *This) { return InterlockedIncrement(&((MOCK_ITER *)This)->Refs); }
static ULONG STDMETHODCALLTYPE mock_it_release(void *This) { return InterlockedDecrement(&((MOCK_ITER *)This)->Refs); }
static HRESULT STDMETHODCALLTYPE mock_it_has(void *This, BOOLEAN *out) { *out = FALSE; return S_OK; }
static HRESULT STDMETHODCALLTYPE mock_it_next(void *This, BOOLEAN *out) { *out = FALSE; return S_OK; }
static HRESULT STDMETHODCALLTYPE mock_it_cur(void *This, void **out) { *out = nullptr; return E_BOUNDS; }
static const void *const mock_iterator_vtbl[] = {
    mock_it_qi, mock_it_addref, mock_it_release, nullptr, nullptr, nullptr, mock_it_cur, mock_it_has, mock_it_next};
static MOCK_ITER g_empty_iterator = {mock_iterator_vtbl, 1};

static HRESULT STDMETHODCALLTYPE mock_iter_first(void *This, void **out)
{
    g_empty_iterator.Refs++;
    *out = &g_empty_iterator;
    return S_OK;
}
static const void *const mock_iterable_vtbl[] = {
    mock_it_qi, mock_it_addref, mock_it_release, nullptr, nullptr, nullptr, mock_iter_first};

static BOOL test_weak_and_interfaces(void)
{
    void *client = activate_default(L"Windows.Web.Http.HttpClient");
    if (!client)
        return FALSE;
    void *ws = qi(client, &iid_weak_source);
    void *weak = nullptr;
    BOOL ok = ws && SUCCEEDED(((HRESULT(STDMETHODCALLTYPE *)(void *, void **))SLOT(ws, 3))(ws, &weak)) && weak;
    void *resolved = nullptr;
    if (ok) {
        ok = SUCCEEDED(((HRESULT(STDMETHODCALLTYPE *)(void *, const IID *, void **))SLOT(weak, 3))(
                 weak, &iid_inspectable, &resolved)) &&
             resolved != nullptr;
        rel(resolved);
    }
    /* Check GetIids on HttpClient: 6 interfaces, IWeakReferenceSource at index 1 */
    ULONG count = 0;
    IID *iids = nullptr;
    if (ok) {
        ok = SUCCEEDED(((HRESULT(STDMETHODCALLTYPE *)(void *, ULONG *, IID **))SLOT(client, 3))(client, &count, &iids)) &&
             count == 6 && !memcmp(&iids[0], &iid_http_client, sizeof(IID)) &&
             !memcmp(&iids[1], &iid_weak_source, sizeof(IID)) &&
             !memcmp(&iids[4], &iid_stringable, sizeof(IID)) &&
             !memcmp(&iids[5], &iid_closable, sizeof(IID));
        CoTaskMemFree(iids);
    }
    rel(ws);
    rel(client);
    /* Now client is destroyed; weak reference must resolve to nullptr */
    if (ok) {
        resolved = (void *)1;
        ok = SUCCEEDED(((HRESULT(STDMETHODCALLTYPE *)(void *, const IID *, void **))SLOT(weak, 3))(
                 weak, &iid_inspectable, &resolved)) &&
             resolved == nullptr;
    }
    rel(weak);
    check(ok, "HttpClient IWeakReferenceSource lifecycle and Windows GetIids order");

    /* HttpBaseProtocolFilter interfaces + IInitializeWithWindow / IInitializeWithCoreWindow */
    void *filter = activate_default(L"Windows.Web.Http.Filters.HttpBaseProtocolFilter");
    BOOL fok = filter != nullptr;
    if (fok) {
        count = 0;
        iids = nullptr;
        /* 9 inspectable IIDs (IInitializeWithWindow is hidden via bit 9) */
        fok = SUCCEEDED(((HRESULT(STDMETHODCALLTYPE *)(void *, ULONG *, IID **))SLOT(filter, 3))(filter, &count, &iids)) &&
              count == 9 && !memcmp(&iids[0], &iid_http_filter, sizeof(IID)) &&
              !memcmp(&iids[1], &iid_weak_source, sizeof(IID)) &&
              !memcmp(&iids[7], &iid_init_core_window, sizeof(IID)) &&
              !memcmp(&iids[8], &iid_closable, sizeof(IID));
        CoTaskMemFree(iids);
        void *iw = qi(filter, &iid_init_window);
        void *icw = qi(filter, &iid_init_core_window);
        void *cl = qi(filter, &iid_closable);
        MOCK_CORE_WINDOW mcw = {mock_cw_vtbl, 1, (HWND)(ULONG_PTR)0x1234};
        fok = fok && iw && icw && cl &&
              ((HRESULT(STDMETHODCALLTYPE *)(void *, HWND))SLOT(iw, 3))(iw, nullptr) == E_HANDLE &&
              SUCCEEDED(((HRESULT(STDMETHODCALLTYPE *)(void *, HWND))SLOT(iw, 3))(iw, (HWND)(ULONG_PTR)0x1234)) &&
              ((HRESULT(STDMETHODCALLTYPE *)(void *, void *))SLOT(icw, 6))(icw, nullptr) == E_POINTER &&
              SUCCEEDED(((HRESULT(STDMETHODCALLTYPE *)(void *, void *))SLOT(icw, 6))(icw, &mcw)) &&
              SUCCEEDED(((HRESULT(STDMETHODCALLTYPE *)(void *))SLOT(cl, 6))(cl)) &&
              ((HRESULT(STDMETHODCALLTYPE *)(void *, HWND))SLOT(iw, 3))(iw, (HWND)(ULONG_PTR)0x1234) == (HRESULT)0x80000013L &&
              ((HRESULT(STDMETHODCALLTYPE *)(void *, void *))SLOT(icw, 6))(icw, &mcw) == (HRESULT)0x80000013L;
        rel(cl);
        rel(icw);
        rel(iw);
        rel(filter);
    }
    check(fok, "HttpBaseProtocolFilter GetIids, IInitializeWithWindow, IInitializeWithCoreWindow, and RO_E_CLOSED");

    /* HttpFormUrlEncodedContent takes declared IIterable without QI */
    void *ff = get_factory(L"Windows.Web.Http.HttpFormUrlEncodedContent", &iid_http_form_factory);
    MOCK_ITER miter = {mock_iterable_vtbl, 1};
    void *form = nullptr;
    BOOL form_ok = ff && SUCCEEDED(((HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))SLOT(ff, 6))(ff, &miter, &form)) &&
                   form != nullptr;
    if (form_ok) {
        void *fws = qi(form, &iid_weak_source);
        form_ok = fws != nullptr;
        rel(fws);
    }
    rel(form);
    rel(ff);
    check(form_ok, "HttpFormUrlEncodedContent accepts declared IIterable without QI and supports weak ref");
    return ok && fok && form_ok;
}

static void *make_client_with_filter(void *filter)
{
    void *cf = get_factory(L"Windows.Web.Http.HttpClient", &iid_http_client_factory);
    if (!cf)
        return nullptr;
    void *client = nullptr;
    ((HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))SLOT(cf, 6))(cf, filter, &client);
    rel(cf);
    return client;
}

static BOOL http_get(void *client, LPCWSTR url, INT32 *out_version, DWORD *out_status, char *body, DWORD body_cap,
                     DWORD *body_len)
{
    void *uri = make_uri(url);
    if (!uri)
        return FALSE;
    void *op = nullptr;
    HRESULT hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))SLOT(client, 7))(client, uri, &op);
    rel(uri);
    if (FAILED(hr) || !op)
        return FALSE;
    hr = wait_op(op);
    void *resp = nullptr;
    if (SUCCEEDED(hr))
        hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, void **))SLOT(op, 10))(op, &resp);
    rel(op);
    if (FAILED(hr) || !resp)
        return FALSE;
    INT32 ver = 0;
    UINT32 status = 0;
    ((HRESULT(STDMETHODCALLTYPE *)(void *, INT32 *))SLOT(resp, 18))(resp, &ver);
    ((HRESULT(STDMETHODCALLTYPE *)(void *, UINT32 *))SLOT(resp, 16))(resp, &status);
    if (out_version)
        *out_version = ver;
    if (out_status)
        *out_status = status;
    void *content = nullptr;
    BOOL ok = SUCCEEDED(((HRESULT(STDMETHODCALLTYPE *)(void *, void **))SLOT(resp, 6))(resp, &content)) && content;
    if (ok && body && body_cap) {
        void *sop = nullptr;
        ok = SUCCEEDED(((HRESULT(STDMETHODCALLTYPE *)(void *, void **))SLOT(content, 10))(content, &sop)) && sop &&
             SUCCEEDED(wait_op(sop));
        HSTRING text = nullptr;
        if (ok)
            ok = SUCCEEDED(((HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING *))SLOT(sop, 10))(sop, &text)) && text;
        rel(sop);
        if (ok) {
            UINT32 wlen = 0;
            LPCWSTR w = WindowsGetStringRawBuffer(text, &wlen);
            int n = WideCharToMultiByte(CP_UTF8, 0, w, (int)wlen, body, (int)body_cap - 1, nullptr, nullptr);
            if (n < 0)
                n = 0;
            body[n] = 0;
            if (body_len)
                *body_len = (DWORD)n;
            WindowsDeleteString(text);
        }
    }
    rel(content);
    rel(resp);
    return ok;
}

static BOOL http_post(void *client, LPCWSTR url, LPCWSTR payload, INT32 *out_version, char *body, DWORD body_cap)
{
    void *uri = make_uri(url);
    void *sf = get_factory(L"Windows.Web.Http.HttpStringContent", &iid_http_string_factory);
    if (!uri || !sf) {
        rel(uri);
        rel(sf);
        return FALSE;
    }
    HSTRING ps = hs(payload);
    void *sc = nullptr;
    HRESULT hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, void **))SLOT(sf, 6))(sf, ps, &sc);
    WindowsDeleteString(ps);
    rel(sf);
    if (FAILED(hr) || !sc) {
        rel(uri);
        return FALSE;
    }
    void *op = nullptr;
    hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, void *, void *, void **))SLOT(client, 12))(client, uri, sc, &op);
    rel(sc);
    rel(uri);
    if (FAILED(hr) || !op)
        return FALSE;
    hr = wait_op(op);
    void *resp = nullptr;
    if (SUCCEEDED(hr))
        hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, void **))SLOT(op, 10))(op, &resp);
    rel(op);
    if (FAILED(hr) || !resp)
        return FALSE;
    INT32 ver = 0;
    ((HRESULT(STDMETHODCALLTYPE *)(void *, INT32 *))SLOT(resp, 18))(resp, &ver);
    if (out_version)
        *out_version = ver;
    void *content = nullptr;
    BOOL ok = SUCCEEDED(((HRESULT(STDMETHODCALLTYPE *)(void *, void **))SLOT(resp, 6))(resp, &content)) && content;
    if (ok) {
        void *sop = nullptr;
        ok = SUCCEEDED(((HRESULT(STDMETHODCALLTYPE *)(void *, void **))SLOT(content, 10))(content, &sop)) && sop &&
             SUCCEEDED(wait_op(sop));
        HSTRING text = nullptr;
        if (ok)
            ok = SUCCEEDED(((HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING *))SLOT(sop, 10))(sop, &text)) && text;
        rel(sop);
        if (ok) {
            UINT32 wlen = 0;
            LPCWSTR w = WindowsGetStringRawBuffer(text, &wlen);
            int n = WideCharToMultiByte(CP_UTF8, 0, w, (int)wlen, body, (int)body_cap - 1, nullptr, nullptr);
            if (n < 0)
                n = 0;
            body[n] = 0;
            WindowsDeleteString(text);
        }
    }
    rel(content);
    rel(resp);
    return ok;
}

static void add_ignorable(void *filter, INT32 err)
{
    void *vec = nullptr;
    /* get_ignorable is slot 16 of IHttpBaseProtocolFilter (6 inspectable + 10 = 16) */
    if (SUCCEEDED(((HRESULT(STDMETHODCALLTYPE *)(void *, void **))SLOT(filter, 16))(filter, &vec)) && vec) {
        /* IVector::Append is slot 13 (6 inspectable + 7) */
        ((HRESULT(STDMETHODCALLTYPE *)(void *, INT32))SLOT(vec, 13))(vec, err);
        rel(vec);
    }
}

static void test_wininet_h2_direct(void)
{
    HINTERNET ses = InternetOpenW(L"MimeH2Test", INTERNET_OPEN_TYPE_DIRECT, nullptr, nullptr, 0);
    DWORD proto = HTTP_PROTOCOL_FLAG_HTTP2, got_proto = 0, len = sizeof(got_proto);
    BOOL set_ok = ses && InternetSetOptionW(ses, INTERNET_OPTION_ENABLE_HTTP_PROTOCOL, &proto, sizeof(proto)) &&
                  InternetQueryOptionW(ses, INTERNET_OPTION_ENABLE_HTTP_PROTOCOL, &got_proto, &len) &&
                  got_proto == HTTP_PROTOCOL_FLAG_HTTP2;
    check(set_ok, "WinINet INTERNET_OPTION_ENABLE_HTTP_PROTOCOL set/query");

    HINTERNET conn = ses ? InternetConnectW(ses, L"localhost", 18452, nullptr, nullptr, INTERNET_SERVICE_HTTP, 0, 0) : nullptr;
    HINTERNET req = conn ? HttpOpenRequestW(conn, L"GET", L"/h2-echo", nullptr, nullptr, nullptr,
                                            INTERNET_FLAG_SECURE | INTERNET_FLAG_NO_CACHE_WRITE, 0) : nullptr;
    BOOL sent = req && HttpSendRequestW(req, nullptr, 0, nullptr, 0);
    DWORD used = 0, status = 0, slen = sizeof(status), ulen = sizeof(used);
    WCHAR ver[32] = {};
    DWORD vlen = sizeof(ver);
    WCHAR hdr[128] = L"x-h2-shared";
    DWORD hlen = sizeof(hdr);
    char body[256] = {};
    DWORD read = 0;
    BOOL direct_ok = sent &&
                     HttpQueryInfoW(req, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &status, &slen, nullptr) &&
                     status == 200 &&
                     HttpQueryInfoW(req, HTTP_QUERY_VERSION, ver, &vlen, nullptr) && !lstrcmpW(ver, L"HTTP/2.0") &&
                     InternetQueryOptionW(req, INTERNET_OPTION_HTTP_PROTOCOL_USED, &used, &ulen) &&
                     used == HTTP_PROTOCOL_FLAG_HTTP2 &&
                     HttpQueryInfoW(req, HTTP_QUERY_CUSTOM, hdr, &hlen, nullptr) &&
                     !lstrcmpW(hdr, L"hpack-dynamic-reuse-value") &&
                     InternetReadFile(req, body, sizeof(body) - 1, &read) && read > 6 && !memcmp(body, "h2-ok:", 6);
    check(direct_ok, "WinINet direct ALPN h2 request, HTTP/2.0 version, PROTOCOL_USED, and Huffman header decode");
    if (req) InternetCloseHandle(req);
    if (conn) InternetCloseHandle(conn);
    if (ses) InternetCloseHandle(ses);

    /* Without HTTP_PROTOCOL_FLAG_HTTP2: h2-only port 18452 MUST fail, dual-ALPN port 18453 MUST use HTTP/1.1 */
    HINTERNET ses1 = InternetOpenW(L"MimeH1Test", INTERNET_OPEN_TYPE_DIRECT, nullptr, nullptr, 0);
    HINTERNET c1 = ses1 ? InternetConnectW(ses1, L"localhost", 18452, nullptr, nullptr, INTERNET_SERVICE_HTTP, 0, 0) : nullptr;
    HINTERNET r1 = c1 ? HttpOpenRequestW(c1, L"GET", L"/h2-echo", nullptr, nullptr, nullptr,
                                         INTERNET_FLAG_SECURE | INTERNET_FLAG_NO_CACHE_WRITE, 0) : nullptr;
    check(r1 && !HttpSendRequestW(r1, nullptr, 0, nullptr, 0), "WinINet without HTTP2 flag rejected by h2-only server");
    if (r1) InternetCloseHandle(r1);
    if (c1) InternetCloseHandle(c1);

    HINTERNET c2 = ses1 ? InternetConnectW(ses1, L"localhost", 18453, nullptr, nullptr, INTERNET_SERVICE_HTTP, 0, 0) : nullptr;
    HINTERNET r2 = c2 ? HttpOpenRequestW(c2, L"GET", L"/proto", nullptr, nullptr, nullptr,
                                         INTERNET_FLAG_SECURE | INTERNET_FLAG_NO_CACHE_WRITE, 0) : nullptr;
    used = 99; ulen = sizeof(used);
    memset(body, 0, sizeof(body));
    read = 0;
    BOOL h1_ok = r2 && HttpSendRequestW(r2, nullptr, 0, nullptr, 0) &&
                 InternetQueryOptionW(r2, INTERNET_OPTION_HTTP_PROTOCOL_USED, &used, &ulen) && used == 0 &&
                 InternetReadFile(r2, body, sizeof(body) - 1, &read) && !lstrcmpA(body, "proto=http1.1");
    check(h1_ok, "WinINet without HTTP2 flag negotiates HTTP/1.1 on dual-ALPN server");
    if (r2) InternetCloseHandle(r2);
    if (c2) InternetCloseHandle(c2);
    if (ses1) InternetCloseHandle(ses1);
}

void mainCRTStartup(void)
{
    run_root_helper(ARRAYSIZE(fixture_roots));
    RoInitialize(RO_INIT_MULTITHREADED);

    /* 1. Weak references and Windows interfaces */
    test_weak_and_interfaces();

    /* 2. Certificate error retry over HTTP/2 BEFORE installing server.der into ROOT */
    {
        void *f_strict = activate_default(L"Windows.Web.Http.Filters.HttpBaseProtocolFilter");
        void *c_strict = make_client_with_filter(f_strict);
        char b[256] = {};
        check(c_strict && !http_get(c_strict, L"https://localhost:18452/h2-echo", nullptr, nullptr, b, sizeof(b), nullptr),
              "HTTP/2 untrusted server rejected without IgnorableServerCertificateErrors");
        rel(c_strict);
        rel(f_strict);

        void *f_retry = activate_default(L"Windows.Web.Http.Filters.HttpBaseProtocolFilter");
        /* ChainValidationResult::Untrusted = 1 */
        add_ignorable(f_retry, 1);
        void *c_retry = make_client_with_filter(f_retry);
        INT32 ver = 0;
        DWORD st = 0;
        memset(b, 0, sizeof(b));
        check(c_retry && http_get(c_retry, L"https://localhost:18452/h2-echo", &ver, &st, b, sizeof(b), nullptr) &&
                  st == 200 && ver == 3 && !memcmp(b, "h2-ok:", 6),
              "HTTP/2 certificate retry succeeds when IgnorableServerCertificateErrors has Untrusted");
        rel(c_retry);
        rel(f_retry);

        void *f_cn = activate_default(L"Windows.Web.Http.Filters.HttpBaseProtocolFilter");
        /* Untrusted = 1, InvalidName = 7 */
        add_ignorable(f_cn, 1);
        add_ignorable(f_cn, 7);
        void *c_cn = make_client_with_filter(f_cn);
        ver = 0; st = 0;
        memset(b, 0, sizeof(b));
        check(c_cn && http_get(c_cn, L"https://127.0.0.1:18452/h2-echo", &ver, &st, b, sizeof(b), nullptr) &&
                  st == 200 && ver == 3 && !memcmp(b, "h2-ok:", 6),
              "HTTP/2 certificate retry succeeds for Untrusted + InvalidName CN mismatch");
        rel(c_cn);
        rel(f_cn);
    }

    BOOL added = fixture_root(0, TRUE);
    check(added, "install controlled test root for HTTP/2 suite");

    /* 3. Direct WinINet HTTP/2 contract */
    test_wininet_h2_direct();

    /* 4. Windows.Web.Http HttpClient full HTTP/2 matrix */
    void *f2 = activate_default(L"Windows.Web.Http.Filters.HttpBaseProtocolFilter");
    void *c2 = make_client_with_filter(f2);
    char buf[256] = {};
    INT32 ver = 0;
    DWORD st = 0;
    check(c2 && http_get(c2, L"https://localhost:18452/h2-echo", &ver, &st, buf, sizeof(buf), nullptr) &&
              st == 200 && ver == 3 && strstr(buf, "gzip") && strstr(buf, "deflate"),
          "HttpClient default MaxVersion=Http20 speaks h2 and sends Accept-Encoding: gzip, deflate");

    memset(buf, 0, sizeof(buf));
    ver = 0;
    check(c2 && http_get(c2, L"https://localhost:18452/h2-gzip", &ver, &st, buf, sizeof(buf), nullptr) &&
              st == 200 && ver == 3 && !lstrcmpA(buf, "h2-gzip-decoded-ok"),
          "HttpClient automatic gzip decompression over HTTP/2");

    memset(buf, 0, sizeof(buf));
    ver = 0;
    check(c2 && http_get(c2, L"https://localhost:18452/h2-deflate", &ver, &st, buf, sizeof(buf), nullptr) &&
              st == 200 && ver == 3 && !lstrcmpA(buf, "h2-deflate-decoded-ok"),
          "HttpClient automatic deflate decompression over HTTP/2");

    memset(buf, 0, sizeof(buf));
    ver = 0;
    check(c2 && http_post(c2, L"https://localhost:18452/h2-post", L"hello-http2-frame-body", &ver, buf, sizeof(buf)) &&
              ver == 3 && !lstrcmpA(buf, "post:22:hello-http2-frame-body"),
          "HttpClient POST body sent in HTTP/2 DATA frames");

    /* Large 100KB response exercising CONTINUATION + PING ACK + WINDOW_UPDATE */
    char *big = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 100016);
    DWORD big_len = 0;
    ver = 0; st = 0;
    BOOL big_ok = big && c2 && http_get(c2, L"https://localhost:18452/h2-large", &ver, &st, big, 100016, &big_len) &&
                  st == 200 && ver == 3 && big_len == 100000 && !memcmp(big, "0123456789abcdef", 16) &&
                  !memcmp(big + 99984, "0123456789abcdef", 16);
    check(big_ok, "HttpClient HTTP/2 100KB body with CONTINUATION, PING ACK, and WINDOW_UPDATE");
    HeapFree(GetProcessHeap(), 0, big);

    /* Connection pooling & incrementing odd stream IDs + dynamic HPACK reuse */
    char r1[64] = {}, r2[64] = {};
    BOOL reuse_ok = c2 && http_get(c2, L"https://localhost:18452/h2-reuse", &ver, &st, r1, sizeof(r1), nullptr) &&
                    http_get(c2, L"https://localhost:18452/h2-reuse", &ver, &st, r2, sizeof(r2), nullptr) &&
                    !memcmp(r1, "stream=", 7) && !memcmp(r2, "stream=", 7);
    if (reuse_ok) {
        int s1 = 0, s2 = 0;
        for (const char *q = r1 + 7; *q >= '0' && *q <= '9'; q++) s1 = s1 * 10 + (*q - '0');
        for (const char *q = r2 + 7; *q >= '0' && *q <= '9'; q++) s2 = s2 * 10 + (*q - '0');
        reuse_ok = (s1 > 0) && (s1 % 2 == 1) && (s2 == s1 + 2);
    }
    check(reuse_ok, "HttpClient HTTP/2 pooled connection increments odd stream IDs and reuses HPACK dynamic table");
    rel(c2);
    rel(f2);

    /* 5. MaxVersion = Http11 (2): dual-ALPN negotiates HTTP/1.1, h2-only fails */
    void *f1 = activate_default(L"Windows.Web.Http.Filters.HttpBaseProtocolFilter");
    void *f1_2 = qi(f1, &iid_http_filter2);
    if (f1_2) {
        /* put_MaxVersion is slot 7 (6 inspectable + 1) */
        ((HRESULT(STDMETHODCALLTYPE *)(void *, INT32))SLOT(f1_2, 7))(f1_2, 2);
        rel(f1_2);
    }
    void *c1 = make_client_with_filter(f1);
    memset(buf, 0, sizeof(buf));
    ver = 0; st = 0;
    check(c1 && http_get(c1, L"https://localhost:18453/proto", &ver, &st, buf, sizeof(buf), nullptr) &&
              st == 200 && ver == 2 && !lstrcmpA(buf, "proto=http1.1"),
          "HttpClient MaxVersion=Http11 negotiates HTTP/1.1 on dual-ALPN server");
    check(c1 && !http_get(c1, L"https://localhost:18452/h2-echo", &ver, &st, buf, sizeof(buf), nullptr),
          "HttpClient MaxVersion=Http11 rejected by h2-only server");
    rel(c1);
    rel(f1);

    if (added && !fixture_root(0, FALSE))
        failures++;
    RoUninitialize();
    check(!failures, "BATCH9C HTTP2 CONTRACT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
