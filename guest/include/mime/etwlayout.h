#ifndef MIME_ETWLAYOUT_H
#define MIME_ETWLAYOUT_H

#include <mime/nt.h>

#define ETWS_MAX_SESSIONS 64
#define ETWS_MAX_PROVIDERS 32
#define ETWS_MAX_EVENT_IDS 64
#define ETWS_MAX_PIDS 8
#define ETWS_EXEC_CHARS 128
#define ETWS_IMAGE_CHARS 64
#define ETWS_MAX_REGS 256
#define ETWS_RING 0x10000
#define ETWS_MAGIC 0x53575447
#define ETWS_BLOCK_MAGIC 0x46425445u
#define ETWS_FIRST_ID 2

#define ETWS_MODE_SEQUENTIAL 0x1u
#define ETWS_MODE_CIRCULAR 0x2u
#define ETWS_MODE_APPEND 0x4u
#define ETWS_MODE_NEWFILE 0x8u
#define ETWS_MODE_REAL_TIME 0x100u
#define ETWS_MODE_BUFFERING 0x400u
#define ETWS_MODE_PRIVATE_LOGGER 0x800u
#define ETWS_MODE_KBYTES 0x2000u

#define ETWS_ENABLE_PROP_IGNORE_KW0 0x10u
#define ETWS_ENABLE_PROP_ENABLE_KW0 0x40u

typedef struct ETWS_EVENT_ID_FILTER {
    BOOLEAN In;
    UCHAR Reserved;
    USHORT Count;
    USHORT Ids[ETWS_MAX_EVENT_IDS];
} ETWS_EVENT_ID_FILTER;

typedef struct ETWS_PROVIDER {
    GUID Guid;
    ULONGLONG MatchAny;
    ULONGLONG MatchAll;
    ULONG Property;
    ULONG CaptureSeq;
    UCHAR Level;
    UCHAR Used;
    UCHAR PidCount;
    UCHAR HasPackageFilter;
    ULONG Pids[ETWS_MAX_PIDS];
    WCHAR Executables[ETWS_EXEC_CHARS];
    ETWS_EVENT_ID_FILTER EventIds;
} ETWS_PROVIDER;

typedef struct ETWS_REG_ENTRY {
    GUID Guid;
    ULONG ProcessId;
    ULONG Order;
    UCHAR Used;
    UCHAR IsLegacy;
    UCHAR Reserved[2];
    WCHAR Image[ETWS_IMAGE_CHARS];
} ETWS_REG_ENTRY;

typedef struct ETWS_ETL_HEADER {
    CHAR Magic[8]; /* "MIMEETL2" */
    ULONG BufferSize;
    ULONG LogFileMode;
    ULONG MaximumFileSize;
    ULONG ClockType;
    ULONG FileBuffers;
    ULONG Reserved;
    LONGLONG StartTime;
    LONGLONG EndTime;
    GUID Guid;
    WCHAR Name[128];
} ETWS_ETL_HEADER;

typedef struct ETWS_BLOCK_HDR {
    ULONG Magic;
    ULONG UsedBytes;
} ETWS_BLOCK_HDR;

typedef struct ETWS_SESSION {
    LONG Used;
    LONG Stopped;
    ULONG Epoch;
    ULONG Id;
    ULONG ProcessId;
    ULONG BufferSize;
    GUID Guid;
    WCHAR Name[128];
    WCHAR File[260];
    WCHAR CurrentFile[280];
    ULONG MinimumBuffers;
    ULONG MaximumBuffers;
    ULONG MaximumFileSize;
    ULONG LogFileMode;
    ULONG FlushTimer;
    ULONG EnableFlags;
    ULONG ClockType;
    LONG AgeLimit;
    ULONG NumberOfBuffers;
    ULONG FreeBuffers;
    ULONG EventsLost;
    ULONG BuffersWritten;
    ULONG LogBuffersLost;
    ULONG RealTimeBuffersLost;
    ULONG LoggerThreadId;
    ULONG FileCounter;
    ULONG FileBuffers;
    UCHAR SwitchPending;
    UCHAR Appended;
    UCHAR ReservedPad[2];
    ULONG HeaderMode;
    ULONG HeaderClock;
    ULONG HeaderMax;
    LONGLONG HeaderStart;
    LONGLONG StartTime;
    LONGLONG PendingFirstTime;
    ULONGLONG Write;
    ULONGLONG FlushedWrite;
    ULONGLONG FileWriteCursor;
    ULONGLONG Floor;
    ULONGLONG FileOffset;
    ULONG FilePendingBytes;
    ULONG ReservedPad2;
    ETWS_PROVIDER Providers[ETWS_MAX_PROVIDERS];
    BYTE Ring[ETWS_RING];
} ETWS_SESSION;

typedef struct ETWS_TABLE {
    ULONG Magic;
    volatile LONG Lock;
    volatile LONG Generation;
    ULONG NextOrder;
    ETWS_REG_ENTRY Regs[ETWS_MAX_REGS];
    ETWS_SESSION Sessions[ETWS_MAX_SESSIONS];
} ETWS_TABLE;

typedef struct ETWS_RECORD {
    ULONG Length;
    ULONG Kind;
    GUID Provider;
    USHORT Id;
    UCHAR Version;
    UCHAR Channel;
    UCHAR Level;
    UCHAR Opcode;
    USHORT Task;
    ULONGLONG Keyword;
    ULONG ProcessId;
    ULONG ThreadId;
    LONGLONG Time;
    GUID Activity;
    GUID Related;
    ULONG PayloadSize;
    ULONG Reserved;
} ETWS_RECORD;

static inline WCHAR etws_fold(WCHAR c)
{
    return c >= 'a' && c <= 'z' ? (WCHAR)(c - 32) : c;
}

/* whether a semicolon-separated list of basenames holds name (case-insensitive). */
static inline BOOLEAN etws_names_hold(const WCHAR *list, const WCHAR *name)
{
    if (!list || !*list || !name || !*name)
        return FALSE;
    for (const WCHAR *at = list; *at;) {
        const WCHAR *end = at;
        while (*end && *end != ';')
            end++;
        ULONG k = 0;
        while (at + k < end && name[k] && etws_fold(at[k]) == etws_fold(name[k]))
            k++;
        if (at + k == end && !name[k])
            return TRUE;
        at = *end ? end + 1 : end;
    }
    return FALSE;
}

/* whether an event passes the level and the keywords a provider is enabled with. */
static inline BOOLEAN etws_passes_ex(UCHAR level, ULONGLONG keyword, UCHAR enabled_level, ULONGLONG any, ULONGLONG all,
                                     ULONG property)
{
    if (level && enabled_level && level > enabled_level)
        return FALSE;
    if (!keyword) {
        if (property & ETWS_ENABLE_PROP_IGNORE_KW0)
            return FALSE;
        return TRUE;
    }
    if ((any && !(keyword & any)) || (keyword & all) != all)
        return FALSE;
    return TRUE;
}

static inline BOOLEAN etws_passes(UCHAR level, ULONGLONG keyword, UCHAR enabled_level, ULONGLONG any, ULONGLONG all)
{
    return etws_passes_ex(level, keyword, enabled_level, any, all, 0);
}

/* The reserved TraceLogging channel has no manifest-assigned event IDs. */
static inline BOOLEAN etws_event_id_passes(const ETWS_EVENT_ID_FILTER *filter, USHORT id, UCHAR channel)
{
    if (!filter->Count || channel == 11)
        return TRUE;
    ULONG count = filter->Count;
    if (count > ETWS_MAX_EVENT_IDS)
        return FALSE;
    for (ULONG i = 0; i < count; i++)
        if (filter->Ids[i] == id)
            return filter->In != FALSE;
    return !filter->In;
}

#endif
