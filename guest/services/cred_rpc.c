/* LSA credential RPC uses the existing Cred/DPAPI store under the authenticated caller's token.
 * Wire secrets use the caller's logon encryption key; public credential validation stays in advapi32. */
#define LSARPC_TYPES_ONLY
#include "services.h"
#include "services/lsarpc.h"

WINBASEAPI BOOL WINAPI CredWriteW(PVOID credential, DWORD flags);
WINBASEAPI BOOL WINAPI CredReadW(PCWSTR target, DWORD type, DWORD flags, PVOID *credential);
WINBASEAPI BOOL WINAPI CredDeleteW(PCWSTR target, DWORD type, DWORD flags);
WINBASEAPI BOOL WINAPI CredEnumerateW(PCWSTR filter, DWORD flags, DWORD *count, PVOID *credentials);
WINBASEAPI BOOL WINAPI CredFindBestCredentialW(PCWSTR target, DWORD type, DWORD flags, PVOID *credential);
WINBASEAPI BOOL WINAPI CredGetTargetInfoW(PCWSTR target, DWORD flags, PVOID *info);
WINBASEAPI BOOL WINAPI CredWriteDomainCredentialsW(PVOID info, PVOID credential, DWORD flags);
WINBASEAPI BOOL WINAPI CredReadDomainCredentialsW(PVOID info, DWORD flags, DWORD *count, PVOID *credentials);
WINBASEAPI BOOL WINAPI CredGetSessionTypes(DWORD count, DWORD *maximum);
WINBASEAPI void WINAPI CredFree(PVOID memory);
WINBASEAPI NTSTATUS WINAPI SystemFunction040(PVOID memory, ULONG length, ULONG flags);
WINBASEAPI NTSTATUS WINAPI SystemFunction041(PVOID memory, ULONG length, ULONG flags);

#define CRED_NO_MEMORY ((long)0xC0000017)
#define CRED_INVALID ((long)0xC000000D)
#define CRED_DENIED ((long)0xC0000022)

static long credential_error(DWORD error)
{
    switch (error) {
    case ERROR_SUCCESS: return 0;
    case ERROR_NOT_ENOUGH_MEMORY: case ERROR_OUTOFMEMORY: return CRED_NO_MEMORY;
    case ERROR_INVALID_PARAMETER: return CRED_INVALID;
    case 1004: return (long)0xC00000EF; /* invalid flags */
    case 1168: return (long)0xC0000225; /* not found */
    case 1312: return (long)0xC000005F; /* no logon session */
    case 2202: return (long)0xC0000062; /* invalid account name */
    case ERROR_ACCESS_DENIED: return CRED_DENIED;
    default: return (long)0xC0000001;
    }
}

/* Must be paired with RpcRevertToSelf in a finally block. */
static long credential_enter(const WCHAR *server)
{
    if (!SecurityRpcLocalName(server))
        return (long)0xC00000DF;
    /* Require the private local channel as well as the credential blob's logon-key protection. */
    ULONG_PTR level;
    if (RpcBindingInqOption(I_RpcGetCurrentCallHandle(), MIME_RPC_OPT_LOCAL_PROTECTION, &level) ||
        level != RPC_C_AUTHN_LEVEL_PKT_PRIVACY || SecurityRpcCaller(nullptr, nullptr) || RpcImpersonateClient(nullptr))
        return CRED_DENIED;
    return 0;
}

static WCHAR *wire_text(const WCHAR *text)
{
    if (!text)
        return nullptr;
    SIZE_T chars = wcslen(text);
    if (chars > 32767)
        return nullptr;
    WCHAR *copy = MIDL_user_allocate((chars + 1) * sizeof(WCHAR));
    if (copy)
        memcpy(copy, text, (chars + 1) * sizeof(WCHAR));
    return copy;
}

static void free_wire_credential(LSAPR_ENCRYPTED_CREDENTIAL *credential)
{
    if (!credential)
        return;
    MIDL_user_free(credential->TargetName);
    MIDL_user_free(credential->Comment);
    MIDL_user_free(credential->TargetAlias);
    MIDL_user_free(credential->UserName);
    if (credential->CredentialBlob) {
        memset(credential->CredentialBlob, 0, credential->CredentialBlobSize);
        MIDL_user_free(credential->CredentialBlob);
    }
    for (DWORD i = 0; credential->Attributes && i < credential->AttributeCount; i++) {
        MIDL_user_free(credential->Attributes[i].Keyword);
        MIDL_user_free(credential->Attributes[i].Value);
    }
    MIDL_user_free(credential->Attributes);
    MIDL_user_free(credential);
}

static long wire_credential(const LSAPR_ENCRYPTED_CREDENTIAL *input, LSAPR_ENCRYPTED_CREDENTIAL **out)
{
    *out = nullptr;
    if (!input || input->CredentialBlobSize > 2560 || input->AttributeCount > 64)
        return CRED_INVALID;
    LSAPR_ENCRYPTED_CREDENTIAL *copy = MIDL_user_allocate(sizeof(*copy));
    if (!copy)
        return CRED_NO_MEMORY;
    memset(copy, 0, sizeof(*copy));
    copy->Flags = input->Flags;
    copy->Type = input->Type;
    copy->LastWritten = input->LastWritten;
    copy->Persist = input->Persist;
    copy->ClearCredentialBlobSize = input->CredentialBlobSize;
    copy->CredentialBlobSize = (input->CredentialBlobSize + 7) & ~7u;
    copy->AttributeCount = input->AttributeCount;
    const WCHAR *strings[] = {input->TargetName, input->Comment, input->TargetAlias, input->UserName};
    WCHAR **fields[] = {&copy->TargetName, &copy->Comment, &copy->TargetAlias, &copy->UserName};
    for (DWORD i = 0; i < RTL_NUMBER_OF(fields); i++) {
        *fields[i] = wire_text(strings[i]);
        if (strings[i] && !*fields[i])
            goto no_memory;
    }
    if (copy->CredentialBlobSize) {
        copy->CredentialBlob = MIDL_user_allocate(copy->CredentialBlobSize);
        if (!copy->CredentialBlob)
            goto no_memory;
        memset(copy->CredentialBlob, 0, copy->CredentialBlobSize);
        memcpy(copy->CredentialBlob, input->CredentialBlob, input->CredentialBlobSize);
        if (!NT_SUCCESS(SystemFunction040(copy->CredentialBlob, copy->CredentialBlobSize, 2))) {
            free_wire_credential(copy);
            return CRED_DENIED;
        }
    }
    if (copy->AttributeCount) {
        copy->Attributes = MIDL_user_allocate(copy->AttributeCount * sizeof(*copy->Attributes));
        if (!copy->Attributes)
            goto no_memory;
        memset(copy->Attributes, 0, copy->AttributeCount * sizeof(*copy->Attributes));
        for (DWORD i = 0; i < copy->AttributeCount; i++) {
            LSAPR_CREDENTIAL_ATTRIBUTE *a = &copy->Attributes[i];
            const LSAPR_CREDENTIAL_ATTRIBUTE *b = &input->Attributes[i];
            a->Keyword = wire_text(b->Keyword);
            a->Flags = b->Flags;
            a->ValueSize = b->ValueSize;
            if (b->ValueSize > 256 || (b->Keyword && !a->Keyword))
                goto no_memory;
            if (b->ValueSize) {
                a->Value = MIDL_user_allocate(b->ValueSize);
                if (!a->Value)
                    goto no_memory;
                memcpy(a->Value, b->Value, b->ValueSize);
            }
        }
    }
    *out = copy;
    return 0;
no_memory:
    free_wire_credential(copy);
    return CRED_NO_MEMORY;
}

static long credential_write(LSAPR_SERVER_NAME server, LSAPR_CRED_TARGET_INFO *info,
                              LSAPR_ENCRYPTED_CREDENTIAL *input, DWORD flags, BOOL domain)
{
    if (!input || input->CredentialBlobSize > 2560 || input->ClearCredentialBlobSize > input->CredentialBlobSize ||
        (input->CredentialBlobSize & 7) || (input->CredentialBlobSize && !input->CredentialBlob) ||
        input->AttributeCount > 64 || (input->AttributeCount && !input->Attributes) || (domain && !info))
        return CRED_INVALID;
    long status = credential_enter(server);
    if (status)
        return status;
    BYTE *plain = nullptr;
    __try {
        LSAPR_ENCRYPTED_CREDENTIAL credential = *input;
        if (input->CredentialBlobSize) {
            plain = SvcAlloc(input->CredentialBlobSize);
            if (!plain) {
                status = CRED_NO_MEMORY;
            } else {
                memcpy(plain, input->CredentialBlob, input->CredentialBlobSize);
                if (!NT_SUCCESS(SystemFunction041(plain, input->CredentialBlobSize, 2)))
                    status = CRED_DENIED;
            }
        }
        credential.CredentialBlob = plain;
        credential.CredentialBlobSize = input->ClearCredentialBlobSize;
        if (!status) {
            BOOL ok = domain ? CredWriteDomainCredentialsW(info, &credential, flags) : CredWriteW(&credential, flags);
            status = ok ? 0 : credential_error(GetLastError());
        }
    } __finally {
        if (plain) {
            memset(plain, 0, input->CredentialBlobSize);
            SvcFree(plain);
        }
        RpcRevertToSelf();
    }
    return status;
}

long WINAPI lsarpc_CredrWrite_s(LSAPR_SERVER_NAME server, LSAPR_ENCRYPTED_CREDENTIAL *credential, unsigned long flags)
{
    return credential_write(server, nullptr, credential, flags, FALSE);
}

long WINAPI lsarpc_CredrWriteDomainCredentials_s(LSAPR_SERVER_NAME server, LSAPR_CRED_TARGET_INFO *info,
                                                LSAPR_ENCRYPTED_CREDENTIAL *credential, unsigned long flags)
{
    return credential_write(server, info, credential, flags, TRUE);
}

static long credential_read(LSAPR_SERVER_NAME server, WCHAR *target, DWORD type, DWORD flags,
                            LSAPR_ENCRYPTED_CREDENTIAL **out, BOOL best)
{
    *out = nullptr;
    long status = credential_enter(server);
    if (status)
        return status;
    LSAPR_ENCRYPTED_CREDENTIAL *credential = nullptr;
    __try {
        BOOL ok = best ? CredFindBestCredentialW(target, type, flags, (PVOID *)&credential)
                       : CredReadW(target, type, flags, (PVOID *)&credential);
        status = ok ? wire_credential(credential, out) : credential_error(GetLastError());
    } __finally {
        if (credential) {
            if (credential->CredentialBlob)
                memset(credential->CredentialBlob, 0, credential->CredentialBlobSize);
            CredFree(credential);
        }
        RpcRevertToSelf();
    }
    return status;
}

long WINAPI lsarpc_CredrRead_s(LSAPR_SERVER_NAME server, unsigned short *target, unsigned long type,
                               unsigned long flags, LSAPR_ENCRYPTED_CREDENTIAL **credential)
{
    return credential_read(server, target, type, flags, credential, FALSE);
}

long WINAPI lsarpc_CredrFindBestCredential_s(LSAPR_SERVER_NAME server, unsigned short *target, unsigned long type,
                                            unsigned long flags, LSAPR_ENCRYPTED_CREDENTIAL **credential)
{
    return credential_read(server, target, type, flags, credential, TRUE);
}

static long credential_array(LSAPR_SERVER_NAME server, PVOID filter, DWORD flags,
                              LSAPR_CREDENTIAL_ARRAY *out, BOOL domain)
{
    out->CredentialCount = 0;
    out->Credentials = nullptr;
    long status = credential_enter(server);
    if (status)
        return status;
    LSAPR_ENCRYPTED_CREDENTIAL **credentials = nullptr;
    DWORD count = 0;
    __try {
        BOOL ok = domain ? CredReadDomainCredentialsW(filter, flags, &count, (PVOID *)&credentials)
                         : CredEnumerateW(filter, flags, &count, (PVOID *)&credentials);
        status = ok ? 0 : credential_error(GetLastError());
        if (!status && count) {
            out->Credentials = MIDL_user_allocate(count * sizeof(*out->Credentials));
            if (!out->Credentials)
                status = CRED_NO_MEMORY;
            else {
                memset(out->Credentials, 0, count * sizeof(*out->Credentials));
                for (DWORD i = 0; !status && i < count; i++) {
                    status = wire_credential(credentials[i], &out->Credentials[i]);
                    if (!status)
                        out->CredentialCount++;
                }
            }
        }
        if (status) {
            for (DWORD i = 0; i < out->CredentialCount; i++)
                free_wire_credential(out->Credentials[i]);
            MIDL_user_free(out->Credentials);
            out->Credentials = nullptr;
            out->CredentialCount = 0;
        }
    } __finally {
        for (DWORD i = 0; credentials && i < count; i++)
            if (credentials[i]->CredentialBlob)
                memset(credentials[i]->CredentialBlob, 0, credentials[i]->CredentialBlobSize);
        CredFree(credentials);
        RpcRevertToSelf();
    }
    return status;
}

long WINAPI lsarpc_CredrEnumerate_s(LSAPR_SERVER_NAME server, unsigned short *filter, unsigned long flags,
                                    LSAPR_CREDENTIAL_ARRAY *out)
{
    return credential_array(server, filter, flags, out, FALSE);
}

long WINAPI lsarpc_CredrReadDomainCredentials_s(LSAPR_SERVER_NAME server, LSAPR_CRED_TARGET_INFO *info,
                                               unsigned long flags, LSAPR_CREDENTIAL_ARRAY *out)
{
    return credential_array(server, info, flags, out, TRUE);
}

long WINAPI lsarpc_CredrDelete_s(LSAPR_SERVER_NAME server, unsigned short *target, unsigned long type,
                                 unsigned long flags)
{
    long status = credential_enter(server);
    if (status)
        return status;
    __try {
        status = CredDeleteW(target, type, flags) ? 0 : credential_error(GetLastError());
    } __finally { RpcRevertToSelf(); }
    return status;
}

long WINAPI lsarpc_CredrGetSessionTypes_s(LSAPR_SERVER_NAME server, unsigned long count, unsigned long *maximum)
{
    if (count > 0x3EF || (count && !maximum))
        return CRED_INVALID;
    for (DWORD i = 0; i < count; i++)
        maximum[i] = 0;
    long status = credential_enter(server);
    if (status)
        return status;
    __try {
        status = CredGetSessionTypes(count, maximum) ? 0 : credential_error(GetLastError());
    } __finally { RpcRevertToSelf(); }
    return status;
}

long WINAPI lsarpc_CredrGetTargetInfo_s(LSAPR_SERVER_NAME server, unsigned short *target, unsigned long flags,
                                        LSAPR_CRED_TARGET_INFO **out)
{
    *out = nullptr;
    long status = credential_enter(server);
    if (status)
        return status;
    LSAPR_CRED_TARGET_INFO *info = nullptr, *copy = nullptr;
    __try {
        status = CredGetTargetInfoW(target, flags, (PVOID *)&info) ? 0 : credential_error(GetLastError());
        if (!status) {
            copy = MIDL_user_allocate(sizeof(*copy));
            if (!copy)
                status = CRED_NO_MEMORY;
            else {
                memset(copy, 0, sizeof(*copy));
                WCHAR **to[] = {&copy->TargetName, &copy->NetbiosServerName, &copy->DnsServerName,
                                 &copy->NetbiosDomainName, &copy->DnsDomainName, &copy->DnsTreeName, &copy->PackageName};
                WCHAR *from[] = {info->TargetName, info->NetbiosServerName, info->DnsServerName,
                                 info->NetbiosDomainName, info->DnsDomainName, info->DnsTreeName, info->PackageName};
                for (DWORD i = 0; i < RTL_NUMBER_OF(to); i++) {
                    *to[i] = wire_text(from[i]);
                    if (from[i] && !*to[i])
                        status = CRED_NO_MEMORY;
                }
                copy->Flags = info->Flags;
                if (info->CredTypeCount) {
                    copy->CredTypes = MIDL_user_allocate(info->CredTypeCount * sizeof(DWORD));
                    if (!copy->CredTypes)
                        status = CRED_NO_MEMORY;
                    else {
                        copy->CredTypeCount = info->CredTypeCount;
                        memcpy(copy->CredTypes, info->CredTypes, copy->CredTypeCount * sizeof(DWORD));
                    }
                }
                if (status) {
                    for (DWORD i = 0; i < RTL_NUMBER_OF(to); i++)
                        MIDL_user_free(*to[i]);
                    MIDL_user_free(copy->CredTypes);
                    MIDL_user_free(copy);
                    copy = nullptr;
                }
            }
        }
        *out = copy;
    } __finally {
        CredFree(info);
        RpcRevertToSelf();
    }
    return status;
}
