#ifndef MIME_CI_PRIVATE_H
#define MIME_CI_PRIVATE_H
#include "image_trust.h"
#include <crypto/crypto.h>
#include "ci_report.h"

/* DER cursors consume a field only on success. Each child cursor is bounded
 * by its enclosing length, including when walking unsigned attributes. */
typedef struct {
    CI_BYTES encoded, value;
} CI_ITEM;

static inline BOOLEAN ci_take(CI_BYTES *in, UCHAR tag, CI_ITEM *item)
{
    if (in->size < 2 || in->bytes[0] != tag)
        return FALSE;
    ULONG head = 2, len = in->bytes[1];
    if (len >= 128) {
        ULONG n = len - 128;
        if (!n || n > 4 || n > in->size - 2 || !in->bytes[2])
            return FALSE;
        len = 0;
        while (n--)
            len = (len << 8) | in->bytes[head++];
        if (len < 128)
            return FALSE;
    }
    if (len > in->size - head)
        return FALSE;
    item->encoded = (CI_BYTES){in->bytes, head + len};
    item->value = (CI_BYTES){in->bytes + head, len};
    in->bytes += head + len;
    in->size -= head + len;
    return TRUE;
}

static inline BOOLEAN ci_equal(CI_BYTES a, CI_BYTES b)
{
    return a.size == b.size && (!a.size || !memcmp(a.bytes, b.bytes, a.size));
}

#define CI_LITERAL(s) ((CI_BYTES){(const UCHAR *)(s), sizeof(s) - 1})

static inline BOOLEAN ci_oid(CI_BYTES *in, CI_BYTES oid)
{
    CI_ITEM item;
    return ci_take(in, 6, &item) && ci_equal(item.value, oid);
}

typedef struct {
    CI_BYTES whole;
    ULONG checksum, directory, table;
    const CI_DRIVER_RULE *rule;
    LONG64 now, until;
    ULONG candidates, rsa_checks;
    UCHAR signer_tbs_sha256[32];
    CI_PE_DIGEST verified_digest;
    CI_PE_DIGEST pe_hashes[3];
    CI_REPORT *report;
    CI_REPORT *tsa_report;
    LONG64 cert_time, signing_time;
    BOOLEAN timestamp_signer;
    NTSTATUS failure;
} CI_IMAGE;

/* CI time excludes the guest-visible time-offset boot option. */
static inline LONG64 ci_clock(void)
{
    return (LONG64)(HalBootInfo->boot_filetime + KiQueryInterruptTime());
}

const MimeHashAlg *CiAlgorithm(CI_ITEM sequence, BOOLEAN rsa);
BOOLEAN CiVerifySignature(CI_ITEM key, const MimeHashAlg *alg, const UCHAR *digest, CI_BYTES signature);
BOOLEAN CiVerifyPublisher(CI_IMAGE *image, CI_BYTES certs, CI_ITEM issuer, CI_ITEM serial,
                          const MimeHashAlg *alg, const UCHAR *digest, CI_BYTES signature);
BOOLEAN CiVerifySignedData(CI_IMAGE *image, CI_BYTES der, ULONG depth);
BOOLEAN CiReadTime(CI_BYTES *cursor, LONG64 *ticks);
NTSTATUS CiVerifyDriverWithReport(CI_BYTES file, const CI_DRIVER_RULE *rule, LONG64 *until,
                                  CI_PE_DIGEST *digest, CI_PROOF *proof);
BOOLEAN CiCheckTimestamp(CI_IMAGE *image, CI_BYTES attributes, CI_BYTES signature, CI_REPORT *report,
                         LONG64 *when, LONG64 *until);
BOOLEAN CiSignedAttrsDigest(CI_ITEM attrs, CI_ITEM content, CI_BYTES content_type,
                            const MimeHashAlg *alg, UCHAR *digest);
const MimeHashAlg *CiSignerAlgorithm(CI_ITEM hash, CI_ITEM signature_algorithm, CI_BYTES declared);
#endif
