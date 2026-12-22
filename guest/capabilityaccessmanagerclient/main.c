#include <winrt/winrt.h>
#include <mime/win32/roapi.h>

#define CAP_ACCESS_ALLOWED 4

MIME_DEFINE_GUID(
  IID_IAppCapability,
  0x4C49D915, 0x8A2A, 0x4295, 0x94, 0x37, 0x2D, 0xF7, 0xC3, 0x96, 0xAF, 0xF4
);
MIME_DEFINE_GUID(
  IID_IAppCapability2,
  0x11C7CCB6, 0xC74F, 0x50A3, 0xB9, 0x60, 0x88, 0x00, 0x87, 0x67, 0xD9, 0x39
);
MIME_DEFINE_GUID(
  IID_IAppCapabilityStatics,
  0x7C353E2A, 0x46EE, 0x44E5, 0xAF, 0x3D, 0x6A, 0xD3, 0xFC, 0x49, 0xBD, 0x22
);
MIME_DEFINE_GUID(
  IID_IAsyncOp_AppCapStatus,
  0x827CAF42, 0x5FE6, 0x5B5B, 0x84, 0xCE, 0xC4, 0x48, 0x34, 0x13, 0x4D, 0x3D
);
MIME_DEFINE_GUID(
  IID_AsyncOpCompleted_AppCapStatus,
  0x6EA0F2E9, 0xBC97, 0x58E8, 0xA3, 0xA6, 0xC8, 0x29, 0xB9, 0xE5, 0xF2, 0xAA
);

ROAPI BOOL WINAPI RoOriginateError(HRESULT error, HSTRING message);

static const WCHAR g_class_name[] =
  L"Windows.Security.Authorization.AppCapabilityAccess.AppCapability";

static const WRT_ASYNC_TYPE g_access_async_type = {
  L"Windows.Foundation.IAsyncOperation`1<"
  L"Windows.Security.Authorization.AppCapabilityAccess."
  L"AppCapabilityAccessStatus>",
  &IID_IAsyncOp_AppCapStatus,
  WRT_RESULT_UINT32,
  FALSE,
  &IID_AsyncOpCompleted_AppCapStatus,
  nullptr,
};

typedef struct APP_CAPABILITY {
  WRT_AGILE Object;
  SRWLOCK Lock;
  HSTRING Name;
  HSTRING DisplayMessage;
  WRT_EVENT Changed;
} APP_CAPABILITY;

static APP_CAPABILITY *cap_of(void *iface)
{
  return (APP_CAPABILITY *)((WRT_IFACE *)iface)->Owner;
}

static HRESULT STDMETHODCALLTYPE cap_get_name(void *This, HSTRING *out)
{
  if (!out) {
    return E_POINTER;
  }
  APP_CAPABILITY *cap = cap_of(This);
  return WindowsDuplicateString(cap->Name, out);
}

static HRESULT STDMETHODCALLTYPE cap_get_user(void *This, void **out)
{
  if (!out) {
    return E_POINTER;
  }
  *out = nullptr;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cap_request_access_async(
  void *This,
  void **operation
)
{
  if (!operation) {
    return E_POINTER;
  }
  return WrtAsyncCompleted(
    &g_access_async_type, S_OK, CAP_ACCESS_ALLOWED, nullptr, operation
  );
}

static HRESULT STDMETHODCALLTYPE cap_check_access(void *This, INT32 *out)
{
  if (!out) {
    return E_POINTER;
  }
  *out = CAP_ACCESS_ALLOWED;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cap_add_changed(
  void *This,
  IWrtEventHandler *handler,
  EventRegistrationToken *token
)
{
  return WrtEventAdd(&cap_of(This)->Changed, handler, token);
}

static HRESULT STDMETHODCALLTYPE cap_remove_changed(
  void *This,
  EventRegistrationToken token
)
{
  return WrtEventRemove(&cap_of(This)->Changed, token);
}

static HRESULT STDMETHODCALLTYPE cap_get_display_message(
  void *This,
  HSTRING *out
)
{
  if (!out) {
    return E_POINTER;
  }
  APP_CAPABILITY *cap = cap_of(This);
  AcquireSRWLockShared(&cap->Lock);
  HRESULT hr = WindowsDuplicateString(cap->DisplayMessage, out);
  ReleaseSRWLockShared(&cap->Lock);
  return hr;
}

static HRESULT STDMETHODCALLTYPE cap_put_display_message(
  void *This,
  HSTRING value
)
{
  HSTRING copy = nullptr;
  if (value) {
    HRESULT hr = WindowsDuplicateString(value, &copy);
    if (FAILED(hr)) {
      return hr;
    }
  }
  APP_CAPABILITY *cap = cap_of(This);
  AcquireSRWLockExclusive(&cap->Lock);
  HSTRING old = cap->DisplayMessage;
  cap->DisplayMessage = copy;
  ReleaseSRWLockExclusive(&cap->Lock);
  if (old) {
    WindowsDeleteString(old);
  }
  return S_OK;
}

static void cap_destroy(WRT_OBJECT *object)
{
  APP_CAPABILITY *cap = (APP_CAPABILITY *)object;
  WrtEventClear(&cap->Changed);
  if (cap->Name) {
    WindowsDeleteString(cap->Name);
  }
  if (cap->DisplayMessage) {
    WindowsDeleteString(cap->DisplayMessage);
  }
  HeapFree(GetProcessHeap(), 0, cap);
}

static const void *const g_cap_vtbl[] = {
  WRT_SLOTS_INSPECTABLE,
  cap_get_name,
  cap_get_user,
  cap_request_access_async,
  cap_check_access,
  cap_add_changed,
  cap_remove_changed,
};

static const void *const g_cap2_vtbl[] = {
  WRT_SLOTS_INSPECTABLE,
  cap_get_display_message,
  cap_put_display_message,
};

static const WRT_CLASS g_cap_class = {
  g_class_name,
  2,
  {&IID_IAppCapability, &IID_IAppCapability2},
  0,
  cap_destroy,
};

static HRESULT make_capability(HSTRING name, void **out)
{
  if (!out) {
    return E_POINTER;
  }
  *out = nullptr;
  UINT32 len = 0;
  const WCHAR *raw = WindowsGetStringRawBuffer(name, &len);
  if (!raw || !len) {
    return E_INVALIDARG;
  }

  APP_CAPABILITY *cap = HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*cap)
  );
  if (!cap) {
    return E_OUTOFMEMORY;
  }

  HRESULT hr = WindowsDuplicateString(name, &cap->Name);
  if (FAILED(hr)) {
    HeapFree(GetProcessHeap(), 0, cap);
    return hr;
  }

  InitializeSRWLock(&cap->Lock);
  const void *vtables[] = {g_cap_vtbl, g_cap2_vtbl};
  WrtAgileInit(&cap->Object, &g_cap_class, vtables);
  *out = WrtAgileIface(&cap->Object);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE factory_activate(
  void *This,
  IInspectable **out
)
{
  if (out) {
    *out = nullptr;
  }
  return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE statics_req_caps(
  void *This,
  void *names,
  void **op
)
{
  if (op) {
    *op = nullptr;
  }
  return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE statics_req_caps_user(
  void *This,
  void *user,
  void *names,
  void **op
)
{
  if (op) {
    *op = nullptr;
  }
  return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE statics_create(
  void *This,
  HSTRING name,
  void **out
)
{
  return make_capability(name, out);
}

static HRESULT STDMETHODCALLTYPE statics_create_pid_user(
  void *This,
  void *user,
  HSTRING name,
  UINT32 pid,
  void **out
)
{
  return make_capability(name, out);
}

static const void *const g_factory_vtbl[] = {
  WRT_SLOTS_INSPECTABLE,
  factory_activate,
};

static const void *const g_statics_vtbl[] = {
  WRT_SLOTS_INSPECTABLE,
  statics_req_caps,
  statics_req_caps_user,
  statics_create,
  statics_create_pid_user,
};

static void factory_destroy(WRT_OBJECT *object)
{
  HeapFree(GetProcessHeap(), 0, object);
}

static const WRT_CLASS g_factory_class = {
  nullptr,
  2,
  {&IID_IActivationFactory, &IID_IAppCapabilityStatics},
  0,
  factory_destroy,
};

static BOOL name_is(HSTRING class_id, const WCHAR *expected)
{
  UINT32 length = 0;
  const WCHAR *text = WindowsGetStringRawBuffer(class_id, &length);
  return text && length == wcslen(expected) &&
    !memcmp(text, expected, length * sizeof(WCHAR));
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(instance);
  }
  return TRUE;
}

HRESULT WINAPI DllGetActivationFactory(
  HSTRING class_id,
  IActivationFactory **factory
)
{
  if (!factory) {
    return E_POINTER;
  }
  *factory = nullptr;
  if (!name_is(class_id, g_class_name)) {
    RoOriginateError(CLASS_E_CLASSNOTAVAILABLE, class_id);
    return CLASS_E_CLASSNOTAVAILABLE;
  }

  WRT_AGILE *f = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*f));
  if (!f) {
    return E_OUTOFMEMORY;
  }
  const void *vtables[] = {g_factory_vtbl, g_statics_vtbl};
  WrtAgileInit(f, &g_factory_class, vtables);
  *factory = (IActivationFactory *)WrtAgileIface(f);
  return S_OK;
}

HRESULT WINAPI DllCanUnloadNow(void)
{
  return S_FALSE;
}
