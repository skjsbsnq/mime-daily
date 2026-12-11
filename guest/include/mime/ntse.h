#ifndef MIME_NTSE_H
#define MIME_NTSE_H

#include <mime/ddk.h>
#include <mime/ntrtlsec.h>

typedef PVOID PACCESS_TOKEN;
typedef ULONG SECURITY_IMPERSONATION_LEVEL, *PSECURITY_IMPERSONATION_LEVEL;
typedef struct EJOB *PESILO;
typedef void(NTAPI *SILO_CONTEXT_CLEANUP_CALLBACK)(PVOID context);

typedef struct _LUID_AND_ATTRIBUTES {
    LUID Luid;
    ULONG Attributes;
} LUID_AND_ATTRIBUTES, *PLUID_AND_ATTRIBUTES;

typedef struct _PRIVILEGE_SET {
    ULONG PrivilegeCount;
    ULONG Control;
    LUID_AND_ATTRIBUTES Privilege[1];
} PRIVILEGE_SET, *PPRIVILEGE_SET;

#define INITIAL_PRIVILEGE_COUNT 3

typedef struct _INITIAL_PRIVILEGE_SET {
    ULONG PrivilegeCount;
    ULONG Control;
    LUID_AND_ATTRIBUTES Privilege[INITIAL_PRIVILEGE_COUNT];
} INITIAL_PRIVILEGE_SET, *PINITIAL_PRIVILEGE_SET;

typedef struct _SECURITY_SUBJECT_CONTEXT {
    PACCESS_TOKEN ClientToken;
    SECURITY_IMPERSONATION_LEVEL ImpersonationLevel;
    PACCESS_TOKEN PrimaryToken;
    PVOID ProcessAuditId;
} SECURITY_SUBJECT_CONTEXT, *PSECURITY_SUBJECT_CONTEXT;

#define SeQuerySubjectContextToken(s) ((s)->ClientToken ? (s)->ClientToken : (s)->PrimaryToken)

/* ACCESS_STATE.Flags. */
#define TOKEN_HAS_TRAVERSE_PRIVILEGE 0x0001
#define TOKEN_HAS_BACKUP_PRIVILEGE 0x0002
#define TOKEN_HAS_RESTORE_PRIVILEGE 0x0004
#define TOKEN_HAS_ADMIN_GROUP 0x0008
#define TOKEN_IS_RESTRICTED_ACCESS 0x0010
#define TOKEN_IS_FILTERED_ACCESS 0x0800
#define SE_BACKUP_PRIVILEGES_CHECKED 0x0010

typedef struct _ACCESS_STATE {
    LUID OperationID;
    BOOLEAN SecurityEvaluated;
    BOOLEAN GenerateAudit;
    BOOLEAN GenerateOnClose;
    BOOLEAN PrivilegesAllocated;
    ULONG Flags;
    ACCESS_MASK RemainingDesiredAccess;
    ACCESS_MASK PreviouslyGrantedAccess;
    ACCESS_MASK OriginalDesiredAccess;
    SECURITY_SUBJECT_CONTEXT SubjectSecurityContext;
    PSECURITY_DESCRIPTOR SecurityDescriptor;
    PVOID AuxData;
    union {
        INITIAL_PRIVILEGE_SET InitialPrivilegeSet;
        PRIVILEGE_SET PrivilegeSet;
    } Privileges;
    BOOLEAN AuditPrivileges;
    UNICODE_STRING ObjectName;
    UNICODE_STRING ObjectTypeName;
} ACCESS_STATE, *PACCESS_STATE;

/* what AccessState->AuxData points to, which the caller allocates beside the access state. */
typedef struct _AUX_ACCESS_DATA {
    PPRIVILEGE_SET PrivilegesUsed;
    GENERIC_MAPPING GenericMapping;
    ACCESS_MASK AccessesToAudit;
    ACCESS_MASK MaximumAuditMask;
    GUID TransactionId;
    PSECURITY_DESCRIPTOR NewSecurityDescriptor;
    PSECURITY_DESCRIPTOR ExistingSecurityDescriptor;
    PSECURITY_DESCRIPTOR ParentSecurityDescriptor;
    PVOID DeRefSecurityDescriptor;
    void(NTAPI *DeRefRoutine)(PSECURITY_DESCRIPTOR descriptor);
    ULONG AccessReasons[32];
    BOOLEAN GenerateStagingEvents;
} AUX_ACCESS_DATA, *PAUX_ACCESS_DATA;

NTKERNELAPI void NTAPI SeCaptureSubjectContext(PSECURITY_SUBJECT_CONTEXT subject);
NTKERNELAPI void NTAPI SeCaptureSubjectContextEx(PETHREAD thread, PEPROCESS process, PSECURITY_SUBJECT_CONTEXT subject);
NTKERNELAPI void NTAPI SeReleaseSubjectContext(PSECURITY_SUBJECT_CONTEXT subject);
NTKERNELAPI void NTAPI SeLockSubjectContext(PSECURITY_SUBJECT_CONTEXT subject);
NTKERNELAPI void NTAPI SeUnlockSubjectContext(PSECURITY_SUBJECT_CONTEXT subject);
NTKERNELAPI BOOLEAN NTAPI SeAccessCheck(PSECURITY_DESCRIPTOR descriptor, PSECURITY_SUBJECT_CONTEXT subject,
                                        BOOLEAN locked, ACCESS_MASK desired, ACCESS_MASK previous,
                                        PPRIVILEGE_SET *privileges, PGENERIC_MAPPING mapping, KPROCESSOR_MODE mode,
                                        PACCESS_MASK granted, PNTSTATUS status);
NTKERNELAPI BOOLEAN NTAPI SePrivilegeCheck(PPRIVILEGE_SET required, PSECURITY_SUBJECT_CONTEXT subject,
                                           KPROCESSOR_MODE mode);
NTKERNELAPI BOOLEAN NTAPI SeSinglePrivilegeCheck(LUID privilege, KPROCESSOR_MODE mode);
NTKERNELAPI void NTAPI SeFreePrivileges(PPRIVILEGE_SET privileges);
NTKERNELAPI NTSTATUS NTAPI SeCreateAccessState(PACCESS_STATE state, PAUX_ACCESS_DATA aux, ACCESS_MASK desired,
                                               PGENERIC_MAPPING mapping);
NTKERNELAPI NTSTATUS NTAPI SeCreateAccessStateEx(PETHREAD thread, PEPROCESS process, PACCESS_STATE state,
                                                 PAUX_ACCESS_DATA aux, ACCESS_MASK desired, PGENERIC_MAPPING mapping);
NTKERNELAPI void NTAPI SeDeleteAccessState(PACCESS_STATE state);
NTKERNELAPI NTSTATUS NTAPI SeAppendPrivileges(PACCESS_STATE state, PPRIVILEGE_SET privileges);

NTKERNELAPI BOOLEAN NTAPI ObCheckObjectAccess(PVOID object, PACCESS_STATE state, BOOLEAN type_locked,
                                             KPROCESSOR_MODE mode, PNTSTATUS access_status);
NTKERNELAPI NTSTATUS NTAPI SeGetCachedSigningLevel(PFILE_OBJECT file, PULONG flags, PUCHAR level, PUCHAR thumbprint,
                                                  PULONG thumbprint_size, PULONG algorithm);

NTKERNELAPI PESILO NTAPI PsGetHostSilo(void);
NTKERNELAPI BOOLEAN NTAPI PsIsHostSilo(PESILO silo);
NTKERNELAPI NTSTATUS NTAPI PsAllocSiloContextSlot(ULONG_PTR reserved, PULONG slot);
NTKERNELAPI NTSTATUS NTAPI PsFreeSiloContextSlot(ULONG slot);
NTKERNELAPI NTSTATUS NTAPI PsCreateSiloContext(PESILO silo, ULONG size, POOL_TYPE type, SILO_CONTEXT_CLEANUP_CALLBACK cleanup,
                                   PVOID *context);
NTKERNELAPI void NTAPI PsReferenceSiloContext(PVOID context);
NTKERNELAPI void NTAPI PsDereferenceSiloContext(PVOID context);
NTKERNELAPI NTSTATUS NTAPI PsInsertSiloContext(PESILO silo, ULONG slot, PVOID context);
NTKERNELAPI NTSTATUS NTAPI PsInsertPermanentSiloContext(PESILO silo, ULONG slot, PVOID context);
NTKERNELAPI NTSTATUS NTAPI PsGetSiloContext(PESILO silo, ULONG slot, PVOID *context);
NTKERNELAPI NTSTATUS NTAPI PsGetPermanentSiloContext(PESILO silo, ULONG slot, PVOID *context);
NTKERNELAPI NTSTATUS NTAPI PsMakeSiloContextPermanent(PESILO silo, ULONG slot);
NTKERNELAPI NTSTATUS NTAPI PsRemoveSiloContext(PESILO silo, ULONG slot, PVOID *removed);
NTKERNELAPI NTSTATUS NTAPI PsReplaceSiloContext(PESILO silo, ULONG slot, PVOID context, PVOID *old);

NTKERNELAPI NTSTATUS NTAPI SeCaptureSecurityDescriptor(PSECURITY_DESCRIPTOR input, KPROCESSOR_MODE mode, ULONG pool_type,
                                           BOOLEAN force, PSECURITY_DESCRIPTOR *output);
NTKERNELAPI void NTAPI SeReleaseSecurityDescriptor(PSECURITY_DESCRIPTOR captured, KPROCESSOR_MODE mode, BOOLEAN force);
NTKERNELAPI NTSTATUS NTAPI SeAssignSecurityEx(PSECURITY_DESCRIPTOR parent, PSECURITY_DESCRIPTOR explicit_descriptor,
                                  PSECURITY_DESCRIPTOR *result, GUID *object_type, BOOLEAN directory, ULONG flags,
                                  PSECURITY_SUBJECT_CONTEXT subject, PGENERIC_MAPPING mapping, ULONG pool_type);
NTKERNELAPI NTSTATUS NTAPI SeAssignSecurity(PSECURITY_DESCRIPTOR parent, PSECURITY_DESCRIPTOR explicit_descriptor,
                                PSECURITY_DESCRIPTOR *result, BOOLEAN directory, PSECURITY_SUBJECT_CONTEXT subject,
                                PGENERIC_MAPPING mapping, ULONG pool_type);
NTKERNELAPI NTSTATUS NTAPI SeDeassignSecurity(PSECURITY_DESCRIPTOR *descriptor);
NTKERNELAPI NTSTATUS NTAPI SeQuerySecurityDescriptorInfo(SECURITY_INFORMATION * information, PSECURITY_DESCRIPTOR buffer,
                                             PULONG length, PSECURITY_DESCRIPTOR *object_descriptor);
NTKERNELAPI NTSTATUS NTAPI SeSetSecurityDescriptorInfoEx(PVOID object, SECURITY_INFORMATION * information,
                                             PSECURITY_DESCRIPTOR modification,
                                             PSECURITY_DESCRIPTOR *object_descriptor, ULONG flags, ULONG pool_type,
                                             PGENERIC_MAPPING mapping);
NTKERNELAPI NTSTATUS NTAPI SeSetSecurityDescriptorInfo(PVOID object, SECURITY_INFORMATION * information,
                                           PSECURITY_DESCRIPTOR modification, PSECURITY_DESCRIPTOR *object_descriptor,
                                           ULONG pool_type, PGENERIC_MAPPING mapping);
NTKERNELAPI BOOLEAN NTAPI SeValidSecurityDescriptor(ULONG length, PSECURITY_DESCRIPTOR descriptor);
NTKERNELAPI NTSTATUS NTAPI SeConvertStringSecurityDescriptorToSecurityDescriptor(PCUNICODE_STRING text, ULONG revision,
                                                                     PSECURITY_DESCRIPTOR *sd, PULONG size);
NTKERNELAPI NTSTATUS NTAPI SeConvertStringSidToSid(PCWSTR text, PSID *sid);
NTKERNELAPI NTSTATUS NTAPI SeConvertSecurityDescriptorToStringSecurityDescriptor(PSECURITY_DESCRIPTOR sd, ULONG revision,
                                                                     ULONG info, PWSTR *text, PULONG length);
NTKERNELAPI NTSTATUS NTAPI SeConvertSidToStringSid(PSID sid, PWSTR *text);
NTKERNELAPI NTSTATUS NTAPI RtlConvertSidToUnicodeString(PUNICODE_STRING string, PSID sid, BOOLEAN allocate);

#endif
