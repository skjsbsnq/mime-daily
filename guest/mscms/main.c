#include "mscms_private.h"

BOOL WINAPI GetColorProfileHeader(HANDLE profile, PROFILEHEADER *header);
BOOL WINAPI GetColorDirectoryW(
  const WCHAR *machine, WCHAR *buffer, DWORD *size);

int _fltused = 0x9875;

static volatile LONG g_mscms_lock_count;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, PVOID reserved)
{
  (void)instance;
  (void)reason;
  (void)reserved;
  return TRUE;
}

HRESULT WINAPI DllCanUnloadNow(void)
{
  return InterlockedCompareExchange(&g_mscms_lock_count, 0, 0) == 0
    ? S_OK
    : S_FALSE;
}

HRESULT WINAPI DllGetClassObject(const GUID *clsid, const GUID *iid, void **out)
{
  (void)clsid;
  (void)iid;

  if (out) {
    *out = nullptr;
  }

  return CLASS_E_CLASSNOTAVAILABLE;
}

static BOOL write_ps2_bytes(
  const char *text, BYTE *buffer, DWORD *size, BOOL *binary)
{
  if (binary) {
    *binary = FALSE;
  }

  DWORD needed = (DWORD)strlen(text) + 1;

  if (!buffer || *size < needed) {
    *size = needed;
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return FALSE;
  }

  memcpy(buffer, text, needed);
  *size = needed;
  return TRUE;
}

BOOL WINAPI GetPS2ColorSpaceArray(
  HANDLE profile, DWORD intent, DWORD type, BYTE *buffer, DWORD *size,
  BOOL *binary)
{
  (void)intent;
  (void)type;

  if (!profile || !size) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  PROFILEHEADER hdr = {0};

  if (!GetColorProfileHeader(profile, &hdr)) {
    return FALSE;
  }

  static const char csa_rgb[] =
    "[/CIEBasedABC << /WhitePoint [0.9505 1.0000 1.0890] "
    "/MatrixLMN [0.4124 0.2126 0.0193 0.3576 0.7152 0.1192 "
    "0.1805 0.0722 0.9505] >>]";
  static const char csa_gray[] =
    "[/CIEBasedA << /WhitePoint [0.9505 1.0000 1.0890] >>]";
  const char *text =
    (hdr.phDataColorSpace == 0x47524159u) ? csa_gray : csa_rgb;
  return write_ps2_bytes(text, buffer, size, binary);
}

BOOL WINAPI GetPS2ColorRenderingIntent(
  HANDLE profile, DWORD intent, BYTE *buffer, DWORD *size)
{
  if (!profile || !size) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  PROFILEHEADER hdr = {0};

  if (!GetColorProfileHeader(profile, &hdr)) {
    return FALSE;
  }

  static const char *const intents[4] = {
    "/Perceptual",
    "/RelativeColorimetric",
    "/Saturation",
    "/AbsoluteColorimetric",
  };
  const char *text = intents[intent < 4 ? intent : 0];
  return write_ps2_bytes(text, buffer, size, nullptr);
}

BOOL WINAPI GetPS2ColorRenderingDictionary(
  HANDLE profile, DWORD intent, BYTE *buffer, DWORD *size, BOOL *binary)
{
  (void)intent;

  if (!profile || !size) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  PROFILEHEADER hdr = {0};

  if (!GetColorProfileHeader(profile, &hdr)) {
    return FALSE;
  }

  static const char crd_text[] =
    "<< /ColorRenderingType 1 /WhitePoint [0.9505 1.0000 1.0890] "
    "/MatrixPQR [0.8951 -0.7502 0.0389 0.2664 1.7135 -0.0685 "
    "-0.1614 0.0367 1.0296] >>";
  return write_ps2_bytes(crd_text, buffer, size, binary);
}

BOOL WINAPI DeviceRenameEvent(
  const WCHAR *machine, const WCHAR *old_name, const WCHAR *new_name)
{
  (void)machine;

  if (!old_name || !new_name || !old_name[0] || !new_name[0]) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  return TRUE;
}

DWORD WINAPI SpoolerCopyFileEvent(
  const WCHAR *printer, const WCHAR *key, DWORD event)
{
  (void)key;
  (void)event;

  if (!printer || !printer[0]) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  return TRUE;
}

DWORD WINAPI GenerateCopyFilePaths(
  const WCHAR *printer, const WCHAR *directory, BYTE *client_info,
  DWORD level, WCHAR *source, DWORD *source_size, WCHAR *target,
  DWORD *target_size, DWORD flags)
{
  (void)client_info;
  (void)level;
  (void)flags;

  if (!printer || !directory || !source_size || !target_size) {
    return ERROR_INVALID_PARAMETER;
  }

  WCHAR color_dir[MAX_PATH];
  DWORD color_bytes = sizeof(color_dir);

  if (!GetColorDirectoryW(nullptr, color_dir, &color_bytes)) {
    wcscpy(color_dir, L"C:\\Windows\\System32\\spool\\drivers\\color");
  }

  DWORD need = (DWORD)wcslen(color_dir) + 1;

  if ((source && *source_size < need) || (target && *target_size < need)) {
    *source_size = need;
    *target_size = need;
    return ERROR_INSUFFICIENT_BUFFER;
  }

  if (source) {
    wcscpy(source, color_dir);
  }

  if (target) {
    wcscpy(target, color_dir);
  }

  *source_size = need;
  *target_size = need;
  return ERROR_SUCCESS;
}
