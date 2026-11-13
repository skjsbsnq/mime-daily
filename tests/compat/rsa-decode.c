#include <mime/win32/bcrypt.h>
#include <mime/win32/wincrypt.h>
static __typeof__(&BCryptOpenAlgorithmProvider) fnOpen;
static __typeof__(&BCryptCloseAlgorithmProvider) fnClose;
static __typeof__(&BCryptImportKeyPair) fnImport;
static __typeof__(&BCryptDestroyKey) fnDestroy;
static __typeof__(&BCryptSignHash) fnSign;
static __typeof__(&BCryptVerifySignature) fnVerify;
#define BCryptOpenAlgorithmProvider fnOpen
#define BCryptCloseAlgorithmProvider fnClose
#define BCryptImportKeyPair fnImport
#define BCryptDestroyKey fnDestroy
#define BCryptSignHash fnSign
#define BCryptVerifySignature fnVerify
#ifndef MIME_RSA_FIXTURE_DIR
#error Define MIME_RSA_FIXTURE_DIR as a wide string directory ending with a separator
#endif
#define FIX MIME_RSA_FIXTURE_DIR
static unsigned failures;
static BYTE private_der[4096], public_der[4096], private_blob[8192], public_blob[8192], legacy_blob[8192], hash[32],
    signature[512], expected[512];
static void out(const char *s) {
    DWORD n = 0, w;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, 0);
}
static void number(ULONG_PTR n) {
    char b[32];
    int i = 31;
    b[i] = 0;
    do {
        b[--i] = '0' + n % 10;
        n /= 10;
    } while (n);
    out(b + i);
}
static void check(BOOL ok, const char *s) {
    out(ok ? "PASS " : "FAIL ");
    out(s);
    out("\r\n");
    if (!ok)
        failures++;
}
static BOOL equal(const BYTE *a, const BYTE *b, DWORD n) {
    for (DWORD i = 0; i < n; i++)
        if (a[i] != b[i])
            return FALSE;
    return TRUE;
}
static DWORD read_file(const WCHAR *p, BYTE *b, DWORD cap) {
    HANDLE f = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
    if (f == INVALID_HANDLE_VALUE) {
        check(FALSE, "open independent test fixture");
        return 0;
    }
    DWORD n = 0;
    BOOL ok = ReadFile(f, b, cap, &n, 0);
    CloseHandle(f);
    check(ok, "read independent fixture");
    return ok ? n : 0;
}
static DWORD decode(DWORD type, BYTE *der, DWORD n, BYTE *blob, DWORD cap) {
    DWORD size = 0;
    BOOL ok = CryptDecodeObjectEx(0x10000, (LPCSTR)(ULONG_PTR)type, der, n, 0, 0, 0, &size);
    out("type=");
    number(type);
    out(" length-query=");
    number(ok);
    out(" size=");
    number(size);
    out(" error=");
    number(GetLastError());
    out("\r\n");
    check(ok && size && size <= cap, "RSA decode length query");
    if (!ok || !size || size > cap)
        return 0;
    DWORD small = 1;
    check(!CryptDecodeObjectEx(0x10000, (LPCSTR)(ULONG_PTR)type, der, n, 0, 0, blob, &small) &&
              GetLastError() == ERROR_MORE_DATA && small == size,
          "small buffer reports exact required size");
    DWORD have = cap;
    check(CryptDecodeObjectEx(0x10000, (LPCSTR)(ULONG_PTR)type, der, n, 0, 0, blob, &have) && have == size,
          "decode into caller buffer");
    BYTE *allocated = 0;
    DWORD allocsize = 0;
    ok = CryptDecodeObjectEx(0x10000, (LPCSTR)(ULONG_PTR)type, der, n, CRYPT_DECODE_ALLOC_FLAG, 0, &allocated,
                             &allocsize);
    check(ok && allocated && allocsize == size && equal(blob, allocated, size),
          "allocated decoder output matches caller buffer");
    if (allocated)
        LocalFree(allocated);
    BOOL truncated = TRUE;
    for (DWORD i = 0; i < n; i++) {
        DWORD needed = 0;
        if (CryptDecodeObjectEx(0x10000, (LPCSTR)(ULONG_PTR)type, der, i, 0, 0, 0, &needed)) {
            truncated = FALSE;
            break;
        }
    }
    check(truncated, "every truncated DER prefix rejected");
    BYTE tag = der[0];
    der[0] = 0x31;
    DWORD needed = 0;
    check(!CryptDecodeObjectEx(0x10000, (LPCSTR)(ULONG_PTR)type, der, n, 0, 0, 0, &needed),
          "wrong top-level ASN.1 tag rejected");
    der[0] = tag;
    return size;
}
void mainCRTStartup(void) {
    HMODULE bcrypt = LoadLibraryW(L"bcrypt.dll");
    if (!bcrypt)
        ExitProcess(3);
    fnOpen = (__typeof__(fnOpen))GetProcAddress(bcrypt, "BCryptOpenAlgorithmProvider");
    fnClose = (__typeof__(fnClose))GetProcAddress(bcrypt, "BCryptCloseAlgorithmProvider");
    fnImport = (__typeof__(fnImport))GetProcAddress(bcrypt, "BCryptImportKeyPair");
    fnDestroy = (__typeof__(fnDestroy))GetProcAddress(bcrypt, "BCryptDestroyKey");
    fnSign = (__typeof__(fnSign))GetProcAddress(bcrypt, "BCryptSignHash");
    fnVerify = (__typeof__(fnVerify))GetProcAddress(bcrypt, "BCryptVerifySignature");
    if (!fnOpen || !fnClose || !fnImport || !fnDestroy || !fnSign || !fnVerify)
        ExitProcess(4);
    DWORD pri_n = read_file(FIX L"private.der", private_der, sizeof(private_der)),
          pub_n = read_file(FIX L"public.der", public_der, sizeof(public_der));
    DWORD hash_n = read_file(FIX L"hash.bin", hash, sizeof(hash)),
          expected_n = read_file(FIX L"expected.sig", expected, sizeof(expected));
    if (!pri_n || !pub_n || hash_n != 32 || expected_n != 256)
        ExitProcess(2);
    DWORD pri_size = decode(43, private_der, pri_n, private_blob, sizeof(private_blob));
    DWORD pub_size = decode(72, public_der, pub_n, public_blob, sizeof(public_blob));
    static const BYTE negative[] = {0x30, 0x07, 0x02, 0x01, 0x80, 0x02, 0x02, 0x01, 0x01};
    DWORD needed = 0;
    check(!CryptDecodeObjectEx(0x10000, (LPCSTR)72, negative, sizeof(negative), 0, 0, 0, &needed),
          "negative RSA integer rejected");
    check(!CryptDecodeObjectEx(0x10000, (LPCSTR)43, public_der, pub_n, 0, 0, 0, &needed),
          "public DER rejected as private key");
    if (pri_size && pub_size) {
        BCRYPT_ALG_HANDLE alg = 0;
        BCRYPT_KEY_HANDLE pri = 0, pub = 0, legacy = 0;
        NTSTATUS st = BCryptOpenAlgorithmProvider(&alg, BCRYPT_RSA_ALGORITHM, 0, 0);
        check(st == 0 && alg, "open real RSA provider");
        if (st == 0) {
            st = BCryptImportKeyPair(alg, 0, L"CAPIPRIVATEBLOB", &pri, private_blob, pri_size, 0);
            check(st == 0 && pri, "import decoded private CAPI blob");
            st = BCryptImportKeyPair(alg, 0, L"RSAPUBLICBLOB", &pub, public_blob, pub_size, 0);
            check(st == 0 && pub, "import decoded public CNG blob");
            if (pri && pub) {
                BCRYPT_PKCS1_PADDING_INFO pad = {BCRYPT_SHA256_ALGORITHM};
                ULONG sigsize = 0;
                st = BCryptSignHash(pri, &pad, hash, 32, 0, 0, &sigsize, BCRYPT_PAD_PKCS1);
                check(st == 0 && sigsize == 256, "RSA signature length query");
                st = BCryptSignHash(pri, &pad, hash, 32, signature, sizeof(signature), &sigsize, BCRYPT_PAD_PKCS1);
                check(st == 0, "sign fixed test hash");
                check(st == 0 && sigsize == expected_n && equal(signature, expected, sigsize),
                      "signature equals independent OpenSSL oracle");
                check(BCryptVerifySignature(pub, &pad, hash, 32, expected, expected_n, BCRYPT_PAD_PKCS1) == 0,
                      "verify independent OpenSSL signature");
                hash[0] ^= 1;
                check(BCryptVerifySignature(pub, &pad, hash, 32, expected, expected_n, BCRYPT_PAD_PKCS1) != 0,
                      "reject tampered message hash");
                hash[0] ^= 1;
                expected[5] ^= 1;
                check(BCryptVerifySignature(pub, &pad, hash, 32, expected, expected_n, BCRYPT_PAD_PKCS1) != 0,
                      "reject tampered signature");
                expected[5] ^= 1;
                DWORD legacy_size = sizeof(legacy_blob);
                BOOL ok = CryptDecodeObjectEx(0x10000, (LPCSTR)19, public_der, pub_n, 0, 0, legacy_blob, &legacy_size);
                check(ok, "legacy CAPI public decode still works");
                if (ok) {
                    st = BCryptImportKeyPair(alg, 0, L"CAPIPUBLICBLOB", &legacy, legacy_blob, legacy_size, 0);
                    check(st == 0 && legacy, "legacy public blob still imports");
                    if (legacy)
                        check(BCryptVerifySignature(legacy, &pad, hash, 32, expected, expected_n, BCRYPT_PAD_PKCS1) ==
                                  0,
                              "legacy public key verifies same signature");
                }
            }
            if (legacy)
                BCryptDestroyKey(legacy);
            if (pub)
                BCryptDestroyKey(pub);
            if (pri)
                BCryptDestroyKey(pri);
            BCryptCloseAlgorithmProvider(alg, 0);
        }
    }
    out(failures ? "RSA DECODE SIGNATURE REGRESSION FAIL\r\n" : "RSA DECODE SIGNATURE REGRESSION PASS\r\n");
    ExitProcess(failures ? 1 : 0);
}
