/*
 * driver interface of the mime kernel. structures drivers allocate or touch directly keep the 64-bit Windows layout,
 * so binary drivers can eventually load unmodified.
 */
#ifndef MIME_DDK_H
#define MIME_DDK_H

#include <mime/nt.h>
#include <mime/device_property.h>

#define NTKERNELAPI DECLSPEC_IMPORT
#ifdef MIME_KERNEL
#undef NTKERNELAPI
#define NTKERNELAPI
#endif

#define PASSIVE_LEVEL 0
#define LOW_LEVEL 0
#define APC_LEVEL 1
#define DISPATCH_LEVEL 2
#define CMCI_LEVEL 5
#define CLOCK_LEVEL 13
#define IPI_LEVEL 14
#define HIGH_LEVEL 15

#define PAGE_SIZE 0x1000
#define PAGE_SHIFT 12
#define BYTES_TO_PAGES(n) (((SIZE_T)(n) + PAGE_SIZE - 1) >> PAGE_SHIFT)
#define ROUND_TO_PAGES(n) (((ULONG_PTR)(n) + PAGE_SIZE - 1) & ~(ULONG_PTR)(PAGE_SIZE - 1))
#define PAGE_ALIGN(va) ((PVOID)((ULONG_PTR)(va) & ~(ULONG_PTR)(PAGE_SIZE - 1)))
#define BYTE_OFFSET(va) ((ULONG)((ULONG_PTR)(va) & (PAGE_SIZE - 1)))
#define ADDRESS_AND_SIZE_TO_SPAN_PAGES(va, size)                                                                     \
    ((SIZE_T)((((ULONG_PTR)(va) & (PAGE_SIZE - 1)) + (SIZE_T)(size) + PAGE_SIZE - 1) >> PAGE_SHIFT))

struct _KTHREAD;
struct _KPROCESS;
struct _ETHREAD;
struct _EPROCESS;
struct _DEVICE_OBJECT;
struct _DRIVER_OBJECT;
struct _FILE_OBJECT;
struct _IRP;
struct _KDPC;
struct _KAPC;

typedef struct _KTHREAD *PKTHREAD, *PRKTHREAD;
typedef struct _KPROCESS *PKPROCESS, *PRKPROCESS;
typedef struct _ETHREAD *PETHREAD;
typedef struct _EPROCESS *PEPROCESS;

/* dispatcher objects. */
typedef enum _KOBJECTS {
    EventNotificationObject = 0,
    EventSynchronizationObject = 1,
    MutantObject = 2,
    ProcessObject = 3,
    QueueObject = 4,
    SemaphoreObject = 5,
    ThreadObject = 6,
    GateObject = 7,
    TimerNotificationObject = 8,
    TimerSynchronizationObject = 9,
    ApcObject = 18,
    DpcObject = 19,
    DeviceQueueObject = 20,
} KOBJECTS;

typedef struct _DISPATCHER_HEADER {
    UCHAR Type;
    UCHAR Signalling;
    UCHAR Size;
    UCHAR Reserved1;
    LONG SignalState;
    LIST_ENTRY WaitListHead;
} DISPATCHER_HEADER, *PDISPATCHER_HEADER;
MIME_STATIC_ASSERT(sizeof(DISPATCHER_HEADER) == 0x18, "DISPATCHER_HEADER");

typedef struct _KEVENT {
    DISPATCHER_HEADER Header;
} KEVENT, *PKEVENT, *PRKEVENT;

typedef struct _KSEMAPHORE {
    DISPATCHER_HEADER Header;
    LONG Limit;
} KSEMAPHORE, *PKSEMAPHORE, *PRKSEMAPHORE;
MIME_STATIC_ASSERT(sizeof(KSEMAPHORE) == 0x20, "KSEMAPHORE");

typedef struct _KMUTANT {
    DISPATCHER_HEADER Header;
    LIST_ENTRY MutantListEntry;
    struct _KTHREAD *OwnerThread;
    BOOLEAN Abandoned;
    UCHAR ApcDisable;
} KMUTANT, *PKMUTANT, *PRKMUTANT, KMUTEX, *PKMUTEX, *PRKMUTEX;
MIME_STATIC_ASSERT(sizeof(KMUTANT) == 0x38, "KMUTANT");

typedef void(NTAPI *PKDEFERRED_ROUTINE)(struct _KDPC *Dpc, PVOID DeferredContext, PVOID SystemArgument1,
                                        PVOID SystemArgument2);

typedef struct _KDPC {
    UCHAR Type;
    UCHAR Importance;
    USHORT Number;
    ULONG Inserted;
    SINGLE_LIST_ENTRY DpcListEntry;
    KAFFINITY ProcessorHistory;
    PKDEFERRED_ROUTINE DeferredRoutine;
    PVOID DeferredContext;
    PVOID SystemArgument1;
    PVOID SystemArgument2;
    PVOID DpcData;
} KDPC, *PKDPC, *PRKDPC;
MIME_STATIC_ASSERT(sizeof(KDPC) == 0x40, "KDPC");

typedef struct _KTIMER {
    DISPATCHER_HEADER Header;
    ULARGE_INTEGER DueTime;
    LIST_ENTRY TimerListEntry;
    struct _KDPC *Dpc;
    ULONG Processor;
    LONG Period;
} KTIMER, *PKTIMER, *PRKTIMER;
MIME_STATIC_ASSERT(sizeof(KTIMER) == 0x40, "KTIMER");

typedef struct _KQUEUE {
    DISPATCHER_HEADER Header;
    LIST_ENTRY EntryListHead;
    volatile ULONG CurrentCount;
    ULONG MaximumCount;
    LIST_ENTRY ThreadListHead;
} KQUEUE, *PKQUEUE, *PRKQUEUE;
MIME_STATIC_ASSERT(sizeof(KQUEUE) == 0x40, "KQUEUE");

typedef enum _KAPC_ENVIRONMENT {
    OriginalApcEnvironment,
    AttachedApcEnvironment,
    CurrentApcEnvironment,
    InsertApcEnvironment
} KAPC_ENVIRONMENT;

typedef void(NTAPI *PKNORMAL_ROUTINE)(PVOID NormalContext, PVOID SystemArgument1, PVOID SystemArgument2);
typedef void(NTAPI *PKKERNEL_ROUTINE)(struct _KAPC *Apc, PKNORMAL_ROUTINE *NormalRoutine, PVOID *NormalContext,
                                      PVOID *SystemArgument1, PVOID *SystemArgument2);
typedef void(NTAPI *PKRUNDOWN_ROUTINE)(struct _KAPC *Apc);

typedef struct _KAPC {
    UCHAR Type;
    UCHAR SpareByte0;
    UCHAR Size;
    UCHAR SpareByte1;
    ULONG SpareLong0;
    struct _KTHREAD *Thread;
    LIST_ENTRY ApcListEntry;
    PKKERNEL_ROUTINE KernelRoutine;
    PKRUNDOWN_ROUTINE RundownRoutine;
    PKNORMAL_ROUTINE NormalRoutine;
    PVOID NormalContext;
    PVOID SystemArgument1;
    PVOID SystemArgument2;
    CCHAR ApcStateIndex;
    KPROCESSOR_MODE ApcMode;
    BOOLEAN Inserted;
} KAPC, *PKAPC, *PRKAPC;
MIME_STATIC_ASSERT(sizeof(KAPC) == 0x58, "KAPC");

typedef enum _KWAIT_REASON {
    Executive = 0,
    FreePage,
    PageIn,
    PoolAllocation,
    DelayExecution,
    Suspended,
    UserRequest,
    WrExecutive,
    WrFreePage,
    WrPageIn,
    WrPoolAllocation,
    WrDelayExecution,
    WrSuspended,
    WrUserRequest,
    WrEventPair,
    WrQueue,
    WrLpcReceive,
    WrLpcReply,
    WrVirtualMemory,
    WrPageOut,
    WrRendezvous,
    WrKeyedEvent,
    WrTerminated,
    WrProcessInSwap,
    WrCpuRateControl,
    WrCalloutStack,
    WrKernel,
    WrResource,
    WrPushLock,
    WrMutex,
    WrQuantumEnd,
    WrDispatchInt,
    WrPreempted,
    WrYieldExecution,
    WrFastMutex,
    WrGuardedMutex,
    WrRundown,
    WrAlertByThreadId,
    WrDeferredPreempt,
    WrPhysicalFault,
    WrIoRing,
    WrMdlCache,
    WrRcu,
    MaximumWaitReason
} KWAIT_REASON;

typedef struct _FAST_MUTEX {
    LONG Count;
    PVOID Owner;
    ULONG Contention;
    KEVENT Event;
    ULONG OldIrql;
} FAST_MUTEX, *PFAST_MUTEX, KGUARDED_MUTEX, *PKGUARDED_MUTEX;

typedef struct _EX_PUSH_LOCK {
    ULONG_PTR Value;
} EX_PUSH_LOCK, *PEX_PUSH_LOCK;

typedef struct _ERESOURCE {
    LIST_ENTRY SystemResourcesList;
    PVOID OwnerTable;
    SHORT ActiveCount;
    USHORT Flag;
    PKSEMAPHORE SharedWaiters;
    PKEVENT ExclusiveWaiters;
    UCHAR OwnerEntry[16];
    ULONG ActiveEntries;
    ULONG ContentionCount;
    ULONG NumberOfSharedWaiters;
    ULONG NumberOfExclusiveWaiters;
    PVOID Reserved2;
    PVOID Address;
    KSPIN_LOCK SpinLock;
} ERESOURCE, *PERESOURCE;

/* pool. */
typedef enum _POOL_TYPE {
    NonPagedPool = 0,
    NonPagedPoolExecute = 0,
    PagedPool = 1,
    NonPagedPoolMustSucceed = 2,
    NonPagedPoolCacheAligned = 4,
    PagedPoolCacheAligned = 5,
    NonPagedPoolNx = 512,
} POOL_TYPE;

#define POOL_FLAG_UNINITIALIZED 0x0000000000000002ull
#define POOL_FLAG_PAGED 0x0000000000000100ull
#define POOL_FLAG_NON_PAGED 0x0000000000000040ull
#define POOL_FLAG_NON_PAGED_EXECUTE 0x0000000000000080ull
#define POOL_FLAG_RAISE_ON_FAILURE 0x0000000000000020ull

typedef ULONG64 POOL_FLAGS;

/* memory descriptor lists. */
typedef struct _MDL {
    struct _MDL *Next;
    CSHORT Size;
    CSHORT MdlFlags;
    struct _EPROCESS *Process;
    PVOID MappedSystemVa;
    PVOID StartVa;
    ULONG ByteCount;
    ULONG ByteOffset;
} MDL, *PMDL;

#define MDL_MAPPED_TO_SYSTEM_VA 0x0001
#define MDL_PAGES_LOCKED 0x0002
#define MDL_SOURCE_IS_NONPAGED_POOL 0x0004
#define MDL_PARTIAL 0x0010
#define MDL_PARTIAL_HAS_BEEN_MAPPED 0x0020
#define MDL_WRITE_OPERATION 0x0080
#define MDL_PARENT_MAPPED_SYSTEM_VA 0x0100
#define MdlMappingNoWrite 0x80000000u
#define MdlMappingNoExecute 0x40000000u

typedef LARGE_INTEGER PHYSICAL_ADDRESS, *PPHYSICAL_ADDRESS;

/* i/o manager. */
#define IRP_MJ_CREATE 0x00
#define IRP_MJ_CREATE_NAMED_PIPE 0x01
#define IRP_MJ_CLOSE 0x02
#define IRP_MJ_READ 0x03
#define IRP_MJ_WRITE 0x04
#define IRP_MJ_QUERY_INFORMATION 0x05
#define IRP_MJ_SET_INFORMATION 0x06
#define IRP_MJ_QUERY_EA 0x07
#define IRP_MJ_SET_EA 0x08
#define IRP_MJ_FLUSH_BUFFERS 0x09
#define IRP_MJ_QUERY_VOLUME_INFORMATION 0x0a
#define IRP_MJ_SET_VOLUME_INFORMATION 0x0b
#define IRP_MJ_DIRECTORY_CONTROL 0x0c
#define IRP_MJ_FILE_SYSTEM_CONTROL 0x0d
#define IRP_MJ_DEVICE_CONTROL 0x0e
#define IRP_MJ_INTERNAL_DEVICE_CONTROL 0x0f
#define IRP_MJ_SHUTDOWN 0x10
#define IRP_MJ_LOCK_CONTROL 0x11
#define IRP_MJ_CLEANUP 0x12
#define IRP_MJ_CREATE_MAILSLOT 0x13
#define IRP_MJ_QUERY_SECURITY 0x14
#define IRP_MJ_SET_SECURITY 0x15
#define IRP_MJ_POWER 0x16
#define IRP_MJ_SYSTEM_CONTROL 0x17
#define IRP_MJ_DEVICE_CHANGE 0x18
#define IRP_MJ_QUERY_QUOTA 0x19
#define IRP_MJ_SET_QUOTA 0x1a
#define IRP_MJ_PNP 0x1b
#define IRP_MJ_MAXIMUM_FUNCTION 0x1b

#define IRP_MN_QUERY_DIRECTORY 0x01

#define IO_NO_INCREMENT 0
#define IO_DISK_INCREMENT 1
#define IO_KEYBOARD_INCREMENT 6

#define SL_RESTART_SCAN 0x01
#define SL_RETURN_SINGLE_ENTRY 0x02
#define SL_INDEX_SPECIFIED 0x04
#define SL_CASE_SENSITIVE 0x80
/* a create from user mode, which the file system checks against the file's descriptor. */
#define SL_FORCE_ACCESS_CHECK 0x01
/* in the request of a link: the file system asks the descriptor of the file for FILE_WRITE_ATTRIBUTES, as the handle lacks it. */
#define SL_LINK_CHECK_SOURCE 0x02
/* mime private: a create that only wants the name's attributes, which the file system may answer without a handle. */
#define SL_OPEN_STAT_ONLY 0x10

#define SL_PENDING_RETURNED 0x01
#define SL_INVOKE_ON_CANCEL 0x20
#define SL_INVOKE_ON_SUCCESS 0x40
#define SL_INVOKE_ON_ERROR 0x80

#ifndef METHOD_BUFFERED
#define METHOD_BUFFERED 0
#define METHOD_IN_DIRECT 1
#define METHOD_OUT_DIRECT 2
#define METHOD_NEITHER 3
#endif
#define DO_BUFFERED_IO 0x00000004
#define DO_EXCLUSIVE 0x00000008
#define DO_DIRECT_IO 0x00000010
#define DO_DEVICE_INITIALIZING 0x00000080
#define DO_BUS_ENUMERATED_DEVICE 0x00001000

#define FILE_DEVICE_DISK 0x00000007
#define FILE_DEVICE_DISK_FILE_SYSTEM 0x00000008
#define FILE_DEVICE_NETWORK_FILE_SYSTEM 0x00000014
#define FILE_DEVICE_NULL 0x00000015
#define FILE_DEVICE_UNKNOWN 0x00000022

#define FILE_REMOTE_DEVICE 0x00000010
#define FILE_DEVICE_SECURE_OPEN 0x00000100

#define FO_SYNCHRONOUS_IO 0x00000002
#define FO_ALERTABLE_IO 0x00000004
#define FO_NO_INTERMEDIATE_BUFFERING 0x00000008
#define FO_DIRECTORY_FILE 0x00080000 /* mime private */
#define FO_APPEND_ONLY 0x20000000    /* mime private: opened with FILE_APPEND_DATA and without FILE_WRITE_DATA */
#define FO_DELETE_ON_CLOSE 0x00010000
#define FO_SKIP_COMPLETION_PORT 0x02000000
#define FO_SKIP_SET_EVENT 0x04000000
#define FO_HANDLE_CREATED 0x00040000

#define IRP_NOCACHE 0x00000001
#define IRP_PAGING_IO 0x00000002
#define IRP_SYNCHRONOUS_API 0x00000004
#define IRP_ASSOCIATED_IRP 0x00000008
#define IRP_BUFFERED_IO 0x00000010
#define IRP_DEALLOCATE_BUFFER 0x00000020
#define IRP_INPUT_OPERATION 0x00000040
#define IRP_CREATE_OPERATION 0x00000080
#define IRP_READ_OPERATION 0x00000100
#define IRP_WRITE_OPERATION 0x00000200
#define IRP_CLOSE_OPERATION 0x00000400

typedef struct _IO_SECURITY_CONTEXT {
    PVOID SecurityQos;
    PVOID AccessState;
    ACCESS_MASK DesiredAccess;
    ULONG FullCreateOptions;
    PVOID SecurityDescriptor; /* mime: the creator's descriptor as a self relative pool copy, or NULL. */
    /* mime: rights granted by a file system that checked the open, instead of the access asked for. */
    ACCESS_MASK GrantedAccess;
    BOOLEAN Checked;
} IO_SECURITY_CONTEXT, *PIO_SECURITY_CONTEXT;

/* the power manager. */
#ifndef MIME_SYSTEM_POWER_STATE_DEFINED
#define MIME_SYSTEM_POWER_STATE_DEFINED
typedef enum _SYSTEM_POWER_STATE {
    PowerSystemUnspecified = 0,
    PowerSystemWorking = 1,
    PowerSystemSleeping1 = 2,
    PowerSystemSleeping2 = 3,
    PowerSystemSleeping3 = 4,
    PowerSystemHibernate = 5,
    PowerSystemShutdown = 6,
    PowerSystemMaximum = 7
} SYSTEM_POWER_STATE, *PSYSTEM_POWER_STATE;
#endif

typedef enum _DEVICE_POWER_STATE {
    PowerDeviceUnspecified = 0,
    PowerDeviceD0,
    PowerDeviceD1,
    PowerDeviceD2,
    PowerDeviceD3,
    PowerDeviceMaximum
} DEVICE_POWER_STATE, *PDEVICE_POWER_STATE;

typedef union _POWER_STATE {
    SYSTEM_POWER_STATE SystemState;
    DEVICE_POWER_STATE DeviceState;
} POWER_STATE, *PPOWER_STATE;

typedef enum _POWER_STATE_TYPE { SystemPowerState = 0, DevicePowerState } POWER_STATE_TYPE, *PPOWER_STATE_TYPE;

typedef enum {
    PowerActionNone = 0,
    PowerActionReserved,
    PowerActionSleep,
    PowerActionHibernate,
    PowerActionShutdown,
    PowerActionShutdownReset,
    PowerActionShutdownOff,
    PowerActionWarmEject,
    PowerActionDisplayOff
} POWER_ACTION, *PPOWER_ACTION;

#define IRP_MN_WAIT_WAKE 0x00
#define IRP_MN_POWER_SEQUENCE 0x01
#define IRP_MN_SET_POWER 0x02
#define IRP_MN_QUERY_POWER 0x03

#define IRP_MN_START_DEVICE 0x00
#define IRP_MN_REMOVE_DEVICE 0x02
#define IRP_MN_STOP_DEVICE 0x04
#define IRP_MN_SURPRISE_REMOVAL 0x17

typedef struct _IO_STACK_LOCATION {
    UCHAR MajorFunction;
    UCHAR MinorFunction;
    UCHAR Flags;
    UCHAR Control;
    union {
        struct {
            PIO_SECURITY_CONTEXT SecurityContext;
            ULONG Options; /* disposition << 24 | create options */
            USHORT FileAttributes;
            USHORT ShareAccess;
            ULONG EaLength;
        } Create;
        struct {
            ULONG Length;
            ULONG Key;
            ULONG Flags;
            LARGE_INTEGER ByteOffset;
        } Read;
        struct {
            ULONG Length;
            ULONG Key;
            ULONG Flags;
            LARGE_INTEGER ByteOffset;
        } Write;
        struct {
            ULONG Length;
            PUNICODE_STRING FileName;
            FILE_INFORMATION_CLASS FileInformationClass;
            ULONG FileIndex;
        } QueryDirectory;
        struct {
            ULONG Length;
            FILE_INFORMATION_CLASS FileInformationClass;
        } QueryFile;
        struct {
            ULONG Length;
            FILE_INFORMATION_CLASS FileInformationClass;
            struct _FILE_OBJECT *FileObject;
            union {
                struct {
                    BOOLEAN ReplaceIfExists;
                    BOOLEAN AdvanceOnly;
                };
                ULONG ClusterCount;
                HANDLE DeleteHandle;
            };
        } SetFile;
        struct {
            ULONG Length;
            FS_INFORMATION_CLASS FsInformationClass;
        } QueryVolume;
        struct {
            ULONG OutputBufferLength;
            ULONG InputBufferLength;
            ULONG IoControlCode;
            PVOID Type3InputBuffer;
        } DeviceIoControl;
        struct {
            SYSTEM_POWER_STATE PowerState;
        } WaitWake;
        struct {
            union {
                ULONG SystemContext;
                ULONG SystemPowerStateContext;
            };
            DECLSPEC_ALIGN(8) POWER_STATE_TYPE Type;
            DECLSPEC_ALIGN(8) POWER_STATE State;
            DECLSPEC_ALIGN(8) POWER_ACTION ShutdownType;
        } Power;
        struct {
            PVOID Argument1;
            PVOID Argument2;
            PVOID Argument3;
            PVOID Argument4;
        } Others;
    } Parameters;
    struct _DEVICE_OBJECT *DeviceObject;
    struct _FILE_OBJECT *FileObject;
    NTSTATUS(NTAPI *CompletionRoutine)(struct _DEVICE_OBJECT *, struct _IRP *, PVOID);
    PVOID Context;
} IO_STACK_LOCATION, *PIO_STACK_LOCATION;
MIME_FIELD_AT(IO_STACK_LOCATION, Parameters, 0x8);
MIME_FIELD_AT(IO_STACK_LOCATION, DeviceObject, 0x28);
MIME_FIELD_AT(IO_STACK_LOCATION, FileObject, 0x30);
MIME_STATIC_ASSERT(sizeof(IO_STACK_LOCATION) == 0x48, "IO_STACK_LOCATION");

typedef NTSTATUS(NTAPI *PIO_COMPLETION_ROUTINE)(struct _DEVICE_OBJECT *DeviceObject, struct _IRP *Irp,
                                               PVOID Context);
typedef void(NTAPI *PDRIVER_CANCEL)(struct _DEVICE_OBJECT *DeviceObject, struct _IRP *Irp);

typedef struct _KDEVICE_QUEUE_ENTRY {
    LIST_ENTRY DeviceListEntry;
    ULONG SortKey;
    BOOLEAN Inserted;
} KDEVICE_QUEUE_ENTRY, *PKDEVICE_QUEUE_ENTRY;

typedef struct _KDEVICE_QUEUE {
    CSHORT Type;
    CSHORT Size;
    LIST_ENTRY DeviceListHead;
    KSPIN_LOCK Lock;
    union {
        BOOLEAN Busy;
        struct {
            LONG64 Reserved : 8;
            LONG64 Hint : 56;
        };
    };
} KDEVICE_QUEUE, *PKDEVICE_QUEUE;
MIME_STATIC_ASSERT(sizeof(KDEVICE_QUEUE) == 0x28, "KDEVICE_QUEUE");

NTKERNELAPI void NTAPI KeInitializeDeviceQueue(PKDEVICE_QUEUE queue);
NTKERNELAPI BOOLEAN NTAPI KeInsertDeviceQueue(PKDEVICE_QUEUE queue, PKDEVICE_QUEUE_ENTRY entry);
NTKERNELAPI BOOLEAN NTAPI KeInsertByKeyDeviceQueue(PKDEVICE_QUEUE queue, PKDEVICE_QUEUE_ENTRY entry, ULONG key);
NTKERNELAPI PKDEVICE_QUEUE_ENTRY NTAPI KeRemoveDeviceQueue(PKDEVICE_QUEUE queue);
NTKERNELAPI PKDEVICE_QUEUE_ENTRY NTAPI KeRemoveByKeyDeviceQueue(PKDEVICE_QUEUE queue, ULONG key);
NTKERNELAPI PKDEVICE_QUEUE_ENTRY NTAPI KeRemoveByKeyDeviceQueueIfBusy(PKDEVICE_QUEUE queue, ULONG key);
NTKERNELAPI BOOLEAN NTAPI KeRemoveEntryDeviceQueue(PKDEVICE_QUEUE queue, PKDEVICE_QUEUE_ENTRY entry);

typedef struct _IRP {
    CSHORT Type;
    USHORT Size;
    PMDL MdlAddress;
    ULONG Flags;
    union {
        struct _IRP *MasterIrp;
        LONG IrpCount;
        PVOID SystemBuffer;
    } AssociatedIrp;
    LIST_ENTRY ThreadListEntry;
    IO_STATUS_BLOCK IoStatus;
    KPROCESSOR_MODE RequestorMode;
    BOOLEAN PendingReturned;
    CHAR StackCount;
    CHAR CurrentLocation;
    BOOLEAN Cancel;
    KIRQL CancelIrql;
    CCHAR ApcEnvironment;
    UCHAR AllocationFlags;
    PIO_STATUS_BLOCK UserIosb;
    PKEVENT UserEvent;
    union {
        struct {
            PIO_APC_ROUTINE UserApcRoutine;
            PVOID UserApcContext;
        } AsynchronousParameters;
        LARGE_INTEGER AllocationSize;
    } Overlay;
    PDRIVER_CANCEL CancelRoutine;
    PVOID UserBuffer;
    union {
        struct {
            union {
                KDEVICE_QUEUE_ENTRY DeviceQueueEntry;
                PVOID DriverContext[4];
            };
            PETHREAD Thread;
            PCHAR AuxiliaryBuffer;
            LIST_ENTRY ListEntry;
            union {
                struct _IO_STACK_LOCATION *CurrentStackLocation;
                ULONG PacketType;
            };
            struct _FILE_OBJECT *OriginalFileObject;
        } Overlay;
        KAPC Apc;
        PVOID CompletionKey;
    } Tail;
} IRP, *PIRP;
MIME_FIELD_AT(IRP, IoStatus, 0x30);
MIME_FIELD_AT(IRP, UserIosb, 0x48);
MIME_FIELD_AT(IRP, UserBuffer, 0x70);
MIME_FIELD_AT(IRP, Tail.Overlay.Thread, 0x98);
MIME_FIELD_AT(IRP, Tail.Overlay.CurrentStackLocation, 0xB8);
MIME_STATIC_ASSERT(sizeof(IRP) == 0xD0, "IRP");

typedef NTSTATUS(NTAPI *PDRIVER_DISPATCH)(struct _DEVICE_OBJECT *DeviceObject, struct _IRP *Irp);
typedef NTSTATUS(NTAPI *PDRIVER_INITIALIZE)(struct _DRIVER_OBJECT *DriverObject, PUNICODE_STRING RegistryPath);
typedef void(NTAPI *PDRIVER_UNLOAD)(struct _DRIVER_OBJECT *DriverObject);
typedef void(NTAPI *PDRIVER_STARTIO)(struct _DEVICE_OBJECT *DeviceObject, struct _IRP *Irp);
typedef NTSTATUS(NTAPI *PDRIVER_ADD_DEVICE)(struct _DRIVER_OBJECT *DriverObject,
                                           struct _DEVICE_OBJECT *PhysicalDeviceObject);

typedef struct _DRIVER_EXTENSION {
    struct _DRIVER_OBJECT *DriverObject;
    PDRIVER_ADD_DEVICE AddDevice;
    ULONG Count;
    UNICODE_STRING ServiceKeyName;
} DRIVER_EXTENSION, *PDRIVER_EXTENSION;

typedef struct _DRIVER_OBJECT {
    CSHORT Type;
    CSHORT Size;
    struct _DEVICE_OBJECT *DeviceObject;
    ULONG Flags;
    PVOID DriverStart;
    ULONG DriverSize;
    PVOID DriverSection;
    PDRIVER_EXTENSION DriverExtension;
    UNICODE_STRING DriverName;
    PUNICODE_STRING HardwareDatabase;
    PVOID FastIoDispatch;
    PDRIVER_INITIALIZE DriverInit;
    PDRIVER_STARTIO DriverStartIo;
    PDRIVER_UNLOAD DriverUnload;
    PDRIVER_DISPATCH MajorFunction[IRP_MJ_MAXIMUM_FUNCTION + 1];
} DRIVER_OBJECT, *PDRIVER_OBJECT;
MIME_FIELD_AT(DRIVER_OBJECT, DriverName, 0x38);
MIME_FIELD_AT(DRIVER_OBJECT, DriverInit, 0x58);
MIME_FIELD_AT(DRIVER_OBJECT, MajorFunction, 0x70);
MIME_STATIC_ASSERT(sizeof(DRIVER_OBJECT) == 0x150, "DRIVER_OBJECT");

typedef struct _VPB {
    CSHORT Type;
    CSHORT Size;
    USHORT Flags;
    USHORT VolumeLabelLength;
    struct _DEVICE_OBJECT *DeviceObject;
    struct _DEVICE_OBJECT *RealDevice;
    ULONG SerialNumber;
    ULONG ReferenceCount;
    WCHAR VolumeLabel[32];
} VPB, *PVPB;

typedef struct DECLSPEC_ALIGN(16) _DEVICE_OBJECT {
    CSHORT Type;
    USHORT Size;
    LONG ReferenceCount;
    struct _DRIVER_OBJECT *DriverObject;
    struct _DEVICE_OBJECT *NextDevice;
    struct _DEVICE_OBJECT *AttachedDevice;
    struct _IRP *CurrentIrp;
    PVOID Timer;
    ULONG Flags;
    ULONG Characteristics;
    PVPB Vpb;
    PVOID DeviceExtension;
    ULONG DeviceType;
    CCHAR StackSize;
    ULONG64 QueueReserved[9];
    ULONG AlignmentRequirement;
    KDEVICE_QUEUE DeviceQueue;
    KDPC Dpc;
    ULONG ActiveThreadCount;
    PVOID SecurityDescriptor;
    KEVENT DeviceLock;
    USHORT SectorSize;
    USHORT Spare1;
    PVOID DeviceObjectExtension;
    PVOID Reserved;
} DEVICE_OBJECT, *PDEVICE_OBJECT;
MIME_FIELD_AT(DEVICE_OBJECT, DeviceExtension, 0x40);
MIME_FIELD_AT(DEVICE_OBJECT, DeviceType, 0x48);
MIME_FIELD_AT(DEVICE_OBJECT, Dpc, 0xC8);
MIME_FIELD_AT(DEVICE_OBJECT, DeviceLock, 0x118);
MIME_STATIC_ASSERT(sizeof(DEVICE_OBJECT) == 0x150, "DEVICE_OBJECT");

typedef struct _SECTION_OBJECT_POINTERS {
    PVOID DataSectionObject;
    PVOID SharedCacheMap;
    PVOID ImageSectionObject;
} SECTION_OBJECT_POINTERS, *PSECTION_OBJECT_POINTERS;

typedef struct _FILE_OBJECT {
    CSHORT Type;
    CSHORT Size;
    PDEVICE_OBJECT DeviceObject;
    PVPB Vpb;
    PVOID FsContext;
    PVOID FsContext2;
    PSECTION_OBJECT_POINTERS SectionObjectPointer;
    PVOID PrivateCacheMap;
    NTSTATUS FinalStatus;
    struct _FILE_OBJECT *RelatedFileObject;
    BOOLEAN LockOperation;
    BOOLEAN DeletePending;
    BOOLEAN ReadAccess;
    BOOLEAN WriteAccess;
    BOOLEAN DeleteAccess;
    BOOLEAN SharedRead;
    BOOLEAN SharedWrite;
    BOOLEAN SharedDelete;
    ULONG Flags;
    UNICODE_STRING FileName;
    LARGE_INTEGER CurrentByteOffset;
    ULONG Waiters;
    ULONG Busy;
    PVOID LastLock;
    KEVENT Lock;
    KEVENT Event;
    PVOID CompletionContext;
    KSPIN_LOCK IrpListLock;
    LIST_ENTRY IrpList;
    PVOID FileObjectExtension;
} FILE_OBJECT, *PFILE_OBJECT;
MIME_FIELD_AT(FILE_OBJECT, FsContext, 0x18);
MIME_FIELD_AT(FILE_OBJECT, Flags, 0x50);
MIME_FIELD_AT(FILE_OBJECT, FileName, 0x58);
MIME_FIELD_AT(FILE_OBJECT, CurrentByteOffset, 0x68);
MIME_FIELD_AT(FILE_OBJECT, Event, 0x98);
MIME_STATIC_ASSERT(sizeof(FILE_OBJECT) == 0xD8, "FILE_OBJECT");

#define IO_TYPE_DRIVER 4
#define IO_TYPE_DEVICE 3
#define IO_TYPE_FILE 5
#define IO_TYPE_IRP 6

FORCEINLINE PIO_STACK_LOCATION IoGetCurrentIrpStackLocation(PIRP irp)
{
    return irp->Tail.Overlay.CurrentStackLocation;
}

FORCEINLINE PIO_STACK_LOCATION IoGetNextIrpStackLocation(PIRP irp)
{
    return irp->Tail.Overlay.CurrentStackLocation - 1;
}

FORCEINLINE void IoSkipCurrentIrpStackLocation(PIRP irp)
{
    irp->CurrentLocation++;
    irp->Tail.Overlay.CurrentStackLocation++;
}

FORCEINLINE void IoCopyCurrentIrpStackLocationToNext(PIRP irp)
{
    PIO_STACK_LOCATION cur = IoGetCurrentIrpStackLocation(irp);
    PIO_STACK_LOCATION next = IoGetNextIrpStackLocation(irp);
    *next = *cur;
    next->CompletionRoutine = nullptr;
    next->Context = nullptr;
    next->Control = 0;
}

FORCEINLINE void IoMarkIrpPending(PIRP irp)
{
    IoGetCurrentIrpStackLocation(irp)->Control |= SL_PENDING_RETURNED;
}

FORCEINLINE void IoSetCompletionRoutine(PIRP irp, PIO_COMPLETION_ROUTINE routine, PVOID context,
                                        BOOLEAN on_success, BOOLEAN on_error, BOOLEAN on_cancel)
{
    PIO_STACK_LOCATION next = IoGetNextIrpStackLocation(irp);
    next->CompletionRoutine = routine;
    next->Context = context;
    next->Control = 0;
    if (on_success)
        next->Control |= SL_INVOKE_ON_SUCCESS;
    if (on_error)
        next->Control |= SL_INVOKE_ON_ERROR;
    if (on_cancel)
        next->Control |= SL_INVOKE_ON_CANCEL;
}

typedef struct _IO_REMOVE_LOCK_COMMON_BLOCK {
    BOOLEAN Removed;
    BOOLEAN Reserved[3];
    volatile LONG IoCount;
    KEVENT RemoveEvent;
} IO_REMOVE_LOCK_COMMON_BLOCK;

typedef struct _IO_REMOVE_LOCK_TRACKING_BLOCK {
    struct _IO_REMOVE_LOCK_TRACKING_BLOCK *Link;
    PVOID Tag;
    LARGE_INTEGER TimeLocked;
    PCSTR File;
    ULONG Line;
} IO_REMOVE_LOCK_TRACKING_BLOCK, *PIO_REMOVE_LOCK_TRACKING_BLOCK;

typedef struct _IO_REMOVE_LOCK_DBG_BLOCK {
    LONG Signature;
    ULONG HighWatermark;
    LONGLONG MaxLockedTicks;
    LONG AllocateTag;
    LIST_ENTRY LockList;
    KSPIN_LOCK Spin;
    volatile LONG LowMemoryCount;
    ULONG Reserved1[4];
    PVOID Reserved2;
    PIO_REMOVE_LOCK_TRACKING_BLOCK Blocks;
} IO_REMOVE_LOCK_DBG_BLOCK;

typedef struct _IO_REMOVE_LOCK {
    IO_REMOVE_LOCK_COMMON_BLOCK Common;
} IO_REMOVE_LOCK, *PIO_REMOVE_LOCK;
MIME_STATIC_ASSERT(sizeof(IO_REMOVE_LOCK) == 0x20, "IO_REMOVE_LOCK");
MIME_STATIC_ASSERT(sizeof(IO_REMOVE_LOCK_COMMON_BLOCK) + sizeof(IO_REMOVE_LOCK_DBG_BLOCK) == 120, "IO_REMOVE_LOCK dbg");

/* cancel safe queues: the driver's routines, and the context that pairs a queued irp with its queue. */
#define IO_TYPE_CSQ_IRP_CONTEXT 1
#define IO_TYPE_CSQ 2
#define IO_TYPE_CSQ_EX 3

struct _IO_CSQ;
typedef struct _IO_CSQ_IRP_CONTEXT {
    ULONG Type;
    PIRP Irp;
    struct _IO_CSQ *Csq;
} IO_CSQ_IRP_CONTEXT, *PIO_CSQ_IRP_CONTEXT;

typedef void(NTAPI *PIO_CSQ_INSERT_IRP)(struct _IO_CSQ *Csq, PIRP Irp);
typedef NTSTATUS(NTAPI *PIO_CSQ_INSERT_IRP_EX)(struct _IO_CSQ *Csq, PIRP Irp, PVOID InsertContext);
typedef void(NTAPI *PIO_CSQ_REMOVE_IRP)(struct _IO_CSQ *Csq, PIRP Irp);
typedef PIRP(NTAPI *PIO_CSQ_PEEK_NEXT_IRP)(struct _IO_CSQ *Csq, PIRP Irp, PVOID PeekContext);
typedef void(NTAPI *PIO_CSQ_ACQUIRE_LOCK)(struct _IO_CSQ *Csq, PKIRQL Irql);
typedef void(NTAPI *PIO_CSQ_RELEASE_LOCK)(struct _IO_CSQ *Csq, KIRQL Irql);
typedef void(NTAPI *PIO_CSQ_COMPLETE_CANCELED_IRP)(struct _IO_CSQ *Csq, PIRP Irp);

typedef struct _IO_CSQ {
    ULONG Type;
    PIO_CSQ_INSERT_IRP CsqInsertIrp;
    PIO_CSQ_REMOVE_IRP CsqRemoveIrp;
    PIO_CSQ_PEEK_NEXT_IRP CsqPeekNextIrp;
    PIO_CSQ_ACQUIRE_LOCK CsqAcquireLock;
    PIO_CSQ_RELEASE_LOCK CsqReleaseLock;
    PIO_CSQ_COMPLETE_CANCELED_IRP CsqCompleteCanceledIrp;
    PVOID ReservePointer;
} IO_CSQ, *PIO_CSQ;
MIME_STATIC_ASSERT(sizeof(IO_CSQ) == 0x40, "IO_CSQ");

/* who has a file open for what, kept by file systems in their own structures. */
typedef struct _SHARE_ACCESS {
    ULONG OpenCount;
    ULONG Readers;
    ULONG Writers;
    ULONG Deleters;
    ULONG SharedRead;
    ULONG SharedWrite;
    ULONG SharedDelete;
} SHARE_ACCESS, *PSHARE_ACCESS;

NTKERNELAPI void NTAPI IoAcquireCancelSpinLock(PKIRQL irql);
NTKERNELAPI void NTAPI IoReleaseCancelSpinLock(KIRQL irql);
NTKERNELAPI BOOLEAN NTAPI IoCancelIrp(PIRP irp);
NTKERNELAPI void NTAPI IoInitializeRemoveLockEx(PIO_REMOVE_LOCK lock, ULONG tag, ULONG minutes, ULONG high_watermark, ULONG size);
NTKERNELAPI NTSTATUS NTAPI IoAcquireRemoveLockEx(PIO_REMOVE_LOCK lock, PVOID tag, PCSTR file, ULONG line, ULONG size);
NTKERNELAPI void NTAPI IoReleaseRemoveLockEx(PIO_REMOVE_LOCK lock, PVOID tag, ULONG size);
NTKERNELAPI void NTAPI IoReleaseRemoveLockAndWaitEx(PIO_REMOVE_LOCK lock, PVOID tag, ULONG size);
NTKERNELAPI NTSTATUS NTAPI IoCsqInitialize(PIO_CSQ csq, PIO_CSQ_INSERT_IRP insert, PIO_CSQ_REMOVE_IRP remove,
                               PIO_CSQ_PEEK_NEXT_IRP peek, PIO_CSQ_ACQUIRE_LOCK acquire, PIO_CSQ_RELEASE_LOCK release,
                               PIO_CSQ_COMPLETE_CANCELED_IRP complete);
NTKERNELAPI NTSTATUS NTAPI IoCsqInitializeEx(PIO_CSQ csq, PIO_CSQ_INSERT_IRP_EX insert, PIO_CSQ_REMOVE_IRP remove,
                                 PIO_CSQ_PEEK_NEXT_IRP peek, PIO_CSQ_ACQUIRE_LOCK acquire,
                                 PIO_CSQ_RELEASE_LOCK release, PIO_CSQ_COMPLETE_CANCELED_IRP complete);
NTKERNELAPI NTSTATUS NTAPI IoCsqInsertIrpEx(PIO_CSQ csq, PIRP irp, PIO_CSQ_IRP_CONTEXT context, PVOID insert_context);
NTKERNELAPI void NTAPI IoCsqInsertIrp(PIO_CSQ csq, PIRP irp, PIO_CSQ_IRP_CONTEXT context);
NTKERNELAPI PIRP NTAPI IoCsqRemoveNextIrp(PIO_CSQ csq, PVOID peek_context);
NTKERNELAPI PIRP NTAPI IoCsqRemoveIrp(PIO_CSQ csq, PIO_CSQ_IRP_CONTEXT context);
NTKERNELAPI NTSTATUS NTAPI IoCheckShareAccess(ACCESS_MASK desired, ULONG shared, PFILE_OBJECT file, PSHARE_ACCESS share,
                                    BOOLEAN update);
NTKERNELAPI void NTAPI IoSetShareAccess(ACCESS_MASK desired, ULONG shared, PFILE_OBJECT file, PSHARE_ACCESS share);
NTKERNELAPI void NTAPI IoUpdateShareAccess(PFILE_OBJECT file, PSHARE_ACCESS share);
NTKERNELAPI void NTAPI IoRemoveShareAccess(PFILE_OBJECT file, PSHARE_ACCESS share);

typedef void(NTAPI *PKSTART_ROUTINE)(PVOID StartContext);

/* system service tables, registered by win32k with KeAddSystemServiceTable. */
typedef struct _KSERVICE_DESCRIPTOR {
    PVOID Routine;
    UCHAR StackArgs; /* arguments beyond the eight passed in registers */
    UCHAR Implemented;
    USHORT Reserved;
} KSERVICE_DESCRIPTOR, *PKSERVICE_DESCRIPTOR;

/* exported kernel interface. */
NTKERNELAPI ULONG DbgPrint(PCSTR format, ...);
NTKERNELAPI ULONG vDbgPrintEx(ULONG component, ULONG level, PCSTR format, va_list ap);
NTKERNELAPI DECLSPEC_NORETURN void NTAPI KeBugCheckEx(ULONG code, ULONG_PTR p1, ULONG_PTR p2, ULONG_PTR p3,
                                                      ULONG_PTR p4);
NTKERNELAPI DECLSPEC_NORETURN void NTAPI KeBugCheck(ULONG code);

NTKERNELAPI KIRQL NTAPI KeGetCurrentIrql(void);
NTKERNELAPI KIRQL NTAPI KfRaiseIrql(KIRQL irql);
NTKERNELAPI void NTAPI KeLowerIrql(KIRQL irql);
NTKERNELAPI KIRQL NTAPI KeRaiseIrqlToDpcLevel(void);
#define KeRaiseIrql(a, b) (*(b) = KfRaiseIrql(a))
NTKERNELAPI KIRQL NTAPI KeAcquireSpinLockRaiseToDpc(PKSPIN_LOCK lock);
NTKERNELAPI void NTAPI KeReleaseSpinLock(PKSPIN_LOCK lock, KIRQL irql);
#define KeAcquireSpinLock(l, i) (*(i) = KeAcquireSpinLockRaiseToDpc(l))
NTKERNELAPI void NTAPI KeAcquireSpinLockAtDpcLevel(PKSPIN_LOCK lock);
NTKERNELAPI void NTAPI KeReleaseSpinLockFromDpcLevel(PKSPIN_LOCK lock);
FORCEINLINE void KeInitializeSpinLock(PKSPIN_LOCK lock)
{
    *lock = 0;
}

NTKERNELAPI PKTHREAD NTAPI KeGetCurrentThread(void);
NTKERNELAPI PEPROCESS NTAPI PsGetCurrentProcess(void);
NTKERNELAPI PETHREAD NTAPI PsGetCurrentThread(void);
NTKERNELAPI HANDLE NTAPI PsGetCurrentProcessId(void);
NTKERNELAPI HANDLE NTAPI PsGetCurrentThreadId(void);
NTKERNELAPI KPROCESSOR_MODE NTAPI ExGetPreviousMode(void);
NTKERNELAPI KPROCESSOR_MODE NTAPI KeGetPreviousMode(void);
NTKERNELAPI ULONG NTAPI KeGetCurrentProcessorNumber(void);

NTKERNELAPI void NTAPI KeInitializeEvent(PRKEVENT event, EVENT_TYPE type, BOOLEAN state);
NTKERNELAPI LONG NTAPI KeSetEvent(PRKEVENT event, KPRIORITY increment, BOOLEAN wait);
NTKERNELAPI LONG NTAPI KeResetEvent(PRKEVENT event);
NTKERNELAPI void NTAPI KeClearEvent(PRKEVENT event);
NTKERNELAPI LONG NTAPI KeReadStateEvent(PRKEVENT event);
NTKERNELAPI LONG NTAPI KePulseEvent(PRKEVENT event, KPRIORITY increment, BOOLEAN wait);
NTKERNELAPI void NTAPI KeInitializeSemaphore(PRKSEMAPHORE sem, LONG count, LONG limit);
NTKERNELAPI LONG NTAPI KeReleaseSemaphore(PRKSEMAPHORE sem, KPRIORITY increment, LONG adjustment, BOOLEAN wait);
NTKERNELAPI void NTAPI KeInitializeMutex(PRKMUTEX mutex, ULONG level);
NTKERNELAPI LONG NTAPI KeReleaseMutex(PRKMUTEX mutex, BOOLEAN wait);
NTKERNELAPI void NTAPI KeInitializeMutant(PRKMUTANT mutant, BOOLEAN initial_owner);
NTKERNELAPI LONG NTAPI KeReleaseMutant(PRKMUTANT mutant, KPRIORITY increment, BOOLEAN abandoned, BOOLEAN wait);
NTKERNELAPI void NTAPI KeInitializeTimer(PKTIMER timer);
NTKERNELAPI void NTAPI KeInitializeTimerEx(PKTIMER timer, TIMER_TYPE type);
NTKERNELAPI BOOLEAN NTAPI KeSetTimer(PKTIMER timer, LARGE_INTEGER due, PKDPC dpc);
NTKERNELAPI BOOLEAN NTAPI KeSetTimerEx(PKTIMER timer, LARGE_INTEGER due, LONG period, PKDPC dpc);
NTKERNELAPI BOOLEAN NTAPI KeCancelTimer(PKTIMER timer);
NTKERNELAPI BOOLEAN NTAPI KeReadStateTimer(PKTIMER timer);
NTKERNELAPI void NTAPI KeInitializeDpc(PRKDPC dpc, PKDEFERRED_ROUTINE routine, PVOID context);
NTKERNELAPI BOOLEAN NTAPI KeInsertQueueDpc(PRKDPC dpc, PVOID arg1, PVOID arg2);
NTKERNELAPI BOOLEAN NTAPI KeRemoveQueueDpc(PRKDPC dpc);
NTKERNELAPI NTSTATUS NTAPI KeWaitForSingleObject(PVOID object, KWAIT_REASON reason, KPROCESSOR_MODE mode,
                                                 BOOLEAN alertable, PLARGE_INTEGER timeout);
NTKERNELAPI NTSTATUS NTAPI KeWaitForMultipleObjects(ULONG count, PVOID objects[], WAIT_TYPE type,
                                                    KWAIT_REASON reason, KPROCESSOR_MODE mode,
                                                    BOOLEAN alertable, PLARGE_INTEGER timeout, PVOID wait_blocks);
#define KeWaitForMutexObject KeWaitForSingleObject
/* waits on the objects the handles name, files and processes included, and on one more object after them. */
NTKERNELAPI NTSTATUS NTAPI ExWaitHandlesAndObject(ULONG count, const HANDLE *handles, WAIT_TYPE type, BOOLEAN alertable,
                                                  PLARGE_INTEGER timeout, KPROCESSOR_MODE mode, PKEVENT extra);
NTKERNELAPI NTSTATUS NTAPI KeDelayExecutionThread(KPROCESSOR_MODE mode, BOOLEAN alertable, PLARGE_INTEGER interval);
NTKERNELAPI void NTAPI KeQuerySystemTime(PLARGE_INTEGER time);
NTKERNELAPI void NTAPI KeQueryTickCount(PLARGE_INTEGER count);
NTKERNELAPI ULONG NTAPI NtGetTickCount(void);
NTKERNELAPI ULONGLONG NTAPI KeQueryInterruptTime(void);
NTKERNELAPI LARGE_INTEGER NTAPI KeQueryPerformanceCounter(PLARGE_INTEGER frequency);
NTKERNELAPI ULONG NTAPI KeQueryTimeIncrement(void);
NTKERNELAPI void NTAPI KeEnterCriticalRegion(void);
NTKERNELAPI void NTAPI KeLeaveCriticalRegion(void);
NTKERNELAPI void NTAPI KeEnterGuardedRegion(void);
NTKERNELAPI void NTAPI KeLeaveGuardedRegion(void);
NTKERNELAPI void NTAPI KeInitializeGuardedMutex(PKGUARDED_MUTEX mutex);
NTKERNELAPI void NTAPI KeAcquireGuardedMutex(PKGUARDED_MUTEX mutex);
NTKERNELAPI void NTAPI KeReleaseGuardedMutex(PKGUARDED_MUTEX mutex);
NTKERNELAPI BOOLEAN NTAPI KeAddSystemServiceTable(PKSERVICE_DESCRIPTOR table, PVOID unused, ULONG count,
                                                  PVOID arguments, ULONG index);
NTKERNELAPI NTSTATUS NTAPI KeUserModeCallback(ULONG api, PVOID input, ULONG input_length, PVOID *output,
                                              PULONG output_length);
NTKERNELAPI void NTAPI KeStackAttachProcess(PRKPROCESS process, PVOID state);
NTKERNELAPI void NTAPI KeUnstackDetachProcess(PVOID state);
NTKERNELAPI void NTAPI ExInitializeFastMutex(PFAST_MUTEX mutex);
NTKERNELAPI void FASTCALL ExAcquireFastMutex(PFAST_MUTEX mutex);
NTKERNELAPI void FASTCALL ExReleaseFastMutex(PFAST_MUTEX mutex);
NTKERNELAPI void FASTCALL ExAcquireFastMutexUnsafe(PFAST_MUTEX mutex);
NTKERNELAPI void FASTCALL ExReleaseFastMutexUnsafe(PFAST_MUTEX mutex);
NTKERNELAPI void NTAPI ExInitializePushLock(PEX_PUSH_LOCK lock);
NTKERNELAPI void FASTCALL ExfAcquirePushLockExclusive(PEX_PUSH_LOCK lock);
NTKERNELAPI void FASTCALL ExfReleasePushLockExclusive(PEX_PUSH_LOCK lock);
NTKERNELAPI void FASTCALL ExfAcquirePushLockShared(PEX_PUSH_LOCK lock);
NTKERNELAPI void FASTCALL ExfReleasePushLockShared(PEX_PUSH_LOCK lock);
NTKERNELAPI NTSTATUS NTAPI ExInitializeResourceLite(PERESOURCE resource);
NTKERNELAPI NTSTATUS NTAPI ExDeleteResourceLite(PERESOURCE resource);
NTKERNELAPI BOOLEAN NTAPI ExAcquireResourceExclusiveLite(PERESOURCE resource, BOOLEAN wait);
NTKERNELAPI BOOLEAN NTAPI ExAcquireResourceSharedLite(PERESOURCE resource, BOOLEAN wait);
NTKERNELAPI void FASTCALL ExReleaseResourceLite(PERESOURCE resource);

NTKERNELAPI PVOID NTAPI ExAllocatePool2(POOL_FLAGS flags, SIZE_T size, ULONG tag);
/* Event tracing providers. */
typedef ULONGLONG REGHANDLE, *PREGHANDLE;
typedef struct _EVENT_DESCRIPTOR {
    USHORT Id;
    UCHAR Version, Channel, Level, Opcode;
    USHORT Task;
    ULONGLONG Keyword;
} EVENT_DESCRIPTOR, *PEVENT_DESCRIPTOR;
typedef const EVENT_DESCRIPTOR *PCEVENT_DESCRIPTOR;
typedef struct _EVENT_DATA_DESCRIPTOR {
    ULONGLONG Ptr;
    ULONG Size;
    ULONG Reserved;
} EVENT_DATA_DESCRIPTOR, *PEVENT_DATA_DESCRIPTOR;
typedef struct _EVENT_FILTER_DESCRIPTOR {
    ULONGLONG Ptr;
    ULONG Size, Type;
} EVENT_FILTER_DESCRIPTOR, *PEVENT_FILTER_DESCRIPTOR;
typedef void (NTAPI *PETWENABLECALLBACK)(const GUID *source, ULONG control, UCHAR level, ULONGLONG any,
                                      ULONGLONG all, PEVENT_FILTER_DESCRIPTOR filter, PVOID context);

NTKERNELAPI NTSTATUS NTAPI EtwRegister(const GUID *provider, PETWENABLECALLBACK callback, PVOID context,
                                      PREGHANDLE handle);
NTKERNELAPI NTSTATUS NTAPI EtwUnregister(REGHANDLE handle);
NTKERNELAPI BOOLEAN NTAPI EtwEventEnabled(REGHANDLE handle, PCEVENT_DESCRIPTOR descriptor);
NTKERNELAPI BOOLEAN NTAPI EtwProviderEnabled(REGHANDLE handle, UCHAR level, ULONGLONG keyword);
NTKERNELAPI NTSTATUS NTAPI EtwWrite(REGHANDLE handle, PCEVENT_DESCRIPTOR descriptor, const GUID *activity,
                                   ULONG count, PEVENT_DATA_DESCRIPTOR data);
NTKERNELAPI NTSTATUS NTAPI EtwWriteTransfer(REGHANDLE handle, PCEVENT_DESCRIPTOR descriptor, const GUID *activity,
                                           const GUID *related, ULONG count, PEVENT_DATA_DESCRIPTOR data);

typedef union _EX_RUNDOWN_REF {
    ULONG_PTR Count;
    PVOID Ptr;
} EX_RUNDOWN_REF, *PEX_RUNDOWN_REF;
typedef struct _EX_RUNDOWN_REF_CACHE_AWARE EX_RUNDOWN_REF_CACHE_AWARE, *PEX_RUNDOWN_REF_CACHE_AWARE;
NTKERNELAPI void NTAPI ExInitializeRundownProtection(PEX_RUNDOWN_REF ref);
NTKERNELAPI void NTAPI ExReInitializeRundownProtection(PEX_RUNDOWN_REF ref);
NTKERNELAPI BOOLEAN FASTCALL ExAcquireRundownProtectionEx(PEX_RUNDOWN_REF ref, ULONG count);
NTKERNELAPI BOOLEAN FASTCALL ExAcquireRundownProtection(PEX_RUNDOWN_REF ref);
NTKERNELAPI void FASTCALL ExReleaseRundownProtectionEx(PEX_RUNDOWN_REF ref, ULONG count);
NTKERNELAPI void FASTCALL ExReleaseRundownProtection(PEX_RUNDOWN_REF ref);
NTKERNELAPI void FASTCALL ExWaitForRundownProtectionRelease(PEX_RUNDOWN_REF ref);
NTKERNELAPI void FASTCALL ExRundownCompleted(PEX_RUNDOWN_REF ref);
NTKERNELAPI PEX_RUNDOWN_REF_CACHE_AWARE NTAPI ExAllocateCacheAwareRundownProtection(POOL_TYPE pool, ULONG tag);
NTKERNELAPI SIZE_T NTAPI ExSizeOfRundownProtectionCacheAware(void);
NTKERNELAPI void NTAPI ExInitializeRundownProtectionCacheAware(PEX_RUNDOWN_REF_CACHE_AWARE ref, SIZE_T size);
NTKERNELAPI void NTAPI ExFreeCacheAwareRundownProtection(PEX_RUNDOWN_REF_CACHE_AWARE ref);
NTKERNELAPI BOOLEAN FASTCALL ExAcquireRundownProtectionCacheAware(PEX_RUNDOWN_REF_CACHE_AWARE ref);
NTKERNELAPI BOOLEAN FASTCALL ExAcquireRundownProtectionCacheAwareEx(PEX_RUNDOWN_REF_CACHE_AWARE ref, ULONG count);
NTKERNELAPI void FASTCALL ExReleaseRundownProtectionCacheAware(PEX_RUNDOWN_REF_CACHE_AWARE ref);
NTKERNELAPI void FASTCALL ExReleaseRundownProtectionCacheAwareEx(PEX_RUNDOWN_REF_CACHE_AWARE ref, ULONG count);
NTKERNELAPI void FASTCALL ExWaitForRundownProtectionReleaseCacheAware(PEX_RUNDOWN_REF_CACHE_AWARE ref);
NTKERNELAPI void FASTCALL ExRundownCompletedCacheAware(PEX_RUNDOWN_REF_CACHE_AWARE ref);
NTKERNELAPI void FASTCALL ExReInitializeRundownProtectionCacheAware(PEX_RUNDOWN_REF_CACHE_AWARE ref);

NTKERNELAPI void NTAPI ExQueryTimerResolution(PULONG maximum, PULONG minimum, PULONG current);
NTKERNELAPI ULONG NTAPI ExSetTimerResolution(ULONG desired, BOOLEAN set);
NTKERNELAPI PVOID NTAPI ExAllocatePoolWithTag(POOL_TYPE type, SIZE_T size, ULONG tag);
NTKERNELAPI PVOID NTAPI ExAllocatePool(POOL_TYPE type, SIZE_T size);
NTKERNELAPI PVOID NTAPI ExAllocatePoolZero(POOL_TYPE type, SIZE_T size, ULONG tag);
NTKERNELAPI void NTAPI ExFreePoolWithTag(PVOID p, ULONG tag);
NTKERNELAPI void NTAPI ExFreePool(PVOID p);
NTKERNELAPI LARGE_INTEGER NTAPI MmGetPhysicalAddress(PVOID va);
NTKERNELAPI PVOID NTAPI MmAllocateContiguousMemory(SIZE_T size, PHYSICAL_ADDRESS highest);
NTKERNELAPI void NTAPI MmFreeContiguousMemory(PVOID va);
NTKERNELAPI PVOID NTAPI MmGetSystemRoutineAddress(PUNICODE_STRING name);
NTKERNELAPI BOOLEAN NTAPI MmIsAddressValid(PVOID va);
NTKERNELAPI NTSTATUS NTAPI MmMapViewInSystemSpace(PVOID section, PVOID *base, PSIZE_T size);
NTKERNELAPI NTSTATUS NTAPI MmUnmapViewInSystemSpace(PVOID base);
NTKERNELAPI NTSTATUS NTAPI MmCopyVirtualMemory(PEPROCESS from_process, PVOID from, PEPROCESS to_process, PVOID to,
                                               SIZE_T size, KPROCESSOR_MODE mode, PSIZE_T copied);
NTKERNELAPI void NTAPI ProbeForRead(const volatile void *address, SIZE_T length, ULONG alignment);
NTKERNELAPI void NTAPI ProbeForWrite(volatile void *address, SIZE_T length, ULONG alignment);

NTKERNELAPI NTSTATUS NTAPI PsCreateSystemThread(PHANDLE handle, ULONG access, POBJECT_ATTRIBUTES attributes,
                                                HANDLE process, PCLIENT_ID client, PKSTART_ROUTINE routine,
                                                PVOID context);
NTKERNELAPI NTSTATUS NTAPI PsTerminateSystemThread(NTSTATUS status);
NTKERNELAPI NTSTATUS NTAPI PsAcquireProcessExitSynchronization(PEPROCESS process);
NTKERNELAPI void NTAPI PsReleaseProcessExitSynchronization(PEPROCESS process);
NTKERNELAPI NTSTATUS NTAPI PsAssignProcessToJobObject(PVOID job, PEPROCESS process, ULONG flags);
NTKERNELAPI ULONG NTAPI PsGetJobSessionId(PVOID job);
NTKERNELAPI PVOID NTAPI PsGetJobProperty(PVOID job, ULONG_PTR key);
NTKERNELAPI NTSTATUS NTAPI PsSetJobProperty(PVOID job, ULONG_PTR key, PVOID value);
NTKERNELAPI NTSTATUS NTAPI PsLookupProcessByProcessId(HANDLE id, PEPROCESS *process);
NTKERNELAPI NTSTATUS NTAPI PsLookupThreadByThreadId(HANDLE id, PETHREAD *thread);
NTKERNELAPI HANDLE NTAPI PsGetProcessId(PEPROCESS process);
NTKERNELAPI HANDLE NTAPI PsGetThreadId(PETHREAD thread);
NTKERNELAPI HANDLE NTAPI PsGetThreadProcessId(PETHREAD thread);
NTKERNELAPI PEPROCESS NTAPI PsGetThreadProcess(PETHREAD thread);
NTKERNELAPI PVOID NTAPI PsGetProcessWin32Process(PEPROCESS process);
NTKERNELAPI NTSTATUS NTAPI PsSetProcessWin32Process(PEPROCESS process, PVOID win32, PVOID old_win32);
NTKERNELAPI PVOID NTAPI PsGetThreadWin32Thread(PETHREAD thread);
NTKERNELAPI PVOID NTAPI PsGetCurrentThreadWin32Thread(void);
NTKERNELAPI PVOID NTAPI PsSetThreadWin32Thread(PETHREAD thread, PVOID win32, PVOID old_win32);
NTKERNELAPI PVOID NTAPI PsGetProcessPeb(PEPROCESS process);
NTKERNELAPI PVOID NTAPI PsGetThreadTeb(PETHREAD thread);
NTKERNELAPI PVOID NTAPI PsGetCurrentThreadTeb(void);
extern NTKERNELAPI PEPROCESS PsInitialSystemProcess;
NTKERNELAPI BOOLEAN NTAPI PsIsThreadTerminating(PETHREAD thread);
NTKERNELAPI NTSTATUS NTAPI PsGetProcessExitStatus(PEPROCESS process);

typedef void(NTAPI *PCREATE_PROCESS_NOTIFY_ROUTINE)(HANDLE parent, HANDLE process, BOOLEAN create);
typedef void(NTAPI *PCREATE_THREAD_NOTIFY_ROUTINE)(HANDLE process, HANDLE thread, BOOLEAN create);
NTKERNELAPI NTSTATUS NTAPI PsSetCreateProcessNotifyRoutine(PCREATE_PROCESS_NOTIFY_ROUTINE routine, BOOLEAN remove);
NTKERNELAPI NTSTATUS NTAPI PsSetCreateThreadNotifyRoutine(PCREATE_THREAD_NOTIFY_ROUTINE routine);

typedef struct _OBJECT_TYPE *POBJECT_TYPE;
/* the exported variables hold the types, as windows' do: drivers built with the WDK reach them through a constant import. */
extern NTKERNELAPI POBJECT_TYPE PsProcessType;
extern NTKERNELAPI POBJECT_TYPE PsThreadType;
extern NTKERNELAPI POBJECT_TYPE ExEventObjectType;
extern NTKERNELAPI POBJECT_TYPE ExSemaphoreObjectType;
extern NTKERNELAPI POBJECT_TYPE IoFileObjectType;
extern NTKERNELAPI POBJECT_TYPE *MmSectionObjectType;

NTKERNELAPI NTSTATUS NTAPI ObReferenceObjectByHandle(HANDLE handle, ACCESS_MASK access, POBJECT_TYPE type,
                                                     KPROCESSOR_MODE mode, PVOID *object, PVOID info);
NTKERNELAPI NTSTATUS NTAPI ObReferenceObjectByHandleWithTag(HANDLE handle, ACCESS_MASK access, POBJECT_TYPE type,
                                                           KPROCESSOR_MODE mode, ULONG tag, PVOID *object, PVOID info);
NTKERNELAPI BOOLEAN NTAPI ObReferenceObjectSafe(PVOID object);
NTKERNELAPI NTSTATUS NTAPI ObReferenceObjectByPointer(PVOID object, ACCESS_MASK access, POBJECT_TYPE type,
                                                      KPROCESSOR_MODE mode);
NTKERNELAPI LONG_PTR FASTCALL ObfReferenceObject(PVOID object);
NTKERNELAPI LONG_PTR FASTCALL ObfDereferenceObject(PVOID object);
#define ObReferenceObject(o) ObfReferenceObject(o)
#define ObDereferenceObject(o) ObfDereferenceObject(o)
NTKERNELAPI void NTAPI ObDereferenceObjectDeferDelete(PVOID object);

/* mime's object manager, for drivers that define object types of their own. */
typedef struct _OBJECT_TYPE_INITIALIZER {
    ULONG PoolType;
    ACCESS_MASK ValidAccessMask;
    ULONG DefaultObjectSize;
    BOOLEAN Waitable; /* the object starts with a DISPATCHER_HEADER */
    void (*CloseProcedure)(PEPROCESS process, PVOID object, ULONG handle_count);
    void (*DeleteProcedure)(PVOID object);
    NTSTATUS (*ParseProcedure)(PVOID object, PVOID type, ULONG attributes, PUNICODE_STRING complete_name,
                               PUNICODE_STRING remaining, PVOID context, PVOID *found);
    PVOID (*WaitObject)(PVOID object); /* dispatcher object to wait on, if not the body itself */
    /* generic rights as read, write, execute and all. objects of a type that sets the last get a security descriptor. */
    ULONG GenericMapping[4];
    /*
     * for objects whose descriptor lives in their file system or the registry: get the whole descriptor as a
     * referenced blob, NULL for none, and store a new one. the blob is mime's SD_BLOB from ntos.h.
     */
    NTSTATUS (*GetSecurity)(PVOID object, PVOID *blob);
    NTSTATUS (*PutSecurity)(PVOID object, PVOID blob);
    /* the rights a new handle actually gets after adding those the type implies, NULL for none. */
    ACCESS_MASK (*ImplyAccess)(ACCESS_MASK granted);
} OBJECT_TYPE_INITIALIZER;

static inline void ObSetGenericMapping(OBJECT_TYPE_INITIALIZER *init, ULONG read, ULONG write, ULONG execute, ULONG all)
{
    init->GenericMapping[0] = read;
    init->GenericMapping[1] = write;
    init->GenericMapping[2] = execute;
    init->GenericMapping[3] = all;
}

NTKERNELAPI POBJECT_TYPE ObCreateObjectType(PCWSTR name, const OBJECT_TYPE_INITIALIZER *init);
NTKERNELAPI NTSTATUS ObCreateObject(POBJECT_TYPE type, POBJECT_ATTRIBUTES attributes, KPROCESSOR_MODE mode, ULONG body_size,
                        PVOID *object);
NTKERNELAPI NTSTATUS ObInsertObject(PVOID object, ACCESS_MASK access, ULONG attributes, PHANDLE handle);
NTKERNELAPI NTSTATUS ObInsertObjectNamed(PVOID object, POBJECT_ATTRIBUTES attributes, ACCESS_MASK access, KPROCESSOR_MODE mode,
                             PHANDLE handle);
NTKERNELAPI NTSTATUS ObReferenceHandle(HANDLE handle, POBJECT_TYPE type, KPROCESSOR_MODE mode, PVOID *object,
                           ACCESS_MASK *granted);
/* mime: fails with STATUS_ACCESS_DENIED when the handle of a user mode caller lacks a right. */
NTKERNELAPI NTSTATUS ObReferenceHandleAccess(HANDLE handle, ACCESS_MASK desired, POBJECT_TYPE type, KPROCESSOR_MODE mode,
                                             PVOID *object, PCSTR service);
NTKERNELAPI ACCESS_MASK ObHandleRights(PVOID object, ACCESS_MASK granted);
NTKERNELAPI BOOLEAN ObHandleAllows(PVOID object, ACCESS_MASK granted, ACCESS_MASK desired, KPROCESSOR_MODE mode, PCSTR service);
#define ObReferenceHandleFor(handle, desired, type, mode, object) \
    ObReferenceHandleAccess(handle, desired, type, mode, (PVOID *)(object), __func__)
#define ObHandleGrants(object, granted, desired, mode) ObHandleAllows(object, granted, desired, mode, __func__)
NTKERNELAPI NTSTATUS NTAPI ObOpenObjectByName(POBJECT_ATTRIBUTES attributes, POBJECT_TYPE type, KPROCESSOR_MODE mode,
                                              PVOID access_state, ACCESS_MASK access, PVOID parse_context, PHANDLE handle);
/* mime: sets the descriptor of a window station or desktop that everyone at the console works at. */
NTKERNELAPI NTSTATUS ObSetInteractiveSecurity(PVOID object, BOOLEAN everyone);
NTKERNELAPI NTSTATUS ObCheckOpenAccess(PVOID object, ACCESS_MASK desired, KPROCESSOR_MODE mode, ACCESS_MASK *granted);
NTKERNELAPI NTSTATUS ObAssignSecurity(PVOID object, const OBJECT_ATTRIBUTES *attributes, PVOID parent, KPROCESSOR_MODE mode);
NTKERNELAPI NTSTATUS ObReplaceSecurity(PVOID object, const OBJECT_ATTRIBUTES *attributes, KPROCESSOR_MODE mode);
NTKERNELAPI NTSTATUS ObCaptureObjectAttributes(POBJECT_ATTRIBUTES user, POBJECT_ATTRIBUTES copy, PUNICODE_STRING name);
NTKERNELAPI NTSTATUS ObStoreHandle(PHANDLE user_handle, HANDLE handle);
NTKERNELAPI POBJECT_TYPE ObGetObjectType(PVOID object);
NTKERNELAPI NTSTATUS NTAPI ObQueryNameString(PVOID object, POBJECT_NAME_INFORMATION info, ULONG length, PULONG returned);

NTKERNELAPI NTSTATUS NTAPI ObOpenObjectByPointer(PVOID object, ULONG attributes, PVOID access_state,
                                                 ACCESS_MASK access, POBJECT_TYPE type, KPROCESSOR_MODE mode,
                                                 PHANDLE handle);
NTKERNELAPI NTSTATUS NTAPI ObReferenceObjectByName(PUNICODE_STRING name, ULONG attributes, PVOID access_state,
                                                   ACCESS_MASK access, POBJECT_TYPE type, KPROCESSOR_MODE mode,
                                                   PVOID parse_context, PVOID *object);

NTKERNELAPI NTSTATUS NTAPI IoCreateDevice(PDRIVER_OBJECT driver, ULONG extension_size, PUNICODE_STRING name,
                                          ULONG type, ULONG characteristics, BOOLEAN exclusive,
                                          PDEVICE_OBJECT *device);
NTKERNELAPI void NTAPI IoDeleteDevice(PDEVICE_OBJECT device);
NTKERNELAPI NTSTATUS NTAPI IoOpenDeviceRegistryKey(PDEVICE_OBJECT device, ULONG type, ACCESS_MASK access, PHANDLE key);
NTKERNELAPI NTSTATUS NTAPI IoGetDeviceProperty(PDEVICE_OBJECT device, DEVICE_REGISTRY_PROPERTY property, ULONG length,
                                              PVOID buffer, PULONG result);
NTKERNELAPI NTSTATUS NTAPI IoCreateSymbolicLink(PUNICODE_STRING link, PUNICODE_STRING target);
NTKERNELAPI NTSTATUS NTAPI IoDeleteSymbolicLink(PUNICODE_STRING link);
NTKERNELAPI NTSTATUS FASTCALL IofCallDriver(PDEVICE_OBJECT device, PIRP irp);
NTKERNELAPI void FASTCALL IofCompleteRequest(PIRP irp, CCHAR boost);
#define IoCallDriver(d, i) IofCallDriver(d, i)
#define IoCompleteRequest(i, b) IofCompleteRequest(i, b)
NTKERNELAPI PIRP NTAPI IoAllocateIrp(CCHAR stack_size, BOOLEAN charge_quota);
NTKERNELAPI PEPROCESS NTAPI IoGetRequestorProcess(PIRP irp);
NTKERNELAPI ULONG NTAPI IoGetRequestorProcessId(PIRP irp);
NTKERNELAPI NTSTATUS NTAPI IoGetRequestorSessionId(PIRP irp, PULONG session_id);
NTKERNELAPI BOOLEAN NTAPI IoIs32bitProcess(PIRP irp);
NTKERNELAPI void NTAPI CcFlushCache(PSECTION_OBJECT_POINTERS pointers, PLARGE_INTEGER offset, ULONG length,
                                    PIO_STATUS_BLOCK iosb);
NTKERNELAPI void NTAPI IoFreeIrp(PIRP irp);
NTKERNELAPI PIRP NTAPI IoMakeAssociatedIrp(PIRP master, CCHAR stack_size);
NTKERNELAPI PIRP NTAPI IoBuildAsynchronousFsdRequest(ULONG major, PDEVICE_OBJECT device, PVOID buffer, ULONG length,
                                                     PLARGE_INTEGER offset, PIO_STATUS_BLOCK iosb);
NTKERNELAPI PIRP NTAPI IoBuildSynchronousFsdRequest(ULONG major, PDEVICE_OBJECT device, PVOID buffer, ULONG length,
                                                    PLARGE_INTEGER offset, PKEVENT event, PIO_STATUS_BLOCK iosb);
NTKERNELAPI PIRP NTAPI IoBuildDeviceIoControlRequest(ULONG code, PDEVICE_OBJECT device, PVOID input, ULONG in_len,
                                                     PVOID output, ULONG out_len, BOOLEAN internal, PKEVENT event,
                                                     PIO_STATUS_BLOCK iosb);
NTKERNELAPI PDEVICE_OBJECT NTAPI IoGetRelatedDeviceObject(PFILE_OBJECT file);
typedef void(NTAPI *PREQUEST_POWER_COMPLETE)(PDEVICE_OBJECT, UCHAR, POWER_STATE, PVOID, PIO_STATUS_BLOCK);
NTKERNELAPI NTSTATUS NTAPI PoRequestPowerIrp(PDEVICE_OBJECT device, UCHAR minor, POWER_STATE state,
                                             PREQUEST_POWER_COMPLETE complete, PVOID context, PIRP *out);
NTKERNELAPI NTSTATUS NTAPI PoCallDriver(PDEVICE_OBJECT device, PIRP irp);
NTKERNELAPI PDEVICE_OBJECT NTAPI IoGetAttachedDeviceReference(PDEVICE_OBJECT device);
NTKERNELAPI PDEVICE_OBJECT NTAPI IoGetAttachedDevice(PDEVICE_OBJECT device);
NTKERNELAPI PDEVICE_OBJECT NTAPI IoAttachDeviceToDeviceStack(PDEVICE_OBJECT source, PDEVICE_OBJECT target);
NTKERNELAPI void NTAPI IoDetachDevice(PDEVICE_OBJECT target);
NTKERNELAPI NTSTATUS NTAPI IoGetDeviceObjectPointer(PUNICODE_STRING name, ACCESS_MASK access, PFILE_OBJECT *file,
                                                    PDEVICE_OBJECT *device);
NTKERNELAPI PMDL NTAPI IoAllocateMdl(PVOID va, ULONG length, BOOLEAN secondary, BOOLEAN charge, PIRP irp);
typedef enum _MEMORY_CACHING_TYPE { MmNonCached, MmCached, MmWriteCombined } MEMORY_CACHING_TYPE;
typedef enum _LOCK_OPERATION { IoReadAccess, IoWriteAccess, IoModifyAccess } LOCK_OPERATION;
extern NTKERNELAPI const ULONG_PTR MmUserProbeAddress;
NTKERNELAPI void NTAPI MmBuildMdlForNonPagedPool(PMDL mdl);
NTKERNELAPI void NTAPI MmProbeAndLockPages(PMDL mdl, KPROCESSOR_MODE mode, LOCK_OPERATION operation);
NTKERNELAPI void NTAPI MmUnlockPages(PMDL mdl);
NTKERNELAPI PVOID NTAPI MmMapLockedPagesSpecifyCache(PMDL mdl, KPROCESSOR_MODE mode, MEMORY_CACHING_TYPE cache,
                                                     PVOID address, ULONG bugcheck, ULONG priority);
NTKERNELAPI PVOID NTAPI MmMapLockedPages(PMDL mdl, KPROCESSOR_MODE mode);
NTKERNELAPI void NTAPI MmUnmapLockedPages(PVOID base, PMDL mdl);
NTKERNELAPI NTSTATUS NTAPI MmProtectMdlSystemAddress(PMDL mdl, ULONG protect);
NTKERNELAPI SIZE_T NTAPI MmSizeOfMdl(PVOID base, SIZE_T length);
NTKERNELAPI PMDL NTAPI MmCreateMdl(PMDL mdl, PVOID base, SIZE_T length);
NTKERNELAPI DECLSPEC_NORETURN void NTAPI ExRaiseStatus(NTSTATUS status);
NTKERNELAPI void NTAPI IoFreeMdl(PMDL mdl);
NTKERNELAPI NTSTATUS NTAPI IoCreateFile(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes,
                                        PIO_STATUS_BLOCK iosb, PLARGE_INTEGER allocation, ULONG file_attributes,
                                        ULONG share, ULONG disposition, ULONG options, PVOID ea, ULONG ea_length,
                                        ULONG create_file_type, PVOID parameters, ULONG flags);

/* zw routines callable from kernel mode drivers. */
NTKERNELAPI NTSTATUS NTAPI ZwClose(HANDLE handle);
NTKERNELAPI NTSTATUS NTAPI ZwCreateKey(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes, ULONG index,
                                       PUNICODE_STRING klass, ULONG options, PULONG disposition);
NTKERNELAPI NTSTATUS NTAPI ZwOpenKey(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes);
NTKERNELAPI NTSTATUS NTAPI ZwQueryValueKey(HANDLE key, PUNICODE_STRING name, ULONG klass, PVOID info, ULONG length,
                                        PULONG returned);
NTKERNELAPI NTSTATUS NTAPI ZwQueryDirectoryFile(HANDLE handle, HANDLE event, PIO_APC_ROUTINE apc, PVOID apc_context,
                                                PIO_STATUS_BLOCK iosb, PVOID info, ULONG length,
                                                FILE_INFORMATION_CLASS klass, BOOLEAN single, PUNICODE_STRING pattern,
                                                BOOLEAN restart);
NTKERNELAPI NTSTATUS NTAPI ZwCreateFile(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes,
                                        PIO_STATUS_BLOCK iosb, PLARGE_INTEGER allocation, ULONG file_attributes,
                                        ULONG share, ULONG disposition, ULONG options, PVOID ea, ULONG ea_length);
NTKERNELAPI NTSTATUS NTAPI ZwOpenFile(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes,
                                      PIO_STATUS_BLOCK iosb, ULONG share, ULONG options);
NTKERNELAPI NTSTATUS NTAPI ZwDeviceIoControlFile(HANDLE handle, HANDLE event, PIO_APC_ROUTINE apc, PVOID apc_context,
                                                 PIO_STATUS_BLOCK iosb, ULONG code, PVOID input, ULONG in_length,
                                                 PVOID output, ULONG out_length);

/* what a keyboard tells of itself, as ntddkbd.h has it. */
#define IOCTL_KEYBOARD_QUERY_ATTRIBUTES 0x000B0000
typedef struct _KEYBOARD_ID {
    UCHAR Type;
    UCHAR Subtype;
} KEYBOARD_ID, *PKEYBOARD_ID;
typedef struct _KEYBOARD_TYPEMATIC_PARAMETERS {
    USHORT UnitId;
    USHORT Rate;
    USHORT Delay;
} KEYBOARD_TYPEMATIC_PARAMETERS, *PKEYBOARD_TYPEMATIC_PARAMETERS;
typedef struct _KEYBOARD_ATTRIBUTES {
    KEYBOARD_ID KeyboardIdentifier;
    USHORT KeyboardMode;
    USHORT NumberOfFunctionKeys;
    USHORT NumberOfIndicators;
    USHORT NumberOfKeysTotal;
    ULONG InputDataQueueLength;
    KEYBOARD_TYPEMATIC_PARAMETERS KeyRepeatMinimum;
    KEYBOARD_TYPEMATIC_PARAMETERS KeyRepeatMaximum;
} KEYBOARD_ATTRIBUTES, *PKEYBOARD_ATTRIBUTES;
NTKERNELAPI NTSTATUS NTAPI ZwReadFile(HANDLE handle, HANDLE event, PIO_APC_ROUTINE apc, PVOID apc_context,
                                      PIO_STATUS_BLOCK iosb, PVOID buffer, ULONG length, PLARGE_INTEGER offset,
                                      PULONG key);
NTKERNELAPI NTSTATUS NTAPI ZwWriteFile(HANDLE handle, HANDLE event, PIO_APC_ROUTINE apc, PVOID apc_context,
                                       PIO_STATUS_BLOCK iosb, PVOID buffer, ULONG length, PLARGE_INTEGER offset,
                                       PULONG key);
NTKERNELAPI NTSTATUS NTAPI ZwQueryInformationFile(HANDLE handle, PIO_STATUS_BLOCK iosb, PVOID info, ULONG length,
                                                  FILE_INFORMATION_CLASS klass);
NTKERNELAPI NTSTATUS NTAPI ZwCreateSection(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes,
                                           PLARGE_INTEGER size, ULONG protect, ULONG allocation, HANDLE file);
NTKERNELAPI NTSTATUS NTAPI ZwMapViewOfSection(HANDLE section, HANDLE process, PVOID *base, ULONG_PTR zero_bits,
                                              SIZE_T commit, PLARGE_INTEGER offset, PSIZE_T view_size,
                                              SECTION_INHERIT inherit, ULONG allocation, ULONG protect);
NTKERNELAPI NTSTATUS NTAPI ZwUnmapViewOfSection(HANDLE process, PVOID base);
NTKERNELAPI NTSTATUS NTAPI ZwAllocateVirtualMemory(HANDLE process, PVOID *base, ULONG_PTR zero_bits,
                                                   PSIZE_T size, ULONG type, ULONG protect);
NTKERNELAPI NTSTATUS NTAPI ZwFreeVirtualMemory(HANDLE process, PVOID *base, PSIZE_T size, ULONG type);
NTKERNELAPI NTSTATUS NTAPI ZwWaitForSingleObject(HANDLE handle, BOOLEAN alertable, PLARGE_INTEGER timeout);
NTKERNELAPI NTSTATUS NTAPI ZwCreateEvent(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes,
                                         EVENT_TYPE type, BOOLEAN state);
NTKERNELAPI NTSTATUS NTAPI ZwSetEvent(HANDLE handle, PLONG previous);
NTKERNELAPI NTSTATUS NTAPI ZwQuerySystemInformation(SYSTEM_INFORMATION_CLASS klass, PVOID info, ULONG length,
                                                    PULONG returned);

/*
 * mime paravirtual hardware access for drivers, the mime HAL. win32k uses it to talk to the host display and input
 * devices.
 */
NTKERNELAPI ULONG64 NTAPI HalMimeHypercall(ULONG64 nr, ULONG64 a1, ULONG64 a2, ULONG64 a3, ULONG64 a4,
                                           ULONG64 a5, ULONG64 a6, PULONG64 value);
/* same, but without holding the kernel lock, for slow host calls that need nothing from the kernel. */
NTKERNELAPI ULONG64 NTAPI HalMimeHypercallUnlocked(ULONG64 nr, ULONG64 a1, ULONG64 a2, ULONG64 a3, ULONG64 a4,
                                                   ULONG64 a5, ULONG64 a6, PULONG64 value);
NTKERNELAPI PKEVENT NTAPI HalMimeGetInputEvent(void);
/* game controllers from host input events, as hid and xusb devices, in io/hid.c. */
struct MimeInputEvent;
NTKERNELAPI void NTAPI MimePadEvent(const struct MimeInputEvent *ev);
/* a controller's hid collection for raw input: its interface path, preparsed data and current report. */
typedef struct MIME_PAD_HID {
    WCHAR Path[128];
    const UCHAR *Preparsed;
    ULONG PreparsedLength;
    USHORT VendorId, ProductId, Version, UsagePage, Usage;
    UCHAR Report[15];
} MIME_PAD_HID;
NTKERNELAPI BOOLEAN NTAPI MimePadHidInfo(ULONG host, MIME_PAD_HID *info);
/* host cameras: arrivals, removals and stream frames, in io/camera.c. */
NTKERNELAPI void NTAPI MimeCameraEvent(const struct MimeInputEvent *ev);
NTKERNELAPI PKEVENT NTAPI HalMimeGetGpuEvent(void);
/* copies that treat the pointer as user memory and survive faults, for drivers. */
NTKERNELAPI NTSTATUS NTAPI MimeCopyFromUser(void *dst, const void *user_src, SIZE_T length);
/* the global atom of a string in the table of the calling process, 0 when there is none. */
NTKERNELAPI USHORT NTAPI MimeFindGlobalAtom(PCWSTR name);
NTKERNELAPI USHORT NTAPI MimeAddGlobalAtom(PCWSTR name);
NTKERNELAPI BOOLEAN NTAPI MimeMapReadOnlyFile(HANDLE handle, const void **data, SIZE_T *size, PVOID *ref);
NTKERNELAPI void NTAPI MimeUnmapReadOnlyFile(PVOID ref);
NTKERNELAPI NTSTATUS NTAPI MimeCopyToUser(void *user_dst, const void *src, SIZE_T length);
NTKERNELAPI const void *NTAPI HalMimeGetBootInfo(void);
NTKERNELAPI PVOID NTAPI MmAllocateContiguousPages(SIZE_T bytes);
/* the same, cleared with the kernel lock let go: the caller relies on nothing only the kernel lock guards. */
NTKERNELAPI PVOID NTAPI MmAllocateContiguousPagesUnlocked(SIZE_T bytes);
NTKERNELAPI void NTAPI MmFreeContiguousPages(PVOID va, SIZE_T bytes);
NTKERNELAPI NTSTATUS NTAPI MmCreateSharedSection(SIZE_T size, PVOID *kernel_base, PVOID *section);
NTKERNELAPI NTSTATUS NTAPI MmMapWritableSection(PVOID section, PEPROCESS process, PVOID *base,
                                                 ULONG64 offset, SIZE_T *size);
NTKERNELAPI NTSTATUS NTAPI MmMapSharedSectionUser(PVOID section, PEPROCESS process, PVOID *user_base,
                                                  BOOLEAN writable);
NTKERNELAPI void NTAPI MmSetProcessCallbackTable(PEPROCESS process, PVOID table);
/* a section over physical pages the caller owns and frees once the section is gone. */
NTKERNELAPI NTSTATUS NTAPI MmCreatePhysicalSection(ULONG64 pa, SIZE_T size, PVOID *section);


/* the window manager's part of a shutdown: what it is told and what it answers for a process. */
typedef struct _MX_SHUTDOWN_CONTEXT {
    ULONG Flags;         /* EWX_* of the request */
    ULONG HungTimeout;   /* milliseconds a thread has to answer, HungAppTimeout */
    ULONG KillTimeout;   /* WaitToKillAppTimeout */
    ULONG QuickTimeout;  /* the shortened wait of EWX_QUICKRESOLVE */
    BOOLEAN AutoEndTasks;
    BOOLEAN AllowBlocking; /* a window that blocks the shutdown with a reason is waited for */
    PKEVENT Cancel;      /* set when the shutdown is aborted */
    PKEVENT Expire;      /* set when the time of the whole shutdown is over */
    ULONG64 Deadline;    /* milliseconds of interrupt time, 0 for none */
} MX_SHUTDOWN_CONTEXT;

enum {
    MX_SHUTDOWN_PROCESS_DONE = 1,   /* its windows were told, the process is to be ended */
    MX_SHUTDOWN_PROCESS_PASS = 2,   /* nothing for the window manager, the console routine is next */
    MX_SHUTDOWN_PROCESS_CANCEL = 3, /* a window refused, the shutdown stops */
};

typedef struct _WIN32_CALLOUTS {
    NTSTATUS(NTAPI *ProcessCallout)(PEPROCESS process, BOOLEAN initialize);
    NTSTATUS(NTAPI *ThreadCallout)(PETHREAD thread, BOOLEAN initialize);
    ULONG(NTAPI *ShutdownProcess)(PEPROCESS process, const MX_SHUTDOWN_CONTEXT *context);
    void(NTAPI *TimeChange)(void); /* the offset of the clock changed with daylight time: windows hear WM_TIMECHANGE */
    /*
     * a service answered from what the calling thread alone writes, without any lock and with interrupts off. FALSE
     * leaves the call to the service itself.
     */
    BOOLEAN(NTAPI *FastService)(ULONG number, ULONG64 argument, ULONG64 *result);
} WIN32_CALLOUTS;
NTKERNELAPI void NTAPI PsEstablishWin32Callouts(WIN32_CALLOUTS *callouts);

/* the shutdown machinery of ps/shutdown.c, started by win32k for ExitWindowsEx. */
NTKERNELAPI NTSTATUS NTAPI MimeShutdownStart(ULONG flags, ULONG reason, ULONG delay_seconds, ULONG control,
                                             ULONG limit_ms, BOOLEAN strict, BOOLEAN wait);
NTKERNELAPI NTSTATUS NTAPI MimeShutdownAbort(void);
NTKERNELAPI BOOLEAN NTAPI MimeCurrentHasPrivilege(ULONG privilege);
NTKERNELAPI ULONG NTAPI MimeProcessShutdownFlags(PEPROCESS process);
NTKERNELAPI ULONG NTAPI MimeProcessUiLimits(PEPROCESS process);
NTKERNELAPI BOOLEAN NTAPI MimeProcessMayUseUserHandles(PEPROCESS user, PEPROCESS owner);
NTKERNELAPI ULONG NTAPI SeThreadIntegrityRid(void);
#ifndef SECURITY_MANDATORY_HIGH_RID
#define SECURITY_MANDATORY_HIGH_RID 0x00003000u
#endif

#endif
