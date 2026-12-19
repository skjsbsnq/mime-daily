/* Host check: host PCI sysfs capability synthesis for 64-byte and 256-byte configs. */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../host/linux/pci.c"

void mime_log(MimeLogLevel level, const char *fmt, ...)
{
    (void)level;
    (void)fmt;
}

static void w16(uint8_t *p, uint16_t v)
{
    memcpy(p, &v, sizeof(v));
}

static uint16_t r16(const uint8_t *p)
{
    uint16_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static uint32_t r32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static MimePciHostFunction base_fn(uint16_t domain, uint8_t bus, uint8_t devfn, uint8_t cls, uint8_t header)
{
    MimePciHostFunction f = {};
    f.domain = domain;
    f.bus = bus;
    f.devfn = devfn;
    f.parent = MIME_PCI_ROOT;
    f.length = 64;
    f.config[0] = 0x86;
    f.config[1] = 0x80;
    f.config[2] = 0x34;
    f.config[3] = 0x12;
    f.config[0x0B] = cls;
    f.config[0x0E] = header;
    return f;
}

int main(void)
{
    unsigned domain, bus, devfn;
    assert(parse_address("0001:02:03.4", &domain, &bus, &devfn) && domain == 1 && bus == 2 && devfn == (3 << 3 | 4));
    assert(!parse_address("0001:100:00.0", &domain, &bus, &devfn));
    assert(!parse_address("10000:00:00.0", &domain, &bus, &devfn));
    assert(parse_link_speed("16.0 GT/s PCIe") == 4);
    assert(parse_link_speed("2.5 GT/s PCIe") == 1);
    assert(parse_link_speed(nullptr) == 0);

    MimePciHostFunction f = base_fn(1, 2, 0x18, 0x03, 0);
    f.parent = 0; /* an endpoint under a root port */
    f.config[0x06] = 0x10;
    f.sizes[0] = 0x4000;
    synthesize_host_caps("b2-nonexistent", &f);
    assert(f.length == MIME_PCI_CONFIG);
    assert(f.config[0x34] == 0x40);
    assert(f.config[0x40] == 0x01 && f.config[0x41] == 0x50);
    assert(f.config[0x50] == 0x05 && f.config[0x51] == 0x70);
    assert(f.config[0x70] == 0x10 && f.config[0x71] == 0xB0);
    assert(r32(f.config + 0x7C) == 0x103u);
    assert(f.config[0xB0] == 0x11 && r16(f.config + 0xB2) == 7);
    assert(r32(f.config + 0xB4) == 0x2000u);
    assert(r32(f.config + 0xB8) == 0x3000u);
    assert(r32(f.config + 0x100) == (0x0001u | ((uint32_t)2 << 16) | ((uint32_t)0x150u << 20)));
    assert(r32(f.config + 0x150) == (0x0003u | ((uint32_t)1 << 16)));
    uint64_t dsn = ((uint64_t)r32(f.config + 0x158) << 32) | r32(f.config + 0x154);
    assert(dsn == pci_dsn(f.domain, f.bus, f.devfn, f.config));
    assert(dsn != 0);
    assert(f.config[0x160] == 0);

    /* AHCI: 16 MSI-X entries and SATA link defaults. */
    MimePciHostFunction sata = base_fn(0, 0, 0x08, 0x01, 0);
    sata.parent = 0;
    sata.config[0x0A] = 0x08;
    sata.config[0x06] = 0x10;
    sata.sizes[0] = 0x2000;
    synthesize_host_caps("b2-nonexistent", &sata);
    assert(sata.length == MIME_PCI_CONFIG);
    assert(sata.config[0xB0] == 0x11 && r16(sata.config + 0xB2) == 15);
    assert(r32(sata.config + 0xB4) == 0x1000u);
    assert(r32(sata.config + 0xB8) == 0x1800u);
    assert(r32(sata.config + 0x7C) == 0x43u);

    /* 256-byte bridge config: extended caps only, with ACS after DSN. */
    MimePciHostFunction bridge = base_fn(0, 0, 0x08, 0x06, 1);
    bridge.length = 256;
    bridge.config[0x06] = 0x10;
    bridge.config[0x34] = 0x70;
    bridge.config[0x70] = 0x10;
    bridge.config[0x71] = 0x00;
    w16(bridge.config + 0x72, 0x0002);
    synthesize_host_caps("b2-nonexistent", &bridge);
    assert(bridge.length == MIME_PCI_CONFIG);
    assert(bridge.config[0x40] == 0);
    assert(bridge.config[0x100] == 0x01);
    assert(bridge.config[0x150] == 0x03);
    assert(bridge.config[0x160] == 0x0D);
    assert(r16(bridge.config + 0x164) == 0x001Fu);
    uint64_t bdsn = ((uint64_t)r32(bridge.config + 0x158) << 32) | r32(bridge.config + 0x154);
    assert(bdsn == pci_dsn(bridge.domain, bridge.bus, bridge.devfn, bridge.config));

    /* already full or missing the capability bit stays untouched. */
    MimePciHostFunction full = base_fn(0, 0, 0, 0x03, 0);
    full.length = MIME_PCI_CONFIG;
    full.config[0x100] = 0x5A;
    synthesize_host_caps("b2-nonexistent", &full);
    assert(full.length == MIME_PCI_CONFIG && full.config[0x100] == 0x5A);
    MimePciHostFunction plain = base_fn(0, 0, 0, 0x03, 0);
    plain.config[0x06] = 0;
    plain.config[0x34] = 0xAA;
    synthesize_host_caps("b2-nonexistent", &plain);
    assert(plain.length == 64 && plain.config[0x34] == 0xAA);

    puts("b2-linux-pci-host: PASS (host cap synthesis 64/256, MSI-X, DSN/ACS)");
    return 0;
}
