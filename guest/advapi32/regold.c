#include "advapi32_private.h"

/*
 * the registry functions windows keeps in advapi32 itself, which mime's kernelbase also exported. the kernelbase of a
 * 32-bit process is microsoft's and has only the extended forms, so the 32-bit advapi32 has them here. the behaviour
 * is that of guest/kernelbase/registry.c.
 */

/*
 * kept behind a switch: local advapi32.def (x64 and x86) forwards these old registry
 * entry points to kernelbase, and defining them here collides with the kernel32 import
 * library when other advapi32 sources call them through the forwarder. the 32-bit
 * fallbacks stay available if the forwarding exports are ever changed.
 */
#if defined(MIME_ADVAPI32_LEGACY_REG_WRAPPERS)
ADVAPI LSTATUS WINAPI RegOpenKeyW(HKEY key, LPCWSTR subkey, HKEY *result)
{
    if (!result)
        return ERROR_INVALID_PARAMETER;
    if (!subkey || !*subkey) {
        *result = key;
        return ERROR_SUCCESS;
    }
    return RegOpenKeyExW(key, subkey, 0, MAXIMUM_ALLOWED, result);
}

ADVAPI LSTATUS WINAPI RegOpenKeyA(HKEY key, LPCSTR subkey, HKEY *result)
{
    if (!result)
        return ERROR_INVALID_PARAMETER;
    if (!subkey || !*subkey) {
        *result = key;
        return ERROR_SUCCESS;
    }
    return RegOpenKeyExA(key, subkey, 0, MAXIMUM_ALLOWED, result);
}

ADVAPI LSTATUS WINAPI RegCreateKeyW(HKEY key, LPCWSTR subkey, HKEY *result)
{
    if (!result)
        return ERROR_INVALID_PARAMETER;
    if (!subkey || !*subkey) {
        *result = key;
        return ERROR_SUCCESS;
    }
    return RegCreateKeyExW(key, subkey, 0, nullptr, 0, MAXIMUM_ALLOWED, nullptr, result, nullptr);
}

ADVAPI LSTATUS WINAPI RegCreateKeyA(HKEY key, LPCSTR subkey, HKEY *result)
{
    if (!result)
        return ERROR_INVALID_PARAMETER;
    if (!subkey || !*subkey) {
        *result = key;
        return ERROR_SUCCESS;
    }
    return RegCreateKeyExA(key, subkey, 0, nullptr, 0, MAXIMUM_ALLOWED, nullptr, result, nullptr);
}

ADVAPI LSTATUS WINAPI RegDeleteKeyW(HKEY key, LPCWSTR subkey)
{
    return RegDeleteKeyExW(key, subkey, 0, 0);
}

ADVAPI LSTATUS WINAPI RegDeleteKeyA(HKEY key, LPCSTR subkey)
{
    return RegDeleteKeyExA(key, subkey, 0, 0);
}

ADVAPI LSTATUS WINAPI RegEnumKeyW(HKEY key, DWORD index, LPWSTR name, DWORD size)
{
    DWORD n = size;
    return RegEnumKeyExW(key, index, name, &n, nullptr, nullptr, nullptr, nullptr);
}

ADVAPI LSTATUS WINAPI RegEnumKeyA(HKEY key, DWORD index, LPSTR name, DWORD size)
{
    DWORD n = size;
    return RegEnumKeyExA(key, index, name, &n, nullptr, nullptr, nullptr, nullptr);
}

ADVAPI LSTATUS WINAPI RegCopyTreeA(HKEY source, LPCSTR subkey, HKEY destination)
{
    PWSTR wide = subkey ? AdvAnsiToWide(subkey) : nullptr;
    if (subkey && !wide)
        return ERROR_NOT_ENOUGH_MEMORY;
    LSTATUS error = RegCopyTreeW(source, wide, destination);
    AdvFree(wide);
    return error;
}

ADVAPI LSTATUS WINAPI RegSaveKeyW(HKEY key, LPCWSTR file, LPSECURITY_ATTRIBUTES attributes)
{
    return RegSaveKeyExW(key, file, attributes, 1);
}

ADVAPI LSTATUS WINAPI RegSaveKeyA(HKEY key, LPCSTR file, LPSECURITY_ATTRIBUTES attributes)
{
    return RegSaveKeyExA(key, file, attributes, 1);
}

/* there are no hive files here: replacing one needs a privilege no token holds. */
ADVAPI LSTATUS WINAPI RegReplaceKeyW(HKEY key, LPCWSTR subkey, LPCWSTR new_file, LPCWSTR old_file)
{
    if (key == HKEY_PERFORMANCE_DATA)
        return ERROR_INVALID_HANDLE;
    if (!new_file || !old_file)
        return ERROR_INVALID_PARAMETER;
    return ERROR_PRIVILEGE_NOT_HELD;
}

ADVAPI LSTATUS WINAPI RegReplaceKeyA(HKEY key, LPCSTR subkey, LPCSTR new_file, LPCSTR old_file)
{
    PWSTR sub = subkey ? AdvAnsiToWide(subkey) : nullptr, new_wide = new_file ? AdvAnsiToWide(new_file) : nullptr,
          old_wide = old_file ? AdvAnsiToWide(old_file) : nullptr;
    LSTATUS error = ERROR_NOT_ENOUGH_MEMORY;
    if ((!subkey || sub) && (!new_file || new_wide) && (!old_file || old_wide))
        error = RegReplaceKeyW(key, sub, new_wide, old_wide);
    AdvFree(sub);
    AdvFree(new_wide);
    AdvFree(old_wide);
    return error;
}

#endif

WINBASEAPI LSTATUS WINAPI RegLoadKeyW(
  HKEY key, LPCWSTR subkey, LPCWSTR file);
WINBASEAPI LSTATUS WINAPI RegUnLoadKeyW(HKEY key, LPCWSTR subkey);
ADVAPI LSTATUS WINAPI RegSetKeySecurity(
  HKEY key, SECURITY_INFORMATION info, PSECURITY_DESCRIPTOR sd);
ADVAPI LSTATUS WINAPI RegGetKeySecurity(
  HKEY key, SECURITY_INFORMATION info, PSECURITY_DESCRIPTOR sd, LPDWORD size);

typedef struct RPC_SECURITY_DESCRIPTOR_RAW {
  PBYTE lpSecurityDescriptor;
  DWORD cbInSecurityDescriptor;
  DWORD cbOutSecurityDescriptor;
} RPC_SECURITY_DESCRIPTOR_RAW;

typedef struct RPC_SECURITY_ATTRIBUTES_RAW {
  DWORD nLength;
  RPC_SECURITY_DESCRIPTOR_RAW RpcSecurityDescriptor;
  BOOLEAN bInheritHandle;
} RPC_SECURITY_ATTRIBUTES_RAW;

typedef struct PERF_DATA_BLOCK_RAW {
  WCHAR Signature[4];
  DWORD LittleEndian;
  DWORD Version;
  DWORD Revision;
  DWORD TotalByteLength;
  DWORD HeaderLength;
  DWORD NumObjectTypes;
  LONG DefaultObject;
  SYSTEMTIME SystemTime;
  LARGE_INTEGER PerfTime;
  LARGE_INTEGER PerfFreq;
  LARGE_INTEGER PerfTime100nSec;
  DWORD SystemNameLength;
  DWORD SystemNameOffset;
} PERF_DATA_BLOCK_RAW;

static HKEY untag_remote_key(HKEY key)
{
  ULONG_PTR v = (ULONG_PTR)key;
  if (v >= (ULONG_PTR)HKEY_CLASSES_ROOT &&
      v <= (ULONG_PTR)HKEY_DYN_DATA) {
    return key;
  }
  return (HKEY)(v & ~(ULONG_PTR)1);
}

static PWSTR dup_ustr(const UNICODE_STRING *u)
{
  if (!u || !u->Buffer || !u->Length) {
    return nullptr;
  }
  SIZE_T chars = u->Length / sizeof(WCHAR);
  while (chars && u->Buffer[chars - 1] == 0) {
    chars--;
  }
  PWSTR out = AdvAlloc((chars + 1) * sizeof(WCHAR));
  if (!out) {
    return nullptr;
  }
  memcpy(out, u->Buffer, chars * sizeof(WCHAR));
  out[chars] = 0;
  return out;
}

static LSTATUS write_ustr(PUNICODE_STRING dst, PCWSTR src, DWORD chars)
{
  if (!dst) {
    return ERROR_SUCCESS;
  }
  SIZE_T bytes = ((SIZE_T)chars + 1) * sizeof(WCHAR);
  if (!dst->Buffer || dst->MaximumLength < bytes) {
    dst->Length = (USHORT)bytes;
    return ERROR_MORE_DATA;
  }
  memcpy(dst->Buffer, src, bytes);
  dst->Length = (USHORT)bytes;
  return ERROR_SUCCESS;
}

ADVAPI void WINAPI MIDL_user_free_Ext(void *ptr)
{
  if (ptr) {
    LocalFree(ptr);
  }
}

ADVAPI LSTATUS WINAPI BaseRegCloseKey(HKEY *phkey)
{
  if (!phkey || !*phkey) {
    return ERROR_INVALID_HANDLE;
  }
  HKEY raw = untag_remote_key(*phkey);
  *phkey = nullptr;
  return RegCloseKey(raw);
}

ADVAPI LSTATUS WINAPI BaseRegOpenKey(
  HKEY key, PUNICODE_STRING subkey, DWORD options, REGSAM sam, HKEY *result)
{
  if (!result) {
    return ERROR_INVALID_PARAMETER;
  }
  *result = nullptr;
  PWSTR sub = dup_ustr(subkey);
  if (subkey && subkey->Length && !sub) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }
  LSTATUS st = RegOpenKeyExW(
    untag_remote_key(key), sub ? sub : L"", options, sam, result);
  AdvFree(sub);
  return st;
}

ADVAPI LSTATUS WINAPI BaseRegCreateKey(
  HKEY key, PUNICODE_STRING subkey, PUNICODE_STRING klass, DWORD options,
  REGSAM sam, PVOID sec_attr, HKEY *result, LPDWORD disp)
{
  if (!result) {
    return ERROR_INVALID_PARAMETER;
  }
  *result = nullptr;
  PWSTR sub = dup_ustr(subkey);
  PWSTR cls = dup_ustr(klass);
  SECURITY_ATTRIBUTES sa = {};
  LPSECURITY_ATTRIBUTES psa = nullptr;
  if (sec_attr) {
    const RPC_SECURITY_ATTRIBUTES_RAW *rsa =
      (const RPC_SECURITY_ATTRIBUTES_RAW *)sec_attr;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = rsa->RpcSecurityDescriptor.lpSecurityDescriptor;
    sa.bInheritHandle = rsa->bInheritHandle ? TRUE : FALSE;
    psa = &sa;
  }
  LSTATUS st = RegCreateKeyExW(
    untag_remote_key(key), sub ? sub : L"", 0, cls, options, sam, psa, result,
    disp);
  AdvFree(sub);
  AdvFree(cls);
  return st;
}

ADVAPI LSTATUS WINAPI BaseRegDeleteKeyEx(
  HKEY key, PUNICODE_STRING subkey, REGSAM sam, DWORD reserved)
{
  PWSTR sub = dup_ustr(subkey);
  if (!sub) {
    return ERROR_INVALID_PARAMETER;
  }
  LSTATUS st = RegDeleteKeyExW(untag_remote_key(key), sub, sam, reserved);
  AdvFree(sub);
  return st;
}

ADVAPI LSTATUS WINAPI BaseRegDeleteValue(HKEY key, PUNICODE_STRING value_name)
{
  PWSTR name = dup_ustr(value_name);
  LSTATUS st = RegDeleteValueW(untag_remote_key(key), name ? name : L"");
  AdvFree(name);
  return st;
}

ADVAPI LSTATUS WINAPI BaseRegFlushKey(HKEY key)
{
  return RegFlushKey(untag_remote_key(key));
}

ADVAPI LSTATUS WINAPI BaseRegGetVersion(HKEY key, LPDWORD version)
{
  if (!key) {
    return ERROR_INVALID_HANDLE;
  }
  if (!version) {
    return ERROR_INVALID_PARAMETER;
  }
  *version = 5;
  return ERROR_SUCCESS;
}

ADVAPI LSTATUS WINAPI BaseRegLoadKey(
  HKEY key, PUNICODE_STRING subkey, PUNICODE_STRING file)
{
  PWSTR sub = dup_ustr(subkey);
  PWSTR path = dup_ustr(file);
  LSTATUS st = ERROR_INVALID_PARAMETER;
  if (sub && path) {
    st = RegLoadKeyW(untag_remote_key(key), sub, path);
  }
  AdvFree(sub);
  AdvFree(path);
  return st;
}

ADVAPI LSTATUS WINAPI BaseRegUnLoadKey(HKEY key, PUNICODE_STRING subkey)
{
  PWSTR sub = dup_ustr(subkey);
  LSTATUS st = RegUnLoadKeyW(untag_remote_key(key), sub ? sub : L"");
  AdvFree(sub);
  return st;
}

ADVAPI LSTATUS WINAPI BaseRegRestoreKey(
  HKEY key, PUNICODE_STRING file, DWORD flags)
{
  PWSTR path = dup_ustr(file);
  if (!path) {
    return ERROR_INVALID_PARAMETER;
  }
  LSTATUS st = RegRestoreKeyW(untag_remote_key(key), path, flags);
  AdvFree(path);
  return st;
}

ADVAPI LSTATUS WINAPI BaseRegSaveKeyEx(
  HKEY key, PUNICODE_STRING file, PVOID sec_attr, DWORD flags)
{
  PWSTR path = dup_ustr(file);
  if (!path) {
    return ERROR_INVALID_PARAMETER;
  }
  LSTATUS st = RegSaveKeyExW(untag_remote_key(key), path, nullptr, flags);
  AdvFree(path);
  return st;
}

ADVAPI LSTATUS WINAPI BaseRegSetKeySecurity(
  HKEY key, SECURITY_INFORMATION si, PVOID sec_desc)
{
  if (!sec_desc) {
    return ERROR_INVALID_PARAMETER;
  }
  const RPC_SECURITY_DESCRIPTOR_RAW *rsd =
    (const RPC_SECURITY_DESCRIPTOR_RAW *)sec_desc;
  return RegSetKeySecurity(
    untag_remote_key(key), si, rsd->lpSecurityDescriptor);
}

ADVAPI LSTATUS WINAPI SafeBaseRegGetKeySecurity(
  HKEY key, SECURITY_INFORMATION si, PVOID sec_desc, LPDWORD needed)
{
  if (!sec_desc) {
    return ERROR_INVALID_PARAMETER;
  }
  RPC_SECURITY_DESCRIPTOR_RAW *rsd = (RPC_SECURITY_DESCRIPTOR_RAW *)sec_desc;
  DWORD size = rsd->cbInSecurityDescriptor;
  LSTATUS st = RegGetKeySecurity(
    untag_remote_key(key), si, rsd->lpSecurityDescriptor, &size);
  rsd->cbOutSecurityDescriptor = size;
  if (needed) {
    *needed = size;
  }
  return st;
}

ADVAPI LSTATUS WINAPI BaseRegSetValue(
  HKEY key, PUNICODE_STRING value_name, DWORD type, LPBYTE data,
  DWORD data_len)
{
  PWSTR name = dup_ustr(value_name);
  LSTATUS st = RegSetValueExW(
    untag_remote_key(key), name ? name : L"", 0, type, data, data_len);
  AdvFree(name);
  return st;
}

ADVAPI LSTATUS WINAPI RemoteRegEnumKeyWrapper(
  HKEY key, DWORD index, PUNICODE_STRING name, PUNICODE_STRING klass,
  PFILETIME last_write)
{
  if (!name) {
    return ERROR_INVALID_PARAMETER;
  }
  WCHAR nbuf[256];
  DWORD nlen = RTL_NUMBER_OF(nbuf);
  WCHAR cbuf[256];
  DWORD clen = RTL_NUMBER_OF(cbuf);
  LSTATUS st = RegEnumKeyExW(
    untag_remote_key(key), index, nbuf, &nlen, nullptr, klass ? cbuf : nullptr,
    klass ? &clen : nullptr, last_write);
  if (st != ERROR_SUCCESS) {
    return st;
  }
  st = write_ustr(name, nbuf, nlen);
  if (st == ERROR_SUCCESS && klass) {
    st = write_ustr(klass, cbuf, clen);
  }
  return st;
}

ADVAPI LSTATUS WINAPI RemoteRegEnumValueWrapper(
  HKEY key, DWORD index, PUNICODE_STRING name, LPDWORD type, LPBYTE data,
  LPDWORD data_len, LPDWORD len)
{
  if (!name) {
    return ERROR_INVALID_PARAMETER;
  }
  WCHAR nbuf[512];
  DWORD nlen = RTL_NUMBER_OF(nbuf);
  DWORD dlen = data_len ? *data_len : 0;
  LSTATUS st = RegEnumValueW(
    untag_remote_key(key), index, nbuf, &nlen, nullptr, type, data,
    data_len ? &dlen : nullptr);
  if (data_len) {
    *data_len = dlen;
  }
  if (len) {
    *len = dlen;
  }
  if (st != ERROR_SUCCESS) {
    return st;
  }
  return write_ustr(name, nbuf, nlen);
}

ADVAPI LSTATUS WINAPI RemoteRegQueryInfoKeyWrapper(
  HKEY key, PUNICODE_STRING klass, LPDWORD subkeys, LPDWORD max_subkey,
  LPDWORD max_class, LPDWORD values, LPDWORD max_val_name,
  LPDWORD max_val_data, LPDWORD sec_desc, PFILETIME last_write)
{
  WCHAR cbuf[256];
  DWORD clen = RTL_NUMBER_OF(cbuf);
  LSTATUS st = RegQueryInfoKeyW(
    untag_remote_key(key), klass ? cbuf : nullptr, klass ? &clen : nullptr,
    nullptr, subkeys, max_subkey, max_class, values, max_val_name,
    max_val_data, sec_desc, last_write);
  if (st == ERROR_SUCCESS && klass) {
    st = write_ustr(klass, cbuf, clen);
  }
  return st;
}

ADVAPI LSTATUS WINAPI RemoteRegQueryValueWrapper(
  HKEY key, PUNICODE_STRING value_name, LPDWORD type, LPBYTE data,
  LPDWORD data_len, LPDWORD len)
{
  PWSTR name = dup_ustr(value_name);
  DWORD dlen = data_len ? *data_len : 0;
  LSTATUS st = RegQueryValueExW(
    untag_remote_key(key), name ? name : L"", nullptr, type, data,
    data_len ? &dlen : nullptr);
  AdvFree(name);
  if (data_len) {
    *data_len = dlen;
  }
  if (len) {
    *len = dlen;
  }
  return st;
}

ADVAPI LSTATUS WINAPI RemoteRegQueryMultipleValuesWrapper(
  HKEY key, PVALENTW val_list, DWORD num_vals, LPWSTR buf, LPDWORD total_size)
{
  return RegQueryMultipleValuesW(
    untag_remote_key(key), val_list, num_vals, buf, total_size);
}

ADVAPI LSTATUS WINAPI RemoteRegQueryMultipleValues2Wrapper(
  HKEY key, PVALENTW val_list, DWORD num_vals, LPWSTR buf, LPDWORD total_size,
  LPDWORD required)
{
  DWORD sz = total_size ? *total_size : 0;
  LSTATUS st = RegQueryMultipleValuesW(
    untag_remote_key(key), val_list, num_vals, buf, &sz);
  if (required) {
    *required = sz;
  }
  if (total_size && st == ERROR_SUCCESS) {
    *total_size = sz;
  }
  return st;
}

ADVAPI LSTATUS WINAPI PerfRegCloseKey(HKEY *phkey)
{
  if (!phkey) {
    return ERROR_INVALID_PARAMETER;
  }
  return ERROR_SUCCESS;
}

ADVAPI LSTATUS WINAPI PerfRegEnumKey(
  HKEY key, DWORD index, PUNICODE_STRING name, LPDWORD reserved,
  PUNICODE_STRING klass, PFILETIME last_write)
{
  return ERROR_NO_MORE_ITEMS;
}

ADVAPI LSTATUS WINAPI PerfRegEnumValue(
  HKEY key, DWORD index, PUNICODE_STRING name, LPDWORD reserved, LPDWORD type,
  LPBYTE data, LPDWORD data_len, LPDWORD len)
{
  return ERROR_NO_MORE_ITEMS;
}

ADVAPI LSTATUS WINAPI PerfRegQueryInfoKey(
  HKEY key, PUNICODE_STRING klass, LPDWORD reserved, LPDWORD subkeys,
  LPDWORD max_subkey, LPDWORD max_class, LPDWORD values, LPDWORD max_val_name,
  LPDWORD max_val_data, LPDWORD sec_desc, PFILETIME last_write)
{
  if (subkeys) {
    *subkeys = 0;
  }
  if (max_subkey) {
    *max_subkey = 0;
  }
  if (max_class) {
    *max_class = 0;
  }
  if (values) {
    *values = 0;
  }
  if (max_val_name) {
    *max_val_name = 0;
  }
  if (max_val_data) {
    *max_val_data = 0;
  }
  if (sec_desc) {
    *sec_desc = 0;
  }
  if (last_write) {
    memset(last_write, 0, sizeof(*last_write));
  }
  if (klass && klass->Buffer && klass->MaximumLength >= sizeof(WCHAR)) {
    klass->Buffer[0] = 0;
    klass->Length = 0;
  }
  return ERROR_SUCCESS;
}

ADVAPI LSTATUS WINAPI PerfRegQueryValue(
  HKEY key, PUNICODE_STRING value_name, LPDWORD reserved, LPDWORD type,
  LPBYTE data, LPDWORD data_len, LPDWORD len)
{
  if (!data_len) {
    return ERROR_INVALID_PARAMETER;
  }

  PWSTR name = dup_ustr(value_name);
  BOOL want_names = name && (!_wcsnicmp(name, L"Counter", 7) ||
                             !_wcsnicmp(name, L"Help", 4) ||
                             !_wcsnicmp(name, L"Explain", 7));
  AdvFree(name);

  if (want_names) {
    static const WCHAR empty_multi[2] = {0, 0};
    if (type) {
      *type = REG_MULTI_SZ;
    }
    if (!data || *data_len < sizeof(empty_multi)) {
      *data_len = sizeof(empty_multi);
      if (len) {
        *len = 0;
      }
      return ERROR_MORE_DATA;
    }
    memcpy(data, empty_multi, sizeof(empty_multi));
    *data_len = sizeof(empty_multi);
    if (len) {
      *len = sizeof(empty_multi);
    }
    return ERROR_SUCCESS;
  }

  WCHAR comp[MAX_COMPUTERNAME_LENGTH + 1] = {};
  DWORD comp_chars = RTL_NUMBER_OF(comp);
  GetComputerNameW(comp, &comp_chars);
  DWORD name_bytes = (comp_chars + 1) * sizeof(WCHAR);
  DWORD header_len = (DWORD)((sizeof(PERF_DATA_BLOCK_RAW) + name_bytes + 7u) &
                             ~7u);

  if (type) {
    *type = REG_BINARY;
  }
  if (!data || *data_len < header_len) {
    *data_len = header_len;
    if (len) {
      *len = 0;
    }
    return ERROR_MORE_DATA;
  }

  memset(data, 0, header_len);
  PERF_DATA_BLOCK_RAW *blk = (PERF_DATA_BLOCK_RAW *)data;
  blk->Signature[0] = L'P';
  blk->Signature[1] = L'E';
  blk->Signature[2] = L'R';
  blk->Signature[3] = L'F';
  blk->LittleEndian = 1;
  blk->Version = 1;
  blk->Revision = 1;
  blk->TotalByteLength = header_len;
  blk->HeaderLength = header_len;
  blk->NumObjectTypes = 0;
  blk->DefaultObject = -1;
  GetSystemTime(&blk->SystemTime);
  QueryPerformanceCounter(&blk->PerfTime);
  QueryPerformanceFrequency(&blk->PerfFreq);
  FILETIME ft = {};
  GetSystemTimeAsFileTime(&ft);
  blk->PerfTime100nSec.LowPart = ft.dwLowDateTime;
  blk->PerfTime100nSec.HighPart = (LONG)ft.dwHighDateTime;
  blk->SystemNameLength = name_bytes;
  blk->SystemNameOffset = sizeof(PERF_DATA_BLOCK_RAW);
  memcpy(data + sizeof(PERF_DATA_BLOCK_RAW), comp, name_bytes);

  *data_len = header_len;
  if (len) {
    *len = header_len;
  }
  return ERROR_SUCCESS;
}

ADVAPI LSTATUS WINAPI PerfRegSetValue(
  HKEY key, LPWSTR value_name, DWORD reserved, DWORD type, LPBYTE data,
  DWORD data_len)
{
  return ERROR_ACCESS_DENIED;
}
