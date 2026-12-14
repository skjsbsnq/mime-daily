/* verify WinHTTP auto-proxy script download coalescing, positive/negative caching, and reset. */
#include <mime/win32/winsock2.h>
#include <mime/win32/ws2tcpip.h>
#include <mime/win32/winhttp.h>
#include <mime/win32/winbase.h>

static unsigned failures;

static void write_str(const char *s)
{
    DWORD n = 0, w;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, nullptr);
}

static void check(BOOL ok, const char *s)
{
    write_str(ok ? "PASS " : "FAIL ");
    write_str(s);
    write_str("\r\n");
    failures += !ok;
}

static SOCKET g_listen = INVALID_SOCKET;
static volatile LONG g_stop;
static volatile LONG g_fail_hits;
static volatile LONG g_good_hits;
static volatile LONG g_path_hits;

static BOOL starts_with(const char *text, const char *prefix)
{
    for (; *prefix; text++, prefix++)
        if (*text != *prefix)
            return FALSE;
    return TRUE;
}

static void reply_http(SOCKET c, const char *status, const char *body)
{
    char response[512];
    int n = 0, len = 0;
    for (const char *p = status; *p; p++)
        response[n++] = *p;
    static const char head[] = "\r\nContent-Length: ";
    for (const char *p = head; *p; p++)
        response[n++] = *p;
    for (const char *p = body; *p; p++)
        len++;
    char digits[12];
    int dn = 0;
    do
        digits[dn++] = (char)('0' + len % 10);
    while (len /= 10);
    while (dn > 0)
        response[n++] = digits[--dn];
    static const char tail[] = "\r\nConnection: close\r\n\r\n";
    for (const char *p = tail; *p; p++)
        response[n++] = *p;
    for (const char *p = body; *p; p++)
        response[n++] = *p;
    send(c, response, n, 0);
}

static DWORD WINAPI server_thread(LPVOID param)
{
    (void)param;
    while (!InterlockedCompareExchange(&g_stop, 0, 0)) {
        SOCKET c = accept(g_listen, nullptr, nullptr);
        if (c == INVALID_SOCKET)
            break;
        char buf[1024];
        int n = recv(c, buf, sizeof(buf) - 1, 0);
        if (n > 0) {
            buf[n] = 0;
            if (starts_with(buf, "GET /service/settings/v3/?brand=doubaowork HTTP/1.1\r\n")) {
                InterlockedIncrement(&g_path_hits);
                reply_http(c, "HTTP/1.1 200 OK", "{\"path\":\"ok\"}");
            } else {
                BOOL is_good = FALSE;
                for (int i = 0; i + 8 <= n; i++) {
                    if (buf[i] == 'g' && buf[i + 1] == 'o' && buf[i + 2] == 'o' && buf[i + 3] == 'd' &&
                        buf[i + 4] == '.' && buf[i + 5] == 'p' && buf[i + 6] == 'a' && buf[i + 7] == 'c') {
                        is_good = TRUE;
                        break;
                    }
                }
                if (is_good) {
                    InterlockedIncrement(&g_good_hits);
                    Sleep(150);
                    static const char resp[] =
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: application/x-ns-proxy-autoconfig\r\n"
                        "Content-Length: 64\r\n"
                        "Connection: close\r\n\r\n"
                        "function FindProxyForURL(u,h){ return \"PROXY 127.0.0.1:8080\"; }\n";
                    send(c, resp, (int)(sizeof(resp) - 1), 0);
                } else {
                    InterlockedIncrement(&g_fail_hits);
                    Sleep(150);
                    static const char resp[] =
                        "HTTP/1.1 400 Bad Request\r\n"
                        "Content-Length: 0\r\n"
                        "Connection: close\r\n\r\n";
                    send(c, resp, (int)(sizeof(resp) - 1), 0);
                }
            }
        }
        closesocket(c);
    }
    return 0;
}

typedef struct {
    HINTERNET session;
    LPCWSTR pac_url;
    HANDLE go;
    BOOL ok;
    DWORD err;
    DWORD access;
    BOOL proxy_match;
} WORKER_CTX;

static BOOL wcs_eq(LPCWSTR a, LPCWSTR b)
{
    if (!a || !b)
        return FALSE;
    while (*a && *b) {
        if (*a++ != *b++)
            return FALSE;
    }
    return *a == 0 && *b == 0;
}

static DWORD WINAPI resolve_worker(LPVOID param)
{
    WORKER_CTX *ctx = (WORKER_CTX *)param;
    WaitForSingleObject(ctx->go, INFINITE);
    WINHTTP_AUTOPROXY_OPTIONS opts;
    memset(&opts, 0, sizeof(opts));
    opts.dwFlags = WINHTTP_AUTOPROXY_CONFIG_URL;
    opts.lpszAutoConfigUrl = ctx->pac_url;
    WINHTTP_PROXY_INFO info;
    memset(&info, 0, sizeof(info));
    ctx->ok = WinHttpGetProxyForUrl(ctx->session, L"https://example.com/", &opts, &info);
    ctx->err = ctx->ok ? ERROR_SUCCESS : GetLastError();
    ctx->access = info.dwAccessType;
    ctx->proxy_match = info.lpszProxy && wcs_eq(info.lpszProxy, L"127.0.0.1:8080");
    if (info.lpszProxy)
        GlobalFree(info.lpszProxy);
    if (info.lpszProxyBypass)
        GlobalFree(info.lpszProxyBypass);
    return 0;
}

static void format_url(WCHAR *out, USHORT port, LPCWSTR path)
{
    static const WCHAR prefix[] = L"http://127.0.0.1:";
    int idx = 0;
    for (int i = 0; prefix[i]; i++)
        out[idx++] = prefix[i];
    WCHAR digits[8];
    int dn = 0;
    unsigned v = port;
    do {
        digits[dn++] = (WCHAR)('0' + (v % 10));
        v /= 10;
    } while (v);
    while (dn > 0)
        out[idx++] = digits[--dn];
    for (int i = 0; path[i]; i++)
        out[idx++] = path[i];
    out[idx] = 0;
}

void mainCRTStartup(void)
{
    WSADATA wsa;
    check(WSAStartup(MAKEWORD(2, 2), &wsa) == 0, "WSAStartup");

    g_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    check(g_listen != INVALID_SOCKET, "listen socket");

    SOCKADDR_IN addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.S_un.S_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    check(bind(g_listen, (SOCKADDR *)&addr, sizeof(addr)) == 0, "bind loopback");
    check(listen(g_listen, 16) == 0, "listen loopback");

    int alen = sizeof(addr);
    check(getsockname(g_listen, (SOCKADDR *)&addr, &alen) == 0, "getsockname");
    USHORT port = ntohs(addr.sin_port);
    check(port != 0, "ephemeral port assigned");

    HANDLE srv = CreateThread(nullptr, 0, server_thread, nullptr, 0, nullptr);
    check(srv != nullptr, "server thread started");

    HINTERNET session = WinHttpOpen(L"mime-test", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
    check(session != nullptr, "WinHttpOpen");

    WCHAR fail_url[128], good_url[128];
    format_url(fail_url, port, L"/fail.pac");
    format_url(good_url, port, L"/good.pac");

    /* 1. 4 concurrent calls to failing PAC URL must coalesce to 1 HTTP request. */
    HANDLE go1 = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    WORKER_CTX w1[4];
    HANDLE t1[4];
    for (int i = 0; i < 4; i++) {
        memset(&w1[i], 0, sizeof(w1[i]));
        w1[i].session = session;
        w1[i].pac_url = fail_url;
        w1[i].go = go1;
        t1[i] = CreateThread(nullptr, 0, resolve_worker, &w1[i], 0, nullptr);
    }
    Sleep(30);
    SetEvent(go1);
    WaitForMultipleObjects(4, t1, TRUE, 10000);
    for (int i = 0; i < 4; i++)
        CloseHandle(t1[i]);
    CloseHandle(go1);

    BOOL all_fail_err = TRUE;
    for (int i = 0; i < 4; i++) {
        if (w1[i].ok || w1[i].err != ERROR_WINHTTP_UNABLE_TO_DOWNLOAD_SCRIPT)
            all_fail_err = FALSE;
    }
    check(all_fail_err, "4 concurrent failing PAC lookups return ERROR_WINHTTP_UNABLE_TO_DOWNLOAD_SCRIPT");
    check(g_fail_hits == 1, "4 concurrent failing PAC lookups coalesced into 1 download");

    /* 2. Subsequent calls hit negative cache quickly without hitting server. */
    ULONGLONG t0 = GetTickCount64();
    BOOL seq_fail_ok = TRUE;
    for (int i = 0; i < 4; i++) {
        WINHTTP_AUTOPROXY_OPTIONS opts;
        memset(&opts, 0, sizeof(opts));
        opts.dwFlags = WINHTTP_AUTOPROXY_CONFIG_URL;
        opts.lpszAutoConfigUrl = fail_url;
        WINHTTP_PROXY_INFO info;
        memset(&info, 0, sizeof(info));
        BOOL ok = WinHttpGetProxyForUrl(session, L"https://example.com/", &opts, &info);
        if (ok || GetLastError() != ERROR_WINHTTP_UNABLE_TO_DOWNLOAD_SCRIPT)
            seq_fail_ok = FALSE;
    }
    ULONGLONG dt_neg = GetTickCount64() - t0;
    check(seq_fail_ok, "cached failing PAC lookups return ERROR_WINHTTP_UNABLE_TO_DOWNLOAD_SCRIPT");
    check(g_fail_hits == 1 && dt_neg < 100, "negative cache avoided server hit and completed fast");

    /* 3. NO_CACHE_CLIENT bypasses negative cache. */
    {
        WINHTTP_AUTOPROXY_OPTIONS opts;
        memset(&opts, 0, sizeof(opts));
        opts.dwFlags = WINHTTP_AUTOPROXY_CONFIG_URL | WINHTTP_AUTOPROXY_NO_CACHE_CLIENT;
        opts.lpszAutoConfigUrl = fail_url;
        WINHTTP_PROXY_INFO info;
        memset(&info, 0, sizeof(info));
        BOOL ok = WinHttpGetProxyForUrl(session, L"https://example.com/", &opts, &info);
        check(!ok && GetLastError() == ERROR_WINHTTP_UNABLE_TO_DOWNLOAD_SCRIPT && g_fail_hits == 2,
              "NO_CACHE_CLIENT bypasses negative cache");
    }

    /* 4. WinHttpResetAutoProxy invalidates negative cache. */
    check(WinHttpResetAutoProxy(session, 0x3) == ERROR_SUCCESS, "WinHttpResetAutoProxy succeeds");
    {
        WINHTTP_AUTOPROXY_OPTIONS opts;
        memset(&opts, 0, sizeof(opts));
        opts.dwFlags = WINHTTP_AUTOPROXY_CONFIG_URL;
        opts.lpszAutoConfigUrl = fail_url;
        WINHTTP_PROXY_INFO info;
        memset(&info, 0, sizeof(info));
        BOOL ok = WinHttpGetProxyForUrl(session, L"https://example.com/", &opts, &info);
        check(!ok && GetLastError() == ERROR_WINHTTP_UNABLE_TO_DOWNLOAD_SCRIPT && g_fail_hits == 3,
              "WinHttpResetAutoProxy invalidates cached failure");
    }

    /* 5. 4 concurrent calls to working PAC URL coalesce and populate positive cache. */
    HANDLE go2 = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    WORKER_CTX w2[4];
    HANDLE t2[4];
    for (int i = 0; i < 4; i++) {
        memset(&w2[i], 0, sizeof(w2[i]));
        w2[i].session = session;
        w2[i].pac_url = good_url;
        w2[i].go = go2;
        t2[i] = CreateThread(nullptr, 0, resolve_worker, &w2[i], 0, nullptr);
    }
    Sleep(30);
    SetEvent(go2);
    WaitForMultipleObjects(4, t2, TRUE, 10000);
    for (int i = 0; i < 4; i++)
        CloseHandle(t2[i]);
    CloseHandle(go2);

    BOOL all_good_ok = TRUE;
    for (int i = 0; i < 4; i++) {
        if (!w2[i].ok || w2[i].access != WINHTTP_ACCESS_TYPE_NAMED_PROXY || !w2[i].proxy_match)
            all_good_ok = FALSE;
    }
    check(all_good_ok, "4 concurrent good PAC lookups return PROXY 127.0.0.1:8080");
    check(g_good_hits == 1, "4 concurrent good PAC lookups coalesced into 1 download");

    /* 6. Repeated good PAC lookups hit positive cache fast. */
    t0 = GetTickCount64();
    BOOL seq_good_ok = TRUE;
    for (int i = 0; i < 4; i++) {
        WINHTTP_AUTOPROXY_OPTIONS opts;
        memset(&opts, 0, sizeof(opts));
        opts.dwFlags = WINHTTP_AUTOPROXY_CONFIG_URL;
        opts.lpszAutoConfigUrl = good_url;
        WINHTTP_PROXY_INFO info;
        memset(&info, 0, sizeof(info));
        BOOL ok = WinHttpGetProxyForUrl(session, L"https://example.com/", &opts, &info);
        if (!ok || info.dwAccessType != WINHTTP_ACCESS_TYPE_NAMED_PROXY || !info.lpszProxy ||
            !wcs_eq(info.lpszProxy, L"127.0.0.1:8080"))
            seq_good_ok = FALSE;
        if (info.lpszProxy)
            GlobalFree(info.lpszProxy);
        if (info.lpszProxyBypass)
            GlobalFree(info.lpszProxyBypass);
    }
    ULONGLONG dt_pos = GetTickCount64() - t0;
    check(seq_good_ok && g_good_hits == 1 && dt_pos < 100, "positive PAC cache avoided server hit and completed fast");

    /* 7. Reset invalidates positive cache too. */
    check(WinHttpResetAutoProxy(session, 0x3) == ERROR_SUCCESS, "WinHttpResetAutoProxy for positive cache");
    {
        WINHTTP_AUTOPROXY_OPTIONS opts;
        memset(&opts, 0, sizeof(opts));
        opts.dwFlags = WINHTTP_AUTOPROXY_CONFIG_URL;
        opts.lpszAutoConfigUrl = good_url;
        WINHTTP_PROXY_INFO info;
        memset(&info, 0, sizeof(info));
        BOOL ok = WinHttpGetProxyForUrl(session, L"https://example.com/", &opts, &info);
        BOOL valid = ok && info.dwAccessType == WINHTTP_ACCESS_TYPE_NAMED_PROXY && info.lpszProxy &&
                     wcs_eq(info.lpszProxy, L"127.0.0.1:8080");
        if (info.lpszProxy)
            GlobalFree(info.lpszProxy);
        if (info.lpszProxyBypass)
            GlobalFree(info.lpszProxyBypass);
        check(valid && g_good_hits == 2, "WinHttpResetAutoProxy invalidated positive cache");
    }

    WinHttpCloseHandle(session);

    /* 8. WinHttpOpenRequest adds the leading slash Windows adds to relative object names. */
    HINTERNET direct = WinHttpOpen(L"mime-test", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
    HINTERNET connection = direct ? WinHttpConnect(direct, L"127.0.0.1", port, 0) : nullptr;
    HINTERNET request =
        connection ? WinHttpOpenRequest(connection, L"GET", L"service/settings/v3/?brand=doubaowork", nullptr,
                                        nullptr, nullptr, 0)
                   : nullptr;
    BOOL path_ok = request && WinHttpSendRequest(request, nullptr, 0, nullptr, 0, 0, 0) &&
                   WinHttpReceiveResponse(request, nullptr);
    DWORD status = 0, status_size = sizeof(status);
    if (path_ok)
        path_ok = WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                      WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX);
    char body[32] = {0};
    DWORD total = 0;
    while (path_ok && total < sizeof(body) - 1) {
        DWORD got = 0;
        if (!WinHttpReadData(request, body + total, (DWORD)(sizeof(body) - 1 - total), &got) || !got)
            break;
        total += got;
    }
    body[total] = 0;
    check(path_ok && status == 200 && starts_with(body, "{\"path\":\"ok\"}") && g_path_hits == 1,
          "WinHttpOpenRequest adds a leading slash to relative object names");
    if (request)
        WinHttpCloseHandle(request);
    if (connection)
        WinHttpCloseHandle(connection);
    if (direct)
        WinHttpCloseHandle(direct);

    InterlockedExchange(&g_stop, 1);
    closesocket(g_listen);
    WaitForSingleObject(srv, 5000);
    CloseHandle(srv);
    WSACleanup();

    check(!failures, "REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
