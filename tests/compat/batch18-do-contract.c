/* Public Delivery Optimization ABI (x64/x86).
 * Run with the port printed by batch18-http-fixture.py. */
#include <mime/win32/deliveryoptimization.h>
#include <mime/win32/rpc.h>
#include <mime/win32/winbase.h>

#define GET_SIZE 4093u
#define RANGE_START 3791u
#define HTTP_404_HR ((HRESULT)0x80190194L)
#define CALL(o, method, ...) ((o)->lpVtbl->method((o) __VA_OPT__(,) __VA_ARGS__))
#define OK(expr) eq((expr), S_OK, #expr)

static void out(const char *text)
{
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, lstrlenA(text), &written, nullptr);
}

static BOOL check(BOOL ok, const char *label)
{
    if (!ok) {
        out("FAIL ");
        out(label);
        out("\r\n");
    }
    return ok;
}

static void out_hex(DWORD value)
{
    static const char digits[] = "0123456789abcdef";
    char code[9];
    for (unsigned i = 0; i < 8; i++)
        code[7 - i] = digits[(value >> (4 * i)) & 15];
    code[8] = 0;
    out(code);
}

static BOOL eq(DWORD got, DWORD want, const char *label)
{
    if (got != want) {
        out("FAIL ");
        out(label);
        out(" (got 0x");
        out_hex(got);
        out(", expected 0x");
        out_hex(want);
        out(")\r\n");
    }
    return got == want;
}

static BOOL space(WCHAR c) { return c == L' ' || c == L'\t'; }

/* Only the executable name and a decimal port; no remote URL arguments. */
static BOOL parse_port(WCHAR port[6])
{
    LPCWSTR p = GetCommandLineW();
    BOOL quoted = FALSE;
    while (space(*p))
        p++;
    while (*p && (quoted || !space(*p))) {
        if (*p++ == L'"')
            quoted = !quoted;
    }
    while (space(*p))
        p++;
    quoted = *p == L'"';
    if (quoted)
        p++;
    unsigned n = 0, value = 0;
    while (*p >= L'0' && *p <= L'9') {
        if (n == 5)
            return FALSE;
        value = value * 10 + (*p - L'0');
        port[n++] = *p++;
    }
    port[n] = 0;
    if (quoted && *p++ != L'"')
        return FALSE;
    while (space(*p))
        p++;
    return !*p && value && value <= 65535;
}

static BOOL scratch(WCHAR dir[MAX_PATH], WCHAR dest[MAX_PATH])
{
    GUID id;
    WCHAR guid[39];
    DWORD n = GetTempPathW(MAX_PATH, dir);
    if (!check(n >= 3 && n <= MAX_PATH - 100 && dir[1] == L':' && dir[2] == L'\\' && dir[n - 1] == L'\\',
               "local scratch path") || !OK(CoCreateGuid(&id)) ||
        !check(StringFromGUID2(&id, guid, ARRAYSIZE(guid)) == 39, "format scratch GUID"))
        return FALSE;
    lstrcatW(dir, L"mime-do-");
    lstrcatW(dir, guid);
    lstrcatW(lstrcpyW(dest, dir), L"\\data.bin");
    return check(CreateDirectoryW(dir, nullptr), "create private scratch directory");
}

static BOOL absent(LPCWSTR path)
{
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES)
        return FALSE;
    DWORD e = GetLastError();
    return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND;
}

static BOOL remove_scratch(LPCWSTR dir)
{
    /* A failure-path Abort may still be closing its own staged file. */
    ULONGLONG start = GetTickCount64();
    do {
        if (RemoveDirectoryW(dir))
            return TRUE;
        if (GetLastError() != ERROR_DIR_NOT_EMPTY)
            break;
        Sleep(25);
    } while (GetTickCount64() - start < 2000);
    return check(FALSE, "remove scratch directory (no leaked DO temp files)");
}

static const BYTE marker = 0xa7;
static BOOL write_marker(LPCWSTR path)
{
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (!check(h != INVALID_HANDLE_VALUE, "create destination marker"))
        return FALSE;
    DWORD n = 0;
    BOOL ok = WriteFile(h, &marker, 1, &n, nullptr) && n == 1;
    CloseHandle(h);
    return check(ok, "write destination marker");
}

static BYTE pattern(DWORD offset)
{
    return (BYTE)(((offset ^ (offset >> 8) ^ (offset >> 16)) * 29u) + 13u);
}

static BOOL verify_file(LPCWSTR path, DWORD offset, DWORD len, BOOL guard)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (!check(h != INVALID_HANDLE_VALUE, "open destination"))
        return FALSE;
    BYTE buf[GET_SIZE];
    LARGE_INTEGER size;
    DWORD n;
    BOOL ok = GetFileSizeEx(h, &size) && size.QuadPart == len && ReadFile(h, buf, len, &n, nullptr) && n == len;
    CloseHandle(h);
    if (!check(ok, "exact destination file size"))
        return FALSE;
    for (DWORD i = 0; i < len; i++) {
        BYTE want = guard ? marker : pattern(offset + i);
        if (buf[i] != want)
            return eq(buf[i], want, "destination byte mismatch");
    }
    return TRUE;
}

static BOOL set_text(IDODownload *job, DODownloadProperty property, LPCWSTR text)
{
    VARIANT v;
    VariantInit(&v);
    V_VT(&v) = VT_BSTR;
    V_BSTR(&v) = SysAllocString(text);
    BOOL ok = check(V_BSTR(&v) != nullptr, "allocate BSTR") && OK(CALL(job, SetProperty, property, &v));
    VariantClear(&v);
    return ok;
}

static BOOL text_is(IDODownload *job, DODownloadProperty property, LPCWSTR want)
{
    VARIANT v;
    VariantInit(&v);
    BOOL ok = OK(CALL(job, GetProperty, property, &v)) &&
              check(V_VT(&v) == VT_BSTR && V_BSTR(&v) && !lstrcmpW(V_BSTR(&v), want), "BSTR property round trip");
    VariantClear(&v);
    return ok;
}

static BOOL status_is(IDODownload *job, DODownloadState state, HRESULT error, DWORD bytes, BOOL wait)
{
    ULONGLONG start = GetTickCount64();
    do {
        DO_DOWNLOAD_STATUS s;
        s.BytesTotal = s.BytesTransferred = (UINT64)-1;
        s.State = (DODownloadState)-1;
        s.Error = s.ExtendedError = E_UNEXPECTED;
        if (!OK(CALL(job, GetStatus, &s)))
            return FALSE;
        if (!wait || s.State != DODownloadState_Transferring)
            return eq(s.Error, error, "download error") && eq(s.ExtendedError, S_OK, "extended error") &&
                   eq(s.State, state, "download state") &&
                   check(s.BytesTotal == bytes && s.BytesTransferred == bytes, "exact download progress");
        Sleep(25);
    } while (GetTickCount64() - start < 20000);
    return check(FALSE, "timed out waiting for download to leave Transferring");
}

static BOOL enumerate(IDOManager *mgr, LPCWSTR path, LPCWSTR uri)
{
    DO_DOWNLOAD_ENUM_CATEGORY filter = {DODownloadProperty_LocalPath, path};
    IEnumUnknown *en = nullptr;
    IUnknown *first = nullptr, *extra = nullptr;
    IDODownload *item = nullptr;
    ULONG n = 0;
    HRESULT hr = CALL(mgr, EnumDownloads, &filter, &en);
    BOOL ok;
    if (uri)
        ok = OK(hr) && check(en != nullptr, "matching enumerator") && OK(CALL(en, Next, 1, &first, &n)) &&
             check(n == 1 && first, "one matching download") &&
             OK(CALL(first, QueryInterface, &IID_IDODownload, (void **)&item)) && check(item != nullptr, "enumerated download") &&
             text_is(item, DODownloadProperty_Uri, uri) && text_is(item, DODownloadProperty_LocalPath, path) &&
             eq(CALL(en, Next, 1, &extra, &n), S_FALSE, "filtered enum exhausted") && check(n == 0 && !extra, "no extra matches");
    else
        ok = eq(hr, DO_E_NO_DOWNLOADS, "terminal job not enumerated") && check(!en, "no terminal-job enumerator");
    if (item)
        CALL(item, Release);
    if (first)
        CALL(first, Release);
    if (extra)
        CALL(extra, Release);
    if (en)
        CALL(en, Release);
    return ok;
}

static BOOL created_contract(IDODownload *job)
{
    VARIANT unsupported;
    VariantInit(&unsupported);
    V_VT(&unsupported) = VT_BOOL;
    V_BOOL(&unsupported) = VARIANT_TRUE;
    /* The fast fixture cannot reliably pause an active transfer. Check the Created no-op. */
    return OK(CALL(job, Pause)) && status_is(job, DODownloadState_Created, S_OK, 0, FALSE) &&
           eq(CALL(job, Start, nullptr), DO_E_DOWNLOAD_NO_URI, "Start without Uri") &&
           eq(CALL(job, Finalize), DO_E_INVALID_STATE, "Finalize before transfer") &&
           eq(CALL(job, SetProperty, DODownloadProperty_IntegrityCheckMandatory, &unsupported),
              HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED), "mandatory integrity checking is unsupported");
}

enum { WHOLE, RANGE, MISSING };
static BOOL download(IDOManager *mgr, LPCWSTR port, LPCWSTR path, unsigned kind)
{
    static const DO_DOWNLOAD_RANGES_INFO range = {1, {{RANGE_START, DO_LENGTH_TO_EOF}}};
    WCHAR uri[80];
    lstrcatW(lstrcpyW(uri, L"http://127.0.0.1:"), port);
    lstrcatW(uri, kind == WHOLE ? L"/get" : kind == RANGE ? L"/range" : L"/missing");
    IDODownload *job = nullptr;
    BOOL missing = kind == MISSING, settled = FALSE;
    DWORD offset = kind == RANGE ? RANGE_START : 0;
    DWORD size = missing ? 0 : GET_SIZE - offset;
    BOOL ok = OK(CALL(mgr, CreateDownload, &job)) && check(job != nullptr, "CreateDownload returned a job") &&
              (kind != WHOLE || created_contract(job)) && set_text(job, DODownloadProperty_Uri, uri) &&
              (kind != WHOLE || eq(CALL(job, Start, nullptr), DO_E_FILE_DOWNLOADSINK_UNSPECIFIED, "Start without LocalPath")) &&
              set_text(job, DODownloadProperty_LocalPath, path) && (kind != WHOLE || enumerate(mgr, path, uri)) &&
              (!missing || write_marker(path)) && OK(CALL(job, Start, kind == RANGE ? &range : nullptr)) &&
              status_is(job, missing ? DODownloadState_Paused : DODownloadState_Transferred,
                        missing ? HTTP_404_HR : S_OK, size, TRUE);
    if (ok && missing) {
        ok = OK(CALL(job, Pause)) && status_is(job, DODownloadState_Paused, HTTP_404_HR, 0, FALSE) &&
             eq(CALL(job, Finalize), DO_E_INVALID_STATE, "cannot Finalize HTTP failure") && verify_file(path, 0, 1, TRUE);
    } else if (ok) {
        ok = check(absent(path), "Transferred did not publish destination before Finalize") &&
             eq(CALL(job, Pause), DO_E_INVALID_STATE, "cannot Pause a transferred download");
    }
    if (ok) {
        HRESULT hr = missing ? CALL(job, Abort) : CALL(job, Finalize);
        settled = SUCCEEDED(hr);
        ok = eq(hr, S_OK, missing ? "Abort" : "Finalize") &&
             status_is(job, missing ? DODownloadState_Aborted : DODownloadState_Finalized, S_OK, size, FALSE) &&
             eq(CALL(job, Start, nullptr), DO_E_INVALID_STATE, "cannot Start a terminal download") &&
             enumerate(mgr, path, nullptr) && verify_file(path, offset, missing ? 1 : size, missing);
    }
    if (job) {
        if (!settled)
            ok = eq(CALL(job, Abort), S_OK, "cleanup Abort") && ok;
        CALL(job, Release);
    }
    ok = check(DeleteFileW(path) || absent(path), "remove test destination") && ok;
    if (ok)
        out(kind == WHOLE ? "PASS DO whole and enumeration\r\n" :
            kind == RANGE ? "PASS DO Range to EOF\r\n" : "PASS DO pause states, HTTP 404 and abort\r\n");
    return ok;
}

static int run(void)
{
    WCHAR port[6], dir[MAX_PATH], dest[MAX_PATH];
    if (!check(parse_port(port), "usage: batch18-do-contract.exe PORT"))
        return 2;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        eq(hr, S_OK, "CoInitializeEx");
        return 1;
    }
    IDOManager *mgr = nullptr;
    BOOL ok = OK(CoInitializeSecurity(nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_PKT_PRIVACY,
                                      RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, 0, nullptr)) &&
              OK(CoCreateInstance(&CLSID_DeliveryOptimization, nullptr, CLSCTX_LOCAL_SERVER, &IID_IDOManager,
                                  (void **)&mgr)) && check(mgr != nullptr, "activate local-server DO manager");
    if (ok && (ok = scratch(dir, dest))) {
        ok = download(mgr, port, dest, WHOLE) && download(mgr, port, dest, RANGE) && download(mgr, port, dest, MISSING);
        ok = remove_scratch(dir) && ok;
    }
    if (mgr)
        CALL(mgr, Release);
    CoUninitialize();
    if (ok)
        out("REGRESSION PASS\r\n");
    return ok ? 0 : 1;
}

void mainCRTStartup(void)
{
    ExitProcess(run());
}
