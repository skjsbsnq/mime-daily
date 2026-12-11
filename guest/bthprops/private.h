#ifndef MIME_BTHPROPS_PRIVATE_H
#define MIME_BTHPROPS_PRIVATE_H

#define BLUETOOTHAPI
#include <mime/win32/bluetoothapis.h>
#include "../lib/localrpc/bluetooth.h"

typedef struct {
    handle_t binding;
    uint32_t context[5];
} BthOperation;

DWORD BthHostRadios(ULONGLONG addresses[MIME_BT_MAX_RADIOS], DWORD *count);
DWORD BthHostAddress(HANDLE radio, ULONGLONG *address);
DWORD BthIssueInquiry(HANDLE radio, unsigned multiplier);
DWORD BthDisconnect(HANDLE radio, const BLUETOOTH_ADDRESS *device);
DWORD BthDeviceInfo(const MimeBtDevice *device, BLUETOOTH_DEVICE_INFO *out);
DWORD BthControlBegin(BthOperation *op, MimeBtControl *control);
DWORD BthControlCall(BthOperation *op, MimeBtControl *control);
void BthControlClose(BthOperation *op);
DWORD BthStatus(uint32_t status);

#endif
