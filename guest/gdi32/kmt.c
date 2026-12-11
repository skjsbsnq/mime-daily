/*
 * the adapter thunks of the kernel graphics interface, answered from the adapters dxgi enumerates, so the luids,
 * ids and memory sizes programs read here match what dxgi and d3d12 give them.
 */
#include "gdi32_private.h"
#include <mime/display_config.h>
#include <mime/kmt_syscalls.h>
#include <mime/win32/d3dkmthk.h>
#include <mime/win32/dxgi.h>

#define KMT_SUCCESS 0
#define KMT_INVALID_PARAMETER ((NTSTATUS)0xC000000D)
#define KMT_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023)
#define KMT_NOT_SUPPORTED ((NTSTATUS)0xC00000BB)
#define KMT_NO_SUCH_DEVICE ((NTSTATUS)0xC000000E)

typedef UINT D3DKMT_HANDLE;

#define CreateSynchronizationObject2 CreateSynchronizationObject
#define KMT_SYSCALL(name) NtGdiDdDDI##name
#define KMT_API(name, type) \
    WINGDIAPI NTSTATUS APIENTRY D3DKMT##name(type *desc) { return KMT_SYSCALL(name)((PVOID)desc); }
#include <mime/kmt_api.inc>
#undef KMT_API
#undef KMT_SYSCALL
#undef CreateSynchronizationObject2

typedef struct _D3DKMT_ADAPTERINFO {
    D3DKMT_HANDLE hAdapter;
    LUID AdapterLuid;
    ULONG NumOfSources;
    BOOL bPrecisePresentRegionsPreferred;
} D3DKMT_ADAPTERINFO;

typedef struct _D3DKMT_ENUMADAPTERS {
    ULONG NumAdapters;
    D3DKMT_ADAPTERINFO Adapters[16];
} D3DKMT_ENUMADAPTERS;

typedef struct _D3DKMT_ENUMADAPTERS2 {
    ULONG NumAdapters;
    D3DKMT_ADAPTERINFO *pAdapters;
} D3DKMT_ENUMADAPTERS2;

typedef struct _D3DKMT_OPENADAPTERFROMLUID {
    LUID AdapterLuid;
    D3DKMT_HANDLE hAdapter;
} D3DKMT_OPENADAPTERFROMLUID;

typedef struct _D3DKMT_OPENADAPTERFROMDEVICENAME {
    PCWSTR pDeviceName;
    D3DKMT_HANDLE hAdapter;
    LUID AdapterLuid;
} D3DKMT_OPENADAPTERFROMDEVICENAME;

static_assert(sizeof(D3DKMT_OPENADAPTERFROMDEVICENAME) == (sizeof(void *) == 8 ? 24 : 16));

typedef struct _D3DKMT_CLOSEADAPTER {
    D3DKMT_HANDLE hAdapter;
} D3DKMT_CLOSEADAPTER;

typedef struct _D3DKMT_QUERYADAPTERINFO {
    D3DKMT_HANDLE hAdapter;
    UINT Type;
    void *pPrivateDriverData;
    UINT PrivateDriverDataSize;
} D3DKMT_QUERYADAPTERINFO;

enum {
    KMTQAITYPE_UMDRIVERNAME = 1,
    KMTQAITYPE_GETSEGMENTSIZE = 3,
    KMTQAITYPE_ADAPTERGUID = 4,
    KMTQAITYPE_ADAPTERADDRESS = 6,
    KMTQAITYPE_ADAPTERREGISTRYINFO = 8,
    KMTQAITYPE_CURRENTDISPLAYMODE = 9,
    KMTQAITYPE_CHECKDRIVERUPDATESTATUS = 11,
    KMTQAITYPE_DRIVERVERSION = 13,
    KMTQAITYPE_ADAPTERTYPE = 15,
    KMTQAITYPE_UMD_DRIVER_VERSION = 18,
    KMTQAITYPE_PHYSICALADAPTERCOUNT = 30,
    KMTQAITYPE_PHYSICALADAPTERDEVICEIDS = 31,
    KMTQAITYPE_QUERYREGISTRY = 48,
    KMTQAITYPE_ADAPTERGUID_RENDER = 52,
    KMTQAITYPE_ADAPTERADDRESS_RENDER = 53,
    KMTQAITYPE_ADAPTERREGISTRYINFO_RENDER = 54,
    KMTQAITYPE_CHECKDRIVERUPDATESTATUS_RENDER = 55,
    KMTQAITYPE_DRIVERVERSION_RENDER = 56,
    KMTQAITYPE_ADAPTERTYPE_RENDER = 57,
    KMTQAITYPE_QUERY_ADAPTER_UNIQUE_GUID = 60,
    KMTQAITYPE_DRIVER_DESCRIPTION = 65,
    KMTQAITYPE_DRIVER_DESCRIPTION_RENDER = 66,
    KMTQAITYPE_WDDM_2_7_CAPS = 70,
};

typedef struct _D3DKMT_SEGMENTSIZEINFO {
    ULONGLONG DedicatedVideoMemorySize;
    ULONGLONG DedicatedSystemMemorySize;
    ULONGLONG SharedSystemMemorySize;
} D3DKMT_SEGMENTSIZEINFO;

typedef struct _D3DKMT_ADAPTERADDRESS {
    UINT BusNumber;
    UINT DeviceNumber;
    UINT FunctionNumber;
} D3DKMT_ADAPTERADDRESS;

typedef struct _D3DKMT_ADAPTERREGISTRYINFO {
    WCHAR AdapterString[MAX_PATH];
    WCHAR BiosString[MAX_PATH];
    WCHAR DacType[MAX_PATH];
    WCHAR ChipType[MAX_PATH];
} D3DKMT_ADAPTERREGISTRYINFO;

typedef struct _D3DKMT_UMDFILENAMEINFO {
    UINT Version;
    WCHAR UmdFileName[MAX_PATH];
} D3DKMT_UMDFILENAMEINFO;

typedef struct _D3DKMT_DEVICE_IDS {
    UINT VendorID;
    UINT DeviceID;
    UINT SubVendorID;
    UINT SubSystemID;
    UINT RevisionID;
    UINT BusType;
} D3DKMT_DEVICE_IDS;

typedef struct _D3DKMT_QUERY_DEVICE_IDS {
    UINT PhysicalAdapterIndex;
    D3DKMT_DEVICE_IDS DeviceIds;
} D3DKMT_QUERY_DEVICE_IDS;

typedef struct _D3DKMT_DRIVER_DESCRIPTION {
    WCHAR DriverDescription[4096];
} D3DKMT_DRIVER_DESCRIPTION;

typedef struct _D3DDDI_QUERYREGISTRY_INFO {
    UINT QueryType;
    UINT QueryFlags;
    WCHAR ValueName[MAX_PATH];
    ULONG ValueType;
    ULONG PhysicalAdapterIndex;
    ULONG OutputValueSize;
    UINT Status;
    union {
        DWORD OutputDword;
        UINT64 OutputQword;
        WCHAR OutputString[1];
        BYTE OutputBinary[1];
    };
} D3DDDI_QUERYREGISTRY_INFO;
static_assert(sizeof(D3DDDI_QUERYREGISTRY_INFO) == 552);

#define KMT_QUERYREGISTRY_ADAPTERKEY 1
#define KMT_QUERYREGISTRY_STATUS_SUCCESS 0
#define KMT_QUERYREGISTRY_STATUS_BUFFER_OVERFLOW 1
#define KMT_QUERYREGISTRY_STATUS_FAIL 2

/* the adapter type bits: render, display and software. */
#define KMT_TYPE_RENDER 0x1
#define KMT_TYPE_DISPLAY 0x2
#define KMT_TYPE_SOFTWARE 0x4

#define KMT_BUS_PCI 3

#define MAX_ADAPTERS 16
/* windows' adapter handles are kernel handles; these are only told apart by their index. */
#define HANDLE_BASE 0x40000000u

typedef struct KMT_ADAPTER {
    DXGI_ADAPTER_DESC1 Desc;
    LARGE_INTEGER UmdVersion;
} KMT_ADAPTER;

static KMT_ADAPTER g_adapters[MAX_ADAPTERS];
static UINT g_count;
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static volatile LONG g_open[MAX_ADAPTERS];

typedef HRESULT(WINAPI *CREATE_FACTORY)(REFIID riid, void **factory);

static BOOL CALLBACK enumerate(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
    WCHAR path[MAX_PATH + 16], loaded[RTL_NUMBER_OF(path)];
#if defined(__i386__)
    UINT n = GetSystemWow64DirectoryW(path, MAX_PATH);
#else
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
#endif
    if (!n || n >= MAX_PATH)
        return FALSE;
    lstrcpyW(path + n, L"\\dxgi.dll");
    HMODULE dxgi = LoadLibraryW(path);
    if (!dxgi)
        return FALSE;
    DWORD length = GetModuleFileNameW(dxgi, loaded, RTL_NUMBER_OF(loaded));
    if (!length || length >= RTL_NUMBER_OF(loaded) || lstrcmpiW(path, loaded)) {
        FreeLibrary(dxgi);
        return FALSE;
    }
    CREATE_FACTORY create = dxgi ? (CREATE_FACTORY)(void *)GetProcAddress(dxgi, "CreateDXGIFactory1") : nullptr;
    IDXGIFactory1 *factory = nullptr;
    if (!create || FAILED(create(&IID_IDXGIFactory1, (void **)&factory)) || !factory) {
        FreeLibrary(dxgi);
        return FALSE;
    }
    IDXGIAdapter1 *adapter = nullptr;
    for (UINT i = 0; g_count < MAX_ADAPTERS && SUCCEEDED(factory->lpVtbl->EnumAdapters1(factory, i, &adapter)); i++) {
        KMT_ADAPTER *a = &g_adapters[g_count];
        if (SUCCEEDED(adapter->lpVtbl->GetDesc1(adapter, &a->Desc))) {
            if (FAILED(adapter->lpVtbl->CheckInterfaceSupport(adapter, &IID_IDXGIDevice, &a->UmdVersion)))
                a->UmdVersion.QuadPart = 0;
            g_count++;
        }
        adapter->lpVtbl->Release(adapter);
    }
    factory->lpVtbl->Release(factory);
    FreeLibrary(dxgi);
    return TRUE;
}

static UINT adapters(void)
{
    InitOnceExecuteOnce(&g_once, enumerate, nullptr, nullptr);
    return g_count;
}

static KMT_ADAPTER *adapter_of(D3DKMT_HANDLE handle)
{
    if (handle < HANDLE_BASE) {
        ULONG luid = (ULONG)NtUserCallTwoParam(handle, 0, MIME_TWOPARAM_ADAPTERLUID);
        if (luid)
            for (UINT i = 0; i < adapters(); i++)
                if (g_adapters[i].Desc.AdapterLuid.LowPart == luid && !g_adapters[i].Desc.AdapterLuid.HighPart)
                    return &g_adapters[i];
        return nullptr;
    }
    UINT index = handle - HANDLE_BASE;
    if (handle < HANDLE_BASE || index >= adapters() || !g_open[index])
        return nullptr;
    return &g_adapters[index];
}

static NTSTATUS open_index(UINT index, UINT *handle)
{
    MIME_KMT_OPEN_LUID req = {.Luid = g_adapters[index].Desc.AdapterLuid};
    NTSTATUS status = NtGdiDdDDIOpenAdapterFromLuid(&req);
    if (NT_SUCCESS(status)) {
        *handle = req.Adapter;
        return status;
    }
    if (status != STATUS_INVALID_PARAMETER)
        return status;
    /* Registry-backed emulated DXGI adapters have no kernel display handle. */
    InterlockedIncrement(&g_open[index]);
    *handle = HANDLE_BASE + index;
    return STATUS_SUCCESS;
}

static NTSTATUS close_handle(UINT handle)
{
    if (handle < HANDLE_BASE)
        return NtGdiDdDDICloseAdapter(&handle);
    UINT i = handle - HANDLE_BASE;
    if (i >= adapters())
        return KMT_INVALID_PARAMETER;
    LONG n = InterlockedCompareExchange(&g_open[i], 0, 0);
    while (n > 0) {
        LONG prev = InterlockedCompareExchange(&g_open[i], n - 1, n);
        if (prev == n)
            return KMT_SUCCESS;
        n = prev;
    }
    return KMT_INVALID_PARAMETER;
}

static NTSTATUS fill_list(D3DKMT_ADAPTERINFO *out, UINT count)
{
    D3DKMT_ADAPTERINFO list[MAX_ADAPTERS] = {};
    MIME_DISPLAY_PATH paths[MIME_USER_MAX_MONITORS];
    UINT sources = RTL_NUMBER_OF(paths);
    if (!NT_SUCCESS(NtUserQueryDisplayConfig(MIME_QDC_ACTIVE, &sources, paths, nullptr, 0)))
        sources = 0;
    for (UINT i = 0; i < count; i++) {
        D3DKMT_ADAPTERINFO *info = &list[i];
        NTSTATUS status = open_index(i, &info->hAdapter);
        if (!NT_SUCCESS(status)) {
            while (i)
                close_handle(list[--i].hAdapter);
            return status;
        }
        info->AdapterLuid = g_adapters[i].Desc.AdapterLuid;
        for (UINT j = 0; j < sources; j++)
            if (paths[j].Adapter.LowPart == info->AdapterLuid.LowPart &&
                paths[j].Adapter.HighPart == info->AdapterLuid.HighPart)
                info->NumOfSources++;
    }
    memcpy(out, list, count * sizeof(*list));
    return KMT_SUCCESS;
}

/* each listed adapter is opened, and the caller closes it. */
WINGDIAPI NTSTATUS APIENTRY D3DKMTEnumAdapters2(D3DKMT_ENUMADAPTERS2 *enumerate)
{
    if (!enumerate)
        return KMT_INVALID_PARAMETER;
    UINT count = adapters();
    if (!enumerate->pAdapters) {
        enumerate->NumAdapters = count;
        return KMT_SUCCESS;
    }
    if (enumerate->NumAdapters < count) {
        enumerate->NumAdapters = count;
        return KMT_BUFFER_TOO_SMALL;
    }
    NTSTATUS status = fill_list(enumerate->pAdapters, count);
    if (!NT_SUCCESS(status))
        return status;
    enumerate->NumAdapters = count;
    return KMT_SUCCESS;
}

WINGDIAPI NTSTATUS APIENTRY D3DKMTEnumAdapters(D3DKMT_ENUMADAPTERS *enumerate)
{
    if (!enumerate)
        return KMT_INVALID_PARAMETER;
    UINT count = adapters();
    NTSTATUS status = fill_list(enumerate->Adapters, count);
    if (!NT_SUCCESS(status))
        return status;
    enumerate->NumAdapters = count;
    return KMT_SUCCESS;
}

WINGDIAPI NTSTATUS APIENTRY D3DKMTOpenAdapterFromLuid(D3DKMT_OPENADAPTERFROMLUID *open)
{
    if (!open)
        return KMT_INVALID_PARAMETER;
    UINT count = adapters();
    for (UINT i = 0; i < count; i++)
        if (g_adapters[i].Desc.AdapterLuid.LowPart == open->AdapterLuid.LowPart &&
            g_adapters[i].Desc.AdapterLuid.HighPart == open->AdapterLuid.HighPart) {
            return open_index(i, &open->hAdapter);
        }
    return KMT_INVALID_PARAMETER;
}

/* Open the display name against one Win32k monitor snapshot. */
WINGDIAPI NTSTATUS APIENTRY D3DKMTOpenAdapterFromDeviceName(D3DKMT_OPENADAPTERFROMDEVICENAME *open)
{
    if (!open)
        return KMT_INVALID_PARAMETER;
    MIME_KMT_OPEN_NAME req = {.Name = open->pDeviceName};
    NTSTATUS status = NtGdiDdDDIOpenAdapterFromDeviceName(&req);
    if (NT_SUCCESS(status)) {
        open->hAdapter = req.Adapter;
        open->AdapterLuid = req.Luid;
    }
    return status;
}

WINGDIAPI NTSTATUS APIENTRY D3DKMTEnumAdapters3(MIME_KMT_ENUM3 *enumerate)
{
    return NtDxgkEnumAdapters3(enumerate);
}

WINGDIAPI NTSTATUS APIENTRY D3DKMTCloseAdapter(const D3DKMT_CLOSEADAPTER *close)
{
    return close ? close_handle(close->hAdapter) : KMT_INVALID_PARAMETER;
}

WINGDIAPI NTSTATUS APIENTRY D3DKMTOpenAdapterFromHdc(MIME_KMT_OPEN_DC *open)
{
    return NtGdiDdDDIOpenAdapterFromHdc(open);
}

WINGDIAPI NTSTATUS APIENTRY D3DKMTGetDisplayModeList(MIME_KMT_MODE_LIST *modes)
{
    return NtGdiDdDDIGetDisplayModeList(modes);
}

WINGDIAPI NTSTATUS APIENTRY D3DKMTGetSharedResourceAdapterLuid(MIME_KMT_SHARED_LUID *query)
{
    return NtGdiDdDDIGetSharedResourceAdapterLuid(query);
}

static BOOL terminated(const WCHAR *text, UINT count)
{
    for (UINT i = 0; i < count; i++)
        if (!text[i])
            return TRUE;
    return FALSE;
}

#define NEED(type)                                                                                                     \
    do {                                                                                                               \
        if (query->PrivateDriverDataSize != sizeof(type))                                                              \
            return KMT_INVALID_PARAMETER;                                                                              \
    } while (0)

WINGDIAPI NTSTATUS APIENTRY D3DKMTQueryAdapterInfo(const D3DKMT_QUERYADAPTERINFO *query)
{
    if (!query || !query->pPrivateDriverData)
        return KMT_INVALID_PARAMETER;
    if (query->Type == KMTQAITYPE_CURRENTDISPLAYMODE ||
        (query->hAdapter < HANDLE_BASE &&
         (query->Type == KMTQAITYPE_ADAPTERADDRESS || query->Type == KMTQAITYPE_ADAPTERADDRESS_RENDER))) {
        MIME_KMT_QUERY req = {query->hAdapter, query->Type, query->pPrivateDriverData, query->PrivateDriverDataSize};
        return NtGdiDdDDIQueryAdapterInfo(&req);
    }
    KMT_ADAPTER *a = adapter_of(query->hAdapter);
    if (!a)
        return KMT_INVALID_PARAMETER;
    const DXGI_ADAPTER_DESC1 *d = &a->Desc;
    BOOL software = (d->Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
    void *data = query->pPrivateDriverData;
    switch (query->Type) {
    case KMTQAITYPE_GETSEGMENTSIZE: {
        NEED(D3DKMT_SEGMENTSIZEINFO);
        D3DKMT_SEGMENTSIZEINFO *size = data;
        size->DedicatedVideoMemorySize = d->DedicatedVideoMemory;
        size->DedicatedSystemMemorySize = d->DedicatedSystemMemory;
        size->SharedSystemMemorySize = d->SharedSystemMemory;
        return KMT_SUCCESS;
    }
    case KMTQAITYPE_ADAPTERTYPE:
    case KMTQAITYPE_ADAPTERTYPE_RENDER: {
        NEED(UINT);
        ULONG display = (ULONG)NtUserCallTwoParam(0, 0, MIME_TWOPARAM_DISPLAYADAPTERLUID);
        *(UINT *)data = KMT_TYPE_RENDER | (software ? KMT_TYPE_SOFTWARE : 0) |
                        (!d->AdapterLuid.HighPart && d->AdapterLuid.LowPart == display ? KMT_TYPE_DISPLAY : 0);
        return KMT_SUCCESS;
    }
    case KMTQAITYPE_DRIVERVERSION:
    case KMTQAITYPE_DRIVERVERSION_RENDER:
        NEED(UINT);
        /* The native KMT synchronization backend does not implement a WDDM rendering DDI. */
        return KMT_NOT_SUPPORTED;
    case KMTQAITYPE_UMD_DRIVER_VERSION:
        NEED(LARGE_INTEGER);
        *(LARGE_INTEGER *)data = a->UmdVersion;
        return KMT_SUCCESS;
    case KMTQAITYPE_CHECKDRIVERUPDATESTATUS:
    case KMTQAITYPE_CHECKDRIVERUPDATESTATUS_RENDER:
        NEED(BOOL);
        *(BOOL *)data = FALSE;
        return KMT_SUCCESS;
    case KMTQAITYPE_PHYSICALADAPTERCOUNT:
        NEED(UINT);
        *(UINT *)data = 1;
        return KMT_SUCCESS;
    case KMTQAITYPE_PHYSICALADAPTERDEVICEIDS: {
        NEED(D3DKMT_QUERY_DEVICE_IDS);
        D3DKMT_QUERY_DEVICE_IDS *ids = data;
        if (ids->PhysicalAdapterIndex)
            return KMT_INVALID_PARAMETER;
        ids->DeviceIds.VendorID = d->VendorId;
        ids->DeviceIds.DeviceID = d->DeviceId;
        ids->DeviceIds.SubVendorID = d->SubSysId & 0xFFFF;
        ids->DeviceIds.SubSystemID = d->SubSysId >> 16;
        ids->DeviceIds.RevisionID = d->Revision;
        ids->DeviceIds.BusType = software ? 0 : KMT_BUS_PCI;
        return KMT_SUCCESS;
    }
    case KMTQAITYPE_ADAPTERADDRESS:
    case KMTQAITYPE_ADAPTERADDRESS_RENDER: {
        NEED(D3DKMT_ADAPTERADDRESS);
        D3DKMT_ADAPTERADDRESS *address = data;
        UINT index = (UINT)(a - g_adapters);
        address->BusNumber = software ? 0 : index + 1;
        address->DeviceNumber = 0;
        address->FunctionNumber = 0;
        return KMT_SUCCESS;
    }
    /* the adapter's guid is made from its luid and ids, so it stays the same across processes. */
    case KMTQAITYPE_ADAPTERGUID:
    case KMTQAITYPE_ADAPTERGUID_RENDER:
    case KMTQAITYPE_QUERY_ADAPTER_UNIQUE_GUID: {
        NEED(GUID);
        GUID *guid = data;
        guid->Data1 = d->AdapterLuid.LowPart;
        guid->Data2 = (USHORT)d->VendorId;
        guid->Data3 = (USHORT)d->DeviceId;
        memset(guid->Data4, 0, sizeof(guid->Data4));
        guid->Data4[0] = 0x4D; /* "MIME" */
        guid->Data4[1] = 0x49;
        guid->Data4[2] = 0x4D;
        guid->Data4[3] = 0x45;
        return KMT_SUCCESS;
    }
    case KMTQAITYPE_ADAPTERREGISTRYINFO:
    case KMTQAITYPE_ADAPTERREGISTRYINFO_RENDER: {
        NEED(D3DKMT_ADAPTERREGISTRYINFO);
        D3DKMT_ADAPTERREGISTRYINFO *info = data;
        memset(info, 0, sizeof(*info));
        lstrcpynW(info->AdapterString, d->Description, MAX_PATH);
        lstrcpynW(info->ChipType, d->Description, MAX_PATH);
        lstrcpynW(info->DacType, software ? L"" : L"Integrated RAMDAC", MAX_PATH);
        return KMT_SUCCESS;
    }
    case KMTQAITYPE_DRIVER_DESCRIPTION:
    case KMTQAITYPE_DRIVER_DESCRIPTION_RENDER: {
        NEED(D3DKMT_DRIVER_DESCRIPTION);
        D3DKMT_DRIVER_DESCRIPTION *description = data;
        memset(description, 0, sizeof(*description));
        lstrcpynW(description->DriverDescription, d->Description, RTL_NUMBER_OF(description->DriverDescription));
        return KMT_SUCCESS;
    }
    /* D3DKMT_WDDM_2_7_CAPS: no bit is set, the processor schedules the gpu's work and not the gpu itself. */
    case KMTQAITYPE_WDDM_2_7_CAPS: {
        NEED(UINT);
        *(UINT *)data = 0;
        return KMT_SUCCESS;
    }
    /*
     * a value of the adapter's driver key, which only the gpu of the display class key has. the khronos loader a
     * program ships reads VulkanDriverName here: a first time for its size, then with room after the structure.
     */
    case KMTQAITYPE_QUERYREGISTRY: {
        if (query->PrivateDriverDataSize < sizeof(D3DDDI_QUERYREGISTRY_INFO))
            return KMT_INVALID_PARAMETER;
        D3DDDI_QUERYREGISTRY_INFO *info = data;
        info->Status = KMT_QUERYREGISTRY_STATUS_FAIL;
        info->OutputValueSize = 0;
        HKEY key;
        if (info->QueryType != KMT_QUERYREGISTRY_ADAPTERKEY || a != &g_adapters[0] || software ||
            !terminated(info->ValueName, MAX_PATH) ||
            RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                          L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}\\0000", 0,
                          KEY_QUERY_VALUE, &key))
            return KMT_SUCCESS;
        DWORD type = 0, size = 0;
        if (!RegQueryValueExW(key, info->ValueName, nullptr, &type, nullptr, &size) && type == info->ValueType) {
            info->OutputValueSize = size;
            if (size > query->PrivateDriverDataSize - offsetof(D3DDDI_QUERYREGISTRY_INFO, OutputDword))
                info->Status = KMT_QUERYREGISTRY_STATUS_BUFFER_OVERFLOW;
            else if (!RegQueryValueExW(key, info->ValueName, nullptr, nullptr, (BYTE *)&info->OutputDword, &size))
                info->Status = KMT_QUERYREGISTRY_STATUS_SUCCESS;
        }
        RegCloseKey(key);
        return KMT_SUCCESS;
    }
    /* the user mode driver of every adapter is mime's d3d runtime itself. */
    case KMTQAITYPE_UMDRIVERNAME: {
        NEED(D3DKMT_UMDFILENAMEINFO);
        D3DKMT_UMDFILENAMEINFO *name = data;
        static const WCHAR *const drivers[] = {L"d3d9.dll", L"d3d10core.dll", L"d3d11.dll", L"d3d12.dll"};
        if (name->Version >= RTL_NUMBER_OF(drivers))
            return KMT_INVALID_PARAMETER;
        UINT n = GetSystemDirectoryW(name->UmdFileName, MAX_PATH);
        if (!n || n + 1 + lstrlenW(drivers[name->Version]) >= MAX_PATH)
            return KMT_INVALID_PARAMETER;
        name->UmdFileName[n] = L'\\';
        lstrcpyW(name->UmdFileName + n + 1, drivers[name->Version]);
        return KMT_SUCCESS;
    }
    default: {
        char text[96];
        _snprintf(text, sizeof(text), "gdi32: D3DKMTQueryAdapterInfo type %u size %u is not answered\n", query->Type,
                  query->PrivateDriverDataSize);
        OutputDebugStringA(text);
        return KMT_NOT_SUPPORTED;
    }
    }
}
