/* Win32k-only requests. The owner token and packet address come from kernel memory. */
#ifndef MIME_KMT_WIRE_H
#define MIME_KMT_WIRE_H

#include <stdint.h>

#define MIME_KMT_MAX_BATCH 32
#define MIME_KMT_MAX_BUFFER (64u << 20)

enum {
    MIME_KMT_CLOSE_OWNER,
    MIME_KMT_CREATE_DEVICE,
    MIME_KMT_DESTROY_DEVICE,
    MIME_KMT_CREATE_CONTEXT,
    MIME_KMT_DESTROY_CONTEXT,
    MIME_KMT_ALLOCATE,
    MIME_KMT_FREE,
    MIME_KMT_RESIDENCY,
    MIME_KMT_CREATE_FENCE,
    MIME_KMT_DESTROY_FENCE,
    MIME_KMT_QUEUE_WAIT,
    MIME_KMT_QUEUE_SIGNAL,
    MIME_KMT_ROLLBACK_BUFFER,
    MIME_KMT_EXECUTION,
};

enum {
    MIME_KMT_OK,
    MIME_KMT_BAD_HANDLE,
    MIME_KMT_BAD_ARGUMENT,
    MIME_KMT_UNSUPPORTED,
    MIME_KMT_NO_MEMORY,
    MIME_KMT_LOST,
    MIME_KMT_BUSY,
    MIME_KMT_FAILED,
};

typedef struct MimeKmtRequest {
    uint32_t handle; /* device, context or fence, according to the operation */
    uint32_t count;
    uint32_t handles[MIME_KMT_MAX_BATCH];
    uint64_t values[MIME_KMT_MAX_BATCH]; /* size, timeline value, or query result */
} MimeKmtRequest;

#endif
