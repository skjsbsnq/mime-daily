#include <mime/ddk.h>
#include <mime/abi.h>
#include "rtl.h"
#include <crypto/crypto.h>

#define STATUS_INVALID_SIGNATURE_ ((NTSTATUS)0xC000A000L)
#define STATUS_NOT_FOUND_ ((NTSTATUS)0xC0000225L)
#define STATUS_INVALID_BUFFER_SIZE_ ((NTSTATUS)0xC0000206L)

#define BCRYPT_ALG_HANDLE_HMAC_FLAG 0x8
#define BCRYPT_HASH_REUSABLE_FLAG 0x20
#define BCRYPT_PROV_DISPATCH 0x1
#define BCRYPT_PAD_PKCS1 0x2
#define BCRYPT_PAD_PSS 0x8
#define BCRYPT_USE_SYSTEM_PREFERRED_RNG 0x2
#define BCRYPT_RSAPUBLIC_MAGIC 0x31415352
#define BCRYPT_RSAPRIVATE_MAGIC 0x32415352
#define BCRYPT_RSAFULLPRIVATE_MAGIC 0x33415352

typedef enum { ALG_HASH, ALG_RSA, ALG_ECDSA, ALG_RNG } ALG_KIND;

typedef struct ALG_INFO {
    const WCHAR *Name;
    ALG_KIND Kind;
    const MimeHashAlg *Hash;
    const MimeEcCurve *const *Curve;
    /* the object lengths windows gives, of a hash and of its hmac. */
    ULONG ObjectLength, HmacObjectLength;
} ALG_INFO;

static const MimeEcCurve *const g_p256 = &mime_p256, *const g_p384 = &mime_p384, *const g_p521 = &mime_p521;

static const ALG_INFO g_algorithms[] = {
    {L"MD5", ALG_HASH, &mime_md5, nullptr, 240, 304},
    {L"SHA1", ALG_HASH, &mime_sha1, nullptr, 256, 352},
    {L"SHA256", ALG_HASH, &mime_sha256, nullptr, 256, 352},
    {L"SHA384", ALG_HASH, &mime_sha384, nullptr, 352, 512},
    {L"SHA512", ALG_HASH, &mime_sha512, nullptr, 352, 512},
    {L"RSA", ALG_RSA},
    {L"RSA_SIGN", ALG_RSA},
    {L"ECDSA_P256", ALG_ECDSA, nullptr, &g_p256},
    {L"ECDSA_P384", ALG_ECDSA, nullptr, &g_p384},
    {L"ECDSA_P521", ALG_ECDSA, nullptr, &g_p521},
    {L"ECDSA", ALG_ECDSA},
    {L"RNG", ALG_RNG},
};

#define ALG_MAGIC 0x484C4741  /* "AGLH" */
#define HASH_MAGIC 0x48534148 /* "HASH" */
#define KEY_MAGIC 0x5059454B  /* "KEYP" */

typedef struct ALG {
    ULONG Magic;
    const ALG_INFO *Info;
    BOOLEAN Hmac, Reusable, Dispatch;
} ALG;

typedef struct HASH {
    ULONG Magic;
    ALG Alg;
    BOOLEAN Reusable, Finished;
    MimeHashCtx Ctx;
    MimeHmac *Hmac;
} HASH;

typedef struct KEY {
    ULONG Magic;
    ALG Alg;
    MimeRsa *Rsa;
    MimeEcKey Ec;
} KEY;

void *mime_crypto_alloc(size_t size)
{
    void *p = ExAllocatePool2(POOL_FLAG_NON_PAGED, size ? size : 1, 'gnCM');
    if (p)
        memset(p, 0, size ? size : 1);
    return p;
}

void mime_crypto_free(void *p)
{
    if (p)
        ExFreePool(p);
}

bool mime_crypto_random(void *out, size_t size)
{
    PUCHAR cursor = out;
    if ((!cursor && size) || KeGetCurrentIrql() > DISPATCH_LEVEL)
        return false;
    while (size) {
        /* Kernel callers at elevated IRQL provide resident memory. */
        size_t chunk = 4096 - ((ULONG_PTR)cursor & 4095);
        if (chunk > size)
            chunk = size;
        LARGE_INTEGER pa = MmGetPhysicalAddress(cursor);
        if (!pa.QuadPart || HalMimeHypercall(MIME_HC_RANDOM_BYTES, pa.QuadPart, chunk, 0, 0, 0, 0, nullptr))
            return false;
        cursor += chunk;
        size -= chunk;
    }
    return true;
}

/*
 * the pseudo handles of windows 10, which name an algorithm without opening it: the hashes from 0x21 by 0x10, their
 * hmacs from 0x91, the generator 0x81.
 */
static const ALG *pseudo_handle(ULONG_PTR value)
{
    static const ALG table[] = {
        [2] = {ALG_MAGIC, &g_algorithms[0]}, [3] = {ALG_MAGIC, &g_algorithms[1]},
        [4] = {ALG_MAGIC, &g_algorithms[2]}, [5] = {ALG_MAGIC, &g_algorithms[3]},
        [6] = {ALG_MAGIC, &g_algorithms[4]}, [8] = {ALG_MAGIC, &g_algorithms[11]},
        [9] = {ALG_MAGIC, &g_algorithms[0], TRUE}, [10] = {ALG_MAGIC, &g_algorithms[1], TRUE},
        [11] = {ALG_MAGIC, &g_algorithms[2], TRUE}, [12] = {ALG_MAGIC, &g_algorithms[3], TRUE},
        [13] = {ALG_MAGIC, &g_algorithms[4], TRUE},
    };
    ULONG_PTR index = value >> 4;
    return (value & 15) == 1 && index < RTL_NUMBER_OF(table) && table[index].Info ? &table[index] : nullptr;
}

/* Kernel callers pass opaque cookies. A close racing an active call returns busy.
 * Only the short table operation runs under a spin lock; hashing runs at the caller's IRQL. */
typedef struct HANDLE_SLOT {
    struct HANDLE_SLOT *Next;
    ULONG_PTR Id;
    ULONG Kind;
    ULONG Users;
    BOOLEAN Dispatch;
} HANDLE_SLOT;

static KSPIN_LOCK g_handle_lock;
static HANDLE_SLOT *g_handles[64];
static ULONG_PTR g_last_handle = 0x1000;

static void *allocate_object(ULONG kind, SIZE_T size, BOOLEAN dispatch)
{
    HANDLE_SLOT *slot = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*slot) + size, 'gnCM');
    if (!slot)
        return nullptr;
    slot->Kind = kind;
    slot->Dispatch = dispatch;
    return slot + 1;
}

static void free_object(void *object)
{
    HANDLE_SLOT *slot = (HANDLE_SLOT *)object - 1;
    if (slot->Kind == HASH_MAGIC) {
        HASH *h = object;
        if (h->Hmac) {
            mime_wipe(h->Hmac, sizeof(*h->Hmac));
            ExFreePool(h->Hmac);
        }
        mime_wipe(h, sizeof(*h));
    } else if (slot->Kind == KEY_MAGIC) {
        KEY *k = object;
        if (k->Rsa)
            mime_rsa_free(k->Rsa);
        mime_wipe(k, sizeof(*k));
    }
    ExFreePool(slot);
}

static NTSTATUS publish_object(void **out, void *object)
{
    HANDLE_SLOT *slot = (HANDLE_SLOT *)object - 1;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_handle_lock);
    if (g_last_handle == ~(ULONG_PTR)0) {
        KeReleaseSpinLock(&g_handle_lock, irql);
        free_object(object);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    ULONG_PTR id = ++g_last_handle;
    slot->Id = id;
    HANDLE_SLOT **bucket = &g_handles[slot->Id % RTL_NUMBER_OF(g_handles)];
    slot->Next = *bucket;
    *bucket = slot;
    KeReleaseSpinLock(&g_handle_lock, irql);
    *out = (void *)id;
    return STATUS_SUCCESS;
}

static HANDLE_SLOT **find_slot(void *handle)
{
    ULONG_PTR id = (ULONG_PTR)handle;
    HANDLE_SLOT **link = &g_handles[id % RTL_NUMBER_OF(g_handles)];
    while (*link && (*link)->Id != id)
        link = &(*link)->Next;
    return link;
}

static NTSTATUS acquire_object(void *handle, ULONG kind, HANDLE_SLOT **held)
{
    if (KeGetCurrentIrql() > DISPATCH_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_handle_lock);
    HANDLE_SLOT *slot = *find_slot(handle);
    NTSTATUS status = STATUS_INVALID_HANDLE;
    if (slot && (!kind || slot->Kind == kind)) {
        if (irql > APC_LEVEL && !slot->Dispatch)
            status = STATUS_INVALID_DEVICE_STATE;
        else if (slot->Kind == HASH_MAGIC && __atomic_load_n(&slot->Users, __ATOMIC_ACQUIRE))
            status = STATUS_DEVICE_BUSY;
        else {
            __atomic_add_fetch(&slot->Users, 1, __ATOMIC_RELAXED);
            *held = slot;
            status = STATUS_SUCCESS;
        }
    }
    KeReleaseSpinLock(&g_handle_lock, irql);
    return status;
}

static void release_object(HANDLE_SLOT **slot)
{
    if (*slot)
        __atomic_sub_fetch(&(*slot)->Users, 1, __ATOMIC_RELEASE);
}

static NTSTATUS close_object(void *handle, ULONG kind)
{
    if (KeGetCurrentIrql() > DISPATCH_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_handle_lock);
    HANDLE_SLOT **link = find_slot(handle);
    HANDLE_SLOT *slot = *link;
    NTSTATUS status = STATUS_INVALID_HANDLE;
    if (slot && slot->Kind == kind) {
        if (irql > APC_LEVEL && !slot->Dispatch)
            status = STATUS_INVALID_DEVICE_STATE;
        else if (__atomic_load_n(&slot->Users, __ATOMIC_ACQUIRE))
            status = STATUS_DEVICE_BUSY;
        else {
            *link = slot->Next;
            status = STATUS_SUCCESS;
        }
    }
    KeReleaseSpinLock(&g_handle_lock, irql);
    if (NT_SUCCESS(status))
        free_object(slot + 1);
    return status;
}

static NTSTATUS get_algorithm(PVOID handle, HANDLE_SLOT **slot, const ALG **out)
{
    if (KeGetCurrentIrql() > DISPATCH_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    *out = pseudo_handle((ULONG_PTR)handle);
    if (*out)
        return KeGetCurrentIrql() <= APC_LEVEL ? STATUS_SUCCESS : STATUS_INVALID_DEVICE_STATE;
    NTSTATUS status = acquire_object(handle, ALG_MAGIC, slot);
    if (NT_SUCCESS(status))
        *out = (ALG *)(*slot + 1);
    return status;
}

NTSTATUS NTAPI BCryptOpenAlgorithmProvider(PVOID *handle, PCWSTR id, PCWSTR implementation, ULONG flags)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !handle || !id || (flags & ~(BCRYPT_ALG_HANDLE_HMAC_FLAG | BCRYPT_HASH_REUSABLE_FLAG | BCRYPT_PROV_DISPATCH)))
        return STATUS_INVALID_PARAMETER;
    if (implementation && _wcsicmp(implementation, L"Microsoft Primitive Provider"))
        return STATUS_NOT_FOUND_;
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_algorithms); i++) {
        const ALG_INFO *info = &g_algorithms[i];
        if (_wcsicmp(info->Name, id))
            continue;
        if (flags & BCRYPT_PROV_DISPATCH && (info->Kind == ALG_RSA || info->Kind == ALG_ECDSA))
            return STATUS_NOT_SUPPORTED;
        if ((flags & (BCRYPT_ALG_HANDLE_HMAC_FLAG | BCRYPT_HASH_REUSABLE_FLAG)) && info->Kind != ALG_HASH)
            return STATUS_NOT_FOUND_;
        ALG *a = allocate_object(ALG_MAGIC, sizeof(*a), (flags & BCRYPT_PROV_DISPATCH) != 0);
        if (!a)
            return STATUS_NO_MEMORY;
        a->Magic = ALG_MAGIC;
        a->Dispatch = (flags & BCRYPT_PROV_DISPATCH) != 0;
        a->Info = info;
        a->Hmac = (flags & BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0;
        a->Reusable = (flags & BCRYPT_HASH_REUSABLE_FLAG) != 0;
        return publish_object(handle, a);
    }
    return STATUS_NOT_FOUND_;
}

NTSTATUS NTAPI BCryptCloseAlgorithmProvider(PVOID handle, ULONG flags)
{
    if (flags || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    return close_object(handle, ALG_MAGIC);
}

static NTSTATUS put_ulong(ULONG value, PUCHAR out, ULONG size, PULONG result)
{
    *result = sizeof(ULONG);
    if (!out)
        return STATUS_SUCCESS;
    if (size < sizeof(ULONG))
        return STATUS_BUFFER_TOO_SMALL;
    memcpy(out, &value, sizeof(value));
    return STATUS_SUCCESS;
}

static NTSTATUS put_string(const WCHAR *text, PUCHAR out, ULONG size, PULONG result)
{
    ULONG bytes = (ULONG)(wcslen(text) + 1) * sizeof(WCHAR);
    *result = bytes;
    if (!out)
        return STATUS_SUCCESS;
    if (size < bytes)
        return STATUS_BUFFER_TOO_SMALL;
    memcpy(out, text, bytes);
    return STATUS_SUCCESS;
}

static ULONG key_bits(const KEY *k)
{
    return k->Rsa ? k->Rsa->bits : k->Ec.curve ? mime_ec_bits(k->Ec.curve) : 0;
}

NTSTATUS NTAPI BCryptGetProperty(PVOID object, PCWSTR property, PUCHAR out, ULONG size, PULONG result, ULONG flags)
{
    if (flags || !property || !result)
        return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() > DISPATCH_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    HANDLE_SLOT *held __attribute__((cleanup(release_object))) = nullptr;
    const ALG *a = pseudo_handle((ULONG_PTR)object);
    if (a && KeGetCurrentIrql() > APC_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!a) {
        NTSTATUS found = acquire_object(object, 0, &held);
        if (!NT_SUCCESS(found))
            return found;
        if (held->Kind == ALG_MAGIC)
            a = (ALG *)(held + 1);
    }
    HASH *h = held && held->Kind == HASH_MAGIC ? (HASH *)(held + 1) : nullptr;
    KEY *k = held && held->Kind == KEY_MAGIC ? (KEY *)(held + 1) : nullptr;
    if (h)
        a = &h->Alg;
    if (k) {
        if (!_wcsicmp(property, L"KeyLength") || !_wcsicmp(property, L"KeyStrength"))
            return put_ulong(key_bits(k), out, size, result);
        a = &k->Alg;
    }
    if (!a)
        return STATUS_INVALID_HANDLE;
    const ALG_INFO *info = a->Info;
    if (!_wcsicmp(property, L"AlgorithmName"))
        return put_string(info->Name, out, size, result);
    if (info->Kind == ALG_HASH) {
        if (!_wcsicmp(property, L"HashDigestLength"))
            return put_ulong(info->Hash->digest_size, out, size, result);
        if (!_wcsicmp(property, L"HashBlockLength"))
            return put_ulong(info->Hash->block_size, out, size, result);
        if (!_wcsicmp(property, L"ObjectLength"))
            return put_ulong(a->Hmac ? info->HmacObjectLength : info->ObjectLength, out, size, result);
    }
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS NTAPI BCryptSetProperty(PVOID object, PCWSTR property, PUCHAR in, ULONG size, ULONG flags)
{
    (void)in;
    (void)size;
    (void)flags;
    if (!property)
        return STATUS_INVALID_PARAMETER;
    if (pseudo_handle((ULONG_PTR)object))
        return KeGetCurrentIrql() > APC_LEVEL ? STATUS_INVALID_DEVICE_STATE : STATUS_NOT_SUPPORTED;
    HANDLE_SLOT *held __attribute__((cleanup(release_object))) = nullptr;
    NTSTATUS found = acquire_object(object, 0, &held);
    return NT_SUCCESS(found) ? STATUS_NOT_SUPPORTED : found;
}

/* the object a caller passes is not used: the state lives in pool of its own, as windows allows since 7. */
NTSTATUS NTAPI BCryptCreateHash(PVOID algorithm, PVOID *handle, PUCHAR object, ULONG object_size, PUCHAR secret,
                                ULONG secret_size, ULONG flags)
{
    HANDLE_SLOT *held __attribute__((cleanup(release_object))) = nullptr;
    const ALG *a;
    NTSTATUS found = get_algorithm(algorithm, &held, &a);
    if (!NT_SUCCESS(found))
        return found;
    if (!a || a->Info->Kind != ALG_HASH)
        return STATUS_INVALID_HANDLE;
    if (!handle || (flags & ~BCRYPT_HASH_REUSABLE_FLAG) || (secret_size && (!secret || !a->Hmac)))
        return STATUS_INVALID_PARAMETER;
    if ((!object && object_size) || (object && object_size < (a->Hmac ? a->Info->HmacObjectLength : a->Info->ObjectLength)))
        return object ? STATUS_BUFFER_TOO_SMALL : STATUS_INVALID_PARAMETER;
    HASH *h = allocate_object(HASH_MAGIC, sizeof(*h), a->Dispatch);
    if (!h)
        return STATUS_NO_MEMORY;
    h->Alg = *a;
    h->Reusable = a->Reusable || (flags & BCRYPT_HASH_REUSABLE_FLAG);
    if (a->Hmac) {
        h->Hmac = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*h->Hmac), 'mHgC');
        if (!h->Hmac) {
            free_object(h);
            return STATUS_NO_MEMORY;
        }
        mime_hmac_init(h->Hmac, a->Info->Hash, secret, secret_size);
    } else {
        a->Info->Hash->init(&h->Ctx);
    }
    h->Magic = HASH_MAGIC;
    return publish_object(handle, h);
}

NTSTATUS NTAPI BCryptHashData(PVOID handle, PUCHAR input, ULONG size, ULONG flags)
{
    (void)flags;
    HANDLE_SLOT *held __attribute__((cleanup(release_object))) = nullptr;
    NTSTATUS found = acquire_object(handle, HASH_MAGIC, &held);
    if (!NT_SUCCESS(found))
        return found;
    HASH *h = (HASH *)(held + 1);
    if (flags || h->Finished || (size && !input))
        return STATUS_INVALID_PARAMETER;
    if (h->Hmac)
        mime_hmac_update(h->Hmac, input, size);
    else
        h->Alg.Info->Hash->update(&h->Ctx, input, size);
    return STATUS_SUCCESS;
}

/* the digest must be asked at its exact size; a reusable hash starts over, another can only be destroyed. */
NTSTATUS NTAPI BCryptFinishHash(PVOID handle, PUCHAR output, ULONG size, ULONG flags)
{
    (void)flags;
    HANDLE_SLOT *held __attribute__((cleanup(release_object))) = nullptr;
    NTSTATUS found = acquire_object(handle, HASH_MAGIC, &held);
    if (!NT_SUCCESS(found))
        return found;
    HASH *h = (HASH *)(held + 1);
    const MimeHashAlg *alg = h->Alg.Info->Hash;
    if (flags || h->Finished || !output || size != alg->digest_size)
        return STATUS_INVALID_PARAMETER;
    if (h->Hmac) {
        mime_hmac_final(h->Hmac, output);
    } else {
        alg->final(&h->Ctx, output);
        if (h->Reusable)
            alg->init(&h->Ctx);
    }
    h->Finished = !h->Reusable;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI BCryptDuplicateHash(PVOID handle, PVOID *duplicate, PUCHAR object, ULONG object_size, ULONG flags)
{
    (void)flags;
    HANDLE_SLOT *held __attribute__((cleanup(release_object))) = nullptr;
    NTSTATUS found = acquire_object(handle, HASH_MAGIC, &held);
    if (!NT_SUCCESS(found))
        return found;
    HASH *h = (HASH *)(held + 1);
    if (flags || h->Finished || !duplicate)
        return STATUS_INVALID_PARAMETER;
    if ((!object && object_size) || (object && object_size < (h->Alg.Hmac ? h->Alg.Info->HmacObjectLength : h->Alg.Info->ObjectLength)))
        return object ? STATUS_BUFFER_TOO_SMALL : STATUS_INVALID_PARAMETER;
    HASH *copy = allocate_object(HASH_MAGIC, sizeof(*copy), h->Alg.Dispatch);
    if (!copy)
        return STATUS_NO_MEMORY;
    *copy = *h;
    if (h->Hmac) {
        copy->Hmac = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*copy->Hmac), 'mHgC');
        if (!copy->Hmac) {
            free_object(copy);
            return STATUS_NO_MEMORY;
        }
        *copy->Hmac = *h->Hmac;
    }
    return publish_object(duplicate, copy);
}

NTSTATUS NTAPI BCryptDestroyHash(PVOID handle)
{
    return close_object(handle, HASH_MAGIC);
}

NTSTATUS NTAPI BCryptHash(PVOID algorithm, PUCHAR secret, ULONG secret_size, PUCHAR input, ULONG input_size,
                          PUCHAR output, ULONG output_size)
{
    PVOID h;
    NTSTATUS status = BCryptCreateHash(algorithm, &h, nullptr, 0, secret, secret_size, 0);
    if (!NT_SUCCESS(status))
        return status;
    status = BCryptHashData(h, input, input_size, 0);
    if (NT_SUCCESS(status))
        status = BCryptFinishHash(h, output, output_size, 0);
    BCryptDestroyHash(h);
    return status;
}

NTSTATUS NTAPI BCryptGenRandom(PVOID algorithm, PUCHAR buffer, ULONG size, ULONG flags)
{
    if (flags & ~(BCRYPT_USE_SYSTEM_PREFERRED_RNG | 1u))
        return STATUS_INVALID_PARAMETER;
    HANDLE_SLOT *held __attribute__((cleanup(release_object))) = nullptr;
    if (flags & BCRYPT_USE_SYSTEM_PREFERRED_RNG) {
        if (algorithm || KeGetCurrentIrql() != PASSIVE_LEVEL)
            return STATUS_INVALID_PARAMETER;
    } else {
        const ALG *a;
        NTSTATUS found = get_algorithm(algorithm, &held, &a);
        if (!NT_SUCCESS(found))
            return found;
        if (a->Info->Kind != ALG_RNG)
            return STATUS_INVALID_HANDLE;
    }
    if (size && !buffer)
        return STATUS_INVALID_PARAMETER;
    return mime_crypto_random(buffer, size) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

/* SystemPrng of the kernel's cng, what ksecdd's callers draw from. */
NTSTATUS NTAPI SystemPrng(PUCHAR buffer, SIZE_T size)
{
    return mime_crypto_random(buffer, size) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

typedef struct RSAKEY_BLOB {
    ULONG Magic, BitLength, cbPublicExp, cbModulus, cbPrime1, cbPrime2;
} RSAKEY_BLOB;

typedef struct ECCKEY_BLOB {
    ULONG Magic, cbKey;
} ECCKEY_BLOB;

static NTSTATUS import_rsa(KEY *k, PCWSTR type, const UCHAR *in, ULONG size)
{
    const RSAKEY_BLOB *b = (const RSAKEY_BLOB *)in;
    BOOLEAN public_blob = !_wcsicmp(type, L"RSAPUBLICBLOB") || !_wcsicmp(type, L"PUBLICBLOB");
    if (!public_blob)
        return STATUS_NOT_SUPPORTED;
    if (size < sizeof(*b) || b->Magic != BCRYPT_RSAPUBLIC_MAGIC || !b->cbPublicExp || !b->cbModulus || b->cbPrime1 || b->cbPrime2 ||
        b->cbModulus > sizeof(((MimeBn *)0)->d) || b->cbPublicExp > b->cbModulus ||
        (ULONG64)sizeof(*b) + b->cbPublicExp + b->cbModulus != size || b->cbModulus * 8ull < b->BitLength)
        return STATUS_INVALID_PARAMETER;
    k->Rsa = mime_rsa_new();
    if (!k->Rsa)
        return STATUS_NO_MEMORY;
    const UCHAR *at = in + sizeof(*b);
    if (!mime_bn_from_bytes(&k->Rsa->e, at, b->cbPublicExp) ||
        !mime_bn_from_bytes(&k->Rsa->n, at + b->cbPublicExp, b->cbModulus))
        return STATUS_INVALID_PARAMETER;
    k->Rsa->bits = mime_bn_bits(&k->Rsa->n);
    if (k->Rsa->bits != b->BitLength || !(k->Rsa->e.d[0] & 1))
        return STATUS_INVALID_PARAMETER;
    return mime_rsa_check(k->Rsa) == MIME_CRYPTO_OK ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

/* ECS1, ECS3 and ECS5 are the public keys of p-256, p-384 and p-521, ECDP the generic one of a named curve. */
static NTSTATUS import_ecc(KEY *k, PCWSTR type, const UCHAR *in, ULONG size)
{
    const ECCKEY_BLOB *b = (const ECCKEY_BLOB *)in;
    if (_wcsicmp(type, L"ECCPUBLICBLOB") && _wcsicmp(type, L"PUBLICBLOB"))
        return STATUS_NOT_SUPPORTED;
    if (size < sizeof(*b))
        return STATUS_INVALID_PARAMETER;
    const MimeEcCurve *curve = nullptr;
    switch (b->Magic) {
    case 0x31534345:
        curve = &mime_p256;
        break;
    case 0x33534345:
        curve = &mime_p384;
        break;
    case 0x35534345:
        curve = &mime_p521;
        break;
    default:
        return STATUS_INVALID_PARAMETER;
    }
    const ALG_INFO *info = k->Alg.Info;
    if ((info->Curve && *info->Curve != curve) || b->cbKey != mime_ec_size(curve) ||
        (ULONG64)sizeof(*b) + 2ull * b->cbKey != size)
        return STATUS_INVALID_PARAMETER;
    k->Ec.curve = curve;
    memcpy(k->Ec.x, in + sizeof(*b), b->cbKey);
    memcpy(k->Ec.y, in + sizeof(*b) + b->cbKey, b->cbKey);
    return mime_ec_check_public(&k->Ec) == MIME_CRYPTO_OK ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

NTSTATUS NTAPI BCryptDestroyKey(PVOID handle)
{
    return close_object(handle, KEY_MAGIC);
}

/* the public keys a verifier imports; private blobs and key generation are not here yet. */
NTSTATUS NTAPI BCryptImportKeyPair(PVOID algorithm, PVOID import_key, PCWSTR type, PVOID *handle, PUCHAR input,
                                   ULONG size, ULONG flags)
{
    (void)flags;
    HANDLE_SLOT *held __attribute__((cleanup(release_object))) = nullptr;
    const ALG *a;
    NTSTATUS found = get_algorithm(algorithm, &held, &a);
    if (!NT_SUCCESS(found))
        return found;
    if (!a || (a->Info->Kind != ALG_RSA && a->Info->Kind != ALG_ECDSA))
        return STATUS_INVALID_HANDLE;
    if (flags || import_key || !type || !handle || !input)
        return STATUS_INVALID_PARAMETER;
    KEY *k = allocate_object(KEY_MAGIC, sizeof(*k), a->Dispatch);
    if (!k)
        return STATUS_NO_MEMORY;
    k->Magic = KEY_MAGIC;
    k->Alg = *a;
    NTSTATUS status = a->Info->Kind == ALG_RSA ? import_rsa(k, type, input, size) : import_ecc(k, type, input, size);
    if (!NT_SUCCESS(status)) {
        free_object(k);
        return status;
    }
    return publish_object(handle, k);
}

static const MimeHashAlg *hash_named(PCWSTR name)
{
    for (ULONG i = 0; name && i < RTL_NUMBER_OF(g_algorithms); i++)
        if (g_algorithms[i].Kind == ALG_HASH && !_wcsicmp(g_algorithms[i].Name, name))
            return g_algorithms[i].Hash;
    return nullptr;
}

typedef struct PKCS1_PADDING_INFO {
    PCWSTR AlgId;
} PKCS1_PADDING_INFO;

typedef struct PSS_PADDING_INFO {
    PCWSTR AlgId;
    ULONG Salt;
} PSS_PADDING_INFO;

NTSTATUS NTAPI BCryptVerifySignature(PVOID handle, PVOID padding, PUCHAR hash, ULONG hash_size, PUCHAR signature,
                                     ULONG signature_size, ULONG flags)
{
    HANDLE_SLOT *held __attribute__((cleanup(release_object))) = nullptr;
    NTSTATUS found = acquire_object(handle, KEY_MAGIC, &held);
    if (!NT_SUCCESS(found))
        return found;
    KEY *k = (KEY *)(held + 1);
    if (!hash || !signature)
        return STATUS_INVALID_PARAMETER;
    int result;
    if (k->Rsa) {
        if (flags == BCRYPT_PAD_PSS) {
            const PSS_PADDING_INFO *pss = padding;
            const MimeHashAlg *alg = pss ? hash_named(pss->AlgId) : nullptr;
            if (!alg)
                return STATUS_INVALID_PARAMETER;
            result = mime_rsa_pss_verify(k->Rsa, alg, hash, hash_size, pss->Salt, signature, signature_size);
        } else if (flags == BCRYPT_PAD_PKCS1) {
            const PKCS1_PADDING_INFO *pkcs1 = padding;
            const MimeHashAlg *alg = pkcs1 && pkcs1->AlgId ? hash_named(pkcs1->AlgId) : nullptr;
            if (pkcs1 && pkcs1->AlgId && !alg)
                return STATUS_NOT_SUPPORTED;
            result = mime_rsa_pkcs1_verify(k->Rsa, alg, hash, hash_size, signature, signature_size);
        } else {
            return STATUS_INVALID_PARAMETER;
        }
    } else {
        if (flags || padding)
            return STATUS_INVALID_PARAMETER;
        if (signature_size != 2 * mime_ec_size(k->Ec.curve))
            return STATUS_INVALID_SIGNATURE_;
        result = mime_ecdsa_verify(&k->Ec, hash, hash_size, signature, signature_size);
    }
    if (result == MIME_CRYPTO_OK)
        return STATUS_SUCCESS;
    return result == MIME_CRYPTO_ERR_NOMEM ? STATUS_NO_MEMORY : STATUS_INVALID_SIGNATURE_;
}

/* the size is always told. without a buffer that is all, a buffer too small is refused. */
static NTSTATUS export_begin(ULONG needed, PUCHAR out, ULONG size, PULONG result)
{
    *result = needed;
    if (out && size < needed)
        return STATUS_BUFFER_TOO_SMALL;
    return STATUS_SUCCESS;
}

/* BCRYPT_RSAKEY_BLOB of a public key: the exponent in as few bytes as hold it, then the modulus, both big endian. */
static NTSTATUS export_rsa(const KEY *k, PCWSTR type, PUCHAR out, ULONG size, PULONG result)
{
    if (!wcscmp(type, L"RSAPRIVATEBLOB") || !wcscmp(type, L"PRIVATEBLOB") || !wcscmp(type, L"RSAFULLPRIVATEBLOB"))
        return STATUS_INVALID_PARAMETER;
    if (wcscmp(type, L"RSAPUBLICBLOB") && wcscmp(type, L"PUBLICBLOB"))
        return STATUS_NOT_SUPPORTED;
    ULONG exponent = (mime_bn_bits(&k->Rsa->e) + 7) / 8, modulus = (mime_bn_bits(&k->Rsa->n) + 7) / 8;
    if (!exponent)
        exponent = 1;
    NTSTATUS status = export_begin(sizeof(RSAKEY_BLOB) + exponent + modulus, out, size, result);
    if (!out || !NT_SUCCESS(status))
        return status;
    RSAKEY_BLOB blob = {BCRYPT_RSAPUBLIC_MAGIC, k->Rsa->bits, exponent, modulus, 0, 0};
    memcpy(out, &blob, sizeof(blob));
    if (!mime_bn_to_bytes(&k->Rsa->e, out + sizeof(blob), exponent) ||
        !mime_bn_to_bytes(&k->Rsa->n, out + sizeof(blob) + exponent, modulus))
        return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

/* BCRYPT_ECCKEY_BLOB of a public key. the blobs that carry the parameters of the curve are not written. */
static NTSTATUS export_ecc(const KEY *k, PCWSTR type, PUCHAR out, ULONG size, PULONG result)
{
    ULONG length = mime_ec_size(k->Ec.curve);
    /* windows tells the size of the public part before it finds the private one missing. */
    if (!wcscmp(type, L"PRIVATEBLOB") || !wcscmp(type, L"ECCPRIVATEBLOB")) {
        *result = sizeof(ECCKEY_BLOB) + 2 * length;
        return STATUS_INVALID_PARAMETER;
    }
    if (!wcscmp(type, L"ECCFULLPRIVATEBLOB"))
        return STATUS_INVALID_PARAMETER;
    if (wcscmp(type, L"PUBLICBLOB") && wcscmp(type, L"ECCPUBLICBLOB"))
        return STATUS_NOT_SUPPORTED;
    NTSTATUS status = export_begin(sizeof(ECCKEY_BLOB) + 2 * length, out, size, result);
    if (!out || !NT_SUCCESS(status))
        return status;
    ECCKEY_BLOB blob = {k->Ec.curve == &mime_p256 ? 0x31534345 : k->Ec.curve == &mime_p384 ? 0x33534345 : 0x35534345,
                        length};
    memcpy(out, &blob, sizeof(blob));
    memcpy(out + sizeof(blob), k->Ec.x, length);
    memcpy(out + sizeof(blob) + length, k->Ec.y, length);
    return STATUS_SUCCESS;
}

/*
 * BCryptExportKey of cng 26300 for the keys this module holds, public ones. a key to wrap with must be a
 * symmetric key, which there is none of here, and the blobs of the old providers are refused as windows does.
 */
NTSTATUS NTAPI BCryptExportKey(PVOID handle, PVOID export_key, PCWSTR type, PUCHAR output, ULONG size, PULONG result,
                               ULONG flags)
{
    static const WCHAR *const capi[] = {L"CAPIPUBLICBLOB",     L"CAPIPRIVATEBLOB",      L"CAPIDSAPUBLICBLOB",
                                        L"CAPIDSAPRIVATEBLOB", L"V2CAPIDSAPUBLICBLOB",  L"V2CAPIDSAPRIVATEBLOB",
                                        L"CAPIDHPUBLICBLOB",   L"CAPIDHPRIVATEBLOB"};
    if (!result || !type)
        return STATUS_INVALID_PARAMETER;
    HANDLE_SLOT *held __attribute__((cleanup(release_object))) = nullptr;
    NTSTATUS found = acquire_object(handle, KEY_MAGIC, &held);
    if (!NT_SUCCESS(found))
        return found;
    KEY *k = (KEY *)(held + 1);
    if (export_key)
        return STATUS_INVALID_HANDLE;
    for (ULONG i = 0; i < RTL_NUMBER_OF(capi); i++)
        if (!wcscmp(type, capi[i]))
            return STATUS_NOT_SUPPORTED;
    if (flags)
        return STATUS_INVALID_PARAMETER;
    return k->Rsa ? export_rsa(k, type, output, size, result) : export_ecc(k, type, output, size, result);
}

NTSTATUS NTAPI DllInitialize(PUNICODE_STRING registry)
{
    (void)registry;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI DllUnload(void)
{
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    (void)driver;
    (void)registry;
    return STATUS_SUCCESS;
}
