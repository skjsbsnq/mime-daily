#include "se.h"
#include <mime/ntse.h>

#define PRIVILEGE_SET_ALL_NECESSARY 1
#define SE_PRIVILEGE_USED_FOR_ACCESS 0x80000000u
#define SE_TAG KI_TAG('S', 'e', 'S', 'c')

void NTAPI SeCaptureSubjectContextEx(PETHREAD thread, PEPROCESS process, PSECURITY_SUBJECT_CONTEXT subject)
{
    *subject = (SECURITY_SUBJECT_CONTEXT){};
    if (!process || (thread && (PEPROCESS)thread->Tcb.Process != process))
        return;
    ObReferenceObject(process);
    subject->ProcessAuditId = process;
    SeLockSubjectContext(subject);
    subject->PrimaryToken = process->Token;
    if (subject->PrimaryToken)
        ObReferenceObject(subject->PrimaryToken);
    if (thread && thread->ImpersonationToken) {
        subject->ClientToken = thread->ImpersonationToken;
        subject->ImpersonationLevel = thread->ImpersonationLevel;
        ObReferenceObject(subject->ClientToken);
    }
    SeUnlockSubjectContext(subject);
}

void NTAPI SeCaptureSubjectContext(PSECURITY_SUBJECT_CONTEXT subject)
{
    SeCaptureSubjectContextEx(PsCurrentThread(), (PEPROCESS)PsCurrentThread()->Tcb.Process, subject);
}

void NTAPI SeReleaseSubjectContext(PSECURITY_SUBJECT_CONTEXT subject)
{
    if (subject->ClientToken)
        ObDereferenceObject(subject->ClientToken);
    if (subject->PrimaryToken)
        ObDereferenceObject(subject->PrimaryToken);
    if (subject->ProcessAuditId)
        ObDereferenceObject(subject->ProcessAuditId);
    *subject = (SECURITY_SUBJECT_CONTEXT){};
}

void NTAPI SeLockSubjectContext(PSECURITY_SUBJECT_CONTEXT subject)
{
    SepLockTokens();
}

void NTAPI SeUnlockSubjectContext(PSECURITY_SUBJECT_CONTEXT subject)
{
    SepUnlockTokens();
}

static ULONG64 enabled_privileges(PSECURITY_SUBJECT_CONTEXT subject)
{
    PTOKEN t = subject->ClientToken ? subject->ClientToken : subject->PrimaryToken;
    if (!t)
        return 0;
    SeLockSubjectContext(subject);
    ULONG64 enabled = t->Present & t->Enabled;
    SeUnlockSubjectContext(subject);
    return enabled;
}

/* each privilege the token has enabled is marked used; all of them or one of them, as the set's control asks. */
BOOLEAN NTAPI SePrivilegeCheck(PPRIVILEGE_SET required, PSECURITY_SUBJECT_CONTEXT subject, KPROCESSOR_MODE mode)
{
    if (mode == KernelMode)
        return TRUE;
    if (subject->ClientToken && subject->ImpersonationLevel < SecurityIdentification)
        return FALSE;
    ULONG64 enabled = enabled_privileges(subject);
    ULONG held = 0;
    for (ULONG i = 0; i < required->PrivilegeCount; i++) {
        LUID luid = required->Privilege[i].Luid;
        if (!luid.HighPart && luid.LowPart < 64 && ((enabled >> luid.LowPart) & 1)) {
            required->Privilege[i].Attributes |= SE_PRIVILEGE_USED_FOR_ACCESS;
            held++;
        }
    }
    return required->Control & PRIVILEGE_SET_ALL_NECESSARY ? held == required->PrivilegeCount : held != 0;
}

BOOLEAN NTAPI SeSinglePrivilegeCheck(LUID privilege, KPROCESSOR_MODE mode)
{
    if (privilege.HighPart || privilege.LowPart >= 64)
        return mode == KernelMode;
    return SepSinglePrivilegeCheck(privilege.LowPart, mode);
}

void NTAPI SeFreePrivileges(PPRIVILEGE_SET privileges)
{
    ExFreePool(privileges);
}

NTSTATUS NTAPI SeCreateAccessStateEx(PETHREAD thread, PEPROCESS process, PACCESS_STATE state, PAUX_ACCESS_DATA aux,
                                     ACCESS_MASK desired, PGENERIC_MAPPING mapping)
{
    memset(state, 0, sizeof(*state));
    memset(aux, 0, sizeof(*aux));
    if (mapping) {
        aux->GenericMapping = *mapping;
        RtlMapGenericMask(&desired, mapping);
    }
    state->AuxData = aux;
    state->RemainingDesiredAccess = state->OriginalDesiredAccess = desired;
    ULONG64 operation_id = SepAllocateLuid();
    memcpy(&state->OperationID, &operation_id, sizeof(operation_id));
    state->Privileges.InitialPrivilegeSet.Control = 0;
    aux->PrivilegesUsed = &state->Privileges.PrivilegeSet;
    SeCaptureSubjectContextEx(thread, process, &state->SubjectSecurityContext);
    if (!state->SubjectSecurityContext.PrimaryToken) {
        SeReleaseSubjectContext(&state->SubjectSecurityContext);
        return STATUS_NO_TOKEN;
    }
    PSECURITY_SUBJECT_CONTEXT subject = &state->SubjectSecurityContext;
    SeLockSubjectContext(subject);
    PTOKEN effective = SeQuerySubjectContextToken(subject);
    ULONG64 enabled = 0;
    if (!subject->ClientToken || subject->ImpersonationLevel >= SecurityImpersonation)
        enabled = effective->Enabled & effective->Present;
    if (effective->Flags & TOKEN_IS_RESTRICTED)
        state->Flags |= TOKEN_IS_RESTRICTED_ACCESS;
    if (effective->Flags & TOKEN_IS_FILTERED)
        state->Flags |= TOKEN_IS_FILTERED_ACCESS;
    if ((enabled >> SE_BACKUP_PRIVILEGE) & 1)
        state->Flags |= TOKEN_HAS_BACKUP_PRIVILEGE;
    if ((enabled >> SE_RESTORE_PRIVILEGE) & 1)
        state->Flags |= TOKEN_HAS_RESTORE_PRIVILEGE;
    SeUnlockSubjectContext(subject);
    if ((enabled >> SE_CHANGE_NOTIFY_PRIVILEGE) & 1)
        state->Flags |= TOKEN_HAS_TRAVERSE_PRIVILEGE;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI SeCreateAccessState(PACCESS_STATE state, PAUX_ACCESS_DATA aux, ACCESS_MASK desired,
                                   PGENERIC_MAPPING mapping)
{
    return SeCreateAccessStateEx(PsCurrentThread(), (PEPROCESS)PsCurrentThread()->Tcb.Process, state, aux, desired, mapping);
}

void NTAPI SeDeleteAccessState(PACCESS_STATE state)
{
    PAUX_ACCESS_DATA aux = state->AuxData;
    if (state->PrivilegesAllocated && aux && aux->PrivilegesUsed)
        ExFreePool(aux->PrivilegesUsed);
    if (state->ObjectName.Buffer)
        ExFreePool(state->ObjectName.Buffer);
    if (state->ObjectTypeName.Buffer)
        ExFreePool(state->ObjectTypeName.Buffer);
    SeReleaseSubjectContext(&state->SubjectSecurityContext);
}

/* the set grows past the three it starts with into pool, which the state frees when it goes. */
NTSTATUS NTAPI SeAppendPrivileges(PACCESS_STATE state, PPRIVILEGE_SET privileges)
{
    PAUX_ACCESS_DATA aux = state->AuxData;
    PPRIVILEGE_SET current = aux->PrivilegesUsed;
    if (privileges->PrivilegeCount > 0xffffffffu - current->PrivilegeCount)
        return STATUS_INVALID_PARAMETER;
    ULONG count = current->PrivilegeCount + privileges->PrivilegeCount;
    if (count > INITIAL_PRIVILEGE_COUNT) {
        PPRIVILEGE_SET grown = ExAllocatePool2(POOL_FLAG_PAGED, 8 + count * sizeof(LUID_AND_ATTRIBUTES), SE_TAG);
        if (!grown)
            return STATUS_INSUFFICIENT_RESOURCES;
        memcpy(grown, current, 8 + current->PrivilegeCount * sizeof(LUID_AND_ATTRIBUTES));
        memcpy(&grown->Privilege[current->PrivilegeCount], privileges->Privilege,
               privileges->PrivilegeCount * sizeof(LUID_AND_ATTRIBUTES));
        if (state->PrivilegesAllocated)
            ExFreePool(current);
        aux->PrivilegesUsed = current = grown;
        state->PrivilegesAllocated = TRUE;
    } else {
        memmove(&current->Privilege[current->PrivilegeCount], privileges->Privilege,
                privileges->PrivilegeCount * sizeof(LUID_AND_ATTRIBUTES));
    }
    current->PrivilegeCount = count;
    return STATUS_SUCCESS;
}
