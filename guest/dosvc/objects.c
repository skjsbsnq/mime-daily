/* SPDX-License-Identifier: LGPL-2.1-only
 * Public DO objects based on the ABI and object model in Mime upstream ff2d567f.
 */
#include "dosvc.h"
#include <mime/ntrtlsec.h>

WINBASEAPI BOOL WINAPI IsTokenRestricted(HANDLE token);

HRESULT DoCallerOpen(DO_CALLER *c)
{
    memset(c, 0, sizeof(*c));
    HRESULT hr = CoImpersonateClient();
    if (FAILED(hr))
        return E_ACCESSDENIED;
    const DWORD access = TOKEN_QUERY_ | TOKEN_DUPLICATE_ | TOKEN_IMPERSONATE_;
    BOOL opened = OpenThreadToken(GetCurrentThread(), access, TRUE, &c->token) ||
                  OpenThreadToken(GetCurrentThread(), access, FALSE, &c->token);
    hr = CoRevertToSelf();
    if (FAILED(hr))
        SetThreadToken(nullptr, nullptr);
    if (!opened || FAILED(hr))
        goto denied;

    DWORD level, app_container, bytes;
    BYTE label[sizeof(PVOID) * 2 + SECURITY_MAX_SID_SIZE];
    if (!GetTokenInformation(c->token, TOKEN_IMPERSONATION_LEVEL_CLASS_, &level, sizeof(level), &bytes) ||
        level < SECURITY_IMPERSONATION_ || IsTokenRestricted(c->token) ||
        !GetTokenInformation(c->token, 29 /* TokenIsAppContainer */, &app_container, sizeof(app_container), &bytes) ||
        app_container ||
        !GetTokenInformation(c->token, TOKEN_ELEVATION_CLASS_, &c->elevated, sizeof(c->elevated), &bytes) ||
        !GetTokenInformation(c->token, TOKEN_INTEGRITY_CLASS_, label, sizeof(label), &bytes))
        goto denied;
    PSID sid = *(PSID *)label;
    if (!RtlValidSid(sid) || !*RtlSubAuthorityCountSid(sid))
        goto denied;
    c->integrity = *RtlSubAuthoritySid(sid, *RtlSubAuthorityCountSid(sid) - 1);
    if (c->integrity < 0x2000 /* medium */)
        goto denied;
    c->sid = XferTokenSid(c->token);
    if (!c->sid || !_wcsicmp(c->sid, L"S-1-5-7") || wcslen(c->sid) >= ARRAYSIZE(((DO_JOB *)0)->sid))
        goto denied;
    return S_OK;
denied:
    DoCallerClose(c);
    return E_ACCESSDENIED;
}

void DoCallerClose(DO_CALLER *c)
{
    if (c->token)
        CloseHandle(c->token);
    CoTaskMemFree(c->sid);
}

BOOL DoVisible(const DO_JOB *j, const DO_CALLER *c)
{
    return c->integrity >= j->integrity && (!j->elevated || c->elevated) && !_wcsicmp(j->sid, c->sid);
}

HRESULT DoCheckLocked(const DO_JOB *j, const DO_CALLER *c)
{
    if (!DoAccepting || !j->linked)
        return DO_E_NO_SERVICE;
    return DoVisible(j, c) ? S_OK : E_ACCESSDENIED;
}

void DoRefAdd(DO_REF *r)
{
    if (r)
        InterlockedIncrement(&r->refs);
}

void DoRefRelease(DO_REF *r)
{
    if (r && !InterlockedDecrement(&r->refs)) {
        r->typed->lpVtbl->Release(r->typed);
        r->original->lpVtbl->Release(r->original);
        LocalFree(r);
    }
}

static HRESULT make_ref(const VARIANT *value, REFIID iid, DO_REF **out)
{
    *out = nullptr;
    if (V_VT(value) == VT_EMPTY || V_VT(value) == VT_NULL || (V_VT(value) == VT_UNKNOWN && !V_UNKNOWN(value)))
        return S_OK;
    if (V_VT(value) != VT_UNKNOWN)
        return E_INVALIDARG;
    DO_REF *r = LocalAlloc(LMEM_ZEROINIT, sizeof(*r));
    if (!r)
        return E_OUTOFMEMORY;
    r->original = V_UNKNOWN(value);
    HRESULT hr = r->original->lpVtbl->QueryInterface(r->original, iid, (void **)&r->typed);
    if (FAILED(hr) || !r->typed) {
        LocalFree(r);
        return FAILED(hr) ? hr : E_NOINTERFACE;
    }
    r->original->lpVtbl->AddRef(r->original);
    r->refs = 1;
    *out = r;
    return S_OK;
}

static const VARTYPE prop_types[DO_PROP_COUNT] = {
    VT_BSTR, VT_BSTR, VT_BSTR, VT_BSTR, VT_BSTR, VT_BSTR, VT_UI4, VT_UI4, VT_UI4, VT_UI4, VT_UI4,
    VT_BOOL, VT_BOOL, VT_UNKNOWN, VT_UNKNOWN, VT_ARRAY | VT_UI1, VT_BOOL, VT_BSTR, VT_BSTR, VT_BSTR, VT_BOOL,
    VT_UI8, VT_BOOL, VT_BSTR, VT_BOOL, VT_BOOL, VT_BSTR, VT_BSTR, VT_BSTR, VT_UI4,
};

static BOOL header_eq(const WCHAR *first, const WCHAR *last, const WCHAR *name)
{
    size_t n = last - first;
    return wcslen(name) == n && !_wcsnicmp(first, name, n);
}

/* The origin helper owns representation and framing headers. Auth headers are a separate, nonpersistent property. */
static HRESULT check_headers(const WCHAR *p, BOOL auth)
{
    static const WCHAR *const reserved[] = {L"Range", L"If-Range", L"Accept-Encoding", L"Host", L"Content-Length",
        L"Transfer-Encoding", L"Connection", L"Expect", L"Upgrade", L"Trailer", L"TE", L"Cookie"};
    while (*p) {
        const WCHAR *name = p;
        while ((*p >= L'a' && *p <= L'z') || (*p >= L'A' && *p <= L'Z') || (*p >= L'0' && *p <= L'9') || *p == L'-')
            ++p;
        if (p == name || *p != L':')
            return E_INVALIDARG;
        BOOL is_auth = header_eq(name, p, L"Authorization") || header_eq(name, p, L"Proxy-Authorization");
        if (auth != is_auth)
            return E_INVALIDARG;
        for (UINT i = 0; i < ARRAYSIZE(reserved); i++)
            if (header_eq(name, p, reserved[i]))
                return E_INVALIDARG;
        for (++p; *p && *p != L'\r'; ++p)
            if ((*p < 0x20 && *p != L'\t') || *p > 0x7e)
                return E_INVALIDARG;
        if (*p) {
            if (p[1] != L'\n')
                return E_INVALIDARG;
            p += 2;
        }
    }
    return S_OK;
}

HRESULT DoValidateProperty(DODownloadProperty id, const VARIANT *value)
{
    if (V_VT(value) != prop_types[id])
        return E_INVALIDARG;
    if (V_VT(value) == VT_BOOL && V_BOOL(value) != VARIANT_FALSE && V_BOOL(value) != VARIANT_TRUE)
        return E_INVALIDARG;
    if (V_VT(value) == VT_BSTR) {
        BSTR text = V_BSTR(value);
        UINT limit = id == DODownloadProperty_Uri ? DO_MAX_URI :
                     id == DODownloadProperty_LocalPath ? MAX_PATH - 1 : DO_MAX_HEADERS;
        if (!text || SysStringLen(text) > limit || SysStringLen(text) != wcslen(text))
            return E_INVALIDARG;
    }
    switch (id) {
    case DODownloadProperty_Uri:
        return XferCheckUrl(V_BSTR(value));
    case DODownloadProperty_LocalPath:
        return DoValidatePath(V_BSTR(value));
    case DODownloadProperty_CostPolicy:
        return V_UI4(value) <= DODownloadCostPolicy_NoCellular ? S_OK : E_INVALIDARG;
    case DODownloadProperty_SecurityFlags:
        return V_UI4(value) <= 1 ? S_OK : DO_E_UNSUPPORTED;
    case DODownloadProperty_CallbackFreqPercent:
        return V_UI4(value) && V_UI4(value) <= 100 ? S_OK : E_INVALIDARG;
    case DODownloadProperty_CallbackFreqSeconds:
    case DODownloadProperty_NoProgressTimeoutSeconds:
        return V_UI4(value) && V_UI4(value) <= 86400 ? S_OK : E_INVALIDARG;
    case DODownloadProperty_TotalSizeBytes:
        return V_UI8(value) <= DO_MAX_FILE ? S_OK : HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE);
    case DODownloadProperty_DecryptionInfo:
    case DODownloadProperty_IntegrityCheckInfo:
        return DO_E_UNSUPPORTED;
    case DODownloadProperty_IntegrityCheckMandatory:
    case DODownloadProperty_HttpAllowSecureToNonSecureRedirect:
        return V_BOOL(value) == VARIANT_FALSE ? S_OK : DO_E_UNSUPPORTED;
    case DODownloadProperty_HttpCustomHeaders:
    case DODownloadProperty_HttpCustomAuthHeaders:
        return check_headers(V_BSTR(value), id == DODownloadProperty_HttpCustomAuthHeaders);
    case DODownloadProperty_CorrelationVector:
        if (SysStringLen(V_BSTR(value)) > 127)
            return E_INVALIDARG;
        for (const WCHAR *p = V_BSTR(value); *p; ++p)
            if (*p < 0x21 || *p > 0x7e)
                return E_INVALIDARG;
        return S_OK;
    default:
        return S_OK;
    }
}

static DO_JOB *job(IDODownload *iface) { return CONTAINING_RECORD(iface, DO_JOB, iface); }

static HRESULT STDMETHODCALLTYPE download_qi(IDODownload *iface, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IDODownload))
        return E_NOINTERFACE;
    DoAddRef(job(iface));
    *out = iface;
    return S_OK;
}
static ULONG STDMETHODCALLTYPE download_addref(IDODownload *iface) { return InterlockedIncrement(&job(iface)->refs); }
static ULONG STDMETHODCALLTYPE download_release(IDODownload *iface) { return DoRelease(job(iface)); }

static HRESULT STDMETHODCALLTYPE download_start(IDODownload *iface, const DO_DOWNLOAD_RANGES_INFO *ranges)
{
    DO_CALLER c;
    HRESULT hr = DoCallerOpen(&c);
    if (SUCCEEDED(hr)) {
        hr = DoStart(job(iface), &c, ranges);
        DoCallerClose(&c);
    }
    return hr;
}

static HRESULT state_call(IDODownload *iface, int operation)
{
    DO_CALLER c;
    HRESULT hr = DoCallerOpen(&c);
    if (SUCCEEDED(hr)) {
        hr = operation == 0 ? DoPause(job(iface), &c) : DoCloseJob(job(iface), &c, operation == 2);
        DoCallerClose(&c);
    }
    return hr;
}
static HRESULT STDMETHODCALLTYPE download_pause(IDODownload *iface) { return state_call(iface, 0); }
static HRESULT STDMETHODCALLTYPE download_abort(IDODownload *iface) { return state_call(iface, 1); }
static HRESULT STDMETHODCALLTYPE download_finalize(IDODownload *iface) { return state_call(iface, 2); }

static HRESULT STDMETHODCALLTYPE download_status(IDODownload *iface, DO_DOWNLOAD_STATUS *status)
{
    if (!status)
        return E_POINTER;
    memset(status, 0, sizeof(*status));
    DO_CALLER c;
    HRESULT hr = DoCallerOpen(&c);
    if (SUCCEEDED(hr)) {
        AcquireSRWLockShared(&DoLock);
        hr = DoCheckLocked(job(iface), &c);
        if (SUCCEEDED(hr))
            *status = job(iface)->status;
        ReleaseSRWLockShared(&DoLock);
        DoCallerClose(&c);
    }
    return hr;
}

static HRESULT get_value(DO_JOB *j, DODownloadProperty id, VARIANT *value, DO_REF **ref)
{
    switch (id) {
    case DODownloadProperty_Id:
        V_VT(value) = VT_BSTR;
        V_BSTR(value) = SysAllocString(j->id_text);
        return V_BSTR(value) ? S_OK : E_OUTOFMEMORY;
    case DODownloadProperty_CallbackInterface:
    case DODownloadProperty_StreamInterface:
        *ref = id == DODownloadProperty_CallbackInterface ? j->callback : j->stream;
        DoRefAdd(*ref);
        return *ref ? S_OK : HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    case DODownloadProperty_SecurityContext:
    case DODownloadProperty_NetworkToken:
    case DODownloadProperty_DecryptionInfo:
    case DODownloadProperty_IntegrityCheckInfo:
    case DODownloadProperty_HttpCustomAuthHeaders:
        return DO_E_WRITE_ONLY_PROPERTY;
    case DODownloadProperty_TotalSizeBytes:
        if (j->origin_total != XFER_TO_END) {
            V_VT(value) = VT_UI8;
            V_UI8(value) = j->origin_total;
            return S_OK;
        }
        break;
    default:
        break;
    }
    if (V_VT(&j->prop[id]) != VT_EMPTY)
        return VariantCopy(value, &j->prop[id]);
    switch (id) {
    case DODownloadProperty_CostPolicy:
        V_UI4(value) = DoFlag(j, DODownloadProperty_ForegroundPriority) ? DODownloadCostPolicy_Always :
                                                                      DODownloadCostPolicy_Standard;
        break;
    case DODownloadProperty_SecurityFlags:
        V_UI4(value) = 0;
        break;
    case DODownloadProperty_CallbackFreqSeconds:
        V_UI4(value) = 1;
        break;
    case DODownloadProperty_NoProgressTimeoutSeconds:
        V_UI4(value) = DoFlag(j, DODownloadProperty_ForegroundPriority) ? 3600 : 10800;
        break;
    default:
        if (prop_types[id] != VT_BOOL)
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        V_VT(value) = VT_BOOL;
        V_BOOL(value) = VARIANT_FALSE;
        return S_OK;
    }
    V_VT(value) = VT_UI4;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE download_get(IDODownload *iface, DODownloadProperty id, VARIANT *value)
{
    if (!value)
        return E_POINTER;
    VariantInit(value);
    if ((unsigned)id >= DO_PROP_COUNT)
        return DO_E_UNKNOWN_PROPERTY_ID;
    DO_CALLER c;
    HRESULT hr = DoCallerOpen(&c);
    if (FAILED(hr))
        return hr;
    DO_REF *r = nullptr;
    AcquireSRWLockShared(&DoLock);
    hr = DoCheckLocked(job(iface), &c);
    if (SUCCEEDED(hr))
        hr = get_value(job(iface), id, value, &r);
    ReleaseSRWLockShared(&DoLock);
    if (r) {
        r->original->lpVtbl->AddRef(r->original);
        V_VT(value) = VT_UNKNOWN;
        V_UNKNOWN(value) = r->original;
        DoRefRelease(r);
    }
    if (FAILED(hr))
        VariantClear(value);
    DoCallerClose(&c);
    return hr;
}

static HRESULT certificate(const VARIANT *value, PCCERT_CONTEXT *out)
{
    *out = nullptr;
    if (V_VT(value) == VT_EMPTY)
        return S_OK;
    if (V_VT(value) != (VT_ARRAY | VT_UI1) || !V_ARRAY(value) || SafeArrayGetDim(V_ARRAY(value)) != 1)
        return E_INVALIDARG;
    SAFEARRAY *array = V_ARRAY(value);
    LONG low, high;
    if (FAILED(SafeArrayGetLBound(array, 1, &low)) || FAILED(SafeArrayGetUBound(array, 1, &high)) ||
        high < low || (INT64)high - low + 1 > 65536 || array->cbElements != 1)
        return E_INVALIDARG;
    void *data;
    HRESULT hr = SafeArrayAccessData(array, &data);
    if (FAILED(hr))
        return hr;
    if (!CertAddSerializedElementToStore(nullptr, data, (DWORD)((INT64)high - low + 1), 1, 0, 2, nullptr,
                                         (const void **)out))
        hr = DoLastError();
    SafeArrayUnaccessData(array);
    return hr;
}

static HRESULT STDMETHODCALLTYPE download_set(IDODownload *iface, DODownloadProperty id, const VARIANT *value)
{
    if (!value)
        return E_POINTER;
    if ((unsigned)id >= DO_PROP_COUNT)
        return DO_E_UNKNOWN_PROPERTY_ID;
    if (id == DODownloadProperty_Id || id >= DODownloadProperty_HttpRedirectionTarget)
        return DO_E_READ_ONLY_PROPERTY;
    DO_CALLER c;
    HRESULT hr = DoCallerOpen(&c);
    if (FAILED(hr))
        return hr;
    DO_JOB *j = job(iface);
    AcquireSRWLockShared(&DoLock);
    hr = DoCheckLocked(j, &c);
    ReleaseSRWLockShared(&DoLock);
    if (FAILED(hr)) {
        DoCallerClose(&c);
        return hr;
    }
    DO_REF *ref = nullptr;
    PCCERT_CONTEXT cert = nullptr;
    VARIANT next = {0};
    if (id == DODownloadProperty_CallbackInterface || id == DODownloadProperty_StreamInterface)
        hr = make_ref(value, id == DODownloadProperty_CallbackInterface ? &IID_IDODownloadStatusCallback :
                                                                        &IID_ISequentialStream, &ref);
    else if (id == DODownloadProperty_SecurityContext)
        hr = certificate(value, &cert);
    else if (SUCCEEDED(hr = DoValidateProperty(id, value)))
        hr = VariantCopy(&next, value);
    if (SUCCEEDED(hr)) {
        AcquireSRWLockExclusive(&DoLock);
        hr = DoCheckLocked(j, &c);
        if (SUCCEEDED(hr) && (DoTerminal(j) || j->mutating ||
            (j->run && id != DODownloadProperty_CallbackInterface)))
            hr = DO_E_INVALID_STATE;
        if (SUCCEEDED(hr) && j->frozen && (id == DODownloadProperty_Uri || id == DODownloadProperty_LocalPath ||
            id == DODownloadProperty_StreamInterface || id == DODownloadProperty_TotalSizeBytes))
            hr = DO_E_INVALID_STATE;
        if (SUCCEEDED(hr)) {
            switch (id) {
            case DODownloadProperty_CallbackInterface: {
                DO_REF *old = j->callback;
                j->callback = ref;
                j->notify_count = 0;
                ref = old;
                break;
            }
            case DODownloadProperty_StreamInterface:
                if (ref && (DoText(j, DODownloadProperty_LocalPath) || DoFlag(j, DODownloadProperty_NonVolatile)))
                    hr = DO_E_SINK_SET;
                else {
                    DO_REF *old = j->stream;
                    j->stream = ref;
                    ref = old;
                }
                break;
            case DODownloadProperty_SecurityContext: {
                PCCERT_CONTEXT old = j->cert;
                j->cert = cert;
                cert = old;
                break;
            }
            default:
                if ((id == DODownloadProperty_LocalPath || (id == DODownloadProperty_NonVolatile &&
                     V_BOOL(value) == VARIANT_TRUE)) && j->stream)
                    hr = DO_E_SINK_SET;
                else {
                    VARIANT old = j->prop[id];
                    j->prop[id] = next;
                    next = old;
                    if (DoFlag(j, DODownloadProperty_NonVolatile))
                        hr = DoStoreSaveLocked(j);
                    else if (id == DODownloadProperty_NonVolatile && V_VT(&old) == VT_BOOL &&
                             V_BOOL(&old) == VARIANT_TRUE)
                        hr = DoStoreRemoveLocked(j);
                    if (FAILED(hr)) {
                        next = j->prop[id];
                        j->prop[id] = old;
                    }
                }
                break;
            }
        }
        ReleaseSRWLockExclusive(&DoLock);
    }
    if (cert)
        CertFreeCertificateContext(cert);
    DoRefRelease(ref);
    VariantClear(&next);
    DoCallerClose(&c);
    return hr;
}

const IDODownloadVtbl DoDownloadVtbl = {download_qi, download_addref, download_release, download_start, download_pause,
    download_abort, download_finalize, download_status, download_get, download_set};
