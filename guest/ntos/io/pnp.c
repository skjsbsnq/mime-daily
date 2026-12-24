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
#include "../se/se.h"
#include <mime/ntrtlsec.h>
#include <mime/pnp.h>
#include "pnp_property.h"

#define INSTANCE_CHARS 200
#define LINK_CHARS 260
#define REFERENCE_CHARS 32

typedef enum { PnpStarted, PnpQueryStop, PnpStopped, PnpQueryRemove, PnpSurpriseRemoved } PNP_IO_STATE;

typedef struct DEVNODE {
    LIST_ENTRY Links;
    struct DEVNODE *Parent;
    BOOLEAN Removing;
    PDEVICE_OBJECT Endpoint;
    PDEVICE_OBJECT Pdo;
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

/* lock held: tie a device object to its device node for the property and registry APIs. */
static void bind_locked(DEVNODE *d, PDEVICE_OBJECT device)
{
    if (!d || !device || d->Pdo)
        return;
    d->Pdo = device;
    IopDeviceSetPnpNode(device, d);
}

static BOOLEAN lock_registry(void)
{
    if (CmpLock.Owner == KiCurrentThread())
        return FALSE;
    ExAcquireFastMutex(&CmpLock);
    return TRUE;
}

static void unlock_registry(BOOLEAN owned)
{
    if (owned)
        CmpUnlock();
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

/* the parameters and properties keys below a device's Enum key. registry lock held. */
static void device_subkeys(PCWSTR instance)
{
    WCHAR path[INSTANCE_CHARS + 96] = L"\\REGISTRY\\MACHINE\\SYSTEM\\CurrentControlSet\\Enum\\";
    wcscat(path, instance);
    SIZE_T end = wcslen(path);
    wcscat(path, L"\\Device Parameters");
    CmpOpenPath(path, TRUE);
    path[end] = 0;
    wcscat(path, L"\\Properties");
    CmpOpenPath(path, TRUE);
}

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
    BOOLEAN registry_locked = lock_registry();
    CM_NODE *key = CmpOpenPath(path, TRUE);
    if (!key) {
        unlock_registry(registry_locked);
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
    device_subkeys(instance);
    unlock_registry(registry_locked);
    d->Parent = parent ? find(parent) : nullptr;
    d->Endpoint = endpoint;
    if (endpoint) {
        ObReferenceObject(endpoint);
        bind_locked(d, endpoint);
    }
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
            if (node->Pdo && IopDeviceGetPnpNode(node->Pdo) == node)
                IopDeviceSetPnpNode(node->Pdo, nullptr);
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
    if (NT_SUCCESS(status) && device && _wcsicmp(device, L"\\Device\\Null") != 0) {
        UNICODE_STRING target;
        RtlInitUnicodeString(&target, device);
        PVOID object = nullptr;
        if (NT_SUCCESS(ObReferenceObjectByName(&target, OBJ_CASE_INSENSITIVE, nullptr, 0, IoDeviceObjectType, KernelMode,
                                               nullptr, &object))) {
            lock();
            bind_locked(find(instance), (PDEVICE_OBJECT)object);
            unlock();
            ObDereferenceObject(object);
        }
    }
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

/*
 * the key of a phantom device, for an administrator. the key is the administrators' to change, since the calls that
 * set it up and remove it come from the caller's cfgmgr32 where windows' go through the manager.
 */
static NTSTATUS create_phantom(PCWSTR instance)
{
    if (!instance[0] || wcslen(instance) >= INSTANCE_CHARS)
        return STATUS_INVALID_PARAMETER;
    PTOKEN token = SepReferenceEffectiveToken(PsCurrentThread());
    BOOLEAN elevated = token && SepElevated(token);
    if (token)
        ObDereferenceObject(token);
    if (!elevated)
        return STATUS_ACCESS_DENIED;
    /* the registry's lock is taken outside the tree's, as where a driver adds a device. */
    lock();
    BOOLEAN live = find(instance) != nullptr;
    unlock();
    if (live)
        return STATUS_OBJECT_NAME_COLLISION;
    WCHAR path[INSTANCE_CHARS + 64] = L"\\REGISTRY\\MACHINE\\SYSTEM\\CurrentControlSet\\Enum\\";
    wcscat(path, instance);
    NTSTATUS status = STATUS_SUCCESS;
    BOOLEAN registry_locked = lock_registry();
    if (CmpOpenPath(path, FALSE)) {
        status = STATUS_OBJECT_NAME_COLLISION;
    } else {
        CM_NODE *key = CmpOpenPath(path, TRUE);
        ULONG phantom = 1;
        if (!key) {
            status = STATUS_INSUFFICIENT_RESOURCES;
        } else {
            CmpSetValue(key, L"Phantom", 7, REG_DWORD, &phantom, sizeof(phantom));
            SD_ACE aces[] = {{CONTAINER_INHERIT_ACE, 0xF003F /* KEY_ALL_ACCESS */, SeSidSystem},
                             {CONTAINER_INHERIT_ACE, 0xF003F, SeSidAdministrators},
                             {CONTAINER_INHERIT_ACE, 0x20019 /* KEY_READ */, SeSidUsers}};
            SD_BLOB *sd;
            if (!key->Sd && NT_SUCCESS(SeSdBuild(SeSidSystem, SeSidSystem, SE_DACL_PROTECTED, aces, 3, &sd)))
                key->Sd = sd;
        }
    }
    unlock_registry(registry_locked);
    return status;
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
        } else if (klass == MIME_PNP_CREATE_PHANTOM) {
            status = create_phantom(r->Instance);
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

/* ------------------------------------------------------------------ device properties and registry keys */

/* copies the instance and device path of a device object from one generation of the tree. */
static BOOLEAN lookup_devnode_instance(PDEVICE_OBJECT pdo, WCHAR *instance, ULONG inst_chars)
{
    if (!pdo)
        return FALSE;
    PVOID node = IopDeviceGetPnpNode(pdo);
    BOOLEAN ok = FALSE;
    lock();
    for (LIST_ENTRY *e = g_devnodes.Flink; e != &g_devnodes; e = e->Flink) {
        DEVNODE *d = CONTAINING_RECORD(e, DEVNODE, Links);
        if ((node && (PVOID)d == node) || d->Endpoint == pdo) {
            SIZE_T n = wcslen(d->Instance);
            if (n >= inst_chars)
                n = inst_chars - 1;
            memcpy(instance, d->Instance, n * sizeof(WCHAR));
            instance[n] = 0;
            ok = TRUE;
            break;
        }
    }
    unlock();
    return ok;
}

static NTSTATUS copy_prop_bytes(const void *src, ULONG need, ULONG length, PVOID buffer, PULONG result)
{
    if (result)
        *result = need;
    if (length < need)
        return STATUS_BUFFER_TOO_SMALL;
    if (need && buffer)
        memcpy(buffer, src, need);
    return STATUS_SUCCESS;
}

static NTSTATUS query_enum_value(PCWSTR instance, PCWSTR value_name, PULONG reg_type, PVOID buffer, ULONG length,
                                 PULONG result)
{
    WCHAR key[INSTANCE_CHARS + 96] = L"\\REGISTRY\\MACHINE\\SYSTEM\\CurrentControlSet\\Enum\\";
    wcscat(key, instance);
    ULONG need = length;
    NTSTATUS status = CmQueryValue(key, value_name, reg_type, buffer, &need);
    if (result)
        *result = NT_SUCCESS(status) || status == STATUS_BUFFER_OVERFLOW ? need : 0;
    if (status == STATUS_BUFFER_OVERFLOW)
        return STATUS_BUFFER_TOO_SMALL;
    return status;
}

/* a device object leaves the namespace: forget its node so no lookup follows a freed tree entry. */
void IopPnpDetachDeviceNode(PDEVICE_OBJECT device)
{
    if (!device)
        return;
    PVOID node = IopDeviceGetPnpNode(device);
    lock();
    for (LIST_ENTRY *e = g_devnodes.Flink; e != &g_devnodes; e = e->Flink) {
        DEVNODE *d = CONTAINING_RECORD(e, DEVNODE, Links);
        if ((node && (PVOID)d == node) || d->Pdo == device) {
            if (d->Pdo == device)
                d->Pdo = nullptr;
        }
    }
    IopDeviceSetPnpNode(device, nullptr);
    unlock();
}

static const IOP_PCI_DEVICE *find_pci_device(PCWSTR instance)
{
    const IOP_PCI_DEVICE *list = nullptr;
    ULONG count = IopPciDevices(&list);
    for (ULONG i = 0; i < count; i++)
        if (!_wcsicmp(list[i].Instance, instance))
            return &list[i];
    return nullptr;
}

static BOOLEAN query_enum_dword(PCWSTR instance, PCWSTR value_name, ULONG *out)
{
    ULONG value = 0, reg_type = 0, bytes = sizeof(value);
    if (!NT_SUCCESS(query_enum_value(instance, value_name, &reg_type, &value, sizeof(value), &bytes)) ||
        reg_type != REG_DWORD || bytes != sizeof(value))
        return FALSE;
    *out = value;
    return TRUE;
}

NTSTATUS IopPnpGetDeviceProperty(PDEVICE_OBJECT pdo, ULONG property, ULONG length, PVOID buffer, PULONG result)
{
    if (result)
        *result = 0;
    WCHAR instance[INSTANCE_CHARS];
    if (!lookup_devnode_instance(pdo, instance, RTL_NUMBER_OF(instance)))
        return STATUS_INVALID_DEVICE_REQUEST;
    IOP_PNP_PROPERTY_KIND kind = IopPnpPropertyKind(property);
    if (kind == IopPnpPropertyRegistryString) {
        PCWSTR value_name = (PCWSTR)IopPnpRegistryPropertyValue(property);
        ULONG reg_type = 0;
        return query_enum_value(instance, value_name, &reg_type, buffer, length, result);
    }
    switch (kind) {
    case IopPnpPropertyPhysicalDeviceObjectName: {
        WCHAR name[LINK_CHARS] = {};
        UNICODE_STRING object_name = {};
        NTSTATUS status = ObpQueryNameString(pdo, &object_name, name, RTL_NUMBER_OF(name));
        if (!NT_SUCCESS(status))
            return status;
        if (!object_name.Length)
            return STATUS_OBJECT_NAME_NOT_FOUND;
        ULONG chars = object_name.Length / sizeof(WCHAR);
        name[chars] = 0;
        return copy_prop_bytes(name, (chars + 1) * sizeof(WCHAR), length, buffer, result);
    }
    case IopPnpPropertyBusTypeGuid: {
        static const GUID guid_pci = {
            0xc8ebdfb0, 0xb510, 0x11d0, {0x80, 0xe5, 0x00, 0xa0, 0xc9, 0x25, 0x42, 0xe3}};
        static const GUID guid_acpi = {
            0xdab019f0, 0xe307, 0x11d0, {0x94, 0x95, 0x00, 0xa0, 0xc9, 0x0a, 0x46, 0x26}};
        static const GUID guid_usb = {
            0x9d7debbc, 0xc85d, 0x11d1, {0x9e, 0xb4, 0x00, 0x60, 0x08, 0xc3, 0xa1, 0x9a}};
        static const GUID guid_hid = {
            0xeeaf37d0, 0x1963, 0x47c4, {0xaa, 0x48, 0x72, 0x47, 0x6d, 0xb7, 0xcf, 0x49}};
        const GUID *g = !_wcsnicmp(instance, L"PCI\\", 4) ? &guid_pci
                        : !_wcsnicmp(instance, L"USB\\", 4) ? &guid_usb
                        : !_wcsnicmp(instance, L"HID\\", 4) ? &guid_hid
                                                            : &guid_acpi;
        return copy_prop_bytes(g, sizeof(GUID), length, buffer, result);
    }
    case IopPnpPropertyLegacyBusType: {
        /* INTERFACE_TYPE from wdm.h: PCIBus 5, PNPBus 16, ACPIBus 18. */
        ULONG bus = !_wcsnicmp(instance, L"PCI\\", 4) ? 5u
                    : !_wcsnicmp(instance, L"ACPI\\", 5) ? 18u
                                                         : 16u;
        return copy_prop_bytes(&bus, sizeof(bus), length, buffer, result);
    }
    case IopPnpPropertyBusNumber: {
        ULONG bus_num = 0;
        const IOP_PCI_DEVICE *pci = find_pci_device(instance);
        if (pci)
            bus_num = pci->Bus;
        else
            query_enum_dword(instance, L"BusNumber", &bus_num);
        return copy_prop_bytes(&bus_num, sizeof(bus_num), length, buffer, result);
    }
    case IopPnpPropertyEnumeratorName: {
        WCHAR en[32] = {};
        ULONG n = 0;
        while (instance[n] && instance[n] != L'\\' && n < RTL_NUMBER_OF(en) - 1) {
            en[n] = instance[n];
            n++;
        }
        en[n] = 0;
        return copy_prop_bytes(en, (n + 1) * sizeof(WCHAR), length, buffer, result);
    }
    case IopPnpPropertyAddress: {
        ULONG address = 0xFFFFFFFFu;
        const IOP_PCI_DEVICE *pci = find_pci_device(instance);
        if (pci)
            address = ((ULONG)(pci->Devfn >> 3) << 16) | (pci->Devfn & 7u);
        else
            query_enum_dword(instance, L"Address", &address);
        return copy_prop_bytes(&address, sizeof(address), length, buffer, result);
    }
    case IopPnpPropertyUINumber: {
        ULONG number = 0xFFFFFFFFu;
        query_enum_dword(instance, L"UINumber", &number);
        return copy_prop_bytes(&number, sizeof(number), length, buffer, result);
    }
    case IopPnpPropertyInstallState: {
        ULONG state = 0; /* InstallStateInstalled */
        return copy_prop_bytes(&state, sizeof(state), length, buffer, result);
    }
    case IopPnpPropertyRemovalPolicy: {
        ULONG policy = 0; /* RemovalPolicyExpectNoRemoval */
        return copy_prop_bytes(&policy, sizeof(policy), length, buffer, result);
    }
    default:
        return STATUS_INVALID_PARAMETER_2;
    }
}

NTSTATUS NTAPI IoGetDeviceProperty(PDEVICE_OBJECT device, DEVICE_REGISTRY_PROPERTY property, ULONG length, PVOID buffer,
                                  PULONG result)
{
    return IopPnpGetDeviceProperty(device, (ULONG)property, length, buffer, result);
}

NTSTATUS NTAPI IoOpenDeviceRegistryKey(PDEVICE_OBJECT device, ULONG type, ACCESS_MASK access, PHANDLE key)
{
    if (!key)
        return STATUS_INVALID_PARAMETER;
    *key = nullptr;
    if (!device || !device->DeviceObjectExtension)
        return STATUS_INVALID_DEVICE_REQUEST;
    WCHAR instance[INSTANCE_CHARS];
    if (!lookup_devnode_instance(device, instance, RTL_NUMBER_OF(instance)))
        return STATUS_INVALID_DEVICE_REQUEST;
    ULONG kind = type & 0x0Fu;
    WCHAR path[320] = {};
    if (kind == 1u) {
        /* PLUGPLAY_REGKEY_DEVICE opens Enum\<instance>\Device Parameters. */
        _snwprintf(path, RTL_NUMBER_OF(path) - 1,
                   L"\\REGISTRY\\MACHINE\\SYSTEM\\CurrentControlSet\\Enum\\%ls\\Device Parameters", instance);
    } else if (kind == 2u) {
        /* PLUGPLAY_REGKEY_DRIVER opens Control\Class\<Driver>. */
        WCHAR driver_key[128] = {};
        ULONG req = 0;
        NTSTATUS st = query_enum_value(instance, L"Driver", nullptr, driver_key, sizeof(driver_key) - sizeof(WCHAR), &req);
        if (!NT_SUCCESS(st) || !driver_key[0])
            return STATUS_OBJECT_NAME_NOT_FOUND;
        _snwprintf(path, RTL_NUMBER_OF(path) - 1,
                   L"\\REGISTRY\\MACHINE\\SYSTEM\\CurrentControlSet\\Control\\Class\\%ls", driver_key);
    } else {
        return STATUS_INVALID_PARAMETER;
    }
    UNICODE_STRING u;
    RtlInitUnicodeString(&u, path);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, nullptr, nullptr);
    NTSTATUS st = ZwOpenKey(key, access, &oa);
    if (st == STATUS_OBJECT_NAME_NOT_FOUND && kind == 1u) {
        ULONG disp = 0;
        st = ZwCreateKey(key, access, &oa, 0, nullptr, 0, &disp);
    }
    return st;
}
