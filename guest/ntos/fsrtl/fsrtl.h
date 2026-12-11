#ifndef MIME_FSRTL_H
#define MIME_FSRTL_H

#include "../ntos.h"

/* the structures of the file system run time library and the cache manager that drivers embed, in windows' layout. */
#define FSRTL_COMMON_FCB_HEADER_LAYOUT                                                                                 \
    CSHORT NodeTypeCode;                                                                                               \
    CSHORT NodeByteSize;                                                                                               \
    UCHAR Flags;                                                                                                       \
    UCHAR IsFastIoPossible;                                                                                            \
    UCHAR Flags2;                                                                                                      \
    UCHAR Reserved : 4;                                                                                                \
    UCHAR Version : 4;                                                                                                 \
    PERESOURCE Resource;                                                                                               \
    PERESOURCE PagingIoResource;                                                                                       \
    LARGE_INTEGER AllocationSize;                                                                                      \
    LARGE_INTEGER FileSize;                                                                                            \
    LARGE_INTEGER ValidDataLength;

typedef struct _FSRTL_COMMON_FCB_HEADER {
    FSRTL_COMMON_FCB_HEADER_LAYOUT
} FSRTL_COMMON_FCB_HEADER, *PFSRTL_COMMON_FCB_HEADER;
MIME_STATIC_ASSERT(sizeof(FSRTL_COMMON_FCB_HEADER) == 0x30, "FSRTL_COMMON_FCB_HEADER");

struct _FSRTL_PER_STREAM_CONTEXT;

/* the common header's fields come first, so that a pointer to either reads them the same. */
typedef struct _FSRTL_ADVANCED_FCB_HEADER {
    FSRTL_COMMON_FCB_HEADER_LAYOUT
    PFAST_MUTEX FastMutex;
    LIST_ENTRY FilterContexts;
    EX_PUSH_LOCK PushLock;           /* FSRTL_FCB_HEADER_V1 */
    PVOID *FileContextSupportPointer; /* FSRTL_FCB_HEADER_V1 */
    union {                          /* FSRTL_FCB_HEADER_V2 */
        PVOID Oplock;
        PVOID ReservedForRemote;
    };
    PVOID AePushLock;                /* FSRTL_FCB_HEADER_V3 */
    ULONG BypassIoOpenCount;         /* FSRTL_FCB_HEADER_V4 */
    struct _FSRTL_PER_STREAM_CONTEXT *ReservedContext;
} FSRTL_ADVANCED_FCB_HEADER, *PFSRTL_ADVANCED_FCB_HEADER;
MIME_FIELD_AT(FSRTL_ADVANCED_FCB_HEADER, FilterContexts, 0x38);
MIME_FIELD_AT(FSRTL_ADVANCED_FCB_HEADER, Oplock, 0x58);
MIME_STATIC_ASSERT(sizeof(FSRTL_ADVANCED_FCB_HEADER) == 0x78, "FSRTL_ADVANCED_FCB_HEADER");

#define FSRTL_FCB_HEADER_V0 0x00
#define FSRTL_FCB_HEADER_V1 0x01
#define FSRTL_FCB_HEADER_V2 0x02
#define FSRTL_FCB_HEADER_V3 0x03
#define FSRTL_FCB_HEADER_V4 0x04

#define FSRTL_FLAG_FILE_MODIFIED 0x01
#define FSRTL_FLAG_FILE_LENGTH_CHANGED 0x02
#define FSRTL_FLAG_LIMIT_MODIFIED_PAGES 0x04
#define FSRTL_FLAG_ACQUIRE_MAIN_RSRC_EX 0x08
#define FSRTL_FLAG_ACQUIRE_MAIN_RSRC_SH 0x10
#define FSRTL_FLAG_USER_MAPPED_FILE 0x20
#define FSRTL_FLAG_ADVANCED_HEADER 0x40
#define FSRTL_FLAG_EOF_ADVANCE_ACTIVE 0x80

#define FSRTL_FLAG2_DO_MODIFIED_WRITE 0x01
#define FSRTL_FLAG2_SUPPORTS_FILTER_CONTEXTS 0x02
#define FSRTL_FLAG2_PURGE_WHEN_MAPPED 0x04
#define FSRTL_FLAG2_IS_PAGING_FILE 0x08

#define FSRTL_FSP_TOP_LEVEL_IRP 0x01
#define FSRTL_CACHE_TOP_LEVEL_IRP 0x02
#define FSRTL_MOD_WRITE_TOP_LEVEL_IRP 0x03
#define FSRTL_FAST_IO_TOP_LEVEL_IRP 0x04
#define FSRTL_NETWORK1_TOP_LEVEL_IRP 0x05
#define FSRTL_NETWORK2_TOP_LEVEL_IRP 0x06
#define FSRTL_MAX_TOP_LEVEL_IRP_FLAG 0xFFFF

typedef enum _FAST_IO_POSSIBLE { FastIoIsNotPossible, FastIoIsPossible, FastIoIsQuestionable } FAST_IO_POSSIBLE;

typedef void(NTAPI *PFREE_FUNCTION)(PVOID buffer);

typedef struct _FSRTL_PER_STREAM_CONTEXT {
    LIST_ENTRY Links;
    PVOID OwnerId;
    PVOID InstanceId;
    PFREE_FUNCTION FreeCallback;
} FSRTL_PER_STREAM_CONTEXT, *PFSRTL_PER_STREAM_CONTEXT;

typedef struct _FSRTL_PER_FILE_CONTEXT {
    LIST_ENTRY Links;
    PVOID OwnerId;
    PVOID InstanceId;
    PFREE_FUNCTION FreeCallback;
} FSRTL_PER_FILE_CONTEXT, *PFSRTL_PER_FILE_CONTEXT;

typedef struct _FSRTL_PER_FILEOBJECT_CONTEXT {
    LIST_ENTRY Links;
    PVOID OwnerId;
    PVOID InstanceId;
} FSRTL_PER_FILEOBJECT_CONTEXT, *PFSRTL_PER_FILEOBJECT_CONTEXT;

/* mapping control blocks. */
typedef struct _BASE_MCB {
    ULONG MaximumPairCount;
    ULONG PairCount;
    USHORT PoolType;
    USHORT Flags;
    PVOID Mapping;
} BASE_MCB, *PBASE_MCB;
MIME_STATIC_ASSERT(sizeof(BASE_MCB) == 0x18, "BASE_MCB");

typedef struct _LARGE_MCB {
    PKGUARDED_MUTEX GuardedMutex;
    BASE_MCB BaseMcb;
} LARGE_MCB, *PLARGE_MCB;

typedef struct _MCB {
    LARGE_MCB DummyFieldThatSizesThisStructureCorrectly;
} MCB, *PMCB;

#define MCB_FLAG_RAISE_ON_ALLOCATION_FAILURE 1

/* the tunnel cache of short and long names a volume keeps for a while after a delete or a rename. */
typedef struct _TUNNEL {
    FAST_MUTEX Mutex;
    PVOID Cache; /* PRTL_SPLAY_LINKS */
    LIST_ENTRY TimerQueue;
    USHORT NumEntries;
} TUNNEL, *PTUNNEL;
MIME_FIELD_AT(TUNNEL, Cache, 0x38);
MIME_STATIC_ASSERT(sizeof(TUNNEL) == 0x58, "TUNNEL");

/* extra create parameters. */
typedef struct _ECP_LIST {
    ULONG Signature;
    ULONG Flags;
    LIST_ENTRY EcpList;
} ECP_LIST, *PECP_LIST;
MIME_STATIC_ASSERT(sizeof(ECP_LIST) == 0x18, "ECP_LIST");

typedef void(NTAPI *PFSRTL_EXTRA_CREATE_PARAMETER_CLEANUP_CALLBACK)(PVOID context, const GUID *type);

BOOLEAN NTAPI FsRtlDoesNameContainWildCards(PUNICODE_STRING name);

#endif
