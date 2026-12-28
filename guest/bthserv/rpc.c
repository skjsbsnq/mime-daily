#include "bthserv_private.h"
#include <mime/win32/winnls.h>
#include "../lib/localrpc/caller.h"
#include "bthserv/bthserv.h"

#include <mime/win32/bluetoothapis.h>

DWORD BthQueryRadioDevice(BOOL local, ULONGLONG address, BLUETOOTH_DEVICE_INFO *out);
DWORD BthQueryRadioDevices(BOOL inquire, UCHAR multiplier, BLUETOOTH_DEVICE_INFO **records, DWORD *count);

#define PARAMETERS L"System\\CurrentControlSet\\Services\\BTHPORT\\Parameters"
#define PROCESS_DUP_HANDLE_ 0x0040
#define ERROR_PRODUCT_VERSION_ 1638
#define DEVICE_INFO_SIZE 560
#define DEVICE_UPDATE_SIZE 0x72A
#define ADDRESS_NAME_CHARS 62

/* what the service keeps for one caller of BthServOpen. */
typedef struct CLIENT {
    LOCAL_RPC_CALLER Caller;
    HANDLE Process;
    struct REGISTRATION *Registrations;
    struct RECORD *Records;
    DWORD Discovery, Incoming;
} CLIENT;

typedef struct REGISTRATION {
    struct REGISTRATION *Next;
    ULONGLONG Address;
    BOOLEAN Legacy;
    ULONG Events;
    ULONGLONG ClientEvent;
    HANDLE Event;
} REGISTRATION;

typedef struct RECORD {
    struct RECORD *Next;
    ULONGLONG Handle;
} RECORD;

static SRWLOCK g_lock = SRWLOCK_INIT;

void *WINAPI MIDL_user_allocate(size_t size) { return LocalAlloc(LMEM_FIXED, size); }
void WINAPI MIDL_user_free(void *p) { LocalFree(p); }

static long hresult(DWORD error)
{
    return error ? (LONG)(0x80070000 | (error & 0xffff)) : 0;
}

static void authenticate(BTHSERV_HANDLE handle)
{
    CLIENT *client = handle;
    LOCAL_RPC_CALLER current;
    if (!client || local_rpc_caller(nullptr, &current) || memcmp(&client->Caller, &current, sizeof(current)))
        RpcRaiseException(RPC_S_ACCESS_DENIED);
}

/* Operations without a radio implementation retain the no-radio result. */
static DWORD radio_call(void)
{
    return ERROR_INVALID_HANDLE;
}

static DWORD set_discovery(CLIENT *c, BOOL enable)
{
    if (enable) {
        if (c->Discovery)
            return ERROR_INVALID_PARAMETER;
        c->Discovery++;
        return ERROR_SUCCESS;
    }
    if (!c->Discovery)
        return ERROR_INVALID_PARAMETER;
    c->Discovery--;
    return ERROR_SUCCESS;
}

static DWORD set_incoming(CLIENT *c, BOOL enable)
{
    if (enable) {
        if (c->Incoming)
            return ERROR_INVALID_PARAMETER;
        c->Incoming++;
        return ERROR_SUCCESS;
    }
    if (!c->Incoming)
        return ERROR_INVALID_PARAMETER;
    c->Incoming--;
    return ERROR_SUCCESS;
}

static void close_client(CLIENT *c)
{
    AcquireSRWLockExclusive(&g_lock);
    while (c->Registrations) {
        REGISTRATION *r = c->Registrations;
        c->Registrations = r->Next;
        CloseHandle(r->Event);
        LocalFree(r);
    }
    while (c->Records) {
        RECORD *r = c->Records;
        c->Records = r->Next;
        LocalFree(r);
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (c->Process)
        CloseHandle(c->Process);
    LocalFree(c);
}

error_status_t WINAPI BthServ_Open_s(handle_t h, BTHSERV_HANDLE *client, long *result, BTHSERV_CLIENT_ID id)
{
    LOCAL_RPC_CALLER caller;
    *client = nullptr;
    if (local_rpc_caller(h, &caller) || caller.pid != id.ProcessId)
        return RPC_S_ACCESS_DENIED;
    CLIENT *c = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, sizeof(*c));
    if (!c) {
        *result = hresult(ERROR_OUTOFMEMORY);
        return RPC_S_OK;
    }
    c->Caller = caller;
    if (!RpcImpersonateClient(nullptr)) {
        c->Process = OpenProcess(PROCESS_DUP_HANDLE_, FALSE, id.ProcessId);
        RpcRevertToSelf();
    }
    *client = c;
    *result = 0;
    return RPC_S_OK;
}

void WINAPI BTHSERV_HANDLE_rundown(void *client)
{
    if (client)
        close_client(client);
}

error_status_t WINAPI BthServ_Close_s(BTHSERV_HANDLE *client, long *result)
{
    if (!client || !*client) {
        if (result)
            *result = hresult(ERROR_BAD_ARGUMENTS);
        return RPC_S_OK;
    }
    authenticate(*client);
    close_client(*client);
    *client = nullptr;
    if (result)
        *result = 0;
    return RPC_S_OK;
}

/* BTHPORT stores the remote device name as UTF-8, keyed by its 48-bit address. */
static DWORD cached_name(ULONGLONG address, WCHAR *name, BOOL write)
{
    if (address >> 48)
        return ERROR_INVALID_PARAMETER;
    WCHAR path[128];
    _snwprintf(path, RTL_NUMBER_OF(path), PARAMETERS L"\\Devices\\%012llx", address);
    HKEY key;
    DWORD error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, write ? KEY_SET_VALUE : KEY_QUERY_VALUE, &key);
    if (error)
        return error;
    char utf8[4 * 248];
    if (write) {
        int count = wcsnlen(name, 248);
        if (count == 248)
            error = ERROR_INVALID_PARAMETER;
        else {
            int bytes = WideCharToMultiByte(CP_UTF8, 0, name, count + 1, utf8, sizeof(utf8), nullptr, nullptr);
            error = bytes ? RegSetValueExW(key, L"Name", 0, REG_BINARY, (BYTE *)utf8, bytes) : GetLastError();
        }
    } else {
        DWORD size = sizeof(utf8), type;
        error = RegQueryValueExW(key, L"Name", nullptr, &type, (BYTE *)utf8, &size);
        if (!error && (type != REG_BINARY || !size))
            error = ERROR_INVALID_DATA;
        if (!error) {
            if (!utf8[size - 1])
                --size;
            int chars = size ? MultiByteToWideChar(CP_UTF8, 8, utf8, size, name, 247) : 0;
            if (size && !chars)
                error = GetLastError();
            else
                name[chars] = 0;
        }
    }
    RegCloseKey(key);
    return error;
}

error_status_t WINAPI BthServ_SetDeviceName_s(BTHSERV_HANDLE client, long *result, unsigned long long *address,
                                              unsigned short (*name)[248])
{
    authenticate(client);
    if (RpcImpersonateClient(nullptr))
        return RPC_S_ACCESS_DENIED;
    *result = hresult(cached_name(*address, (WCHAR *)*name, TRUE));
    if (RpcRevertToSelf() != RPC_S_OK)
        return RPC_S_ACCESS_DENIED;
    return RPC_S_OK;
}

error_status_t WINAPI BthServ_GetDeviceInfo_s(BTHSERV_HANDLE client, long *result, BTHSERV_QUERY_TYPE type,
                                              unsigned long long *address, BTHSERV_DEVICE_INFO *info)
{
    authenticate(client);
    if (info->dwSize != sizeof(*info) || (ULONG)type > BthServQueryRemote) {
        *result = hresult(ERROR_NOT_SUPPORTED);
        return RPC_S_OK;
    }
    if (RpcImpersonateClient(nullptr))
        return RPC_S_ACCESS_DENIED;
    memset(info, 0, sizeof(*info));
    info->dwSize = sizeof(*info);
    info->Address = *address;
    DWORD error;
    if (type == BthServQueryCached) {
        error = cached_name(*address, (WCHAR *)info->szName, FALSE);
        info->fRemembered = !error;
    } else {
        BLUETOOTH_DEVICE_INFO device = {sizeof(device)};
        error = BthQueryRadioDevice(type == BthServQueryLocal, *address, &device);
        if (!error) {
            _Static_assert(sizeof(device) == sizeof(*info), "BthServ device ABI");
            memcpy(info, &device, sizeof(device));
        }
    }
    *result = hresult(error);
    if (RpcRevertToSelf() != RPC_S_OK)
        return RPC_S_ACCESS_DENIED;
    return RPC_S_OK;
}

/*
 * two registrations are for the same requests when they name the same device and kind, and for the kind of the
 * extended callback when their transports, bits 0xC000 of the events, overlap. a caller has one of each.
 */
static BOOL same_requests(const REGISTRATION *a, ULONGLONG address, BOOLEAN legacy, ULONG events)
{
    if (a->Address != address || a->Legacy != legacy)
        return FALSE;
    return legacy || (a->Events & events & 0xC000);
}

error_status_t WINAPI BthServ_RegisterAuthenticationEvent_s(BTHSERV_HANDLE client, long *result,
                                                            unsigned long long *address, unsigned long long event,
                                                            BLUETOOTH_AUTH_PARAMS *params)
{
    authenticate(client);
    CLIENT *c = client;
    HANDLE copy = nullptr;
    *result = hresult(ERROR_INVALID_HANDLE);
    if (!c->Process || !DuplicateHandle(c->Process, (HANDLE)(ULONG_PTR)event, GetCurrentProcess(), &copy, 0, FALSE,
                                        DUPLICATE_SAME_ACCESS))
        return RPC_S_OK;
    BOOLEAN legacy = params->Flags != 0;
    REGISTRATION *r = LocalAlloc(LMEM_FIXED | LMEM_ZEROINIT, sizeof(*r));
    AcquireSRWLockExclusive(&g_lock);
    for (REGISTRATION *other = c->Registrations; other && r; other = other->Next) {
        if (same_requests(other, *address, legacy, params->Events)) {
            LocalFree(r);
            r = nullptr;
        }
    }
    if (r) {
        r->Address = *address;
        r->Legacy = legacy;
        r->Events = params->Events;
        r->ClientEvent = event;
        r->Event = copy;
        r->Next = c->Registrations;
        c->Registrations = r;
        *result = 0;
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (!r)
        CloseHandle(copy);
    return RPC_S_OK;
}

error_status_t WINAPI BthServ_DeregisterAuthenticationEvent_s(BTHSERV_HANDLE client, long *result,
                                                              unsigned long long *address, unsigned long long event)
{
    authenticate(client);
    CLIENT *c = client;
    *result = hresult(ERROR_NOT_FOUND);
    AcquireSRWLockExclusive(&g_lock);
    for (REGISTRATION **p = &c->Registrations; *p; p = &(*p)->Next) {
        REGISTRATION *r = *p;
        if (r->ClientEvent != event)
            continue;
        *p = r->Next;
        CloseHandle(r->Event);
        LocalFree(r);
        *result = 0;
        break;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return RPC_S_OK;
}

/* a request is queued for a caller by the radio's events, so without a radio none ever waits. */
error_status_t WINAPI BthServ_GetAuthRequest_s(BTHSERV_HANDLE client, long *result,
                                               BTHSERV_AUTHENTICATION_REQUEST *request)
{
    authenticate(client);
    memset(request, 0, sizeof(*request));
    /* the union of the value is switched on the method, whose arms are the numeric and passkey methods; zero is not
     * one of them, so the empty request carries the first arm. */
    request->authenticationMethod = BthServAuthenticationNumericComparison;
    *result = hresult(ERROR_NOT_FOUND);
    return RPC_S_OK;
}

static DWORD copy_device_list(const BLUETOOTH_DEVICE_INFO *records, DWORD count, unsigned long size,
                              byte *devices, unsigned long *needed)
{
    _Static_assert(sizeof(*records) == DEVICE_INFO_SIZE && sizeof(BTHSERV_DEVICE_INFO) == DEVICE_INFO_SIZE,
                   "BthServ device list ABI");
    _Static_assert(offsetof(BLUETOOTH_DEVICE_INFO, Address) == offsetof(BTHSERV_DEVICE_INFO, Address),
                   "BthServ device address offset");
    unsigned long bytes;
    if (__builtin_mul_overflow(count, DEVICE_INFO_SIZE, &bytes))
        return ERROR_ARITHMETIC_OVERFLOW;
    *needed = bytes;
    if (bytes > size || (bytes && !devices))
        return ERROR_MORE_DATA;

    /* Leave the alignment gap after dwSize zero on both widths. */
    const SIZE_T offset = offsetof(BLUETOOTH_DEVICE_INFO, Address);
    for (DWORD i = 0; i < count; i++) {
        byte *out = devices + i * DEVICE_INFO_SIZE;
        memcpy(out, &records[i].dwSize, sizeof(records[i].dwSize));
        memcpy(out + offset, (const byte *)&records[i] + offset, DEVICE_INFO_SIZE - offset);
    }
    return ERROR_SUCCESS;
}

/* Slot 7 marshals the entire input capacity, independently of the required byte count. */
error_status_t WINAPI BthServ_GetDeviceList_s(BTHSERV_HANDLE client, long *result, long inquire, char timeout,
                                              unsigned long size, byte *devices, unsigned long *needed)
{
    authenticate(client);
    *needed = 0;
    if (devices && size)
        memset(devices, 0, size);
    UCHAR multiplier = (UCHAR)timeout;
    if (inquire && (!multiplier || multiplier > 48)) {
        *result = hresult(multiplier ? ERROR_INVALID_PARAMETER : ERROR_BAD_ARGUMENTS);
        return RPC_S_OK;
    }
    if (RpcImpersonateClient(nullptr))
        return RPC_S_ACCESS_DENIED;
    BLUETOOTH_DEVICE_INFO *records = nullptr;
    DWORD count = 0;
    DWORD error = BthQueryRadioDevices(!!inquire, inquire ? multiplier : 0, &records, &count);
    RPC_STATUS status = RpcRevertToSelf();
    if (status == RPC_S_OK && !error)
        error = copy_device_list(records, count, size, devices, needed);
    if (records)
        HeapFree(GetProcessHeap(), 0, records);
    if (status != RPC_S_OK)
        return RPC_S_ACCESS_DENIED;
    *result = hresult(error);
    return RPC_S_OK;
}

error_status_t WINAPI BthServ_UpdateService_s(BTHSERV_HANDLE client, long *result, unsigned long size, byte *update,
                                              long wait)
{
    authenticate(client);
    (void)update;
    (void)wait;
    *result = hresult(size < DEVICE_UPDATE_SIZE ? ERROR_INSUFFICIENT_BUFFER : radio_call());
    return RPC_S_OK;
}

error_status_t WINAPI BthServ_GetSdpRecord_s(BTHSERV_HANDLE client, long *result, unsigned long long *address,
                                             BTHSERV_QUERY_TYPE kind, BTHSERV_QUERY_TYPE type, unsigned long size,
                                             byte *records, unsigned long *needed)
{
    authenticate(client);
    *needed = 0;
    (void)address;
    (void)size;
    (void)records;
    if (kind || (ULONG)type > BthServQueryAny)
        *result = hresult(ERROR_BAD_ARGUMENTS);
    else
        *result = hresult(radio_call());
    return RPC_S_OK;
}

/* a record the radio took is listed for the caller, and goes with it. without a radio none is taken. */
static DWORD set_record(CLIENT *c, unsigned long size, const byte *record, unsigned long long *handle)
{
    (void)c;
    *handle = 0;
    if (!record || !size)
        return ERROR_BAD_ARGUMENTS;
    return radio_call();
}

error_status_t WINAPI BthServ_SetSdpRecord_s(BTHSERV_HANDLE client, long *result, unsigned long size, byte *record,
                                             unsigned long long *handle)
{
    authenticate(client);
    *result = hresult(set_record(client, size, record, handle));
    return RPC_S_OK;
}

error_status_t WINAPI BthServ_SetSdpRecordWithInfo_s(BTHSERV_HANDLE client, long *result, unsigned long security,
                                                     unsigned long options, unsigned long flags, unsigned long size,
                                                     byte *record, unsigned long long *handle)
{
    authenticate(client);
    (void)security;
    (void)options;
    (void)flags;
    (void)record;
    *handle = 0;
    if (size >= 0xFFFFFFF0)
        *result = hresult(ERROR_ARITHMETIC_OVERFLOW);
    else
        *result = hresult(radio_call());
    return RPC_S_OK;
}

error_status_t WINAPI BthServ_RemoveSdpRecord_s(BTHSERV_HANDLE client, long *result, unsigned long long handle)
{
    authenticate(client);
    CLIENT *c = client;
    DWORD error = ERROR_BAD_ARGUMENTS;
    AcquireSRWLockExclusive(&g_lock);
    for (RECORD **p = &c->Records; *p; p = &(*p)->Next) {
        RECORD *r = *p;
        if (r->Handle != handle)
            continue;
        *p = r->Next;
        LocalFree(r);
        error = radio_call();
        break;
    }
    ReleaseSRWLockExclusive(&g_lock);
    *result = hresult(error);
    return RPC_S_OK;
}

/*
 * windows' service counts the callers that asked for discovery and tells the radio at the first and after the last.
 * with no radio to tell, what is left is the state of each caller, and the call succeeds, which is what a windows
 * machine without a radio answers. a caller that asks twice, or takes back what it did not ask, gets
 * ERROR_INVALID_PARAMETER.
 */
error_status_t WINAPI BthServ_EnableDiscovery_s(BTHSERV_HANDLE client, long *result, long enable)
{
    authenticate(client);
    AcquireSRWLockExclusive(&g_lock);
    *result = hresult(set_discovery(client, enable != 0));
    ReleaseSRWLockExclusive(&g_lock);
    return RPC_S_OK;
}

error_status_t WINAPI BthServ_EnableIncomingConnections_s(BTHSERV_HANDLE client, long *result, long enable)
{
    authenticate(client);
    AcquireSRWLockExclusive(&g_lock);
    *result = hresult(set_incoming(client, enable != 0));
    ReleaseSRWLockExclusive(&g_lock);
    return RPC_S_OK;
}

error_status_t WINAPI BthServ_UninstallDevice_s(BTHSERV_HANDLE client, long *result, unsigned short (*address)[62])
{
    authenticate(client);
    WCHAR text[ADDRESS_NAME_CHARS];
    DWORD length = 0;
    while (length < ADDRESS_NAME_CHARS && (*address)[length]) {
        text[length] = (*address)[length];
        length++;
    }
    if (length == ADDRESS_NAME_CHARS) {
        *result = E_INVALIDARG;
        return RPC_S_OK;
    }
    *result = hresult(ERROR_NOT_SUPPORTED);
    return RPC_S_OK;
}

/* the four procedures of the extended inquiry response records are not served by windows either. */
error_status_t WINAPI BthServ_EirGetRecords_s(BTHSERV_HANDLE client, long *result, unsigned long long *address,
                                              BTHSERV_QUERY_TYPE type, unsigned long size, byte *records,
                                              unsigned long *needed)
{
    *needed = 0;
    authenticate(client);
    (void)address;
    (void)type;
    (void)size;
    (void)records;
    *result = hresult(ERROR_CALL_NOT_IMPLEMENTED);
    return RPC_S_OK;
}

error_status_t WINAPI BthServ_EirSetRecord_s(BTHSERV_HANDLE client, long *result, unsigned long size, byte *record,
                                             unsigned long long *handle)
{
    *handle = 0;
    authenticate(client);
    (void)size;
    (void)record;
    *result = hresult(ERROR_CALL_NOT_IMPLEMENTED);
    return RPC_S_OK;
}

error_status_t WINAPI BthServ_EirUpdateRecord_s(BTHSERV_HANDLE client, long *result, unsigned long size, byte *record,
                                                unsigned long long handle)
{
    authenticate(client);
    (void)size;
    (void)record;
    (void)handle;
    *result = hresult(ERROR_CALL_NOT_IMPLEMENTED);
    return RPC_S_OK;
}

error_status_t WINAPI BthServ_EirRemoveRecord_s(BTHSERV_HANDLE client, long *result, unsigned long long handle)
{
    authenticate(client);
    (void)handle;
    *result = hresult(ERROR_CALL_NOT_IMPLEMENTED);
    return RPC_S_OK;
}

static ULONG element_size(const BYTE *p, ULONG left)
{
    static const BYTE fixed[8] = {1, 2, 4, 8, 16};
    if (!left)
        return 0;
    ULONG type = p[0] >> 3, index = p[0] & 7, head = 1, body;
    if (type > 8)
        return 0;
    if (!type) {
        body = 0;
        if (index)
            return 0;
    } else if (index < 5) {
        body = fixed[index];
    } else {
        ULONG bytes = 1u << (index - 5);
        if (left < 1 + bytes)
            return 0;
        body = 0;
        for (ULONG i = 0; i < bytes; i++)
            body = body << 8 | p[1 + i];
        head += bytes;
    }
    return body <= left - head ? head + body : 0;
}

/*
 * a service record is one sequence that fills the stream, of pairs of a 16 bit attribute id and a well formed value.
 * handle receives the value of attribute 0, the record handle, when the record has it as a 32 bit number.
 */
static BOOL record_valid(const BYTE *record, ULONG size, BOOL *has_handle, ULONG *handle)
{
    *has_handle = FALSE;
    if (element_size(record, size) != size || record[0] >> 3 != 6)
        return FALSE;
    ULONG head = 1 + ((record[0] & 7) >= 5 ? 1u << ((record[0] & 7) - 5) : 0);
    const BYTE *p = record + head, *end = record + size;
    while (p < end) {
        if (end - p < 3 || p[0] != 0x09)
            return FALSE;
        USHORT id = (USHORT)(p[1] << 8 | p[2]);
        p += 3;
        ULONG value = element_size(p, (ULONG)(end - p));
        if (!value)
            return FALSE;
        if (!id && p[0] == 0x0A) {
            *has_handle = TRUE;
            *handle = (ULONG)p[1] << 24 | (ULONG)p[2] << 16 | (ULONG)p[3] << 8 | p[4];
        }
        p += value;
    }
    return TRUE;
}

/*
 * the record of a service of a device is kept for the next start of the stack, as a value named by the record handle
 * under the key of the device. the radio is not asked.
 */
error_status_t WINAPI BthServ_ActivateService_s(BTHSERV_HANDLE client, long *result, unsigned long long *address,
                                                unsigned long size, byte *record)
{
    authenticate(client);
    BOOL has_handle;
    ULONG handle = 0;
    if (!record || size < 2 || !record_valid(record, size, &has_handle, &handle)) {
        *result = hresult(ERROR_INVALID_PARAMETER);
        return RPC_S_OK;
    }
    WCHAR path[160], name[12];
    _snwprintf(path, RTL_NUMBER_OF(path), PARAMETERS L"\\Devices\\%012llX\\CachedServices", *address & 0xFFFFFFFFFFFFull);
    if (!has_handle) {
        *result = hresult(ERROR_INVALID_DATA);
        return RPC_S_OK;
    }
    if (RpcImpersonateClient(nullptr))
        return RPC_S_ACCESS_DENIED;
    HKEY key = nullptr;
    DWORD error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, path, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr);
    if (!error) {
        _snwprintf(name, RTL_NUMBER_OF(name), L"%08x", handle);
        error = RegSetValueExW(key, name, 0, REG_BINARY, record, size);
    }
    if (key)
        RegCloseKey(key);
    if (RpcRevertToSelf() != RPC_S_OK)
        return RPC_S_ACCESS_DENIED;
    *result = hresult(error);
    return RPC_S_OK;
}

/*
 * the gatt interface of a low energy device, which Microsoft.Bluetooth.Service.dll serves in the process of bthserv on
 * windows 11. a call names the device by the token its driver gave for a handle of it, and mime has no low energy
 * device, so no token is known. measured on a machine without a radio: every call succeeds and gives
 * HRESULT_FROM_WIN32(ERROR_INVALID_HANDLE) as its result, with every output zero.
 */
#define UNKNOWN_TOKEN ((long)0x80070006)

#define NO_DEVICE()                                                                                                    \
    do {                                                                                                               \
        *result = UNKNOWN_TOKEN;                                                                                       \
        return 0;                                                                                                      \
    } while (0)

error_status_t WINAPI BthGatt_BluetoothGattGetServicesCount_s(handle_t h, GUID *token, unsigned long flags,
                                                              unsigned short *count, long *result)
{
    *count = 0;
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattGetServices_s(handle_t h, GUID *token, unsigned short capacity,
                                                         unsigned long flags, RPC_BTH_LE_GATT_SERVICE *items,
                                                         unsigned short *count, long *result)
{
    memset(items, 0, capacity * sizeof(*items));
    *count = 0;
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattGetIncludedServicesCount_s(handle_t h, GUID *token,
                                                                      RPC_BTH_LE_GATT_SERVICE *parent,
                                                                      unsigned long flags, unsigned short *count,
                                                                      long *result)
{
    *count = 0;
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattGetIncludedServices_s(handle_t h, GUID *token,
                                                                 RPC_BTH_LE_GATT_SERVICE *parent,
                                                                 unsigned short capacity, unsigned long flags,
                                                                 RPC_BTH_LE_GATT_SERVICE *items,
                                                                 unsigned short *count, long *result)
{
    memset(items, 0, capacity * sizeof(*items));
    *count = 0;
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattGetCharacteristicsCount_s(handle_t h, GUID *token,
                                                                     RPC_BTH_LE_GATT_SERVICE *service,
                                                                     unsigned long flags, unsigned short *count,
                                                                     long *result)
{
    *count = 0;
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattGetCharacteristics_s(handle_t h, GUID *token,
                                                                RPC_BTH_LE_GATT_SERVICE *service,
                                                                unsigned short capacity, unsigned long flags,
                                                                RPC_BTH_LE_GATT_CHARACTERISTIC *items,
                                                                unsigned short *count, long *result)
{
    memset(items, 0, capacity * sizeof(*items));
    *count = 0;
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattGetDescriptorsCount_s(handle_t h, GUID *token,
                                                                 RPC_BTH_LE_GATT_CHARACTERISTIC *characteristic,
                                                                 unsigned long flags, unsigned short *count,
                                                                 long *result)
{
    *count = 0;
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattGetDescriptors_s(handle_t h, GUID *token,
                                                            RPC_BTH_LE_GATT_CHARACTERISTIC *characteristic,
                                                            unsigned short capacity, unsigned long flags,
                                                            RPC_BTH_LE_GATT_DESCRIPTOR *items, unsigned short *count,
                                                            long *result)
{
    memset(items, 0, capacity * sizeof(*items));
    *count = 0;
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattGetCharacteristicValueSize_s(handle_t h, GUID *token,
                                                                        RPC_BTH_LE_GATT_CHARACTERISTIC *characteristic,
                                                                        unsigned long flags, unsigned short *size,
                                                                        long *result)
{
    *size = 0;
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattGetCharacteristicValue_s(handle_t h, GUID *token,
                                                                    RPC_BTH_LE_GATT_CHARACTERISTIC *characteristic,
                                                                    unsigned long capacity, unsigned long flags,
                                                                    char *data, unsigned short *size, long *result)
{
    memset(data, 0, capacity);
    *size = 0;
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattGetDescriptorValueSize_s(handle_t h, GUID *token,
                                                                    RPC_BTH_LE_GATT_DESCRIPTOR *descriptor,
                                                                    unsigned long flags, unsigned short *size,
                                                                    long *result)
{
    *size = 0;
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattGetDescriptorValue_s(handle_t h, GUID *token,
                                                                RPC_BTH_LE_GATT_DESCRIPTOR *descriptor,
                                                                unsigned long capacity, unsigned long flags,
                                                                RPC_BTH_LE_GATT_DESCRIPTOR_VALUE_NO_DATA *value,
                                                                char *data, unsigned short *size, long *result)
{
    memset(value, 0, sizeof(*value));
    memset(data, 0, capacity);
    *size = 0;
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattSetCharacteristicValue_s(handle_t h, GUID *token,
                                                                    RPC_BTH_LE_GATT_CHARACTERISTIC *characteristic,
                                                                    unsigned long size, char *data,
                                                                    unsigned long long context, unsigned long flags,
                                                                    long *result)
{
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattSetDescriptorValue_s(handle_t h, GUID *token,
                                                                RPC_BTH_LE_GATT_DESCRIPTOR *descriptor,
                                                                unsigned long size,
                                                                RPC_BTH_LE_GATT_DESCRIPTOR_VALUE_NO_DATA *value,
                                                                char *data, unsigned long flags, long *result)
{
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattBeginReliableWrite_s(handle_t h, GUID *token, unsigned long flags,
                                                                unsigned long long *context, long *result)
{
    *context = 0;
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattEndReliableWrite_s(handle_t h, GUID *token, unsigned long long context,
                                                              unsigned long flags, long *result)
{
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattAbortReliableWrite_s(handle_t h, GUID *token, unsigned long long context,
                                                                unsigned long flags, long *result)
{
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattRegisterEvent_s(handle_t h, GUID *token, unsigned short count,
                                                           RPC_BTH_LE_GATT_CHARACTERISTIC *characteristics,
                                                           unsigned long flags, HANDLE *event, GUID *registration,
                                                           long *result)
{
    *event = nullptr;
    memset(registration, 0, sizeof(*registration));
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattUnregisterEvent_s(handle_t h, GUID *token, GUID *registration,
                                                             unsigned long flags, long *result)
{
    NO_DEVICE();
}

error_status_t WINAPI BthGatt_BluetoothGattGetEvents_s(handle_t h, GUID *token, GUID *registration,
                                                       unsigned short *count,
                                                       RPC_BLUETOOTH_GATT_VALUE_CHANGED_EVENT_HEADER **events,
                                                       unsigned short *size, char **data, long *result)
{
    *count = 0;
    *events = nullptr;
    *size = 0;
    *data = nullptr;
    NO_DEVICE();
}
