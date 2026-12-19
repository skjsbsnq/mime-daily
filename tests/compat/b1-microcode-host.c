/* Host check: microcode revision is placed in MSR 0x8B's vendor dword. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../host/microcode.c"

int main(void)
{
    assert(microcode_vendor_in_high_dword("GenuineIntel"));
    assert(microcode_vendor_in_high_dword("CentaurHauls"));
    assert(microcode_vendor_in_high_dword("  Shanghai  "));
    assert(!microcode_vendor_in_high_dword("AuthenticAMD"));
    assert(!microcode_vendor_in_high_dword("HygonGenuine"));
    assert(!microcode_vendor_in_high_dword(""));

    uint64_t version = microcode_file("version");
    uint64_t expected = host_microcode_in_high_dword() ? (version << 32) : (version & 0xFFFFFFFFull);
    uint64_t actual = mime_host_microcode();
    assert(actual == expected);
    if (version)
        assert(actual != 0 && (actual >> 32) != 0 || (actual & 0xFFFFFFFFull) != 0);
    assert(mime_host_platform() == (uint32_t)microcode_file("processor_flags"));
    puts("b1-microcode-host: PASS (vendor dword placement and sysfs values)");
    return 0;
}
