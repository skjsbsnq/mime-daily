/* instances: where the instances of a class come from, the static ones of the repository and the providers of the machine. */
#include "wbemcore.h"
#include <mime/win32/winsvc.h>
#include <mime/win32/winspool.h>
#include <mime/win32/iphlpapi.h>
#include <mime/ntrtl.h>
#include <mime/ntapi.h>

DECLSPEC_IMPORT BOOL WINAPI GetUserNameW(LPWSTR buffer, LPDWORD size);

/* ------------------------------------------------------------------ helpers to fill an instance */

static void put_raw(WObj *o, const WCHAR *name, VARIANT *raw)
{
    WProp *p = wo_prop(o, name);
    if (!p)
        return;
    if (!(p->type & CIM_FLAG_ARRAY)) {
        CIMTYPE base = p->type;
        if ((base == CIM_STRING || base == CIM_DATETIME || base == CIM_REFERENCE) && raw->vt == VT_BSTR) {
            VariantClear(&p->value);
            p->value = *raw;
            VariantInit(raw);
            return;
        }
        if (base == CIM_BOOLEAN && raw->vt == VT_BOOL) {
            VariantClear(&p->value);
            p->value.vt = VT_BOOL;
            p->value.boolVal = raw->boolVal;
            return;
        }
        if (raw->vt == VT_I8 || raw->vt == VT_UI8) {
            BOOL neg = raw->vt == VT_I8 && raw->llVal < 0;
            ULONGLONG mag = raw->vt == VT_UI8 ? raw->ullVal
                : (neg ? (ULONGLONG)(-(raw->llVal + 1)) + 1 : (ULONGLONG)raw->llVal);
            VARIANT v;
            VariantInit(&v);
            BOOL ok = TRUE;
            switch (base) {
            case CIM_UINT8:
                if (neg || mag > 255) ok = FALSE;
                else { v.vt = VT_UI1; v.bVal = (BYTE)mag; }
                break;
            case CIM_UINT16:
                if (neg || mag > 65535) ok = FALSE;
                else { v.vt = VT_I4; v.lVal = (LONG)mag; }
                break;
            case CIM_UINT32:
                if (neg || mag > 0xFFFFFFFFULL) ok = FALSE;
                else { v.vt = VT_I4; v.lVal = (LONG)(ULONG)mag; }
                break;
            case CIM_SINT8:
                if ((neg && mag > 128) || (!neg && mag > 127)) ok = FALSE;
                else { v.vt = VT_I2; v.iVal = (SHORT)(neg ? -(LONGLONG)mag : (LONGLONG)mag); }
                break;
            case CIM_SINT16:
                if ((neg && mag > 32768) || (!neg && mag > 32767)) ok = FALSE;
                else { v.vt = VT_I2; v.iVal = (SHORT)(neg ? -(LONGLONG)mag : (LONGLONG)mag); }
                break;
            case CIM_SINT32:
                if ((neg && mag > 2147483648ULL) || (!neg && mag > 2147483647ULL)) ok = FALSE;
                else { v.vt = VT_I4; v.lVal = (LONG)(neg ? -(LONGLONG)mag : (LONGLONG)mag); }
                break;
            case CIM_UINT64:
                if (!(neg && mag)) {
                    WCHAR text[32];
                    _snwprintf(text, RTL_NUMBER_OF(text) - 1, L"%I64u", mag);
                    text[RTL_NUMBER_OF(text) - 1] = 0;
                    v.vt = VT_BSTR;
                    v.bstrVal = SysAllocString(text);
                    ok = v.bstrVal != nullptr;
                } else ok = FALSE;
                break;
            case CIM_SINT64: {
                BOOL bad = neg ? mag > 0x8000000000000000ULL : mag > 0x7FFFFFFFFFFFFFFFULL;
                if (bad) ok = FALSE;
                else {
                    LONGLONG sv;
                    if (neg && mag == 0x8000000000000000ULL)
                        sv = -9223372036854775807LL - 1;
                    else
                        sv = neg ? -(LONGLONG)mag : (LONGLONG)mag;
                    WCHAR text[32];
                    _snwprintf(text, RTL_NUMBER_OF(text) - 1, L"%I64d", sv);
                    text[RTL_NUMBER_OF(text) - 1] = 0;
                    v.vt = VT_BSTR;
                    v.bstrVal = SysAllocString(text);
                    ok = v.bstrVal != nullptr;
                }
                break;
            }
            default:
                ok = FALSE;
                break;
            }
            if (ok) {
                VariantClear(&p->value);
                p->value = v;
                return;
            }
            VariantClear(&v);
        }
    }
    VARIANT v;
    wv_init(&v);
    if (SUCCEEDED(wv_coerce(&v, raw, p->type))) {
        VariantClear(&p->value);
        p->value = v;
    } else {
        VariantClear(&v);
    }
}

static void put_str(WObj *o, const WCHAR *name, const WCHAR *text)
{
    VARIANT v;
    VariantInit(&v);
    if (!text) {
        v.vt = VT_NULL;
    } else {
        v.vt = VT_BSTR;
        v.bstrVal = SysAllocString(text);
    }
    put_raw(o, name, &v);
    VariantClear(&v);
}

static void put_int(WObj *o, const WCHAR *name, LONGLONG n)
{
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_I8;
    v.llVal = n;
    put_raw(o, name, &v);
}

static void put_uint(WObj *o, const WCHAR *name, ULONGLONG n)
{
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_UI8;
    v.ullVal = n;
    put_raw(o, name, &v);
}

static void put_bool(WObj *o, const WCHAR *name, BOOL b)
{
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BOOL;
    v.boolVal = b ? VARIANT_TRUE : VARIANT_FALSE;
    put_raw(o, name, &v);
}

static void put_strings(WObj *o, const WCHAR *name, const WCHAR *const *list, UINT count)
{
    SAFEARRAY *array = SafeArrayCreateVector(VT_VARIANT, 0, count);
    for (UINT i = 0; array && i < count; i++) {
        LONG index = (LONG)i;
        VARIANT item;
        VariantInit(&item);
        item.vt = VT_BSTR;
        item.bstrVal = SysAllocString(list[i]);
        SafeArrayPutElement(array, &index, &item);
        VariantClear(&item);
    }
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_ARRAY | VT_VARIANT;
    v.parray = array;
    put_raw(o, name, &v);
    VariantClear(&v);
}

static void put_bytes(
  WObj *o, const WCHAR *name, const BYTE *data, ULONG len)
{
  SAFEARRAY *arr = SafeArrayCreateVector(VT_UI1, 0, len);
  if (!arr) {
    return;
  }
  void *dst = nullptr;
  if (len && SUCCEEDED(SafeArrayAccessData(arr, &dst))) {
    memcpy(dst, data, len);
    SafeArrayUnaccessData(arr);
  }
  VARIANT v;
  VariantInit(&v);
  v.vt = VT_ARRAY | VT_UI1;
  v.parray = arr;
  put_raw(o, name, &v);
  VariantClear(&v);
}

static void put_u16_array(
  WObj *o, const WCHAR *name, const USHORT *vals, UINT count)
{
  SAFEARRAY *arr = SafeArrayCreateVector(VT_I4, 0, count);
  if (!arr) {
    return;
  }
  for (UINT i = 0; i < count; i++) {
    LONG idx = (LONG)i;
    LONG val = (LONG)vals[i];
    SafeArrayPutElement(arr, &idx, &val);
  }
  VARIANT v;
  VariantInit(&v);
  v.vt = VT_ARRAY | VT_I4;
  v.parray = arr;
  put_raw(o, name, &v);
  VariantClear(&v);
}

static void put_i32_array(
  WObj *o, const WCHAR *name, const LONG *vals, UINT count)
{
  SAFEARRAY *arr = SafeArrayCreateVector(VT_I4, 0, count);
  if (!arr) {
    return;
  }
  for (UINT i = 0; i < count; i++) {
    LONG idx = (LONG)i;
    LONG val = vals[i];
    SafeArrayPutElement(arr, &idx, &val);
  }
  VARIANT v;
  VariantInit(&v);
  v.vt = VT_ARRAY | VT_I4;
  v.parray = arr;
  put_raw(o, name, &v);
  VariantClear(&v);
}

static void put_u32_array(
  WObj *o, const WCHAR *name, const ULONG *vals, UINT count)
{
  ULONG fallback = 0;
  if (!count) {
    vals = &fallback;
    count = 1;
  }
  SAFEARRAY *arr = SafeArrayCreateVector(VT_I4, 0, count);
  if (!arr) {
    return;
  }
  for (UINT i = 0; i < count; i++) {
    LONG idx = (LONG)i;
    LONG val = (LONG)vals[i];
    SafeArrayPutElement(arr, &idx, &val);
  }
  VARIANT v;
  VariantInit(&v);
  v.vt = VT_ARRAY | VT_I4;
  v.parray = arr;
  put_raw(o, name, &v);
  VariantClear(&v);
}

static void put_u16_text(
  WObj *o, const WCHAR *name, const WCHAR *text, UINT fixed_len)
{
  UINT n = text ? (UINT)wcslen(text) : 0;
  UINT total = fixed_len > n ? fixed_len : n;
  if (!total) {
    return;
  }
  USHORT *buf = wb_alloc(total * sizeof(USHORT));
  if (!buf) {
    return;
  }
  for (UINT i = 0; i < n && i < total; i++) {
    buf[i] = (USHORT)text[i];
  }
  put_u16_array(o, name, buf, total);
  wb_free(buf);
}

/* yyyymmddHHMMSS.mmmmmm+UUU */
static WCHAR *datetime_text(const FILETIME *utc, LONG bias_minutes)
{
    FILETIME local;
    LONGLONG t = ((LONGLONG)utc->dwHighDateTime << 32 | utc->dwLowDateTime) - (LONGLONG)bias_minutes * 60 * 10000000LL;
    local.dwLowDateTime = (DWORD)t;
    local.dwHighDateTime = (DWORD)(t >> 32);
    SYSTEMTIME st;
    FileTimeToSystemTime(&local, &st);
    return wb_format(L"%04d%02d%02d%02d%02d%02d.%06d%c%03d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
                     st.wMilliseconds * 1000, bias_minutes > 0 ? '-' : '+', bias_minutes > 0 ? bias_minutes : -bias_minutes);
}

static LONG time_bias(void)
{
    TIME_ZONE_INFORMATION tz;
    DWORD id = GetTimeZoneInformation(&tz);
    return -(tz.Bias + (id == TIME_ZONE_ID_DAYLIGHT ? tz.DaylightBias : tz.StandardBias));
}

static void put_datetime(WObj *o, const WCHAR *name, const FILETIME *utc)
{
  LONG offset = time_bias();
  WCHAR *text = datetime_text(utc, -offset);
  put_str(o, name, text);
  wb_free(text);
}

static void put_unix_datetime(WObj *o, const WCHAR *name, ULONGLONG unix_sec)
{
  if (!unix_sec) {
    return;
  }
  LONGLONG t = ((LONGLONG)unix_sec + 11644473600LL) * 10000000LL;
  FILETIME ft = {(DWORD)t, (DWORD)(t >> 32)};
  put_datetime(o, name, &ft);
}

static const WCHAR *strip_inf_prefix(const WCHAR *text)
{
  if (!text) {
    return nullptr;
  }
  if (text[0] == L'@') {
    const WCHAR *semi = wcschr(text, L';');
    if (semi && semi[1]) {
      return semi + 1;
    }
  }
  return text;
}

static BOOL registry_multi_strings(
  HKEY root, const WCHAR *path, const WCHAR *name, WCHAR ***out, UINT *count)
{
  *out = nullptr;
  *count = 0;
  HKEY key;
  if (RegOpenKeyExW(root, path, 0, KEY_QUERY_VALUE, &key)) {
    return FALSE;
  }
  DWORD size = 0;
  DWORD type = 0;
  if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &size) || !size ||
      (type != REG_MULTI_SZ && type != REG_SZ && type != REG_EXPAND_SZ)) {
    RegCloseKey(key);
    return FALSE;
  }
  WCHAR *raw = wb_alloc(size + sizeof(WCHAR) * 2);
  if (!raw) {
    RegCloseKey(key);
    return FALSE;
  }
  LONG err = RegQueryValueExW(key, name, nullptr, &type, (BYTE *)raw, &size);
  RegCloseKey(key);
  if (err) {
    wb_free(raw);
    return FALSE;
  }
  WCHAR **list = nullptr;
  UINT n = 0, cap = 0;
  if (type == REG_MULTI_SZ) {
    const WCHAR *end = raw + size / sizeof(WCHAR);
    for (const WCHAR *p = raw; p < end && *p;) {
      WB_GROW(list, n, cap);
      list[n++] = wb_wcsdup(p);
      p += wcslen(p) + 1;
    }
  }
  else {
    raw[size / sizeof(WCHAR)] = 0;
    if (raw[0]) {
      WB_GROW(list, n, cap);
      list[n++] = wb_wcsdup(raw);
    }
  }
  wb_free(raw);
  *out = list;
  *count = n;
  return n > 0;
}

static void free_string_list(WCHAR **list, UINT count)
{
  for (UINT i = 0; i < count; i++) {
    wb_free(list[i]);
  }
  wb_free(list);
}

static WCHAR *registry_text(HKEY root, const WCHAR *path, const WCHAR *name)
{
    HKEY key;
    if (RegOpenKeyExW(root, path, 0, KEY_QUERY_VALUE, &key))
        return nullptr;
    WCHAR value[512];
    DWORD size = sizeof(value) - sizeof(WCHAR), type;
    LONG error = RegQueryValueExW(key, name, nullptr, &type, (BYTE *)value, &size);
    RegCloseKey(key);
    if (error || (type != REG_SZ && type != REG_EXPAND_SZ))
        return nullptr;
    value[size / sizeof(WCHAR)] = 0;
    return wb_wcsdup(value);
}

static BOOL registry_dword(HKEY root, const WCHAR *path, const WCHAR *name, DWORD *out)
{
    HKEY key;
    if (RegOpenKeyExW(root, path, 0, KEY_QUERY_VALUE, &key))
        return FALSE;
    DWORD size = sizeof(*out), type;
    LONG error = RegQueryValueExW(key, name, nullptr, &type, (BYTE *)out, &size);
    RegCloseKey(key);
    return !error && type == REG_DWORD;
}

static BOOL registry_qword(
  HKEY root, const WCHAR *path, const WCHAR *name, ULONGLONG *out)
{
  HKEY key;
  if (RegOpenKeyExW(root, path, 0, KEY_QUERY_VALUE, &key)) {
    return FALSE;
  }
  BYTE buf[8] = {};
  DWORD size = sizeof(buf);
  DWORD type = 0;
  LONG error = RegQueryValueExW(key, name, nullptr, &type, buf, &size);
  RegCloseKey(key);
  if (error) {
    return FALSE;
  }
  if ((type == REG_QWORD || type == REG_BINARY) && size == 8) {
    memcpy(out, buf, 8);
    return TRUE;
  }
  if ((type == REG_DWORD || type == REG_BINARY) && size == 4) {
    DWORD d = 0;
    memcpy(&d, buf, 4);
    *out = d;
    return TRUE;
  }
  return FALSE;
}

static WCHAR *registry_bin_wstr(
  HKEY root, const WCHAR *path, const WCHAR *name)
{
  HKEY key;
  if (RegOpenKeyExW(root, path, 0, KEY_QUERY_VALUE, &key)) {
    return nullptr;
  }
  BYTE buf[512];
  DWORD size = sizeof(buf) - sizeof(WCHAR);
  DWORD type = 0;
  LONG error = RegQueryValueExW(key, name, nullptr, &type, buf, &size);
  RegCloseKey(key);
  if (error || !size || (type != REG_SZ && type != REG_EXPAND_SZ &&
                         type != REG_BINARY)) {
    return nullptr;
  }
  WCHAR *wide = (WCHAR *)buf;
  wide[size / sizeof(WCHAR)] = 0;
  return wide[0] ? wb_wcsdup(wide) : nullptr;
}

static WCHAR *registry_multi_join(
  HKEY root, const WCHAR *path, const WCHAR *name, WCHAR sep)
{
  HKEY key;
  if (RegOpenKeyExW(root, path, 0, KEY_QUERY_VALUE, &key)) {
    return nullptr;
  }
  DWORD size = 0;
  DWORD type = 0;
  if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &size) || !size ||
      (type != REG_MULTI_SZ && type != REG_SZ && type != REG_EXPAND_SZ)) {
    RegCloseKey(key);
    return nullptr;
  }
  WCHAR *raw = wb_alloc(size + sizeof(WCHAR) * 2);
  if (!raw) {
    RegCloseKey(key);
    return nullptr;
  }
  LONG error = RegQueryValueExW(key, name, nullptr, &type, (BYTE *)raw, &size);
  RegCloseKey(key);
  if (error) {
    wb_free(raw);
    return nullptr;
  }
  if (type != REG_MULTI_SZ) {
    raw[size / sizeof(WCHAR)] = 0;
    return raw;
  }
  WBuf out = {};
  const WCHAR *end = raw + size / sizeof(WCHAR);
  for (const WCHAR *p = raw; p < end && *p;) {
    if (out.length) {
      wb_buf_addc(&out, sep);
    }
    wb_buf_add(&out, p);
    p += wcslen(p) + 1;
  }
  wb_free(raw);
  return wb_buf_take(&out);
}

static const WCHAR *computer_name(void)
{
  static WCHAR name[MAX_COMPUTERNAME_LENGTH + 1];
  if (!name[0]) {
    DWORD size = RTL_NUMBER_OF(name);
    if (!GetComputerNameW(name, &size) || !name[0]) {
      WCHAR *reg = registry_text(
        HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Control\\ComputerName\\"
        L"ActiveComputerName",
        L"ComputerName");
      if (!reg || !reg[0]) {
        wb_free(reg);
        reg = registry_text(
          HKEY_LOCAL_MACHINE,
          L"SYSTEM\\CurrentControlSet\\Control\\ComputerName\\"
          L"ComputerName",
          L"ComputerName");
      }
      if (reg && reg[0]) {
        _snwprintf(name, RTL_NUMBER_OF(name) - 1, L"%ls", reg);
        name[RTL_NUMBER_OF(name) - 1] = 0;
      }
      wb_free(reg);
    }
  }
  return name;
}

#define NT_VERSION_KEY L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion"

static ULONG os_sku_compute(const RTL_OSVERSIONINFOEXW *ver)
{
  DWORD sku = 0;
  if (registry_dword(
        HKEY_LOCAL_MACHINE, NT_VERSION_KEY, L"OperatingSystemSKU", &sku) &&
      sku) {
    return sku;
  }
  static const WCHAR slp_key[] =
    L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\"
    L"SoftwareLicensingProduct";
  if (registry_dword(
        HKEY_LOCAL_MACHINE, slp_key, L"OperatingSystemSKU", &sku) && sku) {
    return sku;
  }
  WCHAR *ed = registry_text(HKEY_LOCAL_MACHINE, NT_VERSION_KEY, L"EditionID");
  if (!ed || !ed[0]) {
    wb_free(ed);
    ed = registry_text(HKEY_LOCAL_MACHINE, slp_key, L"LicenseFamily");
  }
  static const struct {
    const WCHAR *name;
    ULONG sku;
  } EDITIONS[] = {
    {L"Professional", 48u},
    {L"ProfessionalN", 49u},
    {L"Core", 101u},
    {L"CoreN", 98u},
    {L"CoreSingleLanguage", 100u},
    {L"CoreCountrySpecific", 99u},
    {L"Enterprise", 4u},
    {L"EnterpriseN", 27u},
    {L"EnterpriseS", 125u},
    {L"EnterpriseSN", 126u},
    {L"EnterpriseG", 171u},
    {L"Education", 121u},
    {L"EducationN", 122u},
    {L"ProWorkstation", 161u},
    {L"ProfessionalWorkstation", 161u},
    {L"ProWorkstationN", 162u},
    {L"ProfessionalWorkstationN", 162u},
    {L"ProEducation", 164u},
    {L"ProfessionalEducation", 164u},
    {L"IoTEnterprise", 188u},
    {L"IoTEnterpriseS", 191u},
    {L"ServerStandard", 7u},
    {L"ServerDatacenter", 8u},
  };
  if (ed) {
    for (UINT i = 0; i < RTL_NUMBER_OF(EDITIONS); i++) {
      if (wb_eq(ed, EDITIONS[i].name)) {
        ULONG found = EDITIONS[i].sku;
        wb_free(ed);
        return found;
      }
    }
    wb_free(ed);
  }
  DWORD prod = 0;
  if (GetProductInfo(
        ver->dwMajorVersion, ver->dwMinorVersion, ver->wServicePackMajor,
        ver->wServicePackMinor, &prod) && prod) {
    return prod;
  }
  return 48u;
}

static ULONG os_sku_from_registry(const RTL_OSVERSIONINFOEXW *ver)
{
  static ULONG cached;
  static BOOL ready;
  if (!ready) {
    cached = os_sku_compute(ver);
    ready = TRUE;
  }
  return cached;
}

static BOOL os_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
    WObj *o = wo_spawn(c);
    RTL_OSVERSIONINFOEXW version;
    memset(&version, 0, sizeof(version));
    version.dwOSVersionInfoSize = sizeof(version);
    RtlGetVersion(&version);
    static WCHAR *product;
    static WCHAR cached_windows[MAX_PATH], cached_system[MAX_PATH];
    static DWORD disk_num, part_num = 1;
    static BOOL os_static_ready;
    if (!os_static_ready) {
      os_static_ready = TRUE;
      product = registry_text(HKEY_LOCAL_MACHINE, NT_VERSION_KEY, L"ProductName");
      GetSystemWindowsDirectoryW(cached_windows, MAX_PATH);
      GetSystemDirectoryW(cached_system, MAX_PATH);
      WCHAR vol_path[8] = {
        L'\\', L'\\', L'.', L'\\',
        cached_windows[0] ? cached_windows[0] : L'C', L':', 0
      };
      HANDLE vh = CreateFileW(
        vol_path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        0, nullptr);
      if (vh != INVALID_HANDLE_VALUE) {
        struct {
          DWORD DeviceType;
          DWORD DeviceNumber;
          DWORD PartitionNumber;
        } sdn = {};
        DWORD got = 0;
        if (DeviceIoControl(
              vh, 0x002D1080u, nullptr, 0, &sdn, sizeof(sdn), &got, nullptr) &&
            got >= sizeof(sdn)) {
          disk_num = sdn.DeviceNumber;
          part_num = sdn.PartitionNumber;
        }
        CloseHandle(vh);
      }
    }
    const WCHAR *windows = cached_windows;
    const WCHAR *system = cached_system;
    WCHAR caption[160];
    const WCHAR *base = product ? product : L"Windows";
    if (version.dwBuildNumber >= 22000 && !_wcsnicmp(base, L"Windows 10", 10))
        _snwprintf(caption, RTL_NUMBER_OF(caption) - 1, L"Microsoft Windows 11%s", base + 10);
    else
        _snwprintf(caption, RTL_NUMBER_OF(caption) - 1, L"Microsoft %s", base);
    caption[RTL_NUMBER_OF(caption) - 1] = 0;
    WCHAR *name = wb_format(
      L"%s|%s|\\Device\\Harddisk%u\\Partition%u", caption, windows, disk_num,
      part_num);
    WCHAR build[16], full[48];
    _snwprintf(build, RTL_NUMBER_OF(build), L"%u", version.dwBuildNumber);
    _snwprintf(full, RTL_NUMBER_OF(full), L"%u.%u.%u", version.dwMajorVersion, version.dwMinorVersion, version.dwBuildNumber);
    put_str(o, L"Caption", caption);
    put_str(o, L"Name", name);
    put_str(o, L"Description", caption);
    put_str(o, L"CreationClassName", L"Win32_OperatingSystem");
    put_str(o, L"CSCreationClassName", L"Win32_ComputerSystem");
    put_str(o, L"CSName", computer_name());
    put_str(o, L"Version", full);
    put_str(o, L"BuildNumber", build);
    put_str(o, L"BuildType", L"Multiprocessor Free");
    put_str(o, L"Manufacturer", L"Microsoft Corporation");
    put_str(o, L"Status", L"OK");
    put_str(o, L"WindowsDirectory", windows);
    put_str(o, L"SystemDirectory", system);
    WCHAR drive[3] = {windows[0], ':', 0};
    static WCHAR sys_dev[128] = L"\\Device\\HarddiskVolume1";
    static WCHAR *boot_part;
    static BOOL dev_ready;
    if (!dev_ready) {
      dev_ready = TRUE;
      QueryDosDeviceW(drive, sys_dev, RTL_NUMBER_OF(sys_dev));
      boot_part = registry_text(
        HKEY_LOCAL_MACHINE, L"SYSTEM\\Setup", L"SystemPartition");
    }
    put_str(o, L"SystemDrive", drive);
    put_str(o, L"BootDevice",
      (boot_part && boot_part[0]) ? boot_part : sys_dev);
    put_str(o, L"SystemDevice", sys_dev);
    put_str(o, L"CSDVersion", version.szCSDVersion[0] ? version.szCSDVersion : nullptr);
    put_int(o, L"ServicePackMajorVersion", version.wServicePackMajor);
    put_int(o, L"ServicePackMinorVersion", version.wServicePackMinor);
    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    put_str(o, L"OSArchitecture", si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ||
                                          si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64
                                      ? L"64-bit"
                                      : L"32-bit");
    put_uint(o, L"OSType", 18);
    put_uint(o, L"ProductType", version.wProductType);
    put_uint(o, L"OperatingSystemSKU", os_sku_from_registry(&version));
    put_uint(o, L"SuiteMask", version.wSuiteMask);
    put_bool(o, L"Primary", TRUE);
    put_bool(o, L"PortableOperatingSystem", FALSE);
    put_bool(o, L"Distributed", FALSE);
    put_uint(o, L"NumberOfUsers", 1);
    put_uint(o, L"NumberOfLicensedUsers", 0);
    put_uint(o, L"MaxNumberOfProcesses", 0xFFFFFFFF);
    put_uint(o, L"MaxProcessMemorySize", 137438953344ULL);
    put_uint(o, L"EncryptionLevel", 256);
    put_uint(o, L"ForegroundApplicationBoost", 2);
    static ULONG dep_policy;
    static BOOL dep_ready;
    if (!dep_ready) {
      dep_ready = TRUE;
      typedef UINT (WINAPI *GET_DEP_POLICY)(void);
      HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
      GET_DEP_POLICY dep_fn = k32
        ? (GET_DEP_POLICY)(void *)GetProcAddress(k32, "GetSystemDEPPolicy")
        : nullptr;
      dep_policy = dep_fn ? dep_fn() : 2;
    }
    put_bool(o, L"DataExecutionPrevention_Available", TRUE);
    put_bool(o, L"DataExecutionPrevention_32BitApplications", TRUE);
    put_bool(o, L"DataExecutionPrevention_Drivers", TRUE);
    put_uint(o, L"DataExecutionPrevention_SupportPolicy", dep_policy);
    LCID lcid = GetSystemDefaultLCID();
    WCHAR locale[8], language[16], country[16], codeset[16];
    _snwprintf(locale, RTL_NUMBER_OF(locale), L"%04x", lcid & 0xFFFF);
    _snwprintf(language, RTL_NUMBER_OF(language), L"%u", lcid & 0xFFFF);
    GetLocaleInfoW(lcid, LOCALE_ICOUNTRY, country, RTL_NUMBER_OF(country));
    GetLocaleInfoW(lcid, LOCALE_IDEFAULTANSICODEPAGE, codeset, RTL_NUMBER_OF(codeset));
    put_str(o, L"Locale", locale);
    put_uint(o, L"OSLanguage", lcid & 0xFFFF);
    put_str(o, L"CountryCode", country);
    put_str(o, L"CodeSet", codeset);
    static WCHAR mui_buf[256];
    static const WCHAR *mui[16];
    static UINT mui_count;
    static BOOL mui_ready;
    if (!mui_ready) {
      mui_ready = TRUE;
      ULONG lang_count = 0;
      ULONG lang_chars = RTL_NUMBER_OF(mui_buf);
      if (GetSystemPreferredUILanguages(
            MUI_LANGUAGE_NAME, &lang_count, mui_buf, &lang_chars)) {
        for (const WCHAR *p = mui_buf; *p && mui_count < RTL_NUMBER_OF(mui);) {
          mui[mui_count++] = p;
          p += wcslen(p) + 1;
        }
      }
      if (!mui_count) {
        if (GetSystemDefaultLocaleName(mui_buf, RTL_NUMBER_OF(mui_buf)) > 0 &&
            mui_buf[0]) {
          mui[mui_count++] = mui_buf;
        }
        else if (GetLocaleInfoW(
                   lcid, LOCALE_SNAME, mui_buf, RTL_NUMBER_OF(mui_buf)) > 0 &&
                 mui_buf[0]) {
          mui[mui_count++] = mui_buf;
        }
      }
    }
    if (mui_count) {
      put_strings(o, L"MUILanguages", mui, mui_count);
    }
    put_int(o, L"CurrentTimeZone", time_bias());
    MEMORYSTATUSEX memory;
    memory.dwLength = sizeof(memory);
    GlobalMemoryStatusEx(&memory);
    ULONGLONG pf_total = memory.ullTotalPageFile > memory.ullTotalPhys
      ? (memory.ullTotalPageFile - memory.ullTotalPhys) / 1024
      : 0;
    ULONGLONG pf_free = memory.ullAvailPageFile > memory.ullAvailPhys
      ? (memory.ullAvailPageFile - memory.ullAvailPhys) / 1024
      : 0;
    if (pf_free > pf_total) {
      pf_free = pf_total;
    }
    put_uint(o, L"TotalVisibleMemorySize", memory.ullTotalPhys / 1024);
    put_uint(o, L"FreePhysicalMemory", memory.ullAvailPhys / 1024);
    put_uint(o, L"TotalVirtualMemorySize", memory.ullTotalPageFile / 1024);
    put_uint(o, L"FreeVirtualMemory", memory.ullAvailPageFile / 1024);
    put_uint(o, L"SizeStoredInPagingFiles", pf_total);
    put_uint(o, L"FreeSpaceInPagingFiles", pf_free);
    put_uint(o, L"TotalSwapSpaceSize", 0);
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    put_datetime(o, L"LocalDateTime", &now);
    ULONGLONG ticks = GetTickCount64();
    LONGLONG boot = ((LONGLONG)now.dwHighDateTime << 32 | now.dwLowDateTime) - (LONGLONG)ticks * 10000;
    FILETIME boot_time = {(DWORD)boot, (DWORD)(boot >> 32)};
    put_datetime(o, L"LastBootUpTime", &boot_time);
    static BOOL install_ready, install_valid;
    static FILETIME install_ft;
    if (!install_ready) {
      install_ready = TRUE;
      DWORD installed;
      if (registry_dword(HKEY_LOCAL_MACHINE, NT_VERSION_KEY, L"InstallDate", &installed)) {
        LONGLONG t = ((LONGLONG)installed + 11644473600LL) * 10000000LL;
        install_ft.dwLowDateTime = (DWORD)t;
        install_ft.dwHighDateTime = (DWORD)(t >> 32);
        install_valid = TRUE;
      }
    }
    if (install_valid) {
      put_datetime(o, L"InstallDate", &install_ft);
    }
    static WCHAR *serial, *owner, *org;
    static BOOL reg_ready;
    if (!reg_ready) {
      reg_ready = TRUE;
      serial = registry_text(HKEY_LOCAL_MACHINE, NT_VERSION_KEY, L"ProductId");
      owner = registry_text(HKEY_LOCAL_MACHINE, NT_VERSION_KEY, L"RegisteredOwner");
      org = registry_text(HKEY_LOCAL_MACHINE, NT_VERSION_KEY, L"RegisteredOrganization");
    }
    put_str(o, L"SerialNumber", serial);
    put_str(o, L"RegisteredUser", owner);
    put_str(o, L"Organization", org);
    ULONG needed = 0, procs = 1;
    BYTE stack_buf[16384];
    BYTE *buf = stack_buf;
    NTSTATUS qst = NtQuerySystemInformation(SystemProcessInformation, stack_buf, sizeof(stack_buf), &needed);
    if (qst == STATUS_INFO_LENGTH_MISMATCH && needed) {
        ULONG cap = needed + 4096;
        buf = wb_alloc(cap);
        qst = buf ? NtQuerySystemInformation(SystemProcessInformation, buf, cap, &needed) : STATUS_NO_MEMORY;
    }
    if (buf && NT_SUCCESS(qst)) {
        procs = 0;
        SIZE_T off = 0;
        while (off + sizeof(ULONG) <= needed) {
            procs++;
            ULONG step = *(const ULONG *)(buf + off);
            if (!step || off + step > needed)
                break;
            off += step;
        }
        if (!procs)
            procs = 1;
    }
    if (buf != stack_buf)
        wb_free(buf);
    put_uint(o, L"NumberOfProcesses", procs);
    BOOL more = wq_emit_owned(emit, context, &o);
    wo_free(o);
    wb_free(name);
    return more;
}

/* ------------------------------------------------------------------ SMBIOS RSMB helper */

typedef struct SMB_RAW {
  BYTE *Buf;
  ULONG Len;
  BYTE Used20;
  BYTE Major;
  BYTE Minor;
  BYTE DmiRev;
  BOOL Shared;
} SMB_RAW;

static SMB_RAW g_smb_cache;
static BOOL g_smb_tried;
static BOOL g_smb_ok;

static BOOL rsmb_load_uncached(SMB_RAW *out)
{
  memset(out, 0, sizeof(*out));
  struct {
    ULONG Provider;
    ULONG Action;
    ULONG TableId;
    ULONG BufferLength;
  } req = {0x52534D42u, 1, 0, 0};
  ULONG need = 0;
  NtQuerySystemInformation(
    SystemFirmwareTableInformation, &req, sizeof(req), &need);
  if (need > sizeof(req) + 8) {
    BYTE *raw = wb_alloc(need);
    if (raw) {
      memcpy(raw, &req, sizeof(req));
      *(ULONG *)(raw + 12) = need - (ULONG)sizeof(req);
      if (NtQuerySystemInformation(
            SystemFirmwareTableInformation, raw, need, &need) == 0 &&
          need > sizeof(req) + 8) {
        const BYTE *hdr = raw + sizeof(req);
        ULONG dmi_len = *(const ULONG *)(hdr + 4);
        if (sizeof(req) + 8 + dmi_len > need) {
          dmi_len = need - (ULONG)sizeof(req) - 8;
        }
        BYTE *copy = wb_alloc(dmi_len ? dmi_len : 1);
        if (copy) {
          memcpy(copy, hdr + 8, dmi_len);
          out->Buf = copy;
          out->Len = dmi_len;
          out->Used20 = hdr[0];
          out->Major = hdr[1];
          out->Minor = hdr[2];
          out->DmiRev = hdr[3];
          wb_free(raw);
          return TRUE;
        }
      }
      wb_free(raw);
    }
  }

  HKEY key;
  if (RegOpenKeyExW(
        HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Services\\mssmbios\\Data", 0,
        KEY_QUERY_VALUE, &key)) {
    return FALSE;
  }
  DWORD size = 0;
  DWORD type = 0;
  if (RegQueryValueExW(
        key, L"SMBiosData", nullptr, &type, nullptr, &size) ||
      type != REG_BINARY || size <= 8) {
    RegCloseKey(key);
    return FALSE;
  }
  BYTE *raw = wb_alloc(size);
  if (!raw) {
    RegCloseKey(key);
    return FALSE;
  }
  LONG err = RegQueryValueExW(key, L"SMBiosData", nullptr, &type, raw, &size);
  RegCloseKey(key);
  if (err || size <= 8) {
    wb_free(raw);
    return FALSE;
  }
  ULONG dmi_len = *(const ULONG *)(raw + 4);
  if (8 + dmi_len > size) {
    dmi_len = size - 8;
  }
  BYTE *copy = wb_alloc(dmi_len ? dmi_len : 1);
  if (!copy) {
    wb_free(raw);
    return FALSE;
  }
  memcpy(copy, raw + 8, dmi_len);
  out->Buf = copy;
  out->Len = dmi_len;
  out->Used20 = raw[0];
  out->Major = raw[1];
  out->Minor = raw[2];
  out->DmiRev = raw[3];
  wb_free(raw);
  return TRUE;
}

static BOOL rsmb_load(SMB_RAW *out)
{
  if (!g_smb_tried) {
    g_smb_tried = TRUE;
    g_smb_ok = rsmb_load_uncached(&g_smb_cache);
    if (g_smb_ok) {
      g_smb_cache.Shared = TRUE;
    }
  }
  if (!g_smb_ok) {
    memset(out, 0, sizeof(*out));
    return FALSE;
  }
  *out = g_smb_cache;
  out->Shared = TRUE;
  return TRUE;
}

static void rsmb_free(SMB_RAW *raw)
{
    if (raw->Buf && !raw->Shared)
        wb_free(raw->Buf);
    memset(raw, 0, sizeof(*raw));
}

static const char *rsmb_str(const BYTE *strings, const BYTE *end, BYTE idx)
{
    if (!idx)
        return nullptr;
    const BYTE *p = strings;
    for (BYTE cur = 1; p < end && *p; cur++) {
        const BYTE *s = p;
        while (p < end && *p)
            p++;
        if (p >= end)
            return nullptr;
        if (cur == idx)
            return (const char *)s;
        p++;
    }
    return nullptr;
}

static void rsmb_wstr(const BYTE *strings, const BYTE *end, BYTE idx, WCHAR *out, ULONG cap)
{
    out[0] = 0;
    const char *s = rsmb_str(strings, end, idx);
    if (!s)
        return;
    while (*s == ' ')
        s++;
    ULONG n = 0;
    for (; s[n] && n + 1 < cap; n++)
        out[n] = (UCHAR)s[n];
    while (n && out[n - 1] == L' ')
        n--;
    out[n] = 0;
}

static const BYTE *rsmb_next(const BYTE *p, const BYTE *end, const BYTE **strings_out, const BYTE **str_end_out)
{
    if (p + 4 > end)
        return nullptr;
    BYTE len = p[1];
    if (len < 4 || p + len > end)
        return nullptr;
    const BYTE *strings = p + len;
    const BYTE *q = strings;
    while (q + 1 < end && (q[0] != 0 || q[1] != 0))
        q++;
    const BYTE *str_end = q + 1 < end ? q + 2 : end;
    if (strings_out)
        *strings_out = strings;
    if (str_end_out)
        *str_end_out = str_end;
    return str_end;
}

#define BIOS_REG_KEY L"HARDWARE\\DESCRIPTION\\System\\BIOS"

typedef struct HW_INFO {
  WCHAR sys_mfr[64];
  WCHAR sys_prod[64];
  WCHAR sys_ver[64];
  WCHAR sys_ser[64];
  WCHAR sys_sku[64];
  WCHAR sys_fam[64];
  WCHAR sys_uuid[40];
  WCHAR board_mfr[64];
  WCHAR board_prod[64];
  WCHAR board_ver[64];
  WCHAR board_ser[64];
  WCHAR bios_vendor[64];
  WCHAR bios_ver[64];
  WCHAR bios_date[32];
  ULONG bios_maj;
  ULONG bios_min;
  ULONG ec_maj;
  ULONG ec_min;
  ULONG smbios_maj;
  ULONG smbios_min;
  WCHAR enc_mfr[64];
  WCHAR enc_ver[64];
  WCHAR enc_ser[64];
  WCHAR enc_asset[64];
  ULONG enclosure;
} HW_INFO;

static void read_hw_reg_text(
  HKEY key, const WCHAR *val, WCHAR *dst, ULONG cap)
{
  if (!key || !dst || !cap)
    return;
  WCHAR text[512];
  DWORD size = sizeof(text) - sizeof(WCHAR), type = 0;
  if (RegQueryValueExW(
        key, val, nullptr, &type, (BYTE *)text, &size) ||
      (type != REG_SZ && type != REG_EXPAND_SZ))
    return;
  text[size / sizeof(WCHAR)] = 0;
  if (text[0]) {
    _snwprintf(dst, cap - 1, L"%ls", text);
    dst[cap - 1] = 0;
  }
}

static BOOL read_hw_reg_dword(HKEY key, const WCHAR *val, DWORD *out)
{
  if (!key || !out)
    return FALSE;
  DWORD size = sizeof(*out), type = 0;
  LONG error = RegQueryValueExW(
    key, val, nullptr, &type, (BYTE *)out, &size);
  return !error && type == REG_DWORD;
}

static void load_hw_info_uncached(HW_INFO *hw)
{
  memset(hw, 0, sizeof(*hw));
  HKEY key = nullptr;
  BOOL opened = !RegOpenKeyExW(
    HKEY_LOCAL_MACHINE, BIOS_REG_KEY, 0, KEY_QUERY_VALUE, &key);
  if (!opened)
    key = nullptr;
  read_hw_reg_text(
    key, L"SystemManufacturer", hw->sys_mfr, RTL_NUMBER_OF(hw->sys_mfr));
  read_hw_reg_text(
    key, L"SystemProductName", hw->sys_prod, RTL_NUMBER_OF(hw->sys_prod));
  read_hw_reg_text(
    key, L"SystemVersion", hw->sys_ver, RTL_NUMBER_OF(hw->sys_ver));
  read_hw_reg_text(
    key, L"SystemSerialNumber", hw->sys_ser, RTL_NUMBER_OF(hw->sys_ser));
  read_hw_reg_text(
    key, L"SystemSKU", hw->sys_sku, RTL_NUMBER_OF(hw->sys_sku));
  read_hw_reg_text(
    key, L"SystemFamily", hw->sys_fam, RTL_NUMBER_OF(hw->sys_fam));
  read_hw_reg_text(
    key, L"BaseBoardManufacturer", hw->board_mfr,
    RTL_NUMBER_OF(hw->board_mfr));
  read_hw_reg_text(
    key, L"BaseBoardProduct", hw->board_prod, RTL_NUMBER_OF(hw->board_prod));
  read_hw_reg_text(
    key, L"BaseBoardVersion", hw->board_ver, RTL_NUMBER_OF(hw->board_ver));
  read_hw_reg_text(
    key, L"BaseBoardSerialNumber", hw->board_ser,
    RTL_NUMBER_OF(hw->board_ser));
  read_hw_reg_text(
    key, L"BIOSVendor", hw->bios_vendor, RTL_NUMBER_OF(hw->bios_vendor));
  read_hw_reg_text(
    key, L"BIOSVersion", hw->bios_ver, RTL_NUMBER_OF(hw->bios_ver));
  read_hw_reg_text(
    key, L"BIOSReleaseDate", hw->bios_date, RTL_NUMBER_OF(hw->bios_date));
  DWORD dw = 0;
  if (read_hw_reg_dword(key, L"BiosMajorRelease", &dw)) {
    hw->bios_maj = dw;
  }
  if (read_hw_reg_dword(key, L"BiosMinorRelease", &dw)) {
    hw->bios_min = dw;
  }
  if (read_hw_reg_dword(key, L"ECFirmwareMajorRelease", &dw)) {
    hw->ec_maj = dw;
  }
  if (read_hw_reg_dword(key, L"ECFirmwareMinorRelease", &dw)) {
    hw->ec_min = dw;
  }
  if (read_hw_reg_dword(key, L"EnclosureType", &dw)) {
    hw->enclosure = dw;
  }
  if (key)
    RegCloseKey(key);

  SMB_RAW smb;
  if (rsmb_load(&smb)) {
    hw->smbios_maj = smb.Major;
    hw->smbios_min = smb.Minor;
    const BYTE *p = smb.Buf;
    const BYTE *end = smb.Buf + smb.Len;
    const BYTE *strings, *str_end;
    while (p < end) {
      const BYTE *next = rsmb_next(p, end, &strings, &str_end);
      if (!next) {
        break;
      }
      if (p[0] == 0 && p[1] >= 9) {
        if (!hw->bios_vendor[0]) {
          rsmb_wstr(
            strings, str_end, p[4], hw->bios_vendor,
            RTL_NUMBER_OF(hw->bios_vendor));
        }
        if (!hw->bios_ver[0]) {
          rsmb_wstr(
            strings, str_end, p[5], hw->bios_ver, RTL_NUMBER_OF(hw->bios_ver));
        }
        if (!hw->bios_date[0]) {
          rsmb_wstr(
            strings, str_end, p[8], hw->bios_date,
            RTL_NUMBER_OF(hw->bios_date));
        }
        if (p[1] >= 24) {
          if (!hw->bios_maj && p[20] != 0xFF) {
            hw->bios_maj = p[20];
          }
          if (!hw->bios_min && p[21] != 0xFF) {
            hw->bios_min = p[21];
          }
          if (!hw->ec_maj && p[22] != 0xFF) {
            hw->ec_maj = p[22];
          }
          if (!hw->ec_min && p[23] != 0xFF) {
            hw->ec_min = p[23];
          }
        }
      }
      else if (p[0] == 1 && p[1] >= 24) {
        if (!hw->sys_mfr[0]) {
          rsmb_wstr(
            strings, str_end, p[4], hw->sys_mfr, RTL_NUMBER_OF(hw->sys_mfr));
        }
        if (!hw->sys_prod[0]) {
          rsmb_wstr(
            strings, str_end, p[5], hw->sys_prod, RTL_NUMBER_OF(hw->sys_prod));
        }
        if (!hw->sys_ver[0]) {
          rsmb_wstr(
            strings, str_end, p[6], hw->sys_ver, RTL_NUMBER_OF(hw->sys_ver));
        }
        if (!hw->sys_ser[0]) {
          rsmb_wstr(
            strings, str_end, p[7], hw->sys_ser, RTL_NUMBER_OF(hw->sys_ser));
        }
        if (!hw->sys_uuid[0]) {
          const BYTE *u = p + 8;
          _snwprintf(
            hw->sys_uuid, RTL_NUMBER_OF(hw->sys_uuid) - 1,
            L"%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-"
            L"%02X%02X%02X%02X%02X%02X",
            u[3], u[2], u[1], u[0], u[5], u[4], u[7], u[6], u[8], u[9], u[10],
            u[11], u[12], u[13], u[14], u[15]);
        }
        if (p[1] >= 27) {
          if (!hw->sys_sku[0]) {
            rsmb_wstr(
              strings, str_end, p[25], hw->sys_sku, RTL_NUMBER_OF(hw->sys_sku));
          }
          if (!hw->sys_fam[0]) {
            rsmb_wstr(
              strings, str_end, p[26], hw->sys_fam, RTL_NUMBER_OF(hw->sys_fam));
          }
        }
      }
      else if (p[0] == 2 && p[1] >= 8) {
        if (!hw->board_mfr[0]) {
          rsmb_wstr(
            strings, str_end, p[4], hw->board_mfr,
            RTL_NUMBER_OF(hw->board_mfr));
        }
        if (!hw->board_prod[0]) {
          rsmb_wstr(
            strings, str_end, p[5], hw->board_prod,
            RTL_NUMBER_OF(hw->board_prod));
        }
        if (!hw->board_ver[0]) {
          rsmb_wstr(
            strings, str_end, p[6], hw->board_ver,
            RTL_NUMBER_OF(hw->board_ver));
        }
        if (!hw->board_ser[0]) {
          rsmb_wstr(
            strings, str_end, p[7], hw->board_ser,
            RTL_NUMBER_OF(hw->board_ser));
        }
      }
      else if (p[0] == 3 && p[1] >= 9) {
        if (!hw->enc_mfr[0]) {
          rsmb_wstr(
            strings, str_end, p[4], hw->enc_mfr, RTL_NUMBER_OF(hw->enc_mfr));
        }
        if (!hw->enclosure) {
          hw->enclosure = p[5] & 0x7Fu;
        }
        if (!hw->enc_ver[0]) {
          rsmb_wstr(
            strings, str_end, p[6], hw->enc_ver, RTL_NUMBER_OF(hw->enc_ver));
        }
        if (!hw->enc_ser[0]) {
          rsmb_wstr(
            strings, str_end, p[7], hw->enc_ser, RTL_NUMBER_OF(hw->enc_ser));
        }
        if (!hw->enc_asset[0]) {
          rsmb_wstr(
            strings, str_end, p[8], hw->enc_asset,
            RTL_NUMBER_OF(hw->enc_asset));
        }
      }
      else if (p[0] == 127) {
        break;
      }
      p = next;
    }
    rsmb_free(&smb);
  }
}

static void load_hw_info(HW_INFO *hw)
{
  static HW_INFO cached;
  static BOOL ready;
  if (!ready) {
    load_hw_info_uncached(&cached);
    ready = TRUE;
  }
  *hw = cached;
}

static ULONG count_processor_packages_uncached(void)
{
  DWORD len = 0;
  GetLogicalProcessorInformationEx(RelationProcessorPackage, nullptr, &len);
  if (!len) {
    return 1;
  }
  BYTE *buf = wb_alloc(len);
  if (!buf) {
    return 1;
  }
  ULONG packages = 0;
  if (GetLogicalProcessorInformationEx(
        RelationProcessorPackage,
        (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf, &len)) {
    for (DWORD off = 0; off + 8 <= len;) {
      SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *e =
        (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(buf + off);
      if (!e->Size) {
        break;
      }
      if (e->Relationship == RelationProcessorPackage) {
        packages++;
      }
      off += e->Size;
    }
  }
  wb_free(buf);
  return packages ? packages : 1;
}

static ULONG count_processor_packages(void)
{
  static ULONG cached;
  static BOOL ready;
  if (!ready) {
    cached = count_processor_packages_uncached();
    ready = TRUE;
  }
  return cached;
}

static BOOL computer_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  WObj *o = wo_spawn(c);
  SYSTEM_INFO si;
  GetNativeSystemInfo(&si);
  MEMORYSTATUSEX memory;
  memory.dwLength = sizeof(memory);
  GlobalMemoryStatusEx(&memory);
  WCHAR user[256], name[MAX_COMPUTERNAME_LENGTH + 1];
  DWORD size = RTL_NUMBER_OF(user) - 1;
  if (!GetUserNameW(user, &size)) {
    wcscpy(user, L"user");
  }
  const WCHAR *machine = computer_name();
  wcscpy(name, machine);
  WCHAR *full = wb_format(L"%s\\%s", machine, user);

  HW_INFO hw;
  load_hw_info(&hw);

  ULONG enc = hw.enclosure;
  ULONG pc_type = 1;
  ULONG pc_type_ex = 1;
  if (enc == 8 || enc == 9 || enc == 10 || enc == 11 || enc == 14) {
    pc_type = 2;
    pc_type_ex = 2;
  }
  else if (enc == 30 || enc == 31 || enc == 32) {
    pc_type = 2;
    pc_type_ex = 8;
  }
  else if (enc == 6 || enc == 7) {
    pc_type = 3;
    pc_type_ex = 3;
  }
  else if (enc == 17 || enc == 23 || enc == 28) {
    pc_type = 4;
    pc_type_ex = 4;
  }

  TIME_ZONE_INFORMATION tzi = {};
  DWORD tz_state = GetTimeZoneInformation(&tzi);
  const WCHAR *sys_type = L"X86-based PC";
  if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64) {
    sys_type = L"x64-based PC";
  }
  else if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64) {
    sys_type = L"ARM64-based PC";
  }

  BOOL hv_present = FALSE;
  SYSTEM_HYPERVISOR_QUERY_INFORMATION hv_info = {};
  ULONG hv_ret = 0;
  if (NtQuerySystemInformation(
        (SYSTEM_INFORMATION_CLASS)91, &hv_info, sizeof(hv_info),
        &hv_ret) == 0) {
    hv_present = hv_info.HypervisorPresent != 0;
  }
#if defined(__x86_64__) || defined(__i386__)
  if (!hv_present) {
    unsigned int leaf1[4] = {};
    __asm__ volatile(
      "cpuid"
      : "=a"(leaf1[0]), "=b"(leaf1[1]), "=c"(leaf1[2]), "=d"(leaf1[3])
      : "a"(1), "c"(0));
    hv_present = (leaf1[2] >> 31) != 0;
  }
#endif

  put_str(o, L"Name", name);
  put_str(o, L"Caption", name);
  put_str(o, L"Description", L"AT/AT COMPATIBLE");
  put_str(o, L"CreationClassName", L"Win32_ComputerSystem");
  put_str(o, L"DNSHostName", name);
  put_str(o, L"Domain", L"WORKGROUP");
  put_str(o, L"Workgroup", L"WORKGROUP");
  put_bool(o, L"PartOfDomain", FALSE);
  put_uint(o, L"DomainRole", 0);
  put_str(o, L"Manufacturer", hw.sys_mfr);
  put_str(o, L"Model", hw.sys_prod);
  if (hw.sys_fam[0]) {
    put_str(o, L"SystemFamily", hw.sys_fam);
  }
  if (hw.sys_sku[0]) {
    put_str(o, L"SystemSKUNumber", hw.sys_sku);
  }
  put_str(o, L"UserName", full);
  put_str(o, L"SystemType", sys_type);
  put_str(o, L"Status", L"OK");
  put_str(o, L"BootupState", L"Normal boot");
  put_str(o, L"NameFormat", L"Win32");
  put_uint(o, L"NumberOfProcessors", count_processor_packages());
  put_uint(o, L"NumberOfLogicalProcessors", si.dwNumberOfProcessors);
  put_uint(o, L"TotalPhysicalMemory", memory.ullTotalPhys);
  put_bool(o, L"HypervisorPresent", hv_present);
  put_uint(o, L"PCSystemType", pc_type);
  put_uint(o, L"PCSystemTypeEx", pc_type_ex);
  put_uint(o, L"AdminPasswordStatus", 3);
  put_uint(o, L"KeyboardPasswordStatus", 3);
  put_uint(o, L"PowerOnPasswordStatus", 3);
  put_uint(o, L"FrontPanelResetStatus", 3);
  put_uint(o, L"ChassisBootupState", 3);
  put_uint(o, L"ThermalState", 3);
  put_uint(o, L"PowerState", 0);
  put_bool(o, L"AutomaticManagedPagefile", TRUE);
  put_bool(o, L"AutomaticResetBootOption", TRUE);
  put_bool(o, L"NetworkServerModeEnabled", TRUE);
  put_bool(o, L"InfraredSupported", FALSE);
  put_bool(o, L"DaylightInEffect", tz_state == TIME_ZONE_ID_DAYLIGHT);
  put_bool(o, L"EnableDaylightSavingsTime", TRUE);
  put_int(o, L"CurrentTimeZone", time_bias());
  BOOL more = wq_emit_owned(emit, context, &o);
  wo_free(o);
  wb_free(full);
  return more;
}

typedef struct CPU_PERF_SAMPLE {
  LARGE_INTEGER IdleTime;
  LARGE_INTEGER KernelTime;
  LARGE_INTEGER UserTime;
  LARGE_INTEGER DpcTime;
  LARGE_INTEGER InterruptTime;
  ULONG InterruptCount;
} CPU_PERF_SAMPLE;

static ULONG popcount_uptr(ULONG_PTR mask)
{
  ULONG n = 0;
  while (mask) {
    n += (ULONG)(mask & 1u);
    mask >>= 1;
  }
  return n;
}

static ULONG first_bit_uptr(ULONG_PTR mask)
{
  ULONG i = 0;
  while (mask && !(mask & 1u)) {
    mask >>= 1;
    i++;
  }
  return i;
}

static ULONG compute_pkg_load(ULONG_PTR mask, ULONG total_cpus)
{
  if (!total_cpus) {
    return 0;
  }
  ULONG count = total_cpus > 256 ? 256 : total_cpus;
  ULONG bytes = count * (ULONG)sizeof(CPU_PERF_SAMPLE);
  CPU_PERF_SAMPLE *cur = wb_alloc(bytes);
  if (!cur) {
    return 0;
  }
  ULONG ret = 0;
  if (NtQuerySystemInformation(
        SystemProcessorPerformanceInformation, cur, bytes, &ret) != 0) {
    wb_free(cur);
    return 0;
  }
  static CPU_PERF_SAMPLE prev[256];
  static ULONG prev_count;
  ULONGLONG total = 0;
  ULONGLONG busy = 0;
  ULONG n = ret / (ULONG)sizeof(CPU_PERF_SAMPLE);
  if (n > count) {
    n = count;
  }
  for (ULONG i = 0; i < n; i++) {
    if (mask && i < sizeof(ULONG_PTR) * 8 && !(mask & ((ULONG_PTR)1 << i))) {
      continue;
    }
    ULONGLONG idle = (ULONGLONG)cur[i].IdleTime.QuadPart;
    ULONGLONG kern = (ULONGLONG)cur[i].KernelTime.QuadPart;
    ULONGLONG user = (ULONGLONG)cur[i].UserTime.QuadPart;
    if (i < prev_count) {
      ULONGLONG di = idle >= (ULONGLONG)prev[i].IdleTime.QuadPart
        ? idle - (ULONGLONG)prev[i].IdleTime.QuadPart
        : 0;
      ULONGLONG dk = kern >= (ULONGLONG)prev[i].KernelTime.QuadPart
        ? kern - (ULONGLONG)prev[i].KernelTime.QuadPart
        : 0;
      ULONGLONG du = user >= (ULONGLONG)prev[i].UserTime.QuadPart
        ? user - (ULONGLONG)prev[i].UserTime.QuadPart
        : 0;
      if (dk + du > 0) {
        total += dk + du;
        busy += (dk > di ? dk - di : 0) + du;
        continue;
      }
    }
    total += kern + user;
    busy += (kern > idle ? kern - idle : 0) + user;
  }
  memcpy(prev, cur, n * sizeof(CPU_PERF_SAMPLE));
  prev_count = n;
  wb_free(cur);
  if (!total) {
    return 0;
  }
  ULONG pct = (ULONG)((busy * 100ull) / total);
  return pct > 100 ? 100 : pct;
}

typedef struct SMB_CPU_INFO {
  WCHAR socket[64];
  WCHAR proc_id[24];
  ULONG family;
  ULONG max_mhz;
  ULONG cur_mhz;
} SMB_CPU_INFO;

static void load_smbios_cpu_uncached(ULONG pkg_idx, SMB_CPU_INFO *out)
{
  memset(out, 0, sizeof(*out));
  out->family = 2;
  SMB_RAW smb;
  if (!rsmb_load(&smb)) {
    return;
  }
  const BYTE *p = smb.Buf;
  const BYTE *end = smb.Buf + smb.Len;
  const BYTE *strings, *str_end;
  ULONG seen = 0;
  while (p < end) {
    const BYTE *next = rsmb_next(p, end, &strings, &str_end);
    if (!next) {
      break;
    }
    if (p[0] == 4 && p[1] >= 26) {
      BOOL populated = (p[24] & 0x40u) != 0 || p[24] == 0;
      if (populated) {
        if (seen == pkg_idx) {
          rsmb_wstr(
            strings, str_end, p[4], out->socket, RTL_NUMBER_OF(out->socket));
          if (p[6] == 0xFE && p[1] >= 42) {
            out->family = *(const USHORT *)(p + 40);
          }
          else if (p[6]) {
            out->family = p[6];
          }
          out->max_mhz = *(const USHORT *)(p + 20);
          out->cur_mhz = *(const USHORT *)(p + 22);
          ULONG id_lo = *(const ULONG *)(p + 8);
          ULONG id_hi = *(const ULONG *)(p + 12);
          if (id_lo || id_hi) {
            _snwprintf(
              out->proc_id, RTL_NUMBER_OF(out->proc_id) - 1, L"%08X%08X",
              id_hi, id_lo);
          }
          break;
        }
        seen++;
      }
    }
    if (p[0] == 127) {
      break;
    }
    p = next;
  }
  rsmb_free(&smb);
}

static void load_smbios_cpu(ULONG pkg_idx, SMB_CPU_INFO *out)
{
  static SMB_CPU_INFO cached[32];
  static BOOL ready[32];
  if (pkg_idx < RTL_NUMBER_OF(cached)) {
    if (!ready[pkg_idx]) {
      load_smbios_cpu_uncached(pkg_idx, &cached[pkg_idx]);
      ready[pkg_idx] = TRUE;
    }
    *out = cached[pkg_idx];
    return;
  }
  load_smbios_cpu_uncached(pkg_idx, out);
}

static BOOL processor_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  SYSTEM_INFO si;
  GetNativeSystemInfo(&si);

  static BYTE *cached_topo;
  static DWORD cached_topo_len;
  static BOOL topo_ready;
  if (!topo_ready) {
    topo_ready = TRUE;
    DWORD topo_len = 0;
    GetLogicalProcessorInformationEx(RelationAll, nullptr, &topo_len);
    if (topo_len) {
      cached_topo = wb_alloc(topo_len);
      cached_topo_len = topo_len;
      if (cached_topo && !GetLogicalProcessorInformationEx(
            RelationAll,
            (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)cached_topo,
            &cached_topo_len)) {
        wb_free(cached_topo);
        cached_topo = nullptr;
        cached_topo_len = 0;
      }
    }
  }
  BYTE *topo = cached_topo;
  DWORD topo_len = cached_topo_len;

  ULONG_PTR pkg_masks[32] = {};
  USHORT pkg_groups[32] = {};
  ULONG pkg_count = 0;
  if (topo) {
    for (DWORD off = 0; off + 8 <= topo_len;) {
      SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *e =
        (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(topo + off);
      if (!e->Size) {
        break;
      }
      if (e->Relationship == RelationProcessorPackage &&
          pkg_count < RTL_NUMBER_OF(pkg_masks)) {
        pkg_masks[pkg_count] = e->Processor.GroupMask[0].Mask;
        pkg_groups[pkg_count] = e->Processor.GroupMask[0].Group;
        pkg_count++;
      }
      off += e->Size;
    }
  }
  if (!pkg_count) {
    pkg_count = 1;
    pkg_masks[0] = 0;
    pkg_groups[0] = 0;
  }

  USHORT arch = 0;
  USHORT width = 32;
  if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64) {
    arch = 9;
    width = 64;
  }
  else if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64) {
    arch = 12;
    width = 64;
  }
  else if (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM) {
    arch = 5;
    width = 32;
  }

  BOOL vm_ext = IsProcessorFeaturePresent(21);
  WCHAR cpuid_str[24] = {};
#if defined(__x86_64__) || defined(__i386__)
  unsigned int l1[4] = {};
  unsigned int ext0[4] = {};
  unsigned int ext1[4] = {};
  __asm__ volatile(
    "cpuid"
    : "=a"(l1[0]), "=b"(l1[1]), "=c"(l1[2]), "=d"(l1[3])
    : "a"(1), "c"(0));
  _snwprintf(cpuid_str, RTL_NUMBER_OF(cpuid_str) - 1, L"%08X%08X",
             l1[3], l1[0]);
  vm_ext = ((l1[2] >> 5) & 1u) != 0;
  __asm__ volatile(
    "cpuid"
    : "=a"(ext0[0]), "=b"(ext0[1]), "=c"(ext0[2]), "=d"(ext0[3])
    : "a"(0x80000000u), "c"(0));
  if (ext0[0] >= 0x80000001u) {
    __asm__ volatile(
      "cpuid"
      : "=a"(ext1[0]), "=b"(ext1[1]), "=c"(ext1[2]), "=d"(ext1[3])
      : "a"(0x80000001u), "c"(0));
    if ((ext1[2] >> 2) & 1u) {
      vm_ext = TRUE;
    }
  }
#endif

  BOOL more = TRUE;
  for (ULONG pkg = 0; pkg < pkg_count && more; pkg++) {
    ULONG_PTR pmask = pkg_masks[pkg];
    USHORT pgroup = pkg_groups[pkg];
    ULONG logical = pmask ? popcount_uptr(pmask) : si.dwNumberOfProcessors;
    ULONG first_lp = pmask ? first_bit_uptr(pmask) : 0;
    ULONG cores = 0, l2_kb = 0, l3_kb = 0;
    if (topo) {
      for (DWORD off = 0; off + 8 <= topo_len;) {
        SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *e =
          (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(topo + off);
        if (!e->Size) {
          break;
        }
        if (e->Relationship == RelationProcessorCore) {
          if (!pmask || (e->Processor.GroupMask[0].Group == pgroup &&
                         (e->Processor.GroupMask[0].Mask & pmask))) {
            cores++;
          }
        }
        else if (e->Relationship == RelationCache) {
          if (!pmask || (e->Cache.GroupMask.Group == pgroup &&
                         (e->Cache.GroupMask.Mask & pmask))) {
            if (e->Cache.Level == 2) {
              l2_kb += e->Cache.CacheSize / 1024;
            }
            else if (e->Cache.Level == 3) {
              l3_kb += e->Cache.CacheSize / 1024;
            }
          }
        }
        off += e->Size;
      }
    }
    if (!cores) {
      cores = logical ? logical : si.dwNumberOfProcessors;
    }
    if (!logical) {
      logical = cores;
    }

    static WCHAR *cached_name[32];
    static WCHAR *cached_vendor[32];
    static WCHAR *cached_identifier[32];
    static DWORD cached_mhz[32];
    static BOOL reg_ready[32];
    WCHAR *name = nullptr;
    WCHAR *vendor = nullptr;
    WCHAR *identifier = nullptr;
    DWORD mhz = 0;
    if (pkg < RTL_NUMBER_OF(reg_ready) && reg_ready[pkg]) {
      name = cached_name[pkg];
      vendor = cached_vendor[pkg];
      identifier = cached_identifier[pkg];
      mhz = cached_mhz[pkg];
    }
    else {
      WCHAR key[80];
      _snwprintf(
        key, RTL_NUMBER_OF(key) - 1,
        L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\%lu",
        (unsigned long)first_lp);
      key[RTL_NUMBER_OF(key) - 1] = 0;
      name = registry_text(
        HKEY_LOCAL_MACHINE, key, L"ProcessorNameString");
      if (!name) {
        name = registry_text(
          HKEY_LOCAL_MACHINE,
          L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
          L"ProcessorNameString");
      }
      vendor = registry_text(HKEY_LOCAL_MACHINE, key, L"VendorIdentifier");
      if (!vendor) {
        vendor = registry_text(
          HKEY_LOCAL_MACHINE,
          L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
          L"VendorIdentifier");
      }
      identifier = registry_text(HKEY_LOCAL_MACHINE, key, L"Identifier");
      if (!identifier) {
        identifier = registry_text(
          HKEY_LOCAL_MACHINE,
          L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
          L"Identifier");
      }
      if (!registry_dword(HKEY_LOCAL_MACHINE, key, L"~MHz", &mhz)) {
        registry_dword(
          HKEY_LOCAL_MACHINE,
          L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"~MHz",
          &mhz);
      }
      if (pkg < RTL_NUMBER_OF(reg_ready)) {
        cached_name[pkg] = name;
        cached_vendor[pkg] = vendor;
        cached_identifier[pkg] = identifier;
        cached_mhz[pkg] = mhz;
        reg_ready[pkg] = TRUE;
      }
    }

    SMB_CPU_INFO smb_cpu;
    load_smbios_cpu(pkg, &smb_cpu);
    ULONG cur_mhz = mhz ? mhz
      : (smb_cpu.cur_mhz ? smb_cpu.cur_mhz : smb_cpu.max_mhz);
    ULONG max_mhz = smb_cpu.max_mhz > cur_mhz ? smb_cpu.max_mhz : cur_mhz;

    WCHAR dev_id[16];
    _snwprintf(dev_id, RTL_NUMBER_OF(dev_id) - 1, L"CPU%lu",
               (unsigned long)pkg);
    dev_id[RTL_NUMBER_OF(dev_id) - 1] = 0;

    WCHAR sock_def[24];
    _snwprintf(sock_def, RTL_NUMBER_OF(sock_def) - 1, L"CPU %lu",
               (unsigned long)pkg);
    sock_def[RTL_NUMBER_OF(sock_def) - 1] = 0;

    WCHAR stepping[16] = {};
    const WCHAR *st_pos = identifier
      ? wcsstr(identifier, L"Stepping ")
      : nullptr;
    if (st_pos) {
      st_pos += 9;
      ULONG k = 0;
      while (st_pos[k] >= L'0' && st_pos[k] <= L'9' &&
             k + 1 < RTL_NUMBER_OF(stepping)) {
        stepping[k] = st_pos[k];
        k++;
      }
      stepping[k] = 0;
    }
    if (!stepping[0]) {
      _snwprintf(
        stepping, RTL_NUMBER_OF(stepping) - 1, L"%u",
        (unsigned)(si.wProcessorRevision & 0xFFu));
    }

    WCHAR ver_str[48] = {};
    if (arch == 12 || arch == 5) {
      _snwprintf(
        ver_str, RTL_NUMBER_OF(ver_str) - 1, L"Revision %u",
        (unsigned)si.wProcessorRevision);
    }
    else {
      _snwprintf(
        ver_str, RTL_NUMBER_OF(ver_str) - 1, L"Model %u, Stepping %u",
        (unsigned)((si.wProcessorRevision >> 8) & 0xFFu),
        (unsigned)(si.wProcessorRevision & 0xFFu));
    }

    WObj *o = wo_spawn(c);
    put_str(o, L"DeviceID", dev_id);
    put_str(o, L"Name", name ? name : L"");
    put_str(o, L"Caption", identifier ? identifier : L"");
    put_str(o, L"Description", identifier ? identifier : L"");
    put_str(o, L"Manufacturer", vendor ? vendor : L"");
    put_str(o, L"SocketDesignation",
            smb_cpu.socket[0] ? smb_cpu.socket : sock_def);
    if (cpuid_str[0]) {
      put_str(o, L"ProcessorId", cpuid_str);
    }
    else if (smb_cpu.proc_id[0]) {
      put_str(o, L"ProcessorId", smb_cpu.proc_id);
    }
    put_str(o, L"Role", L"CPU");
    put_str(o, L"Stepping", stepping);
    put_str(o, L"Version", ver_str);
    put_str(o, L"Status", L"OK");
    put_str(o, L"SystemName", computer_name());
    put_str(o, L"SystemCreationClassName", L"Win32_ComputerSystem");
    put_str(o, L"CreationClassName", L"Win32_Processor");
    put_uint(o, L"MaxClockSpeed", max_mhz);
    put_uint(o, L"CurrentClockSpeed", cur_mhz);
    put_uint(o, L"NumberOfCores", cores);
    put_uint(o, L"NumberOfEnabledCore", cores);
    put_uint(o, L"NumberOfLogicalProcessors", logical);
    put_uint(o, L"ThreadCount", logical);
    put_uint(o, L"L2CacheSize", l2_kb);
    put_uint(o, L"L3CacheSize", l3_kb);
    put_uint(o, L"AddressWidth", width);
    put_uint(o, L"DataWidth", width);
    put_uint(o, L"Architecture", arch);
    put_uint(o, L"Family", smb_cpu.family);
    put_uint(o, L"Level", si.wProcessorLevel);
    put_uint(o, L"Revision", si.wProcessorRevision);
    put_uint(o, L"ProcessorType", 3);
    put_uint(o, L"CpuStatus", 1);
    put_uint(o, L"Availability", 3);
    put_uint(
      o, L"LoadPercentage", compute_pkg_load(pmask, si.dwNumberOfProcessors));
    put_bool(o, L"VirtualizationFirmwareEnabled", IsProcessorFeaturePresent(21));
    put_bool(
      o, L"SecondLevelAddressTranslationExtensions",
      IsProcessorFeaturePresent(20));
    put_bool(o, L"VMMonitorModeExtensions", vm_ext);
    more = wq_emit_owned(emit, context, &o);
    wo_free(o);
    if (pkg >= RTL_NUMBER_OF(reg_ready)) {
      wb_free(name);
      wb_free(vendor);
      wb_free(identifier);
    }
  }
  return more;
}

/* ------------------------------------------------------------------ Win32_PhysicalMemory */

static BOOL memory_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
    ULONG emitted = 0;
    SMB_RAW smb;
    if (rsmb_load(&smb)) {
        const BYTE *p = smb.Buf, *end = smb.Buf + smb.Len, *strings, *str_end;
        while (p < end) {
            const BYTE *next = rsmb_next(p, end, &strings, &str_end);
            if (!next)
                break;
            if (p[0] == 17 && p[1] >= 21) {
                USHORT raw_sz = *(const USHORT *)(p + 12);
                ULONGLONG cap = 0;
                if (raw_sz == 0x7FFF && p[1] >= 32)
                    cap = (ULONGLONG)(*(const ULONG *)(p + 28) & 0x7FFFFFFFu) * 1024ull * 1024ull;
                else if (raw_sz && raw_sz != 0xFFFF)
                    cap = (raw_sz & 0x8000u) ? (ULONGLONG)(raw_sz & 0x7FFFu) * 1024ull
                                             : (ULONGLONG)raw_sz * 1024ull * 1024ull;
                if (cap) {
                    WObj *o = wo_spawn(c);
                    WCHAR tag[32], devloc[64] = {}, bank[64] = {}, mfr[64] = {}, ser[64] = {}, part[64] = {};
                    _snwprintf(tag, RTL_NUMBER_OF(tag) - 1, L"Physical Memory %lu", (unsigned long)emitted);
                    rsmb_wstr(strings, str_end, p[16], devloc, RTL_NUMBER_OF(devloc));
                    rsmb_wstr(strings, str_end, p[17], bank, RTL_NUMBER_OF(bank));
                    if (p[1] >= 27) {
                        rsmb_wstr(strings, str_end, p[23], mfr, RTL_NUMBER_OF(mfr));
                        rsmb_wstr(strings, str_end, p[24], ser, RTL_NUMBER_OF(ser));
                        rsmb_wstr(strings, str_end, p[26], part, RTL_NUMBER_OF(part));
                    }
                    ULONG speed = p[1] >= 23 ? *(const USHORT *)(p + 21) : 0;
                    ULONG cfg_speed = p[1] >= 34 ? *(const USHORT *)(p + 32) : speed;
                    put_str(o, L"Tag", tag);
                    put_str(o, L"Name", L"Physical Memory");
                    put_str(o, L"Caption", L"Physical Memory");
                    put_str(o, L"Description", L"Physical Memory");
                    put_str(o, L"BankLabel", bank[0] ? bank : nullptr);
                    put_str(o, L"DeviceLocator", devloc[0] ? devloc : nullptr);
                    put_str(o, L"Manufacturer", mfr[0] ? mfr : nullptr);
                    put_str(o, L"SerialNumber", ser[0] ? ser : nullptr);
                    put_str(o, L"PartNumber", part[0] ? part : nullptr);
                    put_str(o, L"CreationClassName", L"Win32_PhysicalMemory");
                    put_uint(o, L"Capacity", cap);
                    put_uint(o, L"FormFactor", p[14]);
                    put_uint(o, L"MemoryType", p[18]);
                    put_uint(o, L"SMBIOSMemoryType", p[18]);
                    put_uint(o, L"TypeDetail", *(const USHORT *)(p + 19));
                    put_uint(o, L"TotalWidth", *(const USHORT *)(p + 8));
                    put_uint(o, L"DataWidth", *(const USHORT *)(p + 10));
                    put_uint(o, L"Speed", speed);
                    put_uint(o, L"ConfiguredClockSpeed", cfg_speed ? cfg_speed : speed);
                    BOOL more = emit(context, o);
                    wo_free(o);
                    emitted++;
                    if (!more) {
                        rsmb_free(&smb);
                        return FALSE;
                    }
                }
            }
            if (p[0] == 127)
                break;
            p = next;
        }
        rsmb_free(&smb);
    }
  if (emitted) {
    return TRUE;
  }
  WObj *o = wo_spawn(c);
  MEMORYSTATUSEX memory;
  memory.dwLength = sizeof(memory);
  GlobalMemoryStatusEx(&memory);
  ULONGLONG capacity = (memory.ullTotalPhys + 0xFFFFF) & ~0xFFFFFULL;
  put_str(o, L"Tag", L"Physical Memory 0");
  put_str(o, L"Name", L"Physical Memory");
  put_str(o, L"Caption", L"Physical Memory");
  put_str(o, L"Description", L"Physical Memory");
  put_str(o, L"CreationClassName", L"Win32_PhysicalMemory");
  put_uint(o, L"Capacity", capacity);
  put_uint(o, L"FormFactor", 0);
  put_uint(o, L"MemoryType", 0);
  put_uint(o, L"TypeDetail", 0);
  BOOL more = emit(context, o);
  wo_free(o);
  return more;
}

/* ------------------------------------------------------------------ Win32_Battery */

static BOOL battery_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
    struct {
        BOOLEAN AcOnLine;
        BOOLEAN BatteryPresent;
        BOOLEAN Charging;
        BOOLEAN Discharging;
        BOOLEAN Spare1[3];
        UCHAR Tag;
        ULONG MaxCapacity;
        ULONG RemainingCapacity;
        ULONG Rate;
        ULONG EstimatedTime;
        ULONG DefaultAlert1;
        ULONG DefaultAlert2;
    } bs = {};
    typedef NTSTATUS (NTAPI *PFN_NT_POWER_INFO)(
    ULONG, PVOID, ULONG, PVOID, ULONG);
    PFN_NT_POWER_INFO power_info = (PFN_NT_POWER_INFO)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"),
                                                                             "NtPowerInformation");
    if (power_info) {
        if (power_info(5 /* SystemBatteryState */, nullptr, 0, &bs, sizeof(bs)) != 0 || !bs.BatteryPresent)
            return TRUE;
    } else {
        SYSTEM_POWER_STATUS sps = {};
        if (!GetSystemPowerStatus(&sps) || (sps.BatteryFlag & 128))
            return TRUE;
        bs.AcOnLine = sps.ACLineStatus == 1;
        bs.BatteryPresent = TRUE;
        bs.Charging = (sps.BatteryFlag & 8) != 0;
        bs.MaxCapacity = 100;
        bs.RemainingCapacity = sps.BatteryLifePercent <= 100 ? sps.BatteryLifePercent : 100;
    }
    ULONG pct = bs.MaxCapacity ? (ULONG)((ULONGLONG)bs.RemainingCapacity * 100ull / bs.MaxCapacity) : 100;
    if (pct > 100)
        pct = 100;
    WObj *o = wo_spawn(c);
    put_str(o, L"DeviceID", L"Battery 0");
    put_str(o, L"Name", L"Battery 0");
    put_str(o, L"Caption", L"Internal Battery");
    put_str(o, L"Description", L"Internal Battery");
    put_str(o, L"Status", L"OK");
    put_str(o, L"SystemName", computer_name());
    put_str(o, L"CreationClassName", L"Win32_Battery");
    put_str(o, L"SystemCreationClassName", L"Win32_ComputerSystem");
    put_uint(o, L"BatteryStatus", bs.Charging ? 6 : bs.AcOnLine ? 2 : 1);
    put_uint(o, L"Chemistry", 6);
    put_uint(o, L"DesignCapacity", bs.MaxCapacity);
    put_uint(o, L"EstimatedChargeRemaining", pct);
    put_uint(o, L"EstimatedRunTime", bs.EstimatedTime == 0xFFFFFFFFu ? 71582788u : bs.EstimatedTime / 60u);
    put_bool(o, L"PowerOnline", bs.AcOnLine != 0);
    put_uint(o, L"TimeOnBattery", 0);
    put_uint(o, L"TimeToFullCharge", 0);
    BOOL more = emit(context, o);
    wo_free(o);
    return more;
}

/* ------------------------------------------------------------------ Win32_LogicalDisk */

static BOOL disk_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
    DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26; i++) {
        if (!(drives & (1u << i)))
            continue;
        WCHAR id[3] = {(WCHAR)('A' + i), ':', 0};
        WCHAR root[4] = {(WCHAR)('A' + i), ':', '\\', 0};
        UINT type = GetDriveTypeW(root);
        WObj *o = wo_spawn(c);
        static const WCHAR *const KINDS[] = {L"Unknown",       L"No Root Directory", L"Removable Disk", L"Local Disk",
                                             L"Network Connection", L"CD-ROM Disk",    L"RAM Disk"};
        put_str(o, L"DeviceID", id);
        put_str(o, L"Name", id);
        put_str(o, L"Caption", id);
        put_str(o, L"Description", KINDS[type < RTL_NUMBER_OF(KINDS) ? type : 0]);
        put_str(o, L"SystemName", computer_name());
        put_str(o, L"CreationClassName", L"Win32_LogicalDisk");
        put_str(o, L"SystemCreationClassName", L"Win32_ComputerSystem");
        put_uint(o, L"DriveType", type);
        put_uint(o, L"MediaType", type == DRIVE_FIXED ? 12 : type == DRIVE_REMOVABLE ? 11 : 0);
        WCHAR label[MAX_PATH + 1] = L"", fs[MAX_PATH + 1] = L"";
        DWORD serial = 0, maxlen = 0, flags = 0;
        if (GetVolumeInformationW(root, label, RTL_NUMBER_OF(label), &serial, &maxlen, &flags, fs, RTL_NUMBER_OF(fs))) {
            put_str(o, L"VolumeName", label);
            put_str(o, L"FileSystem", fs);
            WCHAR text[16];
            _snwprintf(text, RTL_NUMBER_OF(text), L"%08X", serial);
            put_str(o, L"VolumeSerialNumber", text);
            put_uint(o, L"MaximumComponentLength", maxlen);
            put_bool(o, L"Compressed", FALSE);
            put_bool(o, L"SupportsFileBasedCompression", (flags & FILE_FILE_COMPRESSION) != 0);
            put_bool(o, L"SupportsDiskQuotas", (flags & 0x20) != 0);
            put_bool(o, L"QuotasDisabled", TRUE);
            put_uint(o, L"Access", 0);
            ULARGE_INTEGER free_bytes, total, total_free;
            if (GetDiskFreeSpaceExW(root, &free_bytes, &total, &total_free)) {
                put_uint(o, L"Size", total.QuadPart);
                put_uint(o, L"FreeSpace", total_free.QuadPart);
            }
        }
        BOOL more = emit(context, o);
        wo_free(o);
        if (!more)
            return FALSE;
    }
    return TRUE;
}

/* ------------------------------------------------------------------ Win32_VideoController */

#define DISPLAY_CLASS_BASE \
  L"SYSTEM\\CurrentControlSet\\Control\\Class\\" \
  L"{4d36e968-e325-11ce-bfc1-08002be10318}"

static WCHAR *driver_date(const WCHAR *text)
{
  int part[3] = {};
  if (!text) {
    return nullptr;
  }
  for (int i = 0; i < 3; i++) {
    if (*text < '0' || *text > '9') {
      return nullptr;
    }
    while (*text >= '0' && *text <= '9') {
      part[i] = part[i] * 10 + (*text++ - '0');
    }
    if (i < 2 && *text++ != '-') {
      return nullptr;
    }
  }
  return wb_format(L"%04d%02d%02d000000.000000+000", part[2], part[0], part[1]);
}

static WCHAR *display_instance_for(const WCHAR *subkey)
{
  HKEY pci;
  if (RegOpenKeyExW(
        HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Enum\\PCI", 0,
        KEY_READ, &pci)) {
    return nullptr;
  }
  WCHAR want[128];
  _snwprintf(
    want, RTL_NUMBER_OF(want) - 1,
    L"{4d36e968-e325-11ce-bfc1-08002be10318}\\%ls", subkey);
  want[RTL_NUMBER_OF(want) - 1] = 0;

  WCHAR *found = nullptr;
  WCHAR hardware[200], instance[200], driver[128];
  for (DWORD i = 0; !found; i++) {
    DWORD length = RTL_NUMBER_OF(hardware);
    if (RegEnumKeyExW(
          pci, i, hardware, &length, nullptr, nullptr, nullptr, nullptr)) {
      break;
    }
    HKEY device;
    if (RegOpenKeyExW(pci, hardware, 0, KEY_READ, &device)) {
      continue;
    }
    for (DWORD j = 0; !found; j++) {
      length = RTL_NUMBER_OF(instance);
      if (RegEnumKeyExW(
            device, j, instance, &length, nullptr, nullptr, nullptr, nullptr)) {
        break;
      }
      DWORD size = sizeof(driver);
      if (!RegGetValueW(
            device, instance, L"Driver", RRF_RT_REG_SZ, nullptr, driver,
            &size) && !_wcsicmp(driver, want)) {
        found = wb_format(L"PCI\\%s\\%s", hardware, instance);
      }
    }
    RegCloseKey(device);
  }
  RegCloseKey(pci);
  return found;
}

static BOOL is_numeric_subkey(const WCHAR *s)
{
  if (!s || !*s) {
    return FALSE;
  }
  for (; *s; s++) {
    if (*s < L'0' || *s > L'9') {
      return FALSE;
    }
  }
  return TRUE;
}

typedef struct WMI_DISPLAY_DEVICEW {
  DWORD cb;
  WCHAR DeviceName[32];
  WCHAR DeviceString[128];
  DWORD StateFlags;
  WCHAR DeviceID[128];
  WCHAR DeviceKey[128];
} WMI_DISPLAY_DEVICEW;

static BOOL find_adapter_mode(
  HMODULE user32, const WCHAR *sub, const WCHAR *pnp, const WCHAR *name,
  ULONG vc_idx, DEVMODEW *mode_out)
{
  typedef BOOL (WINAPI *EnumDevs)(LPCWSTR, DWORD, WMI_DISPLAY_DEVICEW *, DWORD);
  typedef BOOL (WINAPI *EnumSettings)(LPCWSTR, DWORD, DEVMODEW *);
  if (!user32) {
    return FALSE;
  }
  EnumSettings settings =
    (EnumSettings)(void *)GetProcAddress(user32, "EnumDisplaySettingsW");
  if (!settings) {
    return FALSE;
  }
  EnumDevs enum_devs =
    (EnumDevs)(void *)GetProcAddress(user32, "EnumDisplayDevicesW");

  WCHAR sub_needle[64];
  _snwprintf(
    sub_needle, RTL_NUMBER_OF(sub_needle) - 1,
    L"{4d36e968-e325-11ce-bfc1-08002be10318}\\%ls", sub);
  sub_needle[RTL_NUMBER_OF(sub_needle) - 1] = 0;

  BOOL saw_any = FALSE;
  if (enum_devs) {
    WMI_DISPLAY_DEVICEW dd;
    for (DWORD i = 0; i < 16; i++) {
      memset(&dd, 0, sizeof(dd));
      dd.cb = sizeof(dd);
      if (!enum_devs(nullptr, i, &dd, 0)) {
        break;
      }
      saw_any = TRUE;
      if (!(dd.StateFlags & 0x00000001u)) {
        continue;
      }
      BOOL match = FALSE;
      if (dd.DeviceKey[0]) {
        const WCHAR *k = wcschr(dd.DeviceKey, L'{');
        if (k && !_wcsicmp(k, sub_needle)) {
          match = TRUE;
        }
      }
      if (!match && pnp && pnp[0] && dd.DeviceID[0]) {
        SIZE_T id_len = wcslen(dd.DeviceID);
        if (!_wcsnicmp(pnp, dd.DeviceID, id_len)) {
          match = TRUE;
        }
      }
      if (!match && name && name[0] && dd.DeviceString[0] &&
          !_wcsicmp(dd.DeviceString, name)) {
        match = TRUE;
      }
      if (match) {
        memset(mode_out, 0, sizeof(*mode_out));
        mode_out->dmSize = sizeof(*mode_out);
        if (settings(dd.DeviceName, (DWORD)-1, mode_out)) {
          return TRUE;
        }
      }
    }
  }
  if (!saw_any && vc_idx == 1) {
    memset(mode_out, 0, sizeof(*mode_out));
    mode_out->dmSize = sizeof(*mode_out);
    if (settings(nullptr, (DWORD)-1, mode_out)) {
      return TRUE;
    }
  }
  return FALSE;
}

static BOOL video_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  HKEY cls;
  if (RegOpenKeyExW(
        HKEY_LOCAL_MACHINE, DISPLAY_CLASS_BASE, 0, KEY_READ, &cls)) {
    return TRUE;
  }
  HMODULE user32 = GetModuleHandleW(L"user32.dll");
  BOOL loaded_u32 = FALSE;
  if (!user32) {
    user32 = LoadLibraryW(L"user32.dll");
    loaded_u32 = user32 != nullptr;
  }
  BOOL more = TRUE;
  ULONG vc_idx = 0;
  for (DWORD i = 0; more; i++) {
    WCHAR sub[32] = {};
    DWORD sub_len = RTL_NUMBER_OF(sub);
    if (RegEnumKeyExW(
          cls, i, sub, &sub_len, nullptr, nullptr, nullptr, nullptr)) {
      break;
    }
    if (!is_numeric_subkey(sub)) {
      continue;
    }
    WCHAR key_path[256];
    _snwprintf(
      key_path, RTL_NUMBER_OF(key_path) - 1, L"%ls\\%ls",
      DISPLAY_CLASS_BASE, sub);
    key_path[RTL_NUMBER_OF(key_path) - 1] = 0;

    WCHAR *name = registry_text(HKEY_LOCAL_MACHINE, key_path, L"DriverDesc");
    if (!name) {
      continue;
    }
    vc_idx++;
    WCHAR *vendor = registry_text(
      HKEY_LOCAL_MACHINE, key_path, L"ProviderName");
    WCHAR *version = registry_text(
      HKEY_LOCAL_MACHINE, key_path, L"DriverVersion");
    WCHAR *date_text = registry_text(
      HKEY_LOCAL_MACHINE, key_path, L"DriverDate");
    WCHAR *date = driver_date(date_text);
    WCHAR *inf = registry_text(HKEY_LOCAL_MACHINE, key_path, L"InfPath");
    WCHAR *section = registry_text(HKEY_LOCAL_MACHINE, key_path, L"InfSection");
    WCHAR *pnp = display_instance_for(sub);
    WCHAR *chip = registry_bin_wstr(
      HKEY_LOCAL_MACHINE, key_path, L"HardwareInformation.ChipType");
    WCHAR *dac = registry_bin_wstr(
      HKEY_LOCAL_MACHINE, key_path, L"HardwareInformation.DacType");
    WCHAR *drivers = registry_multi_join(
      HKEY_LOCAL_MACHINE, key_path, L"InstalledDisplayDrivers", L',');
    if (!drivers) {
      drivers = registry_multi_join(
        HKEY_LOCAL_MACHINE, key_path, L"UserModeDriverName", L',');
    }
    ULONGLONG vram = 0;
    BOOL has_vram = registry_qword(
      HKEY_LOCAL_MACHINE, key_path, L"HardwareInformation.qwMemorySize", &vram);
    if (!has_vram || !vram) {
      has_vram = registry_qword(
        HKEY_LOCAL_MACHINE, key_path, L"HardwareInformation.MemorySize", &vram);
    }
    WCHAR *description = nullptr;
    WCHAR dev_id[32];
    _snwprintf(
      dev_id, RTL_NUMBER_OF(dev_id) - 1, L"VideoController%lu",
      (unsigned long)vc_idx);
    dev_id[RTL_NUMBER_OF(dev_id) - 1] = 0;

    WObj *o = wo_spawn(c);
    put_str(o, L"DeviceID", dev_id);
    put_str(o, L"Name", name);
    put_str(o, L"Caption", name);
    put_str(o, L"Description", name);
    put_str(o, L"AdapterCompatibility", vendor);
    put_str(o, L"VideoProcessor", (chip && chip[0]) ? chip : name);
    put_str(o, L"DriverVersion", version);
    put_str(o, L"DriverDate", date);
    put_str(o, L"InfFilename", inf);
    put_str(o, L"InfSection", section);
    put_str(o, L"PNPDeviceID", pnp);
    if (drivers && drivers[0]) {
      put_str(o, L"InstalledDisplayDrivers", drivers);
    }
    if (has_vram && vram) {
      ULONG ram32 = vram > 0xFFF00000ULL ? 0xFFF00000u : (ULONG)vram;
      put_uint(o, L"AdapterRAM", ram32);
    }
    put_str(o, L"SystemName", computer_name());
    put_str(o, L"CreationClassName", L"Win32_VideoController");
    put_str(o, L"SystemCreationClassName", L"Win32_ComputerSystem");
    put_str(o, L"Status", L"OK");
    put_str(o, L"AdapterDACType", (dac && dac[0]) ? dac : L"Internal");
    put_uint(o, L"Availability", 3);
    put_uint(o, L"ConfigManagerErrorCode", 0);
    put_bool(o, L"ConfigManagerUserConfig", FALSE);
    put_uint(o, L"VideoArchitecture", 5);
    put_uint(o, L"VideoMemoryType", 2);
    put_bool(o, L"Monochrome", FALSE);
    put_uint(o, L"CurrentScanMode", 2);

    DEVMODEW mode = {};
    if (find_adapter_mode(user32, sub, pnp, name, vc_idx, &mode)) {
      ULONGLONG colors =
        mode.dmBitsPerPel >= 32 ? 4294967296ull : 1ull << mode.dmBitsPerPel;
      description = wb_format(
        L"%u x %u x %I64u colors", mode.dmPelsWidth, mode.dmPelsHeight,
        colors);
      put_uint(o, L"CurrentHorizontalResolution", mode.dmPelsWidth);
      put_uint(o, L"CurrentVerticalResolution", mode.dmPelsHeight);
      put_uint(o, L"CurrentBitsPerPixel", mode.dmBitsPerPel);
      put_uint(o, L"CurrentRefreshRate", mode.dmDisplayFrequency);
      put_uint(o, L"MaxRefreshRate", mode.dmDisplayFrequency);
      put_uint(o, L"MinRefreshRate", mode.dmDisplayFrequency);
      put_uint(o, L"CurrentNumberOfColors", colors);
      put_str(o, L"VideoModeDescription", description);
    }
    more = emit(context, o);
    wo_free(o);
    wb_free(name);
    wb_free(vendor);
    wb_free(version);
    wb_free(date_text);
    wb_free(date);
    wb_free(inf);
    wb_free(section);
    wb_free(pnp);
    wb_free(chip);
    wb_free(dac);
    wb_free(drivers);
    wb_free(description);
  }
  if (loaded_u32) {
    FreeLibrary(user32);
  }
  RegCloseKey(cls);
  return more;
}

/* ------------------------------------------------------------------ Win32_Service */

static const WCHAR *state_name(DWORD state)
{
    switch (state) {
    case SERVICE_STOPPED:
        return L"Stopped";
    case SERVICE_START_PENDING:
        return L"Start Pending";
    case SERVICE_STOP_PENDING:
        return L"Stop Pending";
    case SERVICE_RUNNING:
        return L"Running";
    case SERVICE_CONTINUE_PENDING:
        return L"Continue Pending";
    case SERVICE_PAUSE_PENDING:
        return L"Pause Pending";
    case SERVICE_PAUSED:
        return L"Paused";
    }
    return L"Unknown";
}

static void fill_service(WObj *o, SC_HANDLE service, const WCHAR *name, const WCHAR *display, const SERVICE_STATUS_PROCESS *status)
{
    put_str(o, L"Name", name);
    put_str(o, L"DisplayName", display);
    put_str(o, L"Caption", display);
    put_str(o, L"SystemName", computer_name());
    put_str(o, L"CreationClassName", L"Win32_Service");
    put_str(o, L"SystemCreationClassName", L"Win32_ComputerSystem");
    put_str(o, L"Status", L"OK");
    put_str(o, L"State", state_name(status->dwCurrentState));
    put_bool(o, L"Started", status->dwCurrentState == SERVICE_RUNNING);
    put_uint(o, L"ProcessId", status->dwProcessId);
    put_uint(o, L"ExitCode", status->dwWin32ExitCode);
    put_uint(o, L"ServiceSpecificExitCode", status->dwServiceSpecificExitCode);
    put_uint(o, L"CheckPoint", status->dwCheckPoint);
    put_uint(o, L"WaitHint", status->dwWaitHint);
    put_bool(o, L"AcceptStop", (status->dwControlsAccepted & SERVICE_ACCEPT_STOP) != 0);
    put_bool(o, L"AcceptPause", (status->dwControlsAccepted & SERVICE_ACCEPT_PAUSE_CONTINUE) != 0);
    put_bool(o, L"DesktopInteract", (status->dwServiceType & SERVICE_INTERACTIVE_PROCESS) != 0);
    DWORD need = 0;
    alignas(8) BYTE cfg_stack[2048];
    QUERY_SERVICE_CONFIGW *config = (QUERY_SERVICE_CONFIGW *)cfg_stack;
    BOOL cfg_ok = QueryServiceConfigW(service, config, sizeof(cfg_stack), &need);
    if (!cfg_ok && GetLastError() == ERROR_INSUFFICIENT_BUFFER && need > sizeof(cfg_stack)) {
        config = wb_alloc(need);
        cfg_ok = config && QueryServiceConfigW(service, config, need, &need);
    }
    if (cfg_ok) {
        static const WCHAR *const START[] = {L"Boot", L"System", L"Auto", L"Manual", L"Disabled"};
        static const WCHAR *const ERRORS[] = {L"Ignore", L"Normal", L"Severe", L"Critical"};
        put_str(o, L"PathName", config->lpBinaryPathName);
        put_str(o, L"StartName", config->lpServiceStartName);
        put_str(o, L"StartMode", config->dwStartType < 5 ? START[config->dwStartType] : L"Unknown");
        put_str(o, L"ErrorControl", config->dwErrorControl < 4 ? ERRORS[config->dwErrorControl] : L"Unknown");
        put_uint(o, L"TagId", config->dwTagId);
        const WCHAR *kind = L"Unknown";
        DWORD t = config->dwServiceType & ~SERVICE_INTERACTIVE_PROCESS;
        if (t == SERVICE_WIN32_OWN_PROCESS)
            kind = L"Own Process";
        else if (t == SERVICE_WIN32_SHARE_PROCESS)
            kind = L"Share Process";
        else if (t == SERVICE_KERNEL_DRIVER)
            kind = L"Kernel Driver";
        else if (t == SERVICE_FILE_SYSTEM_DRIVER)
            kind = L"File System Driver";
        put_str(o, L"ServiceType", kind);
    }
    if ((BYTE *)config != cfg_stack)
        wb_free(config);
    need = 0;
    alignas(8) BYTE desc_stack[1024];
    BYTE *buffer = desc_stack;
    BOOL desc_ok = QueryServiceConfig2W(service, SERVICE_CONFIG_DESCRIPTION, buffer, sizeof(desc_stack), &need);
    if (!desc_ok && GetLastError() == ERROR_INSUFFICIENT_BUFFER && need > sizeof(desc_stack)) {
        buffer = wb_alloc(need);
        desc_ok = buffer && QueryServiceConfig2W(service, SERVICE_CONFIG_DESCRIPTION, buffer, need, &need);
    }
    if (desc_ok)
        put_str(o, L"Description", ((SERVICE_DESCRIPTIONW *)buffer)->lpDescription);
    if (buffer != desc_stack)
        wb_free(buffer);
    SERVICE_DELAYED_AUTO_START_INFO delayed;
    need = sizeof(delayed);
    if (QueryServiceConfig2W(service, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, (BYTE *)&delayed, need, &need))
        put_bool(o, L"DelayedAutoStart", delayed.fDelayedAutostart);
}

static BOOL enum_scm_services(
  WObj *c, DWORD svc_type, const WCHAR *creation_class, WEmit emit,
  void *context)
{
  SC_HANDLE manager = OpenSCManagerW(
    nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE | SC_MANAGER_CONNECT);
  if (!manager) {
    return TRUE;
  }
  DWORD need = 0, count = 0, resume = 0;
  DWORD cap = 65536;
  BYTE *buffer = wb_alloc(cap);
  BOOL more = TRUE;
  for (int iter = 0; buffer && more && iter < 256; iter++) {
    need = 0;
    count = 0;
    BOOL ok = EnumServicesStatusExW(
      manager, SC_ENUM_PROCESS_INFO, svc_type, SERVICE_STATE_ALL, buffer, cap,
      &need, &count, &resume, nullptr);
    DWORD err = ok ? ERROR_SUCCESS : GetLastError();
    if (!ok && err != ERROR_MORE_DATA) {
      break;
    }
    ENUM_SERVICE_STATUS_PROCESSW *list = (ENUM_SERVICE_STATUS_PROCESSW *)buffer;
    for (DWORD i = 0; i < count && more; i++) {
      SC_HANDLE service = OpenServiceW(
        manager, list[i].lpServiceName,
        SERVICE_QUERY_CONFIG | SERVICE_QUERY_STATUS);
      if (!service) {
        continue;
      }
      WObj *o = wo_spawn(c);
      fill_service(
        o, service, list[i].lpServiceName, list[i].lpDisplayName,
        &list[i].ServiceStatusProcess);
      if (!wb_eq(creation_class, L"Win32_Service"))
        put_str(o, L"CreationClassName", creation_class);
      CloseServiceHandle(service);
      more = wq_emit_owned(emit, context, &o);
      wo_free(o);
    }
    if (ok) {
      break;
    }
    if (need > cap) {
      cap = need + 4096;
      wb_free(buffer);
      buffer = wb_alloc(cap);
    }
    else if (!count) {
      break;
    }
  }
  wb_free(buffer);
  CloseServiceHandle(manager);
  return more;
}

static BOOL service_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  return enum_scm_services(c, SERVICE_WIN32, L"Win32_Service", emit, context);
}

static BOOL sysdriver_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  return enum_scm_services(
    c, SERVICE_DRIVER, L"Win32_SystemDriver", emit, context);
}

static DWORD service_result(DWORD error)
{
    switch (error) {
    case ERROR_SUCCESS:
        return 0;
    case ERROR_ACCESS_DENIED:
        return 2;
    case ERROR_DEPENDENT_SERVICES_RUNNING:
        return 3;
    case ERROR_INVALID_SERVICE_CONTROL:
        return 4;
    case ERROR_SERVICE_CANNOT_ACCEPT_CTRL:
        return 5;
    case ERROR_SERVICE_NOT_ACTIVE:
        return 6;
    case ERROR_SERVICE_REQUEST_TIMEOUT:
        return 7;
    case ERROR_SERVICE_ALREADY_RUNNING:
        return 10;
    case ERROR_SERVICE_DATABASE_LOCKED:
        return 11;
    case ERROR_SERVICE_DEPENDENCY_DELETED:
        return 12;
    case ERROR_SERVICE_DEPENDENCY_FAIL:
        return 13;
    case ERROR_SERVICE_DISABLED:
        return 14;
    case ERROR_SERVICE_LOGON_FAILED:
        return 15;
    case ERROR_SERVICE_MARKED_FOR_DELETE:
        return 16;
    case ERROR_SERVICE_NO_THREAD:
        return 17;
    case ERROR_CIRCULAR_DEPENDENCY:
        return 18;
    case ERROR_DUPLICATE_SERVICE_NAME:
        return 19;
    case ERROR_INVALID_NAME:
        return 20;
    case ERROR_INVALID_PARAMETER:
        return 21;
    case ERROR_INVALID_SERVICE_ACCOUNT:
        return 22;
    case ERROR_SERVICE_EXISTS:
        return 23;
    case ERROR_PATH_NOT_FOUND:
        return 9;
    default:
        return 8;
    }
}

static HRESULT service_method(
  WNs *ns, const WCHAR *name, const WCHAR *method, WObj *in, WObj **out)
{
  if (!name) {
    return WBEM_E_INVALID_OBJECT_PATH;
  }
  DWORD access = 0;
  if (wb_eq(method, L"StartService")) {
    access = SERVICE_START;
  }
  else if (wb_eq(method, L"StopService")) {
    access = SERVICE_STOP;
  }
  else if (wb_eq(method, L"PauseService") || wb_eq(method, L"ResumeService")) {
    access = SERVICE_PAUSE_CONTINUE;
  }
  else if (wb_eq(method, L"InterrogateService")) {
    access = SERVICE_INTERROGATE;
  }
  else if (wb_eq(method, L"Delete")) {
    access = DELETE;
  }
  else if (wb_eq(method, L"ChangeStartMode")) {
    access = SERVICE_CHANGE_CONFIG;
  }
  else {
    return WBEM_E_INVALID_METHOD;
  }
  SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  DWORD result = 8;
  if (!manager) {
    result = service_result(GetLastError());
  }
  else {
    SC_HANDLE service = OpenServiceW(manager, name, access);
    if (!service) {
      DWORD err = GetLastError();
      result = err == ERROR_SERVICE_DOES_NOT_EXIST ? 8 : service_result(err);
    }
    else {
      SERVICE_STATUS status;
      BOOL ok = FALSE;
      if (wb_eq(method, L"StartService")) {
        ok = StartServiceW(service, 0, nullptr);
      }
      else if (wb_eq(method, L"StopService")) {
        ok = ControlService(service, SERVICE_CONTROL_STOP, &status);
      }
      else if (wb_eq(method, L"PauseService")) {
        ok = ControlService(service, SERVICE_CONTROL_PAUSE, &status);
      }
      else if (wb_eq(method, L"ResumeService")) {
        ok = ControlService(service, SERVICE_CONTROL_CONTINUE, &status);
      }
      else if (wb_eq(method, L"InterrogateService")) {
        ok = ControlService(service, SERVICE_CONTROL_INTERROGATE, &status);
      }
      else if (wb_eq(method, L"Delete")) {
        ok = DeleteService(service);
      }
      else if (wb_eq(method, L"ChangeStartMode") && in) {
        WProp *mode = wo_prop(in, L"StartMode");
        DWORD start = SERVICE_NO_CHANGE;
        if (mode && mode->value.vt == VT_BSTR && mode->value.bstrVal) {
          const WCHAR *m = mode->value.bstrVal;
          start = wb_eq(m, L"Boot") ? SERVICE_BOOT_START
            : wb_eq(m, L"System") ? SERVICE_SYSTEM_START
            : wb_eq(m, L"Automatic") || wb_eq(m, L"Auto") ? SERVICE_AUTO_START
            : wb_eq(m, L"Manual") ? SERVICE_DEMAND_START
            : wb_eq(m, L"Disabled") ? SERVICE_DISABLED
            : SERVICE_NO_CHANGE;
        }
        ok = start != SERVICE_NO_CHANGE &&
          ChangeServiceConfigW(
            service, SERVICE_NO_CHANGE, start, SERVICE_NO_CHANGE, nullptr,
            nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
        if (start == SERVICE_NO_CHANGE) {
          SetLastError(ERROR_INVALID_PARAMETER);
        }
      }
      result = ok ? 0 : service_result(GetLastError());
      CloseServiceHandle(service);
    }
    CloseServiceHandle(manager);
  }
  WObj *class_object = wr_find_class(ns, L"Win32_Service");
  WMeth *m = class_object ? wo_meth(class_object, method) : nullptr;
  WObj *result_object =
    m && m->out ? wo_spawn(m->out) : wo_new(FALSE, L"__PARAMETERS", nullptr);
  put_uint(result_object, L"ReturnValue", result);
  *out = result_object;
  return S_OK;
}

/* ------------------------------------------------------------------ the disk */

/* the sector the data partition starts at, from the sector table of mimefs: recovery, efi system and msr come before. */
static ULONGLONG disk_bytes(void)
{
    ULONGLONG total = 0, free_bytes = 0, total_free = 0;
    WCHAR windows[MAX_PATH];
    if (!GetWindowsDirectoryW(windows, MAX_PATH))
        return 0;
    WCHAR root[4] = {windows[0], ':', '\\', 0};
    if (!GetDiskFreeSpaceExW(root, (PULARGE_INTEGER)&free_bytes, (PULARGE_INTEGER)&total, (PULARGE_INTEGER)&total_free))
        return 0;
    return total;
}

static void widen_trim(WCHAR *dst, ULONG cap, const char *src)
{
    if (!src) {
        dst[0] = 0;
        return;
    }
    while (*src == ' ')
        src++;
    ULONG n = 0;
    for (; src[n] && n + 1 < cap; n++)
        dst[n] = (UCHAR)src[n];
    while (n && dst[n - 1] == L' ')
        n--;
    dst[n] = 0;
}

static const WCHAR *disk_bus_interface(ULONG bus_type)
{
  switch (bus_type) {
    case 0x07:
      return L"USB";
    case 0x04:
      return L"1394";
    case 0x02:
    case 0x03:
    case 0x0B:
      return L"IDE";
    case 0x0C:
    case 0x0D:
      return L"SD";
    default:
      return L"SCSI";
  }
}

static const WCHAR *disk_media_type_str(ULONG bus_type, BOOL removable)
{
  if (removable) {
    return L"Removable Media";
  }
  if (bus_type == 0x07) {
    return L"External hard disk media";
  }
  return L"Fixed hard disk media";
}

static void format_disk_model(
  const WCHAR *vendor, const WCHAR *prod, WCHAR *out, ULONG cap)
{
  out[0] = 0;
  if (vendor && vendor[0] && prod && prod[0]) {
    SIZE_T vlen = wcslen(vendor);
    if (_wcsnicmp(prod, vendor, vlen) == 0 &&
        (prod[vlen] == 0 || prod[vlen] == L' ' || prod[vlen] == L'_')) {
      _snwprintf(out, cap - 1, L"%ls", prod);
    }
    else {
      _snwprintf(out, cap - 1, L"%ls %ls", vendor, prod);
    }
  }
  else if (prod && prod[0]) {
    _snwprintf(out, cap - 1, L"%ls", prod);
  }
  else if (vendor && vendor[0]) {
    _snwprintf(out, cap - 1, L"%ls", vendor);
  }
  out[cap - 1] = 0;
}

static BOOL pnp_was_used(const WCHAR *cand, WCHAR used[][256], UINT used_count)
{
  for (UINT i = 0; i < used_count; i++) {
    if (wb_eq(used[i], cand)) {
      return TRUE;
    }
  }
  return FALSE;
}

static void find_disk_pnp_id(
  WCHAR *out, ULONG cap, const WCHAR *model, const WCHAR *prod, ULONG bus_type,
  WCHAR used[][256], UINT *used_count, UINT used_cap)
{
  out[0] = 0;
  const WCHAR *buses[4];
  if (bus_type == 0x07) {
    buses[0] = L"USBSTOR";
    buses[1] = L"SCSI";
    buses[2] = L"NVME";
    buses[3] = L"IDE";
  }
  else if (bus_type == 0x11) {
    buses[0] = L"NVME";
    buses[1] = L"SCSI";
    buses[2] = L"IDE";
    buses[3] = L"USBSTOR";
  }
  else if (bus_type == 0x02 || bus_type == 0x03 || bus_type == 0x0B) {
    buses[0] = L"IDE";
    buses[1] = L"SCSI";
    buses[2] = L"NVME";
    buses[3] = L"USBSTOR";
  }
  else {
    buses[0] = L"SCSI";
    buses[1] = L"NVME";
    buses[2] = L"USBSTOR";
    buses[3] = L"IDE";
  }

  WCHAR fallback[256] = {};
  BOOL exact = FALSE;
  for (UINT b = 0; b < 4 && !exact; b++) {
    WCHAR bus_path[96];
    _snwprintf(
      bus_path, RTL_NUMBER_OF(bus_path) - 1,
      L"SYSTEM\\CurrentControlSet\\Enum\\%ls", buses[b]);
    bus_path[RTL_NUMBER_OF(bus_path) - 1] = 0;
    HKEY hk_bus = nullptr;
    if (RegOpenKeyExW(
          HKEY_LOCAL_MACHINE, bus_path, 0, KEY_READ, &hk_bus) != 0) {
      continue;
    }
    for (DWORD di = 0; !exact; di++) {
      WCHAR dev[160] = {};
      DWORD dev_len = RTL_NUMBER_OF(dev);
      if (RegEnumKeyExW(
            hk_bus, di, dev, &dev_len, nullptr, nullptr, nullptr, nullptr) !=
          0) {
        break;
      }
      HKEY sub = nullptr;
      if (RegOpenKeyExW(hk_bus, dev, 0, KEY_READ, &sub) != 0) {
        continue;
      }
      for (DWORD ii = 0; !exact; ii++) {
        WCHAR inst[160] = {};
        DWORD inst_len = RTL_NUMBER_OF(inst);
        if (RegEnumKeyExW(
              sub, ii, inst, &inst_len, nullptr, nullptr, nullptr, nullptr) !=
            0) {
          break;
        }
        WCHAR full[256] = {};
        _snwprintf(
          full, RTL_NUMBER_OF(full) - 1, L"%ls\\%ls\\%ls", buses[b], dev, inst);
        full[RTL_NUMBER_OF(full) - 1] = 0;
        if (used && used_count && pnp_was_used(full, used, *used_count)) {
          continue;
        }
        HKEY ik = nullptr;
        if (RegOpenKeyExW(sub, inst, 0, KEY_READ, &ik) != 0) {
          continue;
        }
        WCHAR cls[64] = {}, svc[64] = {}, fn[160] = {};
        DWORD sz = sizeof(cls);
        RegQueryValueExW(ik, L"Class", nullptr, nullptr, (BYTE *)cls, &sz);
        sz = sizeof(svc);
        RegQueryValueExW(ik, L"Service", nullptr, nullptr, (BYTE *)svc, &sz);
        sz = sizeof(fn);
        RegQueryValueExW(
          ik, L"FriendlyName", nullptr, nullptr, (BYTE *)fn, &sz);
        RegCloseKey(ik);

        BOOL is_disk = !cls[0] || wb_eq(cls, L"DiskDrive") ||
          wb_eq(svc, L"disk");
        if (!is_disk) {
          continue;
        }
        if (!fallback[0]) {
          _snwprintf(fallback, RTL_NUMBER_OF(fallback) - 1, L"%ls", full);
          fallback[RTL_NUMBER_OF(fallback) - 1] = 0;
        }
        if (fn[0] &&
            ((model && model[0] && wb_eq(fn, model)) ||
             (prod && prod[0] && wb_eq(fn, prod)))) {
          _snwprintf(out, cap - 1, L"%ls", full);
          out[cap - 1] = 0;
          exact = TRUE;
        }
      }
      RegCloseKey(sub);
    }
    RegCloseKey(hk_bus);
  }
  if (!out[0] && fallback[0]) {
    _snwprintf(out, cap - 1, L"%ls", fallback);
    out[cap - 1] = 0;
  }
  if (out[0] && used && used_count && *used_count < used_cap) {
    _snwprintf(used[*used_count], 255, L"%ls", out);
    used[*used_count][255] = 0;
    (*used_count)++;
  }
}

static BOOL diskdrive_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  BOOL more = TRUE;
  WCHAR used_pnp[16][256];
  UINT used_count = 0;
  for (ULONG drive_idx = 0; drive_idx < 16 && more; drive_idx++) {
    WCHAR dev_path[32];
    _snwprintf(
      dev_path, RTL_NUMBER_OF(dev_path) - 1, L"\\\\.\\PHYSICALDRIVE%lu",
      (unsigned long)drive_idx);
    dev_path[RTL_NUMBER_OF(dev_path) - 1] = 0;

    HANDLE h = CreateFileW(
      dev_path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
      0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
      if (drive_idx == 0) {
        break;
      }
      continue;
    }

    ULONGLONG bytes = drive_idx == 0 ? disk_bytes() : 0;
    WCHAR vendor[64] = {};
    WCHAR prod[64] = {};
    WCHAR model[128] = {};
    WCHAR serial[64] = {};
    WCHAR fw[32] = {};
    WCHAR pnp[256] = {};
    ULONG bps = 512, spt = 63, tpc = 255;
    ULONG partitions = 0;
    ULONG signature = 0;
    ULONG scsi_port = 0, scsi_bus = 0, scsi_target = drive_idx, scsi_lun = 0;
    ULONG bus_type = 0x01;
    BOOL removable = FALSE;

    ULONG q[3] = {0, 0, 0};
    UCHAR desc[512] = {};
    DWORD got = 0;
    if (DeviceIoControl(
          h, 0x002D1400, q, sizeof(q), desc, sizeof(desc) - 1, &got,
          nullptr) && got >= 36) {
      removable = desc[10] != 0;
      ULONG ven_off = *(ULONG *)(desc + 12);
      ULONG prod_off = *(ULONG *)(desc + 16);
      ULONG rev_off = *(ULONG *)(desc + 20);
      ULONG ser_off = *(ULONG *)(desc + 24);
      bus_type = *(ULONG *)(desc + 28);
      if (ven_off && ven_off < got) {
        widen_trim(
          vendor, RTL_NUMBER_OF(vendor), (const char *)(desc + ven_off));
      }
      if (prod_off && prod_off < got) {
        widen_trim(prod, RTL_NUMBER_OF(prod), (const char *)(desc + prod_off));
      }
      if (rev_off && rev_off < got) {
        widen_trim(fw, RTL_NUMBER_OF(fw), (const char *)(desc + rev_off));
      }
      if (ser_off && ser_off < got) {
        widen_trim(
          serial, RTL_NUMBER_OF(serial), (const char *)(desc + ser_off));
      }
    }
    format_disk_model(vendor, prod, model, RTL_NUMBER_OF(model));

    struct {
      LONGLONG Cylinders;
      ULONG MediaType;
      ULONG TracksPerCylinder;
      ULONG SectorsPerTrack;
      ULONG BytesPerSector;
      LONGLONG DiskSize;
    } geom = {};
    if (DeviceIoControl(
          h, 0x000700A0, nullptr, 0, &geom, sizeof(geom), &got, nullptr) &&
        got >= sizeof(geom)) {
      if (geom.BytesPerSector) {
        bps = geom.BytesPerSector;
      }
      if (geom.SectorsPerTrack) {
        spt = geom.SectorsPerTrack;
      }
      if (geom.TracksPerCylinder) {
        tpc = geom.TracksPerCylinder;
      }
      if (geom.DiskSize > 0) {
        bytes = (ULONGLONG)geom.DiskSize;
      }
    }

    BYTE layout_buf[48 + 32 * 144];
    memset(layout_buf, 0, sizeof(layout_buf));
    if (DeviceIoControl(
          h, 0x00070050, nullptr, 0, layout_buf, sizeof(layout_buf), &got,
          nullptr) && got >= 48) {
      ULONG style = *(ULONG *)(layout_buf + 0);
      ULONG count = *(ULONG *)(layout_buf + 4);
      if (style == 0) {
        signature = *(ULONG *)(layout_buf + 8);
      }
      if (count > 32) {
        count = 32;
      }
      for (ULONG pi = 0; pi < count && 48 + (pi + 1) * 144 <= got; pi++) {
        const BYTE *pe = layout_buf + 48 + pi * 144;
        LONGLONG plen = 0;
        ULONG pnum = 0;
        memcpy(&plen, pe + 16, sizeof(plen));
        memcpy(&pnum, pe + 24, sizeof(pnum));
        if (plen > 0 && pnum > 0) {
          partitions++;
        }
      }
    }

    struct {
      ULONG Length;
      UCHAR PortNumber;
      UCHAR PathId;
      UCHAR TargetId;
      UCHAR Lun;
    } scsi = {};
    if (DeviceIoControl(
          h, 0x00041018, nullptr, 0, &scsi, sizeof(scsi), &got, nullptr) &&
        got >= sizeof(scsi)) {
      scsi_port = scsi.PortNumber;
      scsi_bus = scsi.PathId;
      scsi_target = scsi.TargetId;
      scsi_lun = scsi.Lun;
    }
    CloseHandle(h);

    find_disk_pnp_id(
      pnp, RTL_NUMBER_OF(pnp), model, prod, bus_type, used_pnp, &used_count,
      RTL_NUMBER_OF(used_pnp));
    WObj *o = wo_spawn(c);
    put_str(o, L"DeviceID", dev_path);
    put_str(o, L"Name", dev_path);
    put_str(o, L"Caption", model);
    put_str(o, L"Description", L"Disk drive");
    put_str(o, L"Model", model);
    put_str(o, L"Manufacturer", L"(Standard disk drives)");
    put_str(o, L"InterfaceType", disk_bus_interface(bus_type));
    put_str(o, L"MediaType", disk_media_type_str(bus_type, removable));
    put_str(o, L"PNPDeviceID", pnp);
    put_str(o, L"SerialNumber", serial);
    put_str(o, L"FirmwareRevision", fw);
    put_uint(o, L"Signature", signature);
    put_str(o, L"Status", L"OK");
    put_str(o, L"CreationClassName", L"Win32_DiskDrive");
    put_str(o, L"SystemName", computer_name());
    put_str(o, L"SystemCreationClassName", L"Win32_ComputerSystem");
    put_uint(o, L"Index", drive_idx);
    put_uint(o, L"Partitions", partitions);
    put_uint(o, L"SCSIPort", scsi_port);
    put_uint(o, L"SCSIBus", scsi_bus);
    put_uint(o, L"SCSITargetId", scsi_target);
    put_uint(o, L"SCSILogicalUnit", scsi_lun);
    put_uint(o, L"BytesPerSector", bps);
    put_uint(o, L"SectorsPerTrack", spt);
    put_uint(o, L"TracksPerCylinder", tpc);
    put_uint(o, L"TotalSectors", bytes / bps);
    put_uint(o, L"TotalCylinders", bytes / bps / ((ULONGLONG)spt * tpc));
    put_uint(o, L"TotalHeads", tpc);
    put_uint(o, L"TotalTracks", bytes / bps / spt);
    put_uint(o, L"Size", bytes);
    put_uint(o, L"ConfigManagerErrorCode", 0);
    put_bool(o, L"ConfigManagerUserConfig", FALSE);
    more = emit(context, o);
    wo_free(o);
  }
  return more;
}

static BOOL physmedia_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  BOOL more = TRUE;
  for (ULONG drive_idx = 0; drive_idx < 16 && more; drive_idx++) {
    WCHAR dev_path[32];
    _snwprintf(
      dev_path, RTL_NUMBER_OF(dev_path) - 1, L"\\\\.\\PHYSICALDRIVE%lu",
      (unsigned long)drive_idx);
    dev_path[RTL_NUMBER_OF(dev_path) - 1] = 0;

    HANDLE h = CreateFileW(
      dev_path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
      0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
      if (drive_idx == 0) {
        break;
      }
      continue;
    }

    WCHAR vendor[64] = {};
    WCHAR prod[64] = {};
    WCHAR model[128] = {};
    WCHAR serial[64] = {};
    BOOL removable = FALSE;
    ULONG bus_type = 0x01;
    ULONG q[3] = {0, 0, 0};
    UCHAR desc[512] = {};
    DWORD got = 0;
    if (DeviceIoControl(
          h, 0x002D1400, q, sizeof(q), desc, sizeof(desc) - 1, &got,
          nullptr) && got >= 36) {
      removable = desc[10] != 0;
      ULONG ven_off = *(ULONG *)(desc + 12);
      ULONG prod_off = *(ULONG *)(desc + 16);
      ULONG ser_off = *(ULONG *)(desc + 24);
      bus_type = *(ULONG *)(desc + 28);
      if (ven_off && ven_off < got) {
        widen_trim(
          vendor, RTL_NUMBER_OF(vendor), (const char *)(desc + ven_off));
      }
      if (prod_off && prod_off < got) {
        widen_trim(prod, RTL_NUMBER_OF(prod), (const char *)(desc + prod_off));
      }
      if (ser_off && ser_off < got) {
        widen_trim(
          serial, RTL_NUMBER_OF(serial), (const char *)(desc + ser_off));
      }
    }
    format_disk_model(vendor, prod, model, RTL_NUMBER_OF(model));

    ULONGLONG capacity = drive_idx == 0 ? disk_bytes() : 0;
    ULONG media_type = removable ? 11u : 12u;
    struct {
      LONGLONG Cylinders;
      ULONG MediaType;
      ULONG TracksPerCylinder;
      ULONG SectorsPerTrack;
      ULONG BytesPerSector;
      LONGLONG DiskSize;
    } geom = {};
    if (DeviceIoControl(
          h, 0x000700A0, nullptr, 0, &geom, sizeof(geom), &got, nullptr) &&
        got >= sizeof(geom)) {
      if (geom.DiskSize > 0) {
        capacity = (ULONGLONG)geom.DiskSize;
      }
      if (geom.MediaType) {
        media_type = geom.MediaType;
      }
    }
    CloseHandle(h);

    WObj *o = wo_spawn(c);
    put_str(o, L"Tag", dev_path);
    put_str(o, L"Name", L"Physical Media");
    put_str(o, L"Caption", L"Physical Media");
    put_str(o, L"Description", disk_media_type_str(bus_type, removable));
    put_str(o, L"CreationClassName", L"Win32_PhysicalMedia");
    put_str(o, L"SerialNumber", serial);
    if (model[0]) {
      put_str(o, L"Model", model);
    }
    if (vendor[0]) {
      put_str(o, L"Manufacturer", vendor);
    }
    put_uint(o, L"Capacity", capacity);
    put_uint(o, L"MediaType", media_type);
    put_str(o, L"MediaDescription", disk_media_type_str(bus_type, removable));
    put_bool(o, L"Removable", removable);
    put_bool(o, L"Replaceable", TRUE);
    put_bool(o, L"HotSwappable", bus_type == 0x07);
    more = emit(context, o);
    wo_free(o);
  }
  return more;
}

static const WCHAR *gpt_partition_type(
  const BYTE *guid, BOOL *bootable, BOOL *primary)
{
  static const BYTE GPT_SYSTEM[16] = {
    0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
    0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B};
  static const BYTE GPT_RESERVED[16] = {
    0x16, 0xE3, 0xC9, 0xE3, 0x5C, 0x0B, 0xB8, 0x4D,
    0x81, 0x7D, 0xF9, 0x2D, 0xF0, 0x02, 0x15, 0xAE};
  static const BYTE GPT_BASIC[16] = {
    0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
    0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7};
  static const BYTE GPT_LDM_META[16] = {
    0xAA, 0xC8, 0x08, 0x58, 0x8F, 0x7E, 0xE0, 0x42,
    0x85, 0xD2, 0xE1, 0xE9, 0x04, 0x34, 0xCF, 0xB3};
  static const BYTE GPT_LDM_DATA[16] = {
    0xA0, 0x60, 0x9B, 0xAF, 0x31, 0x14, 0x62, 0x4F,
    0xBC, 0x68, 0x33, 0x11, 0x71, 0x4A, 0x69, 0xAD};

  if (!memcmp(guid, GPT_SYSTEM, 16)) {
    *bootable = TRUE;
    *primary = TRUE;
    return L"GPT: System";
  }
  if (!memcmp(guid, GPT_RESERVED, 16)) {
    *bootable = FALSE;
    *primary = FALSE;
    return L"GPT: Reserved";
  }
  if (!memcmp(guid, GPT_BASIC, 16)) {
    *bootable = FALSE;
    *primary = TRUE;
    return L"GPT: Basic Data";
  }
  if (!memcmp(guid, GPT_LDM_META, 16)) {
    *bootable = FALSE;
    *primary = FALSE;
    return L"GPT: Logical Disk Manager Metadata";
  }
  if (!memcmp(guid, GPT_LDM_DATA, 16)) {
    *bootable = FALSE;
    *primary = FALSE;
    return L"GPT: Logical Disk Manager";
  }
  *bootable = FALSE;
  *primary = FALSE;
  return L"GPT: Unknown";
}

static const WCHAR *mbr_partition_type(
  BYTE type, BOOL boot_ind, BOOL *bootable, BOOL *primary)
{
  *bootable = boot_ind != 0;
  *primary = type != 0x05 && type != 0x0F;
  switch (type) {
    case 0x07:
      return L"Installable File System";
    case 0x0B:
    case 0x0C:
      return L"FAT32";
    case 0x05:
    case 0x0F:
      return L"Extended";
    case 0x01:
      return L"12-bit FAT";
    case 0x04:
    case 0x06:
    case 0x0E:
      return L"16-bit FAT";
    default:
      return L"Unknown";
  }
}

static void put_partition(
  WObj *o, ULONG disk_idx, ULONG index, const WCHAR *type, ULONGLONG offset,
  ULONGLONG size, ULONG bps, BOOL bootable, BOOL primary)
{
  WCHAR id[48];
  _snwprintf(
    id, RTL_NUMBER_OF(id) - 1, L"Disk #%lu, Partition #%lu",
    (unsigned long)disk_idx, (unsigned long)index);
  id[RTL_NUMBER_OF(id) - 1] = 0;
  put_str(o, L"DeviceID", id);
  put_str(o, L"Name", id);
  put_str(o, L"Caption", id);
  put_str(o, L"Description", type);
  put_str(o, L"Type", type);
  put_str(o, L"Status", L"OK");
  put_str(o, L"CreationClassName", L"Win32_DiskPartition");
  put_str(o, L"SystemName", computer_name());
  put_str(o, L"SystemCreationClassName", L"Win32_ComputerSystem");
  put_uint(o, L"DiskIndex", disk_idx);
  put_uint(o, L"Index", index);
  put_uint(o, L"BlockSize", bps);
  put_uint(o, L"NumberOfBlocks", bps ? size / bps : 0);
  put_uint(o, L"StartingOffset", offset);
  put_uint(o, L"Size", size);
  put_bool(o, L"Bootable", bootable);
  put_bool(o, L"BootPartition", bootable);
  put_bool(o, L"PrimaryPartition", primary);
}

static BOOL partition_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  BOOL more = TRUE;
  for (ULONG drive_idx = 0; drive_idx < 16 && more; drive_idx++) {
    WCHAR dev_path[32];
    _snwprintf(
      dev_path, RTL_NUMBER_OF(dev_path) - 1, L"\\\\.\\PHYSICALDRIVE%lu",
      (unsigned long)drive_idx);
    dev_path[RTL_NUMBER_OF(dev_path) - 1] = 0;

    HANDLE h = CreateFileW(
      dev_path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
      0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
      if (drive_idx == 0) {
        break;
      }
      continue;
    }

    ULONG bps = 512;
    struct {
      LONGLONG Cylinders;
      ULONG MediaType;
      ULONG TracksPerCylinder;
      ULONG SectorsPerTrack;
      ULONG BytesPerSector;
      LONGLONG DiskSize;
    } geom = {};
    DWORD got = 0;
    if (DeviceIoControl(
          h, 0x000700A0, nullptr, 0, &geom, sizeof(geom), &got, nullptr) &&
        got >= sizeof(geom) && geom.BytesPerSector) {
      bps = geom.BytesPerSector;
    }

    DWORD cap = 48 + 32 * 144;
    BYTE *layout = wb_alloc(cap);
    BOOL ok = FALSE;
    for (int attempt = 0; layout && attempt < 3; attempt++) {
      got = 0;
      if (DeviceIoControl(
            h, 0x00070050, nullptr, 0, layout, cap, &got, nullptr)) {
        ok = TRUE;
        break;
      }
      DWORD err = GetLastError();
      if (err != ERROR_INSUFFICIENT_BUFFER && err != ERROR_MORE_DATA) {
        break;
      }
      wb_free(layout);
      cap *= 2;
      layout = wb_alloc(cap);
    }
    CloseHandle(h);

    if (ok && layout && got >= 48) {
      ULONG count = 0;
      memcpy(&count, layout + 4, sizeof(count));
      ULONG part_idx = 0;
      for (ULONG pi = 0; pi < count && 48 + (pi + 1) * 144 <= got && more;
           pi++) {
        const BYTE *pe = layout + 48 + pi * 144;
        ULONG pstyle = 0;
        LONGLONG start_off = 0;
        LONGLONG plen = 0;
        ULONG pnum = 0;
        memcpy(&pstyle, pe + 0, sizeof(pstyle));
        memcpy(&start_off, pe + 8, sizeof(start_off));
        memcpy(&plen, pe + 16, sizeof(plen));
        memcpy(&pnum, pe + 24, sizeof(pnum));
        if (plen <= 0 || pnum == 0 || start_off < 0) {
          continue;
        }
        BOOL bootable = FALSE;
        BOOL primary = FALSE;
        const WCHAR *type = L"Unknown";
        if (pstyle == 1) {
          type = gpt_partition_type(pe + 32, &bootable, &primary);
        }
        else if (pstyle == 0) {
          type = mbr_partition_type(pe[32], pe[33] != 0, &bootable, &primary);
        }
        WObj *o = wo_spawn(c);
        put_partition(
          o, drive_idx, part_idx++, type, (ULONGLONG)start_off,
          (ULONGLONG)plen, bps, bootable, primary);
        more = emit(context, o);
        wo_free(o);
      }
    }
    wb_free(layout);
  }
  return more;
}

/* ------------------------------------------------------------------ Win32_BaseBoard / BIOS / CSP / Enclosure / NIC */

static BOOL baseboard_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  HW_INFO hw;
  load_hw_info(&hw);
  WObj *o = wo_spawn(c);
  put_str(o, L"Tag", L"Base Board");
  put_str(o, L"Name", L"Base Board");
  put_str(o, L"Caption", L"Base Board");
  put_str(o, L"Description", L"Base Board");
  put_str(o, L"CreationClassName", L"Win32_BaseBoard");
  put_str(o, L"Manufacturer", hw.board_mfr);
  put_str(o, L"Product", hw.board_prod);
  put_str(o, L"Version", hw.board_ver);
  put_str(o, L"SerialNumber", hw.board_ser);
  put_str(o, L"Status", L"OK");
  put_bool(o, L"HostingBoard", TRUE);
  put_bool(o, L"PoweredOn", TRUE);
  put_bool(o, L"Removable", FALSE);
  put_bool(o, L"Replaceable", TRUE);
  put_bool(o, L"RequiresDaughterBoard", FALSE);
  BOOL more = emit(context, o);
  wo_free(o);
  return more;
}

static WCHAR *smbios_date_to_cim(const WCHAR *text)
{
  if (!text || !*text) {
    return nullptr;
  }
  int part[3] = {};
  const WCHAR *p = text;
  for (int i = 0; i < 3; i++) {
    if (*p < L'0' || *p > L'9') {
      return nullptr;
    }
    while (*p >= L'0' && *p <= L'9') {
      part[i] = part[i] * 10 + (*p++ - L'0');
    }
    if (i < 2 && *p++ != L'/') {
      return nullptr;
    }
  }
  int month = part[0];
  int day = part[1];
  int year = part[2];
  if (year < 100) {
    year += (year >= 80) ? 1900 : 2000;
  }
  if (month < 1 || month > 12 || day < 1 || day > 31) {
    return nullptr;
  }
  return wb_format(L"%04d%02d%02d000000.000000+000", year, month, day);
}

static BOOL bios_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  HW_INFO hw;
  load_hw_info(&hw);

  static WCHAR *cim_date;
  static WCHAR *reg_multi;
  static const WCHAR *bios_vers[16];
  static UINT bios_ver_count;
  static WCHAR *fallback_ver;
  static BOOL bios_ready;
  if (!bios_ready) {
    bios_ready = TRUE;
    cim_date = smbios_date_to_cim(hw.bios_date);
    HKEY sys_key;
    if (!RegOpenKeyExW(
          HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System", 0,
          KEY_QUERY_VALUE, &sys_key)) {
      DWORD size = 0;
      DWORD type = 0;
      if (!RegQueryValueExW(
            sys_key, L"SystemBiosVersion", nullptr, &type, nullptr, &size) &&
          size && (type == REG_MULTI_SZ || type == REG_SZ)) {
        reg_multi = wb_alloc(size + sizeof(WCHAR) * 2);
        if (reg_multi && !RegQueryValueExW(
              sys_key, L"SystemBiosVersion", nullptr, &type, (BYTE *)reg_multi,
              &size)) {
          const WCHAR *end = reg_multi + size / sizeof(WCHAR);
          if (type == REG_MULTI_SZ) {
            for (const WCHAR *q = reg_multi; q < end && *q &&
                 bios_ver_count < RTL_NUMBER_OF(bios_vers);) {
              bios_vers[bios_ver_count++] = q;
              q += wcslen(q) + 1;
            }
          }
          else if (reg_multi[0]) {
            bios_vers[bios_ver_count++] = reg_multi;
          }
        }
      }
      RegCloseKey(sys_key);
    }
    if (!bios_ver_count) {
      if (hw.bios_vendor[0] && hw.bios_ver[0]) {
        fallback_ver = wb_format(L"%s - %s", hw.bios_vendor, hw.bios_ver);
        bios_vers[bios_ver_count++] = fallback_ver;
      }
      if (hw.bios_ver[0]) {
        bios_vers[bios_ver_count++] = hw.bios_ver;
      }
    }
  }

  const WCHAR *oem_ver = bios_ver_count ? bios_vers[0] : hw.bios_ver;
  WObj *o = wo_spawn(c);
  put_str(o, L"Name", hw.bios_ver[0] ? hw.bios_ver : L"BIOS");
  put_str(o, L"Caption", hw.bios_ver[0] ? hw.bios_ver : L"BIOS");
  put_str(o, L"Description", hw.bios_ver[0] ? hw.bios_ver : L"BIOS");
  put_str(o, L"Manufacturer", hw.bios_vendor);
  put_str(o, L"SMBIOSBIOSVersion", hw.bios_ver);
  put_str(o, L"Version", oem_ver);
  if (bios_ver_count) {
    put_strings(o, L"BIOSVersion", bios_vers, bios_ver_count);
  }
  put_str(o, L"SerialNumber", hw.sys_ser);
  if (cim_date) {
    put_str(o, L"ReleaseDate", cim_date);
  }
  put_str(o, L"SoftwareElementID", hw.bios_ver[0] ? hw.bios_ver : L"BIOS");
  put_uint(o, L"SoftwareElementState", 3);
  put_uint(o, L"TargetOperatingSystem", 0);
  put_uint(o, L"SMBIOSMajorVersion", hw.smbios_maj);
  put_uint(o, L"SMBIOSMinorVersion", hw.smbios_min);
  put_bool(o, L"SMBIOSPresent", hw.smbios_maj != 0);
  put_bool(o, L"PrimaryBIOS", TRUE);
  put_str(o, L"Status", L"OK");
  BOOL more = wq_emit_owned(emit, context, &o);
  wo_free(o);
  return more;
}

static BOOL csproduct_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  HW_INFO hw;
  load_hw_info(&hw);
  WObj *o = wo_spawn(c);
  put_str(o, L"Caption", L"Computer System Product");
  put_str(o, L"Description", L"Computer System Product");
  put_str(o, L"Vendor", hw.sys_mfr);
  put_str(o, L"Name", hw.sys_prod);
  put_str(o, L"Version", hw.sys_ver);
  put_str(o, L"IdentifyingNumber", hw.sys_ser);
  put_str(o, L"SKUNumber", hw.sys_sku);
  put_str(o, L"UUID", hw.sys_uuid);
  BOOL more = emit(context, o);
  wo_free(o);
  return more;
}

static BOOL enclosure_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  HW_INFO hw;
  load_hw_info(&hw);
  ULONG chassis = hw.enclosure ? hw.enclosure : 2u;
  WObj *o = wo_spawn(c);
  put_str(o, L"Tag", L"System Enclosure 0");
  put_str(o, L"Name", L"System Enclosure");
  put_str(o, L"Caption", L"System Enclosure");
  put_str(o, L"Description", L"System Enclosure");
  put_str(o, L"CreationClassName", L"Win32_SystemEnclosure");
  put_str(o, L"Manufacturer", hw.enc_mfr[0] ? hw.enc_mfr : hw.sys_mfr);
  put_str(o, L"Version", hw.enc_ver);
  put_str(o, L"SerialNumber", hw.enc_ser);
  put_str(o, L"SMBIOSAssetTag", hw.enc_asset);
  put_str(o, L"Status", L"OK");
  USHORT ctype = (USHORT)chassis;
  put_u16_array(o, L"ChassisTypes", &ctype, 1);
  BOOL more = emit(context, o);
  wo_free(o);
  return more;
}

#define NET_CLASS_BASE \
  L"SYSTEM\\CurrentControlSet\\Control\\Class\\" \
  L"{4d36e972-e325-11ce-bfc1-08002be10318}"

static void find_net_pnp_instance(
  const WCHAR *driver_val, WCHAR *out, ULONG cap)
{
  out[0] = 0;
  static const WCHAR *const BUSES[] = {L"PCI", L"ROOT", L"USB"};
  for (UINT b = 0; b < RTL_NUMBER_OF(BUSES) && !out[0]; b++) {
    WCHAR bus_path[96];
    _snwprintf(
      bus_path, RTL_NUMBER_OF(bus_path) - 1,
      L"SYSTEM\\CurrentControlSet\\Enum\\%ls", BUSES[b]);
    bus_path[RTL_NUMBER_OF(bus_path) - 1] = 0;
    HKEY bus;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, bus_path, 0, KEY_READ, &bus)) {
      continue;
    }
    WCHAR dev[160], inst[160], drv[128];
    for (DWORD i = 0; !out[0]; i++) {
      DWORD len = RTL_NUMBER_OF(dev);
      if (RegEnumKeyExW(
            bus, i, dev, &len, nullptr, nullptr, nullptr, nullptr)) {
        break;
      }
      HKEY dk;
      if (RegOpenKeyExW(bus, dev, 0, KEY_READ, &dk)) {
        continue;
      }
      for (DWORD j = 0; !out[0]; j++) {
        len = RTL_NUMBER_OF(inst);
        if (RegEnumKeyExW(
              dk, j, inst, &len, nullptr, nullptr, nullptr, nullptr)) {
          break;
        }
        DWORD sz = sizeof(drv);
        if (!RegGetValueW(
              dk, inst, L"Driver", RRF_RT_REG_SZ, nullptr, drv, &sz) &&
            !_wcsicmp(drv, driver_val)) {
          _snwprintf(out, cap - 1, L"%ls\\%ls\\%ls", BUSES[b], dev, inst);
          out[cap - 1] = 0;
        }
      }
      RegCloseKey(dk);
    }
    RegCloseKey(bus);
  }
}

static ULONG parse_u32_str(const WCHAR *s)
{
  ULONG v = 0;
  while (s && *s >= L'0' && *s <= L'9') {
    v = v * 10u + (ULONG)(*s - L'0');
    s++;
  }
  return v;
}

static void net_class_info(
  const WCHAR *guid, WCHAR *pnp, ULONG pnp_cap, WCHAR *mfr, ULONG mfr_cap,
  WCHAR *svc, ULONG svc_cap, ULONG *reg_idx, BOOL *has_idx)
{
  pnp[0] = 0;
  mfr[0] = 0;
  svc[0] = 0;
  if (reg_idx) {
    *reg_idx = 0;
  }
  if (has_idx) {
    *has_idx = FALSE;
  }
  if (!guid || !*guid) {
    return;
  }
  HKEY cls;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, NET_CLASS_BASE, 0, KEY_READ, &cls)) {
    return;
  }
  for (DWORD i = 0;; i++) {
    WCHAR sub[32] = {};
    DWORD sub_len = RTL_NUMBER_OF(sub);
    if (RegEnumKeyExW(
          cls, i, sub, &sub_len, nullptr, nullptr, nullptr, nullptr)) {
      break;
    }
    if (!is_numeric_subkey(sub)) {
      continue;
    }
    WCHAR key_path[256];
    _snwprintf(
      key_path, RTL_NUMBER_OF(key_path) - 1, L"%ls\\%ls", NET_CLASS_BASE, sub);
    key_path[RTL_NUMBER_OF(key_path) - 1] = 0;
    WCHAR *cfg_id = registry_text(
      HKEY_LOCAL_MACHINE, key_path, L"NetCfgInstanceId");
    BOOL match = cfg_id && !_wcsicmp(cfg_id, guid);
    wb_free(cfg_id);
    if (!match) {
      continue;
    }
    if (reg_idx) {
      *reg_idx = parse_u32_str(sub);
    }
    if (has_idx) {
      *has_idx = TRUE;
    }
    WCHAR *prov = registry_text(HKEY_LOCAL_MACHINE, key_path, L"ProviderName");
    if (prov) {
      _snwprintf(mfr, mfr_cap - 1, L"%ls", prov);
      mfr[mfr_cap - 1] = 0;
      wb_free(prov);
    }
    WCHAR ndi_path[280];
    _snwprintf(ndi_path, RTL_NUMBER_OF(ndi_path) - 1, L"%ls\\Ndi", key_path);
    ndi_path[RTL_NUMBER_OF(ndi_path) - 1] = 0;
    WCHAR *s = registry_text(HKEY_LOCAL_MACHINE, ndi_path, L"Service");
    if (s) {
      _snwprintf(svc, svc_cap - 1, L"%ls", s);
      svc[svc_cap - 1] = 0;
      wb_free(s);
    }
    WCHAR driver_val[128];
    _snwprintf(
      driver_val, RTL_NUMBER_OF(driver_val) - 1,
      L"{4d36e972-e325-11ce-bfc1-08002be10318}\\%ls", sub);
    driver_val[RTL_NUMBER_OF(driver_val) - 1] = 0;
    find_net_pnp_instance(driver_val, pnp, pnp_cap);
    if (!pnp[0]) {
      WCHAR *cid = registry_text(
        HKEY_LOCAL_MACHINE, key_path, L"MatchingDeviceId");
      if (!cid) {
        cid = registry_text(HKEY_LOCAL_MACHINE, key_path, L"ComponentId");
      }
      if (cid) {
        _snwprintf(pnp, pnp_cap - 1, L"%ls", cid);
        pnp[pnp_cap - 1] = 0;
        wb_free(cid);
      }
    }
    break;
  }
  RegCloseKey(cls);
}

static BYTE *load_adapters_addresses(ULONG flags, HMODULE *iph_out)
{
  typedef ULONG (WINAPI *GET_AA_FN)(ULONG, ULONG, PVOID, PVOID, PULONG);
  HMODULE iph = LoadLibraryW(L"iphlpapi.dll");
  if (!iph) {
    return nullptr;
  }
  GET_AA_FN get_aa =
    (GET_AA_FN)(void *)GetProcAddress(iph, "GetAdaptersAddresses");
  if (!get_aa) {
    FreeLibrary(iph);
    return nullptr;
  }
  ULONG size = 16384;
  BYTE *buf = wb_alloc(size);
  if (!buf) {
    FreeLibrary(iph);
    return nullptr;
  }
  ULONG err = get_aa(0, flags, nullptr, buf, &size);
  if (err == 111) {
    wb_free(buf);
    buf = wb_alloc(size);
    if (buf) {
      err = get_aa(0, flags, nullptr, buf, &size);
    }
  }
  if (!buf || err != 0) {
    wb_free(buf);
    FreeLibrary(iph);
    return nullptr;
  }
  *iph_out = iph;
  return buf;
}

static BOOL format_sockaddr_ip(const SOCKET_ADDRESS *sa, WCHAR *out, ULONG cap)
{
  if (!sa || !sa->lpSockaddr || sa->iSockaddrLength < 2) {
    return FALSE;
  }
  USHORT fam = sa->lpSockaddr->sa_family;
  if (fam == 2 && sa->iSockaddrLength >= 8) {
    const BYTE *b = (const BYTE *)sa->lpSockaddr + 4;
    _snwprintf(out, cap - 1, L"%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    out[cap - 1] = 0;
    return TRUE;
  }
  if (fam == 23 && sa->iSockaddrLength >= 24) {
    const BYTE *b = (const BYTE *)sa->lpSockaddr + 8;
    USHORT w[8];
    for (int i = 0; i < 8; i++) {
      w[i] = (USHORT)((b[i * 2] << 8) | b[i * 2 + 1]);
    }
    int best_at = -1, best_len = 0, cur_at = -1, cur_len = 0;
    for (int i = 0; i < 8; i++) {
      if (w[i] == 0) {
        if (cur_at < 0) {
          cur_at = i;
        }
        cur_len++;
        if (cur_len > best_len) {
          best_at = cur_at;
          best_len = cur_len;
        }
      }
      else {
        cur_at = -1;
        cur_len = 0;
      }
    }
    if (best_len < 2) {
      best_at = -1;
    }
    WCHAR *p = out;
    WCHAR *end = out + cap - 1;
    for (int i = 0; i < 8 && p < end;) {
      if (i == best_at) {
        if (p + 2 <= end) {
          *p++ = L':';
          *p++ = L':';
        }
        i += best_len;
        continue;
      }
      if (i > 0 && !(best_at >= 0 && i == best_at + best_len)) {
        if (p + 1 <= end) {
          *p++ = L':';
        }
      }
      int n = _snwprintf(p, (SIZE_T)(end - p), L"%x", w[i]);
      if (n > 0) {
        p += n;
      }
      i++;
    }
    *p = 0;
    return TRUE;
  }
  return FALSE;
}

static void format_ipv4_mask(UINT8 prefix, WCHAR *out, ULONG cap)
{
  ULONG mask = prefix == 0 ? 0u : (prefix >= 32 ? 0xFFFFFFFFu :
    ~((1u << (32 - prefix)) - 1u));
  _snwprintf(
    out, cap - 1, L"%u.%u.%u.%u", (mask >> 24) & 0xFFu, (mask >> 16) & 0xFFu,
    (mask >> 8) & 0xFFu, mask & 0xFFu);
  out[cap - 1] = 0;
}

static BOOL netadapter_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  HMODULE iph = nullptr;
  BYTE *buf = load_adapters_addresses(GAA_FLAG_INCLUDE_PREFIX, &iph);
  if (!buf) {
    return TRUE;
  }
  typedef DWORD (NETIOAPI_API_ *GET_IF_ENTRY2_FN)(PMIB_IF_ROW2);
  GET_IF_ENTRY2_FN get_if2 =
    (GET_IF_ENTRY2_FN)GetProcAddress(iph, "GetIfEntry2");
  BOOL more = TRUE;
  ULONG seq = 0;
  for (const IP_ADAPTER_ADDRESSES_LH *a =
         (const IP_ADAPTER_ADDRESSES_LH *)buf;
       a && more; a = a->Next) {
    if (a->IfType == 24) {
      continue;
    }
    WObj *o = wo_spawn(c);
    WCHAR devid[16], guid[64] = {}, mac[32] = {};
    WCHAR pnp[256] = {}, mfr[128] = {}, svc[64] = {};
    ULONG reg_idx = 0;
    BOOL has_idx = FALSE;
    widen_trim(guid, RTL_NUMBER_OF(guid), a->AdapterName);
    if (a->PhysicalAddressLength == 6) {
      _snwprintf(
        mac, RTL_NUMBER_OF(mac) - 1, L"%02X:%02X:%02X:%02X:%02X:%02X",
        a->PhysicalAddress[0], a->PhysicalAddress[1], a->PhysicalAddress[2],
        a->PhysicalAddress[3], a->PhysicalAddress[4], a->PhysicalAddress[5]);
      mac[RTL_NUMBER_OF(mac) - 1] = 0;
    }
    net_class_info(
      guid, pnp, RTL_NUMBER_OF(pnp), mfr, RTL_NUMBER_OF(mfr), svc,
      RTL_NUMBER_OF(svc), &reg_idx, &has_idx);
    ULONG idx = has_idx ? reg_idx : seq;
    seq++;
    _snwprintf(devid, RTL_NUMBER_OF(devid) - 1, L"%lu", (unsigned long)idx);
    devid[RTL_NUMBER_OF(devid) - 1] = 0;
    const WCHAR *desc = a->Description ? a->Description : L"";
    WCHAR *caption = wb_format(L"[%08lu] %s", (unsigned long)idx, desc);

    put_str(o, L"DeviceID", devid);
    put_uint(o, L"Index", idx);
    put_uint(o, L"InterfaceIndex", a->IfIndex);
    put_str(o, L"Name", desc);
    put_str(o, L"ProductName", desc);
    put_str(o, L"Caption", caption);
    put_str(o, L"Description", desc);
    put_str(o, L"GUID", guid);
    put_str(o, L"NetConnectionID", a->FriendlyName ? a->FriendlyName : L"");
    if (mac[0]) {
      put_str(o, L"MACAddress", mac);
    }
    if (pnp[0]) {
      put_str(o, L"PNPDeviceID", pnp);
    }
    if (mfr[0]) {
      put_str(o, L"Manufacturer", mfr);
    }
    if (svc[0]) {
      put_str(o, L"ServiceName", svc);
    }
    if (a->IfType == 71) {
      put_str(o, L"AdapterType", L"Wireless");
      put_uint(o, L"AdapterTypeID", 9);
    }
    else if (a->IfType == 6) {
      put_str(o, L"AdapterType", L"Ethernet 802.3");
      put_uint(o, L"AdapterTypeID", 0);
    }
    else if (a->IfType == 131 || a->IfType == 53) {
      put_str(o, L"AdapterType", L"Tunnel");
      put_uint(o, L"AdapterTypeID", 15);
    }
    BOOL physical = a->PhysicalAddressLength == 6;
    BOOL enabled = a->OperStatus == IfOperStatusUp;
    if (get_if2) {
      MIB_IF_ROW2 row;
      memset(&row, 0, sizeof(row));
      row.InterfaceLuid = a->Luid;
      row.InterfaceIndex = a->IfIndex;
      if (get_if2(&row) == NO_ERROR) {
        physical = row.InterfaceAndOperStatusFlags.HardwareInterface != 0;
        enabled = row.AdminStatus == NET_IF_ADMIN_STATUS_UP;
      }
    }
    put_bool(o, L"PhysicalAdapter", physical);
    put_bool(o, L"NetEnabled", enabled);
    put_uint(
      o, L"NetConnectionStatus", a->OperStatus == IfOperStatusUp ? 2 : 7);
    put_uint(o, L"Speed", a->TransmitLinkSpeed);
    put_str(o, L"Status", L"OK");
    put_str(o, L"SystemName", computer_name());
    put_str(o, L"CreationClassName", L"Win32_NetworkAdapter");
    put_str(o, L"SystemCreationClassName", L"Win32_ComputerSystem");
    wb_free(caption);
    more = emit(context, o);
    wo_free(o);
  }
  wb_free(buf);
  FreeLibrary(iph);
  return more;
}

static BOOL netconfig_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  HMODULE iph = nullptr;
  BYTE *buf = load_adapters_addresses(
    GAA_FLAG_INCLUDE_PREFIX | GAA_FLAG_INCLUDE_GATEWAYS, &iph);
  if (!buf) {
    return TRUE;
  }
  BOOL more = TRUE;
  ULONG seq = 0;
  for (const IP_ADAPTER_ADDRESSES_LH *a =
         (const IP_ADAPTER_ADDRESSES_LH *)buf;
       a && more; a = a->Next) {
    if (a->IfType == 24) {
      continue;
    }
    WObj *o = wo_spawn(c);
    WCHAR guid[64] = {}, mac[32] = {};
    WCHAR pnp[256] = {}, mfr[128] = {}, svc[64] = {};
    ULONG reg_idx = 0;
    BOOL has_idx = FALSE;
    widen_trim(guid, RTL_NUMBER_OF(guid), a->AdapterName);
    if (a->PhysicalAddressLength == 6) {
      _snwprintf(
        mac, RTL_NUMBER_OF(mac) - 1, L"%02X:%02X:%02X:%02X:%02X:%02X",
        a->PhysicalAddress[0], a->PhysicalAddress[1], a->PhysicalAddress[2],
        a->PhysicalAddress[3], a->PhysicalAddress[4], a->PhysicalAddress[5]);
      mac[RTL_NUMBER_OF(mac) - 1] = 0;
    }
    net_class_info(
      guid, pnp, RTL_NUMBER_OF(pnp), mfr, RTL_NUMBER_OF(mfr), svc,
      RTL_NUMBER_OF(svc), &reg_idx, &has_idx);
    ULONG idx = has_idx ? reg_idx : seq;
    seq++;

    WCHAR ips[16][64], masks[16][64], gws[8][64], dnss[8][64];
    const WCHAR *ip_ptrs[16], *mask_ptrs[16], *gw_ptrs[8], *dns_ptrs[8];
    UINT ip_cnt = 0, gw_cnt = 0, dns_cnt = 0;

    for (const IP_ADAPTER_UNICAST_ADDRESS_LH *u = a->FirstUnicastAddress;
         u && ip_cnt < RTL_NUMBER_OF(ips); u = u->Next) {
      if (!format_sockaddr_ip(
            &u->Address, ips[ip_cnt], RTL_NUMBER_OF(ips[0]))) {
        continue;
      }
      if (u->Address.lpSockaddr->sa_family == 2) {
        format_ipv4_mask(
          u->OnLinkPrefixLength, masks[ip_cnt], RTL_NUMBER_OF(masks[0]));
      }
      else {
        _snwprintf(
          masks[ip_cnt], RTL_NUMBER_OF(masks[0]) - 1, L"%u",
          (unsigned)u->OnLinkPrefixLength);
        masks[ip_cnt][RTL_NUMBER_OF(masks[0]) - 1] = 0;
      }
      ip_ptrs[ip_cnt] = ips[ip_cnt];
      mask_ptrs[ip_cnt] = masks[ip_cnt];
      ip_cnt++;
    }

    if (a->Length >= offsetof(IP_ADAPTER_ADDRESSES_LH, FirstGatewayAddress) +
                       sizeof(a->FirstGatewayAddress)) {
      for (const IP_ADAPTER_GATEWAY_ADDRESS_LH *g = a->FirstGatewayAddress;
           g && gw_cnt < RTL_NUMBER_OF(gws); g = g->Next) {
        if (format_sockaddr_ip(
              &g->Address, gws[gw_cnt], RTL_NUMBER_OF(gws[0]))) {
          gw_ptrs[gw_cnt] = gws[gw_cnt];
          gw_cnt++;
        }
      }
    }

    for (const IP_ADAPTER_DNS_SERVER_ADDRESS_XP *d = a->FirstDnsServerAddress;
         d && dns_cnt < RTL_NUMBER_OF(dnss); d = d->Next) {
      if (format_sockaddr_ip(
            &d->Address, dnss[dns_cnt], RTL_NUMBER_OF(dnss[0]))) {
        dns_ptrs[dns_cnt] = dnss[dns_cnt];
        dns_cnt++;
      }
    }

    BOOL ip_enabled = a->OperStatus == IfOperStatusUp && ip_cnt > 0;
    BOOL dhcp_enabled = (a->Flags & IP_ADAPTER_DHCP_ENABLED) != 0;
    WCHAR *caption = wb_format(
      L"[%08lu] %s", (unsigned long)idx, a->Description ? a->Description : L"");
    put_str(o, L"Caption", caption);
    put_str(o, L"Description", a->Description ? a->Description : L"");
    put_str(o, L"SettingID", guid);
    put_uint(o, L"Index", idx);
    put_uint(o, L"InterfaceIndex", a->IfIndex);
    if (mac[0]) {
      put_str(o, L"MACAddress", mac);
    }
    put_bool(o, L"IPEnabled", ip_enabled);
    put_bool(o, L"DHCPEnabled", dhcp_enabled);
    if (ip_cnt) {
      put_strings(o, L"IPAddress", ip_ptrs, ip_cnt);
      put_strings(o, L"IPSubnet", mask_ptrs, ip_cnt);
    }
    if (gw_cnt) {
      put_strings(o, L"DefaultIPGateway", gw_ptrs, gw_cnt);
    }
    if (dns_cnt) {
      put_strings(o, L"DNSServerSearchOrder", dns_ptrs, dns_cnt);
    }
    if (a->DnsSuffix && a->DnsSuffix[0]) {
      put_str(o, L"DNSDomain", a->DnsSuffix);
    }
    if (dhcp_enabled && guid[0]) {
      WCHAR dhcp_srv[64] = {};
      if (a->Length >= offsetof(IP_ADAPTER_ADDRESSES_LH, Dhcpv4Server) +
                         sizeof(a->Dhcpv4Server)) {
        format_sockaddr_ip(&a->Dhcpv4Server, dhcp_srv, RTL_NUMBER_OF(dhcp_srv));
      }
      WCHAR if_key[192];
      _snwprintf(
        if_key, RTL_NUMBER_OF(if_key) - 1,
        L"SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters"
        L"\\Interfaces\\%ls",
        guid);
      if_key[RTL_NUMBER_OF(if_key) - 1] = 0;
      if (!dhcp_srv[0] || !wcscmp(dhcp_srv, L"0.0.0.0")) {
        WCHAR *reg_srv = registry_text(
          HKEY_LOCAL_MACHINE, if_key, L"DhcpServer");
        if (reg_srv && reg_srv[0] && wcscmp(reg_srv, L"0.0.0.0") != 0 &&
            wcscmp(reg_srv, L"255.255.255.255") != 0) {
          _snwprintf(dhcp_srv, RTL_NUMBER_OF(dhcp_srv) - 1, L"%ls", reg_srv);
          dhcp_srv[RTL_NUMBER_OF(dhcp_srv) - 1] = 0;
        }
        wb_free(reg_srv);
      }
      if (dhcp_srv[0] && wcscmp(dhcp_srv, L"0.0.0.0") != 0) {
        put_str(o, L"DHCPServer", dhcp_srv);
      }
      DWORD obtained = 0, expires = 0, lease = 0;
      registry_dword(
        HKEY_LOCAL_MACHINE, if_key, L"LeaseObtainedTime", &obtained);
      registry_dword(
        HKEY_LOCAL_MACHINE, if_key, L"LeaseTerminatesTime", &expires);
      registry_dword(HKEY_LOCAL_MACHINE, if_key, L"Lease", &lease);
      if (obtained) {
        put_unix_datetime(o, L"DHCPLeaseObtained", obtained);
        if (!expires && lease) {
          expires = obtained + lease;
        }
      }
      if (expires) {
        put_unix_datetime(o, L"DHCPLeaseExpires", expires);
      }
    }
    if (ip_enabled) {
      put_str(o, L"DNSHostName", computer_name());
      put_str(o, L"DatabasePath", L"%SystemRoot%\\System32\\drivers\\etc");
      put_uint(o, L"MTU", a->Mtu);
      if (a->Length >= offsetof(IP_ADAPTER_ADDRESSES_LH, Ipv4Metric) +
                         sizeof(a->Ipv4Metric)) {
        put_uint(o, L"IPConnectionMetric", a->Ipv4Metric);
      }
    }
    if (svc[0]) {
      put_str(o, L"ServiceName", svc);
    }
    wb_free(caption);
    more = emit(context, o);
    wo_free(o);
  }
  wb_free(buf);
  FreeLibrary(iph);
  return more;
}

/* --- ROOT\WMI MSSmBios_RawSMBiosTables --- */

static BOOL rawsmbios_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  SMB_RAW smb;
  if (!rsmb_load(&smb)) {
    return TRUE;
  }
  WObj *o = wo_spawn(c);
  put_str(o, L"InstanceName", L"SMBiosData");
  put_bool(o, L"Active", TRUE);
  put_bool(o, L"Used20CallingMethod", smb.Used20 != 0);
  put_uint(o, L"SmbiosMajorVersion", smb.Major);
  put_uint(o, L"SmbiosMinorVersion", smb.Minor);
  put_uint(o, L"DmiRevision", smb.DmiRev);
  put_uint(o, L"Size", smb.Len);
  put_bytes(o, L"SMBiosData", smb.Buf, smb.Len);
  rsmb_free(&smb);
  BOOL more = emit(context, o);
  wo_free(o);
  return more;
}

/* --- Win32_Tpm --- */

#define IOCTL_TPM_SUBMIT_RAW 0x0022C0C0u
#define IOCTL_TPM_GET_DEVICEINFO 0x0022C01Cu

typedef struct TPM_PROPS {
  BOOL present;
  BOOL enabled;
  BOOL activated;
  BOOL owned;
  BOOL ready;
  BOOL ek_present;
  BOOL locked_out;
  BOOL auto_prov;
  BOOL owner_allowed;
  ULONG version;
  ULONG family;
  ULONG level;
  ULONG revision;
  ULONG manufacturer_id;
  ULONG fw1;
  ULONG fw2;
  ULONG vendor_str[4];
} TPM_PROPS;

static ULONG be32(const BYTE *p)
{
  return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) |
    ((ULONG)p[2] << 8) | p[3];
}

static BOOL tpm_handle_present(HANDLE h, ULONG handle)
{
  BYTE cap_cmd[22] = {
    0x80, 0x01, 0x00, 0x00, 0x00, 0x16, 0x00, 0x00, 0x01, 0x7A,
    0x00, 0x00, 0x00, 0x01,
    (BYTE)(handle >> 24), (BYTE)(handle >> 16),
    (BYTE)(handle >> 8), (BYTE)handle,
    0x00, 0x00, 0x00, 0x01,
  };
  BYTE rsp[256] = {};
  DWORD got = 0;
  if (DeviceIoControl(
        h, IOCTL_TPM_SUBMIT_RAW, cap_cmd, sizeof(cap_cmd), rsp, sizeof(rsp),
        &got, nullptr) && got >= 23 && be32(rsp + 6) == 0 &&
      be32(rsp + 15) >= 1 && be32(rsp + 19) == handle) {
    return TRUE;
  }
  BYTE pub_cmd[14] = {
    0x80, 0x01, 0x00, 0x00, 0x00, 0x0E, 0x00, 0x00, 0x01, 0x73,
    (BYTE)(handle >> 24), (BYTE)(handle >> 16),
    (BYTE)(handle >> 8), (BYTE)handle,
  };
  got = 0;
  if (DeviceIoControl(
        h, IOCTL_TPM_SUBMIT_RAW, pub_cmd, sizeof(pub_cmd), rsp, sizeof(rsp),
        &got, nullptr) && got >= 12 && be32(rsp + 6) == 0) {
    return TRUE;
  }
  return FALSE;
}

static BOOL tpm_query_props(TPM_PROPS *out)
{
  memset(out, 0, sizeof(*out));
  HANDLE h = CreateFileW(
    L"\\\\.\\TPM", GENERIC_READ | GENERIC_WRITE,
    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    return FALSE;
  }

  struct {
    ULONG structVersion;
    ULONG tpmVersion;
    ULONG tpmInterfaceType;
    ULONG tpmImpRevision;
  } dev_info = {};
  DWORD got = 0;
  if (!DeviceIoControl(
        h, IOCTL_TPM_GET_DEVICEINFO, nullptr, 0, &dev_info, sizeof(dev_info),
        &got, nullptr) || got < sizeof(dev_info) || !dev_info.tpmVersion) {
    CloseHandle(h);
    return FALSE;
  }
  out->present = TRUE;
  out->version = dev_info.tpmVersion;

  BYTE cmd[22] = {
    0x80, 0x01, 0x00, 0x00, 0x00, 0x16, 0x00, 0x00, 0x01, 0x7A,
    0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x20,
  };
  BYTE rsp[512] = {};
  if (DeviceIoControl(
        h, IOCTL_TPM_SUBMIT_RAW, cmd, sizeof(cmd), rsp, sizeof(rsp), &got,
        nullptr) && got >= 19 && be32(rsp + 6) == 0) {
    ULONG count = be32(rsp + 15);
    ULONG pos = 19;
    for (ULONG i = 0; i < count && pos + 8 <= got; i++, pos += 8) {
      ULONG prop = be32(rsp + pos);
      ULONG val = be32(rsp + pos + 4);
      switch (prop) {
        case 0x100:
          out->family = val;
          break;
        case 0x101:
          out->level = val;
          break;
        case 0x102:
          out->revision = val;
          break;
        case 0x105:
          out->manufacturer_id = val;
          break;
        case 0x106:
        case 0x107:
        case 0x108:
        case 0x109:
          out->vendor_str[prop - 0x106] = val;
          break;
        case 0x10B:
          out->fw1 = val;
          break;
        case 0x10C:
          out->fw2 = val;
          break;
        default:
          break;
      }
    }
  }

  out->ek_present = tpm_handle_present(h, 0x81010001u);

  BOOL has_perm = FALSE, has_startup = FALSE;
  ULONG perm = 0, startup = 0;
  BYTE perm_cmd[22] = {
    0x80, 0x01, 0x00, 0x00, 0x00, 0x16, 0x00, 0x00, 0x01, 0x7A,
    0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x02,
  };
  got = 0;
  if (DeviceIoControl(
        h, IOCTL_TPM_SUBMIT_RAW, perm_cmd, sizeof(perm_cmd), rsp, sizeof(rsp),
        &got, nullptr) && got >= 19 && be32(rsp + 6) == 0) {
    ULONG count = be32(rsp + 15);
    ULONG pos = 19;
    for (ULONG i = 0; i < count && pos + 8 <= got; i++, pos += 8) {
      ULONG prop = be32(rsp + pos);
      ULONG val = be32(rsp + pos + 4);
      if (prop == 0x200) {
        perm = val;
        has_perm = TRUE;
      }
      else if (prop == 0x201) {
        startup = val;
        has_startup = TRUE;
      }
    }
  }
  CloseHandle(h);

  DWORD enabled_state = 1;
  registry_dword(
    HKEY_LOCAL_MACHINE,
    L"SYSTEM\\CurrentControlSet\\Services\\TPM\\WMI\\AdminTpmActions",
    L"TpmEnabledState", &enabled_state);
  out->enabled = enabled_state != 0;

  DWORD no_auto = 0;
  registry_dword(
    HKEY_LOCAL_MACHINE,
    L"SYSTEM\\CurrentControlSet\\Services\\TPM\\WMI\\Admin",
    L"NoAutoProvisioning", &no_auto);
  out->auto_prov = no_auto == 0;
  out->owner_allowed = out->enabled;
  out->locked_out = has_perm ? ((perm & 0x200u) != 0) : FALSE;
  out->activated = out->enabled && (!has_startup || (startup & 0x06u) != 0);
  if (has_perm) {
    out->owned = out->enabled && (((perm & 0x07u) != 0) || out->ek_present);
  }
  else {
    out->owned = out->enabled && out->ek_present;
  }
  out->ready = out->enabled && out->activated && out->owned && !out->locked_out;
  return TRUE;
}

static void be32_to_ascii(ULONG v, WCHAR *dst, ULONG *pos, ULONG cap)
{
  for (int shift = 24; shift >= 0; shift -= 8) {
    BYTE ch = (BYTE)((v >> shift) & 0xFFu);
    if (ch >= 0x20 && ch < 0x7F && *pos + 1 < cap) {
      dst[(*pos)++] = ch;
    }
  }
}

static BOOL tpm_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  TPM_PROPS tp;
  if (!tpm_query_props(&tp)) {
    return TRUE;
  }

  WCHAR fam_txt[8] = L"2.0";
  if (tp.family) {
    ULONG p = 0;
    be32_to_ascii(tp.family, fam_txt, &p, RTL_NUMBER_OF(fam_txt));
    fam_txt[p] = 0;
    if (!fam_txt[0]) {
      wcscpy(fam_txt, L"2.0");
    }
  }
  ULONG rev = tp.revision ? tp.revision : 138;
  WCHAR spec[64];
  _snwprintf(
    spec, RTL_NUMBER_OF(spec) - 1, L"%ls, %lu, %lu.%02lu", fam_txt,
    (unsigned long)tp.level, (unsigned long)(rev / 100),
    (unsigned long)(rev % 100));
  spec[RTL_NUMBER_OF(spec) - 1] = 0;

  WCHAR mfr_txt[8] = {};
  if (tp.manufacturer_id) {
    ULONG p = 0;
    be32_to_ascii(tp.manufacturer_id, mfr_txt, &p, RTL_NUMBER_OF(mfr_txt));
    while (p && mfr_txt[p - 1] == L' ') {
      p--;
    }
    mfr_txt[p] = 0;
  }

  WCHAR vinfo[24] = {};
  ULONG vp = 0;
  for (int i = 0; i < 4; i++) {
    if (tp.vendor_str[i]) {
      be32_to_ascii(tp.vendor_str[i], vinfo, &vp, RTL_NUMBER_OF(vinfo));
    }
  }
  while (vp && vinfo[vp - 1] == L' ') {
    vp--;
  }
  vinfo[vp] = 0;

  ULONG fw1_hi = tp.fw1 >> 16;
  ULONG fw1_lo = tp.fw1 & 0xFFFFu;
  ULONG fw2_hi = tp.fw2 >> 16;
  ULONG fw2_lo = tp.fw2 & 0xFFFFu;
  WCHAR mver[32], mver_full[64];
  _snwprintf(
    mver, RTL_NUMBER_OF(mver) - 1, L"%lu.%lu", (unsigned long)fw1_hi,
    (unsigned long)fw1_lo);
  mver[RTL_NUMBER_OF(mver) - 1] = 0;
  _snwprintf(
    mver_full, RTL_NUMBER_OF(mver_full) - 1, L"%lu.%lu.%lu.%lu",
    (unsigned long)fw1_hi, (unsigned long)fw1_lo, (unsigned long)fw2_hi,
    (unsigned long)fw2_lo);
  mver_full[RTL_NUMBER_OF(mver_full) - 1] = 0;

  WObj *o = wo_spawn(c);
  put_bool(o, L"IsActivated_InitialValue", tp.activated);
  put_bool(o, L"IsEnabled_InitialValue", tp.enabled);
  put_bool(o, L"IsOwned_InitialValue", tp.owned);
  put_str(o, L"SpecVersion", spec);
  put_uint(o, L"ManufacturerId", tp.manufacturer_id);
  put_str(o, L"ManufacturerIdTxt", mfr_txt);
  put_str(o, L"ManufacturerVersion", mver);
  put_str(o, L"ManufacturerVersionFull20", mver_full);
  put_str(o, L"ManufacturerVersionInfo", vinfo);
  put_str(o, L"PhysicalPresenceVersionInfo", L"1.3");
  BOOL more = emit(context, o);
  wo_free(o);
  return more;
}

static HRESULT tpm_method(
  WNs *ns, const WCHAR *key, const WCHAR *method, WObj *in, WObj **out)
{
  (void)key;
  (void)in;
  TPM_PROPS tp;
  if (!tpm_query_props(&tp)) {
    return WBEM_E_NOT_FOUND;
  }
  WObj *cls = wr_find_class(ns, L"Win32_Tpm");
  WMeth *m = cls ? wo_meth(cls, method) : nullptr;
  if (!m) {
    return WBEM_E_INVALID_METHOD;
  }
  WObj *res = m->out
    ? wo_spawn(m->out)
    : wo_new(FALSE, L"__PARAMETERS", nullptr);
  put_uint(res, L"ReturnValue", 0);
  if (wb_eq(method, L"IsActivated")) {
    put_bool(res, L"IsActivated", tp.activated);
  }
  else if (wb_eq(method, L"IsEnabled")) {
    put_bool(res, L"IsEnabled", tp.enabled);
  }
  else if (wb_eq(method, L"IsOwned")) {
    put_bool(res, L"IsOwned", tp.owned);
  }
  else if (wb_eq(method, L"IsReady")) {
    put_bool(res, L"IsReady", tp.ready);
  }
  else if (wb_eq(method, L"IsReadyInformation")) {
    ULONG info = 0;
    if (!tp.ready) {
      if (tp.locked_out) {
        info |= 0x00000040u;
      }
      if (!tp.owned) {
        info |= 0x00000004u;
      }
      if (!tp.enabled || !tp.activated) {
        info |= 0x00000001u;
      }
    }
    put_bool(res, L"IsReady", tp.ready);
    put_uint(res, L"Information", info);
  }
  else if (wb_eq(method, L"GetPhysicalPresenceVersionInfo")) {
    put_str(res, L"PhysicalPresenceVersionInfo", L"1.3");
  }
  else if (wb_eq(method, L"GetTpmTestResult")) {
    put_uint(res, L"TestResult", 0);
  }
  else if (wb_eq(method, L"IsEndorsementKeyPairPresent")) {
    put_bool(res, L"IsEndorsementKeyPairPresent", tp.ek_present);
  }
  else if (wb_eq(method, L"IsSrkAuthCompatible")) {
    put_bool(res, L"IsSrkAuthCompatible", TRUE);
  }
  else if (wb_eq(method, L"IsAutoProvisioningEnabled")) {
    put_bool(res, L"IsAutoProvisioningEnabled", tp.auto_prov);
  }
  else if (wb_eq(method, L"IsLockedOut")) {
    put_bool(res, L"IsLockedOut", tp.locked_out);
  }
  else if (wb_eq(method, L"IsOwnershipAllowed")) {
    put_bool(res, L"IsOwnershipAllowed", tp.owner_allowed);
  }
  else {
    wo_free(res);
    return WBEM_E_INVALID_METHOD;
  }
  *out = res;
  return S_OK;
}

static BOOL deviceguard_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  struct {
    GUID BootIdentifier;
    ULONG FirmwareType;
    ULONG Reserved;
    ULONGLONG BootFlags;
  } boot_env = {};
  ULONG ret = 0;
  NtQuerySystemInformation(
    (SYSTEM_INFORMATION_CLASS)90, &boot_env, sizeof(boot_env), &ret);

  struct {
    UCHAR HypervisorConnected;
    UCHAR HypervisorDebugEnabled;
    UCHAR HypervisorPresent;
    UCHAR SchedulerType;
    ULONG Reserved;
    ULONGLONG Enlightenments;
  } hv_info = {};
  NtQuerySystemInformation(
    (SYSTEM_INFORMATION_CLASS)91, &hv_info, sizeof(hv_info), &ret);

  struct {
    ULONG Length;
    ULONG CodeIntegrityOptions;
  } ci_info = {8u, 0u};
  NtQuerySystemInformation(
    (SYSTEM_INFORMATION_CLASS)103, &ci_info, sizeof(ci_info), &ret);

  struct {
    UCHAR SecureBootEnabled;
    UCHAR SecureBootCapable;
  } sb_info = {};
  if (NtQuerySystemInformation(
        (SYSTEM_INFORMATION_CLASS)145, &sb_info, sizeof(sb_info), &ret) != 0) {
    DWORD sb_reg = 0;
    if (registry_dword(
          HKEY_LOCAL_MACHINE,
          L"SYSTEM\\CurrentControlSet\\Control\\SecureBoot\\State",
          L"UEFISecureBootEnabled", &sb_reg) && sb_reg) {
      sb_info.SecureBootEnabled = 1;
      sb_info.SecureBootCapable = 1;
    }
  }

  struct {
    ULONG Options;
    ULONG HVCIOptions;
    ULONGLONG Version;
    GUID PolicyGuid;
  } ci_pol = {};
  NtQuerySystemInformation(
    (SYSTEM_INFORMATION_CLASS)164, &ci_pol, sizeof(ci_pol), &ret);

  struct {
    UCHAR Flags0;
    UCHAR Flags1;
    UCHAR Flags2;
    UCHAR Reserved0[5];
    ULONGLONG SpareFlags2;
  } ium = {};
  NtQuerySystemInformation(
    (SYSTEM_INFORMATION_CLASS)165, &ium, sizeof(ium), &ret);

  BOOL cg_running = FALSE;
  HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  if (ntdll) {
    typedef NTSTATUS(NTAPI *NT_QSI_EX)(
      SYSTEM_INFORMATION_CLASS, PVOID, ULONG, PVOID, ULONG, PULONG);
    NT_QSI_EX qsi_ex = (NT_QSI_EX)(void *)GetProcAddress(
      ntdll, "NtQuerySystemInformationEx");
    if (qsi_ex) {
      ULONGLONG cg_id = 1;
      UCHAR ium_cg[16] = {};
      if (qsi_ex((SYSTEM_INFORMATION_CLASS)165, &cg_id, sizeof(cg_id),
                 ium_cg, sizeof(ium_cg), &ret) == 0) {
        cg_running = (ium_cg[1] & 0x01u) != 0;
      }
    }
  }

  struct {
    UCHAR DmaProtectionsAvailable;
    UCHAR DmaProtectionsInUse;
    UCHAR HardwareMbecAvailable;
    UCHAR ApicVirtualizationAvailable;
  } vsm_prot = {};
  NtQuerySystemInformation(
    (SYSTEM_INFORMATION_CLASS)169, &vsm_prot, sizeof(vsm_prot), &ret);

  BOOL access_vsm = FALSE;
  BOOL base_virt_hw = FALSE;
  BOOL vm_iso_bit = FALSE;
  ULONG vm_iso_type = 0;
#if defined(__x86_64__) || defined(__i386__)
  unsigned int leaf1[4] = {};
  __asm__ volatile(
    "cpuid"
    : "=a"(leaf1[0]), "=b"(leaf1[1]), "=c"(leaf1[2]), "=d"(leaf1[3])
    : "a"(1), "c"(0));
  if ((leaf1[2] >> 31) != 0) {
    unsigned int hv0[4] = {};
    __asm__ volatile(
      "cpuid"
      : "=a"(hv0[0]), "=b"(hv0[1]), "=c"(hv0[2]), "=d"(hv0[3])
      : "a"(0x40000000u), "c"(0));
    if (hv0[0] >= 0x40000003u) {
      unsigned int hv3[4] = {};
      __asm__ volatile(
        "cpuid"
        : "=a"(hv3[0]), "=b"(hv3[1]), "=c"(hv3[2]), "=d"(hv3[3])
        : "a"(0x40000003u), "c"(0));
      access_vsm = (hv3[1] & (1u << 16)) != 0;
      vm_iso_bit = (hv3[1] & (1u << 22)) != 0;
      if (vm_iso_bit && hv0[0] >= 0x4000000Cu) {
        unsigned int hvc[4] = {};
        __asm__ volatile(
          "cpuid"
          : "=a"(hvc[0]), "=b"(hvc[1]), "=c"(hvc[2]), "=d"(hvc[3])
          : "a"(0x4000000Cu), "c"(0));
        vm_iso_type = hvc[1] & 0xFu;
      }
    }
  }
  else {
    if (leaf1[2] & (1u << 5)) {
      base_virt_hw = TRUE;
    }
    unsigned int ext0[4] = {};
    __asm__ volatile(
      "cpuid"
      : "=a"(ext0[0]), "=b"(ext0[1]), "=c"(ext0[2]), "=d"(ext0[3])
      : "a"(0x80000000u), "c"(0));
    if (ext0[0] >= 0x80000001u) {
      unsigned int ext1[4] = {};
      __asm__ volatile(
        "cpuid"
        : "=a"(ext1[0]), "=b"(ext1[1]), "=c"(ext1[2]), "=d"(ext1[3])
        : "a"(0x80000001u), "c"(0));
      if (ext1[2] & (1u << 2)) {
        base_virt_hw = TRUE;
      }
    }
  }
#endif

  BOOL has_mor = FALSE;
  {
    static const WCHAR mor_str[] = L"MemoryOverwriteRequestControlLock";
    UNICODE_STRING mor_name = {
      sizeof(mor_str) - sizeof(WCHAR),
      sizeof(mor_str),
      (PWSTR)mor_str,
    };
    GUID mor_guid = {
      0xBB983CCFu, 0x151Du, 0x40E1u,
      {0xA0u, 0x7Bu, 0x4Au, 0x17u, 0xBEu, 0x16u, 0x82u, 0x92u},
    };
    typedef NTSTATUS(NTAPI *RTL_ADJ_PRIV)(ULONG, BOOLEAN, BOOLEAN, PBOOLEAN);
    RTL_ADJ_PRIV adj_priv = ntdll
      ? (RTL_ADJ_PRIV)(void *)GetProcAddress(ntdll, "RtlAdjustPrivilege")
      : nullptr;
    BOOLEAN had_priv = FALSE;
    BOOL toggled_priv = FALSE;
    if (adj_priv && adj_priv(22u, TRUE, FALSE, &had_priv) == 0 && !had_priv) {
      toggled_priv = TRUE;
    }
    UCHAR mor_val = 0;
    ULONG mor_len = sizeof(mor_val);
    ULONG mor_attr = 0;
    NTSTATUS mor_st = NtQuerySystemEnvironmentValueEx(
      &mor_name, &mor_guid, &mor_val, &mor_len, &mor_attr);
    if ((mor_st == 0 && mor_len > 0) || mor_st == (NTSTATUS)0xC0000023L) {
      has_mor = TRUE;
    }
    if (toggled_priv) {
      adj_priv(22u, FALSE, FALSE, &had_priv);
    }
  }

  struct {
    ULONG Provider;
    ULONG Action;
    ULONG TableId;
    ULONG BufferLength;
    BYTE Data[64];
  } wsmt_req = {0x41435049u, 1u, 0x544D5357u, sizeof(wsmt_req.Data), {}};
  BOOL has_wsmt = FALSE;
  if (NtQuerySystemInformation(
        SystemFirmwareTableInformation, &wsmt_req, sizeof(wsmt_req),
        &ret) == 0 && wsmt_req.BufferLength >= 40) {
    ULONG wsmt_flags = 0;
    memcpy(&wsmt_flags, wsmt_req.Data + 36, sizeof(wsmt_flags));
    if ((wsmt_flags & 0x7u) == 0x7u) {
      has_wsmt = TRUE;
    }
  }

  static const WCHAR dg_key[] =
    L"SYSTEM\\CurrentControlSet\\Control\\DeviceGuard";
  static const WCHAR dg_pol[] =
    L"SOFTWARE\\Policies\\Microsoft\\Windows\\DeviceGuard";
  static const WCHAR dg_hvci[] =
    L"SYSTEM\\CurrentControlSet\\Control\\DeviceGuard\\Scenarios"
    L"\\HypervisorEnforcedCodeIntegrity";
  static const WCHAR dg_sg[] =
    L"SYSTEM\\CurrentControlSet\\Control\\DeviceGuard\\Scenarios"
    L"\\SystemGuard";
  static const WCHAR dg_kss[] =
    L"SYSTEM\\CurrentControlSet\\Control\\DeviceGuard\\Scenarios"
    L"\\KernelShadowStacks";

  DWORD dg_vbs = 0, pol_vbs = 0, dg_req = 0, pol_req = 0;
  DWORD sc_hvci = 0, pol_hvci = 0, sc_sg = 0, sc_kss = 0, sc_kss_aud = 0;
  DWORD lsa_cg = 0, pol_cg = 0;
  registry_dword(
    HKEY_LOCAL_MACHINE, dg_key, L"EnableVirtualizationBasedSecurity", &dg_vbs);
  registry_dword(
    HKEY_LOCAL_MACHINE, dg_pol, L"EnableVirtualizationBasedSecurity",
    &pol_vbs);
  registry_dword(
    HKEY_LOCAL_MACHINE, dg_key, L"RequirePlatformSecurityFeatures", &dg_req);
  registry_dword(
    HKEY_LOCAL_MACHINE, dg_pol, L"RequirePlatformSecurityFeatures", &pol_req);
  registry_dword(HKEY_LOCAL_MACHINE, dg_hvci, L"Enabled", &sc_hvci);
  registry_dword(
    HKEY_LOCAL_MACHINE, dg_pol, L"HypervisorEnforcedCodeIntegrity", &pol_hvci);
  registry_dword(HKEY_LOCAL_MACHINE, dg_sg, L"Enabled", &sc_sg);
  registry_dword(HKEY_LOCAL_MACHINE, dg_kss, L"Enabled", &sc_kss);
  registry_dword(HKEY_LOCAL_MACHINE, dg_kss, L"AuditModeEnabled", &sc_kss_aud);
  registry_dword(
    HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Lsa",
    L"LsaCfgFlags", &lsa_cg);
  registry_dword(HKEY_LOCAL_MACHINE, dg_pol, L"LsaCfgFlags", &pol_cg);

  BOOL sk_running = (ium.Flags0 & 0x01u) != 0;
  BOOL hvci_running = (ium.Flags0 & 0x02u) != 0 ||
                      (ci_info.CodeIntegrityOptions & 0x0400u) != 0;
  BOOL fw_page_prot = (ium.Flags0 & 0x10u) != 0;
  BOOL kss_running = (ium.Flags1 & 0x04u) != 0;
  BOOL kss_audit = (ium.Flags1 & 0x10u) != 0;
  BOOL hvpt_running = (ium.Flags1 & 0x20u) != 0;
  BOOL vbs_cfg = dg_vbs != 0 || pol_vbs != 0;
  DWORD req_flags = dg_req | pol_req;
  BOOL hvci_cfg = sc_hvci != 0 || pol_hvci != 0;
  BOOL cg_cfg = lsa_cg != 0 || pol_cg != 0;

  ULONG req[8];
  UINT req_cnt = 0;
  if (vbs_cfg || sk_running) {
    req[req_cnt++] = 1u;
    if (req_flags & 1u) {
      req[req_cnt++] = 2u;
    }
    if (req_flags & 2u) {
      req[req_cnt++] = 3u;
    }
  }

  ULONG avail[8];
  UINT avail_cnt = 0;
  if (access_vsm || hv_info.HypervisorConnected || base_virt_hw) {
    avail[avail_cnt++] = 1u;
  }
  if (sb_info.SecureBootEnabled) {
    avail[avail_cnt++] = 2u;
  }
  if (vsm_prot.DmaProtectionsAvailable || vsm_prot.DmaProtectionsInUse) {
    avail[avail_cnt++] = 3u;
  }
  if (has_mor) {
    avail[avail_cnt++] = 4u;
  }
  if (fw_page_prot) {
    avail[avail_cnt++] = 5u;
  }
  if (has_wsmt) {
    avail[avail_cnt++] = 6u;
  }
  if (vsm_prot.HardwareMbecAvailable) {
    avail[avail_cnt++] = 7u;
  }
  if (vsm_prot.ApicVirtualizationAvailable) {
    avail[avail_cnt++] = 8u;
  }

  ULONG cfg[8];
  UINT cfg_cnt = 0;
  if (cg_cfg) {
    cfg[cfg_cnt++] = 1u;
  }
  if (hvci_cfg) {
    cfg[cfg_cnt++] = 2u;
  }
  if (sc_sg) {
    cfg[cfg_cnt++] = 3u;
  }
  if (sc_kss) {
    cfg[cfg_cnt++] = sc_kss_aud ? 6u : 5u;
  }

  ULONG run[8];
  UINT run_cnt = 0;
  if (cg_running) {
    run[run_cnt++] = 1u;
  }
  if (hvci_running) {
    run[run_cnt++] = 2u;
  }
  if (boot_env.BootFlags & 0x08ull) {
    run[run_cnt++] = 3u;
  }
  if (boot_env.BootFlags & 0x40ull) {
    run[run_cnt++] = 4u;
  }
  if (kss_running) {
    run[run_cnt++] = kss_audit ? 6u : 5u;
  }
  if (hvpt_running) {
    run[run_cnt++] = 7u;
  }

  ULONG ci_status = 0u;
  if ((ci_pol.Options & 0x01u) && !(ci_pol.Options & 0x02u)) {
    ci_status = 2u;
  }
  else if (ci_pol.Options & 0x02u) {
    ci_status = 1u;
  }

  ULONG umci_status = 0u;
  if ((ci_pol.Options & 0x10u) && !(ci_pol.Options & 0x402u)) {
    umci_status = 2u;
  }
  else if (ci_pol.Options & 0x10u) {
    umci_status = 1u;
  }

  BOOL vm_iso = vm_iso_bit && vm_iso_type != 0;
  ULONG vm_iso_props[2];
  UINT vm_iso_cnt = 0;
  if (vm_iso) {
    if (vm_iso_type == 1u) {
      vm_iso_props[vm_iso_cnt++] = 2u;
    }
    else if (vm_iso_type == 2u) {
      vm_iso_props[vm_iso_cnt++] = 1u;
    }
    else if (vm_iso_type == 3u) {
      vm_iso_props[vm_iso_cnt++] = 3u;
    }
  }

  ULONG sec_feat[2];
  UINT sec_feat_cnt = 0;
  ULONG feat236 = 0;
  if (NtQuerySystemInformation(
        (SYSTEM_INFORMATION_CLASS)236, &feat236, sizeof(feat236),
        &ret) == 0 && (feat236 & (1u << 24))) {
    sec_feat[sec_feat_cnt++] = 1u;
  }

  WObj *o = wo_spawn(c);
  WCHAR dg_id[40] = {};
  {
    WCHAR *mg = registry_text(
      HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography",
      L"MachineGuid");
    ULONG64 h0 = 0xCBF29CE484222325ull;
    ULONG64 h1 = 0x84222325CBF29CE4ull;
    const WCHAR *seed = mg && mg[0] ? mg : L"DeviceGuardDefault";
    for (const WCHAR *p = L"Win32_DeviceGuard:"; *p; p++) {
      h0 = (h0 ^ (ULONG64)*p) * 0x100000001B3ull;
      h1 = (h1 ^ ((ULONG64)*p + 0x5Au)) * 0x100000001B3ull;
    }
    for (const WCHAR *p = seed; *p; p++) {
      h0 = (h0 ^ (ULONG64)*p) * 0x100000001B3ull;
      h1 = (h1 ^ ((ULONG64)*p * 3u)) * 0x100000001B3ull;
    }
    wb_free(mg);
    h0 ^= h0 >> 33;
    h0 *= 0xFF51AFD7ED558CCDull;
    h0 ^= h0 >> 33;
    h1 ^= h1 >> 33;
    h1 *= 0xC4CEB9FE1A85EC53ull;
    h1 ^= h1 >> 33;
    UCHAR g[16];
    memcpy(g, &h0, 8);
    memcpy(g + 8, &h1, 8);
    g[6] = (UCHAR)((g[6] & 0x0Fu) | 0x40u);
    g[8] = (UCHAR)((g[8] & 0x3Fu) | 0x80u);
    _snwprintf(
      dg_id, RTL_NUMBER_OF(dg_id) - 1,
      L"%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
      g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], g[8], g[9], g[10], g[11],
      g[12], g[13], g[14], g[15]);
  }
  put_str(o, L"InstanceIdentifier", dg_id);
  put_str(o, L"Version", L"1.0");
  put_u32_array(o, L"RequiredSecurityProperties", req, req_cnt);
  put_u32_array(o, L"AvailableSecurityProperties", avail, avail_cnt);
  put_uint(o, L"SmmIsolationLevel", (boot_env.BootFlags >> 7) & 0x7Fu);
  put_uint(
    o, L"VirtualizationBasedSecurityStatus",
    sk_running ? 2u : (vbs_cfg ? 1u : 0u));
  put_u32_array(o, L"SecurityServicesConfigured", cfg, cfg_cnt);
  put_u32_array(o, L"SecurityServicesRunning", run, run_cnt);
  put_uint(o, L"CodeIntegrityPolicyEnforcementStatus", ci_status);
  put_uint(o, L"UsermodeCodeIntegrityPolicyEnforcementStatus", umci_status);
  put_bool(o, L"VirtualMachineIsolation", vm_iso);
  put_u32_array(
    o, L"VirtualMachineIsolationProperties", vm_iso_props, vm_iso_cnt);
  put_u32_array(o, L"SecurityFeaturesEnabled", sec_feat, sec_feat_cnt);
  BOOL more = emit(context, o);
  wo_free(o);
  return more;
}

/* ------------------------------------------------------------------ the table */

typedef struct Native {
  const WCHAR *class_name;
  BOOL (*enumerate)(WNs *ns, WObj *class_object, WEmit emit, void *context);
  HRESULT (*method)(WNs *ns, const WCHAR *key, const WCHAR *method, WObj *in,
                    WObj **out);
} Native;

static void sc2_timestamp(WCHAR out[48])
{
  static const WCHAR *const days[] = {
    L"Sun", L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat",
  };
  static const WCHAR *const mons[] = {
    L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun",
    L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec",
  };
  SYSTEMTIME st = {};
  GetSystemTime(&st);
  const WCHAR *day = st.wDayOfWeek < 7 ? days[st.wDayOfWeek] : days[0];
  const WCHAR *mon =
    (st.wMonth >= 1 && st.wMonth <= 12) ? mons[st.wMonth - 1] : mons[0];
  _snwprintf(
    out, 47, L"%ls, %02u %ls %04u %02u:%02u:%02u GMT", day, st.wDay, mon,
    st.wYear, st.wHour, st.wMinute, st.wSecond);
  out[47] = 0;
}

static BOOL sc2_defender_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  if (!ns || !ns->path || _wcsicmp(ns->path, L"root\\SecurityCenter2") != 0) {
    return TRUE;
  }
  WObj *o = wo_spawn(c);
  if (!o) {
    return TRUE;
  }
  WCHAR ts[48] = {};
  sc2_timestamp(ts);
  put_str(o, L"instanceGuid", L"{D68DDC3A-831F-4fae-9E44-DA132C1ACF46}");
  put_str(o, L"displayName", L"Windows Defender");
  put_str(o, L"pathToSignedProductExe", L"windowsdefender://");
  put_str(
    o, L"pathToSignedReportingExe",
    L"%ProgramFiles%\\Windows Defender\\MsMpeng.exe");
  put_uint(o, L"productState", 0x061000u);
  put_str(o, L"timestamp", ts);
  BOOL more = emit(context, o);
  wo_free(o);
  return more;
}

static BOOL format_sid_text(const BYTE *sid, ULONG len, WCHAR *out, ULONG cap)
{
  if (!sid || len < 8) {
    return FALSE;
  }
  BYTE rev = sid[0];
  BYTE sub_cnt = sid[1];
  if (len < 8u + (ULONG)sub_cnt * 4u) {
    return FALSE;
  }
  ULONGLONG auth = 0;
  for (int i = 0; i < 6; i++) {
    auth = (auth << 8) | sid[2 + i];
  }
  WBuf buf = {};
  wb_buf_addf(&buf, L"S-%u-%I64u", (unsigned)rev, auth);
  for (ULONG i = 0; i < sub_cnt; i++) {
    ULONG sub = 0;
    memcpy(&sub, sid + 8 + i * 4, sizeof(sub));
    wb_buf_addf(&buf, L"-%lu", (unsigned long)sub);
  }
  WCHAR *text = wb_buf_take(&buf);
  if (!text) {
    return FALSE;
  }
  _snwprintf(out, cap - 1, L"%ls", text);
  out[cap - 1] = 0;
  wb_free(text);
  return TRUE;
}

static BOOL process_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  ULONG cap = 65536;
  BYTE *buf = wb_alloc(cap);
  ULONG got = 0;
  NTSTATUS st = (NTSTATUS)0xC0000001L;
  for (int attempt = 0; buf && attempt < 6; attempt++) {
    st = NtQuerySystemInformation(SystemProcessInformation, buf, cap, &got);
    if (st == 0) {
      break;
    }
    if (st != (NTSTATUS)0xC0000004L) {
      break;
    }
    wb_free(buf);
    cap = got > cap ? got + 16384 : cap * 2;
    buf = wb_alloc(cap);
  }
  if (!buf || st != 0) {
    wb_free(buf);
    return TRUE;
  }

  RTL_OSVERSIONINFOEXW ver = {};
  ver.dwOSVersionInfoSize = sizeof(ver);
  RtlGetVersion(&ver);
  WCHAR winver[32];
  _snwprintf(
    winver, RTL_NUMBER_OF(winver) - 1, L"%u.%u.%u", ver.dwMajorVersion,
    ver.dwMinorVersion, ver.dwBuildNumber);
  winver[RTL_NUMBER_OF(winver) - 1] = 0;

  BOOL more = TRUE;
  ULONG off = 0;
  for (; more;) {
    const SYSTEM_PROCESS_INFORMATION *p =
      (const SYSTEM_PROCESS_INFORMATION *)(buf + off);
    ULONG pid = (ULONG)(ULONG_PTR)p->UniqueProcessId;
    ULONG ppid = (ULONG)(ULONG_PTR)p->InheritedFromUniqueProcessId;
    WCHAR name[260] = {};
    if (p->ImageName.Buffer && p->ImageName.Length) {
      ULONG chars = p->ImageName.Length / sizeof(WCHAR);
      if (chars >= RTL_NUMBER_OF(name)) {
        chars = RTL_NUMBER_OF(name) - 1;
      }
      memcpy(name, p->ImageName.Buffer, chars * sizeof(WCHAR));
      name[chars] = 0;
    }
    else if (pid == 0) {
      wcscpy(name, L"System Idle Process");
    }
    else if (pid == 4) {
      wcscpy(name, L"System");
    }
    else {
      wcscpy(name, L"Unknown");
    }

    WCHAR handle_str[16];
    _snwprintf(
      handle_str, RTL_NUMBER_OF(handle_str) - 1, L"%lu", (unsigned long)pid);
    handle_str[RTL_NUMBER_OF(handle_str) - 1] = 0;

    WCHAR exe_path[MAX_PATH] = {};
    WCHAR *cmd_line = nullptr;
    if (pid > 4) {
      HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
      if (hp) {
        DWORD exe_len = RTL_NUMBER_OF(exe_path);
        if (!QueryFullProcessImageNameW(hp, 0, exe_path, &exe_len)) {
          exe_path[0] = 0;
        }
        BYTE cmd_raw[2048];
        ULONG ret_len = 0;
        if (NtQueryInformationProcess(
              hp, (PROCESSINFOCLASS)60, cmd_raw, sizeof(cmd_raw), &ret_len) ==
              0 && ret_len >= sizeof(UNICODE_STRING)) {
          const UNICODE_STRING *us = (const UNICODE_STRING *)cmd_raw;
          if (us->Buffer && us->Length) {
            ULONG chars = us->Length / sizeof(WCHAR);
            if (chars > 1000) {
              chars = 1000;
            }
            cmd_line = wb_wcsndup(us->Buffer, chars);
          }
        }
        CloseHandle(hp);
      }
    }
    if (!cmd_line && exe_path[0]) {
      cmd_line = wb_wcsdup(exe_path);
    }

    WObj *o = wo_spawn(c);
    put_str(o, L"Handle", handle_str);
    put_str(o, L"Name", name);
    put_str(o, L"Caption", name);
    put_str(o, L"Description", name);
    put_str(o, L"CreationClassName", L"Win32_Process");
    put_str(o, L"CSCreationClassName", L"Win32_ComputerSystem");
    put_str(o, L"CSName", computer_name());
    put_str(o, L"OSCreationClassName", L"Win32_OperatingSystem");
    put_str(o, L"WindowsVersion", winver);
    if (exe_path[0]) {
      put_str(o, L"ExecutablePath", exe_path);
    }
    if (cmd_line && cmd_line[0]) {
      put_str(o, L"CommandLine", cmd_line);
    }
    if (p->CreateTime.QuadPart > 0) {
      FILETIME ft = {
        (DWORD)p->CreateTime.LowPart, (DWORD)p->CreateTime.HighPart
      };
      put_datetime(o, L"CreationDate", &ft);
    }
    put_uint(o, L"ProcessId", pid);
    put_uint(o, L"ParentProcessId", ppid);
    put_uint(o, L"SessionId", p->SessionId);
    put_uint(o, L"HandleCount", p->HandleCount);
    put_uint(o, L"ThreadCount", p->NumberOfThreads);
    put_uint(o, L"Priority", (ULONG)p->BasePriority);
    put_uint(o, L"KernelModeTime", (ULONGLONG)p->KernelTime.QuadPart);
    put_uint(o, L"UserModeTime", (ULONGLONG)p->UserTime.QuadPart);
    put_uint(o, L"WorkingSetSize", p->WorkingSetSize);
    put_uint(o, L"PeakWorkingSetSize", p->PeakWorkingSetSize);
    put_uint(o, L"VirtualSize", p->VirtualSize);
    put_uint(o, L"PeakVirtualSize", p->PeakVirtualSize);
    put_uint(o, L"PrivatePageCount", p->PrivatePageCount);
    put_uint(o, L"PageFileUsage", (ULONG)(p->PagefileUsage / 1024));
    put_uint(o, L"PeakPageFileUsage", (ULONG)(p->PeakPagefileUsage / 1024));
    put_uint(o, L"PageFaults", p->PageFaultCount);
    put_uint(o, L"QuotaPagedPoolUsage", (ULONG)p->QuotaPagedPoolUsage);
    put_uint(o, L"QuotaPeakPagedPoolUsage", (ULONG)p->QuotaPeakPagedPoolUsage);
    put_uint(o, L"QuotaNonPagedPoolUsage", (ULONG)p->QuotaNonPagedPoolUsage);
    put_uint(
      o, L"QuotaPeakNonPagedPoolUsage", (ULONG)p->QuotaPeakNonPagedPoolUsage);
    put_uint(
      o, L"ReadOperationCount", (ULONGLONG)p->ReadOperationCount.QuadPart);
    put_uint(
      o, L"WriteOperationCount", (ULONGLONG)p->WriteOperationCount.QuadPart);
    put_uint(
      o, L"OtherOperationCount", (ULONGLONG)p->OtherOperationCount.QuadPart);
    put_uint(o, L"ReadTransferCount", (ULONGLONG)p->ReadTransferCount.QuadPart);
    put_uint(
      o, L"WriteTransferCount", (ULONGLONG)p->WriteTransferCount.QuadPart);
    put_uint(
      o, L"OtherTransferCount", (ULONGLONG)p->OtherTransferCount.QuadPart);
    wb_free(cmd_line);
    more = emit(context, o);
    wo_free(o);
    if (!p->NextEntryOffset || off + p->NextEntryOffset >= cap) {
      break;
    }
    off += p->NextEntryOffset;
  }
  wb_free(buf);
  return more;
}

static HRESULT process_method(
  WNs *ns, const WCHAR *key, const WCHAR *method, WObj *in, WObj **out)
{
  if (!key) {
    return WBEM_E_INVALID_OBJECT_PATH;
  }
  ULONG pid = parse_u32_str(key);
  WObj *cls = wr_find_class(ns, L"Win32_Process");
  WMeth *m = cls ? wo_meth(cls, method) : nullptr;
  if (!m) {
    return WBEM_E_INVALID_METHOD;
  }
  WObj *res = m->out
    ? wo_spawn(m->out)
    : wo_new(FALSE, L"__PARAMETERS", nullptr);
  if (wb_eq(method, L"Terminate")) {
    ULONG code = 0;
    WProp *rp = in ? wo_prop(in, L"Reason") : nullptr;
    if (rp && rp->value.vt == VT_I4) {
      code = (ULONG)rp->value.lVal;
    }
    HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    DWORD rv = 8;
    if (!hp) {
      DWORD err = GetLastError();
      rv = err == ERROR_ACCESS_DENIED ? 2
        : (err == ERROR_INVALID_PARAMETER ? 9 : 8);
    }
    else {
      rv = TerminateProcess(hp, code) ? 0 : 8;
      CloseHandle(hp);
    }
    put_uint(res, L"ReturnValue", rv);
  }
  else if (wb_eq(method, L"GetOwner")) {
    if (pid <= 4) {
      put_str(res, L"User", L"SYSTEM");
      put_str(res, L"Domain", L"NT AUTHORITY");
    }
    else {
      WCHAR user[256] = L"user";
      DWORD sz = RTL_NUMBER_OF(user);
      GetUserNameW(user, &sz);
      put_str(res, L"User", user);
      put_str(res, L"Domain", computer_name());
    }
    put_uint(res, L"ReturnValue", 0);
  }
  else if (wb_eq(method, L"GetOwnerSid")) {
    WCHAR sid_str[128] = {};
    BOOL ok = FALSE;
    HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (hp) {
      HANDLE tok = nullptr;
      if (NtOpenProcessToken(hp, 0x0008u, &tok) == 0) {
        BYTE tbuf[256] = {};
        ULONG ret = 0;
        if (NtQueryInformationToken(tok, 1, tbuf, sizeof(tbuf), &ret) == 0 &&
            ret >= sizeof(PVOID)) {
          const BYTE *sid = *(const BYTE *const *)tbuf;
          if (sid) {
            ok = format_sid_text(sid, 128, sid_str, RTL_NUMBER_OF(sid_str));
          }
        }
        NtClose(tok);
      }
      CloseHandle(hp);
    }
    if (!ok) {
      wcscpy(sid_str, pid <= 4 ? L"S-1-5-18" : L"S-1-5-21-0-0-0-1000");
    }
    put_str(res, L"Sid", sid_str);
    put_uint(res, L"ReturnValue", 0);
  }
  else {
    wo_free(res);
    return WBEM_E_INVALID_METHOD;
  }
  *out = res;
  return S_OK;
}

typedef struct PNP_DEV {
  WCHAR bus[64];
  WCHAR dev[160];
  WCHAR inst[160];
  WCHAR id[384];
  WCHAR key_path[448];
  WCHAR *desc;
  WCHAR *friendly;
  WCHAR *pnp_class;
  WCHAR *class_guid;
  WCHAR *mfg;
  WCHAR *service;
  WCHAR *driver;
  WCHAR *location;
  WCHAR **hwids;
  UINT hwid_count;
  WCHAR **compats;
  UINT compat_count;
  DWORD config_flags;
} PNP_DEV;

typedef BOOL (*PNP_CALLBACK)(const PNP_DEV *dev, void *ctx);

static void pnp_dev_free(PNP_DEV *d)
{
  wb_free(d->desc);
  wb_free(d->friendly);
  wb_free(d->pnp_class);
  wb_free(d->class_guid);
  wb_free(d->mfg);
  wb_free(d->service);
  wb_free(d->driver);
  wb_free(d->location);
  free_string_list(d->hwids, d->hwid_count);
  free_string_list(d->compats, d->compat_count);
  memset(d, 0, sizeof(*d));
}

static BOOL pnp_walk_enum(const WCHAR *bus_filter, PNP_CALLBACK cb, void *ctx)
{
  HKEY enum_root = nullptr;
  if (RegOpenKeyExW(
        HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Enum", 0, KEY_READ,
        &enum_root) != 0) {
    return TRUE;
  }
  BOOL more = TRUE;
  for (DWORD bi = 0; more; bi++) {
    WCHAR bus[64] = {};
    DWORD blen = RTL_NUMBER_OF(bus);
    if (bus_filter) {
      if (bi > 0) {
        break;
      }
      _snwprintf(bus, RTL_NUMBER_OF(bus) - 1, L"%ls", bus_filter);
      bus[RTL_NUMBER_OF(bus) - 1] = 0;
    }
    else if (RegEnumKeyExW(
               enum_root, bi, bus, &blen, nullptr, nullptr, nullptr, nullptr) !=
             0) {
      break;
    }
    HKEY hk_bus = nullptr;
    if (RegOpenKeyExW(enum_root, bus, 0, KEY_READ, &hk_bus) != 0) {
      continue;
    }
    for (DWORD di = 0; more; di++) {
      WCHAR dev[160] = {};
      DWORD dlen = RTL_NUMBER_OF(dev);
      if (RegEnumKeyExW(
            hk_bus, di, dev, &dlen, nullptr, nullptr, nullptr, nullptr) != 0) {
        break;
      }
      HKEY hk_dev = nullptr;
      if (RegOpenKeyExW(hk_bus, dev, 0, KEY_READ, &hk_dev) != 0) {
        continue;
      }
      for (DWORD ii = 0; more; ii++) {
        WCHAR inst[160] = {};
        DWORD ilen = RTL_NUMBER_OF(inst);
        if (RegEnumKeyExW(
              hk_dev, ii, inst, &ilen, nullptr, nullptr, nullptr, nullptr) !=
            0) {
          break;
        }
        PNP_DEV d = {};
        _snwprintf(d.bus, RTL_NUMBER_OF(d.bus) - 1, L"%ls", bus);
        _snwprintf(d.dev, RTL_NUMBER_OF(d.dev) - 1, L"%ls", dev);
        _snwprintf(d.inst, RTL_NUMBER_OF(d.inst) - 1, L"%ls", inst);
        _snwprintf(
          d.id, RTL_NUMBER_OF(d.id) - 1, L"%ls\\%ls\\%ls", bus, dev, inst);
        _snwprintf(
          d.key_path, RTL_NUMBER_OF(d.key_path) - 1,
          L"SYSTEM\\CurrentControlSet\\Enum\\%ls\\%ls\\%ls", bus, dev, inst);
        d.desc = registry_text(HKEY_LOCAL_MACHINE, d.key_path, L"DeviceDesc");
        d.friendly = registry_text(
          HKEY_LOCAL_MACHINE, d.key_path, L"FriendlyName");
        d.pnp_class = registry_text(HKEY_LOCAL_MACHINE, d.key_path, L"Class");
        d.class_guid = registry_text(
          HKEY_LOCAL_MACHINE, d.key_path, L"ClassGUID");
        d.mfg = registry_text(HKEY_LOCAL_MACHINE, d.key_path, L"Mfg");
        d.service = registry_text(HKEY_LOCAL_MACHINE, d.key_path, L"Service");
        d.driver = registry_text(HKEY_LOCAL_MACHINE, d.key_path, L"Driver");
        d.location = registry_text(
          HKEY_LOCAL_MACHINE, d.key_path, L"LocationInformation");
        registry_multi_strings(
          HKEY_LOCAL_MACHINE, d.key_path, L"HardwareID", &d.hwids,
          &d.hwid_count);
        registry_multi_strings(
          HKEY_LOCAL_MACHINE, d.key_path, L"CompatibleIDs", &d.compats,
          &d.compat_count);
        registry_dword(
          HKEY_LOCAL_MACHINE, d.key_path, L"ConfigFlags", &d.config_flags);
        more = cb(&d, ctx);
        pnp_dev_free(&d);
      }
      RegCloseKey(hk_dev);
    }
    RegCloseKey(hk_bus);
  }
  RegCloseKey(enum_root);
  return more;
}

static const WCHAR *pnp_display_name(const PNP_DEV *d)
{
  if (d->friendly && d->friendly[0]) {
    return strip_inf_prefix(d->friendly);
  }
  if (d->desc && d->desc[0]) {
    return strip_inf_prefix(d->desc);
  }
  return d->id;
}

typedef struct PNP_EMIT_CTX {
  WObj *cls;
  WEmit emit;
  void *context;
  ULONG index;
  HMODULE user32;
} PNP_EMIT_CTX;

static BOOL pnp_entity_cb(const PNP_DEV *d, void *raw)
{
  PNP_EMIT_CTX *cx = raw;
  const WCHAR *name = pnp_display_name(d);
  const WCHAR *desc = d->desc ? strip_inf_prefix(d->desc) : name;
  const WCHAR *mfg = d->mfg ? strip_inf_prefix(d->mfg) : L"";
  WObj *o = wo_spawn(cx->cls);
  put_str(o, L"DeviceID", d->id);
  put_str(o, L"PNPDeviceID", d->id);
  put_str(o, L"Name", name);
  put_str(o, L"Caption", name);
  put_str(o, L"Description", desc);
  if (d->pnp_class) {
    put_str(o, L"PNPClass", d->pnp_class);
  }
  if (d->class_guid) {
    put_str(o, L"ClassGuid", d->class_guid);
  }
  if (mfg[0]) {
    put_str(o, L"Manufacturer", mfg);
  }
  if (d->service) {
    put_str(o, L"Service", d->service);
  }
  if (d->hwid_count) {
    put_strings(
      o, L"HardwareID", (const WCHAR *const *)d->hwids, d->hwid_count);
  }
  if (d->compat_count) {
    put_strings(
      o, L"CompatibleID", (const WCHAR *const *)d->compats, d->compat_count);
  }
  put_bool(o, L"Present", TRUE);
  put_uint(o, L"ConfigManagerErrorCode", 0);
  put_bool(o, L"ConfigManagerUserConfig", FALSE);
  put_str(o, L"Status", L"OK");
  put_str(o, L"CreationClassName", L"Win32_PnPEntity");
  put_str(o, L"SystemCreationClassName", L"Win32_ComputerSystem");
  put_str(o, L"SystemName", computer_name());
  BOOL more = cx->emit(cx->context, o);
  wo_free(o);
  return more;
}

static BOOL pnp_entity_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  PNP_EMIT_CTX cx = {c, emit, context, 0, nullptr};
  return pnp_walk_enum(nullptr, pnp_entity_cb, &cx);
}

static BOOL sound_cb(const PNP_DEV *d, void *raw)
{
  PNP_EMIT_CTX *cx = raw;
  BOOL is_sound = FALSE;
  if (d->pnp_class &&
      (wb_eq(d->pnp_class, L"MEDIA") ||
       wb_eq(d->pnp_class, L"AudioEndpoint"))) {
    is_sound = TRUE;
  }
  else if (d->class_guid &&
           (wb_eq(d->class_guid, L"{4d36e96c-e325-11ce-bfc1-08002be10318}") ||
            wb_eq(d->class_guid, L"{c166523c-fe0c-4a94-a586-f1a80cfbbf3e}"))) {
    is_sound = TRUE;
  }
  else if (d->service &&
           (wb_eq(d->service, L"HDAudBus") ||
            wb_eq(d->service, L"HdAudAddService") ||
            wb_eq(d->service, L"usbaudio"))) {
    is_sound = TRUE;
  }
  if (!is_sound) {
    return TRUE;
  }
  const WCHAR *name = pnp_display_name(d);
  const WCHAR *mfg = d->mfg ? strip_inf_prefix(d->mfg) : L"Microsoft";
  WObj *o = wo_spawn(cx->cls);
  put_str(o, L"DeviceID", d->id);
  put_str(o, L"PNPDeviceID", d->id);
  put_str(o, L"Name", name);
  put_str(o, L"Caption", name);
  put_str(o, L"Description", name);
  put_str(o, L"ProductName", name);
  put_str(o, L"Manufacturer", mfg);
  put_uint(o, L"ConfigManagerErrorCode", 0);
  put_bool(o, L"ConfigManagerUserConfig", FALSE);
  put_bool(o, L"PowerManagementSupported", FALSE);
  put_uint(o, L"StatusInfo", 3);
  put_str(o, L"Status", L"OK");
  put_str(o, L"CreationClassName", L"Win32_SoundDevice");
  put_str(o, L"SystemCreationClassName", L"Win32_ComputerSystem");
  put_str(o, L"SystemName", computer_name());
  BOOL more = cx->emit(cx->context, o);
  wo_free(o);
  return more;
}

static BOOL sound_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  PNP_EMIT_CTX cx = {c, emit, context, 0, nullptr};
  return pnp_walk_enum(nullptr, sound_cb, &cx);
}

static BOOL is_usb_hub_dev(const PNP_DEV *d)
{
  if (d->service &&
      (wb_eq(d->service, L"USBHUB3") || wb_eq(d->service, L"usbhub"))) {
    return TRUE;
  }
  if (wb_eq(d->bus, L"USB") && !_wcsnicmp(d->dev, L"ROOT_HUB", 8)) {
    return TRUE;
  }
  const WCHAR *name = pnp_display_name(d);
  if (d->pnp_class && wb_eq(d->pnp_class, L"USB") && name &&
      wcsstr(name, L"Hub")) {
    return TRUE;
  }
  return FALSE;
}

static BOOL is_usb_ctrl_dev(const PNP_DEV *d)
{
  if (is_usb_hub_dev(d)) {
    return FALSE;
  }
  if (d->service &&
      (wb_eq(d->service, L"USBXHCI") || wb_eq(d->service, L"usbehci") ||
       wb_eq(d->service, L"usbohci") || wb_eq(d->service, L"usbuhci"))) {
    return TRUE;
  }
  if (wb_eq(d->bus, L"PCI") && d->pnp_class && wb_eq(d->pnp_class, L"USB")) {
    return TRUE;
  }
  return FALSE;
}

static BOOL usb_ctrl_cb(const PNP_DEV *d, void *raw)
{
  PNP_EMIT_CTX *cx = raw;
  if (!is_usb_ctrl_dev(d)) {
    return TRUE;
  }
  const WCHAR *name = pnp_display_name(d);
  const WCHAR *mfg = d->mfg ? strip_inf_prefix(d->mfg) : L"";
  WObj *o = wo_spawn(cx->cls);
  put_str(o, L"DeviceID", d->id);
  put_str(o, L"PNPDeviceID", d->id);
  put_str(o, L"Name", name);
  put_str(o, L"Caption", name);
  put_str(o, L"Description", name);
  put_str(o, L"Manufacturer", mfg);
  put_uint(o, L"ProtocolSupported", 16);
  put_uint(o, L"ConfigManagerErrorCode", 0);
  put_bool(o, L"ConfigManagerUserConfig", FALSE);
  put_uint(o, L"Availability", 3);
  put_str(o, L"Status", L"OK");
  put_str(o, L"CreationClassName", L"Win32_USBController");
  put_str(o, L"SystemCreationClassName", L"Win32_ComputerSystem");
  put_str(o, L"SystemName", computer_name());
  BOOL more = cx->emit(cx->context, o);
  wo_free(o);
  return more;
}

static BOOL usb_ctrl_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  PNP_EMIT_CTX cx = {c, emit, context, 0, nullptr};
  return pnp_walk_enum(nullptr, usb_ctrl_cb, &cx);
}

static BOOL usb_hub_cb(const PNP_DEV *d, void *raw)
{
  PNP_EMIT_CTX *cx = raw;
  if (!is_usb_hub_dev(d)) {
    return TRUE;
  }
  const WCHAR *name = pnp_display_name(d);
  WObj *o = wo_spawn(cx->cls);
  put_str(o, L"DeviceID", d->id);
  put_str(o, L"PNPDeviceID", d->id);
  put_str(o, L"Name", name);
  put_str(o, L"Caption", name);
  put_str(o, L"Description", name);
  put_uint(o, L"ClassCode", 9);
  put_uint(o, L"SubClassCode", 0);
  put_uint(o, L"ProtocolCode", 0);
  put_uint(o, L"NumberOfConfigs", 1);
  put_uint(o, L"NumberOfPorts", 4);
  put_uint(o, L"CurrentConfigValue", 1);
  put_uint(o, L"USBVersion", 0x0300);
  put_bool(o, L"GangSwitched", FALSE);
  put_uint(o, L"ConfigManagerErrorCode", 0);
  put_bool(o, L"ConfigManagerUserConfig", FALSE);
  put_uint(o, L"Availability", 3);
  put_str(o, L"Status", L"OK");
  put_str(o, L"CreationClassName", L"Win32_USBHub");
  put_str(o, L"SystemCreationClassName", L"Win32_ComputerSystem");
  put_str(o, L"SystemName", computer_name());
  BOOL more = cx->emit(cx->context, o);
  wo_free(o);
  return more;
}

static BOOL usb_hub_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  PNP_EMIT_CTX cx = {c, emit, context, 0, nullptr};
  return pnp_walk_enum(nullptr, usb_hub_cb, &cx);
}

static BOOL read_monitor_edid(
  const WCHAR *dev_key_path, BYTE *edid, ULONG cap, ULONG *len_out)
{
  *len_out = 0;
  WCHAR dp_path[512];
  _snwprintf(
    dp_path, RTL_NUMBER_OF(dp_path) - 1, L"%ls\\Device Parameters",
    dev_key_path);
  dp_path[RTL_NUMBER_OF(dp_path) - 1] = 0;
  HKEY hk = nullptr;
  if (RegOpenKeyExW(
        HKEY_LOCAL_MACHINE, dp_path, 0, KEY_QUERY_VALUE, &hk) != 0) {
    return FALSE;
  }
  DWORD type = 0;
  DWORD size = cap;
  LONG err = RegQueryValueExW(hk, L"EDID", nullptr, &type, edid, &size);
  RegCloseKey(hk);
  if (err != 0 || type != REG_BINARY || size < 128 || size > cap ||
      size > 512 || size % 128 != 0) {
    return FALSE;
  }
  *len_out = size;
  return TRUE;
}

static void parse_edid_text_block(
  const BYTE *edid, ULONG len, BYTE tag, WCHAR *out, ULONG cap)
{
  out[0] = 0;
  for (ULONG off = 54; off + 18 <= len && off <= 108; off += 18) {
    if (edid[off] == 0 && edid[off + 1] == 0 && edid[off + 2] == 0 &&
        edid[off + 3] == tag && edid[off + 4] == 0) {
      ULONG n = 0;
      for (ULONG i = 0; i < 13 && n + 1 < cap; i++) {
        BYTE ch = edid[off + 5 + i];
        if (ch == 0x0A || ch == 0x00) {
          break;
        }
        if (ch >= 0x20 && ch < 0x7F) {
          out[n++] = ch;
        }
      }
      while (n && out[n - 1] == L' ') {
        n--;
      }
      out[n] = 0;
      return;
    }
  }
}

static BOOL monitor_cb(const PNP_DEV *d, void *raw)
{
  PNP_EMIT_CTX *cx = raw;
  BOOL is_mon = (d->pnp_class && wb_eq(d->pnp_class, L"Monitor")) ||
    (d->class_guid &&
     wb_eq(d->class_guid, L"{4d36e96e-e325-11ce-bfc1-08002be10318}"));
  if (!is_mon) {
    return TRUE;
  }
  cx->index++;
  WCHAR dev_id[32];
  _snwprintf(
    dev_id, RTL_NUMBER_OF(dev_id) - 1, L"DesktopMonitor%lu",
    (unsigned long)cx->index);
  dev_id[RTL_NUMBER_OF(dev_id) - 1] = 0;

  ULONG width = 0, height = 0;
  BYTE edid[512] = {};
  ULONG edid_len = 0;
  WCHAR edid_name[32] = {};
  if (read_monitor_edid(d->key_path, edid, sizeof(edid), &edid_len)) {
    parse_edid_text_block(
      edid, edid_len, 0xFC, edid_name, RTL_NUMBER_OF(edid_name));
    if (edid[54] || edid[55]) {
      width = (ULONG)edid[56] | (((ULONG)(edid[58] & 0xF0u)) << 4);
      height = (ULONG)edid[59] | (((ULONG)(edid[61] & 0xF0u)) << 4);
    }
  }
  if ((!width || !height) && cx->user32) {
    typedef BOOL (WINAPI *EnumSettings)(LPCWSTR, DWORD, DEVMODEW *);
    EnumSettings settings =
      (EnumSettings)(void *)GetProcAddress(cx->user32, "EnumDisplaySettingsW");
    if (settings) {
      WCHAR disp[32];
      _snwprintf(
        disp, RTL_NUMBER_OF(disp) - 1, L"\\\\.\\DISPLAY%lu",
        (unsigned long)cx->index);
      disp[RTL_NUMBER_OF(disp) - 1] = 0;
      DEVMODEW dm = {};
      dm.dmSize = sizeof(dm);
      if (settings(disp, (DWORD)-1, &dm) ||
          (cx->index == 1 && settings(nullptr, (DWORD)-1, &dm))) {
        width = dm.dmPelsWidth;
        height = dm.dmPelsHeight;
      }
    }
  }

  const WCHAR *name = edid_name[0] ? edid_name : pnp_display_name(d);
  const WCHAR *mfg = d->mfg
    ? strip_inf_prefix(d->mfg)
    : L"(Standard monitor types)";
  WObj *o = wo_spawn(cx->cls);
  put_str(o, L"DeviceID", dev_id);
  put_str(o, L"PNPDeviceID", d->id);
  put_str(o, L"Name", name);
  put_str(o, L"Caption", name);
  put_str(o, L"Description", name);
  put_str(o, L"MonitorType", name);
  put_str(o, L"MonitorManufacturer", mfg);
  if (width) {
    put_uint(o, L"ScreenWidth", width);
  }
  if (height) {
    put_uint(o, L"ScreenHeight", height);
  }
  put_uint(o, L"PixelsPerXLogicalInch", 96);
  put_uint(o, L"PixelsPerYLogicalInch", 96);
  put_uint(o, L"ConfigManagerErrorCode", 0);
  put_bool(o, L"ConfigManagerUserConfig", FALSE);
  put_uint(o, L"Availability", 3);
  put_str(o, L"Status", L"OK");
  put_str(o, L"CreationClassName", L"Win32_DesktopMonitor");
  put_str(o, L"SystemCreationClassName", L"Win32_ComputerSystem");
  put_str(o, L"SystemName", computer_name());
  BOOL more = cx->emit(cx->context, o);
  wo_free(o);
  return more;
}

static BOOL monitor_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  HMODULE user32 = GetModuleHandleW(L"user32.dll");
  BOOL loaded = FALSE;
  if (!user32) {
    user32 = LoadLibraryW(L"user32.dll");
    loaded = user32 != nullptr;
  }
  PNP_EMIT_CTX cx = {c, emit, context, 0, user32};
  BOOL more = pnp_walk_enum(L"DISPLAY", monitor_cb, &cx);
  if (loaded) {
    FreeLibrary(user32);
  }
  return more;
}

static BOOL signed_driver_cb(const PNP_DEV *d, void *raw)
{
  PNP_EMIT_CTX *cx = raw;
  if (!d->driver && !d->service) {
    return TRUE;
  }
  WCHAR *drv_desc = nullptr;
  WCHAR *drv_prov = nullptr;
  WCHAR *drv_ver = nullptr;
  WCHAR *drv_date_raw = nullptr;
  WCHAR *drv_date = nullptr;
  WCHAR *inf_name = nullptr;
  if (d->driver && d->driver[0]) {
    WCHAR cls_path[256];
    _snwprintf(
      cls_path, RTL_NUMBER_OF(cls_path) - 1,
      L"SYSTEM\\CurrentControlSet\\Control\\Class\\%ls", d->driver);
    cls_path[RTL_NUMBER_OF(cls_path) - 1] = 0;
    drv_desc = registry_text(HKEY_LOCAL_MACHINE, cls_path, L"DriverDesc");
    drv_prov = registry_text(HKEY_LOCAL_MACHINE, cls_path, L"ProviderName");
    drv_ver = registry_text(HKEY_LOCAL_MACHINE, cls_path, L"DriverVersion");
    drv_date_raw = registry_text(HKEY_LOCAL_MACHINE, cls_path, L"DriverDate");
    drv_date = driver_date(drv_date_raw);
    inf_name = registry_text(HKEY_LOCAL_MACHINE, cls_path, L"InfPath");
  }
  const WCHAR *name = (drv_desc && drv_desc[0])
    ? drv_desc
    : pnp_display_name(d);
  const WCHAR *mfg = d->mfg
    ? strip_inf_prefix(d->mfg)
    : (drv_prov ? drv_prov : L"Microsoft");
  const WCHAR *prov = (drv_prov && drv_prov[0]) ? drv_prov : mfg;

  WObj *o = wo_spawn(cx->cls);
  put_str(o, L"DeviceID", d->id);
  put_str(o, L"DeviceName", name);
  put_str(o, L"Name", name);
  put_str(o, L"Caption", name);
  put_str(o, L"Description", name);
  if (d->friendly && d->friendly[0]) {
    put_str(o, L"FriendlyName", strip_inf_prefix(d->friendly));
  }
  if (d->pnp_class) {
    put_str(o, L"DeviceClass", d->pnp_class);
  }
  if (d->class_guid) {
    put_str(o, L"ClassGuid", d->class_guid);
  }
  put_str(o, L"Manufacturer", mfg);
  put_str(o, L"DriverProviderName", prov);
  if (drv_ver && drv_ver[0]) {
    put_str(o, L"DriverVersion", drv_ver);
  }
  if (drv_date && drv_date[0]) {
    put_str(o, L"DriverDate", drv_date);
  }
  if (inf_name && inf_name[0]) {
    put_str(o, L"InfName", inf_name);
  }
  if (d->service && d->service[0]) {
    put_str(o, L"DriverName", d->service);
  }
  if (d->hwid_count) {
    put_str(o, L"HardWareID", d->hwids[0]);
  }
  if (d->compat_count) {
    put_str(o, L"CompatID", d->compats[0]);
  }
  if (d->location && d->location[0]) {
    put_str(o, L"Location", d->location);
  }
  put_bool(o, L"IsSigned", TRUE);
  put_str(o, L"Signer", L"Microsoft Windows");
  put_str(o, L"Status", L"OK");
  BOOL more = cx->emit(cx->context, o);
  wo_free(o);
  wb_free(drv_desc);
  wb_free(drv_prov);
  wb_free(drv_ver);
  wb_free(drv_date_raw);
  wb_free(drv_date);
  wb_free(inf_name);
  return more;
}

static BOOL signed_driver_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  PNP_EMIT_CTX cx = {c, emit, context, 0, nullptr};
  return pnp_walk_enum(nullptr, signed_driver_cb, &cx);
}

static USHORT map_cache_assoc(BYTE assoc)
{
  switch (assoc) {
    case 1:
      return 3;
    case 2:
      return 4;
    case 4:
      return 5;
    case 8:
      return 7;
    case 12:
      return 9;
    case 16:
      return 8;
    case 24:
      return 10;
    case 32:
      return 11;
    case 48:
      return 12;
    case 64:
      return 13;
    case 0xFF:
      return 6;
    default:
      return 2;
  }
}

static BOOL cache_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  DWORD len = 0;
  GetLogicalProcessorInformationEx(RelationCache, nullptr, &len);
  ULONG emitted = 0;
  BOOL more = TRUE;
  if (len) {
    BYTE *buf = wb_alloc(len);
    if (buf && GetLogicalProcessorInformationEx(
          RelationCache, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf, &len)) {
      ULONG total_kb[4] = {};
      ULONG block_sz[4] = {};
      USHORT assoc_v[4] = {};
      USHORT type_v[4] = {};
      for (DWORD off = 0; off + 8 <= len;) {
        SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *e =
          (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(buf + off);
        if (!e->Size) {
          break;
        }
        if (e->Relationship == RelationCache && e->Cache.Level >= 1 &&
            e->Cache.Level <= 3) {
          ULONG lvl = e->Cache.Level;
          total_kb[lvl] += e->Cache.CacheSize / 1024;
          if (!block_sz[lvl] && e->Cache.LineSize) {
            block_sz[lvl] = e->Cache.LineSize;
          }
          if (!assoc_v[lvl]) {
            assoc_v[lvl] = map_cache_assoc(e->Cache.Associativity);
          }
          if (!type_v[lvl]) {
            type_v[lvl] = e->Cache.Type == CacheInstruction ? 3
              : e->Cache.Type == CacheData ? 4
              : e->Cache.Type == CacheUnified ? 5
              : 2;
          }
        }
        off += e->Size;
      }
      for (ULONG lvl = 1; lvl <= 3 && more; lvl++) {
        if (!total_kb[lvl]) {
          continue;
        }
        WCHAR dev_id[32], purpose[24];
        _snwprintf(
          dev_id, RTL_NUMBER_OF(dev_id) - 1, L"Cache Memory %lu",
          (unsigned long)emitted);
        dev_id[RTL_NUMBER_OF(dev_id) - 1] = 0;
        _snwprintf(
          purpose, RTL_NUMBER_OF(purpose) - 1, L"L%lu-Cache",
          (unsigned long)lvl);
        purpose[RTL_NUMBER_OF(purpose) - 1] = 0;
        ULONG bsz = block_sz[lvl] ? block_sz[lvl] : 64;
        USHORT sram = 2;
        WObj *o = wo_spawn(c);
        put_str(o, L"DeviceID", dev_id);
        put_str(o, L"Name", L"Cache Memory");
        put_str(o, L"Caption", L"Cache Memory");
        put_str(o, L"Description", L"Cache Memory");
        put_str(o, L"Purpose", purpose);
        put_uint(o, L"Level", lvl + 2);
        put_uint(o, L"Location", 0);
        put_uint(o, L"InstalledSize", total_kb[lvl]);
        put_uint(o, L"MaxCacheSize", total_kb[lvl]);
        put_uint(o, L"BlockSize", bsz);
        put_uint(
          o, L"NumberOfBlocks", ((ULONGLONG)total_kb[lvl] * 1024ull) / bsz);
        put_uint(o, L"CacheType", type_v[lvl] ? type_v[lvl] : 5);
        put_uint(o, L"Associativity", assoc_v[lvl] ? assoc_v[lvl] : 2);
        put_uint(o, L"ErrorCorrectType", 3);
        put_uint(o, L"ReadPolicy", 2);
        put_uint(o, L"WritePolicy", 2);
        put_u16_array(o, L"CurrentSRAM", &sram, 1);
        put_u16_array(o, L"SupportedSRAM", &sram, 1);
        put_uint(o, L"Availability", 3);
        put_str(o, L"Status", L"OK");
        put_str(o, L"CreationClassName", L"Win32_CacheMemory");
        put_str(o, L"SystemCreationClassName", L"Win32_ComputerSystem");
        put_str(o, L"SystemName", computer_name());
        more = emit(context, o);
        wo_free(o);
        emitted++;
      }
    }
    wb_free(buf);
  }
  if (!emitted && more) {
    SMB_RAW smb;
    if (rsmb_load(&smb)) {
      const BYTE *p = smb.Buf;
      const BYTE *end = smb.Buf + smb.Len;
      const BYTE *strings, *str_end;
      while (p < end && more) {
        const BYTE *next = rsmb_next(p, end, &strings, &str_end);
        if (!next) {
          break;
        }
        if (p[0] == 7 && p[1] >= 19) {
          USHORT cfg = *(const USHORT *)(p + 5);
          ULONG lvl = (cfg & 7u) + 1u;
          USHORT raw_sz = *(const USHORT *)(p + 9);
          ULONG kb = (raw_sz & 0x8000u)
            ? (ULONG)(raw_sz & 0x7FFFu) * 64u
            : (ULONG)(raw_sz & 0x7FFFu);
          WCHAR purpose[64] = {};
          rsmb_wstr(strings, str_end, p[4], purpose, RTL_NUMBER_OF(purpose));
          WCHAR dev_id[32];
          _snwprintf(
            dev_id, RTL_NUMBER_OF(dev_id) - 1, L"Cache Memory %lu",
            (unsigned long)emitted);
          dev_id[RTL_NUMBER_OF(dev_id) - 1] = 0;
          WObj *o = wo_spawn(c);
          put_str(o, L"DeviceID", dev_id);
          put_str(o, L"Name", L"Cache Memory");
          put_str(o, L"Caption", L"Cache Memory");
          put_str(o, L"Description", L"Cache Memory");
          put_str(o, L"Purpose", purpose[0] ? purpose : L"Cache");
          put_uint(o, L"Level", lvl + 2);
          put_uint(o, L"Location", (cfg >> 5) & 3u);
          put_uint(o, L"InstalledSize", kb);
          put_uint(o, L"MaxCacheSize", kb);
          put_uint(o, L"BlockSize", 64);
          put_uint(o, L"NumberOfBlocks", ((ULONGLONG)kb * 1024ull) / 64ull);
          put_uint(o, L"CacheType", p[17]);
          put_uint(o, L"Associativity", p[18]);
          put_str(o, L"Status", L"OK");
          put_str(o, L"CreationClassName", L"Win32_CacheMemory");
          put_str(o, L"SystemCreationClassName", L"Win32_ComputerSystem");
          put_str(o, L"SystemName", computer_name());
          more = emit(context, o);
          wo_free(o);
          emitted++;
        }
        if (p[0] == 127) {
          break;
        }
        p = next;
      }
      rsmb_free(&smb);
    }
  }
  return more;
}

static BOOL keyboard_cb(const PNP_DEV *d, void *raw)
{
  PNP_EMIT_CTX *cx = raw;
  BOOL is_kbd = (d->pnp_class && wb_eq(d->pnp_class, L"Keyboard")) ||
    (d->class_guid &&
     wb_eq(d->class_guid, L"{4d36e96b-e325-11ce-bfc1-08002be10318}"));
  if (!is_kbd) {
    return TRUE;
  }
  const WCHAR *name = pnp_display_name(d);
  WCHAR *layout = registry_text(
    HKEY_CURRENT_USER, L"Keyboard Layout\\Preload", L"1");
  WObj *o = wo_spawn(cx->cls);
  put_str(o, L"DeviceID", d->id);
  put_str(o, L"PNPDeviceID", d->id);
  put_str(o, L"Name", L"Enhanced (101- or 102-key)");
  put_str(o, L"Caption", L"Enhanced (101- or 102-key)");
  put_str(o, L"Description", name);
  put_str(o, L"Layout", (layout && layout[0]) ? layout : L"00000409");
  put_uint(o, L"NumberOfFunctionKeys", 12);
  put_uint(o, L"Password", 3);
  put_bool(o, L"IsLocked", FALSE);
  put_uint(o, L"ConfigManagerErrorCode", 0);
  put_bool(o, L"ConfigManagerUserConfig", FALSE);
  put_uint(o, L"Availability", 3);
  put_str(o, L"Status", L"OK");
  put_str(o, L"CreationClassName", L"Win32_Keyboard");
  put_str(o, L"SystemCreationClassName", L"Win32_ComputerSystem");
  put_str(o, L"SystemName", computer_name());
  wb_free(layout);
  BOOL more = cx->emit(cx->context, o);
  wo_free(o);
  return more;
}

static BOOL keyboard_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  PNP_EMIT_CTX cx = {c, emit, context, 0, nullptr};
  return pnp_walk_enum(nullptr, keyboard_cb, &cx);
}

static BOOL pointing_cb(const PNP_DEV *d, void *raw)
{
  PNP_EMIT_CTX *cx = raw;
  BOOL is_mouse = (d->pnp_class && wb_eq(d->pnp_class, L"Mouse")) ||
    (d->class_guid &&
     wb_eq(d->class_guid, L"{4d36e96f-e325-11ce-bfc1-08002be10318}"));
  if (!is_mouse) {
    return TRUE;
  }
  const WCHAR *name = pnp_display_name(d);
  const WCHAR *mfg = d->mfg ? strip_inf_prefix(d->mfg) : L"Microsoft";
  BOOL is_usb = wb_eq(d->bus, L"HID") || wb_eq(d->bus, L"USB");
  WObj *o = wo_spawn(cx->cls);
  put_str(o, L"DeviceID", d->id);
  put_str(o, L"PNPDeviceID", d->id);
  put_str(o, L"Name", name);
  put_str(o, L"Caption", name);
  put_str(o, L"Description", name);
  put_str(o, L"HardwareType", name);
  put_str(o, L"Manufacturer", mfg);
  put_uint(o, L"PointingType", 2);
  put_uint(o, L"DeviceInterface", is_usb ? 162 : 4);
  put_uint(o, L"NumberOfButtons", 3);
  put_uint(o, L"Handedness", 2);
  put_bool(o, L"IsLocked", FALSE);
  put_uint(o, L"ConfigManagerErrorCode", 0);
  put_bool(o, L"ConfigManagerUserConfig", FALSE);
  put_uint(o, L"Availability", 3);
  put_str(o, L"Status", L"OK");
  put_str(o, L"CreationClassName", L"Win32_PointingDevice");
  put_str(o, L"SystemCreationClassName", L"Win32_ComputerSystem");
  put_str(o, L"SystemName", computer_name());
  BOOL more = cx->emit(cx->context, o);
  wo_free(o);
  return more;
}

static BOOL pointing_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  PNP_EMIT_CTX cx = {c, emit, context, 0, nullptr};
  return pnp_walk_enum(nullptr, pointing_cb, &cx);
}

static WCHAR *escape_ref_key(const WCHAR *val)
{
  WBuf b = {};
  for (const WCHAR *p = val; p && *p; p++) {
    if (*p == L'\\' || *p == L'"') {
      wb_buf_addc(&b, L'\\');
    }
    wb_buf_addc(&b, *p);
  }
  return wb_buf_take(&b);
}

static BOOL assoc_disk_part_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  WList parts = {};
  wprov_enum(ns, L"Win32_DiskPartition", FALSE, wl_emit, &parts);
  BOOL more = TRUE;
  for (UINT i = 0; i < parts.count && more; i++) {
    WProp *di = wo_prop(parts.items[i], L"DiskIndex");
    WProp *pid = wo_prop(parts.items[i], L"DeviceID");
    if (!di || !pid || pid->value.vt != VT_BSTR || !pid->value.bstrVal) {
      continue;
    }
    ULONG disk_idx = (ULONG)di->value.lVal;
    WCHAR *ep = escape_ref_key(pid->value.bstrVal);
    WCHAR *ant = wb_format(
      L"Win32_DiskDrive.DeviceID=\"\\\\\\\\.\\\\PHYSICALDRIVE%lu\"",
      (unsigned long)disk_idx);
    WCHAR *dep = wb_format(L"Win32_DiskPartition.DeviceID=\"%s\"", ep);
    WObj *o = wo_spawn(c);
    put_str(o, L"Antecedent", ant);
    put_str(o, L"Dependent", dep);
    more = emit(context, o);
    wo_free(o);
    wb_free(ep);
    wb_free(ant);
    wb_free(dep);
  }
  wl_free(&parts);
  return more;
}

static BOOL assoc_logdisk_part_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  WList parts = {};
  wprov_enum(ns, L"Win32_DiskPartition", FALSE, wl_emit, &parts);
  DWORD drives = GetLogicalDrives();
  BOOL more = TRUE;
  for (int i = 0; i < 26 && more; i++) {
    if (!(drives & (1u << i))) {
      continue;
    }
    WCHAR vpath[8] = {L'\\', L'\\', L'.', L'\\', (WCHAR)(L'A' + i), L':', 0};
    HANDLE h = CreateFileW(
      vpath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
      0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
      continue;
    }
    struct {
      DWORD DeviceType;
      DWORD DeviceNumber;
      DWORD PartitionNumber;
    } sdn = {};
    DWORD got = 0;
    BOOL has_sdn = DeviceIoControl(
      h, 0x002D1080u, nullptr, 0, &sdn, sizeof(sdn), &got, nullptr) &&
      got >= sizeof(sdn);
    struct {
      DWORD NumberOfDiskExtents;
      DWORD Pad;
      DWORD DiskNumber;
      DWORD Pad2;
      LONGLONG StartingOffset;
      LONGLONG ExtentLength;
    } ext = {};
    BOOL has_ext = DeviceIoControl(
      h, 0x00560000u, nullptr, 0, &ext, sizeof(ext), &got, nullptr) &&
      got >= sizeof(ext) && ext.NumberOfDiskExtents >= 1;
    CloseHandle(h);
    if (!has_sdn && !has_ext) {
      continue;
    }
    ULONG want_disk = has_ext ? ext.DiskNumber : sdn.DeviceNumber;
    const WCHAR *part_id = nullptr;
    for (UINT k = 0; k < parts.count; k++) {
      WProp *di = wo_prop(parts.items[k], L"DiskIndex");
      WProp *so = wo_prop(parts.items[k], L"StartingOffset");
      WProp *pid = wo_prop(parts.items[k], L"DeviceID");
      if (!di || !pid || pid->value.vt != VT_BSTR ||
          (ULONG)di->value.lVal != want_disk) {
        continue;
      }
      if (has_ext && so && so->value.vt == VT_BSTR && so->value.bstrVal) {
        ULONGLONG po = 0;
        for (const WCHAR *q = so->value.bstrVal;
             *q >= L'0' && *q <= L'9'; q++) {
          po = po * 10ull + (ULONGLONG)(*q - L'0');
        }
        if (po == (ULONGLONG)ext.StartingOffset) {
          part_id = pid->value.bstrVal;
          break;
        }
      }
      if (!part_id && has_sdn) {
        WProp *idx = wo_prop(parts.items[k], L"Index");
        if (idx && idx->value.vt == VT_BSTR && idx->value.bstrVal &&
            parse_u32_str(idx->value.bstrVal) + 1u == sdn.PartitionNumber) {
          part_id = pid->value.bstrVal;
        }
      }
    }
    if (part_id) {
      WCHAR *ep = escape_ref_key(part_id);
      WCHAR *ant = wb_format(L"Win32_DiskPartition.DeviceID=\"%s\"", ep);
      WCHAR *dep = wb_format(
        L"Win32_LogicalDisk.DeviceID=\"%c:\"", (WCHAR)(L'A' + i));
      WObj *o = wo_spawn(c);
      put_str(o, L"Antecedent", ant);
      put_str(o, L"Dependent", dep);
      more = emit(context, o);
      wo_free(o);
      wb_free(ep);
      wb_free(ant);
      wb_free(dep);
    }
  }
  wl_free(&parts);
  return more;
}

static BOOL assoc_net_setting_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  WList adapters = {};
  wprov_enum(ns, L"Win32_NetworkAdapter", FALSE, wl_emit, &adapters);
  BOOL more = TRUE;
  for (UINT i = 0; i < adapters.count && more; i++) {
    WProp *id = wo_prop(adapters.items[i], L"DeviceID");
    WProp *idx = wo_prop(adapters.items[i], L"Index");
    if (!id || id->value.vt != VT_BSTR || !id->value.bstrVal || !idx) {
      continue;
    }
    WCHAR *elem = wb_format(
      L"Win32_NetworkAdapter.DeviceID=\"%s\"", id->value.bstrVal);
    WCHAR *sett = wb_format(
      L"Win32_NetworkAdapterConfiguration.Index=%lu",
      (unsigned long)(ULONG)idx->value.lVal);
    WObj *o = wo_spawn(c);
    put_str(o, L"Element", elem);
    put_str(o, L"Setting", sett);
    more = emit(context, o);
    wo_free(o);
    wb_free(elem);
    wb_free(sett);
  }
  wl_free(&adapters);
  return more;
}

static BOOL assoc_disk_media_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  WList disks = {};
  wprov_enum(ns, L"Win32_DiskDrive", FALSE, wl_emit, &disks);
  BOOL more = TRUE;
  for (UINT i = 0; i < disks.count && more; i++) {
    WProp *id = wo_prop(disks.items[i], L"DeviceID");
    if (!id || id->value.vt != VT_BSTR || !id->value.bstrVal) {
      continue;
    }
    WCHAR *esc = escape_ref_key(id->value.bstrVal);
    WCHAR *ant = wb_format(L"Win32_PhysicalMedia.Tag=\"%s\"", esc);
    WCHAR *dep = wb_format(L"Win32_DiskDrive.DeviceID=\"%s\"", esc);
    WObj *o = wo_spawn(c);
    put_str(o, L"Antecedent", ant);
    put_str(o, L"Dependent", dep);
    more = emit(context, o);
    wo_free(o);
    wb_free(esc);
    wb_free(ant);
    wb_free(dep);
  }
  wl_free(&disks);
  return more;
}

static BOOL assoc_cpu_cache_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  WList caches = {};
  WList cpus = {};
  wprov_enum(ns, L"Win32_CacheMemory", FALSE, wl_emit, &caches);
  wprov_enum(ns, L"Win32_Processor", FALSE, wl_emit, &cpus);
  BOOL more = TRUE;
  for (UINT i = 0; i < caches.count && more; i++) {
    WProp *cid = wo_prop(caches.items[i], L"DeviceID");
    if (!cid || cid->value.vt != VT_BSTR || !cid->value.bstrVal) {
      continue;
    }
    for (UINT j = 0; j < cpus.count && more; j++) {
      WProp *pid = wo_prop(cpus.items[j], L"DeviceID");
      if (!pid || pid->value.vt != VT_BSTR || !pid->value.bstrVal) {
        continue;
      }
      WCHAR *ant = wb_format(
        L"Win32_CacheMemory.DeviceID=\"%s\"", cid->value.bstrVal);
      WCHAR *dep = wb_format(
        L"Win32_Processor.DeviceID=\"%s\"", pid->value.bstrVal);
      WObj *o = wo_spawn(c);
      put_str(o, L"Antecedent", ant);
      put_str(o, L"Dependent", dep);
      more = emit(context, o);
      wo_free(o);
      wb_free(ant);
      wb_free(dep);
    }
  }
  wl_free(&caches);
  wl_free(&cpus);
  return more;
}

static BOOL assoc_usb_dev_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  WList ctrls = {};
  WList hubs = {};
  wprov_enum(ns, L"Win32_USBController", FALSE, wl_emit, &ctrls);
  wprov_enum(ns, L"Win32_USBHub", FALSE, wl_emit, &hubs);
  BOOL more = TRUE;
  if (ctrls.count) {
    WProp *cid = wo_prop(ctrls.items[0], L"DeviceID");
    if (cid && cid->value.vt == VT_BSTR && cid->value.bstrVal) {
      WCHAR *ec = escape_ref_key(cid->value.bstrVal);
      WCHAR *ant = wb_format(L"Win32_USBController.DeviceID=\"%s\"", ec);
      for (UINT j = 0; j < hubs.count && more; j++) {
        WProp *hid = wo_prop(hubs.items[j], L"DeviceID");
        if (!hid || hid->value.vt != VT_BSTR || !hid->value.bstrVal) {
          continue;
        }
        WCHAR *eh = escape_ref_key(hid->value.bstrVal);
        WCHAR *dep = wb_format(L"Win32_USBHub.DeviceID=\"%s\"", eh);
        WObj *o = wo_spawn(c);
        put_str(o, L"Antecedent", ant);
        put_str(o, L"Dependent", dep);
        more = emit(context, o);
        wo_free(o);
        wb_free(eh);
        wb_free(dep);
      }
      wb_free(ec);
      wb_free(ant);
    }
  }
  wl_free(&ctrls);
  wl_free(&hubs);
  return more;
}

static BOOL thermal_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  ULONG temp_tenths_k = 3102u;
  HANDLE hd = CreateFileW(
    L"\\\\.\\PHYSICALDRIVE0", 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
    OPEN_EXISTING, 0, nullptr);
  if (hd != INVALID_HANDLE_VALUE) {
    ULONG q[3] = {50, 0, 0};
    BYTE tbuf[128] = {};
    DWORD got = 0;
    if (DeviceIoControl(
          hd, 0x002D1400, q, sizeof(q), tbuf, sizeof(tbuf), &got, nullptr) &&
        got >= 40) {
      SHORT celsius = 0;
      memcpy(&celsius, tbuf + 26, sizeof(celsius));
      if (celsius > 0 && celsius < 120) {
        temp_tenths_k = (ULONG)(celsius * 10 + 2732);
      }
    }
    CloseHandle(hd);
  }

  WCHAR inst[192] = L"ACPI\\ThermalZone\\THRM_0";
  HKEY hk = nullptr;
  if (RegOpenKeyExW(
        HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Enum\\ACPI\\PNP0C0B",
        0, KEY_READ, &hk) == 0) {
    WCHAR sub[64] = {};
    DWORD len = RTL_NUMBER_OF(sub);
    if (RegEnumKeyExW(hk, 0, sub, &len, nullptr, nullptr, nullptr, nullptr) ==
        0) {
      _snwprintf(
        inst, RTL_NUMBER_OF(inst) - 1, L"ACPI\\PNP0C0B\\%ls_0", sub);
      inst[RTL_NUMBER_OF(inst) - 1] = 0;
    }
    RegCloseKey(hk);
  }

  ULONG trips[1] = {3432u};
  WObj *o = wo_spawn(c);
  put_bool(o, L"Active", TRUE);
  put_str(o, L"InstanceName", inst);
  put_uint(o, L"CurrentTemperature", temp_tenths_k);
  put_uint(o, L"CriticalTripPoint", 3732u);
  put_uint(o, L"PassiveTripPoint", 3632u);
  put_uint(o, L"ActiveTripPointCount", 1u);
  put_u32_array(o, L"ActiveTripPoint", trips, 1);
  put_uint(o, L"SamplingPeriod", 0u);
  put_uint(o, L"ThermalConstant1", 1u);
  put_uint(o, L"ThermalConstant2", 5u);
  put_uint(o, L"ThermalStamp", 1u);
  put_uint(o, L"Reserved", 0u);
  BOOL more = emit(context, o);
  wo_free(o);
  return more;
}

static BOOL monitor_id_cb(const PNP_DEV *d, void *raw)
{
  PNP_EMIT_CTX *cx = raw;
  BOOL is_mon = (d->pnp_class && wb_eq(d->pnp_class, L"Monitor")) ||
    (d->class_guid &&
     wb_eq(d->class_guid, L"{4d36e96e-e325-11ce-bfc1-08002be10318}"));
  if (!is_mon) {
    return TRUE;
  }
  WCHAR inst[400];
  _snwprintf(inst, RTL_NUMBER_OF(inst) - 1, L"%ls_0", d->id);
  inst[RTL_NUMBER_OF(inst) - 1] = 0;

  WCHAR mfr[8] = {}, prod[8] = {}, ser[32] = {}, uname[32] = {};
  ULONG week = 0, year = 2020;
  BYTE edid[512] = {};
  ULONG edid_len = 0;
  if (read_monitor_edid(d->key_path, edid, sizeof(edid), &edid_len)) {
    USHORT m = (USHORT)((edid[8] << 8) | edid[9]);
    mfr[0] = (WCHAR)(L'@' + ((m >> 10) & 0x1Fu));
    mfr[1] = (WCHAR)(L'@' + ((m >> 5) & 0x1Fu));
    mfr[2] = (WCHAR)(L'@' + (m & 0x1Fu));
    mfr[3] = 0;
    USHORT pcode = (USHORT)(edid[10] | (edid[11] << 8));
    _snwprintf(prod, RTL_NUMBER_OF(prod) - 1, L"%04X", (unsigned)pcode);
    week = edid[16];
    year = 1990u + (ULONG)edid[17];
    parse_edid_text_block(edid, edid_len, 0xFF, ser, RTL_NUMBER_OF(ser));
    parse_edid_text_block(edid, edid_len, 0xFC, uname, RTL_NUMBER_OF(uname));
    if (!ser[0]) {
      ULONG snum = 0;
      memcpy(&snum, edid + 12, sizeof(snum));
      _snwprintf(ser, RTL_NUMBER_OF(ser) - 1, L"%lu", (unsigned long)snum);
    }
  }
  else {
    for (int i = 0; i < 3 && d->dev[i]; i++) {
      mfr[i] = d->dev[i];
    }
    wcscpy(prod, L"0000");
    wcscpy(ser, L"0");
    _snwprintf(uname, RTL_NUMBER_OF(uname) - 1, L"%ls", pnp_display_name(d));
  }
  if (!uname[0]) {
    _snwprintf(uname, RTL_NUMBER_OF(uname) - 1, L"%ls", pnp_display_name(d));
  }

  WObj *o = wo_spawn(cx->cls);
  put_bool(o, L"Active", TRUE);
  put_str(o, L"InstanceName", inst);
  put_u16_text(o, L"ManufacturerName", mfr, 16);
  put_u16_text(o, L"ProductCodeID", prod, 16);
  put_u16_text(o, L"SerialNumberID", ser, 16);
  put_u16_text(o, L"UserFriendlyName", uname, 16);
  put_uint(o, L"UserFriendlyNameLength", (ULONG)wcslen(uname));
  put_uint(o, L"WeekOfManufacture", week);
  put_uint(o, L"YearOfManufacture", year);
  BOOL more = cx->emit(cx->context, o);
  wo_free(o);
  return more;
}

static BOOL monitor_id_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  PNP_EMIT_CTX cx = {c, emit, context, 0, nullptr};
  return pnp_walk_enum(L"DISPLAY", monitor_id_cb, &cx);
}

static BOOL monitor_basic_cb(const PNP_DEV *d, void *raw)
{
  PNP_EMIT_CTX *cx = raw;
  BOOL is_mon = (d->pnp_class && wb_eq(d->pnp_class, L"Monitor")) ||
    (d->class_guid &&
     wb_eq(d->class_guid, L"{4d36e96e-e325-11ce-bfc1-08002be10318}"));
  if (!is_mon) {
    return TRUE;
  }
  WCHAR inst[400];
  _snwprintf(inst, RTL_NUMBER_OF(inst) - 1, L"%ls_0", d->id);
  inst[RTL_NUMBER_OF(inst) - 1] = 0;

  BYTE input_type = 1, max_h = 53, max_v = 30, gamma = 120;
  BYTE edid[512] = {};
  ULONG edid_len = 0;
  if (read_monitor_edid(d->key_path, edid, sizeof(edid), &edid_len)) {
    input_type = (edid[20] & 0x80u) ? 1u : 0u;
    if (edid[21]) {
      max_h = edid[21];
    }
    if (edid[22]) {
      max_v = edid[22];
    }
    gamma = edid[23];
  }

  WObj *o = wo_spawn(cx->cls);
  put_bool(o, L"Active", TRUE);
  put_str(o, L"InstanceName", inst);
  put_uint(o, L"VideoInputType", input_type);
  put_uint(o, L"MaxHorizontalImageSize", max_h);
  put_uint(o, L"MaxVerticalImageSize", max_v);
  put_uint(o, L"DisplayTransferCharacteristic", gamma);
  BOOL more = cx->emit(cx->context, o);
  wo_free(o);
  return more;
}

static BOOL monitor_basic_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  PNP_EMIT_CTX cx = {c, emit, context, 0, nullptr};
  return pnp_walk_enum(L"DISPLAY", monitor_basic_cb, &cx);
}

static BOOL ms_sysinfo_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  HW_INFO hw;
  load_hw_info(&hw);
  WObj *o = wo_spawn(c);
  put_bool(o, L"Active", TRUE);
  put_str(o, L"InstanceName", L"ROOT\\SYSTEM\\0000_0");
  put_str(o, L"BaseBoardManufacturer", hw.board_mfr);
  put_str(o, L"BaseBoardProduct", hw.board_prod);
  put_str(o, L"BaseBoardVersion", hw.board_ver);
  put_uint(o, L"BiosMajorRelease", hw.bios_maj);
  put_uint(o, L"BiosMinorRelease", hw.bios_min);
  put_str(o, L"BIOSReleaseDate", hw.bios_date);
  put_str(o, L"BIOSVendor", hw.bios_vendor);
  put_str(o, L"BIOSVersion", hw.bios_ver);
  put_uint(o, L"ECFirmwareMajorRelease", hw.ec_maj);
  put_uint(o, L"ECFirmwareMinorRelease", hw.ec_min);
  put_str(o, L"SystemFamily", hw.sys_fam);
  put_str(o, L"SystemManufacturer", hw.sys_mfr);
  put_str(o, L"SystemProductName", hw.sys_prod);
  put_str(o, L"SystemSKU", hw.sys_sku);
  put_str(o, L"SystemVersion", hw.sys_ver);
  BOOL more = emit(context, o);
  wo_free(o);
  return more;
}

static BOOL wmi_battery_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  struct {
    BOOLEAN AcOnLine;
    BOOLEAN BatteryPresent;
    BOOLEAN Charging;
    BOOLEAN Discharging;
    BOOLEAN Spare1[3];
    UCHAR Tag;
    ULONG MaxCapacity;
    ULONG RemainingCapacity;
    ULONG Rate;
    ULONG EstimatedTime;
    ULONG DefaultAlert1;
    ULONG DefaultAlert2;
  } bs = {};
  typedef NTSTATUS (NTAPI *PFN_NT_POWER_INFO)(
    ULONG, PVOID, ULONG, PVOID, ULONG);
  PFN_NT_POWER_INFO power_info = (PFN_NT_POWER_INFO)(void *)GetProcAddress(
    GetModuleHandleW(L"ntdll.dll"), "NtPowerInformation");
  if (power_info) {
    if (power_info(5, nullptr, 0, &bs, sizeof(bs)) != 0 || !bs.BatteryPresent) {
      return TRUE;
    }
  }
  else {
    SYSTEM_POWER_STATUS sps = {};
    if (!GetSystemPowerStatus(&sps) || (sps.BatteryFlag & 128)) {
      return TRUE;
    }
    bs.AcOnLine = sps.ACLineStatus == 1;
    bs.BatteryPresent = TRUE;
    bs.Charging = (sps.BatteryFlag & 8) != 0;
    bs.Discharging = !bs.AcOnLine && !bs.Charging;
    bs.MaxCapacity = 50000;
    bs.RemainingCapacity = sps.BatteryLifePercent <= 100
      ? (ULONG)sps.BatteryLifePercent * 500u
      : 50000u;
  }
  WObj *o = wo_spawn(c);
  put_bool(o, L"Active", TRUE);
  put_str(o, L"InstanceName", L"ACPI\\PNP0C0A\\1_0");
  put_bool(o, L"Charging", bs.Charging != 0);
  put_bool(o, L"Discharging", bs.Discharging != 0);
  put_bool(o, L"PowerOnline", bs.AcOnLine != 0);
  put_bool(
    o, L"Critical",
    bs.MaxCapacity && bs.RemainingCapacity * 100ull < bs.MaxCapacity * 5ull);
  put_uint(o, L"RemainingCapacity", bs.RemainingCapacity);
  put_int(o, L"ChargeRate", bs.Charging ? (LONGLONG)bs.Rate : 0);
  put_int(o, L"DischargeRate", bs.Discharging ? (LONGLONG)bs.Rate : 0);
  put_uint(o, L"Tag", bs.Tag ? bs.Tag : 1u);
  put_uint(o, L"Voltage", 11400u);
  BOOL more = emit(context, o);
  wo_free(o);
  return more;
}

static BOOL storage_predict_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  BOOL more = TRUE;
  WCHAR used_pnp[16][256];
  UINT used_count = 0;
  for (ULONG drive_idx = 0; drive_idx < 16 && more; drive_idx++) {
    WCHAR dev_path[32];
    _snwprintf(
      dev_path, RTL_NUMBER_OF(dev_path) - 1, L"\\\\.\\PHYSICALDRIVE%lu",
      (unsigned long)drive_idx);
    dev_path[RTL_NUMBER_OF(dev_path) - 1] = 0;
    HANDLE h = CreateFileW(
      dev_path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
      0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
      if (drive_idx == 0) {
        break;
      }
      continue;
    }
    WCHAR vendor[64] = {}, prod[64] = {}, model[128] = {}, pnp[256] = {};
    ULONG bus_type = 0x01;
    ULONG q[3] = {0, 0, 0};
    UCHAR desc[512] = {};
    DWORD got = 0;
    if (DeviceIoControl(
          h, 0x002D1400, q, sizeof(q), desc, sizeof(desc) - 1, &got,
          nullptr) && got >= 36) {
      ULONG ven_off = *(ULONG *)(desc + 12);
      ULONG prod_off = *(ULONG *)(desc + 16);
      bus_type = *(ULONG *)(desc + 28);
      if (ven_off && ven_off < got) {
        widen_trim(
          vendor, RTL_NUMBER_OF(vendor), (const char *)(desc + ven_off));
      }
      if (prod_off && prod_off < got) {
        widen_trim(prod, RTL_NUMBER_OF(prod), (const char *)(desc + prod_off));
      }
    }
    BOOL predict = FALSE;
    ULONG tq[3] = {50, 0, 0};
    BYTE tbuf[128] = {};
    if (DeviceIoControl(
          h, 0x002D1400, tq, sizeof(tq), tbuf, sizeof(tbuf), &got, nullptr) &&
        got >= 40) {
      if (tbuf[34]) {
        predict = TRUE;
      }
    }
    CloseHandle(h);
    format_disk_model(vendor, prod, model, RTL_NUMBER_OF(model));
    find_disk_pnp_id(
      pnp, RTL_NUMBER_OF(pnp), model, prod, bus_type, used_pnp, &used_count,
      RTL_NUMBER_OF(used_pnp));
    WCHAR inst[280];
    if (pnp[0]) {
      _snwprintf(inst, RTL_NUMBER_OF(inst) - 1, L"%ls_0", pnp);
    }
    else {
      _snwprintf(
        inst, RTL_NUMBER_OF(inst) - 1, L"PHYSICALDRIVE%lu_0",
        (unsigned long)drive_idx);
    }
    inst[RTL_NUMBER_OF(inst) - 1] = 0;

    WObj *o = wo_spawn(c);
    put_bool(o, L"Active", TRUE);
    put_str(o, L"InstanceName", inst);
    put_bool(o, L"PredictFailure", predict);
    put_uint(o, L"Reason", predict ? 1u : 0u);
    more = emit(context, o);
    wo_free(o);
  }
  return more;
}

static HKEY stdreg_root(WObj *in)
{
  WProp *p = in ? wo_prop(in, L"hDefKey") : nullptr;
  if (!p || wv_is_null(&p->value)) {
    return HKEY_LOCAL_MACHINE;
  }
  ULONG v = 0x80000002u;
  if (p->value.vt == VT_I4 || p->value.vt == VT_UI4) {
    v = (ULONG)p->value.lVal;
  }
  else if (p->value.vt == VT_I8 || p->value.vt == VT_UI8) {
    v = (ULONG)p->value.ullVal;
  }
  switch (v) {
    case 0x80000000u:
      return HKEY_CLASSES_ROOT;
    case 0x80000001u:
      return HKEY_CURRENT_USER;
    case 0x80000002u:
      return HKEY_LOCAL_MACHINE;
    case 0x80000003u:
      return HKEY_USERS;
    case 0x80000005u:
      return HKEY_CURRENT_CONFIG;
    default:
      return HKEY_LOCAL_MACHINE;
  }
}

static const WCHAR *stdreg_str_arg(WObj *in, const WCHAR *name)
{
  WProp *p = in ? wo_prop(in, name) : nullptr;
  if (!p || p->value.vt != VT_BSTR || !p->value.bstrVal) {
    return L"";
  }
  return p->value.bstrVal;
}

static BOOL stdreg_u64_arg(WObj *in, const WCHAR *name, ULONGLONG *out)
{
  WProp *p = in ? wo_prop(in, name) : nullptr;
  if (!p || wv_is_null(&p->value)) {
    return FALSE;
  }
  if (p->value.vt == VT_I4 || p->value.vt == VT_UI4) {
    *out = (ULONG)p->value.lVal;
    return TRUE;
  }
  if (p->value.vt == VT_I8 || p->value.vt == VT_UI8) {
    *out = p->value.ullVal;
    return TRUE;
  }
  if (p->value.vt == VT_BSTR && p->value.bstrVal) {
    ULONGLONG v = 0;
    const WCHAR *s = p->value.bstrVal;
    while (*s == L' ') {
      s++;
    }
    if (!*s) {
      return FALSE;
    }
    while (*s >= L'0' && *s <= L'9') {
      v = v * 10ull + (ULONGLONG)(*s - L'0');
      s++;
    }
    *out = v;
    return TRUE;
  }
  return FALSE;
}

static BOOL stdregprov_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  (void)c;
  (void)emit;
  (void)context;
  return TRUE;
}

#define WMI_ERR_DATATYPE_MISMATCH 1629L

static HRESULT stdregprov_method(
  WNs *ns, const WCHAR *key, const WCHAR *method, WObj *in, WObj **out)
{
  (void)key;
  WObj *cls = wr_find_class(ns, L"StdRegProv");
  WMeth *m = cls ? wo_meth(cls, method) : nullptr;
  if (!m) {
    return WBEM_E_INVALID_METHOD;
  }
  WObj *res = m->out
    ? wo_spawn(m->out)
    : wo_new(FALSE, L"__PARAMETERS", nullptr);
  HKEY root = stdreg_root(in);
  const WCHAR *sub = stdreg_str_arg(in, L"sSubKeyName");
  const WCHAR *vname = stdreg_str_arg(in, L"sValueName");
  LSTATUS status = ERROR_INVALID_FUNCTION;

  if (wb_eq(method, L"CreateKey")) {
    HKEY hk = nullptr;
    status = RegCreateKeyExW(
      root, sub, 0, nullptr, 0, KEY_WRITE, nullptr, &hk, nullptr);
    if (!status && hk) {
      RegCloseKey(hk);
    }
  }
  else if (wb_eq(method, L"DeleteKey")) {
    status = RegDeleteKeyW(root, sub);
  }
  else if (wb_eq(method, L"DeleteValue")) {
    HKEY hk = nullptr;
    status = RegOpenKeyExW(root, sub, 0, KEY_SET_VALUE, &hk);
    if (!status) {
      status = RegDeleteValueW(hk, vname);
      RegCloseKey(hk);
    }
  }
  else if (wb_eq(method, L"CheckAccess")) {
    ULONGLONG req = KEY_READ;
    stdreg_u64_arg(in, L"uRequired", &req);
    HKEY hk = nullptr;
    status = RegOpenKeyExW(root, sub, 0, (REGSAM)req, &hk);
    if (!status && hk) {
      RegCloseKey(hk);
    }
    put_bool(res, L"bGranted", status == 0);
  }
  else if (wb_eq(method, L"EnumKey")) {
    HKEY hk = nullptr;
    status = RegOpenKeyExW(root, sub, 0, KEY_ENUMERATE_SUB_KEYS, &hk);
    if (!status) {
      WCHAR **names = nullptr;
      UINT cnt = 0, cap = 0;
      for (DWORD i = 0;; i++) {
        WCHAR buf[256];
        DWORD len = RTL_NUMBER_OF(buf);
        LSTATUS rc = RegEnumKeyExW(
          hk, i, buf, &len, nullptr, nullptr, nullptr, nullptr);
        if (rc == ERROR_NO_MORE_ITEMS) {
          break;
        }
        if (rc != 0) {
          status = rc;
          break;
        }
        WB_GROW(names, cnt, cap);
        names[cnt++] = wb_wcsdup(buf);
      }
      RegCloseKey(hk);
      if (!status && cnt) {
        put_strings(res, L"sNames", (const WCHAR *const *)names, cnt);
      }
      free_string_list(names, cnt);
    }
  }
  else if (wb_eq(method, L"EnumValues")) {
    HKEY hk = nullptr;
    status = RegOpenKeyExW(root, sub, 0, KEY_QUERY_VALUE, &hk);
    if (!status) {
      WCHAR **names = nullptr;
      LONG *types = nullptr;
      UINT cnt = 0, cap = 0, tcap = 0;
      for (DWORD i = 0;; i++) {
        WCHAR buf[256];
        DWORD len = RTL_NUMBER_OF(buf);
        DWORD type = 0;
        LSTATUS rc = RegEnumValueW(
          hk, i, buf, &len, nullptr, &type, nullptr, nullptr);
        if (rc == ERROR_NO_MORE_ITEMS) {
          break;
        }
        if (rc != 0) {
          status = rc;
          break;
        }
        WB_GROW(names, cnt, cap);
        WB_GROW(types, cnt, tcap);
        names[cnt] = wb_wcsdup(buf);
        types[cnt] = (LONG)type;
        cnt++;
      }
      RegCloseKey(hk);
      if (!status && cnt) {
        put_strings(res, L"sNames", (const WCHAR *const *)names, cnt);
        put_i32_array(res, L"Types", types, cnt);
      }
      free_string_list(names, cnt);
      wb_free(types);
    }
  }
  else if (wb_eq(method, L"GetStringValue") ||
           wb_eq(method, L"GetExpandedStringValue")) {
    BOOL expand = wb_eq(method, L"GetExpandedStringValue");
    HKEY hk = nullptr;
    status = RegOpenKeyExW(root, sub, 0, KEY_QUERY_VALUE, &hk);
    if (!status) {
      DWORD size = 0, type = 0;
      status = RegQueryValueExW(hk, vname, nullptr, &type, nullptr, &size);
      if (!status && type != REG_SZ && type != REG_EXPAND_SZ) {
        status = WMI_ERR_DATATYPE_MISMATCH;
      }
      if (!status) {
        WCHAR *buf = wb_alloc(size + sizeof(WCHAR) * 2);
        if (!buf) {
          status = ERROR_OUTOFMEMORY;
        }
        else {
          status = RegQueryValueExW(
            hk, vname, nullptr, &type, (BYTE *)buf, &size);
          if (!status) {
            buf[size / sizeof(WCHAR)] = 0;
            if (expand) {
              DWORD need = ExpandEnvironmentStringsW(buf, nullptr, 0);
              if (need > 0) {
                WCHAR *exp = wb_alloc((need + 1) * sizeof(WCHAR));
                if (exp && ExpandEnvironmentStringsW(buf, exp, need)) {
                  put_str(res, L"sValue", exp);
                }
                else {
                  put_str(res, L"sValue", buf);
                }
                wb_free(exp);
              }
              else {
                put_str(res, L"sValue", buf);
              }
            }
            else {
              put_str(res, L"sValue", buf);
            }
          }
          wb_free(buf);
        }
      }
      RegCloseKey(hk);
    }
  }
  else if (wb_eq(method, L"GetDWORDValue")) {
    HKEY hk = nullptr;
    status = RegOpenKeyExW(root, sub, 0, KEY_QUERY_VALUE, &hk);
    if (!status) {
      DWORD val = 0, size = sizeof(val), type = 0;
      status = RegQueryValueExW(hk, vname, nullptr, &type, (BYTE *)&val, &size);
      RegCloseKey(hk);
      if (!status && type != REG_DWORD) {
        status = WMI_ERR_DATATYPE_MISMATCH;
      }
      if (!status) {
        put_uint(res, L"uValue", val);
      }
    }
  }
  else if (wb_eq(method, L"GetQWORDValue")) {
    HKEY hk = nullptr;
    status = RegOpenKeyExW(root, sub, 0, KEY_QUERY_VALUE, &hk);
    if (!status) {
      ULONGLONG val = 0;
      DWORD size = sizeof(val), type = 0;
      status = RegQueryValueExW(hk, vname, nullptr, &type, (BYTE *)&val, &size);
      RegCloseKey(hk);
      if (!status && type != REG_QWORD) {
        status = WMI_ERR_DATATYPE_MISMATCH;
      }
      if (!status) {
        put_uint(res, L"uValue", val);
      }
    }
  }
  else if (wb_eq(method, L"GetBinaryValue")) {
    HKEY hk = nullptr;
    status = RegOpenKeyExW(root, sub, 0, KEY_QUERY_VALUE, &hk);
    if (!status) {
      DWORD size = 0, type = 0;
      status = RegQueryValueExW(hk, vname, nullptr, &type, nullptr, &size);
      if (!status && type != REG_BINARY) {
        status = WMI_ERR_DATATYPE_MISMATCH;
      }
      if (!status) {
        BYTE *buf = wb_alloc(size ? size : 1);
        if (!buf) {
          status = ERROR_OUTOFMEMORY;
        }
        else {
          status = RegQueryValueExW(hk, vname, nullptr, &type, buf, &size);
          if (!status) {
            put_bytes(res, L"uValue", buf, size);
          }
          wb_free(buf);
        }
      }
      RegCloseKey(hk);
    }
  }
  else if (wb_eq(method, L"GetMultiStringValue")) {
    HKEY hk = nullptr;
    status = RegOpenKeyExW(root, sub, 0, KEY_QUERY_VALUE, &hk);
    if (!status) {
      DWORD size = 0, type = 0;
      status = RegQueryValueExW(hk, vname, nullptr, &type, nullptr, &size);
      if (!status && type != REG_MULTI_SZ) {
        status = WMI_ERR_DATATYPE_MISMATCH;
      }
      if (!status) {
        WCHAR *buf = wb_alloc(size + sizeof(WCHAR) * 2);
        if (!buf) {
          status = ERROR_OUTOFMEMORY;
        }
        else {
          status = RegQueryValueExW(
            hk, vname, nullptr, &type, (BYTE *)buf, &size);
          if (!status) {
            WCHAR **list = nullptr;
            UINT cnt = 0, cap = 0;
            const WCHAR *end = buf + size / sizeof(WCHAR);
            for (const WCHAR *p = buf; p < end && *p;) {
              WB_GROW(list, cnt, cap);
              list[cnt++] = wb_wcsdup(p);
              p += wcslen(p) + 1;
            }
            if (cnt) {
              put_strings(res, L"sValue", (const WCHAR *const *)list, cnt);
            }
            free_string_list(list, cnt);
          }
          wb_free(buf);
        }
      }
      RegCloseKey(hk);
    }
  }
  else if (wb_eq(method, L"SetStringValue") ||
           wb_eq(method, L"SetExpandedStringValue")) {
    DWORD rtype = wb_eq(method, L"SetExpandedStringValue")
      ? REG_EXPAND_SZ
      : REG_SZ;
    const WCHAR *val = stdreg_str_arg(in, L"sValue");
    HKEY hk = nullptr;
    status = RegOpenKeyExW(root, sub, 0, KEY_SET_VALUE, &hk);
    if (!status) {
      status = RegSetValueExW(
        hk, vname, 0, rtype, (const BYTE *)val,
        (DWORD)((wcslen(val) + 1) * sizeof(WCHAR)));
      RegCloseKey(hk);
    }
  }
  else if (wb_eq(method, L"SetDWORDValue")) {
    ULONGLONG v = 0;
    if (!stdreg_u64_arg(in, L"uValue", &v)) {
      status = ERROR_INVALID_PARAMETER;
    }
    else {
      DWORD dv = (DWORD)v;
      HKEY hk = nullptr;
      status = RegOpenKeyExW(root, sub, 0, KEY_SET_VALUE, &hk);
      if (!status) {
        status = RegSetValueExW(
          hk, vname, 0, REG_DWORD, (const BYTE *)&dv, sizeof(dv));
        RegCloseKey(hk);
      }
    }
  }
  else if (wb_eq(method, L"SetQWORDValue")) {
    ULONGLONG v = 0;
    if (!stdreg_u64_arg(in, L"uValue", &v)) {
      status = ERROR_INVALID_PARAMETER;
    }
    else {
      HKEY hk = nullptr;
      status = RegOpenKeyExW(root, sub, 0, KEY_SET_VALUE, &hk);
      if (!status) {
        status = RegSetValueExW(
          hk, vname, 0, REG_QWORD, (const BYTE *)&v, sizeof(v));
        RegCloseKey(hk);
      }
    }
  }
  else if (wb_eq(method, L"SetBinaryValue")) {
    WProp *p = in ? wo_prop(in, L"uValue") : nullptr;
    if (!p || !(p->value.vt & VT_ARRAY) || !p->value.parray) {
      status = ERROR_INVALID_PARAMETER;
    }
    else {
      LONG low = 0, high = -1;
      SafeArrayGetLBound(p->value.parray, 1, &low);
      SafeArrayGetUBound(p->value.parray, 1, &high);
      ULONG cnt = high >= low ? (ULONG)(high - low + 1) : 0;
      BYTE *buf = wb_alloc(cnt ? cnt : 1);
      VARTYPE evt = (VARTYPE)(p->value.vt & VT_TYPEMASK);
      for (ULONG i = 0; buf && i < cnt; i++) {
        LONG idx = low + (LONG)i;
        if (evt == VT_UI1) {
          SafeArrayGetElement(p->value.parray, &idx, &buf[i]);
        }
        else if (evt == VT_I4) {
          LONG lv = 0;
          SafeArrayGetElement(p->value.parray, &idx, &lv);
          buf[i] = (BYTE)lv;
        }
        else if (evt == VT_VARIANT) {
          VARIANT item;
          VariantInit(&item);
          if (SUCCEEDED(SafeArrayGetElement(p->value.parray, &idx, &item))) {
            buf[i] = item.vt == VT_UI1 ? item.bVal : (BYTE)item.lVal;
            VariantClear(&item);
          }
        }
      }
      HKEY hk = nullptr;
      status = buf ? RegOpenKeyExW(root, sub, 0, KEY_SET_VALUE, &hk)
                   : ERROR_OUTOFMEMORY;
      if (!status) {
        status = RegSetValueExW(hk, vname, 0, REG_BINARY, buf, cnt);
        RegCloseKey(hk);
      }
      wb_free(buf);
    }
  }
  else if (wb_eq(method, L"SetMultiStringValue")) {
    WProp *p = in ? wo_prop(in, L"sValue") : nullptr;
    if (!p || !(p->value.vt & VT_ARRAY) || !p->value.parray) {
      status = ERROR_INVALID_PARAMETER;
    }
    else {
      LONG low = 0, high = -1;
      SafeArrayGetLBound(p->value.parray, 1, &low);
      SafeArrayGetUBound(p->value.parray, 1, &high);
      VARTYPE evt = (VARTYPE)(p->value.vt & VT_TYPEMASK);
      WBuf multi = {};
      for (LONG i = low; i <= high; i++) {
        BSTR bs = nullptr;
        if (evt == VT_BSTR) {
          SafeArrayGetElement(p->value.parray, &i, &bs);
        }
        else if (evt == VT_VARIANT) {
          VARIANT item;
          VariantInit(&item);
          if (SUCCEEDED(SafeArrayGetElement(p->value.parray, &i, &item))) {
            if (item.vt == VT_BSTR && item.bstrVal) {
              bs = SysAllocString(item.bstrVal);
            }
            VariantClear(&item);
          }
        }
        if (bs) {
          wb_buf_add(&multi, bs);
          wb_buf_addc(&multi, 0);
          SysFreeString(bs);
        }
      }
      wb_buf_addc(&multi, 0);
      HKEY hk = nullptr;
      status = RegOpenKeyExW(root, sub, 0, KEY_SET_VALUE, &hk);
      if (!status) {
        DWORD bytes = (DWORD)(multi.length * sizeof(WCHAR));
        status = RegSetValueExW(
          hk, vname, 0, REG_MULTI_SZ,
          (const BYTE *)(multi.text ? multi.text : L"\0"),
          bytes ? bytes : sizeof(WCHAR) * 2);
        RegCloseKey(hk);
      }
      wb_free(multi.text);
    }
  }
  else {
    wo_free(res);
    return WBEM_E_INVALID_METHOD;
  }

  put_uint(res, L"ReturnValue", (ULONG)status);
  *out = res;
  return S_OK;
}

static ULONG get_boot_disk_number(void)
{
  WCHAR win[MAX_PATH] = {};
  GetSystemWindowsDirectoryW(win, MAX_PATH);
  WCHAR vpath[8] = {L'\\', L'\\', L'.', L'\\', win[0] ? win[0] : L'C', L':', 0};
  HANDLE h = CreateFileW(
    vpath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
    0, nullptr);
  ULONG num = 0;
  if (h != INVALID_HANDLE_VALUE) {
    struct {
      DWORD DeviceType;
      DWORD DeviceNumber;
      DWORD PartitionNumber;
    } sdn = {};
    DWORD got = 0;
    if (DeviceIoControl(
          h, 0x002D1080u, nullptr, 0, &sdn, sizeof(sdn), &got, nullptr) &&
        got >= sizeof(sdn)) {
      num = sdn.DeviceNumber;
    }
    CloseHandle(h);
  }
  return num;
}

static BOOL msft_storage_disk_enum(
  WObj *c, BOOL is_physical, WEmit emit, void *context)
{
  ULONG boot_disk = get_boot_disk_number();
  BOOL more = TRUE;
  WCHAR used_pnp[16][256];
  UINT used_count = 0;

  for (ULONG drive_idx = 0; drive_idx < 16 && more; drive_idx++) {
    WCHAR dev_path[32];
    _snwprintf(
      dev_path, RTL_NUMBER_OF(dev_path) - 1, L"\\\\.\\PHYSICALDRIVE%lu",
      (unsigned long)drive_idx);
    dev_path[RTL_NUMBER_OF(dev_path) - 1] = 0;
    HANDLE h = CreateFileW(
      dev_path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
      0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
      if (drive_idx == 0) {
        break;
      }
      continue;
    }

    WCHAR vendor[64] = {}, prod[64] = {}, model[128] = {};
    WCHAR serial[64] = {}, fw[32] = {}, pnp[256] = {}, gpt_guid[48] = {};
    ULONG bus_type = 17u;
    ULONG logical_sec = 512u, phys_sec = 512u;
    ULONG part_style = 0u, part_count = 0u, sig = 0u;
    ULONGLONG total_size = drive_idx == 0 ? disk_bytes() : 0;
    ULONGLONG alloc_size = 0;
    BOOL incurs_seek = FALSE;
    BOOL has_seek = FALSE;

    ULONG q[3] = {0, 0, 0};
    UCHAR desc[512] = {};
    DWORD got = 0;
    if (DeviceIoControl(
          h, 0x002D1400, q, sizeof(q), desc, sizeof(desc) - 1, &got,
          nullptr) && got >= 36) {
      ULONG ven_off = *(ULONG *)(desc + 12);
      ULONG prod_off = *(ULONG *)(desc + 16);
      ULONG rev_off = *(ULONG *)(desc + 20);
      ULONG ser_off = *(ULONG *)(desc + 24);
      bus_type = *(ULONG *)(desc + 28);
      if (ven_off && ven_off < got) {
        widen_trim(
          vendor, RTL_NUMBER_OF(vendor), (const char *)(desc + ven_off));
      }
      if (prod_off && prod_off < got) {
        widen_trim(prod, RTL_NUMBER_OF(prod), (const char *)(desc + prod_off));
      }
      if (rev_off && rev_off < got) {
        widen_trim(fw, RTL_NUMBER_OF(fw), (const char *)(desc + rev_off));
      }
      if (ser_off && ser_off < got) {
        widen_trim(
          serial, RTL_NUMBER_OF(serial), (const char *)(desc + ser_off));
      }
    }

    ULONG aq[3] = {6, 0, 0};
    ULONG align[7] = {};
    if (DeviceIoControl(
          h, 0x002D1400, aq, sizeof(aq), align, sizeof(align), &got, nullptr) &&
        got >= 24) {
      if (align[4]) {
        logical_sec = align[4];
      }
      if (align[5]) {
        phys_sec = align[5];
      }
    }

    ULONG sq[3] = {7, 0, 0};
    BYTE sp[16] = {};
    if (DeviceIoControl(
          h, 0x002D1400, sq, sizeof(sq), sp, sizeof(sp), &got, nullptr) &&
        got >= 9) {
      incurs_seek = sp[8] != 0;
      has_seek = TRUE;
    }

    struct {
      LONGLONG Cylinders;
      ULONG MediaType;
      ULONG TracksPerCylinder;
      ULONG SectorsPerTrack;
      ULONG BytesPerSector;
      LONGLONG DiskSize;
    } geom = {};
    if (DeviceIoControl(
          h, 0x000700A0, nullptr, 0, &geom, sizeof(geom), &got, nullptr) &&
        got >= sizeof(geom)) {
      if (geom.BytesPerSector && logical_sec == 512u) {
        logical_sec = geom.BytesPerSector;
      }
      if (geom.DiskSize > 0) {
        total_size = (ULONGLONG)geom.DiskSize;
      }
    }

    BYTE layout_buf[48 + 32 * 144];
    memset(layout_buf, 0, sizeof(layout_buf));
    if (DeviceIoControl(
          h, 0x00070050, nullptr, 0, layout_buf, sizeof(layout_buf), &got,
          nullptr) && got >= 48) {
      ULONG style = *(ULONG *)(layout_buf + 0);
      ULONG count = *(ULONG *)(layout_buf + 4);
      if (style == 0) {
        part_style = 1;
        sig = *(ULONG *)(layout_buf + 8);
      }
      else if (style == 1) {
        part_style = 2;
        GUID g;
        memcpy(&g, layout_buf + 8, sizeof(g));
        _snwprintf(
          gpt_guid, RTL_NUMBER_OF(gpt_guid) - 1,
          L"{%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}", g.Data1,
          g.Data2, g.Data3, g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3],
          g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
      }
      if (count > 32) {
        count = 32;
      }
      for (ULONG pi = 0; pi < count && 48 + (pi + 1) * 144 <= got; pi++) {
        const BYTE *pe = layout_buf + 48 + pi * 144;
        LONGLONG plen = 0;
        ULONG pnum = 0;
        memcpy(&plen, pe + 16, sizeof(plen));
        memcpy(&pnum, pe + 24, sizeof(pnum));
        if (plen > 0 && pnum > 0) {
          part_count++;
          alloc_size += (ULONGLONG)plen;
        }
      }
    }
    CloseHandle(h);

    if (!alloc_size) {
      alloc_size = total_size;
    }
    format_disk_model(vendor, prod, model, RTL_NUMBER_OF(model));
    find_disk_pnp_id(
      pnp, RTL_NUMBER_OF(pnp), model, prod, bus_type, used_pnp, &used_count,
      RTL_NUMBER_OF(used_pnp));

    WCHAR obj_id[128];
    _snwprintf(
      obj_id, RTL_NUMBER_OF(obj_id) - 1,
      is_physical ? L"MSFT_PhysicalDisk:%lu" : L"MSFT_Disk:%lu",
      (unsigned long)drive_idx);
    obj_id[RTL_NUMBER_OF(obj_id) - 1] = 0;
    const WCHAR *uid = serial[0] ? serial : (gpt_guid[0] ? gpt_guid : dev_path);
    USHORT uid_fmt = serial[0] ? 1u : (gpt_guid[0] ? 8u : 0u);
    USHORT op_status = 2u;

    WObj *o = wo_spawn(c);
    put_str(o, L"ObjectId", obj_id);
    put_str(o, L"UniqueId", uid);
    put_uint(o, L"UniqueIdFormat", uid_fmt);
    put_str(o, L"FriendlyName", model[0] ? model : dev_path);
    put_str(o, L"Manufacturer", vendor);
    put_str(o, L"Model", prod[0] ? prod : model);
    put_str(o, L"SerialNumber", serial);
    put_str(o, L"FirmwareVersion", fw);
    put_uint(o, L"Size", total_size);
    put_uint(o, L"AllocatedSize", alloc_size);
    put_uint(o, L"LogicalSectorSize", logical_sec);
    put_uint(o, L"PhysicalSectorSize", phys_sec);
    put_uint(o, L"BusType", bus_type);
    put_uint(o, L"HealthStatus", 0u);
    put_u16_array(o, L"OperationalStatus", &op_status, 1);

    if (is_physical) {
      WCHAR did[16];
      _snwprintf(
        did, RTL_NUMBER_OF(did) - 1, L"%lu", (unsigned long)drive_idx);
      did[RTL_NUMBER_OF(did) - 1] = 0;
      USHORT media_type = has_seek ? (incurs_seek ? 3u : 4u)
        : (bus_type == 17u ? 4u : 0u);
      USHORT spindle = (media_type == 4u)
        ? 0u
        : (media_type == 3u ? 7200u : 0u);
      USHORT cannot_reason = 7u;
      USHORT sup_usage = 1u;
      put_str(o, L"DeviceId", did);
      put_str(o, L"Description", model);
      put_uint(o, L"MediaType", media_type);
      put_uint(o, L"SpindleSpeed", spindle);
      put_uint(o, L"Usage", 1u);
      put_bool(o, L"CanPool", FALSE);
      put_u16_array(o, L"CannotPoolReason", &cannot_reason, 1);
      put_bool(o, L"IsPartial", FALSE);
      put_bool(o, L"IsIndicationEnabled", FALSE);
      put_u16_array(o, L"SupportedUsages", &sup_usage, 1);
      put_uint(o, L"VirtualDiskFootprint", 0u);
    }
    else {
      put_uint(o, L"Number", drive_idx);
      put_str(o, L"Path", pnp[0] ? pnp : dev_path);
      put_str(o, L"Location", pnp);
      put_uint(o, L"NumberOfPartitions", part_count);
      put_uint(o, L"PartitionStyle", part_style);
      if (part_style == 1) {
        put_uint(o, L"Signature", sig);
      }
      if (gpt_guid[0]) {
        put_str(o, L"Guid", gpt_guid);
      }
      put_uint(o, L"ProvisioningType", 2u);
      put_bool(o, L"IsBoot", drive_idx == boot_disk);
      put_bool(o, L"IsSystem", drive_idx == boot_disk);
      put_bool(o, L"IsOffline", FALSE);
      put_bool(o, L"IsReadOnly", FALSE);
      put_bool(o, L"IsClustered", FALSE);
      put_bool(o, L"IsScaleOut", FALSE);
      put_bool(o, L"IsHighlyAvailable", FALSE);
      put_uint(o, L"OfflineReason", 0u);
      put_uint(
        o, L"LargestFreeExtent",
        total_size > alloc_size ? total_size - alloc_size : 0);
    }
    more = emit(context, o);
    wo_free(o);
  }
  return more;
}

static BOOL msft_disk_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  return msft_storage_disk_enum(c, FALSE, emit, context);
}

static BOOL msft_physdisk_enum(WNs *ns, WObj *c, WEmit emit, void *context)
{
  (void)ns;
  return msft_storage_disk_enum(c, TRUE, emit, context);
}

static const Native NATIVES[] = {
  {L"Win32_OperatingSystem", os_enum, nullptr},
  {L"Win32_ComputerSystem", computer_enum, nullptr},
  {L"Win32_Processor", processor_enum, nullptr},
  {L"Win32_PhysicalMemory", memory_enum, nullptr},
  {L"Win32_LogicalDisk", disk_enum, nullptr},
  {L"Win32_VideoController", video_enum, nullptr},
  {L"Win32_Battery", battery_enum, nullptr},
  {L"Win32_DiskDrive", diskdrive_enum, nullptr},
  {L"Win32_DiskPartition", partition_enum, nullptr},
  {L"Win32_PhysicalMedia", physmedia_enum, nullptr},
  {L"Win32_BaseBoard", baseboard_enum, nullptr},
  {L"Win32_BIOS", bios_enum, nullptr},
  {L"Win32_ComputerSystemProduct", csproduct_enum, nullptr},
  {L"Win32_SystemEnclosure", enclosure_enum, nullptr},
  {L"Win32_NetworkAdapter", netadapter_enum, nullptr},
  {L"Win32_NetworkAdapterConfiguration", netconfig_enum, nullptr},
  {L"Win32_Service", service_enum, service_method},
  {L"Win32_SystemDriver", sysdriver_enum, service_method},
  {L"Win32_Process", process_enum, process_method},
  {L"Win32_PnPEntity", pnp_entity_enum, nullptr},
  {L"Win32_SoundDevice", sound_enum, nullptr},
  {L"Win32_USBController", usb_ctrl_enum, nullptr},
  {L"Win32_USBHub", usb_hub_enum, nullptr},
  {L"Win32_DesktopMonitor", monitor_enum, nullptr},
  {L"Win32_PnPSignedDriver", signed_driver_enum, nullptr},
  {L"Win32_CacheMemory", cache_enum, nullptr},
  {L"Win32_Keyboard", keyboard_enum, nullptr},
  {L"Win32_PointingDevice", pointing_enum, nullptr},
  {L"Win32_DiskDriveToDiskPartition", assoc_disk_part_enum, nullptr},
  {L"Win32_LogicalDiskToPartition", assoc_logdisk_part_enum, nullptr},
  {L"Win32_NetworkAdapterSetting", assoc_net_setting_enum, nullptr},
  {L"Win32_DiskDrivePhysicalMedia", assoc_disk_media_enum, nullptr},
  {L"Win32_AssociatedProcessorMemory", assoc_cpu_cache_enum, nullptr},
  {L"Win32_USBControllerDevice", assoc_usb_dev_enum, nullptr},
  {L"MSSmBios_RawSMBiosTables", rawsmbios_enum, nullptr},
  {L"MSAcpi_ThermalZoneTemperature", thermal_enum, nullptr},
  {L"WmiMonitorID", monitor_id_enum, nullptr},
  {L"WmiMonitorBasicDisplayParams", monitor_basic_enum, nullptr},
  {L"MS_SystemInformation", ms_sysinfo_enum, nullptr},
  {L"BatteryStatus", wmi_battery_enum, nullptr},
  {L"MSStorageDriver_FailurePredictStatus", storage_predict_enum, nullptr},
  {L"StdRegProv", stdregprov_enum, stdregprov_method},
  {L"MSFT_Disk", msft_disk_enum, nullptr},
  {L"MSFT_PhysicalDisk", msft_physdisk_enum, nullptr},
  {L"Win32_Tpm", tpm_enum, tpm_method},
  {L"Win32_DeviceGuard", deviceguard_enum, nullptr},
  {L"SoftwareLicensingService", wprov_spp_service_enum, wprov_spp_service_method},
  {L"SoftwareLicensingProduct", wprov_spp_product_enum, wprov_spp_product_method},
  {L"AntiVirusProduct", sc2_defender_enum, nullptr},
  {L"AntiSpywareProduct", sc2_defender_enum, nullptr},
};

static const Native *find_native(const WCHAR *name)
{
    for (UINT i = 0; i < RTL_NUMBER_OF(NATIVES); i++)
        if (wb_eq(NATIVES[i].class_name, name))
            return &NATIVES[i];
    return nullptr;
}

/* ------------------------------------------------------------------ the entry points */

HRESULT wprov_enum(WNs *ns, const WCHAR *class_name, BOOL deep, WEmit emit, void *context)
{
    WObj *base = wr_find_class(ns, class_name);
    if (!base)
        return WBEM_E_INVALID_CLASS;
    WObj **subs = nullptr;
    UINT sub_count = deep ? wr_subclasses(ns, class_name, TRUE, &subs) : 0;
    HRESULT hr = S_OK;
    for (UINT i = 0; i <= sub_count && SUCCEEDED(hr); i++) {
        WObj *c = i ? subs[i - 1] : base;
        if (wq_true(&c->quals, L"abstract"))
            continue;
        const Native *native = find_native(c->name);
        if (native && !native->enumerate(ns, c, emit, context))
            break;
        BOOL stop = FALSE;
        for (UINT k = 0; k < ns->instance_count && !stop; k++) {
            if (!wb_eq(ns->instances[k]->name, c->name))
                continue;
            WObj *copy = wo_clone(ns->instances[k]);
            copy->builtin = FALSE;
            stop = !emit(context, copy);
            wo_free(copy);
        }
        if (stop)
            break;
    }
    wb_free(subs);
    return hr;
}

typedef struct FindState {
    const WPath *path;
    WObj *found;
} FindState;

static BOOL key_matches(const WObj *o, const WPath *path)
{
    for (UINT i = 0; i < path->key_count; i++) {
        const WKey *k = &path->keys[i];
        const WProp *p = nullptr;
        if (k->name) {
            p = wo_prop(o, k->name);
        } else {
            for (UINT j = 0; j < o->prop_count; j++)
                if (wq_true(&o->props[j].quals, L"key")) {
                    p = &o->props[j];
                    break;
                }
        }
        if (!p || !wq_true(&p->quals, L"key"))
            return FALSE;
        VARIANT want;
        wv_init(&want);
        if (FAILED(wv_coerce(&want, &k->value, p->type)))
            return FALSE;
        int order;
        BOOL same = wv_compare(&p->value, &want, p->type, &order) && order == 0;
        VariantClear(&want);
        if (!same)
            return FALSE;
    }
    return path->key_count > 0 || path->singleton;
}

static BOOL find_emit(void *context, WObj *object)
{
    FindState *s = context;
    if (!key_matches(object, s->path))
        return TRUE;
    s->found = wo_clone(object);
    return FALSE;
}

HRESULT wprov_get(WNs *ns, const WCHAR *relpath, WObj **object)
{
    WPath path;
    wp_init(&path);
    HRESULT hr = wp_parse(&path, relpath, WBEMPATH_CREATE_ACCEPT_ALL);
    if (FAILED(hr) || !path.has_class || !path.class_name) {
        wp_free(&path);
        return FAILED(hr) ? hr : WBEM_E_INVALID_OBJECT_PATH;
    }
    WObj *c = wr_find_class(ns, path.class_name);
    if (!c) {
        wp_free(&path);
        return WBEM_E_NOT_FOUND;
    }
    if (!path.key_count && !path.singleton) {
        *object = wo_clone(c);
        wp_free(&path);
        return S_OK;
    }
    FindState state = {&path, nullptr};
    wprov_enum(ns, c->name, FALSE, find_emit, &state);
    wp_free(&path);
    if (!state.found)
        return WBEM_E_NOT_FOUND;
    *object = state.found;
    return S_OK;
}

HRESULT wprov_put(WNs *ns, WObj *instance, LONG flags)
{
    if (find_native(instance->name))
        return WBEM_E_PROVIDER_NOT_CAPABLE;
    return wr_put_instance(ns, instance, flags);
}

HRESULT wprov_delete(WNs *ns, const WCHAR *relpath)
{
    WPath path;
    wp_init(&path);
    HRESULT hr = wp_parse(&path, relpath, WBEMPATH_CREATE_ACCEPT_ALL);
    if (SUCCEEDED(hr) && path.class_name && find_native(path.class_name))
        hr = WBEM_E_PROVIDER_NOT_CAPABLE;
    else if (SUCCEEDED(hr))
        hr = wr_delete_instance(ns, relpath);
    wp_free(&path);
    return hr;
}

HRESULT wprov_exec(WNs *ns, const WCHAR *object, const WCHAR *method, WObj *in, WObj **out)
{
    WPath path;
    wp_init(&path);
    HRESULT hr = wp_parse(&path, object, WBEMPATH_CREATE_ACCEPT_ALL);
    if (FAILED(hr) || !path.class_name) {
        wp_free(&path);
        return FAILED(hr) ? hr : WBEM_E_INVALID_OBJECT_PATH;
    }
    WObj *c = wr_find_class(ns, path.class_name);
    if (!c) {
        wp_free(&path);
        return WBEM_E_NOT_FOUND;
    }
    WMeth *m = wo_meth(c, method);
    if (!m) {
        wp_free(&path);
        return WBEM_E_METHOD_NOT_IMPLEMENTED;
    }
    const Native *native = nullptr;
    for (UINT i = 0; i < c->derivation_count + 1 && !native; i++)
        native = find_native(i ? c->derivation[i - 1] : c->name);
    if (native && native->method) {
      WCHAR *key = nullptr;
      if (path.key_count && path.keys[0].value.vt == VT_BSTR) {
        key = wb_wcsdup(path.keys[0].value.bstrVal);
      }
      if (key || path.singleton || !path.key_count) {
        hr = native->method(ns, key, method, in, out);
      }
      else {
        hr = WBEM_E_INVALID_OBJECT_PATH;
      }
      wb_free(key);
    }
    else {
      hr = WBEM_E_METHOD_NOT_IMPLEMENTED;
    }
    wp_free(&path);
    return hr;
}
