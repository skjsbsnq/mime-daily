/* SPDX-License-Identifier: LGPL-2.1-only
 * IDOManager and enumerator adapted from Mime upstream ff2d567f.
 */
#include "dosvc.h"

static LONG g_objects, g_locks;
void DoObjectLock(BOOL lock)
{
    if (lock)
        InterlockedIncrement(&g_objects);
    else
        InterlockedDecrement(&g_objects);
}
LONG DoObjects(void)
{
    return InterlockedCompareExchange(&g_objects, 0, 0) + InterlockedCompareExchange(&g_locks, 0, 0);
}

typedef struct DO_ENUM {
    IEnumUnknown iface;
    LONG refs;
    UINT index, count;
    WCHAR sid[192];
    DWORD integrity;
    BOOL elevated;
    DO_JOB *jobs[DO_MAX_JOBS];
} DO_ENUM;

static HRESULT STDMETHODCALLTYPE enum_qi(IEnumUnknown *self, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IEnumUnknown))
        return E_NOINTERFACE;
    InterlockedIncrement(&((DO_ENUM *)self)->refs);
    *out = self;
    return S_OK;
}
static ULONG STDMETHODCALLTYPE enum_addref(IEnumUnknown *self) { return InterlockedIncrement(&((DO_ENUM *)self)->refs); }
static ULONG STDMETHODCALLTYPE enum_release(IEnumUnknown *self)
{
    DO_ENUM *e = (DO_ENUM *)self;
    LONG n = InterlockedDecrement(&e->refs);
    if (!n) {
        for (UINT i = 0; i < e->count; ++i)
            DoRelease(e->jobs[i]);
        LocalFree(e);
        DoObjectLock(FALSE);
    }
    return n;
}

static HRESULT enum_open(DO_ENUM *e, DO_CALLER *c)
{
    HRESULT hr = DoCallerOpen(c);
    if (FAILED(hr))
        return hr;
    if (_wcsicmp(c->sid, e->sid) || c->integrity < e->integrity || (e->elevated && !c->elevated)) {
        DoCallerClose(c);
        return E_ACCESSDENIED;
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE enum_next(IEnumUnknown *self, ULONG count, IUnknown **out, ULONG *fetched)
{
    if (fetched)
        *fetched = 0;
    if (!out || (!fetched && count != 1))
        return E_POINTER;
    if (count > DO_MAX_JOBS)
        return E_INVALIDARG;
    DO_ENUM *e = (DO_ENUM *)self;
    DO_CALLER c;
    HRESULT hr = enum_open(e, &c);
    if (FAILED(hr))
        return hr;
    ULONG n = 0;
    AcquireSRWLockExclusive(&DoLock);
    if (DoAccepting) {
        while (n < count && e->index < e->count) {
            DO_JOB *j = e->jobs[e->index++];
            DoAddRef(j);
            out[n++] = (IUnknown *)&j->iface;
        }
        hr = n == count ? S_OK : S_FALSE;
    } else {
        hr = DO_E_NO_SERVICE;
    }
    ReleaseSRWLockExclusive(&DoLock);
    if (fetched)
        *fetched = n;
    DoCallerClose(&c);
    return hr;
}

static HRESULT STDMETHODCALLTYPE enum_skip(IEnumUnknown *self, ULONG count)
{
    DO_ENUM *e = (DO_ENUM *)self;
    DO_CALLER c;
    HRESULT hr = enum_open(e, &c);
    if (SUCCEEDED(hr)) {
        AcquireSRWLockExclusive(&DoLock);
        if (DoAccepting) {
            UINT left = e->count - e->index;
            e->index += count < left ? count : left;
            hr = count <= left ? S_OK : S_FALSE;
        } else {
            hr = DO_E_NO_SERVICE;
        }
        ReleaseSRWLockExclusive(&DoLock);
        DoCallerClose(&c);
    }
    return hr;
}
static HRESULT STDMETHODCALLTYPE enum_reset(IEnumUnknown *self)
{
    DO_ENUM *e = (DO_ENUM *)self;
    DO_CALLER c;
    HRESULT hr = enum_open(e, &c);
    if (SUCCEEDED(hr)) {
        AcquireSRWLockExclusive(&DoLock);
        if (DoAccepting)
            e->index = 0;
        else
            hr = DO_E_NO_SERVICE;
        ReleaseSRWLockExclusive(&DoLock);
        DoCallerClose(&c);
    }
    return hr;
}
static HRESULT STDMETHODCALLTYPE enum_clone(IEnumUnknown *self, IEnumUnknown **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    DO_ENUM *e = (DO_ENUM *)self;
    DO_CALLER c;
    HRESULT hr = enum_open(e, &c);
    if (FAILED(hr))
        return hr;
    DO_ENUM *copy = LocalAlloc(LMEM_FIXED, sizeof(*copy));
    if (!copy)
        hr = E_OUTOFMEMORY;
    else {
        AcquireSRWLockShared(&DoLock);
        if (DoAccepting) {
            *copy = *e;
            copy->refs = 1;
            for (UINT i = 0; i < copy->count; ++i)
                DoAddRef(copy->jobs[i]);
            DoObjectLock(TRUE);
        } else {
            hr = DO_E_NO_SERVICE;
        }
        ReleaseSRWLockShared(&DoLock);
        if (SUCCEEDED(hr))
            *out = &copy->iface;
        else
            LocalFree(copy);
    }
    DoCallerClose(&c);
    return hr;
}
static const IEnumUnknownVtbl enum_vtbl = {enum_qi, enum_addref, enum_release, enum_next, enum_skip, enum_reset, enum_clone};

typedef struct MANAGER {
    IDOManager iface;
    LONG refs;
} MANAGER;
static HRESULT STDMETHODCALLTYPE manager_qi(IDOManager *self, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IDOManager))
        return E_NOINTERFACE;
    InterlockedIncrement(&((MANAGER *)self)->refs);
    *out = self;
    return S_OK;
}
static ULONG STDMETHODCALLTYPE manager_addref(IDOManager *self) { return InterlockedIncrement(&((MANAGER *)self)->refs); }
static ULONG STDMETHODCALLTYPE manager_release(IDOManager *self)
{
    LONG n = InterlockedDecrement(&((MANAGER *)self)->refs);
    if (!n) {
        LocalFree(self);
        DoObjectLock(FALSE);
    }
    return n;
}
static HRESULT STDMETHODCALLTYPE manager_create(IDOManager *self, IDODownload **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    DO_CALLER c;
    HRESULT hr = DoCallerOpen(&c);
    if (SUCCEEDED(hr)) {
        hr = DoCreate(&c, out);
        DoCallerClose(&c);
    }
    return hr;
}
static HRESULT STDMETHODCALLTYPE manager_enum(IDOManager *self, const DO_DOWNLOAD_ENUM_CATEGORY *category, IEnumUnknown **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (category && (unsigned)category->Property >= DO_PROP_COUNT)
        return DO_E_UNKNOWN_PROPERTY_ID;
    if (category && (category->Property > DODownloadProperty_LocalPath || !category->Value ||
                     wcsnlen(category->Value, DO_MAX_HEADERS + 1) > DO_MAX_HEADERS))
        return E_INVALIDARG;
    DO_CALLER c;
    HRESULT hr = DoCallerOpen(&c);
    if (FAILED(hr))
        return hr;
    DO_ENUM *e = LocalAlloc(LMEM_ZEROINIT, sizeof(*e));
    if (!e) {
        DoCallerClose(&c);
        return E_OUTOFMEMORY;
    }
    e->iface.lpVtbl = &enum_vtbl;
    e->refs = 1;
    wcscpy(e->sid, c.sid);
    e->integrity = c.integrity;
    e->elevated = c.elevated;
    AcquireSRWLockShared(&DoLock);
    if (!DoAccepting)
        hr = DO_E_NO_SERVICE;
    else {
        for (DO_JOB *j = DoJobs; j; j = j->next) {
            BOOL pending_cleanup = j->status.State == DODownloadState_Aborted && j->has_temp && category &&
                                   category->Property == DODownloadProperty_Id;
            if ((DoTerminal(j) && !pending_cleanup) || !DoVisible(j, &c))
                continue;
            if (category) {
                const WCHAR *have = category->Property == DODownloadProperty_Id ? j->id_text : DoText(j, category->Property);
                if (!have || (category->Property == DODownloadProperty_Id ? _wcsicmp(have, category->Value) :
                                                                            wcscmp(have, category->Value)))
                    continue;
                }
            DoAddRef(j);
            e->jobs[e->count++] = j;
        }
        hr = e->count ? S_OK : DO_E_NO_DOWNLOADS;
        if (SUCCEEDED(hr))
            DoObjectLock(TRUE);
    }
    ReleaseSRWLockShared(&DoLock);
    if (SUCCEEDED(hr))
        *out = &e->iface;
    else
        LocalFree(e);
    DoCallerClose(&c);
    return hr;
}
static const IDOManagerVtbl manager_vtbl = {manager_qi, manager_addref, manager_release, manager_create, manager_enum};

static HRESULT STDMETHODCALLTYPE factory_qi(IClassFactory *self, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IClassFactory))
        return E_NOINTERFACE;
    *out = self;
    return S_OK;
}
static ULONG STDMETHODCALLTYPE factory_addref(IClassFactory *self) { return 2; }
static ULONG STDMETHODCALLTYPE factory_release(IClassFactory *self) { return 1; }
static HRESULT STDMETHODCALLTYPE factory_create(IClassFactory *self, IUnknown *outer, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IDOManager))
        return E_NOINTERFACE;
    DO_CALLER c;
    HRESULT hr = DoCallerOpen(&c);
    if (FAILED(hr))
        return hr;
    DoCallerClose(&c);
    AcquireSRWLockShared(&DoLock);
    if (!DoAccepting)
        hr = DO_E_NO_SERVICE;
    else {
        MANAGER *m = LocalAlloc(LMEM_FIXED, sizeof(*m));
        if (!m)
            hr = E_OUTOFMEMORY;
        else {
            m->iface.lpVtbl = &manager_vtbl;
            m->refs = 1;
            DoObjectLock(TRUE);
            *out = &m->iface;
        }
    }
    ReleaseSRWLockShared(&DoLock);
    return hr;
}
static HRESULT STDMETHODCALLTYPE factory_lock(IClassFactory *self, BOOL lock)
{
    DO_CALLER c;
    HRESULT hr = DoCallerOpen(&c);
    if (FAILED(hr))
        return hr;
    DoCallerClose(&c);
    for (;;) {
        LONG n = InterlockedCompareExchange(&g_locks, 0, 0);
        if ((!lock && !n) || (lock && n >= DO_MAX_JOBS))
            return E_UNEXPECTED;
        if (InterlockedCompareExchange(&g_locks, lock ? n + 1 : n - 1, n) == n)
            return S_OK;
    }
}
static const IClassFactoryVtbl factory_vtbl = {factory_qi, factory_addref, factory_release, factory_create, factory_lock};
IClassFactory DoFactory = {&factory_vtbl};
