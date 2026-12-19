/* Host check: CF8 I/O reads and writes extended configuration offsets (bits 11:8). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../host/vmm/pci.c"

void mime_log(MimeLogLevel level, const char *fmt, ...) { (void)level; (void)fmt; }
void mime_path_join(char *out, size_t out_size, const char *a, const char *b)
{ (void)out; (void)out_size; (void)a; (void)b; }
bool mime_firmware_snapshot_valid(const MimePaths *paths) { (void)paths; return false; }
bool mime_firmware_require_strict(void) { return false; }
bool mime_pci_capture(MimePciCapture **out, size_t *size) { (void)out; (void)size; return false; }

int main(void)
{
    MimePciBus *b = calloc(1, sizeof(*b) + sizeof(PciFunction));
    assert(b);
    pthread_mutex_init(&b->lock, nullptr);
    b->address_bits = 0xFFFFFFFFu;
    b->count = 1;
    PciFunction *f = &b->functions[0];
    f->bus = 2;
    f->devfn = 0x38;
    f->parent = -1;
    for (uint32_t i = 0; i < MIME_PCI_CONFIG; i++)
        f->config[i] = (uint8_t)(i ^ 0x5A);
    MimeVm vm = {};
    vm.pci = b;

    /* Extended register 0x123: CF8 carries bits 27:24 in bits 11:8. */
    uint32_t address = PCI_ENABLE | (1u << 24) | (2u << 16) | (0x38u << 8) | 0x20u;
    uint8_t data[4] = {0};
    assert(mime_pci_io(&vm, PCI_ADDRESS, 4, true, (uint8_t *)&address));
    /* read 4 bytes from 0xcfc: offset = 0x120 | (0x20 & 0xfc) = 0x120 */
    assert(mime_pci_io(&vm, PCI_DATA, 4, false, data));
    for (uint32_t i = 0; i < 4; i++)
        assert(data[i] == (uint8_t)((0x120u + i) ^ 0x5A));

    /* Standard register offset still decodes bits 7:2. */
    address = PCI_ENABLE | (2u << 16) | (0x38u << 8) | 0x40u;
    assert(mime_pci_io(&vm, PCI_ADDRESS, 4, true, (uint8_t *)&address));
    assert(mime_pci_io(&vm, PCI_DATA, 1, false, data));
    assert(data[0] == (uint8_t)(0x40u ^ 0x5A));
    pthread_mutex_destroy(&b->lock);
    free(b);
    puts("b1-pci-host: PASS (CF8 extended configuration offset)");
    return 0;
}
