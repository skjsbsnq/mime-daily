#pragma once
#include <mime/ddk.h>

/* An exclusively opened TM stream. The visitor consumes one checked, durable record at a time. */
#define CLFS_JOURNAL_MAX_RECORD 0x20000
typedef NTSTATUS (*CLFS_JOURNAL_VISITOR)(PVOID context, const void *data, ULONG size, ULONGLONG lsn);
NTSTATUS NTAPI MimeClfsOpenJournal(PCUNICODE_STRING name, BOOLEAN create, GUID *identity, PVOID *journal);
NTSTATUS NTAPI MimeClfsReplayJournal(PVOID journal, CLFS_JOURNAL_VISITOR visit, PVOID context);
NTSTATUS NTAPI MimeClfsAppendJournal(PVOID journal, const void *data, ULONG size, PULONGLONG lsn,
                                    PBOOLEAN recovery_required);
void NTAPI MimeClfsCloseJournal(PVOID journal);

NTSTATUS MimeClfsRecoverJournal(PVOID journal);
NTSTATUS MimeClfsDiscardJournalTail(PVOID journal, ULONGLONG lsn, ULONGLONG sequence);
