#include "batch28-check.h"
#include <mime/display_config.h>
#include <mime/kmt_syscalls.h>
#include <mime/win32/d3dkmthk.h>

WINGDIAPI NTSTATUS APIENTRY D3DKMTOpenAdapterFromLuid(MIME_KMT_OPEN_LUID *);
WINGDIAPI NTSTATUS APIENTRY D3DKMTCloseAdapter(const UINT *);

static UINT open_device(void)
{
    MIME_KMT_OPEN_LUID adapter = {.Luid.LowPart = MIME_DISPLAY_ADAPTER_LUID};
    EXPECT(D3DKMTOpenAdapterFromLuid(&adapter), STATUS_SUCCESS);
    D3DKMT_CREATEDEVICE device = {.hAdapter = adapter.Adapter};
    EXPECT(D3DKMTCreateDevice(&device), STATUS_SUCCESS);
    REQUIRE(device.hDevice && !device.pCommandBuffer && !device.CommandBufferSize);
    EXPECT(D3DKMTCloseAdapter(&adapter.Adapter), STATUS_SUCCESS);
    return device.hDevice;
}

static UINT open_context(UINT device)
{
    D3DKMT_CREATECONTEXTVIRTUAL context = {.hDevice = device};
    EXPECT(D3DKMTCreateContextVirtual(&context), STATUS_SUCCESS);
    REQUIRE(context.hContext);
    return context.hContext;
}

static UINT open_fence(UINT device)
{
    D3DKMT_CREATESYNCHRONIZATIONOBJECT2 sync = {.hDevice = device, .Info.Type = 3, .Info.Fence.FenceValue = 1};
    EXPECT(D3DKMTCreateSynchronizationObject2(&sync), STATUS_SUCCESS);
    REQUIRE(sync.hSyncObject);
    return sync.hSyncObject;
}

static void check_device(UINT device)
{
    D3DKMT_GETDEVICESTATE state = {.hDevice = device, .StateType = 1};
    EXPECT(D3DKMTGetDeviceState(&state), STATUS_SUCCESS);
    REQUIRE(state.ExecutionState == 1);
    state.StateType = 2;
    state.ExecutionState = 0xabcdef;
    EXPECT(D3DKMTGetDeviceState(&state), STATUS_NOT_SUPPORTED);
    REQUIRE(state.ExecutionState == 0xabcdef);
}

static void check_allocations(UINT device, BOOL cleanup)
{
    MIME_KMT_BUFFER buffer[] = {{MIME_KMT_BUFFER_VERSION, 0, 4096}, {MIME_KMT_BUFFER_VERSION, 0, 16384}};
    D3DDDI_ALLOCATIONINFO2 entries[] = {
        {.pPrivateDriverData = &buffer[0], .PrivateDriverDataSize = sizeof(buffer[0])},
        {.pPrivateDriverData = &buffer[1], .PrivateDriverDataSize = sizeof(buffer[1])},
    };
    D3DKMT_CREATEALLOCATION create = {.hDevice = device, .NumAllocations = 2, .pAllocationInfo2 = entries};
    buffer[1].Version = 0;
    EXPECT(D3DKMTCreateAllocation(&create), STATUS_NOT_SUPPORTED);
    REQUIRE(!entries[0].hAllocation && !entries[1].hAllocation);
    buffer[1].Version = MIME_KMT_BUFFER_VERSION;

    EXPECT(D3DKMTCreateAllocation(&create), STATUS_SUCCESS);
    UINT allocations[] = {entries[0].hAllocation, entries[1].hAllocation};
    REQUIRE(allocations[0] && allocations[1] && allocations[0] != allocations[1]);
    UINT result[] = {0, 0, 0xa5a5a5a5};
    D3DKMT_QUERYALLOCATIONRESIDENCY query = {
        .hDevice = device, .phAllocationList = allocations, .AllocationCount = 2, .pResidencyStatus = result,
    };
    EXPECT(D3DKMTQueryAllocationResidency(&query), STATUS_SUCCESS);
    REQUIRE(result[0] == 2 && result[1] == 2 && result[2] == 0xa5a5a5a5);
    if (!cleanup)
        return;

    UINT foreign_device = open_device();
    query.hDevice = foreign_device;
    result[0] = result[1] = 0xa5a5a5a5;
    EXPECT(D3DKMTQueryAllocationResidency(&query), STATUS_INVALID_HANDLE);
    REQUIRE(result[0] == 0xa5a5a5a5 && result[1] == 0xa5a5a5a5);
    EXPECT(D3DKMTDestroyDevice(&(D3DKMT_DESTROYDEVICE){foreign_device}), STATUS_SUCCESS);

    D3DKMT_DESTROYALLOCATION2 destroy = {.hDevice = device, .phAllocationList = allocations, .AllocationCount = 2};
    UINT valid = allocations[1];
    allocations[1] = 0;
    EXPECT(D3DKMTDestroyAllocation2(&destroy), STATUS_INVALID_HANDLE);
    allocations[1] = valid;
    query.hDevice = device;
    EXPECT(D3DKMTQueryAllocationResidency(&query), STATUS_SUCCESS);
    EXPECT(D3DKMTDestroyAllocation2(&destroy), STATUS_SUCCESS);
    EXPECT(D3DKMTQueryAllocationResidency(&query), STATUS_INVALID_HANDLE);
}

static void check_queue(UINT device, BOOL cleanup)
{
    UINT context = open_context(device);
    UINT fences[] = {open_fence(device), open_fence(device)};
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU wait = {
        .hContext = context, .ObjectCount = 2, .ObjectHandleArray = fences, .FenceValue = 5,
    };
    EXPECT(D3DKMTWaitForSynchronizationObjectFromGpu(&wait), STATUS_NOT_SUPPORTED);
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 signal = {
        .ObjectCount = 2, .ObjectHandleArray = fences, .BroadcastContextCount = 1,
        .BroadcastContext = &context, .FenceValue = 5,
    };
    EXPECT(D3DKMTSignalSynchronizationObjectFromGpu2(&signal), STATUS_SUCCESS);
    EXPECT(D3DKMTWaitForSynchronizationObjectFromGpu(&wait), STATUS_SUCCESS);
    if (!cleanup)
        return;

    UINT valid = fences[1];
    fences[1] = 0;
    EXPECT(D3DKMTWaitForSynchronizationObjectFromGpu(&wait), STATUS_INVALID_HANDLE);
    fences[1] = valid;
    for (UINT i = 0; i < RTL_NUMBER_OF(fences); i++)
        EXPECT(D3DKMTDestroySynchronizationObject(&(D3DKMT_DESTROYSYNCHRONIZATIONOBJECT){fences[i]}), STATUS_SUCCESS);
    EXPECT(D3DKMTWaitForSynchronizationObjectFromGpu(&wait), STATUS_INVALID_HANDLE);
    EXPECT(D3DKMTDestroyContext(&(D3DKMT_DESTROYCONTEXT){context}), STATUS_SUCCESS);
    EXPECT(D3DKMTDestroyContext(&(D3DKMT_DESTROYCONTEXT){context}), STATUS_INVALID_HANDLE);
}

static void check_process(UINT device)
{
    WCHAR path[MAX_PATH], command[] = L"mime-kmt-child:00000000";
    REQUIRE(GetModuleFileNameW(nullptr, path, RTL_NUMBER_OF(path)) < RTL_NUMBER_OF(path) && path[0]);
    for (UINT i = 0; i < 8; i++)
        command[15 + i] = L"0123456789abcdef"[(device >> ((7 - i) * 4)) & 15];
    STARTUPINFOW startup = {.cb = sizeof(startup)};
    PROCESS_INFORMATION process;
    REQUIRE(CreateProcessW(path, command, nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &process));
    REQUIRE(WaitForSingleObject(process.hProcess, 30000) == WAIT_OBJECT_0);
    DWORD code;
    REQUIRE(GetExitCodeProcess(process.hProcess, &code) && code == 0);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
}

void mainCRTStartup(void)
{
    const WCHAR *command = GetCommandLineW();
    if (lstrlenW(command) == 23 && command[14] == L':') {
        UINT other = 0;
        for (UINT i = 0; i < 8; i++) {
            WCHAR ch = command[15 + i];
            other = (other << 4) | (ch <= L'9' ? ch - L'0' : ch - L'a' + 10);
        }
        UINT own = open_device();
        EXPECT(D3DKMTDestroyDevice(&(D3DKMT_DESTROYDEVICE){other}), STATUS_INVALID_HANDLE);
        check_allocations(own, FALSE);
        check_queue(own, FALSE);
        ExitProcess(0); /* Exit drains queued work and frees the live objects. */
    }
    UINT device = open_device();
    check_device(device);
    check_allocations(device, TRUE);
    check_queue(device, TRUE);
    check_process(device);
    check_device(device);
    EXPECT(D3DKMTDestroyDevice(&(D3DKMT_DESTROYDEVICE){device}), STATUS_SUCCESS);
    D3DKMT_GETDEVICESTATE stale = {.hDevice = device, .StateType = 1, .ExecutionState = 0xa5a5a5a5};
    EXPECT(NtGdiDdDDIGetDeviceState(&stale), STATUS_INVALID_HANDLE);
    REQUIRE(stale.ExecutionState == 0xa5a5a5a5);
    message("REGRESSION PASS batch28-kmt\r\n");
    ExitProcess(0);
}
