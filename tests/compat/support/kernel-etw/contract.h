#ifndef MIME_TEST_KERNEL_ETW_H
#define MIME_TEST_KERNEL_ETW_H

#define ETW_TEST_IOCTL 0x0022e400u /* buffered, read/write access */
#define ETW_TEST_MARKER 0xe721c051u

enum { TEST_WRITE, TEST_QUERY, TEST_REMOVE };
enum { SEEN_ENABLE = 1, SEEN_DISABLE = 2, SEEN_CAPTURE = 4, SEEN_SELF_REMOVED = 8 };

typedef struct {
    ULONG Callbacks;
    ULONG Accepted;
    ULONG Rejected;
    ULONG BoundsChecked;
    ULONG StaleRejected;
} ETW_TEST_RESULT;

static const GUID test_provider = {0x1dcb219c,0xab53,0x4c75,{0x98,0x67,0x55,0x80,0xec,0x77,0xb4,0x59}};
static const GUID test_activity = {0x1dcb219d,0xab53,0x4c75,{0x98,0x67,0x55,0x80,0xec,0x77,0xb4,0x59}};
static const GUID test_related = {0x1dcb219e,0xab53,0x4c75,{0x98,0x67,0x55,0x80,0xec,0x77,0xb4,0x59}};

#endif
