/* handle tables and handle based object services. */
#include "../ntos.h"
#include "../se/se.h"
#include <mime/ntse.h>

#define KERNEL_HANDLE_BIT 0xFFFFFFFF80000000ull
#define OBJ_PROTECT_CLOSE 0x00000001 /* set by SetHandleInformation's HANDLE_FLAG_PROTECT_FROM_CLOSE. */
#define STATUS_HANDLE_NOT_CLOSABLE ((NTSTATUS)0xC0000235L)
#define ObjectHandleFlagInformation 4
#define HANDLE_TO_INDEX(h) ((((ULONG_PTR)(h)) & 0x7FFFFFFF) / 4 - 1)
#define INDEX_TO_HANDLE(i) ((HANDLE)(ULONG_PTR)(((i) + 1) * 4))

NTSTATUS ObInitializeHandleTable(PHANDLE_TABLE table)
{
    table->Capacity = 64;
    table->Count = 0;
    table->FirstFree = 0;
    table->Lock = 0;
    table->Entries = ExAllocatePool2(POOL_FLAG_NON_PAGED, table->Capacity * sizeof(HANDLE_TABLE_ENTRY),
                                     KI_TAG('O', 'b', 'H', 't'));
    return table->Entries ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

static PHANDLE_TABLE table_for(HANDLE handle, KPROCESSOR_MODE mode, PEPROCESS *owner)
{
    if (((ULONG_PTR)handle & KERNEL_HANDLE_BIT) == KERNEL_HANDLE_BIT && mode == KernelMode) {
        *owner = PsInitialSystemProcess;
        return &PsInitialSystemProcess->HandleTable;
    }
    *owner = PsCurrentProcess();
    return &(*owner)->HandleTable;
}

/* A callback can close and reopen the same object at the same index. Track
 * just the slots involved in a duplicate or ALPC copy. Table lock precedes
 * this list lock. Closing an entry invalidates all observers before reuse. */
typedef struct SLOT_WATCH {
    struct SLOT_WATCH *Next;
    PEPROCESS Owner;
    ULONG_PTR Index;
    BOOLEAN Closed;
} SLOT_WATCH;

static SLOT_WATCH *g_watches;
static volatile LONG g_watch_lock;

static void watch_slot(SLOT_WATCH *watch, PEPROCESS owner, ULONG_PTR index)
{
    if (!watch)
        return;
    watch->Owner = owner;
    watch->Index = index;
    ULONG64 state = KiAcquireRawLock(&g_watch_lock);
    watch->Next = g_watches;
    __atomic_store_n(&g_watches, watch, __ATOMIC_RELEASE);
    KiReleaseRawLock(&g_watch_lock, state);
}

static void invalidate_slot(PEPROCESS owner, ULONG_PTR index)
{
    if (!__atomic_load_n(&g_watches, __ATOMIC_ACQUIRE))
        return;
    ULONG64 state = KiAcquireRawLock(&g_watch_lock);
    for (SLOT_WATCH *w = g_watches; w; w = w->Next)
        if (w->Owner == owner && (w->Index == index || index == ~(ULONG_PTR)0))
            w->Closed = TRUE;
    KiReleaseRawLock(&g_watch_lock, state);
}

static NTSTATUS create_handle(PEPROCESS process, PVOID object, ACCESS_MASK access, ULONG attributes,
                              PHANDLE handle, SLOT_WATCH *watch);

/* the object callbacks drivers registered see each handle to a process or a thread, before and after. */
static NTSTATUS create_handle_seen(PEPROCESS process, PVOID object, ACCESS_MASK access, ULONG attributes, PHANDLE handle,
                                   BOOLEAN duplicate, PEPROCESS source, SLOT_WATCH *watch)
{
    if (!ObpObjectCallbacksPresent(object))
        return create_handle(process, object, access, attributes, handle, watch);
    BOOLEAN kernel_handle = process == PsInitialSystemProcess && (attributes & OBJ_KERNEL_HANDLE);
    struct OB_CALLS *calls;
    NTSTATUS status = ObpCallPreCallbacks(object, &access, duplicate, kernel_handle, source, process, &calls);
    if (!NT_SUCCESS(status))
        return status;
    ObReferenceObject(object);
    status = create_handle(process, object, access, attributes, handle, watch);
    ObpCallPostCallbacks(calls, object, access, status, duplicate, kernel_handle);
    ObDereferenceObject(object);
    return status;
}

NTSTATUS ObCreateHandle(PEPROCESS process, PVOID object, ACCESS_MASK access, ULONG attributes, PHANDLE handle)
{
    return create_handle_seen(process, object, access, attributes, handle, FALSE, nullptr, nullptr);
}

NTSTATUS ObpCreateDuplicateHandle(PEPROCESS source, PEPROCESS process, PVOID object, ACCESS_MASK access,
                                  ULONG attributes, PHANDLE handle)
{
    return create_handle_seen(process, object, access, attributes, handle, TRUE, source, nullptr);
}

static NTSTATUS create_handle(PEPROCESS process, PVOID object, ACCESS_MASK access, ULONG attributes,
                              PHANDLE handle, SLOT_WATCH *watch)
{
    OBJECT_HEADER *header = OBJECT_TO_HEADER(object);
    if (header->Type->Init.ImplyAccess)
        access = header->Type->Init.ImplyAccess(access);
    PHANDLE_TABLE table = &process->HandleTable;
    PHANDLE_TABLE_ENTRY prepared = nullptr;
    ULONG prepared_capacity = 0;
    for (;;) {
        ULONG64 state = ObLockHandleTable(table);
        if (!table->Entries || !table->Capacity) {
            ObUnlockHandleTable(table, state);
            if (prepared)
                ExFreePool(prepared);
            return STATUS_PROCESS_IS_TERMINATING;
        }
        ULONG index = table->FirstFree;
        while (index < table->Capacity && table->Entries[index].Object)
            index++;
        PHANDLE_TABLE_ENTRY old = nullptr;
        if (index >= table->Capacity) {
            if (prepared_capacity > table->Capacity) {
                memcpy(prepared, table->Entries, table->Capacity * sizeof(HANDLE_TABLE_ENTRY));
                old = table->Entries;
                index = table->Capacity;
                table->Entries = prepared;
                table->Capacity = prepared_capacity;
                prepared = nullptr;
            } else {
                ULONG capacity = table->Capacity;
                ObUnlockHandleTable(table, state);
                if (prepared)
                    ExFreePool(prepared);
                if (capacity >= (1u << 24))
                    return STATUS_INSUFFICIENT_RESOURCES;
                prepared_capacity = capacity * 2;
                prepared = ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                           prepared_capacity * sizeof(HANDLE_TABLE_ENTRY), KI_TAG('O', 'b', 'H', 't'));
                if (!prepared)
                    return STATUS_INSUFFICIENT_RESOURCES;
                continue;
            }
        }
        /* publish the handle counts before another thread can close the new entry. */
        __atomic_add_fetch(&header->HandleCount, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&header->Type->TotalHandles, 1, __ATOMIC_RELAXED);
        table->Entries[index].Object = object;
        table->Entries[index].GrantedAccess = access;
        table->Entries[index].Attributes = attributes & OBJ_INHERIT;
        table->Count++;
        table->FirstFree = index + 1;
        watch_slot(watch, process, index);
        ObUnlockHandleTable(table, state);
        if (old)
            ExFreePool(old);
        if (prepared)
            ExFreePool(prepared);
        HANDLE value = INDEX_TO_HANDLE(index);
        if (process == PsInitialSystemProcess && (attributes & OBJ_KERNEL_HANDLE))
            value = (HANDLE)((ULONG_PTR)value | KERNEL_HANDLE_BIT);
        *handle = value;
        return STATUS_SUCCESS;
    }
}

static void close_object_handle(PEPROCESS process, PVOID object);

/* Allocate outside the parent lock, then validate and copy a single snapshot.
 * Publish only into an empty child table. */
static NTSTATUS inherit_handles(PEPROCESS parent, PEPROCESS child, const HANDLE *list, ULONG list_count)
{
    if ((list && !list_count) || (!list && list_count) || list_count > 0x10000)
        return STATUS_INVALID_PARAMETER;
    PHANDLE_TABLE from = &parent->HandleTable, to = &child->HandleTable;
    ULONG capacity = to->Capacity;
    if (!capacity)
        return STATUS_PROCESS_IS_TERMINATING;
    PHANDLE_TABLE_ENTRY entries = nullptr;
    ULONG64 state;
    for (;;) {
        state = ObLockHandleTable(from);
        if (!from->Entries) {
            ObUnlockHandleTable(from, state);
            if (entries)
                ExFreePool(entries);
            return STATUS_PROCESS_IS_TERMINATING;
        }
        ULONG end = 0;
        if (list) {
            for (ULONG i = 0; i < list_count; i++) {
                ULONG_PTR value = (ULONG_PTR)list[i];
                if (!value || (value & 3) || value / 4 > from->Capacity || value / 4 <= end ||
                    !from->Entries[value / 4 - 1].Object ||
                    !(from->Entries[value / 4 - 1].Attributes & OBJ_INHERIT)) {
                    ObUnlockHandleTable(from, state);
                    if (entries)
                        ExFreePool(entries);
                    return STATUS_INVALID_PARAMETER;
                }
                end = (ULONG)(value / 4);
            }
        } else {
            for (ULONG i = from->Capacity; i; i--) {
                if (from->Entries[i - 1].Object && (from->Entries[i - 1].Attributes & OBJ_INHERIT)) {
                    end = i;
                    break;
                }
            }
        }
        if (!end || (entries && end <= capacity))
            break;
        ObUnlockHandleTable(from, state);
        if (entries)
            ExFreePool(entries);
        while (capacity < end)
            capacity *= 2;
        entries = ExAllocatePool2(POOL_FLAG_NON_PAGED, capacity * sizeof(*entries), KI_TAG('O', 'b', 'H', 't'));
        if (!entries)
            return STATUS_INSUFFICIENT_RESOURCES;
    }
    if (!entries) {
        ObUnlockHandleTable(from, state);
        return STATUS_SUCCESS;
    }
    ULONG count = 0;
    ULONG limit = list ? list_count : (from->Capacity < capacity ? from->Capacity : capacity);
    for (ULONG i = 0; i < limit; i++) {
        ULONG index = list ? (ULONG)HANDLE_TO_INDEX(list[i]) : i;
        HANDLE_TABLE_ENTRY *e = &from->Entries[index];
        if (!e->Object || !(e->Attributes & OBJ_INHERIT))
            continue;
        OBJECT_HEADER *h = OBJECT_TO_HEADER(e->Object);
        ObReferenceObject(e->Object);
        __atomic_add_fetch(&h->HandleCount, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&h->Type->TotalHandles, 1, __ATOMIC_RELAXED);
        entries[index] = *e;
        count++;
    }
    ObUnlockHandleTable(from, state);
    state = ObLockHandleTable(to);
    PHANDLE_TABLE_ENTRY old = to->Entries;
    if (!old || to->Count) {
        ObUnlockHandleTable(to, state);
        for (ULONG i = 0; i < capacity; i++)
            if (entries[i].Object)
                close_object_handle(child, entries[i].Object);
        ExFreePool(entries);
        return old ? STATUS_INVALID_PARAMETER : STATUS_PROCESS_IS_TERMINATING;
    }
    to->Entries = entries;
    to->Capacity = capacity;
    to->Count = count;
    to->FirstFree = 0;
    ObUnlockHandleTable(to, state);
    ExFreePool(old);
    return STATUS_SUCCESS;
}

NTSTATUS ObInheritHandles(PEPROCESS parent, PEPROCESS child)
{
    return inherit_handles(parent, child, nullptr, 0);
}

NTSTATUS ObInheritHandleList(PEPROCESS parent, PEPROCESS child, const HANDLE *list, ULONG count)
{
    return list && count ? inherit_handles(parent, child, list, count) : STATUS_INVALID_PARAMETER;
}

#define GENERIC_RIGHTS (GENERIC_READ | GENERIC_WRITE | GENERIC_EXECUTE | GENERIC_ALL | MAXIMUM_ALLOWED)

/* generic rights become the type's own, and MAXIMUM_ALLOWED gets everything the type has. */
static ACCESS_MASK own_rights(const OBJECT_TYPE *type, ACCESS_MASK access)
{
    const ULONG *mapping = type->Init.GenericMapping;
    if (!(access & GENERIC_RIGHTS))
        return access;
    ACCESS_MASK mapped = access & ~GENERIC_RIGHTS;
    if (access & (GENERIC_ALL | MAXIMUM_ALLOWED))
        mapped |= mapping[3];
    if (access & GENERIC_READ)
        mapped |= mapping[0];
    if (access & GENERIC_WRITE)
        mapped |= mapping[1];
    if (access & GENERIC_EXECUTE)
        mapped |= mapping[2];
    return mapped;
}

/* consumes the caller's pointer reference to object. */
static NTSTATUS insert_object(PVOID object, ACCESS_MASK access, ULONG attributes, PHANDLE handle, SLOT_WATCH *watch)
{
    /* ACCESS_SYSTEM_SECURITY needs the security privilege, as when opening a file or key. */
    if ((access & ACCESS_SYSTEM_SECURITY) && KeGetPreviousMode() == UserMode &&
        !SepSinglePrivilegeCheck(SE_SECURITY_PRIVILEGE, UserMode)) {
        ObDereferenceObject(object);
        return STATUS_PRIVILEGE_NOT_HELD;
    }
    if (OBJECT_TO_HEADER(object)->Type->Init.GenericMapping[3])
        access = own_rights(OBJECT_TO_HEADER(object)->Type, access);
    if (OBJECT_TO_HEADER(object)->Flags & OB_FLAG_SD_PENDING) {
        NTSTATUS status = (OBJECT_TO_HEADER(object)->Flags & OB_FLAG_BOOT) ? ObAssignBootSecurity(object)
                                                                            : ObAssignSecurity(object, nullptr, nullptr, KernelMode);
        if (!NT_SUCCESS(status)) {
            ObDereferenceObject(object);
            return status;
        }
    }
    PEPROCESS process = PsCurrentProcess();
    if ((attributes & OBJ_KERNEL_HANDLE) || (OBJECT_TO_HEADER(object)->Flags & OB_FLAG_KERNEL))
        process = PsInitialSystemProcess, attributes |= OBJ_KERNEL_HANDLE;
    NTSTATUS status = handle ? create_handle_seen(process, object, access, attributes, handle, FALSE, nullptr, watch)
                             : STATUS_SUCCESS;
    if (!NT_SUCCESS(status) || !handle)
        ObDereferenceObject(object);
    return status;
}

NTSTATUS ObInsertObject(PVOID object, ACCESS_MASK access, ULONG attributes, PHANDLE handle)
{
    return insert_object(object, access, attributes, handle, nullptr);
}

/* handles OBJ_OPENIF and name collisions. */
static NTSTATUS insert_object_named(PVOID object, POBJECT_ATTRIBUTES attributes, ACCESS_MASK access,
                                    KPROCESSOR_MODE mode, PHANDLE handle, SLOT_WATCH *watch)
{
    ULONG attrs = attributes ? attributes->Attributes : 0;
    if (mode == UserMode)
        attrs &= ~OBJ_KERNEL_HANDLE;
    if (!attributes || !attributes->ObjectName || !attributes->ObjectName->Length) {
        NTSTATUS status = ObAssignSecurity(object, attributes, nullptr, mode);
        if (!NT_SUCCESS(status)) {
            ObDereferenceObject(object);
            return status;
        }
        return insert_object(object, access, attrs, handle, watch);
    }

    UNICODE_STRING name = *attributes->ObjectName;
    POBJECT_DIRECTORY parent = nullptr;
    UNICODE_STRING leaf = name;
    ULONG len = name.Length / sizeof(WCHAR);
    ULONG slash = len;
    while (slash > 0 && name.Buffer[slash - 1] != '\\')
        slash--;
    NTSTATUS status;
    if (attributes->RootDirectory) {
        status = ObReferenceHandle(attributes->RootDirectory, ObDirectoryType, mode, (PVOID *)&parent, nullptr);
        if (!NT_SUCCESS(status)) {
            ObDereferenceObject(object);
            return status;
        }
        if (slash == 1) {
            ObDereferenceObject(parent);
            ObDereferenceObject(object);
            return STATUS_OBJECT_NAME_INVALID;
        }
        if (slash) {
            /* a path below the root directory, through symbolic links such as Global. */
            UNICODE_STRING dir = {(USHORT)((slash - 1) * 2), (USHORT)((slash - 1) * 2), name.Buffer};
            ObDereferenceObject(parent);
            status = ObLookupObjectName(&dir, attributes->RootDirectory, 0, ObDirectoryType, mode, nullptr,
                                        (PVOID *)&parent);
            if (!NT_SUCCESS(status)) {
                ObDereferenceObject(object);
                return status == STATUS_OBJECT_NAME_NOT_FOUND ? STATUS_OBJECT_PATH_NOT_FOUND : status;
            }
            leaf.Buffer = name.Buffer + slash;
            leaf.Length = leaf.MaximumLength = (USHORT)((len - slash) * 2);
        }
    } else {
        if (slash == 0) {
            ObDereferenceObject(object);
            return STATUS_OBJECT_PATH_SYNTAX_BAD;
        }
        UNICODE_STRING dir = {(USHORT)((slash > 1 ? slash - 1 : 1) * 2), 0, name.Buffer};
        dir.MaximumLength = dir.Length;
        status = ObLookupObjectName(&dir, nullptr, 0, ObDirectoryType, mode, nullptr, (PVOID *)&parent);
        if (!NT_SUCCESS(status)) {
            ObDereferenceObject(object);
            return STATUS_OBJECT_PATH_NOT_FOUND;
        }
        leaf.Buffer = name.Buffer + slash;
        leaf.Length = leaf.MaximumLength = (USHORT)((len - slash) * 2);
    }

    /* a free name is created only where the caller may create objects, but a taken one is still found. */
    NTSTATUS may_create = ObCheckCreateAccess(parent, mode);
    status = ObAssignSecurity(object, attributes, parent, mode);
    if (NT_SUCCESS(status)) {
        if (NT_SUCCESS(may_create))
            status = ObInsertIntoDirectory(parent, object, &leaf);
        else
            status = ObDirectoryHasName(parent, &leaf) ? STATUS_OBJECT_NAME_COLLISION : may_create;
    }
    if (status == STATUS_OBJECT_NAME_COLLISION && (attrs & OBJ_OPENIF)) {
        PVOID existing;
        UNICODE_STRING full = name;
        NTSTATUS st = ObLookupObjectName(&full, attributes->RootDirectory, attrs, OBJECT_TO_HEADER(object)->Type,
                                         mode, nullptr, &existing);
        ObDereferenceObject(parent);
        ObDereferenceObject(object);
        if (!NT_SUCCESS(st))
            return st == STATUS_OBJECT_TYPE_MISMATCH ? st : STATUS_OBJECT_NAME_COLLISION;
        /* the existing object is opened like any other, checked against the access asked for. */
        ACCESS_MASK granted;
        st = ObCheckOpenAccess(existing, access, mode, &granted);
        if (!NT_SUCCESS(st)) {
            ObDereferenceObject(existing);
            return st;
        }
        st = insert_object(existing, granted, attrs, handle, watch);
        return NT_SUCCESS(st) ? STATUS_OBJECT_NAME_EXISTS : st;
    }
    ObDereferenceObject(parent);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(object);
        return status;
    }
    if (attrs & OBJ_PERMANENT) {
        OBJECT_TO_HEADER(object)->Flags |= OB_FLAG_PERMANENT;
        ObReferenceObject(object);
    }
    return insert_object(object, access, attrs, handle, watch);
}

NTSTATUS ObInsertObjectNamed(PVOID object, POBJECT_ATTRIBUTES attributes, ACCESS_MASK access, KPROCESSOR_MODE mode,
                             PHANDLE handle)
{
    return insert_object_named(object, attributes, access, mode, handle, nullptr);
}

/*
 * with strict handle checks, an invalid handle raises an exception as the system call returns. the null
 * handle is assumed exempt.
 */
static NTSTATUS invalid_handle(HANDLE handle, KPROCESSOR_MODE mode)
{
    if (mode == UserMode && handle && PsGetCurrentProcess()->MitigationPolicy[MIME_POLICY_STRICT_HANDLE_CHECK] & MIME_STRICT_HANDLE_RAISE)
        PsCurrentThread()->PendingException = STATUS_INVALID_HANDLE;
    return STATUS_INVALID_HANDLE;
}

BOOLEAN ObAuditHandleAccess;

/* each service and type is reported once. a report lost or doubled between two processors does not matter. */
static void report_missing_rights(PVOID object, ACCESS_MASK granted, ACCESS_MASK desired, PCSTR service, BOOLEAN denied)
{
    static struct {
        PCSTR service;
        const OBJECT_TYPE *type;
        ACCESS_MASK missing;
    } seen[128];
    static ULONG count;
    OBJECT_HEADER *h = OBJECT_TO_HEADER(object);
    ACCESS_MASK missing = desired & ~granted;
    ULONG n = count < 128 ? count : 128;
    for (ULONG i = 0; i < n; i++) {
        if (seen[i].service == service && seen[i].type == h->Type && seen[i].missing == missing)
            return;
    }
    if (n < 128) {
        seen[n].service = service, seen[n].type = h->Type, seen[n].missing = missing;
        count = n + 1;
    }
    char type[24];
    ULONG chars = 0;
    for (; chars < sizeof(type) - 1 && chars < h->Type->Name.Length / sizeof(WCHAR); chars++)
        type[chars] = (char)h->Type->Name.Buffer[chars];
    type[chars] = 0;
    KiLogPrintf("handle access %s: %s needs %08x of a %s handle that has %08x, %s pid %u", denied ? "denied" : "missing",
                service, desired, type, granted, PsCurrentProcess()->ImageFileName,
                (ULONG)(ULONG_PTR)PsCurrentProcess()->UniqueProcessId);
}

/*
 * a service a program calls needs its rights in the handle the object came from. kernel mode callers are not
 * checked. the kernel option audit-handle-access reports a handle with too few rights and lets it pass.
 */
BOOLEAN ObHandleAllows(PVOID object, ACCESS_MASK granted, ACCESS_MASK desired, KPROCESSOR_MODE mode, PCSTR service)
{
    if (mode != UserMode || !SeAccessEnforced || (granted & desired) == desired)
        return TRUE;
    const OBJECT_TYPE *type = OBJECT_TO_HEADER(object)->Type;
    if ((granted | desired) & GENERIC_RIGHTS) {
        /* a type without rights of its own for the generic ones cannot be judged. */
        if (!type->Init.GenericMapping[3])
            return TRUE;
        granted = own_rights(type, granted);
        desired = own_rights(type, desired);
        if ((granted & desired) == desired)
            return TRUE;
    }
    if (ObAuditHandleAccess || SeTraceAccess)
        report_missing_rights(object, granted, desired, service, !ObAuditHandleAccess);
    return ObAuditHandleAccess;
}

/* the rights of a handle as its type names them. a type that names none for the generic ones gives them all. */
ACCESS_MASK ObHandleRights(PVOID object, ACCESS_MASK granted)
{
    const OBJECT_TYPE *type = OBJECT_TO_HEADER(object)->Type;
    if (!(granted & GENERIC_RIGHTS))
        return granted;
    return type->Init.GenericMapping[3] ? own_rights(type, granted) : ~0u;
}

NTSTATUS ObReferenceHandleAccess(HANDLE handle, ACCESS_MASK desired, POBJECT_TYPE type, KPROCESSOR_MODE mode,
                                 PVOID *object, PCSTR service)
{
    ACCESS_MASK granted = 0;
    NTSTATUS status = ObReferenceHandle(handle, type, mode, object, &granted);
    if (NT_SUCCESS(status) && !ObHandleAllows(*object, granted, desired, mode, service)) {
        ObDereferenceObject(*object);
        *object = nullptr;
        status = STATUS_ACCESS_DENIED;
    }
    return status;
}

/*
 * an object of either type, or with no type given any object that can be waited on. a handle without the
 * rights gives nothing, and the service that takes over answers for it.
 */
PVOID ObReferenceHandleFast(HANDLE handle, ACCESS_MASK access, POBJECT_TYPE type, POBJECT_TYPE other)
{
    /* pseudo handles and kernel handles have these bits. */
    if (!handle || (ULONG_PTR)handle >> 31)
        return nullptr;
    PHANDLE_TABLE table = &PsCurrentProcess()->HandleTable;
    ULONG_PTR index = HANDLE_TO_INDEX(handle);
    PVOID object = nullptr;
    ULONG64 state = ObLockHandleTable(table);
    if (index < table->Capacity && table->Entries[index].Object) {
        object = table->Entries[index].Object;
        POBJECT_TYPE found = OBJECT_TO_HEADER(object)->Type;
        if ((table->Entries[index].GrantedAccess & access) != access)
            object = nullptr;
        else if (type ? found == type || found == other : found->Init.Waitable || found->Init.WaitObject)
            ObReferenceObject(object);
        else
            object = nullptr;
    }
    ObUnlockHandleTable(table, state);
    return object;
}

NTSTATUS ObReferenceHandle(HANDLE handle, POBJECT_TYPE type, KPROCESSOR_MODE mode, PVOID *object,
                           ACCESS_MASK *granted)
{
    if (handle == NtCurrentProcess()) {
        PVOID p = PsCurrentProcess();
        if (type && type != PsProcessTypeObject)
            return STATUS_OBJECT_TYPE_MISMATCH;
        ObReferenceObject(p);
        *object = p;
        if (granted)
            *granted = PROCESS_ALL_ACCESS;
        return STATUS_SUCCESS;
    }
    if (handle == NtCurrentThread()) {
        PVOID t = PsCurrentThread();
        if (type && type != PsThreadTypeObject)
            return STATUS_OBJECT_TYPE_MISMATCH;
        ObReferenceObject(t);
        *object = t;
        if (granted)
            *granted = THREAD_ALL_ACCESS;
        return STATUS_SUCCESS;
    }
    PEPROCESS owner;
    PHANDLE_TABLE table = table_for(handle, mode, &owner);
    ULONG_PTR index = HANDLE_TO_INDEX(handle);
    ULONG64 state = ObLockHandleTable(table);
    if (!handle || index >= table->Capacity || !table->Entries[index].Object) {
        ObUnlockHandleTable(table, state);
        return invalid_handle(handle, mode);
    }
    PVOID obj = table->Entries[index].Object;
    ACCESS_MASK access = table->Entries[index].GrantedAccess;
    if (type && OBJECT_TO_HEADER(obj)->Type != type) {
        ObUnlockHandleTable(table, state);
        return STATUS_OBJECT_TYPE_MISMATCH;
    }
    ObReferenceObject(obj);
    ObUnlockHandleTable(table, state);
    *object = obj;
    if (granted)
        *granted = access;
    return STATUS_SUCCESS;
}

typedef struct _OBJECT_HANDLE_INFORMATION {
    ULONG HandleAttributes;
    ACCESS_MASK GrantedAccess;
} OBJECT_HANDLE_INFORMATION, *POBJECT_HANDLE_INFORMATION;

/* references the object of a handle and tells the rights and attributes the handle carries. */
static NTSTATUS reference_handle_with_info(HANDLE handle, ACCESS_MASK desired, POBJECT_TYPE type,
                                           KPROCESSOR_MODE mode, PVOID *object, POBJECT_HANDLE_INFORMATION info,
                                           PCSTR service)
{
    if (handle == NtCurrentProcess() || handle == NtCurrentThread()) {
        BOOLEAN process = handle == NtCurrentProcess();
        if (type && type != (process ? PsProcessTypeObject : PsThreadTypeObject))
            return STATUS_OBJECT_TYPE_MISMATCH;
        ACCESS_MASK granted = process ? PROCESS_ALL_ACCESS : THREAD_ALL_ACCESS;
        PVOID p = process ? (PVOID)PsCurrentProcess() : (PVOID)PsCurrentThread();
        if (info) {
            info->HandleAttributes = 0;
            info->GrantedAccess = granted;
        }
        if (!ObHandleAllows(p, granted, desired, mode, service)) {
            *object = nullptr;
            return STATUS_ACCESS_DENIED;
        }
        ObReferenceObject(p);
        *object = p;
        return STATUS_SUCCESS;
    }
    PEPROCESS owner;
    PHANDLE_TABLE table = table_for(handle, mode, &owner);
    ULONG_PTR index = HANDLE_TO_INDEX(handle);
    ULONG64 state = ObLockHandleTable(table);
    if (!handle || index >= table->Capacity || !table->Entries[index].Object) {
        ObUnlockHandleTable(table, state);
        return invalid_handle(handle, mode);
    }
    PVOID obj = table->Entries[index].Object;
    ACCESS_MASK access = table->Entries[index].GrantedAccess;
    ULONG attrs = table->Entries[index].Attributes;
    if (type && OBJECT_TO_HEADER(obj)->Type != type) {
        ObUnlockHandleTable(table, state);
        return STATUS_OBJECT_TYPE_MISMATCH;
    }
    if (info) {
        info->HandleAttributes = attrs;
        info->GrantedAccess = access;
    }
    if (!ObHandleAllows(obj, access, desired, mode, service)) {
        ObUnlockHandleTable(table, state);
        *object = nullptr;
        return STATUS_ACCESS_DENIED;
    }
    ObReferenceObject(obj);
    ObUnlockHandleTable(table, state);
    *object = obj;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI ObReferenceObjectByHandle(HANDLE handle, ACCESS_MASK access, POBJECT_TYPE type, KPROCESSOR_MODE mode,
                                         PVOID *object, PVOID info)
{
    return reference_handle_with_info(handle, access, type, mode, object, (POBJECT_HANDLE_INFORMATION)info,
                                      "ObReferenceObjectByHandle");
}

NTSTATUS NTAPI ObReferenceObjectByHandleWithTag(HANDLE handle, ACCESS_MASK access, POBJECT_TYPE type,
                                                KPROCESSOR_MODE mode, ULONG tag, PVOID *object, PVOID info)
{
    (void)tag;
    return reference_handle_with_info(handle, access, type, mode, object, (POBJECT_HANDLE_INFORMATION)info,
                                      "ObReferenceObjectByHandleWithTag");
}

static void close_object_handle(PEPROCESS process, PVOID object)
{
    OBJECT_HEADER *header = OBJECT_TO_HEADER(object);
    LONG_PTR remaining = __atomic_sub_fetch(&header->HandleCount, 1, __ATOMIC_ACQ_REL);
    __atomic_sub_fetch(&header->Type->TotalHandles, 1, __ATOMIC_RELAXED);
    if (header->Type->Init.CloseProcedure)
        header->Type->Init.CloseProcedure(process, object, (ULONG)remaining + 1);
    ObDereferenceObject(object);
}

static PVOID detach_slot(PEPROCESS process, PHANDLE_TABLE table, ULONG_PTR index)
{
    invalidate_slot(process, index);
    PVOID object = table->Entries[index].Object;
    table->Entries[index].Object = nullptr;
    table->Count--;
    if (index < table->FirstFree)
        table->FirstFree = (ULONG)index;
    return object;
}

static BOOLEAN finish_watch(SLOT_WATCH *watch, BOOLEAN close)
{
    PEPROCESS owner = watch->Owner;
    if (!owner)
        return TRUE;
    PHANDLE_TABLE table = &owner->HandleTable;
    ULONG64 state = ObLockHandleTable(table);
    ULONG64 lock = KiAcquireRawLock(&g_watch_lock);
    SLOT_WATCH **link = &g_watches;
    while (*link != watch)
        link = &(*link)->Next;
    __atomic_store_n(link, watch->Next, __ATOMIC_RELEASE);
    KiReleaseRawLock(&g_watch_lock, lock);
    PVOID object = close && !watch->Closed ? detach_slot(owner, table, watch->Index) : nullptr;
    ObUnlockHandleTable(table, state);
    if (object)
        close_object_handle(owner, object);
    return !watch->Closed;
}

/* An ALPC copy may block after a handle is inserted. Keep a private
 * watch until the receiver has copied all attributes and their valid mask. */
NTSTATUS ObpPrepareAlpcHandle(PVOID object, ACCESS_MASK access, PHANDLE handle, PVOID *cookie)
{
    SLOT_WATCH *watch = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*watch), KI_TAG('O', 'b', 'A', 'h'));
    if (!watch)
        return STATUS_INSUFFICIENT_RESOURCES;
    ObReferenceObject(object);
    NTSTATUS status = create_handle_seen(PsCurrentProcess(), object, access, 0, handle, FALSE, nullptr, watch);
    if (NT_SUCCESS(status)) {
        *cookie = watch;
    } else {
        ObDereferenceObject(object);
        ExFreePool(watch);
    }
    return status;
}

/* Connection ports use the full insertion path, including name resolution,
 * security assignment and selection of the owning handle table. */
NTSTATUS ObpPrepareAlpcPortHandle(PVOID port, POBJECT_ATTRIBUTES attributes, ACCESS_MASK access, PHANDLE handle,
                                  PVOID *cookie)
{
    SLOT_WATCH *watch = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*watch), KI_TAG('O', 'b', 'A', 'h'));
    if (!watch)
        return STATUS_INSUFFICIENT_RESOURCES;
    ObReferenceObject(port);
    NTSTATUS status;
    if (attributes && attributes->ObjectName) {
        status = insert_object_named(port, attributes, access, KernelMode, handle, watch);
    } else {
        ULONG attrs = KeGetPreviousMode() == KernelMode && attributes ? attributes->Attributes & OBJ_KERNEL_HANDLE : 0;
        status = insert_object(port, access, attrs, handle, watch);
    }
    if (NT_SUCCESS(status))
        *cookie = watch;
    else
        ExFreePool(watch);
    return status;
}

NTSTATUS ObpFinishAlpcHandle(PVOID cookie, NTSTATUS status)
{
    BOOLEAN present = finish_watch(cookie, !NT_SUCCESS(status));
    ExFreePool(cookie);
    return !present && NT_SUCCESS(status) ? STATUS_INVALID_HANDLE : status;
}

static NTSTATUS close_in_table(PEPROCESS process, PHANDLE_TABLE table, ULONG_PTR index, BOOLEAN check_protect)
{
    ULONG64 state = ObLockHandleTable(table);
    if (index >= table->Capacity || !table->Entries[index].Object) {
        ObUnlockHandleTable(table, state);
        return STATUS_INVALID_HANDLE;
    }
    if (check_protect && (table->Entries[index].Attributes & OBJ_PROTECT_CLOSE)) {
        ObUnlockHandleTable(table, state);
        return STATUS_HANDLE_NOT_CLOSABLE;
    }
    PVOID obj = detach_slot(process, table, index);
    ObUnlockHandleTable(table, state);

    close_object_handle(process, obj);
    return STATUS_SUCCESS;
}

NTSTATUS ObCloseHandle(HANDLE handle, KPROCESSOR_MODE mode)
{
    if (handle == NtCurrentProcess() || handle == NtCurrentThread())
        return STATUS_SUCCESS;
    PEPROCESS owner;
    PHANDLE_TABLE table = table_for(handle, mode, &owner);
    ULONG_PTR index = HANDLE_TO_INDEX(handle);
    /* a protected handle stays open, though process exit still closes it. */
    NTSTATUS status = close_in_table(owner, table, index, TRUE);
    return status == STATUS_INVALID_HANDLE ? invalid_handle(handle, mode) : status;
}

typedef struct OBJECT_HANDLE_FLAGS {
    BOOLEAN Inherit;
    BOOLEAN ProtectFromClose;
} OBJECT_HANDLE_FLAGS;

/* read and optionally replaced under the table's lock. */
static NTSTATUS handle_flags(HANDLE handle, OBJECT_HANDLE_FLAGS *flags, BOOLEAN set, ACCESS_MASK *granted)
{
    PEPROCESS owner;
    PHANDLE_TABLE table = table_for(handle, KeGetPreviousMode(), &owner);
    ULONG_PTR index = HANDLE_TO_INDEX(handle);
    ULONG64 state = ObLockHandleTable(table);
    if (index >= table->Capacity || !table->Entries[index].Object) {
        ObUnlockHandleTable(table, state);
        return STATUS_INVALID_HANDLE;
    }
    HANDLE_TABLE_ENTRY *e = &table->Entries[index];
    if (set) {
        e->Attributes = (flags->Inherit ? OBJ_INHERIT : 0) | (flags->ProtectFromClose ? OBJ_PROTECT_CLOSE : 0);
    } else {
        flags->Inherit = (e->Attributes & OBJ_INHERIT) != 0;
        flags->ProtectFromClose = (e->Attributes & OBJ_PROTECT_CLOSE) != 0;
    }
    if (granted)
        *granted = e->GrantedAccess;
    ObUnlockHandleTable(table, state);
    return STATUS_SUCCESS;
}

/* only handle flags are stored. other classes are accepted and ignored. */
NTSTATUS NTAPI NtSetInformationObject(HANDLE handle, ULONG klass, PVOID info, ULONG length)
{
    if (klass != ObjectHandleFlagInformation)
        return STATUS_INVALID_INFO_CLASS;
    OBJECT_HANDLE_FLAGS flags;
    if (length < sizeof(flags))
        return STATUS_INFO_LENGTH_MISMATCH;
    NTSTATUS status = KiCopyFromUser(&flags, info, sizeof(flags));
    return NT_SUCCESS(status) ? handle_flags(handle, &flags, TRUE, nullptr) : status;
}

NTSTATUS NTAPI NtClose(HANDLE handle)
{
    return ObCloseHandle(handle, KeGetPreviousMode());
}

NTSTATUS NTAPI ZwClose(HANDLE handle)
{
    return ObCloseHandle(handle, KernelMode);
}

void ObKillProcessHandles(PEPROCESS process)
{
    PHANDLE_TABLE table = &process->HandleTable;
    ULONG64 state = ObLockHandleTable(table);
    PHANDLE_TABLE_ENTRY entries = table->Entries;
    ULONG capacity = table->Capacity;
    invalidate_slot(process, ~(ULONG_PTR)0);
    table->Entries = nullptr;
    table->Capacity = 0;
    table->Count = 0;
    table->FirstFree = 0;
    ObUnlockHandleTable(table, state);
    for (ULONG i = 0; i < capacity; i++)
        if (entries[i].Object)
            close_object_handle(process, entries[i].Object);
    if (entries)
        ExFreePool(entries);
}

BOOLEAN NTAPI ObCheckObjectAccess(PVOID object, PACCESS_STATE state, BOOLEAN type_locked,
                                  KPROCESSOR_MODE mode, PNTSTATUS access_status)
{
    SD_BLOB *sd = nullptr;
    if (mode != KernelMode) {
        *access_status = ObReferenceSecurity(object, &sd);
        if (!NT_SUCCESS(*access_status))
            return FALSE;
        if (!sd) {
            *access_status = STATUS_ACCESS_DENIED;
            return FALSE;
        }
    }
    GENERIC_MAPPING mapping;
    memcpy(&mapping, OBJECT_TO_HEADER(object)->Type->Init.GenericMapping, sizeof(mapping));
    ACCESS_MASK granted;
    PPRIVILEGE_SET used = nullptr;
    BOOLEAN allowed = SeAccessCheck(sd ? (PSECURITY_DESCRIPTOR)sd->Data : nullptr,
                                    &state->SubjectSecurityContext, FALSE, state->RemainingDesiredAccess,
                                    state->PreviouslyGrantedAccess, &used, &mapping, mode, &granted, access_status);
    SeSdDereference(sd);
    if (used) {
        *access_status = SeAppendPrivileges(state, used);
        SeFreePrivileges(used);
        allowed = NT_SUCCESS(*access_status);
    }
    if (allowed) {
        state->PreviouslyGrantedAccess = granted;
        state->RemainingDesiredAccess = 0;
    }
    return allowed;
}

static NTSTATUS open_access(PVOID object, PVOID passed, ACCESS_MASK access, ULONG attributes,
                            KPROCESSOR_MODE mode, ACCESS_MASK *granted)
{
    KPROCESSOR_MODE check_mode = attributes & OBJ_FORCE_ACCESS_CHECK ? UserMode : mode;
    PACCESS_STATE state = passed;
    if (!state && !(attributes & OBJ_FORCE_ACCESS_CHECK))
        return ObCheckOpenAccess(object, access, check_mode, granted);

    ACCESS_STATE local;
    AUX_ACCESS_DATA aux;
    NTSTATUS status;
    if (!state) {
        GENERIC_MAPPING mapping;
        memcpy(&mapping, OBJECT_TO_HEADER(object)->Type->Init.GenericMapping, sizeof(mapping));
        status = SeCreateAccessState(&local, &aux, access, &mapping);
        if (!NT_SUCCESS(status))
            return status;
        state = &local;
    }
    if (ObCheckObjectAccess(object, state, FALSE, check_mode, &status))
        *granted = state->PreviouslyGrantedAccess;
    if (state == &local)
        SeDeleteAccessState(state);
    return status;
}

NTSTATUS NTAPI ObOpenObjectByName(POBJECT_ATTRIBUTES attributes, POBJECT_TYPE type, KPROCESSOR_MODE mode,
                                  PVOID access_state, ACCESS_MASK access, PVOID parse_context, PHANDLE handle)
{
    if (!attributes || !attributes->ObjectName)
        return STATUS_OBJECT_NAME_INVALID;
    PVOID object;
    NTSTATUS status = ObLookupObjectName(attributes->ObjectName, attributes->RootDirectory, attributes->Attributes,
                                         type, attributes->Attributes & OBJ_FORCE_ACCESS_CHECK ? UserMode : mode,
                                         parse_context, &object);
    if (!NT_SUCCESS(status))
        return status;
    ULONG attrs = attributes->Attributes;
    if (mode == UserMode)
        attrs &= ~OBJ_KERNEL_HANDLE;
    ACCESS_MASK granted;
    status = open_access(object, access_state, access, attrs, mode, &granted);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(object);
        return status;
    }
    return ObInsertObject(object, granted, attrs, handle);
}

NTSTATUS NTAPI ObOpenObjectByPointer(PVOID object, ULONG attributes, PVOID access_state, ACCESS_MASK access,
                                     POBJECT_TYPE type, KPROCESSOR_MODE mode, PHANDLE handle)
{
    if (type && OBJECT_TO_HEADER(object)->Type != type)
        return STATUS_OBJECT_TYPE_MISMATCH;
    ACCESS_MASK granted;
    NTSTATUS status = open_access(object, access_state, access, attributes, mode, &granted);
    if (!NT_SUCCESS(status))
        return status;
    ObReferenceObject(object);
    if (mode == UserMode)
        attributes &= ~OBJ_KERNEL_HANDLE;
    return ObInsertObject(object, granted, attributes, handle);
}

#define DUPLICATE_CLOSE_SOURCE 0x00000001
#define DUPLICATE_SAME_ACCESS 0x00000002

#define DUPLICATE_SAME_ATTRIBUTES 0x00000004

static NTSTATUS duplicate_handle(PEPROCESS source_process, HANDLE source, PEPROCESS target_process, PHANDLE target,
                                 ACCESS_MASK access, ULONG attributes, ULONG options, SLOT_WATCH *destination)
{
    KPROCESSOR_MODE mode = KeGetPreviousMode();
    BOOLEAN pseudo = source == NtCurrentProcess() || source == NtCurrentThread();
    PEPROCESS owner = source_process;
    if (!pseudo && ((ULONG_PTR)source & KERNEL_HANDLE_BIT)) {
        if (mode == UserMode || ((ULONG_PTR)source & KERNEL_HANDLE_BIT) != KERNEL_HANDLE_BIT)
            return STATUS_INVALID_HANDLE;
        owner = PsInitialSystemProcess;
    }
    if (mode == KernelMode && (attributes & OBJ_KERNEL_HANDLE))
        target_process = PsInitialSystemProcess;
    else
        attributes &= ~OBJ_KERNEL_HANDLE;

    if (owner == source_process && source_process == target_process && target && source &&
        source != NtCurrentProcess() && source != NtCurrentThread() &&
        (options & DUPLICATE_SAME_ACCESS) && !(options & DUPLICATE_CLOSE_SOURCE)) {
        PHANDLE_TABLE table = &source_process->HandleTable;
        ULONG_PTR src_index = HANDLE_TO_INDEX(source);
        ULONG64 state = ObLockHandleTable(table);
        if (!table->Entries || src_index >= table->Capacity || !table->Entries[src_index].Object) {
            ObUnlockHandleTable(table, state);
            return STATUS_INVALID_HANDLE;
        }
        PVOID obj = table->Entries[src_index].Object;
        OBJECT_HEADER *header = OBJECT_TO_HEADER(obj);
        if (!ObpObjectCallbacksPresent(obj) && !header->Type->Init.ImplyAccess) {
            ULONG dst_index = table->FirstFree;
            while (dst_index < table->Capacity && table->Entries[dst_index].Object)
                dst_index++;
            if (dst_index < table->Capacity) {
                ACCESS_MASK src_granted = table->Entries[src_index].GrantedAccess;
                ObReferenceObject(obj);
                __atomic_add_fetch(&header->HandleCount, 1, __ATOMIC_RELAXED);
                __atomic_add_fetch(&header->Type->TotalHandles, 1, __ATOMIC_RELAXED);
                table->Entries[dst_index].Object = obj;
                table->Entries[dst_index].GrantedAccess = src_granted;
                ULONG attrs = options & DUPLICATE_SAME_ATTRIBUTES ? table->Entries[src_index].Attributes : attributes;
                table->Entries[dst_index].Attributes = attrs & OBJ_INHERIT;
                watch_slot(destination, target_process, dst_index);
                table->Count++;
                table->FirstFree = dst_index + 1;
                ObUnlockHandleTable(table, state);
                HANDLE value = INDEX_TO_HANDLE(dst_index);
                if (source_process == PsInitialSystemProcess && (attributes & OBJ_KERNEL_HANDLE))
                    value = (HANDLE)((ULONG_PTR)value | KERNEL_HANDLE_BIT);
                *target = value;
                return STATUS_SUCCESS;
            }
        }
        ObUnlockHandleTable(table, state);
    }
    PVOID object;
    ACCESS_MASK granted;
    ULONG source_attributes = 0;
    SLOT_WATCH original = {};
    if (pseudo) {
        object = source == NtCurrentProcess() ? (PVOID)source_process : (PVOID)PsCurrentThread();
        granted = source == NtCurrentProcess() ? PROCESS_ALL_ACCESS : THREAD_ALL_ACCESS;
        ObReferenceObject(object);
    } else {
        PHANDLE_TABLE table = &owner->HandleTable;
        ULONG_PTR index = HANDLE_TO_INDEX(source);
        ULONG64 state = ObLockHandleTable(table);
        if (!table->Entries || index >= table->Capacity || !table->Entries[index].Object) {
            ObUnlockHandleTable(table, state);
            return STATUS_INVALID_HANDLE;
        }
        object = table->Entries[index].Object;
        granted = table->Entries[index].GrantedAccess;
        source_attributes = table->Entries[index].Attributes;
        ObReferenceObject(object);
        if ((options & DUPLICATE_CLOSE_SOURCE) && !(source_attributes & OBJ_PROTECT_CLOSE))
            watch_slot(&original, owner, index);
        ObUnlockHandleTable(table, state);
    }
    if (options & DUPLICATE_SAME_ATTRIBUTES)
        attributes = (attributes & OBJ_KERNEL_HANDLE) | (source_attributes & OBJ_INHERIT);
    NTSTATUS status = STATUS_SUCCESS;
    if (!target_process) {
        status = options & DUPLICATE_CLOSE_SOURCE ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
    } else if (!(options & DUPLICATE_SAME_ACCESS)) {
        ACCESS_MASK wanted = access;
        if (wanted & MAXIMUM_ALLOWED) {
            wanted = (wanted & ~MAXIMUM_ALLOWED) | granted;
        } else {
            wanted = ObMapGenericAccess(OBJECT_TO_HEADER(object)->Type, wanted);
        }
        /* drop bits the type has no right for, like the sandbox's synchronization rights on a mutex. */
        ULONG valid = OBJECT_TO_HEADER(object)->Type->Init.ValidAccessMask;
        if (valid)
            wanted &= valid | 0x01000000 /* ACCESS_SYSTEM_SECURITY */;
        /*
         * the rights a handle has beyond its source are checked against the descriptor of the object, as an open
         * checks them. a section keeps to the rights of its source, so a read-only one cannot become writable.
         */
        if (KeGetPreviousMode() == UserMode && (wanted & ~granted)) {
            NTSTATUS check = STATUS_ACCESS_DENIED;
            SD_BLOB *sd = nullptr;
            const OBJECT_TYPE *type = OBJECT_TO_HEADER(object)->Type;
            /* the types that check their own descriptor, such as keys and files, have no check to repeat here. */
            if (type != MmSectionType && type->Init.GenericMapping[3] && !type->Init.GetSecurity)
                ObReferenceSecurity(object, &sd);
            if (sd) {
                ACCESS_MASK more;
                check = ObCheckOpenAccess(object, wanted & ~granted, UserMode, &more);
                SeSdDereference(sd);
            }
            if (!NT_SUCCESS(check))
                status = STATUS_ACCESS_DENIED;
        }
        granted = wanted;
    }
    if (NT_SUCCESS(status) && target_process && target)
        status = create_handle_seen(target_process, object, granted, attributes, target, TRUE, source_process,
                                    destination);
    if (!NT_SUCCESS(status) || !target_process || !target)
        ObDereferenceObject(object);
    /* The close is consumed once even if access or insertion failed. */
    finish_watch(&original, TRUE);
    return status;
}

NTSTATUS ObDuplicateHandle(PEPROCESS source_process, HANDLE source, PEPROCESS target_process, PHANDLE target,
                           ACCESS_MASK access, ULONG attributes, ULONG options)
{
    return duplicate_handle(source_process, source, target_process, target, access, attributes, options, nullptr);
}

NTSTATUS NTAPI NtDuplicateObject(HANDLE source_process_handle, HANDLE source, HANDLE target_process_handle,
                                 PHANDLE target, ACCESS_MASK access, ULONG attributes, ULONG options)
{
    PEPROCESS sp, tp = nullptr;
    BOOLEAN sp_ref = FALSE, tp_ref = FALSE;
    NTSTATUS status;
    if (source_process_handle == NtCurrentProcess()) {
        sp = PsCurrentProcess();
    } else {
        status = PsReferenceProcessHandle(source_process_handle, PROCESS_DUP_HANDLE, &sp);
        if (!NT_SUCCESS(status))
            return status;
        sp_ref = TRUE;
    }
    if (target_process_handle == NtCurrentProcess()) {
        tp = PsCurrentProcess();
    } else if (target_process_handle) {
        status = PsReferenceProcessHandle(target_process_handle, PROCESS_DUP_HANDLE, &tp);
        if (!NT_SUCCESS(status)) {
            if (options & DUPLICATE_CLOSE_SOURCE)
                ObDuplicateHandle(sp, source, nullptr, nullptr, 0, 0, DUPLICATE_CLOSE_SOURCE);
            if (sp_ref)
                ObDereferenceObject(sp);
            return status;
        }
        tp_ref = TRUE;
    }
    HANDLE h = nullptr;
    SLOT_WATCH destination = {};
    status = duplicate_handle(sp, source, tp, target ? &h : nullptr, access, attributes, options,
                              KeGetPreviousMode() == UserMode ? &destination : nullptr);
    if (NT_SUCCESS(status) && target) {
        if (KeGetPreviousMode() == UserMode)
            status = KiCopyToUser(target, &h, sizeof(h));
        else
            *target = h;
    }
    if (!finish_watch(&destination, !NT_SUCCESS(status)) && NT_SUCCESS(status))
        status = STATUS_INVALID_HANDLE;
    if (sp_ref)
        ObDereferenceObject(sp);
    if (tp_ref)
        ObDereferenceObject(tp);
    return status;
}

/* -------------------------------------------------------- object apis */

NTSTATUS ObCaptureObjectAttributesBuffered(POBJECT_ATTRIBUTES user, POBJECT_ATTRIBUTES copy, PUNICODE_STRING name,
                                           PWSTR storage, SIZE_T bytes)
{
    *name = (UNICODE_STRING){};
    if (!user) {
        memset(copy, 0, sizeof(*copy));
        return STATUS_SUCCESS;
    }
    if (KeGetPreviousMode() == UserMode) {
        if (!NT_SUCCESS(KiCopyFromUser(copy, user, sizeof(*copy))))
            return STATUS_ACCESS_VIOLATION;
    } else {
        *copy = *user;
    }
    if (copy->ObjectName) {
        NTSTATUS status = KiCaptureUnicodeStringBuffered(name, copy->ObjectName, storage, bytes);
        if (!NT_SUCCESS(status))
            return status;
        copy->ObjectName = name;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS capture_attributes(POBJECT_ATTRIBUTES user, POBJECT_ATTRIBUTES copy, PUNICODE_STRING name)
{
    return ObCaptureObjectAttributesBuffered(user, copy, name, nullptr, 0);
}

NTSTATUS ObCaptureObjectAttributes(POBJECT_ATTRIBUTES user, POBJECT_ATTRIBUTES copy, PUNICODE_STRING name)
{
    return capture_attributes(user, copy, name);
}

NTSTATUS ObStoreHandle(PHANDLE user_handle, HANDLE handle)
{
    if (KeGetPreviousMode() == UserMode) {
        NTSTATUS status = KiCopyToUser(user_handle, &handle, sizeof(handle));
        if (!NT_SUCCESS(status))
            NtClose(handle);
        return status;
    }
    *user_handle = handle;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI NtCreateDirectoryObject(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING name;
    NTSTATUS status = capture_attributes(attributes, &oa, &name);
    if (!NT_SUCCESS(status))
        return status;
    POBJECT_DIRECTORY dir;
    status = ObCreateObject(ObDirectoryType, &oa, KeGetPreviousMode(), sizeof(OBJECT_DIRECTORY), (PVOID *)&dir);
    if (NT_SUCCESS(status)) {
        memset(dir, 0, sizeof(*dir));
        HANDLE h;
        status = ObInsertObjectNamed(dir, &oa, access, KeGetPreviousMode(), &h);
        if (NT_SUCCESS(status))
            status = ObStoreHandle(handle, h) == STATUS_SUCCESS ? status : STATUS_ACCESS_VIOLATION;
    }
    KiFreeCapturedString(&name);
    return status;
}

NTSTATUS NTAPI NtOpenDirectoryObject(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING name;
    NTSTATUS status = capture_attributes(attributes, &oa, &name);
    if (!NT_SUCCESS(status))
        return status;
    HANDLE h;
    status = ObOpenObjectByName(&oa, ObDirectoryType, KeGetPreviousMode(), nullptr, access, nullptr, &h);
    if (NT_SUCCESS(status))
        status = ObStoreHandle(handle, h);
    KiFreeCapturedString(&name);
    return status;
}

NTSTATUS NTAPI NtOpenSymbolicLinkObject(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING name;
    NTSTATUS status = capture_attributes(attributes, &oa, &name);
    if (!NT_SUCCESS(status))
        return status;
    oa.Attributes |= OBJ_OPENLINK;
    HANDLE h;
    status = ObOpenObjectByName(&oa, ObSymbolicLinkType, KeGetPreviousMode(), nullptr, access, nullptr, &h);
    if (NT_SUCCESS(status))
        status = ObStoreHandle(handle, h);
    KiFreeCapturedString(&name);
    return status;
}

NTSTATUS NTAPI NtCreateSymbolicLinkObject(PHANDLE handle, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes,
                                          PUNICODE_STRING target)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING name, captured;
    NTSTATUS status = capture_attributes(attributes, &oa, &name);
    if (!NT_SUCCESS(status))
        return status;
    status = KiCaptureUnicodeString(&captured, target);
    if (!NT_SUCCESS(status)) {
        KiFreeCapturedString(&name);
        return status;
    }
    POBJECT_SYMBOLIC_LINK link;
    status = ObCreateObject(ObSymbolicLinkType, &oa, KeGetPreviousMode(), sizeof(OBJECT_SYMBOLIC_LINK), (PVOID *)&link);
    if (NT_SUCCESS(status)) {
        /* the link owns its target. ObCreateObject left the body uninitialized. */
        link->Target.Buffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, captured.Length + sizeof(WCHAR), KI_TAG('O', 'b', 'S', 'l'));
        if (!link->Target.Buffer) {
            link->Target.Length = link->Target.MaximumLength = 0;
            ObDereferenceObject(link);
            status = STATUS_INSUFFICIENT_RESOURCES;
        } else {
            if (captured.Length)
                memcpy(link->Target.Buffer, captured.Buffer, captured.Length);
            link->Target.Buffer[captured.Length / sizeof(WCHAR)] = 0;
            link->Target.Length = captured.Length;
            link->Target.MaximumLength = (USHORT)(captured.Length + sizeof(WCHAR));
            HANDLE h;
            status = ObInsertObjectNamed(link, &oa, access, KeGetPreviousMode(), &h);
            if (NT_SUCCESS(status))
                status = ObStoreHandle(handle, h);
        }
    }
    KiFreeCapturedString(&captured);
    KiFreeCapturedString(&name);
    return status;
}

NTSTATUS NTAPI NtMakeTemporaryObject(HANDLE handle)
{
    PVOID object;
    ACCESS_MASK granted;
    NTSTATUS status = ObReferenceHandle(handle, nullptr, KeGetPreviousMode(), &object, &granted);
    if (!NT_SUCCESS(status))
        return status;
    if (KeGetPreviousMode() == UserMode && !(granted & DELETE)) {
        ObDereferenceObject(object);
        return STATUS_ACCESS_DENIED;
    }
    ObMakeTemporaryObject(object);
    ObDereferenceObject(object);
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI NtQuerySymbolicLinkObject(HANDLE handle, PUNICODE_STRING target, PULONG returned)
{
    POBJECT_SYMBOLIC_LINK link;
    NTSTATUS status = ObReferenceHandleFor(handle, SYMBOLIC_LINK_QUERY, ObSymbolicLinkType, KeGetPreviousMode(), &link);
    if (!NT_SUCCESS(status))
        return status;
    UNICODE_STRING out;
    status = KiCopyFromUser(&out, target, sizeof(out));
    if (NT_SUCCESS(status)) {
        ULONG need = link->Target.Length;
        if (returned)
            KiCopyToUser(returned, &need, sizeof(need));
        if (need > out.MaximumLength) {
            status = STATUS_BUFFER_TOO_SMALL;
        } else {
            status = KiCopyToUser(out.Buffer, link->Target.Buffer, need);
            out.Length = (USHORT)need;
            if (NT_SUCCESS(status))
                status = KiCopyToUser(target, &out, sizeof(out));
        }
    }
    ObDereferenceObject(link);
    return status;
}

NTSTATUS NTAPI NtQueryObject(HANDLE handle, OBJECT_INFORMATION_CLASS klass, PVOID info, ULONG length,
                             PULONG returned)
{
    /* windows probes the buffer, then the return length, before it looks at the handle or the class. */
    NTSTATUS status = KiProbeQueryBuffer(info, length, klass == ObjectHandleFlagInformation ? 1 : sizeof(ULONG), TRUE);
    if (NT_SUCCESS(status))
        status = KiProbeReturnLength(returned);
    if (!NT_SUCCESS(status))
        return status;
    /* the table of all types needs no handle. */
    if ((ULONG)klass == 3 /* ObjectTypesInformation */)
        return ObQueryAllTypesInformation(info, length, returned);
    PVOID object;
    status = ObReferenceHandle(handle, nullptr, KeGetPreviousMode(), &object, nullptr);
    if (!NT_SUCCESS(status))
        return status;
    if (klass == ObjectNameInformation) {
        UNICODE_STRING name = {};
        PWSTR buf = ExAllocatePool2(POOL_FLAG_NON_PAGED, 1024 * sizeof(WCHAR), KI_TAG('O', 'b', 'N', 'm'));
        if (!buf) {
            ObDereferenceObject(object);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        if (OBJECT_TO_HEADER(object)->Type == IoFileObjectTypeObject || OBJECT_TO_HEADER(object)->Type == CmKeyType ||
            OBJECT_TO_HEADER(object)->Directory)
            ObpQueryNameString(object, &name, buf, 1024);
        ULONG need = sizeof(OBJECT_NAME_INFORMATION) + name.Length + sizeof(WCHAR);
        if (length < need) {
            status = OBJECT_TO_HEADER(object)->Type == IoFileObjectTypeObject && length >= sizeof(OBJECT_NAME_INFORMATION)
                         ? STATUS_BUFFER_OVERFLOW : STATUS_INFO_LENGTH_MISMATCH;
        } else {
            OBJECT_NAME_INFORMATION oni;
            oni.Name.Length = name.Length;
            oni.Name.MaximumLength = (USHORT)(name.Length + sizeof(WCHAR));
            oni.Name.Buffer = (PWSTR)((PUCHAR)info + sizeof(oni));
            status = KiCopyToUser(info, &oni, sizeof(oni));
            if (NT_SUCCESS(status) && name.Length)
                status = KiCopyToUser(oni.Name.Buffer, name.Buffer, name.Length + sizeof(WCHAR));
        }
        /* the return length is written last, so it wins when it lies inside the buffer. */
        if (returned)
            KiCopyToUser(returned, &need, sizeof(need));
        ExFreePool(buf);
    } else if (klass == ObjectHandleFlagInformation || klass == ObjectBasicInformation) {
        OBJECT_HANDLE_FLAGS flags;
        ACCESS_MASK granted = 0;
        status = handle_flags(handle, &flags, FALSE, &granted);
        struct {
            ULONG Attributes;
            ACCESS_MASK GrantedAccess;
            ULONG HandleCount, PointerCount, PagedPoolCharge, NonPagedPoolCharge, Reserved[3];
            ULONG NameInfoSize, TypeInfoSize, SecurityDescriptorSize;
            LARGE_INTEGER CreationTime;
        } basic = {};
        basic.Attributes = (flags.Inherit ? OBJ_INHERIT : 0) | (flags.ProtectFromClose ? OBJ_PROTECT_CLOSE : 0);
        basic.GrantedAccess = granted;
        basic.HandleCount = (ULONG)OBJECT_TO_HEADER(object)->HandleCount;
        basic.PointerCount = (ULONG)OBJECT_TO_HEADER(object)->PointerCount;
        if (OBJECT_TO_HEADER(object)->Type)
            basic.TypeInfoSize = 0x68 + OBJECT_TO_HEADER(object)->Type->Name.Length + sizeof(WCHAR);
        const void *out = klass == ObjectBasicInformation ? (const void *)&basic : (const void *)&flags;
        ULONG need = klass == ObjectBasicInformation ? sizeof(basic) : sizeof(flags);
        /* the basic form takes its exact length and says nothing of it otherwise. */
        if (klass == ObjectBasicInformation && length != need) {
            ObDereferenceObject(object);
            return STATUS_INFO_LENGTH_MISMATCH;
        }
        if (NT_SUCCESS(status))
            status = length < need ? STATUS_INFO_LENGTH_MISMATCH : KiCopyToUser(info, out, need);
        if (returned && (NT_SUCCESS(status) || status == STATUS_INFO_LENGTH_MISMATCH))
            KiCopyToUser(returned, &need, sizeof(need));
    } else if (klass == ObjectTypeInformation) {
        POBJECT_TYPE type = OBJECT_TO_HEADER(object)->Type;
        struct {
            UNICODE_STRING TypeName;
            ULONG TotalNumberOfObjects, TotalNumberOfHandles, TotalPagedPoolUsage, TotalNonPagedPoolUsage;
            ULONG TotalNamePoolUsage, TotalHandleTableUsage, HighWaterNumberOfObjects, HighWaterNumberOfHandles;
            ULONG HighWaterPagedPoolUsage, HighWaterNonPagedPoolUsage, HighWaterNamePoolUsage;
            ULONG HighWaterHandleTableUsage, InvalidAttributes;
            ULONG GenericMapping[4];
            ULONG ValidAccessMask;
            BOOLEAN SecurityRequired, MaintainHandleCount;
            UCHAR TypeIndex;
            CHAR ReservedByte;
            ULONG PoolType, DefaultPagedPoolCharge, DefaultNonPagedPoolCharge;
        } t = {};
        ULONG need = sizeof(t) + type->Name.Length + sizeof(WCHAR);
        t.TypeName.Length = type->Name.Length;
        t.TypeName.MaximumLength = (USHORT)(type->Name.Length + sizeof(WCHAR));
        t.TypeName.Buffer = (PWSTR)((PUCHAR)info + sizeof(t));
        t.TotalNumberOfObjects = t.HighWaterNumberOfObjects = (ULONG)type->TotalObjects;
        t.TotalNumberOfHandles = t.HighWaterNumberOfHandles = (ULONG)type->TotalHandles;
        t.InvalidAttributes = 0xB0;
        t.ValidAccessMask = type->Init.ValidAccessMask;
        t.TypeIndex = (UCHAR)(type->Index + 2);
        t.PoolType = 0x200;
        if (length < need) {
            status = STATUS_INFO_LENGTH_MISMATCH;
        } else {
            status = KiCopyToUser(info, &t, sizeof(t));
            if (NT_SUCCESS(status))
                status = KiCopyToUser(t.TypeName.Buffer, type->Name.Buffer, type->Name.Length + sizeof(WCHAR));
        }
        if (returned)
            KiCopyToUser(returned, &need, sizeof(need));
    } else {
        status = STATUS_INVALID_INFO_CLASS;
    }
    ObDereferenceObject(object);
    return status;
}

/*
 * ExEnumHandleTable: each handle as windows' HANDLE_TABLE_ENTRY, its object header taken to be 0x30 bytes before the
 * body as windows has it, until the callback returns TRUE. access the callback takes away from the entry is taken
 * from the handle.
 */
typedef struct {
    ULONG64 LowValue;
    ULONG64 HighValue;
} WIN_HANDLE_TABLE_ENTRY;

typedef BOOLEAN(NTAPI *EX_ENUMERATE_HANDLE_ROUTINE)(PHANDLE_TABLE table, WIN_HANDLE_TABLE_ENTRY *entry, HANDLE handle,
                                                    PVOID context);

#define WIN_OBJECT_HEADER_SIZE 0x30
#define WIN_GRANTED_ACCESS_BITS 0x1FFFFFFull

BOOLEAN NTAPI ExEnumHandleTable(PHANDLE_TABLE table, EX_ENUMERATE_HANDLE_ROUTINE routine, PVOID context, PHANDLE found)
{
    if (!table || !routine)
        return FALSE;
    for (ULONG index = 0;; index++) {
        ULONG64 state = ObLockHandleTable(table);
        if (!table->Entries || index >= table->Capacity) {
            ObUnlockHandleTable(table, state);
            return FALSE;
        }
        PVOID object = table->Entries[index].Object;
        ACCESS_MASK access = table->Entries[index].GrantedAccess;
        ULONG attributes = table->Entries[index].Attributes;
        if (object)
            ObReferenceObject(object);
        ObUnlockHandleTable(table, state);
        if (!object)
            continue;
        ULONG64 header = (ULONG64)object - WIN_OBJECT_HEADER_SIZE;
        WIN_HANDLE_TABLE_ENTRY entry;
        entry.LowValue = 1 | ((ULONG64)(attributes & 7) << 17) | ((header >> 4) << 20);
        entry.HighValue = access & WIN_GRANTED_ACCESS_BITS;
        HANDLE handle = INDEX_TO_HANDLE(index);
        BOOLEAN stop = routine(table, &entry, handle, context);
        ACCESS_MASK left = (ACCESS_MASK)(entry.HighValue & WIN_GRANTED_ACCESS_BITS);
        if (left != (access & WIN_GRANTED_ACCESS_BITS)) {
            state = ObLockHandleTable(table);
            if (table->Entries && index < table->Capacity && table->Entries[index].Object == object)
                table->Entries[index].GrantedAccess &= left | ~(ACCESS_MASK)WIN_GRANTED_ACCESS_BITS;
            ObUnlockHandleTable(table, state);
        }
        ObDereferenceObject(object);
        if (stop) {
            if (found)
                *found = handle;
            return TRUE;
        }
    }
}
