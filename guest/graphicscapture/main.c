#include "../combase/combase_private.h"

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(instance);
  }
  return TRUE;
}

static BOOL match_class(LPCWSTR name, UINT32 length, LPCWSTR target)
{
  return name && length == wcslen(target) &&
    !memcmp(name, target, length * sizeof(WCHAR));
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
  UINT32 length = 0;
  LPCWSTR name = WindowsGetStringRawBuffer(class_id, &length);
  if (match_class(name, length, CbCaptureSessionClass)) {
    return CbCaptureSessionFactory(&IID_IActivationFactory, (void **)factory);
  }
  if (match_class(name, length, CbCaptureItemClass)) {
    return CbCaptureItemFactory(&IID_IActivationFactory, (void **)factory);
  }
  if (match_class(name, length, CbCapturePoolClass)) {
    return CbCapturePoolFactory(&IID_IActivationFactory, (void **)factory);
  }
  return CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI DllCanUnloadNow(void)
{
  return S_FALSE;
}
