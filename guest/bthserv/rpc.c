#include "bthserv_private.h"
#include <mime/win32/winnls.h>
#include "../lib/localrpc/caller.h"
#define BTHGATT_CLIENT_ONLY
#include "bthserv/bthserv.h"

#include <mime/win32/bluetoothapis.h>

DWORD BthQueryRadioDevice(BOOL local, ULONGLONG address, BLUETOOTH_DEVICE_INFO *out);

#define PARAMETERS L"System\\CurrentControlSet\\Services\\BTHPORT\\Parameters"

void *WINAPI MIDL_user_allocate(size_t size) { return LocalAlloc(LMEM_FIXED, size); }
void WINAPI MIDL_user_free(void *p) { LocalFree(p); }

static long hresult(DWORD error)
{
    return error ? (LONG)(0x80070000 | (error & 0xffff)) : 0;
}

static void authenticate(BTHSERV_HANDLE client)
{
    LOCAL_RPC_CALLER current;
    if (!client || local_rpc_caller(nullptr, &current) || memcmp(client, &current, sizeof(current)))
        RpcRaiseException(RPC_S_ACCESS_DENIED);
}

error_status_t WINAPI BthServ_Open_s(handle_t h, BTHSERV_HANDLE *client, long *result, BTHSERV_CLIENT_ID id)
{
    LOCAL_RPC_CALLER caller;
    *client = nullptr;
    if (local_rpc_caller(h, &caller) || caller.pid != id.ProcessId)
        return RPC_S_ACCESS_DENIED;
    *client = MIDL_user_allocate(sizeof(caller));
    if (*client)
        memcpy(*client, &caller, sizeof(caller));
    *result = *client ? 0 : hresult(ERROR_OUTOFMEMORY);
    return RPC_S_OK;
}

void WINAPI BTHSERV_HANDLE_rundown(void *client) { LocalFree(client); }

error_status_t WINAPI BthServ_Close_s(BTHSERV_HANDLE *client, long *result)
{
    authenticate(*client);
    LocalFree(*client);
    *client = nullptr;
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

