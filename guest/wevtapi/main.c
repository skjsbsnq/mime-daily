#include "wevtapi_private.h"

#define OBJ_EVENT ((KIND)100)

typedef enum {
  EV_DATA_STATIC = 0,
  EV_DATA_KERNEL_START,
  EV_DATA_EVENTLOG_VER,
  EV_DATA_VSM_POLICY,
} EV_DATA_KIND;

typedef enum {
  EV_PID_SYSTEM = 0,
  EV_PID_SCM,
  EV_PID_LSASS,
  EV_PID_SVCHOST,
} EV_PID_KIND;

typedef struct {
  LPCWSTR channel;
  LPCWSTR provider;
  LPCWSTR provider_guid;
  DWORD event_id;
  BYTE level;
  WORD task;
  DWORD offset_ms;
  EV_PID_KIND pid_kind;
  EV_DATA_KIND data_kind;
  LPCWSTR event_data;
} BOOT_EVENT;

static const BOOT_EVENT g_boot_events[] = {
  {
    L"System",
    L"Microsoft-Windows-Kernel-General",
    L"{a68ca8b7-004f-d7b6-a698-07e2de0f1f5d}",
    12, 4, 1, 0, EV_PID_SYSTEM, EV_DATA_KERNEL_START, L"",
  },
  {
    L"System",
    L"EventLog",
    L"{fc65ddd8-d6ef-4962-83d5-6e5cfe9ce148}",
    6009, 4, 0, 450, EV_PID_SCM, EV_DATA_EVENTLOG_VER, L"",
  },
  {
    L"System",
    L"EventLog",
    L"{fc65ddd8-d6ef-4962-83d5-6e5cfe9ce148}",
    6005, 4, 0, 460, EV_PID_SCM, EV_DATA_STATIC, L"",
  },
  {
    L"System",
    L"Service Control Manager",
    L"{555908d1-a6d7-4695-8e1e-26931d2012f4}",
    7036, 4, 0, 920, EV_PID_SCM, EV_DATA_STATIC,
    L"<Data Name='param1'>Windows Event Log</Data>"
    L"<Data Name='param2'>running</Data>",
  },
  {
    L"System",
    L"Service Control Manager",
    L"{555908d1-a6d7-4695-8e1e-26931d2012f4}",
    7036, 4, 0, 1180, EV_PID_SCM, EV_DATA_STATIC,
    L"<Data Name='param1'>Security Center</Data>"
    L"<Data Name='param2'>running</Data>",
  },
  {
    L"Security",
    L"Microsoft-Windows-Security-Auditing",
    L"{54849625-5478-4994-a5ba-3e3b0328c30d}",
    4608, 0, 12288, 350, EV_PID_LSASS, EV_DATA_STATIC, L"",
  },
  {
    L"Security",
    L"Microsoft-Windows-Security-Auditing",
    L"{54849625-5478-4994-a5ba-3e3b0328c30d}",
    4624, 0, 12544, 850, EV_PID_LSASS, EV_DATA_STATIC,
    L"<Data Name='SubjectUserSid'>S-1-5-18</Data>"
    L"<Data Name='SubjectUserName'>SYSTEM</Data>"
    L"<Data Name='SubjectDomainName'>NT AUTHORITY</Data>"
    L"<Data Name='LogonType'>5</Data>",
  },
  {
    L"Application",
    L"Microsoft-Windows-User Profiles Service",
    L"{89b1e9f0-5aff-44a6-9b44-0a07a7ce5845}",
    1531, 4, 0, 1250, EV_PID_SVCHOST, EV_DATA_STATIC, L"",
  },
  {
    L"Application",
    L"Microsoft-Windows-Security-SPP",
    L"{e23b33b0-c8c9-472c-a5f9-f2bdfea0f156}",
    900, 4, 0, 1340, EV_PID_SVCHOST, EV_DATA_STATIC,
    L"<Data>10.0.26300</Data>",
  },
  {
    L"Microsoft-Windows-Kernel-Boot/Operational",
    L"Microsoft-Windows-Kernel-Boot",
    L"{15ca44ff-4d7a-4baa-bba5-0998955e531e}",
    18, 4, 18, 40, EV_PID_SYSTEM, EV_DATA_STATIC,
    L"<Data Name='BootMenuPolicy'>1</Data>",
  },
  {
    L"Microsoft-Windows-Kernel-Boot/Operational",
    L"Microsoft-Windows-Kernel-Boot",
    L"{15ca44ff-4d7a-4baa-bba5-0998955e531e}",
    20, 4, 20, 80, EV_PID_SYSTEM, EV_DATA_STATIC,
    L"<Data Name='LastBootGood'>true</Data>",
  },
  {
    L"Microsoft-Windows-Kernel-Boot/Operational",
    L"Microsoft-Windows-Kernel-Boot",
    L"{15ca44ff-4d7a-4baa-bba5-0998955e531e}",
    27, 4, 27, 110, EV_PID_SYSTEM, EV_DATA_STATIC,
    L"<Data Name='BootType'>0</Data>",
  },
  {
    L"Microsoft-Windows-Kernel-Boot/Operational",
    L"Microsoft-Windows-Kernel-Boot",
    L"{15ca44ff-4d7a-4baa-bba5-0998955e531e}",
    32, 4, 32, 140, EV_PID_SYSTEM, EV_DATA_STATIC,
    L"<Data Name='BootMenuTime'>0</Data>",
  },
  {
    L"Microsoft-Windows-Kernel-Boot/Operational",
    L"Microsoft-Windows-Kernel-Boot",
    L"{15ca44ff-4d7a-4baa-bba5-0998955e531e}",
    153, 4, 153, 180, EV_PID_SYSTEM, EV_DATA_VSM_POLICY, L"",
  },
  {
    L"Microsoft-Windows-CodeIntegrity/Operational",
    L"Microsoft-Windows-CodeIntegrity",
    L"{4ee76bd8-3cf4-44a0-a0ac-3937643e37a3}",
    3099, 4, 1, 220, EV_PID_SYSTEM, EV_DATA_STATIC,
    L"<Data Name='PolicyNameLength'>7</Data>"
    L"<Data Name='PolicyNameBuffer'>Default</Data>",
  },
  {
    L"Microsoft-Windows-CodeIntegrity/Operational",
    L"Microsoft-Windows-CodeIntegrity",
    L"{4ee76bd8-3cf4-44a0-a0ac-3937643e37a3}",
    3101, 4, 1, 260, EV_PID_SYSTEM, EV_DATA_STATIC,
    L"<Data Name='Status'>0</Data>",
  },
  {
    L"Microsoft-Windows-TPM-WMI/Operational",
    L"Microsoft-Windows-TPM-WMI",
    L"{7d5387b0-cbe0-11da-a94d-0800200c9a66}",
    1796, 4, 0, 610, EV_PID_SYSTEM, EV_DATA_STATIC,
    L"<Data Name='ErrorCode'>0</Data>",
  },
  {
    L"Microsoft-Windows-TPM-WMI/Operational",
    L"Microsoft-Windows-TPM-WMI",
    L"{7d5387b0-cbe0-11da-a94d-0800200c9a66}",
    1801, 4, 0, 640, EV_PID_SYSTEM, EV_DATA_STATIC,
    L"<Data Name='Status'>0</Data>",
  },
  {
    L"Microsoft-Windows-DeviceGuard/Operational",
    L"Microsoft-Windows-DeviceGuard",
    L"{f71e6700-1e4b-4b64-9a4e-64c265378033}",
    7000, 4, 0, 700, EV_PID_SYSTEM, EV_DATA_STATIC,
    L"<Data Name='Status'>0</Data>",
  },
};

typedef struct {
  int channel;
  BOOL reverse;
  DWORD count;
  DWORD pos;
  UINT indices[RTL_NUMBER_OF(g_boot_events)];
} QUERY_STATE;

typedef struct {
  DWORD flags;
  DWORD path_count;
  DWORD path_offsets[1];
} CONTEXT_STATE;

typedef struct {
  UINT global_index;
  ULONGLONG record_id;
} EVENT_STATE;

typedef struct {
  BOOL has_entry;
  ULONGLONG record_id;
  WCHAR channel[128];
} BOOKMARK_STATE;

typedef struct {
  WCHAR build_ver[16];
  DWORD qfe_ver;
  DWORD vsm_policy;
  DWORD scm_pid;
  DWORD lsass_pid;
  DWORD svchost_pid;
} BOOT_META;

static BOOT_META g_boot_meta;
static INIT_ONCE g_boot_meta_once = INIT_ONCE_STATIC_INIT;

static DWORD find_process_pid(LPCWSTR image_name)
{
  ULONG sz = 65536;
  BYTE *buf = nullptr;
  for (int tries = 0; tries < 4; tries++) {
    buf = HeapAlloc(GetProcessHeap(), 0, sz);
    if (!buf)
      return 0;
    ULONG got = 0;
    NTSTATUS st = NtQuerySystemInformation(SystemProcessInformation, buf, sz,
                                           &got);
    if (NT_SUCCESS(st))
      break;
    HeapFree(GetProcessHeap(), 0, buf);
    buf = nullptr;
    if ((ULONG)st != 0xC0000004u)
      return 0;
    sz = got > sz ? got + 8192 : sz * 2;
  }
  if (!buf)
    return 0;

  DWORD pid = 0;
  ULONG off = 0;
  for (;;) {
    const SYSTEM_PROCESS_INFORMATION *p =
      (const SYSTEM_PROCESS_INFORMATION *)(buf + off);
    if (p->ImageName.Buffer && p->ImageName.Length) {
      SIZE_T n = p->ImageName.Length / sizeof(WCHAR);
      SIZE_T want = wcslen(image_name);
      if (n == want && !_wcsnicmp(p->ImageName.Buffer, image_name, n)) {
        pid = (DWORD)(ULONG_PTR)p->UniqueProcessId;
        break;
      }
    }
    if (!p->NextEntryOffset)
      break;
    off += p->NextEntryOffset;
  }
  HeapFree(GetProcessHeap(), 0, buf);
  return pid;
}

static BOOL read_reg_dword(LPCWSTR path, LPCWSTR name, DWORD *out)
{
  HKEY key;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_QUERY_VALUE, &key) !=
      ERROR_SUCCESS)
    return FALSE;
  DWORD type = 0, val = 0, sz = sizeof(val);
  LONG err = RegQueryValueExW(key, name, nullptr, &type, (LPBYTE)&val, &sz);
  RegCloseKey(key);
  if (err == ERROR_SUCCESS && type == REG_DWORD) {
    *out = val;
    return TRUE;
  }
  return FALSE;
}

static void copy_wstr(WCHAR *dst, DWORD cap, LPCWSTR src)
{
  if (!dst || !cap)
    return;
  if (!src) {
    dst[0] = 0;
    return;
  }
  SIZE_T len = wcslen(src);
  if (len >= cap)
    len = cap - 1;
  memcpy(dst, src, len * sizeof(WCHAR));
  dst[len] = 0;
}

static BOOL WINAPI init_boot_meta_cb(INIT_ONCE *once, void *param,
                                     void **context)
{
  (void)once;
  (void)param;
  (void)context;

  wcscpy(g_boot_meta.build_ver, L"26300");
  g_boot_meta.qfe_ver = 0;
  g_boot_meta.vsm_policy = 0;

  HKEY key;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                    L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", 0,
                    KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
    WCHAR tmp[32] = {};
    DWORD type = 0, sz = sizeof(tmp) - sizeof(WCHAR);
    if (RegQueryValueExW(key, L"CurrentBuild", nullptr, &type, (LPBYTE)tmp,
                         &sz) == ERROR_SUCCESS &&
        type == REG_SZ && tmp[0]) {
      copy_wstr(g_boot_meta.build_ver, RTL_NUMBER_OF(g_boot_meta.build_ver),
                tmp);
    }
    DWORD ubr = 0;
    sz = sizeof(ubr);
    if (RegQueryValueExW(key, L"UBR", nullptr, &type, (LPBYTE)&ubr, &sz) ==
        ERROR_SUCCESS && type == REG_DWORD)
      g_boot_meta.qfe_ver = ubr;
    RegCloseKey(key);
  }

  DWORD vbs = 0, hvci = 0, ci_hvci = 0;
  read_reg_dword(L"SYSTEM\\CurrentControlSet\\Control\\DeviceGuard",
                 L"EnableVirtualizationBasedSecurity", &vbs);
  read_reg_dword(
    L"SYSTEM\\CurrentControlSet\\Control\\DeviceGuard\\Scenarios\\"
    L"HypervisorEnforcedCodeIntegrity",
    L"Enabled", &hvci);
  read_reg_dword(L"SYSTEM\\CurrentControlSet\\Control\\CI\\State",
                 L"HVCIEnabled", &ci_hvci);
  if (vbs)
    g_boot_meta.vsm_policy = (hvci || ci_hvci) ? 3u : 1u;

  DWORD scm = find_process_pid(L"services.exe");
  DWORD lsass = find_process_pid(L"lsass.exe");
  DWORD svchost = find_process_pid(L"svchost.exe");
  g_boot_meta.scm_pid = scm ? scm : 620u;
  g_boot_meta.lsass_pid = lsass ? lsass : (scm ? scm : 636u);
  g_boot_meta.svchost_pid = svchost ? svchost : g_boot_meta.scm_pid;
  return TRUE;
}

static const BOOT_META *get_boot_meta(void)
{
  InitOnceExecuteOnce(&g_boot_meta_once, init_boot_meta_cb, nullptr, nullptr);
  return &g_boot_meta;
}

static void event_pid_tid(const BOOT_EVENT *e, DWORD *pid, DWORD *tid)
{
  const BOOT_META *m = get_boot_meta();
  switch (e->pid_kind) {
    case EV_PID_SCM:
      *pid = m->scm_pid;
      *tid = m->scm_pid + 4u;
      break;
    case EV_PID_LSASS:
      *pid = m->lsass_pid;
      *tid = m->lsass_pid + 4u;
      break;
    case EV_PID_SVCHOST:
      *pid = m->svchost_pid;
      *tid = m->svchost_pid + 4u;
      break;
    default:
      *pid = 4u;
      *tid = 8u;
      break;
  }
}

static void format_event_data(const BOOT_EVENT *e, WCHAR *out, DWORD cap)
{
  const BOOT_META *m = get_boot_meta();
  if (!cap)
    return;
  out[0] = 0;
  switch (e->data_kind) {
    case EV_DATA_KERNEL_START:
      _snwprintf(out, cap - 1,
                 L"<Data Name='MajorVersion'>10</Data>"
                 L"<Data Name='MinorVersion'>0</Data>"
                 L"<Data Name='BuildVersion'>%ls</Data>"
                 L"<Data Name='QfeVersion'>%lu</Data>"
                 L"<Data Name='BootMode'>0</Data>",
                 m->build_ver, (unsigned long)m->qfe_ver);
      break;
    case EV_DATA_EVENTLOG_VER:
      _snwprintf(out, cap - 1,
                 L"<Data>10.00.</Data><Data>%ls</Data>"
                 L"<Data>Multiprocessor Free</Data>",
                 m->build_ver);
      break;
    case EV_DATA_VSM_POLICY:
      _snwprintf(out, cap - 1, L"<Data Name='VsmPolicy'>%lu</Data>",
                 (unsigned long)m->vsm_policy);
      break;
    default:
      copy_wstr(out, cap, e->event_data);
      break;
  }
  out[cap - 1] = 0;
}

static int hex_nibble(WCHAR c)
{
  if (c >= L'0' && c <= L'9')
    return c - L'0';
  if (c >= L'a' && c <= L'f')
    return c - L'a' + 10;
  if (c >= L'A' && c <= L'F')
    return c - L'A' + 10;
  return -1;
}

static BOOL parse_hex_u32(LPCWSTR p, int digits, ULONG *out)
{
  ULONG v = 0;
  for (int i = 0; i < digits; i++) {
    int d = hex_nibble(p[i]);
    if (d < 0)
      return FALSE;
    v = (v << 4) | (ULONG)d;
  }
  *out = v;
  return TRUE;
}

BOOL EvtParseGuid(LPCWSTR text, GUID *out)
{
  if (!text || !out)
    return FALSE;
  LPCWSTR p = text;
  if (*p == L'{')
    p++;
  if (wcslen(p) < 36 || p[8] != L'-' || p[13] != L'-' ||
      p[18] != L'-' || p[23] != L'-')
    return FALSE;

  ULONG d1 = 0, d2 = 0, d3 = 0, b = 0;
  if (!parse_hex_u32(p, 8, &d1) || !parse_hex_u32(p + 9, 4, &d2) ||
      !parse_hex_u32(p + 14, 4, &d3))
    return FALSE;
  out->Data1 = d1;
  out->Data2 = (USHORT)d2;
  out->Data3 = (USHORT)d3;

  static const int offs[8] = {19, 21, 24, 26, 28, 30, 32, 34};
  for (int i = 0; i < 8; i++) {
    if (!parse_hex_u32(p + offs[i], 2, &b))
      return FALSE;
    out->Data4[i] = (BYTE)b;
  }
  return TRUE;
}

static ULONGLONG boot_filetime(void)
{
  static ULONGLONG cached;
  if (!cached) {
    FILETIME ft = {};
    GetSystemTimeAsFileTime(&ft);
    ULONGLONG now = ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    ULONGLONG up = GetTickCount64() * 10000ull;
    cached = now > up ? now - up : now;
  }
  return cached;
}

static void computer_name(WCHAR out[64])
{
  DWORD sz = 64;
  if (!GetComputerNameW(out, &sz) || !out[0])
    wcscpy(out, L"WORKSTATION");
}

static ULONGLONG event_time_ft(UINT idx)
{
  return boot_filetime() + (ULONGLONG)g_boot_events[idx].offset_ms * 10000ull;
}

static ULONGLONG record_id_for(UINT idx)
{
  LPCWSTR ch = g_boot_events[idx].channel;
  ULONGLONG rec = 1;
  for (UINT i = 0; i < idx; i++) {
    if (!_wcsicmp(g_boot_events[i].channel, ch))
      rec++;
  }
  return rec;
}

static DWORD channel_event_count(LPCWSTR channel)
{
  if (!channel)
    return 0;
  DWORD n = 0;
  for (UINT i = 0; i < RTL_NUMBER_OF(g_boot_events); i++) {
    if (!_wcsicmp(g_boot_events[i].channel, channel))
      n++;
  }
  return n;
}

static LPCWSTR skip_ws(LPCWSTR p, LPCWSTR end)
{
  while (p < end && (*p == L' ' || *p == L'\t' || *p == L'\r' || *p == L'\n'))
    p++;
  return p;
}

static LPCWSTR trim_end(LPCWSTR start, LPCWSTR end)
{
  while (end > start &&
         (end[-1] == L' ' || end[-1] == L'\t' ||
          end[-1] == L'\r' || end[-1] == L'\n'))
    end--;
  return end;
}

static BOOL find_top_keyword(LPCWSTR s, LPCWSTR end, LPCWSTR kw,
                             LPCWSTR *found)
{
  SIZE_T klen = wcslen(kw);
  int paren = 0, brack = 0;
  WCHAR quote = 0;
  for (LPCWSTR p = s; p + klen <= end; p++) {
    WCHAR c = *p;
    if (quote) {
      if (c == quote)
        quote = 0;
      continue;
    }
    if (c == L'\'' || c == L'"') {
      quote = c;
      continue;
    }
    if (c == L'(') {
      paren++;
      continue;
    }
    if (c == L')') {
      if (paren > 0)
        paren--;
      continue;
    }
    if (c == L'[') {
      brack++;
      continue;
    }
    if (c == L']') {
      if (brack > 0)
        brack--;
      continue;
    }
    if (paren == 0 && brack == 0 && !_wcsnicmp(p, kw, klen)) {
      BOOL left_ok = (p == s || p[-1] == L' ' || p[-1] == L'\t' ||
                      p[-1] == L')' || p[-1] == L']');
      BOOL right_ok = (p + klen == end || p[klen] == L' ' ||
                       p[klen] == L'\t' || p[klen] == L'(' ||
                       p[klen] == L'[');
      if (left_ok && right_ok) {
        *found = p;
        return TRUE;
      }
    }
  }
  return FALSE;
}

static BOOL eval_xpath_expr(UINT idx, ULONGLONG rec_id, LPCWSTR s, LPCWSTR end);

static BOOL eval_xpath_atom(UINT idx, ULONGLONG rec_id, LPCWSTR s, LPCWSTR end)
{
  s = skip_ws(s, end);
  end = trim_end(s, end);
  if (s >= end || (end - s == 1 && *s == L'*'))
    return TRUE;

  if (*s == L'(' && end[-1] == L')') {
    int depth = 0;
    BOOL wraps = TRUE;
    for (LPCWSTR p = s; p < end - 1; p++) {
      if (*p == L'(')
        depth++;
      else if (*p == L')') {
        depth--;
        if (depth == 0) {
          wraps = FALSE;
          break;
        }
      }
    }
    if (wraps)
      return eval_xpath_expr(idx, rec_id, s + 1, end - 1);
  }

  if (end - s >= 3 && s[0] == L'*' && s[1] == L'[' && end[-1] == L']')
    return eval_xpath_expr(idx, rec_id, s + 2, end - 1);
  if (end - s >= 8 && !_wcsnicmp(s, L"System[", 7) && end[-1] == L']')
    return eval_xpath_expr(idx, rec_id, s + 7, end - 1);
  if (end - s >= 11 && !_wcsnicmp(s, L"EventData[", 10) && end[-1] == L']')
    return eval_xpath_expr(idx, rec_id, s + 10, end - 1);

  const BOOT_EVENT *e = &g_boot_events[idx];

  if (end - s >= 15 && !_wcsnicmp(s, L"Provider[", 9)) {
    LPCWSTR q = wcsstr(s, L"@Name");
    if (q && q < end) {
      q = wcschr(q, L'=');
      if (q && q < end) {
        q = skip_ws(q + 1, end);
        if (q < end && (*q == L'\'' || *q == L'"')) {
          WCHAR delim = *q++;
          LPCWSTR qend = q;
          while (qend < end && *qend != delim)
            qend++;
          SIZE_T len = (SIZE_T)(qend - q);
          return wcslen(e->provider) == len &&
                 !_wcsnicmp(e->provider, q, len);
        }
      }
    }
    return TRUE;
  }

  if (end - s >= 20 && !_wcsnicmp(s, L"TimeCreated[", 12)) {
    LPCWSTR td = wcsstr(s, L"timediff");
    if (td && td < end) {
      LPCWSTR op = td;
      while (op < end && *op != L')')
        op++;
      if (op < end) {
        op = skip_ws(op + 1, end);
        int cmp_op = 0;
        if (op + 1 < end && op[0] == L'<' && op[1] == L'=') {
          cmp_op = 1;
          op += 2;
        }
        else if (op + 1 < end && op[0] == L'>' && op[1] == L'=') {
          cmp_op = 2;
          op += 2;
        }
        else if (op < end && *op == L'<') {
          cmp_op = 3;
          op++;
        }
        else if (op < end && *op == L'>') {
          cmp_op = 4;
          op++;
        }
        else if (op < end && *op == L'=') {
          cmp_op = 5;
          op++;
        }
        op = skip_ws(op, end);
        ULONGLONG ms_lim = 0;
        while (op < end && *op >= L'0' && *op <= L'9') {
          ms_lim = ms_lim * 10ull + (ULONGLONG)(*op - L'0');
          op++;
        }
        FILETIME ft = {};
        GetSystemTimeAsFileTime(&ft);
        ULONGLONG now = ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
        ULONGLONG evt = event_time_ft(idx);
        ULONGLONG diff_ms = now > evt ? (now - evt) / 10000ull : 0;
        if (cmp_op == 1)
          return diff_ms <= ms_lim;
        if (cmp_op == 2)
          return diff_ms >= ms_lim;
        if (cmp_op == 3)
          return diff_ms < ms_lim;
        if (cmp_op == 4)
          return diff_ms > ms_lim;
        if (cmp_op == 5)
          return diff_ms == ms_lim;
      }
    }
    return TRUE;
  }

  LPCWSTR op = s;
  while (op < end && *op != L'=' && *op != L'!' && *op != L'<' && *op != L'>')
    op++;
  if (op >= end)
    return TRUE;

  LPCWSTR field_end = trim_end(s, op);
  int cmp = 0;
  if (op + 1 < end && op[0] == L'!' && op[1] == L'=') {
    cmp = 1;
    op += 2;
  }
  else if (op + 1 < end && op[0] == L'<' && op[1] == L'=') {
    cmp = 2;
    op += 2;
  }
  else if (op + 1 < end && op[0] == L'>' && op[1] == L'=') {
    cmp = 3;
    op += 2;
  }
  else if (*op == L'=') {
    cmp = 0;
    op++;
  }
  else if (*op == L'<') {
    cmp = 4;
    op++;
  }
  else if (*op == L'>') {
    cmp = 5;
    op++;
  }
  else {
    return TRUE;
  }

  op = skip_ws(op, end);
  ULONGLONG rhs = 0;
  BOOL has_num = FALSE;
  while (op < end && *op >= L'0' && *op <= L'9') {
    rhs = rhs * 10ull + (ULONGLONG)(*op - L'0');
    op++;
    has_num = TRUE;
  }
  if (!has_num)
    return TRUE;

  SIZE_T flen = (SIZE_T)(field_end - s);
  ULONGLONG lhs = 0;
  if (flen == 7 && !_wcsnicmp(s, L"EventID", 7))
    lhs = e->event_id;
  else if (flen == 5 && !_wcsnicmp(s, L"Level", 5))
    lhs = e->level;
  else if (flen == 4 && !_wcsnicmp(s, L"Task", 4))
    lhs = e->task;
  else if (flen == 6 && !_wcsnicmp(s, L"Opcode", 6))
    lhs = 0;
  else if (flen == 13 && !_wcsnicmp(s, L"EventRecordID", 13))
    lhs = rec_id;
  else
    return TRUE;

  if (cmp == 0)
    return lhs == rhs;
  if (cmp == 1)
    return lhs != rhs;
  if (cmp == 2)
    return lhs <= rhs;
  if (cmp == 3)
    return lhs >= rhs;
  if (cmp == 4)
    return lhs < rhs;
  return lhs > rhs;
}

static BOOL eval_xpath_and(UINT idx, ULONGLONG rec_id, LPCWSTR s, LPCWSTR end)
{
  LPCWSTR kw = nullptr;
  if (find_top_keyword(s, end, L"and", &kw)) {
    return eval_xpath_atom(idx, rec_id, s, kw) &&
           eval_xpath_and(idx, rec_id, kw + 3, end);
  }
  return eval_xpath_atom(idx, rec_id, s, end);
}

static BOOL eval_xpath_expr(UINT idx, ULONGLONG rec_id, LPCWSTR s, LPCWSTR end)
{
  LPCWSTR kw = nullptr;
  if (find_top_keyword(s, end, L"or", &kw)) {
    return eval_xpath_and(idx, rec_id, s, kw) ||
           eval_xpath_expr(idx, rec_id, kw + 2, end);
  }
  return eval_xpath_and(idx, rec_id, s, end);
}

static BOOL match_xpath(UINT idx, LPCWSTR query)
{
  if (!query || !*query)
    return TRUE;
  ULONGLONG rec_id = record_id_for(idx);
  return eval_xpath_expr(idx, rec_id, query, query + wcslen(query));
}

static BOOL render_event_xml(
  const EVENT_STATE *ev, DWORD size, PVOID buffer, PDWORD used, PDWORD count)
{
  const BOOT_EVENT *e = &g_boot_events[ev->global_index];
  ULONGLONG t = event_time_ft(ev->global_index);
  FILETIME ft = {(DWORD)(t & 0xFFFFFFFFu), (DWORD)(t >> 32)};
  SYSTEMTIME st = {};
  FileTimeToSystemTime(&ft, &st);
  WCHAR comp[64] = {};
  computer_name(comp);
  WCHAR evdata[512] = {};
  format_event_data(e, evdata, RTL_NUMBER_OF(evdata));
  DWORD pid = 4, tid = 8;
  event_pid_tid(e, &pid, &tid);
  WCHAR xml[2048] = {};
  int n = _snwprintf(
    xml, RTL_NUMBER_OF(xml) - 1,
    L"<Event xmlns='http://schemas.microsoft.com/win/2004/08/events/event'>"
    L"<System>"
    L"<Provider Name='%ls' Guid='%ls'/>"
    L"<EventID>%lu</EventID>"
    L"<Version>0</Version>"
    L"<Level>%u</Level>"
    L"<Task>%u</Task>"
    L"<Opcode>0</Opcode>"
    L"<Keywords>0x8000000000000000</Keywords>"
    L"<TimeCreated SystemTime='%04u-%02u-%02uT%02u:%02u:%02u.%03u0000Z'/>"
    L"<EventRecordID>%llu</EventRecordID>"
    L"<Correlation/>"
    L"<Execution ProcessID='%lu' ThreadID='%lu'/>"
    L"<Channel>%ls</Channel>"
    L"<Computer>%ls</Computer>"
    L"<Security/>"
    L"</System>"
    L"<EventData>%ls</EventData>"
    L"</Event>",
    e->provider, e->provider_guid, (unsigned long)e->event_id,
    (unsigned)e->level, (unsigned)e->task, st.wYear, st.wMonth, st.wDay,
    st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
    (unsigned long long)ev->record_id, (unsigned long)pid,
    (unsigned long)tid, e->channel, comp, evdata);
  if (n < 0)
    return EvtFail(ERROR_INSUFFICIENT_BUFFER);
  DWORD need = (DWORD)((n + 1) * sizeof(WCHAR));
  if (used)
    *used = need;
  if (count)
    *count = 1;
  if (size < need || !buffer)
    return EvtFail(ERROR_INSUFFICIENT_BUFFER);
  memcpy(buffer, xml, need);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

static BOOL render_event_values(
  const EVENT_STATE *ev, DWORD size, PVOID buffer, PDWORD used, PDWORD count)
{
  const BOOT_EVENT *e = &g_boot_events[ev->global_index];
  WCHAR comp[64] = {};
  computer_name(comp);
  DWORD pid = 4, tid = 8;
  event_pid_tid(e, &pid, &tid);
  GUID prov_guid = {};
  BOOL has_guid = EvtParseGuid(e->provider_guid, &prov_guid);

  SIZE_T prov_bytes = (wcslen(e->provider) + 1) * sizeof(WCHAR);
  SIZE_T chan_bytes = (wcslen(e->channel) + 1) * sizeof(WCHAR);
  SIZE_T comp_bytes = (wcslen(comp) + 1) * sizeof(WCHAR);
  SIZE_T guid_bytes = has_guid ? sizeof(GUID) : 0;
  DWORD need = (DWORD)(18 * sizeof(EVT_VARIANT) + guid_bytes +
                       prov_bytes + chan_bytes + comp_bytes);
  if (used)
    *used = need;
  if (count)
    *count = 18;
  if (size < need || !buffer)
    return EvtFail(ERROR_INSUFFICIENT_BUFFER);

  EVT_VARIANT *v = (EVT_VARIANT *)buffer;
  memset(v, 0, 18 * sizeof(EVT_VARIANT));
  BYTE *tail = (BYTE *)(v + 18);
  if (has_guid) {
    memcpy(tail, &prov_guid, sizeof(GUID));
    v[1].Type = 15;
    v[1].Pointer = tail;
    tail += sizeof(GUID);
  }
  memcpy(tail, e->provider, prov_bytes);
  v[0].Type = 1;
  v[0].Pointer = tail;
  tail += prov_bytes;
  v[2].Type = 6;
  v[2].UInt32Val = e->event_id;
  v[4].Type = 4;
  v[4].UInt32Val = e->level;
  v[5].Type = 6;
  v[5].UInt32Val = e->task;
  v[6].Type = 4;
  v[6].UInt32Val = 0;
  v[7].Type = 21;
  v[7].UInt64Val = 0x8000000000000000ull;
  v[8].Type = 17;
  v[8].UInt64Val = event_time_ft(ev->global_index);
  v[9].Type = 10;
  v[9].UInt64Val = ev->record_id;
  v[12].Type = 8;
  v[12].UInt32Val = pid;
  v[13].Type = 8;
  v[13].UInt32Val = tid;
  memcpy(tail, e->channel, chan_bytes);
  v[14].Type = 1;
  v[14].Pointer = tail;
  tail += chan_bytes;
  memcpy(tail, comp, comp_bytes);
  v[15].Type = 1;
  v[15].Pointer = tail;
  v[17].Type = 4;
  v[17].UInt32Val = 0;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

static BOOL extract_data_item(LPCWSTR xml, LPCWSTR want_name, DWORD want_idx,
                              WCHAR *out, DWORD cap)
{
  LPCWSTR p = xml;
  DWORD idx = 0;
  while (p && *p) {
    LPCWSTR tag = wcsstr(p, L"<Data");
    if (!tag)
      return FALSE;
    LPCWSTR gt = wcschr(tag, L'>');
    if (!gt)
      return FALSE;
    LPCWSTR close = wcsstr(gt + 1, L"</Data>");
    if (!close)
      return FALSE;

    BOOL match = FALSE;
    if (want_name) {
      LPCWSTR np = wcsstr(tag, L"Name=");
      if (np && np < gt) {
        np += 5;
        if (*np == L'\'' || *np == L'"') {
          WCHAR q = *np++;
          LPCWSTR ne = wcschr(np, q);
          if (ne && ne < gt) {
            SIZE_T nlen = (SIZE_T)(ne - np);
            if (wcslen(want_name) == nlen && !_wcsnicmp(want_name, np, nlen))
              match = TRUE;
          }
        }
      }
    }
    else if (idx == want_idx) {
      match = TRUE;
    }

    if (match) {
      SIZE_T vlen = (SIZE_T)(close - (gt + 1));
      if (vlen >= cap)
        vlen = cap - 1;
      memcpy(out, gt + 1, vlen * sizeof(WCHAR));
      out[vlen] = 0;
      return TRUE;
    }
    idx++;
    p = close + 7;
  }
  return FALSE;
}

static BOOL render_event_user_values(
  const EVENT_STATE *ev, DWORD size, PVOID buffer, PDWORD used, PDWORD count)
{
  const BOOT_EVENT *e = &g_boot_events[ev->global_index];
  WCHAR evdata[512] = {};
  format_event_data(e, evdata, RTL_NUMBER_OF(evdata));

  WCHAR vals[16][128];
  DWORD n = 0;
  while (n < 16 && extract_data_item(evdata, nullptr, n, vals[n], 128))
    n++;

  SIZE_T extra = 0;
  for (DWORD i = 0; i < n; i++)
    extra += (wcslen(vals[i]) + 1) * sizeof(WCHAR);

  DWORD need = (DWORD)(n * sizeof(EVT_VARIANT) + extra);
  if (used)
    *used = need;
  if (count)
    *count = n;
  if (size < need || (!buffer && need > 0))
    return EvtFail(ERROR_INSUFFICIENT_BUFFER);

  if (n > 0) {
    EVT_VARIANT *v = (EVT_VARIANT *)buffer;
    memset(v, 0, n * sizeof(EVT_VARIANT));
    BYTE *tail = (BYTE *)(v + n);
    for (DWORD i = 0; i < n; i++) {
      SIZE_T bytes = (wcslen(vals[i]) + 1) * sizeof(WCHAR);
      memcpy(tail, vals[i], bytes);
      v[i].Type = 1;
      v[i].Pointer = tail;
      tail += bytes;
    }
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

static BOOL render_event_custom_values(
  const CONTEXT_STATE *cs, const EVENT_STATE *ev, DWORD size, PVOID buffer,
  PDWORD used, PDWORD count)
{
  const BOOT_EVENT *e = &g_boot_events[ev->global_index];
  WCHAR comp[64] = {};
  computer_name(comp);
  WCHAR evdata[512] = {};
  format_event_data(e, evdata, RTL_NUMBER_OF(evdata));
  DWORD pid = 4, tid = 8;
  event_pid_tid(e, &pid, &tid);
  GUID prov_guid = {};
  BOOL has_guid = EvtParseGuid(e->provider_guid, &prov_guid);

  DWORD n = cs->path_count;
  const BYTE *base = (const BYTE *)cs;
  SIZE_T extra = 0;
  for (DWORD i = 0; i < n; i++) {
    LPCWSTR path = (LPCWSTR)(base + cs->path_offsets[i]);
    if (wcsstr(path, L"Provider/@Name"))
      extra += (wcslen(e->provider) + 1) * sizeof(WCHAR);
    else if (wcsstr(path, L"Provider/@Guid"))
      extra += has_guid ? sizeof(GUID) : 0;
    else if (wcsstr(path, L"Channel"))
      extra += (wcslen(e->channel) + 1) * sizeof(WCHAR);
    else if (wcsstr(path, L"Computer"))
      extra += (wcslen(comp) + 1) * sizeof(WCHAR);
    else if (wcsstr(path, L"EventData/Data")) {
      WCHAR tmp[128] = {};
      LPCWSTR nm = wcsstr(path, L"@Name=");
      BOOL ok = FALSE;
      if (nm) {
        nm += 6;
        if (*nm == L'\'' || *nm == L'"') {
          WCHAR q = *nm++;
          LPCWSTR ne = wcschr(nm, q);
          if (ne) {
            WCHAR key[64] = {};
            SIZE_T kl = (SIZE_T)(ne - nm);
            if (kl >= 64)
              kl = 63;
            memcpy(key, nm, kl * sizeof(WCHAR));
            ok = extract_data_item(evdata, key, 0, tmp, 128);
          }
        }
      }
      else {
        DWORD idx = 0;
        LPCWSTR lb = wcschr(path, L'[');
        if (lb && lb[1] >= L'1' && lb[1] <= L'9')
          idx = (DWORD)(lb[1] - L'1');
        ok = extract_data_item(evdata, nullptr, idx, tmp, 128);
      }
      if (ok)
        extra += (wcslen(tmp) + 1) * sizeof(WCHAR);
    }
  }

  DWORD need = (DWORD)(n * sizeof(EVT_VARIANT) + extra);
  if (used)
    *used = need;
  if (count)
    *count = n;
  if (size < need || (!buffer && need > 0))
    return EvtFail(ERROR_INSUFFICIENT_BUFFER);

  EVT_VARIANT *v = (EVT_VARIANT *)buffer;
  if (n > 0)
    memset(v, 0, n * sizeof(EVT_VARIANT));
  BYTE *tail = (BYTE *)(v + n);

  for (DWORD i = 0; i < n; i++) {
    LPCWSTR path = (LPCWSTR)(base + cs->path_offsets[i]);
    if (wcsstr(path, L"Provider/@Name")) {
      SIZE_T bytes = (wcslen(e->provider) + 1) * sizeof(WCHAR);
      memcpy(tail, e->provider, bytes);
      v[i].Type = 1;
      v[i].Pointer = tail;
      tail += bytes;
    }
    else if (wcsstr(path, L"Provider/@Guid")) {
      if (has_guid) {
        memcpy(tail, &prov_guid, sizeof(GUID));
        v[i].Type = 15;
        v[i].Pointer = tail;
        tail += sizeof(GUID);
      }
    }
    else if (wcsstr(path, L"EventID")) {
      v[i].Type = 6;
      v[i].UInt32Val = e->event_id;
    }
    else if (wcsstr(path, L"Level")) {
      v[i].Type = 4;
      v[i].UInt32Val = e->level;
    }
    else if (wcsstr(path, L"Task")) {
      v[i].Type = 6;
      v[i].UInt32Val = e->task;
    }
    else if (wcsstr(path, L"Opcode")) {
      v[i].Type = 4;
      v[i].UInt32Val = 0;
    }
    else if (wcsstr(path, L"Keywords")) {
      v[i].Type = 21;
      v[i].UInt64Val = 0x8000000000000000ull;
    }
    else if (wcsstr(path, L"TimeCreated")) {
      v[i].Type = 17;
      v[i].UInt64Val = event_time_ft(ev->global_index);
    }
    else if (wcsstr(path, L"EventRecordID")) {
      v[i].Type = 10;
      v[i].UInt64Val = ev->record_id;
    }
    else if (wcsstr(path, L"ProcessID")) {
      v[i].Type = 8;
      v[i].UInt32Val = pid;
    }
    else if (wcsstr(path, L"ThreadID")) {
      v[i].Type = 8;
      v[i].UInt32Val = tid;
    }
    else if (wcsstr(path, L"Channel")) {
      SIZE_T bytes = (wcslen(e->channel) + 1) * sizeof(WCHAR);
      memcpy(tail, e->channel, bytes);
      v[i].Type = 1;
      v[i].Pointer = tail;
      tail += bytes;
    }
    else if (wcsstr(path, L"Computer")) {
      SIZE_T bytes = (wcslen(comp) + 1) * sizeof(WCHAR);
      memcpy(tail, comp, bytes);
      v[i].Type = 1;
      v[i].Pointer = tail;
      tail += bytes;
    }
    else if (wcsstr(path, L"EventData/Data")) {
      WCHAR tmp[128] = {};
      LPCWSTR nm = wcsstr(path, L"@Name=");
      BOOL ok = FALSE;
      if (nm) {
        nm += 6;
        if (*nm == L'\'' || *nm == L'"') {
          WCHAR q = *nm++;
          LPCWSTR ne = wcschr(nm, q);
          if (ne) {
            WCHAR key[64] = {};
            SIZE_T kl = (SIZE_T)(ne - nm);
            if (kl >= 64)
              kl = 63;
            memcpy(key, nm, kl * sizeof(WCHAR));
            ok = extract_data_item(evdata, key, 0, tmp, 128);
          }
        }
      }
      else {
        DWORD idx = 0;
        LPCWSTR lb = wcschr(path, L'[');
        if (lb && lb[1] >= L'1' && lb[1] <= L'9')
          idx = (DWORD)(lb[1] - L'1');
        ok = extract_data_item(evdata, nullptr, idx, tmp, 128);
      }
      if (ok) {
        SIZE_T bytes = (wcslen(tmp) + 1) * sizeof(WCHAR);
        memcpy(tail, tmp, bytes);
        v[i].Type = 1;
        v[i].Pointer = tail;
        tail += bytes;
      }
    }
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

BOOL EvtGetBootEventInfo(EVT_HANDLE event, LPCWSTR *channel, LPCWSTR *provider,
                         LPCWSTR *provider_guid, DWORD *event_id, BYTE *level,
                         WORD *task, ULONGLONG *record_id, WCHAR *data_buf,
                         DWORD data_cap)
{
  OBJECT *eo = EvtLookupObject(event, OBJ_EVENT);
  if (!eo || !eo->data)
    return FALSE;
  const EVENT_STATE *es = (const EVENT_STATE *)eo->data;
  if (es->global_index >= RTL_NUMBER_OF(g_boot_events))
    return FALSE;
  const BOOT_EVENT *e = &g_boot_events[es->global_index];
  if (channel)
    *channel = e->channel;
  if (provider)
    *provider = e->provider;
  if (provider_guid)
    *provider_guid = e->provider_guid;
  if (event_id)
    *event_id = e->event_id;
  if (level)
    *level = e->level;
  if (task)
    *task = e->task;
  if (record_id)
    *record_id = es->record_id;
  if (data_buf && data_cap)
    format_event_data(e, data_buf, data_cap);
  return TRUE;
}

BOOL EvtRenderEventXmlHandle(EVT_HANDLE event, DWORD size, PVOID buffer,
                             PDWORD used, PDWORD count)
{
  OBJECT *eo = EvtLookupObject(event, OBJ_EVENT);
  if (!eo || !eo->data)
    return EvtFail(ERROR_INVALID_HANDLE);
  return render_event_xml((const EVENT_STATE *)eo->data, size, buffer, used,
                          count);
}

UINT EvtBootEventCount(void)
{
  return (UINT)RTL_NUMBER_OF(g_boot_events);
}

BOOL EvtGetBootEventByIndex(UINT idx, LPCWSTR *channel, LPCWSTR *provider,
                            DWORD *event_id, BYTE *level, WORD *task)
{
  if (idx >= RTL_NUMBER_OF(g_boot_events))
    return FALSE;
  const BOOT_EVENT *e = &g_boot_events[idx];
  if (channel)
    *channel = e->channel;
  if (provider)
    *provider = e->provider;
  if (event_id)
    *event_id = e->event_id;
  if (level)
    *level = e->level;
  if (task)
    *task = e->task;
  return TRUE;
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved) { return TRUE; }

static SRWLOCK g_lock = SRWLOCK_INIT;
static OBJECT g_objects[MAX_OBJECTS];

/* handles are small numbers like on windows: the slot plus one. */
EVT_HANDLE EvtCreateObject(KIND kind, BOOL remote)
{
    EVT_HANDLE handle = nullptr;
    AcquireSRWLockExclusive(&g_lock);
    for (UINT i = 0; i < MAX_OBJECTS; i++)
        if (g_objects[i].kind == OBJ_FREE) {
            g_objects[i].kind = kind;
            g_objects[i].remote = remote;
            handle = (EVT_HANDLE)(ULONG_PTR)(i + 1);
            break;
        }
    ReleaseSRWLockExclusive(&g_lock);
    if (!handle)
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return handle;
}

OBJECT *EvtLookupObject(EVT_HANDLE handle, KIND kind)
{
    ULONG_PTR slot = (ULONG_PTR)handle;
    if (!slot || slot > MAX_OBJECTS)
        return nullptr;
    OBJECT *object = &g_objects[slot - 1];
    if (object->kind == OBJ_FREE || (kind != OBJ_FREE && object->kind != kind))
        return nullptr;
    return object;
}

BOOL EvtFail(DWORD error)
{
    SetLastError(error);
    return FALSE;
}

EVT_HANDLE EvtFailHandle(DWORD error)
{
    SetLastError(error);
    return nullptr;
}

const LPCWSTR g_evt_channels[] = {
  L"Application",
  L"System",
  L"Setup",
  L"Security",
  L"ForwardedEvents",
  L"HardwareEvents",
  L"Windows PowerShell",
  L"Microsoft-Windows-CodeIntegrity/Operational",
  L"Microsoft-Windows-Kernel-Boot/Operational",
  L"Microsoft-Windows-DeviceGuard/Operational",
  L"Microsoft-Windows-Kernel-PnP/Configuration",
  L"Microsoft-Windows-Ntfs/Operational",
  L"Microsoft-Windows-TPM-WMI/Operational",
  L"Microsoft-Windows-Kernel-EventTracing/Admin",
  L"Microsoft-Windows-Kernel-General/Operational",
  L"Microsoft-Windows-Kernel-Power/Thermal-Operational",
  L"Microsoft-Windows-Kernel-WHEA/Operational",
  L"Microsoft-Windows-Kernel-WHEA/Errors",
  L"Microsoft-Windows-Security-Mitigations/KernelMode",
  L"Microsoft-Windows-Security-Mitigations/UserMode",
  L"Microsoft-Windows-PowerShell/Operational",
  L"Microsoft-Windows-TaskScheduler/Operational",
  L"Microsoft-Windows-GroupPolicy/Operational",
  L"Microsoft-Windows-WindowsUpdateClient/Operational",
  L"Microsoft-Windows-Windows Defender/Operational",
  L"Microsoft-Windows-Windows Firewall With Advanced Security/Firewall",
  L"Microsoft-Windows-NetworkProfile/Operational",
  L"Microsoft-Windows-DHCP-Client/Admin",
  L"Microsoft-Windows-DNS-Client/Operational",
  L"Microsoft-Windows-DriverFrameworks-UserMode/Operational",
  L"Microsoft-Windows-Storage-Storport/Operational",
  L"Microsoft-Windows-VolumeSnapshot-Driver/Operational",
  L"Microsoft-Windows-Winlogon/Operational",
  L"Microsoft-Windows-Diagnostics-Performance/Operational",
  L"Microsoft-Windows-AppLocker/EXE and DLL",
  L"Microsoft-Windows-BitLocker/BitLocker Management",
  L"Microsoft-Windows-CAPI2/Operational",
  L"Microsoft-Windows-WMI-Activity/Operational",
};

const UINT g_evt_channel_count = RTL_NUMBER_OF(g_evt_channels);

const LPCWSTR g_evt_publishers[] = {
  L"Microsoft-Windows-Kernel-General",
  L"Microsoft-Windows-Kernel-Boot",
  L"Microsoft-Windows-Kernel-PnP",
  L"Microsoft-Windows-Kernel-Power",
  L"Microsoft-Windows-Kernel-Process",
  L"Microsoft-Windows-Kernel-File",
  L"Microsoft-Windows-Kernel-Registry",
  L"Microsoft-Windows-Kernel-EventTracing",
  L"Microsoft-Windows-Kernel-WHEA",
  L"Microsoft-Windows-CodeIntegrity",
  L"Microsoft-Windows-DeviceGuard",
  L"Microsoft-Windows-Ntfs",
  L"Microsoft-Windows-TPM-WMI",
  L"Microsoft-Windows-Security-Auditing",
  L"Microsoft-Windows-Security-Mitigations",
  L"Microsoft-Windows-Eventlog",
  L"Microsoft-Windows-Wininit",
  L"Microsoft-Windows-Winlogon",
  L"Microsoft-Windows-PowerShell",
  L"Microsoft-Windows-TaskScheduler",
  L"Microsoft-Windows-GroupPolicy",
  L"Microsoft-Windows-WindowsUpdateClient",
  L"Microsoft-Windows-Windows Defender",
  L"Microsoft-Windows-Windows Firewall With Advanced Security",
  L"Microsoft-Windows-NetworkProfile",
  L"Microsoft-Windows-DHCP-Client",
  L"Microsoft-Windows-DNS-Client",
  L"Microsoft-Windows-DriverFrameworks-UserMode",
  L"Microsoft-Windows-Storage-Storport",
  L"Microsoft-Windows-VolumeSnapshot-Driver",
  L"Microsoft-Windows-Diagnostics-Performance",
  L"Microsoft-Windows-AppLocker",
  L"Microsoft-Windows-BitLocker-API",
  L"Microsoft-Windows-CAPI2",
  L"Microsoft-Windows-WMI-Activity",
  L"Service Control Manager",
  L"EventLog",
  L"Microsoft-Windows-User Profiles Service",
  L"Microsoft-Windows-Security-SPP",
};

const UINT g_evt_publisher_count = RTL_NUMBER_OF(g_evt_publishers);

int EvtFindPublisher(LPCWSTR name)
{
  if (!name || !*name)
    return -1;
  for (UINT i = 0; i < g_evt_publisher_count; i++) {
    if (!_wcsicmp(name, g_evt_publishers[i]))
      return (int)i;
  }
  return -1;
}

LPCWSTR EvtPublisherGuid(int index)
{
  if (index < 0 || (UINT)index >= g_evt_publisher_count)
    return L"{00000000-0000-0000-0000-000000000000}";
  LPCWSTR name = g_evt_publishers[index];
  for (UINT i = 0; i < RTL_NUMBER_OF(g_boot_events); i++) {
    if (!_wcsicmp(g_boot_events[i].provider, name))
      return g_boot_events[i].provider_guid;
  }
  return L"{fc65ddd8-d6ef-4962-83d5-6e5cfe9ce148}";
}

static LONG g_logs_dir_ready;

void EvtEnsureLogsDir(void)
{
  if (InterlockedCompareExchange(&g_logs_dir_ready, 1, 0) != 0) {
    return;
  }
  WCHAR dir[MAX_PATH] = {};
  UINT n = GetSystemDirectoryW(dir, MAX_PATH - 16);
  if (!n || n >= MAX_PATH - 16) {
    return;
  }
  wcscat(dir, L"\\winevt");
  CreateDirectoryW(dir, nullptr);
  wcscat(dir, L"\\Logs");
  CreateDirectoryW(dir, nullptr);
}

int EvtFindChannel(LPCWSTR path)
{
  for (UINT i = 0; i < g_evt_channel_count; i++) {
    if (!_wcsicmp(path, g_evt_channels[i])) {
      return (int)i;
    }
  }
  return -1;
}

static BOOL known_channel(LPCWSTR path)
{
    return EvtFindChannel(path) >= 0;
}

/* the path of a query is kept for the questions about it. */
static DWORD keep_path(OBJECT *object, LPCWSTR path, BOOL file)
{
  if (!object)
    return ERROR_INVALID_HANDLE;
  if (path) {
    SIZE_T size = (wcslen(path) + 1) * sizeof(WCHAR);
    object->path = HeapAlloc(GetProcessHeap(), 0, size);
    if (!object->path)
      return ERROR_OUTOFMEMORY;
    memcpy(object->path, path, size);
  }
  object->file = file;
  return ERROR_SUCCESS;
}

/* null is the local session; a remote one has nothing to talk to. */
DWORD EvtCheckSession(EVT_HANDLE session)
{
    if (!session)
        return ERROR_SUCCESS;
    OBJECT *object = EvtLookupObject(session, OBJ_SESSION);
    if (!object)
        return ERROR_INVALID_HANDLE;
    return object->remote ? RPC_S_SERVER_UNAVAILABLE : ERROR_SUCCESS;
}

DWORD EvtCheckSource(LPCWSTR path, BOOL file)
{
    if (file) {
        if (!path)
            return ERROR_INVALID_PARAMETER;
        return GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
    }
    if (path && !known_channel(path))
        return ERROR_EVT_CHANNEL_NOT_FOUND;
    return ERROR_SUCCESS;
}

EVT_HANDLE WINAPI EvtOpenSession(int login_class, PVOID login, DWORD timeout, DWORD flags)
{
    if (!login || flags || login_class != 1)
        return EvtFailHandle(ERROR_INVALID_PARAMETER);
    return EvtCreateObject(OBJ_SESSION, TRUE);
}

static void append_matching_events(QUERY_STATE *qs, LPCWSTR chan, LPCWSTR xpath)
{
  for (UINT i = 0; i < RTL_NUMBER_OF(g_boot_events); i++) {
    if (chan && *chan && _wcsicmp(g_boot_events[i].channel, chan) != 0)
      continue;
    if (!match_xpath(i, xpath))
      continue;
    BOOL dup = FALSE;
    for (DWORD j = 0; j < qs->count; j++) {
      if (qs->indices[j] == i) {
        dup = TRUE;
        break;
      }
    }
    if (!dup)
      qs->indices[qs->count++] = i;
  }
}

static DWORD parse_query_list(QUERY_STATE *qs, LPCWSTR xml, BOOL tolerate,
                              WCHAR *first_chan, DWORD first_cap)
{
  if (!xml)
    return ERROR_EVT_INVALID_QUERY;
  LPCWSTR p = xml;
  BOOL found_select = FALSE;
  while (p && *p) {
    LPCWSTR sel = wcsstr(p, L"<Select");
    if (!sel)
      break;
    LPCWSTR gt = wcschr(sel, L'>');
    if (!gt)
      return ERROR_EVT_INVALID_QUERY;
    LPCWSTR close = wcsstr(gt + 1, L"</Select>");
    if (!close)
      return ERROR_EVT_INVALID_QUERY;

    WCHAR chan[128] = {};
    LPCWSTR pa = wcsstr(sel, L"Path=");
    if (pa && pa < gt) {
      pa += 5;
      if (*pa == L'\'' || *pa == L'"') {
        WCHAR q = *pa++;
        LPCWSTR pe = wcschr(pa, q);
        if (pe && pe < gt) {
          SIZE_T cl = (SIZE_T)(pe - pa);
          if (cl >= RTL_NUMBER_OF(chan))
            cl = RTL_NUMBER_OF(chan) - 1;
          memcpy(chan, pa, cl * sizeof(WCHAR));
        }
      }
    }

    if (chan[0] && EvtFindChannel(chan) < 0) {
      if (!tolerate)
        return ERROR_EVT_CHANNEL_NOT_FOUND;
    }
    else {
      if (chan[0] && first_chan && !first_chan[0])
        copy_wstr(first_chan, first_cap, chan);
      WCHAR expr[512] = {};
      SIZE_T el = (SIZE_T)(close - (gt + 1));
      if (el >= RTL_NUMBER_OF(expr))
        el = RTL_NUMBER_OF(expr) - 1;
      memcpy(expr, gt + 1, el * sizeof(WCHAR));
      append_matching_events(qs, chan[0] ? chan : nullptr, expr);
    }

    found_select = TRUE;
    p = close + 9;
  }
  return found_select ? ERROR_SUCCESS : ERROR_EVT_INVALID_QUERY;
}

EVT_HANDLE WINAPI EvtQuery(
  EVT_HANDLE session, LPCWSTR path, LPCWSTR query, DWORD flags)
{
  if (!flags || (flags & ~0x1303u))
    return EvtFailHandle(ERROR_INVALID_PARAMETER);
  if ((flags & 3) == 3 || (flags & 0x300) == 0x300)
    return EvtFailHandle(ERROR_INVALID_PARAMETER);
  EvtEnsureLogsDir();
  DWORD error = EvtCheckSession(session);
  BOOL is_file = (flags & EvtQueryFilePath) != 0;
  if (!error)
    error = EvtCheckSource(path, is_file);
  if (error)
    return EvtFailHandle(error);

  BOOL is_qlist = !is_file && query && wcsstr(query, L"<QueryList") != nullptr;
  if (!path && !is_file && !is_qlist)
    return EvtFailHandle(ERROR_EVT_INVALID_QUERY);

  QUERY_STATE *qs = nullptr;
  WCHAR qlist_chan[128] = {};
  if (!is_file) {
    qs = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*qs));
    if (!qs)
      return EvtFailHandle(ERROR_OUTOFMEMORY);
    qs->channel = path ? EvtFindChannel(path) : -1;
    qs->reverse = (flags & EvtQueryReverseDirection) != 0;
    if (is_qlist) {
      DWORD qerr = parse_query_list(
        qs, query, (flags & EvtQueryTolerateQueryErrors) != 0,
        qlist_chan, RTL_NUMBER_OF(qlist_chan));
      if (qerr) {
        HeapFree(GetProcessHeap(), 0, qs);
        return EvtFailHandle(qerr);
      }
      if (qlist_chan[0])
        qs->channel = EvtFindChannel(qlist_chan);
    }
    else if (path) {
      append_matching_events(qs, path, query);
    }
    if (qs->reverse && qs->count > 1) {
      for (DWORD i = 0; i < qs->count / 2; i++) {
        UINT tmp = qs->indices[i];
        qs->indices[i] = qs->indices[qs->count - 1 - i];
        qs->indices[qs->count - 1 - i] = tmp;
      }
    }
  }

  EVT_HANDLE handle = EvtCreateObject(OBJ_RESULTS, FALSE);
  OBJECT *obj = EvtLookupObject(handle, OBJ_RESULTS);
  error = handle ? keep_path(obj, path ? path : (qlist_chan[0] ? qlist_chan : nullptr), is_file)
                 : GetLastError();
  if (error) {
    if (handle)
      EvtClose(handle);
    HeapFree(GetProcessHeap(), 0, qs);
    return EvtFailHandle(error);
  }
  obj->data = qs;
  SetLastError(ERROR_SUCCESS);
  return handle;
}

BOOL WINAPI EvtNext(
  EVT_HANDLE results, DWORD size, PEVT_HANDLE events, DWORD timeout,
  DWORD flags, PDWORD returned)
{
  (void)timeout;
  (void)flags;
  if (!returned || (size && !events)) {
    return EvtFail(ERROR_INVALID_PARAMETER);
  }
  *returned = 0;
  OBJECT *obj = EvtLookupObject(results, OBJ_RESULTS);
  if (!obj) {
    if (!EvtLookupObject(results, OBJ_SUBSCRIPTION)) {
      return EvtFail(ERROR_INVALID_HANDLE);
    }
    return EvtFail(ERROR_NO_MORE_ITEMS);
  }
  QUERY_STATE *qs = (QUERY_STATE *)obj->data;
  if (!qs || qs->pos >= qs->count) {
    return EvtFail(ERROR_NO_MORE_ITEMS);
  }
  DWORD out = 0;
  DWORD error = ERROR_NO_MORE_ITEMS;
  while (out < size && qs->pos < qs->count) {
    EVT_HANDLE eh = EvtCreateObject(OBJ_EVENT, FALSE);
    if (!eh) {
      error = GetLastError();
      break;
    }
    OBJECT *eo = EvtLookupObject(eh, OBJ_EVENT);
    EVENT_STATE *es = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*es));
    if (!eo || !es) {
      error = eo ? ERROR_OUTOFMEMORY : ERROR_INVALID_HANDLE;
      HeapFree(GetProcessHeap(), 0, es);
      EvtClose(eh);
      break;
    }
    UINT gidx = qs->indices[qs->pos];
    es->global_index = gidx;
    es->record_id = record_id_for(gidx);
    eo->data = es;
    events[out++] = eh;
    qs->pos++;
  }
  /* A short batch is valid. The next call retries the first unreturned record. */
  *returned = out;
  if (!out)
    return EvtFail(error);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

BOOL WINAPI EvtSeek(
  EVT_HANDLE results, LONGLONG position, EVT_HANDLE bookmark, DWORD timeout,
  DWORD flags)
{
  (void)timeout;
  OBJECT *obj = EvtLookupObject(results, OBJ_RESULTS);
  if (!obj) {
    return EvtFail(ERROR_INVALID_HANDLE);
  }
  OBJECT *bo = bookmark ? EvtLookupObject(bookmark, OBJ_BOOKMARK) : nullptr;
  if (bookmark && !bo)
    return EvtFail(ERROR_INVALID_HANDLE);
  QUERY_STATE *qs = (QUERY_STATE *)obj->data;
  if (qs) {
    LONGLONG base = 0;
    DWORD origin = flags & 7u;
    if (origin == 1)
      base = 0;
    else if (origin == 2)
      base = (LONGLONG)qs->count;
    else if (origin == 3)
      base = (LONGLONG)qs->pos;
    else if (origin == 4 && bo && bo->data) {
      const BOOKMARK_STATE *bs = (const BOOKMARK_STATE *)bo->data;
      if (bs->has_entry) {
        for (DWORD i = 0; i < qs->count; i++) {
          UINT gidx = qs->indices[i];
          if (record_id_for(gidx) == bs->record_id &&
              (!bs->channel[0] ||
               !_wcsicmp(g_boot_events[gidx].channel, bs->channel))) {
            base = (LONGLONG)i;
            break;
          }
        }
      }
    }
    LONGLONG target = base + position;
    if (target < 0) {
      target = 0;
    }
    if (target > (LONGLONG)qs->count) {
      target = (LONGLONG)qs->count;
    }
    qs->pos = (DWORD)target;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

BOOL WINAPI EvtClose(EVT_HANDLE handle)
{
  OBJECT *object = EvtLookupObject(handle, OBJ_FREE);
  if (!object) {
    return EvtFail(ERROR_INVALID_HANDLE);
  }
  HeapFree(GetProcessHeap(), 0, object->path);
  HeapFree(GetProcessHeap(), 0, object->data);
  AcquireSRWLockExclusive(&g_lock);
  memset(object, 0, sizeof(*object));
  ReleaseSRWLockExclusive(&g_lock);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

BOOL WINAPI EvtCancel(EVT_HANDLE handle)
{
  if (handle && !EvtLookupObject(handle, OBJ_FREE)) {
    return EvtFail(ERROR_INVALID_HANDLE);
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

EVT_HANDLE WINAPI EvtCreateRenderContext(
  DWORD count, LPCWSTR *paths, DWORD flags)
{
  if (flags > EvtRenderContextUser)
    return EvtFailHandle(ERROR_INVALID_PARAMETER);
  if (flags != EvtRenderContextValues ? (paths || count) : (count && !paths))
    return EvtFailHandle(ERROR_INVALID_PARAMETER);

  SIZE_T hdr_size = sizeof(CONTEXT_STATE) +
                    (count > 1 ? (count - 1) * sizeof(DWORD) : 0);
  SIZE_T str_bytes = 0;
  if (flags == EvtRenderContextValues && count) {
    for (DWORD i = 0; i < count; i++) {
      if (!paths[i])
        return EvtFailHandle(ERROR_INVALID_PARAMETER);
      str_bytes += (wcslen(paths[i]) + 1) * sizeof(WCHAR);
    }
  }

  CONTEXT_STATE *cs =
    HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, hdr_size + str_bytes);
  if (!cs)
    return EvtFailHandle(ERROR_OUTOFMEMORY);
  cs->flags = flags;
  if (flags == EvtRenderContextValues && count) {
    cs->path_count = count;
    SIZE_T off = hdr_size;
    BYTE *base = (BYTE *)cs;
    for (DWORD i = 0; i < count; i++) {
      SIZE_T bytes = (wcslen(paths[i]) + 1) * sizeof(WCHAR);
      cs->path_offsets[i] = (DWORD)off;
      memcpy(base + off, paths[i], bytes);
      off += bytes;
    }
  }

  EVT_HANDLE h = EvtCreateObject(OBJ_CONTEXT, FALSE);
  if (!h) {
    HeapFree(GetProcessHeap(), 0, cs);
    return nullptr;
  }
  OBJECT *obj = EvtLookupObject(h, OBJ_CONTEXT);
  if (obj)
    obj->data = cs;
  return h;
}

BOOL WINAPI EvtRender(
  EVT_HANDLE context, EVT_HANDLE fragment, DWORD flags, DWORD size,
  PVOID buffer, PDWORD used, PDWORD count)
{
  if (flags == EvtRenderEventValues) {
    OBJECT *co = context ? EvtLookupObject(context, OBJ_CONTEXT) : nullptr;
    if (!context || !co)
      return EvtFail(context ? ERROR_INVALID_HANDLE : ERROR_INVALID_PARAMETER);
    OBJECT *eo = EvtLookupObject(fragment, OBJ_EVENT);
    if (!eo || !eo->data)
      return EvtFail(ERROR_INVALID_HANDLE);
    const CONTEXT_STATE *cs = (const CONTEXT_STATE *)co->data;
    if (cs && cs->flags == EvtRenderContextUser) {
      return render_event_user_values(
        (const EVENT_STATE *)eo->data, size, buffer, used, count);
    }
    if (cs && cs->flags == EvtRenderContextValues && cs->path_count > 0) {
      return render_event_custom_values(
        cs, (const EVENT_STATE *)eo->data, size, buffer, used, count);
    }
    return render_event_values(
      (const EVENT_STATE *)eo->data, size, buffer, used, count);
  }
  if (flags > EvtRenderBookmark || context)
    return EvtFail(ERROR_INVALID_PARAMETER);
  if (flags == EvtRenderEventXml) {
    OBJECT *eo = EvtLookupObject(fragment, OBJ_EVENT);
    if (!eo || !eo->data)
      return EvtFail(ERROR_INVALID_HANDLE);
    return render_event_xml(
      (const EVENT_STATE *)eo->data, size, buffer, used, count);
  }
  OBJECT *bo = EvtLookupObject(fragment, OBJ_BOOKMARK);
  if (!bo)
    return EvtFail(ERROR_INVALID_HANDLE);
  const BOOKMARK_STATE *bs = (const BOOKMARK_STATE *)bo->data;
  WCHAR xml[512] = {};
  int n;
  if (bs && bs->has_entry && bs->channel[0]) {
    n = _snwprintf(
      xml, RTL_NUMBER_OF(xml) - 1,
      L"<BookmarkList>\r\n"
      L"  <Bookmark Channel='%ls' RecordId='%llu' IsCurrent='true'/>\r\n"
      L"</BookmarkList>",
      bs->channel, (unsigned long long)bs->record_id);
  }
  else {
    n = _snwprintf(xml, RTL_NUMBER_OF(xml) - 1,
                   L"<BookmarkList>\r\n</BookmarkList>");
  }
  if (n < 0)
    return EvtFail(ERROR_INSUFFICIENT_BUFFER);
  DWORD need = (DWORD)((n + 1) * sizeof(WCHAR));
  if (used)
    *used = need;
  if (count)
    *count = (bs && bs->has_entry) ? 1 : 0;
  if (size < need || !buffer)
    return EvtFail(ERROR_INSUFFICIENT_BUFFER);
  memcpy(buffer, xml, need);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

EVT_HANDLE WINAPI EvtCreateBookmark(LPCWSTR xml)
{
  EVT_HANDLE h = EvtCreateObject(OBJ_BOOKMARK, FALSE);
  if (!h)
    return nullptr;
  OBJECT *obj = EvtLookupObject(h, OBJ_BOOKMARK);
  BOOKMARK_STATE *bs =
    HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*bs));
  if (obj && bs) {
    if (xml && *xml) {
      LPCWSTR ch = wcsstr(xml, L"Channel=");
      if (ch) {
        ch += 8;
        if (*ch == L'\'' || *ch == L'"') {
          WCHAR q = *ch++;
          LPCWSTR ce = wcschr(ch, q);
          if (ce) {
            SIZE_T len = (SIZE_T)(ce - ch);
            if (len >= RTL_NUMBER_OF(bs->channel))
              len = RTL_NUMBER_OF(bs->channel) - 1;
            memcpy(bs->channel, ch, len * sizeof(WCHAR));
            bs->has_entry = TRUE;
          }
        }
      }
      LPCWSTR rid = wcsstr(xml, L"RecordId=");
      if (rid) {
        rid += 9;
        if (*rid == L'\'' || *rid == L'"')
          rid++;
        ULONGLONG v = 0;
        while (*rid >= L'0' && *rid <= L'9') {
          v = v * 10ull + (ULONGLONG)(*rid - L'0');
          rid++;
        }
        bs->record_id = v;
      }
    }
    obj->data = bs;
  }
  return h;
}

BOOL WINAPI EvtUpdateBookmark(EVT_HANDLE bookmark, EVT_HANDLE event)
{
  OBJECT *bo = EvtLookupObject(bookmark, OBJ_BOOKMARK);
  OBJECT *eo = EvtLookupObject(event, OBJ_EVENT);
  if (!bo || !eo || !eo->data)
    return EvtFail(ERROR_INVALID_HANDLE);
  if (bo->data) {
    const EVENT_STATE *es = (const EVENT_STATE *)eo->data;
    BOOKMARK_STATE *bs = (BOOKMARK_STATE *)bo->data;
    bs->has_entry = TRUE;
    bs->record_id = es->record_id;
    if (es->global_index < RTL_NUMBER_OF(g_boot_events))
      copy_wstr(bs->channel, RTL_NUMBER_OF(bs->channel),
                g_boot_events[es->global_index].channel);
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

EVT_HANDLE WINAPI EvtSubscribe(
  EVT_HANDLE session, HANDLE signal, LPCWSTR path, LPCWSTR query,
  EVT_HANDLE bookmark, PVOID context, EVT_SUBSCRIBE_CALLBACK callback,
  DWORD flags)
{
  (void)query;
  (void)context;
  DWORD origin = flags & EvtSubscribeOriginMask;
  if (!origin ||
      (flags & ~(EvtSubscribeOriginMask | EvtSubscribeTolerateQueryErrors |
                 EvtSubscribeStrict))) {
    return EvtFailHandle(ERROR_INVALID_PARAMETER);
  }
  EvtEnsureLogsDir();
  if (!signal == !callback) {
    return EvtFailHandle(ERROR_INVALID_PARAMETER);
  }
  if ((origin == EvtSubscribeStartAfterBookmark) != (bookmark != nullptr)) {
    return EvtFailHandle(ERROR_INVALID_PARAMETER);
  }
  if (bookmark && !EvtLookupObject(bookmark, OBJ_BOOKMARK)) {
    return EvtFailHandle(ERROR_INVALID_HANDLE);
  }
  DWORD error = EvtCheckSession(session);
  if (!error) {
    error = EvtCheckSource(path, FALSE);
  }
  if (error) {
    return EvtFailHandle(error);
  }
  EVT_HANDLE handle = EvtCreateObject(OBJ_SUBSCRIPTION, FALSE);
  if (handle) {
    error = keep_path(EvtLookupObject(handle, OBJ_SUBSCRIPTION), path, FALSE);
    if (error) {
      EvtClose(handle);
      return EvtFailHandle(error);
    }
  }
  return handle;
}

EVT_HANDLE WINAPI EvtOpenLog(EVT_HANDLE session, LPCWSTR path, DWORD flags)
{
  if (!path || (flags != EvtQueryChannelPath && flags != EvtQueryFilePath)) {
    return EvtFailHandle(ERROR_INVALID_PARAMETER);
  }
  EvtEnsureLogsDir();
  DWORD error = EvtCheckSession(session);
  if (!error) {
    error = EvtCheckSource(path, flags == EvtQueryFilePath);
  }
  if (error) {
    return EvtFailHandle(error);
  }
  EVT_HANDLE handle = EvtCreateObject(OBJ_LOG, FALSE);
  if (handle) {
    OBJECT *obj = EvtLookupObject(handle, OBJ_LOG);
    error = keep_path(obj, path, flags == EvtQueryFilePath);
    if (error) {
      EvtClose(handle);
      return EvtFailHandle(error);
    }
    if (flags == EvtQueryChannelPath) {
      obj->channel = EvtFindChannel(path);
    }
  }
  return handle;
}

BOOL WINAPI EvtGetLogInfo(
  EVT_HANDLE log, int property, DWORD size, EVT_VARIANT *value, PDWORD used)
{
  OBJECT *obj = EvtLookupObject(log, OBJ_LOG);
  if (!obj) {
    return EvtFail(ERROR_INVALID_HANDLE);
  }
  if (!used || property < 0 || property > 7) {
    return EvtFail(ERROR_INVALID_PARAMETER);
  }
  *used = sizeof(EVT_VARIANT);
  if (size < sizeof(EVT_VARIANT) || !value) {
    return EvtFail(ERROR_INSUFFICIENT_BUFFER);
  }
  memset(value, 0, sizeof(*value));
  DWORD cnt = obj->path ? channel_event_count(obj->path) : 0;
  ULONGLONG bt = boot_filetime();
  switch (property) {
  case 0:
  case 1:
  case 2:
    value->Type = 17;
    value->UInt64Val = cnt ? bt : 0;
    break;
  case 3:
    value->Type = 10;
    value->UInt64Val = cnt ? 69632ull : 0;
    break;
  case 4:
    value->Type = 8;
    value->UInt32Val = cnt ? 0x20u : 0;
    break;
  case 5:
    value->Type = 10;
    value->UInt64Val = cnt;
    break;
  case 6:
    value->Type = 10;
    value->UInt64Val = cnt ? 1ull : 0;
    break;
  case 7:
    value->Type = 13;
    value->BooleanVal = FALSE;
    break;
  default:
    value->Type = 10;
    break;
  }
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

DWORD WINAPI EvtGetExtendedStatus(DWORD size, LPWSTR buffer, PDWORD used)
{
    if (!used)
        return ERROR_INVALID_PARAMETER;
    *used = 1;
    if (!buffer || !size)
        return ERROR_INSUFFICIENT_BUFFER;
    buffer[0] = 0;
    return ERROR_SUCCESS;
}
