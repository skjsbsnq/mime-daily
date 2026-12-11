#include "journal.h"

/* ------------------------------------------------------------ notifying enlistments */

static void set_state(PKENLISTMENT enlistment, ULONG notification, ULONG state)
{
    enlistment->State = state;
    enlistment->History[enlistment->NextHistory].Notification = notification;
    enlistment->History[enlistment->NextHistory].NewState = state;
    if (++enlistment->NextHistory >= RTL_NUMBER_OF(enlistment->History))
        enlistment->NextHistory = 0;
}

static void add_enlistment_counts(PKENLISTMENT enlistment)
{
    PKTRANSACTION tx = enlistment->Transaction;
    if (enlistment->NotificationMask & TRANSACTION_NOTIFY_PREPARE)
        tx->PrepareRequiredEnlistmentCount++;
    if (enlistment->Flags & KEN_FLAG_RECOVERABLE)
        tx->RecoverableEnlistmentCount++;
    if (enlistment->NotificationMask & TRANSACTION_NOTIFY_PREPREPARE)
        tx->PrePrepareRequiredEnlistmentCount++;
    if (((enlistment->NotificationMask & TRANSACTION_NOTIFY_COMMIT) &&
         !(enlistment->NotificationMask & TRANSACTION_NOTIFY_RM_DISCONNECTED)) ||
        (enlistment->Flags & KEN_FLAG_OUTCOME_REQUIRED)) {
        tx->OutcomeRequiredEnlistmentCount++;
        __atomic_or_fetch(&enlistment->Flags, KEN_FLAG_OUTCOME_REQUIRED, __ATOMIC_SEQ_CST);
    }
    tx->EnlistmentCount++;
}

static void remove_enlistment_counts(PKENLISTMENT enlistment)
{
    PKTRANSACTION tx = enlistment->Transaction;
    if (enlistment->Flags & KEN_FLAG_RECOVERABLE)
        tx->RecoverableEnlistmentCount--;
    if (enlistment->NotificationMask & TRANSACTION_NOTIFY_PREPARE)
        tx->PrepareRequiredEnlistmentCount--;
    if (enlistment->NotificationMask & TRANSACTION_NOTIFY_PREPREPARE)
        tx->PrePrepareRequiredEnlistmentCount--;
    if (enlistment->Flags & KEN_FLAG_OUTCOME_REQUIRED)
        tx->OutcomeRequiredEnlistmentCount--;
    tx->EnlistmentCount--;
}

/*
 * TmpFinalizeEnlistment of tm.sys 26300: the enlistment has nothing more to hear and leaves its transaction and
 * its resource manager. called with its mutex held, which is let go of meanwhile and held again on return.
 */
void TmpFinalizeEnlistment(PKENLISTMENT enlistment)
{
    PKTRANSACTION tx = enlistment->Transaction;
    PKRESOURCEMANAGER rm = enlistment->ResourceManager;
    if (__atomic_fetch_or(&enlistment->Flags, KEN_FLAG_FINALIZED, __ATOMIC_SEQ_CST) & KEN_FLAG_FINALIZED)
        return;
    TmpUnlock(&enlistment->Mutex);
    TmpAcquireTransactionMutex(tx);
    TmpLock(&rm->Mutex);
    remove_enlistment_counts(enlistment);
    if (enlistment->Flags & KEN_FLAG_SUPERIOR)
        tx->SuperiorEnlistment = nullptr;
    RemoveEntryList(&enlistment->NextSameTx);
    TmpNamespaceRemove(&rm->Enlistments, rm, enlistment);
    RemoveEntryList(&enlistment->NextSameRm);
    rm->EnlistmentCount--;
    /* the references of the two lists. the caller holds one of its own. */
    ObDereferenceObject(enlistment);
    ObDereferenceObject(enlistment);
    TmpUnlock(&rm->Mutex);
    TmpReleaseTransactionMutex(tx);
    TmpLock(&enlistment->Mutex);
    ObDereferenceObject(enlistment);
}

/* the states that end an enlistment once it was told: an abort, an outcome nobody knows, a superior's commit. */
static BOOLEAN state_is_final(PKENLISTMENT enlistment, ULONG state)
{
    if (state == KEnlistmentAborting || state == KEnlistmentOutcomeUnavailable)
        return TRUE;
    return (enlistment->Flags & KEN_FLAG_SUPERIOR) && state == KEnlistmentCommitted;
}

/* one enlistment, when it asked for the notification. the caller holds the mutex of the transaction. */
NTSTATUS TmpNotifyEnlistment(PKENLISTMENT enlistment, BOOLEAN notify, ULONG notification, BOOLEAN change_state,
                             ULONG state)
{
    NTSTATUS status = STATUS_SUCCESS;
    BOOLEAN final = FALSE;
    if (!(enlistment->NotificationMask & notification))
        return STATUS_SUCCESS;
    ObReferenceObject(enlistment);
    if (change_state) {
        TmpLock(&enlistment->Mutex);
        final = state_is_final(enlistment, state);
        set_state(enlistment, notification, state);
        TmpUnlock(&enlistment->Mutex);
    }
    if (notify)
        status = TmpSetNotificationResourceManager(enlistment->ResourceManager, enlistment, enlistment->Key,
                                                   notification, 0, nullptr);
    if (final && (!(enlistment->Flags & KEN_FLAG_RECOVERABLE) || state != KEnlistmentAborting)) {
        TmpLock(&enlistment->Mutex);
        TmpFinalizeEnlistment(enlistment);
        TmpUnlock(&enlistment->Mutex);
    }
    ObDereferenceObject(enlistment);
    return status;
}

/*
 * every enlistment but the superior that asked for the notification. the transaction then waits for as many
 * answers as it told enlistments. a kernel resource manager may answer from inside its routine, which can move the
 * transaction on before the walk is over: the walk stops then.
 */
NTSTATUS TmpNotifyAllEnlistmentsTransaction(PKTRANSACTION tx, ULONG notification, ULONG state)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG tx_state = tx->State;
    BOOLEAN final = state == KEnlistmentAborting || state == KEnlistmentOutcomeUnavailable;
    PLIST_ENTRY head = &tx->EnlistmentHead;
    tx->PendingResponses = 0;
    for (PLIST_ENTRY entry = head->Flink; entry != head; entry = entry->Flink) {
        PKENLISTMENT enlistment = CONTAINING_RECORD(entry, KENLISTMENT, NextSameTx);
        if (!(enlistment->Flags & KEN_FLAG_SUPERIOR) && (enlistment->NotificationMask & notification))
            tx->PendingResponses++;
    }
    ULONG count = tx->PendingResponses;
    if (!count)
        return STATUS_SUCCESS;
    PKENLISTMENT *targets = TmpAllocate((SIZE_T)count * sizeof(*targets), TM_TAG('N', 's'));
    if (!targets)
        return STATUS_INSUFFICIENT_RESOURCES;
    ULONG i = 0;
    for (PLIST_ENTRY entry = head->Flink; entry != head; entry = entry->Flink) {
        PKENLISTMENT en = CONTAINING_RECORD(entry, KENLISTMENT, NextSameTx);
        if (!(en->Flags & KEN_FLAG_SUPERIOR) && (en->NotificationMask & notification)) {
            ObReferenceObject(en);
            targets[i++] = en;
        }
    }
    /* A callback can close or answer another enlistment while we are delivering. */
    for (i = 0; i < count; ++i) {
        PKENLISTMENT en = targets[i];
        if (tx->State == tx_state && !(en->Flags & KEN_FLAG_FINALIZED)) {
            TmpLock(&en->Mutex);
            set_state(en, notification, state);
            TmpUnlock(&en->Mutex);
            NTSTATUS told = TmpSetNotificationResourceManager(en->ResourceManager, en, en->Key, notification, 0, nullptr);
            if (NT_SUCCESS(told) ? status == STATUS_SUCCESS : NT_SUCCESS(status))
                status = told;
            if (final && !(en->Flags & KEN_FLAG_RECOVERABLE)) {
                TmpLock(&en->Mutex);
                TmpFinalizeEnlistment(en);
                TmpUnlock(&en->Mutex);
            }
        }
        ObDereferenceObject(en);
    }
    TmpFree(targets);
    if (status == STATUS_SUCCESS && !final && tx->PendingResponses && tx->State == tx_state)
        status = STATUS_PENDING;
    return status;
}

/* ------------------------------------------------------------ answers of resource managers */

typedef NTSTATUS (*TM_ACTION)(PKTRANSACTION tx);

/* an answer is good for an enlistment in one state while its transaction is in another. */
typedef struct TM_RESPONSE {
    ULONG EnlistmentState;
    ULONG TransactionState;
    ULONG NewState;
    TM_ACTION Action;
    /* 1 ends the enlistment, 2 ends it when it did not ask to hear of the commit. */
    ULONG Finalize;
} TM_RESPONSE;

/* TmpProcessNotificationResponse of tm.sys 26300. the action runs once every enlistment that was told answered. */
static NTSTATUS process_response(PKENLISTMENT enlistment, PLARGE_INTEGER clock, const TM_RESPONSE *responses,
                                 ULONG count)
{
    PKTRANSACTION tx = enlistment->Transaction;
    PKRESOURCEMANAGER rm = enlistment->ResourceManager;
    const TM_RESPONSE *response = nullptr;
    NTSTATUS status = STATUS_SUCCESS;
    ObReferenceObject(tx);
    ObReferenceObject(enlistment);
    TmpAcquireTransactionMutex(tx);
    TmpLock(&enlistment->Mutex);
    for (ULONG i = 0; i < count && !response && !(enlistment->Flags & KEN_FLAG_SUPERIOR); i++)
        if (tx->State == responses[i].TransactionState && enlistment->State == responses[i].EnlistmentState)
            response = &responses[i];
    if (!response) {
        status = STATUS_TRANSACTION_NOT_REQUESTED_;
        TmpUnlock(&enlistment->Mutex);
    } else if (clock && !rm->Tm) {
        status = STATUS_TRANSACTIONMANAGER_NOT_ONLINE_;
        TmpUnlock(&enlistment->Mutex);
    } else {
        BOOLEAN ack = response->Finalize == 1 || response->NewState == KEnlistmentAborted ||
                      (response->Finalize == 2 && !(enlistment->NotificationMask & TRANSACTION_NOTIFY_COMMIT));
        if (ack)
            status = TmpJournalWrite(tx->Tm, &tx->UOW, TmLogAck, enlistment, nullptr, 0);
        if (!NT_SUCCESS(status)) {
            TmpUnlock(&enlistment->Mutex);
            goto done;
        }
        TmpAdjustVirtualClock(rm->Tm, clock);
        enlistment->State = response->NewState;
        if (ack)
            TmpFinalizeEnlistment(enlistment);
        TmpUnlock(&enlistment->Mutex);
        if (response->Action && tx->PendingResponses && !--tx->PendingResponses)
            status = response->Action(tx);
    }
done:
    TmpReleaseTransactionMutex(tx);
    ObDereferenceObject(tx);
    ObDereferenceObject(enlistment);
    return status;
}

NTSTATUS NTAPI TmPrePrepareComplete(PKENLISTMENT enlistment, PLARGE_INTEGER clock)
{
    static const TM_RESPONSE responses[] = {
        {KEnlistmentPrePreparing, KTransactionPrePreparing, KEnlistmentPrePrepared, TmpTxActionDoPrePrepareComplete, 2},
    };
    return process_response(enlistment, clock, responses, RTL_NUMBER_OF(responses));
}

NTSTATUS NTAPI TmPrepareComplete(PKENLISTMENT enlistment, PLARGE_INTEGER clock)
{
    static const TM_RESPONSE responses[] = {
        {KEnlistmentPreparing, KTransactionPreparing, KEnlistmentPrepared, TmpTxActionDoPrepareComplete, 0},
    };
    return process_response(enlistment, clock, responses, RTL_NUMBER_OF(responses));
}

NTSTATUS NTAPI TmCommitComplete(PKENLISTMENT enlistment, PLARGE_INTEGER clock)
{
    static const TM_RESPONSE responses[] = {
        {KEnlistmentDelegated, KTransactionDelegated, KEnlistmentCommitted, TmpTxActionDoCommitComplete, 1},
        {KEnlistmentCommittedNotify, KTransactionCommitted, KEnlistmentCommitted, TmpTxActionDoCommitComplete, 1},
    };
    return process_response(enlistment, clock, responses, RTL_NUMBER_OF(responses));
}

NTSTATUS NTAPI TmRollbackComplete(PKENLISTMENT enlistment, PLARGE_INTEGER clock)
{
    static const TM_RESPONSE responses[] = {
        {KEnlistmentDelegated, KTransactionDelegated, KEnlistmentAborted, TmpTxActionDoRollbackComplete, 1},
        {KEnlistmentAborting, KTransactionAborted, KEnlistmentAborted, TmpTxActionDoRollbackComplete, 0},
        {KEnlistmentAborting, KTransactionForgotten, KEnlistmentAborted, TmpTxActionDoRollbackComplete, 0},
    };
    return process_response(enlistment, clock, responses, RTL_NUMBER_OF(responses));
}

/* an enlistment that changed nothing drops out, whichever phase it was asked for. */
NTSTATUS NTAPI TmReadOnlyEnlistment(PKENLISTMENT enlistment, PLARGE_INTEGER clock)
{
    static const TM_RESPONSE responses[] = {
        {KEnlistmentPrePreparing, KTransactionPrePreparing, KEnlistmentReadOnly, TmpTxActionDoPrePrepareComplete, 1},
        {KEnlistmentPreparing, KTransactionPreparing, KEnlistmentReadOnly, TmpTxActionDoPrepareComplete, 1},
        {KEnlistmentPrePrepared, KTransactionPrePrepared, KEnlistmentReadOnly, nullptr, 1},
        {KEnlistmentActive, KTransactionActive, KEnlistmentReadOnly, nullptr, 1},
    };
    return process_response(enlistment, clock, responses, RTL_NUMBER_OF(responses));
}

/* the clock an answer carries needs a transaction manager to go to. */
static NTSTATUS take_clock(PKENLISTMENT enlistment, PLARGE_INTEGER clock)
{
    PKTM tm = enlistment->ResourceManager->Tm;
    if (clock && !tm)
        return STATUS_TRANSACTIONMANAGER_NOT_ONLINE_;
    TmpAdjustVirtualClock(tm, clock);
    return STATUS_SUCCESS;
}

/* the enlistment a single phase commit was handed to gives it back: the two phases run after all. */
NTSTATUS NTAPI TmSinglePhaseReject(PKENLISTMENT enlistment, PLARGE_INTEGER clock)
{
    PKTRANSACTION tx = enlistment->Transaction;
    NTSTATUS status = take_clock(enlistment, clock);
    if (!NT_SUCCESS(status))
        return status;
    TmpAcquireTransactionMutex(tx);
    TmpLock(&enlistment->Mutex);
    if (enlistment->State == KEnlistmentDelegated) {
        enlistment->State = KEnlistmentActive;
        tx->PendingResponses--;
        enlistment->NotificationMask &= ~(ULONG)TRANSACTION_NOTIFY_SINGLE_PHASE_COMMIT;
        TmpUnlock(&enlistment->Mutex);
        if (tx->Tm && (tx->Tm->Flags & KTM_FLAG_FROZEN))
            __atomic_or_fetch(&tx->Flags, KTX_FLAG_FROZEN, __ATOMIC_SEQ_CST);
        __atomic_or_fetch(&tx->Flags, KTX_FLAG_TWO_PHASE, __ATOMIC_SEQ_CST);
        tx->State = KTransactionActive;
        TmpTxActionDoPrePrepare(tx);
    } else {
        TmpUnlock(&enlistment->Mutex);
        status = STATUS_TRANSACTION_NOT_REQUESTED_;
    }
    TmpReleaseTransactionMutex(tx);
    return status;
}

/* a prepared enlistment that heard nothing asks for the outcome. */
NTSTATUS NTAPI TmRequestOutcomeEnlistment(PKENLISTMENT enlistment, PLARGE_INTEGER clock)
{
    PKTRANSACTION tx = enlistment->Transaction;
    NTSTATUS status = take_clock(enlistment, clock);
    if (!NT_SUCCESS(status))
        return status;
    status = STATUS_TRANSACTION_REQUEST_NOT_VALID_;
    TmpAcquireTransactionMutex(tx);
    TmpLock(&enlistment->Mutex);
    /* a manager made to lose progress answers the second asking with an abort of its own. */
    BOOLEAN corrupt = tx->Tm && (tx->Tm->Flags & KTM_FLAG_CORRUPT_FOR_PROGRESS);
    if (!(enlistment->Flags & KEN_FLAG_SUPERIOR)) {
        for (ULONG round = 1; round <= (corrupt ? 2u : 1u); round++)
            if (enlistment->State == KEnlistmentPrepared || enlistment->State == KEnlistmentInDoubt)
                status = TmpRequestOutcomeTransaction(tx, corrupt && round > 1);
    }
    TmpUnlock(&enlistment->Mutex);
    TmpReleaseTransactionMutex(tx);
    return status;
}

/* ------------------------------------------------------------ what a superior asks of the transaction */

NTSTATUS NTAPI TmPrePrepareEnlistment(PKENLISTMENT enlistment, PLARGE_INTEGER clock)
{
    PKTRANSACTION tx = enlistment->Transaction;
    NTSTATUS status = take_clock(enlistment, clock);
    if (!NT_SUCCESS(status))
        return status;
    TmpAcquireTransactionMutex(tx);
    if (!(enlistment->Flags & KEN_FLAG_SUPERIOR))
        status = STATUS_ENLISTMENT_NOT_SUPERIOR_;
    else if (!(enlistment->NotificationMask & TRANSACTION_NOTIFY_PREPREPARE_COMPLETE))
        status = STATUS_TRANSACTION_RESPONSE_NOT_ENLISTED_;
    else if (tx->State != KTransactionActive)
        status = STATUS_TRANSACTION_REQUEST_NOT_VALID_;
    else
        status = TmpTxActionDoPrePrepare(tx);
    TmpReleaseTransactionMutex(tx);
    return status;
}

NTSTATUS NTAPI TmPrepareEnlistment(PKENLISTMENT enlistment, PLARGE_INTEGER clock)
{
    PKTRANSACTION tx = enlistment->Transaction;
    NTSTATUS status = take_clock(enlistment, clock);
    if (!NT_SUCCESS(status))
        return status;
    TmpAcquireTransactionMutex(tx);
    if (!(enlistment->Flags & KEN_FLAG_SUPERIOR)) {
        status = STATUS_ENLISTMENT_NOT_SUPERIOR_;
    } else if (!(enlistment->NotificationMask & TRANSACTION_NOTIFY_PREPARE_COMPLETE) ||
               !(enlistment->NotificationMask & TRANSACTION_NOTIFY_COMMIT_COMPLETE)) {
        status = STATUS_TRANSACTION_RESPONSE_NOT_ENLISTED_;
    } else if (tx->Flags & KTX_FLAG_COMMIT_REQUESTED) {
        status = STATUS_TRANSACTION_REQUEST_NOT_VALID_;
    } else if (tx->State == KTransactionActive) {
        __atomic_or_fetch(&tx->Flags, KTX_FLAG_TWO_PHASE, __ATOMIC_SEQ_CST);
        status = TmpTxActionDoPrePrepare(tx);
    } else if (tx->State == KTransactionPrePrepared) {
        status = TmpTxActionDoPrepare(tx);
    } else {
        status = STATUS_TRANSACTION_REQUEST_NOT_VALID_;
    }
    TmpReleaseTransactionMutex(tx);
    return status;
}

/* the superior's commit decides: the enlistment no longer counts among those a recovery would wait for. */
static void superior_decided(PKENLISTMENT enlistment)
{
    TmpLock(&enlistment->Mutex);
    if (enlistment->Flags & KEN_FLAG_RECOVERABLE) {
        __atomic_and_fetch(&enlistment->Flags, ~(ULONG)KEN_FLAG_RECOVERABLE, __ATOMIC_SEQ_CST);
        enlistment->Transaction->RecoverableEnlistmentCount--;
    }
    TmpUnlock(&enlistment->Mutex);
}

NTSTATUS NTAPI TmCommitEnlistment(PKENLISTMENT enlistment, PLARGE_INTEGER clock)
{
    PKTRANSACTION tx = enlistment->Transaction;
    NTSTATUS status = take_clock(enlistment, clock);
    if (!NT_SUCCESS(status))
        return status;
    status = STATUS_TRANSACTION_REQUEST_NOT_VALID_;
    TmpAcquireTransactionMutex(tx);
    ObReferenceObject(tx);
    if (!(enlistment->Flags & KEN_FLAG_SUPERIOR)) {
        status = STATUS_ENLISTMENT_NOT_SUPERIOR_;
    } else if (!(enlistment->NotificationMask & TRANSACTION_NOTIFY_COMMIT_COMPLETE)) {
        status = STATUS_TRANSACTION_RESPONSE_NOT_ENLISTED_;
    } else if (tx->Flags & KTX_FLAG_COMMIT_REQUESTED) {
        /* a commit is under way. */
    } else if (tx->State == KTransactionDelegated) {
        status = STATUS_TRANSACTION_NOT_ACTIVE_;
    } else {
        NTSTATUS result = STATUS_TRANSACTION_REQUEST_NOT_VALID_;
        if (tx->State == KTransactionActive) {
            __atomic_or_fetch(&tx->Flags, KTX_FLAG_COMMIT_REQUESTED, __ATOMIC_SEQ_CST);
            superior_decided(enlistment);
            result = TmCommitTransaction(tx, FALSE);
        } else if (tx->State == KTransactionPrepared || tx->State == KTransactionInDoubt) {
            superior_decided(enlistment);
            result = TmpTxActionDoCommit(tx);
        }
        if (tx->Flags & KTX_FLAG_HEURISTIC)
            status = STATUS_HEURISTIC_DAMAGE_POSSIBLE_;
        else if (tx->State == KTransactionAborted || tx->Outcome == KTxOutcomeAborted)
            status = STATUS_TRANSACTION_ALREADY_ABORTED_;
        else
            status = result;
    }
    TmpReleaseTransactionMutex(tx);
    ObDereferenceObject(tx);
    return status;
}

/*
 * any enlistment may roll the transaction back while it has not prepared, and a superior until the outcome is
 * out. one that prepared and gives up anyway may have left damage, which the transaction remembers.
 */
NTSTATUS NTAPI TmRollbackEnlistment(PKENLISTMENT enlistment, PLARGE_INTEGER clock)
{
    PKTRANSACTION tx = enlistment->Transaction;
    BOOLEAN roll_back = FALSE;
    NTSTATUS status = take_clock(enlistment, clock);
    if (!NT_SUCCESS(status))
        return status;
    TmpAcquireTransactionMutex(tx);
    TmpLock(&enlistment->Mutex);
    if (enlistment->Flags & KEN_FLAG_SUPERIOR) {
        switch (tx->State) {
        case KTransactionActive:
        case KTransactionPreparing:
        case KTransactionPrepared:
        case KTransactionInDoubt:
        case KTransactionPrePreparing:
        case KTransactionPrePrepared:
            roll_back = TRUE;
            if (!(tx->Flags & KTX_FLAG_SUPERIOR_DISCONNECT))
                __atomic_or_fetch(&tx->Flags, KTX_FLAG_SUPERIOR_ROLLBACK, __ATOMIC_SEQ_CST);
        }
    } else {
        switch (enlistment->State) {
        case KEnlistmentActive:
        case KEnlistmentPreparing:
        case KEnlistmentDelegated:
        case KEnlistmentPrePreparing:
        case KEnlistmentPrePrepared:
            roll_back = TRUE;
            break;
        case KEnlistmentPrepared:
        case KEnlistmentCommittedNotify:
            __atomic_or_fetch(&tx->Flags, KTX_FLAG_HEURISTIC, __ATOMIC_SEQ_CST);
        }
    }
    TmpUnlock(&enlistment->Mutex);
    status = roll_back ? TmpTxActionDoRollback(tx) : STATUS_TRANSACTION_REQUEST_NOT_VALID_;
    TmpReleaseTransactionMutex(tx);
    return status;
}

/* ------------------------------------------------------------ recovery and the key */

/* an enlistment opened again by its resource manager is told where its transaction stands. */
NTSTATUS NTAPI TmRecoverEnlistment(PKENLISTMENT enlistment, PVOID key)
{
    PKTRANSACTION tx = enlistment->Transaction;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG notification = 0, state = 0;
    TmpAcquireTransactionMutex(tx);
    TmpLock(&enlistment->Mutex);
    enlistment->Key = key;
    if (enlistment->State != KEnlistmentCommitted && enlistment->State != KEnlistmentCommittedNotify &&
        enlistment->State != KEnlistmentRecovering) {
        status = STATUS_TRANSACTION_REQUEST_NOT_VALID_;
    } else if (tx->SuperiorEnlistment == enlistment) {
        if (tx->State == KTransactionAborted)
            notification = TRANSACTION_NOTIFY_ROLLBACK, state = KEnlistmentAborting;
        else if (tx->State == KTransactionInDoubt)
            notification = TRANSACTION_NOTIFY_RECOVER_QUERY, state = KEnlistmentPrepared;
        else if (tx->State == KTransactionCommitted)
            notification = TRANSACTION_NOTIFY_COMMIT_COMPLETE, state = KEnlistmentCommitted;
    } else if (tx->State == KTransactionCommitted) {
        notification = TRANSACTION_NOTIFY_COMMIT, state = KEnlistmentCommittedNotify;
    } else if (tx->State == KTransactionAborted) {
        notification = TRANSACTION_NOTIFY_ROLLBACK, state = KEnlistmentAborting;
    } else if (tx->State == KTransactionPrepared || tx->State == KTransactionInDoubt) {
        notification = TRANSACTION_NOTIFY_INDOUBT, state = KEnlistmentPrepared;
    }
    TmpUnlock(&enlistment->Mutex);
    if (notification) {
        TmpLock(&enlistment->Mutex);
        set_state(enlistment, notification, state);
        TmpUnlock(&enlistment->Mutex);
        status = TmpSetNotificationResourceManager(enlistment->ResourceManager, enlistment, key, notification, 0, nullptr);
    } else if (NT_SUCCESS(status)) {
        status = STATUS_TRANSACTION_NOT_REQUESTED_;
    }
    TmpReleaseTransactionMutex(tx);
    return status;
}

/* the key is the resource manager's own context, which it counts the uses of. */
NTSTATUS NTAPI TmReferenceEnlistmentKey(PKENLISTMENT enlistment, PVOID *key)
{
    NTSTATUS status = STATUS_SUCCESS;
    if (!key)
        return STATUS_INVALID_PARAMETER;
    TmpLock(&enlistment->Mutex);
    if (!enlistment->KeyRefCount) {
        status = STATUS_UNSUCCESSFUL;
    } else if (enlistment->KeyRefCount == 0xFFFFFFFF) {
        status = STATUS_INSUFFICIENT_RESOURCES;
    } else {
        enlistment->KeyRefCount++;
        *key = enlistment->Key;
    }
    TmpUnlock(&enlistment->Mutex);
    return status;
}

NTSTATUS NTAPI TmDereferenceEnlistmentKey(PKENLISTMENT enlistment, PBOOLEAN last)
{
    NTSTATUS status = STATUS_SUCCESS;
    TmpLock(&enlistment->Mutex);
    if (!enlistment->KeyRefCount)
        status = STATUS_UNSUCCESSFUL;
    else if (!--enlistment->KeyRefCount || last)
        if (last)
            *last = !enlistment->KeyRefCount;
    TmpUnlock(&enlistment->Mutex);
    return status;
}

/* ------------------------------------------------------------ the object */

/* the single phase commit was with this enlistment when its resource manager went away. */
static void delegate_disconnect(PKENLISTMENT enlistment)
{
    PKTRANSACTION tx = enlistment->Transaction;
    ObReferenceObject(tx);
    ObReferenceObject(enlistment);
    TmpAcquireTransactionMutex(tx);
    TmpLock(&enlistment->Mutex);
    enlistment->State = KEnlistmentDelegatedDisconnected;
    TmpFinalizeEnlistment(enlistment);
    tx->PendingResponses--;
    TmpUnlock(&enlistment->Mutex);
    TmpTxActionDoDelegateDisconnect(tx);
    TmpReleaseTransactionMutex(tx);
    ObDereferenceObject(tx);
    ObDereferenceObject(enlistment);
}

/*
 * TmpRmDisconnectTransaction of tm.sys 26300: the enlistment lost its resource manager. a transaction whose
 * superior goes after the prepare is in doubt. any other is rolled back when that is still possible.
 */
void TmpRmDisconnectTransaction(PKENLISTMENT enlistment)
{
    PKTRANSACTION tx = enlistment->Transaction;
    BOOLEAN superior = (enlistment->Flags & KEN_FLAG_SUPERIOR) != 0;
    TmpAcquireTransactionMutex(tx);
    if (superior)
        __atomic_or_fetch(&tx->Flags, KTX_FLAG_SUPERIOR_DISCONNECT, __ATOMIC_SEQ_CST);
    if (superior && (tx->State == KTransactionPrepared || tx->State == KTransactionInDoubt))
        tx->State = KTransactionInDoubt;
    else if (enlistment->State == KEnlistmentDelegated)
        delegate_disconnect(enlistment);
    else
        TmRollbackEnlistment(enlistment, nullptr);
    if (superior)
        __atomic_and_fetch(&tx->Flags, ~(ULONG)KTX_FLAG_SUPERIOR_DISCONNECT, __ATOMIC_SEQ_CST);
    TmpReleaseTransactionMutex(tx);
}

static void enlistment_last_close(PKENLISTMENT enlistment)
{
    ObReferenceObject(enlistment);
    TmpRmDisconnectTransaction(enlistment);
    enlistment->State = KEnlistmentRecovering;
    ObDereferenceObject(enlistment);
}

static void close_enlistment(PEPROCESS process, PVOID object, ULONG handle_count)
{
    (void)process;
    if (handle_count == 1)
        enlistment_last_close(object);
}

static void delete_enlistment(PVOID object)
{
    PKENLISTMENT enlistment = object;
    __atomic_or_fetch(&enlistment->Flags, KEN_FLAG_DELETING, __ATOMIC_SEQ_CST);
    if (enlistment->State == KEnlistmentUninitialized)
        return;
    if (!(enlistment->Flags & KEN_FLAG_FINAL_NOTIFICATION_USED))
        TmpFree(enlistment->FinalNotification);
    enlistment->FinalNotification = nullptr;
    TmpFree(enlistment->RecoveryInformation);
    enlistment->RecoveryInformation = nullptr;
    ObDereferenceObject(enlistment->Transaction);
    ObDereferenceObject(enlistment->ResourceManager);
}

void TmpInitializeEnlistmentType(void)
{
    OBJECT_TYPE_INITIALIZER init = {};
    init.PoolType = NonPagedPoolNx;
    init.ValidAccessMask = 0xF001F;
    init.DefaultObjectSize = sizeof(KENLISTMENT);
    init.PutSecurity = TmpPutSecurity;
    init.CloseProcedure = close_enlistment;
    init.DeleteProcedure = delete_enlistment;
    ObSetGenericMapping(&init, 0x20001, 0x2001E, 0x2001C, 0xF001F);
    TmEnlistmentObjectType = ObCreateObjectType(L"TmEn", &init);
}

/*
 * what an enlistment may ask to hear. a superior drives the phases and hears their ends, so it cannot ask for the
 * phases themselves. any other must take the rollback, and a commit or a preprepare, and can only prepare what it
 * also commits.
 */
static BOOLEAN mask_is_valid(ULONG options, ULONG mask)
{
    if (!(mask & TRANSACTION_NOTIFY_ROLLBACK))
        return FALSE;
    if (options & ENLISTMENT_SUPERIOR)
        return !(mask & (TRANSACTION_NOTIFY_PREPREPARE | TRANSACTION_NOTIFY_PREPARE | TRANSACTION_NOTIFY_COMMIT |
                         TRANSACTION_NOTIFY_SINGLE_PHASE_COMMIT));
    if (mask & (TRANSACTION_NOTIFY_PREPREPARE_COMPLETE | TRANSACTION_NOTIFY_PREPARE_COMPLETE |
                TRANSACTION_NOTIFY_COMMIT_COMPLETE | TRANSACTION_NOTIFY_ROLLBACK_COMPLETE |
                TRANSACTION_NOTIFY_TM_ONLINE | TRANSACTION_NOTIFY_COMMIT_REQUEST))
        return FALSE;
    if ((mask & TRANSACTION_NOTIFY_PREPARE) && !(mask & TRANSACTION_NOTIFY_COMMIT))
        return FALSE;
    if ((mask & TRANSACTION_NOTIFY_SINGLE_PHASE_COMMIT) && !(mask & TRANSACTION_NOTIFY_PREPARE))
        return FALSE;
    return (mask & (TRANSACTION_NOTIFY_COMMIT | TRANSACTION_NOTIFY_PREPREPARE)) != 0;
}

/*
 * TmpInitializeEnlistment of tm.sys 26300. the transaction joins the transaction manager of the first resource
 * manager that enlists in it. the object is clear, and its state stays clear until it holds its references.
 */
static NTSTATUS initialize_enlistment(PKENLISTMENT enlistment, PKRESOURCEMANAGER rm, PKTRANSACTION tx, ULONG options,
                                      ULONG mask, PVOID key, const GUID *recovered)
{
    BOOLEAN superior = (options & ENLISTMENT_SUPERIOR) != 0;
    if (!mask_is_valid(options, mask))
        return STATUS_INVALID_PARAMETER;
    KTMNOTIFICATION_PACKET *final = TmpAllocate(sizeof(*final), TM_TAG('F', 'N'));
    if (!final)
        return STATUS_INSUFFICIENT_RESOURCES;
    enlistment->State = KEnlistmentInitialized;
    enlistment->cookie = 0xB00B0003;
    enlistment->ResourceManager = rm;
    ObReferenceObject(rm);
    enlistment->Transaction = tx;
    ObReferenceObject(tx);
    enlistment->Key = key;
    enlistment->KeyRefCount = 1;
    enlistment->NotificationMask = mask;
    enlistment->FinalNotification = final;
    if (recovered)
        enlistment->EnlistmentId = *recovered;
    else
        TmpCreateGuid(&enlistment->EnlistmentId);
    KeInitializeMutex(&enlistment->Mutex, 0);

    TmpLock(&rm->Mutex);
    PKTM tm = rm->Tm;
    BOOLEAN online = tm && (rm->State != KResourceManagerOffline || tm->State == KKtmRecovering);
    if (online)
        ObReferenceObject(tm);
    TmpUnlock(&rm->Mutex);
    if (!online)
        return STATUS_TRANSACTIONMANAGER_NOT_ONLINE_;

    NTSTATUS status;
    BOOLEAN rm_locked = FALSE;
    TmpAcquireTxTable(tm);
    TmpAcquireTransactionMutex(tx);
    if (tm->State == KKtmOffline) {
        status = STATUS_TRANSACTIONMANAGER_NOT_ONLINE_;
        goto done;
    }
    if (!TmIsTransactionActive(tx) && tx->State != KTransactionRecovering) {
        status = STATUS_TRANSACTION_NOT_ACTIVE_;
        goto done;
    }
    /* the preprepare phase started without this enlistment. */
    if (tx->State != KTransactionActive && (mask & TRANSACTION_NOTIFY_PREPREPARE)) {
        status = STATUS_TRANSACTION_MUST_WRITETHROUGH_;
        goto done;
    }
    if (!tx->Tm) {
        status = TmpInsertTxTransactionManager(tm, tx);
        if (!NT_SUCCESS(status))
            goto done;
    } else if (tx->Tm != tm) {
        /*
         * tm.sys links the two transaction managers here, through a transaction of its own in the second one and
         * the resource manager each manager keeps for this. that machinery is not written.
         */
        status = STATUS_NOT_SUPPORTED;
        goto done;
    }
    if (superior) {
        if (tx->SuperiorEnlistment) {
            status = tx->Flags & KTX_FLAG_NO_TM_ROOT ? STATUS_TRANSACTION_SUPERIOR_EXISTS_
                                                     : STATUS_TRANSACTION_NOT_ROOT_;
            goto done;
        }
        if ((rm->Flags & KRM_FLAG_VOLATILE) && !(tx->Tm->Flags & KTM_FLAG_VOLATILE)) {
            status = STATUS_TM_VOLATILE_;
            goto done;
        }
    }
    TmpLock(&rm->Mutex);
    rm_locked = TRUE;
    if (rm->State == KResourceManagerOffline && tm->State != KKtmRecovering) {
        status = STATUS_TRANSACTIONMANAGER_NOT_ONLINE_;
        goto done;
    }
    status = TmpNamespaceInsert(&rm->Enlistments, rm, enlistment);
    if (!NT_SUCCESS(status))
        goto done;
    if (superior)
        enlistment->Flags |= KEN_FLAG_SUPERIOR;
    if (!recovered) {
        status = TmpJournalRegister(tm, &tx->UOW, TmLogEnlist, enlistment, enlistment, nullptr, 0);
        if (!NT_SUCCESS(status)) {
            TmpNamespaceRemove(&rm->Enlistments, rm, enlistment);
            goto done;
        }
    }
    InsertTailList(&rm->EnlistmentHead, &enlistment->NextSameRm);
    rm->EnlistmentCount++;
    enlistment->State = KEnlistmentActive;
    if (superior) {
        enlistment->Flags |= KEN_FLAG_SUPERIOR;
        tx->SuperiorEnlistment = enlistment;
        if ((tx->Flags & KTX_FLAG_NO_TM_ROOT) && (mask & TRANSACTION_NOTIFY_COMMIT_REQUEST))
            __atomic_or_fetch(&tx->Flags, KTX_FLAG_COMMIT_FORWARDED, __ATOMIC_SEQ_CST);
    }
    if (tm->Flags & KTM_FLAG_FROZEN)
        __atomic_or_fetch(&tx->Flags, KTX_FLAG_FROZEN, __ATOMIC_SEQ_CST);
    if (!(rm->Flags & KRM_FLAG_VOLATILE))
        enlistment->Flags |= KEN_FLAG_RECOVERABLE;
    add_enlistment_counts(enlistment);
    /* the one that takes a single phase commit is asked first. */
    if (mask & TRANSACTION_NOTIFY_SINGLE_PHASE_COMMIT)
        InsertHeadList(&tx->EnlistmentHead, &enlistment->NextSameTx);
    else
        InsertTailList(&tx->EnlistmentHead, &enlistment->NextSameTx);
    /* held until the enlistment is finalized: one for each list and one for the names of the resource manager. */
    ObReferenceObject(enlistment);
    ObReferenceObject(enlistment);
    ObReferenceObject(enlistment);
done:
    if (rm_locked)
        TmpUnlock(&rm->Mutex);
    TmpReleaseTransactionMutex(tx);
    TmpReleaseTxTable(tm);
    ObDereferenceObject(tm);
    return status;
}

NTSTATUS TmpRestoreEnlistment(PKTRANSACTION tx, PKRESOURCEMANAGER rm, const GUID *id, ULONG options, ULONG mask,
                              const void *data, ULONG length, TM_SD *sd)
{
    PKENLISTMENT en;
    NTSTATUS status = ObCreateObject(TmEnlistmentObjectType, nullptr, KernelMode, sizeof(*en), (PVOID *)&en);
    if (!NT_SUCCESS(status))
        return status;
    memset(en, 0, sizeof(*en));
    status = ObAssignSecurity(en, nullptr, nullptr, KernelMode);
    if (NT_SUCCESS(status))
        status = ObStoreDefaultSecurity(en, sd);
    if (NT_SUCCESS(status))
        status = initialize_enlistment(en, rm, tx, options, mask, nullptr, id);
    if (NT_SUCCESS(status)) {
        en->State = KEnlistmentRecovering;
        if (length) {
            en->RecoveryInformation = TmpAllocate(length, TM_TAG('J','I'));
            if (!en->RecoveryInformation)
                status = STATUS_INSUFFICIENT_RESOURCES;
            else {
                memcpy(en->RecoveryInformation, data, length);
                en->RecoveryInformationLength = length;
            }
        }
    }
    ObDereferenceObject(en);
    return status;
}

NTSTATUS NTAPI TmCreateEnlistment(PHANDLE handle, KPROCESSOR_MODE mode, ACCESS_MASK access,
                                  POBJECT_ATTRIBUTES attributes, PKRESOURCEMANAGER rm, PKTRANSACTION tx, ULONG options,
                                  ULONG mask, PVOID key)
{
    if (options > ENLISTMENT_SUPERIOR || (mask & 0xC0000000))
        return STATUS_INVALID_PARAMETER;
    TM_ATTRIBUTES captured;
    NTSTATUS status = TmpCaptureAttributes(mode, attributes, &captured);
    if (!NT_SUCCESS(status))
        return status;
    PKENLISTMENT enlistment;
    status = ObCreateObject(TmEnlistmentObjectType, captured.Use, mode, sizeof(*enlistment), (PVOID *)&enlistment);
    if (NT_SUCCESS(status)) {
        memset(enlistment, 0, sizeof(*enlistment));
        status = ObAssignSecurity(enlistment, captured.Use, nullptr, mode);
        if (NT_SUCCESS(status))
            status = initialize_enlistment(enlistment, rm, tx, options, mask, key, nullptr);
        if (!NT_SUCCESS(status)) {
            ObDereferenceObject(enlistment);
        } else {
            HANDLE h;
            ObReferenceObject(enlistment);
            status = ObInsertObjectNamed(enlistment, captured.Use, access, mode, &h);
            if (!NT_SUCCESS(status) || status == STATUS_OBJECT_NAME_EXISTS_) {
                /* no handle to this one came to be: what the close of the last one does is done here. */
                enlistment_last_close(enlistment);
            } else {
                __atomic_or_fetch(&enlistment->Flags, KEN_FLAG_HANDLE_CREATED, __ATOMIC_SEQ_CST);
            }
            if (NT_SUCCESS(status)) {
                NTSTATUS stored = TmpStoreHandle(mode, handle, h);
                if (!NT_SUCCESS(stored))
                    status = stored;
            }
            ObDereferenceObject(enlistment);
        }
    }
    TmpReleaseAttributes(&captured);
    return status;
}

/* ------------------------------------------------------------ services */

NTSTATUS NTAPI NtCreateEnlistment(PHANDLE handle, ACCESS_MASK access, HANDLE rm_handle, HANDLE tx_handle,
                                  POBJECT_ATTRIBUTES attributes, ULONG options, ULONG mask, PVOID key)
{
    KPROCESSOR_MODE mode = ExGetPreviousMode();
    PKRESOURCEMANAGER rm;
    PKTRANSACTION tx;
    NTSTATUS status = TmpProbeHandle(mode, handle);
    if (!NT_SUCCESS(status))
        return status;
    status = ObReferenceObjectByHandle(rm_handle, RESOURCEMANAGER_ENLIST, TmResourceManagerObjectType, mode,
                                       (PVOID *)&rm, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    status = ObReferenceObjectByHandle(tx_handle, TRANSACTION_ENLIST, TmTransactionObjectType, mode, (PVOID *)&tx,
                                       nullptr);
    if (NT_SUCCESS(status)) {
        status = TmCreateEnlistment(handle, mode, access, attributes, rm, tx, options, mask, key);
        ObDereferenceObject(tx);
    }
    ObDereferenceObject(rm);
    return status;
}

NTSTATUS NTAPI NtOpenEnlistment(PHANDLE handle, ACCESS_MASK access, HANDLE rm_handle, LPGUID guid,
                                POBJECT_ATTRIBUTES attributes)
{
    KPROCESSOR_MODE mode = ExGetPreviousMode();
    GUID id;
    if (!access || !guid)
        return STATUS_INVALID_PARAMETER;
    NTSTATUS status = TmpProbeHandle(mode, handle);
    if (NT_SUCCESS(status))
        status = TmpCaptureValue(mode, guid, &id, sizeof(id), 4);
    if (!NT_SUCCESS(status))
        return status;
    ULONG flags = mode == KernelMode && attributes ? attributes->Attributes : 0;
    PKRESOURCEMANAGER rm;
    status = ObReferenceObjectByHandle(rm_handle, RESOURCEMANAGER_QUERY_INFORMATION, TmResourceManagerObjectType, mode,
                                       (PVOID *)&rm, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    PVOID enlistment;
    status = TmpNamespaceLookup(&rm->Enlistments, &id, &enlistment);
    if (status == STATUS_OBJECT_NAME_NOT_FOUND)
        status = STATUS_ENLISTMENT_NOT_FOUND_;
    if (NT_SUCCESS(status)) {
        HANDLE h;
        status = TmpOpenByPointer(enlistment, flags, access, mode, &h);
        ObDereferenceObject(enlistment);
        if (NT_SUCCESS(status))
            status = TmpStoreHandle(mode, handle, h);
    }
    ObDereferenceObject(rm);
    return status;
}

typedef NTSTATUS(NTAPI *TM_ENLISTMENT_ROUTINE)(PKENLISTMENT enlistment, PLARGE_INTEGER clock);

/* the services of an enlistment that take the clock of the caller's transaction manager and nothing else. */
static NTSTATUS enlistment_service(HANDLE handle, PLARGE_INTEGER clock, ACCESS_MASK access,
                                   TM_ENLISTMENT_ROUTINE routine)
{
    KPROCESSOR_MODE mode = ExGetPreviousMode();
    LARGE_INTEGER time;
    if (clock) {
        NTSTATUS status = TmpCaptureValue(mode, clock, &time, sizeof(time), 1);
        if (!NT_SUCCESS(status))
            return status;
    }
    PKENLISTMENT enlistment;
    NTSTATUS status = ObReferenceObjectByHandle(handle, access, TmEnlistmentObjectType, mode, (PVOID *)&enlistment,
                                                nullptr);
    if (!NT_SUCCESS(status))
        return status;
    status = routine(enlistment, clock ? &time : nullptr);
    ObDereferenceObject(enlistment);
    return status;
}

NTSTATUS NTAPI NtPrePrepareComplete(HANDLE handle, PLARGE_INTEGER clock)
{
    return enlistment_service(handle, clock, ENLISTMENT_SUBORDINATE_RIGHTS, TmPrePrepareComplete);
}

NTSTATUS NTAPI NtPrepareComplete(HANDLE handle, PLARGE_INTEGER clock)
{
    return enlistment_service(handle, clock, ENLISTMENT_SUBORDINATE_RIGHTS, TmPrepareComplete);
}

NTSTATUS NTAPI NtCommitComplete(HANDLE handle, PLARGE_INTEGER clock)
{
    return enlistment_service(handle, clock, ENLISTMENT_SUBORDINATE_RIGHTS, TmCommitComplete);
}

NTSTATUS NTAPI NtRollbackComplete(HANDLE handle, PLARGE_INTEGER clock)
{
    return enlistment_service(handle, clock, ENLISTMENT_SUBORDINATE_RIGHTS, TmRollbackComplete);
}

NTSTATUS NTAPI NtReadOnlyEnlistment(HANDLE handle, PLARGE_INTEGER clock)
{
    return enlistment_service(handle, clock, ENLISTMENT_SUBORDINATE_RIGHTS, TmReadOnlyEnlistment);
}

NTSTATUS NTAPI NtSinglePhaseReject(HANDLE handle, PLARGE_INTEGER clock)
{
    return enlistment_service(handle, clock, ENLISTMENT_SUBORDINATE_RIGHTS, TmSinglePhaseReject);
}

NTSTATUS NTAPI NtRollbackEnlistment(HANDLE handle, PLARGE_INTEGER clock)
{
    return enlistment_service(handle, clock, ENLISTMENT_SUBORDINATE_RIGHTS, TmRollbackEnlistment);
}

NTSTATUS NTAPI NtPrePrepareEnlistment(HANDLE handle, PLARGE_INTEGER clock)
{
    return enlistment_service(handle, clock, ENLISTMENT_SUPERIOR_RIGHTS, TmPrePrepareEnlistment);
}

NTSTATUS NTAPI NtPrepareEnlistment(HANDLE handle, PLARGE_INTEGER clock)
{
    return enlistment_service(handle, clock, ENLISTMENT_SUPERIOR_RIGHTS, TmPrepareEnlistment);
}

NTSTATUS NTAPI NtCommitEnlistment(HANDLE handle, PLARGE_INTEGER clock)
{
    return enlistment_service(handle, clock, ENLISTMENT_SUPERIOR_RIGHTS, TmCommitEnlistment);
}

NTSTATUS NTAPI NtRecoverEnlistment(HANDLE handle, PVOID key)
{
    PKENLISTMENT enlistment;
    NTSTATUS status = ObReferenceObjectByHandle(handle, ENLISTMENT_RECOVER, TmEnlistmentObjectType,
                                                ExGetPreviousMode(), (PVOID *)&enlistment, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    status = TmRecoverEnlistment(enlistment, key);
    ObDereferenceObject(enlistment);
    return status;
}

NTSTATUS NTAPI NtQueryInformationEnlistment(HANDLE handle, ULONG klass, PVOID information, ULONG length,
                                            PULONG return_length)
{
    KPROCESSOR_MODE mode = ExGetPreviousMode();
    if (klass > 2)
        return STATUS_INVALID_INFO_CLASS;
    if (klass != 1 && length != 3 * sizeof(GUID))
        return STATUS_INFO_LENGTH_MISMATCH;
    NTSTATUS status = TmpProbeWrite(mode, information, length, 4);
    if (NT_SUCCESS(status))
        status = TmpProbeUlong(mode, return_length);
    if (!NT_SUCCESS(status))
        return status;
    PKENLISTMENT enlistment;
    status = ObReferenceObjectByHandle(handle, ENLISTMENT_QUERY_INFORMATION, TmEnlistmentObjectType, mode,
                                       (PVOID *)&enlistment, nullptr);
    if (!NT_SUCCESS(status))
        return status;

    GUID ids[3] = {};
    PVOID recovery = nullptr;
    ULONG written = 3 * sizeof(GUID);
    TmpLock(&enlistment->Mutex);
    if (klass == 0) {
        ids[0] = enlistment->EnlistmentId;
        ids[1] = enlistment->Transaction->UOW;
        ids[2] = enlistment->ResourceManager->RmId;
    } else if (klass == 2) {
        /* the enlistment in the other transaction manager, for one that links two of them. */
        if (enlistment->Flags & KEN_FLAG_CRM) {
            ids[0] = enlistment->CrmEnlistmentTmId;
            ids[1] = enlistment->CrmEnlistmentRmId;
            ids[2] = enlistment->CrmEnlistmentEnId;
        }
    } else {
        written = enlistment->RecoveryInformationLength;
        if (length < written) {
            status = STATUS_BUFFER_TOO_SMALL;
        } else if (written) {
            recovery = TmpAllocate(written, TM_TAG('Q', 'i'));
            if (recovery)
                memcpy(recovery, enlistment->RecoveryInformation, written);
            else
                status = STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    TmpUnlock(&enlistment->Mutex);
    if (NT_SUCCESS(status)) {
        if (klass != 1)
            status = TmpStore(mode, information, ids, sizeof(ids));
        else if (recovery)
            status = TmpStore(mode, information, recovery, written);
    }
    TmpFree(recovery);
    ObDereferenceObject(enlistment);
    if (return_length && (NT_SUCCESS(status) || status == STATUS_BUFFER_TOO_SMALL))
        TmpStore(mode, return_length, &written, sizeof(written));
    return status;
}

/* what a resource manager needs to finish the transaction after a restart, kept with the enlistment. */
NTSTATUS NTAPI NtSetInformationEnlistment(HANDLE handle, ULONG klass, PVOID information, ULONG length)
{
    KPROCESSOR_MODE mode = ExGetPreviousMode();
    if (klass != 1)
        return STATUS_INVALID_INFO_CLASS;
    if (!length)
        return STATUS_INVALID_PARAMETER;
    if (length > 0x10000)
        return STATUS_PARAMETER_QUOTA_EXCEEDED_;
    PKENLISTMENT enlistment;
    NTSTATUS status = ObReferenceObjectByHandle(handle, ENLISTMENT_SET_INFORMATION, TmEnlistmentObjectType, mode,
                                                (PVOID *)&enlistment, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    PVOID copy;
    status = TmpCaptureBuffer(mode, information, length, 1, &copy);
    if (NT_SUCCESS(status)) {
        PKTRANSACTION tx = enlistment->Transaction;
        TmpAcquireTransactionMutex(tx);
        TmpLock(&enlistment->Mutex);
        if (TmIsTransactionActive(tx) || tx->State == KTransactionRecovering) {
            status = TmpJournalWrite(tx->Tm, &tx->UOW, TmLogInformation, enlistment, copy, length);
            if (NT_SUCCESS(status)) {
                TmpFree(enlistment->RecoveryInformation);
                enlistment->RecoveryInformation = copy;
                enlistment->RecoveryInformationLength = length;
                copy = nullptr;
            }
        } else {
            status = STATUS_TRANSACTION_NOT_ACTIVE_;
        }
        TmpUnlock(&enlistment->Mutex);
        TmpReleaseTransactionMutex(tx);
        TmpFree(copy);
    }
    ObDereferenceObject(enlistment);
    return status;
}
