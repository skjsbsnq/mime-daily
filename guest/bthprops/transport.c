#include "private.h"
#include <mime/abi.h>
#include "../lib/localrpc/client.h"
#define BTHSERV_CLIENT_ONLY
#define BTHGATT_CLIENT_ONLY
#include "bthserv/bthserv.h"

void *WINAPI MIDL_user_allocate(size_t size) { return LocalAlloc(LMEM_FIXED, size); }
void WINAPI MIDL_user_free(void *p) { LocalFree(p); }

DWORD BthCachedDevice(BLUETOOTH_DEVICE_INFO *info, BOOL write)
{
    handle_t binding;
    DWORD error = local_rpc_bind(BthServ_c_ifspec, L"bthserv", L"BthServ", &binding);
    if (error)
        return error;
    BTHSERV_HANDLE client = nullptr;
    LONG result = 0;
    BTHSERV_CLIENT_ID id = { GetCurrentProcessId(), GetCurrentThreadId() };
    BTHSERV_DEVICE_INFO wire = {sizeof(wire)};
    ULONGLONG address = info->Address.ullLong;
    __try {
        error = BthServ_Open(binding, &client, &result, id);
        if (!error && !result && !client)
            error = ERROR_INVALID_HANDLE;
        if (!error && !result) {
            if (write)
                error = BthServ_SetDeviceName(client, &result, &address, (unsigned short (*)[248])info->szName);
            else {
                error = BthServ_GetDeviceInfo(client, &result, BthServQueryCached, &address, &wire);
                if (!error && (result == (LONG)0x80070002 || result == (LONG)0x80070003)) {
                    wire.dwSize = sizeof(wire);
                    error = BthServ_GetDeviceInfo(client, &result, BthServQueryRemote, &address, &wire);
                    if (!error && result == (LONG)0x80070103)
                        result = (LONG)0x80070490; /* ERROR_NOT_FOUND */
                }
                if (!error && !result) {
                    _Static_assert(sizeof(*info) == sizeof(wire), "Bluetooth device info ABI");
                    memcpy(info, &wire, sizeof(wire));
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        error = __exception_code();
    }
    if (client) {
        __try {
            LONG closed;
            BthServ_Close(&client, &closed);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            RpcSsDestroyClientContext(&client);
        }
    }
    RpcBindingFree(&binding);
    return error ? error : (result & 0xffff);
}

static RPC_CLIENT_INTERFACE bluetooth_control = {
    .Length = sizeof(bluetooth_control), .InterfaceId = MIME_BT_RPC_INTERFACE,
    .TransferSyntax = MIME_BT_RPC_SYNTAX,
};

DWORD BthControlCall(BthOperation *op, MimeBtControl *control)
{
    RPC_MESSAGE message = {.Handle = op->binding, .DataRepresentation = NDR_LOCAL_DATA_REPRESENTATION,
                           .BufferLength = sizeof(MimeBtRpc), .RpcInterfaceInformation = &bluetooth_control};
    RPC_STATUS status = I_RpcGetBuffer(&message);
    if (status)
        return status;
    MimeBtRpc packet = {.control = *control};
    memcpy(packet.context, op->context, sizeof(packet.context));
    memcpy(message.Buffer, &packet, sizeof(packet));
    status = I_RpcSendReceive(&message);
    if (status)
        return status;
    if (message.BufferLength != sizeof(packet))
        status = ERROR_INVALID_DATA;
    else {
        memcpy(&packet, message.Buffer, sizeof(packet));
        memcpy(op->context, packet.context, sizeof(op->context));
        *control = packet.control;
        status = packet.error;
    }
    I_RpcFreeBuffer(&message);
    return status;
}

DWORD BthControlBegin(BthOperation *op, MimeBtControl *control)
{
    DWORD status = local_rpc_bind(&bluetooth_control, L"bthserv", L"BthServ", &op->binding);
    if (status)
        return status;
    status = RpcBindingSetOption(op->binding, RPC_C_OPT_CALL_TIMEOUT, 2000);
    if (!status)
        status = BthControlCall(op, control);
    if (status)
        RpcBindingFree(&op->binding);
    return status;
}

void BthControlClose(BthOperation *op)
{
    if (!op->binding)
        return;
    MimeBtControl close = {.op = MIME_BT_CLOSE};
    BthControlCall(op, &close);
    RpcBindingFree(&op->binding);
}

DWORD BthStatus(uint32_t status)
{
    switch (status) {
    case MIME_HC_STATUS_OK: return ERROR_SUCCESS;
    case MIME_HC_STATUS_NOT_FOUND: return ERROR_NOT_FOUND;
    case MIME_HC_STATUS_EXISTS: return ERROR_NO_MORE_ITEMS;
    case MIME_HC_STATUS_ACCESS_DENIED: return ERROR_ACCESS_DENIED;
    case MIME_HC_STATUS_INVALID: return ERROR_INVALID_PARAMETER;
    case MIME_HC_STATUS_UNSUPPORTED: return ERROR_NOT_SUPPORTED;
    case MIME_HC_STATUS_BUSY: return ERROR_BUSY;
    case MIME_HC_STATUS_NO_MEMORY: return ERROR_NOT_ENOUGH_MEMORY;
    case MIME_HC_STATUS_TIMEOUT: return ERROR_TIMEOUT;
    case MIME_BT_RADIO_GONE: case MIME_BT_NOT_CONNECTED: return ERROR_DEVICE_NOT_CONNECTED;
    case MIME_BT_CANCELLED: return ERROR_CANCELLED;
    case MIME_BT_OVERFLOW: return ERROR_BUFFER_OVERFLOW;
    default: return ERROR_GEN_FAILURE;
    }
}

static DWORD run_control(unsigned operation, ULONGLONG adapter, ULONGLONG address, unsigned seconds)
{
    BthOperation op = {};
    MimeBtControl request = {.op = operation, .adapter = adapter, .address = address, .seconds = seconds};
    DWORD error = BthControlBegin(&op, &request);
    if (error)
        return error;
    ULONGLONG deadline = GetTickCount64() + (seconds + 5) * 1000;
    do {
        MimeBtControl poll = {.op = MIME_BT_POLL};
        error = BthControlCall(&op, &poll);
        if (error)
            break;
        if (poll.state == MIME_BT_COMPLETE) {
            error = BthStatus(poll.status);
            break;
        }
        if (GetTickCount64() >= deadline) {
            error = ERROR_TIMEOUT;
            break;
        }
        Sleep(125);
    } while (TRUE);
    BthControlClose(&op);
    return error;
}

DWORD BthIssueInquiry(HANDLE radio, unsigned multiplier)
{
    if (!multiplier || multiplier > 48)
        return ERROR_INVALID_PARAMETER;
    ULONGLONG adapter;
    DWORD error = BthHostAddress(radio, &adapter);
    return error ? error : run_control(MIME_BT_INQUIRY, adapter, 0, (multiplier * 128 + 99) / 100);
}

DWORD BthDisconnect(HANDLE radio, const BLUETOOTH_ADDRESS *device)
{
    ULONGLONG adapter;
    DWORD error = BthHostAddress(radio, &adapter);
    return error ? error : run_control(MIME_BT_DISCONNECT, adapter, device->ullLong, 0);
}
