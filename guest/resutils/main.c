/*
 * resutils.dll, the helpers of the dlls that run resources of a cluster. there are no clusters here, so what the helpers
 * would work on is not there: a call that gives back a block or a handle gives none, a test is false, and the others say
 * they are not implemented. generated from the export table of windows, one function for each name.
 */
#include <mime/win32/winbase.h>
#include <mime/win32/winnls.h>
#include <rtl.h>

#define RESUTILS_EXPORT DECLSPEC_EXPORT
#define RPC_S_SERVER_UNAVAILABLE_ 1722u

#define CLUSPROP_SYNTAX_ENDMARK 0x00000000u
#define CLUSPROP_SYNTAX_NAME 0x00040003u
#define CLUSPROP_SYNTAX_LIST_VALUE_BINARY 0x00010001u
#define CLUSPROP_SYNTAX_LIST_VALUE_DWORD 0x00010002u
#define CLUSPROP_SYNTAX_LIST_VALUE_SZ 0x00010003u
#define CLUSPROP_SYNTAX_LIST_VALUE_EXPAND_SZ 0x00010004u
#define CLUSPROP_SYNTAX_LIST_VALUE_MULTI_SZ 0x00010005u
#define CLUSPROP_SYNTAX_LIST_VALUE_ULARGE_INTEGER 0x00010006u
#define CLUSPROP_SYNTAX_LIST_VALUE_LONG 0x00010007u
#define CLUSPROP_SYNTAX_LIST_VALUE_EXPANDED_SZ 0x00010008u
#define CLUSPROP_SYNTAX_LIST_VALUE_FILETIME 0x0001000Cu

#define CLUSPROP_FORMAT_MASK 0x0000FFFFu

static inline DWORD align4(DWORD n)
{
  return (n + 3u) & ~3u;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
  (void)instance;
  (void)reason;
  (void)reserved;
  return TRUE;
}

typedef struct _CLUS_WORKER {
  HANDLE hThread;
  BOOL Terminate;
} CLUS_WORKER, *PCLUS_WORKER;

typedef DWORD (WINAPI *PWORKER_START_ROUTINE)(
  PCLUS_WORKER worker, PVOID context
);

typedef struct WORKER_TRAMPOLINE {
  PCLUS_WORKER Worker;
  PWORKER_START_ROUTINE Start;
  PVOID Context;
} WORKER_TRAMPOLINE;

static DWORD WINAPI worker_thread_proc(PVOID param)
{
  WORKER_TRAMPOLINE *t = param;
  PCLUS_WORKER worker = t->Worker;
  PWORKER_START_ROUTINE start = t->Start;
  PVOID ctx = t->Context;
  HeapFree(GetProcessHeap(), 0, t);
  return start(worker, ctx);
}

RESUTILS_EXPORT DWORD WINAPI ClusWorkerCreate(
  PCLUS_WORKER worker,
  PWORKER_START_ROUTINE start,
  PVOID context
) {
  if (!worker || !start) {
    return ERROR_INVALID_PARAMETER;
  }

  WORKER_TRAMPOLINE *t = HeapAlloc(GetProcessHeap(), 0, sizeof(*t));
  if (!t) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  worker->Terminate = FALSE;
  worker->hThread = nullptr;
  t->Worker = worker;
  t->Start = start;
  t->Context = context;

  HANDLE h = CreateThread(nullptr, 0, worker_thread_proc, t, 0, nullptr);
  if (!h) {
    DWORD err = GetLastError();
    HeapFree(GetProcessHeap(), 0, t);
    return err ? err : ERROR_NOT_ENOUGH_MEMORY;
  }

  worker->hThread = h;
  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI ClusWorkerStart(
  PCLUS_WORKER worker,
  PWORKER_START_ROUTINE start,
  PVOID context
) {
  return ClusWorkerCreate(worker, start, context);
}

RESUTILS_EXPORT BOOL WINAPI ClusWorkerCheckTerminate(PCLUS_WORKER worker)
{
  if (!worker) {
    return TRUE;
  }

  return worker->Terminate != FALSE;
}

RESUTILS_EXPORT DWORD WINAPI ClusWorkerTerminateEx(
  PCLUS_WORKER worker,
  DWORD timeout_ms,
  BOOL wait_only
) {
  if (!worker) {
    return ERROR_INVALID_PARAMETER;
  }

  if (!worker->hThread) {
    return ERROR_SUCCESS;
  }

  if (!wait_only) {
    worker->Terminate = TRUE;
  }

  DWORD w = WaitForSingleObject(worker->hThread, timeout_ms);
  if (w == WAIT_OBJECT_0) {
    CloseHandle(worker->hThread);
    worker->hThread = nullptr;
    return ERROR_SUCCESS;
  }

  if (w == WAIT_TIMEOUT) {
    return ERROR_TIMEOUT;
  }

  return GetLastError();
}

RESUTILS_EXPORT VOID WINAPI ClusWorkerTerminate(PCLUS_WORKER worker)
{
  ClusWorkerTerminateEx(worker, INFINITE, FALSE);
}

RESUTILS_EXPORT DWORD WINAPI ClusWorkersTerminate(
  PCLUS_WORKER *workers,
  SIZE_T count,
  DWORD timeout_ms,
  BOOL wait_only
) {
  if (!workers && count) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD first_err = ERROR_SUCCESS;
  for (SIZE_T i = 0; i < count; i++) {
    if (workers[i] && !wait_only) {
      workers[i]->Terminate = TRUE;
    }
  }

  for (SIZE_T i = 0; i < count; i++) {
    if (workers[i]) {
      DWORD err = ClusWorkerTerminateEx(workers[i], timeout_ms, wait_only);
      if (err != ERROR_SUCCESS && first_err == ERROR_SUCCESS) {
        first_err = err;
      }
    }
  }

  return first_err;
}

RESUTILS_EXPORT PWSTR WINAPI ResUtilDupString(LPCWSTR in_str)
{
  if (!in_str) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  SIZE_T bytes = ((SIZE_T)lstrlenW(in_str) + 1) * sizeof(WCHAR);
  PWSTR out = LocalAlloc(LMEM_FIXED, bytes);
  if (!out) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return nullptr;
  }

  memcpy(out, in_str, bytes);
  return out;
}

RESUTILS_EXPORT BOOL WINAPI ResUtilIsPathValid(LPCWSTR path)
{
  if (!path || !*path) {
    return FALSE;
  }

  for (LPCWSTR p = path; *p; p++) {
    WCHAR c = *p;
    if (c == L'<' || c == L'>' || c == L'"' ||
        c == L'|' || c == L'?' || c == L'*') {
      return FALSE;
    }
  }

  return TRUE;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilCreateDirectoryTree(LPCWSTR path)
{
  if (!path || !*path) {
    return ERROR_INVALID_PARAMETER;
  }

  SIZE_T len = (SIZE_T)lstrlenW(path);
  if (len >= MAX_PATH) {
    return ERROR_FILENAME_EXCED_RANGE;
  }

  WCHAR buf[MAX_PATH];
  memcpy(buf, path, (len + 1) * sizeof(WCHAR));

  PWSTR p = buf;
  if (p[0] && p[1] == L':') {
    p += 2;
    if (*p == L'\\') {
      p++;
    }
  }

  for (; *p; p++) {
    if (*p == L'\\') {
      *p = 0;
      if (!CreateDirectoryW(buf, nullptr)) {
        DWORD err = GetLastError();
        if (err != ERROR_ALREADY_EXISTS) {
          return err;
        }
      }

      *p = L'\\';
    }
  }

  if (!CreateDirectoryW(buf, nullptr)) {
    DWORD err = GetLastError();
    if (err != ERROR_ALREADY_EXISTS) {
      return err;
    }
  }

  return ERROR_SUCCESS;
}

RESUTILS_EXPORT PWSTR WINAPI ResUtilExpandEnvironmentStrings(LPCWSTR src)
{
  if (!src) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  DWORD chars = ExpandEnvironmentStringsW(src, nullptr, 0);
  if (!chars) {
    return nullptr;
  }

  PWSTR out = LocalAlloc(LMEM_FIXED, (SIZE_T)chars * sizeof(WCHAR));
  if (!out) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return nullptr;
  }

  if (!ExpandEnvironmentStringsW(src, out, chars)) {
    LocalFree(out);
    return nullptr;
  }

  return out;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilFreeEnvironment(LPVOID env)
{
  if (!env) {
    return ERROR_INVALID_PARAMETER;
  }

  LocalFree(env);
  return ERROR_SUCCESS;
}

RESUTILS_EXPORT LPVOID WINAPI ResUtilGetEnvironmentWithNetName(HANDLE resource)
{
  (void)resource;
  LPWCH env = GetEnvironmentStringsW();
  if (!env) {
    return nullptr;
  }

  SIZE_T chars = 0;
  while (env[chars] || env[chars + 1]) {
    chars++;
  }

  chars += 2;
  LPVOID copy = LocalAlloc(LMEM_FIXED, chars * sizeof(WCHAR));
  if (copy) {
    memcpy(copy, env, chars * sizeof(WCHAR));
  }

  FreeEnvironmentStringsW(env);
  return copy;
}

RESUTILS_EXPORT DWORD WINAPI ClusterGetVolumePathName(
  LPCWSTR file_name, LPWSTR volume_path, DWORD cch_buffer
) {
  if (!file_name || !volume_path || !cch_buffer) {
    return ERROR_INVALID_PARAMETER;
  }

  if (!GetVolumePathNameW(file_name, volume_path, cch_buffer)) {
    return GetLastError();
  }

  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI ClusterGetVolumeNameForVolumeMountPoint(
  LPCWSTR mount_point, LPWSTR volume_name, DWORD cch_buffer
) {
  if (!mount_point || !volume_name || !cch_buffer) {
    return ERROR_INVALID_PARAMETER;
  }

  typedef BOOL (WINAPI *PFN_GET_VOL_NAME)(LPCWSTR, LPWSTR, DWORD);
  HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
  PFN_GET_VOL_NAME fn = k32
    ? (PFN_GET_VOL_NAME)(void *)GetProcAddress(
        k32, "GetVolumeNameForVolumeMountPointW"
      )
    : nullptr;
  if (!fn) {
    return ERROR_FILE_NOT_FOUND;
  }

  if (!fn(mount_point, volume_name, cch_buffer)) {
    return GetLastError();
  }

  return ERROR_SUCCESS;
}

RESUTILS_EXPORT BOOL WINAPI ClusterIsPathOnSharedVolume(LPCWSTR path)
{
  if (!path || !*path) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  SetLastError(ERROR_SUCCESS);
  return FALSE;
}

RESUTILS_EXPORT BOOL WINAPI ClusterIsClusterDisk(HANDLE disk_handle)
{
  if (!disk_handle || disk_handle == INVALID_HANDLE_VALUE) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  SetLastError(ERROR_SUCCESS);
  return FALSE;
}

static DWORD delete_key_tree_impl(HKEY root, LPCWSTR subkey)
{
  HKEY h = nullptr;
  LSTATUS st = RegOpenKeyExW(
    root, subkey, 0, KEY_READ | KEY_WRITE | DELETE, &h
  );
  if (st != ERROR_SUCCESS) {
    return (DWORD)st;
  }

  WCHAR child[256];
  for (;;) {
    DWORD len = RTL_NUMBER_OF(child);
    st = RegEnumKeyExW(
      h, 0, child, &len, nullptr, nullptr, nullptr, nullptr
    );
    if (st == ERROR_NO_MORE_ITEMS) {
      break;
    }

    if (st != ERROR_SUCCESS) {
      RegCloseKey(h);
      return (DWORD)st;
    }

    DWORD sub_err = delete_key_tree_impl(h, child);
    if (sub_err != ERROR_SUCCESS) {
      RegCloseKey(h);
      return sub_err;
    }
  }

  RegCloseKey(h);
  return (DWORD)RegDeleteKeyExW(root, subkey, 0, 0);
}

RESUTILS_EXPORT DWORD WINAPI ResUtilsDeleteKeyTree(
  HKEY key, LPCWSTR subkey, BOOL delete_root
) {
  (void)delete_root;
  if (!key || !subkey || !*subkey) {
    return ERROR_INVALID_PARAMETER;
  }

  return delete_key_tree_impl(key, subkey);
}

typedef struct _CLUSPROP_HEADER {
  DWORD Syntax;
  DWORD cbLength;
} CLUSPROP_HEADER;

static BOOL find_prop_value(
  const BYTE *list,
  DWORD list_size,
  LPCWSTR prop_name,
  DWORD *out_syntax,
  const BYTE **out_data,
  DWORD *out_len
) {
  if (!list || list_size < sizeof(DWORD) || !prop_name || !*prop_name) {
    return FALSE;
  }

  DWORD count = *(const DWORD *)list;
  DWORD pos = sizeof(DWORD);

  for (DWORD i = 0; i < count && pos + sizeof(CLUSPROP_HEADER) <= list_size;
       i++) {
    const CLUSPROP_HEADER *nh = (const CLUSPROP_HEADER *)(list + pos);
    if (nh->Syntax != CLUSPROP_SYNTAX_NAME) {
      return FALSE;
    }

    DWORD name_step = (DWORD)sizeof(CLUSPROP_HEADER) + align4(nh->cbLength);
    if (name_step > list_size - pos) {
      return FALSE;
    }

    LPCWSTR cur_name = (LPCWSTR)(list + pos + sizeof(CLUSPROP_HEADER));
    BOOL match = nh->cbLength >= sizeof(WCHAR) &&
                 !lstrcmpiW(cur_name, prop_name);
    pos += name_step;

    while (pos + sizeof(DWORD) <= list_size) {
      DWORD syn = *(const DWORD *)(list + pos);
      if (syn == CLUSPROP_SYNTAX_ENDMARK) {
        pos += sizeof(DWORD);
        break;
      }

      if (pos + sizeof(CLUSPROP_HEADER) > list_size) {
        return FALSE;
      }

      const CLUSPROP_HEADER *vh = (const CLUSPROP_HEADER *)(list + pos);
      DWORD val_step = (DWORD)sizeof(CLUSPROP_HEADER) + align4(vh->cbLength);
      if (val_step > list_size - pos) {
        return FALSE;
      }

      if (match) {
        *out_syntax = vh->Syntax;
        *out_data = list + pos + sizeof(CLUSPROP_HEADER);
        *out_len = vh->cbLength;
        return TRUE;
      }

      pos += val_step;
    }
  }

  return FALSE;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilVerifyPrivatePropertyList(
  const PVOID list, DWORD list_size
) {
  if (!list || list_size < sizeof(DWORD)) {
    return ERROR_INVALID_PARAMETER;
  }

  const BYTE *p = list;
  DWORD count = *(const DWORD *)p;
  DWORD pos = sizeof(DWORD);

  for (DWORD i = 0; i < count; i++) {
    if (pos + sizeof(CLUSPROP_HEADER) > list_size) {
      return ERROR_INVALID_DATA;
    }

    const CLUSPROP_HEADER *nh = (const CLUSPROP_HEADER *)(p + pos);
    if (nh->Syntax != CLUSPROP_SYNTAX_NAME) {
      return ERROR_INVALID_DATA;
    }

    DWORD step = (DWORD)sizeof(CLUSPROP_HEADER) + align4(nh->cbLength);
    if (step > list_size - pos) {
      return ERROR_INVALID_DATA;
    }

    pos += step;
    BOOL saw_end = FALSE;
    while (pos + sizeof(DWORD) <= list_size) {
      DWORD syn = *(const DWORD *)(p + pos);
      if (syn == CLUSPROP_SYNTAX_ENDMARK) {
        pos += sizeof(DWORD);
        saw_end = TRUE;
        break;
      }

      if (pos + sizeof(CLUSPROP_HEADER) > list_size) {
        return ERROR_INVALID_DATA;
      }

      const CLUSPROP_HEADER *vh = (const CLUSPROP_HEADER *)(p + pos);
      DWORD vstep = (DWORD)sizeof(CLUSPROP_HEADER) + align4(vh->cbLength);
      if (vstep > list_size - pos) {
        return ERROR_INVALID_DATA;
      }

      pos += vstep;
    }

    if (!saw_end) {
      return ERROR_INVALID_DATA;
    }
  }

  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilFindDwordProperty(
  const PVOID list, DWORD list_size, LPCWSTR name, LPDWORD value
) {
  DWORD syn = 0, len = 0;
  const BYTE *data = nullptr;
  if (!find_prop_value(list, list_size, name, &syn, &data, &len)) {
    return ERROR_FILE_NOT_FOUND;
  }

  if ((syn & CLUSPROP_FORMAT_MASK) !=
      (CLUSPROP_SYNTAX_LIST_VALUE_DWORD & CLUSPROP_FORMAT_MASK) ||
      len < sizeof(DWORD)) {
    return ERROR_INVALID_DATA;
  }

  if (value) {
    memcpy(value, data, sizeof(DWORD));
  }

  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilFindLongProperty(
  const PVOID list, DWORD list_size, LPCWSTR name, LPLONG value
) {
  DWORD syn = 0, len = 0;
  const BYTE *data = nullptr;
  if (!find_prop_value(list, list_size, name, &syn, &data, &len)) {
    return ERROR_FILE_NOT_FOUND;
  }

  if (len < sizeof(LONG)) {
    return ERROR_INVALID_DATA;
  }

  if (value) {
    memcpy(value, data, sizeof(LONG));
  }

  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilFindULargeIntegerProperty(
  const PVOID list, DWORD list_size, LPCWSTR name, ULONGLONG *value
) {
  DWORD syn = 0, len = 0;
  const BYTE *data = nullptr;
  if (!find_prop_value(list, list_size, name, &syn, &data, &len)) {
    return ERROR_FILE_NOT_FOUND;
  }

  if (len < sizeof(ULONGLONG)) {
    return ERROR_INVALID_DATA;
  }

  if (value) {
    memcpy(value, data, sizeof(ULONGLONG));
  }

  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilFindFileTimeProperty(
  const PVOID list, DWORD list_size, LPCWSTR name, LPFILETIME value
) {
  DWORD syn = 0, len = 0;
  const BYTE *data = nullptr;
  if (!find_prop_value(list, list_size, name, &syn, &data, &len)) {
    return ERROR_FILE_NOT_FOUND;
  }

  if (len < sizeof(FILETIME)) {
    return ERROR_INVALID_DATA;
  }

  if (value) {
    memcpy(value, data, sizeof(FILETIME));
  }

  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilFindSzProperty(
  const PVOID list, DWORD list_size, LPCWSTR name, LPWSTR *value
) {
  DWORD syn = 0, len = 0;
  const BYTE *data = nullptr;
  if (!find_prop_value(list, list_size, name, &syn, &data, &len)) {
    return ERROR_FILE_NOT_FOUND;
  }

  if (value) {
    PWSTR copy = LocalAlloc(LMEM_FIXED, len + sizeof(WCHAR));
    if (!copy) {
      return ERROR_NOT_ENOUGH_MEMORY;
    }

    memcpy(copy, data, len);
    copy[len / sizeof(WCHAR)] = 0;
    *value = copy;
  }

  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilFindExpandSzProperty(
  const PVOID list, DWORD list_size, LPCWSTR name, LPWSTR *value
) {
  return ResUtilFindSzProperty(list, list_size, name, value);
}

RESUTILS_EXPORT DWORD WINAPI ResUtilFindExpandedSzProperty(
  const PVOID list, DWORD list_size, LPCWSTR name, LPWSTR *value
) {
  LPWSTR raw = nullptr;
  DWORD err = ResUtilFindSzProperty(list, list_size, name, &raw);
  if (err != ERROR_SUCCESS) {
    return err;
  }

  if (!value) {
    LocalFree(raw);
    return ERROR_SUCCESS;
  }

  LPWSTR exp = ResUtilExpandEnvironmentStrings(raw);
  LocalFree(raw);
  if (!exp) {
    return GetLastError();
  }

  *value = exp;
  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilFindMultiSzProperty(
  const PVOID list, DWORD list_size, LPCWSTR name,
  LPWSTR *value, LPDWORD value_size
) {
  DWORD syn = 0, len = 0;
  const BYTE *data = nullptr;
  if (!find_prop_value(list, list_size, name, &syn, &data, &len)) {
    return ERROR_FILE_NOT_FOUND;
  }

  if (value) {
    LPWSTR copy = LocalAlloc(LMEM_FIXED, len ? len : sizeof(WCHAR) * 2);
    if (!copy) {
      return ERROR_NOT_ENOUGH_MEMORY;
    }

    if (len) {
      memcpy(copy, data, len);
    }
    else {
      copy[0] = 0;
      copy[1] = 0;
    }

    *value = copy;
  }

  if (value_size) {
    *value_size = len;
  }

  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilFindBinaryProperty(
  const PVOID list, DWORD list_size, LPCWSTR name,
  LPBYTE *value, LPDWORD value_size
) {
  DWORD syn = 0, len = 0;
  const BYTE *data = nullptr;
  if (!find_prop_value(list, list_size, name, &syn, &data, &len)) {
    return ERROR_FILE_NOT_FOUND;
  }

  if (value) {
    LPBYTE copy = LocalAlloc(LMEM_FIXED, len ? len : 1);
    if (!copy) {
      return ERROR_NOT_ENOUGH_MEMORY;
    }

    if (len) {
      memcpy(copy, data, len);
    }

    *value = copy;
  }

  if (value_size) {
    *value_size = len;
  }

  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilGetDwordProperty(
  LPDWORD out_value, const CLUSPROP_HEADER *hdr,
  DWORD old_value, DWORD min_val, DWORD max_val,
  LPBYTE *in_buf, LPDWORD in_size
) {
  if (!out_value || !hdr || !in_buf || !in_size) {
    return ERROR_INVALID_PARAMETER;
  }

  if (*in_size < sizeof(CLUSPROP_HEADER) + sizeof(DWORD)) {
    return ERROR_INVALID_DATA;
  }

  DWORD v = old_value;
  if (hdr->cbLength >= sizeof(DWORD)) {
    memcpy(&v, (const BYTE *)hdr + sizeof(CLUSPROP_HEADER), sizeof(DWORD));
  }

  if (max_val >= min_val && (v < min_val || v > max_val)) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_value = v;
  DWORD step = (DWORD)sizeof(CLUSPROP_HEADER) + align4(hdr->cbLength);
  *in_buf += step;
  *in_size -= step < *in_size ? step : *in_size;
  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilGetLongProperty(
  LPLONG out_value, const CLUSPROP_HEADER *hdr,
  LONG old_value, LONG min_val, LONG max_val,
  LPBYTE *in_buf, LPDWORD in_size
) {
  if (!out_value || !hdr || !in_buf || !in_size) {
    return ERROR_INVALID_PARAMETER;
  }

  if (*in_size < sizeof(CLUSPROP_HEADER) + sizeof(LONG)) {
    return ERROR_INVALID_DATA;
  }

  LONG v = old_value;
  if (hdr->cbLength >= sizeof(LONG)) {
    memcpy(&v, (const BYTE *)hdr + sizeof(CLUSPROP_HEADER), sizeof(LONG));
  }

  if (max_val >= min_val && (v < min_val || v > max_val)) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_value = v;
  DWORD step = (DWORD)sizeof(CLUSPROP_HEADER) + align4(hdr->cbLength);
  *in_buf += step;
  *in_size -= step < *in_size ? step : *in_size;
  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilGetFileTimeProperty(
  LPFILETIME out_value, const CLUSPROP_HEADER *hdr,
  FILETIME old_value, FILETIME min_val, FILETIME max_val,
  LPBYTE *in_buf, LPDWORD in_size
) {
  (void)min_val;
  (void)max_val;
  if (!out_value || !hdr || !in_buf || !in_size) {
    return ERROR_INVALID_PARAMETER;
  }

  if (*in_size < sizeof(CLUSPROP_HEADER) + sizeof(FILETIME)) {
    return ERROR_INVALID_DATA;
  }

  FILETIME v = old_value;
  if (hdr->cbLength >= sizeof(FILETIME)) {
    memcpy(&v, (const BYTE *)hdr + sizeof(CLUSPROP_HEADER), sizeof(FILETIME));
  }

  *out_value = v;
  DWORD step = (DWORD)sizeof(CLUSPROP_HEADER) + align4(hdr->cbLength);
  *in_buf += step;
  *in_size -= step < *in_size ? step : *in_size;
  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilGetSzProperty(
  LPWSTR *out_value, const CLUSPROP_HEADER *hdr,
  LPCWSTR old_value, LPBYTE *in_buf, LPDWORD in_size
) {
  (void)old_value;
  if (!out_value || !hdr || !in_buf || !in_size) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD step = (DWORD)sizeof(CLUSPROP_HEADER) + align4(hdr->cbLength);
  if (*in_size < step) {
    return ERROR_INVALID_DATA;
  }

  PWSTR copy = LocalAlloc(LMEM_FIXED, hdr->cbLength + sizeof(WCHAR));
  if (!copy) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  memcpy(copy, (const BYTE *)hdr + sizeof(CLUSPROP_HEADER), hdr->cbLength);
  copy[hdr->cbLength / sizeof(WCHAR)] = 0;
  *out_value = copy;
  *in_buf += step;
  *in_size -= step;
  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilGetMultiSzProperty(
  LPWSTR *out_value, LPDWORD out_size, const CLUSPROP_HEADER *hdr,
  LPCWSTR old_value, DWORD old_size, LPBYTE *in_buf, LPDWORD in_size
) {
  (void)old_value;
  (void)old_size;
  if (!out_value || !out_size || !hdr || !in_buf || !in_size) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD step = (DWORD)sizeof(CLUSPROP_HEADER) + align4(hdr->cbLength);
  if (*in_size < step) {
    return ERROR_INVALID_DATA;
  }

  LPWSTR copy = LocalAlloc(LMEM_FIXED, hdr->cbLength ? hdr->cbLength : 4);
  if (!copy) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  if (hdr->cbLength) {
    memcpy(copy, (const BYTE *)hdr + sizeof(CLUSPROP_HEADER), hdr->cbLength);
  }
  else {
    copy[0] = 0;
    copy[1] = 0;
  }

  *out_value = copy;
  *out_size = hdr->cbLength;
  *in_buf += step;
  *in_size -= step;
  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilGetBinaryProperty(
  LPBYTE *out_value, LPDWORD out_size, const CLUSPROP_HEADER *hdr,
  const BYTE *old_value, DWORD old_size, LPBYTE *in_buf, LPDWORD in_size
) {
  (void)old_value;
  (void)old_size;
  if (!out_value || !out_size || !hdr || !in_buf || !in_size) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD step = (DWORD)sizeof(CLUSPROP_HEADER) + align4(hdr->cbLength);
  if (*in_size < step) {
    return ERROR_INVALID_DATA;
  }

  LPBYTE copy = LocalAlloc(LMEM_FIXED, hdr->cbLength ? hdr->cbLength : 1);
  if (!copy) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  if (hdr->cbLength) {
    memcpy(copy, (const BYTE *)hdr + sizeof(CLUSPROP_HEADER), hdr->cbLength);
  }

  *out_value = copy;
  *out_size = hdr->cbLength;
  *in_buf += step;
  *in_size -= step;
  return ERROR_SUCCESS;
}

typedef struct _PAXOS_TAG {
  ULONGLONG NextEpoch;
  ULONGLONG Epoch;
  DWORD Sequence;
} PAXOS_TAG;

RESUTILS_EXPORT int WINAPI ResUtilPaxosComparer(
  const void *left_ptr, const void *right_ptr
) {
  const PAXOS_TAG *l = left_ptr;
  const PAXOS_TAG *r = right_ptr;
  if (!l || !r) {
    return 0;
  }

  if (l->NextEpoch != r->NextEpoch) {
    return l->NextEpoch < r->NextEpoch ? -1 : 1;
  }

  if (l->Epoch != r->Epoch) {
    return l->Epoch < r->Epoch ? -1 : 1;
  }

  if (l->Sequence != r->Sequence) {
    return l->Sequence < r->Sequence ? -1 : 1;
  }

  return 0;
}

RESUTILS_EXPORT BOOL WINAPI ResUtilLeftPaxosIsLessThanRight(
  const void *left_ptr, const void *right_ptr
) {
  return ResUtilPaxosComparer(left_ptr, right_ptr) < 0;
}

RESUTILS_EXPORT DWORD WINAPI InitializeClusterHealthFault(
  PVOID fault, LPCWSTR id, DWORD err_type, DWORD err_code,
  LPCWSTR desc, LPCWSTR provider, DWORD flags, DWORD reserved
) {
  (void)id;
  (void)err_type;
  (void)err_code;
  (void)desc;
  (void)provider;
  (void)flags;
  (void)reserved;
  if (!fault) {
    return ERROR_INVALID_PARAMETER;
  }

  memset(fault, 0, 48);
  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI FreeClusterHealthFault(PVOID fault)
{
  if (!fault) {
    return ERROR_INVALID_PARAMETER;
  }

  memset(fault, 0, 48);
  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI InitializeClusterHealthFaultArray(PVOID arr)
{
  if (!arr) {
    return ERROR_INVALID_PARAMETER;
  }

  memset(arr, 0, 16);
  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI FreeClusterHealthFaultArray(PVOID arr)
{
  if (!arr) {
    return ERROR_INVALID_PARAMETER;
  }

  memset(arr, 0, 16);
  return ERROR_SUCCESS;
}

RESUTILS_EXPORT VOID WINAPI FreeClusterCrypt(PVOID mem)
{
  if (mem) {
    LocalFree(mem);
  }
}

RESUTILS_EXPORT VOID WINAPI ClusterFreeTaskInfo(PVOID info)
{
  if (info) {
    LocalFree(info);
  }
}

RESUTILS_EXPORT VOID WINAPI ClusterFreeTaskList(PVOID list)
{
  if (list) {
    LocalFree(list);
  }
}

RESUTILS_EXPORT HANDLE WINAPI OpenClusterCryptProvider(
  LPCWSTR res_name, LPCWSTR provider_name, DWORD prov_type, DWORD flags
) {
  (void)res_name;
  (void)provider_name;
  (void)prov_type;
  (void)flags;
  SetLastError(RPC_S_SERVER_UNAVAILABLE_);
  return nullptr;
}

RESUTILS_EXPORT HANDLE WINAPI OpenClusterCryptProviderEx(
  LPCWSTR res_name, LPCWSTR provider_name, DWORD prov_type,
  DWORD flags, LPCWSTR container
) {
  (void)container;
  return OpenClusterCryptProvider(res_name, provider_name, prov_type, flags);
}

RESUTILS_EXPORT BOOL WINAPI CloseClusterCryptProvider(HANDLE hprov)
{
  if (!hprov) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  SetLastError(ERROR_INVALID_HANDLE);
  return FALSE;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilGetDwordValue(
  HKEY key, LPCWSTR name, LPDWORD out_val, DWORD def_val
) {
  if (!out_val) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_val = def_val;
  if (!key || !name) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD type = 0, cb = sizeof(DWORD), val = 0;
  LSTATUS st = RegQueryValueExW(
    key, name, nullptr, &type, (BYTE *)&val, &cb
  );
  if (st != ERROR_SUCCESS) {
    return (DWORD)st;
  }

  if (type != REG_DWORD) {
    return ERROR_INVALID_DATATYPE;
  }

  *out_val = val;
  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilGetQwordValue(
  HKEY key, LPCWSTR name, PULONGLONG out_val, ULONGLONG def_val
) {
  if (!out_val) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_val = def_val;
  if (!key || !name) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD type = 0, cb = sizeof(ULONGLONG);
  ULONGLONG val = 0;
  LSTATUS st = RegQueryValueExW(
    key, name, nullptr, &type, (BYTE *)&val, &cb
  );
  if (st != ERROR_SUCCESS) {
    return (DWORD)st;
  }

  if (type != REG_QWORD) {
    return ERROR_INVALID_DATATYPE;
  }

  *out_val = val;
  return ERROR_SUCCESS;
}

RESUTILS_EXPORT LPWSTR WINAPI ResUtilGetSzValue(HKEY key, LPCWSTR name)
{
  if (!key || !name) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  DWORD type = 0, cb = 0;
  LSTATUS st = RegQueryValueExW(key, name, nullptr, &type, nullptr, &cb);
  if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) {
    SetLastError(st != ERROR_SUCCESS ? (DWORD)st : ERROR_INVALID_DATATYPE);
    return nullptr;
  }

  LPWSTR buf = LocalAlloc(LMEM_FIXED, cb + sizeof(WCHAR));
  if (!buf) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return nullptr;
  }

  st = RegQueryValueExW(key, name, nullptr, &type, (BYTE *)buf, &cb);
  if (st != ERROR_SUCCESS) {
    LocalFree(buf);
    SetLastError((DWORD)st);
    return nullptr;
  }

  buf[cb / sizeof(WCHAR)] = 0;
  return buf;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilGetBinaryValue(
  HKEY key, LPCWSTR name, LPBYTE *out_val, LPDWORD out_size
) {
  if (!key || !name || !out_val || !out_size) {
    return ERROR_INVALID_PARAMETER;
  }

  *out_val = nullptr;
  *out_size = 0;
  DWORD type = 0, cb = 0;
  LSTATUS st = RegQueryValueExW(key, name, nullptr, &type, nullptr, &cb);
  if (st != ERROR_SUCCESS) {
    return (DWORD)st;
  }

  LPBYTE buf = LocalAlloc(LMEM_FIXED, cb ? cb : 1);
  if (!buf) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  if (cb) {
    st = RegQueryValueExW(key, name, nullptr, &type, buf, &cb);
    if (st != ERROR_SUCCESS) {
      LocalFree(buf);
      return (DWORD)st;
    }
  }

  *out_val = buf;
  *out_size = cb;
  return ERROR_SUCCESS;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilSetValueEx(
  HKEY key, LPCWSTR name, DWORD type, const BYTE *data, DWORD cb
) {
  if (!key || !name) {
    return ERROR_INVALID_PARAMETER;
  }

  return (DWORD)RegSetValueExW(key, name, 0, type, data, cb);
}

RESUTILS_EXPORT DWORD WINAPI ResUtilSetDwordValue(
  HKEY key, LPCWSTR name, DWORD val, LPDWORD out_val
) {
  DWORD err = ResUtilSetValueEx(
    key, name, REG_DWORD, (const BYTE *)&val, sizeof(val)
  );
  if (err == ERROR_SUCCESS && out_val) {
    *out_val = val;
  }

  return err;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilSetQwordValue(
  HKEY key, LPCWSTR name, ULONGLONG val, PULONGLONG out_val
) {
  DWORD err = ResUtilSetValueEx(
    key, name, REG_QWORD, (const BYTE *)&val, sizeof(val)
  );
  if (err == ERROR_SUCCESS && out_val) {
    *out_val = val;
  }

  return err;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilSetSzValue(
  HKEY key, LPCWSTR name, LPCWSTR val, LPWSTR *out_val
) {
  if (!val) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD cb = (DWORD)((lstrlenW(val) + 1) * sizeof(WCHAR));
  DWORD err = ResUtilSetValueEx(key, name, REG_SZ, (const BYTE *)val, cb);
  if (err == ERROR_SUCCESS && out_val) {
    *out_val = ResUtilDupString(val);
  }

  return err;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilSetExpandSzValue(
  HKEY key, LPCWSTR name, LPCWSTR val, LPWSTR *out_val
) {
  if (!val) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD cb = (DWORD)((lstrlenW(val) + 1) * sizeof(WCHAR));
  DWORD err = ResUtilSetValueEx(
    key, name, REG_EXPAND_SZ, (const BYTE *)val, cb
  );
  if (err == ERROR_SUCCESS && out_val) {
    *out_val = ResUtilDupString(val);
  }

  return err;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilSetMultiSzValue(
  HKEY key, LPCWSTR name, LPCWSTR val, DWORD cb,
  LPWSTR *out_val, LPDWORD out_cb
) {
  if (!val) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD err = ResUtilSetValueEx(
    key, name, REG_MULTI_SZ, (const BYTE *)val, cb
  );
  if (err == ERROR_SUCCESS && out_val) {
    LPWSTR copy = LocalAlloc(LMEM_FIXED, cb ? cb : 4);
    if (copy) {
      if (cb) {
        memcpy(copy, val, cb);
      }

      *out_val = copy;
      if (out_cb) {
        *out_cb = cb;
      }
    }
  }

  return err;
}

RESUTILS_EXPORT DWORD WINAPI ResUtilSetBinaryValue(
  HKEY key, LPCWSTR name, const BYTE *val, DWORD cb,
  LPBYTE *out_val, LPDWORD out_cb
) {
  DWORD err = ResUtilSetValueEx(key, name, REG_BINARY, val, cb);
  if (err == ERROR_SUCCESS && out_val) {
    LPBYTE copy = LocalAlloc(LMEM_FIXED, cb ? cb : 1);
    if (copy) {
      if (cb && val) {
        memcpy(copy, val, cb);
      }

      *out_val = copy;
      if (out_cb) {
        *out_cb = cb;
      }
    }
  }

  return err;
}

static DWORD cluster_unavailable_err(HANDLE h)
{
  return h ? RPC_S_SERVER_UNAVAILABLE_ : ERROR_INVALID_HANDLE;
}

#define RESUTIL_CLUS_ERR(name) \
  RESUTILS_EXPORT DWORD WINAPI name(HANDLE h) \
  { \
    return cluster_unavailable_err(h); \
  }

#define RESUTIL_CLUS_PTR(name) \
  RESUTILS_EXPORT PVOID WINAPI name(HANDLE h) \
  { \
    SetLastError(cluster_unavailable_err(h)); \
    return nullptr; \
  }

#define RESUTIL_CLUS_BOOL(name) \
  RESUTILS_EXPORT BOOL WINAPI name(HANDLE a, HANDLE b) \
  { \
    if (!a || !b) { \
      SetLastError(ERROR_INVALID_HANDLE); \
      return FALSE; \
    } \
    return a == b; \
  }

RESUTIL_CLUS_ERR(ClusAddClusterHealthFault)
RESUTIL_CLUS_ERR(ClusGetClusterHealthFaults)
RESUTIL_CLUS_ERR(ClusRemoveClusterHealthFault)
RESUTIL_CLUS_ERR(ClusterClearBackupStateForSharedVolume)
RESUTIL_CLUS_ERR(ClusterDecrypt)
RESUTIL_CLUS_ERR(ClusterEncrypt)
RESUTIL_CLUS_ERR(ClusterEnumTasks)
RESUTIL_CLUS_ERR(ClusterFileShareCreate)
RESUTIL_CLUS_ERR(ClusterFileShareDelete)
RESUTIL_CLUS_ERR(ClusterFileShareUpdate)
RESUTIL_CLUS_ERR(ClusterGetTaskNode)
RESUTIL_CLUS_ERR(ClusterPrepareSharedVolumeForBackup)
RESUTIL_CLUS_ERR(ClusterSharedVolumeCheckSnapshotPresence)
RESUTIL_CLUS_ERR(ClusterSharedVolumeCreateSnapshot)
RESUTIL_CLUS_ERR(ClusterSharedVolumeReleaseSnapshot)
RESUTIL_CLUS_ERR(ClusterTaskChangeFromXML)
RESUTIL_CLUS_ERR(ClusterTaskChangeFromXMLFile)
RESUTIL_CLUS_ERR(ClusterTaskChange_TS_V1)
RESUTIL_CLUS_ERR(ClusterTaskCreateFromXML)
RESUTIL_CLUS_ERR(ClusterTaskCreateFromXMLFile)
RESUTIL_CLUS_ERR(ClusterTaskCreate_TS_V1)
RESUTIL_CLUS_ERR(ClusterTaskDelete)
RESUTIL_CLUS_ERR(ClusterTaskDelete_TS_V1)
RESUTIL_CLUS_ERR(ClusterTaskExists_TS_V1)
RESUTIL_CLUS_ERR(ClusterTaskQuery)
RESUTIL_CLUS_ERR(CreateClusterStorageSpacesClustering)
RESUTIL_CLUS_ERR(CreateClusterStorageSpacesResourceLocator)
RESUTIL_CLUS_ERR(CreateClusterStorageSpacesSubProvider)
RESUTIL_CLUS_ERR(ResUtilAddUnknownProperties)
RESUTIL_CLUS_PTR(ResUtilDupGroup)
RESUTIL_CLUS_ERR(ResUtilDupParameterBlock)
RESUTIL_CLUS_PTR(ResUtilDupResource)
RESUTIL_CLUS_ERR(ResUtilEnumGroups)
RESUTIL_CLUS_ERR(ResUtilEnumGroupsEx)
RESUTIL_CLUS_ERR(ResUtilEnumPrivateProperties)
RESUTIL_CLUS_ERR(ResUtilEnumProperties)
RESUTIL_CLUS_ERR(ResUtilEnumResources)
RESUTIL_CLUS_ERR(ResUtilEnumResourcesEx)
RESUTIL_CLUS_ERR(ResUtilEnumResourcesEx2)
RESUTIL_CLUS_ERR(ResUtilFindDependentDiskResourceDriveLetter)
RESUTIL_CLUS_ERR(ResUtilFreeParameterBlock)
RESUTIL_CLUS_ERR(ResUtilGetAllProperties)
RESUTIL_CLUS_ERR(ResUtilGetClusterGroupType)
RESUTIL_CLUS_ERR(ResUtilGetClusterId)
RESUTIL_CLUS_ERR(ResUtilGetClusterRoleState)
RESUTIL_CLUS_ERR(ResUtilGetCoreClusterResources)
RESUTIL_CLUS_ERR(ResUtilGetCoreClusterResourcesEx)
RESUTIL_CLUS_PTR(ResUtilGetCoreGroup)
RESUTIL_CLUS_ERR(ResUtilGetPrivateProperties)
RESUTIL_CLUS_ERR(ResUtilGetProperties)
RESUTIL_CLUS_ERR(ResUtilGetPropertiesToParameterBlock)
RESUTIL_CLUS_ERR(ResUtilGetProperty)
RESUTIL_CLUS_ERR(ResUtilGetPropertyFormats)
RESUTIL_CLUS_ERR(ResUtilGetPropertySize)
RESUTIL_CLUS_PTR(ResUtilGetResourceDependency)
RESUTIL_CLUS_PTR(ResUtilGetResourceDependencyByClass)
RESUTIL_CLUS_PTR(ResUtilGetResourceDependencyByClassEx)
RESUTIL_CLUS_PTR(ResUtilGetResourceDependencyByName)
RESUTIL_CLUS_PTR(ResUtilGetResourceDependencyByNameAndClass)
RESUTIL_CLUS_PTR(ResUtilGetResourceDependencyByNameEx)
RESUTIL_CLUS_PTR(ResUtilGetResourceDependencyEx)
RESUTIL_CLUS_ERR(ResUtilGetResourceDependentIPAddressProps)
RESUTIL_CLUS_ERR(ResUtilGetResourceName)
RESUTIL_CLUS_PTR(ResUtilGetResourceNameDependency)
RESUTIL_CLUS_PTR(ResUtilGetResourceNameDependencyEx)
RESUTIL_CLUS_BOOL(ResUtilGroupsEqual)
RESUTIL_CLUS_BOOL(ResUtilIsResourceClassEqual)
RESUTIL_CLUS_ERR(ResUtilNodeEnum)
RESUTIL_CLUS_ERR(ResUtilPropertyListFromParameterBlock)
RESUTIL_CLUS_ERR(ResUtilRemoveResourceServiceEnvironment)
RESUTIL_CLUS_ERR(ResUtilResourceDepEnum)
RESUTIL_CLUS_BOOL(ResUtilResourceTypesEqual)
RESUTIL_CLUS_BOOL(ResUtilResourcesEqual)
RESUTIL_CLUS_ERR(ResUtilSetPrivatePropertyList)
RESUTIL_CLUS_ERR(ResUtilSetPropertyParameterBlock)
RESUTIL_CLUS_ERR(ResUtilSetPropertyParameterBlockEx)
RESUTIL_CLUS_ERR(ResUtilSetPropertyTable)
RESUTIL_CLUS_ERR(ResUtilSetPropertyTableEx)
RESUTIL_CLUS_ERR(ResUtilSetResourceServiceEnvironment)
RESUTIL_CLUS_ERR(ResUtilSetResourceServiceStartParameters)
RESUTIL_CLUS_ERR(ResUtilSetResourceServiceStartParametersEx)
RESUTIL_CLUS_ERR(ResUtilSetUnknownProperties)
RESUTIL_CLUS_ERR(ResUtilStartResourceService)
RESUTIL_CLUS_ERR(ResUtilStopResourceService)
RESUTIL_CLUS_ERR(ResUtilStopService)
RESUTIL_CLUS_ERR(ResUtilTerminateServiceProcessFromResDll)
RESUTIL_CLUS_ERR(ResUtilVerifyPropertyTable)
RESUTIL_CLUS_ERR(ResUtilVerifyResourceService)
RESUTIL_CLUS_ERR(ResUtilVerifyService)
RESUTIL_CLUS_ERR(ResUtilVerifyShutdownSafe)
