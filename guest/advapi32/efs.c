/*
 * encrypting file system calls. mime's volumes have no encryption, so decrypting succeeds without doing anything,
 * the status reports an unsupported volume, and encrypting or opening a file raw is refused.
 */
#include "advapi32_private.h"

/* FileEncryptionStatus results. */
#define FILE_SYSTEM_NOT_SUPPORT 6

/* the service looks the file up first, so it must exist. */
static BOOL file_exists(LPCWSTR name)
{
    if (!name) {
        AdvSetError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    DWORD attributes = GetFileAttributesW(name);
    return attributes != INVALID_FILE_ATTRIBUTES;
}

ADVAPI BOOL WINAPI DecryptFileW(LPCWSTR name, DWORD reserved)
{
    if (reserved) {
        AdvSetError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return file_exists(name);
}

ADVAPI BOOL WINAPI DecryptFileA(LPCSTR name, DWORD reserved)
{
    PWSTR wide = name ? AdvAnsiToWide(name) : nullptr;
    if (name && !wide)
        return FALSE;
    BOOL ok = DecryptFileW(wide, reserved);
    DWORD error = GetLastError();
    AdvFree(wide);
    SetLastError(error);
    return ok;
}

ADVAPI BOOL WINAPI EncryptFileW(LPCWSTR name)
{
    if (!file_exists(name))
        return FALSE;
    AdvSetError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

ADVAPI BOOL WINAPI EncryptFileA(LPCSTR name)
{
    PWSTR wide = name ? AdvAnsiToWide(name) : nullptr;
    if (name && !wide)
        return FALSE;
    BOOL ok = EncryptFileW(wide);
    DWORD error = GetLastError();
    AdvFree(wide);
    SetLastError(error);
    return ok;
}

ADVAPI BOOL WINAPI FileEncryptionStatusW(LPCWSTR name, LPDWORD status)
{
    if (!status) {
        AdvSetError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (!file_exists(name))
        return FALSE;
    *status = FILE_SYSTEM_NOT_SUPPORT;
    return TRUE;
}

ADVAPI BOOL WINAPI FileEncryptionStatusA(LPCSTR name, LPDWORD status)
{
    PWSTR wide = name ? AdvAnsiToWide(name) : nullptr;
    if (name && !wide)
        return FALSE;
    BOOL ok = FileEncryptionStatusW(wide, status);
    DWORD error = GetLastError();
    AdvFree(wide);
    SetLastError(error);
    return ok;
}

ADVAPI BOOL WINAPI EncryptionDisable(LPCWSTR directory, BOOL disable)
{
    if (!file_exists(directory))
        return FALSE;
    AdvSetError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

ADVAPI DWORD WINAPI OpenEncryptedFileRawW(LPCWSTR name, ULONG flags, PVOID *context)
{
    if (context)
        *context = nullptr;
    return ERROR_NOT_SUPPORTED;
}

ADVAPI DWORD WINAPI OpenEncryptedFileRawA(LPCSTR name, ULONG flags, PVOID *context)
{
    if (context)
        *context = nullptr;
    return ERROR_NOT_SUPPORTED;
}

#ifndef ERROR_FILE_NOT_ENCRYPTED
#define ERROR_FILE_NOT_ENCRYPTED 6007L
#endif

typedef struct EFS_RAW_CONTEXT {
  struct EFS_RAW_CONTEXT *Next;
  HANDLE File;
  ULONG Flags;
} EFS_RAW_CONTEXT;

static SRWLOCK g_efs_lock = SRWLOCK_INIT;
static EFS_RAW_CONTEXT *g_efs_contexts = nullptr;
static BYTE g_efs_user_hash[32];
static DWORD g_efs_user_hash_len = 0;
static BOOL g_efs_has_pin = FALSE;

static DWORD efs_check_file(LPCWSTR name)
{
  if (!name || !*name) {
    return ERROR_INVALID_PARAMETER;
  }
  DWORD attrs = GetFileAttributesW(name);
  if (attrs == INVALID_FILE_ATTRIBUTES) {
    return GetLastError();
  }
  return ERROR_FILE_NOT_ENCRYPTED;
}

static EFS_RAW_CONTEXT *efs_find_context(PVOID ctx)
{
  for (EFS_RAW_CONTEXT *c = g_efs_contexts; c; c = c->Next) {
    if (c == ctx) {
      return c;
    }
  }
  return nullptr;
}

ADVAPI DWORD WINAPI AddUsersToEncryptedFile(LPCWSTR file, PVOID users)
{
  if (!file || !users) {
    return ERROR_INVALID_PARAMETER;
  }
  return efs_check_file(file);
}

ADVAPI DWORD WINAPI AddUsersToEncryptedFileEx(
  LPCWSTR file, PVOID users, DWORD flags, PVOID reserved)
{
  if (!file || !users || reserved) {
    return ERROR_INVALID_PARAMETER;
  }
  (void)flags;
  return efs_check_file(file);
}

ADVAPI DWORD WINAPI RemoveUsersFromEncryptedFile(LPCWSTR file, PVOID hashes)
{
  if (!file || !hashes) {
    return ERROR_INVALID_PARAMETER;
  }
  return efs_check_file(file);
}

ADVAPI DWORD WINAPI DuplicateEncryptionInfoFile(
  LPCWSTR src, LPCWSTR dst, DWORD creation_disp, DWORD attrs,
  LPSECURITY_ATTRIBUTES sa)
{
  if (!src || !dst) {
    return ERROR_INVALID_PARAMETER;
  }
  DWORD src_attrs = GetFileAttributesW(src);
  if (src_attrs == INVALID_FILE_ATTRIBUTES) {
    return GetLastError();
  }
  HANDLE h = CreateFileW(
    dst, GENERIC_WRITE, 0, sa, creation_disp, attrs, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    return GetLastError();
  }
  CloseHandle(h);
  return ERROR_SUCCESS;
}

ADVAPI DWORD WINAPI QueryUsersOnEncryptedFile(LPCWSTR file, PVOID *users)
{
  if (!file || !users) {
    return ERROR_INVALID_PARAMETER;
  }
  *users = nullptr;
  return efs_check_file(file);
}

ADVAPI DWORD WINAPI QueryRecoveryAgentsOnEncryptedFile(
  LPCWSTR file, PVOID *agents)
{
  if (!file || !agents) {
    return ERROR_INVALID_PARAMETER;
  }
  *agents = nullptr;
  return efs_check_file(file);
}

ADVAPI void WINAPI FreeEncryptionCertificateHashList(PVOID list)
{
  AdvFree(list);
}

ADVAPI DWORD WINAPI EncryptedFileKeyInfo(
  LPCWSTR file, DWORD info_class, PVOID *info)
{
  if (!file || !info || info_class == 0) {
    return ERROR_INVALID_PARAMETER;
  }
  *info = nullptr;
  return efs_check_file(file);
}

ADVAPI void WINAPI FreeEncryptedFileKeyInfo(PVOID info)
{
  AdvFree(info);
}

ADVAPI DWORD WINAPI GetEncryptedFileMetadata(
  LPCWSTR file, PDWORD length, PBYTE *metadata)
{
  if (!file || !length || !metadata) {
    return ERROR_INVALID_PARAMETER;
  }
  *length = 0;
  *metadata = nullptr;
  return efs_check_file(file);
}

ADVAPI DWORD WINAPI SetEncryptedFileMetadata(
  LPCWSTR file, PBYTE old_meta, PBYTE new_meta, PVOID owner_hash,
  DWORD flags, PVOID added_hashes)
{
  (void)old_meta;
  (void)owner_hash;
  (void)flags;
  (void)added_hashes;
  if (!file || !new_meta) {
    return ERROR_INVALID_PARAMETER;
  }
  return efs_check_file(file);
}

ADVAPI void WINAPI FreeEncryptedFileMetadata(PBYTE metadata)
{
  AdvFree(metadata);
}

ADVAPI DWORD WINAPI ReadEncryptedFileRaw(
  PVOID export_cb, PVOID cb_ctx, PVOID context)
{
  (void)cb_ctx;
  if (!export_cb || !context) {
    return ERROR_INVALID_PARAMETER;
  }
  AcquireSRWLockShared(&g_efs_lock);
  BOOL valid = efs_find_context(context) != nullptr;
  ReleaseSRWLockShared(&g_efs_lock);
  return valid ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
}

ADVAPI DWORD WINAPI WriteEncryptedFileRaw(
  PVOID import_cb, PVOID cb_ctx, PVOID context)
{
  (void)cb_ctx;
  if (!import_cb || !context) {
    return ERROR_INVALID_PARAMETER;
  }
  AcquireSRWLockShared(&g_efs_lock);
  BOOL valid = efs_find_context(context) != nullptr;
  ReleaseSRWLockShared(&g_efs_lock);
  return valid ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
}

ADVAPI void WINAPI CloseEncryptedFileRaw(PVOID context)
{
  if (!context) {
    return;
  }
  AcquireSRWLockExclusive(&g_efs_lock);
  EFS_RAW_CONTEXT **link = &g_efs_contexts;
  while (*link && *link != context) {
    link = &(*link)->Next;
  }
  EFS_RAW_CONTEXT *found = *link;
  if (found) {
    *link = found->Next;
  }
  ReleaseSRWLockExclusive(&g_efs_lock);
  if (found) {
    if (found->File && found->File != INVALID_HANDLE_VALUE) {
      CloseHandle(found->File);
    }
    AdvFree(found);
  }
}

ADVAPI DWORD WINAPI FlushEfsCache(LPCWSTR volume)
{
  if (volume && *volume) {
    DWORD attrs = GetFileAttributesW(volume);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
      return GetLastError();
    }
  }
  AcquireSRWLockExclusive(&g_efs_lock);
  if (g_efs_has_pin) {
    g_efs_has_pin = FALSE;
  }
  if (g_efs_user_hash_len) {
    memset(g_efs_user_hash, 0, g_efs_user_hash_len);
    g_efs_user_hash_len = 0;
  }
  ReleaseSRWLockExclusive(&g_efs_lock);
  return ERROR_SUCCESS;
}

typedef struct EFS_CERT_BLOB_RAW {
  DWORD CertEncodingType;
  DWORD DataLen;
  PBYTE Data;
} EFS_CERT_BLOB_RAW;

ADVAPI DWORD WINAPI SetUserFileEncryptionKey(PVOID cert_blob)
{
  AcquireSRWLockExclusive(&g_efs_lock);
  if (!cert_blob) {
    AdvGenRandom(g_efs_user_hash, 20);
    g_efs_user_hash_len = 20;
  }
  else {
    const EFS_CERT_BLOB_RAW *blob = (const EFS_CERT_BLOB_RAW *)cert_blob;
    if (!blob->Data || !blob->DataLen) {
      ReleaseSRWLockExclusive(&g_efs_lock);
      return ERROR_INVALID_PARAMETER;
    }
    DWORD copy = blob->DataLen > sizeof(g_efs_user_hash)
      ? sizeof(g_efs_user_hash)
      : blob->DataLen;
    memcpy(g_efs_user_hash, blob->Data, copy);
    g_efs_user_hash_len = copy;
  }
  ReleaseSRWLockExclusive(&g_efs_lock);
  return ERROR_SUCCESS;
}

ADVAPI DWORD WINAPI SetUserFileEncryptionKeyEx(
  PVOID cert_blob, DWORD flags, DWORD reserved, PVOID reserved2)
{
  if (reserved || reserved2) {
    return ERROR_INVALID_PARAMETER;
  }
  (void)flags;
  return SetUserFileEncryptionKey(cert_blob);
}

ADVAPI DWORD WINAPI UsePinForEncryptedFilesW(
  PVOID cert_blob, DWORD flags, PVOID pin_info)
{
  if (!cert_blob && !pin_info) {
    return ERROR_INVALID_PARAMETER;
  }
  (void)flags;
  AcquireSRWLockExclusive(&g_efs_lock);
  g_efs_has_pin = TRUE;
  ReleaseSRWLockExclusive(&g_efs_lock);
  return ERROR_SUCCESS;
}

ADVAPI DWORD WINAPI UsePinForEncryptedFilesA(
  PVOID cert_blob, DWORD flags, PVOID pin_info)
{
  return UsePinForEncryptedFilesW(cert_blob, flags, pin_info);
}
