#include <mime/win32/winbase.h>
#include <mime/win32/d3d10_1.h>
#include <mime/win32/d3d11.h>

#define D3D10_DEVICE_FLAG_D3D10 0x40000000u
#define D3D10_DEVICE_FLAG_D3D10_1 0x80000000u

typedef LONG (APIENTRY *KmtProc)(void *args);
typedef HRESULT (APIENTRY *OpenAdapterProc)(void *args);
typedef HRESULT (WINAPI *RegisterLayersProc)(void *layers, UINT count);
typedef HRESULT (WINAPI *D3D11CreateDeviceProc)(
  IDXGIAdapter *adapter,
  D3D_DRIVER_TYPE type,
  HMODULE software,
  UINT flags,
  const D3D_FEATURE_LEVEL *levels,
  UINT count,
  UINT sdk,
  ID3D11Device **device,
  D3D_FEATURE_LEVEL *level,
  ID3D11DeviceContext **context
);

enum {
  KMT_CLOSE_ADAPTER,
  KMT_CREATE_ALLOCATION,
  KMT_CREATE_CONTEXT,
  KMT_CREATE_DEVICE,
  KMT_CREATE_SYNC_OBJECT,
  KMT_DESTROY_ALLOCATION,
  KMT_DESTROY_CONTEXT,
  KMT_DESTROY_DEVICE,
  KMT_DESTROY_SYNC_OBJECT,
  KMT_ESCAPE,
  KMT_GET_CONTEXT_SCHED_PRIO,
  KMT_GET_DEVICE_STATE,
  KMT_GET_DISPLAY_MODE_LIST,
  KMT_GET_MULTISAMPLE_LIST,
  KMT_GET_RUNTIME_DATA,
  KMT_GET_SHARED_PRIMARY,
  KMT_LOCK,
  KMT_OPEN_ADAPTER_FROM_HDC,
  KMT_OPEN_RESOURCE,
  KMT_PRESENT,
  KMT_QUERY_ADAPTER_INFO,
  KMT_QUERY_ALLOC_RESIDENCY,
  KMT_QUERY_RESOURCE_INFO,
  KMT_RENDER,
  KMT_SET_ALLOC_PRIO,
  KMT_SET_CONTEXT_SCHED_PRIO,
  KMT_SET_DISPLAY_MODE,
  KMT_SET_DISPLAY_PRIV_FMT,
  KMT_SET_GAMMA_RAMP,
  KMT_SET_VIDPN_OWNER,
  KMT_SIGNAL_SYNC_OBJECT,
  KMT_UNLOCK,
  KMT_WAIT_SYNC_OBJECT,
  KMT_WAIT_VBLANK,
  KMT_PROC_COUNT,
};

static HMODULE g_module;
static HMODULE g_gdi32;
static KmtProc g_kmt_procs[KMT_PROC_COUNT];
static LONG g_layers_registered;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void *reserved)
{
  if (reason == DLL_PROCESS_ATTACH) {
    g_module = instance;
    DisableThreadLibraryCalls(instance);
  }
  return TRUE;
}

static HMODULE kmt_gdi32(void)
{
  HMODULE mod = __atomic_load_n(&g_gdi32, __ATOMIC_ACQUIRE);
  if (mod)
    return mod;

  mod = GetModuleHandleW(L"gdi32.dll");
  if (!mod)
    mod = LoadLibraryW(L"gdi32.dll");
  if (mod)
    __atomic_store_n(&g_gdi32, mod, __ATOMIC_RELEASE);
  return mod;
}

static LONG kmt_call(UINT slot, const char *name, void *args)
{
  if (!args)
    return (LONG)STATUS_INVALID_PARAMETER;

  KmtProc fn = __atomic_load_n(&g_kmt_procs[slot], __ATOMIC_ACQUIRE);
  if (!fn) {
    HMODULE gdi = kmt_gdi32();
    if (!gdi)
      return (LONG)STATUS_UNSUCCESSFUL;
    fn = (KmtProc)(void *)GetProcAddress(gdi, name);
    if (!fn)
      return (LONG)STATUS_NOT_IMPLEMENTED;
    __atomic_store_n(&g_kmt_procs[slot], fn, __ATOMIC_RELEASE);
  }
  return fn(args);
}

DECLSPEC_EXPORT UINT64 WINAPI D3D10CoreGetVersion(void)
{
  return 0x000A000100041770ull;
}

DECLSPEC_EXPORT HRESULT WINAPI D3D10CoreRegisterLayers(void)
{
  if (__atomic_exchange_n(&g_layers_registered, 1, __ATOMIC_ACQ_REL))
    return S_OK;

  HMODULE dxgi = GetModuleHandleW(L"dxgi.dll");
  if (dxgi) {
    RegisterLayersProc reg = (RegisterLayersProc)(void *)GetProcAddress(
      dxgi,
      "DXGID3D10RegisterLayers"
    );
    if (reg)
      return reg(nullptr, 0);
  }
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI D3D10CoreGetSupportedVersions(
  void *adapter,
  UINT *count,
  void *versions
)
{
  if (!adapter || !count)
    return E_INVALIDARG;

  if (!versions) {
    *count = 1;
    return S_OK;
  }

  if (*count < 1) {
    *count = 1;
    return DXGI_ERROR_MORE_DATA;
  }

  *(UINT64 *)versions = D3D10CoreGetVersion();
  *count = 1;
  return S_OK;
}

static UINT map_d3d10_flags(UINT flags, BOOL is_10_1)
{
  UINT out = flags & (
    D3D10_CREATE_DEVICE_SINGLETHREADED |
    D3D10_CREATE_DEVICE_DEBUG |
    D3D10_CREATE_DEVICE_SWITCH_TO_REF |
    D3D10_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS |
    D3D10_CREATE_DEVICE_PREVENT_ALTERING_LAYER_SETTINGS_FROM_REGISTRY
  );

  if (is_10_1)
    out |= flags & D3D10_CREATE_DEVICE_BGRA_SUPPORT;
  if (flags & D3D10_CREATE_DEVICE_DEBUGGABLE)
    out |= D3D11_CREATE_DEVICE_DEBUGGABLE;

  return out | (is_10_1 ? D3D10_DEVICE_FLAG_D3D10_1 : D3D10_DEVICE_FLAG_D3D10);
}

HRESULT D3d10CoreCreateDeviceImpl(
  void *factory_in,
  void *adapter_in,
  UINT flags,
  UINT level,
  BOOL is_10_1,
  void **device_out
)
{
  if (!device_out)
    return E_INVALIDARG;
  *device_out = nullptr;

  if (!level)
    level = is_10_1 ? D3D_FEATURE_LEVEL_10_1 : D3D_FEATURE_LEVEL_10_0;

  if (
    level != D3D_FEATURE_LEVEL_10_0 &&
    level != D3D_FEATURE_LEVEL_10_1 &&
    (level & 0xF000u) != 0x9000u
  )
    return E_INVALIDARG;

  IDXGIAdapter *adapter = (IDXGIAdapter *)adapter_in;
  IDXGIAdapter *owned_adapter = nullptr;
  if (!adapter && factory_in) {
    IDXGIFactory *factory = (IDXGIFactory *)factory_in;
    HRESULT hr = factory->lpVtbl->EnumAdapters(factory, 0, &owned_adapter);
    if (FAILED(hr))
      return hr;
    adapter = owned_adapter;
  }

  HMODULE d3d11_mod = LoadLibraryW(L"d3d11.dll");
  D3D11CreateDeviceProc create = d3d11_mod
    ? (D3D11CreateDeviceProc)(void *)GetProcAddress(
        d3d11_mod,
        "D3D11CreateDevice"
      )
    : nullptr;

  if (!create) {
    if (owned_adapter)
      owned_adapter->lpVtbl->Release(owned_adapter);
    return E_FAIL;
  }

  D3D_FEATURE_LEVEL fl = (D3D_FEATURE_LEVEL)level;
  D3D_DRIVER_TYPE drv = adapter
    ? D3D_DRIVER_TYPE_UNKNOWN
    : D3D_DRIVER_TYPE_HARDWARE;
  ID3D11Device *d3d11 = nullptr;

  HRESULT hr = create(
    adapter,
    drv,
    nullptr,
    map_d3d10_flags(flags, is_10_1),
    &fl,
    1,
    D3D11_SDK_VERSION,
    &d3d11,
    nullptr,
    nullptr
  );

  if (owned_adapter)
    owned_adapter->lpVtbl->Release(owned_adapter);

  if (SUCCEEDED(hr) && d3d11) {
    REFIID iid = is_10_1 ? &IID_ID3D10Device1 : &IID_ID3D10Device;
    hr = d3d11->lpVtbl->QueryInterface(d3d11, iid, device_out);
    d3d11->lpVtbl->Release(d3d11);
  }

  if (
    SUCCEEDED(hr) &&
    *device_out &&
    !(flags & D3D10_CREATE_DEVICE_SINGLETHREADED)
  ) {
    IUnknown *unk = (IUnknown *)*device_out;
    ID3D10Multithread *mt = nullptr;
    if (SUCCEEDED(unk->lpVtbl->QueryInterface(
          unk,
          &IID_ID3D10Multithread,
          (void **)&mt
        ))) {
      mt->lpVtbl->SetMultithreadProtected(mt, TRUE);
      mt->lpVtbl->Release(mt);
    }
  }

  if (is_10_1 && hr == DXGI_ERROR_UNSUPPORTED)
    return E_NOINTERFACE;
  return hr;
}

static HRESULT open_adapter(const char *name, void *args)
{
  HMODULE d3d11 = GetModuleHandleW(L"d3d11.dll");
  OpenAdapterProc open = d3d11
    ? (OpenAdapterProc)(void *)GetProcAddress(d3d11, name)
    : nullptr;
  return open ? open(args) : E_NOTIMPL;
}

DECLSPEC_EXPORT HRESULT APIENTRY OpenAdapter10(void *args)
{
  return open_adapter("OpenAdapter10", args);
}

DECLSPEC_EXPORT HRESULT APIENTRY OpenAdapter10_2(void *args)
{
  return open_adapter("OpenAdapter10_2", args);
}

DECLSPEC_EXPORT LONG APIENTRY D3DKMTCloseAdapter(void *args)
{
  if (!args)
    return (LONG)STATUS_INVALID_PARAMETER;
  if (*(const UINT *)args == 0xF0Fu)
    return 0;
  return kmt_call(KMT_CLOSE_ADAPTER, "D3DKMTCloseAdapter", args);
}

#define KMT_FORWARD(slot, name)                                                \
  DECLSPEC_EXPORT LONG APIENTRY name(void *args)                               \
  {                                                                            \
    return kmt_call(slot, #name, args);                                        \
  }

KMT_FORWARD(KMT_CREATE_ALLOCATION, D3DKMTCreateAllocation)
KMT_FORWARD(KMT_CREATE_CONTEXT, D3DKMTCreateContext)
KMT_FORWARD(KMT_CREATE_DEVICE, D3DKMTCreateDevice)
KMT_FORWARD(KMT_CREATE_SYNC_OBJECT, D3DKMTCreateSynchronizationObject)
KMT_FORWARD(KMT_DESTROY_ALLOCATION, D3DKMTDestroyAllocation)
KMT_FORWARD(KMT_DESTROY_CONTEXT, D3DKMTDestroyContext)
KMT_FORWARD(KMT_DESTROY_DEVICE, D3DKMTDestroyDevice)
KMT_FORWARD(KMT_DESTROY_SYNC_OBJECT, D3DKMTDestroySynchronizationObject)
KMT_FORWARD(KMT_ESCAPE, D3DKMTEscape)
KMT_FORWARD(KMT_GET_CONTEXT_SCHED_PRIO, D3DKMTGetContextSchedulingPriority)
KMT_FORWARD(KMT_GET_DISPLAY_MODE_LIST, D3DKMTGetDisplayModeList)
KMT_FORWARD(KMT_GET_MULTISAMPLE_LIST, D3DKMTGetMultisampleMethodList)
KMT_FORWARD(KMT_GET_RUNTIME_DATA, D3DKMTGetRuntimeData)
KMT_FORWARD(KMT_GET_SHARED_PRIMARY, D3DKMTGetSharedPrimaryHandle)
KMT_FORWARD(KMT_LOCK, D3DKMTLock)
KMT_FORWARD(KMT_OPEN_RESOURCE, D3DKMTOpenResource)
KMT_FORWARD(KMT_PRESENT, D3DKMTPresent)
KMT_FORWARD(KMT_QUERY_ALLOC_RESIDENCY, D3DKMTQueryAllocationResidency)
KMT_FORWARD(KMT_QUERY_RESOURCE_INFO, D3DKMTQueryResourceInfo)
KMT_FORWARD(KMT_RENDER, D3DKMTRender)
KMT_FORWARD(KMT_SET_ALLOC_PRIO, D3DKMTSetAllocationPriority)
KMT_FORWARD(KMT_SET_CONTEXT_SCHED_PRIO, D3DKMTSetContextSchedulingPriority)
KMT_FORWARD(KMT_SET_DISPLAY_MODE, D3DKMTSetDisplayMode)
KMT_FORWARD(KMT_SET_DISPLAY_PRIV_FMT, D3DKMTSetDisplayPrivateDriverFormat)
KMT_FORWARD(KMT_SET_GAMMA_RAMP, D3DKMTSetGammaRamp)
KMT_FORWARD(KMT_SET_VIDPN_OWNER, D3DKMTSetVidPnSourceOwner)
KMT_FORWARD(KMT_SIGNAL_SYNC_OBJECT, D3DKMTSignalSynchronizationObject)
KMT_FORWARD(KMT_UNLOCK, D3DKMTUnlock)
KMT_FORWARD(KMT_WAIT_SYNC_OBJECT, D3DKMTWaitForSynchronizationObject)
KMT_FORWARD(KMT_WAIT_VBLANK, D3DKMTWaitForVerticalBlankEvent)

typedef struct KmtQueryAdapterInfo {
  UINT adapter;
  UINT type;
  void *data;
  UINT size;
} KmtQueryAdapterInfo;

DECLSPEC_EXPORT LONG APIENTRY D3DKMTQueryAdapterInfo(KmtQueryAdapterInfo *info)
{
  if (!info)
    return (LONG)STATUS_INVALID_PARAMETER;

  if (info->adapter != 0xF0Fu)
    return kmt_call(KMT_QUERY_ADAPTER_INFO, "D3DKMTQueryAdapterInfo", info);

  if (info->type == 1) {
    if (!info->data || info->size < sizeof(UINT) + sizeof(WCHAR) * MAX_PATH)
      return (LONG)STATUS_INVALID_PARAMETER;
    UINT *name = info->data;
    if (name[0] != 1)
      return (LONG)STATUS_NOT_IMPLEMENTED;
    if (!GetModuleFileNameW(g_module, (WCHAR *)(name + 1), MAX_PATH))
      return (LONG)STATUS_UNSUCCESSFUL;
  }
  else if (info->type == 11) {
    if (!info->data || info->size < sizeof(UINT))
      return (LONG)STATUS_INVALID_PARAMETER;
    *(UINT *)info->data = 0;
  }
  return 0;
}

typedef struct KmtDeviceState {
  UINT device;
  UINT type;
  UINT64 state[5];
} KmtDeviceState;

DECLSPEC_EXPORT LONG APIENTRY D3DKMTGetDeviceState(KmtDeviceState *state)
{
  if (!state)
    return (LONG)STATUS_INVALID_PARAMETER;

  LONG status = kmt_call(KMT_GET_DEVICE_STATE, "D3DKMTGetDeviceState", state);
  if (status == 0)
    return 0;

  if (state->type == 1)
    *(UINT *)state->state = 1;
  else if (state->type == 2)
    memset(state->state, 0, sizeof(state->state));
  else
    return (LONG)STATUS_UNSUCCESSFUL;
  return 0;
}

typedef struct KmtOpenAdapterFromHdc {
  HDC dc;
  UINT adapter;
  LUID luid;
  UINT source;
} KmtOpenAdapterFromHdc;

DECLSPEC_EXPORT LONG APIENTRY D3DKMTOpenAdapterFromHdc(
  KmtOpenAdapterFromHdc *open
)
{
  if (!open)
    return (LONG)STATUS_INVALID_PARAMETER;

  LONG status =
    kmt_call(KMT_OPEN_ADAPTER_FROM_HDC, "D3DKMTOpenAdapterFromHdc", open);
  if (status == 0)
    return 0;

  static LONG next;
  open->adapter = 0xF0Fu;
  open->luid.LowPart = (DWORD)InterlockedIncrement(&next) + 0x10000u;
  open->luid.HighPart = 0;
  open->source = 0;
  return 0;
}
