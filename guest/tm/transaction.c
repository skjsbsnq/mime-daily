#include "journal.h"

/* ------------------------------------------------------------ locks and small answers */

/* the mutex of a transaction is that of the root of its tree, which may change while it is waited for. */
void TmpAcquireTransactionMutex(PKTRANSACTION tx)
{
    for (PKTRANSACTION tree = tx->TreeTx;; tree = tree->TreeTx) {
        TmpLock(&tree->Mutex);
        if (tree->TreeTx == tree)
            return;
        TmpUnlock(&tree->Mutex);
    }
}

void TmpReleaseTransactionMutex(PKTRANSACTION tx)
{
    TmpUnlock(&tx->TreeTx->Mutex);
}

BOOLEAN NTAPI TmIsTransactionActive(PKTRANSACTION tx)
{
    return tx->State == KTransactionActive || tx->State == KTransactionPrePreparing ||
           tx->State == KTransactionPrePrepared;
}

void NTAPI TmGetTransactionId(PKTRANSACTION tx, GUID *id)
{
    *id = tx->UOW;
}

/* whether the transaction manager decides the outcome itself: no superior does, and nothing was promoted. */
BOOLEAN NTAPI TmIsKTMCommitCoordinator(PKTRANSACTION tx)
{
    TmpAcquireTransactionMutex(tx);
    PKTRANSACTION tree = tx->TreeTx;
    BOOLEAN coordinator = !(tree->Flags & KTX_FLAG_PROMOTED) && !tree->SuperiorEnlistment;
    TmpReleaseTransactionMutex(tx);
    return coordinator;
}

/* the transaction a thread works in is a handle in its teb. system threads have none. */
NTSTATUS NTAPI TmCurrentTransaction(PHANDLE handle)
{
    HANDLE current = nullptr;
    PUCHAR teb = PsGetCurrentThreadTeb();
    if (MimeTmHasUserTeb() && teb &&
        !NT_SUCCESS(MimeCopyFromUser(&current, teb + offsetof(TEB, CurrentTransactionHandle), sizeof(current))))
        current = nullptr;
    *handle = current;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI TmSetCurrentTransaction(HANDLE handle)
{
    PUCHAR teb = PsGetCurrentThreadTeb();
    if (!MimeTmHasUserTeb() || !teb)
        return STATUS_UNSUCCESSFUL;
    return MimeCopyToUser(teb + offsetof(TEB, CurrentTransactionHandle), &handle, sizeof(handle));
}

static BOOLEAN has_subordinates(PKTRANSACTION tx)
{
    if (IsListEmpty(&tx->EnlistmentHead))
        return FALSE;
    return !tx->SuperiorEnlistment || tx->EnlistmentHead.Flink != tx->EnlistmentHead.Blink;
}

static void record_history(PKTRANSACTION tx, ULONG type, ULONG payload)
{
    KTRANSACTION_HISTORY *record = &tx->TransactionHistory[tx->TransactionHistoryCount % 10];
    record->RecordType = type;
    record->Payload = payload;
    tx->TransactionHistoryCount++;
}

/* ------------------------------------------------------------ the end of a transaction */

/* the outcome is known and nothing is owed any more: the transaction leaves the names it is found by. */
static void finalize_transaction(PKTRANSACTION tx)
{
    if (__atomic_fetch_or(&tx->Flags, KTX_FLAG_FINALIZED, __ATOMIC_SEQ_CST) & KTX_FLAG_FINALIZED)
        return;
    if (tx->Tm)
        tx->TmNamespaceLink.Expired = TRUE;
    tx->GlobalNamespaceLink.Expired = TRUE;
    ObDereferenceObject(tx);
}

/* TmpFinalizeTransactionForcefully of tm.sys 26300, for a transaction manager that goes offline. */
static void finalize_transaction_forcefully(PKTRANSACTION tx)
{
    TmpAcquireTransactionMutex(tx);
    while (!IsListEmpty(&tx->EnlistmentHead)) {
        PKENLISTMENT enlistment = CONTAINING_RECORD(tx->EnlistmentHead.Flink, KENLISTMENT, NextSameTx);
        ObReferenceObject(enlistment);
        TmpLock(&enlistment->Mutex);
        TmpFinalizeEnlistment(enlistment);
        TmpUnlock(&enlistment->Mutex);
        ObDereferenceObject(enlistment);
    }
    finalize_transaction(tx);
    KeSetEvent(&tx->OutcomeEvent, 0, FALSE);
    TmpReleaseTransactionMutex(tx);
}

NTSTATUS TmpForgetAllEnlistmentsTransaction(PVOID object, PVOID context)
{
    (void)context;
    PKTRANSACTION tx = object;
    if (!tx->Tm || (tx->Tm->Flags & KTM_FLAG_VOLATILE))
        TmRollbackTransaction(object, FALSE);
    finalize_transaction_forcefully(object);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ the steps of the two phases */

NTSTATUS TmpTxActionDoPrePrepare(PKTRANSACTION tx)
{
    tx->State = KTransactionPrePreparing;
    if (!has_subordinates(tx) || !tx->PrePrepareRequiredEnlistmentCount)
        return TmpTxActionDoPrePrepareComplete(tx);
    NTSTATUS status = TmpNotifyAllEnlistmentsTransaction(tx, TRANSACTION_NOTIFY_PREPREPARE, KEnlistmentPrePreparing);
    if (!NT_SUCCESS(status))
        TmRollbackTransaction(tx, FALSE);
    return status;
}

NTSTATUS TmpTxActionDoPrePrepareComplete(PKTRANSACTION tx)
{
    tx->State = KTransactionPrePrepared;
    if (tx->Flags & KTX_FLAG_TWO_PHASE)
        return TmpTxActionDoPrepare(tx);
    /* a superior asked for this phase alone, and decides when the next one starts. */
    if (!tx->SuperiorEnlistment)
        return STATUS_SUCCESS;
    return TmpNotifyEnlistment(tx->SuperiorEnlistment, TRUE, TRANSACTION_NOTIFY_PREPREPARE_COMPLETE, TRUE,
                               KEnlistmentPrePrepared);
}

NTSTATUS TmpTxActionDoPrepare(PKTRANSACTION tx)
{
    tx->State = KTransactionPreparing;
    if (!has_subordinates(tx) || !tx->PrepareRequiredEnlistmentCount)
        return TmpTxActionDoPrepareComplete(tx);
    NTSTATUS status = TmpNotifyAllEnlistmentsTransaction(tx, TRANSACTION_NOTIFY_PREPARE, KEnlistmentPreparing);
    if (!NT_SUCCESS(status))
        TmRollbackTransaction(tx, FALSE);
    return status;
}

NTSTATUS TmpTxPublishPrepared(PKTRANSACTION tx)
{
    tx->State = KTransactionPrepared;
    if (!tx->SuperiorEnlistment || (tx->Flags & KTX_FLAG_COMMIT_REQUESTED))
        return TmpTxActionDoCommit(tx);
    return TmpNotifyEnlistment(tx->SuperiorEnlistment, TRUE, TRANSACTION_NOTIFY_PREPARE_COMPLETE, TRUE,
                               KEnlistmentPrepared);
}

NTSTATUS TmpTxActionDoPrepareComplete(PKTRANSACTION tx)
{
    NTSTATUS status = TmpJournalTransaction(tx, TmLogPrepared);
    return NT_SUCCESS(status) ? TmpTxPublishPrepared(tx) : status;
}

NTSTATUS TmpTxActionDoCommit(PKTRANSACTION tx)
{
    if (tx->Tm)
        TmpAdvanceVirtualClock(tx->Tm);
    if (has_subordinates(tx) && (tx->TreeTx->Flags & KTX_FLAG_FROZEN)) {
        /* transactions are frozen: the commit goes on at the thaw. */
        KeWaitForSingleObject(&TmpTransactionThawEvent, Executive, KernelMode, FALSE, nullptr);
        __atomic_and_fetch(&tx->TreeTx->Flags, ~(ULONG)KTX_FLAG_FROZEN, __ATOMIC_SEQ_CST);
    }
    NTSTATUS status = TmpJournalTransaction(tx, TmLogCommit);
    return NT_SUCCESS(status) ? TmpTxPublishCommit(tx) : status;
}

NTSTATUS TmpTxPublishCommit(PKTRANSACTION tx)
{
    tx->State = KTransactionCommitted;
    tx->Outcome = KTxOutcomeCommitted;
    if (!has_subordinates(tx))
        return TmpTxActionDoCommitComplete(tx);
    NTSTATUS status = TmpNotifyAllEnlistmentsTransaction(tx, TRANSACTION_NOTIFY_COMMIT, KEnlistmentCommittedNotify);
    if (NT_SUCCESS(status) && !tx->PendingResponses && tx->State == KTransactionCommitted)
        status = TmpTxActionDoCommitComplete(tx);
    return status;
}

NTSTATUS TmpTxActionDoCommitComplete(PKTRANSACTION tx)
{
    NTSTATUS status = STATUS_SUCCESS;
    if (tx->State == KTransactionDelegated) {
        tx->State = KTransactionCommitted;
        tx->Outcome = KTxOutcomeCommitted;
        TmpNotifyAllEnlistmentsTransaction(tx, TRANSACTION_NOTIFY_COMMIT, KEnlistmentCommittedNotify);
    }
    KeSetEvent(&tx->OutcomeEvent, 0, FALSE);
    if (tx->SuperiorEnlistment)
        status = TmpNotifyEnlistment(tx->SuperiorEnlistment, TRUE, TRANSACTION_NOTIFY_COMMIT_COMPLETE, TRUE,
                                     KEnlistmentCommitted);
    if ((tx->TreeTx->Flags & KTX_FLAG_COMMITTED_ACTIVE) && tx->TreeTx == tx &&
        __atomic_fetch_sub(&TmpTransactionsCommittedActive, 1, __ATOMIC_SEQ_CST) == 1)
        KeSetEvent(&TmpTransactionFreezeCompleteEvent, 0, FALSE);
    tx->State = KTransactionForgotten;
    finalize_transaction(tx);
    return status;
}

NTSTATUS TmpTxActionDoRollback(PKTRANSACTION tx)
{
    NTSTATUS status = TmpJournalTransaction(tx, TmLogAbort);
    return NT_SUCCESS(status) ? TmpTxPublishRollback(tx) : status;
}

NTSTATUS TmpTxPublishRollback(PKTRANSACTION tx)
{
    NTSTATUS status = STATUS_SUCCESS;
    tx->RollbackThread = KeGetCurrentThread();
    tx->State = KTransactionAborted;
    tx->Outcome = KTxOutcomeAborted;
    KeSetEvent(&tx->OutcomeEvent, 0, FALSE);
    /* a superior that asked for the rollback itself is not told of it. */
    if (tx->SuperiorEnlistment)
        status = TmpNotifyEnlistment(tx->SuperiorEnlistment, !(tx->Flags & KTX_FLAG_SUPERIOR_ROLLBACK),
                                     TRANSACTION_NOTIFY_ROLLBACK, TRUE, KEnlistmentAborting);
    if (has_subordinates(tx)) {
        NTSTATUS told = TmpNotifyAllEnlistmentsTransaction(tx, TRANSACTION_NOTIFY_ROLLBACK, KEnlistmentAborting);
        if (NT_SUCCESS(status))
            status = told;
    }
    if (!tx->Tm || (tx->Tm->Flags & KTM_FLAG_VOLATILE) || !tx->EnlistmentCount) {
        tx->State = KTransactionForgotten;
        finalize_transaction(tx);
    }
    return status;
}

/* the enlistment a single phase commit was handed to rolled back. tm.sys leaves the transaction to its manager. */
NTSTATUS TmpTxActionDoRollbackComplete(PKTRANSACTION tx)
{
    if (tx->State != KTransactionDelegated) {
        if (!tx->EnlistmentCount && tx->Outcome == KTxOutcomeAborted)
            finalize_transaction(tx);
        return STATUS_SUCCESS;
    }
    tx->State = KTransactionAborted;
    tx->Outcome = KTxOutcomeAborted;
    KeSetEvent(&tx->OutcomeEvent, 0, FALSE);
    TmpNotifyAllEnlistmentsTransaction(tx, TRANSACTION_NOTIFY_ROLLBACK, KEnlistmentAborting);
    if (!tx->SuperiorEnlistment)
        return STATUS_SUCCESS;
    return TmpNotifyEnlistment(tx->SuperiorEnlistment, TRUE, TRANSACTION_NOTIFY_ROLLBACK_COMPLETE, TRUE,
                               KEnlistmentAborted);
}

/* the resource manager that held the single phase commit went away: nobody knows the outcome. */
NTSTATUS TmpTxActionDoDelegateDisconnect(PKTRANSACTION tx)
{
    tx->Outcome = KTxOutcomeUnavailable;
    KeSetEvent(&tx->OutcomeEvent, 0, FALSE);
    NTSTATUS status = TmpNotifyAllEnlistmentsTransaction(tx, TRANSACTION_NOTIFY_RM_DISCONNECTED,
                                                         KEnlistmentOutcomeUnavailable);
    if (tx->SuperiorEnlistment)
        status = TmpNotifyEnlistment(tx->SuperiorEnlistment, TRUE, TRANSACTION_NOTIFY_RM_DISCONNECTED, TRUE,
                                     KEnlistmentOutcomeUnavailable);
    tx->State = KTransactionForgotten;
    finalize_transaction(tx);
    return status;
}

/* an enlistment that prepared asks what became of the transaction. */
NTSTATUS TmpRequestOutcomeTransaction(PKTRANSACTION tx, BOOLEAN heuristic)
{
    BOOLEAN prepared = tx->State == KTransactionPrepared || tx->State == KTransactionInDoubt;
    if (tx->State == KTransactionPreparing)
        return TmpTxActionDoRollback(tx);
    if (heuristic && prepared) {
        __atomic_or_fetch(&tx->Flags, KTX_FLAG_HEURISTIC, __ATOMIC_SEQ_CST);
        return TmpTxActionDoRollback(tx);
    }
    if (tx->SuperiorEnlistment && prepared)
        return TmpNotifyEnlistment(tx->SuperiorEnlistment, TRUE, TRANSACTION_NOTIFY_REQUEST_OUTCOME, FALSE, 0);
    return STATUS_TRANSACTION_REQUEST_NOT_VALID_;
}

/* the first enlistment, when it takes a single phase commit and another one still has to hear the outcome. */
static PKENLISTMENT find_single_phase_enlistment(PKTRANSACTION tx)
{
    PKENLISTMENT enlistment = CONTAINING_RECORD(tx->EnlistmentHead.Flink, KENLISTMENT, NextSameTx);
    if (!(enlistment->NotificationMask & TRANSACTION_NOTIFY_SINGLE_PHASE_COMMIT))
        return nullptr;
    if (tx->OutcomeRequiredEnlistmentCount == 1 && !(enlistment->Flags & KEN_FLAG_OUTCOME_REQUIRED))
        return nullptr;
    return enlistment;
}

/* with one enlistment to prepare, and that one willing, the whole commit is handed to it. */
static NTSTATUS try_single_phase(PKTRANSACTION tx, BOOLEAN *attempted)
{
    *attempted = FALSE;
    if ((tx->Tm && !(tx->Tm->Flags & KTM_FLAG_VOLATILE)) || tx->PrepareRequiredEnlistmentCount != 1 || !find_single_phase_enlistment(tx))
        return STATUS_SUCCESS;
    tx->State = KTransactionDelegated;
    __atomic_and_fetch(&tx->Flags, ~(ULONG)KTX_FLAG_FROZEN, __ATOMIC_SEQ_CST);
    NTSTATUS status = TmpNotifyAllEnlistmentsTransaction(tx, TRANSACTION_NOTIFY_SINGLE_PHASE_COMMIT,
                                                         KEnlistmentDelegated);
    *attempted = TRUE;
    if (!NT_SUCCESS(status))
        TmRollbackTransaction(tx, FALSE);
    return status;
}

/* a commit of a transaction whose superior asked to be the one that starts it: the superior is told to. */
static NTSTATUS forward_commit(PKTRANSACTION tx)
{
    NTSTATUS status = STATUS_TRANSACTION_REQUEST_NOT_VALID_;
    TmpAcquireTransactionMutex(tx);
    if (tx->State == KTransactionActive && tx->SuperiorEnlistment &&
        (tx->SuperiorEnlistment->NotificationMask & TRANSACTION_NOTIFY_COMMIT_REQUEST))
        status = TmpNotifyEnlistment(tx->SuperiorEnlistment, TRUE, TRANSACTION_NOTIFY_COMMIT_REQUEST, TRUE,
                                     KEnlistmentCommitRequested);
    else
        TmRollbackTransaction(tx, FALSE);
    TmpReleaseTransactionMutex(tx);
    return status;
}

static NTSTATUS wait_for_outcome(PKTRANSACTION tx, ULONG wanted)
{
    NTSTATUS status = KeWaitForSingleObject(&tx->OutcomeEvent, UserRequest, UserMode, FALSE, nullptr);
    if (status != STATUS_SUCCESS || tx->Outcome == wanted)
        return status;
    switch (tx->Outcome) {
    case KTxOutcomeAborted:
        return STATUS_TRANSACTION_ALREADY_ABORTED_;
    case KTxOutcomeCommitted:
        return STATUS_TRANSACTION_ALREADY_COMMITTED_;
    case KTxOutcomeUnavailable:
        return STATUS_RM_DISCONNECTED_;
    }
    NTSTATUS recovery = tx->Tm ? __atomic_load_n(&tx->Tm->RecoveryStatus, __ATOMIC_ACQUIRE) : STATUS_SUCCESS;
    return NT_SUCCESS(recovery) ? STATUS_TRANSACTION_REQUEST_NOT_VALID_ : recovery;
}

NTSTATUS NTAPI TmCommitTransaction(PKTRANSACTION tx, BOOLEAN wait)
{
    NTSTATUS status = STATUS_TRANSACTION_REQUEST_NOT_VALID_;
    TmpAcquireTransactionMutex(tx);
    if (tx->SuperiorEnlistment && !(tx->Flags & (KTX_FLAG_COMMIT_REQUESTED | KTX_FLAG_COMMIT_FORWARDED))) {
        status = STATUS_TRANSACTION_SUPERIOR_EXISTS_;
    } else if (tx->Outcome == KTxOutcomeAborted) {
        status = STATUS_TRANSACTION_ALREADY_ABORTED_;
    } else if (tx->Outcome == KTxOutcomeCommitted) {
        status = tx->Tm && !(tx->Tm->Flags & KTM_FLAG_VOLATILE) ? STATUS_SUCCESS : STATUS_TRANSACTION_ALREADY_COMMITTED_;
    } else if ((tx->Flags & KTX_FLAG_COMMIT_FORWARDED) && !(tx->Flags & KTX_FLAG_COMMIT_REQUESTED)) {
        status = forward_commit(tx);
    } else {
        __atomic_or_fetch(&tx->Flags, KTX_FLAG_COMMIT_REQUESTED, __ATOMIC_SEQ_CST);
        if (tx->State != KTransactionActive) {
            NTSTATUS recovery = tx->Tm ? __atomic_load_n(&tx->Tm->RecoveryStatus, __ATOMIC_ACQUIRE) : STATUS_SUCCESS;
            if (!NT_SUCCESS(recovery))
                status = recovery;
            else if (tx->State == KTransactionPrepared && !tx->SuperiorEnlistment)
                status = TmpTxActionDoCommit(tx);
            else if (tx->State == KTransactionPreparing && !tx->PendingResponses)
                status = TmpTxActionDoPrepareComplete(tx);
            else if (tx->State == KTransactionPreparing || tx->State == KTransactionPrePreparing)
                status = STATUS_PENDING;
        } else if (!tx->Tm) {
            /* nothing ever enlisted: the transaction commits on the spot. */
            tx->State = KTransactionForgotten;
            tx->Outcome = KTxOutcomeCommitted;
            KeSetEvent(&tx->OutcomeEvent, 0, FALSE);
            finalize_transaction(tx);
            status = STATUS_SUCCESS;
        } else {
            BOOLEAN attempted;
            status = try_single_phase(tx, &attempted);
            if (NT_SUCCESS(status)) {
                if (!attempted) {
                    __atomic_or_fetch(&tx->Flags, KTX_FLAG_TWO_PHASE, __ATOMIC_SEQ_CST);
                    status = TmpTxActionDoPrePrepare(tx);
                }
                if (tx->State == KTransactionAborted || tx->Outcome == KTxOutcomeAborted)
                    status = STATUS_TRANSACTION_ALREADY_ABORTED_;
            }
        }
    }
    if (status != STATUS_PENDING || !wait)
        record_history(tx, 1, (ULONG)status);
    TmpReleaseTransactionMutex(tx);
    if (status == STATUS_PENDING && wait) {
        status = wait_for_outcome(tx, KTxOutcomeCommitted);
        TmpAcquireTransactionMutex(tx);
        record_history(tx, 1, (ULONG)status);
        TmpReleaseTransactionMutex(tx);
    }
    return status;
}

NTSTATUS NTAPI TmRollbackTransaction(PKTRANSACTION tx, BOOLEAN wait)
{
    NTSTATUS status;
    TmpAcquireTransactionMutex(tx);
    BOOLEAN can_roll_back = tx->State == KTransactionActive || tx->State == KTransactionPreparing ||
                            tx->State == KTransactionPrePreparing || tx->State == KTransactionPrePrepared ||
                            (tx->State == KTransactionPrepared && (tx->Flags & KTX_FLAG_COMMIT_REQUESTED));
    if (can_roll_back) {
        if (tx->Tm) {
            status = TmpTxActionDoRollback(tx);
        } else {
            tx->State = KTransactionForgotten;
            tx->Outcome = KTxOutcomeAborted;
            KeSetEvent(&tx->OutcomeEvent, 0, FALSE);
            finalize_transaction(tx);
            status = STATUS_SUCCESS;
        }
    } else if (tx->State == KTransactionAborted || tx->Outcome == KTxOutcomeAborted) {
        status = STATUS_SUCCESS;
    } else if (tx->State == KTransactionCommitted || tx->Outcome == KTxOutcomeCommitted) {
        status = STATUS_TRANSACTION_ALREADY_COMMITTED_;
    } else {
        status = STATUS_TRANSACTION_REQUEST_NOT_VALID_;
    }
    TmpReleaseTransactionMutex(tx);
    if (status == STATUS_PENDING && wait)
        return wait_for_outcome(tx, KTxOutcomeAborted);
    return status;
}

/* ------------------------------------------------------------ the rollback at the end of a timeout */

static void NTAPI rollback_work(PVOID parameter)
{
    TmRollbackTransaction(parameter, FALSE);
    ObDereferenceObject(parameter);
}

static void NTAPI rollback_dpc(PKDPC dpc, PVOID context, PVOID argument1, PVOID argument2)
{
    (void)dpc, (void)argument1, (void)argument2;
    PKTRANSACTION tx = context;
    tx->RollbackWorkItem.List.Flink = nullptr;
    tx->RollbackWorkItem.WorkerRoutine = rollback_work;
    tx->RollbackWorkItem.Parameter = tx;
    TmpQueueWorkItem(&tx->RollbackWorkItem, 1);
}

/* TmpScheduleRollback of tm.sys 26300: the timer holds a reference to the transaction while it is set. */
static NTSTATUS schedule_rollback(PKTRANSACTION tx)
{
    if (tx->Timeout.QuadPart) {
        if (!(tx->Flags & KTX_FLAG_TIMER_READY)) {
            KeInitializeTimer(&tx->RollbackTimer);
            KeInitializeDpc(&tx->RollbackDpc, rollback_dpc, tx);
            __atomic_or_fetch(&tx->Flags, KTX_FLAG_TIMER_READY, __ATOMIC_SEQ_CST);
        }
        if (tx->Flags & KTX_FLAG_TIMER_SET) {
            if (!KeCancelTimer(&tx->RollbackTimer))
                return STATUS_ROLLBACK_TIMER_EXPIRED_;
            ObDereferenceObject(tx);
        }
        ObReferenceObject(tx);
        __atomic_or_fetch(&tx->Flags, KTX_FLAG_TIMER_SET, __ATOMIC_SEQ_CST);
        KeSetTimer(&tx->RollbackTimer, tx->Timeout, &tx->RollbackDpc);
    } else if ((tx->Flags & KTX_FLAG_TIMER_SET) &&
               (KeCancelTimer(&tx->RollbackTimer) || KeRemoveQueueDpc(&tx->RollbackDpc))) {
        ObDereferenceObject(tx);
        __atomic_and_fetch(&tx->Flags, ~(ULONG)KTX_FLAG_TIMER_SET, __ATOMIC_SEQ_CST);
    }
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ freeze */

static BOOLEAN all_subordinates_available(PKTRANSACTION tx)
{
    BOOLEAN available = TRUE;
    for (PLIST_ENTRY entry = tx->EnlistmentHead.Flink; entry != &tx->EnlistmentHead; entry = entry->Flink) {
        PKENLISTMENT enlistment = CONTAINING_RECORD(entry, KENLISTMENT, NextSameTx);
        TmpLock(&enlistment->Mutex);
        if (enlistment->State == KEnlistmentRecovering)
            available = FALSE;
        TmpUnlock(&enlistment->Mutex);
    }
    return available;
}

/* a freeze counts the transactions that are in their commit, which it waits for. */
NTSTATUS TmpFreezeThawTransaction(PVOID object, PVOID context)
{
    PKTRANSACTION tx = object;
    TM_FREEZE *freeze = context;
    TmpAcquireTransactionMutex(tx);
    if (!freeze->Freeze) {
        __atomic_and_fetch(&tx->Flags, ~(ULONG)(KTX_FLAG_FROZEN | KTX_FLAG_COMMITTED_ACTIVE), __ATOMIC_SEQ_CST);
    } else if (!(tx->Flags & KTX_FLAG_FROZEN)) {
        __atomic_or_fetch(&tx->Flags, KTX_FLAG_FROZEN, __ATOMIC_SEQ_CST);
        if (tx->State == KTransactionCommitted && all_subordinates_available(tx)) {
            __atomic_or_fetch(&tx->Flags, KTX_FLAG_COMMITTED_ACTIVE, __ATOMIC_SEQ_CST);
            if (__atomic_add_fetch(freeze->CommittedActive, 1, __ATOMIC_SEQ_CST) == 1)
                KeResetEvent(freeze->Complete);
        }
    }
    TmpReleaseTransactionMutex(tx);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ the object */

/* TmInitializeTransaction of tm.sys 26300. the object is clear but for its state. */
static NTSTATUS initialize_transaction(PKTRANSACTION tx, PKTM tm, const GUID *uow, ULONG options,
                                       ULONG isolation_level, ULONG isolation_flags, const LARGE_INTEGER *timeout,
                                       PCUNICODE_STRING description)
{
    KeInitializeEvent(&tx->OutcomeEvent, NotificationEvent, FALSE);
    tx->cookie = 0xB00B0001;
    /* the reference the transaction holds on itself until it is finalized. */
    ObReferenceObject(tx);
    tx->State = KTransactionActive;
    tx->Outcome = KTxOutcomeUndetermined;
    tx->UOW = *uow;
    KeInitializeMutex(&tx->Mutex, 0);
    tx->TreeTx = tx;
    InitializeListHead(&tx->EnlistmentHead);
    KeInitializeEvent(&tx->PromotionCompletedEvent, NotificationEvent, FALSE);
    InitializeListHead(&tx->LsnOrderedEntry);
    InitializeListHead(&tx->PromotedEntry);
    KeInitializeMutex(&tx->DTCPrivateInformationMutex, 0);
    tx->IsolationLevel = isolation_level;
    tx->IsolationFlags = isolation_flags;
    NTSTATUS status = TmpDuplicateString(description, &tx->Description);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(tx);
        return status;
    }
    if (options & TRANSACTION_DO_NOT_PROMOTE)
        tx->Flags |= KTX_FLAG_DO_NOT_PROMOTE;

    if (tm) {
        TmpAcquireTxTable(tm);
        status = TmpInsertTxTransactionManager(tm, tx);
        TmpReleaseTxTable(tm);
    } else {
        tx->Flags |= KTX_FLAG_NO_TM_ROOT;
        status = TmpNamespaceInsert(&TmpTransactionsNamespace, nullptr, tx);
    }
    if (!NT_SUCCESS(status)) {
        tx->TmNamespaceLink.Expired = TRUE;
        tx->GlobalNamespaceLink.Expired = TRUE;
        ObDereferenceObject(tx);
        return status;
    }
    if (timeout) {
        tx->Timeout = *timeout;
        schedule_rollback(tx);
    }
    return STATUS_SUCCESS;
}

NTSTATUS TmpRestoreTransaction(PKTM tm, const GUID *id, PKTRANSACTION *result)
{
    PKTRANSACTION tx;
    NTSTATUS status = ObCreateObject(TmTransactionObjectType, nullptr, KernelMode, sizeof(*tx), (PVOID *)&tx);
    if (!NT_SUCCESS(status))
        return status;
    memset(tx, 0, sizeof(*tx));
    status = ObAssignSecurity(tx, nullptr, nullptr, KernelMode);
    if (NT_SUCCESS(status))
        status = initialize_transaction(tx, tm, id, 0, 0, 0, nullptr, nullptr);
    if (!NT_SUCCESS(status))
        ObDereferenceObject(tx);
    else
        *result = tx;
    return status;
}

/* A terminal UOW remains queryable without reinserting it into either live namespace. */
NTSTATUS TmpMaterializeOutcome(PKTM tm, const GUID *id, BOOLEAN committed, TM_SD *sd, PKTRANSACTION *result)
{
    PKTRANSACTION tx;
    NTSTATUS status = ObCreateObject(TmTransactionObjectType, nullptr, KernelMode, sizeof(*tx), (PVOID *)&tx);
    if (!NT_SUCCESS(status))
        return status;
    memset(tx, 0, sizeof(*tx));
    status = ObAssignSecurity(tx, nullptr, nullptr, KernelMode);
    if (NT_SUCCESS(status))
        status = ObStoreDefaultSecurity(tx, sd);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(tx);
        return status;
    }
    KeInitializeEvent(&tx->OutcomeEvent, NotificationEvent, TRUE);
    KeInitializeMutex(&tx->Mutex, 0);
    KeInitializeMutex(&tx->DTCPrivateInformationMutex, 0);
    InitializeListHead(&tx->EnlistmentHead);
    tx->cookie = 0xB00B0001;
    tx->TreeTx = tx;
    tx->UOW = *id;
    tx->Tm = tm;
    ObReferenceObject(tm);
    tx->State = KTransactionForgotten;
    tx->Flags = KTX_FLAG_FINALIZED | KTX_FLAG_RECOVERED_OUTCOME;
    tx->Outcome = committed ? KTxOutcomeCommitted : KTxOutcomeAborted;
    *result = tx;
    return STATUS_SUCCESS;
}

/* the last handle to a transaction that nobody committed rolls it back. */
static void close_transaction(PEPROCESS process, PVOID object, ULONG handle_count)
{
    (void)process;
    if (handle_count == 1)
        TmRollbackTransaction(object, FALSE);
}

static void delete_transaction(PVOID object)
{
    PKTRANSACTION tx = object;
    if (tx->State == KTransactionUninitialized)
        return;
    __atomic_or_fetch(&tx->Flags, KTX_FLAG_DELETING, __ATOMIC_SEQ_CST);
    if (TmpNamespaceIsLinked(&tx->TmNamespaceLink) && tx->Tm) {
        TmpNamespaceRemove(&tx->Tm->Transactions, tx->Tm, tx);
        tx->Tm = nullptr;
    }
    if (TmpNamespaceIsLinked(&tx->GlobalNamespaceLink))
        TmpNamespaceRemove(&TmpTransactionsNamespace, nullptr, tx);
    if (tx->Flags & KTX_FLAG_RECOVERED_OUTCOME)
        ObDereferenceObject(tx->Tm);
    TmpFreeString(&tx->Description);
    TmpFree(tx->DTCPrivateInformation);
    tx->DTCPrivateInformation = nullptr;
    tx->DTCPrivateInformationLength = 0;
}

void TmpInitializeTransactionType(void)
{
    OBJECT_TYPE_INITIALIZER init = {};
    init.PoolType = NonPagedPoolNx;
    init.ValidAccessMask = 0x1F007F;
    init.DefaultObjectSize = sizeof(KTRANSACTION);
    /* a wait on a transaction is a wait for its outcome. */
    init.Waitable = TRUE;
    init.PutSecurity = TmpPutSecurity;
    init.CloseProcedure = close_transaction;
    init.DeleteProcedure = delete_transaction;
    ObSetGenericMapping(&init, 0x120001, 0x12003E, 0x120018, 0x1F007F);
    TmTransactionObjectType = ObCreateObjectType(L"TmTx", &init);
}

/* ------------------------------------------------------------ services */

NTSTATUS NTAPI NtCreateTransaction(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, LPGUID uow,
                                   HANDLE tm_handle, ULONG options, ULONG isolation_level, ULONG isolation_flags,
                                   PLARGE_INTEGER timeout, PUNICODE_STRING description)
{
    KPROCESSOR_MODE mode = ExGetPreviousMode();
    UNICODE_STRING text = {};
    BOOLEAN has_text = FALSE;
    LARGE_INTEGER time = {};
    GUID id = {};
    TM_ATTRIBUTES captured = {};
    PKTM tm = nullptr;
    NTSTATUS status = TmpProbeHandle(mode, handle);
    if (NT_SUCCESS(status) && timeout)
        status = TmpCaptureValue(mode, timeout, &time, sizeof(time), 1);
    if (NT_SUCCESS(status) && uow)
        status = TmpCaptureValue(mode, uow, &id, sizeof(id), 4);
    if (NT_SUCCESS(status))
        status = TmpCaptureString(mode, description, &text, &has_text);
    if (!NT_SUCCESS(status))
        goto done;
    if (options > TRANSACTION_DO_NOT_PROMOTE || !access || (has_text && text.Length > MAX_DESCRIPTION_BYTES)) {
        status = STATUS_INVALID_PARAMETER;
        goto done;
    }
    if (tm_handle) {
        status = ObReferenceObjectByHandle(tm_handle, TRANSACTIONMANAGER_BIND_TRANSACTION,
                                           TmTransactionManagerObjectType, mode, (PVOID *)&tm, nullptr);
        if (!NT_SUCCESS(status))
            goto done;
    }
    status = TmpCaptureAttributes(mode, attributes, &captured);
    if (!NT_SUCCESS(status))
        goto done;
    PKTRANSACTION tx;
    status = ObCreateObject(TmTransactionObjectType, captured.Use, mode, sizeof(KTRANSACTION), (PVOID *)&tx);
    if (!NT_SUCCESS(status))
        goto done;
    memset(tx, 0, sizeof(*tx));
    if (!uow)
        TmpCreateGuid(&id);
    status = ObAssignSecurity(tx, captured.Use, nullptr, mode);
    if (NT_SUCCESS(status))
        status = initialize_transaction(tx, tm, &id, options, isolation_level, isolation_flags, timeout ? &time : nullptr,
                                    has_text ? &text : nullptr);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(tx);
        goto done;
    }
    HANDLE h;
    ObReferenceObject(tx);
    status = ObInsertObjectNamed(tx, captured.Use, access, mode, &h);
    if (!NT_SUCCESS(status)) {
        /* no handle came to be, so none will be closed: what the close of the last one does is done here. */
        TmRollbackTransaction(tx, FALSE);
    } else if (status != STATUS_OBJECT_NAME_EXISTS_) {
        NTSTATUS stored = TmpStoreHandle(mode, handle, h);
        if (!NT_SUCCESS(stored))
            status = stored;
    } else {
        /* the name was taken and the handle is to the transaction that has it. this one is not needed. */
        TmRollbackTransaction(tx, FALSE);
        NTSTATUS stored = TmpStoreHandle(mode, handle, h);
        if (!NT_SUCCESS(stored))
            status = stored;
    }
    ObDereferenceObject(tx);
done:
    if (tm)
        ObDereferenceObject(tm);
    TmpReleaseAttributes(&captured);
    TmpFreeString(&text);
    return status;
}

NTSTATUS NTAPI NtOpenTransaction(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, LPGUID uow,
                                 HANDLE tm_handle)
{
    KPROCESSOR_MODE mode = ExGetPreviousMode();
    GUID id;
    PKTM tm = nullptr;
    if (!access || !uow)
        return STATUS_INVALID_PARAMETER;
    NTSTATUS status = TmpProbeHandle(mode, handle);
    if (NT_SUCCESS(status))
        status = TmpCaptureValue(mode, uow, &id, sizeof(id), 4);
    if (!NT_SUCCESS(status))
        return status;
    ULONG flags = mode == KernelMode && attributes ? attributes->Attributes : 0;
    if (tm_handle) {
        status = ObReferenceObjectByHandle(tm_handle, TRANSACTIONMANAGER_QUERY_INFORMATION,
                                           TmTransactionManagerObjectType, mode, (PVOID *)&tm, nullptr);
        if (!NT_SUCCESS(status))
            return status;
    }
    if (tm && tm->State != KKtmOnline) {
        status = STATUS_TRANSACTIONMANAGER_NOT_ONLINE_;
    } else {
        PVOID tx;
        status = TmpNamespaceLookup(tm ? &tm->Transactions : &TmpTransactionsNamespace, &id, &tx);
        if (status == STATUS_OBJECT_NAME_NOT_FOUND && tm && !(tm->Flags & KTM_FLAG_VOLATILE))
            status = TmpJournalOpenOutcome(tm, &id, (PKTRANSACTION *)&tx);
        if (NT_SUCCESS(status)) {
            HANDLE h;
            status = TmpOpenByPointer(tx, flags, access, mode, &h);
            ObDereferenceObject(tx);
            if (NT_SUCCESS(status))
                status = TmpStoreHandle(mode, handle, h);
        }
    }
    if (tm)
        ObDereferenceObject(tm);
    return status == STATUS_OBJECT_NAME_NOT_FOUND ? STATUS_TRANSACTION_NOT_FOUND_ : status;
}

NTSTATUS NTAPI NtCommitTransaction(HANDLE handle, BOOLEAN wait)
{
    PKTRANSACTION tx;
    NTSTATUS status = ObReferenceObjectByHandle(handle, TRANSACTION_COMMIT | (wait ? SYNCHRONIZE : 0),
                                                TmTransactionObjectType, ExGetPreviousMode(), (PVOID *)&tx, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    status = TmCommitTransaction(tx, wait);
    ObDereferenceObject(tx);
    return status;
}

NTSTATUS NTAPI NtRollbackTransaction(HANDLE handle, BOOLEAN wait)
{
    PKTRANSACTION tx;
    NTSTATUS status = ObReferenceObjectByHandle(handle, TRANSACTION_ROLLBACK | (wait ? SYNCHRONIZE : 0),
                                                TmTransactionObjectType, ExGetPreviousMode(), (PVOID *)&tx, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    status = TmRollbackTransaction(tx, wait);
    ObDereferenceObject(tx);
    return status;
}

typedef struct TRANSACTION_PROPERTIES {
    ULONG IsolationLevel;
    ULONG IsolationFlags;
    LARGE_INTEGER Timeout;
    ULONG Outcome;
    ULONG DescriptionLength;
    WCHAR Description[4];
} TRANSACTION_PROPERTIES;
MIME_STATIC_ASSERT(sizeof(TRANSACTION_PROPERTIES) == 32, "TRANSACTION_PROPERTIES_INFORMATION");

typedef struct TRANSACTION_ENLISTMENT_PAIR {
    GUID EnlistmentId;
    GUID ResourceManagerId;
} TRANSACTION_ENLISTMENT_PAIR;

static void enlistment_pair(PKENLISTMENT enlistment, TRANSACTION_ENLISTMENT_PAIR *pair)
{
    TmpLock(&enlistment->Mutex);
    pair->EnlistmentId = enlistment->EnlistmentId;
    pair->ResourceManagerId = enlistment->ResourceManager->RmId;
    TmpUnlock(&enlistment->Mutex);
}

/* the answer of a class in pool, its status, and how much of it there is to copy and to report. */
static NTSTATUS query_transaction(PKTRANSACTION tx, ULONG klass, ULONG length, PVOID *answer, ULONG *copy,
                                  ULONG *written)
{
    *answer = nullptr;
    *copy = *written = 0;
    switch (klass) {
    case 0: {
        struct {
            GUID TransactionId;
            ULONG State;
            ULONG Outcome;
        } *basic = TmpAllocate(sizeof(*basic), TM_TAG('Q', 'i'));
        if (!basic)
            return STATUS_INSUFFICIENT_RESOURCES;
        basic->TransactionId = tx->UOW;
        basic->State = tx->State == KTransactionInDoubt ? 3 :
                       (tx->Outcome == KTxOutcomeCommitted || tx->Outcome == KTxOutcomeAborted) ? 2 : 1;
        basic->Outcome = tx->Outcome;
        *answer = basic;
        *copy = *written = sizeof(*basic);
        return STATUS_SUCCESS;
    }
    case 1: {
        if (length < sizeof(TRANSACTION_PROPERTIES))
            return STATUS_BUFFER_TOO_SMALL;
        ULONG text = tx->Description.Length, needed = offsetof(TRANSACTION_PROPERTIES, Description) + text;
        TRANSACTION_PROPERTIES *properties = TmpAllocate(needed > sizeof(*properties) ? needed : sizeof(*properties),
                                                         TM_TAG('Q', 'i'));
        if (!properties)
            return STATUS_INSUFFICIENT_RESOURCES;
        properties->IsolationLevel = tx->IsolationLevel;
        properties->IsolationFlags = tx->IsolationFlags;
        properties->Timeout = tx->Timeout;
        properties->Outcome = tx->Outcome;
        properties->DescriptionLength = text;
        if (text)
            memcpy(properties->Description, tx->Description.Buffer, text);
        *answer = properties;
        *written = needed > sizeof(*properties) ? needed : sizeof(*properties);
        *copy = length < *written ? length : *written;
        return length < needed ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
    }
    case 2: {
        if (length < sizeof(ULONG) + sizeof(TRANSACTION_ENLISTMENT_PAIR))
            return STATUS_BUFFER_TOO_SMALL;
        ULONG count = tx->EnlistmentCount - (tx->SuperiorEnlistment ? 1 : 0);
        ULONG needed = sizeof(ULONG) + (count ? count : 1) * sizeof(TRANSACTION_ENLISTMENT_PAIR);
        PUCHAR list = TmpAllocate(needed, TM_TAG('Q', 'i'));
        if (!list)
            return STATUS_INSUFFICIENT_RESOURCES;
        memcpy(list, &count, sizeof(count));
        ULONG at = sizeof(ULONG);
        for (PLIST_ENTRY entry = tx->EnlistmentHead.Flink; entry != &tx->EnlistmentHead; entry = entry->Flink) {
            PKENLISTMENT enlistment = CONTAINING_RECORD(entry, KENLISTMENT, NextSameTx);
            if (enlistment == tx->SuperiorEnlistment || at + sizeof(TRANSACTION_ENLISTMENT_PAIR) > needed)
                continue;
            TRANSACTION_ENLISTMENT_PAIR pair;
            enlistment_pair(enlistment, &pair);
            memcpy(list + at, &pair, sizeof(pair));
            at += sizeof(pair);
        }
        *answer = list;
        *written = needed;
        /* what does not fit is cut at a whole pair. */
        *copy = length < needed ? sizeof(ULONG) + (length - sizeof(ULONG)) / sizeof(TRANSACTION_ENLISTMENT_PAIR) *
                                                      sizeof(TRANSACTION_ENLISTMENT_PAIR)
                                : needed;
        return length < needed ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
    }
    case 3: {
        if (!tx->SuperiorEnlistment)
            return STATUS_TRANSACTION_NO_SUPERIOR_;
        TRANSACTION_ENLISTMENT_PAIR *pair = TmpAllocate(sizeof(*pair), TM_TAG('Q', 'i'));
        if (!pair)
            return STATUS_INSUFFICIENT_RESOURCES;
        enlistment_pair(tx->SuperiorEnlistment, pair);
        *answer = pair;
        *copy = *written = sizeof(*pair);
        return STATUS_SUCCESS;
    }
    }
    return STATUS_INVALID_INFO_CLASS;
}

NTSTATUS NTAPI NtQueryInformationTransaction(HANDLE handle, ULONG klass, PVOID information, ULONG length,
                                             PULONG return_length)
{
    KPROCESSOR_MODE mode = ExGetPreviousMode();
    if (klass > 3 && klass != 5)
        return STATUS_INVALID_INFO_CLASS;
    if ((klass == 0 && length != 24) || (klass == 3 && length != 32))
        return STATUS_INFO_LENGTH_MISMATCH;
    NTSTATUS status = TmpProbeWrite(mode, information, length, klass == 5 ? 1 : 4);
    if (NT_SUCCESS(status))
        status = TmpProbeUlong(mode, return_length);
    if (!NT_SUCCESS(status))
        return status;
    PKTRANSACTION tx;
    status = ObReferenceObjectByHandle(handle, TRANSACTION_QUERY_INFORMATION, TmTransactionObjectType, mode,
                                       (PVOID *)&tx, nullptr);
    if (!NT_SUCCESS(status))
        return status;

    PVOID answer = nullptr;
    ULONG copy = 0, written = 0;
    if (klass == 5) {
        /* what the distributed transaction coordinator keeps with the transaction. */
        TmpLock(&tx->DTCPrivateInformationMutex);
        written = tx->DTCPrivateInformationLength;
        if (length < written) {
            status = STATUS_BUFFER_TOO_SMALL;
        } else if (written) {
            answer = TmpAllocate(written, TM_TAG('Q', 'i'));
            if (answer) {
                memcpy(answer, tx->DTCPrivateInformation, written);
                copy = written;
            } else {
                status = STATUS_INSUFFICIENT_RESOURCES;
            }
        }
        TmpUnlock(&tx->DTCPrivateInformationMutex);
    } else {
        TmpAcquireTransactionMutex(tx);
        status = query_transaction(tx, klass, length, &answer, &copy, &written);
        TmpReleaseTransactionMutex(tx);
    }
    if (answer && copy) {
        NTSTATUS stored = TmpStore(mode, information, answer, copy);
        if (!NT_SUCCESS(stored))
            status = stored;
    }
    TmpFree(answer);
    ObDereferenceObject(tx);
    if (return_length)
        TmpStore(mode, return_length, &written, sizeof(written));
    return status;
}

/* TmpSetTransactionProperties of tm.sys 26300. a level, flags or timeout of zero leave what was there. */
static NTSTATUS set_properties(PKTRANSACTION tx, const TRANSACTION_PROPERTIES *properties, ULONG length)
{
    if (length < sizeof(*properties))
        return STATUS_INVALID_PARAMETER;
    ULONG text = properties->DescriptionLength;
    if (text > MAX_DESCRIPTION_BYTES || text + offsetof(TRANSACTION_PROPERTIES, Description) > length)
        return STATUS_INVALID_PARAMETER;
    if (!TmIsTransactionActive(tx) && tx->State != KTransactionRecovering)
        return STATUS_TRANSACTION_NOT_ACTIVE_;
    UNICODE_STRING given = {(USHORT)text, (USHORT)text, (PWSTR)properties->Description}, fresh;
    TmpAcquireTransactionMutex(tx);
    NTSTATUS status = TmpDuplicateString(&given, &fresh);
    if (NT_SUCCESS(status)) {
        UNICODE_STRING old = tx->Description;
        tx->Description = fresh;
        if (properties->Timeout.QuadPart)
            tx->Timeout = properties->Timeout;
        status = schedule_rollback(tx);
        if (NT_SUCCESS(status)) {
            if (properties->IsolationLevel)
                tx->IsolationLevel = properties->IsolationLevel;
            if (properties->IsolationFlags)
                tx->IsolationFlags = properties->IsolationFlags;
            TmpFreeString(&old);
        } else {
            TmpFreeString(&tx->Description);
            tx->Description = old;
        }
    }
    TmpReleaseTransactionMutex(tx);
    return status;
}

NTSTATUS NTAPI NtSetInformationTransaction(HANDLE handle, ULONG klass, PVOID information, ULONG length)
{
    KPROCESSOR_MODE mode = ExGetPreviousMode();
    if (klass != 1 && klass != 4 && klass != 5)
        return STATUS_INVALID_INFO_CLASS;
    if ((klass == 1 && length < sizeof(TRANSACTION_PROPERTIES)) || (klass == 4 && length != sizeof(HANDLE)))
        return STATUS_INFO_LENGTH_MISMATCH;
    if (klass == 5 && length > 0x400)
        return STATUS_PARAMETER_QUOTA_EXCEEDED_;
    if (klass == 5 && !length)
        return STATUS_INVALID_PARAMETER;
    PVOID copy;
    NTSTATUS status = TmpCaptureBuffer(mode, information, length, 1, &copy);
    if (!NT_SUCCESS(status))
        return status;
    PKTRANSACTION tx;
    status = ObReferenceObjectByHandle(handle, TRANSACTION_SET_INFORMATION, TmTransactionObjectType, mode,
                                       (PVOID *)&tx, nullptr);
    if (!NT_SUCCESS(status)) {
        TmpFree(copy);
        return status;
    }
    if (klass == 1) {
        status = set_properties(tx, copy, length);
    } else if (klass == 4) {
        /* the transaction is put into a transaction manager before anything enlists. */
        PKTM tm;
        HANDLE tm_handle;
        memcpy(&tm_handle, copy, sizeof(tm_handle));
        status = ObReferenceObjectByHandle(tm_handle, TRANSACTIONMANAGER_BIND_TRANSACTION,
                                           TmTransactionManagerObjectType, mode, (PVOID *)&tm, nullptr);
        if (NT_SUCCESS(status)) {
            TmpAcquireTxTable(tm);
            TmpAcquireTransactionMutex(tx);
            status = tx->Tm ? STATUS_INVALID_PARAMETER : TmpInsertTxTransactionManager(tm, tx);
            TmpReleaseTransactionMutex(tx);
            TmpReleaseTxTable(tm);
            ObDereferenceObject(tm);
        }
    } else {
        TmpLock(&tx->DTCPrivateInformationMutex);
        TmpFree(tx->DTCPrivateInformation);
        tx->DTCPrivateInformation = copy;
        tx->DTCPrivateInformationLength = length;
        copy = nullptr;
        TmpUnlock(&tx->DTCPrivateInformationMutex);
    }
    ObDereferenceObject(tx);
    TmpFree(copy);
    return status;
}
