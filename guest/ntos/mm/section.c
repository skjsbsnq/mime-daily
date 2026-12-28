/*
 * section objects: image sections from PE files, file and pagefile backed data sections, and views.
 *
 * an image section keeps one prototype copy of the image laid out at its preferred base. views at that
 * base share the read-only pages and get private copies of writable ones.
 *
 * prototype pages are built on first touch from the file's read-only pages: the rom for system files,
 * the host window for others, see IoGetFileWindow. when the loaded page equals the file page byte for
 * byte, which mime's 4K file alignment makes common, the file page itself is used. pagefile backed
 * pages start as demand zero. images of the system files are built once and cached.
 */
#include "../ntos.h"

POBJECT_TYPE MmSectionType;
POBJECT_TYPE *MmSectionObjectType = &MmSectionType;

static void forget_file_image(PSECTION s);
static void write_back_finish_delete(PSECTION s);
static void write_back_detach(PSECTION s);

#define MI_GROW_CHUNK_SHIFT 9
#define MI_GROW_CHUNK_PAGES (1u << MI_GROW_CHUNK_SHIFT)
#define MI_GROW_DIR_SLOTS 2048

static FAST_MUTEX g_section_grow_lock;
/* Serialize initial snapshots and growth with sparse zeroing of the same file. */
static FAST_MUTEX g_section_copy_locks[32];

static PFAST_MUTEX section_copy_lock(ULONG volume, ULONG64 file_id)
{
    ULONG index = (ULONG)((file_id * 0x9E3779B97F4A7C15ull) >> 59) ^ volume;
    return &g_section_copy_locks[index % RTL_NUMBER_OF(g_section_copy_locks)];
}

static ULONG64 *section_page_slot(PSECTION s, ULONG index)
{
    if (index < s->InitialPageCount)
        return s->Pages ? &s->Pages[index] : nullptr;
    ULONG extra = index - s->InitialPageCount;
    ULONG dir = extra >> MI_GROW_CHUNK_SHIFT;
    ULONG64 *volatile *chunks = __atomic_load_n(&s->GrowPages, __ATOMIC_ACQUIRE);
    if (!chunks || dir >= MI_GROW_DIR_SLOTS)
        return nullptr;
    ULONG64 *chunk = __atomic_load_n(&chunks[dir], __ATOMIC_ACQUIRE);
    return chunk ? &chunk[extra & (MI_GROW_CHUNK_PAGES - 1)] : nullptr;
}

static ULONG64 *section_hash_slot(PSECTION s, ULONG index)
{
    if (index < s->InitialPageCount)
        return s->PageHash ? &s->PageHash[index] : nullptr;
    ULONG extra = index - s->InitialPageCount;
    ULONG dir = extra >> MI_GROW_CHUNK_SHIFT;
    ULONG64 *volatile *chunks = __atomic_load_n(&s->GrowHashes, __ATOMIC_ACQUIRE);
    if (!chunks || dir >= MI_GROW_DIR_SLOTS)
        return nullptr;
    ULONG64 *chunk = __atomic_load_n(&chunks[dir], __ATOMIC_ACQUIRE);
    return chunk ? &chunk[extra & (MI_GROW_CHUNK_PAGES - 1)] : nullptr;
}

static UCHAR *section_commit_slot(PSECTION s, ULONG index)
{
    if (index < s->InitialPageCount)
        return s->ReserveCommit ? &s->ReserveCommit[index] : nullptr;
    ULONG extra = index - s->InitialPageCount;
    ULONG dir = extra >> MI_GROW_CHUNK_SHIFT;
    UCHAR *volatile *chunks = __atomic_load_n(&s->GrowReserveCommit, __ATOMIC_ACQUIRE);
    if (!chunks || dir >= MI_GROW_DIR_SLOTS)
        return nullptr;
    UCHAR *chunk = __atomic_load_n(&chunks[dir], __ATOMIC_ACQUIRE);
    return chunk ? &chunk[extra & (MI_GROW_CHUNK_PAGES - 1)] : nullptr;
}

BOOLEAN MiSectionPageCommitted(PSECTION s, ULONG index)
{
    UCHAR *slot = section_commit_slot(s, index);
    return slot && __atomic_load_n(slot, __ATOMIC_ACQUIRE);
}

/* a view committed these pages; the section keeps them committed when the view goes away. */
void MiSectionCommitPages(PSECTION s, ULONG first, ULONG count)
{
    for (ULONG i = 0; i < count; i++) {
        UCHAR *slot = section_commit_slot(s, first + i);
        if (slot)
            __atomic_store_n(slot, 1, __ATOMIC_RELEASE);
    }
}

static ULONG64 section_page_read(PSECTION s, ULONG index)
{
    ULONG64 *slot = section_page_slot(s, index);
    return slot ? __atomic_load_n(slot, __ATOMIC_ACQUIRE) : 0;
}

static PSECTION section_backing(PSECTION s)
{
    PSECTION copy = __atomic_load_n(&s->Redirect, __ATOMIC_ACQUIRE);
    return copy ? copy : s;
}

static void section_delete(PVOID object)
{
    PSECTION s = object;
    forget_file_image(s);
    if (s->WriteBackReserve)
        write_back_finish_delete(s);
    else
        write_back_detach(s);
    if (s->PageHash)
        ExFreePool(s->PageHash);
    if (s->ReserveCommit)
        ExFreePool(s->ReserveCommit);
    if (s->GrowReserveCommit) {
        for (ULONG d = 0; d < MI_GROW_DIR_SLOTS; d++)
            if (s->GrowReserveCommit[d])
                ExFreePool(s->GrowReserveCommit[d]);
        ExFreePool((PVOID)s->GrowReserveCommit);
    }
    if (s->GrowHashes) {
        for (ULONG d = 0; d < MI_GROW_DIR_SLOTS; d++)
            if (s->GrowHashes[d])
                ExFreePool(s->GrowHashes[d]);
        ExFreePool((PVOID)s->GrowHashes);
    }
    if (s->SystemVa) {
        MiUnmapSystemPages(s->SystemVa, s->PageCount, FALSE);
        MmFreeSystemVa(s->SystemVa, s->PageCount);
    }
    ULONG64 free_batch[256];
    ULONG free_n = 0;
    if (s->Pages) {
        /* rom and window pages are not ram and have no pfn. */
        for (ULONG i = 0; i < s->InitialPageCount && !(s->Flags & MI_SECTION_PHYSICAL); i++) {
            if (s->Pages[i] && MiGetPfn(s->Pages[i])) {
                free_batch[free_n++] = s->Pages[i];
                if (free_n == RTL_NUMBER_OF(free_batch)) {
                    MmFreePages(free_batch, free_n);
                    free_n = 0;
                }
            }
        }
        ExFreePool(s->Pages);
    }
    if (s->GrowPages) {
        for (ULONG d = 0; d < MI_GROW_DIR_SLOTS; d++) {
            ULONG64 *chunk = s->GrowPages[d];
            if (!chunk)
                continue;
            for (ULONG j = 0; j < MI_GROW_CHUNK_PAGES; j++) {
                if (chunk[j] && MiGetPfn(chunk[j])) {
                    free_batch[free_n++] = chunk[j];
                    if (free_n == RTL_NUMBER_OF(free_batch)) {
                        MmFreePages(free_batch, free_n);
                        free_n = 0;
                    }
                }
            }
            ExFreePool(chunk);
        }
        ExFreePool((PVOID)s->GrowPages);
    }
    if (s->RelocPages) {
        for (ULONG i = 0; i < s->PageCount; i++) {
            if (s->RelocPages[i]) {
                free_batch[free_n++] = s->RelocPages[i];
                if (free_n == RTL_NUMBER_OF(free_batch)) {
                    MmFreePages(free_batch, free_n);
                    free_n = 0;
                }
            }
        }
        ExFreePool(s->RelocPages);
    }
    if (free_n)
        MmFreePages(free_batch, free_n);
    if (s->RelocIndex)
        ExFreePool(s->RelocIndex);
    if (s->PageProtect)
        ExFreePool(s->PageProtect);
    MmWindowSectionDetach(s);
    IoReleaseFileWindow(s->SourceRef);
    if (s->Redirect)
        ObDereferenceObject(s->Redirect);
    if (s->File)
        ObDereferenceObject(s->File);
    if (s->FileName.Buffer)
        ExFreePool(s->FileName.Buffer);
}

static NTSTATUS alloc_section(ULONG64 size, PSECTION *out)
{
    ULONG64 pages = (size >> PAGE_SHIFT) + ((size & (PAGE_SIZE - 1)) != 0);
    /* Keep the extra slot and the entire array within a 32-bit byte count. */
    if (pages >= 0xffffffffu / sizeof(ULONG64))
        return STATUS_INSUFFICIENT_RESOURCES;
    SIZE_T page_bytes = (SIZE_T)(pages + 1) * sizeof(ULONG64);

    PSECTION s;
    NTSTATUS status = ObCreateObject(MmSectionType, nullptr, KernelMode, sizeof(SECTION), (PVOID *)&s);
    if (!NT_SUCCESS(status))
        return status;
    memset(s, 0, sizeof(*s));
    s->Size = size;
    s->PageCount = (ULONG)pages;
    s->InitialPageCount = s->PageCount;
    s->Pages = ExAllocatePool2(POOL_FLAG_NON_PAGED, page_bytes, KI_TAG('M', 'm', 'S', 'p'));
    if (!s->Pages) {
        ObDereferenceObject(s);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    *out = s;
    return STATUS_SUCCESS;
}

static IMAGE_DATA_DIRECTORY image_directory(const IMAGE_NT_HEADERS64 *nt, ULONG index)
{
    if (nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
        const IMAGE_OPTIONAL_HEADER32 *opt = (const void *)&nt->OptionalHeader;
        return index < opt->NumberOfRvaAndSizes ? opt->DataDirectory[index] : (IMAGE_DATA_DIRECTORY){0};
    }
    return index < nt->OptionalHeader.NumberOfRvaAndSizes ? nt->OptionalHeader.DataDirectory[index] : (IMAGE_DATA_DIRECTORY){0};
}

static void load_image_page(const UCHAR *file, ULONG64 file_size, const IMAGE_NT_HEADERS64 *nt, ULONG page, PUCHAR out);

/*
 * returns a direct source physical page when the loaded PE page is byte-for-byte identical to a page-aligned
 * slice of the read-only source file (even when VirtualAddress != PointerToRawData after a .bss gap), or 0.
 */
/* Copy file bytes through the aligned virtual end, bounded by the image itself. */
ULONG MiImageRawSize(const IMAGE_NT_HEADERS64 *nt, const IMAGE_SECTION_HEADER *sec)
{
    ULONG size = sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData;
    ULONG align = nt->OptionalHeader.SectionAlignment > PAGE_SIZE ? nt->OptionalHeader.SectionAlignment : PAGE_SIZE;
    ULONG64 end = ((ULONG64)size + align - 1) & ~(ULONG64)(align - 1);
    ULONG image = nt->OptionalHeader.SizeOfImage;
    if (sec->VirtualAddress >= image)
        return 0;
    if (end > image - sec->VirtualAddress)
        end = image - sec->VirtualAddress;
    return sec->SizeOfRawData < end ? sec->SizeOfRawData : (ULONG)end;
}

static ULONG64 direct_image_source_page(PSECTION s, const UCHAR *src, ULONG index)
{
    ULONG64 start = (ULONG64)index << PAGE_SHIFT, end = start + PAGE_SIZE;
    const IMAGE_NT_HEADERS64 *nt = (const void *)(src + ((const IMAGE_DOS_HEADER *)src)->e_lfanew);
    ULONG64 headers = s->Image.SizeOfHeaders < s->SourceSize ? s->Image.SizeOfHeaders : s->SourceSize;
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);

    if (end <= headers) {
        for (USHORT i = 0; i < nt->FileHeader.NumberOfSections; i++) {
            ULONG raw = MiImageRawSize(nt, &sec[i]);
            if (!raw || !sec[i].PointerToRawData)
                continue;
            ULONG64 lo = sec[i].VirtualAddress, hi = lo + raw;
            if (hi > start && lo < end)
                return 0;
        }
        return s->SourcePa + start;
    }

    if (start < headers)
        return 0;

    ULONG64 direct_pa = 0;
    for (USHORT i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        ULONG raw = MiImageRawSize(nt, &sec[i]);
        if (!raw || !sec[i].PointerToRawData)
            continue;
        ULONG64 lo = sec[i].VirtualAddress, hi = lo + raw;
        if (hi <= start || lo >= end)
            continue;
        if (direct_pa || lo > start || end > hi)
            return 0;
        ULONG64 raw_off = (ULONG64)sec[i].PointerToRawData + (start - lo);
        if ((raw_off & (PAGE_SIZE - 1)) != 0 || raw_off + PAGE_SIZE > s->SourceSize)
            return 0;
        direct_pa = s->SourcePa + raw_off;
    }
    return direct_pa;
}

/* returns a new ram page or a page of the source. */
static ULONG64 build_page(PSECTION s, ULONG index)
{
    ULONG64 off = (ULONG64)index << PAGE_SHIFT;
    ULONG64 source_pages = ROUND_TO_PAGES(s->SourceSize); /* the rom and windows pad files with zeros. */
    if (!s->SourcePa || ((s->Flags & SEC_IMAGE) == 0 && off >= s->SourceSize))
        return MmAllocatePage();
    const UCHAR *src = HalPhysmap(s->SourcePa);
    if (!(s->Flags & SEC_IMAGE) && (s->Flags & (MI_SECTION_SHARE_SOURCE | MI_SECTION_WRITABLE_WINDOW)) &&
        off + PAGE_SIZE <= source_pages)
        return s->SourcePa + off;
    if (s->Flags & SEC_IMAGE) {
        ULONG64 direct = direct_image_source_page(s, src, index);
        if (direct)
            return direct;
    }
    ULONG64 pa = MmAllocatePageNoZero();
    if (!pa)
        return 0;
    PUCHAR page = HalPhysmap(pa);
    if (s->Flags & SEC_IMAGE) {
        const IMAGE_NT_HEADERS64 *nt = (const void *)(src + ((const IMAGE_DOS_HEADER *)src)->e_lfanew);
        load_image_page(src, s->SourceSize, nt, index, page);
        if (off + PAGE_SIZE <= source_pages && memcmp(page, src + off, PAGE_SIZE) == 0) {
            MmFreePage(pa);
            return s->SourcePa + off;
        }
    } else {
        ULONG64 n = s->SourceSize - off < PAGE_SIZE ? s->SourceSize - off : PAGE_SIZE;
        memcpy(page, src + off, n);
        memset(page + n, 0, PAGE_SIZE - n);
    }
    return pa;
}

/* built on first use. 0 when out of memory. */
ULONG64 MiSectionPage(PSECTION s, ULONG index)
{
    PSECTION copy = __atomic_load_n(&s->Redirect, __ATOMIC_ACQUIRE);
    if (copy)
        return index < __atomic_load_n(&copy->PageCount, __ATOMIC_ACQUIRE) ? MiSectionPage(copy, index) : 0;
    ULONG64 *slot = section_page_slot(s, index);
    if (!slot)
        return 0;
    ULONG64 pa = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (pa)
        return pa;
    pa = build_page(s, index);
    if (!pa)
        return 0;
    ULONG64 expected = 0;
    if (!__atomic_compare_exchange_n(slot, &expected, pa, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        if (MiGetPfn(pa))
            MmFreePage(pa);
        pa = expected;
    }
    return pa;
}

/* the slot holding a prototype page of the section, see MiSectionPage. */
ULONG64 *MiSectionPageSlot(PSECTION s, ULONG index)
{
    if (__atomic_load_n(&s->Redirect, __ATOMIC_ACQUIRE))
        return nullptr;
    return section_page_slot(s, index);
}

/* a view page left for the first touch, see MmAccessFault. */
ULONG64 MiSectionSwPte(ULONG protect)
{
    return MM_SWPTE_COMMITTED | MM_SWPTE_SECTION | ((ULONG64)(protect & 0x7FF) << MM_SWPTE_PROT_SHIFT);
}

/* the rom and read-only windows are read-only to the guest, so writable views of their pages copy on write. */
ULONG64 MiSectionPteAttrs(PSECTION s, ULONG protect, ULONG64 pa, BOOLEAN shared)
{
    ULONG64 attrs = MiProtectToPte(protect, TRUE) | (shared ? MM_PTE_SW_SHARED : 0);
    if (s->Flags & MI_SECTION_WRITE_COMBINE)
        attrs = MI_PTE_SET_WRITE_COMBINE(attrs);
    /* Device memory and writable file windows take writes directly. */
    if ((protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) &&
        !(s->Flags & (MI_SECTION_WRITABLE_WINDOW | MI_SECTION_WRITE_COMBINE)) && !MiGetPfn(pa))
        attrs = MI_PTE_SET_RO(attrs) | MM_PTE_SW_COW;
    return attrs;
}

/*
 * like Windows, a view away from the image base relocates only the pages the relocation table touches
 * and shares the rest with the file. mime does it on first touch rather than at map time, which matters
 * for images of hundreds of megabytes. pages relocated for the first view's base belong to the section
 * and are shared by views at that base. views elsewhere get private ones.
 */
#define RELOC_NO_BLOCK 0x7FFFFFFFu
#define RELOC_BLOCK_MASK 0x7FFFFFFFu
#define RELOC_STRADDLED 0x80000000u /* a fixup of the previous page reaches into this one. */

/* reads image bytes as the file has them, from the prototype pages. */
static NTSTATUS read_prototype(PSECTION s, ULONG64 rva, void *out, ULONG length)
{
    if (rva > s->Size || length > s->Size - rva)
        return STATUS_INVALID_IMAGE_FORMAT;
    PUCHAR bytes = out;
    while (length) {
        ULONG64 index = rva >> PAGE_SHIFT;
        ULONG64 pa = MiSectionPage(s, (ULONG)index);
        if (!pa)
            return STATUS_INSUFFICIENT_RESOURCES;
        ULONG in = (ULONG)(rva & (PAGE_SIZE - 1));
        ULONG n = PAGE_SIZE - in < length ? PAGE_SIZE - in : length;
        memcpy(bytes, (PUCHAR)HalPhysmap(pa) + in, n);
        bytes += n;
        rva += n;
        length -= n;
    }
    return STATUS_SUCCESS;
}

static ULONG fixup_width(USHORT entry)
{
    ULONG type = entry >> 12;
    return type == IMAGE_REL_BASED_DIR64 ? 8 : type == IMAGE_REL_BASED_HIGHLOW ? 4 : 0;
}

/* the largest relocation block accepted: a page's worth of 16-bit entries. */
#define RELOC_BLOCK_ENTRIES 2048

static NTSTATUS read_reloc_block(PSECTION s, ULONG offset, IMAGE_BASE_RELOCATION *block, USHORT *entries, ULONG *count)
{
    if (offset + sizeof(*block) > s->RelocSize)
        return STATUS_INVALID_IMAGE_FORMAT;
    NTSTATUS status = read_prototype(s, (ULONG64)s->RelocRva + offset, block, sizeof(*block));
    if (!NT_SUCCESS(status))
        return status;
    if (block->SizeOfBlock < sizeof(*block) || block->SizeOfBlock > s->RelocSize - offset)
        return STATUS_INVALID_IMAGE_FORMAT;
    ULONG n = (block->SizeOfBlock - sizeof(*block)) / 2;
    if (n > RELOC_BLOCK_ENTRIES)
        return STATUS_INVALID_IMAGE_FORMAT;
    *count = n;
    return read_prototype(s, (ULONG64)s->RelocRva + offset + sizeof(*block), entries, n * 2);
}

/* maps each page to its relocation block. null when the table has a layout the index cannot describe. */
static ULONG *reloc_index(PSECTION s)
{
    ULONG state = __atomic_load_n(&s->RelocIndexState, __ATOMIC_ACQUIRE);
    if (state == 1)
        return s->RelocIndex;
    if (state == 2 || !s->RelocSize || s->RelocSize >= RELOC_BLOCK_MASK)
        return nullptr;
    ULONG *index = ExAllocatePool2(POOL_FLAG_NON_PAGED | POOL_FLAG_UNINITIALIZED, ((SIZE_T)s->PageCount + 1) * sizeof(ULONG),
                                   KI_TAG('M', 'm', 'R', 'x'));
    if (!index)
        return nullptr;
    for (ULONG i = 0; i <= s->PageCount; i++)
        index[i] = RELOC_NO_BLOCK;
    USHORT entries[RELOC_BLOCK_ENTRIES];
    NTSTATUS status = STATUS_SUCCESS;
    ULONG offset = 0;
    while (offset + sizeof(IMAGE_BASE_RELOCATION) <= s->RelocSize) {
        IMAGE_BASE_RELOCATION block;
        ULONG count;
        status = read_reloc_block(s, offset, &block, entries, &count);
        if (!NT_SUCCESS(status))
            break;
        if (block.VirtualAddress & (PAGE_SIZE - 1)) {
            status = STATUS_INVALID_IMAGE_FORMAT;
            break;
        }
        ULONG page = block.VirtualAddress >> PAGE_SHIFT;
        if (page < s->PageCount) {
            if ((index[page] & RELOC_BLOCK_MASK) != RELOC_NO_BLOCK) {
                status = STATUS_INVALID_IMAGE_FORMAT; /* two blocks for one page. */
                break;
            }
            index[page] = (index[page] & RELOC_STRADDLED) | offset;
            for (ULONG i = 0; i < count; i++) {
                ULONG width = fixup_width(entries[i]);
                if (width && (entries[i] & 0xFFF) + width > PAGE_SIZE && page + 1 < s->PageCount)
                    index[page + 1] |= RELOC_STRADDLED;
            }
        }
        offset += block.SizeOfBlock;
    }
    /* Build outside the lock. Once published, the index is stable for fault readers. */
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&s->RelocLock);
    state = __atomic_load_n(&s->RelocIndexState, __ATOMIC_RELAXED);
    if (!state && NT_SUCCESS(status)) {
        s->RelocIndex = index;
        index = nullptr;
        __atomic_store_n(&s->RelocIndexState, 1, __ATOMIC_RELEASE);
    } else if (!state && status == STATUS_INVALID_IMAGE_FORMAT) {
        __atomic_store_n(&s->RelocIndexState, 2, __ATOMIC_RELEASE);
    }
    ULONG *published = s->RelocIndex;
    KeReleaseSpinLock(&s->RelocLock, irql);
    if (index)
        ExFreePool(index);
    return published;
}

static BOOLEAN share_relocated_pages(PSECTION s, ULONG_PTR base)
{
    ULONG_PTR cached = __c11_atomic_load(&s->RelocBase, __ATOMIC_ACQUIRE);
    if (cached)
        return cached == base;

    ULONG64 *pages = ExAllocatePool2(POOL_FLAG_NON_PAGED, (SIZE_T)s->PageCount * sizeof(*pages),
                                     KI_TAG('M', 'm', 'R', 's'));
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&s->RelocLock);
    cached = __c11_atomic_load(&s->RelocBase, __ATOMIC_RELAXED);
    if (!cached && pages) {
        s->RelocPages = pages;
        pages = nullptr;
        cached = base;
        __c11_atomic_store(&s->RelocBase, base, __ATOMIC_RELEASE);
    }
    KeReleaseSpinLock(&s->RelocLock, irql);
    if (pages)
        ExFreePool(pages);
    return cached == base;
}

static BOOLEAN page_needs_relocation(PSECTION s, ULONG64 index)
{
    ULONG entry = s->RelocIndex[index];
    return (entry & RELOC_BLOCK_MASK) != RELOC_NO_BLOCK || (entry & RELOC_STRADDLED);
}

/*
 * applies the fixups of one block to page, held in out as a copy of the file's page. with the previous
 * page's block, only fixups that straddle into this page apply, and only their bytes in this page are written.
 */
static BOOLEAN relocate_block(PSECTION s, ULONG offset, ULONG block_page, ULONG page, LONG64 delta, PUCHAR out)
{
    USHORT entries[RELOC_BLOCK_ENTRIES];
    IMAGE_BASE_RELOCATION block;
    ULONG count;
    if (!NT_SUCCESS(read_reloc_block(s, offset, &block, entries, &count)))
        return FALSE;
    for (ULONG i = 0; i < count; i++) {
        ULONG width = fixup_width(entries[i]);
        if (!width)
            continue;
        ULONG in = entries[i] & 0xFFF;
        ULONG64 rva = ((ULONG64)block_page << PAGE_SHIFT) + in;
        if (rva + width > s->Size)
            continue;
        BOOLEAN straddles = in + width > PAGE_SIZE;
        if (block_page != page && !straddles)
            continue;
        UCHAR bytes[8];
        if (!straddles) {
            memcpy(bytes, out + in, width);
        } else if (!NT_SUCCESS(read_prototype(s, rva, bytes, width))) {
            return FALSE;
        }
        ULONG64 v = 0;
        memcpy(&v, bytes, width);
        v += (ULONG64)delta;
        memcpy(bytes, &v, width);
        for (ULONG b = 0; b < width; b++)
            if (((rva + b) >> PAGE_SHIFT) == page)
                out[(rva + b) & (PAGE_SIZE - 1)] = bytes[b];
    }
    return TRUE;
}

static BOOLEAN build_relocated_page(PSECTION s, ULONG page, LONG64 delta, PUCHAR out)
{
    ULONG64 prototype = MiSectionPage(s, page);
    if (!prototype)
        return FALSE;
    memcpy(out, HalPhysmap(prototype), PAGE_SIZE);
    ULONG entry = s->RelocIndex[page];
    if ((entry & RELOC_BLOCK_MASK) != RELOC_NO_BLOCK && !relocate_block(s, entry & RELOC_BLOCK_MASK, page, page, delta, out))
        return FALSE;
    if ((entry & RELOC_STRADDLED) && page > 0) {
        ULONG before = s->RelocIndex[page - 1] & RELOC_BLOCK_MASK;
        if (before != RELOC_NO_BLOCK && !relocate_block(s, before, page - 1, page, delta, out))
            return FALSE;
    }
    return TRUE;
}

/* the relocated page the section keeps for its shared base. 0 when out of memory. */
static ULONG64 shared_relocated_page(PSECTION s, ULONG page, LONG64 delta)
{
    ULONG64 pa = __atomic_load_n(&s->RelocPages[page], __ATOMIC_ACQUIRE);
    if (pa)
        return pa;
    pa = MmAllocatePageNoZero();
    if (!pa)
        return 0;
    if (!build_relocated_page(s, page, delta, HalPhysmap(pa))) {
        MmFreePage(pa);
        return 0;
    }
    ULONG64 expected = 0;
    if (!__atomic_compare_exchange_n(&s->RelocPages[page], &expected, pa, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        MmFreePage(pa);
        return expected;
    }
    return pa;
}

BOOLEAN MiSectionFaultPage(PMMVAD vad, ULONG_PTR page, ULONG protect, ULONG64 *pa, BOOLEAN *shared)
{
    PSECTION s = vad->Section;
    ULONG64 index = (vad->SectionOffset + (page - vad->StartVa)) >> PAGE_SHIFT;
    if (index >= __atomic_load_n(&s->PageCount, __ATOMIC_ACQUIRE))
        return FALSE;
    ULONG64 source = MiSectionPage(s, (ULONG)index);
    if (!source)
        return FALSE;
    /* a page the host took away faults the thread that touches it, every time. */
    if (MmWindowPageLost(s, source)) {
        MmWindowLostFault();
        return FALSE;
    }
    if ((vad->Flags & MM_VAD_RELOCATED) && page_needs_relocation(s, index)) {
        if (vad->Flags & MM_VAD_RELOCATED_SHARED) {
            source = shared_relocated_page(s, (ULONG)index, vad->RelocDelta);
            if (!source)
                return FALSE;
        } else {
            ULONG64 own = MmAllocatePageNoZero();
            if (!own)
                return FALSE;
            if (!build_relocated_page(s, (ULONG)index, vad->RelocDelta, HalPhysmap(own))) {
                MmFreePage(own);
                return FALSE;
            }
            *pa = own;
            *shared = FALSE;
            return TRUE;
        }
    }
    if ((s->Flags & SEC_IMAGE) && (protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE))) {
        ULONG64 copy = MmAllocatePageNoZero();
        if (!copy)
            return FALSE;
        memcpy(HalPhysmap(copy), HalPhysmap(source), PAGE_SIZE);
        *pa = copy;
        *shared = FALSE;
        return TRUE;
    }
    *pa = source;
    *shared = TRUE;
    return TRUE;
}

ULONG64 MiSectionReadyPage(PMMVAD vad, ULONG64 index, ULONG protect)
{
    PSECTION s = vad->Section;
    if (index >= __atomic_load_n(&s->PageCount, __ATOMIC_ACQUIRE) ||
        ((s->Flags & SEC_IMAGE) && (protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE))))
        return 0;
    PSECTION copy = __atomic_load_n(&s->Redirect, __ATOMIC_ACQUIRE);
    if (copy)
        return index < __atomic_load_n(&copy->PageCount, __ATOMIC_ACQUIRE) ? section_page_read(copy, (ULONG)index) : 0;
    ULONG64 source = section_page_read(s, (ULONG)index);
    if (source && MmWindowPageLost(s, source))
        return 0;
    if (source && (vad->Flags & MM_VAD_RELOCATED) && page_needs_relocation(s, index))
        source = (vad->Flags & MM_VAD_RELOCATED_SHARED) ? __atomic_load_n(&s->RelocPages[index], __ATOMIC_ACQUIRE) : 0;
    return source;
}

/* for mappings that cannot fault, such as system space views. */
static BOOLEAN commit_all(PSECTION s)
{
    for (ULONG i = 0; i < s->PageCount; i++)
        if (!MiSectionPage(s, i))
            return FALSE;
    return TRUE;
}

static void scatter(PSECTION s, ULONG64 offset, const void *data, SIZE_T length)
{
    const UCHAR *src = data;
    while (length) {
        ULONG page = (ULONG)(offset >> PAGE_SHIFT);
        ULONG in = (ULONG)(offset & (PAGE_SIZE - 1));
        SIZE_T n = PAGE_SIZE - in < length ? PAGE_SIZE - in : length;
        ULONG64 *slot = section_page_slot(s, page);
        if (!slot || !MiSectionPage(s, page))
            return;
        memcpy((PUCHAR)HalPhysmap(*slot) + in, src, n);
        src += n;
        offset += n;
        length -= n;
    }
}

static NTSTATUS copy_file_into(PSECTION s, PFILE_OBJECT file, ULONG64 file_offset, ULONG64 section_offset,
                               ULONG64 length)
{
    const ULONG chunk = 64 * 1024;
    PUCHAR buf = ExAllocatePool2(POOL_FLAG_NON_PAGED, chunk, KI_TAG('M', 'm', 'C', 'f'));
    if (!buf)
        return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS status = STATUS_SUCCESS;
    while (length) {
        ULONG n = length < chunk ? (ULONG)length : chunk;
        ULONG got = 0;
        status = IoReadFileObject(file, buf, n, file_offset, &got);
        if (status == STATUS_END_OF_FILE) {
            status = STATUS_SUCCESS;
            break;
        }
        if (!NT_SUCCESS(status))
            break;
        scatter(s, section_offset, buf, got);
        if (got < n)
            break;
        file_offset += got;
        section_offset += got;
        length -= got;
    }
    ExFreePool(buf);
    return status;
}

NTSTATUS MiParseImageHeaders(const void *headers, SIZE_T length, MI_IMAGE_INFO *info)
{
    const IMAGE_DOS_HEADER *dos = headers;
    if (length < sizeof(*dos) || dos->e_magic != IMAGE_DOS_SIGNATURE)
        return STATUS_INVALID_IMAGE_NOT_MZ;
    SIZE_T nt_offset = offsetof(IMAGE_NT_HEADERS64, OptionalHeader);
    if (dos->e_lfanew < 0 || (SIZE_T)dos->e_lfanew > length || length - dos->e_lfanew < nt_offset)
        return STATUS_INVALID_IMAGE_FORMAT;
    const IMAGE_NT_HEADERS64 *nt = (const void *)((const UCHAR *)headers + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return STATUS_INVALID_IMAGE_FORMAT;
    BOOLEAN pe32 = nt->FileHeader.Machine == IMAGE_FILE_MACHINE_I386;
    SIZE_T optional_size = pe32 ? sizeof(IMAGE_OPTIONAL_HEADER32) : sizeof(IMAGE_OPTIONAL_HEADER64);
    if (nt->FileHeader.SizeOfOptionalHeader < optional_size ||
        length - dos->e_lfanew - nt_offset < nt->FileHeader.SizeOfOptionalHeader)
        return STATUS_INVALID_IMAGE_FORMAT;
    IMAGE_OPTIONAL_HEADER64 normalized;
    const IMAGE_OPTIONAL_HEADER64 *opt = &nt->OptionalHeader;
    if (pe32) {
        const IMAGE_OPTIONAL_HEADER32 *o = (const void *)opt;
        if (o->Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC)
            return STATUS_INVALID_IMAGE_FORMAT;
        memset(&normalized, 0, sizeof(normalized));
        normalized.ImageBase = o->ImageBase;
        normalized.SizeOfImage = o->SizeOfImage;
        normalized.AddressOfEntryPoint = o->AddressOfEntryPoint;
        normalized.SizeOfHeaders = o->SizeOfHeaders;
        normalized.Subsystem = o->Subsystem;
        normalized.MajorSubsystemVersion = o->MajorSubsystemVersion;
        normalized.MinorSubsystemVersion = o->MinorSubsystemVersion;
        normalized.DllCharacteristics = o->DllCharacteristics;
        normalized.SizeOfStackReserve = o->SizeOfStackReserve;
        normalized.SizeOfStackCommit = o->SizeOfStackCommit;
        normalized.NumberOfRvaAndSizes = o->NumberOfRvaAndSizes;
        memcpy(normalized.DataDirectory, o->DataDirectory, sizeof(normalized.DataDirectory));
        opt = &normalized;
    } else if ((nt->FileHeader.Machine != IMAGE_FILE_MACHINE_ARM64 && nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) ||
               opt->Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    if (opt->NumberOfRvaAndSizes > IMAGE_NUMBEROF_DIRECTORY_ENTRIES ||
        (pe32 && opt->ImageBase + opt->SizeOfImage > 0x100000000ull))
        return STATUS_INVALID_IMAGE_FORMAT;
    if (opt->SizeOfImage == 0 || opt->SizeOfImage > (1u << 30) || opt->SizeOfHeaders > opt->SizeOfImage)
        return STATUS_INVALID_IMAGE_FORMAT;
    SIZE_T sections_end = (SIZE_T)dos->e_lfanew + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) +
                          nt->FileHeader.SizeOfOptionalHeader +
                          (SIZE_T)nt->FileHeader.NumberOfSections * sizeof(IMAGE_SECTION_HEADER);
    if (sections_end > length)
        return STATUS_INVALID_IMAGE_FORMAT;
    info->ImageBase = opt->ImageBase;
    info->SizeOfImage = opt->SizeOfImage;
    info->EntryPoint = opt->AddressOfEntryPoint;
    info->SizeOfHeaders = opt->SizeOfHeaders;
    info->Machine = nt->FileHeader.Machine;
    info->Subsystem = opt->Subsystem;
    info->SubsystemMajor = opt->MajorSubsystemVersion;
    info->SubsystemMinor = opt->MinorSubsystemVersion;
    info->DllCharacteristics = opt->DllCharacteristics;
    info->Characteristics = nt->FileHeader.Characteristics;
    info->StackReserve = opt->SizeOfStackReserve;
    info->StackCommit = opt->SizeOfStackCommit;
    info->Relocatable = !(nt->FileHeader.Characteristics & IMAGE_FILE_RELOCS_STRIPPED);
    info->ContainsCode = nt->OptionalHeader.SizeOfCode != 0 || opt->AddressOfEntryPoint != 0;
    const IMAGE_SECTION_HEADER *table = IMAGE_FIRST_SECTION(nt);
    for (ULONG i = 0; i < nt->FileHeader.NumberOfSections; i++)
        info->ContainsCode |= (table[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
    return STATUS_SUCCESS;
}

/* reads image bytes through the pages of an image section, false when a page is out of the image. */
static BOOLEAN read_image_rva(PSECTION s, ULONG rva, void *out, ULONG length)
{
    PUCHAR bytes = out;
    while (length) {
        ULONG page = rva >> PAGE_SHIFT, in = rva & (PAGE_SIZE - 1);
        ULONG n = PAGE_SIZE - in < length ? PAGE_SIZE - in : length;
        ULONG64 pa = page < s->PageCount ? MiSectionPage(s, page) : 0;
        if (!pa)
            return FALSE;
        memcpy(bytes, (const UCHAR *)HalPhysmap(pa) + in, n);
        bytes += n;
        rva += n;
        length -= n;
    }
    return TRUE;
}

#define COR_DIRECTORY 14
#define COR_FLAG_ILONLY 0x00000001
#define COR_FLAG_32BITREQUIRED 0x00000002
#define COR_FLAG_NATIVE_ENTRYPOINT 0x00000010

/*
 * a 32-bit image that holds managed code only and does not ask for 32 bits, what compilers make for any processor.
 * Windows starts such a program in a process of the processor's own width, where the runtime compiles it for that
 * width; the image header says 32 bits only because the format has no other way to write a neutral one.
 */
BOOLEAN MiImageIsPortableIl(PSECTION s)
{
    if (!(s->Flags & SEC_IMAGE) || s->Image.Machine != IMAGE_FILE_MACHINE_I386)
        return FALSE;
    IMAGE_DOS_HEADER dos;
    if (!read_image_rva(s, 0, &dos, sizeof(dos)) || dos.e_lfanew < 0 || dos.e_lfanew > 0x400)
        return FALSE;
    IMAGE_NT_HEADERS32 nt;
    if (!read_image_rva(s, (ULONG)dos.e_lfanew, &nt, sizeof(nt)) || nt.OptionalHeader.NumberOfRvaAndSizes <= COR_DIRECTORY)
        return FALSE;
    IMAGE_DATA_DIRECTORY directory = nt.OptionalHeader.DataDirectory[COR_DIRECTORY];
    if (!directory.VirtualAddress || directory.Size < 20)
        return FALSE;
    ULONG header[5];
    if (!read_image_rva(s, directory.VirtualAddress, header, sizeof(header)))
        return FALSE;
    ULONG flags = header[4];
    return (flags & COR_FLAG_ILONLY) && !(flags & (COR_FLAG_32BITREQUIRED | COR_FLAG_NATIVE_ENTRYPOINT));
}

static UCHAR protect_of(ULONG chars)
{
    BOOLEAN x = (chars & IMAGE_SCN_MEM_EXECUTE) != 0, w = (chars & IMAGE_SCN_MEM_WRITE) != 0;
    if (x)
        return w ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    return w ? PAGE_READWRITE : PAGE_READONLY;
}

static UCHAR merge_protect(UCHAR a, UCHAR b)
{
    BOOLEAN x = (a | b) & (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE);
    BOOLEAN w = (a | b) & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE);
    if (x)
        return w ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    return w ? PAGE_READWRITE : PAGE_READONLY;
}

static NTSTATUS set_file_name(PSECTION s, PFILE_OBJECT file)
{
    if (!file->FileName.Length)
        return STATUS_SUCCESS;
    s->FileName.Buffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, file->FileName.Length + sizeof(WCHAR), KI_TAG('M', 'm', 'F', 'n'));
    if (!s->FileName.Buffer)
        return STATUS_INSUFFICIENT_RESOURCES;
    memcpy(s->FileName.Buffer, file->FileName.Buffer, file->FileName.Length);
    s->FileName.Buffer[file->FileName.Length / sizeof(WCHAR)] = 0;
    s->FileName.Length = file->FileName.Length;
    s->FileName.MaximumLength = (USHORT)(file->FileName.Length + sizeof(WCHAR));
    return STATUS_SUCCESS;
}

static NTSTATUS image_protections(PSECTION s, const IMAGE_NT_HEADERS64 *nt)
{
    s->PageProtect = ExAllocatePool2(POOL_FLAG_NON_PAGED, s->PageCount, KI_TAG('M', 'm', 'P', 'p'));
    if (!s->PageProtect)
        return STATUS_INSUFFICIENT_RESOURCES;
    ULONG header_pages = (ULONG)BYTES_TO_PAGES(s->Image.SizeOfHeaders);
    for (ULONG i = 0; i < header_pages && i < s->PageCount; i++)
        s->PageProtect[i] = PAGE_READONLY;
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    for (USHORT i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        ULONG vsize = sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize : sec[i].SizeOfRawData;
        if ((ULONG64)sec[i].VirtualAddress + vsize > s->Image.SizeOfImage)
            return STATUS_INVALID_IMAGE_FORMAT;
        UCHAR p = protect_of(sec[i].Characteristics);
        ULONG first = sec[i].VirtualAddress >> PAGE_SHIFT;
        ULONG last = (ULONG)((sec[i].VirtualAddress + vsize + PAGE_SIZE - 1) >> PAGE_SHIFT);
        for (ULONG pg = first; pg < last && pg < s->PageCount; pg++)
            s->PageProtect[pg] = s->PageProtect[pg] ? merge_protect(s->PageProtect[pg], p) : p;
    }
    for (ULONG i = 0; i < s->PageCount; i++)
        if (!s->PageProtect[i])
            s->PageProtect[i] = PAGE_READONLY;
    return STATUS_SUCCESS;
}

/* lays out one page of an in-memory PE file the way the loader would. */
static void load_image_page(const UCHAR *file, ULONG64 file_size, const IMAGE_NT_HEADERS64 *nt, ULONG page, PUCHAR out)
{
    ULONG64 start = (ULONG64)page << PAGE_SHIFT, end = start + PAGE_SIZE;
    memset(out, 0, PAGE_SIZE);
    ULONG64 headers = nt->OptionalHeader.SizeOfHeaders < file_size ? nt->OptionalHeader.SizeOfHeaders : file_size;
    if (start < headers)
        memcpy(out, file + start, (headers < end ? headers : end) - start);
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    for (USHORT i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        ULONG raw = MiImageRawSize(nt, &sec[i]);
        if (!raw || !sec[i].PointerToRawData)
            continue;
        ULONG64 lo = sec[i].VirtualAddress, hi = lo + raw;
        if (hi <= start || lo >= end)
            continue;
        ULONG64 from = lo > start ? lo : start, to = hi < end ? hi : end;
        memcpy(out + (from - start), file + sec[i].PointerToRawData + (from - lo), to - from);
    }
}

static NTSTATUS validate_image_sections(const IMAGE_NT_HEADERS64 *nt, ULONG image_size, ULONG64 source_size)
{
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    for (USHORT i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        ULONG vsize = sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize : sec[i].SizeOfRawData;
        if ((ULONG64)sec[i].VirtualAddress + vsize > image_size ||
            (ULONG64)sec[i].PointerToRawData + sec[i].SizeOfRawData > source_size)
            return STATUS_INVALID_IMAGE_FORMAT;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS create_copied_image(PFILE_OBJECT file, BOOLEAN deny_disk_image, PSECTION *out);

/* built lazily from file data the guest can read in place. takes ownership of ref. */
static NTSTATUS create_source_image(PFILE_OBJECT file, ULONG64 pa, ULONG64 size, PVOID ref,
                                    const MimeRomEntry *rom, BOOLEAN deny_disk_image, PSECTION *out)
{
    /* The file object identifies the ROM entry. Verify that the image window
     * actually contains those bytes before recording any ROM provenance. */
    if (rom && (ref || pa != HalRomPhysical(rom) || !size || size != rom->size ||
                rom->offset > HalBootInfo->rom_size || size > HalBootInfo->rom_size - rom->offset)) {
        IoReleaseFileWindow(ref);
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    const UCHAR *data = HalPhysmap(pa);
    MI_IMAGE_INFO info;
    NTSTATUS status = MiParseImageHeaders(data, size, &info);
    if (!NT_SUCCESS(status)) {
        IoReleaseFileWindow(ref);
        return status;
    }
    const IMAGE_NT_HEADERS64 *nt = (const void *)(data + ((const IMAGE_DOS_HEADER *)data)->e_lfanew);
    status = validate_image_sections(nt, info.SizeOfImage, size);
    if (NT_SUCCESS(status) && deny_disk_image)
        status = STATUS_INVALID_IMAGE_HASH;
    PSECTION s = nullptr;
    if (NT_SUCCESS(status))
        status = alloc_section(info.SizeOfImage, &s);
    if (!NT_SUCCESS(status)) {
        IoReleaseFileWindow(ref);
        return status;
    }
    s->Flags = SEC_IMAGE;
    s->Protect = PAGE_EXECUTE_WRITECOPY;
    s->Image = info;
    s->RelocRva = image_directory(nt, IMAGE_DIRECTORY_ENTRY_BASERELOC).VirtualAddress;
    s->RelocSize = image_directory(nt, IMAGE_DIRECTORY_ENTRY_BASERELOC).Size;
    s->SourcePa = pa;
    s->SourceSize = size;
    s->SourceRef = ref;
    s->RomUserImage = rom && (info.Characteristics & IMAGE_FILE_EXECUTABLE_IMAGE) &&
                      (info.Subsystem == IMAGE_SUBSYSTEM_WINDOWS_GUI || info.Subsystem == IMAGE_SUBSYSTEM_WINDOWS_CUI);
    MmWindowSectionAttach(s);
    status = image_protections(s, nt);
    if (NT_SUCCESS(status))
        status = set_file_name(s, file);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(s);
        return status;
    }
    ObReferenceObject(file);
    s->File = file;
    *out = s;
    return STATUS_SUCCESS;
}

static PSECTION g_rom_images[1024];

/*
 * weak hash table of file image sections: a section leaves it when deleted. a section keeps its file window
 * mapped, so the same address and size mean the same bytes.
 */
#define FILE_IMAGE_BUCKETS 512
static LIST_ENTRY g_file_image_buckets[FILE_IMAGE_BUCKETS];
static KSPIN_LOCK g_file_image_lock;
static BOOLEAN g_file_image_init;

static ULONG file_image_bucket(ULONG64 pa, ULONG64 size)
{
    ULONG64 h = (pa >> 16) ^ (pa >> 32) ^ (size * 0x9E3779B97F4A7C15ull);
    return (ULONG)((h ^ (h >> 9)) & (FILE_IMAGE_BUCKETS - 1));
}

static void ensure_file_image_buckets(void)
{
    if (!g_file_image_init) {
        for (ULONG i = 0; i < FILE_IMAGE_BUCKETS; i++)
            InitializeListHead(&g_file_image_buckets[i]);
        g_file_image_init = TRUE;
    }
}

static BOOLEAN try_reference_section(PSECTION s)
{
    OBJECT_HEADER *h = OBJECT_TO_HEADER(s);
    LONG_PTR count = __atomic_load_n(&h->PointerCount, __ATOMIC_RELAXED);
    while (count > 0) {
        if (__atomic_compare_exchange_n(&h->PointerCount, &count, count + 1, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            return TRUE;
    }
    return FALSE;
}

static PSECTION find_file_image(ULONG64 pa, ULONG64 size, const MimeRomEntry *rom)
{
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_file_image_lock);
    PSECTION found = nullptr;
    if (g_file_image_init) {
        PLIST_ENTRY head = &g_file_image_buckets[file_image_bucket(pa, size)];
        for (PLIST_ENTRY e = head->Flink; e != head; e = e->Flink) {
            PSECTION s = CONTAINING_RECORD(e, SECTION, ImageLinks);
            if (s->SourcePa == pa && s->SourceSize == size && IoGetRomFile(s->File) == rom &&
                try_reference_section(s)) {
                found = s;
                break;
            }
        }
    }
    KeReleaseSpinLock(&g_file_image_lock, irql);
    return found;
}

static void remember_file_image(PSECTION s)
{
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_file_image_lock);
    ensure_file_image_buckets();
    InsertHeadList(&g_file_image_buckets[file_image_bucket(s->SourcePa, s->SourceSize)], &s->ImageLinks);
    s->ImageHashed = TRUE;
    KeReleaseSpinLock(&g_file_image_lock, irql);
}

static void forget_file_image(PSECTION s)
{
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_file_image_lock);
    if (s->ImageHashed) {
        RemoveEntryList(&s->ImageLinks);
        s->ImageHashed = FALSE;
    }
    KeReleaseSpinLock(&g_file_image_lock, irql);
}

static NTSTATUS create_image_section(PFILE_OBJECT file, BOOLEAN deny_disk_image, PSECTION *out)
{
    ULONG64 pa, size;
    PVOID ref;
    const MimeRomEntry *rom = IoGetRomFile(file);
    ULONG index = rom ? (ULONG)(rom - HalRomEntry(0)) : RTL_NUMBER_OF(g_rom_images);
    if (index < RTL_NUMBER_OF(g_rom_images)) {
        PSECTION cached = __atomic_load_n(&g_rom_images[index], __ATOMIC_ACQUIRE);
        if (cached) {
            ObReferenceObject(cached);
            *out = cached;
            return STATUS_SUCCESS;
        }
    }
    if (IoGetImageFileWindow(file, !deny_disk_image, &pa, &size, &ref)) {
        /* processes running the same image share its section, and so its built and relocated pages. */
        PSECTION shared = index >= RTL_NUMBER_OF(g_rom_images) ? find_file_image(pa, size, rom) : nullptr;
        if (shared) {
            IoReleaseFileWindow(ref);
            if (deny_disk_image) {
                ObDereferenceObject(shared);
                return STATUS_INVALID_IMAGE_HASH;
            }
            *out = shared;
            return STATUS_SUCCESS;
        }
        NTSTATUS status = create_source_image(file, pa, size, ref, rom, deny_disk_image, out);
        if (NT_SUCCESS(status) && index < RTL_NUMBER_OF(g_rom_images)) {
            PSECTION expected = nullptr;
            ObReferenceObject(*out);
            if (!__atomic_compare_exchange_n(&g_rom_images[index], &expected, *out, FALSE, __ATOMIC_ACQ_REL,
                                             __ATOMIC_ACQUIRE))
                ObDereferenceObject(*out);
        } else if (NT_SUCCESS(status)) {
            remember_file_image(*out);
        }
        return status;
    }
    return create_copied_image(file, deny_disk_image, out);
}

NTSTATUS MiCreateImageSection(PFILE_OBJECT file, PSECTION *out)
{
    return create_image_section(file, FALSE, out);
}

/* for files no window covers, such as files opened for writing: the image is read into memory. */
static NTSTATUS create_copied_image(PFILE_OBJECT file, BOOLEAN deny_disk_image, PSECTION *out)
{
    PUCHAR headers = ExAllocatePool2(POOL_FLAG_NON_PAGED, PAGE_SIZE, KI_TAG('M', 'm', 'H', 'd'));
    if (!headers)
        return STATUS_INSUFFICIENT_RESOURCES;
    ULONG got = 0;
    NTSTATUS status = IoReadFileObject(file, headers, PAGE_SIZE, 0, &got);
    MI_IMAGE_INFO info;
    const IMAGE_NT_HEADERS64 *nt = nullptr;
    if (NT_SUCCESS(status))
        status = MiParseImageHeaders(headers, got, &info);
    if (NT_SUCCESS(status)) {
        nt = (const void *)(headers + ((PIMAGE_DOS_HEADER)headers)->e_lfanew);
        /* The copied path has always accepted a short raw read and zero-filled the rest. */
        status = validate_image_sections(nt, info.SizeOfImage, ~(ULONG64)0);
    }
    if (NT_SUCCESS(status) && deny_disk_image)
        status = STATUS_INVALID_IMAGE_HASH;
    if (!NT_SUCCESS(status)) {
        ExFreePool(headers);
        /* like windows, an empty file is refused as a file no section can be made of. */
        return status == STATUS_END_OF_FILE ? STATUS_INVALID_FILE_FOR_SECTION : status;
    }
    PSECTION s;
    status = alloc_section(info.SizeOfImage, &s);
    if (!NT_SUCCESS(status)) {
        ExFreePool(headers);
        return status;
    }
    s->Flags = SEC_IMAGE;
    s->Protect = PAGE_EXECUTE_WRITECOPY;
    s->Image = info;
    s->RelocRva = image_directory(nt, IMAGE_DIRECTORY_ENTRY_BASERELOC).VirtualAddress;
    s->RelocSize = image_directory(nt, IMAGE_DIRECTORY_ENTRY_BASERELOC).Size;
    s->PageProtect = ExAllocatePool2(POOL_FLAG_NON_PAGED, s->PageCount, KI_TAG('M', 'm', 'P', 'p'));
    if (!s->PageProtect) {
        ExFreePool(headers);
        ObDereferenceObject(s);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    for (ULONG i = 0; i < s->PageCount; i++)
        s->PageProtect[i] = 0;
    ULONG header_pages = (ULONG)BYTES_TO_PAGES(info.SizeOfHeaders);
    for (ULONG i = 0; i < header_pages && i < s->PageCount; i++)
        s->PageProtect[i] = PAGE_READONLY;

    status = copy_file_into(s, file, 0, 0, info.SizeOfHeaders < got ? info.SizeOfHeaders : got);
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    for (USHORT i = 0; i < nt->FileHeader.NumberOfSections && NT_SUCCESS(status); i++) {
        ULONG vsize = sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize : sec[i].SizeOfRawData;
        ULONG raw = MiImageRawSize(nt, &sec[i]);
        if (raw && sec[i].PointerToRawData)
            status = copy_file_into(s, file, sec[i].PointerToRawData, sec[i].VirtualAddress, raw);
        UCHAR p = protect_of(sec[i].Characteristics);
        ULONG first = sec[i].VirtualAddress >> PAGE_SHIFT;
        ULONG last = (ULONG)((sec[i].VirtualAddress + vsize + PAGE_SIZE - 1) >> PAGE_SHIFT);
        for (ULONG pg = first; pg < last && pg < s->PageCount; pg++)
            s->PageProtect[pg] = s->PageProtect[pg] ? merge_protect(s->PageProtect[pg], p) : p;
    }
    for (ULONG i = 0; i < s->PageCount; i++)
        if (!s->PageProtect[i])
            s->PageProtect[i] = PAGE_READONLY;
    ExFreePool(headers);
    if (NT_SUCCESS(status))
        status = set_file_name(s, file);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(s);
        return status;
    }
    ObReferenceObject(file);
    s->File = file;
    *out = s;
    return STATUS_SUCCESS;
}

static ULONG64 hash_page(const void *page)
{
    const ULONG64 *words = page;
    ULONG64 hash = 0x9E3779B97F4A7C15ull;
    for (ULONG i = 0; i < PAGE_SIZE / sizeof(ULONG64); i++) {
        hash = (hash ^ words[i]) * 0xFF51AFD7ED558CCDull;
        hash ^= hash >> 29;
    }
    return hash ? hash : 1; /* zero means a failed write needs retry */
}

static ULONG64 zero_page_hash(void)
{
    static ULONG64 empty;
    ULONG64 hash = __atomic_load_n(&empty, __ATOMIC_RELAXED);
    if (!hash) {
        static const UCHAR zeros[PAGE_SIZE];
        hash = hash_page(zeros);
        __atomic_store_n(&empty, hash, __ATOMIC_RELAXED);
    }
    return hash;
}

static ULONG64 hash_section_page(PSECTION s, ULONG index)
{
    ULONG64 pa = section_page_read(s, index);
    return pa && MiGetPfn(pa) ? hash_page(HalPhysmap(pa)) : zero_page_hash();
}

/* the sections that copy a file views write, which reads and writes of the file look through. */
static LIST_ENTRY g_write_back = {&g_write_back, &g_write_back};
volatile LONG MmWriteBackSections;
/* one write back at a time, and the thread doing it, whose own writes of the file are not looked at again. */
static FAST_MUTEX g_write_back_lock;
static PVOID g_write_back_thread;
/* Protected by g_write_back_lock, including while the host releases the kernel lock. */
static ULONG64 g_write_snapshot[PAGE_SIZE / sizeof(ULONG64)];

static NTSTATUS write_back_attach(PSECTION s)
{
    /* Keep later writes out of the small-write buffer before publishing the section. */
    if (s->FileId && !FsWbPinMapping(s->FileVolume, s->FileId, FALSE))
        return STATUS_INSUFFICIENT_RESOURCES;
    ULONG64 state = KiAcquireDispatcherLock();
    InsertTailList(&g_write_back, &s->WriteBackLinks);
    __atomic_fetch_add(&MmWriteBackSections, 1, __ATOMIC_RELEASE);
    KiReleaseDispatcherLock(state);
    return STATUS_SUCCESS;
}

static void write_back_detach(PSECTION s)
{
    if (!s->WriteBackLinks.Flink)
        return;
    ULONG64 state = KiAcquireDispatcherLock();
    RemoveEntryList(&s->WriteBackLinks);
    s->WriteBackLinks.Flink = nullptr;
    KiReleaseDispatcherLock(state);
    __atomic_fetch_sub(&MmWriteBackSections, 1, __ATOMIC_ACQ_REL);
    if (s->FileId)
        FsWbUnpinMapping(s->FileVolume, s->FileId, FALSE);
}

/*
 * where the host gives no writable window of a file, a writable section is a copy of the file, and what its views
 * write reaches the file here: when a view is flushed or unmapped, when the file is read or written, and when the
 * section goes. a page is written when it is not what the file had, known by its hash, so a write to the file itself
 * is not undone by a page nothing changed.
 */
static NTSTATUS write_back_locked(PSECTION s, ULONG64 offset, ULONG64 length, PULONG_PTR transferred)
{
    ULONG64 size = __atomic_load_n(&s->Size, __ATOMIC_ACQUIRE);
    ULONG page_count = __atomic_load_n(&s->PageCount, __ATOMIC_ACQUIRE);
    if (!(s->Flags & MI_SECTION_WRITE_BACK) || !s->PageHash || !s->File || !length || offset >= size)
        return STATUS_SUCCESS;
    if (length > size - offset)
        length = size - offset;
    ULONG first = (ULONG)(offset >> PAGE_SHIFT), last = (ULONG)((offset + length + PAGE_SIZE - 1) >> PAGE_SHIFT);
    __atomic_store_n(&g_write_back_thread, PsCurrentThread(), __ATOMIC_RELEASE);
    NTSTATUS status = STATUS_SUCCESS;
    for (ULONG i = first; i < last && i < page_count; i++) {
        ULONG64 pa = section_page_read(s, i);
        ULONG64 *hslot = section_hash_slot(s, i);
        if (!pa || !MiGetPfn(pa) || !hslot)
            continue;
        ULONG64 hash = hash_page(HalPhysmap(pa));
        if (hash == *hslot)
            continue;
        ULONG64 at = (ULONG64)i << PAGE_SHIFT;
        ULONG bytes = size - at < PAGE_SIZE ? (ULONG)(size - at) : PAGE_SIZE, written = 0;
        memcpy(g_write_snapshot, HalPhysmap(pa), PAGE_SIZE);
        hash = hash_page(g_write_snapshot);
        status = IoWriteFileObject(s->File, g_write_snapshot, bytes, at, &written);
        if (transferred)
            *transferred += written;
        if (NT_SUCCESS(status) && written != bytes)
            status = STATUS_DISK_FULL;
        if (!NT_SUCCESS(status)) {
            *hslot = 0;
            break;
        }
        *hslot = hash;
    }
    __atomic_store_n(&g_write_back_thread, nullptr, __ATOMIC_RELEASE);
    return status;
}

static NTSTATUS section_write_back(PSECTION s, ULONG64 offset, ULONG64 length, PULONG_PTR transferred)
{
    if (s->Flags & MI_SECTION_WRITABLE_WINDOW)
        s = section_backing(s);
    if (!(s->Flags & MI_SECTION_WRITE_BACK))
        return STATUS_SUCCESS;
    ExAcquireFastMutex(&g_write_back_lock);
    BOOLEAN retired = s->WriteBackRetired && s->WriteBackLinks.Flink;
    NTSTATUS status = retired ? write_back_locked(s, 0, s->Size, transferred) :
                               write_back_locked(s, offset, length, transferred);
    if (retired && NT_SUCCESS(status))
        write_back_detach(s);
    ExReleaseFastMutex(&g_write_back_lock);
    if (retired && NT_SUCCESS(status))
        ObDereferenceObject(s); /* release the list's reference */
    return status;
}

/* Allocate the successor before publishing a writable copy. Final release can
 * then move the dirty pages and file reference even under memory pressure. */
static void write_back_finish_delete(PSECTION s)
{
    PSECTION reserve = s->WriteBackReserve;
    ExAcquireFastMutex(&g_write_back_lock);
    NTSTATUS status = write_back_locked(s, 0, s->Size, nullptr);
    if (NT_SUCCESS(status) || !s->WriteBackLinks.Flink) {
        write_back_detach(s);
        ExReleaseFastMutex(&g_write_back_lock);
        ObDereferenceObject(reserve);
        return;
    }

    reserve->Flags = MI_SECTION_WRITE_BACK;
    reserve->WriteBackRetired = TRUE;
    reserve->FileVolume = s->FileVolume;
    reserve->FileId = s->FileId;
    reserve->Size = s->Size;
    reserve->PageCount = s->PageCount;
    reserve->InitialPageCount = s->InitialPageCount;
    reserve->Pages = s->Pages;
    reserve->PageHash = s->PageHash;
    reserve->GrowPages = s->GrowPages;
    reserve->GrowHashes = s->GrowHashes;
    reserve->File = s->File;
    s->Pages = nullptr;
    s->PageHash = nullptr;
    s->GrowPages = nullptr;
    s->GrowHashes = nullptr;
    s->File = nullptr;
    /* The existing mapped-file pin and list reference transfer together. */
    ULONG64 state = KiAcquireDispatcherLock();
    InsertTailList(&s->WriteBackLinks, &reserve->WriteBackLinks);
    RemoveEntryList(&s->WriteBackLinks);
    s->WriteBackLinks.Flink = nullptr;
    KiReleaseDispatcherLock(state);
    ExReleaseFastMutex(&g_write_back_lock);
    KiLogPrintf("mm: retained dirty section of file %llu after writeback failure %08x", s->FileId, status);
}

NTSTATUS MiSectionWriteBack(PSECTION s, ULONG64 offset, ULONG64 length)
{
    return section_write_back(s, offset, length, nullptr);
}

/* the sections of the file, each referenced. a file has few. */
#define WRITE_BACK_BATCH 8
static NTSTATUS mapped_sections(ULONG volume, const ULONG64 *file_id, PSECTION local[WRITE_BACK_BATCH], PSECTION **out,
                                PULONG count)
{
    *out = local;
    *count = 0;
    if (__atomic_load_n(&g_write_back_thread, __ATOMIC_ACQUIRE) == PsCurrentThread())
        return STATUS_SUCCESS;
    ULONG room = WRITE_BACK_BATCH;
    for (;;) {
        ULONG needed = 0;
        ULONG64 state = KiAcquireDispatcherLock();
        for (PLIST_ENTRY e = g_write_back.Flink; e != &g_write_back; e = e->Flink) {
            PSECTION s = CONTAINING_RECORD(e, SECTION, WriteBackLinks);
            if ((volume == ~0u || s->FileVolume == volume) && (!file_id || s->FileId == *file_id))
                needed++;
        }
        if (needed <= room) {
            for (PLIST_ENTRY e = g_write_back.Flink; e != &g_write_back; e = e->Flink) {
                PSECTION s = CONTAINING_RECORD(e, SECTION, WriteBackLinks);
                if ((volume == ~0u || s->FileVolume == volume) && (!file_id || s->FileId == *file_id)) {
                    if (!ObReferenceObjectSafe(s)) {
                        KiReleaseDispatcherLock(state);
                        return STATUS_RETRY;
                    }
                    (*out)[(*count)++] = s;
                }
            }
            KiReleaseDispatcherLock(state);
            return STATUS_SUCCESS;
        }
        KiReleaseDispatcherLock(state);
        if (*out != local)
            ExFreePool(*out);
        *out = ExAllocatePool2(POOL_FLAG_NON_PAGED, (SIZE_T)needed * sizeof(PSECTION), KI_TAG('M','m','W','s'));
        if (!*out)
            return STATUS_INSUFFICIENT_RESOURCES;
        room = needed;
    }
}

/* the section that copies the file and can stand for a new one of this size, referenced. */
static PSECTION file_copy_section(PFILE_OBJECT file, ULONG64 size, ULONG allocation)
{
    ULONG volume;
    ULONG64 file_id;
    if ((allocation && allocation != SEC_COMMIT) || !__atomic_load_n(&MmWriteBackSections, __ATOMIC_ACQUIRE) ||
        !IoFileIdentity(file, &volume, &file_id))
        return nullptr;
    PSECTION found = nullptr;
    ULONG64 state = KiAcquireDispatcherLock();
    for (PLIST_ENTRY e = g_write_back.Flink; e != &g_write_back && !found; e = e->Flink) {
        PSECTION s = CONTAINING_RECORD(e, SECTION, WriteBackLinks);
        if ((s->Flags & MI_SECTION_WRITE_BACK) && !s->WriteBackRetired && s->FileVolume == volume && s->FileId == file_id && size <= s->Size &&
            ObReferenceObjectSafe(s)) {
            found = s;
        }
    }
    KiReleaseDispatcherLock(state);
    return found;
}

static void release_mapped_sections(PSECTION *found, PSECTION *local, ULONG count)
{
    for (ULONG i = 0; i < count; i++)
        ObDereferenceObject(found[i]);
    if (found != local && found)
        ExFreePool(found);
}

static NTSTATUS flush_mapped_sections(ULONG volume, const ULONG64 *file_id, ULONG64 offset, ULONG64 length,
                                     PULONG_PTR written)
{
    PSECTION local[WRITE_BACK_BATCH], *found;
    ULONG count;
    NTSTATUS status = mapped_sections(volume, file_id, local, &found, &count);
    if (NT_SUCCESS(status)) {
        for (ULONG i = 0; i < count; i++) {
            NTSTATUS one = section_write_back(found[i], offset, length, written);
            if (NT_SUCCESS(status))
                status = one;
            if (file_id && !NT_SUCCESS(status))
                break;
        }
    }
    release_mapped_sections(found, local, count);
    return status;
}

NTSTATUS MmFlushMappedFile(ULONG volume, ULONG64 file_id, ULONG64 offset, ULONG64 length, PULONG_PTR written)
{
    return flush_mapped_sections(volume, &file_id, offset, length, written);
}

NTSTATUS MmSyncMappedFile(ULONG volume, ULONG64 file_id, ULONG64 offset, ULONG64 length)
{
    return MmFlushMappedFile(volume, file_id, offset, length, nullptr);
}

NTSTATUS MmFlushMappedVolume(ULONG volume)
{
    return flush_mapped_sections(volume, nullptr, 0, ~0ull, nullptr);
}

NTSTATUS MmFlushAllMappedFiles(void)
{
    return flush_mapped_sections(~0u, nullptr, 0, ~0ull, nullptr);
}

/* Update the copied backing while excluding page writeback. A dirty page
 * remains dirty so that writes outside the changed range still reach disk. */
static void update_mapped_section(PSECTION s, ULONG64 offset, const void *data, ULONG64 length)
{
    ULONG64 size = __atomic_load_n(&s->Size, __ATOMIC_ACQUIRE);
    ULONG page_count = __atomic_load_n(&s->PageCount, __ATOMIC_ACQUIRE);
    ULONG64 at = offset, left = offset < size ? size - offset : 0;
    if (left > length)
        left = length;
    while (left) {
        ULONG index = (ULONG)(at >> PAGE_SHIFT), in = (ULONG)(at & (PAGE_SIZE - 1));
        ULONG n = PAGE_SIZE - in < left ? PAGE_SIZE - in : (ULONG)left;
        ULONG64 pa = index < page_count ? section_page_read(s, index) : 0;
        ULONG64 *hslot = section_hash_slot(s, index);
        if (pa && MiGetPfn(pa)) {
            PUCHAR page = HalPhysmap(pa);
            BOOLEAN clean = FALSE;
            if (!data && n == PAGE_SIZE) {
                memset(page, 0, PAGE_SIZE);
                /* A punched page has no old edits left to flush back into the hole. */
                if (hslot)
                    *hslot = zero_page_hash();
            } else {
                if (hslot) {
                    memcpy(g_write_snapshot, page, PAGE_SIZE);
                    clean = hash_page(g_write_snapshot) == *hslot;
                }
                if (data)
                    memcpy(page + in, (const UCHAR *)data + (at - offset), n);
                else
                    memset(page + in, 0, n);
                if (clean) {
                    if (data)
                        memcpy((PUCHAR)g_write_snapshot + in, (const UCHAR *)data + (at - offset), n);
                    else
                        memset((PUCHAR)g_write_snapshot + in, 0, n);
                    *hslot = hash_page(g_write_snapshot);
                }
            }
        }
        at += n;
        left -= n;
    }
}

NTSTATUS MmWriteMappedFile(FS_WB *wb, ULONG64 offset, const void *data, ULONG length, PULONG64 written)
{
    /* Page writeback already owns the mutex. If there are no copied
       sections, bypass the snapshot and mutex on the regular I/O path. */
    if (__atomic_load_n(&g_write_back_thread, __ATOMIC_ACQUIRE) == PsCurrentThread() ||
        !__atomic_load_n(&MmWriteBackSections, __ATOMIC_ACQUIRE))
        return MimeFsHostStatus(HalHypercallUnlocked(MIME_HC_FS_WRITE, wb->Host, offset, HalPhysicalOf(data),
                                                       length, 0, 0, written), FALSE);

    PSECTION local[WRITE_BACK_BATCH], *found;
    ULONG count;
    ExAcquireFastMutex(&g_write_back_lock);
    NTSTATUS status = mapped_sections(wb->Volume, &wb->FileId, local, &found, &count);
    if (NT_SUCCESS(status)) {
        status = MimeFsHostStatus(HalHypercallUnlocked(MIME_HC_FS_WRITE, wb->Host, offset, HalPhysicalOf(data),
                                                       length, 0, 0, written), FALSE);
        if (NT_SUCCESS(status) && *written <= length)
            for (ULONG i = 0; *written && i < count; i++)
                update_mapped_section(found[i], offset, data, *written);
    }
    ExReleaseFastMutex(&g_write_back_lock);
    release_mapped_sections(found, local, count);
    return status;
}

NTSTATUS MmZeroMappedFile(FS_WB *wb, ULONG64 op, ULONG64 start, ULONG64 end)
{
    if (start == end)
        return STATUS_SUCCESS;
    /* A copied section either takes its initial snapshot after zeroing or
       is already visible for the same update as every existing alias. */
    PFAST_MUTEX copy_lock = section_copy_lock(wb->Volume, wb->FileId);
    ExAcquireFastMutex(copy_lock);
    ExAcquireFastMutex(&g_write_back_lock);
    PSECTION local[WRITE_BACK_BATCH], *found;
    ULONG count;
    NTSTATUS status = mapped_sections(wb->Volume, &wb->FileId, local, &found, &count);
    if (NT_SUCCESS(status)) {
        ULONG64 zeroed = 0;
        status = FsWbZeroRange(wb, op, start, end, &zeroed);
        if (zeroed <= end - start) {
            for (ULONG i = 0; zeroed && i < count; i++)
                update_mapped_section(found[i], start, nullptr, zeroed);
        } else {
            status = STATUS_DATA_ERROR;
        }
    }
    ExReleaseFastMutex(&g_write_back_lock);
    ExReleaseFastMutex(copy_lock);
    release_mapped_sections(found, local, count);
    return status;
}

/*
 * FlushViewOfFile: what the views of the range changed reaches the file. like windows, memory that is no view
 * is STATUS_NOT_MAPPED_VIEW and a view of no file is STATUS_NOT_MAPPED_DATA.
 */
NTSTATUS NTAPI NtFlushVirtualMemory(HANDLE process_handle, PVOID *base, PSIZE_T size, PIO_STATUS_BLOCK iosb)
{
    PVOID b;
    SIZE_T n;
    if (!NT_SUCCESS(KiCopyFromUser(&b, base, sizeof(b))) || !NT_SUCCESS(KiCopyFromUser(&n, size, sizeof(n))))
        return STATUS_ACCESS_VIOLATION;
    PEPROCESS process;
    NTSTATUS status = PsReferenceProcessHandle(process_handle, PROCESS_VM_OPERATION, &process);
    if (!NT_SUCCESS(status))
        return status;
    PMMADDRESS_SPACE as = &process->AddressSpace;
    ULONG_PTR start = (ULONG_PTR)b & ~(ULONG_PTR)(PAGE_SIZE - 1);
    MiLockAddressSpace(as);
    PMMVAD vad = MiFindVad(as, start);
    PSECTION section = nullptr;
    ULONG64 offset = 0;
    if (!vad || (vad->Type != MiVadImage && vad->Type != MiVadMapped) || !vad->Section) {
        status = STATUS_NOT_MAPPED_VIEW;
    } else if (vad->Type == MiVadImage || !vad->Section->File) {
        status = (NTSTATUS)0xC0000088L; /* STATUS_NOT_MAPPED_DATA. */
    } else {
        /* no size is the rest of the view, and a size past its end is refused. */
        ULONG_PTR end = n ? ROUND_TO_PAGES(start + n) : vad->EndVa;
        if (n > vad->EndVa - start) {
            status = STATUS_NOT_MAPPED_VIEW;
        } else {
            n = end - start;
            section = vad->Section;
            offset = vad->SectionOffset + (start - vad->StartVa);
            ObReferenceObject(section);
        }
    }
    MiUnlockAddressSpace(as);
    ObDereferenceObject(process);
    if (!section)
        return status;
    status = MiSectionWriteBack(section, offset, n);
    ObDereferenceObject(section);
    b = (PVOID)start;
    IO_STATUS_BLOCK done = {.Status = status};
    NTSTATUS copied = KiCopyToUser(base, &b, sizeof(b));
    if (NT_SUCCESS(copied))
        copied = KiCopyToUser(size, &n, sizeof(n));
    if (NT_SUCCESS(copied) && iosb)
        copied = KiCopyToUser(iosb, &done, sizeof(done));
    return NT_SUCCESS(status) ? copied : status;
}

static NTSTATUS create_data_section(PFILE_OBJECT file, ULONG64 size, ULONG protect, ULONG flags,
                                    BOOLEAN allow_window, PSECTION *out)
{
    if (file && size == 0) {
        NTSTATUS status = IoQueryFileSize(file, &size);
        if (!NT_SUCCESS(status))
            return status;
        if (size == 0)
            return (NTSTATUS)0xC000011FL; /* STATUS_MAPPED_FILE_SIZE_ZERO. */
    }
    if (size == 0)
        return STATUS_INVALID_PARAMETER_4;
    PSECTION s;
    NTSTATUS status = alloc_section(size, &s);
    if (!NT_SUCCESS(status))
        return status;
    s->Flags = flags ? flags : SEC_COMMIT;
    s->Protect = protect;
    if (!file && (s->Flags & SEC_RESERVE) && !(s->Flags & SEC_IMAGE)) {
        s->ReserveCommit = ExAllocatePool2(POOL_FLAG_NON_PAGED, s->InitialPageCount, KI_TAG('M', 'm', 'S', 'c'));
        if (!s->ReserveCommit) {
            ObDereferenceObject(s);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    if (file) {
        ULONG64 pa, file_size;
        BOOLEAN writable = (protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) != 0;
        ObReferenceObject(file);
        s->File = file;
        IoFileIdentity(file, &s->FileVolume, &s->FileId);
        /* SEC_RESERVE sections can grow beyond the file's initial size, so avoid pinning a fixed host window. */
        allow_window = allow_window && !(flags & SEC_RESERVE);
        if (allow_window && writable && IoGetFileWindowEx(file, TRUE, size, &pa, &file_size, &s->SourceRef)) {
            /* views write the file's own pages, so file reads and writes see them at once. */
            s->SourcePa = pa;
            s->SourceSize = file_size;
            s->Flags |= MI_SECTION_WRITABLE_WINDOW;
            MmWindowSectionAttach(s);
        } else if (allow_window && !writable && IoGetFileWindow(file, &pa, &file_size, &s->SourceRef)) {
            /* views of a read-only section share the file's pages. */
            s->SourcePa = pa;
            s->SourceSize = file_size;
            s->Flags |= MI_SECTION_SHARE_SOURCE;
            MmWindowSectionAttach(s);
        } else {
            PFAST_MUTEX copy_lock = s->FileId ? section_copy_lock(s->FileVolume, s->FileId) : nullptr;
            if (copy_lock)
                ExAcquireFastMutex(copy_lock);
            status = copy_file_into(s, file, 0, 0, size);
            if (NT_SUCCESS(status) && writable && file->WriteAccess) {
                s->PageHash = ExAllocatePool2(POOL_FLAG_NON_PAGED, (SIZE_T)s->PageCount * sizeof(ULONG64),
                                              KI_TAG('M', 'm', 'P', 'h'));
                status = s->PageHash ? ObCreateObject(MmSectionType, nullptr, KernelMode, sizeof(SECTION),
                                                       (PVOID *)&s->WriteBackReserve) : STATUS_INSUFFICIENT_RESOURCES;
                if (NT_SUCCESS(status)) {
                    memset(s->WriteBackReserve, 0, sizeof(SECTION));
                    for (ULONG i = 0; i < s->PageCount; i++)
                        s->PageHash[i] = hash_section_page(s, i);
                    s->Flags |= MI_SECTION_WRITE_BACK;
                }
            }
            if (NT_SUCCESS(status) && (s->FileId || s->WriteBackReserve))
                status = write_back_attach(s);
            if (copy_lock)
                ExReleaseFastMutex(copy_lock);
        }
        if (NT_SUCCESS(status))
            status = set_file_name(s, file);
        if (!NT_SUCCESS(status)) {
            ObDereferenceObject(s);
            return status;
        }
        if (s->WriteBackReserve && s->FileId)
            MmWindowRedirect(s->FileVolume, s->FileId, s);
    }
    *out = s;
    return STATUS_SUCCESS;
}

NTSTATUS MiCreateDataSection(PFILE_OBJECT file, ULONG64 size, ULONG protect, ULONG flags, PSECTION *out)
{
    return create_data_section(file, size, protect, flags, TRUE, out);
}

/* A reserved view can commit past EOF. A fixed host window cannot write those bytes back. */
static NTSTATUS prepare_reserve_backing(PSECTION s)
{
    ExAcquireFastMutex(&g_section_grow_lock);
    NTSTATUS status = STATUS_SUCCESS;
    if (section_backing(s) == s) {
        PSECTION copy;
        status = create_data_section(s->File, s->Size, s->Protect, s->Flags & ~MI_SECTION_WRITABLE_WINDOW, FALSE, &copy);
        if (NT_SUCCESS(status)) {
            if (section_backing(s) == s)
                status = STATUS_NOT_SUPPORTED;
            ObDereferenceObject(copy);
        }
    }
    ExReleaseFastMutex(&g_section_grow_lock);
    return status;
}

NTSTATUS MiExtendSectionForView(PSECTION s, ULONG64 needed_size)
{
    if (!s || (s->Flags & SEC_IMAGE))
        return STATUS_INVALID_PARAMETER;
    if (needed_size <= __atomic_load_n(&s->Size, __ATOMIC_ACQUIRE))
        return STATUS_SUCCESS;

    ExAcquireFastMutex(&g_section_grow_lock);
    ULONG64 old_size = s->Size;
    ULONG old_pages = s->PageCount;
    if (needed_size <= old_size) {
        ExReleaseFastMutex(&g_section_grow_lock);
        return STATUS_SUCCESS;
    }
    ULONG64 new_pages64 = BYTES_TO_PAGES(needed_size);
    if (new_pages64 < s->InitialPageCount ||
        new_pages64 - s->InitialPageCount > (ULONG64)MI_GROW_DIR_SLOTS * MI_GROW_CHUNK_PAGES) {
        ExReleaseFastMutex(&g_section_grow_lock);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    ULONG new_pages = (ULONG)new_pages64;
    BOOLEAN has_hash = (s->Flags & MI_SECTION_WRITE_BACK) != 0;
    BOOLEAN has_commit = s->ReserveCommit != nullptr;
    ULONG need_chunks = (new_pages - s->InitialPageCount + MI_GROW_CHUNK_PAGES - 1) >> MI_GROW_CHUNK_SHIFT;

    if (has_commit && need_chunks && !s->GrowReserveCommit) {
        UCHAR *volatile *dir =
            ExAllocatePool2(POOL_FLAG_NON_PAGED, MI_GROW_DIR_SLOTS * sizeof(UCHAR *), KI_TAG('M', 'm', 'S', 'd'));
        if (!dir) {
            ExReleaseFastMutex(&g_section_grow_lock);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        __atomic_store_n(&s->GrowReserveCommit, dir, __ATOMIC_RELEASE);
    }
    if (need_chunks && !s->GrowPages) {
        ULONG64 *volatile *dir =
            ExAllocatePool2(POOL_FLAG_NON_PAGED, MI_GROW_DIR_SLOTS * sizeof(ULONG64 *), KI_TAG('M', 'm', 'G', 'd'));
        if (!dir) {
            ExReleaseFastMutex(&g_section_grow_lock);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        __atomic_store_n(&s->GrowPages, dir, __ATOMIC_RELEASE);
    }
    if (has_hash && need_chunks && !s->GrowHashes) {
        ULONG64 *volatile *hdir =
            ExAllocatePool2(POOL_FLAG_NON_PAGED, MI_GROW_DIR_SLOTS * sizeof(ULONG64 *), KI_TAG('M', 'm', 'G', 'h'));
        if (!hdir) {
            ExReleaseFastMutex(&g_section_grow_lock);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        __atomic_store_n(&s->GrowHashes, hdir, __ATOMIC_RELEASE);
    }
    for (ULONG d = 0; d < need_chunks; d++) {
        if (!s->GrowPages[d]) {
            ULONG64 *chunk =
                ExAllocatePool2(POOL_FLAG_NON_PAGED, MI_GROW_CHUNK_PAGES * sizeof(ULONG64), KI_TAG('M', 'm', 'G', 'p'));
            if (!chunk) {
                ExReleaseFastMutex(&g_section_grow_lock);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            __atomic_store_n(&s->GrowPages[d], chunk, __ATOMIC_RELEASE);
        }
        if (has_hash && !s->GrowHashes[d]) {
            ULONG64 *hchunk =
                ExAllocatePool2(POOL_FLAG_NON_PAGED, MI_GROW_CHUNK_PAGES * sizeof(ULONG64), KI_TAG('M', 'm', 'G', 'H'));
            if (!hchunk) {
                ExReleaseFastMutex(&g_section_grow_lock);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            __atomic_store_n(&s->GrowHashes[d], hchunk, __ATOMIC_RELEASE);
        }
        if (has_commit && !s->GrowReserveCommit[d]) {
            UCHAR *cchunk = ExAllocatePool2(POOL_FLAG_NON_PAGED, MI_GROW_CHUNK_PAGES, KI_TAG('M', 'm', 'S', 'k'));
            if (!cchunk) {
                ExReleaseFastMutex(&g_section_grow_lock);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            __atomic_store_n(&s->GrowReserveCommit[d], cchunk, __ATOMIC_RELEASE);
        }
    }

    PFAST_MUTEX copy_lock = s->File && s->FileId ? section_copy_lock(s->FileVolume, s->FileId) : nullptr;
    if (copy_lock)
        ExAcquireFastMutex(copy_lock);
    if (s->File) {
        ULONG64 file_size = 0;
        if (NT_SUCCESS(IoQueryFileSize(s->File, &file_size)) && file_size > old_size) {
            ULONG64 end_read = needed_size < file_size ? needed_size : file_size;
            if (old_size < end_read) {
                ULONG first_pg = (ULONG)(old_size >> PAGE_SHIFT);
                BOOLEAN boundary_clean = TRUE;
                ULONG64 boundary_pa = (old_size & (PAGE_SIZE - 1)) ? section_page_read(s, first_pg) : 0;
                if (has_hash && boundary_pa && MiGetPfn(boundary_pa)) {
                    ULONG64 *hs = section_hash_slot(s, first_pg);
                    boundary_clean = hs && hash_page(HalPhysmap(boundary_pa)) == *hs;
                }
                NTSTATUS st = copy_file_into(s, s->File, old_size, old_size, end_read - old_size);
                if (!NT_SUCCESS(st)) {
                    if (copy_lock)
                        ExReleaseFastMutex(copy_lock);
                    ExReleaseFastMutex(&g_section_grow_lock);
                    return st;
                }
                if (has_hash && (old_size & (PAGE_SIZE - 1)) && boundary_clean) {
                    ULONG64 *hs = section_hash_slot(s, first_pg);
                    if (hs)
                        *hs = hash_section_page(s, first_pg);
                }
            }
        }
        if (has_hash) {
            for (ULONG i = old_pages; i < new_pages; i++) {
                ULONG64 *hs = section_hash_slot(s, i);
                if (hs)
                    *hs = hash_section_page(s, i);
            }
        }
    }

    __atomic_store_n(&s->PageCount, new_pages, __ATOMIC_RELEASE);
    __atomic_store_n(&s->Size, needed_size, __ATOMIC_RELEASE);
    if (copy_lock)
        ExReleaseFastMutex(copy_lock);
    ExReleaseFastMutex(&g_section_grow_lock);
    return STATUS_SUCCESS;
}

/* reads image bytes from private pages that are not contiguous in memory. */
static void read_private(const ULONG64 *pages, ULONG64 rva, void *out, ULONG length)
{
    PUCHAR bytes = out;
    for (ULONG i = 0; i < length; i++, rva++)
        bytes[i] = *((PUCHAR)HalPhysmap(pages[rva >> PAGE_SHIFT]) + (rva & (PAGE_SIZE - 1)));
}

static void apply_relocations(PSECTION s, ULONG64 *pages, SIZE_T first, SIZE_T count, ULONG_PTR base)
{
    LONG64 delta = (LONG64)(base - s->Image.ImageBase);
    BOOLEAN partial = first || count < s->PageCount;
    ULONG off = 0;
    while (off + sizeof(IMAGE_BASE_RELOCATION) <= s->RelocSize) {
        IMAGE_BASE_RELOCATION block;
        ULONG64 rva = (ULONG64)s->RelocRva + off;
        if (rva + sizeof(block) > s->Size)
            return;
        if (!partial)
            read_private(pages, rva, &block, sizeof(block));
        else if (!NT_SUCCESS(read_prototype(s, rva, &block, sizeof(block))))
            return;
        if (block.SizeOfBlock < sizeof(block) || block.SizeOfBlock > s->RelocSize - off ||
            block.SizeOfBlock > s->Size - rva)
            return;
        for (ULONG i = sizeof(block); i + 2 <= block.SizeOfBlock; i += 2) {
            USHORT entry;
            if (!partial)
                read_private(pages, rva + i, &entry, sizeof(entry));
            else if (!NT_SUCCESS(read_prototype(s, rva + i, &entry, sizeof(entry))))
                return;
            ULONG width = fixup_width(entry);
            if (!width)
                continue;
            ULONG64 target = (ULONG64)block.VirtualAddress + (entry & 0xFFF);
            if (target + width > s->Size)
                continue;
            /* a fixup may straddle two pages. */
            UCHAR bytes[8];
            if (partial) {
                if (target + width <= (first << PAGE_SHIFT) || target >= ((first + count) << PAGE_SHIFT))
                    continue;
                if (!NT_SUCCESS(read_prototype(s, target, bytes, width)))
                    return;
            } else {
                read_private(pages, target, bytes, width);
            }
            ULONG64 v = 0;
            memcpy(&v, bytes, width);
            v += (ULONG64)delta;
            memcpy(bytes, &v, width);
            for (ULONG b = 0; b < width; b++) {
                SIZE_T page = (target + b) >> PAGE_SHIFT;
                if (page >= first && page - first < count)
                    *((PUCHAR)HalPhysmap(pages[page - first]) + ((target + b) & (PAGE_SIZE - 1))) = bytes[b];
            }
        }
        off += block.SizeOfBlock;
    }
}

/* Runtime MicrosoftSignedOnly admits exact immutable ROM user images.
 * Disk-backed images, including Microsoft-signed DLLs in SysX64, have no
 * user-mode signer decision bound to the bytes mapped. */
static BOOLEAN microsoft_only(PEPROCESS process)
{
    return (__atomic_load_n(&process->MitigationPolicy[MIME_POLICY_SIGNATURE], __ATOMIC_ACQUIRE) &
            MIME_SIGNATURE_MICROSOFT_ONLY) != 0;
}

static NTSTATUS map_view(PSECTION s, PEPROCESS process, PVOID *base, ULONG64 offset, SIZE_T *view_size,
                         ULONG protect, ULONG allocation_type, ULONG_PTR zero_bits, const MI_EXTENDED *ext,
                         ULONG_PTR caller_limit, BOOLEAN current_process_handle, ULONG64 *view_id)
{
    PMMADDRESS_SPACE as = &process->AddressSpace;
    MI_EXTENDED none = {};
    if (!ext)
        ext = &none;
    BOOLEAN image = (s->Flags & SEC_IMAGE) != 0;
    BOOLEAN replace = (allocation_type & MEM_REPLACE_PLACEHOLDER) != 0;
    if (replace && (image || !*base))
        return image ? STATUS_INVALID_PARAMETER : STATUS_CONFLICTING_ADDRESSES;
    if (zero_bits && !*base) {
        ULONG_PTR probe = ~0ull;
        NTSTATUS status = MiZeroBitsHighest(zero_bits, &probe);
        if (!NT_SUCCESS(status))
            return status;
    }
    if (s->Flags & MI_SECTION_WRITABLE_WINDOW) {
        if ((allocation_type & MEM_RESERVE) && section_backing(s) == s) {
            NTSTATUS status = prepare_reserve_backing(s);
            if (!NT_SUCCESS(status))
                return status;
        }
        s = section_backing(s);
    }
    ULONG avail_pages = __atomic_load_n(&s->PageCount, __ATOMIC_ACQUIRE);
    BOOLEAN reserve_view = !image && s->File && (allocation_type & MEM_RESERVE);
    if (image && (offset & 0xffff))
        return (NTSTATUS)0xC0000220L; /* STATUS_MAPPED_ALIGNMENT */
    ULONG64 first_page = offset >> PAGE_SHIFT;
    if (first_page >= avail_pages && !reserve_view)
        return STATUS_INVALID_VIEW_SIZE;
    SIZE_T pages = first_page < avail_pages ? avail_pages - (ULONG)first_page : 0;
    if (*view_size) {
        if (*view_size > 0x7FFFFFFF0000ull)
            return STATUS_INVALID_VIEW_SIZE;
        SIZE_T want = BYTES_TO_PAGES(*view_size + (offset & (PAGE_SIZE - 1)));
        if (want > pages && !reserve_view)
            return STATUS_INVALID_VIEW_SIZE;
        pages = want;
    }
    if (!pages)
        return STATUS_INVALID_VIEW_SIZE;
    SIZE_T bytes = pages << PAGE_SHIFT;

    MiLockAddressSpace(as);
    if (!as->Root) {
        MiUnlockAddressSpace(as);
        return STATUS_PROCESS_IS_TERMINATING;
    }
    /* Runtime activation takes the same address space lock as view publication. */
    if (image && !s->RomUserImage && microsoft_only(process)) {
        MiUnlockAddressSpace(as);
        return STATUS_INVALID_IMAGE_HASH;
    }
    ULONG_PTR va = (ULONG_PTR)*base;
    BOOLEAN relocated = FALSE;
    NTSTATUS status = STATUS_SUCCESS;
    PMMVAD placeholder = nullptr;
    if (image) {
        ULONG_PTR highest = ext->Highest;
        /* Only a native DLL can use the loader's explicit high-address range in a WoW64 process. */
        if (as->AllocationLimit && (!highest || highest >= as->AllocationLimit) &&
            (!highest || s->Image.Machine != MIME_NATIVE_MACHINE || !(s->Image.Characteristics & IMAGE_FILE_DLL)))
            highest = as->AllocationLimit - 1;
        if (!va)
            va = s->Image.ImageBase + offset;
        if ((highest && (va > highest || bytes - 1 > highest - va)) || !MiRangeIsFree(as, va, va + bytes)) {
            if (*base || !s->Image.Relocatable) {
                MiUnlockAddressSpace(as);
                return STATUS_CONFLICTING_ADDRESSES;
            }
            /* Reuse relocated pages only if the cached view fits this process's address range. */
            ULONG_PTR cached = __c11_atomic_load(&s->RelocBase, __ATOMIC_ACQUIRE);
            if (cached)
                cached += offset;
            if (cached && (!highest || (cached <= highest && bytes - 1 <= highest - cached)) &&
                MiRangeIsFree(as, cached, cached + bytes)) {
                va = cached;
            } else {
                ULONG_PTR lowest = 0;
                /* A native DLL based below the limit, such as wow64cpu, still needs a low fallback. */
                if (as->AllocationLimit && highest >= as->AllocationLimit &&
                    s->Image.ImageBase >= as->AllocationLimit)
                    lowest = as->AllocationLimit;
                status = highest ? MiFindFreeRangeEx(as, bytes, 0x10000, lowest, highest, TRUE, &va)
                                 : MiFindFreeRange(as, bytes, 0x10000, TRUE, &va);
            }
            relocated = TRUE;
        }
        relocated = relocated || va - offset != s->Image.ImageBase;
    } else if (replace) {
        va &= ~(ULONG_PTR)(PAGE_SIZE - 1);
        PMMVAD vad = MiFindVad(as, va);
        if (vad && (vad->Flags & MM_VAD_PLACEHOLDER) && vad->StartVa == va && vad->EndVa == va + bytes)
            placeholder = vad;
        else
            status = STATUS_CONFLICTING_ADDRESSES;
    } else if (va) {
        va &= ~(ULONG_PTR)(PAGE_SIZE - 1);
        if (!MiRangeIsFree(as, va, va + bytes))
            status = STATUS_CONFLICTING_ADDRESSES;
    } else {
        ULONG_PTR highest = ext->Highest;
        if (zero_bits) {
            ULONG_PTR limit = as->AllocationLimit ? as->AllocationLimit - 1 : 0x7FFFFFFEFFFFull;
            status = MiZeroBitsHighest(zero_bits, &limit);
            if (NT_SUCCESS(status) && (!highest || highest > limit))
                highest = limit;
        }
        if (NT_SUCCESS(status))
            status = MiFindFreeRangeEx(as, bytes, ext->Alignment, ext->Lowest, highest,
                                       (allocation_type & MEM_TOP_DOWN) != 0, &va);
    }
    if (!NT_SUCCESS(status)) {
        MiUnlockAddressSpace(as);
        return status;
    }
    /* WoW64 used to discard a successful native placement outside the caller's range.
     * Check that placement before publishing a view or writing the x86 outputs. */
    if (caller_limit && (va >= caller_limit || bytes > caller_limit - va)) {
        MiUnlockAddressSpace(as);
        /* Use validated image metadata for the local PE32+ loader status. */
        return current_process_handle && image && s->Image.Machine != IMAGE_FILE_MACHINE_I386
                   ? STATUS_INVALID_IMAGE_FORMAT : STATUS_NO_MEMORY;
    }

    PMMVAD vad = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(MMVAD), KI_TAG('M', 'm', 'V', 'd'));
    ULONG64 *private_pages = nullptr;
    /* a table the index cannot describe is relocated whole, right now, into private pages. */
    BOOLEAN lazy = vad && image && relocated && reloc_index(s) != nullptr;
    if (vad && image && relocated && !lazy)
        private_pages = ExAllocatePool2(POOL_FLAG_NON_PAGED, pages * sizeof(ULONG64), KI_TAG('M', 'm', 'R', 'p'));
    if (!vad || (image && relocated && !lazy && !private_pages)) {
        ExFreePool(vad);
        MiUnlockAddressSpace(as);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    vad->StartVa = va;
    vad->EndVa = va + bytes;
    vad->Type = image ? MiVadImage : MiVadMapped;
    vad->InitialProtect = image ? PAGE_EXECUTE_WRITECOPY : protect;
    vad->Section = s;
    vad->SectionOffset = first_page << PAGE_SHIFT;
    vad->Flags = replace ? MM_VAD_REPLACED : 0;
    vad->RelocDelta = 0;
    if (lazy) {
        vad->Flags |= MM_VAD_RELOCATED;
        vad->RelocDelta = (LONG64)(va - offset - s->Image.ImageBase);
        if (va > offset && share_relocated_pages(s, va - offset))
            vad->Flags |= MM_VAD_RELOCATED_SHARED;
    }
    ObReferenceObject(s);
    if (placeholder) {
        MiSwapVad(as, placeholder, vad);
    } else {
        status = MiInsertVad(as, vad);
        if (!NT_SUCCESS(status)) {
            ObDereferenceObject(s);
            ExFreePool(vad);
            if (private_pages)
                ExFreePool(private_pages);
            MiUnlockAddressSpace(as);
            return status;
        }
    }

    if (image && relocated && !lazy) {
        for (SIZE_T i = 0; i < pages; i++) {
            ULONG64 src = MiSectionPage(s, (ULONG)(first_page + i));
            private_pages[i] = src ? MmAllocatePageNoZero() : 0;
            if (!private_pages[i]) {
                status = STATUS_INSUFFICIENT_RESOURCES;
                break;
            }
            memcpy(HalPhysmap(private_pages[i]), HalPhysmap(src), PAGE_SIZE);
        }
        if (NT_SUCCESS(status) && s->RelocSize)
            apply_relocations(s, private_pages, first_page, pages, va - offset);
    }

    /* pages the section already holds are mapped now. the rest, and writable image pages that need a private copy, on first touch. */
    SIZE_T mapped_private = 0;
    BOOLEAN section_reserved = !image && !s->File && (s->Flags & SEC_RESERVE);
    ULONG64 *tbl = nullptr;
    ULONG_PTR tbl_base = ~(ULONG_PTR)0;
    ULONG_PTR flush_start = 0, flush_end = 0;
    for (SIZE_T i = 0; i < pages && NT_SUCCESS(status); i++) {
        ULONG_PTR pva = va + (i << PAGE_SHIFT);
        ULONG_PTR base = pva & ~((ULONG_PTR)0x1FFFFF);
        if (base != tbl_base) {
            tbl = MiWalk(as->Root, base, TRUE, 3);
            if (!tbl) {
                status = STATUS_INSUFFICIENT_RESOURCES;
                break;
            }
            tbl_base = base;
        }
        ULONG64 *pte = &tbl[(pva >> PAGE_SHIFT) & 0x1FF];
        ULONG prot = image ? s->PageProtect[first_page + i] : protect;
        BOOLEAN writable = (prot & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) != 0;
        if (lazy) {
            ULONG64 ready = MiSectionReadyPage(vad, first_page + i, prot);
            if (ready) {
                ULONG64 old = *pte;
                *pte = (ready & MM_PTE_ADDR_MASK) | MiSectionPteAttrs(s, prot, ready, TRUE) | MM_PTE_VALID;
                if (old & MM_PTE_VALID) {
                    if (!flush_end || pva < flush_start)
                        flush_start = pva;
                    if (pva + PAGE_SIZE > flush_end)
                        flush_end = pva + PAGE_SIZE;
                }
            } else {
                *pte = MiSectionSwPte(prot);
            }
            continue;
        }
        if (section_reserved || (!relocated && first_page + i >= avail_pages)) {
            if (section_reserved && MiSectionPageCommitted(s, (ULONG)(first_page + i)))
                *pte = MiSectionSwPte(prot);
            else
                *pte = MM_SWPTE_SECTION | ((ULONG64)(prot & 0x7FF) << MM_SWPTE_PROT_SHIFT);
            continue;
        }
        ULONG64 pa = relocated ? private_pages[i] : section_page_read(s, (ULONG)(first_page + i));
        if (!pa || (image && !relocated && writable)) {
            *pte = MiSectionSwPte(prot);
            continue;
        }
        ULONG64 attrs = MiSectionPteAttrs(s, prot, pa, !relocated);
        ULONG64 old = *pte;
        *pte = (pa & MM_PTE_ADDR_MASK) | attrs | MM_PTE_VALID;
        if (old & MM_PTE_VALID) {
            if (!flush_end || pva < flush_start)
                flush_start = pva;
            if (pva + PAGE_SIZE > flush_end)
                flush_end = pva + PAGE_SIZE;
        }
        if (private_pages)
            mapped_private++;
    }
    if (flush_end > flush_start)
        MiFlushTlbRange(flush_start, (flush_end - flush_start) >> PAGE_SHIFT, as->Asid);
    if (private_pages) {
        as->CommittedPages += mapped_private;
        MiAddResident((LONG64)mapped_private);
        for (SIZE_T i = mapped_private; i < pages && private_pages[i]; i++)
            MmFreePage(private_pages[i]);
        ExFreePool(private_pages);
    }
    if (!NT_SUCCESS(status)) {
        /* Remove the incomplete view while the address space is still locked. */
        MiReleasePages(as, va, va + bytes);
        if (placeholder)
            MiSwapVad(as, vad, placeholder);
        else
            MiRemoveVad(as, vad);
        MiUnlockAddressSpace(as);
        ObDereferenceObject(s);
        ExFreePool(vad);
        return status;
    }
    if (view_id) {
        if (++as->NextSectionViewId == 0)
            ++as->NextSectionViewId;
        vad->SectionViewId = *view_id = as->NextSectionViewId;
    }
    MiUnlockAddressSpace(as);
    if (placeholder)
        ExFreePool(placeholder);
    *base = (PVOID)va;
    *view_size = bytes;
    if (image && MIME_NATIVE_MACHINE == IMAGE_FILE_MACHINE_AMD64 && s->Image.ContainsCode &&
        s->Image.Machine != process->Machine &&
        !(PspIsWow64Process(process) && s->Image.Machine == IMAGE_FILE_MACHINE_AMD64))
        return STATUS_IMAGE_MACHINE_TYPE_MISMATCH;
    return relocated ? STATUS_IMAGE_NOT_AT_BASE : STATUS_SUCCESS;
}

NTSTATUS MiMapViewOfSectionEx(PSECTION s, PEPROCESS process, PVOID *base, ULONG64 offset, SIZE_T *view_size,
                              ULONG protect, ULONG allocation_type, ULONG_PTR zero_bits, const MI_EXTENDED *ext)
{
    NTSTATUS status = map_view(s, process, base, offset, view_size, protect, allocation_type, zero_bits, ext,
                               0, FALSE, nullptr);
    if (NT_SUCCESS(status) && (s->Flags & SEC_IMAGE) && PspImageNotifyRegistered())
        PspNotifyImage(&s->FileName, process, *base, *view_size, s->File);
    return status;
}

NTSTATUS MiMapViewOfSection(PSECTION s, PEPROCESS process, PVOID *base, ULONG64 offset, SIZE_T *view_size,
                            ULONG protect, ULONG allocation_type)
{
    return MiMapViewOfSectionEx(s, process, base, offset, view_size, protect, allocation_type, 0, nullptr);
}

/* with preserve the range stays reserved as a placeholder, which only works for a view made in one. */
static NTSTATUS unmap_view(PEPROCESS process, PVOID base, ULONG flags, ULONG64 view_id)
{
    PMMADDRESS_SPACE as = &process->AddressSpace;
    BOOLEAN preserve = (flags & UNMAP_PRESERVE_PLACEHOLDER) != 0;
    MiLockAddressSpace(as);
    PMMVAD vad = MiFindVad(as, (ULONG_PTR)base);
    if (!vad || (vad->Type != MiVadImage && vad->Type != MiVadMapped) ||
        (view_id && (vad->StartVa != (ULONG_PTR)base || vad->SectionViewId != view_id))) {
        MiUnlockAddressSpace(as);
        return STATUS_NOT_MAPPED_VIEW;
    }
    if (view_id)
        preserve = (vad->Flags & MM_VAD_REPLACED) != 0;
    if (preserve && ((ULONG_PTR)base != vad->StartVa || !(vad->Flags & MM_VAD_REPLACED))) {
        MiUnlockAddressSpace(as);
        return STATUS_CONFLICTING_ADDRESSES;
    }
    MiReleasePages(as, vad->StartVa, vad->EndVa);
    PSECTION section = vad->Section;
    ULONG64 view_offset = vad->SectionOffset, view_length = vad->EndVa - vad->StartVa;
    if (preserve) {
        vad->Section = nullptr;
        vad->SectionOffset = 0;
        vad->SectionViewId = 0;
        vad->Type = MiVadPrivate;
        vad->InitialProtect = PAGE_NOACCESS;
        vad->Flags = MM_VAD_PLACEHOLDER;
    } else {
        MiRemoveVad(as, vad);
    }
    MiUnlockAddressSpace(as);
    NTSTATUS status = STATUS_SUCCESS;
    if (section) {
        status = MiSectionWriteBack(section, view_offset, view_length);
        ObDereferenceObject(section);
    }
    if (!preserve)
        ExFreePool(vad);
    return status;
}

/* ALPC must be able to undo a failed copy even after the caller has
 * unmapped the range and reused the same address for another view. */
NTSTATUS MiMapAlpcView(PSECTION section, PVOID *base, SIZE_T *length, ULONG64 *id)
{
    PEPROCESS process = PsCurrentProcess();
    NTSTATUS status = map_view(section, process, base, 0, length, PAGE_READWRITE, 0, 0, nullptr, 0, FALSE, id);
    if (NT_SUCCESS(status) && (section->Flags & SEC_IMAGE) && PspImageNotifyRegistered())
        PspNotifyImage(&section->FileName, process, *base, *length, section->File);
    return status;
}

NTSTATUS MiUnmapAlpcView(PVOID base, ULONG64 id)
{
    return unmap_view(PsCurrentProcess(), base, 0, id);
}

NTSTATUS MiUnmapViewOfSectionEx(PEPROCESS process, PVOID base, ULONG flags)
{
    return unmap_view(process, base, flags, 0);
}

NTSTATUS MiUnmapViewOfSection(PEPROCESS process, PVOID base)
{
    return MiUnmapViewOfSectionEx(process, base, 0);
}

/* ------------------------------------------------ kernel shared sections */

NTSTATUS NTAPI MmCreateSharedSection(SIZE_T size, PVOID *kernel_base, PVOID *section)
{
    PSECTION s;
    NTSTATUS status = MiCreateDataSection(nullptr, size, PAGE_READWRITE, SEC_COMMIT, &s);
    if (!NT_SUCCESS(status))
        return status;
    if (commit_all(s))
        s->SystemVa = MmMapPagesInSystem(s->Pages, s->PageCount, MM_KERNEL_RW);
    if (!s->SystemVa) {
        ObDereferenceObject(s);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    *kernel_base = s->SystemVa;
    *section = s;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI MmCreatePhysicalSection(ULONG64 pa, SIZE_T size, PVOID *section)
{
    /* A zero page address means absent. Keep the last byte and the extra page slot representable. */
    if (!pa || (pa & ~MM_PTE_ADDR_MASK) || !size || size - 1 > (MM_PTE_ADDR_MASK | (PAGE_SIZE - 1)) - pa ||
        BYTES_TO_PAGES(size) >= 0xffffffffu)
        return STATUS_INVALID_PARAMETER;

    PSECTION s;
    NTSTATUS status = alloc_section(size, &s);
    if (!NT_SUCCESS(status))
        return status;
    s->Flags = SEC_COMMIT | MI_SECTION_PHYSICAL;
    s->Protect = PAGE_READWRITE;
    /* The cache type belongs to the whole section, including a partial last page. */
    BOOLEAN ram = MiGetPfn(pa) != nullptr;
    for (ULONG i = 0; i < s->PageCount; i++) {
        ULONG64 page = pa + ((ULONG64)i << PAGE_SHIFT);
        if (i && (MiGetPfn(page) != nullptr) != ram) {
            ObDereferenceObject(s);
            return STATUS_INVALID_PARAMETER;
        }
        s->Pages[i] = page;
    }
    /* ROM also lacks PFNs, but its writable views must still copy on write. */
    BOOLEAN rom = pa < MIME_RAM_BASE && pa + size > MIME_ROM_BASE && pa < MIME_ROM_BASE + HalBootInfo->rom_size;
    if (!ram && !rom)
        s->Flags |= MI_SECTION_WRITE_COMBINE;
    *section = s;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI MmMapWritableSection(PVOID object, PEPROCESS process, PVOID *base, ULONG64 offset, SIZE_T *size)
{
    PSECTION section = object;
    if (section->Flags & SEC_IMAGE)
        return STATUS_INVALID_PARAMETER;
    if (!(section->Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
        return STATUS_SECTION_PROTECTION;
    if (offset & 0xffff)
        return STATUS_INVALID_PARAMETER;
    ULONG protect = section->Protect & (PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY) ? PAGE_WRITECOPY : PAGE_READWRITE;
    return MiMapViewOfSection(section, process, base, offset, size, protect, 0);
}

NTSTATUS NTAPI MmMapSharedSectionUser(PVOID section, PEPROCESS process, PVOID *user_base, BOOLEAN writable)
{
    SIZE_T size = 0;
    *user_base = nullptr;
    return MiMapViewOfSection(section, process, user_base, 0, &size, writable ? PAGE_READWRITE : PAGE_READONLY,
                              MEM_TOP_DOWN);
}

NTSTATUS NTAPI MmMapViewInSystemSpace(PVOID section, PVOID *base, PSIZE_T size)
{
    PSECTION s = section;
    if (!s->SystemVa && commit_all(s))
        s->SystemVa = MmMapPagesInSystem(s->Pages, s->PageCount, MM_KERNEL_RW);
    if (!s->SystemVa)
        return STATUS_INSUFFICIENT_RESOURCES;
    *base = s->SystemVa;
    *size = (SIZE_T)s->PageCount << PAGE_SHIFT;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI MmUnmapViewInSystemSpace(PVOID base)
{
    return STATUS_SUCCESS;
}

/* -------------------------------------------------------- system services */

/* the rights a protection asks of a handle, with the names of the three ways to reach the pages. */
static ACCESS_MASK protection_rights(ULONG protect, ACCESS_MASK read, ACCESS_MASK write, ACCESS_MASK execute)
{
    switch (protect & 0xFF) {
    case PAGE_READWRITE:
        return write;
    case PAGE_EXECUTE:
        return execute;
    case PAGE_EXECUTE_READ:
    case PAGE_EXECUTE_WRITECOPY:
        return execute | read;
    case PAGE_EXECUTE_READWRITE:
        return execute | write;
    default:
        return read;
    }
}

NTSTATUS NTAPI NtCreateSection(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes,
                               PLARGE_INTEGER maximum_size, ULONG protect, ULONG allocation, HANDLE file_handle)
{
    if (allocation & MI_SECTION_INTERNAL_FLAGS)
        return STATUS_INVALID_PARAMETER;
    LARGE_INTEGER size = {};
    if (maximum_size && !NT_SUCCESS(KiCopyFromUser(&size, maximum_size, sizeof(size))))
        return STATUS_ACCESS_VIOLATION;
    if (size.QuadPart < 0)
        return STATUS_INVALID_PARAMETER_4;
    PFILE_OBJECT file = nullptr;
    NTSTATUS status;
    if (file_handle) {
        /* the file is read into the pages whatever they allow, so a section that can be written needs both. */
        ACCESS_MASK needed = protection_rights(protect, FILE_READ_DATA, FILE_READ_DATA | FILE_WRITE_DATA, FILE_EXECUTE);
        status = ObReferenceHandleFor(file_handle, needed, IoFileObjectTypeObject, KeGetPreviousMode(), &file);
        if (!NT_SUCCESS(status))
            return status;
    }
    PSECTION section;
    BOOLEAN shared = FALSE;
    if (allocation & SEC_IMAGE) {
        PEPROCESS process = PsCurrentProcess();
        /* a process that refuses low label images gets no section of one. */
        if (file && (process->MitigationPolicy[MIME_POLICY_IMAGE_LOAD] & MIME_IMAGE_LOAD_NO_LOW_LABEL)) {
            SD_BLOB *sd;
            if (NT_SUCCESS(ObReferenceSecurity(file, &sd)) && sd) {
                BOOLEAN low = SeSdIntegrityLevel(sd) < 0x2000;
                SeSdDereference(sd);
                if (low) {
                    ObDereferenceObject(file);
                    return STATUS_ACCESS_DENIED;
                }
            }
        }
        if (!file) {
            status = STATUS_INVALID_FILE_FOR_SECTION;
        } else {
            /* Validate known disk files before rejecting them, without constructing an image section. */
            BOOLEAN deny_disk_image = microsoft_only(process) && IopIsMimeFs(file) && file->FsContext &&
                                      !(file->Flags & FO_DIRECTORY_FILE) && !IoGetRomFile(file);
            status = create_image_section(file, deny_disk_image, &section);
            if (NT_SUCCESS(status) && !section->RomUserImage && microsoft_only(process)) {
                ObDereferenceObject(section);
                status = STATUS_INVALID_IMAGE_HASH;
            }
        }
    } else {
        /* like windows, the sections of a file are views of the same pages: a file views write a copy of has one. */
        section = file ? file_copy_section(file, (ULONG64)size.QuadPart, allocation) : nullptr;
        shared = section != nullptr;
        status = shared ? STATUS_SUCCESS : MiCreateDataSection(file, (ULONG64)size.QuadPart, protect, allocation, &section);
    }
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING name = {};
    if (NT_SUCCESS(status)) {
        status = ObCaptureObjectAttributes(attributes, &oa, &name);
        if (!NT_SUCCESS(status))
            ObDereferenceObject(section);
    }
    /* a name belongs to one object, so a named section is one of its own. */
    if (NT_SUCCESS(status) && shared && attributes && oa.ObjectName && oa.ObjectName->Length) {
        ObDereferenceObject(section);
        shared = FALSE;
        status = MiCreateDataSection(file, (ULONG64)size.QuadPart, protect, allocation, &section);
        if (!NT_SUCCESS(status))
            KiFreeCapturedString(&name);
    }
    if (file)
        ObDereferenceObject(file);
    if (!NT_SUCCESS(status))
        return status;
    HANDLE h;
    status = shared ? ObInsertObject(section, access, 0, &h)
                    : ObInsertObjectNamed(section, attributes ? &oa : nullptr, access, KeGetPreviousMode(), &h);
    KiFreeCapturedString(&name);
    if (NT_SUCCESS(status)) {
        NTSTATUS st = ObStoreHandle(handle, h);
        if (!NT_SUCCESS(st))
            status = st;
    }
    return status;
}

NTSTATUS NTAPI ZwCreateSection(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, PLARGE_INTEGER size,
                               ULONG protect, ULONG allocation, HANDLE file)
{
    PKTHREAD t = KiCurrentThread();
    KPROCESSOR_MODE old = t->PreviousMode;
    t->PreviousMode = KernelMode;
    NTSTATUS status = NtCreateSection(handle, access, attributes, size, protect, allocation, file);
    t->PreviousMode = old;
    return status;
}

NTSTATUS NTAPI NtOpenSection(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING name;
    NTSTATUS status = ObCaptureObjectAttributes(attributes, &oa, &name);
    if (!NT_SUCCESS(status))
        return status;
    HANDLE h;
    status = ObOpenObjectByName(&oa, MmSectionType, KeGetPreviousMode(), nullptr, access, nullptr, &h);
    if (NT_SUCCESS(status))
        status = ObStoreHandle(handle, h);
    KiFreeCapturedString(&name);
    return status;
}

static NTSTATUS capture_view(PVOID base, PVOID view_size, PLARGE_INTEGER offset, ULONG_PTR address_limit,
                             PVOID *mapped_base, SIZE_T *mapped_size, PLARGE_INTEGER mapped_offset)
{
    *mapped_size = 0;
    mapped_offset->QuadPart = 0;
    if (address_limit) {
        ULONG base32, size32 = 0;
        NTSTATUS status = KiCopyFromUser(&base32, base, sizeof(base32));
        if (NT_SUCCESS(status) && view_size)
            status = KiCopyFromUser(&size32, view_size, sizeof(size32));
        if (!NT_SUCCESS(status))
            return status;
        if ((ULONG64)base32 + size32 > address_limit)
            return STATUS_NO_MEMORY;
        *mapped_base = (PVOID)(ULONG_PTR)base32;
        *mapped_size = size32;
    } else if (!NT_SUCCESS(KiCopyFromUser(mapped_base, base, sizeof(*mapped_base))) ||
               (view_size && !NT_SUCCESS(KiCopyFromUser(mapped_size, view_size, sizeof(*mapped_size))))) {
        return STATUS_ACCESS_VIOLATION;
    }
    if (offset && !NT_SUCCESS(KiCopyFromUser(mapped_offset, offset, sizeof(*mapped_offset))))
        return STATUS_ACCESS_VIOLATION;
    return STATUS_SUCCESS;
}

static NTSTATUS return_mapped_view(NTSTATUS status, PSECTION section, PEPROCESS process, ULONG64 view_id,
                                   PVOID base, PVOID mapped_base, PVOID view_size, SIZE_T mapped_size, BOOLEAN wow32)
{
    /* Copy-out can fault in the caller's address space. Use the view identity
     * when reacquiring the target lock so a replacement at this VA survives. */
    NTSTATUS copied;
    if (wow32) {
        ULONG base32 = (ULONG)(ULONG_PTR)mapped_base, size32 = (ULONG)mapped_size;
        copied = KiCopyToUser(base, &base32, sizeof(base32));
        if (NT_SUCCESS(copied) && view_size)
            copied = KiCopyToUser(view_size, &size32, sizeof(size32));
    } else {
        copied = KiCopyToUser(base, &mapped_base, sizeof(mapped_base));
        if (NT_SUCCESS(copied) && view_size)
            copied = KiCopyToUser(view_size, &mapped_size, sizeof(mapped_size));
    }
    if (!NT_SUCCESS(copied)) {
        unmap_view(process, mapped_base, 0, view_id);
        return copied;
    }
    if (section->Flags & SEC_IMAGE) {
        if (PspImageNotifyRegistered())
            PspNotifyImage(&section->FileName, process, mapped_base, mapped_size, section->File);
        if (process == PsCurrentProcess())
            DbgkMapViewOfSection(mapped_base);
    }
    return status;
}

static NTSTATUS map_section(HANDLE section_handle, HANDLE process_handle, PVOID base, ULONG_PTR zero_bits,
                            SIZE_T commit_size, PLARGE_INTEGER offset, PVOID view_size, ULONG allocation_type,
                            ULONG protect, ULONG_PTR address_limit)
{
    PVOID b;
    SIZE_T vs;
    LARGE_INTEGER off;
    NTSTATUS status = capture_view(base, view_size, offset, address_limit, &b, &vs, &off);
    if (!NT_SUCCESS(status))
        return status;
    PSECTION section;
    ACCESS_MASK needed = protection_rights(protect, SECTION_MAP_READ, SECTION_MAP_WRITE, SECTION_MAP_EXECUTE);
    status = ObReferenceHandleFor(section_handle, needed, MmSectionType, KeGetPreviousMode(), &section);
    if (!NT_SUCCESS(status))
        return status;
    PEPROCESS process;
    status = PsReferenceProcessHandle(process_handle, PROCESS_VM_OPERATION, &process);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(section);
        return status;
    }
    ULONG64 view_id;
    /* data mapped executable counts as dynamic code. */
    if ((protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) &&
        !(section->Flags & SEC_IMAGE) && PsDynamicCodeBlocked(process))
        status = (NTSTATUS)0xC0000604L; /* STATUS_DYNAMIC_CODE_BLOCKED. */
    else
        status = map_view(section, process, &b, (ULONG64)off.QuadPart, &vs, protect, allocation_type,
                          zero_bits, nullptr, address_limit, process_handle == NtCurrentProcess(), &view_id);
    if (NT_SUCCESS(status) && !section->File && !(section->Flags & SEC_IMAGE) && (section->Flags & SEC_RESERVE) &&
        commit_size) {
        PVOID cbase = b;
        SIZE_T csize = commit_size < vs ? commit_size : vs;
        NTSTATUS cst = MiCommitSectionView(process, &cbase, &csize, protect, view_id);
        if (!NT_SUCCESS(cst)) {
            unmap_view(process, b, 0, view_id);
            status = cst;
        }
    }
    if (NT_SUCCESS(status))
        status = return_mapped_view(status, section, process, view_id, base, b, view_size, vs, address_limit != 0);
    ObDereferenceObject(process);
    ObDereferenceObject(section);
    return status;
}

static NTSTATUS map_section_ex(HANDLE section_handle, HANDLE process_handle, PVOID base, PLARGE_INTEGER offset,
                               PVOID view_size, ULONG allocation_type, ULONG protect,
                               PMEM_EXTENDED_PARAMETER parameters, ULONG count, ULONG_PTR address_limit)
{
    PVOID b;
    SIZE_T vs;
    LARGE_INTEGER off;
    if (!view_size)
        return STATUS_ACCESS_VIOLATION;
    NTSTATUS status = capture_view(base, view_size, offset, address_limit, &b, &vs, &off);
    if (!NT_SUCCESS(status))
        return status;
    if (!MiProtectionIsValid(protect & ~(ULONG)PAGE_TARGETS_INVALID))
        return STATUS_INVALID_PAGE_PROTECTION;
    if ((ULONG_PTR)b > 0x7FFFFFFEFFFFull || vs > 0x7FFFFFFF0000ull - (ULONG_PTR)b)
        return STATUS_INVALID_PARAMETER;
    PSECTION section;
    ACCESS_MASK needed = protection_rights(protect, SECTION_MAP_READ, SECTION_MAP_WRITE, SECTION_MAP_EXECUTE);
    status = ObReferenceHandleFor(section_handle, needed, MmSectionType, KeGetPreviousMode(), &section);
    if (!NT_SUCCESS(status))
        return status;
    PEPROCESS process;
    status = PsReferenceProcessHandle(process_handle, PROCESS_VM_OPERATION, &process);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(section);
        return status;
    }
    MI_EXTENDED ext;
    status = MiCaptureExtendedParameters(parameters, count, 0x66, KeGetPreviousMode() == UserMode,
                                         address_limit != 0, &ext);
    if (NT_SUCCESS(status) && ((ext.Attributes & ~0x260ull) || ext.Node > 1 || (allocation_type & ~(ULONG)0x20906000)))
        status = STATUS_INVALID_PARAMETER;
    if (NT_SUCCESS(status) && (allocation_type & MEM_REPLACE_PLACEHOLDER) &&
        (ext.Lowest || ext.Highest || ext.Alignment))
        status = STATUS_INVALID_PARAMETER;
    if (NT_SUCCESS(status) && ext.Alignment &&
        (ext.Alignment < 0x10000 || (ext.Alignment & (ext.Alignment - 1)) || ext.Alignment >= 0x7FFFFFFF0000ull))
        status = STATUS_INVALID_PARAMETER;
    if (NT_SUCCESS(status) && b && (ext.Lowest || ext.Highest || ext.Alignment))
        status = STATUS_INVALID_PARAMETER;
    if (NT_SUCCESS(status) && (allocation_type & (MEM_LARGE_PAGES | MEM_ROTATE)))
        status = STATUS_NOT_SUPPORTED;
    ULONG64 view_id;
    if (NT_SUCCESS(status))
        status = map_view(section, process, &b, (ULONG64)off.QuadPart, &vs,
                          protect & ~(ULONG)PAGE_TARGETS_INVALID, allocation_type, 0, &ext,
                          address_limit, process_handle == NtCurrentProcess(), &view_id);
    if (NT_SUCCESS(status))
        status = return_mapped_view(status, section, process, view_id, base, b, view_size, vs, address_limit != 0);
    ObDereferenceObject(process);
    ObDereferenceObject(section);
    return status;
}

NTSTATUS NTAPI NtMapViewOfSection(HANDLE section_handle, HANDLE process_handle, PVOID *base, ULONG_PTR zero_bits,
                                  SIZE_T commit_size, PLARGE_INTEGER offset, PSIZE_T view_size, SECTION_INHERIT inherit,
                                  ULONG allocation_type, ULONG protect)
{
    return map_section(section_handle, process_handle, base, zero_bits, commit_size, offset, view_size, allocation_type,
                       protect, 0);
}

NTSTATUS NTAPI NtMapViewOfSectionEx(HANDLE section_handle, HANDLE process_handle, PVOID *base, PLARGE_INTEGER offset,
                                    PSIZE_T view_size, ULONG allocation_type, ULONG protect,
                                    PMEM_EXTENDED_PARAMETER parameters, ULONG count)
{
    return map_section_ex(section_handle, process_handle, base, offset, view_size, allocation_type, protect,
                          parameters, count, 0);
}

/* Both x86 thunks pass the original argument vector through a native system call. */
NTSTATUS NTAPI MimeMapViewOfSection32(BOOLEAN extended, const ULONG *arguments)
{
    ULONG_PTR limit = PsCurrentProcess()->AddressSpace.AllocationLimit;
    if (KeGetPreviousMode() != UserMode || !limit)
        return STATUS_INVALID_SYSTEM_SERVICE;
    ULONG a[10];
    NTSTATUS status = KiCopyFromUser(a, arguments, (extended ? 9 : 10) * sizeof(*a));
    if (!NT_SUCCESS(status))
        return status;
    HANDLE section = (HANDLE)(LONG_PTR)(LONG)a[0], target = (HANDLE)(LONG_PTR)(LONG)a[1];
    PVOID base = (PVOID)(ULONG_PTR)a[2];
    if (extended)
        return map_section_ex(section, target, base, (PVOID)(ULONG_PTR)a[3], (PVOID)(ULONG_PTR)a[4],
                              a[5], a[6], (PVOID)(ULONG_PTR)a[7], a[8], limit);
    return map_section(section, target, base, a[3], a[4], (PVOID)(ULONG_PTR)a[5], (PVOID)(ULONG_PTR)a[6],
                       a[8], a[9], limit);
}

NTSTATUS NTAPI ZwMapViewOfSection(HANDLE section, HANDLE process, PVOID *base, ULONG_PTR zero_bits, SIZE_T commit,
                                  PLARGE_INTEGER offset, PSIZE_T view_size, SECTION_INHERIT inherit, ULONG allocation,
                                  ULONG protect)
{
    PSECTION s;
    NTSTATUS status = ObReferenceHandle(section, MmSectionType, KernelMode, (PVOID *)&s, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    PEPROCESS p;
    status = ObReferenceHandle(process, PsProcessTypeObject, KernelMode, (PVOID *)&p, nullptr);
    if (NT_SUCCESS(status)) {
        SIZE_T vs = view_size ? *view_size : 0;
        status = MiMapViewOfSection(s, p, base, offset ? (ULONG64)offset->QuadPart : 0, &vs, protect, allocation);
        if (NT_SUCCESS(status) && view_size)
            *view_size = vs;
        ObDereferenceObject(p);
    }
    ObDereferenceObject(s);
    return status;
}

/* whether an image view starts at the address, which a debugger hears of when it goes. */
static BOOLEAN image_view_at(PEPROCESS process, PVOID base)
{
    PMMADDRESS_SPACE as = &process->AddressSpace;
    MiLockAddressSpace(as);
    PMMVAD vad = MiFindVad(as, (ULONG_PTR)base);
    BOOLEAN image = vad && vad->Type == MiVadImage && vad->StartVa == (ULONG_PTR)base;
    MiUnlockAddressSpace(as);
    return image;
}

NTSTATUS NTAPI NtUnmapViewOfSection(HANDLE process_handle, PVOID base)
{
    PEPROCESS process;
    NTSTATUS status = PsReferenceProcessHandle(process_handle, PROCESS_VM_OPERATION, &process);
    if (!NT_SUCCESS(status))
        return status;
    BOOLEAN told = process == PsCurrentProcess() && process->DebugPort && image_view_at(process, base);
    status = MiUnmapViewOfSection(process, base);
    if (NT_SUCCESS(status) && told)
        DbgkUnMapViewOfSection(base);
    ObDereferenceObject(process);
    return status;
}

NTSTATUS NTAPI NtUnmapViewOfSectionEx(HANDLE process_handle, PVOID base, ULONG flags)
{
    if (flags & ~(ULONG)(UNMAP_WITH_TRANSIENT_BOOST | UNMAP_PRESERVE_PLACEHOLDER))
        return STATUS_INVALID_PARAMETER_3;
    if (KeGetPreviousMode() == UserMode && (ULONG_PTR)base > 0x7FFFFFFEFFFFull)
        return STATUS_NOT_MAPPED_VIEW;
    if ((flags & UNMAP_PRESERVE_PLACEHOLDER) && ((ULONG_PTR)base & (PAGE_SIZE - 1)))
        return STATUS_INVALID_PARAMETER_2;
    PEPROCESS process;
    NTSTATUS status = PsReferenceProcessHandle(process_handle, PROCESS_VM_OPERATION, &process);
    if (!NT_SUCCESS(status))
        return status;
    BOOLEAN told = process == PsCurrentProcess() && process->DebugPort && image_view_at(process, base);
    status = MiUnmapViewOfSectionEx(process, base, flags);
    if (NT_SUCCESS(status) && told)
        DbgkUnMapViewOfSection(base);
    ObDereferenceObject(process);
    return status;
}

NTSTATUS NTAPI ZwUnmapViewOfSection(HANDLE process, PVOID base)
{
    PEPROCESS p;
    NTSTATUS status = ObReferenceHandle(process, PsProcessTypeObject, KernelMode, (PVOID *)&p, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    status = MiUnmapViewOfSection(p, base);
    ObDereferenceObject(p);
    return status;
}

typedef struct _SECTION_BASIC_INFORMATION {
    PVOID BaseAddress;
    ULONG AllocationAttributes;
    LARGE_INTEGER MaximumSize;
} SECTION_BASIC_INFORMATION;

/* what NtQuerySection's SectionImageInformation and ProcessImageInformation tell of an image section. */
void MmGetSectionImageInformation(PSECTION s, SECTION_IMAGE_INFORMATION *image)
{
    memset(image, 0, sizeof(*image));
    image->TransferAddress = (PVOID)(s->Image.ImageBase + s->Image.EntryPoint);
    image->MaximumStackSize = s->Image.StackReserve;
    image->CommittedStackSize = s->Image.StackCommit;
    image->SubSystemType = s->Image.Subsystem;
    image->SubSystemMajorVersion = s->Image.SubsystemMajor;
    image->SubSystemMinorVersion = s->Image.SubsystemMinor;
    image->ImageCharacteristics = s->Image.Characteristics;
    image->DllCharacteristics = s->Image.DllCharacteristics;
    image->Machine = s->Image.Machine;
    image->ImageContainsCode = s->Image.ContainsCode;
}

NTSTATUS NTAPI NtQuerySection(HANDLE handle, ULONG klass, PVOID info, SIZE_T length, PSIZE_T returned)
{
    PSECTION s;
    NTSTATUS status = ObReferenceHandleFor(handle, SECTION_QUERY, MmSectionType, KeGetPreviousMode(), &s);
    if (!NT_SUCCESS(status))
        return status;
    union {
        SECTION_BASIC_INFORMATION basic;
        SECTION_IMAGE_INFORMATION image;
    } out;
    SIZE_T size;
    memset(&out, 0, sizeof(out));
    if (klass == 0) {
        out.basic.AllocationAttributes = s->Flags & ~MI_SECTION_INTERNAL_FLAGS;
        PSECTION backing = (s->Flags & MI_SECTION_WRITABLE_WINDOW) ? section_backing(s) : s;
        out.basic.MaximumSize.QuadPart = (LONGLONG)__atomic_load_n(&backing->Size, __ATOMIC_ACQUIRE);
        size = sizeof(out.basic);
    } else if (klass == 1 && (s->Flags & SEC_IMAGE)) {
        MmGetSectionImageInformation(s, &out.image);
        size = sizeof(out.image);
    } else {
        ObDereferenceObject(s);
        return STATUS_INVALID_INFO_CLASS;
    }
    if (length < size)
        status = STATUS_INFO_LENGTH_MISMATCH;
    else
        status = KiCopyToUser(info, &out, size);
    if (returned)
        KiCopyToUser(returned, &size, sizeof(size));
    ObDereferenceObject(s);
    return status;
}

void MiInitializeSections(void)
{
    OBJECT_TYPE_INITIALIZER init = {};
    init.ValidAccessMask = SECTION_ALL_ACCESS;
    init.DeleteProcedure = section_delete;
    ObSetGenericMapping(&init, 0x20005, 0x20002, 0x20008, 0xF001F);
    MmSectionType = ObCreateObjectType(L"Section", &init);
    ExInitializeFastMutex(&g_write_back_lock);
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_section_copy_locks); i++)
        ExInitializeFastMutex(&g_section_copy_locks[i]);
    ExInitializeFastMutex(&g_section_grow_lock);
}
