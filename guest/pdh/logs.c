#include "pdh_private.h"

#define PDH_LOG_CREATE_NEW 1u
#define PDH_LOG_CREATE_ALWAYS 2u
#define PDH_LOG_OPEN_ALWAYS 3u
#define PDH_LOG_OPEN_EXISTING 4u

#define PDH_LOG_TYPE_UNDEFINED 0u
#define PDH_LOG_TYPE_CSV 1u
#define PDH_LOG_TYPE_TSV 2u
#define PDH_LOG_TYPE_BINARY 8u
#define PDH_LOG_TYPE_PERFMON 6u

#define PDH_FLAGS_CLOSE_QUERY 1u

#define PDH_FILE_ALREADY_EXISTS_ PDH_ERROR(0xBD2)
#define PDH_LOG_FILE_CREATE_ERROR_ PDH_ERROR(0xBC9)
#define PDH_NO_MORE_DATA_ PDH_ERROR(0xBCC)
#define PDH_END_OF_LOG_FILE_ PDH_ERROR(0xBCD)

#define PDH_LOG_MAGIC 0x474F4C50u
#define PDH_CSV_HDR "\"(PDH-CSV 4.0)\""
#define PDH_TSV_HDR "\"(PDH-TSV 4.0)\""
#define PDH_BIN_HDR "PDHLOG01"

typedef struct PDH_RAW_LOG_RECORD_ {
  DWORD dwStructureSize;
  DWORD dwRecordType;
  DWORD dwItems;
  UCHAR RawBytes[1];
} PDH_RAW_LOG_RECORD_;

typedef struct PDH_RELOG_INFO_W_ {
  DWORD dwFileFormat;
  DWORD dwFlags;
  LPCWSTR szOutputFile;
  PDH_TIME_INFO_ TimeInfo;
  DWORD dwMaxEntries;
  DWORD dwSampleInterval;
} PDH_RELOG_INFO_W_;

typedef struct PDH_BROWSE_DLG_CONFIG_A_ {
  DWORD Flags;
  HWND hWndOwner;
  LPCSTR szDataSource;
  LPSTR szReturnPathBuffer;
  DWORD cchReturnPathLength;
  PVOID pCallBack;
  DWORD_PTR dwCallBackArg;
  PDH_STATUS CallBackStatus;
  DWORD dwDefaultDetailLevel;
  LPSTR szDialogBoxCaption;
} PDH_BROWSE_DLG_CONFIG_A_;

typedef struct PDH_RELOG_COUNTER {
  struct PDH_RELOG_COUNTER *Next;
  WCHAR Path[260];
  ULONG_PTR Meta[5];
  LONGLONG LastValue;
  DWORD SampleCount;
} PDH_RELOG_COUNTER;

typedef struct PDH_LOG_OBJ {
  struct PDH_LOG_OBJ *Next;
  DWORD Magic;
  HANDLE File;
  DWORD Access;
  DWORD Type;
  PDH_HQUERY Query;
  DWORD MaxSize;
  LONGLONG StartTime;
  LONGLONG EndTime;
  DWORD SampleCount;
  BOOL HeaderWritten;
  GUID LogSetGuid;
  int RunId;
  PDH_RELOG_COUNTER *RelogCounters;
  WCHAR FileName[260];
  WCHAR Caption[260];
} PDH_LOG_OBJ;

typedef PDH_STATUS (WINAPI *PFN_PdhUiBrowse)(PVOID);
typedef PDH_STATUS (WINAPI *PFN_PdhUiSelectW)(HWND, DWORD, LPWSTR, LPDWORD);
typedef PDH_STATUS (WINAPI *PFN_PdhUiSelectA)(HWND, DWORD, LPSTR, LPDWORD);

static SRWLOCK g_log_lock = SRWLOCK_INIT;
static PDH_LOG_OBJ *g_logs;

static SRWLOCK g_vb_lock = SRWLOCK_INIT;
static LPSTR g_vb_paths;
static DWORD g_vb_paths_len;

static INIT_ONCE g_pdhui_once = INIT_ONCE_STATIC_INIT;
static PFN_PdhUiBrowse g_ui_browse_w;
static PFN_PdhUiBrowse g_ui_browse_a;
static PFN_PdhUiBrowse g_ui_browse_hw;
static PFN_PdhUiBrowse g_ui_browse_ha;
static PFN_PdhUiSelectW g_ui_select_w;
static PFN_PdhUiSelectA g_ui_select_a;

static BOOL CALLBACK pdhui_load(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
  (void)once;
  (void)param;
  (void)ctx;
  HMODULE mod = LoadLibraryW(L"pdhui.dll");
  if (!mod) {
    return TRUE;
  }

  g_ui_browse_w = (PFN_PdhUiBrowse)(PVOID)GetProcAddress(
    mod, "PdhUiBrowseCountersW"
  );
  g_ui_browse_a = (PFN_PdhUiBrowse)(PVOID)GetProcAddress(
    mod, "PdhUiBrowseCountersA"
  );
  g_ui_browse_hw = (PFN_PdhUiBrowse)(PVOID)GetProcAddress(
    mod, "PdhUiBrowseCountersHW"
  );
  g_ui_browse_ha = (PFN_PdhUiBrowse)(PVOID)GetProcAddress(
    mod, "PdhUiBrowseCountersHA"
  );
  g_ui_select_w = (PFN_PdhUiSelectW)(PVOID)GetProcAddress(
    mod, "PdhUiSelectDataSourceW"
  );
  g_ui_select_a = (PFN_PdhUiSelectA)(PVOID)GetProcAddress(
    mod, "PdhUiSelectDataSourceA"
  );
  return TRUE;
}

static void pdhui_ensure(void)
{
  InitOnceExecuteOnce(&g_pdhui_once, pdhui_load, nullptr, nullptr);
}

static BOOL is_sql_source(LPCWSTR name)
{
  return !_wcsnicmp(name, L"SQL:", 4);
}

static void copy_wstr(WCHAR *dst, SIZE_T cap, LPCWSTR src)
{
  if (!cap) {
    return;
  }

  SIZE_T i = 0;
  if (src) {
    while (i + 1 < cap && src[i] != L'\0') {
      dst[i] = src[i];
      i++;
    }
  }

  dst[i] = L'\0';
}

static PDH_LOG_OBJ *find_log_locked(PDH_HLOG handle)
{
  if (!handle) {
    return nullptr;
  }

  for (PDH_LOG_OBJ *it = g_logs; it; it = it->Next) {
    if ((PDH_HLOG)it == handle && it->Magic == PDH_LOG_MAGIC) {
      return it;
    }
  }

  return nullptr;
}

static DWORD detect_log_format(HANDLE file)
{
  LARGE_INTEGER zero = {};
  if (!SetFilePointerEx(file, zero, nullptr, FILE_BEGIN)) {
    return PDH_LOG_TYPE_UNDEFINED;
  }

  CHAR hdr[32] = {};
  DWORD got = 0;
  if (!ReadFile(file, hdr, sizeof(hdr) - 1, &got, nullptr) || got < 8) {
    return PDH_LOG_TYPE_UNDEFINED;
  }

  if (got >= 15 && !memcmp(hdr, PDH_CSV_HDR, 15)) {
    return PDH_LOG_TYPE_CSV;
  }

  if (got >= 15 && !memcmp(hdr, PDH_TSV_HDR, 15)) {
    return PDH_LOG_TYPE_TSV;
  }

  if (!memcmp(hdr, PDH_BIN_HDR, 8)) {
    return PDH_LOG_TYPE_BINARY;
  }

  return PDH_LOG_TYPE_UNDEFINED;
}

static void init_log_guid(GUID *guid, const void *salt)
{
  LARGE_INTEGER qpc = {};
  FILETIME ft = {};
  QueryPerformanceCounter(&qpc);
  GetSystemTimeAsFileTime(&ft);
  ULONG_PTR addr = (ULONG_PTR)salt;
  guid->Data1 = (DWORD)(qpc.LowPart ^ ft.dwLowDateTime);
  guid->Data2 = (WORD)(qpc.HighPart ^ ft.dwHighDateTime);
  guid->Data3 = (WORD)((addr & 0x0FFFu) | 0x4000u);
  for (int i = 0; i < 8; i++) {
    guid->Data4[i] = (BYTE)((qpc.QuadPart >> (i * 7)) ^ (addr >> i));
  }

  guid->Data4[0] = (BYTE)((guid->Data4[0] & 0x3Fu) | 0x80u);
}

static PDH_STATUS write_log_header(PDH_LOG_OBJ *obj)
{
  if (obj->HeaderWritten) {
    return ERROR_SUCCESS;
  }

  CHAR line[128];
  int len = 0;
  if (obj->Type == PDH_LOG_TYPE_BINARY) {
    memcpy(line, PDH_BIN_HDR, 8);
    len = 8;
  }
  else if (obj->Type == PDH_LOG_TYPE_TSV) {
    len = _snprintf(line, sizeof(line), "%s\t\"Value\"\r\n", PDH_TSV_HDR);
  }
  else {
    len = _snprintf(line, sizeof(line), "%s,\"Value\"\r\n", PDH_CSV_HDR);
  }

  if (len <= 0) {
    return PDH_LOG_FILE_CREATE_ERROR_;
  }

  DWORD written = 0;
  if (!WriteFile(obj->File, line, (DWORD)len, &written, nullptr)) {
    return PDH_LOG_FILE_CREATE_ERROR_;
  }

  obj->HeaderWritten = TRUE;
  return ERROR_SUCCESS;
}

static PDH_STATUS write_log_sample_line(
  PDH_LOG_OBJ *obj, LONGLONG stamp, LPCWSTR text
) {
  PDH_STATUS status = write_log_header(obj);
  if (status != ERROR_SUCCESS) {
    return status;
  }

  FILETIME ft;
  ft.dwLowDateTime = (DWORD)(stamp & 0xFFFFFFFFULL);
  ft.dwHighDateTime = (DWORD)((ULONGLONG)stamp >> 32);
  SYSTEMTIME st = {};
  FileTimeToSystemTime(&ft, &st);

  CHAR note[128] = {};
  if (text && *text) {
    WideCharToMultiByte(
      CP_ACP, 0, text, -1, note, (int)sizeof(note), nullptr, nullptr
    );
  }

  CHAR buf[256];
  int len = 0;
  if (obj->Type == PDH_LOG_TYPE_BINARY) {
    struct {
      DWORD Size;
      DWORD Type;
      LONGLONG TimeStamp;
      DWORD RunId;
    } rec;
    rec.Size = (DWORD)sizeof(rec);
    rec.Type = obj->Type;
    rec.TimeStamp = stamp;
    rec.RunId = (DWORD)obj->RunId;
    DWORD written = 0;
    if (!WriteFile(obj->File, &rec, (DWORD)sizeof(rec), &written, nullptr)) {
      return PDH_LOG_FILE_CREATE_ERROR_;
    }
  }
  else {
    CHAR sep = obj->Type == PDH_LOG_TYPE_TSV ? '\t' : ',';
    len = _snprintf(
      buf,
      sizeof(buf),
      "\"%02u/%02u/%04u %02u:%02u:%02u.%03u\"%c\"%s\"\r\n",
      st.wMonth,
      st.wDay,
      st.wYear,
      st.wHour,
      st.wMinute,
      st.wSecond,
      st.wMilliseconds,
      sep,
      note
    );
    if (len <= 0) {
      return PDH_LOG_FILE_CREATE_ERROR_;
    }

    DWORD written = 0;
    if (!WriteFile(obj->File, buf, (DWORD)len, &written, nullptr)) {
      return PDH_LOG_FILE_CREATE_ERROR_;
    }
  }

  if (obj->SampleCount == 0) {
    obj->StartTime = stamp;
  }

  obj->EndTime = stamp;
  obj->SampleCount++;
  return ERROR_SUCCESS;
}

PDH_STATUS WINAPI PdhOpenLogW(
  LPCWSTR file,
  DWORD access,
  LPDWORD type,
  PDH_HQUERY query,
  DWORD size,
  LPCWSTR caption,
  PDH_HLOG *log
) {
  if (!log) {
    return PDH_INVALID_ARGUMENT;
  }

  *log = nullptr;
  if (!file || !type || !*file || wcslen(file) > 0x400 ||
      (caption && wcslen(caption) > 0x800)) {
    return PDH_INVALID_ARGUMENT;
  }

  if (is_sql_source(file)) {
    return PDH_INVALID_SQLDB;
  }

  DWORD disposition = access & 7u;
  BOOL is_write =
    (access & (PDH_LOG_WRITE_ACCESS | PDH_LOG_UPDATE_ACCESS)) != 0;
  if (is_write &&
      disposition != PDH_LOG_CREATE_NEW &&
      disposition != PDH_LOG_CREATE_ALWAYS &&
      disposition != PDH_LOG_OPEN_ALWAYS &&
      disposition != PDH_LOG_OPEN_EXISTING) {
    return PDH_INVALID_ARGUMENT;
  }

  DWORD attributes = GetFileAttributesW(file);
  if (!is_write) {
    if (attributes == INVALID_FILE_ATTRIBUTES) {
      return PDH_FILE_NOT_FOUND;
    }

    HANDLE fh = CreateFileW(
      file,
      GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE,
      nullptr,
      OPEN_EXISTING,
      FILE_ATTRIBUTE_NORMAL,
      nullptr
    );
    if (fh == INVALID_HANDLE_VALUE) {
      return PDH_LOG_FILE_OPEN_ERROR;
    }

    DWORD detected = detect_log_format(fh);
    if (detected == PDH_LOG_TYPE_UNDEFINED) {
      CloseHandle(fh);
      return PDH_UNKNOWN_LOG_FORMAT;
    }

    PDH_LOG_OBJ *obj = (PDH_LOG_OBJ *)LocalAlloc(
      LMEM_ZEROINIT, sizeof(PDH_LOG_OBJ)
    );
    if (!obj) {
      CloseHandle(fh);
      return PDH_MEMORY_ALLOCATION_FAILURE;
    }

    obj->Magic = PDH_LOG_MAGIC;
    obj->File = fh;
    obj->Access = access;
    obj->Type = detected;
    obj->Query = query;
    obj->MaxSize = size;
    obj->HeaderWritten = TRUE;
    init_log_guid(&obj->LogSetGuid, obj);
    copy_wstr(obj->FileName, ARRAYSIZE(obj->FileName), file);
    copy_wstr(obj->Caption, ARRAYSIZE(obj->Caption), caption);
    *type = detected;

    AcquireSRWLockExclusive(&g_log_lock);
    obj->Next = g_logs;
    g_logs = obj;
    ReleaseSRWLockExclusive(&g_log_lock);
    *log = (PDH_HLOG)obj;
    return ERROR_SUCCESS;
  }

  if (attributes != INVALID_FILE_ATTRIBUTES &&
      disposition == PDH_LOG_CREATE_NEW) {
    return PDH_FILE_ALREADY_EXISTS_;
  }

  DWORD win_disp = CREATE_ALWAYS;
  if (disposition == PDH_LOG_CREATE_NEW) {
    win_disp = CREATE_NEW;
  }
  else if (disposition == PDH_LOG_OPEN_ALWAYS) {
    win_disp = OPEN_ALWAYS;
  }
  else if (disposition == PDH_LOG_OPEN_EXISTING) {
    win_disp = OPEN_EXISTING;
  }

  DWORD desired = GENERIC_READ | GENERIC_WRITE;
  HANDLE fh = CreateFileW(
    file,
    desired,
    FILE_SHARE_READ | FILE_SHARE_WRITE,
    nullptr,
    win_disp,
    FILE_ATTRIBUTE_NORMAL,
    nullptr
  );
  if (fh == INVALID_HANDLE_VALUE) {
    DWORD err = GetLastError();
    if (err == ERROR_FILE_EXISTS || err == ERROR_ALREADY_EXISTS) {
      return PDH_FILE_ALREADY_EXISTS_;
    }

    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
      return PDH_FILE_NOT_FOUND;
    }

    return PDH_LOG_FILE_CREATE_ERROR_;
  }

  DWORD log_type = *type;
  if (log_type == PDH_LOG_TYPE_UNDEFINED) {
    log_type = PDH_LOG_TYPE_CSV;
    *type = log_type;
  }

  PDH_LOG_OBJ *obj = (PDH_LOG_OBJ *)LocalAlloc(
    LMEM_ZEROINIT, sizeof(PDH_LOG_OBJ)
  );
  if (!obj) {
    CloseHandle(fh);
    return PDH_MEMORY_ALLOCATION_FAILURE;
  }

  obj->Magic = PDH_LOG_MAGIC;
  obj->File = fh;
  obj->Access = access;
  obj->Type = log_type;
  obj->Query = query;
  obj->MaxSize = size;
  init_log_guid(&obj->LogSetGuid, obj);
  copy_wstr(obj->FileName, ARRAYSIZE(obj->FileName), file);
  copy_wstr(obj->Caption, ARRAYSIZE(obj->Caption), caption);

  LARGE_INTEGER fsz = {};
  if (GetFileSizeEx(fh, &fsz) && fsz.QuadPart > 0) {
    obj->HeaderWritten = TRUE;
    LARGE_INTEGER zero = {};
    SetFilePointerEx(fh, zero, nullptr, FILE_END);
  }
  else {
    write_log_header(obj);
  }

  AcquireSRWLockExclusive(&g_log_lock);
  obj->Next = g_logs;
  g_logs = obj;
  ReleaseSRWLockExclusive(&g_log_lock);
  *log = (PDH_HLOG)obj;
  return ERROR_SUCCESS;
}

PDH_STATUS WINAPI PdhOpenLogA(
  LPCSTR file,
  DWORD access,
  LPDWORD type,
  PDH_HQUERY query,
  DWORD size,
  LPCSTR caption,
  PDH_HLOG *log
) {
  WCHAR wide_file[1026];
  WCHAR wide_caption[2050];
  if (!log) {
    return PDH_INVALID_ARGUMENT;
  }

  *log = nullptr;
  if (!file || PdhiWideOf(file, wide_file, 1026) ||
      (caption && PdhiWideOf(caption, wide_caption, 2050))) {
    return PDH_INVALID_ARGUMENT;
  }

  return PdhOpenLogW(
    wide_file, access, type, query, size, caption ? wide_caption : nullptr, log
  );
}

PDH_STATUS WINAPI PdhCloseLog(PDH_HLOG log, DWORD flags)
{
  if (!log) {
    return PDH_INVALID_HANDLE;
  }

  PDH_LOG_OBJ *victim = nullptr;
  AcquireSRWLockExclusive(&g_log_lock);
  for (PDH_LOG_OBJ **pp = &g_logs; *pp; pp = &(*pp)->Next) {
    if ((PDH_HLOG)(*pp) == log && (*pp)->Magic == PDH_LOG_MAGIC) {
      victim = *pp;
      *pp = victim->Next;
      victim->Magic = 0;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_log_lock);

  if (!victim) {
    return PDH_INVALID_HANDLE;
  }

  if (victim->File && victim->File != INVALID_HANDLE_VALUE) {
    if (victim->Access & (PDH_LOG_WRITE_ACCESS | PDH_LOG_UPDATE_ACCESS)) {
      FlushFileBuffers(victim->File);
    }

    CloseHandle(victim->File);
  }

  while (victim->RelogCounters) {
    PDH_RELOG_COUNTER *c = victim->RelogCounters;
    victim->RelogCounters = c->Next;
    LocalFree(c);
  }

  if ((flags & PDH_FLAGS_CLOSE_QUERY) && victim->Query) {
    PdhCloseQuery(victim->Query);
  }

  LocalFree(victim);
  return ERROR_SUCCESS;
}

PDH_STATUS WINAPI PdhUpdateLogW(PDH_HLOG log, LPCWSTR text)
{
  if (!log) {
    return PDH_INVALID_HANDLE;
  }

  AcquireSRWLockExclusive(&g_log_lock);
  PDH_LOG_OBJ *obj = find_log_locked(log);
  if (!obj) {
    ReleaseSRWLockExclusive(&g_log_lock);
    return PDH_INVALID_HANDLE;
  }

  if (!(obj->Access & (PDH_LOG_WRITE_ACCESS | PDH_LOG_UPDATE_ACCESS))) {
    ReleaseSRWLockExclusive(&g_log_lock);
    return PDH_INVALID_ARGUMENT;
  }

  LONGLONG stamp = 0;
  if (obj->Query) {
    PDH_STATUS col = PdhCollectQueryDataWithTime(obj->Query, &stamp);
    if (col != ERROR_SUCCESS) {
      FILETIME ft = {};
      GetSystemTimeAsFileTime(&ft);
      stamp = ((LONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    }
  }
  else {
    FILETIME ft = {};
    GetSystemTimeAsFileTime(&ft);
    stamp = ((LONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
  }

  PDH_STATUS status = write_log_sample_line(obj, stamp, text);
  ReleaseSRWLockExclusive(&g_log_lock);
  return status;
}

PDH_STATUS WINAPI PdhUpdateLogA(PDH_HLOG log, LPCSTR text)
{
  if (!log) {
    return PDH_INVALID_HANDLE;
  }

  if (!text) {
    return PdhUpdateLogW(log, nullptr);
  }

  WCHAR wide[260];
  if (PdhiWideOf(text, wide, ARRAYSIZE(wide))) {
    return PDH_INVALID_ARGUMENT;
  }

  return PdhUpdateLogW(log, wide);
}

PDH_STATUS WINAPI PdhUpdateLogFileCatalog(PDH_HLOG log)
{
  if (!log) {
    return PDH_INVALID_HANDLE;
  }

  AcquireSRWLockShared(&g_log_lock);
  PDH_LOG_OBJ *obj = find_log_locked(log);
  if (!obj) {
    ReleaseSRWLockShared(&g_log_lock);
    return PDH_INVALID_HANDLE;
  }

  if (obj->Access & (PDH_LOG_WRITE_ACCESS | PDH_LOG_UPDATE_ACCESS)) {
    FlushFileBuffers(obj->File);
  }

  ReleaseSRWLockShared(&g_log_lock);
  return ERROR_SUCCESS;
}

PDH_STATUS WINAPI PdhGetLogFileSize(PDH_HLOG log, LONGLONG *size)
{
  if (!size) {
    return PDH_INVALID_ARGUMENT;
  }

  *size = 0;
  if (!log) {
    return PDH_INVALID_HANDLE;
  }

  AcquireSRWLockShared(&g_log_lock);
  PDH_LOG_OBJ *obj = find_log_locked(log);
  if (!obj) {
    ReleaseSRWLockShared(&g_log_lock);
    return PDH_INVALID_HANDLE;
  }

  LARGE_INTEGER li = {};
  BOOL ok = GetFileSizeEx(obj->File, &li);
  ReleaseSRWLockShared(&g_log_lock);
  if (!ok) {
    return PDH_LOG_FILE_OPEN_ERROR;
  }

  *size = li.QuadPart;
  return ERROR_SUCCESS;
}

PDH_STATUS WINAPI PdhGetLogFileTypeW(LPCWSTR file, LPDWORD type)
{
  if (!file || !type || !*file || wcslen(file) > 0x400) {
    return PDH_INVALID_ARGUMENT;
  }

  DWORD attributes = GetFileAttributesW(file);
  if (attributes == INVALID_FILE_ATTRIBUTES) {
    return PDH_FILE_NOT_FOUND;
  }

  HANDLE fh = CreateFileW(
    file,
    GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_WRITE,
    nullptr,
    OPEN_EXISTING,
    FILE_ATTRIBUTE_NORMAL,
    nullptr
  );
  if (fh == INVALID_HANDLE_VALUE) {
    return PDH_LOG_FILE_OPEN_ERROR;
  }

  DWORD detected = detect_log_format(fh);
  CloseHandle(fh);
  if (detected == PDH_LOG_TYPE_UNDEFINED) {
    return PDH_UNKNOWN_LOG_FORMAT;
  }

  *type = detected;
  return ERROR_SUCCESS;
}

PDH_STATUS WINAPI PdhGetLogSetGUID(PDH_HLOG log, GUID *guid, int *run)
{
  if (guid) {
    memset(guid, 0, sizeof(*guid));
  }

  if (run) {
    *run = 0;
  }

  if (!guid && !run) {
    return PDH_INVALID_ARGUMENT;
  }

  AcquireSRWLockShared(&g_log_lock);
  PDH_LOG_OBJ *obj = find_log_locked(log);
  if (!obj) {
    ReleaseSRWLockShared(&g_log_lock);
    return PDH_INVALID_HANDLE;
  }

  if (guid) {
    *guid = obj->LogSetGuid;
  }

  if (run) {
    *run = obj->RunId;
  }

  ReleaseSRWLockShared(&g_log_lock);
  return ERROR_SUCCESS;
}

PDH_STATUS WINAPI PdhSetLogSetRunID(PDH_HLOG log, int run)
{
  if (!log) {
    return PDH_INVALID_HANDLE;
  }

  AcquireSRWLockExclusive(&g_log_lock);
  PDH_LOG_OBJ *obj = find_log_locked(log);
  if (!obj) {
    ReleaseSRWLockExclusive(&g_log_lock);
    return PDH_INVALID_HANDLE;
  }

  obj->RunId = run;
  ReleaseSRWLockExclusive(&g_log_lock);
  return ERROR_SUCCESS;
}

PDH_STATUS WINAPI PdhReadRawLogRecord(
  PDH_HLOG log, FILETIME time, PVOID record, LPDWORD size
) {
  (void)time;
  if (!size) {
    return PDH_INVALID_ARGUMENT;
  }

  if (!log) {
    return PDH_INVALID_HANDLE;
  }

  AcquireSRWLockExclusive(&g_log_lock);
  PDH_LOG_OBJ *obj = find_log_locked(log);
  if (!obj) {
    ReleaseSRWLockExclusive(&g_log_lock);
    return PDH_INVALID_HANDLE;
  }

  CHAR raw[256] = {};
  DWORD got = 0;
  LARGE_INTEGER pos = {};
  LARGE_INTEGER zero = {};
  SetFilePointerEx(obj->File, zero, &pos, FILE_CURRENT);

  if (!ReadFile(obj->File, raw, sizeof(raw), &got, nullptr) || got == 0) {
    ReleaseSRWLockExclusive(&g_log_lock);
    return PDH_END_OF_LOG_FILE_;
  }

  DWORD rec_len = got;
  if (obj->Type != PDH_LOG_TYPE_BINARY) {
    for (DWORD i = 0; i < got; i++) {
      if (raw[i] == '\n') {
        rec_len = i + 1;
        break;
      }
    }
  }

  DWORD needed = (DWORD)offsetof(PDH_RAW_LOG_RECORD_, RawBytes) + rec_len;
  if (!record || *size < needed) {
    SetFilePointerEx(obj->File, pos, nullptr, FILE_BEGIN);
    *size = needed;
    ReleaseSRWLockExclusive(&g_log_lock);
    return PDH_MORE_DATA;
  }

  LARGE_INTEGER next_pos;
  next_pos.QuadPart = pos.QuadPart + (LONGLONG)rec_len;
  SetFilePointerEx(obj->File, next_pos, nullptr, FILE_BEGIN);

  PDH_RAW_LOG_RECORD_ *out = (PDH_RAW_LOG_RECORD_ *)record;
  out->dwStructureSize = needed;
  out->dwRecordType = obj->Type;
  out->dwItems = 1;
  memcpy(out->RawBytes, raw, rec_len);
  *size = needed;
  ReleaseSRWLockExclusive(&g_log_lock);
  return ERROR_SUCCESS;
}

static PDH_STATUS enum_log_sets(LPCWSTR source, LPWSTR list, LPDWORD size)
{
  if (!size) {
    return PDH_INVALID_ARGUMENT;
  }

  if (*size) {
    if (!list) {
      return PDH_INVALID_ARGUMENT;
    }

    *list = 0;
    list[*size - 1] = 0;
  }

  if (!source || !*source || wcslen(source) > 0x400) {
    return PDH_INVALID_ARGUMENT;
  }

  return PDH_INVALID_SQLDB;
}

PDH_STATUS WINAPI PdhEnumLogSetNamesW(LPCWSTR source, LPWSTR list, LPDWORD size)
{
  return enum_log_sets(source, list, size);
}

PDH_STATUS WINAPI PdhEnumLogSetNamesA(LPCSTR source, LPSTR list, LPDWORD size)
{
  WCHAR wide[1026];
  if (!source || PdhiWideOf(source, wide, 1026)) {
    return PDH_INVALID_ARGUMENT;
  }

  DWORD chars = 0;
  (void)list;
  return enum_log_sets(wide, nullptr, size ? &chars : nullptr);
}

PDH_STATUS WINAPI PdhSetDefaultRealTimeDataSource(DWORD source)
{
  if (source != 1 && source != 4) {
    return PDH_INVALID_ARGUMENT;
  }

  return ERROR_SUCCESS;
}

PDH_STATUS WINAPI PdhBindInputDataSourceW(PDH_HLOG *handle, LPCWSTR names)
{
  if (!handle) {
    return PDH_INVALID_ARGUMENT;
  }

  *handle = nullptr;
  if (!names) {
    return ERROR_SUCCESS;
  }

  if (!*names) {
    return PDH_INVALID_ARGUMENT;
  }

  if (is_sql_source(names)) {
    return PDH_INVALID_SQLDB;
  }

  DWORD type = 0;
  return PdhOpenLogW(
    names,
    PDH_LOG_READ_ACCESS | PDH_LOG_OPEN_EXISTING,
    &type,
    nullptr,
    0,
    nullptr,
    handle
  );
}

PDH_STATUS WINAPI PdhBindInputDataSourceA(PDH_HLOG *handle, LPCSTR names)
{
  WCHAR wide[1026];
  if (!handle) {
    return PDH_INVALID_ARGUMENT;
  }

  *handle = nullptr;
  if (!names) {
    return ERROR_SUCCESS;
  }

  if (PdhiWideOf(names, wide, 1026)) {
    return PDH_INVALID_ARGUMENT;
  }

  return PdhBindInputDataSourceW(handle, wide);
}

PDH_STATUS WINAPI PdhGetDataSourceTimeRangeH(
  PDH_HLOG log, LPDWORD count, PDH_TIME_INFO_ *range, LPDWORD size
) {
  if (!count || !range || !size) {
    return PDH_INVALID_ARGUMENT;
  }

  if (!log) {
    return PDH_DATA_SOURCE_IS_REAL_TIME;
  }

  AcquireSRWLockShared(&g_log_lock);
  PDH_LOG_OBJ *obj = find_log_locked(log);
  if (!obj) {
    ReleaseSRWLockShared(&g_log_lock);
    return PDH_INVALID_HANDLE;
  }

  if (*size < sizeof(PDH_TIME_INFO_)) {
    *size = sizeof(PDH_TIME_INFO_);
    ReleaseSRWLockShared(&g_log_lock);
    return PDH_MORE_DATA;
  }

  range->StartTime = obj->StartTime;
  range->EndTime = obj->EndTime;
  range->SampleCount = obj->SampleCount;
  *count = 1;
  *size = sizeof(PDH_TIME_INFO_);
  ReleaseSRWLockShared(&g_log_lock);
  return ERROR_SUCCESS;
}

PDH_STATUS WINAPI PdhGetDataSourceTimeRangeW(
  LPCWSTR source, LPDWORD count, PDH_TIME_INFO_ *range, LPDWORD size
) {
  if (!count || !range || !size) {
    return PDH_INVALID_ARGUMENT;
  }

  if (!source) {
    return PDH_DATA_SOURCE_IS_REAL_TIME;
  }

  if (!*source || wcslen(source) > 0x400) {
    return PDH_INVALID_ARGUMENT;
  }

  DWORD type = 0;
  PDH_HLOG log = nullptr;
  PDH_STATUS status = PdhOpenLogW(
    source,
    PDH_LOG_READ_ACCESS | PDH_LOG_OPEN_EXISTING,
    &type,
    nullptr,
    0,
    nullptr,
    &log
  );
  if (status != ERROR_SUCCESS) {
    return status;
  }

  status = PdhGetDataSourceTimeRangeH(log, count, range, size);
  PdhCloseLog(log, 0);
  return status;
}

PDH_STATUS WINAPI PdhGetDataSourceTimeRangeA(
  LPCSTR source, LPDWORD count, PDH_TIME_INFO_ *range, LPDWORD size
) {
  WCHAR wide[1026];
  if (!count || !range || !size) {
    return PDH_INVALID_ARGUMENT;
  }

  if (!source) {
    return PDH_DATA_SOURCE_IS_REAL_TIME;
  }

  if (PdhiWideOf(source, wide, 1026)) {
    return PDH_INVALID_ARGUMENT;
  }

  return PdhGetDataSourceTimeRangeW(wide, count, range, size);
}

PDH_STATUS WINAPI PdhWriteRelogSample(PDH_HLOG log, PVOID record, PVOID a3);

PDH_STATUS WINAPI PdhRelogW(PDH_HLOG log, PVOID relog_info)
{
  if (!relog_info) {
    return PDH_INVALID_ARGUMENT;
  }

  PDH_RELOG_INFO_W_ *info = (PDH_RELOG_INFO_W_ *)relog_info;
  if (!info->szOutputFile || !*info->szOutputFile) {
    return PDH_INVALID_ARGUMENT;
  }

  AcquireSRWLockShared(&g_log_lock);
  PDH_LOG_OBJ *src = find_log_locked(log);
  ReleaseSRWLockShared(&g_log_lock);
  if (!src) {
    return PDH_INVALID_HANDLE;
  }

  DWORD out_type = info->dwFileFormat ? info->dwFileFormat : src->Type;
  PDH_HLOG out_log = nullptr;
  PDH_STATUS status = PdhOpenLogW(
    info->szOutputFile,
    PDH_LOG_WRITE_ACCESS | PDH_LOG_CREATE_ALWAYS,
    &out_type,
    nullptr,
    0,
    nullptr,
    &out_log
  );
  if (status != ERROR_SUCCESS) {
    return status;
  }

  BYTE rec_buf[512];
  FILETIME zero_ft = {};
  for (;;) {
    DWORD rec_size = sizeof(rec_buf);
    PDH_STATUS r = PdhReadRawLogRecord(log, zero_ft, rec_buf, &rec_size);
    if (r == PDH_END_OF_LOG_FILE_ || r == PDH_NO_MORE_DATA_) {
      break;
    }

    if (r != ERROR_SUCCESS) {
      break;
    }

    PdhWriteRelogSample(out_log, rec_buf, nullptr);
  }

  PdhCloseLog(out_log, 0);
  return ERROR_SUCCESS;
}

PDH_STATUS WINAPI PdhAddRelogCounter(
  PDH_HLOG log,
  LPCWSTR path,
  ULONG_PTR a3,
  ULONG_PTR a4,
  ULONG_PTR a5,
  ULONG_PTR a6,
  ULONG_PTR a7
) {
  if (!path || !*path) {
    return PDH_INVALID_ARGUMENT;
  }

  AcquireSRWLockExclusive(&g_log_lock);
  PDH_LOG_OBJ *obj = find_log_locked(log);
  if (!obj) {
    ReleaseSRWLockExclusive(&g_log_lock);
    return PDH_INVALID_HANDLE;
  }

  PDH_RELOG_COUNTER *node = (PDH_RELOG_COUNTER *)LocalAlloc(
    LMEM_ZEROINIT, sizeof(PDH_RELOG_COUNTER)
  );
  if (!node) {
    ReleaseSRWLockExclusive(&g_log_lock);
    return PDH_MEMORY_ALLOCATION_FAILURE;
  }

  copy_wstr(node->Path, ARRAYSIZE(node->Path), path);
  node->Meta[0] = a3;
  node->Meta[1] = a4;
  node->Meta[2] = a5;
  node->Meta[3] = a6;
  node->Meta[4] = a7;
  node->Next = obj->RelogCounters;
  obj->RelogCounters = node;
  ReleaseSRWLockExclusive(&g_log_lock);
  return ERROR_SUCCESS;
}

PDH_STATUS WINAPI PdhResetRelogCounterValues(PDH_HLOG log)
{
  if (!log) {
    return PDH_INVALID_HANDLE;
  }

  AcquireSRWLockExclusive(&g_log_lock);
  PDH_LOG_OBJ *obj = find_log_locked(log);
  if (!obj) {
    ReleaseSRWLockExclusive(&g_log_lock);
    return PDH_INVALID_HANDLE;
  }

  for (PDH_RELOG_COUNTER *c = obj->RelogCounters; c; c = c->Next) {
    c->LastValue = 0;
    c->SampleCount = 0;
  }

  ReleaseSRWLockExclusive(&g_log_lock);
  return ERROR_SUCCESS;
}

PDH_STATUS WINAPI PdhWriteRelogSample(PDH_HLOG log, PVOID record, PVOID a3)
{
  (void)a3;
  if (!record) {
    return PDH_INVALID_ARGUMENT;
  }

  AcquireSRWLockExclusive(&g_log_lock);
  PDH_LOG_OBJ *obj = find_log_locked(log);
  if (!obj) {
    ReleaseSRWLockExclusive(&g_log_lock);
    return PDH_INVALID_HANDLE;
  }

  if (!(obj->Access & (PDH_LOG_WRITE_ACCESS | PDH_LOG_UPDATE_ACCESS))) {
    ReleaseSRWLockExclusive(&g_log_lock);
    return PDH_INVALID_ARGUMENT;
  }

  FILETIME ft = {};
  GetSystemTimeAsFileTime(&ft);
  LONGLONG stamp = ((LONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
  PDH_STATUS status = write_log_sample_line(obj, stamp, nullptr);
  ReleaseSRWLockExclusive(&g_log_lock);
  return status;
}

PDH_STATUS WINAPI PdhSetCounterValue(
  PDH_HCOUNTER counter, PVOID value, LPCWSTR instance
) {
  (void)counter;
  (void)instance;
  return value ? PDH_INVALID_HANDLE : PDH_INVALID_ARGUMENT;
}

static PDH_STATUS database(LPCWSTR source)
{
  if (!source || !*source || wcslen(source) > 0x400) {
    return PDH_INVALID_ARGUMENT;
  }

  return PDH_INVALID_SQLDB;
}

PDH_STATUS WINAPI PdhVerifySQLDBW(LPCWSTR source)
{
  return database(source);
}

PDH_STATUS WINAPI PdhVerifySQLDBA(LPCSTR source)
{
  WCHAR wide[1026];
  if (!source || PdhiWideOf(source, wide, 1026)) {
    return PDH_INVALID_ARGUMENT;
  }

  return database(wide);
}

PDH_STATUS WINAPI PdhCreateSQLTablesW(LPCWSTR source)
{
  return database(source);
}

PDH_STATUS WINAPI PdhCreateSQLTablesA(LPCSTR source)
{
  WCHAR wide[1026];
  if (!source || PdhiWideOf(source, wide, 1026)) {
    return PDH_INVALID_ARGUMENT;
  }

  return database(wide);
}

PDH_STATUS WINAPI PdhBrowseCountersW(PVOID config)
{
  if (!config) {
    return PDH_INVALID_ARGUMENT;
  }

  pdhui_ensure();
  if (g_ui_browse_w) {
    return g_ui_browse_w(config);
  }

  return PDH_NOT_IMPLEMENTED;
}

PDH_STATUS WINAPI PdhBrowseCountersA(PVOID config)
{
  if (!config) {
    return PDH_INVALID_ARGUMENT;
  }

  pdhui_ensure();
  if (g_ui_browse_a) {
    return g_ui_browse_a(config);
  }

  return PDH_NOT_IMPLEMENTED;
}

PDH_STATUS WINAPI PdhBrowseCountersHW(PVOID config)
{
  if (!config) {
    return PDH_INVALID_ARGUMENT;
  }

  pdhui_ensure();
  if (g_ui_browse_hw) {
    return g_ui_browse_hw(config);
  }

  return PDH_NOT_IMPLEMENTED;
}

PDH_STATUS WINAPI PdhBrowseCountersHA(PVOID config)
{
  if (!config) {
    return PDH_INVALID_ARGUMENT;
  }

  pdhui_ensure();
  if (g_ui_browse_ha) {
    return g_ui_browse_ha(config);
  }

  return PDH_NOT_IMPLEMENTED;
}

PDH_STATUS WINAPI PdhSelectDataSourceW(
  HWND owner, DWORD flags, LPWSTR source, LPDWORD size
) {
  if (!size || (*size > 0 && !source)) {
    return PDH_INVALID_ARGUMENT;
  }

  pdhui_ensure();
  if (g_ui_select_w) {
    return g_ui_select_w(owner, flags, source, size);
  }

  return PDH_NOT_IMPLEMENTED;
}

PDH_STATUS WINAPI PdhSelectDataSourceA(
  HWND owner, DWORD flags, LPSTR source, LPDWORD size
) {
  if (!size || (*size > 0 && !source)) {
    return PDH_INVALID_ARGUMENT;
  }

  pdhui_ensure();
  if (g_ui_select_a) {
    return g_ui_select_a(owner, flags, source, size);
  }

  return PDH_NOT_IMPLEMENTED;
}

PDH_STATUS WINAPI PdhVbOpenQuery(PDH_HQUERY *query)
{
  if (!query) {
    return PDH_INVALID_ARGUMENT;
  }

  PDH_HQUERY opened = nullptr;
  PDH_STATUS status = PdhOpenQueryW(nullptr, 0, &opened);
  *query = status ? nullptr : opened;
  return status;
}

PDH_STATUS WINAPI PdhVbAddCounter(
  PDH_HQUERY query, LPCSTR path, PDH_HCOUNTER *counter
) {
  if (!counter) {
    return PDH_INVALID_ARGUMENT;
  }

  PDH_HCOUNTER added = nullptr;
  PDH_STATUS status = PDH_INVALID_ARGUMENT;
  if (path) {
    status = PdhAddCounterA(query, path, 0, &added);
  }

  *counter = status ? nullptr : added;
  return status;
}

BOOL WINAPI PdhVbIsGoodStatus(LONG status)
{
  DWORD severity = (DWORD)status & 0xC0000000u;
  return status == 0 || severity == 0 || severity == 0x40000000u;
}

DWORD WINAPI PdhVbGetDoubleCounterValue(PDH_HCOUNTER counter, DWORD *status)
{
  DWORD type = 0;
  PDH_FMT_COUNTERVALUE value = {};
  DWORD result = (DWORD)PdhGetFormattedCounterValue(
    counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &type, &value
  );
  if (result == 0) {
    result = value.CStatus;
  }

  if (status) {
    *status = result;
  }

  return result;
}

PDH_STATUS WINAPI PdhVbGetLogFileSize(PDH_HLOG log, LONG *size)
{
  LONGLONG big = 0;
  if (!size) {
    return PDH_INVALID_ARGUMENT;
  }

  *size = 0;
  PDH_STATUS status = PdhGetLogFileSize(log, &big);
  if (status == 0) {
    if (big > 0x80000000LL) {
      return PDH_INSUFFICIENT_BUFFER;
    }

    *size = (LONG)(big & 0x7FFFFFFF);
  }

  return status;
}

PDH_STATUS WINAPI PdhVbOpenLog(
  LPCSTR file,
  DWORD access,
  LPDWORD type,
  PDH_HQUERY query,
  DWORD size,
  LPCSTR caption,
  PDH_HLOG *log
) {
  return PdhOpenLogA(file, access, type, query, size, caption, log);
}

PDH_STATUS WINAPI PdhVbUpdateLog(PDH_HLOG log, LPCSTR text)
{
  return PdhUpdateLogA(log, text);
}

PDH_STATUS WINAPI PdhVbGetCounterPathElements(
  LPCSTR path,
  LPSTR machine,
  LPSTR object,
  LPSTR instance,
  LPSTR parent,
  LPSTR counter,
  DWORD size
) {
  PDH_STATUS status = path ? ERROR_SUCCESS : PDH_INVALID_ARGUMENT;
  LPSTR buffers[5] = { machine, object, instance, parent, counter };
  for (int i = 0; i < 5; i++) {
    if (buffers[i] && size) {
      buffers[i][0] = 0;
      buffers[i][size - 1] = 0;
    }
    else if (!status) {
      status = PDH_INVALID_ARGUMENT;
    }
  }

  if (status) {
    return status;
  }

  BYTE storage[0x1000];
  DWORD room = sizeof(storage);
  PDH_PATH_ELEMENTS_A *elements = (PDH_PATH_ELEMENTS_A *)storage;
  status = PdhParseCounterPathA(path, elements, &room, 0);
  if (status) {
    return status;
  }

  LPCSTR texts[5] = {
    elements->szMachineName,
    elements->szObjectName,
    elements->szInstanceName,
    elements->szParentInstance,
    elements->szCounterName,
  };
  for (int i = 0; i < 5; i++) {
    if (!texts[i]) {
      continue;
    }

    SIZE_T length = strlen(texts[i]);
    if (length + 1 > size) {
      status = PDH_INSUFFICIENT_BUFFER;
    }
    else {
      memcpy(buffers[i], texts[i], length + 1);
    }
  }

  return status;
}

DWORD WINAPI PdhVbGetOneCounterPath(
  LPSTR path, DWORD size, DWORD detail, LPSTR caption
) {
  if (!size || !path) {
    return 0;
  }

  *path = 0;
  path[size - 1] = 0;

  PDH_BROWSE_DLG_CONFIG_A_ cfg = {};
  cfg.Flags = 0x00000010u;
  cfg.szReturnPathBuffer = path;
  cfg.cchReturnPathLength = size;
  cfg.dwDefaultDetailLevel = detail ? detail : PERF_DETAIL_WIZARD;
  cfg.szDialogBoxCaption = caption;
  if (PdhBrowseCountersA(&cfg) != ERROR_SUCCESS) {
    *path = 0;
    return 0;
  }

  return (DWORD)strlen(path);
}

PDH_STATUS WINAPI PdhVbCreateCounterPathList(DWORD flags, LPSTR caption)
{
  DWORD cap = 4096;
  LPSTR buf = (LPSTR)LocalAlloc(LMEM_ZEROINIT, cap);
  if (!buf) {
    return PDH_MEMORY_ALLOCATION_FAILURE;
  }

  PDH_BROWSE_DLG_CONFIG_A_ cfg = {};
  cfg.Flags = flags;
  cfg.szReturnPathBuffer = buf;
  cfg.cchReturnPathLength = cap;
  cfg.dwDefaultDetailLevel = PERF_DETAIL_WIZARD;
  cfg.szDialogBoxCaption = caption;

  PDH_STATUS status = PdhBrowseCountersA(&cfg);
  if (status != ERROR_SUCCESS) {
    LocalFree(buf);
    return status;
  }

  AcquireSRWLockExclusive(&g_vb_lock);
  if (g_vb_paths) {
    LocalFree(g_vb_paths);
  }

  g_vb_paths = buf;
  g_vb_paths_len = cap;
  ReleaseSRWLockExclusive(&g_vb_lock);
  return ERROR_SUCCESS;
}

DWORD WINAPI PdhVbGetCounterPathFromList(LONG index, LPSTR path, DWORD size)
{
  if (path && size) {
    *path = 0;
    path[size - 1] = 0;
  }

  if (index <= 0 || !path || !size) {
    return 0;
  }

  AcquireSRWLockShared(&g_vb_lock);
  DWORD copied = 0;
  if (g_vb_paths && g_vb_paths_len > 0) {
    LPCSTR cur = g_vb_paths;
    LPCSTR end = g_vb_paths + g_vb_paths_len;
    LONG n = 1;
    while (cur < end && *cur) {
      SIZE_T len = strlen(cur);
      if (n == index) {
        SIZE_T take = len < (SIZE_T)(size - 1) ? len : (SIZE_T)(size - 1);
        memcpy(path, cur, take);
        path[take] = '\0';
        copied = (DWORD)take;
        break;
      }

      cur += len + 1;
      n++;
    }
  }

  ReleaseSRWLockShared(&g_vb_lock);
  return copied;
}
