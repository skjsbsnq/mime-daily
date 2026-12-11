#include <mime/win32/bluetoothapis.h>

BLUETOOTHAPI BOOL WINAPI BluetoothFindNextDevice(HBLUETOOTH_DEVICE_FIND, BLUETOOTH_DEVICE_INFO *);
BLUETOOTHAPI BOOL WINAPI BluetoothFindNextRadio(HBLUETOOTH_RADIO_FIND, HANDLE *);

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
