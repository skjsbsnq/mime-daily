/*
 * schannel's own exports. schannel.def forwards the sspi interface to secur32, which also holds the tls client. what is
 * left are the lsa package entry points, which only lsa calls, and the Ssl helpers. certificate helpers resolve
 * crypt32 on first use.
 */
#include <mime/win32/sspi.h>
#include <mime/win32/wincrypt.h>
#include <mime/win32/winnls.h>

#define SECPKG_INTERFACE_VERSION 0x00010000

/* what SslCrackCertificate returns, as in schannel.h. */
typedef struct _X509Certificate {
    DWORD Version;
    DWORD SerialNumber[4];
    DWORD SignatureAlgorithm;
    FILETIME ValidFrom;
    FILETIME ValidUntil;
    PSTR pszIssuer;
    PSTR pszSubject;
    PVOID pPublicKey;
} X509Certificate, *PX509Certificate;

typedef struct _SCH_EXTENSION_DATA {
    WORD ExtensionType;
    const BYTE *pExtData;
    DWORD cbExtData;
} SCH_EXTENSION_DATA;

#define SCH_EXTENSIONS_OPTIONS_NONE 0
#define SCH_NO_RECORD_HEADER 1
#define TLS_HANDSHAKE 22
#define TLS_CLIENT_HELLO 1
#define TLS_SERVER_NAME 0

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    return TRUE;
}

/* ------------------------------------------------------------------ lsa package entry points */

/* lsa calls this to get the two package tables; there is no lsa here. */
__declspec(dllexport) NTSTATUS NTAPI SpLsaModeInitialize(ULONG lsa_version, PULONG package_version, PVOID *tables,
                                                         PULONG count)
{
    if (count)
        *count = 0;
    return STATUS_NOT_SUPPORTED;
}

/* the user mode half, run in the client process once lsa established a context. */
__declspec(dllexport) NTSTATUS NTAPI SpUserModeInitialize(ULONG lsa_version, PULONG package_version, PVOID *tables,
                                                          PULONG count)
{
    if (!package_version || !tables || !count || lsa_version != SECPKG_INTERFACE_VERSION)
        return STATUS_INVALID_PARAMETER;
    return STATUS_NOT_SUPPORTED;
}

/* ------------------------------------------------------------------ session cache */

/*
 * SslEmptyCacheW reaches lsa through LsaConnectUntrusted and stores the failure status as the last error. without lsa
 * the connection fails as it would there: the event lsa sets when it accepts clients does not exist.
 */
__declspec(dllexport) BOOL WINAPI SslEmptyCacheW(LPWSTR target, DWORD flags)
{
    static const WCHAR ready[] = L"\\SECURITY\\LSA_AUTHENTICATION_INITIALIZED";
    UNICODE_STRING name = {sizeof(ready) - sizeof(WCHAR), sizeof(ready), (PWSTR)ready};
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    HANDLE event;
    NTSTATUS status = NtOpenEvent(&event, SYNCHRONIZE, &oa);
    if (NT_SUCCESS(status)) {
        NtClose(event);
        status = STATUS_NOT_SUPPORTED;
    }
    SetLastError((DWORD)status);
    return FALSE;
}

__declspec(dllexport) BOOL WINAPI SslEmptyCacheA(LPSTR target, DWORD flags)
{
    PWSTR wide = nullptr;
    if (target) {
        int n = MultiByteToWideChar(CP_ACP, 0, target, -1, nullptr, 0);
        wide = n > 0 ? LocalAlloc(LMEM_FIXED, n * sizeof(WCHAR)) : nullptr;
        if (!wide) {
            SetLastError((DWORD)SEC_E_INSUFFICIENT_MEMORY);
            return FALSE;
        }
        MultiByteToWideChar(CP_ACP, 0, target, -1, wide, n);
    }
    BOOL ok = SslEmptyCacheW(wide, flags);
    if (wide) {
        DWORD error = GetLastError();
        LocalFree(wide);
        SetLastError(error);
    }
    return ok;
}

/* ------------------------------------------------------------------ certificates and keys */

typedef PCCERT_CONTEXT(WINAPI *CERT_CREATE_CTX_FN)(DWORD, const BYTE *, DWORD);
typedef BOOL(WINAPI *CERT_FREE_CTX_FN)(PCCERT_CONTEXT);
typedef DWORD(WINAPI *CERT_NAME_TO_STR_A_FN)(DWORD, PCERT_NAME_BLOB, DWORD, LPSTR, DWORD);
typedef HCERTSTORE(WINAPI *CERT_OPEN_STORE_FN)(LPCSTR, DWORD, HCRYPTPROV_LEGACY, DWORD, const void *);
typedef PCCERT_CONTEXT(WINAPI *CERT_ENUM_CERTS_FN)(HCERTSTORE, PCCERT_CONTEXT);
typedef BOOL(WINAPI *CERT_CLOSE_STORE_FN)(HCERTSTORE, DWORD);

static struct {
    CERT_CREATE_CTX_FN create;
    CERT_FREE_CTX_FN free_context;
    CERT_NAME_TO_STR_A_FN name_to_str;
    CERT_OPEN_STORE_FN open_store;
    CERT_ENUM_CERTS_FN enum_certs;
    CERT_CLOSE_STORE_FN close_store;
} g_cert;

static INIT_ONCE g_cert_once = INIT_ONCE_STATIC_INIT;

static BOOL WINAPI load_crypt32(INIT_ONCE *once, void *param, void **context)
{
    HMODULE mod = LoadLibraryW(L"crypt32.dll");
    if (!mod)
        return FALSE;
    g_cert.create = (CERT_CREATE_CTX_FN)(void *)GetProcAddress(mod, "CertCreateCertificateContext");
    g_cert.free_context = (CERT_FREE_CTX_FN)(void *)GetProcAddress(mod, "CertFreeCertificateContext");
    g_cert.name_to_str = (CERT_NAME_TO_STR_A_FN)(void *)GetProcAddress(mod, "CertNameToStrA");
    g_cert.open_store = (CERT_OPEN_STORE_FN)(void *)GetProcAddress(mod, "CertOpenStore");
    g_cert.enum_certs = (CERT_ENUM_CERTS_FN)(void *)GetProcAddress(mod, "CertEnumCertificatesInStore");
    g_cert.close_store = (CERT_CLOSE_STORE_FN)(void *)GetProcAddress(mod, "CertCloseStore");
    return TRUE;
}

static DWORD signature_algorithm(LPCSTR oid)
{
    static const struct {
        LPCSTR oid;
        ALG_ID alg;
    } algorithms[] = {
        {szOID_RSA_MD5RSA, CALG_MD5},         {szOID_RSA_SHA1RSA, CALG_SHA1},
        {szOID_RSA_SHA256RSA, CALG_SHA_256}, {szOID_RSA_SHA384RSA, CALG_SHA_384},
        {szOID_RSA_SHA512RSA, CALG_SHA_512}, {szOID_ECDSA_SHA256, CALG_ECDSA},
        {szOID_ECDSA_SHA384, CALG_ECDSA},    {szOID_ECDSA_SHA512, CALG_ECDSA},
    };
    if (!oid)
        return 0;
    for (DWORD i = 0; i < RTL_NUMBER_OF(algorithms); i++)
        if (!strcmp(oid, algorithms[i].oid))
            return algorithms[i].alg;
    return CALG_RSA_SIGN;
}

__declspec(dllexport) BOOL WINAPI SslCrackCertificate(PUCHAR certificate, DWORD size, DWORD flags,
                                                      PX509Certificate *result)
{
    if (result)
        *result = nullptr;
    if (!result || !certificate || !size) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (!InitOnceExecuteOnce(&g_cert_once, load_crypt32, nullptr, nullptr) || !g_cert.create || !g_cert.free_context ||
        !g_cert.name_to_str) {
        SetLastError(ERROR_NOT_SUPPORTED);
        return FALSE;
    }
    PCCERT_CONTEXT ctx = g_cert.create(X509_ASN_ENCODING, certificate, size);
    if (!ctx)
        return FALSE;

    DWORD error = ERROR_INVALID_DATA;
    PX509Certificate out = nullptr;
    PCERT_INFO info = ctx->pCertInfo;
    if (!info || (info->SerialNumber.cbData && !info->SerialNumber.pbData))
        goto fail;
    const CRYPT_BIT_BLOB *key = &info->SubjectPublicKeyInfo.PublicKey;
    if (key->cbData && !key->pbData)
        goto fail;
    DWORD issuer = g_cert.name_to_str(X509_ASN_ENCODING, &info->Issuer, CERT_X500_NAME_STR, nullptr, 0);
    DWORD subject = g_cert.name_to_str(X509_ASN_ENCODING, &info->Subject, CERT_X500_NAME_STR, nullptr, 0);
    if (!issuer || !subject)
        goto fail;

    SIZE_T names = (SIZE_T)issuer + subject;
    if (names < issuer || names > (SIZE_T)-1 - sizeof(*out)) {
        error = ERROR_NOT_ENOUGH_MEMORY;
        goto fail;
    }
    out = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, sizeof(*out) + names);
    if (!out) {
        error = ERROR_NOT_ENOUGH_MEMORY;
        goto fail;
    }
    out->Version = info->dwVersion;
    DWORD bytes = info->SerialNumber.cbData;
    if (bytes > sizeof(out->SerialNumber))
        bytes = sizeof(out->SerialNumber);
    if (bytes)
        memcpy(out->SerialNumber, info->SerialNumber.pbData, bytes);
    out->SignatureAlgorithm = signature_algorithm(info->SignatureAlgorithm.pszObjId);
    out->ValidFrom = info->NotBefore;
    out->ValidUntil = info->NotAfter;
    out->pszIssuer = (PSTR)(out + 1);
    out->pszSubject = out->pszIssuer + issuer;
    if (g_cert.name_to_str(X509_ASN_ENCODING, &info->Issuer, CERT_X500_NAME_STR, out->pszIssuer, issuer) != issuer ||
        g_cert.name_to_str(X509_ASN_ENCODING, &info->Subject, CERT_X500_NAME_STR, out->pszSubject, subject) != subject)
        goto fail;

    if (key->cbData) {
        out->pPublicKey = LocalAlloc(LMEM_FIXED, key->cbData);
        if (!out->pPublicKey) {
            error = ERROR_NOT_ENOUGH_MEMORY;
            goto fail;
        }
        memcpy(out->pPublicKey, key->pbData, key->cbData);
    }
    g_cert.free_context(ctx);
    *result = out;
    return TRUE;

fail:
    if (out)
        LocalFree(out);
    g_cert.free_context(ctx);
    SetLastError(error);
    return FALSE;
}

/* the certificate and its key come from LocalAlloc. */
__declspec(dllexport) void WINAPI SslFreeCertificate(PX509Certificate certificate)
{
    if (certificate) {
        LocalFree(certificate->pPublicKey);
        LocalFree(certificate);
    }
}

/* windows returns FALSE without doing anything. */
__declspec(dllexport) BOOL WINAPI SslLoadCertificate(PUCHAR certificate, DWORD size, BOOL unused)
{
    return FALSE;
}

__declspec(dllexport) DWORD WINAPI SslGetMaximumKeySize(DWORD reserved)
{
    return 2048;
}

typedef BOOLEAN(WINAPI *RTL_GEN_RANDOM)(PVOID, ULONG);

/* uses advapi32's generator, which reads the kernel's cng device. */
__declspec(dllexport) void WINAPI SslGenerateRandomBits(PUCHAR data, LONG size)
{
    static RTL_GEN_RANDOM gen_random;
    if (!data || size <= 0)
        return;
    if (!gen_random) {
        HMODULE advapi32 = LoadLibraryW(L"advapi32.dll");
        gen_random = advapi32 ? (RTL_GEN_RANDOM)(void *)GetProcAddress(advapi32, "SystemFunction036") : nullptr;
    }
    if (gen_random && gen_random(data, (ULONG)size))
        return;
    /* fallback seeded from the performance counter, not fit for keys. */
    static ULONG seed;
    LARGE_INTEGER counter;
    NtQueryPerformanceCounter(&counter, nullptr);
    ULONG s = seed ^ counter.LowPart ^ (ULONG)(ULONG_PTR)&counter;
    for (LONG i = 0; i < size; i++)
        data[i] = (UCHAR)(RtlRandomEx(&s) >> 7);
    seed = s;
}

/* only lsa's own context records are valid; anyone else gets FALSE, as for an unknown package id. */
__declspec(dllexport) BOOLEAN WINAPI SslFreeCustomBuffer(PVOID context, PVOID package, PVOID buffer, BOOLEAN remove)
{
    return FALSE;
}

/* Transfer one Crypt32 context to the caller, who releases it with CertFreeCertificateContext. */
__declspec(dllexport) SECURITY_STATUS WINAPI SslDeserializeCertificateStore(CRYPT_DATA_BLOB store,
                                                                            const void **certificate)
{
    if (!certificate)
        return SEC_E_INVALID_PARAMETER;
    *certificate = nullptr;
    if (!store.pbData || !store.cbData)
        return SEC_E_NO_CREDENTIALS;
    if (!InitOnceExecuteOnce(&g_cert_once, load_crypt32, nullptr, nullptr) || !g_cert.open_store || !g_cert.enum_certs ||
        !g_cert.close_store || !g_cert.free_context)
        return SEC_E_UNSUPPORTED_FUNCTION;

    DWORD encoding = X509_ASN_ENCODING | PKCS_7_ASN_ENCODING;
    HCERTSTORE handle = g_cert.open_store(CERT_STORE_PROV_SERIALIZED, encoding, 0, 0, &store);
    PCCERT_CONTEXT ctx;
    if (handle) {
        /* Enumeration returns an independent reference that survives closing the store. */
        ctx = g_cert.enum_certs(handle, nullptr);
        if (!g_cert.close_store(handle, 0)) {
            if (ctx)
                g_cert.free_context(ctx);
            return SEC_E_INVALID_TOKEN;
        }
        if (!ctx)
            return SEC_E_NO_CREDENTIALS;
    } else {
        DWORD error = GetLastError();
        if (error == ERROR_OUTOFMEMORY || error == ERROR_NOT_ENOUGH_MEMORY)
            return SEC_E_INSUFFICIENT_MEMORY;
        /* A single encoded certificate is also accepted. */
        if (!g_cert.create)
            return SEC_E_UNSUPPORTED_FUNCTION;
        ctx = g_cert.create(encoding, store.pbData, store.cbData);
        if (!ctx) {
            error = GetLastError();
            return error == ERROR_OUTOFMEMORY || error == ERROR_NOT_ENOUGH_MEMORY ? SEC_E_INSUFFICIENT_MEMORY
                                                                                 : SEC_E_INVALID_TOKEN;
        }
    }
    if (!ctx->pCertInfo) {
        g_cert.free_context(ctx);
        return SEC_E_INVALID_TOKEN;
    }
    *certificate = ctx;
    return SEC_E_OK;
}

/* ------------------------------------------------------------------ ClientHello parsing */

typedef struct READER {
    const BYTE *Data;
    DWORD Left;
} READER;

static bool take(READER *r, DWORD n, const BYTE **out)
{
    if (r->Left < n)
        return false;
    if (out)
        *out = r->Data;
    r->Data += n;
    r->Left -= n;
    return true;
}

static bool take_vector(READER *r, DWORD width, READER *out)
{
    const BYTE *p;
    if (!take(r, width, &p))
        return false;
    DWORD n = 0;
    for (DWORD i = 0; i < width; i++)
        n = n << 8 | p[i];
    out->Data = r->Data;
    out->Left = n;
    return take(r, n, nullptr);
}

/* the extension block of a ClientHello message, false when malformed. */
static bool hello_extensions(const BYTE *message, DWORD size, READER *extensions)
{
    READER r = {message, size}, body, skip;
    const BYTE *type;
    if (!take(&r, 1, &type) || *type != TLS_CLIENT_HELLO || !take_vector(&r, 3, &body))
        return false;
    /* version and random, then the session id, cipher suites and compression methods. */
    if (!take(&body, 34, nullptr) || !take_vector(&body, 1, &skip) || !take_vector(&body, 2, &skip) ||
        !take_vector(&body, 1, &skip))
        return false;
    extensions->Data = nullptr;
    extensions->Left = 0;
    if (!body.Left)
        return true;
    return take_vector(&body, 2, extensions);
}

/* finds the ClientHello in the records, with the missing byte count when it is cut short. */
static SECURITY_STATUS hello_message(const BYTE *data, DWORD size, DWORD options, const BYTE **message,
                                     DWORD *length, DWORD *missing)
{
    *missing = 0;
    if (options & SCH_NO_RECORD_HEADER) {
        *message = data;
        *length = size;
        return SEC_E_OK;
    }
    if (size < 5) {
        *missing = 5 - size;
        return SEC_E_INCOMPLETE_MESSAGE;
    }
    if (data[0] < 20 || data[0] > 23)
        return SEC_E_INVALID_TOKEN;
    DWORD record = (DWORD)data[3] << 8 | data[4];
    if (record + 5 > size) {
        *missing = record + 5 - size;
        return SEC_E_INCOMPLETE_MESSAGE;
    }
    *message = data[0] == TLS_HANDSHAKE ? data + 5 : nullptr;
    *length = data[0] == TLS_HANDSHAKE ? record : 0;
    return SEC_E_OK;
}

static bool next_extension(READER *extensions, WORD *type, READER *data)
{
    const BYTE *p;
    if (!take(extensions, 2, &p))
        return false;
    *type = (WORD)(p[0] << 8 | p[1]);
    return take_vector(extensions, 2, data);
}

/* the server name extension's host name, NULL without one. */
__declspec(dllexport) SECURITY_STATUS WINAPI SslGetServerIdentity(PBYTE hello, DWORD size, PBYTE *identity,
                                                                  PDWORD identity_size, DWORD flags)
{
    if (!hello || !identity || !identity_size)
        return SEC_E_INVALID_PARAMETER;
    if (size < 5) {
        *identity_size = 5 - size;
        return SEC_E_INCOMPLETE_MESSAGE;
    }
    if (hello[0] != TLS_HANDSHAKE) {
        /* an ssl 2 hello carries no server name. */
        if (!(hello[0] & 0x80) || hello[2] != TLS_CLIENT_HELLO)
            return SEC_E_INVALID_TOKEN;
        *identity_size = 0;
        return SEC_E_OK;
    }
    const BYTE *message;
    DWORD length, missing;
    SECURITY_STATUS status = hello_message(hello, size, 0, &message, &length, &missing);
    if (status != SEC_E_OK) {
        if (status == SEC_E_INCOMPLETE_MESSAGE)
            *identity_size = missing;
        return status;
    }
    READER extensions, data, list, name;
    if (length >= 4 && ((DWORD)message[1] << 16 | message[2] << 8 | message[3]) + 4 > length) {
        *identity_size = ((DWORD)message[1] << 16 | message[2] << 8 | message[3]) + 4 - length;
        return SEC_E_INCOMPLETE_MESSAGE;
    }
    if (!hello_extensions(message, length, &extensions))
        return SEC_E_INVALID_TOKEN;
    *identity = nullptr;
    *identity_size = 0;
    WORD type;
    while (next_extension(&extensions, &type, &data)) {
        if (type != TLS_SERVER_NAME)
            continue;
        const BYTE *kind;
        if (take_vector(&data, 2, &list) && take(&list, 1, &kind) && *kind == 0 && take_vector(&list, 2, &name)) {
            *identity = (PBYTE)name.Data;
            *identity_size = name.Left;
        }
        break;
    }
    return SEC_E_OK;
}

/* the requested extensions, pointing into the hello; absent ones stay empty. */
__declspec(dllexport) SECURITY_STATUS WINAPI SslGetExtensions(const BYTE *hello, DWORD size,
                                                              SCH_EXTENSION_DATA *wanted, BYTE count, DWORD *missing,
                                                              DWORD options)
{
    if (!hello || !wanted || !count || !missing || (options & ~SCH_NO_RECORD_HEADER))
        return SEC_E_INVALID_PARAMETER;
    if (!(options & SCH_NO_RECORD_HEADER) && size >= 5 && (hello[1] == 0xFE && (hello[2] == 0xFD || hello[2] == 0xFF)))
        return SEC_E_ILLEGAL_MESSAGE;
    const BYTE *message;
    DWORD length;
    SECURITY_STATUS status = hello_message(hello, size, options, &message, &length, missing);
    if (status != SEC_E_OK)
        return status;
    *missing = 0;
    for (BYTE i = 0; i < count; i++) {
        wanted[i].pExtData = nullptr;
        wanted[i].cbExtData = 0;
    }
    if (!message)
        return SEC_E_OK;
    READER extensions, data;
    if (!hello_extensions(message, length, &extensions))
        return SEC_E_ILLEGAL_MESSAGE;
    WORD type;
    while (next_extension(&extensions, &type, &data)) {
        for (BYTE i = 0; i < count; i++) {
            if (wanted[i].ExtensionType == type && !wanted[i].pExtData) {
                wanted[i].pExtData = data.Data;
                wanted[i].cbExtData = data.Left;
            }
        }
    }
    return SEC_E_OK;
}

/* ------------------------------------------------------------------ SslCopyTlsExtensions */

/* SCH_COPY_EXTS_DATA: whether the extension came, its size, then the caller's buffer. */
typedef struct _SCH_COPY_EXTS_DATA {
    WORD ExtensionType;
    BYTE Found;
    BYTE Reserved;
    WORD ExtensionSize;
    WORD BufferSize;
    PBYTE Buffer;
} SCH_COPY_EXTS_DATA;

/* the defaults of MessageLimitServer and MessageLimitServerClientAuth. */
#define MESSAGE_LIMIT_SERVER 0x4000
#define MESSAGE_LIMIT_SERVER_CLIENT_AUTH 0x8000

/* reads a handshake message across the records that carry it. */
typedef struct RECORDS {
    const BYTE *Data;
    DWORD Left;
    DWORD Count;
    WORD RecordLeft;
    bool Multiple;
    DWORD Missing;
} RECORDS;

static SECURITY_STATUS next_record(RECORDS *r)
{
    if (r->Left < 5) {
        r->Missing = 5 - r->Left;
        return SEC_E_INCOMPLETE_MESSAGE;
    }
    const BYTE *h = r->Data;
    if (h[0] < 20 || h[0] > 23)
        return SEC_E_ILLEGAL_MESSAGE;
    WORD version = (WORD)(h[1] << 8 | h[2]);
    if (version == 0xFEFD || version == 0xFEFF)
        return SEC_E_ILLEGAL_MESSAGE;
    WORD length = (WORD)(h[3] << 8 | h[4]);
    if (length + 5u > r->Left) {
        r->Missing = length + 5 - r->Left;
        return SEC_E_INCOMPLETE_MESSAGE;
    }
    if (h[0] != TLS_HANDSHAKE || !length || (++r->Count > 1 && !r->Multiple))
        return SEC_E_ILLEGAL_MESSAGE;
    r->Data += 5;
    r->Left -= 5;
    r->RecordLeft = length;
    return SEC_E_OK;
}

/* reads size bytes into out, or skips them without out. */
static SECURITY_STATUS read_field(RECORDS *r, BYTE *out, DWORD size)
{
    while (size) {
        if (!r->RecordLeft) {
            SECURITY_STATUS status = next_record(r);
            if (status)
                return status;
            continue;
        }
        DWORD n = size < r->RecordLeft ? size : r->RecordLeft;
        if (n > r->Left) {
            r->Missing = n - r->Left;
            return SEC_E_INCOMPLETE_MESSAGE;
        }
        if (out) {
            memcpy(out, r->Data, n);
            out += n;
        }
        r->Data += n;
        r->Left -= n;
        r->RecordLeft -= (WORD)n;
        size -= n;
    }
    return SEC_E_OK;
}

static SECURITY_STATUS read_number(RECORDS *r, DWORD width, DWORD *value)
{
    BYTE bytes[3];
    SECURITY_STATUS status = read_field(r, bytes, width);
    *value = 0;
    for (DWORD i = 0; !status && i < width; i++)
        *value = *value << 8 | bytes[i];
    return status;
}

/* the extension types schannel knows, allowed once each in a ClientHello; -1 for the others. */
static int known_extension(WORD type)
{
    static const WORD known[] = {0,  1,  2,  3,  4,  5,  6,  10, 11, 13, 14, 16,     23,
                                 24, 35, 41, 43, 44, 45, 47, 49, 51, 57, 0xFF01, 0xFFA5};
    for (int i = 0; i < (int)RTL_NUMBER_OF(known); i++)
        if (known[i] == type)
            return i;
    return -1;
}

static SECURITY_STATUS copy_extensions(RECORDS *r, SCH_COPY_EXTS_DATA *wanted, BYTE count, DWORD total)
{
    bool too_small = false;
    DWORD seen = 0;
    while (total) {
        DWORD type, length;
        SECURITY_STATUS status;
        if (total < 4)
            return SEC_E_ILLEGAL_MESSAGE;
        total -= 4;
        if ((status = read_number(r, 2, &type)))
            return status;
        int bit = known_extension((WORD)type);
        if (bit >= 0) {
            if (seen & (1u << bit))
                return SEC_E_ILLEGAL_MESSAGE;
            seen |= 1u << bit;
        }
        if ((status = read_number(r, 2, &length)))
            return status;
        if (total < length)
            return SEC_E_ILLEGAL_MESSAGE;
        total -= length;
        BYTE *target = nullptr;
        for (BYTE i = 0; i < count; i++) {
            if (wanted[i].ExtensionType != type)
                continue;
            if (wanted[i].BufferSize >= length)
                target = wanted[i].Buffer;
            else
                too_small = true;
            wanted[i].ExtensionSize = (WORD)length;
            wanted[i].Found = 1;
            break;
        }
        if ((status = read_field(r, target, length)))
            return status;
    }
    return too_small ? SEC_E_BUFFER_TOO_SMALL : SEC_E_OK;
}

/* skips a vector with a width byte length, which must lie in [low, high] and within left. */
static SECURITY_STATUS skip_vector(RECORDS *r, DWORD *left, DWORD width, DWORD low, DWORD high, bool even)
{
    DWORD n;
    SECURITY_STATUS status;
    if (*left < width)
        return SEC_E_ILLEGAL_MESSAGE;
    if ((status = read_number(r, width, &n)))
        return status;
    *left -= width;
    if (n > *left || n < low || n > high || (even && (n & 1)))
        return SEC_E_ILLEGAL_MESSAGE;
    *left -= n;
    return read_field(r, nullptr, n);
}

/* a message other than a ClientHello, or one that ends before its extensions, has nothing to copy. */
static SECURITY_STATUS copy_from_hello(RECORDS *r, SCH_COPY_EXTS_DATA *wanted, BYTE count, DWORD limit)
{
    DWORD type, left, value;
    SECURITY_STATUS status;
    if ((status = read_number(r, 1, &type)))
        return status;
    if (type != TLS_CLIENT_HELLO)
        return SEC_E_OK;
    if ((status = read_number(r, 3, &left)))
        return status;
    if (limit && left > limit)
        return SEC_E_ILLEGAL_MESSAGE;
    /* the version, which must be below the dtls ones, and the random. */
    if (left < 2 + 32)
        return SEC_E_ILLEGAL_MESSAGE;
    if ((status = read_number(r, 2, &value)))
        return status;
    if ((WORD)(value - 0x300) > 0xFBFC)
        return SEC_E_ILLEGAL_MESSAGE;
    if ((status = read_field(r, nullptr, 32)))
        return status;
    left -= 2 + 32;
    /* the session id, the cipher suites and the compression methods. */
    if ((status = skip_vector(r, &left, 1, 0, 32, false)) || (status = skip_vector(r, &left, 2, 2, 0xFFFF, true)) ||
        (status = skip_vector(r, &left, 1, 1, 0xFF, false)))
        return status;
    if (left < 2)
        return SEC_E_OK;
    if ((status = read_number(r, 2, &value)))
        return status;
    if (left - 2 < value)
        return SEC_E_OK;
    return copy_extensions(r, wanted, count, value);
}

/* copies the requested extensions of a ClientHello, which may span records, into the caller's buffers. */
__declspec(dllexport) SECURITY_STATUS WINAPI SslCopyTlsExtensions(const BYTE *hello, DWORD size,
                                                                  SCH_COPY_EXTS_DATA *wanted, BYTE count,
                                                                  DWORD *missing, DWORD options)
{
    SECURITY_STATUS status = SEC_E_INVALID_PARAMETER;
    if (hello && wanted && count && missing && !(options & ~1u)) {
        *missing = 0;
        bool duplicate = false;
        for (BYTE i = 0; i < count; i++) {
            wanted[i].Found = 0;
            for (BYTE j = 0; j < count; j++)
                if (i != j && wanted[i].ExtensionType == wanted[j].ExtensionType)
                    duplicate = true;
        }
        if (!duplicate) {
            /* option 1 is a server asking for a client certificate, which allows the larger limit. */
            DWORD limit = MESSAGE_LIMIT_SERVER;
            if ((options & 1) && limit <= MESSAGE_LIMIT_SERVER_CLIENT_AUTH)
                limit = MESSAGE_LIMIT_SERVER_CLIENT_AUTH;
            RECORDS records = {hello, size, 0, 0, limit != 0, 0};
            status = copy_from_hello(&records, wanted, count, limit);
            if (status)
                *missing = records.Missing;
        }
    }
    if (!wanted)
        return status;
    /* extensions not found, or all of them after a failure, come back empty. */
    for (BYTE i = 0; i < count; i++) {
        if (wanted[i].Found && (!status || status == SEC_E_BUFFER_TOO_SMALL))
            continue;
        if (wanted[i].Buffer && wanted[i].BufferSize)
            memset(wanted[i].Buffer, 0, wanted[i].BufferSize);
        wanted[i].ExtensionSize = 0;
        wanted[i].Found = 0;
    }
    return status;
}
