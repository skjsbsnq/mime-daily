#include "d3d9_private.h"

int _fltused = 0x9875;

static DWORD g_perf_tls = TLS_OUT_OF_INDEXES;
static DWORD g_perf_options;
static DWORD g_perf_status;
static LONG g_perf_repeat_frame;
static LONG g_perf_depth;
static LONG g_perf_marker_seq;
static LONG g_perf_region_seq;
static D3DCOLOR g_perf_last_color;

static LONG g_debug_level = -1;
static LONG g_debug_mute;
static LONG g_maximized_shim;
static DWORD g_psgp_last_error;
static DWORD g_psgp_last_value;

static SRWLOCK g_device_lock = SRWLOCK_INIT;
static D9Device *g_devices[64];

void D9DeviceTrack(D9Device *device)
{
  if (!device)
    return;

  AcquireSRWLockExclusive(&g_device_lock);
  for (UINT i = 0; i < RTL_NUMBER_OF(g_devices); i++) {
    if (!g_devices[i]) {
      g_devices[i] = device;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_device_lock);
}

void D9DeviceUntrack(D9Device *device)
{
  if (!device)
    return;

  AcquireSRWLockExclusive(&g_device_lock);
  for (UINT i = 0; i < RTL_NUMBER_OF(g_devices); i++) {
    if (g_devices[i] == device) {
      g_devices[i] = nullptr;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_device_lock);
}

static D9Device *find_tracked_device(void *ptr)
{
  if (!ptr)
    return nullptr;

  D9Device *found = nullptr;
  AcquireSRWLockShared(&g_device_lock);
  for (UINT i = 0; i < RTL_NUMBER_OF(g_devices); i++) {
    D9Device *d = g_devices[i];
    if (d && (ptr == d || ptr == &d->iface)) {
      found = d;
      break;
    }
  }
  ReleaseSRWLockShared(&g_device_lock);
  return found;
}

BOOL D9MaximizedWindowedModeShim(void)
{
  return __atomic_load_n(&g_maximized_shim, __ATOMIC_ACQUIRE) == 1;
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved)
{
  if (reason == DLL_PROCESS_ATTACH) {
    g_perf_tls = TlsAlloc();
  }
  else if (reason == DLL_PROCESS_DETACH) {
    if (g_perf_tls != TLS_OUT_OF_INDEXES) {
      TlsFree(g_perf_tls);
      g_perf_tls = TLS_OUT_OF_INDEXES;
    }
  }
  return TRUE;
}

void D9Log(const char *format, ...)
{
  if (__atomic_load_n(&g_debug_mute, __ATOMIC_RELAXED))
    return;

  char text[512];
  va_list ap;
  va_start(ap, format);
  int n = _vsnprintf(text, sizeof(text) - 2, format, ap);
  va_end(ap);
  if (n < 0 || n > (int)sizeof(text) - 2)
    n = sizeof(text) - 2;
  text[n++] = '\n';
  text[n] = 0;
  OutputDebugStringA(text);
}

HRESULT D9CreateDirect3D(UINT sdk, BOOL ex, IDirect3D9Ex **out);

__declspec(dllexport) IDirect3D9 *WINAPI Direct3DCreate9(UINT sdk)
{
  IDirect3D9Ex *d3d;
  return SUCCEEDED(D9CreateDirect3D(sdk, FALSE, &d3d))
    ? (IDirect3D9 *)d3d
    : nullptr;
}

__declspec(dllexport) HRESULT WINAPI Direct3DCreate9Ex(
  UINT sdk,
  IDirect3D9Ex **out
)
{
  if (!out)
    return D3DERR_INVALIDCALL;
  *out = nullptr;
  return D9CreateDirect3D(sdk, TRUE, out);
}

__declspec(dllexport) IDirect3D9 *WINAPI Direct3DCreate9On12(
  UINT sdk,
  void *args,
  UINT count
)
{
  return Direct3DCreate9(sdk);
}

__declspec(dllexport) HRESULT WINAPI Direct3DCreate9On12Ex(
  UINT sdk,
  void *args,
  UINT count,
  IDirect3D9Ex **out
)
{
  return Direct3DCreate9Ex(sdk, out);
}

static const GUID IID_IDirect3DShaderValidator9 = {
  0x814D5A8F,
  0x5A68,
  0x47F4,
  {0xBC, 0xC6, 0xD4, 0xD9, 0x10, 0xB2, 0xA9, 0xE5},
};

typedef HRESULT (WINAPI *D9ShaderValidatorCallback)(
  const char *file,
  UINT line,
  DWORD code,
  DWORD flags,
  const char *message,
  void *user_data
);

typedef struct IDirect3DShaderValidator9 IDirect3DShaderValidator9;

typedef struct IDirect3DShaderValidator9Vtbl {
  HRESULT (STDMETHODCALLTYPE *QueryInterface)(
    IDirect3DShaderValidator9 *This,
    REFIID riid,
    void **out
  );
  ULONG (STDMETHODCALLTYPE *AddRef)(IDirect3DShaderValidator9 *This);
  ULONG (STDMETHODCALLTYPE *Release)(IDirect3DShaderValidator9 *This);
  HRESULT (STDMETHODCALLTYPE *Begin)(
    IDirect3DShaderValidator9 *This,
    D9ShaderValidatorCallback callback,
    void *user_data,
    DWORD flags
  );
  HRESULT (STDMETHODCALLTYPE *Instruction)(
    IDirect3DShaderValidator9 *This,
    const char *file,
    UINT line,
    const DWORD *inst,
    DWORD size
  );
  HRESULT (STDMETHODCALLTYPE *End)(IDirect3DShaderValidator9 *This);
} IDirect3DShaderValidator9Vtbl;

struct IDirect3DShaderValidator9 {
  const IDirect3DShaderValidator9Vtbl *lpVtbl;
};

/* state numbers match Windows d3d9.dll shader validator state machine. */
enum {
  VALIDATOR_EXPECT_VERSION = 0,
  VALIDATOR_INSTRUCTIONS = 1,
  VALIDATOR_ENDED = 2,
  VALIDATOR_IDLE = 3,
  VALIDATOR_ERROR = 4,
};

typedef struct D9ShaderValidator {
  IDirect3DShaderValidator9 iface;
  LONG ref;
  DWORD state;
  D9ShaderValidatorCallback callback;
  void *user_data;
  DWORD flags;
  BOOL pixel;
  UINT major;
  UINT minor;
  UINT inst_count;
} D9ShaderValidator;

static D9ShaderValidator *validator_impl(IDirect3DShaderValidator9 *iface)
{
  return CONTAINING_RECORD(iface, D9ShaderValidator, iface);
}

static void validator_report(
  D9ShaderValidator *v,
  const char *file,
  UINT line,
  DWORD code,
  const char *message
)
{
  if (v->callback)
    v->callback(file, line, code, 0, message, v->user_data);
}

static BOOL valid_shader_version(BOOL pixel, UINT major, UINT minor)
{
  if (pixel) {
    if (major == 1 && minor <= 4)
      return TRUE;
    if (major == 2 && minor <= 1)
      return TRUE;
    if (major == 3 && minor == 0)
      return TRUE;
    return FALSE;
  }

  if (major == 1 && minor == 1)
    return TRUE;
  if (major == 2 && minor <= 1)
    return TRUE;
  if (major == 3 && minor == 0)
    return TRUE;
  return FALSE;
}

static BOOL valid_shader_opcode(DWORD op)
{
  if (op <= D9_OP_DEFI)
    return TRUE;
  if (op >= D9_OP_TEXCOORD && op <= D9_OP_BREAKP && op != 75)
    return TRUE;
  return op == D9_OP_PHASE;
}

static HRESULT STDMETHODCALLTYPE validator_query(
  IDirect3DShaderValidator9 *iface,
  REFIID riid,
  void **out
)
{
  if (!out)
    return E_POINTER;
  *out = nullptr;

  if (
    riid &&
    (IsEqualGUID(riid, &IID_IUnknown) ||
     IsEqualGUID(riid, &IID_IDirect3DShaderValidator9))
  ) {
    *out = iface;
    InterlockedIncrement(&validator_impl(iface)->ref);
    return S_OK;
  }
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE validator_add_ref(
  IDirect3DShaderValidator9 *iface
)
{
  return (ULONG)InterlockedIncrement(&validator_impl(iface)->ref);
}

static ULONG STDMETHODCALLTYPE validator_release(
  IDirect3DShaderValidator9 *iface
)
{
  D9ShaderValidator *v = validator_impl(iface);
  LONG refs = InterlockedDecrement(&v->ref);
  if (!refs)
    HeapFree(GetProcessHeap(), 0, v);
  return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE validator_begin(
  IDirect3DShaderValidator9 *iface,
  D9ShaderValidatorCallback callback,
  void *user_data,
  DWORD flags
)
{
  D9ShaderValidator *v = validator_impl(iface);
  if (v->state != VALIDATOR_IDLE) {
    validator_report(v, nullptr, 0, 0xEB, "Begin called in invalid state");
    return E_FAIL;
  }

  v->callback = callback;
  v->user_data = user_data;
  v->flags = flags;
  v->pixel = FALSE;
  v->major = 0;
  v->minor = 0;
  v->inst_count = 0;
  v->state = VALIDATOR_EXPECT_VERSION;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE validator_instruction(
  IDirect3DShaderValidator9 *iface,
  const char *file,
  UINT line,
  const DWORD *inst,
  DWORD size
)
{
  D9ShaderValidator *v = validator_impl(iface);

  if (v->state == VALIDATOR_ERROR)
    return E_FAIL;

  if (v->state == VALIDATOR_IDLE) {
    validator_report(v, file, line, 0xEC, "Instruction called before Begin");
    v->state = VALIDATOR_ERROR;
    return E_FAIL;
  }

  if (v->state == VALIDATOR_ENDED) {
    validator_report(v, file, line, 0xED, "Instruction called after END token");
    v->state = VALIDATOR_ERROR;
    return E_FAIL;
  }

  if (!inst || !size) {
    validator_report(
      v,
      file,
      line,
      0xEE,
      "Invalid instruction pointer or size"
    );
    v->state = VALIDATOR_ERROR;
    return E_FAIL;
  }

  if (v->state == VALIDATOR_EXPECT_VERSION) {
    DWORD ver = inst[0];
    DWORD type = ver >> 16;
    UINT major = (ver >> 8) & 0xFFu;
    UINT minor = ver & 0xFFu;
    BOOL pixel = type == 0xFFFFu;

    if (
      size != 1 ||
      (type != 0xFFFEu && type != 0xFFFFu) ||
      !valid_shader_version(pixel, major, minor)
    ) {
      validator_report(v, file, line, 0xEF, "Invalid shader version token");
      v->state = VALIDATOR_ERROR;
      return E_FAIL;
    }

    v->pixel = pixel;
    v->major = major;
    v->minor = minor;
    v->state = VALIDATOR_INSTRUCTIONS;
    return S_OK;
  }

  DWORD tok = inst[0];
  DWORD op = tok & 0xFFFFu;

  if (tok == D9_OP_END) {
    if (size != 1) {
      validator_report(v, file, line, 0xF0, "Invalid END token length");
      v->state = VALIDATOR_ERROR;
      return E_FAIL;
    }
    v->state = VALIDATOR_ENDED;
    return S_OK;
  }

  if (op == D9_OP_COMMENT) {
    DWORD comment_len = (tok >> 16) & 0x7FFFu;
    if (size != 1 + comment_len) {
      validator_report(v, file, line, 0xF1, "Invalid COMMENT token length");
      v->state = VALIDATOR_ERROR;
      return E_FAIL;
    }
    return S_OK;
  }

  if (!valid_shader_opcode(op)) {
    validator_report(v, file, line, 0xF4, "Unknown shader opcode");
    v->state = VALIDATOR_ERROR;
    return E_FAIL;
  }

  if (v->major >= 2) {
    DWORD enc_len = (tok >> 24) & 0xFu;
    if (enc_len && size != 1 + enc_len) {
      validator_report(v, file, line, 0xF5, "Instruction length mismatch");
      v->state = VALIDATOR_ERROR;
      return E_FAIL;
    }
  }

  if (op == D9_OP_DEF || op == D9_OP_DEFI) {
    if (size != 6 || !(inst[1] & 0x80000000u)) {
      validator_report(v, file, line, 0xF6, "Invalid DEF/DEFI instruction");
      v->state = VALIDATOR_ERROR;
      return E_FAIL;
    }
  }
  else if (op == D9_OP_DEFB) {
    if (size != 3 || !(inst[1] & 0x80000000u)) {
      validator_report(v, file, line, 0xF6, "Invalid DEFB instruction");
      v->state = VALIDATOR_ERROR;
      return E_FAIL;
    }
  }
  else {
    for (DWORD i = 1; i < size; i++) {
      if (!(inst[i] & 0x80000000u)) {
        validator_report(v, file, line, 0xF7, "Invalid parameter token");
        v->state = VALIDATOR_ERROR;
        return E_FAIL;
      }
    }
  }

  v->inst_count++;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE validator_end(IDirect3DShaderValidator9 *iface)
{
  D9ShaderValidator *v = validator_impl(iface);
  if (v->state == VALIDATOR_ERROR)
    return E_FAIL;

  if (v->state == VALIDATOR_IDLE) {
    validator_report(v, nullptr, 0, 0xF2, "End called before Begin");
    v->state = VALIDATOR_ERROR;
    return E_FAIL;
  }

  if (v->state != VALIDATOR_ENDED) {
    validator_report(v, nullptr, 0, 0xF3, "End called without END token");
    v->state = VALIDATOR_ERROR;
    return E_FAIL;
  }

  v->state = VALIDATOR_IDLE;
  return S_OK;
}

static const IDirect3DShaderValidator9Vtbl g_validator_vtbl = {
  validator_query,
  validator_add_ref,
  validator_release,
  validator_begin,
  validator_instruction,
  validator_end,
};

__declspec(dllexport) void *WINAPI Direct3DShaderValidatorCreate9(void)
{
  D9ShaderValidator *v =
    HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*v));
  if (!v)
    return nullptr;

  v->iface.lpVtbl = &g_validator_vtbl;
  v->ref = 1;
  v->state = VALIDATOR_IDLE;
  return &v->iface;
}

__declspec(dllexport) void WINAPI PSGPError(
  void *device,
  DWORD error,
  DWORD value
)
{
  __atomic_store_n(&g_psgp_last_error, error, __ATOMIC_RELAXED);
  __atomic_store_n(&g_psgp_last_value, value, __ATOMIC_RELAXED);
  if (error)
    D9Log("d3d9: PSGP error %lu (value %lu, device %p)", error, value, device);
}

static UINT wrap_texel(float coord, UINT dim)
{
  if (dim <= 1)
    return 0;
  float scaled = coord * (float)dim;
  int idx = (int)scaled;
  if (scaled < 0.0f && (float)idx > scaled)
    idx--;
  int m = idx % (int)dim;
  if (m < 0)
    m += (int)dim;
  return (UINT)m;
}

static BOOL sample_surface_texel(
  const D9Surface *s,
  float u,
  float v,
  float out[4]
)
{
  if (
    !s ||
    !s->memory ||
    !s->memory->bytes ||
    !s->memory_valid ||
    !s->width ||
    !s->height
  )
    return FALSE;

  UINT x = wrap_texel(u, s->width);
  UINT y = wrap_texel(v, s->height);
  const BYTE *row = s->memory->bytes + (SIZE_T)y * s->memory->pitch;

  switch (s->base.d3d_format) {
    case D3DFMT_A8R8G8B8: {
      const BYTE *p = row + (SIZE_T)x * 4;
      out[0] = (float)p[2] * (1.0f / 255.0f);
      out[1] = (float)p[1] * (1.0f / 255.0f);
      out[2] = (float)p[0] * (1.0f / 255.0f);
      out[3] = (float)p[3] * (1.0f / 255.0f);
      return TRUE;
    }
    case D3DFMT_X8R8G8B8: {
      const BYTE *p = row + (SIZE_T)x * 4;
      out[0] = (float)p[2] * (1.0f / 255.0f);
      out[1] = (float)p[1] * (1.0f / 255.0f);
      out[2] = (float)p[0] * (1.0f / 255.0f);
      out[3] = 1.0f;
      return TRUE;
    }
    case D3DFMT_A8B8G8R8: {
      const BYTE *p = row + (SIZE_T)x * 4;
      out[0] = (float)p[0] * (1.0f / 255.0f);
      out[1] = (float)p[1] * (1.0f / 255.0f);
      out[2] = (float)p[2] * (1.0f / 255.0f);
      out[3] = (float)p[3] * (1.0f / 255.0f);
      return TRUE;
    }
    case D3DFMT_X8B8G8R8: {
      const BYTE *p = row + (SIZE_T)x * 4;
      out[0] = (float)p[0] * (1.0f / 255.0f);
      out[1] = (float)p[1] * (1.0f / 255.0f);
      out[2] = (float)p[2] * (1.0f / 255.0f);
      out[3] = 1.0f;
      return TRUE;
    }
    case D3DFMT_A32B32G32R32F: {
      const float *p = (const float *)(row + (SIZE_T)x * 16);
      out[0] = p[0];
      out[1] = p[1];
      out[2] = p[2];
      out[3] = p[3];
      return TRUE;
    }
    case D3DFMT_G32R32F: {
      const float *p = (const float *)(row + (SIZE_T)x * 8);
      out[0] = p[0];
      out[1] = p[1];
      out[2] = 0.0f;
      out[3] = 1.0f;
      return TRUE;
    }
    case D3DFMT_R32F: {
      const float *p = (const float *)(row + (SIZE_T)x * 4);
      out[0] = p[0];
      out[1] = 0.0f;
      out[2] = 0.0f;
      out[3] = 1.0f;
      return TRUE;
    }
    case D3DFMT_L8: {
      float v8 = (float)row[x] * (1.0f / 255.0f);
      out[0] = v8;
      out[1] = v8;
      out[2] = v8;
      out[3] = 1.0f;
      return TRUE;
    }
    case D3DFMT_A8: {
      out[0] = 0.0f;
      out[1] = 0.0f;
      out[2] = 0.0f;
      out[3] = (float)row[x] * (1.0f / 255.0f);
      return TRUE;
    }
    default:
      return FALSE;
  }
}

__declspec(dllexport) void WINAPI PSGPSampleTexture(
  void *device,
  DWORD stage,
  float coords[4],
  DWORD count,
  float out[4]
)
{
  if (!count || !coords || !out)
    return;

  D9Device *d = find_tracked_device(device);
  D9Surface *surf = nullptr;

  if (d) {
    D9Lock(d);
    D9Texture *tex = nullptr;
    if (stage < 4)
      tex = d->textures[17 + stage];
    if (!tex && stage < 16)
      tex = d->textures[stage];
    if (tex && tex->surfaces && tex->levels)
      surf = tex->surfaces[0];
    for (DWORD i = 0; i < count; i++) {
      const float *c = coords + (SIZE_T)i * 4;
      float *o = out + (SIZE_T)i * 4;
      if (!sample_surface_texel(surf, c[0], c[1], o)) {
        o[0] = 0.0f;
        o[1] = 0.0f;
        o[2] = 0.0f;
        o[3] = 1.0f;
      }
    }
    D9Unlock(d);
    return;
  }

  for (DWORD i = 0; i < count; i++) {
    float *o = out + (SIZE_T)i * 4;
    o[0] = 0.0f;
    o[1] = 0.0f;
    o[2] = 0.0f;
    o[3] = 1.0f;
  }
}

__declspec(dllexport) int WINAPI DebugSetLevel(void)
{
  LONG level = __atomic_load_n(&g_debug_level, __ATOMIC_ACQUIRE);
  if (level < 0) {
    level = IsDebuggerPresent() ? 1 : 0;
    __atomic_store_n(&g_debug_level, level, __ATOMIC_RELEASE);
  }
  return (int)level;
}

__declspec(dllexport) void WINAPI DebugSetMute(void)
{
  __atomic_fetch_xor(&g_debug_mute, 1, __ATOMIC_RELAXED);
}

__declspec(dllexport) int WINAPI Direct3D9EnableMaximizedWindowedModeShim(
  UINT enable
)
{
  LONG target = enable ? 1 : 2;
  __atomic_store_n(&g_maximized_shim, target, __ATOMIC_RELEASE);
  return 0;
}

__declspec(dllexport) int WINAPI D3DPERF_BeginEvent(
  D3DCOLOR color,
  LPCWSTR name
)
{
  (void)name;
  if (__atomic_load_n(&g_perf_options, __ATOMIC_RELAXED) & 1u)
    return -1;

  __atomic_store_n(&g_perf_last_color, color, __ATOMIC_RELAXED);

  DWORD slot = g_perf_tls;
  if (slot != TLS_OUT_OF_INDEXES) {
    INT_PTR depth = (INT_PTR)TlsGetValue(slot);
    if (depth < 0)
      depth = 0;
    TlsSetValue(slot, (void *)(depth + 1));
    return (int)depth;
  }

  LONG prev = __atomic_fetch_add(&g_perf_depth, 1, __ATOMIC_RELAXED);
  return (int)(prev < 0 ? 0 : prev);
}

__declspec(dllexport) int WINAPI D3DPERF_EndEvent(void)
{
  if (__atomic_load_n(&g_perf_options, __ATOMIC_RELAXED) & 1u)
    return -1;

  DWORD slot = g_perf_tls;
  if (slot != TLS_OUT_OF_INDEXES) {
    INT_PTR depth = (INT_PTR)TlsGetValue(slot);
    if (depth <= 0)
      return -1;
    depth--;
    TlsSetValue(slot, (void *)depth);
    return (int)depth;
  }

  LONG cur = __atomic_load_n(&g_perf_depth, __ATOMIC_RELAXED);
  while (cur > 0) {
    if (__atomic_compare_exchange_n(
          &g_perf_depth,
          &cur,
          cur - 1,
          TRUE,
          __ATOMIC_RELAXED,
          __ATOMIC_RELAXED
        ))
      return (int)(cur - 1);
  }
  return -1;
}

__declspec(dllexport) void WINAPI D3DPERF_SetMarker(
  D3DCOLOR color,
  LPCWSTR name
)
{
  (void)name;
  if (__atomic_load_n(&g_perf_options, __ATOMIC_RELAXED) & 1u)
    return;

  __atomic_store_n(&g_perf_last_color, color, __ATOMIC_RELAXED);
  __atomic_fetch_add(&g_perf_marker_seq, 1, __ATOMIC_RELAXED);
}

__declspec(dllexport) void WINAPI D3DPERF_SetRegion(
  D3DCOLOR color,
  LPCWSTR name
)
{
  (void)name;
  if (__atomic_load_n(&g_perf_options, __ATOMIC_RELAXED) & 1u)
    return;

  __atomic_store_n(&g_perf_last_color, color, __ATOMIC_RELAXED);
  __atomic_fetch_add(&g_perf_region_seq, 1, __ATOMIC_RELAXED);
}

__declspec(dllexport) BOOL WINAPI D3DPERF_QueryRepeatFrame(void)
{
  return __atomic_exchange_n(&g_perf_repeat_frame, 0, __ATOMIC_ACQ_REL) != 0;
}

__declspec(dllexport) void WINAPI D3DPERF_SetOptions(DWORD options)
{
  __atomic_store_n(&g_perf_options, options, __ATOMIC_RELAXED);
  if (options & 1u)
    __atomic_store_n(&g_perf_status, 0, __ATOMIC_RELAXED);
}

__declspec(dllexport) DWORD WINAPI D3DPERF_GetStatus(void)
{
  if (__atomic_load_n(&g_perf_options, __ATOMIC_RELAXED) & 1u)
    return 0;
  return __atomic_load_n(&g_perf_status, __ATOMIC_RELAXED);
}
