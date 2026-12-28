/*
 * Bluetooth radio enumeration, device-facing entry points and SDP record parsing.
 */
#include "private.h"
#include <mime/win32/cfgmgr32.h>
#include <mime/win32/winnls.h>

#define ERROR_REVISION_MISMATCH 1306L


BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved) { return TRUE; }

/* ------------------------------------------------------------------ radios and devices */

/* GUID_BTHPORT_DEVICE_INTERFACE, enumerated by the guest PnP manager. */
static GUID radio_interface = {0x0850302a, 0xb344, 0x4fda, {0x9b, 0xe9, 0x90, 0x57, 0x6b, 0x8d, 0x46, 0xf0}};

typedef struct radio_search {
    struct radio_search *next;
    ULONG_PTR id;
    LONG refs;
    SRWLOCK lock;
    WCHAR *cursor;
    BOOL host_only;
    DWORD radio_count, radio_position;
    ULONGLONG radios[MIME_BT_MAX_RADIOS];
    WCHAR paths[];
} radio_search;

static SRWLOCK search_lock = SRWLOCK_INIT;
static radio_search *searches;
static ULONG_PTR next_search = 1;

static DWORD open_next_radio(radio_search *search, HANDLE *radio)
{
    while (*search->cursor) {
        WCHAR *path = search->cursor;
        search->cursor += wcslen(path) + 1;
        HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            *radio = file;
            return ERROR_SUCCESS;
        }
        DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND && error != ERROR_DEVICE_NOT_CONNECTED)
            return error;
    }
    return ERROR_NO_MORE_ITEMS;
}

DWORD BthHostRadios(ULONGLONG addresses[MIME_BT_MAX_RADIOS], DWORD *count)
{
    *count = 0;
    HANDLE file = CreateFileW(MIME_BT_PATH, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? ERROR_NO_MORE_ITEMS : error;
    }
    MimeBtList list = {};
    DWORD error = ERROR_SUCCESS;
    unsigned retries = 0;
    do {
        DWORD bytes;
        if (!DeviceIoControl(file, MIME_BT_IOCTL_RADIOS, &list, sizeof(list), &list, sizeof(list), &bytes, nullptr)) {
            error = GetLastError();
            if (error == MIME_BT_WIN32_RETRY && retries++ < 2) {
                list = (MimeBtList){};
                *count = 0;
                error = ERROR_SUCCESS;
                Sleep(25);
                continue;
            }
            if (error == ERROR_NOT_SUPPORTED)
                error = ERROR_NO_MORE_ITEMS;
            break;
        }
        if (bytes != sizeof(list) || !list.generation || list.offset != *count || list.total > MIME_BT_MAX_RADIOS ||
            list.offset > list.total || list.count > MIME_BT_PAGE_RECORDS || list.count > list.total - list.offset ||
            (!list.count && list.offset < list.total)) {
            error = ERROR_INVALID_DATA;
            break;
        }
        for (DWORD i = 0; i < list.count; i++)
            addresses[(*count)++] = list.devices[i].address;
        list.offset = *count;
    } while (!list.generation || *count < list.total);
    CloseHandle(file);
    return error ? error : *count ? ERROR_SUCCESS : ERROR_NO_MORE_ITEMS;
}

DWORD BthHostAddress(HANDLE radio, ULONGLONG *address)
{
    DWORD bytes;
    if (!DeviceIoControl(radio, MIME_BT_IOCTL_ADDRESS, nullptr, 0, address, sizeof(*address), &bytes, nullptr)) {
        DWORD error = GetLastError();
        return error == ERROR_INVALID_FUNCTION ? ERROR_NOT_SUPPORTED : error;
    }
    return bytes == sizeof(*address) && *address && *address <= MIME_BT_ADDRESS_MASK ? ERROR_SUCCESS : ERROR_INVALID_DATA;
}

static DWORD open_next_host_radio(radio_search *search, HANDLE *radio)
{
    while (search->radio_position < search->radio_count) {
        WCHAR path[48];
        ULONGLONG address = search->radios[search->radio_position++];
        _snwprintf(path, RTL_NUMBER_OF(path), MIME_BT_PATH L"\\%012llx", address);
        HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return GetLastError();
        BLUETOOTH_RADIO_INFO info = {sizeof(info)};
        DWORD error = BluetoothGetRadioInfo(file, &info);
        if (!error) {
            *radio = file;
            return ERROR_SUCCESS;
        }
        CloseHandle(file);
        if (error != ERROR_DEVICE_NOT_CONNECTED)
            return error;
    }
    return ERROR_NO_MORE_ITEMS;
}

HBLUETOOTH_RADIO_FIND WINAPI BluetoothFindFirstRadio(const BLUETOOTH_FIND_RADIO_PARAMS *params, HANDLE *radio)
{
    if (!params || !radio) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    *radio = nullptr;
    if (params->dwSize != sizeof(*params)) {
        SetLastError(ERROR_REVISION_MISMATCH);
        return nullptr;
    }
    CONFIGRET status = CR_BUFFER_SMALL;
    radio_search *search = nullptr;
    for (unsigned attempt = 0; attempt < 4 && status == CR_BUFFER_SMALL; attempt++) {
        ULONG chars;
        status = CM_Get_Device_Interface_List_SizeW(&chars, &radio_interface, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
        if (status != CR_SUCCESS)
            break;
        SIZE_T path_bytes, allocation;
        if (!chars || __builtin_mul_overflow((SIZE_T)chars, sizeof(WCHAR), &path_bytes) ||
            __builtin_add_overflow(sizeof(*search), path_bytes, &allocation)) {
            status = CR_INVALID_DATA;
            break;
        }
        search = HeapAlloc(GetProcessHeap(), 0, allocation);
        if (!search) {
            status = CR_OUT_OF_MEMORY;
            break;
        }
        status = CM_Get_Device_Interface_ListW(&radio_interface, nullptr, search->paths, chars,
                                              CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
        if (status != CR_SUCCESS) {
            HeapFree(GetProcessHeap(), 0, search);
            search = nullptr;
        }
    }
    if (!search) {
        SetLastError(CM_MapCrToWin32Err(status, ERROR_GEN_FAILURE));
        return nullptr;
    }
    search->refs = 1;
    InitializeSRWLock(&search->lock);
    search->cursor = search->paths;
    search->host_only = FALSE;
    search->radio_position = 0;
    DWORD error = open_next_radio(search, radio);
    if (error == ERROR_NO_MORE_ITEMS) {
        search->host_only = TRUE;
        error = BthHostRadios(search->radios, &search->radio_count);
        if (!error)
            error = open_next_host_radio(search, radio);
    }
    if (!error) {
        AcquireSRWLockExclusive(&search_lock);
        ULONG_PTR id = next_search;
        if (id) {
            next_search++;
            search->id = id;
            search->next = searches;
            searches = search;
        }
        ReleaseSRWLockExclusive(&search_lock);
        if (id)
            return (HANDLE)id;
        CloseHandle(*radio);
        *radio = nullptr;
        error = ERROR_NOT_ENOUGH_MEMORY;
    }
    HeapFree(GetProcessHeap(), 0, search);
    SetLastError(error);
    return nullptr;
}

static void release_search(radio_search *search)
{
    if (!InterlockedDecrement(&search->refs))
        HeapFree(GetProcessHeap(), 0, search);
}

BOOL WINAPI BluetoothFindNextRadio(HBLUETOOTH_RADIO_FIND find, HANDLE *radio)
{
    if (!radio) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *radio = nullptr;
    AcquireSRWLockShared(&search_lock);
    radio_search *search = searches;
    while (search && search->id != (ULONG_PTR)find)
        search = search->next;
    if (search)
        InterlockedIncrement(&search->refs);
    ReleaseSRWLockShared(&search_lock);
    if (!search) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    AcquireSRWLockExclusive(&search->lock);
    DWORD error = search->host_only ? open_next_host_radio(search, radio) : open_next_radio(search, radio);
    ReleaseSRWLockExclusive(&search->lock);
    release_search(search);
    if (error)
        SetLastError(error);
    return !error;
}

BOOL WINAPI BluetoothFindRadioClose(HBLUETOOTH_RADIO_FIND find)
{
    AcquireSRWLockExclusive(&search_lock);
    radio_search **link = &searches;
    while (*link && (*link)->id != (ULONG_PTR)find)
        link = &(*link)->next;
    radio_search *search = *link;
    if (search)
        *link = search->next;
    ReleaseSRWLockExclusive(&search_lock);
    if (!search) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    release_search(search);
    return TRUE;
}

static DWORD radio_name(const MimeBtDevice *device, WCHAR out[BLUETOOTH_MAX_NAME_SIZE])
{
    if (!(device->fields & 4))
        return ERROR_SUCCESS;
    int bytes = (int)strnlen(device->name, sizeof(device->name));
    WCHAR wide[BLUETOOTH_MAX_NAME_SIZE];
    if (bytes) {
        int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, device->name, bytes, wide, RTL_NUMBER_OF(wide));
        if (!n)
            return GetLastError();
        if (n == RTL_NUMBER_OF(wide)) {
            --n;
            if (n && wide[n-1] >= 0xd800 && wide[n-1] <= 0xdbff)
                --n;
        }
        memcpy(out, wide, n * sizeof(WCHAR));
        out[n] = 0;
    }
    return ERROR_SUCCESS;
}

DWORD WINAPI BluetoothGetRadioInfo(HANDLE radio, PBLUETOOTH_RADIO_INFO info)
{
    if (!radio || !info)
        return ERROR_INVALID_PARAMETER;
    if (info->dwSize != sizeof(*info))
        return ERROR_REVISION_MISMATCH;
    MimeBtRadio reply = {};
    DWORD bytes;
    if (!DeviceIoControl(radio, 0x00410000 /* IOCTL_BTH_GET_LOCAL_INFO */, nullptr, 0, &reply, sizeof(reply),
                         &bytes, nullptr))
        return GetLastError();
    if (bytes != sizeof(reply) || !(reply.device.fields & 1))
        return ERROR_INVALID_DATA;

    BLUETOOTH_RADIO_INFO result = {sizeof(result)};
    result.address.ullLong = reply.device.address;
    if (reply.device.fields & 2)
        result.ulClassofDevice = reply.device.device_class;
    DWORD error = radio_name(&reply.device, result.szName);
    if (error)
        return error;
    result.manufacturer = reply.manufacturer;
    result.lmpSubversion = reply.lmp_subversion;
    *info = result;
    return ERROR_SUCCESS;
}

/* GET_DEVICE_INFO returns a packed count followed by native BTH_DEVICE_INFO
 * records. Marshal through aligned locals on both guest architectures. */
typedef struct device_search {
    struct device_search *next;
    ULONG_PTR id;
    DWORD count, capacity, position;
    BLUETOOTH_DEVICE_INFO *records;
} device_search;

static device_search *device_searches;

DWORD BthDeviceInfo(const MimeBtDevice *device, BLUETOOTH_DEVICE_INFO *out)
{
    if (!(device->fields & 1) || device->address > MIME_BT_ADDRESS_MASK)
        return ERROR_INVALID_DATA;
    BLUETOOTH_DEVICE_INFO record = {sizeof(record)};
    record.Address.ullLong = device->address;
    record.fAuthenticated = !!(device->fields & (8 | 0x10000));
    record.fRemembered = record.fAuthenticated || !!(device->fields & (16 | 0x20000));
    record.fConnected = !!(device->fields & (32 | 0x1000000));
    if (device->fields & 2)
        record.ulClassofDevice = device->device_class;
    DWORD error = radio_name(device, record.szName);
    if (!error)
        *out = record;
    return error;
}

static DWORD append_device(device_search *s, const MimeBtDevice *device, const BLUETOOTH_DEVICE_SEARCH_PARAMS *p)
{
    BLUETOOTH_DEVICE_INFO record;
    DWORD error = BthDeviceInfo(device, &record);
    if (error)
        return error;
    if (!(p->fReturnAuthenticated && record.fAuthenticated) &&
        !(p->fReturnRemembered && record.fRemembered) && !(p->fReturnConnected && record.fConnected) &&
        !(p->fReturnUnknown && !record.fAuthenticated && !record.fRemembered && !record.fConnected))
        return ERROR_SUCCESS;
    for (DWORD i = 0; i < s->count; i++)
        if (s->records[i].Address.ullLong == device->address)
            return ERROR_SUCCESS;
    if (s->count == s->capacity) {
        if (s->count == 4096)
            return ERROR_BUFFER_OVERFLOW;
        DWORD capacity = s->capacity ? s->capacity * 2 : 8;
        SIZE_T bytes = (SIZE_T)capacity * sizeof(record);
        void *records = s->records ? HeapReAlloc(GetProcessHeap(), 0, s->records, bytes)
                                   : HeapAlloc(GetProcessHeap(), 0, bytes);
        if (!records)
            return ERROR_NOT_ENOUGH_MEMORY;
        s->records = records;
        s->capacity = capacity;
    }
    s->records[s->count++] = record;
    return ERROR_SUCCESS;
}

static DWORD read_devices(HANDLE radio, device_search *s, const BLUETOOTH_DEVICE_SEARCH_PARAMS *params)
{
    DWORD capacity = 8;
    unsigned retries = 0;
    for (;;) {
        DWORD size = sizeof(DWORD) + capacity * sizeof(MimeBtDevice);
        BYTE *reply = HeapAlloc(GetProcessHeap(), 0, size);
        if (!reply)
            return ERROR_NOT_ENOUGH_MEMORY;
        DWORD bytes = 0, count = 0, error = ERROR_SUCCESS;
        if (!DeviceIoControl(radio, 0x00410008 /* IOCTL_BTH_GET_DEVICE_INFO */, nullptr, 0, reply, size, &bytes, nullptr))
            error = GetLastError();
        if (bytes >= sizeof(count) && bytes <= size)
            memcpy(&count, reply, sizeof(count));
        if (!error && (bytes < sizeof(count) || bytes > size))
            error = ERROR_INVALID_DATA;
        if (!error && count > capacity)
            error = ERROR_MORE_DATA;
        if (!error && bytes < sizeof(count) + count * sizeof(MimeBtDevice))
            error = ERROR_INVALID_DATA;
        if (!error) {
            for (DWORD i = 0; i < count && !error; i++) {
                MimeBtDevice device;
                memcpy(&device, reply + sizeof(count) + i * sizeof(device), sizeof(device));
                error = append_device(s, &device, params);
            }
        }
        HeapFree(GetProcessHeap(), 0, reply);
        if (error == MIME_BT_WIN32_RETRY && retries++ < 2) {
            Sleep(25);
            continue;
        }
        if (error != ERROR_MORE_DATA && error != ERROR_INSUFFICIENT_BUFFER)
            return error;
        if (count > 4096 || capacity == 4096)
            return ERROR_BUFFER_OVERFLOW;
        capacity = count > capacity ? count : min(capacity * 2, 4096u);
    }
}

static DWORD inquire_and_read(HANDLE radio, device_search *s, const BLUETOOTH_DEVICE_SEARCH_PARAMS *p)
{
    DWORD error = p->fIssueInquiry ? BthIssueInquiry(radio, p->cTimeoutMultiplier) : ERROR_SUCCESS;
    return error ? error : read_devices(radio, s, p);
}

static DWORD find_devices(const BLUETOOTH_DEVICE_SEARCH_PARAMS *p, device_search *s)
{
    if (p->hRadio)
        return inquire_and_read(p->hRadio, s, p);
    BLUETOOTH_FIND_RADIO_PARAMS params = {sizeof(params)};
    HANDLE radio;
    HANDLE find = BluetoothFindFirstRadio(&params, &radio);
    if (!find)
        return GetLastError();
    DWORD error;
    for (;;) {
        error = inquire_and_read(radio, s, p);
        CloseHandle(radio);
        if (error && error != ERROR_DEVICE_NOT_CONNECTED)
            break;
        if (!BluetoothFindNextRadio(find, &radio)) {
            error = GetLastError();
            if (error == ERROR_NO_MORE_ITEMS)
                error = ERROR_SUCCESS;
            break;
        }
    }
    BluetoothFindRadioClose(find);
    return error;
}

static void free_device_search(device_search *s)
{
    if (s->records)
        HeapFree(GetProcessHeap(), 0, s->records);
    HeapFree(GetProcessHeap(), 0, s);
}

HBLUETOOTH_DEVICE_FIND WINAPI BluetoothFindFirstDevice(const BLUETOOTH_DEVICE_SEARCH_PARAMS *params,
                                                       BLUETOOTH_DEVICE_INFO *info)
{
    if (!params || !info) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    if (params->dwSize != sizeof(*params) || info->dwSize != sizeof(*info)) {
        SetLastError(ERROR_REVISION_MISMATCH);
        return nullptr;
    }
    if (params->fIssueInquiry && (!params->cTimeoutMultiplier || params->cTimeoutMultiplier > 48)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    device_search *s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));
    if (!s) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    DWORD error = find_devices(params, s);
    if (!error && s->count) {
        AcquireSRWLockExclusive(&search_lock);
        ULONG_PTR id = next_search;
        if (id) {
            next_search++;
            s->id = id;
            s->next = device_searches;
            device_searches = s;
            *info = s->records[s->position++];
        }
        ReleaseSRWLockExclusive(&search_lock);
        if (id)
            return (HANDLE)id;
        error = ERROR_NOT_ENOUGH_MEMORY;
    }
    free_device_search(s);
    SetLastError(error ? error : ERROR_NO_MORE_ITEMS);
    return nullptr;
}

BOOL WINAPI BluetoothFindNextDevice(HBLUETOOTH_DEVICE_FIND find, BLUETOOTH_DEVICE_INFO *info)
{
    if (!info || info->dwSize != sizeof(*info)) {
        SetLastError(info ? ERROR_REVISION_MISMATCH : ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    DWORD error = ERROR_INVALID_HANDLE;
    AcquireSRWLockExclusive(&search_lock);
    for (device_search *s = device_searches; s; s = s->next) {
        if (s->id != (ULONG_PTR)find)
            continue;
        if (s->position < s->count) {
            *info = s->records[s->position++];
            error = ERROR_SUCCESS;
        } else {
            error = ERROR_NO_MORE_ITEMS;
        }
        break;
    }
    ReleaseSRWLockExclusive(&search_lock);
    if (error)
        SetLastError(error);
    return !error;
}

BOOL WINAPI BluetoothFindDeviceClose(HBLUETOOTH_DEVICE_FIND find)
{
    AcquireSRWLockExclusive(&search_lock);
    device_search **link = &device_searches;
    while (*link && (*link)->id != (ULONG_PTR)find)
        link = &(*link)->next;
    device_search *s = *link;
    if (s)
        *link = s->next;
    ReleaseSRWLockExclusive(&search_lock);
    if (!s) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    free_device_search(s);
    return TRUE;
}

DWORD BthCachedDevice(BLUETOOTH_DEVICE_INFO *info, BOOL write);

DWORD WINAPI BluetoothGetDeviceInfo(HANDLE radio, BLUETOOTH_DEVICE_INFO *info)
{
    if (!info)
        return ERROR_INVALID_PARAMETER;
    if (info->dwSize != sizeof(*info))
        return ERROR_REVISION_MISMATCH;
    if (!radio)
        return BthCachedDevice(info, FALSE);
    BLUETOOTH_DEVICE_SEARCH_PARAMS params = {.dwSize = sizeof(params), .hRadio = radio, .fReturnAuthenticated = TRUE,
        .fReturnRemembered = TRUE, .fReturnConnected = TRUE, .fReturnUnknown = TRUE};
    device_search s = {};
    DWORD error = read_devices(radio, &s, &params);
    if (!error) {
        error = ERROR_NOT_FOUND;
        for (DWORD i = 0; i < s.count; i++)
            if (s.records[i].Address.ullLong == info->Address.ullLong) {
                *info = s.records[i];
                error = ERROR_SUCCESS;
                break;
            }
    }
    if (s.records)
        HeapFree(GetProcessHeap(), 0, s.records);
    return error;
}

/* both go through the bluetooth support service, which is not running. */
BOOL WINAPI BluetoothEnableDiscovery(HANDLE radio, BOOL enabled)
{
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

BOOL WINAPI BluetoothEnableIncomingConnections(HANDLE radio, BOOL enabled)
{
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

BOOL WINAPI BluetoothIsConnectable(HANDLE radio)
{
    return FALSE;
}

BOOL WINAPI BluetoothIsDiscoverable(HANDLE radio)
{
    return FALSE;
}

/* the stack claims bluetooth 2.1. */
BOOL WINAPI BluetoothIsVersionAvailable(UCHAR major, UCHAR minor)
{
    return major < 2 || (major == 2 && minor <= 1);
}

/* the control panel applet refuses to start without a radio. */
LONG WINAPI CPlApplet(HWND hwnd, UINT message, LPARAM param1, LPARAM param2)
{
    return 0;
}

HRESULT WINAPI DllCanUnloadNow(void)
{
    return S_OK;
}

/* ------------------------------------------------------------------ sdp records */

/* decodes a data element header: its size and where its value starts. */
static BOOL element_header(const BYTE *stream, ULONG length, BYTE *type, BYTE *index, ULONG *size, ULONG *header)
{
    static const ULONG sizes[] = {1, 2, 4, 8, 16};
    if (!length)
        return FALSE;
    *type = stream[0] >> 3;
    *index = stream[0] & 7;
    *header = 1;
    if (*index < 5) {
        *size = *type == SDP_TYPE_NIL ? 0 : sizes[*index];
    } else {
        ULONG bytes = 1u << (*index - 5);
        if (length < 1 + bytes)
            return FALSE;
        *size = 0;
        for (ULONG i = 0; i < bytes; i++)
            *size = *size << 8 | stream[1 + i];
        *header += bytes;
    }
    return *size <= length - *header;
}

static ULONGLONG big_endian(const BYTE *p, ULONG size)
{
    ULONGLONG value = 0;
    for (ULONG i = 0; i < size; i++)
        value = value << 8 | p[i];
    return value;
}

DWORD WINAPI BluetoothSdpGetElementData(LPBYTE stream, ULONG length, PSDP_ELEMENT_DATA data)
{
    if (!stream || !length || !data)
        return ERROR_INVALID_PARAMETER;
    BYTE type, index;
    ULONG size, header;
    if (!element_header(stream, length, &type, &index, &size, &header))
        return ERROR_INVALID_PARAMETER;
    const BYTE *value = stream + header;
    memset(data, 0, sizeof(*data));
    data->type = (SDP_TYPE)type;
    switch (type) {
    case SDP_TYPE_NIL:
        if (index)
            return ERROR_INVALID_PARAMETER;
        return ERROR_SUCCESS;
    case SDP_TYPE_UINT:
    case SDP_TYPE_INT:
        if (index > 4)
            return ERROR_INVALID_PARAMETER;
        data->specificType = (SDP_SPECIFICTYPE)((index << 8) | (type == SDP_TYPE_UINT ? 0x10 : 0x20));
        if (index == 4) {
            data->data.uint128.HighPart = (LONGLONG)big_endian(value, 8);
            data->data.uint128.LowPart = big_endian(value + 8, 8);
        } else {
            ULONGLONG bits = big_endian(value, size);
            switch (index) {
            case 0: data->data.uint8 = (UCHAR)bits; break;
            case 1: data->data.uint16 = (USHORT)bits; break;
            case 2: data->data.uint32 = (ULONG)bits; break;
            default: data->data.uint64 = bits; break;
            }
        }
        return ERROR_SUCCESS;
    case SDP_TYPE_UUID:
        if (index == 1) {
            data->specificType = SDP_ST_UUID16;
            data->data.uuid16 = (USHORT)big_endian(value, 2);
        } else if (index == 2) {
            data->specificType = SDP_ST_UUID32;
            data->data.uuid32 = (ULONG)big_endian(value, 4);
        } else if (index == 4) {
            data->specificType = SDP_ST_UUID128;
            data->data.uuid128.Data1 = (ULONG)big_endian(value, 4);
            data->data.uuid128.Data2 = (USHORT)big_endian(value + 4, 2);
            data->data.uuid128.Data3 = (USHORT)big_endian(value + 6, 2);
            memcpy(data->data.uuid128.Data4, value + 8, 8);
        } else {
            return ERROR_INVALID_PARAMETER;
        }
        return ERROR_SUCCESS;
    case SDP_TYPE_BOOLEAN:
        if (index)
            return ERROR_INVALID_PARAMETER;
        data->data.booleanVal = value[0];
        return ERROR_SUCCESS;
    case SDP_TYPE_STRING:
    case SDP_TYPE_URL:
    case SDP_TYPE_SEQUENCE:
    case SDP_TYPE_ALTERNATIVE:
        if (index < 5)
            return ERROR_INVALID_PARAMETER;
        data->data.string.value = (LPBYTE)value;
        data->data.string.length = size;
        return ERROR_SUCCESS;
    }
    return ERROR_INVALID_PARAMETER;
}

/* the element after current in a sequence or alternative, or the first for a null current. */
static BYTE *next_element(BYTE *stream, ULONG length, BYTE *current, ULONG *left)
{
    BYTE type, index;
    ULONG size, header;
    if (!element_header(stream, length, &type, &index, &size, &header))
        return nullptr;
    BYTE *start = stream + header, *end = start + size;
    BYTE *at = current ? current : start;
    if (current) {
        if (current < start || current >= end || !element_header(current, (ULONG)(end - current), &type, &index,
                                                                  &size, &header))
            return nullptr;
        at = current + header + size;
    }
    if (at >= end)
        return nullptr;
    *left = (ULONG)(end - at);
    return at;
}

DWORD WINAPI BluetoothSdpGetContainerElementData(LPBYTE stream, ULONG length, HBLUETOOTH_CONTAINER_ELEMENT *element,
                                                 PSDP_ELEMENT_DATA data)
{
    if (!stream || !length || !data || !element)
        return ERROR_INVALID_PARAMETER;
    SDP_ELEMENT_DATA container;
    DWORD error = BluetoothSdpGetElementData(stream, length, &container);
    if (error)
        return error;
    if (container.type != SDP_TYPE_SEQUENCE && container.type != SDP_TYPE_ALTERNATIVE)
        return ERROR_INVALID_PARAMETER;
    ULONG left;
    BYTE *next = next_element(stream, length, *element, &left);
    *element = next;
    if (!next)
        return ERROR_NO_MORE_ITEMS;
    return BluetoothSdpGetElementData(next, left, data);
}

/* a record is a sequence of attribute id and value pairs. */
DWORD WINAPI BluetoothSdpGetAttributeValue(LPBYTE record, ULONG length, USHORT id, PSDP_ELEMENT_DATA data)
{
    if (!record || !length || !data)
        return ERROR_INVALID_PARAMETER;
    SDP_ELEMENT_DATA element;
    DWORD error = BluetoothSdpGetElementData(record, length, &element);
    if (error)
        return error;
    if (element.type != SDP_TYPE_SEQUENCE)
        return ERROR_INVALID_PARAMETER;
    BYTE *at = nullptr;
    for (;;) {
        ULONG left;
        at = next_element(record, length, at, &left);
        if (!at)
            return ERROR_FILE_NOT_FOUND;
        if (BluetoothSdpGetElementData(at, left, &element) || element.type != SDP_TYPE_UINT ||
            element.specificType != SDP_ST_UINT16)
            return ERROR_INVALID_PARAMETER;
        USHORT attribute = element.data.uint16;
        at = next_element(record, length, at, &left);
        if (!at || BluetoothSdpGetElementData(at, left, &element))
            return ERROR_INVALID_PARAMETER;
        if (attribute == id) {
            *data = element;
            return ERROR_SUCCESS;
        }
    }
}

typedef BOOL(CALLBACK *ATTRIBUTE_CALLBACK)(ULONG id, LPBYTE value, ULONG size, LPVOID param);

BOOL WINAPI BluetoothSdpEnumAttributes(LPBYTE stream, ULONG length, ATTRIBUTE_CALLBACK callback, LPVOID param)
{
    SDP_ELEMENT_DATA element;
    if (!stream || !length || !callback || BluetoothSdpGetElementData(stream, length, &element) ||
        element.type != SDP_TYPE_SEQUENCE) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    BYTE *at = nullptr;
    for (;;) {
        ULONG left;
        at = next_element(stream, length, at, &left);
        if (!at)
            return TRUE;
        if (BluetoothSdpGetElementData(at, left, &element) || element.specificType != SDP_ST_UINT16) {
            SetLastError(ERROR_INVALID_DATA);
            return FALSE;
        }
        USHORT id = element.data.uint16;
        at = next_element(stream, length, at, &left);
        BYTE type, index;
        ULONG size, header;
        if (!at || !element_header(at, left, &type, &index, &size, &header)) {
            SetLastError(ERROR_INVALID_DATA);
            return FALSE;
        }
        if (!callback(id, at, header + size, param))
            return TRUE;
    }
}
