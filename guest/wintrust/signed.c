#include "trust_private.h"
#include <crypto/crypto.h>
#include <crypto/authenticode.h>

static constexpr BYTE oid_signed[] = {0x2a,0x86,0x48,0x86,0xf7,0x0d,1,7,2};
static constexpr BYTE oid_indirect[] = {0x2b,6,1,4,1,0x82,0x37,2,1,4};
static constexpr BYTE oid_pe[] = {0x2b,6,1,4,1,0x82,0x37,2,1,15};
static constexpr BYTE oid_cab[] = {0x2b,6,1,4,1,0x82,0x37,2,1,25};
static constexpr BYTE oid_cab_enhanced[] = {0x2b,6,1,4,1,0x82,0x37,2,1,28};
static constexpr BYTE oid_sip_info[] = {0x2b,6,1,4,1,0x82,0x37,2,1,30};
/* the content type of a catalog's signed data, and the class of its member data. */
static constexpr BYTE oid_cat_indirect[] = {0x2b,6,1,4,1,0x82,0x37,0x0a,1};
static constexpr BYTE oid_catalog[] = {0x2b,6,1,4,1,0x82,0x37,0x0c,1,1};
static constexpr BYTE oid_counter[] = {0x2a,0x86,0x48,0x86,0xf7,0x0d,1,9,6};
static constexpr BYTE oid_nested_sig[] = {0x2b,6,1,4,1,0x82,0x37,2,4,1};
static constexpr BYTE oid_token[] = {0x2b,6,1,4,1,0x82,0x37,3,3,1};
static constexpr BYTE oid_token_info[] = {0x2a,0x86,0x48,0x86,0xf7,0x0d,1,9,0x10,1,4};
static constexpr BYTE oid_time[] = {0x2a,0x86,0x48,0x86,0xf7,0x0d,1,9,5};
static constexpr BYTE oid_rsa_sha1[] = {0x2a,0x86,0x48,0x86,0xf7,0x0d,1,1,5};
static constexpr BYTE oid_rsa_sha256[] = {0x2a,0x86,0x48,0x86,0xf7,0x0d,1,1,11};
static constexpr BYTE oid_rsa_sha384[] = {0x2a,0x86,0x48,0x86,0xf7,0x0d,1,1,12};
static constexpr BYTE oid_rsa_sha512[] = {0x2a,0x86,0x48,0x86,0xf7,0x0d,1,1,13};
static constexpr BYTE oid_sha256[] = {0x60,0x86,0x48,1,0x65,3,4,2,1};
static constexpr BYTE oid_sha384[] = {0x60,0x86,0x48,1,0x65,3,4,2,2};
static constexpr BYTE oid_sha512[] = {0x60,0x86,0x48,1,0x65,3,4,2,3};
static constexpr BYTE oid_sha1[] = {0x2b,0x0e,3,2,0x1a};
static constexpr BYTE oid_rsa[] = {0x2a,0x86,0x48,0x86,0xf7,0x0d,1,1,1};
static constexpr BYTE oid_type[] = {0x2a,0x86,0x48,0x86,0xf7,0x0d,1,9,3};
static constexpr BYTE oid_digest[] = {0x2a,0x86,0x48,0x86,0xf7,0x0d,1,9,4};

BOOL WtTake(WT_BYTES *input, BYTE tag, WT_DER *item)
{
    if (input->size < 2 || input->data[0] != tag)
        return FALSE;
    DWORD header = 2, size = input->data[1];
    if (size & 0x80) {
        DWORD n = size & 0x7f;
        if (!n || n > 4 || n > input->size - 2 || !input->data[2])
            return FALSE;
        size = 0;
        for (DWORD i = 0; i < n; i++)
            size = (size << 8) | input->data[2 + i];
        if (size < 128)
            return FALSE;
        header += n;
    }
    if (size > input->size - header)
        return FALSE;
    *item = (WT_DER){{input->data, header + size}, {input->data + header, size}, tag};
    input->data += header + size;
    input->size -= header + size;
    return TRUE;
}

BOOL WtOid(WT_DER item, const BYTE *value, DWORD size)
{
    return item.tag == 6 && item.value.size == size && !memcmp(item.value.data, value, size);
}

static BOOL take_oid(WT_BYTES *input, const BYTE *value, DWORD size)
{
    WT_DER oid;
    return WtTake(input, 6, &oid) && WtOid(oid, value, size);
}

/* takes an object identifier that is one of two, which one were the first that matches. the input only moves for a match. */
static BOOL take_oid_pair(WT_BYTES *input, const BYTE *first, DWORD first_size, const BYTE *second, DWORD second_size)
{
    WT_BYTES probe = *input;
    WT_DER oid;
    if (WtTake(&probe, 6, &oid) && WtOid(oid, first, first_size)) {
        *input = probe;
        return TRUE;
    }
    return take_oid(input, second, second_size);
}

static ALG_ID algorithm(WT_DER sequence)
{
    WT_BYTES input = sequence.value;
    WT_DER oid, null;
    if (!WtTake(&input, 6, &oid) || (input.size && (!WtTake(&input, 5, &null) || null.value.size)) || input.size)
        return 0;
    if (WtOid(oid, oid_sha256, sizeof(oid_sha256)))
        return CALG_SHA_256;
    if (WtOid(oid, oid_sha384, sizeof(oid_sha384)))
        return CALG_SHA_384;
    if (WtOid(oid, oid_sha512, sizeof(oid_sha512)))
        return CALG_SHA_512;
    if (WtOid(oid, oid_sha1, sizeof(oid_sha1)))
        return CALG_SHA1;
    return 0;
}

static BOOL hash_matches(ALG_ID alg, WT_BYTES data, WT_BYTES expected)
{
    BYTE hash[64];
    DWORD length = sizeof(hash);
    return CryptHashCertificate(0, alg, 0, data.data, data.size, hash, &length) &&
           length == expected.size && !memcmp(hash, expected.data, length);
}

/* the digest of the image is taken over views of the file, so that a file larger than the address space is no problem. */
#define VIEW_SIZE 0x1000000

static const MimeHashAlg *crypto_hash(ALG_ID alg)
{
    switch (alg) {
    case CALG_SHA1:
        return &mime_sha1;
    case CALG_SHA_256:
        return &mime_sha256;
    case CALG_SHA_384:
        return &mime_sha384;
    case CALG_SHA_512:
        return &mime_sha512;
    }
    return nullptr;
}

static BOOL hash_range(const MimeHashAlg *alg, MimeHashCtx *ctx, HANDLE mapping, DWORD start, DWORD end)
{
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    while (start < end) {
        DWORD base = start & ~(info.dwAllocationGranularity - 1);
        DWORD stop = end - base > VIEW_SIZE ? base + VIEW_SIZE : end;
        const BYTE *view = MapViewOfFile(mapping, FILE_MAP_READ, 0, base, stop - base);
        if (!view)
            return FALSE;
        alg->update(ctx, view + (start - base), stop - start);
        UnmapViewOfFile(view);
        start = stop;
    }
    return TRUE;
}

/* the file without the checksum, the certificate directory entry and the certificates. */
static BOOL image_digest_matches(ALG_ID id, const WT_SUBJECT *subject, WT_BYTES expected)
{
    const MimeHashAlg *alg = crypto_hash(id);
    if (!alg || alg->digest_size != expected.size)
        return FALSE;
    MimeHashCtx ctx;
    BYTE hash[64];
    MimePeHashSpan spans[3];
    if (!mime_pe_hash_spans(subject->checksum, subject->directory, subject->certificate, spans))
        return FALSE;
    alg->init(&ctx);
    for (DWORD i = 0; i < 3; i++)
        if (!hash_range(alg, &ctx, subject->mapping, spans[i].begin, spans[i].end))
            return FALSE;
    alg->final(&ctx, hash);
    return !memcmp(hash, expected.data, expected.size);
}

static LONG file_digest(WT_DER content, const WT_SUBJECT *subject)
{
    WT_BYTES input = content.value;
    WT_DER data, digest, alg, hash;
    if (subject->catalog) {
        /*
         * a catalog's content is not the two elements of a file signed by its publisher: the member class and the tag
         * of the member come first, then the time and the id of the list, then the hashes of the members. the list is
         * what the signature covers, and the signer checks that digest.
         */
        WT_DER type, tag;
        if (!WtTake(&input, 0x30, &data) || !WtTake(&data.value, 6, &type) ||
            !WtOid(type, oid_catalog, sizeof(oid_catalog)) || !WtTake(&input, 4, &tag))
            return TRUST_E_SUBJECT_FORM_UNKNOWN;
        return 0;
    }
    if (!WtTake(&input, 0x30, &data) || !WtTake(&input, 0x30, &digest) || input.size)
        return TRUST_E_SUBJECT_FORM_UNKNOWN;
    BOOL cabinet = subject->digest_input != nullptr;
    if (subject->p7x) {
        /* what is signed is the digest header of the package, which starts with its marker. */
        WT_BYTES header = data.value;
        WT_DER type;
        if (!WtTake(&header, 6, &type) || !WtOid(type, oid_sip_info, sizeof(oid_sip_info)))
            return TRUST_E_SUBJECT_FORM_UNKNOWN;
        if (!WtTake(&digest.value, 0x30, &alg) || !WtTake(&digest.value, 4, &hash) || digest.value.size)
            return TRUST_E_SUBJECT_FORM_UNKNOWN;
        if (hash.value.size < 4 || memcmp(hash.value.data, "APPX", 4))
            return TRUST_E_SUBJECT_FORM_UNKNOWN;
        return algorithm(alg) ? 0 : NTE_BAD_ALGID;
    }
    /* the second cabinet content format includes additional digests in its link; these are not checked. */
    WT_BYTES probe = data.value;
    if (subject->installer ? !take_oid(&probe, oid_sip_info, sizeof(oid_sip_info))
        : cabinet ? !take_oid(&probe, oid_cab, sizeof(oid_cab)) &&
                      !(probe = data.value, take_oid(&probe, oid_cab_enhanced, sizeof(oid_cab_enhanced)))
                : !take_oid(&data.value, oid_pe, sizeof(oid_pe)))
        return TRUST_E_SUBJECT_FORM_UNKNOWN;
    if (!WtTake(&digest.value, 0x30, &alg) || !WtTake(&digest.value, 4, &hash) || digest.value.size)
        return TRUST_E_SUBJECT_FORM_UNKNOWN;
    ALG_ID id = algorithm(alg);
    if (!id)
        return NTE_BAD_ALGID;
    if (cabinet)
        return hash_matches(id, (WT_BYTES){subject->digest_input, subject->digest_size}, hash.value) ? 0 :
               TRUST_E_BAD_DIGEST;
    return image_digest_matches(id, subject, hash.value) ? 0 : TRUST_E_BAD_DIGEST;
}

static DWORD header(BYTE *out, BYTE tag, DWORD length)
{
    out[0] = tag;
    if (length < 128) {
        out[1] = (BYTE)length;
        return 2;
    }
    DWORD n = 1;
    while (n < 4 && (length >> (n * 8)))
        n++;
    out[1] = (BYTE)(0x80 | n);
    for (DWORD i = 0; i < n; i++)
        out[2 + i] = (BYTE)(length >> (8 * (n - 1 - i)));
    return 2 + n;
}

static LONG signature(WT_DER attributes, WT_DER encrypted, ALG_ID alg, PCCERT_CONTEXT cert)
{
    /* crypt32's signed-blob verifier accepts the same RSA digest signature. */
    BYTE identifier[] = {0x30,0x0d,6,9,0x2a,0x86,0x48,0x86,0xf7,0x0d,1,1,11,5,0};
    if (alg == CALG_SHA1)
        identifier[12] = 5;
    else if (alg == CALG_SHA_384)
        identifier[12] = 12;
    else if (alg == CALG_SHA_512)
        identifier[12] = 13;
    if (encrypted.value.size > 8192 || attributes.encoded.size > 65536)
        return TRUST_E_SUBJECT_FORM_UNKNOWN;
    BYTE *blob = LocalAlloc(LMEM_FIXED, attributes.encoded.size + encrypted.value.size + 64);
    if (!blob)
        return E_OUTOFMEMORY;
    BYTE temporary[6];
    DWORD bit_header = header(temporary, 3, encrypted.value.size + 1);
    DWORD content_size = attributes.encoded.size + sizeof(identifier) + bit_header + 1 + encrypted.value.size;
    DWORD at = header(blob, 0x30, content_size);
    memcpy(blob + at, attributes.encoded.data, attributes.encoded.size);
    blob[at] = 0x31;
    at += attributes.encoded.size;
    memcpy(blob + at, identifier, sizeof(identifier));
    at += sizeof(identifier);
    memcpy(blob + at, temporary, bit_header);
    at += bit_header;
    blob[at++] = 0;
    memcpy(blob + at, encrypted.value.data, encrypted.value.size);
    at += encrypted.value.size;
    BOOL ok = CryptVerifyCertificateSignature(0, X509_ASN_ENCODING, blob, at, &cert->pCertInfo->SubjectPublicKeyInfo);
    LONG error = ok ? 0 : TRUST_E_CERT_SIGNATURE;
    LocalFree(blob);
    return error;
}

/* finds the certificate by issuer and serial number, encoded big-endian without leading zeros. */
static PCCERT_CONTEXT find_cert(HCERTSTORE store, WT_DER issuer, WT_DER serial)
{
    CERT_NAME_BLOB name = {issuer.encoded.size, (BYTE *)issuer.encoded.data};
    while (serial.value.size > 1 && !serial.value.data[0]) {
        serial.value.data++;
        serial.value.size--;
    }
    PCCERT_CONTEXT cert = nullptr;
    while ((cert = CertEnumCertificatesInStore(store, cert))) {
        CRYPT_INTEGER_BLOB number = cert->pCertInfo->SerialNumber;
        while (number.cbData > 1 && !number.pbData[number.cbData - 1])
            number.cbData--;
        if (number.cbData != serial.value.size ||
            !CertCompareCertificateName(X509_ASN_ENCODING, &name, &cert->pCertInfo->Issuer))
            continue;
        DWORD i;
        for (i = 0; i < number.cbData; i++)
            if (number.pbData[i] != serial.value.data[number.cbData - 1 - i])
                break;
        if (i == number.cbData)
            return cert;
    }
    return nullptr;
}

/* RSA signatures may identify the key alone or the key and digest together. */
static BOOL rsa_algorithm(WT_DER sequence, ALG_ID alg)
{
    WT_BYTES input = sequence.value;
    WT_DER oid, null;
    if (!WtTake(&input, 6, &oid) || (input.size && (!WtTake(&input, 5, &null) || null.value.size)) || input.size)
        return FALSE;
    return WtOid(oid, oid_rsa, sizeof(oid_rsa)) ||
           (alg == CALG_SHA1 && WtOid(oid, oid_rsa_sha1, sizeof(oid_rsa_sha1))) ||
           (alg == CALG_SHA_256 && WtOid(oid, oid_rsa_sha256, sizeof(oid_rsa_sha256))) ||
           (alg == CALG_SHA_384 && WtOid(oid, oid_rsa_sha384, sizeof(oid_rsa_sha384))) ||
           (alg == CALG_SHA_512 && WtOid(oid, oid_rsa_sha512, sizeof(oid_rsa_sha512)));
}

static BOOL two_digits(const BYTE *text, DWORD *value)
{
    if (text[0] < '0' || text[0] > '9' || text[1] < '0' || text[1] > '9')
        return FALSE;
    *value = (text[0] - '0') * 10 + (text[1] - '0');
    return TRUE;
}

/* converts UTCTime or GeneralizedTime ending in Z to file time. */
static BOOL asn_time(WT_DER time, FILETIME *out)
{
    const BYTE *t = time.value.data;
    DWORD v[5], size = time.value.size;
    SYSTEMTIME st = {};
    /* time stamp services give GeneralizedTime with a fraction of a second, which is dropped. */
    if (time.tag == 0x18 && size > 16 && t[14] == '.' && t[size - 1] == 'Z') {
        for (DWORD i = 15; i < size - 1; i++)
            if (t[i] < '0' || t[i] > '9')
                return FALSE;
        BYTE whole[15];
        memcpy(whole, t, 14);
        whole[14] = 'Z';
        time.value = (WT_BYTES){whole, 15};
        return asn_time(time, out);
    }
    if (time.tag == 0x17 && (size == 13 || size == 11)) {
        DWORD year;
        if (!two_digits(t, &year))
            return FALSE;
        st.wYear = (WORD)(year >= 50 ? 1900 + year : 2000 + year);
        t += 2;
        size -= 2;
    } else if (time.tag == 0x18 && (size == 15 || size == 13)) {
        DWORD high, low;
        if (!two_digits(t, &high) || !two_digits(t + 2, &low))
            return FALSE;
        st.wYear = (WORD)(high * 100 + low);
        t += 4;
        size -= 4;
    } else
        return FALSE;
    /* month, day, hour and minute, then the seconds when there are some, then the Z. */
    DWORD count = size == 11 ? 5 : 4;
    if (size != (count == 5 ? 11 : 9) || t[size - 1] != 'Z')
        return FALSE;
    for (DWORD i = 0; i < count; i++)
        if (!two_digits(t + i * 2, &v[i]))
            return FALSE;
    st.wMonth = (WORD)v[0];
    st.wDay = (WORD)v[1];
    st.wHour = (WORD)v[2];
    st.wMinute = (WORD)v[3];
    st.wSecond = count == 5 ? (WORD)v[4] : 0;
    return SystemTimeToFileTime(&st, out);
}

/*
 * the signer of a time stamp signs attributes holding the digest of what it stamped: the signer's signature for a
 * countersignature, the token info for an RFC 3161 token. a countersignature also signs the time. the signer's
 * certificate must chain to a root trusted at that time.
 */
static BOOL stamp_signer(WT_DER info, WT_BYTES digested, HCERTSTORE store, FILETIME *when, BOOL signed_time)
{
    WT_BYTES input = info.value;
    WT_DER version, sid, issuer, serial, digest_alg, signed_attrs, sign_alg, encrypted, junk;
    if (!WtTake(&input, 2, &version) || version.value.size != 1 || version.value.data[0] != 1 ||
        !WtTake(&input, 0x30, &sid) || !WtTake(&sid.value, 0x30, &issuer) || !WtTake(&sid.value, 2, &serial) ||
        sid.value.size || !serial.value.size ||
        !WtTake(&input, 0x30, &digest_alg) || !WtTake(&input, 0xa0, &signed_attrs) ||
        !WtTake(&input, 0x30, &sign_alg) || !WtTake(&input, 4, &encrypted) ||
        (input.size && !WtTake(&input, 0xa1, &junk)) || input.size)
        return FALSE;
    ALG_ID alg = algorithm(digest_alg);
    if (!alg || !rsa_algorithm(sign_alg, alg))
        return FALSE;
    BOOL have_time = !signed_time, have_digest = FALSE;
    WT_BYTES list = signed_attrs.value;
    while (list.size) {
        WT_DER item, item_oid, item_values, value;
        if (!WtTake(&list, 0x30, &item) || !WtTake(&item.value, 6, &item_oid) ||
            !WtTake(&item.value, 0x31, &item_values) || item.value.size)
            return FALSE;
        if (signed_time && WtOid(item_oid, oid_time, sizeof(oid_time))) {
            if (have_time ||
                (!WtTake(&item_values.value, 0x17, &value) && !WtTake(&item_values.value, 0x18, &value)) ||
                item_values.value.size || !asn_time(value, when))
                return FALSE;
            have_time = TRUE;
        } else if (WtOid(item_oid, oid_digest, sizeof(oid_digest))) {
            if (have_digest || !WtTake(&item_values.value, 4, &value) || item_values.value.size ||
                !hash_matches(alg, digested, value.value))
                return FALSE;
            have_digest = TRUE;
        }
    }
    if (!have_time || !have_digest)
        return FALSE;
    PCCERT_CONTEXT cert = find_cert(store, issuer, serial);
    if (!cert)
        return FALSE;
    BOOL ok = signature(signed_attrs, encrypted, alg, cert) == 0;
    if (ok) {
        CERT_CHAIN_PARA para = {};
        para.cbSize = sizeof(para);
        PCCERT_CHAIN_CONTEXT chain = nullptr;
        ok = CertGetCertificateChain(nullptr, cert, when, store, &para, 0, nullptr, &chain);
        if (ok) {
            CERT_CHAIN_POLICY_PARA policy = {sizeof(policy)};
            CERT_CHAIN_POLICY_STATUS status = {sizeof(status)};
            ok = CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_BASE, chain, &policy, &status) &&
                 !status.dwError;
            CertFreeCertificateChain(chain);
        }
    }
    CertFreeCertificateContext(cert);
    return ok;
}

/*
 * an RFC 3161 token is signed data whose content is the token info: a policy, the imprint of the stamped signature
 * and the time. its certificates join the store to find the service's.
 */
static BOOL token_time(WT_DER value, WT_DER stamped, HCERTSTORE store, FILETIME *when)
{
    WT_DER envelope, wrapper, data, version, algorithms, content_info, content_wrapper, content, certs, signers, one;
    WT_BYTES input = value.value;
    if (!WtTake(&input, 0x30, &envelope) || input.size || !take_oid(&envelope.value, oid_signed, sizeof(oid_signed)) ||
        !WtTake(&envelope.value, 0xa0, &wrapper) || envelope.value.size || !WtTake(&wrapper.value, 0x30, &data) ||
        wrapper.value.size || !WtTake(&data.value, 2, &version) || !WtTake(&data.value, 0x31, &algorithms) ||
        !WtTake(&data.value, 0x30, &content_info) ||
        !take_oid(&content_info.value, oid_token_info, sizeof(oid_token_info)) ||
        !WtTake(&content_info.value, 0xa0, &content_wrapper) || content_info.value.size ||
        !WtTake(&content_wrapper.value, 4, &content) || content_wrapper.value.size)
        return FALSE;
    /* the certificates may be followed by other choices, such as attribute certificates, which are skipped. */
    if (WtTake(&data.value, 0xa0, &certs)) {
        for (DWORD count = 0; certs.value.size; count++) {
            WT_DER cert;
            if (count == 64 || !WtTake(&certs.value, certs.value.data[0], &cert) ||
                (cert.tag == 0x30 &&
                 !CertAddEncodedCertificateToStore(store, X509_ASN_ENCODING, cert.encoded.data, cert.encoded.size,
                                                   CERT_STORE_ADD_USE_EXISTING, nullptr)))
                return FALSE;
        }
    }
    WT_DER crls;
    WtTake(&data.value, 0xa1, &crls);
    if (!WtTake(&data.value, 0x31, &signers) || data.value.size || !WtTake(&signers.value, 0x30, &one) ||
        signers.value.size)
        return FALSE;
    WT_DER info, info_version, policy, imprint, imprint_alg, hashed, serial, time;
    WT_BYTES token = content.value;
    if (!WtTake(&token, 0x30, &info) || token.size || !WtTake(&info.value, 2, &info_version) ||
        !WtTake(&info.value, 6, &policy) || !WtTake(&info.value, 0x30, &imprint) ||
        !WtTake(&imprint.value, 0x30, &imprint_alg) || !WtTake(&imprint.value, 4, &hashed) || imprint.value.size ||
        !WtTake(&info.value, 2, &serial) || !WtTake(&info.value, 0x18, &time))
        return FALSE;
    ALG_ID alg = algorithm(imprint_alg);
    return alg && hash_matches(alg, stamped.value, hashed.value) && asn_time(time, when) &&
           stamp_signer(one, content.value, store, when, FALSE);
}

/* the time of a countersignature or of an RFC 3161 token, when it is valid. */
static BOOL stamp_time(WT_DER attributes, WT_DER stamped, HCERTSTORE store, FILETIME *when)
{
    WT_BYTES attrs = attributes.value;
    while (attrs.size) {
        WT_DER attribute, oid, values, info;
        if (!WtTake(&attrs, 0x30, &attribute) || !WtTake(&attribute.value, 6, &oid) ||
            !WtTake(&attribute.value, 0x31, &values) || attribute.value.size)
            return FALSE;
        if (WtOid(oid, oid_counter, sizeof(oid_counter))) {
            if (!WtTake(&values.value, 0x30, &info) || values.value.size)
                return FALSE;
            return stamp_signer(info, stamped.value, store, when, TRUE);
        }
        if (WtOid(oid, oid_token, sizeof(oid_token)))
            return token_time(values, stamped, store, when);
    }
    return FALSE;
}

#define CRYPT_E_NO_REVOCATION_CHECK_ ((LONG)0x80092012)
#define CRYPT_E_REVOCATION_OFFLINE_ ((LONG)0x80092013)
#define WTPF_OFFLINEOK_IND 0x00000400
#define WTPF_OFFLINEOK_COM 0x00000800
#define WTPF_DEFAULT_STATE 0x00023c00

/*
 * software publishing policy decides whether an unreachable revocation server fails verification. the fresh-install
 * default allows this for both publisher kinds.
 */
static BOOL offline_revocation_allowed(void)
{
    DWORD state = WTPF_DEFAULT_STATE, size = sizeof(state);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\WinTrust\\Trust Providers\\Software Publishing",
                 L"State", RRF_RT_REG_DWORD, nullptr, &state, &size);
    return (state & (WTPF_OFFLINEOK_IND | WTPF_OFFLINEOK_COM)) != 0;
}

static LONG signer(WT_DER encoded, WT_DER content, ALG_ID declared, HCERTSTORE store, const WINTRUST_DATA *options,
                   PCCERT_CHAIN_CONTEXT *kept)
{
    WT_BYTES input = encoded.value;
    WT_DER version, sid, issuer, serial, digest_alg, attributes, sign_alg, encrypted, unsigned_attributes = {};
    if (!WtTake(&input, 2, &version) || version.value.size != 1 || version.value.data[0] != 1 ||
        !WtTake(&input, 0x30, &sid) || !WtTake(&sid.value, 0x30, &issuer) ||
        !WtTake(&sid.value, 2, &serial) || sid.value.size || !serial.value.size ||
        !WtTake(&input, 0x30, &digest_alg) || !WtTake(&input, 0xa0, &attributes) ||
        !WtTake(&input, 0x30, &sign_alg) || !WtTake(&input, 4, &encrypted) ||
        (input.size && !WtTake(&input, 0xa1, &unsigned_attributes)) || input.size)
        return TRUST_E_SUBJECT_FORM_UNKNOWN;
    ALG_ID alg = algorithm(digest_alg);
    if (!alg || alg != declared || !rsa_algorithm(sign_alg, alg))
        return NTE_BAD_ALGID;
    BOOL have_type = FALSE, have_digest = FALSE;
    WT_BYTES attrs = attributes.value;
    while (attrs.size) {
        WT_DER attribute, oid, values, value;
        if (!WtTake(&attrs, 0x30, &attribute) || !WtTake(&attribute.value, 6, &oid) ||
            !WtTake(&attribute.value, 0x31, &values) || attribute.value.size)
            return TRUST_E_SUBJECT_FORM_UNKNOWN;
        if (WtOid(oid, oid_type, sizeof(oid_type))) {
            if (have_type ||
                !take_oid_pair(&values.value, oid_indirect, sizeof(oid_indirect), oid_cat_indirect,
                               sizeof(oid_cat_indirect)) ||
                values.value.size)
                return TRUST_E_SUBJECT_FORM_UNKNOWN;
            have_type = TRUE;
        } else if (WtOid(oid, oid_digest, sizeof(oid_digest))) {
            if (have_digest || !WtTake(&values.value, 4, &value) || values.value.size)
                return TRUST_E_SUBJECT_FORM_UNKNOWN;
            if (!hash_matches(alg, content.value, value.value))
                return TRUST_E_BAD_DIGEST;
            have_digest = TRUE;
        }
    }
    if (!have_type || !have_digest)
        return TRUST_E_SUBJECT_FORM_UNKNOWN;
    PCCERT_CONTEXT cert = find_cert(store, issuer, serial);
    if (!cert)
        return TRUST_E_SUBJECT_NOT_TRUSTED;
    LONG result = signature(attributes, encrypted, alg, cert);
    if (!result) {
        LPSTR usages[] = {szOID_PKIX_KP_CODE_SIGNING};
        CERT_CHAIN_PARA para = {};
        para.cbSize = sizeof(para);
        para.RequestedUsage.Usage.cUsageIdentifier = 1;
        para.RequestedUsage.Usage.rgpszUsageIdentifier = usages;
        /*
         * provider flags only narrow fdwRevocationChecks: no requested check means none, and absent flags mean the
         * whole chain.
         */
        DWORD flags = 0;
        if (options->fdwRevocationChecks == WTD_REVOKE_WHOLECHAIN) {
            if (options->dwProvFlags & WTD_REVOCATION_CHECK_NONE)
                flags = 0;
            else if (options->dwProvFlags & WTD_REVOCATION_CHECK_END_CERT)
                flags = CERT_CHAIN_REVOCATION_CHECK_END_CERT;
            else if (options->dwProvFlags & WTD_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT)
                flags = CERT_CHAIN_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT;
            else
                flags = CERT_CHAIN_REVOCATION_CHECK_CHAIN;
        }
        /* a signature with a valid time stamp is judged as of that time, else as of now. */
        FILETIME stamp;
        BOOL stamped = unsigned_attributes.value.size && stamp_time(unsigned_attributes, encrypted, store, &stamp);
        PCCERT_CHAIN_CONTEXT chain = nullptr;
        if (!CertGetCertificateChain(nullptr, cert, stamped ? &stamp : nullptr, store, &para, flags, nullptr, &chain))
            result = TRUST_E_SUBJECT_NOT_TRUSTED;
        else {
            CERT_CHAIN_POLICY_PARA policy = {sizeof(policy)};
            CERT_CHAIN_POLICY_STATUS status = {sizeof(status)};
            if (!CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_AUTHENTICODE, chain, &policy, &status))
                result = TRUST_E_SUBJECT_NOT_TRUSTED;
            else
                result = status.dwError;
            /* a server that could not be asked about revocation does not make the signature untrustworthy. */
            if ((result == CRYPT_E_REVOCATION_OFFLINE_ || result == CRYPT_E_NO_REVOCATION_CHECK_) &&
                offline_revocation_allowed())
                result = 0;
            /* keeps the certificate chain even when policy rejects verification. */
            if (kept)
                *kept = chain;
            else
                CertFreeCertificateChain(chain);
        }
    }
    CertFreeCertificateContext(cert);
    return result;
}

#define MAX_NESTED_SIGNATURES 16

static BOOL extract_signer_unsigned_attrs(WT_BYTES encoded, WT_DER *out_unsigned)
{
    memset(out_unsigned, 0, sizeof(*out_unsigned));
    WT_DER envelope, wrapper, data, version, algorithms, content_info, certs, crls, signers, one;
    if (!WtTake(&encoded, 0x30, &envelope) || !take_oid(&envelope.value, oid_signed, sizeof(oid_signed)) ||
        !WtTake(&envelope.value, 0xa0, &wrapper) || envelope.value.size ||
        !WtTake(&wrapper.value, 0x30, &data) || wrapper.value.size ||
        !WtTake(&data.value, 2, &version) || !WtTake(&data.value, 0x31, &algorithms) ||
        !WtTake(&data.value, 0x30, &content_info) || !WtTake(&data.value, 0xa0, &certs))
        return FALSE;
    WtTake(&data.value, 0xa1, &crls);
    if (!WtTake(&data.value, 0x31, &signers) || data.value.size || !WtTake(&signers.value, 0x30, &one) ||
        signers.value.size)
        return FALSE;
    WT_BYTES input = one.value;
    WT_DER sver, sid, digest_alg, attributes, sign_alg, encrypted;
    if (!WtTake(&input, 2, &sver) || !WtTake(&input, 0x30, &sid) || !WtTake(&input, 0x30, &digest_alg) ||
        !WtTake(&input, 0xa0, &attributes) || !WtTake(&input, 0x30, &sign_alg) || !WtTake(&input, 4, &encrypted))
        return FALSE;
    if (input.size)
        WtTake(&input, 0xa1, out_unsigned);
    return TRUE;
}

static DWORD collect_nested_signatures(WT_DER unsigned_attrs, WT_BYTES *out_list, DWORD max_count)
{
    DWORD count = 0;
    WT_BYTES attrs = unsigned_attrs.value;
    while (attrs.size) {
        WT_DER attribute, oid, values;
        if (!WtTake(&attrs, 0x30, &attribute) || !WtTake(&attribute.value, 6, &oid) ||
            !WtTake(&attribute.value, 0x31, &values) || attribute.value.size)
            break;
        if (!WtOid(oid, oid_nested_sig, sizeof(oid_nested_sig)))
            continue;
        while (values.value.size) {
            WT_DER nested;
            if (!WtTake(&values.value, 0x30, &nested))
                break;
            if (count < max_count)
                out_list[count] = nested.encoded;
            count++;
        }
    }
    return count;
}

static LONG verify_one_signed_data(WT_BYTES encoded, const WT_SUBJECT *subject, const WINTRUST_DATA *options,
                                   WT_VERIFICATION *verification)
{
    WT_DER envelope, wrapper, data, version, algorithms, content_info, content_wrapper, content, certs, crls, signers, one;
    if (!WtTake(&encoded, 0x30, &envelope))
        return TRUST_E_SUBJECT_FORM_UNKNOWN;
    /* some signers include zero padding in the certificate's declared length. */
    for (DWORD i = 0; i < encoded.size; i++)
        if (encoded.data[i])
            return TRUST_E_SUBJECT_NOT_TRUSTED;
    if (!take_oid(&envelope.value, oid_signed, sizeof(oid_signed)) ||
        !WtTake(&envelope.value, 0xa0, &wrapper) || envelope.value.size ||
        !WtTake(&wrapper.value, 0x30, &data) || wrapper.value.size ||
        !WtTake(&data.value, 2, &version) || version.value.size != 1 || version.value.data[0] != 1 ||
        !WtTake(&data.value, 0x31, &algorithms) ||
        !WtTake(&data.value, 0x30, &content_info) ||
        !take_oid_pair(&content_info.value, oid_indirect, sizeof(oid_indirect), oid_cat_indirect,
                       sizeof(oid_cat_indirect)) ||
        !WtTake(&content_info.value, 0xa0, &content_wrapper) || content_info.value.size ||
        !WtTake(&content_wrapper.value, 0x30, &content) || content_wrapper.value.size ||
        !WtTake(&data.value, 0xa0, &certs))
        return TRUST_E_SUBJECT_FORM_UNKNOWN;
    WtTake(&data.value, 0xa1, &crls);
    if (!WtTake(&data.value, 0x31, &signers) || data.value.size ||
        !WtTake(&signers.value, 0x30, &one) || signers.value.size)
        return TRUST_E_SUBJECT_FORM_UNKNOWN;
    WT_DER digest_algorithm;
    if (!WtTake(&algorithms.value, 0x30, &digest_algorithm) || algorithms.value.size)
        return TRUST_E_SUBJECT_FORM_UNKNOWN;
    ALG_ID declared = algorithm(digest_algorithm);
    if (!declared)
        return NTE_BAD_ALGID;
    LONG result = file_digest(content, subject);
    if (result)
        return result;
    HCERTSTORE store = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);
    if (!store)
        return E_OUTOFMEMORY;
    DWORD count = 0;
    while (certs.value.size) {
        WT_DER cert;
        if (++count > 64 || !WtTake(&certs.value, 0x30, &cert) ||
            !CertAddEncodedCertificateToStore(store, X509_ASN_ENCODING, cert.encoded.data, cert.encoded.size,
                                              CERT_STORE_ADD_ALWAYS, nullptr)) {
            result = TRUST_E_SUBJECT_FORM_UNKNOWN;
            break;
        }
    }
    if (!result)
        result = signer(one, content, declared, store, options, verification ? &verification->chain : nullptr);
    /* Provider certificates refer to this store. Callers can use it to rebuild the chain under their own policy. */
    if (verification && verification->chain)
        verification->store = store;
    else
        CertCloseStore(store, 0);
    return result;
}

LONG WtVerifySignedData(WT_BYTES encoded, const WT_SUBJECT *subject, const WINTRUST_DATA *options,
                        WT_VERIFICATION *verification)
{
    WINTRUST_SIGNATURE_SETTINGS *settings =
        (options && options->cbStruct == sizeof(*options)) ? options->pSignatureSettings : nullptr;
    if (!settings)
        return verify_one_signed_data(encoded, subject, options, verification);

    WT_DER unsigned_attrs;
    WT_BYTES nested[MAX_NESTED_SIGNATURES];
    DWORD nested_count = 0;
    if (extract_signer_unsigned_attrs(encoded, &unsigned_attrs) && unsigned_attrs.value.size)
        nested_count = collect_nested_signatures(unsigned_attrs, nested, MAX_NESTED_SIGNATURES);
    if (settings->dwFlags & WSS_GET_SECONDARY_SIG_COUNT)
        settings->cSecondarySigs = nested_count;

    if (settings->dwFlags & WSS_VERIFY_SPECIFIC) {
        if (settings->dwIndex == 0) {
            LONG result = verify_one_signed_data(encoded, subject, options, verification);
            if (!result)
                settings->dwVerifiedSigIndex = 0;
            return result;
        }
        if (settings->dwIndex > nested_count || settings->dwIndex > MAX_NESTED_SIGNATURES)
            return E_INVALIDARG;
        LONG result = verify_one_signed_data(nested[settings->dwIndex - 1], subject, options, verification);
        if (!result)
            settings->dwVerifiedSigIndex = settings->dwIndex;
        return result;
    }

    LONG result = verify_one_signed_data(encoded, subject, options, verification);
    if (!result) {
        settings->dwVerifiedSigIndex = 0;
        return 0;
    }
    DWORD limit = nested_count < MAX_NESTED_SIGNATURES ? nested_count : MAX_NESTED_SIGNATURES;
    for (DWORD i = 0; i < limit; i++) {
        WT_VERIFICATION alternative = {};
        LONG alt = verify_one_signed_data(nested[i], subject, options, verification ? &alternative : nullptr);
        if (!alt) {
            if (verification) {
                WtFreeVerification(verification);
                *verification = alternative;
            }
            settings->dwVerifiedSigIndex = i + 1;
            return 0;
        }
        WtFreeVerification(&alternative);
    }
    return result;
}
