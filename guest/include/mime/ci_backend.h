#ifndef MIME_CI_BACKEND_H
#define MIME_CI_BACKEND_H
#include <mime/ddk.h>

/* Private linkage from CI.dll to the kernel policy owner. No callback
 * table or caller-selected trust provider crosses this boundary. */
NTKERNELAPI NTSTATUS NTAPI SeCiValidateFileObject(PFILE_OBJECT file, ULONG flags, UCHAR level, PVOID signer,
                                                  PVOID tsa, PLARGE_INTEGER time, PUCHAR digest,
                                                  PULONG size, PULONG algorithm);
NTKERNELAPI NTSTATUS NTAPI SeCiCheckSignedFile(PVOID hash, SIZE_T size, ULONG algorithm, PVOID table,
                                               ULONG table_size, PVOID signer, PLARGE_INTEGER time, PVOID tsa);
NTKERNELAPI NTSTATUS NTAPI SeCiVerifyHashInCatalog(PVOID hash, SIZE_T size, ULONG algorithm, BOOLEAN reload,
                                                   ULONG flags, ULONG policy_flags, PVOID signer,
                                                   PUNICODE_STRING name, PLARGE_INTEGER time, PVOID tsa);
#endif
