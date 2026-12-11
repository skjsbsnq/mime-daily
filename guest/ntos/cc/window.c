#include "../ntos.h"

typedef struct {
    CSHORT NodeTypeCode;
    CSHORT NodeByteSize;
    ULONG MappedLength;
    LARGE_INTEGER MappedFileOffset;
} PUBLIC_BCB;

typedef struct {
    PUBLIC_BCB Public;
    PFILE_OBJECT File;
    PVOID Window;
    LONG References;
} WINDOW_BCB;

/* A read-only mapping holds the same host window as a data section. The window's
   file identity excludes truncation and write-behind for the lifetime of the BCB. */
BOOLEAN NTAPI CcMapData(PFILE_OBJECT file, PLARGE_INTEGER offset, ULONG length, ULONG flags, PVOID *bcb, PVOID *buffer)
{
    *bcb = nullptr;
    *buffer = nullptr;
    if (!file || !offset || offset->QuadPart < 0 || !length || !(flags & 1) || (flags & ~0x41u) ||
        KeGetCurrentIrql() > APC_LEVEL)
        return FALSE;
    WINDOW_BCB *b = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*b), KI_TAG('C', 'c', 'W', 'b'));
    if (!b)
        return FALSE;
    ULONG64 pa, size;
    if (!IoGetFileWindow(file, &pa, &size, &b->Window)) {
        ExFreePool(b);
        return FALSE;
    }
    ULONG64 start = offset->QuadPart;
    if (start > size || length > size - start) {
        IoReleaseFileWindow(b->Window);
        ExFreePool(b);
        return FALSE;
    }
    ObReferenceObject(file);
    b->File = file;
    b->References = 1;
    b->Public = (PUBLIC_BCB){0x2fd, sizeof(PUBLIC_BCB), length, *offset};
    *buffer = (PUCHAR)HalPhysmap(pa) + start;
    *bcb = b;
    return TRUE;
}

PFILE_OBJECT NTAPI CcGetFileObjectFromBcb(PVOID bcb)
{
    return ((WINDOW_BCB *)bcb)->File;
}

void NTAPI CcRepinBcb(PVOID bcb)
{
    __atomic_add_fetch(&((WINDOW_BCB *)bcb)->References, 1, __ATOMIC_RELAXED);
}

void NTAPI CcUnpinData(PVOID bcb)
{
    WINDOW_BCB *b = bcb;
    if (__atomic_sub_fetch(&b->References, 1, __ATOMIC_ACQ_REL))
        return;
    IoReleaseFileWindow(b->Window);
    ObDereferenceObject(b->File);
    ExFreePool(b);
}

void NTAPI CcUnpinRepinnedBcb(PVOID bcb, BOOLEAN write_through, PIO_STATUS_BLOCK iosb)
{
    CcUnpinData(bcb);
    iosb->Information = 0;
    iosb->Status = STATUS_SUCCESS;
}
