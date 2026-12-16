#include "ngcsvc_private.h"
#include "../lib/localrpc/caller.h"
#include "ngcsvc/ngcsvc.h"

#define NCRYPT_SILENT_FLAG_ 0x40
#define NCRYPT_DO_NOT_FINALIZE_FLAG_ 0x400
#define NCRYPT_AUTHORITY_KEY_FLAG_ 0x100
#define NCRYPT_PREFER_VBS_FLAG_ 0x20000
#define NCRYPT_REQUIRE_VBS_FLAG_ 0x40000
#define SOFTWARE_PROVIDER L"Microsoft Software Key Storage Provider"
#define PROVIDER_NAME L"Microsoft Passport Key Storage Provider"
#define MAX_USER_KEY_CONTEXTS 32
#define MAX_NAMED_GENERATIONS 2
#define NCRYPTBUFFER_PKCS_KEY_NAME_ 45
#define NCRYPT_CLAIM_AUTHORITY_AND_SUBJECT_ 2
#define RSA_PUBLIC_MAGIC 0x31415352
#define RSA_FULL_PRIVATE_MAGIC 0x33415352
#define KEY_BITS 2048
#define PLATFORM_PROVIDER L"Microsoft Platform Crypto Provider"

NCRYPTAPI SECURITY_STATUS WINAPI NCryptSignHash(NCRYPT_KEY_HANDLE key, void *padding, BYTE *digest, DWORD digest_size,
                                                BYTE *signature, DWORD capacity, DWORD *size, DWORD flags);
NCRYPTAPI SECURITY_STATUS WINAPI NCryptImportKey(NCRYPT_PROV_HANDLE provider, NCRYPT_KEY_HANDLE import_key, LPCWSTR type,
                                                 void *parameters, NCRYPT_KEY_HANDLE *key, PBYTE data, DWORD size,
                                                 DWORD flags);
NCRYPTAPI SECURITY_STATUS WINAPI NCryptExportKey(NCRYPT_KEY_HANDLE key, NCRYPT_KEY_HANDLE export_key, LPCWSTR type,
                                                 void *parameters, PBYTE output, DWORD size, DWORD *result, DWORD flags);
NCRYPTAPI SECURITY_STATUS WINAPI NCryptVerifyClaim(NCRYPT_KEY_HANDLE subject, NCRYPT_KEY_HANDLE authority, DWORD type,
                                                   void *parameters, PBYTE claim, DWORD size, void *output, DWORD flags);
typedef struct RSA_BLOB {
    ULONG Magic, BitLength, cbPublicExp, cbModulus, cbPrime1, cbPrime2;
} RSA_BLOB;

typedef struct PROVIDER {
    ULONG Kind;
    LOCAL_RPC_CALLER Caller;
    LONG References, Keys;
    ULONGLONG Window;
    BOOLEAN WindowSet, WindowShort;
} PROVIDER;

typedef struct KEY {
    ULONG Kind;
    LOCAL_RPC_CALLER Caller;
    PROVIDER *Provider;
    NCRYPT_PROV_HANDLE Software;
    NCRYPT_KEY_HANDLE Key;
    BCRYPT_KEY_HANDLE NamedKey;
    struct KEY *NextNamed;
    ULONG_PTR NamedContext;
    NGC_KEY_RECORD Record;
    DWORD Usage;
    BOOLEAN Silent, Created, Finalized, Named, Overwrite;
    WCHAR Name[];
} KEY;

static KEY *named_keys;
static unsigned named_generations;
static ULONG_PTR next_named_context = 1;
static CRITICAL_SECTION g_lock;

static void check_context(void *context, ULONG kind)
{
    const PROVIDER *header = context;
    LOCAL_RPC_CALLER caller;
    if (!header || ((ULONG_PTR)header & 1) || header->Kind != kind || local_rpc_caller(nullptr, &caller) ||
        memcmp(&caller, &header->Caller, sizeof(caller)))
        RpcRaiseException(RPC_S_ACCESS_DENIED);
}

/* A named context can survive a failed delete reply in the RPC runtime.
 * Its identifier remains safe to resolve after the key has been freed. */
static KEY *resolve_key_context(NGC_KSP_KEY context)
{
    ULONG_PTR id = (ULONG_PTR)context;
    if (!(id & 1))
        return context;
    for (KEY *key = named_keys; key; key = key->NextNamed)
        if (key->NamedContext == id)
            return key;
    return nullptr;
}

static KEY *check_key_context(handle_t binding, NGC_KSP_KEY context)
{
    KEY *key = context;
    if ((ULONG_PTR)context & 1) {
        EnterCriticalSection(&g_lock);
        key = resolve_key_context(context);
        LeaveCriticalSection(&g_lock);
        if (!key)
            RpcRaiseException((RPC_STATUS)NTE_INVALID_HANDLE);
    }
    check_context(key, 2);
    if (key->Named && NgcCheckNamedCaller(binding))
        RpcRaiseException((RPC_STATUS)NTE_PERM);
    /* RPC dispatch and rundown for a connection are serialized. */
    return key;
}

void NgcKspInit(void)
{
    static LONG once;
    if (!InterlockedExchange(&once, 1))
        InitializeCriticalSection(&g_lock);
}

void *WINAPI MIDL_user_allocate(size_t size)
{
    return LocalAlloc(LMEM_FIXED, size);
}

void WINAPI MIDL_user_free(void *p)
{
    LocalFree(p);
}

/* the service tells a failure by an exception, as SecurityStatusErrorContract of ngcsvc.dll under its stubs. */
static long leave(LONG status)
{
    LeaveCriticalSection(&g_lock);
    if (status < 0)
        RpcRaiseException((RPC_STATUS)status);
    return status;
}

/* Send the required size in the normal RPC reply on a short output buffer. */
static long leave_with_size(LONG status)
{
    if (status != NTE_BUFFER_TOO_SMALL)
        return leave(status);
    LeaveCriticalSection(&g_lock);
    return status;
}

static LONG export_data(const void *data, DWORD size, BYTE *output, DWORD room, unsigned long *result)
{
    *result = size;
    if (!output)
        return 0;
    if (size > room)
        return NTE_BUFFER_TOO_SMALL;
    memcpy(output, data, size);
    return 0;
}

static BOOL sized(const void *buffer, DWORD size)
{
    return buffer ? size != 0 : size == 0;
}

static void release_provider(PROVIDER *p)
{
    if (!--p->References)
        LocalFree(p);
}

static void free_key(KEY *k)
{
    if (k->NamedKey)
        BCryptDestroyKey(k->NamedKey);
    if (k->Key)
        NCryptFreeObject(k->Key);
    if (k->Software)
        NCryptFreeObject(k->Software);
    if (k->Provider) {
        if (k->Named) {
            KEY **link = &named_keys;
            while (*link != k)
                link = &(*link)->NextNamed;
            *link = k->NextNamed;
        }
        k->Provider->Keys--;
        release_provider(k->Provider);
    }
    LocalFree(k);
}

static LONG new_key(PROVIDER *p, BOOL silent, KEY **key)
{
    KEY *k = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, sizeof(*k));
    if (!k)
        return NTE_NO_MEMORY;
    k->Kind = 2;
    k->Caller = p->Caller;
    k->Silent = silent != 0;
    LONG status = NCryptOpenStorageProvider(&k->Software, SOFTWARE_PROVIDER, 0);
    if (status < 0) {
        k->Software = 0;
        free_key(k);
        return status;
    }
    *key = k;
    return 0;
}

static void keep_key(PROVIDER *p, KEY *k)
{
    k->Provider = p;
    p->References++;
    p->Keys++;
    if (k->Named) {
        k->NextNamed = named_keys;
        named_keys = k;
    }
}

static LONG named_key(PROVIDER *p, const WCHAR *name, BOOL create, DWORD flags, NGC_KSP_KEY *out)
{
    if (next_named_context == (ULONG_PTR)-1)
        return NTE_NO_MEMORY;
    NGC_KEY_RECORD record = {};
    PSID owner = p->Caller.sid;
    LONG status = NgcIdentifyKeyName(owner, name, &record);
    if (status)
        return status;
    BOOL overwrite = create && (flags & NCRYPT_OVERWRITE_KEY_FLAG);
    if (create && !overwrite) {
        status = NgcStoreExists(owner, &record);
        if (status != NTE_NOT_FOUND)
            return status ? status : NTE_EXISTS;
    }
    unsigned count = 0;
    for (KEY *key = named_keys; key; key = key->NextNamed)
        if (EqualSid(owner, key->Caller.sid) && ++count == MAX_USER_KEY_CONTEXTS)
            return NTE_NO_MEMORY;
    size_t bytes = (wcslen(name) + 1) * sizeof(WCHAR);
    KEY *key = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, sizeof(*key) + bytes);
    if (!key)
        return NTE_NO_MEMORY;
    key->Kind = 2;
    key->Caller = p->Caller;
    key->Record = record;
    key->Usage = 2;
    key->Named = TRUE;
    key->Created = create;
    key->Overwrite = overwrite;
    memcpy(key->Name, name, bytes);

    if (!create) {
        status = NgcStoreLoad(owner, &key->Record, &key->NamedKey);
        if (status) {
            free_key(key);
            return status == NTE_NOT_FOUND ? NTE_BAD_KEYSET : status;
        }
        key->Finalized = TRUE;
    }
    key->NamedContext = next_named_context;
    next_named_context += 2;
    keep_key(p, key);
    *out = (NGC_KSP_KEY)key->NamedContext;
    return 0;
}

long WINAPI NgcKsp_OpenStorageProvider_s(handle_t h, NGC_KSP_PROVIDER *phProvider)
{
    PROVIDER *p = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, sizeof(*p));
    if (!p)
        RpcRaiseException((RPC_STATUS)NTE_NO_MEMORY);
    p->Kind = 1;
    if (local_rpc_caller(h, &p->Caller)) {
        LocalFree(p);
        RpcRaiseException(RPC_S_ACCESS_DENIED);
    }
    p->References = 1;
    *phProvider = p;
    return 0;
}

long WINAPI NgcKsp_EnumKeys_s(handle_t h, NGC_KSP_PROVIDER hProvider, unsigned short *pszScope,
                              NGC_KSP_RPC_KEY_NAME **ppKeyName, NGC_KSP_ENUM_STATE *ppEnumState, unsigned long dwFlags)
{
    check_context(hProvider, 1);
    *ppKeyName = nullptr;
    if (dwFlags & ~NCRYPT_SILENT_FLAG_)
        RpcRaiseException((RPC_STATUS)NTE_BAD_FLAGS);
    RpcRaiseException((RPC_STATUS)(pszScope ? NTE_INVALID_PARAMETER : NTE_NO_MORE_ITEMS));
}

long WINAPI NgcKsp_FreeBuffer_s(handle_t h, NGC_KSP_ENUM_STATE *ppEnumState)
{
    if (!*ppEnumState)
        RpcRaiseException((RPC_STATUS)NTE_INVALID_PARAMETER);
    LocalFree(*ppEnumState);
    *ppEnumState = nullptr;
    return 0;
}

long WINAPI NgcKsp_FreeProvider_s(handle_t h, NGC_KSP_PROVIDER *phProvider)
{
    check_context(*phProvider, 1);
    if (!*phProvider)
        RpcRaiseException((RPC_STATUS)NTE_INVALID_PARAMETER);
    EnterCriticalSection(&g_lock);
    release_provider(*phProvider);
    *phProvider = nullptr;
    return leave(0);
}

long WINAPI NgcKsp_FreeKey_s(handle_t h, NGC_KSP_KEY *phKey)
{
    KEY *key = check_key_context(h, *phKey);
    EnterCriticalSection(&g_lock);
    free_key(key);
    *phKey = nullptr;
    return leave(0);
}

long WINAPI NgcKsp_OpenKey_s(handle_t h, NGC_KSP_PROVIDER hProvider, NGC_KSP_KEY *phKey, unsigned short *pszKeyName,
                             unsigned long dwLegacyKeySpec, unsigned long dwFlags)
{
    check_context(hProvider, 1);
    *phKey = nullptr;
    if (dwLegacyKeySpec)
        RpcRaiseException((RPC_STATUS)NTE_INVALID_PARAMETER);
    if (dwFlags & ~(NCRYPT_SILENT_FLAG_ | NCRYPT_AUTHORITY_KEY_FLAG_ | NCRYPT_MACHINE_KEY_FLAG))
        RpcRaiseException((RPC_STATUS)NTE_BAD_FLAGS);
    if (NgcCheckNamedCaller(h))
        RpcRaiseException((RPC_STATUS)NTE_PERM);
    if (dwFlags & (NCRYPT_AUTHORITY_KEY_FLAG_ | NCRYPT_MACHINE_KEY_FLAG))
        RpcRaiseException((RPC_STATUS)NTE_NOT_SUPPORTED);
    EnterCriticalSection(&g_lock);
    return leave(named_key(hProvider, pszKeyName, FALSE, dwFlags, phKey));
}

/* NgcEphemeralKey::Create: an rsa key of 2048 bits for signing, in the software provider. */
static LONG create_key(PROVIDER *p, const WCHAR *algorithm, BOOL silent, KEY **key)
{
    KEY *k = nullptr;
    LONG status = new_key(p, silent, &k);
    if (status < 0)
        return NgcStatusFromHresult(status);
    DWORD bits = NGC_RSA_BITS, usage = 2;
    if (_wcsicmp(algorithm, L"RSA"))
        status = NTE_INVALID_PARAMETER;
    else
        status = NCryptCreatePersistedKey(k->Software, &k->Key, algorithm, nullptr, 0, silent ? NCRYPT_SILENT_FLAG_ : 0);
    if (status >= 0)
        status = NCryptSetProperty(k->Key, L"Length", (BYTE *)&bits, sizeof(bits), 0);
    if (status >= 0)
        status = NCryptSetProperty(k->Key, L"Key Usage", (BYTE *)&usage, sizeof(usage), 0);
    if (status < 0) {
        free_key(k);
        return status;
    }
    k->Usage = usage;
    k->Created = TRUE;
    keep_key(p, k);
    *key = k;
    return 0;
}

long WINAPI NgcKsp_CreatePersistedKey_s(handle_t h, NGC_KSP_PROVIDER hProvider, NGC_KSP_KEY *phKey,
                                        unsigned short *pszAlgId, unsigned short *pszKeyName,
                                        unsigned long dwLegacyKeySpec, unsigned long dwFlags)
{
    check_context(hProvider, 1);
    *phKey = nullptr;
    if (dwLegacyKeySpec)
        RpcRaiseException((RPC_STATUS)NTE_INVALID_PARAMETER);
    if (dwFlags & ~(NCRYPT_MACHINE_KEY_FLAG | NCRYPT_SILENT_FLAG_ | NCRYPT_OVERWRITE_KEY_FLAG |
                    NCRYPT_PREFER_VBS_FLAG_ | NCRYPT_REQUIRE_VBS_FLAG_))
        RpcRaiseException((RPC_STATUS)NTE_BAD_FLAGS);
    if ((dwFlags & NCRYPT_REQUIRE_VBS_FLAG_) || (pszKeyName && (dwFlags & NCRYPT_MACHINE_KEY_FLAG)))
        RpcRaiseException((RPC_STATUS)NTE_NOT_SUPPORTED);
    if (dwFlags & ~(NCRYPT_SILENT_FLAG_ | (pszKeyName ? NCRYPT_OVERWRITE_KEY_FLAG : 0)))
        return NTE_BAD_FLAGS;
    if (pszKeyName) {
        if (NgcCheckNamedCaller(h))
            RpcRaiseException((RPC_STATUS)NTE_PERM);
        if (_wcsicmp(pszAlgId, L"RSA"))
            RpcRaiseException((RPC_STATUS)NTE_NOT_SUPPORTED);
    }
    EnterCriticalSection(&g_lock);
    if (pszKeyName)
        return leave(named_key(hProvider, pszKeyName, TRUE, dwFlags, phKey));
    return leave(create_key(hProvider, pszAlgId, dwFlags & NCRYPT_SILENT_FLAG_, (KEY **)phKey));
}

long WINAPI NgcKsp_GetProviderProperty_s(handle_t h, NGC_KSP_PROVIDER hProvider, unsigned short *pszProperty,
                                         byte *pbOutput, unsigned long cbOutput, unsigned long *pcbResult,
                                         unsigned long dwFlags)
{
    check_context(hProvider, 1);
    PROVIDER *p = hProvider;
    if (!sized(pbOutput, cbOutput))
        RpcRaiseException((RPC_STATUS)NTE_INVALID_PARAMETER);
    if (dwFlags & ~NCRYPT_SILENT_FLAG_)
        RpcRaiseException((RPC_STATUS)NTE_BAD_FLAGS);
    EnterCriticalSection(&g_lock);
    DWORD number = 0;
    LONG status = NTE_NOT_SUPPORTED;
    if (!_wcsicmp(pszProperty, L"HWND Handle")) {
        /* a window given as 4 bytes comes back as 4. */
        if (!p->WindowSet)
            status = NTE_NO_KEY;
        else
            status = export_data(&p->Window, p->WindowShort ? 4 : 8, pbOutput, cbOutput, pcbResult);
        return leave_with_size(status);
    }
    if (!_wcsicmp(pszProperty, L"Version"))
        number = 0x10000;
    else if (!_wcsicmp(pszProperty, L"Impl Type"))
        number = NCRYPT_IMPL_SOFTWARE_FLAG;
    else if (!_wcsicmp(pszProperty, L"Max Name Length"))
        number = NGC_MAX_NAME;
    else if (!_wcsicmp(pszProperty, L"Name"))
        return leave_with_size(export_data(PROVIDER_NAME, sizeof(PROVIDER_NAME), pbOutput, cbOutput, pcbResult));
    else if (!_wcsicmp(pszProperty, L"NgcContainerSecureId"))
        return leave((LONG)0x80070490);
    else
        return leave(status);
    return leave_with_size(export_data(&number, sizeof(number), pbOutput, cbOutput, pcbResult));
}

long WINAPI NgcKsp_SetProviderProperty_s(handle_t h, NGC_KSP_PROVIDER hProvider, unsigned short *pszProperty,
                                         byte *pbInput, unsigned long cbInput, unsigned long dwFlags)
{
    check_context(hProvider, 1);
    PROVIDER *p = hProvider;
    if (!pbInput || cbInput - 1 > 0xFFFFF)
        RpcRaiseException((RPC_STATUS)NTE_INVALID_PARAMETER);
    if (dwFlags & ~NCRYPT_SILENT_FLAG_)
        RpcRaiseException((RPC_STATUS)NTE_BAD_FLAGS);
    if (!_wcsicmp(pszProperty, L"PinCacheFreeApplicationTicket") || !_wcsicmp(pszProperty, L"PinCacheFlags") ||
        !_wcsicmp(pszProperty, L"Use Context"))
        return NTE_NOT_SUPPORTED;
    if (_wcsicmp(pszProperty, L"HWND Handle"))
        RpcRaiseException((RPC_STATUS)NTE_NOT_SUPPORTED);
    if (cbInput != 4 && cbInput != 8)
        RpcRaiseException((RPC_STATUS)NTE_BAD_DATA);
    EnterCriticalSection(&g_lock);
    p->Window = cbInput == 4 ? (ULONGLONG)(LONGLONG) * (LONG *)pbInput : *(ULONGLONG *)pbInput;
    p->WindowShort = cbInput == 4;
    p->WindowSet = TRUE;
    /* the window is handed to every key of the provider and the answer of the last one is returned: a key without a
     * name does not take it. */
    return leave(p->Keys ? NTE_NOT_SUPPORTED : 0);
}

/* NgcKspKey::DefaultGetProperty: the same for every key, whatever was imported. */
static LONG key_property(KEY *k, const WCHAR *name, BYTE *output, DWORD room, unsigned long *result)
{
    DWORD numbers[4] = {0};
    if (k->Named && !_wcsicmp(name, NCRYPT_NAME_PROPERTY))
        return export_data(k->Name, (DWORD)((wcslen(k->Name) + 1) * sizeof(WCHAR)), output, room, result);
    if (k->Named && !_wcsicmp(name, NCRYPT_IMPL_TYPE_PROPERTY)) {
        numbers[0] = NCRYPT_IMPL_SOFTWARE_FLAG;
        return export_data(numbers, sizeof(DWORD), output, room, result);
    }
    if (!_wcsicmp(name, L"Export Policy"))
        return export_data(numbers, 4, output, room, result);
    if (!_wcsicmp(name, L"Algorithm Group") || !_wcsicmp(name, L"Algorithm Name"))
        return export_data(L"RSA", sizeof(L"RSA"), output, room, result);
    if (!_wcsicmp(name, L"Key Usage"))
        return export_data(&k->Usage, 4, output, room, result);
    numbers[0] = NGC_RSA_BITS;
    if (!_wcsicmp(name, L"Length"))
        return export_data(numbers, 4, output, room, result);
    if (_wcsicmp(name, L"Lengths"))
        return NTE_NOT_SUPPORTED;
    numbers[1] = numbers[3] = NGC_RSA_BITS;
    return export_data(numbers, sizeof(numbers), output, room, result);
}

long WINAPI NgcKsp_GetKeyProperty_s(handle_t h, NGC_KSP_KEY hKey, unsigned short *pszProperty, byte *pbOutput,
                                    unsigned long cbOutput, unsigned long *pcbResult, unsigned long dwFlags)
{
    KEY *key = check_key_context(h, hKey);
    if (!sized(pbOutput, cbOutput))
        RpcRaiseException((RPC_STATUS)NTE_INVALID_PARAMETER);
    unsigned long flags = dwFlags & ~NCRYPT_SILENT_FLAG_;
    BOOL bad;
    if (!_wcsicmp(pszProperty, L"NgcGestureRetryCount") || !_wcsicmp(pszProperty, L"NgcDeviceWipeRetryCount") ||
        !_wcsicmp(pszProperty, L"NgcSoftLockoutInfo") || !_wcsicmp(pszProperty, L"NgcGestureCharacteristics"))
        bad = flags != 1;
    else if (!_wcsicmp(pszProperty, L"Security Descr"))
        bad = (flags & ~0xFul) != 0;
    else
        bad = flags != 0;
    if (bad)
        RpcRaiseException((RPC_STATUS)NTE_BAD_FLAGS);
    EnterCriticalSection(&g_lock);
    return leave_with_size(key_property(key, pszProperty, pbOutput, cbOutput, pcbResult));
}

long WINAPI NgcKsp_SetKeyProperty_s(handle_t h, NGC_KSP_KEY hKey, unsigned short *pszProperty, byte *pbInput,
                                    unsigned long cbInput, unsigned long dwFlags)
{
    check_key_context(h, hKey);
    if (cbInput > 0x100000)
        RpcRaiseException((RPC_STATUS)NTE_INVALID_PARAMETER);
    if (dwFlags & ~NCRYPT_SILENT_FLAG_)
        RpcRaiseException((RPC_STATUS)NTE_BAD_FLAGS);
    RpcRaiseException((RPC_STATUS)NTE_NOT_SUPPORTED);
}

static LONG finalize_key(KEY *k, BOOL silent)
{
    if (!k->Created || k->Finalized || !k->Key)
        return NTE_BAD_KEY_STATE;
    LONG status = NCryptFinalizeKey(k->Key, silent || k->Silent ? NCRYPT_SILENT_FLAG_ : 0);
    if (status >= 0)
        k->Finalized = TRUE;
    return status;
}

static void invalidate_previous_keys(const KEY *current)
{
    for (KEY *key = named_keys; key; key = key->NextNamed) {
        if (key != current && key->NamedKey && EqualSid((PSID)current->Caller.sid, key->Caller.sid) &&
            !memcmp(key->Record.Digest, current->Record.Digest, sizeof(key->Record.Digest))) {
            BCryptDestroyKey(key->NamedKey);
            key->NamedKey = nullptr;
        }
    }
}

static LONG finalize_named_key(handle_t binding, KEY *key)
{
    if (!key->Created || key->Finalized)
        return NTE_BAD_KEY_STATE;
    LONG status = NgcStoreStatus();
    if (status)
        return status;
    if (!key->Overwrite) {
        status = NgcStoreExists(key->Caller.sid, &key->Record);
        if (status != NTE_NOT_FOUND)
            return status ? status : NTE_EXISTS;
    }
    if (named_generations == MAX_NAMED_GENERATIONS)
        return (LONG)(0x80070000 | ERROR_BUSY);

    /* The RPC connection dispatches one call at a time, and owns the key through this call. */
    named_generations++;
    LeaveCriticalSection(&g_lock);
    BCRYPT_KEY_HANDLE generated = nullptr;
    status = NgcCryptoStatus(BCryptGenerateKeyPair(BCRYPT_RSA_ALG_HANDLE, &generated, NGC_RSA_BITS, 0));
    if (!status)
        status = NgcCryptoStatus(BCryptFinalizeKeyPair(generated, 0));
    EnterCriticalSection(&g_lock);
    named_generations--;

    RPC_STATUS cancel = RpcServerTestCancel(binding);
    if (!status && cancel)
        status = (LONG)(0x80070000 | (cancel & 0xffff));
    if (!status)
        status = NgcStoreSave(binding, key->Caller.sid, &key->Record, generated, key->Overwrite);
    if (!status) {
        invalidate_previous_keys(key);
        key->NamedKey = generated;
        key->Finalized = TRUE;
    } else if (generated) {
        BCryptDestroyKey(generated);
    }
    return status;
}

long WINAPI NgcKsp_FinalizeKey_s(void *reserved, handle_t h, NGC_KSP_KEY hKey, unsigned long dwFlags)
{
    KEY *key = check_key_context(h, hKey);
    if (RpcServerTestCancel(h))
        RpcRaiseException(RPC_S_CALL_CANCELLED);
    if (dwFlags & ~NCRYPT_SILENT_FLAG_)
        RpcRaiseException((RPC_STATUS)NTE_BAD_FLAGS);
    EnterCriticalSection(&g_lock);
    return leave(key->Named ? finalize_named_key(h, key) : finalize_key(key, dwFlags & NCRYPT_SILENT_FLAG_));
}

long WINAPI NgcKsp_Decrypt_s(void *reserved, handle_t h, NGC_KSP_KEY hKey, byte *pbInput, unsigned long cbInput,
                             NGC_RPC_PADDING_INFO *pPaddingInfo, byte *pbOutput, unsigned long cbOutput,
                             unsigned long *pcbResult, unsigned long dwFlags)
{
    KEY *key = check_key_context(h, hKey);
    (void)key;
    *pcbResult = 0;
    EnterCriticalSection(&g_lock);
    LONG status = NTE_NOT_SUPPORTED;
    if (pPaddingInfo || !pbInput || !cbInput || !sized(pbOutput, cbOutput))
        status = NTE_INVALID_PARAMETER;
    else if ((dwFlags & ~NCRYPT_SILENT_FLAG_) != 2)
        status = NTE_BAD_FLAGS;
    else if (!pbOutput) {
        *pcbResult = cbInput;
        status = 0;
    }
    return leave(status);
}

long WINAPI NgcKsp_DeleteKey_s(handle_t h, NGC_KSP_KEY *phKey, unsigned long dwFlags)
{
    KEY *key = check_key_context(h, *phKey);
    if (dwFlags & ~NCRYPT_SILENT_FLAG_)
        RpcRaiseException((RPC_STATUS)NTE_BAD_FLAGS);
    if (!key->Named)
        RpcRaiseException((RPC_STATUS)NTE_INVALID_HANDLE);
    if (RpcServerTestCancel(h))
        RpcRaiseException(RPC_S_CALL_CANCELLED);
    EnterCriticalSection(&g_lock);
    if (key->Finalized) {
        if (!key->NamedKey)
            return leave(NTE_NOT_FOUND);
        LONG status = NgcStoreDelete(h, key->Caller.sid, &key->Record);
        if (status)
            return leave(status);
        invalidate_previous_keys(key);
    }
    free_key(key);
    *phKey = nullptr;
    return leave(0);
}

/* ConvertPrivateBlobToRsaFullKey: the software provider reads the blob, whatever its kind, and gives the full one. */
static LONG full_private_blob(const WCHAR *type, NGC_RPC_BUFFER_DESC *parameters, BYTE *data, DWORD size, DWORD flags,
                              BYTE **blob, DWORD *blob_size)
{
    NCRYPT_PROV_HANDLE provider = 0;
    NCRYPT_KEY_HANDLE key = 0;
    DWORD policy = 3, needed = 0;
    BYTE *full = nullptr;
    LONG status = NCryptOpenStorageProvider(&provider, SOFTWARE_PROVIDER, 0);
    if (status < 0)
        return status;
    status = NCryptImportKey(provider, 0, type, parameters, &key, data, size, flags | NCRYPT_DO_NOT_FINALIZE_FLAG_);
    if (status < 0)
        key = 0;
    if (status >= 0)
        status = NCryptSetProperty(key, L"Export Policy", (BYTE *)&policy, sizeof(policy), 0);
    if (status >= 0)
        status = NCryptFinalizeKey(key, 0);
    if (status >= 0)
        status = NCryptExportKey(key, 0, L"RSAFULLPRIVATEBLOB", nullptr, nullptr, 0, &needed, 0);
    if (status >= 0 && !(full = LocalAlloc(LMEM_FIXED, needed)))
        status = NTE_NO_MEMORY;
    if (status >= 0)
        status = NCryptExportKey(key, 0, L"RSAFULLPRIVATEBLOB", nullptr, full, needed, &needed, 0);
    if (status >= 0 && (needed < sizeof(RSA_BLOB) || ((RSA_BLOB *)full)->Magic != RSA_FULL_PRIVATE_MAGIC))
        status = NTE_INVALID_PARAMETER;
    if (key)
        NCryptFreeObject(key);
    NCryptFreeObject(provider);
    if (status < 0) {
        if (full)
            LocalFree(full);
        return status;
    }
    *blob = full;
    *blob_size = needed;
    return 0;
}

static BOOL private_type(const WCHAR *type)
{
    static const WCHAR *const types[] = {L"PRIVATEBLOB",     L"RSAPRIVATEBLOB", L"RSAFULLPRIVATEBLOB",
                                         L"CAPIPRIVATEBLOB", L"PKCS7_ENVELOPE", L"PKCS8_PRIVATEKEY"};
    for (size_t i = 0; i < RTL_NUMBER_OF(types); i++)
        if (!_wcsicmp(type, types[i]))
            return TRUE;
    return FALSE;
}

/* the checks the local named store does before a key with this name can be created. */
static LONG validate_new_named(PROVIDER *p, const WCHAR *name)
{
    NGC_KEY_RECORD record = {};
    PSID owner = p->Caller.sid;
    LONG status = NgcIdentifyKeyName(owner, name, &record);
    if (status)
        return status;
    status = NgcStoreExists(owner, &record);
    if (status != NTE_NOT_FOUND)
        return status ? status : NTE_EXISTS;
    unsigned count = 0;
    for (KEY *key = named_keys; key; key = key->NextNamed)
        if (EqualSid(owner, key->Caller.sid) && ++count == MAX_USER_KEY_CONTEXTS)
            return NTE_NO_MEMORY;
    return 0;
}

/*
 * the import of the service: a private rsa key or a public rsa key of 2048 bits, or a public elliptic key, each
 * without a name. the name of a key comes as a buffer of the parameter list, once, and the other buffers go on to the
 * software provider.
 */
static LONG import_key(PROVIDER *p, const WCHAR *type, NGC_RPC_BUFFER_DESC *parameters, BYTE *data, DWORD size,
                       DWORD flags, KEY **key)
{
    const WCHAR *name = nullptr;
    NGC_RPC_BUFFER_DESC rest = {0};
    BYTE *blob = nullptr;
    KEY *k = nullptr;
    BOOL silent = flags & NCRYPT_SILENT_FLAG_;
    LONG status = 0;
    if (parameters && parameters->cBuffers) {
        if (!parameters->pBuffers)
            return NTE_INVALID_PARAMETER;
        rest.ulVersion = parameters->ulVersion;
        rest.pBuffers = LocalAlloc(LMEM_FIXED, parameters->cBuffers * sizeof(NGC_RPC_BUFFER));
        if (!rest.pBuffers)
            return NTE_NO_MEMORY;
        for (ULONG i = 0; i < parameters->cBuffers && status >= 0; i++) {
            NGC_RPC_BUFFER *b = &parameters->pBuffers[i];
            if (b->BufferType != NCRYPTBUFFER_PKCS_KEY_NAME_)
                rest.pBuffers[rest.cBuffers++] = *b;
            else if (name || !b->pvBuffer || !b->cbBuffer)
                status = NTE_INVALID_PARAMETER;
            else
                name = (const WCHAR *)b->pvBuffer;
        }
        if (status < 0)
            goto done;
    }
    if (private_type(type)) {
        DWORD blob_size = size;
        if (size >= 4 && *(ULONG *)data == RSA_FULL_PRIVATE_MAGIC)
            blob = data;
        else if ((status = full_private_blob(type, rest.cBuffers ? &rest : nullptr, data, size, flags, &blob,
                                             &blob_size)) < 0)
            goto done;
        if (blob_size < sizeof(RSA_BLOB) || ((RSA_BLOB *)blob)->cbModulus * 8 != KEY_BITS)
            status = NTE_NOT_SUPPORTED;
        else if (name)
            status = validate_new_named(p, name);
        else if ((status = NgcStatusFromHresult(new_key(p, silent, &k))) >= 0) {
            DWORD usage = 2;
            status = NCryptImportKey(k->Software, 0, L"RSAFULLPRIVATEBLOB", nullptr, &k->Key, blob, blob_size,
                                     NCRYPT_DO_NOT_FINALIZE_FLAG_ | (k->Silent ? NCRYPT_SILENT_FLAG_ : 0));
            if (status < 0)
                k->Key = 0;
            else
                status = NCryptSetProperty(k->Key, L"Key Usage", (BYTE *)&usage, sizeof(usage), 0);
            k->Usage = usage;
            k->Created = TRUE;
            if (status >= 0 && !(flags & NCRYPT_DO_NOT_FINALIZE_FLAG_))
                status = finalize_key(k, silent);
        }
        if (blob == data)
            blob = nullptr;
    } else if (!_wcsicmp(type, L"RSAPUBLICBLOB")) {
        RSA_BLOB *rsa = (RSA_BLOB *)data;
        if (name)
            status = NTE_BAD_TYPE;
        else if (flags & NCRYPT_DO_NOT_FINALIZE_FLAG_)
            status = NTE_BAD_FLAGS;
        else if (size < sizeof(*rsa))
            status = (LONG)0x8007007A;
        else if (rsa->Magic != RSA_PUBLIC_MAGIC)
            status = NGC_E_INVALIDARG;
        else if ((ULONGLONG)rsa->cbPublicExp + rsa->cbModulus + sizeof(*rsa) > size)
            status = (LONG)0x8007007A;
        else if (rsa->cbModulus * 8 != KEY_BITS)
            status = NTE_NOT_SUPPORTED;
        else if ((status = NgcStatusFromHresult(new_key(p, silent, &k))) >= 0) {
            /* the key is rebuilt from the exponent and the modulus alone. */
            DWORD blob_size = sizeof(*rsa) + rsa->cbPublicExp + rsa->cbModulus;
            if (!(blob = LocalAlloc(LMEM_FIXED, blob_size)))
                status = NTE_NO_MEMORY;
            else {
                RSA_BLOB head = {RSA_PUBLIC_MAGIC, KEY_BITS, rsa->cbPublicExp, rsa->cbModulus, 0, 0};
                memcpy(blob, &head, sizeof(head));
                memcpy(blob + sizeof(head), rsa + 1, blob_size - sizeof(head));
                status = NCryptImportKey(k->Software, 0, L"RSAPUBLICBLOB", nullptr, &k->Key, blob, blob_size,
                                         k->Silent ? NCRYPT_SILENT_FLAG_ : 0);
                if (status < 0)
                    k->Key = 0;
            }
            k->Usage = 2;
            k->Created = k->Finalized = TRUE;
        }
    } else if (!_wcsicmp(type, L"ECCPUBLICBLOB")) {
        if (flags & NCRYPT_DO_NOT_FINALIZE_FLAG_)
            status = NTE_BAD_FLAGS;
        else if (name)
            status = NTE_NOT_SUPPORTED;
        else if ((status = NgcStatusFromHresult(new_key(p, silent, &k))) >= 0) {
            status = NCryptImportKey(k->Software, 0, type, nullptr, &k->Key, data, size, flags);
            if (status < 0)
                k->Key = 0;
            k->Created = k->Finalized = TRUE;
        }
    } else {
        status = NTE_BAD_TYPE;
    }
    if (status >= 0 && k) {
        keep_key(p, k);
        *key = k;
        k = nullptr;
    }
done:
    if (k)
        free_key(k);
    if (blob)
        LocalFree(blob);
    if (rest.pBuffers)
        LocalFree(rest.pBuffers);
    return status;
}

long WINAPI NgcKsp_ImportKey_s(handle_t h, NGC_KSP_PROVIDER hProvider, unsigned short *pszBlobType,
                               NGC_RPC_BUFFER_DESC *pParameterList, NGC_KSP_KEY *phKey, byte *pbData,
                               unsigned long cbData, unsigned long dwFlags)
{
    check_context(hProvider, 1);
    *phKey = nullptr;
    if (!pbData || !cbData)
        RpcRaiseException((RPC_STATUS)NTE_INVALID_PARAMETER);
    if (dwFlags & ~(0x20 | NCRYPT_SILENT_FLAG_ | 0x80 | NCRYPT_DO_NOT_FINALIZE_FLAG_))
        RpcRaiseException((RPC_STATUS)NTE_BAD_FLAGS);
    if (pParameterList && pParameterList->pBuffers) {
        for (ULONG i = 0; i < pParameterList->cBuffers; i++)
            if (pParameterList->pBuffers[i].BufferType == NCRYPTBUFFER_PKCS_KEY_NAME_ && NgcCheckNamedCaller(h))
                RpcRaiseException((RPC_STATUS)NTE_PERM);
    }
    EnterCriticalSection(&g_lock);
    return leave(import_key(hProvider, pszBlobType, pParameterList, pbData, cbData, dwFlags, (KEY **)phKey));
}

static DWORD hash_length(const WCHAR *algorithm)
{
    static const struct {
        const WCHAR *Name;
        DWORD Length;
    } hashes[] = {{L"SHA256", 32}, {L"SHA384", 48}, {L"SHA512", 64}};
    for (size_t i = 0; i < RTL_NUMBER_OF(hashes); i++)
        if (!_wcsicmp(algorithm, hashes[i].Name))
            return hashes[i].Length;
    return 0;
}

static LONG sign_hash(KEY *key, const WCHAR *algorithm, BYTE *hash, DWORD hash_size, BYTE *signature, DWORD capacity,
                      DWORD *needed)
{
    BCRYPT_PKCS1_PADDING_INFO padding = {.pszAlgId = algorithm};
    if (key->Named)
        return NgcCryptoStatus(BCryptSignHash(key->NamedKey, &padding, hash, hash_size, signature, capacity,
                                              needed, BCRYPT_PAD_PKCS1));
    return NCryptSignHash(key->Key, &padding, hash, hash_size, signature, capacity, needed, BCRYPT_PAD_PKCS1);
}

long WINAPI NgcKsp_SignHash_s(void *reserved, handle_t h, NGC_KSP_KEY hKey, NGC_RPC_PADDING_INFO *pPaddingInfo,
                              byte *pbHashValue, unsigned long cbHashValue, byte *pbSignature, unsigned long cbSignature,
                              unsigned long *pcbResult, unsigned long dwFlags)
{
    KEY *key = check_key_context(h, hKey);
    *pcbResult = 0;
    if (RpcServerTestCancel(h))
        RpcRaiseException(RPC_S_CALL_CANCELLED);
    EnterCriticalSection(&g_lock);
    BYTE signature[NGC_RSA_BITS / 8];
    DWORD needed = 0;
    LONG status = key->Named ? NgcStoreStatus() : 0;
    if (status)
        return leave(status);
    const WCHAR *algorithm = pPaddingInfo ? pPaddingInfo->pszAlgId : nullptr;
    if (!key->Finalized || (!key->Key && !key->NamedKey))
        status = NTE_BAD_KEY_STATE;
    else if ((dwFlags & ~NCRYPT_SILENT_FLAG_) != BCRYPT_PAD_PKCS1)
        status = NTE_BAD_FLAGS;
    else if (!algorithm || !pbHashValue || !cbHashValue || hash_length(algorithm) != cbHashValue ||
             !sized(pbSignature, cbSignature))
        status = NTE_INVALID_PARAMETER;
    else if (!(key->Usage & 2))
        status = NTE_PERM;
    else if (pPaddingInfo->cbSalt || pPaddingInfo->pbClientData || pPaddingInfo->cbClientData ||
             pPaddingInfo->Fido.cFactors || pPaddingInfo->Fido.pFactors)
        status = NTE_NOT_SUPPORTED;
    else {
        status = sign_hash(key, algorithm, pbHashValue, cbHashValue, nullptr, 0, &needed);
        if (!status && needed != sizeof(signature))
            status = NTE_BAD_KEY_STATE;
        if (!status && pbSignature) {
            if (cbSignature < needed)
                status = NTE_BUFFER_TOO_SMALL;
            else {
                status = sign_hash(key, algorithm, pbHashValue, cbHashValue, signature, sizeof(signature), &needed);
                if (!status && needed != sizeof(signature))
                    status = NTE_FAIL;
            }
        }
    }
    RPC_STATUS cancel = RpcServerTestCancel(h);
    if (cancel) {
        SecureZeroMemory(signature, sizeof(signature));
        LeaveCriticalSection(&g_lock);
        RpcRaiseException(cancel);
    }
    if (!status && pbSignature)
        memcpy(pbSignature, signature, needed);
    SecureZeroMemory(signature, sizeof(signature));
    if (!status || status == NTE_BUFFER_TOO_SMALL)
        *pcbResult = needed;
    return leave_with_size(status);
}

static LONG public_blob(KEY *k, const WCHAR *type, BYTE **blob, DWORD *size)
{
    if (!k->Key) {
        if (!k->NamedKey)
            return NTE_BAD_KEY_STATE;
        DWORD needed = 0;
        LONG status = NgcCryptoStatus(BCryptExportKey(k->NamedKey, nullptr, type, nullptr, 0, &needed, 0));
        if (status < 0)
            return status;
        if (!(*blob = LocalAlloc(LMEM_FIXED, needed ? needed : 1)))
            return NTE_NO_MEMORY;
        status = NgcCryptoStatus(BCryptExportKey(k->NamedKey, nullptr, type, *blob, needed, &needed, 0));
        if (status < 0) {
            LocalFree(*blob);
            *blob = nullptr;
        } else
            *size = needed;
        return status;
    }
    LONG status = NCryptExportKey(k->Key, 0, type, nullptr, nullptr, 0, size, 0);
    if (status < 0)
        return status;
    if (!(*blob = LocalAlloc(LMEM_FIXED, *size ? *size : 1)))
        return NTE_NO_MEMORY;
    status = NCryptExportKey(k->Key, 0, type, nullptr, *blob, *size, size, 0);
    if (status < 0) {
        LocalFree(*blob);
        *blob = nullptr;
    }
    return status;
}

long WINAPI NgcKsp_ExportKey_s(void *reserved, handle_t h, NGC_KSP_KEY hKey, unsigned short *pszBlobType,
                               byte *pbOutput, unsigned long cbOutput, unsigned long *pcbResult, unsigned long dwFlags)
{
    KEY *key = check_key_context(h, hKey);
    if (RpcServerTestCancel(h))
        RpcRaiseException(RPC_S_CALL_CANCELLED);
    EnterCriticalSection(&g_lock);
    BYTE *blob = nullptr;
    DWORD size = 0;
    LONG status = NTE_NOT_SUPPORTED;
    *pcbResult = 0;
    if (!sized(pbOutput, cbOutput))
        status = NTE_INVALID_PARAMETER;
    else if (dwFlags & ~NCRYPT_SILENT_FLAG_)
        status = NTE_BAD_FLAGS;
    else if (!_wcsicmp(pszBlobType, BCRYPT_RSAPUBLIC_BLOB)) {
        if (key->Named) {
            status = key->NamedKey ? NgcCryptoStatus(BCryptExportKey(key->NamedKey, nullptr, BCRYPT_RSAPUBLIC_BLOB,
                                                                     pbOutput, cbOutput, &size, 0))
                                   : NTE_BAD_KEY_STATE;
            if (!status || status == NTE_BUFFER_TOO_SMALL)
                *pcbResult = size;
        } else if (!(status = public_blob(key, pszBlobType, &blob, &size))) {
            status = export_data(blob, size, pbOutput, cbOutput, pcbResult);
            LocalFree(blob);
        }
    }
    return leave_with_size(status);
}

long WINAPI NgcKsp_SecretAgreement_s(void *reserved, handle_t h, NGC_KSP_KEY hPrivKey, NGC_KSP_KEY hPubKey,
                                     NGC_KSP_SECRET *phSecret, unsigned long dwFlags)
{
    check_key_context(h, hPrivKey);
    check_key_context(h, hPubKey);
    *phSecret = nullptr;
    EnterCriticalSection(&g_lock);
    return leave(dwFlags & ~NCRYPT_SILENT_FLAG_ ? NTE_BAD_FLAGS : NTE_NOT_SUPPORTED);
}

/* no key agrees on a secret, so no secret handle exists and these two are never reached with one. */
long WINAPI NgcKsp_DeriveKey_s(void *reserved, handle_t h, NGC_KSP_SECRET hSecret, unsigned short *pwszKDF,
                               NGC_RPC_BUFFER_DESC *pParameterList, byte *pbDerivedKey, unsigned long cbDerivedKey,
                               unsigned long *pcbResult, unsigned long dwFlags)
{
    EnterCriticalSection(&g_lock);
    return leave(hSecret ? NTE_INVALID_HANDLE : NTE_INVALID_PARAMETER);
}

long WINAPI NgcKsp_FreeSecret_s(void *reserved, handle_t h, NGC_KSP_SECRET *phSecret)
{
    EnterCriticalSection(&g_lock);
    LONG status = *phSecret ? 0 : NTE_INVALID_PARAMETER;
    if (*phSecret)
        LocalFree(*phSecret);
    *phSecret = nullptr;
    return leave(status);
}

/* NgcKspProvider::CreateClaim wants the subject and the authority to be keys of one user and one container: a key
 * without a name has neither. */
long WINAPI NgcKsp_CreateClaim_s(void *reserved, handle_t h, NGC_KSP_PROVIDER hProvider, NGC_KSP_KEY hSubjectKey,
                                 NGC_KSP_KEY hAuthorityKey, NGC_RPC_BUFFER_DESC *pParameterList, byte *pbClaimBlob,
                                 unsigned long cbClaimBlob, unsigned long *pcbResult, unsigned long dwFlags)
{
    check_context(hProvider, 1);
    check_key_context(h, hSubjectKey);
    check_key_context(h, hAuthorityKey);
    EnterCriticalSection(&g_lock);
    return leave(NTE_INVALID_PARAMETER);
}

/*
 * as the service: the public halves of both keys go to the platform provider, which checks the claim. without a tpm
 * that provider does not open.
 */
static LONG verify_claim(KEY *subject, KEY *authority, NGC_RPC_BUFFER_DESC *parameters, BYTE *claim, DWORD size,
                         NGC_RPC_BUFFER_DESC *output, DWORD flags)
{
    BYTE *authority_blob = nullptr, *subject_blob = nullptr;
    DWORD authority_size = 0, subject_size = 0;
    NCRYPT_PROV_HANDLE provider = 0;
    NCRYPT_KEY_HANDLE authority_key = 0, subject_key = 0;
    NGC_RPC_BUFFER_DESC result = {0};
    LONG status = public_blob(authority, L"RSAPUBLICBLOB", &authority_blob, &authority_size);
    if (status >= 0)
        status = public_blob(subject, L"RSAPUBLICBLOB", &subject_blob, &subject_size);
    flags |= 0x1000;
    if (status >= 0 && (status = NCryptOpenStorageProvider(&provider, PLATFORM_PROVIDER, flags)) < 0)
        provider = 0;
    if (status >= 0 && (status = NCryptImportKey(provider, 0, L"RSAPUBLICBLOB", nullptr, &authority_key, authority_blob,
                                                 authority_size, flags)) < 0)
        authority_key = 0;
    if (status >= 0 && (status = NCryptImportKey(provider, 0, L"RSAPUBLICBLOB", nullptr, &subject_key, subject_blob,
                                                 subject_size, flags)) < 0)
        subject_key = 0;
    if (status >= 0)
        status = NCryptVerifyClaim(subject_key, authority_key, NCRYPT_CLAIM_AUTHORITY_AND_SUBJECT_, parameters, claim,
                                   size, &result, flags);
    if (status >= 0) {
        /* the answer of the provider is copied into memory the stub frees. */
        output->ulVersion = result.ulVersion;
        output->pBuffers = result.cBuffers ? MIDL_user_allocate(result.cBuffers * sizeof(NGC_RPC_BUFFER)) : nullptr;
        for (ULONG i = 0; output->pBuffers && i < result.cBuffers; i++) {
            NGC_RPC_BUFFER *from = &result.pBuffers[i], *to = &output->pBuffers[i];
            to->BufferType = from->BufferType;
            to->pvBuffer = from->cbBuffer ? MIDL_user_allocate(from->cbBuffer) : nullptr;
            to->cbBuffer = to->pvBuffer ? from->cbBuffer : 0;
            if (to->pvBuffer)
                memcpy(to->pvBuffer, from->pvBuffer, from->cbBuffer);
            output->cBuffers = i + 1;
        }
        if (result.pBuffers)
            NCryptFreeBuffer(result.pBuffers);
    }
    if (subject_key)
        NCryptFreeObject(subject_key);
    if (authority_key)
        NCryptFreeObject(authority_key);
    if (provider)
        NCryptFreeObject(provider);
    if (subject_blob)
        LocalFree(subject_blob);
    if (authority_blob)
        LocalFree(authority_blob);
    return status;
}

long WINAPI NgcKsp_VerifyClaim_s(handle_t h, NGC_KSP_KEY hSubjectKey, NGC_KSP_KEY hAuthorityKey,
                                 NGC_RPC_BUFFER_DESC *pParameterList, byte *pbClaimBlob, unsigned long cbClaimBlob,
                                 NGC_RPC_BUFFER_DESC *pOutput, unsigned long dwFlags)
{
    memset(pOutput, 0, sizeof(*pOutput));
    KEY *subject = check_key_context(h, hSubjectKey);
    KEY *authority = check_key_context(h, hAuthorityKey);
    if (!pbClaimBlob || !cbClaimBlob)
        RpcRaiseException((RPC_STATUS)NTE_INVALID_PARAMETER);
    if (dwFlags & ~(NCRYPT_SILENT_FLAG_ | 0x1000))
        RpcRaiseException((RPC_STATUS)NTE_BAD_FLAGS);
    EnterCriticalSection(&g_lock);
    return leave(verify_claim(subject, authority, pParameterList, pbClaimBlob, cbClaimBlob, pOutput, dwFlags));
}

long WINAPI NgcKsp_AuthenticatedReqResp_s(void *reserved, handle_t h, NGC_KSP_KEY hKey, byte *pbInput,
                                          unsigned long cbInput, byte *pbOutput, unsigned long cbOutput,
                                          unsigned long *pcbResult, unsigned long dwFlags)
{
    check_key_context(h, hKey);
    EnterCriticalSection(&g_lock);
    return leave(!pbInput || !cbInput || !sized(pbOutput, cbOutput) ? NTE_INVALID_PARAMETER : NTE_NOT_SUPPORTED);
}

void WINAPI NGC_KSP_PROVIDER_rundown(void *context)
{
    EnterCriticalSection(&g_lock);
    release_provider(context);
    LeaveCriticalSection(&g_lock);
}

void WINAPI NGC_KSP_ENUM_STATE_rundown(void *context)
{
    LocalFree(context);
}

void WINAPI NGC_KSP_KEY_rundown(void *context)
{
    EnterCriticalSection(&g_lock);
    KEY *key = resolve_key_context(context);
    if (key)
        free_key(key);
    LeaveCriticalSection(&g_lock);
}

void WINAPI NGC_KSP_SECRET_rundown(void *context)
{
    LocalFree(context);
}
