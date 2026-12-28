/*
 * audio clients of the render and capture endpoints. each client owns one host
 * stream from mime/audio.h: GetBuffer hands out the ring in place, ReleaseBuffer
 * publishes frames by advancing written, and the host's output callback advances
 * played. a request that would wrap past the ring's end goes through a bounce
 * buffer. event driven clients get their event set once per engine period while
 * running. capture runs the other way: the host advances written as it captures,
 * the program advances played as it releases packets.
 */
#include "mmdevapi_private.h"

#include "../lib/audio/devices.h"

#include <mime/audio.h>

#define PERIOD (REFERENCE_TIME)100000      /* 10 ms, in 100 ns units. */
#define MIN_BUFFER (REFERENCE_TIME)400000  /* 40 ms, room for a guest busy elsewhere. */
#define MAX_BUFFER (REFERENCE_TIME)20000000

#define MAX_SESSION_EVENTS 8

typedef struct CLIENT {
    const IAudioClient3Vtbl *client;
    const IAudioRenderClientVtbl *render;
    const IAudioCaptureClientVtbl *capture_client;
    const IAudioClockVtbl *clock;
    const ISimpleAudioVolumeVtbl *simple;
    const IAudioStreamVolumeVtbl *stream;
    const IAudioSessionControl2Vtbl *session;
    LONG refs;
    SRWLOCK lock;
    BOOL initialized, started;
    DWORD flags;
    WAVEFORMATEXTENSIBLE format;
    UINT32 rate, channels, frame_bytes, buffer_frames, ring_frames;
    ULONG slot;
    MimeAudioHeader *hdr;
    BYTE *ring;
    HANDLE event, thread;
    volatile LONG quit;
    UINT32 pending; /* frames handed out by GetBuffer. */
    BYTE *scratch;
    BOOL bounced;
    BOOL capture;
    BOOL loopback;
    MimeAudioHeader lb_hdr;
    LARGE_INTEGER lb_qpc_start;
    LARGE_INTEGER lb_qpc_freq;
    UINT64 lb_base;
    BOOL chosen; /* the stream stays on the endpoint named by device. */
    GUID device;
    UINT32 mix_rate, mix_channels;
    DWORD mix_mask;
    UINT64 dropped; /* host dropped frames the program was already told of. */
    float master, channel[8];
    BOOL mute;
    WCHAR *display_name, *icon_path;
    GUID grouping;
    IUnknown *session_events[MAX_SESSION_EVENTS];
} CLIENT;

#define FROM(field, This) ((CLIENT *)((BYTE *)(This) - offsetof(CLIENT, field)))

static HANDLE heap(void) { return GetProcessHeap(); }

/* ------------------------------------------------------------------ formats */

typedef struct {
    UINT32 rate, channels, bits;
    BOOL is_float;
} FORMAT;

static BOOL parse_format(const WAVEFORMATEX *f, FORMAT *out)
{
    if (!f)
        return FALSE;
    BOOL is_float;
    if (f->wFormatTag == WAVE_FORMAT_PCM) {
        is_float = FALSE;
    } else if (f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        is_float = TRUE;
    } else if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE && f->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
        const GUID *sub = &((const WAVEFORMATEXTENSIBLE *)f)->SubFormat;
        if (IsEqualGUID(sub, &KSDATAFORMAT_SUBTYPE_PCM))
            is_float = FALSE;
        else if (IsEqualGUID(sub, &KSDATAFORMAT_SUBTYPE_IEEE_FLOAT))
            is_float = TRUE;
        else
            return FALSE;
    } else {
        return FALSE;
    }
    UINT32 bits = f->wBitsPerSample;
    BOOL bits_ok = is_float ? bits == 32 : bits == 16 || bits == 24 || bits == 32;
    if (!bits_ok || f->nChannels < 1 || f->nChannels > 8 || f->nSamplesPerSec < 8000 || f->nSamplesPerSec > 192000 ||
        f->nBlockAlign != f->nChannels * bits / 8)
        return FALSE;
    out->rate = f->nSamplesPerSec;
    out->channels = f->nChannels;
    out->bits = bits;
    out->is_float = is_float;
    return TRUE;
}

static HRESULT alloc_mix_format(CLIENT *c, WAVEFORMATEX **format)
{
    WAVEFORMATEXTENSIBLE *f = MmTaskAlloc(sizeof(*f));
    if (!f)
        return E_OUTOFMEMORY;
    MmMixFormat(f, c->mix_rate, c->mix_channels, c->mix_mask);
    *format = &f->Format;
    return S_OK;
}

/* ------------------------------------------------------------------ the stream */

static void loopback_advance(CLIENT *c)
{
  if (!c->loopback || !c->started || !c->lb_qpc_freq.QuadPart)
    return;
  LARGE_INTEGER now = {};
  QueryPerformanceCounter(&now);
  LONGLONG delta = now.QuadPart - c->lb_qpc_start.QuadPart;
  if (delta < 0)
    delta = 0;
  UINT64 elapsed_frames =
    (UINT64)((double)delta * (double)c->rate / (double)c->lb_qpc_freq.QuadPart);
  UINT64 target = c->lb_base + elapsed_frames;
  UINT64 played = __atomic_load_n(&c->lb_hdr.played, __ATOMIC_ACQUIRE);
  if (target > played + c->ring_frames) {
    c->lb_hdr.underruns++;
    target = played + c->ring_frames;
  }
  __atomic_store_n(&c->lb_hdr.written, target, __ATOMIC_RELEASE);
}

static UINT32 queued_frames(CLIENT *c, UINT32 limit)
{
    loopback_advance(c);
    UINT64 written = __atomic_load_n(&c->hdr->written, __ATOMIC_ACQUIRE);
    UINT64 played = __atomic_load_n(&c->hdr->played, __ATOMIC_ACQUIRE);
    if (written <= played)
        return 0;
    UINT64 queued = written - played;
    return queued > limit ? limit : (UINT32)queued;
}

static UINT32 padding(CLIENT *c)
{
    return queued_frames(c, c->buffer_frames);
}

/* the host lost the device the stream stays on. the ring keeps its pace, so nothing waits forever. */
static BOOL lost(CLIENT *c)
{
    return c->hdr && __atomic_load_n(&c->hdr->lost, __ATOMIC_ACQUIRE);
}

static void apply_volume(CLIENT *c)
{
    float level = 0;
    for (UINT32 i = 0; i < c->channels; i++)
        level = c->channel[i] > level ? c->channel[i] : level;
    level = c->mute ? 0 : level * c->master;
    __atomic_store_n(&c->hdr->volume, (UINT32)(level * 65536.0f + 0.5f), __ATOMIC_RELAXED);
}

/* the periods are kept by the multimedia time api set that kernel32 hosts. */
static void period(const char *name)
{
    HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    UINT(WINAPI * function)(UINT) = kernel32 ? (UINT(WINAPI *)(UINT))GetProcAddress(kernel32, name) : nullptr;
    if (function)
        function(1);
}

/* a period is 10 ms, which a process that never asked for a finer clock would get every 15.6 ms. */
static DWORD WINAPI event_thread(void *arg)
{
    CLIENT *c = arg;
    period("timeBeginPeriod");
    while (!c->quit) {
        Sleep((DWORD)(PERIOD / 10000));
        if (c->started && c->event)
            SetEvent(c->event);
    }
    period("timeEndPeriod");
    return 0;
}

static HRESULT initialize(CLIENT *c, AUDCLNT_SHAREMODE mode, DWORD flags, REFERENCE_TIME duration,
                          const WAVEFORMATEX *format, LPCGUID session)
{
    FORMAT f;
    if (!format)
        return E_POINTER;
    if (mode != AUDCLNT_SHAREMODE_SHARED && mode != AUDCLNT_SHAREMODE_EXCLUSIVE)
        return E_INVALIDARG;
    if (flags & AUDCLNT_STREAMFLAGS_LOOPBACK) {
        if (c->capture)
            return AUDCLNT_E_WRONG_ENDPOINT_TYPE;
        if (mode != AUDCLNT_SHAREMODE_SHARED)
            return E_INVALIDARG;
    }
    if (!parse_format(format, &f))
        return AUDCLNT_E_UNSUPPORTED_FORMAT;
    AcquireSRWLockExclusive(&c->lock);
    if (c->initialized) {
        ReleaseSRWLockExclusive(&c->lock);
        return AUDCLNT_E_ALREADY_INITIALIZED;
    }
    UINT32 frame_bytes = f.channels * f.bits / 8;
    UINT32 ring_frames = (MIME_AUDIO_STREAM_SIZE - MIME_AUDIO_HEADER_SIZE) / frame_bytes;
    if (duration < MIN_BUFFER)
        duration = MIN_BUFFER;
    if (duration > MAX_BUFFER)
        duration = MAX_BUFFER;
    UINT64 frames = (UINT64)duration * f.rate / 10000000;
    if (frames > ring_frames)
        frames = ring_frames;

    if (flags & AUDCLNT_STREAMFLAGS_LOOPBACK) {
        BYTE *lb_ring = HeapAlloc(heap(), HEAP_ZERO_MEMORY,
                                  (SIZE_T)ring_frames * frame_bytes);
        if (!lb_ring) {
            ReleaseSRWLockExclusive(&c->lock);
            return E_OUTOFMEMORY;
        }
        memset(&c->lb_hdr, 0, sizeof(c->lb_hdr));
        c->lb_hdr.rate = f.rate;
        c->lb_hdr.channels = f.channels;
        c->lb_hdr.bits = f.bits;
        c->lb_hdr.is_float = f.is_float;
        c->lb_hdr.frames = ring_frames;
        c->lb_hdr.volume = 65536;
        c->lb_hdr.capture = 1;
        QueryPerformanceFrequency(&c->lb_qpc_freq);
        c->hdr = &c->lb_hdr;
        c->ring = lb_ring;
        c->loopback = TRUE;
        c->flags = flags;
        c->rate = f.rate;
        c->channels = f.channels;
        c->frame_bytes = frame_bytes;
        c->ring_frames = ring_frames;
        c->buffer_frames = (UINT32)frames;
        memcpy(&c->format, format,
               format->wFormatTag == WAVE_FORMAT_EXTENSIBLE
                 ? sizeof(WAVEFORMATEXTENSIBLE)
                 : sizeof(WAVEFORMATEX));
        c->initialized = TRUE;
        ReleaseSRWLockExclusive(&c->lock);
        return S_OK;
    }

    UINT32 host = 0;
    if (c->chosen && !MimeAudioEndpointHost(c->capture, &c->device, &host)) {
        ReleaseSRWLockExclusive(&c->lock);
        return AUDCLNT_E_DEVICE_INVALIDATED;
    }
    PVOID base;
    ULONG slot;
    NTSTATUS status = NtGdiMimeAudioCreate(&base, &slot);
    if (NT_SUCCESS(status)) {
        MimeAudioHeader *h = base;
        h->rate = f.rate;
        h->channels = f.channels;
        h->bits = f.bits;
        h->is_float = f.is_float;
        h->frames = ring_frames;
        h->volume = 65536;
        h->capture = c->capture;
        h->device = host;
        status = NtGdiMimeAudioControl(slot, MIME_AUDIO_OPEN);
        if (!NT_SUCCESS(status))
            NtGdiMimeAudioControl(slot, MIME_AUDIO_CLOSE);
        else {
            c->hdr = h;
            c->ring = (BYTE *)base + MIME_AUDIO_HEADER_SIZE;
        }
    }
    if (!NT_SUCCESS(status)) {
        ReleaseSRWLockExclusive(&c->lock);
        if (c->capture || status == STATUS_NO_SUCH_DEVICE)
            return AUDCLNT_E_DEVICE_INVALIDATED;
        return status == STATUS_NOT_SUPPORTED ? AUDCLNT_E_UNSUPPORTED_FORMAT : AUDCLNT_E_SERVICE_NOT_RUNNING;
    }
    c->slot = slot;
    c->flags = flags;
    c->rate = f.rate;
    c->channels = f.channels;
    c->frame_bytes = frame_bytes;
    c->ring_frames = ring_frames;
    c->buffer_frames = (UINT32)frames;
    memcpy(&c->format, format, format->wFormatTag == WAVE_FORMAT_EXTENSIBLE ? sizeof(WAVEFORMATEXTENSIBLE) : sizeof(WAVEFORMATEX));
    if (session)
        c->grouping = *session;
    c->initialized = TRUE;
    ReleaseSRWLockExclusive(&c->lock);
    return S_OK;
}

/* ------------------------------------------------------------------ IAudioClient3 */

static HRESULT STDMETHODCALLTYPE client_query(void *This, REFIID riid, void **object);

static ULONG STDMETHODCALLTYPE client_add_ref(void *This)
{
    return (ULONG)InterlockedIncrement(&FROM(client, This)->refs);
}

static ULONG STDMETHODCALLTYPE client_release(void *This)
{
    CLIENT *c = FROM(client, This);
    LONG refs = InterlockedDecrement(&c->refs);
    if (refs)
        return (ULONG)refs;
    if (c->thread) {
        c->quit = 1;
        WaitForSingleObject(c->thread, INFINITE);
        CloseHandle(c->thread);
    }
    if (c->initialized) {
        if (c->loopback)
            HeapFree(heap(), 0, c->ring);
        else
            NtGdiMimeAudioControl(c->slot, MIME_AUDIO_CLOSE);
    }
    for (int i = 0; i < MAX_SESSION_EVENTS; i++) {
        IUnknown *sink = c->session_events[i];
        if (sink) {
            c->session_events[i] = nullptr;
            sink->lpVtbl->Release(sink);
        }
    }
    if (c->scratch)
        HeapFree(heap(), 0, c->scratch);
    if (c->display_name)
        HeapFree(heap(), 0, c->display_name);
    if (c->icon_path)
        HeapFree(heap(), 0, c->icon_path);
    HeapFree(heap(), 0, c);
    return 0;
}

static HRESULT STDMETHODCALLTYPE client_initialize(void *This, AUDCLNT_SHAREMODE mode, DWORD flags,
                                                   REFERENCE_TIME duration, REFERENCE_TIME period,
                                                   const WAVEFORMATEX *format, LPCGUID session)
{
    return initialize(FROM(client, This), mode, flags, duration, format, session);
}

static HRESULT STDMETHODCALLTYPE client_buffer_size(void *This, UINT32 *frames)
{
    CLIENT *c = FROM(client, This);
    if (!frames)
        return E_POINTER;
    if (!c->initialized)
        return AUDCLNT_E_NOT_INITIALIZED;
    *frames = c->buffer_frames;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE client_latency(void *This, REFERENCE_TIME *latency)
{
    CLIENT *c = FROM(client, This);
    if (!latency)
        return E_POINTER;
    if (!c->initialized)
        return AUDCLNT_E_NOT_INITIALIZED;
    *latency = PERIOD;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE client_padding(void *This, UINT32 *frames)
{
    CLIENT *c = FROM(client, This);
    if (!frames)
        return E_POINTER;
    HRESULT hr = S_OK;
    AcquireSRWLockExclusive(&c->lock);
    if (!c->initialized)
        hr = AUDCLNT_E_NOT_INITIALIZED;
    else if (lost(c))
        hr = AUDCLNT_E_DEVICE_INVALIDATED;
    else
        *frames = padding(c);
    ReleaseSRWLockExclusive(&c->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE client_is_supported(void *This, AUDCLNT_SHAREMODE mode, const WAVEFORMATEX *format,
                                                     WAVEFORMATEX **closest)
{
    FORMAT f;
    if (closest)
        *closest = nullptr;
    if (!format || (mode == AUDCLNT_SHAREMODE_SHARED && !closest))
        return E_POINTER;
    if (mode != AUDCLNT_SHAREMODE_SHARED && mode != AUDCLNT_SHAREMODE_EXCLUSIVE)
        return E_INVALIDARG;
    /* core audio converts any of the formats the host accepts. */
    if (parse_format(format, &f))
        return S_OK;
    if (mode == AUDCLNT_SHAREMODE_EXCLUSIVE)
        return AUDCLNT_E_UNSUPPORTED_FORMAT;
    HRESULT hr = alloc_mix_format(FROM(client, This), closest);
    return FAILED(hr) ? hr : S_FALSE;
}

static HRESULT STDMETHODCALLTYPE client_mix_format(void *This, WAVEFORMATEX **format)
{
    if (!format)
        return E_POINTER;
    return alloc_mix_format(FROM(client, This), format);
}

static HRESULT STDMETHODCALLTYPE client_period(void *This, REFERENCE_TIME *default_period, REFERENCE_TIME *minimum)
{
    if (!default_period && !minimum)
        return E_POINTER;
    if (default_period)
        *default_period = PERIOD;
    if (minimum)
        *minimum = PERIOD;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE client_start(void *This)
{
    CLIENT *c = FROM(client, This);
    HRESULT hr = S_OK;
    AcquireSRWLockExclusive(&c->lock);
    if (!c->initialized)
        hr = AUDCLNT_E_NOT_INITIALIZED;
    else if (c->started)
        hr = AUDCLNT_E_NOT_STOPPED;
    else if ((c->flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK) && !c->event)
        hr = AUDCLNT_E_EVENTHANDLE_NOT_SET;
    else if (c->loopback) {
        QueryPerformanceCounter(&c->lb_qpc_start);
        c->lb_base = __atomic_load_n(&c->lb_hdr.written, __ATOMIC_ACQUIRE);
    }
    else if (lost(c) || !NT_SUCCESS(NtGdiMimeAudioControl(c->slot, MIME_AUDIO_START)))
        hr = AUDCLNT_E_DEVICE_INVALIDATED;
    if (SUCCEEDED(hr)) {
        c->started = TRUE;
        if (c->event && !c->thread)
            c->thread = CreateThread(nullptr, 0, event_thread, c, 0, nullptr);
        if (c->event)
            SetEvent(c->event);
    }
    ReleaseSRWLockExclusive(&c->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE client_stop(void *This)
{
    CLIENT *c = FROM(client, This);
    HRESULT hr = S_OK;
    AcquireSRWLockExclusive(&c->lock);
    if (!c->initialized)
        hr = AUDCLNT_E_NOT_INITIALIZED;
    else if (!c->started)
        hr = S_FALSE;
    else {
        if (c->loopback)
            loopback_advance(c);
        else
            NtGdiMimeAudioControl(c->slot, MIME_AUDIO_STOP);
        c->started = FALSE;
    }
    ReleaseSRWLockExclusive(&c->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE client_reset(void *This)
{
    CLIENT *c = FROM(client, This);
    HRESULT hr = S_OK;
    AcquireSRWLockExclusive(&c->lock);
    if (!c->initialized)
        hr = AUDCLNT_E_NOT_INITIALIZED;
    else if (c->started)
        hr = AUDCLNT_E_NOT_STOPPED;
    else if (c->pending)
        hr = ((HRESULT)0x8889000B); /* AUDCLNT_E_BUFFER_OPERATION_PENDING */
    else if (c->capture || c->loopback)
        __atomic_store_n(&c->hdr->played, __atomic_load_n(&c->hdr->written, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
    else
        __atomic_store_n(&c->hdr->written, __atomic_load_n(&c->hdr->played, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
    ReleaseSRWLockExclusive(&c->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE client_set_event(void *This, HANDLE event)
{
    CLIENT *c = FROM(client, This);
    if (!event)
        return E_INVALIDARG;
    if (!c->initialized)
        return AUDCLNT_E_NOT_INITIALIZED;
    if (!(c->flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK))
        return AUDCLNT_E_EVENTHANDLE_NOT_EXPECTED;
    c->event = event;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE client_get_service(void *This, REFIID iid, void **object)
{
    CLIENT *c = FROM(client, This);
    if (!iid || !object)
        return E_POINTER;
    *object = nullptr;
    if (!c->initialized)
        return AUDCLNT_E_NOT_INITIALIZED;
    if (IsEqualGUID(iid, &IID_IAudioRenderClient))
        *object = (c->capture || c->loopback) ? nullptr : &c->render;
    else if (IsEqualGUID(iid, &IID_IAudioCaptureClient))
        *object = (c->capture || c->loopback) ? &c->capture_client : nullptr;
    else if (IsEqualGUID(iid, &IID_IAudioClock))
        *object = &c->clock;
    else if (IsEqualGUID(iid, &IID_ISimpleAudioVolume))
        *object = &c->simple;
    else if (IsEqualGUID(iid, &IID_IAudioStreamVolume))
        *object = &c->stream;
    else if (IsEqualGUID(iid, &IID_IAudioSessionControl) || IsEqualGUID(iid, &IID_IAudioSessionControl2))
        *object = &c->session;
    else
        return E_NOINTERFACE;
    if (!*object)
        return AUDCLNT_E_WRONG_ENDPOINT_TYPE;
    client_add_ref(This);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE client_offload(void *This, int category, BOOL *capable)
{
    if (!capable)
        return E_POINTER;
    *capable = FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE client_properties(void *This, const void *properties)
{
    if (!properties)
        return E_POINTER;
    return FROM(client, This)->initialized ? AUDCLNT_E_ALREADY_INITIALIZED : S_OK;
}

static HRESULT STDMETHODCALLTYPE client_size_limits(void *This, const WAVEFORMATEX *format, BOOL event_driven,
                                                    REFERENCE_TIME *minimum, REFERENCE_TIME *maximum)
{
    FORMAT f;
    if (!format || !minimum || !maximum)
        return E_POINTER;
    if (!parse_format(format, &f))
        return AUDCLNT_E_UNSUPPORTED_FORMAT;
    *minimum = MIN_BUFFER;
    *maximum = MAX_BUFFER;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE client_engine_period(void *This, const WAVEFORMATEX *format, UINT32 *default_period,
                                                      UINT32 *fundamental, UINT32 *minimum, UINT32 *maximum)
{
    FORMAT f;
    if (!format || !default_period || !fundamental || !minimum || !maximum)
        return E_POINTER;
    if (!parse_format(format, &f))
        return AUDCLNT_E_UNSUPPORTED_FORMAT;
    *default_period = *fundamental = *minimum = *maximum = (UINT32)(f.rate * PERIOD / 10000000);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE client_current_period(void *This, WAVEFORMATEX **format, UINT32 *period)
{
    if (!format || !period)
        return E_POINTER;
    HRESULT hr = alloc_mix_format(FROM(client, This), format);
    if (SUCCEEDED(hr))
        *period = (UINT32)((*format)->nSamplesPerSec * PERIOD / 10000000);
    return hr;
}

static HRESULT STDMETHODCALLTYPE client_init_shared(void *This, DWORD flags, UINT32 period, const WAVEFORMATEX *format,
                                                    LPCGUID session)
{
    return initialize(FROM(client, This), AUDCLNT_SHAREMODE_SHARED, flags, 0, format, session);
}

static const IAudioClient3Vtbl client_vtbl = {
    client_query,          client_add_ref,       client_release,       client_initialize,  client_buffer_size,
    client_latency,        client_padding,       client_is_supported,  client_mix_format,  client_period,
    client_start,          client_stop,          client_reset,         client_set_event,   client_get_service,
    client_offload,        client_properties,    client_size_limits,   client_engine_period,
    client_current_period, client_init_shared,
};

/* ------------------------------------------------------------------ IAudioRenderClient */

static HRESULT STDMETHODCALLTYPE render_query(void *This, REFIID riid, void **object)
{
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IAudioRenderClient)) {
        *object = This;
        client_add_ref(&FROM(render, This)->client);
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE render_add_ref(void *This) { return client_add_ref(&FROM(render, This)->client); }
static ULONG STDMETHODCALLTYPE render_release(void *This) { return client_release(&FROM(render, This)->client); }

/* copies or clears frames at a ring position, wrapping at its end. */
static void ring_write(CLIENT *c, UINT64 at, const BYTE *src, UINT32 frames)
{
    UINT32 start = (UINT32)(at % c->ring_frames);
    UINT32 first = c->ring_frames - start < frames ? c->ring_frames - start : frames;
    BYTE *dst = c->ring + (SIZE_T)start * c->frame_bytes;
    SIZE_T a = (SIZE_T)first * c->frame_bytes, b = (SIZE_T)(frames - first) * c->frame_bytes;
    if (src) {
        memcpy(dst, src, a);
        memcpy(c->ring, src + a, b);
    } else {
        memset(dst, 0, a);
        memset(c->ring, 0, b);
    }
}

/* GetBuffer and ReleaseBuffer each hold the reset lock. The pending count
 * protects the outstanding region while the caller writes without the lock. */
static HRESULT render_get_locked(CLIENT *c, UINT32 frames, BYTE **data)
{
    if (!c->initialized)
        return AUDCLNT_E_NOT_INITIALIZED;
    if (c->pending)
        return AUDCLNT_E_OUT_OF_ORDER;
    if (lost(c))
        return AUDCLNT_E_DEVICE_INVALIDATED;
    if (!frames)
        return S_OK;
    if (frames > c->buffer_frames - padding(c))
        return AUDCLNT_E_BUFFER_TOO_LARGE;
    UINT64 written = __atomic_load_n(&c->hdr->written, __ATOMIC_ACQUIRE);
    UINT32 start = (UINT32)(written % c->ring_frames);
    BOOL bounced = frames > c->ring_frames - start;
    if (bounced) {
        if (!c->scratch)
            c->scratch = HeapAlloc(heap(), 0, (SIZE_T)c->buffer_frames * c->frame_bytes);
        if (!c->scratch)
            return E_OUTOFMEMORY;
        *data = c->scratch;
    } else {
        *data = c->ring + (SIZE_T)start * c->frame_bytes;
    }
    c->bounced = bounced;
    c->pending = frames;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE render_get_buffer(void *This, UINT32 frames, BYTE **data)
{
    CLIENT *c = FROM(render, This);
    if (!data)
        return E_POINTER;
    *data = nullptr;
    AcquireSRWLockExclusive(&c->lock);
    HRESULT hr = render_get_locked(c, frames, data);
    ReleaseSRWLockExclusive(&c->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE render_release_buffer(void *This, UINT32 frames, DWORD flags)
{
    CLIENT *c = FROM(render, This);
    HRESULT hr = S_OK;
    AcquireSRWLockExclusive(&c->lock);
    if (!c->initialized)
        hr = AUDCLNT_E_NOT_INITIALIZED;
    else if (!c->pending)
        hr = frames ? AUDCLNT_E_OUT_OF_ORDER : S_OK;
    else if (frames > c->pending)
        hr = AUDCLNT_E_INVALID_SIZE;
    else {
        if (lost(c)) {
            hr = AUDCLNT_E_DEVICE_INVALIDATED;
        } else if (frames) {
            UINT64 written = __atomic_load_n(&c->hdr->written, __ATOMIC_ACQUIRE);
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT)
                ring_write(c, written, nullptr, frames);
            else if (c->bounced)
                ring_write(c, written, c->scratch, frames);
            __atomic_store_n(&c->hdr->written, written + frames, __ATOMIC_RELEASE);
        }
        c->pending = 0;
        c->bounced = FALSE;
    }
    ReleaseSRWLockExclusive(&c->lock);
    return hr;
}

static const IAudioRenderClientVtbl render_vtbl = {
    render_query, render_add_ref, render_release, render_get_buffer, render_release_buffer,
};

/* ------------------------------------------------------------------ IAudioCaptureClient */

static HRESULT STDMETHODCALLTYPE capture_query(void *This, REFIID riid, void **object)
{
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IAudioCaptureClient)) {
        *object = This;
        client_add_ref(&FROM(capture_client, This)->client);
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE capture_add_ref(void *This) { return client_add_ref(&FROM(capture_client, This)->client); }
static ULONG STDMETHODCALLTYPE capture_release(void *This) { return client_release(&FROM(capture_client, This)->client); }

/* a packet is one engine period, nothing is offered until that many frames have come. */
static UINT32 packet_frames(CLIENT *c)
{
    return (UINT32)((UINT64)c->rate * PERIOD / 10000000);
}

static UINT32 waiting(CLIENT *c)
{
    return queued_frames(c, c->ring_frames);
}

static HRESULT STDMETHODCALLTYPE capture_get_buffer(void *This, BYTE **data, UINT32 *frames, DWORD *flags,
                                                    UINT64 *device_position, UINT64 *qpc_position)
{
    CLIENT *c = FROM(capture_client, This);
    if (!data || !frames || !flags)
        return E_POINTER;
    *data = nullptr;
    *frames = 0;
    *flags = 0;
    if (c->pending)
        return AUDCLNT_E_OUT_OF_ORDER;
    if (lost(c))
        return AUDCLNT_E_DEVICE_INVALIDATED;
    UINT32 packet = packet_frames(c);
    if (waiting(c) < packet)
        return AUDCLNT_S_BUFFER_EMPTY;
    UINT64 played = __atomic_load_n(&c->hdr->played, __ATOMIC_ACQUIRE);
    UINT32 start = (UINT32)(played % c->ring_frames);
    c->bounced = start + packet > c->ring_frames;
    if (c->bounced) {
        if (!c->scratch)
            c->scratch = HeapAlloc(heap(), 0, (SIZE_T)packet * c->frame_bytes);
        if (!c->scratch)
            return E_OUTOFMEMORY;
        UINT32 first = c->ring_frames - start;
        memcpy(c->scratch, c->ring + (SIZE_T)start * c->frame_bytes, (SIZE_T)first * c->frame_bytes);
        memcpy(c->scratch + (SIZE_T)first * c->frame_bytes, c->ring, (SIZE_T)(packet - first) * c->frame_bytes);
        *data = c->scratch;
    } else {
        *data = c->ring + (SIZE_T)start * c->frame_bytes;
    }
    /* frames the host dropped are reported once, as a discontinuity. */
    UINT64 dropped = __atomic_load_n(&c->hdr->underruns, __ATOMIC_RELAXED);
    if (dropped != c->dropped) {
        c->dropped = dropped;
        *flags |= AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY;
    }
    if (c->loopback)
        *flags |= AUDCLNT_BUFFERFLAGS_SILENT;
    *frames = packet;
    if (device_position)
        *device_position = played;
    if (qpc_position) {
        LARGE_INTEGER now, frequency;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&frequency);
        *qpc_position = (UINT64)((double)now.QuadPart * 10000000.0 / (double)frequency.QuadPart);
    }
    c->pending = packet;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE capture_release_buffer(void *This, UINT32 frames)
{
    CLIENT *c = FROM(capture_client, This);
    if (!c->pending)
        return frames ? AUDCLNT_E_OUT_OF_ORDER : S_OK;
    if (frames && frames != c->pending)
        return AUDCLNT_E_INVALID_SIZE;
    if (frames) {
        UINT64 played = __atomic_load_n(&c->hdr->played, __ATOMIC_ACQUIRE);
        __atomic_store_n(&c->hdr->played, played + frames, __ATOMIC_RELEASE);
    }
    c->pending = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE capture_next_packet(void *This, UINT32 *frames)
{
    CLIENT *c = FROM(capture_client, This);
    if (!frames)
        return E_POINTER;
    UINT32 packet = packet_frames(c);
    *frames = waiting(c) >= packet ? packet : 0;
    return S_OK;
}

static const IAudioCaptureClientVtbl capture_vtbl = {
    capture_query, capture_add_ref, capture_release, capture_get_buffer, capture_release_buffer, capture_next_packet,
};

/* ------------------------------------------------------------------ IAudioClock */

static HRESULT STDMETHODCALLTYPE clock_query(void *This, REFIID riid, void **object)
{
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IAudioClock)) {
        *object = This;
        client_add_ref(&FROM(clock, This)->client);
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE clock_add_ref(void *This) { return client_add_ref(&FROM(clock, This)->client); }
static ULONG STDMETHODCALLTYPE clock_release(void *This) { return client_release(&FROM(clock, This)->client); }

/* positions count frames, so the frequency is the frame rate. */
static HRESULT STDMETHODCALLTYPE clock_frequency(void *This, UINT64 *frequency)
{
    if (!frequency)
        return E_POINTER;
    *frequency = FROM(clock, This)->rate;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE clock_position(void *This, UINT64 *position, UINT64 *qpc)
{
    CLIENT *c = FROM(clock, This);
    if (!position)
        return E_POINTER;
    loopback_advance(c);
    *position = __atomic_load_n((c->capture || c->loopback) ? &c->hdr->written : &c->hdr->played, __ATOMIC_ACQUIRE);
    if (qpc) {
        LARGE_INTEGER now, frequency;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&frequency);
        *qpc = (UINT64)((double)now.QuadPart * 10000000.0 / (double)frequency.QuadPart);
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE clock_characteristics(void *This, DWORD *characteristics)
{
    if (!characteristics)
        return E_POINTER;
    *characteristics = 0;
    return S_OK;
}

static const IAudioClockVtbl clock_vtbl = {
    clock_query, clock_add_ref, clock_release, clock_frequency, clock_position, clock_characteristics,
};

/* ------------------------------------------------------------------ volumes */

static HRESULT STDMETHODCALLTYPE simple_query(void *This, REFIID riid, void **object)
{
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_ISimpleAudioVolume)) {
        *object = This;
        client_add_ref(&FROM(simple, This)->client);
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE simple_add_ref(void *This) { return client_add_ref(&FROM(simple, This)->client); }
static ULONG STDMETHODCALLTYPE simple_release(void *This) { return client_release(&FROM(simple, This)->client); }

static HRESULT STDMETHODCALLTYPE simple_set_master(void *This, float level, LPCGUID context)
{
    CLIENT *c = FROM(simple, This);
    if (!(level >= 0.0f && level <= 1.0f))
        return E_INVALIDARG;
    c->master = level;
    apply_volume(c);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE simple_get_master(void *This, float *level)
{
    if (!level)
        return E_POINTER;
    *level = FROM(simple, This)->master;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE simple_set_mute(void *This, BOOL mute, LPCGUID context)
{
    CLIENT *c = FROM(simple, This);
    c->mute = mute != FALSE;
    apply_volume(c);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE simple_get_mute(void *This, BOOL *mute)
{
    if (!mute)
        return E_POINTER;
    *mute = FROM(simple, This)->mute;
    return S_OK;
}

static const ISimpleAudioVolumeVtbl simple_vtbl = {
    simple_query, simple_add_ref, simple_release, simple_set_master, simple_get_master, simple_set_mute, simple_get_mute,
};

static HRESULT STDMETHODCALLTYPE stream_query(void *This, REFIID riid, void **object)
{
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IAudioStreamVolume)) {
        *object = This;
        client_add_ref(&FROM(stream, This)->client);
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE stream_add_ref(void *This) { return client_add_ref(&FROM(stream, This)->client); }
static ULONG STDMETHODCALLTYPE stream_release(void *This) { return client_release(&FROM(stream, This)->client); }

static HRESULT STDMETHODCALLTYPE stream_count(void *This, UINT32 *count)
{
    if (!count)
        return E_POINTER;
    *count = FROM(stream, This)->channels;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_set(void *This, UINT32 index, float level)
{
    CLIENT *c = FROM(stream, This);
    if (index >= c->channels || !(level >= 0.0f && level <= 1.0f))
        return E_INVALIDARG;
    c->channel[index] = level;
    apply_volume(c);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_get(void *This, UINT32 index, float *level)
{
    CLIENT *c = FROM(stream, This);
    if (!level)
        return E_POINTER;
    if (index >= c->channels)
        return E_INVALIDARG;
    *level = c->channel[index];
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_set_all(void *This, UINT32 count, const float *levels)
{
    CLIENT *c = FROM(stream, This);
    if (!levels)
        return E_POINTER;
    if (count != c->channels)
        return E_INVALIDARG;
    for (UINT32 i = 0; i < count; i++)
        if (!(levels[i] >= 0.0f && levels[i] <= 1.0f))
            return E_INVALIDARG;
    memcpy(c->channel, levels, count * sizeof(float));
    apply_volume(c);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_get_all(void *This, UINT32 count, float *levels)
{
    CLIENT *c = FROM(stream, This);
    if (!levels)
        return E_POINTER;
    if (count != c->channels)
        return E_INVALIDARG;
    memcpy(levels, c->channel, count * sizeof(float));
    return S_OK;
}

static const IAudioStreamVolumeVtbl stream_vtbl = {
    stream_query, stream_add_ref, stream_release, stream_count, stream_set, stream_get, stream_set_all, stream_get_all,
};

/* ------------------------------------------------------------------ session control */

static HRESULT copy_task_string(const WCHAR *src, LPWSTR *out)
{
    if (!out)
        return E_POINTER;
    const WCHAR *s = src ? src : L"";
    SIZE_T bytes = (wcslen(s) + 1) * sizeof(WCHAR);
    WCHAR *copy = MmTaskAlloc(bytes);
    if (!copy) {
        *out = nullptr;
        return E_OUTOFMEMORY;
    }
    memcpy(copy, s, bytes);
    *out = copy;
    return S_OK;
}

static HRESULT store_heap_string(WCHAR **dst, LPCWSTR src)
{
    if (!src)
        return E_POINTER;
    SIZE_T bytes = (wcslen(src) + 1) * sizeof(WCHAR);
    WCHAR *copy = HeapAlloc(heap(), 0, bytes);
    if (!copy)
        return E_OUTOFMEMORY;
    memcpy(copy, src, bytes);
    if (*dst)
        HeapFree(heap(), 0, *dst);
    *dst = copy;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE session_query(void *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IAudioSessionControl) ||
        IsEqualGUID(riid, &IID_IAudioSessionControl2)) {
        *object = This;
        client_add_ref(&FROM(session, This)->client);
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE session_add_ref(void *This) { return client_add_ref(&FROM(session, This)->client); }
static ULONG STDMETHODCALLTYPE session_release(void *This) { return client_release(&FROM(session, This)->client); }

static HRESULT STDMETHODCALLTYPE session_get_state(void *This, int *state)
{
    if (!state)
        return E_POINTER;
    CLIENT *c = FROM(session, This);
    AcquireSRWLockShared(&c->lock);
    *state = c->started ? 1 : 0;
    ReleaseSRWLockShared(&c->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE session_get_display_name(void *This, LPWSTR *name)
{
    CLIENT *c = FROM(session, This);
    AcquireSRWLockShared(&c->lock);
    HRESULT hr = copy_task_string(c->display_name, name);
    ReleaseSRWLockShared(&c->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE session_set_display_name(void *This, LPCWSTR value, LPCGUID context)
{
    CLIENT *c = FROM(session, This);
    AcquireSRWLockExclusive(&c->lock);
    HRESULT hr = store_heap_string(&c->display_name, value);
    ReleaseSRWLockExclusive(&c->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE session_get_icon_path(void *This, LPWSTR *path)
{
    CLIENT *c = FROM(session, This);
    AcquireSRWLockShared(&c->lock);
    HRESULT hr = copy_task_string(c->icon_path, path);
    ReleaseSRWLockShared(&c->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE session_set_icon_path(void *This, LPCWSTR value, LPCGUID context)
{
    CLIENT *c = FROM(session, This);
    AcquireSRWLockExclusive(&c->lock);
    HRESULT hr = store_heap_string(&c->icon_path, value);
    ReleaseSRWLockExclusive(&c->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE session_get_grouping(void *This, GUID *param)
{
    if (!param)
        return E_POINTER;
    CLIENT *c = FROM(session, This);
    AcquireSRWLockShared(&c->lock);
    *param = c->grouping;
    ReleaseSRWLockShared(&c->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE session_set_grouping(void *This, LPCGUID override, LPCGUID context)
{
    if (!override)
        return E_POINTER;
    CLIENT *c = FROM(session, This);
    AcquireSRWLockExclusive(&c->lock);
    c->grouping = *override;
    ReleaseSRWLockExclusive(&c->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE session_register(void *This, void *notifications)
{
    if (!notifications)
        return E_POINTER;
    CLIENT *c = FROM(session, This);
    IUnknown *sink = notifications;
    /* COM callbacks may reenter the client. Balance the speculative reference outside the lock. */
    sink->lpVtbl->AddRef(sink);
    int slot = -1;
    AcquireSRWLockExclusive(&c->lock);
    for (int i = 0; i < MAX_SESSION_EVENTS; i++) {
        if (c->session_events[i] == sink) {
            ReleaseSRWLockExclusive(&c->lock);
            sink->lpVtbl->Release(sink);
            return S_OK;
        }
        if (!c->session_events[i] && slot < 0)
            slot = i;
    }
    if (slot >= 0)
        c->session_events[slot] = sink;
    ReleaseSRWLockExclusive(&c->lock);
    if (slot < 0) {
        sink->lpVtbl->Release(sink);
        return E_OUTOFMEMORY;
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE session_unregister(void *This, void *notifications)
{
    if (!notifications)
        return E_POINTER;
    CLIENT *c = FROM(session, This);
    IUnknown *sink = notifications;
    AcquireSRWLockExclusive(&c->lock);
    for (int i = 0; i < MAX_SESSION_EVENTS; i++) {
        if (c->session_events[i] == sink) {
            c->session_events[i] = nullptr;
            ReleaseSRWLockExclusive(&c->lock);
            sink->lpVtbl->Release(sink);
            return S_OK;
        }
    }
    ReleaseSRWLockExclusive(&c->lock);
    return E_INVALIDARG;
}

static HRESULT STDMETHODCALLTYPE session_get_id(void *This, LPWSTR *id)
{
    return copy_task_string(L"", id);
}

static HRESULT STDMETHODCALLTYPE session_get_instance_id(void *This, LPWSTR *id)
{
    return copy_task_string(L"", id);
}

static HRESULT STDMETHODCALLTYPE session_get_pid(void *This, DWORD *pid)
{
    if (!pid)
        return E_POINTER;
    *pid = GetCurrentProcessId();
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE session_is_system(void *This) { return S_FALSE; }

static HRESULT STDMETHODCALLTYPE session_set_ducking(void *This, BOOL opt_out) { return S_OK; }

static const IAudioSessionControl2Vtbl session_vtbl = {
    session_query,        session_add_ref,         session_release,       session_get_state,
    session_get_display_name, session_set_display_name, session_get_icon_path, session_set_icon_path,
    session_get_grouping, session_set_grouping,    session_register,      session_unregister,
    session_get_id,       session_get_instance_id, session_get_pid,       session_is_system,
    session_set_ducking,
};

/* ------------------------------------------------------------------ creation */

static HRESULT STDMETHODCALLTYPE client_query(void *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IAudioClient) ||
        IsEqualGUID(riid, &IID_IAudioClient2) || IsEqualGUID(riid, &IID_IAudioClient3)) {
        *object = This;
        client_add_ref(This);
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

HRESULT MmCreateAudioClient(BOOL capture, const GUID *device, UINT32 rate, UINT32 channels, DWORD mask, void **object)
{
    CLIENT *c = HeapAlloc(heap(), HEAP_ZERO_MEMORY, sizeof(CLIENT));
    if (!c)
        return E_OUTOFMEMORY;
    c->client = &client_vtbl;
    c->render = &render_vtbl;
    c->capture_client = &capture_vtbl;
    c->capture = capture != FALSE;
    c->chosen = device != nullptr;
    if (device)
        c->device = *device;
    c->mix_rate = rate;
    c->mix_channels = channels;
    c->mix_mask = mask;
    c->clock = &clock_vtbl;
    c->simple = &simple_vtbl;
    c->stream = &stream_vtbl;
    c->session = &session_vtbl;
    c->refs = 1;
    InitializeSRWLock(&c->lock);
    c->master = 1.0f;
    for (int i = 0; i < 8; i++)
        c->channel[i] = 1.0f;
    *object = &c->client;
    return S_OK;
}
