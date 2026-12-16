#include <mime/win32/winbase.h>

typedef struct QOS_VERSION {
  USHORT MajorVersion;
  USHORT MinorVersion;
} QOS_VERSION, *PQOS_VERSION;

typedef ULONG QOS_FLOWID, *PQOS_FLOWID;

typedef struct QOS_STATE {
  struct QOS_STATE *Next;
  HANDLE Handle;
  LONG NextFlowId;
} QOS_STATE;

/* Handles are opaque: a closed handle must not become valid when the heap reuses its slot. */
static SRWLOCK qos_lock = SRWLOCK_INIT;
static QOS_STATE *qos_handles;
static ULONG_PTR qos_sequence = 0x51570000;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, PVOID reserved)
{
  (void)instance;
  if (reason == DLL_PROCESS_DETACH && !reserved) {
    while (qos_handles) {
      QOS_STATE *s = qos_handles;
      qos_handles = s->Next;
      HeapFree(GetProcessHeap(), 0, s);
    }
  }
  return TRUE;
}

static QOS_STATE **qos_find_locked(HANDLE handle)
{
  QOS_STATE **link = &qos_handles;
  while (*link && (*link)->Handle != handle)
    link = &(*link)->Next;
  return link;
}

static BOOL qos_valid(HANDLE handle)
{
  AcquireSRWLockShared(&qos_lock);
  BOOL valid = *qos_find_locked(handle) != nullptr;
  ReleaseSRWLockShared(&qos_lock);
  if (!valid)
    SetLastError(ERROR_INVALID_HANDLE);
  return valid;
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
  AcquireSRWLockExclusive(&qos_lock);
  do {
    s->Handle = (HANDLE)++qos_sequence;
  } while (!s->Handle || s->Handle == INVALID_HANDLE_VALUE || *qos_find_locked(s->Handle));
  s->Next = qos_handles;
  qos_handles = s;
  *qos_handle = s->Handle;
  ReleaseSRWLockExclusive(&qos_lock);
  return TRUE;
}

BOOL WINAPI QOSCloseHandle(HANDLE qos_handle)
{
  AcquireSRWLockExclusive(&qos_lock);
  QOS_STATE **link = qos_find_locked(qos_handle);
  QOS_STATE *s = *link;
  if (s)
    *link = s->Next;
  ReleaseSRWLockExclusive(&qos_lock);
  if (!s) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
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
  AcquireSRWLockShared(&qos_lock);
  QOS_STATE *s = *qos_find_locked(qos_handle);
  if (!s) {
    ReleaseSRWLockShared(&qos_lock);
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  if (!socket || socket == (ULONG_PTR)-1 || !flow_id) {
    ReleaseSRWLockShared(&qos_lock);
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }
  if (*flow_id == 0)
    *flow_id = (QOS_FLOWID)InterlockedIncrement(&s->NextFlowId);
  ReleaseSRWLockShared(&qos_lock);
  return TRUE;
}

BOOL WINAPI QOSRemoveSocketFromFlow(HANDLE qos_handle, ULONG_PTR socket,
                                    QOS_FLOWID flow_id, DWORD flags)
{
  (void)socket;
  (void)flow_id;
  (void)flags;
  return qos_valid(qos_handle);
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
  return qos_valid(qos_handle);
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
  if (!qos_valid(qos_handle))
    return FALSE;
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
  if (!qos_valid(qos_handle))
    return FALSE;
  SetLastError(ERROR_NOT_SUPPORTED);
  return FALSE;
}

BOOL WINAPI QOSEnumerateFlows(HANDLE qos_handle, PULONG size, PVOID buffer)
{
  (void)buffer;
  if (!qos_valid(qos_handle))
    return FALSE;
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
  return qos_valid(qos_handle);
}

BOOL WINAPI QOSStopTrackingClient(HANDLE qos_handle, PVOID dest_addr,
                                  DWORD flags)
{
  (void)dest_addr;
  (void)flags;
  return qos_valid(qos_handle);
}

BOOL WINAPI QOSCancel(HANDLE qos_handle, LPOVERLAPPED overlapped)
{
  (void)overlapped;
  return qos_valid(qos_handle);
}
