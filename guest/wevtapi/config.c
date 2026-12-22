/*
 * the configuration of the channels and the calls that take or give a channel, a publisher or a log file. The classic
 * channels exist and hold no event, no publisher is registered, and what the event log service would do is refused
 * the way a call to a service that is not running is.
 */
#include "wevtapi_private.h"

#define ERROR_EVT_CHANNEL_NOT_FOUND_ 15007L
#define OBJ_EVENT ((KIND)100)
#define OBJ_PUB_META ((KIND)101)
#define OBJ_EVT_META_ENUM ((KIND)102)
#define OBJ_EVT_META ((KIND)103)
#define OBJ_OBJ_ARRAY ((KIND)104)

extern BOOL EvtGetBootEventInfo(EVT_HANDLE event, LPCWSTR *channel,
                                LPCWSTR *provider, LPCWSTR *provider_guid,
                                DWORD *event_id, BYTE *level, WORD *task,
                                ULONGLONG *record_id, WCHAR *data_buf,
                                DWORD data_cap);
extern BOOL EvtRenderEventXmlHandle(EVT_HANDLE event, DWORD size, PVOID buffer,
                                    PDWORD used, PDWORD count);
extern int EvtFindPublisher(LPCWSTR name);
extern LPCWSTR EvtPublisherGuid(int index);
extern BOOL EvtParseGuid(LPCWSTR text, GUID *out);
extern UINT EvtBootEventCount(void);
extern BOOL EvtGetBootEventByIndex(UINT idx, LPCWSTR *channel,
                                   LPCWSTR *provider, DWORD *event_id,
                                   BYTE *level, WORD *task);

enum { VT_NULL = 0, VT_STRING = 1, VT_UINT32 = 8, VT_UINT64 = 10, VT_BOOLEAN = 13, VT_GUID = 15, VT_ARRAY = 128 };

/* the properties of a channel in the order of EVT_CHANNEL_CONFIG_PROPERTY_ID. */
enum {
    CFG_ENABLED, CFG_ISOLATION, CFG_TYPE, CFG_OWNING_PUBLISHER, CFG_CLASSIC, CFG_ACCESS, CFG_RETENTION,
    CFG_AUTO_BACKUP, CFG_MAX_SIZE, CFG_LOG_FILE_PATH, CFG_LEVEL, CFG_KEYWORDS, CFG_CONTROL_GUID, CFG_BUFFER_SIZE,
    CFG_MIN_BUFFERS, CFG_MAX_BUFFERS, CFG_LATENCY, CFG_CLOCK_TYPE, CFG_SID_TYPE, CFG_PUBLISHER_LIST, CFG_FILE_MAX,
    CFG_COUNT
};

#define TEXT_MAX 512

typedef struct {
    BYTE set;
    DWORD type;
    ULONGLONG value;
    GUID guid;
    WCHAR text[TEXT_MAX];
} PROPERTY;

typedef struct {
    PROPERTY properties[CFG_COUNT];
} CONFIG;

/* ------------------------------------------------------------------ enumerations */

static BOOL string_check(DWORD size, LPWSTR buffer, PDWORD used)
{
    if (!used || (size && !buffer)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return TRUE;
}

EVT_HANDLE WINAPI EvtOpenChannelEnum(EVT_HANDLE session, DWORD flags)
{
  if (flags) {
    return EvtFailHandle(ERROR_INVALID_PARAMETER);
  }
  DWORD error = EvtCheckSession(session);
  if (error) {
    return EvtFailHandle(error);
  }
  EvtEnsureLogsDir();
  return EvtCreateObject(OBJ_CHANNEL_ENUM, FALSE);
}

BOOL WINAPI EvtNextChannelPath(
  EVT_HANDLE enumerator, DWORD size, LPWSTR buffer, PDWORD used)
{
  if (!string_check(size, buffer, used)) {
    return FALSE;
  }
  OBJECT *object = EvtLookupObject(enumerator, OBJ_CHANNEL_ENUM);
  if (!object) {
    return EvtFail(ERROR_INVALID_HANDLE);
  }
  if (object->index >= g_evt_channel_count) {
    return EvtFail(ERROR_NO_MORE_ITEMS);
  }
  LPCWSTR name = g_evt_channels[object->index];
  DWORD needed = (DWORD)wcslen(name) + 1;
  *used = needed;
  if (size < needed) {
    return EvtFail(ERROR_INSUFFICIENT_BUFFER);
  }
  memcpy(buffer, name, needed * sizeof(WCHAR));
  object->index++;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

EVT_HANDLE WINAPI EvtOpenPublisherEnum(EVT_HANDLE session, DWORD flags)
{
  if (flags) {
    return EvtFailHandle(ERROR_INVALID_PARAMETER);
  }
  DWORD error = EvtCheckSession(session);
  if (error) {
    return EvtFailHandle(error);
  }
  EvtEnsureLogsDir();
  return EvtCreateObject(OBJ_PUBLISHER_ENUM, FALSE);
}

BOOL WINAPI EvtNextPublisherId(
  EVT_HANDLE enumerator, DWORD size, LPWSTR buffer, PDWORD used)
{
  if (!string_check(size, buffer, used)) {
    return FALSE;
  }
  OBJECT *object = EvtLookupObject(enumerator, OBJ_PUBLISHER_ENUM);
  if (!object) {
    return EvtFail(ERROR_INVALID_HANDLE);
  }
  if (object->index >= g_evt_publisher_count) {
    return EvtFail(ERROR_NO_MORE_ITEMS);
  }
  LPCWSTR name = g_evt_publishers[object->index];
  DWORD needed = (DWORD)wcslen(name) + 1;
  *used = needed;
  if (size < needed) {
    return EvtFail(ERROR_INSUFFICIENT_BUFFER);
  }
  memcpy(buffer, name, needed * sizeof(WCHAR));
  object->index++;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

/* ------------------------------------------------------------------ channel configuration */

static const LPCWSTR g_application_access =
    L"O:BAG:SYD:(A;;0xf0007;;;SY)(A;;0x7;;;BA)(A;;0x7;;;SO)(A;;0x3;;;IU)(A;;0x3;;;SU)(A;;0x3;;;S-1-5-3)"
    L"(A;;0x3;;;S-1-5-33)(A;;0x1;;;S-1-5-32-573)";
static const LPCWSTR g_system_access =
    L"O:BAG:SYD:(A;;0xf0007;;;SY)(A;;0x7;;;BA)(A;;0x3;;;BO)(A;;0x5;;;SO)(A;;0x1;;;IU)(A;;0x3;;;SU)(A;;0x1;;;S-1-5-3)"
    L"(A;;0x2;;;S-1-5-33)(A;;0x1;;;S-1-5-32-573)";
static const LPCWSTR g_security_access = L"O:BAG:SYD:(A;;0xf0005;;;SY)(A;;0x5;;;BA)(A;;0x1;;;S-1-5-32-573)";

static void format_log_file_path(LPCWSTR channel, WCHAR *out, DWORD cap)
{
  static const WCHAR prefix[] = L"%SystemRoot%\\System32\\Winevt\\Logs\\";
  DWORD pos = 0;
  for (LPCWSTR p = prefix; *p && pos + 1 < cap; p++) {
    out[pos++] = *p;
  }
  for (LPCWSTR p = channel; *p && pos + 3 < cap; p++) {
    if (*p == L'/') {
      out[pos++] = L'%';
      out[pos++] = L'4';
    }
    else {
      out[pos++] = *p;
    }
  }
  static const WCHAR suffix[] = L".evtx";
  for (LPCWSTR p = suffix; *p && pos + 1 < cap; p++) {
    out[pos++] = *p;
  }
  out[pos] = 0;
}

static BOOL channel_is_admin(int channel, LPCWSTR name)
{
  if (channel <= 1 || channel == 3 || channel == 5 || channel == 6) {
    return TRUE;
  }
  LPCWSTR slash = wcschr(name, L'/');
  return slash && !_wcsicmp(slash + 1, L"Admin");
}

static void default_property(int channel, DWORD id, PROPERTY *out)
{
  LPCWSTR name = g_evt_channels[channel];
  LPCWSTR slash = wcschr(name, L'/');
  BOOL classic = !slash && channel != 2 && channel != 4;
  memset(out, 0, sizeof(*out));
  out->type = VT_UINT32;
  switch (id) {
    case CFG_ENABLED:
      out->type = VT_BOOLEAN;
      out->value = 1;
      break;
    case CFG_ISOLATION:
      if (channel == 3) {
        out->value = 2;
      }
      else if (channel == 1 ||
               !_wcsnicmp(name, L"Microsoft-Windows-Kernel-", 25) ||
               !_wcsnicmp(name, L"Microsoft-Windows-CodeIntegrity/", 32) ||
               !_wcsnicmp(name, L"Microsoft-Windows-DeviceGuard/", 30) ||
               !_wcsnicmp(name, L"Microsoft-Windows-Ntfs/", 23) ||
               !_wcsnicmp(name, L"Microsoft-Windows-TPM-WMI/", 26)) {
        out->value = 1;
      }
      else {
        out->value = 0;
      }
      break;
    case CFG_TYPE:
      out->value = channel_is_admin(channel, name) ? 0 : 1;
      break;
    case CFG_OWNING_PUBLISHER:
      out->type = VT_STRING;
      if (slash) {
        DWORD len = (DWORD)(slash - name);
        if (len >= TEXT_MAX) {
          len = TEXT_MAX - 1;
        }
        memcpy(out->text, name, len * sizeof(WCHAR));
        out->text[len] = 0;
      }
      break;
    case CFG_CLASSIC:
      out->type = VT_BOOLEAN;
      out->value = classic ? 1 : 0;
      break;
    case CFG_ACCESS:
      out->type = VT_STRING;
      if (channel == 3) {
        wcscpy(out->text, g_security_access);
      }
      else if (channel == 1 || slash) {
        wcscpy(out->text, g_system_access);
      }
      else {
        wcscpy(out->text, g_application_access);
      }
      break;
    case CFG_RETENTION:
    case CFG_AUTO_BACKUP:
      out->type = VT_BOOLEAN;
      break;
    case CFG_MAX_SIZE:
      out->type = VT_UINT64;
      out->value = (channel == 2 || slash) ? 1052672 : 20971520;
      break;
    case CFG_LOG_FILE_PATH:
      out->type = VT_STRING;
      format_log_file_path(name, out->text, TEXT_MAX);
      break;
    case CFG_KEYWORDS:
      out->type = VT_UINT64;
      break;
    case CFG_CONTROL_GUID:
      out->type = VT_GUID;
      break;
    case CFG_PUBLISHER_LIST:
      out->type = VT_STRING | VT_ARRAY;
      break;
    case CFG_FILE_MAX:
      out->value = 1;
      break;
  }
}

static void load_saved_config(int channel, CONFIG *config)
{
  WCHAR key_path[384] = {};
  _snwprintf(key_path, RTL_NUMBER_OF(key_path) - 1,
             L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\WINEVT\\Channels\\%ls",
             g_evt_channels[channel]);
  HKEY key;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key_path, 0, KEY_QUERY_VALUE, &key) !=
      ERROR_SUCCESS)
    return;
  DWORD type = 0, dw = 0, sz = sizeof(dw);
  if (RegQueryValueExW(key, L"Enabled", nullptr, &type, (LPBYTE)&dw, &sz) ==
      ERROR_SUCCESS && type == REG_DWORD) {
    config->properties[CFG_ENABLED].set = 1;
    config->properties[CFG_ENABLED].type = VT_BOOLEAN;
    config->properties[CFG_ENABLED].value = dw != 0;
  }
  ULONGLONG qw = 0;
  sz = sizeof(qw);
  if (RegQueryValueExW(key, L"MaxSize", nullptr, &type, (LPBYTE)&qw, &sz) ==
      ERROR_SUCCESS && (type == REG_QWORD || type == REG_DWORD)) {
    config->properties[CFG_MAX_SIZE].set = 1;
    config->properties[CFG_MAX_SIZE].type = VT_UINT64;
    config->properties[CFG_MAX_SIZE].value = type == REG_DWORD ? (DWORD)qw : qw;
  }
  WCHAR buf[TEXT_MAX] = {};
  sz = sizeof(buf) - sizeof(WCHAR);
  if (RegQueryValueExW(key, L"ChannelAccess", nullptr, &type, (LPBYTE)buf,
                       &sz) == ERROR_SUCCESS && type == REG_SZ && buf[0]) {
    config->properties[CFG_ACCESS].set = 1;
    config->properties[CFG_ACCESS].type = VT_STRING;
    wcscpy(config->properties[CFG_ACCESS].text, buf);
  }
  sz = sizeof(buf) - sizeof(WCHAR);
  if (RegQueryValueExW(key, L"LogFilePath", nullptr, &type, (LPBYTE)buf,
                       &sz) == ERROR_SUCCESS && type == REG_SZ && buf[0]) {
    config->properties[CFG_LOG_FILE_PATH].set = 1;
    config->properties[CFG_LOG_FILE_PATH].type = VT_STRING;
    wcscpy(config->properties[CFG_LOG_FILE_PATH].text, buf);
  }
  RegCloseKey(key);
}

EVT_HANDLE WINAPI EvtOpenChannelConfig(EVT_HANDLE session, LPCWSTR path, DWORD flags)
{
    if (flags || !path)
        return EvtFailHandle(ERROR_INVALID_PARAMETER);
    DWORD error = EvtCheckSession(session);
    if (error)
        return EvtFailHandle(error);
    EvtEnsureLogsDir();
    int channel = EvtFindChannel(path);
    if (channel < 0)
        return EvtFailHandle(ERROR_EVT_CHANNEL_NOT_FOUND_);
    CONFIG *config = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*config));
    if (!config)
        return EvtFailHandle(ERROR_OUTOFMEMORY);
    load_saved_config(channel, config);
    EVT_HANDLE handle = EvtCreateObject(OBJ_CHANNEL_CONFIG, FALSE);
    if (!handle) {
        HeapFree(GetProcessHeap(), 0, config);
        return nullptr;
    }
    OBJECT *object = EvtLookupObject(handle, OBJ_CHANNEL_CONFIG);
    object->channel = channel;
    object->data = config;
    SetLastError(ERROR_SUCCESS);
    return handle;
}

/* a value in the buffer behind the variant, which is how the strings and arrays come back. */
static BOOL put_variant(DWORD type, DWORD count, ULONGLONG value, const void *extra, DWORD extra_size, DWORD size,
                        EVT_VARIANT *out, PDWORD used)
{
    DWORD needed = sizeof(EVT_VARIANT) + extra_size;
    *used = needed;
    if (size < needed || !out)
        return EvtFail(ERROR_INSUFFICIENT_BUFFER);
    memset(out, 0, sizeof(*out));
    out->Type = type;
    out->Count = count;
    if (extra_size) {
        memcpy(out + 1, extra, extra_size);
        out->Pointer = out + 1;
    } else {
        out->UInt64Val = value;
    }
    SetLastError(ERROR_SUCCESS);
    return TRUE;
}

BOOL WINAPI EvtGetChannelConfigProperty(EVT_HANDLE config_handle, DWORD id, DWORD flags, DWORD size, EVT_VARIANT *value,
                                        PDWORD used)
{
    if (flags || !used || (size && !value))
        return EvtFail(ERROR_INVALID_PARAMETER);
    OBJECT *object = EvtLookupObject(config_handle, OBJ_CHANNEL_CONFIG);
    if (!object)
        return EvtFail(ERROR_INVALID_HANDLE);
    if (id >= CFG_COUNT)
        return EvtFail(ERROR_INVALID_PARAMETER);
    CONFIG *config = object->data;
    PROPERTY fallback;
    PROPERTY *property = &config->properties[id];
    if (!property->set) {
        default_property(object->channel, id, &fallback);
        property = &fallback;
    }
    switch (property->type) {
    case VT_NULL:
        return put_variant(VT_NULL, 0, 0, nullptr, 0, size, value, used);
    case VT_STRING:
        return put_variant(VT_STRING, 0, 0, property->text, (DWORD)(wcslen(property->text) + 1) * sizeof(WCHAR), size,
                           value, used);
    case VT_GUID:
        return put_variant(VT_GUID, 0, 0, &property->guid, sizeof(GUID), size, value, used);
    case VT_STRING | VT_ARRAY:
        return put_variant(VT_STRING | VT_ARRAY, 0, 0, nullptr, 0, size, value, used);
    case VT_BOOLEAN:
        return put_variant(VT_BOOLEAN, 0, property->value != 0, nullptr, 0, size, value, used);
    default:
        return put_variant(property->type, 0, property->value, nullptr, 0, size, value, used);
    }
}

BOOL WINAPI EvtSetChannelConfigProperty(EVT_HANDLE config_handle, DWORD id, DWORD flags, EVT_VARIANT *value)
{
    if (flags || !value)
        return EvtFail(ERROR_INVALID_PARAMETER);
    OBJECT *object = EvtLookupObject(config_handle, OBJ_CHANNEL_CONFIG);
    if (!object)
        return EvtFail(ERROR_INVALID_HANDLE);
    if (id == CFG_PUBLISHER_LIST)
        return EvtFail(ERROR_INVALID_OPERATION);
    if (id >= CFG_COUNT)
        return EvtFail(ERROR_INVALID_PARAMETER);
    PROPERTY next;
    memset(&next, 0, sizeof(next));
    next.set = 1;
    next.type = value->Type;
    switch (value->Type) {
    case VT_NULL:
        break;
    case VT_STRING:
        if (!value->Pointer || wcslen(value->Pointer) >= TEXT_MAX)
            return EvtFail(ERROR_INVALID_PARAMETER);
        wcscpy(next.text, value->Pointer);
        break;
    case VT_UINT32:
        next.value = value->UInt32Val;
        break;
    case VT_UINT64:
        next.value = value->UInt64Val;
        break;
    case VT_BOOLEAN:
        next.value = value->BooleanVal != 0;
        break;
    case VT_GUID:
        if (!value->Pointer)
            return EvtFail(ERROR_INVALID_PARAMETER);
        next.guid = *(GUID *)value->Pointer;
        break;
    default:
        return EvtFail(ERROR_INVALID_PARAMETER);
    }
    ((CONFIG *)object->data)->properties[id] = next;
    SetLastError(ERROR_SUCCESS);
    return TRUE;
}

BOOL WINAPI EvtSaveChannelConfig(EVT_HANDLE config_handle, DWORD flags)
{
  if (flags)
    return EvtFail(ERROR_INVALID_PARAMETER);
  OBJECT *object = EvtLookupObject(config_handle, OBJ_CHANNEL_CONFIG);
  if (!object || !object->data)
    return EvtFail(ERROR_INVALID_HANDLE);
  if (object->channel < 0 || (UINT)object->channel >= g_evt_channel_count)
    return EvtFail(ERROR_EVT_CHANNEL_NOT_FOUND_);

  const CONFIG *config = (const CONFIG *)object->data;
  WCHAR key_path[384] = {};
  _snwprintf(key_path, RTL_NUMBER_OF(key_path) - 1,
             L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\WINEVT\\Channels\\%ls",
             g_evt_channels[object->channel]);
  HKEY key;
  LONG err = RegCreateKeyExW(HKEY_LOCAL_MACHINE, key_path, 0, nullptr, 0,
                             KEY_SET_VALUE, nullptr, &key, nullptr);
  if (err != ERROR_SUCCESS)
    return EvtFail((DWORD)err);

  if (config->properties[CFG_ENABLED].set) {
    DWORD val = config->properties[CFG_ENABLED].value ? 1u : 0u;
    RegSetValueExW(key, L"Enabled", 0, REG_DWORD, (const BYTE *)&val,
                   sizeof(val));
  }
  if (config->properties[CFG_MAX_SIZE].set) {
    ULONGLONG val = config->properties[CFG_MAX_SIZE].value;
    RegSetValueExW(key, L"MaxSize", 0, REG_QWORD, (const BYTE *)&val,
                   sizeof(val));
  }
  if (config->properties[CFG_ACCESS].set &&
      config->properties[CFG_ACCESS].type == VT_STRING) {
    LPCWSTR s = config->properties[CFG_ACCESS].text;
    RegSetValueExW(key, L"ChannelAccess", 0, REG_SZ, (const BYTE *)s,
                   (DWORD)((wcslen(s) + 1) * sizeof(WCHAR)));
  }
  if (config->properties[CFG_LOG_FILE_PATH].set &&
      config->properties[CFG_LOG_FILE_PATH].type == VT_STRING) {
    LPCWSTR s = config->properties[CFG_LOG_FILE_PATH].text;
    RegSetValueExW(key, L"LogFilePath", 0, REG_SZ, (const BYTE *)s,
                   (DWORD)((wcslen(s) + 1) * sizeof(WCHAR)));
  }
  RegCloseKey(key);
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

/* ------------------------------------------------------------------ queries */

BOOL WINAPI EvtGetQueryInfo(EVT_HANDLE query, DWORD property, DWORD size, EVT_VARIANT *value, PDWORD used)
{
    if ((size && !value) || !used)
        return EvtFail(ERROR_INVALID_PARAMETER);
    OBJECT *object = EvtLookupObject(query, OBJ_RESULTS);
    if (!object)
        object = EvtLookupObject(query, OBJ_SUBSCRIPTION);
    if (!object)
        return EvtFail(ERROR_INVALID_HANDLE);
    if (property > 1)
        return EvtFail(ERROR_INVALID_PARAMETER);
    DWORD count = object->path ? 1 : 0;
    if (property == 1) {
        DWORD status = 0;
        return put_variant(VT_UINT32 | VT_ARRAY, count, 0, &status, count * sizeof(DWORD), size, value, used);
    }
    /* the pointers to the names come first, then the names. */
    DWORD length = object->path ? (DWORD)(wcslen(object->path) + 1) * sizeof(WCHAR) : 0;
    DWORD needed = sizeof(EVT_VARIANT) + count * sizeof(LPWSTR) + length;
    *used = needed;
    if (size < needed || !value)
        return EvtFail(ERROR_INSUFFICIENT_BUFFER);
    memset(value, 0, sizeof(*value));
    value->Type = VT_STRING | VT_ARRAY;
    value->Count = count;
    if (count) {
        LPWSTR *names = (LPWSTR *)(value + 1);
        WCHAR *text = (WCHAR *)(names + 1);
        memcpy(text, object->path, length);
        names[0] = text;
        value->Pointer = names;
    }
    SetLastError(ERROR_SUCCESS);
    return TRUE;
}

BOOL WINAPI EvtGetEventInfo(EVT_HANDLE event, DWORD property, DWORD size,
                            EVT_VARIANT *value, PDWORD used)
{
  if ((size && !value) || !used)
    return EvtFail(ERROR_INVALID_PARAMETER);
  LPCWSTR channel = nullptr;
  if (!EvtGetBootEventInfo(event, &channel, nullptr, nullptr, nullptr,
                           nullptr, nullptr, nullptr, nullptr, 0))
    return EvtFail(ERROR_INVALID_HANDLE);
  if (property == 0) {
    DWORD qid = 0;
    return put_variant(VT_UINT32 | VT_ARRAY, 1, 0, &qid, sizeof(qid), size,
                       value, used);
  }
  if (property == 1) {
    LPCWSTR ch = channel ? channel : L"";
    return put_variant(VT_STRING, 0, 0, ch,
                       (DWORD)((wcslen(ch) + 1) * sizeof(WCHAR)), size, value,
                       used);
  }
  return EvtFail(ERROR_INVALID_PARAMETER);
}

/* ------------------------------------------------------------------ publishers */

typedef struct {
  int pub_index;
  DWORD locale;
  GUID guid;
} PUB_META;

typedef struct {
  int pub_index;
  UINT pos;
} EVT_META_ENUM;

typedef struct {
  DWORD event_id;
  BYTE level;
  WORD task;
  WCHAR channel[128];
} EVT_META;

typedef struct {
  DWORD count;
} OBJ_ARRAY;

EVT_HANDLE WINAPI EvtOpenPublisherMetadata(EVT_HANDLE session,
                                           LPCWSTR publisher,
                                           LPCWSTR log_file, DWORD locale,
                                           DWORD flags)
{
  if (flags)
    return EvtFailHandle(ERROR_INVALID_PARAMETER);
  DWORD error = EvtCheckSession(session);
  if (error)
    return EvtFailHandle(error);
  if (log_file && GetFileAttributesW(log_file) == INVALID_FILE_ATTRIBUTES)
    return EvtFailHandle(GetLastError());
  if (!publisher)
    return EvtFailHandle(ERROR_INVALID_PARAMETER);

  int idx = EvtFindPublisher(publisher);
  if (idx < 0)
    return EvtFailHandle(ERROR_FILE_NOT_FOUND);

  PUB_META *pm = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*pm));
  if (!pm)
    return EvtFailHandle(ERROR_OUTOFMEMORY);
  pm->pub_index = idx;
  pm->locale = locale;
  EvtParseGuid(EvtPublisherGuid(idx), &pm->guid);

  EVT_HANDLE handle = EvtCreateObject(OBJ_PUB_META, FALSE);
  if (!handle) {
    HeapFree(GetProcessHeap(), 0, pm);
    return nullptr;
  }
  OBJECT *obj = EvtLookupObject(handle, OBJ_PUB_META);
  if (obj)
    obj->data = pm;
  SetLastError(ERROR_SUCCESS);
  return handle;
}

BOOL WINAPI EvtGetPublisherMetadataProperty(EVT_HANDLE publisher,
                                            DWORD property, DWORD flags,
                                            DWORD size, EVT_VARIANT *value,
                                            PDWORD used)
{
  if (flags || (size && !value) || !used)
    return EvtFail(ERROR_INVALID_PARAMETER);
  OBJECT *obj = EvtLookupObject(publisher, OBJ_PUB_META);
  if (!obj || !obj->data)
    return EvtFail(ERROR_INVALID_HANDLE);

  const PUB_META *pm = (const PUB_META *)obj->data;
  static const WCHAR res_path[] = L"%SystemRoot%\\System32\\wevtsvc.dll";
  static const WCHAR help_link[] = L"https://go.microsoft.com/fwlink/events.asp";

  switch (property) {
    case 0:
      return put_variant(VT_GUID, 0, 0, &pm->guid, sizeof(GUID), size, value,
                         used);
    case 1:
    case 3:
      return put_variant(VT_STRING, 0, 0, res_path, sizeof(res_path), size,
                         value, used);
    case 2:
      return put_variant(VT_NULL, 0, 0, nullptr, 0, size, value, used);
    case 4:
      return put_variant(VT_STRING, 0, 0, help_link, sizeof(help_link), size,
                         value, used);
    case 5:
      return put_variant(VT_UINT32, 0, 0xFFFFFFFFull, nullptr, 0, size, value,
                         used);
    case 6:
    case 11:
    case 15:
    case 20:
    case 24: {
      OBJ_ARRAY *arr = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                 sizeof(*arr));
      if (!arr)
        return EvtFail(ERROR_OUTOFMEMORY);
      EVT_HANDLE ah = EvtCreateObject(OBJ_OBJ_ARRAY, FALSE);
      if (!ah) {
        HeapFree(GetProcessHeap(), 0, arr);
        return FALSE;
      }
      OBJECT *ao = EvtLookupObject(ah, OBJ_OBJ_ARRAY);
      if (ao)
        ao->data = arr;
      if (!put_variant(32, 0, (ULONGLONG)(ULONG_PTR)ah, nullptr, 0, size,
                       value, used)) {
        EvtClose(ah);
        return FALSE;
      }
      return TRUE;
    }
    default:
      return put_variant(VT_NULL, 0, 0, nullptr, 0, size, value, used);
  }
}

EVT_HANDLE WINAPI EvtOpenEventMetadataEnum(EVT_HANDLE publisher, DWORD flags)
{
  if (flags)
    return EvtFailHandle(ERROR_INVALID_PARAMETER);
  OBJECT *obj = EvtLookupObject(publisher, OBJ_PUB_META);
  if (!obj || !obj->data)
    return EvtFailHandle(ERROR_INVALID_HANDLE);
  const PUB_META *pm = (const PUB_META *)obj->data;
  EVT_META_ENUM *en = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                sizeof(*en));
  if (!en)
    return EvtFailHandle(ERROR_OUTOFMEMORY);
  en->pub_index = pm->pub_index;
  en->pos = 0;

  EVT_HANDLE handle = EvtCreateObject(OBJ_EVT_META_ENUM, FALSE);
  if (!handle) {
    HeapFree(GetProcessHeap(), 0, en);
    return nullptr;
  }
  OBJECT *eo = EvtLookupObject(handle, OBJ_EVT_META_ENUM);
  if (eo)
    eo->data = en;
  SetLastError(ERROR_SUCCESS);
  return handle;
}

EVT_HANDLE WINAPI EvtNextEventMetadata(EVT_HANDLE enumerator, DWORD flags)
{
  if (flags)
    return EvtFailHandle(ERROR_INVALID_PARAMETER);
  OBJECT *obj = EvtLookupObject(enumerator, OBJ_EVT_META_ENUM);
  if (!obj || !obj->data)
    return EvtFailHandle(ERROR_INVALID_HANDLE);
  EVT_META_ENUM *en = (EVT_META_ENUM *)obj->data;
  LPCWSTR pub_name = g_evt_publishers[en->pub_index];
  UINT total = EvtBootEventCount();
  while (en->pos < total) {
    UINT idx = en->pos++;
    LPCWSTR ch = nullptr, prov = nullptr;
    DWORD eid = 0;
    BYTE lvl = 0;
    WORD task = 0;
    if (!EvtGetBootEventByIndex(idx, &ch, &prov, &eid, &lvl, &task))
      continue;
    if (_wcsicmp(prov, pub_name) != 0)
      continue;
    EVT_META *em = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*em));
    if (!em)
      return EvtFailHandle(ERROR_OUTOFMEMORY);
    em->event_id = eid;
    em->level = lvl;
    em->task = task;
    if (ch) {
      SIZE_T len = wcslen(ch);
      if (len >= RTL_NUMBER_OF(em->channel))
        len = RTL_NUMBER_OF(em->channel) - 1;
      memcpy(em->channel, ch, len * sizeof(WCHAR));
    }
    EVT_HANDLE h = EvtCreateObject(OBJ_EVT_META, FALSE);
    if (!h) {
      HeapFree(GetProcessHeap(), 0, em);
      return nullptr;
    }
    OBJECT *mo = EvtLookupObject(h, OBJ_EVT_META);
    if (mo)
      mo->data = em;
    SetLastError(ERROR_SUCCESS);
    return h;
  }
  return EvtFailHandle(ERROR_NO_MORE_ITEMS);
}

BOOL WINAPI EvtGetEventMetadataProperty(EVT_HANDLE event_metadata,
                                        DWORD property, DWORD flags,
                                        DWORD size, EVT_VARIANT *value,
                                        PDWORD used)
{
  if (flags || (size && !value) || !used)
    return EvtFail(ERROR_INVALID_PARAMETER);
  OBJECT *obj = EvtLookupObject(event_metadata, OBJ_EVT_META);
  if (!obj || !obj->data)
    return EvtFail(ERROR_INVALID_HANDLE);
  const EVT_META *em = (const EVT_META *)obj->data;
  switch (property) {
    case 0:
      return put_variant(VT_UINT32, 0, em->event_id, nullptr, 0, size, value,
                         used);
    case 1:
      return put_variant(VT_UINT32, 0, 0, nullptr, 0, size, value, used);
    case 2:
      return put_variant(VT_UINT32, 0, 0, nullptr, 0, size, value, used);
    case 3:
      return put_variant(VT_UINT32, 0, em->level, nullptr, 0, size, value,
                         used);
    case 4:
      return put_variant(VT_UINT32, 0, 0, nullptr, 0, size, value, used);
    case 5:
      return put_variant(VT_UINT32, 0, em->task, nullptr, 0, size, value, used);
    case 6:
      return put_variant(VT_UINT64, 0, 0x8000000000000000ull, nullptr, 0, size,
                         value, used);
    case 7:
      return put_variant(VT_UINT32, 0, em->event_id, nullptr, 0, size, value,
                         used);
    case 8: {
      static const WCHAR tmpl[] = L"<template xmlns=\"http://schemas.microsoft.com/win/2004/08/events\"/>";
      return put_variant(VT_STRING, 0, 0, tmpl, sizeof(tmpl), size, value,
                         used);
    }
    default:
      return EvtFail(ERROR_INVALID_PARAMETER);
  }
}

BOOL WINAPI EvtGetObjectArraySize(EVT_HANDLE array, PDWORD size)
{
  if (!size)
    return EvtFail(ERROR_INVALID_PARAMETER);
  OBJECT *obj = EvtLookupObject(array, OBJ_OBJ_ARRAY);
  if (!obj || !obj->data)
    return EvtFail(ERROR_INVALID_HANDLE);
  *size = ((const OBJ_ARRAY *)obj->data)->count;
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

BOOL WINAPI EvtGetObjectArrayProperty(EVT_HANDLE array, DWORD property,
                                      DWORD index, DWORD flags, DWORD size,
                                      EVT_VARIANT *value, PDWORD used)
{
  (void)property;
  (void)size;
  (void)value;
  if (flags || !used)
    return EvtFail(ERROR_INVALID_PARAMETER);
  OBJECT *obj = EvtLookupObject(array, OBJ_OBJ_ARRAY);
  if (!obj || !obj->data)
    return EvtFail(ERROR_INVALID_HANDLE);
  if (index >= ((const OBJ_ARRAY *)obj->data)->count)
    return EvtFail(ERROR_INVALID_PARAMETER);
  return EvtFail(ERROR_NO_MORE_ITEMS);
}

static LPCWSTR level_name(BYTE level)
{
  switch (level) {
    case 1: return L"Critical";
    case 2: return L"Error";
    case 3: return L"Warning";
    case 4: return L"Information";
    case 5: return L"Verbose";
    default: return L"Information";
  }
}

static BOOL write_formatted(LPCWSTR text, DWORD size, LPWSTR buffer,
                            PDWORD used)
{
  DWORD need = (DWORD)(wcslen(text) + 1);
  if (used)
    *used = need;
  if (!buffer || size < need)
    return EvtFail(ERROR_INSUFFICIENT_BUFFER);
  memcpy(buffer, text, need * sizeof(WCHAR));
  SetLastError(ERROR_SUCCESS);
  return TRUE;
}

static void extract_xml_value(LPCWSTR xml, LPCWSTR name, WCHAR *out, DWORD cap)
{
  out[0] = 0;
  LPCWSTR p = xml;
  while (p && *p) {
    LPCWSTR tag = wcsstr(p, L"<Data");
    if (!tag)
      return;
    LPCWSTR gt = wcschr(tag, L'>');
    if (!gt)
      return;
    LPCWSTR close = wcsstr(gt + 1, L"</Data>");
    if (!close)
      return;
    LPCWSTR np = wcsstr(tag, L"Name=");
    if (np && np < gt) {
      np += 5;
      if (*np == L'\'' || *np == L'"') {
        WCHAR q = *np++;
        LPCWSTR ne = wcschr(np, q);
        if (ne && ne < gt && wcslen(name) == (SIZE_T)(ne - np) &&
            !_wcsnicmp(name, np, (SIZE_T)(ne - np))) {
          SIZE_T vlen = (SIZE_T)(close - (gt + 1));
          if (vlen >= cap)
            vlen = cap - 1;
          memcpy(out, gt + 1, vlen * sizeof(WCHAR));
          out[vlen] = 0;
          return;
        }
      }
    }
    p = close + 7;
  }
}

BOOL WINAPI EvtFormatMessage(EVT_HANDLE publisher, EVT_HANDLE event,
                             DWORD message_id, DWORD count,
                             EVT_VARIANT *values, DWORD flags, DWORD size,
                             LPWSTR buffer, PDWORD used)
{
  (void)count;
  (void)values;
  if (used)
    *used = 0;
  if (flags == 0 || flags > 9)
    return EvtFail(ERROR_INVALID_PARAMETER);
  BOOL by_id = flags == 8 && message_id != (DWORD)-1;
  if (by_id ? event != nullptr : event == nullptr)
    return EvtFail(ERROR_INVALID_PARAMETER);
  if (!buffer && size)
    return EvtFail(ERROR_INVALID_PARAMETER);

  if (publisher && !EvtLookupObject(publisher, OBJ_PUB_META))
    return EvtFail(ERROR_INVALID_HANDLE);

  if (by_id) {
    if (!publisher)
      return EvtFail(ERROR_INVALID_HANDLE);
    WCHAR msg[256] = {};
    _snwprintf(msg, RTL_NUMBER_OF(msg) - 1, L"Event %lu.",
               (unsigned long)message_id);
    return write_formatted(msg, size, buffer, used);
  }

  LPCWSTR channel = nullptr, provider = nullptr;
  DWORD eid = 0;
  BYTE level = 4;
  WORD task = 0;
  WCHAR evdata[512] = {};
  if (!EvtGetBootEventInfo(event, &channel, &provider, nullptr, &eid, &level,
                           &task, nullptr, evdata, RTL_NUMBER_OF(evdata)))
    return EvtFail(ERROR_INVALID_HANDLE);

  if (flags == 9) {
    DWORD bytes_used = 0;
    BOOL ok = EvtRenderEventXmlHandle(event, size * sizeof(WCHAR), buffer,
                                      &bytes_used, nullptr);
    if (used)
      *used = bytes_used / sizeof(WCHAR);
    return ok;
  }
  if (flags == 2)
    return write_formatted(level_name(level), size, buffer, used);
  if (flags == 3)
    return write_formatted(L"", size, buffer, used);
  if (flags == 4)
    return write_formatted(L"Info", size, buffer, used);
  if (flags == 5)
    return write_formatted(L"", size, buffer, used);
  if (flags == 6)
    return write_formatted(channel ? channel : L"", size, buffer, used);
  if (flags == 7)
    return write_formatted(provider ? provider : L"", size, buffer, used);

  WCHAR msg[512] = {};
  if (eid == 12) {
    WCHAR bv[32] = {};
    extract_xml_value(evdata, L"BuildVersion", bv, RTL_NUMBER_OF(bv));
    _snwprintf(msg, RTL_NUMBER_OF(msg) - 1,
               L"The operating system started build %ls.",
               bv[0] ? bv : L"26300");
  }
  else if (eid == 6005) {
    wcscpy(msg, L"The Event log service was started.");
  }
  else if (eid == 6009) {
    wcscpy(msg, L"Microsoft Windows Multiprocessor Free.");
  }
  else if (eid == 7036) {
    WCHAR p1[128] = {}, p2[64] = {};
    extract_xml_value(evdata, L"param1", p1, RTL_NUMBER_OF(p1));
    extract_xml_value(evdata, L"param2", p2, RTL_NUMBER_OF(p2));
    _snwprintf(msg, RTL_NUMBER_OF(msg) - 1,
               L"The %ls service entered the %ls state.", p1, p2);
  }
  else if (eid == 4608) {
    wcscpy(msg, L"Windows is starting up.");
  }
  else if (eid == 4624) {
    wcscpy(msg, L"An account was successfully logged on.");
  }
  else if (eid == 153) {
    WCHAR vp[32] = {};
    extract_xml_value(evdata, L"VsmPolicy", vp, RTL_NUMBER_OF(vp));
    _snwprintf(msg, RTL_NUMBER_OF(msg) - 1,
               L"Virtualization-based security policy: %ls.",
               vp[0] ? vp : L"0");
  }
  else {
    _snwprintf(msg, RTL_NUMBER_OF(msg) - 1, L"%ls event %lu.",
               provider ? provider : L"System", (unsigned long)eid);
  }
  return write_formatted(msg, size, buffer, used);
}

/* ------------------------------------------------------------------ log files */

static ULONG crc32(const BYTE *data, SIZE_T length)
{
    ULONG crc = 0xFFFFFFFF;
    while (length--) {
        crc ^= *data++;
        for (int bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (0xEDB88320 & -(LONG)(crc & 1));
    }
    return ~crc;
}

/* the header of an event log file that has no chunk, as the file of a log that holds nothing. */
static DWORD write_empty_log(LPCWSTR target)
{
    BYTE header[4096] = {'E', 'l', 'f', 'F', 'i', 'l', 'e', 0};
    *(ULONGLONG *)(header + 24) = 1;
    *(DWORD *)(header + 32) = 128;
    *(WORD *)(header + 36) = 1;
    *(WORD *)(header + 38) = 3;
    *(WORD *)(header + 40) = 4096;
    *(DWORD *)(header + 124) = crc32(header, 120);
    HANDLE file = CreateFileW(target, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return GetLastError();
    DWORD written = 0;
    BOOL ok = WriteFile(file, header, sizeof(header), &written, nullptr);
    DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(file);
    return error;
}

BOOL WINAPI EvtExportLog(EVT_HANDLE session, LPCWSTR path, LPCWSTR query, LPCWSTR target, DWORD flags)
{
    if (!flags || (flags & 0xFFFFCEFC) || !target)
        return EvtFail(ERROR_INVALID_PARAMETER);
    BOOL file = (flags & EvtQueryFilePath) != 0;
    if (file && !path)
        return EvtFail(ERROR_INVALID_PARAMETER);
    DWORD error = EvtCheckSession(session);
    if (!error)
        error = EvtCheckSource(path, file);
    if (!error)
        error = write_empty_log(target);
    if (error)
        return EvtFail(error);
    SetLastError(ERROR_SUCCESS);
    return TRUE;
}

/* the events of an exported log have no publisher to take the messages from, and a log of none has none. */
BOOL WINAPI EvtArchiveExportedLog(EVT_HANDLE session, LPCWSTR path, DWORD locale, DWORD flags)
{
    if (flags || !path)
        return EvtFail(ERROR_INVALID_PARAMETER);
    DWORD error = EvtCheckSession(session);
    if (!error && GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
        error = GetLastError();
    if (error)
        return EvtFail(error);
    SetLastError(ERROR_SUCCESS);
    return TRUE;
}

BOOL WINAPI EvtClearLog(EVT_HANDLE session, LPCWSTR path, LPCWSTR target, DWORD flags)
{
    if (flags || !path)
        return EvtFail(ERROR_INVALID_PARAMETER);
    DWORD error = EvtCheckSession(session);
    if (!error && EvtFindChannel(path) < 0)
        error = ERROR_EVT_CHANNEL_NOT_FOUND_;
    if (!error && target)
        error = write_empty_log(target);
    if (error)
        return EvtFail(error);
    SetLastError(ERROR_SUCCESS);
    return TRUE;
}

/* ------------------------------------------------------------------ internal calls */

DWORD WINAPI EvtIntSysprepCleanup(void)
{
    return ERROR_SUCCESS;
}

/* the registration of a publisher's channels is the service's. */
BOOL WINAPI EvtIntAssertConfig(ULONG_PTR a1, ULONG_PTR path, ULONG_PTR flags)
{
    if (flags & ~1u)
        return EvtFail(ERROR_INVALID_PARAMETER);
    return EvtFail(RPC_S_SERVER_UNAVAILABLE);
}

BOOL WINAPI EvtIntRetractConfig(ULONG_PTR a1, ULONG_PTR path, ULONG_PTR flags)
{
    if (flags & ~1u)
        return EvtFail(ERROR_INVALID_PARAMETER);
    return EvtFail(RPC_S_SERVER_UNAVAILABLE);
}

/* a log file for the program to write needs a writer of event log files. */
EVT_HANDLE WINAPI EvtIntCreateLocalLogfile(LPCWSTR path, DWORD flags)
{
    if (flags || !path)
        return EvtFailHandle(ERROR_INVALID_PARAMETER);
    return EvtFailHandle(ERROR_NOT_SUPPORTED);
}

BOOL WINAPI EvtIntWriteXmlEventToLocalLogfile(EVT_HANDLE log, LPCWSTR xml, DWORD flags)
{
    return EvtFail(ERROR_INVALID_HANDLE);
}

DWORD WINAPI EvtIntCreateBinXMLFromCustomXML(ULONG_PTR a1, ULONG_PTR a2, ULONG_PTR a3, ULONG_PTR a4, ULONG_PTR a5,
                                             ULONG_PTR a6, ULONG_PTR a7, ULONG_PTR a8)
{
    return ERROR_NOT_SUPPORTED;
}

/* the name of a classic log is its channel's. */
BOOL WINAPI EvtIntGetClassicLogDisplayName(ULONG_PTR a1, LPCWSTR path, DWORD locale, DWORD flags, DWORD size,
                                           LPWSTR buffer, PDWORD used)
{
    if (flags || !path || !used || (!buffer && size))
        return EvtFail(ERROR_INVALID_PARAMETER);
    int channel = EvtFindChannel(path);
    if (channel < 0)
        return EvtFail(ERROR_EVT_CHANNEL_NOT_FOUND_);
    DWORD needed = (DWORD)wcslen(g_evt_channels[channel]) + 1;
    *used = needed;
    if (size < needed)
        return EvtFail(ERROR_INSUFFICIENT_BUFFER);
    memcpy(buffer, g_evt_channels[channel], needed * sizeof(WCHAR));
    SetLastError(ERROR_SUCCESS);
    return TRUE;
}

/* the template of an event is read from the resources of its publisher, which none has. */
BOOL WINAPI EvtIntRenderResourceEventTemplate(ULONG_PTR a1, ULONG_PTR a2, ULONG_PTR a3, ULONG_PTR a4, ULONG_PTR a5,
                                              ULONG_PTR a6, ULONG_PTR a7, ULONG_PTR a8)
{
    return EvtFail(ERROR_NOT_SUPPORTED);
}
