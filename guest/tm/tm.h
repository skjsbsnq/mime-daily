#ifndef MIME_TM_H
#define MIME_TM_H

#include <mime/ddk.h>

typedef GUID *LPGUID;
#include "rtl.h"

#define STATUS_OBJECT_NAME_EXISTS_ ((NTSTATUS)0x40000000L)
#define STATUS_CANCELLED_ ((NTSTATUS)0xC0000120L)
#define STATUS_PARAMETER_QUOTA_EXCEEDED_ ((NTSTATUS)0xC0000410L)
#define STATUS_HEURISTIC_DAMAGE_POSSIBLE_ ((NTSTATUS)0x40190001L)
#define STATUS_TRANSACTION_NOT_ACTIVE_ ((NTSTATUS)0xC0190003L)
#define STATUS_TM_INITIALIZATION_FAILED_ ((NTSTATUS)0xC0190004L)
#define STATUS_CRM_PROTOCOL_ALREADY_EXISTS_ ((NTSTATUS)0xC019000FL)
#define STATUS_TRANSACTION_SUPERIOR_EXISTS_ ((NTSTATUS)0xC0190012L)
#define STATUS_TRANSACTION_REQUEST_NOT_VALID_ ((NTSTATUS)0xC0190013L)
#define STATUS_TRANSACTION_NOT_REQUESTED_ ((NTSTATUS)0xC0190014L)
#define STATUS_TRANSACTION_ALREADY_ABORTED_ ((NTSTATUS)0xC0190015L)
#define STATUS_TRANSACTION_ALREADY_COMMITTED_ ((NTSTATUS)0xC0190016L)
#define STATUS_RM_DISCONNECTED_ ((NTSTATUS)0xC0190032L)
#define STATUS_ENLISTMENT_NOT_SUPERIOR_ ((NTSTATUS)0xC0190033L)
#define STATUS_TM_VOLATILE_ ((NTSTATUS)0xC019003BL)
#define STATUS_ROLLBACK_TIMER_EXPIRED_ ((NTSTATUS)0xC019003CL)
#define STATUS_TRANSACTIONS_NOT_FROZEN_ ((NTSTATUS)0xC0190045L)
#define STATUS_TRANSACTION_FREEZE_IN_PROGRESS_ ((NTSTATUS)0xC0190046L)
#define STATUS_TRANSACTION_NOT_FOUND_ ((NTSTATUS)0xC019004EL)
#define STATUS_RESOURCEMANAGER_NOT_FOUND_ ((NTSTATUS)0xC019004FL)
#define STATUS_ENLISTMENT_NOT_FOUND_ ((NTSTATUS)0xC0190050L)
#define STATUS_TRANSACTIONMANAGER_NOT_FOUND_ ((NTSTATUS)0xC0190051L)
#define STATUS_TRANSACTIONMANAGER_NOT_ONLINE_ ((NTSTATUS)0xC0190052L)
#define STATUS_TRANSACTION_NOT_ROOT_ ((NTSTATUS)0xC0190054L)
#define STATUS_TRANSACTION_OBJECT_EXPIRED_ ((NTSTATUS)0xC0190055L)
#define STATUS_TRANSACTION_RESPONSE_NOT_ENLISTED_ ((NTSTATUS)0xC0190057L)
#define STATUS_TRANSACTIONMANAGER_IDENTITY_MISMATCH_ ((NTSTATUS)0xC019005CL)
#define STATUS_TRANSACTION_MUST_WRITETHROUGH_ ((NTSTATUS)0xC019005EL)
#define STATUS_TRANSACTION_NO_SUPERIOR_ ((NTSTATUS)0xC019005FL)

#define TRANSACTIONMANAGER_QUERY_INFORMATION 0x0001
#define TRANSACTIONMANAGER_SET_INFORMATION 0x0002
#define TRANSACTIONMANAGER_RECOVER 0x0004
#define TRANSACTIONMANAGER_RENAME 0x0008
#define TRANSACTIONMANAGER_CREATE_RM 0x0010
#define TRANSACTIONMANAGER_BIND_TRANSACTION 0x0020

#define TRANSACTION_QUERY_INFORMATION 0x0001
#define TRANSACTION_SET_INFORMATION 0x0002
#define TRANSACTION_ENLIST 0x0004
#define TRANSACTION_COMMIT 0x0008
#define TRANSACTION_ROLLBACK 0x0010
#define TRANSACTION_PROPAGATE 0x0020

#define RESOURCEMANAGER_QUERY_INFORMATION 0x0001
#define RESOURCEMANAGER_SET_INFORMATION 0x0002
#define RESOURCEMANAGER_RECOVER 0x0004
#define RESOURCEMANAGER_ENLIST 0x0008
#define RESOURCEMANAGER_GET_NOTIFICATION 0x0010
#define RESOURCEMANAGER_REGISTER_PROTOCOL 0x0020
#define RESOURCEMANAGER_COMPLETE_PROPAGATION 0x0040
#define RESOURCEMANAGER_ALL_ACCESS 0x1F007F

#define ENLISTMENT_QUERY_INFORMATION 0x0001
#define ENLISTMENT_SET_INFORMATION 0x0002
#define ENLISTMENT_RECOVER 0x0004
#define ENLISTMENT_SUBORDINATE_RIGHTS 0x0008
#define ENLISTMENT_SUPERIOR_RIGHTS 0x0010

#define TRANSACTION_MANAGER_VOLATILE 0x01
#define TRANSACTION_MANAGER_COMMIT_SYSTEM_VOLUME 0x02
#define TRANSACTION_MANAGER_COMMIT_SYSTEM_HIVES 0x04
#define TRANSACTION_MANAGER_COMMIT_LOWEST 0x08
#define TRANSACTION_MANAGER_CORRUPT_FOR_RECOVERY 0x10
#define TRANSACTION_MANAGER_CORRUPT_FOR_PROGRESS 0x20
#define TRANSACTION_MANAGER_MAXIMUM_OPTION 0x3F

#define TRANSACTION_DO_NOT_PROMOTE 0x01
#define RESOURCE_MANAGER_VOLATILE 0x01
#define RESOURCE_MANAGER_COMMUNICATION 0x02
#define RESOURCE_MANAGER_MAXIMUM_OPTION 0x03
#define ENLISTMENT_SUPERIOR 0x01
#define MAX_DESCRIPTION_BYTES 0x80

#define TRANSACTION_NOTIFY_PREPREPARE 0x00000001
#define TRANSACTION_NOTIFY_PREPARE 0x00000002
#define TRANSACTION_NOTIFY_COMMIT 0x00000004
#define TRANSACTION_NOTIFY_ROLLBACK 0x00000008
#define TRANSACTION_NOTIFY_PREPREPARE_COMPLETE 0x00000010
#define TRANSACTION_NOTIFY_PREPARE_COMPLETE 0x00000020
#define TRANSACTION_NOTIFY_COMMIT_COMPLETE 0x00000040
#define TRANSACTION_NOTIFY_ROLLBACK_COMPLETE 0x00000080
#define TRANSACTION_NOTIFY_RECOVER 0x00000100
#define TRANSACTION_NOTIFY_SINGLE_PHASE_COMMIT 0x00000200
#define TRANSACTION_NOTIFY_RECOVER_QUERY 0x00000800
#define TRANSACTION_NOTIFY_LAST_RECOVER 0x00002000
#define TRANSACTION_NOTIFY_INDOUBT 0x00004000
#define TRANSACTION_NOTIFY_RM_DISCONNECTED 0x01000000
#define TRANSACTION_NOTIFY_TM_ONLINE 0x02000000
#define TRANSACTION_NOTIFY_COMMIT_REQUEST 0x04000000
#define TRANSACTION_NOTIFY_REQUEST_OUTCOME 0x20000000

typedef enum _KTM_STATE {
    KKtmUninitialized,
    KKtmInitialized,
    KKtmRecovering,
    KKtmOnline,
    KKtmRecoveryFailed,
    KKtmOffline,
} KTM_STATE;

typedef enum _KTRANSACTION_STATE {
    KTransactionUninitialized,
    KTransactionActive,
    KTransactionPreparing,
    KTransactionPrepared,
    KTransactionInDoubt,
    KTransactionCommitted,
    KTransactionAborted,
    KTransactionDelegated,
    KTransactionPrePreparing,
    KTransactionForgotten,
    KTransactionRecovering,
    KTransactionPrePrepared,
} KTRANSACTION_STATE;

typedef enum _KTRANSACTION_OUTCOME {
    KTxOutcomeUninitialized,
    KTxOutcomeUndetermined,
    KTxOutcomeCommitted,
    KTxOutcomeAborted,
    KTxOutcomeUnavailable,
} KTRANSACTION_OUTCOME;

typedef enum _KRESOURCEMANAGER_STATE {
    KResourceManagerUninitialized,
    KResourceManagerOffline,
    KResourceManagerOnline,
} KRESOURCEMANAGER_STATE;

typedef enum _KENLISTMENT_STATE {
    KEnlistmentUninitialized = 0,
    KEnlistmentActive = 256,
    KEnlistmentPreparing,
    KEnlistmentPrepared,
    KEnlistmentInDoubt,
    KEnlistmentCommitted,
    KEnlistmentCommittedNotify,
    KEnlistmentCommitRequested,
    KEnlistmentAborted,
    KEnlistmentDelegated,
    KEnlistmentDelegatedDisconnected,
    KEnlistmentPrePreparing,
    KEnlistmentForgotten,
    KEnlistmentRecovering,
    KEnlistmentAborting,
    KEnlistmentReadOnly,
    KEnlistmentOutcomeUnavailable,
    KEnlistmentOffline,
    KEnlistmentPrePrepared,
    KEnlistmentInitialized,
} KENLISTMENT_STATE;

/* the flags of a transaction manager, as tm.sys 26300 uses them. */
#define KTM_FLAG_VOLATILE 0x00000001
#define KTM_FLAG_SYSTEM_VOLUME 0x00000002
#define KTM_FLAG_SYSTEM_HIVES 0x00000004
#define KTM_FLAG_COMMIT_LOWEST 0x00000008
#define KTM_FLAG_FROZEN 0x00000010
#define KTM_FLAG_OWN_IDENTITY 0x00000020
#define KTM_FLAG_CORRUPT_FOR_PROGRESS 0x00000040
#define KTM_FLAG_CORRUPT_FOR_RECOVERY 0x00000080
#define KTM_FLAG_CLUSTERED 0x00000100
#define KTM_FLAG_DELETING 0x80000000

#define KTX_FLAG_COMMIT_REQUESTED 0x00000002
#define KTX_FLAG_TWO_PHASE 0x00000004
#define KTX_FLAG_TIMER_READY 0x00000010
#define KTX_FLAG_TIMER_SET 0x00000020
#define KTX_FLAG_SUPERIOR_ROLLBACK 0x00000040
#define KTX_FLAG_SUPERIOR_DISCONNECT 0x00000080
#define KTX_FLAG_NO_TM_ROOT 0x00000100
#define KTX_FLAG_PROMOTED 0x00000400
#define KTX_FLAG_DO_NOT_PROMOTE 0x00000800
#define KTX_FLAG_COMMIT_FORWARDED 0x00001000
#define KTX_FLAG_FROZEN 0x00010000
#define KTX_FLAG_COMMITTED_ACTIVE 0x00020000
#define KTX_FLAG_HEURISTIC 0x08000000
#define KTX_FLAG_RECOVERED_OUTCOME 0x20000000
#define KTX_FLAG_FINALIZED 0x10000000
#define KTX_FLAG_DELETING 0x80000000

#define KRM_FLAG_NO_CALLBACK 0x00000001
#define KRM_FLAG_VOLATILE 0x00000004
#define KRM_FLAG_COMMUNICATION 0x00000008
#define KRM_FLAG_JOURNALED 0x00000020
#define KRM_FLAG_RECOVERY_ACTIVE 0x00000040
#define KRM_FLAG_RECOVERY_STARTED 0x00000080
#define KRM_FLAG_PORT_BOUND 0x00000010

#define KEN_FLAG_SUPERIOR 0x00000001
#define KEN_FLAG_RECOVERABLE 0x00000002
#define KEN_FLAG_FINALIZED 0x00000004
#define KEN_FLAG_FINAL_NOTIFICATION_USED 0x00000008
#define KEN_FLAG_OUTCOME_REQUIRED 0x00000010
#define KEN_FLAG_CRM 0x00000020
#define KEN_FLAG_RECOVER_PENDING 0x00000080
#define KEN_FLAG_HANDLE_CREATED 0x00000100
#define KEN_FLAG_DELETING 0x80000000

typedef void(NTAPI *PWORKER_THREAD_ROUTINE)(PVOID parameter);
typedef struct _WORK_QUEUE_ITEM {
    LIST_ENTRY List;
    PWORKER_THREAD_ROUTINE WorkerRoutine;
    PVOID Parameter;
} WORK_QUEUE_ITEM, *PWORK_QUEUE_ITEM;

/* the links of windows' balanced tree, which an object carries for each namespace it is in. */
typedef struct _TM_LINKS {
    struct _TM_LINKS *Parent, *LeftChild, *RightChild;
    CCHAR Balance;
    UCHAR Reserved[3];
} TM_LINKS;

typedef struct _KTMOBJECT_NAMESPACE_LINK {
    TM_LINKS Links;
    BOOLEAN Expired;
} KTMOBJECT_NAMESPACE_LINK;
MIME_STATIC_ASSERT(sizeof(KTMOBJECT_NAMESPACE_LINK) == 0x28, "KTMOBJECT_NAMESPACE_LINK");

/* objects by their guid. the tree stands where windows has an RTL_AVL_TABLE: its root hangs right of BalancedRoot. */
typedef struct _KTMOBJECT_NAMESPACE {
    TM_LINKS BalancedRoot;
    ULONG NumberOfElements;
    UCHAR Reserved[0x68 - sizeof(TM_LINKS) - sizeof(ULONG)];
    KMUTANT Mutex;
    USHORT LinksOffset;
    USHORT GuidOffset;
    BOOLEAN Expired;
} KTMOBJECT_NAMESPACE;
MIME_FIELD_AT(KTMOBJECT_NAMESPACE, Mutex, 0x68);
MIME_STATIC_ASSERT(sizeof(KTMOBJECT_NAMESPACE) == 0xA8, "KTMOBJECT_NAMESPACE");

struct _KTM;
struct _KTRANSACTION;
struct _KRESOURCEMANAGER;
struct _KENLISTMENT;

typedef NTSTATUS(NTAPI *PTM_RM_NOTIFICATION)(struct _KENLISTMENT *enlistment, PVOID rm_context, PVOID tx_context,
                                             ULONG notification, PLARGE_INTEGER clock, ULONG argument_length,
                                             PVOID argument);

typedef struct _KTM {
    ULONG cookie;
    KMUTANT Mutex;
    ULONG State;
    KTMOBJECT_NAMESPACE_LINK NamespaceLink;
    GUID TmIdentity;
    ULONG Flags;
    ULONG VolatileFlags;
    UNICODE_STRING LogFileName;
    PVOID LogFileObject;
    PVOID MarshallingContext;
    PVOID LogManagementContext;
    KTMOBJECT_NAMESPACE Transactions;
    KTMOBJECT_NAMESPACE ResourceManagers;
    KMUTANT LsnOrderedMutex;
    LIST_ENTRY LsnOrderedList;
    LARGE_INTEGER CommitVirtualClock;
    FAST_MUTEX CommitVirtualClockMutex;
    ULONG64 BaseLsn;
    ULONG64 CurrentReadLsn;
    ULONG64 LastRecoveredLsn;
    HANDLE TmRmHandle;
    struct _KRESOURCEMANAGER *TmRm;
    KEVENT LogFullNotifyEvent;
    WORK_QUEUE_ITEM CheckpointWorkItem;
    ULONG64 CheckpointTargetLsn;
    WORK_QUEUE_ITEM LogFullCompletedWorkItem;
    ERESOURCE LogWriteResource;
    ULONG LogFlags;
    NTSTATUS LogFullStatus;
    NTSTATUS RecoveryStatus;
    ULONG64 LastCheckBaseLsn;
    LIST_ENTRY RestartOrderedList;
    WORK_QUEUE_ITEM OfflineWorkItem;
} KTM, *PKTM;
MIME_FIELD_AT(KTM, NamespaceLink, 0x48);
MIME_FIELD_AT(KTM, TmIdentity, 0x70);
MIME_FIELD_AT(KTM, Transactions, 0xB0);
MIME_FIELD_AT(KTM, CommitVirtualClock, 0x248);
MIME_FIELD_AT(KTM, TmRmHandle, 0x2A0);
MIME_FIELD_AT(KTM, LogWriteResource, 0x310);
MIME_STATIC_ASSERT(sizeof(KTM) == 0x3C0, "KTM");

typedef struct _KTRANSACTION_HISTORY {
    ULONG RecordType;
    ULONG Payload;
} KTRANSACTION_HISTORY;

typedef struct _KTRANSACTION {
    KEVENT OutcomeEvent;
    ULONG cookie;
    KMUTANT Mutex;
    struct _KTRANSACTION *TreeTx;
    KTMOBJECT_NAMESPACE_LINK GlobalNamespaceLink;
    KTMOBJECT_NAMESPACE_LINK TmNamespaceLink;
    GUID UOW;
    ULONG State;
    ULONG Flags;
    LIST_ENTRY EnlistmentHead;
    ULONG EnlistmentCount;
    ULONG RecoverableEnlistmentCount;
    ULONG PrePrepareRequiredEnlistmentCount;
    ULONG PrepareRequiredEnlistmentCount;
    ULONG OutcomeRequiredEnlistmentCount;
    ULONG PendingResponses;
    struct _KENLISTMENT *SuperiorEnlistment;
    ULONG64 LastLsn;
    LIST_ENTRY PromotedEntry;
    struct _KTRANSACTION *PromoterTransaction;
    PVOID PromotePropagation;
    ULONG IsolationLevel;
    ULONG IsolationFlags;
    LARGE_INTEGER Timeout;
    UNICODE_STRING Description;
    PKTHREAD RollbackThread;
    WORK_QUEUE_ITEM RollbackWorkItem;
    KDPC RollbackDpc;
    KTIMER RollbackTimer;
    LIST_ENTRY LsnOrderedEntry;
    ULONG Outcome;
    PKTM Tm;
    LONG64 CommitReservation;
    KTRANSACTION_HISTORY TransactionHistory[10];
    ULONG TransactionHistoryCount;
    PVOID DTCPrivateInformation;
    ULONG DTCPrivateInformationLength;
    KMUTANT DTCPrivateInformationMutex;
    PVOID PromotedTxSelfHandle;
    ULONG PendingPromotionCount;
    KEVENT PromotionCompletedEvent;
} KTRANSACTION, *PKTRANSACTION;
MIME_FIELD_AT(KTRANSACTION, GlobalNamespaceLink, 0x60);
MIME_FIELD_AT(KTRANSACTION, UOW, 0xB0);
MIME_FIELD_AT(KTRANSACTION, State, 0xC0);
MIME_FIELD_AT(KTRANSACTION, SuperiorEnlistment, 0xF0);
MIME_FIELD_AT(KTRANSACTION, RollbackTimer, 0x1A8);
MIME_FIELD_AT(KTRANSACTION, Tm, 0x200);
MIME_FIELD_AT(KTRANSACTION, PromotionCompletedEvent, 0x2C0);
MIME_STATIC_ASSERT(sizeof(KTRANSACTION) == 0x2D8, "KTRANSACTION");

/* a notification as a resource manager reads it, TRANSACTION_NOTIFICATION of ktmtypes.h, its argument after it. */
typedef struct _TRANSACTION_NOTIFICATION {
    PVOID TransactionKey;
    ULONG TransactionNotification;
    LARGE_INTEGER TmVirtualClock;
    ULONG ArgumentLength;
} TRANSACTION_NOTIFICATION;
MIME_STATIC_ASSERT(sizeof(TRANSACTION_NOTIFICATION) == 0x20, "TRANSACTION_NOTIFICATION");

typedef struct _KTMNOTIFICATION_PACKET {
    LIST_ENTRY Entry;
    struct _KENLISTMENT *Enlistment;
    TRANSACTION_NOTIFICATION Notification;
    UCHAR Argument[];
} KTMNOTIFICATION_PACKET;
MIME_STATIC_ASSERT(sizeof(KTMNOTIFICATION_PACKET) == 0x38, "KTMNOTIFICATION_PACKET");

typedef struct _KRESOURCEMANAGER_COMPLETION_BINDING {
    LIST_ENTRY NotificationListHead;
    PVOID Port;
    ULONG_PTR Key;
    PEPROCESS BindingProcess;
} KRESOURCEMANAGER_COMPLETION_BINDING;

/* stands where windows has a KQUEUE. the waiters wait for NotificationAvailable, so the list is all it takes. */
typedef struct _TM_NOTIFICATION_QUEUE {
    LIST_ENTRY EntryListHead;
    ULONG Count;
    UCHAR Reserved[0x40 - sizeof(LIST_ENTRY) - sizeof(ULONG)];
} TM_NOTIFICATION_QUEUE;

typedef struct _KRESOURCEMANAGER {
    KEVENT NotificationAvailable;
    ULONG cookie;
    ULONG State;
    ULONG Flags;
    KMUTANT Mutex;
    KTMOBJECT_NAMESPACE_LINK NamespaceLink;
    GUID RmId;
    TM_NOTIFICATION_QUEUE NotificationQueue;
    KMUTANT NotificationMutex;
    LIST_ENTRY EnlistmentHead;
    ULONG EnlistmentCount;
    PTM_RM_NOTIFICATION NotificationRoutine;
    PVOID Key;
    LIST_ENTRY ProtocolListHead;
    LIST_ENTRY PendingPropReqListHead;
    LIST_ENTRY CRMListEntry;
    PKTM Tm;
    UNICODE_STRING Description;
    KTMOBJECT_NAMESPACE Enlistments;
    KRESOURCEMANAGER_COMPLETION_BINDING CompletionBinding;
} KRESOURCEMANAGER, *PKRESOURCEMANAGER;
MIME_FIELD_AT(KRESOURCEMANAGER, Mutex, 0x28);
MIME_FIELD_AT(KRESOURCEMANAGER, RmId, 0x88);
MIME_FIELD_AT(KRESOURCEMANAGER, NotificationMutex, 0xD8);
MIME_FIELD_AT(KRESOURCEMANAGER, Tm, 0x168);
MIME_FIELD_AT(KRESOURCEMANAGER, Enlistments, 0x180);
MIME_STATIC_ASSERT(sizeof(KRESOURCEMANAGER) == 0x250, "KRESOURCEMANAGER");

typedef struct _KENLISTMENT_HISTORY {
    ULONG Notification;
    ULONG NewState;
} KENLISTMENT_HISTORY;

typedef struct _KENLISTMENT {
    ULONG cookie;
    KTMOBJECT_NAMESPACE_LINK NamespaceLink;
    GUID EnlistmentId;
    KMUTANT Mutex;
    LIST_ENTRY NextSameTx;
    LIST_ENTRY NextSameRm;
    PKRESOURCEMANAGER ResourceManager;
    PKTRANSACTION Transaction;
    ULONG State;
    ULONG Flags;
    ULONG NotificationMask;
    PVOID Key;
    ULONG KeyRefCount;
    PVOID RecoveryInformation;
    ULONG RecoveryInformationLength;
    PVOID DynamicNameInformation;
    ULONG DynamicNameInformationLength;
    KTMNOTIFICATION_PACKET *FinalNotification;
    struct _KENLISTMENT *SupSubEnlistment;
    HANDLE SupSubEnlHandle;
    PVOID SubordinateTxHandle;
    GUID CrmEnlistmentEnId;
    GUID CrmEnlistmentTmId;
    GUID CrmEnlistmentRmId;
    ULONG NextHistory;
    KENLISTMENT_HISTORY History[20];
} KENLISTMENT, *PKENLISTMENT;
MIME_FIELD_AT(KENLISTMENT, EnlistmentId, 0x30);
MIME_FIELD_AT(KENLISTMENT, Mutex, 0x40);
MIME_FIELD_AT(KENLISTMENT, ResourceManager, 0x98);
MIME_FIELD_AT(KENLISTMENT, State, 0xA8);
MIME_FIELD_AT(KENLISTMENT, FinalNotification, 0xE8);
MIME_FIELD_AT(KENLISTMENT, NextHistory, 0x138);
MIME_STATIC_ASSERT(sizeof(KENLISTMENT) == 0x1E0, "KENLISTMENT");

/* the protocol a communication resource manager registered, by its id. */
typedef struct _TM_PROTOCOL {
    LIST_ENTRY RmEntry;
    LIST_ENTRY GlobalEntry;
    GUID ProtocolId;
    PKRESOURCEMANAGER ResourceManager;
    ULONG InformationLength;
    PVOID Information;
} TM_PROTOCOL;

/* what the kernel exports and ddk.h does not declare. */
void TmpQueueWorkItem(PWORK_QUEUE_ITEM item, ULONG type);
NTSTATUS TmpStartWorker(void);
NTKERNELAPI NTSTATUS NTAPI MimeJournalRandom(PVOID buffer, ULONG length);
NTKERNELAPI BOOLEAN NTAPI MimeTmHasHandle(PEPROCESS process, PVOID object);
NTKERNELAPI BOOLEAN NTAPI MimeTmHasUserTeb(void);
NTKERNELAPI NTSTATUS IopQueueCompletion(PVOID port, PVOID key, PVOID context, NTSTATUS status, ULONG_PTR info);
NTKERNELAPI void KeInitializeApc(PKAPC apc, PKTHREAD thread, KAPC_ENVIRONMENT environment, PKKERNEL_ROUTINE kernel,
                                 PKRUNDOWN_ROUTINE rundown, PKNORMAL_ROUTINE normal, KPROCESSOR_MODE mode,
                                 PVOID context);
NTKERNELAPI BOOLEAN KeInsertQueueApc(PKAPC apc, PVOID argument1, PVOID argument2, KPRIORITY increment);
extern NTKERNELAPI POBJECT_TYPE IoCompletionObjectType;

#define SE_RESTORE_PRIVILEGE 18
#define TM_TAG(a, b) ((ULONG)'T' | ((ULONG)'m' << 8) | ((ULONG)(a) << 16) | ((ULONG)(b) << 24))

extern POBJECT_TYPE TmTransactionManagerObjectType, TmTransactionObjectType, TmResourceManagerObjectType,
    TmEnlistmentObjectType;
extern KTMOBJECT_NAMESPACE TmpTmNamespace, TmpTransactionsNamespace;
extern BOOLEAN TmpShutdownOccurred;

/* namespace.c */
void TmpNamespaceInitialize(KTMOBJECT_NAMESPACE *ns, USHORT links_offset, USHORT guid_offset);
NTSTATUS TmpNamespaceInsert(KTMOBJECT_NAMESPACE *ns, PVOID owner, PVOID object);
void TmpNamespaceRemove(KTMOBJECT_NAMESPACE *ns, PVOID owner, PVOID object);
NTSTATUS TmpNamespaceLookup(KTMOBJECT_NAMESPACE *ns, const GUID *guid, PVOID *object);
NTSTATUS TmpNamespaceRename(KTMOBJECT_NAMESPACE *ns, PVOID object, const GUID *guid);
void TmpNamespaceExpire(KTMOBJECT_NAMESPACE *ns);
void TmpNamespaceActivate(KTMOBJECT_NAMESPACE *ns);
BOOLEAN TmpNamespaceIsEmpty(KTMOBJECT_NAMESPACE *ns);
BOOLEAN TmpNamespaceIsLinked(const KTMOBJECT_NAMESPACE_LINK *link);
typedef NTSTATUS (*TM_NAMESPACE_ROUTINE)(PVOID object, PVOID context);
NTSTATUS TmpNamespaceForEach(KTMOBJECT_NAMESPACE *ns, TM_NAMESPACE_ROUTINE routine, PVOID context);
NTSTATUS TmpNamespaceEnumerate(KTMOBJECT_NAMESPACE *ns, const GUID *after, GUID *ids, ULONG capacity, ULONG *count);

/* util.c */
void TmpCreateGuid(GUID *guid);
PVOID TmpAllocate(SIZE_T size, ULONG tag);
void TmpFree(PVOID p);
NTSTATUS TmpDuplicateString(PCUNICODE_STRING source, PUNICODE_STRING copy);
void TmpFreeString(PUNICODE_STRING string);
NTSTATUS TmpCaptureString(KPROCESSOR_MODE mode, PCUNICODE_STRING user, PUNICODE_STRING copy, BOOLEAN *present);
NTSTATUS TmpCaptureBuffer(KPROCESSOR_MODE mode, const void *user, ULONG length, ULONG alignment, PVOID *copy);
NTSTATUS TmpCaptureValue(KPROCESSOR_MODE mode, const void *user, PVOID copy, ULONG length, ULONG alignment);
NTSTATUS TmpProbeWrite(KPROCESSOR_MODE mode, PVOID user, ULONG length, ULONG alignment);
NTSTATUS TmpStore(KPROCESSOR_MODE mode, PVOID user, const void *source, ULONG length);
NTSTATUS TmpOpenByPointer(PVOID object, ULONG attributes, ACCESS_MASK access, KPROCESSOR_MODE mode, PHANDLE handle);
typedef struct TM_ATTRIBUTES {
    OBJECT_ATTRIBUTES Copy;
    UNICODE_STRING Name;
    POBJECT_ATTRIBUTES Use;
} TM_ATTRIBUTES;
NTSTATUS TmpCaptureAttributes(KPROCESSOR_MODE mode, POBJECT_ATTRIBUTES user, TM_ATTRIBUTES *captured);
void TmpReleaseAttributes(TM_ATTRIBUTES *captured);
NTSTATUS TmpStoreHandle(KPROCESSOR_MODE mode, PHANDLE user, HANDLE handle);
NTSTATUS TmpProbeHandle(KPROCESSOR_MODE mode, PHANDLE user);
NTSTATUS TmpProbeUlong(KPROCESSOR_MODE mode, PULONG user);
void TmpLock(PKMUTANT mutex);
void TmpUnlock(PKMUTANT mutex);

/* tm.c */
NTSTATUS TmpInsertTxTransactionManager(PKTM tm, PKTRANSACTION tx);
void TmpAcquireTxTable(PKTM tm);
void TmpReleaseTxTable(PKTM tm);
void TmpAdjustVirtualClock(PKTM tm, const LARGE_INTEGER *clock);
LARGE_INTEGER TmpReadVirtualClock(PKTM tm);
void TmpAdvanceVirtualClock(PKTM tm);
NTSTATUS TmpNotifyAllCRM(PKTM tm);

/* transaction.c */
void TmpInitializeTransactionType(void);
void TmpAcquireTransactionMutex(PKTRANSACTION tx);
void TmpReleaseTransactionMutex(PKTRANSACTION tx);
NTSTATUS TmpTxActionDoPrePrepare(PKTRANSACTION tx);
NTSTATUS TmpTxActionDoPrePrepareComplete(PKTRANSACTION tx);
NTSTATUS TmpTxActionDoPrepare(PKTRANSACTION tx);
NTSTATUS TmpTxActionDoPrepareComplete(PKTRANSACTION tx);
NTSTATUS TmpTxActionDoCommit(PKTRANSACTION tx);
NTSTATUS TmpTxActionDoCommitComplete(PKTRANSACTION tx);
NTSTATUS TmpTxActionDoRollback(PKTRANSACTION tx);
NTSTATUS TmpTxActionDoRollbackComplete(PKTRANSACTION tx);
NTSTATUS TmpTxActionDoDelegateDisconnect(PKTRANSACTION tx);
NTSTATUS TmpRequestOutcomeTransaction(PKTRANSACTION tx, BOOLEAN heuristic);
NTSTATUS TmpForgetAllEnlistmentsTransaction(PVOID tx, PVOID context);
NTSTATUS TmpFreezeThawTransaction(PVOID tx, PVOID context);
NTSTATUS NTAPI TmRollbackTransaction(PKTRANSACTION tx, BOOLEAN wait);
NTSTATUS NTAPI TmCommitTransaction(PKTRANSACTION tx, BOOLEAN wait);
BOOLEAN NTAPI TmIsTransactionActive(PKTRANSACTION tx);

typedef struct TM_FREEZE {
    BOOLEAN Freeze;
    volatile LONG *CommittedActive;
    PKEVENT Complete;
} TM_FREEZE;
extern KEVENT TmpTransactionThawEvent, TmpTransactionFreezeCompleteEvent;
extern volatile LONG TmpTransactionsCommittedActive;

/* resmgr.c */
void TmpInitializeResourceManagerType(void);
NTSTATUS TmpCreateResourceManager(KPROCESSOR_MODE mode, ACCESS_MASK access, PKTM tm, const GUID *id,
                                  POBJECT_ATTRIBUTES attributes, ULONG options, PCUNICODE_STRING description,
                                  PHANDLE handle);
NTSTATUS TmpSetNotificationResourceManager(PKRESOURCEMANAGER rm, PKENLISTMENT enlistment, PVOID key, ULONG notification,
                                           ULONG argument_length, const void *argument);
NTSTATUS TmpNotifyResourceManagerTmOnline(PVOID tm, PVOID rm);
NTSTATUS TmpExpireNamespaceResourceManager(PVOID rm, PVOID context);
NTSTATUS NTAPI TmEnableCallbacks(PKRESOURCEMANAGER rm, PTM_RM_NOTIFICATION routine, PVOID key);
extern KMUTANT TmpAllCRMListMutex;
extern LIST_ENTRY TmpAllCRMList;

/* enlistment.c */
void TmpInitializeEnlistmentType(void);
NTSTATUS TmpNotifyEnlistment(PKENLISTMENT enlistment, BOOLEAN notify, ULONG notification, BOOLEAN set_state,
                             ULONG state);
NTSTATUS TmpNotifyAllEnlistmentsTransaction(PKTRANSACTION tx, ULONG notification, ULONG state);
void TmpFinalizeEnlistment(PKENLISTMENT enlistment);
void TmpRmDisconnectTransaction(PKENLISTMENT enlistment);
NTSTATUS NTAPI TmRollbackEnlistment(PKENLISTMENT enlistment, PLARGE_INTEGER clock);

/* propagate.c */
void TmpInitializeProtocols(void);
void TmpDeleteProtocolsResourceManager(PKRESOURCEMANAGER rm);

#endif
