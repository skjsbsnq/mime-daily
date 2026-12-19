#ifndef MIME_HOST_MICROCODE_H
#define MIME_HOST_MICROCODE_H

#include <stdint.h>

/* the host processor's microcode revision in MSR 0x8B's vendor half, and its platform bits; 0 when unknown. */
uint64_t mime_host_microcode(void);
uint32_t mime_host_platform(void);

#endif
