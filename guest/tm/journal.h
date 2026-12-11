#pragma once
#include "tm.h"
#include "security.h"

enum TM_LOG_EVENT { TmLogBegin = 1, TmLogEnlist, TmLogInformation, TmLogPrepared, TmLogCommit, TmLogAbort, TmLogAck, TmLogProbe, TmLogRm, TmLogRename, TmLogManager, TmLogSecurity };
NTSTATUS TmpJournalOpen(PKTM tm, const GUID *expected, BOOLEAN create, KPROCESSOR_MODE mode, ACCESS_MASK access);
void TmpJournalClose(PKTM tm);
NTSTATUS TmpJournalWrite(PKTM tm, const GUID *tx, ULONG event, PKENLISTMENT en, const void *data, ULONG size);
NTSTATUS TmpJournalRegister(PKTM tm, const GUID *id, ULONG event, PKENLISTMENT en, PVOID object,
                            const void *data, ULONG size);
NTSTATUS TmpJournalTransaction(PKTRANSACTION tx, ULONG event);
NTSTATUS TmpRestoreTransaction(PKTM tm, const GUID *id, PKTRANSACTION *result);
NTSTATUS TmpRestoreRm(PKTM tm, const GUID *id, ULONG options, PCUNICODE_STRING description, PKRESOURCEMANAGER *result);
NTSTATUS TmpJournalRegisterRm(PKTM tm, PKRESOURCEMANAGER rm, ULONG options);
NTSTATUS TmpJournalRename(PUNICODE_STRING path, const GUID *identity);
NTSTATUS TmpRestoreEnlistment(PKTRANSACTION tx, PKRESOURCEMANAGER rm, const GUID *id, ULONG options, ULONG mask,
                              const void *data, ULONG length, TM_SD *sd);

NTSTATUS TmpJournalQueryId(PKTM tm, BOOLEAN oldest, GUID *id);
NTSTATUS TmpJournalOpenOutcome(PKTM tm, const GUID *id, PKTRANSACTION *result);
NTSTATUS TmpMaterializeOutcome(PKTM tm, const GUID *id, BOOLEAN committed, TM_SD *sd, PKTRANSACTION *result);

NTSTATUS TmpJournalRecoverDecision(PKTM tm);
/* Called under the transaction mutex after the corresponding record is durable. */
NTSTATUS TmpTxPublishPrepared(PKTRANSACTION tx);
NTSTATUS TmpTxPublishCommit(PKTRANSACTION tx);
NTSTATUS TmpTxPublishRollback(PKTRANSACTION tx);
