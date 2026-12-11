#include "root_catalog.h"

#define B19_ROOT_DER_BUDGET (32u * 1024u * 1024u)

void __cdecl qsort(void *base, size_t count, size_t size,
                   int (__cdecl *compare)(const void *, const void *));

typedef BYTE b19_root_hash[B19_ROOT_HASH_SIZE];

static void store_u32(BYTE *out, DWORD value)
{
    out[0] = (BYTE)value;
    out[1] = (BYTE)(value >> 8);
    out[2] = (BYTE)(value >> 16);
    out[3] = (BYTE)(value >> 24);
}

static DWORD load_u32(const BYTE *input)
{
    return (DWORD)input[0] | ((DWORD)input[1] << 8) | ((DWORD)input[2] << 16) | ((DWORD)input[3] << 24);
}

static int __cdecl compare_hashes(const void *left, const void *right)
{
    return memcmp(left, right, B19_ROOT_HASH_SIZE);
}

static DWORD capture_hashes(HCERTSTORE store, b19_root_hash *hashes, DWORD *count)
{
    *count = 0;
    PCCERT_CONTEXT cert = NULL;
    DWORD remaining_der = B19_ROOT_DER_BUDGET;
    for (;;) {
        cert = CertEnumCertificatesInStore(store, cert);
        if (!cert) {
            const DWORD error = GetLastError();
            return error == (DWORD)CRYPT_E_NOT_FOUND || error == ERROR_NO_MORE_ITEMS
                       ? ERROR_SUCCESS : error ? error : ERROR_INVALID_DATA;
        }
        if (*count == B19_ROOTS_MAX || cert->cbCertEncoded > remaining_der) {
            CertFreeCertificateContext(cert);
            return ERROR_BUFFER_OVERFLOW;
        }
        DWORD size = B19_ROOT_HASH_SIZE;
        if (!CryptHashCertificate(0, CALG_SHA1, 0, cert->pbCertEncoded, cert->cbCertEncoded,
                                  hashes[*count], &size)) {
            const DWORD error = GetLastError();
            CertFreeCertificateContext(cert);
            return error ? error : ERROR_INVALID_DATA;
        }
        if (size != B19_ROOT_HASH_SIZE) {
            CertFreeCertificateContext(cert);
            return ERROR_INVALID_DATA;
        }
        remaining_der -= cert->cbCertEncoded;
        ++*count;
    }
}

static DWORD unique_hashes(b19_root_hash *hashes, DWORD count)
{
    qsort(hashes, count, sizeof(*hashes), compare_hashes);
    DWORD kept = 0;
    for (DWORD i = 0; i < count; ++i) {
        if (kept && !compare_hashes(hashes[kept - 1], hashes[i]))
            continue;
        if (kept != i)
            memcpy(hashes[kept], hashes[i], sizeof(*hashes));
        ++kept;
    }
    return kept;
}

DWORD b19_roots_build_catalog(HCERTSTORE store, BYTE **catalog, DWORD *size)
{
    if (!catalog || !size)
        return ERROR_INVALID_PARAMETER;
    *catalog = NULL;
    *size = 0;
    if (!store)
        return ERROR_INVALID_HANDLE;

    const HANDLE heap = GetProcessHeap();
    b19_root_hash *hashes = HeapAlloc(heap, 0, B19_ROOTS_MAX * sizeof(*hashes));
    if (!hashes)
        return ERROR_NOT_ENOUGH_MEMORY;

    DWORD count = 0;
    DWORD error = capture_hashes(store, hashes, &count);
    if (error) {
        HeapFree(heap, 0, hashes);
        return error;
    }
    count = unique_hashes(hashes, count);
    const DWORD bytes = B19_ROOT_HEADER_SIZE + count * B19_ROOT_HASH_SIZE;
    BYTE *output = HeapAlloc(heap, 0, bytes);
    if (!output) {
        HeapFree(heap, 0, hashes);
        return ERROR_NOT_ENOUGH_MEMORY;
    }

    FILETIME observed;
    GetSystemTimeAsFileTime(&observed);
    store_u32(output + 0, B19_ROOT_HEADER_SIZE);
    store_u32(output + 4, 1);
    store_u32(output + 8, observed.dwLowDateTime);
    store_u32(output + 12, observed.dwHighDateTime);
    store_u32(output + 16, count);
    store_u32(output + 20, B19_ROOT_HEADER_SIZE);
    if (count)
        memcpy(output + B19_ROOT_HEADER_SIZE, hashes, count * sizeof(*hashes));

    HeapFree(heap, 0, hashes);
    *catalog = output;
    *size = bytes;
    return ERROR_SUCCESS;
}

DWORD b19_roots_catalog_contains(const BYTE *catalog, DWORD size, const BYTE hash[B19_ROOT_HASH_SIZE],
                                 BOOL *present)
{
    if (!present)
        return ERROR_INVALID_PARAMETER;
    *present = FALSE;
    if (!catalog || !hash)
        return ERROR_INVALID_PARAMETER;

    if (size < B19_ROOT_HEADER_SIZE || load_u32(catalog) != B19_ROOT_HEADER_SIZE ||
        load_u32(catalog + 4) != 1 || load_u32(catalog + 20) != B19_ROOT_HEADER_SIZE)
        return ERROR_INVALID_DATA;
    const DWORD count = load_u32(catalog + 16);
    if (count > B19_ROOTS_MAX || size != B19_ROOT_HEADER_SIZE + count * B19_ROOT_HASH_SIZE)
        return ERROR_INVALID_DATA;

    const BYTE *start = catalog + B19_ROOT_HEADER_SIZE;
    for (DWORD i = 1; i < count; ++i) {
        const BYTE *next = start + i * B19_ROOT_HASH_SIZE;
        if (compare_hashes(next - B19_ROOT_HASH_SIZE, next) >= 0)
            return ERROR_INVALID_DATA;
    }
    DWORD left = 0, right = count;
    while (left < right) {
        const DWORD middle = left + (right - left) / 2;
        const int cmp = compare_hashes(start + middle * B19_ROOT_HASH_SIZE, hash);
        if (!cmp) {
            *present = TRUE;
            break;
        }
        if (cmp < 0)
            left = middle + 1;
        else
            right = middle;
    }
    return ERROR_SUCCESS;
}
