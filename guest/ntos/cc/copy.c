#include "../ntos.h"

/* Native streams use MimeFS's read window, small-write buffer and mapped-section
   synchronization. A file system with a different cache backend must take its slow path. */
static BOOLEAN copy(PFILE_OBJECT file, PLARGE_INTEGER offset, ULONG length, BOOLEAN wait, PVOID buffer,
                    BOOLEAN write, BOOLEAN check_locks, ULONG key, PIO_STATUS_BLOCK iosb)
{
    if (!file || !offset || !iosb || (length && !buffer) || !wait || KeGetCurrentIrql() > APC_LEVEL ||
        offset->QuadPart < 0 || (ULONG64)offset->QuadPart + length > 0x7fffffffffffffffULL ||
        !IopIsMimeFs(file) || !file->FsContext || (file->Flags & (FO_DIRECTORY_FILE | FO_NO_INTERMEDIATE_BUFFERING)) ||
        (write && (!file->WriteAccess || (file->Flags & FO_APPEND_ONLY))) ||
        (!write && !file->ReadAccess) || file->DeviceObject->AttachedDevice)
        return FALSE;
    iosb->Information = 0;
    iosb->Status = STATUS_SUCCESS;
    if (!length)
        return TRUE;
    FS_IO_RANGE range = {};
    if (check_locks) {
        PEPROCESS process = (PEPROCESS)KiCurrentThread()->ApcStateProcess;
        iosb->Status = FsLocksBeginIo(&range, file, process, write, offset->QuadPart, length, key, FALSE);
        if (!NT_SUCCESS(iosb->Status))
            return TRUE;
    }
    IO_STACK_LOCATION stack = {};
    stack.Parameters.Read.ByteOffset = *offset;
    stack.Parameters.Read.Length = length;
    stack.Parameters.Read.Key = key;
    iosb->Status = IopSynchronousRequest(file, write ? IRP_MJ_WRITE : IRP_MJ_READ, 0, buffer, length, &stack, iosb);
    FsLocksEndIo(&range);
    if (iosb->Information > length) {
        iosb->Status = STATUS_DATA_ERROR;
        iosb->Information = 0;
    }
    if (check_locks && (NT_SUCCESS(iosb->Status) || (write && iosb->Information)))
        file->CurrentByteOffset.QuadPart = offset->QuadPart + iosb->Information;
    return TRUE;
}

BOOLEAN NTAPI CcCopyRead(PFILE_OBJECT file, PLARGE_INTEGER offset, ULONG length, BOOLEAN wait,
                         PVOID buffer, PIO_STATUS_BLOCK iosb)
{
    return copy(file, offset, length, wait, buffer, FALSE, FALSE, 0, iosb);
}

BOOLEAN NTAPI CcCopyWrite(PFILE_OBJECT file, PLARGE_INTEGER offset, ULONG length, BOOLEAN wait, PVOID buffer)
{
    IO_STATUS_BLOCK iosb;
    if (!copy(file, offset, length, wait, buffer, TRUE, FALSE, 0, &iosb))
        return FALSE;
    if (!NT_SUCCESS(iosb.Status))
        ExRaiseStatus(iosb.Status);
    if (iosb.Information != length)
        ExRaiseStatus(STATUS_DISK_FULL);
    return TRUE;
}

BOOLEAN NTAPI FsRtlCopyRead(PFILE_OBJECT file, PLARGE_INTEGER offset, ULONG length, BOOLEAN wait, ULONG key,
                            PVOID buffer, PIO_STATUS_BLOCK iosb, PDEVICE_OBJECT device)
{
    return copy(file, offset, length, wait, buffer, FALSE, TRUE, key, iosb);
}

BOOLEAN NTAPI FsRtlCopyWrite(PFILE_OBJECT file, PLARGE_INTEGER offset, ULONG length, BOOLEAN wait, ULONG key,
                             PVOID buffer, PIO_STATUS_BLOCK iosb, PDEVICE_OBJECT device)
{
    return copy(file, offset, length, wait, buffer, TRUE, TRUE, key, iosb);
}
