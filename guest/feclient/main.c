#include <mime/nt.h>
#include <mime/win32/winbase.h>

#define FECLIENT DECLSPEC_EXPORT

#define FILE_SYSTEM_NOT_SUPPORT 6u
#define ERROR_FILE_NOT_ENCRYPTED 6007u
#define ERROR_FILE_READ_ONLY 6009u
#define ERROR_EFS_DISABLED 6015u

#define EFS_KEY_INFO_BASIC 1u
#define EFS_KEY_INFO_COMPAT 2u
#define EFS_KEY_INFO_UPDATE 3u
#define EFS_KEY_INFO_STATUS 0x200u
#define EFS_KEY_INFO_PROTECTOR 0x400u

typedef struct EFS_RPC_BLOB_RAW {
  DWORD cbData;
  PBYTE pbData;
} EFS_RPC_BLOB_RAW;

typedef struct EFS_ENCRYPTION_STATUS_INFO_RAW {
  BOOL fHasCurrentKey;
  DWORD dwEncryptionError;
} EFS_ENCRYPTION_STATUS_INFO_RAW;

typedef struct EFS_COMPATIBILITY_INFO_RAW {
  DWORD EfsVersion;
} EFS_COMPATIBILITY_INFO_RAW;

typedef struct ENCRYPTION_PROTECTOR_RAW {
  DWORD cbTotalLength;
  PVOID pUserSid;
  LPWSTR lpProtectorDescriptor;
} ENCRYPTION_PROTECTOR_RAW;

typedef struct ENCRYPTION_PROTECTOR_LIST_RAW {
  DWORD nProtectors;
  ENCRYPTION_PROTECTOR_RAW **pProtectors;
} ENCRYPTION_PROTECTOR_LIST_RAW;

typedef struct EFS_HASH_BLOB_RAW {
  DWORD cbData;
  PBYTE pbData;
} EFS_HASH_BLOB_RAW;

typedef struct ENCRYPTION_CERTIFICATE_HASH_RAW {
  DWORD cbTotalLength;
  PVOID pUserSid;
  EFS_HASH_BLOB_RAW *pHash;
  LPWSTR lpDisplayInformation;
} ENCRYPTION_CERTIFICATE_HASH_RAW;

typedef struct ENCRYPTION_CERTIFICATE_HASH_LIST_RAW {
  DWORD nCertHash;
  ENCRYPTION_CERTIFICATE_HASH_RAW **pUsers;
} ENCRYPTION_CERTIFICATE_HASH_LIST_RAW;

typedef struct EFS_RAW_CONTEXT {
  HANDLE File;
  ULONG Flags;
} EFS_RAW_CONTEXT;

typedef DWORD(WINAPI *PFN_EFS_EXPORT_CB)(PBYTE data, PVOID ctx, ULONG len);
typedef DWORD(WINAPI *PFN_EFS_IMPORT_CB)(PBYTE data, PVOID ctx, PULONG len);

typedef struct EDP_CRED_ENTRY {
  struct EDP_CRED_ENTRY *Next;
  DWORD Type;
  PWSTR EnterpriseId;
  PWSTR Name;
  PWSTR Value;
} EDP_CRED_ENTRY;

static SRWLOCK g_edp_lock = SRWLOCK_INIT;
static EDP_CRED_ENTRY *g_edp_creds;

static PWSTR fe_dup_w(LPCWSTR src)
{
  if (!src) {
    return nullptr;
  }
  SIZE_T bytes = (wcslen(src) + 1) * sizeof(WCHAR);
  PWSTR out = LocalAlloc(LMEM_FIXED, bytes);
  if (out) {
    memcpy(out, src, bytes);
  }
  return out;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(instance);
  }
  return TRUE;
}

FECLIENT DWORD WINAPI FeClClearCaches(void)
{
  EDP_CRED_ENTRY *head = nullptr;
  AcquireSRWLockExclusive(&g_edp_lock);
  head = g_edp_creds;
  g_edp_creds = nullptr;
  ReleaseSRWLockExclusive(&g_edp_lock);
  while (head) {
    EDP_CRED_ENTRY *next = head->Next;
    LocalFree(head->EnterpriseId);
    LocalFree(head->Name);
    LocalFree(head->Value);
    LocalFree(head);
    head = next;
  }
  return ERROR_SUCCESS;
}

FECLIENT void WINAPI EdpFree(void *memory)
{
  if (memory) {
    LocalFree(memory);
  }
}

FECLIENT DWORD WINAPI EfsClientDecryptFile(LPCWSTR name, DWORD reserved)
{
  if (!name || reserved) {
    return ERROR_INVALID_PARAMETER;
  }
  return GetFileAttributesW(name) == INVALID_FILE_ATTRIBUTES
           ? GetLastError()
           : ERROR_SUCCESS;
}

FECLIENT DWORD WINAPI EfsClientFileEncryptionStatus(
  LPCWSTR name, LPDWORD status)
{
  if (!name || !status) {
    return ERROR_INVALID_PARAMETER;
  }
  if (GetFileAttributesW(name) == INVALID_FILE_ATTRIBUTES) {
    return GetLastError();
  }
  *status = FILE_SYSTEM_NOT_SUPPORT;
  return ERROR_SUCCESS;
}

FECLIENT DWORD WINAPI EfsClientEncryptFile(LPCWSTR name)
{
  if (!name) {
    return ERROR_INVALID_PARAMETER;
  }
  DWORD attrs = GetFileAttributesW(name);
  if (attrs == INVALID_FILE_ATTRIBUTES) {
    return GetLastError();
  }
  if (attrs & FILE_ATTRIBUTE_READONLY) {
    return ERROR_FILE_READ_ONLY;
  }
  return ERROR_EFS_DISABLED;
}

FECLIENT DWORD WINAPI EfsClientEncryptFileEx(LPCWSTR name, LPCWSTR protector)
{
  if (!name) {
    return ERROR_INVALID_PARAMETER;
  }
  DWORD attrs = GetFileAttributesW(name);
  if (attrs == INVALID_FILE_ATTRIBUTES) {
    return GetLastError();
  }
  if (attrs & FILE_ATTRIBUTE_READONLY) {
    return ERROR_FILE_READ_ONLY;
  }
  return ERROR_EFS_DISABLED;
}

FECLIENT DWORD WINAPI EfsClientDuplicateEncryptionInfo(
  LPCWSTR src, LPCWSTR dst, DWORD creation_disp, DWORD attributes,
  const SECURITY_ATTRIBUTES *sa)
{
  if (!src || !dst) {
    return ERROR_INVALID_PARAMETER;
  }
  if (GetFileAttributesW(src) == INVALID_FILE_ATTRIBUTES) {
    return GetLastError();
  }
  HANDLE file = CreateFileW(
    dst, GENERIC_WRITE, 0, (LPSECURITY_ATTRIBUTES)sa, creation_disp,
    attributes, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return GetLastError();
  }
  CloseHandle(file);
  return ERROR_SUCCESS;
}

FECLIENT void WINAPI EfsClientFreeKeyInfo(PVOID key_info)
{
  if (!key_info) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return;
  }
  EFS_RPC_BLOB_RAW *blob = (EFS_RPC_BLOB_RAW *)key_info;
  if (blob->pbData) {
    LocalFree(blob->pbData);
  }
  LocalFree(blob);
}

FECLIENT void WINAPI EfsClientFreeProtectorList(PVOID list_ptr)
{
  if (!list_ptr) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return;
  }
  ENCRYPTION_PROTECTOR_LIST_RAW *list =
    (ENCRYPTION_PROTECTOR_LIST_RAW *)list_ptr;
  if (list->pProtectors) {
    for (DWORD i = 0; i < list->nProtectors; i++) {
      ENCRYPTION_PROTECTOR_RAW *p = list->pProtectors[i];
      if (!p) {
        continue;
      }
      if (p->lpProtectorDescriptor) {
        LocalFree(p->lpProtectorDescriptor);
      }
      if (p->pUserSid) {
        LocalFree(p->pUserSid);
      }
      LocalFree(p);
    }
    LocalFree(list->pProtectors);
  }
  LocalFree(list);
}

FECLIENT void WINAPI EfsClientFreeHashList(PVOID list_ptr)
{
  if (!list_ptr) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return;
  }
  ENCRYPTION_CERTIFICATE_HASH_LIST_RAW *list =
    (ENCRYPTION_CERTIFICATE_HASH_LIST_RAW *)list_ptr;
  if (list->pUsers) {
    for (DWORD i = 0; i < list->nCertHash; i++) {
      ENCRYPTION_CERTIFICATE_HASH_RAW *u = list->pUsers[i];
      if (!u) {
        continue;
      }
      if (u->pHash) {
        if (u->pHash->pbData) {
          LocalFree(u->pHash->pbData);
        }
        LocalFree(u->pHash);
      }
      if (u->pUserSid) {
        LocalFree(u->pUserSid);
      }
      if (u->lpDisplayInformation) {
        LocalFree(u->lpDisplayInformation);
      }
      LocalFree(u);
    }
    LocalFree(list->pUsers);
  }
  LocalFree(list);
}

FECLIENT DWORD WINAPI EfsClientGetKeyInfo(
  LPCWSTR name, DWORD info_class, PVOID *key_info)
{
  if (!name || !key_info) {
    return ERROR_INVALID_PARAMETER;
  }
  *key_info = nullptr;

  if (info_class != EFS_KEY_INFO_BASIC &&
      info_class != EFS_KEY_INFO_COMPAT &&
      info_class != EFS_KEY_INFO_UPDATE &&
      info_class != EFS_KEY_INFO_STATUS &&
      info_class != EFS_KEY_INFO_PROTECTOR) {
    return ERROR_INVALID_PARAMETER;
  }

  if (GetFileAttributesW(name) == INVALID_FILE_ATTRIBUTES) {
    return GetLastError();
  }

  if (info_class == EFS_KEY_INFO_STATUS) {
    EFS_RPC_BLOB_RAW *blob = LocalAlloc(LPTR, sizeof(*blob));
    if (!blob) {
      return ERROR_NOT_ENOUGH_MEMORY;
    }
    EFS_ENCRYPTION_STATUS_INFO_RAW *st = LocalAlloc(LPTR, sizeof(*st));
    if (!st) {
      LocalFree(blob);
      return ERROR_NOT_ENOUGH_MEMORY;
    }
    st->fHasCurrentKey = FALSE;
    st->dwEncryptionError = ERROR_SUCCESS;
    blob->cbData = sizeof(*st);
    blob->pbData = (PBYTE)st;
    *key_info = blob;
    return ERROR_SUCCESS;
  }

  if (info_class == EFS_KEY_INFO_COMPAT) {
    EFS_RPC_BLOB_RAW *blob = LocalAlloc(LPTR, sizeof(*blob));
    if (!blob) {
      return ERROR_NOT_ENOUGH_MEMORY;
    }
    EFS_COMPATIBILITY_INFO_RAW *ci = LocalAlloc(LPTR, sizeof(*ci));
    if (!ci) {
      LocalFree(blob);
      return ERROR_NOT_ENOUGH_MEMORY;
    }
    ci->EfsVersion = 2;
    blob->cbData = sizeof(*ci);
    blob->pbData = (PBYTE)ci;
    *key_info = blob;
    return ERROR_SUCCESS;
  }

  return ERROR_FILE_NOT_ENCRYPTED;
}

FECLIENT DWORD WINAPI EfsClientGetEncryptedFileVersion(
  LPCWSTR name, PDWORD major, PDWORD minor)
{
  if (!name || !major) {
    return ERROR_INVALID_PARAMETER;
  }
  *major = 0;
  if (minor) {
    *minor = 0;
  }

  if (GetFileAttributesW(name) == INVALID_FILE_ATTRIBUTES) {
    return GetLastError();
  }
  return ERROR_FILE_NOT_ENCRYPTED;
}

FECLIENT DWORD WINAPI EfsClientQueryProtectors(
  LPCWSTR name, PVOID *protectors)
{
  if (!name || !protectors) {
    return ERROR_INVALID_PARAMETER;
  }
  *protectors = nullptr;

  if (GetFileAttributesW(name) == INVALID_FILE_ATTRIBUTES) {
    return GetLastError();
  }
  return ERROR_FILE_NOT_ENCRYPTED;
}

FECLIENT DWORD WINAPI EfsClientQueryUsers(LPCWSTR name, PVOID *users)
{
  if (!name || !users) {
    return ERROR_INVALID_PARAMETER;
  }
  *users = nullptr;

  if (GetFileAttributesW(name) == INVALID_FILE_ATTRIBUTES) {
    return GetLastError();
  }
  return ERROR_FILE_NOT_ENCRYPTED;
}

FECLIENT DWORD WINAPI EfsClientQueryRecoveryAgents(
  LPCWSTR name, PVOID *agents)
{
  if (!name || !agents) {
    return ERROR_INVALID_PARAMETER;
  }
  *agents = nullptr;

  if (GetFileAttributesW(name) == INVALID_FILE_ATTRIBUTES) {
    return GetLastError();
  }
  return ERROR_FILE_NOT_ENCRYPTED;
}

FECLIENT DWORD WINAPI EfsClientAddUsers(LPCWSTR name, PVOID cert_list)
{
  if (!name || !cert_list) {
    return ERROR_INVALID_PARAMETER;
  }
  if (GetFileAttributesW(name) == INVALID_FILE_ATTRIBUTES) {
    return GetLastError();
  }
  return ERROR_FILE_NOT_ENCRYPTED;
}

FECLIENT DWORD WINAPI EfsClientRemoveUsers(LPCWSTR name, PVOID hash_list)
{
  if (!name || !hash_list) {
    return ERROR_INVALID_PARAMETER;
  }
  if (GetFileAttributesW(name) == INVALID_FILE_ATTRIBUTES) {
    return GetLastError();
  }
  return ERROR_FILE_NOT_ENCRYPTED;
}

FECLIENT DWORD WINAPI EfsClientOpenFileRaw(
  LPCWSTR name, ULONG flags, PVOID *context)
{
  if (!name || !context) {
    return ERROR_INVALID_PARAMETER;
  }
  *context = nullptr;

  BOOL for_import = (flags & 1u) != 0;
  DWORD access = for_import ? GENERIC_WRITE : GENERIC_READ;
  DWORD disp = for_import ? ((flags & 2u) ? CREATE_ALWAYS : CREATE_NEW)
                          : OPEN_EXISTING;
  HANDLE file = CreateFileW(
    name, access, FILE_SHARE_READ, nullptr, disp, FILE_ATTRIBUTE_NORMAL,
    nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return GetLastError();
  }

  EFS_RAW_CONTEXT *ctx = LocalAlloc(LPTR, sizeof(*ctx));
  if (!ctx) {
    CloseHandle(file);
    return ERROR_NOT_ENOUGH_MEMORY;
  }
  ctx->File = file;
  ctx->Flags = flags;
  *context = ctx;
  return ERROR_SUCCESS;
}

FECLIENT void WINAPI EfsClientCloseFileRaw(PVOID context)
{
  if (!context) {
    return;
  }
  EFS_RAW_CONTEXT *ctx = (EFS_RAW_CONTEXT *)context;
  if (ctx->File && ctx->File != INVALID_HANDLE_VALUE) {
    CloseHandle(ctx->File);
  }
  LocalFree(ctx);
}

FECLIENT DWORD WINAPI EfsClientReadFileRaw(
  PFN_EFS_EXPORT_CB callback, PVOID cb_ctx, PVOID context)
{
  if (!callback || !context) {
    return ERROR_INVALID_PARAMETER;
  }
  EFS_RAW_CONTEXT *ctx = (EFS_RAW_CONTEXT *)context;
  BYTE buf[4096];
  for (;;) {
    DWORD got = 0;
    if (!ReadFile(ctx->File, buf, sizeof(buf), &got, nullptr)) {
      return GetLastError();
    }
    if (!got) {
      return callback(nullptr, cb_ctx, 0);
    }
    DWORD err = callback(buf, cb_ctx, got);
    if (err != ERROR_SUCCESS) {
      return err;
    }
  }
}

FECLIENT DWORD WINAPI EfsClientWriteFileRaw(
  PFN_EFS_IMPORT_CB callback, PVOID cb_ctx, PVOID context)
{
  if (!callback || !context) {
    return ERROR_INVALID_PARAMETER;
  }
  EFS_RAW_CONTEXT *ctx = (EFS_RAW_CONTEXT *)context;
  BYTE buf[4096];
  for (;;) {
    ULONG len = sizeof(buf);
    DWORD err = callback(buf, cb_ctx, &len);
    if (err != ERROR_SUCCESS) {
      return err;
    }
    if (!len) {
      return ERROR_SUCCESS;
    }
    DWORD written = 0;
    if (!WriteFile(ctx->File, buf, len, &written, nullptr)) {
      return GetLastError();
    }
  }
}

FECLIENT DWORD WINAPI EfsClientWriteFileWithHeaderRaw(
  PFN_EFS_IMPORT_CB callback, PVOID cb_ctx, PVOID context, ULONG_PTR a3,
  ULONG_PTR a4, ULONG_PTR a5, ULONG_PTR a6, ULONG_PTR a7)
{
  return EfsClientWriteFileRaw(callback, cb_ctx, context);
}

FECLIENT DWORD WINAPI EfsClientCopyFileRaw(LPCWSTR src, LPCWSTR dst)
{
  if (!src || !dst) {
    return ERROR_INVALID_PARAMETER;
  }
  return CopyFileW(src, dst, FALSE) ? ERROR_SUCCESS : GetLastError();
}

FECLIENT DWORD WINAPI EfsReprotectFile(LPCWSTR name, LPCWSTR protector)
{
  if (!name) {
    return ERROR_INVALID_PARAMETER;
  }
  if (GetFileAttributesW(name) == INVALID_FILE_ATTRIBUTES) {
    return GetLastError();
  }
  return ERROR_FILE_NOT_ENCRYPTED;
}

FECLIENT DWORD WINAPI EfsValidateTokenForConsumer(HANDLE token, PBOOL valid)
{
  if (!valid) {
    return ERROR_INVALID_PARAMETER;
  }
  *valid = FALSE;
  return ERROR_SUCCESS;
}

FECLIENT DWORD WINAPI EfsValidateUserForConsumer(PVOID sid, PBOOL valid)
{
  if (!valid) {
    return ERROR_INVALID_PARAMETER;
  }
  *valid = FALSE;
  return ERROR_SUCCESS;
}

FECLIENT DWORD WINAPI FeClQueryInfo(
  DWORD info_class, PVOID buffer, DWORD size, PDWORD returned)
{
  if (returned) {
    *returned = 0;
  }
  if (!info_class || (size && !buffer)) {
    return ERROR_INVALID_PARAMETER;
  }
  return ERROR_NOT_FOUND;
}

FECLIENT DWORD WINAPI OefsCheckSupport(LPCWSTR path, PBOOL supported)
{
  if (!path || !supported) {
    return ERROR_INVALID_PARAMETER;
  }
  *supported = FALSE;
  return ERROR_SUCCESS;
}

FECLIENT HRESULT WINAPI EdpUnprotectFile(LPCWSTR name, PVOID reserved)
{
  if (!name) {
    return E_INVALIDARG;
  }
  if (GetFileAttributesW(name) == INVALID_FILE_ATTRIBUTES) {
    return HRESULT_FROM_WIN32(GetLastError());
  }
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpSetCredServiceInfo(
  DWORD type, PCWSTR enterprise_id, PCWSTR cred_name, PVOID info, DWORD flags)
{
  if (!type || !enterprise_id || !*enterprise_id) {
    return E_INVALIDARG;
  }
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpQueryCredServiceInfo(
  DWORD type, PCWSTR enterprise_id, PCWSTR cred_name, PVOID info, PDWORD flags)
{
  if (!type || !enterprise_id || !*enterprise_id) {
    return E_INVALIDARG;
  }
  if (flags) {
    *flags = 0;
  }
  return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

FECLIENT HRESULT WINAPI EdpAllowFileAccessForProcess(
  LPCWSTR file_path, DWORD pid)
{
  if (!file_path || !pid) {
    return E_INVALIDARG;
  }
  if (GetFileAttributesW(file_path) == INVALID_FILE_ATTRIBUTES) {
    return HRESULT_FROM_WIN32(GetLastError());
  }
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpContainerizeFile(
  LPCWSTR file_path, LPCWSTR identity)
{
  if (!file_path || !identity) {
    return E_INVALIDARG;
  }
  if (GetFileAttributesW(file_path) == INVALID_FILE_ATTRIBUTES) {
    return HRESULT_FROM_WIN32(GetLastError());
  }
  return HRESULT_FROM_WIN32(ERROR_EFS_DISABLED);
}

FECLIENT HRESULT WINAPI EdpDecontainerizeFile(
  LPCWSTR file_path, PVOID reserved)
{
  return EdpUnprotectFile(file_path, reserved);
}

FECLIENT HRESULT WINAPI EdpGetContainerIdentity(
  LPCWSTR file_path, LPWSTR *identity)
{
  if (!file_path || !identity) {
    return E_INVALIDARG;
  }
  *identity = nullptr;
  if (GetFileAttributesW(file_path) == INVALID_FILE_ATTRIBUTES) {
    return HRESULT_FROM_WIN32(GetLastError());
  }
  return HRESULT_FROM_WIN32(ERROR_FILE_NOT_ENCRYPTED);
}

FECLIENT HRESULT WINAPI EdpCredentialCreate(
  DWORD type, LPCWSTR enterprise_id, LPCWSTR name, LPCWSTR value)
{
  if (!enterprise_id || !name) {
    return E_INVALIDARG;
  }
  EDP_CRED_ENTRY *entry = LocalAlloc(LPTR, sizeof(*entry));
  if (!entry) {
    return E_OUTOFMEMORY;
  }
  entry->Type = type;
  entry->EnterpriseId = fe_dup_w(enterprise_id);
  entry->Name = fe_dup_w(name);
  entry->Value = value ? fe_dup_w(value) : fe_dup_w(L"");
  if (!entry->EnterpriseId || !entry->Name || !entry->Value) {
    LocalFree(entry->EnterpriseId);
    LocalFree(entry->Name);
    LocalFree(entry->Value);
    LocalFree(entry);
    return E_OUTOFMEMORY;
  }
  AcquireSRWLockExclusive(&g_edp_lock);
  entry->Next = g_edp_creds;
  g_edp_creds = entry;
  ReleaseSRWLockExclusive(&g_edp_lock);
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpCredentialDelete(
  DWORD type, LPCWSTR enterprise_id, LPCWSTR name, LPCWSTR a3, DWORD flags)
{
  if (!enterprise_id || !name) {
    return E_INVALIDARG;
  }
  EDP_CRED_ENTRY *removed = nullptr;
  AcquireSRWLockExclusive(&g_edp_lock);
  for (EDP_CRED_ENTRY **p = &g_edp_creds; *p; p = &(*p)->Next) {
    if ((*p)->Type == type && !_wcsicmp((*p)->EnterpriseId, enterprise_id) &&
        !_wcsicmp((*p)->Name, name)) {
      removed = *p;
      *p = removed->Next;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_edp_lock);
  if (!removed) {
    return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
  }
  LocalFree(removed->EnterpriseId);
  LocalFree(removed->Name);
  LocalFree(removed->Value);
  LocalFree(removed);
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpCredentialExists(
  DWORD type, LPCWSTR enterprise_id, LPCWSTR name, PBOOL exists)
{
  if (!enterprise_id || !name || !exists) {
    return E_INVALIDARG;
  }
  BOOL found = FALSE;
  AcquireSRWLockShared(&g_edp_lock);
  for (EDP_CRED_ENTRY *cur = g_edp_creds; cur; cur = cur->Next) {
    if (cur->Type == type && !_wcsicmp(cur->EnterpriseId, enterprise_id) &&
        !_wcsicmp(cur->Name, name)) {
      found = TRUE;
      break;
    }
  }
  ReleaseSRWLockShared(&g_edp_lock);
  *exists = found;
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpCredentialQuery(
  DWORD type, LPCWSTR enterprise_id, LPCWSTR name, LPWSTR *value)
{
  if (!enterprise_id || !name || !value) {
    return E_INVALIDARG;
  }
  *value = nullptr;
  AcquireSRWLockShared(&g_edp_lock);
  for (EDP_CRED_ENTRY *cur = g_edp_creds; cur; cur = cur->Next) {
    if (cur->Type == type && !_wcsicmp(cur->EnterpriseId, enterprise_id) &&
        !_wcsicmp(cur->Name, name)) {
      *value = fe_dup_w(cur->Value);
      ReleaseSRWLockShared(&g_edp_lock);
      return *value ? S_OK : E_OUTOFMEMORY;
    }
  }
  ReleaseSRWLockShared(&g_edp_lock);
  return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

FECLIENT HRESULT WINAPI EdpDplPolicyEnabledForUser(PVOID sid, PBOOL enabled)
{
  if (!enabled) {
    return E_INVALIDARG;
  }
  *enabled = FALSE;
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpDplStartCredServiceIfDplEnabledForUser(PVOID sid)
{
  BOOL enabled = FALSE;
  HRESULT hr = EdpDplPolicyEnabledForUser(sid, &enabled);
  if (FAILED(hr)) {
    return hr;
  }
  return enabled ? HRESULT_FROM_WIN32(ERROR_SERVICE_NOT_ACTIVE) : S_OK;
}

FECLIENT HRESULT WINAPI EdpDplUpgradePinInfo(
  PVOID sid, PVOID a1, PVOID a2, PVOID a3)
{
  if (!sid && !a1) {
    return E_INVALIDARG;
  }
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpDplUpgradeVerifyUser(
  PVOID sid, PVOID a1, PVOID a2, PVOID a3)
{
  if (!sid && !a1) {
    return E_INVALIDARG;
  }
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpDplUserCredentialsSet(
  PVOID sid, PVOID a1, PVOID a2, PVOID a3, PVOID a4)
{
  if (!sid && !a1) {
    return E_INVALIDARG;
  }
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpDplUserUnlockComplete(
  PVOID sid, PVOID a1, PVOID a2)
{
  if (!sid && !a1) {
    return E_INVALIDARG;
  }
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpDplUserUnlockStart(
  PVOID sid, PVOID a1, PVOID a2, PVOID a3, PVOID a4)
{
  if (!sid && !a1) {
    return E_INVALIDARG;
  }
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpGetCredServiceState(
  PVOID sid, PDWORD state, PVOID a2, PVOID a3)
{
  if (!state) {
    return E_INVALIDARG;
  }
  *state = 0;
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpIsConsumerDataProtectionEnforced(
  LPCWSTR path, PBOOL enforced)
{
  if (!enforced) {
    return E_INVALIDARG;
  }
  *enforced = FALSE;
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpIsConsumerDataProtectionSupported(PBOOL supported)
{
  if (!supported) {
    return E_INVALIDARG;
  }
  *supported = FALSE;
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpPurgeAppLearningEvents(PVOID a0, PVOID a1)
{
  if (!a0 && !a1) {
    return E_INVALIDARG;
  }
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpQueryDplEnforcedPolicyOwnerIds(
  PVOID sid, LPWSTR *ids)
{
  if (!ids) {
    return E_INVALIDARG;
  }
  *ids = nullptr;
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpQueryRevokedPolicyOwnerIds(
  PVOID sid, DWORD flags, LPWSTR *ids)
{
  if (!ids) {
    return E_INVALIDARG;
  }
  *ids = nullptr;
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpRmsClearKeys(PVOID sid, DWORD flags)
{
  EDP_CRED_ENTRY *head = nullptr;
  AcquireSRWLockExclusive(&g_edp_lock);
  head = g_edp_creds;
  g_edp_creds = nullptr;
  ReleaseSRWLockExclusive(&g_edp_lock);
  while (head) {
    EDP_CRED_ENTRY *next = head->Next;
    LocalFree(head->EnterpriseId);
    LocalFree(head->Name);
    LocalFree(head->Value);
    LocalFree(head);
    head = next;
  }
  return S_OK;
}

FECLIENT HRESULT WINAPI EdpWriteLogSiteLearningEvents(PVOID a0, PVOID a1)
{
  if (!a0 && !a1) {
    return E_INVALIDARG;
  }
  return S_OK;
}

FECLIENT HRESULT WINAPI DpQueryUserProtectorDescriptor(
  PVOID a0, PVOID a1, PVOID a2, PVOID *out)
{
  if (!out) {
    return E_INVALIDARG;
  }
  *out = nullptr;
  return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

FECLIENT HRESULT WINAPI DpQueryUserProtectorDescriptorInfo(
  PVOID a0, PVOID a1, PVOID a2, PVOID *out)
{
  if (!out) {
    return E_INVALIDARG;
  }
  *out = nullptr;
  return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

FECLIENT HRESULT WINAPI GetLockSessionUnwrappedKey(
  ULONG_PTR a0, ULONG_PTR a1, ULONG_PTR a2, ULONG_PTR a3, ULONG_PTR a4,
  ULONG_PTR a5, ULONG_PTR a6)
{
  if (!a0 || !a6) {
    return E_INVALIDARG;
  }
  return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

FECLIENT HRESULT WINAPI GetLockSessionWrappedKey(
  ULONG_PTR a0, ULONG_PTR a1, ULONG_PTR a2, ULONG_PTR a3, ULONG_PTR a4,
  ULONG_PTR a5, ULONG_PTR a6)
{
  if (!a0 || !a6) {
    return E_INVALIDARG;
  }
  return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

static __attribute__((unused)) DWORD WINAPI EfsClientSetEncryptionKey(
  PVOID cert, DWORD flags, PVOID reserved)
{
  if (!cert) {
    return ERROR_INVALID_PARAMETER;
  }
  return ERROR_EFS_DISABLED;
}

static __attribute__((unused)) DWORD WINAPI EfsClientEncryptionDisable(LPCWSTR dir, BOOL disable)
{
  if (!dir) {
    return ERROR_INVALID_PARAMETER;
  }
  if (GetFileAttributesW(dir) == INVALID_FILE_ATTRIBUTES) {
    return GetLastError();
  }
  return ERROR_SUCCESS;
}

static __attribute__((unused)) DWORD WINAPI EfsClientUsePinForEncryptedFiles(
  PVOID hash, PVOID pin, DWORD flags)
{
  if (!hash) {
    return ERROR_INVALID_PARAMETER;
  }
  return ERROR_EFS_DISABLED;
}

static __attribute__((unused)) DWORD WINAPI EfsClientAddUsersEx(
  LPCWSTR name, PVOID cert_list, DWORD flags)
{
  return EfsClientAddUsers(name, cert_list);
}

static __attribute__((unused)) DWORD WINAPI EfsClientFlushEfsCache(ULONG_PTR a0)
{
  return ERROR_SUCCESS;
}

static DWORD WINAPI fe_slot0(ULONG_PTR a0) { (void)a0; return ERROR_NOT_SUPPORTED; }
static DWORD WINAPI fe_slot3(ULONG_PTR a0, ULONG_PTR a1, ULONG_PTR a2) { (void)a0; (void)a1; (void)a2; return ERROR_NOT_SUPPORTED; }
static DWORD WINAPI fe_slot4(ULONG_PTR a0, ULONG_PTR a1, ULONG_PTR a2) { (void)a0; (void)a1; (void)a2; return ERROR_NOT_SUPPORTED; }
static DWORD WINAPI fe_slot5(ULONG_PTR a0, ULONG_PTR a1, ULONG_PTR a2) { (void)a0; (void)a1; (void)a2; return ERROR_NOT_SUPPORTED; }
static DWORD WINAPI fe_slot6(ULONG_PTR a0) { (void)a0; return ERROR_NOT_SUPPORTED; }
static DWORD WINAPI fe_slot7(ULONG_PTR a0, ULONG_PTR a1) { (void)a0; (void)a1; return ERROR_NOT_SUPPORTED; }
static DWORD WINAPI fe_slot8(ULONG_PTR a0, ULONG_PTR a1) { (void)a0; (void)a1; return ERROR_NOT_SUPPORTED; }
static DWORD WINAPI fe_slot9(ULONG_PTR a0, ULONG_PTR a1) { (void)a0; (void)a1; return ERROR_NOT_SUPPORTED; }
static DWORD WINAPI fe_slot10(ULONG_PTR a0, ULONG_PTR a1) { (void)a0; (void)a1; return ERROR_NOT_SUPPORTED; }
static DWORD WINAPI fe_slot11(ULONG_PTR a0, ULONG_PTR a1, ULONG_PTR a2) { (void)a0; (void)a1; (void)a2; return ERROR_NOT_SUPPORTED; }
static DWORD WINAPI fe_slot12(ULONG_PTR a0) { (void)a0; return ERROR_NOT_SUPPORTED; }
static DWORD WINAPI fe_slot13(ULONG_PTR a0, ULONG_PTR a1, ULONG_PTR a2, ULONG_PTR a3, ULONG_PTR a4) { (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; return ERROR_NOT_SUPPORTED; }
static DWORD WINAPI fe_slot14(ULONG_PTR a0, ULONG_PTR a1) { (void)a0; (void)a1; return ERROR_NOT_SUPPORTED; }
static DWORD WINAPI fe_slot15(ULONG_PTR a0, ULONG_PTR a1, ULONG_PTR a2) { (void)a0; (void)a1; (void)a2; return ERROR_NOT_SUPPORTED; }
static DWORD WINAPI fe_slot16(ULONG_PTR a0) { (void)a0; return ERROR_NOT_SUPPORTED; }
static DWORD WINAPI fe_slot17(ULONG_PTR a0, ULONG_PTR a1, ULONG_PTR a2) { (void)a0; (void)a1; (void)a2; return ERROR_NOT_SUPPORTED; }
static DWORD WINAPI fe_slot18(ULONG_PTR a0, ULONG_PTR a1, ULONG_PTR a2) { (void)a0; (void)a1; (void)a2; return ERROR_NOT_SUPPORTED; }
static DWORD WINAPI fe_slot19(ULONG_PTR a0) { (void)a0; return ERROR_NOT_SUPPORTED; }

/* The local contract keeps unsupported EFS/EDP operations on the dispatch table
 * returning ERROR_NOT_SUPPORTED; slots 1 and 2 keep decrypt/status semantics. */
static const void *const dispatch_table[] = {
  fe_slot0,
  EfsClientDecryptFile,
  EfsClientFileEncryptionStatus,
  fe_slot3,
  fe_slot4,
  fe_slot5,
  fe_slot6,
  fe_slot7,
  fe_slot8,
  fe_slot9,
  fe_slot10,
  fe_slot11,
  fe_slot12,
  fe_slot13,
  fe_slot14,
  fe_slot15,
  fe_slot16,
  fe_slot17,
  fe_slot18,
  fe_slot19,
};

static const struct {
  DWORD revision;
  const void *const *table;
} client_info = {0x10000, dispatch_table};

FECLIENT DWORD WINAPI EfsUtilGetCurrentKey(
  PVOID *cert_hash, DWORD *hash_size, DWORD *flags, PVOID reserved)
{
  if (!cert_hash || !hash_size) {
    return ERROR_INVALID_PARAMETER;
  }

  *cert_hash = nullptr;
  *hash_size = 0;
  if (flags) {
    *flags = 0;
  }

  return ERROR_EFS_DISABLED;
}

FECLIENT BOOL WINAPI FeClientInitialize(DWORD revision, const void **info)
{
  if (!info) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *info = &client_info;
  return TRUE;
}
