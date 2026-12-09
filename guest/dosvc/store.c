/* SPDX-License-Identifier: LGPL-2.1-only
 * Versioned DO origin state. Unlike the ff2d567f store this never redirects, resets, or migrates a foreign DO store.
 */
#include "dosvc.h"

#define STORE_MAGIC 0x314f444du
#define STORE_VERSION 1u
#define STORE_FROZEN 1u
#define STORE_TEMP 2u
#define STORE_ELEVATED 4u
#define STORE_AUTH 8u
#define STORE_CERT 16u
#define STORE_FLAGS 31u

/* Each job is a single registry value. Fields written with a stored byte count are checked before allocation/use. */
typedef struct JOB_RECORD {
    DWORD magic, version, bytes, flags;
    GUID id;
    DWORD state, integrity, ranges, props;
    UINT64 transferred, total, origin;
    DO_FILE_ID temp_id;
    WCHAR sid[192], etag[256], entity_url[DO_MAX_URI + 1];
    DO_DOWNLOAD_RANGE range[DO_MAX_RANGES];
} JOB_RECORD;

typedef struct PROP_RECORD {
    USHORT prop, vt;
    DWORD bytes;
} PROP_RECORD;

#define STORE_CAP (sizeof(JOB_RECORD) + 4 * (DO_MAX_HEADERS + 1) * sizeof(WCHAR) + 8192)
static HKEY g_store;

/* Never write auth headers, a certificate/private-key reference, an interface, or transient response headers. */
static const DODownloadProperty persisted[] = {
    DODownloadProperty_Uri, DODownloadProperty_ContentId, DODownloadProperty_DisplayName, DODownloadProperty_LocalPath,
    DODownloadProperty_HttpCustomHeaders, DODownloadProperty_CostPolicy, DODownloadProperty_SecurityFlags,
    DODownloadProperty_CallbackFreqPercent, DODownloadProperty_CallbackFreqSeconds, DODownloadProperty_NoProgressTimeoutSeconds,
    DODownloadProperty_ForegroundPriority, DODownloadProperty_BlockingMode, DODownloadProperty_NetworkToken,
    DODownloadProperty_CorrelationVector, DODownloadProperty_TotalSizeBytes, DODownloadProperty_DisallowOnCellular,
    DODownloadProperty_IntegrityCheckMandatory, DODownloadProperty_HttpAllowSecureToNonSecureRedirect,
};

static BOOL allowed_property(DWORD id)
{
    for (UINT i = 0; i < ARRAYSIZE(persisted); ++i)
        if ((DWORD)persisted[i] == id)
            return TRUE;
    return FALSE;
}

static DWORD prop_bytes(const VARIANT *v)
{
    switch (V_VT(v)) {
    case VT_BSTR: return (SysStringLen(V_BSTR(v)) + 1) * sizeof(WCHAR);
    case VT_UI4: return sizeof(DWORD);
    case VT_UI8: return sizeof(UINT64);
    case VT_BOOL: return sizeof(VARIANT_BOOL);
    default: return 0;
    }
}

HRESULT DoStoreSaveLocked(DO_JOB *j)
{
    if (!g_store)
        return DO_E_NO_SERVICE;
    size_t length = sizeof(JOB_RECORD);
    for (UINT i = 0; i < ARRAYSIZE(persisted); ++i) {
        DWORD length_i = prop_bytes(&j->prop[persisted[i]]);
        if (length_i)
            length += sizeof(PROP_RECORD) + length_i;
    }
    if (length > STORE_CAP)
        return HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE);
    JOB_RECORD *rec = LocalAlloc(LMEM_ZEROINIT, length);
    if (!rec)
        return E_OUTOFMEMORY;
    rec->magic = STORE_MAGIC;
    rec->version = STORE_VERSION;
    rec->bytes = (DWORD)length;
    rec->id = j->id;
    rec->integrity = j->integrity;
    BSTR auth = DoText(j, DODownloadProperty_HttpCustomAuthHeaders);
    rec->flags = (j->frozen ? STORE_FROZEN : 0) | (j->has_temp ? STORE_TEMP : 0) |
                 (j->elevated ? STORE_ELEVATED : 0) | ((j->need_auth || (auth && *auth)) ? STORE_AUTH : 0) |
                 ((j->need_cert || j->cert) ? STORE_CERT : 0);
    rec->state = j->status.State == DODownloadState_Transferring ? DODownloadState_Paused : j->status.State;
    rec->transferred = j->has_temp ? j->status.BytesTransferred : 0;
    rec->total = j->status.BytesTotal;
    rec->origin = j->origin_total;
    rec->temp_id = j->temp_id;
    wcscpy(rec->sid, j->sid);
    wcscpy(rec->etag, j->etag);
    wcscpy(rec->entity_url, j->entity_url);
    rec->ranges = j->range_count;
    memcpy(rec->range, j->ranges, j->range_count * sizeof(*j->ranges));
    BYTE *p = (BYTE *)(rec + 1);
    for (UINT i = 0; i < ARRAYSIZE(persisted); ++i) {
        VARIANT *v = &j->prop[persisted[i]];
        PROP_RECORD entry = {(USHORT)persisted[i], V_VT(v), prop_bytes(v)};
        if (!entry.bytes)
            continue;
        const void *data = entry.vt == VT_BSTR ? (const void *)V_BSTR(v) :
                           entry.vt == VT_UI4 ? (const void *)&V_UI4(v) :
                           entry.vt == VT_UI8 ? (const void *)&V_UI8(v) : (const void *)&V_BOOL(v);
        memcpy(p, &entry, sizeof(entry));
        p += sizeof(entry);
        memcpy(p, data, entry.bytes);
        p += entry.bytes;
        ++rec->props;
    }
    LSTATUS s = RegSetValueExW(g_store, j->id_text, 0, REG_BINARY, (const BYTE *)rec, rec->bytes);
    LocalFree(rec);
    return HRESULT_FROM_WIN32(s);
}

HRESULT DoStoreFlushLocked(void)
{
    return g_store ? HRESULT_FROM_WIN32(RegFlushKey(g_store)) : DO_E_NO_SERVICE;
}

HRESULT DoStoreRemoveLocked(DO_JOB *j)
{
    if (!g_store)
        return DO_E_NO_SERVICE;
    LSTATUS s = RegDeleteValueW(g_store, j->id_text);
    return s == ERROR_FILE_NOT_FOUND ? S_OK : HRESULT_FROM_WIN32(s);
}

static BOOL etag_valid(const WCHAR *etag)
{
    size_t n = wcslen(etag);
    if (!n)
        return TRUE;
    if (n < 2 || etag[0] != L'"' || etag[n - 1] != L'"')
        return FALSE;
    for (size_t i = 1; i + 1 < n; ++i)
        if (etag[i] <= 32 || etag[i] > 126 || etag[i] == L'"')
            return FALSE;
    return TRUE;
}

static HRESULT restore_prop(DO_JOB *j, const PROP_RECORD *record, const BYTE *p)
{
    if (!allowed_property(record->prop) || V_VT(&j->prop[record->prop]) != VT_EMPTY)
        return E_INVALIDARG;
    VARIANT *v = &j->prop[record->prop];
    V_VT(v) = record->vt;
    switch (record->vt) {
    case VT_BSTR: {
        const WCHAR *str = (const WCHAR *)p;
        DWORD count = record->bytes / sizeof(WCHAR);
        if (record->bytes % sizeof(WCHAR) || !count || count > DO_MAX_HEADERS + 1 || str[count - 1] ||
            wcsnlen(str, count) != count - 1)
            return E_INVALIDARG;
        V_BSTR(v) = SysAllocStringLen(str, count - 1);
        if (!V_BSTR(v))
            return E_OUTOFMEMORY;
        break;
    }
    case VT_BOOL:
        if (record->bytes != sizeof(VARIANT_BOOL))
            return E_INVALIDARG;
        memcpy(&V_BOOL(v), p, sizeof(VARIANT_BOOL));
        break;
    case VT_UI4:
        if (record->bytes != sizeof(DWORD))
            return E_INVALIDARG;
        memcpy(&V_UI4(v), p, sizeof(DWORD));
        break;
    case VT_UI8:
        if (record->bytes != sizeof(UINT64))
            return E_INVALIDARG;
        memcpy(&V_UI8(v), p, sizeof(UINT64));
        break;
    default:
        VariantInit(v);
        return E_INVALIDARG;
    }
    return DoValidateProperty(record->prop, v);
}

static HRESULT restore(const JOB_RECORD *r, DWORD bytes, LPCWSTR name, DO_JOB **out)
{
    *out = nullptr;
    if (bytes < sizeof(*r) || r->magic != STORE_MAGIC || r->version != STORE_VERSION || r->bytes != bytes ||
        (r->flags & ~STORE_FLAGS) || r->integrity < 0x2000 || r->integrity > 0x5000 ||
        r->ranges > DO_MAX_RANGES || r->props > ARRAYSIZE(persisted) || r->transferred > DO_MAX_FILE ||
        r->total > DO_MAX_FILE || (r->origin != XFER_TO_END && r->origin > DO_MAX_FILE) ||
        (r->total && r->transferred > r->total) ||
        (r->state != DODownloadState_Created && r->state != DODownloadState_Paused &&
         r->state != DODownloadState_Transferred && r->state != DODownloadState_Aborted) ||
        ((r->flags & STORE_TEMP) && !(r->temp_id.high || r->temp_id.low)) ||
        (!(r->flags & STORE_TEMP) && (r->transferred || r->state == DODownloadState_Transferred)) ||
        ((r->flags & STORE_TEMP) && !(r->flags & STORE_FROZEN)) ||
        wcsnlen(r->sid, ARRAYSIZE(r->sid)) == ARRAYSIZE(r->sid) ||
        wcsnlen(r->etag, ARRAYSIZE(r->etag)) == ARRAYSIZE(r->etag) ||
        wcsnlen(r->entity_url, ARRAYSIZE(r->entity_url)) == ARRAYSIZE(r->entity_url) || !etag_valid(r->etag) ||
        (!!r->etag[0] != !!r->entity_url[0]) || (r->entity_url[0] && FAILED(XferCheckUrl(r->entity_url))) ||
        FAILED(DoValidateRanges(r->range, r->ranges)))
        return E_INVALIDARG;
    PSID sid;
    if (!ConvertStringSidToSidW(r->sid, &sid))
        return E_INVALIDARG;
    LocalFree(sid);
    DO_JOB *j = DoAllocJob(&r->id, r->sid, r->integrity, (r->flags & STORE_ELEVATED) != 0);
    if (!j)
        return E_OUTOFMEMORY;
    HRESULT hr = E_INVALIDARG;
    if (_wcsicmp(name, j->id_text))
        goto failed;
    const BYTE *p = (const BYTE *)(r + 1), *end = (const BYTE *)r + bytes;
    for (UINT i = 0; i < r->props; ++i) {
        if ((size_t)(end - p) < sizeof(PROP_RECORD))
            goto invalid;
        PROP_RECORD record;
        memcpy(&record, p, sizeof(record));
        p += sizeof(record);
        if (record.bytes % sizeof(WCHAR) || record.bytes > (size_t)(end - p))
            goto invalid;
        hr = restore_prop(j, &record, p);
        if (FAILED(hr))
            goto failed;
        p += record.bytes;
    }
    if (p != end || ((r->flags & STORE_FROZEN) && (!DoText(j, DODownloadProperty_LocalPath) ||
                                                   !DoText(j, DODownloadProperty_Uri))))
        goto invalid;
    j->frozen = (r->flags & STORE_FROZEN) != 0;
    j->has_temp = (r->flags & STORE_TEMP) != 0;
    j->need_auth = (r->flags & STORE_AUTH) != 0;
    j->need_cert = (r->flags & STORE_CERT) != 0;
    j->temp_id = r->temp_id;
    j->status.State = r->state;
    j->status.BytesTransferred = r->transferred;
    j->status.BytesTotal = r->total;
    j->origin_total = r->origin;
    j->range_count = r->ranges;
    memcpy(j->ranges, r->range, r->ranges * sizeof(*j->ranges));
    wcscpy(j->etag, r->etag);
    wcscpy(j->entity_url, r->entity_url);
    V_VT(&j->prop[DODownloadProperty_NonVolatile]) = VT_BOOL;
    V_BOOL(&j->prop[DODownloadProperty_NonVolatile]) = VARIANT_TRUE;
    *out = j;
    return S_OK;
invalid:
    hr = E_INVALIDARG;
failed:
    DoRelease(j);
    return hr;
}

HRESULT DoStoreOpen(void)
{
    /* This directory is private to the NetworkService account; never touch Windows' stock DO database. */
    LSTATUS s = RegCreateKeyExW(HKEY_USERS, L"S-1-5-20\\Software\\Mime\\DeliveryOptimization\\OriginJobsV1",
                               0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &g_store, nullptr);
    if (s)
        return HRESULT_FROM_WIN32(s);
    JOB_RECORD *rec = LocalAlloc(LMEM_FIXED, STORE_CAP);
    if (!rec)
        return E_OUTOFMEMORY;
    UINT count = 0;
    HRESULT hr = S_OK;
    for (DWORD i = 0;; ++i) {
        WCHAR name[37];
        DWORD chars = ARRAYSIZE(name), bytes = STORE_CAP, type;
        s = RegEnumValueW(g_store, i, name, &chars, nullptr, &type, (BYTE *)rec, &bytes);
        if (s == ERROR_NO_MORE_ITEMS)
            break;
        if (s == ERROR_MORE_DATA)
            continue;
        if (s) {
            hr = HRESULT_FROM_WIN32(s);
            break;
        }
        if (type != REG_BINARY || chars != 36)
            continue;
        DO_JOB *j;
        HRESULT decoded = restore(rec, bytes, name, &j);
        if (decoded == E_OUTOFMEMORY) {
            hr = decoded;
            break;
        }
        if (FAILED(decoded))
            continue; /* Preserve malformed/unknown-version entries for recovery, do not clear the store. */
        if (count == DO_MAX_JOBS) {
            DoRelease(j);
            hr = DO_E_BUSY;
            break;
        }
        ++count;
        j->next = DoJobs;
        DoJobs = j;
        j->linked = TRUE;
    }
    LocalFree(rec);
    return hr;
}

void DoStoreClose(void)
{
    if (g_store) {
        RegCloseKey(g_store);
        g_store = nullptr;
    }
}
