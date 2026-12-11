/*
 * the clock's offset from utc, following the machine's zone rules. like windows, the kernel reads the rules from
 * TimeZoneInformation, works out whether it is standard or daylight time and when the next change comes, writes the
 * offset, TimeZoneId and the period it holds for into the shared data page, and sets a timer for the change. when it
 * fires it does all that again and tells desktop windows the clock changed. cm/boot.c fills the key with the
 * machine's zone for the year, and windows get WM_TIMECHANGE through win32k.
 */
#include "../ntos.h"

#define REG_BINARY 3
#define REG_DWORD 4

#define KEY_TIME_ZONE L"\\REGISTRY\\MACHINE\\SYSTEM\\CurrentControlSet\\Control\\TimeZoneInformation"
#define MINUTE_HNS 600000000ll
#define DAY_HNS 864000000000ll

typedef struct TZ_DATE {
    USHORT Year, Month, DayOfWeek, Day, Hour, Minute, Second, Milliseconds;
} TZ_DATE;

typedef struct TZ_RULES {
    LONG Bias, StandardBias, DaylightBias;
    TZ_DATE StandardDate, DaylightDate;
} TZ_RULES;

static KTIMER g_timer;
static KDPC g_dpc;
static KEVENT g_event;
static TZ_RULES g_rules;
static ULONG g_rules_year;
static LONG g_bias_minutes; /* of the current period, utc = local + bias */

/* ------------------------------------------------------------ calendar, in 100 ns units from 1601 */

/* days from 1601-01-01, proleptic Gregorian calendar. */
static LONG64 days_from_civil(LONG64 year, ULONG month, ULONG day)
{
    year -= month <= 2;
    LONG64 era = (year >= 0 ? year : year - 399) / 400;
    ULONG yoe = (ULONG)(year - era * 400);
    ULONG doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    ULONG doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (LONG64)doe - 719468 + 134774;
}

ULONG ExpCalendarDate(LONG64 filetime, PULONG month, PULONG day)
{
    LONG64 days = filetime / DAY_HNS - 134774 + 719468;
    LONG64 era = (days >= 0 ? days : days - 146096) / 146097;
    LONG64 doe = days - era * 146097;
    LONG64 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    LONG64 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    LONG64 mp = (5 * doy + 2) / 153;
    if (month)
        *month = (ULONG)(mp + (mp < 10 ? 3 : -9));
    if (day)
        *day = (ULONG)(doy - (153 * mp + 2) / 5 + 1);
    return (ULONG)(yoe + era * 400 + (mp >= 10 ? 1 : 0));
}

static ULONG days_in_month(ULONG year, ULONG month)
{
    static const UCHAR days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month == 2 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0))
        return 29;
    return days[month - 1];
}

/* the local time a rule changes the clock in a year, FALSE when the rule names no month. */
static BOOLEAN cutover(const TZ_DATE *d, ULONG year, LONG64 *local)
{
    if (!d->Month || d->Month > 12)
        return FALSE;
    LONG64 day;
    if (d->Year) {
        /* a date in one specific year. */
        day = days_from_civil(d->Year, d->Month, d->Day && d->Day <= days_in_month(d->Year, d->Month) ? d->Day : 1);
    } else {
        /* the n-th weekday of the month, the fifth meaning the last. */
        LONG64 first = days_from_civil(year, d->Month, 1);
        ULONG first_weekday = (ULONG)((first + 1) % 7); /* 1601-01-01 was a monday */
        ULONG nth = d->Day ? (d->Day > 5 ? 5 : d->Day) : 1;
        ULONG date = 1 + (d->DayOfWeek + 7 - first_weekday) % 7 + (nth - 1) * 7;
        while (date > days_in_month(year, d->Month))
            date -= 7;
        day = first + date - 1;
    }
    *local = day * DAY_HNS + ((LONG64)d->Hour * 3600 + (LONG64)d->Minute * 60 + d->Second) * 10000000ll +
             (LONG64)d->Milliseconds * 10000;
    return TRUE;
}

/* ------------------------------------------------------------ rules */

static BOOLEAN read_dword(PCWSTR name, LONG *value)
{
    ULONG type = 0, length = sizeof(*value);
    return NT_SUCCESS(CmQueryValue(KEY_TIME_ZONE, name, &type, value, &length)) && type == REG_DWORD && length >= sizeof(*value);
}

static BOOLEAN read_date(PCWSTR name, TZ_DATE *date)
{
    ULONG type = 0, length = sizeof(*date);
    return NT_SUCCESS(CmQueryValue(KEY_TIME_ZONE, name, &type, date, &length)) && type == REG_BINARY && length >= sizeof(*date);
}

static BOOLEAN load_rules(TZ_RULES *rules)
{
    memset(rules, 0, sizeof(*rules));
    return read_dword(L"Bias", &rules->Bias) && read_dword(L"StandardBias", &rules->StandardBias) &&
           read_dword(L"DaylightBias", &rules->DaylightBias) && read_date(L"StandardStart", &rules->StandardDate) &&
           read_date(L"DaylightStart", &rules->DaylightDate);
}

/*
 * the period an instant falls in, its offset in minutes, and the next change, 0 for none. a zone whose rules
 * lack a month for either change has no daylight time, and the offset is its bias.
 */
static void evaluate(const TZ_RULES *r, LONG64 now, LONG *bias, ULONG *id, LONG64 *since, LONG64 *next)
{
    *since = 0;
    *next = 0;
    LONG64 probe;
    if (!cutover(&r->StandardDate, 2000, &probe) || !cutover(&r->DaylightDate, 2000, &probe)) {
        *bias = r->Bias;
        *id = 0;
        return;
    }
    struct {
        LONG64 utc;
        BOOLEAN daylight;
    } changes[6];
    ULONG count = 0;
    ULONG year = ExpCalendarDate(now - (LONG64)(r->Bias + r->StandardBias) * MINUTE_HNS, nullptr, nullptr);
    for (ULONG y = year - 1; y <= year + 1; y++) {
        LONG64 local;
        /* the change to daylight time is given in standard time, the change back in daylight time. */
        if (cutover(&r->DaylightDate, y, &local)) {
            changes[count].utc = local + (LONG64)(r->Bias + r->StandardBias) * MINUTE_HNS;
            changes[count++].daylight = TRUE;
        }
        if (cutover(&r->StandardDate, y, &local)) {
            changes[count].utc = local + (LONG64)(r->Bias + r->DaylightBias) * MINUTE_HNS;
            changes[count++].daylight = FALSE;
        }
    }
    for (ULONG i = 1; i < count; i++)
        for (ULONG j = i; j > 0 && changes[j - 1].utc > changes[j].utc; j--) {
            typeof(changes[0]) swap = changes[j];
            changes[j] = changes[j - 1];
            changes[j - 1] = swap;
        }
    BOOLEAN daylight = FALSE;
    for (ULONG i = 0; i < count; i++) {
        if (changes[i].utc <= now) {
            daylight = changes[i].daylight;
            *since = changes[i].utc;
        } else {
            *next = changes[i].utc;
            break;
        }
    }
    *bias = r->Bias + (daylight ? r->DaylightBias : r->StandardBias);
    *id = daylight ? 2 : 1;
}

/* ------------------------------------------------------------ the page and the timer */

static void write_page(LONG bias_minutes, ULONG id, LONG64 start, LONG64 end)
{
    KUSER_SHARED_DATA *k = SharedUserData;
    LONG64 bias = (LONG64)bias_minutes * MINUTE_HNS;
    /* the stamp is odd while the fields change; readers retry until the two high halves of the bias agree. */
    __atomic_add_fetch(&k->TimeZoneBiasStamp, 1, __ATOMIC_SEQ_CST);
    k->TimeZoneBias.High2Time = (LONG)(bias >> 32);
    k->TimeZoneBias.LowPart = (ULONG)bias;
    k->TimeZoneBias.High1Time = (LONG)(bias >> 32);
    k->TimeZoneId = id;
    k->TimeZoneBiasEffectiveStart.QuadPart = start;
    k->TimeZoneBiasEffectiveEnd.QuadPart = end;
    __atomic_add_fetch(&k->TimeZoneBiasStamp, 1, __ATOMIC_SEQ_CST);
}

/* returns whether the clock's offset changed. */
static BOOLEAN refresh(BOOLEAN boot)
{
    LARGE_INTEGER now;
    KeQuerySystemTime(&now);
    ULONG year = ExpCalendarDate(now.QuadPart, nullptr, nullptr);
    /* a zone that changed its rules uses those of the current year. */
    if (HalBootInfo->timezone_key[0] && year != g_rules_year) {
        if (!boot)
            CmRefreshTimeZoneRules(year);
        TZ_RULES rules;
        if (load_rules(&rules))
            g_rules = rules;
        g_rules_year = year;
    }
    LONG bias = g_bias_minutes;
    ULONG id = 0;
    LONG64 since = 0, next = 0;
    if (g_rules_year) {
        evaluate(&g_rules, now.QuadPart, &bias, &id, &since, &next);
        /* the host is the truth about its own clock: rules giving neither of their two offsets for it are not
           the host's zone, so the boot offset stays with no change to come. */
        if (boot && bias != HalBootInfo->timezone_bias && g_rules.Bias + g_rules.DaylightBias != HalBootInfo->timezone_bias &&
            g_rules.Bias + g_rules.StandardBias != HalBootInfo->timezone_bias) {
            KiLogPrintf("time zone: the rules give %d minutes and the host %d, the host's stays", bias, HalBootInfo->timezone_bias);
            bias = HalBootInfo->timezone_bias;
            id = 0;
            next = 0;
        }
    } else {
        bias = HalBootInfo->timezone_bias;
    }
    /* the rules are read again when the year changes. */
    LONG64 new_year = days_from_civil(year + 1, 1, 1) * DAY_HNS + (LONG64)(g_rules.Bias + g_rules.StandardBias) * MINUTE_HNS;
    if (g_rules_year && (!next || next > new_year))
        next = new_year;
    BOOLEAN changed = bias != g_bias_minutes;
    g_bias_minutes = bias;
    write_page(bias, id, since ? since : now.QuadPart, next ? next - 10000 : 0);
    if (changed && !boot)
        CmSetValue(KEY_TIME_ZONE, L"ActiveTimeBias", REG_DWORD, &(ULONG){(ULONG)bias}, sizeof(ULONG));
    if (next) {
        LARGE_INTEGER due = {.QuadPart = next};
        KeSetTimer(&g_timer, due, &g_dpc);
    }
    return changed;
}

static void NTAPI timer_dpc(PKDPC dpc, PVOID context, PVOID a1, PVOID a2)
{
    KeSetEvent(&g_event, IO_NO_INCREMENT, FALSE);
}

static void NTAPI worker(PVOID context)
{
    for (;;) {
        KeWaitForSingleObject(&g_event, Executive, KernelMode, FALSE, nullptr);
        if (refresh(FALSE)) {
            KiLogPrintf("time zone: the offset of the clock is %d minutes now", g_bias_minutes);
            PsWin32TimeChange();
        }
    }
}

void ExInitializeTimeZone(void)
{
    KeInitializeTimer(&g_timer);
    KeInitializeDpc(&g_dpc, timer_dpc, nullptr);
    KeInitializeEvent(&g_event, SynchronizationEvent, FALSE);
    g_bias_minutes = HalBootInfo->timezone_bias;
    refresh(TRUE);
    CmSetValue(KEY_TIME_ZONE, L"ActiveTimeBias", REG_DWORD, &(ULONG){(ULONG)g_bias_minutes}, sizeof(ULONG));
    if (!NT_SUCCESS(PsCreateSystemThread(nullptr, 0, nullptr, nullptr, nullptr, worker, nullptr)))
        KiLogPrintf("time zone: no thread to follow daylight time");
}

/* Registry rules are SYSTEMTIME; NT returns TIME_FIELDS with the weekday last. */
typedef struct TZ_FIELDS {
    SHORT Year, Month, Day, Hour, Minute, Second, Milliseconds, Weekday;
} TZ_FIELDS;

static TZ_FIELDS rule_fields(const TZ_DATE *d)
{
    return (TZ_FIELDS){(SHORT)d->Year, (SHORT)d->Month, (SHORT)d->Day, (SHORT)d->Hour, (SHORT)d->Minute,
                       (SHORT)d->Second, (SHORT)d->Milliseconds, (SHORT)d->DayOfWeek};
}

/* The dynamic block appends the registry key name and daylight-disabled flag to the current zone. */
static NTSTATUS query_time_zone(BOOLEAN dynamic, PVOID info, ULONG length, PULONG returned)
{
    struct {
        LONG Bias;
        WCHAR StandardName[32];
        TZ_FIELDS StandardStart;
        LONG StandardBias;
        WCHAR DaylightName[32];
        TZ_FIELDS DaylightStart;
        LONG DaylightBias;
        WCHAR TimeZoneKeyName[128];
        BOOLEAN DynamicDaylightTimeDisabled;
    } out;
    static_assert(offsetof(typeof(out), TimeZoneKeyName) == 172 && sizeof(out) == 432);
    memset(&out, 0, sizeof(out));
    TZ_RULES rules;
    if (load_rules(&rules)) {
        out.Bias = rules.Bias;
        out.StandardStart = rule_fields(&rules.StandardDate);
        out.StandardBias = rules.StandardBias;
        out.DaylightStart = rule_fields(&rules.DaylightDate);
        out.DaylightBias = rules.DaylightBias;
    }
    ULONG type = 0, size = sizeof(out.StandardName) - sizeof(WCHAR);
    CmQueryValue(KEY_TIME_ZONE, L"StandardName", &type, out.StandardName, &size);
    size = sizeof(out.DaylightName) - sizeof(WCHAR);
    CmQueryValue(KEY_TIME_ZONE, L"DaylightName", &type, out.DaylightName, &size);
    ULONG need = offsetof(typeof(out), TimeZoneKeyName);
    if (dynamic) {
        size = sizeof(out.TimeZoneKeyName) - sizeof(WCHAR);
        CmQueryValue(KEY_TIME_ZONE, L"TimeZoneKeyName", &type, out.TimeZoneKeyName, &size);
        LONG disabled;
        out.DynamicDaylightTimeDisabled = read_dword(L"DynamicDaylightTimeDisabled", &disabled) && disabled != 0;
        need = sizeof(out);
    }
    if (returned)
        KiCopyToUser(returned, &need, sizeof(need));
    if (dynamic ? length < need : length != need)
        return STATUS_INFO_LENGTH_MISMATCH;
    return KiCopyToUser(info, &out, need);
}

NTSTATUS ExQueryTimeZoneInformation(PVOID info, ULONG length, PULONG returned)
{
    return query_time_zone(FALSE, info, length, returned);
}

NTSTATUS ExQueryDynamicTimeZoneInformation(PVOID info, ULONG length, PULONG returned)
{
    return query_time_zone(TRUE, info, length, returned);
}
