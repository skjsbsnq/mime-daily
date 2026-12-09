/* Public BITS ABI, x64/x86. Run against batch18-http-fixture.py. The harness
 * runs create and read/resume in different processes as the same guest user. */
#include <mime/win32/bits_service.h>
#include <mime/win32/rpc.h>
#include <mime/win32/shellapi.h>
#include <mime/win32/winbase.h>
#include <rtl.h>

#define GET_SIZE 4093u
#define RANGE_START 17u
#define RANGE_LEN 103u
#define RANGE_TAIL 3791u
#define RANGE_SIZE (RANGE_LEN + GET_SIZE - RANGE_TAIL)
#define UPLOAD_SIZE (1024u * 1024u + 257u)

static const BYTE reply_body[] = "batch18 BITS reply\0\xff\n";
static const WCHAR durable_name[] = L"Mime Batch18 durable downloads";

#define CALL(o, method, ...) ((o)->lpVtbl->method((o) __VA_OPT__(,) __VA_ARGS__))
#define JOB(o, method, ...) CALL((IBackgroundCopyJob5 *)(o), method __VA_OPT__(,) __VA_ARGS__)
#define OK(expr) eq((expr), S_OK, #expr)

typedef struct {
    IBackgroundCopyJob *job;
    GUID id;
    WCHAR guid[39], dir[MAX_PATH], data[MAX_PATH], extra[MAX_PATH];
    BOOL owned, scratch, settled;
} TEST_JOB;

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

static BOOL eq(DWORD got, DWORD want, const char *label)
{
    if (got != want) {
        char line[256];
        _snprintf(line, sizeof(line), "FAIL %s: got 0x%08lx, expected 0x%08lx\r\n", label, got, want);
        line[sizeof(line) - 1] = 0;
        out(line);
    }
    return got == want;
}

static BOOL absent(LPCWSTR path)
{
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES)
        return FALSE;
    DWORD err = GetLastError();
    return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
}

static BOOL paths(TEST_JOB *t)
{
    DWORD n = GetTempPathW(ARRAYSIZE(t->dir), t->dir);
    /* Leave room for the GUID and BITS' own temporary file names. */
    if (!check(n >= 3 && n <= MAX_PATH - 64 && t->dir[1] == L':' && t->dir[2] == L'\\' &&
               t->dir[n - 1] == L'\\' && StringFromGUID2(&t->id, t->guid, ARRAYSIZE(t->guid)) == 39,
               "absolute scratch path"))
        return FALSE;
    lstrcatW(t->dir, L"mime-b18-");
    lstrcatW(t->dir, t->guid);
    lstrcatW(lstrcpyW(t->data, t->dir), L"\\data.bin");
    lstrcatW(lstrcpyW(t->extra, t->dir), L"\\extra.bin");
    return TRUE;
}

static BOOL create_job(IBackgroundCopyManager *mgr, TEST_JOB *t, LPCWSTR name, BG_JOB_TYPE type)
{
    HRESULT hr = CALL(mgr, CreateJob, name, type, &t->id, &t->job);
    t->owned = t->job != nullptr;
    if (!OK(hr) || !check(t->owned, "CreateJob returned a job") || !paths(t) ||
        !check(CreateDirectoryW(t->dir, nullptr), "create private scratch directory"))
        return FALSE;
    t->scratch = TRUE;
    return OK(JOB(t->job, SetProxySettings, BG_JOB_PROXY_USAGE_NO_PROXY, nullptr, nullptr)) &&
           OK(JOB(t->job, SetPriority, BG_JOB_PRIORITY_FOREGROUND));
}

static BOOL cleanup(TEST_JOB *t, BOOL keep)
{
    BOOL ok = TRUE;
    if (t->job) {
        if (!keep && t->owned && !t->settled)
            ok = eq(JOB(t->job, Cancel), S_OK, "cleanup Cancel");
        JOB(t->job, Release);
    }
    if (!keep && t->scratch) {
        ok = check(DeleteFileW(t->data) || absent(t->data), "remove test data") && ok;
        ok = check(DeleteFileW(t->extra) || absent(t->extra), "remove test range/reply file") && ok;
        ok = check(RemoveDirectoryW(t->dir) || absent(t->dir), "no leaked BITS temp files in scratch directory") && ok;
    }
    return ok;
}

static void fixture_url(WCHAR url[80], unsigned port, LPCWSTR path)
{
    _snwprintf(url, 80, L"http://127.0.0.1:%u%ls", port, path);
}

static BOOL state_is(IBackgroundCopyJob *job, BG_JOB_STATE want)
{
    BG_JOB_STATE got = (BG_JOB_STATE)-1;
    return OK(JOB(job, GetState, &got)) && eq(got, want, "job state");
}

static BOOL progress_is(IBackgroundCopyJob *job, ULONG files, BOOL done, UINT64 size)
{
    BG_JOB_PROGRESS p = {0};
    return OK(JOB(job, GetProgress, &p)) &&
           check(p.FilesTotal == files && p.FilesTransferred == (done ? files : 0) && p.BytesTransferred == size &&
                 (!done || p.BytesTotal == size), "job byte and file progress");
}

static BOOL wait_transferred(IBackgroundCopyJob *job)
{
    ULONGLONG start = GetTickCount64();
    do {
        BG_JOB_STATE s = (BG_JOB_STATE)-1;
        if (!OK(JOB(job, GetState, &s)))
            return FALSE;
        if (s == BG_JOB_STATE_TRANSFERRED)
            return TRUE;
        if (s > BG_JOB_STATE_TRANSFERRING) {
            IBackgroundCopyError *err = nullptr;
            if (JOB(job, GetError, &err) == S_OK && err) {
                BG_ERROR_CONTEXT context;
                HRESULT code;
                if (OK(CALL(err, GetError, &context, &code)))
                    eq(code, S_OK, "transfer error HRESULT");
                CALL(err, Release);
            }
            return eq(s, BG_JOB_STATE_TRANSFERRED, "transfer state");
        }
        Sleep(25);
    } while (GetTickCount64() - start < 25000);
    return check(FALSE, "timed out waiting for TRANSFERRED");
}

static IBackgroundCopyManager *manager(DWORD clsctx)
{
    IBackgroundCopyManager *mgr = nullptr;
    HRESULT hr = CoCreateInstance(&CLSID_BackgroundCopyManager, nullptr, clsctx, &IID_IBackgroundCopyManager,
                                  (void **)&mgr);
    if (eq(hr, S_OK, clsctx == CLSCTX_INPROC_SERVER ? "activate inproc BITS" : "activate local-server BITS") &&
        check(mgr != nullptr, "activation returned a manager"))
        return mgr;
    if (mgr)
        CALL(mgr, Release);
    return nullptr;
}

static BOOL not_found(IBackgroundCopyManager *mgr, REFGUID id)
{
    IBackgroundCopyJob *other = nullptr;
    HRESULT hr = CALL(mgr, GetJob, id, &other);
    BOOL ok = eq(hr, BG_E_NOT_FOUND, "GetJob for absent ID") && check(!other, "absent ID returned no job");
    if (other)
        JOB(other, Release);
    return ok;
}

static BOOL settle(IBackgroundCopyManager *mgr, TEST_JOB *t, BOOL cancel, HRESULT want)
{
    IBackgroundCopyJob *job = t->job;
    HRESULT hr = cancel ? JOB(job, Cancel) : JOB(job, Complete);
    t->settled = SUCCEEDED(hr);
    return eq(hr, want, cancel ? "Cancel" : "Complete") &&
           state_is(job, cancel ? BG_JOB_STATE_CANCELLED : BG_JOB_STATE_ACKNOWLEDGED) &&
           eq(JOB(job, Resume), BG_E_INVALID_STATE, "Resume on terminal job") &&
           eq(cancel ? JOB(job, Complete) : JOB(job, Cancel), BG_E_INVALID_STATE, "terminal job cannot change outcome") &&
           not_found(mgr, &t->id);
}

/* The fixture generates the same bytes. In particular, offsets 0 and 1 MiB differ. */
static BYTE pattern(DWORD offset)
{
    return (BYTE)(((offset ^ (offset >> 8) ^ (offset >> 16)) * 29u) + 13u);
}

static BOOL write_upload(LPCWSTR path)
{
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (!check(h != INVALID_HANDLE_VALUE, "create upload source"))
        return FALSE;
    BYTE buf[4096];
    BOOL ok = TRUE;
    for (DWORD at = 0; at < UPLOAD_SIZE && ok;) {
        DWORD n = min(UPLOAD_SIZE - at, (DWORD)sizeof(buf)), written;
        for (DWORD i = 0; i < n; ++i)
            buf[i] = pattern(at + i);
        ok = WriteFile(h, buf, n, &written, nullptr) && written == n;
        at += n;
    }
    CloseHandle(h);
    return check(ok, "write complete upload source");
}

enum { WHOLE, RANGED, REPLY };
static BOOL verify_file(LPCWSTR path, int kind)
{
    DWORD len = kind == WHOLE ? GET_SIZE : kind == RANGED ? RANGE_SIZE : sizeof(reply_body) - 1;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (!check(h != INVALID_HANDLE_VALUE, "open committed file"))
        return FALSE;
    BYTE buf[GET_SIZE];
    LARGE_INTEGER size;
    DWORD n;
    BOOL ok = GetFileSizeEx(h, &size) && size.QuadPart == len && ReadFile(h, buf, len, &n, nullptr) && n == len;
    CloseHandle(h);
    if (!check(ok, "exact file size/read"))
        return FALSE;
    for (DWORD i = 0; i < n; ++i) {
        DWORD offset = kind != RANGED ? i : i < RANGE_LEN ? RANGE_START + i : RANGE_TAIL + i - RANGE_LEN;
        BYTE expected = kind == REPLY ? reply_body[i] : pattern(offset);
        if (buf[i] != expected)
            return eq(buf[i], expected, "file byte mismatch");
    }
    return TRUE;
}

typedef struct {
    IBackgroundCopyCallback iface;
    LONG refs, result;
    HANDLE event;
    GUID id;
} CALLBACK_SINK;

static ULONG STDMETHODCALLTYPE cb_addref(IBackgroundCopyCallback *iface)
{
    return InterlockedIncrement(&((CALLBACK_SINK *)iface)->refs);
}

static ULONG STDMETHODCALLTYPE cb_release(IBackgroundCopyCallback *iface)
{
    CALLBACK_SINK *cb = (CALLBACK_SINK *)iface;
    LONG refs = InterlockedDecrement(&cb->refs);
    if (!refs) {
        if (cb->event)
            CloseHandle(cb->event);
        LocalFree(cb);
    }
    return refs;
}

static HRESULT STDMETHODCALLTYPE cb_qi(IBackgroundCopyCallback *iface, REFIID iid, void **ret)
{
    if (!ret)
        return E_POINTER;
    *ret = nullptr;
    if (!IsEqualGUID(iid, &IID_IUnknown) && !IsEqualGUID(iid, &IID_IBackgroundCopyCallback))
        return E_NOINTERFACE;
    *ret = iface;
    cb_addref(iface);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE cb_transferred(IBackgroundCopyCallback *iface, IBackgroundCopyJob *job)
{
    CALLBACK_SINK *cb = (CALLBACK_SINK *)iface;
    GUID id;
    HRESULT hr = job ? JOB(job, GetId, &id) : E_POINTER;
    if (hr == S_OK && !IsEqualGUID(&cb->id, &id))
        hr = E_FAIL;
    InterlockedExchange(&cb->result, hr);
    SetEvent(cb->event);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE cb_error(IBackgroundCopyCallback *iface, IBackgroundCopyJob *job,
                                           IBackgroundCopyError *error) { return S_OK; }
static HRESULT STDMETHODCALLTYPE cb_modified(IBackgroundCopyCallback *iface, IBackgroundCopyJob *job,
                                              DWORD reserved) { return S_OK; }
static const IBackgroundCopyCallback3Vtbl callback_vtbl = {
    .QueryInterface = cb_qi, .AddRef = cb_addref, .Release = cb_release,
    .JobTransferred = cb_transferred, .JobError = cb_error, .JobModification = cb_modified,
};

static BOOL transfer(TEST_JOB *t, ULONG files, UINT64 size, BOOL notify)
{
    IBackgroundCopyJob *job = t->job;
    CALLBACK_SINK *cb = nullptr;
    BOOL ok = TRUE;
    if (notify) {
        cb = LocalAlloc(LMEM_FIXED, sizeof(*cb));
        if (!check(cb != nullptr, "allocate callback"))
            return FALSE;
        *cb = (CALLBACK_SINK){{&callback_vtbl}, 1, E_FAIL, CreateEventW(nullptr, TRUE, FALSE, nullptr), t->id};
        ok = check(cb->event != nullptr, "callback event") &&
             OK(JOB(job, SetNotifyFlags, BG_NOTIFY_JOB_TRANSFERRED)) &&
             OK(JOB(job, SetNotifyInterface, (IUnknown *)&cb->iface));
    }
    BOOL armed = notify && ok;
    ok = ok && OK(JOB(job, Resume)) && wait_transferred(job) && progress_is(job, files, TRUE, size);
    if (armed) {
        ok = ok && eq(WaitForSingleObject(cb->event, 5000), WAIT_OBJECT_0, "JobTransferred callback") &&
             eq(InterlockedCompareExchange(&cb->result, 0, 0), S_OK, "callback job ID");
        ok = OK(JOB(job, SetNotifyInterface, nullptr)) && ok;
    }
    if (cb)
        cb_release(&cb->iface);
    return ok;
}

static BOOL open_durable(IBackgroundCopyManager *mgr, TEST_JOB *t)
{
    if (!OK(CALL(mgr, GetJob, &t->id, &t->job)) || !check(t->job != nullptr, "reopen by GUID"))
        return FALSE;
    LPWSTR name = nullptr;
    GUID id;
    BG_JOB_TYPE type;
    BOOL ok = OK(JOB(t->job, GetId, &id)) && OK(JOB(t->job, GetType, &type)) &&
              OK(JOB(t->job, GetDisplayName, &name)) &&
              check(IsEqualGUID(&id, &t->id) && type == BG_JOB_TYPE_DOWNLOAD && name && !wcscmp(name, durable_name),
                    "GUID identifies the durable test job");
    CoTaskMemFree(name);
    return ok && paths(t);
}

static BOOL durable_files(TEST_JOB *t, LPCWSTR whole_url, LPCWSTR range_url)
{
    IEnumBackgroundCopyFiles *en = nullptr;
    BOOL ok = TRUE;
    if (whole_url) {
        LPWSTR proxy = nullptr, bypass = nullptr;
        BG_JOB_PROXY_USAGE usage = BG_JOB_PROXY_USAGE_PRECONFIG;
        ok = state_is(t->job, BG_JOB_STATE_SUSPENDED) && progress_is(t->job, 2, FALSE, 0) &&
             OK(JOB(t->job, GetProxySettings, &usage, &proxy, &bypass)) &&
             check(usage == BG_JOB_PROXY_USAGE_NO_PROXY, "persisted no-proxy setting");
        CoTaskMemFree(proxy);
        CoTaskMemFree(bypass);
    }
    ok = ok && OK(JOB(t->job, EnumFiles, &en)) && check(en != nullptr, "file enumerator");
    unsigned seen = 0;
    for (unsigned i = 0; i < 2 && ok; i++) {
        IBackgroundCopyFile *base = nullptr;
        LPWSTR local = nullptr, remote = nullptr;
        ULONG n = 0;
        ok = OK(CALL(en, Next, 1, &base, &n)) && check(n == 1 && base, "recover persisted file");
        IBackgroundCopyFile6 *file = (IBackgroundCopyFile6 *)base;
        ok = ok && OK(CALL(file, GetLocalName, &local));
        unsigned which = !local ? 0 : !lstrcmpiW(local, t->data) ? 1 : !lstrcmpiW(local, t->extra) ? 2 : 0;
        ok = ok && check(which && !(seen & which), "persisted destination in scratch directory");
        if (ok && whole_url)
            ok = OK(CALL(file, GetRemoteName, &remote)) &&
                 check(remote && !wcscmp(remote, which == 1 ? whole_url : range_url), "persisted loopback URL");
        seen |= which;
        CoTaskMemFree(local);
        CoTaskMemFree(remote);
        if (file)
            CALL(file, Release);
    }
    if (en)
        CALL(en, Release);
    return ok;
}

static BOOL reply_data(IBackgroundCopyJob2 *job)
{
    BG_JOB_REPLY_PROGRESS p;
    BYTE *data = nullptr;
    UINT64 n;
    BOOL ok = OK(CALL(job, GetReplyProgress, &p)) &&
              check(p.BytesTotal == sizeof(reply_body) - 1 && p.BytesTransferred == p.BytesTotal, "reply progress") &&
              OK(CALL(job, GetReplyData, &data, &n)) &&
              check(data && n == sizeof(reply_body) - 1 && !memcmp(data, reply_body, sizeof(reply_body) - 1),
                    "exact GetReplyData bytes");
    CoTaskMemFree(data);
    return ok;
}

static BOOL upload(IBackgroundCopyManager *mgr, unsigned port, BOOL reply)
{
    TEST_JOB t = {0};
    WCHAR url[80];
    fixture_url(url, port, reply ? L"/upload-reply" : L"/upload");
    BOOL ok = create_job(mgr, &t, L"Mime Batch18 upload", reply ? BG_JOB_TYPE_UPLOAD_REPLY : BG_JOB_TYPE_UPLOAD) &&
              write_upload(t.data);
    IBackgroundCopyJob2 *job2 = nullptr;
    if (ok && reply)
        ok = OK(JOB(t.job, QueryInterface, &IID_IBackgroundCopyJob2, (void **)&job2)) &&
             check(job2 != nullptr, "upload reply interface") && OK(CALL(job2, SetReplyFileName, t.extra));
    /* The pinned service acknowledges a plain upload with BG_S_PARTIAL_COMPLETE (no reply). */
    ok = ok && OK(JOB(t.job, AddFile, url, t.data)) && transfer(&t, 1, UPLOAD_SIZE, FALSE) &&
         (!reply || reply_data(job2)) && settle(mgr, &t, FALSE, reply ? S_OK : BG_S_PARTIAL_COMPLETE) &&
         (!reply || verify_file(t.extra, REPLY));
    if (job2)
        CALL(job2, Release);
    return cleanup(&t, FALSE) && ok;
}

enum { LEGACY, CREATE, READ, RESUME, CANCEL, DISCARD, UPLOAD };
static BOOL run_case(IBackgroundCopyManager *mgr, unsigned mode, unsigned port, REFGUID id, BOOL notify)
{
    if (mode == UPLOAD)
        return upload(mgr, port, FALSE) && upload(mgr, port, TRUE);

    TEST_JOB t = {.id = *id};
    WCHAR url[80], range_url[80];
    fixture_url(url, port, L"/get");
    fixture_url(range_url, port, L"/range");
    BOOL ok;
    if (mode == CREATE) {
        IBackgroundCopyJob3 *job3 = nullptr;
        BG_FILE_RANGE ranges[] = {{RANGE_START, RANGE_LEN}, {RANGE_TAIL, BG_LENGTH_TO_EOF}};
        ok = create_job(mgr, &t, durable_name, BG_JOB_TYPE_DOWNLOAD) && OK(JOB(t.job, AddFile, url, t.data)) &&
             OK(JOB(t.job, QueryInterface, &IID_IBackgroundCopyJob3, (void **)&job3)) &&
             check(job3 != nullptr, "range interface") &&
             OK(CALL(job3, AddFileWithRanges, range_url, t.extra, ARRAYSIZE(ranges), ranges)) &&
             state_is(t.job, BG_JOB_STATE_SUSPENDED);
        if (job3)
            CALL(job3, Release);
        if (ok) {
            IBackgroundCopyManager *local = manager(CLSCTX_INPROC_SERVER);
            ok = local && not_found(local, &t.id);
            if (local)
                CALL(local, Release);
        }
    } else if (mode == READ || mode == RESUME || mode == DISCARD) {
        ok = open_durable(mgr, &t) && durable_files(&t, mode == DISCARD ? nullptr : url, range_url);
        if (ok && mode != READ) {
            t.owned = t.scratch = TRUE;
            if (mode == DISCARD)
                ok = settle(mgr, &t, TRUE, S_OK);
            else
                ok = transfer(&t, 2, GET_SIZE + RANGE_SIZE, notify) &&
                     check(absent(t.data) && absent(t.extra), "no publication before Complete") &&
                     settle(mgr, &t, FALSE, S_OK) && verify_file(t.data, WHOLE) && verify_file(t.extra, RANGED);
        }
    } else {
        BOOL cancel = mode == CANCEL;
        ok = create_job(mgr, &t, cancel ? L"Mime Batch18 cancel" : L"Mime Batch18 legacy GET", BG_JOB_TYPE_DOWNLOAD) &&
             OK(JOB(t.job, AddFile, url, t.data)) && transfer(&t, 1, GET_SIZE, !cancel) &&
             check(absent(t.data), "transferred data is still staged") && settle(mgr, &t, cancel, S_OK) &&
             (cancel ? check(absent(t.data), "Cancel did not publish a destination") : verify_file(t.data, WHOLE));
    }
    ok = cleanup(&t, mode == CREATE && ok) && ok;
    if (ok && mode == CREATE) {
        char line[64];
        _snprintf(line, sizeof(line), "BITS_JOB_ID=%ls\r\n", t.guid);
        out(line);
    }
    return ok;
}

static unsigned parse_port(LPCWSTR text)
{
    unsigned port = 0;
    for (; *text; text++) {
        if (*text < L'0' || *text > L'9')
            return 0;
        port = port * 10 + (*text - L'0');
        if (port > 65535)
            return 0;
    }
    return port;
}

static int run(int argc, LPWSTR *argv)
{
    static const WCHAR *const modes[] = {L"legacy", L"create", L"read", L"resume", L"cancel", L"discard", L"upload"};
    unsigned mode = 0;
    while (mode < ARRAYSIZE(modes) && (argc < 2 || wcscmp(argv[1], modes[mode])))
        ++mode;
    BOOL durable = mode == READ || mode == RESUME || mode == DISCARD;
    BOOL notify = mode == RESUME && argc == 5 && !wcscmp(argv[4], L"notify");
    int guid_arg = mode == DISCARD ? 2 : durable ? 3 : 0;
    int expected_argc = guid_arg == 3 ? 4 + notify : 3;
    unsigned port = argc >= 3 && mode != DISCARD ? parse_port(argv[2]) : 0;
    GUID id = {0};
    if (mode == ARRAYSIZE(modes) || argc != expected_argc || (mode != DISCARD && !port) ||
        (guid_arg && (lstrlenW(argv[guid_arg]) != 38 || argv[guid_arg][0] != L'{' ||
                      IIDFromString(argv[guid_arg], &id) != S_OK))) {
        out("FAIL usage: legacy|create|cancel|upload PORT; read|resume PORT {GUID} [notify for resume]; discard {GUID}\r\n");
        return 2;
    }

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        eq(hr, S_OK, "CoInitializeEx");
        return 1;
    }
    /* The service may need the client's impersonation token to stage/commit files. */
    BOOL ok = mode == LEGACY ||
              OK(CoInitializeSecurity(nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_PKT_PRIVACY,
                                      RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, 0, nullptr));
    IBackgroundCopyManager *mgr = ok ? manager(mode == LEGACY ? CLSCTX_INPROC_SERVER : CLSCTX_LOCAL_SERVER) : nullptr;
    ok = mgr && run_case(mgr, mode, port, &id, notify);
    if (mgr)
        CALL(mgr, Release);
    CoUninitialize();
    if (ok)
        out("REGRESSION PASS\r\n");
    return ok ? 0 : 1;
}

void mainCRTStartup(void)
{
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int status = run(argv ? argc : 0, argv);
    LocalFree(argv);
    ExitProcess(status);
}
