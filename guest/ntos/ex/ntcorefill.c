/* B8: selected missing NT system services from upstream 0d5e80be, built on local kernel primitives. */
#include "../ntos.h"
#include "../se/se.h"
#include <mime/ntse.h>
#ifndef SE_CREATE_PERMANENT_PRIVILEGE
#define SE_CREATE_PERMANENT_PRIVILEGE 16u
#endif
#define B8_PRIVILEGE_SET_ALL_NECESSARY 1u

/* NtCompareObjects returns STATUS_NOT_SAME_OBJECT (0xC0000243) when both handles are valid but distinct. */
#define B8_STATUS_NOT_SAME_OBJECT ((NTSTATUS)0xC0000243L)

NTSTATUS NTAPI NtGetCurrentProcessorNumberEx(PVOID proc_number)
{
    struct
    {
        USHORT Group;
        UCHAR Number;
        UCHAR Reserved;
    } num = {0, (UCHAR)KeGetCurrentPrcb()->Number, 0};
    if (!proc_number)
        return STATUS_INVALID_PARAMETER;
    return KiCopyToUser(proc_number, &num, sizeof(num));
}

NTSTATUS NTAPI NtCompareObjects(HANDLE first, HANDLE second)
{
    KPROCESSOR_MODE mode = KeGetPreviousMode();
    PVOID a = nullptr, b = nullptr;
    NTSTATUS status = ObReferenceHandle(first, nullptr, mode, &a, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    status = ObReferenceHandle(second, nullptr, mode, &b, nullptr);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(a);
        return status;
    }
    status = a == b ? STATUS_SUCCESS : B8_STATUS_NOT_SAME_OBJECT;
    ObDereferenceObject(b);
    ObDereferenceObject(a);
    return status;
}

NTSTATUS NTAPI NtCreateDirectoryObjectEx(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes,
                                         HANDLE shadow_directory, ULONG flags)
{
    if (flags & ~1u)
        return STATUS_INVALID_PARAMETER;
    if (shadow_directory) {
        PVOID shadow = nullptr;
        NTSTATUS st = ObReferenceHandleFor(shadow_directory, DIRECTORY_QUERY, ObDirectoryType, KeGetPreviousMode(), &shadow);
        if (!NT_SUCCESS(st))
            return st;
        ObDereferenceObject(shadow);
    }
    return NtCreateDirectoryObject(handle, access, attributes);
}

NTSTATUS NTAPI NtSetInformationSymbolicLink(HANDLE handle, ULONG klass, PVOID info, ULONG length)
{
    /* Windows only honors SYMBOLIC_LINK_FLAGS via NtCreateSymbolicLinkEx; class 1 (flags) is read-only there. */
    if (klass != 1)
        return STATUS_INVALID_INFO_CLASS;
    if (!info || length < sizeof(ULONG))
        return STATUS_INFO_LENGTH_MISMATCH;
    ULONG val = 0;
    NTSTATUS status = KiCopyFromUser(&val, info, sizeof(val));
    if (!NT_SUCCESS(status))
        return status;
    /* Validate the handle and access; existing local symlink flags are immutable once created. */
    POBJECT_SYMBOLIC_LINK link = nullptr;
    status = ObReferenceHandleFor(handle, SYMBOLIC_LINK_QUERY, ObSymbolicLinkType, KeGetPreviousMode(), (PVOID *)&link);
    if (!NT_SUCCESS(status))
        return status;
    ObDereferenceObject(link);
    (void)val;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI NtMakePermanentObject(HANDLE handle)
{
    KPROCESSOR_MODE mode = KeGetPreviousMode();
    if (!SepSinglePrivilegeCheck(SE_CREATE_PERMANENT_PRIVILEGE, mode))
        return STATUS_PRIVILEGE_NOT_HELD;
    PVOID object = nullptr;
    NTSTATUS status = ObReferenceHandle(handle, nullptr, mode, &object, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    OBJECT_HEADER *h = OBJECT_TO_HEADER(object);
    if (!(__atomic_fetch_or(&h->Flags, OB_FLAG_PERMANENT, __ATOMIC_ACQ_REL) & OB_FLAG_PERMANENT))
        ObReferenceObject(object);
    ObDereferenceObject(object);
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI NtAlertThreadByThreadIdEx(HANDLE id, PVOID lock)
{
    (void)lock;
    return NtAlertThreadByThreadId(id);
}

NTSTATUS NTAPI NtPrivilegeCheck(HANDLE handle, PVOID set, PBOOLEAN result)
{
    if (!set || !result)
        return STATUS_INVALID_PARAMETER;
    ULONG hdr[2];
    NTSTATUS status = KiCopyFromUser(hdr, set, sizeof(hdr));
    if (!NT_SUCCESS(status))
        return status;
    ULONG count = hdr[0];
    if (count > 1024)
        return STATUS_INVALID_PARAMETER;
    PTOKEN token = nullptr;
    status = SepReferenceTokenByHandle(handle, TOKEN_QUERY, &token, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    if (token->Type == TokenImpersonation && token->ImpersonationLevel < SecurityIdentification) {
        ObDereferenceObject(token);
        return STATUS_BAD_IMPERSONATION_LEVEL;
    }

    /* Use SePrivilegeCheck against a caller-captured privilege set so local token policy decides. */
    ULONG need = sizeof(PRIVILEGE_SET) + (count ? (count - 1) * sizeof(LUID_AND_ATTRIBUTES) : 0);
    ULONG copy_len = count ? need : (ULONG)offsetof(PRIVILEGE_SET, Privilege);
    PUCHAR buf = ExAllocatePool2(POOL_FLAG_PAGED, need, KI_TAG('S', 'e', 'P', 'c'));
    if (!buf) {
        ObDereferenceObject(token);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    status = KiCopyFromUser(buf, set, copy_len);
    BOOLEAN answer = FALSE;
    if (NT_SUCCESS(status)) {
        PRIVILEGE_SET *in_set = (PPRIVILEGE_SET)buf;
        /* Re-pin PrivilegeCount to the validated value to prevent TOCTOU out-of-bounds reads. */
        in_set->PrivilegeCount = count;
        SECURITY_SUBJECT_CONTEXT ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.ClientToken = token;
        ctx.ImpersonationLevel = token->ImpersonationLevel;
        answer = SePrivilegeCheck(in_set, &ctx, UserMode);
        in_set->PrivilegeCount = count;
    }
    if (NT_SUCCESS(status))
        status = KiCopyToUser(set, buf, copy_len);
    ExFreePool(buf);
    ObDereferenceObject(token);
    if (!NT_SUCCESS(status))
        return status;
    return KiCopyToUser(result, &answer, sizeof(answer));
}
