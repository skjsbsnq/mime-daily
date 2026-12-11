#include "dhcpcore_private.h"
#include <mime/win32/iphlpapi.h>
#include "dhcpcore/dhcpcore.h"
#include <mime/dhcp6.h>

DWORD DhcpReadHostSnapshot(MimeDhcp6Snapshot *snapshot);

#define TCPIP6_PARAMETERS L"SYSTEM\\CurrentControlSet\\Services\\Tcpip6\\Parameters"
#define IF_TYPE_ETHERNET_CSMACD_ 6
#define IF_TYPE_IEEE80211_ 71
#define DUID_LLT_SIZE 14
#define DUID_MAX 130
/* the seconds the link layer and time identifier of dhcpcore6.dll counts from, which is not midnight of 2000. */
#define DUID_EPOCH 946751400ll
#ifndef ERROR_RETRY
#define ERROR_RETRY 1237L
#endif
#define OPTIONS_VERSION 1
#define OPTIONS_LIMIT 128

static CRITICAL_SECTION g_lock;

void *WINAPI MIDL_user_allocate(size_t size)
{
    return LocalAlloc(LMEM_FIXED, size);
}

void WINAPI MIDL_user_free(void *p)
{
    LocalFree(p);
}

/* the eleven procedures that need a dhcpv6 client are refused as a server without them refuses. */
static int refuse_unserved(PRPC_MESSAGE message)
{
    if (message->ProcNum != 7 && message->ProcNum != 10)
        RpcRaiseException(RPC_S_PROCNUM_OUT_OF_RANGE);
    return 0;
}

void Dhcpv6Init(void)
{
    static LONG once;
    if (InterlockedExchange(&once, 1))
        return;
    InitializeCriticalSection(&g_lock);
    Dhcpv6_hook = refuse_unserved;
}

/* the adapters the dhcpv6 client of windows keeps a context for: the ones with a hardware address of six bytes. the
 * loopback, the tunnels and the filter adapters answer ERROR_FILE_NOT_FOUND there. */
static BOOL managed(const MIB_IF_ROW2 *row)
{
    return (row->Type == IF_TYPE_ETHERNET_CSMACD_ || row->Type == IF_TYPE_IEEE80211_) && row->PhysicalAddressLength == 6;
}

static void guid_text(const GUID *guid, WCHAR *text)
{
    static const WCHAR digits[] = L"0123456789abcdef";
    const BYTE *b = (const BYTE *)guid;
    static const BYTE order[] = {3, 2, 1, 0, 0xFF, 5, 4, 0xFF, 7, 6, 0xFF, 8, 9, 0xFF, 10, 11, 12, 13, 14, 15};
    *text++ = L'{';
    for (size_t i = 0; i < sizeof(order); i++) {
        if (order[i] == 0xFF) {
            *text++ = L'-';
            continue;
        }
        *text++ = digits[b[order[i]] >> 4];
        *text++ = digits[b[order[i]] & 15];
    }
    *text++ = L'}';
    *text = 0;
}

/*
 * Dhcpv6GenerateDUIDLLT of dhcpcore6.dll: type 1, hardware type 1, the seconds since its epoch and the address of the
 * first adapter with hardware. the identifier is made once and kept as Dhcpv6DUID of the tcpip6 parameters.
 */
static DWORD client_duid(BYTE *duid, DWORD *size)
{
    HKEY key = nullptr;
    DWORD error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, TCPIP6_PARAMETERS, 0, nullptr, 0, KEY_QUERY_VALUE | KEY_SET_VALUE,
                                  nullptr, &key, nullptr);
    if (error)
        return error;
    DWORD type = 0, length = DUID_MAX;
    error = RegQueryValueExW(key, L"Dhcpv6DUID", nullptr, &type, duid, &length);
    if (error != ERROR_FILE_NOT_FOUND) {
        if (!error && (type != REG_BINARY || length < 3 || !(duid[0] || duid[1])))
            error = ERROR_INVALID_DATA;
        if (!error)
            *size = length;
        RegCloseKey(key);
        return error;
    }
    MIB_IF_TABLE2 *table = nullptr;
    error = GetIfTable2(&table);
    if (!error) {
        error = ERROR_FILE_NOT_FOUND;
        for (ULONG i = 0; i < table->NumEntries; i++) {
            if (!managed(&table->Table[i]) || (table->Table[i].PhysicalAddress[0] & 1) ||
                !memcmp(table->Table[i].PhysicalAddress, (const BYTE[6]){}, 6))
                continue;
            FILETIME now;
            GetSystemTimeAsFileTime(&now);
            LONGLONG seconds = (LONGLONG)(((ULONGLONG)now.dwHighDateTime << 32 | now.dwLowDateTime) / 10000000) -
                               11644473600ll - DUID_EPOCH;
            duid[0] = 0;
            duid[1] = 1;
            duid[2] = 0;
            duid[3] = 1;
            duid[4] = (BYTE)(seconds >> 24);
            duid[5] = (BYTE)(seconds >> 16);
            duid[6] = (BYTE)(seconds >> 8);
            duid[7] = (BYTE)seconds;
            memcpy(duid + 8, table->Table[i].PhysicalAddress, 6);
            *size = DUID_LLT_SIZE;
            error = RegSetValueExW(key, L"Dhcpv6DUID", 0, REG_BINARY, duid, DUID_LLT_SIZE);
            break;
        }
        FreeMibTable(table);
    }
    RegCloseKey(key);
    return error;
}

/* All allocations are serialized by the service. Keep reservations for absent
 * interfaces too, so reattaching an adapter cannot alias a newer one. */
static DWORD reserve_iaid(HKEY interfaces, DWORD seed, DWORD *value)
{
    DWORD count;
    DWORD error = RegQueryInfoKeyW(interfaces, nullptr, nullptr, nullptr, &count, nullptr, nullptr,
                                   nullptr, nullptr, nullptr, nullptr, nullptr);
    if (error)
        return error;
    if (count > 65535)
        return ERROR_NOT_ENOUGH_MEMORY;
    /* Of count+1 consecutive numbers at least one is available. Unsigned
     * subtraction also covers an allocation interval crossing UINT32_MAX. */
    BYTE *used = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, (SIZE_T)count + 1);
    if (!used)
        return ERROR_NOT_ENOUGH_MEMORY;
    for (DWORD i = 0;; i++) {
        WCHAR name[256];
        DWORD chars = RTL_NUMBER_OF(name);
        error = RegEnumKeyExW(interfaces, i, name, &chars, nullptr, nullptr, nullptr, nullptr);
        if (error == ERROR_NO_MORE_ITEMS) {
            error = ERROR_SUCCESS;
            break;
        }
        if (error)
            break;
        if (i >= count) {
            error = RtlNtStatusToDosError(STATUS_RETRY);
            break;
        }
        DWORD saved, size = sizeof(saved);
        error = RegGetValueW(interfaces, name, L"Dhcpv6Iaid", RRF_RT_REG_DWORD, nullptr, &saved, &size);
        if (error == ERROR_FILE_NOT_FOUND)
            continue;
        if (error || size != sizeof(saved)) {
            if (!error)
                error = ERROR_INVALID_DATA;
            break;
        }
        if (saved - seed <= count)
            used[saved - seed] = 1;
    }
    if (!error) {
        DWORD i = 0;
        while (i <= count && used[i])
            i++;
        if (i > count)
            error = RtlNtStatusToDosError(STATUS_RETRY);
        else
            *value = seed + i;
    }
    LocalFree(used);
    return error;
}

static DWORD interface_iaid(const MIB_IF_ROW2 *row)
{
    HKEY interfaces, key;
    DWORD access = KEY_QUERY_VALUE | KEY_SET_VALUE;
    DWORD error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, TCPIP6_PARAMETERS L"\\Interfaces", 0, nullptr, 0,
                                  KEY_READ | KEY_CREATE_SUB_KEY, nullptr, &interfaces, nullptr);
    if (error)
        return error;
    WCHAR guid[39];
    guid_text(&row->InterfaceGuid, guid);
    error = RegCreateKeyExW(interfaces, guid, 0, nullptr, 0, access, nullptr, &key, nullptr);
    if (!error) {
        DWORD iaid, size = sizeof(iaid), type;
        error = RegQueryValueExW(key, L"Dhcpv6Iaid", nullptr, &type, (BYTE *)&iaid, &size);
        if (error == ERROR_FILE_NOT_FOUND) {
            DWORD seed = (row->InterfaceIndex & 255u) << 24 | (DWORD)row->PhysicalAddress[0] << 16 |
                         (DWORD)row->PhysicalAddress[1] << 8 | row->PhysicalAddress[2];
            error = reserve_iaid(interfaces, seed, &iaid);
            if (!error)
                error = RegSetValueExW(key, L"Dhcpv6Iaid", 0, REG_DWORD, (BYTE *)&iaid, sizeof(iaid));
        } else if (!error && (type != REG_DWORD || size != sizeof(iaid))) {
            error = ERROR_INVALID_DATA;
        }
        RegCloseKey(key);
    }
    RegCloseKey(interfaces);
    return error;
}

static DWORD active_lease(const MIB_IF_ROW2 *row, const MimeDhcp6Lease *host, ULONGLONG now,
                          DHCPV6_RPC_LEASE *lease,
                          DHCPV6_RPC_DUID *server, DHCPV6_RPC_DUID *client, DHCPV6_RPC_OPTIONS *options, DWORD *iaid)
{
    ULONGLONG expires = (ULONGLONG)host->acquired + host->valid;
    if (host->index != row->InterfaceIndex ||
        memcmp(host->mac, row->PhysicalAddress, 6) || host->client_size < 3 || host->client_size > DUID_MAX ||
        host->server_size < 3 || host->server_size > DUID_MAX || host->preferred > host->valid)
        return ERROR_INVALID_DATA;
    if (now < host->acquired || now >= expires)
        return ERROR_NO_DATA;
    BYTE *c = MIDL_user_allocate(host->client_size);
    BYTE *s = MIDL_user_allocate(host->server_size);
    if (!c || !s) {
        LocalFree(c);
        LocalFree(s);
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    memcpy(c, host->client, host->client_size);
    memcpy(s, host->server, host->server_size);
    *client = (DHCPV6_RPC_DUID){host->client_size, c};
    *server = (DHCPV6_RPC_DUID){host->server_size, s};
    *iaid = host->iaid;
    lease->State = Dhcpv6State1;
    lease->HasAssociation = TRUE;
    lease->Association.Count = 1;
    lease->Association.T1 = host->renew;
    lease->Association.T2 = host->rebind;
    lease->Association.Obtained = host->acquired;
    DHCPV6_RPC_LEASE_ADDRESS *address = lease->Association.Addresses;
    memcpy(address->Address.Bytes, host->address, sizeof(host->address));
    address->Preferred = host->preferred;
    address->Valid = host->valid;
    address->Obtained = host->acquired;
    address->Expires = expires > 0xffffffffu ? 0xffffffffu : (DWORD)expires;
    if (memcmp(host->server_address, (const BYTE[16]){}, 16)) {
        lease->HasServer = TRUE;
        memcpy(lease->Server.Bytes, host->server_address, sizeof(host->server_address));
    }
    options->Version = OPTIONS_VERSION;
    options->Limit = OPTIONS_LIMIT;
    return 0;
}

static DWORD result_error(DWORD result)
{
    switch (result) {
    case MIME_DHCP6_NO_LEASE: return ERROR_NO_DATA;
    case MIME_DHCP6_UNAVAILABLE: return ERROR_NOT_SUPPORTED;
    case MIME_DHCP6_TIMEOUT: return ERROR_TIMEOUT;
    case MIME_DHCP6_RETRY: return ERROR_RETRY;
    case MIME_DHCP6_LIMIT: return ERROR_BUFFER_OVERFLOW;
    default: return ERROR_INVALID_DATA;
    }
}

static DWORD query_lease(const MimeDhcp6Snapshot *snapshot, DWORD status, const MIB_IF_ROW2 *row,
                         DHCPV6_RPC_LEASE *lease, DHCPV6_RPC_DUID *server, DHCPV6_RPC_DUID *client,
                         DHCPV6_RPC_OPTIONS *options, unsigned long *iaid)
{
    if (!lease || !server || !client || !options || !iaid)
        return ERROR_INVALID_PARAMETER;
    memset(lease, 0, sizeof(*lease));
    memset(server, 0, sizeof(*server));
    memset(client, 0, sizeof(*client));
    memset(options, 0, sizeof(*options));
    *iaid = 0;
    if (!row || !managed(row))
        return ERROR_FILE_NOT_FOUND;
    if (status)
        return status;
    for (DWORD i = 0; i < snapshot->count; i++) {
        const MimeDhcp6Lease *host = &snapshot->leases[i];
        if (host->index == row->InterfaceIndex)
            return host->result == MIME_DHCP6_LEASE
                ? active_lease(row, host, snapshot->observed, lease, server, client, options, iaid)
                : result_error(host->result);
    }
    return result_error(snapshot->missing_result);
}

unsigned long WINAPI Dhcpv6_QueryLeaseInfov6_s(unsigned short *ServerName, DHCPV6_RPC_LUID *Luid, DHCPV6_RPC_LEASE *Lease,
                                               DHCPV6_RPC_DUID *ServerDuid, DHCPV6_RPC_DUID *ClientDuid,
                                               DHCPV6_RPC_OPTIONS *Options, unsigned long *Iaid)
{
    if (ServerName && *ServerName)
        return ERROR_NOT_SUPPORTED;
    if (!Luid)
        return ERROR_INVALID_PARAMETER;
    MIB_IF_ROW2 row = {.InterfaceLuid.Value = Luid->Value};
    DWORD row_status = GetIfEntry2(&row);
    MimeDhcp6Snapshot snapshot;
    DWORD status = row_status || !managed(&row) ? ERROR_FILE_NOT_FOUND : DhcpReadHostSnapshot(&snapshot);
    status = query_lease(&snapshot, status, row_status ? nullptr : &row, Lease, ServerDuid, ClientDuid, Options, Iaid);
    if (status == ERROR_NOT_SUPPORTED || status == ERROR_NO_DATA || status == ERROR_RETRY) {
        /* Retain the local client identity independently of host lease discovery. */
        BYTE duid[DUID_MAX];
        DWORD duid_size = 0;
        EnterCriticalSection(&g_lock);
        DWORD error = client_duid(duid, &duid_size);
        if (!error)
            error = interface_iaid(&row);
        LeaveCriticalSection(&g_lock);
        if (error)
            return error;
    }
    return status;
}

/* The legacy wire layout has a Found bit for each entry. Report the first
 * hard failure in the return status while retaining successful entries. */
unsigned long WINAPI Dhcpv6_QueryLeaseInfov6Array_s(unsigned short *ServerName, DHCPV6_RPC_LEASE_ARRAY *Array)
{
    if (ServerName && *ServerName)
        return ERROR_NOT_SUPPORTED;
    if (!Array || Array->Count > 4096 || (Array->Count && !Array->Entries))
        return ERROR_INVALID_PARAMETER;
    if (!Array->Count)
        return ERROR_SUCCESS;
    MIB_IF_TABLE2 *table = nullptr;
    DWORD status = GetIfTable2(&table);
    if (status)
        return status;
    MimeDhcp6Snapshot snapshot;
    status = DhcpReadHostSnapshot(&snapshot);
    DWORD first_failure = status;
    for (ULONG i = 0; i < Array->Count; i++) {
        DHCPV6_RPC_LEASE_ENTRY *e = &Array->Entries[i];
        const MIB_IF_ROW2 *row = nullptr;
        if (e->Luid)
            for (ULONG j = 0; j < table->NumEntries; j++)
                if (table->Table[j].InterfaceLuid.Value == e->Luid->Value) {
                    row = &table->Table[j];
                    break;
                }
        DWORD result = query_lease(&snapshot, status, row, e->Lease, e->ServerDuid, e->ClientDuid, e->Options, &e->Iaid);
        e->Found = result == ERROR_SUCCESS;
        if (!first_failure && result != ERROR_SUCCESS && result != ERROR_NO_DATA && result != ERROR_FILE_NOT_FOUND)
            first_failure = result;
    }
    FreeMibTable(table);
    return first_failure;
}

#define UNSERVED(name)                                               \
    unsigned long WINAPI Dhcpv6_##name##_s(unsigned short *ServerName) \
    {                                                                \
        return RPC_S_PROCNUM_OUT_OF_RANGE;                           \
    }

UNSERVED(RequestPrefixEx)
UNSERVED(RenewPrefixEx)
UNSERVED(ReleasePrefixEx)
UNSERVED(CancelOperation)
UNSERVED(RequestParams)
UNSERVED(AcquireParametersv6)
UNSERVED(ReleaseParametersv6)
UNSERVED(GetTraceArray)
UNSERVED(SetUserClass)
UNSERVED(EnableDhcpv6)
UNSERVED(RequestCachedParamsEx)
