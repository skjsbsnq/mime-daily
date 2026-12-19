#include "microcode.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* what linux tells every user of the first processor's microcode: a hex number in a file, 0 when there is none. */
static uint64_t microcode_file(const char *name)
{
    char path[96], text[32] = {};
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu0/microcode/%s", name);
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;
    if (!fgets(text, sizeof(text), f))
        text[0] = 0;
    fclose(f);
    return strtoull(text, nullptr, 16);
}

/* intel and centaur keep the revision in the high dword of msr 0x8b, amd in the low one. */
static bool microcode_vendor_in_high_dword(const char *vendor)
{
    return strcmp(vendor, "GenuineIntel") == 0 || strcmp(vendor, "CentaurHauls") == 0 ||
           strcmp(vendor, "  Shanghai  ") == 0;
}

static bool host_microcode_in_high_dword(void)
{
#if defined(__x86_64__)
    uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0;
    __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0u), "c"(0u));
    char vendor[13] = {};
    memcpy(vendor + 0, &ebx, 4);
    memcpy(vendor + 4, &edx, 4);
    memcpy(vendor + 8, &ecx, 4);
    return microcode_vendor_in_high_dword(vendor);
#else
    return false;
#endif
}

uint64_t mime_host_microcode(void)
{
    uint64_t ver = microcode_file("version");
    return host_microcode_in_high_dword() ? (ver << 32) : (ver & 0xFFFFFFFFull);
}

uint32_t mime_host_platform(void)
{
    return (uint32_t)microcode_file("processor_flags");
}
