#ifndef MIME_LOCALRPC_BLUETOOTH_H
#define MIME_LOCALRPC_BLUETOOTH_H

#include <mime/bluetooth.h>
#include <mime/win32/rpcndr.h>

/* Mime's private BthServ control interface. Its fixed little-endian message
 * runs over the same authenticated endpoint as the Windows BthServ interface. */
#define MIME_BT_RPC_INTERFACE {{0x70817438,0xc0ba,0x4ca5,{0xa2,0xd0,0x65,0x64,0x37,0x47,0x61,0x05}}, {1,0}}
#define MIME_BT_RPC_SYNTAX {{0x8a885d04,0x1ceb,0x11c9,{0x9f,0xe8,0x08,0x00,0x2b,0x10,0x48,0x60}}, {2,0}}

typedef struct {
    uint32_t error;
    uint32_t context[5];
    MimeBtControl control;
} MimeBtRpc;

_Static_assert(sizeof(MimeBtRpc) == 376, "Bluetooth RPC ABI");
#endif
