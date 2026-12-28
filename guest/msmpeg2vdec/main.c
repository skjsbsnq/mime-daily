/*
 * Self-developed H.264 Media Foundation Transform (CLSID_CMSH264DecoderMFT) backed by
 * \Device\MimeCodec -> MIME_HC_CODEC (host libavcodec when available).
 *
 * Adapted from upstream 8bd00a10 with:
 * - dedicated \Device\MimeCodec handle ownership and automatic cleanup
 * - honest MF_SA_D3D11_AWARE = 0 / MF_SA_D3D_AWARE = 0 (does not steal hardware D3D11 decode)
 * - accurate HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED) when host lacks FFmpeg
 * - NV12 (primary), IYUV, and I420 output negotiation with in-place dynamic format switching
 * - MF_E_BUFFERTOOSMALL preservation without frame loss or truncation
 * - strict PTS/duration/CleanPoint propagation and post-drain reuse
 */
#include <mime/codec.h>
#include <mime/win32/evr.h>
#include <mime/win32/mfapi.h>
#include <mime/win32/mfobjects.h>

#ifndef MF_E_BUFFERTOOSMALL
#define MF_E_BUFFERTOOSMALL             ((HRESULT)0xC00D36B1L)
#endif
#ifndef MF_E_INVALIDSTREAMNUMBER
#define MF_E_INVALIDSTREAMNUMBER        ((HRESULT)0xC00D36B3L)
#endif
#ifndef MF_E_INVALIDMEDIATYPE
#define MF_E_INVALIDMEDIATYPE           ((HRESULT)0xC00D36B4L)
#endif
#ifndef MF_E_NOTACCEPTING
#define MF_E_NOTACCEPTING               ((HRESULT)0xC00D36B5L)
#endif
#ifndef MF_E_NO_MORE_TYPES
#define MF_E_NO_MORE_TYPES              ((HRESULT)0xC00D36B9L)
#endif
#ifndef MF_E_INVALIDSTREAMDATA
#define MF_E_INVALIDSTREAMDATA          ((HRESULT)0xC00D36E1L)
#endif
#ifndef MF_E_TRANSFORM_TYPE_NOT_SET
#define MF_E_TRANSFORM_TYPE_NOT_SET     ((HRESULT)0xC00D6D60L)
#endif
#ifndef MF_E_TRANSFORM_STREAM_CHANGE
#define MF_E_TRANSFORM_STREAM_CHANGE    ((HRESULT)0xC00D6D61L)
#endif
#ifndef MF_E_TRANSFORM_NEED_MORE_INPUT
#define MF_E_TRANSFORM_NEED_MORE_INPUT  ((HRESULT)0xC00D6D72L)
#endif

#define MFT_OUTPUT_STREAM_WHOLE_SAMPLES             0x00000001u
#define MFT_OUTPUT_STREAM_SINGLE_SAMPLE_PER_BUFFER  0x00000002u
#define MFT_OUTPUT_STREAM_FIXED_SAMPLE_SIZE         0x00000004u
#define MFT_OUTPUT_STREAM_PROVIDES_SAMPLES          0x00000100u
#define MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES       0x00000200u
#define MFT_OUTPUT_DATA_BUFFER_FORMAT_CHANGE        0x00000100u

MIME_DEFINE_GUID(CLSID_CMSH264DecoderMFT, 0x62CE7E72, 0x4C71, 0x4D20, 0xB1, 0x5D, 0x45, 0x28, 0x31, 0xA8, 0x7D, 0x9D);
MIME_DEFINE_GUID(MFVideoFormat_H264_ES_LOCAL, 0x3F40F4F0, 0x5622, 0x4FF8, 0xB6, 0xD8, 0xA1, 0x7A, 0x58, 0x4B, 0xEE,
                 0x5E);

static volatile LONG g_objects;

typedef struct H264Mft {
    IMFTransform iface;
    LONG refs;
    CRITICAL_SECTION lock;
    HANDLE dev;
    ULONG codec;
    IMFAttributes *attrs;
    IMFMediaType *in_type;
    IMFMediaType *out_type;
    GUID out_subtype;
    UINT32 out_format; /* MIME_CODEC_OUT_DEFAULT (NV12) or MIME_CODEC_OUT_VIDEO_I420 */
    UINT32 width;
    UINT32 height;
    UINT32 out_width;
    UINT32 out_height;
    UINT64 frame_rate;
    BOOL has_pending;
    MimeCodecFrameInfo pending_info;
    BYTE *scratch;
    DWORD scratch_cap;
    BYTE *send_buf;
    DWORD send_cap;
} H264Mft;

static inline H264Mft *from_mft(IMFTransform *p) { return (H264Mft *)p; }

static BOOL is_h264_subtype(const GUID *sub)
{
    return IsEqualGUID(sub, &MFVideoFormat_H264) || IsEqualGUID(sub, &MFVideoFormat_H264_ES_LOCAL);
}

static BOOL is_supported_out_subtype(const GUID *sub, UINT32 *out_format)
{
    if (IsEqualGUID(sub, &MFVideoFormat_NV12)) {
        if (out_format)
            *out_format = MIME_CODEC_OUT_DEFAULT;
        return TRUE;
    }
    if (IsEqualGUID(sub, &MFVideoFormat_IYUV) || IsEqualGUID(sub, &MFVideoFormat_I420)) {
        if (out_format)
            *out_format = MIME_CODEC_OUT_VIDEO_I420;
        return TRUE;
    }
    return FALSE;
}

static BOOL ensure_scratch(BYTE **buf, DWORD *cap, DWORD need)
{
    if (need <= *cap)
        return TRUE;
    DWORD ncap = *cap ? *cap : 262144u;
    while (ncap < need) {
        if (ncap > (0x7FFFFFFFu / 2u))
            return FALSE;
        ncap *= 2u;
    }
    BYTE *p = *buf ? HeapReAlloc(GetProcessHeap(), 0, *buf, ncap) : HeapAlloc(GetProcessHeap(), 0, ncap);
    if (!p)
        return FALSE;
    *buf = p;
    *cap = ncap;
    return TRUE;
}

static void close_codec(H264Mft *m)
{
    if (m->codec && m->dev != INVALID_HANDLE_VALUE) {
        DWORD got = 0;
        DeviceIoControl(m->dev, IOCTL_MIME_CODEC_CLOSE, &m->codec, sizeof(m->codec), nullptr, 0, &got, nullptr);
    }
    m->codec = 0;
    m->has_pending = FALSE;
}

static HRESULT open_codec(H264Mft *m, IMFMediaType *type)
{
    close_codec(m);
    if (m->dev == INVALID_HANDLE_VALUE) {
        m->dev = CreateFileW(MIME_CODEC_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             nullptr, OPEN_EXISTING, 0, nullptr);
        if (m->dev == INVALID_HANDLE_VALUE) {
            DWORD err = GetLastError();
            return err ? HRESULT_FROM_WIN32(err) : E_FAIL;
        }
    }
    UINT32 extra_len = 0;
    if (type)
        type->lpVtbl->GetBlobSize(type, &MF_MT_MPEG_SEQUENCE_HEADER, &extra_len);
    if (extra_len > MIME_CODEC_MAX_EXTRADATA)
        extra_len = 0;

    DWORD total = (DWORD)sizeof(MimeCodecConfig) + extra_len;
    BYTE *req = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, total);
    if (!req)
        return E_OUTOFMEMORY;
    MimeCodecConfig *cfg = (MimeCodecConfig *)req;
    cfg->codec_id = MIME_CODEC_ID_H264;
    cfg->width = m->width;
    cfg->height = m->height;
    cfg->out_format = m->out_format;
    cfg->extradata_len = extra_len;
    if (extra_len > 0) {
        UINT32 got_len = 0;
        if (FAILED(type->lpVtbl->GetBlob(type, &MF_MT_MPEG_SEQUENCE_HEADER, req + sizeof(*cfg), extra_len, &got_len)))
            cfg->extradata_len = 0;
        else
            cfg->extradata_len = got_len;
    }

    ULONG handle = 0;
    DWORD got = 0;
    BOOL ok = DeviceIoControl(m->dev, IOCTL_MIME_CODEC_OPEN, req, (DWORD)sizeof(*cfg) + cfg->extradata_len, &handle,
                              sizeof(handle), &got, nullptr);
    DWORD err = ok ? 0 : GetLastError();
    HeapFree(GetProcessHeap(), 0, req);
    if (!ok || !handle) {
        if (err == ERROR_NOT_SUPPORTED)
            return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
        return err ? HRESULT_FROM_WIN32(err) : E_FAIL;
    }
    m->codec = handle;
    return S_OK;
}

/* A zero stride requests the packed layout advertised by the transform. */
static DWORD video_size(UINT32 w, UINT32 h, UINT32 format, UINT32 stride)
{
    if (!w || !h || w > MIME_CODEC_MAX_FRAME_BYTES || h > MIME_CODEC_MAX_FRAME_BYTES)
        return 0;
    UINT32 uv_bytes = (w + 1u) & ~1u;
    UINT32 minimum = format == MIME_CODEC_OUT_VIDEO_I420 ? w : uv_bytes;
    if (!stride)
        stride = minimum;
    if (stride < minimum)
        return 0;
    UINT32 uv_stride = format == MIME_CODEC_OUT_VIDEO_I420 ? uv_bytes : stride;
    UINT64 size = (UINT64)stride * h + (UINT64)uv_stride * ((h + 1u) / 2u);
    return size <= MIME_CODEC_MAX_FRAME_BYTES ? (DWORD)size : 0;
}

static BOOL valid_frame(const MimeCodecFrameInfo *info, UINT32 format)
{
    DWORD needed = video_size(info->width, info->height, format, info->stride);
    return needed && needed <= info->data_size && info->data_size <= MIME_CODEC_MAX_FRAME_BYTES;
}

static HRESULT build_video_type(H264Mft *m, const GUID *subtype, IMFMediaType **out)
{
    UINT32 w = m->width ? m->width : 1920u;
    UINT32 h = m->height ? m->height : 1080u;
    BOOL nv12 = IsEqualGUID(subtype, &MFVideoFormat_NV12);
    DWORD sample_size = video_size(w, h, nv12 ? MIME_CODEC_OUT_DEFAULT : MIME_CODEC_OUT_VIDEO_I420, 0);
    if (!sample_size)
        return MF_E_INVALIDMEDIATYPE;
    UINT32 stride = nv12 ? ((w + 1u) & ~1u) : w;
    IMFMediaType *mt = nullptr;
    HRESULT hr = MFCreateMediaType(&mt);
    if (FAILED(hr))
        return hr;
    mt->lpVtbl->SetGUID(mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    mt->lpVtbl->SetGUID(mt, &MF_MT_SUBTYPE, subtype);
    mt->lpVtbl->SetUINT64(mt, &MF_MT_FRAME_SIZE, ((UINT64)w << 32) | h);
    mt->lpVtbl->SetUINT32(mt, &MF_MT_DEFAULT_STRIDE, stride);
    mt->lpVtbl->SetUINT32(mt, &MF_MT_SAMPLE_SIZE, sample_size);
    mt->lpVtbl->SetUINT32(mt, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    mt->lpVtbl->SetUINT32(mt, &MF_MT_FIXED_SIZE_SAMPLES, TRUE);
    mt->lpVtbl->SetUINT32(mt, &MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    mt->lpVtbl->SetUINT64(mt, &MF_MT_PIXEL_ASPECT_RATIO, (1ULL << 32) | 1ULL);
    mt->lpVtbl->SetUINT64(mt, &MF_MT_FRAME_RATE, m->frame_rate ? m->frame_rate : ((30ULL << 32) | 1ULL));
    MFVideoArea area = {{0, 0}, {0, 0}, {(LONG)w, (LONG)h}};
    mt->lpVtbl->SetBlob(mt, &MF_MT_MINIMUM_DISPLAY_APERTURE, (const UINT8 *)&area, sizeof(area));
    *out = mt;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE h264_qi(IMFTransform *iface, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IMFTransform)) {
        *out = iface;
        iface->lpVtbl->AddRef(iface);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE h264_addref(IMFTransform *iface)
{
    return (ULONG)InterlockedIncrement(&from_mft(iface)->refs);
}

static ULONG STDMETHODCALLTYPE h264_release(IMFTransform *iface)
{
    H264Mft *m = from_mft(iface);
    ULONG r = (ULONG)InterlockedDecrement(&m->refs);
    if (r == 0) {
        close_codec(m);
        if (m->dev != INVALID_HANDLE_VALUE)
            CloseHandle(m->dev);
        if (m->attrs)
            m->attrs->lpVtbl->Release(m->attrs);
        if (m->in_type)
            m->in_type->lpVtbl->Release(m->in_type);
        if (m->out_type)
            m->out_type->lpVtbl->Release(m->out_type);
        if (m->scratch)
            HeapFree(GetProcessHeap(), 0, m->scratch);
        if (m->send_buf)
            HeapFree(GetProcessHeap(), 0, m->send_buf);
        DeleteCriticalSection(&m->lock);
        HeapFree(GetProcessHeap(), 0, m);
        InterlockedDecrement(&g_objects);
    }
    return r;
}

static HRESULT STDMETHODCALLTYPE h264_get_stream_limits(IMFTransform *iface, DWORD *in_min, DWORD *in_max,
                                                        DWORD *out_min, DWORD *out_max)
{
    (void)iface;
    if (!in_min || !in_max || !out_min || !out_max)
        return E_POINTER;
    *in_min = *in_max = *out_min = *out_max = 1;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE h264_get_stream_count(IMFTransform *iface, DWORD *in, DWORD *out)
{
    (void)iface;
    if (!in || !out)
        return E_POINTER;
    *in = *out = 1;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE h264_get_stream_ids(IMFTransform *iface, DWORD in_sz, DWORD *in, DWORD out_sz,
                                                     DWORD *out)
{
    (void)iface;
    (void)in_sz;
    (void)in;
    (void)out_sz;
    (void)out;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE h264_get_input_stream_info(IMFTransform *iface, DWORD id, MFT_INPUT_STREAM_INFO *info)
{
    (void)iface;
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!info)
        return E_POINTER;
    memset(info, 0, sizeof(*info));
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE h264_get_output_stream_info(IMFTransform *iface, DWORD id,
                                                             MFT_OUTPUT_STREAM_INFO *info)
{
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!info)
        return E_POINTER;
    H264Mft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    UINT32 w = m->width ? m->width : 1920u;
    UINT32 h = m->height ? m->height : 1080u;
    info->cbSize = video_size(w, h, m->out_format, 0);
    if (!info->cbSize) {
        LeaveCriticalSection(&m->lock);
        return MF_E_INVALIDMEDIATYPE;
    }
    info->dwFlags = MFT_OUTPUT_STREAM_WHOLE_SAMPLES | MFT_OUTPUT_STREAM_SINGLE_SAMPLE_PER_BUFFER |
                    MFT_OUTPUT_STREAM_FIXED_SAMPLE_SIZE | MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
                    MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES;
    info->cbAlignment = 16;
    LeaveCriticalSection(&m->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE h264_get_attributes(IMFTransform *iface, IMFAttributes **attrs)
{
    if (!attrs)
        return E_POINTER;
    H264Mft *m = from_mft(iface);
    m->attrs->lpVtbl->AddRef(m->attrs);
    *attrs = m->attrs;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE h264_get_input_stream_attrs(IMFTransform *iface, DWORD id, IMFAttributes **attrs)
{
    (void)iface;
    (void)id;
    (void)attrs;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE h264_get_output_stream_attrs(IMFTransform *iface, DWORD id, IMFAttributes **attrs)
{
    (void)iface;
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!attrs)
        return E_POINTER;
    return MFCreateAttributes(attrs, 4);
}

static HRESULT STDMETHODCALLTYPE h264_delete_input_stream(IMFTransform *iface, DWORD id)
{
    (void)iface;
    (void)id;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE h264_add_input_streams(IMFTransform *iface, DWORD count, DWORD *ids)
{
    (void)iface;
    (void)count;
    (void)ids;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE h264_get_input_available_type(IMFTransform *iface, DWORD id, DWORD index,
                                                               IMFMediaType **type)
{
    (void)iface;
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!type)
        return E_POINTER;
    if (index > 1)
        return MF_E_NO_MORE_TYPES;
    IMFMediaType *mt = nullptr;
    HRESULT hr = MFCreateMediaType(&mt);
    if (FAILED(hr))
        return hr;
    mt->lpVtbl->SetGUID(mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    mt->lpVtbl->SetGUID(mt, &MF_MT_SUBTYPE, index == 0 ? &MFVideoFormat_H264 : &MFVideoFormat_H264_ES_LOCAL);
    *type = mt;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE h264_get_output_available_type(IMFTransform *iface, DWORD id, DWORD index,
                                                                IMFMediaType **type)
{
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!type)
        return E_POINTER;
    H264Mft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    if (!m->in_type) {
        LeaveCriticalSection(&m->lock);
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    }
    const GUID *sub = nullptr;
    if (index == 0)
        sub = &MFVideoFormat_NV12;
    else if (index == 1)
        sub = &MFVideoFormat_IYUV;
    else if (index == 2)
        sub = &MFVideoFormat_I420;
    else {
        LeaveCriticalSection(&m->lock);
        return MF_E_NO_MORE_TYPES;
    }
    HRESULT hr = build_video_type(m, sub, type);
    LeaveCriticalSection(&m->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE h264_set_input_type(IMFTransform *iface, DWORD id, IMFMediaType *type, DWORD flags)
{
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    H264Mft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    if (!type) {
        if (!(flags & MFT_SET_TYPE_TEST_ONLY)) {
            if (m->in_type) {
                m->in_type->lpVtbl->Release(m->in_type);
                m->in_type = nullptr;
            }
            if (m->out_type) {
                m->out_type->lpVtbl->Release(m->out_type);
                m->out_type = nullptr;
            }
            m->width = m->height = m->out_width = m->out_height = 0;
            close_codec(m);
        }
        LeaveCriticalSection(&m->lock);
        return S_OK;
    }
    GUID major = {}, sub = {};
    if (FAILED(type->lpVtbl->GetGUID(type, &MF_MT_MAJOR_TYPE, &major)) || !IsEqualGUID(&major, &MFMediaType_Video) ||
        FAILED(type->lpVtbl->GetGUID(type, &MF_MT_SUBTYPE, &sub)) || !is_h264_subtype(&sub)) {
        LeaveCriticalSection(&m->lock);
        return MF_E_INVALIDMEDIATYPE;
    }
    if (flags & MFT_SET_TYPE_TEST_ONLY) {
        LeaveCriticalSection(&m->lock);
        return S_OK;
    }
    m->width = 0;
    m->height = 0;
    UINT64 fs = 0;
    if (SUCCEEDED(type->lpVtbl->GetUINT64(type, &MF_MT_FRAME_SIZE, &fs))) {
        m->width = (UINT32)(fs >> 32);
        m->height = (UINT32)(fs & 0xFFFFFFFFu);
    }
    UINT64 fr = 0;
    if (SUCCEEDED(type->lpVtbl->GetUINT64(type, &MF_MT_FRAME_RATE, &fr)))
        m->frame_rate = fr;
    HRESULT hr = open_codec(m, type);
    if (FAILED(hr)) {
        LeaveCriticalSection(&m->lock);
        return hr;
    }
    if (m->in_type)
        m->in_type->lpVtbl->Release(m->in_type);
    m->in_type = type;
    m->in_type->lpVtbl->AddRef(m->in_type);
    LeaveCriticalSection(&m->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE h264_set_output_type(IMFTransform *iface, DWORD id, IMFMediaType *type, DWORD flags)
{
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    H264Mft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    if (!type) {
        if (!(flags & MFT_SET_TYPE_TEST_ONLY) && m->out_type) {
            m->out_type->lpVtbl->Release(m->out_type);
            m->out_type = nullptr;
        }
        LeaveCriticalSection(&m->lock);
        return S_OK;
    }
    if (!m->in_type) {
        LeaveCriticalSection(&m->lock);
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    }
    GUID major = {}, sub = {};
    UINT32 want_fmt = MIME_CODEC_OUT_DEFAULT;
    if (FAILED(type->lpVtbl->GetGUID(type, &MF_MT_MAJOR_TYPE, &major)) || !IsEqualGUID(&major, &MFMediaType_Video) ||
        FAILED(type->lpVtbl->GetGUID(type, &MF_MT_SUBTYPE, &sub)) || !is_supported_out_subtype(&sub, &want_fmt) ||
        !video_size(m->width ? m->width : 1920u, m->height ? m->height : 1080u, want_fmt, 0)) {
        LeaveCriticalSection(&m->lock);
        return MF_E_INVALIDMEDIATYPE;
    }
    if (flags & MFT_SET_TYPE_TEST_ONLY) {
        LeaveCriticalSection(&m->lock);
        return S_OK;
    }
    if (m->codec && want_fmt != m->out_format) {
        MimeCodecSetOutputIn req = {m->codec, want_fmt};
        ULONG new_size = 0;
        DWORD got = 0;
        if (!DeviceIoControl(m->dev, IOCTL_MIME_CODEC_SET_OUTPUT, &req, sizeof(req), &new_size, sizeof(new_size), &got,
                             nullptr)) {
            LeaveCriticalSection(&m->lock);
            return E_FAIL;
        }
        if (m->has_pending && got >= sizeof(ULONG) && new_size > 0) {
            m->pending_info.data_size = new_size;
            m->pending_info.stride = (want_fmt == MIME_CODEC_OUT_VIDEO_I420) ? m->pending_info.width
                                                                             : ((m->pending_info.width + 1u) & ~1u);
        }
    }
    m->out_format = want_fmt;
    m->out_subtype = sub;
    if (m->out_type)
        m->out_type->lpVtbl->Release(m->out_type);
    m->out_type = type;
    m->out_type->lpVtbl->AddRef(m->out_type);
    m->out_width = m->width;
    m->out_height = m->height;
    LeaveCriticalSection(&m->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE h264_get_input_current_type(IMFTransform *iface, DWORD id, IMFMediaType **type)
{
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!type)
        return E_POINTER;
    H264Mft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    if (!m->in_type) {
        LeaveCriticalSection(&m->lock);
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    }
    m->in_type->lpVtbl->AddRef(m->in_type);
    *type = m->in_type;
    LeaveCriticalSection(&m->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE h264_get_output_current_type(IMFTransform *iface, DWORD id, IMFMediaType **type)
{
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!type)
        return E_POINTER;
    H264Mft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    if (!m->out_type) {
        LeaveCriticalSection(&m->lock);
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    }
    HRESULT hr = build_video_type(m, &m->out_subtype, type);
    LeaveCriticalSection(&m->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE h264_get_input_status(IMFTransform *iface, DWORD id, DWORD *flags)
{
    (void)iface;
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!flags)
        return E_POINTER;
    *flags = MFT_INPUT_STATUS_ACCEPT_DATA;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE h264_get_output_status(IMFTransform *iface, DWORD *flags)
{
    if (!flags)
        return E_POINTER;
    H264Mft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    BOOL ready = m->has_pending;
    LeaveCriticalSection(&m->lock);
    if (ready) {
        *flags = MFT_OUTPUT_STATUS_SAMPLE_READY;
        return S_OK;
    }
    *flags = 0;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE h264_set_output_bounds(IMFTransform *iface, LONGLONG lower, LONGLONG upper)
{
    (void)iface;
    (void)lower;
    (void)upper;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE h264_process_event(IMFTransform *iface, DWORD id, IMFMediaEvent *event)
{
    (void)iface;
    (void)id;
    (void)event;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE h264_process_message(IMFTransform *iface, MFT_MESSAGE_TYPE msg, ULONG_PTR param)
{
    (void)param;
    H264Mft *m = from_mft(iface);
    if (msg == MFT_MESSAGE_SET_D3D_MANAGER)
        return E_NOTIMPL;
    EnterCriticalSection(&m->lock);
    DWORD got = 0;
    if ((msg == MFT_MESSAGE_COMMAND_FLUSH || msg == MFT_MESSAGE_DROP_SAMPLES) && m->codec) {
        DeviceIoControl(m->dev, IOCTL_MIME_CODEC_FLUSH, &m->codec, sizeof(m->codec), nullptr, 0, &got, nullptr);
        m->has_pending = FALSE;
    } else if (msg == MFT_MESSAGE_COMMAND_DRAIN && m->codec) {
        DeviceIoControl(m->dev, IOCTL_MIME_CODEC_DRAIN, &m->codec, sizeof(m->codec), nullptr, 0, &got, nullptr);
    }
    LeaveCriticalSection(&m->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE h264_process_input(IMFTransform *iface, DWORD id, IMFSample *sample, DWORD flags)
{
    (void)flags;
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!sample)
        return E_POINTER;
    H264Mft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    if (!m->codec || !m->in_type) {
        LeaveCriticalSection(&m->lock);
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    }
    IMFMediaBuffer *buf = nullptr;
    HRESULT hr = sample->lpVtbl->ConvertToContiguousBuffer(sample, &buf);
    if (FAILED(hr)) {
        LeaveCriticalSection(&m->lock);
        return hr;
    }
    BYTE *data = nullptr;
    DWORD max_len = 0, cur_len = 0;
    hr = buf->lpVtbl->Lock(buf, &data, &max_len, &cur_len);
    if (FAILED(hr)) {
        buf->lpVtbl->Release(buf);
        LeaveCriticalSection(&m->lock);
        return hr;
    }
    if (cur_len == 0) {
        buf->lpVtbl->Unlock(buf);
        buf->lpVtbl->Release(buf);
        LeaveCriticalSection(&m->lock);
        return S_OK;
    }
    if (!data || cur_len > max_len || cur_len > MIME_CODEC_MAX_PACKET) {
        buf->lpVtbl->Unlock(buf);
        buf->lpVtbl->Release(buf);
        LeaveCriticalSection(&m->lock);
        return E_INVALIDARG;
    }

    LONGLONG pts = 0, dur = 0;
    ULONG send_flags = 0;
    if (SUCCEEDED(sample->lpVtbl->GetSampleTime(sample, &pts)))
        send_flags |= MIME_CODEC_SEND_HAS_PTS;
    sample->lpVtbl->GetSampleDuration(sample, &dur);

    DWORD req_len = (DWORD)sizeof(MimeCodecSendIn) + cur_len;
    if (!ensure_scratch(&m->send_buf, &m->send_cap, req_len)) {
        buf->lpVtbl->Unlock(buf);
        buf->lpVtbl->Release(buf);
        LeaveCriticalSection(&m->lock);
        return E_OUTOFMEMORY;
    }
    MimeCodecSendIn hdr = {m->codec, send_flags, pts, dur};
    memcpy(m->send_buf, &hdr, sizeof(hdr));
    memcpy(m->send_buf + sizeof(hdr), data, cur_len);
    buf->lpVtbl->Unlock(buf);
    buf->lpVtbl->Release(buf);

    ULONG res = 0;
    DWORD got = 0;
    BOOL ok = DeviceIoControl(m->dev, IOCTL_MIME_CODEC_SEND, m->send_buf, req_len, &res, sizeof(res), &got, nullptr);
    LeaveCriticalSection(&m->lock);
    if (!ok)
        return MF_E_INVALIDSTREAMDATA;
    return res == 1 ? MF_E_NOTACCEPTING : S_OK;
}

static HRESULT write_video_sample(const BYTE *src, const MimeCodecFrameInfo *info, UINT32 out_format,
                                  IMFSample **sample_inout)
{
    IMFSample *sample = *sample_inout;
    IMFMediaBuffer *buf = nullptr;
    BOOL own_sample = FALSE;
    HRESULT hr;
    if (!sample) {
        hr = MFCreateSample(&sample);
        if (FAILED(hr))
            return hr;
        DWORD fourcc = (out_format == MIME_CODEC_OUT_VIDEO_I420) ? 0x30323449u : 0x3231564Eu;
        /* The planar 2D I420 layout requires whole chroma pairs. */
        if (out_format == MIME_CODEC_OUT_VIDEO_I420 && ((info->width | info->height) & 1u))
            hr = MF_E_INVALIDMEDIATYPE;
        else
            hr = MFCreate2DMediaBuffer(info->width, info->height, fourcc, FALSE, &buf);
        if (FAILED(hr))
            hr = MFCreateMemoryBuffer(info->data_size, &buf);
        if (FAILED(hr)) {
            sample->lpVtbl->Release(sample);
            return hr;
        }
        hr = sample->lpVtbl->AddBuffer(sample, buf);
        if (FAILED(hr)) {
            buf->lpVtbl->Release(buf);
            sample->lpVtbl->Release(sample);
            return hr;
        }
        own_sample = TRUE;
    } else {
        hr = sample->lpVtbl->GetBufferByIndex(sample, 0, &buf);
        if (FAILED(hr))
            return hr;
    }

    IMF2DBuffer2 *b2d = nullptr;
    if (out_format == MIME_CODEC_OUT_DEFAULT &&
        SUCCEEDED(buf->lpVtbl->QueryInterface(buf, &IID_IMF2DBuffer2, (void **)&b2d))) {
        BYTE *dst = nullptr, *start = nullptr;
        DWORD length = 0;
        LONG pitch = 0;
        hr = b2d->lpVtbl->Lock2DSize(b2d, MF2DBuffer_LockFlags_Write, &dst, &pitch, &start, &length);
        if (SUCCEEDED(hr)) {
            UINT32 w = info->width, h = info->height, uvh = (h + 1u) / 2u;
            UINT32 uv_bytes = (w + 1u) & ~1u;
            UINT32 src_stride = info->stride ? info->stride : uv_bytes;
            UINT_PTR offset = (UINT_PTR)dst - (UINT_PTR)start;
            UINT64 size = (UINT64)(UINT32)pitch * (h + uvh);
            /* NV12 is top-down. Both planes must fit after the scanline offset. */
            if (!start || !dst || pitch <= 0 || (UINT32)pitch < uv_bytes || (UINT_PTR)dst < (UINT_PTR)start ||
                (UINT_PTR)start + length < (UINT_PTR)start || offset > length || size > length - offset) {
                hr = MF_E_BUFFERTOOSMALL;
            } else {
                const BYTE *suv = src + (size_t)src_stride * h;
                BYTE *duv = dst + (size_t)pitch * h;
                for (UINT32 y = 0; y < h; y++)
                    memcpy(dst + (size_t)y * pitch, src + (size_t)y * src_stride, w);
                for (UINT32 y = 0; y < uvh; y++)
                    memcpy(duv + (size_t)y * pitch, suv + (size_t)y * src_stride, uv_bytes);
            }
            HRESULT unlocked = b2d->lpVtbl->Unlock2D(b2d);
            if (SUCCEEDED(hr))
                hr = FAILED(unlocked) ? unlocked : buf->lpVtbl->SetCurrentLength(buf, (DWORD)size);
        }
        b2d->lpVtbl->Release(b2d);
    } else {
        BYTE *dst = nullptr;
        DWORD max_len = 0;
        hr = buf->lpVtbl->Lock(buf, &dst, &max_len, nullptr);
        if (SUCCEEDED(hr)) {
            if (!dst || max_len < info->data_size)
                hr = MF_E_BUFFERTOOSMALL;
            else
                memcpy(dst, src, info->data_size);
            HRESULT unlocked = buf->lpVtbl->Unlock(buf);
            if (SUCCEEDED(hr))
                hr = FAILED(unlocked) ? unlocked : buf->lpVtbl->SetCurrentLength(buf, info->data_size);
        }
    }
    buf->lpVtbl->Release(buf);
    if (FAILED(hr)) {
        if (own_sample)
            sample->lpVtbl->Release(sample);
        return hr;
    }
    if (info->flags & MIME_CODEC_FRAME_HAS_PTS)
        sample->lpVtbl->SetSampleTime(sample, info->pts);
    if (info->duration > 0)
        sample->lpVtbl->SetSampleDuration(sample, info->duration);
    if (info->flags & MIME_CODEC_FRAME_KEYFRAME)
        sample->lpVtbl->SetUINT32(sample, &MFSampleExtension_CleanPoint, 1);
    *sample_inout = sample;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE h264_process_output(IMFTransform *iface, DWORD flags, DWORD count,
                                                     MFT_OUTPUT_DATA_BUFFER *buffers, DWORD *status)
{
    (void)flags;
    if (!buffers || !status || count < 1)
        return E_INVALIDARG;
    if (buffers[0].dwStreamID != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    *status = 0;
    buffers[0].dwStatus = 0;
    buffers[0].pEvents = nullptr;
    H264Mft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    if (!m->codec || !m->in_type || !m->out_type) {
        LeaveCriticalSection(&m->lock);
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    }

    MimeCodecFrameInfo info;
    const BYTE *frame_ptr = nullptr;

    if (m->has_pending) {
        info = m->pending_info;
        m->has_pending = FALSE;
        if (!valid_frame(&info, m->out_format)) {
            LeaveCriticalSection(&m->lock);
            return MF_E_INVALIDSTREAMDATA;
        }
        if (!ensure_scratch(&m->scratch, &m->scratch_cap, info.data_size)) {
            m->has_pending = TRUE;
            LeaveCriticalSection(&m->lock);
            return E_OUTOFMEMORY;
        }
        DWORD got = 0;
        if (!DeviceIoControl(m->dev, IOCTL_MIME_CODEC_READ, &m->codec, sizeof(m->codec), m->scratch, info.data_size,
                             &got, nullptr) ||
            got < info.data_size) {
            LeaveCriticalSection(&m->lock);
            return E_FAIL;
        }
        frame_ptr = m->scratch;
    } else {
        DWORD est_w = m->width ? m->width : 1920u;
        DWORD est_h = m->height ? m->height : 1080u;
        DWORD est = (DWORD)sizeof(MimeCodecRecvOut) + video_size(est_w, est_h, m->out_format, 0) + 65536u;
        if (est < 4u * 1024u * 1024u)
            est = 4u * 1024u * 1024u;
        if (est > (DWORD)sizeof(MimeCodecRecvOut) + MIME_CODEC_MAX_FRAME_BYTES)
            est = (DWORD)sizeof(MimeCodecRecvOut) + MIME_CODEC_MAX_FRAME_BYTES;
        if (!ensure_scratch(&m->scratch, &m->scratch_cap, est)) {
            LeaveCriticalSection(&m->lock);
            return E_OUTOFMEMORY;
        }
        DWORD got = 0;
        if (!DeviceIoControl(m->dev, IOCTL_MIME_CODEC_RECV, &m->codec, sizeof(m->codec), m->scratch, m->scratch_cap,
                             &got, nullptr) ||
            got < sizeof(MimeCodecRecvOut)) {
            LeaveCriticalSection(&m->lock);
            return E_FAIL;
        }
        MimeCodecRecvOut *ro = (MimeCodecRecvOut *)m->scratch;
        if (ro->status == MIME_CODEC_RECV_NEED_MORE || ro->status == MIME_CODEC_RECV_EOF) {
            LeaveCriticalSection(&m->lock);
            return MF_E_TRANSFORM_NEED_MORE_INPUT;
        }
        info = ro->info;
        if ((ro->status != MIME_CODEC_RECV_READY && ro->status != MIME_CODEC_RECV_BUFFER_TOO_SMALL) ||
            !valid_frame(&info, m->out_format) || got > m->scratch_cap ||
            (ro->status == MIME_CODEC_RECV_READY && info.data_size > got - sizeof(*ro))) {
            LeaveCriticalSection(&m->lock);
            return MF_E_INVALIDSTREAMDATA;
        }
        if (info.width != m->out_width || info.height != m->out_height) {
            m->width = info.width;
            m->height = info.height;
            m->pending_info = info;
            m->has_pending = TRUE;
            buffers[0].dwStatus = MFT_OUTPUT_DATA_BUFFER_FORMAT_CHANGE;
            LeaveCriticalSection(&m->lock);
            return MF_E_TRANSFORM_STREAM_CHANGE;
        }
        if (ro->status == MIME_CODEC_RECV_BUFFER_TOO_SMALL) {
            if (!ensure_scratch(&m->scratch, &m->scratch_cap, info.data_size)) {
                m->pending_info = info;
                m->has_pending = TRUE;
                LeaveCriticalSection(&m->lock);
                return E_OUTOFMEMORY;
            }
            if (!DeviceIoControl(m->dev, IOCTL_MIME_CODEC_READ, &m->codec, sizeof(m->codec), m->scratch, info.data_size,
                                 &got, nullptr) ||
                got < info.data_size) {
                LeaveCriticalSection(&m->lock);
                return E_FAIL;
            }
            frame_ptr = m->scratch;
        } else {
            frame_ptr = m->scratch + sizeof(MimeCodecRecvOut);
        }
    }

    HRESULT hr = write_video_sample(frame_ptr, &info, m->out_format, &buffers[0].pSample);
    if (hr == MF_E_BUFFERTOOSMALL) {
        /* Preserve the decoded frame so the caller can retry with a larger buffer. */
        m->pending_info = info;
        m->has_pending = TRUE;
    }
    LeaveCriticalSection(&m->lock);
    return hr;
}

static const IMFTransformVtbl g_h264_vtbl = {
    h264_qi,
    h264_addref,
    h264_release,
    h264_get_stream_limits,
    h264_get_stream_count,
    h264_get_stream_ids,
    h264_get_input_stream_info,
    h264_get_output_stream_info,
    h264_get_attributes,
    h264_get_input_stream_attrs,
    h264_get_output_stream_attrs,
    h264_delete_input_stream,
    h264_add_input_streams,
    h264_get_input_available_type,
    h264_get_output_available_type,
    h264_set_input_type,
    h264_set_output_type,
    h264_get_input_current_type,
    h264_get_output_current_type,
    h264_get_input_status,
    h264_get_output_status,
    h264_set_output_bounds,
    h264_process_event,
    h264_process_message,
    h264_process_input,
    h264_process_output,
};

static HRESULT create_h264_mft(REFIID riid, void **out)
{
    H264Mft *m = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*m));
    if (!m)
        return E_OUTOFMEMORY;
    m->iface.lpVtbl = &g_h264_vtbl;
    m->refs = 1;
    m->dev = INVALID_HANDLE_VALUE;
    m->out_subtype = MFVideoFormat_NV12;
    m->out_format = MIME_CODEC_OUT_DEFAULT;
    InitializeCriticalSection(&m->lock);
    HRESULT hr = MFCreateAttributes(&m->attrs, 4);
    if (FAILED(hr)) {
        DeleteCriticalSection(&m->lock);
        HeapFree(GetProcessHeap(), 0, m);
        return hr;
    }
    m->attrs->lpVtbl->SetUINT32(m->attrs, &MF_SA_D3D11_AWARE, 0);
    m->attrs->lpVtbl->SetUINT32(m->attrs, &MF_SA_D3D_AWARE, 0);
    InterlockedIncrement(&g_objects);
    hr = h264_qi(&m->iface, riid, out);
    h264_release(&m->iface);
    return hr;
}

static HRESULT STDMETHODCALLTYPE cf_qi(IClassFactory *iface, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IClassFactory)) {
        *out = iface;
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE cf_addref(IClassFactory *iface)
{
    (void)iface;
    return 2;
}
static ULONG STDMETHODCALLTYPE cf_release(IClassFactory *iface)
{
    (void)iface;
    return 1;
}
static HRESULT STDMETHODCALLTYPE cf_create(IClassFactory *iface, IUnknown *outer, REFIID riid, void **out)
{
    (void)iface;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    return create_h264_mft(riid, out);
}
static HRESULT STDMETHODCALLTYPE cf_lock(IClassFactory *iface, BOOL lock)
{
    (void)iface;
    (void)lock;
    return S_OK;
}

static const IClassFactoryVtbl g_cf_vtbl = {cf_qi, cf_addref, cf_release, cf_create, cf_lock};
static IClassFactory g_cf = {&g_cf_vtbl};

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualCLSID(clsid, &CLSID_CMSH264DecoderMFT))
        return cf_qi(&g_cf, riid, out);
    *out = nullptr;
    return CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI DllCanUnloadNow(void) { return g_objects == 0 ? S_OK : S_FALSE; }

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved)
{
    (void)module;
    (void)reason;
    (void)reserved;
    return TRUE;
}
