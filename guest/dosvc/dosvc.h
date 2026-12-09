/* SPDX-License-Identifier: LGPL-2.1-only */
#ifndef MIME_DOSVC_H
#define MIME_DOSVC_H

#include <mime/win32/winbase.h>
#include <mime/win32/winsvc.h>
#include <mime/win32/deliveryoptimization.h>
#include <mime/win32/wincrypt.h>
#include "transfer/caller.h"
#include "transfer/transfer.h"

#define DO_MAX_JOBS 128
#define DO_MAX_USER_JOBS 32
#define DO_MAX_WORKERS 8
#define DO_MAX_RANGES 64
#define DO_MAX_FILE (500ull << 30)
#define DO_MAX_URI 2048
#define DO_MAX_HEADERS 8192
#define DO_NOTIFICATIONS 8
#define DO_PROP_COUNT (DODownloadProperty_HttpStatusCode + 1)
#define DO_E_BUSY HRESULT_FROM_WIN32(ERROR_BUSY)
#define DO_E_UNSUPPORTED HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED)
#define DO_E_RANGES_NOT_NOW ((HRESULT)0x80D02203L)
#define DO_E_SINK_SET ((HRESULT)0x80D02019L)
#define DO_E_UNEXPECTED_STATUS ((HRESULT)0x80D0380DL)

/* The caller's actual impersonation token, never a substitute service/login token. */
typedef struct DO_CALLER {
    HANDLE token;
    WCHAR *sid;
    DWORD integrity;
    BOOL elevated;
} DO_CALLER;

typedef struct DO_REF {
    LONG refs;
    IUnknown *original;
    IUnknown *typed;
} DO_REF;

typedef struct DO_FILE_ID {
    DWORD volume, high, low;
} DO_FILE_ID;

typedef struct DO_RUN DO_RUN;
typedef struct DO_JOB {
    IDODownload iface;
    LONG refs;
    struct DO_JOB *next, *notify_next;
    GUID id;
    WCHAR id_text[37], sid[192];
    DWORD integrity;
    BOOL elevated, frozen, mutating, linked, has_temp;
    BOOL need_auth, need_cert, stream_failed;
    HANDLE owner_token;
    DO_DOWNLOAD_STATUS status;
    UINT64 origin_total;
    DO_FILE_ID temp_id;
    WCHAR etag[256], entity_url[DO_MAX_URI + 1];
    UINT range_count;
    DO_DOWNLOAD_RANGE ranges[DO_MAX_RANGES];
    VARIANT prop[DO_PROP_COUNT];
    DO_REF *callback, *stream;
    PCCERT_CONTEXT cert;
    DO_RUN *run;
    DO_DOWNLOAD_STATUS notifications[DO_NOTIFICATIONS];
    UINT notify_count;
    BOOL notify_linked;
    ULONGLONG notify_tick;
    UINT64 notify_bytes;
} DO_JOB;

struct DO_RUN {
    LONG refs;
    DO_JOB *job;
    HANDLE token, cancel, done;
    HINTERNET volatile active;
    HRESULT result;
    DWORD thread;
};

/* One state/list/checkpoint lock; no network, stream writes, or callbacks with it held. */
extern SRWLOCK DoLock;
extern DO_JOB *DoJobs;
extern BOOL DoAccepting;
extern LONG DoWorkers;
extern const IDODownloadVtbl DoDownloadVtbl;
extern IClassFactory DoFactory;

static inline HRESULT DoLastError(void)
{
    DWORD error = GetLastError();
    return error ? HRESULT_FROM_WIN32(error) : E_FAIL;
}

HRESULT DoCallerOpen(DO_CALLER *c);
void DoCallerClose(DO_CALLER *c);
BOOL DoVisible(const DO_JOB *j, const DO_CALLER *c);
HRESULT DoCheckLocked(const DO_JOB *j, const DO_CALLER *c);
BOOL DoTerminal(const DO_JOB *j);
void DoObjectLock(BOOL lock);
LONG DoObjects(void);
DO_JOB *DoAllocJob(const GUID *id, const WCHAR *sid, DWORD integrity, BOOL elevated);
HRESULT DoCreate(const DO_CALLER *c, IDODownload **out);
void DoAddRef(DO_JOB *j);
ULONG DoRelease(DO_JOB *j);
void DoRefAdd(DO_REF *r);
void DoRefRelease(DO_REF *r);
BOOL DoFlag(const DO_JOB *j, DODownloadProperty id);
DWORD DoNumber(const DO_JOB *j, DODownloadProperty id, DWORD fallback);
BSTR DoText(const DO_JOB *j, DODownloadProperty id);
HRESULT DoValidatePath(const WCHAR *path);
HRESULT DoValidateProperty(DODownloadProperty id, const VARIANT *value);
HRESULT DoValidateRanges(const DO_DOWNLOAD_RANGE *r, UINT n);
HRESULT DoStart(DO_JOB *j, const DO_CALLER *c, const DO_DOWNLOAD_RANGES_INFO *ranges);
HRESULT DoPause(DO_JOB *j, const DO_CALLER *c);
HRESULT DoCloseJob(DO_JOB *j, const DO_CALLER *c, BOOL finalize);
HRESULT DoRunOrigin(DO_RUN *run);
HRESULT DoCommitFile(DO_JOB *j, HANDLE token, BOOL finalize);
void DoSignalStop(void);
void DoCancelCallbacks(void);
void DoDropJobs(void);
BOOL DoBusyLocked(void);
HRESULT DoNotifyStart(void);
BOOL DoNotifyStop(DWORD timeout);
void DoNotifyLocked(DO_JOB *j, BOOL force);
HRESULT DoStoreOpen(void);
void DoStoreClose(void);
HRESULT DoStoreSaveLocked(DO_JOB *j);
HRESULT DoStoreFlushLocked(void);
HRESULT DoStoreRemoveLocked(DO_JOB *j);

#endif
