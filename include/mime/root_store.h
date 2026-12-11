#ifndef MIME_ROOT_STORE_H
#define MIME_ROOT_STORE_H

#include <stdint.h>

/* CryptSvc calls this operation while impersonating the caller on a watched
 * physical user ROOT key. The inline layout is shared by WOW64 and native callers. */
#define MIME_PHYSICAL_ROOT_PROVIDER "MimePhysicalRootSnapshot"
#define MIME_KEY_CREATE_PROTECTED_ROOTS 0x4d520001u
#define MIME_ROOT_CATALOG_MAX (24u + 4096u * 20u)

typedef struct MimeRootStoreCreate {
    uint32_t security_bytes;
    uint32_t catalog_bytes;
    uint8_t data[];
} MimeRootStoreCreate;

#endif
