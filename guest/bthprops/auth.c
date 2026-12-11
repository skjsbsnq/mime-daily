#include "private.h"

/* Layout of BLUETOOTH_AUTHENTICATE_RESPONSE in the public Win32 ABI. */
typedef struct {
    BLUETOOTH_ADDRESS address;
    DWORD method;
    union {
        struct { BYTE bytes[16], length; } pin;
        BYTE oob[32];
        ULONG value;
    } data;
    BYTE negative;
} AuthResponse;

_Static_assert(sizeof(AuthResponse) == 48, "Bluetooth authentication ABI");

static LONG pairing;

static DWORD has_radio(void)
{
    ULONGLONG addresses[MIME_BT_MAX_RADIOS];
    DWORD count;
    return BthHostRadios(addresses, &count);
}

static DWORD register_auth(const BLUETOOTH_DEVICE_INFO *device, PVOID *registration, PVOID callback)
{
    if (!registration || !callback)
        return ERROR_INVALID_PARAMETER;
    *registration = nullptr;
    if (device && (device->dwSize != sizeof(*device) || !device->Address.ullLong ||
                   device->Address.ullLong > MIME_BT_ADDRESS_MASK))
        return ERROR_INVALID_PARAMETER;
    /* The backend only delivers prompts to the operation that initiated pairing. */
    return ERROR_NOT_SUPPORTED;
}

DWORD WINAPI BluetoothRegisterForAuthentication(const BLUETOOTH_DEVICE_INFO *device, PVOID *registration,
                                                PVOID callback, PVOID param)
{
    return register_auth(device, registration, callback);
}

DWORD WINAPI BluetoothRegisterForAuthenticationEx(const BLUETOOTH_DEVICE_INFO *device, PVOID *registration,
                                                  PVOID callback, PVOID param)
{
    return register_auth(device, registration, callback);
}

BOOL WINAPI BluetoothUnregisterAuthentication(PVOID registration)
{
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
}

DWORD WINAPI BluetoothSendAuthenticationResponse(HANDLE radio, const BLUETOOTH_DEVICE_INFO *device, LPCWSTR passkey)
{
    return device && passkey ? ERROR_NOT_SUPPORTED : ERROR_INVALID_PARAMETER;
}

DWORD WINAPI BluetoothSendAuthenticationResponseEx(HANDLE radio, const AuthResponse *auth)
{
    return auth ? ERROR_NOT_SUPPORTED : ERROR_INVALID_PARAMETER;
}

static DWORD handle_prompt(BthOperation *operation, const MimeBtControl *prompt, ULONGLONG adapter, ULONGLONG address)
{
    if (!prompt->challenge || !prompt->adapter || prompt->adapter > MIME_BT_ADDRESS_MASK ||
        prompt->device.address != address || (adapter && adapter != prompt->adapter))
        return ERROR_INVALID_DATA;
    if (prompt->method == MIME_BT_DISPLAY)
        return ERROR_SUCCESS;
    if (prompt->method != MIME_BT_PIN && prompt->method != MIME_BT_CONFIRM && prompt->method != MIME_BT_PASSKEY)
        return ERROR_INVALID_DATA;
    MimeBtControl reject = {.op = MIME_BT_REPLY, .challenge = prompt->challenge,
                            .method = prompt->method, .accept = MIME_BT_DENY};
    return BthControlCall(operation, &reject);
}

static DWORD pair_device(ULONGLONG adapter, BLUETOOTH_DEVICE_INFO *device)
{
    if (InterlockedCompareExchange(&pairing, 1, 0))
        return ERROR_BUSY;
    BthOperation operation = {};
    ULONGLONG address = device->Address.ullLong;
    MimeBtControl start = {.op = MIME_BT_PAIR, .adapter = adapter, .address = address};
    DWORD error;
    __try {
        error = BthControlBegin(&operation, &start);
        if (error)
            __leave;
        ULONGLONG deadline = GetTickCount64() + 65000;
        do {
            MimeBtControl poll = {.op = MIME_BT_POLL};
            error = BthControlCall(&operation, &poll);
            if (error)
                break;
            if (poll.state == MIME_BT_COMPLETE) {
                error = BthStatus(poll.status);
                if (!error)
                    device->fAuthenticated = device->fRemembered = TRUE;
                else if (error == ERROR_DEVICE_NOT_CONNECTED && !adapter)
                    error = ERROR_NO_MORE_ITEMS;
                break;
            }
            if (poll.state == MIME_BT_PROMPT) {
                error = handle_prompt(&operation, &poll, adapter, address);
                if (error)
                    break;
                adapter = poll.adapter;
            }
            if (GetTickCount64() >= deadline) {
                error = ERROR_TIMEOUT;
                break;
            }
            Sleep(125);
        } while (TRUE);
    } __finally {
        BthControlClose(&operation);
        InterlockedExchange(&pairing, 0);
    }
    return error;
}

static DWORD authenticate(HANDLE radio, DWORD count, BLUETOOTH_DEVICE_INFO *devices, PWSTR passkey, ULONG length,
                          BOOL supported)
{
    if ((passkey && length > 16) || (count && !devices))
        return ERROR_INVALID_PARAMETER;
    BOOL all = TRUE;
    for (DWORD i = 0; i < count; i++) {
        if (devices[i].dwSize != sizeof(*devices))
            return ERROR_INVALID_PARAMETER;
        if (!devices[i].fAuthenticated)
            all = FALSE;
    }
    if (all)
        return ERROR_NO_MORE_ITEMS;
    ULONGLONG adapter = 0;
    DWORD error = radio ? BthHostAddress(radio, &adapter) : has_radio();
    if (error)
        return error;
    if (!supported || passkey)
        return ERROR_NOT_SUPPORTED;
    for (DWORD i = 0; i < count; i++)
        if (!devices[i].fAuthenticated && (!devices[i].Address.ullLong ||
            devices[i].Address.ullLong > MIME_BT_ADDRESS_MASK))
            return ERROR_INVALID_PARAMETER;
    for (DWORD i = 0; i < count; i++) {
        if (devices[i].fAuthenticated)
            continue;
        error = pair_device(adapter, &devices[i]);
        if (error)
            break;
    }
    return error;
}

DWORD WINAPI BluetoothAuthenticateDevice(HWND parent, HANDLE radio, BLUETOOTH_DEVICE_INFO *device, PWSTR passkey,
                                         ULONG passkey_length)
{
    return authenticate(radio, 1, device, passkey, passkey_length, TRUE);
}

DWORD WINAPI BluetoothAuthenticateDeviceEx(HWND parent, HANDLE radio, BLUETOOTH_DEVICE_INFO *device, PVOID oob,
                                           DWORD requirement)
{
    /* BlueZ negotiates the method with this agent. Required MITM and OOB
     * cannot be expressed for one Device1.Pair call. */
    BOOL supported = !oob && (requirement == 0 || requirement == 2 || requirement == 4 || requirement == 0xff);
    return authenticate(radio, 1, device, nullptr, 0, supported);
}

DWORD WINAPI BluetoothAuthenticateMultipleDevices(HWND parent, HANDLE radio, DWORD count,
                                                  BLUETOOTH_DEVICE_INFO *devices)
{
    return authenticate(radio, count, devices, nullptr, 0, TRUE);
}
