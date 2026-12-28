/* The WLAN client can read the same actual links as IP Helper. No host WLAN
 * configuration, access-point scanning or connection identifiers are exposed. */
#define WLANAPI_LINKAGE
#include <mime/win32/wlanapi.h>
#include <mime/win32/iphlpapi.h>
#include <rtl.h>

struct wlan_client {
    HANDLE id;
    struct wlan_client *next;
};

static SRWLOCK client_lock = SRWLOCK_INIT;
static struct wlan_client *clients;
static ULONG_PTR next_id;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, PVOID reserved)
{
    if (reason == DLL_PROCESS_DETACH && !reserved) {
        while (clients) {
            struct wlan_client *client = clients;
            clients = client->next;
            HeapFree(GetProcessHeap(), 0, client);
        }
    }
    return TRUE;
}

typedef ULONG_PTR ARG;

static DWORD validate_client(HANDLE id)
{
    if (!id)
        return ERROR_INVALID_PARAMETER;
    AcquireSRWLockShared(&client_lock);
    struct wlan_client *entry = clients;
    while (entry && entry->id != id)
        entry = entry->next;
    BOOL found = entry != nullptr;
    ReleaseSRWLockShared(&client_lock);
    return found ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
}

DWORD WINAPI WlanOpenHandle(DWORD client_version, PVOID reserved, PDWORD negotiated, PHANDLE client)
{
    if (!negotiated || !client || reserved)
        return ERROR_INVALID_PARAMETER;
    *negotiated = 0;
    *client = nullptr;
    if (client_version != 1 && client_version != 2)
        return ERROR_NOT_SUPPORTED;
    struct wlan_client *entry = HeapAlloc(GetProcessHeap(), 0, sizeof(*entry));
    if (!entry)
        return ERROR_NOT_ENOUGH_MEMORY;
    AcquireSRWLockExclusive(&client_lock);
    /* Never reuse an opaque identifier after closing that client. */
    if (next_id == (ULONG_PTR)-1) {
        ReleaseSRWLockExclusive(&client_lock);
        HeapFree(GetProcessHeap(), 0, entry);
        return ERROR_TOO_MANY_OPEN_FILES;
    }
    HANDLE id = (HANDLE)++next_id;
    entry->id = id;
    entry->next = clients;
    clients = entry;
    ReleaseSRWLockExclusive(&client_lock);
    *negotiated = client_version;
    *client = id;
    return ERROR_SUCCESS;
}

DWORD WINAPI WlanCloseHandle(HANDLE client, PVOID reserved)
{
    if (!client || reserved)
        return ERROR_INVALID_PARAMETER;
    AcquireSRWLockExclusive(&client_lock);
    struct wlan_client **link = &clients;
    while (*link && (*link)->id != client)
        link = &(*link)->next;
    struct wlan_client *entry = *link;
    if (entry)
        *link = entry->next;
    ReleaseSRWLockExclusive(&client_lock);
    if (!entry)
        return ERROR_INVALID_HANDLE;
    HeapFree(GetProcessHeap(), 0, entry);
    return ERROR_SUCCESS;
}

PVOID WINAPI WlanAllocateMemory(DWORD size)
{
    return size ? HeapAlloc(GetProcessHeap(), 0, size) : nullptr;
}

VOID WINAPI WlanFreeMemory(PVOID memory)
{
    if (memory)
        HeapFree(GetProcessHeap(), 0, memory);
}

static DWORD unavailable(HANDLE client, DWORD unavailable_error)
{
    DWORD status = validate_client(client);
    return status ? status : unavailable_error;
}

static BOOL wireless(const MIB_IF_ROW2 *row)
{
    return row->Type == IF_TYPE_IEEE80211;
}

static WLAN_INTERFACE_STATE interface_state(const MIB_IF_ROW2 *row)
{
    if (row->AdminStatus != NET_IF_ADMIN_STATUS_UP)
        return wlan_interface_state_not_ready;
    return row->MediaConnectState == MediaConnectStateConnected ? wlan_interface_state_connected
                                                               : wlan_interface_state_disconnected;
}

DWORD WINAPI WlanEnumInterfaces(HANDLE client, PVOID reserved, WLAN_INTERFACE_INFO_LIST **list)
{
    if (!list || reserved)
        return ERROR_INVALID_PARAMETER;
    *list = nullptr;
    DWORD status = validate_client(client);
    if (status)
        return status;
    MIB_IF_TABLE2 *table;
    status = GetIfTable2(&table);
    if (status)
        return status;
    DWORD count = 0;
    for (DWORD i = 0; i < table->NumEntries; i++)
        count += wireless(&table->Table[i]);
    SIZE_T bytes = offsetof(WLAN_INTERFACE_INFO_LIST, InterfaceInfo) + (SIZE_T)count * sizeof(WLAN_INTERFACE_INFO);
    WLAN_INTERFACE_INFO_LIST *out = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes);
    if (!out) {
        FreeMibTable(table);
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    for (DWORD i = 0; i < table->NumEntries; i++) {
        const MIB_IF_ROW2 *row = &table->Table[i];
        if (!wireless(row))
            continue;
        WLAN_INTERFACE_INFO *info = &out->InterfaceInfo[out->dwNumberOfItems++];
        info->InterfaceGuid = row->InterfaceGuid;
        lstrcpynW(info->strInterfaceDescription, row->Description, WLAN_MAX_NAME_LENGTH);
        info->isState = interface_state(row);
    }
    FreeMibTable(table);
    *list = out;
    return ERROR_SUCCESS;
}

DWORD WINAPI WlanQueryInterface(HANDLE client, const GUID *interface_guid, DWORD op_code, PVOID reserved, PDWORD size,
                                PVOID *data, WLAN_OPCODE_VALUE_TYPE *value_type)
{
    if (!interface_guid || reserved || !size || !data)
        return ERROR_INVALID_PARAMETER;
    *size = 0;
    *data = nullptr;
    DWORD status = validate_client(client);
    if (status)
        return status;
    /* A type/index LUID can be reused between snapshots. Resolve the GUID and
     * read the state in the same IP Helper lookup. */
    MIB_IF_ROW2 row = {.InterfaceGuid = *interface_guid};
    status = GetIfEntry2(&row);
    if (status == ERROR_INVALID_PARAMETER || status == ERROR_FILE_NOT_FOUND)
        return ERROR_NOT_FOUND;
    if (status)
        return status;
    if (!wireless(&row) || memcmp(&row.InterfaceGuid, interface_guid, sizeof(*interface_guid)))
        return ERROR_NOT_FOUND;
    /* This opcode includes the BSSID and needs a location-consent provider. */
    if (op_code == wlan_intf_opcode_current_connection)
        return ERROR_ACCESS_DENIED;
    if (op_code != wlan_intf_opcode_interface_state)
        return ERROR_NOT_SUPPORTED;
    WLAN_INTERFACE_STATE *state = WlanAllocateMemory(sizeof(*state));
    if (!state)
        return ERROR_NOT_ENOUGH_MEMORY;
    *state = interface_state(&row);
    if (value_type)
        *value_type = wlan_opcode_value_type_query_only;
    *size = sizeof(*state);
    *data = state;
    return ERROR_SUCCESS;
}

DWORD WINAPI WlanGetInterfaceCapability(HANDLE client, const GUID *interface_guid, PVOID reserved, PVOID *capability)
{
    if (capability)
        *capability = nullptr;
    return !interface_guid || reserved || !capability ? ERROR_INVALID_PARAMETER : unavailable(client, ERROR_NOT_SUPPORTED);
}

DWORD WINAPI WlanSetInterface(HANDLE client, const GUID *interface_guid, DWORD op_code, DWORD size,
                              const void *data, PVOID reserved)
{
    return !interface_guid || reserved || !size || !data ? ERROR_INVALID_PARAMETER : unavailable(client, ERROR_NOT_SUPPORTED);
}

DWORD WINAPI WlanScan(HANDLE client, const GUID *interface_guid, PVOID ssid, PVOID raw_data, PVOID reserved)
{
    return !interface_guid || reserved ? ERROR_INVALID_PARAMETER : unavailable(client, ERROR_ACCESS_DENIED);
}

DWORD WINAPI WlanGetNetworkBssList(HANDLE client, const GUID *interface_guid, PVOID ssid, ARG bss_type, BOOL security,
                                   PVOID reserved, PVOID *list)
{
    if (list)
        *list = nullptr;
    return !interface_guid || reserved || !list ? ERROR_INVALID_PARAMETER : unavailable(client, ERROR_ACCESS_DENIED);
}

DWORD WINAPI WlanGetAvailableNetworkList(HANDLE client, const GUID *interface_guid, DWORD flags, PVOID reserved,
                                         PVOID *list)
{
    if (list)
        *list = nullptr;
    return !interface_guid || reserved || !list ? ERROR_INVALID_PARAMETER : unavailable(client, ERROR_ACCESS_DENIED);
}

DWORD WINAPI WlanGetProfileList(HANDLE client, const GUID *interface_guid, PVOID reserved, PVOID *list)
{
    if (list)
        *list = nullptr;
    return !interface_guid || reserved || !list ? ERROR_INVALID_PARAMETER : unavailable(client, ERROR_NOT_SUPPORTED);
}

DWORD WINAPI WlanGetProfile(HANDLE client, const GUID *interface_guid, PCWSTR name, PVOID reserved, PWSTR *xml,
                            PDWORD flags, PDWORD access)
{
    if (xml)
        *xml = nullptr;
    return !interface_guid || !name || reserved || !xml ? ERROR_INVALID_PARAMETER : unavailable(client, ERROR_NOT_SUPPORTED);
}

DWORD WINAPI WlanSetProfile(HANDLE client, const GUID *interface_guid, DWORD flags, PCWSTR xml, PCWSTR security, BOOL overwrite,
                            PVOID reserved, PDWORD reason)
{
    return !interface_guid || !xml || reserved || !reason ? ERROR_INVALID_PARAMETER : unavailable(client, ERROR_NOT_SUPPORTED);
}

DWORD WINAPI WlanDeleteProfile(HANDLE client, const GUID *interface_guid, PCWSTR name, PVOID reserved)
{
    return !interface_guid || !name || reserved ? ERROR_INVALID_PARAMETER : unavailable(client, ERROR_NOT_SUPPORTED);
}

DWORD WINAPI WlanConnect(HANDLE client, const GUID *interface_guid, PVOID parameters, PVOID reserved)
{
    return !interface_guid || !parameters || reserved ? ERROR_INVALID_PARAMETER : unavailable(client, ERROR_NOT_SUPPORTED);
}

DWORD WINAPI WlanDisconnect(HANDLE client, const GUID *interface_guid, PVOID reserved)
{
    return !interface_guid || reserved ? ERROR_INVALID_PARAMETER : unavailable(client, ERROR_NOT_SUPPORTED);
}

DWORD WINAPI WlanRegisterNotification(HANDLE client, DWORD sources, BOOL ignore_duplicates, PVOID callback, PVOID context,
                                      PVOID reserved, PDWORD previous_sources)
{
    if (reserved)
        return ERROR_INVALID_PARAMETER;
    DWORD status = validate_client(client);
    if (status)
        return status;
    if (sources & WLAN_NOTIFICATION_SOURCE_MSM)
        return ERROR_ACCESS_DENIED; /* no wiFiControl capability grant */
    if (sources != WLAN_NOTIFICATION_SOURCE_NONE)
        return ERROR_NOT_SUPPORTED;
    if (previous_sources)
        *previous_sources = WLAN_NOTIFICATION_SOURCE_NONE;
    return ERROR_SUCCESS;
}
