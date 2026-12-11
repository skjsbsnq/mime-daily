/* Included with KMT_TYPE and KMT_PTR to describe native and WOW packets. */
typedef struct {
    union { UINT hAdapter; KMT_PTR(void) pAdapter; };
    UINT Flags, hDevice;
    KMT_PTR(void) pCommandBuffer;
    UINT CommandBufferSize;
    KMT_PTR(void) pAllocationList;
    UINT AllocationListSize;
    KMT_PTR(void) pPatchLocationList;
    UINT PatchLocationListSize;
} KMT_TYPE(D3DKMT_CREATEDEVICE);

typedef struct {
    UINT hDevice, NodeOrdinal, EngineAffinity, Flags;
    KMT_PTR(void) pPrivateDriverData;
    UINT PrivateDriverDataSize, ClientHint, hContext;
} KMT_TYPE(D3DKMT_CREATECONTEXTVIRTUAL);

typedef struct {
    UINT hAllocation;
    KMT_PTR(const void) pSystemMem;
    KMT_PTR(const void) pPrivateDriverData;
    UINT PrivateDriverDataSize, VidPnSourceId, Flags;
    ULONG64 GpuVirtualAddress;
    union { UINT Priority; KMT_PTR(void) Unused; };
    KMT_PTR(void) Reserved[5];
} KMT_TYPE(D3DDDI_ALLOCATIONINFO2);

typedef struct {
    UINT hDevice, hResource, hGlobalShare;
    KMT_PTR(const void) pPrivateRuntimeData;
    UINT PrivateRuntimeDataSize;
    KMT_PTR(const void) pPrivateDriverData;
    UINT PrivateDriverDataSize, NumAllocations;
    KMT_PTR(KMT_TYPE(D3DDDI_ALLOCATIONINFO2)) pAllocationInfo2;
    UINT Flags;
    KMT_PTR(void) hPrivateRuntimeResourceHandle;
} KMT_TYPE(D3DKMT_CREATEALLOCATION);

typedef struct {
    UINT hDevice, hResource;
    KMT_PTR(const UINT) phAllocationList;
    UINT AllocationCount;
} KMT_TYPE(D3DKMT_DESTROYALLOCATION);

typedef struct {
    UINT hDevice, hResource;
    KMT_PTR(const UINT) phAllocationList;
    UINT AllocationCount, Flags;
} KMT_TYPE(D3DKMT_DESTROYALLOCATION2);

typedef struct {
    UINT hDevice, hResource;
    KMT_PTR(const UINT) phAllocationList;
    UINT AllocationCount;
    KMT_PTR(UINT) pResidencyStatus;
} KMT_TYPE(D3DKMT_QUERYALLOCATIONRESIDENCY);

typedef struct {
    UINT hContext, ObjectCount;
    KMT_PTR(const UINT) ObjectHandleArray;
    union {
        ULONG64 FenceValue;
        KMT_PTR(const ULONG64) MonitoredFenceValueArray;
        ULONG64 Reserved[8];
    };
} KMT_TYPE(D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU);

typedef struct {
    UINT ObjectCount;
    KMT_PTR(const UINT) ObjectHandleArray;
    UINT Flags, BroadcastContextCount;
    KMT_PTR(const UINT) BroadcastContext;
    union {
        ULONG64 FenceValue;
        KMT_PTR(void) CpuEventHandle;
        KMT_PTR(const ULONG64) MonitoredFenceValueArray;
        ULONG64 Reserved[8];
    };
} KMT_TYPE(D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2);
