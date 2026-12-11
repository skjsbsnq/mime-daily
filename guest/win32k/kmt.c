#include "win32k.h"
#include <mime/display_config.h>
#include <mime/kmt_syscalls.h>
#include <mime/kmt_wire.h>
#include <mime/win32/d3dkmthk.h>

NTKERNELAPI PVOID NTAPI PsGetProcessWow64Process(PEPROCESS process);

#define KMT_TYPE(name) name##32
#define KMT_PTR(type) UINT
#include <mime/kmt_layout.inc>
#undef KMT_PTR
#undef KMT_TYPE

static_assert(sizeof(D3DKMT_CREATEDEVICE32) == 36);
static_assert(sizeof(D3DKMT_CREATECONTEXTVIRTUAL32) == 32);
static_assert(sizeof(D3DKMT_CREATEALLOCATION32) == 44);
static_assert(sizeof(D3DDDI_ALLOCATIONINFO232) == 56);
static_assert(sizeof(D3DKMT_DESTROYALLOCATION32) == 16);
static_assert(sizeof(D3DKMT_DESTROYALLOCATION232) == 20);
static_assert(sizeof(D3DKMT_QUERYALLOCATIONRESIDENCY32) == 20);
static_assert(sizeof(D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU32) == 80);
static_assert(offsetof(D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU32, FenceValue) == 16);
static_assert(sizeof(D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU232) == 88);
static_assert(sizeof(MimeKmtRequest) <= 4096);

static ULONG64 g_next_owner;

static BOOLEAN capture_wow(PVOID *user)
{
    ULONG64 address = (ULONG_PTR)*user;
    if ((address & ~0xffffffffull) != MIME_KMT_WOW_POINTER ||
        !PsGetProcessWow64Process(PsGetCurrentProcess()))
        return FALSE;
    *user = (PVOID)(ULONG_PTR)(UINT)address;
    return TRUE;
}

static ULONG64 kmt_owner(BOOLEAN create)
{
    UserEnter();
    W32PROCESS *p = create ? W32GetProcess() : PsGetProcessWin32Process(PsGetCurrentProcess());
    if (create && p && !p->KmtOwner && g_next_owner != UINT64_MAX)
        p->KmtOwner = ++g_next_owner;
    ULONG64 owner = p ? p->KmtOwner : 0;
    UserLeave();
    return owner;
}

void KmtFreeProcess(W32PROCESS *p)
{
    if (p->KmtOwner) {
        ULONG64 owner = p->KmtOwner;
        p->KmtOwner = 0;
        ULONG depth = UserLeaveAll();
        HalMimeHypercallUnlocked(MIME_HC_KMT, owner, MIME_KMT_CLOSE_OWNER, 0, 0, 0, 0, nullptr);
        UserReenter(depth);
    }
}

static NTSTATUS kmt_status(ULONG64 status, ULONG64 result)
{
    if (status == MIME_HC_STATUS_UNSUPPORTED)
        return STATUS_NOT_SUPPORTED;
    if (status != MIME_HC_STATUS_OK)
        return STATUS_IO_DEVICE_ERROR;
    switch (result) {
    case MIME_KMT_OK: return STATUS_SUCCESS;
    case MIME_KMT_BAD_HANDLE: return STATUS_INVALID_HANDLE;
    case MIME_KMT_BAD_ARGUMENT: return STATUS_INVALID_PARAMETER;
    case MIME_KMT_UNSUPPORTED: return STATUS_NOT_SUPPORTED;
    case MIME_KMT_NO_MEMORY: return STATUS_INSUFFICIENT_RESOURCES;
    case MIME_KMT_LOST: return STATUS_DEVICE_REMOVED;
    case MIME_KMT_BUSY: return STATUS_DEVICE_BUSY;
    default: return STATUS_IO_DEVICE_ERROR;
    }
}

static NTSTATUS kmt_call(ULONG64 owner, UINT op, MimeKmtRequest *request)
{
    if (!owner)
        return STATUS_INVALID_HANDLE;
    MimeKmtRequest *packet = MmAllocateContiguousPagesUnlocked(4096);
    if (!packet)
        return STATUS_NO_MEMORY;
    *packet = *request;
    ULONG64 pa = MmGetPhysicalAddress(packet).QuadPart;
    ULONG64 result = MIME_KMT_FAILED;
    ULONG64 status = HalMimeHypercallUnlocked(MIME_HC_KMT, owner, op, pa, 0, 0, 0, &result);
    if (status == MIME_HC_STATUS_OK && result == MIME_KMT_OK)
        *request = *packet;
    MmFreeContiguousPages(packet, 4096);
    return kmt_status(status, result);
}

/* Cleanup after a failed copyout must also work when the guest is out of pages. */
static NTSTATUS release_handle(ULONG64 owner, UINT op, UINT handle, UINT allocation)
{
    if (!owner)
        return STATUS_INVALID_HANDLE;
    ULONG64 result = MIME_KMT_FAILED;
    ULONG64 status = HalMimeHypercallUnlocked(MIME_HC_KMT, owner, op, handle, allocation, 0, 0, &result);
    return kmt_status(status, result);
}

NTSTATUS NTAPI NtGdiDdDDICreateDevice(PVOID user)
{
    union { D3DKMT_CREATEDEVICE native; D3DKMT_CREATEDEVICE32 wow; } in = {};
    BOOLEAN wow = capture_wow(&user);
    SIZE_T size = wow ? sizeof(in.wow) : sizeof(in.native);
    SIZE_T offset = wow ? offsetof(D3DKMT_CREATEDEVICE32, hDevice) : offsetof(D3DKMT_CREATEDEVICE, hDevice);
    NTSTATUS status = MimeCopyFromUser(&in, user, size);
    if (!NT_SUCCESS(status))
        return status;
    UINT adapter = wow ? in.wow.hAdapter : in.native.hAdapter;
    if (wow ? in.wow.Flags : in.native.Flags)
        return STATUS_NOT_SUPPORTED;

    UserEnter();
    ULONG luid = KmtAdapterLuid(adapter);
    UserLeave();
    if (!luid)
        return STATUS_INVALID_HANDLE;
    UINT index = luid - MIME_DISPLAY_ADAPTER_LUID;
    if (index >= MIME_BOOT_GPUS)
        return STATUS_NOT_SUPPORTED;
    ULONG64 owner = kmt_owner(TRUE);
    if (!owner)
        return STATUS_INSUFFICIENT_RESOURCES;

    MimeKmtRequest req = {.handle = index};
    status = kmt_call(owner, MIME_KMT_CREATE_DEVICE, &req);
    if (NT_SUCCESS(status)) {
        UCHAR *out = (UCHAR *)&in + offset;
        memset(out, 0, size - offset);
        memcpy(out, &req.handles[0], sizeof(UINT));
        status = MimeCopyToUser((PUCHAR)user + offset, out, size - offset);
        if (!NT_SUCCESS(status))
            release_handle(owner, MIME_KMT_DESTROY_DEVICE, req.handles[0], 0);
    }
    return status;
}

static NTSTATUS destroy_one(PVOID user, UINT op)
{
    UINT handle;
    NTSTATUS status = MimeCopyFromUser(&handle, user, sizeof(handle));
    return NT_SUCCESS(status) ? release_handle(kmt_owner(FALSE), op, handle, 0) : status;
}

NTSTATUS NTAPI NtGdiDdDDIDestroyDevice(PVOID user)
{
    return destroy_one(user, MIME_KMT_DESTROY_DEVICE);
}

NTSTATUS NTAPI NtGdiDdDDICreateContextVirtual(PVOID user)
{
    union { D3DKMT_CREATECONTEXTVIRTUAL native; D3DKMT_CREATECONTEXTVIRTUAL32 wow; } in;
    BOOLEAN wow = capture_wow(&user);
    NTSTATUS status = MimeCopyFromUser(&in, user, wow ? sizeof(in.wow) : sizeof(in.native));
    if (!NT_SUCCESS(status))
        return status;
    if (wow ? (in.wow.NodeOrdinal || in.wow.EngineAffinity > 1 || in.wow.Flags ||
               in.wow.pPrivateDriverData || in.wow.PrivateDriverDataSize)
            : (in.native.NodeOrdinal || in.native.EngineAffinity > 1 || in.native.Flags ||
               in.native.pPrivateDriverData || in.native.PrivateDriverDataSize))
        return STATUS_NOT_SUPPORTED;
    MimeKmtRequest req = {.handle = wow ? in.wow.hDevice : in.native.hDevice};
    ULONG64 owner = kmt_owner(FALSE);
    status = kmt_call(owner, MIME_KMT_CREATE_CONTEXT, &req);
    if (NT_SUCCESS(status)) {
        SIZE_T offset = wow ? offsetof(D3DKMT_CREATECONTEXTVIRTUAL32, hContext)
                            : offsetof(D3DKMT_CREATECONTEXTVIRTUAL, hContext);
        status = MimeCopyToUser((PUCHAR)user + offset, req.handles, sizeof(UINT));
        if (!NT_SUCCESS(status))
            release_handle(owner, MIME_KMT_DESTROY_CONTEXT, req.handles[0], 0);
    }
    return status;
}

NTSTATUS NTAPI NtGdiDdDDIDestroyContext(PVOID user)
{
    return destroy_one(user, MIME_KMT_DESTROY_CONTEXT);
}

static NTSTATUS buffer_size(PVOID entry, BOOLEAN wow, ULONG64 *size)
{
    const void *data;
    if (wow) {
        const D3DDDI_ALLOCATIONINFO232 *a = entry;
        if (a->pSystemMem || a->Flags || a->GpuVirtualAddress || a->Priority ||
            a->PrivateDriverDataSize != sizeof(MIME_KMT_BUFFER))
            return STATUS_NOT_SUPPORTED;
        for (UINT i = 0; i < RTL_NUMBER_OF(a->Reserved); i++)
            if (a->Reserved[i])
                return STATUS_NOT_SUPPORTED;
        data = (PVOID)(ULONG_PTR)a->pPrivateDriverData;
    } else {
        const D3DDDI_ALLOCATIONINFO2 *a = entry;
        if (a->pSystemMem || a->Flags || a->GpuVirtualAddress || a->Priority ||
            a->PrivateDriverDataSize != sizeof(MIME_KMT_BUFFER))
            return STATUS_NOT_SUPPORTED;
        for (UINT i = 0; i < RTL_NUMBER_OF(a->Reserved); i++)
            if (a->Reserved[i])
                return STATUS_NOT_SUPPORTED;
        data = a->pPrivateDriverData;
    }
    MIME_KMT_BUFFER buffer;
    NTSTATUS status = MimeCopyFromUser(&buffer, data, sizeof(buffer));
    if (!NT_SUCCESS(status))
        return status;
    if (buffer.Version != MIME_KMT_BUFFER_VERSION || buffer.Reserved)
        return STATUS_NOT_SUPPORTED;
    if (!buffer.Size || buffer.Size > MIME_KMT_MAX_BUFFER)
        return STATUS_INVALID_PARAMETER;
    *size = buffer.Size;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI NtGdiDdDDICreateAllocation(PVOID user)
{
    union { D3DKMT_CREATEALLOCATION native; D3DKMT_CREATEALLOCATION32 wow; } in;
    BOOLEAN wow = capture_wow(&user);
    NTSTATUS status = MimeCopyFromUser(&in, user, wow ? sizeof(in.wow) : sizeof(in.native));
    if (!NT_SUCCESS(status))
        return status;
#define FIELD(name) (wow ? in.wow.name : in.native.name)
    if (FIELD(Flags) || FIELD(hResource) || FIELD(hGlobalShare) ||
        FIELD(PrivateRuntimeDataSize) || FIELD(PrivateDriverDataSize) ||
        (wow ? in.wow.pPrivateRuntimeData || in.wow.pPrivateDriverData || in.wow.hPrivateRuntimeResourceHandle
             : in.native.pPrivateRuntimeData || in.native.pPrivateDriverData || in.native.hPrivateRuntimeResourceHandle))
        return STATUS_NOT_SUPPORTED;

    MimeKmtRequest req = {.handle = FIELD(hDevice), .count = FIELD(NumAllocations)};
#undef FIELD
    if (!req.count || req.count > MIME_KMT_MAX_BATCH)
        return STATUS_INVALID_PARAMETER;
    PVOID list = wow ? (PVOID)(ULONG_PTR)in.wow.pAllocationInfo2 : in.native.pAllocationInfo2;
    SIZE_T stride = wow ? sizeof(D3DDDI_ALLOCATIONINFO232) : sizeof(D3DDDI_ALLOCATIONINFO2);
    SIZE_T length = req.count * stride;
    PUCHAR entries = W32Alloc(length);
    if (!entries)
        return STATUS_NO_MEMORY;
    status = MimeCopyFromUser(entries, list, length);
    for (UINT i = 0; NT_SUCCESS(status) && i < req.count; i++)
        status = buffer_size(entries + i * stride, wow, &req.values[i]);
    ULONG64 owner = kmt_owner(FALSE);
    if (NT_SUCCESS(status))
        status = kmt_call(owner, MIME_KMT_ALLOCATE, &req);
    if (NT_SUCCESS(status)) {
        for (UINT i = 0; i < req.count; i++)
            memcpy(entries + i * stride, &req.handles[i], sizeof(UINT));
        status = MimeCopyToUser(list, entries, length);
        if (!NT_SUCCESS(status))
            for (UINT i = 0; i < req.count; i++)
                release_handle(owner, MIME_KMT_ROLLBACK_BUFFER, req.handle, req.handles[i]);
    }
    W32Free(entries);
    return status;
}

static NTSTATUS copy_handles(MimeKmtRequest *req, const UINT *list)
{
    if (!req->count || req->count > MIME_KMT_MAX_BATCH)
        return STATUS_INVALID_PARAMETER;
    return MimeCopyFromUser(req->handles, list, req->count * sizeof(UINT));
}

static NTSTATUS allocation_list(PVOID user, UINT op, BOOLEAN extended)
{
    union {
        D3DKMT_QUERYALLOCATIONRESIDENCY query;
        D3DKMT_DESTROYALLOCATION2 destroy;
        D3DKMT_QUERYALLOCATIONRESIDENCY32 query32;
        D3DKMT_DESTROYALLOCATION232 destroy32;
    } in;
    BOOLEAN wow = capture_wow(&user);
    BOOLEAN query = op == MIME_KMT_RESIDENCY;
    SIZE_T size;
    if (query)
        size = wow ? sizeof(in.query32) : sizeof(in.query);
    else if (extended)
        size = wow ? sizeof(in.destroy32) : sizeof(in.destroy);
    else
        size = wow ? sizeof(D3DKMT_DESTROYALLOCATION32) : sizeof(D3DKMT_DESTROYALLOCATION);
    NTSTATUS status = MimeCopyFromUser(&in, user, size);
    if (!NT_SUCCESS(status))
        return status;

    MimeKmtRequest req = {
        .handle = wow ? in.query32.hDevice : in.query.hDevice,
        .count = wow ? in.query32.AllocationCount : in.query.AllocationCount,
    };
    if ((wow ? in.query32.hResource : in.query.hResource) ||
        (extended && (wow ? in.destroy32.Flags : in.destroy.Flags)))
        return STATUS_NOT_SUPPORTED;
    const UINT *list = wow ? (const UINT *)(ULONG_PTR)in.query32.phAllocationList : in.query.phAllocationList;
    status = copy_handles(&req, list);
    if (NT_SUCCESS(status))
        status = kmt_call(kmt_owner(FALSE), op, &req);
    if (NT_SUCCESS(status) && query) {
        UINT *out = wow ? (UINT *)(ULONG_PTR)in.query32.pResidencyStatus : in.query.pResidencyStatus;
        UINT states[MIME_KMT_MAX_BATCH];
        for (UINT i = 0; i < req.count; ++i)
            states[i] = (UINT)req.values[i];
        status = MimeCopyToUser(out, states, req.count * sizeof(UINT));
    }
    return status;
}

NTSTATUS NTAPI NtGdiDdDDIDestroyAllocation(PVOID user)
{
    return allocation_list(user, MIME_KMT_FREE, FALSE);
}

NTSTATUS NTAPI NtGdiDdDDIDestroyAllocation2(PVOID user)
{
    return allocation_list(user, MIME_KMT_FREE, TRUE);
}

NTSTATUS NTAPI NtGdiDdDDIQueryAllocationResidency(PVOID user)
{
    return allocation_list(user, MIME_KMT_RESIDENCY, FALSE);
}

NTSTATUS NTAPI NtGdiDdDDICreateSynchronizationObject(PVOID user)
{
    D3DKMT_CREATESYNCHRONIZATIONOBJECT2 in;
    NTSTATUS status = MimeCopyFromUser(&in, user, sizeof(in));
    if (!NT_SUCCESS(status))
        return status;
    if (in.Info.Type != 3 || in.Info.Flags || in.Info.SharedHandle)
        return STATUS_NOT_SUPPORTED;

    MimeKmtRequest req = {.handle = in.hDevice, .values = {in.Info.Fence.FenceValue}};
    ULONG64 owner = kmt_owner(FALSE);
    status = kmt_call(owner, MIME_KMT_CREATE_FENCE, &req);
    if (NT_SUCCESS(status)) {
        status = MimeCopyToUser((PUCHAR)user + offsetof(D3DKMT_CREATESYNCHRONIZATIONOBJECT2, hSyncObject),
                               req.handles, sizeof(UINT));
        if (!NT_SUCCESS(status))
            release_handle(owner, MIME_KMT_DESTROY_FENCE, req.handles[0], 0);
    }
    return status;
}

NTSTATUS NTAPI NtGdiDdDDIDestroySynchronizationObject(PVOID user)
{
    return destroy_one(user, MIME_KMT_DESTROY_FENCE);
}

NTSTATUS NTAPI NtGdiDdDDIWaitForSynchronizationObjectFromGpu(PVOID user)
{
    union {
        D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU native;
        D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU32 wow;
    } in;
    BOOLEAN wow = capture_wow(&user);
    NTSTATUS status = MimeCopyFromUser(&in, user, wow ? sizeof(in.wow) : sizeof(in.native));
    if (!NT_SUCCESS(status))
        return status;
    MimeKmtRequest req = {.handle = in.native.hContext, .count = in.native.ObjectCount};
    const UINT *handles = wow ? (const UINT *)(ULONG_PTR)in.wow.ObjectHandleArray : in.native.ObjectHandleArray;
    status = copy_handles(&req, handles);
    if (!NT_SUCCESS(status))
        return status;
    ULONG64 value = wow ? in.wow.FenceValue : in.native.FenceValue;
    for (UINT i = 0; i < req.count; i++)
        req.values[i] = value;
    return kmt_call(kmt_owner(FALSE), MIME_KMT_QUEUE_WAIT, &req);
}

NTSTATUS NTAPI NtGdiDdDDISignalSynchronizationObjectFromGpu2(PVOID user)
{
    union {
        D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 native;
        D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU232 wow;
    } in;
    BOOLEAN wow = capture_wow(&user);
    NTSTATUS status = MimeCopyFromUser(&in, user, wow ? sizeof(in.wow) : sizeof(in.native));
    if (!NT_SUCCESS(status))
        return status;
    if (wow ? in.wow.Flags || in.wow.BroadcastContextCount != 1
            : in.native.Flags || in.native.BroadcastContextCount != 1)
        return STATUS_NOT_SUPPORTED;
    const UINT *contexts = wow ? (const UINT *)(ULONG_PTR)in.wow.BroadcastContext : in.native.BroadcastContext;
    const UINT *handles = wow ? (const UINT *)(ULONG_PTR)in.wow.ObjectHandleArray : in.native.ObjectHandleArray;
    MimeKmtRequest req = {.count = in.native.ObjectCount};
    status = copy_handles(&req, handles);
    if (NT_SUCCESS(status))
        status = MimeCopyFromUser(&req.handle, contexts, sizeof(req.handle));
    if (!NT_SUCCESS(status))
        return status;
    ULONG64 value = wow ? in.wow.FenceValue : in.native.FenceValue;
    for (UINT i = 0; i < req.count; i++)
        req.values[i] = value;
    return kmt_call(kmt_owner(FALSE), MIME_KMT_QUEUE_SIGNAL, &req);
}

NTSTATUS NTAPI NtGdiDdDDIGetDeviceState(PVOID user)
{
    struct { UINT device, type; } input;
    NTSTATUS status = MimeCopyFromUser(&input, user, sizeof(input));
    if (!NT_SUCCESS(status))
        return status;
    if (input.type != 1)
        return STATUS_NOT_SUPPORTED;
    MimeKmtRequest req = {.handle = input.device};
    status = kmt_call(kmt_owner(FALSE), MIME_KMT_EXECUTION, &req);
    if (!NT_SUCCESS(status))
        return status;
    UINT state = (UINT)req.values[0];
    return MimeCopyToUser((PUCHAR)user + offsetof(D3DKMT_GETDEVICESTATE, ExecutionState), &state, sizeof(state));
}
