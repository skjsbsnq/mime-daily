/* Isolated kernel-linked fixture. Generate vectors.h for the target machine
 * with make_vectors.py; use a test clock between 2022 and 2044. */
#include "../../../../guest/ntos/se/image_trust.h"
#include "../../../../guest/ntos/se/ci_report.h"
#include <mime/ci_backend.h>
#include <mime/ntse.h>
#include <crypto/crypto.h>
#include "vectors.h"

#define BYTES(a) ((CI_BYTES){a, sizeof(a)})

BOOLEAN CiImageTrustContract(void)
{
    static const UCHAR driver[] = {43,6,1,4,1,0x82,0x37,10,3,5};
    CI_BYTES evidence[] = {BYTES(crl_root), BYTES(crl_ca)};
    CI_DRIVER_RULE rule = {.root = BYTES(anchor), .required_eku = BYTES(driver), .crls = evidence, .crl_count = 2};
    memcpy(rule.publisher, pin, sizeof(pin));
    LONG64 until;
    if (SepVerifyDriverImage(BYTES(primary), &rule, &until, nullptr) != STATUS_SUCCESS ||
        SepVerifyDriverImage(BYTES(nested), &rule, &until, nullptr) != STATUS_SUCCESS ||
        SepVerifyDriverImage(BYTES(altered), &rule, &until, nullptr) != CI_BAD_IMAGE_HASH ||
        SepVerifyDriverImage(BYTES(mixed), &rule, &until, nullptr) != CI_BAD_IMAGE_HASH)
        return FALSE;
    const CI_BYTES bad[] = {BYTES(revoked), BYTES(expired), BYTES(wrong_key_crl)};
    for (ULONG i = 0; i < RTL_NUMBER_OF(bad); i++) {
        evidence[1] = bad[i];
        NTSTATUS expected = i ? CI_REVOCATION_OFFLINE : CI_CERT_REVOKED;
        if (SepVerifyDriverImage(BYTES(nested), &rule, &until, nullptr) != expected || until)
            return FALSE;
    }
    rule.crl_count = 1;
    if (SepVerifyDriverImage(BYTES(primary), &rule, &until, nullptr) != CI_REVOCATION_OFFLINE)
        return FALSE;
    evidence[1] = BYTES(crl_ca);
    rule.crl_count = 2;
    evidence[0] = BYTES(revoked_ca);
    if (SepVerifyDriverImage(BYTES(primary), &rule, &until, nullptr) != CI_CERT_REVOKED)
        return FALSE;
    evidence[0] = BYTES(crl_root);
    rule.catalog = BYTES(catalog);
    if (SepVerifyDriverImage(BYTES(raw_pe), &rule, &until, nullptr) != STATUS_SUCCESS)
        return FALSE;
    rule.catalog = BYTES(decoy);
    if (SepVerifyDriverImage(BYTES(raw_pe), &rule, &until, nullptr) != CI_BAD_IMAGE_HASH)
        return FALSE;
    rule.catalog = (CI_BYTES){};
    rule.publisher[0] ^= 1;
    if (SepVerifyDriverImage(BYTES(primary), &rule, &until, nullptr) != CI_BAD_IMAGE_HASH || until)
        return FALSE;
    static const UCHAR timestamp_eku[] = {43,6,1,5,5,7,3,8};
    static const UCHAR token_policy[] = {42,3,4};
    CI_DRIVER_RULE tsa = {.root = BYTES(anchor), .required_eku = BYTES(timestamp_eku),
                          .crls = evidence, .crl_count = 1};
    memcpy(tsa.publisher, tsa_pin, sizeof(tsa_pin));
    memcpy(rule.publisher, historical_pin, sizeof(historical_pin));
    rule.tsa = &tsa;
    rule.token_policy = BYTES(token_policy);
    rule.require_timestamp = TRUE;
    return SepVerifyDriverImage(BYTES(stamped), &rule, &until, nullptr) == STATUS_SUCCESS &&
           SepVerifyDriverImage(BYTES(wrong_imprint), &rule, &until, nullptr) == CI_BAD_IMAGE_HASH && !until;
}

/* Use the uniquely named disk file from make_vectors.py --image. This PE
 * contains data only, so exercise publication without invoking DriverEntry. */
static BOOLEAN check_load(PCUNICODE_STRING path, NTSTATUS expected)
{
    PKLDR_DATA_TABLE_ENTRY module;
    NTSTATUS status = MmLoadSystemImage(path, &module);
    if (status != STATUS_SUCCESS)
        return status == expected;
    BOOLEAN allowed = expected == STATUS_SUCCESS && (module->SignatureInfo & 0xf) == 4;
    MmUnloadSystemImage(module);
    return allowed;
}

BOOLEAN CiImageCacheContract(PCUNICODE_STRING path)
{
    static const UCHAR driver[] = {43,6,1,4,1,0x82,0x37,10,3,5};
    CI_BYTES good[] = {BYTES(crl_root), BYTES(crl_ca)};
    CI_BYTES denied[] = {BYTES(crl_root), BYTES(revoked)};
    CI_DRIVER_AUTHORIZATION auth = {.signing_level = 4, .signer = {.root = BYTES(anchor), .required_eku = BYTES(driver),
                                               .crls = good, .crl_count = 2}};
    PFILE_OBJECT file;
    if (!check_load(path, CI_BAD_IMAGE_HASH) ||
        !NT_SUCCESS(IopOpenFileObject(path, FILE_READ_DATA | SYNCHRONIZE, FILE_NON_DIRECTORY_FILE, &file)))
        return FALSE;
    if (!MimeFsLockIdentity(file, &auth.volume, &auth.file_id) || auth.volume == ~0u) {
        ObDereferenceObject(file);
        return FALSE;
    }
    memcpy(auth.signer.publisher, pin, sizeof(pin));
    mime_hash(&mime_sha256, nested, sizeof(nested), auth.image_sha256);
    CI_DRIVER_AUTHORIZATION updated = auth;
    updated.signer.crls = denied;
    CI_IMAGE_LEASE lease = {};
    ULONG volume, size;
    ULONG64 id;
    PUCHAR copy;
    BOOLEAN ok = FALSE;
    SepReplaceImagePolicy(&auth, 1);
    ULONG needed = 0, algorithm = 0;
    if (SeCiValidateFileObject(file, 0, 4, nullptr, nullptr, nullptr, nullptr, &needed, &algorithm) !=
        STATUS_BUFFER_TOO_SMALL || needed != sizeof(pe_digest))
        goto done;
    UCHAR digest[sizeof(pe_digest)];
    CI_REPORT report = {};
    if (SeCiValidateFileObject(file, 0, 4, &report, nullptr, nullptr, digest, &needed, &algorithm) != STATUS_SUCCESS)
        goto done;
    BOOLEAN valid_report = report.size == sizeof(report) && report.status == STATUS_SUCCESS && report.chain &&
                           report.chain->member_count == 2 && report.chain->key_count == 3 &&
                           report.chain->eku_count == 2 && report.chain->members[0].cert.size > 0 &&
                           algorithm == 0x800c && !memcmp(digest, pe_digest, sizeof(digest));
    if (report.chain)
        ExFreePoolWithTag(report.chain, CI_CHAIN_TAG);
    if (!valid_report || SeCiValidateFileObject(file, 0, 8, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr) ==
                         STATUS_SUCCESS)
        goto done;
    for (ULONG i = 0; i < 2; i++) {
        if (SepReadAuthorizedDriver(file, &copy, &size, &volume, &id, &lease) != STATUS_SUCCESS)
            goto done;
        BOOLEAN exact = size == sizeof(nested) && !memcmp(nested, copy, size);
        ExFreePool(copy);
        if (!exact || !SepBeginImagePublication(&lease))
            goto done;
        SepEndImagePublication();
    }
    ULONG cached_flags;
    UCHAR signing_level;
    if (SeGetCachedSigningLevel(file, &cached_flags, &signing_level, nullptr, nullptr, nullptr) != STATUS_SUCCESS ||
        signing_level != 4 || !check_load(path, STATUS_SUCCESS))
        goto done;
    SepReplaceImagePolicy(&updated, 1);
    if (SepBeginImagePublication(&lease)) {
        SepEndImagePublication();
        goto done;
    }
    NTSTATUS status = SepReadAuthorizedDriver(file, &copy, &size, &volume, &id, &lease);
    if (status == STATUS_SUCCESS)
        ExFreePool(copy);
    ok = status == CI_CERT_REVOKED && check_load(path, CI_CERT_REVOKED);
done:
    SepReplaceImagePolicy(nullptr, 0);
    ObDereferenceObject(file);
    return ok;
}

/* Exercise detached lookups before any file query has populated the cache.
 * The reference file is a data-only PE with the certificate table at 1024. */
BOOLEAN CiDetachedTrustContract(void)
{
    static const UCHAR driver[] = {43,6,1,4,1,0x82,0x37,10,3,5};
    CI_BYTES good[] = {BYTES(crl_root), BYTES(crl_ca)};
    CI_DRIVER_AUTHORIZATION embedded = {.signing_level = 4, .reference_image = BYTES(primary),
        .signer = {.root = BYTES(anchor), .required_eku = BYTES(driver), .crls = good, .crl_count = 2}};
    memcpy(embedded.signer.publisher, pin, sizeof(pin));
    mime_hash(&mime_sha256, primary, sizeof(primary), embedded.image_sha256);
    SepReplaceImagePolicy(&embedded, 1);
    BOOLEAN ok = SeCiCheckSignedFile((PVOID)pe_digest, sizeof(pe_digest), 0x800c, (PVOID)(primary + 1024),
                                     sizeof(primary) - 1024, nullptr, nullptr, nullptr) == STATUS_SUCCESS &&
                 SeCiCheckSignedFile((PVOID)pe_digest, sizeof(pe_digest), 0x800c, (PVOID)(mixed + 1024),
                                     sizeof(mixed) - 1024, nullptr, nullptr, nullptr) == CI_BAD_IMAGE_HASH;
    CI_DRIVER_AUTHORIZATION member = embedded;
    member.signer.catalog = BYTES(catalog);
    member.reference_image = BYTES(raw_pe);
    mime_hash(&mime_sha256, raw_pe, sizeof(raw_pe), member.image_sha256);
    SepReplaceImagePolicy(&member, 1);
    ok = ok && SeCiVerifyHashInCatalog((PVOID)pe_digest, sizeof(pe_digest), 0x800c, TRUE, 0, 0,
                                       nullptr, nullptr, nullptr, nullptr) == STATUS_SUCCESS;
    SepReplaceImagePolicy(nullptr, 0);
    return ok;
}
