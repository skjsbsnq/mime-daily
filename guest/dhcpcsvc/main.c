/*
 * the dhcp client api. mime runs no dhcp client service: the host leases the addresses. calls check their arguments
 * like windows, look up the adapter they name, then find no service to ask, which is what windows gives while the
 * service is stopped. what iphlpapi asks about every adapter has an answer all the same, from the addresses the
 * network store tells: whether an adapter is configured by dhcp.
 */
#include <mime/win32/winbase.h>
#include <mime/win32/iphlpapi.h>
#include <mime/win32/rpc.h>
#include <mime/afd.h>

#ifndef RPC_S_SERVER_UNAVAILABLE
#define RPC_S_SERVER_UNAVAILABLE 1722L
#endif
#define ERROR_BUFFER_OVERFLOW_ 111L
#define ERROR_ARITHMETIC_RANGE 474L
#define DHCP_NDR_DATA_REP 0x00000010u
#define DHCP_RPC_AUTHN_WINNT 10
#define DHCP_RPC_AUTHN_DEFAULT_LOCAL 20
#define DHCP_RPC_QOS_IDENTITY_DYNAMIC 1

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved) { return TRUE; }

typedef struct {
    ULONG Flags;
    ULONG OptionId;
    BOOL IsVendor;
    LPBYTE Data;
    DWORD nBytesData;
} DHCPCAPI_PARAMS;

typedef struct {
    ULONG nParams;
    DHCPCAPI_PARAMS *Params;
} DHCPCAPI_PARAMS_ARRAY;

typedef struct {
    ULONG Flags;
    LPBYTE Data;
    ULONG nBytesData;
} DHCPCAPI_CLASSID;

/* a client or class id: a pointer and its length. */
typedef struct {
    LPBYTE Data;
    DWORD Length;
} DHCP_UID;

typedef struct {
    BYTE Type;
    DWORD Length;
    LPBYTE Data;
} DHCP_CLIENT_ID;

ULONG_PTR DhcpGlobalIsShuttingDown;
ULONG_PTR DhcpGlobalServiceSyncEvent;
ULONG_PTR DhcpGlobalTerminateEvent;

/* ------------------------------------------------------------------ adapters and the missing service */

typedef ULONG(WINAPI *CONVERT_GUID)(const GUID *, ULONG64 *);
typedef ULONG(WINAPI *CONVERT_NAME)(const WCHAR *, ULONG64 *);

static int hex_value(WCHAR c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* {xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx} */
static BOOL parse_guid(const WCHAR *s, GUID *guid)
{
    static const BYTE order[16] = {0, 2, 4, 6, 9, 11, 14, 16, 19, 21, 24, 26, 28, 30, 32, 34};
    BYTE bytes[16];
    if (lstrlenW(s) != 38 || s[0] != '{' || s[9] != '-' || s[14] != '-' || s[19] != '-' || s[24] != '-' || s[37] != '}')
        return FALSE;
    for (int i = 0; i < 16; i++) {
        int high = hex_value(s[1 + order[i]]), low = hex_value(s[2 + order[i]]);
        if (high < 0 || low < 0)
            return FALSE;
        bytes[i] = (BYTE)(high << 4 | low);
    }
    guid->Data1 = (ULONG)bytes[0] << 24 | (ULONG)bytes[1] << 16 | (ULONG)bytes[2] << 8 | bytes[3];
    guid->Data2 = (USHORT)(bytes[4] << 8 | bytes[5]);
    guid->Data3 = (USHORT)(bytes[6] << 8 | bytes[7]);
    memcpy(guid->Data4, bytes + 8, 8);
    return TRUE;
}

/* an adapter is named by its guid in braces or by its name, both end as the luid of the interface. */
static DWORD adapter_luid(const WCHAR *name, ULONG64 *luid)
{
    if (!name)
        return ERROR_INVALID_PARAMETER;
    HMODULE module = LoadLibraryW(L"iphlpapi.dll");
    if (!module)
        return GetLastError();
    DWORD error;
    if (name[0] == '{') {
        GUID guid;
        CONVERT_GUID convert = (CONVERT_GUID)GetProcAddress(module, "ConvertInterfaceGuidToLuid");
        error = !convert ? ERROR_PROC_NOT_FOUND : !parse_guid(name, &guid) ? ERROR_INVALID_PARAMETER : convert(&guid, luid);
    } else {
        CONVERT_NAME convert = (CONVERT_NAME)GetProcAddress(module, "ConvertInterfaceNameToLuidW");
        error = convert ? convert(name, luid) : ERROR_PROC_NOT_FOUND;
    }
    return error;
}

typedef RPC_STATUS(RPC_ENTRY *RPC_FROM_STR_W)(RPC_WSTR, RPC_BINDING_HANDLE *);
typedef RPC_STATUS(RPC_ENTRY *RPC_SET_AUTH_EX_W)(
  RPC_BINDING_HANDLE,
  RPC_WSTR,
  unsigned long,
  unsigned long,
  RPC_AUTH_IDENTITY_HANDLE,
  unsigned long,
  RPC_SECURITY_QOS *
);
typedef RPC_STATUS(RPC_ENTRY *RPC_BINDING_FREE_FN)(RPC_BINDING_HANDLE *);
typedef RPC_STATUS(RPC_ENTRY *I_RPC_BUF_FN)(RPC_MESSAGE *);

typedef struct {
  RPC_FROM_STR_W from_string;
  RPC_SET_AUTH_EX_W set_auth_ex;
  RPC_BINDING_FREE_FN free_binding;
  I_RPC_BUF_FN get_buffer;
  I_RPC_BUF_FN send_receive;
  I_RPC_BUF_FN free_buffer;
} DHCP_RPC_API;

static BOOL load_rpc_api(DHCP_RPC_API *api)
{
  HMODULE mod = GetModuleHandleW(L"rpcrt4.dll");
  if (!mod) {
    mod = LoadLibraryW(L"rpcrt4.dll");
  }

  if (!mod) {
    return FALSE;
  }

  api->from_string =
    (RPC_FROM_STR_W)(void *)GetProcAddress(mod, "RpcBindingFromStringBindingW");
  api->set_auth_ex =
    (RPC_SET_AUTH_EX_W)(void *)GetProcAddress(mod, "RpcBindingSetAuthInfoExW");
  api->free_binding =
    (RPC_BINDING_FREE_FN)(void *)GetProcAddress(mod, "RpcBindingFree");
  api->get_buffer =
    (I_RPC_BUF_FN)(void *)GetProcAddress(mod, "I_RpcGetBuffer");
  api->send_receive =
    (I_RPC_BUF_FN)(void *)GetProcAddress(mod, "I_RpcSendReceive");
  api->free_buffer =
    (I_RPC_BUF_FN)(void *)GetProcAddress(mod, "I_RpcFreeBuffer");

  return api->from_string && api->set_auth_ex && api->free_binding &&
         api->get_buffer && api->send_receive && api->free_buffer;
}

static RPC_CLIENT_INTERFACE g_dhcpv4_client_if = {
  sizeof(RPC_CLIENT_INTERFACE),
  {
    {
      0x3c4728c5, 0xf0ab, 0x448b,
      { 0xbd, 0xa1, 0x6c, 0xe0, 0x1e, 0xb0, 0xa6, 0xd5 },
    },
    { 1, 0 },
  },
  {
    {
      0x8A885D04, 0x1CEB, 0x11C9,
      { 0x9f, 0xe8, 0x08, 0x00, 0x2b, 0x10, 0x48, 0x60 },
    },
    { 2, 0 },
  },
  nullptr,
  0,
  nullptr,
  0,
  nullptr,
  0,
};

static DWORD dhcp_rpc_call(
  unsigned int proc_num,
  const BYTE *req,
  ULONG req_len,
  BYTE **reply_out,
  ULONG *reply_len
)
{
  if (reply_out) {
    *reply_out = nullptr;
  }

  if (reply_len) {
    *reply_len = 0;
  }

  DHCP_RPC_API api;
  if (!load_rpc_api(&api)) {
    return RPC_S_SERVER_UNAVAILABLE;
  }

  RPC_BINDING_HANDLE binding = nullptr;
  RPC_STATUS status = api.from_string(
    (RPC_WSTR)L"ncalrpc:[dhcpcsvc]", &binding
  );
  if (status != RPC_S_OK || !binding) {
    return RPC_S_SERVER_UNAVAILABLE;
  }

  /* Mime's local RPC pipe binds the caller's kernel-attested token to every message, so the connection
     level authenticates the caller; packet privacy is reserved for Mime's security authority endpoints. */
  status = api.set_auth_ex(
    binding, nullptr, RPC_C_AUTHN_LEVEL_CONNECT,
    DHCP_RPC_AUTHN_WINNT, nullptr, RPC_C_AUTHZ_NONE, nullptr
  );
  if (status != RPC_S_OK) {
    status = api.set_auth_ex(
      binding, nullptr, RPC_C_AUTHN_LEVEL_CONNECT,
      DHCP_RPC_AUTHN_DEFAULT_LOCAL, nullptr, RPC_C_AUTHZ_NONE, nullptr
    );
  }

  if (status != RPC_S_OK) {
    api.free_binding(&binding);
    return RPC_S_SERVER_UNAVAILABLE;
  }

  RPC_MESSAGE msg;
  memset(&msg, 0, sizeof(msg));
  msg.Handle = binding;
  msg.DataRepresentation = DHCP_NDR_DATA_REP;
  msg.BufferLength = req_len;
  msg.ProcNum = proc_num;
  msg.RpcInterfaceInformation = &g_dhcpv4_client_if;

  status = api.get_buffer(&msg);
  if (status != RPC_S_OK) {
    api.free_binding(&binding);
    return status;
  }

  if (req_len && req) {
    memcpy(msg.Buffer, req, req_len);
  }

  status = api.send_receive(&msg);
  if (status == RPC_S_OK && reply_out && reply_len && msg.BufferLength) {
    BYTE *copy = HeapAlloc(GetProcessHeap(), 0, msg.BufferLength);
    if (!copy) {
      status = ERROR_NOT_ENOUGH_MEMORY;
    }
    else {
      memcpy(copy, msg.Buffer, msg.BufferLength);
      *reply_out = copy;
      *reply_len = msg.BufferLength;
    }
  }

  if (msg.Buffer) {
    api.free_buffer(&msg);
  }

  api.free_binding(&binding);
  return status;
}

typedef struct {
  const BYTE *data;
  ULONG len;
  ULONG pos;
} NDR_READER;

static BOOL ndr_align(NDR_READER *r, ULONG mask)
{
  ULONG next = (r->pos + mask) & ~mask;
  if (next < r->pos || next > r->len) {
    return FALSE;
  }

  r->pos = next;
  return TRUE;
}

static BOOL ndr_bytes(NDR_READER *r, void *out, ULONG n)
{
  if (n > r->len - r->pos) {
    return FALSE;
  }

  if (out && n) {
    memcpy(out, r->data + r->pos, n);
  }

  r->pos += n;
  return TRUE;
}

static BOOL ndr_u8(NDR_READER *r, BYTE *out)
{
  return ndr_bytes(r, out, 1);
}

static BOOL ndr_u32(NDR_READER *r, ULONG *out)
{
  if (!ndr_align(r, 3)) {
    return FALSE;
  }

  return ndr_bytes(r, out, 4);
}

static DWORD rpc_luid_u32(unsigned int proc_num, ULONG64 luid, DWORD *out)
{
  BYTE req[16] = {};
  memcpy(req + 8, &luid, sizeof(luid));
  BYTE *reply = nullptr;
  ULONG reply_len = 0;
  DWORD st = dhcp_rpc_call(proc_num, req, sizeof(req), &reply, &reply_len);
  if (st != RPC_S_OK) {
    return st;
  }

  NDR_READER r = { reply, reply_len, 0 };
  ULONG val = 0;
  ULONG ret = RPC_S_SERVER_UNAVAILABLE;
  BOOL ok = ndr_u32(&r, &val) && ndr_u32(&r, &ret);
  HeapFree(GetProcessHeap(), 0, reply);
  if (!ok) {
    return RPC_S_SERVER_UNAVAILABLE;
  }

  if (out) {
    *out = val;
  }

  return ret;
}

static DWORD rpc_probe_service(ULONG64 luid, BOOL has_luid)
{
  if (has_luid) {
    DWORD dummy = 0;
    return rpc_luid_u32(4, luid, &dummy);
  }

  BYTE req[4] = {};
  BYTE *reply = nullptr;
  ULONG reply_len = 0;
  DWORD st = dhcp_rpc_call(16, req, sizeof(req), &reply, &reply_len);
  if (reply) {
    HeapFree(GetProcessHeap(), 0, reply);
  }

  return st == RPC_S_OK ? ERROR_SUCCESS : st;
}

static void signal_dhcp_event(void)
{
  HANDLE ev = OpenEventW(0x0002, FALSE, L"DHCPNEWIPADDRESS");
  if (ev) {
    SetEvent(ev);
    CloseHandle(ev);
  }
}

static DWORD ask_service(const WCHAR *adapter)
{
  ULONG64 luid = 0;
  DWORD error = adapter_luid(adapter, &luid);
  if (error) {
    return error;
  }

  return rpc_probe_service(luid, TRUE);
}

static DWORD ask_service_optional(const WCHAR *adapter)
{
  return adapter ? ask_service(adapter) : rpc_probe_service(0, FALSE);
}

/* ------------------------------------------------------------------ initialization and memory */

DWORD WINAPI DhcpCApiInitialize(LPDWORD version)
{
    if (version)
        *version = 2;
    return ERROR_SUCCESS;
}

void WINAPI DhcpCApiCleanup(void)
{
}

DWORD WINAPI DhcpEnableTracing(ULONG_PTR unused)
{
    return ERROR_CALL_NOT_IMPLEMENTED;
}

/* the memory is a pointer to the block, which is freed and cleared. */
BOOL WINAPI DhcpFreeMem(PVOID *block)
{
    BOOL freed = TRUE;
    if (*block) {
        freed = HeapFree(GetProcessHeap(), 0, *block);
        *block = nullptr;
    }
    return freed;
}

DWORD WINAPI DhcpFreeEnumeratedInterfaces(PVOID list)
{
    struct {
        DWORD count;
        HLOCAL interfaces;
    } *head = list;
    if (head->interfaces) {
        LocalFree(head->interfaces);
        head->interfaces = nullptr;
    }
    head->count = 0;
    return 0;
}

/* the cached data of each parameter is a heap block. */
void WINAPI DhcpFreeCachedParamsData(DHCPCAPI_PARAMS_ARRAY array)
{
    if (!array.Params)
        return;
    for (ULONG i = 0; i < array.nParams; i++) {
        if (array.Params[i].Data) {
            HeapFree(GetProcessHeap(), 0, array.Params[i].Data);
            array.Params[i].Data = nullptr;
        }
        array.Params[i].nBytesData = 0;
    }
}

/* the blocks inside a lease record are local memory, the record is 88 bytes in 32 bits and 120 in 64. */
#define LEASE_SIZE (sizeof(void *) == 8 ? 120 : 88)

static void free_lease_blocks(BYTE *lease)
{
    static const int offsets64[] = {48, 64, 96, 112};
    static const int offsets32[] = {44, 52, 76, 84};
    const int *offsets = sizeof(void *) == 8 ? offsets64 : offsets32;
    for (int i = 0; i < 4; i++) {
        HLOCAL *block = (HLOCAL *)(lease + offsets[i]);
        if (*block) {
            LocalFree(*block);
            *block = nullptr;
        }
    }
}

void WINAPI DhcpFreeLeaseInfo(BYTE *lease)
{
    free_lease_blocks(lease);
    memset(lease, 0, LEASE_SIZE);
}

void WINAPI DhcpFreeLeaseInfoArray(DWORD count, BYTE **array)
{
    if (!array || !*array || !count)
        return;
    for (DWORD i = 0; i < count; i++)
        free_lease_blocks(*array + (SIZE_T)i * LEASE_SIZE);
    HeapFree(GetProcessHeap(), 0, *array);
    *array = nullptr;
}

/* ------------------------------------------------------------------ calls that name an adapter */

DWORD WINAPI DhcpAcquireParameters(WCHAR *adapter)
{
  if (!adapter) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD error = ask_service(adapter);
  if (!error) {
    signal_dhcp_event();
  }

  return error;
}

DWORD WINAPI DhcpAcquireParametersByBroadcast(WCHAR *adapter)
{
  if (!adapter) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD error = ask_service(adapter);
  if (!error) {
    signal_dhcp_event();
  }

  return error;
}

DWORD WINAPI DhcpFallbackRefreshParams(WCHAR *adapter)
{
  return adapter ? ask_service(adapter) : ERROR_INVALID_PARAMETER;
}

DWORD WINAPI DhcpNotifyMediaReconnected(WCHAR *adapter)
{
  if (!adapter) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD error = ask_service(adapter);
  if (!error) {
    signal_dhcp_event();
  }

  return error;
}

DWORD WINAPI DhcpReleaseParameters(WCHAR *adapter)
{
  return adapter ? ask_service(adapter) : ERROR_INVALID_PARAMETER;
}

DWORD WINAPI DhcpStaticRefreshParams(WCHAR *adapter)
{
  return ask_service_optional(adapter);
}

DWORD WINAPI DhcpGetOriginalSubnetMask(WCHAR *adapter, DWORD *mask)
{
  if (!adapter || !mask) {
    return ERROR_INVALID_PARAMETER;
  }

  ULONG64 luid = 0;
  DWORD error = adapter_luid(adapter, &luid);
  if (error) {
    return error;
  }

  *mask = 0;
  return rpc_luid_u32(24, luid, mask);
}

DWORD WINAPI DhcpIsMeteredDetected(WCHAR *adapter, DWORD *metered)
{
  if (!adapter || !metered) {
    return ERROR_INVALID_PARAMETER;
  }

  ULONG64 luid = 0;
  DWORD error = adapter_luid(adapter, &luid);
  if (error) {
    return error;
  }

  *metered = 0;
  return rpc_luid_u32(4, luid, metered);
}

DWORD WINAPI Dhcpv4CheckServerAvailability(WCHAR *adapter, DWORD *available)
{
  if (!adapter || !available) {
    return ERROR_INVALID_PARAMETER;
  }

  ULONG64 luid = 0;
  DWORD error = adapter_luid(adapter, &luid);
  if (error) {
    return error;
  }

  *available = 0;
  return rpc_luid_u32(36, luid, available);
}

typedef DWORD(WINAPI *GET_IF_TABLE)(PMIB_IF_TABLE2 *);
typedef DWORD(WINAPI *GET_UNICAST_TABLE)(ADDRESS_FAMILY, PMIB_UNICASTIPADDRESS_TABLE *);
typedef void(WINAPI *FREE_TABLE)(PVOID);

/* the interfaces and ipv4 addresses of the machine. iphlpapi reads them from the network store and asks nothing here. */
static DWORD read_tables(PMIB_IF_TABLE2 *interfaces, PMIB_UNICASTIPADDRESS_TABLE *addresses, FREE_TABLE *free_table)
{
    *interfaces = nullptr;
    *addresses = nullptr;
    HMODULE module = LoadLibraryW(L"iphlpapi.dll");
    GET_IF_TABLE get_interfaces = module ? (GET_IF_TABLE)GetProcAddress(module, "GetIfTable2") : nullptr;
    GET_UNICAST_TABLE get_addresses =
        module ? (GET_UNICAST_TABLE)GetProcAddress(module, "GetUnicastIpAddressTable") : nullptr;
    *free_table = module ? (FREE_TABLE)GetProcAddress(module, "FreeMibTable") : nullptr;
    if (!get_interfaces || !get_addresses || !*free_table)
        return RPC_S_SERVER_UNAVAILABLE;
    DWORD error = get_interfaces(interfaces);
    if (!error)
        error = get_addresses(AF_INET, addresses);
    if (error && *interfaces) {
        (*free_table)(*interfaces);
        *interfaces = nullptr;
    }
    return error;
}

/*
 * an adapter is configured by dhcp when an ipv4 address of it came from a lease, or when a wired or wireless card has
 * no address yet, which is windows' default for one.
 */
static BOOL uses_dhcp(const MIB_IF_ROW2 *row, const MIB_UNICASTIPADDRESS_TABLE *addresses)
{
    BOOL any = FALSE;
    for (ULONG i = 0; i < addresses->NumEntries; i++) {
        const MIB_UNICASTIPADDRESS_ROW *a = &addresses->Table[i];
        if (a->InterfaceLuid.Value != row->InterfaceLuid.Value)
            continue;
        any = TRUE;
        if (a->PrefixOrigin == IpPrefixOriginDhcp)
            return TRUE;
    }
    return !any && row->InterfaceAndOperStatusFlags.HardwareInterface &&
           (row->Type == IF_TYPE_ETHERNET_CSMACD || row->Type == IF_TYPE_IEEE80211);
}

DWORD WINAPI DhcpIsEnabled(WCHAR *adapter, DWORD *enabled)
{
    if (!adapter || !enabled)
        return ERROR_INVALID_PARAMETER;
    ULONG64 luid;
    DWORD error = adapter_luid(adapter, &luid);
    if (error)
        return error;
    *enabled = 0;
    PMIB_IF_TABLE2 interfaces;
    PMIB_UNICASTIPADDRESS_TABLE addresses;
    FREE_TABLE free_table;
    if (read_tables(&interfaces, &addresses, &free_table))
        return ERROR_SUCCESS;
    for (ULONG i = 0; i < interfaces->NumEntries; i++)
        if (interfaces->Table[i].InterfaceLuid.Value == luid)
            *enabled = uses_dhcp(&interfaces->Table[i], addresses);
    free_table(addresses);
    free_table(interfaces);
    return ERROR_SUCCESS;
}

DWORD WINAPI DhcpEnableDhcp(WCHAR *adapter, DWORD enable)
{
    return ask_service(adapter);
}

DWORD WINAPI DhcpEnableDhcpAdvanced(WCHAR *adapter, DWORD a, DWORD b, DWORD c, DWORD d, DWORD e)
{
    return ask_service(adapter);
}

DWORD WINAPI Dhcpv4EnableDhcpEx(WCHAR *adapter)
{
    if (!adapter)
        return ERROR_INVALID_PARAMETER;
    DWORD enabled = 0;
    DWORD error = DhcpIsEnabled(adapter, &enabled);
    if (error || enabled)
        return error;
    return ask_service(adapter);
}

DWORD WINAPI DhcpGetClassId(WCHAR *adapter, DHCPCAPI_CLASSID *class_id)
{
    if (!adapter || !class_id || (class_id->Data == nullptr) != (class_id->nBytesData == 0))
        return ERROR_INVALID_PARAMETER;
    return ask_service(adapter);
}

DWORD WINAPI DhcpSetClassId(WCHAR *adapter, DHCPCAPI_CLASSID *class_id)
{
    if (!adapter)
        return ERROR_INVALID_PARAMETER;
    if (class_id) {
        if (class_id->Flags)
            return ERROR_INVALID_PARAMETER;
        if (class_id->nBytesData && class_id->Data && class_id->nBytesData > 0xFF)
            return ERROR_INVALID_PARAMETER;
    }
    return ask_service(adapter);
}

DWORD WINAPI DhcpGetClientId(WCHAR *adapter, DHCP_CLIENT_ID *client_id)
{
    if (!adapter || !client_id || (client_id->Data == nullptr) != (client_id->Length == 0))
        return ERROR_INVALID_PARAMETER;
    return ask_service(adapter);
}

DWORD WINAPI DhcpSetClientId(WCHAR *adapter, DHCP_CLIENT_ID *client_id)
{
    if (!adapter)
        return ERROR_INVALID_PARAMETER;
    if (client_id && client_id->Length && client_id->Data && client_id->Length > 0xFE)
        return ERROR_INVALID_PARAMETER;
    return ask_service(adapter);
}

DWORD WINAPI DhcpGetFallbackParams(WCHAR *adapter, PVOID params)
{
    return adapter && params ? ask_service(adapter) : ERROR_INVALID_PARAMETER;
}

DWORD WINAPI DhcpSetFallbackParams(WCHAR *adapter, PVOID params)
{
    return adapter && params ? ask_service(adapter) : ERROR_INVALID_PARAMETER;
}

DWORD WINAPI DhcpRetrieveOptionsViaInform(WCHAR *adapter, ULONG_PTR a, PVOID *options, ULONG_PTR b, ULONG_PTR c)
{
    if (!options)
        return ERROR_INVALID_PARAMETER;
    *options = nullptr;
    if (!adapter || b || c)
        return ERROR_INVALID_PARAMETER;
    return ask_service(adapter);
}

/* the services of an adapter by the class: no flags, the name of an adapter and a size that fits the buffer. */
DWORD WINAPI DhcpEnumClasses(DWORD reserved, WCHAR *adapter, DWORD *size, PVOID buffer)
{
    if (reserved || !adapter || !size)
        return ERROR_INVALID_PARAMETER;
    if (!buffer && *size)
        return ERROR_INVALID_DATA;
    return ask_service(adapter);
}

/* every interface but the loopback with its luid and whether dhcp configures it, 16 bytes each. */
DWORD WINAPI DhcpEnumInterfaces(PVOID list)
{
    if (!list)
        return ERROR_INVALID_PARAMETER;
    struct {
        DWORD count;
        HLOCAL interfaces;
    } *head = list;
    typedef struct {
        ULONG64 Luid;
        DWORD Enabled;
        DWORD Pad;
    } ENTRY;
    head->count = 0;
    head->interfaces = nullptr;
    PMIB_IF_TABLE2 interfaces;
    PMIB_UNICASTIPADDRESS_TABLE addresses;
    FREE_TABLE free_table;
    DWORD error = read_tables(&interfaces, &addresses, &free_table);
    if (error)
        return RPC_S_SERVER_UNAVAILABLE;
    ENTRY *entries = LocalAlloc(LMEM_ZEROINIT, (interfaces->NumEntries + 1) * sizeof(ENTRY));
    if (entries) {
        for (ULONG i = 0; i < interfaces->NumEntries; i++) {
            const MIB_IF_ROW2 *row = &interfaces->Table[i];
            if (row->Type == IF_TYPE_SOFTWARE_LOOPBACK)
                continue;
            entries[head->count].Luid = row->InterfaceLuid.Value;
            entries[head->count].Enabled = uses_dhcp(row, addresses);
            head->count++;
        }
        head->interfaces = entries;
    }
    free_table(addresses);
    free_table(interfaces);
    return entries ? ERROR_SUCCESS : ERROR_NOT_ENOUGH_MEMORY;
}

DWORD WINAPI DhcpGetDhcpServicedConnections(
  ULONG_PTR reserved,
  PVOID *connections,
  DWORD *count
)
{
  if (!count || !connections || reserved) {
    return ERROR_INVALID_PARAMETER;
  }

  *connections = nullptr;
  *count = 0;

  BYTE req[4] = {};
  BYTE *reply = nullptr;
  ULONG reply_len = 0;
  DWORD st = dhcp_rpc_call(30, req, sizeof(req), &reply, &reply_len);
  if (st != RPC_S_OK) {
    return st;
  }

  NDR_READER r = { reply, reply_len, 0 };
  ULONG list_ref = 0;
  if (!ndr_u32(&r, &list_ref)) {
    HeapFree(GetProcessHeap(), 0, reply);
    return RPC_S_SERVER_UNAVAILABLE;
  }

  WCHAR **out_list = nullptr;
  ULONG out_count = 0;
  BOOL ok = TRUE;
  if (list_ref) {
    ULONG max_count = 0;
    ok = ndr_u32(&r, &max_count) && max_count <= 256;
    ULONG *refs = ok && max_count
      ? HeapAlloc(GetProcessHeap(), 0, max_count * sizeof(ULONG))
      : nullptr;
    if (max_count && !refs) {
      ok = FALSE;
    }

    for (ULONG i = 0; ok && i < max_count; i++) {
      ok = ndr_u32(&r, &refs[i]);
    }

    if (ok && max_count) {
      out_list = HeapAlloc(
        GetProcessHeap(), HEAP_ZERO_MEMORY, max_count * sizeof(WCHAR *)
      );
      if (!out_list) {
        ok = FALSE;
      }
    }

    for (ULONG i = 0; ok && i < max_count; i++) {
      if (!refs[i]) {
        continue;
      }

      ULONG smax = 0, soff = 0, sact = 0;
      ok = ndr_u32(&r, &smax) && ndr_u32(&r, &soff) && ndr_u32(&r, &sact) &&
           sact <= 260;
      if (!ok) {
        break;
      }

      WCHAR *str = HeapAlloc(
        GetProcessHeap(), HEAP_ZERO_MEMORY, (sact + 1) * sizeof(WCHAR)
      );
      if (!str || !ndr_bytes(&r, str, sact * sizeof(WCHAR))) {
        if (str) {
          HeapFree(GetProcessHeap(), 0, str);
        }

        ok = FALSE;
        break;
      }

      str[sact] = 0;
      out_list[out_count++] = str;
    }

    if (refs) {
      HeapFree(GetProcessHeap(), 0, refs);
    }
  }

  ULONG srv_count = 0;
  ULONG ret = RPC_S_SERVER_UNAVAILABLE;
  if (ok) {
    ok = ndr_u32(&r, &srv_count) && ndr_u32(&r, &ret);
  }

  HeapFree(GetProcessHeap(), 0, reply);
  if (!ok || ret) {
    if (out_list) {
      for (ULONG i = 0; i < out_count; i++) {
        HeapFree(GetProcessHeap(), 0, out_list[i]);
      }

      HeapFree(GetProcessHeap(), 0, out_list);
    }

    return ok ? ret : RPC_S_SERVER_UNAVAILABLE;
  }

  *connections = out_list;
  *count = out_count;
  return ERROR_SUCCESS;
}

DWORD WINAPI DhcpGetNotificationStatus(ULONG_PTR handle, PVOID status)
{
    struct {
        PVOID list;
        DWORD count;
    } *out = status;
    if (!handle || !out || out->count || out->list)
        return ERROR_INVALID_PARAMETER;
    return RPC_S_SERVER_UNAVAILABLE;
}

DWORD WINAPI DhcpGetTraceArray(PVOID *trace)
{
    if (!trace || !*trace)
        return ERROR_INVALID_PARAMETER;
    return RPC_S_SERVER_UNAVAILABLE;
}

DWORD WINAPI DhcpRemoveDNSRegistrations(void)
{
  BYTE req[4] = {};
  BYTE *reply = nullptr;
  ULONG reply_len = 0;
  DWORD st = dhcp_rpc_call(11, req, sizeof(req), &reply, &reply_len);
  if (st != RPC_S_OK) {
    return st;
  }

  NDR_READER r = { reply, reply_len, 0 };
  ULONG ret = RPC_S_SERVER_UNAVAILABLE;
  BOOL ok = ndr_u32(&r, &ret);
  HeapFree(GetProcessHeap(), 0, reply);
  return ok ? ret : RPC_S_SERVER_UNAVAILABLE;
}

/* a pnp event about an adapter: nothing changed in the version that is asked for, or the class id did. */
DWORD WINAPI DhcpHandlePnPEvent(DWORD flags, DWORD version, WCHAR *adapter, DWORD *change, PVOID reserved)
{
    if (flags || version != 1 || reserved || !change)
        return ERROR_INVALID_PARAMETER;
    if (*change)
        return ERROR_NOT_SUPPORTED;
    return ask_service_optional(adapter);
}

DWORD WINAPI DhcpNotifyConfigChangeEx(WCHAR *server, WCHAR *adapter, BOOL new_address, DWORD index, DWORD address,
                                      DWORD mask, DWORD action, DWORD flags)
{
    if (server || !adapter)
        return ERROR_INVALID_PARAMETER;
    if (action || new_address)
        return ERROR_NOT_SUPPORTED;
    if (index == 0xFFFF && (!mask || !address))
        return ERROR_INVALID_PARAMETER;
    return ask_service(adapter);
}

DWORD WINAPI DhcpNotifyConfigChange(WCHAR *server, WCHAR *adapter, BOOL new_address, DWORD index, DWORD address,
                                    DWORD mask, DWORD action)
{
    return DhcpNotifyConfigChangeEx(server, adapter, new_address, index, address, mask, action, 3);
}

/* ------------------------------------------------------------------ leases */

/* the host's configuration, which tells the lease of each link. freed from the heap of the process. */
static MIME_AFD_CONFIG *read_config(void)
{
    static const WCHAR device[] = MIME_AFD_DEVICE;
    UNICODE_STRING name = {sizeof(device) - sizeof(WCHAR), sizeof(device), (PWSTR)device};
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &name, 0, nullptr, nullptr);
    IO_STATUS_BLOCK io;
    HANDLE afd;
    if (!NT_SUCCESS(NtCreateFile(&afd, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &oa, &io, nullptr, 0,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0)))
        return nullptr;
    MIME_AFD_CONFIG *config = nullptr;
    for (ULONG size = 65536; size <= 1u << 20 && !config; size *= 2) {
        MIME_AFD_CONFIG *c = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
        if (!c)
            break;
        NTSTATUS status = NtDeviceIoControlFile(afd, nullptr, nullptr, nullptr, &io, IOCTL_AFD_CONFIG, nullptr, 0, c, size);
        if (NT_SUCCESS(status) && io.Information >= sizeof(*c) && c->Size <= io.Information) {
            config = c;
        } else {
            HeapFree(GetProcessHeap(), 0, c);
            if (status != (NTSTATUS)0x80000005L)
                break;
        }
    }
    NtClose(afd);
    return config;
}

/*
 * the record of a lease: the address, its mask and the server as they go on the wire, the
 * seconds the lease lasts, the time it was taken in seconds since 1970, and the seconds to its renewal and to its
 * rebinding, half and seven eighths of it. the dns servers of the lease are a count and a block of addresses. the bytes
 * between are what Windows has for a leased ethernet adapter.
 */
typedef struct {
    UCHAR Address[4];
    UCHAR Mask[4];
    UCHAR Server[4];
    ULONG Lease;
    ULONG Obtained;
    ULONG Renewal;
    ULONG Rebinding;
} LEASE_HEAD;

#define LEASE_STATE (sizeof(void *) == 8 ? 32 : 28)
#define LEASE_STATE_COUNT (sizeof(void *) == 8 ? 40 : 36)
#define LEASE_KIND (sizeof(void *) == 8 ? 72 : 56)
#define LEASE_KIND_COUNT (sizeof(void *) == 8 ? 76 : 60)
#define LEASE_DNS_COUNT (sizeof(void *) == 8 ? 104 : 80)
#define LEASE_DNS (sizeof(void *) == 8 ? 112 : 84)

/* FALSE when the link of the adapter has no leased address or the host tells no lease for it. */
static BOOL fill_lease(const MIME_AFD_CONFIG *c, ULONG index, BYTE *lease)
{
    const MIME_AFD_LINK *links = (const MIME_AFD_LINK *)(c + 1);
    const MIME_AFD_LINK_ADDRESS *addresses = (const MIME_AFD_LINK_ADDRESS *)(links + c->Links);
    const MIME_AFD_LINK *link = nullptr;
    for (ULONG i = 0; i < c->Links && !link; i++)
        if (links[i].Index == index)
            link = &links[i];
    if (!link || !(link->DhcpServer[0] | link->DhcpServer[1] | link->DhcpServer[2] | link->DhcpServer[3]))
        return FALSE;
    const MIME_AFD_LINK_ADDRESS *leased = nullptr;
    for (ULONG i = 0; i < c->Addresses && !leased; i++)
        if (addresses[i].Index == index && addresses[i].Address.Family == AF_INET && (addresses[i].Flags & MIME_AFD_ADDR_DYNAMIC))
            leased = &addresses[i];
    if (!leased)
        return FALSE;
    LEASE_HEAD *head = (LEASE_HEAD *)lease;
    memcpy(head->Address, leased->Address.Data + 2, 4);
    ULONG mask = leased->Prefix ? 0xFFFFFFFFu << (32 - (leased->Prefix > 32 ? 32 : leased->Prefix)) : 0;
    head->Mask[0] = (UCHAR)(mask >> 24);
    head->Mask[1] = (UCHAR)(mask >> 16);
    head->Mask[2] = (UCHAR)(mask >> 8);
    head->Mask[3] = (UCHAR)mask;
    memcpy(head->Server, link->DhcpServer, 4);
    head->Lease = link->DhcpLease;
    head->Obtained = (ULONG)link->DhcpObtained;
    head->Renewal = link->DhcpLease / 2;
    head->Rebinding = (ULONG)((ULONG64)link->DhcpLease * 7 / 8);
    static const UCHAR state[4] = {0, 1, 1, 1}, kind[4] = {0, 1, 1, 0};
    memcpy(lease + LEASE_STATE, state, 4);
    *(ULONG *)(lease + LEASE_STATE_COUNT) = 1;
    memcpy(lease + LEASE_KIND, kind, 4);
    *(ULONG *)(lease + LEASE_KIND_COUNT) = 2;
    ULONG servers = 0;
    for (ULONG i = 0; i < c->Servers && i < MIME_AFD_MAX_DNS; i++)
        servers += c->Server[i].Family == AF_INET;
    UCHAR *dns = servers ? LocalAlloc(LMEM_ZEROINIT, servers * 4) : nullptr;
    if (dns) {
        ULONG at = 0;
        for (ULONG i = 0; i < c->Servers && i < MIME_AFD_MAX_DNS; i++)
            if (c->Server[i].Family == AF_INET)
                memcpy(dns + 4 * at++, c->Server[i].Data + 2, 4);
        *(ULONG *)(lease + LEASE_DNS_COUNT) = servers;
        *(HLOCAL *)(lease + LEASE_DNS) = dns;
    }
    return TRUE;
}

static DWORD adapter_index(const WCHAR *adapter, ULONG *index)
{
    ULONG64 luid;
    DWORD error = adapter_luid(adapter, &luid);
    if (error)
        return error;
    typedef ULONG(WINAPI * TO_INDEX)(const ULONG64 *, ULONG *);
    HMODULE module = LoadLibraryW(L"iphlpapi.dll");
    TO_INDEX convert = module ? (TO_INDEX)GetProcAddress(module, "ConvertInterfaceLuidToIndex") : nullptr;
    return convert ? convert(&luid, index) : ERROR_PROC_NOT_FOUND;
}

static DWORD rpc_query_lease(
  ULONG64 luid,
  BYTE *lease,
  DWORD *flags_out,
  char *domain_out,
  SIZE_T domain_cap
)
{
  BYTE req[16] = {};
  memcpy(req + 8, &luid, sizeof(luid));
  BYTE *reply = nullptr;
  ULONG reply_len = 0;
  DWORD st = dhcp_rpc_call(17, req, sizeof(req), &reply, &reply_len);
  if (st != RPC_S_OK) {
    return st;
  }

  NDR_READER r = { reply, reply_len, 0 };
  LEASE_HEAD head = {};
  BYTE state[4] = {};
  ULONG state_flags = 0;
  BYTE state_count = 0;
  ULONG class_len = 0, class_ref = 0;
  ULONG srv_count = 0, srv_ref = 0;
  BYTE kind[3] = {};
  ULONG kind_count = 0, opts_res = 0;
  BYTE opts_flag = 0;
  ULONG dom_len = 0, dom_ref = 0;
  ULONG dns_count = 0, dns_ref = 0;

  BOOL ok = ndr_align(&r, 3) &&
            ndr_bytes(&r, &head, sizeof(head)) &&
            ndr_bytes(&r, state, 4) &&
            ndr_u32(&r, &state_flags) &&
            ndr_u8(&r, &state_count) &&
            ndr_u32(&r, &class_len) &&
            ndr_u32(&r, &class_ref) &&
            ndr_u32(&r, &srv_count) &&
            ndr_u32(&r, &srv_ref) &&
            ndr_bytes(&r, kind, 3) &&
            ndr_u32(&r, &kind_count) &&
            ndr_u32(&r, &opts_res) &&
            ndr_u8(&r, &opts_flag) &&
            ndr_u32(&r, &dom_len) &&
            ndr_u32(&r, &dom_ref) &&
            ndr_u32(&r, &dns_count) &&
            ndr_u32(&r, &dns_ref);

  if (ok && class_ref) {
    ULONG n = 0;
    ok = ndr_u32(&r, &n) && ndr_bytes(&r, nullptr, n);
  }

  if (ok && srv_ref) {
    ULONG n = 0;
    ok = ndr_u32(&r, &n) && n <= 64 && ndr_bytes(&r, nullptr, n * 4);
  }

  if (ok && dom_ref) {
    ULONG n = 0;
    ok = ndr_u32(&r, &n) && n <= 512;
    if (ok) {
      if (domain_out && domain_cap) {
        ULONG copy = n < domain_cap - 1 ? n : (ULONG)(domain_cap - 1);
        ok = ndr_bytes(&r, domain_out, copy) &&
             ndr_bytes(&r, nullptr, n - copy);
        if (ok) {
          domain_out[copy] = 0;
        }
      }
      else {
        ok = ndr_bytes(&r, nullptr, n);
      }
    }
  }

  UCHAR *dns = nullptr;
  ULONG dns_got = 0;
  if (ok && dns_ref) {
    ULONG n = 0;
    ok = ndr_u32(&r, &n) && n <= 64;
    if (ok && n) {
      dns = LocalAlloc(LMEM_ZEROINIT, n * 4);
      if (!dns) {
        ok = FALSE;
      }
      else {
        ok = ndr_bytes(&r, dns, n * 4);
        dns_got = n;
      }
    }
  }

  ULONG flags = 0;
  ULONG ret = RPC_S_SERVER_UNAVAILABLE;
  if (ok) {
    ok = ndr_u32(&r, &flags) && ndr_u32(&r, &ret);
  }

  HeapFree(GetProcessHeap(), 0, reply);
  if (!ok || ret) {
    if (dns) {
      LocalFree(dns);
    }

    return ok ? ret : RPC_S_SERVER_UNAVAILABLE;
  }

  if (lease) {
    memcpy(lease, &head, sizeof(head));
    memcpy(lease + LEASE_STATE, state, 4);
    *(ULONG *)(lease + LEASE_STATE_COUNT) = state_count;
    memcpy(lease + LEASE_KIND, kind, 3);
    *(ULONG *)(lease + LEASE_KIND_COUNT) = kind_count;
    if (dns && dns_got) {
      *(ULONG *)(lease + LEASE_DNS_COUNT) = dns_got;
      *(HLOCAL *)(lease + LEASE_DNS) = dns;
      dns = nullptr;
    }
  }

  if (dns) {
    LocalFree(dns);
  }

  if (flags_out) {
    *flags_out = flags;
  }

  return ERROR_SUCCESS;
}

DWORD WINAPI DhcpQueryLeaseInfo(WCHAR *adapter, BYTE *lease)
{
  if (!lease) {
    return ERROR_INVALID_PARAMETER;
  }

  memset(lease, 0, LEASE_SIZE);
  if (!adapter) {
    return ERROR_INVALID_PARAMETER;
  }

  ULONG64 luid = 0;
  DWORD error = adapter_luid(adapter, &luid);
  if (error) {
    return error;
  }

  error = rpc_query_lease(luid, lease, nullptr, nullptr, 0);
  if (error != RPC_S_SERVER_UNAVAILABLE) {
    return error;
  }

  ULONG index = 0;
  error = adapter_index(adapter, &index);
  if (error) {
    return error;
  }

  MIME_AFD_CONFIG *c = read_config();
  BOOL filled = c && fill_lease(c, index, lease);
  if (c) {
    HeapFree(GetProcessHeap(), 0, c);
  }

  return filled ? ERROR_SUCCESS : RPC_S_SERVER_UNAVAILABLE;
}

DWORD WINAPI DhcpQueryLeaseInfoEx(WCHAR *adapter, BYTE *lease, DWORD *flags)
{
  if (lease) {
    memset(lease, 0, LEASE_SIZE);
  }

  if (flags) {
    *flags = 0;
  }

  if (!adapter || !lease || !flags) {
    return ERROR_INVALID_PARAMETER;
  }

  ULONG64 luid = 0;
  DWORD error = adapter_luid(adapter, &luid);
  if (error) {
    return error;
  }

  error = rpc_query_lease(luid, lease, flags, nullptr, 0);
  if (error != RPC_S_SERVER_UNAVAILABLE) {
    return error;
  }

  return DhcpQueryLeaseInfo(adapter, lease);
}

/* a record for each adapter in the order given, zeros for one without a lease. */
DWORD WINAPI DhcpQueryLeaseInfoArray(WCHAR **adapters, DWORD count, BYTE **leases)
{
    *leases = nullptr;
    if (!adapters || !count)
        return ERROR_INVALID_PARAMETER;
    ULONG *indexes = HeapAlloc(GetProcessHeap(), 0, count * sizeof(ULONG));
    if (!indexes)
        return ERROR_NOT_ENOUGH_MEMORY;
    DWORD error = ERROR_SUCCESS;
    for (DWORD i = 0; i < count && !error; i++)
        error = adapter_index(adapters[i], &indexes[i]);
    MIME_AFD_CONFIG *c = error ? nullptr : read_config();
    BYTE *array = c ? HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)count * LEASE_SIZE) : nullptr;
    BOOL any = FALSE;
    for (DWORD i = 0; array && i < count; i++)
        any |= fill_lease(c, indexes[i], array + (SIZE_T)i * LEASE_SIZE);
    if (c)
        HeapFree(GetProcessHeap(), 0, c);
    HeapFree(GetProcessHeap(), 0, indexes);
    if (error)
        return error;
    if (!any) {
        if (array)
            HeapFree(GetProcessHeap(), 0, array);
        return RPC_S_SERVER_UNAVAILABLE;
    }
    *leases = array;
    return ERROR_SUCCESS;
}

/* the client id and class id of a lease request are copied into buffers of 254 and 255 bytes. */
static DWORD lease_request(const DHCP_UID *client, const void *class_id, DWORD class_length)
{
    if (!client || !client->Data || !client->Length)
        return ERROR_INVALID_PARAMETER;
    if (client->Length > 0xFE)
        return ERROR_ARITHMETIC_RANGE;
    return RPC_S_SERVER_UNAVAILABLE;
}

DWORD WINAPI DhcpLeaseIpAddressEx(ULONG_PTR a, DHCP_UID *client, ULONG_PTR b, ULONG_PTR c, PVOID *lease, ULONG_PTR d,
                                  const void *class_id, DWORD class_length)
{
    if ((class_id == nullptr) != (class_length == 0))
        return ERROR_INVALID_PARAMETER;
    if (class_length > 0xFF)
        return ERROR_INVALID_PARAMETER;
    if (!lease)
        return ERROR_INVALID_PARAMETER;
    return lease_request(client, class_id, class_length);
}

DWORD WINAPI DhcpLeaseIpAddress(ULONG_PTR a, DHCP_UID *client, ULONG_PTR b, ULONG_PTR c, PVOID *lease, ULONG_PTR d)
{
    return DhcpLeaseIpAddressEx(a, client, b, c, lease, d, "RRAS.Microsoft", 14);
}

DWORD WINAPI DhcpReleaseIpAddressLeaseEx(ULONG_PTR a, DHCP_UID *client, const void *class_id, DWORD class_length)
{
    if ((class_id == nullptr) != (class_length == 0) || !client)
        return ERROR_INVALID_PARAMETER;
    if (class_id && class_length > 0xFF)
        return ERROR_ARITHMETIC_RANGE;
    return lease_request(client, class_id, class_length);
}

DWORD WINAPI DhcpReleaseIpAddressLease(ULONG_PTR a, DHCP_UID *client)
{
    return DhcpReleaseIpAddressLeaseEx(a, client, "RRAS.Microsoft", 14);
}

DWORD WINAPI DhcpRenewIpAddressLeaseEx(ULONG_PTR a, DHCP_UID *client, ULONG_PTR b, ULONG_PTR c, const void *class_id,
                                       DWORD class_length)
{
    if ((class_id == nullptr) != (class_length == 0) || !client)
        return ERROR_INVALID_PARAMETER;
    if (class_length > 0xFF)
        return ERROR_INVALID_PARAMETER;
    return lease_request(client, class_id, class_length);
}

DWORD WINAPI DhcpRenewIpAddressLease(ULONG_PTR a, DHCP_UID *client, ULONG_PTR b, ULONG_PTR c)
{
    return DhcpRenewIpAddressLeaseEx(a, client, b, c, "RRAS.Microsoft", 14);
}

/* ------------------------------------------------------------------ options and parameters */

DWORD WINAPI DhcpRequestCachedParams(DWORD reserved, WCHAR *adapter, DHCPCAPI_CLASSID *class_id,
                                     DHCPCAPI_PARAMS_ARRAY params)
{
    if (reserved || !params.nParams || !params.Params)
        return ERROR_INVALID_PARAMETER;
    if (class_id && (class_id->Flags || !class_id->Data || !class_id->nBytesData))
        return ERROR_INVALID_PARAMETER;
    for (ULONG i = 0; i < params.nParams; i++) {
        if (params.Params[i].nBytesData || params.Params[i].Data || params.Params[i].Flags)
            return ERROR_INVALID_PARAMETER;
    }
    return ask_service(adapter);
}

DWORD WINAPI DhcpRequestOptions(WCHAR *adapter, PVOID options, DWORD count, PVOID *values, DWORD *values_size,
                                PVOID *kinds, DWORD *kinds_count)
{
    if (!adapter || !options || !count || !kinds || !kinds_count || !values || !values_size)
        return ERROR_INVALID_PARAMETER;
    if (count >= 0xFF)
        return 1450;
    *values_size = 0;
    *kinds_count = 0;
    *values = nullptr;
    *kinds = nullptr;
    return ask_service(adapter);
}

static void write_be32(BYTE out[4], ULONG v)
{
  out[0] = (BYTE)(v >> 24);
  out[1] = (BYTE)(v >> 16);
  out[2] = (BYTE)(v >> 8);
  out[3] = (BYTE)v;
}

DWORD WINAPI DhcpRequestParams(
  DWORD flags,
  LPVOID reserved,
  LPWSTR adapter,
  DHCPCAPI_CLASSID *class_id,
  DHCPCAPI_PARAMS_ARRAY send,
  DHCPCAPI_PARAMS_ARRAY receive,
  LPBYTE buffer,
  LPDWORD size,
  LPWSTR request_id
)
{
  if (!adapter || !size || !(flags & 3) || (flags & ~3u) || reserved ||
      !receive.nParams || (!buffer && *size)) {
    return ERROR_INVALID_PARAMETER;
  }

  if (class_id &&
      (class_id->Flags || !class_id->Data || !class_id->nBytesData)) {
    return ERROR_INVALID_PARAMETER;
  }

  if (!receive.Params || (!send.Params && send.nParams)) {
    return ERROR_INVALID_PARAMETER;
  }

  if (!(flags & 2)) {
    return ERROR_SUCCESS;
  }

  for (ULONG i = 0; i < receive.nParams; i++) {
    if (receive.Params[i].nBytesData || receive.Params[i].Data) {
      return ERROR_INVALID_PARAMETER;
    }
  }

  ULONG64 luid = 0;
  DWORD error = adapter_luid(adapter, &luid);
  if (error) {
    return error;
  }

  BYTE lease[128] = {};
  char domain[256] = {};
  error = rpc_query_lease(luid, lease, nullptr, domain, sizeof(domain));
  if (error == RPC_S_SERVER_UNAVAILABLE) {
    return error;
  }

  if (error) {
    DWORD probe = rpc_probe_service(luid, TRUE);
    if (probe) {
      return probe;
    }

    *size = 0;
    return ERROR_SUCCESS;
  }

  ULONG index = 0;
  adapter_index(adapter, &index);
  MIME_AFD_CONFIG *cfg = read_config();
  BYTE gateway[4] = {};
  BOOL has_gw = FALSE;
  if (cfg) {
    const MIME_AFD_LINK *links = (const MIME_AFD_LINK *)(cfg + 1);
    const MIME_AFD_LINK_ADDRESS *addrs =
      (const MIME_AFD_LINK_ADDRESS *)(links + cfg->Links);
    const MIME_AFD_ROUTE *routes =
      (const MIME_AFD_ROUTE *)(addrs + cfg->Addresses);
    for (ULONG i = 0; i < cfg->Routes; i++) {
      if (routes[i].Index == index && routes[i].Destination.Family == AF_INET &&
          !routes[i].Prefix) {
        const BYTE *gw = routes[i].Gateway.Data + 2;
        if (gw[0] | gw[1] | gw[2] | gw[3]) {
          memcpy(gateway, gw, 4);
          has_gw = TRUE;
          break;
        }
      }
    }

    if (!domain[0] && cfg->Domain[0]) {
      SIZE_T n = strlen(cfg->Domain);
      if (n >= sizeof(domain)) {
        n = sizeof(domain) - 1;
      }

      memcpy(domain, cfg->Domain, n);
      domain[n] = 0;
    }
  }

  const LEASE_HEAD *head = (const LEASE_HEAD *)lease;
  ULONG dns_count = *(const ULONG *)(lease + LEASE_DNS_COUNT);
  const BYTE *dns_ptr = *(const BYTE *const *)(lease + LEASE_DNS);

  DWORD needed = 0;
  for (ULONG i = 0; i < receive.nParams; i++) {
    if (receive.Params[i].IsVendor) {
      continue;
    }

    switch (receive.Params[i].OptionId) {
      case 1:
      case 51:
      case 54:
      case 58:
      case 59:
        needed += 4;
        break;
      case 3:
        if (has_gw) {
          needed += 4;
        }
        break;
      case 6:
        if (dns_ptr && dns_count) {
          needed += dns_count * 4;
        }
        break;
      case 15:
        if (domain[0]) {
          needed += (DWORD)strlen(domain);
        }
        break;
    }
  }

  if (*size < needed) {
    *size = needed;
    if (cfg) {
      HeapFree(GetProcessHeap(), 0, cfg);
    }

    DhcpFreeLeaseInfo(lease);
    return ERROR_MORE_DATA;
  }

  DWORD used = 0;
  for (ULONG i = 0; i < receive.nParams; i++) {
    if (receive.Params[i].IsVendor) {
      continue;
    }

    BYTE tmp[4];
    const BYTE *src = nullptr;
    DWORD len = 0;
    switch (receive.Params[i].OptionId) {
      case 1:
        src = head->Mask;
        len = 4;
        break;
      case 3:
        if (has_gw) {
          src = gateway;
          len = 4;
        }
        break;
      case 6:
        if (dns_ptr && dns_count) {
          src = dns_ptr;
          len = dns_count * 4;
        }
        break;
      case 15:
        if (domain[0]) {
          src = (const BYTE *)domain;
          len = (DWORD)strlen(domain);
        }
        break;
      case 51:
        write_be32(tmp, head->Lease);
        src = tmp;
        len = 4;
        break;
      case 54:
        src = head->Server;
        len = 4;
        break;
      case 58:
        write_be32(tmp, head->Renewal);
        src = tmp;
        len = 4;
        break;
      case 59:
        write_be32(tmp, head->Rebinding);
        src = tmp;
        len = 4;
        break;
    }

    if (src && len) {
      memcpy(buffer + used, src, len);
      receive.Params[i].Data = buffer + used;
      receive.Params[i].nBytesData = len;
      used += len;
    }
  }

  *size = used;
  if (cfg) {
    HeapFree(GetProcessHeap(), 0, cfg);
  }

  DhcpFreeLeaseInfo(lease);
  return ERROR_SUCCESS;
}

/* the request ids the persistent requests were kept under are keys of the registry. */
DWORD WINAPI DhcpDelPersistentRequestParams(WCHAR *adapter, WCHAR *request_id)
{
    if (!request_id || lstrlenW(request_id) >= 256)
        return ERROR_BUFFER_OVERFLOW_;
    HMODULE module = LoadLibraryW(L"advapi32.dll");
    typedef LONG(WINAPI * OPEN)(HKEY, const WCHAR *, DWORD, DWORD, HKEY *);
    typedef LONG(WINAPI * DELETE_TREE)(HKEY, const WCHAR *);
    typedef LONG(WINAPI * QUERY)(HKEY, const WCHAR *, DWORD *, DWORD *, BYTE *, DWORD *);
    typedef LONG(WINAPI * CLOSE)(HKEY);
    OPEN open = module ? (OPEN)GetProcAddress(module, "RegOpenKeyExW") : nullptr;
    DELETE_TREE delete_tree = module ? (DELETE_TREE)GetProcAddress(module, "RegDeleteTreeW") : nullptr;
    QUERY query = module ? (QUERY)GetProcAddress(module, "RegQueryValueExW") : nullptr;
    CLOSE close = module ? (CLOSE)GetProcAddress(module, "RegCloseKey") : nullptr;
    if (!open || !delete_tree || !query || !close)
        return ERROR_PROC_NOT_FOUND;
    HKEY key;
    LONG error = open(HKEY_LOCAL_MACHINE, L"System\\CurrentControlSet\\Services\\Dhcp\\Parameters\\Options", 0, 0xF, &key);
    if (error)
        return error;
    delete_tree(key, request_id);
    DWORD type, size = 0;
    error = query(key, L"DhcpOptionLocationList", nullptr, &type, nullptr, &size);
    close(key);
    return error ? ERROR_FILE_NOT_FOUND : ERROR_SUCCESS;
}

DWORD WINAPI DhcpUndoRequestParams(DWORD flags, LPVOID reserved, LPWSTR adapter, LPWSTR request_id)
{
    if (flags || reserved || !request_id)
        return ERROR_INVALID_PARAMETER;
    return DhcpDelPersistentRequestParams(adapter, request_id);
}

/* the option numbers a request names are kept as counts of the two kinds, plain and vendor. */
static DWORD check_option_array(DHCPCAPI_PARAMS_ARRAY array)
{
    for (ULONG i = 0; i < array.nParams; i++) {
        if (array.Params[i].nBytesData > 0xFF || (array.Params[i].nBytesData && !array.Params[i].Data))
            return ERROR_INVALID_PARAMETER;
    }
    return ERROR_SUCCESS;
}

DWORD WINAPI DhcpPersistentRequestParams(WCHAR *adapter, LPBYTE class_data, DWORD class_length,
                                         DHCPCAPI_PARAMS *params, DWORD count, ULONG_PTR a, WCHAR *request_id)
{
    if ((class_data == nullptr) != (class_length == 0) || (params == nullptr) != (count == 0) || !adapter)
        return ERROR_INVALID_PARAMETER;
    DWORD plain = 0, vendor = 0, plain_length = 0, vendor_length = 0;
    DHCPCAPI_PARAMS_ARRAY array = {count, params};
    if (check_option_array(array))
        return ERROR_INVALID_PARAMETER;
    for (DWORD i = 0; i < count; i++) {
        if (params[i].OptionId == 55 && !params[i].IsVendor) {
            plain_length = params[i].nBytesData;
            plain++;
        }
        if (params[i].OptionId == 0 && params[i].IsVendor) {
            vendor_length = params[i].nBytesData;
            vendor++;
        }
    }
    if ((!plain && !vendor) || plain > 1 || vendor > 1)
        return ERROR_INVALID_PARAMETER;
    /* with nothing to ask the service only the registry copy is left to make. */
    if (!plain_length && !vendor_length)
        return ERROR_SUCCESS;
    return ask_service(adapter);
}

DWORD WINAPI DhcpSetMSFTVendorSpecificOptions(DWORD kind, WCHAR *adapter, DHCPCAPI_CLASSID *class_id,
                                              DHCPCAPI_PARAMS_ARRAY *array, ULONG_PTR a, ULONG_PTR b)
{
    if (!adapter || kind - 1 > 2 || (class_id && (class_id->Flags || !class_id->Data || !class_id->nBytesData)) ||
        !((array->nParams && array->Params) || kind == 2))
        return ERROR_INVALID_PARAMETER;
    DHCPCAPI_PARAMS_ARRAY params = *array;
    DWORD error = adapter_luid(adapter, &(ULONG64){0});
    if (error)
        return error;
    if (kind == 1) {
        for (ULONG i = 0; i < params.nParams; i++) {
            if (!params.Params[i].nBytesData || !params.Params[i].Data)
                return ERROR_INVALID_PARAMETER;
        }
    }
    return RPC_S_SERVER_UNAVAILABLE;
}

/* ------------------------------------------------------------------ notifications */

DWORD WINAPI DhcpRegisterParamChange(DWORD flags, LPVOID reserved, LPWSTR adapter, DHCPCAPI_CLASSID *class_id,
                                     DHCPCAPI_PARAMS_ARRAY params, LPVOID handle)
{
    if (flags != 1 || reserved || !adapter || !params.nParams || !handle)
        return ERROR_INVALID_PARAMETER;
    DWORD plain = 0, vendor = 0;
    for (ULONG i = 0; i < params.nParams; i++) {
        if (plain >= 0x100 || vendor >= 0x100)
            return ERROR_INVALID_PARAMETER;
        if (params.Params[i].IsVendor)
            vendor++;
        else
            plain++;
    }
    *(PVOID *)handle = nullptr;
    if (class_id && (class_id->Data == nullptr) != (class_id->nBytesData == 0))
        return ERROR_INVALID_PARAMETER;
    return ask_service(adapter);
}

/* nothing was registered with the service, so it is the service that is asked to forget it. */
DWORD WINAPI DhcpDeRegisterParamChange(DWORD flags, LPVOID reserved, LPVOID event)
{
    return RPC_S_SERVER_UNAVAILABLE;
}

DWORD WINAPI DhcpDeRegisterOptions(HANDLE handle)
{
    return RPC_S_SERVER_UNAVAILABLE;
}

DWORD WINAPI DhcpRegisterOptions(WCHAR *adapter, BYTE *options, DWORD count, PVOID *handle)
{
    if (!handle)
        return ERROR_INVALID_PARAMETER;
    *handle = nullptr;
    if (options == nullptr && count)
        return ERROR_INVALID_PARAMETER;
    if (!count)
        return ERROR_INVALID_PARAMETER;
    return ask_service_optional(adapter);
}

DWORD WINAPI DhcpRegisterConnectionStateNotification(DWORD flags, PVOID *event, PVOID *name)
{
    if (!event || !name || !(flags & 0xF))
        return ERROR_INVALID_PARAMETER;
    return RPC_S_SERVER_UNAVAILABLE;
}

DWORD WINAPI DhcpDeRegisterConnectionStateNotification(DWORD flags, PVOID handle)
{
    if (!handle || !(flags & 0xF))
        return ERROR_INVALID_PARAMETER;
    return RPC_S_SERVER_UNAVAILABLE;
}

/* the event the client sets when an address changes is made here when no one has made it. */
HANDLE WINAPI DhcpOpenGlobalEvent(void)
{
    HANDLE event = OpenEventW(0x100002, FALSE, L"DHCPNEWIPADDRESS");
    if (event)
        return event;
    HMODULE module = LoadLibraryW(L"advapi32.dll");
    typedef BOOL(WINAPI * INIT_ACL)(PVOID, DWORD, DWORD);
    typedef BOOL(WINAPI * ADD_ACE)(PVOID, DWORD, DWORD, PVOID);
    typedef BOOL(WINAPI * INIT_SD)(PVOID, DWORD);
    typedef BOOL(WINAPI * SET_DACL)(PVOID, BOOL, PVOID, BOOL);
    INIT_ACL init_acl = module ? (INIT_ACL)GetProcAddress(module, "InitializeAcl") : nullptr;
    ADD_ACE add_ace = module ? (ADD_ACE)GetProcAddress(module, "AddAccessAllowedAce") : nullptr;
    INIT_SD init_sd = module ? (INIT_SD)GetProcAddress(module, "InitializeSecurityDescriptor") : nullptr;
    SET_DACL set_dacl = module ? (SET_DACL)GetProcAddress(module, "SetSecurityDescriptorDacl") : nullptr;
    if (!init_acl || !add_ace || !init_sd || !set_dacl) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return nullptr;
    }
    /* everyone: the world authority with one sub authority of zero. */
    BYTE sid[12] = {1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0};
    BYTE acl[64], descriptor[40];
    SECURITY_ATTRIBUTES attributes = {sizeof(attributes), descriptor, FALSE};
    if (!init_acl(acl, sizeof(acl), 2) || !add_ace(acl, 2, 0x100002, sid) || !init_sd(descriptor, 1) ||
        !set_dacl(descriptor, TRUE, acl, FALSE))
        return nullptr;
    return CreateEventW(&attributes, TRUE, FALSE, L"DHCPNEWIPADDRESS");
}

/* the generated duid of the dhcpv6 client is removed so the next one is made again. */
DWORD WINAPI DhcpClient_Generalize(void)
{
    HMODULE module = LoadLibraryW(L"advapi32.dll");
    typedef LONG(WINAPI * OPEN)(HKEY, const WCHAR *, DWORD, DWORD, HKEY *);
    typedef LONG(WINAPI * DELETE_VALUE)(HKEY, const WCHAR *);
    typedef LONG(WINAPI * CLOSE)(HKEY);
    OPEN open = module ? (OPEN)GetProcAddress(module, "RegOpenKeyExW") : nullptr;
    DELETE_VALUE delete_value = module ? (DELETE_VALUE)GetProcAddress(module, "RegDeleteValueW") : nullptr;
    CLOSE close = module ? (CLOSE)GetProcAddress(module, "RegCloseKey") : nullptr;
    HKEY key;
    if (open && delete_value && close &&
        !open(HKEY_LOCAL_MACHINE, L"System\\CurrentControlSet\\Services\\Tcpip6\\Parameters", 0, 0xF003F, &key)) {
        delete_value(key, L"Dhcpv6DUID");
        close(key);
    }
    return ERROR_SUCCESS;
}

/* ------------------------------------------------------------------ multicast address allocation */

typedef struct {
    LPBYTE ClientUID;
    DWORD ClientUIDLength;
} MCAST_CLIENT_UID;

void WINAPI McastApiCleanup(void)
{
  BYTE req[4] = {};
  dhcp_rpc_call(38, req, sizeof(req), nullptr, nullptr);
}

DWORD WINAPI McastApiStartup(PDWORD version)
{
    return version ? RPC_S_SERVER_UNAVAILABLE : ERROR_INVALID_PARAMETER;
}

DWORD WINAPI McastEnumerateScopes(DWORD family, BOOL requery, PVOID scopes, PDWORD scopes_length, PDWORD scope_count)
{
    if (scope_count)
        *scope_count = 0;
    if (!scopes_length || (scopes && !scope_count) || (!requery && !scopes))
        return ERROR_INVALID_PARAMETER;
    return RPC_S_SERVER_UNAVAILABLE;
}

DWORD WINAPI McastGenUID(MCAST_CLIENT_UID *id)
{
    if (!id || !id->ClientUID || !id->ClientUIDLength)
        return ERROR_INVALID_PARAMETER;
    return RPC_S_SERVER_UNAVAILABLE;
}

DWORD WINAPI McastReleaseAddress(DWORD family, MCAST_CLIENT_UID *id, PVOID request)
{
    if (!id || !request || !id->ClientUID || !id->ClientUIDLength)
        return ERROR_INVALID_PARAMETER;
    return RPC_S_SERVER_UNAVAILABLE;
}

DWORD WINAPI McastRenewAddress(DWORD family, MCAST_CLIENT_UID *id, PVOID request, PVOID response)
{
    if (!id || !request || !id->ClientUID || !id->ClientUIDLength)
        return ERROR_INVALID_PARAMETER;
    return RPC_S_SERVER_UNAVAILABLE;
}

DWORD WINAPI McastRequestAddress(DWORD family, MCAST_CLIENT_UID *id, PVOID scope, PVOID request, PVOID response)
{
    if (!id || !request || !scope || !id->ClientUID || !id->ClientUIDLength)
        return ERROR_INVALID_PARAMETER;
    return RPC_S_SERVER_UNAVAILABLE;
}
