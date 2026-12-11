#ifndef MIME_DHCP6_H
#define MIME_DHCP6_H

#include <stdint.h>

#define MIME_DHCP6_VERSION 2u
#define MIME_DHCP6_DUID_MAX 130u
#define MIME_DHCP6_MAX_INTERFACES 11u

enum MimeDhcp6Result {
    MIME_DHCP6_LEASE,
    MIME_DHCP6_NO_LEASE,
    MIME_DHCP6_UNAVAILABLE,
    MIME_DHCP6_INVALID,
    MIME_DHCP6_TIMEOUT,
    MIME_DHCP6_RETRY,
    MIME_DHCP6_LIMIT,
};

typedef struct MimeDhcp6Lease {
    uint32_t index, result, iaid, acquired, preferred, valid, renew, rebind;
    uint8_t mac[6], client_size, server_size;
    uint8_t client[MIME_DHCP6_DUID_MAX], server[MIME_DHCP6_DUID_MAX];
    uint8_t address[16], server_address[16];
} MimeDhcp6Lease;

/* One publication and observation time for all entries. Times are UTC
 * seconds since 1970. A zero server address means the source omitted it. */
typedef struct MimeDhcp6Snapshot {
    uint32_t version, count, missing_result, reserved;
    uint64_t generation, observed;
    MimeDhcp6Lease leases[MIME_DHCP6_MAX_INTERFACES];
} MimeDhcp6Snapshot;

_Static_assert(sizeof(MimeDhcp6Lease) == 332, "DHCPv6 lease ABI");
_Static_assert(sizeof(MimeDhcp6Snapshot) == 3688, "DHCPv6 snapshot ABI");
#endif
