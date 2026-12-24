/* mfplat.dll, the media foundation platform: startup, time, frame rate conversions and transform enumeration. */
#include "mfplat_private.h"
#include <mime/ntapi.h>
#include <mime/win32/d3d11.h>

/* floating point code references it and there is no crt to define it. */
int _fltused = 0x9875;

static LONG g_startups;
static LARGE_INTEGER g_time_base;
static LARGE_INTEGER g_time_frequency;

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        QueryPerformanceFrequency(&g_time_frequency);
        QueryPerformanceCounter(&g_time_base);
    }
    return TRUE;
}

void *MfAlloc(SIZE_T size)
{
    return HeapAlloc(GetProcessHeap(), 0, size ? size : 1);
}

void *MfAllocZero(SIZE_T size)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size ? size : 1);
}

void MfFree(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

void *WINAPI MFHeapAlloc(SIZE_T size, ULONG flags, char *file, int line, int type)
{
    return HeapAlloc(GetProcessHeap(), flags, size);
}

void WINAPI MFHeapFree(void *p)
{
    MfFree(p);
}

/* any version up to 2.x starts. MFSTARTUP_LITE only leaves out sockets. */
HRESULT WINAPI MFStartup(ULONG version, DWORD flags)
{
    if ((version & 0xFFFF0000) > 0x00020000)
        return MF_E_BAD_STARTUP_VERSION;
    InterlockedIncrement(&g_startups);
    return S_OK;
}

HRESULT WINAPI MFShutdown(void)
{
    LONG count = g_startups;
    while (count > 0) {
        LONG seen = InterlockedCompareExchange(&g_startups, count - 1, count);
        if (seen == count) {
            if (count == 1)
                MfWorkQueuesShutdown();
            break;
        }
        count = seen;
    }
    return S_OK;
}

BOOL MfStarted(void)
{
    return g_startups > 0;
}

HRESULT WINAPI MFLockPlatform(void)
{
    InterlockedIncrement(&g_startups);
    return S_OK;
}

HRESULT WINAPI MFUnlockPlatform(void)
{
    return MFShutdown();
}

/* (a * b + d) / c with a 128-bit product. */
LONGLONG WINAPI MFllMulDiv(LONGLONG a, LONGLONG b, LONGLONG c, LONGLONG d)
{
    if (!c)
        return (a < 0) != (b < 0) ? (LONGLONG)0x8000000000000000ULL : 0x7FFFFFFFFFFFFFFFLL;
    BOOL negative = (a < 0) != (b < 0);
    ULONGLONG ua = a < 0 ? 0 - (ULONGLONG)a : (ULONGLONG)a;
    ULONGLONG ub = b < 0 ? 0 - (ULONGLONG)b : (ULONGLONG)b;
    ULONGLONG a_lo = (DWORD)ua, a_hi = ua >> 32, b_lo = (DWORD)ub, b_hi = ub >> 32;
    ULONGLONG lo_lo = a_lo * b_lo, hi_lo = a_hi * b_lo, lo_hi = a_lo * b_hi, hi_hi = a_hi * b_hi;
    ULONGLONG middle = (lo_lo >> 32) + (DWORD)hi_lo + (DWORD)lo_hi;
    ULONGLONG low = (middle << 32) | (DWORD)lo_lo;
    ULONGLONG high = hi_hi + (hi_lo >> 32) + (lo_hi >> 32) + (middle >> 32);
    /* add d, keeping the result as a magnitude and a sign. */
    if (d) {
        BOOL d_negative = d < 0;
        ULONGLONG ud = d < 0 ? 0 - (ULONGLONG)d : (ULONGLONG)d;
        if (d_negative == negative) {
            ULONGLONG sum = low + ud;
            high += sum < low;
            low = sum;
        } else if (high || low >= ud) {
            high -= low < ud;
            low -= ud;
        } else {
            low = ud - low;
            negative = d_negative;
        }
    }
    BOOL c_negative = c < 0;
    ULONGLONG uc = c < 0 ? 0 - (ULONGLONG)c : (ULONGLONG)c;
    if (high >= uc)
        return negative != c_negative ? (LONGLONG)0x8000000000000000ULL : 0x7FFFFFFFFFFFFFFFLL;
    ULONGLONG quotient = 0, remainder = high;
    for (int bit = 63; bit >= 0; bit--) {
        BOOL carry = remainder >> 63;
        remainder = (remainder << 1) | ((low >> bit) & 1);
        quotient <<= 1;
        if (carry || remainder >= uc) {
            remainder -= uc;
            quotient |= 1;
        }
    }
    return negative != c_negative ? (LONGLONG)(0 - quotient) : (LONGLONG)quotient;
}

/* 100 ns units since the dll loaded. */
MFTIME WINAPI MFGetSystemTime(void)
{
    LARGE_INTEGER now;
    if (!QueryPerformanceCounter(&now) || !g_time_frequency.QuadPart)
        return 0;
    return MFllMulDiv(now.QuadPart - g_time_base.QuadPart, 10000000, g_time_frequency.QuadPart, 0);
}

/* windows rounds the frame times of these rates its own way. */
static const struct {
    UINT64 time;
    UINT32 numerator, denominator;
    double rate;
} COMMON_RATES[] = {
    {166833, 60000, 1001, 59.94}, {333667, 30000, 1001, 29.97}, {417188, 24000, 1001, 23.976},
    {166667, 60, 1, 60.0},        {333333, 30, 1, 30.0},        {200000, 50, 1, 50.0},
    {400000, 25, 1, 25.0},        {416667, 24, 1, 24.0},        {666667, 15, 1, 15.0},
};

HRESULT WINAPI MFFrameRateToAverageTimePerFrame(UINT32 numerator, UINT32 denominator, UINT64 *time)
{
    UINT64 result = 0;
    if (numerator && denominator) {
        double rate = (double)numerator / (double)denominator;
        for (UINT32 i = 0; i < RTL_NUMBER_OF(COMMON_RATES); i++) {
            if (rate >= COMMON_RATES[i].rate - 0.01 && rate <= COMMON_RATES[i].rate + 0.01) {
                result = COMMON_RATES[i].time;
                goto done;
            }
        }
        result = (UINT64)(LONGLONG)(10000000.0 / rate + 0.5);
    }
done:
    *time = result;
    return S_OK;
}

HRESULT WINAPI MFAverageTimePerFrameToFrameRate(UINT64 time, UINT32 *numerator, UINT32 *denominator)
{
    if (!time) {
        *numerator = *denominator = 0;
        return S_OK;
    }
    for (UINT32 i = 0; i < RTL_NUMBER_OF(COMMON_RATES); i++) {
        if (time + 30 >= COMMON_RATES[i].time && time <= COMMON_RATES[i].time + 30) {
            *numerator = COMMON_RATES[i].numerator;
            *denominator = COMMON_RATES[i].denominator;
            return S_OK;
        }
    }
    if (time >= 100000000) {
        *numerator = 1;
        *denominator = 10;
        return S_OK;
    }
    UINT32 a = 10000000, b = (UINT32)time;
    while (b) {
        UINT32 r = a % b;
        a = b;
        b = r;
    }
    *numerator = 10000000 / a;
    *denominator = (UINT32)time / a;
    return S_OK;
}

HRESULT WINAPI MFTEnumEx(GUID category, UINT32 flags, const MFT_REGISTER_TYPE_INFO *input,
                         const MFT_REGISTER_TYPE_INFO *output, IMFActivate ***activates, UINT32 *count)
{
    return MfEnumTransformsEx(category, flags, input, output, activates, count);
}

HRESULT WINAPI MFTEnum2(GUID category, UINT32 flags, const MFT_REGISTER_TYPE_INFO *input,
                        const MFT_REGISTER_TYPE_INFO *output, IMFAttributes *attributes, IMFActivate ***activates,
                        UINT32 *count)
{
    (void)attributes;
    return MfEnumTransformsEx(category, flags, input, output, activates, count);
}

HRESULT WINAPI MFTEnum(GUID category, UINT32 flags, MFT_REGISTER_TYPE_INFO *input, MFT_REGISTER_TYPE_INFO *output,
                       IMFAttributes *attributes, CLSID **clsids, UINT32 *count)
{
    (void)attributes;
    return MfEnumTransforms(category, flags, input, output, clsids, count);
}

typedef struct SourceResolver {
    IMFSourceResolver iface;
    LONG refs;
} SourceResolver;

static HRESULT STDMETHODCALLTYPE resolver_query_interface(IMFSourceResolver *iface, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IMFSourceResolver)) {
        *out = iface;
        iface->lpVtbl->AddRef(iface);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE resolver_add_ref(IMFSourceResolver *iface)
{
    return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(iface, SourceResolver, iface)->refs);
}

static ULONG STDMETHODCALLTYPE resolver_release(IMFSourceResolver *iface)
{
    SourceResolver *r = CONTAINING_RECORD(iface, SourceResolver, iface);
    LONG refs = InterlockedDecrement(&r->refs);
    if (!refs)
        MfFree(r);
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE resolver_create_from_url(IMFSourceResolver *iface, LPCWSTR url, DWORD flags,
                                                          IPropertyStore *props, MF_OBJECT_TYPE *object_type,
                                                          IUnknown **object)
{
    if (object_type)
        *object_type = MF_OBJECT_INVALID;
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (!url)
        return E_POINTER;
    return MF_E_UNSUPPORTED_BYTESTREAM_TYPE;
}

static HRESULT STDMETHODCALLTYPE resolver_create_from_stream(IMFSourceResolver *iface, IMFByteStream *stream,
                                                             LPCWSTR url, DWORD flags, IPropertyStore *props,
                                                             MF_OBJECT_TYPE *object_type, IUnknown **object)
{
    if (object_type)
        *object_type = MF_OBJECT_INVALID;
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (!stream)
        return E_POINTER;
    return MF_E_UNSUPPORTED_BYTESTREAM_TYPE;
}

static HRESULT STDMETHODCALLTYPE resolver_begin_from_url(IMFSourceResolver *iface, LPCWSTR url, DWORD flags,
                                                         IPropertyStore *props, IUnknown **cancel_cookie,
                                                         IMFAsyncCallback *callback, IUnknown *state)
{
    if (cancel_cookie)
        *cancel_cookie = nullptr;
    if (!url || !callback)
        return E_POINTER;
    return MF_E_UNSUPPORTED_BYTESTREAM_TYPE;
}

static HRESULT STDMETHODCALLTYPE resolver_end_from_url(IMFSourceResolver *iface, IMFAsyncResult *result,
                                                       MF_OBJECT_TYPE *object_type, IUnknown **object)
{
    if (object_type)
        *object_type = MF_OBJECT_INVALID;
    if (object)
        *object = nullptr;
    return result ? E_NOTIMPL : E_POINTER;
}

static HRESULT STDMETHODCALLTYPE resolver_begin_from_stream(IMFSourceResolver *iface, IMFByteStream *stream,
                                                            LPCWSTR url, DWORD flags, IPropertyStore *props,
                                                            IUnknown **cancel_cookie, IMFAsyncCallback *callback,
                                                            IUnknown *state)
{
    if (cancel_cookie)
        *cancel_cookie = nullptr;
    if (!stream || !callback)
        return E_POINTER;
    return MF_E_UNSUPPORTED_BYTESTREAM_TYPE;
}

static HRESULT STDMETHODCALLTYPE resolver_end_from_stream(IMFSourceResolver *iface, IMFAsyncResult *result,
                                                          MF_OBJECT_TYPE *object_type, IUnknown **object)
{
    if (object_type)
        *object_type = MF_OBJECT_INVALID;
    if (object)
        *object = nullptr;
    return result ? E_NOTIMPL : E_POINTER;
}

static HRESULT STDMETHODCALLTYPE resolver_cancel(IMFSourceResolver *iface, IUnknown *cancel_cookie)
{
    return E_FAIL;
}

static const IMFSourceResolverVtbl SOURCE_RESOLVER_VTBL = {
    resolver_query_interface,
    resolver_add_ref,
    resolver_release,
    resolver_create_from_url,
    resolver_create_from_stream,
    resolver_begin_from_url,
    resolver_end_from_url,
    resolver_begin_from_stream,
    resolver_end_from_stream,
    resolver_cancel,
};

HRESULT WINAPI MFCreateSourceResolver(IMFSourceResolver **resolver)
{
    if (!resolver)
        return E_POINTER;
    SourceResolver *r = MfAllocZero(sizeof(*r));
    if (!r) {
        *resolver = nullptr;
        return E_OUTOFMEMORY;
    }
    r->iface.lpVtbl = &SOURCE_RESOLVER_VTBL;
    r->refs = 1;
    *resolver = &r->iface;
    return S_OK;
}

static const GUID IID_MFVideoSampleAllocator = {
    0x86CBC910,
    0xE533,
    0x4751,
    {0x8E, 0x3B, 0xF1, 0x9B, 0x5B, 0x80, 0x6A, 0x03},
};
static const GUID IID_MFVideoSampleAllocatorEx = {
    0x545B3A48,
    0x3283,
    0x4F62,
    {0x86, 0x6F, 0xA6, 0x2D, 0x8F, 0x59, 0x8F, 0x9F},
};
static const GUID IID_MFVideoSampleAllocatorCallback = {
    0x992388B4,
    0x3372,
    0x4F67,
    {0x8B, 0x6F, 0xC8, 0x4C, 0x07, 0x1F, 0x47, 0x51},
};

typedef struct MfVideoSampleAllocatorEx MfVideoSampleAllocatorEx;
typedef struct MfVideoSampleAllocatorCb MfVideoSampleAllocatorCb;

typedef struct MfVideoSampleAllocatorExVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(MfVideoSampleAllocatorEx *This,
                                             REFIID riid, void **out);
  ULONG(STDMETHODCALLTYPE *AddRef)(MfVideoSampleAllocatorEx *This);
  ULONG(STDMETHODCALLTYPE *Release)(MfVideoSampleAllocatorEx *This);
  HRESULT(STDMETHODCALLTYPE *SetDirectXManager)(MfVideoSampleAllocatorEx *This,
                                                IUnknown *manager);
  HRESULT(STDMETHODCALLTYPE *UninitializeSampleAllocator)(
      MfVideoSampleAllocatorEx *This);
  HRESULT(STDMETHODCALLTYPE *InitializeSampleAllocator)(
      MfVideoSampleAllocatorEx *This, DWORD count, IMFMediaType *type);
  HRESULT(STDMETHODCALLTYPE *AllocateSample)(MfVideoSampleAllocatorEx *This,
                                             IMFSample **sample);
  HRESULT(STDMETHODCALLTYPE *InitializeSampleAllocatorEx)(
      MfVideoSampleAllocatorEx *This, DWORD initial_samples, DWORD max_samples,
      IMFAttributes *attributes, IMFMediaType *type);
} MfVideoSampleAllocatorExVtbl;

typedef struct MfVideoSampleAllocatorCbVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(MfVideoSampleAllocatorCb *This,
                                             REFIID riid, void **out);
  ULONG(STDMETHODCALLTYPE *AddRef)(MfVideoSampleAllocatorCb *This);
  ULONG(STDMETHODCALLTYPE *Release)(MfVideoSampleAllocatorCb *This);
  HRESULT(STDMETHODCALLTYPE *SetCallback)(MfVideoSampleAllocatorCb *This,
                                          IUnknown *notify);
  HRESULT(STDMETHODCALLTYPE *GetFreeSampleCount)(MfVideoSampleAllocatorCb *This,
                                                 LONG *count);
} MfVideoSampleAllocatorCbVtbl;

struct MfVideoSampleAllocatorEx {
  const MfVideoSampleAllocatorExVtbl *lpVtbl;
};

struct MfVideoSampleAllocatorCb {
  const MfVideoSampleAllocatorCbVtbl *lpVtbl;
};

typedef struct VideoSampleAllocator {
  MfVideoSampleAllocatorEx iface;
  MfVideoSampleAllocatorCb cb_iface;
  LONG refs;
  CRITICAL_SECTION lock;
  IMFDXGIDeviceManager *dxgi;
  IUnknown *notify;
  BOOL initialized;
  UINT32 width;
  UINT32 height;
  DWORD max_samples;
  DXGI_FORMAT dxgi_format;
  UINT bind_flags;
  DWORD frame_bytes;
} VideoSampleAllocator;

static VideoSampleAllocator *vsa_impl(MfVideoSampleAllocatorEx *iface)
{
  return CONTAINING_RECORD(iface, VideoSampleAllocator, iface);
}

static VideoSampleAllocator *vsa_cb_impl(MfVideoSampleAllocatorCb *iface)
{
  return CONTAINING_RECORD(iface, VideoSampleAllocator, cb_iface);
}

static DXGI_FORMAT subtype_to_dxgi(const GUID *sub, UINT32 width, UINT32 height,
                                   DWORD *bytes)
{
  UINT64 pixels = (UINT64)width * height;
  if (IsEqualGUID(sub, &MFVideoFormat_NV12)) {
    *bytes = (DWORD)(pixels * 3 / 2);
    return DXGI_FORMAT_NV12;
  }
  if (IsEqualGUID(sub, &MFVideoFormat_P010)) {
    *bytes = (DWORD)(pixels * 3);
    return DXGI_FORMAT_P010;
  }
  if (IsEqualGUID(sub, &MFVideoFormat_YUY2)) {
    *bytes = (DWORD)(pixels * 2);
    return DXGI_FORMAT_YUY2;
  }
  if (IsEqualGUID(sub, &MFVideoFormat_ARGB32) ||
      IsEqualGUID(sub, &MFVideoFormat_RGB32)) {
    *bytes = (DWORD)(pixels * 4);
    return DXGI_FORMAT_B8G8R8A8_UNORM;
  }
  if (IsEqualGUID(sub, &MFVideoFormat_RGB24)) {
    *bytes = (DWORD)(pixels * 3);
    return DXGI_FORMAT_UNKNOWN;
  }
  if (IsEqualGUID(sub, &MFVideoFormat_I420) ||
      IsEqualGUID(sub, &MFVideoFormat_IYUV) ||
      IsEqualGUID(sub, &MFVideoFormat_YV12)) {
    *bytes = (DWORD)(pixels * 3 / 2);
    return DXGI_FORMAT_UNKNOWN;
  }
  *bytes = (DWORD)(pixels * 4);
  return DXGI_FORMAT_B8G8R8A8_UNORM;
}

static HRESULT STDMETHODCALLTYPE vsa_query(MfVideoSampleAllocatorEx *iface,
                                           REFIID riid, void **out)
{
  if (!out)
    return E_POINTER;
  VideoSampleAllocator *a = vsa_impl(iface);
  if (IsEqualGUID(riid, &IID_IUnknown) ||
      IsEqualGUID(riid, &IID_MFVideoSampleAllocator) ||
      IsEqualGUID(riid, &IID_MFVideoSampleAllocatorEx)) {
    InterlockedIncrement(&a->refs);
    *out = &a->iface;
    return S_OK;
  }
  if (IsEqualGUID(riid, &IID_MFVideoSampleAllocatorCallback)) {
    InterlockedIncrement(&a->refs);
    *out = &a->cb_iface;
    return S_OK;
  }
  *out = nullptr;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE vsa_add_ref(MfVideoSampleAllocatorEx *iface)
{
  return InterlockedIncrement(&vsa_impl(iface)->refs);
}

static ULONG STDMETHODCALLTYPE vsa_release(MfVideoSampleAllocatorEx *iface)
{
  VideoSampleAllocator *a = vsa_impl(iface);
  ULONG refs = InterlockedDecrement(&a->refs);
  if (!refs) {
    if (a->dxgi)
      a->dxgi->lpVtbl->Release(a->dxgi);
    if (a->notify)
      a->notify->lpVtbl->Release(a->notify);
    DeleteCriticalSection(&a->lock);
    MfFree(a);
  }
  return refs;
}

static HRESULT STDMETHODCALLTYPE vsa_set_dx_manager(
    MfVideoSampleAllocatorEx *iface, IUnknown *manager)
{
  VideoSampleAllocator *a = vsa_impl(iface);
  IMFDXGIDeviceManager *dxgi = nullptr;
  if (manager) {
    HRESULT hr = manager->lpVtbl->QueryInterface(
        manager, &IID_IMFDXGIDeviceManager, (void **)&dxgi);
    if (FAILED(hr))
      return hr;
  }
  EnterCriticalSection(&a->lock);
  IMFDXGIDeviceManager *old = a->dxgi;
  a->dxgi = dxgi;
  LeaveCriticalSection(&a->lock);
  if (old)
    old->lpVtbl->Release(old);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE vsa_uninit(MfVideoSampleAllocatorEx *iface)
{
  VideoSampleAllocator *a = vsa_impl(iface);
  EnterCriticalSection(&a->lock);
  a->initialized = FALSE;
  a->width = 0;
  a->height = 0;
  a->max_samples = 0;
  a->dxgi_format = DXGI_FORMAT_UNKNOWN;
  a->frame_bytes = 0;
  LeaveCriticalSection(&a->lock);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE vsa_init_ex(MfVideoSampleAllocatorEx *iface,
                                             DWORD initial_samples,
                                             DWORD max_samples,
                                             IMFAttributes *attributes,
                                             IMFMediaType *type)
{
  if (!type)
    return E_INVALIDARG;
  if (max_samples && initial_samples > max_samples)
    return E_INVALIDARG;
  UINT64 frame_size = 0;
  if (FAILED(type->lpVtbl->GetUINT64(type, &MF_MT_FRAME_SIZE, &frame_size)))
    return MF_E_INVALIDMEDIATYPE;
  UINT32 width = (UINT32)(frame_size >> 32);
  UINT32 height = (UINT32)frame_size;
  if (!width || !height)
    return MF_E_INVALIDMEDIATYPE;
  GUID subtype = {};
  if (FAILED(type->lpVtbl->GetGUID(type, &MF_MT_SUBTYPE, &subtype)))
    return MF_E_INVALIDMEDIATYPE;

  UINT32 bind = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
  if (attributes) {
    UINT32 custom = 0;
    if (SUCCEEDED(attributes->lpVtbl->GetUINT32(attributes,
                                                &MF_SA_D3D11_BINDFLAGS,
                                                &custom)) &&
        custom)
      bind = custom;
  }
  DWORD bytes = 0;
  DXGI_FORMAT fmt = subtype_to_dxgi(&subtype, width, height, &bytes);
  if (!bytes)
    return MF_E_INVALIDMEDIATYPE;

  VideoSampleAllocator *a = vsa_impl(iface);
  EnterCriticalSection(&a->lock);
  a->width = width;
  a->height = height;
  a->max_samples = max_samples ? max_samples
                               : (initial_samples ? initial_samples : 1);
  a->dxgi_format = fmt;
  a->bind_flags = bind;
  a->frame_bytes = bytes;
  a->initialized = TRUE;
  LeaveCriticalSection(&a->lock);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE vsa_init(MfVideoSampleAllocatorEx *iface,
                                          DWORD count, IMFMediaType *type)
{
  return vsa_init_ex(iface, count, count, nullptr, type);
}

static HRESULT STDMETHODCALLTYPE vsa_allocate(MfVideoSampleAllocatorEx *iface,
                                              IMFSample **out)
{
  if (!out)
    return E_POINTER;
  *out = nullptr;
  VideoSampleAllocator *a = vsa_impl(iface);
  EnterCriticalSection(&a->lock);
  BOOL init = a->initialized;
  UINT32 width = a->width;
  UINT32 height = a->height;
  DXGI_FORMAT fmt = a->dxgi_format;
  UINT bind = a->bind_flags;
  DWORD bytes = a->frame_bytes;
  IMFDXGIDeviceManager *dxgi = a->dxgi;
  if (dxgi)
    dxgi->lpVtbl->AddRef(dxgi);
  LeaveCriticalSection(&a->lock);
  if (!init) {
    if (dxgi)
      dxgi->lpVtbl->Release(dxgi);
    return MF_E_NOT_INITIALIZED;
  }

  IMFMediaBuffer *buf = nullptr;
  HRESULT hr = E_FAIL;
  if (dxgi && fmt != DXGI_FORMAT_UNKNOWN) {
    HANDLE dev_handle = nullptr;
    if (SUCCEEDED(dxgi->lpVtbl->OpenDeviceHandle(dxgi, &dev_handle))) {
      ID3D11Device *d3d = nullptr;
      if (SUCCEEDED(dxgi->lpVtbl->LockDevice(dxgi, dev_handle,
                                             &IID_ID3D11Device, (void **)&d3d,
                                             TRUE))) {
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = width;
        td.Height = height;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = fmt;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = bind;
        ID3D11Texture2D *tex = nullptr;
        hr = d3d->lpVtbl->CreateTexture2D(d3d, &td, nullptr, &tex);
        if (SUCCEEDED(hr)) {
          hr = MFCreateDXGISurfaceBuffer(&IID_ID3D11Texture2D, (IUnknown *)tex,
                                         0, FALSE, &buf);
          tex->lpVtbl->Release(tex);
        }
        d3d->lpVtbl->Release(d3d);
        dxgi->lpVtbl->UnlockDevice(dxgi, dev_handle, FALSE);
      }
      dxgi->lpVtbl->CloseDeviceHandle(dxgi, dev_handle);
    }
  }
  if (dxgi)
    dxgi->lpVtbl->Release(dxgi);

  if (FAILED(hr))
    hr = MFCreateMemoryBuffer(bytes, &buf);
  if (FAILED(hr))
    return hr;

  IMFSample *sample = nullptr;
  hr = MFCreateSample(&sample);
  if (SUCCEEDED(hr)) {
    hr = sample->lpVtbl->AddBuffer(sample, buf);
    if (FAILED(hr)) {
      sample->lpVtbl->Release(sample);
      sample = nullptr;
    }
  }
  buf->lpVtbl->Release(buf);
  if (SUCCEEDED(hr))
    *out = sample;
  return hr;
}

static HRESULT STDMETHODCALLTYPE vsa_cb_query(MfVideoSampleAllocatorCb *iface,
                                              REFIID riid, void **out)
{
  return vsa_query(&vsa_cb_impl(iface)->iface, riid, out);
}

static ULONG STDMETHODCALLTYPE vsa_cb_add_ref(MfVideoSampleAllocatorCb *iface)
{
  return vsa_add_ref(&vsa_cb_impl(iface)->iface);
}

static ULONG STDMETHODCALLTYPE vsa_cb_release(MfVideoSampleAllocatorCb *iface)
{
  return vsa_release(&vsa_cb_impl(iface)->iface);
}

static HRESULT STDMETHODCALLTYPE vsa_cb_set(MfVideoSampleAllocatorCb *iface,
                                            IUnknown *notify)
{
  VideoSampleAllocator *a = vsa_cb_impl(iface);
  if (notify)
    notify->lpVtbl->AddRef(notify);
  EnterCriticalSection(&a->lock);
  IUnknown *old = a->notify;
  a->notify = notify;
  LeaveCriticalSection(&a->lock);
  if (old)
    old->lpVtbl->Release(old);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE vsa_cb_free_count(
    MfVideoSampleAllocatorCb *iface, LONG *count)
{
  if (!count)
    return E_POINTER;
  VideoSampleAllocator *a = vsa_cb_impl(iface);
  EnterCriticalSection(&a->lock);
  *count = a->initialized ? (LONG)a->max_samples : 0;
  LeaveCriticalSection(&a->lock);
  return S_OK;
}

static const MfVideoSampleAllocatorExVtbl VSA_VTBL = {
    vsa_query,
    vsa_add_ref,
    vsa_release,
    vsa_set_dx_manager,
    vsa_uninit,
    vsa_init,
    vsa_allocate,
    vsa_init_ex,
};

static const MfVideoSampleAllocatorCbVtbl VSA_CB_VTBL = {
    vsa_cb_query,
    vsa_cb_add_ref,
    vsa_cb_release,
    vsa_cb_set,
    vsa_cb_free_count,
};

HRESULT WINAPI MFCreateVideoSampleAllocatorEx(REFIID iid, void **allocator)
{
  if (!allocator)
    return E_POINTER;
  *allocator = nullptr;
  if (!iid)
    return E_POINTER;
  VideoSampleAllocator *a = MfAllocZero(sizeof(*a));
  if (!a)
    return E_OUTOFMEMORY;
  a->iface.lpVtbl = &VSA_VTBL;
  a->cb_iface.lpVtbl = &VSA_CB_VTBL;
  a->refs = 1;
  InitializeCriticalSection(&a->lock);
  HRESULT hr = vsa_query(&a->iface, iid, allocator);
  vsa_release(&a->iface);
  return hr;
}

typedef struct MF_CALLSTACK_TRACING_WEAK_REF MF_CALLSTACK_TRACING_WEAK_REF;

typedef struct MF_CALLSTACK_TRACING_VTBL {
  void (WINAPI *ClearState)(MF_CALLSTACK_TRACING_WEAK_REF *self);
  BOOL (WINAPI *CheckVersion)(
    MF_CALLSTACK_TRACING_WEAK_REF *self, ULONG size);
  void (WINAPI *ClearMark)(MF_CALLSTACK_TRACING_WEAK_REF *self);
  BOOL (WINAPI *IsEnabled)(MF_CALLSTACK_TRACING_WEAK_REF *self);
} MF_CALLSTACK_TRACING_VTBL;

struct MF_CALLSTACK_TRACING_WEAK_REF {
  const MF_CALLSTACK_TRACING_VTBL *vtbl;
  BYTE enabled;
  BYTE reserved[7];
  LONG ref_count;
};

static void WINAPI mf_cst_clear_state(MF_CALLSTACK_TRACING_WEAK_REF *self)
{
  if (self) {
    self->enabled = 0;
  }
}

static BOOL WINAPI mf_cst_check_version(
  MF_CALLSTACK_TRACING_WEAK_REF *self, ULONG size)
{
  if (!self) {
    return FALSE;
  }

  ULONG expected = sizeof(void *) == 8 ? 0x7f0u : 0x7f4u;
  return size == expected;
}

static void WINAPI mf_cst_clear_mark(MF_CALLSTACK_TRACING_WEAK_REF *self)
{
  (void)self;
}

static BOOL WINAPI mf_cst_is_enabled(MF_CALLSTACK_TRACING_WEAK_REF *self)
{
  return self ? (self->enabled != 0) : FALSE;
}

static const MF_CALLSTACK_TRACING_VTBL g_mf_cst_vtbl = {
  mf_cst_clear_state,
  mf_cst_check_version,
  mf_cst_clear_mark,
  mf_cst_is_enabled,
};

static MF_CALLSTACK_TRACING_WEAK_REF g_mf_cst_weak_ref;

void *WINAPI MFGetCallStackTracingWeakReference(void)
{
  if (!g_mf_cst_weak_ref.vtbl) {
    g_mf_cst_weak_ref.vtbl = &g_mf_cst_vtbl;
    g_mf_cst_weak_ref.enabled = 0;
  }

  return &g_mf_cst_weak_ref;
}
