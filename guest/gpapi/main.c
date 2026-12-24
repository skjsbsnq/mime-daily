#include <mime/nt.h>
#include <mime/ntapi.h>
#include <mime/ntrtl.h>
#include <mime/win32/winbase.h>
#include <rtl.h>

#define GP_MAX_NOTIFY 64u
#define GP_MAX_SECTIONS 64u
#define GP_SECTION_TAG 0x47500000u

#define GP_MODE_UNKNOWN 0u
#define GP_MODE_SYNC_FOREGROUND 1u
#define GP_MODE_ASYNC_FOREGROUND 2u

#define GP_REASON_NONE 0u
#define GP_REASON_SYNC_POLICY 6u

#define GPO_LIST_FLAG_MACHINE 0x00000001u

typedef struct GP_OBJECT_W {
  DWORD dwOptions;
  DWORD dwVersion;
  PWSTR lpDSPath;
  PWSTR lpFileSysPath;
  PWSTR lpDisplayName;
  WCHAR szGPOName[50];
  DWORD GPOLink;
  LPARAM lParam;
  struct GP_OBJECT_W *pNext;
  struct GP_OBJECT_W *pPrev;
  PWSTR lpExtensions;
  LPARAM lParam2;
  PWSTR lpLink;
} GP_OBJECT_W;

typedef struct GP_OBJECT_A {
  DWORD dwOptions;
  DWORD dwVersion;
  PSTR lpDSPath;
  PSTR lpFileSysPath;
  PSTR lpDisplayName;
  CHAR szGPOName[50];
  DWORD GPOLink;
  LPARAM lParam;
  struct GP_OBJECT_A *pNext;
  struct GP_OBJECT_A *pPrev;
  PSTR lpExtensions;
  LPARAM lParam2;
  PSTR lpLink;
} GP_OBJECT_A;

typedef struct GP_FG_REFRESH_INFO {
  DWORD Mode;
  DWORD Reason;
} GP_FG_REFRESH_INFO;

typedef struct GP_NOTIFY_ENTRY {
  BOOLEAN Used;
  HANDLE Event;
  BOOL Machine;
} GP_NOTIFY_ENTRY;

typedef struct GP_SECTION_SLOT {
  BOOLEAN Active;
  ULONG Generation;
  BOOL Machine;
  DWORD OwnerThread;
} GP_SECTION_SLOT;

static SRWLOCK g_gp_lock = SRWLOCK_INIT;
static RTL_CRITICAL_SECTION g_machine_cs = RTL_CRITICAL_SECTION_INIT;
static RTL_CRITICAL_SECTION g_user_cs = RTL_CRITICAL_SECTION_INIT;
static GP_NOTIFY_ENTRY g_notify[GP_MAX_NOTIFY];
static GP_SECTION_SLOT g_sections[GP_MAX_SECTIONS];
static GP_FG_REFRESH_INFO g_next_machine = {
  GP_MODE_ASYNC_FOREGROUND, GP_REASON_NONE
};
static GP_FG_REFRESH_INFO g_prev_machine = {
  GP_MODE_ASYNC_FOREGROUND, GP_REASON_NONE
};
static GP_FG_REFRESH_INFO g_next_user = {
  GP_MODE_ASYNC_FOREGROUND, GP_REASON_NONE
};
static GP_FG_REFRESH_INFO g_prev_user = {
  GP_MODE_ASYNC_FOREGROUND, GP_REASON_NONE
};

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
  (void)instance;
  (void)reason;
  (void)reserved;
  return TRUE;
}

static HANDLE make_section_handle(ULONG idx, ULONG gen)
{
  return (HANDLE)(ULONG_PTR)(GP_SECTION_TAG | ((gen & 0xFFu) << 8) | idx);
}

static BOOLEAN parse_section_handle(HANDLE h, ULONG *idx_out, ULONG *gen_out)
{
  ULONG_PTR raw = (ULONG_PTR)h;
  if (!raw || (raw & ~((ULONG_PTR)0xFFFFFFFFu)) != 0) {
    return FALSE;
  }

  ULONG v = (ULONG)raw;
  if ((v & 0xFFFF0000u) != GP_SECTION_TAG) {
    return FALSE;
  }

  ULONG idx = v & 0xFFu;
  if (idx >= GP_MAX_SECTIONS) {
    return FALSE;
  }

  *idx_out = idx;
  *gen_out = (v >> 8) & 0xFFu;
  return TRUE;
}

static BOOLEAN read_reg_dword(
  HKEY root, PCWSTR path, PCWSTR val_name, DWORD *out
) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(root, path, 0, KEY_READ, &key) != ERROR_SUCCESS) {
    return FALSE;
  }

  DWORD type = 0;
  DWORD cb = sizeof(DWORD);
  DWORD val = 0;
  LSTATUS st = RegQueryValueExW(
    key, val_name, nullptr, &type, (BYTE *)&val, &cb
  );
  RegCloseKey(key);
  if (st != ERROR_SUCCESS || type != REG_DWORD) {
    return FALSE;
  }

  *out = val;
  return TRUE;
}

static PWSTR dup_reg_wstr(HKEY key, PCWSTR name)
{
  WCHAR stack_buf[260];
  DWORD type = 0;
  DWORD cb = sizeof(stack_buf);
  LSTATUS st = RegQueryValueExW(
    key, name, nullptr, &type, (BYTE *)stack_buf, &cb
  );
  if (st == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) {
    PWSTR out = HeapAlloc(GetProcessHeap(), 0, cb + sizeof(WCHAR));
    if (!out) {
      return nullptr;
    }

    memcpy(out, stack_buf, cb);
    out[cb / sizeof(WCHAR)] = 0;
    return out;
  }

  if (st != ERROR_MORE_DATA) {
    return nullptr;
  }

  PWSTR out = HeapAlloc(GetProcessHeap(), 0, cb + sizeof(WCHAR));
  if (!out) {
    return nullptr;
  }

  st = RegQueryValueExW(key, name, nullptr, &type, (BYTE *)out, &cb);
  if (st != ERROR_SUCCESS) {
    HeapFree(GetProcessHeap(), 0, out);
    return nullptr;
  }

  out[cb / sizeof(WCHAR)] = 0;
  return out;
}

static PSTR wide_to_ansi_dup(PCWSTR src)
{
  if (!src) {
    return nullptr;
  }

  int len = WideCharToMultiByte(
    CP_ACP, 0, src, -1, nullptr, 0, nullptr, nullptr
  );
  if (len <= 0) {
    return nullptr;
  }

  PSTR dst = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)len);
  if (!dst) {
    return nullptr;
  }

  WideCharToMultiByte(CP_ACP, 0, src, -1, dst, len, nullptr, nullptr);
  return dst;
}

static void free_gpo_w(GP_OBJECT_W *head)
{
  HANDLE heap = GetProcessHeap();
  while (head) {
    GP_OBJECT_W *next = head->pNext;
    if (head->lpDSPath) {
      HeapFree(heap, 0, head->lpDSPath);
    }

    if (head->lpFileSysPath) {
      HeapFree(heap, 0, head->lpFileSysPath);
    }

    if (head->lpDisplayName) {
      HeapFree(heap, 0, head->lpDisplayName);
    }

    if (head->lpExtensions) {
      HeapFree(heap, 0, head->lpExtensions);
    }

    if (head->lpLink) {
      HeapFree(heap, 0, head->lpLink);
    }

    HeapFree(heap, 0, head);
    head = next;
  }
}

static void free_gpo_a(GP_OBJECT_A *head)
{
  HANDLE heap = GetProcessHeap();
  while (head) {
    GP_OBJECT_A *next = head->pNext;
    if (head->lpDSPath) {
      HeapFree(heap, 0, head->lpDSPath);
    }

    if (head->lpFileSysPath) {
      HeapFree(heap, 0, head->lpFileSysPath);
    }

    if (head->lpDisplayName) {
      HeapFree(heap, 0, head->lpDisplayName);
    }

    if (head->lpExtensions) {
      HeapFree(heap, 0, head->lpExtensions);
    }

    if (head->lpLink) {
      HeapFree(heap, 0, head->lpLink);
    }

    HeapFree(heap, 0, head);
    head = next;
  }
}

static DWORD load_gpo_list_w(
  BOOL machine, const GUID *ext_guid, GP_OBJECT_W **list_out
) {
  *list_out = nullptr;
  HKEY root = machine ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
  WCHAR path[256];
  if (ext_guid) {
    _snwprintf(
      path, RTL_NUMBER_OF(path),
      L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Group Policy\\History\\"
      L"{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
      (unsigned long)ext_guid->Data1,
      (unsigned)ext_guid->Data2,
      (unsigned)ext_guid->Data3,
      ext_guid->Data4[0], ext_guid->Data4[1],
      ext_guid->Data4[2], ext_guid->Data4[3],
      ext_guid->Data4[4], ext_guid->Data4[5],
      ext_guid->Data4[6], ext_guid->Data4[7]
    );
  }
  else {
    _snwprintf(
      path, RTL_NUMBER_OF(path),
      L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Group Policy\\History\\"
      L"{35378EAC-683F-11D2-A89A-00C04FBBCFA2}"
    );
  }

  HKEY hkey = nullptr;
  if (RegOpenKeyExW(root, path, 0, KEY_READ, &hkey) != ERROR_SUCCESS) {
    return ERROR_SUCCESS;
  }

  GP_OBJECT_W *head = nullptr;
  GP_OBJECT_W *tail = nullptr;
  HANDLE heap = GetProcessHeap();

  for (DWORD idx = 0; idx < 64u; idx++) {
    WCHAR sub[64];
    DWORD sub_cch = RTL_NUMBER_OF(sub);
    LSTATUS st = RegEnumKeyExW(
      hkey, idx, sub, &sub_cch, nullptr, nullptr, nullptr, nullptr
    );
    if (st != ERROR_SUCCESS) {
      break;
    }

    HKEY item_key = nullptr;
    if (RegOpenKeyExW(hkey, sub, 0, KEY_READ, &item_key) != ERROR_SUCCESS) {
      continue;
    }

    GP_OBJECT_W *node = HeapAlloc(heap, HEAP_ZERO_MEMORY, sizeof(*node));
    if (!node) {
      RegCloseKey(item_key);
      RegCloseKey(hkey);
      free_gpo_w(head);
      return ERROR_NOT_ENOUGH_MEMORY;
    }

    DWORD cb = sizeof(DWORD);
    DWORD type = 0;
    RegQueryValueExW(
      item_key, L"Options", nullptr, &type, (BYTE *)&node->dwOptions, &cb
    );
    cb = sizeof(DWORD);
    RegQueryValueExW(
      item_key, L"Version", nullptr, &type, (BYTE *)&node->dwVersion, &cb
    );
    cb = sizeof(DWORD);
    RegQueryValueExW(
      item_key, L"GPOLink", nullptr, &type, (BYTE *)&node->GPOLink, &cb
    );
    cb = sizeof(node->szGPOName) - sizeof(WCHAR);
    RegQueryValueExW(
      item_key, L"GPOName", nullptr, &type, (BYTE *)node->szGPOName, &cb
    );

    node->lpDSPath = dup_reg_wstr(item_key, L"DSPath");
    node->lpFileSysPath = dup_reg_wstr(item_key, L"FileSysPath");
    node->lpDisplayName = dup_reg_wstr(item_key, L"DisplayName");
    node->lpExtensions = dup_reg_wstr(item_key, L"Extensions");
    node->lpLink = dup_reg_wstr(item_key, L"Link");
    RegCloseKey(item_key);

    if (tail) {
      tail->pNext = node;
      node->pPrev = tail;
      tail = node;
    }
    else {
      head = node;
      tail = node;
    }
  }

  RegCloseKey(hkey);
  *list_out = head;
  return ERROR_SUCCESS;
}

static DWORD convert_gpo_list_w_to_a(GP_OBJECT_W *wlist, GP_OBJECT_A **out_a)
{
  *out_a = nullptr;
  GP_OBJECT_A *head = nullptr;
  GP_OBJECT_A *tail = nullptr;
  HANDLE heap = GetProcessHeap();

  for (GP_OBJECT_W *w = wlist; w; w = w->pNext) {
    GP_OBJECT_A *a = HeapAlloc(heap, HEAP_ZERO_MEMORY, sizeof(*a));
    if (!a) {
      free_gpo_a(head);
      return ERROR_NOT_ENOUGH_MEMORY;
    }

    a->dwOptions = w->dwOptions;
    a->dwVersion = w->dwVersion;
    a->GPOLink = w->GPOLink;
    a->lParam = w->lParam;
    a->lParam2 = w->lParam2;
    a->lpDSPath = wide_to_ansi_dup(w->lpDSPath);
    a->lpFileSysPath = wide_to_ansi_dup(w->lpFileSysPath);
    a->lpDisplayName = wide_to_ansi_dup(w->lpDisplayName);
    a->lpExtensions = wide_to_ansi_dup(w->lpExtensions);
    a->lpLink = wide_to_ansi_dup(w->lpLink);
    WideCharToMultiByte(
      CP_ACP, 0, w->szGPOName, -1,
      a->szGPOName, sizeof(a->szGPOName), nullptr, nullptr
    );

    if (tail) {
      tail->pNext = a;
      a->pPrev = tail;
      tail = a;
    }
    else {
      head = a;
      tail = a;
    }
  }

  *out_a = head;
  return ERROR_SUCCESS;
}

static void signal_gp_events(BOOL machine)
{
  HANDLE to_set[GP_MAX_NOTIFY];
  ULONG count = 0;

  AcquireSRWLockShared(&g_gp_lock);
  for (ULONG i = 0; i < GP_MAX_NOTIFY; i++) {
    if (g_notify[i].Used && (g_notify[i].Machine ? TRUE : FALSE) ==
        (machine ? TRUE : FALSE)) {
      to_set[count++] = g_notify[i].Event;
    }
  }
  ReleaseSRWLockShared(&g_gp_lock);

  for (ULONG i = 0; i < count; i++) {
    SetEvent(to_set[i]);
  }
}

static DWORD check_visible_scripts(HKEY root, PCWSTR subkey, BOOL *visible_out)
{
  if (!visible_out) {
    return ERROR_INVALID_PARAMETER;
  }

  *visible_out = FALSE;
  HKEY key = nullptr;
  if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS) {
    return ERROR_SUCCESS;
  }

  DWORD subkeys = 0;
  LSTATUS st = RegQueryInfoKeyW(
    key, nullptr, nullptr, nullptr, &subkeys,
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr
  );
  RegCloseKey(key);

  if (st == ERROR_SUCCESS && subkeys > 0) {
    DWORD hide = 0;
    if (!read_reg_dword(
          root,
          L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\System",
          L"HideStartupScripts",
          &hide
        ) || hide == 0) {
      *visible_out = TRUE;
    }
  }

  return ERROR_SUCCESS;
}

DECLSPEC_EXPORT DWORD WINAPI AreThereVisibleLogoffScriptsInternalWorker(
  BOOL *visible_out
) {
  return check_visible_scripts(
    HKEY_CURRENT_USER,
    L"Software\\Microsoft\\Windows\\CurrentVersion\\"
    L"Group Policy\\Scripts\\Logoff",
    visible_out
  );
}

DECLSPEC_EXPORT DWORD WINAPI AreThereVisibleLogoffScriptsInternal(
  BOOL *visible_out
) {
  return AreThereVisibleLogoffScriptsInternalWorker(visible_out);
}

DECLSPEC_EXPORT DWORD WINAPI AreThereVisibleShutdownScriptsInternalWorker(
  BOOL *visible_out
) {
  return check_visible_scripts(
    HKEY_LOCAL_MACHINE,
    L"Software\\Microsoft\\Windows\\CurrentVersion\\"
    L"Group Policy\\Scripts\\Shutdown",
    visible_out
  );
}

DECLSPEC_EXPORT DWORD WINAPI AreThereVisibleShutdownScriptsInternal(
  BOOL *visible_out
) {
  return AreThereVisibleShutdownScriptsInternalWorker(visible_out);
}

DECLSPEC_EXPORT HANDLE WINAPI EnterCriticalPolicySectionExStub(
  BOOL machine,
  DWORD timeout,
  DWORD flags
) {
  (void)timeout;
  (void)flags;

  RTL_CRITICAL_SECTION *cs = machine ? &g_machine_cs : &g_user_cs;
  RtlEnterCriticalSection(cs);

  AcquireSRWLockExclusive(&g_gp_lock);
  ULONG idx = GP_MAX_SECTIONS;
  for (ULONG i = 0; i < GP_MAX_SECTIONS; i++) {
    if (!g_sections[i].Active) {
      idx = i;
      break;
    }
  }

  if (idx == GP_MAX_SECTIONS) {
    ReleaseSRWLockExclusive(&g_gp_lock);
    RtlLeaveCriticalSection(cs);
    SetLastError(ERROR_OUTOFMEMORY);
    return nullptr;
  }

  GP_SECTION_SLOT *slot = &g_sections[idx];
  slot->Generation++;
  if ((slot->Generation & 0xFFu) == 0) {
    slot->Generation++;
  }

  slot->Active = TRUE;
  slot->Machine = machine ? TRUE : FALSE;
  slot->OwnerThread = GetCurrentThreadId();

  HANDLE h = make_section_handle(idx, slot->Generation);
  ReleaseSRWLockExclusive(&g_gp_lock);
  return h;
}

DECLSPEC_EXPORT HANDLE WINAPI EnterCriticalPolicySectionInternalWorker(
  BOOL machine
) {
  return EnterCriticalPolicySectionExStub(machine, 600000u, 0u);
}

DECLSPEC_EXPORT HANDLE WINAPI EnterCriticalPolicySectionInternal(BOOL machine)
{
  return EnterCriticalPolicySectionInternalWorker(machine);
}

DECLSPEC_EXPORT BOOL WINAPI LeaveCriticalPolicySectionInternalWorker(
  HANDLE section
) {
  ULONG idx = 0;
  ULONG gen = 0;
  if (!parse_section_handle(section, &idx, &gen)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  AcquireSRWLockExclusive(&g_gp_lock);
  GP_SECTION_SLOT *slot = &g_sections[idx];
  if (!slot->Active || (slot->Generation & 0xFFu) != gen) {
    ReleaseSRWLockExclusive(&g_gp_lock);
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  BOOL machine = slot->Machine;
  slot->Active = FALSE;
  ReleaseSRWLockExclusive(&g_gp_lock);

  RtlLeaveCriticalSection(machine ? &g_machine_cs : &g_user_cs);
  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI LeaveCriticalPolicySectionInternal(HANDLE section)
{
  return LeaveCriticalPolicySectionInternalWorker(section);
}

DECLSPEC_EXPORT BOOL WINAPI FreeGPOListInternalWWorker(PVOID gpo_list)
{
  free_gpo_w((GP_OBJECT_W *)gpo_list);
  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI FreeGPOListInternalW(PVOID gpo_list)
{
  return FreeGPOListInternalWWorker(gpo_list);
}

DECLSPEC_EXPORT BOOL WINAPI FreeGPOListInternalAWorker(PVOID gpo_list)
{
  free_gpo_a((GP_OBJECT_A *)gpo_list);
  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI FreeGPOListInternalA(PVOID gpo_list)
{
  return FreeGPOListInternalAWorker(gpo_list);
}

DECLSPEC_EXPORT DWORD WINAPI GetAppliedGPOListInternalWWorker(
  DWORD flags,
  PCWSTR machine_name,
  PSID user_sid,
  const GUID *ext_guid,
  PVOID *gpo_list_out
) {
  (void)machine_name;
  (void)user_sid;
  if (!gpo_list_out) {
    return ERROR_INVALID_PARAMETER;
  }

  BOOL machine = (flags & GPO_LIST_FLAG_MACHINE) != 0;
  return load_gpo_list_w(machine, ext_guid, (GP_OBJECT_W **)gpo_list_out);
}

DECLSPEC_EXPORT DWORD WINAPI GetAppliedGPOListInternalW(
  DWORD flags,
  PCWSTR machine_name,
  PSID user_sid,
  const GUID *ext_guid,
  PVOID *gpo_list_out
) {
  return GetAppliedGPOListInternalWWorker(
    flags, machine_name, user_sid, ext_guid, gpo_list_out
  );
}

DECLSPEC_EXPORT DWORD WINAPI GetAppliedGPOListInternalAWorker(
  DWORD flags,
  PCSTR machine_name,
  PSID user_sid,
  const GUID *ext_guid,
  PVOID *gpo_list_out
) {
  (void)machine_name;
  (void)user_sid;
  if (!gpo_list_out) {
    return ERROR_INVALID_PARAMETER;
  }

  GP_OBJECT_W *wlist = nullptr;
  BOOL machine = (flags & GPO_LIST_FLAG_MACHINE) != 0;
  DWORD err = load_gpo_list_w(machine, ext_guid, &wlist);
  if (err != ERROR_SUCCESS) {
    return err;
  }

  err = convert_gpo_list_w_to_a(wlist, (GP_OBJECT_A **)gpo_list_out);
  free_gpo_w(wlist);
  return err;
}

DECLSPEC_EXPORT DWORD WINAPI GetAppliedGPOListInternalA(
  DWORD flags,
  PCSTR machine_name,
  PSID user_sid,
  const GUID *ext_guid,
  PVOID *gpo_list_out
) {
  return GetAppliedGPOListInternalAWorker(
    flags, machine_name, user_sid, ext_guid, gpo_list_out
  );
}

DECLSPEC_EXPORT BOOL WINAPI GetGPOListInternalWWorker(
  HANDLE token,
  PCWSTR name,
  PCWSTR host_name,
  PCWSTR computer_name,
  DWORD flags,
  PVOID *gpo_list_out
) {
  (void)name;
  (void)host_name;
  (void)computer_name;
  if (!gpo_list_out) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  BOOL machine = (token == nullptr) || ((flags & GPO_LIST_FLAG_MACHINE) != 0);
  DWORD err = load_gpo_list_w(machine, nullptr, (GP_OBJECT_W **)gpo_list_out);
  if (err != ERROR_SUCCESS) {
    SetLastError(err);
    return FALSE;
  }

  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI GetGPOListInternalW(
  HANDLE token,
  PCWSTR name,
  PCWSTR host_name,
  PCWSTR computer_name,
  DWORD flags,
  PVOID *gpo_list_out
) {
  return GetGPOListInternalWWorker(
    token, name, host_name, computer_name, flags, gpo_list_out
  );
}

DECLSPEC_EXPORT BOOL WINAPI GetGPOListInternalAWorker(
  HANDLE token,
  PCSTR name,
  PCSTR host_name,
  PCSTR computer_name,
  DWORD flags,
  PVOID *gpo_list_out
) {
  (void)name;
  (void)host_name;
  (void)computer_name;
  if (!gpo_list_out) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  GP_OBJECT_W *wlist = nullptr;
  BOOL machine = (token == nullptr) || ((flags & GPO_LIST_FLAG_MACHINE) != 0);
  DWORD err = load_gpo_list_w(machine, nullptr, &wlist);
  if (err != ERROR_SUCCESS) {
    SetLastError(err);
    return FALSE;
  }

  err = convert_gpo_list_w_to_a(wlist, (GP_OBJECT_A **)gpo_list_out);
  free_gpo_w(wlist);
  if (err != ERROR_SUCCESS) {
    SetLastError(err);
    return FALSE;
  }

  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI GetGPOListInternalA(
  HANDLE token,
  PCSTR name,
  PCSTR host_name,
  PCSTR computer_name,
  DWORD flags,
  PVOID *gpo_list_out
) {
  return GetGPOListInternalAWorker(
    token, name, host_name, computer_name, flags, gpo_list_out
  );
}

DECLSPEC_EXPORT BOOL WINAPI RegisterGPNotificationInternalWorker(
  HANDLE event_handle,
  BOOL machine
) {
  if (!event_handle || event_handle == INVALID_HANDLE_VALUE) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  AcquireSRWLockExclusive(&g_gp_lock);
  ULONG free_idx = GP_MAX_NOTIFY;
  for (ULONG i = 0; i < GP_MAX_NOTIFY; i++) {
    if (g_notify[i].Used && g_notify[i].Event == event_handle) {
      g_notify[i].Machine = machine ? TRUE : FALSE;
      ReleaseSRWLockExclusive(&g_gp_lock);
      return TRUE;
    }

    if (!g_notify[i].Used && free_idx == GP_MAX_NOTIFY) {
      free_idx = i;
    }
  }

  if (free_idx == GP_MAX_NOTIFY) {
    ReleaseSRWLockExclusive(&g_gp_lock);
    SetLastError(ERROR_OUTOFMEMORY);
    return FALSE;
  }

  g_notify[free_idx].Used = TRUE;
  g_notify[free_idx].Event = event_handle;
  g_notify[free_idx].Machine = machine ? TRUE : FALSE;
  ReleaseSRWLockExclusive(&g_gp_lock);
  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI RegisterGPNotificationInternal(
  HANDLE event_handle,
  BOOL machine
) {
  return RegisterGPNotificationInternalWorker(event_handle, machine);
}

DECLSPEC_EXPORT BOOL WINAPI UnregisterGPNotificationInternalWorker(
  HANDLE event_handle
) {
  if (!event_handle || event_handle == INVALID_HANDLE_VALUE) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  AcquireSRWLockExclusive(&g_gp_lock);
  for (ULONG i = 0; i < GP_MAX_NOTIFY; i++) {
    if (g_notify[i].Used && g_notify[i].Event == event_handle) {
      g_notify[i].Used = FALSE;
      g_notify[i].Event = nullptr;
      ReleaseSRWLockExclusive(&g_gp_lock);
      return TRUE;
    }
  }

  ReleaseSRWLockExclusive(&g_gp_lock);
  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI UnregisterGPNotificationInternal(
  HANDLE event_handle
) {
  return UnregisterGPNotificationInternalWorker(event_handle);
}

DECLSPEC_EXPORT DWORD WINAPI GenerateGPNotificationInternalWorker(
  BOOL machine,
  PCWSTR mgmt_product,
  DWORD mgmt_options
) {
  (void)mgmt_product;
  (void)mgmt_options;
  signal_gp_events(machine);
  return ERROR_SUCCESS;
}

DECLSPEC_EXPORT DWORD WINAPI GenerateGPNotificationInternal(
  BOOL machine,
  PCWSTR mgmt_product,
  DWORD mgmt_options
) {
  return GenerateGPNotificationInternalWorker(
    machine, mgmt_product, mgmt_options
  );
}

DECLSPEC_EXPORT BOOL WINAPI RefreshPolicyExInternalWorker(
  BOOL machine,
  DWORD options
) {
  (void)options;
  AcquireSRWLockExclusive(&g_gp_lock);
  if (machine) {
    g_prev_machine = g_next_machine;
  }
  else {
    g_prev_user = g_next_user;
  }
  ReleaseSRWLockExclusive(&g_gp_lock);

  signal_gp_events(machine);
  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI RefreshPolicyExInternal(
  BOOL machine,
  DWORD options
) {
  return RefreshPolicyExInternalWorker(machine, options);
}

DECLSPEC_EXPORT BOOL WINAPI RefreshPolicyInternalWorker(BOOL machine)
{
  return RefreshPolicyExInternalWorker(machine, 0u);
}

DECLSPEC_EXPORT BOOL WINAPI RefreshPolicyInternal(BOOL machine)
{
  return RefreshPolicyInternalWorker(machine);
}

DECLSPEC_EXPORT DWORD WINAPI ForceSyncFgPolicyInternalWorker(PCWSTR user_sid)
{
  AcquireSRWLockExclusive(&g_gp_lock);
  if (!user_sid || !*user_sid) {
    g_next_machine.Mode = GP_MODE_SYNC_FOREGROUND;
    g_next_machine.Reason = GP_REASON_SYNC_POLICY;
  }
  else {
    g_next_user.Mode = GP_MODE_SYNC_FOREGROUND;
    g_next_user.Reason = GP_REASON_SYNC_POLICY;
  }
  ReleaseSRWLockExclusive(&g_gp_lock);
  return ERROR_SUCCESS;
}

DECLSPEC_EXPORT DWORD WINAPI ForceSyncFgPolicyInternal(PCWSTR user_sid)
{
  return ForceSyncFgPolicyInternalWorker(user_sid);
}

DECLSPEC_EXPORT DWORD WINAPI GetNextFgPolicyRefreshInfoInternalWorker(
  PCWSTR user_sid,
  PVOID info_out
) {
  if (!info_out) {
    return ERROR_INVALID_PARAMETER;
  }

  GP_FG_REFRESH_INFO *dst = (GP_FG_REFRESH_INFO *)info_out;
  AcquireSRWLockShared(&g_gp_lock);
  *dst = (!user_sid || !*user_sid) ? g_next_machine : g_next_user;
  ReleaseSRWLockShared(&g_gp_lock);
  return ERROR_SUCCESS;
}

DECLSPEC_EXPORT DWORD WINAPI GetNextFgPolicyRefreshInfoInternal(
  PCWSTR user_sid,
  PVOID info_out
) {
  return GetNextFgPolicyRefreshInfoInternalWorker(user_sid, info_out);
}

DECLSPEC_EXPORT DWORD WINAPI GetPreviousFgPolicyRefreshInfoInternalWorker(
  PCWSTR user_sid,
  PVOID info_out
) {
  if (!info_out) {
    return ERROR_INVALID_PARAMETER;
  }

  GP_FG_REFRESH_INFO *dst = (GP_FG_REFRESH_INFO *)info_out;
  AcquireSRWLockShared(&g_gp_lock);
  *dst = (!user_sid || !*user_sid) ? g_prev_machine : g_prev_user;
  ReleaseSRWLockShared(&g_gp_lock);
  return ERROR_SUCCESS;
}

DECLSPEC_EXPORT DWORD WINAPI GetPreviousFgPolicyRefreshInfoInternal(
  PCWSTR user_sid,
  PVOID info_out
) {
  return GetPreviousFgPolicyRefreshInfoInternalWorker(user_sid, info_out);
}

DECLSPEC_EXPORT DWORD WINAPI
HasPolicyForegroundProcessingCompletedInternalWorker(
  BOOL machine,
  HANDLE user_token,
  PCWSTR user_sid,
  DWORD *status_out,
  BOOL *completed_out
) {
  (void)machine;
  (void)user_token;
  (void)user_sid;
  if (status_out) {
    *status_out = ERROR_SUCCESS;
  }

  if (completed_out) {
    *completed_out = TRUE;
  }

  return ERROR_SUCCESS;
}

DECLSPEC_EXPORT DWORD WINAPI HasPolicyForegroundProcessingCompletedInternal(
  BOOL machine,
  HANDLE user_token,
  PCWSTR user_sid,
  DWORD *status_out,
  BOOL *completed_out
) {
  return HasPolicyForegroundProcessingCompletedInternalWorker(
    machine, user_token, user_sid, status_out, completed_out
  );
}

DECLSPEC_EXPORT BOOL WINAPI IsSyncForegroundPolicyRefreshWorker(
  BOOL machine,
  HANDLE user_token,
  PCWSTR user_sid
) {
  (void)user_token;
  (void)user_sid;
  DWORD reg_val = 0;
  if (read_reg_dword(
        HKEY_LOCAL_MACHINE,
        L"SOFTWARE\\Policies\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon",
        L"SyncForegroundPolicy",
        &reg_val
      ) && reg_val != 0) {
    return TRUE;
  }

  AcquireSRWLockShared(&g_gp_lock);
  DWORD mode = machine ? g_next_machine.Mode : g_next_user.Mode;
  ReleaseSRWLockShared(&g_gp_lock);
  return mode == GP_MODE_SYNC_FOREGROUND;
}

DECLSPEC_EXPORT BOOL WINAPI RsopLoggingEnabledInternalWorker(void)
{
  DWORD val = 1;
  if (read_reg_dword(
        HKEY_LOCAL_MACHINE,
        L"Software\\Policies\\Microsoft\\Windows\\System",
        L"RSoPLogging",
        &val
      )) {
    return val != 0;
  }

  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI RsopLoggingEnabledInternal(void)
{
  return RsopLoggingEnabledInternalWorker();
}

DECLSPEC_EXPORT DWORD WINAPI
WaitForMachinePolicyForegroundProcessingInternalWorker(void)
{
  RtlEnterCriticalSection(&g_machine_cs);
  RtlLeaveCriticalSection(&g_machine_cs);
  return ERROR_SUCCESS;
}

DECLSPEC_EXPORT DWORD WINAPI
WaitForMachinePolicyForegroundProcessingInternal(void)
{
  RtlEnterCriticalSection(&g_machine_cs);
  RtlLeaveCriticalSection(&g_machine_cs);
  return ERROR_SUCCESS;
}

DECLSPEC_EXPORT DWORD WINAPI
WaitForUserPolicyForegroundProcessingInternalWorker(void)
{
  RtlEnterCriticalSection(&g_user_cs);
  RtlLeaveCriticalSection(&g_user_cs);
  return ERROR_SUCCESS;
}

DECLSPEC_EXPORT DWORD WINAPI
WaitForUserPolicyForegroundProcessingInternal(void)
{
  RtlEnterCriticalSection(&g_user_cs);
  RtlLeaveCriticalSection(&g_user_cs);
  return ERROR_SUCCESS;
}
