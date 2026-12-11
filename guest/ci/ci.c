#include <mime/ddk.h>
#include <mime/ci_backend.h>
#include <mime/ntrtlsec.h>

/* Windows 11 26300 private callback-block layout. */
#define CI_CALLBACK_SIZE 0x110
#define CI_CALLBACK_VERSION 0x0A000010
#define CI_CHAIN_TAG 0x72634943u /* 'CIcr' */

/* The supported file-verification interface is the typed CiValidateFileObject
 * export below. The private callbacks need a verified image context that binds
 * header validation, image-data validation and revalidation together. */
NTSTATUS NTAPI CiInitialize(ULONG options, PVOID a2, ULONG a3, PVOID callbacks, PVOID private_apis)
{
    const UCHAR *block = callbacks;
    if (!block || *(const ULONG *)block != CI_CALLBACK_SIZE)
        return STATUS_INVALID_PARAMETER;
    if (*(const ULONG *)(block + 0x108) != CI_CALLBACK_VERSION)
        return STATUS_REVISION_MISMATCH;
    return STATUS_NOT_SUPPORTED;
}

/* ------------------------------------------------------------------ the driver facing checks */

NTSTATUS NTAPI CiCheckSignedFile(PVOID hash, SIZE_T hash_size, ULONG algorithm, PVOID certificate, ULONG cert_size,
                                 PVOID policy, PLARGE_INTEGER signing_time, PVOID tsa_policy)
{
    return SeCiCheckSignedFile(hash, hash_size, algorithm, certificate, cert_size, policy, signing_time, tsa_policy);
}

NTSTATUS NTAPI CiVerifyHashInCatalog(PVOID hash, SIZE_T hash_size, ULONG algorithm, BOOLEAN reload, ULONG flags,
                                     ULONG policy_flags, PVOID signer_policy, PUNICODE_STRING catalog_name,
                                     PLARGE_INTEGER signing_time, PVOID tsa_policy)
{
    return SeCiVerifyHashInCatalog(hash, hash_size, algorithm, reload, flags, policy_flags, signer_policy,
                                   catalog_name, signing_time, tsa_policy);
}

NTSTATUS NTAPI CiValidateFileObject(PFILE_OBJECT file, ULONG policy_flags, UCHAR requested_level, PVOID signer_policy,
                                    PVOID tsa_policy, PLARGE_INTEGER signing_time, PUCHAR thumbprint,
                                    PULONG thumbprint_size, PULONG thumbprint_algorithm)
{
    return SeCiValidateFileObject(file, policy_flags, requested_level, signer_policy, tsa_policy, signing_time,
                                  thumbprint, thumbprint_size, thumbprint_algorithm);
}

NTSTATUS NTAPI CiFindPageHashesInCatalog(PVOID a1, PVOID a2, PVOID a3, PVOID a4, PVOID a5, PVOID a6, PVOID a7)
{
    return STATUS_NOT_FOUND;
}

NTSTATUS NTAPI CiFindPageHashesInSignedFile(PVOID a1, PVOID a2, PVOID a3, PVOID a4, PVOID a5, PVOID a6, PVOID a7)
{
    return STATUS_NOT_FOUND;
}

NTSTATUS NTAPI CiGetPKCS7DigestIdx(PVOID a1, PVOID a2, PVOID a3, PVOID a4)
{
    return STATUS_NOT_SUPPORTED;
}

/* frees a PolicyInfo block allocated by CiValidateFileObject, matching MincryptFreePolicyInfo in ci.dll 26300. */
void NTAPI CiFreePolicyInfo(PVOID policy)
{
    if (!policy || *(PULONG)policy == 0)
        return;
    PVOID chain = *(PVOID *)((PUCHAR)policy + 0x10);
    if (chain)
        ExFreePoolWithTag(chain, CI_CHAIN_TAG);
    ULONG64 *q = policy;
    for (ULONG i = 0; i < 6; i++)
        q[i] = 0;
}

NTSTATUS NTAPI DllInitialize(PUNICODE_STRING registry)
{
    (void)registry;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI DllUnload(void)
{
    return STATUS_SUCCESS;
}

/* This image supplies library imports only. */
NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    (void)driver;
    (void)registry;
    return STATUS_UNSUCCESSFUL;
}
