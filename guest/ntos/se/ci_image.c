#include "ci_private.h"
#include <crypto/authenticode.h>

/* The contiguous raw-section profile used by guest/wintrust/pe.c. Every
 * mapped raw byte must precede the certificate table. The overlay before
 * the table is signed too. All offsets refer to the loader's private copy. */
static BOOLEAN layout(CI_IMAGE *im)
{
    MI_IMAGE_INFO info;
    CI_BYTES file = im->whole;
    if (!NT_SUCCESS(MiParseImageHeaders(file.bytes, file.size, &info)) || info.Machine != MIME_NATIVE_MACHINE)
        return FALSE;
    const IMAGE_DOS_HEADER *dos = (const void *)file.bytes;
    const IMAGE_NT_HEADERS64 *nt = (const void *)(file.bytes + dos->e_lfanew);
    if (dos->e_lfanew < (LONG)sizeof(*dos) || nt->OptionalHeader.NumberOfRvaAndSizes <= 4 ||
        !nt->FileHeader.NumberOfSections || nt->FileHeader.NumberOfSections > 96)
        return FALSE;
    const IMAGE_DATA_DIRECTORY *secdir = &nt->OptionalHeader.DataDirectory[4];
    im->checksum = (const UCHAR *)&nt->OptionalHeader.CheckSum - file.bytes;
    im->directory = (const UCHAR *)secdir - file.bytes;
    BOOLEAN unsigned_pe = !secdir->VirtualAddress && !secdir->Size;
    im->table = unsigned_pe ? file.size : secdir->VirtualAddress;
    const IMAGE_SECTION_HEADER *sections = IMAGE_FIRST_SECTION(nt);
    ULONG n = nt->FileHeader.NumberOfSections;
    if ((const UCHAR *)(sections + n) - file.bytes > info.SizeOfHeaders ||
        info.SizeOfHeaders > im->table || im->table > file.size ||
        (!unsigned_pe && ((im->table & 7) || secdir->Size < 8)) ||
        secdir->Size != file.size - im->table || secdir->Size > (8u << 20))
        return FALSE;
    return mime_pe_contiguous_sections((const UCHAR *)sections, n, info.SizeOfHeaders, im->table);
}

NTSTATUS CiVerifyDriverWithReport(CI_BYTES file, const CI_DRIVER_RULE *rule, LONG64 *valid_until,
                                  CI_PE_DIGEST *digest, CI_PROOF *proof)
{
    *valid_until = 0;
    if (!rule || !rule->root.bytes || !rule->required_eku.size || !rule->required_eku.bytes ||
        (rule->crl_count && !rule->crls) || rule->crl_count > 64)
        return CI_BAD_IMAGE_HASH;
    CI_IMAGE image = {.whole = file, .rule = rule, .now = ci_clock(),
                      .report = proof ? &proof->signer : nullptr, .tsa_report = proof ? &proof->tsa : nullptr};
    image.cert_time = image.now;
    if (!file.bytes || !layout(&image))
        return CI_BAD_IMAGE_HASH;
    BOOLEAN verified = FALSE;
    for (ULONG at = image.table; at < file.size;) {
        const UCHAR *p = file.bytes + at;
        ULONG length, left = file.size - at;
        if (left < 8)
            return CI_BAD_IMAGE_HASH;
        memcpy(&length, p, 4);
        if (length < 8 || length > left)
            return CI_BAD_IMAGE_HASH;
        ULONG rounded = (length + 7) & ~7u;
        if (rounded > left)
            return CI_BAD_IMAGE_HASH;
        for (ULONG i = length; i < rounded; i++)
            if (p[i])
                return CI_BAD_IMAGE_HASH;
        if (!rule->catalog.size && !verified && p[4] == 0 && p[5] == 2 && p[6] == 2 && !p[7])
            verified = CiVerifySignedData(&image, (CI_BYTES){p + 8, length - 8}, 0);
        at += rounded;
    }
    if (rule->catalog.size && rule->catalog.size <= (16u << 20) && rule->catalog.bytes)
        verified = CiVerifySignedData(&image, rule->catalog, 0);
    LONG64 now = ci_clock();
    if (!verified)
        return image.failure ? image.failure : CI_BAD_IMAGE_HASH;
    if (now < image.now || now >= image.until)
        return CI_BAD_IMAGE_HASH;
    *valid_until = image.until;
    if (proof)
        proof->signing_time = image.signing_time;
    if (digest) {
        *digest = image.verified_digest;
        memcpy(digest->signer_tbs_sha256, image.signer_tbs_sha256, sizeof(digest->signer_tbs_sha256));
        mime_hash(&mime_sha256, file.bytes + image.table, file.size - image.table, digest->table_sha256);
    }
    return STATUS_SUCCESS;
}

NTSTATUS SepVerifyDriverImage(CI_BYTES file, const CI_DRIVER_RULE *rule, LONG64 *valid_until, CI_PE_DIGEST *digest)
{
    return CiVerifyDriverWithReport(file, rule, valid_until, digest, nullptr);
}
