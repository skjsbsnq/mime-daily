#pragma once
#include <mime/ddk.h>

typedef struct _SD_BLOB TM_SD;
NTSTATUS ObReferenceSecurity(PVOID object, TM_SD **sd);
NTSTATUS SeSdFromBytes(const void *descriptor, ULONG length, TM_SD **sd);
void SeSdDereference(TM_SD *sd);
const void *TmpDescriptorBytes(TM_SD *sd, PULONG length);
NTSTATUS ObStoreDefaultSecurity(PVOID object, TM_SD *sd);
NTSTATUS TmpPutSecurity(PVOID object, PVOID descriptor);

NTSTATUS TmpAuthorizeRename(TM_SD *sd);
