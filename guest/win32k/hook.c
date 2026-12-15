/*
 * window hooks. thread and process hooks run in the hooked thread, low level hooks in the thread that installed
 * them: like windows, the input thread sends it each event as a message, waits for the verdict and skips a hook
 * that does not answer in time.
 */
#include "win32k.h"

#define HOOK_CHAINS (WH_MAX - WH_MIN + 1)
#define LOW_LEVEL_TIMEOUT_MS 1000
#define ALIGN16(x) (((x) + 15) & ~(SIZE_T)15)

static LIST_ENTRY g_chains[HOOK_CHAINS];
static BOOLEAN g_chains_ready;

static PLIST_ENTRY chain(int id)
{
    if (!g_chains_ready) {
        for (int i = 0; i < HOOK_CHAINS; i++)
            InitializeListHead(&g_chains[i]);
        g_chains_ready = TRUE;
    }
    return &g_chains[id - WH_MIN];
}

static BOOLEAN low_level(int id)
{
    return id == WH_KEYBOARD_LL || id == WH_MOUSE_LL;
}

/* other hooks only run in their own process, the only address space that holds their code. */
static BOOLEAN applies(const HOOK *h, const W32THREAD *t)
{
    if (h->Header.Destroyed || !h->Owner || h->Owner->Destroying)
        return FALSE;
    if (low_level(h->Id))
        return TRUE;
    if (!t || t->Process != h->Process)
        return FALSE;
    return !h->Target || h->Target == t;
}

static HOOK *next_hook(int id, PLIST_ENTRY from, const W32THREAD *t)
{
    PLIST_ENTRY head = chain(id);
    for (PLIST_ENTRY e = from; e != head; e = e->Flink) {
        HOOK *h = CONTAINING_RECORD(e, HOOK, Links);
        if (applies(h, t))
            return h;
    }
    return nullptr;
}

HOOK *HookLookup(HHOOK handle)
{
    return (HOOK *)UserLookup(handle, USER_TYPE_HOOK);
}

BOOLEAN HookActive(int id, W32THREAD *t)
{
    return id >= WH_MIN && id <= WH_MAX && next_hook(id, chain(id)->Flink, t);
}

static ULONG64 now_ms(void)
{
    return KeQueryInterruptTime() / 10000;
}

LRESULT HookInvoke(HOOK *h, int code, WPARAM wparam, LPARAM lparam, ULONG size)
{
    W32THREAD *t = W32GetThread();
    if (!t || t->Destroying || h->Header.Destroyed)
        return 0;
    SIZE_T total = sizeof(MIME_HOOKPROC_ARGS) + ALIGN16(size);
    UCHAR local[sizeof(MIME_HOOKPROC_ARGS) + 128];
    MIME_HOOKPROC_ARGS *args = total <= sizeof(local) ? (MIME_HOOKPROC_ARGS *)local : W32Alloc(total);
    if (!args)
        return 0;
    memset(args, 0, sizeof(*args));
    args->Proc = h->Proc;
    args->Id = h->Id;
    args->Code = code;
    args->Wparam = wparam;
    args->Lparam = size ? 0 : lparam;
    args->Ansi = h->Ansi;
    args->DataSize = size;
    if (size)
        memcpy(args->Data, (PVOID)lparam, size);

    HOOK *prev = t->CurrentHook;
    t->CurrentHook = h;
    t->CallbackDepth++;
    UserReference(&h->Header);
    ULONG depth = UserLeaveAll();
    PVOID out = nullptr;
    ULONG out_len = 0;
    NTSTATUS status = KeUserModeCallback(MIME_CB_HOOKPROC, args, (ULONG)total, &out, &out_len);
    UserReenter(depth);
    t->CallbackDepth--;
    t->CurrentHook = prev;

    LRESULT result = 0;
    if (NT_SUCCESS(status) && out && out_len >= sizeof(MIME_CALLBACK_RESULT)) {
        MIME_CALLBACK_RESULT hdr;
        if (NT_SUCCESS(MimeCopyFromUser(&hdr, out, sizeof(hdr)))) {
            result = hdr.Result;
            ULONG n = hdr.DataSize < size ? hdr.DataSize : size;
            if (n && out_len >= sizeof(hdr) + n)
                MimeCopyFromUser((PVOID)lparam, (PUCHAR)out + sizeof(hdr), n);
        }
    } else if (!NT_SUCCESS(status)) {
        DbgPrint("win32k: hook %d callback failed: %08x\n", h->Id, status);
    }
    UserDereference(&h->Header);
    if ((PUCHAR)args != local)
        W32Free(args);
    return result;
}

/* MsgProcessSent serves it in the owner thread. */
static LRESULT send_hook(HOOK *h, int code, WPARAM wparam, LPARAM lparam, ULONG size)
{
    W32THREAD *owner = h->Owner;
    W32THREAD *self = PsGetCurrentThreadWin32Thread();
    SENT_MESSAGE *sm = W32Alloc(sizeof(SENT_MESSAGE));
    PVOID copy = size ? W32Alloc(size) : nullptr;
    if (!sm || (size && !copy)) {
        W32Free(sm);
        W32Free(copy);
        return 0;
    }
    if (size)
        memcpy(copy, (PVOID)lparam, size);
    sm->Sender = self;
    sm->Hook = h->Header.Handle;
    sm->Msg = (UINT)code;
    sm->Wparam = wparam;
    sm->Lparam = size ? (LPARAM)copy : lparam;
    sm->LparamKind = size ? MIME_LPARAM_INOUT : MIME_LPARAM_VALUE;
    sm->LparamSize = size;
    sm->Owned = size != 0;
    KeInitializeEvent(&sm->Done, NotificationEvent, FALSE);
    InsertTailList(&owner->Sent, &sm->Links);
    QueueWake(owner, QS_SENDMESSAGE);

    ULONG64 deadline = now_ms() + LOW_LEVEL_TIMEOUT_MS;
    while (!sm->Completed) {
        if (self && !IsListEmpty(&self->Sent)) {
            MsgProcessSent(self);
            continue;
        }
        LONG64 left = (LONG64)(deadline - now_ms());
        if (left <= 0)
            break;
        LARGE_INTEGER timeout = {.QuadPart = -left * 10000};
        PVOID objects[2] = {&sm->Done, self ? (PVOID)&self->Event : (PVOID)&sm->Done};
        ULONG depth = UserLeaveAll();
        NTSTATUS status = KeWaitForMultipleObjects(self ? 2 : 1, objects, WaitAny, UserRequest,
                                                   self ? UserMode : KernelMode, FALSE, &timeout, nullptr);
        UserReenter(depth);
        if (status == STATUS_THREAD_IS_TERMINATING)
            break;
    }
    if (!sm->Completed) {
        /* the owner will answer late into a call nobody waits for, and free it. */
        sm->Sender = nullptr;
        sm->Notify = TRUE;
        return 0;
    }
    LRESULT r = sm->Result;
    if (size) {
        memcpy((PVOID)lparam, copy, size);
        W32Free(copy);
    }
    W32Free(sm);
    return r;
}

static LRESULT call_hook(HOOK *h, int code, WPARAM wparam, LPARAM lparam, ULONG size)
{
    if (low_level(h->Id) && h->Owner != PsGetCurrentThreadWin32Thread())
        return send_hook(h, code, wparam, lparam, size);
    return HookInvoke(h, code, wparam, lparam, size);
}

LRESULT HookCall(int id, W32THREAD *t, int code, WPARAM wparam, LPARAM lparam, ULONG size, BOOLEAN *called)
{
    HOOK *h = id >= WH_MIN && id <= WH_MAX ? next_hook(id, chain(id)->Flink, t) : nullptr;
    if (called)
        *called = h != nullptr;
    return h ? call_hook(h, code, wparam, lparam, size) : 0;
}

/* WH_CBT runs in the thread acting on its own window, a nonzero answer prevents the action. */
BOOLEAN HookCbt(WND *w, int code, WPARAM wparam, LPARAM lparam, ULONG size)
{
    W32THREAD *t = W32GetThread();
    if (!t || (w && w->Thread != t) || !HookActive(WH_CBT, t))
        return FALSE;
    return HookCall(WH_CBT, t, code, wparam, lparam, size, nullptr) != 0;
}

static void destroy_hook(HOOK *h)
{
    h->Header.Destroyed = TRUE;
    RemoveEntryList(&h->Links);
    InitializeListHead(&h->Links);
    UserDereference(&h->Header);
}

static void win_event_remove_thread(W32THREAD *t);

void HookRemoveThread(W32THREAD *t)
{
    ShellForgetThread(t);
    win_event_remove_thread(t);
    for (int id = WH_MIN; id <= WH_MAX; id++) {
        PLIST_ENTRY head = chain(id);
        for (PLIST_ENTRY e = head->Flink; e != head;) {
            HOOK *h = CONTAINING_RECORD(e, HOOK, Links);
            e = e->Flink;
            if (h->Owner == t || h->Target == t)
                destroy_hook(h);
        }
    }
}

/* ------------------------------------------------------------------ services */

HHOOK NTAPI NtUserSetWindowsHookEx(HINSTANCE module, PUNICODE_STRING module_name, DWORD thread, int id,
                                   HOOKPROC proc, BOOL ansi)
{
    (void)module_name;
    if (id < WH_MIN || id > WH_MAX || id == WH_HARDWARE) {
        W32SetLastError(ERROR_INVALID_HOOK_FILTER);
        return nullptr;
    }
    if (!proc) {
        W32SetLastError(ERROR_INVALID_FILTER_PROC);
        return nullptr;
    }
    if (id == WH_JOURNALRECORD || id == WH_JOURNALPLAYBACK) {
        W32SetLastError(ERROR_ACCESS_DENIED);
        return nullptr;
    }
    HHOOK result = nullptr;
    UserEnter();
    W32THREAD *self = W32GetThread();
    W32THREAD *target = nullptr;
    if (!self)
        goto out;
    if (thread) {
        target = W32LookupThread((HANDLE)(ULONG_PTR)thread);
        if (!target) {
            W32SetLastError(ERROR_INVALID_PARAMETER);
            goto out;
        }
        if (low_level(id)) {
            W32SetLastError(ERROR_GLOBAL_ONLY_HOOK);
            goto out;
        }
    } else if (!low_level(id) && !module) {
        W32SetLastError(ERROR_HOOK_NEEDS_HMOD);
        goto out;
    }
    HOOK *h = W32Alloc(sizeof(HOOK));
    if (!h || !UserCreateHandle(&h->Header, USER_TYPE_HOOK)) {
        W32Free(h);
        W32SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        goto out;
    }
    h->Id = id;
    h->Proc = proc;
    h->Ansi = ansi != FALSE;
    h->Owner = self;
    h->Target = target;
    h->Process = self->Process;
    /* the newest hook is called first. */
    InsertHeadList(chain(id), &h->Links);
    result = (HHOOK)h->Header.Handle;
out:
    UserLeave();
    return result;
}

BOOL NTAPI NtUserUnhookWindowsHookEx(HHOOK hook)
{
    UserEnter();
    HOOK *h = HookLookup(hook);
    if (h)
        destroy_hook(h);
    else
        W32SetLastError(ERROR_INVALID_HOOK_HANDLE);
    UserLeave();
    return h != nullptr;
}

/* low level hook structures cross threads and processes by copy, other lparams are pointers in this process. */
static ULONG hook_data_size(int id)
{
    switch (id) {
    case WH_KEYBOARD_LL: return sizeof(KBDLLHOOKSTRUCT);
    case WH_MOUSE_LL: return sizeof(MSLLHOOKSTRUCT);
    }
    return 0;
}

LRESULT NTAPI NtUserCallNextHookEx(int code, WPARAM wparam, LPARAM lparam, BOOL ansi)
{
    (void)ansi;
    LRESULT r = 0;
    UserEnter();
    W32THREAD *t = W32GetThread();
    HOOK *cur = t ? t->CurrentHook : nullptr;
    HOOK *next = cur && !cur->Header.Destroyed ? next_hook(cur->Id, cur->Links.Flink, t) : nullptr;
    if (next) {
        ULONG size = hook_data_size(cur->Id);
        UCHAR data[32];
        if (size && !NT_SUCCESS(MimeCopyFromUser(data, (PVOID)lparam, size))) {
            W32SetLastError(ERROR_NOACCESS);
        } else {
            r = call_hook(next, code, wparam, size ? (LPARAM)data : lparam, size);
            if (size)
                MimeCopyToUser((PVOID)lparam, data, size);
        }
    }
    UserLeave();
    return r;
}

/* ------------------------------------------------------------------ win events */

#define WINEVENT_SKIPOWNTHREAD 0x0001u
#define WINEVENT_SKIPOWNPROCESS 0x0002u
#define WINEVENT_INCONTEXT 0x0004u
#define WINEVENT_ALL_FLAGS 0x000Fu
#define WINEVENT_PENDING_MAX 4096 /* per receiving thread */

typedef struct EVENTHOOK {
    USER_OBJECT Header;
    LIST_ENTRY Links;
    W32THREAD *Owner;
    W32PROCESS *Process;
    DWORD EventMin;
    DWORD EventMax;
    DWORD TargetPid;
    DWORD TargetTid;
    DWORD Flags;
    PVOID Proc;
} EVENTHOOK;

typedef struct PENDING_WINEVENT {
    struct PENDING_WINEVENT *Next;
    HANDLE Hook;
    DWORD Event;
    HWND Hwnd;
    LONG Object;
    LONG Child;
    DWORD ThreadId;
    DWORD Time;
} PENDING_WINEVENT;

static LIST_ENTRY g_event_hooks = {&g_event_hooks, &g_event_hooks};

/* A conservative range query: source filters are applied only when notifying. */
BOOL WinEventInstalled(DWORD event)
{
    for (PLIST_ENTRY e = g_event_hooks.Flink; e != &g_event_hooks; e = e->Flink) {
        EVENTHOOK *h = CONTAINING_RECORD(e, EVENTHOOK, Links);
        if (!h->Owner->Destroying && event >= h->EventMin && event <= h->EventMax)
            return TRUE;
    }
    return FALSE;
}

static void discard_events(W32THREAD *t, HANDLE hook)
{
    PENDING_WINEVENT **link = &t->WinEventHead;
    t->WinEventTail = nullptr;
    while (*link) {
        PENDING_WINEVENT *p = *link;
        if (!hook || p->Hook == hook) {
            *link = p->Next;
            t->WinEventCount--;
            W32Free(p);
        } else {
            t->WinEventTail = p;
            link = &p->Next;
        }
    }
}

static void destroy_event_hook(EVENTHOOK *h)
{
    h->Header.Destroyed = TRUE;
    RemoveEntryList(&h->Links);
    InitializeListHead(&h->Links);
    UserDereference(&h->Header);
}

static void win_event_remove_thread(W32THREAD *t)
{
    discard_events(t, nullptr);
    for (PLIST_ENTRY e = g_event_hooks.Flink; e != &g_event_hooks;) {
        EVENTHOOK *h = CONTAINING_RECORD(e, EVENTHOOK, Links);
        e = e->Flink;
        if (h->Owner == t)
            destroy_event_hook(h);
    }
}

void WinEventNotify(DWORD event, HWND hwnd, LONG object, LONG child, DWORD tid)
{
    if (IsListEmpty(&g_event_hooks))
        return;
    WND *target_wnd = hwnd ? WndLookup(hwnd) : nullptr;
    W32THREAD *src_thread = tid ? W32LookupThread((HANDLE)(ULONG_PTR)tid) : (target_wnd ? target_wnd->Thread : nullptr);
    W32PROCESS *src_proc = src_thread ? src_thread->Process : nullptr;
    DWORD src_pid = src_proc ? (DWORD)(ULONG_PTR)src_proc->Pid : 0;
    DWORD src_tid = tid ? tid : (src_thread ? (DWORD)(ULONG_PTR)src_thread->Tid : 0);
    DWORD time = W32TickCount();
    for (PLIST_ENTRY e = g_event_hooks.Flink; e != &g_event_hooks; e = e->Flink) {
        EVENTHOOK *h = CONTAINING_RECORD(e, EVENTHOOK, Links);
        if (h->Header.Destroyed || !h->Owner || h->Owner->Destroying)
            continue;
        if (event < h->EventMin || event > h->EventMax)
            continue;
        if (h->TargetPid && h->TargetPid != src_pid)
            continue;
        if (h->TargetTid && h->TargetTid != src_tid)
            continue;
        if ((h->Flags & WINEVENT_SKIPOWNTHREAD) && src_thread && h->Owner == src_thread)
            continue;
        if ((h->Flags & WINEVENT_SKIPOWNPROCESS) && src_proc && h->Process == src_proc)
            continue;
        W32THREAD *owner = h->Owner;
        if (owner->WinEventCount >= WINEVENT_PENDING_MAX)
            continue;
        PENDING_WINEVENT *p = W32Alloc(sizeof(*p));
        if (!p)
            continue;
        *p = (PENDING_WINEVENT){nullptr, h->Header.Handle, event, hwnd, object, child, src_tid, time};
        if (owner->WinEventTail)
            owner->WinEventTail->Next = p;
        else
            owner->WinEventHead = p;
        owner->WinEventTail = p;
        owner->WinEventCount++;
        QueueWake(owner, QS_SENDMESSAGE);
    }
}

void WinEventRunPending(W32THREAD *t)
{
    if (!t || t->Destroying || !t->WinEventHead)
        return;
    /* A callback may unhook, re-enter the queue, or produce more events. */
    for (ULONG left = t->WinEventCount; left && t->WinEventHead && !t->Destroying; left--) {
        PENDING_WINEVENT *head = t->WinEventHead;
        PENDING_WINEVENT p = *head;
        t->WinEventHead = p.Next;
        if (!p.Next)
            t->WinEventTail = nullptr;
        t->WinEventCount--;
        W32Free(head);
        EVENTHOOK *h = (EVENTHOOK *)UserLookup(p.Hook, USER_TYPE_EVENTHOOK);
        if (!h || h->Header.Destroyed || h->Owner != t || !h->Proc)
            continue;
        MIME_WINEVENT_ARGS m = {
            (ULONG64)(ULONG_PTR)h->Proc,
            (ULONG64)(ULONG_PTR)h->Header.Handle,
            p.Event,
            0,
            (ULONG64)(ULONG_PTR)p.Hwnd,
            p.Object,
            p.Child,
            p.ThreadId,
            p.Time,
        };
        MIME_STATIC_ASSERT(sizeof(m) == 48, "win event callback");
        t->CallbackDepth++;
        UserReference(&h->Header);
        ULONG depth = UserLeaveAll();
        PVOID out = nullptr;
        ULONG out_len = 0;
        KeUserModeCallback(MIME_CB_WINEVENT, &m, sizeof(m), &out, &out_len);
        UserReenter(depth);
        t->CallbackDepth--;
        UserDereference(&h->Header);
    }
}

HANDLE NTAPI NtUserSetWinEventHook(DWORD event_min, DWORD event_max, HMODULE module, PUNICODE_STRING module_name,
                                   PVOID proc, DWORD pid, DWORD tid, DWORD flags)
{
    (void)module_name;
    if (flags & ~WINEVENT_ALL_FLAGS) {
        W32SetLastError(ERROR_INVALID_FLAGS);
        return nullptr;
    }
    if (!proc) {
        W32SetLastError(ERROR_INVALID_FILTER_PROC);
        return nullptr;
    }
    if (event_min > event_max) {
        W32SetLastError(ERROR_INVALID_HOOK_FILTER);
        return nullptr;
    }
    if ((flags & WINEVENT_INCONTEXT) && !module) {
        W32SetLastError(ERROR_HOOK_NEEDS_HMOD);
        return nullptr;
    }
    HANDLE result = nullptr;
    UserEnter();
    W32THREAD *self = W32GetThread();
    if (!self || self->Destroying)
        goto out;
    if (tid && !W32LookupThread((HANDLE)(ULONG_PTR)tid)) {
        W32SetLastError(ERROR_INVALID_THREAD_ID);
        goto out;
    }
    EVENTHOOK *h = W32Alloc(sizeof(EVENTHOOK));
    if (!h || !UserCreateHandle(&h->Header, USER_TYPE_EVENTHOOK)) {
        W32Free(h);
        W32SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        goto out;
    }
    h->Owner = self;
    h->Process = self->Process;
    h->EventMin = event_min;
    h->EventMax = event_max;
    h->TargetPid = pid;
    h->TargetTid = tid;
    h->Flags = flags;
    h->Proc = proc;
    InsertHeadList(&g_event_hooks, &h->Links);
    result = h->Header.Handle;
out:
    UserLeave();
    return result;
}

BOOL NTAPI NtUserUnhookWinEvent(HANDLE hook)
{
    BOOL ok = FALSE;
    UserEnter();
    W32THREAD *self = W32GetThread();
    EVENTHOOK *h = (EVENTHOOK *)UserLookup(hook, USER_TYPE_EVENTHOOK);
    if (h && h->Owner == self) {
        discard_events(self, hook);
        destroy_event_hook(h);
        ok = TRUE;
    } else {
        W32SetLastError(ERROR_INVALID_HANDLE);
    }
    UserLeave();
    return ok;
}

void NTAPI NtUserNotifyWinEvent(DWORD event, HWND hwnd, LONG object, LONG child)
{
    UserEnter();
    W32THREAD *self = W32GetThread();
    WinEventNotify(event, hwnd, object, child, self ? (DWORD)(ULONG_PTR)self->Tid : 0);
    UserLeave();
}
