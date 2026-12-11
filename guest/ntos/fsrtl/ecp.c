#include "fsrtl.h"

/*
 * extra create parameters: a list of typed blocks a create carries down the stack in Irp->UserBuffer. each block has
 * windows' header in front of the context the caller sees.
 */
#define ECP_LIST_SIGNATURE 0x4C707345 /* 'EspL' */
#define ECP_SIGNATURE 0x48706345      /* 'EcpH' */

#define ECP_LIST_FLAG_ALLOCATED 0x2
#define ECP_LIST_FLAG_LOOKASIDE 0x4
#define ECP_LIST_FLAG_IN_IRP 0x8

#define ECP_FLAG_ALLOCATED 0x02
#define ECP_FLAG_FOUND 0x04
#define ECP_FLAG_ACKNOWLEDGED 0x08
#define ECP_FLAG_FROM_USER 0x10
#define ECP_FLAG_FILTER_MANAGER 0x20
#define ECP_FLAG_NONPAGED 0x40

#define FSRTL_ALLOCATE_ECP_FLAG_CHARGE_QUOTA 0x1
#define FSRTL_ALLOCATE_ECP_FLAG_NONPAGED_POOL 0x2
#define FSRTL_ALLOCATE_ECPLIST_FLAG_CHARGE_QUOTA 0x1
#define FSRTL_ECP_LOOKASIDE_FLAG_NONPAGED_POOL 0x2

typedef struct _ECP_HEADER {
    ULONG Signature;
    ULONG Spare;
    LIST_ENTRY ListEntry;
    GUID EcpType;
    PFSRTL_EXTRA_CREATE_PARAMETER_CLEANUP_CALLBACK CleanupCallback;
    ULONG Flags;
    ULONG Size;
    PVOID ListAllocatedFrom;
    PVOID Filter;
} ECP_HEADER, *PECP_HEADER;
MIME_STATIC_ASSERT(sizeof(ECP_HEADER) == 0x48, "ECP_HEADER");

/* the part of GENERAL_LOOKASIDE a list's owner allocates and frees through. */
typedef struct _FSRTL_LOOKASIDE_VIEW {
    UCHAR ListHead[0x10];
    USHORT Depth;
    USHORT MaximumDepth;
    ULONG TotalAllocates;
    ULONG AllocateMisses;
    ULONG TotalFrees;
    ULONG FreeMisses;
    ULONG Type;
    ULONG Tag;
    ULONG Size;
    PVOID(NTAPI *Allocate)(ULONG type, SIZE_T size, ULONG tag, PVOID lookaside);
    void(NTAPI *Free)(PVOID buffer, PVOID lookaside);
} FSRTL_LOOKASIDE_VIEW;
MIME_FIELD_AT(FSRTL_LOOKASIDE_VIEW, Allocate, 0x30);

static PECP_HEADER header_of(PVOID context)
{
    return (PECP_HEADER)((PUCHAR)context - sizeof(ECP_HEADER));
}

static BOOLEAN same_type(const GUID *a, const GUID *b)
{
    return !memcmp(a, b, sizeof(GUID));
}

/* a lookaside list's own routines, as a miss does: the cached entries stay the list's. */
static PVOID lookaside_allocate(PVOID list)
{
    FSRTL_LOOKASIDE_VIEW *l = list;
    __atomic_fetch_add(&l->TotalAllocates, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&l->AllocateMisses, 1, __ATOMIC_RELAXED);
    return l->Allocate ? l->Allocate(l->Type, l->Size, l->Tag, list)
                       : ExAllocatePoolWithTag((POOL_TYPE)l->Type, l->Size, l->Tag);
}

static void lookaside_free(PVOID list, PVOID buffer)
{
    FSRTL_LOOKASIDE_VIEW *l = list;
    __atomic_fetch_add(&l->TotalFrees, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&l->FreeMisses, 1, __ATOMIC_RELAXED);
    if (l->Free)
        l->Free(buffer, list);
    else
        ExFreePool(buffer);
}

static void initialize_header(PECP_HEADER h, ULONG flags, PFSRTL_EXTRA_CREATE_PARAMETER_CLEANUP_CALLBACK cleanup,
                              ULONG size, const GUID *type, PVOID from)
{
    h->Signature = ECP_SIGNATURE;
    h->Spare = 0;
    h->ListEntry.Flink = h->ListEntry.Blink = nullptr;
    h->EcpType = *type;
    h->CleanupCallback = cleanup;
    h->Flags = flags;
    h->Size = size;
    h->ListAllocatedFrom = from;
    h->Filter = nullptr;
}

NTSTATUS NTAPI FsRtlAllocateExtraCreateParameter(const GUID *type, ULONG size, ULONG flags,
                                                 PFSRTL_EXTRA_CREATE_PARAMETER_CLEANUP_CALLBACK cleanup, ULONG tag,
                                                 PVOID *context)
{
    *context = nullptr;
    if (flags & FSRTL_ALLOCATE_ECP_FLAG_CHARGE_QUOTA)
        return STATUS_NOT_SUPPORTED;
    if (size >= (ULONG)-(LONG)sizeof(ECP_HEADER))
        return STATUS_INTEGER_OVERFLOW;
    BOOLEAN nonpaged = (flags & FSRTL_ALLOCATE_ECP_FLAG_NONPAGED_POOL) != 0;
    POOL_FLAGS pool = (nonpaged ? POOL_FLAG_NON_PAGED : POOL_FLAG_PAGED) |
                      ((flags & FSRTL_ALLOCATE_ECP_FLAG_CHARGE_QUOTA) ? 1 : 0);
    PECP_HEADER h = ExAllocatePool2(pool, size + sizeof(ECP_HEADER), tag);
    if (!h)
        return STATUS_INSUFFICIENT_RESOURCES;
    initialize_header(h, ECP_FLAG_ALLOCATED | (nonpaged ? ECP_FLAG_NONPAGED : 0), cleanup, size + sizeof(ECP_HEADER),
                      type, nullptr);
    *context = h + 1;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI FsRtlAllocateExtraCreateParameterFromLookasideList(const GUID *type, ULONG size, ULONG flags,
                                                                  PFSRTL_EXTRA_CREATE_PARAMETER_CLEANUP_CALLBACK cleanup,
                                                                  PVOID lookaside, PVOID *context)
{
    FSRTL_LOOKASIDE_VIEW *l = lookaside;
    ULONG total = size + sizeof(ECP_HEADER);
    BOOLEAN nonpaged = (flags & FSRTL_ALLOCATE_ECP_FLAG_NONPAGED_POOL) != 0;
    ULONG ecp_flags = ECP_FLAG_ALLOCATED | (nonpaged ? ECP_FLAG_NONPAGED : 0);
    *context = nullptr;
    if (flags & FSRTL_ALLOCATE_ECP_FLAG_CHARGE_QUOTA)
        return STATUS_NOT_SUPPORTED;
    if (total < sizeof(ECP_HEADER))
        return STATUS_INTEGER_OVERFLOW;
    if (total > l->Size) {
        /* too big for the list's blocks: from pool, as a block of its own. */
        POOL_FLAGS pool = (nonpaged ? POOL_FLAG_NON_PAGED : POOL_FLAG_PAGED) |
                          ((flags & FSRTL_ALLOCATE_ECP_FLAG_CHARGE_QUOTA) ? 1 : 0);
        PECP_HEADER h = ExAllocatePool2(pool, total, l->Tag);
        if (!h)
            return STATUS_INSUFFICIENT_RESOURCES;
        initialize_header(h, ecp_flags, cleanup, total, type, nullptr);
        *context = h + 1;
        return STATUS_SUCCESS;
    }
    PECP_HEADER h = lookaside_allocate(lookaside);
    if (!h)
        return STATUS_INSUFFICIENT_RESOURCES;
    initialize_header(h, ecp_flags, cleanup, total, type, lookaside);
    *context = h + 1;
    return STATUS_SUCCESS;
}

void NTAPI FsRtlInitializeExtraCreateParameter(PVOID ecp, ULONG flags,
                                               PFSRTL_EXTRA_CREATE_PARAMETER_CLEANUP_CALLBACK cleanup, ULONG total_size,
                                               const GUID *type, PVOID list_allocated_from)
{
    initialize_header(ecp, flags, cleanup, total_size, type, list_allocated_from);
}

void NTAPI FsRtlFreeExtraCreateParameter(PVOID context)
{
    PECP_HEADER h = header_of(context);
    if (h->CleanupCallback)
        h->CleanupCallback(context, &h->EcpType);
    if (h->ListAllocatedFrom)
        lookaside_free(h->ListAllocatedFrom, h);
    else
        ExFreePool(h);
}

NTSTATUS NTAPI FsRtlAllocateExtraCreateParameterList(ULONG flags, PECP_LIST *list)
{
    *list = nullptr;
    if (flags & FSRTL_ALLOCATE_ECPLIST_FLAG_CHARGE_QUOTA)
        return STATUS_NOT_SUPPORTED;
    POOL_FLAGS pool = POOL_FLAG_PAGED | ((flags & FSRTL_ALLOCATE_ECPLIST_FLAG_CHARGE_QUOTA) ? 1 : 0);
    PECP_LIST l = ExAllocatePool2(pool, sizeof(ECP_LIST), KI_TAG('F', 'S', 'e', 'l'));
    if (!l)
        return STATUS_INSUFFICIENT_RESOURCES;
    InitializeListHead(&l->EcpList);
    l->Flags = ECP_LIST_FLAG_ALLOCATED;
    l->Signature = ECP_LIST_SIGNATURE;
    *list = l;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI FsRtlInitializeExtraCreateParameterList(PECP_LIST list)
{
    if (!list)
        return STATUS_INVALID_PARAMETER;
    InitializeListHead(&list->EcpList);
    list->Flags = 0;
    list->Signature = ECP_LIST_SIGNATURE;
    return STATUS_SUCCESS;
}

void NTAPI FsRtlFreeExtraCreateParameterList(PECP_LIST list)
{
    while (!IsListEmpty(&list->EcpList)) {
        PLIST_ENTRY e = RemoveHeadList(&list->EcpList);
        e->Flink = e->Blink = nullptr;
        FsRtlFreeExtraCreateParameter(CONTAINING_RECORD(e, ECP_HEADER, ListEntry) + 1);
    }
    if (list->Flags & ECP_LIST_FLAG_ALLOCATED)
        ExFreePool(list);
}

NTSTATUS NTAPI FsRtlInsertExtraCreateParameter(PECP_LIST list, PVOID context)
{
    PECP_HEADER h = header_of(context);
    if (h->ListEntry.Flink || h->ListEntry.Blink)
        return STATUS_INVALID_PARAMETER;
    for (PLIST_ENTRY e = list->EcpList.Flink; e != &list->EcpList; e = e->Flink) {
        PECP_HEADER other = CONTAINING_RECORD(e, ECP_HEADER, ListEntry);
        if (same_type(&other->EcpType, &h->EcpType)) {
            other->Flags |= ECP_FLAG_FOUND;
            return STATUS_INVALID_PARAMETER;
        }
    }
    InsertTailList(&list->EcpList, &h->ListEntry);
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI FsRtlFindExtraCreateParameter(PECP_LIST list, const GUID *type, PVOID *context, ULONG *size)
{
    if (context)
        *context = nullptr;
    if (size)
        *size = 0;
    for (PLIST_ENTRY e = list->EcpList.Flink; e != &list->EcpList; e = e->Flink) {
        PECP_HEADER h = CONTAINING_RECORD(e, ECP_HEADER, ListEntry);
        if (!same_type(&h->EcpType, type))
            continue;
        h->Flags |= ECP_FLAG_FOUND;
        if (context)
            *context = h + 1;
        if (size)
            *size = h->Size - sizeof(ECP_HEADER);
        return STATUS_SUCCESS;
    }
    return STATUS_NOT_FOUND;
}

NTSTATUS NTAPI FsRtlRemoveExtraCreateParameter(PECP_LIST list, const GUID *type, PVOID *context, ULONG *size)
{
    *context = nullptr;
    for (PLIST_ENTRY e = list->EcpList.Flink; e != &list->EcpList; e = e->Flink) {
        PECP_HEADER h = CONTAINING_RECORD(e, ECP_HEADER, ListEntry);
        if (!same_type(&h->EcpType, type))
            continue;
        h->Flags |= ECP_FLAG_FOUND;
        RemoveEntryList(e);
        e->Flink = e->Blink = nullptr;
        *context = h + 1;
        if (size)
            *size = h->Size - sizeof(ECP_HEADER);
        return STATUS_SUCCESS;
    }
    return STATUS_NOT_FOUND;
}

NTSTATUS NTAPI FsRtlGetNextExtraCreateParameter(PECP_LIST list, PVOID current, GUID *next_type, PVOID *next_context,
                                                ULONG *next_size)
{
    PLIST_ENTRY e = current ? header_of(current)->ListEntry.Flink : list->EcpList.Flink;
    if (e == &list->EcpList) {
        if (next_context)
            *next_context = nullptr;
        if (next_size)
            *next_size = 0;
        if (next_type)
            memset(next_type, 0, sizeof(*next_type));
        return STATUS_NOT_FOUND;
    }
    PECP_HEADER h = CONTAINING_RECORD(e, ECP_HEADER, ListEntry);
    if (next_context)
        *next_context = h + 1;
    if (next_size)
        *next_size = h->Size - sizeof(ECP_HEADER);
    if (next_type)
        *next_type = h->EcpType;
    return STATUS_SUCCESS;
}

void NTAPI FsRtlAcknowledgeEcp(PVOID context)
{
    header_of(context)->Flags |= ECP_FLAG_ACKNOWLEDGED;
}

BOOLEAN NTAPI FsRtlIsEcpAcknowledged(PVOID context)
{
    return (header_of(context)->Flags & ECP_FLAG_ACKNOWLEDGED) != 0;
}

BOOLEAN NTAPI FsRtlIsEcpFromUserMode(PVOID context)
{
    return (header_of(context)->Flags & ECP_FLAG_FROM_USER) != 0;
}

void NTAPI FsRtlPrepareToReuseEcp(PVOID context)
{
    header_of(context)->Flags &= ~ECP_FLAG_ACKNOWLEDGED;
}

/* the list of a create travels in its irp's user buffer, which a create has no other use for. */
NTSTATUS NTAPI FsRtlGetEcpListFromIrp(PIRP irp, PECP_LIST *list)
{
    if (!(irp->Flags & IRP_CREATE_OPERATION))
        return STATUS_INVALID_PARAMETER;
    *list = irp->UserBuffer;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI FsRtlSetEcpListIntoIrp(PIRP irp, PECP_LIST list)
{
    if (!(irp->Flags & IRP_CREATE_OPERATION))
        return STATUS_INVALID_PARAMETER_1;
    if (irp->UserBuffer)
        return STATUS_INVALID_PARAMETER_2;
    if (!list)
        return STATUS_INVALID_PARAMETER_2;
    irp->UserBuffer = list;
    list->Flags |= ECP_LIST_FLAG_IN_IRP;
    return STATUS_SUCCESS;
}
