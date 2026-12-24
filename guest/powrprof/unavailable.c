#define POWRPROFAPI
#include <mime/win32/powrprof.h>
#include <rtl.h>

extern DWORD WINAPI PowerReadACValueIndex(
  HKEY root, const GUID *scheme, const GUID *subgroup,
  const GUID *setting, LPDWORD index
);
extern DWORD WINAPI PowerReadDCValueIndex(
  HKEY root, const GUID *scheme, const GUID *subgroup,
  const GUID *setting, LPDWORD index
);
extern DWORD WINAPI PowerWriteACValueIndex(
  HKEY root, const GUID *scheme, const GUID *subgroup,
  const GUID *setting, DWORD value
);
extern DWORD WINAPI PowerWriteDCValueIndex(
  HKEY root, const GUID *scheme, const GUID *subgroup,
  const GUID *setting, DWORD value
);
extern DWORD WINAPI PowerEnumerate(
  HKEY root, const GUID *scheme, const GUID *subgroup,
  ULONG flags, ULONG index, UCHAR *buffer, DWORD *size
);

typedef struct _LEGACY_POWER_ACTION_POLICY {
  ULONG Action;
  ULONG Flags;
  ULONG EventCode;
} LEGACY_POWER_ACTION_POLICY;

typedef struct _LEGACY_USER_POWER_POLICY {
  ULONG Revision;
  LEGACY_POWER_ACTION_POLICY IdleAc;
  LEGACY_POWER_ACTION_POLICY IdleDc;
  ULONG IdleTimeoutAc;
  ULONG IdleTimeoutDc;
  UCHAR IdleSensitivityAc;
  UCHAR IdleSensitivityDc;
  UCHAR ThrottlePolicyAc;
  UCHAR ThrottlePolicyDc;
  ULONG MaxSleepAc;
  ULONG MaxSleepDc;
  ULONG Reserved[2];
  ULONG VideoTimeoutAc;
  ULONG VideoTimeoutDc;
  ULONG SpindownTimeoutAc;
  ULONG SpindownTimeoutDc;
  BOOLEAN OptimizeForPowerAc;
  BOOLEAN OptimizeForPowerDc;
  UCHAR FanThrottleToleranceAc;
  UCHAR FanThrottleToleranceDc;
  UCHAR ForcedThrottleAc;
  UCHAR ForcedThrottleDc;
} LEGACY_USER_POWER_POLICY;

typedef struct _LEGACY_MACHINE_POWER_POLICY {
  ULONG Revision;
  ULONG MinSleepAc;
  ULONG MinSleepDc;
  ULONG ReducedLatencySleepAc;
  ULONG ReducedLatencySleepDc;
  ULONG DozeTimeoutAc;
  ULONG DozeTimeoutDc;
  ULONG DozeS4TimeoutAc;
  ULONG DozeS4TimeoutDc;
  UCHAR MinThrottleAc;
  UCHAR MinThrottleDc;
  UCHAR pad1[2];
  LEGACY_POWER_ACTION_POLICY OverThrottledAc;
  LEGACY_POWER_ACTION_POLICY OverThrottledDc;
} LEGACY_MACHINE_POWER_POLICY;

typedef struct _LEGACY_POWER_POLICY {
  LEGACY_USER_POWER_POLICY user;
  LEGACY_MACHINE_POWER_POLICY mach;
} LEGACY_POWER_POLICY;

typedef struct _LEGACY_DISCHARGE_POLICY {
  BOOLEAN Enable;
  UCHAR BatteryLevel[4];
  LEGACY_POWER_ACTION_POLICY PowerPolicy;
  ULONG MinSystemState;
} LEGACY_DISCHARGE_POLICY;

typedef struct _LEGACY_GLOBAL_USER_POLICY {
  ULONG Revision;
  LEGACY_POWER_ACTION_POLICY PowerButtonAc;
  LEGACY_POWER_ACTION_POLICY PowerButtonDc;
  LEGACY_POWER_ACTION_POLICY SleepButtonAc;
  LEGACY_POWER_ACTION_POLICY SleepButtonDc;
  LEGACY_POWER_ACTION_POLICY LidCloseAc;
  LEGACY_POWER_ACTION_POLICY LidCloseDc;
  LEGACY_DISCHARGE_POLICY DischargePolicy[4];
  ULONG GlobalFlags;
} LEGACY_GLOBAL_USER_POLICY;

typedef struct _LEGACY_GLOBAL_MACHINE_POLICY {
  ULONG Revision;
  ULONG LidOpenWakeAc;
  ULONG LidOpenWakeDc;
  ULONG BroadcastCapacityResolution;
} LEGACY_GLOBAL_MACHINE_POLICY;

typedef struct _LEGACY_GLOBAL_POWER_POLICY {
  LEGACY_GLOBAL_USER_POLICY user;
  LEGACY_GLOBAL_MACHINE_POLICY mach;
} LEGACY_GLOBAL_POWER_POLICY;

typedef struct _LEGACY_PROC_POLICY_INFO {
  ULONG TimeCheck;
  ULONG DemoteLimit;
  ULONG PromoteLimit;
  UCHAR DemotePercent;
  UCHAR PromotePercent;
  UCHAR Spare[2];
  ULONG Flags;
} LEGACY_PROC_POLICY_INFO;

typedef struct _LEGACY_PROC_POLICY {
  ULONG Revision;
  UCHAR DynamicThrottle;
  UCHAR Spare[3];
  ULONG Flags;
  ULONG PolicyCount;
  LEGACY_PROC_POLICY_INFO Policy[3];
} LEGACY_PROC_POLICY;

typedef struct _LEGACY_MACHINE_PROC_POLICY {
  ULONG Revision;
  LEGACY_PROC_POLICY ProcessorPolicyAc;
  LEGACY_PROC_POLICY ProcessorPolicyDc;
} LEGACY_MACHINE_PROC_POLICY;

typedef struct LEGACY_SCHEME {
  BOOL Used;
  UINT Id;
  WCHAR Name[128];
  WCHAR Desc[256];
  LEGACY_POWER_POLICY Policy;
  LEGACY_MACHINE_PROC_POLICY ProcPolicy;
} LEGACY_SCHEME;

#define MAX_LEGACY_SCHEMES 16

static RTL_CRITICAL_SECTION g_pwr_lock = RTL_CRITICAL_SECTION_INIT;
static BOOL g_legacy_init;
static UINT g_active_scheme;
static LEGACY_GLOBAL_POWER_POLICY g_global_policy;
static LEGACY_SCHEME g_schemes[MAX_LEGACY_SCHEMES];
static LONG g_dev_power_open;
static LONG g_als_offset;
static ULONG g_away_confidence = 80;
static DWORD g_profile_ac[32];
static DWORD g_profile_dc[32];

static void init_legacy_locked(void)
{
  if (g_legacy_init) {
    return;
  }

  g_legacy_init = TRUE;
  g_active_scheme = 0;

  memset(&g_global_policy, 0, sizeof(g_global_policy));
  g_global_policy.user.Revision = 1;
  g_global_policy.mach.Revision = 1;
  g_global_policy.mach.BroadcastCapacityResolution = 100;

  static const struct {
    PCWSTR Name;
    PCWSTR Desc;
    ULONG VideoAc;
    ULONG VideoDc;
    ULONG SpinAc;
    ULONG SpinDc;
  } defaults[3] = {
    {
      L"Home/Office Desk",
      L"Balanced desktop power configuration.",
      1200, 300, 1200, 600
    },
    {
      L"Portable/Laptop",
      L"Balanced portable power configuration.",
      900, 300, 900, 300
    },
    {
      L"Always On",
      L"High performance power configuration.",
      1200, 900, 0, 0
    },
  };

  for (UINT i = 0; i < 3; i++) {
    LEGACY_SCHEME *s = &g_schemes[i];
    memset(s, 0, sizeof(*s));
    s->Used = TRUE;
    s->Id = i;
    lstrcpynW(s->Name, defaults[i].Name, RTL_NUMBER_OF(s->Name));
    lstrcpynW(s->Desc, defaults[i].Desc, RTL_NUMBER_OF(s->Desc));
    s->Policy.user.Revision = 1;
    s->Policy.user.VideoTimeoutAc = defaults[i].VideoAc;
    s->Policy.user.VideoTimeoutDc = defaults[i].VideoDc;
    s->Policy.user.SpindownTimeoutAc = defaults[i].SpinAc;
    s->Policy.user.SpindownTimeoutDc = defaults[i].SpinDc;
    s->Policy.user.FanThrottleToleranceAc = 100;
    s->Policy.user.FanThrottleToleranceDc = 100;
    s->Policy.user.ForcedThrottleAc = 100;
    s->Policy.user.ForcedThrottleDc = 100;
    s->Policy.mach.Revision = 1;
    s->Policy.mach.MinThrottleAc = 5;
    s->Policy.mach.MinThrottleDc = 5;
    s->ProcPolicy.Revision = 1;
    s->ProcPolicy.ProcessorPolicyAc.Revision = 1;
    s->ProcPolicy.ProcessorPolicyDc.Revision = 1;
  }
}

static LEGACY_SCHEME *find_legacy_locked(UINT id)
{
  for (UINT i = 0; i < MAX_LEGACY_SCHEMES; i++) {
    if (g_schemes[i].Used && g_schemes[i].Id == id) {
      return &g_schemes[i];
    }
  }

  return nullptr;
}

typedef BOOLEAN (CALLBACK *LEGACY_ENUM_PROC)(
  UINT uiIndex, DWORD dwName, LPWSTR sName,
  DWORD dwDesc, LPWSTR sDesc, PVOID pp, LPARAM lParam
);

BOOLEAN WINAPI CanUserWritePwrScheme(void)
{
  HKEY key = nullptr;
  LSTATUS st = RegCreateKeyExW(
    HKEY_CURRENT_USER, L"Control Panel\\PowerCfg", 0, nullptr, 0,
    KEY_SET_VALUE, nullptr, &key, nullptr
  );
  if (st == ERROR_SUCCESS) {
    RegCloseKey(key);
    return TRUE;
  }

  SetLastError((DWORD)st);
  return FALSE;
}

BOOLEAN WINAPI GetActivePwrScheme(PUINT pui_id)
{
  if (!pui_id) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  RtlEnterCriticalSection(&g_pwr_lock);
  init_legacy_locked();
  *pui_id = g_active_scheme;
  RtlLeaveCriticalSection(&g_pwr_lock);
  return TRUE;
}

BOOLEAN WINAPI ReadPwrScheme(UINT ui_id, PVOID p_policy)
{
  if (!p_policy) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  RtlEnterCriticalSection(&g_pwr_lock);
  init_legacy_locked();
  LEGACY_SCHEME *s = find_legacy_locked(ui_id);
  if (!s) {
    RtlLeaveCriticalSection(&g_pwr_lock);
    SetLastError(ERROR_FILE_NOT_FOUND);
    return FALSE;
  }

  memcpy(p_policy, &s->Policy, sizeof(s->Policy));
  RtlLeaveCriticalSection(&g_pwr_lock);
  return TRUE;
}

BOOLEAN WINAPI WritePwrScheme(
  PUINT pui_id, LPCWSTR name, LPCWSTR desc, PVOID p_policy
) {
  if (!pui_id || !p_policy) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  RtlEnterCriticalSection(&g_pwr_lock);
  init_legacy_locked();
  LEGACY_SCHEME *s = find_legacy_locked(*pui_id);
  if (!s) {
    for (UINT i = 0; i < MAX_LEGACY_SCHEMES; i++) {
      if (!g_schemes[i].Used) {
        s = &g_schemes[i];
        memset(s, 0, sizeof(*s));
        s->Used = TRUE;
        s->Id = *pui_id;
        s->ProcPolicy.Revision = 1;
        break;
      }
    }
  }

  if (!s) {
    RtlLeaveCriticalSection(&g_pwr_lock);
    SetLastError(ERROR_OUTOFMEMORY);
    return FALSE;
  }

  if (name) {
    lstrcpynW(s->Name, name, RTL_NUMBER_OF(s->Name));
  }

  if (desc) {
    lstrcpynW(s->Desc, desc, RTL_NUMBER_OF(s->Desc));
  }

  memcpy(&s->Policy, p_policy, sizeof(s->Policy));
  RtlLeaveCriticalSection(&g_pwr_lock);
  return TRUE;
}

BOOLEAN WINAPI DeletePwrScheme(UINT ui_id)
{
  RtlEnterCriticalSection(&g_pwr_lock);
  init_legacy_locked();
  LEGACY_SCHEME *s = find_legacy_locked(ui_id);
  if (!s) {
    RtlLeaveCriticalSection(&g_pwr_lock);
    SetLastError(ERROR_FILE_NOT_FOUND);
    return FALSE;
  }

  if (ui_id == g_active_scheme) {
    RtlLeaveCriticalSection(&g_pwr_lock);
    SetLastError(ERROR_ACCESS_DENIED);
    return FALSE;
  }

  s->Used = FALSE;
  RtlLeaveCriticalSection(&g_pwr_lock);
  return TRUE;
}

BOOLEAN WINAPI EnumPwrSchemes(PVOID proc_ptr, LPARAM lparam)
{
  LEGACY_ENUM_PROC proc = (LEGACY_ENUM_PROC)proc_ptr;
  if (!proc) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  LEGACY_SCHEME snap[MAX_LEGACY_SCHEMES];
  UINT count = 0;

  RtlEnterCriticalSection(&g_pwr_lock);
  init_legacy_locked();
  for (UINT i = 0; i < MAX_LEGACY_SCHEMES; i++) {
    if (g_schemes[i].Used) {
      snap[count++] = g_schemes[i];
    }
  }
  RtlLeaveCriticalSection(&g_pwr_lock);

  for (UINT i = 0; i < count; i++) {
    DWORD name_cb = (DWORD)((lstrlenW(snap[i].Name) + 1) * sizeof(WCHAR));
    DWORD desc_cb = (DWORD)((lstrlenW(snap[i].Desc) + 1) * sizeof(WCHAR));
    if (!proc(snap[i].Id, name_cb, snap[i].Name,
              desc_cb, snap[i].Desc, &snap[i].Policy, lparam)) {
      break;
    }
  }

  return TRUE;
}

BOOLEAN WINAPI ReadGlobalPwrPolicy(PVOID p_global)
{
  if (!p_global) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  RtlEnterCriticalSection(&g_pwr_lock);
  init_legacy_locked();
  memcpy(p_global, &g_global_policy, sizeof(g_global_policy));
  RtlLeaveCriticalSection(&g_pwr_lock);
  return TRUE;
}

BOOLEAN WINAPI WriteGlobalPwrPolicy(PVOID p_global)
{
  if (!p_global) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  RtlEnterCriticalSection(&g_pwr_lock);
  init_legacy_locked();
  memcpy(&g_global_policy, p_global, sizeof(g_global_policy));
  RtlLeaveCriticalSection(&g_pwr_lock);
  return TRUE;
}

BOOLEAN WINAPI GetCurrentPowerPolicies(PVOID p_global, PVOID p_policy)
{
  if (!p_global || !p_policy) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  RtlEnterCriticalSection(&g_pwr_lock);
  init_legacy_locked();
  LEGACY_SCHEME *s = find_legacy_locked(g_active_scheme);
  memcpy(p_global, &g_global_policy, sizeof(g_global_policy));
  if (s) {
    memcpy(p_policy, &s->Policy, sizeof(s->Policy));
  }
  else {
    memset(p_policy, 0, sizeof(LEGACY_POWER_POLICY));
  }
  RtlLeaveCriticalSection(&g_pwr_lock);
  return TRUE;
}

BOOLEAN WINAPI SetActivePwrScheme(
  UINT ui_id, PVOID p_global, PVOID p_policy
) {
  RtlEnterCriticalSection(&g_pwr_lock);
  init_legacy_locked();
  LEGACY_SCHEME *s = find_legacy_locked(ui_id);
  if (!s) {
    RtlLeaveCriticalSection(&g_pwr_lock);
    SetLastError(ERROR_FILE_NOT_FOUND);
    return FALSE;
  }

  g_active_scheme = ui_id;
  if (p_global) {
    memcpy(&g_global_policy, p_global, sizeof(g_global_policy));
  }

  if (p_policy) {
    memcpy(&s->Policy, p_policy, sizeof(s->Policy));
  }

  RtlLeaveCriticalSection(&g_pwr_lock);
  return TRUE;
}

BOOLEAN WINAPI ReadProcessorPwrScheme(UINT ui_id, PVOID p_proc)
{
  if (!p_proc) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  RtlEnterCriticalSection(&g_pwr_lock);
  init_legacy_locked();
  LEGACY_SCHEME *s = find_legacy_locked(ui_id);
  if (!s) {
    RtlLeaveCriticalSection(&g_pwr_lock);
    SetLastError(ERROR_FILE_NOT_FOUND);
    return FALSE;
  }

  memcpy(p_proc, &s->ProcPolicy, sizeof(s->ProcPolicy));
  RtlLeaveCriticalSection(&g_pwr_lock);
  return TRUE;
}

BOOLEAN WINAPI WriteProcessorPwrScheme(UINT ui_id, PVOID p_proc)
{
  if (!p_proc) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  RtlEnterCriticalSection(&g_pwr_lock);
  init_legacy_locked();
  LEGACY_SCHEME *s = find_legacy_locked(ui_id);
  if (!s) {
    RtlLeaveCriticalSection(&g_pwr_lock);
    SetLastError(ERROR_FILE_NOT_FOUND);
    return FALSE;
  }

  memcpy(&s->ProcPolicy, p_proc, sizeof(s->ProcPolicy));
  RtlLeaveCriticalSection(&g_pwr_lock);
  return TRUE;
}

BOOLEAN WINAPI ValidatePowerPolicies(PVOID p_global, PVOID p_policy)
{
  if (!p_global && !p_policy) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (p_global) {
    LEGACY_GLOBAL_POWER_POLICY *gp = p_global;
    gp->user.Revision = 1;
    gp->mach.Revision = 1;
  }

  if (p_policy) {
    LEGACY_POWER_POLICY *pp = p_policy;
    pp->user.Revision = 1;
    pp->mach.Revision = 1;
    if (pp->user.ForcedThrottleAc > 100) {
      pp->user.ForcedThrottleAc = 100;
    }

    if (pp->user.ForcedThrottleDc > 100) {
      pp->user.ForcedThrottleDc = 100;
    }
  }

  return TRUE;
}

BOOLEAN WINAPI GetPwrDiskSpindownRange(PUINT pui_max, PUINT pui_min)
{
  if (!pui_max || !pui_min) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  *pui_max = 3600;
  *pui_min = 3;
  return TRUE;
}

BOOLEAN WINAPI IsAdminOverrideActive(PVOID p_policy)
{
  if (!p_policy) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  SetLastError(ERROR_SUCCESS);
  return FALSE;
}

BOOLEAN WINAPI DevicePowerOpen(ULONG flags)
{
  if (flags != 0) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  InterlockedIncrement(&g_dev_power_open);
  return TRUE;
}

BOOLEAN WINAPI DevicePowerClose(void)
{
  LONG prev = InterlockedCompareExchange(&g_dev_power_open, 0, 0);
  if (prev <= 0) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  InterlockedDecrement(&g_dev_power_open);
  return TRUE;
}

BOOLEAN WINAPI DevicePowerEnumDevices(
  ULONG query_index, ULONG query_flags, ULONG flags,
  PBYTE buffer, PULONG buffer_size
) {
  (void)query_index;
  (void)query_flags;
  (void)flags;
  if (!buffer_size || (*buffer_size && !buffer)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
  }

  if (InterlockedCompareExchange(&g_dev_power_open, 0, 0) <= 0) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }

  *buffer_size = 0;
  SetLastError(ERROR_NO_MORE_ITEMS);
  return FALSE;
}

DWORD WINAPI DevicePowerSetDeviceState(
  LPCWSTR device_desc, ULONG set_flags, PVOID set_data
) {
  (void)set_flags;
  (void)set_data;
  if (!device_desc || !*device_desc) {
    return ERROR_INVALID_PARAMETER;
  }

  return ERROR_FILE_NOT_FOUND;
}

typedef void (WINAPI *EFFECTIVE_POWER_MODE_CB)(ULONG mode, PVOID context);

typedef struct EPM_REG {
  struct EPM_REG *Next;
  ULONG Version;
  EFFECTIVE_POWER_MODE_CB Callback;
  PVOID Context;
} EPM_REG;

typedef struct PWR_HANDLE {
  struct PWR_HANDLE *Next;
  ULONG Kind;
  PVOID Callback;
  PVOID Context;
  ULONG State;
} PWR_HANDLE;

static EPM_REG *g_epm_regs;
static PWR_HANDLE *g_pwr_handles;

static ULONG current_effective_mode(void)
{
  static const GUID guid_saver = {
    0xA1841308, 0x3541, 0x4FAB,
    {0xBC, 0x81, 0xF7, 0x15, 0x56, 0xF2, 0x0B, 0x4A}
  };
  static const GUID guid_perf = {
    0x8C5E7FDA, 0xE8BF, 0x4A96,
    {0x9A, 0x85, 0xA6, 0xE2, 0x3A, 0x8C, 0x63, 0x5C}
  };

  GUID *active = nullptr;
  ULONG mode = 2;
  if (PowerGetActiveScheme(nullptr, &active) == ERROR_SUCCESS && active) {
    if (!memcmp(active, &guid_saver, sizeof(GUID))) {
      mode = 1;
    }
    else if (!memcmp(active, &guid_perf, sizeof(GUID))) {
      mode = 3;
    }

    LocalFree(active);
  }

  return mode;
}

HRESULT WINAPI PowerRegisterForEffectivePowerModeNotifications(
  ULONG version, PVOID callback, PVOID context, PVOID *handle
) {
  if ((version != 1 && version != 2) || !callback || !handle) {
    return E_INVALIDARG;
  }

  EPM_REG *reg = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*reg));
  if (!reg) {
    return HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_MEMORY);
  }

  reg->Version = version;
  reg->Callback = (EFFECTIVE_POWER_MODE_CB)callback;
  reg->Context = context;

  RtlEnterCriticalSection(&g_pwr_lock);
  reg->Next = g_epm_regs;
  g_epm_regs = reg;
  RtlLeaveCriticalSection(&g_pwr_lock);

  *handle = reg;
  reg->Callback(current_effective_mode(), context);
  return S_OK;
}

HRESULT WINAPI PowerUnregisterFromEffectivePowerModeNotifications(
  PVOID handle
) {
  if (!handle) {
    return E_INVALIDARG;
  }

  EPM_REG *victim = nullptr;
  RtlEnterCriticalSection(&g_pwr_lock);
  for (EPM_REG **pp = &g_epm_regs; *pp; pp = &(*pp)->Next) {
    if (*pp == handle) {
      victim = *pp;
      *pp = victim->Next;
      break;
    }
  }
  RtlLeaveCriticalSection(&g_pwr_lock);

  if (!victim) {
    return E_INVALIDARG;
  }

  HeapFree(GetProcessHeap(), 0, victim);
  return S_OK;
}

static DWORD alloc_pwr_handle(ULONG kind, PVOID cb, PVOID *out)
{
  if (!out) {
    return ERROR_INVALID_PARAMETER;
  }

  PWR_HANDLE *h = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*h));
  if (!h) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  h->Kind = kind;
  h->Callback = cb;

  RtlEnterCriticalSection(&g_pwr_lock);
  h->Next = g_pwr_handles;
  g_pwr_handles = h;
  RtlLeaveCriticalSection(&g_pwr_lock);

  *out = h;
  return ERROR_SUCCESS;
}

static DWORD close_pwr_handle(ULONG kind, PVOID handle)
{
  if (!handle) {
    return ERROR_INVALID_HANDLE;
  }

  PWR_HANDLE *victim = nullptr;
  RtlEnterCriticalSection(&g_pwr_lock);
  for (PWR_HANDLE **pp = &g_pwr_handles; *pp; pp = &(*pp)->Next) {
    if (*pp == handle && (*pp)->Kind == kind) {
      victim = *pp;
      *pp = victim->Next;
      break;
    }
  }
  RtlLeaveCriticalSection(&g_pwr_lock);

  if (!victim) {
    return ERROR_INVALID_HANDLE;
  }

  HeapFree(GetProcessHeap(), 0, victim);
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerRegisterEnvironmentalMonitor(PVOID cb, PVOID *handle)
{
  return alloc_pwr_handle(1, cb, handle);
}

DWORD WINAPI PowerCloseEnvironmentalMonitor(PVOID handle)
{
  return close_pwr_handle(1, handle);
}

DWORD WINAPI PowerUpdateEnvironmentalMonitorState(
  PVOID handle, ULONG state, ULONG flags
) {
  (void)flags;
  if (!handle) {
    return ERROR_INVALID_HANDLE;
  }

  RtlEnterCriticalSection(&g_pwr_lock);
  for (PWR_HANDLE *h = g_pwr_handles; h; h = h->Next) {
    if (h == handle && h->Kind == 1) {
      h->State = state;
      RtlLeaveCriticalSection(&g_pwr_lock);
      return ERROR_SUCCESS;
    }
  }
  RtlLeaveCriticalSection(&g_pwr_lock);
  return ERROR_INVALID_HANDLE;
}

DWORD WINAPI PowerUpdateEnvironmentalMonitorThresholds(
  PVOID handle, PVOID thresholds, ULONG count
) {
  (void)count;
  if (!handle) {
    return ERROR_INVALID_HANDLE;
  }

  if (!thresholds) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlEnterCriticalSection(&g_pwr_lock);
  for (PWR_HANDLE *h = g_pwr_handles; h; h = h->Next) {
    if (h == handle && h->Kind == 1) {
      RtlLeaveCriticalSection(&g_pwr_lock);
      return ERROR_SUCCESS;
    }
  }
  RtlLeaveCriticalSection(&g_pwr_lock);
  return ERROR_INVALID_HANDLE;
}

DWORD WINAPI PowerRegisterLimitsPolicy(PVOID policy, PVOID *handle)
{
  return alloc_pwr_handle(2, policy, handle);
}

DWORD WINAPI PowerCloseLimitsPolicy(PVOID handle)
{
  return close_pwr_handle(2, handle);
}

DWORD WINAPI PowerRegisterLimitsMitigation(PVOID mit, PVOID *handle)
{
  return alloc_pwr_handle(3, mit, handle);
}

DWORD WINAPI PowerCloseLimitsMitigation(PVOID handle)
{
  return close_pwr_handle(3, handle);
}

DWORD WINAPI PowerUpdateLimitsMitigation(PVOID handle, PVOID mit)
{
  if (!handle) {
    return ERROR_INVALID_HANDLE;
  }

  if (!mit) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlEnterCriticalSection(&g_pwr_lock);
  for (PWR_HANDLE *h = g_pwr_handles; h; h = h->Next) {
    if (h == handle && h->Kind == 3) {
      h->Callback = mit;
      RtlLeaveCriticalSection(&g_pwr_lock);
      return ERROR_SUCCESS;
    }
  }
  RtlLeaveCriticalSection(&g_pwr_lock);
  return ERROR_INVALID_HANDLE;
}

DWORD WINAPI PowerReadACValueIndexEx(
  HKEY root, const GUID *scheme, const GUID *subgroup,
  const GUID *setting, LPDWORD index, PVOID a6, PVOID a7
) {
  (void)a6;
  (void)a7;
  return PowerReadACValueIndex(root, scheme, subgroup, setting, index);
}

DWORD WINAPI PowerReadDCValueIndexEx(
  HKEY root, const GUID *scheme, const GUID *subgroup,
  const GUID *setting, LPDWORD index, PVOID a6, PVOID a7
) {
  (void)a6;
  (void)a7;
  return PowerReadDCValueIndex(root, scheme, subgroup, setting, index);
}

DWORD WINAPI PowerReadSecurityDescriptor(
  ULONG access_flags, const GUID *power_guid, PWSTR *sddl_out
) {
  (void)access_flags;
  (void)power_guid;
  if (!sddl_out) {
    return ERROR_INVALID_PARAMETER;
  }

  static const WCHAR def_sddl[] =
    L"O:BAG:SYD:(A;;GA;;;BA)(A;;GA;;;SY)(A;;GR;;;WD)";
  PWSTR copy = LocalAlloc(LMEM_FIXED, sizeof(def_sddl));
  if (!copy) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  memcpy(copy, def_sddl, sizeof(def_sddl));
  *sddl_out = copy;
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerWriteSecurityDescriptor(
  ULONG access_flags, const GUID *power_guid, PCWSTR sddl
) {
  (void)access_flags;
  (void)power_guid;
  if (!sddl || !*sddl) {
    return ERROR_INVALID_PARAMETER;
  }

  return ERROR_SUCCESS;
}

DWORD WINAPI PowerImportPowerScheme(
  HKEY root, LPCWSTR path, GUID **dst_scheme
) {
  (void)root;
  if (!path || !*path || !dst_scheme) {
    return ERROR_INVALID_PARAMETER;
  }

  if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) {
    return ERROR_FILE_NOT_FOUND;
  }

  GUID *g = LocalAlloc(LMEM_FIXED, sizeof(GUID));
  if (!g) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  GUID *active = nullptr;
  if (PowerGetActiveScheme(nullptr, &active) == ERROR_SUCCESS && active) {
    *g = *active;
    LocalFree(active);
  }
  else {
    memset(g, 0, sizeof(*g));
  }

  *dst_scheme = g;
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerRestoreDefaultPowerSchemes(void)
{
  RtlEnterCriticalSection(&g_pwr_lock);
  g_legacy_init = FALSE;
  init_legacy_locked();
  RtlLeaveCriticalSection(&g_pwr_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerReplaceDefaultPowerSchemes(void)
{
  return PowerRestoreDefaultPowerSchemes();
}

static LONG g_override_epoch;
static LONG g_setting_epoch;
static LONG g_limits_events;
static LONG g_thermal_events;
static ULONG_PTR g_away_prediction[4];
static BYTE g_brightness_state[32];

DWORD WINAPI PowerApplyPowerRequestOverride(void)
{
  InterlockedIncrement(&g_override_epoch);
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerApplySettingChanges(
  const GUID *subgroup,
  const GUID *setting
) {
  (void)subgroup;
  (void)setting;
  InterlockedIncrement(&g_setting_epoch);
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerCleanupOverrides(void)
{
  InterlockedExchange(&g_override_epoch, 0);
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerRefreshProfileSettings(void)
{
  RtlEnterCriticalSection(&g_pwr_lock);
  init_legacy_locked();
  InterlockedIncrement(&g_setting_epoch);
  RtlLeaveCriticalSection(&g_pwr_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerGetProfiles(PVOID buf, PULONG size)
{
  if (!size || (*size && !buf)) {
    return ERROR_INVALID_PARAMETER;
  }

  *size = 0;
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerEnumerateSettings(PVOID buf, PULONG size)
{
  if (!size || (*size && !buf)) {
    return ERROR_INVALID_PARAMETER;
  }

  *size = 0;
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerReadProfileAlias(
  const GUID *profile, const GUID *alias, PVOID buf, PULONG size
) {
  (void)profile;
  (void)alias;
  if (!size || (*size && !buf)) {
    return ERROR_INVALID_PARAMETER;
  }

  return ERROR_FILE_NOT_FOUND;
}

DWORD WINAPI PowerWriteACProfileIndex(
  HKEY root, const GUID *scheme, ULONG profile_id, DWORD value
) {
  (void)root;
  (void)scheme;
  g_profile_ac[profile_id % 32] = value;
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerWriteDCProfileIndex(
  HKEY root, const GUID *scheme, ULONG profile_id, DWORD value
) {
  (void)root;
  (void)scheme;
  g_profile_dc[profile_id % 32] = value;
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerRestoreACProfileIndex(
  HKEY root, const GUID *scheme, ULONG profile_id
) {
  (void)root;
  (void)scheme;
  g_profile_ac[profile_id % 32] = 0;
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerRestoreDCProfileIndex(
  HKEY root, const GUID *scheme, ULONG profile_id
) {
  (void)root;
  (void)scheme;
  g_profile_dc[profile_id % 32] = 0;
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerSetAlsBrightnessOffset(LONG offset)
{
  InterlockedExchange(&g_als_offset, offset);
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerSetBrightnessAndTransitionTimes(PVOID params)
{
  if (!params) {
    return ERROR_INVALID_PARAMETER;
  }

  RtlEnterCriticalSection(&g_pwr_lock);
  memcpy(g_brightness_state, params, sizeof(g_brightness_state));
  RtlLeaveCriticalSection(&g_pwr_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerSetUserAwayPrediction(
  ULONG_PTR a1, ULONG_PTR a2, ULONG_PTR a3, ULONG_PTR a4
) {
  RtlEnterCriticalSection(&g_pwr_lock);
  g_away_prediction[0] = a1;
  g_away_prediction[1] = a2;
  g_away_prediction[2] = a3;
  g_away_prediction[3] = a4;
  RtlLeaveCriticalSection(&g_pwr_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerClearUserAwayPrediction(ULONG_PTR a1)
{
  (void)a1;
  RtlEnterCriticalSection(&g_pwr_lock);
  memset(g_away_prediction, 0, sizeof(g_away_prediction));
  RtlLeaveCriticalSection(&g_pwr_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerGetUserAwayMinPredictionConfidence(PULONG confidence)
{
  if (!confidence) {
    return ERROR_INVALID_PARAMETER;
  }

  *confidence = g_away_confidence;
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerGetAdaptiveStandbyDiagnostics(
  ULONG level, PVOID buf, PULONG size
) {
  (void)level;
  if (!size || (*size && !buf)) {
    return ERROR_INVALID_PARAMETER;
  }

  if (*size) {
    memset(buf, 0, *size);
  }

  return ERROR_SUCCESS;
}

DWORD WINAPI PowerReportLimitsEvent(PVOID evt)
{
  if (!evt) {
    return ERROR_INVALID_PARAMETER;
  }

  InterlockedIncrement(&g_limits_events);
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerReportThermalEvent(PVOID evt)
{
  if (!evt) {
    return ERROR_INVALID_PARAMETER;
  }

  InterlockedIncrement(&g_thermal_events);
  return ERROR_SUCCESS;
}

DWORD WINAPI GUIDFormatToGlobalPowerPolicy(ULONG flags, PVOID policy)
{
  (void)flags;
  if (!policy) {
    return ERROR_INVALID_PARAMETER;
  }

  return ReadGlobalPwrPolicy(policy) ? ERROR_SUCCESS : GetLastError();
}

DWORD WINAPI GUIDFormatToPowerPolicy(ULONG flags, PVOID policy)
{
  (void)flags;
  if (!policy) {
    return ERROR_INVALID_PARAMETER;
  }

  UINT id = 0;
  GetActivePwrScheme(&id);
  return ReadPwrScheme(id, policy) ? ERROR_SUCCESS : GetLastError();
}

DWORD WINAPI PowerPolicyToGUIDFormat(ULONG flags, PVOID policy)
{
  (void)flags;
  if (!policy) {
    return ERROR_INVALID_PARAMETER;
  }

  UINT id = 0;
  GetActivePwrScheme(&id);
  return WritePwrScheme(&id, L"Balanced", L"", policy)
    ? ERROR_SUCCESS
    : GetLastError();
}

DWORD WINAPI LoadCurrentPwrScheme(
  HWND hwnd, HINSTANCE hinst, LPSTR cmdline, INT show
) {
  (void)hwnd;
  (void)hinst;
  (void)cmdline;
  (void)show;
  RtlEnterCriticalSection(&g_pwr_lock);
  init_legacy_locked();
  RtlLeaveCriticalSection(&g_pwr_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI MergeLegacyPwrScheme(
  HWND hwnd, HINSTANCE hinst, LPSTR cmdline, INT show
) {
  return LoadCurrentPwrScheme(hwnd, hinst, cmdline, show);
}

DWORD WINAPI PowerDebugDifPowerPolicies(
  PVOID a1, PVOID a2, PVOID a3, PVOID a4
) {
  (void)a3;
  (void)a4;
  if (!a1 || !a2) {
    return ERROR_INVALID_PARAMETER;
  }

  if (memcmp(a1, a2, sizeof(LEGACY_POWER_POLICY)) != 0) {
    OutputDebugStringA("PowerPolicy differs\n");
  }

  return ERROR_SUCCESS;
}

DWORD WINAPI PowerDebugDifSystemPowerPolicies(
  PVOID a1, PVOID a2, PVOID a3, PVOID a4
) {
  (void)a3;
  (void)a4;
  if (!a1 || !a2) {
    return ERROR_INVALID_PARAMETER;
  }

  if (memcmp(a1, a2, sizeof(LEGACY_GLOBAL_POWER_POLICY)) != 0) {
    OutputDebugStringA("SystemPowerPolicy differs\n");
  }

  return ERROR_SUCCESS;
}

DWORD WINAPI PowerDebugDumpPowerPolicy(PVOID a1, PVOID a2, PVOID a3)
{
  (void)a2;
  (void)a3;
  if (!a1) {
    return ERROR_INVALID_PARAMETER;
  }

  OutputDebugStringA("PowerPolicy dump\n");
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerDebugDumpPowerScheme(PVOID a1, PVOID a2, PVOID a3)
{
  (void)a2;
  (void)a3;
  if (!a1) {
    return ERROR_INVALID_PARAMETER;
  }

  OutputDebugStringA("PowerScheme dump\n");
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerDebugDumpSystemPowerCapabilities(
  PVOID a1, PVOID a2, PVOID a3
) {
  (void)a2;
  (void)a3;
  if (!a1) {
    return ERROR_INVALID_PARAMETER;
  }

  OutputDebugStringA("SystemPowerCapabilities dump\n");
  return ERROR_SUCCESS;
}

DWORD WINAPI PowerDebugDumpSystemPowerPolicy(PVOID a1, PVOID a2, PVOID a3)
{
  (void)a2;
  (void)a3;
  if (!a1) {
    return ERROR_INVALID_PARAMETER;
  }

  OutputDebugStringA("SystemPowerPolicy dump\n");
  return ERROR_SUCCESS;
}
