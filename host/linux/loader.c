/*
 * loads ntoskrnl.exe and x64 page tables for direct entry in long mode. all kernel-half root entries exist
 * initially, so copied process roots share kernel tables added later.
 */
#include "../vmm/vmm.h"

#include "../rom.h"

#include <stdlib.h>
#include <string.h>

#define LAYOUT_KERNEL 0x200000ull

#define PTE_P (1ull << 0)
#define PTE_RW (1ull << 1)
#define PTE_PS (1ull << 7)
#define PTE_G (1ull << 8)
#define PTE_NX (1ull << 63)
#define PTE_A (1ull << 5)
#define PTE_D (1ull << 6)
#define PTE_ADDR_MASK 0x000FFFFFFFFFF000ull

#define IMAGE_SCN_CNT_UNINITIALIZED_DATA 0x80u
#define IMAGE_SCN_MEM_DISCARDABLE 0x02000000u
#define IMAGE_SCN_MEM_EXECUTE 0x20000000u
#define IMAGE_SCN_MEM_WRITE 0x80000000u

typedef struct TableAlloc {
    MimeVm *vm;
    uint64_t next;
    uint64_t end;
} TableAlloc;

static uint64_t alloc_table(TableAlloc *ta)
{
    if (ta->next + MIME_PAGE_SIZE > ta->end)
        mime_fatal("out of boot page table memory");
    uint64_t pa = ta->next;
    ta->next += MIME_PAGE_SIZE;
    memset(mime_vm_phys(ta->vm, pa, MIME_PAGE_SIZE), 0, MIME_PAGE_SIZE);
    return pa;
}

static uint64_t *table_ptr(TableAlloc *ta, uint64_t pa)
{
    return mime_vm_phys(ta->vm, pa, MIME_PAGE_SIZE);
}

/* returns the table for `level` covering va, creating intermediate tables. */
static uint64_t *walk(TableAlloc *ta, uint64_t root, uint64_t va, int level)
{
    uint64_t *table = table_ptr(ta, root);
    for (int l = 0; l < level; l++) {
        int shift = 39 - 9 * l;
        uint64_t idx = (va >> shift) & 0x1FF;
        if (!(table[idx] & PTE_P))
            table[idx] = alloc_table(ta) | PTE_P | PTE_RW | PTE_A;
        table = table_ptr(ta, table[idx] & PTE_ADDR_MASK);
    }
    return table;
}

static void map_page(TableAlloc *ta, uint64_t root, uint64_t va, uint64_t pa, uint64_t attrs)
{
    uint64_t *pt = walk(ta, root, va, 3);
    pt[(va >> 12) & 0x1FF] = (pa & PTE_ADDR_MASK) | attrs | PTE_P | PTE_A;
}

static void map_physmap(TableAlloc *ta, uint64_t root, uint64_t ram_base, uint64_t ram_size)
{
    for (uint64_t pa = ram_base; pa < ram_base + ram_size; pa += 1ull << 21) {
        uint64_t va = MIME_KVA_PHYSMAP + pa;
        uint64_t *pd = walk(ta, root, va, 2);
        pd[(va >> 21) & 0x1FF] = pa | PTE_P | PTE_RW | PTE_PS | PTE_G | PTE_NX | PTE_A | PTE_D;
    }
}

/* the file window range, read only in 1 GiB pages. */
static void map_windows(TableAlloc *ta, uint64_t root)
{
    for (uint64_t pa = MIME_WINDOW_BASE; pa < MIME_WINDOW_BASE + MIME_WINDOW_SIZE; pa += 1ull << 30) {
        uint64_t va = MIME_KVA_PHYSMAP + pa;
        uint64_t *pdpt = walk(ta, root, va, 1);
        pdpt[(va >> 30) & 0x1FF] = pa | PTE_P | PTE_PS | PTE_G | PTE_NX | PTE_A;
    }
}

/* the system files, read only, at physmap + rom_phys. */
static void map_rom(TableAlloc *ta, uint64_t root, uint64_t pa, uint64_t size)
{
    for (uint64_t off = 0; off < size; off += MIME_PAGE_SIZE)
        map_page(ta, root, MIME_KVA_PHYSMAP + pa + off, pa + off, PTE_G | PTE_NX);
}

static inline uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

static inline uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32;
}

static bool apply_relocations(uint8_t *image, uint32_t image_size, uint32_t reloc_rva, uint32_t reloc_size, int64_t delta)
{
    if (reloc_rva > image_size || reloc_size > image_size - reloc_rva)
        return false;
    uint32_t off = 0;
    while (reloc_size - off >= 8) {
        uint32_t page = rd32(image + reloc_rva + off);
        uint32_t block = rd32(image + reloc_rva + off + 4);
        if (block < 8 || (block & 1) || block > reloc_size - off)
            return false;
        for (uint32_t i = 8; i + 2 <= block; i += 2) {
            uint16_t entry = rd16(image + reloc_rva + off + i);
            uint32_t type = entry >> 12;
            uint64_t rva = (uint64_t)page + (entry & 0xFFF);
            if (type == 0)
                continue;
            if (type != 10 || rva + 8 > image_size)
                return false; /* only IMAGE_REL_BASED_DIR64 on x64. */
            uint64_t v = rd64(image + rva) + (uint64_t)delta;
            memcpy(image + rva, &v, 8);
        }
        off += block;
    }
    return off == reloc_size;
}

/* The pinned kernel layout names its empty discardable alignment sections Pad1 through Pad4. */
static bool is_kernel_padding(const uint8_t *s)
{
    uint32_t flags = rd32(s + 36);
    uint32_t required = IMAGE_SCN_CNT_UNINITIALIZED_DATA | IMAGE_SCN_MEM_DISCARDABLE;
    return !memcmp(s, "Pad", 3) && s[3] >= '1' && s[3] <= '4' && !rd32(s + 4) &&
           rd32(s + 16) == 0 && (flags & required) == required;
}

bool mime_vm_load_kernel(MimeVm *vm)
{
    const char *path = "\\Windows\\System32\\ntoskrnl.exe";
    const MimeRomEntry *entry = mime_rom_find(path);
    if (!entry) {
        mime_error("this mime binary embeds no kernel");
        return false;
    }
    const uint8_t *file = mime_rom + entry->offset;
    size_t file_size = entry->size;
    bool ok = false;
    if (file_size < 0x200 || rd16(file) != 0x5A4D)
        goto out;
    uint32_t pe = rd32(file + 0x3C);
    if ((uint64_t)pe + 0x108 > file_size || rd32(file + pe) != 0x00004550)
        goto out;
    uint16_t machine = rd16(file + pe + 4);
    uint16_t nsections = rd16(file + pe + 6);
    uint16_t opt_size = rd16(file + pe + 20);
    const uint8_t *opt = file + pe + 24;
    if (machine != 0x8664 || opt_size < 160 || opt_size > file_size - pe - 24 || rd16(opt) != 0x20B) {
        mime_error("kernel image is not a pe32+ x64 image");
        goto out;
    }
    uint32_t entry_rva = rd32(opt + 16);
    uint64_t image_base = rd64(opt + 24);
    uint32_t image_size = rd32(opt + 56);
    uint32_t headers_size = rd32(opt + 60);
    uint32_t reloc_rva = rd32(opt + 112 + 5 * 8);
    uint32_t reloc_size = rd32(opt + 112 + 5 * 8 + 4);
    const uint8_t *sections = opt + opt_size;
    if (!image_size || !headers_size || headers_size > image_size || headers_size > file_size ||
        entry_rva >= image_size || (size_t)(sections - file) + (size_t)nsections * 40 > headers_size)
        goto out;

    MimeBootInfo *boot = vm->boot;
    uint64_t kernel_phys = MIME_RAM_BASE + LAYOUT_KERNEL;
    uint64_t kernel_virt = MIME_KVA_KERNEL + LAYOUT_KERNEL;
    uint64_t span = MIME_ALIGN_UP((uint64_t)image_size, MIME_PAGE_SIZE);
    uint8_t *image = mime_vm_phys(vm, kernel_phys, span);
    if (!image)
        goto out;
    /* This loader runs once on fresh anonymous KVM RAM. Untouched BSS and holes already read as zero. */
    memcpy(image, file, headers_size);
    uint64_t previous_end = MIME_ALIGN_UP((uint64_t)headers_size, MIME_PAGE_SIZE);
    bool executable_entry = false;

    for (uint16_t i = 0; i < nsections; i++) {
        const uint8_t *s = sections + i * 40;
        uint32_t vsize = rd32(s + 8);
        uint32_t rva = rd32(s + 12);
        uint32_t raw_size = rd32(s + 16);
        uint32_t raw_ptr = rd32(s + 20);
        uint32_t copy = MIME_MIN(raw_size, vsize ? vsize : raw_size);
        uint32_t mapped = vsize ? vsize : raw_size;
        if (!mapped)
            continue;
        if ((rva & (MIME_PAGE_SIZE - 1)) || rva < previous_end || (uint64_t)rva + mapped > image_size ||
            (copy && (uint64_t)raw_ptr + copy > file_size))
            goto out;
        previous_end = (uint64_t)rva + mapped;
        if (copy)
            memcpy(image + rva, file + raw_ptr, copy);
        if ((rd32(s + 36) & IMAGE_SCN_MEM_EXECUTE) && entry_rva >= rva && entry_rva - rva < copy)
            executable_entry = true;
    }

    if (!executable_entry)
        goto out;
    int64_t delta = (int64_t)(kernel_virt - image_base);
    if (delta && (!reloc_size || !apply_relocations(image, image_size, reloc_rva, reloc_size, delta))) {
        mime_error("bad relocations in kernel image");
        goto out;
    }

    /* page tables follow the kernel: 256 kernel root entries, a 2 MiB-page RAM physmap, ROM and kernel pages. */
    uint64_t tables = MIME_ALIGN_UP(kernel_phys + span, 1ull << 21);
    uint64_t table_pages = 1 + 256 + (vm->ram_size >> 30) + 2 + (boot->rom_size >> 21) + 2 + (span >> 21) + 10;
    if (!mime_vm_phys(vm, tables, table_pages * MIME_PAGE_SIZE))
        goto out;
    TableAlloc ta = {vm, tables, tables + table_pages * MIME_PAGE_SIZE};
    uint64_t root = alloc_table(&ta);
    uint64_t *root_table = table_ptr(&ta, root);
    for (int i = 256; i < 512; i++)
        root_table[i] = alloc_table(&ta) | PTE_P | PTE_RW | PTE_A;
    map_physmap(&ta, root, boot->ram_base, boot->ram_size);
    map_rom(&ta, root, boot->rom_phys, MIME_ALIGN_UP(boot->rom_size, MIME_PAGE_SIZE));
    map_windows(&ta, root);
    /* the local apic registers, for a guest the host leaves in xapic mode. */
    map_page(&ta, root, MIME_KVA_PHYSMAP + MIME_APIC_BASE, MIME_APIC_BASE, PTE_RW | PTE_G | PTE_NX | PTE_D);

    for (uint64_t off = 0; off < MIME_ALIGN_UP((uint64_t)headers_size, MIME_PAGE_SIZE); off += MIME_PAGE_SIZE)
        map_page(&ta, root, kernel_virt + off, kernel_phys + off, PTE_G | PTE_NX);
    for (uint16_t i = 0; i < nsections; i++) {
        const uint8_t *s = sections + i * 40;
        uint32_t vsize = rd32(s + 8);
        uint32_t rva = rd32(s + 12);
        uint32_t chars = rd32(s + 36);
        if (is_kernel_padding(s))
            continue;
        if (!vsize)
            vsize = rd32(s + 16);
        if (!vsize)
            continue;
        uint64_t attrs = PTE_G | PTE_D;
        if (!(chars & IMAGE_SCN_MEM_EXECUTE))
            attrs |= PTE_NX;
        if (chars & IMAGE_SCN_MEM_WRITE)
            attrs |= PTE_RW;
        uint64_t end = MIME_ALIGN_UP((uint64_t)rva + vsize, MIME_PAGE_SIZE);
        for (uint64_t off = MIME_ALIGN_DOWN((uint64_t)rva, MIME_PAGE_SIZE); off < end; off += MIME_PAGE_SIZE)
            map_page(&ta, root, kernel_virt + off, kernel_phys + off, attrs);
    }

    boot->kernel_phys = kernel_phys;
    boot->kernel_virt = kernel_virt;
    boot->kernel_size = span;
    boot->ttbr1_phys = root;
    boot->first_free_phys = MIME_ALIGN_UP(ta.next, 1ull << 21);
    boot->reserved_count = 0;
    vm->kernel_entry = kernel_virt + entry_rva;
    mime_info("kernel loaded at %#llx (%u KiB), entry %#llx, %llu KiB of page tables", (unsigned long long)kernel_virt,
              image_size / 1024, (unsigned long long)vm->kernel_entry, (unsigned long long)(ta.next - tables) >> 10);
    ok = true;
out:
    if (!ok)
        mime_error("invalid kernel image %s", path);
    return ok;
}
