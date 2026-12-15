#include "../ntos.h"

/* the page frame numbers follow the header, one per page the buffer spans. */
#define MDL_PFNS(mdl) ((PULONG64)((PMDL)(mdl) + 1))
#define MDL_PAGES(mdl) ADDRESS_AND_SIZE_TO_SPAN_PAGES((PUCHAR)(mdl)->StartVa + (mdl)->ByteOffset, (mdl)->ByteCount)

/* Drivers serialize operations on one MDL. The bucket lock protects lookup among
 * independent MDLs. Keep allocation capacity and the pin transaction out of the
 * public header, whose Size field wraps for large requests. */
typedef struct MDL_OWNER {
    struct MDL_OWNER *Next;
    PMDL Mdl;
    SIZE_T Capacity;
    SIZE_T Locked;
    PEPROCESS Process;
    PUCHAR Alias;
    BOOLEAN Allocated;
    BOOLEAN Write;
    BOOLEAN AliasNoWrite;
    ULONG64 Physical[];
} MDL_OWNER;

typedef struct {
    volatile LONG Lock;
    MDL_OWNER *Head;
} MDL_BUCKET;

static MDL_BUCKET g_owners[64];

static MDL_BUCKET *bucket(PMDL mdl)
{
    return &g_owners[((ULONG_PTR)mdl >> 5) % RTL_NUMBER_OF(g_owners)];
}

static MDL_OWNER *find_owner(PMDL mdl)
{
    MDL_BUCKET *b = bucket(mdl);
    ULONG64 interrupts = KiAcquireRawLock(&b->Lock);
    MDL_OWNER *owner = b->Head;
    while (owner && owner->Mdl != mdl)
        owner = owner->Next;
    KiReleaseRawLock(&b->Lock, interrupts);
    return owner;
}

static void insert_owner(MDL_OWNER *owner)
{
    MDL_BUCKET *b = bucket(owner->Mdl);
    ULONG64 interrupts = KiAcquireRawLock(&b->Lock);
    owner->Next = b->Head;
    b->Head = owner;
    KiReleaseRawLock(&b->Lock, interrupts);
}

static void free_owner(MDL_OWNER *owner)
{
    MDL_BUCKET *b = bucket(owner->Mdl);
    ULONG64 interrupts = KiAcquireRawLock(&b->Lock);
    MDL_OWNER **link = &b->Head;
    while (*link != owner)
        link = &(*link)->Next;
    *link = owner->Next;
    KiReleaseRawLock(&b->Lock, interrupts);
    ExFreePool(owner);
}

/* ByteCount is ULONG even when the size API takes SIZE_T. */
static BOOLEAN valid_span(PVOID base, SIZE_T length)
{
    return length && length <= 0xffffffffu && length - 1 <= ~(ULONG_PTR)0 - (ULONG_PTR)base;
}

static void initialize_mdl(PMDL mdl, PVOID va, SIZE_T length)
{
    mdl->Next = nullptr;
    mdl->Size = (CSHORT)(sizeof(MDL) + sizeof(ULONG64) * ADDRESS_AND_SIZE_TO_SPAN_PAGES(va, length));
    mdl->MdlFlags = 0;
    mdl->Process = nullptr;
    mdl->MappedSystemVa = nullptr;
    mdl->StartVa = PAGE_ALIGN(va);
    mdl->ByteCount = (ULONG)length;
    mdl->ByteOffset = BYTE_OFFSET(va);
}

static PMDL allocate_mdl(PVOID va, SIZE_T length)
{
    SIZE_T pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(va, length);
    SIZE_T owner_bytes = (sizeof(MDL_OWNER) + pages * sizeof(ULONG64) + 15) & ~(SIZE_T)15;
    MDL_OWNER *owner = ExAllocatePool2(POOL_FLAG_NON_PAGED, owner_bytes + sizeof(MDL) + pages * sizeof(ULONG64),
                                       KI_TAG('I', 'o', 'M', 'd'));
    if (!owner)
        return nullptr;
    PMDL mdl = (PMDL)((PUCHAR)owner + owner_bytes);
    owner->Mdl = mdl;
    owner->Capacity = pages;
    owner->Allocated = TRUE;
    initialize_mdl(mdl, va, length);
    insert_owner(owner);
    return mdl;
}

PMDL NTAPI IoAllocateMdl(PVOID va, ULONG length, BOOLEAN secondary, BOOLEAN charge, PIRP irp)
{
    if (!valid_span(va, length) || ADDRESS_AND_SIZE_TO_SPAN_PAGES(va, length) > 0x2000)
        return nullptr;
    PMDL mdl = allocate_mdl(va, length);
    if (!mdl)
        return nullptr;
    if (irp) {
        if (!secondary) {
            irp->MdlAddress = mdl;
        } else {
            PMDL last = irp->MdlAddress;
            while (last && last->Next)
                last = last->Next;
            if (last)
                last->Next = mdl;
            else
                irp->MdlAddress = mdl;
        }
    }
    return mdl;
}

void NTAPI IoFreeMdl(PMDL mdl)
{
    MDL_OWNER *owner = find_owner(mdl);
    BOOLEAN allocated = owner && owner->Allocated;
    if (owner && owner->Locked)
        MmUnlockPages(mdl);
    if (allocated)
        free_owner(owner);
    else
        ExFreePool(mdl);
}

SIZE_T NTAPI MmSizeOfMdl(PVOID base, SIZE_T length)
{
    return valid_span(base, length) ? sizeof(MDL) + sizeof(ULONG64) * ADDRESS_AND_SIZE_TO_SPAN_PAGES(base, length) : 0;
}

PMDL NTAPI MmCreateMdl(PMDL mdl, PVOID base, SIZE_T length)
{
    SIZE_T size = MmSizeOfMdl(base, length);
    if (!size || (mdl && size > 0xffff && size > MiLargePoolCapacity(mdl)))
        return nullptr;
    if (!mdl) {
        /* MmCreateMdl callers may release the returned storage with ExFreePool. */
        mdl = ExAllocatePool2(POOL_FLAG_NON_PAGED, size, KI_TAG('I', 'o', 'M', 'd'));
        if (!mdl)
            return nullptr;
    }
    initialize_mdl(mdl, base, length);
    return mdl;
}

static BOOLEAN valid_mdl(PMDL mdl)
{
    if (!mdl || BYTE_OFFSET(mdl->StartVa) || mdl->ByteOffset >= PAGE_SIZE)
        return FALSE;
    ULONG_PTR first = (ULONG_PTR)mdl->StartVa + mdl->ByteOffset;
    SIZE_T size = MmSizeOfMdl((PVOID)first, mdl->ByteCount);
    if (!size)
        return FALSE;
    MDL_OWNER *owner = find_owner(mdl);
    if (owner)
        return MDL_PAGES(mdl) <= owner->Capacity;
    if (size > 0xffff)
        return size <= MiLargePoolCapacity(mdl);
    /* A caller-owned MDL supplies the PFN storage as part of its ABI contract. */
    return size <= (USHORT)mdl->Size;
}

void NTAPI MmBuildMdlForNonPagedPool(PMDL mdl)
{
    if (!valid_mdl(mdl) || (ULONG_PTR)mdl->StartVa <= MIME_USER_ADDRESS_LIMIT || mdl->MdlFlags)
        ExRaiseStatus(STATUS_INVALID_PARAMETER);
    SIZE_T pages = MDL_PAGES(mdl);
    for (SIZE_T i = 0; i < pages; i++) {
        ULONG64 pa = HalPhysicalOf((PUCHAR)mdl->StartVa + i * PAGE_SIZE);
        if (!pa)
            ExRaiseStatus(STATUS_ACCESS_VIOLATION);
        MDL_PFNS(mdl)[i] = pa >> PAGE_SHIFT;
    }
    mdl->MappedSystemVa = (PUCHAR)mdl->StartVa + mdl->ByteOffset;
    mdl->MdlFlags |= MDL_SOURCE_IS_NONPAGED_POOL;
}

static void release_pin_array(const ULONG64 *physical, SIZE_T count)
{
    while (count) {
        ULONG batch = count < 64 ? (ULONG)count : 64;
        MmFreePages(physical, batch);
        physical += batch;
        count -= batch;
    }
}

static NTSTATUS pin_page(PEPROCESS process, ULONG_PTR va, BOOLEAN write, ULONG64 *frame)
{
    ULONG64 pa;
    if (process) {
        PMMADDRESS_SPACE space = &process->AddressSpace;
        for (;;) {
            MiLockAddressSpace(space);
            ULONG64 pte = space->Root ? MiReadPte(space->Root, va) : 0;
            if ((pte & MM_PTE_VALID) && MI_PTE_IS_USER(pte) && (!write || !MI_PTE_IS_RO(pte))) {
                pa = pte & MM_PTE_ADDR_MASK;
                BOOLEAN held = !(pte & MM_PTE_UNCACHED) && MiReferenceMdlPage(pa);
                MiUnlockAddressSpace(space);
                if (!held)
                    return STATUS_NOT_SUPPORTED;
                break;
            }
            MiUnlockAddressSpace(space);
            if (!MmAccessFault(va, write, FALSE, UserMode))
                return KiFaultResult();
        }
    } else {
        /* Kernel callers own their source buffer through probe. Use the
         * permission and frame from one translation for non-physmap buffers. */
        if (va >= MIME_KVA_PHYSMAP && va - MIME_KVA_PHYSMAP >= HalBootInfo->ram_base &&
            va - MIME_KVA_PHYSMAP - HalBootInfo->ram_base < HalBootInfo->ram_size) {
            pa = va - MIME_KVA_PHYSMAP;
        } else {
            ULONG64 pte = MiReadPte(MiKernelRoot(), va);
            if (!(pte & MM_PTE_VALID) || (pte & MM_PTE_UNCACHED) || (write && MI_PTE_IS_RO(pte)))
                return STATUS_ACCESS_VIOLATION;
            pa = pte & MM_PTE_ADDR_MASK;
            if (!MiReferenceMdlPage(pa))
                return STATUS_NOT_SUPPORTED;
            if (MiReadPte(MiKernelRoot(), va) != pte) {
                MmFreePage(pa);
                return STATUS_ACCESS_VIOLATION;
            }
            *frame = pa;
            return STATUS_SUCCESS;
        }
        if (!MiReferenceMdlPage(pa))
            return STATUS_NOT_SUPPORTED;
    }
    *frame = pa;
    return STATUS_SUCCESS;
}

NTSTATUS MiProbeAndLockMdl(PMDL mdl, KPROCESSOR_MODE mode, LOCK_OPERATION operation)
{
    if (!valid_mdl(mdl) || (unsigned)operation > IoModifyAccess ||
        (mdl->MdlFlags & (MDL_PAGES_LOCKED | MDL_SOURCE_IS_NONPAGED_POOL | MDL_PARTIAL |
                          MDL_PARTIAL_HAS_BEEN_MAPPED | MDL_PARENT_MAPPED_SYSTEM_VA | MDL_MAPPED_TO_SYSTEM_VA)))
        return STATUS_INVALID_PARAMETER;
    ULONG_PTR base = (ULONG_PTR)mdl->StartVa, first = base + mdl->ByteOffset;
    BOOLEAN user = base <= MIME_USER_ADDRESS_LIMIT;
    if ((user && (first >= MmUserProbeAddress || mdl->ByteCount > MmUserProbeAddress - first)) ||
        (!user && mode == UserMode))
        return STATUS_ACCESS_VIOLATION;
    PEPROCESS process = user ? (PEPROCESS)KiCurrentThread()->ApcStateProcess : nullptr;
    if (user && (!process || KeGetCurrentIrql() > APC_LEVEL))
        return STATUS_INVALID_DEVICE_STATE;
    SIZE_T pages = MDL_PAGES(mdl);
    MDL_OWNER *owner = find_owner(mdl);
    if (owner && owner->Locked)
        return STATUS_INVALID_DEVICE_STATE;
    if (!owner) {
        owner = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*owner) + pages * sizeof(ULONG64), KI_TAG('M', 'd', 'l', 'P'));
        if (!owner)
            return STATUS_INSUFFICIENT_RESOURCES;
        owner->Capacity = pages;
        owner->Mdl = mdl;
    }
    for (SIZE_T i = 0; i < pages; i++) {
        NTSTATUS status = pin_page(process, base + i * PAGE_SIZE, operation != IoReadAccess, &owner->Physical[i]);
        if (!NT_SUCCESS(status)) {
            release_pin_array(owner->Physical, i);
            if (!owner->Allocated)
                ExFreePool(owner);
            return status;
        }
    }
    for (SIZE_T i = 0; i < pages; i++)
        MDL_PFNS(mdl)[i] = owner->Physical[i] >> PAGE_SHIFT;
    if (process)
        ObReferenceObject(process);
    owner->Process = process;
    owner->Write = operation != IoReadAccess;
    owner->Locked = pages;
    if (!owner->Allocated)
        insert_owner(owner);
    mdl->Process = process;
    mdl->MdlFlags |= MDL_PAGES_LOCKED | (operation == IoReadAccess ? 0 : MDL_WRITE_OPERATION);
    return STATUS_SUCCESS;
}

void NTAPI MmProbeAndLockPages(PMDL mdl, KPROCESSOR_MODE mode, LOCK_OPERATION operation)
{
    NTSTATUS status = MiProbeAndLockMdl(mdl, mode, operation);
    if (!NT_SUCCESS(status))
        ExRaiseStatus(status);
}

void NTAPI MmUnlockPages(PMDL mdl)
{
    MDL_OWNER *owner = find_owner(mdl);
    if (!owner || !owner->Locked)
        return;
    if (owner->Alias)
        MmUnmapLockedPages(owner->Alias, mdl);
    release_pin_array(owner->Physical, owner->Locked);
    memset(MDL_PFNS(mdl), 0, owner->Locked * sizeof(ULONG64));
    owner->Locked = 0;
    if (owner->Process)
        ObDereferenceObject(owner->Process);
    owner->Process = nullptr;
    mdl->Process = nullptr;
    mdl->MdlFlags &= ~(MDL_PAGES_LOCKED | MDL_WRITE_OPERATION);
    if (!owner->Allocated)
        free_owner(owner);
}

/* System aliases of managed RAM use its existing cache type and are NX. */
PVOID NTAPI MmMapLockedPagesSpecifyCache(PMDL mdl, KPROCESSOR_MODE mode, MEMORY_CACHING_TYPE cache, PVOID address,
                                         ULONG bugcheck, ULONG priority)
{
    if (mode != KernelMode) {
        KiLogPrintf("MmMapLockedPagesSpecifyCache: user mode mappings are not supported");
        return nullptr;
    }
    if (!valid_mdl(mdl) || (unsigned)cache > MmWriteCombined)
        return nullptr;
    if (mdl->MdlFlags & MDL_SOURCE_IS_NONPAGED_POOL) {
        /* An existing pool mapping cannot acquire additional protections. */
        if (priority & (MdlMappingNoWrite | MdlMappingNoExecute))
            return nullptr;
        return mdl->MappedSystemVa;
    }
    MDL_OWNER *owner = find_owner(mdl);
    if (!owner || !owner->Locked || (mdl->MdlFlags & MDL_PARTIAL))
        return nullptr;
    if (owner->Alias) {
        if ((priority & MdlMappingNoWrite) && !owner->AliasNoWrite)
            return nullptr;
        return owner->Alias;
    }
    SIZE_T pages = owner->Locked;
    BOOLEAN writable = owner->Write && !(priority & MdlMappingNoWrite);
    PUCHAR va = MmMapPagesInSystem(owner->Physical, pages, writable ? MM_KERNEL_RW : MM_KERNEL_RO);
    if (!va) {
        if (bugcheck)
            KeBugCheckEx(0x00000041, (ULONG_PTR)mdl, pages, 0, 0); /* MUST_SUCCEED_POOL_EMPTY */
        return nullptr;
    }
    owner->Alias = va + mdl->ByteOffset;
    owner->AliasNoWrite = !writable;
    mdl->MappedSystemVa = owner->Alias;
    mdl->MdlFlags |= MDL_MAPPED_TO_SYSTEM_VA;
    return mdl->MappedSystemVa;
}

PVOID NTAPI MmMapLockedPages(PMDL mdl, KPROCESSOR_MODE mode)
{
    return MmMapLockedPagesSpecifyCache(mdl, mode, MmCached, nullptr, TRUE, 16);
}

void NTAPI MmUnmapLockedPages(PVOID base, PMDL mdl)
{
    MDL_OWNER *owner = find_owner(mdl);
    if (!owner || !base || base != owner->Alias)
        return;
    PUCHAR va = PAGE_ALIGN(base);
    SIZE_T pages = owner->Locked;
    MiUnmapSystemPages(va, pages, FALSE);
    MmFreeSystemVa(va, pages);
    owner->Alias = nullptr;
    mdl->MdlFlags &= ~MDL_MAPPED_TO_SYSTEM_VA;
    mdl->MappedSystemVa = nullptr;
}

NTSTATUS NTAPI MmProtectMdlSystemAddress(PMDL mdl, ULONG protect)
{
    MDL_OWNER *owner = find_owner(mdl);
    if (!owner || !owner->Alias)
        return STATUS_INVALID_PARAMETER;
    ULONG64 attrs = protect == PAGE_READONLY ? MM_KERNEL_RO : protect == PAGE_READWRITE ? MM_KERNEL_RW : 0;
    if (protect == PAGE_READWRITE && owner->AliasNoWrite)
        return STATUS_ACCESS_DENIED;
    if (!attrs)
        return STATUS_INVALID_PAGE_PROTECTION;
    ULONG_PTR va = (ULONG_PTR)PAGE_ALIGN(owner->Alias);
    ULONG64 values[64];
    for (SIZE_T i = 0; i < owner->Locked;) {
        SIZE_T n = 512 - ((va >> PAGE_SHIFT) & 511);
        if (n > owner->Locked - i)
            n = owner->Locked - i;
        if (n > RTL_NUMBER_OF(values))
            n = RTL_NUMBER_OF(values);
        ULONG64 *pte = MiWalk(MiKernelRoot(), va, FALSE, 3);
        if (!pte)
            return STATUS_INVALID_ADDRESS;
        for (SIZE_T k = 0; k < n; k++)
            values[k] = owner->Physical[i + k] | attrs | MM_PTE_VALID | MM_PTE_PAGE;
        MiRewritePtes(pte, va, n, values, 0);
        va += n << PAGE_SHIFT;
        i += n;
    }
    return STATUS_SUCCESS;
}
