#include "bthserv_private.h"
#include "../lib/localrpc/bluetooth.h"
#include "../lib/localrpc/caller.h"

/* The RPC runtime serializes calls on a connection and invokes rundown when
 * it closes. The list also lets SCM stop revoke live handles after call drain. */
typedef struct Operation {
    struct Operation *next;
    LOCAL_RPC_CALLER owner;
    HANDLE device;
} Operation;

static SRWLOCK operation_lock = SRWLOCK_INIT;
static Operation *operations;
static BOOL stopping;

static void WINAPI rundown(void *data)
{
    Operation *op = data;
    AcquireSRWLockExclusive(&operation_lock);
    Operation **link = &operations;
    while (*link && *link != op)
        link = &(*link)->next;
    if (*link)
        *link = op->next;
    if (op->device)
        CloseHandle(op->device);
    ReleaseSRWLockExclusive(&operation_lock);
    LocalFree(op);
}

static DWORD send_control(HANDLE device, MimeBtControl *control)
{
    DWORD bytes;
    if (!DeviceIoControl(device, MIME_BT_IOCTL_CONTROL, control, sizeof(*control), control, sizeof(*control),
                         &bytes, nullptr))
        return GetLastError();
    return bytes == sizeof(*control) ? ERROR_SUCCESS : ERROR_INVALID_DATA;
}

static DWORD begin_operation(const LOCAL_RPC_CALLER *caller, MimeBtControl *control, Operation **out)
{
    Operation *op = LocalAlloc(LMEM_FIXED, sizeof(*op));
    if (!op)
        return ERROR_OUTOFMEMORY;
    op->owner = *caller;
    op->device = CreateFileW(MIME_BT_PATH, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (op->device == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        LocalFree(op);
        return error;
    }
    AcquireSRWLockExclusive(&operation_lock);
    DWORD error = stopping ? ERROR_SERVICE_NOT_ACTIVE : send_control(op->device, control);
    if (!error) {
        op->next = operations;
        operations = op;
    }
    ReleaseSRWLockExclusive(&operation_lock);
    if (error) {
        CloseHandle(op->device);
        LocalFree(op);
    } else
        *out = op;
    return error;
}

static void __RPC_STUB dispatch(PRPC_MESSAGE message)
{
    MimeBtRpc packet;
    static const uint32_t null_context[5];
    if (message->DataRepresentation != NDR_LOCAL_DATA_REPRESENTATION || message->BufferLength != sizeof(packet))
        RpcRaiseException(RPC_X_BAD_STUB_DATA);
    memcpy(&packet, message->Buffer, sizeof(packet));
    LOCAL_RPC_CALLER caller;
    if (local_rpc_caller(message->Handle, &caller))
        RpcRaiseException(RPC_S_ACCESS_DENIED);
    BOOL begin = packet.control.op >= MIME_BT_INQUIRY && packet.control.op <= MIME_BT_DISCONNECT;
    BOOL closing = packet.control.op == MIME_BT_CLOSE;
    if (begin != !memcmp(packet.context, null_context, sizeof(null_context)) ||
        packet.control.op < MIME_BT_INQUIRY || packet.control.op > MIME_BT_CLOSE || packet.control.job)
        RpcRaiseException(RPC_X_BAD_STUB_DATA);

    NDR_SCONTEXT ctx = nullptr;
    Operation *op;
    if (!begin) {
        ctx = NDRSContextUnmarshallEx(message->Handle, packet.context, message->DataRepresentation);
        if (!ctx || !(op = ctx->userContext))
            RpcRaiseException(RPC_X_SS_CONTEXT_MISMATCH);
        if (memcmp(&caller, &op->owner, sizeof(caller)))
            RpcRaiseException(RPC_S_ACCESS_DENIED);
    }
    RPC_STATUS status = I_RpcGetBuffer(message);
    if (status)
        RpcRaiseException(status);
    if (packet.control.pin_length)
        RpcRaiseException(RPC_S_CANNOT_SUPPORT);
    if (begin) {
        ctx = NDRSContextUnmarshallEx(message->Handle, nullptr, message->DataRepresentation);
        op = nullptr;
        packet.error = begin_operation(&caller, &packet.control, &op);
        ctx->userContext = op;
    } else if (closing) {
        rundown(op);
        ctx->userContext = nullptr;
        packet.error = ERROR_SUCCESS;
    } else if (packet.control.op == MIME_BT_REPLY && packet.control.accept != MIME_BT_DENY) {
        /* Positive authentication responses require a private RPC channel. */
        packet.error = ERROR_NOT_SUPPORTED;
    } else
        packet.error = op->device ? send_control(op->device, &packet.control) : ERROR_SERVICE_NOT_ACTIVE;
    if (begin || closing)
        NDRSContextMarshallEx(message->Handle, ctx, packet.context, rundown);
    memset(packet.control.pin, 0, sizeof(packet.control.pin));
    memcpy(message->Buffer, &packet, sizeof(packet));
}

static RPC_DISPATCH_FUNCTION procedures[] = {dispatch};
static RPC_DISPATCH_TABLE table = {RTL_NUMBER_OF(procedures), procedures, 0};
static RPC_SERVER_INTERFACE interface = {
    .Length = sizeof(interface), .InterfaceId = MIME_BT_RPC_INTERFACE,
    .TransferSyntax = MIME_BT_RPC_SYNTAX, .DispatchTable = &table,
};

RPC_STATUS BthStartBluetoothControl(void)
{
    AcquireSRWLockExclusive(&operation_lock);
    stopping = FALSE;
    ReleaseSRWLockExclusive(&operation_lock);
    return I_RpcMimeRegisterLocalInterface(&interface, L"BthServ", sizeof(MimeBtRpc), local_rpc_authorize);
}

void BthStopBluetoothControl(void)
{
    AcquireSRWLockExclusive(&operation_lock);
    stopping = TRUE;
    ReleaseSRWLockExclusive(&operation_lock);
    RpcServerUnregisterIfEx(&interface, nullptr, 1);
    AcquireSRWLockExclusive(&operation_lock);
    for (Operation *op = operations; op; op = op->next) {
        if (op->device)
            CloseHandle(op->device);
        op->device = nullptr;
    }
    ReleaseSRWLockExclusive(&operation_lock);
}
