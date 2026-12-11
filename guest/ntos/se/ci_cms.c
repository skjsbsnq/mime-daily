/* Authenticode content and signed attribute semantics follow wintrust/signed.c.
 * Nested signatures (6ab6fb3b) start a new SignedData verification, including
 * their own image digest, certificates, signer and path to the policy anchor. */
#include "ci_private.h"
#include <crypto/authenticode.h>

#define OID_SIGNED CI_LITERAL("\x2a\x86\x48\x86\xf7\x0d\x01\x07\x02")
#define OID_INDIRECT CI_LITERAL("\x2b\x06\x01\x04\x01\x82\x37\x02\x01\x04")
#define OID_PE CI_LITERAL("\x2b\x06\x01\x04\x01\x82\x37\x02\x01\x0f")
#define OID_TYPE CI_LITERAL("\x2a\x86\x48\x86\xf7\x0d\x01\x09\x03")
#define OID_DIGEST CI_LITERAL("\x2a\x86\x48\x86\xf7\x0d\x01\x09\x04")
#define OID_NESTED CI_LITERAL("\x2b\x06\x01\x04\x01\x82\x37\x02\x04\x01")
#define OID_RSA CI_LITERAL("\x2a\x86\x48\x86\xf7\x0d\x01\x01\x01")
#define OID_CTL CI_LITERAL("\x2b\x06\x01\x04\x01\x82\x37\x0a\x01")
#define OID_CATALOG CI_LITERAL("\x2b\x06\x01\x04\x01\x82\x37\x0c\x01\x01")

static BOOLEAN digest_matches(CI_IMAGE *image, CI_ITEM content, CI_PE_DIGEST *result)
{
    CI_ITEM subject, info, algorithm, expected;
    if (!ci_take(&content.value, 0x30, &subject) || !ci_oid(&subject.value, OID_PE) ||
        !ci_take(&content.value, 0x30, &info) || content.value.size ||
        !ci_take(&info.value, 0x30, &algorithm) || !ci_take(&info.value, 4, &expected) || info.value.size)
        return FALSE;
    const MimeHashAlg *alg = CiAlgorithm(algorithm, FALSE);
    if (!alg || expected.value.size != alg->digest_size)
        return FALSE;
    ULONG index = alg == &mime_sha256 ? 0 : alg == &mime_sha384 ? 1 : 2;
    CI_PE_DIGEST *hash = &image->pe_hashes[index];
    if (!hash->size) {
        const UCHAR *bytes = image->whole.bytes;
        MimeHashCtx ctx;
        MimePeHashSpan spans[3];
        if (!mime_pe_hash_spans(image->checksum, image->directory, image->table, spans))
            return FALSE;
        alg->init(&ctx);
        for (ULONG i = 0; i < 3; i++)
            alg->update(&ctx, bytes + spans[i].begin, spans[i].end - spans[i].begin);
        alg->final(&ctx, hash->bytes);
        hash->size = alg->digest_size;
        hash->algorithm = 0x800c + index;
    }
    if (memcmp(hash->bytes, expected.value.bytes, alg->digest_size))
        return FALSE;
    *result = *hash;
    return TRUE;
}

/* CTL_ENTRY.SubjectIdentifier and the SPC_INDIRECT_DATA attribute of that
 * same entry must both describe the PE. An OCTET STRING in a neighboring
 * member, an extension, or a signer's unsigned attributes is insufficient. */
static BOOLEAN catalog_member(CI_IMAGE *image, CI_ITEM ctl, CI_PE_DIGEST *result, LONG64 *until)
{
    CI_ITEM item, usage, algorithm, id, entries;
    CI_BYTES in = ctl.value;
    if (ci_take(&in, 2, &item) && !ci_equal(item.value, CI_LITERAL("\0")))
        return FALSE;
    if (!ci_take(&in, 0x30, &usage) || !ci_oid(&usage.value, OID_CATALOG) || usage.value.size)
        return FALSE;
    ci_take(&in, 4, &item); /* list identifier */
    ci_take(&in, 2, &item); /* sequence number */
    LONG64 issued;
    if (!CiReadTime(&in, &issued) || issued > image->now)
        return FALSE;
    if (in.size && (in.bytes[0] == 0x17 || in.bytes[0] == 0x18) &&
        (!CiReadTime(&in, until) || image->now >= *until))
        return FALSE;
    if (!ci_take(&in, 0x30, &algorithm) || !ci_take(&algorithm.value, 6, &id) ||
        !(ci_equal(id.value, CI_LITERAL("\x2b\x06\x01\x04\x01\x82\x37\x0c\x01\x02")) ||
          ci_equal(id.value, CI_LITERAL("\x2b\x06\x01\x04\x01\x82\x37\x0c\x01\x03"))) ||
        (algorithm.value.size && (!ci_take(&algorithm.value, 5, &item) || item.value.size || algorithm.value.size)) ||
        !ci_take(&in, 0x30, &entries) || in.size)
        return FALSE;
    while (entries.value.size) {
        CI_ITEM entry, member, attrs;
        if (!ci_take(&entries.value, 0x30, &entry) || !ci_take(&entry.value, 4, &member) ||
            !ci_take(&entry.value, 0x31, &attrs) || entry.value.size)
            return FALSE;
        while (attrs.value.size) {
            CI_ITEM attr, oid, values, pe;
            if (!ci_take(&attrs.value, 0x30, &attr) || !ci_take(&attr.value, 6, &oid) ||
                !ci_take(&attr.value, 0x31, &values) || attr.value.size)
                return FALSE;
            if (!ci_equal(oid.value, OID_INDIRECT))
                continue;
            CI_PE_DIGEST match = {};
            if (ci_take(&values.value, 0x30, &pe) && !values.value.size && digest_matches(image, pe, &match) &&
                ci_equal(member.value, (CI_BYTES){match.bytes, match.size})) {
                *result = match;
                return TRUE;
            }
        }
    }
    return FALSE;
}

BOOLEAN CiSignedAttrsDigest(CI_ITEM attrs, CI_ITEM content, CI_BYTES content_type,
                            const MimeHashAlg *alg, UCHAR *digest)
{
    BOOLEAN type = FALSE, matched = FALSE;
    CI_BYTES list = attrs.value;
    CI_BYTES previous = {};
    while (list.size) {
        CI_ITEM attr, oid, set, octets;
        if (!ci_take(&list, 0x30, &attr) || !ci_take(&attr.value, 6, &oid) ||
            !ci_take(&attr.value, 0x31, &set) || !set.value.size || attr.value.size)
            return FALSE;
        if (previous.size) {
            ULONG common = previous.size < attr.encoded.size ? previous.size : attr.encoded.size;
            int order = memcmp(previous.bytes, attr.encoded.bytes, common);
            if (order > 0 || (!order && previous.size >= attr.encoded.size))
                return FALSE;
        }
        previous = attr.encoded;
        if (ci_equal(oid.value, OID_TYPE)) {
            if (type || !ci_oid(&set.value, content_type) || set.value.size)
                return FALSE;
            type = TRUE;
        } else if (ci_equal(oid.value, OID_DIGEST)) {
            if (matched || !ci_take(&set.value, 4, &octets) || set.value.size || octets.value.size != alg->digest_size)
                return FALSE;
            mime_hash(alg, content.value.bytes, content.value.size, digest);
            if (memcmp(digest, octets.value.bytes, alg->digest_size))
                return FALSE;
            matched = TRUE;
        }
    }
    if (!type || !matched)
        return FALSE;
    MimeHashCtx ctx;
    UCHAR tag = 0x31;
    alg->init(&ctx);
    alg->update(&ctx, &tag, 1);
    alg->update(&ctx, attrs.encoded.bytes + 1, attrs.encoded.size - 1);
    alg->final(&ctx, digest);
    return TRUE;
}

static BOOLEAN nested(CI_IMAGE *image, CI_BYTES attrs, ULONG depth)
{
    while (attrs.size) {
        CI_ITEM attr, oid, set, signature;
        if (!ci_take(&attrs, 0x30, &attr) || !ci_take(&attr.value, 6, &oid) ||
            !ci_take(&attr.value, 0x31, &set) || attr.value.size)
            return FALSE;
        if (ci_equal(oid.value, OID_NESTED))
            while (ci_take(&set.value, 0x30, &signature))
                if (CiVerifySignedData(image, signature.encoded, depth + 1))
                    return TRUE;
    }
    return FALSE;
}

const MimeHashAlg *CiSignerAlgorithm(CI_ITEM hash, CI_ITEM signature_algorithm, CI_BYTES algorithms)
{
    const MimeHashAlg *alg = CiAlgorithm(hash, FALSE);
    CI_ITEM id, param;
    BOOLEAN declared = FALSE;
    while (ci_take(&algorithms, 0x30, &id))
        declared |= CiAlgorithm(id, FALSE) == alg;
    CI_BYTES rsa = signature_algorithm.value;
    BOOLEAN rsa_id = ci_oid(&rsa, OID_RSA) &&
        (!rsa.size || (ci_take(&rsa, 5, &param) && !param.value.size && !rsa.size));
    return declared && !algorithms.size && (rsa_id || CiAlgorithm(signature_algorithm, TRUE) == alg) ? alg : nullptr;
}

static BOOLEAN verify_signer(CI_IMAGE *image, CI_BYTES in, CI_BYTES certs, CI_ITEM content,
                             CI_BYTES algorithms, const CI_PE_DIGEST *image_digest, LONG64 until, ULONG depth)
{
    CI_ITEM version, sid, issuer, serial, hash, attrs, sig_alg, sig, ua = {};
    if (!ci_take(&in, 2, &version) || !ci_equal(version.value, CI_LITERAL("\x01")) ||
        !ci_take(&in, 0x30, &sid) || !ci_take(&sid.value, 0x30, &issuer) ||
        !ci_take(&sid.value, 2, &serial) || sid.value.size || !ci_take(&in, 0x30, &hash) ||
        !ci_take(&in, 0xa0, &attrs) || !ci_take(&in, 0x30, &sig_alg) || !ci_take(&in, 4, &sig) ||
        (in.size && !ci_take(&in, 0xa1, &ua)) || in.size)
        return FALSE;
    const MimeHashAlg *alg = CiSignerAlgorithm(hash, sig_alg, algorithms);
    UCHAR digest[MIME_HASH_MAX_DIGEST];
    if (image_digest->size && alg &&
        CiSignedAttrsDigest(attrs, content, image->rule->catalog.size ? OID_CTL : OID_INDIRECT, alg, digest)) {
        LONG64 stamp = 0, tsa_until = 0;
        CI_REPORT tsa = {};
        BOOLEAN stamped = CiCheckTimestamp(image, ua.value, sig.value, image->tsa_report ? &tsa : nullptr,
                                           &stamp, &tsa_until);
        image->cert_time = stamped ? stamp : image->now;
        BOOLEAN authorized = (stamped || !image->rule->require_timestamp) &&
            CiVerifyPublisher(image, certs, issuer, serial, alg, digest, sig.value);
        image->cert_time = image->now;
        if (authorized) {
            image->verified_digest = *image_digest;
            image->signing_time = stamp;
            if (image->tsa_report)
                *image->tsa_report = tsa;
            if (stamped && tsa_until < until)
                until = tsa_until;
            if (until < image->until)
                image->until = until;
            return TRUE;
        }
        if (tsa.chain)
            ExFreePool(tsa.chain);
    }
    return depth < 2 && nested(image, ua.value, depth);
}

BOOLEAN CiVerifySignedData(CI_IMAGE *image, CI_BYTES der, ULONG depth)
{
    CI_ITEM envelope, explicit, sd, version, algorithms, info, wrapper, content, certs, crls, signers, signer;
    if (image->candidates >= 32 || !ci_take(&der, 0x30, &envelope))
        return FALSE;
    image->candidates++;
    while (der.size)
        if (der.bytes[--der.size])
            return FALSE;
    if (!ci_oid(&envelope.value, OID_SIGNED) || !ci_take(&envelope.value, 0xa0, &explicit) || envelope.value.size ||
        !ci_take(&explicit.value, 0x30, &sd) || explicit.value.size || !ci_take(&sd.value, 2, &version) ||
        !ci_equal(version.value, CI_LITERAL("\x01")) || !ci_take(&sd.value, 0x31, &algorithms) ||
        !ci_take(&sd.value, 0x30, &info) || !ci_oid(&info.value, image->rule->catalog.size ? OID_CTL : OID_INDIRECT) ||
        !ci_take(&info.value, 0xa0, &wrapper) || info.value.size || !ci_take(&wrapper.value, 0x30, &content) ||
        wrapper.value.size || !ci_take(&sd.value, 0xa0, &certs))
        return FALSE;
    ci_take(&sd.value, 0xa1, &crls); /* unsigned, cannot select current policy evidence */
    if (!ci_take(&sd.value, 0x31, &signers) || sd.value.size)
        return FALSE;
    CI_PE_DIGEST image_digest = {};
    LONG64 until = 0x7fffffffffffffffLL;
    if (image->rule->catalog.size)
        catalog_member(image, content, &image_digest, &until);
    else
        digest_matches(image, content, &image_digest);
    ULONG count = 0;
    while (++count <= 16 && ci_take(&signers.value, 0x30, &signer))
        if (verify_signer(image, signer.value, certs.value, content, algorithms.value, &image_digest, until, depth))
            return TRUE;
    return FALSE;
}
