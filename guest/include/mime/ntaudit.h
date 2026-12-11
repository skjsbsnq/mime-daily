#pragma once
#include <mime/ddk.h>
#include <mime/ntrtlsec.h>

/* audit records drivers build with SeSetAuditParameter and send with SeReportSecurityEventWithSubCategory. */
#define SE_MAX_AUDIT_PARAMETERS 32

typedef struct _SE_ADT_PARAMETER_ARRAY_ENTRY {
    ULONG Type;
    ULONG Length;
    ULONG_PTR Data[2];
    PVOID Address;
} SE_ADT_PARAMETER_ARRAY_ENTRY, *PSE_ADT_PARAMETER_ARRAY_ENTRY;

typedef struct _SE_ADT_PARAMETER_ARRAY {
    ULONG CategoryId;
    ULONG AuditId;
    ULONG ParameterCount;
    ULONG Length;
    USHORT FlatSubCategoryId;
    USHORT Type;
    ULONG Flags;
    SE_ADT_PARAMETER_ARRAY_ENTRY Parameters[SE_MAX_AUDIT_PARAMETERS];
} SE_ADT_PARAMETER_ARRAY, *PSE_ADT_PARAMETER_ARRAY;

NTKERNELAPI NTSTATUS NTAPI SeSetAuditParameter(PSE_ADT_PARAMETER_ARRAY parameters, ULONG type, ULONG index, PVOID data);
NTKERNELAPI NTSTATUS NTAPI SeReportSecurityEventWithSubCategory(ULONG flags, PUNICODE_STRING source, PSID user,
                                                    PSE_ADT_PARAMETER_ARRAY parameters, ULONG subcategory);
NTKERNELAPI NTSTATUS NTAPI SeReportSecurityEvent(ULONG flags, PUNICODE_STRING source, PSID user, PSE_ADT_PARAMETER_ARRAY parameters);
