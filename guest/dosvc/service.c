/* SPDX-License-Identifier: LGPL-2.1-only
 * Service lifecycle adapted from Mime upstream ff2d567f, with a trusted factory transport.
 */
#include "dosvc.h"
#include "transfer/factory.h"

#define IDLE_MS 300000
#define DRAIN_MS 30000

static SRWLOCK g_control = SRWLOCK_INIT;
static SERVICE_STATUS_HANDLE g_status_handle;
static SERVICE_STATUS g_status;
static HANDLE g_stop;
static LONG g_started;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void *reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(instance);
    return TRUE;
}

static void report(DWORD state, HRESULT result)
{
    g_status.dwCurrentState = state;
    g_status.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_PRESHUTDOWN : 0;
    BOOL pending = state == SERVICE_START_PENDING || state == SERVICE_STOP_PENDING;
    g_status.dwCheckPoint = pending ? g_status.dwCheckPoint + 1 : 0;
    g_status.dwWaitHint = pending ? DRAIN_MS : 0;
    g_status.dwWin32ExitCode = FAILED(result) ? ERROR_SERVICE_SPECIFIC_ERROR : NO_ERROR;
    g_status.dwServiceSpecificExitCode = FAILED(result) ? (DWORD)result : 0;
    SetServiceStatus(g_status_handle, &g_status);
}

static DWORD WINAPI service_control(DWORD code, DWORD type, void *data, void *ctx)
{
    switch (code) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
    case SERVICE_CONTROL_PRESHUTDOWN:
        AcquireSRWLockShared(&g_control);
        if (g_stop)
            SetEvent(g_stop);
        ReleaseSRWLockShared(&g_control);
        return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
        return NO_ERROR;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

void WINAPI ServiceMain(DWORD argc, LPWSTR *argv)
{
    if (InterlockedCompareExchange(&g_started, 1, 0))
        return;
    g_status_handle = RegisterServiceCtrlHandlerExW(L"DoSvc", service_control, nullptr);
    if (!g_status_handle) {
        InterlockedExchange(&g_started, 0);
        return;
    }
    memset(&g_status, 0, sizeof(g_status));
    /* MimeDo is an isolated svchost group registered as SERVICE_WIN32_SHARE_PROCESS. */
    g_status.dwServiceType = SERVICE_WIN32_SHARE_PROCESS;
    report(SERVICE_START_PENDING, S_OK);

    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HRESULT hr = stop ? S_OK : DoLastError();
    AcquireSRWLockExclusive(&g_control);
    g_stop = stop;
    ReleaseSRWLockExclusive(&g_control);

    /* Outstanding ORPC objects and an unresponsive client stream can outlive SCM STOP. This is an isolated host. */
    HMODULE module;
    if (SUCCEEDED(hr) && !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                            (LPCWSTR)(const void *)&g_started, &module))
        hr = DoLastError();
    if (SUCCEEDED(hr))
        hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    BOOL com = SUCCEEDED(hr);
    BOOL notifying = FALSE, factory_ready = FALSE;
    XFER_FACTORY factory = {0};
    if (SUCCEEDED(hr))
        hr = DoStoreOpen();
    if (SUCCEEDED(hr)) {
        hr = DoNotifyStart();
        notifying = SUCCEEDED(hr);
    }
    if (SUCCEEDED(hr)) {
        AcquireSRWLockExclusive(&DoLock);
        DoAccepting = TRUE;
        ReleaseSRWLockExclusive(&DoLock);
        hr = XferFactoryStart(&factory, XFER_DO_PIPE, &DoFactory);
        factory_ready = SUCCEEDED(hr);
    }
    if (SUCCEEDED(hr)) {
        report(SERVICE_RUNNING, S_OK);
        ULONGLONG idle_from = 0;
        while (WaitForSingleObject(stop, 1000) == WAIT_TIMEOUT) {
            AcquireSRWLockExclusive(&DoLock);
            if (DoBusyLocked())
                idle_from = 0;
            else if (!idle_from)
                idle_from = GetTickCount64();
            else if (GetTickCount64() - idle_from >= IDLE_MS)
                DoAccepting = FALSE;
            BOOL running = DoAccepting;
            ReleaseSRWLockExclusive(&DoLock);
            if (!running)
                break;
        }
        report(SERVICE_STOP_PENDING, S_OK);
    }
    DoSignalStop();
    if (factory_ready)
        XferFactoryStop(&factory);
    ULONGLONG deadline = GetTickCount64() + DRAIN_MS;
    while (InterlockedCompareExchange(&DoWorkers, 0, 0) && GetTickCount64() < deadline) {
        DoCancelCallbacks();
        Sleep(50);
    }
    BOOL drained = !InterlockedCompareExchange(&DoWorkers, 0, 0);
    if (notifying && !DoNotifyStop(1000))
        drained = FALSE;
    if (drained) {
        DoDropJobs();
        DoStoreClose();
    } else if (SUCCEEDED(hr)) {
        /* Keep referenced state intact until the dedicated host exits; do not unload or reuse it. */
        hr = HRESULT_FROM_WIN32(ERROR_SERVICE_REQUEST_TIMEOUT);
    }
    if (com)
        CoUninitialize();
    AcquireSRWLockExclusive(&g_control);
    g_stop = nullptr;
    ReleaseSRWLockExclusive(&g_control);
    if (stop)
        CloseHandle(stop);
    report(SERVICE_STOPPED, hr);
    if (drained)
        InterlockedExchange(&g_started, 0);
}
