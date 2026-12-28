#define WINUSBAPI
#include <mime/win32/winusb.h>
#include <mime/ntapi.h>

#define IOCTL_WINUSB_GET_DESCRIPTOR 0x0350C004u
#define IOCTL_WINUSB_SET_CURRENT_ALT_SETTING 0x0350C008u
#define IOCTL_WINUSB_SET_PIPE_POLICY 0x0350C00Cu
#define IOCTL_WINUSB_READ_PIPE 0x0350401Eu
#define IOCTL_WINUSB_WRITE_PIPE 0x03508021u
#define IOCTL_WINUSB_RESET_PIPE 0x0350C024u
#define IOCTL_WINUSB_ABORT_PIPE 0x0350C028u
#define IOCTL_WINUSB_SET_POWER_POLICY 0x0350C02Cu
#define IOCTL_WINUSB_CONTROL_TRANSFER 0x0350C03Au
#define IOCTL_WINUSB_FLUSH_PIPE 0x03504048u
#define IOCTL_WINUSB_QUERY_DEVICE_INFO 0x0350C04Cu
#define IOCTL_WINUSB_GET_PIPE_POLICY 0x0350C050u
#define IOCTL_WINUSB_GET_POWER_POLICY 0x0350C058u
#define IOCTL_WINUSB_GET_CURRENT_ALT_SETTING 0x0350C05Cu
#define IOCTL_WINUSB_INITIALIZE 0x0350C068u
#define IOCTL_WINUSB_REGISTER_ISOCH 0x0350C070u
#define IOCTL_WINUSB_READ_ISOCH 0x03504074u
#define IOCTL_WINUSB_WRITE_ISOCH 0x03508078u
#define IOCTL_WINUSB_GET_CURRENT_FRAME 0x0350407Cu
#define IOCTL_WINUSB_START_TIME_SYNC 0x0350C080u
#define IOCTL_WINUSB_GET_FRAME_AND_QPC 0x0350C084u
#define IOCTL_WINUSB_STOP_TIME_SYNC 0x0350C088u

#define USB_CONFIGURATION_DESCRIPTOR_TYPE 0x02
#define USB_ENDPOINT_DESCRIPTOR_TYPE 0x05

#define WINUSB_IFACE_MAGIC 0x55425357u
#define WINUSB_ISOCH_MAGIC 0x49534F43u
#define WINUSB_MAX_INTERFACES 32u

typedef struct PIPE_INFORMATION {
  UCHAR PipeType;
  UCHAR PipeId;
  USHORT MaximumPacketSize;
  UCHAR Interval;
} PIPE_INFORMATION;

typedef struct PIPE_INFORMATION_EX {
  ULONG PipeType;
  UCHAR PipeId;
  USHORT MaximumPacketSize;
  UCHAR Interval;
  ULONG MaximumBytesPerInterval;
} PIPE_INFORMATION_EX;

#pragma pack(push, 1)
typedef struct USB_ENDPOINT_DESCRIPTOR_ {
  UCHAR bLength;
  UCHAR bDescriptorType;
  UCHAR bEndpointAddress;
  UCHAR bmAttributes;
  USHORT wMaxPacketSize;
  UCHAR bInterval;
} USB_ENDPOINT_DESCRIPTOR_;

typedef struct WINUSB_PIPE_REQ {
  UCHAR InterfaceIndex;
  UCHAR PipeId;
} WINUSB_PIPE_REQ;

typedef struct WINUSB_PIPE_POLICY_REQ {
  UCHAR InterfaceIndex;
  UCHAR PipeId;
  USHORT Reserved;
  ULONG PolicyType;
} WINUSB_PIPE_POLICY_REQ;

typedef struct WINUSB_DESC_REQ {
  UCHAR InterfaceIndex;
  UCHAR DescriptorType;
  UCHAR Index;
  UCHAR Reserved;
  USHORT LanguageId;
} WINUSB_DESC_REQ;

typedef struct WINUSB_CTRL_REQ {
  UCHAR InterfaceIndex;
  WINUSB_SETUP_PACKET Setup;
} WINUSB_CTRL_REQ;

typedef struct WINUSB_ISOCH_REQ {
  UCHAR InterfaceIndex;
  UCHAR PipeId;
  UCHAR Asap;
  UCHAR ContinueStream;
  ULONG Offset;
  ULONG Length;
  ULONG FrameNumber;
  ULONG PacketCount;
} WINUSB_ISOCH_REQ;
#pragma pack(pop)

typedef struct WINUSB_INTERFACE WINUSB_INTERFACE;

typedef struct WINUSB_DEVICE {
  HANDLE DeviceHandle;
  volatile LONG RefCount;
  PUSB_CONFIGURATION_DESCRIPTOR ConfigDesc;
  ULONG ConfigDescLength;
  WINUSB_INTERFACE *Interfaces[WINUSB_MAX_INTERFACES];
} WINUSB_DEVICE;

struct WINUSB_INTERFACE {
  WINUSB_INTERFACE *Next;
  DWORD Magic;
  volatile LONG RefCount;
  WINUSB_DEVICE *Device;
  PUSB_INTERFACE_DESCRIPTOR Descriptor;
  UCHAR InterfaceIndex;
  UCHAR CurrentAltSetting;
};

typedef struct WINUSB_ISOCH_BUFFER {
  struct WINUSB_ISOCH_BUFFER *Next;
  DWORD Magic;
  WINUSB_INTERFACE *Interface;
  UCHAR PipeId;
  PUCHAR Buffer;
  ULONG Length;
  OVERLAPPED RegOverlapped;
  ULONG Active;
  CONDITION_VARIABLE Idle;
} WINUSB_ISOCH_BUFFER;

static SRWLOCK g_winusb_lock = SRWLOCK_INIT;
static WINUSB_INTERFACE *g_ifaces;
static WINUSB_ISOCH_BUFFER *g_isochs;

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved)
{
  (void)module;
  (void)reserved;
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(module);
  }

  return TRUE;
}

static BOOL winusb_sync_ioctl(
  HANDLE device,
  DWORD code,
  PVOID in_buf,
  DWORD in_len,
  PVOID out_buf,
  DWORD out_len,
  LPDWORD returned
) {
  DWORD local_ret = 0;
  LPDWORD out_ret = returned ? returned : &local_ret;
  *out_ret = 0;

  OVERLAPPED ov = {};
  ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!ov.hEvent) {
    return FALSE;
  }

  BOOL ok = DeviceIoControl(
    device, code, in_buf, in_len, out_buf, out_len, out_ret, &ov
  );
  if (!ok && GetLastError() == ERROR_IO_PENDING) {
    ok = GetOverlappedResult(device, &ov, out_ret, TRUE);
  }

  DWORD err = ok ? ERROR_SUCCESS : GetLastError();
  CloseHandle(ov.hEvent);
  if (!ok) {
    SetLastError(err);
  }

  return ok;
}

static BOOL winusb_ioctl(
  HANDLE device,
  DWORD code,
  PVOID in_buf,
  DWORD in_len,
  PVOID out_buf,
  DWORD out_len,
  LPDWORD returned,
  LPOVERLAPPED overlapped
) {
  if (overlapped) {
    DWORD local_ret = 0;
    return DeviceIoControl(
      device,
      code,
      in_buf,
      in_len,
      out_buf,
      out_len,
      returned ? returned : &local_ret,
      overlapped
    );
  }

  return winusb_sync_ioctl(
    device, code, in_buf, in_len, out_buf, out_len, returned
  );
}

/* The list owns one reference. Each lookup holds another until the call returns. */
static void winusb_release_iface(WINUSB_INTERFACE **held)
{
  WINUSB_INTERFACE *iface = *held;
  if (!iface || InterlockedDecrement(&iface->RefCount)) {
    return;
  }

  DWORD err = GetLastError();
  WINUSB_DEVICE *dev = iface->Device;
  if (InterlockedDecrement(&dev->RefCount) == 0) {
    if (dev->ConfigDesc) {
      HeapFree(GetProcessHeap(), 0, dev->ConfigDesc);
    }
    HeapFree(GetProcessHeap(), 0, dev);
  }
  HeapFree(GetProcessHeap(), 0, iface);
  SetLastError(err);
}

static WINUSB_INTERFACE *winusb_lookup_iface(WINUSB_INTERFACE_HANDLE handle)
{
  if (!handle) {
    return nullptr;
  }

  AcquireSRWLockShared(&g_winusb_lock);
  WINUSB_INTERFACE *found = nullptr;
  for (WINUSB_INTERFACE *it = g_ifaces; it; it = it->Next) {
    if (it == handle && it->Magic == WINUSB_IFACE_MAGIC) {
      InterlockedIncrement(&it->RefCount);
      found = it;
      break;
    }
  }
  ReleaseSRWLockShared(&g_winusb_lock);
  return found;
}

static WINUSB_ISOCH_BUFFER *winusb_lookup_isoch(PVOID handle)
{
  if (!handle) {
    return nullptr;
  }

  AcquireSRWLockExclusive(&g_winusb_lock);
  WINUSB_ISOCH_BUFFER *found = nullptr;
  for (WINUSB_ISOCH_BUFFER *it = g_isochs; it; it = it->Next) {
    if (it == handle && it->Magic == WINUSB_ISOCH_MAGIC) {
      it->Active++;
      found = it;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_winusb_lock);
  return found;
}

static void winusb_release_isoch(WINUSB_ISOCH_BUFFER **held)
{
  WINUSB_ISOCH_BUFFER *buf = *held;
  if (!buf) {
    return;
  }

  DWORD err = GetLastError();
  AcquireSRWLockExclusive(&g_winusb_lock);
  if (!--buf->Active && !buf->Magic) {
    WakeConditionVariable(&buf->Idle);
  }
  ReleaseSRWLockExclusive(&g_winusb_lock);
  SetLastError(err);
}

static BOOL winusb_register_iface(WINUSB_INTERFACE *iface)
{
  WINUSB_DEVICE *dev = iface->Device;
  AcquireSRWLockExclusive(&g_winusb_lock);
  if (dev->Interfaces[iface->InterfaceIndex]) {
    ReleaseSRWLockExclusive(&g_winusb_lock);
    return FALSE;
  }
  InterlockedIncrement(&dev->RefCount);
  dev->Interfaces[iface->InterfaceIndex] = iface;
  iface->RefCount = 1;
  iface->Next = g_ifaces;
  g_ifaces = iface;
  ReleaseSRWLockExclusive(&g_winusb_lock);
  return TRUE;
}

PUSB_COMMON_DESCRIPTOR WINAPI WinUsb_ParseDescriptors(
  PVOID buffer, ULONG length, PVOID start, LONG type
) {
  if (!buffer || !start || (BYTE *)start < (BYTE *)buffer) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  BYTE *end = (BYTE *)buffer + length;
  BYTE *at = (BYTE *)start;
  while (at < end && end - at >= 2) {
    if (at[1] == type) {
      return (PUSB_COMMON_DESCRIPTOR)at;
    }

    if (!at[0] || at + at[0] < at) {
      break;
    }

    at += at[0];
  }

  SetLastError(ERROR_NOT_FOUND);
  return nullptr;
}

PUSB_INTERFACE_DESCRIPTOR WINAPI WinUsb_ParseConfigurationDescriptor(
  PUSB_CONFIGURATION_DESCRIPTOR config,
  PVOID start,
  LONG number,
  LONG alternate,
  LONG klass,
  LONG subclass,
  LONG protocol
) {
  if (!config || !start) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }

  BYTE *end = (BYTE *)config + config->wTotalLength;
  for (;;) {
    BYTE *found = (BYTE *)WinUsb_ParseDescriptors(
      config, config->wTotalLength, start, USB_INTERFACE_DESCRIPTOR_TYPE
    );
    if (!found) {
      break;
    }

    SIZE_T left = (SIZE_T)(end - found);
    BOOL match = TRUE;
    if (number != -1 && (left < 3 || found[2] != number)) {
      match = FALSE;
    }

    if (alternate != -1 && (left < 4 || found[3] != alternate)) {
      match = FALSE;
    }

    if (klass != -1 && (left < 6 || found[5] != klass)) {
      match = FALSE;
    }

    if (subclass != -1 && (left < 7 || found[6] != subclass)) {
      match = FALSE;
    }

    if (protocol != -1 && (left < 8 || found[7] != protocol)) {
      match = FALSE;
    }

    if (match) {
      return (PUSB_INTERFACE_DESCRIPTOR)found;
    }

    if (!found[0]) {
      break;
    }

    start = found + found[0];
  }

  SetLastError(ERROR_NOT_FOUND);
  return nullptr;
}

BOOL WINAPI WinUsb_Initialize(HANDLE device, PWINUSB_INTERFACE_HANDLE handle)
{
  if (!handle) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  *handle = nullptr;

  IO_STATUS_BLOCK iosb;
  FILE_MODE_INFORMATION mode = {};
  if (!device || device == INVALID_HANDLE_VALUE ||
      !NT_SUCCESS(
        NtQueryInformationFile(
          device, &iosb, &mode, sizeof(mode), FileModeInformation
        )
      ) ||
      (mode.Mode & FILE_SYNCHRONOUS_IO_NONALERT)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  USHORT version = 0x100;
  USHORT answer = 0;
  DWORD returned = 0;
  if (!winusb_sync_ioctl(
        device,
        IOCTL_WINUSB_INITIALIZE,
        &version,
        sizeof(version),
        &answer,
        sizeof(answer),
        &returned
      )) {
    return FALSE;
  }

  WINUSB_DEVICE *dev = (WINUSB_DEVICE *)HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(WINUSB_DEVICE)
  );
  if (!dev) {
    SetLastError(ERROR_OUTOFMEMORY);
    return FALSE;
  }

  WINUSB_INTERFACE *iface = (WINUSB_INTERFACE *)HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(WINUSB_INTERFACE)
  );
  if (!iface) {
    HeapFree(GetProcessHeap(), 0, dev);
    SetLastError(ERROR_OUTOFMEMORY);
    return FALSE;
  }

  dev->DeviceHandle = device;

  WINUSB_DESC_REQ desc_req = {};
  desc_req.DescriptorType = USB_CONFIGURATION_DESCRIPTOR_TYPE;
  USB_CONFIGURATION_DESCRIPTOR hdr = {};
  if (winusb_sync_ioctl(
        device,
        IOCTL_WINUSB_GET_DESCRIPTOR,
        &desc_req,
        sizeof(desc_req),
        &hdr,
        sizeof(hdr),
        &returned
      ) &&
      hdr.wTotalLength >= sizeof(hdr)) {
    PUSB_CONFIGURATION_DESCRIPTOR full =
      (PUSB_CONFIGURATION_DESCRIPTOR)HeapAlloc(
        GetProcessHeap(), HEAP_ZERO_MEMORY, hdr.wTotalLength
      );
    if (full) {
      if (winusb_sync_ioctl(
            device,
            IOCTL_WINUSB_GET_DESCRIPTOR,
            &desc_req,
            sizeof(desc_req),
            full,
            hdr.wTotalLength,
            &returned
          )) {
        dev->ConfigDesc = full;
        dev->ConfigDescLength = hdr.wTotalLength;
      }
      else {
        HeapFree(GetProcessHeap(), 0, full);
      }
    }
  }

  iface->Magic = WINUSB_IFACE_MAGIC;
  iface->Device = dev;
  iface->InterfaceIndex = 0;
  if (dev->ConfigDesc) {
    iface->Descriptor = WinUsb_ParseConfigurationDescriptor(
      dev->ConfigDesc, dev->ConfigDesc, -1, 0, -1, -1, -1
    );
  }

  winusb_register_iface(iface);
  *handle = iface;
  return TRUE;
}

BOOL WINAPI WinUsb_Free(WINUSB_INTERFACE_HANDLE handle)
{
  if (!handle) {
    return TRUE;
  }

  WINUSB_INTERFACE *victim = nullptr;
  AcquireSRWLockExclusive(&g_winusb_lock);
  for (WINUSB_INTERFACE **pp = &g_ifaces; *pp; pp = &(*pp)->Next) {
    if (*pp == handle && (*pp)->Magic == WINUSB_IFACE_MAGIC) {
      victim = *pp;
      *pp = victim->Next;
      victim->Magic = 0;
      victim->Device->Interfaces[victim->InterfaceIndex] = nullptr;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_winusb_lock);

  if (!victim) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  winusb_release_iface(&victim);
  return TRUE;
}

BOOL WINAPI WinUsb_ControlTransfer(
  WINUSB_INTERFACE_HANDLE handle,
  WINUSB_SETUP_PACKET setup,
  PUCHAR buffer,
  ULONG length,
  PULONG transferred,
  LPOVERLAPPED overlapped
) {
  if (transferred) {
    *transferred = 0;
  }

  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  WINUSB_CTRL_REQ req;
  req.InterfaceIndex = iface->InterfaceIndex;
  req.Setup = setup;
  return winusb_ioctl(
    iface->Device->DeviceHandle,
    IOCTL_WINUSB_CONTROL_TRANSFER,
    &req,
    sizeof(req),
    buffer,
    length,
    transferred,
    overlapped
  );
}

BOOL WINAPI WinUsb_AbortPipeAsync(
  WINUSB_INTERFACE_HANDLE handle, UCHAR pipe, LPOVERLAPPED overlapped
) {
  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  WINUSB_PIPE_REQ req = { iface->InterfaceIndex, pipe };
  return winusb_ioctl(
    iface->Device->DeviceHandle,
    IOCTL_WINUSB_ABORT_PIPE,
    &req,
    sizeof(req),
    nullptr,
    0,
    nullptr,
    overlapped
  );
}

BOOL WINAPI WinUsb_AbortPipe(WINUSB_INTERFACE_HANDLE handle, UCHAR pipe)
{
  return WinUsb_AbortPipeAsync(handle, pipe, nullptr);
}

BOOL WINAPI WinUsb_FlushPipe(WINUSB_INTERFACE_HANDLE handle, UCHAR pipe)
{
  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  WINUSB_PIPE_REQ req = { iface->InterfaceIndex, pipe };
  return winusb_sync_ioctl(
    iface->Device->DeviceHandle,
    IOCTL_WINUSB_FLUSH_PIPE,
    &req,
    sizeof(req),
    nullptr,
    0,
    nullptr
  );
}

BOOL WINAPI WinUsb_ResetPipeAsync(
  WINUSB_INTERFACE_HANDLE handle, UCHAR pipe, LPOVERLAPPED overlapped
) {
  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  WINUSB_PIPE_REQ req = { iface->InterfaceIndex, pipe };
  return winusb_ioctl(
    iface->Device->DeviceHandle,
    IOCTL_WINUSB_RESET_PIPE,
    &req,
    sizeof(req),
    nullptr,
    0,
    nullptr,
    overlapped
  );
}

BOOL WINAPI WinUsb_ResetPipe(WINUSB_INTERFACE_HANDLE handle, UCHAR pipe)
{
  return WinUsb_ResetPipeAsync(handle, pipe, nullptr);
}

BOOL WINAPI WinUsb_GetAdjustedFrameNumber(PULONG frame, LARGE_INTEGER stamp)
{
  LARGE_INTEGER count = {};
  LARGE_INTEGER frequency = {};
  if (!frame) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (!QueryPerformanceCounter(&count) ||
      !QueryPerformanceFrequency(&frequency) ||
      frequency.QuadPart == 0) {
    return FALSE;
  }

  LONGLONG elapsed =
    1000 * (count.QuadPart - stamp.QuadPart) / frequency.QuadPart;
  if (elapsed > 1000) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  *frame += (ULONG)elapsed;
  return TRUE;
}

BOOL WINAPI WinUsb_GetAssociatedInterface(
  WINUSB_INTERFACE_HANDLE handle,
  UCHAR index,
  PWINUSB_INTERFACE_HANDLE associated
) {
  if (!associated) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  *associated = nullptr;
  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface || iface->InterfaceIndex != 0) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  ULONG slot = (ULONG)index + 1u;
  WINUSB_DEVICE *dev = iface->Device;
  if (!dev->ConfigDesc || slot >= dev->ConfigDesc->bNumInterfaces ||
      slot >= WINUSB_MAX_INTERFACES) {
    SetLastError(ERROR_NO_MORE_ITEMS);
    return FALSE;
  }

  PUSB_INTERFACE_DESCRIPTOR desc = nullptr;
  PVOID cursor = dev->ConfigDesc;
  for (ULONG seen = 0; seen <= slot; seen++) {
    desc = WinUsb_ParseConfigurationDescriptor(
      dev->ConfigDesc, cursor, -1, 0, -1, -1, -1
    );
    if (!desc) {
      SetLastError(ERROR_NO_MORE_ITEMS);
      return FALSE;
    }

    cursor = (BYTE *)desc + desc->bLength;
  }

  WINUSB_INTERFACE *child = (WINUSB_INTERFACE *)HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(WINUSB_INTERFACE)
  );
  if (!child) {
    SetLastError(ERROR_OUTOFMEMORY);
    return FALSE;
  }

  child->Magic = WINUSB_IFACE_MAGIC;
  child->Device = dev;
  child->Descriptor = desc;
  child->InterfaceIndex = (UCHAR)slot;
  if (!winusb_register_iface(child)) {
    HeapFree(GetProcessHeap(), 0, child);
    SetLastError(ERROR_ALREADY_EXISTS);
    return FALSE;
  }
  *associated = child;
  return TRUE;
}

BOOL WINAPI WinUsb_GetCurrentAlternateSetting(
  WINUSB_INTERFACE_HANDLE handle, PUCHAR setting
) {
  if (!setting) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  UCHAR idx = iface->InterfaceIndex;
  UCHAR alt = 0;
  DWORD returned = 0;
  if (!winusb_sync_ioctl(
        iface->Device->DeviceHandle,
        IOCTL_WINUSB_GET_CURRENT_ALT_SETTING,
        &idx,
        sizeof(idx),
        &alt,
        sizeof(alt),
        &returned
      )) {
    return FALSE;
  }

  iface->CurrentAltSetting = alt;
  *setting = alt;
  return TRUE;
}

BOOL WINAPI WinUsb_SetCurrentAlternateSettingAsync(
  WINUSB_INTERFACE_HANDLE handle, UCHAR setting, LPOVERLAPPED overlapped
) {
  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  UCHAR req[2] = { iface->InterfaceIndex, setting };
  BOOL ok = winusb_ioctl(
    iface->Device->DeviceHandle,
    IOCTL_WINUSB_SET_CURRENT_ALT_SETTING,
    req,
    sizeof(req),
    nullptr,
    0,
    nullptr,
    overlapped
  );
  if (ok) {
    iface->CurrentAltSetting = setting;
  }

  return ok;
}

BOOL WINAPI WinUsb_SetCurrentAlternateSetting(
  WINUSB_INTERFACE_HANDLE handle, UCHAR setting
) {
  return WinUsb_SetCurrentAlternateSettingAsync(handle, setting, nullptr);
}

BOOL WINAPI WinUsb_GetCurrentFrameNumber(
  WINUSB_INTERFACE_HANDLE handle, PULONG frame, LARGE_INTEGER *stamp
) {
  if (!frame || !stamp) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  struct {
    LARGE_INTEGER TimeStamp;
    ULONG FrameNumber;
  } out = {};
  DWORD returned = 0;
  if (!winusb_sync_ioctl(
        iface->Device->DeviceHandle,
        IOCTL_WINUSB_GET_CURRENT_FRAME,
        nullptr,
        0,
        &out,
        sizeof(out),
        &returned
      )) {
    return FALSE;
  }

  *frame = out.FrameNumber;
  *stamp = out.TimeStamp;
  return TRUE;
}

BOOL WINAPI WinUsb_GetCurrentFrameNumberAndQpc(
  WINUSB_INTERFACE_HANDLE handle, PVOID info
) {
  if (!handle || !info) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  return winusb_sync_ioctl(
    iface->Device->DeviceHandle,
    IOCTL_WINUSB_GET_FRAME_AND_QPC,
    info,
    32,
    info,
    32,
    nullptr
  );
}

BOOL WINAPI WinUsb_StartTrackingForTimeSync(
  WINUSB_INTERFACE_HANDLE handle, PVOID info
) {
  if (!handle || !info) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  return winusb_sync_ioctl(
    iface->Device->DeviceHandle,
    IOCTL_WINUSB_START_TIME_SYNC,
    info,
    16,
    info,
    16,
    nullptr
  );
}

BOOL WINAPI WinUsb_StopTrackingForTimeSync(
  WINUSB_INTERFACE_HANDLE handle, PVOID info
) {
  if (!handle || !info) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  return winusb_sync_ioctl(
    iface->Device->DeviceHandle,
    IOCTL_WINUSB_STOP_TIME_SYNC,
    info,
    16,
    nullptr,
    0,
    nullptr
  );
}

BOOL WINAPI WinUsb_GetDescriptor(
  WINUSB_INTERFACE_HANDLE handle,
  UCHAR type,
  UCHAR index,
  USHORT language,
  PUCHAR buffer,
  ULONG length,
  PULONG transferred
) {
  if (transferred) {
    *transferred = 0;
  }

  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  WINUSB_DESC_REQ req = {};
  req.InterfaceIndex = iface->InterfaceIndex;
  req.DescriptorType = type;
  req.Index = index;
  req.LanguageId = language;
  return winusb_sync_ioctl(
    iface->Device->DeviceHandle,
    IOCTL_WINUSB_GET_DESCRIPTOR,
    &req,
    sizeof(req),
    buffer,
    length,
    transferred
  );
}

BOOL WINAPI WinUsb_GetOverlappedResult(
  WINUSB_INTERFACE_HANDLE handle,
  LPOVERLAPPED overlapped,
  LPDWORD transferred,
  BOOL wait
) {
  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  return GetOverlappedResult(
    iface->Device->DeviceHandle, overlapped, transferred, wait
  );
}

BOOL WINAPI WinUsb_GetPipePolicy(
  WINUSB_INTERFACE_HANDLE handle,
  UCHAR pipe,
  ULONG policy,
  PULONG length,
  PVOID value
) {
  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  if (!length || (*length > 0 && !value)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WINUSB_PIPE_POLICY_REQ req = {};
  req.InterfaceIndex = iface->InterfaceIndex;
  req.PipeId = pipe;
  req.PolicyType = policy;
  DWORD returned = 0;
  BOOL ok = winusb_sync_ioctl(
    iface->Device->DeviceHandle,
    IOCTL_WINUSB_GET_PIPE_POLICY,
    &req,
    sizeof(req),
    value,
    *length,
    &returned
  );
  if (ok) {
    *length = returned;
  }

  return ok;
}

BOOL WINAPI WinUsb_SetPipePolicy(
  WINUSB_INTERFACE_HANDLE handle,
  UCHAR pipe,
  ULONG policy,
  ULONG length,
  PVOID value
) {
  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  if ((length && !value) || length > 0xFFFFFFFFu - sizeof(WINUSB_PIPE_POLICY_REQ)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  BYTE stack_buf[64];
  ULONG total = (ULONG)sizeof(WINUSB_PIPE_POLICY_REQ) + length;
  BYTE *buf = stack_buf;
  if (total > sizeof(stack_buf)) {
    buf = (BYTE *)HeapAlloc(GetProcessHeap(), 0, total);
    if (!buf) {
      SetLastError(ERROR_OUTOFMEMORY);
      return FALSE;
    }
  }

  WINUSB_PIPE_POLICY_REQ *req = (WINUSB_PIPE_POLICY_REQ *)buf;
  req->InterfaceIndex = iface->InterfaceIndex;
  req->PipeId = pipe;
  req->Reserved = 0;
  req->PolicyType = policy;
  if (length > 0) {
    memcpy(buf + sizeof(WINUSB_PIPE_POLICY_REQ), value, length);
  }

  BOOL ok = winusb_sync_ioctl(
    iface->Device->DeviceHandle,
    IOCTL_WINUSB_SET_PIPE_POLICY,
    buf,
    total,
    nullptr,
    0,
    nullptr
  );
  if (buf != stack_buf) {
    DWORD err = ok ? ERROR_SUCCESS : GetLastError();
    HeapFree(GetProcessHeap(), 0, buf);
    if (!ok) {
      SetLastError(err);
    }
  }

  return ok;
}

BOOL WINAPI WinUsb_GetPowerPolicy(
  WINUSB_INTERFACE_HANDLE handle, ULONG policy, PULONG length, PVOID value
) {
  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  if (!length || (*length > 0 && !value)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  DWORD returned = 0;
  BOOL ok = winusb_sync_ioctl(
    iface->Device->DeviceHandle,
    IOCTL_WINUSB_GET_POWER_POLICY,
    &policy,
    sizeof(policy),
    value,
    *length,
    &returned
  );
  if (ok) {
    *length = returned;
  }

  return ok;
}

BOOL WINAPI WinUsb_SetPowerPolicy(
  WINUSB_INTERFACE_HANDLE handle, ULONG policy, ULONG length, PVOID value
) {
  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  if ((length && !value) || length > 0xFFFFFFFFu - sizeof(ULONG)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  BYTE stack_buf[64];
  ULONG total = (ULONG)sizeof(ULONG) + length;
  BYTE *buf = stack_buf;
  if (total > sizeof(stack_buf)) {
    buf = (BYTE *)HeapAlloc(GetProcessHeap(), 0, total);
    if (!buf) {
      SetLastError(ERROR_OUTOFMEMORY);
      return FALSE;
    }
  }

  memcpy(buf, &policy, sizeof(policy));
  if (length > 0) {
    memcpy(buf + sizeof(policy), value, length);
  }

  BOOL ok = winusb_sync_ioctl(
    iface->Device->DeviceHandle,
    IOCTL_WINUSB_SET_POWER_POLICY,
    buf,
    total,
    nullptr,
    0,
    nullptr
  );
  if (buf != stack_buf) {
    DWORD err = ok ? ERROR_SUCCESS : GetLastError();
    HeapFree(GetProcessHeap(), 0, buf);
    if (!ok) {
      SetLastError(err);
    }
  }

  return ok;
}

BOOL WINAPI WinUsb_QueryDeviceInformation(
  WINUSB_INTERFACE_HANDLE handle, ULONG type, PULONG length, PVOID buffer
) {
  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  if (!length || (*length > 0 && !buffer)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  DWORD returned = 0;
  BOOL ok = winusb_sync_ioctl(
    iface->Device->DeviceHandle,
    IOCTL_WINUSB_QUERY_DEVICE_INFO,
    &type,
    sizeof(type),
    buffer,
    *length,
    &returned
  );
  if (ok) {
    *length = returned;
  }

  return ok;
}

BOOL WINAPI WinUsb_QueryInterfaceSettings(
  WINUSB_INTERFACE_HANDLE handle,
  UCHAR alternate,
  PUSB_INTERFACE_DESCRIPTOR descriptor
) {
  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  if (!descriptor) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (!iface->Device->ConfigDesc || !iface->Descriptor) {
    SetLastError(ERROR_NO_MORE_ITEMS);
    return FALSE;
  }

  PUSB_INTERFACE_DESCRIPTOR found = WinUsb_ParseConfigurationDescriptor(
    iface->Device->ConfigDesc,
    iface->Device->ConfigDesc,
    iface->Descriptor->bInterfaceNumber,
    alternate,
    -1,
    -1,
    -1
  );
  if (!found) {
    SetLastError(ERROR_NO_MORE_ITEMS);
    return FALSE;
  }

  *descriptor = *found;
  return TRUE;
}

static USB_ENDPOINT_DESCRIPTOR_ *winusb_find_endpoint(
  WINUSB_INTERFACE *iface, UCHAR alternate, UCHAR index
) {
  if (!iface->Device->ConfigDesc || !iface->Descriptor) {
    return nullptr;
  }

  PUSB_INTERFACE_DESCRIPTOR alt = WinUsb_ParseConfigurationDescriptor(
    iface->Device->ConfigDesc,
    iface->Device->ConfigDesc,
    iface->Descriptor->bInterfaceNumber,
    alternate,
    -1,
    -1,
    -1
  );
  if (!alt || index >= alt->bNumEndpoints) {
    return nullptr;
  }

  BYTE *end = (BYTE *)iface->Device->ConfigDesc +
    iface->Device->ConfigDesc->wTotalLength;
  BYTE *at = (BYTE *)alt + alt->bLength;
  UCHAR seen = 0;
  while (at < end && end - at >= 2) {
    if (at[1] == USB_INTERFACE_DESCRIPTOR_TYPE) {
      break;
    }

    if (at[1] == USB_ENDPOINT_DESCRIPTOR_TYPE &&
        at[0] >= sizeof(USB_ENDPOINT_DESCRIPTOR_)) {
      if (seen == index) {
        return (USB_ENDPOINT_DESCRIPTOR_ *)at;
      }

      seen++;
    }

    if (!at[0] || at + at[0] < at) {
      break;
    }

    at += at[0];
  }

  return nullptr;
}

BOOL WINAPI WinUsb_QueryPipe(
  WINUSB_INTERFACE_HANDLE handle,
  UCHAR alternate,
  UCHAR index,
  PIPE_INFORMATION *info
) {
  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  if (!info) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  USB_ENDPOINT_DESCRIPTOR_ *ep = winusb_find_endpoint(iface, alternate, index);
  if (!ep) {
    SetLastError(ERROR_NO_MORE_ITEMS);
    return FALSE;
  }

  info->PipeType = (UCHAR)(ep->bmAttributes & 3u);
  info->PipeId = ep->bEndpointAddress;
  info->MaximumPacketSize = ep->wMaxPacketSize;
  info->Interval = ep->bInterval;
  return TRUE;
}

BOOL WINAPI WinUsb_QueryPipeEx(
  WINUSB_INTERFACE_HANDLE handle,
  UCHAR alternate,
  UCHAR index,
  PIPE_INFORMATION_EX *info
) {
  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  if (!info) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  USB_ENDPOINT_DESCRIPTOR_ *ep = winusb_find_endpoint(iface, alternate, index);
  if (!ep) {
    SetLastError(ERROR_NO_MORE_ITEMS);
    return FALSE;
  }

  info->PipeType = (ULONG)(ep->bmAttributes & 3u);
  info->PipeId = ep->bEndpointAddress;
  info->MaximumPacketSize = ep->wMaxPacketSize;
  info->Interval = ep->bInterval;
  info->MaximumBytesPerInterval = ep->wMaxPacketSize;
  return TRUE;
}

BOOL WINAPI WinUsb_ReadPipe(
  WINUSB_INTERFACE_HANDLE handle,
  UCHAR pipe,
  PUCHAR buffer,
  ULONG length,
  PULONG transferred,
  LPOVERLAPPED overlapped
) {
  if (transferred) {
    *transferred = 0;
  }

  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  WINUSB_PIPE_REQ req = { iface->InterfaceIndex, pipe };
  return winusb_ioctl(
    iface->Device->DeviceHandle,
    IOCTL_WINUSB_READ_PIPE,
    &req,
    sizeof(req),
    buffer,
    length,
    transferred,
    overlapped
  );
}

BOOL WINAPI WinUsb_WritePipe(
  WINUSB_INTERFACE_HANDLE handle,
  UCHAR pipe,
  PUCHAR buffer,
  ULONG length,
  PULONG transferred,
  LPOVERLAPPED overlapped
) {
  if (transferred) {
    *transferred = 0;
  }

  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  WINUSB_PIPE_REQ req = { iface->InterfaceIndex, pipe };
  return winusb_ioctl(
    iface->Device->DeviceHandle,
    IOCTL_WINUSB_WRITE_PIPE,
    &req,
    sizeof(req),
    buffer,
    length,
    transferred,
    overlapped
  );
}

BOOL WINAPI WinUsb_RegisterIsochBuffer(
  WINUSB_INTERFACE_HANDLE handle,
  UCHAR pipe,
  PUCHAR buffer,
  ULONG length,
  PVOID *isoch
) {
  if (!isoch) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  *isoch = nullptr;
  if (!length || (ULONG_PTR)buffer + length < (ULONG_PTR)buffer) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  WINUSB_INTERFACE *iface __attribute__((cleanup(winusb_release_iface))) = winusb_lookup_iface(handle);
  if (!iface) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  WINUSB_ISOCH_BUFFER *buf = (WINUSB_ISOCH_BUFFER *)HeapAlloc(
    GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(WINUSB_ISOCH_BUFFER)
  );
  if (!buf) {
    SetLastError(ERROR_OUTOFMEMORY);
    return FALSE;
  }

  buf->RegOverlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!buf->RegOverlapped.hEvent) {
    DWORD err = GetLastError();
    HeapFree(GetProcessHeap(), 0, buf);
    SetLastError(err);
    return FALSE;
  }

  WINUSB_PIPE_REQ req = { iface->InterfaceIndex, pipe };
  DWORD returned = 0;
  BOOL ok = DeviceIoControl(
    iface->Device->DeviceHandle,
    IOCTL_WINUSB_REGISTER_ISOCH,
    &req,
    sizeof(req),
    buffer,
    length,
    &returned,
    &buf->RegOverlapped
  );
  if (!ok && GetLastError() != ERROR_IO_PENDING) {
    DWORD err = GetLastError();
    CloseHandle(buf->RegOverlapped.hEvent);
    HeapFree(GetProcessHeap(), 0, buf);
    SetLastError(err);
    return FALSE;
  }

  buf->Magic = WINUSB_ISOCH_MAGIC;
  buf->Interface = iface;
  iface = nullptr; /* Transfer the lookup reference to the registration. */
  buf->PipeId = pipe;
  buf->Buffer = buffer;
  buf->Length = length;
  AcquireSRWLockExclusive(&g_winusb_lock);
  buf->Next = g_isochs;
  g_isochs = buf;
  ReleaseSRWLockExclusive(&g_winusb_lock);
  *isoch = buf;
  return TRUE;
}

BOOL WINAPI WinUsb_UnregisterIsochBuffer(PVOID isoch)
{
  if (!isoch) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  WINUSB_ISOCH_BUFFER *victim = nullptr;
  AcquireSRWLockExclusive(&g_winusb_lock);
  for (WINUSB_ISOCH_BUFFER **pp = &g_isochs; *pp; pp = &(*pp)->Next) {
    if (*pp == isoch && (*pp)->Magic == WINUSB_ISOCH_MAGIC) {
      victim = *pp;
      *pp = victim->Next;
      victim->Magic = 0;
      /* Drain submissions before cancelling the registration. */
      while (victim->Active) {
        SleepConditionVariableSRW(&victim->Idle, &g_winusb_lock, INFINITE, 0);
      }
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_winusb_lock);

  if (!victim) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  BOOL ok = CancelIoEx(victim->Interface->Device->DeviceHandle, &victim->RegOverlapped);
  DWORD err = ok ? ERROR_SUCCESS : GetLastError();
  if (err == ERROR_NOT_FOUND) {
    ok = TRUE;
  }
  WaitForSingleObject(victim->RegOverlapped.hEvent, INFINITE);
  CloseHandle(victim->RegOverlapped.hEvent);
  winusb_release_iface(&victim->Interface);
  HeapFree(GetProcessHeap(), 0, victim);
  if (!ok) {
    SetLastError(err);
  }
  return ok;
}

static BOOL winusb_read_isoch_impl(
  PVOID isoch,
  ULONG offset,
  ULONG length,
  PULONG frame,
  BOOL asap,
  BOOL continue_stream,
  ULONG packets,
  PVOID descriptors,
  LPOVERLAPPED overlapped
) {
  if (!packets || packets > 0xFFFFFFFFu / 12u || !descriptors || (!asap && !frame)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WINUSB_ISOCH_BUFFER *buf __attribute__((cleanup(winusb_release_isoch))) = winusb_lookup_isoch(isoch);
  if (!buf) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  if (offset > buf->Length || length > buf->Length - offset) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  WINUSB_ISOCH_REQ req = {};
  req.InterfaceIndex = buf->Interface->InterfaceIndex;
  req.PipeId = buf->PipeId;
  req.Asap = asap ? 1 : 0;
  req.ContinueStream = continue_stream ? 1 : 0;
  req.Offset = offset;
  req.Length = length;
  req.FrameNumber = frame ? *frame : 0;
  req.PacketCount = packets;
  return winusb_ioctl(
    buf->Interface->Device->DeviceHandle,
    IOCTL_WINUSB_READ_ISOCH,
    &req,
    sizeof(req),
    descriptors,
    packets * 12u,
    nullptr,
    overlapped
  );
}

BOOL WINAPI WinUsb_ReadIsochPipe(
  PVOID isoch,
  ULONG offset,
  ULONG length,
  PULONG frame,
  ULONG packets,
  PVOID descriptors,
  LPOVERLAPPED overlapped
) {
  return winusb_read_isoch_impl(
    isoch, offset, length, frame, FALSE, FALSE, packets, descriptors, overlapped
  );
}

BOOL WINAPI WinUsb_ReadIsochPipeAsap(
  PVOID isoch,
  ULONG offset,
  ULONG length,
  BOOL continue_stream,
  ULONG packets,
  PVOID descriptors,
  LPOVERLAPPED overlapped
) {
  return winusb_read_isoch_impl(
    isoch,
    offset,
    length,
    nullptr,
    TRUE,
    continue_stream,
    packets,
    descriptors,
    overlapped
  );
}

static BOOL winusb_write_isoch_impl(
  PVOID isoch,
  ULONG offset,
  ULONG length,
  PULONG frame,
  BOOL asap,
  BOOL continue_stream,
  LPOVERLAPPED overlapped
) {
  if (!length) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  if (!asap && !frame) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  WINUSB_ISOCH_BUFFER *buf __attribute__((cleanup(winusb_release_isoch))) = winusb_lookup_isoch(isoch);
  if (!buf) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  if (offset > buf->Length || length > buf->Length - offset) {
    SetLastError(ERROR_INVALID_USER_BUFFER);
    return FALSE;
  }

  WINUSB_ISOCH_REQ req = {};
  req.InterfaceIndex = buf->Interface->InterfaceIndex;
  req.PipeId = buf->PipeId;
  req.Asap = asap ? 1 : 0;
  req.ContinueStream = continue_stream ? 1 : 0;
  req.Offset = offset;
  req.Length = length;
  req.FrameNumber = frame ? *frame : 0;
  return winusb_ioctl(
    buf->Interface->Device->DeviceHandle,
    IOCTL_WINUSB_WRITE_ISOCH,
    &req,
    sizeof(req),
    nullptr,
    0,
    nullptr,
    overlapped
  );
}

BOOL WINAPI WinUsb_WriteIsochPipe(
  PVOID isoch,
  ULONG offset,
  ULONG length,
  PULONG frame,
  LPOVERLAPPED overlapped
) {
  return winusb_write_isoch_impl(
    isoch, offset, length, frame, FALSE, FALSE, overlapped
  );
}

BOOL WINAPI WinUsb_WriteIsochPipeAsap(
  PVOID isoch,
  ULONG offset,
  ULONG length,
  BOOL continue_stream,
  LPOVERLAPPED overlapped
) {
  return winusb_write_isoch_impl(
    isoch, offset, length, nullptr, TRUE, continue_stream, overlapped
  );
}
