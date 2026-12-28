/*
 * services.exe: NotifyServiceStatusChange. a request fires once, like windows, when its service enters a wanted
 * state or services are created or deleted. completions go down a pipe the client keeps open.
 */
#include "services.h"
#include <mime/ntapi.h>
#include <mime/ntrtl.h>

/* Only the pipe registration owns this storage. A SCHANDLE can be freed
 * before its completion reaches the writer, so retain only its stable ID. */
typedef struct {
    NOTIFY Notify;
    UINT64 HandleId;
} PIPE_WATCH;

static NOTIFY *g_manager_notifies;
static NOTIFY *g_queue_head, *g_queue_tail;
static HANDLE g_queue_event;
static BOOL g_notifier_started;
static WNF_STATE_NAME g_db_wnf;

static BOOL wnf_valid(WNF_STATE_NAME name)
{
    return name.Data[0] != 0 || name.Data[1] != 0;
}

static void wnf_publish_status(SERVICE *s, DWORD bit)
{
    if (!wnf_valid(s->StatusWnf))
        return;
    RtlPublishWnfStateData(s->StatusWnf, nullptr, &bit, sizeof(bit), nullptr);
}

static void queue_completion(NOTIFY *n)
{
    if (n->Queued)
        return;
    n->Queued = TRUE;
    n->NextQueued = nullptr;
    if (g_queue_tail)
        g_queue_tail->NextQueued = n;
    else
        g_queue_head = n;
    g_queue_tail = n;
    if (g_queue_event)
        SetEvent(g_queue_event);
}

static void unlink_service(NOTIFY *n)
{
    NOTIFY **link = n->Service ? &n->Service->Notify : &g_manager_notifies;
    for (; *link; link = &(*link)->Next) {
        if (*link == n) {
            *link = n->Next;
            break;
        }
    }
}

static void unlink_client(NOTIFY *n)
{
    for (NOTIFY **link = &n->Client->Notifies; *link; link = &(*link)->NextOfClient) {
        if (*link == n) {
            *link = n->NextOfClient;
            break;
        }
    }
}

/* a completed request leaves its service and is queued for writing. */
static void complete(NOTIFY *n, DWORD status, DWORD triggered, SERVICE *s, const WCHAR *names, DWORD names_chars)
{
    unlink_service(n);
    n->Status = status;
    n->Triggered = triggered;
    if (s)
        RunStatusSnapshot(s, &n->Process);
    if (names && names_chars) {
        n->Names = SvcAlloc(names_chars * sizeof(WCHAR));
        if (n->Names) {
            memcpy(n->Names, names, names_chars * sizeof(WCHAR));
            n->NamesChars = names_chars;
        }
    }
    queue_completion(n);
}

void NotifyServiceChanged(SERVICE *s, DWORD old_state)
{
    (void)old_state;
    DWORD state = s->Status.dwCurrentState;
    if (state < 1 || state > 7)
        return;
    DWORD bit = 1u << (state - 1);
    wnf_publish_status(s, bit);
    for (NOTIFY *n = s->Notify, *next; n; n = next) {
        next = n->Next;
        if (n->Mask & bit)
            complete(n, ERROR_SUCCESS, bit, s, nullptr, 0);
    }
}

/* the service is marked for deletion or gone: requests for a state fail. */
void NotifyServiceDeleting(SERVICE *s, BOOL gone)
{
    wnf_publish_status(s, gone ? SERVICE_NOTIFY_DELETED : SERVICE_NOTIFY_DELETE_PENDING);
    for (NOTIFY *n = s->Notify, *next; n; n = next) {
        next = n->Next;
        if (n->Mask & SERVICE_NOTIFY_DELETE_PENDING)
            complete(n, ERROR_SUCCESS, SERVICE_NOTIFY_DELETE_PENDING, s, nullptr, 0);
        else if (gone)
            complete(n, ERROR_SERVICE_MARKED_FOR_DELETE, 0, s, nullptr, 0);
    }
}

void NotifyCreatedDeleted(const WCHAR *name, BOOL created)
{
    if (wnf_valid(g_db_wnf))
        RtlPublishWnfStateData(g_db_wnf, nullptr, nullptr, 0, nullptr);
    DWORD bit = created ? SERVICE_NOTIFY_CREATED : SERVICE_NOTIFY_DELETED;
    DWORD chars = (DWORD)wcslen(name) + 2;
    WCHAR *names = SvcAllocZero(chars * sizeof(WCHAR));
    if (!names)
        return;
    memcpy(names, name, wcslen(name) * sizeof(WCHAR));
    for (NOTIFY *n = g_manager_notifies, *next; n; n = next) {
        next = n->Next;
        if (n->Mask & bit)
            complete(n, ERROR_SUCCESS, bit, nullptr, names, chars);
    }
    SvcFree(names);
}

void NotifyServiceConfigChanged(SERVICE *s)
{
    if (wnf_valid(s->ConfigWnf))
        RtlPublishWnfStateData(s->ConfigWnf, nullptr, nullptr, 0, nullptr);
}

void NotifyServiceFree(SERVICE *s)
{
    if (wnf_valid(s->StatusWnf)) {
        NtDeleteWnfStateName(&s->StatusWnf);
        s->StatusWnf.Data[0] = s->StatusWnf.Data[1] = 0;
    }
    if (wnf_valid(s->ConfigWnf)) {
        NtDeleteWnfStateName(&s->ConfigWnf);
        s->ConfigWnf.Data[0] = s->ConfigWnf.Data[1] = 0;
    }
}

DWORD NotifyGetWnfName(SERVICE *s, DWORD level, WNF_STATE_NAME *out)
{
    WNF_STATE_NAME *slot = nullptr;
    if (level == 2)
        slot = &g_db_wnf;
    else if (level == 3)
        slot = &s->StatusWnf;
    else if (level == 4)
        slot = &s->ConfigWnf;
    else
        return ERROR_INVALID_LEVEL;
    if (!wnf_valid(*slot)) {
        WNF_STATE_NAME name = {};
        NTSTATUS st = NtCreateWnfStateName(&name, WnfTemporaryStateName, WnfDataScopeSystem, FALSE, nullptr,
                                           sizeof(DWORD), nullptr);
        if (!NT_SUCCESS(st))
            return RtlNtStatusToDosError(st);
        *slot = name;
        if (level == 3) {
            DWORD bit = SERVICE_NOTIFY_DELETE_PENDING;
            if (!s->MarkedForDelete) {
                SERVICE_STATUS_PROCESS snap;
                RunStatusSnapshot(s, &snap);
                DWORD state = snap.dwCurrentState;
                bit = state >= 1 && state <= 7 ? 1u << (state - 1) : 0;
            }
            wnf_publish_status(s, bit);
        } else {
            RtlPublishWnfStateData(name, nullptr, nullptr, 0, nullptr);
        }
    }
    *out = *slot;
    return ERROR_SUCCESS;
}

/* Called under g_lock while the watch is still on the client's list. */
static BOOL watch_handle_open(const NOTIFY *n)
{
    const PIPE_WATCH *watch = (const PIPE_WATCH *)n;
    for (const SCHANDLE *h = n->Client->Handles; h; h = h->Next)
        if (h->Id == watch->HandleId)
            return TRUE;
    return FALSE;
}

/* completes at once when the service is already in a wanted state. */
DWORD NotifyRegister(CLIENT *client, SCHANDLE *handle, UINT64 block, DWORD mask, DWORD version, DWORD *status_out)
{
    (void)status_out;
    SERVICE *s = handle->Kind == SCH_SERVICE ? handle->Service : nullptr;
    if (s) {
        if (s->Type & (SERVICE_KERNEL_DRIVER | SERVICE_FILE_SYSTEM_DRIVER | SERVICE_RECOGNIZER_DRIVER | SERVICE_ADAPTER))
            return ERROR_INVALID_PARAMETER;
        if (s->MarkedForDelete)
            return ERROR_SERVICE_MARKED_FOR_DELETE;
    }
    if (!client->NotifyPipe)
        return ERROR_NOT_FOUND;
    for (NOTIFY *old = client->Notifies; old; old = old->NextOfClient) {
        if (old->Block != block)
            continue;
        if (old->Queued || watch_handle_open(old))
            return ERROR_ALREADY_EXISTS;
        unlink_service(old);
        unlink_client(old);
        SvcFree(old);
        break;
    }
    PIPE_WATCH *watch = SvcAllocZero(sizeof(*watch));
    if (!watch)
        return ERROR_NOT_ENOUGH_MEMORY;
    watch->HandleId = handle->Id;
    NOTIFY *n = &watch->Notify;
    n->Client = client;
    n->Block = block;
    n->Service = s;
    n->Mask = mask;
    n->Version = version;
    n->Base = g_stamp;
    n->Next = s ? s->Notify : g_manager_notifies;
    if (s)
        s->Notify = n;
    else
        g_manager_notifies = n;
    n->NextOfClient = client->Notifies;
    client->Notifies = n;
    if (s) {
        DWORD state = s->Status.dwCurrentState;
        SERVICE_STATUS_PROCESS p;
        RunStatusSnapshot(s, &p);
        state = p.dwCurrentState;
        DWORD bit = state >= 1 && state <= 7 ? 1u << (state - 1) : 0;
        if (mask & bit)
            complete(n, ERROR_SUCCESS, bit, s, nullptr, 0);
    }
    return ERROR_SUCCESS;
}

void NotifyClientGone(CLIENT *client)
{
    for (NOTIFY *n = client->Notifies, *next; n; n = next) {
        next = n->NextOfClient;
        if (!n->Queued)
            unlink_service(n);
        else {
            /* The queue or its writer owns the allocation, even during I/O. */
            n->Client = nullptr;
            continue;
        }
        SvcFree(n->Names);
        SvcFree(n);
    }
    client->Notifies = nullptr;
}

/* the lock is not held. */
static BOOL write_one(const NOTIFY *n, HANDLE pipe, HANDLE event)
{
    SCM_WRITER w;
    ScmWriterInit(&w, 0);
    ScmPutU64(&w, n->Block);
    ScmPutU32(&w, n->Status);
    ScmPutU32(&w, n->Triggered);
    const DWORD *fields = (const DWORD *)&n->Process;
    for (int i = 0; i < 9; i++)
        ScmPutU32(&w, fields[i]);
    ScmPutChars(&w, n->Names, n->NamesChars);
    UINT32 size;
    UCHAR *message = ScmWriterFinish(&w, &size);
    BOOL sent = FALSE;
    if (message) {
        OVERLAPPED ov = {};
        ov.hEvent = event;
        ResetEvent(event);
        DWORD done = 0;
        BOOL ok = WriteFile(pipe, message, size, &done, &ov);
        if (!ok && GetLastError() == ERROR_IO_PENDING) {
            if (WaitForSingleObject(event, 5000) != WAIT_OBJECT_0) {
                CancelIoEx(pipe, &ov);
                GetOverlappedResult(pipe, &ov, &done, TRUE);
                ok = FALSE;
            } else {
                ok = GetOverlappedResult(pipe, &ov, &done, FALSE);
            }
        }
        sent = ok && done == size;
    }
    ScmWriterFree(&w);
    return sent;
}

static DWORD WINAPI notifier(LPVOID io_event)
{
    for (;;) {
        WaitForSingleObject(g_queue_event, INFINITE);
        for (;;) {
            EnterCriticalSection(&g_lock);
            NOTIFY *n = g_queue_head;
            if (!n) {
                LeaveCriticalSection(&g_lock);
                break;
            }
            g_queue_head = n->NextQueued;
            if (!g_queue_head)
                g_queue_tail = nullptr;
            /* Claim the watch once. Keep the block reserved until the write
             * finishes so rundown can detach the client under this lock. */
            if (n->Client && watch_handle_open(n)) {
                HANDLE pipe = nullptr;
                BOOL sent = FALSE;
                if (DuplicateHandle(GetCurrentProcess(), n->Client->NotifyPipe, GetCurrentProcess(),
                                    &pipe, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
                    LeaveCriticalSection(&g_lock);
                    sent = write_one(n, pipe, io_event);
                    CloseHandle(pipe);
                    EnterCriticalSection(&g_lock);
                }
                if (!sent && n->Client) {
                    CLIENT *client = n->Client;
                    CloseHandle(client->NotifyPipe);
                    client->NotifyPipe = nullptr;
                    NotifyClientGone(client);
                }
            }
            if (n->Client)
                unlink_client(n);
            LeaveCriticalSection(&g_lock);
            SvcFree(n->Names);
            SvcFree(n);
        }
    }
}

/* the completion pipe is kept until the client goes. */
DWORD NotifyAttach(CLIENT *client, HANDLE pipe)
{
    if (client->NotifyPipe)
        return ERROR_ALREADY_EXISTS;
    if (!g_notifier_started) {
        g_queue_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!g_queue_event)
            return GetLastError();
        HANDLE io_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE t = io_event ? CreateThread(nullptr, 0, notifier, io_event, 0, nullptr) : nullptr;
        if (!t) {
            DWORD error = GetLastError();
            if (io_event)
                CloseHandle(io_event);
            CloseHandle(g_queue_event);
            g_queue_event = nullptr;
            return error;
        }
        CloseHandle(t);
        g_notifier_started = TRUE;
    }
    client->NotifyPipe = pipe;
    return ERROR_SUCCESS;
}

void NotifyFlush(CLIENT *client)
{
    (void)client;
}
