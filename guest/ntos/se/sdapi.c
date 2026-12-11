#include "se.h"
#include <mime/ntse.h>

/*
 * the descriptor routines of drivers over mime's shared blobs: what a driver holds is a self relative copy in pool,
 * which it frees itself or through SeDeassignSecurity and SeReleaseSecurityDescriptor.
 */
#define STATUS_NO_SECURITY_ON_OBJECT_ ((NTSTATUS)0xC00000D7L)
#define STATUS_INVALID_SECURITY_DESCR_ ((NTSTATUS)0xC0000079L)
#define SE_SD_TAG KI_TAG('S', 'e', 'S', 'd')

static NTSTATUS pool_copy(const SD_BLOB *sd, POOL_TYPE type, PSECURITY_DESCRIPTOR *out)
{
    PVOID copy = ExAllocatePool2(type & 1 ? POOL_FLAG_PAGED : POOL_FLAG_NON_PAGED, sd->Length, SE_SD_TAG);
    if (!copy)
        return STATUS_INSUFFICIENT_RESOURCES;
    memcpy(copy, sd->Data, sd->Length);
    *out = copy;
    return STATUS_SUCCESS;
}

/* a self relative descriptor of a driver, as a blob. NULL stays NULL. */
static NTSTATUS blob_of(PSECURITY_DESCRIPTOR descriptor, SD_BLOB **out)
{
    *out = nullptr;
    if (!descriptor)
        return STATUS_SUCCESS;
    return SeSdCapture(descriptor, KernelMode, out);
}

/* a kernel caller that does not force the copy keeps its own descriptor. */
NTSTATUS NTAPI SeCaptureSecurityDescriptor(PSECURITY_DESCRIPTOR input, KPROCESSOR_MODE mode, ULONG pool_type,
                                           BOOLEAN force, PSECURITY_DESCRIPTOR *output)
{
    *output = nullptr;
    if (!input) {
        *output = nullptr;
        return STATUS_SUCCESS;
    }
    if (mode == KernelMode && !force) {
        *output = input;
        return STATUS_SUCCESS;
    }
    SD_BLOB *sd;
    NTSTATUS status = SeSdCapture(input, mode, &sd);
    if (!NT_SUCCESS(status))
        return status;
    status = pool_copy(sd, (POOL_TYPE)pool_type, output);
    SeSdDereference(sd);
    return status;
}

void NTAPI SeReleaseSecurityDescriptor(PSECURITY_DESCRIPTOR captured, KPROCESSOR_MODE mode, BOOLEAN force)
{
    if (captured && (mode != KernelMode || force))
        ExFreePool(captured);
}

NTSTATUS NTAPI SeAssignSecurityEx(PSECURITY_DESCRIPTOR parent, PSECURITY_DESCRIPTOR explicit_descriptor,
                                  PSECURITY_DESCRIPTOR *result, GUID *object_type, BOOLEAN directory, ULONG flags,
                                  PSECURITY_SUBJECT_CONTEXT subject, PGENERIC_MAPPING mapping, ULONG pool_type)
{
    *result = nullptr;
    if (object_type || flags)
        return STATUS_NOT_SUPPORTED;
    if (!subject || !mapping || !SeQuerySubjectContextToken(subject))
        return STATUS_INVALID_PARAMETER;
    if (subject->ClientToken && subject->ImpersonationLevel < SecurityImpersonation)
        return STATUS_BAD_IMPERSONATION_LEVEL;
    SD_BLOB *parent_blob, *creator, *made = nullptr;
    NTSTATUS status = blob_of(parent, &parent_blob);
    if (!NT_SUCCESS(status))
        return status;
    status = blob_of(explicit_descriptor, &creator);
    if (NT_SUCCESS(status)) {
        PTOKEN token = subject->ClientToken ? subject->ClientToken : subject->PrimaryToken;
        status = SeSdAssignForSubject(parent_blob, creator, (SD_MAPPING)mapping, directory, UserMode, token, &made);
    }
    if (NT_SUCCESS(status)) {
        status = pool_copy(made, (POOL_TYPE)pool_type, result);
        SeSdDereference(made);
    }
    if (creator)
        SeSdDereference(creator);
    if (parent_blob)
        SeSdDereference(parent_blob);
    return status;
}

NTSTATUS NTAPI SeAssignSecurity(PSECURITY_DESCRIPTOR parent, PSECURITY_DESCRIPTOR explicit_descriptor,
                                PSECURITY_DESCRIPTOR *result, BOOLEAN directory, PSECURITY_SUBJECT_CONTEXT subject,
                                PGENERIC_MAPPING mapping, ULONG pool_type)
{
    return SeAssignSecurityEx(parent, explicit_descriptor, result, nullptr, directory, 0, subject, mapping, pool_type);
}

NTSTATUS NTAPI SeDeassignSecurity(PSECURITY_DESCRIPTOR *descriptor)
{
    if (*descriptor)
        ExFreePool(*descriptor);
    *descriptor = nullptr;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI SeQuerySecurityDescriptorInfo(SECURITY_INFORMATION * information, PSECURITY_DESCRIPTOR buffer,
                                             PULONG length, PSECURITY_DESCRIPTOR *object_descriptor)
{
    SD_BLOB *sd;
    NTSTATUS status = blob_of(*object_descriptor, &sd);
    if (!NT_SUCCESS(status))
        return status;
    status = SeSdQuery(*information, sd, buffer, length);
    if (sd)
        SeSdDereference(sd);
    return status;
}

/* the object's descriptor is replaced by a new pool copy and the old one freed, as windows does. */
NTSTATUS NTAPI SeSetSecurityDescriptorInfoEx(PVOID object, SECURITY_INFORMATION * information,
                                             PSECURITY_DESCRIPTOR modification,
                                             PSECURITY_DESCRIPTOR *object_descriptor, ULONG flags, ULONG pool_type,
                                             PGENERIC_MAPPING mapping)
{
    if (flags)
        return STATUS_NOT_SUPPORTED;
    SD_BLOB *old, *change, *made = nullptr;
    NTSTATUS status = blob_of(*object_descriptor, &old);
    if (!NT_SUCCESS(status))
        return status;
    if (!old)
        return STATUS_NO_SECURITY_ON_OBJECT_;
    status = blob_of(modification, &change);
    if (NT_SUCCESS(status) && !change)
        status = STATUS_INVALID_SECURITY_DESCR_;
    if (NT_SUCCESS(status))
        status = SeSdSet(*information, change, old, (SD_MAPPING)mapping, KeGetPreviousMode(), &made);
    PSECURITY_DESCRIPTOR replaced = nullptr;
    if (NT_SUCCESS(status)) {
        status = pool_copy(made, (POOL_TYPE)pool_type, &replaced);
        SeSdDereference(made);
    }
    if (NT_SUCCESS(status)) {
        ExFreePool(*object_descriptor);
        *object_descriptor = replaced;
    }
    if (change)
        SeSdDereference(change);
    SeSdDereference(old);
    return status;
}

NTSTATUS NTAPI SeSetSecurityDescriptorInfo(PVOID object, SECURITY_INFORMATION * information,
                                           PSECURITY_DESCRIPTOR modification, PSECURITY_DESCRIPTOR *object_descriptor,
                                           ULONG pool_type, PGENERIC_MAPPING mapping)
{
    return SeSetSecurityDescriptorInfoEx(object, information, modification, object_descriptor, 0, pool_type, mapping);
}

BOOLEAN NTAPI SeValidSecurityDescriptor(ULONG length, PSECURITY_DESCRIPTOR descriptor)
{
    return length >= 20 && (((SECURITY_DESCRIPTOR_RELATIVE *)descriptor)->Control & SE_SELF_RELATIVE) &&
           RtlValidRelativeSecurityDescriptor(descriptor, length, 0);
}
