/*
 * the dns client: DnsQueryConfig, which reads the names and servers of the machine. the lookups are in dnsquery.c and
 * dnsclient.c.
 */
#include "dns_private.h"
#include <mime/afd.h>
#include <mime/netguid.h>
#include <mime/win32/iphlpapi.h>

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    return TRUE;
}

/* ------------------------------------------------------------------ configuration */

enum {
    DnsConfigPrimaryDomainName_W,
    DnsConfigPrimaryDomainName_A,
    DnsConfigPrimaryDomainName_UTF8,
    DnsConfigAdapterDomainName_W,
    DnsConfigAdapterDomainName_A,
    DnsConfigAdapterDomainName_UTF8,
    DnsConfigDnsServerList,
    DnsConfigSearchList,
    DnsConfigAdapterInfo,
    DnsConfigPrimaryHostNameRegistrationEnabled,
    DnsConfigAdapterHostNameRegistrationEnabled,
    DnsConfigAddressRegistrationMaxCount,
    DnsConfigHostName_W,
    DnsConfigHostName_A,
    DnsConfigHostName_UTF8,
    DnsConfigFullHostName_W,
    DnsConfigFullHostName_A,
    DnsConfigFullHostName_UTF8,
};

#define DNS_CONFIG_FLAG_ALLOC 0x00000001

typedef struct {
    DWORD AddrCount;
    IP4_ADDRESS AddrArray[MIME_AFD_MAX_DNS];
} DNS_IP4_ARRAY;

/* a result is copied to the caller's buffer, or made for the caller when asked to be. */
static DNS_STATUS give(const void *data, DWORD size, DWORD flags, PVOID buffer, PDWORD length)
{
    if (flags & DNS_CONFIG_FLAG_ALLOC) {
        void *copy = HeapAlloc(GetProcessHeap(), 0, size ? size : 1);
        if (!copy)
            return ERROR_NOT_ENOUGH_MEMORY;
        memcpy(copy, data, size);
        memcpy(buffer, &copy, sizeof(copy));
        *length = size;
        return ERROR_SUCCESS;
    }
    DWORD capacity = *length;
    *length = size;
    if (!buffer)
        return ERROR_SUCCESS;
    if (capacity < size)
        return ERROR_MORE_DATA;
    memcpy(buffer, data, size);
    return ERROR_SUCCESS;
}

static BOOL parse_ip4(const char *text, IP4_ADDRESS *address)
{
    BYTE bytes[4];
    for (int i = 0; i < 4; i++) {
        if (*text < '0' || *text > '9')
            return FALSE;
        DWORD value = 0;
        const char *start = text;
        while (*text >= '0' && *text <= '9') {
            if (text - start == 3)
                return FALSE;
            value = value * 10 + (DWORD)(*text++ - '0');
        }
        if (value > 255 || *text++ != (i < 3 ? '.' : 0))
            return FALSE;
        bytes[i] = (BYTE)value;
    }
    memcpy(address, bytes, 4);
    return TRUE;
}

/* The machine-wide query keeps IP Helper's selection of the host's IPv4 servers. */
static DNS_STATUS machine_servers(IP4_ADDRESS *servers, DWORD *count)
{
    typedef DWORD(WINAPI * GET_NETWORK_PARAMS)(PFIXED_INFO, PULONG);
    HMODULE iphlpapi = LoadLibraryW(L"iphlpapi.dll");
    GET_NETWORK_PARAMS get = iphlpapi ? (GET_NETWORK_PARAMS)GetProcAddress(iphlpapi, "GetNetworkParams") : nullptr;
    ULONG size = 0;
    DNS_STATUS status = get ? get(nullptr, &size) : ERROR_NOT_SUPPORTED;
    PFIXED_INFO info = nullptr;
    if (status == ERROR_BUFFER_OVERFLOW) {
        if (size < sizeof(*info))
            status = ERROR_INVALID_DATA;
        else if (!(info = HeapAlloc(GetProcessHeap(), 0, size)))
            status = ERROR_NOT_ENOUGH_MEMORY;
        else
            status = get(info, &size);
    } else if (!status) {
        status = ERROR_INVALID_DATA;
    }
    if (!status) {
        DWORD n = 0;
        for (IP_ADDR_STRING *entry = &info->DnsServerList; entry; entry = entry->Next) {
            if (!n && !entry->IpAddress.String[0] && !entry->Next)
                break;
            if (n == MIME_AFD_MAX_DNS || !parse_ip4(entry->IpAddress.String, &servers[n])) {
                status = ERROR_INVALID_DATA;
                break;
            }
            n++;
        }
        if (!status)
            *count = n;
    }
    if (info)
        HeapFree(GetProcessHeap(), 0, info);
    if (iphlpapi)
        FreeLibrary(iphlpapi);
    return status;
}

/* Match IP Helper's scope test for links without a default route. */
static BOOL wide_address(const MIME_AFD_ADDRESS *address)
{
    if (address->Family == AF_INET) {
        const BYTE *b = address->Data + 2;
        return b[0] != 127 && !(b[0] == 169 && b[1] == 254);
    }
    if (address->Family != AF_INET6)
        return FALSE;
    const BYTE *b = address->Data + 6;
    static const BYTE loopback[16] = {[15] = 1};
    if (b[0] == 0xff)
        return (b[1] & 15) > 2;
    return memcmp(b, loopback, 16) && !(b[0] == 0xfe && (b[1] & 0xc0) == 0x80);
}

/* Like IP Helper, reserve index 1 for loopback and keep the first host link per index. */
static BOOL host_link(const MIME_AFD_LINK *link)
{
    return link->Index > 1 && !(link->Flags & MIME_AFD_IF_LOOPBACK) && link->Type != MIME_AFD_LINK_LOOPBACK;
}

/* One snapshot supplies both the adapter identity and its DNS eligibility.
 * IP Helper also presents a software loopback when host data is unavailable. */
static DNS_STATUS snapshot_servers(const MIME_AFD_CONFIG *c, ULONG_PTR got, ULONG capacity, const GUID *guid,
                                   IP4_ADDRESS *servers, DWORD *count)
{
    if (got < sizeof(*c) || got > capacity || c->Size < sizeof(*c) || c->Size > got ||
        c->Servers > MIME_AFD_MAX_DNS)
        return ERROR_INVALID_DATA;
    SIZE_T left = c->Size - sizeof(*c);
    if (c->Links > left / sizeof(MIME_AFD_LINK))
        return ERROR_INVALID_DATA;
    left -= c->Links * sizeof(MIME_AFD_LINK);
    if (c->Addresses > left / sizeof(MIME_AFD_LINK_ADDRESS))
        return ERROR_INVALID_DATA;
    left -= c->Addresses * sizeof(MIME_AFD_LINK_ADDRESS);
    if (c->Routes > left / sizeof(MIME_AFD_ROUTE))
        return ERROR_INVALID_DATA;

    const MIME_AFD_LINK *links = (const MIME_AFD_LINK *)(c + 1);
    const MIME_AFD_LINK_ADDRESS *addresses = (const MIME_AFD_LINK_ADDRESS *)(links + c->Links);
    const MIME_AFD_ROUTE *routes = (const MIME_AFD_ROUTE *)(addresses + c->Addresses);
    /* Same fixed identity and reserved index as add_loopback in iphlpapi. */
    static const GUID loopback = {0x2D6A9B3C, 0x5B0E, 0x11F0, {0x8E, 0x5B, 0x80, 0x6E, 0x6F, 0x6E, 0x69, 0x63}};
    BOOL found = !memcmp(guid, &loopback, sizeof(*guid));
    BOOL any_default = FALSE, has_default = FALSE, wide = FALSE;
    for (ULONG i = 0; i < c->Links; i++) {
        const MIME_AFD_LINK *link = &links[i];
        if (!host_link(link))
            continue;
        ULONG first = 0;
        while (first < i && (links[first].Index != link->Index || !host_link(&links[first])))
            first++;
        if (first != i)
            continue;
        char name[sizeof(link->Name)];
        memcpy(name, link->Name, sizeof(name));
        name[sizeof(name) - 1] = 0;
        GUID id;
        MimeNetGuid(&id, "adapter ", name);
        BOOL match = !memcmp(guid, &id, sizeof(id));
        found |= match;
        if (!(link->Flags & MIME_AFD_IF_UP) || !(link->Flags & MIME_AFD_IF_RUNNING))
            continue;
        for (ULONG j = 0; j < c->Routes; j++) {
            if (routes[j].Index == link->Index && !routes[j].Prefix) {
                any_default = TRUE;
                has_default |= match;
                break;
            }
        }
        for (ULONG j = 0; match && j < c->Addresses; j++)
            if (addresses[j].Index == link->Index && wide_address(&addresses[j].Address))
                wide = TRUE;
    }
    if (!found)
        return ERROR_NOT_FOUND;
    DWORD n = 0;
    if (any_default ? has_default : wide) {
        for (ULONG i = 0; i < c->Servers; i++)
            if (c->Server[i].Family == AF_INET)
                memcpy(&servers[n++], c->Server[i].Data + 2, sizeof(IP4_ADDRESS));
    }
    *count = n;
    return ERROR_SUCCESS;
}

static DNS_STATUS config_error(NTSTATUS status)
{
    return status == STATUS_NO_MEMORY || status == STATUS_INSUFFICIENT_RESOURCES ? ERROR_NOT_ENOUGH_MEMORY
                                                                                : ERROR_NO_DATA;
}

static DNS_STATUS adapter_servers(PWSTR adapter, IP4_ADDRESS *servers, DWORD *count)
{
    typedef NTSTATUS(NTAPI *GUID_FROM_STRING)(PCUNICODE_STRING, GUID *);
    GUID_FROM_STRING parse = (GUID_FROM_STRING)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGUIDFromString");
    if (!parse)
        return ERROR_NOT_SUPPORTED;
    GUID guid;
    UNICODE_STRING text = {38 * sizeof(WCHAR), 39 * sizeof(WCHAR), adapter};
    if (wcslen(adapter) != 38 || !NT_SUCCESS(parse(&text, &guid)))
        return ERROR_INVALID_PARAMETER;

    UNICODE_STRING name = RTL_CONSTANT_STRING(MIME_AFD_DEVICE);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &name, 0, nullptr, nullptr);
    IO_STATUS_BLOCK io = {};
    HANDLE afd;
    NTSTATUS status = NtCreateFile(&afd, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &oa, &io, nullptr, 0,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT,
                                   nullptr, 0);
    if (!NT_SUCCESS(status))
        return config_error(status);
    /* The local AFD provider returns at most 64 KiB. Reject partial reads. */
    const ULONG capacity = 65536;
    MIME_AFD_CONFIG *c = HeapAlloc(GetProcessHeap(), 0, capacity);
    DNS_STATUS result = ERROR_NOT_ENOUGH_MEMORY;
    if (c) {
        io.Information = 0;
        status = NtDeviceIoControlFile(afd, nullptr, nullptr, nullptr, &io, IOCTL_AFD_CONFIG, nullptr, 0, c, capacity);
        result = status == STATUS_SUCCESS ? snapshot_servers(c, io.Information, capacity, &guid, servers, count)
                                          : config_error(status);
        HeapFree(GetProcessHeap(), 0, c);
    }
    NtClose(afd);
    return result;
}

static DNS_STATUS server_list(DWORD flags, PWSTR adapter, PVOID buffer, PDWORD length)
{
    DNS_IP4_ARRAY list;
    DNS_STATUS status = adapter ? adapter_servers(adapter, list.AddrArray, &list.AddrCount)
                                : machine_servers(list.AddrArray, &list.AddrCount);
    if (status)
        return status;
    if (!list.AddrCount)
        return DNS_ERROR_NO_DNS_SERVERS;
    return give(&list, sizeof(DWORD) + list.AddrCount * sizeof(IP4_ADDRESS), flags, buffer, length);
}

/*
 * host and domain names in the three character sets, the registration settings, and the servers. the search list and
 * the adapter information are not made, since the resolver here takes names to its own tables.
 */
DNS_STATUS WINAPI DnsQueryConfig(int config, DWORD flags, PWSTR adapter, PVOID reserved, PVOID buffer, PDWORD length)
{
    if (!length || reserved)
        return ERROR_INVALID_PARAMETER;
    if (flags & DNS_CONFIG_FLAG_ALLOC) {
        if (*length < sizeof(void *)) {
            *length = sizeof(void *);
            return ERROR_MORE_DATA;
        }
        if (!buffer)
            return ERROR_INVALID_PARAMETER;
    }
    char name[512];
    BOOL wide = config == DnsConfigPrimaryDomainName_W || config == DnsConfigHostName_W ||
                config == DnsConfigFullHostName_W;
    switch (config) {
    case DnsConfigPrimaryDomainName_W:
    case DnsConfigPrimaryDomainName_A:
    case DnsConfigPrimaryDomainName_UTF8: {
        DWORD n = sizeof(name);
        if (!GetComputerNameExA(ComputerNameDnsDomain, name, &n))
            name[0] = 0;
        break;
    }
    case DnsConfigHostName_W:
    case DnsConfigHostName_A:
    case DnsConfigHostName_UTF8:
        DnsHostName(name, sizeof(name));
        break;
    case DnsConfigFullHostName_W:
    case DnsConfigFullHostName_A:
    case DnsConfigFullHostName_UTF8:
        DnsFullName(name, sizeof(name));
        break;
    case DnsConfigDnsServerList:
        return server_list(flags, adapter, buffer, length);
    case DnsConfigPrimaryHostNameRegistrationEnabled:
    case DnsConfigAdapterHostNameRegistrationEnabled: {
        DWORD enabled = 1;
        return give(&enabled, sizeof(enabled), flags, buffer, length);
    }
    case DnsConfigAddressRegistrationMaxCount: {
        DWORD most = 1;
        return give(&most, sizeof(most), flags, buffer, length);
    }
    case DnsConfigAdapterDomainName_W:
    case DnsConfigAdapterDomainName_A:
    case DnsConfigAdapterDomainName_UTF8:
    case DnsConfigSearchList:
    case DnsConfigAdapterInfo:
        return ERROR_NOT_SUPPORTED;
    default:
        return ERROR_INVALID_PARAMETER;
    }
    if (!wide)
        return give(name, (DWORD)strlen(name) + 1, flags, buffer, length);
    WCHAR text[512];
    int n = MultiByteToWideChar(CP_UTF8, 0, name, -1, text, ARRAYSIZE(text));
    if (n <= 0)
        return ERROR_INVALID_DATA;
    return give(text, (DWORD)n * sizeof(WCHAR), flags, buffer, length);
}
