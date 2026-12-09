/* SPDX-License-Identifier: LGPL-2.1-only
 * Mime DO origin transfer, adapted from Mime upstream ff2d567f. No peer or cloud transport.
 */
#include "dosvc.h"

static BOOL valid_component(const WCHAR *p, size_t n)
{
    if (!n || p[n - 1] == L'.' || p[n - 1] == L' ')
        return FALSE;
    size_t stem = 0;
    for (size_t i = 0; i < n; ++i) {
        WCHAR c = p[i];
        if (c < 32 || wcschr(L"<>:\"/\\|?*", c))
            return FALSE;
        if (stem == i && c != L'.')
            ++stem;
    }
    while (stem && p[stem - 1] == L' ')
        --stem;
    if (stem == 3 && (!_wcsnicmp(p, L"CON", 3) || !_wcsnicmp(p, L"PRN", 3) || !_wcsnicmp(p, L"AUX", 3) ||
                      !_wcsnicmp(p, L"NUL", 3)))
        return FALSE;
    if (stem == 4 && (!_wcsnicmp(p, L"COM", 3) || !_wcsnicmp(p, L"LPT", 3)))
        return FALSE;
    return TRUE;
}

HRESULT DoValidatePath(const WCHAR *path)
{
    size_t n = wcslen(path);
    if (n < 3 || n >= MAX_PATH || !((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) ||
        path[1] != L':' || path[2] != L'\\')
        return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
    for (const WCHAR *p = path + 3, *end; *p; p = *end ? end + 1 : end) {
        end = wcschr(p, L'\\');
        if (!end)
            end = p + wcslen(p);
        if (!valid_component(p, end - p))
            return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
    }
    return S_OK;
}

static HRESULT paths(const DO_JOB *j, WCHAR *target, WCHAR *temp)
{
    const WCHAR *path = DoText(j, DODownloadProperty_LocalPath);
    if (!path)
        return DO_E_FILE_DOWNLOADSINK_UNSPECIFIED;
    HRESULT hr = DoValidatePath(path);
    if (FAILED(hr))
        return hr;
    size_t n = wcslen(path);
    wcscpy(target, path);
    const WCHAR *slash = wcsrchr(path, L'\\');
    if (slash == path + n - 1) {
        URL_COMPONENTS parts = {sizeof(parts)};
        parts.dwUrlPathLength = (DWORD)-1;
        if (!WinHttpCrackUrl(DoText(j, DODownloadProperty_Uri), 0, 0, &parts))
            return DoLastError();
        const WCHAR *first = parts.lpszUrlPath, *end = first ? first + parts.dwUrlPathLength : nullptr;
        if (!first || first == end)
            return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
        for (const WCHAR *p = first; p < end; ++p)
            if (*p == L'/')
                first = p + 1;
        size_t name = end - first;
        if (n + name >= MAX_PATH || !valid_component(first, name))
            return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
        memcpy(target + n, first, name * sizeof(WCHAR));
        target[n + name] = 0;
    }
    size_t prefix = slash + 1 - path;
    static const WCHAR suffix[] = L".mime-do-";
    if (prefix + ARRAYSIZE(suffix) - 1 + 36 + 4 >= MAX_PATH)
        return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
    memcpy(temp, path, prefix * sizeof(WCHAR));
    wcscpy(temp + prefix, suffix);
    wcscat(temp, j->id_text);
    wcscat(temp, L".tmp");
    return S_OK;
}

static HRESULT temp_open(DO_JOB *j, LPCWSTR temp, BOOL create, HANDLE *out)
{
    *out = INVALID_HANDLE_VALUE;
    HANDLE h = CreateFileW(temp, GENERIC_READ | GENERIC_WRITE | DELETE, FILE_SHARE_READ, nullptr,
                           create ? CREATE_NEW : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return DoLastError();
    BY_HANDLE_FILE_INFORMATION info;
    HRESULT hr = S_OK;
    if (GetFileType(h) != FILE_TYPE_DISK || !GetFileInformationByHandle(h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        info.nNumberOfLinks > 1 || !(info.nFileIndexHigh || info.nFileIndexLow)) {
        hr = E_ACCESSDENIED;
    } else {
        DO_FILE_ID id = {info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow};
        AcquireSRWLockExclusive(&DoLock);
        if (create) {
            j->temp_id = id;
            j->has_temp = TRUE;
        } else if (!j->has_temp || memcmp(&j->temp_id, &id, sizeof(id))) {
            hr = E_ACCESSDENIED;
        }
        ReleaseSRWLockExclusive(&DoLock);
    }
    if (FAILED(hr)) {
        if (create) {
            FILE_DISPOSITION_INFO remove = {TRUE};
            SetFileInformationByHandle(h, FileDispositionInfo, &remove, sizeof(remove));
        }
        CloseHandle(h);
    } else {
        *out = h;
    }
    return hr;
}

static HRESULT dispose(DO_JOB *j, HANDLE h, LPCWSTR target)
{
    BOOL ok;
    if (target) {
        union {
            FILE_RENAME_INFO info;
            BYTE bytes[offsetof(FILE_RENAME_INFO, FileName) + MAX_PATH * sizeof(WCHAR)];
        } r = {0};
        size_t n = wcslen(target);
        r.info.FileNameLength = (DWORD)(n * sizeof(WCHAR));
        memcpy(r.info.FileName, target, (n + 1) * sizeof(WCHAR));
        /* No overwrite: a file created by another process while this download ran remains untouched. */
        ok = SetFileInformationByHandle(h, FileRenameInfo, &r.info,
                                        offsetof(FILE_RENAME_INFO, FileName) + (DWORD)((n + 1) * sizeof(WCHAR)));
    } else {
        FILE_DISPOSITION_INFO remove = {TRUE};
        ok = SetFileInformationByHandle(h, FileDispositionInfo, &remove, sizeof(remove));
    }
    if (!ok)
        return DoLastError();
    AcquireSRWLockExclusive(&DoLock);
    j->has_temp = FALSE;
    ReleaseSRWLockExclusive(&DoLock);
    return S_OK;
}

HRESULT DoCommitFile(DO_JOB *j, HANDLE token, BOOL finalize)
{
    if (!j->has_temp)
        return finalize && !j->stream ? DO_E_INVALID_STATE : S_OK;
    WCHAR target[MAX_PATH], temp[MAX_PATH];
    HRESULT hr = paths(j, target, temp);
    if (FAILED(hr))
        return hr;
    if (!XferRunAs(token))
        return E_ACCESSDENIED;
    HANDLE h;
    hr = temp_open(j, temp, FALSE, &h);
    if (SUCCEEDED(hr)) {
        LARGE_INTEGER size;
        if (finalize && (!GetFileSizeEx(h, &size) || size.QuadPart < 0 || (UINT64)size.QuadPart != j->status.BytesTransferred))
            hr = DO_E_HTTP_BLOCKSIZE_MISMATCH;
        else
            hr = dispose(j, h, finalize ? target : nullptr);
        CloseHandle(h);
    }
    if (!SetThreadToken(nullptr, nullptr))
        return CO_E_FAILEDTOIMPERSONATE_;
    return hr;
}

static HRESULT position(HANDLE h, UINT64 at, BOOL truncate)
{
    LARGE_INTEGER size = {.QuadPart = (LONGLONG)at};
    if (!SetFilePointerEx(h, size, nullptr, FILE_BEGIN) || (truncate && !SetEndOfFile(h)))
        return DoLastError();
    return S_OK;
}

/* Policy is read as the actual caller. No assumption that the guest's virtual NIC implies a particular host cost. */
static HRESULT check_policy(const DO_JOB *j)
{
    static const WCHAR key[] = L"SOFTWARE\\Policies\\Microsoft\\Windows\\DeliveryOptimization";
    DWORD mode = 0, bytes = sizeof(mode);
    LSTATUS s = RegGetValueW(HKEY_LOCAL_MACHINE, key, L"DODownloadMode", RRF_RT_REG_DWORD, nullptr, &mode, &bytes);
    if (s && s != ERROR_FILE_NOT_FOUND && s != ERROR_PATH_NOT_FOUND)
        return HRESULT_FROM_WIN32(s);
    if (!s && mode != 0 && mode != 1 && mode != 2 && mode != 3 && mode != 99)
        return DO_E_BLOCKED_BY_COST_TRANSFER_POLICY;
    static const WCHAR *const limits[] = {L"DOMaxDownloadBandwidth", L"DOMaxBackgroundDownloadBandwidth",
        L"DOMaxForegroundDownloadBandwidth", L"DOPercentageMaxDownloadBandwidth", L"DOPercentageMaxBackgroundBandwidth",
        L"DOPercentageMaxForegroundBandwidth", L"DODelayBackgroundDownloadFromHttp", L"DODelayForegroundDownloadFromHttp"};
    for (UINT i = 0; i < ARRAYSIZE(limits); ++i) {
        DWORD value = 0;
        bytes = sizeof(value);
        s = RegGetValueW(HKEY_LOCAL_MACHINE, key, limits[i], RRF_RT_REG_DWORD, nullptr, &value, &bytes);
        if (!s && value)
            return DO_E_BLOCKED_BY_COST_TRANSFER_POLICY;
        if (s && s != ERROR_FILE_NOT_FOUND && s != ERROR_PATH_NOT_FOUND)
            return HRESULT_FROM_WIN32(s);
    }
    DWORD cost = DoNumber(j, DODownloadProperty_CostPolicy, DODownloadCostPolicy_Standard);
    if (DoFlag(j, DODownloadProperty_DisallowOnCellular) ||
        (cost != DODownloadCostPolicy_Always && cost != DODownloadCostPolicy_Standard))
        return DO_E_BLOCKED_BY_COST_TRANSFER_POLICY;
    return S_OK;
}

typedef struct BODY {
    DO_RUN *run;
    HANDLE file;
    UINT64 first, length, base, count, expect;
    BOOL ranged, accepted, token_lost;
    HRESULT headers;
    ULONGLONG *last_progress;
} BODY;

static HRESULT total_for(const DO_JOB *j, UINT64 origin, UINT64 *out)
{
    if (origin != XFER_TO_END && origin > DO_MAX_FILE)
        return HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE);
    if (V_VT(&j->prop[DODownloadProperty_TotalSizeBytes]) == VT_UI8 &&
        origin != XFER_TO_END && V_UI8(&j->prop[DODownloadProperty_TotalSizeBytes]) != origin)
        return DO_E_HTTP_BLOCKSIZE_MISMATCH;
    if (!j->range_count) {
        *out = origin == XFER_TO_END ? 0 : origin;
        return S_OK;
    }
    UINT64 total = 0;
    for (UINT i = 0; i < j->range_count; ++i) {
        const DO_DOWNLOAD_RANGE *range = &j->ranges[i];
        if (origin != XFER_TO_END && (range->Offset >= origin ||
            (range->Length != XFER_TO_END && range->Length > origin - range->Offset)))
            return DO_E_INVALID_RANGE;
        if (range->Length == XFER_TO_END && origin == XFER_TO_END) {
            *out = 0;
            return S_OK;
        }
        UINT64 length = range->Length == XFER_TO_END ? origin - range->Offset : range->Length;
        if (length > DO_MAX_FILE - total)
            return DO_E_INVALID_RANGE;
        total += length;
    }
    *out = total;
    return S_OK;
}

static BOOL strong_etag(const WCHAR *p)
{
    size_t n = p ? wcslen(p) : 0;
    if (n < 2 || n >= 256 || p[0] != L'"' || p[n - 1] != L'"')
        return FALSE;
    for (size_t i = 1; i + 1 < n; ++i)
        if (p[i] <= 32 || p[i] > 126 || p[i] == L'"')
            return FALSE;
    return TRUE;
}

static void response_text(DO_JOB *j, DODownloadProperty id, const WCHAR *s, size_t maxlen)
{
    VariantClear(&j->prop[id]);
    if (s && wcslen(s) <= maxlen) {
        BSTR copy = SysAllocString(s);
        if (copy) {
            V_VT(&j->prop[id]) = VT_BSTR;
            V_BSTR(&j->prop[id]) = copy;
        }
    }
}

/* XferRun calls this before reading or delivering any body. The sink rejects every unvalidated response. */
static void headers_ready(void *ctx, const XFER_RESULT *r)
{
    BODY *b = ctx;
    DO_JOB *j = b->run->job;
    HRESULT hr = S_OK;
    UINT64 origin = XFER_TO_END, size = 0, expect = XFER_TO_END;
    WCHAR *etag = XferHeader(r->headers, L"ETag"), *encoding = XferHeader(r->headers, L"Content-Encoding");
    if (!r->status || !r->headers)
        hr = DO_E_UNEXPECTED_STATUS;
    else if (r->status == 416)
        hr = DO_E_INVALID_RANGE;
    else if (r->status < 200 || r->status >= 300)
        hr = (HRESULT)(0x80190000u | r->status);
    else if (encoding && _wcsicmp(encoding, L"identity"))
        hr = DO_E_HTTP_BLOCKSIZE_MISMATCH;
    else if (b->ranged) {
        if (r->status != 206)
            hr = DO_E_INSUFFICIENT_RANGE_SUPPORT;
        else if (!r->has_range || r->total == XFER_TO_END || r->range_first != b->first || r->range_last < b->first ||
                 r->range_last >= r->total || (b->length == XFER_TO_END ? r->range_last != r->total - 1 :
                                                  r->range_last - b->first + 1 != b->length))
            hr = DO_E_INVALID_RANGE;
        else {
            origin = r->total;
            expect = r->range_last - b->first + 1;
            if (r->has_length && r->length != expect)
                hr = DO_E_HTTP_BLOCKSIZE_MISMATCH;
        }
    } else if (r->status != 200 || r->has_range) {
        hr = DO_E_UNEXPECTED_STATUS;
    } else if (r->has_length) {
        expect = origin = r->length;
    }
    if (SUCCEEDED(hr) && j->etag[0] && (!strong_etag(etag) || wcscmp(etag, j->etag) || !r->final_url ||
                                         wcscmp(r->final_url, j->entity_url)))
        hr = DO_E_HTTP_BLOCKSIZE_MISMATCH;
    if (SUCCEEDED(hr) && j->origin_total != XFER_TO_END && origin != XFER_TO_END && origin != j->origin_total)
        hr = DO_E_HTTP_BLOCKSIZE_MISMATCH;
    if (SUCCEEDED(hr))
        hr = total_for(j, origin, &size);
    AcquireSRWLockExclusive(&DoLock);
    if (r->status) {
        V_VT(&j->prop[DODownloadProperty_HttpStatusCode]) = VT_UI4;
        V_UI4(&j->prop[DODownloadProperty_HttpStatusCode]) = r->status;
        response_text(j, DODownloadProperty_HttpResponseHeaders, r->headers, DO_MAX_HEADERS);
        response_text(j, DODownloadProperty_HttpServerIPAddress, r->address[0] ? r->address : nullptr, 63);
        BSTR uri = DoText(j, DODownloadProperty_Uri);
        response_text(j, DODownloadProperty_HttpRedirectionTarget,
                      r->final_url && wcscmp(r->final_url, uri) ? r->final_url : nullptr, DO_MAX_URI);
    }
    if (SUCCEEDED(hr)) {
        if (!j->etag[0] && strong_etag(etag) && r->final_url && wcslen(r->final_url) <= DO_MAX_URI &&
            SUCCEEDED(XferCheckUrl(r->final_url))) {
            wcscpy(j->etag, etag);
            wcscpy(j->entity_url, r->final_url);
        }
        if (origin != XFER_TO_END)
            j->origin_total = origin;
        j->status.BytesTotal = size;
        b->expect = expect;
        b->accepted = TRUE;
    }
    ReleaseSRWLockExclusive(&DoLock);
    LocalFree(etag);
    LocalFree(encoding);
    b->headers = hr;
}

static void progress(BODY *b, DWORD n)
{
    b->count += n;
    *b->last_progress = GetTickCount64();
    AcquireSRWLockExclusive(&DoLock);
    DO_JOB *j = b->run->job;
    j->status.BytesTransferred = b->base + b->count;
    if (j->status.State == DODownloadState_Transferring)
        DoNotifyLocked(j, FALSE);
    ReleaseSRWLockExclusive(&DoLock);
}

static HRESULT sink(void *ctx, UINT64 at, const void *data, DWORD len)
{
    BODY *b = ctx;
    if (!b->accepted)
        return FAILED(b->headers) ? b->headers : DO_E_UNEXPECTED_STATUS;
    if (at != b->first + b->count || len > DO_MAX_FILE - b->base - b->count ||
        (b->expect != XFER_TO_END && len > b->expect - b->count))
        return DO_E_HTTP_BLOCKSIZE_MISMATCH;
    const BYTE *pos = data;
    if (b->file != INVALID_HANDLE_VALUE) {
        while (len) {
            DWORD wrote = 0;
            if (!WriteFile(b->file, pos, len, &wrote, nullptr))
                return DoLastError();
            if (!wrote || wrote > len)
                return HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
            progress(b, wrote);
            len -= wrote;
            pos += wrote;
        }
        return S_OK;
    }
    ISequentialStream *stream = (void *)b->run->job->stream->typed;
    if (!SetThreadToken(nullptr, nullptr)) {
        b->token_lost = TRUE;
        return CO_E_FAILEDTOIMPERSONATE_;
    }
    HRESULT hr = S_OK;
    while (len) {
        if (WaitForSingleObject(b->run->cancel, 0) == WAIT_OBJECT_0) {
            hr = E_ABORT;
            break;
        }
        ULONG wrote = 0;
        hr = stream->lpVtbl->Write(stream, pos, len, &wrote);
        if (wrote > len) {
            hr = HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
            break;
        }
        if (wrote) {
            progress(b, wrote);
            len -= wrote;
            pos += wrote;
        }
        if (FAILED(hr) || !wrote) {
            if (SUCCEEDED(hr))
                hr = HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
            break;
        }
    }
    if (!XferRunAs(b->run->token)) {
        b->token_lost = TRUE;
        return CO_E_FAILEDTOIMPERSONATE_;
    }
    return hr;
}

static BOOL retryable(HRESULT hr, DWORD status)
{
    return status == 408 || status == 429 || status == 500 || status == 502 || status == 503 || status == 504 ||
           hr == HRESULT_FROM_WIN32(ERROR_WINHTTP_TIMEOUT) || hr == HRESULT_FROM_WIN32(ERROR_WINHTTP_CANNOT_CONNECT) ||
           hr == HRESULT_FROM_WIN32(ERROR_WINHTTP_NAME_NOT_RESOLVED) ||
           hr == HRESULT_FROM_WIN32(ERROR_WINHTTP_CONNECTION_ERROR) ||
           hr == HRESULT_FROM_WIN32(ERROR_WINHTTP_RESEND_REQUEST);
}

static void append_headers(WCHAR *headers, LPCWSTR more)
{
    if (more && *more) {
        wcscat(headers, more);
        if (headers[wcslen(headers) - 1] != L'\n')
            wcscat(headers, L"\r\n");
    }
}

static HRESULT fetch(HINTERNET session, BODY *b, DWORD *status, DWORD *after)
{
    DO_JOB *j = b->run->job;
    WCHAR headers[2 * DO_MAX_HEADERS + 512] = {0};
    LPCWSTR uri = j->entity_url[0] ? j->entity_url : DoText(j, DODownloadProperty_Uri);
    LPCWSTR auth = DoText(j, DODownloadProperty_HttpCustomAuthHeaders);
    BOOL secret = j->cert || (auth && *auth);
    if (secret && _wcsnicmp(uri, L"https://", 8))
        return E_ACCESSDENIED;
    append_headers(headers, DoText(j, DODownloadProperty_HttpCustomHeaders));
    append_headers(headers, auth);
    LPCWSTR cv = DoText(j, DODownloadProperty_CorrelationVector);
    if (cv && *cv) {
        wcscat(headers, L"MS-CV: ");
        append_headers(headers, cv);
    }
    if (b->ranged && j->etag[0]) {
        wcscat(headers, L"If-Range: ");
        append_headers(headers, j->etag);
    }
    XFER_REQUEST q = {
        .url = uri, .headers = headers, .range = b->ranged, .offset = b->first, .length = b->length,
        .revocation = DoNumber(j, DODownloadProperty_SecurityFlags, 0) == 1,
        .redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP, .has_redirect_policy = TRUE,
        .no_redirects = secret || j->etag[0] || DoFlag(j, DODownloadProperty_NetworkToken),
        .has_autologon = TRUE, .autologon = DoFlag(j, DODownloadProperty_NetworkToken) ?
                                                 WINHTTP_AUTOLOGON_SECURITY_LEVEL_MEDIUM : WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH,
        .client_cert = j->cert, .client_cert_size = j->cert ? sizeof(CERT_CONTEXT) : 0,
        .cancel = b->run->cancel, .active = &b->run->active, .write = sink, .context = b, .identity = TRUE,
        .headers_ready = headers_ready,
    };
    XFER_RESULT r;
    HRESULT hr = XferRun(session, &q, &r);
    *status = r.status;
    *after = r.retry_after;
    if (SUCCEEDED(hr) && !b->accepted)
        hr = FAILED(b->headers) ? b->headers : DO_E_UNEXPECTED_STATUS;
    if (SUCCEEDED(hr) && b->expect != XFER_TO_END && b->count != b->expect)
        hr = DO_E_HTTP_BLOCKSIZE_MISMATCH;
    XferFreeResult(&r);
    return hr;
}

/* Persist temp identity before writing data. State/offset is committed on pause and transfer completion. */
static HRESULT checkpoint_created(DO_RUN *run)
{
    DO_JOB *j = run->job;
    if (!DoFlag(j, DODownloadProperty_NonVolatile))
        return S_OK;
    if (!SetThreadToken(nullptr, nullptr))
        return CO_E_FAILEDTOIMPERSONATE_;
    AcquireSRWLockExclusive(&DoLock);
    HRESULT hr = DoStoreSaveLocked(j);
    if (SUCCEEDED(hr))
        hr = DoStoreFlushLocked();
    ReleaseSRWLockExclusive(&DoLock);
    if (!XferRunAs(run->token))
        return CO_E_FAILEDTOIMPERSONATE_;
    return hr;
}

HRESULT DoRunOrigin(DO_RUN *run)
{
    DO_JOB *j = run->job;
    HRESULT hr = S_OK;
    HANDLE file = INVALID_HANDLE_VALUE;
    BOOL as_owner = TRUE;
    UINT64 done = j->status.BytesTransferred;
    if (DoText(j, DODownloadProperty_LocalPath)) {
        WCHAR target[MAX_PATH], temp[MAX_PATH];
        hr = paths(j, target, temp);
        if (FAILED(hr))
            return hr;
        BOOL create = !j->has_temp;
        hr = temp_open(j, temp, create, &file);
        if (FAILED(hr))
            return hr;
        if (create) {
            hr = checkpoint_created(run);
            if (hr == CO_E_FAILEDTOIMPERSONATE_)
                as_owner = FALSE;
            if (FAILED(hr))
                goto cleanup;
        }
        LARGE_INTEGER size;
        if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || (UINT64)size.QuadPart < done) {
            hr = DO_E_HTTP_BLOCKSIZE_MISMATCH;
            goto cleanup;
        }
        if (done && !j->etag[0]) {
            done = 0;
            AcquireSRWLockExclusive(&DoLock);
            j->status.BytesTransferred = 0;
            j->origin_total = XFER_TO_END;
            ReleaseSRWLockExclusive(&DoLock);
        }
        if (FAILED(hr = position(file, done, TRUE)))
            goto cleanup;
    } else if (done && !j->etag[0]) {
        return DO_E_INSUFFICIENT_RANGE_SUPPORT;
    }
    if (WaitForSingleObject(run->cancel, 0) == WAIT_OBJECT_0) {
        hr = E_ABORT;
        goto cleanup;
    }
    hr = check_policy(j);
    if (FAILED(hr))
        goto cleanup;
    DWORD seconds = DoNumber(j, DODownloadProperty_NoProgressTimeoutSeconds,
                              DoFlag(j, DODownloadProperty_ForegroundPriority) ? 3600 : 10800);
    HINTERNET session = XferOpenSession(L"Microsoft-Delivery-Optimization/10.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                       seconds < 15 ? 1000 * seconds : 15000);
    if (!session) {
        hr = DoLastError();
        goto cleanup;
    }
    UINT64 base = 0;
    ULONGLONG last_progress = GetTickCount64();
    for (UINT i = 0; i < (j->range_count ? j->range_count : 1) && SUCCEEDED(hr); ++i) {
        UINT64 first = j->range_count ? j->ranges[i].Offset : 0;
        UINT64 length = j->range_count ? j->ranges[i].Length : XFER_TO_END;
        if (length == XFER_TO_END && j->origin_total != XFER_TO_END) {
            if (first > j->origin_total || (j->range_count && first == j->origin_total)) {
                hr = DO_E_INVALID_RANGE;
                break;
            }
            length = j->origin_total - first;
        }
        if (length != XFER_TO_END && length && done >= base + length) {
            base += length;
            continue;
        }
        for (UINT attempt = 0;; ++attempt) {
            UINT64 part = done - base;
            if (part && !j->etag[0]) {
                hr = DO_E_INSUFFICIENT_RANGE_SUPPORT;
                break;
            }
            if (base && !j->etag[0]) {
                hr = DO_E_INSUFFICIENT_RANGE_SUPPORT;
                break;
            }
            if (FAILED(hr = check_policy(j)))
                break;
            if (WaitForSingleObject(run->cancel, 0) == WAIT_OBJECT_0) {
                hr = E_ABORT;
                break;
            }
            BODY b = {.run = run, .file = file, .first = first + part,
                      .length = length == XFER_TO_END ? XFER_TO_END : length - part,
                      .base = done, .ranged = j->range_count || part, .headers = DO_E_UNEXPECTED_STATUS,
                      .last_progress = &last_progress};
            DWORD status = 0, retry_after = 0;
            hr = fetch(session, &b, &status, &retry_after);
            if (b.token_lost) {
                as_owner = FALSE;
                break;
            }
            if (SUCCEEDED(hr)) {
                done += b.count;
                if (length == XFER_TO_END && !j->range_count) {
                    AcquireSRWLockExclusive(&DoLock);
                    j->origin_total = done;
                    UINT64 total;
                    hr = total_for(j, done, &total);
                    if (SUCCEEDED(hr))
                        j->status.BytesTotal = total;
                    ReleaseSRWLockExclusive(&DoLock);
                }
                base = done;
                break;
            }
            BOOL transient = retryable(hr, status);
            /* Keep only a validated prefix; a body with a framing error cannot resume at its alleged end. */
            if (b.count && ((!transient && hr != E_ABORT) || (b.expect != XFER_TO_END && b.count >= b.expect))) {
                if (file != INVALID_HANDLE_VALUE) {
                    HRESULT reset = position(file, done, TRUE);
                    if (FAILED(reset)) {
                        hr = reset;
                        break;
                    }
                    AcquireSRWLockExclusive(&DoLock);
                    j->status.BytesTransferred = done;
                    ReleaseSRWLockExclusive(&DoLock);
                } else {
                    /* A stream cannot be rolled back; prevent another run from appending to it. */
                    j->stream_failed = TRUE;
                    break;
                }
            } else {
                done += b.count;
            }
            if (!transient || hr == E_ABORT)
                break;
            if (attempt >= 4 || GetTickCount64() - last_progress >= 1000ull * seconds) {
                AcquireSRWLockExclusive(&DoLock);
                j->status.ExtendedError = hr;
                ReleaseSRWLockExclusive(&DoLock);
                hr = DO_E_DOWNLOAD_NO_PROGRESS;
                break;
            }
            DWORD delay = retry_after ? (retry_after > 30 ? 30 : retry_after) * 1000 : 250u << attempt;
            if (WaitForSingleObject(run->cancel, delay) == WAIT_OBJECT_0) {
                hr = E_ABORT;
                break;
            }
        }
    }
    WinHttpCloseHandle(session);
cleanup:
    if (file != INVALID_HANDLE_VALUE) {
        if (as_owner) {
            AcquireSRWLockShared(&DoLock);
            BOOL aborting = j->status.State == DODownloadState_Aborted;
            ReleaseSRWLockShared(&DoLock);
            if (aborting) {
                HRESULT removed = dispose(j, file, nullptr);
                if (FAILED(removed))
                    hr = removed;
            } else if (!FlushFileBuffers(file)) {
                hr = DoLastError();
                AcquireSRWLockExclusive(&DoLock);
                /* Any unflushed bytes are not a safe restart checkpoint. */
                j->status.BytesTransferred = 0;
                ReleaseSRWLockExclusive(&DoLock);
            }
        }
        CloseHandle(file);
    }
    return hr;
}
