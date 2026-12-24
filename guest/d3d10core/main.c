#include <mime/win32/winbase.h>

HRESULT D3d10CoreCreateDeviceImpl(
  void *factory,
  void *adapter,
  UINT flags,
  UINT level,
  BOOL is_10_1,
  void **device
);

DECLSPEC_EXPORT HRESULT WINAPI D3D10CoreCreateDevice(
  void *factory,
  void *adapter,
  UINT flags,
  UINT level,
  void **device
)
{
  return D3d10CoreCreateDeviceImpl(
    factory,
    adapter,
    flags,
    level,
    FALSE,
    device
  );
}
