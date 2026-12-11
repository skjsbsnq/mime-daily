#ifndef MIME_BLUETOOTH_H
#define MIME_BLUETOOTH_H

#include <stdint.h>

#define MIME_BT_PATH L"\\\\.\\MimeBluetooth"
#define MIME_BT_IOCTL_ADDRESS 0x00412000u
#define MIME_BT_IOCTL_RADIOS  0x00412004u
#define MIME_BT_IOCTL_CONTROL 0x0041a008u /* FILE_WRITE_ACCESS */
#define MIME_BT_PAGE_RECORDS 14u
#define MIME_BT_MAX_RADIOS 32u
#define MIME_BT_MAX_DEVICES 256u
#define MIME_BT_ADDRESS_MASK UINT64_C(0xffffffffffff)
#define MIME_BT_WIN32_RETRY 1237u

/* CLOSE passes the driver's job ID directly so cleanup requires no buffer. */
enum {
    MIME_BT_LIST_RADIOS, MIME_BT_LIST_DEVICES,
    MIME_BT_INQUIRY, MIME_BT_PAIR, MIME_BT_DISCONNECT,
    MIME_BT_POLL, MIME_BT_REPLY, MIME_BT_CLOSE,
};
enum { MIME_BT_RUNNING, MIME_BT_PROMPT, MIME_BT_COMPLETE };
enum { MIME_BT_PIN = 1, MIME_BT_CONFIRM = 3, MIME_BT_DISPLAY = 4, MIME_BT_PASSKEY = 5 };
enum { MIME_BT_DENY, MIME_BT_ACCEPT };
enum { MIME_BT_CANCELLED = 0x100, MIME_BT_RADIO_GONE, MIME_BT_RETRY, MIME_BT_OVERFLOW, MIME_BT_NOT_CONNECTED };

/* Native BTH_DEVICE_INFO and the packed IOCTL_BTH_GET_LOCAL_INFO reply. */
typedef struct {
    uint32_t fields, reserved;
    uint64_t address;
    uint32_t device_class;
    char name[248];
    uint32_t padding;
} MimeBtDevice;

#pragma pack(push, 1)
typedef struct {
    MimeBtDevice device;
    uint32_t flags;
    uint16_t hci_revision;
    uint8_t hci_version;
    uint64_t lmp_features;
    uint16_t manufacturer, lmp_subversion;
    uint8_t lmp_version;
} MimeBtRadio;
#pragma pack(pop)

typedef struct {
    uint64_t adapter, generation;
    uint32_t offset, count, total, reserved;
    MimeBtDevice devices[MIME_BT_PAGE_RECORDS];
} MimeBtList;

typedef struct {
    uint64_t adapter, address, job, challenge;
    uint32_t op, seconds, state, status, method, value, accept, pin_length;
    char pin[16];
    MimeBtDevice device;
} MimeBtControl;

_Static_assert(sizeof(MimeBtDevice) == 272 && sizeof(MimeBtRadio) == 292, "Bluetooth IOCTL ABI");
_Static_assert(sizeof(MimeBtList) == 3840 && sizeof(MimeBtControl) == 352, "Bluetooth host ABI");

#endif
