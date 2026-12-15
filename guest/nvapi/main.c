#include <mime/win32/winbase.h>
#include <mime/win32/d3d11.h>
#include <mime/win32/dxgi.h>

int _fltused = 0x9875;

typedef int NvAPI_Status;
typedef UINT NvU32;
typedef unsigned char NvU8;
typedef char NvAPI_ShortString[64];
typedef void *NvPhysicalGpuHandle;
typedef void *NvLogicalGpuHandle;
typedef void *NVDX_ObjectHandle;
typedef void *StereoHandle;

#define NVAPI_OK 0
#define NVAPI_ERROR (-1)
#define NVAPI_LIBRARY_NOT_FOUND (-2)
#define NVAPI_NO_IMPLEMENTATION (-3)
#define NVAPI_API_NOT_INITIALIZED (-4)
#define NVAPI_INVALID_ARGUMENT (-5)
#define NVAPI_NVIDIA_DEVICE_NOT_FOUND (-6)
#define NVAPI_END_ENUMERATION (-7)
#define NVAPI_INVALID_HANDLE (-8)
#define NVAPI_INCOMPATIBLE_STRUCT_VERSION (-9)
#define NVAPI_INVALID_POINTER (-14)
#define NVAPI_STEREO_NOT_INITIALIZED (-140)

#define NVAPI_MAX_PHYSICAL_GPUS 64
#define NVAPI_MAX_LOGICAL_GPUS 64
#define NVAPI_VENDOR_NVIDIA 0x10DEu

typedef enum {
  NVAPI_DEVICE_FEATURE_LEVEL_NULL = -1,
  NVAPI_DEVICE_FEATURE_LEVEL_10_0 = 0,
  NVAPI_DEVICE_FEATURE_LEVEL_10_0_PLUS = 1,
  NVAPI_DEVICE_FEATURE_LEVEL_10_1 = 2,
  NVAPI_DEVICE_FEATURE_LEVEL_11_0 = 3
} NVAPI_DEVICE_FEATURE_LEVEL;

typedef struct {
  NvU32 version;
  NvU32 maxNumAFRGroups;
  NvU32 numAFRGroups;
  NvU32 currentAFRIndex;
  NvU32 nextFrameAFRIndex;
  NvU32 previousFrameAFRIndex;
  NvU32 bIsCurAFRGroupNew;
} NV_GET_CURRENT_SLI_STATE_V1;

typedef struct {
  NvU32 version;
  NvU32 maxNumAFRGroups;
  NvU32 numAFRGroups;
  NvU32 currentAFRIndex;
  NvU32 nextFrameAFRIndex;
  NvU32 previousFrameAFRIndex;
  NvU32 bIsCurAFRGroupNew;
  NvU32 numVRSLIGpus;
} NV_GET_CURRENT_SLI_STATE_V2;

typedef struct {
  NvU32 version;
  NvU32 dedicatedVideoMemory;
  NvU32 availableDedicatedVideoMemory;
  NvU32 systemVideoMemory;
  NvU32 sharedSystemMemory;
} NV_DISPLAY_DRIVER_MEMORY_INFO_V1;

typedef struct {
  NvU32 version;
  NvU32 dedicatedVideoMemory;
  NvU32 availableDedicatedVideoMemory;
  NvU32 systemVideoMemory;
  NvU32 sharedSystemMemory;
  NvU32 curAvailableDedicatedVideoMemory;
} NV_DISPLAY_DRIVER_MEMORY_INFO_V2;

typedef struct {
  NvU32 version;
  NvU32 dedicatedVideoMemory;
  NvU32 availableDedicatedVideoMemory;
  NvU32 systemVideoMemory;
  NvU32 sharedSystemMemory;
  NvU32 curAvailableDedicatedVideoMemory;
  NvU32 dedicatedVideoMemoryEvictionsSize;
  NvU32 dedicatedVideoMemoryEvictionCount;
} NV_DISPLAY_DRIVER_MEMORY_INFO_V3;

#define MAKE_NVAPI_VERSION(type, ver) ((NvU32)(sizeof(type) | ((ver) << 16)))

typedef struct {
  char name[64];
  NvU32 vendor_id;
  NvU32 device_id;
  NvU32 subsys_id;
  NvU32 revision;
  NvU32 dedicated_kb;
  NvU32 shared_kb;
  NvU32 system_kb;
} NvGpuInfo;

static SRWLOCK g_lock = SRWLOCK_INIT;
static LONG g_init_count;
static NvU32 g_gpu_count;
static NvGpuInfo g_gpus[NVAPI_MAX_PHYSICAL_GPUS];
static NvU32 g_driver_version;
static char g_branch_string[64];

typedef HRESULT(WINAPI *PFN_CreateDXGIFactory1)(REFIID, void **);
typedef HRESULT(WINAPI *PFN_D3D11CreateDevice)(
  IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
  const D3D_FEATURE_LEVEL *, UINT, UINT,
  ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);
typedef HRESULT(WINAPI *PFN_D3D11CreateDeviceAndSwapChain)(
  IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
  const D3D_FEATURE_LEVEL *, UINT, UINT,
  const DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **,
  ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

static void copy_short_string(char dst[64], const char *src) {
  UINT i = 0;

  while (i < 63 && src[i]) {
    dst[i] = src[i];
    i++;
  }

  dst[i] = 0;
}

static void wide_to_short_string(char dst[64], const WCHAR *src) {
  UINT i = 0;

  while (i < 63 && src[i]) {
    dst[i] = src[i] < 0x80 ? (char)src[i] : '?';
    i++;
  }

  dst[i] = 0;
}

static NvU32 format_branch(char dst[64], NvU32 driver_ver) {
  NvU32 major = driver_ver / 100;
  char buf[64];
  char digits[16];
  UINT n = 0;

  if (major == 0) {
    major = 550;
  }

  do {
    digits[n++] = (char)('0' + (major % 10));
    major /= 10;
  } while (major && n < sizeof(digits));

  UINT pos = 0;
  buf[pos++] = 'r';

  while (n > 0) {
    buf[pos++] = digits[--n];
  }

  buf[pos++] = '_';
  buf[pos++] = '0';
  buf[pos++] = '0';
  buf[pos] = 0;
  copy_short_string(dst, buf);
  return pos;
}

static BOOL probe_nvidia_gpus(void) {
  HMODULE dxgi = LoadLibraryW(L"dxgi.dll");

  if (!dxgi) {
    return FALSE;
  }

  PFN_CreateDXGIFactory1 create_factory =
    (PFN_CreateDXGIFactory1)GetProcAddress(dxgi, "CreateDXGIFactory1");

  if (!create_factory) {
    return FALSE;
  }

  IDXGIFactory1 *factory = nullptr;

  if (FAILED(create_factory(&IID_IDXGIFactory1, (void **)&factory)) ||
      !factory) {
    return FALSE;
  }

  g_gpu_count = 0;
  g_driver_version = 55000;

  for (UINT i = 0; g_gpu_count < NVAPI_MAX_PHYSICAL_GPUS; i++) {
    IDXGIAdapter1 *adapter = nullptr;
    HRESULT hr = factory->lpVtbl->EnumAdapters1(factory, i, &adapter);

    if (FAILED(hr) || !adapter) {
      break;
    }

    DXGI_ADAPTER_DESC1 desc = {};

    if (SUCCEEDED(adapter->lpVtbl->GetDesc1(adapter, &desc)) &&
        desc.VendorId == NVAPI_VENDOR_NVIDIA &&
        !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
      NvGpuInfo *info = &g_gpus[g_gpu_count++];
      wide_to_short_string(info->name, desc.Description);
      info->vendor_id = desc.VendorId;
      info->device_id = desc.DeviceId;
      info->subsys_id = desc.SubSysId;
      info->revision = desc.Revision;
      info->dedicated_kb = (NvU32)(desc.DedicatedVideoMemory >> 10);
      info->system_kb = (NvU32)(desc.DedicatedSystemMemory >> 10);
      info->shared_kb = (NvU32)(desc.SharedSystemMemory >> 10);

      if (g_gpu_count == 1) {
        LARGE_INTEGER umd = {};

        if (SUCCEEDED(adapter->lpVtbl->CheckInterfaceSupport(
              adapter, &IID_IDXGIDevice, &umd))) {
          NvU32 p2 = (NvU32)((umd.LowPart >> 16) & 0xFFFFu);
          NvU32 p3 = (NvU32)(umd.LowPart & 0xFFFFu);

          if (p2 >= 10) {
            g_driver_version = (p2 - 10) * 10000 + p3;
          }
        }
      }
    }

    adapter->lpVtbl->Release(adapter);
  }

  factory->lpVtbl->Release(factory);
  format_branch(g_branch_string, g_driver_version);
  return g_gpu_count > 0;
}

static NvGpuInfo *resolve_gpu(NvPhysicalGpuHandle handle) {
  ULONG_PTR index = (ULONG_PTR)handle;

  if (index == 0 || index > g_gpu_count) {
    return nullptr;
  }

  return &g_gpus[index - 1];
}

static NVAPI_DEVICE_FEATURE_LEVEL map_feature_level(D3D_FEATURE_LEVEL fl) {
  if (fl >= D3D_FEATURE_LEVEL_11_0) {
    return NVAPI_DEVICE_FEATURE_LEVEL_11_0;
  }

  if (fl >= D3D_FEATURE_LEVEL_10_1) {
    return NVAPI_DEVICE_FEATURE_LEVEL_10_1;
  }

  if (fl >= D3D_FEATURE_LEVEL_10_0) {
    return NVAPI_DEVICE_FEATURE_LEVEL_10_0_PLUS;
  }

  return NVAPI_DEVICE_FEATURE_LEVEL_NULL;
}

static NvAPI_Status __cdecl nv_initialize(void) {
  AcquireSRWLockExclusive(&g_lock);

  if (g_init_count == 0) {
    if (!probe_nvidia_gpus()) {
      ReleaseSRWLockExclusive(&g_lock);
      return NVAPI_NVIDIA_DEVICE_NOT_FOUND;
    }
  }

  g_init_count++;
  ReleaseSRWLockExclusive(&g_lock);
  return NVAPI_OK;
}

static NvAPI_Status __cdecl nv_unload(void) {
  AcquireSRWLockExclusive(&g_lock);

  if (g_init_count == 0) {
    ReleaseSRWLockExclusive(&g_lock);
    return NVAPI_API_NOT_INITIALIZED;
  }

  g_init_count--;
  ReleaseSRWLockExclusive(&g_lock);
  return NVAPI_OK;
}

static NvAPI_Status __cdecl nv_get_error_message(
  NvAPI_Status nr,
  NvAPI_ShortString szDesc
) {
  if (!szDesc) {
    return NVAPI_INVALID_POINTER;
  }

  const char *msg = "NVAPI_ERROR";

  switch (nr) {
    case NVAPI_OK:
      msg = "NVAPI_OK";
      break;
    case NVAPI_LIBRARY_NOT_FOUND:
      msg = "NVAPI_LIBRARY_NOT_FOUND";
      break;
    case NVAPI_NO_IMPLEMENTATION:
      msg = "NVAPI_NO_IMPLEMENTATION";
      break;
    case NVAPI_API_NOT_INITIALIZED:
      msg = "NVAPI_API_NOT_INITIALIZED";
      break;
    case NVAPI_INVALID_ARGUMENT:
      msg = "NVAPI_INVALID_ARGUMENT";
      break;
    case NVAPI_NVIDIA_DEVICE_NOT_FOUND:
      msg = "NVAPI_NVIDIA_DEVICE_NOT_FOUND";
      break;
    case NVAPI_END_ENUMERATION:
      msg = "NVAPI_END_ENUMERATION";
      break;
    case NVAPI_INVALID_HANDLE:
      msg = "NVAPI_INVALID_HANDLE";
      break;
    case NVAPI_INCOMPATIBLE_STRUCT_VERSION:
      msg = "NVAPI_INCOMPATIBLE_STRUCT_VERSION";
      break;
    case NVAPI_INVALID_POINTER:
      msg = "NVAPI_INVALID_POINTER";
      break;
    case NVAPI_STEREO_NOT_INITIALIZED:
      msg = "NVAPI_STEREO_NOT_INITIALIZED";
      break;
    default:
      break;
  }

  copy_short_string(szDesc, msg);
  return NVAPI_OK;
}

static NvAPI_Status __cdecl nv_get_interface_version_string(
  NvAPI_ShortString szDesc
) {
  if (!szDesc) {
    return NVAPI_INVALID_POINTER;
  }

  copy_short_string(szDesc, "NVAPI Open Source Interface");
  return NVAPI_OK;
}

static NvAPI_Status __cdecl nv_sys_get_driver_and_branch_version(
  NvU32 *pDriverVersion,
  NvAPI_ShortString szBuildBranchString
) {
  if (!pDriverVersion || !szBuildBranchString) {
    return NVAPI_INVALID_POINTER;
  }

  if (g_init_count == 0) {
    return NVAPI_API_NOT_INITIALIZED;
  }

  *pDriverVersion = g_driver_version;
  copy_short_string(szBuildBranchString, g_branch_string);
  return NVAPI_OK;
}

static NvAPI_Status __cdecl nv_enum_physical_gpus(
  NvPhysicalGpuHandle handles[NVAPI_MAX_PHYSICAL_GPUS],
  NvU32 *pGpuCount
) {
  if (!handles || !pGpuCount) {
    return NVAPI_INVALID_POINTER;
  }

  if (g_init_count == 0) {
    return NVAPI_API_NOT_INITIALIZED;
  }

  if (g_gpu_count == 0) {
    *pGpuCount = 0;
    return NVAPI_NVIDIA_DEVICE_NOT_FOUND;
  }

  for (NvU32 i = 0; i < g_gpu_count; i++) {
    handles[i] = (NvPhysicalGpuHandle)(ULONG_PTR)(i + 1);
  }

  *pGpuCount = g_gpu_count;
  return NVAPI_OK;
}

static NvAPI_Status __cdecl nv_enum_logical_gpus(
  NvLogicalGpuHandle handles[NVAPI_MAX_LOGICAL_GPUS],
  NvU32 *pGpuCount
) {
  return nv_enum_physical_gpus((NvPhysicalGpuHandle *)handles, pGpuCount);
}

static NvAPI_Status __cdecl nv_gpu_get_full_name(
  NvPhysicalGpuHandle hPhysicalGpu,
  NvAPI_ShortString szName
) {
  if (!szName) {
    return NVAPI_INVALID_POINTER;
  }

  if (g_init_count == 0) {
    return NVAPI_API_NOT_INITIALIZED;
  }

  NvGpuInfo *info = resolve_gpu(hPhysicalGpu);

  if (!info) {
    return NVAPI_INVALID_HANDLE;
  }

  copy_short_string(szName, info->name);
  return NVAPI_OK;
}

static NvAPI_Status __cdecl nv_gpu_get_pci_identifiers(
  NvPhysicalGpuHandle hPhysicalGpu,
  NvU32 *pDeviceId,
  NvU32 *pSubSystemId,
  NvU32 *pRevisionId,
  NvU32 *pExtDeviceId
) {
  if (!pDeviceId || !pSubSystemId || !pRevisionId || !pExtDeviceId) {
    return NVAPI_INVALID_POINTER;
  }

  if (g_init_count == 0) {
    return NVAPI_API_NOT_INITIALIZED;
  }

  NvGpuInfo *info = resolve_gpu(hPhysicalGpu);

  if (!info) {
    return NVAPI_INVALID_HANDLE;
  }

  *pDeviceId = (info->device_id << 16) | (info->vendor_id & 0xFFFFu);
  *pSubSystemId = info->subsys_id;
  *pRevisionId = info->revision;
  *pExtDeviceId = info->device_id;
  return NVAPI_OK;
}

static NvAPI_Status __cdecl nv_gpu_get_memory_info(
  NvPhysicalGpuHandle hPhysicalGpu,
  NV_DISPLAY_DRIVER_MEMORY_INFO_V3 *pMemoryInfo
) {
  if (!pMemoryInfo) {
    return NVAPI_INVALID_POINTER;
  }

  if (g_init_count == 0) {
    return NVAPI_API_NOT_INITIALIZED;
  }

  NvGpuInfo *info = resolve_gpu(hPhysicalGpu);

  if (!info) {
    return NVAPI_INVALID_HANDLE;
  }

  NvU32 ver = pMemoryInfo->version;
  NvU32 v1 = MAKE_NVAPI_VERSION(NV_DISPLAY_DRIVER_MEMORY_INFO_V1, 1);
  NvU32 v2 = MAKE_NVAPI_VERSION(NV_DISPLAY_DRIVER_MEMORY_INFO_V2, 2);
  NvU32 v3 = MAKE_NVAPI_VERSION(NV_DISPLAY_DRIVER_MEMORY_INFO_V3, 3);

  if (ver != v1 && ver != v2 && ver != v3) {
    return NVAPI_INCOMPATIBLE_STRUCT_VERSION;
  }

  pMemoryInfo->dedicatedVideoMemory = info->dedicated_kb;
  pMemoryInfo->availableDedicatedVideoMemory = info->dedicated_kb;
  pMemoryInfo->systemVideoMemory = info->system_kb;
  pMemoryInfo->sharedSystemMemory = info->shared_kb;

  if (ver == v2 || ver == v3) {
    pMemoryInfo->curAvailableDedicatedVideoMemory = info->dedicated_kb;
  }

  if (ver == v3) {
    pMemoryInfo->dedicatedVideoMemoryEvictionsSize = 0;
    pMemoryInfo->dedicatedVideoMemoryEvictionCount = 0;
  }

  return NVAPI_OK;
}

static NvAPI_Status __cdecl nv_d3d11_create_device(
  IDXGIAdapter *pAdapter,
  D3D_DRIVER_TYPE DriverType,
  HMODULE Software,
  UINT Flags,
  const D3D_FEATURE_LEVEL *pFeatureLevels,
  UINT FeatureLevels,
  UINT SDKVersion,
  ID3D11Device **ppDevice,
  D3D_FEATURE_LEVEL *pFeatureLevel,
  ID3D11DeviceContext **ppImmediateContext,
  NVAPI_DEVICE_FEATURE_LEVEL *pSupportedLevel
) {
  HMODULE d3d11 = LoadLibraryW(L"d3d11.dll");

  if (!d3d11) {
    return NVAPI_LIBRARY_NOT_FOUND;
  }

  PFN_D3D11CreateDevice create_fn =
    (PFN_D3D11CreateDevice)GetProcAddress(d3d11, "D3D11CreateDevice");

  if (!create_fn) {
    return NVAPI_ERROR;
  }

  D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
  HRESULT hr = create_fn(
    pAdapter,
    DriverType,
    Software,
    Flags,
    pFeatureLevels,
    FeatureLevels,
    SDKVersion,
    ppDevice,
    &level,
    ppImmediateContext
  );

  if (FAILED(hr)) {
    if (pSupportedLevel) {
      *pSupportedLevel = NVAPI_DEVICE_FEATURE_LEVEL_NULL;
    }

    return NVAPI_ERROR;
  }

  if (pFeatureLevel) {
    *pFeatureLevel = level;
  }

  if (pSupportedLevel) {
    *pSupportedLevel = map_feature_level(level);
  }

  return NVAPI_OK;
}

static NvAPI_Status __cdecl nv_d3d11_create_device_and_swap_chain(
  IDXGIAdapter *pAdapter,
  D3D_DRIVER_TYPE DriverType,
  HMODULE Software,
  UINT Flags,
  const D3D_FEATURE_LEVEL *pFeatureLevels,
  UINT FeatureLevels,
  UINT SDKVersion,
  const DXGI_SWAP_CHAIN_DESC *pSwapChainDesc,
  IDXGISwapChain **ppSwapChain,
  ID3D11Device **ppDevice,
  D3D_FEATURE_LEVEL *pFeatureLevel,
  ID3D11DeviceContext **ppImmediateContext,
  NVAPI_DEVICE_FEATURE_LEVEL *pSupportedLevel
) {
  HMODULE d3d11 = LoadLibraryW(L"d3d11.dll");

  if (!d3d11) {
    return NVAPI_LIBRARY_NOT_FOUND;
  }

  PFN_D3D11CreateDeviceAndSwapChain create_fn =
    (PFN_D3D11CreateDeviceAndSwapChain)GetProcAddress(
      d3d11,
      "D3D11CreateDeviceAndSwapChain"
    );

  if (!create_fn) {
    return NVAPI_ERROR;
  }

  D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
  HRESULT hr = create_fn(
    pAdapter,
    DriverType,
    Software,
    Flags,
    pFeatureLevels,
    FeatureLevels,
    SDKVersion,
    pSwapChainDesc,
    ppSwapChain,
    ppDevice,
    &level,
    ppImmediateContext
  );

  if (FAILED(hr)) {
    if (pSupportedLevel) {
      *pSupportedLevel = NVAPI_DEVICE_FEATURE_LEVEL_NULL;
    }

    return NVAPI_ERROR;
  }

  if (pFeatureLevel) {
    *pFeatureLevel = level;
  }

  if (pSupportedLevel) {
    *pSupportedLevel = map_feature_level(level);
  }

  return NVAPI_OK;
}

static NvAPI_Status __cdecl nv_d3d_get_current_sli_state(
  IUnknown *pDevice,
  NV_GET_CURRENT_SLI_STATE_V2 *pSliState
) {
  if (!pDevice || !pSliState) {
    return NVAPI_INVALID_ARGUMENT;
  }

  NvU32 ver = pSliState->version;
  NvU32 v1 = MAKE_NVAPI_VERSION(NV_GET_CURRENT_SLI_STATE_V1, 1);
  NvU32 v2 = MAKE_NVAPI_VERSION(NV_GET_CURRENT_SLI_STATE_V2, 2);

  if (ver != v1 && ver != v2) {
    return NVAPI_INCOMPATIBLE_STRUCT_VERSION;
  }

  pSliState->maxNumAFRGroups = 1;
  pSliState->numAFRGroups = 1;
  pSliState->currentAFRIndex = 0;
  pSliState->nextFrameAFRIndex = 0;
  pSliState->previousFrameAFRIndex = 0;
  pSliState->bIsCurAFRGroupNew = 0;

  if (ver == v2) {
    pSliState->numVRSLIGpus = 0;
  }

  return NVAPI_OK;
}

static NvAPI_Status __cdecl nv_d3d_get_object_handle_for_resource(
  IUnknown *pDevice,
  IUnknown *pResource,
  NVDX_ObjectHandle *pObjHandle
) {
  if (!pDevice || !pResource || !pObjHandle) {
    return NVAPI_INVALID_ARGUMENT;
  }

  *pObjHandle = (NVDX_ObjectHandle)pResource;
  return NVAPI_OK;
}

static NvAPI_Status __cdecl nv_d3d_begin_resource_rendering(
  IUnknown *pDeviceOrContext,
  NVDX_ObjectHandle obj,
  NvU32 Flags
) {
  (void)Flags;

  if (!pDeviceOrContext || !obj) {
    return NVAPI_INVALID_ARGUMENT;
  }

  return NVAPI_OK;
}

static NvAPI_Status __cdecl nv_d3d_end_resource_rendering(
  IUnknown *pDeviceOrContext,
  NVDX_ObjectHandle obj,
  NvU32 Flags
) {
  (void)Flags;

  if (!pDeviceOrContext || !obj) {
    return NVAPI_INVALID_ARGUMENT;
  }

  return NVAPI_OK;
}

static NvAPI_Status __cdecl nv_stereo_is_enabled(NvU8 *pIsStereoEnabled) {
  if (!pIsStereoEnabled) {
    return NVAPI_INVALID_POINTER;
  }

  *pIsStereoEnabled = 0;
  return NVAPI_OK;
}

static NvAPI_Status __cdecl nv_stereo_create_handle_from_iunknown(
  IUnknown *pDevice,
  StereoHandle *pStereoHandle
) {
  (void)pDevice;

  if (pStereoHandle) {
    *pStereoHandle = nullptr;
  }

  return NVAPI_STEREO_NOT_INITIALIZED;
}

static NvAPI_Status __cdecl nv_stereo_destroy_handle(StereoHandle stereoHandle) {
  return stereoHandle ? NVAPI_INVALID_HANDLE : NVAPI_OK;
}

static NvAPI_Status __cdecl nv_stereo_is_activated(
  StereoHandle stereoHandle,
  NvU8 *pIsStereoOn
) {
  if (!pIsStereoOn) {
    return NVAPI_INVALID_POINTER;
  }

  *pIsStereoOn = 0;
  return stereoHandle ? NVAPI_OK : NVAPI_INVALID_HANDLE;
}

static NvAPI_Status __cdecl nv_stereo_set_convergence(
  StereoHandle stereoHandle,
  float newConvergence
) {
  (void)stereoHandle;
  (void)newConvergence;
  return NVAPI_STEREO_NOT_INITIALIZED;
}

static NvAPI_Status __cdecl nv_stereo_set_surface_creation_mode(
  StereoHandle stereoHandle,
  NvU32 creationMode
) {
  (void)stereoHandle;
  (void)creationMode;
  return NVAPI_STEREO_NOT_INITIALIZED;
}

void *__cdecl nvapi_QueryInterface(NvU32 id) {
  switch (id) {
    case 0x0150E828u:
      return (void *)nv_initialize;
    case 0xD22BDD7Eu:
      return (void *)nv_unload;
    case 0x6C2D048Cu:
      return (void *)nv_get_error_message;
    case 0x01053FA5u:
      return (void *)nv_get_interface_version_string;
    case 0x2926AAADu:
      return (void *)nv_sys_get_driver_and_branch_version;
    case 0xE5AC921Fu:
      return (void *)nv_enum_physical_gpus;
    case 0x48B3EA59u:
      return (void *)nv_enum_logical_gpus;
    case 0xCEEE8E9Fu:
      return (void *)nv_gpu_get_full_name;
    case 0x2DDFB66Eu:
      return (void *)nv_gpu_get_pci_identifiers;
    case 0x07F9B368u:
      return (void *)nv_gpu_get_memory_info;
    case 0x6A16D3A0u:
      return (void *)nv_d3d11_create_device;
    case 0xBB939EE5u:
      return (void *)nv_d3d11_create_device_and_swap_chain;
    case 0x4B708B54u:
      return (void *)nv_d3d_get_current_sli_state;
    case 0xFCEAC864u:
      return (void *)nv_d3d_get_object_handle_for_resource;
    case 0x91123D6Au:
      return (void *)nv_d3d_begin_resource_rendering;
    case 0x37E7191Cu:
      return (void *)nv_d3d_end_resource_rendering;
    case 0x348FF8E1u:
      return (void *)nv_stereo_is_enabled;
    case 0xAC7E37F4u:
      return (void *)nv_stereo_create_handle_from_iunknown;
    case 0x3A153134u:
      return (void *)nv_stereo_destroy_handle;
    case 0x1FB0BC30u:
      return (void *)nv_stereo_is_activated;
    case 0x3DD6B54Bu:
      return (void *)nv_stereo_set_convergence;
    case 0xF5DCFCBAu:
      return (void *)nv_stereo_set_surface_creation_mode;
    default:
      return nullptr;
  }
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved) {
  (void)module;
  (void)reason;
  (void)reserved;
  return TRUE;
}
