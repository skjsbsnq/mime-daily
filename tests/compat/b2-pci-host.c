/* Host check: multi-domain snapshots, legacy snapshot conversion, PCIe cap synthesis, masks and multi-segment ECAM. */
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../host/vmm/pci.c"

void mime_log(MimeLogLevel level, const char *fmt, ...)
{
    (void)level;
    (void)fmt;
}

void mime_path_join(char *out, size_t out_size, const char *a, const char *b)
{
    snprintf(out, out_size, "%s/%s", a, b);
}

bool mime_firmware_snapshot_valid(const MimePaths *paths)
{
    (void)paths;
    return true;
}

bool mime_firmware_require_strict(void)
{
    return false;
}

bool mime_pci_capture(MimePciCapture **out, size_t *size)
{
    (void)out;
    (void)size;
    return false;
}

static void w16(uint8_t *p, uint16_t v)
{
    memcpy(p, &v, sizeof(v));
}

static void w32(uint8_t *p, uint32_t v)
{
    memcpy(p, &v, sizeof(v));
}

static uint32_t r32(const uint8_t *p)
{
    uint32_t v = 0;
    memcpy(&v, p, sizeof(v));
    return v;
}

static void write_snapshot(const char *path, const MimePciCapture *capture, size_t size)
{
    FILE *f = fopen(path, "wb");
    assert(f);
    assert(fwrite(capture, 1, size, f) == size);
    fclose(f);
}

static void cfg_write32(MimePciBus *b, uint16_t domain, uint32_t bus, uint32_t devfn, uint32_t offset, uint32_t value)
{
    uint8_t bytes[4];
    w32(bytes, value);
    for (uint32_t i = 0; i < 4; i++)
        access_byte(b, domain, bus, devfn, offset + i, &bytes[i], true);
}

static uint32_t cfg_read32(MimePciBus *b, uint16_t domain, uint32_t bus, uint32_t devfn, uint32_t offset)
{
    uint8_t bytes[4] = {0};
    for (uint32_t i = 0; i < 4; i++)
        access_byte(b, domain, bus, devfn, offset + i, &bytes[i], false);
    return r32(bytes);
}

static MimePciCapture *new_capture(uint32_t count)
{
    MimePciCapture *c = calloc(1, sizeof(*c) + count * sizeof(MimePciHostFunction));
    assert(c);
    c->magic = MIME_PCI_MAGIC;
    c->count = count;
    return c;
}

static MimePciHostFunction *add_fn(MimePciCapture *c, uint32_t index, uint16_t domain, uint8_t bus, uint8_t devfn,
                                   uint16_t vendor, uint16_t device, uint8_t cls, uint8_t header)
{
    MimePciHostFunction *f = &c->functions[index];
    f->domain = domain;
    f->bus = bus;
    f->devfn = devfn;
    f->parent = MIME_PCI_ROOT;
    f->length = MIME_PCI_CONFIG;
    f->config[0] = (uint8_t)vendor;
    f->config[1] = (uint8_t)(vendor >> 8);
    f->config[2] = (uint8_t)device;
    f->config[3] = (uint8_t)(device >> 8);
    f->config[0x0B] = cls;
    f->config[0x0E] = header;
    return f;
}

static void firmware_ecam(MimeVm *vm, MimeBootInfo *boot, uint8_t *ram, uint64_t base0, uint64_t base1)
{
    vm->ram = ram;
    vm->ram_size = 0x200000;
    vm->boot = boot;
    memset(ram, 0, vm->ram_size);
    memset(boot, 0, sizeof(*boot));
    boot->ram_base = MIME_RAM_BASE;
    boot->ram_size = vm->ram_size;
    boot->rom_phys = MIME_ROM_BASE;
    boot->rom_size = 0x1000000;
    size_t fw_off = 0x110000;
    boot->firmware_phys = MIME_RAM_BASE + fw_off;
    boot->firmware_size = 0x1000;
    MimeFirmware *fw = (MimeFirmware *)(ram + fw_off);
    fw->magic = MIME_FIRMWARE_MAGIC;
    fw->count = 1;
    uint32_t tables_off = (uint32_t)(sizeof(MimeFirmware) + sizeof(MimeFirmwareTable));
    fw->tables[0].signature = MIME_MCFG_SIGNATURE;
    fw->tables[0].offset = tables_off;
    fw->tables[0].length = 44 + 16 * 2;
    uint8_t *t = (uint8_t *)fw + tables_off;
    memset(t, 0, fw->tables[0].length);
    t[0] = 'M';
    t[1] = 'C';
    t[2] = 'F';
    t[3] = 'G';
    w32(t + 4, fw->tables[0].length);
    memcpy(t + 44, &base0, sizeof(base0));
    w16(t + 44 + 8, 0);
    t[44 + 10] = 0;
    t[44 + 11] = 255;
    memcpy(t + 60, &base1, sizeof(base1));
    w16(t + 60 + 8, 1);
    t[60 + 10] = 0;
    t[60 + 11] = 255;
    uint8_t sum = 0;
    for (uint32_t i = 0; i < fw->tables[0].length; i++)
        sum += t[i];
    t[9] = (uint8_t)-sum;
    assert(t[9] == 0xe8);
}

static void test_modern_multisegment(const char *state)
{
    char path[MIME_PATH_MAX];
    snprintf(path, sizeof(path), "%s/pci.bin", state);
    MimePciCapture *cap = new_capture(2);
    add_fn(cap, 0, 0, 0, 0, 0x8086, 0x1234, 0x06, 0);
    add_fn(cap, 1, 1, 0, 0, 0x1022, 0x5678, 0x06, 0);
    write_snapshot(path, cap, sizeof(*cap) + 2 * sizeof(MimePciHostFunction));
    free(cap);

    MimePaths paths = {};
    snprintf(paths.state, sizeof(paths.state), "%s", state);
    MimeVm vm = {};
    MimeBootInfo boot = {};
    uint8_t *ram = calloc(1, 0x200000);
    assert(ram);
    vm.paths = &paths;
    firmware_ecam(&vm, &boot, ram, 0xE0000000ull, 0xD0000000ull);
    assert(mime_pci_init(&vm));
    assert(vm.pci);
    MimePciBus *b = vm.pci;
    assert(b->count == 2);
    assert(b->ecam_count == 2);
    assert(b->ecams[0].segment == 0 && b->ecams[0].base == 0xE0000000ull);
    assert(b->ecams[1].segment == 1 && b->ecams[1].base == 0xD0000000ull);

    uint8_t data[4] = {0};
    assert(mime_pci_mmio(&vm, 0xE0000000ull, 4, false, data));
    assert(r32(data) == 0x12348086u);
    assert(mime_pci_mmio(&vm, 0xD0000000ull, 4, false, data));
    assert(r32(data) == 0x56781022u);
    /* a write in segment 1 only changes its own function. */
    uint8_t command[4] = {0x07, 0, 0, 0};
    assert(mime_pci_mmio(&vm, 0xD0000004ull, 4, true, command));
    assert(mime_pci_mmio(&vm, 0xD0000004ull, 4, false, data));
    assert((r32(data) & 0xFFFFu) == 0x0007u);
    assert(mime_pci_mmio(&vm, 0xE0000004ull, 4, false, data));
    assert((r32(data) & 0xFFFFu) == 0);
    /* outside the MCFG windows no ECAM decodes. */
    assert(!mime_pci_mmio(&vm, 0xC0000000ull, 4, false, data));

    /* CF8 reaches domain 0 only. */
    uint32_t address = PCI_ENABLE | (0u << 16) | (0u << 8) | 0;
    assert(mime_pci_io(&vm, PCI_ADDRESS, 4, true, (uint8_t *)&address));
    assert(mime_pci_io(&vm, PCI_DATA, 4, false, data));
    assert(r32(data) == 0x12348086u);
    mime_pci_destroy(&vm);
    puts("PASS modern multi-domain snapshot and multi-segment ECAM");

    MimeFirmware *fw = (MimeFirmware *)(ram + (boot.firmware_phys - boot.ram_base));
    ((uint8_t *)fw)[fw->tables[0].offset + 9] ^= 1;
    assert(mime_pci_init(&vm));
    assert(vm.pci && vm.pci->count == 2 && vm.pci->ecam_count == 0);
    assert(boot.pci_bus_count == 2);
    assert(!mime_pci_mmio(&vm, 0xE0000000ull, 4, false, data));
    assert(mime_pci_io(&vm, PCI_ADDRESS, 4, true, (uint8_t *)&address));
    assert(mime_pci_io(&vm, PCI_DATA, 4, false, data));
    assert(r32(data) == 0x12348086u);
    mime_pci_destroy(&vm);
    free(ram);
    puts("PASS corrupt MCFG rejected, CF8 still active");
}

static void test_legacy_snapshot(const char *state)
{
    char path[MIME_PATH_MAX];
    snprintf(path, sizeof(path), "%s/pci.bin", state);
    size_t total = sizeof(MimePciCapture) + sizeof(MimePciHostFunctionV1);
    MimePciCapture *cap = calloc(1, total);
    assert(cap);
    cap->magic = MIME_PCI_MAGIC;
    cap->count = 1;
    MimePciHostFunctionV1 *old = (MimePciHostFunctionV1 *)cap->functions;
    old->bus = 3;
    old->devfn = 0x10;
    old->parent = MIME_PCI_ROOT;
    old->length = 64;
    old->sizes[0] = 0x10000;
    old->config[0] = 0xDE;
    old->config[1] = 0x10;
    old->config[2] = 0xEF;
    old->config[3] = 0xBE;
    old->config[0x0B] = 0x02;
    write_snapshot(path, cap, total);
    free(cap);

    MimePaths paths = {};
    snprintf(paths.state, sizeof(paths.state), "%s", state);
    MimeVm vm = {};
    MimeBootInfo boot = {};
    vm.paths = &paths;
    vm.boot = &boot;
    assert(mime_pci_init(&vm));
    assert(vm.pci && vm.pci->count == 1);
    PciFunction *f = &vm.pci->functions[0];
    assert(f->domain == 0 && f->bus == 3 && f->devfn == 0x10);
    assert(r32(f->config) == 0xBEEF10DEu);
    assert(f->config[0x0B] == 0x02);
    assert(f->sizes[0] == 0x10000);
    /* length 64 without the cap bit clears the cap pointer. */
    assert(f->config[0x34] == 0);
    mime_pci_destroy(&vm);
    puts("PASS legacy snapshot conversion");
}

static void test_standard_caps(const char *state)
{
    char path[MIME_PATH_MAX];
    snprintf(path, sizeof(path), "%s/pci.bin", state);

    /* length 64: a root port and its endpoint synthesize standard caps, MSI-X and extended caps. */
    MimePciCapture *cap = new_capture(2);
    MimePciHostFunction *bridge = add_fn(cap, 0, 0, 0, 0x08, 0x8086, 0x1111, 0x06, 1);
    bridge->length = 64;
    bridge->config[0x06] = 0x10;
    bridge->config[0x18] = 0;
    bridge->config[0x19] = 1;
    bridge->config[0x1A] = 1;
    MimePciHostFunction *f = add_fn(cap, 1, 0, 1, 0x00, 0x1002, 0x1234, 0x03, 0);
    f->parent = 0x0008;
    f->length = 64;
    f->config[0x06] = 0x10;
    f->sizes[0] = 0x4000;
    write_snapshot(path, cap, sizeof(*cap) + 2 * sizeof(MimePciHostFunction));
    free(cap);

    MimePaths paths = {};
    snprintf(paths.state, sizeof(paths.state), "%s", state);
    MimeVm vm = {};
    MimeBootInfo boot = {};
    vm.paths = &paths;
    vm.boot = &boot;
    assert(mime_pci_init(&vm));
    assert(vm.pci && vm.pci->count == 2);
    PciFunction *fn = &vm.pci->functions[1];
    assert(fn->parent == 0);
    assert(fn->config[0x34] == 0x40);
    assert(fn->config[0x40] == 0x01 && fn->config[0x41] == 0x50);
    assert(fn->config[0x50] == 0x05 && fn->config[0x51] == 0x70);
    assert(fn->config[0x70] == 0x10 && fn->config[0x71] == 0xB0);
    assert(r32(fn->config + 0x7C) == 0x103u);
    assert(fn->config[0xB0] == 0x11);
    assert(r32(fn->config + 0xB4) == 0x2000u);
    assert(r32(fn->config + 0xB8) == 0x3000u);
    assert(r32(fn->config + 0x100) == (0x0001u | ((uint32_t)2 << 16) | ((uint32_t)0x150u << 20)));
    assert(r32(fn->config + 0x150) == (0x0003u | ((uint32_t)1 << 16)));
    uint64_t dsn = ((uint64_t)r32(fn->config + 0x158) << 32) | r32(fn->config + 0x154);
    assert(dsn != 0);
    /* writable PCIe link control, MSI-X control and AER masks. */
    cfg_write32(vm.pci, 0, 1, 0x00, 0x80, 0xFFFFFFFFu);
    assert(cfg_read32(vm.pci, 0, 1, 0x00, 0x80) == 0x01030FDBu);
    uint8_t b2[2] = {0xFF, 0xFF};
    for (uint32_t i = 0; i < 2; i++)
        access_byte(vm.pci, 0, 1, 0x00, 0xB2 + i, &b2[i], true);
    uint8_t r2[2] = {0};
    for (uint32_t i = 0; i < 2; i++)
        access_byte(vm.pci, 0, 1, 0x00, 0xB2 + i, &r2[i], false);
    assert(r2[0] == 0x07 && r2[1] == 0xC0);
    cfg_write32(vm.pci, 0, 1, 0x00, 0x108, 0xFFFFFFFFu);
    assert(cfg_read32(vm.pci, 0, 1, 0x00, 0x108) == 0xFFFFFFFFu);
    for (uint32_t i = 0; i < 4; i++)
        fn->config[0x104 + i] = 0xFF;
    cfg_write32(vm.pci, 0, 1, 0x00, 0x104, 0xFFFFFFFFu);
    assert(cfg_read32(vm.pci, 0, 1, 0x00, 0x104) == 0);
    mime_pci_destroy(&vm);

    /* length 256 with a PCIe cap adds only the extended caps. */
    cap = new_capture(1);
    f = add_fn(cap, 0, 0x0010, 4, 0x20, 0x8086, 0xABCD, 0x02, 0);
    f->length = 256;
    f->config[0x06] = 0x10;
    f->config[0x34] = 0x70;
    f->config[0x70] = 0x10;
    f->config[0x71] = 0x00;
    w16(f->config + 0x72, 0x0002);
    write_snapshot(path, cap, sizeof(*cap) + sizeof(MimePciHostFunction));
    free(cap);
    assert(mime_pci_init(&vm));
    assert(vm.pci && vm.pci->count == 1);
    fn = &vm.pci->functions[0];
    assert(fn->config[0x100] == 0x01);
    assert(fn->config[0x150] == 0x03);
    assert(fn->config[0x40] == 0); /* no standard cap synthesis at 256 bytes */
    mime_pci_destroy(&vm);
    puts("PASS standard/extended cap synthesis and capability masks");
}

static void test_no_cap_clears_pointer(const char *state)
{
    char path[MIME_PATH_MAX];
    snprintf(path, sizeof(path), "%s/pci.bin", state);
    MimePciCapture *cap = new_capture(1);
    MimePciHostFunction *f = add_fn(cap, 0, 0, 2, 0, 0x1AF4, 0x1000, 0x01, 0);
    f->length = 64;
    f->config[0x06] = 0;
    f->config[0x34] = 0x40;
    write_snapshot(path, cap, sizeof(*cap) + sizeof(MimePciHostFunction));
    free(cap);
    MimePaths paths = {};
    snprintf(paths.state, sizeof(paths.state), "%s", state);
    MimeVm vm = {};
    MimeBootInfo boot = {};
    vm.paths = &paths;
    vm.boot = &boot;
    assert(mime_pci_init(&vm));
    assert(vm.pci && vm.pci->functions[0].config[0x34] == 0);
    mime_pci_destroy(&vm);
    puts("PASS missing capability bit clears cap pointer");
}

int main(void)
{
    char tmpl[PATH_MAX];
    const char *tmp = getenv("TMPDIR");
    int n = snprintf(tmpl, sizeof(tmpl), "%s/mime-b2-pci-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    assert(n > 0 && (size_t)n < sizeof(tmpl));
    assert(mkdtemp(tmpl));
    test_modern_multisegment(tmpl);
    test_legacy_snapshot(tmpl);
    test_standard_caps(tmpl);
    test_no_cap_clears_pointer(tmpl);
    char snapshot[PATH_MAX + 8];
    snprintf(snapshot, sizeof(snapshot), "%s/pci.bin", tmpl);
    if (unlink(snapshot) || rmdir(tmpl))
        fprintf(stderr, "cleanup failed\n");
    puts("b2-pci-host: PASS");
    return 0;
}
