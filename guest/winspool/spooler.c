/*
 * print server enumeration, defaults, spool directories and installation entry points. components cannot be
 * installed.
 */
#include "winspool_private.h"

/* ------------------------------------------------------------------ helpers */

PWSTR SpoolToWide(LPCSTR s)
{
    if (!s)
        return nullptr;
    int count = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0);
    PWSTR w = SpoolAlloc((count ? count : 1) * sizeof(WCHAR));
    if (w && count)
        MultiByteToWideChar(CP_ACP, 0, s, -1, w, count);
    return w;
}

BOOL SpoolToAnsi(PCWSTR s, LPSTR buffer, DWORD size)
{
    int count = WideCharToMultiByte(CP_ACP, 0, s, -1, nullptr, 0, nullptr, nullptr);
    if (!buffer || !count || (DWORD)count > size)
        return FALSE;
    WideCharToMultiByte(CP_ACP, 0, s, -1, buffer, count, nullptr, nullptr);
    return TRUE;
}

PCWSTR SpoolNativeEnvironment(void)
{
#ifdef __x86_64__
    return L"Windows x64";
#else
    return L"Windows ARM64";
#endif
}

static const struct {
    PCWSTR environment;
    PCWSTR directory;
} g_environments[] = {
    {L"Windows NT x86", L"W32X86"},
    {L"Windows x64", L"x64"},
    {L"Windows ARM64", L"ARM64"},
    {L"Windows IA64", L"IA64"},
    {L"Windows 4.0", L"WIN40"},
};

PCWSTR SpoolEnvironmentDirectory(LPCWSTR environment)
{
    if (!environment || !*environment)
        environment = SpoolNativeEnvironment();
    for (SIZE_T i = 0; i < ARRAYSIZE(g_environments); i++) {
        if (!_wcsicmp(environment, g_environments[i].environment))
            return g_environments[i].directory;
    }
    return nullptr;
}

/* converts an optional ANSI environment and checks that it names a known one. */
static BOOL SpoolCheckEnvironmentA(LPCSTR environment)
{
    if (!environment || !_stricmp(environment, "all"))
        return TRUE;
    PWSTR wide = SpoolToWide(environment);
    if (!wide)
        return SpoolFail(ERROR_NOT_ENOUGH_MEMORY);
    BOOL known = SpoolEnvironmentDirectory(wide) != nullptr;
    SpoolFree(wide);
    return known ? TRUE : SpoolFail(ERROR_INVALID_ENVIRONMENT);
}

static BOOL SpoolCheckEnvironmentW(LPCWSTR environment)
{
    if (environment && _wcsicmp(environment, L"all") && !SpoolEnvironmentDirectory(environment))
        return SpoolFail(ERROR_INVALID_ENVIRONMENT);
    return TRUE;
}

/* ------------------------------------------------------------------ enumeration */

#include "info.h"

static BOOL SpoolPrinterLevel(DWORD level)
{
    return level <= 2 || level == 4 || level == 5;
}

/* true for the name of the local server, or of its print provider, or none. */
static BOOL SpoolIsLocalProvider(LPCWSTR name)
{
    if (!name || !*name)
        return TRUE;
    if (!_wcsicmp(name, InfoProvider()))
        return TRUE;
    if (name[0] != L'\\' || name[1] != L'\\')
        return FALSE;
    WCHAR computer[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD size = MAX_COMPUTERNAME_LENGTH + 1;
    if (GetComputerNameW(computer, &size) && !_wcsicmp(name + 2, computer))
        return TRUE;
    return !_wcsicmp(name + 2, L"localhost");
}

static BOOL SpoolEnumPrinters(DWORD flags, LPCWSTR name, DWORD level, LPBYTE buffer, DWORD size, LPDWORD needed,
                              LPDWORD returned, BOOL ansi)
{
    if (!needed || !returned)
        return SpoolFail(ERROR_INVALID_PARAMETER);
    if (!SpoolPrinterLevel(level))
        return SpoolFail(ERROR_INVALID_LEVEL);
    if (buffer)
        memset(buffer, 0, size);
    *needed = 0;
    *returned = 0;
    int indexes[16];
    int count = 0;
    BOOL local = SpoolIsLocalProvider(name);
    if (name && *name && !local) {
        /* the name of one printer lists that printer. */
        int one = (flags & PRINTER_ENUM_NAME) ? SpoolFindPrinter(name) : -1;
        if (one < 0)
            return SpoolFail(ERROR_INVALID_NAME);
        indexes[count++] = one;
    } else if (flags & PRINTER_ENUM_NAME) {
        /* without a name the print providers are what is listed, one level up from the printers. */
        if ((!name || !*name) && level == 1 && !(flags & PRINTER_ENUM_LOCAL))
            return InfoEnumContainers(buffer, size, needed, returned, ansi);
        for (int i = 0; i < SpoolPrinterCount() && count < 16; i++)
            indexes[count++] = i;
    } else if (flags & PRINTER_ENUM_LOCAL) {
        for (int i = 0; i < SpoolPrinterCount() && count < 16; i++)
            indexes[count++] = i;
    } else if (flags & PRINTER_ENUM_DEFAULT) {
        int d = SpoolDefaultPrinter();
        if (d >= 0)
            indexes[count++] = d;
    }
    return InfoEnumPrinters(indexes, count, level, buffer, size, needed, returned, ansi);
}

DECLSPEC_EXPORT BOOL WINAPI EnumPrintersW(DWORD flags, LPWSTR name, DWORD level, LPBYTE buffer, DWORD size,
                                                LPDWORD needed, LPDWORD returned)
{
    return SpoolEnumPrinters(flags, name, level, buffer, size, needed, returned, FALSE);
}

DECLSPEC_EXPORT BOOL WINAPI EnumPrintersA(DWORD flags, LPSTR name, DWORD level, LPBYTE buffer, DWORD size,
                                                LPDWORD needed, LPDWORD returned)
{
    PWSTR wide = SpoolToWide(name);
    if (name && !wide)
        return SpoolFail(ERROR_NOT_ENOUGH_MEMORY);
    BOOL ok = SpoolEnumPrinters(flags, wide, level, buffer, size, needed, returned, TRUE);
    DWORD error = GetLastError();
    SpoolFree(wide);
    SetLastError(error);
    return ok;
}

static BOOL SpoolDriverLevel(DWORD level)
{
    return (level >= 1 && level <= 6) || level == 8;
}

/* builds the requested information level; drivers support levels 1 to 3. */
static BOOL SpoolEnumNames(DWORD kind, DWORD level, LPBYTE buffer, DWORD size, LPDWORD needed, LPDWORD returned,
                           BOOL ansi)
{
    if (buffer)
        memset(buffer, 0, size);
    *needed = 0;
    *returned = 0;
    if (kind == INFO_DRIVER && !InfoDriverLevel(level))
        return TRUE;
    return InfoEnumNames(kind, level, buffer, size, needed, returned, ansi);
}

DECLSPEC_EXPORT BOOL WINAPI EnumPrinterDriversW(LPWSTR name, LPWSTR environment, DWORD level, LPBYTE buffer,
                                                      DWORD size, LPDWORD needed, LPDWORD returned)
{
    if (!needed || !returned)
        return SpoolFail(ERROR_INVALID_PARAMETER);
    if (!SpoolDriverLevel(level))
        return SpoolFail(ERROR_INVALID_LEVEL);
    if (!SpoolCheckEnvironmentW(environment))
        return FALSE;
    return SpoolEnumNames(INFO_DRIVER, level, buffer, size, needed, returned, FALSE);
}

DECLSPEC_EXPORT BOOL WINAPI EnumPrinterDriversA(LPSTR name, LPSTR environment, DWORD level, LPBYTE buffer,
                                                      DWORD size, LPDWORD needed, LPDWORD returned)
{
    if (!needed || !returned)
        return SpoolFail(ERROR_INVALID_PARAMETER);
    if (!SpoolDriverLevel(level))
        return SpoolFail(ERROR_INVALID_LEVEL);
    if (!SpoolCheckEnvironmentA(environment))
        return FALSE;
    return SpoolEnumNames(INFO_DRIVER, level, buffer, size, needed, returned, TRUE);
}

DECLSPEC_EXPORT BOOL WINAPI EnumPortsW(LPWSTR name, DWORD level, LPBYTE buffer, DWORD size, LPDWORD needed,
                                             LPDWORD returned)
{
    if (!needed || !returned)
        return SpoolFail(ERROR_INVALID_PARAMETER);
    if (level != 1 && level != 2)
        return SpoolFail(ERROR_INVALID_LEVEL);
    return SpoolEnumNames(INFO_PORT, level, buffer, size, needed, returned, FALSE);
}

DECLSPEC_EXPORT BOOL WINAPI EnumPortsA(LPSTR name, DWORD level, LPBYTE buffer, DWORD size, LPDWORD needed,
                                             LPDWORD returned)
{
    if (!needed || !returned)
        return SpoolFail(ERROR_INVALID_PARAMETER);
    if (level != 1 && level != 2)
        return SpoolFail(ERROR_INVALID_LEVEL);
    return SpoolEnumNames(INFO_PORT, level, buffer, size, needed, returned, TRUE);
}

DECLSPEC_EXPORT BOOL WINAPI EnumMonitorsW(LPWSTR name, DWORD level, LPBYTE buffer, DWORD size, LPDWORD needed,
                                                LPDWORD returned)
{
    if (!needed || !returned)
        return SpoolFail(ERROR_INVALID_PARAMETER);
    if (level != 1 && level != 2)
        return SpoolFail(ERROR_INVALID_LEVEL);
    return SpoolEnumNames(INFO_MONITOR, level, buffer, size, needed, returned, FALSE);
}

DECLSPEC_EXPORT BOOL WINAPI EnumMonitorsA(LPSTR name, DWORD level, LPBYTE buffer, DWORD size, LPDWORD needed,
                                                LPDWORD returned)
{
    if (!needed || !returned)
        return SpoolFail(ERROR_INVALID_PARAMETER);
    if (level != 1 && level != 2)
        return SpoolFail(ERROR_INVALID_LEVEL);
    return SpoolEnumNames(INFO_MONITOR, level, buffer, size, needed, returned, TRUE);
}

DECLSPEC_EXPORT BOOL WINAPI EnumPrintProcessorsW(LPWSTR name, LPWSTR environment, DWORD level, LPBYTE buffer,
                                                       DWORD size, LPDWORD needed, LPDWORD returned)
{
    if (!needed || !returned)
        return SpoolFail(ERROR_INVALID_PARAMETER);
    if (level != 1)
        return SpoolFail(ERROR_INVALID_LEVEL);
    if (!SpoolCheckEnvironmentW(environment))
        return FALSE;
    return SpoolEnumNames(INFO_PROCESSOR, level, buffer, size, needed, returned, FALSE);
}

DECLSPEC_EXPORT BOOL WINAPI EnumPrintProcessorsA(LPSTR name, LPSTR environment, DWORD level, LPBYTE buffer,
                                                       DWORD size, LPDWORD needed, LPDWORD returned)
{
    if (!needed || !returned)
        return SpoolFail(ERROR_INVALID_PARAMETER);
    if (level != 1)
        return SpoolFail(ERROR_INVALID_LEVEL);
    if (!SpoolCheckEnvironmentA(environment))
        return FALSE;
    return SpoolEnumNames(INFO_PROCESSOR, level, buffer, size, needed, returned, TRUE);
}

/* only the winprint processor has data types. */
static BOOL SpoolEnumDatatypes(LPCWSTR processor, DWORD level, LPBYTE buffer, DWORD size, LPDWORD needed,
                               LPDWORD returned, BOOL ansi)
{
    if (!needed || !returned)
        return SpoolFail(ERROR_INVALID_PARAMETER);
    if (level != 1)
        return SpoolFail(ERROR_INVALID_LEVEL);
    if (!processor || _wcsicmp(processor, L"winprint"))
        return SpoolFail(ERROR_UNKNOWN_PRINTPROCESSOR);
    return SpoolEnumNames(INFO_DATATYPE, level, buffer, size, needed, returned, ansi);
}

DECLSPEC_EXPORT BOOL WINAPI EnumPrintProcessorDatatypesW(LPWSTR name, LPWSTR processor, DWORD level,
                                                               LPBYTE buffer, DWORD size, LPDWORD needed,
                                                               LPDWORD returned)
{
    return SpoolEnumDatatypes(processor, level, buffer, size, needed, returned, FALSE);
}

DECLSPEC_EXPORT BOOL WINAPI EnumPrintProcessorDatatypesA(LPSTR name, LPSTR processor, DWORD level,
                                                               LPBYTE buffer, DWORD size, LPDWORD needed,
                                                               LPDWORD returned)
{
    PWSTR wide = SpoolToWide(processor);
    if (processor && !wide)
        return SpoolFail(ERROR_NOT_ENOUGH_MEMORY);
    BOOL ok = SpoolEnumDatatypes(wide, level, buffer, size, needed, returned, TRUE);
    DWORD error = GetLastError();
    SpoolFree(wide);
    SetLastError(error);
    return ok;
}

/* ------------------------------------------------------------------ spool directories */

/* builds %SystemRoot%\system32\spool\<kind>\<environment directory>. */
static BOOL SpoolDirectory(LPCWSTR environment, DWORD level, LPDWORD needed, PCWSTR kind, PWSTR path)
{
    if (!needed)
        return SpoolFail(ERROR_INVALID_PARAMETER);
    if (level != 1)
        return SpoolFail(ERROR_INVALID_LEVEL);
    PCWSTR directory = SpoolEnvironmentDirectory(environment);
    if (!directory)
        return SpoolFail(ERROR_INVALID_ENVIRONMENT);
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (!n || n >= MAX_PATH)
        return SpoolFail(ERROR_INSUFFICIENT_BUFFER);
    _snwprintf(path + n, MAX_PATH, L"\\spool\\%ls\\%ls", kind, directory);
    return TRUE;
}

static BOOL SpoolDirectoryW(LPWSTR environment, DWORD level, LPBYTE buffer, DWORD size, LPDWORD needed,
                            PCWSTR kind)
{
    WCHAR path[2 * MAX_PATH];
    if (!SpoolDirectory(environment, level, needed, kind, path))
        return FALSE;
    DWORD bytes = (DWORD)(wcslen(path) + 1) * sizeof(WCHAR);
    *needed = bytes;
    if (!buffer || size < bytes)
        return SpoolFail(ERROR_INSUFFICIENT_BUFFER);
    memcpy(buffer, path, bytes);
    return TRUE;
}

/* the ANSI forms need room for the Unicode result and report its size, like windows. */
static BOOL SpoolDirectoryA(LPSTR environment, DWORD level, LPBYTE buffer, DWORD size, LPDWORD needed, PCWSTR kind)
{
    PWSTR wide = SpoolToWide(environment);
    if (environment && !wide)
        return SpoolFail(ERROR_NOT_ENOUGH_MEMORY);
    WCHAR path[2 * MAX_PATH];
    BOOL ok = SpoolDirectory(wide, level, needed, kind, path);
    SpoolFree(wide);
    if (!ok)
        return FALSE;
    DWORD bytes = (DWORD)(wcslen(path) + 1) * sizeof(WCHAR);
    *needed = bytes;
    if (!buffer || size < bytes)
        return SpoolFail(ERROR_INSUFFICIENT_BUFFER);
    return SpoolToAnsi(path, (LPSTR)buffer, size) ? TRUE : SpoolFail(ERROR_INSUFFICIENT_BUFFER);
}

DECLSPEC_EXPORT BOOL WINAPI GetPrinterDriverDirectoryW(LPWSTR name, LPWSTR environment, DWORD level,
                                                             LPBYTE buffer, DWORD size, LPDWORD needed)
{
    return SpoolDirectoryW(environment, level, buffer, size, needed, L"DRIVERS");
}

DECLSPEC_EXPORT BOOL WINAPI GetPrinterDriverDirectoryA(LPSTR name, LPSTR environment, DWORD level,
                                                             LPBYTE buffer, DWORD size, LPDWORD needed)
{
    return SpoolDirectoryA(environment, level, buffer, size, needed, L"DRIVERS");
}

DECLSPEC_EXPORT BOOL WINAPI GetPrintProcessorDirectoryW(LPWSTR name, LPWSTR environment, DWORD level,
                                                              LPBYTE buffer, DWORD size, LPDWORD needed)
{
    return SpoolDirectoryW(environment, level, buffer, size, needed, L"PRTPROCS");
}

DECLSPEC_EXPORT BOOL WINAPI GetPrintProcessorDirectoryA(LPSTR name, LPSTR environment, DWORD level,
                                                              LPBYTE buffer, DWORD size, LPDWORD needed)
{
    return SpoolDirectoryA(environment, level, buffer, size, needed, L"PRTPROCS");
}

/* ------------------------------------------------------------------ default printer */

/* uses the selected default printer, falling back to the first printer. */
DECLSPEC_EXPORT BOOL WINAPI GetDefaultPrinterW(LPWSTR buffer, LPDWORD size)
{
    if (!size)
        return SpoolFail(ERROR_INVALID_PARAMETER);
    int index = SpoolDefaultPrinter();
    if (index < 0)
        return SpoolFail(ERROR_FILE_NOT_FOUND);
    LPCWSTR name = SpoolPrinterAt(index)->Name;
    DWORD chars = (DWORD)wcslen(name) + 1;
    if (!buffer || *size < chars) {
        *size = chars;
        return SpoolFail(ERROR_INSUFFICIENT_BUFFER);
    }
    memcpy(buffer, name, chars * sizeof(WCHAR));
    *size = chars;
    return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI GetDefaultPrinterA(LPSTR buffer, LPDWORD size)
{
    if (!size)
        return SpoolFail(ERROR_INVALID_PARAMETER);
    int index = SpoolDefaultPrinter();
    if (index < 0)
        return SpoolFail(ERROR_FILE_NOT_FOUND);
    LPCWSTR name = SpoolPrinterAt(index)->Name;
    int chars = WideCharToMultiByte(CP_ACP, 0, name, -1, nullptr, 0, nullptr, nullptr);
    if (!buffer || *size < (DWORD)chars) {
        *size = (DWORD)chars;
        return SpoolFail(ERROR_INSUFFICIENT_BUFFER);
    }
    WideCharToMultiByte(CP_ACP, 0, name, -1, buffer, chars, nullptr, nullptr);
    *size = (DWORD)chars;
    return TRUE;
}

/* a null or empty name selects the first printer as default. */
DECLSPEC_EXPORT BOOL WINAPI SetDefaultPrinterW(LPCWSTR printer)
{
    int index = printer && *printer ? SpoolFindPrinter(printer) : (SpoolPrinterCount() ? 0 : -1);
    if (index < 0)
        return SpoolFail(ERROR_INVALID_PRINTER_NAME);
    return SpoolSetDefaultPrinter(index) ? TRUE : SpoolFail(ERROR_ACCESS_DENIED);
}

DECLSPEC_EXPORT BOOL WINAPI SetDefaultPrinterA(LPCSTR printer)
{
    PWSTR wide = SpoolToWide(printer);
    if (printer && !wide)
        return SpoolFail(ERROR_NOT_ENOUGH_MEMORY);
    BOOL ok = SetDefaultPrinterW(wide);
    DWORD error = GetLastError();
    SpoolFree(wide);
    SetLastError(error);
    return ok;
}

/* ------------------------------------------------------------------ printers and connections */

static HANDLE SpoolAddPrinter(DWORD level, LPBYTE printer)
{
    if (level != 2)
        SetLastError(ERROR_INVALID_LEVEL);
    else if (!printer)
        SetLastError(ERROR_INVALID_PARAMETER);
    else
        SetLastError(ERROR_UNKNOWN_PRINTER_DRIVER);
    return nullptr;
}

DECLSPEC_EXPORT HANDLE WINAPI AddPrinterW(LPWSTR name, DWORD level, LPBYTE printer)
{
    return SpoolAddPrinter(level, printer);
}

DECLSPEC_EXPORT HANDLE WINAPI AddPrinterA(LPSTR name, DWORD level, LPBYTE printer)
{
    return SpoolAddPrinter(level, printer);
}

typedef struct SPOOL_CONN {
  struct SPOOL_CONN *Next;
  WCHAR Name[256];
} SPOOL_CONN;

typedef struct SPOOL_DYN_PORT {
  struct SPOOL_DYN_PORT *Next;
  WCHAR Name[128];
  WCHAR Monitor[128];
  DWORD Status;
  DWORD Severity;
  WCHAR StatusText[128];
} SPOOL_DYN_PORT;

typedef struct SPOOL_DYN_MONITOR {
  struct SPOOL_DYN_MONITOR *Next;
  WCHAR Name[128];
  WCHAR Environment[64];
  WCHAR DllName[260];
} SPOOL_DYN_MONITOR;

typedef struct SPOOL_DYN_PROVIDER {
  struct SPOOL_DYN_PROVIDER *Next;
  WCHAR Name[128];
  WCHAR Environment[64];
  WCHAR DllName[260];
} SPOOL_DYN_PROVIDER;

typedef struct SPOOL_PORT_INFO_1A {
  LPSTR pName;
} SPOOL_PORT_INFO_1A;

typedef struct SPOOL_PORT_INFO_3W {
  DWORD dwStatus;
  LPWSTR pszStatus;
  DWORD dwSeverity;
} SPOOL_PORT_INFO_3W;

typedef struct SPOOL_PORT_INFO_3A {
  DWORD dwStatus;
  LPSTR pszStatus;
  DWORD dwSeverity;
} SPOOL_PORT_INFO_3A;

typedef struct SPOOL_MONITOR_INFO_2W {
  LPWSTR pName;
  LPWSTR pEnvironment;
  LPWSTR pDLLName;
} SPOOL_MONITOR_INFO_2W;

typedef struct SPOOL_MONITOR_INFO_2A {
  LPSTR pName;
  LPSTR pEnvironment;
  LPSTR pDLLName;
} SPOOL_MONITOR_INFO_2A;

typedef struct SPOOL_PROVIDOR_INFO_1W {
  LPWSTR pName;
  LPWSTR pEnvironment;
  LPWSTR pDLLName;
} SPOOL_PROVIDOR_INFO_1W;

typedef struct SPOOL_PROVIDOR_INFO_1A {
  LPSTR pName;
  LPSTR pEnvironment;
  LPSTR pDLLName;
} SPOOL_PROVIDOR_INFO_1A;

static RTL_CRITICAL_SECTION g_spool_dyn_lock = RTL_CRITICAL_SECTION_INIT;
static SPOOL_CONN *g_spool_conns;
static SPOOL_DYN_PORT *g_spool_ports;
static SPOOL_DYN_MONITOR *g_spool_monitors;
static SPOOL_DYN_PROVIDER *g_spool_providers;

static BOOL spool_is_builtin_port(LPCWSTR port)
{
  return !_wcsicmp(port, L"PORTPROMPT:") ||
         !_wcsicmp(port, L"nul:") ||
         !_wcsicmp(port, L"FILE:") ||
         !_wcsicmp(port, L"LPT1:") ||
         !_wcsicmp(port, L"COM1:");
}

static BOOL spool_is_known_monitor(LPCWSTR monitor)
{
  if (!monitor || !*monitor) {
    return FALSE;
  }

  if (!_wcsicmp(monitor, L"Local Port") ||
      !_wcsicmp(monitor, L"Standard TCP/IP Port")) {
    return TRUE;
  }

  BOOL found = FALSE;
  RtlEnterCriticalSection(&g_spool_dyn_lock);
  for (SPOOL_DYN_MONITOR *m = g_spool_monitors; m; m = m->Next) {
    if (!_wcsicmp(m->Name, monitor)) {
      found = TRUE;
      break;
    }
  }
  RtlLeaveCriticalSection(&g_spool_dyn_lock);
  return found;
}

static BOOL spool_add_connection(LPCWSTR name)
{
  if (!name || !*name) {
    return SpoolFail(ERROR_INVALID_PRINTER_NAME);
  }

  if (SpoolFindPrinter(name) < 0 && !(name[0] == L'\\' && name[1] == L'\\')) {
    return SpoolFail(ERROR_INVALID_PRINTER_NAME);
  }

  RtlEnterCriticalSection(&g_spool_dyn_lock);
  for (SPOOL_CONN *c = g_spool_conns; c; c = c->Next) {
    if (!_wcsicmp(c->Name, name)) {
      RtlLeaveCriticalSection(&g_spool_dyn_lock);
      return TRUE;
    }
  }

  SPOOL_CONN *node = SpoolAlloc(sizeof(*node));
  if (!node) {
    RtlLeaveCriticalSection(&g_spool_dyn_lock);
    return SpoolFail(ERROR_NOT_ENOUGH_MEMORY);
  }

  lstrcpynW(node->Name, name, RTL_NUMBER_OF(node->Name));
  node->Next = g_spool_conns;
  g_spool_conns = node;
  RtlLeaveCriticalSection(&g_spool_dyn_lock);
  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI AddPrinterConnectionW(LPWSTR name)
{
  return spool_add_connection(name);
}

DECLSPEC_EXPORT BOOL WINAPI AddPrinterConnectionA(LPSTR name)
{
  if (!name || !*name) {
    return SpoolFail(ERROR_INVALID_PRINTER_NAME);
  }

  PWSTR wide = SpoolToWide(name);
  if (!wide) {
    return SpoolFail(ERROR_NOT_ENOUGH_MEMORY);
  }

  BOOL ok = AddPrinterConnectionW(wide);
  DWORD err = GetLastError();
  SpoolFree(wide);
  SetLastError(err);
  return ok;
}

DWORD SpoolDynamicAddPort(PCWSTR port, PCWSTR monitor)
{
  if (!port || !*port) {
    return ERROR_INVALID_NAME;
  }

  if (spool_is_builtin_port(port)) {
    return ERROR_ALREADY_EXISTS;
  }

  RtlEnterCriticalSection(&g_spool_dyn_lock);
  for (SPOOL_DYN_PORT *p = g_spool_ports; p; p = p->Next) {
    if (!_wcsicmp(p->Name, port)) {
      RtlLeaveCriticalSection(&g_spool_dyn_lock);
      return ERROR_ALREADY_EXISTS;
    }
  }

  SPOOL_DYN_PORT *node = SpoolAlloc(sizeof(*node));
  if (!node) {
    RtlLeaveCriticalSection(&g_spool_dyn_lock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  lstrcpynW(node->Name, port, RTL_NUMBER_OF(node->Name));
  lstrcpynW(
    node->Monitor,
    monitor && *monitor ? monitor : L"Local Port",
    RTL_NUMBER_OF(node->Monitor)
  );
  node->Next = g_spool_ports;
  g_spool_ports = node;
  RtlLeaveCriticalSection(&g_spool_dyn_lock);
  return ERROR_SUCCESS;
}

DWORD SpoolDynamicDeletePort(PCWSTR port)
{
  if (!port || !*port) {
    return ERROR_UNKNOWN_PORT;
  }

  if (spool_is_builtin_port(port)) {
    return ERROR_BUSY;
  }

  BOOL removed = FALSE;
  RtlEnterCriticalSection(&g_spool_dyn_lock);
  for (SPOOL_DYN_PORT **pp = &g_spool_ports; *pp; pp = &(*pp)->Next) {
    if (!_wcsicmp((*pp)->Name, port)) {
      SPOOL_DYN_PORT *victim = *pp;
      *pp = victim->Next;
      SpoolFree(victim);
      removed = TRUE;
      break;
    }
  }
  RtlLeaveCriticalSection(&g_spool_dyn_lock);

  return removed ? ERROR_SUCCESS : ERROR_UNKNOWN_PORT;
}

DECLSPEC_EXPORT BOOL WINAPI AddPrinterConnection2W(
  HWND window,
  LPCWSTR name,
  DWORD level,
  PVOID info
) {
  (void)window;
  if (!name || !*name) {
    return SpoolFail(ERROR_INVALID_PRINTER_NAME);
  }

  if (level != 1) {
    return SpoolFail(ERROR_INVALID_LEVEL);
  }

  if (!info) {
    return SpoolFail(ERROR_INVALID_PARAMETER);
  }

  return spool_add_connection(name);
}

/* the ANSI form is not implemented by windows either. */
DECLSPEC_EXPORT BOOL WINAPI AddPrinterConnection2A(HWND window, LPCSTR name, DWORD level, PVOID info)
{
    return SpoolFail(ERROR_NOT_SUPPORTED);
}

DECLSPEC_EXPORT BOOL WINAPI DeletePrinterConnectionW(LPWSTR name)
{
  if (!name || !*name) {
    return SpoolFail(ERROR_INVALID_PRINTER_NAME);
  }

  BOOL removed = FALSE;
  RtlEnterCriticalSection(&g_spool_dyn_lock);
  for (SPOOL_CONN **pp = &g_spool_conns; *pp; pp = &(*pp)->Next) {
    if (!_wcsicmp((*pp)->Name, name)) {
      SPOOL_CONN *victim = *pp;
      *pp = victim->Next;
      SpoolFree(victim);
      removed = TRUE;
      break;
    }
  }
  RtlLeaveCriticalSection(&g_spool_dyn_lock);

  if (!removed) {
    return SpoolFail(ERROR_INVALID_PRINTER_NAME);
  }

  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI DeletePrinterConnectionA(LPSTR name)
{
  if (!name || !*name) {
    return SpoolFail(ERROR_INVALID_PRINTER_NAME);
  }

  PWSTR wide = SpoolToWide(name);
  if (!wide) {
    return SpoolFail(ERROR_NOT_ENOUGH_MEMORY);
  }

  BOOL ok = DeletePrinterConnectionW(wide);
  DWORD err = GetLastError();
  SpoolFree(wide);
  SetLastError(err);
  return ok;
}

DECLSPEC_EXPORT HANDLE WINAPI ConnectToPrinterDlg(HWND window, DWORD flags)
{
  (void)window;
  if (flags != 0) {
    SetLastError(ERROR_INVALID_FLAGS);
    return nullptr;
  }

  int def = SpoolDefaultPrinter();
  if (def < 0) {
    SetLastError(ERROR_CANCELLED);
    return nullptr;
  }

  const SpoolPrinter *pr = SpoolPrinterAt(def);
  HANDLE printer = nullptr;
  if (!pr || !OpenPrinterW((LPWSTR)pr->Name, &printer, nullptr)) {
    SetLastError(ERROR_CANCELLED);
    return nullptr;
  }

  return printer;
}

/* ------------------------------------------------------------------ drivers */

/* the files a driver names are looked up in the empty driver directory. */
static BOOL SpoolAddDriver(DWORD level, LPBYTE info)
{
    if (level < 2 || level > 8 || level == 5 || level == 7)
        return SpoolFail(ERROR_INVALID_LEVEL);
    if (!info)
        return SpoolFail(ERROR_INVALID_PARAMETER);
    return SpoolFail(ERROR_FILE_NOT_FOUND);
}

DECLSPEC_EXPORT BOOL WINAPI AddPrinterDriverW(LPWSTR name, DWORD level, LPBYTE info)
{
    return SpoolAddDriver(level, info);
}

DECLSPEC_EXPORT BOOL WINAPI AddPrinterDriverA(LPSTR name, DWORD level, LPBYTE info)
{
    return SpoolAddDriver(level, info);
}

DECLSPEC_EXPORT BOOL WINAPI AddPrinterDriverExW(LPWSTR name, DWORD level, LPBYTE info, DWORD flags)
{
    return SpoolAddDriver(level, info);
}

DECLSPEC_EXPORT BOOL WINAPI AddPrinterDriverExA(LPSTR name, DWORD level, LPBYTE info, DWORD flags)
{
    return SpoolAddDriver(level, info);
}

DECLSPEC_EXPORT BOOL WINAPI DeletePrinterDriverW(LPWSTR name, LPWSTR environment, LPWSTR driver)
{
    return SpoolCheckEnvironmentW(environment) && SpoolFail(ERROR_UNKNOWN_PRINTER_DRIVER);
}

DECLSPEC_EXPORT BOOL WINAPI DeletePrinterDriverA(LPSTR name, LPSTR environment, LPSTR driver)
{
    return SpoolCheckEnvironmentA(environment) && SpoolFail(ERROR_UNKNOWN_PRINTER_DRIVER);
}

DECLSPEC_EXPORT BOOL WINAPI DeletePrinterDriverExW(LPWSTR name, LPWSTR environment, LPWSTR driver,
                                                         DWORD flags, DWORD version)
{
    return SpoolCheckEnvironmentW(environment) && SpoolFail(ERROR_UNKNOWN_PRINTER_DRIVER);
}

DECLSPEC_EXPORT BOOL WINAPI DeletePrinterDriverExA(LPSTR name, LPSTR environment, LPSTR driver, DWORD flags,
                                                         DWORD version)
{
    return SpoolCheckEnvironmentA(environment) && SpoolFail(ERROR_UNKNOWN_PRINTER_DRIVER);
}

/* ------------------------------------------------------------------ ports, monitors, processors, providers */

DECLSPEC_EXPORT BOOL WINAPI AddPortW(
  LPWSTR name,
  HWND window,
  LPWSTR monitor
) {
  (void)name;
  (void)window;
  if (!spool_is_known_monitor(monitor)) {
    return SpoolFail(ERROR_UNKNOWN_PRINT_MONITOR);
  }

  return SpoolFail(ERROR_CANCELLED);
}

DECLSPEC_EXPORT BOOL WINAPI AddPortA(
  LPSTR name,
  HWND window,
  LPSTR monitor
) {
  PWSTR wname = name ? SpoolToWide(name) : nullptr;
  PWSTR wmon = monitor ? SpoolToWide(monitor) : nullptr;
  BOOL ok = AddPortW(wname, window, wmon);
  DWORD err = GetLastError();
  SpoolFree(wname);
  SpoolFree(wmon);
  SetLastError(err);
  return ok;
}

DECLSPEC_EXPORT BOOL WINAPI AddPortExW(
  LPWSTR name,
  DWORD level,
  LPBYTE buffer,
  LPWSTR monitor
) {
  (void)name;
  if (level != 1) {
    return SpoolFail(ERROR_INVALID_LEVEL);
  }

  if (!buffer) {
    return SpoolFail(ERROR_INVALID_PARAMETER);
  }

  if (!spool_is_known_monitor(monitor)) {
    return SpoolFail(ERROR_UNKNOWN_PRINT_MONITOR);
  }

  const PORT_INFO_1W *pi = (const PORT_INFO_1W *)buffer;
  DWORD err = SpoolDynamicAddPort(pi->pName, monitor);
  if (err != ERROR_SUCCESS) {
    return SpoolFail(err);
  }

  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI AddPortExA(
  LPSTR name,
  DWORD level,
  LPBYTE buffer,
  LPSTR monitor
) {
  if (level != 1) {
    return SpoolFail(ERROR_INVALID_LEVEL);
  }

  if (!buffer) {
    return SpoolFail(ERROR_INVALID_PARAMETER);
  }

  const SPOOL_PORT_INFO_1A *pia = (const SPOOL_PORT_INFO_1A *)buffer;
  PWSTR wname = name ? SpoolToWide(name) : nullptr;
  PWSTR wport = pia->pName ? SpoolToWide(pia->pName) : nullptr;
  PWSTR wmon = monitor ? SpoolToWide(monitor) : nullptr;
  PORT_INFO_1W piw = {wport};
  BOOL ok = AddPortExW(wname, level, (LPBYTE)&piw, wmon);
  DWORD err = GetLastError();
  SpoolFree(wname);
  SpoolFree(wport);
  SpoolFree(wmon);
  SetLastError(err);
  return ok;
}

DECLSPEC_EXPORT BOOL WINAPI ConfigurePortW(
  LPWSTR name,
  HWND window,
  LPWSTR port
) {
  (void)name;
  (void)window;
  if (!port || !*port) {
    return SpoolFail(ERROR_UNKNOWN_PORT);
  }

  if (spool_is_builtin_port(port)) {
    return TRUE;
  }

  BOOL found = FALSE;
  RtlEnterCriticalSection(&g_spool_dyn_lock);
  for (SPOOL_DYN_PORT *p = g_spool_ports; p; p = p->Next) {
    if (!_wcsicmp(p->Name, port)) {
      found = TRUE;
      break;
    }
  }
  RtlLeaveCriticalSection(&g_spool_dyn_lock);

  if (!found) {
    return SpoolFail(ERROR_UNKNOWN_PORT);
  }

  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI ConfigurePortA(
  LPSTR name,
  HWND window,
  LPSTR port
) {
  PWSTR wname = name ? SpoolToWide(name) : nullptr;
  PWSTR wport = port ? SpoolToWide(port) : nullptr;
  BOOL ok = ConfigurePortW(wname, window, wport);
  DWORD err = GetLastError();
  SpoolFree(wname);
  SpoolFree(wport);
  SetLastError(err);
  return ok;
}

DECLSPEC_EXPORT BOOL WINAPI DeletePortW(
  LPWSTR name,
  HWND window,
  LPWSTR port
) {
  (void)name;
  (void)window;
  DWORD err = SpoolDynamicDeletePort(port);
  if (err != ERROR_SUCCESS) {
    return SpoolFail(err);
  }

  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI DeletePortA(
  LPSTR name,
  HWND window,
  LPSTR port
) {
  PWSTR wname = name ? SpoolToWide(name) : nullptr;
  PWSTR wport = port ? SpoolToWide(port) : nullptr;
  BOOL ok = DeletePortW(wname, window, wport);
  DWORD err = GetLastError();
  SpoolFree(wname);
  SpoolFree(wport);
  SetLastError(err);
  return ok;
}

DECLSPEC_EXPORT BOOL WINAPI SetPortW(
  LPWSTR name,
  LPWSTR port,
  DWORD level,
  LPBYTE info
) {
  (void)name;
  if (level != 3) {
    return SpoolFail(ERROR_INVALID_LEVEL);
  }

  if (!info || !port || !*port) {
    return SpoolFail(ERROR_INVALID_PARAMETER);
  }

  const SPOOL_PORT_INFO_3W *pi = (const SPOOL_PORT_INFO_3W *)info;
  if (spool_is_builtin_port(port)) {
    return TRUE;
  }

  BOOL found = FALSE;
  RtlEnterCriticalSection(&g_spool_dyn_lock);
  for (SPOOL_DYN_PORT *p = g_spool_ports; p; p = p->Next) {
    if (!_wcsicmp(p->Name, port)) {
      p->Status = pi->dwStatus;
      p->Severity = pi->dwSeverity;
      if (pi->pszStatus) {
        lstrcpynW(p->StatusText, pi->pszStatus, RTL_NUMBER_OF(p->StatusText));
      }
      else {
        p->StatusText[0] = 0;
      }

      found = TRUE;
      break;
    }
  }
  RtlLeaveCriticalSection(&g_spool_dyn_lock);

  if (!found) {
    return SpoolFail(ERROR_UNKNOWN_PORT);
  }

  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI SetPortA(
  LPSTR name,
  LPSTR port,
  DWORD level,
  LPBYTE info
) {
  if (level != 3) {
    return SpoolFail(ERROR_INVALID_LEVEL);
  }

  if (!info || !port || !*port) {
    return SpoolFail(ERROR_INVALID_PARAMETER);
  }

  const SPOOL_PORT_INFO_3A *pia = (const SPOOL_PORT_INFO_3A *)info;
  PWSTR wname = name ? SpoolToWide(name) : nullptr;
  PWSTR wport = SpoolToWide(port);
  PWSTR wstatus = pia->pszStatus ? SpoolToWide(pia->pszStatus) : nullptr;
  SPOOL_PORT_INFO_3W piw = {pia->dwStatus, wstatus, pia->dwSeverity};
  BOOL ok = SetPortW(wname, wport, level, (LPBYTE)&piw);
  DWORD err = GetLastError();
  SpoolFree(wname);
  SpoolFree(wport);
  SpoolFree(wstatus);
  SetLastError(err);
  return ok;
}

DECLSPEC_EXPORT BOOL WINAPI AddMonitorW(
  LPWSTR name,
  DWORD level,
  LPBYTE info
) {
  (void)name;
  if (level != 2) {
    return SpoolFail(ERROR_INVALID_LEVEL);
  }

  if (!info) {
    return SpoolFail(ERROR_INVALID_PARAMETER);
  }

  const SPOOL_MONITOR_INFO_2W *mi = (const SPOOL_MONITOR_INFO_2W *)info;
  if (!mi->pName || !*mi->pName || !mi->pDLLName || !*mi->pDLLName) {
    return SpoolFail(ERROR_INVALID_PARAMETER);
  }

  if (!SpoolCheckEnvironmentW(mi->pEnvironment)) {
    return FALSE;
  }

  if (spool_is_known_monitor(mi->pName)) {
    return SpoolFail(3006u);
  }

  SPOOL_DYN_MONITOR *node = SpoolAlloc(sizeof(*node));
  if (!node) {
    return SpoolFail(ERROR_NOT_ENOUGH_MEMORY);
  }

  lstrcpynW(node->Name, mi->pName, RTL_NUMBER_OF(node->Name));
  lstrcpynW(
    node->Environment,
    mi->pEnvironment ? mi->pEnvironment : SpoolNativeEnvironment(),
    RTL_NUMBER_OF(node->Environment)
  );
  lstrcpynW(node->DllName, mi->pDLLName, RTL_NUMBER_OF(node->DllName));
  RtlEnterCriticalSection(&g_spool_dyn_lock);
  node->Next = g_spool_monitors;
  g_spool_monitors = node;
  RtlLeaveCriticalSection(&g_spool_dyn_lock);
  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI AddMonitorA(
  LPSTR name,
  DWORD level,
  LPBYTE info
) {
  if (level != 2) {
    return SpoolFail(ERROR_INVALID_LEVEL);
  }

  if (!info) {
    return SpoolFail(ERROR_INVALID_PARAMETER);
  }

  const SPOOL_MONITOR_INFO_2A *mia = (const SPOOL_MONITOR_INFO_2A *)info;
  PWSTR wname = name ? SpoolToWide(name) : nullptr;
  PWSTR wmon = mia->pName ? SpoolToWide(mia->pName) : nullptr;
  PWSTR wenv = mia->pEnvironment ? SpoolToWide(mia->pEnvironment) : nullptr;
  PWSTR wdll = mia->pDLLName ? SpoolToWide(mia->pDLLName) : nullptr;
  SPOOL_MONITOR_INFO_2W miw = {wmon, wenv, wdll};
  BOOL ok = AddMonitorW(wname, level, (LPBYTE)&miw);
  DWORD err = GetLastError();
  SpoolFree(wname);
  SpoolFree(wmon);
  SpoolFree(wenv);
  SpoolFree(wdll);
  SetLastError(err);
  return ok;
}

DECLSPEC_EXPORT BOOL WINAPI DeleteMonitorW(
  LPWSTR name,
  LPWSTR environment,
  LPWSTR monitor
) {
  (void)name;
  if (!SpoolCheckEnvironmentW(environment)) {
    return FALSE;
  }

  if (!monitor || !*monitor) {
    return SpoolFail(ERROR_UNKNOWN_PRINT_MONITOR);
  }

  if (!_wcsicmp(monitor, L"Local Port") ||
      !_wcsicmp(monitor, L"Standard TCP/IP Port")) {
    return SpoolFail(ERROR_BUSY);
  }

  BOOL removed = FALSE;
  RtlEnterCriticalSection(&g_spool_dyn_lock);
  for (SPOOL_DYN_MONITOR **pp = &g_spool_monitors; *pp; pp = &(*pp)->Next) {
    if (!_wcsicmp((*pp)->Name, monitor)) {
      SPOOL_DYN_MONITOR *victim = *pp;
      *pp = victim->Next;
      SpoolFree(victim);
      removed = TRUE;
      break;
    }
  }
  RtlLeaveCriticalSection(&g_spool_dyn_lock);

  if (!removed) {
    return SpoolFail(ERROR_UNKNOWN_PRINT_MONITOR);
  }

  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI DeleteMonitorA(
  LPSTR name,
  LPSTR environment,
  LPSTR monitor
) {
  PWSTR wname = name ? SpoolToWide(name) : nullptr;
  PWSTR wenv = environment ? SpoolToWide(environment) : nullptr;
  PWSTR wmon = monitor ? SpoolToWide(monitor) : nullptr;
  BOOL ok = DeleteMonitorW(wname, wenv, wmon);
  DWORD err = GetLastError();
  SpoolFree(wname);
  SpoolFree(wenv);
  SpoolFree(wmon);
  SetLastError(err);
  return ok;
}

DECLSPEC_EXPORT BOOL WINAPI AddPrintProcessorW(LPWSTR name, LPWSTR environment, LPWSTR path,
                                                     LPWSTR processor)
{
    return SpoolCheckEnvironmentW(environment) && SpoolFail(ERROR_FILE_NOT_FOUND);
}

DECLSPEC_EXPORT BOOL WINAPI AddPrintProcessorA(LPSTR name, LPSTR environment, LPSTR path, LPSTR processor)
{
    return SpoolCheckEnvironmentA(environment) && SpoolFail(ERROR_FILE_NOT_FOUND);
}

DECLSPEC_EXPORT BOOL WINAPI DeletePrintProcessorW(LPWSTR name, LPWSTR environment, LPWSTR processor)
{
    return SpoolCheckEnvironmentW(environment) && SpoolFail(ERROR_UNKNOWN_PRINTPROCESSOR);
}

DECLSPEC_EXPORT BOOL WINAPI DeletePrintProcessorA(LPSTR name, LPSTR environment, LPSTR processor)
{
    return SpoolCheckEnvironmentA(environment) && SpoolFail(ERROR_UNKNOWN_PRINTPROCESSOR);
}

DECLSPEC_EXPORT BOOL WINAPI AddPrintProvidorW(
  LPWSTR name,
  DWORD level,
  LPBYTE info
) {
  (void)name;
  if (level != 1 && level != 2) {
    return SpoolFail(ERROR_INVALID_LEVEL);
  }

  if (!info) {
    return SpoolFail(ERROR_INVALID_PARAMETER);
  }

  const SPOOL_PROVIDOR_INFO_1W *pi = (const SPOOL_PROVIDOR_INFO_1W *)info;
  if (!pi->pName || !*pi->pName || !pi->pDLLName || !*pi->pDLLName) {
    return SpoolFail(ERROR_INVALID_PARAMETER);
  }

  if (!SpoolCheckEnvironmentW(pi->pEnvironment)) {
    return FALSE;
  }

  RtlEnterCriticalSection(&g_spool_dyn_lock);
  for (SPOOL_DYN_PROVIDER *p = g_spool_providers; p; p = p->Next) {
    if (!_wcsicmp(p->Name, pi->pName)) {
      RtlLeaveCriticalSection(&g_spool_dyn_lock);
      return SpoolFail(ERROR_ALREADY_EXISTS);
    }
  }

  SPOOL_DYN_PROVIDER *node = SpoolAlloc(sizeof(*node));
  if (!node) {
    RtlLeaveCriticalSection(&g_spool_dyn_lock);
    return SpoolFail(ERROR_NOT_ENOUGH_MEMORY);
  }

  lstrcpynW(node->Name, pi->pName, RTL_NUMBER_OF(node->Name));
  lstrcpynW(
    node->Environment,
    pi->pEnvironment ? pi->pEnvironment : SpoolNativeEnvironment(),
    RTL_NUMBER_OF(node->Environment)
  );
  lstrcpynW(node->DllName, pi->pDLLName, RTL_NUMBER_OF(node->DllName));
  node->Next = g_spool_providers;
  g_spool_providers = node;
  RtlLeaveCriticalSection(&g_spool_dyn_lock);
  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI AddPrintProvidorA(
  LPSTR name,
  DWORD level,
  LPBYTE info
) {
  if (level != 1 && level != 2) {
    return SpoolFail(ERROR_INVALID_LEVEL);
  }

  if (!info) {
    return SpoolFail(ERROR_INVALID_PARAMETER);
  }

  const SPOOL_PROVIDOR_INFO_1A *pia = (const SPOOL_PROVIDOR_INFO_1A *)info;
  PWSTR wname = name ? SpoolToWide(name) : nullptr;
  PWSTR wprov = pia->pName ? SpoolToWide(pia->pName) : nullptr;
  PWSTR wenv = pia->pEnvironment ? SpoolToWide(pia->pEnvironment) : nullptr;
  PWSTR wdll = pia->pDLLName ? SpoolToWide(pia->pDLLName) : nullptr;
  SPOOL_PROVIDOR_INFO_1W piw = {wprov, wenv, wdll};
  BOOL ok = AddPrintProvidorW(wname, level, (LPBYTE)&piw);
  DWORD err = GetLastError();
  SpoolFree(wname);
  SpoolFree(wprov);
  SpoolFree(wenv);
  SpoolFree(wdll);
  SetLastError(err);
  return ok;
}

DECLSPEC_EXPORT BOOL WINAPI DeletePrintProvidorW(
  LPWSTR name,
  LPWSTR environment,
  LPWSTR provider
) {
  (void)name;
  if (!SpoolCheckEnvironmentW(environment)) {
    return FALSE;
  }

  if (!provider || !*provider) {
    return SpoolFail(ERROR_INVALID_NAME);
  }

  BOOL removed = FALSE;
  RtlEnterCriticalSection(&g_spool_dyn_lock);
  for (SPOOL_DYN_PROVIDER **pp = &g_spool_providers; *pp; pp = &(*pp)->Next) {
    if (!_wcsicmp((*pp)->Name, provider)) {
      SPOOL_DYN_PROVIDER *victim = *pp;
      *pp = victim->Next;
      SpoolFree(victim);
      removed = TRUE;
      break;
    }
  }
  RtlLeaveCriticalSection(&g_spool_dyn_lock);

  if (!removed) {
    return SpoolFail(ERROR_FILE_NOT_FOUND);
  }

  return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI DeletePrintProvidorA(
  LPSTR name,
  LPSTR environment,
  LPSTR provider
) {
  PWSTR wname = name ? SpoolToWide(name) : nullptr;
  PWSTR wenv = environment ? SpoolToWide(environment) : nullptr;
  PWSTR wprov = provider ? SpoolToWide(provider) : nullptr;
  BOOL ok = DeletePrintProvidorW(wname, wenv, wprov);
  DWORD err = GetLastError();
  SpoolFree(wname);
  SpoolFree(wenv);
  SpoolFree(wprov);
  SetLastError(err);
  return ok;
}

/* ------------------------------------------------------------------ execution context */

DECLSPEC_EXPORT BOOL WINAPI GetPrintExecutionData(PRINT_EXECUTION_DATA *data)
{
    if (!data)
        return SpoolFail(ERROR_INVALID_PARAMETER);
    data->context = PRINT_EXECUTION_CONTEXT_APPLICATION;
    data->clientAppPID = GetCurrentProcessId();
    return TRUE;
}
