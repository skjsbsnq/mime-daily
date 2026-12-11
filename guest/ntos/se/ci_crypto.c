/* Public-key verification only. Same PKCS#1 v1.5 implementation as crypt32
 * and the kernel verifier in 6ab6fb3b. No private-key operation is used. */
#include "ci_private.h"

void *mime_crypto_alloc(size_t size)
{
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, size ? size : 1, KI_TAG('C','i','R','s'));
}

void mime_crypto_free(void *p)
{
    if (p)
        ExFreePool(p);
}

bool mime_crypto_random(void *out, size_t size)
{
    UCHAR *p = out;
    if ((!p && size) || KiCurrentIrql() > DISPATCH_LEVEL)
        return false;
    while (size) {
        SIZE_T n = PAGE_SIZE - ((ULONG_PTR)p & (PAGE_SIZE - 1));
        if (n > size)
            n = size;
        LARGE_INTEGER pa = MmGetPhysicalAddress(p);
        if (!pa.QuadPart || HalHypercall(MIME_HC_RANDOM_BYTES, pa.QuadPart, n, 0, 0, 0, 0, nullptr))
            return false;
        p += n;
        size -= n;
    }
    return true;
}

const MimeHashAlg *CiAlgorithm(CI_ITEM sequence, BOOLEAN rsa)
{
    CI_ITEM oid, param;
    if (!ci_take(&sequence.value, 6, &oid) ||
        (sequence.value.size && (!ci_take(&sequence.value, 5, &param) || param.value.size || sequence.value.size)))
        return nullptr;
    CI_BYTES prefix = rsa ? CI_LITERAL("\x2a\x86\x48\x86\xf7\x0d\x01\x01")
                          : CI_LITERAL("\x60\x86\x48\x01\x65\x03\x04\x02");
    if (oid.value.size != prefix.size + 1 || memcmp(oid.value.bytes, prefix.bytes, prefix.size))
        return nullptr;
    ULONG selector = oid.value.bytes[prefix.size];
    if (rsa && selector < 11)
        return nullptr;
    switch (rsa ? selector - 10 : selector) {
    case 1: return &mime_sha256;
    case 2: return &mime_sha384;
    case 3: return &mime_sha512;
    default: return nullptr;
    }
}

BOOLEAN CiVerifySignature(CI_ITEM key, const MimeHashAlg *alg, const UCHAR *digest, CI_BYTES signature)
{
    CI_ITEM algo, bits, seq, n, e, param;
    if (!ci_take(&key.value, 0x30, &algo) ||
        !ci_oid(&algo.value, CI_LITERAL("\x2a\x86\x48\x86\xf7\x0d\x01\x01\x01")) ||
        (algo.value.size && (!ci_take(&algo.value, 5, &param) || param.value.size || algo.value.size)) ||
        !ci_take(&key.value, 3, &bits) || key.value.size || bits.value.size < 2 || bits.value.bytes[0])
        return FALSE;
    CI_BYTES wrapped = {bits.value.bytes + 1, bits.value.size - 1};
    if (!ci_take(&wrapped, 0x30, &seq) || wrapped.size || !ci_take(&seq.value, 2, &n) ||
        !ci_take(&seq.value, 2, &e) || seq.value.size ||
        n.value.size < 256 || n.value.size > 513 || n.value.bytes[0] & 0x80 ||
        !e.value.size || e.value.size > 4 || e.value.bytes[0] & 0x80 || !(e.value.bytes[e.value.size - 1] & 1))
        return FALSE;
    MimeRsa *rsa = mime_rsa_new();
    if (!rsa)
        return FALSE;
    BOOLEAN ok = mime_bn_from_bytes(&rsa->n, n.value.bytes, n.value.size) &&
                 mime_bn_from_bytes(&rsa->e, e.value.bytes, e.value.size) &&
                 mime_rsa_check(rsa) == MIME_CRYPTO_OK && rsa->bits >= 2048 && rsa->bits <= 4096 &&
                 mime_rsa_pkcs1_verify(rsa, alg, digest, alg->digest_size, signature.bytes, signature.size) == MIME_CRYPTO_OK;
    mime_rsa_free(rsa);
    return ok;
}
