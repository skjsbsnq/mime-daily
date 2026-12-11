#include "../se/se.h"
#include <mime/etwkm.h>
#include <mime/ntse.h>

#define ETW_TAG KI_TAG('E', 't', 'w', 'K')
#define ETWKM_REGS 256

typedef struct {
    ULONGLONG Channel, Revision, Published;
    PEPROCESS Owner;
    ULONG SessionId;
    GUID Source;
    PVOID Section;
    ETWKM_VIEW *View;
    ETWS_PROVIDER Providers[ETWS_MAX_PROVIDERS];
} KM_SESSION;

typedef struct {
    REGHANDLE Handle;
    GUID Provider;
    PETWENABLECALLBACK Callback;
    PVOID Context;
    EX_RUNDOWN_REF Calls;
    ULONGLONG Sessions;
    GUID Source, CaptureSource;
    ULONG Pending;
    PETHREAD CallbackThread;
    BOOLEAN SelfRemoved;
} KM_REG;

enum { NOTIFY_ENABLE = 1, NOTIFY_CAPTURE = 2 };

static KSPIN_LOCK g_lock;
static KM_SESSION *g_sessions[ETWS_MAX_SESSIONS];
static KM_REG *g_regs[ETWKM_REGS];
static ULONGLONG g_handle, g_channel, g_revision;
static ULONG g_active_channels;
static BOOLEAN g_cleanup_ready, g_worker_active;

MIME_STATIC_ASSERT(offsetof(ETWS_RECORD, ProcessId) - offsetof(ETWS_RECORD, Id) == sizeof(EVENT_DESCRIPTOR),
                   "kernel ETW descriptor prefix");

static KM_REG *find_registration(REGHANDLE handle)
{
    KM_REG *r = g_regs[handle % ETWKM_REGS];
    return r && r->Handle == handle ? r : nullptr;
}

static KM_REG *lookup(REGHANDLE handle)
{
    KM_REG *r = find_registration(handle);
    return r && !r->SelfRemoved ? r : nullptr;
}

static ETWS_PROVIDER *find_provider(KM_SESSION *s, const GUID *id)
{
    for (ULONG i = 0; i < ETWS_MAX_PROVIDERS; ++i)
        if (s->Providers[i].Used && !memcmp(&s->Providers[i].Guid, id, sizeof(*id)))
            return &s->Providers[i];
    return nullptr;
}

static ULONGLONG enabled_sessions(const GUID *id)
{
    ULONGLONG mask = 0;
    for (ULONG i = 0; i < ETWS_MAX_SESSIONS; ++i) {
        KM_SESSION *s = g_sessions[i];
        ETWS_PROVIDER *p = s && s->Owner ? find_provider(s, id) : nullptr;
        if (p && !p->HasPackageFilter)
            mask |= 1ull << i;
    }
    return mask;
}

static void NTAPI notify_worker(PVOID unused);
static WORK_QUEUE_ITEM g_work = {.Routine = notify_worker};

static void queue_notify(KM_REG *r, const GUID *source, ULONG pending)
{
    if (!r->Callback)
        return;
    if (pending == NOTIFY_CAPTURE)
        r->CaptureSource = *source;
    else
        r->Source = *source;
    r->Pending |= pending;
    if (!g_worker_active) {
        g_worker_active = TRUE;
        ExQueueWorkItem(&g_work, 1);
    }
}

static void notify_changes(const GUID *id, const GUID *source, ULONG control, ULONG slot)
{
    ULONGLONG bit = 1ull << slot;
    for (ULONG i = 0; i < ETWKM_REGS; ++i) {
        KM_REG *r = g_regs[i];
        if (!r || r->SelfRemoved || (id && memcmp(id, &r->Provider, sizeof(*id))))
            continue;
        ULONGLONG before = r->Sessions;
        if (control != ETWKM_CAPTURE) {
            KM_SESSION *s = g_sessions[slot];
            ETWS_PROVIDER *p = s && s->Owner ? find_provider(s, &r->Provider) : nullptr;
            r->Sessions &= ~bit;
            if (p && !p->HasPackageFilter)
                r->Sessions |= bit;
        }
        if ((before | r->Sessions) & bit)
            queue_notify(r, source, control == ETWKM_CAPTURE ? NOTIFY_CAPTURE : NOTIFY_ENABLE);
    }
}

static void free_registration(KM_REG *r)
{
    ExWaitForRundownProtectionRelease(&r->Calls);
    ExFreePool(r);
}

static void NTAPI notify_worker(PVOID unused)
{
    for (;;) {
        KIRQL irql;
        KeAcquireSpinLock(&g_lock, &irql);
        KM_REG *r = nullptr;
        for (ULONG i = 0; i < ETWKM_REGS; ++i) {
            if (g_regs[i] && g_regs[i]->Pending) {
                r = g_regs[i];
                break;
            }
        }
        if (!r) {
            g_worker_active = FALSE;
            KeReleaseSpinLock(&g_lock, irql);
            return;
        }

        ULONG pending = (r->Pending & NOTIFY_ENABLE) ? NOTIFY_ENABLE : NOTIFY_CAPTURE;
        r->Pending &= ~pending;
        GUID source = pending == NOTIFY_CAPTURE ? r->CaptureSource : r->Source;
        ULONG control = pending == NOTIFY_CAPTURE ? ETWKM_CAPTURE : r->Sessions ? ETWKM_ENABLE : ETWKM_DISABLE;
        UCHAR level = 0;
        ULONGLONG any = 0, all = 0;
        BOOLEAN first = TRUE;
        for (ULONGLONG mask = r->Sessions; mask; mask &= mask - 1) {
            KM_SESSION *s = g_sessions[__builtin_ctzll(mask)];
            ETWS_PROVIDER *p = find_provider(s, &r->Provider);
            if (first || (level && (!p->Level || p->Level > level)))
                level = p->Level;
            any = first || (any && p->MatchAny) ? (any | p->MatchAny) : 0;
            all = first ? p->MatchAll : (all & p->MatchAll);
            first = FALSE;
        }
        ExAcquireRundownProtection(&r->Calls);
        r->CallbackThread = PsCurrentThread();
        KeReleaseSpinLock(&g_lock, irql);

        r->Callback(&source, control, level, any, all, nullptr, r->Context);

        KeAcquireSpinLock(&g_lock, &irql);
        r->CallbackThread = nullptr;
        ULONG slot = r->Handle % ETWKM_REGS;
        BOOLEAN self_removed = r->SelfRemoved && g_regs[slot] == r;
        if (self_removed)
            g_regs[slot] = nullptr;
        KeReleaseSpinLock(&g_lock, irql);
        ExReleaseRundownProtection(&r->Calls);
        if (self_removed)
            free_registration(r);
    }
}

/* Drivers supply resident kernel buffers. Refuse user addresses even if the
 * caller is a driver executing on behalf of a user-mode thread. */
static BOOLEAN resident_input(const void *buffer, SIZE_T size)
{
    ULONG_PTR base = (ULONG_PTR)buffer;
    return base >= MIME_KVA_PHYSMAP && size - 1 <= (ULONG_PTR)-1 - base;
}

NTSTATUS NTAPI EtwRegister(const GUID *provider, PETWENABLECALLBACK callback, PVOID context, PREGHANDLE handle)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!resident_input(handle, sizeof(*handle)))
        return STATUS_INVALID_PARAMETER;
    *handle = 0;
    if (!resident_input(provider, sizeof(*provider)) ||
        (callback ? !resident_input((const void *)callback, 1) : context != nullptr))
        return STATUS_INVALID_PARAMETER;
    if (etwkm_reserved_provider(provider))
        return STATUS_ACCESS_DENIED;

    KM_REG *r = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*r), ETW_TAG);
    if (!r)
        return STATUS_INSUFFICIENT_RESOURCES;
    r->Provider = *provider;
    r->Callback = callback;
    r->Context = context;
    ExInitializeRundownProtection(&r->Calls);

    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    for (ULONG i = 0; i < ETWKM_REGS; ++i) {
        if (g_regs[i])
            continue;
        r->Handle = ++g_handle * ETWKM_REGS + i;
        r->Sessions = enabled_sessions(&r->Provider);
        g_regs[i] = r;
        *handle = r->Handle;
        if (r->Sessions)
            queue_notify(r, &g_sessions[__builtin_ctzll(r->Sessions)]->Source, NOTIFY_ENABLE);
        KeReleaseSpinLock(&g_lock, irql);
        return STATUS_SUCCESS;
    }
    KeReleaseSpinLock(&g_lock, irql);
    ExFreePool(r);
    return STATUS_INSUFFICIENT_RESOURCES;
}

NTSTATUS NTAPI EtwUnregister(REGHANDLE handle)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    KM_REG *r = find_registration(handle);
    BOOLEAN self = r && r->CallbackThread == PsCurrentThread();
    if (!r || (self && r->SelfRemoved)) {
        KeReleaseSpinLock(&g_lock, irql);
        return STATUS_INVALID_HANDLE;
    }
    /* A self-unregister closes admission immediately. Keep the slot until
     * the callback returns so an unloading thread can still join it. */
    if (self) {
        r->SelfRemoved = TRUE;
        r->Pending = 0;
    } else {
        g_regs[handle % ETWKM_REGS] = nullptr;
    }
    KeReleaseSpinLock(&g_lock, irql);
    if (!self)
        free_registration(r);
    return STATUS_SUCCESS;
}

static BOOLEAN matches(const KM_SESSION *s, const ETWS_PROVIDER *p, const EPROCESS *process, ULONG pid,
                       UCHAR level, ULONGLONG keyword, PCEVENT_DESCRIPTOR descriptor)
{
    if (s->SessionId != process->SessionId ||
        !etws_passes_ex(level, keyword, p->Level, p->MatchAny, p->MatchAll, p->Property) ||
        (descriptor && !etws_event_id_passes(&p->EventIds, descriptor->Id, descriptor->Channel)))
        return FALSE;
    if (p->PidCount) {
        BOOLEAN found = FALSE;
        for (ULONG i = 0; i < p->PidCount; ++i)
            found |= p->Pids[i] == pid;
        if (!found)
            return FALSE;
    }
    if (p->Executables[0]) {
        const UNICODE_STRING *path = &process->ImagePath;
        ULONG end = path->Length / sizeof(WCHAR), start = end;
        while (start && path->Buffer[start - 1] != '\\' && path->Buffer[start - 1] != '/')
            --start;
        WCHAR name[ETWS_IMAGE_CHARS];
        ULONG chars = end - start;
        if (!chars || chars >= RTL_NUMBER_OF(name))
            return FALSE;
        memcpy(name, path->Buffer + start, chars * sizeof(WCHAR));
        name[chars] = 0;
        return etws_names_hold(p->Executables, name);
    }
    return TRUE;
}

static ULONGLONG targets(KM_REG *r, const EPROCESS *process, UCHAR level, ULONGLONG keyword,
                         PCEVENT_DESCRIPTOR descriptor, ULONGLONG *revisions)
{
    ULONGLONG result = 0;
    ULONG pid = (ULONG)(ULONG_PTR)process->UniqueProcessId;
    for (ULONGLONG mask = r->Sessions; mask; mask &= mask - 1) {
        ULONG i = __builtin_ctzll(mask);
        KM_SESSION *s = g_sessions[i];
        if (matches(s, find_provider(s, &r->Provider), process, pid, level, keyword, descriptor)) {
            result |= 1ull << i;
            if (revisions)
                revisions[i] = s->Revision;
        }
    }
    return result;
}

static BOOLEAN enabled(REGHANDLE handle, UCHAR level, ULONGLONG keyword, PCEVENT_DESCRIPTOR descriptor)
{
    if (KeGetCurrentIrql() > DISPATCH_LEVEL)
        return FALSE;
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    KM_REG *r = lookup(handle);
    BOOLEAN result = r && targets(r, PsCurrentProcess(), level, keyword, descriptor, nullptr);
    KeReleaseSpinLock(&g_lock, irql);
    return result;
}

BOOLEAN NTAPI EtwEventEnabled(REGHANDLE handle, PCEVENT_DESCRIPTOR descriptor)
{
    if (KeGetCurrentIrql() > DISPATCH_LEVEL || !resident_input(descriptor, sizeof(*descriptor)))
        return FALSE;
    EVENT_DESCRIPTOR event = *descriptor;
    return enabled(handle, event.Level, event.Keyword, &event);
}

BOOLEAN NTAPI EtwProviderEnabled(REGHANDLE handle, UCHAR level, ULONGLONG keyword)
{
    return enabled(handle, level, keyword, nullptr);
}

static void publish(KM_SESSION *s, const ETWS_RECORD *record)
{
    ULONGLONG seq = ++s->Published;
    ETWKM_SLOT *slot = &s->View->Slots[(seq - 1) % ETWKM_SLOTS];
    __atomic_store_n(&slot->Sequence, 0, __ATOMIC_RELAXED);
    /* Invalidate the old sequence before any of the record bytes change. */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    memcpy((BYTE *)slot + offsetof(ETWKM_SLOT, Record), record, record->Length);
    __atomic_store_n(&slot->Sequence, seq, __ATOMIC_RELEASE);
    __atomic_store_n(&s->View->Published, seq, __ATOMIC_RELEASE);
}

NTSTATUS NTAPI EtwWriteTransfer(REGHANDLE handle, PCEVENT_DESCRIPTOR descriptor, const GUID *activity,
                                const GUID *related, ULONG count, PEVENT_DATA_DESCRIPTOR data)
{
    if (KeGetCurrentIrql() > DISPATCH_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!resident_input(descriptor, sizeof(*descriptor)) || count > ETWKM_MAX_FIELDS ||
        (count && !resident_input(data, count * sizeof(*data))))
        return STATUS_INVALID_PARAMETER;
    EVENT_DESCRIPTOR event = *descriptor;
    PEPROCESS process = PsCurrentProcess();
    ULONGLONG revisions[ETWS_MAX_SESSIONS];
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    KM_REG *r = lookup(handle);
    if (!r) {
        KeReleaseSpinLock(&g_lock, irql);
        return STATUS_INVALID_HANDLE;
    }
    ULONGLONG mask = targets(r, process, event.Level, event.Keyword, &event, revisions);
    if (mask)
        ExAcquireRundownProtection(&r->Calls);
    KeReleaseSpinLock(&g_lock, irql);
    if (!mask)
        return STATUS_SUCCESS;

    NTSTATUS status = STATUS_INVALID_PARAMETER;
    if ((activity && !resident_input(activity, sizeof(*activity))) ||
        (related && !resident_input(related, sizeof(*related))))
        goto done;
    EVENT_DATA_DESCRIPTOR captured[ETWKM_MAX_FIELDS];
    ULONG payload = 0;
    for (ULONG i = 0; i < count; ++i) {
        captured[i] = data[i];
        if (captured[i].Size > ETWKM_MAX_RECORD - sizeof(ETWS_RECORD) - payload) {
            status = STATUS_BUFFER_OVERFLOW;
            goto done;
        }
        if (captured[i].Size && !resident_input((PVOID)(ULONG_PTR)captured[i].Ptr, captured[i].Size))
            goto done;
        payload += captured[i].Size;
    }
    ULONG length = (sizeof(ETWS_RECORD) + payload + 7u) & ~7u;
    ETWS_RECORD *record = ExAllocatePool2(POOL_FLAG_NON_PAGED, length, ETW_TAG);
    if (!record) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto done;
    }
    record->Length = length;
    record->Kind = 1;
    record->Reserved = related ? ETWKM_RECORD_RELATED : 0x40;
    record->Provider = r->Provider;
    memcpy(&record->Id, &event, sizeof(event));
    record->ProcessId = (ULONG)(ULONG_PTR)process->UniqueProcessId;
    record->ThreadId = (ULONG)(ULONG_PTR)PsGetCurrentThreadId();
    LARGE_INTEGER now;
    KeQuerySystemTime(&now);
    record->Time = now.QuadPart;
    if (activity)
        record->Activity = *activity;
    if (related)
        record->Related = *related;
    record->PayloadSize = payload;
    BYTE *dest = (BYTE *)(record + 1);
    for (ULONG i = 0; i < count; ++i) {
        if (captured[i].Size) {
            memcpy(dest, (const void *)(ULONG_PTR)captured[i].Ptr, captured[i].Size);
            dest += captured[i].Size;
        }
    }

    KeAcquireSpinLock(&g_lock, &irql);
    if (lookup(handle) == r) {
        for (mask &= r->Sessions; mask; mask &= mask - 1) {
            ULONG i = __builtin_ctzll(mask);
            KM_SESSION *s = g_sessions[i];
            if (s->Revision == revisions[i])
                publish(s, record);
        }
    }
    KeReleaseSpinLock(&g_lock, irql);
    ExFreePool(record);
    status = STATUS_SUCCESS;
done:
    ExReleaseRundownProtection(&r->Calls);
    return status;
}

NTSTATUS NTAPI EtwWrite(REGHANDLE handle, PCEVENT_DESCRIPTOR descriptor, const GUID *activity, ULONG count,
                        PEVENT_DATA_DESCRIPTOR data)
{
    return EtwWriteTransfer(handle, descriptor, activity, nullptr, count, data);
}

static BOOLEAN has_group(const SEP_GROUP *groups, ULONG count, const void *sid, BOOLEAN includes_user)
{
    for (ULONG i = 0; i < count; ++i)
        if (((includes_user && !i) || ((groups[i].Attributes & SE_GROUP_ENABLED) &&
                                       !(groups[i].Attributes & SE_GROUP_USE_FOR_DENY_ONLY))) &&
            SepSidEqual(groups[i].Sid, sid))
            return TRUE;
    return FALSE;
}

static BOOLEAN can_control(PTOKEN token)
{
    if (!token || (token->Flags & TOKEN_LOWBOX))
        return FALSE;
    const ULONG service[] = {18, 19, 20};
    const ULONG groups[][2] = {{32, 544}, {32, 559}};
    for (ULONG i = 0; i < RTL_NUMBER_OF(service) + RTL_NUMBER_OF(groups); ++i) {
        BYTE sid[16];
        if (i < RTL_NUMBER_OF(service))
            SepMakeSid(sid, 5, 1, &service[i]);
        else
            SepMakeSid(sid, 5, 2, groups[i - RTL_NUMBER_OF(service)]);
        if (has_group(token->Groups, token->GroupCount, sid, TRUE) &&
            (!token->RestrictedCount || has_group(token->Restricted, token->RestrictedCount, sid, FALSE)))
            return TRUE;
    }
    return FALSE;
}

static BOOLEAN authorized(void)
{
    SECURITY_SUBJECT_CONTEXT subject;
    SeCaptureSubjectContext(&subject);
    SeLockSubjectContext(&subject);
    BOOLEAN ok = can_control(subject.PrimaryToken) &&
                 (!subject.ClientToken || (subject.ImpersonationLevel >= SecurityImpersonation &&
                                           can_control(subject.ClientToken)));
    SeUnlockSubjectContext(&subject);
    SeReleaseSubjectContext(&subject);
    return ok;
}

static KM_SESSION *stop_channel(ULONG index)
{
    KM_SESSION *s = g_sessions[index];
    g_sessions[index] = nullptr;
    __atomic_sub_fetch(&g_active_channels, 1, __ATOMIC_RELAXED);
    notify_changes(nullptr, &s->Source, ETWKM_STOP, index);
    return s;
}

static void free_session(KM_SESSION *s)
{
    ObDereferenceObject(s->Section);
    ExFreePool(s);
}

static void NTAPI process_exit(HANDLE parent, HANDLE pid, BOOLEAN create)
{
    if (create || !__atomic_load_n(&g_active_channels, __ATOMIC_RELAXED))
        return;
    KM_SESSION *removed[ETWS_MAX_SESSIONS];
    ULONG count = 0;
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    for (ULONG i = 0; i < ETWS_MAX_SESSIONS; ++i) {
        KM_SESSION *s = g_sessions[i];
        if (s && s->Owner && s->Owner->UniqueProcessId == pid)
            removed[count++] = stop_channel(i);
    }
    KeReleaseSpinLock(&g_lock, irql);
    for (ULONG i = 0; i < count; ++i)
        free_session(removed[i]);
}

void ExpInitializeEtw(void)
{
    g_cleanup_ready = NT_SUCCESS(PsSetCreateProcessNotifyRoutine(process_exit, FALSE));
}

static NTSTATUS new_channel(const ETWKM_REQUEST *r, PVOID out, ULONG out_len)
{
    if (r->Control != ETWKM_ENABLE || out_len != sizeof(ETWKM_CONNECTION) || !out)
        return STATUS_INVALID_PARAMETER;
    KM_SESSION *s = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*s), ETW_TAG);
    if (!s)
        return STATUS_INSUFFICIENT_RESOURCES;
    s->Source = r->Source;

    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    ULONG index = 0;
    while (index < ETWS_MAX_SESSIONS && g_sessions[index])
        ++index;
    if (index == ETWS_MAX_SESSIONS) {
        KeReleaseSpinLock(&g_lock, irql);
        ExFreePool(s);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    /* A slot without an owner is reserved until the reply has been copied. */
    s->Channel = ++g_channel;
    g_sessions[index] = s;
    KeReleaseSpinLock(&g_lock, irql);

    PVOID view, user = nullptr;
    PEPROCESS process = PsCurrentProcess();
    NTSTATUS status = MmCreateSharedSection(sizeof(ETWKM_VIEW), &view, &s->Section);
    if (NT_SUCCESS(status)) {
        s->View = view;
        memset(s->View, 0, sizeof(*s->View));
        status = MmMapSharedSectionUser(s->Section, process, &user, FALSE);
        if (NT_SUCCESS(status)) {
            ETWKM_CONNECTION reply = {s->Channel, (ULONG_PTR)user};
            status = KiCopyToUser(out, &reply, sizeof(reply));
        }
    }

    KeAcquireSpinLock(&g_lock, &irql);
    if (NT_SUCCESS(status)) {
        s->Owner = process;
        s->SessionId = process->SessionId;
        s->Providers[0] = r->Provider;
        s->Providers[0].Used = TRUE;
        s->Revision = ++g_revision;
        __atomic_add_fetch(&g_active_channels, 1, __ATOMIC_RELAXED);
        notify_changes(&r->Provider.Guid, &s->Source, ETWKM_ENABLE, index);
    } else {
        g_sessions[index] = nullptr;
    }
    KeReleaseSpinLock(&g_lock, irql);
    if (!NT_SUCCESS(status)) {
        if (user)
            MiUnmapViewOfSection(process, user);
        if (s->Section)
            free_session(s);
        else
            ExFreePool(s);
    }
    return status;
}

NTSTATUS ExpEtwTraceControl(PVOID in, ULONG in_len, PVOID out, ULONG out_len)
{
    if (KeGetPreviousMode() != UserMode || !authorized())
        return STATUS_ACCESS_DENIED;
    if (!g_cleanup_ready)
        return STATUS_NOT_SUPPORTED;
    ETWKM_REQUEST r;
    if (in_len != sizeof(r))
        return STATUS_INFO_LENGTH_MISMATCH;
    NTSTATUS status = KiCopyFromUser(&r, in, sizeof(r));
    if (!NT_SUCCESS(status))
        return status;
    if (r.Control > ETWKM_STOP || r.Provider.PidCount > ETWS_MAX_PIDS ||
        r.Provider.EventIds.Count > ETWS_MAX_EVENT_IDS)
        return STATUS_INVALID_PARAMETER;
    if (r.Control != ETWKM_STOP && etwkm_reserved_provider(&r.Provider.Guid))
        return STATUS_ACCESS_DENIED;
    r.Provider.Executables[ETWS_EXEC_CHARS - 1] = 0;
    if (!r.Channel)
        return new_channel(&r, out, out_len);
    if (out || out_len)
        return STATUS_INVALID_PARAMETER;

    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    status = STATUS_INVALID_HANDLE;
    KM_SESSION *removed = nullptr;
    for (ULONG i = 0; i < ETWS_MAX_SESSIONS; ++i) {
        KM_SESSION *s = g_sessions[i];
        if (!s || s->Channel != r.Channel)
            continue;
        if (s->Owner != PsCurrentProcess() || s->SessionId != PsCurrentProcess()->SessionId) {
            status = STATUS_ACCESS_DENIED;
            break;
        }
        status = STATUS_SUCCESS;
        if (r.Control == ETWKM_STOP) {
            removed = stop_channel(i);
            break;
        }
        ETWS_PROVIDER *p = find_provider(s, &r.Provider.Guid);
        if (r.Control == ETWKM_ENABLE) {
            for (ULONG j = 0; !p && j < ETWS_MAX_PROVIDERS; ++j)
                if (!s->Providers[j].Used)
                    p = &s->Providers[j];
            if (!p) {
                status = STATUS_INSUFFICIENT_RESOURCES;
                break;
            }
            *p = r.Provider;
            p->Used = TRUE;
            s->Revision = ++g_revision;
        } else if (r.Control == ETWKM_DISABLE && p) {
            p->Used = FALSE;
            s->Revision = ++g_revision;
        }
        if (p)
            notify_changes(&r.Provider.Guid, &s->Source, r.Control, i);
        break;
    }
    KeReleaseSpinLock(&g_lock, irql);
    if (removed)
        free_session(removed);
    return status;
}
