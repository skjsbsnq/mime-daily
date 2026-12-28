#include <mime/win32/bluetoothapis.h>

BLUETOOTHAPI BOOL WINAPI BluetoothFindNextDevice(HBLUETOOTH_DEVICE_FIND, BLUETOOTH_DEVICE_INFO *);
BLUETOOTHAPI BOOL WINAPI BluetoothFindNextRadio(HBLUETOOTH_RADIO_FIND, HANDLE *);

typedef struct {
    BLUETOOTH_DEVICE_INFO *records;
    DWORD count, capacity;
} DEVICE_LIST;

static DWORD collect_devices(const BLUETOOTH_DEVICE_SEARCH_PARAMS *search, DEVICE_LIST *list)
{
    BLUETOOTH_DEVICE_INFO device = {sizeof(device)};
    HBLUETOOTH_DEVICE_FIND find = BluetoothFindFirstDevice(search, &device);
    if (!find) {
        DWORD error = GetLastError();
        return error == ERROR_NO_MORE_ITEMS ? ERROR_SUCCESS : error;
    }

    /* bthprops already deduplicates within each radio. Keep the first
     * occurrence of addresses reported by more than one radio. */
    DWORD previous = list->count;
    DWORD error = ERROR_SUCCESS;
    do {
        DWORD i;
        for (i = 0; i < previous; i++)
            if (list->records[i].Address.ullLong == device.Address.ullLong)
                break;
        if (i < previous)
            continue;
        if (list->count == list->capacity) {
            /* Match the limit of the all-radio search in bthprops. */
            if (list->count == 4096) {
                error = ERROR_BUFFER_OVERFLOW;
                break;
            }
            DWORD capacity = list->capacity ? list->capacity * 2 : 8;
            SIZE_T bytes = (SIZE_T)capacity * sizeof(device);
            void *records = list->records ? HeapReAlloc(GetProcessHeap(), 0, list->records, bytes)
                                          : HeapAlloc(GetProcessHeap(), 0, bytes);
            if (!records) {
                error = ERROR_NOT_ENOUGH_MEMORY;
                break;
            }
            list->records = records;
            list->capacity = capacity;
        }
        list->records[list->count++] = device;
    } while (BluetoothFindNextDevice(find, &device));
    if (!error) {
        error = GetLastError();
        if (error == ERROR_NO_MORE_ITEMS)
            error = ERROR_SUCCESS;
    }
    BluetoothFindDeviceClose(find);
    return error;
}

/* An empty search is meaningful only after opening a radio. Query each
 * opened handle directly so a second radio scan cannot change the set. */
DWORD BthQueryRadioDevices(BOOL inquire, UCHAR multiplier, BLUETOOTH_DEVICE_INFO **records, DWORD *count)
{
    BLUETOOTH_FIND_RADIO_PARAMS params = {sizeof(params)};
    HANDLE radio;
    HBLUETOOTH_RADIO_FIND find = BluetoothFindFirstRadio(&params, &radio);
    if (!find) {
        DWORD error = GetLastError();
        return error == ERROR_NO_MORE_ITEMS ? ERROR_INVALID_HANDLE : error;
    }

    BLUETOOTH_DEVICE_SEARCH_PARAMS search = {
        .dwSize = sizeof(search),
        .fReturnAuthenticated = TRUE, .fReturnRemembered = TRUE, .fReturnUnknown = TRUE, .fReturnConnected = TRUE,
        .fIssueInquiry = inquire, .cTimeoutMultiplier = multiplier
    };
    DEVICE_LIST list = {};
    BOOL present = FALSE;
    DWORD error;
    for (;;) {
        search.hRadio = radio;
        error = collect_devices(&search, &list);
        CloseHandle(radio);
        if (!error)
            present = TRUE;
        else if (error != ERROR_DEVICE_NOT_CONNECTED)
            break;
        if (!BluetoothFindNextRadio(find, &radio)) {
            error = GetLastError();
            if (error == ERROR_NO_MORE_ITEMS)
                error = present ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
            break;
        }
    }
    BluetoothFindRadioClose(find);
    if (error) {
        if (list.records)
            HeapFree(GetProcessHeap(), 0, list.records);
        return error;
    }
    *records = list.records;
    *count = list.count;
    return ERROR_SUCCESS;
}

/* The bthprops enumerators obtain snapshots directly from the guest device interfaces. */
DWORD BthQueryRadioDevice(BOOL local, ULONGLONG address, BLUETOOTH_DEVICE_INFO *out)
{
    if (!local) {
        BLUETOOTH_DEVICE_SEARCH_PARAMS search = {
            .dwSize = sizeof(search), .fReturnAuthenticated = TRUE, .fReturnRemembered = TRUE,
            .fReturnUnknown = TRUE, .fReturnConnected = TRUE
        };
        BLUETOOTH_DEVICE_INFO device = {sizeof(device)};
        HANDLE find = BluetoothFindFirstDevice(&search, &device);
        if (!find)
            return GetLastError();
        DWORD error;
        for (;;) {
            if (device.Address.ullLong == address) {
                *out = device;
                error = ERROR_SUCCESS;
                break;
            }
            if (!BluetoothFindNextDevice(find, &device)) {
                error = GetLastError();
                break;
            }
        }
        BluetoothFindDeviceClose(find);
        return error;
    }

    BLUETOOTH_FIND_RADIO_PARAMS params = {sizeof(params)};
    HANDLE radio, find = BluetoothFindFirstRadio(&params, &radio);
    if (!find)
        return GetLastError();
    DWORD error;
    for (;;) {
        BLUETOOTH_RADIO_INFO info = {sizeof(info)};
        error = BluetoothGetRadioInfo(radio, &info);
        CloseHandle(radio);
        if (!error && (!address || address == info.address.ullLong)) {
            out->Address = info.address;
            out->ulClassofDevice = info.ulClassofDevice;
            memcpy(out->szName, info.szName, sizeof(out->szName));
            break;
        }
        if (error && error != ERROR_DEVICE_NOT_CONNECTED)
            break;
        if (!BluetoothFindNextRadio(find, &radio)) {
            error = GetLastError();
            break;
        }
    }
    BluetoothFindRadioClose(find);
    return error;
}
