/* A timestamp token authenticates a time for one publisher signature. Its
 * independent trust rule supplies the TSA certificate, EKU and policy OID.
 * Both paths must have fresh revocation evidence at verification time. */
#include "ci_private.h"

#define OID_TOKEN CI_LITERAL("\x2b\x06\x01\x04\x01\x82\x37\x03\x03\x01")
#define OID_TSTINFO CI_LITERAL("\x2a\x86\x48\x86\xf7\x0d\x01\x09\x10\x01\x04")
#define OID_TSA CI_LITERAL("\x2b\x06\x01\x05\x05\x07\x03\x08")
#define OID_ESS_V2 CI_LITERAL("\x2a\x86\x48\x86\xf7\x0d\x01\x09\x10\x02\x2f")

static BOOLEAN gen_time(CI_BYTES *in, LONG64 *when)
{
    CI_ITEM time;
    if (!ci_take(in, 0x18, &time))
        return FALSE;
    if (time.value.size == 15)
        return CiReadTime(&time.encoded, when);
    if (time.value.size < 17 || time.value.size > 23 || time.value.bytes[14] != '.' ||
        time.value.bytes[time.value.size - 1] != 'Z')
        return FALSE;
    UCHAR whole[17] = {0x18, 15};
    memcpy(whole + 2, time.value.bytes, 14);
    whole[16] = 'Z';
    CI_BYTES integer = {whole, sizeof(whole)};
    if (!CiReadTime(&integer, when))
        return FALSE;
    LONG64 units = 1000000;
    for (ULONG i = 15; i + 1 < time.value.size; i++, units /= 10) {
        UCHAR c = time.value.bytes[i];
        if (c < '0' || c > '9')
            return FALSE;
        *when += (c - '0') * units;
    }
    return TRUE;
}

static BOOLEAN tst_info(CI_BYTES octets, CI_BYTES policy, CI_BYTES signature, LONG64 *when)
{
    CI_ITEM info, version, imprint, algorithm, expected, serial;
    if (!ci_take(&octets, 0x30, &info) || octets.size || !ci_take(&info.value, 2, &version) ||
        !ci_equal(version.value, CI_LITERAL("\x01")) || !ci_oid(&info.value, policy) ||
        !ci_take(&info.value, 0x30, &imprint) || !ci_take(&imprint.value, 0x30, &algorithm) ||
        !ci_take(&imprint.value, 4, &expected) || imprint.value.size || !ci_take(&info.value, 2, &serial) ||
        !serial.value.size || !gen_time(&info.value, when))
        return FALSE;
    /* Only the base TSTInfo profile. Optional accuracy and extensions may
     * affect interpretation of the time and require explicit policy support. */
    if (info.value.size)
        return FALSE;
    const MimeHashAlg *alg = CiAlgorithm(algorithm, FALSE);
    if (!alg || expected.value.size != alg->digest_size)
        return FALSE;
    UCHAR digest[MIME_HASH_MAX_DIGEST];
    mime_hash(alg, signature.bytes, signature.size, digest);
    return !memcmp(expected.value.bytes, digest, alg->digest_size);
}

/* The first ESSCertIDv2 identifies the token signer. This profile accepts
 * SHA-256 with a certificate hash and no optional issuer/serial constraints. */
static BOOLEAN ess_match(CI_BYTES attrs, const UCHAR pin[32])
{
    BOOLEAN matched = FALSE;
    CI_ITEM attr, oid, values, signing, certs, first, algorithm, digest;
    while (ci_take(&attrs, 0x30, &attr)) {
        if (!ci_take(&attr.value, 6, &oid) || !ci_take(&attr.value, 0x31, &values) || attr.value.size)
            return FALSE;
        if (!ci_equal(oid.value, OID_ESS_V2))
            continue;
        if (matched || !ci_take(&values.value, 0x30, &signing) || values.value.size ||
            !ci_take(&signing.value, 0x30, &certs) || signing.value.size ||
            !ci_take(&certs.value, 0x30, &first) || certs.value.size ||
            (ci_take(&first.value, 0x30, &algorithm) && CiAlgorithm(algorithm, FALSE) != &mime_sha256) ||
            !ci_take(&first.value, 4, &digest) || first.value.size ||
            !ci_equal(digest.value, (CI_BYTES){pin, 32}))
            return FALSE;
        matched = TRUE;
    }
    return matched && !attrs.size;
}

static BOOLEAN token(CI_IMAGE *image, CI_ITEM envelope, CI_BYTES signature, CI_REPORT *report,
                     LONG64 *when, LONG64 *until)
{
    CI_ITEM wrapper, sd, version, algorithms, info, content, certs, crls, signers, signer;
    CI_ITEM sid, issuer, serial, hash, attrs, sigalg, encrypted;
    const CI_DRIVER_RULE *tsa = image->rule->tsa;
    if (!ci_oid(&envelope.value, CI_LITERAL("\x2a\x86\x48\x86\xf7\x0d\x01\x07\x02")) ||
        !ci_take(&envelope.value, 0xa0, &wrapper) || envelope.value.size || !ci_take(&wrapper.value, 0x30, &sd) ||
        wrapper.value.size || !ci_take(&sd.value, 2, &version) || !ci_equal(version.value, CI_LITERAL("\x03")) ||
        !ci_take(&sd.value, 0x31, &algorithms) || !ci_take(&sd.value, 0x30, &info) ||
        !ci_oid(&info.value, OID_TSTINFO) || !ci_take(&info.value, 0xa0, &wrapper) || info.value.size ||
        !ci_take(&wrapper.value, 4, &content) || wrapper.value.size || !ci_take(&sd.value, 0xa0, &certs))
        return FALSE;
    ci_take(&sd.value, 0xa1, &crls);
    if (!ci_take(&sd.value, 0x31, &signers) || sd.value.size || !ci_take(&signers.value, 0x30, &signer) ||
        signers.value.size || !ci_take(&signer.value, 2, &version) || !ci_equal(version.value, CI_LITERAL("\x01")) ||
        !ci_take(&signer.value, 0x30, &sid) || !ci_take(&sid.value, 0x30, &issuer) ||
        !ci_take(&sid.value, 2, &serial) || sid.value.size || !ci_take(&signer.value, 0x30, &hash) ||
        !ci_take(&signer.value, 0xa0, &attrs) || !ci_take(&signer.value, 0x30, &sigalg) ||
        !ci_take(&signer.value, 4, &encrypted) || signer.value.size)
        return FALSE;
    const MimeHashAlg *alg = CiSignerAlgorithm(hash, sigalg, algorithms.value);
    UCHAR digest[MIME_HASH_MAX_DIGEST];
    LONG64 stamp;
    if (!alg || !tst_info(content.value, image->rule->token_policy, signature, &stamp) ||
        stamp <= 0 || stamp > image->now || !ess_match(attrs.value, tsa->publisher) ||
        !CiSignedAttrsDigest(attrs, content, OID_TSTINFO, alg, digest))
        return FALSE;
    CI_IMAGE check = {.rule = tsa, .cert_time = stamp, .now = image->now, .timestamp_signer = TRUE,
                      .rsa_checks = image->rsa_checks, .report = report};
    BOOLEAN ok = CiVerifyPublisher(&check, certs.value, issuer, serial, alg, digest, encrypted.value);
    image->rsa_checks = check.rsa_checks;
    if (!ok && image->rule->require_timestamp && check.failure && image->failure != CI_CERT_REVOKED)
        image->failure = check.failure;
    if (ok) {
        *when = stamp;
        *until = check.until;
    }
    return ok;
}

BOOLEAN CiCheckTimestamp(CI_IMAGE *image, CI_BYTES attributes, CI_BYTES signature, CI_REPORT *report,
                         LONG64 *when, LONG64 *until)
{
    const CI_DRIVER_RULE *tsa = image->rule->tsa;
    if (!tsa || !tsa->root.bytes || (tsa->crl_count && !tsa->crls) || tsa->crl_count > 64 ||
        !ci_equal(tsa->required_eku, OID_TSA) || !image->rule->token_policy.bytes || !image->rule->token_policy.size)
        return FALSE;
    CI_ITEM attr, oid, values, envelope;
    while (ci_take(&attributes, 0x30, &attr)) {
        if (!ci_take(&attr.value, 6, &oid) || !ci_take(&attr.value, 0x31, &values) || attr.value.size)
            return FALSE;
        if (!ci_equal(oid.value, OID_TOKEN))
            continue;
        while (ci_take(&values.value, 0x30, &envelope)) {
            if (image->candidates >= 32)
                return FALSE;
            image->candidates++;
            if (token(image, envelope, signature, report, when, until))
                return TRUE;
        }
    }
    return FALSE;
}
