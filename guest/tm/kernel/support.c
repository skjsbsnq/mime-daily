#include "ntos.h"

NTSTATUS NTAPI MimeJournalRandom(PVOID buffer, ULONG length)
{
    for (ULONG done = 0; done < length;) {
        PUCHAR at = (PUCHAR)buffer + done;
        ULONG n = PAGE_SIZE - ((ULONG_PTR)at & (PAGE_SIZE - 1));
        if (n > length - done)
            n = length - done;
        LARGE_INTEGER address = MmGetPhysicalAddress(at);
        if (!address.QuadPart || HalHypercall(MIME_HC_RANDOM_BYTES, address.QuadPart, n, 0, 0, 0, 0, nullptr))
            return STATUS_IO_DEVICE_ERROR;
        done += n;
    }
    return STATUS_SUCCESS;
}

BOOLEAN NTAPI MimeTmHasHandle(PEPROCESS process, PVOID object)
{
    PHANDLE_TABLE table = &process->HandleTable;
    ULONG64 state = ObLockHandleTable(table);
    BOOLEAN found = FALSE;
    for (ULONG i = 0; !found && i < table->Capacity; ++i)
        found = table->Entries[i].Object == object;
    ObUnlockHandleTable(table, state);
    return found;
}

BOOLEAN NTAPI MimeTmHasUserTeb(void)
{
    PKTHREAD t = KiCurrentThread();
    return !PsGetCurrentThread()->SystemThread && t->ApcStateProcess == t->Process;
}

BOOLEAN TmpNotificationUserRange32(const void *pointer, SIZE_T size)
{
    PEPROCESS process = PsCurrentProcess();
    ULONG_PTR address = (ULONG_PTR)pointer, limit = process->AddressSpace.AllocationLimit;
    return process->Machine == IMAGE_FILE_MACHINE_I386 && process->Wow64Peb &&
           (!size || (address < limit && size <= limit - address));
}

NTSTATUS NTAPI ClfsDriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry);
NTSTATUS NTAPI TmInitSystem(POBJECT_TYPE *, POBJECT_TYPE *, POBJECT_TYPE *, POBJECT_TYPE *);
void TmpRegisterServices(void);

void KiInitializeTransactions(void)
{
    static const UNICODE_STRING clfs = RTL_CONSTANT_STRING(L"CLFS");
    ULONG64 attempt = IopBeginBootDriverAttempt(&clfs);
    NTSTATUS status = IoCreateDriver(L"\\Driver\\CLFS", ClfsDriverEntry, nullptr);
    IopEndBootDriverAttempt(attempt, status);
    if (!NT_SUCCESS(status))
        KiLogPrintf("CLFS initialization failed: %08x", status);
    POBJECT_TYPE rm, en, tm, tx;
    status = TmInitSystem(&rm, &en, &tm, &tx);
    if (NT_SUCCESS(status))
        TmpRegisterServices();
    else
        KiLogPrintf("KTM initialization failed: %08x", status);
}

/* A flush of the new inode alone does not persist its directory entry. */
NTSTATUS MimeClfsSyncVolume(HANDLE handle)
{
    PFILE_OBJECT file;
    NTSTATUS status = ObReferenceObjectByHandle(handle, 0, IoFileObjectTypeObject, KernelMode, (PVOID *)&file, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    ULONG volume;
    ULONG64 id;
    BOOLEAN backed = MimeFsLockIdentity(file, &volume, &id) && volume != ~0u;
    ObDereferenceObject(file);
    if (!backed)
        return STATUS_NOT_SUPPORTED;
    return HalHypercallUnlocked(MIME_HC_FS_SYNC, volume, 0, 0, 0, 0, 0, nullptr) ? STATUS_IO_DEVICE_ERROR : STATUS_SUCCESS;
}

/* Captured names and a kernel handle, with the guest filesystem checking the caller's token. */
NTSTATUS MimeClfsOpenBacking(PHANDLE handle, POBJECT_ATTRIBUTES attributes, PIO_STATUS_BLOCK io, ULONG disposition)
{
    PKTHREAD thread = KiCurrentThread();
    KPROCESSOR_MODE previous = thread->PreviousMode;
    thread->PreviousMode = KernelMode;
    NTSTATUS status = IopCreateFileChecked(handle, GENERIC_READ | GENERIC_WRITE | DELETE | SYNCHRONIZE,
                                            attributes, io, 0, disposition,
                                            FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH);
    thread->PreviousMode = previous;
    if (!NT_SUCCESS(status))
        return status;
    PFILE_OBJECT file;
    status = ObReferenceObjectByHandle(*handle, 0, IoFileObjectTypeObject, KernelMode, (PVOID *)&file, nullptr);
    if (NT_SUCCESS(status)) {
        ULONG volume;
        ULONG64 id;
        if (!MimeFsLockIdentity(file, &volume, &id) || volume == ~0u)
            status = STATUS_NOT_SUPPORTED;
        ObDereferenceObject(file);
    }
    if (!NT_SUCCESS(status)) {
        ZwClose(*handle);
        *handle = nullptr;
    }
    return status;
}

const void *TmpDescriptorBytes(SD_BLOB *sd, PULONG length)
{
    *length = sd->Length;
    return sd->Data;
}

NTSTATUS TmpAuthorizeRename(SD_BLOB *sd)
{
    if (!sd)
        return STATUS_DATA_ERROR;
    if (KeGetPreviousMode() == KernelMode)
        return STATUS_SUCCESS;
    static const ULONG mapping[] = {0x20001, 0x2001e, 0x20000, 0xf003f};
    ACCESS_MASK granted;
    return SeCheckAccess(sd, mapping, 0x8, 0, 0, &granted);
}
