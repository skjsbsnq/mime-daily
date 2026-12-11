#define TICKS_PER_SECOND 10000000ll
#define SECONDS_1601_TO_1970 11644473600ll
#define SECONDS_1601_TO_1980 11960006400ll

MIME_RTL_TIME_API BOOLEAN NTAPI RtlTimeToSecondsSince1970(const LARGE_INTEGER *time, PULONG seconds)
{
    LONGLONG s = time->QuadPart / TICKS_PER_SECOND - SECONDS_1601_TO_1970;
    if (s < 0 || s > 0xFFFFFFFFll)
        return FALSE;
    *seconds = (ULONG)s;
    return TRUE;
}

MIME_RTL_TIME_API void NTAPI RtlSecondsSince1970ToTime(ULONG seconds, PLARGE_INTEGER time)
{
    time->QuadPart = ((LONGLONG)seconds + SECONDS_1601_TO_1970) * TICKS_PER_SECOND;
}

MIME_RTL_TIME_API BOOLEAN NTAPI RtlTimeToSecondsSince1980(const LARGE_INTEGER *time, PULONG seconds)
{
    LONGLONG s = time->QuadPart / TICKS_PER_SECOND - SECONDS_1601_TO_1980;
    if (s < 0 || s > 0xFFFFFFFFll)
        return FALSE;
    *seconds = (ULONG)s;
    return TRUE;
}

MIME_RTL_TIME_API void NTAPI RtlSecondsSince1980ToTime(ULONG seconds, PLARGE_INTEGER time)
{
    time->QuadPart = ((LONGLONG)seconds + SECONDS_1601_TO_1980) * TICKS_PER_SECOND;
}

static const UCHAR g_month_days[2][12] = {{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31},
                                          {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31}};

static BOOLEAN is_leap(LONG y)
{
    return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

MIME_RTL_TIME_API BOOLEAN NTAPI RtlTimeFieldsToTime(PTIME_FIELDS tf, PLARGE_INTEGER time)
{
    if (tf->Month < 1 || tf->Month > 12 || tf->Day < 1 || tf->Year < 1601 || (USHORT)tf->Hour > 23 || (USHORT)tf->Minute > 59 ||
        (USHORT)tf->Second > 59 || (USHORT)tf->Milliseconds > 999)
        return FALSE;
    if (tf->Day > g_month_days[is_leap(tf->Year)][tf->Month - 1])
        return FALSE;
    LONG years = tf->Year - 1601;
    LONGLONG days = years * 365 + years / 4 - years / 100 + years / 400;
    for (LONG m = 1; m < tf->Month; m++)
        days += g_month_days[is_leap(tf->Year)][m - 1];
    days += tf->Day - 1;
    LONGLONG secs = days * 86400 + tf->Hour * 3600 + tf->Minute * 60 + tf->Second;
    LONGLONG millis = secs * 1000 + tf->Milliseconds;
    if (millis > 922337203685477ll)
        return FALSE;
    time->QuadPart = millis * 10000;
    return TRUE;
}

/*
 * the weekday counts from Sunday, 1 January 1601 was a Monday. leap seconds that Windows can keep in the process
 * block are ignored.
 */
MIME_RTL_TIME_API void NTAPI RtlTimeToTimeFields(PLARGE_INTEGER time, PVOID fields)
{
    PTIME_FIELDS tf = fields;
    ULONGLONG ticks = (ULONGLONG)time->QuadPart;
    ULONGLONG milliseconds = ticks / 10000;
    ULONGLONG days = milliseconds / 86400000;
    ULONG rest = (ULONG)(milliseconds % 86400000);
    tf->Weekday = (SHORT)((days + 1) % 7);
    LONG year = 1601;
    /* 146097 days are 400 gregorian years, 36524 a century and 1461 four years. */
    year += 400 * (LONG)(days / 146097);
    days %= 146097;
    LONG centuries = (LONG)(days / 36524);
    if (centuries == 4)
        centuries = 3;
    year += 100 * centuries;
    days -= (ULONGLONG)centuries * 36524;
    year += 4 * (LONG)(days / 1461);
    days %= 1461;
    LONG single = (LONG)(days / 365);
    if (single == 4)
        single = 3;
    year += single;
    days -= (ULONGLONG)single * 365;
    LONG month = 0;
    while (days >= g_month_days[is_leap(year)][month])
        days -= g_month_days[is_leap(year)][month++];
    tf->Year = (SHORT)year;
    tf->Month = (SHORT)(month + 1);
    tf->Day = (SHORT)(days + 1);
    tf->Hour = (SHORT)(rest / 3600000);
    tf->Minute = (SHORT)(rest / 60000 % 60);
    tf->Second = (SHORT)(rest / 1000 % 60);
    tf->Milliseconds = (SHORT)(rest % 1000);
}
