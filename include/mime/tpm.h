#ifndef MIME_TPM_H
#define MIME_TPM_H

#include <stdint.h>

/* METHOD_BUFFERED, FILE_READ_ACCESS. Property zero queries the configured backend.
 * Property replies carry the value in bits 0..31, moreData in bit 32 and
 * the low byte of the returned fixed property in bits 40..47.
 * TPM2_GetCapability enumerates from the requested ID and can return a later
 * fixed property. Callers that need an exact ID must compare the returned ID. */
#define MIME_TPM_MORE       (1ull << 32)
#define MIME_TPM_EMPTY      (1ull << 62)
#define MIME_TPM_REJECTED   (1ull << 63)
#define MIME_TPM_PROPERTY_ID(value) (0x100u | (unsigned)(((value) >> 40) & 0xff))
#define IOCTL_MIME_TPM_PROPERTY 0x00226400u
#define IOCTL_MIME_TPM_RANDOM   0x00226404u
#define IOCTL_MIME_TPM_CANCEL   0x00226408u

#define MIME_TPM_CANCEL_PROPERTY UINT64_MAX

typedef struct MimeTpmQuery {
    uint64_t request;
    uint32_t property, reserved;
} MimeTpmQuery;

#endif
