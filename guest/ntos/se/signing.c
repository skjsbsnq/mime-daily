#include "../ntos.h"

#include "image_trust.h"

/* Windows signing level dominance matrix: returns TRUE if first satisfies second. */
BOOLEAN NTAPI SeCompareSigningLevels(UCHAR first, UCHAR second)
{
    static const USHORT allowed[16] = {
        [0] = 0x0001u,  /* UNCHECKED */
        [1] = 0x0003u,  /* UNSIGNED */
        [2] = 0x0007u,  /* ENTERPRISE */
        [3] = 0x000Bu,  /* DEVELOPER / CUSTOM_1 */
        [4] = 0x0013u,  /* AUTHENTICODE */
        [5] = 0x0023u,  /* CUSTOM_2 */
        [6] = 0x0053u,  /* STORE */
        [7] = 0x0093u,  /* ANTIMALWARE */
        [8] = 0x0153u,  /* MICROSOFT */
        [9] = 0x0203u,  /* CUSTOM_4 */
        [10] = 0x0403u, /* CUSTOM_5 */
        [11] = 0x0813u, /* DYNAMIC_CODEGEN */
        [12] = 0x11D7u, /* WINDOWS */
        [13] = 0x2003u, /* CUSTOM_7 */
        [14] = 0x51D7u, /* WINDOWS_TCB */
        [15] = 0x8003u, /* CUSTOM_6 */
    };
    if (first >= 16 || second >= 16)
        return FALSE;
    return (allowed[first] & (1u << second)) != 0;
}

static NTSTATUS query(PFILE_OBJECT file, PULONG flags, PUCHAR level, PUCHAR thumbprint,
                      PULONG thumbprint_size, PULONG algorithm, KPROCESSOR_MODE mode)
{
    CI_IMAGE_LEASE lease;
    NTSTATUS status = SepQueryDriverSigningLease(file, TRUE, &lease);
    if (!NT_SUCCESS(status))
        return status;
    ULONG room = 0, size = sizeof(lease.digest.signer_tbs_sha256);
    if (thumbprint && !thumbprint_size)
        return STATUS_INVALID_PARAMETER;
    if (thumbprint_size) {
        if (mode == UserMode) {
            status = KiCopyFromUser(&room, thumbprint_size, sizeof(room));
            if (!NT_SUCCESS(status))
                return status;
        } else {
            room = *thumbprint_size;
        }
    }
    if (!SepBeginImagePublication(&lease))
        return STATUS_NOT_FOUND;
    SepEndImagePublication();
    ULONG cached = 0x8002, alg = 0x800c; /* SHA-256 */
    if (thumbprint_size) {
        if (mode == UserMode)
            status = KiCopyToUser(thumbprint_size, &size, sizeof(size));
        else
            *thumbprint_size = size;
        if (!NT_SUCCESS(status))
            return status;
        if (room < size)
            return STATUS_BUFFER_TOO_SMALL;
    }
    if (mode == UserMode) {
        if (flags)
            status = KiCopyToUser(flags, &cached, sizeof(cached));
        if (NT_SUCCESS(status) && level)
            status = KiCopyToUser(level, &lease.signing_level, sizeof(*level));
        if (NT_SUCCESS(status) && algorithm)
            status = KiCopyToUser(algorithm, &alg, sizeof(alg));
        if (NT_SUCCESS(status) && thumbprint)
            status = KiCopyToUser(thumbprint, lease.digest.signer_tbs_sha256, size);
    } else {
        if (flags)
            *flags = cached;
        if (level)
            *level = lease.signing_level;
        if (algorithm)
            *algorithm = alg;
        if (thumbprint)
            memcpy(thumbprint, lease.digest.signer_tbs_sha256, size);
    }
    return status;
}

NTSTATUS NTAPI SeGetCachedSigningLevel(PFILE_OBJECT file, PULONG flags, PUCHAR level, PUCHAR thumbprint,
                                       PULONG thumbprint_size, PULONG algorithm)
{
    if (!file || !flags || !level)
        return STATUS_INVALID_PARAMETER;
    return query(file, flags, level, thumbprint, thumbprint_size, algorithm, KernelMode);
}

NTSTATUS NTAPI NtGetCachedSigningLevel(HANDLE handle, PULONG flags, PUCHAR level, PUCHAR thumbprint,
                                       PULONG thumbprint_size, PULONG algorithm)
{
    PFILE_OBJECT file;
    KPROCESSOR_MODE mode = KeGetPreviousMode();
    NTSTATUS status = ObReferenceHandle(handle, IoFileObjectTypeObject, mode, (PVOID *)&file, nullptr);
    if (NT_SUCCESS(status)) {
        status = query(file, flags, level, thumbprint, thumbprint_size, algorithm, mode);
        ObDereferenceObject(file);
    }
    return status;
}

NTSTATUS NTAPI NtSetCachedSigningLevel(ULONG flags, UCHAR requested, PHANDLE sources, ULONG count, HANDLE target)
{
    if (!sources || !count || (flags & 2))
        return STATUS_INVALID_PARAMETER;
    if (!(flags & 4))
        return STATUS_ACCESS_DENIED;
    ACCESS_MASK access;
    PFILE_OBJECT file;
    NTSTATUS status = ObReferenceHandle(target, IoFileObjectTypeObject, KeGetPreviousMode(), (PVOID *)&file, &access);
    if (!NT_SUCCESS(status))
        return status;
    if (access & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA | FILE_APPEND_DATA)) {
        status = STATUS_SHARING_VIOLATION;
    } else if (!(access & (GENERIC_READ | FILE_READ_DATA))) {
        status = STATUS_ACCESS_DENIED;
    } else if (count != 1 || flags != 4 || requested) {
        status = STATUS_NOT_SUPPORTED;
    } else {
        HANDLE source;
        status = KiCopyFromUser(&source, sources, sizeof(source));
        if (NT_SUCCESS(status)) {
            /* The supported profile verifies the target itself, without
             * transferring authorization across files. */
            PFILE_OBJECT source_file;
            status = ObReferenceHandle(source, IoFileObjectTypeObject, KeGetPreviousMode(), (PVOID *)&source_file, nullptr);
            if (NT_SUCCESS(status)) {
                ULONG src_volume, dst_volume;
                ULONG64 src_id, dst_id;
                BOOLEAN same = source_file == file ||
                               (MimeFsLockIdentity(file, &dst_volume, &dst_id) &&
                                MimeFsLockIdentity(source_file, &src_volume, &src_id) &&
                                src_volume == dst_volume && src_id == dst_id);
                ObDereferenceObject(source_file);
                if (!same)
                    status = STATUS_NOT_SUPPORTED;
            }
            if (NT_SUCCESS(status)) {
                CI_IMAGE_LEASE lease;
                status = SepQueryDriverSigningLease(file, FALSE, &lease);
            }
        }
    }
    ObDereferenceObject(file);
    return status;
}
