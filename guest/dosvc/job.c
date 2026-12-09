/* SPDX-License-Identifier: LGPL-2.1-only
 * DO state transitions and queued notifications, based on Mime upstream ff2d567f.
 */
#include "dosvc.h"

SRWLOCK DoLock = SRWLOCK_INIT;
DO_JOB *DoJobs;
BOOL DoAccepting;
LONG DoWorkers;

BOOL DoTerminal(const DO_JOB *j)
{
    return j->status.State == DODownloadState_Finalized || j->status.State == DODownloadState_Aborted;
}
BOOL DoFlag(const DO_JOB *j, DODownloadProperty id)
{
    return V_VT(&j->prop[id]) == VT_BOOL && V_BOOL(&j->prop[id]) == VARIANT_TRUE;
}
DWORD DoNumber(const DO_JOB *j, DODownloadProperty id, DWORD fallback)
{
    return V_VT(&j->prop[id]) == VT_UI4 ? V_UI4(&j->prop[id]) : fallback;
}
BSTR DoText(const DO_JOB *j, DODownloadProperty id)
{
    return V_VT(&j->prop[id]) == VT_BSTR ? V_BSTR(&j->prop[id]) : nullptr;
}

DO_JOB *DoAllocJob(const GUID *id, const WCHAR *sid, DWORD integrity, BOOL elevated)
{
    DO_JOB *j = LocalAlloc(LMEM_ZEROINIT, sizeof(*j));
    if (!j)
        return nullptr;
    j->iface.lpVtbl = &DoDownloadVtbl;
    j->refs = 1;
    j->id = *id;
    WCHAR text[39];
    if (!StringFromGUID2(id, text, ARRAYSIZE(text))) {
        LocalFree(j);
        return nullptr;
    }
    for (UINT i = 0; i < 36; ++i) {
        WCHAR c = text[i + 1];
        j->id_text[i] = c >= L'A' && c <= L'F' ? c + (L'a' - L'A') : c;
    }
    wcscpy(j->sid, sid);
    j->integrity = integrity;
    j->elevated = elevated;
    j->origin_total = XFER_TO_END;
    j->status.State = DODownloadState_Created;
    return j;
}
void DoAddRef(DO_JOB *j) { InterlockedIncrement(&j->refs); }
ULONG DoRelease(DO_JOB *j)
{
    LONG n = InterlockedDecrement(&j->refs);
    if (!n) {
        for (UINT i = 0; i < DO_PROP_COUNT; ++i)
            VariantClear(&j->prop[i]);
        DoRefRelease(j->callback);
        DoRefRelease(j->stream);
        if (j->owner_token)
            CloseHandle(j->owner_token);
        if (j->cert)
            CertFreeCertificateContext(j->cert);
        LocalFree(j);
    }
    return n;
}

HRESULT DoCreate(const DO_CALLER *c, IDODownload **out)
{
    GUID id;
    HRESULT hr = CoCreateGuid(&id);
    if (FAILED(hr))
        return hr;
    DO_JOB *j = DoAllocJob(&id, c->sid, c->integrity, c->elevated), *garbage = nullptr;
    if (!j)
        return E_OUTOFMEMORY;
    AcquireSRWLockExclusive(&DoLock);
    UINT total = 0, own = 0;
    for (DO_JOB **p = &DoJobs; *p;) {
        DO_JOB *item = *p;
        if (DoTerminal(item) && !item->run && !item->mutating && !item->has_temp &&
            InterlockedCompareExchange(&item->refs, 0, 0) == 1) {
            *p = item->next;
            item->linked = FALSE;
            item->next = garbage;
            garbage = item;
            continue;
        }
        ++total;
        if (!_wcsicmp(c->sid, item->sid))
            ++own;
        p = &item->next;
    }
    if (!DoAccepting)
        hr = DO_E_NO_SERVICE;
    else if (total >= DO_MAX_JOBS || own >= DO_MAX_USER_JOBS)
        hr = DO_E_BUSY;
    else {
        j->next = DoJobs;
        DoJobs = j;
        j->linked = TRUE;
        DoAddRef(j);
        *out = &j->iface;
    }
    ReleaseSRWLockExclusive(&DoLock);
    while (garbage) {
        DO_JOB *next = garbage->next;
        DoRelease(garbage);
        garbage = next;
    }
    if (FAILED(hr))
        DoRelease(j);
    return hr;
}

HRESULT DoValidateRanges(const DO_DOWNLOAD_RANGE *ranges, UINT n)
{
    if (n > DO_MAX_RANGES)
        return DO_E_INVALID_RANGE;
    UINT64 end = 0, total = 0;
    for (UINT i = 0; i < n; ++i) {
        UINT64 at = ranges[i].Offset, len = ranges[i].Length;
        if (!len || at >= DO_MAX_FILE || (len != XFER_TO_END && (len > DO_MAX_FILE - at || len > DO_MAX_FILE - total)))
            return DO_E_INVALID_RANGE;
        if (at < end)
            return DO_E_OVERLAPPING_RANGES;
        end = len == XFER_TO_END ? XFER_TO_END : at + len;
        if (len != XFER_TO_END)
            total += len;
    }
    return S_OK;
}

static void sort_ranges(DO_DOWNLOAD_RANGE *ranges, UINT n)
{
    for (UINT i = 1; i < n; ++i) {
        DO_DOWNLOAD_RANGE r = ranges[i];
        UINT k = i;
        while (k && ranges[k - 1].Offset > r.Offset) {
            ranges[k] = ranges[k - 1];
            --k;
        }
        ranges[k] = r;
    }
}

static void run_addref(DO_RUN *run) { InterlockedIncrement(&run->refs); }
static void run_release(DO_RUN *run)
{
    if (!InterlockedDecrement(&run->refs)) {
        if (run->token)
            CloseHandle(run->token);
        if (run->cancel)
            CloseHandle(run->cancel);
        if (run->done)
            CloseHandle(run->done);
        LocalFree(run);
    }
}

static DWORD WINAPI worker(void *arg)
{
    DO_RUN *run = arg;
    DO_JOB *j = run->job;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    BOOL com = SUCCEEDED(hr), restored = TRUE;
    if (com) {
        CoEnableCallCancellation(nullptr);
        if (!XferRunAs(run->token))
            hr = E_ACCESSDENIED;
        else {
            hr = DoRunOrigin(run);
            restored = SetThreadToken(nullptr, nullptr);
            if (!restored)
                hr = CO_E_FAILEDTOIMPERSONATE_;
        }
    }
    AcquireSRWLockExclusive(&DoLock);
    if (restored && j->status.State == DODownloadState_Aborted && j->has_temp) {
        /* Abort may race the origin worker's last close. Reopen only the recorded file, under the owner. */
        ReleaseSRWLockExclusive(&DoLock);
        HRESULT cleanup = DoCommitFile(j, run->token, FALSE);
        if (FAILED(cleanup))
            hr = cleanup;
        if (cleanup == CO_E_FAILEDTOIMPERSONATE_)
            restored = FALSE;
        AcquireSRWLockExclusive(&DoLock);
    }
    BOOL stopped = WaitForSingleObject(run->cancel, 0) == WAIT_OBJECT_0;
    if (j->status.State != DODownloadState_Aborted) {
        j->status.State = SUCCEEDED(hr) && !stopped ? DODownloadState_Transferred : DODownloadState_Paused;
        j->status.Error = stopped && restored ? S_OK : hr;
    } else if (FAILED(hr) && hr != E_ABORT) {
        j->status.Error = hr;
    }
    if (restored && DoFlag(j, DODownloadProperty_NonVolatile)) {
        HRESULT saved = DoTerminal(j) && !j->has_temp ? DoStoreRemoveLocked(j) : DoStoreSaveLocked(j);
        if (SUCCEEDED(saved))
            saved = DoStoreFlushLocked();
        if (FAILED(saved)) {
            j->status.ExtendedError = saved;
            if (SUCCEEDED(hr) && !stopped) {
                hr = saved;
                j->status.Error = saved;
                j->status.State = DODownloadState_Paused;
            }
        }
    }
    if (restored)
        DoNotifyLocked(j, TRUE);
    j->run = nullptr;
    run->result = stopped && restored && SUCCEEDED(hr) ? E_ABORT : hr;
    SetEvent(run->done);
    ReleaseSRWLockExclusive(&DoLock);
    if (com && restored) {
        CoDisableCallCancellation(nullptr);
        CoUninitialize();
    }
    DoRelease(j);
    run_release(run);
    InterlockedDecrement(&DoWorkers);
    return 0;
}

HRESULT DoStart(DO_JOB *j, const DO_CALLER *c, const DO_DOWNLOAD_RANGES_INFO *ranges)
{
    DO_DOWNLOAD_RANGE sorted[DO_MAX_RANGES];
    UINT n = ranges ? ranges->RangeCount : 0;
    if (n > DO_MAX_RANGES)
        return DO_E_INVALID_RANGE;
    if (n) {
        memcpy(sorted, ranges->Ranges, n * sizeof(*sorted));
        sort_ranges(sorted, n);
    }
    HRESULT hr = DoValidateRanges(sorted, n);
    if (FAILED(hr))
        return hr;
    DO_RUN *run = LocalAlloc(LMEM_ZEROINIT, sizeof(*run));
    if (!run)
        return E_OUTOFMEMORY;
    run->refs = 1;
    run->job = j;
    run->cancel = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    run->done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!run->cancel || !run->done) {
        hr = DoLastError();
        run_release(run);
        return hr;
    }
    if (!DuplicateTokenEx(c->token, TOKEN_QUERY_ | TOKEN_IMPERSONATE_ | TOKEN_DUPLICATE_, nullptr,
                          SECURITY_IMPERSONATION_, 2 /* TokenImpersonation */, &run->token)) {
        run_release(run);
        return E_ACCESSDENIED;
    }
    BOOL blocking = FALSE;
    AcquireSRWLockExclusive(&DoLock);
    hr = DoCheckLocked(j, c);
    if (FAILED(hr))
        goto done;
    if (DoTerminal(j) || j->mutating ||
        (j->run && WaitForSingleObject(j->run->cancel, 0) == WAIT_OBJECT_0)) {
        hr = DO_E_INVALID_STATE;
        goto done;
    }
    if (j->frozen && ranges && (n != j->range_count || (n && memcmp(sorted, j->ranges, n * sizeof(*sorted))))) {
        hr = DO_E_RANGES_NOT_NOW;
        goto done;
    }
    if (j->run || j->status.State == DODownloadState_Transferred)
        goto done;
    if (j->stream_failed) {
        hr = DO_E_INVALID_STATE;
        goto done;
    }
    if (!DoText(j, DODownloadProperty_Uri)) {
        hr = DO_E_DOWNLOAD_NO_URI;
        goto done;
    }
    if (!DoText(j, DODownloadProperty_LocalPath) && !j->stream) {
        hr = DO_E_FILE_DOWNLOADSINK_UNSPECIFIED;
        goto done;
    }
    if ((j->need_cert && !j->cert) || (j->need_auth && (!DoText(j, DODownloadProperty_HttpCustomAuthHeaders) ||
                                                     !*DoText(j, DODownloadProperty_HttpCustomAuthHeaders)))) {
        hr = E_ACCESSDENIED;
        goto done;
    }
    if (InterlockedCompareExchange(&DoWorkers, 0, 0) >= DO_MAX_WORKERS) {
        hr = DO_E_BUSY;
        goto done;
    }
    if (!j->frozen) {
        j->range_count = n;
        memcpy(j->ranges, sorted, n * sizeof(*sorted));
        j->frozen = TRUE;
    }
    HANDLE owner;
    if (!DuplicateHandle(GetCurrentProcess(), run->token, GetCurrentProcess(), &owner, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        hr = DoLastError();
        goto done;
    }
    if (j->owner_token)
        CloseHandle(j->owner_token);
    j->owner_token = owner;
    if (DoFlag(j, DODownloadProperty_NonVolatile) && FAILED(hr = DoStoreSaveLocked(j)))
        goto done;
    j->status.State = DODownloadState_Transferring;
    j->status.Error = j->status.ExtendedError = S_OK;
    j->run = run;
    DoAddRef(j);
    run_addref(run);
    InterlockedIncrement(&DoWorkers);
    HANDLE thread = CreateThread(nullptr, 0, worker, run, 0, &run->thread);
    if (!thread) {
        hr = DoLastError();
        j->run = nullptr;
        j->status.State = DODownloadState_Paused;
        j->status.Error = hr;
        InterlockedDecrement(&DoWorkers);
        DoRelease(j);
        run_release(run);
    } else {
        CloseHandle(thread);
        blocking = DoFlag(j, DODownloadProperty_BlockingMode);
    }
    DoNotifyLocked(j, TRUE);
done:
    ReleaseSRWLockExclusive(&DoLock);
    if (blocking)
        hr = WaitForSingleObject(run->done, INFINITE) == WAIT_OBJECT_0 ? run->result : DoLastError();
    run_release(run);
    return hr;
}

HRESULT DoPause(DO_JOB *j, const DO_CALLER *c)
{
    DO_RUN *run = nullptr;
    AcquireSRWLockExclusive(&DoLock);
    HRESULT hr = DoCheckLocked(j, c);
    if (SUCCEEDED(hr) && (DoTerminal(j) || j->mutating || j->status.State == DODownloadState_Transferred))
        hr = DO_E_INVALID_STATE;
    if (SUCCEEDED(hr) && j->run) {
        run = j->run;
        run_addref(run);
        SetEvent(run->cancel);
        /* The worker publishes Paused only after the request is closed and its checkpoint is finished. */
    }
    ReleaseSRWLockExclusive(&DoLock);
    if (run) {
        XferAbort(&run->active);
        run_release(run);
    }
    return hr;
}

HRESULT DoCloseJob(DO_JOB *j, const DO_CALLER *c, BOOL finalize)
{
    DO_RUN *run = nullptr;
    BOOL commit = FALSE;
    AcquireSRWLockExclusive(&DoLock);
    HRESULT hr = DoCheckLocked(j, c);
    BOOL cleanup_only = !finalize && j->status.State == DODownloadState_Aborted && j->has_temp && !j->run;
    if (SUCCEEDED(hr) && ((DoTerminal(j) && !cleanup_only) || j->mutating ||
        (finalize && (j->run || j->status.State != DODownloadState_Transferred))))
        hr = DO_E_INVALID_STATE;
    if (SUCCEEDED(hr)) {
        if (j->run) {
            j->status.State = DODownloadState_Aborted;
            j->status.Error = j->status.ExtendedError = S_OK;
            run = j->run;
            run_addref(run);
            SetEvent(run->cancel);
            DoNotifyLocked(j, TRUE);
            if (DoFlag(j, DODownloadProperty_NonVolatile))
                hr = DoStoreSaveLocked(j);
        } else {
            j->mutating = commit = TRUE;
            InterlockedIncrement(&DoWorkers);
        }
    }
    ReleaseSRWLockExclusive(&DoLock);
    if (run) {
        XferAbort(&run->active);
        run_release(run);
    }
    if (!commit)
        return hr;
    hr = DoCommitFile(j, c->token, finalize);
    AcquireSRWLockExclusive(&DoLock);
    j->mutating = FALSE;
    if (SUCCEEDED(hr)) {
        j->status.State = finalize ? DODownloadState_Finalized : DODownloadState_Aborted;
        j->status.Error = S_OK;
        j->status.ExtendedError = DoFlag(j, DODownloadProperty_NonVolatile) ? DoStoreRemoveLocked(j) : S_OK;
        DoNotifyLocked(j, TRUE);
    }
    ReleaseSRWLockExclusive(&DoLock);
    InterlockedDecrement(&DoWorkers);
    return hr;
}

BOOL DoBusyLocked(void)
{
    if (InterlockedCompareExchange(&DoWorkers, 0, 0) || DoObjects())
        return TRUE;
    for (DO_JOB *j = DoJobs; j; j = j->next)
        if (InterlockedCompareExchange(&j->refs, 0, 0) > 1)
            return TRUE;
    return FALSE;
}

void DoSignalStop(void)
{
    DO_RUN *runs[DO_MAX_WORKERS];
    UINT count = 0;
    AcquireSRWLockExclusive(&DoLock);
    DoAccepting = FALSE;
    for (DO_JOB *j = DoJobs; j; j = j->next) {
        if (!j->run)
            continue;
        runs[count++] = j->run;
        run_addref(j->run);
        SetEvent(j->run->cancel);
    }
    ReleaseSRWLockExclusive(&DoLock);
    for (UINT i = 0; i < count; ++i) {
        XferAbort(&runs[i]->active);
        run_release(runs[i]);
    }
}

void DoDropJobs(void)
{
    AcquireSRWLockExclusive(&DoLock);
    DO_JOB *jobs = DoJobs;
    DoJobs = nullptr;
    for (DO_JOB *j = jobs; j; j = j->next)
        j->linked = FALSE;
    ReleaseSRWLockExclusive(&DoLock);
    while (jobs) {
        DO_JOB *next = jobs->next;
        if (!DoFlag(jobs, DODownloadProperty_NonVolatile) && jobs->has_temp && jobs->owner_token) {
            HRESULT hr = DoCommitFile(jobs, jobs->owner_token, FALSE);
            if (hr == CO_E_FAILEDTOIMPERSONATE_)
                break;
        }
        CoDisconnectObject((IUnknown *)&jobs->iface, 0);
        DoRelease(jobs);
        jobs = next;
    }
}

static HANDLE g_notify_event, g_notify_thread;
static DWORD g_notify_id;
static BOOL g_notify_stop;
static DO_JOB *g_notify_first, *g_notify_last;

void DoNotifyLocked(DO_JOB *j, BOOL force)
{
    if (!j->callback || g_notify_stop || !g_notify_event)
        return;
    ULONGLONG now = GetTickCount64();
    if (!force) {
        DWORD pct = DoNumber(j, DODownloadProperty_CallbackFreqPercent, 0);
        UINT64 total = j->status.BytesTotal;
        if (now - j->notify_tick < 1000ull * DoNumber(j, DODownloadProperty_CallbackFreqSeconds, 1) &&
            (!pct || !total || j->status.BytesTransferred < j->notify_bytes ||
             j->status.BytesTransferred - j->notify_bytes < (total * pct + 99) / 100))
            return;
    }
    j->notify_tick = now;
    j->notify_bytes = j->status.BytesTransferred;
    UINT at = j->notify_count;
    if (at && j->notifications[at - 1].State == j->status.State)
        --at;
    else if (at < DO_NOTIFICATIONS)
        ++j->notify_count;
    else
        --at;
    j->notifications[at] = j->status;
    if (!j->notify_linked) {
        DoAddRef(j);
        j->notify_next = nullptr;
        if (g_notify_last)
            g_notify_last->notify_next = j;
        else
            g_notify_first = j;
        g_notify_last = j;
        j->notify_linked = TRUE;
    }
    SetEvent(g_notify_event);
}

static DWORD WINAPI notify_worker(void *unused)
{
    BOOL com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    if (com)
        CoEnableCallCancellation(nullptr);
    for (;;) {
        WaitForSingleObject(g_notify_event, INFINITE);
        AcquireSRWLockExclusive(&DoLock);
        DO_JOB *j = g_notify_first;
        if (!j) {
            BOOL stop = g_notify_stop;
            ReleaseSRWLockExclusive(&DoLock);
            if (stop)
                break;
            continue;
        }
        g_notify_first = j->notify_next;
        if (!g_notify_first)
            g_notify_last = nullptr;
        else
            SetEvent(g_notify_event);
        j->notify_linked = FALSE;
        DO_DOWNLOAD_STATUS snapshots[DO_NOTIFICATIONS];
        UINT n = j->notify_count;
        memcpy(snapshots, j->notifications, n * sizeof(*snapshots));
        j->notify_count = 0;
        DO_REF *ref = g_notify_stop || !com ? nullptr : j->callback;
        DoRefAdd(ref);
        if (g_notify_stop)
            SetEvent(g_notify_event);
        ReleaseSRWLockExclusive(&DoLock);
        if (ref) {
            IDODownloadStatusCallback *sink = (void *)ref->typed;
            for (UINT i = 0; i < n; ++i) {
                AcquireSRWLockShared(&DoLock);
                BOOL enabled = !g_notify_stop && j->callback == ref;
                ReleaseSRWLockShared(&DoLock);
                if (!enabled || FAILED(sink->lpVtbl->OnStatusChange(sink, &j->iface, &snapshots[i])))
                    break;
            }
            DoRefRelease(ref);
        }
        DoRelease(j);
    }
    if (com) {
        CoDisableCallCancellation(nullptr);
        CoUninitialize();
    }
    return 0;
}

HRESULT DoNotifyStart(void)
{
    g_notify_stop = FALSE;
    g_notify_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!g_notify_event)
        return DoLastError();
    g_notify_thread = CreateThread(nullptr, 0, notify_worker, nullptr, 0, &g_notify_id);
    if (!g_notify_thread) {
        HRESULT hr = DoLastError();
        CloseHandle(g_notify_event);
        g_notify_event = nullptr;
        return hr;
    }
    return S_OK;
}

void DoCancelCallbacks(void)
{
    DWORD ids[DO_MAX_WORKERS];
    UINT n = 0;
    AcquireSRWLockShared(&DoLock);
    for (DO_JOB *j = DoJobs; j; j = j->next)
        if (j->run && j->run->thread)
            ids[n++] = j->run->thread;
    ReleaseSRWLockShared(&DoLock);
    for (UINT i = 0; i < n; ++i)
        CoCancelCall(ids[i], 0);
    if (g_notify_id)
        CoCancelCall(g_notify_id, 0);
}

BOOL DoNotifyStop(DWORD timeout)
{
    AcquireSRWLockExclusive(&DoLock);
    g_notify_stop = TRUE;
    SetEvent(g_notify_event);
    ReleaseSRWLockExclusive(&DoLock);
    CoCancelCall(g_notify_id, 0);
    if (WaitForSingleObject(g_notify_thread, timeout) != WAIT_OBJECT_0)
        return FALSE;
    CloseHandle(g_notify_event);
    CloseHandle(g_notify_thread);
    g_notify_event = g_notify_thread = nullptr;
    g_notify_id = 0;
    return TRUE;
}
