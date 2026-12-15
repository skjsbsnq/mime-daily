#include <mime/win32/winbase.h>

typedef struct QOS_VERSION {
  USHORT MajorVersion;
  USHORT MinorVersion;
} QOS_VERSION, *PQOS_VERSION;

typedef ULONG QOS_FLOWID, *PQOS_FLOWID;

#define QOS_HANDLE_MAGIC 0x51574156u

typedef struct QOS_STATE {
  ULONG Magic;
  LONG NextFlowId;
} QOS_STATE;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, PVOID reserved)
{
  (void)instance;
  (void)reason;
  (void)reserved;
  return TRUE;
}

static QOS_STATE *qos_from_handle(HANDLE handle)
{
  QOS_STATE *s = (QOS_STATE *)handle;
  if (!s || s == INVALID_HANDLE_VALUE || IsBadReadPtr(s, sizeof(*s)) ||
      s->Magic != QOS_HANDLE_MAGIC)
    return nullptr;
  return s;
}

BOOL WINAPI QOSCreateHandle(PQOS_VERSION version, PHANDLE qos_handle)
{
  if (!version || !qos_handle) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (version->MajorVersion != 1 || version->MinorVersion != 0) {
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
  }
  QOS_STATE *s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));
  if (!s) {
    SetLastError(ERROR_OUTOFMEMORY);
    return FALSE;
  }
  s->Magic = QOS_HANDLE_MAGIC;
  s->NextFlowId = 0;
  *qos_handle = (HANDLE)s;
  return TRUE;
}

BOOL WINAPI QOSCloseHandle(HANDLE qos_handle)
{
  QOS_STATE *s = qos_from_handle(qos_handle);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  s->Magic = 0;
  HeapFree(GetProcessHeap(), 0, s);
  return TRUE;
}

BOOL WINAPI QOSAddSocketToFlow(HANDLE qos_handle, ULONG_PTR socket,
                               PVOID dest_addr, ULONG traffic_type,
                               DWORD flags, PQOS_FLOWID flow_id)
{
  (void)dest_addr;
  (void)traffic_type;
  (void)flags;
  QOS_STATE *s = qos_from_handle(qos_handle);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!socket || socket == (ULONG_PTR)-1 || !flow_id) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (*flow_id == 0)
    *flow_id = (QOS_FLOWID)InterlockedIncrement(&s->NextFlowId);
  return TRUE;
}

BOOL WINAPI QOSRemoveSocketFromFlow(HANDLE qos_handle, ULONG_PTR socket,
                                    QOS_FLOWID flow_id, DWORD flags)
{
  (void)socket;
  (void)flow_id;
  (void)flags;
  if (!qos_from_handle(qos_handle)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  return TRUE;
}

BOOL WINAPI QOSSetFlow(HANDLE qos_handle, QOS_FLOWID flow_id, ULONG operation,
                       ULONG size, PVOID buffer, DWORD flags,
                       LPOVERLAPPED overlapped)
{
  (void)flow_id;
  (void)operation;
  (void)size;
  (void)buffer;
  (void)flags;
  (void)overlapped;
  if (!qos_from_handle(qos_handle)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  return TRUE;
}

BOOL WINAPI QOSQueryFlow(HANDLE qos_handle, QOS_FLOWID flow_id, ULONG operation,
                         PULONG size, PVOID buffer, DWORD flags,
                         LPOVERLAPPED overlapped)
{
  (void)flow_id;
  (void)operation;
  (void)size;
  (void)buffer;
  (void)flags;
  (void)overlapped;
  if (!qos_from_handle(qos_handle)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  SetLastError(ERROR_NOT_SUPPORTED);
  return FALSE;
}

BOOL WINAPI QOSNotifyFlow(HANDLE qos_handle, QOS_FLOWID flow_id,
                          ULONG operation, PULONG size, PVOID buffer,
                          DWORD flags, LPOVERLAPPED overlapped)
{
  (void)flow_id;
  (void)operation;
  (void)size;
  (void)buffer;
  (void)flags;
  (void)overlapped;
  if (!qos_from_handle(qos_handle)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  SetLastError(ERROR_NOT_SUPPORTED);
  return FALSE;
}

BOOL WINAPI QOSEnumerateFlows(HANDLE qos_handle, PULONG size, PVOID buffer)
{
  (void)buffer;
  if (!qos_from_handle(qos_handle)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!size) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  *size = 0;
  return TRUE;
}

BOOL WINAPI QOSStartTrackingClient(HANDLE qos_handle, PVOID dest_addr,
                                   DWORD flags)
{
  (void)dest_addr;
  (void)flags;
  if (!qos_from_handle(qos_handle)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  return TRUE;
}

BOOL WINAPI QOSStopTrackingClient(HANDLE qos_handle, PVOID dest_addr,
                                  DWORD flags)
{
  (void)dest_addr;
  (void)flags;
  if (!qos_from_handle(qos_handle)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  return TRUE;
}

BOOL WINAPI QOSCancel(HANDLE qos_handle, LPOVERLAPPED overlapped)
{
  (void)overlapped;
  if (!qos_from_handle(qos_handle)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  return TRUE;
}
