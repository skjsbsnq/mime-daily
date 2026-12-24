#include <mime/win32/winbase.h>
#include <mime/win32/sspi.h>
#include <mime/ntapi.h>
#include <mime/ntrtl.h>

static volatile LONG g_disable_rkh;

static BOOLEAN read_rkh_enabled(void)
{
  LONG state = g_disable_rkh;

  if (!state) {
    static WCHAR path[] =
      L"\\REGISTRY\\MACHINE\\SYSTEM\\CurrentControlSet\\Control\\Lsa\\MSV1_0";
    UNICODE_STRING key_name = {
      (USHORT)(sizeof(path) - sizeof(WCHAR)),
      (USHORT)sizeof(path),
      path,
    };
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &key_name, OBJ_CASE_INSENSITIVE, nullptr,
                               nullptr);
    HANDLE key = nullptr;
    NTSTATUS status = NtOpenKey(&key, KEY_READ, &oa);

    if (!NT_SUCCESS(status)) {
      state = status == STATUS_OBJECT_NAME_NOT_FOUND ? 1 : 2;
    }
    else {
      static WCHAR val_buf[] = L"DisableHostToTarget";
      UNICODE_STRING val_name = {
        (USHORT)(sizeof(val_buf) - sizeof(WCHAR)),
        (USHORT)sizeof(val_buf),
        val_buf,
      };
      ULONG info[8];
      ULONG len = 0;
      status = NtQueryValueKey(key, &val_name, 2, info, sizeof(info), &len);
      NtClose(key);

      if (!NT_SUCCESS(status)) {
        state = status == STATUS_OBJECT_NAME_NOT_FOUND ? 1 : 2;
      }
      else if (info[1] == REG_DWORD && info[2] >= sizeof(ULONG)) {
        state = info[3] ? 2 : 1;
      }
      else {
        state = 2;
      }
    }

    g_disable_rkh = state;
  }

  return state == 1;
}

__declspec(dllexport) BOOLEAN WINAPI SspiGetComputerNameForSPN(
  PCWSTR target, PWSTR *computer_name)
{
  if (!target || !computer_name) {
    return FALSE;
  }

  *computer_name = nullptr;

  if (!read_rkh_enabled()) {
    return FALSE;
  }

  PCWSTR p = target;

  if (p[0] == L'\\' && p[1] == L'\\') {
    p += 2;
  }

  if (p[0] == L'.' && !p[1]) {
    PWSTR out = LocalAlloc(LMEM_ZEROINIT, 11 * sizeof(WCHAR));
    *computer_name = out;

    if (!out) {
      return FALSE;
    }

    wcscpy(out, L"localhost");
    return TRUE;
  }

  if (!p[0]) {
    return FALSE;
  }

  for (PCWSTR q = p; *q; q++) {
    if (*q == L'\\' || *q == L'/') {
      return FALSE;
    }
  }

  SIZE_T chars = wcslen(p);
  PWSTR out = LocalAlloc(LMEM_ZEROINIT, (chars + 1) * sizeof(WCHAR));
  *computer_name = out;

  if (!out) {
    return FALSE;
  }

  memcpy(out, p, chars * sizeof(WCHAR));
  return TRUE;
}

typedef struct SSPI_PACKED_CREDS {
  USHORT cbHeaderLength;
  USHORT cbStructureLength;
  GUID CredType;
  ULONG ByteArrayOffset;
  USHORT ByteArrayLength;
} SSPI_PACKED_CREDS;

static bool sspi_range_ok(ULONG offset, ULONG length, ULONG total)
{
  return offset + length >= offset && offset + length <= total;
}

__declspec(dllexport) SECURITY_STATUS WINAPI SspiUnmarshalAuthIdentityInternal(
  ULONG length, PCHAR bytes, PSEC_WINNT_AUTH_IDENTITY_OPAQUE *identity,
  PULONG consumed)
{
  if (!identity) {
    return SEC_E_INVALID_TOKEN;
  }

  *identity = nullptr;

  if (consumed) {
    *consumed = 0;
  }

  if (!bytes || length < sizeof(SEC_WINNT_AUTH_IDENTITY_EX2)) {
    return SEC_E_INVALID_TOKEN;
  }

  const SEC_WINNT_AUTH_IDENTITY_EX2 *e =
    (const SEC_WINNT_AUTH_IDENTITY_EX2 *)bytes;
  ULONG size = e->cbStructureLength;

  if (e->Version != SEC_WINNT_AUTH_IDENTITY_VERSION_2 ||
      e->cbHeaderLength < sizeof(*e) ||
      size < e->cbHeaderLength ||
      size > 0xFFF7u ||
      size > length) {
    return SEC_E_INVALID_TOKEN;
  }

  if (!sspi_range_ok(e->UserOffset, e->UserLength, size) ||
      !sspi_range_ok(e->DomainOffset, e->DomainLength, size) ||
      !sspi_range_ok(e->PackageListOffset, e->PackageListLength, size) ||
      !sspi_range_ok(
        e->PackedCredentialsOffset, e->PackedCredentialsLength, size)) {
    return SEC_E_INVALID_TOKEN;
  }

  if (e->PackedCredentialsOffset) {
    if (e->PackedCredentialsLength < sizeof(SSPI_PACKED_CREDS)) {
      return SEC_E_INVALID_TOKEN;
    }

    const SSPI_PACKED_CREDS *p =
      (const SSPI_PACKED_CREDS *)((const UCHAR *)e +
                                  e->PackedCredentialsOffset);

    if (p->cbHeaderLength < sizeof(*p) ||
        p->cbStructureLength > e->PackedCredentialsLength ||
        !sspi_range_ok(
          p->ByteArrayOffset, p->ByteArrayLength, p->cbStructureLength)) {
      return SEC_E_INVALID_TOKEN;
    }
  }
  else if (e->PackedCredentialsLength) {
    return SEC_E_INVALID_TOKEN;
  }

  PVOID copy = LocalAlloc(LMEM_FIXED, size);

  if (!copy) {
    return SEC_E_INSUFFICIENT_MEMORY;
  }

  memcpy(copy, e, size);
  *identity = copy;

  if (consumed) {
    *consumed = size;
  }

  return SEC_E_OK;
}

__declspec(dllexport) ULONG WINAPI SecCacheSspiPackages(void)
{
  static WCHAR cache_path[] =
    L"\\REGISTRY\\MACHINE\\SYSTEM\\CurrentControlSet\\Control\\Lsa\\SspiCache";
  UNICODE_STRING key_name = {
    (USHORT)(sizeof(cache_path) - sizeof(WCHAR)),
    (USHORT)sizeof(cache_path),
    cache_path,
  };
  OBJECT_ATTRIBUTES oa;
  InitializeObjectAttributes(
    &oa, &key_name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
  HANDLE key = nullptr;
  ULONG disp = 0;
  NTSTATUS st = NtCreateKey(
    &key, KEY_READ | KEY_WRITE, &oa, 0, nullptr, 0, &disp);

  if (!NT_SUCCESS(st)) {
    st = NtOpenKey(&key, KEY_READ, &oa);

    if (!NT_SUCCESS(st)) {
      return RtlNtStatusToDosError(st);
    }
  }

  NtClose(key);
  return ERROR_SUCCESS;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
  return TRUE;
}
