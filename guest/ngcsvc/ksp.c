#include "ngcsvc_private.h"
#include "../lib/localrpc/caller.h"
#include "ngcsvc/ngcsvc.h"

#define NCRYPT_SILENT_FLAG_ 0x40
#define NCRYPT_AUTHORITY_KEY_FLAG_ 0x100
#define NCRYPT_PREFER_VBS_FLAG_ 0x20000
#define NCRYPT_REQUIRE_VBS_FLAG_ 0x40000
#define SOFTWARE_PROVIDER L"Microsoft Software Key Storage Provider"
#define PROVIDER_NAME L"Microsoft Passport Key Storage Provider"
#define MAX_USER_KEY_CONTEXTS 32
#define MAX_NAMED_GENERATIONS 2

NCRYPTAPI SECURITY_STATUS WINAPI NCryptSignHash(NCRYPT_KEY_HANDLE key, void *padding, BYTE *digest, DWORD digest_size,
                                                BYTE *signature, DWORD capacity, DWORD *size, DWORD flags);
NCRYPTAPI SECURITY_STATUS WINAPI NCryptExportKey(NCRYPT_KEY_HANDLE key, NCRYPT_KEY_HANDLE export_key, LPCWSTR type,
                                                 void *parameters, PBYTE output, DWORD size, DWORD *result, DWORD flags);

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
    if (!k->Key)
        return NTE_BAD_KEY_STATE;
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
