#include "wmi.h"

/* Kernel query blocks over device providers. Bound both the provider snapshot and its packed result. */
#define MAX_PROVIDERS 32
#define WMI_MAX_BYTES (1024 * 1024)

typedef struct {
    LIST_ENTRY Links;
    PDEVICE_OBJECT Device;
    EX_RUNDOWN_REF Calls;
    KEVENT Removed;
    LONG References;
    BOOLEAN Removing, Blocked;
    ULONG Id, Count;
    GUID *Guids;
} WMI_PROVIDER;

static LIST_ENTRY g_list = {&g_list, &g_list};
static KSPIN_LOCK g_lock;
static ULONG g_count, g_next_id;
static POBJECT_TYPE g_block_type;

void IopInitializeWmi(void)
{
    OBJECT_TYPE_INITIALIZER init = {};
    init.ValidAccessMask = WMIGUID_QUERY;
    g_block_type = ObCreateObjectType(L"WmiGuid", &init);
}

static WMI_PROVIDER *find_locked(PDEVICE_OBJECT device)
{
    for (PLIST_ENTRY e = g_list.Flink; e != &g_list; e = e->Flink) {
        WMI_PROVIDER *p = CONTAINING_RECORD(e, WMI_PROVIDER, Links);
        if (p->Device == device)
            return p;
    }
    return nullptr;
}

static void release(WMI_PROVIDER *p)
{
    if (__atomic_sub_fetch(&p->References, 1, __ATOMIC_ACQ_REL))
        return;
    ObDereferenceObject(p->Device);
    if (p->Guids)
        ExFreePool(p->Guids);
    ExFreePool(p);
}

static NTSTATUS send(WMI_PROVIDER *p, UCHAR minor, PVOID path, PVOID buffer, ULONG room, PULONG bytes)
{
    PDEVICE_OBJECT top = IoGetAttachedDeviceReference(p->Device);
    *bytes = 0;
    IOP_STACK_REFERENCE *stack_ref;
    NTSTATUS held = IopHoldDeviceStack(p->Device, top, &stack_ref);
    if (!NT_SUCCESS(held)) {
        ObDereferenceObject(top);
        return held;
    }
    PIRP irp = IopAllocateWaitIrp(top);
    if (!irp) {
        IopDropDeviceStack(stack_ref);
        ObDereferenceObject(top);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    PIO_STACK_LOCATION stack = IoGetNextIrpStackLocation(irp);
    stack->MajorFunction = IRP_MJ_SYSTEM_CONTROL;
    stack->MinorFunction = minor;
    stack->Parameters.Others.Argument1 = p->Device;
    stack->Parameters.Others.Argument2 = path;
    stack->Parameters.Others.Argument3 = (PVOID)(ULONG_PTR)room;
    stack->Parameters.Others.Argument4 = buffer;
    NTSTATUS status = IopCallAndWait(top, irp, nullptr);
    if (irp->IoStatus.Information <= room)
        *bytes = (ULONG)irp->IoStatus.Information;
    else
        status = STATUS_DATA_ERROR;
    IoFreeIrp(irp);
    IopDropDeviceStack(stack_ref);
    ObDereferenceObject(top);
    return status;
}

/* Extract only data GUIDs whose query requires no collection or event transitions. */
static NTSTATUS capture_guids(WMI_PROVIDER *p, ULONG action)
{
    ULONG room = PAGE_SIZE;
    for (ULONG attempt = 0; attempt < 3; attempt++) {
        WMIREGINFOW *info = ExAllocatePool2(POOL_FLAG_NON_PAGED, room, WMI_TAG);
        if (!info)
            return STATUS_INSUFFICIENT_RESOURCES;
        ULONG bytes;
        PVOID path = (PVOID)(ULONG_PTR)action;
        NTSTATUS status = send(p, IRP_MN_REGINFO_EX, path, info, room, &bytes);
        if (status == STATUS_NOT_SUPPORTED || status == STATUS_INVALID_DEVICE_REQUEST)
            status = send(p, IRP_MN_REGINFO, path, info, room, &bytes);
        if ((status == STATUS_BUFFER_TOO_SMALL || NT_SUCCESS(status)) && bytes == sizeof(ULONG) &&
            info->BufferSize > room && info->BufferSize <= WMI_MAX_BYTES) {
            room = info->BufferSize;
            ExFreePool(info);
            continue;
        }
        ULONG header = FIELD_OFFSET(WMIREGINFOW, WmiRegGuid);
        if (NT_SUCCESS(status) && (bytes < header || info->BufferSize < header || info->BufferSize > bytes ||
            info->GuidCount > (info->BufferSize - header) / sizeof(WMIREGGUIDW)))
            status = STATUS_DATA_ERROR;
        if (NT_SUCCESS(status) && (info->NextWmiRegInfo || info->GuidCount > 256))
            status = STATUS_NOT_SUPPORTED;
        GUID *guids = nullptr;
        ULONG count = 0;
        if (NT_SUCCESS(status) && info->GuidCount) {
            guids = ExAllocatePool2(POOL_FLAG_NON_PAGED, info->GuidCount * sizeof(GUID), WMI_TAG);
            if (!guids)
                status = STATUS_INSUFFICIENT_RESOURCES;
        }
        if (NT_SUCCESS(status)) {
            for (ULONG i = 0; i < info->GuidCount; i++) {
                ULONG flags = info->WmiRegGuid[i].Flags;
                if (!(flags & (WMIREG_FLAG_EXPENSIVE | WMIREG_FLAG_REMOVE_GUID | WMIREG_FLAG_EVENT_ONLY_GUID | 0x20000)))
                    guids[count++] = info->WmiRegGuid[i].Guid;
            }
            KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
            GUID *old = p->Guids;
            p->Guids = guids;
            p->Count = count;
            KeReleaseSpinLock(&g_lock, irql);
            if (old)
                ExFreePool(old);
        }
        ExFreePool(info);
        return status;
    }
    return STATUS_BUFFER_TOO_SMALL;
}

/* The entry remains discoverable until every call returns, including simultaneous deregistration. */
static NTSTATUS deregister(PDEVICE_OBJECT device)
{
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
    WMI_PROVIDER *p = find_locked(device);
    if (!p) {
        KeReleaseSpinLock(&g_lock, irql);
        return STATUS_NOT_FOUND;
    }
    BOOLEAN first = !p->Removing;
    p->Removing = TRUE;
    __atomic_add_fetch(&p->References, 1, __ATOMIC_RELAXED);
    KeReleaseSpinLock(&g_lock, irql);
    if (first) {
        ExWaitForRundownProtectionRelease(&p->Calls);
        irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
        RemoveEntryList(&p->Links);
        g_count--;
        KeReleaseSpinLock(&g_lock, irql);
        KeSetEvent(&p->Removed, 0, FALSE);
        release(p);
    } else {
        KeWaitForSingleObject(&p->Removed, Executive, KernelMode, FALSE, nullptr);
    }
    release(p);
    return STATUS_SUCCESS;
}

ULONG NTAPI IoWMIDeviceObjectToProviderId(PDEVICE_OBJECT device)
{
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
    WMI_PROVIDER *p = find_locked(device);
    ULONG id = p ? p->Id : 0;
    KeReleaseSpinLock(&g_lock, irql);
    return id;
}

NTSTATUS NTAPI IoWMIRegistrationControl(PDEVICE_OBJECT device, ULONG action)
{
    if (!device || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    if (action == WMIREG_ACTION_DEREGISTER)
        return deregister(device);
    if (action != WMIREG_ACTION_REGISTER && action != WMIREG_ACTION_BLOCK_IRPS)
        return STATUS_NOT_SUPPORTED;
    WMI_PROVIDER *p = nullptr;
    if (action == WMIREG_ACTION_REGISTER) {
        p = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*p), WMI_TAG);
        if (!p)
            return STATUS_INSUFFICIENT_RESOURCES;
        p->Device = device;
        ObReferenceObject(device);
        p->References = 1;
        KeInitializeEvent(&p->Removed, NotificationEvent, FALSE);
        ExInitializeRundownProtection(&p->Calls);
    }
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
    WMI_PROVIDER *old = find_locked(device);
    NTSTATUS status = STATUS_SUCCESS;
    if (action == WMIREG_ACTION_BLOCK_IRPS) {
        if (old)
            old->Blocked = TRUE;
        else
            status = STATUS_NOT_FOUND;
    } else if (__atomic_load_n(&device->DriverObject->Flags, __ATOMIC_ACQUIRE) & 1) {
        status = STATUS_DELETE_PENDING;
    } else if (old) {
        status = STATUS_OBJECT_NAME_COLLISION;
    } else if (g_count >= MAX_PROVIDERS || g_next_id == ~0u) {
        status = STATUS_QUOTA_EXCEEDED;
    } else {
        ExAcquireRundownProtection(&p->Calls);
        p->Id = ++g_next_id;
        InsertTailList(&g_list, &p->Links);
        g_count++;
    }
    KeReleaseSpinLock(&g_lock, irql);
    if (p && NT_SUCCESS(status)) {
        status = capture_guids(p, WMIREGISTER);
        /* Claim failed registration before releasing its call. A new registration of the
           same device can only appear after this exact record is removed. */
        irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
        BOOLEAN retire = !NT_SUCCESS(status) && !p->Removing;
        if (retire)
            p->Removing = TRUE;
        KeReleaseSpinLock(&g_lock, irql);
        ExReleaseRundownProtection(&p->Calls);
        if (retire) {
            ExWaitForRundownProtectionRelease(&p->Calls);
            irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
            RemoveEntryList(&p->Links);
            g_count--;
            KeReleaseSpinLock(&g_lock, irql);
            KeSetEvent(&p->Removed, 0, FALSE);
            release(p);
        }
    } else if (p) {
        release(p);
    }
    return status;
}

void IopDrainWmiDriver(PDRIVER_OBJECT driver)
{
    for (;;) {
        PDEVICE_OBJECT device = nullptr;
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
        for (PLIST_ENTRY e = g_list.Flink; e != &g_list; e = e->Flink) {
            WMI_PROVIDER *p = CONTAINING_RECORD(e, WMI_PROVIDER, Links);
            if (p->Device->DriverObject == driver) {
                device = p->Device;
                ObReferenceObject(device);
                break;
            }
        }
        KeReleaseSpinLock(&g_lock, irql);
        if (!device)
            return;
        deregister(device);
        ObDereferenceObject(device);
    }
}

static ULONG providers(const GUID *guid, WMI_PROVIDER **out)
{
    ULONG count = 0;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
    for (PLIST_ENTRY e = g_list.Flink; e != &g_list; e = e->Flink) {
        WMI_PROVIDER *p = CONTAINING_RECORD(e, WMI_PROVIDER, Links);
        if (p->Removing || p->Blocked)
            continue;
        for (ULONG i = 0; i < p->Count; i++) {
            if (!memcmp(&p->Guids[i], guid, sizeof(*guid))) {
                __atomic_add_fetch(&p->References, 1, __ATOMIC_RELAXED);
                out[count++] = p;
                break;
            }
        }
    }
    KeReleaseSpinLock(&g_lock, irql);
    return count;
}

/* Driver DDI at PASSIVE_LEVEL. Parameters are kernel buffers, independent of
   the thread's PreviousMode. Blocks provide query access to registered data GUIDs. */
NTSTATUS NTAPI IoWMIOpenBlock(const GUID *guid, ULONG access, PVOID *object)
{
    if (!guid || !object)
        return STATUS_INVALID_PARAMETER;
    *object = nullptr;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || access != WMIGUID_QUERY)
        return STATUS_ACCESS_DENIED;
    if (!g_block_type)
        return STATUS_INSUFFICIENT_RESOURCES;
    WMI_PROVIDER *list[MAX_PROVIDERS];
    ULONG count = providers(guid, list);
    for (ULONG i = 0; i < count; i++)
        release(list[i]);
    if (!count)
        return STATUS_WMI_GUID_NOT_FOUND_;
    NTSTATUS status = ObCreateObject(g_block_type, nullptr, KernelMode, sizeof(GUID), object);
    if (NT_SUCCESS(status))
        memcpy(*object, guid, sizeof(GUID));
    return status;
}

/* Validate instance offsets against this one provider's node before chaining or publishing it. */
static BOOLEAN valid_name(const UCHAR *bytes, ULONG size, ULONG at)
{
    if ((at & 1) || at > size - sizeof(USHORT))
        return FALSE;
    USHORT length = *(const USHORT *)(bytes + at);
    return !(length & 1) && length <= size - at - sizeof(USHORT);
}

static BOOLEAN valid_snapshot(WNODE_HEADER *w, ULONG bytes, const GUID *guid, PCUNICODE_STRING name)
{
    if (bytes < 0x40 || w->BufferSize != bytes || w->Linkage || memcmp(guid, &w->Guid, sizeof(*guid)))
        return FALSE;
    const UCHAR *data = (const UCHAR *)w;
    const ULONG *fields = (const ULONG *)(w + 1);
    if (name) {
        if (!(w->Flags & WNODE_FLAG_SINGLE_INSTANCE) || fields[0] < 0x40 || !valid_name(data, bytes, fields[0]) ||
            fields[2] < 0x40 || fields[2] > bytes || fields[3] > bytes - fields[2])
            return FALSE;
        USHORT length = *(const USHORT *)(data + fields[0]);
        return length == name->Length && (!length || !_wcsnicmp((PCWSTR)(data + fields[0] + sizeof(USHORT)),
                                                                name->Buffer, length / sizeof(WCHAR)));
    }
    ULONG offset = fields[0], count = fields[1], names = fields[2];
    if (!(w->Flags & WNODE_FLAG_ALL_DATA) || offset < 0x40 || offset > bytes)
        return FALSE;
    if (names) {
        if (names < 0x40 || (names & 3) || names > bytes || count > (bytes - names) / sizeof(ULONG))
            return FALSE;
        const ULONG *table = (const ULONG *)(data + names);
        for (ULONG i = 0; i < count; i++)
            if (!valid_name(data, bytes, table[i]))
                return FALSE;
    }
    if (w->Flags & 0x10) /* WNODE_FLAG_FIXED_INSTANCE_SIZE */
        return !count || fields[3] <= (bytes - offset) / count;
    if (count > (bytes - 0x3c) / (2 * sizeof(ULONG)))
        return FALSE;
    for (ULONG i = 0; i < count; i++) {
        ULONG at = fields[3 + 2 * i], length = fields[4 + 2 * i];
        if (at < offset || at > bytes || length > bytes - at)
            return FALSE;
    }
    return TRUE;
}

static NTSTATUS query(PVOID object, PCUNICODE_STRING name, PULONG size, PVOID buffer)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_ACCESS_DENIED;
    if (!object || !size || !g_block_type || OBJECT_TO_HEADER(object)->Type != g_block_type ||
        (name && ((name->Length & 1) || name->Length > name->MaximumLength || (name->Length && !name->Buffer))))
        return STATUS_INVALID_PARAMETER;
    ULONG capacity = buffer ? *size : 0;
    *size = 0;
    ULONG base = name ? (0x40u + sizeof(USHORT) + name->Length + 7) & ~7u : 0x48;
    ULONG room = capacity < base ? base : capacity > WMI_MAX_BYTES ? WMI_MAX_BYTES : capacity;
    PUCHAR snapshot = ExAllocatePool2(POOL_FLAG_NON_PAGED, room, WMI_TAG);
    if (!snapshot)
        return STATUS_INSUFFICIENT_RESOURCES;
    WMI_PROVIDER *list[MAX_PROVIDERS];
    ULONG count = providers(object, list);
    NTSTATUS status = count ? STATUS_WMI_INSTANCE_NOT_FOUND_ : STATUS_WMI_GUID_NOT_FOUND_;
    ULONG used = 0;
    WNODE_HEADER *previous = nullptr;
    for (ULONG i = 0; i < count; i++) {
        /* Query each provider once. Even after a short result, obtain the other providers' sizes. */
        ULONG at = (used + 7) & ~7u;
        ULONG available = at <= room && room - at >= base ? room - at : base;
        BOOLEAN scratch = at > room || room - at < base;
        WNODE_HEADER *w = scratch ? ExAllocatePool2(POOL_FLAG_NON_PAGED, base, WMI_TAG) : (WNODE_HEADER *)(snapshot + at);
        if (!w) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        memset(w, 0, available);
        w->BufferSize = available;
        w->Guid = *(GUID *)object;
        w->ProviderId = list[i]->Id;
        w->Flags = name ? WNODE_FLAG_SINGLE_INSTANCE : WNODE_FLAG_ALL_DATA;
        if (name) {
            PULONG fields = (PULONG)(w + 1);
            fields[0] = 0x40;
            fields[2] = base;
            *(PUSHORT)((PUCHAR)w + 0x40) = name->Length;
            if (name->Length)
                memcpy((PUCHAR)w + 0x42, name->Buffer, name->Length);
        }
        ULONG bytes;
        GUID guid = *(GUID *)object;
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_lock);
        BOOLEAN active = !list[i]->Removing && !list[i]->Blocked && ExAcquireRundownProtection(&list[i]->Calls);
        KeReleaseSpinLock(&g_lock, irql);
        if (active) {
            status = send(list[i], name ? IRP_MN_QUERY_SINGLE_INSTANCE : IRP_MN_QUERY_ALL_DATA,
                          &guid, w, available, &bytes);
            ExReleaseRundownProtection(&list[i]->Calls);
        } else {
            status = STATUS_WMI_INSTANCE_NOT_FOUND_;
        }
        if (status == STATUS_WMI_INSTANCE_NOT_FOUND_) {
            if (scratch)
                ExFreePool(w);
            status = used ? STATUS_SUCCESS : STATUS_WMI_INSTANCE_NOT_FOUND_;
            continue;
        }
        if (NT_SUCCESS(status)) {
            if (bytes < sizeof(*w) || w->BufferSize > bytes || w->Flags & WNODE_FLAG_INTERNAL)
                status = STATUS_DATA_ERROR;
            else if (w->Flags & WNODE_FLAG_TOO_SMALL) {
                if (bytes < FIELD_OFFSET(WNODE_TOO_SMALL, SizeNeeded) + sizeof(ULONG) ||
                    ((WNODE_TOO_SMALL *)w)->SizeNeeded <= available)
                    status = STATUS_DATA_ERROR;
                else
                    bytes = ((WNODE_TOO_SMALL *)w)->SizeNeeded;
            } else if (!valid_snapshot(w, bytes, object, name)) {
                status = STATUS_DATA_ERROR;
            } else if (at <= room && bytes <= room - at) {
                WNODE_HEADER *captured = (WNODE_HEADER *)(snapshot + at);
                if (scratch)
                    memcpy(captured, w, bytes);
                captured->Linkage = 0;
                if (previous) {
                    memset(snapshot + used, 0, at - used);
                    previous->Linkage = (ULONG)((PUCHAR)captured - (PUCHAR)previous);
                }
                previous = captured;
            }
            if (NT_SUCCESS(status)) {
                if (bytes > WMI_MAX_BYTES - at)
                    status = STATUS_QUOTA_EXCEEDED;
                else
                    used = at + bytes;
            }
        }
        if (scratch)
            ExFreePool(w);
        if (name || !NT_SUCCESS(status))
            break;
    }
    for (ULONG i = 0; i < count; i++)
        release(list[i]);
    if (NT_SUCCESS(status)) {
        *size = used;
        if (used > capacity)
            status = STATUS_BUFFER_TOO_SMALL;
        else if (used)
            memcpy(buffer, snapshot, used);
    }
    ExFreePool(snapshot);
    return status;
}

NTSTATUS NTAPI IoWMIQuerySingleInstance(PVOID object, PUNICODE_STRING name, PULONG size, PVOID buffer)
{
    return name ? query(object, name, size, buffer) : STATUS_INVALID_PARAMETER;
}

NTSTATUS NTAPI IoWMIQueryAllData(PVOID object, PULONG size, PVOID buffer)
{
    return query(object, nullptr, size, buffer);
}
