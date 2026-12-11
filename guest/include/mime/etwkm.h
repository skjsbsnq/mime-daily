#ifndef MIME_ETWKM_H
#define MIME_ETWKM_H

#include <mime/etwlayout.h>

/* Private NtTraceControl protocol. No pointers or native-size fields in its ABI. */
#define ETWKM_CONTROL 0x4d452101u
#define ETWKM_DISABLE 0
#define ETWKM_ENABLE 1
#define ETWKM_CAPTURE 2
#define ETWKM_STOP 3

#define ETWKM_SLOTS 16
#define ETWKM_MAX_RECORD (4096 - sizeof(ULONGLONG))
#define ETWKM_MAX_FIELDS 128
#define ETWKM_RECORD_RELATED 0x140u /* kernel EVENT_HEADER flags plus a related-activity marker */

typedef struct ETWKM_REQUEST {
    ULONGLONG Channel;
    ULONG Control;
    GUID Source;
    ETWS_PROVIDER Provider;
} ETWKM_REQUEST;

typedef struct ETWKM_CONNECTION {
    ULONGLONG Channel;
    ULONGLONG View;
} ETWKM_CONNECTION;

typedef struct ETWKM_SLOT {
    ULONGLONG Sequence;
    ETWS_RECORD Record;
    BYTE Payload[ETWKM_MAX_RECORD - sizeof(ETWS_RECORD)];
} ETWKM_SLOT;

/* The kernel publishes these pages to the authorized controller only. The
 * publisher never reads them, including sequence numbers and write position. */
typedef struct ETWKM_VIEW {
    ULONGLONG Published;
    ETWKM_SLOT Slots[ETWKM_SLOTS];
} ETWKM_VIEW;

static inline BOOLEAN etwkm_reserved_provider(const GUID *provider)
{
    static const GUID audit = {0x54849625, 0x5478, 0x4994, {0xa5,0xba,0x3e,0x3b,0x03,0x28,0xc3,0x0d}};
    return !__builtin_memcmp(provider, &audit, sizeof(audit));
}

MIME_STATIC_ASSERT(sizeof(ETWS_RECORD) == 96, "Mime ETW record ABI");
MIME_STATIC_ASSERT(sizeof(ETWKM_SLOT) == 4096, "kernel ETW slot ABI");
MIME_STATIC_ASSERT(sizeof(ETWKM_REQUEST) == 496, "kernel ETW control ABI");
MIME_STATIC_ASSERT(offsetof(ETWKM_REQUEST, Provider) == 32, "kernel ETW provider offset");
MIME_STATIC_ASSERT(sizeof(ETWKM_CONNECTION) == 16, "kernel ETW connection ABI");

#endif
