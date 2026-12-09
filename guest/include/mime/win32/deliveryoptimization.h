/* SPDX-License-Identifier: LGPL-2.1-only
 * Public DO ABI from Mime upstream ff2d567f / 66a13ed9; private interfaces intentionally omitted.
 */
#ifndef MIME_WIN32_DELIVERYOPTIMIZATION_H
#define MIME_WIN32_DELIVERYOPTIMIZATION_H

#include <mime/win32/oleauto.h>
#include <mime/win32/objidl.h>

MIME_DEFINE_GUID(CLSID_DeliveryOptimization, 0x5B99FA76, 0x721C, 0x423C, 0xAD, 0xAC, 0x56, 0xD0, 0x3C, 0x8A, 0x80, 0x07);
MIME_DEFINE_GUID(IID_IDOManager, 0x400E2D4A, 0x1431, 0x4C1A, 0xA7, 0x48, 0x39, 0xCA, 0x47, 0x2C, 0xFD, 0xB1);
MIME_DEFINE_GUID(IID_IDODownload, 0xFBBD7FC0, 0xC147, 0x4727, 0xA3, 0x8D, 0x82, 0x7E, 0xF0, 0x71, 0xEE, 0x77);
MIME_DEFINE_GUID(IID_IDODownloadStatusCallback, 0xD166E8E3, 0xA90E, 0x4392, 0x8E, 0x87, 0x05, 0xE9, 0x96, 0xD3, 0x74, 0x7D);
#define DO_E_NO_SERVICE ((HRESULT)0x80D01001L)
#define DO_E_DOWNLOAD_NO_PROGRESS ((HRESULT)0x80D02002L)
#define DO_E_JOB_NOT_FOUND ((HRESULT)0x80D02003L)
#define DO_E_NO_DOWNLOADS ((HRESULT)0x80D02005L)
#define DO_E_JOB_TOO_OLD ((HRESULT)0x80D0200CL)
#define DO_E_UNKNOWN_PROPERTY_ID ((HRESULT)0x80D02011L)
#define DO_E_READ_ONLY_PROPERTY ((HRESULT)0x80D02012L)
#define DO_E_INVALID_STATE ((HRESULT)0x80D02013L)
#define DO_E_WRITE_ONLY_PROPERTY ((HRESULT)0x80D02015L)
#define DO_E_FILE_DOWNLOADSINK_UNSPECIFIED ((HRESULT)0x80D02018L)
#define DO_E_DOWNLOAD_NO_URI ((HRESULT)0x80D02200L)
#define DO_E_BLOCKED_BY_COST_TRANSFER_POLICY ((HRESULT)0x80D03801L)
#define DO_E_BLOCKED_BY_NO_NETWORK ((HRESULT)0x80D03805L)
#define DO_E_HTTP_BLOCKSIZE_MISMATCH ((HRESULT)0x80D05001L)
#define DO_E_INVALID_RANGE ((HRESULT)0x80D05002L)
#define DO_E_INSUFFICIENT_RANGE_SUPPORT ((HRESULT)0x80D05003L)
#define DO_E_OVERLAPPING_RANGES ((HRESULT)0x80D05004L)

#define DO_LENGTH_TO_EOF ((UINT64)-1)

typedef enum _DODownloadState {
    DODownloadState_Created = 0,
    DODownloadState_Transferring = 1,
    DODownloadState_Transferred = 2,
    DODownloadState_Finalized = 3,
    DODownloadState_Aborted = 4,
    DODownloadState_Paused = 5,
} DODownloadState;

typedef enum _DODownloadCostPolicy {
    DODownloadCostPolicy_Always = 0,
    DODownloadCostPolicy_Unrestricted = 1,
    DODownloadCostPolicy_Standard = 2,
    DODownloadCostPolicy_NoRoaming = 3,
    DODownloadCostPolicy_NoSurcharge = 4,
    DODownloadCostPolicy_NoCellular = 5,
} DODownloadCostPolicy;

typedef enum _DODownloadProperty {
    DODownloadProperty_Id = 0,
    DODownloadProperty_Uri = 1,
    DODownloadProperty_ContentId = 2,
    DODownloadProperty_DisplayName = 3,
    DODownloadProperty_LocalPath = 4,
    DODownloadProperty_HttpCustomHeaders = 5,
    DODownloadProperty_CostPolicy = 6,
    DODownloadProperty_SecurityFlags = 7,
    DODownloadProperty_CallbackFreqPercent = 8,
    DODownloadProperty_CallbackFreqSeconds = 9,
    DODownloadProperty_NoProgressTimeoutSeconds = 10,
    DODownloadProperty_ForegroundPriority = 11,
    DODownloadProperty_BlockingMode = 12,
    DODownloadProperty_CallbackInterface = 13,
    DODownloadProperty_StreamInterface = 14,
    DODownloadProperty_SecurityContext = 15,
    DODownloadProperty_NetworkToken = 16,
    DODownloadProperty_CorrelationVector = 17,
    DODownloadProperty_DecryptionInfo = 18,
    DODownloadProperty_IntegrityCheckInfo = 19,
    DODownloadProperty_IntegrityCheckMandatory = 20,
    DODownloadProperty_TotalSizeBytes = 21,
    DODownloadProperty_DisallowOnCellular = 22,
    DODownloadProperty_HttpCustomAuthHeaders = 23,
    DODownloadProperty_HttpAllowSecureToNonSecureRedirect = 24,
    DODownloadProperty_NonVolatile = 25,
    DODownloadProperty_HttpRedirectionTarget = 26,
    DODownloadProperty_HttpResponseHeaders = 27,
    DODownloadProperty_HttpServerIPAddress = 28,
    DODownloadProperty_HttpStatusCode = 29,
} DODownloadProperty;

typedef struct _DO_DOWNLOAD_RANGE {
    UINT64 Offset;
    UINT64 Length;
} DO_DOWNLOAD_RANGE;

typedef struct _DO_DOWNLOAD_RANGES_INFO {
    UINT RangeCount;
    DO_DOWNLOAD_RANGE Ranges[1];
} DO_DOWNLOAD_RANGES_INFO;

typedef struct _DO_DOWNLOAD_STATUS {
    UINT64 BytesTotal;
    UINT64 BytesTransferred;
    DODownloadState State;
    HRESULT Error;
    HRESULT ExtendedError;
} DO_DOWNLOAD_STATUS;

typedef struct _DO_DOWNLOAD_ENUM_CATEGORY {
    DODownloadProperty Property;
    LPCWSTR Value;
} DO_DOWNLOAD_ENUM_CATEGORY;
#define MIME_DO_IUNKNOWN(name)                                                                                         \
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(name * This, REFIID riid, void **object);                               \
    ULONG(STDMETHODCALLTYPE *AddRef)(name * This);                                                                     \
    ULONG(STDMETHODCALLTYPE *Release)(name * This);

typedef struct IDODownload IDODownload;
typedef struct IDODownloadVtbl {
    MIME_DO_IUNKNOWN(IDODownload)
    HRESULT(STDMETHODCALLTYPE *Start)(IDODownload *This, const DO_DOWNLOAD_RANGES_INFO *ranges);
    HRESULT(STDMETHODCALLTYPE *Pause)(IDODownload *This);
    HRESULT(STDMETHODCALLTYPE *Abort)(IDODownload *This);
    HRESULT(STDMETHODCALLTYPE *Finalize)(IDODownload *This);
    HRESULT(STDMETHODCALLTYPE *GetStatus)(IDODownload *This, DO_DOWNLOAD_STATUS *status);
    HRESULT(STDMETHODCALLTYPE *GetProperty)(IDODownload *This, DODownloadProperty propId, VARIANT *propVal);
    HRESULT(STDMETHODCALLTYPE *SetProperty)(IDODownload *This, DODownloadProperty propId, const VARIANT *propVal);
} IDODownloadVtbl;
struct IDODownload {
    const IDODownloadVtbl *lpVtbl;
};

typedef struct IDOManager IDOManager;
typedef struct IDOManagerVtbl {
    MIME_DO_IUNKNOWN(IDOManager)
    HRESULT(STDMETHODCALLTYPE *CreateDownload)(IDOManager *This, IDODownload **download);
    HRESULT(STDMETHODCALLTYPE *EnumDownloads)(IDOManager *This, const DO_DOWNLOAD_ENUM_CATEGORY *category,
                                              IEnumUnknown **ppEnum);
} IDOManagerVtbl;
struct IDOManager {
    const IDOManagerVtbl *lpVtbl;
};

typedef struct IDODownloadStatusCallback IDODownloadStatusCallback;
typedef struct IDODownloadStatusCallbackVtbl {
    MIME_DO_IUNKNOWN(IDODownloadStatusCallback)
    HRESULT(STDMETHODCALLTYPE *OnStatusChange)(IDODownloadStatusCallback *This, IDODownload *download,
                                               const DO_DOWNLOAD_STATUS *status);
} IDODownloadStatusCallbackVtbl;
struct IDODownloadStatusCallback {
    const IDODownloadStatusCallbackVtbl *lpVtbl;
};

#undef MIME_DO_IUNKNOWN
#endif
