/*
 * spooler functions added since Windows Vista: driver packages, core drivers, named job properties and print
 * workflows.
 */
#include "winspool_private.h"

/* package functions report environment errors as HRESULTs. */
static HRESULT SpoolEnvironmentResultW(LPCWSTR environment)
{
    return SpoolEnvironmentDirectory(environment) ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_ENVIRONMENT);
}

static HRESULT SpoolEnvironmentResultA(LPCSTR environment)
{
    if (!environment)
        return S_OK;
    PWSTR wide = SpoolToWide(environment);
    if (!wide)
        return HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_MEMORY);
    HRESULT hr = SpoolEnvironmentResultW(wide);
    SpoolFree(wide);
    return hr;
}


DECLSPEC_EXPORT HRESULT WINAPI CorePrinterDriverInstalledW(LPCWSTR server, LPCWSTR environment, GUID driver,
                                                                 FILETIME date, DWORDLONG version, BOOL *installed)
{
    if (!installed)
        return E_INVALIDARG;
    HRESULT hr = SpoolEnvironmentResultW(environment);
    if (SUCCEEDED(hr))
        *installed = FALSE;
    return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI CorePrinterDriverInstalledA(LPCSTR server, LPCSTR environment, GUID driver,
                                                                 FILETIME date, DWORDLONG version, BOOL *installed)
{
    if (!installed)
        return E_INVALIDARG;
    HRESULT hr = SpoolEnvironmentResultA(environment);
    if (SUCCEEDED(hr))
        *installed = FALSE;
    return hr;
}

static HRESULT SpoolGetCoreDrivers(const void *keys, DWORD count, PVOID drivers)
{
    if (!count)
        return S_OK;
    if (!keys || !drivers)
        return E_INVALIDARG;
    return HRESULT_FROM_WIN32(ERROR_UNKNOWN_PRINTER_DRIVER);
}

DECLSPEC_EXPORT HRESULT WINAPI GetCorePrinterDriversW(LPCWSTR server, LPCWSTR environment, LPCWSTR keys,
                                                            DWORD count, PVOID drivers)
{
    HRESULT hr = SpoolEnvironmentResultW(environment);
    return SUCCEEDED(hr) ? SpoolGetCoreDrivers(keys, count, drivers) : hr;
}

DECLSPEC_EXPORT HRESULT WINAPI GetCorePrinterDriversA(LPCSTR server, LPCSTR environment, LPCSTR keys,
                                                            DWORD count, PVOID drivers)
{
    HRESULT hr = SpoolEnvironmentResultA(environment);
    return SUCCEEDED(hr) ? SpoolGetCoreDrivers(keys, count, drivers) : hr;
}


/* the arguments are checked before the environment. */
static BOOL SpoolPackagePathArgs(const void *package, const void *cab, DWORD cab_size, LPDWORD required)
{
    return package && required && (!cab_size || cab);
}

DECLSPEC_EXPORT HRESULT WINAPI GetPrinterDriverPackagePathW(LPCWSTR server, LPCWSTR environment,
                                                                  LPCWSTR language, LPCWSTR package, LPWSTR cab,
                                                                  DWORD cab_size, LPDWORD required)
{
    if (!SpoolPackagePathArgs(package, cab, cab_size, required))
        return E_INVALIDARG;
    HRESULT hr = SpoolEnvironmentResultW(environment);
    return SUCCEEDED(hr) ? HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) : hr;
}

DECLSPEC_EXPORT HRESULT WINAPI GetPrinterDriverPackagePathA(LPCSTR server, LPCSTR environment,
                                                                  LPCSTR language, LPCSTR package, LPSTR cab,
                                                                  DWORD cab_size, LPDWORD required)
{
    if (!SpoolPackagePathArgs(package, cab, cab_size, required))
        return E_INVALIDARG;
    HRESULT hr = SpoolEnvironmentResultA(environment);
    return SUCCEEDED(hr) ? HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) : hr;
}

/* every package operation names an inf file; none can be found in the empty driver store. */
DECLSPEC_EXPORT HRESULT WINAPI UploadPrinterDriverPackageW(LPCWSTR server, LPCWSTR inf, LPCWSTR environment,
                                                                 DWORD flags, HWND window, LPWSTR destination,
                                                                 PULONG destination_size)
{
    return inf ? HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) : E_INVALIDARG;
}

DECLSPEC_EXPORT HRESULT WINAPI UploadPrinterDriverPackageA(LPCSTR server, LPCSTR inf, LPCSTR environment,
                                                                 DWORD flags, HWND window, LPSTR destination,
                                                                 PULONG destination_size)
{
    return inf ? HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) : E_INVALIDARG;
}

DECLSPEC_EXPORT HRESULT WINAPI InstallPrinterDriverFromPackageW(LPCWSTR server, LPCWSTR inf, LPCWSTR driver,
                                                                      LPCWSTR environment, DWORD flags)
{
    return driver ? HRESULT_FROM_WIN32(ERROR_UNKNOWN_PRINTER_DRIVER) : E_INVALIDARG;
}

DECLSPEC_EXPORT HRESULT WINAPI InstallPrinterDriverFromPackageA(LPCSTR server, LPCSTR inf, LPCSTR driver,
                                                                      LPCSTR environment, DWORD flags)
{
    return driver ? HRESULT_FROM_WIN32(ERROR_UNKNOWN_PRINTER_DRIVER) : E_INVALIDARG;
}

DECLSPEC_EXPORT HRESULT WINAPI DeletePrinterDriverPackageW(LPCWSTR server, LPCWSTR inf, LPCWSTR environment)
{
    return inf ? HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) : E_INVALIDARG;
}

DECLSPEC_EXPORT HRESULT WINAPI DeletePrinterDriverPackageA(LPCSTR server, LPCSTR inf, LPCSTR environment)
{
    return inf ? HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) : E_INVALIDARG;
}


typedef struct SpoolPropertyValue {
  DWORD type;
  union {
    BYTE byte_val;
    PWSTR string;
    LONG int32_val;
    LONGLONG int64_val;
    struct {
      DWORD size;
      PVOID buffer;
    } blob;
  };
} SpoolPropertyValue;

typedef struct SpoolNamedProperty {
  PWSTR name;
  SpoolPropertyValue value;
} SpoolNamedProperty;

#define SPOOL_PROPERTY_STRING 1
#define SPOOL_PROPERTY_INT32 2
#define SPOOL_PROPERTY_INT64 3
#define SPOOL_PROPERTY_BYTE 4
#define SPOOL_PROPERTY_BUFFER 10

typedef struct SPOOL_JOB_PROP {
  struct SPOOL_JOB_PROP *Next;
  int Printer;
  DWORD Job;
  PWSTR Name;
  SpoolPropertyValue Value;
} SPOOL_JOB_PROP;

typedef struct SPOOL_JOB_PROGRESS {
  struct SPOOL_JOB_PROGRESS *Next;
  int Printer;
  ULONG Job;
  int Operation;
  int Progress;
} SPOOL_JOB_PROGRESS;

static RTL_CRITICAL_SECTION g_modern_lock = RTL_CRITICAL_SECTION_INIT;
static SPOOL_JOB_PROP *g_job_props;
static SPOOL_JOB_PROGRESS *g_job_progress;

static PWSTR spool_local_dup_w(PCWSTR src)
{
  if (!src) {
    return nullptr;
  }

  SIZE_T bytes = (wcslen(src) + 1) * sizeof(WCHAR);
  PWSTR out = LocalAlloc(LMEM_FIXED, bytes);
  if (out) {
    memcpy(out, src, bytes);
  }

  return out;
}

static DWORD spool_copy_prop_value(
  SpoolPropertyValue *dst,
  const SpoolPropertyValue *src
) {
  memset(dst, 0, sizeof(*dst));
  dst->type = src->type;
  if (src->type == SPOOL_PROPERTY_STRING) {
    if (src->string) {
      dst->string = spool_local_dup_w(src->string);
      if (!dst->string) {
        return ERROR_NOT_ENOUGH_MEMORY;
      }
    }
  }
  else if (src->type == SPOOL_PROPERTY_BUFFER) {
    dst->blob.size = src->blob.size;
    if (src->blob.size && src->blob.buffer) {
      dst->blob.buffer = LocalAlloc(LMEM_FIXED, src->blob.size);
      if (!dst->blob.buffer) {
        return ERROR_NOT_ENOUGH_MEMORY;
      }

      memcpy(dst->blob.buffer, src->blob.buffer, src->blob.size);
    }
  }
  else {
    dst->int64_val = src->int64_val;
  }

  return ERROR_SUCCESS;
}

DECLSPEC_EXPORT void WINAPI FreePrintPropertyValue(SpoolPropertyValue *value)
{
  if (!value) {
    return;
  }

  if (value->type == SPOOL_PROPERTY_STRING) {
    if (value->string) {
      LocalFree(value->string);
      value->string = nullptr;
    }
  }
  else if (value->type == SPOOL_PROPERTY_BUFFER) {
    if (value->blob.buffer) {
      LocalFree(value->blob.buffer);
      value->blob.buffer = nullptr;
    }

    value->blob.size = 0;
  }
}

DECLSPEC_EXPORT DWORD WINAPI GetJobNamedPropertyValue(
  HANDLE printer,
  DWORD job,
  PCWSTR name,
  PVOID value
) {
  SpoolHandle *h = SpoolLookupPrinter(printer);
  if (!h) {
    return ERROR_INVALID_HANDLE;
  }

  if (!name || !*name || !value) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD err = ERROR_NOT_FOUND;
  RtlEnterCriticalSection(&g_modern_lock);
  for (SPOOL_JOB_PROP *p = g_job_props; p; p = p->Next) {
    if (p->Printer == h->printer &&
        p->Job == job &&
        !_wcsicmp(p->Name, name)) {
      err = spool_copy_prop_value((SpoolPropertyValue *)value, &p->Value);
      break;
    }
  }
  RtlLeaveCriticalSection(&g_modern_lock);
  return err;
}

DECLSPEC_EXPORT DWORD WINAPI SetJobNamedProperty(
  HANDLE printer,
  DWORD job,
  const void *property
) {
  SpoolHandle *h = SpoolLookupPrinter(printer);
  if (!h) {
    return ERROR_INVALID_HANDLE;
  }

  const SpoolNamedProperty *prop = (const SpoolNamedProperty *)property;
  if (!prop || !prop->name || !*prop->name) {
    return ERROR_INVALID_PARAMETER;
  }

  SpoolPropertyValue copy;
  DWORD err = spool_copy_prop_value(&copy, &prop->value);
  if (err != ERROR_SUCCESS) {
    return err;
  }

  RtlEnterCriticalSection(&g_modern_lock);
  for (SPOOL_JOB_PROP *p = g_job_props; p; p = p->Next) {
    if (p->Printer == h->printer &&
        p->Job == job &&
        !_wcsicmp(p->Name, prop->name)) {
      FreePrintPropertyValue(&p->Value);
      p->Value = copy;
      RtlLeaveCriticalSection(&g_modern_lock);
      return ERROR_SUCCESS;
    }
  }

  SPOOL_JOB_PROP *node = SpoolAlloc(sizeof(*node));
  PWSTR dup = spool_local_dup_w(prop->name);
  if (!node || !dup) {
    if (dup) {
      LocalFree(dup);
    }

    SpoolFree(node);
    FreePrintPropertyValue(&copy);
    RtlLeaveCriticalSection(&g_modern_lock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  node->Printer = h->printer;
  node->Job = job;
  node->Name = dup;
  node->Value = copy;
  node->Next = g_job_props;
  g_job_props = node;
  RtlLeaveCriticalSection(&g_modern_lock);
  return ERROR_SUCCESS;
}

DECLSPEC_EXPORT DWORD WINAPI DeleteJobNamedProperty(
  HANDLE printer,
  DWORD job,
  PCWSTR name
) {
  SpoolHandle *h = SpoolLookupPrinter(printer);
  if (!h) {
    return ERROR_INVALID_HANDLE;
  }

  if (!name || !*name) {
    return ERROR_INVALID_PARAMETER;
  }

  DWORD err = ERROR_NOT_FOUND;
  RtlEnterCriticalSection(&g_modern_lock);
  for (SPOOL_JOB_PROP **pp = &g_job_props; *pp; pp = &(*pp)->Next) {
    SPOOL_JOB_PROP *cur = *pp;
    if (cur->Printer == h->printer &&
        cur->Job == job &&
        !_wcsicmp(cur->Name, name)) {
      *pp = cur->Next;
      LocalFree(cur->Name);
      FreePrintPropertyValue(&cur->Value);
      SpoolFree(cur);
      err = ERROR_SUCCESS;
      break;
    }
  }
  RtlLeaveCriticalSection(&g_modern_lock);
  return err;
}

DECLSPEC_EXPORT DWORD WINAPI EnumJobNamedProperties(
  HANDLE printer,
  DWORD job,
  DWORD *count,
  PVOID *properties
) {
  SpoolHandle *h = SpoolLookupPrinter(printer);
  if (!h) {
    return ERROR_INVALID_HANDLE;
  }

  if (!count || !properties) {
    return ERROR_INVALID_PARAMETER;
  }

  *count = 0;
  *properties = nullptr;

  RtlEnterCriticalSection(&g_modern_lock);
  DWORD total = 0;
  for (SPOOL_JOB_PROP *p = g_job_props; p; p = p->Next) {
    if (p->Printer == h->printer && p->Job == job) {
      total++;
    }
  }

  if (!total) {
    RtlLeaveCriticalSection(&g_modern_lock);
    return ERROR_SUCCESS;
  }

  SpoolNamedProperty *arr = LocalAlloc(
    LPTR,
    total * sizeof(SpoolNamedProperty)
  );
  if (!arr) {
    RtlLeaveCriticalSection(&g_modern_lock);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  DWORD idx = 0;
  DWORD err = ERROR_SUCCESS;
  for (SPOOL_JOB_PROP *p = g_job_props; p && idx < total; p = p->Next) {
    if (p->Printer == h->printer && p->Job == job) {
      arr[idx].name = spool_local_dup_w(p->Name);
      if (!arr[idx].name) {
        err = ERROR_NOT_ENOUGH_MEMORY;
        break;
      }

      err = spool_copy_prop_value(&arr[idx].value, &p->Value);
      if (err != ERROR_SUCCESS) {
        LocalFree(arr[idx].name);
        arr[idx].name = nullptr;
        break;
      }

      idx++;
    }
  }
  RtlLeaveCriticalSection(&g_modern_lock);

  if (err != ERROR_SUCCESS) {
    for (DWORD i = 0; i < idx; i++) {
      LocalFree(arr[i].name);
      FreePrintPropertyValue(&arr[i].value);
    }

    LocalFree(arr);
    return err;
  }

  *count = idx;
  *properties = arr;
  return ERROR_SUCCESS;
}

DECLSPEC_EXPORT void WINAPI FreePrintNamedPropertyArray(
  DWORD count,
  PVOID *properties
) {
  if (!properties || !*properties) {
    return;
  }

  SpoolNamedProperty *arr = (SpoolNamedProperty *)*properties;
  for (DWORD i = 0; i < count; i++) {
    if (arr[i].name) {
      LocalFree(arr[i].name);
      arr[i].name = nullptr;
    }

    FreePrintPropertyValue(&arr[i].value);
  }

  LocalFree(arr);
  *properties = nullptr;
}


DECLSPEC_EXPORT HRESULT WINAPI GetPrintOutputInfo(
  HWND window,
  PCWSTR printer,
  HANDLE *file,
  PWSTR *port
) {
  (void)window;
  (void)printer;
  if (!file || !port) {
    return E_INVALIDARG;
  }

  return HRESULT_FROM_WIN32(ERROR_INVALID_PRINTER_NAME);
}

DECLSPEC_EXPORT HRESULT WINAPI ReportJobProcessingProgress(
  HANDLE printer,
  ULONG job,
  int operation,
  int progress
) {
  SpoolHandle *h = SpoolLookupPrinter(printer);
  if (!h) {
    return HRESULT_FROM_WIN32(ERROR_INVALID_HANDLE);
  }

  if (!job) {
    return E_INVALIDARG;
  }

  RtlEnterCriticalSection(&g_modern_lock);
  SPOOL_JOB_PROGRESS *entry = nullptr;
  for (SPOOL_JOB_PROGRESS *p = g_job_progress; p; p = p->Next) {
    if (p->Printer == h->printer && p->Job == job) {
      entry = p;
      break;
    }
  }

  if (!entry) {
    entry = SpoolAlloc(sizeof(*entry));
    if (!entry) {
      RtlLeaveCriticalSection(&g_modern_lock);
      return E_OUTOFMEMORY;
    }

    entry->Printer = h->printer;
    entry->Job = job;
    entry->Next = g_job_progress;
    g_job_progress = entry;
  }

  entry->Operation = operation;
  entry->Progress = progress;
  RtlLeaveCriticalSection(&g_modern_lock);
  return S_OK;
}

DECLSPEC_EXPORT DWORD WINAPI PrinterMessageBoxW(
  HANDLE printer,
  DWORD error,
  HWND window,
  LPWSTR text,
  LPWSTR caption,
  DWORD type
) {
  if (!SpoolLookupPrinter(printer)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return 0;
  }

  WCHAR formatted[256] = {};
  LPCWSTR msg = text;
  if (!msg || !*msg) {
    DWORD len = FormatMessageW(
      FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
      nullptr,
      error,
      0,
      formatted,
      RTL_NUMBER_OF(formatted),
      nullptr
    );
    msg = len ? formatted : L"Printer error";
  }

  return (DWORD)MessageBoxW(window, msg, caption, type);
}

DECLSPEC_EXPORT DWORD WINAPI PrinterMessageBoxA(
  HANDLE printer,
  DWORD error,
  HWND window,
  LPSTR text,
  LPSTR caption,
  DWORD type
) {
  if (!SpoolLookupPrinter(printer)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return 0;
  }

  PWSTR wtext = text ? SpoolToWide(text) : nullptr;
  PWSTR wcap = caption ? SpoolToWide(caption) : nullptr;
  DWORD ret = PrinterMessageBoxW(printer, error, window, wtext, wcap, type);
  SpoolFree(wtext);
  SpoolFree(wcap);
  return ret;
}

/*
 * returns a filename to free with GlobalFree, NULL on cancellation, or (LPWSTR)-1 for a printer without a file port.
 */
DECLSPEC_EXPORT LPWSTR WINAPI StartDocDlgW(HANDLE printer, DOC_INFO_1W *info)
{
    SpoolHandle *h = SpoolLookupPrinter(printer);
    if (!h)
        return nullptr;
    const SpoolPrinter *pr = SpoolPrinterAt(h->printer);
    if (_wcsicmp(pr->Port, L"PORTPROMPT:") && _wcsicmp(pr->Port, L"FILE:"))
        return (LPWSTR)(LONG_PTR)-1;
    PWSTR path = SpoolAskOutput(info && info->pDocName ? info->pDocName : L"Document", h->printer);
    if (!path)
        SetLastError(ERROR_CANCELLED);
    return path;
}

DECLSPEC_EXPORT LPSTR WINAPI StartDocDlgA(HANDLE printer, DOC_INFO_1A *info)
{
    DOC_INFO_1W wide = {SpoolToWide(info ? info->pDocName : nullptr), nullptr, nullptr};
    LPWSTR path = StartDocDlgW(printer, &wide);
    SpoolFree(wide.pDocName);
    if (!path || path == (LPWSTR)(LONG_PTR)-1)
        return (LPSTR)path;
    int bytes = WideCharToMultiByte(CP_ACP, 0, path, -1, nullptr, 0, nullptr, nullptr);
    LPSTR ansi = SpoolAlloc((SIZE_T)(bytes ? bytes : 1));
    if (ansi && bytes)
        WideCharToMultiByte(CP_ACP, 0, path, -1, ansi, bytes, nullptr, nullptr);
    SpoolFree(path);
    return ansi;
}

typedef LONG_PTR (CALLBACK *PFNCOMPROPSHEET)(
  HANDLE hComPropSheet,
  UINT Function,
  LPARAM lParam1,
  LPARAM lParam2
);

typedef struct _PROPSHEETUI_INFO {
  WORD cbSize;
  WORD Version;
  WORD Flags;
  WORD Reason;
  HANDLE hComPropSheet;
  PFNCOMPROPSHEET pfnComPropSheet;
  LPARAM lParamInit;
  ULONG_PTR UserData;
  ULONG_PTR Result;
} PROPSHEETUI_INFO, *PPROPSHEETUI_INFO;

typedef struct _PROPSHEETUI_INFO_HEADER {
  WORD cbSize;
  WORD Flags;
  LPWSTR pTitle;
  HWND hWndParent;
  HINSTANCE hInst;
  union {
    HICON hIcon;
    ULONG_PTR IconID;
  };
} PROPSHEETUI_INFO_HEADER, *PPROPSHEETUI_INFO_HEADER;

typedef struct _DEVICEPROPERTYHEADER {
  WORD cbSize;
  WORD Flags;
  HANDLE hPrinter;
  LPWSTR pszPrinterName;
} DEVICEPROPERTYHEADER, *PDEVICEPROPERTYHEADER;

typedef struct _DOCUMENTPROPERTYHEADER {
  WORD cbSize;
  WORD Reserved;
  HANDLE hPrinter;
  LPWSTR pszPrinterName;
  PDEVMODEW pdmIn;
  PDEVMODEW pdmOut;
  DWORD cbOut;
  DWORD fMode;
} DOCUMENTPROPERTYHEADER, *PDOCUMENTPROPERTYHEADER;

#define PROPSHEETUI_REASON_INIT 0
#define PROPSHEETUI_REASON_GET_INFO_HEADER 1
#define PROPSHEETUI_REASON_DESTROY 2
#define PROPSHEETUI_REASON_SET_RESULT 3
#define PROPSHEETUI_REASON_GET_ICON 4

#define PSUIHDRF_OBSOLETE 0x0001
#define PSUIHDRF_NOAPPLYNOW 0x0002
#define PSUIHDRF_PROPTITLE 0x0004

typedef struct _SETRESULT_INFO {
  WORD cbSize;
  WORD wReserved;
  HANDLE hSetResult;
  LRESULT Result;
} SETRESULT_INFO, *PSETRESULT_INFO;

typedef struct SPOOL_SHEET_CTX {
  HANDLE Printer;
  WCHAR Title[128];
} SPOOL_SHEET_CTX;

static LONG spool_sheet_dispatch(
  PPROPSHEETUI_INFO info,
  LPARAM lparam,
  BOOL is_document
) {
  if (!info || info->cbSize < sizeof(PROPSHEETUI_INFO)) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return -1;
  }

  switch (info->Reason) {
    case PROPSHEETUI_REASON_INIT: {
      HANDLE printer = nullptr;
      LPCWSTR name = nullptr;
      if (is_document) {
        PDOCUMENTPROPERTYHEADER dph = (PDOCUMENTPROPERTYHEADER)info->lParamInit;
        if (!dph || dph->cbSize < sizeof(DOCUMENTPROPERTYHEADER)) {
          return -1;
        }

        printer = dph->hPrinter;
        name = dph->pszPrinterName;
      }
      else {
        PDEVICEPROPERTYHEADER dph = (PDEVICEPROPERTYHEADER)info->lParamInit;
        if (!dph || dph->cbSize < sizeof(DEVICEPROPERTYHEADER)) {
          return -1;
        }

        printer = dph->hPrinter;
        name = dph->pszPrinterName;
      }

      if (printer && !SpoolLookup(printer)) {
        return -1;
      }

      SPOOL_SHEET_CTX *ctx = SpoolAlloc(sizeof(*ctx));
      if (!ctx) {
        return -1;
      }

      ctx->Printer = printer;
      if (name && *name) {
        lstrcpynW(ctx->Title, name, RTL_NUMBER_OF(ctx->Title));
      }
      else {
        lstrcpynW(
          ctx->Title,
          is_document ? L"Printing Preferences" : L"Printer Properties",
          RTL_NUMBER_OF(ctx->Title)
        );
      }

      info->UserData = (ULONG_PTR)ctx;
      return 1;
    }

    case PROPSHEETUI_REASON_GET_INFO_HEADER: {
      PPROPSHEETUI_INFO_HEADER hdr = (PPROPSHEETUI_INFO_HEADER)lparam;
      if (!hdr || hdr->cbSize < sizeof(PROPSHEETUI_INFO_HEADER)) {
        return -1;
      }

      SPOOL_SHEET_CTX *ctx = (SPOOL_SHEET_CTX *)info->UserData;
      hdr->Flags = PSUIHDRF_PROPTITLE | PSUIHDRF_NOAPPLYNOW;
      hdr->pTitle = (LPWSTR)(ctx ? ctx->Title : L"Printer Properties");
      hdr->hInst = nullptr;
      hdr->IconID = 0;
      return 1;
    }

    case PROPSHEETUI_REASON_SET_RESULT: {
      PSETRESULT_INFO sr = (PSETRESULT_INFO)lparam;
      if (sr && sr->cbSize >= sizeof(SETRESULT_INFO)) {
        info->Result = (ULONG_PTR)sr->Result;
      }

      return 1;
    }

    case PROPSHEETUI_REASON_DESTROY: {
      SPOOL_SHEET_CTX *ctx = (SPOOL_SHEET_CTX *)info->UserData;
      info->UserData = 0;
      SpoolFree(ctx);
      return 1;
    }

    case PROPSHEETUI_REASON_GET_ICON:
      return 0;

    default:
      return -1;
  }
}

DECLSPEC_EXPORT LONG WINAPI DevicePropertySheets(
  PPROPSHEETUI_INFO info,
  LPARAM lparam
) {
  return spool_sheet_dispatch(info, lparam, FALSE);
}

DECLSPEC_EXPORT LONG WINAPI DocumentPropertySheets(
  PPROPSHEETUI_INFO info,
  LPARAM lparam
) {
  if (!info) {
    PDOCUMENTPROPERTYHEADER dph = (PDOCUMENTPROPERTYHEADER)lparam;
    if (!dph || dph->cbSize < sizeof(DOCUMENTPROPERTYHEADER)) {
      SetLastError(ERROR_INVALID_PARAMETER);
      return -1;
    }

    LONG res = DocumentPropertiesW(
      nullptr, dph->hPrinter, dph->pszPrinterName,
      dph->pdmOut, dph->pdmIn, dph->fMode
    );
    if (dph->fMode == 0 && res > 0) {
      dph->cbOut = (DWORD)res;
    }

    return res;
  }

  return spool_sheet_dispatch(info, lparam, TRUE);
}

typedef struct SPOOL_ASYNC_REG {
  struct SPOOL_ASYNC_REG *Next;
  GUID NotificationType;
  DWORD UserFilter;
  DWORD ConversationStyle;
  void *Callback;
  WCHAR PrinterName[256];
} SPOOL_ASYNC_REG;

typedef ULONG (WINAPI *IUNK_ADDREF_FN)(void *self);
typedef ULONG (WINAPI *IUNK_RELEASE_FN)(void *self);

static RTL_CRITICAL_SECTION g_async_lock = RTL_CRITICAL_SECTION_INIT;
static SPOOL_ASYNC_REG *g_async_regs;

DECLSPEC_EXPORT HRESULT WINAPI RegisterForPrintAsyncNotifications(
  PCWSTR name,
  const GUID *notification_type,
  DWORD user_filter,
  DWORD conv_style,
  void *callback,
  HANDLE *notify
) {
  if (!notification_type || !callback || !notify) {
    return E_INVALIDARG;
  }

  if (user_filter > 1 || conv_style > 1) {
    return E_INVALIDARG;
  }

  if (name && *name && SpoolFindPrinter(name) < 0) {
    return HRESULT_FROM_WIN32(ERROR_INVALID_PRINTER_NAME);
  }

  SPOOL_ASYNC_REG *reg = SpoolAlloc(sizeof(*reg));
  if (!reg) {
    return HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_MEMORY);
  }

  reg->NotificationType = *notification_type;
  reg->UserFilter = user_filter;
  reg->ConversationStyle = conv_style;
  reg->Callback = callback;
  if (name && *name) {
    lstrcpynW(reg->PrinterName, name, RTL_NUMBER_OF(reg->PrinterName));
  }

  void **vtbl = *(void ***)callback;
  if (vtbl && vtbl[1]) {
    ((IUNK_ADDREF_FN)vtbl[1])(callback);
  }

  RtlEnterCriticalSection(&g_async_lock);
  reg->Next = g_async_regs;
  g_async_regs = reg;
  RtlLeaveCriticalSection(&g_async_lock);

  *notify = (HANDLE)reg;
  return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI UnRegisterForPrintAsyncNotifications(
  HANDLE registration
) {
  if (!registration) {
    return E_INVALIDARG;
  }

  SPOOL_ASYNC_REG *target = (SPOOL_ASYNC_REG *)registration;
  BOOL found = FALSE;

  RtlEnterCriticalSection(&g_async_lock);
  for (SPOOL_ASYNC_REG **pp = &g_async_regs; *pp; pp = &(*pp)->Next) {
    if (*pp == target) {
      *pp = target->Next;
      found = TRUE;
      break;
    }
  }
  RtlLeaveCriticalSection(&g_async_lock);

  if (!found) {
    return E_INVALIDARG;
  }

  if (target->Callback) {
    void **vtbl = *(void ***)target->Callback;
    if (vtbl && vtbl[2]) {
      ((IUNK_RELEASE_FN)vtbl[2])(target->Callback);
    }
  }

  SpoolFree(target);
  return S_OK;
}
