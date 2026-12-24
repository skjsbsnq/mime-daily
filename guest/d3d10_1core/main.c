#include <mime/win32/winbase.h>
#include <mime/win32/d3d10_1.h>

HRESULT D3d10CoreCreateDeviceImpl(
  void *factory,
  void *adapter,
  UINT flags,
  UINT level,
  BOOL is_10_1,
  void **device
);

DECLSPEC_EXPORT HRESULT WINAPI D3D10CoreCreateDevice1(
  void *factory,
  void *adapter,
  UINT flags,
  UINT level,
  UINT sdk,
  void *reserved,
  void **device
)
{
  if (sdk && sdk != D3D10_1_SDK_VERSION && sdk != D3D10_SDK_VERSION) {
    if (device)
      *device = nullptr;
    return E_INVALIDARG;
  }

  return D3d10CoreCreateDeviceImpl(
    factory,
    adapter,
    flags,
    level,
    TRUE,
    device
  );
}
