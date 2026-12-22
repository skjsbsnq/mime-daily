/*
 * routing table and route selection. routes are the ones the stack makes for the adapters' addresses and the
 * loopback, plus the host's gateway routes. a destination takes the longest matching prefix, then the lowest route
 * and interface metric.
 */
#include "private.h"

static BOOL prefix_matches(const BYTE *a, const BYTE *b, UINT8 bits)
{
    for (int i = 0; bits; i++) {
        BYTE mask = bits >= 8 ? 0xFF : (BYTE)(0xFF << (8 - bits));
        if ((a[i] ^ b[i]) & mask)
            return FALSE;
        bits = bits >= 8 ? bits - 8 : 0;
    }
    return TRUE;
}

static int common_prefix(const BYTE *a, const BYTE *b, int length)
{
    int bits = 0;
    for (int i = 0; i < length; i++) {
        BYTE x = a[i] ^ b[i];
        if (!x) {
            bits += 8;
            continue;
        }
        while (!(x & 0x80)) {
            bits++;
            x <<= 1;
        }
        break;
    }
    return bits;
}

/* a short version of windows' source selection: the destination itself, then same scope, not deprecated, temporary
   for ipv6, and the longest common prefix. */
static const IPH_ADDRESS *pick_source(const IPH_SNAPSHOT *s, const IPH_ADAPTER *a, ADDRESS_FAMILY family,
                                      const BYTE *destination)
{
    const IPH_ADDRESS *best = nullptr;
    int best_score = -1;
    int length = family == AF_INET ? 4 : 16;
    int scope = IphAddressScope(family, destination);
    for (ULONG i = 0; i < a->address_count; i++) {
        const IPH_ADDRESS *e = &s->addresses[a->first_address + i];
        if (e->family != family || e->dad == IpDadStateTentative || e->dad == IpDadStateDuplicate)
            continue;
        if (!memcmp(e->bytes, destination, length))
            return e;
        int score = common_prefix(e->bytes, destination, length);
        if ((IphAddressScope(family, e->bytes) <= 2) == (scope <= 2))
            score += 1 << 12;
        if (e->dad == IpDadStatePreferred)
            score += 1 << 11;
        if (family == AF_INET6 && (e->flags & MIME_AFD_ADDR_TEMPORARY))
            score += 1 << 10;
        if (score > best_score) {
            best = e;
            best_score = score;
        }
    }
    return best;
}

DWORD IphBestRoute(const IPH_SNAPSHOT *s, const NET_LUID *luid, ULONG index, const SOCKADDR_INET *source,
                   const SOCKADDR_INET *destination, const IPH_ROUTE **route, const IPH_ADDRESS **from)
{
    ADDRESS_FAMILY family = destination->si_family;
    const BYTE *bytes =
        family == AF_INET ? (const BYTE *)&destination->Ipv4.sin_addr : (const BYTE *)&destination->Ipv6.sin6_addr;
    const IPH_ADAPTER *only = nullptr;
    if (luid && luid->Value) {
        if (!(only = IphAdapterByLuid(s, luid)))
            return ERROR_NOT_FOUND;
    } else if (index) {
        if (!(only = IphAdapterByIndex(s, index)))
            return ERROR_FILE_NOT_FOUND;
    }
    /* a link scope destination with a zone goes out that zone's interface. */
    ULONG zone = family == AF_INET6 && IphAddressScope(family, bytes) <= 2 ? destination->Ipv6.sin6_scope_id : 0;
    const IPH_ROUTE *best = nullptr;
    ULONG best_metric = 0;
    for (ULONG i = 0; i < s->route_count; i++) {
        const IPH_ROUTE *r = &s->routes[i];
        if (r->family != family || !prefix_matches(r->destination, bytes, r->prefix))
            continue;
        const IPH_ADAPTER *a = IphAdapterByIndex(s, r->index);
        if (!a || !a->up || (only && a != only) || (zone && a->index != zone && r->prefix))
            continue;
        ULONG metric = r->metric + a->metric;
        if (!best || r->prefix > best->prefix || (r->prefix == best->prefix && metric < best_metric)) {
            best = r;
            best_metric = metric;
        }
    }
    if (!best)
        return ERROR_NETWORK_UNREACHABLE;
    const IPH_ADAPTER *a = IphAdapterByIndex(s, best->index);
    const IPH_ADDRESS *chosen = nullptr;
    if (source && source->si_family == family) {
        const BYTE *wanted =
            family == AF_INET ? (const BYTE *)&source->Ipv4.sin_addr : (const BYTE *)&source->Ipv6.sin6_addr;
        static const BYTE zero[16];
        if (memcmp(wanted, zero, family == AF_INET ? 4 : 16)) {
            for (ULONG i = 0; i < a->address_count && !chosen; i++) {
                const IPH_ADDRESS *e = &s->addresses[a->first_address + i];
                if (e->family == family && !memcmp(e->bytes, wanted, family == AF_INET ? 4 : 16))
                    chosen = e;
            }
            if (!chosen)
                return ERROR_INVALID_PARAMETER;
        }
    }
    if (!chosen)
        chosen = pick_source(s, a, family, bytes);
    if (!chosen)
        return ERROR_NETWORK_UNREACHABLE;
    *route = best;
    *from = chosen;
    return NO_ERROR;
}

void IphRouteRow(const IPH_SNAPSHOT *s, const IPH_ROUTE *r, MIB_IPFORWARD_ROW2 *row)
{
    const IPH_ADAPTER *a = IphAdapterByIndex(s, r->index);
    memset(row, 0, sizeof(*row));
    if (a)
        row->InterfaceLuid = a->luid;
    row->InterfaceIndex = r->index;
    IphSockaddr(&row->DestinationPrefix.Prefix, r->family, r->destination, 0);
    row->DestinationPrefix.PrefixLength = r->prefix;
    IphSockaddr(&row->NextHop, r->family, r->next_hop, r->next_scope);
    row->ValidLifetime = INFINITE_LIFETIME;
    row->PreferredLifetime = INFINITE_LIFETIME;
    row->Metric = r->metric;
    row->Protocol = r->protocol;
    row->Loopback = r->loopback;
    row->Immortal = r->immortal;
    row->Origin = r->origin;
}

/* ------------------------------------------------------------------ tables */

DWORD NETIOAPI_API_ GetIpForwardTable2(ADDRESS_FAMILY family, PMIB_IPFORWARD_TABLE2 *table)
{
    if (!table || !IphValidFamily(family))
        return ERROR_INVALID_PARAMETER;
    IPH_SNAPSHOT *s = IphAcquire();
    ULONG n = 0;
    for (ULONG i = 0; i < s->route_count; i++)
        n += IphFamilyWanted(family, s->routes[i].family);
    PMIB_IPFORWARD_TABLE2 t = IphAlloc(IphTableSize(n, sizeof(MIB_IPFORWARD_ROW2), FALSE));
    if (t) {
        for (ULONG i = 0; i < s->route_count; i++)
            if (IphFamilyWanted(family, s->routes[i].family))
                IphRouteRow(s, &s->routes[i], &t->Table[t->NumEntries++]);
    }
    IphRelease(s);
    *table = t;
    return t ? NO_ERROR : ERROR_NOT_ENOUGH_MEMORY;
}

/* an adapter's first preferred ipv4 address, which the legacy table shows as an on link route's next hop. */
static const IPH_ADDRESS *local_address(const IPH_SNAPSHOT *s, const IPH_ADAPTER *a)
{
    for (ULONG i = 0; a && i < a->address_count; i++) {
        const IPH_ADDRESS *e = &s->addresses[a->first_address + i];
        if (e->family == AF_INET && e->dad == IpDadStatePreferred)
            return e;
    }
    return nullptr;
}

static int compare_forward_row(const MIB_IPFORWARDROW *a, const MIB_IPFORWARDROW *b)
{
    int cmp = memcmp(&a->dwForwardDest, &b->dwForwardDest, 4);
    if (cmp)
        return cmp;
    if (a->dwForwardProto != b->dwForwardProto)
        return a->dwForwardProto < b->dwForwardProto ? -1 : 1;
    if (a->dwForwardPolicy != b->dwForwardPolicy)
        return a->dwForwardPolicy < b->dwForwardPolicy ? -1 : 1;
    cmp = memcmp(&a->dwForwardNextHop, &b->dwForwardNextHop, 4);
    if (cmp)
        return cmp;
    cmp = memcmp(&a->dwForwardMask, &b->dwForwardMask, 4);
    if (cmp)
        return cmp;
    if (a->dwForwardIfIndex != b->dwForwardIfIndex)
        return a->dwForwardIfIndex < b->dwForwardIfIndex ? -1 : 1;
    if (a->dwForwardMetric1 != b->dwForwardMetric1)
        return a->dwForwardMetric1 < b->dwForwardMetric1 ? -1 : 1;
    return 0;
}

DWORD WINAPI GetIpForwardTable(PMIB_IPFORWARDTABLE table, PULONG size, BOOL order)
{
    if (!size)
        return ERROR_INVALID_PARAMETER;
    IPH_SNAPSHOT *s = IphAcquire();
    ULONG n = 0;
    for (ULONG i = 0; i < s->route_count; i++)
        n += s->routes[i].family == AF_INET;
    DWORD error = IphCheckTable(n, sizeof(MIB_IPFORWARDROW), table, size);
    if (!error) {
        ULONG count = 0;
        static const BYTE zero[4];
        for (ULONG i = 0; i < s->route_count; i++) {
            const IPH_ROUTE *r = &s->routes[i];
            if (r->family != AF_INET)
                continue;
            const IPH_ADAPTER *a = IphAdapterByIndex(s, r->index);
            MIB_IPFORWARDROW *row = &table->table[count++];
            memset(row, 0, sizeof(*row));
            memcpy(&row->dwForwardDest, r->destination, 4);
            row->dwForwardMask = IphIpv4Mask(r->prefix);
            BOOL direct = !memcmp(r->next_hop, zero, 4);
            const IPH_ADDRESS *local = direct ? local_address(s, a) : nullptr;
            memcpy(&row->dwForwardNextHop, direct ? (local ? local->bytes : zero) : r->next_hop, 4);
            row->dwForwardIfIndex = r->index;
            row->dwForwardType = direct ? MIB_IPROUTE_TYPE_DIRECT : MIB_IPROUTE_TYPE_INDIRECT;
            row->dwForwardProto = r->protocol;
            row->dwForwardMetric1 = r->metric + (a ? a->metric : 0);
        }
        if (order) {
            for (ULONG i = 1; i < count; i++) {
                MIB_IPFORWARDROW row = table->table[i];
                ULONG j = i;
                for (; j && compare_forward_row(&table->table[j - 1], &row) > 0; j--)
                    table->table[j] = table->table[j - 1];
                table->table[j] = row;
            }
        }
        table->dwNumEntries = count;
        if (!count)
            error = ERROR_NO_DATA;
    }
    IphRelease(s);
    return error;
}

/* Sockets follow host routes. There is no independent guest routing table to mutate. */
DWORD WINAPI CreateIpForwardEntry(PMIB_IPFORWARDROW row)
{
    return row ? ERROR_NOT_SUPPORTED : ERROR_INVALID_PARAMETER;
}

DWORD WINAPI DeleteIpForwardEntry(PMIB_IPFORWARDROW row)
{
    return row ? ERROR_NOT_SUPPORTED : ERROR_INVALID_PARAMETER;
}

/* ------------------------------------------------------------------ route selection */

static void map_v4(SOCKADDR_INET *sa)
{
    if (sa->si_family != AF_INET)
        return;
    BYTE b[4];
    memcpy(b, &sa->Ipv4.sin_addr, 4);
    memset(sa, 0, sizeof(*sa));
    sa->Ipv6.sin6_family = AF_INET6;
    BYTE *p = (BYTE *)&sa->Ipv6.sin6_addr;
    p[10] = p[11] = 0xFF;
    memcpy(p + 12, b, 4);
}

static BOOL is_v4_mapped(const SOCKADDR_INET *sa)
{
    static const BYTE prefix[12] = {[10] = 0xFF, [11] = 0xFF};
    return sa->si_family == AF_INET6 && !memcmp(&sa->Ipv6.sin6_addr, prefix, 12);
}

static void unmap(const SOCKADDR_INET *in, SOCKADDR_INET *out)
{
    memset(out, 0, sizeof(*out));
    out->Ipv4.sin_family = AF_INET;
    memcpy(&out->Ipv4.sin_addr, (const BYTE *)&in->Ipv6.sin6_addr + 12, 4);
}

DWORD NETIOAPI_API_ GetBestRoute2(NET_LUID *luid, NET_IFINDEX index, const SOCKADDR_INET *source,
                                  const SOCKADDR_INET *destination, ULONG options, PMIB_IPFORWARD_ROW2 best,
                                  SOCKADDR_INET *best_source)
{
    if (!best || !best_source || !destination ||
        (destination->si_family != AF_INET && destination->si_family != AF_INET6))
        return ERROR_INVALID_PARAMETER;
    memset(best, 0, sizeof(*best));
    memset(best_source, 0, sizeof(*best_source));
    SOCKADDR_INET target = *destination, from = {};
    const SOCKADDR_INET *wanted = source && source->si_family == destination->si_family ? source : nullptr;
    BOOL mapped = is_v4_mapped(destination);
    if (mapped) {
        unmap(destination, &target);
        if (wanted) {
            if (!is_v4_mapped(wanted))
                return ERROR_INVALID_PARAMETER;
            unmap(wanted, &from);
            wanted = &from;
        }
    }
    IPH_SNAPSHOT *s = IphAcquire();
    const IPH_ROUTE *route;
    const IPH_ADDRESS *chosen;
    DWORD error = IphBestRoute(s, luid, index, wanted, &target, &route, &chosen);
    if (!error) {
        IphRouteRow(s, route, best);
        IphSockaddr(best_source, chosen->family, chosen->bytes, chosen->scope);
        if (mapped) {
            map_v4(&best->DestinationPrefix.Prefix);
            best->DestinationPrefix.PrefixLength += 96;
            map_v4(&best->NextHop);
            map_v4(best_source);
        }
    }
    IphRelease(s);
    return error;
}

typedef struct {
    SOCKADDR_IN6 source, destination;
    BOOL reachable, matching_scope, preferred_source, matching_label;
    int precedence, scope, common_bits;
    BOOL mapped;
} ADDRESS_PAIR;

/* Default address selection policy (RFC 6724), in longest-prefix order. */
static void address_policy(const SOCKADDR_IN6 *address, int *precedence, int *label)
{
    static const struct {
        BYTE prefix[16], length, precedence, label;
    } policies[] = {
        {{[15] = 1}, 128, 50, 0},
        {{[10] = 0xff, [11] = 0xff}, 96, 35, 4},
        {{0}, 96, 1, 3},
        {{0x20, 1}, 32, 5, 5},
        {{0x20, 2}, 16, 30, 2},
        {{0xfe, 0xc0}, 10, 1, 11},
        {{0x3f, 0xfe}, 16, 1, 12},
        {{0xfc}, 7, 3, 13},
        {{0}, 0, 40, 1},
    };
    for (UINT i = 0; i < sizeof(policies) / sizeof(policies[0]); i++) {
        if (prefix_matches(policies[i].prefix, (const BYTE *)&address->sin6_addr, policies[i].length)) {
            *precedence = policies[i].precedence;
            *label = policies[i].label;
            return;
        }
    }
}

static BOOL preferred_pair(const ADDRESS_PAIR *a, const ADDRESS_PAIR *b)
{
    if (a->reachable != b->reachable)
        return a->reachable;
    if (a->matching_scope != b->matching_scope)
        return a->matching_scope;
    if (a->preferred_source != b->preferred_source)
        return a->preferred_source;
    if (a->matching_label != b->matching_label)
        return a->matching_label;
    if (a->precedence != b->precedence)
        return a->precedence > b->precedence;
    if (a->scope != b->scope)
        return a->scope < b->scope;
    return a->mapped == b->mapped && a->common_bits > b->common_bits;
}

DWORD NETIOAPI_API_ CreateSortedAddressPairs(const SOCKADDR_IN6 *sources, ULONG source_count,
                                             const SOCKADDR_IN6 *destinations, ULONG destination_count, ULONG options,
                                             PSOCKADDR_IN6_PAIR *pairs, ULONG *pair_count)
{
    if (pairs)
        *pairs = nullptr;
    if (pair_count)
        *pair_count = 0;
    if (sources || source_count || !destinations || destination_count > 500 || options || !pairs || !pair_count)
        return ERROR_INVALID_PARAMETER;
    for (ULONG i = 0; i < destination_count; i++)
        if (destinations[i].sin6_family != AF_INET6)
            return ERROR_INVALID_PARAMETER;
    if (!destination_count)
        return NO_ERROR;

    SOCKADDR_IN6_PAIR *result = IphAlloc(destination_count * (sizeof(*result) + sizeof(ADDRESS_PAIR)));
    if (!result)
        return ERROR_NOT_ENOUGH_MEMORY;
    ADDRESS_PAIR *ranked = (ADDRESS_PAIR *)(result + destination_count);
    IPH_SNAPSHOT *snapshot = IphAcquire();
    for (ULONG i = 0; i < destination_count; i++) {
        SOCKADDR_INET destination = {.Ipv6 = destinations[i]}, target = destination;
        BOOL mapped = is_v4_mapped(&destination);
        if (mapped)
            unmap(&destination, &target);
        const BYTE *dest_bytes = (const BYTE *)&destination.Ipv6.sin6_addr;
        ADDRESS_PAIR pair = {.destination = destination.Ipv6, .source.sin6_family = AF_INET6, .mapped = mapped,
                             .scope = IphAddressScope(target.si_family, dest_bytes + (mapped ? 12 : 0))};
        int dest_label = 0;
        address_policy(&pair.destination, &pair.precedence, &dest_label);
        const IPH_ROUTE *route;
        const IPH_ADDRESS *chosen;
        if (!IphBestRoute(snapshot, nullptr, 0, nullptr, &target, &route, &chosen)) {
            SOCKADDR_INET source;
            IphSockaddr(&source, chosen->family, chosen->bytes, chosen->scope);
            if (mapped)
                map_v4(&source);
            pair.source = source.Ipv6;
            pair.reachable = TRUE;
            pair.matching_scope = IphAddressScope(chosen->family, chosen->bytes) == pair.scope;
            pair.preferred_source = chosen->dad == IpDadStatePreferred;
            int source_precedence = 0, source_label = 0;
            address_policy(&pair.source, &source_precedence, &source_label);
            pair.matching_label = source_label == dest_label;
            pair.common_bits = common_prefix((const BYTE *)&pair.source.sin6_addr, dest_bytes, 16);
        }
        ULONG position = i;
        while (position && preferred_pair(&pair, &ranked[position - 1])) {
            ranked[position] = ranked[position - 1];
            position--;
        }
        ranked[position] = pair;
    }
    IphRelease(snapshot);
    for (ULONG i = 0; i < destination_count; i++) {
        result[i].SourceAddress = &ranked[i].source;
        result[i].DestinationAddress = &ranked[i].destination;
    }
    *pairs = result;
    *pair_count = destination_count;
    return NO_ERROR;
}

DWORD WINAPI GetBestRoute(DWORD destination, DWORD source, PMIB_IPFORWARDROW best)
{
    if (!best)
        return ERROR_INVALID_PARAMETER;
    SOCKADDR_INET target = {}, from = {};
    target.Ipv4.sin_family = from.Ipv4.sin_family = AF_INET;
    target.Ipv4.sin_addr.S_un.S_addr = destination;
    from.Ipv4.sin_addr.S_un.S_addr = source;
    IPH_SNAPSHOT *s = IphAcquire();
    const IPH_ROUTE *route;
    const IPH_ADDRESS *chosen;
    DWORD error = IphBestRoute(s, nullptr, 0, &from, &target, &route, &chosen);
    if (error == ERROR_INVALID_PARAMETER)
        error = IphBestRoute(s, nullptr, 0, nullptr, &target, &route, &chosen);
    if (!error) {
        const IPH_ADAPTER *a = IphAdapterByIndex(s, route->index);
        static const BYTE zero[4];
        memset(best, 0, sizeof(*best));
        memcpy(&best->dwForwardDest, route->destination, 4);
        best->dwForwardMask = IphIpv4Mask(route->prefix);
        memcpy(&best->dwForwardNextHop, route->next_hop, 4);
        best->dwForwardIfIndex = route->index;
        best->dwForwardType =
            memcmp(route->next_hop, zero, 4) ? MIB_IPROUTE_TYPE_INDIRECT : MIB_IPROUTE_TYPE_DIRECT;
        best->dwForwardProto = route->protocol;
        best->dwForwardMetric1 = route->metric + (a ? a->metric : 0);
        best->dwForwardMetric2 = best->dwForwardMetric3 = best->dwForwardMetric4 = best->dwForwardMetric5 =
            0xFFFFFFFF;
    }
    IphRelease(s);
    return error;
}

DWORD WINAPI GetBestInterfaceEx(struct sockaddr *destination, PDWORD index)
{
    if (!destination || !index || (destination->sa_family != AF_INET && destination->sa_family != AF_INET6))
        return ERROR_INVALID_PARAMETER;
    SOCKADDR_INET target = {};
    memcpy(&target, destination, destination->sa_family == AF_INET ? sizeof(SOCKADDR_IN) : sizeof(SOCKADDR_IN6));
    /* an interface level scope id names the interface itself. */
    if (target.si_family == AF_INET6 && (target.Ipv6.sin6_scope_id & 0xF0000000) == 0x10000000) {
        *index = target.Ipv6.sin6_scope_id & 0x0FFFFFFF;
        return NO_ERROR;
    }
    IPH_SNAPSHOT *s = IphAcquire();
    const IPH_ROUTE *route;
    const IPH_ADDRESS *chosen;
    DWORD error = IphBestRoute(s, nullptr, 0, nullptr, &target, &route, &chosen);
    if (!error)
        *index = route->index;
    IphRelease(s);
    return error;
}

DWORD WINAPI GetBestInterface(DWORD destination, PDWORD index)
{
    if (!index)
        return ERROR_INVALID_PARAMETER;
    SOCKADDR_IN target = {};
    target.sin_family = AF_INET;
    target.sin_addr.S_un.S_addr = destination;
    return GetBestInterfaceEx((struct sockaddr *)&target, index);
}
