#include "journal.h"
#include "../clfs/journal.h"
#include <mime/ntrtlsec.h>

/* Each record is contained in one checksummed CLFS block. GUIDs are complete Windows GUIDs.
 * Sequence numbers have no holes. An enlistment is forgotten only after its durable acknowledgement. */
typedef struct {
    ULONG Magic, Event;
    ULONGLONG Sequence;
    LONGLONG Clock;
    GUID Transaction, ResourceManager, Enlistment;
    ULONG Options, Mask, Size, SecurityLength;
} TM_RECORD;
MIME_STATIC_ASSERT(sizeof(TM_RECORD) == 88, "TM journal v1");

typedef struct PARTICIPANT {
    struct PARTICIPANT *Next;
    TM_SD *Security;
    GUID Id, Rm;
    ULONG Options, Mask, Size;
    PVOID Data;
    BOOLEAN Done;
} PARTICIPANT;

typedef struct JOURNALED_TX {
    struct JOURNALED_TX *Next, *BucketNext;
    TM_SD *Security;
    GUID Id;
    ULONG State;
    PARTICIPANT *Participants;
} JOURNALED_TX;

typedef struct JOURNALED_RM {
    struct JOURNALED_RM *Next;
    TM_SD *Security;
    GUID Id;
    ULONG Options;
    UNICODE_STRING Description;
    PKRESOURCEMANAGER Object;
} JOURNALED_RM;

typedef struct {
    PVOID Stream;
    TM_SD *Security;
    JOURNALED_RM *Managers;
    GUID FileId, Identity;
    JOURNALED_TX *Transactions;
    JOURNALED_TX *Buckets[1024];
    ULONGLONG Sequence;
    NTSTATUS Error;
    TM_RECORD *Pending;
    ULONGLONG Fingerprint;
} JOURNAL;

static ULONGLONG fingerprint(ULONGLONG value, const void *buffer, ULONG length)
{
    const UCHAR *bytes = buffer;
    for (ULONG i = 0; i < length; ++i)
        value = (value ^ bytes[i]) * 1099511628211ull;
    return value;
}

static ULONG transaction_bucket(const GUID *id)
{
    const UCHAR *p = (const UCHAR *)id;
    ULONG hash = 2166136261u;
    for (unsigned i = 0; i < sizeof(*id); ++i)
        hash = (hash ^ p[i]) * 16777619u;
    return hash % 1024;
}

static JOURNALED_TX *lookup(JOURNAL *j, const GUID *id)
{
    for (JOURNALED_TX *tx = j->Buckets[transaction_bucket(id)]; tx; tx = tx->BucketNext)
        if (!memcmp(&tx->Id, id, sizeof(*id)))
            return tx;
    return nullptr;
}

static PARTICIPANT *participant(JOURNALED_TX *tx, const GUID *id)
{
    for (PARTICIPANT *p = tx->Participants; p; p = p->Next)
        if (!memcmp(&p->Id, id, sizeof(*id)))
            return p;
    return nullptr;
}

static BOOLEAN decision_event(ULONG event)
{
    return event == TmLogPrepared || event == TmLogCommit || event == TmLogAbort;
}

static NTSTATUS apply(JOURNAL *j, const TM_RECORD *r, const void *data)
{
    if (r->Event == TmLogRename) {
        if (memcmp(&r->Transaction, &j->Identity, sizeof(GUID)) || r->Size != sizeof(GUID))
            return STATUS_DATA_ERROR;
        memcpy(&j->Identity, data, sizeof(GUID));
        return STATUS_SUCCESS;
    }
    if (r->Event == TmLogRm) {
        if (r->Size < sizeof(ULONG) || r->Size > sizeof(ULONG) + MAX_DESCRIPTION_BYTES || (r->Size & 1))
            return STATUS_DATA_ERROR;
        ULONG options;
        memcpy(&options, data, sizeof(options));
        if (options & ~RESOURCE_MANAGER_COMMUNICATION)
            return STATUS_DATA_ERROR;
        for (JOURNALED_RM *rm = j->Managers; rm; rm = rm->Next)
            if (!memcmp(&rm->Id, &r->Transaction, sizeof(GUID)))
                return STATUS_OBJECT_NAME_COLLISION;
        JOURNALED_RM *rm = TmpAllocate(sizeof(*rm) + r->Size, TM_TAG('J','R'));
        if (!rm)
            return STATUS_INSUFFICIENT_RESOURCES;
        rm->Id = r->Transaction;
        rm->Options = options;
        rm->Description.Buffer = (PWSTR)(rm + 1);
        rm->Description.Length = rm->Description.MaximumLength = r->Size - sizeof(ULONG);
        memcpy(rm->Description.Buffer, (const UCHAR *)data + sizeof(ULONG), rm->Description.Length);
        rm->Next = j->Managers;
        j->Managers = rm;
        return STATUS_SUCCESS;
    }
    if (r->Event == TmLogProbe)
        return STATUS_SUCCESS;
    JOURNALED_TX *tx = lookup(j, &r->Transaction);
    if (r->Event == TmLogBegin) {
        if (tx)
            return STATUS_OBJECT_NAME_COLLISION;
        tx = TmpAllocate(sizeof(*tx), TM_TAG('J','T'));
        if (!tx)
            return STATUS_INSUFFICIENT_RESOURCES;
        tx->Id = r->Transaction;
        tx->Next = j->Transactions;
        j->Transactions = tx;
        ULONG bucket = transaction_bucket(&tx->Id);
        tx->BucketNext = j->Buckets[bucket];
        j->Buckets[bucket] = tx;
        tx->State = TmLogBegin;
        return STATUS_SUCCESS;
    }
    if (!tx)
        return STATUS_DATA_ERROR;
    BOOLEAN decided = tx->State == TmLogCommit || tx->State == TmLogAbort;
    PARTICIPANT *p = participant(tx, &r->Enlistment);
    switch (r->Event) {
    case TmLogEnlist: {
        JOURNALED_RM *rm = j->Managers;
        while (rm && memcmp(&rm->Id, &r->ResourceManager, sizeof(GUID)))
            rm = rm->Next;
        if (!rm)
            return STATUS_DATA_ERROR;
        if (tx->State != TmLogBegin || p || r->Options > ENLISTMENT_SUPERIOR)
            return STATUS_DATA_ERROR;
        p = TmpAllocate(sizeof(*p), TM_TAG('J','E'));
        if (!p)
            return STATUS_INSUFFICIENT_RESOURCES;
        p->Id = r->Enlistment;
        p->Rm = r->ResourceManager;
        p->Mask = r->Mask;
        p->Options = r->Options;
        p->Next = tx->Participants;
        tx->Participants = p;
        return STATUS_SUCCESS;
    }
    case TmLogInformation: {
        if (!p || p->Done || memcmp(&p->Rm, &r->ResourceManager, sizeof(GUID)) || tx->State != TmLogBegin)
            return STATUS_DATA_ERROR;
        PVOID copy = TmpAllocate(r->Size, TM_TAG('J','I'));
        if (!copy)
            return STATUS_INSUFFICIENT_RESOURCES;
        memcpy(copy, data, r->Size);
        TmpFree(p->Data);
        p->Data = copy;
        p->Size = r->Size;
        return STATUS_SUCCESS;
    }
    case TmLogPrepared:
    case TmLogCommit:
    case TmLogAbort:
        if (decided)
            return tx->State == TmLogCommit ? STATUS_TRANSACTION_ALREADY_COMMITTED_ : STATUS_TRANSACTION_ALREADY_ABORTED_;
        tx->State = r->Event;
        return STATUS_SUCCESS;
    case TmLogAck:
        if (!p || p->Done || memcmp(&p->Rm, &r->ResourceManager, sizeof(GUID)))
            return STATUS_DATA_ERROR;
        TmpFree(p->Data);
        p->Data = nullptr;
        p->Size = 0;
        p->Done = TRUE;
        return STATUS_SUCCESS;
    default:
        return STATUS_DATA_ERROR;
    }
}

/* Object kinds are independent namespaces, even when two GUIDs coincide. */
static TM_SD **security_slot(JOURNAL *j, const TM_RECORD *r)
{
    ULONG kind = r->Event == TmLogSecurity ? r->Mask : r->Event;
    if (kind == TmLogManager)
        return !memcmp(&j->Identity, &r->Transaction, sizeof(GUID)) ? &j->Security : nullptr;
    if (kind == TmLogRm) {
        for (JOURNALED_RM *rm = j->Managers; rm; rm = rm->Next)
            if (!memcmp(&rm->Id, &r->Transaction, sizeof(GUID)))
                return &rm->Security;
        return nullptr;
    }
    JOURNALED_TX *tx = lookup(j, &r->Transaction);
    if (!tx)
        return nullptr;
    if (kind == TmLogBegin)
        return &tx->Security;
    PARTICIPANT *p = participant(tx, &r->Enlistment);
    return kind == TmLogEnlist && p ? &p->Security : nullptr;
}

static NTSTATUS apply_record(JOURNAL *j, const TM_RECORD *r, const UCHAR *payload)
{
    BOOLEAN secured = r->Event == TmLogBegin || r->Event == TmLogEnlist || r->Event == TmLogRm ||
                      r->Event == TmLogManager || r->Event == TmLogSecurity;
    if (secured != (r->SecurityLength != 0) || (r->Event == TmLogManager && (j->Sequence || j->Security)))
        return STATUS_DATA_ERROR;
    TM_SD *sd = nullptr;
    if (secured) {
        NTSTATUS status = SeSdFromBytes(payload + r->Size, r->SecurityLength, &sd);
        if (!NT_SUCCESS(status))
            return status;
    }
    NTSTATUS status = r->Event == TmLogSecurity || r->Event == TmLogManager ? STATUS_SUCCESS : apply(j, r, payload);
    if (sd && NT_SUCCESS(status)) {
        TM_SD **slot = security_slot(j, r);
        if (slot) {
            SeSdDereference(*slot);
            *slot = sd;
            return STATUS_SUCCESS;
        }
        status = STATUS_DATA_ERROR;
    }
    SeSdDereference(sd);
    return status;
}

static NTSTATUS replay_index(JOURNAL *j, const void *bytes, ULONG length, LARGE_INTEGER *clock)
{
    if (length < sizeof(TM_RECORD))
        return STATUS_DATA_ERROR;
    TM_RECORD r;
    memcpy(&r, bytes, sizeof(r));
    if ((!j->Sequence && r.Event != TmLogManager) || r.Magic != 0x314d544b || r.Size > length - sizeof(r) || r.SecurityLength != length - sizeof(r) - r.Size || r.Size > 0x10000 ||
        (r.Event != TmLogInformation && r.Event != TmLogRm && r.Event != TmLogRename && r.Size) || r.Sequence != j->Sequence + 1 || !r.Sequence)
        return STATUS_DATA_ERROR;
    NTSTATUS status = apply_record(j, &r, (const UCHAR *)bytes + sizeof(r));
    if (NT_SUCCESS(status)) {
        j->Fingerprint = fingerprint(j->Fingerprint, bytes, length);
        j->Sequence = r.Sequence;
        clock->QuadPart = r.Clock;
    }
    return status;
}

static NTSTATUS replay(PVOID context, const void *bytes, ULONG length, ULONGLONG lsn)
{
    PKTM tm = context;
    LARGE_INTEGER clock;
    NTSTATUS status = replay_index(tm->LogManagementContext, bytes, length, &clock);
    if (NT_SUCCESS(status)) {
        tm->LastRecoveredLsn = lsn;
        TmpAdjustVirtualClock(tm, &clock);
    }
    return status;
}

static NTSTATUS write_record(PKTM tm, const GUID *id, ULONG event, PKENLISTMENT en, const void *data, ULONG size, TM_SD *sd, ULONG kind)
{
    if (!tm || (tm->Flags & KTM_FLAG_VOLATILE))
        return STATUS_SUCCESS;

    if (size > 0x10000)
        return STATUS_INVALID_BUFFER_SIZE;
    TmpLock(&tm->LsnOrderedMutex);
    JOURNAL *j = tm->LogManagementContext;
    NTSTATUS status = j ? j->Error : STATUS_TRANSACTIONMANAGER_NOT_ONLINE_;
    TM_RECORD *record = nullptr;
    if (!NT_SUCCESS(status))
        goto done;
    if (tm->State == KKtmOffline || tm->State == KKtmRecoveryFailed) {
        status = STATUS_TRANSACTIONMANAGER_NOT_ONLINE_;
        goto done;
    }
    if (en && (en->ResourceManager->Flags & KRM_FLAG_VOLATILE))
        goto done;
    JOURNALED_TX *tx = lookup(j, id);
    BOOLEAN decision = decision_event(event);
    if (decision) {
        if (!tx)
            status = STATUS_DATA_ERROR;
        else if (tx->State != event) {
            if (tx->State == TmLogCommit)
                status = STATUS_TRANSACTION_ALREADY_COMMITTED_;
            else if (tx->State == TmLogAbort)
                status = STATUS_TRANSACTION_ALREADY_ABORTED_;
        }
        if (!NT_SUCCESS(status) || tx->State == event)
            goto done;
    }
    if (j->Sequence == ~(ULONGLONG)0) {
        status = STATUS_INTEGER_OVERFLOW;
        goto done;
    }
    ULONG security_length = 0;
    const void *security = sd ? TmpDescriptorBytes(sd, &security_length) : nullptr;
    if (security_length > CLFS_JOURNAL_MAX_RECORD - sizeof(*record) - size) {
        status = STATUS_INVALID_BUFFER_SIZE;
        goto done;
    }
    ULONG encoded = sizeof(*record) + size + security_length;
    record = TmpAllocate(encoded, TM_TAG('J','W'));
    if (!record) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto done;
    }
    record->Magic = 0x314d544b;
    record->Event = event;
    record->Sequence = j->Sequence + 1;
    record->Clock = TmpReadVirtualClock(tm).QuadPart;
    record->Transaction = *id;
    if (en) {
        record->Enlistment = en->EnlistmentId;
        record->ResourceManager = en->ResourceManager->RmId;
        record->Options = !!(en->Flags & KEN_FLAG_SUPERIOR);
        record->Mask = en->NotificationMask;
    }
    record->Size = size;
    if (size)
        memcpy(record + 1, data, size);
    if (sd) {
        record->SecurityLength = security_length;
        memcpy((UCHAR *)(record + 1) + size, security, security_length);
        if (event == TmLogSecurity)
            record->Mask = kind;
    }
    if (!decision)
        status = apply_record(j, record, (const UCHAR *)(record + 1));
    if (NT_SUCCESS(status)) {
        ULONGLONG lsn;
        BOOLEAN recovery_required;
        status = MimeClfsAppendJournal(j->Stream, record, encoded, &lsn, &recovery_required);
        if (NT_SUCCESS(status)) {
            if (decision)
                tx->State = event;
            j->Fingerprint = fingerprint(j->Fingerprint, record, encoded);
            ++j->Sequence;
            tm->CurrentReadLsn = lsn;
        } else if (recovery_required || (!decision && event != TmLogProbe)) {
            /* Freeze the index when the write is uncertain or a non-decision update was staged. */
            j->Pending = record;
            record = nullptr;
            j->Error = status;
            __atomic_store_n(&tm->RecoveryStatus, status, __ATOMIC_RELEASE);
        }
    }
done:
    TmpFree(record);
    TmpUnlock(&tm->LsnOrderedMutex);
    return status;
}

NTSTATUS TmpJournalWrite(PKTM tm, const GUID *id, ULONG event, PKENLISTMENT en, const void *data, ULONG size)
{
    return write_record(tm, id, event, en, data, size, nullptr, 0);
}

NTSTATUS TmpJournalRegister(PKTM tm, const GUID *id, ULONG event, PKENLISTMENT en, PVOID object,
                            const void *data, ULONG size)
{
    if (!tm || (tm->Flags & KTM_FLAG_VOLATILE) || (en && (en->ResourceManager->Flags & KRM_FLAG_VOLATILE)))
        return STATUS_SUCCESS;
    TM_SD *sd;
    NTSTATUS status = ObReferenceSecurity(object, &sd);
    if (!NT_SUCCESS(status))
        return status;
    if (!sd)
        return STATUS_INVALID_SECURITY_DESCR;
    status = write_record(tm, id, event, en, data, size, sd, 0);
    SeSdDereference(sd);
    return status;
}

/* Serialize the in-memory replacement with the corresponding journal update. */
NTSTATUS TmpPutSecurity(PVOID object, PVOID descriptor)
{
    POBJECT_TYPE type = ObGetObjectType(object);
    PKENLISTMENT en = nullptr;
    PKTRANSACTION tx = nullptr;
    PKTM tm = nullptr;
    GUID *id = nullptr;
    ULONG kind;
    if (type == TmTransactionManagerObjectType) {
        tm = object;
        id = &tm->TmIdentity;
        kind = TmLogManager;
    } else if (type == TmResourceManagerObjectType) {
        PKRESOURCEMANAGER rm = object;
        TmpLock(&rm->Mutex);
        tm = rm->Tm;
        if (tm)
            ObReferenceObject(tm);
        BOOLEAN durable = (rm->Flags & KRM_FLAG_JOURNALED) != 0;
        TmpUnlock(&rm->Mutex);
        if (!durable || !tm) {
            if (tm)
                ObDereferenceObject(tm);
            return STATUS_INVALID_DEVICE_REQUEST;
        }
        id = &rm->RmId;
        kind = TmLogRm;
    } else {
        if (type == TmEnlistmentObjectType)
            en = object;
        tx = en ? en->Transaction : object;
        TmpAcquireTransactionMutex(tx);
        tm = tx->Tm;
        id = &tx->UOW;
        kind = en ? TmLogEnlist : TmLogBegin;
    }
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    if (tm && !(tm->Flags & KTM_FLAG_VOLATILE) && (!en || !(en->ResourceManager->Flags & KRM_FLAG_VOLATILE))) {
        TmpLock(&tm->LsnOrderedMutex);
        status = write_record(tm, id, TmLogSecurity, en, nullptr, 0, descriptor, kind);
        if (NT_SUCCESS(status))
            status = ObStoreDefaultSecurity(object, descriptor);
        else if (status == STATUS_INVALID_DEVICE_REQUEST)
            status = STATUS_IO_DEVICE_ERROR; /* The object manager would otherwise store without journaling. */
        TmpUnlock(&tm->LsnOrderedMutex);
    } else if (tx) {
        status = ObStoreDefaultSecurity(object, descriptor);
    }
    if (tx)
        TmpReleaseTransactionMutex(tx);
    if (type == TmResourceManagerObjectType)
        ObDereferenceObject(tm);
    return status;
}

NTSTATUS TmpJournalTransaction(PKTRANSACTION tx, ULONG event)
{
    NTSTATUS status = TmpJournalWrite(tx->Tm, &tx->UOW, event, nullptr, nullptr, 0);
    if (!NT_SUCCESS(status))
        KeSetEvent(&tx->OutcomeEvent, 0, FALSE);
    return status;
}

static NTSTATUS restore(PKTM tm, JOURNALED_TX *entry)
{
    BOOLEAN outstanding = FALSE, superior = FALSE;
    for (PARTICIPANT *p = entry->Participants; p; p = p->Next) {
        outstanding |= !p->Done;
        superior |= !p->Done && (p->Options & ENLISTMENT_SUPERIOR);
    }
    NTSTATUS status = STATUS_SUCCESS;
    if (entry->State == TmLogBegin || (entry->State == TmLogPrepared && !superior))
        status = TmpJournalWrite(tm, &entry->Id, TmLogAbort, nullptr, nullptr, 0);
    if (!NT_SUCCESS(status) || !outstanding)
        return status;
    PKTRANSACTION tx;
    status = TmpRestoreTransaction(tm, &entry->Id, &tx);
    if (!NT_SUCCESS(status))
        return status;
    status = ObStoreDefaultSecurity(tx, entry->Security);
    for (PARTICIPANT *p = entry->Participants; p && NT_SUCCESS(status); p = p->Next) {
        if (p->Done)
            continue;
        PKRESOURCEMANAGER rm;
        status = TmpNamespaceLookup(&tm->ResourceManagers, &p->Rm, (PVOID *)&rm);
        if (NT_SUCCESS(status)) {
            status = TmpRestoreEnlistment(tx, rm, &p->Id, p->Options, p->Mask, p->Data, p->Size, p->Security);
            if (NT_SUCCESS(status) && !(p->Options & ENLISTMENT_SUPERIOR))
                ++tx->PendingResponses;
            ObDereferenceObject(rm);
        }
    }
    if (entry->State == TmLogPrepared) {
        tx->State = KTransactionInDoubt;
    } else {
        BOOLEAN commit = entry->State == TmLogCommit;
        tx->State = commit ? KTransactionCommitted : KTransactionAborted;
        tx->Outcome = commit ? KTxOutcomeCommitted : KTxOutcomeAborted;
        KeSetEvent(&tx->OutcomeEvent, 0, FALSE);
    }
    ObDereferenceObject(tx);
    return status;
}

static NTSTATUS read_journal(PKTM tm, const GUID *expected, BOOLEAN create)
{
    JOURNAL *j = TmpAllocate(sizeof(*j), TM_TAG('J','M'));
    if (!j)
        return STATUS_INSUFFICIENT_RESOURCES;
    GUID id;
    tm->LogManagementContext = j;
    NTSTATUS status = MimeClfsOpenJournal(&tm->LogFileName, create, &id, &j->Stream);
    if (NT_SUCCESS(status)) {
        j->FileId = j->Identity = id;
        status = MimeClfsReplayJournal(j->Stream, replay, tm);
    }
    if (NT_SUCCESS(status) && expected && memcmp(expected, &j->Identity, sizeof(id)))
        status = STATUS_TRANSACTIONMANAGER_IDENTITY_MISMATCH_;
    if (NT_SUCCESS(status))
        tm->TmIdentity = j->Identity;
    return status;
}

NTSTATUS TmpJournalRegisterRm(PKTM tm, PKRESOURCEMANAGER rm, ULONG options)
{
    if (!tm || (tm->Flags & KTM_FLAG_VOLATILE) || (options & RESOURCE_MANAGER_VOLATILE))
        return STATUS_SUCCESS;
    UCHAR payload[sizeof(options) + MAX_DESCRIPTION_BYTES];
    if (rm->Description.Length > MAX_DESCRIPTION_BYTES)
        return STATUS_INVALID_PARAMETER;
    memcpy(payload, &options, sizeof(options));
    if (rm->Description.Length)
        memcpy(payload + sizeof(options), rm->Description.Buffer, rm->Description.Length);
    TmpLock(&tm->LsnOrderedMutex);
    NTSTATUS status = TmpJournalRegister(tm, &rm->RmId, TmLogRm, nullptr, rm, payload, sizeof(options) + rm->Description.Length);
    if (NT_SUCCESS(status)) {
        JOURNAL *j = tm->LogManagementContext;
        ObReferenceObject(rm);
        j->Managers->Object = rm;
        rm->Flags |= KRM_FLAG_JOURNALED;
    }
    TmpUnlock(&tm->LsnOrderedMutex);
    return status;
}

NTSTATUS TmpJournalOpen(PKTM tm, const GUID *expected, BOOLEAN create, KPROCESSOR_MODE mode, ACCESS_MASK access)
{
    NTSTATUS status = read_journal(tm, expected, create);
    if (!NT_SUCCESS(status))
        return status;
    JOURNAL *j = tm->LogManagementContext;
    if (j->Sequence && j->Security)
        status = ObStoreDefaultSecurity(tm, j->Security);
    else if (j->Sequence || !create)
        status = STATUS_DATA_ERROR;
    ACCESS_MASK granted;
    if (NT_SUCCESS(status))
        status = ObCheckOpenAccess(tm, access, mode, &granted);
    if (NT_SUCCESS(status) && !j->Sequence)
        status = TmpJournalRegister(tm, &tm->TmIdentity, TmLogManager, nullptr, tm, nullptr, 0);
    for (JOURNALED_RM *rm = j->Managers; NT_SUCCESS(status) && rm; rm = rm->Next) {
        status = TmpRestoreRm(tm, &rm->Id, rm->Options, &rm->Description, &rm->Object);
        if (NT_SUCCESS(status))
            status = ObStoreDefaultSecurity(rm->Object, rm->Security);
        if (NT_SUCCESS(status))
            rm->Object->Flags |= KRM_FLAG_JOURNALED;
    }
    for (JOURNALED_TX *e = j->Transactions; NT_SUCCESS(status) && e; e = e->Next)
        status = restore(tm, e);
    return status;
}

static void free_index(JOURNAL *j)
{
    while (j->Managers) {
        JOURNALED_RM *rm = j->Managers;
        j->Managers = rm->Next;
        if (rm->Object)
            ObDereferenceObject(rm->Object);
        SeSdDereference(rm->Security);
        TmpFree(rm);
    }
    while (j->Transactions) {
        JOURNALED_TX *tx = j->Transactions;
        j->Transactions = tx->Next;
        while (tx->Participants) {
            PARTICIPANT *p = tx->Participants;
            tx->Participants = p->Next;
            SeSdDereference(p->Security);
            TmpFree(p->Data);
            TmpFree(p);
        }
        SeSdDereference(tx->Security);
        TmpFree(tx);
    }
    SeSdDereference(j->Security);
}

void TmpJournalClose(PKTM tm)
{
    TmpLock(&tm->LsnOrderedMutex);
    JOURNAL *j = tm->LogManagementContext;
    tm->LogManagementContext = nullptr;
    TmpUnlock(&tm->LsnOrderedMutex);
    if (!j)
        return;
    if (j->Stream)
        MimeClfsCloseJournal(j->Stream);
    free_index(j);
    TmpFree(j->Pending);
    TmpFree(j);
}

NTSTATUS TmpJournalRename(PUNICODE_STRING path, const GUID *identity)
{
    if (!path || !identity)
        return STATUS_INVALID_PARAMETER;
    KTM *offline = TmpAllocate(sizeof(*offline), TM_TAG('J','N'));
    if (!offline)
        return STATUS_INSUFFICIENT_RESOURCES;
    offline->LogFileName = *path;
    KeInitializeMutex(&offline->LsnOrderedMutex, 0);
    ExInitializeFastMutex(&offline->CommitVirtualClockMutex);
    NTSTATUS status = read_journal(offline, identity, FALSE);
    JOURNAL *j = offline->LogManagementContext;
    if (NT_SUCCESS(status))
        status = TmpAuthorizeRename(j->Security);
    if (NT_SUCCESS(status)) {
        GUID next;
        TmpCreateGuid(&next);
        status = TmpJournalWrite(offline, identity, TmLogRename, nullptr, &next, sizeof(next));
    }
    TmpJournalClose(offline);
    TmpFree(offline);
    return status;
}


NTSTATUS TmpJournalQueryId(PKTM tm, BOOLEAN oldest, GUID *id)
{
    TmpLock(&tm->LsnOrderedMutex);
    JOURNAL *j = tm->LogManagementContext;
    NTSTATUS status = j ? j->Error : STATUS_TRANSACTIONMANAGER_NOT_ONLINE_;
    if (NT_SUCCESS(status)) {
        *id = j->FileId;
        if (oldest) {
            memset(id, 0, sizeof(*id));
            for (JOURNALED_TX *tx = j->Transactions; tx; tx = tx->Next) {
                BOOLEAN live = tx->State == TmLogBegin || tx->State == TmLogPrepared;
                for (PARTICIPANT *p = tx->Participants; !live && p; p = p->Next)
                    live = !p->Done;
                if (live)
                    *id = tx->Id;
            }
        }
    }
    TmpUnlock(&tm->LsnOrderedMutex);
    return status;
}

NTSTATUS TmpJournalOpenOutcome(PKTM tm, const GUID *id, PKTRANSACTION *result)
{
    TmpLock(&tm->LsnOrderedMutex);
    JOURNAL *j = tm->LogManagementContext;
    JOURNALED_TX *entry = j ? lookup(j, id) : nullptr;
    NTSTATUS status = j && !NT_SUCCESS(j->Error) ? j->Error : STATUS_OBJECT_NAME_NOT_FOUND;
    if (j && NT_SUCCESS(j->Error) && entry && (entry->State == TmLogCommit || entry->State == TmLogAbort))
        status = TmpMaterializeOutcome(tm, id, entry->State == TmLogCommit, entry->Security, result);
    TmpUnlock(&tm->LsnOrderedMutex);
    return status;
}

typedef struct {
    JOURNAL *Journal, *Rebuilt;
    ULONGLONG Count, Fingerprint, Last, PendingLsn;
    BOOLEAN Found;
} RECONCILE;

static NTSTATUS reconcile_record(PVOID context, const void *bytes, ULONG length, ULONGLONG lsn)
{
    RECONCILE *scan = context;
    JOURNAL *j = scan->Journal;
    if (length < sizeof(TM_RECORD))
        return STATUS_DATA_ERROR;
    TM_RECORD record;
    memcpy(&record, bytes, sizeof(record));
    if (record.Sequence != ++scan->Count)
        return STATUS_DATA_ERROR;
    if (scan->Count <= j->Sequence) {
        scan->Fingerprint = fingerprint(scan->Fingerprint, bytes, length);
        scan->Last = lsn;
        if (scan->Rebuilt) {
            LARGE_INTEGER clock;
            return replay_index(scan->Rebuilt, bytes, length, &clock);
        }
    } else {
        ULONG encoded = sizeof(*j->Pending) + j->Pending->Size + j->Pending->SecurityLength;
        if (scan->Found || length != encoded || memcmp(j->Pending, bytes, length))
            return STATUS_DATA_ERROR;
        scan->Found = TRUE;
        scan->PendingLsn = lsn;
    }
    return STATUS_SUCCESS;
}

/* Completed registrations retain their live RM objects when the index is rebuilt. */
static void replace_index(JOURNAL *j, JOURNAL *rebuilt)
{
    for (JOURNALED_RM *saved = rebuilt->Managers; saved; saved = saved->Next) {
        for (JOURNALED_RM *old = j->Managers; old; old = old->Next) {
            if (!memcmp(&saved->Id, &old->Id, sizeof(saved->Id))) {
                saved->Object = old->Object;
                old->Object = nullptr;
                break;
            }
        }
    }
    free_index(j);
    j->Managers = rebuilt->Managers;
    j->Transactions = rebuilt->Transactions;
    j->Security = rebuilt->Security;
    j->Identity = rebuilt->Identity;
    memcpy(j->Buckets, rebuilt->Buckets, sizeof(j->Buckets));
    rebuilt->Managers = nullptr;
    rebuilt->Transactions = nullptr;
    rebuilt->Security = nullptr;
}

/* Hold the transaction mutex across reconciliation and outcome publication.
 * A writability probe has no transaction or object state to publish. */
NTSTATUS TmpJournalRecoverDecision(PKTM tm)
{
    TmpLock(&tm->LsnOrderedMutex);
    JOURNAL *j = tm->LogManagementContext;
    if (!j || !j->Pending) {
        NTSTATUS status = j ? j->Error : STATUS_TRANSACTIONMANAGER_NOT_ONLINE_;
        TmpUnlock(&tm->LsnOrderedMutex);
        return status;
    }
    GUID id = j->Pending->Transaction;
    ULONG event = j->Pending->Event;
    ULONGLONG sequence = j->Pending->Sequence;
    NTSTATUS status = j->Error;
    TmpUnlock(&tm->LsnOrderedMutex);
    BOOLEAN discard = !decision_event(event) && event != TmLogProbe;
    JOURNAL *rebuilt = nullptr;
    PKTRANSACTION tx = nullptr;
    if (decision_event(event)) {
        status = TmpNamespaceLookup(&tm->Transactions, &id, (PVOID *)&tx);
        if (!NT_SUCCESS(status))
            return status;
        TmpAcquireTransactionMutex(tx);
    }
    TmpLock(&tm->LsnOrderedMutex);
    j = tm->LogManagementContext;
    BOOLEAN publish = FALSE;
    if (!j || tm->State != KKtmOnline) {
        status = STATUS_TRANSACTIONMANAGER_NOT_ONLINE_;
    } else if (!j->Pending || j->Pending->Sequence != sequence || j->Pending->Event != event ||
               memcmp(&j->Pending->Transaction, &id, sizeof(id))) {
        status = j->Error;
    } else {
        RECONCILE scan = {.Journal = j};
        status = STATUS_SUCCESS;
        if (discard) {
            rebuilt = TmpAllocate(sizeof(*rebuilt), TM_TAG('J','R'));
            if (!rebuilt)
                status = STATUS_INSUFFICIENT_RESOURCES;
            else
                rebuilt->Identity = j->FileId;
            scan.Rebuilt = rebuilt;
        }
        if (NT_SUCCESS(status))
            status = MimeClfsRecoverJournal(j->Stream);
        if (NT_SUCCESS(status))
            status = MimeClfsReplayJournal(j->Stream, reconcile_record, &scan);
        if (NT_SUCCESS(status) && (scan.Count < j->Sequence || scan.Fingerprint != j->Fingerprint))
            status = STATUS_DATA_ERROR;
        JOURNALED_TX *entry = tx ? lookup(j, &id) : nullptr;
        if (NT_SUCCESS(status) && tx && !entry)
            status = STATUS_DATA_ERROR;
        /* The failing non-decision caller unwound its live changes. Discard
         * only its verified record, then restore the index to the same prefix. */
        if (NT_SUCCESS(status) && discard && scan.Found)
            status = MimeClfsDiscardJournalTail(j->Stream, scan.PendingLsn, j->Sequence);
        if (NT_SUCCESS(status)) {
            if (discard) {
                replace_index(j, rebuilt);
            } else if (scan.Found) {
                if (entry)
                    entry->State = event;
                j->Fingerprint = fingerprint(j->Fingerprint, j->Pending, sizeof(*j->Pending));
                ++j->Sequence;
                tm->CurrentReadLsn = scan.Last = scan.PendingLsn;
                publish = tx != nullptr;
            }
            tm->LastRecoveredLsn = scan.Last;
            TmpFree(j->Pending);
            j->Pending = nullptr;
            j->Error = STATUS_SUCCESS;
            __atomic_store_n(&tm->RecoveryStatus, STATUS_SUCCESS, __ATOMIC_RELEASE);
            if (tx)
                KeResetEvent(&tx->OutcomeEvent);
        }
    }
    TmpUnlock(&tm->LsnOrderedMutex);
    if (rebuilt) {
        free_index(rebuilt);
        TmpFree(rebuilt);
    }
    if (publish) {
        if (event == TmLogPrepared)
            status = TmpTxPublishPrepared(tx);
        else if (event == TmLogCommit)
            status = TmpTxPublishCommit(tx);
        else
            status = TmpTxPublishRollback(tx);
        if (status == STATUS_PENDING)
            status = STATUS_SUCCESS;
    }
    if (tx) {
        TmpReleaseTransactionMutex(tx);
        ObDereferenceObject(tx);
    }
    return status;
}
