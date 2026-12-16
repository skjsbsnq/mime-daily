#include <mime/win32/objbase.h>
#include "../../guest/mmdevapi/mmdevapi_private.h"

static unsigned failures;

static void check(BOOL ok, const char *name)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, name, lstrlenA(name), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

typedef struct ENUMERATOR {
    const IMMDeviceEnumeratorVtbl *lpVtbl;
} ENUMERATOR;

typedef struct DEVICE {
    const IMMDeviceVtbl *lpVtbl;
} DEVICE;

typedef struct CLIENT {
    const IAudioClient3Vtbl *lpVtbl;
} CLIENT;

typedef struct SESSION {
    const IAudioSessionControl2Vtbl *lpVtbl;
} SESSION;

typedef struct SINK {
    IUnknown iface;
    LONG refs;
} SINK;

static ULONG STDMETHODCALLTYPE sink_addref(IUnknown *self) { return InterlockedIncrement(&((SINK *)self)->refs); }
static ULONG STDMETHODCALLTYPE sink_release(IUnknown *self) { return InterlockedDecrement(&((SINK *)self)->refs); }
static const IUnknownVtbl sink_vtbl = {.AddRef = sink_addref, .Release = sink_release};

void mainCRTStartup(void)
{
    SINK a = {{&sink_vtbl}, 1}, b = {{&sink_vtbl}, 1};
    check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)), "initialize COM");
    ENUMERATOR *enumerator = nullptr;
    HRESULT hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, nullptr, CLSCTX_INPROC_SERVER,
                                  &IID_IMMDeviceEnumerator, (void **)&enumerator);
    check(hr == S_OK && enumerator != nullptr, "create MMDeviceEnumerator");
    DEVICE *device = nullptr;
    if (enumerator)
        hr = enumerator->lpVtbl->GetDefaultAudioEndpoint(enumerator, eRender, eConsole, (IMMDevice **)&device);
    else
        hr = E_FAIL;
    check(hr == S_OK && device != nullptr, "open default render endpoint");
    CLIENT *client = nullptr;
    if (device)
        hr = device->lpVtbl->Activate(device, &IID_IAudioClient, CLSCTX_ALL, nullptr, (void **)&client);
    else
        hr = E_FAIL;
    check(hr == S_OK && client != nullptr, "activate IAudioClient");
    WAVEFORMATEX format = {WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0};
    GUID grouping = {0x11223344, 0x5566, 0x7788, {0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x01}};
    if (client)
        hr = client->lpVtbl->Initialize(client, AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 0, &format, &grouping);
    else
        hr = E_FAIL;
    check(hr == S_OK, "initialize audio client with session grouping");
    SESSION *session = nullptr;
    if (client)
        hr = client->lpVtbl->GetService(client, &IID_IAudioSessionControl2, (void **)&session);
    else
        hr = E_FAIL;
    check(hr == S_OK && session != nullptr, "GetService returns IAudioSessionControl2");
    if (session) {
        GUID got = {};
        check(session->lpVtbl->GetGroupingParam(session, &got) == S_OK && IsEqualGUID(&got, &grouping),
              "session grouping parameter preserved from Initialize");
        GUID other = {0xaabbccdd, 0x1234, 0x5678, {1, 2, 3, 4, 5, 6, 7, 8}};
        check(session->lpVtbl->SetGroupingParam(session, &other, nullptr) == S_OK &&
                  session->lpVtbl->GetGroupingParam(session, &got) == S_OK && IsEqualGUID(&got, &other),
              "session grouping parameter updates");
        LPWSTR name = nullptr;
        check(session->lpVtbl->SetDisplayName(session, L"U1 Session", nullptr) == S_OK &&
                  session->lpVtbl->GetDisplayName(session, &name) == S_OK && name &&
                  lstrcmpW(name, L"U1 Session") == 0,
              "session display name round trip");
        if (name)
            CoTaskMemFree(name);
        LPWSTR icon = nullptr;
        check(session->lpVtbl->SetIconPath(session, L"C:\\icon.ico", nullptr) == S_OK &&
                  session->lpVtbl->GetIconPath(session, &icon) == S_OK && icon &&
                  lstrcmpW(icon, L"C:\\icon.ico") == 0,
              "session icon path round trip");
        if (icon)
            CoTaskMemFree(icon);
        DWORD pid = 0;
        check(session->lpVtbl->GetProcessId(session, &pid) == S_OK && pid == GetCurrentProcessId(),
              "session process ID is current process");
        check(session->lpVtbl->IsSystemSoundsSession(session) == S_FALSE, "session is not system sounds");
        check(session->lpVtbl->SetDuckingPreference(session, TRUE) == S_OK, "session ducking preference");
        LPWSTR id = nullptr;
        check(session->lpVtbl->GetSessionIdentifier(session, &id) == S_OK && id && !id[0],
              "session identifier is empty");
        if (id)
            CoTaskMemFree(id);
        SESSION *same = nullptr;
        check(session->lpVtbl->QueryInterface(session, &IID_IAudioSessionControl2, (void **)&same) == S_OK &&
                  same != nullptr,
              "session QueryInterface");
        if (same)
            same->lpVtbl->Release(same);
        check(session->lpVtbl->RegisterAudioSessionNotification(session, &a.iface) == S_OK &&
              session->lpVtbl->RegisterAudioSessionNotification(session, &b.iface) == S_OK && a.refs == 2 && b.refs == 2,
              "registration holds one reference per sink");
        check(session->lpVtbl->UnregisterAudioSessionNotification(session, &a.iface) == S_OK && a.refs == 1 &&
              session->lpVtbl->RegisterAudioSessionNotification(session, &b.iface) == S_OK && b.refs == 2 &&
              session->lpVtbl->UnregisterAudioSessionNotification(session, &b.iface) == S_OK && b.refs == 1 &&
              session->lpVtbl->UnregisterAudioSessionNotification(session, &b.iface) == E_INVALIDARG,
              "a hole before a registered sink must not duplicate it");
        check(session->lpVtbl->RegisterAudioSessionNotification(session, &a.iface) == S_OK && a.refs == 2,
              "keep one notification through client destruction");
        session->lpVtbl->Release(session);
    }
    if (client)
        client->lpVtbl->Release(client);
    check(a.refs == 1 && b.refs == 1, "client destruction releases remaining notifications");
    if (device)
        device->lpVtbl->Release(device);
    if (enumerator)
        enumerator->lpVtbl->Release(enumerator);
    CoUninitialize();
    check(!failures, "U1 AUDIO SESSION REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
