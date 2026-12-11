#include "../ntos.h"

#pragma pack(push, 1)
typedef struct WHEA_ERROR_RECORD_HEADER {
    ULONG Signature;
    USHORT Revision;
    ULONG SignatureEnd;
    USHORT SectionCount;
    ULONG Severity;
    ULONG ValidBits;
    ULONG Length;
    ULONG64 Timestamp;
    GUID PlatformId;
    GUID PartitionId;
    GUID CreatorId;
    GUID NotifyType;
    ULONG64 RecordId;
    ULONG Flags;
    ULONG64 PersistenceInfo;
    UCHAR Reserved[12];
} WHEA_ERROR_RECORD_HEADER, *PWHEA_ERROR_RECORD_HEADER;
#pragma pack(pop)
MIME_STATIC_ASSERT(sizeof(WHEA_ERROR_RECORD_HEADER) == 128, "CPER header size");

static const GUID g_record_creator = {0xcf07c4bd, 0xb789, 0x4e18, {0xb3, 0xc4, 0x1f, 0x73, 0x2c, 0xb5, 0x71, 0x31}};
static ULONG64 g_record_id;

static ULONG64 bcd(ULONG value)
{
    return ((value / 10) << 4) | (value % 10);
}

NTSTATUS NTAPI WheaInitializeRecordHeader(PWHEA_ERROR_RECORD_HEADER header)
{
    if (!header)
        return STATUS_INVALID_PARAMETER;
    LARGE_INTEGER now;
    KeQuerySystemTime(&now);
    ULONG month, day;
    ULONG year = ExpCalendarDate(now.QuadPart, &month, &day);
    ULONG64 seconds = (ULONG64)now.QuadPart / 10000000;
    ULONG64 stamp = bcd(seconds % 60) | bcd((seconds / 60) % 60) << 8 | bcd((seconds / 3600) % 24) << 16 |
                    bcd(day) << 32 | bcd(month) << 40 | bcd(year % 100) << 48 | bcd(year / 100) << 56;
    ULONG64 previous = __atomic_load_n(&g_record_id, __ATOMIC_RELAXED);
    ULONG64 id;
    do {
        id = (ULONG64)now.QuadPart > previous ? (ULONG64)now.QuadPart : previous + 1;
    } while (!__atomic_compare_exchange_n(&g_record_id, &previous, id, TRUE, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
    memset(header, 0, sizeof(*header));
    header->Signature = 0x52455043;
    header->Revision = 0x210;
    header->SignatureEnd = 0xffffffff;
    header->Severity = 3;
    header->ValidBits = 2;
    header->CreatorId = g_record_creator;
    header->Timestamp = stamp;
    header->RecordId = id;
    return STATUS_SUCCESS;
}

void NTAPI WheaGetCurrentProcessName(PUCHAR *name, PULONG length)
{
    PEPROCESS process = PsCurrentProcess();
    PUCHAR image = (PUCHAR)process->ImageFileName;
    ULONG size = (ULONG)strnlen((PCSTR)image, sizeof(process->ImageFileName));
    ULONG room = *length;
    if (!room) {
        *length = size;
        *name = image;
    } else {
        *length = room < size ? room : size;
        memcpy(*name, image, *length);
    }
}
