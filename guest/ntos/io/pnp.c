/*
 * plug and play, as much of it as user mode sees: a tree of device nodes
 * named by instance id, their properties in the registry's Enum keys where
 * windows keeps them, and their device interfaces as symbolic links in
 * \GLOBAL?? named the windows way. mime's drivers add and remove devices;
 * cfgmgr32 reads the tree through NtPlugPlayControl with mime's own
 * requests.
 */
#define MIME_KERNEL_PNP
#include "../cm/cm.h"
#include <mime/pnp.h>

#define INSTANCE_CHARS 200
#define LINK_CHARS 260
#define REFERENCE_CHARS 32

typedef enum { PnpStarted, PnpQueryStop, PnpStopped, PnpQueryRemove, PnpSurpriseRemoved } PNP_IO_STATE;

typedef struct DEVNODE {
    LIST_ENTRY Links;
    struct DEVNODE *Parent;
    BOOLEAN Removing;
    PDEVICE_OBJECT Endpoint;
    PNP_IO_STATE State;
    PNP_IO_STATE BeforeRemove;
    WCHAR Instance[INSTANCE_CHARS];
    LIST_ENTRY Interfaces;
} DEVNODE;

typedef struct DEVINTERFACE {
    LIST_ENTRY Links;
    GUID Class;
    WCHAR Link[LINK_CHARS]; /* the name in \GLOBAL??. */
    WCHAR Reference[REFERENCE_CHARS]; /* the reference string, which ends the interface path. */
} DEVINTERFACE;

/*
 * tree changes bump a generation, and a program waits for a generation other than the one it saw. each generation
 * has its own event, signaled when the next one begins, so a change between a look and a wait is never lost.
 */
typedef struct PNP_EPOCH {
    KEVENT Event;
    LONG Refs;
} PNP_EPOCH;

static LIST_ENTRY g_devnodes = {&g_devnodes, &g_devnodes};
static KGUARDED_MUTEX g_lock;

static ULONG g_generation = 1;
static PNP_EPOCH *g_epoch;

void IopInitializePnpTree(void)
{
    KeInitializeGuardedMutex(&g_lock);
}

static void lock(void)
{
    KeAcquireGuardedMutex(&g_lock);
}

static void unlock(void)
{
    KeReleaseGuardedMutex(&g_lock);
}

static void epoch_release(PNP_EPOCH *e)
{
    if (__atomic_sub_fetch(&e->Refs, 1, __ATOMIC_ACQ_REL) == 0)
        ExFreePool(e);
}

/* lock held. wakes the programs waiting for a change. */
static void changed(void)
{
    g_generation++;
    PNP_EPOCH *old = g_epoch;
    g_epoch = nullptr;
    if (old) {
        KeSetEvent(&old->Event, IO_NO_INCREMENT, FALSE);
        epoch_release(old);
    }
}

static BOOLEAN same(PCWSTR a, PCWSTR b)
{
    return !_wcsicmp(a, b);
}

static DEVNODE *find(PCWSTR instance)
{
    for (LIST_ENTRY *e = g_devnodes.Flink; e != &g_devnodes; e = e->Flink) {
        DEVNODE *d = CONTAINING_RECORD(e, DEVNODE, Links);
        if (same(d->Instance, instance))
            return d;
    }
    return nullptr;
}

/* ------------------------------------------------------------------ the registry */

/* REG_SZ, or REG_MULTI_SZ when the value ends in two nulls. */
static void set_value(CM_NODE *key, PCWSTR name, PCWSTR value, BOOLEAN multi)
{
    if (!value)
        return;
    SIZE_T chars = 0;
    if (multi) {
        while (value[chars] || value[chars + 1])
            chars++;
        chars += 2;
    } else {
        chars = wcslen(value) + 1;
    }
    CmpSetValue(key, name, (ULONG)wcslen(name), multi ? REG_MULTI_SZ : REG_SZ, value, (ULONG)(chars * sizeof(WCHAR)));
}

/* ------------------------------------------------------------------ devices */

/* adds a device under its parent, with the properties windows' installers would leave in its Enum key. */
NTSTATUS IopPnpAddEndpoint(PCWSTR instance, PCWSTR parent, const MIME_DEVICE_PROPERTIES *props, PDEVICE_OBJECT endpoint)
{
    if (wcslen(instance) >= INSTANCE_CHARS)
        return STATUS_NAME_TOO_LONG;
    WCHAR path[INSTANCE_CHARS + 64] = L"\\REGISTRY\\MACHINE\\SYSTEM\\CurrentControlSet\\Enum\\";
    wcscat(path, instance);
    DEVNODE *d = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*d), KI_TAG('P', 'n', 'p', 'D'));
    if (!d)
        return STATUS_INSUFFICIENT_RESOURCES;
    memset(d, 0, sizeof(*d));
    memcpy(d->Instance, instance, (wcslen(instance) + 1) * sizeof(WCHAR));
    InitializeListHead(&d->Interfaces);
    lock();
    if (find(d->Instance)) {
        unlock();
        ExFreePool(d);
        return STATUS_OBJECT_NAME_COLLISION;
    }
    CM_NODE *key = CmpOpenPath(path, TRUE);
    if (!key) {
        unlock();
        ExFreePool(d);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    set_value(key, L"DeviceDesc", props->DeviceDesc, FALSE);
    set_value(key, L"HardwareID", props->HardwareIds, TRUE);
    set_value(key, L"CompatibleIDs", props->CompatibleIds, TRUE);
    set_value(key, L"Class", props->Class, FALSE);
    set_value(key, L"ClassGUID", props->ClassGuid, FALSE);
    set_value(key, L"Mfg", props->Manufacturer, FALSE);
    set_value(key, L"Service", props->Service, FALSE);
    set_value(key, L"LocationInformation", props->Location, FALSE);
    set_value(key, L"ContainerID", props->ContainerId, FALSE);
    set_value(key, L"FriendlyName", props->FriendlyName, FALSE);
    d->Parent = parent ? find(parent) : nullptr;
    d->Endpoint = endpoint;
    if (endpoint)
        ObReferenceObject(endpoint);
    InsertTailList(&g_devnodes, &d->Links);
    changed();
    unlock();
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI MimePnpAddDevice(PCWSTR instance, PCWSTR parent, const MIME_DEVICE_PROPERTIES *props)
{
    return IopPnpAddEndpoint(instance, parent, props, nullptr);
}

/* The endpoint driver serializes requests and transitions using its device mutex. */
BOOLEAN IopPnpEndpointStarted(PCWSTR instance, PDEVICE_OBJECT endpoint)
{
    lock();
    DEVNODE *d = find(instance);
    BOOLEAN started = d && d->Endpoint == endpoint && d->State == PnpStarted;
    unlock();
    return started;
}

/* Publish under the same lock that removes this endpoint's devnode. */
NTSTATUS IopPnpRegisterPowerFramework(PDEVICE_OBJECT endpoint, struct FX_DEVICE *device)
{
    NTSTATUS status = STATUS_NO_SUCH_DEVICE;
    BOOLEAN managed = FALSE;
    lock();
    for (PLIST_ENTRY link = g_devnodes.Flink; link != &g_devnodes; link = link->Flink) {
        DEVNODE *node = CONTAINING_RECORD(link, DEVNODE, Links);
        if (node->Endpoint != endpoint)
            continue;
        managed = TRUE;
        if (!node->Removing && node->State == PnpStarted)
            status = PopPublishFxDevice(device);
        break;
    }
    if (!managed) {
        ULONG64 state = KiAcquireDispatcherLock();
        if (IopPdoStarted(endpoint))
            status = PopPublishFxDevice(device);
        KiReleaseDispatcherLock(state);
    }
    unlock();
    return status;
}

NTSTATUS IopPnpEndpointTransition(PCWSTR instance, PDEVICE_OBJECT endpoint, UCHAR minor, BOOLEAN busy)
{
    lock();
    DEVNODE *d = find(instance);
    NTSTATUS status = STATUS_INVALID_DEVICE_STATE;
    if (!d || d->Endpoint != endpoint) {
        status = STATUS_NO_SUCH_DEVICE;
    } else {
        PNP_IO_STATE state = d->State;
        switch (minor) {
        case 0: /* START_DEVICE */
            if (state == PnpStopped || state == PnpStarted)
                d->State = PnpStarted, status = STATUS_SUCCESS;
            break;
        case 1: /* QUERY_REMOVE_DEVICE */
            if (state == PnpStarted || state == PnpStopped) {
                if (busy)
                    status = STATUS_DEVICE_BUSY;
                else {
                    d->BeforeRemove = state;
                    d->State = PnpQueryRemove;
                    status = STATUS_SUCCESS;
                }
            }
            break;
        case 3: /* CANCEL_REMOVE_DEVICE */
            if (state == PnpQueryRemove)
                d->State = d->BeforeRemove, status = STATUS_SUCCESS;
            break;
        case 4: /* STOP_DEVICE */
            if (state == PnpQueryStop && !busy)
                d->State = PnpStopped, status = STATUS_SUCCESS;
            break;
        case 5: /* QUERY_STOP_DEVICE */
            if (state == PnpStarted && !busy)
                d->State = PnpQueryStop, status = STATUS_SUCCESS;
            else if (busy)
                status = STATUS_DEVICE_BUSY;
            break;
        case 6: /* CANCEL_STOP_DEVICE */
            if (state == PnpQueryStop)
                d->State = PnpStarted, status = STATUS_SUCCESS;
            break;
        case 0x17: /* SURPRISE_REMOVAL */
            PopRemoveFxEndpoint(endpoint);
            d->State = PnpSurpriseRemoved;
            status = STATUS_SUCCESS;
            break;
        default:
            status = STATUS_NOT_SUPPORTED;
        }
        if (d->State != state)
            changed();
    }
    unlock();
    return status;
}

static void remove_interface(DEVINTERFACE *i)
{
    WCHAR path[LINK_CHARS + 16] = L"\\GLOBAL??\\";
    wcscat(path, i->Link);
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, path);
    IoDeleteSymbolicLink(&name);
    RemoveEntryList(&i->Links);
    ExFreePool(i);
}

/* removes a device and its children; like windows, their Enum keys stay. */
void NTAPI MimePnpRemoveDevice(PCWSTR instance)
{
    lock();
    DEVNODE *d = find(instance);
    if (d) {
        LIST_ENTRY removed;
        InitializeListHead(&removed);
        d->Removing = TRUE;
        /* Nodes are appended after their parent. Hold all removed nodes until the scan finishes. */
        for (PLIST_ENTRY e = &d->Links; e != &g_devnodes;) {
            DEVNODE *node = CONTAINING_RECORD(e, DEVNODE, Links);
            e = e->Flink;
            if (node == d || (node->Parent && node->Parent->Removing)) {
                node->Removing = TRUE;
                RemoveEntryList(&node->Links);
                InsertTailList(&removed, &node->Links);
            }
        }
        while (!IsListEmpty(&removed)) {
            DEVNODE *node = CONTAINING_RECORD(RemoveTailList(&removed), DEVNODE, Links);
            while (!IsListEmpty(&node->Interfaces))
                remove_interface(CONTAINING_RECORD(node->Interfaces.Flink, DEVINTERFACE, Links));
            if (node->Endpoint) {
                PopRemoveFxEndpoint(node->Endpoint);
                ObDereferenceObject(node->Endpoint);
            }
            ExFreePool(node);
        }
        changed();
    }
    unlock();
}

/*
 * windows names an interface by its instance id with # for \, then the class in braces, lowercase as device paths
 * show it. a reference string follows the path after a backslash: it is not part of the link, it is the name the
 * device is opened with.
 */
NTSTATUS NTAPI MimePnpAddInterfaceRef(PCWSTR instance, const GUID *klass, PCWSTR device, PCWSTR reference)
{
    if (reference && wcslen(reference) >= REFERENCE_CHARS)
        return STATUS_NAME_TOO_LONG;
    lock();
    DEVNODE *d = find(instance);
    if (!d) {
        unlock();
        return STATUS_NO_SUCH_DEVICE;
    }
    DEVINTERFACE *i = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*i), KI_TAG('P', 'n', 'p', 'I'));
    if (!i) {
        unlock();
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    memset(i, 0, sizeof(*i));
    i->Class = *klass;
    if (reference)
        wcscpy(i->Reference, reference);
    SIZE_T n = 0;
    for (PCWSTR p = instance; *p && n < LINK_CHARS - 40; p++)
        i->Link[n++] = *p == L'\\' ? L'#' : (WCHAR)towlower(*p);
    _snwprintf(i->Link + n, LINK_CHARS - n, L"#{%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}",
                        klass->Data1, klass->Data2, klass->Data3, klass->Data4[0], klass->Data4[1], klass->Data4[2],
                        klass->Data4[3], klass->Data4[4], klass->Data4[5], klass->Data4[6], klass->Data4[7]);
    WCHAR path[LINK_CHARS + 16] = L"\\GLOBAL??\\";
    wcscat(path, i->Link);
    UNICODE_STRING link, target;
    RtlInitUnicodeString(&link, path);
    RtlInitUnicodeString(&target, device);
    NTSTATUS status = IoCreateSymbolicLink(&link, &target);
    if (NT_SUCCESS(status)) {
        InsertTailList(&d->Interfaces, &i->Links);
        changed();
    } else {
        ExFreePool(i);
    }
    unlock();
    return status;
}

NTSTATUS NTAPI MimePnpAddInterface(PCWSTR instance, const GUID *klass, PCWSTR device)
{
    return MimePnpAddInterfaceRef(instance, klass, device, nullptr);
}

/* Capture a kernel-style multi-string from one generation of the device tree. */
NTSTATUS NTAPI IoGetDeviceInterfaces(const GUID *klass, PDEVICE_OBJECT endpoint, ULONG flags, PWSTR *list)
{
    if (!klass || !list || flags & ~1u)
        return STATUS_INVALID_PARAMETER;
    *list = nullptr;
    lock();
    SIZE_T chars = 1;
    PWSTR buffer = nullptr;
    for (ULONG pass = 0; pass < 2; pass++) {
        PWSTR at = buffer;
        for (PLIST_ENTRY e = g_devnodes.Flink; e != &g_devnodes; e = e->Flink) {
            DEVNODE *d = CONTAINING_RECORD(e, DEVNODE, Links);
            if ((endpoint && endpoint != d->Endpoint) ||
                (!(flags & 1) && (d->State == PnpStopped || d->State == PnpSurpriseRemoved)))
                continue;
            for (PLIST_ENTRY f = d->Interfaces.Flink; f != &d->Interfaces; f = f->Flink) {
                DEVINTERFACE *i = CONTAINING_RECORD(f, DEVINTERFACE, Links);
                if (memcmp(klass, &i->Class, sizeof(*klass)))
                    continue;
                SIZE_T n = wcslen(i->Link), ref = wcslen(i->Reference);
                if (!pass) {
                    chars += 5 + n + (ref ? ref + 1 : 0);
                    continue;
                }
                memcpy(at, L"\\??\\", 4 * sizeof(WCHAR));
                at += 4;
                memcpy(at, i->Link, n * sizeof(WCHAR));
                at += n;
                if (ref) {
                    *at++ = L'\\';
                    memcpy(at, i->Reference, ref * sizeof(WCHAR));
                    at += ref;
                }
                *at++ = 0;
            }
        }
        if (pass) {
            *at = 0;
        } else {
            buffer = ExAllocatePool2(POOL_FLAG_PAGED, chars * sizeof(WCHAR), KI_TAG('P','n','p','L'));
            if (!buffer)
                break;
        }
    }
    unlock();
    *list = buffer;
    return buffer ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

/* ------------------------------------------------------------------ NtPlugPlayControl */

/* appends a string to a multi-sz, counting what it needs past the end. */
static void append(MIME_PNP_REQUEST *r, ULONG capacity, ULONG *at, PCWSTR prefix, PCWSTR s)
{
    SIZE_T p = prefix ? wcslen(prefix) : 0, n = wcslen(s);
    if (*at + p + n + 1 < capacity) {
        if (p)
            memcpy(r->Out + *at, prefix, p * sizeof(WCHAR));
        memcpy(r->Out + *at + p, s, (n + 1) * sizeof(WCHAR));
    }
    *at += (ULONG)(p + n + 1);
}

/* \\?\, the link, then a backslash and the reference string. */
static void append_path(MIME_PNP_REQUEST *r, ULONG capacity, ULONG *at, const DEVINTERFACE *i)
{
    SIZE_T prefix = 4, n = wcslen(i->Link), ref = i->Reference[0] ? wcslen(i->Reference) + 1 : 0;
    if (*at + prefix + n + ref + 1 < capacity) {
        memcpy(r->Out + *at, L"\\\\?\\", prefix * sizeof(WCHAR));
        memcpy(r->Out + *at + prefix, i->Link, n * sizeof(WCHAR));
        if (ref) {
            r->Out[*at + prefix + n] = L'\\';
            memcpy(r->Out + *at + prefix + n + 1, i->Reference, (ref - 1) * sizeof(WCHAR));
        }
        r->Out[*at + prefix + n + ref] = 0;
    }
    *at += (ULONG)(prefix + n + ref + 1);
}

/* path has no \\?\ prefix. */
static BOOLEAN path_matches(const DEVINTERFACE *i, PCWSTR path)
{
    SIZE_T n = wcslen(i->Link);
    if (_wcsnicmp(path, i->Link, n))
        return FALSE;
    if (!i->Reference[0])
        return path[n] == 0;
    return path[n] == L'\\' && same(path + n + 1, i->Reference);
}

static NTSTATUS answer(MIME_PNP_REQUEST *r, ULONG capacity, MIME_PNP_CLASS klass)
{
    ULONG at = 0;
    switch (klass) {
    case MIME_PNP_LIST_INTERFACES:
        /* the interface paths of a class, for one device or all. */
        for (LIST_ENTRY *e = g_devnodes.Flink; e != &g_devnodes; e = e->Flink) {
            DEVNODE *d = CONTAINING_RECORD(e, DEVNODE, Links);
            if (r->Instance[0] && !same(d->Instance, r->Instance))
                continue;
            for (LIST_ENTRY *f = d->Interfaces.Flink; f != &d->Interfaces; f = f->Flink) {
                DEVINTERFACE *i = CONTAINING_RECORD(f, DEVINTERFACE, Links);
                if (r->Flags || !memcmp(&i->Class, &r->Class, sizeof(GUID)))
                    append_path(r, capacity, &at, i);
            }
        }
        break;
    case MIME_PNP_LIST_DEVICES:
        for (LIST_ENTRY *e = g_devnodes.Flink; e != &g_devnodes; e = e->Flink)
            append(r, capacity, &at, nullptr, CONTAINING_RECORD(e, DEVNODE, Links)->Instance);
        break;
    case MIME_PNP_INTERFACE_DEVICE: {
        /* the device and class of an interface path, with or without \\?\. */
        PCWSTR path = r->Instance;
        if (!wcsncmp(path, L"\\\\?\\", 4) || !wcsncmp(path, L"\\??\\", 4))
            path += 4;
        for (LIST_ENTRY *e = g_devnodes.Flink; e != &g_devnodes; e = e->Flink) {
            DEVNODE *d = CONTAINING_RECORD(e, DEVNODE, Links);
            for (LIST_ENTRY *f = d->Interfaces.Flink; f != &d->Interfaces; f = f->Flink) {
                DEVINTERFACE *i = CONTAINING_RECORD(f, DEVINTERFACE, Links);
                if (path_matches(i, path)) {
                    r->Class = i->Class;
                    append(r, capacity, &at, nullptr, d->Instance);
                    goto done;
                }
            }
        }
        return STATUS_NO_SUCH_DEVICE;
    }
    case MIME_PNP_RELATED: {
        DEVNODE *d = find(r->Instance), *related = nullptr;
        if (!d)
            return STATUS_NO_SUCH_DEVICE;
        BOOLEAN past = FALSE;
        for (LIST_ENTRY *e = g_devnodes.Flink; e != &g_devnodes && !related; e = e->Flink) {
            DEVNODE *c = CONTAINING_RECORD(e, DEVNODE, Links);
            if (r->Flags == MIME_PNP_PARENT)
                related = d->Parent;
            else if (r->Flags == MIME_PNP_CHILD && c->Parent == d)
                related = c;
            else if (r->Flags == MIME_PNP_SIBLING) {
                if (c == d)
                    past = TRUE;
                else if (past && c->Parent == d->Parent)
                    related = c;
            }
        }
        if (!related)
            return STATUS_NO_SUCH_DEVICE;
        append(r, capacity, &at, nullptr, related->Instance);
        break;
    }
    case MIME_PNP_STATUS:
        if (!find(r->Instance))
            return STATUS_NO_SUCH_DEVICE;
        break;
    default:
        return STATUS_INVALID_PARAMETER;
    }
done:
    r->OutChars = at + (klass == MIME_PNP_LIST_INTERFACES || klass == MIME_PNP_LIST_DEVICES ? 1 : 0);
    if (r->OutChars > capacity)
        return STATUS_BUFFER_TOO_SMALL;
    if (klass == MIME_PNP_LIST_INTERFACES || klass == MIME_PNP_LIST_DEVICES)
        r->Out[at] = 0;
    return STATUS_SUCCESS;
}

/* waits for a generation other than the given one, sleeping without the lock. */
static NTSTATUS wait_change(MIME_PNP_REQUEST *r)
{
    for (;;) {
        lock();
        if (g_generation != r->Flags) {
            r->Flags = g_generation;
            unlock();
            return STATUS_SUCCESS;
        }
        if (!g_epoch) {
            g_epoch = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*g_epoch), KI_TAG('P', 'n', 'p', 'E'));
            if (!g_epoch) {
                unlock();
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            KeInitializeEvent(&g_epoch->Event, NotificationEvent, FALSE);
            g_epoch->Refs = 1;
        }
        PNP_EPOCH *e = g_epoch;
        __atomic_add_fetch(&e->Refs, 1, __ATOMIC_ACQ_REL);
        unlock();
        NTSTATUS status = KeWaitForSingleObject(&e->Event, UserRequest, UserMode, TRUE, nullptr);
        epoch_release(e);
        if (status != STATUS_WAIT_0)
            return status;
    }
}

/*
 * the host's audio devices are in the tree as endpoints. a change of their default one or of a format leaves the
 * tree as it is, yet programs learn of it the same way: mmdevapi waits for a generation and lists them again.
 */
static KEVENT g_host_changed;

static void host_changes(PVOID context)
{
    (void)context;
    for (;;) {
        IopSyncAudioEndpoints();
        lock();
        changed();
        unlock();
        KeWaitForSingleObject(&g_host_changed, Executive, KernelMode, FALSE, nullptr);
    }
}

void IopStartPnpHostChanges(void)
{
    KeInitializeEvent(&g_host_changed, SynchronizationEvent, FALSE);
    PsCreateSystemThread(nullptr, 0, nullptr, nullptr, nullptr, host_changes, nullptr);
}

/* called from the session interrupt on MIME_IRQ_AUDIO. */
void IopPnpHostChanged(void)
{
    KeSetEvent(&g_host_changed, IO_NO_INCREMENT, FALSE);
}

NTSTATUS NTAPI NtPlugPlayControl(ULONG klass, PVOID user_buffer, ULONG length)
{
    if (length < sizeof(MIME_PNP_REQUEST) || length > 0x40000)
        return STATUS_INVALID_PARAMETER;
    MIME_PNP_REQUEST *r = ExAllocatePool2(POOL_FLAG_NON_PAGED, length, KI_TAG('P', 'n', 'p', 'R'));
    if (!r)
        return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS status = KiCopyFromUser(r, user_buffer, length);
    if (NT_SUCCESS(status)) {
        r->Instance[RTL_NUMBER_OF(r->Instance) - 1] = 0;
        ULONG capacity = (length - (ULONG)sizeof(MIME_PNP_REQUEST)) / sizeof(WCHAR);
        if (klass == MIME_PNP_WAIT_CHANGE) {
            status = wait_change(r);
            r->OutChars = 0;
        } else {
            lock();
            status = answer(r, capacity, (MIME_PNP_CLASS)klass);
            unlock();
        }
        ULONG back = status == STATUS_BUFFER_TOO_SMALL ? (ULONG)sizeof(MIME_PNP_REQUEST)
                                                        : (ULONG)sizeof(MIME_PNP_REQUEST) + r->OutChars * sizeof(WCHAR);
        if (NT_SUCCESS(status) || status == STATUS_BUFFER_TOO_SMALL) {
            NTSTATUS copied = KiCopyToUser(user_buffer, r, back < length ? back : length);
            if (!NT_SUCCESS(copied))
                status = copied;
        }
    }
    ExFreePool(r);
    return status;
}
