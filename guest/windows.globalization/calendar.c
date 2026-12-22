#include "windows_globalization_private.h"

static const WCHAR g_cal_class_name[] = L"Windows.Globalization.Calendar";

static const struct {
  const WCHAR *Windows;
  const WCHAR *Iana;
} g_win_to_iana[] = {
  {L"Dateline Standard Time", L"Etc/GMT+12"},
  {L"UTC-11", L"Etc/GMT+11"},
  {L"Aleutian Standard Time", L"America/Adak"},
  {L"Hawaiian Standard Time", L"Pacific/Honolulu"},
  {L"Marquesas Standard Time", L"Pacific/Marquesas"},
  {L"Alaskan Standard Time", L"America/Anchorage"},
  {L"UTC-09", L"Etc/GMT+9"},
  {L"Pacific Standard Time (Mexico)", L"America/Tijuana"},
  {L"UTC-08", L"Etc/GMT+8"},
  {L"Pacific Standard Time", L"America/Los_Angeles"},
  {L"US Mountain Standard Time", L"America/Phoenix"},
  {L"Mountain Standard Time (Mexico)", L"America/Mazatlan"},
  {L"Mountain Standard Time", L"America/Denver"},
  {L"Yukon Standard Time", L"America/Whitehorse"},
  {L"Central America Standard Time", L"America/Guatemala"},
  {L"Central Standard Time", L"America/Chicago"},
  {L"Central Standard Time (Mexico)", L"America/Mexico_City"},
  {L"Canada Central Standard Time", L"America/Regina"},
  {L"SA Pacific Standard Time", L"America/Bogota"},
  {L"Eastern Standard Time (Mexico)", L"America/Cancun"},
  {L"Eastern Standard Time", L"America/New_York"},
  {L"Haiti Standard Time", L"America/Port-au-Prince"},
  {L"Cuba Standard Time", L"America/Havana"},
  {L"US Eastern Standard Time", L"America/Indianapolis"},
  {L"Turks And Caicos Standard Time", L"America/Grand_Turk"},
  {L"Paraguay Standard Time", L"America/Asuncion"},
  {L"Atlantic Standard Time", L"America/Halifax"},
  {L"Venezuela Standard Time", L"America/Caracas"},
  {L"Central Brazilian Standard Time", L"America/Cuiaba"},
  {L"SA Western Standard Time", L"America/La_Paz"},
  {L"Pacific SA Standard Time", L"America/Santiago"},
  {L"Newfoundland Standard Time", L"America/St_Johns"},
  {L"Tocantins Standard Time", L"America/Araguaina"},
  {L"E. South America Standard Time", L"America/Sao_Paulo"},
  {L"SA Eastern Standard Time", L"America/Cayenne"},
  {L"Argentina Standard Time", L"America/Buenos_Aires"},
  {L"Greenland Standard Time", L"America/Godthab"},
  {L"Montevideo Standard Time", L"America/Montevideo"},
  {L"Magallanes Standard Time", L"America/Punta_Arenas"},
  {L"Saint Pierre Standard Time", L"America/Miquelon"},
  {L"Bahia Standard Time", L"America/Bahia"},
  {L"UTC-02", L"Etc/GMT+2"},
  {L"Azores Standard Time", L"Atlantic/Azores"},
  {L"Cape Verde Standard Time", L"Atlantic/Cape_Verde"},
  {L"UTC", L"Etc/UTC"},
  {L"GMT Standard Time", L"Europe/London"},
  {L"Greenwich Standard Time", L"Atlantic/Reykjavik"},
  {L"Sao Tome Standard Time", L"Africa/Sao_Tome"},
  {L"Morocco Standard Time", L"Africa/Casablanca"},
  {L"W. Europe Standard Time", L"Europe/Berlin"},
  {L"Central Europe Standard Time", L"Europe/Budapest"},
  {L"Romance Standard Time", L"Europe/Paris"},
  {L"Central European Standard Time", L"Europe/Warsaw"},
  {L"W. Central Africa Standard Time", L"Africa/Lagos"},
  {L"Jordan Standard Time", L"Asia/Amman"},
  {L"GTB Standard Time", L"Europe/Bucharest"},
  {L"Middle East Standard Time", L"Asia/Beirut"},
  {L"Egypt Standard Time", L"Africa/Cairo"},
  {L"E. Europe Standard Time", L"Europe/Chisinau"},
  {L"Syria Standard Time", L"Asia/Damascus"},
  {L"West Bank Standard Time", L"Asia/Hebron"},
  {L"South Africa Standard Time", L"Africa/Johannesburg"},
  {L"FLE Standard Time", L"Europe/Kyiv"},
  {L"Israel Standard Time", L"Asia/Jerusalem"},
  {L"South Sudan Standard Time", L"Africa/Juba"},
  {L"Kaliningrad Standard Time", L"Europe/Kaliningrad"},
  {L"Sudan Standard Time", L"Africa/Khartoum"},
  {L"Libya Standard Time", L"Africa/Tripoli"},
  {L"Namibia Standard Time", L"Africa/Windhoek"},
  {L"Arabic Standard Time", L"Asia/Baghdad"},
  {L"Turkey Standard Time", L"Europe/Istanbul"},
  {L"Arab Standard Time", L"Asia/Riyadh"},
  {L"Belarus Standard Time", L"Europe/Minsk"},
  {L"Russian Standard Time", L"Europe/Moscow"},
  {L"E. Africa Standard Time", L"Africa/Nairobi"},
  {L"Volgograd Standard Time", L"Europe/Volgograd"},
  {L"Iran Standard Time", L"Asia/Tehran"},
  {L"Arabian Standard Time", L"Asia/Dubai"},
  {L"Astrakhan Standard Time", L"Europe/Astrakhan"},
  {L"Azerbaijan Standard Time", L"Asia/Baku"},
  {L"Russia Time Zone 3", L"Europe/Samara"},
  {L"Mauritius Standard Time", L"Indian/Mauritius"},
  {L"Saratov Standard Time", L"Europe/Saratov"},
  {L"Georgian Standard Time", L"Asia/Tbilisi"},
  {L"Caucasus Standard Time", L"Asia/Yerevan"},
  {L"Afghanistan Standard Time", L"Asia/Kabul"},
  {L"West Asia Standard Time", L"Asia/Tashkent"},
  {L"Qyzylorda Standard Time", L"Asia/Qyzylorda"},
  {L"Ekaterinburg Standard Time", L"Asia/Yekaterinburg"},
  {L"Pakistan Standard Time", L"Asia/Karachi"},
  {L"India Standard Time", L"Asia/Calcutta"},
  {L"Sri Lanka Standard Time", L"Asia/Colombo"},
  {L"Nepal Standard Time", L"Asia/Katmandu"},
  {L"Central Asia Standard Time", L"Asia/Almaty"},
  {L"Bangladesh Standard Time", L"Asia/Dhaka"},
  {L"Omsk Standard Time", L"Asia/Omsk"},
  {L"Myanmar Standard Time", L"Asia/Rangoon"},
  {L"SE Asia Standard Time", L"Asia/Bangkok"},
  {L"Altai Standard Time", L"Asia/Barnaul"},
  {L"W. Mongolia Standard Time", L"Asia/Hovd"},
  {L"North Asia Standard Time", L"Asia/Krasnoyarsk"},
  {L"N. Central Asia Standard Time", L"Asia/Novosibirsk"},
  {L"Tomsk Standard Time", L"Asia/Tomsk"},
  {L"China Standard Time", L"Asia/Shanghai"},
  {L"North Asia East Standard Time", L"Asia/Irkutsk"},
  {L"Singapore Standard Time", L"Asia/Singapore"},
  {L"W. Australia Standard Time", L"Australia/Perth"},
  {L"Taipei Standard Time", L"Asia/Taipei"},
  {L"Ulaanbaatar Standard Time", L"Asia/Ulaanbaatar"},
  {L"Aus Central W. Standard Time", L"Australia/Eucla"},
  {L"Transbaikal Standard Time", L"Asia/Chita"},
  {L"Tokyo Standard Time", L"Asia/Tokyo"},
  {L"North Korea Standard Time", L"Asia/Pyongyang"},
  {L"Korea Standard Time", L"Asia/Seoul"},
  {L"Yakutsk Standard Time", L"Asia/Yakutsk"},
  {L"Cen. Australia Standard Time", L"Australia/Adelaide"},
  {L"AUS Central Standard Time", L"Australia/Darwin"},
  {L"E. Australia Standard Time", L"Australia/Brisbane"},
  {L"AUS Eastern Standard Time", L"Australia/Sydney"},
  {L"West Pacific Standard Time", L"Pacific/Port_Moresby"},
  {L"Tasmania Standard Time", L"Australia/Hobart"},
  {L"Vladivostok Standard Time", L"Asia/Vladivostok"},
  {L"Lord Howe Standard Time", L"Australia/Lord_Howe"},
  {L"Bougainville Standard Time", L"Pacific/Bougainville"},
  {L"Russia Time Zone 10", L"Asia/Srednekolymsk"},
  {L"Magadan Standard Time", L"Asia/Magadan"},
  {L"Norfolk Standard Time", L"Pacific/Norfolk"},
  {L"Sakhalin Standard Time", L"Asia/Sakhalin"},
  {L"Central Pacific Standard Time", L"Pacific/Guadalcanal"},
  {L"Russia Time Zone 11", L"Asia/Kamchatka"},
  {L"New Zealand Standard Time", L"Pacific/Auckland"},
  {L"UTC+12", L"Etc/GMT-12"},
  {L"Fiji Standard Time", L"Pacific/Fiji"},
  {L"Chatham Islands Standard Time", L"Pacific/Chatham"},
  {L"UTC+13", L"Etc/GMT-13"},
  {L"Tonga Standard Time", L"Pacific/Tongatapu"},
  {L"Samoa Standard Time", L"Pacific/Apia"},
  {L"Line Islands Standard Time", L"Pacific/Kiritimati"},
  {L"Easter Island Standard Time", L"Pacific/Easter"},
};

static const WCHAR *system_iana_timezone(void)
{
  DYNAMIC_TIME_ZONE_INFORMATION dtzi = {};
  GetDynamicTimeZoneInformation(&dtzi);
  if (dtzi.TimeZoneKeyName[0]) {
    for (SIZE_T i = 0; i < RTL_NUMBER_OF(g_win_to_iana); i++) {
      if (!_wcsicmp(dtzi.TimeZoneKeyName, g_win_to_iana[i].Windows)) {
        return g_win_to_iana[i].Iana;
      }
    }
  }
  return L"Etc/UTC";
}

typedef struct CALENDAR_OBJ {
  WRT_AGILE Object;
  SRWLOCK Lock;
  INT64 UniversalTime;
  HSTRING TimeZone;
  HSTRING CalendarSystem;
  HSTRING Clock;
  HSTRING NumeralSystem;
  HSTRING Language;
} CALENDAR_OBJ;

static CALENDAR_OBJ *cal_of(void *iface)
{
  return (CALENDAR_OBJ *)((WRT_IFACE *)iface)->Owner;
}

static INT64 current_filetime(void)
{
  FILETIME ft = {};
  GetSystemTimeAsFileTime(&ft);
  return (INT64)(((UINT64)ft.dwHighDateTime << 32) | ft.dwLowDateTime);
}

static void cal_local_system_time(CALENDAR_OBJ *c, SYSTEMTIME *st)
{
  AcquireSRWLockShared(&c->Lock);
  INT64 t = c->UniversalTime;
  ReleaseSRWLockShared(&c->Lock);

  FILETIME utc = {(DWORD)(t & 0xFFFFFFFFu), (DWORD)((UINT64)t >> 32)};
  FILETIME local = {};
  if (!FileTimeToLocalFileTime(&utc, &local)) {
    local = utc;
  }
  FileTimeToSystemTime(&local, st);
}

static HRESULT dup_hstring_field(CALENDAR_OBJ *c, HSTRING *field, HSTRING *out)
{
  if (!out) {
    return E_POINTER;
  }
  AcquireSRWLockShared(&c->Lock);
  HRESULT hr = WindowsDuplicateString(*field, out);
  ReleaseSRWLockShared(&c->Lock);
  return hr;
}

static HRESULT set_hstring_field(CALENDAR_OBJ *c, HSTRING *field, HSTRING val)
{
  UINT32 len = 0;
  const WCHAR *raw = WindowsGetStringRawBuffer(val, &len);
  if (!raw || !len) {
    return E_INVALIDARG;
  }
  HSTRING copy = nullptr;
  HRESULT hr = WindowsDuplicateString(val, &copy);
  if (FAILED(hr)) {
    return hr;
  }
  AcquireSRWLockExclusive(&c->Lock);
  HSTRING old = *field;
  *field = copy;
  ReleaseSRWLockExclusive(&c->Lock);
  if (old) {
    WindowsDeleteString(old);
  }
  return S_OK;
}

static HRESULT make_calendar(
  HSTRING calendar_sys,
  HSTRING clock_sys,
  HSTRING tz_id,
  void **out
);

static HRESULT STDMETHODCALLTYPE cal_clone(void *This, void **out)
{
  if (!out) {
    return E_POINTER;
  }
  CALENDAR_OBJ *c = cal_of(This);
  AcquireSRWLockShared(&c->Lock);
  INT64 t = c->UniversalTime;
  HSTRING cal_sys = nullptr;
  HSTRING clk = nullptr;
  HSTRING tz = nullptr;
  WindowsDuplicateString(c->CalendarSystem, &cal_sys);
  WindowsDuplicateString(c->Clock, &clk);
  WindowsDuplicateString(c->TimeZone, &tz);
  ReleaseSRWLockShared(&c->Lock);

  HRESULT hr = make_calendar(cal_sys, clk, tz, out);
  if (SUCCEEDED(hr)) {
    cal_of(*out)->UniversalTime = t;
  }
  if (cal_sys) {
    WindowsDeleteString(cal_sys);
  }
  if (clk) {
    WindowsDeleteString(clk);
  }
  if (tz) {
    WindowsDeleteString(tz);
  }
  return hr;
}

static HRESULT STDMETHODCALLTYPE cal_set_to_min(void *This)
{
  CALENDAR_OBJ *c = cal_of(This);
  AcquireSRWLockExclusive(&c->Lock);
  c->UniversalTime = 0;
  ReleaseSRWLockExclusive(&c->Lock);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_set_to_max(void *This)
{
  CALENDAR_OBJ *c = cal_of(This);
  AcquireSRWLockExclusive(&c->Lock);
  c->UniversalTime = 2650467743999999999LL;
  ReleaseSRWLockExclusive(&c->Lock);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_get_languages(void *This, void **out)
{
  if (!out) {
    return E_POINTER;
  }
  CALENDAR_OBJ *c = cal_of(This);
  AcquireSRWLockShared(&c->Lock);
  const WCHAR *lang = WindowsGetStringRawBuffer(c->Language, nullptr);
  const WCHAR *items[] = {lang && lang[0] ? lang : L"en-US"};
  HRESULT hr = StringsView(items, 1, out);
  ReleaseSRWLockShared(&c->Lock);
  return hr;
}

static HRESULT STDMETHODCALLTYPE cal_get_numeral(void *This, HSTRING *out)
{
  CALENDAR_OBJ *c = cal_of(This);
  return dup_hstring_field(c, &c->NumeralSystem, out);
}

static HRESULT STDMETHODCALLTYPE cal_put_numeral(void *This, HSTRING val)
{
  CALENDAR_OBJ *c = cal_of(This);
  return set_hstring_field(c, &c->NumeralSystem, val);
}

static HRESULT STDMETHODCALLTYPE cal_get_system(void *This, HSTRING *out)
{
  CALENDAR_OBJ *c = cal_of(This);
  return dup_hstring_field(c, &c->CalendarSystem, out);
}

static HRESULT STDMETHODCALLTYPE cal_change_system(void *This, HSTRING val)
{
  CALENDAR_OBJ *c = cal_of(This);
  return set_hstring_field(c, &c->CalendarSystem, val);
}

static HRESULT STDMETHODCALLTYPE cal_get_clock(void *This, HSTRING *out)
{
  CALENDAR_OBJ *c = cal_of(This);
  return dup_hstring_field(c, &c->Clock, out);
}

static HRESULT STDMETHODCALLTYPE cal_change_clock(void *This, HSTRING val)
{
  CALENDAR_OBJ *c = cal_of(This);
  return set_hstring_field(c, &c->Clock, val);
}

static HRESULT STDMETHODCALLTYPE cal_get_datetime(void *This, INT64 *out)
{
  if (!out) {
    return E_POINTER;
  }
  CALENDAR_OBJ *c = cal_of(This);
  AcquireSRWLockShared(&c->Lock);
  *out = c->UniversalTime;
  ReleaseSRWLockShared(&c->Lock);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_set_datetime(void *This, INT64 val)
{
  CALENDAR_OBJ *c = cal_of(This);
  AcquireSRWLockExclusive(&c->Lock);
  c->UniversalTime = val;
  ReleaseSRWLockExclusive(&c->Lock);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_set_to_now(void *This)
{
  return cal_set_datetime(This, current_filetime());
}

static HRESULT STDMETHODCALLTYPE cal_const_1(void *This, INT32 *out)
{
  if (!out) {
    return E_POINTER;
  }
  *out = 1;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_const_0(void *This, INT32 *out)
{
  if (!out) {
    return E_POINTER;
  }
  *out = 0;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_const_12(void *This, INT32 *out)
{
  if (!out) {
    return E_POINTER;
  }
  *out = 12;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_const_59(void *This, INT32 *out)
{
  if (!out) {
    return E_POINTER;
  }
  *out = 59;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_const_60(void *This, INT32 *out)
{
  if (!out) {
    return E_POINTER;
  }
  *out = 60;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_const_9999(void *This, INT32 *out)
{
  if (!out) {
    return E_POINTER;
  }
  *out = 9999;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_get_year(void *This, INT32 *out)
{
  if (!out) {
    return E_POINTER;
  }
  SYSTEMTIME st = {};
  cal_local_system_time(cal_of(This), &st);
  *out = st.wYear;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_get_month(void *This, INT32 *out)
{
  if (!out) {
    return E_POINTER;
  }
  SYSTEMTIME st = {};
  cal_local_system_time(cal_of(This), &st);
  *out = st.wMonth;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_get_day(void *This, INT32 *out)
{
  if (!out) {
    return E_POINTER;
  }
  SYSTEMTIME st = {};
  cal_local_system_time(cal_of(This), &st);
  *out = st.wDay;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_get_dow(void *This, INT32 *out)
{
  if (!out) {
    return E_POINTER;
  }
  SYSTEMTIME st = {};
  cal_local_system_time(cal_of(This), &st);
  *out = st.wDayOfWeek;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_get_hour(void *This, INT32 *out)
{
  if (!out) {
    return E_POINTER;
  }
  SYSTEMTIME st = {};
  cal_local_system_time(cal_of(This), &st);
  *out = st.wHour;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_get_minute(void *This, INT32 *out)
{
  if (!out) {
    return E_POINTER;
  }
  SYSTEMTIME st = {};
  cal_local_system_time(cal_of(This), &st);
  *out = st.wMinute;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_get_second(void *This, INT32 *out)
{
  if (!out) {
    return E_POINTER;
  }
  SYSTEMTIME st = {};
  cal_local_system_time(cal_of(This), &st);
  *out = st.wSecond;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_get_nanosecond(void *This, INT32 *out)
{
  if (!out) {
    return E_POINTER;
  }
  SYSTEMTIME st = {};
  cal_local_system_time(cal_of(This), &st);
  *out = (INT32)st.wMilliseconds * 1000000;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_compare(
  void *This,
  void *other,
  INT32 *out
)
{
  if (!other || !out) {
    return E_POINTER;
  }
  INT64 a = 0;
  INT64 b = 0;
  cal_get_datetime(This, &a);
  cal_get_datetime(other, &b);
  *out = a < b ? -1 : a > b ? 1 : 0;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_compare_dt(
  void *This,
  INT64 other,
  INT32 *out
)
{
  if (!out) {
    return E_POINTER;
  }
  INT64 a = 0;
  cal_get_datetime(This, &a);
  *out = a < other ? -1 : a > other ? 1 : 0;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_copy_to(void *This, void *other)
{
  if (!other) {
    return E_POINTER;
  }
  INT64 a = 0;
  cal_get_datetime(This, &a);
  return cal_set_datetime(other, a);
}

static HRESULT STDMETHODCALLTYPE cal_get_resolved_lang(
  void *This,
  HSTRING *out
)
{
  CALENDAR_OBJ *c = cal_of(This);
  return dup_hstring_field(c, &c->Language, out);
}

static HRESULT STDMETHODCALLTYPE cal_get_is_dst(void *This, BOOLEAN *out)
{
  if (!out) {
    return E_POINTER;
  }
  TIME_ZONE_INFORMATION tzi = {};
  *out = GetTimeZoneInformation(&tzi) == TIME_ZONE_ID_DAYLIGHT;
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE cal_unimpl_i32(void *This, INT32 v)
{
  return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE cal_unimpl_out_i32(void *This, INT32 *out)
{
  if (out) {
    *out = 0;
  }
  return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE cal_unimpl_out_str(void *This, HSTRING *out)
{
  if (out) {
    *out = nullptr;
  }
  return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE cal_unimpl_i32_str(
  void *This,
  INT32 n,
  HSTRING *out
)
{
  if (out) {
    *out = nullptr;
  }
  return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE tz_get(void *This, HSTRING *out)
{
  CALENDAR_OBJ *c = cal_of(This);
  return dup_hstring_field(c, &c->TimeZone, out);
}

static HRESULT STDMETHODCALLTYPE tz_change(void *This, HSTRING tz)
{
  CALENDAR_OBJ *c = cal_of(This);
  return set_hstring_field(c, &c->TimeZone, tz);
}

static HRESULT STDMETHODCALLTYPE tz_as_full_string(void *This, HSTRING *out)
{
  return tz_get(This, out);
}

static HRESULT STDMETHODCALLTYPE tz_as_string(
  void *This,
  INT32 ideal_length,
  HSTRING *out
)
{
  return tz_get(This, out);
}

static const void *const g_cal_vtbl[] = {
  WRT_SLOTS_INSPECTABLE,
  cal_clone,
  cal_set_to_min,
  cal_set_to_max,
  cal_get_languages,
  cal_get_numeral,
  cal_put_numeral,
  cal_get_system,
  cal_change_system,
  cal_get_clock,
  cal_change_clock,
  cal_get_datetime,
  cal_set_datetime,
  cal_set_to_now,
  cal_const_1,
  cal_const_1,
  cal_const_1,
  cal_const_1,
  cal_unimpl_i32,
  cal_unimpl_i32,
  cal_unimpl_out_str,
  cal_unimpl_i32_str,
  cal_const_1,
  cal_const_9999,
  cal_const_9999,
  cal_get_year,
  cal_unimpl_i32,
  cal_unimpl_i32,
  cal_unimpl_out_str,
  cal_unimpl_i32_str,
  cal_unimpl_i32_str,
  cal_const_1,
  cal_const_12,
  cal_const_12,
  cal_get_month,
  cal_unimpl_i32,
  cal_unimpl_i32,
  cal_unimpl_out_str,
  cal_unimpl_i32_str,
  cal_unimpl_out_str,
  cal_unimpl_i32_str,
  cal_unimpl_out_str,
  cal_unimpl_i32_str,
  cal_unimpl_i32,
  cal_const_1,
  cal_unimpl_out_i32,
  cal_unimpl_out_i32,
  cal_get_day,
  cal_unimpl_i32,
  cal_unimpl_i32,
  cal_unimpl_out_str,
  cal_unimpl_i32_str,
  cal_get_dow,
  cal_unimpl_out_str,
  cal_unimpl_i32_str,
  cal_unimpl_out_str,
  cal_unimpl_i32_str,
  cal_const_1,
  cal_const_1,
  cal_const_1,
  cal_const_1,
  cal_unimpl_i32,
  cal_unimpl_i32,
  cal_unimpl_out_str,
  cal_unimpl_i32_str,
  cal_const_0,
  cal_unimpl_out_i32,
  cal_unimpl_out_i32,
  cal_get_hour,
  cal_unimpl_i32,
  cal_unimpl_i32,
  cal_unimpl_out_str,
  cal_unimpl_i32_str,
  cal_get_minute,
  cal_unimpl_i32,
  cal_unimpl_i32,
  cal_unimpl_out_str,
  cal_unimpl_i32_str,
  cal_get_second,
  cal_unimpl_i32,
  cal_unimpl_i32,
  cal_unimpl_out_str,
  cal_unimpl_i32_str,
  cal_get_nanosecond,
  cal_unimpl_i32,
  cal_unimpl_i32,
  cal_unimpl_out_str,
  cal_unimpl_i32_str,
  cal_compare,
  cal_compare_dt,
  cal_copy_to,
  cal_const_0,
  cal_const_59,
  cal_const_60,
  cal_const_0,
  cal_const_59,
  cal_const_60,
  cal_get_resolved_lang,
  cal_get_is_dst,
};

MIME_STATIC_ASSERT(RTL_NUMBER_OF(g_cal_vtbl) == 104, "ICalendar vtable size");

static const void *const g_tz_vtbl[] = {
  WRT_SLOTS_INSPECTABLE,
  tz_get,
  tz_change,
  tz_as_full_string,
  tz_as_string,
};

static void cal_destroy(WRT_OBJECT *object)
{
  CALENDAR_OBJ *c = (CALENDAR_OBJ *)object;
  if (c->TimeZone) {
    WindowsDeleteString(c->TimeZone);
  }
  if (c->CalendarSystem) {
    WindowsDeleteString(c->CalendarSystem);
  }
  if (c->Clock) {
    WindowsDeleteString(c->Clock);
  }
  if (c->NumeralSystem) {
    WindowsDeleteString(c->NumeralSystem);
  }
  if (c->Language) {
    WindowsDeleteString(c->Language);
  }
  HeapFree(GetProcessHeap(), 0, c);
}

static const WRT_CLASS g_cal_class = {
  g_cal_class_name,
  2,
  {&IID_ICalendar, &IID_ITimeZoneOnCalendar},
  0,
  cal_destroy,
};

static HRESULT create_hstr(const WCHAR *s, HSTRING *out)
{
  return WindowsCreateString(s, (UINT32)wcslen(s), out);
}

static HRESULT make_calendar(
  HSTRING calendar_sys,
  HSTRING clock_sys,
  HSTRING tz_id,
  void **out
)
{
  if (!out) {
    return E_POINTER;
  }
  *out = nullptr;

  CALENDAR_OBJ *c = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*c));
  if (!c) {
    return E_OUTOFMEMORY;
  }

  InitializeSRWLock(&c->Lock);
  c->UniversalTime = current_filetime();

  WCHAR locale[LOCALE_NAME_MAX_LENGTH] = {};
  if (GetUserDefaultLocaleName(locale, RTL_NUMBER_OF(locale)) <= 1) {
    wcscpy(locale, L"en-US");
  }

  HRESULT hr = tz_id
    ? WindowsDuplicateString(tz_id, &c->TimeZone)
    : create_hstr(system_iana_timezone(), &c->TimeZone);
  if (SUCCEEDED(hr)) {
    hr = calendar_sys
      ? WindowsDuplicateString(calendar_sys, &c->CalendarSystem)
      : create_hstr(L"GregorianCalendar", &c->CalendarSystem);
  }
  if (SUCCEEDED(hr)) {
    hr = clock_sys
      ? WindowsDuplicateString(clock_sys, &c->Clock)
      : create_hstr(L"24HourClock", &c->Clock);
  }
  if (SUCCEEDED(hr)) {
    hr = create_hstr(L"Latn", &c->NumeralSystem);
  }
  if (SUCCEEDED(hr)) {
    hr = create_hstr(locale, &c->Language);
  }
  if (FAILED(hr)) {
    cal_destroy(&c->Object.Base);
    return hr;
  }

  const void *vtables[] = {g_cal_vtbl, g_tz_vtbl};
  WrtAgileInit(&c->Object, &g_cal_class, vtables);
  *out = WrtAgileIface(&c->Object);
  return S_OK;
}

static HRESULT STDMETHODCALLTYPE factory_activate(
  void *This,
  IInspectable **out
)
{
  return make_calendar(nullptr, nullptr, nullptr, (void **)out);
}

static HRESULT STDMETHODCALLTYPE factory_create_default(
  void *This,
  void *languages,
  void **out
)
{
  return make_calendar(nullptr, nullptr, nullptr, out);
}

static HRESULT STDMETHODCALLTYPE factory_create(
  void *This,
  void *languages,
  HSTRING cal_sys,
  HSTRING clock_sys,
  void **out
)
{
  return make_calendar(cal_sys, clock_sys, nullptr, out);
}

static HRESULT STDMETHODCALLTYPE factory_create_tz(
  void *This,
  void *languages,
  HSTRING cal_sys,
  HSTRING clock_sys,
  HSTRING tz,
  void **out
)
{
  return make_calendar(cal_sys, clock_sys, tz, out);
}

static const void *const g_factory_vtbl[] = {
  WRT_SLOTS_INSPECTABLE,
  factory_activate,
};

static const void *const g_cal_factory_vtbl[] = {
  WRT_SLOTS_INSPECTABLE,
  factory_create_default,
  factory_create,
};

static const void *const g_cal_factory2_vtbl[] = {
  WRT_SLOTS_INSPECTABLE,
  factory_create_tz,
};

static void factory_destroy(WRT_OBJECT *object)
{
  HeapFree(GetProcessHeap(), 0, object);
}

static const WRT_CLASS g_factory_class = {
  nullptr,
  3,
  {
    &IID_IActivationFactory,
    &IID_ICalendarFactory,
    &IID_ICalendarFactory2,
  },
  0,
  factory_destroy,
};

HRESULT CalendarFactory(IActivationFactory **out)
{
  WRT_AGILE *f = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*f));
  if (!f) {
    return E_OUTOFMEMORY;
  }
  const void *vtables[] = {
    g_factory_vtbl,
    g_cal_factory_vtbl,
    g_cal_factory2_vtbl,
  };
  WrtAgileInit(f, &g_factory_class, vtables);
  *out = (IActivationFactory *)WrtAgileIface(f);
  return S_OK;
}
