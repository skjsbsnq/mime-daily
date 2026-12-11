#include "ngcsvc_private.h"
#include <mime/ntapi.h>
#include <mime/ntrtlsec.h>

WINBASEAPI LSTATUS WINAPI RegGetKeySecurity(HKEY key, DWORD information, PSECURITY_DESCRIPTOR sd, LPDWORD size);
WINBASEAPI LSTATUS WINAPI RegSetKeySecurity(HKEY key, DWORD information, PSECURITY_DESCRIPTOR sd);

#define STORE_ACCESS (KEY_READ | KEY_SET_VALUE)
#define STORE_SECURITY (OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION)
#define STORE_PREFIX L"PassportSoftwareKeys-"
#define STORE_VERSION 2
#define WRAPPING_FILE L"C:\\Windows\\System32\\config\\passport.wrap"
#define WRAPPING_TEMP WRAPPING_FILE L".new"

/* v1 records used a secret written to the registry journal. Never import
 * them. A replacement key is generated on the next create for the name. */
typedef struct {
    DWORD Version, BlobSize;
    BYTE Nonce[12], Tag[16];
    BYTE Blob[sizeof(BCRYPT_RSAKEY_BLOB) + 8 + 2 * (NGC_RSA_BITS / 8) + 5 * (NGC_RSA_BITS / 16)];
} STORED_KEY;

#define HEADER_SIZE __builtin_offsetof(STORED_KEY, Blob)
_Static_assert(HEADER_SIZE == 36, "Passport key record header");

/* All store calls run under the KSP lock. A failed flush leaves the commit outcome uncertain. */
static LONG durability_error;
static BOOL journal_checked;

LONG NgcStoreStatus(void)
{
    return durability_error;
}

static LONG registry_status(LSTATUS error)
{
    switch (error) {
    case ERROR_SUCCESS: return 0;
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND: return NTE_NOT_FOUND;
    case ERROR_ACCESS_DENIED: return NTE_PERM;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY: return NTE_NO_MEMORY;
    default: return (LONG)(0x80070000 | (error & 0xffff));
    }
}

LONG NgcCryptoStatus(NTSTATUS status)
{
    switch (status) {
    case STATUS_SUCCESS: return 0;
    case STATUS_NO_MEMORY:
    case STATUS_INSUFFICIENT_RESOURCES: return NTE_NO_MEMORY;
    case STATUS_AUTH_TAG_MISMATCH: return NTE_BAD_DATA;
    case STATUS_INVALID_PARAMETER: return NTE_INVALID_PARAMETER;
    case STATUS_INVALID_HANDLE: return NTE_INVALID_HANDLE;
    case STATUS_BUFFER_TOO_SMALL: return NTE_BUFFER_TOO_SMALL;
    case STATUS_NOT_SUPPORTED: return NTE_NOT_SUPPORTED;
    default: return status < 0 && ((ULONG)status & 0xffff0000u) == 0x80090000u ? status : NTE_FAIL;
    }
}

static LONG flush(HKEY key)
{
    durability_error = registry_status(RegFlushKey(key));
    journal_checked = TRUE;
    return durability_error;
}

static LONG finish_mutation(HKEY key, LSTATUS error)
{
    /* A failed journal append can also leave the journal unable to flush. */
    LONG status = flush(key);
    return status ? MIME_NGC_E_COMMIT_UNKNOWN : registry_status(error);
}

static BOOL protected_store(HKEY key)
{
    static const BYTE system[] = {1, 1, 0, 0, 0, 0, 0, 5, 18, 0, 0, 0};
    SECURITY_DESCRIPTOR_CONTROL control;
    DWORD revision;
    union { ULONG align; BYTE bytes[256]; } descriptor;
    DWORD size = sizeof(descriptor);
    PSID owner = nullptr;
    BOOLEAN present, defaulted;
    PACL acl = nullptr;
    ACCESS_ALLOWED_ACE *ace = nullptr;
    PSECURITY_DESCRIPTOR sd = (void *)descriptor.bytes;
    return !RegGetKeySecurity(key, STORE_SECURITY, sd, &size) &&
           !RtlGetControlSecurityDescriptor(sd, &control, &revision) && (control & SE_DACL_PROTECTED) &&
           !RtlGetOwnerSecurityDescriptor(sd, &owner, &defaulted) && owner && EqualSid(owner, (PSID)system) &&
           !RtlGetDaclSecurityDescriptor(sd, &present, &acl, &defaulted) && present && acl && acl->AceCount == 1 &&
           !RtlGetAce(acl, 0, (void **)&ace) && ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE &&
           !ace->Header.AceFlags && ace->Mask == KEY_ALL_ACCESS && EqualSid(&ace->SidStart, (PSID)system);
}

static LONG prepare_store(HKEY parent, const WCHAR *leaf, BOOL missing, HKEY *key)
{
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"O:SYD:PAI(A;;KA;;;SY)", SDDL_REVISION_1, &sd, nullptr))
        return registry_status(GetLastError());
    LSTATUS error;
    if (missing) {
        SECURITY_ATTRIBUTES attributes = {sizeof(attributes), sd, FALSE};
        /* Mime's registry assignment requests auto-inheritance when both control bits are present. */
        ((SECURITY_DESCRIPTOR_RELATIVE *)sd)->Control |= SE_DACL_AUTO_INHERIT_REQ;
        error = RegCreateKeyExW(parent, leaf, 0, nullptr, REG_OPTION_OPEN_LINK, STORE_ACCESS, &attributes, key, nullptr);
    } else {
        /* The journal may replay the empty key before its descriptor was written. */
        DWORD values, subkeys;
        HKEY repair = nullptr;
        error = RegOpenKeyExW(parent, leaf, REG_OPTION_OPEN_LINK, STORE_ACCESS | WRITE_DAC | WRITE_OWNER, &repair);
        if (!error)
            error = RegQueryInfoKeyW(repair, nullptr, nullptr, nullptr, &subkeys, nullptr, nullptr, &values,
                                     nullptr, nullptr, nullptr, nullptr);
        if (!error)
            error = values || subkeys ? ERROR_ACCESS_DENIED : RegSetKeySecurity(repair, STORE_SECURITY, sd);
        if (repair)
            RegCloseKey(repair);
    }
    LocalFree(sd);
    return registry_status(error);
}

typedef enum {
    READ_STORE,
    CHECK_NAME_AVAILABLE,
    CREATE_STORE,
} STORE_OPEN_MODE;

static LONG open_store(PSID owner, STORE_OPEN_MODE mode, HKEY *result)
{
    *result = nullptr;
    LONG status = NgcStoreStatus();
    if (status)
        return status;
    WCHAR *sid = nullptr;
    if (!ConvertSidToStringSidW(owner, &sid))
        return registry_status(GetLastError());
    WCHAR leaf[256] = STORE_PREFIX;
    size_t length = wcslen(sid);
    if (length + RTL_NUMBER_OF(STORE_PREFIX) > RTL_NUMBER_OF(leaf)) {
        LocalFree(sid);
        return NTE_INVALID_PARAMETER;
    }
    wcscat(leaf, sid);
    LocalFree(sid);

    HKEY parent, key = nullptr;
    LSTATUS error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SECURITY", REG_OPTION_OPEN_LINK,
                                  KEY_ENUMERATE_SUB_KEYS | (mode == CREATE_STORE ? KEY_CREATE_SUB_KEY : 0), &parent);
    if (error)
        return registry_status(error);
    status = journal_checked ? 0 : flush(parent);
    if (!status) {
        error = RegOpenKeyExW(parent, leaf, REG_OPTION_OPEN_LINK, STORE_ACCESS, &key);
        status = registry_status(error);
        if (mode == CREATE_STORE && status == NTE_NOT_FOUND) {
            status = prepare_store(parent, leaf, TRUE, &key);
            if (!status && !protected_store(key))
                status = NTE_PERM;
        } else if (!status && !protected_store(key)) {
            status = mode == READ_STORE ? NTE_PERM : prepare_store(parent, leaf, FALSE, &key);
            if (!status && !protected_store(key))
                status = NTE_PERM;
        }
    }
    RegCloseKey(parent);
    if (status && key)
        RegCloseKey(key);
    else
        *result = key;
    return status;
}

LONG NgcStoreIdentify(PSID owner, const WCHAR *name, NGC_KEY_RECORD *record)
{
    BYTE identity[68 + (NGC_MAX_NAME + 1) * sizeof(WCHAR)];
    ULONG sid_bytes = RtlLengthSid(owner);
    ULONG name_bytes = (ULONG)((wcslen(name) + 1) * sizeof(WCHAR));
    memcpy(identity, owner, sid_bytes);
    memcpy(identity + sid_bytes, name, name_bytes);
    return NgcCryptoStatus(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, identity, sid_bytes + name_bytes,
                                      record->Digest, sizeof(record->Digest)));
}

static void value_name(const NGC_KEY_RECORD *record, WCHAR name[65])
{
    static const WCHAR hex[] = L"0123456789abcdef";
    for (size_t i = 0; i < sizeof(record->Digest); i++) {
        name[2 * i] = hex[record->Digest[i] >> 4];
        name[2 * i + 1] = hex[record->Digest[i] & 15];
    }
    name[64] = 0;
}

static LONG read_record(HKEY store, const WCHAR *name, STORED_KEY *stored)
{
    DWORD size = sizeof(*stored), type = 0;
    LSTATUS error = RegQueryValueExW(store, name, nullptr, &type, (BYTE *)stored, &size);
    if (error && error != ERROR_MORE_DATA)
        return registry_status(error);
    if (error || type != REG_BINARY || size < HEADER_SIZE ||
        stored->BlobSize != size - HEADER_SIZE || stored->BlobSize < sizeof(BCRYPT_RSAKEY_BLOB))
        return NTE_BAD_DATA;
    if (stored->Version == 1)
        return NTE_NOT_FOUND;
    return stored->Version == STORE_VERSION ? 0 : NTE_BAD_DATA;
}

LONG NgcStoreExists(PSID owner, const NGC_KEY_RECORD *record)
{
    HKEY store;
    /* An empty namespace left by interrupted setup can be repaired by a create. */
    LONG status = open_store(owner, CHECK_NAME_AVAILABLE, &store);
    if (!status) {
        WCHAR name[65];
        STORED_KEY stored;
        value_name(record, name);
        status = read_record(store, name, &stored);
        RegCloseKey(store);
    }
    return status;
}

static LONG wrapping_key(BOOL create, BCRYPT_KEY_HANDLE *key)
{
    BYTE secret[32] = {};
    DWORD size = 0;
    LONG status = 0;
    HANDLE file = CreateFileW(WRAPPING_FILE, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        status = registry_status(GetLastError());
        if (status == NTE_NOT_FOUND && create) {
            status = NgcCryptoStatus(BCryptGenRandom(nullptr, secret, sizeof(secret), BCRYPT_USE_SYSTEM_PREFERRED_RNG));
            if (!status) {
                file = CreateFileW(WRAPPING_TEMP, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
                if (file == INVALID_HANDLE_VALUE)
                    status = registry_status(GetLastError());
                else {
                    if (!WriteFile(file, secret, sizeof(secret), &size, nullptr) || !FlushFileBuffers(file))
                        status = registry_status(GetLastError());
                    else if (size != sizeof(secret))
                        status = NTE_FAIL;
                    CloseHandle(file);
                    if (!status && !MoveFileExW(WRAPPING_TEMP, WRAPPING_FILE, MOVEFILE_WRITE_THROUGH))
                        status = registry_status(GetLastError());
                    if (status)
                        DeleteFileW(WRAPPING_TEMP);
                }
            }
        } else if (status == NTE_NOT_FOUND) {
            status = NTE_BAD_DATA;
        }
    } else {
        BYTE extra = 0;
        if (!ReadFile(file, secret, sizeof(secret), &size, nullptr))
            status = registry_status(GetLastError());
        else if (size != sizeof(secret))
            status = NTE_BAD_DATA;
        else if (!ReadFile(file, &extra, 1, &size, nullptr))
            status = registry_status(GetLastError());
        else if (size)
            status = NTE_BAD_DATA;
        SecureZeroMemory(&extra, sizeof(extra));
        CloseHandle(file);
    }
    if (!status)
        status = NgcCryptoStatus(BCryptGenerateSymmetricKey(BCRYPT_AES_GCM_ALG_HANDLE, key, nullptr, 0,
                                                            secret, sizeof(secret), 0));
    SecureZeroMemory(secret, sizeof(secret));
    return status;
}

static LONG crypt_record(const NGC_KEY_RECORD *id, STORED_KEY *stored, BYTE *plain, BOOL seal)
{
    BCRYPT_KEY_HANDLE key;
    LONG status = wrapping_key(seal, &key);
    if (status)
        return status;
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    BYTE digest[sizeof(id->Digest)];
    memcpy(digest, id->Digest, sizeof(digest));
    info.pbAuthData = digest;
    info.cbAuthData = sizeof(digest);
    info.pbNonce = stored->Nonce;
    info.cbNonce = sizeof(stored->Nonce);
    info.pbTag = stored->Tag;
    info.cbTag = sizeof(stored->Tag);
    ULONG size = 0;
    status = NgcCryptoStatus(seal ? BCryptEncrypt(key, plain, stored->BlobSize, &info, nullptr, 0, stored->Blob,
                                                 sizeof(stored->Blob), &size, 0)
                                  : BCryptDecrypt(key, stored->Blob, stored->BlobSize, &info, nullptr, 0, plain,
                                                 sizeof(stored->Blob), &size, 0));
    BCryptDestroyKey(key);
    return !status && size != stored->BlobSize ? NTE_BAD_DATA : status;
}

static BOOL valid_rsa_blob(const BCRYPT_RSAKEY_BLOB *rsa, ULONG size)
{
    return rsa->Magic == BCRYPT_RSAFULLPRIVATE_MAGIC && rsa->BitLength == NGC_RSA_BITS &&
           rsa->cbPublicExp && rsa->cbPublicExp <= 8 && rsa->cbModulus == NGC_RSA_BITS / 8 &&
           rsa->cbPrime1 == NGC_RSA_BITS / 16 && rsa->cbPrime2 == NGC_RSA_BITS / 16 &&
           size == sizeof(*rsa) + rsa->cbPublicExp + 2 * rsa->cbModulus + 5 * rsa->cbPrime1;
}

LONG NgcStoreLoad(PSID owner, NGC_KEY_RECORD *record, BCRYPT_KEY_HANDLE *key)
{
    HKEY store;
    LONG status = open_store(owner, READ_STORE, &store);
    if (status)
        return status;
    STORED_KEY stored;
    WCHAR name[65];
    value_name(record, name);
    status = read_record(store, name, &stored);
    if (!status) {
        union { BCRYPT_RSAKEY_BLOB rsa; BYTE bytes[sizeof(stored.Blob)]; } plain;
        status = crypt_record(record, &stored, plain.bytes, FALSE);
        if (!status)
            status = valid_rsa_blob(&plain.rsa, stored.BlobSize)
                ? NgcCryptoStatus(BCryptImportKeyPair(BCRYPT_RSA_ALG_HANDLE, nullptr, BCRYPT_RSAFULLPRIVATE_BLOB,
                                                       key, plain.bytes, stored.BlobSize, 0))
                : NTE_BAD_DATA;
        SecureZeroMemory(&plain, sizeof(plain));
        if (!status)
            memcpy(record->Generation, stored.Nonce, sizeof(record->Generation));
    }
    RegCloseKey(store);
    return status;
}

static LONG begin_publication(handle_t binding)
{
    RPC_STATUS status = I_RpcMimeBeginPublication(binding);
    return status ? (LONG)(0x80070000 | (status & 0xffff)) : 0;
}

LONG NgcStoreSave(handle_t binding, PSID owner, NGC_KEY_RECORD *record, BCRYPT_KEY_HANDLE key, BOOL overwrite)
{
    HKEY store;
    LONG status = open_store(owner, CREATE_STORE, &store);
    if (status)
        return status;
    WCHAR name[65];
    value_name(record, name);
    STORED_KEY stored = {.Version = STORE_VERSION};
    if (!overwrite) {
        STORED_KEY previous;
        status = read_record(store, name, &previous);
        status = status == NTE_NOT_FOUND ? 0 : status ? status : NTE_EXISTS;
    }
    BYTE plain[sizeof(stored.Blob)];
    if (!status)
        status = NgcCryptoStatus(BCryptExportKey(key, nullptr, BCRYPT_RSAFULLPRIVATE_BLOB, plain, sizeof(plain),
                                                 &stored.BlobSize, 0));
    if (!status)
        status = NgcCryptoStatus(BCryptGenRandom(nullptr, stored.Nonce, sizeof(stored.Nonce),
                                                 BCRYPT_USE_SYSTEM_PREFERRED_RNG));
    if (!status)
        status = crypt_record(record, &stored, plain, TRUE);
    SecureZeroMemory(plain, sizeof(plain));
    if (!status)
        status = begin_publication(binding);
    /* One journaled registry value is the publication point for create and overwrite. */
    if (!status)
        status = finish_mutation(store, RegSetValueExW(store, name, 0, REG_BINARY, (BYTE *)&stored,
                                                       HEADER_SIZE + stored.BlobSize));
    if (!status)
        memcpy(record->Generation, stored.Nonce, sizeof(record->Generation));
    RegCloseKey(store);
    return status;
}

LONG NgcStoreDelete(handle_t binding, PSID owner, const NGC_KEY_RECORD *record)
{
    HKEY store;
    LONG status = open_store(owner, READ_STORE, &store);
    if (status)
        return status;
    STORED_KEY stored;
    WCHAR name[65];
    value_name(record, name);
    status = read_record(store, name, &stored);
    if (!status && memcmp(record->Generation, stored.Nonce, sizeof(record->Generation)))
        status = NTE_NOT_FOUND;
    if (!status)
        status = begin_publication(binding);
    if (!status)
        status = finish_mutation(store, RegDeleteValueW(store, name));
    RegCloseKey(store);
    return status;
}
