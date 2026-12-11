/* Bounded alternate-path search. The signing certificate, authorized EKUs,
 * issuer signatures and fresh issuer CRLs must all belong to the same path. */
#include "ci_private.h"

#define MAX_CERTS 24
#define MAX_DEPTH 8
#define OID_CODE CI_LITERAL("\x2b\x06\x01\x05\x05\x07\x03\x03")

typedef struct {
    CI_ITEM whole, tbs, algorithm, signature, serial, issuer, subject, key;
    LONG64 start, end;
    BOOLEAN ca, has_eku, usage_ok, tsa_only, lifetime_signing;
    UCHAR key_usage;
    ULONG path_limit;
    CI_BYTES purposes;
} CI_CERT;

static ULONG pair(const UCHAR *p)
{
    return (p[0] - '0') * 10 + p[1] - '0';
}

static BOOLEAN serial_valid(CI_BYTES value)
{
    return value.size && value.size <= 20 && !(value.bytes[0] & 0x80) &&
           (value.bytes[0] || (value.size > 1 && (value.bytes[1] & 0x80)));
}

BOOLEAN CiReadTime(CI_BYTES *cursor, LONG64 *ticks)
{
    CI_ITEM time;
    BOOLEAN general = ci_take(cursor, 0x18, &time);
    if (!general && !ci_take(cursor, 0x17, &time))
        return FALSE;
    const UCHAR *p = time.value.bytes;
    ULONG n = general ? 14 : 12;
    if (time.value.size != n + 1 || p[n] != 'Z')
        return FALSE;
    for (ULONG i = 0; i < n; i++)
        if (p[i] < '0' || p[i] > '9')
            return FALSE;
    ULONG y = pair(p);
    if (general) {
        y = y * 100 + pair(p + 2);
        p += 2;
    } else {
        y += y >= 50 ? 1900 : 2000;
    }
    ULONG month = pair(p + 2), day = pair(p + 4), h = pair(p + 6), m = pair(p + 8), s = pair(p + 10);
    if (y < 1601 || !month || month > 12 || !day || h > 23 || m > 59 || s > 59)
        return FALSE;
    static const ULONG days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    BOOLEAN leap = y % 4 == 0 && (y % 100 != 0 || y % 400 == 0);
    if (day > days[month - 1] + (month == 2 && leap))
        return FALSE;
    LONG64 prior = y - 1;
    LONG64 total = (y - 1601) * 365 + prior / 4 - prior / 100 + prior / 400 - 388;
    for (ULONG i = 1; i < month; i++)
        total += days[i - 1] + (i == 2 && leap);
    *ticks = ((((total + day - 1) * 24 + h) * 60 + m) * 60 + s) * 10000000;
    return TRUE;
}

static BOOLEAN extension(CI_BYTES *cursor, CI_BYTES *id, BOOLEAN *critical, CI_BYTES *contents)
{
    CI_ITEM ext, oid, flag, octets;
    if (!ci_take(cursor, 0x30, &ext) || !ci_take(&ext.value, 6, &oid))
        return FALSE;
    *critical = ci_take(&ext.value, 1, &flag);
    if ((*critical && !ci_equal(flag.value, CI_LITERAL("\xff"))) ||
        !ci_take(&ext.value, 4, &octets) || ext.value.size)
        return FALSE;
    *id = oid.value;
    *contents = octets.value;
    return TRUE;
}

/* Only explicitly understood constraints can contribute to admission. */
static BOOLEAN extensions(CI_BYTES list, CI_CERT *cert, CI_BYTES required, BOOLEAN timestamp)
{
    ULONG seen = 0;
    while (list.size) {
        CI_BYTES oid, v;
        CI_ITEM item;
        BOOLEAN critical;
        if (!extension(&list, &oid, &critical, &v))
            return FALSE;
        ULONG bit;
        if (ci_equal(oid, CI_LITERAL("\x55\x1d\x13"))) {
            bit = 1;
            CI_ITEM seq, flag;
            if (!ci_take(&v, 0x30, &seq) || v.size)
                return FALSE;
            cert->ca = ci_take(&seq.value, 1, &flag);
            if (cert->ca && !ci_equal(flag.value, CI_LITERAL("\xff")))
                return FALSE;
            if (seq.value.size) {
                if (!cert->ca || !ci_take(&seq.value, 2, &item) || seq.value.size ||
                    item.value.size != 1 || item.value.bytes[0] > 127)
                    return FALSE;
                cert->path_limit = item.value.bytes[0];
            }
        } else if (ci_equal(oid, CI_LITERAL("\x55\x1d\x0f"))) {
            bit = 2;
            if (!ci_take(&v, 3, &item) || v.size || item.value.size < 2 ||
                item.value.size > 3 || item.value.bytes[0] > 7 ||
                (item.value.bytes[item.value.size-1] & ((1u << item.value.bytes[0]) - 1)))
                return FALSE;
            cert->key_usage = item.value.bytes[1];
        } else if (ci_equal(oid, CI_LITERAL("\x55\x1d\x25"))) {
            bit = 4;
            if (!ci_take(&v, 0x30, &item) || v.size)
                return FALSE;
            BOOLEAN code = FALSE, driver = FALSE;
            cert->purposes = item.value;
            CI_ITEM purpose;
            ULONG count = 0;
            while (ci_take(&item.value, 6, &purpose)) {
                count++;
                code |= ci_equal(purpose.value, OID_CODE);
                driver |= ci_equal(purpose.value, required);
                cert->lifetime_signing |= ci_equal(purpose.value, CI_LITERAL("\x2b\x06\x01\x04\x01\x82\x37\x0a\x03\x0d"));
            }
            cert->has_eku = TRUE;
            cert->usage_ok = driver && (timestamp || code);
            cert->tsa_only = timestamp && critical && driver && count == 1;
            if (item.value.size || !cert->usage_ok)
                return FALSE;
        } else {
            /* Reject path constraints and delta-only revocation sources even
             * when the issuer used a noncritical encoding. */
            if (critical || ci_equal(oid, CI_LITERAL("\x55\x1d\x1e")) ||
                ci_equal(oid, CI_LITERAL("\x55\x1d\x21")) || ci_equal(oid, CI_LITERAL("\x55\x1d\x24")) ||
                ci_equal(oid, CI_LITERAL("\x55\x1d\x36")) || ci_equal(oid, CI_LITERAL("\x55\x1d\x2e")))
                return FALSE;
            continue;
        }
        if (seen & bit)
            return FALSE;
        seen |= bit;
    }
    return TRUE;
}

static BOOLEAN parse_cert(CI_ITEM whole, CI_BYTES required, BOOLEAN timestamp, CI_CERT *cert)
{
    *cert = (CI_CERT){.whole = whole, .path_limit = MAX_DEPTH};
    CI_BYTES body = whole.value;
    if (!ci_take(&body, 0x30, &cert->tbs) || !ci_take(&body, 0x30, &cert->algorithm) ||
        !ci_take(&body, 3, &cert->signature) || body.size)
        return FALSE;
    CI_BYTES tbs = cert->tbs.value;
    CI_ITEM version, alg, validity, wrapper, ext;
    if (!ci_take(&tbs, 0xa0, &version) || !ci_equal(version.value, CI_LITERAL("\x02\x01\x02")) ||
        !ci_take(&tbs, 2, &cert->serial) || !serial_valid(cert->serial.value) || !ci_take(&tbs, 0x30, &alg) ||
        !ci_equal(alg.encoded, cert->algorithm.encoded) || !ci_take(&tbs, 0x30, &cert->issuer) ||
        !ci_take(&tbs, 0x30, &validity) || !CiReadTime(&validity.value, &cert->start) ||
        !CiReadTime(&validity.value, &cert->end) || validity.value.size ||
        !ci_take(&tbs, 0x30, &cert->subject) || !ci_take(&tbs, 0x30, &cert->key) ||
        !ci_take(&tbs, 0xa3, &wrapper) || tbs.size || !ci_take(&wrapper.value, 0x30, &ext) || wrapper.value.size)
        return FALSE;
    return extensions(ext.value, cert, required, timestamp);
}

static BOOLEAN signed_by(CI_IMAGE *im, CI_ITEM tbs, CI_ITEM algorithm, CI_ITEM signature, const CI_CERT *issuer)
{
    const MimeHashAlg *alg = CiAlgorithm(algorithm, TRUE);
    if (!alg || signature.value.size < 2 || signature.value.bytes[0] || im->rsa_checks >= 128)
        return FALSE;
    im->rsa_checks++;
    UCHAR digest[MIME_HASH_MAX_DIGEST];
    mime_hash(alg, tbs.encoded.bytes, tbs.encoded.size, digest);
    return CiVerifySignature(issuer->key, alg, digest,
                             (CI_BYTES){signature.value.bytes + 1, signature.value.size - 1});
}

/* RFC 5280 complete, direct CRLs only. The policy owner supplies the current
 * set. SignedData's optional unsigned CRL set cannot suppress revocations.
 * An unsupported entry/partition/delta cannot establish good status. */
static BOOLEAN revocation(CI_IMAGE *im, const CI_CERT *cert, const CI_CERT *issuer, LONG64 *until)
{
    BOOLEAN good = FALSE;
    for (ULONG i = 0; i < im->rule->crl_count; i++) {
        CI_BYTES bytes = im->rule->crls[i];
        CI_ITEM crl, tbs, outer_alg, sig, version, alg, name, revoked, ext, seq;
        if (!bytes.bytes || bytes.size > (16u << 20) || !ci_take(&bytes, 0x30, &crl) || bytes.size ||
            !ci_take(&crl.value, 0x30, &tbs) || !ci_take(&crl.value, 0x30, &outer_alg) ||
            !ci_take(&crl.value, 3, &sig) || crl.value.size)
            return FALSE;
        CI_BYTES body = tbs.value;
        if (ci_take(&body, 2, &version) && !ci_equal(version.value, CI_LITERAL("\x01")))
            return FALSE;
        if (!ci_take(&body, 0x30, &alg) || !ci_take(&body, 0x30, &name))
            return FALSE;
        if (!ci_equal(name.encoded, issuer->subject.encoded))
            continue;
        LONG64 start, end;
        if (!ci_equal(alg.encoded, outer_alg.encoded) || !signed_by(im, tbs, alg, sig, issuer) ||
            !CiReadTime(&body, &start) || !CiReadTime(&body, &end) || im->now < start || im->now >= end ||
            start < issuer->start || start >= issuer->end)
            return FALSE;
        /* A CRL issued after expiration can omit retired serials. Only a
         * signed expiredCertsOnCRL retention boundary can extend coverage. */
        BOOLEAN covered = start < cert->end;
        BOOLEAN listed = FALSE;
        if (ci_take(&body, 0x30, &revoked)) {
            CI_ITEM entry, serial;
            while (revoked.value.size) {
                LONG64 date;
                if (!ci_take(&revoked.value, 0x30, &entry) || !ci_take(&entry.value, 2, &serial) ||
                    !serial_valid(serial.value) || !CiReadTime(&entry.value, &date))
                    return FALSE;
                listed |= ci_equal(serial.value, cert->serial.value);
                if (entry.value.size) {
                    if (!ci_take(&entry.value, 0x30, &seq) || entry.value.size)
                        return FALSE;
                    while (seq.value.size) {
                        CI_BYTES oid, v;
                        BOOLEAN critical;
                        if (!extension(&seq.value, &oid, &critical, &v) || critical ||
                            ci_equal(oid, CI_LITERAL("\x55\x1d\x1d"))) /* indirect CRL entry */
                            return FALSE;
                    }
                }
            }
        }
        if (ci_take(&body, 0xa0, &ext)) {
            if (!ci_take(&ext.value, 0x30, &seq) || ext.value.size)
                return FALSE;
            while (seq.value.size) {
                CI_BYTES oid, v;
                BOOLEAN critical;
                if (!extension(&seq.value, &oid, &critical, &v) || critical ||
                    ci_equal(oid, CI_LITERAL("\x55\x1d\x1b")) || ci_equal(oid, CI_LITERAL("\x55\x1d\x1c")) ||
                    ci_equal(oid, CI_LITERAL("\x55\x1d\x2e")))
                    return FALSE;
                if (ci_equal(oid, CI_LITERAL("\x55\x1d\x3c"))) {
                    LONG64 retained;
                    if (!v.size || v.bytes[0] != 0x18 || !CiReadTime(&v, &retained) || v.size)
                        return FALSE;
                    covered |= retained <= cert->start;
                }
            }
        }
        if (body.size)
            return FALSE;
        if (listed) {
            im->failure = CI_CERT_REVOKED;
            return FALSE;
        }
        if (!covered)
            return FALSE;
        if (end < *until)
            *until = end;
        good = TRUE;
    }
    return good;
}

static CI_BYTES common_name(CI_ITEM name, UCHAR *tag)
{
    CI_ITEM rdn, attr, value;
    while (ci_take(&name.value, 0x31, &rdn)) {
        while (ci_take(&rdn.value, 0x30, &attr)) {
            if (ci_oid(&attr.value, CI_LITERAL("\x55\x04\x03")) && attr.value.size &&
                ci_take(&attr.value, attr.value.bytes[0], &value) && !attr.value.size && value.value.size <= 65535) {
                *tag = value.encoded.bytes[0];
                return value.value;
            }
        }
    }
    return (CI_BYTES){};
}

static BOOLEAN report_path(CI_IMAGE *im, const CI_CERT *chain[], ULONG count)
{
    if (!im->report)
        return TRUE;
    CI_MEMBER_INPUT members[MAX_DEPTH + 1] = {};
    for (ULONG i = 0; i < count; i++) {
        const CI_CERT *c = chain[i];
        CI_MEMBER_INPUT *m = &members[i];
        m->der = c->whole.encoded;
        m->key = c->key.encoded;
        m->tbs = c->tbs.encoded;
        m->alg = CiAlgorithm(c->algorithm, TRUE);
        m->subject_cn = common_name(c->subject, &m->subject_tag);
        m->issuer_cn = common_name(c->issuer, &m->issuer_tag);
    }
    CI_CHAIN *result = CiBuildChain(members, count, chain[0]->purposes, im->rule->root_policy);
    if (!result)
        return FALSE;
    *im->report = (CI_REPORT){.size = sizeof(CI_REPORT), .flags = im->rule->policy_flags, .chain = result,
                              .not_before = chain[0]->start, .not_after = chain[0]->end};
    return TRUE;
}

static BOOLEAN path(CI_IMAGE *im, const CI_CERT *certs, ULONG count, const CI_CERT *child, ULONG used,
                    ULONG depth, LONG64 until, const CI_CERT *chain[])
{
    if (depth >= MAX_DEPTH || im->rsa_checks >= 128)
        return FALSE;
    chain[depth] = child;
    /* Slot zero is exclusively the trusted DER, never an embedded root. */
    for (ULONG i = 0; i < count; i++) {
        const CI_CERT *ca = &certs[i];
        if ((used & (1u << i)) || !ca->ca || (ca->key_usage & 6) != 6 || depth > ca->path_limit ||
            ca->start > im->cert_time || im->cert_time >= ca->end || (ca->lifetime_signing && im->now >= ca->end) ||
            !ci_equal(ca->subject.encoded, child->issuer.encoded) ||
            !signed_by(im, child->tbs, child->algorithm, child->signature, ca))
            continue;
        LONG64 end = (im->cert_time == im->now || ca->lifetime_signing) && ca->end < until ? ca->end : until;
        if (!i) {
            chain[depth + 1] = ca;
            ULONG j;
            for (j = 0; j <= depth; j++) {
                if (!revocation(im, chain[j], chain[j + 1], &end)) {
                    if (im->failure != CI_CERT_REVOKED)
                        im->failure = CI_REVOCATION_OFFLINE;
                    break;
                }
            }
            if (j <= depth)
                continue;
            if (!report_path(im, chain, depth + 2))
                return FALSE;
            im->until = end;
            return TRUE;
        }
        if (path(im, certs, count, ca, used | (1u << i), depth + 1, end, chain))
            return TRUE;
    }
    return FALSE;
}

BOOLEAN CiVerifyPublisher(CI_IMAGE *im, CI_BYTES list, CI_ITEM issuer, CI_ITEM serial,
                          const MimeHashAlg *alg, const UCHAR *digest, CI_BYTES signature)
{
    CI_BYTES anchor = im->rule->root;
    CI_ITEM whole;
    if (!ci_take(&anchor, 0x30, &whole) || anchor.size)
        return FALSE;
    CI_CERT *certs = ExAllocatePool2(POOL_FLAG_PAGED, MAX_CERTS * sizeof(*certs), KI_TAG('C','i','C','t'));
    if (!certs)
        return FALSE;
    BOOLEAN ok = FALSE;
    ULONG count = 1, parsed = 0;
    if (!parse_cert(whole, im->rule->required_eku, im->timestamp_signer, &certs[0]))
        goto done;
    while (list.size) {
        if (++parsed >= MAX_CERTS || !ci_take(&list, 0x30, &whole))
            goto done;
        if (parse_cert(whole, im->rule->required_eku, im->timestamp_signer, &certs[count]))
            count++;
    }
    for (ULONG i = 1; i < count && !ok; i++) {
        CI_CERT *leaf = &certs[i];
        if (leaf->ca || !(leaf->key_usage & 0x80) || !leaf->has_eku || !leaf->usage_ok ||
            (im->timestamp_signer && !leaf->tsa_only) || im->cert_time < leaf->start ||
            im->cert_time >= leaf->end || (leaf->lifetime_signing && im->now >= leaf->end) ||
            !ci_equal(leaf->issuer.encoded, issuer.encoded) ||
            !ci_equal(leaf->serial.value, serial.value))
            continue;
        UCHAR pin[32];
        mime_hash(&mime_sha256, leaf->whole.encoded.bytes, leaf->whole.encoded.size, pin);
        if (!memcmp(pin, im->rule->publisher, sizeof(pin)) && im->rsa_checks < 128) {
            const CI_CERT *chain[MAX_DEPTH + 1];
            im->rsa_checks++;
            ok = CiVerifySignature(leaf->key, alg, digest, signature) &&
                 path(im, certs, count, leaf, 1u << i, 0,
                      im->cert_time == im->now || leaf->lifetime_signing ? leaf->end : 0x7fffffffffffffffLL, chain);
            if (ok)
                mime_hash(&mime_sha256, leaf->tbs.encoded.bytes, leaf->tbs.encoded.size, im->signer_tbs_sha256);
        }
    }
done:
    ExFreePool(certs);
    return ok;
}
