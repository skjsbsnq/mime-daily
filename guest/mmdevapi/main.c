/*
 * the multimedia device api: an endpoint for each audio device of the host, named and formatted like it, the
 * default one being the host's. their audio clients, in client.c, play and record through the host.
 */
#include "mmdevapi_private.h"

#include <mime/ntapi.h>
#include <mime/pnp.h>

#include "../lib/audio/devices.h"

/* the compiler references it from code using floating point, without a crt to define it. */
int _fltused = 0x9875;

static void *(WINAPI *g_task_alloc)(SIZE_T size);

/* CoTaskMemAlloc from ole32, which owns what callers free. */
void *MmTaskAlloc(SIZE_T size)
{
    if (!g_task_alloc) {
        HMODULE ole32 = LoadLibraryW(L"ole32.dll");
        g_task_alloc = ole32 ? (void *(WINAPI *)(SIZE_T))(void *)GetProcAddress(ole32, "CoTaskMemAlloc") : nullptr;
        if (!g_task_alloc)
            return nullptr;
    }
    return g_task_alloc(size);
}

static void wave_format(WAVEFORMATEXTENSIBLE *f, UINT32 rate, UINT32 channels, DWORD mask, UINT32 bits, UINT32 valid_bits,
                        BOOL is_float)
{
    memset(f, 0, sizeof(*f));
    f->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f->Format.nChannels = (WORD)channels;
    f->Format.nSamplesPerSec = rate;
    f->Format.wBitsPerSample = (WORD)bits;
    f->Format.nBlockAlign = (WORD)(channels * bits / 8);
    f->Format.nAvgBytesPerSec = rate * f->Format.nBlockAlign;
    f->Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    f->Samples.wValidBitsPerSample = (WORD)valid_bits;
    f->dwChannelMask = mask;
    f->SubFormat = is_float ? KSDATAFORMAT_SUBTYPE_IEEE_FLOAT : KSDATAFORMAT_SUBTYPE_PCM;
}

void MmMixFormat(WAVEFORMATEXTENSIBLE *f, UINT32 rate, UINT32 channels, DWORD mask)
{
    wave_format(f, rate, channels, mask, 32, 32, TRUE);
}

static HRESULT copy_string(const WCHAR *s, LPWSTR *out)
{
    SIZE_T bytes = (wcslen(s) + 1) * sizeof(WCHAR);
    *out = MmTaskAlloc(bytes);
    if (!*out)
        return E_OUTOFMEMORY;
    memcpy(*out, s, bytes);
    return S_OK;
}

/* ------------------------------------------------------------------ property store */

/*
 * one object per endpoint, acting as device, endpoint and property store. it lasts as long as the process, so a
 * device the host lost keeps the object programs may hold, and gets it back when the host has the device again.
 */
typedef struct DEVICE {
    const IMMDeviceVtbl *device;
    const IMMEndpointVtbl *endpoint;
    const IPropertyStoreVtbl *store;
    struct DEVICE *next;
    BOOL capture;
    BOOL present;
    BOOL announced; /* the notification clients were told of it. */
    GUID guid;
    UINT32 rate, channels, bits, valid_bits, form;
    DWORD channel_mask;
    BOOL is_float;
    WCHAR id[56];
    WCHAR name[112];
    WCHAR adapter[64];
    WCHAR port[48];
} DEVICE;

#define DEVICE_OF(field, This) ((DEVICE *)((BYTE *)(This) - offsetof(DEVICE, field)))

static HRESULT STDMETHODCALLTYPE store_query(void *This, REFIID riid, void **object)
{
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IPropertyStore)) {
        *object = This;
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE static_ref(void *This) { return 2; }

#ifndef VT_CLSID
#define VT_CLSID 72
#endif
#ifndef E_NOTFOUND
#define E_NOTFOUND ((HRESULT)0x80070490)
#endif

static const GUID FMTID_DeviceContainer = {
  0x8C7ED206, 0x3F8A, 0x4827,
  {0xB3, 0xAB, 0xAE, 0x9E, 0x1F, 0xAE, 0xFC, 0x6C}
};
static const GUID FMTID_DeviceInstance = {
  0x78C34FC8, 0x104A, 0x4ACA,
  {0x9E, 0xA4, 0x52, 0x4D, 0x52, 0x99, 0x6E, 0x57}
};

static const GUID IID_IAudioSessionManager = {
  0xBFA971F1, 0x4D5E, 0x40BB,
  {0x93, 0x5E, 0x96, 0x70, 0x39, 0xBF, 0xBE, 0xE4}
};
static const GUID IID_IAudioSessionManager2 = {
  0x77AA99A0, 0x1BD6, 0x484F,
  {0x8B, 0xC7, 0x2C, 0x65, 0x4C, 0x9A, 0x9B, 0x6F}
};
static const GUID IID_IAudioSessionEnumerator = {
  0xE2F5BB11, 0x0570, 0x40CA,
  {0xAC, 0xDD, 0x3A, 0xA0, 0x12, 0x77, 0xDE, 0xE8}
};
static const GUID IID_IAudioMeterInformation = {
  0xC02216F6, 0x8C67, 0x4B5B,
  {0x9D, 0x00, 0xD0, 0x08, 0xE7, 0x3E, 0x00, 0x64}
};
static const GUID IID_IDeviceTopology = {
  0x2A07407E, 0x6497, 0x4A18,
  {0x97, 0x87, 0x32, 0xF7, 0x9B, 0xD0, 0xD9, 0x8F}
};
static const GUID IID_IConnector = {
  0x9C2C4058, 0x23F5, 0x41DE,
  {0x87, 0x7A, 0xDF, 0x3A, 0xF2, 0x36, 0xA0, 0x9E}
};

static const struct {
    const GUID *fmtid;
    DWORD pid;
} STORE_KEYS[] = {
    {&FMTID_Device, 14},          /* PKEY_Device_FriendlyName */
    {&FMTID_Device, 2},           /* PKEY_Device_DeviceDesc */
    {&FMTID_Device, 24},          /* PKEY_Device_EnumeratorName */
    {&FMTID_DeviceContainer, 2},  /* PKEY_Device_ContainerId */
    {&FMTID_DeviceInstance, 256}, /* PKEY_Device_InstanceId */
    {&FMTID_DeviceInterface, 2},  /* PKEY_DeviceInterface_FriendlyName */
    {&FMTID_AudioEndpoint, 0},    /* PKEY_AudioEndpoint_FormFactor */
    {&FMTID_AudioEngine, 0},      /* PKEY_AudioEngine_DeviceFormat */
    {&FMTID_AudioEngine, 3},      /* PKEY_AudioEngine_OEMFormat */
    {&FMTID_AudioEndpoint, 3},    /* PKEY_AudioEndpoint_PhysicalSpeakers */
    {&FMTID_AudioEndpoint, 4},    /* PKEY_AudioEndpoint_GUID */
};

static HRESULT STDMETHODCALLTYPE store_count(void *This, DWORD *count)
{
    if (!count)
        return E_POINTER;
    *count = RTL_NUMBER_OF(STORE_KEYS);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE store_get_at(void *This, DWORD index, PROPERTYKEY *key)
{
    if (!key)
        return E_POINTER;
    if (index >= RTL_NUMBER_OF(STORE_KEYS))
        return E_INVALIDARG;
    key->fmtid = *STORE_KEYS[index].fmtid;
    key->pid = STORE_KEYS[index].pid;
    return S_OK;
}

/*
 * windows names an endpoint "Speakers (Realtek(R) Audio)", from its description and its adapter. the host's own name
 * is kept whole as the friendly one, with the connector in use as description and the card as adapter.
 */
static HRESULT STDMETHODCALLTYPE store_get_value(void *This, REFPROPERTYKEY key, PROPVARIANT *value)
{
    DEVICE *d = DEVICE_OF(store, This);
    if (!key || !value)
        return E_POINTER;
    memset(value, 0, sizeof(*value));
    const WCHAR *text = nullptr;
    if (IsEqualGUID(&key->fmtid, &FMTID_Device) && key->pid == 14)
        text = d->name;
    else if (IsEqualGUID(&key->fmtid, &FMTID_Device) && key->pid == 2)
        text = d->port;
    else if (IsEqualGUID(&key->fmtid, &FMTID_Device) && key->pid == 24)
        text = L"HDAUDIO";
    else if (IsEqualGUID(&key->fmtid, &FMTID_DeviceInterface) && key->pid == 2)
        text = d->adapter;
    if (text) {
        value->vt = VT_LPWSTR;
        return copy_string(text, &value->pwszVal);
    }
    if (IsEqualGUID(&key->fmtid, &FMTID_DeviceContainer) && key->pid == 2) {
        CLSID *cid = MmTaskAlloc(sizeof(CLSID));
        if (!cid)
            return E_OUTOFMEMORY;
        *cid = d->guid;
        value->vt = VT_CLSID;
        value->puuid = cid;
        return S_OK;
    }
    if (IsEqualGUID(&key->fmtid, &FMTID_DeviceInstance) && key->pid == 256) {
        WCHAR inst[96];
        _snwprintf(inst, RTL_NUMBER_OF(inst), L"SWD\\MMDEVAPI\\%ls", d->id);
        inst[RTL_NUMBER_OF(inst) - 1] = 0;
        value->vt = VT_LPWSTR;
        return copy_string(inst, &value->pwszVal);
    }
    if (IsEqualGUID(&key->fmtid, &FMTID_AudioEndpoint) && key->pid == 0) {
        value->vt = VT_UI4;
        value->ulVal = d->form;
        return S_OK;
    }
    if (IsEqualGUID(&key->fmtid, &FMTID_AudioEngine) && (key->pid == 0 || key->pid == 3)) {
        WAVEFORMATEXTENSIBLE *f = MmTaskAlloc(sizeof(*f));
        if (!f)
            return E_OUTOFMEMORY;
        wave_format(f, d->rate, d->channels, d->channel_mask, d->bits, d->valid_bits, d->is_float);
        value->vt = VT_BLOB;
        value->blob.cbSize = sizeof(*f);
        value->blob.pBlobData = (BYTE *)f;
        return S_OK;
    }
    if (IsEqualGUID(&key->fmtid, &FMTID_AudioEndpoint) && key->pid == 3) {
        value->vt = VT_UI4;
        value->ulVal = d->channel_mask;
        return S_OK;
    }
    if (IsEqualGUID(&key->fmtid, &FMTID_AudioEndpoint) && key->pid == 4) {
        value->vt = VT_LPWSTR;
        /* the id ends with the guid in braces. */
        return copy_string(wcsrchr(d->id, L'{'), &value->pwszVal);
    }
    /* VT_EMPTY: the property is not set. */
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE store_set_value(void *This, REFPROPERTYKEY key, const PROPVARIANT *value)
{
    return STG_E_ACCESSDENIED;
}

static HRESULT STDMETHODCALLTYPE store_commit(void *This) { return S_OK; }

static const IPropertyStoreVtbl store_vtbl = {
    store_query, static_ref, static_ref, store_count, store_get_at, store_get_value, store_set_value, store_commit,
};

/* ------------------------------------------------------------------ device */

static const IMMDeviceVtbl device_vtbl;
static const IMMEndpointVtbl endpoint_vtbl;

static DEVICE *g_devices[2];
static SRWLOCK g_devices_lock;

/*
 * reads the host's devices into the objects and returns the present ones, the default one first, in listed, which
 * holds MIME_AUDIO_ENDPOINTS of them.
 */
static UINT list_devices(BOOL capture, DEVICE **listed)
{
    MimeAudioEndpoint *all = HeapAlloc(GetProcessHeap(), 0, sizeof(*all) * MIME_AUDIO_ENDPOINTS);
    UINT count = all ? MimeAudioEndpoints(capture, all) : 0, found = 0;
    DEVICE **pool = &g_devices[capture ? 1 : 0];
    AcquireSRWLockExclusive(&g_devices_lock);
    for (DEVICE *d = *pool; d && all; d = d->next)
        d->present = FALSE;
    for (UINT i = 0; i < count; i++) {
        DEVICE *d = *pool;
        while (d && !IsEqualGUID(&d->guid, &all[i].guid))
            d = d->next;
        if (!d) {
            d = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*d));
            if (!d)
                continue;
            d->device = &device_vtbl;
            d->endpoint = &endpoint_vtbl;
            d->store = &store_vtbl;
            d->capture = capture;
            d->guid = all[i].guid;
            MimeAudioEndpointId(capture, &d->guid, d->id);
            d->next = *pool;
            *pool = d;
        }
        d->present = TRUE;
        d->rate = all[i].rate;
        d->channels = all[i].channels;
        d->bits = all[i].bits;
        d->valid_bits = all[i].valid_bits;
        d->channel_mask = all[i].channel_mask;
        d->form = all[i].form;
        d->is_float = all[i].is_float;
        lstrcpynW(d->name, all[i].name, RTL_NUMBER_OF(d->name));
        lstrcpynW(d->adapter, all[i].adapter, RTL_NUMBER_OF(d->adapter));
        lstrcpynW(d->port, all[i].port, RTL_NUMBER_OF(d->port));
        listed[found++] = d;
    }
    ReleaseSRWLockExclusive(&g_devices_lock);
    if (all)
        HeapFree(GetProcessHeap(), 0, all);
    return found;
}

/* by its id, or by the path of its device interface, which holds the id: \\?\SWD#MMDEVAPI#id#{class}. */
static DEVICE *find_device(LPCWSTR id)
{
    for (LPCWSTR at = id; *at; at++) {
        if (!wcsncmp(at, L"{0.0.", 5)) {
            id = at;
            break;
        }
    }
    if (wcslen(id) < 55)
        return nullptr;
    DEVICE *listed[MIME_AUDIO_ENDPOINTS];
    DEVICE *found = nullptr;
    for (int capture = 0; capture < 2 && !found; capture++) {
        list_devices(capture, listed);
        AcquireSRWLockShared(&g_devices_lock);
        for (DEVICE *d = g_devices[capture]; d && !found; d = d->next) {
            if (!_wcsnicmp(id, d->id, 55) && (!id[55] || id[55] == L'#'))
                found = d;
        }
        ReleaseSRWLockShared(&g_devices_lock);
    }
    return found;
}

static HRESULT STDMETHODCALLTYPE device_query(void *This, REFIID riid, void **object)
{
    DEVICE *d = DEVICE_OF(device, This);
    if (!object)
        return E_POINTER;
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IMMDevice)) {
        *object = &d->device;
        return S_OK;
    }
    if (IsEqualGUID(riid, &IID_IMMEndpoint)) {
        *object = &d->endpoint;
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

static HRESULT STDMETHODCALLTYPE endpoint_query(void *This, REFIID riid, void **object)
{
    return device_query(&DEVICE_OF(endpoint, This)->device, riid, object);
}

typedef struct SESSION_OBJ {
  const IAudioSessionControl2Vtbl *ctrl;
  const ISimpleAudioVolumeVtbl *vol;
  LONG refs;
  float master;
  BOOL mute;
  GUID grouping;
  WCHAR display[128];
  WCHAR icon[256];
} SESSION_OBJ;

#define SESS_OF(field, This) \
  ((SESSION_OBJ *)((BYTE *)(This) - offsetof(SESSION_OBJ, field)))

static ULONG STDMETHODCALLTYPE sess_add_ref(void *This)
{
  return (ULONG)InterlockedIncrement(&SESS_OF(ctrl, This)->refs);
}

static ULONG STDMETHODCALLTYPE sess_release(void *This)
{
  SESSION_OBJ *s = SESS_OF(ctrl, This);
  LONG r = InterlockedDecrement(&s->refs);
  if (!r)
    HeapFree(GetProcessHeap(), 0, s);
  return (ULONG)r;
}

static HRESULT STDMETHODCALLTYPE sess_query(
  void *This, REFIID riid, void **obj)
{
  if (!obj)
    return E_POINTER;
  SESSION_OBJ *s = SESS_OF(ctrl, This);
  if (IsEqualGUID(riid, &IID_IUnknown) ||
      IsEqualGUID(riid, &IID_IAudioSessionControl) ||
      IsEqualGUID(riid, &IID_IAudioSessionControl2)) {
    *obj = &s->ctrl;
    InterlockedIncrement(&s->refs);
    return S_OK;
  }
  if (IsEqualGUID(riid, &IID_ISimpleAudioVolume)) {
    *obj = &s->vol;
    InterlockedIncrement(&s->refs);
    return S_OK;
  }
  *obj = nullptr;
  return E_NOINTERFACE;
}

static HRESULT STDMETHODCALLTYPE sess_get_state(void *This, int *state)
{
  if (!state)
    return E_POINTER;
  *state = 1;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE sess_get_display(void *This, LPWSTR *name)
{
  if (!name)
    return E_POINTER;
  return copy_string(SESS_OF(ctrl, This)->display, name);
}

static HRESULT STDMETHODCALLTYPE sess_set_display(
  void *This, LPCWSTR val, LPCGUID ctx)
{
  if (!val)
    return E_POINTER;
  lstrcpynW(SESS_OF(ctrl, This)->display, val, 128);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE sess_get_icon(void *This, LPWSTR *path)
{
  if (!path)
    return E_POINTER;
  return copy_string(SESS_OF(ctrl, This)->icon, path);
}

static HRESULT STDMETHODCALLTYPE sess_set_icon(
  void *This, LPCWSTR val, LPCGUID ctx)
{
  if (!val)
    return E_POINTER;
  lstrcpynW(SESS_OF(ctrl, This)->icon, val, 256);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE sess_get_group(void *This, GUID *param)
{
  if (!param)
    return E_POINTER;
  *param = SESS_OF(ctrl, This)->grouping;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE sess_set_group(
  void *This, LPCGUID ov, LPCGUID ctx)
{
  if (!ov)
    return E_POINTER;
  SESS_OF(ctrl, This)->grouping = *ov;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE sess_reg(void *This, void *notif)
{
  return notif ? S_OK : E_POINTER;
}

static HRESULT STDMETHODCALLTYPE sess_unreg(void *This, void *notif)
{
  return notif ? S_OK : E_POINTER;
}

static HRESULT STDMETHODCALLTYPE sess_get_id(void *This, LPWSTR *id)
{
  if (!id)
    return E_POINTER;
  return copy_string(L"", id);
}

static HRESULT STDMETHODCALLTYPE sess_get_pid(void *This, DWORD *pid)
{
  if (!pid)
    return E_POINTER;
  *pid = GetCurrentProcessId();
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE sess_is_sys(void *This)
{
  return S_FALSE;
}

static HRESULT STDMETHODCALLTYPE sess_duck(void *This, BOOL opt_out)
{
  return S_OK;
}

static const IAudioSessionControl2Vtbl g_sess_ctrl_vtbl = {
  sess_query, sess_add_ref, sess_release, sess_get_state, sess_get_display,
  sess_set_display, sess_get_icon, sess_set_icon, sess_get_group,
  sess_set_group, sess_reg, sess_unreg, sess_get_id, sess_get_id,
  sess_get_pid, sess_is_sys, sess_duck,
};

static HRESULT STDMETHODCALLTYPE sess_vol_query(
  void *This, REFIID riid, void **obj)
{
  return sess_query(&SESS_OF(vol, This)->ctrl, riid, obj);
}

static ULONG STDMETHODCALLTYPE sess_vol_add_ref(void *This)
{
  return sess_add_ref(&SESS_OF(vol, This)->ctrl);
}

static ULONG STDMETHODCALLTYPE sess_vol_release(void *This)
{
  return sess_release(&SESS_OF(vol, This)->ctrl);
}

static HRESULT STDMETHODCALLTYPE sess_set_master(
  void *This, float level, LPCGUID ctx)
{
  if (!(level >= 0.0f && level <= 1.0f))
    return E_INVALIDARG;
  SESS_OF(vol, This)->master = level;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE sess_get_master(void *This, float *level)
{
  if (!level)
    return E_POINTER;
  *level = SESS_OF(vol, This)->master;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE sess_set_mute(
  void *This, BOOL mute, LPCGUID ctx)
{
  SESS_OF(vol, This)->mute = mute != FALSE;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE sess_get_mute(void *This, BOOL *mute)
{
  if (!mute)
    return E_POINTER;
  *mute = SESS_OF(vol, This)->mute;
  return S_OK;
}

static const ISimpleAudioVolumeVtbl g_sess_vol_vtbl = {
  sess_vol_query, sess_vol_add_ref, sess_vol_release, sess_set_master,
  sess_get_master, sess_set_mute, sess_get_mute,
};

static SESSION_OBJ *create_session_obj(LPCGUID guid)
{
  SESSION_OBJ *s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));
  if (!s)
    return nullptr;
  s->ctrl = &g_sess_ctrl_vtbl;
  s->vol = &g_sess_vol_vtbl;
  s->refs = 1;
  s->master = 1.0f;
  if (guid)
    s->grouping = *guid;
  return s;
}

typedef struct IAudioSessionEnumeratorVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(void *This, REFIID riid,
                                             void **obj);
  ULONG(STDMETHODCALLTYPE *AddRef)(void *This);
  ULONG(STDMETHODCALLTYPE *Release)(void *This);
  HRESULT(STDMETHODCALLTYPE *GetCount)(void *This, int *count);
  HRESULT(STDMETHODCALLTYPE *GetSession)(void *This, int index, void **session);
} IAudioSessionEnumeratorVtbl;

typedef struct SESSION_ENUM {
  const IAudioSessionEnumeratorVtbl *vtbl;
  LONG refs;
} SESSION_ENUM;

static HRESULT STDMETHODCALLTYPE senum_query(
  void *This, REFIID riid, void **obj)
{
  if (!obj)
    return E_POINTER;
  if (IsEqualGUID(riid, &IID_IUnknown) ||
      IsEqualGUID(riid, &IID_IAudioSessionEnumerator)) {
    *obj = This;
    InterlockedIncrement(&((SESSION_ENUM *)This)->refs);
    return S_OK;
  }
  *obj = nullptr;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE senum_add_ref(void *This)
{
  return (ULONG)InterlockedIncrement(&((SESSION_ENUM *)This)->refs);
}

static ULONG STDMETHODCALLTYPE senum_release(void *This)
{
  LONG r = InterlockedDecrement(&((SESSION_ENUM *)This)->refs);
  if (!r)
    HeapFree(GetProcessHeap(), 0, This);
  return (ULONG)r;
}

static HRESULT STDMETHODCALLTYPE senum_count(void *This, int *count)
{
  if (!count)
    return E_POINTER;
  *count = 1;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE senum_item(
  void *This, int index, void **session)
{
  if (!session)
    return E_POINTER;
  *session = nullptr;
  if (index != 0)
    return E_INVALIDARG;
  SESSION_OBJ *s = create_session_obj(nullptr);
  if (!s)
    return E_OUTOFMEMORY;
  *session = &s->ctrl;
  return S_OK;
}

static const IAudioSessionEnumeratorVtbl g_senum_vtbl = {
  senum_query, senum_add_ref, senum_release, senum_count, senum_item,
};

typedef struct IAudioSessionManager2Vtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(void *This, REFIID riid,
                                             void **obj);
  ULONG(STDMETHODCALLTYPE *AddRef)(void *This);
  ULONG(STDMETHODCALLTYPE *Release)(void *This);
  HRESULT(STDMETHODCALLTYPE *GetAudioSessionControl)(void *This, LPCGUID guid,
                                                     DWORD flags, void **out);
  HRESULT(STDMETHODCALLTYPE *GetSimpleAudioVolume)(void *This, LPCGUID guid,
                                                   DWORD flags, void **out);
  HRESULT(STDMETHODCALLTYPE *GetSessionEnumerator)(void *This, void **out);
  HRESULT(STDMETHODCALLTYPE *RegisterSessionNotification)(void *This,
                                                          void *notif);
  HRESULT(STDMETHODCALLTYPE *UnregisterSessionNotification)(void *This,
                                                            void *notif);
  HRESULT(STDMETHODCALLTYPE *RegisterDuckNotification)(void *This, LPCWSTR id,
                                                       void *notif);
  HRESULT(STDMETHODCALLTYPE *UnregisterDuckNotification)(void *This,
                                                         void *notif);
} IAudioSessionManager2Vtbl;

typedef struct SESSION_MGR {
  const IAudioSessionManager2Vtbl *vtbl;
  LONG refs;
} SESSION_MGR;

static HRESULT STDMETHODCALLTYPE smgr_query(
  void *This, REFIID riid, void **obj)
{
  if (!obj)
    return E_POINTER;
  if (IsEqualGUID(riid, &IID_IUnknown) ||
      IsEqualGUID(riid, &IID_IAudioSessionManager) ||
      IsEqualGUID(riid, &IID_IAudioSessionManager2)) {
    *obj = This;
    InterlockedIncrement(&((SESSION_MGR *)This)->refs);
    return S_OK;
  }
  *obj = nullptr;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE smgr_add_ref(void *This)
{
  return (ULONG)InterlockedIncrement(&((SESSION_MGR *)This)->refs);
}

static ULONG STDMETHODCALLTYPE smgr_release(void *This)
{
  LONG r = InterlockedDecrement(&((SESSION_MGR *)This)->refs);
  if (!r)
    HeapFree(GetProcessHeap(), 0, This);
  return (ULONG)r;
}

static HRESULT STDMETHODCALLTYPE smgr_get_ctrl(
  void *This, LPCGUID guid, DWORD flags, void **out)
{
  if (!out)
    return E_POINTER;
  SESSION_OBJ *s = create_session_obj(guid);
  if (!s)
    return E_OUTOFMEMORY;
  *out = &s->ctrl;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE smgr_get_vol(
  void *This, LPCGUID guid, DWORD flags, void **out)
{
  if (!out)
    return E_POINTER;
  SESSION_OBJ *s = create_session_obj(guid);
  if (!s)
    return E_OUTOFMEMORY;
  *out = &s->vol;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE smgr_get_enum(void *This, void **out)
{
  if (!out)
    return E_POINTER;
  SESSION_ENUM *e = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*e));
  if (!e)
    return E_OUTOFMEMORY;
  e->vtbl = &g_senum_vtbl;
  e->refs = 1;
  *out = e;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE smgr_notif(void *This, void *notif)
{
  return notif ? S_OK : E_POINTER;
}

static HRESULT STDMETHODCALLTYPE smgr_duck_reg(
  void *This, LPCWSTR id, void *notif)
{
  return notif ? S_OK : E_POINTER;
}

static const IAudioSessionManager2Vtbl g_smgr_vtbl = {
  smgr_query, smgr_add_ref, smgr_release, smgr_get_ctrl, smgr_get_vol,
  smgr_get_enum, smgr_notif, smgr_notif, smgr_duck_reg, smgr_notif,
};

typedef struct IAudioMeterInformationVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(void *This, REFIID riid,
                                             void **obj);
  ULONG(STDMETHODCALLTYPE *AddRef)(void *This);
  ULONG(STDMETHODCALLTYPE *Release)(void *This);
  HRESULT(STDMETHODCALLTYPE *GetPeakValue)(void *This, float *peak);
  HRESULT(STDMETHODCALLTYPE *GetMeteringChannelCount)(void *This, UINT *count);
  HRESULT(STDMETHODCALLTYPE *GetChannelsPeakValues)(void *This, UINT32 count,
                                                    float *peaks);
  HRESULT(STDMETHODCALLTYPE *QueryHardwareSupport)(void *This, DWORD *mask);
} IAudioMeterInformationVtbl;

typedef struct METER_OBJ {
  const IAudioMeterInformationVtbl *vtbl;
  LONG refs;
  UINT channels;
} METER_OBJ;

static HRESULT STDMETHODCALLTYPE meter_query(
  void *This, REFIID riid, void **obj)
{
  if (!obj)
    return E_POINTER;
  if (IsEqualGUID(riid, &IID_IUnknown) ||
      IsEqualGUID(riid, &IID_IAudioMeterInformation)) {
    *obj = This;
    InterlockedIncrement(&((METER_OBJ *)This)->refs);
    return S_OK;
  }
  *obj = nullptr;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE meter_add_ref(void *This)
{
  return (ULONG)InterlockedIncrement(&((METER_OBJ *)This)->refs);
}

static ULONG STDMETHODCALLTYPE meter_release(void *This)
{
  LONG r = InterlockedDecrement(&((METER_OBJ *)This)->refs);
  if (!r)
    HeapFree(GetProcessHeap(), 0, This);
  return (ULONG)r;
}

static HRESULT STDMETHODCALLTYPE meter_peak(void *This, float *peak)
{
  if (!peak)
    return E_POINTER;
  *peak = 0.0f;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE meter_count(void *This, UINT *count)
{
  if (!count)
    return E_POINTER;
  *count = ((METER_OBJ *)This)->channels;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE meter_channels(
  void *This, UINT32 count, float *peaks)
{
  if (!peaks)
    return E_POINTER;
  if (count != ((METER_OBJ *)This)->channels)
    return E_INVALIDARG;
  memset(peaks, 0, count * sizeof(float));
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE meter_hw(void *This, DWORD *mask)
{
  if (!mask)
    return E_POINTER;
  *mask = 0;
  return S_OK;
}

static const IAudioMeterInformationVtbl g_meter_vtbl = {
  meter_query, meter_add_ref, meter_release, meter_peak, meter_count,
  meter_channels, meter_hw,
};

typedef struct IConnectorVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(void *This, REFIID riid,
                                             void **obj);
  ULONG(STDMETHODCALLTYPE *AddRef)(void *This);
  ULONG(STDMETHODCALLTYPE *Release)(void *This);
  HRESULT(STDMETHODCALLTYPE *GetType)(void *This, int *type);
  HRESULT(STDMETHODCALLTYPE *GetDataFlow)(void *This, int *flow);
  HRESULT(STDMETHODCALLTYPE *ConnectTo)(void *This, void *other);
  HRESULT(STDMETHODCALLTYPE *Disconnect)(void *This);
  HRESULT(STDMETHODCALLTYPE *IsConnected)(void *This, BOOL *connected);
  HRESULT(STDMETHODCALLTYPE *GetConnectedTo)(void *This, void **other);
  HRESULT(STDMETHODCALLTYPE *GetConnectorIdConnectedTo)(void *This,
                                                        LPWSTR *id);
  HRESULT(STDMETHODCALLTYPE *GetDeviceIdConnectedTo)(void *This, LPWSTR *id);
} IConnectorVtbl;

typedef struct CONN_OBJ {
  const IConnectorVtbl *vtbl;
  LONG refs;
  BOOL capture;
} CONN_OBJ;

static HRESULT STDMETHODCALLTYPE conn_query(
  void *This, REFIID riid, void **obj)
{
  if (!obj)
    return E_POINTER;
  if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IConnector)) {
    *obj = This;
    InterlockedIncrement(&((CONN_OBJ *)This)->refs);
    return S_OK;
  }
  *obj = nullptr;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE conn_add_ref(void *This)
{
  return (ULONG)InterlockedIncrement(&((CONN_OBJ *)This)->refs);
}

static ULONG STDMETHODCALLTYPE conn_release(void *This)
{
  LONG r = InterlockedDecrement(&((CONN_OBJ *)This)->refs);
  if (!r)
    HeapFree(GetProcessHeap(), 0, This);
  return (ULONG)r;
}

static HRESULT STDMETHODCALLTYPE conn_type(void *This, int *type)
{
  if (!type)
    return E_POINTER;
  *type = 1; /* Physical_Internal */
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE conn_flow(void *This, int *flow)
{
  if (!flow)
    return E_POINTER;
  *flow = ((CONN_OBJ *)This)->capture ? 1 : 0;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE conn_connect(void *This, void *other)
{
  return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE conn_disconnect(void *This)
{
  return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE conn_is_conn(void *This, BOOL *connected)
{
  if (!connected)
    return E_POINTER;
  *connected = FALSE;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE conn_not_found_ptr(void *This, void **out)
{
  if (!out)
    return E_POINTER;
  *out = nullptr;
  return E_NOTFOUND;
}

static HRESULT STDMETHODCALLTYPE conn_not_found_str(void *This, LPWSTR *out)
{
  if (!out)
    return E_POINTER;
  *out = nullptr;
  return E_NOTFOUND;
}

static const IConnectorVtbl g_conn_vtbl = {
  conn_query, conn_add_ref, conn_release, conn_type, conn_flow, conn_connect,
  conn_disconnect, conn_is_conn, conn_not_found_ptr, conn_not_found_str,
  conn_not_found_str,
};

typedef struct IDeviceTopologyVtbl {
  HRESULT(STDMETHODCALLTYPE *QueryInterface)(void *This, REFIID riid,
                                             void **obj);
  ULONG(STDMETHODCALLTYPE *AddRef)(void *This);
  ULONG(STDMETHODCALLTYPE *Release)(void *This);
  HRESULT(STDMETHODCALLTYPE *GetConnectorCount)(void *This, UINT *count);
  HRESULT(STDMETHODCALLTYPE *GetConnector)(void *This, UINT index, void **conn);
  HRESULT(STDMETHODCALLTYPE *GetSubunitCount)(void *This, UINT *count);
  HRESULT(STDMETHODCALLTYPE *GetSubunit)(void *This, UINT index, void **sub);
  HRESULT(STDMETHODCALLTYPE *GetPartById)(void *This, UINT id, void **part);
  HRESULT(STDMETHODCALLTYPE *GetDeviceId)(void *This, LPWSTR *id);
  HRESULT(STDMETHODCALLTYPE *GetSignalPath)(void *This, void *from, void *to,
                                            BOOL reject, void **list);
} IDeviceTopologyVtbl;

typedef struct TOPO_OBJ {
  const IDeviceTopologyVtbl *vtbl;
  LONG refs;
  DEVICE *dev;
} TOPO_OBJ;

static HRESULT STDMETHODCALLTYPE topo_query(
  void *This, REFIID riid, void **obj)
{
  if (!obj)
    return E_POINTER;
  if (IsEqualGUID(riid, &IID_IUnknown) ||
      IsEqualGUID(riid, &IID_IDeviceTopology)) {
    *obj = This;
    InterlockedIncrement(&((TOPO_OBJ *)This)->refs);
    return S_OK;
  }
  *obj = nullptr;
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE topo_add_ref(void *This)
{
  return (ULONG)InterlockedIncrement(&((TOPO_OBJ *)This)->refs);
}

static ULONG STDMETHODCALLTYPE topo_release(void *This)
{
  LONG r = InterlockedDecrement(&((TOPO_OBJ *)This)->refs);
  if (!r)
    HeapFree(GetProcessHeap(), 0, This);
  return (ULONG)r;
}

static HRESULT STDMETHODCALLTYPE topo_conn_count(void *This, UINT *count)
{
  if (!count)
    return E_POINTER;
  *count = 1;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE topo_conn_at(
  void *This, UINT index, void **conn)
{
  if (!conn)
    return E_POINTER;
  *conn = nullptr;
  if (index != 0)
    return E_INVALIDARG;
  CONN_OBJ *c = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*c));
  if (!c)
    return E_OUTOFMEMORY;
  c->vtbl = &g_conn_vtbl;
  c->refs = 1;
  c->capture = ((TOPO_OBJ *)This)->dev->capture;
  *conn = c;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE topo_sub_count(void *This, UINT *count)
{
  if (!count)
    return E_POINTER;
  *count = 0;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE topo_sub_at(void *This, UINT index, void **sub)
{
  if (!sub)
    return E_POINTER;
  *sub = nullptr;
  return E_INVALIDARG;
}

static HRESULT STDMETHODCALLTYPE topo_part(void *This, UINT id, void **part)
{
  if (!part)
    return E_POINTER;
  *part = nullptr;
  return E_NOTFOUND;
}

static HRESULT STDMETHODCALLTYPE topo_dev_id(void *This, LPWSTR *id)
{
  if (!id)
    return E_POINTER;
  return copy_string(((TOPO_OBJ *)This)->dev->id, id);
}

static HRESULT STDMETHODCALLTYPE topo_signal(
  void *This, void *from, void *to, BOOL reject, void **list)
{
  if (!list)
    return E_POINTER;
  *list = nullptr;
  return E_NOTFOUND;
}

static const IDeviceTopologyVtbl g_topo_vtbl = {
  topo_query, topo_add_ref, topo_release, topo_conn_count, topo_conn_at,
  topo_sub_count, topo_sub_at, topo_part, topo_dev_id, topo_signal,
};

static HRESULT STDMETHODCALLTYPE device_activate(void *This, REFIID iid, DWORD context, PROPVARIANT *params, void **object)
{
    DEVICE *d = DEVICE_OF(device, This);
    if (!iid || !object)
        return E_POINTER;
    *object = nullptr;
    if (IsEqualGUID(iid, &IID_IAudioClient) || IsEqualGUID(iid, &IID_IAudioClient2) || IsEqualGUID(iid, &IID_IAudioClient3))
        return MmCreateAudioClient(d->capture, &d->guid, d->rate, d->channels, d->channel_mask, object);
    if (IsEqualGUID(iid, &IID_IAudioEndpointVolume)) {
        *object = MmEndpointVolume(d->capture);
        return S_OK;
    }
    if (IsEqualGUID(iid, &IID_IAudioSessionManager) ||
        IsEqualGUID(iid, &IID_IAudioSessionManager2)) {
        SESSION_MGR *m = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*m));
        if (!m)
            return E_OUTOFMEMORY;
        m->vtbl = &g_smgr_vtbl;
        m->refs = 1;
        *object = m;
        return S_OK;
    }
    if (IsEqualGUID(iid, &IID_IAudioMeterInformation)) {
        METER_OBJ *m = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*m));
        if (!m)
            return E_OUTOFMEMORY;
        m->vtbl = &g_meter_vtbl;
        m->refs = 1;
        m->channels = d->channels ? d->channels : 2;
        *object = m;
        return S_OK;
    }
    if (IsEqualGUID(iid, &IID_IDeviceTopology)) {
        TOPO_OBJ *t = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*t));
        if (!t)
            return E_OUTOFMEMORY;
        t->vtbl = &g_topo_vtbl;
        t->refs = 1;
        t->dev = d;
        *object = t;
        return S_OK;
    }
    return E_NOINTERFACE;
}

static HRESULT STDMETHODCALLTYPE device_open_store(void *This, DWORD access, IPropertyStore **store)
{
    DEVICE *d = DEVICE_OF(device, This);
    if (!store)
        return E_POINTER;
    *store = (IPropertyStore *)&d->store;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE device_get_id(void *This, LPWSTR *id)
{
    if (!id)
        return E_POINTER;
    return copy_string(DEVICE_OF(device, This)->id, id);
}

static HRESULT STDMETHODCALLTYPE device_get_state(void *This, DWORD *state)
{
    DEVICE *d = DEVICE_OF(device, This), *listed[MIME_AUDIO_ENDPOINTS];
    if (!state)
        return E_POINTER;
    list_devices(d->capture, listed);
    *state = d->present ? DEVICE_STATE_ACTIVE : DEVICE_STATE_NOTPRESENT;
    return S_OK;
}

static const IMMDeviceVtbl device_vtbl = {
    device_query, static_ref, static_ref, device_activate, device_open_store, device_get_id, device_get_state,
};

static HRESULT STDMETHODCALLTYPE endpoint_flow(void *This, EDataFlow *flow)
{
    if (!flow)
        return E_POINTER;
    *flow = DEVICE_OF(endpoint, This)->capture ? eCapture : eRender;
    return S_OK;
}

static const IMMEndpointVtbl endpoint_vtbl = {endpoint_query, static_ref, static_ref, endpoint_flow};

/* ------------------------------------------------------------------ device collections */

typedef struct {
    const IMMDeviceCollectionVtbl *vtbl;
    LONG refs;
    UINT count;
    DEVICE *devices[MIME_AUDIO_ENDPOINTS * 8];
} COLLECTION;

static HRESULT STDMETHODCALLTYPE collection_query(void *This, REFIID riid, void **object)
{
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IMMDeviceCollection)) {
        *object = This;
        InterlockedIncrement(&((COLLECTION *)This)->refs);
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE collection_add_ref(void *This)
{
    return (ULONG)InterlockedIncrement(&((COLLECTION *)This)->refs);
}

static ULONG STDMETHODCALLTYPE collection_release(void *This)
{
    LONG refs = InterlockedDecrement(&((COLLECTION *)This)->refs);
    if (!refs)
        HeapFree(GetProcessHeap(), 0, This);
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE collection_count(void *This, UINT *count)
{
    if (!count)
        return E_POINTER;
    *count = ((COLLECTION *)This)->count;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE collection_item(void *This, UINT index, IMMDevice **device)
{
    COLLECTION *c = This;
    if (!device)
        return E_POINTER;
    if (index >= c->count) {
        *device = nullptr;
        return E_INVALIDARG;
    }
    *device = (IMMDevice *)&c->devices[index]->device;
    return S_OK;
}

static const IMMDeviceCollectionVtbl collection_vtbl = {
    collection_query, collection_add_ref, collection_release, collection_count, collection_item,
};

/* ------------------------------------------------------------------ enumerator */

static struct { const IMMDeviceEnumeratorVtbl *vtbl; } g_enumerator;

static HRESULT STDMETHODCALLTYPE enum_query(void *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IMMDeviceEnumerator)) {
        *object = This;
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

static HRESULT STDMETHODCALLTYPE enum_endpoints(void *This, EDataFlow flow, DWORD mask, IMMDeviceCollection **devices)
{
    if (!devices)
        return E_POINTER;
    if (flow > eAll || !mask || (mask & ~DEVICE_STATEMASK_ALL)) {
        *devices = nullptr;
        return E_INVALIDARG;
    }
    COLLECTION *c = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*c));
    *devices = (IMMDeviceCollection *)c;
    if (!c)
        return E_OUTOFMEMORY;
    c->vtbl = &collection_vtbl;
    c->refs = 1;
    for (int capture = 0; capture < 2; capture++) {
        DEVICE *listed[MIME_AUDIO_ENDPOINTS];
        if (flow == (capture ? eRender : eCapture))
            continue;
        UINT count = list_devices(capture, listed);
        if (mask & DEVICE_STATE_ACTIVE) {
            memcpy(c->devices + c->count, listed, count * sizeof(listed[0]));
            c->count += count;
        }
        if (mask & DEVICE_STATE_NOTPRESENT) {
            AcquireSRWLockShared(&g_devices_lock);
            for (DEVICE *d = g_devices[capture]; d && c->count < RTL_NUMBER_OF(c->devices) - MIME_AUDIO_ENDPOINTS; d = d->next) {
                if (!d->present)
                    c->devices[c->count++] = d;
            }
            ReleaseSRWLockShared(&g_devices_lock);
        }
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE enum_default(void *This, EDataFlow flow, ERole role, IMMDevice **device)
{
    if (!device)
        return E_POINTER;
    *device = nullptr;
    if (flow > eAll || role > eCommunications)
        return E_INVALIDARG;
    if (flow == eAll)
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    DEVICE *listed[MIME_AUDIO_ENDPOINTS];
    if (!list_devices(flow == eCapture, listed))
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    *device = (IMMDevice *)&listed[0]->device;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE enum_get_device(void *This, LPCWSTR id, IMMDevice **device)
{
    if (!id || !device)
        return E_POINTER;
    DEVICE *d = find_device(id);
    *device = d ? (IMMDevice *)&d->device : nullptr;
    return d ? S_OK : HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

/* ------------------------------------------------------------------ notifications */

#define MAX_CLIENTS 32

static IMMNotificationClient *g_clients[MAX_CLIENTS];
static SRWLOCK g_clients_lock;
static BOOL g_watching;

typedef struct CHANGE {
    int kind;
    DEVICE *device; /* none when a direction is left without a default device. */
    BOOL capture;
    DWORD state;
} CHANGE;

enum { CHANGE_ADDED, CHANGE_STATE, CHANGE_FORMAT, CHANGE_DEFAULT };

/*
 * Clients can register with a zero reference count. Releasing a borrowed
 * reference would free them. Callbacks can unregister under the list lock.
 */
static SRWLOCK g_telling;
static DWORD g_teller;

static void tell(const CHANGE *c)
{
    static const PROPERTYKEY format = {{0xF19F064D, 0x082C, 0x4E27, {0xBC, 0x73, 0x68, 0x82, 0xA1, 0xBB, 0x8E, 0x4C}}, 0};
    LPCWSTR id = c->device ? c->device->id : nullptr;
    for (UINT i = 0; i < MAX_CLIENTS; i++) {
        AcquireSRWLockExclusive(&g_telling);
        AcquireSRWLockShared(&g_clients_lock);
        IMMNotificationClient *client = g_clients[i];
        ReleaseSRWLockShared(&g_clients_lock);
        g_teller = GetCurrentThreadId();
        if (client) {
            switch (c->kind) {
            case CHANGE_ADDED:
                client->lpVtbl->OnDeviceAdded(client, id);
                break;
            case CHANGE_STATE:
                client->lpVtbl->OnDeviceStateChanged(client, id, c->state);
                break;
            case CHANGE_FORMAT:
                client->lpVtbl->OnPropertyValueChanged(client, id, format);
                break;
            case CHANGE_DEFAULT:
                for (ERole role = eConsole; role <= eCommunications; role++)
                    client->lpVtbl->OnDefaultDeviceChanged(client, c->capture ? eCapture : eRender, role, id);
                break;
            }
        }
        g_teller = 0;
        ReleaseSRWLockExclusive(&g_telling);
    }
}

typedef struct SEEN {
    DEVICE *device;
    UINT32 rate, channels, bits, valid_bits;
    DWORD channel_mask;
} SEEN;

static BOOL seen_in(const SEEN *list, UINT count, const DEVICE *d, const SEEN **at)
{
    for (UINT i = 0; i < count; i++) {
        if (list[i].device == d) {
            if (at)
                *at = &list[i];
            return TRUE;
        }
    }
    return FALSE;
}

static UINT look(BOOL capture, SEEN *out)
{
    DEVICE *listed[MIME_AUDIO_ENDPOINTS];
    UINT count = list_devices(capture, listed);
    for (UINT i = 0; i < count; i++)
        out[i] = (SEEN){listed[i], listed[i]->rate, listed[i]->channels, listed[i]->bits, listed[i]->valid_bits,
                        listed[i]->channel_mask};
    return count;
}

/* the kernel wakes plug and play waiters when the host's audio devices change. */
static BOOL wait_change(ULONG *generation)
{
    MIME_PNP_REQUEST r;
    for (;;) {
        memset(&r, 0, sizeof(r));
        r.Flags = *generation;
        NTSTATUS status = NtPlugPlayControl(MIME_PNP_WAIT_CHANGE, &r, sizeof(r));
        if (status == STATUS_ALERTED || status == STATUS_USER_APC)
            continue;
        *generation = r.Flags;
        return NT_SUCCESS(status);
    }
}

/* the list is compared with the one before, the default device being the first of each. */
static DWORD WINAPI watch_devices(void *arg)
{
    static SEEN seen[2][MIME_AUDIO_ENDPOINTS], now[MIME_AUDIO_ENDPOINTS];
    UINT seen_count[2];
    ULONG generation = 0xFFFFFFFF;
    if (!wait_change(&generation))
        return 0;
    for (int capture = 0; capture < 2; capture++) {
        seen_count[capture] = look(capture, seen[capture]);
        for (UINT i = 0; i < seen_count[capture]; i++)
            seen[capture][i].device->announced = TRUE;
    }
    while (wait_change(&generation)) {
        for (int capture = 0; capture < 2; capture++) {
            SEEN *before = seen[capture];
            UINT before_count = seen_count[capture], count = look(capture, now);
            for (UINT i = 0; i < before_count; i++) {
                if (!seen_in(now, count, before[i].device, nullptr))
                    tell(&(CHANGE){CHANGE_STATE, before[i].device, capture, DEVICE_STATE_NOTPRESENT});
            }
            for (UINT i = 0; i < count; i++) {
                const SEEN *old;
                DEVICE *d = now[i].device;
                if (seen_in(before, before_count, d, &old)) {
                    if (old->rate != now[i].rate || old->channels != now[i].channels || old->bits != now[i].bits ||
                        old->valid_bits != now[i].valid_bits || old->channel_mask != now[i].channel_mask)
                        tell(&(CHANGE){CHANGE_FORMAT, d, capture, 0});
                    continue;
                }
                if (!d->announced)
                    tell(&(CHANGE){CHANGE_ADDED, d, capture, 0});
                d->announced = TRUE;
                tell(&(CHANGE){CHANGE_STATE, d, capture, DEVICE_STATE_ACTIVE});
            }
            DEVICE *was = before_count ? before[0].device : nullptr, *is = count ? now[0].device : nullptr;
            if (was != is)
                tell(&(CHANGE){CHANGE_DEFAULT, is, capture, 0});
            memcpy(before, now, count * sizeof(now[0]));
            seen_count[capture] = count;
        }
    }
    return 0;
}

static HRESULT STDMETHODCALLTYPE enum_register(void *This, IMMNotificationClient *client)
{
    if (!client)
        return E_POINTER;
    HRESULT hr = E_OUTOFMEMORY;
    AcquireSRWLockExclusive(&g_clients_lock);
    for (UINT i = 0; i < MAX_CLIENTS && hr != S_OK; i++) {
        if (!g_clients[i]) {
            g_clients[i] = client;
            hr = S_OK;
        }
    }
    BOOL start = hr == S_OK && !g_watching;
    if (start)
        g_watching = TRUE;
    ReleaseSRWLockExclusive(&g_clients_lock);
    if (start) {
        HANDLE thread = CreateThread(nullptr, 0, watch_devices, nullptr, 0, nullptr);
        if (thread)
            CloseHandle(thread);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE enum_unregister(void *This, IMMNotificationClient *client)
{
    if (!client)
        return E_POINTER;
    HRESULT hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    AcquireSRWLockExclusive(&g_clients_lock);
    for (UINT i = 0; i < MAX_CLIENTS && hr != S_OK; i++) {
        if (g_clients[i] == client) {
            g_clients[i] = nullptr;
            hr = S_OK;
        }
    }
    ReleaseSRWLockExclusive(&g_clients_lock);
    if (hr == S_OK && g_teller != GetCurrentThreadId()) {
        AcquireSRWLockExclusive(&g_telling);
        ReleaseSRWLockExclusive(&g_telling);
    }
    return hr;
}

static const IMMDeviceEnumeratorVtbl enumerator_vtbl = {
    enum_query, static_ref, static_ref, enum_endpoints, enum_default, enum_get_device, enum_register, enum_unregister,
};

/* ------------------------------------------------------------------ class factory */

static HRESULT STDMETHODCALLTYPE factory_query(IClassFactory *This, REFIID riid, void **object)
{
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IClassFactory)) {
        *object = This;
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE factory_ref(IClassFactory *This) { return 2; }

static HRESULT STDMETHODCALLTYPE factory_create(IClassFactory *This, IUnknown *outer, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    return enum_query(&g_enumerator, riid, object);
}

static HRESULT STDMETHODCALLTYPE factory_lock(IClassFactory *This, BOOL lock) { return S_OK; }

static const IClassFactoryVtbl factory_vtbl = {factory_query, factory_ref, factory_ref, factory_create, factory_lock};
static IClassFactory g_factory = {&factory_vtbl};

DECLSPEC_EXPORT HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (!IsEqualGUID(clsid, &CLSID_MMDeviceEnumerator))
        return CLASS_E_CLASSNOTAVAILABLE;
    return factory_query(&g_factory, riid, object);
}

DECLSPEC_EXPORT HRESULT WINAPI DllCanUnloadNow(void) { return S_FALSE; }

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
        g_enumerator.vtbl = &enumerator_vtbl;
    return TRUE;
}

/* ------------------------------------------------------------------ asynchronous activation */

typedef struct IActivateAudioInterfaceAsyncOperation IActivateAudioInterfaceAsyncOperation;
typedef struct IActivateAudioInterfaceCompletionHandler IActivateAudioInterfaceCompletionHandler;

typedef struct IActivateAudioInterfaceCompletionHandlerVtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(IActivateAudioInterfaceCompletionHandler *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(IActivateAudioInterfaceCompletionHandler *);
    ULONG(STDMETHODCALLTYPE *Release)(IActivateAudioInterfaceCompletionHandler *);
    HRESULT(STDMETHODCALLTYPE *ActivateCompleted)(IActivateAudioInterfaceCompletionHandler *,
                                                  IActivateAudioInterfaceAsyncOperation *);
} IActivateAudioInterfaceCompletionHandlerVtbl;

struct IActivateAudioInterfaceCompletionHandler {
    const IActivateAudioInterfaceCompletionHandlerVtbl *lpVtbl;
};

typedef struct ACTIVATE_OPERATION {
    const struct ACTIVATE_OPERATION_VTBL *lpVtbl;
    LONG Refs;
    HRESULT Result;
    IUnknown *Interface;
    IActivateAudioInterfaceCompletionHandler *Handler;
} ACTIVATE_OPERATION;

typedef struct ACTIVATE_OPERATION_VTBL {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(ACTIVATE_OPERATION *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(ACTIVATE_OPERATION *);
    ULONG(STDMETHODCALLTYPE *Release)(ACTIVATE_OPERATION *);
    HRESULT(STDMETHODCALLTYPE *GetActivateResult)(ACTIVATE_OPERATION *, HRESULT *, IUnknown **);
} ACTIVATE_OPERATION_VTBL;

static const IID IID_IActivateAudioInterfaceAsyncOperation = {
    0x72a22d78, 0xcde4, 0x431d, {0xb8, 0xcc, 0x84, 0x3a, 0x71, 0x19, 0x9b, 0x6d}};
static const IID IID_IAgileObject = {0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};

static HRESULT STDMETHODCALLTYPE operation_query(ACTIVATE_OPERATION *self, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IActivateAudioInterfaceAsyncOperation) ||
        IsEqualGUID(riid, &IID_IAgileObject)) {
        *object = self;
        self->lpVtbl->AddRef(self);
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE operation_add_ref(ACTIVATE_OPERATION *self)
{
    return InterlockedIncrement(&self->Refs);
}

static ULONG STDMETHODCALLTYPE operation_release(ACTIVATE_OPERATION *self)
{
    ULONG refs = InterlockedDecrement(&self->Refs);
    if (!refs) {
        if (self->Interface)
            self->Interface->lpVtbl->Release(self->Interface);
        if (self->Handler)
            self->Handler->lpVtbl->Release(self->Handler);
        HeapFree(GetProcessHeap(), 0, self);
    }
    return refs;
}

/* the activated interface is handed out once, with its reference. */
static HRESULT STDMETHODCALLTYPE operation_result(ACTIVATE_OPERATION *self, HRESULT *result, IUnknown **object)
{
    if (!result || !object)
        return E_POINTER;
    *result = self->Result;
    *object = self->Interface;
    if (self->Interface)
        self->Interface->lpVtbl->AddRef(self->Interface);
    return S_OK;
}

static const ACTIVATE_OPERATION_VTBL operation_vtbl = {operation_query, operation_add_ref, operation_release,
                                                       operation_result};

static DWORD WINAPI activate_completion(void *parameter)
{
    ACTIVATE_OPERATION *op = parameter;
    op->Handler->lpVtbl->ActivateCompleted(op->Handler, (IActivateAudioInterfaceAsyncOperation *)op);
    operation_release(op);
    return 0;
}

/*
 * the path names an endpoint by id, or a direction's default endpoint by its
 * device interface class. activation runs on the calling thread and the
 * handler is told on another one, as windows calls it from a worker.
 */
DECLSPEC_EXPORT HRESULT WINAPI ActivateAudioInterfaceAsync(LPCWSTR path, REFIID riid, PROPVARIANT *params,
                                                           IActivateAudioInterfaceCompletionHandler *handler,
                                                           IActivateAudioInterfaceAsyncOperation **operation)
{
    static const WCHAR render[] = L"{E6327CAD-DCEC-4949-AE8A-991E976A79D2}";
    static const WCHAR capture[] = L"{2EEF81BE-33FA-4800-9670-1CD474972C3F}";
    if (!path || !riid || !handler || !operation)
        return E_INVALIDARG;
    *operation = nullptr;
    ACTIVATE_OPERATION *op = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*op));
    if (!op)
        return E_OUTOFMEMORY;
    op->lpVtbl = &operation_vtbl;
    op->Refs = 2;
    op->Handler = handler;
    handler->lpVtbl->AddRef(handler);
    BOOL by_class = !_wcsicmp(path, render) || !_wcsicmp(path, capture);
    DEVICE *listed[MIME_AUDIO_ENDPOINTS];
    DEVICE *d = !by_class ? find_device(path) : list_devices(!_wcsicmp(path, capture), listed) ? listed[0] : nullptr;
    BOOL client = IsEqualGUID(riid, &IID_IAudioClient) || IsEqualGUID(riid, &IID_IAudioClient2) || IsEqualGUID(riid, &IID_IAudioClient3);
    if (!d)
        op->Result = E_NOTIMPL;
    else if (by_class && client)
        op->Result = MmCreateAudioClient(d->capture, nullptr, d->rate, d->channels, d->channel_mask, (void **)&op->Interface);
    else
        op->Result = device_activate(&d->device, riid, CLSCTX_ALL, params, (void **)&op->Interface);
    HANDLE thread = CreateThread(nullptr, 0, activate_completion, op, 0, nullptr);
    if (!thread) {
        operation_release(op);
        operation_release(op);
        return E_OUTOFMEMORY;
    }
    CloseHandle(thread);
    *operation = (IActivateAudioInterfaceAsyncOperation *)op;
    return S_OK;
}
